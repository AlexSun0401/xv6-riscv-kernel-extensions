//
// driver for qemu's virtio disk device.
// uses qemu's mmio interface to virtio.
//
// qemu ... -drive file=fs.img,if=none,format=raw,id=x0 -device virtio-blk-device,drive=x0,bus=virtio-mmio-bus.0
//          -drive file=fat.img,if=none,format=raw,id=x1 -device virtio-blk-device,drive=x1,bus=virtio-mmio-bus.1
//
// there are two disks: device 1 (ROOTDEV) is xv6's file system on
// virtio-mmio-bus.0, and device 2 (FATDEV) is the FAT32 disk on
// virtio-mmio-bus.1. each has its own queue, lock, and interrupt.
//

#include "types.h"
#include "riscv.h"
#include "defs.h"
#include "param.h"
#include "memlayout.h"
#include "spinlock.h"
#include "sleeplock.h"
#include "fs.h"
#include "buf.h"
#include "virtio.h"

// the address of virtio mmio register r of disk d.
#define R(d, r) ((volatile uint32 *)((d)->base + (r)))

static struct disk {
  // the address of this disk's mmio registers.
  uint64 base;

  // a set (not a ring) of DMA descriptors, with which the
  // driver tells the device where to read and write individual
  // disk operations. there are NUM descriptors.
  // most commands consist of a "chain" (a linked list) of a couple of
  // these descriptors.
  struct virtq_desc *desc;

  // a ring in which the driver writes descriptor numbers
  // that the driver would like the device to process.  it only
  // includes the head descriptor of each chain. the ring has
  // NUM elements.
  struct virtq_avail *avail;

  // a ring in which the device writes descriptor numbers that
  // the device has finished processing (just the head of each chain).
  // there are NUM used ring entries.
  struct virtq_used *used;

  // our own book-keeping.
  char free[NUM];  // is a descriptor free?
  uint16 used_idx; // we've looked this far in used[2..NUM].

  // track info about in-flight operations,
  // for use when completion interrupt arrives.
  // indexed by first descriptor index of chain.
  struct {
    struct buf *b;
    char status;
  } info[NUM];

  // disk command headers.
  // one-for-one with descriptors, for convenience.
  struct virtio_blk_req ops[NUM];

  struct spinlock vdisk_lock;

} disks[NDISK];

