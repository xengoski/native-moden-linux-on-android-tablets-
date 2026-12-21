# Native Mainline Linux on Samsung Galaxy Tab A8 LTE (`SM-X205`)

Upstream Linux `7.1.0-rc1` (`aarch64`) booting bare-metal on a consumer Unisoc Tiger T618 (`UMS512`) tablet into standard Arch Linux ARM, GNOME 51.2 (Wayland), and upstream Mesa `panfrost`.

No Android runtime. No Halium. No Libhybris. No vendor 4.14 BSP kernel. No UART soldering. Stock Android 14 stays untouched on `boot` while Linux dual-boots cleanly out of the 64 MiB `recovery` partition with its rootfs on MicroSD.

## What Was Built

- **Mainline Linux 7.1 on an unsupported Unisoc SoC**: Custom board Device Tree (`ums512-samsung-gta8lte.dts`) and kernel patches bringing up 8-core PSCI SMP (`2x Cortex-A75 + 6x Cortex-A55`), GICv3, SC2730 PMIC/regulators/ADC/RTC/FGU, MicroSD, eMMC, USB peripheral, SPI touch, display KMS, and Mali-G52 GPU on upstream 7.1.
- **UART-less blind bring-up**: Solved early Samsung-logo freezes without opening the chassis by tracing EL1 entry, MMU enable, and `start_kernel()` directly on the live physical framebuffer (`0x9e000000` mapped `PROT_NORMAL_NC`) alongside `no-map` `pstore/ramoops` (`0xfff80000`).
- **DMC MPU firewall & 2 MiB alignment bypass**: Isolated a hardware memory firewall at `rebootescrow@81ff0000`, pruned the kernel footprint below it, replaced Samsung's colliding `recovery_dtbo` with a clean `0x1100` overlay, and wrote a 4 KiB ARM64 relocation stub (`boot/reloc.S`) that shifts the LK-loaded kernel from `0x80080000` to a 2 MiB boundary at `0x80200000`.
- **DPU r4p0 KMS pipeline adoption (`ums512_dpu_kms.c`)**: Takes over the bootloader-initialized MIPI-DSI burst pipeline at 1200x1920 @ 60 Hz without touching DSI or the panel, exposing 4 hardware planes, atomic commits, vblank IRQs, backlight control, 256 MiB CMA scanout with display IOMMU bypass, and DMA-BUF PRIME zero-copy import for `panfrost` / Wayland.
- **Zero-layer graphics and modern desktop**: Hardware-accelerated GNOME 51.2 (`mutter` Wayland) and WebGL running directly on upstream Mesa `panfrost` (Mali-G52 Bifrost v7, with Unisoc `sprd,gpu-dvfs` syscon bypass) rather than Android hwcomposer/libhybris wrappers.
- **Low-level peripheral fixes**: Full-duplex TX+RX and timeout floor fixes in `spi-sprd` for zero-flash `HX83102E` multi-touch; `SPRD_MUSB_DMA_PAUSE` arbiter synchronization in `musb_core` for stable USB CDC Ethernet (`10.15.19.82`) / ACM / ConfigFS MTP; warm-reboot OCV divergence fix in `sc27xx_fuel_gauge`.
- **Non-destructive recovery-slot dual-boot**: AVB 2.0 signed 64 MiB recovery image (`mmcblk0p41`) with a BusyBox initramfs that zeroes `misc` (`mmcblk0p8`) on every boot so plain power-on always returns to stock Android 14.
- **Active hardware expansion**: HW CPUfreq DVFS (`2002 / 1820 MHz`, `ums512-t618dvfs.dtsi`), Panfrost 850 MHz OPP, `sc23xx_wlan_sdio` (Marlin3 / SC2355 Wi-Fi over `sdio1`), AGDSP + quad `aw88261` speaker amplifiers + `sc2730` headset codec, `sprd_pmsys` SensorHub, and `sc27xx-vibra`.

## Boot Architecture

```
Samsung LK (ABOOT) [recovery: mmcblk0p41, AVB 2.0 64 MiB]
  -> boot/reloc.S (0x80080000 -> 0x80200000, strictly < 0x81ff0000 rebootescrow)
  -> Mainline Linux 7.1.0-rc1 + 200 KiB padded ums512-samsung-gta8lte.dtb (0x83f00000)
  -> initramfs/init (clears misc mmcblk0p8, mounts MicroSD mmcblk1p2, seeds usb0)
  -> Arch Linux ARM systemd + GNOME 51.2 Wayland + Mesa Panfrost
```

## Documentation

- [docs/BAREMETAL_BRINGUP.md](docs/BAREMETAL_BRINGUP.md) - DMC MPU firewall, DTBO merge fix, `reloc.S`, and UART-less framebuffer bring-up
- [docs/DISPLAY_AND_GPU.md](docs/DISPLAY_AND_GPU.md) - DPU r4p0 KMS pipeline adoption, CMA bypass, PRIME, and Panfrost GPU
- [docs/KERNEL_PATCHES.md](docs/KERNEL_PATCHES.md) - UMS512/SC2730 kernel patches (SPI, MUSB DMA, FGU OCV, SDHCI, DVFS, Wi-Fi)
- [docs/HARDWARE_STATUS.md](docs/HARDWARE_STATUS.md) - Subsystem status matrix and `v17`-`v52` build progression
- [docs/LAST_SUCCESSFUL_BOOT.md](docs/LAST_SUCCESSFUL_BOOT.md) - Full `v51` desktop boot record and architectural impact
- [docs/REPRODUCTION.md](docs/REPRODUCTION.md) - Packaging, Heimdall flashing, and dual-boot safety rules
- [docs/BOOT_CHAIN_ANALYSIS.md](docs/BOOT_CHAIN_ANALYSIS.md) - Unisoc/Samsung boot chain and recovery handover
- [docs/DTB_ARCHAEOLOGY.md](docs/DTB_ARCHAEOLOGY.md) - Vendor vs mainline DTB analysis
- [docs/STORAGE_AND_ROOTFS.md](docs/STORAGE_AND_ROOTFS.md) - Partition layout and MicroSD rootfs structure
- [docs/FAILURE_ANALYSIS_POSTMORTEM.md](docs/FAILURE_ANALYSIS_POSTMORTEM.md) - Early Trials 1-2 post-mortem and resolution addendum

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

Earlier Android BSP 4.14 + Halium/Wayfire port on the same device: [xengoski/galaxy-tab-a8-linux](https://github.com/xengoski/galaxy-tab-a8-linux).
