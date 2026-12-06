#!/usr/bin/env python3
"""
Packages a complete, offline-ready Fortnite 3.6 (CL-4016789) iOS .ipa for Fortnite-Offline-Server:
  1. Injects LC_LOAD_DYLIB (@executable_path/Frameworks/fnredir.dylib) into FortniteClient.
  2. Embeds ios/fnredir.dylib + fnredir.ini pointing to your local PC backend (no Epic Games login).
  3. Merges the full 3.6 iOS build files (fortnitegame_sf_metal.metallib + pakchunk0..2) into
     cookeddata/fortnitegame/content/ (lowercase paths for iOS APFS) and removes cloudcontent.json.
  4. Patches Info.plist for modern iOS LAN access (ATS, Local Network, Files app editing).
  5. Strips stale _CodeSignature / SC_Info so any iOS signer (Sideloadly, AltStore, SideStore,
     Feather, Xcode) produces a clean signature.

Usage:
  python ios/build-ipa.py ^
    --ipa "C:\\Users\\jj\\Downloads\\Fortnite Release-3.6-CL-4016789.ipa" ^
    --build-zip "C:\\Users\\jj\\Downloads\\3.6-CL-4016789-IOS.zip" ^
    --target "http://192.168.1.222:5595" ^
    --out "C:\\Users\\jj\\Fortnite-Offline-Server-PS4-PS5-PC\\ios\\Fortnite-3.6-Offline-iOS.ipa"
"""

import argparse
import os
import plistlib
import struct
import sys
import time
import zipfile
from pathlib import Path

DYLIB_INSTALL_NAME = "@executable_path/Frameworks/fnredir.dylib"
LC_LOAD_DYLIB = 0xC


def inject_load_dylib(macho_bytes: bytes, install_name: str) -> bytes:
    """Appends an LC_LOAD_DYLIB command into the Mach-O 64-bit header zero padding."""
    buf = bytearray(macho_bytes)
    magic, cputype, cpusubtype, filetype, ncmds, sizeofcmds, flags, reserved = struct.unpack_from("<IIIIIIII", buf, 0)
    if magic != 0xFEEDFACF:
        raise ValueError(f"Expected 64-bit little-endian Mach-O (0xfeedfacf), got {hex(magic)}")

    # Check if already injected & locate first section file offset
    off = 32
    first_sect_off = None
    for _ in range(ncmds):
        cmd, cmdsize = struct.unpack_from("<II", buf, off)
        if cmd in (LC_LOAD_DYLIB, 0x18, 0x80000018):
            stroff = struct.unpack_from("<I", buf, off + 8)[0]
            existing = bytes(buf[off + stroff : off + cmdsize]).split(b"\x00", 1)[0].decode("utf-8", "ignore")
            if existing == install_name:
                print(f"  [mach-o] {install_name} already present, skipping injection")
                return bytes(buf)
        elif cmd == 0x19:  # LC_SEGMENT_64
            nsects = struct.unpack_from("<I", buf, off + 64)[0]
            soff = off + 72
            for _ in range(nsects):
                sect_off = struct.unpack_from("<I", buf, soff + 48)[0]
                if sect_off > 0 and (first_sect_off is None or sect_off < first_sect_off):
                    first_sect_off = sect_off
                soff += 80
        off += cmdsize

    name_bytes = install_name.encode("utf-8") + b"\x00"
    raw_size = 24 + len(name_bytes)
    cmdsize = (raw_size + 7) & ~7  # 8-byte aligned

    insert_at = 32 + sizeofcmds
    if first_sect_off is None or insert_at + cmdsize > first_sect_off:
        raise RuntimeError(f"Not enough header padding: need {cmdsize}, free {(first_sect_off or 0) - insert_at}")
    if any(b != 0 for b in buf[insert_at : insert_at + cmdsize]):
        raise RuntimeError("Header padding after load commands is not zeroed")

    # struct dylib_command: cmd, cmdsize, name.offset(24), timestamp(2), current_version(1.0.0), compat_version(1.0.0)
    lc = struct.pack("<IIIIII", LC_LOAD_DYLIB, cmdsize, 24, 2, 0x00010000, 0x00010000) + name_bytes
    lc = lc.ljust(cmdsize, b"\x00")
    buf[insert_at : insert_at + cmdsize] = lc

    # Update header ncmds and sizeofcmds
    struct.pack_into("<II", buf, 16, ncmds + 1, sizeofcmds + cmdsize)
    print(f"  [mach-o] Injected LC_LOAD_DYLIB ({cmdsize} bytes): {install_name}")
    return bytes(buf)


