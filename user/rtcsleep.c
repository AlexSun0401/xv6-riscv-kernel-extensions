// rtcsleep ms: sleep for ms milliseconds on the real-time clock's alarm
// interrupt, then report how late the wake-up was.

#include "kernel/types.h"
#include "kernel/fcntl.h"
#include "kernel/rtc.h"
#include "user/user.h"

// The argument is 1 to 9 decimal digits, so that it fits in an int.
static int
milliseconds(char *s)
{
  int n = strlen(s);

  if (n < 1 || n > 9)
    return -1;
  for (int i = 0; i < n; i++)
    if (s[i] < '0' || s[i] > '9')
      return -1;
  return atoi(s);
}

int
main(int argc, char *argv[])
{
  uint64 start, deadline, end;
  int ms;

  if (argc != 2 || (ms = milliseconds(argv[1])) < 0) {
    fprintf(2, "usage: rtcsleep milliseconds\n");
    exit(1);
  }
   // Open the RTC device in read-only mode
  int fd = open("/dev/rtc", O_RDONLY);
  if (fd < 0) {
    fprintf(2, "rtcsleep: cannot open /dev/rtc\n");
    exit(1);
  }

  if (read(fd, &start, sizeof(start)) != sizeof(start)) {
    fprintf(2, "rtcsleep: cannot read /dev/rtc\n");
    exit(1);
  }
  deadline = start + (uint64)ms * 1000000UL;
  if (ioctl(fd, RTC_WAIT_UNTIL, &deadline) < 0) {
    fprintf(2, "rtcsleep: the driver refused\n");
    exit(1);
  }
  if (read(fd, &end, sizeof(end)) != sizeof(end)) {
    fprintf(2, "rtcsleep: cannot read /dev/rtc\n");
    exit(1);
  }

  if (end < deadline) {
    printf("rtcsleep: woke EARLY by %lu us\n", (deadline - end) / 1000);
    exit(1);
  }
  printf("rtcsleep: asked for %d ms, woke %lu us after the deadline\n", ms,
         (end - deadline) / 1000);
  exit(0);
}
