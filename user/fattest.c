//
// Tests for the FAT32 filesystem under /fat (Lab 5).
//
//   fattest         runs every test, and prints ALL FAT TESTS PASSED
//   fattest week1   runs the week 1 tests, and fattest week2 the week 2 ones
//   fattest NAME    runs one test
//
// Each test runs in a process of its own and prints its name, then "ok" or
// what went wrong. The week 1 tests only read the files mkfat made. Each
// week 2 test works in a directory of its own, such as /fat/CREATE, which
// it deletes and makes again first, so the tests can run in any order, and
// more than once.
//

#include "kernel/types.h"
#include "kernel/stat.h"
#include "kernel/fcntl.h"
#include "kernel/fs.h"
#include "user/user.h"
#include "mkfs/fatfiles.h"

// The running test's name, for messages.
static char *T;

// Set in all but the first of a test's concurrent processes: xv6's printf
// writes a byte at a time, so eight processes failing at once would print
// their messages interleaved, letter by letter.
static int quiet;

#define SAY(...)                                                               \
  do {                                                                         \
    if (!quiet) {                                                              \
      printf("%s: ", T);                                                       \
      printf(__VA_ARGS__);                                                     \
      printf("\n");                                                            \
    }                                                                          \
  } while (0)

#define FAIL(...)                                                              \
  do {                                                                         \
    SAY(__VA_ARGS__);                                                          \
    return -1;                                                                 \
  } while (0)

#define CHECK(x)                                                               \
  do {                                                                         \
    if ((x) < 0)                                                               \
      return -1;                                                               \
  } while (0)

static char buf[8192];

// dst = a followed by b.
static char *
cat2(char *dst, char *a, char *b)
{
  strcpy(dst, a);
  strcpy(dst + strlen(dst), b);
  return dst;
}

// Append a number to s.
static char *
addnum(char *s, int n)
{
  char tmp[16];
  int i = 0;
  do {
    tmp[i++] = '0' + n % 10;
    n /= 10;
  } while (n);
  char *p = s + strlen(s);
  while (i > 0)
    *p++ = tmp[--i];
  *p = 0;
  return s;
}

// A byte of the test pattern for file number k.
static char
pat(int k, int i)
{
  return (char)(i * 13 + k * 101 + i / 1024);
}

// Read all of path into dst, at most max bytes. Returns the count, or -1.
static int
readall(char *path, char *dst, int max)
{
  int fd = open(path, O_RDONLY);
  if (fd < 0)
    FAIL("open %s failed", path);
  int n = 0, r;
  while (n < max && (r = read(fd, dst + n, max - n)) > 0)
    n += r;
  if (r < 0) {
    close(fd);
    FAIL("read %s failed", path);
  }
  close(fd);
  return n;
}

// Check that path holds exactly the n bytes at want.
static int
expect(char *path, char *want, int n)
{
  static char got[8192];
  int r = readall(path, got, sizeof(got));
  CHECK(r);
  if (r != n)
    FAIL("%s has %d bytes, expected %d", path, r, n);
  if (memcmp(got, want, n) != 0)
    FAIL("%s has the wrong contents", path);
  return 0;
}

// Make path a file holding the n bytes at data.
static int
writefile(char *path, char *data, int n)
{
  int fd = open(path, O_CREATE | O_TRUNC | O_WRONLY);
  if (fd < 0)
    FAIL("open %s with O_CREATE failed", path);
  int r = write(fd, data, n);
  close(fd);
  if (r != n)
    FAIL("write of %d bytes to %s returned %d", n, path, r);
  return 0;
}

// Fill buf with n bytes of pattern k, and write them to path.
static int
writepat(char *path, int k, int n)
{
  for (int i = 0; i < n; i++)
    buf[i] = pat(k, i);
  return writefile(path, buf, n);
}

// Check that path holds n bytes of pattern k.
static int
expectpat(char *path, int k, int n)
{
  static char want[8192];
  for (int i = 0; i < n; i++)
    want[i] = pat(k, i);
  return expect(path, want, n);
}

