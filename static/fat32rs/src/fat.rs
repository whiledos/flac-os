//! FAT32 core: BPB parsing, FAT chains, directories with long file names,
//! read/write/create/remove/truncate.
//!
//! Design notes:
//! * one-sector FAT cache with write-back (flushed to every FAT copy at the end
//!   of each mutating operation);
//! * directories are loaded whole into memory, edited, and the touched
//!   clusters written back;
//! * paths are '/'-separated and resolved from the root on every call.

use alloc::string::String;
use alloc::vec;
use alloc::vec::Vec;
use core::ffi::c_void;
use core::sync::atomic::{AtomicU16, Ordering};

// Status codes - must match include/types.h
pub const ST_OK: i32 = 0;
#[allow(dead_code)]
pub const ST_NO_MEMORY: i32 = -2;
pub const ST_NOT_FOUND: i32 = -3;
pub const ST_EXISTS: i32 = -4;
pub const ST_INVALID: i32 = -5;
pub const ST_IO_ERROR: i32 = -6;
pub const ST_NOT_DIR: i32 = -7;
pub const ST_IS_DIR: i32 = -8;
pub const ST_NOT_EMPTY: i32 = -9;
pub const ST_NO_SPACE: i32 = -10;
#[allow(dead_code)]
pub const ST_UNSUPPORTED: i32 = -11;
pub const ST_BAD_FS: i32 = -14;

pub type R<T> = Result<T, i32>;

pub static NOW_DATE: AtomicU16 = AtomicU16::new((46 << 9) | (1 << 5) | 1); // 2026-01-01
pub static NOW_TIME: AtomicU16 = AtomicU16::new(0);

const ATTR_DIR: u8 = 0x10;
const ATTR_ARCHIVE: u8 = 0x20;
const ATTR_VOLUME: u8 = 0x08;
const ATTR_LFN: u8 = 0x0F;
const EOC: u32 = 0x0FFF_FFFF;
const MASK: u32 = 0x0FFF_FFFF;

#[repr(C)]
#[derive(Clone, Copy)]
pub struct BlockOps {
    pub ctx: *mut c_void,
    pub read: extern "C" fn(*mut c_void, u64, u32, *mut u8) -> i32,
    pub write: extern "C" fn(*mut c_void, u64, u32, *const u8) -> i32,
    pub sector_size: u32,
    pub sector_count: u64,
}

#[repr(C)]
#[derive(Clone, Copy)]
pub struct FileInfo {
    pub size: u64,
    pub attr: u32,
    pub date: u16,
    pub time: u16,
}

#[repr(C)]
#[derive(Clone, Copy)]
pub struct VolumeInfo {
    pub label: [u8; 12],
    pub fs_name: [u8; 8],
    pub cluster_bytes: u32,
    pub total_clusters: u32,
    pub free_clusters: u32,
    pub serial: u32,
}

fn rd(ops: &BlockOps, lba: u64, n: u32, buf: &mut [u8]) -> R<()> {
    debug_assert!(buf.len() >= n as usize * 512);
    if (ops.read)(ops.ctx, lba, n, buf.as_mut_ptr()) == 0 {
        Ok(())
    } else {
        Err(ST_IO_ERROR)
    }
}

fn wr(ops: &BlockOps, lba: u64, n: u32, buf: &[u8]) -> R<()> {
    debug_assert!(buf.len() >= n as usize * 512);
    if (ops.write)(ops.ctx, lba, n, buf.as_ptr()) == 0 {
        Ok(())
    } else {
        Err(ST_IO_ERROR)
    }
}

fn u16le(b: &[u8], o: usize) -> u16 {
    u16::from_le_bytes([b[o], b[o + 1]])
}
fn u32le(b: &[u8], o: usize) -> u32 {
    u32::from_le_bytes([b[o], b[o + 1], b[o + 2], b[o + 3]])
}
fn put16(b: &mut [u8], o: usize, v: u16) {
    b[o..o + 2].copy_from_slice(&v.to_le_bytes());
}
fn put32(b: &mut [u8], o: usize, v: u32) {
    b[o..o + 4].copy_from_slice(&v.to_le_bytes());
}

fn lfn_checksum(short: &[u8; 11]) -> u8 {
    let mut sum = 0u8;
    for &b in short.iter() {
        sum = ((sum & 1) << 7) | (sum >> 1);
        sum = sum.wrapping_add(b);
    }
    sum
}

// ---- directory entries ------------------------------------------------------

#[derive(Clone)]
struct Ent {
    name: String,
    short: [u8; 11],
    attr: u8,
    cluster: u32,
    size: u32,
    date: u16,
    time: u16,
    first: usize, // index of the first slot (LFN start, or the short entry)
    slot: usize,  // index of the short entry
}