def patch_info_plist(raw_plist: bytes, display_name: str) -> bytes:
    pl = plistlib.loads(raw_plist)
    pl["CFBundleDisplayName"] = display_name
    # Allow cleartext HTTP to local PC backend (192.168.x.x:5595)
    pl["NSAppTransportSecurity"] = {"NSAllowsArbitraryLoads": True}
    # Required on iOS 14+ to connect to LAN devices
    pl["NSLocalNetworkUsageDescription"] = (
        "Fortnite Offline Server necesita acceso a la red local para conectar con el servidor en tu PC."
    )
    # Expose Documents/ in the iOS Files app so the user can edit fnredir.ini and read fnredir.log
    pl["UIFileSharingEnabled"] = True
    pl["LSSupportsOpeningDocumentsInPlace"] = True
    # Remove push notification background mode (frequently rejected when signing with free Apple IDs)
    pl.pop("UIBackgroundModes", None)
    return plistlib.dumps(pl, fmt=plistlib.FMT_BINARY)


def make_fnredir_ini(target: str) -> bytes:
    lines = [
        "# Fortnite Offline Server (iOS) redirector config",
        "# Puedes editar este archivo desde la app Archivos -> En mi iPhone -> Fortnite 3.6",
        f"target={target}",
        "host=.epicgames.com",
        "host=.epicgames.net",
        "host=.fortnite.com",
        "host=.unrealengine.com",
        "",
    ]
    return "\n".join(lines).encode("utf-8")


