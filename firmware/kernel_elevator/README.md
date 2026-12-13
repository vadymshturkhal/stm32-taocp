# The elevator on the Knuth kernel, bare: no HAL, no CubeMX

The C++ elevator on the Knuth kernel for a NUCLEO-G431RB, built from this
repository's sources (`knuth_kernel`, `elevator/cpp_embedded_kernel`) with
**CMSIS only**: no HAL, no CubeMX, no CubeIDE. One script fetches CMSIS,
builds, flashes and checks the run. The kernel runs at two NVIC priority levels:
the elevator on level 14 (CORDIC's spare vector), level 15 in PendSV, empty for
now ([SCHEME.md](../../knuth_kernel/port/stm32g4/SCHEME.md)).

```
./setup.sh           # fetch + build -> build/elevator.elf
./setup.sh test      # build, flash, wait for the run, read the numbers: PASS = steps, checksum
                     # and wakes as EXPECT_* in setup.sh, idle within the run, stack guard on, 0 faults;
                     # then the bare build's column of knuth_kernel/RESULTS.md "Now", if a number changed
```

Expected, as in Kernel-Elevator: 544 steps, checksum 2487227626, no refused
operations. The rest depends on the compiler version:
[RESULTS.md](../../knuth_kernel/RESULTS.md).

## How to build

```
./setup.sh
```

The first run fetches CMSIS into `third_party/cmsis` and checks its SHA-256
sums; then CMake configures and builds `build/elevator.elf` and
`build/elevator.map` from the kernel and the elevator in this checkout
(`../..`). Later runs rebuild only what changed.

**The compiler** on Linux (Debian, Ubuntu), from the distribution's packages:

```
sudo apt install gcc-arm-none-eabi libnewlib-arm-none-eabi libstdc++-arm-none-eabi-newlib
```

The C++ headers (`<optional>`, `<atomic>`, `<concepts>`) come from
`libstdc++-arm-none-eabi-newlib`, the C library from `libnewlib-arm-none-eabi`.
The compiler needs GCC >= 10 for C++20 (Ubuntu 22.04: 10.3). It has no GDB:
see "On the board" below. With the compiler on PATH, `./setup.sh` needs no
`TOOLCHAIN_DIR`.

**Another compiler**, for example CubeIDE's GCC 14.3:

```
./setup.sh clean                              # CMake keeps the compiler a build folder was configured with
TOOLCHAIN_DIR=<folder with arm-none-eabi-gcc> ./setup.sh build
```

Later runs without `TOOLCHAIN_DIR` use build/'s (setup.sh reads it from the CMake cache),
so GDB comes from the same folder. Another `TOOLCHAIN_DIR` (empty for `PATH`'s) stops
with "clean first" instead of being ignored.

**Watch out:** the compiler is part of [RESULTS.md "Now"](../../knuth_kernel/RESULTS.md#now),
measured on CubeIDE's GCC 14.3 like Kernel-Elevator. A `./setup.sh test` on another one
(Ubuntu's GCC 10.3 after a `clean`, say) rewrites the bare build's column with that
compiler's numbers; its "since" cell names the compiler.

**Plain CMake**, without the script (after one `./setup.sh fetch`):

```
cmake -S . -B build -G Ninja -DCMAKE_TOOLCHAIN_FILE=cmake/arm-none-eabi.cmake   # optional: -DTOOLCHAIN_DIR=<folder> -DKNUTH_KERNEL_STATS=ON
cmake --build build
```

Without Ninja, leave out `-G Ninja` (Make).

**On the board** (the NUCLEO-G431RB on USB): `./setup.sh test` flashes
`build/elevator.elf`, waits for the run and prints PASS or FAIL. `./setup.sh
results` reads the numbers again; the board must still hold that `.elf`, since
GDB takes the variables' addresses from it.

These need OpenOCD and a GDB for ARM. On Linux (Debian, Ubuntu), together
with the compiler, everything in one line:

```
sudo apt install openocd gdb-multiarch gcc-arm-none-eabi libnewlib-arm-none-eabi libstdc++-arm-none-eabi-newlib
```

Instead of `gdb-multiarch`, the `arm-none-eabi-gdb` next to the compiler works
too: `TOOLCHAIN_DIR=<folder with arm-none-eabi-gdb> ./setup.sh test` (CubeIDE
ships one in `plugins/*gnu-tools-for-stm32*/tools/bin`).

**CubeIDE's OpenOCD** instead of a system one (paths under `~/st/STM32CubeIDE_*/plugins`):

```
OPENOCD=.../com.st.stm32cube.ide.mcu.externaltools.openocd.linux64_*/tools/bin/openocd \
OPENOCD_SCRIPTS=.../com.st.stm32cube.ide.mcu.debug.openocd_*/resources/openocd/st_scripts \
STLINK_CFG=stlink-dap.cfg ./setup.sh test
```

`setup.sh` passes `set ENABLE_LOW_POWER 1`: without it, ST's `stm32g4x.cfg`
clears `DBG_SLEEP` in `DBGMCU_CR` on attach, and attaching to the core asleep
in `__WFI` fails with "Examination failed".

## Reference: the same elevator in Kernel-Elevator (HAL)

Kernel-Elevator, the CubeIDE project (its folder is `Elevator-Primes`), runs the same
kernel and elevator with the HAL: 66 users, 1 Knuth unit = 1 ms, 170 MHz, SysTick off
(`HAL_Tick_From_TIM2`), GCC 14.3, `-O3`, `-flto` on the C and the C++, `POOL_SIZE` 128,
with or without the trace. Both builds' numbers, now and after each change:
[RESULTS.md](../../knuth_kernel/RESULTS.md).

### The trace's formatter

`format_trace` measured with DWT, line by line, in Kernel-Elevator with the trace
on (November 2026, 66 users, two kernel levels, `-O3`). Every version sends the same 392 lines,
byte for byte, as the PC build and its golden traces.

With `-flto` on the C++ only:

| `format_trace` | Cycles a line, average / longest | CPU awake | Flash (`text`) |
|---|---:|---:|---:|
| `snprintf` (newlib) | 10 389 / 13 758 | 29.8 ms | 25 808 B |
| `std::to_chars`, the action's `%u` read at run time | 4 331 / 9 861 | 16.0 ms | 24 208 B |
| `std::to_chars`, the action's `{}` checked at compile time | 3 733 / 6 529 | 14.5 ms | 24 404 B |
| Digits written by hand, the action's `{}` checked at compile time | 1 354 / 1 828 | 9.2 ms | 23 824 B |

With `-flto` on the C and the C++ (CubeIDE's Debug configuration now, and the CMake
build, which gives the same `.text` byte for byte). The HAL, `main.c` and `uart_tx`
then inline with the C++, and the trace's poll inlines into `main`:

| `format_trace` | Cycles a line, average / longest | CPU awake | Flash (`text`) |
|---|---:|---:|---:|
| `std::to_chars`, the action's `{}` checked at compile time | 3 740 / 6 545 | 13.8 ms | 22 356 B |
| Digits written by hand, the action's `{}` checked at compile time (now) | **1 430 / 1 952** | **8.6 ms** | **21 732 B** |

- **`snprintf` parses its format on every call**, and newlib is precompiled, so our
  flags don't reach it: 10 582 cycles at `-O2`, 10 389 at `-O3 -flto`. It also
  links newlib's `printf` engine.
- **`std::to_chars`** (C++17) writes a number with no format string and no locale,
  and is compiled with our code: at `-O3 -flto` it and the small helpers around it
  inline into one function. At `-O2` without LTO it takes 7 775 cycles.
- **But libstdc++'s `to_chars` copies its digit table first.** In GCC 14.3's
  `bits/charconv.h`, `__to_chars_10_impl` holds the table `"000102…99"` as a
  non-`static` `constexpr char __digits[201]` (a `constexpr` function can't have a
  `static` local before C++23), and GCC doesn't move it to flash. So every number of
  10 or more starts with a 201-byte `memcpy` onto the stack, newlib-nano's, which is
  built for size; the disassembly shows it as `movs r2, #201; bl memcpy`. No flag or
  `-std` changes it.
- **The digits written by hand** (`digit_count`, then `put` from the last digit back):
  `/ 10` and `% 10` by a constant compile to a `umull` and a shift, and most numbers
  here are one or two digits. Against the `to_chars` version, rebuilt and run side by
  side on the same day: 2.6 times fewer cycles with LTO on everything, 2.7 with LTO
  on the C++ only (`to_chars` then: 3 720 / 6 522, 14.6 ms, 24 452 B); about −625 B
  of flash; the same 392 lines. With LTO on the C++ only, where the trace's poll is
  still a function of its own, its stack frame goes from 280 to 56 bytes, which
  matters once the formatting moves onto kernel level 15. The cost is the standard
  function: the reason is in the comment at the top of `trace.cpp`, so it isn't put
  back.
- **LTO on the C as well** makes everything else faster (`busy_cycles` 279 268 →
  269 818, 2.1 KB less flash) but the formatting 5.6 % slower (1 354 → 1 430): the
  code is inlined and placed differently. Not explained further.
- **The compile-time check** (`TraceFormat` in `trace.hpp`): an action is text with a
  `{}` per number, as `std::format` writes it. Its constructor is `consteval`, so a
  wrong count stops the build (`trace_format_does_not_match_its_arguments`), and the
  numbers must be unsigned and at most 32 bits, at most 4 (`TraceNumbers`). It runs
  with or without `TRACE`. At run time `format_trace` only replaces each `{}`.
- The longest line includes whatever preempted it (a level-14 step, TIM2, the UART);
  the average is the formatting itself.

## Commands

| Command | What it does |
|---|---|
| `./setup.sh` | `fetch`, then `build` |
| `./setup.sh fetch` | CMSIS into `third_party/cmsis` (pinned commits, SHA-256 checked) |
| `./setup.sh build` | CMake configure and build: `build/elevator.elf`, `build/elevator.map` |
| `./setup.sh flash` | build (only what changed), then program the board over the ST-LINK (OpenOCD) |
| `./setup.sh results` | read `PRINTS` (`elevator_phase`, `elevator_cpp`, `kernel_stats_level_14` and `_15`, `is_stack_guard_on`, `stack_guard_fault`) from the board (GDB through OpenOCD), one `name=value` line each |
| `./setup.sh test` | `build`, `flash`, wait 12 s (the run takes 10.4 s), `results`, then PASS or FAIL: steps, checksum and wakes (`EXPECT_*`), `idle_us` ≤ `elapsed_us`, the stack guard on and `stack_guard_fault.count` = 0. Wakes and idle catch broken sleep accounting, which steps and checksum don't (the `DBG_SLEEP` misfetch after `__WFI`). After a PASS, [tools/results_now.py](../../tools/results_now.py) rewrites the bare build's column of [RESULTS.md "Now"](../../knuth_kernel/RESULTS.md#now) if a number changed (not with `STATS=1`); `build/results.txt` keeps the run's lines |
| `./setup.sh clean` | remove `build/` |

| Setting | Default |
|---|---|
| `TOOLCHAIN_DIR=<path>` | build/'s, the one it was configured with; without build/, `arm-none-eabi-gcc` from `PATH`. Another one: `./setup.sh clean` first |
| `STATS=1` | off; on: `KNUTH_KERNEL_STATS` (the WAIT list's counters: sortins, list and walk lengths) |

Needs: `curl`, `sha256sum`, `cmake` >= 3.20, `arm-none-eabi-gcc` >= 10
(C++20); for `flash`, `results` and `test` also `openocd` and `gdb`
(`arm-none-eabi-gdb` or `gdb-multiarch`). Ninja is used when it is installed.

## The stack guard

`main` calls `stack_guard_init()` first
([stack_guard.c](../../knuth_kernel/port/stm32g4/stack_guard.c)). It paints the
stack with `0xDEADBEEF` and makes the bottom 128 bytes of the 1 KB stack
(`0x20005400`–`0x2000547F`, MPU region 0; the stack tops out at `0x20005800`, under the
CCM SRAM that holds the hot path) inaccessible. An overflow becomes a
HardFault, which records the fault in `stack_guard_fault`, instead of silently
overwriting the heap. `stack_used` in `elevator_cpp` is the deepest the stack
went (painted), in bytes of the 896
([RESULTS.md](../../knuth_kernel/RESULTS.md)). How it works:
[SCHEME.md](../../knuth_kernel/port/stm32g4/SCHEME.md#the-stack-guard-stack_guardc).

**Why 128 bytes and not 32.** The first FPU instruction in thread mode sets
`CONTROL.FPCA`. From then on every exception taken from `main` reserves the
extended frame, 104 bytes (`EXC_RETURN` = `0xFFFFFFE9`). No `float` is needed
for that: the compiler uses FPU registers to move memory. Which code does it
first depends on the build:

| Build | Compiler | What sets `FPCA` first |
|---|---|---|
| Bare build | GCC 10.3 | `stack_guard_init()`: the paint loop compiles to `vldr` + `vstmia` (FPU registers). There's no BSP in this build. |
| Kernel-Elevator | GCC 14.3 (CubeIDE) | `BSP_LED_Init` and `BSP_PB_Init` (`vldr`/`vstr d7`). Here the same paint loop compiles to `strd r2, r2, [r3]`, plain integer registers. |

So assume the extended frame in every build: a 104-byte frame that starts
above a 128-byte guard can't end below it. The size is `_Stack_Guard_Size` in
[stm32g431rb.ld](stm32g431rb.ld), with `ASSERT`s for its alignment.

## What replaces the CubeMX project

| File | Replaces |
|---|---|
| `src/clock.c` | `SystemClock_Config`: 170 MHz from the HSI in registers, the same steps HAL runs (range 1 boost, 4 flash wait states, PLL /4 x85 /2, the AHB /2 step above 80 MHz) |
| `src/main.c` | the generated `main.c`: `clock_170mhz()`, the priority grouping `HAL_Init` sets, `board_main()` |
| `src/board_main.c` | the same file as in the CubeIDE project: the elevator's start, end, statistics, the sleep loop, `PendSV_Handler` (kernel level 15) |
| `src/sbrk.c` | `sysmem.c`: the heap for `malloc` (the users' pool) |
| `src/init_fini.c` | `_init`/`_fini`: linked with `-nostartfiles`, so newlib's `crt0` (and the stdio it pulls in) is left out |
| `stm32g431rb.ld` | the generated linker script |
| `CMakeLists.txt`, `cmake/arm-none-eabi.cmake` | `.cproject`: the same flags (`-O3`; on the C++ `-std=c++20 -flto -DNDEBUG -fno-exceptions -fno-rtti`) |
| `third_party/cmsis` (fetched) | `Drivers/`: CMSIS 5.9.0 core headers (ARM) and cmsis-device-g4 v1.2.6 (ST: the device header, `system_stm32g4xx.c`, the startup file), both Apache-2.0 |

The kernel's port (`knuth_kernel/port/stm32g4`) needs only CMSIS; its HAL tick
(`HAL_Tick_From_TIM2`) is built only with `USE_HAL_DRIVER`, so here SysTick is
never started and the CPU wakes only at the kernel's deadlines.

Tested to build with GCC 10.3 (Ubuntu's `arm-none-eabi-gcc`) and GCC 14.3
(CubeIDE's), with no warnings.