struct Dir {
    chain: Vec<u32>,
    data: Vec<u8>,
}

fn short_to_string(short: &[u8; 11], flags: u8) -> String {
    let mut s = String::new();
    let mut base = short[0..8].to_vec();
    if base[0] == 0x05 {
        base[0] = 0xE5;
    }
    let base_len = base.iter().rposition(|&b| b != b' ').map_or(0, |p| p + 1);
    let ext_len = short[8..11].iter().rposition(|&b| b != b' ').map_or(0, |p| p + 1);
    for &b in &base[..base_len] {
        let c = if flags & 0x08 != 0 { b.to_ascii_lowercase() } else { b };
        s.push(c as char);
    }
    if ext_len > 0 {
        s.push('.');
        for &b in &short[8..8 + ext_len] {
            let c = if flags & 0x10 != 0 { b.to_ascii_lowercase() } else { b };
            s.push(c as char);
        }
    }
    s
}

fn parse_dir(data: &[u8]) -> Vec<Ent> {
    let mut out = Vec::new();
    let mut parts: Vec<[u16; 13]> = Vec::new();
    let mut lfn_first = 0usize;
    let mut lfn_ck = 0u8;

    for i in 0..data.len() / 32 {
        let e = &data[i * 32..i * 32 + 32];
        if e[0] == 0 {
            break;
        }
        if e[0] == 0xE5 {
            parts.clear();
            continue;
        }
        let attr = e[11];
        if attr & 0x3F == ATTR_LFN {
            if e[0] & 0x40 != 0 {
                parts.clear();
                lfn_first = i;
                lfn_ck = e[13];
            }
            let mut ch = [0u16; 13];
            for k in 0..5 {
                ch[k] = u16le(e, 1 + 2 * k);
            }
            for k in 0..6 {
                ch[5 + k] = u16le(e, 14 + 2 * k);
            }
            for k in 0..2 {
                ch[11 + k] = u16le(e, 28 + 2 * k);
            }
            parts.push(ch);
            continue;
        }
        if attr & ATTR_VOLUME != 0 {
            parts.clear();
            continue;
        }

        let mut short = [0u8; 11];
        short.copy_from_slice(&e[0..11]);
        let has_lfn = !parts.is_empty() && lfn_checksum(&short) == lfn_ck;
        let name = if has_lfn {
            let mut u: Vec<u16> = Vec::new();
            'outer: for p in parts.iter().rev() {
                for &c in p.iter() {
                    if c == 0 || c == 0xFFFF {
                        break 'outer;
                    }
                    u.push(c);
                }
            }
            String::from_utf16_lossy(&u)
        } else {
            short_to_string(&short, e[12])
        };
        out.push(Ent {
            name,
            short,
            attr,
            cluster: ((u16le(e, 20) as u32) << 16) | u16le(e, 26) as u32,
            size: u32le(e, 28),
            date: u16le(e, 24),
            time: u16le(e, 22),
            first: if has_lfn { lfn_first } else { i },
            slot: i,
        });
        parts.clear();
    }
    out
}

fn find_run(data: &[u8], total: usize) -> Option<usize> {
    let mut run = 0;
    let mut start = 0;
    for i in 0..data.len() / 32 {
        let b = data[i * 32];
        if b == 0x00 || b == 0xE5 {
            if run == 0 {
                start = i;
            }
            run += 1;
            if run == total {
                return Some(start);
            }
        } else {
            run = 0;
        }
    }
    None
}

fn is_short_char(b: u8) -> bool {
    b.is_ascii_alphanumeric() || b"$%'-_@~`!(){}^#&".contains(&b)
}

fn valid_name(name: &str) -> bool {
    if name.is_empty() || name == "." || name == ".." || name.encode_utf16().count() > 255 {
        return false;
    }
    if name.ends_with(' ') || name.ends_with('.') {
        return false;
    }
    !name.chars().any(|c| (c as u32) < 0x20 || "\\/:*?\"<>|".contains(c))
}

