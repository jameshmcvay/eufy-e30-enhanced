/* Reports how much of an ext4 journal a mount after a crash would replay.  e30_jwalk DEVICE
 *
 * Read-only. Finds the journal (inode 8) through the superblock, group 0 and
 * the inode's extents, then walks the log from the journal superblock's
 * s_start the way recovery does: descriptor, data, revoke and commit blocks
 * while the sequence numbers follow on. Prints one line of key=value.
 */
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define MAX_EXTENTS 64

static int fd;
static uint32_t bs;
static struct { uint32_t lblk, len; uint64_t pblk; } ext[MAX_EXTENTS];
static int n_ext;

static uint16_t le16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }
static uint32_t le32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static uint32_t be32(const uint8_t *p) { return (uint32_t)p[3] | (uint32_t)p[2] << 8 | (uint32_t)p[1] << 16 | (uint32_t)p[0] << 24; }

static int read_at(uint64_t off, void *buf, size_t n) { return pread(fd, buf, n, (off_t)off) == (ssize_t)n ? 0 : -1; }

static int add_extents(const uint8_t *node, int depth_left)
{
    int i, n = le16(node + 2), depth = le16(node + 6);
    if (le16(node) != 0xf30a || depth > depth_left) return -1;
    for (i = 0; i < n; i++) {
        const uint8_t *e = node + 12 + 12 * i;
        if (depth == 0) {
            if (n_ext == MAX_EXTENTS) return -1;
            ext[n_ext].lblk = le32(e);
            ext[n_ext].len = le16(e + 4) > 32768 ? le16(e + 4) - 32768u : le16(e + 4);
            ext[n_ext].pblk = (uint64_t)le16(e + 6) << 32 | le32(e + 8);
            n_ext++;
        } else {
            uint8_t *child = malloc(bs);
            int r = !child || read_at(((uint64_t)le16(e + 8) << 32 | le32(e + 4)) * bs, child, bs) ? -1 : add_extents(child, depth - 1);
            free(child);
            if (r) return -1;
        }
    }
    return 0;
}

static int read_jblock(uint32_t lblk, uint8_t *buf)
{
    int i;
    for (i = 0; i < n_ext; i++)
        if (lblk >= ext[i].lblk && lblk < ext[i].lblk + ext[i].len)
            return read_at((ext[i].pblk + lblk - ext[i].lblk) * bs, buf, bs);
    return -1;
}

int main(int argc, char **argv)
{
    uint8_t sb[1024], gd[64], inode[256], *blk;
    uint32_t ipg, isz, first, maxlen, seq, start, incompat, pos, tag_size, transactions = 0, blocks = 0, data = 0, walked = 0;
    uint64_t itable;
    int csum3, csum2, b64;
    if (argc != 2) { fprintf(stderr, "usage: e30_jwalk DEVICE\n"); return 2; }
    if ((fd = open(argv[1], O_RDONLY)) < 0) { perror(argv[1]); return 1; }
    if (read_at(1024, sb, sizeof sb) || le16(sb + 56) != 0xef53) { fprintf(stderr, "no ext4 superblock\n"); return 1; }
    bs = 1024u << le32(sb + 24);
    ipg = le32(sb + 40);
    isz = le16(sb + 88);
    if (!(le32(sb + 92) & 4) || le32(sb + 224) != 8 || isz > sizeof inode || ipg < 8) { fprintf(stderr, "no internal journal\n"); return 1; }
    if (read_at((uint64_t)(le32(sb + 20) + 1) * bs, gd, sizeof gd)) return 1;
    itable = le32(gd + 8) | ((le32(sb + 96) & 0x80) && le16(sb + 254) >= 64 ? (uint64_t)le32(gd + 0x28) << 32 : 0);
    if (read_at(itable * bs + 7 * isz, inode, isz) || !(le32(inode + 0x20) & 0x80000) || add_extents(inode + 0x28, 4)) {
        fprintf(stderr, "cannot map the journal inode\n"); return 1;
    }
    if (!(blk = malloc(bs)) || read_jblock(0, blk) || be32(blk) != 0xc03b3998) { fprintf(stderr, "no journal superblock\n"); return 1; }
    maxlen = be32(blk + 16); first = be32(blk + 20); seq = be32(blk + 24); start = be32(blk + 28);
    incompat = be32(blk + 40);
    b64 = !!(incompat & 0x2); csum2 = !!(incompat & 0x8); csum3 = !!(incompat & 0x10);
    tag_size = csum3 ? 16 : 12 + (csum2 ? 2 : 0) - (b64 ? 0 : 4);     /* journal_tag_bytes() */
    printf("fs_state=%u fs_errors=%u needs_recovery=%u journal_blocks=%u first=%u s_sequence=%u s_start=%u csum=%s",
           le16(sb + 58), le32(sb + 0x194), !!(le32(sb + 96) & 4), maxlen, first, seq, start, csum3 ? "v3" : csum2 ? "v2" : "none");
    for (pos = start; start && walked++ < maxlen; ) {        /* only committed transactions count */
        static uint32_t tx_blocks, tx_data;
        uint32_t type, off, n = 0;
        if (read_jblock(pos, blk) || be32(blk) != 0xc03b3998 || be32(blk + 8) != seq) break;
        type = be32(blk + 4);
        tx_blocks++;
        if (type == 1) {                                    /* descriptor: one tag per data block */
            uint32_t end = bs - (csum2 || csum3 ? 4 : 0);
            for (off = 12; off + tag_size <= end; ) {
                uint32_t flags = csum3 ? be32(blk + off + 4) : (uint32_t)(blk[off + 6] << 8 | blk[off + 7]);
                n++;
                off += tag_size + (flags & 2 ? 0 : 16);
                if (flags & 8) break;
            }
            tx_data += n; tx_blocks += n;
            pos += 1 + n;
        } else if (type == 2) {
            transactions++; blocks += tx_blocks; data += tx_data; tx_blocks = tx_data = 0;
            seq++; pos++;
        } else if (type == 5) pos++;
        else break;
        if (pos >= maxlen) pos = first + (pos - maxlen);
    }
    printf(" replay_transactions=%u replay_blocks=%u replay_data_blocks=%u replay_mib=%.1f\n",
           transactions, blocks, data, (double)blocks * bs / 1048576);
    return 0;
}
