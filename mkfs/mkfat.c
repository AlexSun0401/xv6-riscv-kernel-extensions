// mkfat: build fat.img, a FAT32 disk image for xv6's second disk.
//
//   mkfs/mkfat fat.img
//
// The layout, in 512-byte sectors:
//
//   [ reserved: 32 ][ FAT 1 ][ FAT 2 ][ data: clusters 2, 3, ... ]
//
// Sector 0 is the boot sector, 1 the FSInfo sector, and 6 and 7 their
// backups. A cluster is 2 sectors, 1024 bytes, which is one xv6 block, and
// every region starts on an even sector, so every cluster and every block of
// the FAT is exactly one xv6 block. FAT32 needs at least 65,525 clusters,
// so the image is about 65 MiB, but it's written sparse: only the sectors
// that hold something take space on your disk.
//
// The files on it are in mkfs/fatfiles.h, which user/fattest.c checks.

#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "mkfs/fatfiles.h"

#define SECTOR    512
#define CLUSTER   1024
#define RESERVED  32
#define NFATS     2
#define NCLUSTERS 66000 // clusters 2 .. NCLUSTERS + 1

// Sectors per FAT: 4 bytes per entry, for entries 0 and 1 too, rounded up
// to an even number of sectors.
#define FATSECTORS ((((NCLUSTERS + 2) * 4 + SECTOR - 1) / SECTOR + 1) & ~1)
#define DATASECTOR (RESERVED + NFATS * FATSECTORS)
#define NSECTORS   (DATASECTOR + NCLUSTERS * (CLUSTER / SECTOR))

#define EOC          0x0FFFFFFF
#define ATTR_VOLUME  0x08
#define ATTR_DIR     0x10
#define ATTR_ARCHIVE 0x20

// 2026-01-01 12:00:00, the time on every file: xv6 has no clock.
#define DATE ((2026 - 1980) << 9 | 1 << 5 | 1)
#define TIME (12 << 11)

static int fd;
static unsigned int fat[NCLUSTERS + 2];

static void
put16(unsigned char *p, unsigned int v)
{
  p[0] = v;
  p[1] = v >> 8;
}

static void
put32(unsigned char *p, unsigned int v)
{
  put16(p, v);
  put16(p + 2, v >> 16);
}

static void
wsect(unsigned int sector, void *buf, int n)
{
  if (pwrite(fd, buf, n, (off_t)sector * SECTOR) != n) {
    perror("mkfat: write");
    exit(1);
  }
}

static unsigned int
csect(unsigned int c)
{
  return DATASECTOR + (c - 2) * (CLUSTER / SECTOR);
}

// Write a file's bytes to its chain of clusters.
static void
wfile(unsigned int first, unsigned char *data, int n)
{
  unsigned char buf[CLUSTER];
  for (unsigned int c = first, off = 0; off < n; c = fat[c], off += CLUSTER) {
    memset(buf, 0, CLUSTER);
    memcpy(buf, data + off, n - off < CLUSTER ? n - off : CLUSTER);
    wsect(csect(c), buf, CLUSTER);
  }
}

// Link clusters into a chain, in the order given.
static void
chain(unsigned int *cs, int n)
{
  for (int i = 0; i < n; i++)
    fat[cs[i]] = (i + 1 < n) ? cs[i + 1] : EOC;
}

// Fill in a directory entry. name is the 11-byte 8.3 name.
static void
entry(unsigned char *e, char *name, int attr, unsigned int first,
      unsigned int size)
{
  memset(e, 0, 32);
  memcpy(e, name, 11);
  e[11] = attr;
  put16(e + 14, TIME);
  put16(e + 16, DATE);
  put16(e + 18, DATE);
  put16(e + 20, first >> 16);
  put16(e + 22, TIME);
  put16(e + 24, DATE);
  put16(e + 26, first & 0xFFFF);
  put32(e + 28, size);
}

