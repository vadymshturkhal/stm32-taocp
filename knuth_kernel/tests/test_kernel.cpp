// test_kernel.cpp - tests of Kernel (kernel.hpp) with small programs, run on the PC
//
//   the kernel:  a new kernel has nothing to do; start runs a program at once;
//                step runs one due node and says so; get_next_time follows the list
//   programs:    a blinker (two steps that hold each other), a periodic counter,
//                two programs side by side, one program sending a message to
//                another (start of its node), a supervisor that stops a program
//   time:        a program running across the 32-bit clock wrap; the same programs
//                driven by "jump to get_next_time" (event-driven, like the elevator's
//                CYCLE) give the same log as "every millisecond" (a real clock)
//   wakes:       nodes on level 15 woken through its wake stack: wakes merge until the
//                take, run in wake order and ahead of due nodes, a held node runs now,
//                a wake from the woken step runs it once more, cancel leaves a wake
//                pending, a step on level 14 wakes a node on 15; threads wake while
//                the level takes (also built with -fsanitize=thread)
//   operations:  holds and cancels posted through the same stack: a hold is sorted in
//                at the take, a cancel takes a held node out, the last post before the
//                take wins, a re-posted hold moves the node, a past deadline is due at
//                once, a deadline equal to a code stays a hold; threads post holds and
//                cancels while the level takes
//
// A program here writes "time:name what" into a log, so a run is a string.
//
// Build (from tests/):  g++-14 -std=c++23 -I.. -O2 -Wall -Wextra -Wshadow -Wconversion -Wsign-conversion
//             -pthread test_kernel.cpp -o test_kernel
// Exit status: 0 if every check passed.
#include <atomic>
#include <cstdint>
#include <format>
#include <print>
#include <string>
#include <thread>
#include <vector>

#include "kernel.hpp"

static int failures = 0;

static void check(const char* name, bool ok) {
    std::println("{}  {}", ok ? "PASS" : "FAIL", name);
    failures += !ok;
}

// ---- A test program: a node with its kernel, its log, its name and a few params ----

struct Program : WaitNode {
    Program(Kernel& k, std::string& l, const char* n, NextInst first, std::uint32_t delay = 0) noexcept
        : WaitNode(first, delay), kernel(&k), log(&l), name(n) { k.attach<14>(*this); }

    Kernel* kernel;
    std::string* log;
    const char* name;
    int count = 0;                 // how many times it ran (the counter's state)
    Program* other = nullptr;      // a program it talks to (messages, stop)
};

static Program& me(WaitNode& n) noexcept { return static_cast<Program&>(n); }

static void note(Program& p, std::uint32_t now, const char* what) {
    *p.log += std::format("{}:{} {}, ", now, p.name, what);
}

// The blinker: on for 100 ms, off for 900 ms; each step holds the other one.
static void blink_on(WaitNode& n, std::uint32_t now) noexcept;
static void blink_off(WaitNode& n, std::uint32_t now) noexcept {
    note(me(n), now, "off");
    me(n).kernel->holdc(n, now, 900, &blink_on);
}
static void blink_on(WaitNode& n, std::uint32_t now) noexcept {
    note(me(n), now, "on");
    me(n).kernel->holdc(n, now, 100, &blink_off);
}

// The counter: one step that holds itself again with the node's own DELAY.
static void count_up(WaitNode& n, std::uint32_t now) noexcept {
    ++me(n).count;
    note(me(n), now, "tick");
    me(n).kernel->hold(n, now);
}

// A sender: every 250 ms it starts its partner's node (a message), then waits again.
static void send(WaitNode& n, std::uint32_t now) noexcept {
    note(me(n), now, "send");
    me(n).kernel->start(*me(n).other, now);
    me(n).kernel->hold(n, now, 250);
}

// A receiver: runs only when someone starts it.
static void receive(WaitNode& n, std::uint32_t now) noexcept {
    ++me(n).count;
    note(me(n), now, "got");
}

// A supervisor: stops its partner.
static void stop_other(WaitNode& n, std::uint32_t now) noexcept {
    note(me(n), now, "stop");
    me(n).kernel->cancel(*me(n).other);
}

