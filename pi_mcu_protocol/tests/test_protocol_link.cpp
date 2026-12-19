// test_protocol_link.cpp - ProtocolLink (protocol_link.cpp) on the PC. The kernel is the
// real one (kernel.hpp, wait_list.hpp); UART RX/TX and the kernel's port are fakes.
//
//   handshake:   boot RST; SYN -> SYNACK <ack> <window> <version>; ACK opens the session
//   no session:  DATA, FIN, BEAT get RST in LISTEN; ACK and RST are ignored
//   lost lines:  a lost SYNACK (SYN again in SYN_RCVD); a SYNACK refused by a full TX;
//                a lost ACK (the first DATA opens the session, and the app's reply to it
//                goes out before the ACK)
//   DATA:        delivered exactly once; a resend of the last seq only ACKed again; other
//                seqs, seqs that aren't numbers, > 65535, or a "resend" before any
//                delivery: ignored; seq wraps 65535 -> 0; SYN starts again at 0
//   timeouts:    SYN_RCVD -> RST, LISTEN; ESTABLISHED -> RST, LISTEN; LAST_ACK -> LISTEN
//                with no RST; nothing 1 us early; any good line starts the timeout again
//   bad lines:   a wrong CRC, no seal, a type > BEAT: counted in ack and in FINACK <bad>
//                (since SYN), never delivered, never answered; the next line still works
//   flow:        lines RX dropped count in ack and in FINACK <dropped> (since SYN)
//   close:       FIN -> FINACK; a lost FINACK (FIN again); ACK -> LISTEN
//   send_data:   only in a session; tx_seq from 0 per SYN; a refused send leaves no gap;
//                too many fields, '\n' in the text, a line too long: refused
//
// Fakes: fakes/main.h (UART_TX_LEVEL), fakes/kernel_port_priorities.hpp (the kernel
// object, kernel_add_operation without the NVIC); UART RX/TX and the app hook below.
// Every test starts from a new link and a new kernel (fresh()).
//
// Build (from tests/):  g++-14 -std=c++23 -I.. -Ifakes -I../../knuth_kernel -O2 -Wall -Wextra
//             -Wconversion test_protocol_link.cpp ../protocol_link.cpp -o test_protocol_link
// Exit status: 0 if every check passed.
#include <algorithm>
#include <array>
#include <cstdint>
#include <deque>
#include <format>
#include <memory>
#include <print>
#include <string>
#include <vector>

#include "kernel_port_priorities.hpp"
#include "main.h"
#include "protocol_link.h"
#include "protocol_link.hpp"
#include "seal.hpp"
#include "uart_rx.h"
#include "uart_tx.h"

extern ProtocolLink proto_link;   // protocol_link.cpp

static int failures = 0;

static void check(const char* name, bool ok) {
    std::println("{}  {}", ok ? "PASS" : "FAIL", name);
    failures += !ok;
}

static constexpr std::uint32_t LEVEL = UART_TX_LEVEL;
static constexpr std::uint32_t TIMEOUT = 4'000'000;   // ProtocolLink::TIMEOUT_US (private)

static std::uint32_t now = 0;

// ---- Fake UART RX: complete lines, '\n' stripped as the real RX does ----

namespace fake_rx {
std::deque<std::string> lines;
bool taken = false;
std::uint32_t dropped = 0;
std::uint32_t refused = 0;   // Done without a Take
}

extern "C" const char* UART_RX_Take(size_t* len) {
    if (fake_rx::taken || fake_rx::lines.empty()) return nullptr;
    fake_rx::taken = true;
    *len = fake_rx::lines.front().size();
    return fake_rx::lines.front().data();
}

extern "C" void UART_RX_Done(void) {
    if (!fake_rx::taken) { ++fake_rx::refused; return; }
    fake_rx::lines.pop_front();
    fake_rx::taken = false;
}

extern "C" uint32_t UART_RX_Dropped(void) { return fake_rx::dropped; }

// ---- Fake UART TX: one buffer, every committed line kept ----

namespace fake_tx {
std::array<char, UART_TX_LINE_SIZE> buf{};
bool begun = false;
int refuse = 0;                  // the next Begins that find no free buffer
std::vector<std::string> sent;   // whole lines, "*XXXX\r\n" included
}