int
main(int argc, char *argv[])
{
  if (argc != 2) {
    fprintf(stderr, "Usage: mkfat fat.img\n");
    exit(1);
  }
  fd = open(argv[1], O_RDWR | O_CREAT | O_TRUNC, 0666);
  if (fd < 0) {
    perror(argv[1]);
    exit(1);
  }
  if (ftruncate(fd, (off_t)NSECTORS * SECTOR) < 0) {
    perror("mkfat: ftruncate");
    exit(1);
  }

  // The boot sector, with its BIOS parameter block.
  unsigned char boot[SECTOR];
  memset(boot, 0, SECTOR);
  boot[0] = 0xEB; // a jump over the parameters, which nothing here runs
  boot[1] = 0x58;
  boot[2] = 0x90;
  memcpy(boot + 3, "XV6MKFAT", 8);
  put16(boot + 11, SECTOR);     // bytes per sector
  boot[13] = CLUSTER / SECTOR;  // sectors per cluster
  put16(boot + 14, RESERVED);   // reserved sectors
  boot[16] = NFATS;             // number of FATs
  boot[21] = 0xF8;              // media: a fixed disk
  put16(boot + 24, 32);         // sectors per track, for BIOSes
  put16(boot + 26, 64);         // heads, for BIOSes
  put32(boot + 32, NSECTORS);   // total sectors
  put32(boot + 36, FATSECTORS); // sectors per FAT
  put32(boot + 44, 2);          // first cluster of the root directory
  put16(boot + 48, 1);          // FSInfo sector
  put16(boot + 50, 6);          // backup boot sector
  boot[64] = 0x80;              // drive number
  boot[66] = 0x29;              // the next three fields are present
  put32(boot + 67, 0x0344F00D); // volume id
  memcpy(boot + 71, "XV6FAT     ", 11);
  memcpy(boot + 82, "FAT32   ", 8);
  boot[510] = 0x55;
  boot[511] = 0xAA;
  wsect(0, boot, SECTOR);
  wsect(6, boot, SECTOR);

  // FSInfo: the count of free clusters, and where to look for one, are
  // hints that xv6 doesn't keep up to date, so mark them unknown.
  unsigned char info[SECTOR];
  memset(info, 0, SECTOR);
  put32(info, 0x41615252);
  put32(info + 484, 0x61417272);
  put32(info + 488, 0xFFFFFFFF);
  put32(info + 492, 0xFFFFFFFF);
  put32(info + 508, 0xAA550000);
  wsect(1, info, SECTOR);
  wsect(7, info, SECTOR);

  // Entries 0 and 1 are reserved: the media byte, and "shut down cleanly,
  // no errors".
  fat[0] = 0x0FFFFF00 | 0xF8;
  fat[1] = 0x0FFFFFFF;

  // Clusters, in order: the root directory, README.TXT, the DOCS
  // directory, NOTES.TXT, BIG.DAT, and then FRAG.TXT on every third
  // cluster, with the two between each left free.
  unsigned int root = 2, readme = 3, docs = 4, notes = 5, big = 6;
  unsigned int cs[BIG_SIZE / CLUSTER];
  fat[root] = fat[readme] = fat[docs] = fat[notes] = EOC;
  for (int i = 0; i < BIG_SIZE / CLUSTER; i++)
    cs[i] = big + i;
  chain(cs, BIG_SIZE / CLUSTER);
  unsigned int frag = big + BIG_SIZE / CLUSTER;
  int nfrag = (FRAG_SIZE + CLUSTER - 1) / CLUSTER;
  for (int i = 0; i < nfrag; i++)
    cs[i] = frag + 3 * i;
  chain(cs, nfrag);

  // The files' contents.
  static unsigned char data[BIG_SIZE];
  wfile(readme, (unsigned char *)README_TEXT, strlen(README_TEXT));
  wfile(notes, (unsigned char *)NOTES_TEXT, strlen(NOTES_TEXT));
  for (int i = 0; i < BIG_SIZE; i++)
    data[i] = big_byte(i);
  wfile(big, data, BIG_SIZE);
  for (int i = 0; i < FRAG_SIZE; i++)
    data[i] = frag_byte(i);
  wfile(frag, data, FRAG_SIZE);

  // The root directory: the volume label first, as other systems put it.
  unsigned char dir[CLUSTER];
  memset(dir, 0, CLUSTER);
  entry(dir + 0 * 32, "XV6FAT     ", ATTR_VOLUME, 0, 0);
  entry(dir + 1 * 32, "README  TXT", ATTR_ARCHIVE, readme, strlen(README_TEXT));
  entry(dir + 2 * 32, "DOCS       ", ATTR_DIR, docs, 0);
  entry(dir + 3 * 32, "BIG     DAT", ATTR_ARCHIVE, big, BIG_SIZE);
  entry(dir + 4 * 32, "FRAG    TXT", ATTR_ARCHIVE, frag, FRAG_SIZE);
  wsect(csect(root), dir, CLUSTER);

  // DOCS: "." is DOCS itself, and ".." is the root, which is cluster 0 in
  // a ".." entry.
  memset(dir, 0, CLUSTER);
  entry(dir + 0 * 32, ".          ", ATTR_DIR, docs, 0);
  entry(dir + 1 * 32, "..         ", ATTR_DIR, 0, 0);
  entry(dir + 2 * 32, "NOTES   TXT", ATTR_ARCHIVE, notes, strlen(NOTES_TEXT));
  wsect(csect(docs), dir, CLUSTER);

  // Both copies of the FAT. Only the used part is written: the rest of
  // the image is already zero, which is "free".
  unsigned char buf[SECTOR];
  unsigned int used = frag + 3 * (nfrag - 1) + 1;
  for (int f = 0; f < NFATS; f++) {
    for (unsigned int s = 0; s * (SECTOR / 4) < used; s++) {
      for (int i = 0; i < SECTOR / 4; i++) {
        unsigned int c = s * (SECTOR / 4) + i;
        put32(buf + 4 * i, c < NCLUSTERS + 2 ? fat[c] : 0);
      }
      wsect(RESERVED + f * FATSECTORS + s, buf, SECTOR);
    }
  }

  close(fd);
  return 0;
}