/// Returns (8.3 name, NT case flags, needs_lfn).
fn make_short(name: &str, existing: &[Ent]) -> ([u8; 11], u8, bool) {
    let (base, ext) = match name.rfind('.') {
        Some(i) if i > 0 => (&name[..i], &name[i + 1..]),
        _ => (name, ""),
    };
    let ok = |s: &str| s.bytes().all(is_short_char);
    let fits = base.len() <= 8 && ext.len() <= 3 && !base.contains('.') && ok(base) && ok(ext);

    if fits {
        let has_lower = |s: &str| s.bytes().any(|b| b.is_ascii_lowercase());
        let has_upper = |s: &str| s.bytes().any(|b| b.is_ascii_uppercase());
        let (lb, ub, le, ue) = (has_lower(base), has_upper(base), has_lower(ext), has_upper(ext));
        if !(lb && ub) && !(le && ue) {
            let mut short = [b' '; 11];
            for (i, b) in base.bytes().enumerate() {
                short[i] = b.to_ascii_uppercase();
            }
            for (i, b) in ext.bytes().enumerate() {
                short[8 + i] = b.to_ascii_uppercase();
            }
            let flags = (if lb { 0x08 } else { 0 }) | (if le { 0x10 } else { 0 });
            return (short, flags, false);
        }
    }

    // Long name: build a "BASIC~N.EXT" alias.
    let clean = |s: &str, max: usize| -> Vec<u8> {
        s.chars()
            .filter(|&c| c != ' ' && c != '.')
            .map(|c| if c.is_ascii() && is_short_char(c as u8) { (c as u8).to_ascii_uppercase() } else { b'_' })
            .take(max)
            .collect()
    };
    let basis = clean(base, 8);
    let ext_c = clean(ext, 3);
    let mut n = 1u32;
    loop {
        let mut tail = vec![b'~'];
        let mut digits = Vec::new();
        let mut v = n;
        while v > 0 {
            digits.push(b'0' + (v % 10) as u8);
            v /= 10;
        }
        digits.reverse();
        tail.extend(digits);

        let keep = basis.len().min(8 - tail.len());
        let mut short = [b' '; 11];
        short[..keep].copy_from_slice(&basis[..keep]);
        short[keep..keep + tail.len()].copy_from_slice(&tail);
        short[8..8 + ext_c.len()].copy_from_slice(&ext_c);
        if !existing.iter().any(|e| e.short == short) || n > 999_999 {
            return (short, 0, true);
        }
        n += 1;
    }
}

fn components(path: &str) -> Vec<&str> {
    let mut v: Vec<&str> = Vec::new();
    for c in path.split(|ch| ch == '/' || ch == '\\') {
        match c {
            "" | "." => {}
            ".." => {
                v.pop();
            }
            _ => v.push(c),
        }
    }
    v
}

struct Node {
    cluster: u32,
    is_dir: bool,
    is_root: bool,
    size: u32,
    attr: u8,
    date: u16,
    time: u16,
    parent: u32, // first cluster of the containing directory
    slot: usize,
}

// ---- the volume ----------------------------------------------------------------

pub struct Fat32 {
    dev: BlockOps,
    spc: u32,
    reserved: u32,
    nfats: u32,
    fat_sectors: u32,
    root: u32,
    clusters: u32,
    data_start: u32,
    fat_lba: u64,
    fat_buf: Vec<u8>,
    fat_dirty: bool,
    free: u32,
    next_free: u32,
    fsinfo: u16,
    fsinfo_written: u32,
    label: [u8; 11],
    serial: u32,
}

impl Fat32 {
    pub fn mount(ops: &BlockOps) -> R<Fat32> {
        if ops.sector_size != 512 {
            return Err(ST_BAD_FS);
        }
        let mut s = vec![0u8; 512];
        rd(ops, 0, 1, &mut s)?;
        if s[510] != 0x55 || s[511] != 0xAA {
            return Err(ST_BAD_FS);
        }
        let bps = u16le(&s, 11);
        let spc = s[13] as u32;
        let reserved = u16le(&s, 14) as u32;
        let nfats = s[16] as u32;
        let fat16 = u16le(&s, 22);
        let fat_sz = u32le(&s, 36);
        if bps != 512 || spc == 0 || !spc.is_power_of_two() || nfats == 0 || fat16 != 0 || fat_sz == 0 {
            return Err(ST_BAD_FS);
        }
        let total = if u16le(&s, 19) != 0 { u16le(&s, 19) as u32 } else { u32le(&s, 32) };
        let data_start = reserved + nfats * fat_sz;
        if total <= data_start {
            return Err(ST_BAD_FS);
        }
        let clusters = (total - data_start) / spc;
        let mut label = [0u8; 11];
        label.copy_from_slice(&s[71..82]);

        let mut fs = Fat32 {
            dev: *ops,
            spc,
            reserved,
            nfats,
            fat_sectors: fat_sz,
            root: u32le(&s, 44),
            clusters,
            data_start,
            fat_lba: u64::MAX,
            fat_buf: vec![0u8; 512],
            fat_dirty: false,
            free: 0,
            next_free: 2,
            fsinfo: u16le(&s, 48),
            fsinfo_written: u32::MAX,
            label,
            serial: u32le(&s, 67),
        };
        if !fs.valid(fs.root) {
            return Err(ST_BAD_FS);
        }
        fs.count_free()?;
        fs.fsinfo_written = fs.free;
        Ok(fs)
    }

