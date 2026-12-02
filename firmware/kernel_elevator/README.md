# The elevator on the Knuth kernel, bare: no HAL, no CubeMX

The C++ elevator on the Knuth kernel for a NUCLEO-G431RB, built from this
repository's sources (`knuth_kernel`, `elevator/cpp_embedded_kernel`) with
**CMSIS only**: no HAL, no CubeMX, no CubeIDE. One script fetches CMSIS,
builds, flashes and checks the run. The kernel runs at two NVIC priority levels:
the elevator on level 14 (CORDIC's spare vector), level 15 in PendSV, empty for
now ([SCHEME.md](../../knuth_kernel/port/stm32g4/SCHEME.md)).

```
./setup.sh           # fetch + build -> build/elevator.elf
./setup.sh test      # build, flash, wait for the run, read the numbers: PASS = 544 steps,
                     # checksum 2487227626, 473 wakes, idle within the run, stack guard on, 0 faults
```

Expected, as in the CubeIDE project: 544 steps, checksum 2487227626, no
refused operations; the cycle counts depend on the compiler version.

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

## Reference: the same elevator in the CubeIDE project (HAL)

The numbers to compare this build with. Elevator-Primes, a CubeIDE project
with only the kernel and the elevator: 66 users, 1 Knuth unit = 1 ms, 170 MHz,
SysTick off (`HAL_Tick_From_TIM2`), GCC 14.3, `-O3`, on the C++ `-std=c++20
-flto -DNDEBUG`, `POOL_SIZE` 128. Every run: 544 steps, checksum 2487227626, no
refused operations, no dropped trace records.

| | Trace off | Trace on | Old project (link + OLED in main) |
|---|---:|---:|---:|
| Cycles per step | **219** | 518 | — |
| Longest step (cycles) | 665 | 1294 | — |
| Lateness max / average | 6 µs / 286 ns | 7 µs / 408 ns | 6 µs / 327 ns |
| Wake-ups | 473 | 1640 | 473 |
| CPU awake (of 10.36 s) | **1.31 ms** | 30.4 ms | 2.70 ms |
| Idle | 99.99 % | 99.7 % | 99.97 % |

- **Trace off:** the steps take 119 530 cycles (0.70 ms); the other 0.61 ms is
  the wake-ups themselves (interrupt entry and exit, PendSV, one pass of main):
  about 220 cycles (1.3 µs) per wake-up.
- **Trace on** (`TRACE`, lines over LPUART1 DMA at 921 600 baud): +299 cycles
  per step for writing the records in PendSV; about 29 ms in main, mostly
  `snprintf` in `format_trace`: 392 lines at about 10 400 cycles each (measured
  later with DWT, below); +1167 wake-ups, three interrupts per line (HAL's DMA
  half-transfer and transfer-complete, then the UART's transfer-complete).
- **Old project:** the extra ~1.4 ms awake is main's other work (`Link_Poll`,
  the OLED, the trace poll). Its cycles per step were not recorded in that run.

These were measured with one kernel level, in PendSV. With the two levels (trace
off) the steps, checksum and wakes are the same. The lateness is too, once the
alarm path takes its level as a template argument; reading the level table at run
time (the first version) cost lateness and awake time. The Elevator-Primes rows
were measured with `-flto` on the C++ only, except the last one, with `-flto` on the
C as well (CubeIDE's Debug configuration now, and its CMake build). The earlier
versions no longer build against today's `main.c`, so they weren't re-measured:

| | Lateness max / average | CPU awake |
|---|---:|---:|
| Elevator-Primes, one level (above) | 6 µs / 286 ns | 1.31 ms |
| Elevator-Primes, two levels, table at run time | 6 µs / 1.17 µs | 1.78 ms |
| Elevator-Primes, two levels, templates | 5 µs / 0.28 µs | 1.37 ms |
| Elevator-Primes, two levels, templates, `-flto` on the C too | 5 µs / 0.27 µs | 1.28 ms |
| Elevator-Primes, the same, hot path in CCM SRAM (now) | **4 µs / 0.16 µs** | **1.03 ms** |
| This build, one level | 5 µs / 0.28 µs | 1.33 ms |
| This build, two levels, table at run time | 5 µs / 0.77 µs | 1.61 ms |
| This build, two levels, templates | 5 µs / 0.28 µs | 1.32 ms |
| This build, two levels, templates, hot path in CCM SRAM (now) | **3 µs / 0.15 µs** | **1.10 ms** |

**The hot path in CCM SRAM** (December 2026): the three handlers and the elevator's
steps run from the 10 KB CCM SRAM (`KERNEL_HOT`, see
[the kernel README](../../knuth_kernel#on-the-board-two-kernel-levels)), without flash wait states.
Flash → CCM, 66 users, every run with 544 steps and the same checksum:

| | This build | Elevator-Primes, trace off | Elevator-Primes, trace on |
|---|---:|---:|---:|
| Cycles per step | 229 → **153** (−33 %) | 224 → **149** (−34 %) | 546 → **281** (−49 %) |
| Longest step (cycles) | 659 → 384 | 693 → 379 | 1 280 → 635 |
| Lateness max / average | 5 µs / 0.28 µs → **3 µs / 0.15 µs** | 5 µs / 0.26 µs → **4 µs / 0.16 µs** | 7 µs / 327 ns → **5 µs / 188 ns** |
| CPU awake (of 10.36 s) | 1.32 → 1.10 ms | 1.24 → 1.03 ms | 8.79 → 7.58 ms |
| Wake-ups | 473 | 473 | 1 257 |

- **Trace on** sends 392 lines over LPUART1 DMA, with the output byte-identical to the
  PC's and 0 records dropped. Its record path is `trace_record`, one ordinary function
  in CCM: the `trace` template only packs the numbers and is always inlined, because GCC
  can't place a function template in CCM (on a function template, LTO drops a section
  attribute, and without LTO it's an error). While two copies of the template still ran
  from flash, the same run took 454 cycles per step (longest 1 157): about 240 cycles
  more per `trace()` call. `format_trace` runs on level 15 and stays in flash, unchanged
  at about 1 390 cycles per line, which shows that only the moved code got faster.

### The trace's formatter

`format_trace` measured with DWT, line by line, in Elevator-Primes with the trace
on (66 users, two kernel levels, `-O3`). Every version sends the same 392 lines,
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
| `./setup.sh results` | read `elevator_phase`, `elevator_cpp.checksum`, `kernel_stats_level_14`, `elevator_cpp` (with `stack_used`), `is_stack_guard_on`, `stack_guard_fault` from the board (GDB through OpenOCD) |
| `./setup.sh test` | `build`, `flash`, wait 12 s (the run takes 10.4 s), `results`, then PASS or FAIL: steps, checksum, 473 wakes, `idle_us` ≤ `elapsed_us`, the stack guard on and `stack_guard_fault.count` = 0. Wakes and idle catch broken sleep accounting, which steps and checksum don't (the `DBG_SLEEP` misfetch after `__WFI`) |
| `./setup.sh clean` | remove `build/` |

| Setting | Default |
|---|---|
| `TOOLCHAIN_DIR=<path>` | `arm-none-eabi-gcc` from `PATH` |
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
went (painted): 228 of 896 bytes in a normal run. How it works:
[SCHEME.md](../../knuth_kernel/port/stm32g4/SCHEME.md#the-stack-guard-stack_guardc).

**Why 128 bytes and not 32.** The first FPU instruction in thread mode sets
`CONTROL.FPCA`. From then on every exception taken from `main` reserves the
extended frame, 104 bytes (`EXC_RETURN` = `0xFFFFFFE9`). No `float` is needed
for that: the compiler uses FPU registers to move memory. Which code does it
first depends on the build:

| Build | Compiler | What sets `FPCA` first |
|---|---|---|
| Bare build | GCC 10.3 | `stack_guard_init()`: the paint loop compiles to `vldr` + `vstmia` (FPU registers). There's no BSP in this build. |
| Elevator-Primes | GCC 14.3 (CubeIDE) | `BSP_LED_Init` and `BSP_PB_Init` (`vldr`/`vstr d7`). Here the same paint loop compiles to `strd r2, r2, [r3]`, plain integer registers. |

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
