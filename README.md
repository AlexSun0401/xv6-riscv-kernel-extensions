# xv6 RISC-V Kernel Extensions

An interrupt-driven clock, copy-on-write process memory, and FAT32 file access for the 64-bit RISC-V version of xv6. This project builds on the University of Toronto ECE344 kernel and runs on QEMU's `virt` machine.

## Inside the kernel

| Extension | How it works | Source |
| --- | --- | --- |
| Real-time clock | Up to 16 processes share one Goldfish hardware alarm. The driver arms the earliest deadline, sleeps the callers, and rechecks each deadline after an interrupt. A new request with an earlier deadline reprograms the alarm. | [Driver](kernel/rtc.c) · [Device interface](kernel/rtc.h) · [Interrupt dispatch](kernel/trap.c) |
| Copy-on-write `fork` | Parent and child initially share physical pages. A write to a shared, previously writable page creates a private copy. If just one reference remains, the kernel restores write permission in place. Kernel writes into user buffers follow the same rule. | [Virtual memory](kernel/vm.c) · [Physical-page reference counts](kernel/kalloc.c) |
| FAT32 file access | A second virtual disk is accessible at `/fat`. The kernel follows cluster chains for reads, grows them on writes, and frees clusters on truncation or deletion. Files and directories use short 8.3 names. | [FAT32 operations](kernel/fat.c) · [Disk image builder](mkfs/mkfat.c) |

## Boot and try it

The host needs GNU Make, native GCC, RISC-V GCC and binutils, Perl, `bc`, and `qemu-system-riscv64` 7.2 or later. The [Makefile](Makefile) detects common cross-compiler prefixes, including `riscv64-unknown-elf-` and `riscv64-linux-gnu-`. Run this from the repository root.

```sh
make qemu
```

Enter these commands at the xv6 shell prompt.

```sh
date
rtcsleep 300
rtcstat
echo hello > /fat/DEMO.TXT
cat /fat/DEMO.TXT
```

`date` reads a 64-bit timestamp from `/dev/rtc` and prints UTC. `rtcsleep 300` requests a deadline 300 ms ahead and reports how many microseconds late it resumed. `rtcstat` shows interrupts handled, alarm register writes, completed waits, and callers still waiting. The last two commands write and read back `hello` on the second disk.

## Run the tests

A clean build with RISC-V GCC 14.2.0 booted on QEMU 10.0.13 with three virtual CPUs and 128 MiB of RAM. All 37 extension cases and the quick xv6 regression suite passed. In the RTC test, eight processes waiting for the same deadline shared **one alarm interrupt**. In a separate persistence check, a file written to `/fat` survived a full QEMU restart and the host checker reported `fat.img: clean` after cleanup.

Run each command at the xv6 prompt. Run `lab6test` without other processes waiting on the RTC.

| Guest command | What it checks |
| --- | --- |
| [`lab6test`](user/lab6test.c) | Eight RTC scenarios cover concurrent reads, rejected requests, single and overlapping deadlines, alarm rescheduling, and cancellation with a full waiter table. |
| [`cowtest`](user/cowtest.c) | Eleven cases exercise memory pressure, write isolation, shared pages, kernel writes to user buffers, and page reclamation. |
| [`fattest`](user/fattest.c) | Eighteen cases exercise fragmented reads, directory traversal, concurrent access, and creating, growing, truncating, or deleting files. |
| [`usertests -q`](user/usertests.c) | The short xv6 regression suite. |

After exiting QEMU with **Ctrl+A**, then **X**, run `python3 fatcheck.py fat.img` on the host. The [image checker](fatcheck.py) compares the FAT copies and inspects cluster ownership, chain lengths, and directory entries.

**RTC timing limits.** Deadlines have nanosecond units. Actual wakeup latency depends on QEMU and the scheduler. A cancellation arriving just before a waiter enters sleep can delay cleanup until the next wakeup.

## Credits

Mingju Sun and Zeming Dai jointly designed, implemented, debugged, and tested the RTC extension. They used ChatGPT during implementation, debugging, and review. Mingju Sun implemented the copy-on-write extension in an earlier ECE344 lab. The FAT32 implementation comes from the Lab 5 submission.

The project starts from the course-provided version of MIT's xv6 teaching operating system. [Upstream xv6](https://github.com/mit-pdos/xv6-riscv) · [Original acknowledgments](user/README) · [xv6 license](LICENSE)
