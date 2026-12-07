// Goldfish RTC driver: UTC nanoseconds since 1970.
// One hardware alarm serves the earliest future deadline in the waiter table.

#include "types.h"
#include "param.h"
#include "memlayout.h"
#include "riscv.h"
#include "spinlock.h"
#include "sleeplock.h"
#include "fs.h"
#include "file.h"
#include "proc.h"
#include "defs.h"
#include "rtc.h"

// Device register offsets from RTC0.
#define RTC_TIME_LOW        0x00 // read: low half of the time; latches the high
#define RTC_TIME_HIGH       0x04 // read: the latched high half
#define RTC_ALARM_LOW       0x08 // write: low half of the alarm; arms it
#define RTC_ALARM_HIGH      0x0c // write: high half of the alarm
#define RTC_IRQ_ENABLED     0x10 // enable or disable alarm interrupts
#define RTC_CLEAR_ALARM     0x14 // cancel the current alarm
#define RTC_CLEAR_INTERRUPT 0x1c // clear the interrupt signal

// Volatile MMIO prevents register accesses from being optimized away.
#define REG(off) (*(volatile uint32 *)(RTC0 + (off)))

struct {
  struct spinlock lock; // protects the shared RTC data and device registers

  struct {
    int used;        // whether this waiter slot is occupied
    uint64 deadline; // the time the process is waiting until
  } waiter[NRTCWAIT];

  // nwaiting is computed on demand; other statistics are cumulative.
  struct rtcstat stat;
} rtc;

// Debug state for detecting backward hardware timestamps.
static uint64 last_hw_time = 0;
static int hw_time_initialized = 0;

// Caller must hold rtc.lock to serialize the 64-bit timestamp read.
static uint64
rtcnow(void)
{
  // Read LOW first to latch HIGH.
  uint64 lo = REG(RTC_TIME_LOW);

  uint64 hi = REG(RTC_TIME_HIGH);

  return (hi << 32) | lo;
}

// Caller holds rtc.lock; program only the earliest future deadline.
static void
rtcprogram(void)
{
  uint64 now = rtcnow();
  uint64 next = 0; // earliest future deadline found so far
  int found = 0, due = 0;

  // found: future deadline exists; due: expired waiter exists.

  for (int i = 0; i < NRTCWAIT; i++) {

    if (!rtc.waiter[i].used)
      continue;

    // Exclude expired deadlines to avoid repeated immediate interrupts.
    if (rtc.waiter[i].deadline <= now) {
      due = 1;
      continue;
    }

    if (!found || rtc.waiter[i].deadline < next) {
      next = rtc.waiter[i].deadline;
      found = 1;
    }
  }

  // Wake due waiters before changing the alarm, which may clear a pending interrupt.
  if (due)
    wakeup(&rtc);

  // Disable and clear the alarm if no future deadline remains.
  if (!found) {
    REG(RTC_IRQ_ENABLED) = 0;
    REG(RTC_CLEAR_ALARM) = 1;
    REG(RTC_CLEAR_INTERRUPT) = 1;
    return;
  }

  // Write HIGH first; writing LOW arms the alarm.
  REG(RTC_ALARM_HIGH) = next >> 32;

  REG(RTC_ALARM_LOW) = (uint32)next;

  REG(RTC_IRQ_ENABLED) = 1;
  rtc.stat.nprogram++;
}