// Calls f(name, arg) for each entry of directory path. Returns the number
// of entries, or -1.
static int
listdir(char *path, void (*f)(char *, void *), void *arg)
{
  struct dirent de;
  char name[DIRSIZ + 1];
  int fd = open(path, O_RDONLY);
  if (fd < 0)
    FAIL("open directory %s failed", path);
  int n = 0, r;
  while ((r = read(fd, &de, sizeof(de))) == sizeof(de)) {
    if (de.inum == 0)
      continue;
    memmove(name, de.name, DIRSIZ);
    name[DIRSIZ] = 0;
    if (f)
      f(name, arg);
    n++;
  }
  close(fd);
  if (r != 0)
    FAIL("read of directory %s returned %d", path, r);
  return n;
}

// Delete path, and everything in it.
static int
rmrf(char *path)
{
  struct stat st;
  struct dirent de;
  char sub[128];

  if (stat(path, &st) < 0)
    return 0;
  if (st.type == T_DIR) {
    int fd = open(path, O_RDONLY);
    if (fd < 0)
      FAIL("open %s failed", path);
    while (read(fd, &de, sizeof(de)) == sizeof(de)) {
      char name[DIRSIZ + 1];
      memmove(name, de.name, DIRSIZ);
      name[DIRSIZ] = 0;
      if (de.inum == 0 || strcmp(name, ".") == 0 || strcmp(name, "..") == 0)
        continue;
      cat2(sub, path, "/");
      cat2(sub, sub, name);
      if (rmrf(sub) < 0) {
        close(fd);
        return -1;
      }
    }
    close(fd);
  }
  if (unlink(path) < 0)
    FAIL("unlink %s failed", path);
  return 0;
}

// An empty directory for a week 2 test.
static int
fresh(char *dir)
{
  CHECK(rmrf(dir));
  if (mkdir(dir) < 0)
    FAIL("mkdir %s failed", dir);
  return 0;
}

// Wait for n children; fail unless every one exited with 0.
static int
waitall(int n)
{
  int bad = 0;
  for (int i = 0; i < n; i++) {
    int status;
    if (wait(&status) < 0)
      FAIL("wait failed");
    if (status != 0)
      bad++;
  }
  if (bad)
    FAIL("%d of %d processes failed (only the first process says why)", bad, n);
  return 0;
}

//
// Week 1: reading what mkfat made.
//

static int
test_read(void)
{
  char *want = README_TEXT;
  int n = strlen(want);
  CHECK(expect("/fat/README.TXT", want, n));

  // In 7-byte pieces.
  int fd = open("/fat/README.TXT", O_RDONLY);
  if (fd < 0)
    FAIL("open /fat/README.TXT failed");
  int got = 0, r;
  while ((r = read(fd, buf + got, 7)) > 0)
    got += r;
  close(fd);
  if (r < 0)
    FAIL("a 7-byte read failed");
  if (got != n || memcmp(buf, want, n) != 0)
    FAIL("reading 7 bytes at a time gave the wrong contents");
  return 0;
}

// Read a whole file mkfat made, len bytes at a time, and check each byte.
static int
readcheck(char *path, int size, unsigned char (*byte)(unsigned int), int len)
{
  struct stat st;
  int fd = open(path, O_RDONLY);
  if (fd < 0)
    FAIL("open %s failed", path);
  if (fstat(fd, &st) < 0 || st.type != T_FILE || st.size != size) {
    close(fd);
    FAIL("fstat %s: expected a file of %d bytes", path, size);
  }
  int off = 0, r;
  while ((r = read(fd, buf, len)) > 0) {
    for (int i = 0; i < r; i++) {
      if ((unsigned char)buf[i] != byte(off + i)) {
        close(fd);
        FAIL("%s: wrong byte at offset %d", path, off + i);
      }
    }
    off += r;
  }
  close(fd);
  if (r < 0)
    FAIL("read %s failed at offset %d", path, off);
  if (off != size)
    FAIL("read %d bytes of %s, expected %d", off, path, size);
  return 0;
}

static int
test_big(void)
{
  CHECK(readcheck("/fat/BIG.DAT", BIG_SIZE, big_byte, 1000));
  return readcheck("/fat/BIG.DAT", BIG_SIZE, big_byte, 4096);
}

static int
test_frag(void)
{
  return readcheck("/fat/FRAG.TXT", FRAG_SIZE, frag_byte, 3000);
}

static int
isdir(char *path)
{
  struct stat st;
  return stat(path, &st) == 0 && st.type == T_DIR;
}