// set up one disk; returns 0 if there is no disk at base.
static int
virtio_disk_init1(struct disk *d, uint64 base)
{
  uint32 status = 0;

  d->base = base;
  initlock(&d->vdisk_lock, "virtio_disk");

  if (*R(d, VIRTIO_MMIO_MAGIC_VALUE) != 0x74726976 ||
      *R(d, VIRTIO_MMIO_VERSION) != 2 || *R(d, VIRTIO_MMIO_DEVICE_ID) != 2 ||
      *R(d, VIRTIO_MMIO_VENDOR_ID) != 0x554d4551) {
    return 0;
  }

  // reset device
  *R(d, VIRTIO_MMIO_STATUS) = status;

  // set ACKNOWLEDGE status bit
  status |= VIRTIO_CONFIG_S_ACKNOWLEDGE;
  *R(d, VIRTIO_MMIO_STATUS) = status;

  // set DRIVER status bit
  status |= VIRTIO_CONFIG_S_DRIVER;
  *R(d, VIRTIO_MMIO_STATUS) = status;

  // negotiate features
  uint64 features = *R(d, VIRTIO_MMIO_DEVICE_FEATURES);
  features &= ~(1 << VIRTIO_BLK_F_RO);
  features &= ~(1 << VIRTIO_BLK_F_SCSI);
  features &= ~(1 << VIRTIO_BLK_F_FLUSH);
  features &= ~(1 << VIRTIO_BLK_F_CONFIG_WCE);
  features &= ~(1 << VIRTIO_BLK_F_MQ);
  features &= ~(1 << VIRTIO_F_ANY_LAYOUT);
  features &= ~(1 << VIRTIO_RING_F_EVENT_IDX);
  features &= ~(1 << VIRTIO_RING_F_INDIRECT_DESC);
  *R(d, VIRTIO_MMIO_DRIVER_FEATURES) = features;

  // tell device that feature negotiation is complete.
  status |= VIRTIO_CONFIG_S_FEATURES_OK;
  *R(d, VIRTIO_MMIO_STATUS) = status;

  // re-read status to ensure FEATURES_OK is set.
  status = *R(d, VIRTIO_MMIO_STATUS);
  if (!(status & VIRTIO_CONFIG_S_FEATURES_OK))
    panic("virtio disk FEATURES_OK unset");

  // initialize queue 0.
  *R(d, VIRTIO_MMIO_QUEUE_SEL) = 0;

  // ensure queue 0 is not in use.
  if (*R(d, VIRTIO_MMIO_QUEUE_READY))
    panic("virtio disk should not be ready");

  // check maximum queue size.
  uint32 max = *R(d, VIRTIO_MMIO_QUEUE_NUM_MAX);
  if (max == 0)
    panic("virtio disk has no queue 0");
  if (max < NUM)
    panic("virtio disk max queue too short");

  // allocate and zero queue memory.
  d->desc = kalloc();
  d->avail = kalloc();
  d->used = kalloc();
  if (!d->desc || !d->avail || !d->used)
    panic("virtio disk kalloc");
  memset(d->desc, 0, PGSIZE);
  memset(d->avail, 0, PGSIZE);
  memset(d->used, 0, PGSIZE);

  // set queue size.
  *R(d, VIRTIO_MMIO_QUEUE_NUM) = NUM;

  // write physical addresses.
  *R(d, VIRTIO_MMIO_QUEUE_DESC_LOW) = (uint64)d->desc;
  *R(d, VIRTIO_MMIO_QUEUE_DESC_HIGH) = (uint64)d->desc >> 32;
  *R(d, VIRTIO_MMIO_DRIVER_DESC_LOW) = (uint64)d->avail;
  *R(d, VIRTIO_MMIO_DRIVER_DESC_HIGH) = (uint64)d->avail >> 32;
  *R(d, VIRTIO_MMIO_DEVICE_DESC_LOW) = (uint64)d->used;
  *R(d, VIRTIO_MMIO_DEVICE_DESC_HIGH) = (uint64)d->used >> 32;

  // queue is ready.
  *R(d, VIRTIO_MMIO_QUEUE_READY) = 0x1;

  // all NUM descriptors start out unused.
  for (int i = 0; i < NUM; i++)
    d->free[i] = 1;

  // tell device we're completely ready.
  status |= VIRTIO_CONFIG_S_DRIVER_OK;
  *R(d, VIRTIO_MMIO_STATUS) = status;

  // plic.c and trap.c arrange for interrupts from VIRTIO0_IRQ
  // and VIRTIO1_IRQ.
  return 1;
}

static int present[NDISK];

void
virtio_disk_init(void)
{
  if (!virtio_disk_init1(&disks[0], VIRTIO0))
    panic("could not find virtio disk");
  // the FAT disk is optional: without it, xv6 runs, and /fat is missing.
  present[0] = 1;
  present[1] = virtio_disk_init1(&disks[1], VIRTIO1);
}

// is there a disk for device dev?
int
virtio_disk_present(int dev)
{
  return dev >= 1 && dev <= NDISK && present[dev - 1];
}

// find a free descriptor, mark it non-free, return its index.
static int
alloc_desc(struct disk *d)
{
  for (int i = 0; i < NUM; i++) {
    if (d->free[i]) {
      d->free[i] = 0;
      return i;
    }
  }
  return -1;
}

// mark a descriptor as free.
static void
free_desc(struct disk *d, int i)
{
  if (i >= NUM)
    panic("free_desc 1");
  if (d->free[i])
    panic("free_desc 2");
  d->desc[i].addr = 0;
  d->desc[i].len = 0;
  d->desc[i].flags = 0;
  d->desc[i].next = 0;
  d->free[i] = 1;
  wakeup(&d->free[0]);
}

// free a chain of descriptors.
static void
free_chain(struct disk *d, int i)
{
  while (1) {
    int flag = d->desc[i].flags;
    int nxt = d->desc[i].next;
    free_desc(d, i);
    if (flag & VRING_DESC_F_NEXT)
      i = nxt;
    else
      break;
  }
}

// allocate three descriptors (they need not be contiguous).
// disk transfers always use three descriptors.
static int
alloc3_desc(struct disk *d, int *idx)
{
  for (int i = 0; i < 3; i++) {
    idx[i] = alloc_desc(d);
    if (idx[i] < 0) {
      for (int j = 0; j < i; j++)
        free_desc(d, idx[j]);
      return -1;
    }
  }
  return 0;
}

