// RTC tests: deadlines must never return early; QEMU latency is not bounded.

#include "kernel/types.h"
#include "kernel/fcntl.h"
#include "kernel/rtc.h"
#include "user/user.h"

#define MS  1000000UL
#define SEC 1000000000UL

int fd; // /dev/rtc

void
fail(char *what)
{
  printf("lab6test: FAILED: %s\n", what);
  exit(1);
}

uint64
now(void)
{
  uint64 t;
  if (read(fd, &t, sizeof(t)) != sizeof(t))
    fail("read /dev/rtc");
  return t;
}

void
getstat(struct rtcstat *st)
{
  if (ioctl(fd, RTC_GET_STAT, st) != 0)
    fail("RTC_GET_STAT");
}

// Sleep until deadline.
// 0: not early; 1: early; 2: refused.
int
waituntil(uint64 deadline)
{
  if (ioctl(fd, RTC_WAIT_UNTIL, &deadline) != 0)
    return 2;
  if (now() < deadline)
    return 1;
  return 0;
}

// The clock gives a plausible time and does not run backwards,
// also with four processes reading at once.
void
test_time(void)
{
  printf("test time: ");
  if (now() < 1700000000UL * SEC)
    fail("the clock is before 2023");
  for (int i = 0; i < 4; i++) {
    int pid = fork();
    if (pid < 0)
      fail("fork");
    if (pid == 0) {
      uint64 last = now();
      for (int j = 0; j < 20000; j++) {
        uint64 t = now();
        if (t < last) {
          printf("RTC BACKWARDS: pid=%d last=%lu now=%lu diff=%lu ns\n",
                 getpid(), last, t, last - t);
          exit(1);
        }
        last = t;
      }
      exit(0);
    }
  }
  for (int i = 0; i < 4; i++) {
    int st;
    wait(&st);
    if (st != 0)
      fail("time went backwards");
  }
  printf("OK\n");
}

// Free a temporary RTC file entry for potential reuse.
static void
release_rtc_entry(void)
{
  int tmp = open("/dev/rtc", O_RDONLY);
  if (tmp < 0 || close(tmp) != 0)
    fail("release temporary RTC entry");
}

// Everything that must be refused is refused with -1.

void
test_refuse(void)
{
  // User-space fds are integer indices, not kernel pointers.
  struct rtcstat st;
  uint64 d = 0;
  char buf[8];
  int p[2], status;
  // &st is a copyout destination; &d is a copyin source.
  printf("test refuse:\n");
  // Reject reads shorter than the required 8 bytes.
  if (read(fd, buf, 4) != -1)
    fail("a 4-byte read was accepted");
  printf("  short read (4 bytes): correctly refused\n");
  // Reject an unmapped user destination (copyout).
  if (read(fd, (void *)0x3f00000000UL, 8) != -1)
    fail("a read wrote through a bad pointer");
  printf("  invalid read pointer: correctly refused\n");
  // The RTC device is read-only; users cannot set its time with write().
  if (write(fd, buf, 8) != -1)
    fail("a write to the clock was accepted");
  printf("  write to RTC: correctly refused\n");
  // Reject an unknown command with a valid fd and pointer.
  if (ioctl(fd, 12345, &st) != -1)
    fail("an unknown command was accepted");
  printf("  unsupported ioctl command: correctly refused\n");
  // Reject an unmapped GET_STAT destination (copyout).
  if (ioctl(fd, RTC_GET_STAT, (void *)0x3f00000000UL) != -1)
    fail("RTC_GET_STAT wrote through a bad pointer");
  printf("  invalid GET_STAT pointer: correctly refused\n");
  // Reject a WAIT_UNTIL source beyond MAXVA (copyin).
  if (ioctl(fd, RTC_WAIT_UNTIL, (void *)-1L) != -1)
    fail("RTC_WAIT_UNTIL read through a bad pointer");
  printf("  invalid WAIT_UNTIL pointer: correctly refused\n");
  // Release an RTC entry for potential reuse by a regular file.
  release_rtc_entry();
  int f = open("lab6tmp", O_CREATE | O_RDWR);
  if (f < 0)
    fail("create lab6tmp");
  if (ioctl(f, RTC_GET_STAT, &st) != -1)
    fail("ioctl on a regular file was accepted");
  printf("  ioctl on regular file: correctly refused\n");
  close(f);
  unlink("lab6tmp");
  // Use a valid RTC fd to isolate descriptor invalidation.
  int temp_fd = open("/dev/rtc", O_RDONLY);
  if (temp_fd < 0)
    fail("open RTC for closed descriptor test");
  // Verify that the ioctl succeeds before closing the descriptor.
  if (ioctl(temp_fd, RTC_GET_STAT, &st) != 0)
    fail("valid RTC ioctl was refused before close");
  if (close(temp_fd) != 0)
    fail("close temporary RTC");
  // The same ioctl must now fail because the descriptor is closed.
  if (ioctl(temp_fd, RTC_GET_STAT, &st) != -1)
    fail("ioctl on a closed RTC descriptor was accepted");
  printf("  closed RTC fd: correctly refused\n");
  // Reject a descriptor outside the xv6 file descriptor table.
  if (ioctl(99, RTC_GET_STAT, &st) != -1)
    fail("ioctl on a nonexistent descriptor was accepted");
  printf("  nonexistent fd: correctly refused\n");
  // Verify that a pipe cannot invoke RTC ioctl commands.
  release_rtc_entry();
  if (pipe(p) < 0)
    fail("pipe");
  // Both pipe ends are non-device descriptors.
  if (ioctl(p[0], RTC_WAIT_UNTIL, &d) != -1)
    fail("ioctl on a pipe was accepted");
  printf("  ioctl on pipe: correctly refused\n");
  close(p[0]);
  close(p[1]);
  // Reject RTC commands on another device (console).
  if (ioctl(1, RTC_GET_STAT, &st) != -1)
    fail("ioctl on the console was accepted");
  printf("  ioctl on console: correctly refused\n");
  // Use a child to guard against blocking on an invalid deadline.
  int pid = fork();
  if (pid < 0)
    fail("fork");
  if (pid == 0) {
    d = ~0UL; // Maximum unsigned 64-bit value.
    exit(ioctl(fd, RTC_WAIT_UNTIL, &d) == -1 ? 0 : 1);
  }
  pause(2);
  // Kill the child if an invalid deadline causes ioctl to block.
  kill(pid);
  if (wait(&status) != pid)
    fail("wait for deadline test child");
  if (status != 0)
    fail("a deadline after the year 2116 was accepted");
  printf("  deadline beyond supported range: correctly refused\n");
  printf("test refuse: OK\n");
}