def main():
    ap = argparse.ArgumentParser(description="Build offline-ready Fortnite 3.6 iOS IPA")
    ap.add_argument("--ipa", required=True, help="Path to original decrypted Fortnite 3.6 .ipa")
    ap.add_argument("--build-zip", required=True, help="Path to 3.6-CL-4016789-IOS.zip build files")
    ap.add_argument("--dylib", default=str(Path(__file__).resolve().parent / "fnredir.dylib"), help="Path to fnredir.dylib")
    ap.add_argument("--target", default="http://192.168.1.222:5595", help="Local PC server URL (e.g. http://192.168.1.222:5595)")
    ap.add_argument("--name", default="Fortnite 3.6", help="App display name on iOS home screen")
    ap.add_argument("--out", required=True, help="Output .ipa path")
    ap.add_argument("--store-paks", action="store_true", help="Store merged .pak/.metallib uncompressed (faster, larger IPA)")
    args = ap.parse_args()

    t0 = time.time()
    dylib_bytes = Path(args.dylib).read_bytes()
    out_path = Path(args.out)
    out_path.parent.mkdir(parents=True, exist_ok=True)
    tmp_path = out_path.with_suffix(".ipa.tmp")

    app_prefix = "Payload/FortniteClient.app/"
    skip_exact = {
        f"{app_prefix}cloudcontent.json",
        f"{app_prefix}CrackerXI",
    }
    skip_prefixes = (
        f"{app_prefix}_CodeSignature/",
        f"{app_prefix}SC_Info/",
    )

    print(f"Packaging {out_path} ...")
    with zipfile.ZipFile(args.ipa, "r") as z_in, \
         zipfile.ZipFile(args.build_zip, "r") as z_build, \
         zipfile.ZipFile(tmp_path, "w", compression=zipfile.ZIP_DEFLATED, compresslevel=1) as z_out:

        written = set()

        # 1. Copy and patch base IPA entries
        for info in z_in.infolist():
            name = info.filename
            if name in skip_exact or name.startswith(skip_prefixes):
                print(f"  [skip] {name}")
                continue

            if name.endswith("/"):
                z_out.writestr(info, b"")
                written.add(name)
                continue

            data = z_in.read(name)
            if name == f"{app_prefix}FortniteClient":
                data = inject_load_dylib(data, DYLIB_INSTALL_NAME)
            elif name == f"{app_prefix}Info.plist":
                data = patch_info_plist(data, args.name)
                print(f"  [plist] Patched Info.plist (ATS, LocalNetwork, FileSharing, name={args.name!r})")

            zi = zipfile.ZipInfo(name, date_time=info.date_time)
            zi.external_attr = info.external_attr
            zi.compress_type = zipfile.ZIP_DEFLATED
            z_out.writestr(zi, data)
            written.add(name)

        # 2. Add Frameworks/fnredir.dylib + fnredir.ini
        fw_dir = f"{app_prefix}Frameworks/"
        if fw_dir not in written:
            z_out.writestr(fw_dir, b"")
            written.add(fw_dir)

        dylib_zi = zipfile.ZipInfo(f"{fw_dir}fnredir.dylib", date_time=(2026, 1, 1, 0, 0, 0))
        dylib_zi.external_attr = 0o100755 << 16
        dylib_zi.compress_type = zipfile.ZIP_DEFLATED
        z_out.writestr(dylib_zi, dylib_bytes)
        written.add(dylib_zi.filename)
        print(f"  [add] {dylib_zi.filename} ({len(dylib_bytes)} bytes)")

        ini_bytes = make_fnredir_ini(args.target)
        ini_zi = zipfile.ZipInfo(f"{app_prefix}fnredir.ini", date_time=(2026, 1, 1, 0, 0, 0))
        ini_zi.external_attr = 0o100644 << 16
        ini_zi.compress_type = zipfile.ZIP_DEFLATED
        z_out.writestr(ini_zi, ini_bytes)
        written.add(ini_zi.filename)
        print(f"  [add] {ini_zi.filename} (target={args.target})")

        # 3. Merge full 3.6 iOS build files into cookeddata/fortnitegame/content/ (lowercase!)
        pak_compress = zipfile.ZIP_STORED if args.store_paks else zipfile.ZIP_DEFLATED
        for info in z_build.infolist():
            if info.is_dir():
                continue
            # Normalize e.g. "3.6-CL-4016789-IOS/FortniteGame/Content/Paks/pakchunk0-iosclient.pak"
            parts = info.filename.replace("\\", "/").split("/")
            low_parts = [p.lower() for p in parts]
            if "fortnitegame" not in low_parts:
                continue
            fg_idx = low_parts.index("fortnitegame")
            rel_lower = "/".join(low_parts[fg_idx:])
            dest_name = f"{app_prefix}cookeddata/{rel_lower}"
            if dest_name in written:
                print(f"  [dup-skip] {dest_name}")
                continue

            print(f"  [merge] {dest_name} ({info.file_size / 1024 / 1024:.1f} MB) ...", flush=True)
            zi = zipfile.ZipInfo(dest_name, date_time=info.date_time)
            zi.external_attr = 0o100644 << 16
            zi.compress_type = pak_compress
            with z_build.open(info, "r") as src, z_out.open(zi, "w") as dst:
                while True:
                    chunk = src.read(4 * 1024 * 1024)
                    if not chunk:
                        break
                    dst.write(chunk)
            written.add(dest_name)

    if out_path.exists():
        out_path.unlink()
    tmp_path.rename(out_path)
    elapsed = time.time() - t0
    size_mb = out_path.stat().st_size / (1024 * 1024)
    print(f"\nDONE: {out_path} ({size_mb:.1f} MB) in {elapsed:.1f}s")


if __name__ == "__main__":
    main()
