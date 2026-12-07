"""Check a FAT32 image that xv6 wrote: every chain, every directory.

    python3 fatcheck.py fat.img

Prints one line per problem and exits 1 if there are any, or prints
"fat.img: clean" and exits 0. It checks what fsck.fat would, for the parts
of FAT32 the lab uses:

- both copies of the FAT are the same;
- every chain ends in an end-of-chain mark, never runs into a free cluster
  or past the disk, and never loops;
- no cluster is in two chains, or twice in one;
- every allocated cluster is in the chain of some file or directory that the
  tree reaches (no lost clusters);
- a file's chain has exactly as many clusters as its size needs, and an
  empty file has no chain; a directory has at least one cluster;
- every directory but the root starts with "." (itself) and ".." (its parent,
  0 for the root);
- names are legal 8.3 names, and no directory holds one name twice.

The grader runs this same check on the image after each week 2 test.
Quit xv6 first: a disk that QEMU is still writing can look damaged.
"""

import struct
import sys

LEGAL = set(b"ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789!#$%&'()-@^_`{}~")


def main(path):
    data = open(path, "rb").read()
    problems = []

    def bad(msg):
        problems.append(msg)

    bps, spc, reserved, nfats = struct.unpack_from("<HBHB", data, 11)
    total, fatsz = struct.unpack_from("<II", data, 32)
    root = struct.unpack_from("<I", data, 44)[0]
    clus = bps * spc
    nclusters = (total - reserved - nfats * fatsz) // spc
    fatoff = reserved * bps
    dataoff = (reserved + nfats * fatsz) * bps

    def fat_copy(i):
        start = fatoff + i * fatsz * bps
        return struct.unpack_from("<%dI" % (nclusters + 2), data, start)

    fat = [v & 0x0FFFFFFF for v in fat_copy(0)]
    for i in range(1, nfats):
        if [v & 0x0FFFFFFF for v in fat_copy(i)] != fat:
            bad("FAT copy %d differs from FAT copy 0" % (i + 1))

    owner = {}  # cluster -> the path whose chain holds it

    def chain(first, what):
        """The clusters of the chain starting at first, claimed for what."""
        cs = []
        c = first
        while True:
            if c < 2 or c >= nclusters + 2:
                bad("%s: chain runs to cluster %d, which doesn't exist" % (what, c))
                break
            if c in owner:
                if owner[c] == what:
                    bad("%s: chain loops at cluster %d" % (what, c))
                else:
                    bad("%s: cluster %d is also in %s" % (what, c, owner[c]))
                break
            if fat[c] == 0:
                bad("%s: chain includes cluster %d, which is free" % (what, c))
                break
            owner[c] = what
            cs.append(c)
            if fat[c] >= 0x0FFFFFF8:
                break
            c = fat[c]
        return cs

    def entries(cs):
        for c in cs:
            off = dataoff + (c - 2) * clus
            for i in range(clus // 32):
                e = data[off + 32 * i : off + 32 * i + 32]
                if e[0] == 0:
                    return
                yield e

    def showname(raw):
        base = raw[:8].rstrip(b" ").decode("latin-1")
        ext = raw[8:].rstrip(b" ").decode("latin-1")
        return base + ("." + ext if ext else "")

    def walk(path, first, parent_first, is_root):
        cs = chain(first, path)
        if not cs:
            return
        names = set()
        k = 0
        for e in entries(cs):
            k += 1
            if e[0] == 0xE5:
                continue
            attr = e[11]
            if attr & 0x08:  # volume label, or a long-name piece
                continue
            raw = e[:11]
            efirst = struct.unpack_from("<H", e, 20)[0] << 16 | struct.unpack_from("<H", e, 26)[0]
            size = struct.unpack_from("<I", e, 28)[0]
            if raw in (b".          ", b"..         "):
                want = first if raw[1] == 0x20 else parent_first
                if is_root:
                    bad("%s: the root directory has a %s entry" % (path, showname(raw)))
                elif k > 2:
                    bad("%s: %s isn't one of the first two entries" % (path, showname(raw)))
                elif efirst != want:
                    bad("%s: %s points at cluster %d, not %d" % (path, showname(raw), efirst, want))
                continue
            if not is_root and k <= 2:
                bad("%s: doesn't start with . and .." % path)
            name = showname(raw)
            sub = path.rstrip("/") + "/" + name
            base, ext = raw[:8].rstrip(b" "), raw[8:].rstrip(b" ")
            if not base or any(ch not in LEGAL for ch in base + ext):
                bad("%s: illegal 8.3 name %r" % (sub, raw))
            if raw in names:
                bad("%s: the name is in its directory twice" % sub)
            names.add(raw)
            if attr & 0x10:
                if efirst == 0:
                    bad("%s: a directory with no cluster" % sub)
                    continue
                walk(sub, efirst, 0 if is_root else first, False)
            else:
                if efirst == 0:
                    if size != 0:
                        bad("%s: size %d with no clusters" % (sub, size))
                    continue
                n = len(chain(efirst, sub))
                need = (size + clus - 1) // clus
                if n != need:
                    bad("%s: size %d needs %d clusters, the chain has %d" % (sub, size, need, n))

    walk("/", root, 0, True)
    for c in range(2, nclusters + 2):
        if fat[c] != 0 and c not in owner:
            lost = sum(1 for c in range(2, nclusters + 2) if fat[c] != 0 and c not in owner)
            bad("%d clusters are allocated but in no file or directory (lost)" % lost)
            break

    for p in problems[:20]:
        print(p)
    if len(problems) > 20:
        print("... and %d more" % (len(problems) - 20))
    if problems:
        return 1
    print("%s: clean" % path)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1]))