// Return 0 on completion, -1 if full or killed.
static int
rtcwait(uint64 deadline)
{
  struct proc *p = myproc();
  int i;

  acquire(&rtc.lock);

  // Past deadlines need no slot or interrupt.
  if (rtcnow() >= deadline) {
    rtc.stat.nwait++;
    release(&rtc.lock);
    return 0;
  }

  for (i = 0; i < NRTCWAIT; i++)
    if (!rtc.waiter[i].used)
      break;

  if (i == NRTCWAIT) {
    release(&rtc.lock);
    return -1;
  }

  rtc.waiter[i].used = 1;
  rtc.waiter[i].deadline = deadline;

  // A new waiter may have an earlier deadline.
  rtcprogram();

  // Shared sleep channel: recheck the deadline after every wakeup.
  while (rtcnow() < deadline) {

    if (killed(p)) {

      // Remove the cancelled waiter and reprogram the alarm.
      rtc.waiter[i].used = 0;
      rtcprogram();
      release(&rtc.lock);
      return -1;
    }

    // Prepare sleep under rtc.lock to avoid a lost wakeup.
    sleep_prepare(&rtc);

    // Release rtc.lock so other waiters and the interrupt handler can proceed.
    release(&rtc.lock);

    // Return immediately if a wakeup arrived after sleep_prepare().
    sleep();

    acquire(&rtc.lock);
  }

  rtc.waiter[i].used = 0;

  rtc.stat.nwait++;

  // Reprogram for remaining waiters.
  rtcprogram();

  release(&rtc.lock);
  return 0;
}

// Return an 8-byte timestamp and detect backward hardware time.
static int
rtcread(int user_dst, uint64 dst, int n)
{
  uint64 now;
  uint64 previous = 0;
  int backwards = 0;

  if (n < (int)sizeof(now))
    return -1;

  acquire(&rtc.lock);

  now = rtcnow();

  if (hw_time_initialized && now < last_hw_time) {
    backwards = 1;
    previous = last_hw_time;
  }

  last_hw_time = now;
  hw_time_initialized = 1;

  release(&rtc.lock);

  // Print diagnostics outside the spinlock.
  if (backwards) {
    printk("KERNEL RTC BACKWARDS: last=%lu now=%lu diff=%lu ns\n", previous,
           now, previous - now);
  }

  // user_dst selects user or kernel destination for the copy.
  if (either_copyout(user_dst, dst, &now, sizeof(now)) < 0)
    return -1;

  return sizeof(now);
}

// arg is a user-space address, not the command argument value.
static int
rtcioctl(int cmd, uint64 arg)
{
  if (cmd == RTC_WAIT_UNTIL) {
    uint64 deadline;

    if (either_copyin(&deadline, 1, arg, sizeof(deadline)) < 0)
      return -1;

    // Limit deadlines to avoid alarm overflow and repeated interrupts.
    if (deadline > RTC_MAX_DEADLINE)
      return -1;

    return rtcwait(deadline);
  }

  if (cmd == RTC_GET_STAT) {
    struct rtcstat st;

    // Take a consistent statistics snapshot under rtc.lock.
    acquire(&rtc.lock);

    st = rtc.stat;

    // Derive nwaiting from the actual waiter table.
    st.nwaiting = 0;

    for (int i = 0; i < NRTCWAIT; i++)
      if (rtc.waiter[i].used)
        st.nwaiting++;

    release(&rtc.lock);

    if (either_copyout(1, arg, &st, sizeof(st)) < 0)
      return -1;

    return 0;
  }

  return -1;
}

// Handle the hardware alarm interrupt from devintr().
void
rtcintr(void)
{
  acquire(&rtc.lock);

  // Clear the device interrupt before PLIC completion.
  REG(RTC_CLEAR_INTERRUPT) = 1;

  rtc.stat.nintr++;

  // Wake due waiters and program the next alarm.
  rtcprogram();

  release(&rtc.lock);
}

// Initialize the RTC driver at boot.
void
rtcinit(void)
{
  initlock(&rtc.lock, "rtc");

  // Start with the alarm disabled and pending state cleared.
  REG(RTC_IRQ_ENABLED) = 0;
  REG(RTC_CLEAR_ALARM) = 1;
  REG(RTC_CLEAR_INTERRUPT) = 1;

  // Register RTC operations; writes are unsupported.
  devsw[RTC].read = rtcread;

  devsw[RTC].write = 0;

  devsw[RTC].ioctl = rtcioctl;
}
