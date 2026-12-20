# Pi ↔ MCU protocol

[![Pi-MCU protocol](https://github.com/vadymshturkhal/stm32-taocp/actions/workflows/pi-mcu-protocol.yml/badge.svg)](https://github.com/vadymshturkhal/stm32-taocp/actions/workflows/pi-mcu-protocol.yml)

The protocol between the Raspberry Pi (Python) and the STM32 Nucleo-G431RB
(C++), written step by step. On the MCU, steps 1–9 are written and tested on the
PC ([`tests/test_protocol_link.cpp`](tests/test_protocol_link.cpp)): the CRC,
sealed lines, a circle of line buffers in each direction, and the session
(handshake, DATA, close, heartbeat, timeout, window). Next: the Pi side, then
both together on the board.

```
Pi (Python)                              MCU (C++)

seal(body)   ── UART ──►  RX interrupt → circle of lines (UartRx) → wake the link
                                                                          │
                          ProtocolLink, one node on kernel level 15:      ▼
                            unseal → the state's step → the app (PROTOCOL_LINK_OnData)
                                                                          │ ACKs, replies
unseal(line) ◄─ UART ──   DMA ← circle of lines (UartTx) ← seal in place ─┘
```

## Language and tools

| What                      | Version                                          |
|---------------------------|--------------------------------------------------|
| C++ standard              | **C++23** on the PC (`-std=c++23`); **C++20** in the board builds (`-std=c++20`, CubeIDE's `-std=gnu++20`) |
| PC compiler               | `g++-14` (GCC 14.3)                              |
| MCU compiler              | `arm-none-eabi-g++` 14.3.1 (GNU Tools for STM32, in STM32CubeIDE) |
| Python                    | 3.10 or newer (uses `str \| None`)               |

Why C++23 and GCC 14:

- `std::span` (C++20) and `std::string_view` pass a pointer and a length as one
  object, with no copy.
- `seal.hpp` needs only C++20 (`unseal` checks the body with `find_first_of`, not
  C++23's `contains`), so the board builds it with `-std=gnu++20`: it seals and
  unseals every line of the link.
- `<print>` (`std::println`) is used by the PC tests and needs GCC 14. It stays
  out of the firmware because it adds tens of KB of flash.

Rules for code that runs on the MCU:

- no heap: no `new`, `std::vector`, `std::string`
- no exceptions, no RTTI: build with `-fno-exceptions -fno-rtti`
- every function is `noexcept`; sizes are template parameters or `constexpr`
- no `<iostream>` or `<print>`

Recommended flags for PC test builds:

```
g++-14 -std=c++23 -Wall -Wextra -Wconversion -Werror=return-type -D_GLIBCXX_ASSERTIONS
```

`-Werror=return-type` turns a missing `return` into an error.
`-D_GLIBCXX_ASSERTIONS` makes `std::array`, `std::span` and `std::string_view`
check every `[]` index. It is a debugging flag only, so don't use it on the MCU.

## Files

| File                    | What it is                                                     |
|-------------------------|----------------------------------------------------------------|
| `crc16.py`              | CRC-16 in Python (the Pi)                                      |
| `crc16.h` / `crc16.c`   | CRC-16 in C (the first version)                                |
| `crc16.hpp`             | CRC-16 in C++, `constexpr`, plus `crc_to_hex()`                 |
| `line.py`               | `seal()` / `unseal()` in Python                                |
| `seal.hpp`              | `seal()` / `unseal()` in C++                                   |
| `ring_buffer.hpp`       | `RingBuffer<M>`: lock-free byte queue, one writer and one reader (the first RX/TX path; PC tests only, the board uses the circles below) |
| `line_reader.hpp`       | `LineReader<N>`: received bytes → complete lines (PC tests only, like `RingBuffer`) |
| `uart_tx.h` / `uart_tx.cpp` | the board's transmit: `UartTx<N>`, lines on a circle of buffers, each sent whole by DMA |
| `uart_rx.h` / `uart_rx.cpp` | the board's receive: `UartRx<N>`, one interrupt per byte, into a circle of whole lines |
| `uart_link.h` / `uart_link.cpp` | what both directions share: the UART's interrupt handler, `HAL_UART_ErrorCallback`, and `UART_LINK_Init` (both interrupts at one priority) |
| `protocol_link.hpp` / `protocol_link.cpp` | the link on the kernel: one node on level 15 whose step is its state (LISTEN, SYN_RCVD, ESTABLISHED, LAST_ACK); `send_data` for the app |
| `protocol_link.h`       | the link for C: `PROTOCOL_LINK_Init`, and the app's hook `PROTOCOL_LINK_OnData` (weak, empty by default) |
| [`../knuth_kernel/wait_list.hpp`](../knuth_kernel/wait_list.hpp) | the timers: the Knuth kernel's `WaitList` (not in this folder, see [Timers](#timers-the-knuth-kernels-waitlist)) |
| `tests/`                | the tests, see [Running the tests](#running-the-tests)        |

## Wire format

Every message is one line of ASCII text, the same in both directions:

```
<body>*XXXX\r\n
 │      │   └─ end of line: '\n' ends it, '\r' is optional on receive
 │      └──── crc16(body) as 4 uppercase hex digits
 └─────────── ASCII text; may contain '*', never '\r' or '\n'
```

Example: `2 0 5 hello*EBDC\r\n`.

Python and C++ accept exactly the same lines. This was checked on 4609 lines,
including every possible single-byte change of a sealed line.

## 1. CRC-16

Every line carries a CRC, so the receiver can tell a line damaged on the UART
(a flipped bit, a lost byte) from a good one, and drop it instead of acting on
it.

### Parameters

| Parameter     | Value                         |
|---------------|-------------------------------|
| Name          | CRC-16/CCITT-FALSE            |
| Width         | 16 bits                       |
| Polynomial    | `0x1021` (x¹⁶ + x¹² + x⁵ + 1) |
| Initial value | `0xFFFF`                      |
| Bit order     | MSB first, no reflection      |
| Final XOR     | none                          |
| Check value   | `"123456789"` → `0x29B1`      |

Any implementation with these parameters matches ours. In Python, the built-in
one is `binascii.crc_hqx(data, 0xFFFF)`.

### Algorithm

1. Start with `crc = 0xFFFF`.
2. For each byte, XOR it into the top 8 bits of `crc`.
3. Repeat 8 times: remember the top bit, shift `crc` left by 1, and if the top
   bit was 1, XOR in `0x1021`. Keep `crc` 16 bits wide.
4. After the last byte, `crc` is the result.

### C++ interface (`crc16.hpp`)

```cpp
constexpr std::uint16_t crc16_update(std::uint16_t crc, std::uint8_t byte) noexcept;  // one byte
constexpr std::uint16_t crc16(std::span<const std::uint8_t> data) noexcept;          // raw bytes
constexpr std::uint16_t crc16(std::string_view text) noexcept;                       // text
constexpr std::array<char, 4> crc_to_hex(std::uint16_t crc) noexcept;                // 0xEBDC -> "EBDC"
```

Everything is `constexpr`, so `static_assert(crc16("123456789") == 0x29B1)` is
checked while compiling. The text overload casts each `char` with
`static_cast<std::uint8_t>`, because `reinterpret_cast` is not allowed at
compile time.

### What it detects

- every 1-bit and 2-bit error
- every odd number of flipped bits
- every burst of errors up to 16 bits long

It is not security: anyone can compute a matching CRC for a changed line.

### Test values

| Input           | CRC    |
|-----------------|--------|
| `""` (empty)    | `FFFF` |
| `"A"`           | `B915` |
| `"123456789"`   | `29B1` |
| `"0"`           | `D7A3` |
| `"2 0 5 hello"` | `EBDC` |

## 2. RingBuffer (`ring_buffer.hpp`)

`RingBuffer<M>` is a byte queue with **one writer and one reader** and no lock.
It is used twice on the MCU:

| Ring | Writer (owns `REAR`)              | Reader (owns `FRONT`)                       |
|------|-----------------------------------|---------------------------------------------|
| RX   | UART receive interrupt: `push(byte)` | main loop: `pop(byte)`, `clear_buffer()` |
| TX   | main loop: `push(span)`           | the DMA side: `waiting()` + `free_bytes(n)` |

```cpp
template <std::size_t M>            // M slots, a power of two; holds up to M bytes
class RingBuffer {
    bool push(std::uint8_t byte) noexcept;                        // writer
    bool push(std::span<const std::uint8_t> data) noexcept;       // writer: all or nothing
    bool pop(std::uint8_t& byte) noexcept;                        // reader
    std::span<const std::uint8_t> waiting() const noexcept;       // reader: next contiguous block
    [[nodiscard]] bool free_bytes(std::size_t n) noexcept;        // reader: n bytes done
    void clear_buffer() noexcept;                                 // reader: FRONT = REAR
    std::size_t size() const noexcept;                            // bytes waiting (a snapshot)
    std::size_t dropped() const noexcept;                         // bytes refused because full
};
```

How it works:

- **The indices are free-running.** They only count up, and the array is
  indexed with `i & (M - 1)`. `REAR - FRONT` is the number of bytes waiting, so
  all M cells are usable, and unsigned wrap-around keeps it correct. This is why
  M must be a power of two.
- **Each index has exactly one writer.** Each side reads its own index
  `relaxed`, reads the other side's index with `acquire`, touches the data, and
  then publishes its own index with `release`. The data is therefore always
  written before the index that makes it visible.
- **`waiting()` + `free_bytes()` is a pop without a copy.** The DMA sends
  straight from the buffer, and the space is freed only after it has been sent.
  If the data wraps around the end, `waiting()` returns the part up to the end
  first.
- **Compile-time checks:** `M >= 1`, M is a power of two, and
  `std::atomic<std::size_t>` is lock-free. A lock inside an interrupt could
  deadlock.

Cost on the Cortex-M4 (`-O2`): `RingBuffer<512>` with `push`/`pop` takes 108 B
of flash and 524 B of RAM.

## 3. Sealed lines

### Python (`line.py`)

```python
seal(body: str) -> bytes            # b"<body>*XXXX\r\n"; ValueError for \r, \n or non-ASCII
unseal(line: bytes) -> str | None   # the body, or None if the line is damaged
```

### C++ (`seal.hpp`)

```cpp
inline constexpr std::size_t CRC_SIZE      = 4;                  // XXXX
inline constexpr std::size_t STAR_CRC_SIZE = CRC_SIZE + 1;       // *XXXX
inline constexpr std::size_t SEAL_SIZE     = STAR_CRC_SIZE + 2;  // *XXXX\r\n

// The body is already at the start of buf; append "*XXXX\r\n" after it, in place.
// Returns the whole line, or an empty view if the body is invalid or buf is too small.
[[nodiscard]] constexpr std::string_view seal(std::span<char> buf, std::size_t len) noexcept;

// The body of a sealed line, or std::nullopt if the line is damaged.
// The body points into line's buffer: it is valid only while that buffer is unchanged.
[[nodiscard]] constexpr std::optional<std::string_view> unseal(std::string_view line) noexcept;
```

- **`seal` works in place:** the caller builds the body in the transmit buffer,
  and `seal` only adds 7 bytes. Nothing is copied.
- **`unseal` returns a view:** the body is not copied either.

`unseal` rejects a line when any of these holds:

1. after removing `\n` and then `\r`, it is shorter than 5 bytes, or the
   character 5 from the end is not `*`;
2. the body contains `\r` or `\n`;
3. the 4 characters after `*` are not exactly `crc_to_hex(crc16(body))`
   (uppercase only);
4. the body contains a byte above 127.

### LineReader (`line_reader.hpp`)

It turns the stream of received bytes into complete lines. It sits between the
RX `RingBuffer` and `unseal`:

```cpp
template <std::size_t N>            // the longest line accepted, without "\r\n"
class LineReader {
    bool feed(std::uint8_t byte) noexcept;          // true exactly when this byte completed a line
    std::string_view line() const noexcept;         // that line; valid until the next feed()
    std::size_t dropped() const noexcept;           // lines dropped for being longer than N
    static constexpr std::size_t capacity() noexcept;  // N
};
```

- **This is where bytes become text:** `static_cast<char>(byte)`.
- **Line endings:** `\n` ends a line, `\r` is skipped, and empty lines are
  ignored.
- **Too-long lines:** a line longer than N is dropped, and everything up to the
  next `\n` is ignored, so the reader resynchronises exactly at the next real
  line.

The main loop on the MCU:

```cpp
std::uint8_t byte;
while (rx.pop(byte)) {
    if (reader.feed(byte)) {
        if (auto body = unseal(reader.line())) handle(*body);
        else ++bad_lines;
    }
}
```

## The UART on the board: who calls RX and TX

`uart_tx.cpp` and `uart_rx.cpp` each keep a
[circle of buffers](../knuth_kernel#circleofbuffers-circle_of_buffershpp) of whole lines.
TX lines go out by DMA; RX lines are filled by the receive interrupt. A circle is correct
only while each of its sides stays on one priority level
([Across priority levels](../knuth_kernel/README.md#across-priority-levels)). Every
caller, by where it runs:

| Where it runs | TX producer (`Begin`/`Commit`) | TX consumer (`start`, completion) | RX producer (`on_byte`, `on_error`) | RX consumer (`Take`/`Done`) | Other |
|---|---|---|---|---|---|
| `main` (thread mode, before and after the kernel starts) | — | — | — | — | `UART_TX_Init`, `UART_RX_Init`, then `UART_LINK_Init` (the interrupts on, last); reads the counters (`UART_TX_Timeouts`, `UART_TX_Dropped`: atomics) |
| Level 14 (the elevator) | — | — | — | — | — |
| Level 15 (PendSV) | the trace drain (TRACE builds); `ProtocolLink::send` | `start()` from `Commit`; the TX timeout, with interrupts masked | — | `ProtocolLink` (`next_message`; `UART_RX_Done` after each message) | `UART_TX_OnLineDone`, from the timeout |
| `UART_LINK_PRIORITY` (0): the UART interrupt | — | transmit complete → `on_complete` → `start()` | every byte; the receiver's errors | — | `UART_TX_OnLineDone` wakes the drain; `UART_RX_OnLine` wakes the link |
| `UART_LINK_PRIORITY` (0): the TX DMA interrupt | — | a DMA error → `on_error` | `on_error`, if `ErrorCode` still holds a receiver error | — | `UART_TX_OnLineDone` |

Level 14 never touches either circle. The elevator writes only the trace's own circle,
and the drain on level 15 copies the trace into the TX.

Each side, one level:
- **TX producer:** level 15 only. The drain and the link share it safely, because a
  level runs one step at a time.
- **TX consumer:** three places (level 15, the UART interrupt, the DMA interrupt). It is
  safe because of the argument in `UartTx::start`: whoever sets `DEVICE_BUFFER` owns the
  consumer side until the line completes, and the timeout masks interrupts.
- **RX producer:** two interrupts, both at `UART_LINK_PRIORITY`, set in one place
  (`UART_LINK_Init`). Neither preempts the other, so they count as one level.
- **RX consumer:** one reader on level 15, the link.

Everything that crosses levels goes through the kernel's wake, never through a circle:
- **A TX line is done → the drain:** `UART_TX_OnLineDone` → `kernel_wake<15>(drain_node)`.
- **An RX line is complete → the link:** `UART_RX_OnLine` → a wake posted to the link,
  which is its own node (`kernel_add_operation<UART_TX_LEVEL>(*this, Operation::wake())`).

## Timers: the Knuth kernel's WaitList

Every timeout and periodic job of the protocol (the handshake timeout in step 4,
the close timeout in step 6, the heartbeat in step 7, the peer-silence timeout in
step 8) is a node in the WAIT list of the [Knuth kernel](../knuth_kernel), not a
timestamp checked by hand. The list is the elevator's WAIT list from TAOCP §2.2.5
(`hold`, `holdc`, `immed`, `sortin`), running on real time:

- a node holds its time (`NEXTTIME`) and its step (`NEXTINST`); the list is kept
  sorted, so the next deadline is always the first node;
- entering a state holds that state's timer, leaving it removes it, so a timer
  of an old state can never fire in a new one;
- times are compared wrap-safe (`static_cast<std::int32_t>(a - b) < 0`), so
  the 32-bit millisecond counter can wrap round every 49.7 days.

The list lives in `knuth_kernel/` and is tested there
([`knuth_kernel/tests/test_wait_list.cpp`](../knuth_kernel/tests/test_wait_list.cpp),
with its own CI workflow). Code here that uses it builds with
`-I../../knuth_kernel` (from `tests/`).

## Running the tests

The tests are in `tests/`. Run these commands from that folder. `-I..` lets the
C++ tests find the headers one folder up; the Python test adds that folder to
its import path itself.

```
cd tests

python3 test_crc16.py; echo $?

g++-14 -std=c++23 -I.. -Wall -Wextra -Wconversion test_crc16.cpp -o test_crc16_cpp && ./test_crc16_cpp; echo $?

g++-14 -std=c++23 -I.. -O2 -Wall -Wextra -Wconversion -pthread test_ring_buffer.cpp -o test_ring_buffer && ./test_ring_buffer; echo $?

g++-14 -std=c++23 -I.. -Wall -Wextra -Wconversion -D_GLIBCXX_ASSERTIONS test_line_reader.cpp -o test_line_reader && ./test_line_reader; echo $?

g++-14 -std=c++23 -I.. -O2 -Wall -Wextra -Wconversion -pthread test_pipeline.cpp -o test_pipeline && ./test_pipeline; echo $?

g++-14 -std=c++23 -I.. -Ifakes -I../../knuth_kernel -O2 -Wall -Wextra -Wconversion test_protocol_link.cpp ../protocol_link.cpp -o test_protocol_link && ./test_protocol_link; echo $?

```

Each one exits with 0 when every test passes.

| Test                   | What it checks                                                       |
|------------------------|----------------------------------------------------------------------|
| `test_crc16.py`        | the 5 values above, plus 1000 random inputs compared with `binascii` |
| `test_crc16.cpp`       | the 5 values with `static_assert` (while compiling) and at run time   |
| `test_ring_buffer.cpp` | `RingBuffer`: empty and full, drops, order, wrap-around, `push(span)` all or nothing, `waiting()` + `free_bytes()` on wrapped data, `clear_buffer()`; on 2 threads, 20 million bytes with `push`/`pop` and 7 million with `push(span)`/`waiting`/`free_bytes` |
| `test_line_reader.cpp` | `LineReader`: line endings, empty lines, exactly N characters, too-long lines and resynchronisation, lines split across calls, bursts |
| `test_pipeline.cpp`    | `seal` + `RingBuffer` + `LineReader` + `unseal` together: the RX and TX paths, a damaged line, a too-long line; on 2 threads, 200 000 lines each way |
| `test_protocol_link.cpp` | `ProtocolLink` on the real kernel, with fake UART RX/TX and port (`fakes/`): the handshake, RST outside a session, a lost SYNACK or ACK, DATA delivered exactly once (resends, bad seqs, the 65535 -> 0 wrap), the three timeouts (also across the clock wrap), bad lines, dropped lines in ack and FINACK, the close, `send_data` |

Sanitizers catch bugs that a passing test can hide. Use them for PC test builds
only, never on the MCU:

- `-fsanitize=address,undefined` finds out-of-bounds accesses, use of freed or
  out-of-scope memory, and undefined behaviour such as signed overflow.
- `-fsanitize=thread` finds data races. Use it for any test that runs a writer
  and a reader on two threads (the `RingBuffer` case). It can't be combined
  with `address`, so build it separately.

## Next steps

Steps 1–9 are done on the MCU side and pass
[`tests/test_protocol_link.cpp`](tests/test_protocol_link.cpp). What's left:

1. **The Pi side** (Python), the same session from the other end:
   - `open()`: SYN, again if no SYNACK comes, check the version (3), then ACK;
   - DATA, stop-and-wait: resend the same `<seq>` until its ACK; give up → SYN;
   - BEAT every second while open (the heartbeat is the Pi's timer: the MCU only
     answers), and drop the session after 4 s with nothing from the MCU;
   - the window: keep `lines sent − ack ≤ window` (lines, from the SYNACK);
   - close: FIN → FINACK → ACK.
2. **The board:** the Pi script against Kernel-Elevator-Protocol over the ST-LINK
   serial port, the trace off first; a lost ACK, a lost SYNACK and a Pi restart.
3. **The app:** the real `PROTOCOL_LINK_OnData` (PING, STATUS, TEXT), replying
   through `send_data`. The elevator's events need a hand-off from level 14 to
   level 15 first: TX's producers must share one level.
4. **The Pi itself:** USART1 wired to the Pi's GPIO instead of the ST-LINK port.