    fn cb(&self) -> usize {
        (self.spc * 512) as usize
    }

    fn valid(&self, c: u32) -> bool {
        c >= 2 && c < self.clusters + 2
    }

    fn cl_lba(&self, c: u32) -> u64 {
        self.data_start as u64 + (c as u64 - 2) * self.spc as u64
    }

    fn read_cl(&self, c: u32, buf: &mut [u8]) -> R<()> {
        rd(&self.dev, self.cl_lba(c), self.spc, buf)
    }

    fn write_cl(&self, c: u32, buf: &[u8]) -> R<()> {
        wr(&self.dev, self.cl_lba(c), self.spc, buf)
    }

    // ---- FAT ------------------------------------------------------------------

    fn fat_flush(&mut self) -> R<()> {
        if self.fat_dirty {
            for k in 0..self.nfats {
                wr(&self.dev, self.fat_lba + k as u64 * self.fat_sectors as u64, 1, &self.fat_buf)?;
            }
            self.fat_dirty = false;
        }
        Ok(())
    }

    /// Flushes the FAT cache and keeps the FSInfo sector's free-cluster hints current.
    fn commit(&mut self) -> R<()> {
        self.fat_flush()?;
        if self.fsinfo != 0 && self.fsinfo_written != self.free {
            let mut s = vec![0u8; 512];
            rd(&self.dev, self.fsinfo as u64, 1, &mut s)?;
            if u32le(&s, 0) == 0x4161_5252 && u32le(&s, 484) == 0x6141_7272 {
                put32(&mut s, 488, self.free);
                put32(&mut s, 492, self.next_free);
                wr(&self.dev, self.fsinfo as u64, 1, &s)?;
            }
            self.fsinfo_written = self.free;
        }
        Ok(())
    }

    fn fat_load(&mut self, sec: u64) -> R<()> {
        if self.fat_lba == sec {
            return Ok(());
        }
        self.fat_flush()?;
        rd(&self.dev, sec, 1, &mut self.fat_buf)?;
        self.fat_lba = sec;
        Ok(())
    }

    fn fat_get(&mut self, c: u32) -> R<u32> {
        let off = c as u64 * 4;
        self.fat_load(self.reserved as u64 + off / 512)?;
        Ok(u32le(&self.fat_buf, (off % 512) as usize) & MASK)
    }

    fn fat_set(&mut self, c: u32, v: u32) -> R<()> {
        let off = c as u64 * 4;
        self.fat_load(self.reserved as u64 + off / 512)?;
        let idx = (off % 512) as usize;
        let old = u32le(&self.fat_buf, idx);
        put32(&mut self.fat_buf, idx, (old & !MASK) | (v & MASK));
        self.fat_dirty = true;
        Ok(())
    }

    fn count_free(&mut self) -> R<()> {
        let mut free = 0;
        for c in 2..self.clusters + 2 {
            if self.fat_get(c)? == 0 {
                free += 1;
            }
        }
        self.free = free;
        Ok(())
    }

    fn chain(&mut self, start: u32) -> R<Vec<u32>> {
        let mut out = Vec::new();
        let mut c = start;
        while self.valid(c) {
            out.push(c);
            if out.len() as u32 > self.clusters {
                return Err(ST_BAD_FS); // loop
            }
            c = self.fat_get(c)?;
        }
        Ok(out)
    }

    fn alloc_cluster(&mut self) -> R<u32> {
        if self.free == 0 {
            return Err(ST_NO_SPACE);
        }
        let total = self.clusters + 2;
        let mut c = if self.next_free < 2 || self.next_free >= total { 2 } else { self.next_free };
        for _ in 0..self.clusters {
            if self.fat_get(c)? == 0 {
                self.fat_set(c, EOC)?;
                self.free -= 1;
                self.next_free = c + 1;
                return Ok(c);
            }
            c += 1;
            if c >= total {
                c = 2;
            }
        }
        Err(ST_NO_SPACE)
    }

    fn free_chain(&mut self, start: u32) -> R<()> {
        let mut c = start;
        let mut guard = 0u32;
        while self.valid(c) && guard <= self.clusters {
            let next = self.fat_get(c)?;
            self.fat_set(c, 0)?;
            self.free += 1;
            c = next;
            guard += 1;
        }
        Ok(())
    }

    // ---- directories ----------------------------------------------------------------

