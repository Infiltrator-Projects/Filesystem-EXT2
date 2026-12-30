# Linux EXT2 implementation handbook

An offline engineering reference for the second extended filesystem. Revision 0, dynamic revision 1, Linux v2.6.32 and e2fsprogs v1.41.12.

## 01 Scope and evidence

In January 1993 Rémy Card released the second extended filesystem for Linux. It groups nearby data, inodes and their allocation metadata, so a small file can live near its directory. A file name lives in a directory. Its identity, contents and permissions live elsewhere. Removing a name can leave an open file completely usable. A clean unmount has meaning because EXT2 has no journal to replay.

This book uses three distinct baselines. Original format means revision 0, with fixed inodes and old directory records. Dynamic format means revision 1 with individually negotiated features. Linux behaviour means the native EXT2 driver in Linux v2.6.32 with the relevant options compiled in. This mature driver can use both revisions. Its behaviour cannot be projected back onto every kernel since 1993.

| Question | Start here | Local primary source |
| --- | --- | --- |
| What bytes go on disk? | Chapters 02 to 12 | Linux include/linux/ext2_fs.h |
| How do names and indexes work? | Chapters 13 to 17 | Linux dir.c and tools dirhash.c |
| Who can change an object? | Chapters 18 to 23 | Linux namei.c, acl.c, ioctl.c |
| How does a running volume behave? | Chapters 24 to 30 | Linux super.c, balloc.c, ialloc.c |
| How do I create and recover media? | Chapters 31 onwards | Tools initialize.c and e2fsck |

### Reading the sources without a network

In this book Linux paths beginning with a filename refer to `reference/linux-2.6.32/fs/ext2/`. The kernel headers and original prose are in the sibling `include/linux/` and `Documentation/filesystems/` trees. Tools paths start at `reference/e2fsprogs-1.41.12/`, usually in `lib/ext2fs/`. The archive preserves original notices and licences. See [the source register](../reference/README.md) and its [byte manifest](../reference/SOURCES.sha256).

A disk rule can be checked by reading bytes. A Linux policy needs the kernel configuration, mount options, credentials and workload. An offline utility may reorganise blocks in a way that a live kernel never does. Common V2 transports requests in this repository. It sets no EXT2 format requirements. The current module is a subject under test and can disagree with the reference.

> A practical first build starts with the 8 MiB specimen in Chapter 31. Read it without the driver. Then implement layout, lookup, block mapping and a checker before enabling writes. Keep a second independent decoder for verification.

## 02 Units and a safe decoder

All byte addresses are relative to the filesystem origin. A partition beginning at disk byte P puts the magic at P + 1080. A partition-relative callback already starts at zero. Adding P again is a common source of lost writes. Preserve the boot area, the partition table and any unused tail outside the volume.

| Symbol | Unit | Definition |
| --- | --- | --- |
| B | bytes | 1024 shifted left by s_log_block_size |
| F | blocks | s_first_data_block, 1 at 1 KiB and 0 otherwise |
| T | blocks | s_blocks_count including space before F |
| G | blocks | s_blocks_per_group |
| J | inodes | s_inodes_per_group |
| W | bytes | inode stride, 128 for revision 0 |
| A | pointers | B / 4 in one indirect block |
| D | descriptors | B / 32 in one classic descriptor block |
| N | groups | ceil((T - F) / G) |
| K | bytes | host logical sector, unrelated to the i_blocks unit |

Unsigned integers are little-endian unless specified. A u16 at address p is byte[p] + 256 times byte[p+1]. A u32 is two such halves, low first. Sign-extend only after decoding. UUIDs, byte strings, bitmap bytes, attribute values and the inline contents of symlinks are opaque bytes. Directory names have explicit lengths. Packed structure casts risk wrong alignment, host endianness and compiler padding.

```text
ceildiv(x,y) = x / y + (x % y != 0)        # integer division, y > 0
range(off,len,limit):
    require off <= limit and len <= limit - off
block(n):
    require n < T and n <= floor(device_bytes / B) - 1
    return read_exact(n * B, B)
```

Use checked wide arithmetic before every sum, shift and product. Reject truncated reads. For K larger than the structure, round the request down and its end up to sector boundaries. Lock that whole span, preserve neighbouring bytes, patch a buffer, and write complete sectors. Serialise overlapping read-modify-write operations. A host unable to update a partial sector safely can offer read-only access.

### Worked physical address

At a 1 MiB partition origin, a 4 KiB filesystem has its primary superblock at 1,049,600. The first descriptor starts at 1,052,672. Patching two bytes of s_state on a 4 KiB sector device changes bytes 1082 and 1083 inside its first partition sector. Bytes 0 through 1023 are still the boot area.