extern "C" char* UART_TX_Begin(void) {
    if (fake_tx::refuse > 0) { --fake_tx::refuse; return nullptr; }
    fake_tx::begun = true;   // a Begin with no Commit: the next Begin gets the same buffer
    return fake_tx::buf.data();
}

extern "C" int UART_TX_Commit(size_t len) {
    if (!fake_tx::begun) return UART_TX_NOT_BEGUN;
    if (len == 0 || len > UART_TX_LINE_SIZE) return UART_TX_BAD_LENGTH;
    fake_tx::begun = false;
    fake_tx::sent.emplace_back(fake_tx::buf.data(), len);
    return UART_TX_OK;
}

// ---- The app: records each delivery; may reply as app.h asks (OK <pi_seq>) ----

struct Delivery { std::uint16_t seq; std::string payload; };
static std::vector<Delivery> delivered;
static bool app_replies = false;
static std::vector<bool> reply_results;

extern "C" void PROTOCOL_LINK_OnData(uint16_t seq, const char* payload, size_t len) {
    delivered.push_back({seq, std::string(payload, len)});
    if (app_replies) {
        const std::uint32_t fields[] = {1, seq};   // KIND 1 = OK, <pi_seq>
        reply_results.push_back(proto_link.send_data(fields));
    }
}

// ---- The level: as run_level in kernel_port.cpp, rung again while posts wait ----

static void run_level() {
    for (int run = 0; run < 100; ++run) {
        if (kernel.has_operations<LEVEL>()) kernel.apply_operations<LEVEL>(now);
        int steps = 0;
        while (kernel.step<LEVEL>(now)) {
            if (++steps > 1000) { check("the level settles (a step loops)", false); return; }
        }
        if (!kernel.has_operations<LEVEL>()) return;
    }
    check("the level settles (posts keep coming)", false);
}

// A new link and kernel, as after a reset: boot runs and sends its RST.
static void fresh(std::uint32_t t0 = 1000) {
    std::destroy_at(&proto_link);
    std::construct_at(&proto_link);
    std::destroy_at(&kernel);
    std::construct_at(&kernel);

    fake_rx::lines.clear();
    fake_rx::taken = false;
    fake_rx::dropped = 0;
    fake_rx::refused = 0;
    fake_tx::begun = false;
    fake_tx::refuse = 0;
    fake_tx::sent.clear();
    delivered.clear();
    app_replies = false;
    reply_results.clear();

    now = t0;
    PROTOCOL_LINK_Init(now);
    run_level();
}

// ---- The Pi side ----

using Lines = std::vector<std::string>;

// body sealed as the Pi sends it, without the '\n' (RX doesn't store it)
static std::string sealed(std::string_view body) {
    std::array<char, 256> buf{};
    std::ranges::copy(body, buf.begin());
    std::string line{seal(buf, body.size())};
    line.pop_back();
    return line;
}

// As the RX interrupt: store the line (or drop it: all lines full), then UART_RX_OnLine
static void pi_queue_line(std::string line) {
    if (fake_rx::lines.size() >= UART_RX_LINES) { ++fake_rx::dropped; return; }
    fake_rx::lines.push_back(std::move(line));
    UART_RX_OnLine();
}

static void pi_queue(std::string_view body) { pi_queue_line(sealed(body)); }

// One line from the Pi, then the level runs
static void pi(std::string_view body) { pi_queue(body); run_level(); }
static void pi_line(std::string line) { pi_queue_line(std::move(line)); run_level(); }

// The bodies the MCU sent since the last call; a line that doesn't unseal shows as such
static Lines mcu() {
    Lines out;
    for (const std::string& line : fake_tx::sent) {
        const std::optional<std::string_view> body =
            line.ends_with("\r\n") ? unseal(line) : std::nullopt;
        out.push_back(body ? std::string(*body) : "BAD SEAL: " + line);
    }
    fake_tx::sent.clear();
    return out;
}

static void expect(const char* name, const Lines& want) {
    const Lines got = mcu();
    check(name, got == want);
    if (got != want) {
        std::print("      sent:");
        for (const std::string& s : got) std::print(" [{}]", s);
        std::println("");
    }
}