// Run the kernel with a real clock: every millisecond from `from` to `to`, all due steps.
static void every_ms(Kernel& k, std::uint32_t from, std::uint32_t to) noexcept {
    for (std::uint32_t now = from; ; ++now) {
        while (k.step<14>(now)) {}
        if (now == to) break;
    }
}

// Run the kernel event-driven: jump straight to the next deadline, until `to`.
static void jump(Kernel& k, std::uint32_t to) noexcept {
    while (const auto t = k.get_next_time<14>()) {
        if (WaitList::is_less(to, *t)) break;
        while (k.step<14>(*t)) {}
    }
}

// Kernel::holdc with a literal 0 or nullptr as the step does not compile (see WaitList)
static void some_step(WaitNode&, std::uint32_t) noexcept {}
template <class K> concept holdc_d_0       = requires(K& k, WaitNode& n) { k.holdc(n, 0u, 10u, 0); };
template <class K> concept holdc_d_nullptr = requires(K& k, WaitNode& n) { k.holdc(n, 0u, 10u, nullptr); };
template <class K> concept holdc_d_step    = requires(K& k, WaitNode& n) { k.holdc(n, 0u, 10u, &some_step); };
static_assert(!holdc_d_0<Kernel> && !holdc_d_nullptr<Kernel>, "Kernel::holdc(node, now, delay, 0) must not compile");
static_assert(holdc_d_step<Kernel>, "Kernel::holdc with a real step must compile");

// ---- Wakes: a node on level 15 that other code wakes ----

struct Woken : WakeNode {
    Woken(Kernel& k, std::string& l, const char* n, NextInst first = &woken_note) noexcept
        : WakeNode(first, 0), kernel(&k), log(&l), name(n) { k.attach<15>(*this); }

    static void woken_note(WaitNode& n, std::uint32_t now) noexcept;

    Kernel* kernel;
    std::string* log;
    const char* name;
    std::uint32_t runs = 0;
};

static Woken& woken(WaitNode& n) noexcept { return static_cast<Woken&>(n); }

void Woken::woken_note(WaitNode& n, std::uint32_t now) noexcept {
    Woken& w = woken(n);
    ++w.runs;
    *w.log += std::format("{}:{} woken, ", now, w.name);
}

// Wakes itself once from its own step, as a trace() call during the drain would
static void wake_self_once(WaitNode& n, std::uint32_t now) noexcept {
    Woken::woken_note(n, now);
    if (woken(n).runs == 1) (void)woken(n).kernel->wake<15>(woken(n));
}

// Counts only: the thread test's step (no log, the wakers run on other threads)
static void count_run(WaitNode& n, std::uint32_t) noexcept { ++woken(n).runs; }

// A level-14 program that wakes a node on level 15
struct Waker : Program {
    Waker(Kernel& k, std::string& l, const char* n, Woken& t) noexcept
        : Program(k, l, n, &wake_target), target(&t) {}
    static void wake_target(WaitNode& n, std::uint32_t now) noexcept {
        Waker& w = static_cast<Waker&>(n);
        note(w, now, "wake");
        (void)w.kernel->wake<15>(*w.target);
    }
    Woken* target;
};

// One run of level 15, as the port's run_level does it: apply the posted operations, then every due step
static void run_15(Kernel& k, std::uint32_t now) noexcept {
    if (k.has_operations<15>()) k.apply_operations<15>(now);
    while (k.step<15>(now)) {}
}

