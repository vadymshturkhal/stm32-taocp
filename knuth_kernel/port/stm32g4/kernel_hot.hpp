/*
 * kernel_hot.hpp - where the stm32g4 port puts the kernel's hot path (KERNEL_HOT).
 *
 * With KERNEL_HOT_CCM defined by the build, the marked functions (the levels' handlers,
 * the steps) go into .ccmram: the 10 KB CCM SRAM at 0x10000000, on the core's I-bus.
 * There they run with zero wait states, don't share the system bus with the DMA, and
 * don't move with the code around them in flash, so their cycles stop depending on the
 * layout. The build's linker script must place .ccmram in CCM SRAM with its load address
 * in flash, and the program must copy it before the first marked function runs: both
 * board builds (Elevator-Primes, firmware/kernel_elevator) do it in the first lines of
 * main().
 *
 * Without KERNEL_HOT_CCM, KERNEL_HOT stays empty and the code stays in flash. The stats
 * builds (KNUTH_KERNEL_STATS) leave it out on purpose: they count, and the counts don't
 * depend on where the code runs, while the counters would nearly fill the 10 KB.
 */
#pragma once

#ifdef KERNEL_HOT_CCM
#define KERNEL_HOT [[gnu::section(".ccmram")]]
#endif
