/*
 * start_cpp_elevator_simulation.cpp - one complete run of the C++ elevator, called from C
 * Like the C start_elevator_simulation(): every call starts from a fresh state
 * (a new simulation with its users' pool, VALUES from seed 1) and runs until the
 * elevator is finished, so a cold and a warm run do the same work.
 * The kernel is the port's (kernel_port_priorities.hpp); the elevator's nodes are on level 14: it outlives
 * the elevator, so the elevator must leave no nodes in it when it is destroyed.
 * finished() says when: every user gone and the elevator dormant at E1, so
 * none of its nodes is in the list.
 * The simulation lives in static storage, not on the stack: it is a few hundred
 * bytes and the linker script reserves only 1 KB of stack (_Min_Stack_Size).
 * std::optional builds it in place for each run and destroys it after it
 * (the destructor of the users' pool gives its memory back, as C's free() does).
 */
#include <atomic>
#include <cassert>
#include <cstdint>
#include <optional>

#include "kernel_port_priorities.hpp"
#include "elevator_simulation.hpp"
#include "start_cpp_elevator_simulation.h"
#include "trace.hpp"
#include "elevator_constants.hpp"   // USERS

#ifdef TRACE
#include "uart_tx.h"
#endif

static std::optional<ElevatorSimulation> simulation;
extern "C" const uint32_t elevator_users = USERS;

#ifdef TRACE
/*
 * The trace drain on level 15. trace() (level 14) wakes it after each record; the TX
 * interrupt (priority 0) wakes it again only if it stopped on a full TX circle.
 */
static void drain_step(WaitNode&, std::uint32_t) noexcept;
static std::atomic<bool> drain_stalled{false};
static WakeNode drain_node{drain_step, 0};

/* For the comparison with the self-holding drain; one writer each, read in the debugger */
extern "C" {
__attribute__((used)) std::uint32_t trace_wakes = 0;          // trace() calls: level 14
__attribute__((used)) std::uint32_t trace_wakes_merged = 0;   // of them, merged into a pending wake
__attribute__((used)) std::uint32_t drain_stalls = 0;        // the drain stopped on a full TX circle: level 15
__attribute__((used)) std::uint32_t tx_wakes = 0;             // wakes from the TX interrupt after a stall: priority 0
}

KERNEL_HOT void trace_wake() noexcept
{
    ++trace_wakes;
    if (!kernel_wake<15>(drain_node)) ++trace_wakes_merged;
}

/* From the TX interrupt (priority 0) after a line is freed */
extern "C" void UART_TX_OnLineDone(void)
{
    if (drain_stalled.exchange(false))
    {
        ++tx_wakes;
        kernel_wake<15>(drain_node);
    }
}
#endif

extern "C" void cpp_elevator_create(void)
{
    simulation.emplace(kernel);

    #ifdef TRACE
    kernel.attach<15>(drain_node);
    #endif
}

extern "C" void cpp_elevator_start(std::uint32_t max_users, std::uint32_t now_ms) 
{
    if (!simulation) cpp_elevator_create();
    simulation->start(max_users, now_ms);   // Knuth's TIME 0 = now: USER1 is due at once
}

/*
 * main polls it; PendSV sets it (check_done) at the step that ends the run. 
 * The atomic is re-read on every call, 
 * and its acquire makes the checksum
 * and the counters written before it visible to main.
 */
extern "C" int cpp_elevator_finished(void) 
{
    return simulation && simulation->done.load(std::memory_order_acquire) ? 1 : 0;
}

/* Both for release builds, 0 in a correct run. Read them before stop. */
extern "C" std::uint32_t cpp_elevator_checksum(void) 
{
    return simulation ? simulation->checksum : 0;
}

extern "C" std::uint32_t cpp_elevator_pool_refused(void) 
{
    return simulation ? simulation->users.pool_refused() : 0;
}

/*
 * format_trace() measured with DWT, one line at a time (0 without TRACE). 
 * The cycles include any interrupt or kernel level that preempted it,
 * the average is the cost, the maximum an upper bound.
 */
extern "C" {
std::uint32_t format_count = 0;        // lines formatted
std::uint32_t format_cycles_sum = 0;   // format_count = the average
std::uint32_t format_cycles_max = 0;   // the longest one
}

/*
 * Runs on level 15 and the kernel levels can preempt it and queues the lines. 
 * Never waits: if every TX buffer is busy, the record stays the oldest and the next call tries again.
 */
#ifdef TRACE
static void drain_step(WaitNode&, std::uint32_t) noexcept
{
    while (TraceRecord* r = trace_circle.start_operation()) {
        char* line = UART_TX_Begin();
        if (line == nullptr) 
        {
            drain_stalled.store(true);          // seq_cst: before the retry
            line = UART_TX_Begin();             // a completion before the store freed one
            if (line == nullptr)                // the next completion wakes the drain
            {
                ++drain_stalls;
                trace_circle.cancel_operation();
                return;
            }
            drain_stalled.store(false, std::memory_order_relaxed);
        }

        const std::uint32_t c0 = DWT->CYCCNT;
        const std::size_t len = format_trace(*r, line, UART_TX_LINE_SIZE);
        const std::uint32_t cycles = DWT->CYCCNT - c0;
        ++format_count;
        format_cycles_sum += cycles;
        if (cycles > format_cycles_max) format_cycles_max = cycles;

        UART_TX_Commit(len);
        trace_circle.operation_is_completed();
    }
}
#endif

extern "C" int cpp_elevator_trace_pending(void) 
{
#ifdef TRACE
    return trace_circle.red_buffers_quantity() != 0 ? 1 : 0;
#else
    return 0;
#endif
}

// Records lost because the trace circle was full: 0 expected
extern "C" std::uint32_t cpp_elevator_trace_dropped(void) 
{
#ifdef TRACE
    return trace_dropped;
#else
    return 0;
#endif
}

extern "C" void cpp_elevator_stop(void) 
{
    // Safe once finished(): none of the elevator's nodes is in level 14's list.
    // TODO: stopping in the middle of a run needs the elevator to cancel its own nodes.
    assert(!simulation || simulation->finished());
    simulation.reset();
}
