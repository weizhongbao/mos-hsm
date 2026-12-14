#!/bin/bash
set -u

MODE=${1:-}
if [[ "$MODE" != "san" && "$MODE" != "cov" ]]; then
    echo "usage: $0 <san|cov>" >&2
    exit 2
fi

W=$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)
RUN_ID=$(date +%Y%m%d_%H%M%S)
B="$W/build/stageA/${MODE}_${RUN_ID}"
mkdir -p "$B"

if [[ "$MODE" == "cov" ]]; then
    CF_FLAGS="-O0 -g --coverage"
else
    CF_FLAGS="-O1 -g -fsanitize=address,undefined -fno-sanitize-recover=undefined -fno-omit-frame-pointer"
fi

mapfile -t SRCS < <(
    find "$W/mos" "$W/mos_common" -maxdepth 1 -type f -name '*.c' -print | sort
)
SRCS_LIST=${SRCS[*]}
INC_FLAGS="-I $W/mos -I $W/mos/tests -I $W/mos_common"

one()
{
    local name=$1
    local tf=$2
    local variant=$3
    shift 3
    local dir="$B/$variant/$name"
    local source object summary
    local -a flags=(-std=c99 -Wall -Wextra $CF_FLAGS $INC_FLAGS
                    "-DMOS_KERNEL=MOS_KERNEL_${variant}" "$@")
    mkdir -p "$dir"

    for source in $SRCS_LIST; do
        object=$(basename "$source" .c).o
        if [[ "$source" == "$W/mos/"* ]]; then
            object="mos_$object"
        else
            object="common_$object"
        fi
        if ! gcc "${flags[@]}" -c "$source" -o "$dir/$object" \
                 >>"$dir/build.log" 2>&1; then
            printf '%s|%s|BUILD_FAIL|%s\n' "$name" "$variant" "$source"
            return
        fi
    done
    if ! gcc "${flags[@]}" -c "$tf" -o "$dir/test_main.o" \
             >>"$dir/build.log" 2>&1; then
        printf '%s|%s|BUILD_FAIL|%s\n' "$name" "$variant" "$tf"
        return
    fi
    if ! ar rcs "$dir/libm.a" "$dir"/mos_*.o "$dir"/common_*.o \
             >>"$dir/build.log" 2>&1; then
        printf '%s|%s|BUILD_FAIL|%s\n' "$name" "$variant" "$dir/build.log"
        return
    fi
    if ! gcc "${flags[@]}" "$dir/test_main.o" "$dir/libm.a" \
             -o "$dir/test.exe" >>"$dir/build.log" 2>&1; then
        printf '%s|%s|LINK_FAIL|%s\n' "$name" "$variant" "$dir/build.log"
        return
    fi

    (cd "$dir" && timeout 600 ./test.exe >out.txt 2>err.txt)
    local rc=$?
    if [[ $rc -eq 0 ]]; then
        summary=$(tail -n 1 "$dir/out.txt" | cut -c1-120)
        printf '%s|%s|PASS|rc=%s|%s\n' "$name" "$variant" "$rc" \
            "$summary"
    else
        summary=$(tail -n 1 "$dir/out.txt" | cut -c1-120)
        [[ -n "$summary" ]] || summary=$(tail -n 1 "$dir/err.txt" | cut -c1-120)
        printf '%s|%s|FAIL|rc=%s|%s\n' "$name" "$variant" "$rc" \
            "$summary"
    fi
}
export -f one
export W B
export CF_FLAGS
export SRCS_LIST
export INC_FLAGS

