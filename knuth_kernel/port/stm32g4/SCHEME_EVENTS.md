# Events: the way an interrupt reaches a node

[SCHEME.md](SCHEME.md) shows how time wakes a kernel level. This file is about the
other way in: an interrupt (or another level) posting an operation on a node: wake it,
hold it until a deadline, or cancel it.

**Status:** the wake stack (`kernel_wake<P>`, since 2026-11-30) became the operation
stack on 2026-12-09: the same stack, and every post now carries one of three
operations. Two users, both on level 15: the trace drain, woken by the elevator's
`trace()` on level 14 and, after a stall, by the TX-complete interrupt (priority 0);
and the TX timeout (since 2026-12-13), a hold posted once per burst of lines
([below](#the-second-user-the-tx-timeout)). Next: the button and the I2C DMA.

## The operation stack

The poster never touches level P's WAIT list (rule 1). It stores the operation in the
node, pushes the node on P's stack, and rings P if the operation needs it; P's handler
applies the operations to its list.

```
 poster (any priority)                         level P's handler: run_level<P>()
 ─────────────────────                         ─────────────────────────────────
 kernel_add_operation<P>(node, op)             has_operations<P>()? (one load)
   node.operation = op                           apply_operations<P>(now)  once, before the loop
   is_posted.exchange(true)? merged, skip push     posted_.exchange(nullptr)
   CAS push node on the list's posted_             each node: is_posted = false,
   ring_at<P>() if op needs it ── pends P ──▶      read its operation, apply it
                                               for (;;) step<P>(now) ...
                                               arm<P>(): parks an empty level's alarm,
                                                 rings again if a post came after the take
```

`kernel_wake<P>(node)` and `kernel.wake<P>(node)` are shorthands for a wake operation.

- **`Operation`** is one word: `Operation::wake()` and `Operation::cancel()` are two
  codes (`0xFFFFFFFF`, `0xFFFFFFFE`), and `Operation::hold(deadline)` is any other
  value, an absolute time (a deadline equal to a code moves 1 or 2 µs earlier). Only
  the named constructors build one, so a hold without a deadline can't be written.
  The codes sit at the top, not at 0, so a zero deadline stays a hold.
- **`WakeNode`** is a `WaitNode` with three atomics: `next_posted` (the stack's link),
  `is_posted` (on the stack, or taken and its operation not yet read) and `operation`
  (the last one posted). A plain `WaitNode` stays 24 bytes; a `WakeNode` is 36. Each
  `WaitList` adds one `std::atomic<WakeNode*> posted_`, the top of its stack.
- **What the level does with each:** a wake puts the node first in the list (`immed`),
  a hold sorts it in at its deadline (one already past is due at once), a cancel takes
  it out (`delete_node`; a node in no list stays as it is).
- **Any priority, no masking.** The push is a CAS (`ldrex`/`strex`): if anything
  preempts between the two, the exception clears the exclusive monitor, `strex` fails
  and the loop retries on the new top. The level takes the whole stack with one
  `exchange`, never one node at a time, so there is no ABA.
- **`is_posted` is the gate:** a node is on the stack at most once. A second post
  before the take only replaces the word (`add_operation` returns `false`): the last
  operation posted wins. The word is stored before the flag's exchange (`acq_rel`), so
  the level reads the word of every post that merged before it cleared the flag.
- **The level clears the flag, then reads the word.** A post between the two pushes the
  node again, so its operation may be applied twice: now and at the next take. Every
  operation is safe to repeat; a wake can run the node once more, so a woken step must
  handle a run with nothing to do. (The other order would lose a post: the word read,
  then a post merges, then the flag cleared.)
- **The ring follows the operation, not the push** (`kernel_add_operation<P>`):
  - a wake always rings;
  - a hold rings only when P's alarm won't run the level by its deadline
    (`alarm_by<P>`), so moving a timeout to a later deadline costs no run;
  - a cancel never rings: if the node's deadline comes first, the level applies the
    cancel before it steps.

  A merged post may replace one that didn't ring (a covered hold, a cancel), so a
  merged wake rings too. A ring while the level is pending costs nothing: the wakes
  with the trace stayed at 1,257 (before the TX timeout node).
- **The post comes before the ring,** with a compiler fence between them: a poster
  below P would otherwise let P run and find nothing.
- **Order:** the stack is newest first and each `immed` puts its node first, so woken
  nodes run in post order, ahead of the nodes already due (Knuth's IMMED).
- **Once per run:** the level takes the whole stack before its steps. A post during the
  steps waits for the next run:
  - a wake rang, so the level is already pending: the NVIC tail-chains into the run
    that applies it;
  - a hold the alarm covers, or a cancel, didn't ring: `arm()` catches it. It writes the
    compare first, then looks at the stack once more and rings, so a post after that
    look sees the new alarm (`alarm_by<P>`).

  Looking again after the steps (a `do … while` around them, tried with the TX timeout)
  saves the extra run only for those silent posts, and a wake costs one more run
  either way. Looking at every pass of the step loop cost 5 cycles a step for nothing.
- **An empty level parks its alarm** a whole wrap away (`now() - 1`, 71.6 minutes).
  Left alone, the last deadline in `CCRx` would still fire and run the level for
  nothing, once a timeout node holds deadlines on level 15 ([SCHEME.md](SCHEME.md#edge-cases)).
- **The cost of an empty check:** `ldr`, `cmp`, `bne` per run: +0.2 cycles a step
  (`busy_cycles` 121,599 → 121,733, Kernel-Elevator, 66 users, measured 2026-11-30).
- **Lock-free only:** `wait_list.hpp` `static_assert`s that the three atomics are
  lock-free (LDREX/STREX, Cortex-M3 and up).

## Based on Linux's llist

The stack follows the pattern of Linux's lock-less list,
[`include/linux/llist.h`](https://github.com/torvalds/linux/blob/master/include/linux/llist.h),
as `irq_work` ([`kernel/irq_work.c`](https://github.com/torvalds/linux/blob/master/kernel/irq_work.c))
uses it: many producers at any priority, one consumer that takes the whole list at once.

| Linux | Here |
|---|---|
| `llist_add()`: a `try_cmpxchg` loop pushes on the head | `add_operation`: the CAS loop on `posted_` |
| `llist_del_all()`: `xchg(&head->first, NULL)` takes the whole list | `apply_operations`: `posted_.exchange(nullptr)` |
| no ABA for `llist_del_all`: the consumer never takes one node at a time | the same |
| `irq_work_claim()`: `atomic_fetch_or` sets `IRQ_WORK_PENDING`; already set, the work is queued, and the claim merges | `is_posted.exchange(true)`; already set, the post merges |
| `irq_work_single()`: clears `PENDING`, then `smp_mb()`, then calls the function | clears `is_posted`, then reads the operation and applies it |
| `irq_work_raise()` only when `llist_add()` found the list empty | rings by the operation (below) |
| a fixed function per `irq_work` | an operation word per node, the last post wins |

**Where it differs:** Linux raises its interrupt only when the list goes from empty to
not empty, since every queued work needs the run. Here a hold that the alarm already
covers doesn't ring and a cancel never does, so "the list was empty" can't decide: the
first post that needs a run may find the list already full of posts that didn't ring.

## Rules for a node that gets posts

1. Attach it to its level (`kernel.attach<P>(node)`) and post to it only on that level;
   debug builds assert it.
2. A wake is a doorbell, not a message: N wakes give at most N runs (on the board, 392
   `trace()` calls gave 336 drain runs). The data waits in the poster's own queue, so
   the woken step handles everything pending, not one item.
3. A cancel is a request, not a guarantee: one posted while the level runs can lose to
   a step already due in that run (like Linux's `del_timer` against `del_timer_sync`).
   The step checks its own state.
4. The level's own `kernel.cancel(node)` doesn't cancel a pending post: a node still on
   the stack goes back into the list at the next take. Post `Operation::cancel()`
   instead: the last post wins.
5. It outlives every post: in practice a static.

## The first user: the trace drain

```
level 14   trace(): a record into trace_circle, then kernel_wake<15>(drain_node)
level 15   the drain: while a record waits: UART_TX_Begin, format_trace, UART_TX_Commit
prio 0     TxCplt / OnError free a line → UART_TX_OnLineDone(): wakes the drain if it stalled
```

When every TX buffer is busy the drain stops. It sets `drain_stalled` *before* trying
`UART_TX_Begin` once more, so a completion between the failed try and the flag is not
lost; the TX interrupt then wakes it with `drain_stalled.exchange(false)`.

**Measured** 2026-11-30 (Kernel-Elevator, TRACE on, 66 users): the output is byte-identical (392
lines, 24,711 B), also with a 1-line TX circle (56 stalls, each woken by the TX
interrupt). The wake costs level 14 about 70 cycles per `trace()` (`busy_cycles`
268.6k → 296.2k against the drain in `main`), and the CPU wakes stay at 1,257: level 15
tail-chains after level 14.

## The second user: the TX timeout

A line whose DMA never completes would keep its TX buffer for ever, and the trace would
stop. `tx_node` ([uart_tx.cpp](../../../pi_mcu_protocol/uart_tx.cpp)), a `WakeNode` on
`UART_TX_LEVEL` (15), aborts it. Its deadline is lazy, the way Linux's netdev TX
watchdog uses `trans_start`: every line's start moves it, and the node posts a hold
only once per burst.

```
prio 0 / level 15   UartTx::start(), each line: tx_node.watch(now)
                      started_ = now                       (moves the deadline)
                      watching_ was false? → kernel_add_operation<15>(tx_node,
                                                Operation::hold(now + 20 ms))
level 15            the node's step, at started_ + 20 ms, masked (PRIMASK):
                      a line still out and its deadline passed? → abort it, free its
                        buffer, start the next line, count it (UART_TX_Timeouts())
                      a line still out? → kernel.hold_until(tx_node, deadline())
                      idle?             → stop(): watching_ = false, no hold
```

- **No cancel, and nothing posted per line.** The TX-complete interrupt doesn't touch
  the node: the node's run finds the TX idle and stops. One hold per burst, one store
  (`started_`) per line.
- **The step re-holds itself on its own level**, with `kernel.hold_until`, not a post
  (rule 1 lets it).
- **Masked, because the interrupt also starts lines:** the check, the abort, `start()`
  and the re-hold or `stop()` are one unit for `TxCplt`. HAL's `TxCplt` can't run inside
  HAL's abort, and no line can start between "idle" and `stop()` (it would see
  `watching_` still set and post nothing).
- **20 ms** against a 300-byte line's 3.3 ms at 921,600 baud: a 6× margin.

### Measured 2026-12-13

Kernel-Elevator, TRACE on, 66 users; the serial output byte-identical in every run:

| | before | with `tx_node` |
|---|---:|---:|
| CPU wakes | 1,257 | **1,476** |
| level 15 runs (`wakes`) / steps | — / 336 | 819 / 600 |
| level 15 lateness, max | 1 µs | 8 µs |
| awake (of 10.36 s) | 7,623 µs | 8,654 µs |
| TX timeouts | — | 0 |

- **+219 CPU wakes:** one per burst, the deadline run that finds the TX idle and
  stops, with the CPU asleep.
- **Level 15's 819 runs:** 600 with a step (336 drains, 264 timeout steps: one stop per
  burst, the rest re-holds while a burst lasts) and 219 without one: 218 runs that only
  take a burst's hold (the drain posts it, the hold rings because the alarm is parked,
  and the run tail-chains after the drain's), plus `kernel_port_start()`'s kick.
- **8 µs:** the first timed node on level 15. A deadline that comes during a drain step
  waits for the rest of it (the longest is about 30 µs): a step runs to completion on
  its level. 8 µs late on 20 ms doesn't matter.
- **With `LPUART1_IRQn` left disabled:** all 392 lines time out, the output is still
  identical, 1,226 wakes.
- **Trace off:** the same stats bit for bit, so an idle node costs nothing; +808 bytes
  of code.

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
121,940 → 121,488 without it; Kernel-Elevator, measured 2026-11-26).

Also considered: a pending bit per wakeable node (`fetch_or`, then `exchange(0)` and
CLZ). It takes at most 32 nodes per word and runs them in bit order, not wake order.
It has the same `kernel_wake<P>(node)` signature, so it remains possible for wakes; a
hold or a cancel would still need the operation word.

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
  PendSV, so the button couldn't preempt a step. Kernel-Elevator moves it to 3 with
  `NVIC_SetPriority()` after `BSP_PB_Init()`, in a USER CODE block, so it survives
  regeneration. 3 is still free for the ISRs that will wake nodes: `level_config`'s
  `static_assert`s keep every kernel level at 4..15.