static int
test_dirs(void)
{
  char *notes = NOTES_TEXT, *readme = README_TEXT;
  CHECK(expect("/fat/DOCS/NOTES.TXT", notes, strlen(notes)));
  CHECK(expect("/fat/DOCS/./NOTES.TXT", notes, strlen(notes)));
  CHECK(expect("/fat//DOCS//NOTES.TXT", notes, strlen(notes)));
  CHECK(expect("/fat/DOCS/../README.TXT", readme, strlen(readme)));
  CHECK(expect("/fat/../DOCS/NOTES.TXT", notes, strlen(notes)));
  CHECK(expect("/fat/DOCS/../DOCS/../DOCS/NOTES.TXT", notes, strlen(notes)));
  if (!isdir("/fat") || !isdir("/fat/") || !isdir("/fat/DOCS") ||
      !isdir("/fat/DOCS/..") || !isdir("/fat/.."))
    FAIL("a directory isn't one to fstat");
  char *bad[] = {"/fat/NOPE.TXT",      "/fat/DOCS/NOPE.TXT",
                 "/fat/README.TXT/X",  "/fat/NOPE/NOTES.TXT",
                 "/fat/README.TXT/..", 0};
  for (char **p = bad; *p; p++) {
    int fd = open(*p, O_RDONLY);
    if (fd >= 0) {
      close(fd);
      FAIL("open %s succeeded", *p);
    }
  }
  int fd = open("/fat/DOCS", O_RDWR);
  if (fd >= 0) {
    close(fd);
    FAIL("open of a directory for writing succeeded");
  }
  return 0;
}

static int
test_case(void)
{
  char *notes = NOTES_TEXT, *readme = README_TEXT;
  CHECK(expect("/fat/readme.txt", readme, strlen(readme)));
  CHECK(expect("/fat/ReadMe.Txt", readme, strlen(readme)));
  CHECK(expect("/fat/docs/Notes.txt", notes, strlen(notes)));
  char *bad[] = {"/fat/README", "/fat/README.TXTX", "/fat/LONGFILENAME.TXT",
                 "/fat/A.B.C",  "/fat/A B.TXT",     "/fat/A+B.TXT",
                 "/fat/.TXT",   "/fat/README.",     0};
  for (char **p = bad; *p; p++) {
    int fd = open(*p, O_RDONLY);
    if (fd >= 0) {
      close(fd);
      FAIL("open %s succeeded", *p);
    }
  }
  return 0;
}

struct seen {
  int readme, big, frag, docs, label, other;
  int dot, dotdot, notes;
};

static void
saw(char *name, void *arg)
{
  struct seen *s = arg;
  if (strcmp(name, "README.TXT") == 0)
    s->readme++;
  else if (strcmp(name, "BIG.DAT") == 0)
    s->big++;
  else if (strcmp(name, "FRAG.TXT") == 0)
    s->frag++;
  else if (strcmp(name, "DOCS") == 0)
    s->docs++;
  else if (strcmp(name, "XV6FAT") == 0)
    s->label++;
  else if (strcmp(name, ".") == 0)
    s->dot++;
  else if (strcmp(name, "..") == 0)
    s->dotdot++;
  else if (strcmp(name, "NOTES.TXT") == 0)
    s->notes++;
  else
    s->other++;
}

static int
statis(char *path, int type, int size)
{
  struct stat st;
  if (stat(path, &st) < 0)
    FAIL("stat %s failed", path);
  if (st.type != type || (type == T_FILE && st.size != size))
    FAIL("stat %s: type %d size %ld, expected type %d size %d", path, st.type,
         st.size, type, size);
  return 0;
}