## 03 Superblock, common fields

The primary superblock occupies exactly 1024 bytes at byte 1024, even on large-block volumes. All offsets in this and the next two chapters are relative to that structure. Read these fields before trusting a descriptor. Decimal offsets and widths are in bytes. Field names in the tables omit the `s_` prefix.

| Offset | Width | Field | Meaning |
| --- | --- | --- | --- |
| 0 | 4 | inodes_count | Total numbered inodes, including reservations |
| 4 | 4 | blocks_count | T, filesystem size in blocks |
| 8 | 4 | r_blocks_count | Free-space floor for ordinary writers |
| 12 | 4 | free_blocks_count | Sum of free valid block bits |
| 16 | 4 | free_inodes_count | Sum of free valid inode bits |
| 20 | 4 | first_data_block | F, start of group zero |
| 24 | 4 | log_block_size | Base-two exponent relative to 1024 |
| 28 | 4 | log_frag_size | Signed exponent, see below |
| 32 | 4 | blocks_per_group | G, nominal full group span |
| 36 | 4 | frags_per_group | Equal to G for Linux EXT2 |
| 40 | 4 | inodes_per_group | J, fixed even in the last group |
| 44 | 4 | mtime | Last mount time, Unix seconds |
| 48 | 4 | wtime | Last filesystem write time, Unix seconds |
| 52 | 2 | mnt_count | Writable mounts since check |
| 54 | 2 | max_mnt_count | Signed threshold, negative disables it |
| 56 | 2 | magic | 0xef53, bytes 53 ef |
| 58 | 2 | state | Bit 0 valid, bit 1 errors recorded |
| 60 | 2 | errors | 1 continue, 2 remount read-only, 3 panic |
| 62 | 2 | minor_rev_level | Minor format version |
| 64 | 4 | lastcheck | Last completed check, Unix seconds |
| 68 | 4 | checkinterval | Seconds between checks, zero disables |
| 72 | 4 | creator_os | 0 Linux, 1 Hurd, 2 Masix, 3 FreeBSD, 4 Lites |
| 76 | 4 | rev_level | 0 original, 1 dynamic |
| 80 | 2 | def_resuid | Default reserved-space user |
| 82 | 2 | def_resgid | Default reserved-space group |

A negative fragment exponent divides 1024 by a power of two. A nonnegative exponent multiplies it. Linux requires the result to equal B. No independent fragment allocation exists in this profile. Initialise original volumes with all extension fields zero. Old inode stride and first ordinary inode are constants even if uninitialised tail bytes say otherwise.

## 04 Dynamic superblock and reserved tail

Revision 1 uses the common prefix and the following fields. A zeroed optional field does not itself enable a facility. Volume label and last-mounted path can fill their entire arrays. Read up to the first zero or the field end.

| Offset | Width | Field | Interpretation |
| --- | --- | --- | --- |
| 84 | 4 | first_ino | First ordinary inode, normally 11 |
| 88 | 2 | inode_size | W, power of two from 128 to B |
| 90 | 2 | block_group_nr | Group carrying this copy, low 16 bits |
| 92 | 4 | feature_compat | Compatible features |
| 96 | 4 | feature_incompat | Required decoding features |
| 100 | 4 | feature_ro_compat | Required write features |
| 104 | 16 | uuid | Raw volume identifier, print in 4-2-2-2-6 byte groups |
| 120 | 16 | volume_name | Label bytes |
| 136 | 64 | last_mounted | Recorded path, possibly stale |
| 200 | 4 | algorithm_usage_bitmap | Reserved compression hints |
| 204 | 1 | prealloc_blocks | File preallocation hint |
| 205 | 1 | prealloc_dir_blocks | Directory hint with DIR_PREALLOC |
| 206 | 2 | reserved_gdt_blocks | Tools count for RESIZE_INODE, Linux header padding |
| 208 | 16 | journal_uuid | Journal association, outside classic EXT2 |
| 224 | 4 | journal_inum | Internal journal inode |
| 228 | 4 | journal_dev | External journal device identifier |
| 232 | 4 | last_orphan | Journalled orphan chain head |
| 236 | 16 | hash_seed | Four little-endian u32 words |
| 252 | 1 | def_hash_version | Default directory hash algorithm |
| 253 | 1 | jnl_backup_type | Tools extension, Linux padding |
| 254 | 2 | desc_size | Tools 64-bit extension, classic stride is 32 |
| 256 | 4 | default_mount_opts | Defaults, see Chapter 24 |
| 260 | 4 | first_meta_bg | First distributed descriptor block index |