// Every Take had its Done, and no line is left in RX
static void rx_clean(const char* name) {
    check(name, fake_rx::refused == 0 && !fake_rx::taken && fake_rx::lines.empty());
}

// fresh(), SYN, ACK: the session is open, 2 lines taken (ack 2)
static void opened(std::uint32_t t0 = 1000) {
    fresh(t0);
    pi("0");
    pi("1");
    mcu();
}

// ---- Tests ----

static void test_handshake() {
    fresh();
    expect("boot: RST", {"6"});

    pi("0");
    expect("LISTEN: SYN -> SYNACK, ack 1 (the SYN), window 4 lines, version 3", {"4 1 4 3"});
    pi("1");
    expect("SYN_RCVD: ACK -> nothing sent", {});
    pi("7");
    expect("ESTABLISHED: BEAT -> BEAT <ack 3>", {"7 3"});
    rx_clean("handshake: every Take had its Done");
}

static void test_no_session() {
    fresh();
    mcu();
    pi("2 0 1");
    expect("LISTEN: DATA -> RST", {"6"});
    pi("3");
    expect("LISTEN: FIN -> RST", {"6"});
    pi("7");
    expect("LISTEN: BEAT -> RST", {"6"});
    pi("1");
    expect("LISTEN: ACK -> ignored", {});
    pi("6");
    expect("LISTEN: an RST from the Pi -> ignored, no RST back", {});
    check("LISTEN: the DATA was not delivered", delivered.empty());
    rx_clean("no session: every Take had its Done");
}

static void test_lost_synack() {
    fresh();
    mcu();
    pi("0");
    expect("SYN -> SYNACK", {"4 1 4 3"});
    pi("0");   // the SYNACK was lost: the Pi sends SYN again
    expect("SYN_RCVD: SYN again -> SYNACK again", {"4 2 4 3"});
    pi("1");
    pi("7");
    expect("then ACK opens the session", {"7 4"});

    fresh();
    mcu();
    fake_tx::refuse = 1;
    pi("0");
    expect("TX full: no SYNACK", {});
    pi("7");
    expect("... and still LISTEN: BEAT -> RST", {"6"});
    pi("0");
    expect("SYN again -> SYNACK", {"4 3 4 3"});
    rx_clean("lost SYNACK: every Take had its Done");
}

static void test_lost_ack() {
    fresh();
    mcu();
    app_replies = true;
    pi("0");
    mcu();
    pi("2 0 1");   // the Pi's ACK was lost; its first DATA follows
    expect("SYN_RCVD: DATA opens the session: the app's reply, then the ACK",
           {"2 0 1 0", "1 0 2"});
    check("... the DATA delivered once", delivered.size() == 1 && delivered[0].payload == "1");
    check("... the app's send_data accepted", reply_results == std::vector<bool>{true});
    pi("7");
    expect("... and ESTABLISHED: BEAT -> BEAT", {"7 3"});
    rx_clean("lost ACK: every Take had its Done");
}

static void test_data_once() {
    opened();
    pi("2 0 1");
    expect("DATA seq 0 -> ACK 0", {"1 0 3"});
    pi("2 0 1");
    expect("DATA seq 0 again (our ACK lost) -> ACK 0 again", {"1 0 4"});
    check("... delivered once", delivered.size() == 1 && delivered[0].seq == 0);

    pi("2 1 5 hello Pi");
    expect("DATA seq 1 -> ACK 1", {"1 1 5"});
    check("... payload after the seq: \"5 hello Pi\"",
          delivered.size() == 2 && delivered[1].payload == "5 hello Pi");

    pi("2 3 1");
    expect("seq 3 while 2 is expected: ignored", {});
    pi("2 x 1");
    expect("seq not a number: ignored", {});
    pi("2 65536 1");
    expect("seq 65536: ignored", {});
    pi("2 -1 1");
    expect("seq -1: ignored", {});
    pi("2 2x 1");
    expect("seq \"2x\": ignored", {});
    pi("2");
    expect("DATA with no seq: ignored", {});
    check("... none of them delivered", delivered.size() == 2);

    pi("2 2");
    expect("seq 2 with an empty payload -> ACK 2", {"1 2 12"});
    check("... delivered, payload empty", delivered.size() == 3 && delivered[2].payload.empty());

    opened();
    pi("2 65535 1");
    expect("a new session: seq 65535 is not a resend, ignored", {});
    check("... not delivered", delivered.empty());
    rx_clean("DATA: every Take had its Done");
}

