#pragma once
#include <atomic>
#include <cassert>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <optional>

/*
 * KERNEL_HOT marks a function on the kernel's hot path: a level's handler, a step.
 * A port may place these in fast memory: <kernel_hot.hpp> on the include path defines
 * it (the stm32g4 port: CCM SRAM, when the build's linker script has a .ccmram section).
 * Otherwise it is empty, as on the PC.
 */
#if __has_include(<kernel_hot.hpp>)
#include <kernel_hot.hpp>
#endif
#ifndef KERNEL_HOT
#define KERNEL_HOT
#endif

/*
 * Knuth (§2.2.5): about 10 nodes wait at a time, and SORTIN is the main cost.
 * WaitListStats checks both. The counters run only with KNUTH_KERNEL_STATS
 * defined; set it for the whole program (a compiler flag), so every file sees the
 * same WaitList.
 */
#ifdef KNUTH_KERNEL_STATS
inline constexpr bool WAIT_LIST_STATS = true;
#else
inline constexpr bool WAIT_LIST_STATS = false;
#endif

struct WaitListStats 
{
    std::uint32_t sortins = 0;      // insertions by time (hold, holdc)
    std::uint32_t length_max = 0;   // nodes already waiting when one is sorted in
    std::uint32_t length_sum = 0;   // length_sum / sortins = the average length
    std::uint32_t walk_max = 0;     // nodes one sortin passes on its way from the tail
    std::uint32_t walk_sum = 0;     // walk_sum / sortins = the average walk
};

// forward declaration
class WaitList;

class WaitNode 
{
public:
    using NextInst = void (*)(WaitNode&, std::uint32_t now) noexcept;

    WaitNode() = default;
    constexpr explicit WaitNode(NextInst next_inst, std::uint32_t delay) noexcept 
        : NEXTINST(next_inst), DELAY(delay) {}

    WaitNode(const WaitNode&) = delete;
    WaitNode& operator=(const WaitNode&) = delete;

    void run(std::uint32_t now) noexcept {
        assert(NEXTINST != nullptr && "run: a node with no step");
        if(NEXTINST) NEXTINST(*this, now);
    }

    [[nodiscard]] bool is_held() const noexcept { return right != this; }
    [[nodiscard]] std::uint32_t get_next_time() const noexcept { return NEXTTIME; }
    [[nodiscard]] NextInst get_next_inst() const noexcept { return NEXTINST; }
    void set_next_inst(NextInst next_inst) noexcept { NEXTINST = next_inst; }

private:
    friend class WaitList;
    friend class Kernel;   // attach() sets list_
    template <std::derived_from<WaitNode> T> friend class StoragePool;   // uses left for the AVAIL list

    /* AVAIL list lenks on LEFT only: <-node<-node<-node */
    [[nodiscard]] bool is_on_avail() const noexcept { return left != this && right == this; }
    [[nodiscard]] WaitList* get_list() const noexcept { return list_; }

    WaitNode* left = this;
    WaitNode* right = this;
    std::uint32_t NEXTTIME = 0;
    NextInst NEXTINST = nullptr;
    std::uint32_t DELAY = 0;
    WaitList* list_ = nullptr;
};

/*
 * An operation another priority posts on a WakeNode: wake (run now), hold until a
 * deadline, or cancel. The node's level applies it to its own list (apply_operations).
 * One word, so a post is one store: two codes, WAKE and CANCEL; any other value is a
 * hold's deadline. Built only by the named constructors: a hold without a deadline, or
 * a wake with one, can't be written.
 */
class Operation
{
public:
    static constexpr Operation wake() noexcept { return Operation{WAKE}; }
    static constexpr Operation cancel() noexcept { return Operation{CANCEL}; }

    /* deadline: an absolute time. One equal to a code is moved 1 or 2 units earlier */
    static constexpr Operation hold(std::uint32_t deadline) noexcept
    {
        return Operation{deadline < CANCEL ? deadline : CANCEL - 1u};
    }

    [[nodiscard]] constexpr bool is_wake() const noexcept { return word_ == WAKE; }
    [[nodiscard]] constexpr bool is_cancel() const noexcept { return word_ == CANCEL; }
    [[nodiscard]] constexpr bool is_hold() const noexcept { return word_ < CANCEL; }

