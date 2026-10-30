#!/usr/bin/env python3
"""Build system for the FlacOS (C + Rust kernel, FAT32 boot disk, QEMU).

    python build.py            build kernel + disk image
    python build.py run        build and start QEMU (window)
    python build.py run -s     ... with the serial console attached to this terminal
    python build.py setup       also build build/setup.img, the FlacOS Setup disk (boots straight into the installer; run.bat setup)
    python build.py clean

Tools (clang, ld.lld, cargo, qemu) are looked up on PATH, then in the scoop
install directories.
"""
import os
import re
import shutil
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent
KERNEL = ROOT / "static"
BUILD = ROOT / "build"
OBJ = BUILD / "obj"
sys.path.insert(0, str(ROOT / "tools"))

SCOOP = Path(os.environ.get("SCOOP", Path.home() / "scoop"))
TOOL_DIRS = [
    SCOOP / "apps" / "llvm" / "current" / "bin",
    SCOOP / "apps" / "qemu" / "current",
    SCOOP / "persist" / "rustup" / ".cargo" / "bin",
    Path.home() / ".cargo" / "bin",
]

DISK_SECTORS = 64 * 1024 * 2  # 64 MiB
STATIC_VERSION = "0.1.0"      # keep in sync with static/include/types.h
ELFOSABI_FLAC = 0x56         # keep in sync with static/include/proc.h


def find(name):
    exe = name + (".exe" if os.name == "nt" else "")
    found = shutil.which(name)
    if found:
        return found
    for d in TOOL_DIRS:
        if (d / exe).exists():
            return str(d / exe)
    sys.exit("error: cannot find '%s' (install it, e.g. with scoop)" % name)


def tool_env():
    env = dict(os.environ)
    rup = SCOOP / "persist" / "rustup"
    if (rup / ".cargo").exists():
        env.setdefault("CARGO_HOME", str(rup / ".cargo"))
        env.setdefault("RUSTUP_HOME", str(rup / ".rustup"))
    env["PATH"] = os.pathsep.join([str(d) for d in TOOL_DIRS if d.exists()] + [env.get("PATH", "")])
    return env


def run(cmd, **kw):
    kw.setdefault("env", tool_env())
    r = subprocess.run([str(c) for c in cmd], **kw)
    if r.returncode != 0:
        sys.exit("build failed: %s" % " ".join(str(c) for c in cmd[:2]))


CFLAGS = [
    "--target=x86_64-unknown-none-elf", "-std=gnu11", "-O2", "-g0",
    "-ffreestanding", "-fno-stack-protector", "-fno-pic", "-fno-pie", "-fno-common",
    "-mcmodel=kernel", "-mno-red-zone", "-mgeneral-regs-only",
    "-fno-omit-frame-pointer", "-fno-asynchronous-unwind-tables",
    "-Wall", "-Wextra", "-Wno-unused-parameter", "-Werror=implicit-function-declaration",
    "-I", str(KERNEL / "include"), "-I", str(KERNEL / "subsys"),
]

USER = ROOT / "user"
SYSTEM_APPS = {"desktop"}          # installed under /usr/bin, everything else in /bin


def build_user():
    """Builds the user SDK objects and every user/apps/*.c into an ELF. Returns {name: path}."""
    clang, lld = find("clang"), find("ld.lld")
    flags = [f for f in CFLAGS if f != "-mcmodel=kernel"] + ["-mcmodel=small", "-I", str(USER / "include"),
                                                              "-I", str(USER / "lib")]
    headers = list((KERNEL / "include").glob("*.h")) + list((USER / "include").glob("*.h")) + list((USER / "lib").glob("*.h"))
    newest = max(p.stat().st_mtime for p in headers)
    uobj = BUILD / "uobj"
    uobj.mkdir(parents=True, exist_ok=True)

    def compile_one(src, out):
        if out.exists() and out.stat().st_mtime > max(src.stat().st_mtime, newest):
            return
        print("  UCC ", src.relative_to(ROOT))
        extra = ["-x", "assembler-with-cpp"] if src.suffix == ".S" else []
        run([clang, *flags, *extra, "-c", src, "-o", out])

    libsrc = sorted((USER / "lib").glob("*.c")) + sorted((USER / "lib").glob("*.S")) + \
        [KERNEL / "rtl" / "string.c", KERNEL / "rtl" / "format.c"]
    libobjs = []
    for s in libsrc:
        o = uobj / (s.stem + s.suffix.replace(".", "_") + ".o")
        compile_one(s, o)
        libobjs.append(o)

    out_dir = BUILD / "user"
    out_dir.mkdir(exist_ok=True)
    result = {}
    for app in sorted((USER / "apps").glob("*.c")):
        o = uobj / ("app_" + app.stem + ".o")
        compile_one(app, o)
        exe = out_dir / app.stem
        run([lld, "-nostdlib", "-static", "-N", "-T", USER / "user.ld", "-o", exe, *libobjs, o])
        data = bytearray(exe.read_bytes())
        data[7] = ELFOSABI_FLAC                 # e_ident[EI_OSABI]: the kernel runs everything without it as a Linux program
        exe.write_bytes(data)
        result[app.stem] = exe
    return result