// A deadline in the past returns at once and needs no interrupt.
// A deadline 50 ms ahead takes an interrupt and never returns early.
void
test_one(void)
{
  struct rtcstat a, b, c;
  printf("test one waiter: ");
  getstat(&a);
  if (waituntil(now() - SEC) != 0)
    fail(
      "a deadline in the past did not return 0"); //look at deadline in the past
  //SEC is a macro
  getstat(&b);
  if (b.nintr != a.nintr)
    fail("a deadline in the past took an interrupt");
  if (b.nwait != a.nwait + 1)
    fail("nwait did not count the wait");
  int r = waituntil(now() + 50 * MS); //50ms
  if (r == 1)
    fail("woke before the deadline");
  if (r != 0)
    fail("the wait was refused");
  getstat(&c);
  if (c.nintr == b.nintr)
    fail("woke without an alarm interrupt");
  if (c.nwaiting != 0)
    fail("a waiter slot was not given back");
  printf("OK\n");
}

// n children wait at once. spread = 1: deadlines 30 ms apart.
// spread = 0: one shared deadline, which one interrupt should serve.
void
test_many(int n, int spread)
{
  struct rtcstat a, b;
  printf("test %d waiters, %s: ", n, spread ? "staggered" : "one deadline");
  getstat(&a);
  uint64 base = now() + 100 * MS;
  for (int i = 0; i < n; i++) {
    int pid = fork();
    if (pid < 0)
      fail("fork");
    if (pid == 0)
      exit(waituntil(base + (spread ? i * 30 * MS : 0)));
  }
  for (int i = 0; i < n; i++) {
    int st;
    wait(&st);
    if (st == 1)
      fail("a waiter woke before its deadline");
    if (st != 0)
      fail("a waiter was refused or died");
  }
  getstat(&b);
  if (b.nwait != a.nwait + n)
    fail("not every wait was counted");
  if (b.nwaiting != 0)
    fail("a waiter slot was not given back");
  int nintr = b.nintr - a.nintr;
  if (nintr == 0)
    fail("no alarm interrupt was taken");
  if (!spread && nintr != 1)
    fail(
      "one deadline took one interrupt per waiter"); //only one interrupt is needed
  //if you wake up a series of processes who share the same deadline
  printf("OK (%d interrupts)\n", nintr);
}

// Poll until the expected number of waiters is registered.
static int
wait_registered(int count)
{
  struct rtcstat st;
  for (int i = 0; i < 100; i++) {
    getstat(&st);
    if (st.nwaiting == count)
      return 1;
    pause(1);
  }
  return 0;
}

