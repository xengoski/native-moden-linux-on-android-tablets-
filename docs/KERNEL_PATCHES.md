# Mainline Linux 7.1 Kernel Patches Summary

All bring-up work targets upstream Linux `7.1.0-rc1` (`aarch64`) with board-specific changes isolated to Unisoc UMS512/SC2730 drivers and `ums512-samsung-gta8lte.dts`.

## 1. Core Boot, SMP, and Bring-Up
- `arch/arm64/kernel/pi/map_range.c`: identity-maps `0x9e000000-0x9ea00000` as `PROT_NORMAL_NC` for early framebuffer diagnostics across MMU bring-up.
- `kernel/stop_machine.c`: short-circuits `stop_machine_cpuslocked()` directly with local IRQs disabled when `num_online_cpus() == 1`, avoiding early single-CPU stalls prior to full SMP init.
- 8-core SMP (`2x Cortex-A75 + 6x Cortex-A55`) brought online via PSCI and GICv3.

## 2. Storage (`sdhci-sprd.c`)
- MicroSD (`sdio0`, `mmc@1100000`): requires `vddsdcore` / `vddsdio` SC2730 LDOs, `no-1-8-v` (3.3 V non-UHS card operation on this board), `CLK_SDIO0_2X_EN` (`2x_enable`), and board-calibrated `sprd,phy-delay-legacy` / `sprd,phy-delay-sd-highspeed` values (`0x7f 0x1a 0x9a 0x9a`).
- eMMC (`sdio3`, `mmc@1400000`): 8-bit HS400/HS200/DDR52 read/write access for `misc` BCB clearing and read-only firmware extraction from `vendor`.
- Wi-Fi SDIO (`sdio1`, `mmc@1200000`): wired for Marlin3/SC2355 (`sdr104`/`sdr50`, `MMC_QUIRK_LENIENT_FN0` for FBR register writes).

## 3. SPI and Touchscreen (`spi-sprd.c`, `himax_hx83112b.c`)
- `drivers/spi/spi-sprd.c`:
  - Raised minimum transfer timeout floor in `sprd_spi_transfer_max_timeout()` to `50000` us (50 ms) to stop spurious timeouts on slow/short SPI transactions.
  - Fixed `sprd_spi_txrx_bufs()` to separate TX-only, RX-only, and full-duplex TX+RX modes instead of treating combined TX+RX as TX-only.
- `drivers/input/touchscreen/himax_hx83112b.c`: added zero-flash firmware load and multi-touch support for the `HX83102E` controller on `spi2`.

## 4. USB Peripheral (`musb_core.c`, `phy-sprd-usb2.c`, `musb/sprd.c`)
- `drivers/usb/musb/musb_core.c`: added `sprd_musb_dma_forceoff()` / `sprd_musb_dma_forceon()` writing `SPRD_MUSB_DMA_PAUSE` (`0x1000`) and polling status bit `0x10000` around CPU FIFO reads/writes so the Unisoc DMA arbiter does not corrupt direct FIFO accesses.
- Supports both legacy `g_cdc` (`0525:a4aa`, CDC Ethernet + ACM) and ConfigFS composite gadgets (`rndis` + `acm` + `ffs.mtp`) across MUSB's 16 hardware endpoints.

## 5. Power and Fuel Gauge (`sc27xx_fuel_gauge.c`)
- On warm reboots from Android, SC2730 POCV readings can remain stale or below threshold relative to live OCV, causing reported battery capacity to lock low (e.g., ~15%).
- Added a guard checking `sc27xx_fgu_get_vbat_ocv()`: when live OCV is valid (`> 3000 mV`) and either boot voltage is `< 3400 mV` or `|ocv - live_ocv| > 200 mV`, the driver initializes `boot_volt` from live OCV.

## 6. In-Progress `v52` Subsystems
- Hardware CPUfreq DVFS (`sprd-hwdvfs-normal.c`, `sprd-cpufreqhw.c`, `ums512-t618dvfs.dtsi`) up to 2002 MHz (A75) / 1820 MHz (A55), with null sentinel fix on `sprd_cpudvfs_of_match[]` and removal of a duplicate `#include "ums512.dtsi"` in `ums512-t618dvfs.dtsi` that had overridden board `status = "okay"` nodes back to `"disabled"`.
- `sc23xx_wlan_sdio` (`drivers/net/wireless/unisoc/sdio.c`) for Marlin3 / SC2355 Wi-Fi (840-byte SDIO block framing, `TSX_DAC` handshake, PMIC bound syscon).
- `sprd-agdsp`, `ums9230-card`, `vbc-v4-dsp`, quad `aw88261`/`aw88266` speaker amplifiers, and `sc2730` headset codec.
- `sprd_pmsys` remoteproc + `sprd_shub*` IIO sensorhub drivers and `sc27xx-vibra`.
