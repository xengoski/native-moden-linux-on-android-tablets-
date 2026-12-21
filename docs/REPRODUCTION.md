# Build, Flash, and Dual-Boot Safety

## Prerequisites

Host tools:
- `aarch64-linux-gnu-gcc`, `aarch64-linux-gnu-as`, `aarch64-linux-gnu-objcopy`, `aarch64-linux-gnu-nm`
- `dtc`, `mkdtboimg`, `mkbootimg`, `avbtool`
- `heimdall` (v2.x)

Device prerequisites:
- Unlocked bootloader on Samsung Galaxy Tab A8 LTE (`SM-X205`)
- MicroSD card with an Arch Linux ARM `aarch64` ext4 rootfs on partition 2 (`/dev/mmcblk1p2`)
- RSA4096 signing key (`openssl genrsa -out avb_key.pem 4096`) and `clean_recovery_dtbo.img` (board ID `0x1100`)

## Packaging a Recovery Image

Ensure the uncompressed `Image` size keeps `0x80200000 + len(Image) <= 0x81ff0000` (under 31.4 MiB) so it never crosses `rebootescrow@81ff0000`.

```bash
python3 scripts/package_recovery.py \
  --kernel /path/to/linux/arch/arm64/boot/Image \
  --dtb /path/to/linux/arch/arm64/boot/dts/sprd/ums512-samsung-gta8lte.dtb \
  --ramdisk /path/to/arch_initramfs.cpio.gz \
  --recovery-dtbo /path/to/clean_recovery_dtbo.img \
  --avb-key /path/to/avb_key.pem \
  --out out/boot-mainline-7.1-recovery.img
```

## Flashing via Download Mode

Samsung Unisoc Download Mode accepts only one Heimdall USB session per boot. Do not run `heimdall detect` or `print-pit` before flashing in the same Download Mode session.

1. Enter Download Mode: force-off with `Power + Vol-Down` (~7s), hold `Vol-Up + Vol-Down` while connecting USB, confirm with `Vol-Up`.
2. Flash with `--no-reboot`:
   ```bash
   ./scripts/flash_recovery.sh out/boot-mainline-7.1-recovery.img
   ```
3. Boot Linux from Recovery: hold `Power + Vol-Down` (~7s) until the screen turns black, then hold `Power + Vol-Up` (keep holding `Vol-Up` with USB connected) until the kernel starts.

## Dual-Boot Safety Constraints

- Never flash `boot` (`mmcblk0p40`), `dtbo` (`mmcblk0p37`), or `vbmeta` (`mmcblk0p34`) when testing mainline kernels.
- Never mount or write to Android `userdata` (`mmcblk0p56`).
- Always pass `--no-reboot` to Heimdall so an automated reboot does not unexpectedly boot Android.
- `initramfs/init` clears `misc` (`mmcblk0p8`) at boot; a normal power-on without `Vol-Up` boots stock Android 14.