static int
test_ls(void)
{
  struct seen s;
  memset(&s, 0, sizeof(s));
  CHECK(listdir("/fat", saw, &s));
  if (s.readme != 1 || s.big != 1 || s.frag != 1 || s.docs != 1)
    FAIL("/fat should list README.TXT, BIG.DAT, FRAG.TXT, and DOCS once each");
  if (s.label)
    FAIL("/fat lists the volume label XV6FAT, which isn't a file");
  if (s.dot || s.dotdot)
    FAIL("/fat lists . or .., which the root directory doesn't have");
  CHECK(statis("/fat/README.TXT", T_FILE, strlen(README_TEXT)));
  CHECK(statis("/fat/BIG.DAT", T_FILE, BIG_SIZE));
  CHECK(statis("/fat/FRAG.TXT", T_FILE, FRAG_SIZE));
  CHECK(statis("/fat/DOCS", T_DIR, 0));

  memset(&s, 0, sizeof(s));
  int n = listdir("/fat/DOCS", saw, &s);
  CHECK(n);
  if (n != 3 || s.dot != 1 || s.dotdot != 1 || s.notes != 1)
    FAIL("/fat/DOCS should list exactly ., .., and NOTES.TXT");
  return 0;
}

static int
test_share(void)
{
  struct stat a, b, c;
  int fd1 = open("/fat/README.TXT", O_RDONLY);
  int fd2 = open("/fat/readme.txt", O_RDONLY);
  int fd3 = open("/fat/BIG.DAT", O_RDONLY);
  if (fd1 < 0 || fd2 < 0 || fd3 < 0)
    FAIL("open failed");
  if (fstat(fd1, &a) < 0 || fstat(fd2, &b) < 0 || fstat(fd3, &c) < 0)
    FAIL("fstat failed");
  if (a.ino != b.ino)
    FAIL("two opens of README.TXT have different nodes (ino %d and %d)", a.ino,
         b.ino);
  if (a.ino == c.ino)
    FAIL("README.TXT and BIG.DAT have the same node");
  if (read(fd1, buf, 10) != 10)
    FAIL("read failed");
  close(fd2);
  int n = read(fd1, buf + 10, sizeof(buf) - 10);
  close(fd1);
  close(fd3);
  if (n + 10 != strlen(README_TEXT) || memcmp(buf, README_TEXT, n + 10) != 0)
    FAIL("README.TXT reads wrong after closing its other descriptor");
  return 0;
}

static int
test_readers(void)
{
  for (int k = 0; k < 8; k++) {
    int pid = fork();
    if (pid < 0)
      FAIL("fork failed");
    if (pid == 0) {
      quiet = k > 0;
      exit(readcheck("/fat/BIG.DAT", BIG_SIZE, big_byte, 1024 + k * 100) < 0);
    }
  }
  return waitall(8);
}

//
// Week 2: writing.
//

static int
test_create(void)
{
  char path[64];
  int sizes[] = {0, 1, 1023, 1024, 1025, 3072, 5000};
  int nsizes = sizeof(sizes) / sizeof(sizes[0]);

  CHECK(fresh("/fat/CREATE"));
  for (int i = 0; i < nsizes; i++) {
    addnum(cat2(path, "/fat/CREATE/F", ""), i);
    cat2(path, path, ".DAT");
    CHECK(writepat(path, i, sizes[i]));
  }
  for (int i = 0; i < nsizes; i++) {
    addnum(cat2(path, "/fat/CREATE/F", ""), i);
    cat2(path, path, ".DAT");
    CHECK(statis(path, T_FILE, sizes[i]));
    CHECK(expectpat(path, i, sizes[i]));
  }

  // O_CREATE of a file that exists opens it.
  int fd = open("/fat/CREATE/F2.DAT", O_CREATE | O_RDWR);
  if (fd < 0)
    FAIL("O_CREATE of an existing file failed");
  close(fd);
  CHECK(expectpat("/fat/CREATE/F2.DAT", 2, sizes[2]));

  // Lower case names are stored upper case.
  CHECK(writepat("/fat/CREATE/lower.txt", 9, 100));
  CHECK(expectpat("/fat/CREATE/LOWER.TXT", 9, 100));

  char *bad[] = {"/fat/CREATE/NODIR/X.TXT", "/fat/CREATE/LONGFILENAME.TXT",
                 "/fat/CREATE/F1.DAT/X", "/fat", 0};
  for (char **p = bad; *p; p++) {
    fd = open(*p, O_CREATE | O_RDWR);
    if (fd >= 0) {
      close(fd);
      FAIL("open %s with O_CREATE succeeded", *p);
    }
  }
  return 0;
}