    [[nodiscard]] constexpr std::uint32_t deadline() const noexcept
    {
        assert(is_hold() && "deadline: the operation isn't a hold");
        return word_;
    }

private:
    friend class WaitList;   // stores and reads the word
    friend class WakeNode;   // its first word

    static constexpr std::uint32_t WAKE = 0xFFFF'FFFFu;
    static constexpr std::uint32_t CANCEL = 0xFFFF'FFFEu;

    constexpr explicit Operation(std::uint32_t word) noexcept : word_(word) {}
    std::uint32_t word_;
};

/* A node other priorities can post operations to (Kernel::add_operation<P>) */
class WakeNode : public WaitNode
{
public:
    using WaitNode::WaitNode;

private:
    friend class WaitList;
    std::atomic<WakeNode*> next_posted{nullptr};            // the next node on the level's stack
    std::atomic<bool> is_posted{false};                      // on the stack, or taken and its operation not yet read
    std::atomic<std::uint32_t> operation{Operation::WAKE};   // the last one posted: the level applies only that one
};

/*
 * add_operation and apply_operations need lock-free atomics: LDREX/STREX (Cortex-M3
 * and up). On an M0/M0+ the build stops here.
 */
static_assert(std::atomic<WakeNode*>::is_always_lock_free && std::atomic<bool>::is_always_lock_free
              && std::atomic<std::uint32_t>::is_always_lock_free,
              "add_operation needs LDREX/STREX");

class WaitList 
{
public:
    using NextInst = WaitNode::NextInst;

    static constexpr bool is_less(std::uint32_t a, std::uint32_t b) noexcept 
    {
        return static_cast<std::int32_t>(a - b) < 0;
    }

    void hold(WaitNode& node, std::uint32_t now, std::uint32_t delay) noexcept 
    {
        assert(!node.is_on_avail() && "hold: the node is free (on a pool's AVAIL)");
        assert(node.NEXTINST != nullptr && "hold: a node with no step would never run");
        if (node.is_on_avail()) { ++refused_; return; }   // release builds: refuse, and count it

        // Schedule node to run delay units from now
        node.NEXTTIME = now + delay;
        
        unlink_node(node);
        sortin(node);
    }

    /* Use node's DELAY.*/
    void hold(WaitNode& node, std::uint32_t now) noexcept 
    {
        assert(!node.is_on_avail() && "hold: the node is free (on a pool's AVAIL)");
        assert(node.NEXTINST != nullptr && "hold: a node with no step would never run");
        if (node.is_on_avail()) { ++refused_; return; }   // release builds: refuse, and count it

        // Schedule node to run delay units from now
        node.NEXTTIME = now + node.DELAY;
        
        unlink_node(node);
        sortin(node);
    }

    void holdc(WaitNode& node, std::uint32_t now, std::uint32_t delay, NextInst next_inst) noexcept 
    {
        // Set NEXTINST and then invoke hold
        node.NEXTINST = next_inst;
        hold(node, now, delay);
    }

    /*
     * A literal 0 or nullptr as the step converts to a null NextInst: the node would
     * be held with no step, and the program would stop without a sound (it is also
     * the easy slip of writing holdc(node, now, 0) for "hold 0 with the same step").
     * These make both a compile error.
     */
    void holdc(WaitNode&, std::uint32_t, int) = delete;
    void holdc(WaitNode&, std::uint32_t, std::nullptr_t) = delete;
    void holdc(WaitNode&, std::uint32_t, std::uint32_t, int) = delete;
    void holdc(WaitNode&, std::uint32_t, std::uint32_t, std::nullptr_t) = delete;

    /* Use node's DELAY.*/
    void holdc(WaitNode& node, std::uint32_t now, NextInst next_inst) noexcept 
    {
        // Set NEXTINST and then invoke hold
        node.NEXTINST = next_inst;
        hold(node, now);
    }

    /* Insert node first in WAIT list. */
    void immed(WaitNode& node, std::uint32_t now) noexcept 
    {
        assert(!node.is_on_avail() && "immed: the node is free (on a pool's AVAIL)");
        assert(node.NEXTINST != nullptr && "immed: a node with no step would never run");
        if (node.is_on_avail()) { ++refused_; return; }   // release builds: refuse, and count it

        // Unlink node
        unlink_node(node);

        // Set NEXTTIME
        node.NEXTTIME = now;

        // Insert
        node.left = &head;
        node.right = head.right;
        head.right->left = &node;
        head.right = &node;

        if constexpr (WAIT_LIST_STATS) ++length_;
    }

