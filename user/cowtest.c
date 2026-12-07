//
// Tests for copy-on-write fork (Lab 3).
//
//   cowtest         runs every test, and prints ALL COW TESTS PASSED
//   cowtest week1   runs the week 1 tests, and cowtest week2 the week 2 ones
//   cowtest NAME    runs one test
//
// Each test runs in a process of its own and prints its name, then "ok" or
// what went wrong. Like usertests, the free physical pages are counted
// before and after, so a test that leaks pages fails too.
//

#include "kernel/types.h"
#include "kernel/memlayout.h"
#include "kernel/riscv.h"
#include "user/user.h"

// Physical memory, for the tests that allocate a share of it.
#define PHYSSIZE (PHYSTOP - KERNBASE)

// The buffer the file test reads into: in the data segment, so it is in a
// page that fork shares.
char buf[PGSIZE];

// Thirty-two pages of read-only data, so that sharing read-only pages shows
// up plainly in the count of free pages. The linker puts it with the
// program's code, or in a read-only segment of its own; either way a
// process can't write to it. (An xv6 file holds at most 268 blocks, which
// caps how much can go here.)
const char readonly_data[32 * PGSIZE] = {1};

// How many free physical pages there are: take them all with sbrk, then
// give them back. From usertests.c.
int
countfree(void)
{
  int n = 0;
  uint64 sz0 = (uint64)sbrk(0);
  while (1) {
    char *a = sbrk(PGSIZE);
    if (a == SBRK_ERROR) {
      break;
    }
    n += 1;
  }
  sbrk(-((uint64)sbrk(0) - sz0));
  return n;
}

// Allocate sz bytes with sbrk, or say why not.
char *
allocate(char *test, int sz)
{
  char *p = sbrk(sz);
  if (p == SBRK_ERROR)
    printf("%s: sbrk(%d) failed\n", test, sz);
  return p;
}

// Give back sz bytes from sbrk, or say why not.
int
release(char *test, int sz)
{
  if (sbrk(-sz) == SBRK_ERROR) {
    printf("%s: sbrk(-%d) failed\n", test, sz);
    return -1;
  }
  return 0;
}

// Write v to the first word of every page in [p, p + sz).
void
fill(char *p, int sz, int v)
{
  for (char *q = p; q < p + sz; q += PGSIZE)
    *(int *)q = v;
}

// Does the first word of every page in [p, p + sz) hold v?
int
holds(char *p, int sz, int v)
{
  for (char *q = p; q < p + sz; q += PGSIZE)
    if (*(int *)q != v)
      return 0;
  return 1;
}

// fork shares the pages a process can't write to, its code and read-only
// data, rather than copying them: while the child is alive, the fork has
// used fewer pages than this program's 32 pages of read-only data alone.
// The child waits on a pipe while the parent counts.
int
readonly(void)
{
  volatile const char *ro = readonly_data;
  int n = sizeof(readonly_data) / PGSIZE;
  if (ro[0] != 1 || ro[sizeof(readonly_data) - 1] != 0) {
    printf("readonly: the read-only data is not what it was built with\n");
    return -1;
  }
  int fds[2];
  if (pipe(fds) < 0) {
    printf("readonly: pipe failed\n");
    return -1;
  }
  int free0 = countfree();
  int pid = fork();
  if (pid < 0) {
    printf("readonly: fork failed\n");
    return -1;
  }
  if (pid == 0) {
    char c;
    read(fds[0], &c, 1);
    exit(0);
  }
  int free1 = countfree();
  write(fds[1], "x", 1);
  wait(0);
  close(fds[0]);
  close(fds[1]);
  int used = free0 - free1;
  if (used >= n) {
    printf("readonly: fork took %d pages for a process with %d pages of "
           "read-only data: it should share them\n",
           used, n);
    return -1;
  }
  return 0;
}

