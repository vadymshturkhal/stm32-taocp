# Knuth kernel

[![Knuth kernel](https://github.com/vadymshturkhal/stm32-taocp/actions/workflows/knuth-kernel.yml/badge.svg)](https://github.com/vadymshturkhal/stm32-taocp/actions/workflows/knuth-kernel.yml)

A small run-to-completion event kernel for the STM32 Nucleo-G431RB, built from
the WAIT list of Knuth's elevator simulation (TAOCP Vol. 1, §2.2.5). In the
simulation the WAIT list runs simulated time; here it runs real time.

**Status:** the WAIT list (`wait_list.hpp`), the `Kernel` class (`kernel.hpp`)
and the storage pool are done and tested on the PC. On the STM32G431 the kernel
runs at **two NVIC priority levels**, one `Kernel` with a WAIT list for each: level 14 in
CORDIC's spare vector runs the elevator, level 15 in **PendSV** is for background
work. TIM2's two **compare channels** wake them at each deadline
([`port/stm32g4`](port/stm32g4)). The elevator runs in real time, every step a few
microseconds after its deadline at most
([elevator/cpp_embedded_kernel/board](../elevator/cpp_embedded_kernel/board)): the
alarm path takes the level as a template argument, so two levels are as fast as one,
and the hot path runs from CCM SRAM (below). The numbers, now and after each change:
[RESULTS.md](RESULTS.md).
Interrupts and other levels post to nodes (wake, hold until a deadline, cancel) from
any priority; the users so far are the trace drain and the UART's TX timeout on level 15.
Next: a second program beside it, Knuth's primes on an OLED, with the I2C DMA and the
button as events (see [Roadmap](#roadmap)).

## The idea

A **program** is one or more nodes. Each node knows **when** it runs
(`NEXTTIME`) and **what** it runs (`NEXTINST`, one step of the program). The
kernel keeps all nodes in one list sorted by time and runs the first one when
its time comes. A step does a little work, then schedules the program's next
step and returns, the same way the elevator's steps E1–E9 and the users' steps
U1–U6 do.

| Knuth's elevator (§2.2.5) | This kernel                    | FreeRTOS, for comparison           |
|---------------------------|--------------------------------|------------------------------------|
| node                      | `WaitNode`                     | task control block (`TCB_t`)       |
| `NEXTINST`                | the program's next step        | the saved program counter          |
| `NEXTTIME` + WAIT list    | `WaitList`, sorted by time     | the delayed list                   |
| `HOLD`, `HOLDC`           | `hold`, `holdc`                | `vTaskDelay`                       |
| `IMMED`                   | `immed`: run as soon as possible | make ready                       |
| `DELETEW`                 | `delete_node`: cancel          | —                                  |
| `CYCLE`                   | one step: run the first due node | the scheduler                    |

Unlike FreeRTOS, a step is never interrupted by another step (no preemption),
so every program shares one stack and no step needs a lock against another.

### Rules for programs

1. **Steps are short.** A long step delays every other program. Example: the
   elevator's `E4` (let people out, in) handles **one** user per step: it
   starts that user's node (`immed`), holds itself for 25 units and returns.
   A loop over every user on the floor in one step would also work, but it
   would block the main loop. See the
   [C++ elevator](../elevator/cpp_embedded_kernel).
2. **No waiting inside a step** (no busy loops, no `HAL_Delay`). To wait, hold
   the next step and return.
3. **State lives in the node or the program object,** never in local
   variables: they are gone when the step returns.
4. **A program changes only its own nodes,** or another program's nodes through
   that program's functions.

## WaitList (`wait_list.hpp`)

```cpp
class WaitNode {
public:
    using NextInst = void (*)(WaitNode& node, std::uint32_t now) noexcept;
    constexpr WaitNode(NextInst next_inst, std::uint32_t delay) noexcept;
    void run(std::uint32_t now) noexcept;          // NEXTINST(*this, now)
    NextInst get_next_inst() const noexcept;       // the step it runs next
    void set_next_inst(NextInst next) noexcept;    // change it, without scheduling
    bool is_held() const noexcept;                 // is it in the list?
};

class WaitList {
public:
    static constexpr bool is_less(std::uint32_t a, std::uint32_t b) noexcept;   // a before b, wrap-safe

    void hold(WaitNode& node, std::uint32_t now, std::uint32_t delay) noexcept; // run delay from now
    void hold(WaitNode& node, std::uint32_t now) noexcept;                      // ... with the node's DELAY
    void holdc(WaitNode& node, std::uint32_t now, std::uint32_t delay, NextInst next) noexcept; // + next step
    void holdc(WaitNode& node, std::uint32_t now, NextInst next) noexcept;
    void immed(WaitNode& node, std::uint32_t now) noexcept;                     // first in the list
    void delete_node(WaitNode& node) noexcept;                                  // cancel

    bool is_node_ready(std::uint32_t now) const noexcept;  // the first node is due
    WaitNode* delete_first() noexcept;                     // take it out (nullptr if empty)
    std::optional<std::uint32_t> get_next_time() const noexcept;  // the first node's time, if any
    bool is_empty() const noexcept;
};
```

How it works:

- **A circular doubly linked list with a head node**, as in §2.2.5. An empty
  list is `head.right == &head`; a node that is not in the list points to
  itself, so `delete_node` on it changes nothing.
- **`sortin` walks from the end**, because a new deadline is usually the latest.
  Nodes with the same time keep the order they were held in.
- **`hold` on a node that is already in the list moves it** (a restart), so a
  timeout can be pushed back by every new event.
- **`delete_first` takes the node out before it runs**, so a step may hold its
  own node again (a periodic program) or cancel other nodes.
- **Cancel is safe in every state a program can reach:** on a node that was never
  held, was cancelled already, or is running now (out of the list) it changes
  nothing. A node that is **free on a pool's AVAIL** is different: unlinking it
  would write into the next free node and cut AVAIL, so the pool later hands out
  one node again and again. The list recognises that state (`right` points to
  itself but `left` does not) and refuses `cancel`, `hold`, `holdc` and `immed`
  on it: an `assert` in debug builds, no change at all with `NDEBUG`. A refusal
  is **counted**, so it does not go unseen: a refused `hold` means a node that
  never runs. `Kernel::refused()` adds the list's refusals and due nodes whose
  step was cleared while they waited (skipped); `StoragePool::refused()` counts
  refused pushes. Both are 0 in a correct program: the elevator's PC run fails
  if they are not, and the board shows them in `elevator_finish()`.
- **Times are compared wrap-safe:** `static_cast<std::int32_t>(a - b) < 0`. The
  kernel counts in **ticks** and does not care how long a tick is: the port
  decides. The 32-bit tick counter wraps round every 2^32 ticks, and every
  delay (from now to any waiting deadline) must stay **below 2^31 ticks**, or the
  compare takes the deadline for the past and runs the node at once. On the
  [STM32G4 port](port/stm32g4) a tick is **1 µs** (TIM2): the clock wraps every
  **71.6 minutes**, so **no delay may exceed about 35.8 minutes**. (With a 1 ms
  tick, such as `HAL_GetTick()`, the limits would be 49.7 days and 24.8 days.)
  A longer wait needs a program that re-holds itself in shorter hops. The
  elevator multiplies its delays by `TICKS_PER_TIME_UNIT` (1000), so its Knuth
  units must stay below 2^31 / 1000 ≈ 2.1 million: far above anything it holds.
- **A node's next step is data.** `get_next_inst()` reads it and `set_next_inst()`
  changes it, even while the node waits: it then runs the new step at the old
  time. Knuth's `DECISION` relies on this ("is the elevator dormant at E1?").
  An `asyncio` task can't do it: where a coroutine resumes is hidden in its
  frame, so it can only be cancelled and started again. The
  [async elevator](../elevator/python_async/elevator.py) has to keep a
  separate `nextinst` next to each task for exactly this reason.
- **No heap.** Nodes belong to their programs; the list only links them.
  Nodes cannot be copied or moved, because their neighbours point to them.

### Knuth's estimate, measured

Knuth expects about 10 nodes in the WAIT list at a time, and names SORTIN as
the main cost (§2.2.5). With `KNUTH_KERNEL_STATS` defined (a compiler flag for
the whole program: it adds counters to `WaitList`, read with
`kernel.list_stats()`), the list counts its length at each insertion and how
many nodes each sortin passes on its way from the tail. The elevator, 66 users
(the same run on the PC and the board: checksum 2487227626):

| | Max | Average |
|---|---|---|
| Nodes waiting when one is sorted in (568 sortins) | 7 | 3.10 |
| Nodes one sortin passes | 6 | 1.94 |

500 users give the same: 7 / 3.12 and 6 / 1.95. The list stays short, so a
sorted linked list is the right structure (a heap or a timer wheel pays off
only with hundreds of entries), and searching from the tail, as Knuth does,
passes about 2 nodes per insertion. Without the flag the counters compile away
(`if constexpr`) and the list is exactly as fast as before.

### A program's own data in its nodes

A program derives its node type from `WaitNode` and adds its own fields, the way
Knuth's user nodes carry `IN`, `OUT` and `GIVEUPTIME`. One step function can then
serve many nodes, each with its own data:

```cpp
struct UserNode : WaitNode {
    using WaitNode::WaitNode;                     // WaitNode's constructors
    std::uint32_t IN = 0, OUT = 0, GIVEUPTIME = 0;
};

void U2(WaitNode& n, std::uint32_t now) noexcept {
    auto& user = static_cast<UserNode&>(n);       // the step knows its node type
    // ... user.IN, user.OUT ...
}
```

There is no `virtual` anywhere: a `UserNode` is a `WaitNode` followed by its
fields, with no vtable.

## Kernel (`kernel.hpp`)

Programs use the kernel, not the list. The kernel holds a WAIT list per level
(the levels are NVIC priorities on the board: 14 and 15), and each node knows its
list:

```cpp
class Kernel {
public:
    template <std::uint32_t P> void attach(WaitNode& node) noexcept;   // the node goes on level P

    // these go to the node's own list (node.list_): one load, no lookup
    void start(WaitNode& node, std::uint32_t now) noexcept;      // run as soon as possible (immed)
    void hold(WaitNode& node, std::uint32_t now) noexcept;       // run after the node's DELAY
    void hold(WaitNode& node, std::uint32_t now, std::uint32_t delay) noexcept;
    void hold_until(WaitNode& node, std::uint32_t deadline) noexcept;   // an absolute time; one already past is due at once
    void holdc(WaitNode& node, std::uint32_t now, std::uint32_t delay, WaitNode::NextInst next) noexcept;
    void cancel(WaitNode& node) noexcept;

    // from any priority, on a WakeNode: wake, hold until a deadline or cancel, applied by level P
    template <std::uint32_t P> bool add_operation(WakeNode& node, Operation op) noexcept;
    template <std::uint32_t P> bool wake(WakeNode& node) noexcept;   // add_operation<P>(node, Operation::wake())

    // these have no node, so the level is a template parameter: a fixed offset, no lookup
    template <std::uint32_t P> bool step(std::uint32_t now) noexcept;              // run at most one due node
    template <std::uint32_t P> std::optional<std::uint32_t> get_next_time() const noexcept;  // the first node's time, if any
    template <std::uint32_t P> std::uint32_t refused() const noexcept;             // level P's refused operations
};
```

A level that isn't one of the kernel's (`step<3>`) is a compile error. A node used
before `attach` fails an assert in debug builds.

`step<P>` is one step of Knuth's `CYCLE` on level P: if the first node is due, take
it out of the list and run it. The main loop calls it again and again:

```cpp
k.attach<14>(blinker);
k.start(blinker, now());
while (true) k.step<14>(now());
```

`step` runs one node per call, so the main loop gets a turn between steps. With
`get_next_time<P>()` the same kernel can also run event-driven, jumping from deadline
to deadline like the simulation does; the tests check that both give the same
run. On the MCU, `get_next_time<P>()` tells level P's next alarm.

## The elevator as a reference program

Knuth wrote the elevator simulation to show how the WAIT list is used, and this
kernel is that WAIT list, so the [C++ elevator](../elevator/cpp_embedded_kernel)
is its natural example: almost every feature has a step that uses it.

| Kernel feature                          | Where the elevator uses it                          |
|-----------------------------------------|-----------------------------------------------------|
| `hold`                                  | `E3` schedules E9 (after 300) and E5 (after 76)     |
| `hold` on a waiting node = restart      | `E3` re-holds `ELEV3` (Knuth's `DELETEW` + `HOLD`)  |
| `holdc` (a new next step)               | `E2A`, `E4A`, `E5A`; `E5` → `E6`                    |
| `start` / `immed` (a message to another program) | `E4` starts a user's U5 or U6              |
| `cancel`                                | `E4` cancels a user's U4 (giving up)                |
| `get_next_inst()` as a state check      | `DECISION`: "is the elevator dormant at E1?"        |
| `set_next_inst()` without scheduling    | `E1A`                                               |
| short steps                             | `E4`: one user per step                             |
| one step function for many nodes        | U1–U6 run every user's node                         |
| a program's own data in its nodes       | `IN`, `OUT`, `GIVEUPTIME` in `ElevatorNode`         |

The tests show that the kernel works; the elevator shows how to use it.

## StoragePool (`storage_pool.hpp`)

Nodes created at run time (the elevator's users) come from a pool, Knuth's
AVAIL list (TAOCP §2.2.3), ported from the C
[storage pool](../storage_pool), typed, for node types derived from `WaitNode`.

```cpp
template <std::derived_from<WaitNode> T>
class StoragePool {
public:
    explicit StoragePool(std::size_t count) noexcept;       // malloc once, construct every T, link all into AVAIL
    [[nodiscard]] bool valid() const noexcept;               // false: count 0 / too big, or malloc failed
    [[nodiscard]] T* pop() noexcept;                         // a free node; nullptr = overflow
    void push(T& node) noexcept;                             // give it back (LIFO)
    [[nodiscard]] bool owns(const T& node) const noexcept;  // is it one of this pool's nodes?
    [[nodiscard]] bool is_free(const T& node) const noexcept; // is it on AVAIL?
};
```

- **One `malloc`, at startup, never given back while the program runs** (the
  destructor frees it, which matters only for the tests on the PC). There are
  no exceptions, so a failure shows as `valid() == false`: check it at startup.
  On the MCU the heap in the linker script (`_Min_Heap_Size`) must hold
  `count * sizeof(T)`; a pool inside a static object is built before `main`.
- **Every node is constructed once, in the constructor.** After that `pop` and `push`
  only relink: no constructor runs at run time. So a popped node keeps the
  fields of its previous user, and **the caller sets every per-user field**
  (the elevator does it in one place, `add_user`).
- **The AVAIL link is `WaitNode::left`**, Knuth's LINK field. A free node's
  `right` still points to itself, so `is_held()` is false; `pop` points `left`
  back to the node itself, so `cancel` on a popped node changes nothing. The
  pool is a `friend` of `WaitNode` for this.
- **Typed, unlike C:** no node size to pass (it is `sizeof(T)`), no casts at the
  call sites; `std::derived_from<WaitNode>` rejects other types at compile time.
- **`push` checks** (with `assert`) that the node comes from this pool, is in no
  list, and **is not free already**: a node given back while a list still points
  to it is the classic pool bug, and so is giving it back twice (pushing the
  AVAIL head again would link it to itself, and every later `pop` would return
  the same object). The two states differ in `left`: a node in use and in no list
  points to itself both ways, a free one points to the next free node. Release
  builds refuse such a push instead of corrupting AVAIL.
- **Each program owns its pool** (rule 4): the users own a
  `StoragePool<ElevatorNode>`; the kernel provides the class, not the memory.
- **Overflow is a clean `nullptr`.** A program can wait for a free node instead
  of losing work: the elevator's U1 parks when the pool is empty, and the user
  who leaves wakes it (like the elevator parked at E1).

## CircleOfBuffers (`circle_of_buffers.hpp`)

Knuth's circle of buffers (TAOCP §1.4.4), between a program and a device that
work at different speeds. The buffers stay in place, and only their ownership
moves around the circle:

```
green (free) -> yellow (being filled) -> red (filled, then in the device) -> green
```

```cpp
template <typename T, std::size_t N>
class CircleOfBuffers {
public:
    // The producer
    T* assign() noexcept;                    // A: the yellow buffer, or nullptr if all are red
    void release() noexcept;                 // R: it is filled: red

    // The consumer (the device)
    T* start_operation() noexcept;           // B: the oldest red buffer, or nullptr: none, or the device is busy
    void cancel_operation() noexcept;        // the device refused it: it stays the oldest
    void operation_is_completed() noexcept;  // done: green

    std::size_t red_buffers_quantity() noexcept;
};
```

A buffer is filled and read **in place**: `T` is a whole line or a record, and it
never wraps, so one line is one DMA transfer.

```cpp
if (TxLine* b = tx.assign()) {               // producer: main
    b->len = format(*b);
    tx.release();
    if (TxLine* next = tx.start_operation()) // start the device if it is idle
        start_dma(*next);
}
// the transfer-complete interrupt: tx.operation_is_completed(), then start the next one
```

- **One producer, one consumer.** `NEXTG` and `NEXTR` are plain: each side
  writes only its own. `n`, the red buffers, is the one variable both change, so
  it is an atomic read-modify-write; the producer's `release` orders the buffer's
  contents before `n`. Each side must stay on one priority level:
  see [Across priority levels](#across-priority-levels).
- **The circle knows the device.** `n` also counts the buffer being sent, so
  `start_operation()` alone would give the same buffer twice. `DEVICE_BUFFER`
  remembers it, and a second start gets `nullptr`. On the MCU the consumer runs
  in two places, `main` and the transfer-complete interrupt, without a lock: while
  no buffer is in the device no interrupt can come, and while one is, `main`
  gets `nullptr`. `operation_is_completed()` clears `DEVICE_BUFFER` last.
- **Nothing waits.** Knuth's "stall until n < N" becomes `nullptr`: the caller
  decides to retry, count a loss, or stop. A device that refuses a buffer
  calls for `cancel_operation()`, or nothing would ever complete it.
- **Small changes from the book:** A3 (advance `NEXTG`) moved into `release()`,
  so `assign()` keeps giving the same yellow buffer until then. Any `N` works:
  `n` tells full from empty, so no power of 2 and no wasted buffer.

On the board it carries the UART's DMA transmit
(`CircleOfBuffers<TxLine, 3>`) and the elevator's trace
(`CircleOfBuffers<TraceRecord, 16>`): a step writes a record, and the drain on
level 15 formats it straight into a TX buffer, where level 14 can preempt it. A line
whose DMA never completes is aborted after 20 ms by the TX timeout, a node on level 15
([SCHEME_EVENTS.md](port/stm32g4/SCHEME_EVENTS.md#the-second-user-the-tx-timeout)).
Measured when the circle came (October 2026, one kernel level, 4 users at 921 600
baud): max lateness 6 µs, against 604 µs with `printf` inside the steps and 4 µs with
no trace, and the trace matches the PC's byte for byte.

### Across priority levels

A level here is a preemption priority. Code on one level never preempts itself, and two
interrupts at the same priority never preempt each other, so they count as one level.

**The rule: all producers on one level, all consumers on one level.** The two sides may
be on different levels; `n`'s atomics are there for that (the trace: steps on level 14,
the drain on level 15). Each side's own state is plain: `yellow_` and `NEXTG` for the
producer, `NEXTR` for the consumer, and `start_operation()` loads `DEVICE_BUFFER` and then
stores it, in two steps.

**What breaks it**, silently, with nothing counted:
- **A second producer level.** Level 14 preempts level 15 between `assign()` and
  `release()`. Its `assign()` returns the same yellow buffer, and both write into it.
- **A second consumer level** that can preempt `start_operation()` between its load and
  its store. Both callers get the same buffer.

**Three safe ways to use one side from more than one level:**
1. **The buffer in the device decides.** A context may call `start_operation()` only
   where no other caller can run until it returns, and only the context that got the
   buffer calls `operation_is_completed()`. Something outside the circle must guarantee
   this, and the argument belongs next to the code. The UART TX's consumer runs in three
   places: Commit's level, the TX interrupt and the timeout. The hardware gives the
   guarantee: the interrupt comes only while a buffer is in the device, and meanwhile the
   other callers get `nullptr` (`UartTx::start` in
   [`uart_tx.cpp`](../pi_mcu_protocol/uart_tx.cpp)).
2. **Masking.** The caller masks the other levels (PRIMASK, or BASEPRI up to the highest
   of them) around its calls, as the TX timeout does around its abort. Only for short
   sections: never around a buffer being filled in place, since that would stop the
   kernel levels for as long as the filling takes.
3. **Posting.** Other levels never touch the circle. They post a request to a node of the
   owner's level, as `Kernel::add_operation` does, and the owner makes the calls. Each
   poster needs a buffer of its own until the owner copies it, the copy costs once, and
   the posted stack is LIFO, so the owner reverses it. Planned for the TX, not written yet.

The UART RX ([`uart_rx.cpp`](../pi_mcu_protocol/uart_rx.cpp)) keeps to the plain rule.
Its producer is the RX interrupt. Its `on_error` can also run in the TX DMA interrupt,
which has the same priority, so both count as one level. Its consumer is one reader on
one level. Nothing outside it orders two readers the way the TX's device does, so a
second reader level would need masking or posting. Every caller of the UART's two
circles, by level:
[who calls RX and TX](../pi_mcu_protocol/README.md#the-uart-on-the-board-who-calls-rx-and-tx).

## On the board: two kernel levels

The STM32G4 port ([`port/stm32g4`](port/stm32g4), [SCHEME.md](port/stm32g4/SCHEME.md))
runs the kernel at two NVIC priority levels, one `Kernel` with a WAIT list for each:
the elevator on level 14 (CORDIC's spare vector), level 15 in PendSV. The hot paths
(the alarm interrupt, the drain loop, `arm`) are templates on the level's
priority, so each level's row of `level_config` folds into constants, and two levels
are as fast as one. The numbers, now and after each change: [RESULTS.md](RESULTS.md).

- **The price of the templates:** each level has its own copy of the drain loop,
  inlined into its handler: a few hundred bytes of flash
  ([SCHEME.md](port/stm32g4/SCHEME.md)).
- **The stack is unchanged** by the second level (stage 2, November 2026): 392 of 896
  bytes in the static estimate.
- **The hot path in CCM SRAM** (December 2026; `KERNEL_HOT`,
  [kernel_hot.hpp](port/stm32g4/kernel_hot.hpp)): the three handlers and the
  elevator's steps run from the 10 KB CCM SRAM at `0x10000000`, on the core's I-bus,
  with no flash wait states and no dependence on where the code lands in flash:
  about a third fewer cycles per step, half with the trace on
  ([RESULTS.md](RESULTS.md#history)).
  The trace's record path is one ordinary function, `trace_record`, marked
  `KERNEL_HOT`; the `trace` template only packs the numbers and is always inlined,
  because GCC can't place a function template by section (with LTO the section
  attribute is dropped, without it it's an error). While two copies of the
  template still ran from flash, the trace-on steps took 454 cycles: about 240 cycles
  more per `trace()` call. It takes 6.7 KB of the CCM (7.4 KB with the trace); the
  linker script loads it from flash and `main()` copies it first. Stats
  builds (`KNUTH_KERNEL_STATS`) stay in flash: they count, and the counts don't
  depend on where the code runs.

## Language and tools

The same as [pi_mcu_protocol](../pi_mcu_protocol): C++23 with `g++-14` on the PC; the
board builds compile it as C++20 (`arm-none-eabi-g++` 14.3.1 in CubeIDE, GCC 10 or newer
for the [bare build](../firmware/kernel_elevator)). Code that runs on the MCU uses the heap
only once, at startup (the `StoragePool` constructor), no exceptions, no RTTI, and every
function is `noexcept`.

## Files

| File                     | What it is                                         |
|--------------------------|----------------------------------------------------|
| `wait_list.hpp`          | `WaitNode` and `WaitList`; `WakeNode` and `Operation` (wake, hold, cancel), posted from any priority on the level's lock-free operation stack (Linux's llist pattern: [SCHEME_EVENTS.md](port/stm32g4/SCHEME_EVENTS.md)) |
| `kernel.hpp`             | `Kernel`: a WAIT list per level, the API for programs (`attach<P>`, `hold`, ...), `add_operation<P>` / `wake<P>` and the level's `apply_operations<P>`, and `step<P>(now)` |
| `storage_pool.hpp`       | `StoragePool<T>`: nodes created at run time        |
| `circle_of_buffers.hpp`  | `CircleOfBuffers<T, N>`: Knuth's circle of buffers between a program and a device |
| `port/stm32g4/kernel_levels.hpp` | `kernel_priorities`, the levels' NVIC priorities {14, 15}: the one place they are written. `kernel.hpp` takes them from here when it is on the include path (the board builds), else the same two values (the PC builds); `level_config` refers to them |
| `port/stm32g4/kernel_port_priorities.hpp` | the kernel levels: `level_config` (priority, IRQ and TIM2 channel per level, checked by `static_assert`), `kernel` (the one `Kernel`), `levels` (`KernelStats` and config per level), `level_14` (the elevator, CORDIC's vector) and `level_15` (PendSV), `ring(level)` and the compile-time `level_at<P>()`, `ring_at<P>()`, `alarm_by<P>()`, `kernel_add_operation<P>()` (post, then ring if the operation needs it) and `kernel_wake<P>()` |
| `port/stm32g4/kernel_port.{hpp,cpp}` | the STM32G4 port, CMSIS only: TIM2 as the 1 µs clock (`now()`), `run_level<P>()` (run every due node of level `P`, its `KernelStats`), `arm<P>()` (the level's TIM2 compare at its next deadline, with the race re-check): templates on the level's priority, so the table folds into constants, `CORDIC_IRQHandler` and `PendSV_Handler` (levels 14 and 15), `TIM2_IRQHandler` (rings the level whose compare matched), `kernel_port_start()` (`main`'s kick), `kernel_port_sleep()` (the masked `__WFI` run from SRAM, returns the µs slept: with `DBG_SLEEP` set the G431 can skip the first instruction fetched from flash after the wake, ES0431 §2.2.7). With the HAL (`USE_HAL_DRIVER`) also `HAL_Tick_From_TIM2()`: `HAL_GetTick` from TIM2, SysTick off |
| `tests/test_wait_list.cpp` | the tests of the WAIT list                       |
| `tests/test_kernel.cpp`  | the tests of the kernel, with small programs       |
| `tests/test_storage_pool.cpp` | the tests of the storage pool                 |
| `tests/test_circle_of_buffers.cpp` | the tests of the circle of buffers, with two and three threads |
| `tests/test_wait_list_stats.cpp` | the tests of the optional list counters (`KNUTH_KERNEL_STATS`) |

## Running the tests

```
cd tests
g++-14 -std=c++23 -I.. -O2 -Wall -Wextra -Wshadow -Wconversion -Wsign-conversion test_wait_list.cpp -o test_wait_list && ./test_wait_list; echo $?
g++-14 -std=c++23 -I.. -O2 -Wall -Wextra -Wshadow -Wconversion -Wsign-conversion test_kernel.cpp -o test_kernel && ./test_kernel; echo $?
g++-14 -std=c++23 -I.. -O2 -Wall -Wextra -Wshadow -Wconversion -Wsign-conversion test_storage_pool.cpp -o test_storage_pool && ./test_storage_pool; echo $?
g++-14 -std=c++23 -I.. -O2 -Wall -Wextra -Wshadow -Wconversion -Wsign-conversion test_wait_list_stats.cpp -o test_wait_list_stats && ./test_wait_list_stats; echo $?
g++-14 -std=c++23 -I.. -O2 -Wall -Wextra -Wshadow -Wconversion -Wsign-conversion -pthread test_circle_of_buffers.cpp -o test_circle_of_buffers && ./test_circle_of_buffers; echo $?
```

Each one exits with 0 when every test passes. CI runs it on every push that changes
this folder, also with `NDEBUG` (the board's build, where misuse is refused
instead of asserted) and under AddressSanitizer and UndefinedBehaviorSanitizer;
`test_circle_of_buffers` also under ThreadSanitizer.

| Test                 | What it checks                                                        |
|----------------------|-----------------------------------------------------------------------|
| `test_wait_list.cpp` | at compile time: `holdc` with a literal `0` or `nullptr` as the step does not compile (it would hold a node with no step); order by time, FIFO for equal times, due exactly on time and once, cancel (twice), re-hold = restart, the node's own `DELAY`, `holdc` replacing the step, `get_next_inst` / `set_next_inst` (also on a waiting node), the node's and the list's `get_next_time`, `is_held`, `immed` ahead of overdue nodes, one node per step, one step function for many nodes with their own data, a periodic node, a step that cancels another, a step that cancels its own running node (no change), the 32-bit clock wrap; 100 000 random operations across the wrap compared with a 64-bit model |
| `test_kernel.cpp`    | at compile time: `Kernel::holdc` with a literal `0` or `nullptr` as the step does not compile; a new kernel; `start` runs at once; `step` runs one due node and says so; `get_next_time`; `cancel`; programs: a blinker, a periodic counter, two programs side by side, a message (one program starts another, ahead of overdue nodes), a supervisor that stops a program; across the clock wrap; "jump to `get_next_time`" (event-driven, like `CYCLE`) gives the same run as "every millisecond" (like SysTick); posted operations: wakes merge until the level takes them, run in wake order ahead of a node already due, a wake from the woken step runs it once more in the next run, a wake moves a held node to now, `cancel` doesn't cancel a pending wake, a step on level 14 wakes a node on 15; a posted hold is sorted in at the take, a posted cancel takes a held node out, the last operation before the take wins, a re-posted hold moves the node, a hold already past is due at once; a deadline equal to an `Operation` code stays a hold; `hold_until` across the wrap; threads wake while the level takes (every node runs, nothing is left on the stack), and post holds and cancels (each node ends as its last post) |
| `test_wait_list_stats.cpp` | with `KNUTH_KERNEL_STATS`: the length after holds, `immed`, a re-hold (unchanged), delete, delete twice, `delete_first` to empty; `sortins` counts `hold` and `holdc`, not `immed`; the walk from the tail (0 for the latest time, all nodes for the earliest, equal times after the ones already there); the sums and maxima against hand-computed values |
| `test_storage_pool.cpp` | a count of 0 or a size that overflows gives a pool that is not `valid()`; exactly `count` nodes, then `nullptr`; the nodes are one block, distinct, aligned, not overlapping; `owns`; LIFO reuse; a free node is not held, and `cancel` on a popped node changes nothing; every node constructed once by the constructor and destroyed once with the pool; a reused node keeps its previous user's fields; a popped node held and run by a `WaitList`, pushed back and reused; 100 000 random pops and pushes compared with a model; `is_free` for a popped, a held and a pushed node; pushing a free node again (the AVAIL head or one below it), a held node, or another pool's node aborts (child processes, asserts on); the valid paths (held, cancelled twice, pushed, popped; a running step giving its own node back, like U6); `cancel`, `hold`, `holdc`, `immed` and `Kernel::cancel` on a free node abort with the asserts on, and with `NDEBUG` every misuse is refused (the list stays empty, the pool gives each node once) |
| `test_circle_of_buffers.cpp` | empty; `assign` gives the same yellow buffer until `release`; full: `N` distinct buffers, then `nullptr`; FIFO order; a second `start_operation` refused while the device has a buffer; `cancel_operation` keeps it the oldest; a reused buffer keeps its contents; 1000 times around for N = 1 to 5; 200 000 random operations compared with a model; `release`, `cancel_operation` and `operation_is_completed` out of turn abort (child processes, asserts on); two threads, a producer and a device: 500 000 buffers, each once, in order, never torn; three threads, with `main` and the interrupt taking turns as the consumer: only the circle's atomics order that hand-off, checked by ThreadSanitizer |

## Roadmap

1. **Create the kernel** (done): the WAIT list, and a `Kernel` class that owns
   it (`start`, `hold`, `holdc`, `cancel`, `step(now)`, `get_next_time()`).
2. **Test it** (done): with a fake clock on the PC: a blinker, a counter, a
   message between two programs (one program `start`s another's node), a
   supervisor, the clock wrap.
3. **Run it on the MCU** (in progress): the kernel at two NVIC levels (14 in
   CORDIC's vector, 15 in PendSV), TIM2 as the 1 µs clock and its compares as the
   wake-ups, sleep (`WFI`) in between (done,
   with the elevator); interrupts and other levels post operations to nodes through
   the operation stack (done: the trace drain's wakes and the UART's TX timeout);
   next a second program (Knuth's primes on an OLED, the I2C DMA and the button as
   events); a watchdog (IWDG) and a cycle budget per step (DWT). Nodes created at run time come from a `StoragePool<T>` per node type
   (done and tested on the PC); a boundary-tag allocator (TAOCP §2.5) for
   blocks of different sizes may come later.
4. **Port the elevator** ([`elevator/c_embedded`](../elevator/c_embedded)) to
   it: E1–E9 and U1–U6 as steps, running on real time (done:
   [`elevator/cpp_embedded_kernel`](../elevator/cpp_embedded_kernel), on the PC
   and on the board).

Then: the [Pi ↔ MCU protocol](../pi_mcu_protocol) as a program (its timers
already use this WAIT list), and the DWT benchmarks. Preemption between levels is
done, by the NVIC on one stack; a stack per task with a context switch may come
much later.