int main() {
    // 1. A new kernel
    {
        Kernel k;
        check("new kernel: step runs nothing, get_next_time is empty", !k.step<14>(0) && !k.get_next_time<14>());
    }

    // 2. start runs a program at once, and step reports it
    {
        Kernel k; std::string log;
        Program r{k, log, "r", &receive};
        k.start(r, 50);
        const bool early = k.step<14>(49);
        const bool ran = k.step<14>(50);
        const bool again = k.step<14>(50);
        check("start at 50: not at 49, runs at 50, step says true once",
              !early && ran && !again && log == "50:r got, ");
    }

    // 3. The blinker
    {
        Kernel k; std::string log;
        Program b{k, log, "b", &blink_on};
        k.start(b, 0);
        every_ms(k, 0, 2100);
        check("blinker: on 0, off 100, on 1000, off 1100, on 2000, off 2100",
              log == "0:b on, 100:b off, 1000:b on, 1100:b off, 2000:b on, 2100:b off, ");
    }

    // 4. get_next_time follows the list
    {
        Kernel k; std::string log;
        Program b{k, log, "b", &blink_on};
        k.start(b, 0);
        const auto t0 = k.get_next_time<14>();
        k.step<14>(0);
        const auto t1 = k.get_next_time<14>();
        k.step<14>(100);
        const auto t2 = k.get_next_time<14>();
        k.cancel(b);
        check("get_next_time: 0 after start, 100 after on, 1000 after off, empty after cancel",
              t0 == 0u && t1 == 100u && t2 == 1000u && !k.get_next_time<14>());
    }

    // 5. cancel stops a program for good
    {
        Kernel k; std::string log;
        Program b{k, log, "b", &blink_on};
        k.start(b, 0);
        every_ms(k, 0, 500);
        k.cancel(b);
        every_ms(k, 501, 5000);
        check("cancel at 500: nothing after it", log == "0:b on, 100:b off, ");
    }

    // 6. One node per step
    {
        Kernel k; std::string log;
        Program x{k, log, "x", &receive}, y{k, log, "y", &receive};
        k.hold(x, 0, 10);
        k.hold(y, 0, 10);
        const bool one = k.step<14>(10);
        const std::string after_one = log;
        const bool two = k.step<14>(10);
        const bool three = k.step<14>(10);
        check("two nodes due: two steps run one each, the third runs none",
              one && after_one == "10:x got, " && two && !three);
    }

    // 7. Two programs side by side
    {
        Kernel k; std::string log;
        Program b{k, log, "b", &blink_on};
        Program c{k, log, "c", &count_up, 300};
        k.start(b, 0);
        k.hold(c, 0);                        // the counter's first tick after its DELAY
        every_ms(k, 0, 1000);
        check("blinker + counter (300 ms): steps in time order",
              log == "0:b on, 100:b off, 300:c tick, 600:c tick, 900:c tick, 1000:b on, " && c.count == 3);
    }

    // 8. A message: one program starts another
    {
        Kernel k; std::string log;
        Program s{k, log, "s", &send}, r{k, log, "r", &receive};
        s.other = &r;
        k.hold(s, 0, 250);
        every_ms(k, 0, 1000);
        check("sender every 250 ms starts the receiver: it runs at once, 4 times",
              log == "250:s send, 250:r got, 500:s send, 500:r got, 750:s send, 750:r got, "
                     "1000:s send, 1000:r got, " && r.count == 4);
    }
    {
        Kernel k; std::string log;
        Program s{k, log, "s", &send}, r{k, log, "r", &receive}, late{k, log, "late", &receive};
        s.other = &r;
        k.hold(s, 0, 50);                    // the sender is due first
        k.hold(late, 0, 100);                // another node, also overdue by 200
        while (k.step<14>(200)) {}               // the loop was busy until 200
        check("a message jumps ahead of an overdue node (start = immed): s r late",
              log == "200:s send, 200:r got, 200:late got, ");
    }

    // 9. A supervisor stops another program
    {
        Kernel k; std::string log;
        Program b{k, log, "b", &blink_on}, sup{k, log, "sup", &stop_other};
        sup.other = &b;
        k.start(b, 0);
        k.hold(sup, 0, 1050);
        every_ms(k, 0, 5000);
        check("supervisor stops the blinker at 1050",
              log == "0:b on, 100:b off, 1000:b on, 1050:sup stop, " && !k.get_next_time<14>());
    }

    // 10. start on a program that is already waiting moves it to now
    {
        Kernel k; std::string log;
        Program r{k, log, "r", &receive};
        k.hold(r, 0, 1000);
        k.start(r, 10);
        every_ms(k, 0, 2000);
        check("start on a waiting node: runs now, not again later", log == "10:r got, ");
    }

    // 11. Across the 32-bit clock wrap
    {
        Kernel k; std::string log;
        Program b{k, log, "b", &blink_on};
        k.start(b, 0xFFFFFF00u);             // 256 ms before the wrap
        every_ms(k, 0xFFFFFF00u, 0x400u);
        check("blinker across the wrap: on 0xFFFFFF00, off 100 later, on 744 (= 1000 after start), off 844",
              log == "4294967040:b on, 4294967140:b off, 744:b on, 844:b off, ");
    }

    // 12. Event-driven time (jump to get_next_time) gives the same log as a real clock
    {
        auto run = [](bool event_driven) {
            Kernel k; std::string log;
            Program b{k, log, "b", &blink_on};
            Program c{k, log, "c", &count_up, 300};
            Program s{k, log, "s", &send}, r{k, log, "r", &receive};
            s.other = &r;
            k.start(b, 0);
            k.hold(c, 0);
            k.hold(s, 0, 250);
            if (event_driven) jump(k, 5000); else every_ms(k, 0, 5000);
            return log;
        };
        const std::string clock = run(false);
        const std::string events = run(true);
        check("jump to get_next_time (like CYCLE) = every millisecond (like SysTick)",
              !clock.empty() && clock == events);
    }

    // 13. Wakes merge until the level takes them
    {
        Kernel k; std::string log;
        Woken a{k, log, "a"};
        const bool first = k.wake<15>(a);
        const bool second = k.wake<15>(a);
        const bool pending = k.has_operations<15>();
        const bool not_yet = !k.step<15>(10);       // not in the list before the take
        run_15(k, 10);
        check("two wakes before the take: the second merges (false), one run",
              first && !second && pending && not_yet && log == "10:a woken, "
              && !k.has_operations<15>() && !k.get_next_time<15>());
    }

    // 14. Woken nodes run in wake order, ahead of a node already due
    {
        Kernel k; std::string log;
        Woken a{k, log, "a"}, b{k, log, "b"}, c{k, log, "c"}, d{k, log, "d"};
        k.hold(d, 0, 5);                            // due since 5
        (void)k.wake<15>(a); (void)k.wake<15>(b); (void)k.wake<15>(c);
        run_15(k, 10);
        check("wake a, b, c with d due: a b c d",
              log == "10:a woken, 10:b woken, 10:c woken, 10:d woken, ");
    }

    // 15. A wake from inside the woken step runs it once more, in the next run
    {
        Kernel k; std::string log;
        Woken a{k, log, "a", &wake_self_once};
        (void)k.wake<15>(a);
        run_15(k, 10);
        const bool rewoken = k.has_operations<15>() && log == "10:a woken, ";
        run_15(k, 11);
        check("a wake during the step: the run ends, the next run takes it",
              rewoken && log == "10:a woken, 11:a woken, " && !k.has_operations<15>());
    }

    // 16. Waking a held node runs it now, and not again at its old time
    {
        Kernel k; std::string log;
        Woken a{k, log, "a"};
        k.hold(a, 0, 1000);
        (void)k.wake<15>(a);
        for (std::uint32_t t = 10; t <= 2000; ++t) run_15(k, t);
        check("held for 1000, woken at 10: runs at 10 only", log == "10:a woken, " && !k.get_next_time<15>());
    }

    // 17. cancel doesn't cancel a pending wake: the take puts the node back
    {
        Kernel k; std::string log;
        Woken a{k, log, "a"};
        k.hold(a, 0, 1000);
        (void)k.wake<15>(a);
        k.cancel(a);
        const bool empty = !k.get_next_time<15>();
        run_15(k, 10);
        check("held, woken, cancelled: the list is empty, and the take still runs it",
              empty && log == "10:a woken, ");
    }

    // 18. Two levels: a step on 14 wakes a node on 15
    {
        Kernel k; std::string log;
        Woken t{k, log, "t"};
        Waker s{k, log, "s", t};
        k.hold(s, 0, 50);
        for (std::uint32_t now = 0; now <= 100; ++now) {
            while (k.step<14>(now)) {}              // level 14 first: it preempts 15
            run_15(k, now);
        }
        check("level 14's step at 50 wakes level 15's node: it runs at 50",
              log == "50:s wake, 50:t woken, " && !k.get_next_time<14>() && !k.get_next_time<15>());
    }

    // 19. Threads wake while the level takes: every node runs, nothing is left on the stack
    {
        Kernel k; std::string log;
        constexpr int threads = 4;
        constexpr int wakes = 100000;
        Woken own0{k, log, "own0", &count_run}, own1{k, log, "own1", &count_run},
              own2{k, log, "own2", &count_run}, own3{k, log, "own3", &count_run},
              shared{k, log, "shared", &count_run};
        Woken* own[threads] = {&own0, &own1, &own2, &own3};
        std::atomic<int> done{0};
        std::uint32_t pushed = 0;                   // successful wakes, summed after the join
        std::uint32_t pushed_by[threads] = {};

        std::vector<std::thread> wakers;
        for (int i = 0; i < threads; ++i) {
            wakers.emplace_back([&, i] {
                for (int n = 0; n < wakes; ++n) {
                    if (k.wake<15>(*own[i])) ++pushed_by[i];
                    if (k.wake<15>(shared)) ++pushed_by[i];
                }
                done.fetch_add(1, std::memory_order_release);
            });
        }
        std::uint32_t now = 0;
        while (done.load(std::memory_order_acquire) < threads) run_15(k, ++now);
        for (std::thread& w : wakers) w.join();
        run_15(k, ++now);                           // the wakes after the last take

        std::uint32_t runs = 0;
        bool each_ran = true;
        for (Woken* w : {&own0, &own1, &own2, &own3, &shared}) {
            runs += w->runs;
            each_ran = each_ran && w->runs >= 1;
        }
        for (std::uint32_t p : pushed_by) pushed += p;
        check("4 threads wake their own node and a shared one: every push runs once, none is left",
              each_ran && runs == pushed && !k.has_operations<15>() && !k.get_next_time<15>());
    }

    // 20. A posted hold is sorted in at its deadline when the level takes, not before
    {
        Kernel k; std::string log;
        Woken a{k, log, "a"};
        const bool pushed = k.add_operation<15>(a, Operation::hold(500));
        const bool not_yet = !k.get_next_time<15>();     // the poster doesn't touch the list
        for (std::uint32_t t = 10; t <= 1000; ++t) run_15(k, t);
        check("hold(500) posted at 10: in the list after the take, runs at 500 only",
              pushed && not_yet && log == "500:a woken, " && !k.get_next_time<15>());
    }

    // 21. A posted cancel takes a held node out: it never runs
    {
        Kernel k; std::string log;
        Woken a{k, log, "a"};
        k.hold(a, 0, 100);
        k.add_operation<15>(a, Operation::cancel());
        for (std::uint32_t t = 10; t <= 1000; ++t) run_15(k, t);
        check("held for 100, cancel posted at 10: never runs, the list is empty",
              log.empty() && !k.get_next_time<15>() && !k.has_operations<15>());
    }

    // 22. The last operation before the take wins, and the stack holds the node once
    {
        Kernel k; std::string log;
        Woken a{k, log, "a"}, b{k, log, "b"}, c{k, log, "c"};
        const bool first = k.add_operation<15>(a, Operation::hold(300));
        const bool merged = !k.add_operation<15>(a, Operation::cancel());  // hold, then cancel: cancelled
        k.add_operation<15>(b, Operation::cancel());
        k.add_operation<15>(b, Operation::hold(200));                       // cancel, then hold: held at 200
        k.add_operation<15>(c, Operation::hold(900));
        (void)k.wake<15>(c);                                                // hold, then wake: runs now
        for (std::uint32_t t = 10; t <= 1000; ++t) run_15(k, t);
        check("a: hold then cancel, b: cancel then hold(200), c: hold(900) then wake",
              first && merged && log == "10:c woken, 200:b woken, " && !k.get_next_time<15>());
    }

    // 23. A re-posted hold moves the node: only the last deadline runs
    {
        Kernel k; std::string log;
        Woken a{k, log, "a"};
        k.add_operation<15>(a, Operation::hold(100));
        run_15(k, 10);                                    // taken: held for 100
        k.add_operation<15>(a, Operation::hold(400));     // a newer deadline, as for the next line
        for (std::uint32_t t = 11; t <= 1000; ++t) run_15(k, t);
        check("held for 100, re-posted for 400 before 100: runs at 400 only",
              log == "400:a woken, " && !k.get_next_time<15>());
    }

    // 24. A hold posted for a time already past is due at once
    {
        Kernel k; std::string log;
        Woken a{k, log, "a"};
        k.add_operation<15>(a, Operation::hold(5));
        run_15(k, 20);
        check("hold(5) taken at 20: runs at 20", log == "20:a woken, ");
    }

    // 25. Threads post holds and cancels while the level takes: each node ends as its last post
    {
        Kernel k; std::string log;
        constexpr int threads = 4;
        constexpr int posts = 100000;
        Woken n0{k, log, "n0", &count_run}, n1{k, log, "n1", &count_run},
              n2{k, log, "n2", &count_run}, n3{k, log, "n3", &count_run};
        Woken* nodes[threads] = {&n0, &n1, &n2, &n3};
        std::atomic<int> done{0};

        // the taker's clock stays at 1, far behind every deadline: a held node never runs here
        std::vector<std::thread> posters;
        for (int i = 0; i < threads; ++i) {
            posters.emplace_back([&, i] {
                for (int n = 0; n < posts; ++n) {
                    k.add_operation<15>(*nodes[i], Operation::hold(1'000'000u + static_cast<std::uint32_t>(n)));
                    k.add_operation<15>(*nodes[i], Operation::cancel());
                }
                if (i % 2 == 0) k.add_operation<15>(*nodes[i], Operation::hold(2'000'000u));   // even ones end held
                done.fetch_add(1, std::memory_order_release);
            });
        }
        while (done.load(std::memory_order_acquire) < threads) run_15(k, 1);
        for (std::thread& p : posters) p.join();
        run_15(k, 1);                                     // the posts after the last take

        bool ok = !k.has_operations<15>();
        for (int i = 0; i < threads; ++i) {
            const bool held = nodes[i]->is_held();
            ok = ok && nodes[i]->runs == 0 && held == (i % 2 == 0)
                 && (!held || nodes[i]->get_next_time() == 2'000'000u);
        }
        if (!ok) {
            for (int i = 0; i < threads; ++i)
                std::println("  n{}: runs {}, held {}, next {}", i, nodes[i]->runs, nodes[i]->is_held(),
                             nodes[i]->get_next_time());
        }
        check("4 threads post hold/cancel to their own node: none runs, each ends as its last post",
              ok);
    }

    // 26. Operation: a deadline equal to a code stays a hold, moved earlier
    {
        constexpr Operation w = Operation::wake(), c = Operation::cancel();
        constexpr Operation h1 = Operation::hold(0xFFFF'FFFFu), h2 = Operation::hold(0xFFFF'FFFEu);
        constexpr Operation h3 = Operation::hold(0xFFFF'FFFDu), h0 = Operation::hold(0);
        static_assert(w.is_wake() && !w.is_hold() && c.is_cancel() && !c.is_hold());
        check("hold(0xFFFFFFFF/FE) → 0xFFFFFFFD, hold(0xFFFFFFFD) and hold(0) as they are",
              h1.is_hold() && h1.deadline() == 0xFFFF'FFFDu && h2.is_hold() && h2.deadline() == 0xFFFF'FFFDu
              && h3.deadline() == 0xFFFF'FFFDu && h0.is_hold() && h0.deadline() == 0);
    }

    // 27. hold_until: an absolute deadline, across the wrap; one already past is due at once
    {
        Kernel k; std::string log;
        Program w{k, log, "w", &receive}, p{k, log, "p", &receive};
        k.hold_until(w, 0x10u);              // 272 ms after 0xFFFFFF00, past the wrap
        k.hold_until(p, 0xFFFFFE00u);        // 256 ms before 0xFFFFFF00
        every_ms(k, 0xFFFFFF00u, 0x100u);
        check("hold_until(0x10) from 0xFFFFFF00: runs at 16; hold_until a past time: runs at once",
              log == "4294967040:p got, 16:w got, ");
    }

    std::println("\n{}", failures ? "SOME TESTS FAILED" : "all passed");
    return failures != 0;
}