def build_musl():
    """Builds user/linux/musl/*.c with a real libc: zig cc -target x86_64-linux-musl -static (skipped without zig). Returns {name: path}."""
    src_dir = USER / "linux" / "musl"
    zig = shutil.which("zig")
    if not src_dir.exists() or not zig:
        return {}
    out_dir = BUILD / "musl"
    out_dir.mkdir(parents=True, exist_ok=True)
    result = {}
    for src in sorted(src_dir.glob("*.c")):
        exe = out_dir / src.stem
        if not exe.exists() or exe.stat().st_mtime < src.stat().st_mtime:
            print("  ZCC ", src.relative_to(ROOT))
            run([zig, "cc", "-target", "x86_64-linux-musl", "-static", "-O2", "-s", src, "-o", exe])
        result[src.stem] = exe
    return result


def build_linux():
    """Builds user/linux/*.c as plain static Linux executables (no FlacOS SDK, no OSABI marker). Returns {name: path}."""
    src_dir = USER / "linux"
    if not src_dir.exists():
        return {}
    clang, lld = find("clang"), find("ld.lld")
    flags = ["--target=x86_64-unknown-none-elf", "-std=gnu11", "-O2", "-g0", "-ffreestanding", "-fno-stack-protector",
             "-fno-pic", "-fno-pie", "-fno-asynchronous-unwind-tables", "-Wall", "-Wextra"]
    uobj = BUILD / "lobj"
    uobj.mkdir(parents=True, exist_ok=True)
    out_dir = BUILD / "linux"
    out_dir.mkdir(exist_ok=True)
    result = {}
    for src in sorted(src_dir.glob("*.c")):
        o = uobj / (src.stem + ".o")
        exe = out_dir / src.stem
        print("  LCC ", src.relative_to(ROOT))
        pie = src.stem.endswith("pie")                       # lpie.c: static PIE, loaded by the kernel at 0x400000
        run([clang, *flags, "-fPIE" if pie else "-fno-pie", "-c", src, "-o", o])
        link = ["-pie", "--no-dynamic-linker"] if pie else ["-static", "--image-base=0x400000"]
        run([lld, "-nostdlib", *link, "-z", "max-page-size=0x1000", "-z", "norelro", "-o", exe, o])
        result[src.stem] = exe
    return result


def build_c():
    clang = find("clang")
    sources = sorted(p for p in KERNEL.rglob("*") if p.suffix in (".c", ".S") and "fat32rs" not in p.parts)
    newest_header = max(p.stat().st_mtime for p in (KERNEL / "include").iterdir())
    newest_header = max(newest_header, (KERNEL / "hal" / "font8x8.h").stat().st_mtime)
    objs = []
    for src in sources:
        obj = OBJ / (str(src.relative_to(KERNEL)).replace(os.sep, "_") + ".o")
        objs.append(obj)
        if obj.exists() and obj.stat().st_mtime > max(src.stat().st_mtime, newest_header):
            continue
        obj.parent.mkdir(parents=True, exist_ok=True)
        print("  CC  ", src.relative_to(ROOT))
        extra = ["-x", "assembler-with-cpp"] if src.suffix == ".S" else []
        run([clang, *CFLAGS, *extra, "-c", src, "-o", obj])
    return objs


def build_rust():
    print("  CARGO static_fat32")
    cargo = find("cargo")
    run([cargo, "build", "--release", "--target-dir", BUILD / "rust"], cwd=KERNEL / "fat32rs")
    lib = BUILD / "rust" / "x86_64-unknown-none" / "release" / "libstatic_fat32.a"
    if not lib.exists():
        sys.exit("error: Rust library was not produced")
    return lib