    fn load_dir(&mut self, first: u32) -> R<Dir> {
        let chain = self.chain(first)?;
        if chain.is_empty() {
            return Err(ST_BAD_FS);
        }
        let cb = self.cb();
        let mut data = vec![0u8; chain.len() * cb];
        for (i, &c) in chain.iter().enumerate() {
            self.read_cl(c, &mut data[i * cb..(i + 1) * cb])?;
        }
        Ok(Dir { chain, data })
    }

    fn store_range(&self, d: &Dir, lo: usize, hi: usize) -> R<()> {
        let cb = self.cb();
        for i in lo / cb..=(hi - 1) / cb {
            self.write_cl(d.chain[i], &d.data[i * cb..(i + 1) * cb])?;
        }
        Ok(())
    }

    fn resolve(&mut self, path: &str) -> R<Node> {
        let mut cur = Node {
            cluster: self.root,
            is_dir: true,
            is_root: true,
            size: 0,
            attr: ATTR_DIR,
            date: (0 << 9) | (1 << 5) | 1,
            time: 0,
            parent: self.root,
            slot: 0,
        };
        for comp in components(path) {
            if !cur.is_dir {
                return Err(ST_NOT_DIR);
            }
            let dir = self.load_dir(cur.cluster)?;
            let ents = parse_dir(&dir.data);
            let e = ents
                .iter()
                .find(|e| e.name.eq_ignore_ascii_case(comp) || short_to_string(&e.short, 0).eq_ignore_ascii_case(comp))
                .ok_or(ST_NOT_FOUND)?;
            let is_dir = e.attr & ATTR_DIR != 0;
            cur = Node {
                cluster: if is_dir && e.cluster == 0 { self.root } else { e.cluster },
                is_dir,
                is_root: false,
                size: e.size,
                attr: e.attr,
                date: e.date,
                time: e.time,
                parent: cur.cluster,
                slot: e.slot,
            };
        }
        Ok(cur)
    }

    fn info_of(n: &Node) -> FileInfo {
        FileInfo { size: n.size as u64, attr: n.attr as u32, date: n.date, time: n.time }
    }

    // ---- public operations -----------------------------------------------------------

    pub fn stat(&mut self, path: &str) -> R<FileInfo> {
        Ok(Self::info_of(&self.resolve(path)?))
    }

    pub fn list(&mut self, path: &str) -> R<Vec<(String, FileInfo)>> {
        let n = self.resolve(path)?;
        if !n.is_dir {
            return Err(ST_NOT_DIR);
        }
        let dir = self.load_dir(n.cluster)?;
        Ok(parse_dir(&dir.data)
            .into_iter()
            .map(|e| {
                let info = FileInfo { size: e.size as u64, attr: e.attr as u32, date: e.date, time: e.time };
                (e.name, info)
            })
            .collect())
    }

    pub fn read(&mut self, path: &str, off: u64, buf: &mut [u8]) -> R<usize> {
        let n = self.resolve(path)?;
        if n.is_dir {
            return Err(ST_IS_DIR);
        }
        let size = n.size as u64;
        if off >= size || buf.is_empty() || n.cluster < 2 {
            return Ok(0);
        }
        let want = core::cmp::min(buf.len() as u64, size - off) as usize;
        let cb = self.cb();

        let mut c = n.cluster;
        for _ in 0..off / cb as u64 {
            c = self.fat_get(c)?;
            if !self.valid(c) {
                return Err(ST_BAD_FS);
            }
        }
        let mut inoff = (off % cb as u64) as usize;
        let mut done = 0;
        while done < want {
            // read a run of physically contiguous clusters with a single device request
            let need = inoff + (want - done);
            let max_run = core::cmp::min((need + cb - 1) / cb, 64);
            let mut run = 1usize;
            let mut nxt = self.fat_get(c)?;
            while run < max_run && nxt == c + run as u32 && self.valid(nxt) {
                run += 1;
                nxt = self.fat_get(c + run as u32 - 1)?;
            }
            let mut tmp = vec![0u8; run * cb];
            rd(&self.dev, self.cl_lba(c), run as u32 * self.spc, &mut tmp)?;
            let take = core::cmp::min(run * cb - inoff, want - done);
            buf[done..done + take].copy_from_slice(&tmp[inoff..inoff + take]);
            done += take;
            inoff = 0;
            if done < want {
                c = nxt;
                if !self.valid(c) {
                    return Err(ST_BAD_FS);
                }
            }
        }
        Ok(done)
    }

