#!/usr/bin/env bash
# setup.sh - the C++ elevator on the Knuth kernel for a NUCLEO-G431RB, from nothing
#
#   ./setup.sh            fetch what is missing, configure, build -> build/elevator.elf
#   ./setup.sh fetch      only fetch CMSIS (pinned, checked); the kernel and the elevator
#                         are in this checkout (../..)
#   ./setup.sh build      only configure and build
#   ./setup.sh flash      build (only what changed), program the board over the ST-LINK (OpenOCD)
#   ./setup.sh results    read the numbers from the running board (GDB + OpenOCD)
#   ./setup.sh test       build, flash, wait for the run (~10.4 s), read, check 544 steps,
#                         checksum 2487227626, 473 wakes, idle within the run,
#                         the stack guard on and no HardFault; then rewrite the bare
#                         build's column of knuth_kernel/RESULTS.md "Now" if a number
#                         changed (tools/results_now.py; not with STATS=1)
#   ./setup.sh clean      remove build/ (third_party/ stays)
#
# Settings (environment):
#   TOOLCHAIN_DIR=<path>  the folder with arm-none-eabi-gcc (default: build/'s, else PATH;
#                         empty: PATH's). Another one than build/'s: ./setup.sh clean first
#   STATS=1               build with KNUTH_KERNEL_STATS (the WAIT list's counters)
#   OPENOCD=<path>        the openocd binary (default: from PATH), e.g. CubeIDE's
#   OPENOCD_SCRIPTS=<dir> its scripts folder (openocd reads this variable itself);
#                         CubeIDE's: .../com.st.stm32cube.ide.mcu.debug.openocd_*/resources/openocd/st_scripts
#   STLINK_CFG=<file>     the probe's interface script (default: stlink.cfg);
#                         stlink-dap.cfg for CubeIDE's OpenOCD (its stlink.cfg loops)
#
# Needs: curl, sha256sum, cmake >= 3.20, arm-none-eabi-gcc >= 10 (C++20);
# for flash/results/test also openocd and gdb (arm-none-eabi-gdb or gdb-multiarch);
# python3 to write "Now" (skipped without it).
set -euo pipefail

HERE="$(cd "$(dirname "$0")" && pwd)"
BUILD="$HERE/build"
THIRD="$HERE/third_party"
ELF="$BUILD/elevator.elf"

# Pinned versions: CMSIS 5.9.0 (ARM) and cmsis-device-g4 v1.2.6 (ST), both Apache-2.0
CMSIS_CORE_SHA=2b7495b8535bdcb306dac29b9ded4cfb679d7e5c
CMSIS_G4_SHA=25664ddc3a7624ae9627ae8c4c672073dc5b2539
CORE_URL="https://raw.githubusercontent.com/ARM-software/CMSIS_5/$CMSIS_CORE_SHA"
G4_URL="https://raw.githubusercontent.com/STMicroelectronics/cmsis-device-g4/$CMSIS_G4_SHA"

EXPECT_STEPS=544
EXPECT_CHECKSUM=2487227626
EXPECT_WAKES=473             # main's sleeps: a wrong count means the sleep accounting broke
                             # (e.g. the DBG_SLEEP misfetch after __WFI, ES0431 2.2.7)
PRINTS=(elevator_phase elevator_cpp kernel_stats_level_14 kernel_stats_level_15
        is_stack_guard_on stack_guard_fault)   # what results reads, one "name=value" line each
OPENOCD="${OPENOCD:-openocd}"
# ENABLE_LOW_POWER=1: ST's stm32g4x.cfg otherwise CLEARS DBGMCU_CR's DBG_SLEEP/STOP/STANDBY
# on attach, and an attach to the core sleeping in __WFI (most of the run, all of it
# after) loses the bus: "Examination failed". Upstream's script sets them anyway.
OPENOCD_ARGS=(-c "set ENABLE_LOW_POWER 1" -f "interface/${STLINK_CFG:-stlink.cfg}" -f target/stm32g4x.cfg)

say() { printf '\n== %s\n' "$*"; }
die() { printf 'setup.sh: %s\n' "$*" >&2; exit 1; }
need() { command -v "$1" >/dev/null || die "needs $1"; }
tool() { if [ -n "${TOOLCHAIN_DIR:-}" ]; then echo "$TOOLCHAIN_DIR/arm-none-eabi-$1"; else echo "arm-none-eabi-$1"; fi; }

get() {   # get <url> <file>: download once
    [ -f "$2" ] && return 0
    mkdir -p "$(dirname "$2")"
    curl -fsSL -o "$2.part" "$1" || die "download failed: $1"
    mv "$2.part" "$2"
}

fetch() {
    need curl; need sha256sum
    say "CMSIS (pinned)"
    local core="$THIRD/cmsis/core" dev="$THIRD/cmsis/device" f
    for f in core_cm4.h cmsis_compiler.h cmsis_gcc.h cmsis_version.h mpu_armv7.h; do
        get "$CORE_URL/CMSIS/Core/Include/$f" "$core/$f"
    done
    get "$CORE_URL/LICENSE.txt" "$core/LICENSE.txt"
    for f in stm32g4xx.h stm32g431xx.h system_stm32g4xx.h; do
        get "$G4_URL/Include/$f" "$dev/$f"
    done
    get "$G4_URL/Source/Templates/system_stm32g4xx.c" "$dev/system_stm32g4xx.c"
    get "$G4_URL/Source/Templates/gcc/startup_stm32g431xx.s" "$dev/startup_stm32g431xx.s"
    get "$G4_URL/LICENSE.md" "$dev/LICENSE.md"
    (cd "$HERE" && sha256sum --quiet -c third_party.sha256) || die "CMSIS checksums do not match"
    echo "ok: checksums match"
}

