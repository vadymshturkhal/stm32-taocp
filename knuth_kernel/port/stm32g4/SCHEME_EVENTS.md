# Events: the way an interrupt wakes a node

[SCHEME.md](SCHEME.md) shows how time wakes a kernel level. This file is about the
other way in: an interrupt (or another level) waking a node.

**Status:** `kernel_wake<P>(node)`, the wake stack, since 2026-11-30. Its first user is
the trace drain on level 15, woken by the elevator's `trace()` on level 14 and, after a
stall, by the TX-complete interrupt (priority 0). The button and the I2C DMA will be
next.

## The wake stack

The waker never touches level P's WAIT list (rule 1). It pushes the node on P's wake
stack and rings P; P's handler moves the woken nodes into its list.

```
 waker (any priority)                        level P's handler: run_level<P>()
 ─────────────────────                       ─────────────────────────────────
 kernel_wake<P>(node)                        has_woken<P>()? (one load)
   is_woken.exchange(true)? merged, return     take_woken<P>(now)   once, before the loop
   CAS push node on the list's woken_            woken_.exchange(nullptr)
   ring_at<P>() ────── pends P's IRQ ──────▶     each node: is_woken = false; immed
                                             for (;;) step<P>(now) ...
                                             arm<P>()
```

- **`WakeNode`** is a `WaitNode` with two atomics: `next_woken` (the stack's link) and
  `is_woken` (on the stack, or taken and not yet cleared). A plain `WaitNode` stays
  24 bytes; a `WakeNode` is 32. Each `WaitList` adds one `std::atomic<WakeNode*>
  woken_`, the top of its stack.
- **Any priority, no masking.** The push is a CAS (`ldrex`/`strex`): if anything
  preempts between the two, the exception clears the exclusive monitor, `strex` fails
  and the loop retries on the new top. The level takes the whole stack with one
  `exchange`, never one node at a time, so there is no ABA.
- **`is_woken` is the gate:** a node is on the stack at most once. A second wake before
  the take merges with the first (`wake` returns `false`), and only the winner rings.
- **The push comes before the ring,** with a compiler fence between them: a waker below
  P would otherwise let P run and find nothing.
- **Order:** the stack is newest first and each `immed` puts its node first, so woken
  nodes run in wake order, ahead of the nodes already due (Knuth's IMMED).
- **Once per run:** a wake during a run pends the level again, and the NVIC tail-chains
  into a new run that takes it. Checking at every pass of the loop cost 5 cycles a step
  for nothing.
- **The cost of an empty check:** `ldr`, `cmp`, `bne` per run: +0.2 cycles a step
  (`busy_cycles` 121,599 → 121,733, Elevator-Primes, 66 users).
- **Lock-free only:** `wait_list.hpp` `static_assert`s that both atomics are lock-free
  (LDREX/STREX, Cortex-M3 and up).

## Rules for a woken node

1. Attach it to its level (`kernel.attach<P>(node)`) and wake it only on that level;
   debug builds assert it.
2. A wake is a doorbell, not a message: N wakes give at most N runs (on the board, 392
   `trace()` calls gave 336 drain runs). The data waits in the waker's own queue, so
   the woken step handles everything pending, not one item.
3. `cancel` doesn't cancel a pending wake: a node still on the stack goes back into the
   list at the next take.
4. It outlives every wake: in practice a static.

## The first user: the trace drain

```
level 14   trace(): a record into trace_circle, then kernel_wake<15>(drain_node)
level 15   the drain: while a record waits: UART_TX_Begin, format_trace, UART_TX_Commit
prio 0     TxCplt / OnError free a line → UART_TX_OnLineDone(): wakes the drain if it stalled
```

When every TX buffer is busy the drain stops. It sets `drain_stalled` *before* trying
`UART_TX_Begin` once more, so a completion between the failed try and the flag is not
lost; the TX interrupt then wakes it with `drain_stalled.exchange(false)`.

**Measured** (Elevator-Primes, TRACE on, 66 users): the output is byte-identical (392
lines, 24,711 B), also with a 1-line TX circle (56 stalls, each woken by the TX
interrupt). The wake costs level 14 about 70 cycles per `trace()` (`busy_cycles`
268.6k → 296.2k against the drain in `main`), and the CPU wakes stay at 1,257: level 15
tail-chains after level 14.

## What was here before, and why it went

Each level's `Kernel` had an events circle (`CircleOfBuffers<WaitNode*, 8>`). An ISR
called `kernel_post(level, node)`: the node's address into the level's circle, then
`ring(level)`. Each pass of `run_level` took one event first (`start_event`) and
`immed`ed its node, so only the level's handler changed its list (rule 1).

It went on 2026-11-26 for two reasons:

1. **One producer per circle.** `post` is three steps, `assign` → store the
   pointer → `release`, and they are not atomic together. Two posters at different
   priorities get the same slot: the second `release` is refused, and one event is
   lost without a sound. Level 15's drain has two wakers (level 14 and the TX
   interrupt), so the rule would have needed a circle per poster.
2. **One `Kernel` for every level.** The kernel now holds a WAIT list per level, and
   each node knows its list (`kernel.attach<P>(node)`). The circle belonged to the
   old one-`Kernel`-per-level layout.

Its check on every pass of the loop cost about 3 cycles a step (`busy_cycles`
121,940 → 121,488 without it).

Also considered: a pending bit per wakeable node (`fetch_or`, then `exchange(0)` and
CLZ). It takes at most 32 nodes per word and runs them in bit order, not wake order.
It has the same `kernel_wake<P>(node)` signature, so it remains possible.

## What still holds

- **Ringing is safe from anywhere.** `ring_at<P>()` is one register write
  (`NVIC->STIR` or `SCB->ICSR`), so any ISR or level can make a level run. What no
  other context may do is change that level's WAIT list (rule 1).
- **`immed` on a node that waits** unlinks it and puts it first. A node has one
  `NEXTTIME`, so its old deadline is gone: the step must find out whether it woke
  for its timeout or for the event.
- **An event's lateness** isn't in `max_late_us`: `immed` sets `NEXTTIME` to the
  take's `now`, so `late` is 0. The time from the edge to the step needs a timestamp
  taken in the ISR.
- **The button's priority.** `BSP_BUTTON_USER_IT_PRIORITY` in
  `stm32g4xx_nucleo_conf.h` (applied by `BSP_PB_Init()`) defaults to 15, the same as
  PendSV, so the button couldn't preempt a step. Elevator-Primes moves it to 3 with
  `NVIC_SetPriority()` after `BSP_PB_Init()`, in a USER CODE block, so it survives
  regeneration. 3 is still free for the ISRs that will wake nodes: `level_config`'s
  `static_assert`s keep every kernel level at 4..15.