### Tail ownership

The Linux header leaves 264 through 1023 reserved. Period tools name 264 mkfs_time (4), 268 journal backup (68), 336 three high count words (12), 348 minimum and desired extra inode sizes (2 each), 352 flags (4), 356 RAID stride (2), 358 MMP interval (2), 360 MMP block (8), 368 stripe width (4), 372 flex exponent (1), 373 padding (3), 376 lifetime KiB (8), and 384 through 1023 reserved. Offsets 352 bits 0 and 1 select signed and unsigned directory hashing. Preserve opaque bytes on update. Never borrow reserved bytes for private state.

## 05 Feature negotiation and admission

Use three independent masks. Unknown incompatible bits prevent mounting. Unknown read-only-compatible bits prevent writable mounting. Compatible means an older driver may operate without implementing the optimisation. An ownership checker or resizer needs stronger knowledge. If an extension can own storage you cannot classify, withhold repair and relocation. Distinguish a format decision from a stricter local admission policy.

| Word | Mask | Name | Action for this profile |
| --- | --- | --- | --- |
| COMPAT | 0x01 | DIR_PREALLOC | Directory allocation hint |
| COMPAT | 0x02 | IMAGIC_INODES | Legacy special use, preserve |
| COMPAT | 0x04 | HAS_JOURNAL | Journal present, exclude from pure EXT2 writes |
| COMPAT | 0x08 | EXT_ATTR | External attributes may exist |
| COMPAT | 0x10 | RESIZE_INODE | Track inode 7 and reserved table blocks |
| COMPAT | 0x20 | DIR_INDEX | Indexed directories permitted |
| INCOMPAT | 0x01 | COMPRESSION | Unsupported by native driver |
| INCOMPAT | 0x02 | FILETYPE | Directory byte 7 stores type |
| INCOMPAT | 0x04 | RECOVER | Journal replay required, stop |
| INCOMPAT | 0x08 | JOURNAL_DEV | Separate journal device, stop |
| INCOMPAT | 0x10 | META_BG | Distributed descriptors |
| RO_COMPAT | 0x01 | SPARSE_SUPER | Alternate superblocks in selected groups |
| RO_COMPAT | 0x02 | LARGE_FILE | Large regular files may exist |
| RO_COMPAT | 0x04 | BTREE_DIR | Historical accepted mask bit, distinct from DIR_INDEX |

Linux v2.6.32 defines supported incompatibility mask 0x12 and read-only-compatible mask 0x07. Its mount path may warn and accept a clean journalled volume. A writer scoped to pure EXT2 can deliberately decline it. Extents, 64-bit block numbering, flexible group placement, huge-file sector encodings, metadata checksums, inline file contents and encrypted names require other formats. A matching magic does not identify EXT2 by itself.

### Before issuing a write

Check revision and negotiated features, block and fragment sizes, section bounds, G and J, group count, inode stride, descriptor locations, metadata disjointness, root inode type and plausible allocation counts. Select an explicit policy for an unclean volume. Report unsupported encoding separately from corruption, resource exhaustion and device I/O failure. A read-only probe must leave every byte unchanged.

## 06 Group geometry and descriptor records

There are N groups, numbered 0 through N - 1. A block belongs to group floor((block - F) / G). Full-sized block and inode maps each occupy exactly one filesystem block. Thus G and J are positive and at most 8B. Classic free counts must also fit 16 bits. Tools generally choose multiples of eight and complete inode table blocks. Round the inode table length up for bounds checking. Require a coherent count of N times J inodes.

```text
first(g)   = F + g*G
end(g)     = min(first(g)+G, T)                 # exclusive
span(g)    = end(g) - first(g)
table_len  = ceildiv(J*W, B)
gdt_len    = ceildiv(N, D)
page(g)    = g / D
entry(g)   = 32 * (g % D)
classic(g) = (F + 1 + page(g))*B + entry(g)
```

| Offset | Width | Field | Required interpretation |
| --- | --- | --- | --- |
| 0 | 4 | bg_block_bitmap | Absolute filesystem block of block map |
| 4 | 4 | bg_inode_bitmap | Absolute filesystem block of inode map |
| 8 | 4 | bg_inode_table | Absolute first block of contiguous inode table |
| 12 | 2 | bg_free_blocks_count | Valid zero block bits in this group |
| 14 | 2 | bg_free_inodes_count | Valid zero inode bits in this group |
| 16 | 2 | bg_used_dirs_count | Allocated directory inodes including root |
| 18 | 2 | bg_pad | Classic padding |
| 20 | 12 | bg_reserved | Preserve all three reserved words |