build() {
    need cmake
    say "configure and build"
    local gen=()
    command -v ninja >/dev/null && gen=(-G Ninja)
    cmake -S "$HERE" -B "$BUILD" "${gen[@]}" \
        -DCMAKE_TOOLCHAIN_FILE="$HERE/cmake/arm-none-eabi.cmake" \
        -DTOOLCHAIN_DIR="${TOOLCHAIN_DIR:-}" \
        -DKNUTH_KERNEL_STATS="$([ "${STATS:-0}" = 1 ] && echo ON || echo OFF)"
    cmake --build "$BUILD"
    echo "ok: $ELF"
}

flash() {
    need "$OPENOCD"
    [ -f "$ELF" ] || die "no $ELF: run ./setup.sh first"
    say "flash"
    "$OPENOCD" "${OPENOCD_ARGS[@]}" -c "program $ELF verify reset exit"
}

gdb_cmd() {
    local g
    for g in "$(tool gdb)" gdb-multiarch; do command -v "$g" >/dev/null && { echo "$g"; return; }; done
    die "needs arm-none-eabi-gdb or gdb-multiarch"
}

results() {
    need "$OPENOCD"
    [ -f "$ELF" ] || die "no $ELF: run ./setup.sh first"
    local ocd ex=() p   # GDB runs the pipe through a shell: quote each word
    ocd="$(printf '%q ' "$OPENOCD" -c 'gdb_port pipe; log_output /dev/null' "${OPENOCD_ARGS[@]}")"
    for p in "${PRINTS[@]}"; do ex+=(-ex "echo $p=" -ex "output $p" -ex 'echo \n'); done
    "$(gdb_cmd)" -q -batch -nx "$ELF" \
        -ex "target extended-remote | $ocd" "${ex[@]}" \
        -ex "monitor resume" \
        -ex "detach" 2>/dev/null | grep -E '^\w+='   # resume: detach through the pipe leaves the core halted
}

val() {   # val <name> [<field>]: a value from check's $out, the "name=value" lines of results
    local v; v="$(sed -n "s/^$1=//p" <<<"$out")"
    if [ -z "${2:-}" ]; then echo "$v"; else grep -o "\b$2 = [0-9]*" <<<"$v" | head -1 | grep -o '[0-9]*$'; fi
}

check() {   # check the output of results
    local out steps checksum done wakes idle elapsed guard faults
    out="$(results)"
    echo "$out"
    printf '%s\n' "$out" > "$BUILD/results.txt"
    done="$(val elevator_phase)"                  # 1 = ELEVATOR_PHASE_DONE
    checksum="$(val elevator_cpp checksum)"
    steps="$(val kernel_stats_level_14 steps)"
    wakes="$(val elevator_cpp wakes)"             # main's sleeps, not a level's runs
    idle="$(val elevator_cpp idle_us)"
    elapsed="$(val elevator_cpp elapsed_us)"
    guard="$(val is_stack_guard_on)"
    faults="$(val stack_guard_fault count)"
    if [ "$done" = 1 ] && [ "$steps" = "$EXPECT_STEPS" ] && [ "$checksum" = "$EXPECT_CHECKSUM" ] \
       && [ "$wakes" = "$EXPECT_WAKES" ] && [ -n "$idle" ] && [ -n "$elapsed" ] && [ "$idle" -le "$elapsed" ] \
       && [ "$guard" = 1 ] && [ "$faults" = 0 ]; then
        echo "PASS: $steps steps, checksum $checksum, $wakes wakes, idle $idle of $elapsed us, stack guard on, 0 faults"
    else
        echo "FAIL: done $done, steps $steps (want $EXPECT_STEPS), checksum $checksum (want $EXPECT_CHECKSUM)," \
             "wakes $wakes (want $EXPECT_WAKES), idle $idle us (want <= elapsed $elapsed)," \
             "stack guard $guard (want 1), faults $faults (want 0)"
        return 1
    fi
}

now() {   # the bare build's column of knuth_kernel/RESULTS.md "Now", from check's results
    if [ "${STATS:-0}" = 1 ]; then echo "Now: not written, STATS=1 is not the build it holds"; return; fi
    command -v python3 >/dev/null || { echo "Now: not written, needs python3"; return; }
    python3 "$HERE/../../tools/results_now.py" bare "$ELF" < "$BUILD/results.txt"
}

# CMake keeps the compiler build/ was first configured with, whatever TOOLCHAIN_DIR says later:
# unset, take build/'s (so GDB matches too); another one, start build/ over first
if [ -f "$BUILD/CMakeCache.txt" ] && [ "${1:-all}" != clean ]; then
    configured="$(sed -n 's/^TOOLCHAIN_DIR:PATH=//p' "$BUILD/CMakeCache.txt")"
    if [ -z "${TOOLCHAIN_DIR+set}" ]; then
        TOOLCHAIN_DIR="$configured"
    elif [ "${TOOLCHAIN_DIR%/}" != "${configured%/}" ]; then
        die "build/ is configured with TOOLCHAIN_DIR='$configured'; ./setup.sh clean first to change the compiler"
    fi
fi

case "${1:-all}" in
    all)     fetch; build ;;
    fetch)   fetch ;;
    build)   build ;;
    flash)   build; flash ;;
    results) results ;;
    test)    build; flash; say "the run (12 s)"; sleep 12; say "results"; check; say "Now"; now ;;
    clean)   rm -rf "$BUILD" ;;
    *)       sed -n '2,25p' "$0"; exit 1 ;;
esac