    /// Rewrites the size / first cluster / timestamps of an existing entry.
    fn update_entry(&mut self, n: &Node, first: u32, size: u32) -> R<()> {
        let mut dir = self.load_dir(n.parent)?;
        let o = n.slot * 32;
        if o + 32 > dir.data.len() {
            return Err(ST_BAD_FS);
        }
        let date = NOW_DATE.load(Ordering::Relaxed);
        let time = NOW_TIME.load(Ordering::Relaxed);
        let e = &mut dir.data[o..o + 32];
        put16(e, 20, (first >> 16) as u16);
        put16(e, 26, first as u16);
        put32(e, 28, size);
        put16(e, 22, time);
        put16(e, 24, date);
        put16(e, 18, date);
        e[11] |= ATTR_ARCHIVE;
        self.store_range(&dir, o, o + 32)
    }

    pub fn write(&mut self, path: &str, off: u64, data: &[u8]) -> R<usize> {
        let n = self.resolve(path)?;
        if n.is_dir {
            return Err(ST_IS_DIR);
        }
        if data.is_empty() {
            return Ok(0);
        }
        if off > n.size as u64 {
            return Err(ST_INVALID);
        }
        let want_end = off + data.len() as u64;
        if want_end > 0xFFFF_FFFF {
            return Err(ST_NO_SPACE);
        }
        let cb = self.cb() as u64;
        let need = ((want_end + cb - 1) / cb) as usize;

        let mut chain = if n.cluster >= 2 { self.chain(n.cluster)? } else { Vec::new() };
        let mut first = n.cluster;
        let mut alloc_err = ST_NO_SPACE;
        while chain.len() < need {
            match self.alloc_cluster() {
                Ok(c) => {
                    match chain.last() {
                        Some(&last) => self.fat_set(last, c)?,
                        None => first = c,
                    }
                    chain.push(c);
                }
                Err(e) => {
                    alloc_err = e;
                    break;
                }
            }
        }

        let end = core::cmp::min(want_end, chain.len() as u64 * cb);
        if end <= off {
            self.commit()?;
            return Err(alloc_err);
        }
        let len = (end - off) as usize;
        let mut tmp = vec![0u8; cb as usize];
        let mut pos = off;
        let mut done = 0usize;
        while done < len {
            let ci = (pos / cb) as usize;
            let inoff = (pos % cb) as usize;
            let take = core::cmp::min(cb as usize - inoff, len - done);
            if take == cb as usize {
                tmp.copy_from_slice(&data[done..done + take]);
            } else {
                if (ci as u64) * cb < n.size as u64 {
                    self.read_cl(chain[ci], &mut tmp)?;
                } else {
                    tmp.fill(0);
                }
                tmp[inoff..inoff + take].copy_from_slice(&data[done..done + take]);
            }
            self.write_cl(chain[ci], &tmp)?;
            pos += take as u64;
            done += take;
        }

        let new_size = core::cmp::max(n.size as u64, off + done as u64) as u32;
        self.update_entry(&n, first, new_size)?;
        self.commit()?;
        Ok(done)
    }

    pub fn truncate(&mut self, path: &str, size: u64) -> R<()> {
        let n = self.resolve(path)?;
        if n.is_dir {
            return Err(ST_IS_DIR);
        }
        if size > n.size as u64 {                       // grow: append zeros
            let zeros = vec![0u8; 4096];
            let mut cur = n.size as u64;
            while cur < size {
                let chunk = core::cmp::min(4096, size - cur) as usize;
                let w = self.write(path, cur, &zeros[..chunk])?;
                if w == 0 {
                    return Err(ST_NO_SPACE);
                }
                cur += w as u64;
            }
            return Ok(());
        }
        if size == n.size as u64 {
            return Ok(());
        }
        let cb = self.cb() as u64;
        let keep = ((size + cb - 1) / cb) as usize;
        let chain = if n.cluster >= 2 { self.chain(n.cluster)? } else { Vec::new() };
        let mut first = n.cluster;

        if keep == 0 {
            if n.cluster >= 2 {
                self.free_chain(n.cluster)?;
            }
            first = 0;
        } else if keep < chain.len() {
            self.fat_set(chain[keep - 1], EOC)?;
            self.free_chain(chain[keep])?;
        }
        self.update_entry(&n, first, size as u32)?;
        self.commit()
    }