    /*
     * The operation stack follows Linux's llist, as irq_work uses it: add_operation is
     * llist_add (a CAS push), apply_operations is llist_del_all (one exchange takes the
     * whole stack, so no ABA), and is_posted is irq_work's PENDING flag. See
     * port/stm32g4/SCHEME_EVENTS.md.
     *
     * From any priority: post op on node, applied at the level's next apply_operations.
     * The poster never touches the list (rule 1). In order:
     * 1. Store op, then raise is_posted. A post that merges only stores its word, so the
     *    exchange must publish it: acq_rel
     * 2. Assign top to node's next_posted;
     * 3. Replace top with node.
     *
     * true: node was pushed. false: it was already on the stack, and op replaced the
     * operation it carries (the last one posted before the take wins).
     */
    bool add_operation(WakeNode& node, Operation op) noexcept
    {
        // 1.
        node.operation.store(op.word_, std::memory_order_relaxed);
        if (node.is_posted.exchange(true, std::memory_order_acq_rel)) return false;

        WakeNode* top = posted_.load(std::memory_order_relaxed);
        do
        {
            // 2.
            node.next_posted.store(top, std::memory_order_relaxed);

            // 3.
        } while (!posted_.compare_exchange_weak(top, &node, std::memory_order_release,
                                                std::memory_order_relaxed));
        return true;
    }

    /*
     * The level's handler only (rule 1): takes the whole stack and applies each node's
     * last operation. A wake goes first in the list (due now, in post order), a hold is
     * sorted in at its deadline (one already past is due at once), a cancel takes the
     * node out (a node in no list stays as it is).
     * A post between the clear and the read below may be applied now and again at the
     * next take: each operation is safe to repeat, and a wake may run the node once more.
     */
    void apply_operations(std::uint32_t now) noexcept
    {
        if (!has_operations()) return;
        WakeNode* n = posted_.exchange(nullptr, std::memory_order_acquire);
        while (n)
        {
            WakeNode* const next = n->next_posted.load(std::memory_order_relaxed);  // before the clear: from it, a poster may push n again

            /*
             * An exchange, not a store: it reads the last poster's exchange, so an
             * operation that merged before it is seen below.
             */
            n->is_posted.exchange(false, std::memory_order_acq_rel);
            const Operation op{n->operation.load(std::memory_order_relaxed)};

            if (op.is_wake()) immed(*n, now);
            else if (op.is_cancel()) delete_node(*n);
            else hold(*n, now, op.deadline() - now);    // modular: NEXTTIME = the deadline
            n = next;
        }
    }

    [[nodiscard]] bool has_operations() const noexcept { return posted_.load(std::memory_order_relaxed) != nullptr; }

    [[nodiscard]] bool is_node_ready(std::uint32_t now) const noexcept 
    {
        return !is_empty() && !is_less(now, head.right->NEXTTIME);
    }

    [[nodiscard]] WaitNode* delete_first() noexcept 
    {
        if (is_empty()) return nullptr;

        WaitNode& n = *head.right;
        delete_node(n);

        return &n;
    }

    /*
     * A node in no list (never held, already cancelled, or running now) stays as it is. 
     * A free node (on a pool's AVAIL) is refused.
     */
    void delete_node(WaitNode& node) noexcept 
    {
        assert(!node.is_on_avail() && "cancel: the node is free (on a pool's AVAIL)");
        if (node.is_on_avail()) { ++refused_; return; }   // release builds: refuse, and count it

        // Unlink node
        unlink_node(node);

        // Point to itself
        node.left = &node;
        node.right = &node;
    }

    [[nodiscard]] bool is_empty() const noexcept 
    {
        return head.right == &head;
    }

    [[nodiscard]] std::optional<std::uint32_t> get_next_time() const noexcept 
    {
        if(is_empty()) return std::nullopt;
        return head.right->NEXTTIME;
    }