def link(objs, rustlib):
    out = BUILD / "static.sys"
    print("  LD  ", out.relative_to(ROOT))
    run([find("ld.lld"), "-nostdlib", "-static", "-z", "max-page-size=0x1000", "--gc-sections",
         "-T", KERNEL / "linker.ld", "-o", out, *objs, rustlib])
    return out


LIMINE_CONF = """\
# Limine boot configuration for FlacOS
timeout: 0
quiet: yes

/FlacOS
    protocol: limine
    comment: static kernel
    path: boot():/boot/static.sys
    resolution: 1280x800x32
"""

README = b"""Welcome to FlacOS.

This is your home directory (/home/admin) on the system volume.
Try:   ls -l   cat readme.txt   echo hello > hi.txt   grep -n FlacOS readme.txt
       tree /   fastfetch   free -h   df -h   lsobj   help
"""

SESSION = "desktop"                # "desktop" starts the GUI, "console" the text shell (--session console)


def system_ini(session=None):
    return ("; FlacOS system configuration\n[boot]\nkernel=/boot/static.sys\n"
            "console=framebuffer,serial\nsession=%s\n" % (session or SESSION)).encode()

HOSTNAME = b"flac\n"

MOTD = b"""
Welcome to FlacOS %s (x86_64)

 * Commands are Linux-like and the shell is a zsh-style one.
 * Type 'help' for the list, press Tab to complete, Up/Down for history.
""" % STATIC_VERSION.encode()

SYSTEM_ZSHRC = b"""# /etc/zshrc - system-wide zsh startup
alias ll='ls -l'
alias la='ls -la'
alias l='ls -lh'
alias ..='cd ..'
alias ...='cd ../..'
alias h=history
alias cls=clear
"""

USER_ZSHRC = b"""# ~/.zshrc - personal zsh startup (alias, export, PROMPT=...)
export EDITOR=none
# PROMPT='%F{green}%n%f in %F{cyan}%~%f %# '
"""


def roots_bin():
    """The TLS trust store (Mozilla roots, tools/ca/cacert.pem) in the format the browser loads."""
    import mkroots
    out = BUILD / "roots.bin"
    mkroots.convert(ROOT / "tools" / "ca" / "cacert.pem", out)
    return out.read_bytes()


def chime_wav():
    """A short two-note chime (22.05 kHz, 16-bit, mono) for /usr/share/sounds/chime.wav, made from sine waves."""
    import io, math, struct, wave
    rate, out = 22050, []
    for freq, secs in ((660.0, 0.18), (880.0, 0.32)):
        n = int(rate * secs)
        for i in range(n):
            env = min(1.0, i / 300.0) * min(1.0, (n - i) / 2500.0)
            out.append(int(9000 * env * math.sin(2 * math.pi * freq * i / rate)))
    buf = io.BytesIO()
    with wave.open(buf, "wb") as w:
        w.setnchannels(1); w.setsampwidth(2); w.setframerate(rate)
        w.writeframes(struct.pack("<%dh" % len(out), *out))
    return buf.getvalue()


def netsurf_files():
    """NetSurf (tools/netsurf/build.py) and its resources for the image: ({image path: bytes}, executable or None)."""
    exe = BUILD / "netsurf" / "netsurf"
    res = ROOT / "third_party" / "netsurf" / "netsurf" / "resources"
    if not exe.exists() or not res.exists():
        return {}, None
    base = "/usr/share/netsurf/"
    files = {}
    for n in ("adblock.css", "default.css", "internal.css", "quirks.css", "netsurf.png", "favicon.png"):
        files[base + n] = (res / n).read_bytes()
    for n in ("credits.html", "licence.html", "welcome.html"):
        files[base + n] = (res / "en" / n).read_bytes()
    # Google's results page needs JavaScript; DuckDuckGo's HTML version works without it
    files[base + "welcome.html"] = (files[base + "welcome.html"].replace(b"https://www.google.co.uk/search", b"https://html.duckduckgo.com/html/")
                                    .replace(b'value="Google Search" name="btnG"', b'value="Search" name="btnG"'))
    files[base + "user.css"] = b""
    msgs = {}
    for line in (res / "FatMessages").read_text(encoding="utf-8").splitlines():     # en.<platform>.Key:Value, "fb" overrides "all"
        m = re.match(r"^en\.(all|fb)\.([^:]+):(.*)$", line)
        if m and (m.group(1) == "fb" or m.group(2) not in msgs):
            msgs[m.group(2)] = m.group(3)
    files[base + "Messages"] = "".join("%s:%s\n" % kv for kv in msgs.items()).encode("utf-8")
    return files, exe