    /// Writes the directory entry (long-name slots + short entry) for `name` into `dir`,
    /// using `template` (a raw 32-byte entry) for attributes, cluster, size and times.
    fn place_entry(&mut self, dir: &mut Dir, name: &str, template: &[u8]) -> R<(usize, usize)> {
        let ents = parse_dir(&dir.data);
        let (short, flags, need_lfn) = make_short(name, &ents);
        let utf: Vec<u16> = name.encode_utf16().collect();
        let lfn_n = if need_lfn { (utf.len() + 12) / 13 } else { 0 };
        let total = lfn_n + 1;
        let cb = self.cb();

        let slot = match find_run(&dir.data, total) {
            Some(s) => s,
            None => {
                let c = self.alloc_cluster()?;
                let last = *dir.chain.last().ok_or(ST_BAD_FS)?;
                self.fat_set(last, c)?;
                dir.chain.push(c);
                let old = dir.data.len();
                dir.data.resize(old + cb, 0);
                find_run(&dir.data, total).ok_or(ST_NO_SPACE)?
            }
        };

        let ck = lfn_checksum(&short);
        for seq in 1..=lfn_n {
            let idx = slot + (lfn_n - seq);
            let e = &mut dir.data[idx * 32..idx * 32 + 32];
            e.fill(0);
            e[0] = seq as u8 | if seq == lfn_n { 0x40 } else { 0 };
            e[11] = ATTR_LFN;
            e[13] = ck;
            for k in 0..13 {
                let p = (seq - 1) * 13 + k;
                let ch = if p < utf.len() { utf[p] } else if p == utf.len() { 0 } else { 0xFFFF };
                let o = if k < 5 { 1 + 2 * k } else if k < 11 { 14 + 2 * (k - 5) } else { 28 + 2 * (k - 11) };
                put16(e, o, ch);
            }
        }
        let o = (slot + lfn_n) * 32;
        let e = &mut dir.data[o..o + 32];
        e.copy_from_slice(template);
        e[0..11].copy_from_slice(&short);
        e[12] = flags;
        Ok((slot, total))
    }

    /// Moves/renames an entry within the volume. The destination must not exist
    /// (a change of letter case of the same entry is allowed).
    pub fn rename(&mut self, from: &str, to: &str) -> R<()> {
        let n = self.resolve(from)?;
        if n.is_root {
            return Err(ST_INVALID);
        }
        let comps = components(to);
        let name = *comps.last().ok_or(ST_INVALID)?;
        if !valid_name(name) {
            return Err(ST_INVALID);
        }
        let mut pp = String::from("/");
        pp.push_str(&comps[..comps.len() - 1].join("/"));
        let dst_parent = self.resolve(&pp)?;
        if !dst_parent.is_dir {
            return Err(ST_NOT_DIR);
        }
        if let Ok(t) = self.resolve(to) {
            if !(t.parent == n.parent && t.slot == n.slot) {
                return Err(ST_EXISTS);
            }
        }

        let mut src_dir = self.load_dir(n.parent)?;
        let old = parse_dir(&src_dir.data).into_iter().find(|e| e.slot == n.slot).ok_or(ST_BAD_FS)?;
        let mut template = [0u8; 32];
        template.copy_from_slice(&src_dir.data[n.slot * 32..n.slot * 32 + 32]);

        if dst_parent.cluster == n.parent {
            self.place_entry(&mut src_dir, name, &template)?;
            for i in old.first..=old.slot {
                src_dir.data[i * 32] = 0xE5;
            }
            let len = src_dir.data.len();
            self.store_range(&src_dir, 0, len)?;
        } else {
            let mut dst_dir = self.load_dir(dst_parent.cluster)?;
            let (slot, total) = self.place_entry(&mut dst_dir, name, &template)?;
            self.store_range(&dst_dir, slot * 32, (slot + total) * 32)?;
            for i in old.first..=old.slot {
                src_dir.data[i * 32] = 0xE5;
            }
            self.store_range(&src_dir, old.first * 32, (old.slot + 1) * 32)?;
            if n.is_dir {                                   // the moved directory's ".." now points at its new parent
                let mut d = self.load_dir(n.cluster)?;
                if d.data.len() >= 64 {
                    let up = if dst_parent.cluster == self.root { 0 } else { dst_parent.cluster };
                    put16(&mut d.data, 32 + 20, (up >> 16) as u16);
                    put16(&mut d.data, 32 + 26, up as u16);
                    self.store_range(&d, 32, 64)?;
                }
            }
        }
        self.commit()
    }