    /*
     * Operations refused because the node was free (on a pool's AVAIL). Release
     * builds only (debug builds assert first): a refused hold leaves the node
     * never running, so this is the one place it shows.
     */
    [[nodiscard]] std::uint32_t refused() const noexcept { return refused_; }

    /* All zero unless KNUTH_KERNEL_STATS is defined. */
    [[nodiscard]] const WaitListStats& stats() const noexcept { return stats_; }
    [[nodiscard]] std::uint32_t length() const noexcept { return length_; }

private:
    WaitNode head;
    std::atomic<WakeNode*> posted_{nullptr};  // the operation stack: pushed from any priority, taken by the level
    std::uint32_t refused_ = 0;     // see refused()
    std::uint32_t length_ = 0;      // nodes in the list (counted with KNUTH_KERNEL_STATS)
    WaitListStats stats_{};

    void unlink_node(WaitNode& node) noexcept 
    {
        // A node that is not held points to itself: unlinking it changes nothing
        if constexpr (WAIT_LIST_STATS) 
        {
            if (node.right != &node) --length_;
        }
        node.left->right = node.right;
        node.right->left = node.left;
    }

    // Sort node into WAIT list using left and right
    void sortin(WaitNode& C) noexcept 
    {
        // Sentinel: the head gets C's own time. is_less(C, head) is then false, so
        // the walk always stops at the head and the loop needs no "P != &head"
        // test. Knuth's fixed sentinel (a head time of 0) cannot work on a clock
        // that wraps: past 2^31 every time counts as "before" 0, and the walk would
        // go round the circle for ever. One store per hold instead of one compare
        // and branch per node passed
        head.NEXTTIME = C.NEXTTIME;

        WaitNode* P = head.left;  // Last node
        std::uint32_t walked = 0;

#ifdef ASM_SORTIN   // Cortex-M4/M7: Thumb-2 and these field offsets
        // ASM_SORTIN's unrolled, latency-hiding walk. cmp + bmi/bpl read only the
        // sign of C - P, so it is wrap-safe like is_less (blt would not be).
        static_assert(offsetof(WaitNode, left) == 0 && offsetof(WaitNode, NEXTTIME) == 8);
        WaitNode* next;
        std::uint32_t time;
        __asm__(
            "ldr  %[time], [%[P], #8]   \n"   // time = P->NEXTTIME
            "cmp  %[C_time], %[time]    \n"   // Compare C->NEXTTIME and P->NEXTTIME
            "bpl  3f                    \n"   // Branch if C->NEXTTIME is not less
            "ldr  %[Q], [%[P], #0]      \n"   // Q = P->left, the next node to test
            ".balign 4                  \n"   // SORTIN LOOP
            "1:                         \n"
            "ldr  %[time], [%[Q], #8]   \n"
            "ldr  %[P], [%[Q], #0]      \n"   // P = Q->left, ready before the branch
            "cmp  %[C_time], %[time]    \n"
            "bpl  2f                    \n"
            "ldr  %[Q], [%[P], #0]      \n"
            "ldr  %[time], [%[P], #8]   \n"
            "cmp  %[C_time], %[time]    \n"
            "bmi  1b                    \n"
            "b    3f                    \n"   // The cost is too small for removing
            "2:                         \n"
            "mov  %[P], %[Q]            \n"   // Copy Q to P
            "3:                         \n"
            : [P] "+r"(P), [Q] "=&r"(next), [time] "=&r"(time)
            : [C_time] "r"(C.NEXTTIME)
            : "cc", "memory");  
            // "cc": the flags change, because of cmp
            // "memory": the assembly reads memory the compiler can't see
#else
        // Compare NEXTTIME fields right to left
        while (is_less(C.NEXTTIME, P->NEXTTIME)) 
        {
            P = P->left;
            if constexpr (WAIT_LIST_STATS) ++walked;
        }
#endif

        if constexpr (WAIT_LIST_STATS) 
        {
            ++stats_.sortins;
            stats_.length_sum += length_;
            if (length_ > stats_.length_max) stats_.length_max = length_;
            stats_.walk_sum += walked;
            if (walked > stats_.walk_max) stats_.walk_max = walked;
            ++length_;
        }

        // Insert node to WAIT list
        WaitNode* Q = P->right;
        C.right = Q;
        C.left = P;
        P->right = &C;
        Q->left = &C;
    }
};
