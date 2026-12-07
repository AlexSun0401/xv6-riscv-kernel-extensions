//
// FAT32, on the second disk, under /fat.
//
// Five layers, from the bottom:
//   + The disk: the boot sector, the FAT, and clusters (given).
//   + Names: 8.3 names, and directory entries (given).
//   + Nodes: the in-memory copy of each file in use, like inodes.
//   + Clusters: following, growing, and freeing a file's chain.
//   + Directories and paths, and the functions file.c and sysfile.c call.
//
// The locks, and what each protects:
//   ntable.lock   (spinlock)  every node's dir, index, and ref
//   node->lock    (sleeplock) the node's other fields, and, for a
//                             directory, its entries
//   fatfs.lock    (sleeplock) allocating and freeing FAT entries, and fatfs.next
//   a buf's lock  (bread)     the block's bytes
//
// They're taken in this order: a directory's node, then a node in it,
// then fatfs.lock, then a buf. ntable.lock is held only briefly, and never
// while sleeping.
//
// Your code goes where it says TODO.
//

#include "types.h"
#include "riscv.h"
#include "defs.h"
#include "param.h"
#include "stat.h"
#include "spinlock.h"
#include "sleeplock.h"
#include "fs.h"
#include "buf.h"
#include "fcntl.h"
#include "fat.h"

#define min(a, b) ((a) < (b) ? (a) : (b))

struct fatfs fatfs;

struct {
  struct spinlock lock;
  struct fatnode node[NFATNODE];
} ntable;

// The names of every directory's first two entries.
static char DOT[11] = ".          ";
static char DOTDOT[11] = "..         ";

// 2026-01-01 12:00:00, the time on every file: xv6 has no clock.
#define DATE ((2026 - 1980) << 9 | 1 << 5 | 1)
#define TIME (12 << 11)

static uint allocclus(uint prev);
static void freechain(uint c);

//
// The disk.
//

static uint
get16(uchar *p)
{
  return p[0] | p[1] << 8;
}

static uint
get32(uchar *p)
{
  return get16(p) | get16(p + 2) << 16;
}

// Read the boot sector, check that it's a disk mkfat could have made, and
// set up fatfs and the node table. Called once, by the first process, since
// it reads the disk.
void
fatinit(void)
{
  initsleeplock(&fatfs.lock, "fatfs");
  initlock(&ntable.lock, "ntable");
  for (int i = 0; i < NFATNODE; i++)
    initsleeplock(&ntable.node[i].lock, "fatnode");
  if (!virtio_disk_present(FATDEV)) {
    // QEMU was started without fat.img: fatfs.root stays 0, and every
    // /fat path fails.
    printk("fat: no disk\n");
    return;
  }

  // Block 0 holds sectors 0 and 1: the boot sector and FSInfo.
  struct buf *b = bread(FATDEV, 0);
  uchar *p = b->data;
  uint bytes = get16(p + 11); // bytes per sector
  uint spc = p[13];           // sectors per cluster
  uint reserved = get16(p + 14);
  uint nfats = p[16];
  uint rootents = get16(p + 17); // 0 for FAT32
  uint fat16 = get16(p + 22);    // sectors per FAT for FAT12/16; 0 for FAT32
  uint total = get32(p + 32);
  uint fatsize = get32(p + 36); // sectors per FAT
  uint root = get32(p + 44);
  int signed_ok = p[510] == 0x55 && p[511] == 0xAA;
  brelse(b);

  // A cluster must be one block, and every region must start on a block.
  if (!signed_ok || bytes != 512 || bytes * spc != BSIZE || rootents != 0 ||
      fat16 != 0 || nfats < 1 || reserved % 2 != 0 || fatsize % 2 != 0)
    panic("fatinit: not a FAT32 disk from mkfat");

  fatfs.fatblock = reserved / 2;
  fatfs.fatblocks = fatsize / 2;
  fatfs.nfats = nfats;
  fatfs.datablock = (reserved + nfats * fatsize) / 2;
  fatfs.nclusters = (total - reserved - nfats * fatsize) / spc;
  fatfs.root = root;
  fatfs.next = 2;
  if (fatfs.nclusters < 65525 || fatsize * 128 < fatfs.nclusters + 2 ||
      root < 2 || root >= fatfs.nclusters + 2)
    panic("fatinit: bad FAT32 geometry");
  printk("fat: %d clusters\n", fatfs.nclusters);
}

