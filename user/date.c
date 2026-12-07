// date: print the current date and time, read from /dev/rtc.
// The clock counts nanoseconds since 1970 in UTC, and so does this program:
// UTC is usually 5-6 earlier than Toronto's local time
// it prints UTC and says so.  No time zones.

#include "kernel/types.h"
#include "kernel/fcntl.h"
#include "user/user.h"

// xv6's printf cannot pad with zeros, so print two digits by hand.
static void
two(int v)
{
  printf("%d%d", v / 10, v % 10);
}

int
main(int argc, char *argv[])
{
  uint64 ns;
  int fd = open("/dev/rtc", O_RDONLY);

  if (fd < 0) {
    fprintf(2, "date: cannot open /dev/rtc\n");
    exit(1);
  }
  if (read(fd, &ns, sizeof(ns)) != sizeof(ns)) {
    fprintf(2, "date: cannot read /dev/rtc\n");
    exit(1);
  }
  close(fd);

  uint64 secs = ns / 1000000000UL;
  int sod = secs % 86400; // second of the day
  long z = secs / 86400;  // days since 1970-01-01

  // days -> year, month, day in the Gregorian calendar.
  // The year is counted from March 1, so that the leap day comes last;
  // 146097 is the number of days in 400 years.
  z += 719468; // days from 0000-03-01 to 1970-01-01
  long era = z / 146097;
  long doe = z - era * 146097; // day of the 400-year era
  long yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
  long y = yoe + era * 400;
  long doy = doe - (365 * yoe + yoe / 4 - yoe / 100); // day of the year
  long mp = (5 * doy + 2) / 153;                      // month, March = 0
  int d = doy - (153 * mp + 2) / 5 + 1;
  int m = mp < 10 ? mp + 3 : mp - 9;
  if (m <= 2)
    y++;

  printf("%d-", (int)y);
  two(m);
  printf("-");
  two(d);
  printf(" ");
  two(sod / 3600);
  printf(":");
  two(sod / 60 % 60);
  printf(":");
  two(sod % 60);
  printf(" UTC  (%lu s since 1970)\n", secs);
  exit(0);
}