    pub fn create(&mut self, path: &str, is_dir: bool) -> R<()> {
        let comps = components(path);
        let name = *comps.last().ok_or(ST_INVALID)?;
        if !valid_name(name) {
            return Err(ST_INVALID);
        }
        let mut parent_path = String::from("/");
        parent_path.push_str(&comps[..comps.len() - 1].join("/"));
        let parent = self.resolve(&parent_path)?;
        if !parent.is_dir {
            return Err(ST_NOT_DIR);
        }

        let mut dir = self.load_dir(parent.cluster)?;
        let ents = parse_dir(&dir.data);
        if ents.iter().any(|e| e.name.eq_ignore_ascii_case(name) || short_to_string(&e.short, 0).eq_ignore_ascii_case(name)) {
            return Err(ST_EXISTS);
        }

        let (short, flags, need_lfn) = make_short(name, &ents);
        let utf: Vec<u16> = name.encode_utf16().collect();
        let lfn_n = if need_lfn { (utf.len() + 12) / 13 } else { 0 };
        let total = lfn_n + 1;
        let cb = self.cb();

        // A new directory gets its first cluster with "." and ".." right away.
        let mut first = 0u32;
        if is_dir {
            first = self.alloc_cluster()?;
            let mut buf = vec![0u8; cb];
            let date = NOW_DATE.load(Ordering::Relaxed);
            let time = NOW_TIME.load(Ordering::Relaxed);
            let up = if parent.cluster == self.root { 0 } else { parent.cluster };
            for (i, (nm, cl)) in [(b".          ", first), (b"..         ", up)].iter().enumerate() {
                let e = &mut buf[i * 32..i * 32 + 32];
                e[0..11].copy_from_slice(*nm);
                e[11] = ATTR_DIR;
                put16(e, 20, (cl >> 16) as u16);
                put16(e, 26, *cl as u16);
                put16(e, 22, time);
                put16(e, 24, date);
            }
            self.write_cl(first, &buf)?;
        }

        let slot = match find_run(&dir.data, total) {
            Some(s) => s,
            None => {
                let c = self.alloc_cluster()?;
                let last = *dir.chain.last().ok_or(ST_BAD_FS)?;
                self.fat_set(last, c)?;
                dir.chain.push(c);
                let old = dir.data.len();
                dir.data.resize(old + cb, 0);
                find_run(&dir.data, total).ok_or(ST_NO_SPACE)?
            }
        };

        let ck = lfn_checksum(&short);
        for seq in 1..=lfn_n {
            let idx = slot + (lfn_n - seq);
            let e = &mut dir.data[idx * 32..idx * 32 + 32];
            e.fill(0);
            e[0] = seq as u8 | if seq == lfn_n { 0x40 } else { 0 };
            e[11] = ATTR_LFN;
            e[13] = ck;
            for k in 0..13 {
                let p = (seq - 1) * 13 + k;
                let ch = if p < utf.len() { utf[p] } else if p == utf.len() { 0 } else { 0xFFFF };
                let o = if k < 5 { 1 + 2 * k } else if k < 11 { 14 + 2 * (k - 5) } else { 28 + 2 * (k - 11) };
                put16(e, o, ch);
            }
        }

        let date = NOW_DATE.load(Ordering::Relaxed);
        let time = NOW_TIME.load(Ordering::Relaxed);
        let o = (slot + lfn_n) * 32;
        let e = &mut dir.data[o..o + 32];
        e.fill(0);
        e[0..11].copy_from_slice(&short);
        e[11] = if is_dir { ATTR_DIR } else { ATTR_ARCHIVE };
        e[12] = flags;
        put16(e, 14, time);
        put16(e, 16, date);
        put16(e, 18, date);
        put16(e, 20, (first >> 16) as u16);
        put16(e, 22, time);
        put16(e, 24, date);
        put16(e, 26, first as u16);

        self.store_range(&dir, slot * 32, (slot + total) * 32)?;
        self.commit()
    }

    pub fn remove(&mut self, path: &str) -> R<()> {
        let n = self.resolve(path)?;
        if n.is_root {
            return Err(ST_INVALID);
        }
        if n.is_dir {
            let d = self.load_dir(n.cluster)?;
            if parse_dir(&d.data).iter().any(|e| e.name != "." && e.name != "..") {
                return Err(ST_NOT_EMPTY);
            }
        }
        let mut parent = self.load_dir(n.parent)?;
        let ents = parse_dir(&parent.data);
        let e = ents.iter().find(|e| e.slot == n.slot).ok_or(ST_BAD_FS)?;
        let (lo, hi) = (e.first, e.slot);
        for i in lo..=hi {
            parent.data[i * 32] = 0xE5;
        }
        self.store_range(&parent, lo * 32, (hi + 1) * 32)?;
        if n.cluster >= 2 {
            self.free_chain(n.cluster)?;
        }
        self.commit()
    }

    pub fn info(&self) -> VolumeInfo {
        let mut label = [0u8; 12];
        let len = self.label.iter().rposition(|&b| b != b' ').map_or(0, |p| p + 1);
        label[..len].copy_from_slice(&self.label[..len]);
        let mut fs_name = [0u8; 8];
        fs_name[..5].copy_from_slice(b"FAT32");
        VolumeInfo {
            label,
            fs_name,
            cluster_bytes: self.cb() as u32,
            total_clusters: self.clusters,
            free_clusters: self.free,
            serial: self.serial,
        }
    }
}