def build_image(kernel, apps, extra=None, out="static.img", session=None):
    """out: the disk image in build/; session "setup" makes the setup disk (the installer starts instead of the desktop)."""
    import mkimage
    print("  IMG ", (BUILD / out).relative_to(ROOT))

    # Settings and documents live in /home/admin: carry them over from the previous image instead of wiping them
    import fatread
    keep_files, keep_dirs = fatread.extract_tree(BUILD / out, "/home/admin") if out == "static.img" else ({}, [])
    if keep_files:
        print("  KEEP %d file(s) from /home/admin" % len(keep_files))

    def make(part_sectors):
        img = mkimage.Fat32Image(part_sectors, label="FLACOS")
        efi = (ROOT / "boot" / "limine" / "BOOTX64.EFI").read_bytes()
        img.add_file("/EFI/BOOT/BOOTX64.EFI", efi)
        img.add_file("/EFI/BOOT/limine.conf", LIMINE_CONF.encode())
        img.add_file("/limine.conf", LIMINE_CONF.encode())
        img.add_file("/boot/static.sys", kernel.read_bytes())
        img.add_file("/etc/flac/system.ini", system_ini(session))
        for path, data in (extra or {}).items():
            img.add_file(path, data)
        img.add_file("/etc/ssl/roots.bin", roots_bin())
        img.add_file("/etc/flac/users.ini", b"[admin]\nuid=1000\nsalt=\nhash=\nhome=/home/admin\n\n")     # accounts; passwords are added with `passwd`
        img.add_file("/etc/passwd", b"admin:x:1000:1000:admin:/home/admin:/bin/zsh\n")
        img.add_file("/usr/share/sounds/chime.wav", chime_wav())
        for name, path in apps.items():
            img.add_file(("/usr/bin/" if name in SYSTEM_APPS else "/bin/") + name, path.read_bytes())
        img.add_file("/etc/hostname", HOSTNAME)
        img.add_file("/etc/motd", MOTD)
        img.add_file("/etc/zshrc", SYSTEM_ZSHRC)
        for font in sorted((USER / "fonts").glob("*.fnt")) + sorted((BUILD / "fonts_win").glob("*.fnt")):     # fonts_win: baked from this PC's Windows fonts, never committed
            img.add_file("/usr/share/fonts/" + font.name, font.read_bytes())
        img.add_file("/usr/share/icons/icons.pak", (USER / "icons" / "icons.pak").read_bytes())
        for wp in sorted((USER / "wallpapers").glob("*.jpg")):
            img.add_file("/usr/share/wallpapers/" + wp.name, wp.read_bytes())
        img.mkdir("/var/log")
        if "/home/admin/readme.txt" not in keep_files: img.add_file("/home/admin/readme.txt", README)
        if "/home/admin/.zshrc" not in keep_files: img.add_file("/home/admin/.zshrc", USER_ZSHRC)
        img.mkdir("/home/admin/Documents")
        for d in keep_dirs: img.mkdir(d)
        for path, data in keep_files.items(): img.add_file(path, data)          # the user's own files win
        img.mkdir("/bin")
        img.mkdir("/tmp")
        img.mkdir("/mnt")
        return img

    mkimage.write_disk(BUILD / out, make, DISK_SECTORS)


