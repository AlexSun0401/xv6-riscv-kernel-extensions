// The files mkfat puts on fat.img, shared by mkfs/mkfat.c, which writes
// them, and user/fattest.c, which checks them.

#define README_TEXT                                                            \
  "This disk is FAT32, made by xv6's mkfat.\n"                                 \
  "Every operating system can read it: try mounting fat.img on your laptop.\n"

#define NOTES_TEXT "remember the milk\n"

// BIG.DAT: 300 clusters, so a read crosses many of them.
#define BIG_SIZE (300 * 1024)

static inline unsigned char
big_byte(unsigned int i)
{
  return (unsigned char)(i % 251 + (i >> 10));
}

// FRAG.TXT: 22 clusters, and not 22 contiguous ones: mkfat puts it on every
// third cluster, so following the chain is the only way to read it.
#define FRAG_SIZE (22 * 1024 - 100)

static inline unsigned char
frag_byte(unsigned int i)
{
  return (i % 64 == 63) ? '\n' : 'a' + (i / 64 + i) % 26;
}
