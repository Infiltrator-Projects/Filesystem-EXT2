# Linux EXT2 implementation handbook

An offline engineering reference for the second extended filesystem. Revision 0, dynamic revision 1, Linux v2.6.32 and e2fsprogs v1.41.12.

[Illustrated PDF](EXT2.pdf) · [Offline source archive](../reference/README.md) · [Test laboratory](../tests/README.md)

| Foundations | Design and implementation | Media and verification |
| --- | --- | --- |
| [01 Scope and evidence](#01-scope-and-evidence) | [16 Directory hash algorithms](#16-directory-hash-algorithms) | [31 A volume in 22 blocks](#31-a-volume-in-22-blocks) |
| [02 Units and a safe decoder](#02-units-and-a-safe-decoder) | [17 Half-MD4 and checked hash vectors](#17-half-md4-and-checked-hash-vectors) | [32 Decode the specimen by hand](#32-decode-the-specimen-by-hand) |
| [03 Superblock, common fields](#03-superblock-common-fields) | [18 Owners, permissions and clocks](#18-owners-permissions-and-clocks) | [33 Designing a formatter](#33-designing-a-formatter) |
| [04 Dynamic superblock and reserved tail](#04-dynamic-superblock-and-reserved-tail) | [19 External extended attributes](#19-external-extended-attributes) | [34 Bad blocks, boot data and expansion space](#34-bad-blocks-boot-data-and-expansion-space) |
| [05 Feature negotiation and admission](#05-feature-negotiation-and-admission) | [20 Attribute updates, sharing and discovery](#20-attribute-updates-sharing-and-discovery) | [35 Resizing and relocation](#35-resizing-and-relocation) |
| [06 Group geometry and descriptor records](#06-group-geometry-and-descriptor-records) | [21 POSIX access and default ACLs](#21-posix-access-and-default-acls) | [36 Checking a volume in five passes](#36-checking-a-volume-in-five-passes) |
| [07 Backups and distributed descriptors](#07-backups-and-distributed-descriptors) | [22 Inode flags and controls](#22-inode-flags-and-controls) | [37 Recovery decisions and alternate roots](#37-recovery-decisions-and-alternate-roots) |
| [08 Allocation maps and ownership](#08-allocation-maps-and-ownership) | [23 Generation, allocation windows and file handles](#23-generation-allocation-windows-and-file-handles) | [38 Historical profile, March 1993](#38-historical-profile-march-1993) |
| [09 Inode addressing and fields](#09-inode-addressing-and-fields) | [24 Mount options and admission policy](#24-mount-options-and-admission-policy) | [39 Worked audit of the 8 MiB volume](#39-worked-audit-of-the-8-mib-volume) |
| [10 Object kinds and special inodes](#10-object-kinds-and-special-inodes) | [25 Mount state and durability](#25-mount-state-and-durability) | [40 Implementation sequence and contracts](#40-implementation-sequence-and-contracts) |
| [11 Logical blocks and the file size ceiling](#11-logical-blocks-and-the-file-size-ceiling) | [26 Inode placement and free space](#26-inode-placement-and-free-space) | [41 Reproducible laboratory](#41-reproducible-laboratory) |
| [12 Sparse writes, truncation and symbolic links](#12-sparse-writes-truncation-and-symbolic-links) | [27 Block placement and accounting](#27-block-placement-and-accounting) | [42 Tests and evidence boundaries](#42-tests-and-evidence-boundaries) |
| [13 Directory records and lookup](#13-directory-records-and-lookup) | [28 Namespace operations and lifetime](#28-namespace-operations-and-lifetime) | [43 Reading a qualification result](#43-reading-a-qualification-result) |
| [14 Directory changes and path walking](#14-directory-changes-and-path-walking) | [29 Kernel integration and concurrency](#29-kernel-integration-and-concurrency) | [44 Reference register and terminology](#44-reference-register-and-terminology) |
| [15 Indexed directories and linear compatibility](#15-indexed-directories-and-linear-compatibility) | [30 Mutation ordering without a journal](#30-mutation-ordering-without-a-journal) | [45 Subject index](#45-subject-index) |

## 01 Scope and evidence

In January 1993 Rémy Card, Theodore Ts'o and Stephen Tweedie released the second extended filesystem for Linux. It groups nearby data, inodes and their allocation metadata, so a small file can live near its directory. A file name lives in a directory. Its identity, contents and permissions live elsewhere. Removing a name can leave an open file completely usable. A clean unmount has meaning because EXT2 has no journal to replay.

This book uses three distinct baselines. Original format means revision 0, with fixed inodes and old directory records. Dynamic format means revision 1 with individually negotiated features. Chapter 38 records the earlier March 1993 implementation. Unless explicitly dated, Linux behaviour means the native EXT2 driver in Linux v2.6.32 with the relevant options compiled in. This mature driver can use both revisions. Its behaviour cannot be projected back onto every kernel since 1993.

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

There are N groups, numbered 0 through N - 1. A block belongs to group floor((block - F) / G). Full-sized block and inode maps each occupy exactly one filesystem block. Thus G and J are positive and at most 8B. Classic free counts must also fit 16 bits. The e2fsprogs 1.41.12 limits are G <= min(8B, 65528) and J <= min(8B, 65536 - B/W). Choose whole bitmap bytes and complete inode table blocks. An 8 KiB bitmap can hold 65536 bits, yet the largest byte-aligned group under this rule has 65528 blocks. Round the inode table length up for bounds checking. Require a coherent count of N times J inodes.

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

## 09 Inode addressing and fields

Inode i requires 1 <= i <= s_inodes_count. Compute g = (i - 1) / J and slot = (i - 1) % J. Its byte position is B times bg_inode_table[g] plus slot times W. With B = 2048, W = 256, J = 1024 and group 1 table at block 8198, inode 1035 has slot 10. Read block 8199 at offset 512. A 256-byte stride does not double the number of classic pointers.

| Offset | Width | Field | Linux EXT2 interpretation |
| --- | --- | --- | --- |
| 0 | 2 | i_mode | Object type and permissions |
| 2 | 2 | i_uid | Owner, low half |
| 4 | 4 | i_size | Logical byte length, low word |
| 8 | 4 | i_atime | Last access |
| 12 | 4 | i_ctime | Last inode status change |
| 16 | 4 | i_mtime | Last content modification |
| 20 | 4 | i_dtime | Deletion time, zero for a live linked inode |
| 24 | 2 | i_gid | Group, low half |
| 26 | 2 | i_links_count | Directory references, including dot entries |
| 28 | 4 | i_blocks | Allocated 512-byte units including metadata |
| 32 | 4 | i_flags | Inode behaviour and layout flags |
| 36 | 4 | i_osd1 | Linux reserved, Hurd translator |
| 40 | 60 | i_block | Fifteen pointers, inline link or device encoding |
| 100 | 4 | i_generation | Object incarnation, used by file handles |
| 104 | 4 | i_file_acl | Absolute external attribute block or zero |
| 108 | 4 | i_dir_acl | Regular file size high word, otherwise separate |
| 112 | 4 | i_faddr | Fragment address, unused on Linux |
| 116 | 1 | l_i_frag | Fragment number, unused |
| 117 | 1 | l_i_fsize | Fragment size, unused |
| 118 | 2 | i_pad1 | Padding on Linux, Hurd mode high |
| 120 | 2 | l_i_uid_high | Linux and Hurd owner high |
| 122 | 2 | l_i_gid_high | Linux and Hurd group high |
| 124 | 4 | l_i_reserved2 | Linux reserved, Hurd author |

Masix reserves the last eight bytes. Do not infer Linux high IDs for every creator. Preserve unknown suffixes on existing inodes. Zero the full W bytes before publishing a reused inode. A larger stride can contain tool extensions, covered in Chapter 20. An inode bitmap entry and a live reference answer different questions. Neither can be derived from mode alone.

## 10 Object kinds and special inodes

Use octal for modes. Mask with 0170000 to get the type. Directory file_type is a separate compact number and may be zero when unknown.

| Mode | Type byte | Object | How to interpret i_block |
| --- | --- | --- | --- |
| 0100000 | 1 | Regular file | Direct and indirect mapping |
| 0040000 | 2 | Directory | Blocks of directory records |
| 0020000 | 3 | Character device | Encoded major and minor |
| 0060000 | 4 | Block device | Encoded major and minor |
| 0010000 | 5 | FIFO | No persistent pipe contents |
| 0140000 | 6 | Socket | Name and metadata only |
| 0120000 | 7 | Symbolic link | Inline target or mapped data |

For major M and minor m both below 256, the old format stores (M << 8) + m in word 0 and clears word 1. Otherwise word 0 is zero and word 1 is (m & 255) OR (M << 8) OR ((m & ~255) << 12). Require M below 4096 and m below 1048576. If word 0 is zero, decode word 1 with M = (w >> 8) & 4095 and m = (w & 255) OR ((w >> 12) & 0xfff00). Clear unused words on creation. Device 1,3 encodes as 0x0103. Device 259,513 encodes as 0x00210301. Device metadata never authorises opening a host device.

### Numbered reservations

| Inode | Role | Checker treatment |
| --- | --- | --- |
| 1 | Bad blocks | Leaf numbers are defective storage, never read them as data |
| 2 | Root directory | Must exist and name itself through both dot entries |
| 3, 4 | Historical ACL reservations | Keep allocated, no ordinary directory requirement |
| 5 | Boot loader | May own real blocks without a visible name |
| 6 | Undelete reservation | No general Linux undelete service |
| 7 | Resize inode | Special double-indirect descriptor reservation |
| 8 | Journal reservation | Active journal outside pure EXT2 |
| 9, 10 | Reserved in this profile | Leave unavailable on a new volume |

Reserve all inode numbers below first_ino, even when unused records are zero. The first ordinary inode is normally 11. A formatter often uses it for lost+found. That directory has no fixed inode number. Unreferenced reserved records must never be automatically reconnected as lost files.

## 11 Logical blocks and the file size ceiling

Given a byte position x, logical block L = x / B and displacement r = x % B. Direct words are at inode offsets 40 through 84. Roots at 88, 92 and 96 lead through one, two and three whole blocks of little-endian u32 absolute block numbers. An absent pointer at any level represents a hole spanning the entire unused subtree.

```text
path(L):
    if L < 12: return [L]
    L -= 12
    if L < A: return [12, L]
    L -= A
    if L < A*A: return [13, L/A, L%A]
    L -= A*A
    require L < A*A*A
    return [14, L/(A*A), (L/A)%A, L%A]

resolve(inode, L):
    route = path(L)
    p = inode.word[route[0]]
    for index in route[1:]:
        if p == 0: return HOLE
        require legal_indirect_owner(p)
        p = le32(block(p), index*4)
    if p == 0: return HOLE
    require legal_data_owner(p)
    return p
```

At 1 KiB, logical 11 is direct. Block 12 takes [12,0], 267 takes [12,255], 268 takes [13,0,0], 523 takes [13,0,255] and 65804 takes [14,0,0,0]. A single byte at offset 67383303 occupies logical 65804, byte 7. On a previously empty file this needs three index blocks and one data block. The length is 67383304 and i_blocks is 8.

### Linux v2.6.32 ext2_max_size

Let P = 12 + A + A² + A³. The kernel budgets a complete indirect tree of H = 3 + 2A + A² blocks. Its bound in bytes is the lesser of P times B, (floor(4294967295 / (B / 512)) - H) times B, and the platform MAX_LFS_FILESIZE. Independently check actual sector charges on allocation.

| B | First double | First triple | P | Linux bytes before platform cap |
| --- | --- | --- | --- | --- |
| 1024 | 268 | 65804 | 16843020 | 17247252480 |
| 2048 | 524 | 262668 | 134480396 | 275415851008 |
| 4096 | 1036 | 1049612 | 1074791436 | 2194719883264 |

Wire-format addressability, dense allocation, host page limits and maximum logical length are separate constraints. The last possible byte offset is the applicable length limit minus one.

## 12 Sparse writes, truncation and symbolic links

A regular file length is i_size plus 2³² times the high word at offset 108. Use the high word only for regular files. The historical large-file feature is required as soon as a regular file exceeds 0x7fffffff bytes, even while the high word is zero. On an original volume an upgrade must initialise first_ino = 11, inode_size = 128 and revision = 1 before using dynamic features. Linux can do this automatically. This project's explicit upgrade option is an additional policy.

### Read and write

Clip reads to EOF and return the number of bytes actually delivered. Return zeros for holes without allocating anything. A read beyond EOF returns zero bytes. For writing check addition overflow, allowed length, permissions, free-space and sector count. Lock the inode while changing its mapping. Initialise new indirect blocks to all zeroes. Fill new data blocks with zeros before applying partial writes. Build the missing branch from its leaf upwards, then attach it once. If an allocation fails before attachment, release every private block and reverse its accounting.

For a write beyond EOF, zero any stale tail after the former EOF within an allocated block. Leave complete skipped blocks unmapped. Publish the new length only through the last written byte. Charge every data block, every index block and one block for an external attribute pointer in 512-byte units. Account for shared attribute storage on each referencing inode and once in the filesystem bitmap.

### Truncate

Growing a sparse file generally changes length alone. Shrinking to n bytes preserves the first ceil(n/B) logical blocks, clears bytes n%B through the end of a surviving partial block, detaches complete subtrees, releases descendants, then releases empty index blocks bottom up. Adjust i_blocks, length, mtime and ctime. Invalidate cached pages and reservations covering removed storage. Test shrinking to exactly a boundary, one byte either side, then regrowing over old content.

### Symlink discriminator

For a symlink subtract B / 512 from i_blocks if i_file_acl is nonzero, first checking for underflow. A zero remainder means its target occupies the 60 bytes at offset 40. Native creation counts a terminating NUL for storage. Thus targets of 1 to 59 bytes fit inline. A 60-byte target needs a data block. Allow at most B - 1 target bytes for the native creation path. i_size excludes the terminator. A readlink result contains at most the requested bytes and no appended terminator. Reject invalid length before copying. Never follow inline text as block numbers.

## 13 Directory records and lookup

A directory is a file of B-byte chunks. Records in each chunk exactly cover it. There is no sentinel and no record may straddle a boundary. The last record absorbs all remaining slack. Names are byte strings, case-sensitive, 1 through 255 bytes long for active entries, without slash or NUL. No Unicode conversion is implied.

| Offset | Width | Name | Rule |
| --- | --- | --- | --- |
| 0 | 4 | inode | Zero unused, otherwise a valid inode number |
| 4 | 2 | rec_len | Total aligned distance to the next entry |
| 6 | 2 | name_len | Original encoding when FILETYPE is clear |
| 6 | 1 | name_len | Low byte when FILETYPE is set |
| 7 | 1 | file_type | Type hint with FILETYPE, 0 through 7 |
| 8 | variable | name | Exactly name_len bytes, padding excluded |

Define need(n) = (8 + n + 3) rounded down to a multiple of four. Linux validates a minimum record of 12 bytes, four-byte alignment, space for the encoded name and containment in a chunk. On the 64 KiB Linux encoding 0xffff represents 65536. Decode before arithmetic. Never advance by zero.

```text
for each directory logical block:
    p = 0
    while p < B:
        require B-p >= 8
        read ino, length, name length and optional type
        require length >= 12 and length % 4 == 0
        require length <= B-p and need(name_length) <= length
        if ino != 0: compare length and exact name bytes
        p += length
    require p == B
```

The first directory block conventionally has dot at 0 with length 12, dot-dot at 12 taking the rest. Their targets are this directory and its parent. Root points both to 2. For a newly created directory at inode 41 under inode 2 and file type encoding, the first twelve bytes are `29 00 00 00 0c 00 01 02 2e 00 00 00`.

A sequential reader can use the next byte offset as its cookie. If the directory changed between calls, revalidate from a safe block boundary. A saved address into old slack can now be inside a different record. Compare live names by bytes even if the type hint is unknown. Obtain authoritative type from the inode.

## 14 Directory changes and path walking

### Insert and remove

Reject duplicate active names before choosing a slot. For an unused record with enough space, reuse its full length. For a live record with length L and minimum m, split it only if L - m accommodates the new record. Set the old length to m and give the new record L - m. If no slot fits, allocate another zeroed directory block and make the new entry span it. Increase the directory length by B.

For example, in a 1 KiB root with just the dot entries, dot-dot has length 1012. Adding hello needs 16 bytes. Shrink dot-dot to 12, place hello at 24 and give it length 1000. Inserting xy shrinks hello to 16, places xy at 40 and gives it 984. Deleting hello extends dot-dot to length 28. The stale name between offsets 24 and 39 has no directory meaning.

Delete by merging the removed record into the preceding record in the same chunk. If it is first, clear the inode and leave a valid full-length free slot. Never merge over a block boundary. A live implementation can retain empty blocks. Update the parent timestamps, directory version and index state on mutation.

### Resolver

Start absolute paths at the caller's root and relative paths at the supplied directory. Check search permission on each directory. Collapse repeated separators. Treat dot as self and dot-dot as parent, respecting the caller's root and mount boundary. A trailing slash requires a directory. Distinguish the operation's final-component follow rule from traversal of ancestors.

On a followed symbolic link, splice its target before the unconsumed suffix. Resolve a relative target from the link's containing directory. Reset to root for an absolute target. Bound expansion memory, nesting and total link traversals. The kernel VFS sets those limits. A dangling final link may be followed by a creating open while a no-follow open must refuse it. Unlink acts on the link itself.

### Directory accounting

A new ordinary directory starts with two references, its own dot and the name in its parent. Its dot-dot adds one to the parent's count. With k child directories the normal link count is 2 + k. A hard link to a regular file changes no parent link count. Enforce the Linux EXT2 link ceiling of 32000 before increasing a count. Reject arbitrary hard links to directories.

## 15 Indexed directories and linear compatibility

DIR_INDEX in the superblock permits indexing. The individual inode uses INDEX, 0x1000. Linux v2.6.32 EXT2 scans the directory linearly and clears the index flag on directory updates. The index is backwards-readable because its control data occupies slack and unused records. Period tools can build it. A reader that does not implement index lookup still has to visit every leaf.

| Root byte | Width | Meaning |
| --- | --- | --- |
| 0 | 12 | Ordinary dot record |
| 12 | 12 | Dot-dot prefix, rec_len is B - 12 |
| 24 | 4 | Reserved, zero |
| 28 | 1 | Hash version |
| 29 | 1 | Root information length, normally 8 |
| 30 | 1 | Indirect levels, 0 for leaves, 1 for a node layer |
| 31 | 1 | Unused flags, zero |
| 32 | 2 | Limit, (B - 32) / 8 |
| 34 | 2 | Count, at least 1 and at most limit |
| 36 | 4 | First logical child block |
| 40 | 8 each | Boundary hash and logical child block pairs |

An internal node starts with a fake record, inode zero and rec_len B. Limit, count and first child begin at offsets 8, 10 and 12. Its limit is (B - 8) / 8. For B = 1024, root capacity is 124 and node capacity 127. The first boundary is implicit. Its hash word has been replaced by limit and count. These child numbers are directory logical blocks. Resolve them through the inode tree.

### Lookup and construction

Use the name's even major hash. Choose the last boundary no greater than that key, or the first entry. Descend the declared levels, checking depth, ranges, monotonically ordered keys and cycles. Search actual leaf names. An odd boundary marks a hash collision continued from a preceding leaf. If the next boundary with its low bit cleared equals the desired hash, search the following leaf too, crossing index nodes as needed.

To rebuild, collect unique live names other than dot and dot-dot. Compute hashes, sort by major then minor with a deterministic byte tiebreaker, pack whole records into leaves and fill final slack. Mark a continued equal-hash split with bit zero. Emit one root or a root and node layer, validate every child and publish the index flag last. Clear the flag before ordinary linear editing. Preserve the superblock capability for other directories.

## 16 Directory hash algorithms

These non-secret indexes accelerate file name lookup. Byte interpretation is part of interoperability. Algorithms 0, 1 and 2 sign-extend each input byte. Algorithms 3, 4 and 5 use unsigned bytes with the corresponding base algorithm. Tools may derive the unsigned variant by adding 3 to the root version when the volume declares unsigned hashing. Preserve the volume convention. An older image with neither convention recorded can depend on the producing architecture.

All arithmetic wraps to 32 bits, shifts right are logical, ROTL rotates a word left. For versions 1, 2, 4, 5 initialise S to the four seed words if any is nonzero. Otherwise use 67452301, efcdab89, 98badcfe, 10325476 in hexadecimal. Process bytes without a NUL terminator. Always clear bit zero of the returned major.

### Legacy, versions 0 and 3

```text
a = 0x12a3fe2d
b = 0x37abe8f9
for each interpreted byte c:
    h = b + (a XOR (c * 7152373))
    if h & 0x80000000: h -= 0x7fffffff
    b = a
    a = h
return (a << 1, 0)
```

### Word packing for the other four versions

At each chunk let r be the total number of bytes still remaining before clipping. Use eight words per half-MD4 chunk and four per TEA chunk. Start each word at r multiplied by 0x01010101. For up to four available bytes per word, shift the word left eight and add the interpreted byte. Unfilled words retain the initial padding. For ASCII hello the first two words are 0x68656c6c and 0x0505056f. Advance by the chunk capacity and repeat while input remains.

### TEA, versions 2 and 5

```text
for each packed chunk (a,b,c,d):
    x = S[0], y = S[1], sum = 0
    repeat 16 times:
        sum += 0x9e3779b9
        x += ((y << 4) + a) XOR (y + sum) XOR ((y >> 5) + b)
        y += ((x << 4) + c) XOR (x + sum) XOR ((x >> 5) + d)
    S[0] += x
    S[1] += y
return (S[0] & 0xfffffffe, S[1])
```

## 17 Half-MD4 and checked hash vectors

Versions 1 and 4 use the eight packed words of Chapter 16. The operation has 24 steps. Start each chunk with (a,b,c,d) = S. Each row below gives eight message indexes, a repeating four-step rotation sequence and an additive constant.

| Round | Order | Rotations | Constant |
| --- | --- | --- | --- |
| F | 0 1 2 3 4 5 6 7 | 3 7 11 19 | 0 |
| G | 1 3 5 7 0 2 4 6 | 3 5 9 13 | 0x5a827999 |
| H | 3 7 2 6 1 5 0 4 | 3 9 11 15 | 0x6ed9eba1 |

```text
F(x,y,z) = z XOR (x AND (y XOR z))
G(x,y,z) = (x AND y) + ((x XOR y) AND z)
H(x,y,z) = x XOR y XOR z

for each chunk X:
    a,b,c,d = S
    for each row f,order,rot,K:
        for t in 0..7:
            u = ROTL(a + f(b,c,d) + X[order[t]] + K, rot[t % 4])
            a,b,c,d = d,u,b,c              # simultaneous
    S = S + (a,b,c,d)                      # component by component
return (S[1] & 0xfffffffe, S[2])
```

### Independent vectors

Each pair below is major/minor in hexadecimal. These values were generated from the archived tools routine ext2fs_dirhash using an all-zero seed. The third message is exactly 33 ASCII bytes, `0123456789abcdef0123456789abcdefX`. It detects the mistake of padding with the clipped chunk length.

| Version | ASCII hello | Bytes 80 ff 41 | 33-byte message |
| --- | --- | --- | --- |
| 0 | 32252546/00000000 | ef677928/00000000 | 6b869690/00000000 |
| 1 | 1746da32/420013b5 | c78d42c6/78e92f92 | 75e0fd86/42338bcb |
| 2 | 6f5bb1a8/231917c2 | 46ebbaf6/4cef98d9 | 993c84be/64feec4c |
| 3 | 32252546/00000000 | 5b31972c/00000000 | 6b869690/00000000 |
| 4 | 1746da32/420013b5 | c0ebcca0/ced4ff9b | 75e0fd86/42338bcb |
| 5 | 6f5bb1a8/231917c2 | c6f01038/8735b29d | 993c84be/64feec4c |

A matching hash never proves equality. Compare the entire candidate name. To test a tree independently, enumerate all leaf records linearly, then find every name through the index. Compare the exact byte names and inode numbers in both traversals.

## 18 Owners, permissions and clocks

The low twelve mode bits use octal 04000 set-user-ID, 02000 set-group-ID, 01000 sticky and the familiar owner, group and other triplets. Within each triplet 4 grants read, 2 write and 1 execute or directory search. Decode the Linux owner as low_uid + 65536 times high_uid. Apply the same rule to the group. An owner of 100001 has low 34465 and high 1.

With nouid32 read only the low halves. On write translate unrepresentable IDs to configured overflow IDs, commonly 65534, and clear the high halves. The native write path also avoids leaving high IDs on deleted inodes. Preserve creator-specific semantics when handling a foreign volume. A 16-bit reserved-space UID is a separate field.

### Creating a child

Set the owner from the creating task's filesystem UID. With grpid, copy the parent group. Otherwise a setgid parent supplies its group and a new subdirectory inherits setgid. In the remaining case use the task's filesystem GID. Apply the default ACL or the umask. For a request of 0666 with mask 0027 the mode becomes 0640. A directory requested as 0777 in the setgid branch becomes 02750. Apply privilege checks to changes of ownership, group and set-ID bits.

Traverse using search permission on each directory. Creation and removal need parent write and search. In a sticky directory deletion or replacement generally requires ownership of the entry, ownership of the directory or suitable privilege. Check read-only state, immutable and append restrictions before changing storage. A Linux VFS enforces credentials, capabilities, security hooks and descriptor access modes. A disk image library without that environment must describe where the checks occur.

### Timestamp effects

| Operation | Ordinary changes, subject to policy |
| --- | --- |
| Create | Initialise atime, mtime and ctime to current seconds |
| Read | Update atime when permitted by mount and inode policies |
| Write or truncate | Update mtime and ctime, including a changed length |
| chmod, chown, flags, xattr | Update ctime |
| Link or unlink | Change target ctime and parent mtime and ctime |
| Rename | Update affected parents and moved or replaced object status |
| Final deletion | Record deletion seconds in i_dtime |

The native inode decoder sign-extends the three 32-bit live timestamps. Their range is 1901-12-13 20:45:52 through 2038-01-19 03:14:07 UTC. Store whole Unix seconds. Floor a negative fractional timestamp toward the previous second. For example, minus one nanosecond encodes as ff ff ff ff. Do not assign creation-time semantics to ctime. Classic inodes have no separate birth time.

## 19 External extended attributes

A nonzero i_file_acl points to one filesystem block. The compatible EXT_ATTR bit advertises the facility. The native driver can set it when adding attributes. A value is an arbitrary byte string and an empty value is distinct from removal. The disk representation groups a namespace index with a suffix, excluding the namespace prefix.

| Offset | Width | Header field | Rule |
| --- | --- | --- | --- |
| 0 | 4 | h_magic | 0xea020000, bytes 00 00 02 ea |
| 4 | 4 | h_refcount | Number of inodes referencing this block |
| 8 | 4 | h_blocks | Exactly one for native EXT2 |
| 12 | 4 | h_hash | Combined entry hash or zero |
| 16 | 16 | h_reserved | Zero on construction |

Starting at offset 32, entries grow up and values grow down. Each entry has the following offsets from its own start.

| Offset | Width | Entry field | Rule |
| --- | --- | --- | --- |
| 0 | 1 | e_name_len | Suffix length in bytes |
| 1 | 1 | e_name_index | Namespace number |
| 2 | 2 | e_value_offs | Value offset from block start |
| 4 | 4 | e_value_block | Zero, external value blocks unsupported |
| 8 | 4 | e_value_size | Exact unpadded length |
| 12 | 4 | e_hash | Per-entry hash |
| 16 | variable | e_name | Suffix without a terminator |

Entry stride is align4(16 + suffix length). A zero u32 marks the end. Sort by namespace, then suffix length, then unsigned byte comparison. Validate all spans including padding, the terminator and the gap between entries and values before copying. Reject duplicate keys and conflicting overlaps. Unknown namespaces must survive unrelated changes.

| Index | Full spelling | Suffix on disk |
| --- | --- | --- |
| 1 | user.example | example |
| 2 | system.posix_acl_access | Empty |
| 3 | system.posix_acl_default | Empty |
| 4 | trusted.example | example |
| 5 | Reserved for Lustre | Preserve opaque data |
| 6 | security.example | example |

Example with B = 1024 and user.k = shared. Store length 1 and index 1 at 32, offset 1016 at 34, zero at 36, size 6 at 40 and k at 48. The entry ends at 52. Put four zero bytes at 52. Value bytes at 1016 through 1021 have two zero pad bytes. The entry and block hashes are both 0x6873166f.

## 20 Attribute updates, sharing and discovery

For an update, decode all entries, enforce create-only or replace-only semantics, and plan a complete replacement before writing anything. Start the high-water pointer at B. For each nonempty value subtract align4(size), zero the allocated area and copy the actual bytes. Emit its entry at the low pointer and advance. Require space for a four-byte zero terminator. A zero-length value needs no data allocation. If no entries remain, drop the inode pointer and release the old reference.

### Hashing and sharing

```text
entry_hash = 0
for c in suffix:
    entry_hash = ROTL(entry_hash,5) XOR extended(c)
for w in zero_padded_value_as_little_endian_u32:
    entry_hash = ROTL(entry_hash,16) XOR w

block_hash = 0
for entry in stored order:
    if entry.hash == 0: return 0
    block_hash = ROTL(block_hash,16) XOR entry.hash
return block_hash
```

Use 32-bit results. The historical Linux code uses plain char for names, signed on the reference x86-64 build. Tools and architectures may differ on bytes above 127. Treat the hash as a cache hint. Compare names, indexes, sizes and bytes before sharing. Linux limits sharing to 1024 references. Cache keys must distinguish devices.

If two files share one attribute block, changing one file must leave the other intact. Prepare an unshared replacement or acquire an identical existing block. Commit the new inode pointer before releasing the old reference. Drop the old allocation only at zero references. Protect the count against simultaneous changes. Charge each inode a block of sectors while its external pointer exists. Verify the reference count by scanning every live inode.

### Discovery and access

A list operation returns complete visible names, each followed by a zero byte. A size query returns their total byte count. Return a range error for a short buffer. Order is not part of name equality. User attributes depend on user_xattr and permission checks. Trusted entries require suitable privilege. Security entries involve the security framework. ACL visibility depends on ACL support. Looking up a supplied name cannot discover unknown keys.

### Larger inode bodies

Some tools place attributes after the 128-byte prefix and i_extra_isize bytes of extra data. Read the u16 at 128 only when W permits. Check alignment and bounds. The four-byte magic at 128 + extra_isize precedes the first entry. In-body value offsets are relative to that first entry. No external reference count or sector charge applies. These later tool conventions are an interoperability extension. The archived native EXT2 xattr path uses external blocks. Preserve unfamiliar extra fields and handle conflicts explicitly.

## 21 POSIX access and default ACLs

Linux EXT2 stores the ACL as the value of namespace 2 or 3. The on-disk version is a little-endian u32 equal to 1. Each entry begins with a u16 tag and u16 permissions limited to 0 through 7. Only named users and groups append a u32 ID. Linux userspace uses version 2 and eight-byte entries, filling unused IDs with 0xffffffff. Convert at the boundary.

| Tag | Name | Width | Order and meaning |
| --- | --- | --- | --- |
| 0x01 | USER_OBJ | 4 | Exactly one owner |
| 0x02 | USER | 8 | Zero or more named UIDs in increasing order |
| 0x04 | GROUP_OBJ | 4 | Exactly one owning group |
| 0x08 | GROUP | 8 | Zero or more named GIDs in increasing order |
| 0x10 | MASK | 4 | Required when any named entry exists |
| 0x20 | OTHER | 4 | Exactly one, last |

Reject a malformed length, unknown tag, repetition, duplicate ID, missing required element, out-of-order entry or excess permission bits. Do not attach a default ACL to a non-directory. A simple access ACL representable solely by mode can be collapsed into those bits.

### Worked value

```text
01 00 00 00                version 1
01 00 07 00                owner rwx
02 00 04 00 2a 00 00 00    user 42 r--
04 00 05 00                owning group r-x
10 00 05 00                mask r-x
20 00 00 00                other ---
```

Owner bits come from USER_OBJ. Group bits come from MASK if present, otherwise GROUP_OBJ. Other bits come from OTHER. Thus the example represents mode 0750 with an extra named user. User 42 receives read only. Changing mode to 0700 leaves the named entry intact but sets the mask to zero.

### Access and inheritance

First test the owner, then an exact named user filtered by the mask. Next examine matching owning and named groups. A matching entry must grant the requested access subject to the mask. If groups matched but none suffice, deny. Only a subject with no prior match uses OTHER. VFS overrides for privileged callers are separate.

With a parent default ACL, copy it to the child access ACL and intersect owner, group class and other with the requested mode. Preserve named entries behind the resulting mask. A directory also inherits the unmodified default ACL for its own children. Without a default ACL apply the umask. Updating mode changes owner, the group class mask or group object, and other. Keep the stored ACL and mode consistent in one update.

## 22 Inode flags and controls

The flags word combines behavioural requests, legacy reservations and layout information. The ability to store a bit is weaker than an implementation of its historical intention. In particular the compression, secure deletion and undelete bits provide no such service in the reference driver.

| Mask | Name | Effect or status |
| --- | --- | --- |
| 0x00001 | SECRM | Historical secure-deletion request |
| 0x00002 | UNRM | Historical recovery request |
| 0x00004 | COMPR | Compression request, no compressor |
| 0x00008 | SYNC | Synchronous updates |
| 0x00010 | IMMUTABLE | Prevent ordinary changes, unlink and rename |
| 0x00020 | APPEND | Append-only file or restricted directory removal |
| 0x00040 | NODUMP | Hint to backup programs |
| 0x00080 | NOATIME | Suppress access-time updates |
| 0x00100 | DIRTY | Compression bookkeeping reservation |
| 0x00200 | COMPRBLK | Compressed-block reservation |
| 0x00400 | NOCOMP | Do not compress |
| 0x00800 | ECOMPR | Compression error reservation |
| 0x01000 | INDEX | Indexed directory, also called BTREE |
| 0x02000 | IMAGIC | AFS directory convention |
| 0x04000 | JOURNAL_DATA | Journalled family reservation |
| 0x08000 | NOTAIL | Tail-merging hint |
| 0x10000 | DIRSYNC | Synchronous directory changes |
| 0x20000 | TOPDIR | Allocator hint for directory trees |
| 0x80000000 | RESERVED | Library reservation |

### Masking

For creation inherit SECRM, UNRM, COMPR, SYNC, IMMUTABLE, APPEND, NODUMP, NOATIME, COMPRBLK, NOCOMP, JOURNAL_DATA, NOTAIL and DIRSYNC from the parent. Apply the type mask. Directories retain these, regular files lose DIRSYNC and TOPDIR, and other objects keep only NODUMP and NOATIME. TOPDIR itself does not propagate.

The reference GETFLAGS returns bits masked by 0x0003dfff. SETFLAGS type-filters the request, changes only the bits in 0x000380ff, preserves the rest and updates the VFS inode flags and ctime. Require a writable mount and the owner or appropriate capability. A change to APPEND or IMMUTABLE additionally requires CAP_LINUX_IMMUTABLE. Exclude active quota files. Append enforcement belongs at open, write, truncate, unlink and rename boundaries. In a directory allow permitted additions without allowing existing names to be removed or replaced.

## 23 Generation, allocation windows and file handles

These operations are demonstrated by [the guest probe](../tests/linux/observe.c). The numerical ioctl requests below are for native Linux x86-64. They encode a long-sized request, while the driver accesses an int through the supplied pointer. Other ABIs must use their own ioctl encodings and compatibility translations.

| Operation | x86-64 request | Behaviour |
| --- | --- | --- |
| GETFLAGS | 0x80086601 | Read user-visible inode attributes |
| SETFLAGS | 0x40086602 | Change permitted inode flags |
| GETVERSION | 0x80087601 | Read i_generation |
| SETVERSION | 0x40087602 | Set i_generation and update ctime |
| GETRSVSZ | 0x80086605 | Read in-memory per-file window goal |
| SETRSVSZ | 0x40086606 | Set or disable the window goal |

### Generation

A file handle needs to distinguish two objects occupying the same inode number at different times. On creation assign a generation from a serialised counter. Save it at inode offset 100. For exported file handles validate the inode range, liveness and the supplied generation when nonzero. Reject stale generations. Changing contents alone does not assign a new generation. SETVERSION checks write access to the mount and owner or capability. Test 0x13579bdf through the ioctl, close, unmount, check bytes df 9b 57 13 and reopen.

### Reservation windows

An enabled regular file can have an in-memory structure with its current preferred interval, goal length and hit count. A new default goal is eight blocks. SETRSVSZ can initialise the structure. The native local variable is an unsigned short. After conversion it clamps to 1027. Zero disables reservation for the file. GETRSVSZ requires an existing structure, a regular file and the reservation option. Otherwise it returns ENOTTY. SETRSVSZ also checks ownership, a writable mount and serialises changes with truncation.

The window is a preference for contiguous placement. It is neither a quota nor a guarantee of future free space. There is no corresponding inode field to persist. Test the sequence 32, 8192 and 0 with immediate reads yielding 32, 1027 and 0. A fresh mount can lose the preference.

### Open file descriptions

Keep references to an inode incarnation, independent of its names. An unlinked open file remains accessible until its last reference goes away. A per-open cursor, ownership lease or module generation can guard a host API. Those host mechanisms do not implement GETVERSION. Reusing the inode number while the old open description still owns its data can silently redirect writes.

## 24 Mount options and admission policy

The Linux mount sequence takes defaults from the superblock, compile-time options, VFS flags and explicit arguments. At offset 256 the low default bits are debug 1, BSD groups 2, user xattr 4, ACL 8 and UID16 16. The error policy and reserved user and group come from their separate fields. Preserve unknown defaults during unrelated edits.

| Option or pair | Purpose |
| --- | --- |
| sb=N | Alternate superblock at N times 1024 bytes |
| bsddf, minixdf | Subtract structural overhead or report raw total |
| grpid, bsdgroups | New objects inherit the directory group |
| nogrpid, sysvgroups | Use task group except for setgid inheritance |
| resuid=N, resgid=N | Override reserved-space identities |
| errors=continue | Record the error and continue under kernel policy |
| errors=remount-ro | Record the error and switch to read-only |
| errors=panic | Kernel panic policy, inappropriate as a library default |
| nouid32 | Use low IDs and overflow conversion |
| oldalloc, orlov | Directory allocator selection |
| reservation, noreservation | Enable or disable window preferences |
| user_xattr, nouser_xattr | User namespace availability |
| acl, noacl | POSIX ACL handling |
| usrquota, grpquota, quota | Request VFS accounting support |
| noquota | Accepted compatibility option in the reference parser |
| debug | Additional diagnostic output |
| check=none, nocheck | Historical compatibility spellings |
| nobh | Select the applicable no-buffer-head path |
| xip | Execute in place where configuration and device permit |

Use sb first when selecting an alternate, because locating the superblock precedes general parsing. With a 4 KiB block and G = 32768 the first backup is at block 32768, so sb=131072. Reading the wrong unit may still lead to apparently plausible bytes. Validate the group number and descriptors before relying on the result.

Read-only, synchronous, dirsync, noatime, nodiratime, relatime and strictatime are also influenced by VFS policy. A disabled build option may cause a warning or rejection. Capability detection should test the resulting operation. Merely accepting an option string establishes little.

### Failure classes

A bad magic or out-of-device extent ends recognition. Unknown encoding ends the appropriate access mode. An operational I/O error must be propagated. A stale check interval is a maintenance warning. None of these events alone authorises reconstruction of an alternate superblock or clearing a recorded error.

## 25 Mount state and durability

The two state bits describe validity and recorded errors. Save the original state in memory before changing it. An initially clean volume has bit 0 set. A writable mount of that volume increments the 16-bit mount count, supplies a default maximum of 20 if zero, clears the valid bit, refreshes counts and writes the mount time. The kernel writes the active superblock. Ordinary sync does not mark a live writable mount clean.

| Stage | Count | s_mtime | s_state for clean input |
| --- | --- | --- | --- |
| Before mount | 5 | 1600000000 | 1 |
| Read-only open and close | 5 | 1600000000 | 1 |
| Writable open at 1700000000 | 6 | 1700000000 | 0 |
| Create, write and sync | 6 | 1700000000 | 0 |
| Clean writable unmount | 6 | 1700000000 | 1 |

The native sync path updates mount time when clearing a previously valid state. Do not assume the same timestamp transition for an already unclean volume. On a normal close restore the saved mount state including errors recorded during the session. Never manufacture clean status if the initial state was unclean or writeback failed. A library that maintains an operation-scoped dirty indicator has a different externally observable history.

### Mount and remount sequence

1. Acquire the appropriate device lease. Validate the superblock and descriptors and instantiate root. Save state, options and counters.
2. On writable admission, warn about prior invalid state, errors, an expired interval or a reached count. Persist the writable state before admitting dependent operations.
3. On a transition to read-only, drain writes and restore the eligible state. On a transition to writable, recheck required features and enter the writable sequence. Roll back options if remount fails.
4. On shutdown, stop new operations, close writers, finish deferred deletions and flush data, allocation maps, inode tables and summaries. Persist the eligible final state only after those writes succeed.

A negative signed maximum disables mount-count checking. A zero interval disables interval checking. With an interval use a checked difference from lastcheck, handling a backwards clock. A completed consistency check may reset the count and update lastcheck. Mounting is not that check.

### Errors

Linux ext2_error records an error in memory and in the writable superblock and invokes the selected policy. A standalone host should retain the error, prevent unsafe mutations and return a precise failure. If storage refuses a final flush, the durable image may differ from the last bytes seen in memory.

## 26 Inode placement and free space

Placement determines locality and fragmentation, not the meaning of a file. Any policy must obey ownership, counts, reserved storage and allocation boundaries. The following reproduces the intent and selection criteria of the reference ialloc.c.

### Directory placement

Old allocation searches for a group with at least average free inodes and favours the largest number of free blocks. Orlov instead spreads unrelated directory trees and tries to put their descendants together. Compute mean free inodes I and blocks Q by integer division over N groups. For a root child or a TOPDIR parent, start at a random group, walk circularly and prefer the smallest directory count among groups with at least I and Q free resources.

For lower-level directories let R be the total directory count, replacing zero by one for division. Start at the parent group. The reference uses these thresholds and a small per-group debt counter.

```text
blocks_per_dir = (T - free_blocks) / R
max_dirs = R / N + J / 16
min_inodes = I - J / 4
min_blocks = Q - G / 4
max_debt = clamp(min(G / max(blocks_per_dir,256), J / 64), 1, 255)
```

Avoid unsigned underflow in the minima. Reject candidates with no allocatable inode, debt at or above max_debt, too many directories, or insufficient free inodes or blocks. If necessary retry with average free inodes and finally any free inode. Charge one debt unit for a directory up to 255 and repay one for a non-directory down to zero. Debt is a memory heuristic.

### Other objects

Try the parent group when it has both resources. Otherwise start from a parent-inode-dependent group, probe using successively doubled steps, then perform a linear fallback to find free inodes even where data must live elsewhere. After finding a candidate zero bit, claim it atomically under the group lock and retry on contention. Recheck that the resulting number is ordinary and in range. Decrement free-inode counters and increment the directory count if appropriate.

Initialise the full record, owner, group, timestamps, generation, flags, security attributes and ACL before publishing the directory entry. On failure release the claim, restore all counters and discard provisional attributes. Exhausted inode space can produce ENOSPC even with large amounts of data space remaining.

## 27 Block placement and accounting

### Allocation

Prefer the physical successor of a recent sequential allocation. Otherwise use a preceding mapped neighbour, a nearby indirect block or a location in the inode's group. The reference can spread unrelated writers through different regions of a group. Locality is a goal. A free block in another group is legitimate.

Search the preferred group before moving circularly. Read and validate its block bitmap. Exclude static metadata even if an accidental zero bit suggests it is free. Find a free candidate, then try to extend into adjacent free bits up to the request and the end of the current mapping branch. With a reservation, intersect the search with its window. If necessary relocate or discard the window and retry without that preference.

Keep reservation intervals disjoint in a filesystem-wide ordered tree. Represent endpoints consistently. Linux uses an inclusive end. A successful interval with many allocation hits can grow, capped by the configured limit. Guard reservation lookup, extension and removal against concurrent allocation. Discard outstanding reservations on relevant close, truncation or inode teardown paths. Only actually allocated blocks become set bits.

### Reserved capacity

The reference refuses ordinary allocation when the free count is below reserved + 1. Exceptions include CAP_SYS_RESOURCE, the configured UID, or membership in the configured nonzero reserved GID. A zero reserved GID alone grants no group exception. Apply quota checks independently. Report quota exhaustion separately from an allocation search with no free blocks.

### Reporting

| Reported value | Calculation |
| --- | --- |
| f_bsize | B |
| f_bfree | Free valid blocks, including the reserve |
| f_bavail | max(0, free blocks - reserved count) |
| f_files | Total inode count |
| f_ffree | Free valid inode bits |
| f_namelen | 255 bytes |
| minixdf total | T |
| bsddf total | T minus estimated structural overhead |

The reference overhead starts with F, adds group superblock and descriptor contributions, then N times (2 + table_len). This is reporting policy. Use actual ownership and bitmaps for allocation. A 100-block free count with a 25-block reserve gives ordinary callers 75 available blocks. It does not imply that a contiguous 75-block run exists.

A free operation first removes the last live mapping, serialises with readers, clears the exact claimed bits and restores the group, global, inode and quota charges. Encountering an already clear bit is evidence of inconsistency. Incrementing counters a second time compounds it.

## 28 Namespace operations and lifetime

Separate a directory reference, an allocated inode and an open description. A successful pathname lookup pins the inode until the operation releases it. Locks must also cover the parent entries being changed. The effects below assume permission, limit, name and type checks have already succeeded.

| Operation | Required work |
| --- | --- |
| create | Allocate a regular inode, set link count one, initialise and insert the name |
| mknod | Initialise type and device encoding where relevant, insert one reference |
| symlink | Store the exact target by Chapter 12, publish the link inode |
| mkdir | Reserve parent link capacity, initialise dot and dot-dot, publish and increment parent |
| link | Hold the source, reject directories and cross-volume links, increment and publish |
| unlink | Verify expected target, remove the name, drop one link and update ctime |
| rmdir | Require an empty directory apart from valid dot entries, remove it and its parent claim |
| final close | Release the last open reference and reclaim an unlinked object |

If a new name cannot be inserted, back out its prospective link count, provisional allocation and parent changes. A failure later in the operation must leave a state the checker can explain. Do not rely on the existence of an ext3-style orphan log.

### Rename across directories

1. Lock the parent paths in a consistent order. Resolve both names again. A source and destination already identifying the same inode are a successful no-op under ordinary POSIX rename.
2. Reject incompatible replacement types, a nonempty target directory, protected parents, root moves and a move into the source's subtree. Trace ancestors with a visited set. A loop is a malformed namespace.
3. If adding a directory to a new parent without replacing a directory, check its link ceiling. Reserve destination space before deleting the source.
4. Install or replace the destination. Drop the displaced object's name and, for a directory, its dot reference. Preserve any object still held open.
5. Remove the source entry. For a moved directory change dot-dot and decrement the old parent's count. Increment the new parent's count only when it gained a child directory. Replacing a directory in the same parent yields a net loss of one child.
6. Update timestamps and invalidate both name-cache entries. Release locks after readers can observe a consistent namespace.

Linux locking supplies atomic visibility to concurrent users. Without a journal, a sudden power loss can still expose either side of a multi-block rename. Test both live semantics and the recoverability of intermediate storage states.

## 29 Kernel integration and concurrency

An EXT2 implementation needs an I/O contract, ownership of caches, reference lifetimes and a lock order. These decisions are not encoded by the disk. Linux divides responsibility among the VFS, page and buffer caches, the filesystem and the block device.

### Interfaces to provide

| Service | Filesystem responsibility | Host responsibility |
| --- | --- | --- |
| Buffered I/O | Map runs, allocate missing blocks, handle holes | Page caching, copying and dirty writeback |
| Direct I/O | Provide stable mappings and account for extension | Enforce alignment, coordinate page-cache invalidation |
| Memory mapping | Support page faults and truncate synchronisation | Virtual memory, mapping protection and shared dirty pages |
| fsync | Make required data and retrieval metadata durable | Propagate device flushes and failures |
| FIEMAP and bmap | Convert logical offsets to actual physical runs | Apply caller permissions and result conventions |
| Export handles | Resolve inode and generation, reject stale objects | Namespace and transport |
| Quota files | Read and persist accounting through internal I/O | Policy, limits, grace, credential and group decisions |

The reference file.c uses generic VFS operations and simple_fsync. Its inode.c provides mapping, direct-I/O and truncation paths. A portable engine can expose a smaller host contract. Claims of kernel equivalence need explicit tests for every additional service.

### Locking strategy for a new engine

A workable order is a volume lease, namespace topology lock, ordered parent and object locks, per-inode mapping lock, then short group and counter locks. Handle shared attribute blocks using a stable block-number order. Never wait on re-entrant host callbacks while holding an incompatible lock. Bound the size of a transaction and document whether concurrent callbacks are permitted.

For optimistic mapping reads retain each pointer value and the block containing it. If any parent changed during I/O, discard that result and restart. A truncating writer detaches under the mapping lock before freeing a subtree. Serialise allocation with truncation, and delay reuse until no reader can hold the old contents. Keep cache keys scoped to the volume incarnation and invalidate negative names after insertion.

### Optional historical facilities

Execute-in-place needs suitable direct-access storage, page-compatible block geometry and the kernel's XIP implementation. On a hole the read and creation paths differ. New storage must be initialised before exposure. See xip.c and xip.h. The nobh option changes buffered implementation details. Neither option adds an on-disk feature bit. Quota support likewise depends on kernel configuration and separate accounting formats. A reserved free-space floor cannot emulate per-user quotas.

## 30 Mutation ordering without a journal

The native format has no committed-transaction record. Separate three goals. Live readers need coherent state. A caller receiving success after sync expects durability. A checker needs enough surviving structure to classify damage after interruption. A before-image in volatile memory helps with a reported I/O error and vanishes at power loss.

### A conservative standalone protocol

1. Acquire exclusive write access. Read and validate every affected block. Record original sector bytes and build the new state off-device. Reject missing space, conflicting ownership and unsupported changes before publishing.
2. Establish a durable unclean state. Keep it throughout a writable Linux-style mount. Propagate a failed barrier before continuing.
3. For allocation, claim storage, initialise contents and prepare child metadata. Persist children before exposing parent references. A leaked allocated block can be recovered more safely than a live pointer to a free block.
4. For removal, disconnect references before reusing storage. Hold live unlinked objects until final close. Reconcile inode sectors, links, group counters and global totals.
5. Flush the complete change. After any failure, restore saved bytes in a dependency-safe order and flush them. If rollback fails, stop accepting writes and report a need for recovery.
6. At a clean close verify no pending operations, restore eligible state and flush again. Avoid announcing success if the final barrier is uncertain.

This is an engineering design for a new host. Native EXT2's buffered execution does not promise this exact sequence. Device caches, reordered writes and partial sectors can invalidate an assumed write order. A barrier is useful only when the host honours its durability contract.

### Interruption analysis

| Observed state | Likely consequence | Independent check |
| --- | --- | --- |
| Allocated bit, no owner | Leak or unfinished reservation | Reconstruct ownership including special inodes |
| Owner points to clear bit | Risk of double allocation | Stop allocation and verify the unique claim |
| Two ordinary owners | Ambiguous contents | Preserve both references for investigation |
| New name with missing inode | Dangling directory entry | Verify inode identity and other references |
| Wrong parent after rename | Disconnected or multiply linked tree | Traverse dot-dot and forward names separately |
| Valid flag set during partial update | Future mount may trust damaged data | Inspect ownership even when marked valid |

Never use a private byte in the reserved tail as a transaction log. If a design needs atomic recovery stronger than EXT2 can provide, the host must supply that guarantee outside the volume.

## 31 A volume in 22 blocks

This complete recipe makes an 8 MiB original-format image containing a root directory and the six-byte file /hello. Twenty-two blocks are marked allocated. Block zero lies outside the allocation domain. Initialise all 8388608 bytes to zero for a new disposable image. Leave every field not mentioned below zero. Encode each scalar little-endian.

| Absolute bytes | Contents |
| --- | --- |
| 0 to 1023 | Boot area. See chapter 34 before reformatting. |
| 1024 to 2047 | Primary superblock |
| 2048 to 3071 | One 32-byte descriptor and padding |
| 3072 to 4095 | Block bitmap |
| 4096 to 5119 | Inode bitmap |
| 5120 to 21503 | 128 inodes at 128 bytes each |
| 21504 to 22527 | Root directory, block 21 |
| 22528 to 23551 | File data, block 22 |
| 23552 to 8388607 | 8169 free blocks |

### Populate the prefix

At base 1024 write u32 pairs (offset,value) for (0,128), (4,8192), (12,8169), (16,117), (20,1), (32,8192), (36,8192), (40,128) and (64,1600000000). Set u16 fields (54,20), (56,0xef53), (58,1) and (60,2). Revision and both exponents remain zero. No optional feature is set.

At base 2048 write u32 values 3, 4 and 5 at offsets 0, 4 and 8. Write u16 values 8169, 117 and 1 at offsets 12, 14 and 16. The free count is 8192 minus one excluded block minus 22 allocated blocks. Ten inodes are reserved, including root, and inode 11 is used.

Set bytes 3072 through 3074 to ff ff 3f. Set byte 4095 to 80 for the nonexistent final block. Set 4096 and 4097 to ff 07. Fill 4112 through 5119 with ff for the inode padding. All intervening bytes stay zero.

### Populate two records

Inode 2 starts at byte 5248. Inode 11 starts at 6400. For both, set u32 fields at 8, 12 and 16 to 1600000000 and at 28 to 2. For inode 2 set u16 mode 040755, u32 size 1024, u16 links at 26 to 2 and u32 first pointer at 40 to 21. For inode 11 use 0100644, 6, 1 and 22. Continue with the actual directory bytes on the next page.

## 32 Decode the specimen by hand

At absolute 21504 write the following hexadecimal bytes. Whitespace separates bytes. The second and third records begin at relative offsets 12 and 24.

```text
02 00 00 00 0c 00 01 00 2e 00 00 00
02 00 00 00 0c 00 02 00 2e 2e 00 00
0b 00 00 00 e8 03 05 00 68 65 6c 6c 6f 00 00 00
```

Leave the rest of the block zero. At 22528 write `65 78 74 32 21 0a`, the five characters ext2! followed by a line feed. The logical file ends immediately after that line feed.

### Trace a lookup

1. Read the magic at 1080 and the revision at 1100. Compute B = 1024, F = 1, G = 8192, J = 128 and W = 128.
2. Descriptor zero at 2048 points to table block 5. Inode 2 is at 5 times 1024 plus 128. Its first pointer at 5288 is 21.
3. Read block 21. The first two lengths each advance 12 bytes. At relative 24 decode the inode as 11, length 0x03e8 = 1000, name length 5. The record ends exactly at 1024.
4. Inode 11 lies at 5120 + 10 times 128. Its low size at 6404 is six, high word zero, first pointer 22. Read six bytes from that block.
5. Confirm the block map has bits 20 and 21 set for blocks 21 and 22. Confirm inode bits 1 and 10. Only the named file has an ordinary incoming reference. The dot entries account for the root's two links.

### Dynamic counterpart

Set revision to 1, first_ino to 11, inode_size to 128, incompatibility mask to 2 and read-only-compatible mask to 3. Store sixteen UUID bytes, then a label up to sixteen bytes. Set the type bytes at relative directory offsets 7, 19 and 31 to 2, 2 and 1. Everything else in this single-group example can remain unchanged. The old two-byte name lengths would now be nonsense to a reader unaware of FILETYPE.

The independent constructor [image.hpp](../tests/image.hpp) emits both variants. The separate [1993 layout exercise](../tests/linux/early.c) uses the original compiler model, earlier padding and different timestamps. Neither obtains its layout from the provider.

## 33 Designing a formatter

A formatter has to solve for geometry before placing metadata. Inputs include the usable byte length, block size, revision, inode density, reserve policy, label, optional bad blocks, sparse policy and descriptor layout. Keep every operation relative to the selected volume. Validate the complete request before writing. Preserve the first 1024 bytes except for confirmed conflicting filesystem metadata described in chapter 34.

### Planning algorithm

```text
T = floor(device_bytes / B)
F = (B == 1024 ? 1 : 0)
choose G <= 8*B and representable by target tools
repeat:
    N = ceildiv(T - F, G)
    choose J from desired inode total / N, rounding up
    round J to a multiple of lcm(8, B/W)
    require 0 < J <= 8*B and N*J <= 0xffffffff
    compute descriptor pages, table length, all backup locations
    reserve maps, tables, bad blocks and required system files
    if all groups fit: break
    adjust geometry or remove an unusable short last group
    require the plan is making progress
```

For original media select W = 128, dense classic descriptors and no feature bits. For dynamic media choose each compatible feature explicitly. Generate a fresh 16-byte UUID for independent volumes. If indexing is offered, supply a seed and default hash convention. Set initial state and counters, reserved identities, errors and maintenance policy. Choose a nonnegative reserved count below the capacity available after system allocations.

### Placement and publication

Build a map of fixed metadata first. Find two available blocks and a contiguous table span in each group. Respect defective blocks. Initialise complete maps including their padding, zero inode table storage and initialise special inodes. Allocate the root and write the two dot entries. A lost+found directory is conventional and can be pre-expanded with valid unused directory records. If created, charge its inode, data blocks, parent link and used-directory count.

Recount maps and records, then encode descriptors. Keep the primary invalid until the backups and any boot record change are durable. Read back a changed record before publishing the primary. Preserve adjacent bytes on large sectors. Flush and reopen through an independent decoder. Check directory reachability and ownership as well as counters. A successful magic read proves only that two bytes are correct.

### Wide blocks

Linux block size is constrained by the running kernel's page size. The x86-64 reference guest covers 1, 2 and 4 KiB. For 8, 16, 32 and 64 KiB image work use an explicit G known to be readable by the intended tools. The test matrix uses 8192 and separately probes the formatter's defaults. A 16-bit free-count field and a one-block bitmap impose distinct limits.

## 34 Bad blocks, boot data and expansion space

The bad-block inode is an allocation exception. Its leaf pointers list defective physical blocks. The indirect blocks needed to store that list must themselves be good. A checker counts the leaves as unavailable without reading their contents. In the period tools bb_inode.c, i_size equals the number of bad leaves times B and the sector field is set from that leaf count. Track index blocks separately for physical ownership.

At 1 KiB, a list of 285 bad blocks uses 12 direct positions, 256 single-indirect entries and 17 entries through a double-indirect branch. It needs three good pointer blocks. Verify the full list after a write elsewhere and after resizing. If a listed defect intersects fixed metadata, do not resolve it by marking the metadata free.

The boot area and the boot loader inode are different storage. The prefix precedes the primary superblock. Inode 5 can point to actual data with a mode, length, sector charge and no ordinary name. Preserve it during scanning, defragmentation and reconstruction. A boot consumer may depend on its physical placement.

### Reusing a FAT32 partition

An explicit format reads the first 512 bytes. Require a jump (E9 or EB xx 90), 55 AA at 510 and FAT32 followed by three spaces at 82. Read little-endian fields. The 16-bit words at 17, 19, 22 and 42 are zero. The 16-bit sector size at 11 is a power of two from 512 to 4096, independent of the new host. Byte 13 is a power of two from 1 to 128. Require a positive 16-bit count at 14 for reserved sectors and one or two FATs at byte 16. FAT length at 36, total sectors at 32 and root at 44 are unsigned 32-bit values.

Subtract reserved sectors and all FAT sectors from total sectors at 32. Reject this identification if the total exceeds the volume or the data span is empty. Divide the span by byte 13, rounding down. For C clusters require C >= 65525, C+1 below 0x0ffffff0, space for C+2 four-byte entries per FAT and root cluster at 44 in 2 through C+1.

On a match, zero byte 13. Clear bytes 510 and 511 only if bytes 90 through 509 are all zero. With boot code present, retain 55 AA even if blkid also reports PTTYPE=dos. Preserve all other bytes. Read, modify and write whole sectors. Stop on a write, flush or comparison error. Probing and mounting never apply this edit.

### Resize inode 7

For a classic dynamic layout with R reserved GDT blocks and L current descriptor pages, reserve blocks F + 1 + L through F + L + R in the primary group and the corresponding slots in every backup group. Set RESIZE_INODE and s_reserved_gdt_blocks. The tools create an inode of mode 0100600 with one link and a real double-indirect root at i_block[13]. Logical length is (12 + A + A²) times B. Use the high size word if required.

```text
for r in 0 .. R-1:
    p = F + 1 + L + r
    double_root[(L+r) % A] = p
    k = 0
    for g in increasing backup groups except group zero:
        require k < A
        block(p).word[k] = p + g*G
        k += 1
```

Validate the ring length, prevent slot reuse, leave unused entries zero and charge the root, reserved primary pages and their backups. With 36 groups, G = 1024, B = 1024, L = 2 and R = 8, root slot 2 points to block 4. Its first entries are 1028 and 3076. Seven backup groups give 1 + 8 times 8 = 65 charged blocks, or 130 sectors. A program treating the reservation map as ordinary duplicate ownership would damage the layout.

## 35 Resizing and relocation

This chapter describes an offline transformation. Resize is a utility operation on an unmounted or otherwise exclusively held volume. A larger partition does not by itself add usable blocks. A filesystem shrink must be complete before shortening its backing device. Keep an independent recoverable source throughout a conversion.

### Plan both layouts

Compute old and new groups, descriptor counts, bitmap tails, table locations and static metadata sets. Build a complete old ownership map. Reserve every destination that will become metadata, including new replicas inside existing groups. Find live data, indirect pages, attribute blocks, tables or inode numbers that would be displaced. Refuse the operation if the target has insufficient good space or the layout cannot be transformed without losing an unknown owner.

### Growth from 24 to 36 groups

With 1024-byte blocks and G = 1024, increasing T from 24576 to 36864 crosses the first 32-descriptor boundary. Group zero needs a second classic descriptor page. If reserved, consume the first slot and its replicas, reduce R, update inode 7 and create the new backup lists. Without reserved space a classic conversion must move any colliding maps or table. META_BG instead places the new page at group 32 and its available replica in 33. Group 32 has no sparse superblock.

Initialise newly valid bits in the old tail. Mark new metadata before counting free space. Initialise new inode maps and tables and create all specified copies. Publish the larger geometry only after referenced structures are durable. Reopen and check live files across the change.

### Shrink and movement

1. Prevent new allocations in the removed range. Select free destinations below the cutoff, excluding new metadata and outstanding reservations.
2. Copy and verify payloads while their old addresses remain valid. A moved shared attribute requires updating every referencing inode. A moved pointer block requires updating its parent.
3. For an inode in a removed group, allocate a new ordinary number, copy the complete inode, and translate all directory references including dot entries. Account for exported handle invalidation. A conservative implementation may explicitly refuse such moves.
4. Rebuild maps, descriptor replicas and any surviving reservations. Set out-of-range bitmap tails to one and reconcile counters. Persist the smaller geometry, flush and run an independent check before reducing the device.

Defragmentation uses the same copy, verify, switch and release sequence while leaving geometry unchanged. Preserve holes, file length, metadata, object identity and every hard link. Merging adjacent physical runs is legal only when logical positions are also adjacent. A cancelled move must clearly identify whether a switch was committed.

## 36 Checking a volume in five passes

Run a structural check against a stable byte image. Separate analysis from repair. Produce an evidence record for each problem with its byte address, observed value, expected invariant and candidate owners. Retain unrecognised structures intact. A mutable live volume can change between passes and create apparent contradictions.

### Pass 1, inodes and blocks

Check geometry and reserve the static metadata first. Walk inode tables independently of the inode bitmap. Classify free, deleted, reserved, live and ambiguous records using number, type, links, deletion time and references. Track a candidate live set, directory list, block owner map, attribute owner counts and indirect-page visited set. Walk the complete mapping trees including indirect metadata. Do not follow a special object's inline bytes as addresses. Record out-of-range references, cycles, unexpected overlaps and allocations beyond EOF. Verify sector charges with the exceptions from Chapter 34.

When two ordinary owners claim a block, perform the additional work of passes 1B through 1D. Locate every participating inode and available pathname. Separate valid sharing from conflicting claims. An explicit operator decision may allow cloning a block to preserve both owners. A conservative automatic repair must stop at ambiguity.

### Pass 2, directory structure

For each known directory walk every record with the Chapter 13 bounds checks. Check dot entries, inode ranges, active names, duplicate names, links to missing objects and type hints. Record a directed graph of reachable names, candidate parents and observed reference counts. A directory index can be regenerated only if its leaf names are independently recoverable.

### Pass 3, connectivity

Start at root. Follow ordinary child-directory names, recording parentage without treating dot entries as forward edges. Detect cycles and directories with multiple parents. Reconnect a detached intact tree by its root once, then repair its dot-dot link. Rewalking after each graph-changing phase prevents reconnecting every descendant independently.

### Pass 4, references

Compare actual incoming names, including the two dot conventions, against each inode's link count. Reconcile unreferenced objects according to liveness and recovery policy. Recompute counts after a reconnection. Never apply an offline orphan rule to a still-open unlinked object on a live mount.

### Pass 5, maps and totals

Regenerate both allocation maps with padding. Compare them bit by bit to the stored maps, then recompute free blocks, free inodes and used directories in each group and the superblock. Recheck every changed structure. Only after the full check succeeds may maintenance counters and eligible state be updated. The archive contains the pass implementations in [e2fsck](../reference/e2fsprogs-1.41.12/e2fsck).

## 37 Recovery decisions and alternate roots

A superblock describes the recording geometry, not every change since its last write. An active superblock can have better counters than a backup. A valid-looking backup can belong to an earlier format on the same media. Require independent evidence before reconstructing either.

### Recover a missing primary

1. Work from a stable copy. If partial fields survive, enumerate plausible B, F and G values within device bounds. For each candidate backup group calculate first(g) times B. A search for 53 ef alone is insufficient.
2. At each candidate require magic at +56, plausible revision, supported geometry, a consistent group index where present, and consistent T, J, W and UUID across surviving copies. Original volumes lack a UUID. Use extra structural evidence for them.
3. Locate the descriptor pages according to the candidate's own layout. Validate all bitmap and table spans, including groups without superblocks. Check inode 2, its mapped directory, dot semantics and sample independent file mappings.
4. Choose a source explicitly. Read without rewriting. Rebuild the primary's group number as zero, restore the correct primary descriptors and recompute current maps and counters from evidence. Preserve boot bytes and retain an unclean state throughout.
5. Flush, reopen through the primary, check all five passes and compare critical file contents. Regenerate affected copies under an explicit policy.

For B = 1024 and G = 8192 the first backup is block 8193 at byte 8389632. A utility taking filesystem blocks receives 8193. A Linux sb argument also happens to receive 8193 here. At 4 KiB those two numbers differ by a factor of four.

### Repair decisions

| Evidence | Action with sufficient independent evidence |
| --- | --- |
| One valid owner, allocation bit clear | Restore the bit and recount |
| Correct graph, wrong link count | Replace count with observed references |
| Wrong file type hint | Copy the authoritative inode type |
| Child has one proved parent | Repair dot-dot and recompute counts |
| Live unlinked file on an offline volume | Reconnect under a unique lost+found name |
| Stale aggregate counters | Recompute from validated maps |
| Invalid record length hiding names | Preserve bytes and stop speculative parsing |
| Conflicting ordinary block owners | Stop automatic repair and identify all owners |

An offline reconnection policy can use # followed by the inode number, with a collision-safe suffix. Ensure lost+found itself is a valid reachable directory. A repeated successful repair should discover no further changes. An unsuccessful repair must leave original evidence available.

## 38 Historical profile, March 1993

Linux 0.99.7 contains EXT2 0.2c dated 6 March 1993. It is an early surviving implementation, later than the January introduction. The original [header](../reference/linux-0.99.7/include/linux/ext2_fs.h), [mount code](../reference/linux-0.99.7/fs/ext2/inode.c), [directory reader](../reference/linux-0.99.7/fs/ext2/dir.c) and [name operations](../reference/linux-0.99.7/fs/ext2/namei.c) are stored beside this book. These files establish the early layout without assuming later fields existed.

| Location | March 1993 interpretation | Mature interpretation |
| --- | --- | --- |
| Super +52 | Four padding bytes | Two mount-count fields |
| Super +56 | Magic 0xef53 | Same signature |
| Super +58 | Valid flag | Valid and error bits |
| Super +60 onwards | Reserved | Errors, checks, revision and extensions |
| Inode +100 | i_version | i_generation |
| Inode +108 | i_dir_acl | Also high regular-file length |
| Inode +112 | Two-byte fragment address | Four-byte fragment address |
| Inode +114, +115 | Fragment number and size | Upper bytes of fragment address |
| Inode +116 to +127 | Three reserved words | Later OS-specific tail |
| Directory +6 | Two-byte name length | Can split into length and type |

### A declaration larger than a block

The original compiler model has four-byte unsigned long and two-byte unsigned short. The 60-byte superblock prefix plus the declared 243 reserved words totals 1032 bytes. Yet the driver reads block 1 with BLOCK_SIZE and copies exactly one 1024-byte buffer. Writing sizeof(struct ext2_super_block) would overwrite eight bytes of the descriptor table. The E01 test compiles the header with the i386 data model and extracts exactly the on-disk portion.

The 0.2c mount clears s_valid and records mount time on a writable mount. The later mount counter cannot be required of this version. Its descriptor is 32 bytes. Its superblock write path copies the superblock and descriptors throughout the groups. Its symlink code already distinguishes inline text from mapped text by block count.

### Earlier magic 0xef51

The pre-0.2b descriptor is 16 bytes, with the first three block addresses and the two free counts. The historical conversion copies these fields to the expanded stride and changes the magic. The old code restricts conversion to at most 262144 blocks. Recognition and conversion are distinct operations. The present provider is tested for refusal without modification of this earlier encoding. E01 is a compiler-layout and media test. It does not boot a 1993 kernel.

## 39 Worked audit of the 8 MiB volume

Start with the Chapter 31 specimen. Analyse each edit on a fresh copy. Offsets are absolute decimal bytes. The expected result is derived from the other structures. It does not depend on a particular checker's message text.

| Edit | Evidence and expected diagnosis |
| --- | --- |
| 3074 from 3f to 1f | Bit 21 cleared. Inode 11 still owns block 22 |
| 4097 from 07 to 03 | Inode 11 appears free despite the hello entry |
| 6426 from 01 to 05 | Five recorded links and only one live reference |
| 6428 from 02 to 00 | Zero sectors reported for one mapped 1 KiB block |
| 6440 from 16 to 15 hex | File points to root's block 21, an ownership conflict |
| 6440 to 03 hex | File points into the block allocation bitmap |
| 21532 and 21533 to zero | Third directory length becomes zero |
| 21528 through 21531 to zero | Inode 11 loses its only name |
| 1036 from e9 to e8 hex | One fewer free block reported globally |

### Reconstruct a damaged but unique owner

At 6440 decode the first data pointer as 22. Validate its range and the lack of any other owner. The block is in group zero, with bit number 22 - 1 = 21. The relevant byte is 3072 + floor(21 / 8) = 3074 and mask is 0x20. Restoring 0x1f OR 0x20 yields 0x3f. The free count on the undamaged volume is 8169, encoded e9 1f 00 00. If that total never changed, restoring the bit alone already reconciles it.

### Why a conflicting claim is different

If inode 11 instead points to block 21, both the directory and the file claim it. Block 22 still contains ext2! and its bit might still be set, but unused bytes do not prove prior ownership. A checker must not silently redirect the file just because that interpretation is plausible. Retain the observed graph, prevent allocation over it and return a diagnostic carrying both object numbers and the physical block.

### Regression requirements

Check the original bytes before and after rejected operations, including the boot prefix. For a successful repair, close and reopen on a new session. Compare surviving file contents, rerun all counts and check a second repair reports no work. Simulate a failed flush during repair and ensure the original evidence survives or a persistent recovery error is returned.

## 40 Implementation sequence and contracts

Start with input and output functions that accept explicit offsets and lengths. Provide a read-only mode, a flush with stated guarantees, a source of time and, if creating UUIDs, a suitable random source. Bound memory use independently of a volume's declared size. The following stages are independently testable.

| Stage | Deliverable | Exit condition |
| --- | --- | --- |
| 1 | Bounded little-endian codec | Parse the early specimen without native casts |
| 2 | Geometry and features | Locate every descriptor, including group 32 |
| 3 | Inodes and maps | Reproduce tables and valid zero-bit totals |
| 4 | Mappings and file reads | Recover actual bytes, holes and all indirect paths |
| 5 | Directory and path reader | Enumerate records, resolve links and reject malformed spans |
| 6 | Read-only checker | Classify special owners, duplicates and unreachable trees |
| 7 | Formatter | Independently open new volumes with both revisions |
| 8 | Allocator and writes | Pass exhaustion, zero-fill, truncation and maximum-length checks |
| 9 | Namespace mutation | Preserve references across rename and last unlink |
| 10 | Metadata and policy | Demonstrate flags, generation, IDs, ACL and xattr visibility |
| 11 | Mount and sync | Observe transitions on media at each lifecycle stage |
| 12 | Recovery and resizing | Recheck after interrupted operations and group changes |

### Interface design

Represent a missing block, EOF, an unreadable block and a corrupt pointer as different results. Use bounded structures for component names and raw attributes. Keep a volume generation for host handles separate from i_generation. Implement a directory iterator that can stop after any record. Make allocation and freeing the only functions allowed to change allocation counters. Require every mutating path to describe its intended changes and error cleanup.

### Invariants worth checking after every operation

The logical sizes, mapping depths and sector charges agree. A reference never names a freed object. A zero bitmap bit has no current owner. Reserved space and bad blocks are accounted for exactly once. Directory records exactly tile their chunks. A reachable directory has one parent except for root. The last link does not invalidate an open stream. Reopening on another implementation yields the same names, contents and representable metadata.

No test should obtain its expected record layouts from the implementation it is evaluating. A compiler emitting 1993 structures, a manual byte assembler, a native guest and independent tools catch different classes of mistakes.

## 41 Reproducible laboratory

All commands here run from the repository root. Build and offline verification use the checked-out source. The provider build uses the compiler toolchain and shell. The hosted test runner uses C++20 standard-library facilities and the system dynamic loader. Historical observations and independent tools are extra test environments. None becomes a shared-library dependency of EXT2.so.

```sh
make
make reference
make build/ext2-spec
build/ext2-spec --list
build/ext2-spec build/EXT2.so F05
make early
make check
make test
```

The check and test targets both run all 34 registered cases. A mismatch or missing operation makes either command fail. Run one target for routine verification. The early test uses GCC's i386 object mode and objcopy, with no 32-bit runtime needed. The source archive can be verified separately with `sha256sum -c reference/SOURCES.sha256`.

### Independent media

```sh
make exchange
make wide-defaults
lab=$(mktemp -d)
build/ext2-spec build/EXT2.so image hand "$lab/example.img" 0 0
od -An -tx1 -j1080 -N4 "$lab/example.img"
debugfs -R 'cat /hello' "$lab/example.img"
e2fsck -fn "$lab/example.img"
```

The image hand parameters are revision and block-size exponent. The image commands require new destinations. The independent scripts use e2fsprogs in temporary directories. The expected bytes at 1080 are 53 ef 01 00. The expected file output is ext2! followed by a line feed.

### Native guest

`make linux` uses an x86-64 QEMU software-emulation guest, cpio, gzip, GCC, dpkg-deb, e2fsprogs and the ten historical Debian packages listed with SHA-256 in [squeeze.lock](../tests/linux/squeeze.lock). With an existing local package cache run `SQUEEZE_CACHE=/absolute/cache make linux`. Use the archive basenames from column two. Without a cache this optional test downloads the pinned packages. The source reference is readable entirely offline. It does not include a virtual machine or those binary packages.

The guest boots its own EXT2 module, creates five volumes and modifies five made by the provider. The provider reads and updates all ten. The guest checks Orlov, oldalloc and both statfs policies. The second boot verifies the changed generation on disk f and repairs a deliberate free-count error on disk e. No physical disks or guest network are involved.

## 42 Tests and evidence boundaries

Each suite case has a stable identifier and a primary source. The initial letter groups related assertions. The [registry](../tests/suite.cpp) is the executable list. The host adapter has no access to private provider code.

| Cases | Independent behaviour being checked |
| --- | --- |
| E01 | 1993 i386 compiler layout, read and rewrite, older signature refusal |
| F01, F02 | Manual images, revision and size matrix, descriptor counts |
| F03, F04 | Backups, descriptor growth, feature and geometry admission |
| F05, F06 | Direct through triple-indirect, holes, size bounds and promotion |
| F07 | Reformat FAT32, retain boot code and withhold publication on mismatch |
| N01, N05 | Names, parents, link counts and 512-entry directory stream |
| N02, N03 | Short and long links, devices, FIFO and socket |
| N04 | Open lifetime through unlink and same-name recreation |
| M01, M02 | Ownership, inheritance, time range and access-time policy |
| M03, M06 | Flag inheritance, visible mask, ctime and protected operations |
| M04, M05 | Attribute sharing, ACL inheritance, masks and mode equivalence |
| R01 to R03 | Repairs, ambiguity refusal, secondary superblock restoration |
| A01 to A03 | Reserved space, Orlov, oldalloc, TOPDIR, debt and fallback |
| S01, S05 | Writable mount history, count wrap and rollback |
| S02 | Discover attribute names without knowing them beforehand |
| S03, S04 | Generation controls and reservation goal changes |
| S06 | statfs, bsddf, minixdf and mount-only reserve overrides |
| P01 to P04 | Host relocation, trim, faults, cancellation, sector sizes and GPT |

### Distinguishing claims

A byte mismatch fails the test. The guest executes real system calls. The module runner uses the published C interface and checks its output against the disk. A provider without the required binding receives UNBOUND and a nonzero exit status.

The P cases are host engineering requirements. They do not turn partition planning, trim, cancellation or relocation into mandatory original Linux EXT2 features. Likewise explicit revision promotion, refusal to guess ownership, and rollback after a host error are project policies. Use the Linux sources for the original behaviours and the independent checker for disk structure.

The suite intentionally does not certify concurrency across all schedulers, complete VFS policy enforcement, every hardware flush implementation, every kernel configuration, or every platform page size. Register a new case when a valid image or observable operation reveals a missing rule. Keep the failing image recipe independent of the proposed fix.

## 43 Reading a qualification result

### Discovering the controls

Load the single Common V2 export, obtain the API pointer and include [ext2_native.h](../include/ext2_native.h). The helper checks the format, group length, ordinary callbacks, EXT2 tag and extension version before returning the longer metadata record. A null result means this module lacks the extension. A standard consumer uses the original prefix unchanged.

```c
const IfsExt2NativeV2 *ops = ifs_ext2_native_v2(api);
if (!ops) return IFS_FS_UNSUPPORTED;
uint32_t need = 0;
int rc = ops->list_xattr(volume, path, NULL, 0, &need);
```

On success allocate need bytes, call again and split at each NUL, including the final one. NO_SPACE leaves the short buffer intact and returns the new requirement. Retry sizing if another call changed the inode. Unknown indexes have no public name. The user and ACL namespaces follow mount policy. Trusted names require administrative visibility. Security labels remain opaque.

### State, units and lifetime

| Operation | Value and independent check |
| --- | --- |
| Writable mount | A clean disk shows valid bits 1, 0, 0, 1 around mount, sync and close. Count 5 becomes 6. |
| get_flags, set_flags | Apply the chapter 22 masks. Keep structural flags. Only the administrative identity can change immutable and append protection. |
| get_generation, set_generation | Inode +100, unsigned 32 bits. Linux writes 0x13579bdf. On the return trip Linux reads 0x2468ace0. |
| get_reservation, set_reservation | In-memory goal in blocks. Requests 32, 8192, 0 read as 32, 1027, 0. Remount loses the goal. |
| statfs | Block and inode counts as in chapter 27. Common V2 volume sizes stay in bytes. |

All option names below use the IFS_EXT2_ prefix. In [ext2_format.h](../include/ext2_format.h), pass IfsExt2MountOptions for ordinary policy. OLDALLOC selects the older directory policy. MINIX_DF selects raw block totals. DISK_DEFAULTS reads the ACL and user-xattr defaults from the dynamic superblock. Use IfsExt2LinuxMountOptions with RESUID or RESGID for individual session overrides. Supply the complete record size. No mount option changes the on-disk reserved identities.

### Independent checks

For 8, 16, 32 and 64 KiB blocks, run all three profiles with G = 8192 and again at the default. The earlier G = 65536 failed all twelve default checks. G = 65528 passes all twelve. These cases exceed the guest page size. During fault tests compare against a separately mounted copy. A failed operation must restore that live image, including its dirty state. Snapshots at flush boundaries probe only the observed persistence points.

## 44 Reference register and terminology

### Sources preserved in this checkout

| Local directory | Contents and use |
| --- | --- |
| reference/linux-0.99.7 | EXT2 0.2c implementation and three original headers |
| reference/linux-2.6.32 | Native EXT2 driver, selected headers and original documentation |
| reference/e2fsprogs-1.41.12 | Selected formatter, library, checker, resizer and manual sources |

The [register](../reference/README.md) identifies the exact commits, licences and scope. The [manifest](../reference/SOURCES.sha256) covers individual archived files. These preserved source excerpts and complete EXT2 driver directories are reading material and independent evidence. They are not a complete kernel or utility build tree.

### Source lookup

For old conversion and valid flags consult the early fs/ext2/inode.c. For the mature mount path use super.c, for masking and controls ioctl.c and include/linux/ext2_fs.h. Follow ialloc.c and balloc.c for placement, inode.c for indirect trees, dir.c for chunks, namei.c for mutations, symlink.c for link reads and file.c for file operations. Attribute details are in xattr.c, xattr.h and the namespace-specific files. ACL decoding is in acl.c and acl.h.

For creation read misc/mke2fs.c, initialize.c, alloc_tables.c, newdir.c and rw_bitmaps.c. For special reservations inspect bb_inode.c and res_gdt.c. Reproduce directory indexes with dirhash.c and e2fsck/rehash.c. For recovery start at e2fsck/super.c then pass1.c, pass1b.c and pass2.c through pass5.c. For transformations consult resize/resize2fs.c. The two manual templates under misc describe period tool options.

### Glossary

| Term | Meaning in this book |
| --- | --- |
| ABI | Calling convention and binary request structures |
| Block | Filesystem allocation and mapping unit of B bytes |
| Chunk | Directory record region of one filesystem block |
| EA | Extended attribute, a named byte value |
| GDT | Group descriptor table |
| Group | Contiguous region with local bitmaps and an inode table |
| HTree | Hash-indexed directory compatible with linear record scans |
| Inode | Numbered record identifying an object independently of names |
| Leaf | Final data reference, or final name-bearing index block |
| Sector | Device transfer unit or fixed 512-byte accounting unit, as stated |
| VFS | Kernel layer common to filesystem implementations |

## 45 Subject index

Numbers refer to chapters. The PDF contents and outline jump directly to the named chapters. The Markdown edition can be searched by field name, operation, diagnostic or stable test identifier.

| Subject | Chapters | Subject | Chapters |
| --- | --- | --- | --- |
| Access control | 18, 21, 22 | Allocation maps | 06, 08, 27 |
| Alternate superblock | 07, 24, 37 | Attribute block | 19, 20 |
| Bad blocks | 10, 34, 36 | Bitmap padding | 08, 31 |
| Block addressing | 02, 11 | Boot loader | 10, 34 |
| Byte order | 02, 03, 09 | Case sensitivity | 13, 14 |
| Check intervals | 03, 25 | Checking passes | 36, 37, 39 |
| Clean state | 25, 30, 38 | Common V2 | 01, 40, 42, 43 |
| Counters | 03, 06, 27 | Credentials | 18, 21, 24 |
| Default ACL | 21 | Defragmentation | 35 |
| Device numbers | 10 | Directory hashing | 15, 16, 17 |
| Directory records | 13, 14, 32 | Dirty state | 25, 30 |
| Error policy | 24, 25, 37 | Extended attributes | 19, 20, 21 |
| Feature bits | 04, 05 | File size | 09, 11, 12 |
| File type | 10, 13 | Flags | 22, 23 |
| Formatting | 31, 32, 33 | Fragments | 03, 09, 38 |
| Generation | 09, 23 | Geometry | 02, 06, 33 |
| Group descriptors | 06, 07 | Hard links | 14, 28 |
| Historical layouts | 01, 38 | Holes | 11, 12 |
| Indirect pointers | 11, 12, 34 | Inode lifetime | 09, 28 |
| ioctl | 22, 23 | Label and UUID | 04, 33 |
| Large files | 11, 12 | Link counts | 14, 28, 36 |
| Locking | 28, 29 | lost+found | 33, 36, 37 |
| META_BG | 07, 35 | Mount options | 24, 25 |
| Orlov allocation | 26 | Path traversal | 13, 14 |
| Power failure | 30, 36, 43 | Quota boundaries | 27, 29 |
| Recovery | 36, 37, 39 | Rename | 28, 30 |
| Reservation windows | 23, 27 | Reserved GDT | 34, 35 |
| Resizing | 34, 35 | Sector accounting | 09, 11, 12 |
| Sparse superblocks | 07 | Symbolic links | 12, 14 |
| Test execution | 41, 42, 43 | Timestamps | 18, 25 |
| Truncation | 12, 29 | Wide blocks | 13, 33, 43 |