JOBS="$B/jobs.txt"
: >"$JOBS"
for tf in "$W"/mos/tests/*selftest.c; do
    name=$(basename "$tf" .c)
    flags=()
    case "$name" in
        mos_cal_service_selftest) flags=(-DMOS_ENABLE_CAL_SERVICE=1);;
        mos_hsm_hist_selftest) flags=(-DMOS_ENABLE_HSM_HISTORY=1);;
        mos_prof_selftest) flags=(-DMOS_ENABLE_PROF=1);;
        mos_irq_selftest|mos_preempt_irq_selftest)
            flags=(-DMOS_PORT_ALLOW_NOOP_CRITICAL=0);;
        mos_log_shell_selftest) flags=(-DMOS_SHELL_ENABLE_RESET=1);;
        mos_log_trace_selftest) flags=(-DMOS_LOG_COMPILE_LEVEL=4);;
        mos_rs485_service_template_selftest)
            flags=(-DMOS_RS485_TEMPLATE_HAS_TX_TIMEOUT=1);;
        mos_modbus_master_selftest|mos_modbus_slave_selftest)
            flags=(-DMOS_ENABLE_TRACE=0);;
    esac
    if [[ "$name" == "mos_preempt_selftest" ||
          "$name" == "mos_preempt_irq_selftest" ]]; then
        variants=(PREEMPT)
    else
        variants=(COOP PREEMPT)
    fi
    for variant in "${variants[@]}"; do
        printf 'one %s %s %s %s\n' "$name" "$tf" "$variant" \
            "${flags[*]}" >>"$JOBS"
    done
done
printf 'one mos_preempt_selftest_nest1 %s PREEMPT -DMOS_MAX_ACT_NEST=1\n' \
    "$W/mos/tests/mos_preempt_selftest.c" >>"$JOBS"
for variant in COOP PREEMPT; do
    printf 'one mos_semantics_selftest_tickless %s %s -DMOS_ENABLE_TICKLESS=1\n' \
        "$W/mos/tests/mos_semantics_selftest.c" "$variant" >>"$JOBS"
    printf 'one mos_stress_selftest_soft %s %s -DMOS_PORT_MSB32_SOFT\n' \
        "$W/mos/tests/mos_stress_selftest.c" "$variant" >>"$JOBS"
done

for tf in "$W"/mos_common/tests/*selftest.c; do
    [[ -f "$tf" ]] || continue
    name=$(basename "$tf" .c)
    [[ "$name" == "mos_nvs_powerfail_selftest" ]] && continue
    [[ "$name" == "mos_ymodem_loop_selftest" ]] && continue
    printf 'one %s %s COOP\n' "$name" "$tf" >>"$JOBS"
done
printf 'one mos_ymodem_loop_selftest %s COOP -pthread\n' \
    "$W/mos_common/tests/mos_ymodem_loop_selftest.c" >>"$JOBS"

NVS_PF="$W/mos_common/tests/mos_nvs_powerfail_selftest.c"
for spec in "2 1" "2 8" "3 1" "3 4" "3 8"; do
    read -r sectors blocks <<<"$spec"
    printf 'one mos_nvs_powerfail_sc%s_wbs%s %s COOP -DSS=256u -DSC=%su -DWBS=%su\n' \
        "$sectors" "$blocks" "$NVS_PF" "$sectors" "$blocks" >>"$JOBS"
done
printf 'one mos_nvs_powerfail_sc2_wbs8_seed30 %s COOP -DSS=256u -DSC=2u -DWBS=8u -DFIRST_SEED=30u -DLAST_SEED=30u\n' \
    "$NVS_PF" >>"$JOBS"
printf 'one mos_nvs_powerfail_sc2_wbs1_seed4 %s COOP -DSS=256u -DSC=2u -DWBS=1u -DFIRST_SEED=4u -DLAST_SEED=4u\n' \
    "$NVS_PF" >>"$JOBS"
printf 'one mos_nvs_powerfail_sc3_wbs1_seed14 %s COOP -DSS=256u -DSC=3u -DWBS=1u -DFIRST_SEED=14u -DLAST_SEED=14u\n' \
    "$NVS_PF" >>"$JOBS"

cat "$JOBS" | xargs -P 8 -I{} bash -c "{}" | sort >"$B/results.txt"
cat "$B/results.txt"

PASS_COUNT=$(awk -F'|' '$3 == "PASS" {n++} END {print n+0}' "$B/results.txt")
FAIL_COUNT=$(awk -F'|' '$3 != "PASS" {n++} END {print n+0}' "$B/results.txt")
printf 'SUMMARY mode=%s pass=%s fail=%s results=%s\n' \
    "$MODE" "$PASS_COUNT" "$FAIL_COUNT" "$B/results.txt"
[[ "$FAIL_COUNT" -eq 0 ]]
