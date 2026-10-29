#!/usr/bin/env python3
"""Runs the Vivid boot disk in VMware Workstation / Player instead of QEMU.

    python build.py vmware        # build, then create build/vivid.vmx + build/static.vmdk and start the VM

The raw disk image (build/static.img) is wrapped by a tiny "monolithicFlat" VMDK descriptor, so nothing is
copied or converted. The VM is UEFI (Limine boots from the ESP), 256 MB, one PS/2 keyboard/mouse (the VMware
backdoor gives the absolute pointer), an Intel e1000 on NAT (the kernel asks DHCP for its address) and COM1
logged to build/serial.log. Video is VMware SVGA with the firmware's GOP framebuffer: the resolution is
whatever the UEFI firmware picks (the Bochs-only mode switch in Settings is not available there).
"""
import os
import shutil
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
BUILD = ROOT / "build"

CANDIDATES = [
    r"%ProgramFiles(x86)%\VMware\VMware Workstation",
    r"%ProgramFiles%\VMware\VMware Workstation",
    r"%ProgramFiles(x86)%\VMware\VMware Player",
    r"%ProgramFiles%\VMware\VMware Player",
]


def find_vmware():
    """Returns (vmware.exe, vmrun.exe-or-None) or None."""
    dirs = [os.path.expandvars(c) for c in CANDIDATES]
    for d in dirs:
        exe = Path(d) / "vmware.exe"
        if exe.exists():
            vmrun = Path(d) / "vmrun.exe"
            return str(exe), str(vmrun) if vmrun.exists() else None
    found = shutil.which("vmware") or shutil.which("vmware.exe")
    return (found, shutil.which("vmrun")) if found else None


def write_vmdk(img):
    sectors = img.stat().st_size // 512
    heads, spt = 16, 63
    cyl = max(1, sectors // (heads * spt))
    desc = (
        "# Disk DescriptorFile\nversion=1\nCID=fffffffe\nparentCID=ffffffff\ncreateType=\"monolithicFlat\"\n\n"
        "# Extent description\nRW %d FLAT \"%s\" 0\n\n"
        "# The Disk Data Base\n#DDB\n\n"
        "ddb.virtualHWVersion = \"19\"\nddb.adapterType = \"ide\"\n"
        "ddb.geometry.cylinders = \"%d\"\nddb.geometry.heads = \"%d\"\nddb.geometry.sectors = \"%d\"\n"
    ) % (sectors, img.name, cyl, heads, spt)
    path = BUILD / "static.vmdk"
    path.write_text(desc, encoding="ascii", newline="\n")
    return path


def write_vmx():
    vmx = BUILD / "vivid.vmx"
    lines = [
        '.encoding = "UTF-8"',
        'config.version = "8"',
        'virtualHW.version = "19"',
        'displayName = "Vivid OS"',
        'guestOS = "other-64"',
        'firmware = "efi"',
        'uefi.secureBoot.enabled = "FALSE"',
        'memsize = "256"',
        'numvcpus = "1"',
        'ide0:0.present = "TRUE"',
        'ide0:0.deviceType = "disk"',
        'ide0:0.fileName = "static.vmdk"',
        'ethernet0.present = "TRUE"',
        'ethernet0.connectionType = "nat"',
        'ethernet0.virtualDev = "e1000"',
        'ethernet0.addressType = "generated"',
        'usb.present = "FALSE"',
        'ehci.present = "FALSE"',
        'sound.present = "FALSE"',
        'floppy0.present = "FALSE"',
        'serial0.present = "TRUE"',
        'serial0.fileType = "file"',
        'serial0.fileName = "serial.log"',
        'mks.enable3d = "FALSE"',
        'tools.syncTime = "FALSE"',
        'gui.exitAtPowerOff = "TRUE"',
        'gui.fullScreenAtPowerOn = "FALSE"',
        'pciBridge0.present = "TRUE"',
    ]
    vmx.write_text("\n".join(lines) + "\n", encoding="utf-8", newline="\n")
    return vmx


def run():
    found = find_vmware()
    if not found:
        print("VMware Workstation/Player was not found (looked in Program Files and PATH).")
        return 3
    img = BUILD / "static.img"
    if not img.exists():
        sys.exit("error: build/static.img is missing - build first")
    for stale in BUILD.glob("*.lck"):                       # left behind by a crashed VM
        shutil.rmtree(stale, ignore_errors=True)
    write_vmdk(img)
    vmx = write_vmx()
    exe, vmrun = found
    print("starting %s in %s" % (vmx.name, exe))
    if vmrun:
        return subprocess.run([vmrun, "-T", "ws", "start", str(vmx), "gui"]).returncode
    return subprocess.run([exe, "-x", str(vmx)]).returncode


if __name__ == "__main__":
    sys.exit(run())