static void test_seq_wrap() {
    opened();
    int wrong = 0;
    for (std::uint32_t i = 0; i <= 65535; ++i) {
        pi(std::format("2 {} p", i));
        const Lines got = mcu();
        if (got.size() != 1 || !got[0].starts_with(std::format("1 {} ", i))) ++wrong;
    }
    check("seq 0...65535: each ACKed once", wrong == 0);
    check("... and delivered once", delivered.size() == 65536);

    pi("2 65535 again");
    const Lines resend = mcu();
    check("after the wrap: seq 65535 again -> ACK only (rx_expected_ - 1 as uint16_t)",
          resend.size() == 1 && resend[0].starts_with("1 65535 ") && delivered.size() == 65536);
    pi("2 0 new");
    const Lines next = mcu();
    check("... seq 0 -> delivered as new",
          next.size() == 1 && next[0].starts_with("1 0 ") && delivered.size() == 65537
          && delivered.back().payload == "new");
}

static void test_syn_restarts() {
    opened();
    pi("2 0 a");
    pi("2 1 b");
    mcu();
    pi("0");
    expect("ESTABLISHED: SYN -> SYNACK", {"4 5 4 3"});
    pi("1");
    pi("2 0 c");
    expect("... seq starts again at 0: DATA 0 -> ACK 0", {"1 0 7"});
    check("... delivered as new", delivered.size() == 3 && delivered[2].payload == "c");
}

