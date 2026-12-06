#!/usr/bin/env python3
"""Copy a board's merged factory image to dist/ under its release name.

PlatformIO writes firmware.factory.bin: bootloader, partition table and app
merged into one image that flashes at 0x0, which is what the web flasher and
`esptool.py write_flash 0x0` expect. This checks that the bootloader and the
partition table sit where the board's sdkconfig says, so a layout change can't
silently publish an image that won't boot.

It also copies the bare app image, firmware.bin, to scheff-zello-<env>-ota.bin
for over-the-air updates (signed at release time), after checking that it is
the app the factory image holds in ota_0 and that the factory image leaves
otadata blank, so a USB or web flash always boots ota_0.

Usage: package-firmware.py <env> <pio build dir for env> <out dir>
"""

import re
import shutil
import struct
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]


def sdkconfig_hex(env, key):
    text = (ROOT / f"sdkconfig.{env}").read_text()
    match = re.search(rf"^CONFIG_{key}=(0x[0-9a-fA-F]+)$", text, re.M)
    if not match:
        sys.exit(f"CONFIG_{key} not found in sdkconfig.{env}")
    return int(match.group(1), 16)


def partition_table(data, offset):
    """{label: (type, subtype, offset, size)} from the table at `offset`."""
    parts = {}
    for at in range(offset, offset + 0xC00, 32):
        magic, ptype, subtype, start, size, label = struct.unpack_from("<HBBII16s", data, at)
        if magic != 0x50AA:
            break
        parts[label.rstrip(b"\0").decode()] = (ptype, subtype, start, size)
    return parts


def main():
    if len(sys.argv) != 4:
        sys.exit(__doc__)
    env, build_dir, out_dir = sys.argv[1], Path(sys.argv[2]), Path(sys.argv[3])
    image = build_dir / "firmware.factory.bin"
    data = image.read_bytes()

    bootloader = sdkconfig_hex(env, "BOOTLOADER_OFFSET_IN_FLASH")
    partitions = sdkconfig_hex(env, "PARTITION_TABLE_OFFSET")
    if data[bootloader:bootloader + 1] != b"\xe9":
        sys.exit(f"{image}: no bootloader image at {bootloader:#x}")
    if data[partitions:partitions + 2] != b"\xaa\x50":
        sys.exit(f"{image}: no partition table at {partitions:#x}")
    # The merge refuses overlaps but the build still "succeeds" without the
    # factory image, and an upload would silently clobber the table.
    loader_size = (build_dir / "bootloader.bin").stat().st_size
    if bootloader + loader_size > partitions:
        sys.exit(f"bootloader.bin ({loader_size} bytes at {bootloader:#x}) runs into the partition table "
                 f"at {partitions:#x}")

    parts = partition_table(data, partitions)
    for name in ("otadata", "ota_0", "ota_1"):
        if name not in parts:
            sys.exit(f"{image}: partition table has no {name}")
    _, _, otadata, otadata_size = parts["otadata"]
    if data[otadata:otadata + otadata_size].strip(b"\xff"):
        sys.exit(f"{image}: otadata at {otadata:#x} is not blank")
    app = (build_dir / "firmware.bin").read_bytes()
    _, _, ota_0, ota_0_size = parts["ota_0"]
    if data[ota_0:ota_0 + len(app)] != app:
        sys.exit(f"{image}: firmware.bin is not the app at ota_0 ({ota_0:#x})")
    if len(app) > min(ota_0_size, parts["ota_1"][3]):
        sys.exit(f"firmware.bin ({len(app)} bytes) does not fit an app slot")

    out_dir.mkdir(parents=True, exist_ok=True)
    target = out_dir / f"scheff-zello-{env}.bin"
    shutil.copyfile(image, target)
    print(f"{target} ({len(data) // 1024} KB, bootloader {bootloader:#x})")
    ota = out_dir / f"scheff-zello-{env}-ota.bin"
    shutil.copyfile(build_dir / "firmware.bin", ota)
    print(f"{ota} ({len(app) // 1024} KB)")


if __name__ == "__main__":
    main()