// A newly registered earlier deadline must reprogram the alarm.
void
test_earlier_deadline(void)
{
  struct rtcstat st;
  int late, early, status;
  printf("test earlier deadline: ");
  uint64 late_deadline = now() + 2000 * MS;
  late = fork();
  if (late < 0)
    fail("fork late waiter");
  if (late == 0)
    exit(waituntil(late_deadline));
  // Ensure the late waiter is registered first.
  if (!wait_registered(1)) {
    kill(late);
    wait(&status);
    fail("late waiter did not register");
  }
  early = fork();
  if (early < 0)
    fail("fork early waiter");
  if (early == 0)
    exit(waituntil(now() + 500 * MS));
  int first = wait(&status);
  if (first != early || status != 0)
    fail("earlier waiter did not finish first");
  int second = wait(&status); //wait returns the pid of second terminated child
  if (second != late || status != 0)
    fail("later waiter did not finish correctly");
  getstat(&st);
  if (st.nwaiting != 0)
    fail("waiter slot leaked");
  printf("OK\n");
}

// One more waiter than the table holds: exactly one is refused.
// Then every sleeping waiter is killed and must give its slot back.
// The newest process is not registered
void
test_full_and_kill(void)
{
  struct rtcstat st;
  int pids[NRTCWAIT + 1];
  int refused = 0, killed = 0;
  printf("test full table, then kill: ");
  uint64 far = now() + 3600 * SEC;
  for (int i = 0; i < NRTCWAIT + 1; i++) {
    pids[i] = fork();
    if (pids[i] < 0)
      fail("fork");
    if (pids[i] == 0)
      exit(waituntil(far));
  }
  // Allow registered waiters to sleep before kill (reduces a wakeup race).
  for (int tries = 0;; tries++) {
    getstat(&st);
    if (st.nwaiting == NRTCWAIT)
      break;
    if (tries > 300) {
      for (int i = 0; i < NRTCWAIT + 1; i++)
        kill(pids[i]);
      fail("the table never filled");
    }
    pause(1);
  }
  pause(3);
  for (int i = 0; i < NRTCWAIT + 1; i++)
    kill(pids[i]);
  for (int i = 0; i < NRTCWAIT + 1; i++) {
    int status;
    wait(&status); //everytime a wait will kill a child
    if (status == 2)
      refused++;
    else if (status == -1)
      killed++;
    else
      fail("a waiter returned from a one-hour wait");
  }
  if (refused != 1)
    fail("the full table did not refuse exactly one waiter");
  if (killed != NRTCWAIT)
    fail("not every sleeping waiter was killed");
  getstat(&st);
  if (st.nwaiting != 0)
    fail("a killed waiter kept its slot");
  // Verify that normal RTC waits still work after cancellation.
  if (waituntil(now() + 20 * MS) != 0)
    fail("the clock stopped working after the kills");
  printf("OK\n");
}

// Cancel the earliest waiter while preserving the later waiter.
void
test_kill_earliest(void)
{
  struct rtcstat st;
  int early, late, status;
  int killed_ok = 0;
  int completed_ok = 0;
  printf("test kill earliest waiter: ");
  uint64 base = now();
  // Register two waiters with different deadlines.
  early = fork();
  if (early < 0)
    fail("fork early waiter");
  if (early == 0)
    exit(waituntil(base + 3000 * MS));
  late = fork();
  if (late < 0)
    fail("fork late waiter");
  if (late == 0)
    exit(waituntil(base + 4000 * MS)); //exit blocks but this is only for child process
  // Wait until both children occupy waiter slots.
  if (!wait_registered(2)) {
    kill(early);
    kill(late);
    wait(&status);
    wait(&status);
    fail("both waiters did not register");
  }
  // Kill the waiter whose deadline is currently earliest.
  if (kill(early) != 0)
    fail("failed to kill earliest waiter");
  // Reap both children. Their exit order is not important here.
  for (int i = 0; i < 2; i++) {
    int pid = wait(&status);
    if (pid == early && status == -1)
      killed_ok = 1;
    if (pid == late && status == 0)
      completed_ok = 1;
  }
  if (!killed_ok)
    fail("earliest waiter was not killed");
  if (!completed_ok)
    fail("remaining waiter failed");
  // Check that all registered waiters were removed.
  getstat(&st);
  if (st.nwaiting != 0)
    fail("waiter slot leaked after cancellation");
  printf("OK\n");
}

int
main(void)
{
  struct rtcstat st;
  fd = open("/dev/rtc", O_RDWR);
  if (fd < 0)
    fail("open /dev/rtc");
  getstat(&st);
  if (st.nwaiting != 0)
    fail("another process is waiting on /dev/rtc; run lab6test alone");
  test_time();
  test_refuse();
  test_one();
  test_many(8, 1);
  test_many(8, 0);
  test_earlier_deadline();
  test_full_and_kill();
  test_kill_earliest();
  printf("ALL LAB 6 TESTS PASSED\n");
  exit(0);
}