static int
test_append(void)
{
  char *path = "/fat/APPEND/A.DAT";
  static char want[4096];
  int n = 0;

  CHECK(fresh("/fat/APPEND"));
  int fd = open(path, O_CREATE | O_WRONLY);
  if (fd < 0)
    FAIL("open with O_CREATE failed");
  // A byte at a time, then a cluster, then an odd size.
  for (int i = 0; i < 1100; i++, n++) {
    want[n] = pat(1, n);
    if (write(fd, &want[n], 1) != 1)
      FAIL("1-byte write %d failed", i);
  }
  for (int i = 0; i < 1024; i++)
    want[n + i] = pat(1, n + i);
  if (write(fd, want + n, 1024) != 1024)
    FAIL("1024-byte write failed");
  n += 1024;
  for (int i = 0; i < 777; i++)
    want[n + i] = pat(1, n + i);
  if (write(fd, want + n, 777) != 777)
    FAIL("777-byte write failed");
  n += 777;
  close(fd);
  CHECK(expect(path, want, n));

  // Overwriting the start doesn't change the size.
  fd = open(path, O_RDWR);
  if (fd < 0)
    FAIL("open O_RDWR failed");
  for (int i = 0; i < 2000; i++)
    want[i] = pat(2, i);
  if (write(fd, want, 2000) != 2000)
    FAIL("overwrite failed");
  close(fd);
  CHECK(expect(path, want, n));

  // Two opens of one file share its size.
  int w = open("/fat/APPEND/S.DAT", O_CREATE | O_WRONLY);
  int r = open("/fat/APPEND/S.DAT", O_RDONLY);
  if (w < 0 || r < 0)
    FAIL("open S.DAT failed");
  for (int i = 0; i < 3000; i++)
    buf[i] = pat(3, i);
  if (write(w, buf, 3000) != 3000)
    FAIL("write to S.DAT failed");
  struct stat st;
  if (fstat(r, &st) < 0 || st.size != 3000)
    FAIL("the other descriptor of S.DAT says %ld bytes, not 3000", st.size);
  if (read(r, buf + 4000, 4000) != 3000 || memcmp(buf, buf + 4000, 3000) != 0)
    FAIL("the other descriptor of S.DAT reads the wrong bytes");
  close(w);
  close(r);
  return 0;
}

static int
test_trunc(void)
{
  char *path = "/fat/TRUNC/T.DAT";
  CHECK(fresh("/fat/TRUNC"));
  CHECK(writepat(path, 4, 5000));
  int r = open(path, O_RDONLY);
  int fd = open(path, O_TRUNC | O_WRONLY);
  if (r < 0 || fd < 0)
    FAIL("open failed");
  struct stat st;
  if (fstat(fd, &st) < 0 || st.size != 0)
    FAIL("O_TRUNC left %ld bytes", st.size);
  if (fstat(r, &st) < 0 || st.size != 0)
    FAIL("O_TRUNC left %ld bytes, says the other descriptor", st.size);
  if (read(r, buf, 100) != 0)
    FAIL("read after O_TRUNC didn't return 0");
  if (write(fd, "0123456789", 10) != 10)
    FAIL("write after O_TRUNC failed");
  close(fd);
  close(r);
  CHECK(expect(path, "0123456789", 10));
  // And again, from one cluster.
  CHECK(writepat(path, 5, 1024));
  CHECK(expectpat(path, 5, 1024));
  return 0;
}

