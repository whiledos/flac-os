//! FAT32 file system driver for the static kernel.
//!
//! The C kernel sees this crate through the `fat32_*` functions below, which
//! match the `FS_DRIVER` table in `include/fs.h`.

#![no_std]

extern crate alloc;

mod fat;
mod sys;

use alloc::boxed::Box;
use core::ffi::{c_char, c_void, CStr};
use core::sync::atomic::Ordering;

use fat::*;

type DirCb = extern "C" fn(*mut c_void, *const FileInfo, *const c_char) -> i32;

fn path_arg<'a>(p: *const c_char) -> R<&'a str> {
    if p.is_null() {
        return Err(ST_INVALID);
    }
    unsafe { CStr::from_ptr(p) }.to_str().map_err(|_| ST_INVALID)
}

fn volume<'a>(p: *mut c_void) -> R<&'a mut Fat32> {
    if p.is_null() {
        Err(ST_INVALID)
    } else {
        Ok(unsafe { &mut *(p as *mut Fat32) })
    }
}

fn status<T>(r: R<T>) -> i32 {
    match r {
        Ok(_) => ST_OK,
        Err(e) => e,
    }
}

#[no_mangle]
pub extern "C" fn fat32_mount(ops: *const BlockOps, out: *mut *mut c_void) -> i32 {
    if ops.is_null() || out.is_null() {
        return ST_INVALID;
    }
    match Fat32::mount(unsafe { &*ops }) {
        Ok(fs) => {
            unsafe { *out = Box::into_raw(Box::new(fs)) as *mut c_void };
            ST_OK
        }
        Err(e) => e,
    }
}

#[no_mangle]
pub extern "C" fn fat32_set_clock(date: u16, time: u16) {
    NOW_DATE.store(date, Ordering::Relaxed);
    NOW_TIME.store(time, Ordering::Relaxed);
}

#[no_mangle]
pub extern "C" fn fat32_stat(vol: *mut c_void, path: *const c_char, out: *mut FileInfo) -> i32 {
    status((|| {
        let fs = volume(vol)?;
        let info = fs.stat(path_arg(path)?)?;
        if out.is_null() {
            return Err(ST_INVALID);
        }
        unsafe { *out = info };
        Ok(())
    })())
}

#[no_mangle]
pub extern "C" fn fat32_list(vol: *mut c_void, path: *const c_char, cb: DirCb, cbctx: *mut c_void) -> i32 {
    status((|| {
        let fs = volume(vol)?;
        let entries = fs.list(path_arg(path)?)?;
        for (name, info) in entries {
            let mut bytes = name.into_bytes();
            bytes.push(0);
            if cb(cbctx, &info, bytes.as_ptr() as *const c_char) != 0 {
                break;
            }
        }
        Ok(())
    })())
}

#[no_mangle]
pub extern "C" fn fat32_read(
    vol: *mut c_void,
    path: *const c_char,
    off: u64,
    buf: *mut u8,
    len: usize,
    done: *mut usize,
) -> i32 {
    status((|| {
        let fs = volume(vol)?;
        if buf.is_null() && len != 0 {
            return Err(ST_INVALID);
        }
        let slice = if len == 0 { &mut [][..] } else { unsafe { core::slice::from_raw_parts_mut(buf, len) } };
        let n = fs.read(path_arg(path)?, off, slice)?;
        if !done.is_null() {
            unsafe { *done = n };
        }
        Ok(())
    })())
}

#[no_mangle]
pub extern "C" fn fat32_write(
    vol: *mut c_void,
    path: *const c_char,
    off: u64,
    buf: *const u8,
    len: usize,
    done: *mut usize,
) -> i32 {
    status((|| {
        let fs = volume(vol)?;
        if buf.is_null() && len != 0 {
            return Err(ST_INVALID);
        }
        let slice = if len == 0 { &[][..] } else { unsafe { core::slice::from_raw_parts(buf, len) } };
        let n = fs.write(path_arg(path)?, off, slice)?;
        if !done.is_null() {
            unsafe { *done = n };
        }
        Ok(())
    })())
}

#[no_mangle]
pub extern "C" fn fat32_create(vol: *mut c_void, path: *const c_char, is_dir: i32) -> i32 {
    status((|| volume(vol)?.create(path_arg(path)?, is_dir != 0))())
}

#[no_mangle]
pub extern "C" fn fat32_remove(vol: *mut c_void, path: *const c_char) -> i32 {
    status((|| volume(vol)?.remove(path_arg(path)?))())
}

#[no_mangle]
pub extern "C" fn fat32_truncate(vol: *mut c_void, path: *const c_char, size: u64) -> i32 {
    status((|| volume(vol)?.truncate(path_arg(path)?, size))())
}

#[no_mangle]
pub extern "C" fn fat32_rename(vol: *mut c_void, from: *const c_char, to: *const c_char) -> i32 {
    status((|| volume(vol)?.rename(path_arg(from)?, path_arg(to)?))())
}

#[no_mangle]
pub extern "C" fn fat32_info(vol: *mut c_void, out: *mut VolumeInfo) -> i32 {
    status((|| {
        let fs = volume(vol)?;
        if out.is_null() {
            return Err(ST_INVALID);
        }
        unsafe { *out = fs.info() };
        Ok(())
    })())
}
