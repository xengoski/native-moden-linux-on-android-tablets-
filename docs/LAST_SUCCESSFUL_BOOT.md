# Last Successful Boot (`v51`) and What It Means

## 1. Last Verified Successful Boot

- Image: `boot-mainline-7.1-recovery-v51.img` (64 MiB AVB-footed recovery image, kernel build `#43`)
- Kernel: Upstream mainline Linux `7.1.0-rc1` (`aarch64`), zero Android binder/Halium/vendor BSP 4.14 kernel code
- Boot path: Stock Samsung SBoot/LK recovery slot (`/dev/mmcblk0p41`) -> `boot/reloc.S` -> mainline `Image` at `0x80200000` -> BusyBox initramfs -> Arch Linux ARM rootfs on `/dev/mmcblk1p2`
- Userspace: Standard Arch Linux ARM (`aarch64`) running `systemd`, `GNOME 51.2` (`mutter 51.2` Wayland), upstream Mesa (`panfrost`), and full desktop applications (including Wayland browsers and GTK4/Libadwaita apps)

### Verified Live State on `v51`
- All 8 CPU cores online (`2x Cortex-A75 + 6x Cortex-A55`) under PSCI + GICv3.
- Native 1200x1920 @ 60 Hz DRM/KMS scanout via `ums512_dpu_kms` with DMA-BUF PRIME buffer import and working backlight.
- Hardware-accelerated Wayland compositing and WebGL via upstream `panfrost` on Mali-G52 (note: pinned at 26 MHz on `v51` prior to the `v52` DVFS work, yielding ~17 FPS in WebGL).
- Responsive multi-touch input via `HX83102E` zero-flash SPI touchscreen (`spi2`).
- Stable USB peripheral networking (`usb0` CDC Ethernet at `10.15.19.82/24`, `0525:a4aa`) and ACM serial (`ttyACM0`) with active SSH access and no FIFO lockups.
- SC2730 PMIC regulators, RTC, ADC, fuel-gauge voltage/capacity reporting, and USB charging active.
- Stock Android 14 OneUI 6 on `/dev/mmcblk0p40` (`boot`) and `/dev/mmcblk0p56` (`userdata`) completely untouched; `initramfs/init` clears `misc` (`mmcblk0p8`) on every Linux boot so plain power-on returns cleanly to Android.

### Note on `v52`
`v52` added HW CPUfreq DVFS, Panfrost 850 MHz OPP, `sc23xx_wlan_sdio` Wi-Fi, AGDSP + quad AW88261 audio, SensorHub, haptics, and ConfigFS RNDIS+ACM+MTP. The first `v52` test booted the kernel and initramfs display console but dropped to the BusyBox shell because `ums512-t618dvfs.dtsi` re-included `ums512.dtsi` at the bottom of the board DTS, resetting `sdio0` to `disabled`. That include bug was fixed, USB ConfigFS functions were moved to built-in (`=y`), and the rebuilt `v52` image was flashed via Heimdall (`100% recovery upload successful`), awaiting post-boot verification. `v51` therefore remains the latest fully verified end-to-end desktop boot.

## 2. What This Boot Means

The initial November 2026 post-mortem concluded that bare-metal mainline Linux on the Samsung Galaxy Tab A8 LTE was blocked by two hard walls: the lack of a physical UART serial console and the lack of mainline board/display/PMIC drivers for this Unisoc device.

The `v51` boot disproves that boundary and changes what is possible on `SM-X205`:

1. **Zero Android compatibility stack required.**
   Unlike Halium, Droidian, or Libhybris builds (which remain permanently pinned to Samsung's 2018 Linux 4.14 vendor kernel and Android HALs), this system boots current upstream Linux `7.1.0-rc1` directly on bare metal with standard upstream Mesa (`panfrost`), DRM/KMS, Wayland, and an unmodified Arch Linux ARM rootfs.

2. **Full software lifecycle independence.**
   Running mainline Linux 7.1 + upstream Mesa removes the 4.14 kernel ceiling: modern systemd, GNOME 51 / Wayland, current glibc, modern browser sandboxes, Landlock, and upstream GPU drivers work natively without vendor binary blobs for graphics or display composition.

3. **Blind bring-up is solvable without hardware modification.**
   By combining bootloader log forensics (`uboot_log`), strict memory-firewall accounting (`rebootescrow@81ff0000`), direct framebuffer stage beacons (`0x9e000000`), and `pstore/ramoops` (`0xfff80000`), a completely undocumented consumer tablet was brought from dead Samsung-logo hangs to a full hardware-accelerated Wayland desktop without opening the chassis or soldering UART wires.

4. **Safe, reversible dual-boot on consumer hardware.**
   Because the entire mainline kernel, DTB, and initramfs live inside the 64 MiB `recovery` partition and the OS lives on MicroSD (`mmcblk1p2`), the device remains dual-bootable with stock Android 14 and recoverable at any point via Download Mode.

5. **Remaining work is peripheral parity, not architectural feasibility.**
   Booting, display KMS, GPU acceleration, touch, storage, SMP, power telemetry, and USB transport are solved. Everything left (DVFS clocks, Marlin3 Wi-Fi, AGDSP audio, sensors, GNSS, LTE, cameras) is standard incremental driver bring-up on top of a working mainline base.
