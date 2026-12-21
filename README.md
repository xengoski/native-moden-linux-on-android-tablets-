# Native Mainline Linux on Samsung Galaxy Tab A8 LTE (`SM-X205`)

Bare-metal upstream Linux `7.1.0-rc1` (`aarch64`) running Arch Linux ARM and GNOME 51.2 (Wayland) directly on the Samsung Galaxy Tab A8 LTE (`SM-X205` / `gta8lte`, Unisoc Tiger T618 / `UMS512`).

No Android runtime, no Halium, no Libhybris, and no 4.14 vendor BSP kernel. Dual-boots non-destructively from the 64 MiB `recovery` slot (`mmcblk0p41`) with the root filesystem on MicroSD (`mmcblk1p2`), leaving stock Android 14 (`mmcblk0p40`) untouched.

## Current State

- Last verified full boot: `v51` (kernel `7.1.0-rc1`, build `#43`) booting directly into Arch Linux ARM + GNOME 51.2 Wayland with 8-core SMP, 1200x1920 @ 60 Hz DRM/KMS display (`ums512_dpu_kms`), upstream Mesa `panfrost` GPU acceleration, `HX83102E` SPI multi-touch, MicroSD + eMMC storage, SC2730 battery/charging telemetry, `s2idle`, and `usb0` CDC Ethernet SSH (`10.15.19.82`).
- In progress (`v52`): HW CPUfreq DVFS (2.002 GHz / 1.82 GHz), Panfrost 850 MHz OPP, `sc23xx_wlan_sdio` Marlin3 Wi-Fi, AGDSP + quad AW88261 audio, SensorHub, haptics, and built-in USB ConfigFS (`rndis` + `acm` + `ffs.mtp`). Rebuilt and flashed to recovery after fixing a duplicate `#include "ums512.dtsi"` in `ums512-t618dvfs.dtsi`; pending post-boot verification.

See [docs/LAST_SUCCESSFUL_BOOT.md](docs/LAST_SUCCESSFUL_BOOT.md) for the full `v51` runtime breakdown and why this milestone matters.

## How Bare-Metal Boot Works

1. Samsung LK (`ABOOT`) loads the AVB-footed 64 MiB recovery image (`mmcblk0p41`): `boot/reloc.S` + Linux `Image` at `0x80080000`, 200 KiB padded DTBO-wrapped `ums512-samsung-gta8lte.dtb` at `0x83f00000`, `clean_recovery_dtbo.img` (board ID `0x1100`), and BusyBox initramfs at `0xa0000000`.
2. `boot/reloc.S` shifts the kernel payload to the 2 MiB boundary at `0x80200000` while staying strictly below the Unisoc DMC MPU hardware firewall at `rebootescrow@81ff0000`.
3. Mainline Linux `7.1.0-rc1` adopts the bootloader-initialized MIPI-DSI display pipeline through `kernel/drivers/ums512_dpu_kms.c` (4 hardware layers, CMA scanout with display IOMMU bypass, DMA-BUF PRIME) and enables Mali-G52 via upstream `panfrost`.
4. `initramfs/init` zeroes the `misc` BCB (`mmcblk0p8`) so standard reboots return to Android, mounts `/dev/mmcblk1p2`, seeds `usb0` (`10.15.19.82/24`), and hands off to `systemd`.

## Documentation

- [docs/LAST_SUCCESSFUL_BOOT.md](docs/LAST_SUCCESSFUL_BOOT.md) - Verified `v51` bare-metal desktop boot and architectural significance
- [docs/BAREMETAL_BRINGUP.md](docs/BAREMETAL_BRINGUP.md) - DMC MPU firewall, DTBO merge fix, `reloc.S`, and UART-less framebuffer bring-up
- [docs/HARDWARE_STATUS.md](docs/HARDWARE_STATUS.md) - Subsystem status matrix and `v17`-`v52` build progression
- [docs/DISPLAY_AND_GPU.md](docs/DISPLAY_AND_GPU.md) - DPU r4p0 KMS pipeline adoption, CMA bypass, and Panfrost GPU notes
- [docs/KERNEL_PATCHES.md](docs/KERNEL_PATCHES.md) - Summary of UMS512/SC2730 kernel patches (SPI, MUSB DMA, FGU OCV, SDHCI)
- [docs/REPRODUCTION.md](docs/REPRODUCTION.md) - Build, AVB packaging, Heimdall flashing, and dual-boot safety rules
- [docs/BOOT_CHAIN_ANALYSIS.md](docs/BOOT_CHAIN_ANALYSIS.md) - Unisoc/Samsung boot flow and recovery-slot handover
- [docs/DTB_ARCHAEOLOGY.md](docs/DTB_ARCHAEOLOGY.md) - Early vendor vs mainline DTB comparison
- [docs/STORAGE_AND_ROOTFS.md](docs/STORAGE_AND_ROOTFS.md) - Partition layout and MicroSD rootfs structure
- [docs/FAILURE_ANALYSIS_POSTMORTEM.md](docs/FAILURE_ANALYSIS_POSTMORTEM.md) - Historical Trials 1-2 post-mortem (superseded by December 2026 bring-up)

## Repository Layout

```
boot/
  reloc.S                         2 MiB-aligned ARM64 kernel relocation stub
dts/
  ums512-samsung-gta8lte.dts      Mainline board Device Tree for SM-X205
  ums512-t618dvfs.dtsi            T618 CPUfreq OPP and HW DVFS tables
initramfs/
  init                            Dual-boot BusyBox init (misc clear + MicroSD rootfs)
kernel/drivers/
  ums512_dpu_kms.c                DPU r4p0 KMS pipeline-adoption driver
  sc23xx_sdio.c                   Marlin3 / SC2355 Wi-Fi SDIO transport driver
scripts/
  package_recovery.py             DTB padding, reloc stub wrapping, mkbootimg v2, AVB footer
  flash_recovery.sh               Single-shot Heimdall Download Mode flasher (--no-reboot)
  extract_stock_boot.sh           Stock boot image extraction utility
  build_test_boot.sh              Legacy early boot test builder
userspace/
  gta8-usb-gadget                 ConfigFS RNDIS+ACM+MTP setup with g_cdc fallback
  20-usb0.network                 systemd-networkd static usb0 config (10.15.19.82/24)
  90-gta8-io.conf                 Dirty writeback sysctl tuning for non-UHS MicroSD
hardware/
  pit_dump.txt                    SM-X205 PIT partition table dump
  boot_headers.md                 Android boot header v2 offsets and board fields
docs/                             Bring-up, hardware status, and boot documentation
```

## Related

For the earlier Android BSP 4.14 + Halium/Wayfire approach on the same hardware, see [xengoski/galaxy-tab-a8-linux](https://github.com/xengoski/galaxy-tab-a8-linux).