def build(setup=False):
    BUILD.mkdir(exist_ok=True)
    if os.name == "nt":                                  # optional: Segoe UI, Arial, Calibri, Tahoma from this PC (tools/genfont_win.py)
        try:
            import genfont_win
            fams = genfont_win.bake_all()
            if fams: print("  FONT Windows fonts: " + ", ".join(fams))
        except Exception as e:
            print("  FONT Windows fonts skipped (%s)" % e)
    objs = build_c()
    lib = build_rust()
    kernel = link(objs, lib)
    apps = build_user()
    apps.update(build_linux())
    apps.update(build_musl())
    ns_files, ns_exe = netsurf_files()
    if ns_exe:
        apps["netsurf"] = ns_exe
    build_image(kernel, apps, ns_files)
    if setup:
        build_image(kernel, apps, ns_files, out="setup.img", session="setup")
    print("ok: %s (%d KiB)" % (kernel.relative_to(ROOT), kernel.stat().st_size // 1024))


def make_target():
    """A blank disk the size of the system disk: the installer writes the new system to it."""
    BUILD.mkdir(exist_ok=True)
    target = BUILD / "target.img"
    if not target.exists():
        with open(target, "wb") as f:
            f.truncate(int(os.environ.get("FLAC_TARGET_MB", "64")) * 1024 * 1024)
        print("created", target.relative_to(ROOT))


def qemu_args(headless=False, serial="stdio", extra=None):
    qemu_exe = find("qemu-system-x86_64")
    share = Path(qemu_exe).parent / "share"
    code = share / "edk2-x86_64-code.fd"
    vars_src = share / "edk2-i386-vars.fd"
    if not code.exists() or not vars_src.exists():
        sys.exit("error: OVMF firmware not found in %s" % share)
    vars_dst = BUILD / "ovmf_vars.fd"
    if not vars_dst.exists():
        shutil.copy(vars_src, vars_dst)
    accel = os.environ.get("STATIC_ACCEL", "tcg")          # "whpx" = Windows Hypervisor Platform (much faster)
    accel_args = ["-accel", "whpx,kernel-irqchip=off"] if accel == "whpx" else []
    args = [
        qemu_exe, *accel_args, "-machine", "pc", "-m", "256M", "-cpu", "qemu64,-svm",
        "-drive", "if=pflash,format=raw,readonly=on,file=%s" % code,
        "-drive", "if=pflash,format=raw,file=%s" % vars_dst,
        "-drive", "file=%s,format=raw,if=ide,index=0" % (BUILD / {"installed": "target.img", "setup": "setup.img"}.get(os.environ.get("FLAC_MODE"), "static.img")),
        "-netdev", "user,id=net0", "-device", "e1000,netdev=net0",
        # QEMU refreshes the display at 30 Hz by default no matter how fast the guest draws: that was the "30 Hz" look
        "-vga", "none", "-device", "virtio-vga,xres=1280,yres=800",
    ]
    # sound: an AC97 card; FLAC_AUDIO=wav:FILE records to a WAV file (tests), =none silences it, default is the host speakers
    audio = os.environ.get("FLAC_AUDIO", "dsound" if os.name == "nt" else "none")
    if audio.startswith("wav:"):
        backend = "wav,id=snd0,path=%s" % audio[4:]
    else:
        backend = "%s,id=snd0" % audio
    args += ["-audiodev", backend, "-device", "AC97,audiodev=snd0"]
    if os.environ.get("FLAC_MODE") in ("install", "setup"):   # a blank second disk to install onto
        make_target()
        args += ["-drive", "file=%s,format=raw,if=ide,index=1" % (BUILD / "target.img")]
    args += ["-display", "none", "-no-reboot"] if headless else ["-name", "FlacOS"]
    if serial:
        args += ["-serial", serial]
    return args + (extra or [])


def main():
    global SESSION
    if "--session" in sys.argv:
        SESSION = sys.argv[sys.argv.index("--session") + 1]
        del sys.argv[sys.argv.index("--session"):sys.argv.index("--session") + 2]
    cmd = sys.argv[1] if len(sys.argv) > 1 else "build"
    if cmd == "clean":
        shutil.rmtree(BUILD, ignore_errors=True)
        return
    if cmd == "mktarget":
        make_target()
        return
    if cmd == "isinstalled":                      # exit status 0 when build/target.img holds a finished installation
        import fatread
        files, _ = fatread.extract_tree(BUILD / "target.img", "/etc/flac")
        sys.exit(0 if "/etc/flac/installed" in files else 1)
    if cmd not in ("build", "run", "vmware", "setup"):
        sys.exit(__doc__)
    build(setup=cmd == "setup")
    if cmd == "vmware":
        sys.path.insert(0, str(ROOT / "tools"))
        import vmware
        sys.exit(vmware.run())
    if cmd == "run":
        serial = "stdio" if "-s" in sys.argv else None
        for accel in (["whpx", "tcg"] if os.name == "nt" else ["tcg"]):       # hardware acceleration first
            os.environ["STATIC_ACCEL"] = accel
            if subprocess.run(qemu_args(serial=serial), env=tool_env()).returncode == 0:
                break
            print("accelerator '%s' unavailable, trying the next one" % accel)


if __name__ == "__main__":
    main()