static int
test_mkdir(void)
{
  char path[64], name[16];
  CHECK(fresh("/fat/MKDIR"));
  if (mkdir("/fat/MKDIR/A") < 0 || mkdir("/fat/MKDIR/A/B") < 0 ||
      mkdir("/fat/mkdir/a/b/c") < 0)
    FAIL("mkdir of nested directories failed");
  CHECK(statis("/fat/MKDIR/A/B/C", T_DIR, 0));
  CHECK(writepat("/fat/MKDIR/A/B/C/F.TXT", 6, 2000));
  CHECK(expectpat("/fat/MKDIR/A/B/C/../../B/C/F.TXT", 6, 2000));
  CHECK(expectpat("/fat/MKDIR/A/B/C/../C/./F.TXT", 6, 2000));

  struct seen s;
  memset(&s, 0, sizeof(s));
  int n = listdir("/fat/MKDIR/A/B/C", saw, &s);
  if (n != 3 || s.dot != 1 || s.dotdot != 1)
    FAIL("a new directory should list ., .., and its one file");

  char *bad[] = {"/fat/MKDIR/A",
                 "/fat/MKDIR/A/B/C/F.TXT",
                 "/fat/MKDIR/A/B/C/F.TXT/X",
                 "/fat/MKDIR/NO/X",
                 "/fat/MKDIR/A/.",
                 "/fat/MKDIR/A/..",
                 "/fat",
                 0};
  for (char **p = bad; *p; p++)
    if (mkdir(*p) == 0)
      FAIL("mkdir %s succeeded", *p);

  // More entries than one cluster of the directory holds.
  if (mkdir("/fat/MKDIR/MANY") < 0)
    FAIL("mkdir /fat/MKDIR/MANY failed");
  for (int i = 0; i < 40; i++) {
    addnum(cat2(name, "F", ""), i);
    cat2(path, "/fat/MKDIR/MANY/", name);
    cat2(path, path, ".TXT");
    CHECK(writefile(path, path, strlen(path)));
  }
  n = listdir("/fat/MKDIR/MANY", 0, 0);
  if (n != 42)
    FAIL("a directory of 40 files lists %d entries, expected 42", n);
  for (int i = 0; i < 40; i++) {
    addnum(cat2(name, "F", ""), i);
    cat2(path, "/fat/MKDIR/MANY/", name);
    cat2(path, path, ".TXT");
    CHECK(expect(path, path, strlen(path)));
  }
  return 0;
}

static int
test_unlink(void)
{
  CHECK(fresh("/fat/UNLINK"));
  CHECK(writepat("/fat/UNLINK/X.TXT", 7, 3000));
  if (unlink("/fat/UNLINK/X.TXT") < 0)
    FAIL("unlink of a file failed");
  if (open("/fat/UNLINK/X.TXT", O_RDONLY) >= 0)
    FAIL("a deleted file still opens");
  if (unlink("/fat/UNLINK/X.TXT") == 0)
    FAIL("unlink of a deleted file succeeded");

  if (mkdir("/fat/UNLINK/D") < 0)
    FAIL("mkdir failed");
  CHECK(writepat("/fat/UNLINK/D/F.TXT", 7, 10));
  if (unlink("/fat/UNLINK/D") == 0)
    FAIL("unlink of a directory with a file in it succeeded");
  if (unlink("/fat/UNLINK/D/F.TXT") < 0)
    FAIL("unlink of D/F.TXT failed");
  int fd = open("/fat/UNLINK/D", O_RDONLY);
  if (fd < 0)
    FAIL("open of D failed");
  if (unlink("/fat/UNLINK/D") == 0)
    FAIL("unlink of an open directory succeeded");
  close(fd);
  if (unlink("/fat/UNLINK/D") < 0)
    FAIL("unlink of an empty directory failed");
  if (isdir("/fat/UNLINK/D"))
    FAIL("a deleted directory is still there");

  char *bad[] = {"/fat/UNLINK/.", "/fat/UNLINK/..",   "/fat",
                 "/fat/",         "/fat/UNLINK/NOPE", 0};
  for (char **p = bad; *p; p++)
    if (unlink(*p) == 0)
      FAIL("unlink %s succeeded", *p);

  // The name, and the entry's slot, can be used again.
  CHECK(writepat("/fat/UNLINK/X.TXT", 8, 1500));
  CHECK(expectpat("/fat/UNLINK/X.TXT", 8, 1500));
  if (listdir("/fat/UNLINK", 0, 0) != 3)
    FAIL("/fat/UNLINK should list ., .., and X.TXT");
  return 0;
}

static int
test_unlinkopen(void)
{
  char *path = "/fat/UNLINKOP/O.DAT";
  CHECK(fresh("/fat/UNLINKOP"));
  CHECK(writepat(path, 9, 3000));
  int fd = open(path, O_RDONLY);
  if (fd < 0)
    FAIL("open failed");
  if (unlink(path) < 0)
    FAIL("unlink of an open file failed");
  if (open(path, O_RDONLY) >= 0)
    FAIL("a deleted file still opens by name");

  // A new file with the same name, likely in the same slot.
  memset(buf, 'z', 500);
  CHECK(writefile(path, buf, 500));

  struct stat st;
  if (fstat(fd, &st) < 0 || st.size != 3000)
    FAIL("the deleted file's size changed to %ld", st.size);
  static char got[4096];
  int n = 0, r;
  while ((r = read(fd, got + n, sizeof(got) - n)) > 0)
    n += r;
  close(fd);
  if (n != 3000)
    FAIL("read %d bytes of the deleted file, expected 3000", n);
  for (int i = 0; i < 3000; i++)
    if (got[i] != pat(9, i))
      FAIL("the deleted file's contents changed at offset %d", i);
  memset(buf, 'z', 500);
  CHECK(expect(path, buf, 500));
  return 0;
}

