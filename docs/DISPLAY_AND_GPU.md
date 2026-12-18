# Display KMS Adoption and Panfrost GPU

## 1. DPU r4p0 Pipeline Adoption (`ums512_dpu_kms.c`)

On `SM-X205`, Samsung's bootloader initializes the MIPI-DSI link, D-PHY, and panel (selecting among multiple vendor panels by panel ID) in video burst mode and leaves the Unisoc DPU r4p0 scanning out in DPI mode.

Re-initializing DSI from mainline Linux drops panel sync on this board. `kernel/drivers/ums512_dpu_kms.c` takes over the running pipeline without resetting DSI or the panel:
- Reads active mode timings (resolution and porches, 1200x1920 @ 60 Hz) directly from DPU hardware registers.
- Leaves the DSI host, D-PHY, and panel untouched.
- Owns the DPU layer engine under DRM/KMS: 4 hardware planes (1 primary + 3 overlays), atomic commits latched via `REG_UPDATE`, and vblank/page-flip events driven by the DPU interrupt.
- Removes `simple-framebuffer` via aperture handover once KMS initializes.
- Supports backlight control and `s2idle` panel blank/unblank.

## 2. CMA Scanout Buffers and Display IOMMU Bypass

- Reserves a 256 MiB contiguous DMA (`linux,cma`) pool in low 32-bit addressable DRAM.
- Disables `iommu_disp` (bypass mode) so DPU layer base addresses use plain physical DMA addresses from CMA.
- Supports DMA-BUF PRIME import (`v51`) so Panfrost/Mesa zero-copy buffers scan out directly through DRM/KMS in Wayland compositors (`mutter`).

## 3. Mali-G52 GPU (`DRM_PANFROST`)

The UMS512 integrates an Arm Mali-G52 2EE (Bifrost v7). Mainline `panfrost` requires two SoC-specific changes in `drivers/gpu/drm/panfrost/panfrost_device.c`:
- Enable optional Unisoc gate clocks (`core_eb`, `sys_eb`) alongside `gpu`, `mem`, and `bus`.
- Set bit 2 at offset `0x24` in the `sprd,gpu-dvfs` syscon regmap (`panfrost_sprd_dvfs_bypass`) so the GPU clock can be driven via standard devfreq instead of remaining pinned at the 26 MHz default.

Userspace runs standard upstream Mesa (`panfrost` for OpenGL ES / Wayland composition; `panvk` for Vulkan with `PAN_I_WANT_A_BROKEN_VULKAN_DRIVER=1` on Bifrost v7).