static void test_timeouts() {
    fresh();
    mcu();
    pi("0");
    mcu();
    const std::uint32_t syn_at = now;
    now = syn_at + TIMEOUT - 1;
    run_level();
    expect("SYN_RCVD: 1 us before the timeout -> nothing", {});
    now = syn_at + TIMEOUT;
    run_level();
    expect("SYN_RCVD: timeout -> RST", {"6"});
    pi("7");
    expect("... then LISTEN: BEAT -> RST", {"6"});

    opened();
    const std::uint32_t open_at = now;
    now = open_at + 3'000'000;
    pi("7");
    expect("ESTABLISHED: BEAT at 3 s -> BEAT", {"7 3"});
    const std::uint32_t beat_at = now;
    now = open_at + TIMEOUT;
    run_level();
    expect("... 4 s after the ACK, 1 s after the BEAT -> nothing (the BEAT restarted it)", {});
    now = beat_at + TIMEOUT - 1;
    run_level();
    expect("... 1 us before the timeout -> nothing", {});
    now = beat_at + TIMEOUT;
    run_level();
    expect("ESTABLISHED: timeout -> RST", {"6"});
    pi("2 0 1");
    expect("... then LISTEN: DATA -> RST", {"6"});

    opened();
    pi("3");
    mcu();
    now += TIMEOUT;
    run_level();
    expect("LAST_ACK: timeout -> no RST", {});
    pi("7");
    expect("... then LISTEN: BEAT -> RST", {"6"});

    // Across the 32-bit wrap of the clock
    opened(0xFFFF'FFFFu - 1'000'000);
    now += TIMEOUT - 1;
    run_level();
    expect("across the clock wrap: 1 us before the timeout -> nothing", {});
    now += 1;
    run_level();
    expect("across the clock wrap: timeout -> RST", {"6"});
    rx_clean("timeouts: every Take had its Done");
}

static void test_bad_lines() {
    fresh();
    mcu();
    std::string before = sealed("7");
    before[0] = '3';   // body "3" with the CRC of "7"
    pi_line(before);
    expect("LISTEN: a wrong CRC -> nothing, not even RST", {});

    pi("0");
    expect("SYN -> SYNACK: ack counts the bad line", {"4 2 4 3"});
    pi("1");

    std::string bad = sealed("2 0 1");
    bad[4] = '2';      // body "2 0 2" with the CRC of "2 0 1"
    pi_line(bad);
    expect("ESTABLISHED: DATA with a wrong CRC -> no ACK", {});
    pi_line("2 0 1\r");
    expect("DATA with no seal -> no ACK", {});
    pi("8 0 1");
    expect("type 8 (> BEAT) -> nothing", {});
    pi("x");
    expect("type not a number -> nothing", {});
    check("... none delivered", delivered.empty());

    pi("2 0 1");
    expect("the next good DATA -> ACK", {"1 0 8"});
    check("... delivered", delivered.size() == 1);

    pi("3");
    expect("FIN -> FINACK <ack> <dropped 0> <bad 4>: the bad line before SYN not counted",
           {"5 9 0 4"});
    rx_clean("bad lines: every Take had its Done");
}

static void test_flow() {
    opened();
    for (int i = 0; i < 5; ++i) pi_queue("7");   // 4 lines fit; the 5th is dropped
    run_level();
    expect("5 BEATs into 4 lines: 4 answered, ack counts the dropped one",
           {"7 4", "7 5", "7 6", "7 7"});
    pi("3");
    expect("FIN -> FINACK <dropped 1>", {"5 8 1 0"});

    fresh();
    mcu();
    fake_rx::dropped = 3;   // before SYN
    pi("0");
    expect("SYN -> SYNACK: ack counts the 3 dropped before it", {"4 4 4 3"});
    pi("1");
    pi("3");
    expect("FIN -> FINACK <dropped 0>: only since SYN", {"5 6 0 0"});
    rx_clean("flow: every Take had its Done");
}

static void test_close() {
    opened();
    pi("3");
    expect("ESTABLISHED: FIN -> FINACK", {"5 3 0 0"});
    pi("3");   // the FINACK was lost
    expect("LAST_ACK: FIN again -> FINACK again", {"5 4 0 0"});
    pi("7");
    expect("LAST_ACK: BEAT -> ignored", {});
    pi("1");
    expect("LAST_ACK: ACK -> nothing sent", {});
    pi("7");
    expect("... then LISTEN: BEAT -> RST", {"6"});

    opened();
    fake_tx::refuse = 1;
    pi("3");
    expect("FIN with TX full: no FINACK", {});
    pi("7");
    expect("... still ESTABLISHED: BEAT -> BEAT", {"7 4"});
    rx_clean("close: every Take had its Done");
}

static void test_send_data() {
    const std::uint32_t ok[] = {1, 0};
    fresh();
    mcu();
    check("send_data in LISTEN -> false", !proto_link.send_data(ok));
    pi("0");
    mcu();
    check("send_data in SYN_RCVD -> false", !proto_link.send_data(ok));
    pi("1");
    expect("... nothing sent", {});

    const std::uint32_t text_kind[] = {4};
    check("ESTABLISHED: send_data -> true", proto_link.send_data(ok));
    check("... with text -> true", proto_link.send_data(text_kind, "hello"));
    expect("... numbered from 0", {"2 0 1 0", "2 1 4 hello"});

    fake_tx::refuse = 1;
    check("TX full -> false", !proto_link.send_data(text_kind, "lost"));
    check("'\\n' in the text -> false", !proto_link.send_data(text_kind, "a\nb"));
    const std::array<std::uint32_t, ProtocolLink::MAX_DATA_FIELDS + 1> many{};
    check("MAX_DATA_FIELDS + 1 fields -> false", !proto_link.send_data(many));
    const std::string long_text(UART_TX_LINE_SIZE, 'a');
    check("a line too long -> false", !proto_link.send_data(text_kind, long_text));
    const std::array<std::uint32_t, ProtocolLink::MAX_DATA_FIELDS> most{};
    check("MAX_DATA_FIELDS fields -> true", proto_link.send_data(most));
    check("... the next -> true", proto_link.send_data(text_kind, "next"));
    expect("refused sends leave no gap: seq 2, then 3",
           {"2 2 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0", "2 3 4 next"});

    pi("0");
    pi("1");
    mcu();
    check("after a new SYN -> true", proto_link.send_data(text_kind, "x"));
    expect("... seq starts again at 0", {"2 0 4 x"});
}

int main() {
    test_handshake();
    test_no_session();
    test_lost_synack();
    test_lost_ack();
    test_data_once();
    test_seq_wrap();
    test_syn_restarts();
    test_timeouts();
    test_bad_lines();
    test_flow();
    test_close();
    test_send_data();

    std::println("{}", failures == 0 ? "ALL PASS" : std::format("{} FAILED", failures));
    return failures == 0 ? 0 : 1;
}
