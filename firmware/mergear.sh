#!/bin/bash
set -e
cd "$(dirname "$0")"

OUTPUT="${1:-merged.hex}"

srec_cat \
    build_joya/mcuboot/zephyr/zephyr.hex -Intel \
    build_joya/app/zephyr/zephyr.signed.hex -Intel \
    -o "build_joya/$OUTPUT" -Intel