#!/usr/bin/env python3
"""
Build and AVB-sign a 64 MiB dual-boot recovery image for SM-X205 (gta8lte).

Combines:
  - 4 KiB 2 MiB-aligned ARM64 relocation stub (boot/reloc.S) + mainline Image
  - 200 KiB padded ums512-samsung-gta8lte.dtb wrapped in DTBO table format
  - Clean recovery DTBO overlay (board ID 0x1100)
  - BusyBox MicroSD dual-boot initramfs
  - AVB 2.0 SHA256_RSA4096 hash footer matching the 64 MiB recovery partition
"""

import argparse
import os
import struct
import subprocess
import sys


REBOOTESCROW_START = 0x81FF0000
RELOC_BASE = 0x80200000
RECOVERY_PART_SIZE = 67108864  # 64 MiB


def main() -> None:
    parser = argparse.ArgumentParser(description="Package SM-X205 mainline recovery image")
    parser.add_argument("--kernel", required=True, help="Path to uncompressed ARM64 Image")
    parser.add_argument("--dtb", required=True, help="Path to compiled ums512-samsung-gta8lte.dtb")
    parser.add_argument("--ramdisk", required=True, help="Path to initramfs cpio.gz")
    parser.add_argument("--recovery-dtbo", required=True, help="Path to clean_recovery_dtbo.img")
    parser.add_argument("--reloc-s", default="boot/reloc.S", help="Path to reloc.S stub")
    parser.add_argument("--avb-key", required=True, help="Path to RSA4096 PEM key for avbtool")
    parser.add_argument("--workdir", default="out", help="Temporary build directory")
    parser.add_argument("--out", default="out/boot-mainline-7.1-recovery.img", help="Output image path")
    parser.add_argument("--cross-compile", default="aarch64-linux-gnu-", help="Cross toolchain prefix")
    args = parser.parse_args()

    os.makedirs(args.workdir, exist_ok=True)
    dtb_spaced = os.path.join(args.workdir, "ums512-samsung-gta8lte-spaced.dtb")
    dtb_wrapped = os.path.join(args.workdir, "mainline_dtb.img")
    reloc_o = os.path.join(args.workdir, "reloc.o")
    reloc_bin = os.path.join(args.workdir, "reloc.bin")
    kernel_reloc = os.path.join(args.workdir, "Image.reloc")

    subprocess.run(
        ["dtc", "-S", "200000", "-I", "dtb", "-O", "dtb", "-o", dtb_spaced, args.dtb],
        check=True,
    )
    subprocess.run(["mkdtboimg", "create", dtb_wrapped, dtb_spaced], check=True)

    subprocess.run([f"{args.cross_compile}as", args.reloc_s, "-o", reloc_o], check=True)
    subprocess.run([f"{args.cross_compile}objcopy", "-O", "binary", reloc_o, reloc_bin], check=True)

    with open(reloc_bin, "rb") as f:
        stub = bytearray(f.read())
    stub += b"\0" * (4096 - len(stub))

    with open(args.kernel, "rb") as f:
        kernel = bytearray(f.read())
    kernel += b"\0" * ((-len(kernel)) % 16)

    syms = {
        line.split()[2]: int(line.split()[0], 16)
        for line in subprocess.check_output([f"{args.cross_compile}nm", reloc_o]).decode().splitlines()
    }
    if syms.get("payload") != 4096:
        sys.exit(f"Unexpected payload offset: {syms.get('payload')}")

    kernel_image_size = struct.unpack("<Q", kernel[16:24])[0]
    struct.pack_into("<Q", stub, syms["payload_size"], len(kernel))
    struct.pack_into("<Q", stub, 16, 0x200000 + max(kernel_image_size, len(kernel)))

    with open(kernel_reloc, "wb") as f:
        f.write(stub + kernel)

    reloc_end = RELOC_BASE + len(kernel)
    print(f"Relocated kernel ends at {hex(reloc_end)} (rebootescrow starts at {hex(REBOOTESCROW_START)})")
    if reloc_end > REBOOTESCROW_START:
        sys.exit(f"Relocated kernel overlaps rebootescrow ({hex(reloc_end)} > {hex(REBOOTESCROW_START)})")

    cmdline = (
        "console=tty0 console=ttyS1,115200n8 "
        "clk_ignore_unused regulator_ignore_unused nokaslr "
        "consoleblank=0 mem_sleep_default=s2idle rw panic=0"
    )

    subprocess.run(
        [
            "mkbootimg",
            "--header_version", "2",
            "--os_version", "11.0.0",
            "--os_patch_level", "2025-08",
            "--kernel", kernel_reloc,
            "--ramdisk", args.ramdisk,
            "--recovery_dtbo", args.recovery_dtbo,
            "--dtb", dtb_wrapped,
            "--pagesize", "2048",
            "--base", "0x00000000",
            "--kernel_offset", "0x00008000",
            "--ramdisk_offset", "0x01000000",
            "--second_offset", "0x00000000",
            "--tags_offset", "0x00000100",
            "--dtb_offset", "0x0000000001f00000",
            "--board", "SRPUI28A006",
            "--cmdline", cmdline,
            "-o", args.out,
        ],
        check=True,
    )

    subprocess.run(
        [
            "avbtool", "add_hash_footer",
            "--image", args.out,
            "--partition_name", "recovery",
            "--partition_size", str(RECOVERY_PART_SIZE),
            "--algorithm", "SHA256_RSA4096",
            "--key", args.avb_key,
            "--rollback_index", "0",
        ],
        check=True,
    )

    size = os.path.getsize(args.out)
    print(f"Built {args.out} ({size} bytes)")


if __name__ == "__main__":
    main()
