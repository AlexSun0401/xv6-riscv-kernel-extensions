// rtcstat: print the real-time clock driver's counters.

#include "kernel/types.h"
#include "kernel/fcntl.h"
#include "kernel/rtc.h"
#include "user/user.h"

int
main(void)
{
  struct rtcstat st;
  int fd = open("/dev/rtc", O_RDONLY);

  if (fd < 0 || ioctl(fd, RTC_GET_STAT, &st) < 0) {
    fprintf(2, "rtcstat: cannot query /dev/rtc\n");
    exit(1);
  }
  printf("alarm interrupts handled: %lu\n", st.nintr);
  printf("alarm register writes:    %lu\n", st.nprogram);
  printf("waits completed:          %lu\n", st.nwait);
  printf("waiting right now:        %lu\n", st.nwaiting);
  exit(0);
}