// fork with two thirds of physical memory allocated. A fork that copies
// every page needs another two thirds, which xv6 does not have, and fails;
// a copy-on-write fork needs only the child's page table.
int
simple(void)
{
  int sz = (PHYSSIZE / 3) * 2;
  char *p = allocate("simple", sz);
  if (p == SBRK_ERROR)
    return -1;
  fill(p, sz, getpid());

  int pid = fork();
  if (pid < 0) {
    printf("simple: fork failed with %d pages allocated: is it still copying "
           "every page?\n",
           sz / PGSIZE);
    return -1;
  }
  if (pid == 0)
    exit(0);
  int status;
  wait(&status);
  if (!holds(p, sz, getpid())) {
    printf("simple: the parent's pages changed\n");
    return -1;
  }
  return release("simple", sz);
}

// The child's writes stay in the child.
int
child(void)
{
  char *p = allocate("child", PGSIZE);
  if (p == SBRK_ERROR)
    return -1;
  p[0] = 1;

  int pid = fork();
  if (pid < 0) {
    printf("child: fork failed\n");
    return -1;
  }
  if (pid == 0) {
    p[0] = 2;
    exit(p[0] == 2 ? 0 : 1);
  }
  int status;
  wait(&status);
  if (status != 0) {
    printf("child: the child did not see its own write\n");
    return -1;
  }
  if (p[0] != 1) {
    printf("child: the child's write reached the parent: p[0] is %d\n", p[0]);
    return -1;
  }
  return release("child", PGSIZE);
}

// The parent's writes stay in the parent. The child waits on a pipe until
// the parent has written, so there is no race.
int
parent(void)
{
  char *p = allocate("parent", PGSIZE);
  if (p == SBRK_ERROR)
    return -1;
  p[0] = 1;

  int fds[2];
  if (pipe(fds) < 0) {
    printf("parent: pipe failed\n");
    return -1;
  }
  int pid = fork();
  if (pid < 0) {
    printf("parent: fork failed\n");
    return -1;
  }
  if (pid == 0) {
    char c;
    read(fds[0], &c, 1);
    exit(p[0] == 1 ? 0 : 1);
  }
  p[0] = 2;
  write(fds[1], "x", 1);
  int status;
  wait(&status);
  close(fds[0]);
  close(fds[1]);
  if (status != 0) {
    printf("parent: the parent's write reached the child\n");
    return -1;
  }
  if (p[0] != 2) {
    printf("parent: the parent lost its own write: p[0] is %d\n", p[0]);
    return -1;
  }
  return release("parent", PGSIZE);
}

// Three processes share the same pages, and each sees only its own writes.
// The parent, its child, and its grandchild each write a different value
// to a different share of a quarter of physical memory, all at once.
int
three(void)
{
  int sz = PHYSSIZE / 4;
  char *p = allocate("three", sz);
  if (p == SBRK_ERROR)
    return -1;

  int pid1 = fork();
  if (pid1 < 0) {
    printf("three: fork failed\n");
    return -1;
  }
  if (pid1 == 0) {
    int pid2 = fork();
    if (pid2 < 0)
      exit(2);
    if (pid2 == 0) {
      fill(p, (sz / 5) * 4, getpid());
      exit(holds(p, (sz / 5) * 4, getpid()) ? 0 : 1);
    }
    fill(p, sz / 2, 9999);
    int status;
    wait(&status);
    if (status != 0)
      exit(status);
    exit(holds(p, sz / 2, 9999) ? 0 : 1);
  }
  fill(p, sz, getpid());
  int status;
  wait(&status);
  if (status == 2) {
    printf("three: the second fork failed\n");
    return -1;
  }
  if (status != 0) {
    printf("three: a child saw another process's writes\n");
    return -1;
  }
  if (!holds(p, sz, getpid())) {
    printf("three: the parent's pages were changed by a child\n");
    return -1;
  }
  return release("three", sz);
}

