# Bare-Metal Bring-Up: Breaking the Blind Boot Boundary

Target: Samsung Galaxy Tab A8 LTE (`SM-X205` / `gta8lte`), Unisoc Tiger T618 (`UMS512`).
Slot: `recovery` (`/dev/block/mmcblk0p41`, 64 MiB), preserving stock Android 14 on `boot` (`mmcblk0p40`).

## 1. Blockers Found After the Initial Post-Mortem

Analysis of Unisoc Little Kernel (`uboot_log` slots 41-44) and the bootloader handover at `0x9f00d448` identified four causes for the earlier Samsung-logo freezes:

### 1.1 DMC MPU Firewall at `rebootescrow@81ff0000`
Stock firmware reserves a 64 KiB region at `0x81ff0000` protected by the Unisoc Dynamic Memory Controller Memory Protection Unit (DMC MPU).
- LK loads the kernel starting at `0x80080000`.
- Multiplatform ARM64 Linux images (~34 MB) crossed `0x81ff0000`, triggering a hardware bus fault before `start_kernel()`.
- Pruning unrelated ARM64 SoC targets brought the uncompressed `Image` down to ~24-27 MB, keeping the kernel and its relocated end well below `0x81ff0000`.

### 1.2 Missing `no-map` on Framebuffer and Ramoops
ARM64 Linux forbids `ioremap_wc()` on pages present in `memblock.memory`.
- Without `no-map;` on `framebuffer@9e000000` and `ramoops@fff80000`, `simpledrm` and `pstore` returned `NULL` on remap, leaving the splash frozen and dropping crash logs.
- Marking both nodes `no-map;` restored both display scanout and persistent `pstore/ramoops` logs across reboots.

### 1.3 DTBO Overlay Merge Failure
Samsung's stock `recovery_dtbo` targets vendor BSP phandles (`<&dpu>`, `<&adi_bus>`) that do not exist in mainline DTS. LK returned `FDT_ERR_NOTFOUND` (-9), corrupting the FDT before kernel entry.
- Replaced with a minimal `clean_recovery_dtbo.img` (1442 bytes, board ID `0x1100`) targeting `/chosen`.
- Padded the compiled mainline DTB with `-@ -p 65536` and `dtc -S 200000` (200 KiB total size) and wrapped it in DTBO table format (`0xd7b7ab1e`) via `mkdtboimg`.

### 1.4 2 MiB Kernel Alignment (`reloc.S`)
Mainline ARM64 kernels expect 2 MiB physical alignment (`0x80200000`), while Samsung LK honors the legacy `text_offset = 0x80000` (`0x80080000`).
- `boot/reloc.S` prepends a 4 KiB ARM64 header stub claiming `text_offset = 0x80000`.
- At entry, it preserves `x0-x3` (DTB pointer), copies the payload backward to the next 2 MiB boundary (`0x80200000`), cleans caches (`dsb sy; ic iallu; isb`), and branches to the relocated kernel.
- The packer enforces `0x80200000 + len(Image) <= 0x81ff0000`.

## 2. Debugging Without Physical UART

Instead of micro-soldering `ttyS1`, early boot was traced directly on the active bootloader framebuffer (`0x9e000000`, 1200x1920, scanned continuously at 60 Hz by DPU r4p0):
- Stage markers in `arch/arm64/kernel/head.S` wrote horizontal color bands (25 scanlines each) across `primary_entry`, `create_init_idmap`, `__cpu_setup`, `__enable_mmu`, `early_map_kernel`, and `__primary_switched`.
- `arch/arm64/kernel/pi/map_range.c` identity-mapped `0x9e000000-0x9ea00000` as `PROT_NORMAL_NC` so writes remained visible after MMU enable.
- Once past `start_kernel()`, `early_fb_print()` rendered C-level milestones (`smp_init`, `cpucaps`, `stop_machine`) directly to the screen until `simpledrm` and `ums512_dpu_kms` took over.

This isolated an early register-clobber bug (`x0` overwritten before `dcache_inval_poc`, causing an integer underflow across RAM) and verified clean entry into `start_kernel()` and userspace init.

## 3. Verified Memory Layout

| Region | Physical Start | Physical End | Notes |
| --- | --- | --- | --- |
| DDRBIST / sysdump | `0x80000000` | `0x80002000` | Reserved (`no-map`) |
| `reloc.S` load base | `0x80080000` | `0x80081000` | LK entry point |
| Relocated Linux Image | `0x80200000` | `< 0x81ff0000` | Checked at pack time |
| `rebootescrow` | `0x81ff0000` | `0x82000000` | DMC MPU protected (`no-map`) |
| Mainline DTB | `0x83f00000` | `0x83f31000` | 200 KiB padded DTBO table |
| Audio / SIPC / PMSYS / Modem | `0x87500000` | `0x94000000` | Coprocessor carveouts (`no-map`) |
| SML / TOS / TrustZone | `0x94000000` | `0x9a100000` | Secure world (`no-map`) |
| Bootloader Framebuffer | `0x9e000000` | `0x9e9e4000` | 1200x1920 (`no-map`) |
| Initramfs | `0xa0000000` | `~0xa0400000` | BusyBox dual-boot init |
| TZ carveout | `0xe3000000` | `0xf0800000` | Reserved (`no-map`) |
| `ramoops` | `0xfff80000` | `0xfffc0000` | 256 KiB persistent pstore (`no-map`) |
