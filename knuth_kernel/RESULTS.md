# Knuth kernel: the board numbers

The one place for the kernel elevator's current numbers on the NUCLEO-G431RB. Other
docs link here instead of repeating them. Two builds of the same elevator:

- **bare build:** [firmware/kernel_elevator](../firmware/kernel_elevator), CMSIS only,
  checked by `./setup.sh test`.
- **Kernel-Elevator:** the CubeIDE project (HAL),
  built from this checkout ([CUBEIDE.md](../elevator/cpp_embedded_kernel/board/CUBEIDE.md)),
  with and without `TRACE` (392 lines over LPUART1 DMA at 921,600 baud).

Every run: 66 users, 544 steps, checksum 2487227626, the trace byte-identical to the
PC's. What each field means: [SCHEME.md](port/stm32g4/SCHEME.md#the-levels-handlers-and-the-drain-loop-kernel_portcpp), "stats".

## Now

The hot path in CCM SRAM, prefetch off. A column holds since the run in its first row:
the date, the commit (`+`: with code changes not committed yet) and the compiler.

<!-- now: tools/results_now.py rewrites this table -->

| | bare build | Kernel-Elevator | Kernel-Elevator, `TRACE` |
|---|---:|---:|---:|
| since | 2026-12-13, 9ae42c8+, gcc 14.3.1 | 2026-12-13, 9ae42c8, gcc 14.3.1 | 2026-12-13, 9ae42c8, gcc 14.3.1 |
| CPU wakes | 473 | 473 | 1,476 |
| level 14: cycles per step (longest) | 148 (380) | 148 (381) | 282 (643) |
| level 14: lateness max / average | 4 µs / 154 ns | 4 µs / 158 ns | 5 µs / 195 ns |
| level 14: runs | 474 | 474 | 474 |
| level 15: steps, runs, lateness max | 0, 1, — | 0, 1, — | 600, 819, 8 µs |
| `format_trace`, cycles a line (longest) | — | — | 1,394 (1,932) |
| awake, of 10.36 s | 1.11 ms | 1.08 ms | 8.65 ms |
| `stack_used`, of 896 bytes | 216 | 288 | 356 |
| refused, dropped, TX timeouts | 0 | 0 | 0 |

<!-- /now -->

**How:** after the run, GDB reads `elevator_cpp` and `kernel_stats_level_14` (and `_15`),
and [tools/results_now.py](../tools/results_now.py) rewrites the build's column when a
number changed: `./setup.sh test` calls it after a PASS; for Kernel-Elevator, pipe GDB's
`name=value` lines into it (the format is in its header). Or stop at `elevator_finish()`
in CubeIDE. Cycles per step = `busy_cycles / steps`;
average lateness = `late_sum_us / steps`; awake = `elapsed_us - idle_us`. `stack_used` is
`stack_guard_depth()` at the end of the run: the deepest the stack went. A run is
deterministic: two runs of one build give the same numbers.

## History

One row per change that moved a number. The why is in the linked doc. The rows before
2026-12-13 are copied from the docs of their day; the 2026-12-13 rows were measured
for this file.

### Trace off

Lateness max / average, then the time awake.

| Date | Change | bare build | Kernel-Elevator | Why |
|---|---|---|---|---|
| 2026-10-24 | the kernel on the board: one level, in PendSV | 5 µs / 0.28 µs, 1.33 ms | 6 µs / 286 ns, 1.31 ms | [pendsv/README.md](../elevator/cpp_embedded_kernel/board/pendsv/README.md) |
| 2026-11-23 | two levels, the level table read at run time | 5 µs / 0.77 µs, 1.61 ms | 6 µs / 1.17 µs, 1.78 ms | [SCHEME.md](port/stm32g4/SCHEME.md) |
| 2026-11-23 | two levels, templates on the level | 5 µs / 0.28 µs, 1.32 ms | 5 µs / 0.28 µs, 1.37 ms | [SCHEME.md](port/stm32g4/SCHEME.md) |
| 2026-11 | `-flto` on the C too (Kernel-Elevator) | | 5 µs / 0.27 µs, 1.28 ms | |
| 2026-11-26 | one `Kernel` for both levels | | 5 µs / 0.26 µs, 1.24 ms | [SCHEME.md](port/stm32g4/SCHEME.md) |
| 2026-12-02 | the hot path in CCM SRAM: 229 → 153 and 224 → 149 cycles per step | 3 µs / 0.15 µs, 1.10 ms | 4 µs / 0.16 µs, 1.03 ms | [kernel_hot.hpp](port/stm32g4/kernel_hot.hpp) |
| 2026-12-13 | measured again (Now) | 4 µs / 154 ns, 1.11 ms | 4 µs / 158 ns, 1.08 ms | see Drift |
| 2026-12-13 | the bare build on CubeIDE's gcc 14.3.1, like Kernel-Elevator (was 10.3.1, from `PATH`): 152 → 148 cycles per step (longest 386 → 380), `stack_used` 208 → 216, flash 12,288 → 12,064 B | 4 µs / 154 ns, 1.11 ms | | one compiler for both builds |