// The kernel writing into a shared page, for read(), copies it too: each
// child reads from a pipe into the global buffer, and the parent's copy
// must not change.
int
file(void)
{
  int fds[2];
  buf[0] = 99;
  for (int i = 0; i < 4; i++) {
    if (pipe(fds) < 0) {
      printf("file: pipe failed\n");
      return -1;
    }
    int pid = fork();
    if (pid < 0) {
      printf("file: fork failed\n");
      return -1;
    }
    if (pid == 0) {
      if (read(fds[0], buf, sizeof(int)) != sizeof(int))
        exit(1);
      if (*(int *)buf != i)
        exit(2);
      exit(0);
    }
    if (write(fds[1], &i, sizeof(i)) != sizeof(i)) {
      printf("file: pipe write failed\n");
      return -1;
    }
    close(fds[0]);
    close(fds[1]);
  }
  for (int i = 0; i < 4; i++) {
    int status;
    wait(&status);
    if (status == 1) {
      printf("file: read() into a shared page failed\n");
      return -1;
    }
    if (status != 0) {
      printf("file: read() into a shared page gave the wrong bytes\n");
      return -1;
    }
  }
  if (buf[0] != 99) {
    printf("file: a child's read() changed the parent's buffer\n");
    return -1;
  }
  return 0;
}

// Text is shared between the processes as well, and stays read-only: a
// write to it kills the process, as before, rather than getting a copy.
// The kernel prints a usertrap() line when it kills the child; that is
// expected.
int
text(void)
{
  int pid = fork();
  if (pid < 0) {
    printf("text: fork failed\n");
    return -1;
  }
  if (pid == 0) {
    volatile uint64 addr = 0;
    *(volatile int *)addr = 10;
    printf("text: a write to the program's code did not fault\n");
    exit(1);
  }
  int status;
  wait(&status);
  if (status != -1) {
    printf("text: the child was not killed for writing to its code\n");
    return -1;
  }
  return 0;
}

// A child giving shared pages back with sbrk must not take them from the
// parent: they are still the parent's.
int
shrink(void)
{
  int sz = 16 * PGSIZE;
  char *p = allocate("shrink", sz);
  if (p == SBRK_ERROR)
    return -1;
  fill(p, sz, 12345);

  int pid = fork();
  if (pid < 0) {
    printf("shrink: fork failed\n");
    return -1;
  }
  if (pid == 0)
    exit(sbrk(-sz) == SBRK_ERROR ? 1 : 0);
  int status;
  wait(&status);
  if (status != 0) {
    printf("shrink: sbrk(-%d) failed in the child\n", sz);
    return -1;
  }
  // Take some pages, so a page wrongly freed gets reused.
  char *q = allocate("shrink", sz);
  if (q == SBRK_ERROR)
    return -1;
  fill(q, sz, 54321);
  if (!holds(p, sz, 12345)) {
    printf("shrink: the child's sbrk freed the parent's pages: one now holds "
           "0x%x\n",
           *(int *)p);
    return -1;
  }
  return release("shrink", 2 * sz);
}

// exec in the child frees the address space it shares with the parent,
// which must keep it. The child runs `cowtest exit`, which just exits.
int
exectest(void)
{
  int sz = 16 * PGSIZE;
  char *p = allocate("exec", sz);
  if (p == SBRK_ERROR)
    return -1;
  fill(p, sz, 777);

  int pid = fork();
  if (pid < 0) {
    printf("exec: fork failed\n");
    return -1;
  }
  if (pid == 0) {
    char *argv[] = {"cowtest", "exit", 0};
    exec("cowtest", argv);
    exit(1);
  }
  int status;
  wait(&status);
  if (status != 0) {
    printf("exec: exec(\"cowtest\") failed in the child\n");
    return -1;
  }
  char *q = allocate("exec", sz);
  if (q == SBRK_ERROR)
    return -1;
  fill(q, sz, 888);
  if (!holds(p, sz, 777)) {
    printf("exec: the child's exec freed the parent's pages: one now holds "
           "0x%x\n",
           *(int *)p);
    return -1;
  }
  return release("exec", 2 * sz);
}