// Is FAT entry value c the end of a chain? Anything that isn't a cluster
// number counts, so a damaged disk ends a chain rather than panicking.
static int
ateoc(uint c)
{
  return c < 2 || c >= fatfs.nclusters + 2;
}

// FAT entry c: the cluster after c in its chain, FAT_FREE, or an end of
// chain. Atomic on its own, since it holds the FAT's block while it reads.
uint
fat_get(uint c)
{
  if (c < 2 || c >= fatfs.nclusters + 2)
    panic("fat_get");
  uint v;
  struct buf *b = bread(FATDEV, fatfs.fatblock + c / (BSIZE / 4));
  memmove(&v, b->data + c % (BSIZE / 4) * 4, 4);
  brelse(b);
  return v & FAT_MASK;
}

// Set FAT entry c to v, in every copy of the FAT, and write it to the disk.
// Atomic on its own, but a fat_get followed by a fat_set is not.
void
fat_set(uint c, uint v)
{
  if (c < 2 || c >= fatfs.nclusters + 2)
    panic("fat_set");
  for (int f = 0; f < fatfs.nfats; f++) {
    uint old;
    struct buf *b =
      bread(FATDEV, fatfs.fatblock + f * fatfs.fatblocks + c / (BSIZE / 4));
    uchar *p = b->data + c % (BSIZE / 4) * 4;
    memmove(&old, p, 4);
    v = (old & ~FAT_MASK) | (v & FAT_MASK); // keep the reserved top bits
    memmove(p, &v, 4);
    bwrite(b);
    brelse(b);
  }
}

// The block holding cluster c.
uint
cblock(uint c)
{
  if (c < 2 || c >= fatfs.nclusters + 2)
    panic("cblock");
  return fatfs.datablock + (c - 2);
}

//
// Names and entries.
//