For classic EXT2 all three structures lie inside the group, and their spans cannot overlap one another, the superblock, descriptors or their reservations. Their order is not fixed. The diagram implied by many formatters is an example. Always follow the actual descriptor.

### Example with a short final group

T = 32768, B = 1024 and G = 8192 give F = 1 and N = 4. First blocks are 1, 8193, 16385 and 24577. The last group contains 8191 blocks. Its final valid bit index is 8190. Descriptor 3 begins at byte 2144. With J = 2048 and W = 128 each table occupies 256 blocks. If a proposed tail cannot contain the required metadata, change the geometry or shorten T before formatting.

## 07 Backups and distributed descriptors

In a classic dense layout every group has a superblock and the descriptor array. With SPARSE_SUPER, groups 0, 1 and pure positive powers of 3, 5 or 7 qualify. Among 0 to 35 the set is 0, 1, 3, 5, 7, 9, 25, 27. Group 15 does not qualify. For each candidate base divide out that base repeatedly and accept only if the remainder becomes one. Handle zero before using that loop.

The primary is always at byte 1024. For g greater than zero the copy starts at byte first(g) times B, including on 4 KiB media. A full block is reserved even though the structure is 1024 bytes. In the classic region a copy of the descriptor table follows in the next block. Reserved expansion blocks follow the table if enabled. A group without a superblock can begin immediately with a bitmap.

### META_BG

One descriptor page describes D groups. A metablock group m is the run [mD, (m+1)D), clipped at N. Below s_first_meta_bg use the old consecutive pages. At and above that boundary distribute one page to the first, second and nominal last groups of the run when present. Its position depends on whether the group also carries a superblock. Never invent a last-page replica in a truncated run.

```text
page_block(m):
    if not META_BG or m < first_meta_bg:
        return F + 1 + m
    g = m * D
    return first(g) + has_super(g)

copies(m):
    for g in [m*D, m*D+1, (m+1)*D-1]:
        if g < N:
            yield first(g) + has_super(g)
```

Example with 36 groups, 1 KiB blocks, G = 1024, sparse copies and fully distributed descriptors. Page zero lives at blocks 2, 1026 and 31745. Page one is at blocks 32769 and 33793. Group 63 does not exist. Descriptor 35 is at 32769 times 1024 plus 96. In a traditional layout page one would be at block 3. The difference becomes visible only at group 32.

A live Linux mount primarily updates the active superblock and descriptors. Backups may lag, or deliberately lack the valid bit. Compare stable geometry, identity and feature masks before using a backup. A stale free count alone does not establish damage.

## 08 Allocation maps and ownership

Bit zero is the least significant bit of byte zero. One means unavailable, including allocated objects, metadata, reservations and padding. Zero means free only within the valid domain. These conventions are identical on big-endian hosts.

```text
block_bit(b) = (b - F) % G
inode_bit(i) = (i - 1) % J
test(map,k)  = (map[k / 8] >> (k % 8)) & 1
set(map,k)   = map[k / 8] |=  1 << (k % 8)
clear(map,k) = map[k / 8] &= ~(1 << (k % 8))
```

An inode number is one-based. Zero in a directory means unused. Block pointers are absolute block numbers with zero meaning absent. For B greater than 1024, physical block zero is real metadata and its map bit is one. Never use pointer zero to read it as file data.

### Building a map

Start with all ones. Clear only real entries, then mark static metadata, reserved inodes, bad storage, special owners and every discovered allocation. A block table must include every table block. Padding from span(g) to 8B - 1 and J to 8B - 1 remains set. Count only valid zeroes and reconcile the group counts with the superblock.

For example, byte 0x25 claims bits 0, 2 and 5. In group 3 of the preceding 8192-block geometry they represent blocks 24577, 24579 and 24582. Clearing bit 2 produces 0x21. A real free operation also increments the group and superblock counters exactly once.

### Three different reservations

| Mechanism | What it protects | What appears in the map |
| --- | --- | --- |
| s_r_blocks_count | A free-space floor for privileged writers | Remains free until allocated |
| Allocation window | A preferred range for one file in memory | Remains free until allocated |
| GDT expansion space | Physical places for future descriptor pages | Allocated and tracked via inode 7 |

An ownership map records the reason each bit is set. Ordinary data and indirect blocks must have a unique owner. A shared attribute block has a counted owner set. Resize metadata has an intentional second description through inode 7. Give those two cases explicit rules. Counting bits alone cannot detect a pair of files pointing at the same block.
