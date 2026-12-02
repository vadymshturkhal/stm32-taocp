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
 * Without KERNEL_HOT_CCM, KERNEL_HOT stays empty and the code stays in flash. A stats
 * build (KNUTH_KERNEL_STATS) stays in flash too, whatever the build system defines: it
 * counts, the counts don't depend on where the code runs, and the counters would nearly
 * fill the 10 KB. KNUTH_KERNEL_STATS is defined for the whole program (wait_list.hpp
 * relies on that), so this header sees it.
 */
#pragma once

#if defined(KERNEL_HOT_CCM) && !defined(KNUTH_KERNEL_STATS)
#define KERNEL_HOT [[gnu::section(".ccmram")]]
#endif
