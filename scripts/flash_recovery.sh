#!/bin/bash
set -euo pipefail

IMG="${1:-out/boot-mainline-7.1-recovery.img}"

if [ ! -f "$IMG" ]; then
    echo "Image not found: $IMG" >&2
    exit 1
fi

echo "Waiting for Samsung Download Mode (04e8:685d)..."
while true; do
    if lsusb | grep -q "04e8:685d"; then
        echo "Detected Download Mode. Settling 2s..."
        sleep 2
        # Unisoc Download Mode accepts one Heimdall session per boot.
        # Always pass --no-reboot so the device does not auto-boot Android.
        heimdall flash --recovery "$IMG" --no-reboot
        echo "Flashed $IMG to recovery. Hold Power+VolDown -> Power+VolUp to boot Linux."
        exit 0
    fi
    sleep 0.5
done