// Count how many entries name each of nnames names.
struct counts {
  int n[20];
  int other;
};

static void
countname(char *name, void *arg)
{
  struct counts *c = arg;
  if (name[0] == 'S' && name[1] >= '0' && name[1] <= '9') {
    int k = atoi(name + 1);
    if (k < 20) {
      c->n[k]++;
      return;
    }
  }
  if (strcmp(name, ".") != 0 && strcmp(name, "..") != 0)
    c->other++;
}

static int
test_samename(void)
{
  char path[64];
  CHECK(fresh("/fat/SAMENAME"));
  for (int k = 0; k < 8; k++) {
    int pid = fork();
    if (pid < 0)
      FAIL("fork failed");
    if (pid == 0) {
      quiet = k > 0;
      for (int i = 0; i < 20; i++) {
        addnum(cat2(path, "/fat/SAMENAME/S", ""), i);
        cat2(path, path, ".TXT");
        int fd = open(path, O_CREATE | O_RDWR);
        if (fd < 0) {
          SAY("open %s with O_CREATE failed", path);
          exit(1);
        }
        close(fd);
      }
      exit(0);
    }
  }
  CHECK(waitall(8));
  struct counts c;
  memset(&c, 0, sizeof(c));
  CHECK(listdir("/fat/SAMENAME", countname, &c));
  for (int i = 0; i < 20; i++)
    if (c.n[i] != 1)
      FAIL("S%d.TXT is in the directory %d times", i, c.n[i]);
  if (c.other)
    FAIL("the directory has %d unexpected entries", c.other);
  return 0;
}

static void
cname(char *path, int k, int i)
{
  addnum(cat2(path, "/fat/CREATORS/C", ""), k);
  cat2(path, path, "_");
  addnum(path, i);
  cat2(path, path, ".TXT");
}

static int
test_creators(void)
{
  char path[64];
  CHECK(fresh("/fat/CREATORS"));
  for (int k = 0; k < 8; k++) {
    int pid = fork();
    if (pid < 0)
      FAIL("fork failed");
    if (pid == 0) {
      quiet = k > 0;
      for (int i = 0; i < 20; i++) {
        cname(path, k, i);
        if (writefile(path, path, strlen(path)) < 0)
          exit(1);
      }
      exit(0);
    }
  }
  CHECK(waitall(8));
  int n = listdir("/fat/CREATORS", 0, 0);
  if (n != 162)
    FAIL("the directory lists %d entries, expected 160 files, ., and ..", n);
  for (int k = 0; k < 8; k++) {
    for (int i = 0; i < 20; i++) {
      cname(path, k, i);
      CHECK(expect(path, path, strlen(path)));
    }
  }
  return 0;
}

static int
test_writers(void)
{
  char path[64];
  static char chunk[1024], got[1024];
  CHECK(fresh("/fat/WRITERS"));
  for (int k = 0; k < 8; k++) {
    int pid = fork();
    if (pid < 0)
      FAIL("fork failed");
    if (pid == 0) {
      quiet = k > 0;
      addnum(cat2(path, "/fat/WRITERS/W", ""), k);
      cat2(path, path, ".DAT");
      int fd = open(path, O_CREATE | O_WRONLY);
      if (fd < 0)
        exit(1);
      // A cluster at a time, so the eight files' clusters interleave.
      for (int i = 0; i < 40; i++) {
        memset(chunk, k * 40 + i, sizeof(chunk));
        if (write(fd, chunk, sizeof(chunk)) != sizeof(chunk)) {
          SAY("write %d to %s failed", i, path);
          exit(1);
        }
      }
      close(fd);
      exit(0);
    }
  }
  CHECK(waitall(8));
  for (int k = 0; k < 8; k++) {
    addnum(cat2(path, "/fat/WRITERS/W", ""), k);
    cat2(path, path, ".DAT");
    int fd = open(path, O_RDONLY);
    if (fd < 0)
      FAIL("open %s failed", path);
    for (int i = 0; i < 40; i++) {
      memset(chunk, k * 40 + i, sizeof(chunk));
      if (read(fd, got, sizeof(got)) != sizeof(got) ||
          memcmp(got, chunk, sizeof(got)) != 0) {
        close(fd);
        FAIL("%s: cluster %d holds the wrong bytes (two files sharing a "
             "cluster?)",
             path, i);
      }
    }
    if (read(fd, got, 1) != 0)
      FAIL("%s is longer than 40 clusters", path);
    close(fd);
  }
  return 0;
}