// fork shares the parent's pages rather than copying them: while the child
// is alive, the count of free pages has barely moved. The child waits on a
// pipe while the parent counts.
int
share(void)
{
  int n = 1000;
  char *p = allocate("share", n * PGSIZE);
  if (p == SBRK_ERROR)
    return -1;
  fill(p, n * PGSIZE, 1);

  int fds[2];
  if (pipe(fds) < 0) {
    printf("share: pipe failed\n");
    return -1;
  }
  int free0 = countfree();
  int pid = fork();
  if (pid < 0) {
    printf("share: fork failed\n");
    return -1;
  }
  if (pid == 0) {
    char c;
    read(fds[0], &c, 1);
    exit(0);
  }
  int free1 = countfree();
  write(fds[1], "x", 1);
  wait(0);
  close(fds[0]);
  close(fds[1]);
  if (release("share", n * PGSIZE) < 0)
    return -1;
  int used = free0 - free1;
  if (used > n / 4) {
    printf("share: fork took %d pages for a process with %d: it should share "
           "them\n",
           used, n);
    return -1;
  }
  return 0;
}

// Nothing leaks: after children write to every shared page and exit, and
// the parent writes to them and gives them back, every page is free again.
int
leak(void)
{
  int sz = 64 * PGSIZE;
  int free0 = countfree();
  for (int i = 0; i < 5; i++) {
    char *p = allocate("free", sz);
    if (p == SBRK_ERROR)
      return -1;
    fill(p, sz, 1);
    int pid = fork();
    if (pid < 0) {
      printf("free: fork failed\n");
      return -1;
    }
    if (pid == 0) {
      fill(p, sz, 2);
      exit(0);
    }
    fill(p, sz, 3);
    wait(0);
    if (release("free", sz) < 0)
      return -1;
  }
  int free1 = countfree();
  if (free1 < free0) {
    printf("free: %d pages were lost: %d free before, %d after\n",
           free0 - free1, free0, free1);
    return -1;
  }
  return 0;
}

// The list ends at the entry with no name: a program's first function is
// at address 0, so a null function pointer can't be the end.
struct test {
  int (*f)(void);
  char *name;
  int week;
} tests[] = {
  // Week 1: reference counts, and sharing the pages that are read-only.
  {readonly, "readonly", 1},
  {child, "child", 1},
  {parent, "parent", 1},
  {three, "three", 1},
  {file, "file", 1},
  {text, "text", 1},
  {shrink, "shrink", 1},
  {exectest, "exec", 1},
  {leak, "free", 1},
  // Week 2: copy-on-write for the writable pages.
  {simple, "simple", 2},
  {share, "share", 2},
  {0, 0, 0},
};

int
main(int argc, char *argv[])
{
  if (argc == 2 && strcmp(argv[1], "exit") == 0)
    exit(0); // for the exec test
  char *only = 0;
  int week = 0;
  if (argc == 2 && strcmp(argv[1], "week1") == 0) {
    week = 1;
  } else if (argc == 2 && strcmp(argv[1], "week2") == 0) {
    week = 2;
  } else if (argc == 2) {
    only = argv[1];
    int known = 0;
    for (struct test *t = tests; t->name; t++)
      if (strcmp(only, t->name) == 0)
        known = 1;
    if (!known) {
      printf("cowtest: no test named %s\n", only);
      exit(1);
    }
  } else if (argc > 2) {
    printf("Usage: cowtest [week1 | week2 | NAME]\n");
    exit(1);
  }

  int free0 = countfree();
  int failed = 0;
  for (struct test *t = tests; t->name; t++) {
    if (only && strcmp(only, t->name) != 0)
      continue;
    if (week && t->week != week)
      continue;
    // Each test runs in its own process, so what a failed test allocated
    // is freed when it exits, and a test the kernel kills doesn't end the
    // rest.
    int pid = fork();
    if (pid < 0) {
      printf("%s: fork failed before the test could start\n", t->name);
      failed += 1;
      continue;
    }
    if (pid == 0)
      exit(t->f() == 0 ? 0 : 1);
    int status;
    wait(&status);
    if (status == 0) {
      printf("%s: ok\n", t->name);
    } else {
      if (status == -1)
        printf("%s: the kernel killed the test\n", t->name);
      failed += 1;
    }
  }
  int free1 = countfree();
  if (free1 < free0) {
    printf("FAILED -- lost some free pages %d (out of %d)\n", free1, free0);
    failed += 1;
  }
  if (failed)
    exit(1);
  if (week)
    printf("ALL WEEK %d COW TESTS PASSED\n", week);
  else if (!only)
    printf("ALL COW TESTS PASSED\n");
  exit(0);
}