void
virtio_disk_rw(struct buf *b, int write)
{
  if (b->dev < 1 || b->dev > NDISK)
    panic("virtio_disk_rw: dev");
  struct disk *d = &disks[b->dev - 1];
  uint64 sector = b->blockno * (BSIZE / 512);

  acquire(&d->vdisk_lock);

  // the spec's Section 5.2 says that legacy block operations use
  // three descriptors: one for type/reserved/sector, one for the
  // data, one for a 1-byte status result.

  // allocate the three descriptors.
  int idx[3];
  while (1) {
    if (alloc3_desc(d, idx) == 0) {
      break;
    }
    sleep_prepare(&d->free[0]);
    release(&d->vdisk_lock);
    sleep();
    acquire(&d->vdisk_lock);
  }

  // format the three descriptors.
  // qemu's virtio-blk.c reads them.

  struct virtio_blk_req *buf0 = &d->ops[idx[0]];

  if (write)
    buf0->type = VIRTIO_BLK_T_OUT; // write the disk
  else
    buf0->type = VIRTIO_BLK_T_IN; // read the disk
  buf0->reserved = 0;
  buf0->sector = sector;

  d->desc[idx[0]].addr = (uint64)buf0;
  d->desc[idx[0]].len = sizeof(struct virtio_blk_req);
  d->desc[idx[0]].flags = VRING_DESC_F_NEXT;
  d->desc[idx[0]].next = idx[1];

  d->desc[idx[1]].addr = (uint64)b->data;
  d->desc[idx[1]].len = BSIZE;
  if (write)
    d->desc[idx[1]].flags = 0; // device reads b->data
  else
    d->desc[idx[1]].flags = VRING_DESC_F_WRITE; // device writes b->data
  d->desc[idx[1]].flags |= VRING_DESC_F_NEXT;
  d->desc[idx[1]].next = idx[2];

  d->info[idx[0]].status = 0xff; // device writes 0 on success
  d->desc[idx[2]].addr = (uint64)&d->info[idx[0]].status;
  d->desc[idx[2]].len = 1;
  d->desc[idx[2]].flags = VRING_DESC_F_WRITE; // device writes the status
  d->desc[idx[2]].next = 0;

  // record struct buf for virtio_disk_intr().
  b->disk = 1;
  d->info[idx[0]].b = b;

  // tell the device the first index in our chain of descriptors.
  d->avail->ring[d->avail->idx % NUM] = idx[0];

  io_fence();

  // tell the device another avail ring entry is available.
  d->avail->idx += 1; // not % NUM ...

  io_fence();

  *R(d, VIRTIO_MMIO_QUEUE_NOTIFY) = 0; // value is queue number

  // Wait for virtio_disk_intr() to say request has finished.
  while (b->disk == 1) {
    sleep_prepare(b);
    release(&d->vdisk_lock);
    sleep();
    acquire(&d->vdisk_lock);
  }

  d->info[idx[0]].b = 0;
  free_chain(d, idx[0]);

  release(&d->vdisk_lock);
}

void
virtio_disk_intr(int irq)
{
  struct disk *d = &disks[irq - VIRTIO0_IRQ];

  acquire(&d->vdisk_lock);

  // the device won't raise another interrupt until we tell it
  // we've seen this interrupt, which the following line does.
  // this may race with the device writing new entries to
  // the "used" ring, in which case we may process the new
  // completion entries in this interrupt, and have nothing to do
  // in the next interrupt, which is harmless.
  *R(d, VIRTIO_MMIO_INTERRUPT_ACK) = *R(d, VIRTIO_MMIO_INTERRUPT_STATUS) & 0x3;

  io_fence();

  // the device increments d->used->idx when it
  // adds an entry to the used ring.

  while (d->used_idx != d->used->idx) {
    io_fence();
    int id = d->used->ring[d->used_idx % NUM].id;

    if (d->info[id].status != 0)
      panic("virtio_disk_intr status");

    struct buf *b = d->info[id].b;
    b->disk = 0; // disk is done with buf
    wakeup(b);

    d->used_idx += 1;
  }

  release(&d->vdisk_lock);
}
