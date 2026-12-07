// Interface of the real-time clock device /dev/rtc, shared by the
// kernel driver (rtc.c) and by user programs.
//
// read(fd, &ns, 8) gives the time as one uint64: nanoseconds since
// 1970-01-01 00:00:00 UTC.  The two ioctl commands are below.

// ioctl commands
#define RTC_WAIT_UNTIL 1 // arg: uint64 *deadline, in ns since 1970 UTC
#define RTC_GET_STAT   2 // arg: struct rtcstat *

// how many processes can wait for an alarm at once
#define NRTCWAIT 16

// the latest deadline RTC_WAIT_UNTIL accepts: 2^62 ns, in the year 2116
#define RTC_MAX_DEADLINE (1UL << 62)

struct rtcstat {
  uint64 nintr;    // alarm interrupts handled
  uint64 nprogram; // times the alarm register was written
  uint64 nwait;    // RTC_WAIT_UNTIL calls that returned 0
  uint64 nwaiting; // waiters in the table right now
};
