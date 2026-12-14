#!/usr/bin/env bash
set -euo pipefail

script_dir="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
mos_dir="$(cd "$script_dir/.." && pwd)"
repo_dir="$(cd "$mos_dir/.." && pwd)"
templates_dir="$mos_dir/templates"
out_dir="$repo_dir/build/templates_arm"
mkdir -p "$out_dir"

templates=(
    mos_adc_service_template
    mos_bus_txn_service_template
    mos_can_service_template
    mos_modbus_master_template
    mos_modbus_slave_template
    mos_nv_service_template
    mos_power_service_template
    mos_rs485_service_template
    mos_stream_service_template
    mos_uart_service_template
    mos_uart_tx_service_template
    mos_watchdog_service_template
)

for kernel in MOS_KERNEL_COOP MOS_KERNEL_PREEMPT; do
    for name in "${templates[@]}"; do
        arm-none-eabi-gcc \
            -mcpu=cortex-m0plus -mthumb -Os -std=c99 -Wall -Wextra -Werror \
            -DMOS_KERNEL="$kernel" \
            -I"$mos_dir" -I"$repo_dir/mos_common" -I"$templates_dir" \
            -c "$templates_dir/$name.c" \
            -o "$out_dir/${name}_${kernel}.o"
    done
done

for name in "${templates[@]}"; do
    printf '#include "%s.h"\n' "$name" |
        arm-none-eabi-gcc \
            -mcpu=cortex-m0plus -mthumb -Os -std=c99 -Wall -Wextra -Werror \
            -DMOS_KERNEL=MOS_KERNEL_COOP \
            -I"$mos_dir" -I"$repo_dir/mos_common" -I"$templates_dir" \
            -x c -c -o "$out_dir/${name}_header.o" -
done

printf 'PASS: 12 template sources in COOP/PREEMPT and 12 standalone headers\n'