### With `TRACE` (Kernel-Elevator)

| Date | Change | Cycles per step | Lateness max / average | CPU wakes | Awake | Why |
|---|---|---:|---:|---:|---:|---|
| 2026-10-30 | records on a circle of buffers, `snprintf` in `main` | 518 | 7 µs / 408 ns | 1,640 | 30.4 ms | [firmware README](../firmware/kernel_elevator/README.md) |
| 2026-11-24 | `format_trace` with `std::to_chars` | | | | 14.5 ms | [the trace's formatter](../firmware/kernel_elevator/README.md#the-traces-formatter) |
| 2026-11-25 | digits written by hand | | | | 9.2 ms | the same |
| 2026-11-27 | DMA half-transfer interrupt off | | | 1,649 → 1,257 | | |
| 2026-11-30 | the drain on level 15, woken by `trace()` | +70 a `trace()` | 7 µs | 1,257 | | [SCHEME_EVENTS.md](port/stm32g4/SCHEME_EVENTS.md#the-first-user-the-trace-drain) |
| 2026-12-02 | the hot path in CCM SRAM | 546 → 281 | 5 µs / 188 ns | 1,257 | 8.79 → 7.58 ms | [kernel_hot.hpp](port/stm32g4/kernel_hot.hpp) |
| 2026-12-02 | prefetch on: measured, left off | | | | 7,578 → 6,983 µs | [Notes](#notes-on-the-rows) |
| 2026-12-13 | the TX timeout node | 282 | 5 µs / 195 ns | 1,257 → 1,476 | 7,623 → 8,654 µs | [SCHEME_EVENTS.md](port/stm32g4/SCHEME_EVENTS.md#the-second-user-the-tx-timeout) |
| 2026-12-13 | prefetch on, measured again: still left off | 282 | 5 µs / 193 ns | 1,476 | 8,650 → 8,176 µs | [Notes](#notes-on-the-rows) |

### Notes on the rows

- **The first version, SysTick on** (October 2026, [pendsv/README.md](../elevator/cpp_embedded_kernel/board/pendsv/README.md),
  `-O2`): lateness 6 µs / 301 ns, awake 12.2 ms, about 10,900 wake-ups, mostly HAL's
  1 ms tick. With `HAL_GetTick()` from TIM2 and SysTick off: 475 wake-ups, 2.65 ms.
- **One level, Kernel-Elevator:** 219 cycles per step (longest 665), idle 99.99 %. The
  steps take 119,530 cycles (0.70 ms); the other 0.61 ms awake is the wake-ups
  themselves (interrupt entry and exit, PendSV, one pass of `main`): about 220 cycles
  (1.3 µs) per wake-up.
- **The same with `TRACE`:** 518 cycles per step (longest 1,294), +299 for writing the
  records; about 29 ms in `main`, mostly `snprintf` in `format_trace` (about 10,400
  cycles a line); +1,167 wake-ups, three interrupts per line (HAL's DMA half-transfer
  and transfer-complete, then the UART's transfer-complete).
- **Before Kernel-Elevator,** the old project (the Pi link and the OLED in `main`):
  6 µs / 327 ns, 2.70 ms awake, about 1.4 ms of it `main`'s other work.
- **Flags:** the Kernel-Elevator rows before "`-flto` on the C too" had `-flto` on the
  C++ only. Those versions no longer build against today's `main.c`, so they weren't
  measured again.
- **The hot path in CCM SRAM:** the longest step 659 → 384 (bare build), 693 → 379
  (Kernel-Elevator), 1,280 → 635 (`TRACE`). `format_trace` stayed in flash, at about
  1,390 cycles a line: only the moved code got faster. In flash, the code's layout
  alone moved `busy_cycles` by up to ±4,000; level 14 now runs entirely from CCM, so its
  numbers no longer depend on the layout.
- **Prefetch on** (`PRFTEN`), the same build: `format_trace` 1,391 → 1,305 cycles a
  line (longest 1,887 → 1,792); level 14's `busy_cycles` 153,524 either way, since it
  runs from CCM. Left off: it speeds up only what's still in flash.
- **Prefetch on, measured again** (2026-12-13, the "Now" binaries, `PRFTEN` set from GDB
  at reset; HAL leaves it alone with `PREFETCH_ENABLE 0U`): with `TRACE`, `format_trace`
  1,394 → 1,299 cycles a line (longest 1,932 → 1,831), level 15's `busy_cycles`
  826,301 → 754,229 (−8.7 %), its lateness max 8 → 7 µs, awake 8,650 → 8,176 µs
  (−5.5 %); level 14's `busy_cycles` 153,672 either way. Trace off: no change at all
  (awake 1,080 µs, level 14 80,407 cycles), only the setup in flash, 13,119 → 13,028
  cycles.

## Drift

Not yet traced to a commit:

- **Bare build, since 2026-12-02:** maximum lateness 3 → 4 µs and `stack_used`
  220 → 208 bytes; cycles per step 153 → 152. Between them: the operation stack
  (2026-12-10) and the per-level `wakes` (2026-12-13). The 2026-12-13 side is gcc 10.3.1;
  the 2026-12-02 compiler wasn't recorded.
- **Kernel-Elevator, trace off, the awake part:** awake 1,054 → 1,080 µs on 2026-12-13,
  after `main.c` gained the per-level numbers and `stack_used`. The code layout below
  accounts for only 1 µs of it.

Explained (2026-12-13):

- **Kernel-Elevator against the bare build, trace off:** `busy_cycles` 80,407 against
  80,241, with the same gcc 14.3.1 and the same elevator code: 166 cycles over the 544
  steps, 0.3 a step. Kernel-Elevator also gave 80,241 until `main.c` gained the per-level
  numbers and `stack_used`. The cause is code layout. The steps in CCM are the same size
  in both builds, but Kernel-Elevator compiles `main.c` with LTO too, and its globals move
  the kernel's data. In `CORDIC_IRQHandler` (level 14's loop, with `kernel.step` inlined)
  that gives other offsets, one more `add.w`, and two branch targets 2 bytes off word
  alignment. With every branch target aligned, the two builds give the same
  `busy_cycles`:

  | alignment | flags | bare build | Kernel-Elevator | cycles a step | longest step |
  |---|---|---:|---:|---:|---:|
  | compiler default | none | 80,241 | 80,407 | 148 | 380 / 381 |
  | 4 | `-falign-labels=4 -falign-jumps=4 -falign-loops=4` | 81,909 | 81,909 | 151 | 380 |
  | 8 | `-falign-labels=8 -falign-jumps=8 -falign-loops=8` | 83,125 | 83,125 | 153 | 386 |
  | 16 | `-falign-labels=16 -falign-jumps=16 -falign-loops=16` | 88,235 | 88,235 | 162 | 400 |

  Left at the compiler's. CCM has no wait states and the core fetches 4 bytes at a time,
  so wider alignment can't save a fetch; it only adds NOPs that run on the paths falling
  into a label.
- **The setup on gcc 14.3.1, bare build:** `start_cycles` 4,702 → 14,914 with the compiler
  switch. The setup mostly clears memory: the pool's 32 nodes (`T()`, a 52-byte `memset`
  each) and five 44-byte `memset`s, about 1.9 KB, from the same 12 call sites on both
  compilers. `--specs=nano.specs` links `libc_nano.a`, which CubeIDE's toolchain builds for
  size: its `memset` stores one byte per loop (16 bytes of code), while gcc 10.3.1's
  (Ubuntu's) stores words (164 bytes). At about 5 cycles a byte, that is about 10,000
  cycles: the difference, worked out from the code, not timed alone. The same toolchain's
  full `libc.a` has the word version (`memset` 156 bytes, `memcpy` 308 against 28). Left
  as it is. The setup runs once, before Knuth's time 0, and level 14 calls nothing in
  flash, so the steps never use the library's `memset`.