static int
legal(char c)
{
  char *ok = "!#$%&'()-@^_`{}~";
  if ((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9'))
    return 1;
  for (; *ok; ok++)
    if (c == *ok)
      return 1;
  return 0;
}

// Turn the len bytes at s, such as "notes.txt", into an 11-byte 8.3 name,
// "NOTES   TXT". Returns -1 for a name that isn't a legal 8.3 name.
int
fat_name(char *s, int len, char *out)
{
  memset(out, ' ', 11);
  if (len == 1 && s[0] == '.') {
    memmove(out, DOT, 11);
    return 0;
  }
  if (len == 2 && s[0] == '.' && s[1] == '.') {
    memmove(out, DOTDOT, 11);
    return 0;
  }
  int i = 0, n = 0;
  for (; i < len && s[i] != '.'; i++) {
    char c = (s[i] >= 'a' && s[i] <= 'z') ? s[i] - 'a' + 'A' : s[i];
    if (n == 8 || !legal(c))
      return -1;
    out[n++] = c;
  }
  if (n == 0)
    return -1;
  if (i == len)
    return 0;
  i++; // the dot
  if (i == len)
    return -1;
  for (n = 0; i < len; i++) {
    char c = (s[i] >= 'a' && s[i] <= 'z') ? s[i] - 'a' + 'A' : s[i];
    if (n == 3 || !legal(c))
      return -1;
    out[8 + n++] = c;
  }
  return 0;
}

// Turn an entry's 8.3 name back into "NOTES.TXT", for struct dirent.
void
fat_showname(struct fatdirent *de, char *out)
{
  int n = 0;
  memset(out, 0, DIRSIZ);
  for (int i = 0; i < 8 && de->name[i] != ' '; i++)
    out[n++] = de->name[i];
  if (de->name[8] != ' ') {
    out[n++] = '.';
    for (int i = 8; i < 11 && de->name[i] != ' '; i++)
      out[n++] = de->name[i];
  }
}

// An entry's first cluster, which is split in two halves.
uint
entfirst(struct fatdirent *de)
{
  return (uint)de->fstclushi << 16 | de->fstcluslo;
}

void
setfirst(struct fatdirent *de, uint c)
{
  de->fstclushi = c >> 16;
  de->fstcluslo = c & 0xFFFF;
}

// Fill in a new entry.
static void
mkent(struct fatdirent *de, char *name, int attr, uint first)
{
  memset(de, 0, sizeof(*de));
  memmove(de->name, name, 11);
  de->attr = attr;
  setfirst(de, first);
  de->crttime = de->wrttime = TIME;
  de->crtdate = de->wrtdate = de->lstaccdate = DATE;
}

// Read the block holding entry index of the directory starting at cluster
// dir. Returns it locked; the entry is entry(b, index).
static struct buf *
entbread(uint dir, uint index)
{
  uint c = dir;
  for (uint i = index / ENTPERCLUS; i > 0; i--) {
    c = fat_get(c);
    if (ateoc(c))
      panic("entbread: past the directory's end");
  }
  return bread(FATDEV, cblock(c));
}

static struct fatdirent *
entry(struct buf *b, uint index)
{
  return (struct fatdirent *)b->data + index % ENTPERCLUS;
}

//
// Nodes.
//

// Find the node for the entry at (dir, index), or take an unused one, and
// add a reference. Doesn't lock it or read the disk. Returns 0 if every
// node is in use.
static struct fatnode *
nget(uint dir, uint index)
{
  struct fatnode *empty = 0;

  acquire(&ntable.lock);
  for (int i = 0; i < NFATNODE; i++) {
    struct fatnode *n = &ntable.node[i];
    if (n->ref > 0 && n->dir == dir && n->index == index) {
      n->ref++;
      release(&ntable.lock);
      return n;
    }
    if (n->ref == 0 && empty == 0)
      empty = n;
  }
  if (empty) {
    empty->dir = dir;
    empty->index = index;
    empty->ref = 1;
    empty->valid = 0;
    empty->unlinked = 0;
  }
  release(&ntable.lock);
  return empty;
}

// Add a reference to a node that already has one.
static struct fatnode *
ndup(struct fatnode *n)
{
  acquire(&ntable.lock);
  n->ref++;
  release(&ntable.lock);
  return n;
}

// Lock a node, and read its entry the first time.
void
nlock(struct fatnode *n)
{
  if (n == 0 || n->ref < 1)
    panic("nlock");
  acquiresleep(&n->lock);
  if (!n->valid) {
    if (n->dir == 0) {
      // The root directory: no entry.
      n->attr = ATTR_DIRECTORY;
      n->first = fatfs.root;
      n->size = 0;
    } else {
      struct buf *b = entbread(n->dir, n->index);
      struct fatdirent *de = entry(b, n->index);
      n->attr = de->attr;
      n->first = entfirst(de);
      n->size = de->filesize;
      brelse(b);
    }
    n->valid = 1;
  }
}

void
nunlock(struct fatnode *n)
{
  if (n == 0 || !holdingsleep(&n->lock) || n->ref < 1)
    panic("nunlock");
  releasesleep(&n->lock);
}

// Drop a reference. If it's the last one, and the node's entry has been
// deleted, free its clusters: nobody can open the file any more.
// Don't hold the node's lock when calling this.
static void
nput(struct fatnode *n)
{
  acquire(&ntable.lock);
  if (n->ref == 1 && n->valid && n->unlinked) {
    // The last reference keeps this slot busy while we free its chain.
    acquiresleep(&n->lock);
    release(&ntable.lock);
    freechain(n->first);
    n->first = 0;
    n->size = 0;
    n->valid = 0;
    releasesleep(&n->lock);
    acquire(&ntable.lock);
  }
  n->ref--;
  release(&ntable.lock);
}

// Write a locked node's first cluster and size into its entry, unless it
// has none (the root, or a file that's been deleted).
void
writeentry(struct fatnode *n)
{
  if (n->dir == 0 || n->unlinked)
    return;
  struct buf *b = entbread(n->dir, n->index);
  struct fatdirent *de = entry(b, n->index);
  setfirst(de, n->first);
  de->filesize = (n->attr & ATTR_DIRECTORY) ? 0 : n->size;
  de->wrttime = TIME;
  de->wrtdate = de->lstaccdate = DATE;
  bwrite(b);
  brelse(b);
}

//
// Clusters.
//

// The cluster holding bytes i * BSIZE up to (i + 1) * BSIZE of a locked
// node, or 0 if its chain is shorter than that. With alloc, grow the chain
// instead, by at most one cluster: a write never skips past the end.
uint
cmap(struct fatnode *n, uint i, int alloc)
{
  uint c = n->first;
  if (c == 0 && alloc && i == 0)
    n->first = c = allocclus(0);

  while (i > 0 && !ateoc(c)) {
    uint next = fat_get(c);
    if (ateoc(next) && alloc && i == 1)
      return allocclus(c);
    c = next;
    i--;
  }
  return ateoc(c) ? 0 : c;
}

// Find a free cluster, mark it the end of a chain, zero it, and link prev
// to it (unless prev is 0). Returns 0 if the disk is full.
static uint
allocclus(uint prev)
{
  acquiresleep(&fatfs.lock);
  uint start = fatfs.next;
  do {
    uint c = fatfs.next++;
    if (fatfs.next == fatfs.nclusters + 2)
      fatfs.next = 2;
    if (fat_get(c) != FAT_FREE)
      continue;

    fat_set(c, FAT_EOC);
    releasesleep(&fatfs.lock);

    struct buf *b = bread(FATDEV, cblock(c));
    memset(b->data, 0, BSIZE);
    bwrite(b);
    brelse(b);
    if (prev)
      fat_set(prev, c);
    return c;
  } while (fatfs.next != start);
  releasesleep(&fatfs.lock);
  return 0;
}

// Free the chain starting at cluster c.
static void
freechain(uint c)
{
  while (!ateoc(c)) {
    uint next = fat_get(c);
    acquiresleep(&fatfs.lock);
    fat_set(c, FAT_FREE);
    releasesleep(&fatfs.lock);
    c = next;
  }
}

//
// Directories.
//

// Find the first entry at or after *index in the directory starting at
// cluster dir that is a file or directory: not deleted, a long-name piece,
// or the volume's label. Copies it to *de, sets *index to its index, and
// returns 1, or returns 0 at the end of the directory.
static int
dirnext(uint dir, uint *index, struct fatdirent *de)
{
  uint c = dir, ci = 0, i = *index;
  for (; ci < i / ENTPERCLUS; ci++) {
    c = fat_get(c);
    if (ateoc(c))
      return 0;
  }
  while (1) {
    struct buf *b = bread(FATDEV, cblock(c));
    for (; i < (ci + 1) * ENTPERCLUS; i++) {
      struct fatdirent *e = entry(b, i);
      if (e->name[0] == ENT_END) {
        brelse(b);
        return 0;
      }
      // ATTR_LFN includes ATTR_VOLUME_ID, so this skips both.
      if (e->name[0] == ENT_DELETED || (e->attr & ATTR_VOLUME_ID))
        continue;
      *de = *e;
      *index = i;
      brelse(b);
      return 1;
    }
    brelse(b);
    c = fat_get(c);
    if (ateoc(c))
      return 0;
    ci++;
  }
}

// Find the entry called name in the directory starting at cluster dir.
// Returns its index, or -1.
static int
dirfind(uint dir, char *name, struct fatdirent *de)
{
  for (uint i = 0; dirnext(dir, &i, de); i++)
    if (memcmp(de->name, name, 11) == 0)
      return i;
  return -1;
}

// Add an entry to a locked directory, in the first unused slot, growing the
// directory by a cluster if every slot is taken. Returns its index, or -1
// if the disk is full. The caller has checked that the name is new.
static int
diradd(struct fatnode *dp, char *name, int attr, uint first)
{
  uint c = dp->first, i = 0;
  while (1) {
    struct buf *b = bread(FATDEV, cblock(c));
    for (int j = 0; j < ENTPERCLUS; j++, i++) {
      struct fatdirent *de = entry(b, j);
      if (de->name[0] == ENT_END || de->name[0] == ENT_DELETED) {
        mkent(de, name, attr, first);
        bwrite(b);
        brelse(b);
        return i;
      }
    }
    brelse(b);
    uint next = fat_get(c);
    // A new cluster is zeroed, so it's all ENT_END.
    if (ateoc(next) && (next = allocclus(c)) == 0)
      return -1;
    c = next;
  }
}

// Is a locked directory empty, but for "." and ".."?
int
dirempty(struct fatnode *dp)
{
  struct fatdirent de;
  for (uint i = 0; dirnext(dp->first, &i, &de); i++)
    if (memcmp(de.name, DOT, 11) != 0 && memcmp(de.name, DOTDOT, 11) != 0)
      return 0;
  return 1;
}

// The node of a locked directory's parent.
static struct fatnode *
parent(struct fatnode *dp)
{
  if (dp->dir == 0)
    return ndup(dp); // the root is its own parent
  // dp's entry is in its parent, so dp->dir is the parent's first cluster.
  uint p = dp->dir;
  if (p == fatfs.root)
    return nget(0, 0);
  // But the parent's node is known by the parent's own entry, which is in
  // the grandparent: its "..". Scanning these two without their locks is
  // safe because the entries we want can't change: a directory with
  // something in it can't be deleted, and nothing renames.
  struct fatdirent de;
  if (dirfind(p, DOTDOT, &de) < 0)
    return 0;
  uint g = entfirst(&de) ? entfirst(&de) : fatfs.root;
  for (uint i = 0; dirnext(g, &i, &de); i++)
    if ((de.attr & ATTR_DIRECTORY) && entfirst(&de) == p &&
        memcmp(de.name, DOT, 11) != 0 && memcmp(de.name, DOTDOT, 11) != 0)
      return nget(g, i);
  return 0;
}

// Look name up in a locked directory. Returns its node, with a reference
// and unlocked, or 0.
static struct fatnode *
lookup(struct fatnode *dp, char *name)
{
  // "." and ".." are entries on disk, but not the entries that name these
  // directories, so they'd give the wrong nodes.
  if (memcmp(name, DOT, 11) == 0)
    return ndup(dp);
  if (memcmp(name, DOTDOT, 11) == 0)
    return parent(dp);
  struct fatdirent de;
  int i = dirfind(dp->first, name, &de);
  if (i < 0)
    return 0;
  return nget(dp->first, i);
}

//
// Paths.
//

// Like skipelem in fs.c, but without copying: the next element of path
// is *len bytes at *elem.
static char *
skipelem(char *path, char **elem, int *len)
{
  while (*path == '/')
    path++;
  if (*path == 0)
    return 0;
  *elem = path;
  while (*path != '/' && *path != 0)
    path++;
  *len = path - *elem;
  while (*path == '/')
    path++;
  return path;
}

// Walk a path from the root, like namex in fs.c. Returns the node it names,
// with a reference and unlocked, or 0. With wantparent, return its parent
// directory instead, and put the last element's 8.3 name in name.
static struct fatnode *
fatwalk(char *path, int wantparent, char *name)
{
  char *elem, last[11];
  int len;
  struct fatnode *n, *next;

  if (name == 0)
    name = last;
  if (fatfs.root == 0 || (n = nget(0, 0)) == 0)
    return 0;
  while ((path = skipelem(path, &elem, &len)) != 0) {
    if (fat_name(elem, len, name) < 0) {
      nput(n);
      return 0;
    }
    nlock(n);
    if (!(n->attr & ATTR_DIRECTORY)) {
      nunlock(n);
      nput(n);
      return 0;
    }
    if (wantparent && *path == 0) {
      nunlock(n);
      return n;
    }
    next = lookup(n, name);
    nunlock(n);
    nput(n);
    if (next == 0)
      return 0;
    n = next;
  }
  if (wantparent) {
    nput(n);
    return 0;
  }
  return n;
}

//
// Files. The node is locked by the caller for each of these.
//

// Read up to len bytes from offset off. Returns the count, 0 at the end of
// the file, or -1.
int
fat_read(struct fatnode *n, int user_dst, uint64 dst, uint off, uint len)
{
  if (off >= n->size)
    return 0;
  len = min(len, n->size - off);

  uint total = 0;
  while (total < len) {
    uint c = cmap(n, off / BSIZE, 0);
    if (c == 0)
      break;
    uint count = min(len - total, BSIZE - off % BSIZE);
    struct buf *b = bread(FATDEV, cblock(c));
    int err =
      either_copyout(user_dst, dst + total, b->data + off % BSIZE, count);
    brelse(b);
    if (err < 0)
      return -1;
    off += count;
    total += count;
  }
  return total;
}

// Write len bytes at offset off, growing the file. Returns the count, which
// is less than len if the disk fills up, or -1.
int
fat_write(struct fatnode *n, int user_src, uint64 src, uint off, uint len)
{
  uint total, count;
  if (off > n->size || off + len < off)
    return -1;

  for (total = 0; total < len; total += count, off += count, src += count) {
    uint c = cmap(n, off / BSIZE, 1);
    if (c == 0)
      break;
    struct buf *b = bread(FATDEV, cblock(c));
    count = min(len - total, BSIZE - off % BSIZE);
    if (user_src)
      count = min(count, PGSIZE - src % PGSIZE);
    if (either_copyin(b->data + off % BSIZE, user_src, src, count) < 0) {
      brelse(b);
      if (off >= n->size && off % BSIZE == 0) {
        if (off == 0)
          n->first = 0;
        else
          fat_set(cmap(n, off / BSIZE - 1, 0), FAT_EOC);
        freechain(c);
      }
      break;
    }
    bwrite(b);
    brelse(b);
  }
  if (off > n->size) {
    n->size = off;
    writeentry(n);
  }
  if (total == 0 && len > 0)
    return -1;
  return total;
}

// Copy the next entry at or after *off out as a struct dirent, and move
// *off past it. Returns sizeof(struct dirent), 0 at the end, or -1.
int
fat_readdir(struct fatnode *n, int user_dst, uint64 dst, uint *off)
{
  struct fatdirent de;
  struct dirent d;
  uint i = *off;

  if (!dirnext(n->first, &i, &de))
    return 0;
  d.inum = i + 1; // ls skips entries with inum 0
  fat_showname(&de, d.name);
  if (either_copyout(user_dst, dst, &d, sizeof(d)) == -1)
    return -1;
  *off = i + 1;
  return sizeof(d);
}

void
fat_stat(struct fatnode *n, struct stat *st)
{
  st->dev = FATDEV;
  st->ino = n - ntable.node + 1; // no inode numbers in FAT: the node's slot
  st->type = (n->attr & ATTR_DIRECTORY) ? T_DIR : T_FILE;
  st->nlink = 1;
  st->size = n->size;
}

//
// What sysfile.c and file.c call. The paths are what follows "/fat".
//

// Empty a locked file. Writes the entry before freeing the old chain, so a
// crash between the two leaves lost clusters, not an entry pointing at
// free ones.
static void
fattrunc(struct fatnode *n)
{
  uint first = n->first;
  n->first = 0;
  n->size = 0;
  writeentry(n);
  freechain(first);
}

// O_CREATE: return the node for path, creating an empty file there if
// nothing is. With a reference, unlocked, or 0.
static struct fatnode *
fatcreate(char *path)
{
  char name[11];
  struct fatdirent de;
  struct fatnode *dp = fatwalk(path, 1, name);
  if (dp == 0)
    return 0;
  if (memcmp(name, DOT, 11) == 0 || memcmp(name, DOTDOT, 11) == 0) {
    nput(dp);
    return 0;
  }

  nlock(dp);
  int index = dirfind(dp->first, name, &de);
  if (index < 0)
    index = diradd(dp, name, ATTR_ARCHIVE, 0);
  struct fatnode *n = index < 0 ? 0 : nget(dp->first, index);
  nunlock(dp);
  nput(dp);
  return n;
}

struct fatnode *
fat_open(char *path, int omode)
{
  struct fatnode *n;

  if (omode & O_CREATE)
    n = fatcreate(path);
  else
    n = fatwalk(path, 0, 0);
  if (n == 0)
    return 0;
  nlock(n);
  if ((n->attr & ATTR_DIRECTORY) && omode != O_RDONLY) {
    nunlock(n);
    nput(n);
    return 0;
  }
  if ((omode & O_TRUNC) && !(n->attr & ATTR_DIRECTORY))
    fattrunc(n);
  nunlock(n);
  return n;
}

void
fat_close(struct fatnode *n)
{
  nput(n);
}

int
fat_mkdir(char *path)
{
  char name[11];
  struct fatnode *dp, *n;
  uint c;

  if ((dp = fatwalk(path, 1, name)) == 0)
    return -1;
  // Hold dp's lock from the lookup until the entry is added, so that
  // nobody else adds the same name in between.
  nlock(dp);
  if ((n = lookup(dp, name)) != 0) {
    nunlock(dp);
    nput(n);
    nput(dp);
    return -1;
  }
  if ((c = allocclus(0)) == 0) {
    nunlock(dp);
    nput(dp);
    return -1;
  }
  // "." is the new directory, and ".." is dp, where 0 means the root.
  // They're on the disk before the entry that points at them.
  struct buf *b = bread(FATDEV, cblock(c));
  mkent(entry(b, 0), DOT, ATTR_DIRECTORY, c);
  mkent(entry(b, 1), DOTDOT, ATTR_DIRECTORY, dp->dir == 0 ? 0 : dp->first);
  bwrite(b);
  brelse(b);
  if (diradd(dp, name, ATTR_DIRECTORY, c) < 0) {
    freechain(c);
    nunlock(dp);
    nput(dp);
    return -1;
  }
  nunlock(dp);
  nput(dp);
  return 0;
}

// Delete a file, or an empty directory that isn't open. An open file's
// clusters are freed by the last nput.
int
fat_unlink(char *path)
{
  char name[11];
  struct fatdirent de;
  struct fatnode *dp = fatwalk(path, 1, name);
  if (dp == 0)
    return -1;
  if (memcmp(name, DOT, 11) == 0 || memcmp(name, DOTDOT, 11) == 0) {
    nput(dp);
    return -1;
  }

  nlock(dp);
  int index = dirfind(dp->first, name, &de);
  struct fatnode *n;
  if (index < 0 || (n = nget(dp->first, index)) == 0) {
    nunlock(dp);
    nput(dp);
    return -1;
  }
  nlock(n);
  int result = -1;
  if (n->attr & ATTR_DIRECTORY) {
    acquire(&ntable.lock);
    int busy = n->ref > 1;
    release(&ntable.lock);
    if (busy || !dirempty(n))
      goto out;
  }
  struct buf *b = entbread(dp->first, index);
  entry(b, index)->name[0] = ENT_DELETED;
  bwrite(b);
  brelse(b);

  acquire(&ntable.lock);
  n->dir = NOWHERE;
  n->index = NOWHERE;
  release(&ntable.lock);
  n->unlinked = 1;
  result = 0;
out:
  nunlock(n);
  nunlock(dp);
  nput(n);
  nput(dp);
  return result;
}
