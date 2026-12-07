// FAT32 on the second disk (FATDEV), under /fat. See fat.c.

// A directory entry, exactly as it is on the disk: 32 bytes, 32 to a
// cluster.
struct fatdirent {
  uchar name[11]; // 8.3 name, padded with spaces; name[0] is also a marker
  uchar attr;     // ATTR_ bits
  uchar ntres;    // unused here
  uchar crttimetenth;
  ushort crttime;
  ushort crtdate;
  ushort lstaccdate;
  ushort fstclushi; // first cluster, high 16 bits: use entfirst()
  ushort wrttime;
  ushort wrtdate;
  ushort fstcluslo; // first cluster, low 16 bits
  uint filesize;    // bytes; always 0 for a directory
} __attribute__((packed));

#define ENTPERCLUS (BSIZE / sizeof(struct fatdirent))

// name[0] of an entry that was deleted, and may be reused.
#define ENT_DELETED 0xE5
// name[0] of an entry that was never used: it and every entry after it
// are free.
#define ENT_END 0x00

#define ATTR_READ_ONLY 0x01
#define ATTR_HIDDEN    0x02
#define ATTR_SYSTEM    0x04
#define ATTR_VOLUME_ID 0x08 // the volume's label, not a file
#define ATTR_DIRECTORY 0x10
#define ATTR_ARCHIVE   0x20 // "changed since the last backup": set on files
#define ATTR_LFN       0x0F // a piece of a long name, not a file

// FAT entries: only the low 28 bits are used.
#define FAT_MASK 0x0FFFFFFF
#define FAT_FREE 0x00000000
#define FAT_EOC  0x0FFFFFFF // end of chain, as this kernel writes it

// The disk, from its boot sector.
struct fatfs {
  struct sleeplock lock; // held to find a free cluster and claim it
  uint next;             // where the next search for a free cluster starts

  uint fatblock;  // the first block of the first FAT
  uint fatblocks; // blocks in each FAT
  uint nfats;     // copies of the FAT
  uint datablock; // the block holding cluster 2
  uint nclusters; // clusters 2 .. nclusters + 1 exist
  uint root;      // first cluster of the root directory
};

extern struct fatfs fatfs;

// A node: the in-memory copy of a file or directory in use, one per file,
// shared by everyone using it. FAT has no inodes, so a node is known by
// where its directory entry is. The root directory, which has no entry, is
// the node at (0, 0).
struct fatnode {
  uint dir;   // first cluster of the directory holding the entry
  uint index; // the entry's index in that directory
  int ref;    // references: open files, plus walks in progress

  struct sleeplock lock; // protects everything below here
  int valid;             // read from the entry yet?
  int unlinked;          // the entry has been deleted
  uchar attr;            // copy of the entry
  uint first;
  uint size;
};

// dir of a node whose entry has been deleted: no entry is there.
#define NOWHERE 0xFFFFFFFF