static int
test_churn(void)
{
  char path[64];
  CHECK(fresh("/fat/CHURN"));
  CHECK(writepat("/fat/CHURN/FIXED.TXT", 10, 2500));
  for (int k = 0; k < 8; k++) {
    int pid = fork();
    if (pid < 0)
      FAIL("fork failed");
    if (pid == 0) {
      quiet = k > 0;
      for (int i = 0; i < 25; i++) {
        if (k >= 6) {
          // Two readers, of the directory and a file in it.
          if (listdir("/fat/CHURN", 0, 0) < 0 ||
              expectpat("/fat/CHURN/FIXED.TXT", 10, 2500) < 0)
            exit(1);
          continue;
        }
        addnum(cat2(path, "/fat/CHURN/K", ""), k);
        cat2(path, path, "_");
        addnum(path, i % 4);
        cat2(path, path, ".TXT");
        int size = 500 + (k * 25 + i) * 37 % 3000;
        if (writepat(path, k * 25 + i, size) < 0 ||
            expectpat(path, k * 25 + i, size) < 0)
          exit(1);
        if (unlink(path) < 0) {
          SAY("unlink %s failed", path);
          exit(1);
        }
      }
      exit(0);
    }
  }
  CHECK(waitall(8));
  int n = listdir("/fat/CHURN", 0, 0);
  if (n != 3)
    FAIL("the directory lists %d entries, expected ., .., and FIXED.TXT", n);
  return expectpat("/fat/CHURN/FIXED.TXT", 10, 2500);
}

struct test {
  int (*f)(void);
  int week;
  char *name;
} tests[] = {
  {test_read, 1, "read"},
  {test_big, 1, "big"},
  {test_frag, 1, "frag"},
  {test_dirs, 1, "dirs"},
  {test_case, 1, "case"},
  {test_ls, 1, "ls"},
  {test_share, 1, "share"},
  {test_readers, 1, "readers"},
  {test_create, 2, "create"},
  {test_append, 2, "append"},
  {test_trunc, 2, "trunc"},
  {test_mkdir, 2, "mkdir"},
  {test_unlink, 2, "unlink"},
  {test_unlinkopen, 2, "unlinkopen"},
  {test_samename, 2, "samename"},
  {test_creators, 2, "creators"},
  {test_writers, 2, "writers"},
  {test_churn, 2, "churn"},
  {0, 0, 0},
};

int
main(int argc, char *argv[])
{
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
      printf("fattest: no test named %s\n", only);
      exit(1);
    }
  } else if (argc > 2) {
    printf("Usage: fattest [week1 | week2 | NAME]\n");
    exit(1);
  }

  int failed = 0;
  for (struct test *t = tests; t->name; t++) {
    if (only && strcmp(only, t->name) != 0)
      continue;
    if (week && t->week != week)
      continue;
    // Each test runs in its own process, so a test the kernel kills
    // doesn't end the rest.
    int pid = fork();
    if (pid < 0) {
      printf("%s: fork failed before the test could start\n", t->name);
      failed += 1;
      continue;
    }
    if (pid == 0) {
      T = t->name;
      exit(t->f() == 0 ? 0 : 1);
    }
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
  if (failed)
    exit(1);
  if (week)
    printf("ALL WEEK %d FAT TESTS PASSED\n", week);
  else if (!only)
    printf("ALL FAT TESTS PASSED\n");
  exit(0);
}
