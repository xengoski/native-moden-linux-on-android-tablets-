# Hardware Bring-Up Status and Build Progression

Target: Samsung Galaxy Tab A8 LTE (`SM-X205` / `gta8lte`, Unisoc UMS512 / T618)
Kernel base: Upstream Linux `7.1.0-rc1` (`aarch64`)

## Subsystem Matrix

| Subsystem | Driver / Mechanism | Status | Notes |
| --- | --- | --- | --- |
| Boot handover | LK -> `boot/reloc.S` -> `Image` | Verified (`v51`) | 2 MiB aligned at `0x80200000`, below `0x81ff0000` |
| Dual-boot isolation | Recovery slot (`mmcblk0p41`) + `misc` clear | Verified (`v51`) | Stock Android 14 (`mmcblk0p40`) untouched |
| CPU / SMP | 2x Cortex-A75 + 6x Cortex-A55, PSCI, GICv3 | Verified (`v51`) | All 8 cores online |
| MicroSD storage | `sdhci-sprd` (`sdio0`, `mmcblk1p2`) | Verified (`v51`) | `vddsdcore`/`vddsdio`, `no-1-8-v`, `2x_enable` |
| eMMC storage | `sdhci-sprd` (`sdio3`, `mmcblk0`) | Verified (`v51`) | Used for `misc` clear and RO firmware extraction |
| Display scanout | `ums512_dpu_kms.c` (DPU r4p0) | Verified (`v51`) | 1200x1920 @ 60 Hz, 4 planes, CMA + PRIME, backlight |
| GPU | `panfrost` (Mali-G52 2EE, Bifrost v7) | Verified (`v51`) | OpenGL ES / Wayland active; 850 MHz DVFS staged in `v52` |
| Touchscreen | `himax_hx83112b` (`HX83102E`, `spi2`) | Verified (`v51`) | Zero-flash FW load + `spi-sprd` full-duplex fix |
| USB peripheral | `musb-hdrc` + `phy-sprd-usb2` | Verified (`v51`) | `g_cdc` (`10.15.19.82` SSH + ACM); ConfigFS MTP in `v52` |
| PMIC / RTC / ADC | `sc27xx` MFD, regulators, EIC, RTC | Verified (`v51`) | Boot and runtime rails operational |
| Battery / Charging | `sc27xx_fuel_gauge` | Verified (`v51`) | Warm-reboot OCV divergence fix applied |
| Sleep | `s2idle` + DPU backlight blank | Verified (`v51`) | Enabled via `mem_sleep_default=s2idle` |
| CPUfreq HW DVFS | `sprd-hwdvfs-normal` + `ums512-t618dvfs.dtsi` | Built (`v52`) | 2002 MHz / 1820 MHz tables; duplicate DTS include fixed |
| Wi-Fi | `sc23xx_wlan_sdio` (`sdio1`, Marlin3) | Built (`v52`) | 840-byte SDIO framing, PMIC bound syscon, FW extracted |
| Audio | `sprd-agdsp`, `ums9230-card`, quad `aw88261`, `sc2730` | Built (`v52`) | `l_agdsp.bin` + `aw88261_acf.bin` staged |
| Sensors | `sprd_pmsys` + `sprd_shub*` (IIO) | Built (`v52`) | `pm_sys.bin` staged |
| Haptics | `sc27xx-vibra` | Built (`v52`) | Module staged |
| USB-C OTG host | `typec_sc27xx_pd` | WIP | Built as module, untested |
| Bluetooth / GNSS / LTE | `btsprdsipc`, `gnss-sprd`, `sprd-modem` | WIP | Firmware extracted; userspace integration pending |
| Cameras | `sprd-camsys`, `sprd-isp` | WIP | Built as modules; sensor bring-up pending |

## Key Build Milestones

- `v17`: Pruned kernel below `rebootescrow@81ff0000` (DMC MPU firewall), added `no-map;` to framebuffer and `ramoops`.
- `v20`: Fixed `head.S` `x0` clobber before `dcache_inval_poc`; added `clean_recovery_dtbo.img` (board ID `0x1100`) and 200 KiB DTB padding.
- `v22`: Direct framebuffer 6-band visual logic analyzer (`0x9e000000`) confirmed EL1 entry, MMU enable, and `start_kernel()` without physical UART.
- `v43`–`v46`: MicroSD `vddsdcore`/`vddsdio` + `2x_enable` clock bring-up, BusyBox dual-boot initramfs, AVB 2.0 64 MiB recovery footer.
- `v47`: Full 8-core SMP, `HX83102E` touch, PMIC EIC, `sc2730` FGU/ADC/PD.
- `v48`: Added 4 KiB `boot/reloc.S` 2 MiB alignment stub and DPU r4p0 60 Hz KMS adoption driver.
- `v49`: 256 MiB CMA in 32-bit DMA space, display IOMMU bypass, `spi-sprd` full-duplex + 50 ms timeout fix.
- `v50`: Backlight control, `s2idle`, MicroSD timing calibration, initramfs `e2fsck`.
- `v51`: RAM carveout cleanup, FGU warm-reboot OCV fix, DPU DMA-BUF PRIME import, SDIO reset; last verified full Arch Linux ARM + GNOME 51.2 Wayland desktop boot.
- `v52`: Added HW CPUfreq DVFS, Panfrost 850 MHz OPP, `sc23xx_wlan_sdio`, AGDSP/AW88261 audio, `sprd_pmsys`/`sprd_shub`, `sc27xx-vibra`, and built-in USB ConfigFS (`rndis`+`acm`+`ffs.mtp`). Initial `v52` flash dropped to BusyBox initramfs because `ums512-t618dvfs.dtsi` re-included `ums512.dtsi` at the end of the board DTS and reset `sdio0` to `disabled`; fixed and reflashed.
