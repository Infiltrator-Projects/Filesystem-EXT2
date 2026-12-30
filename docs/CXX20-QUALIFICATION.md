# EXT2 C++20 implementation and qualification

> Historical record. The former tests are pinned to the previous tree. For current behaviour see the [Linux conformance laboratory](../tests/README.md) and [offline handbook](EXT2-TECHNICAL-REFERENCE.md).

This record describes the historical 1.0.33 release. The [native compatibility record](NATIVE-COMPATIBILITY.md) covers subsequent changes to dependency isolation, recovery, metadata and resizing.

30 December 2026 · EXT2 1.0.33 · Qualified on `rewrite/ext2-cxx20`

The comparison baseline is [main at 965cddd9](https://github.com/Infiltrator-Projects/Filesystem-EXT2/tree/965cddd9a22ffb22b05b087a7d513674432fc68d), version 1.0.32. The [qualified C++20 source](https://github.com/Infiltrator-Projects/Filesystem-EXT2/tree/c5bb9fe458938cfcf3ac94471ce263a4e449103c) was promoted for release 1.0.33. The [final rewrite run](https://github.com/Infiltrator-Projects/Filesystem-EXT2/actions/runs/52683788297) passed all 12 tests, both Linux exchanges and the hosted sanitizers. The target is the [repository's Linux 2.6.32 EXT2 reference](EXT2-TECHNICAL-REFERENCE.md), covering Linux revision 0 and dynamic revision 1.

## What changed

The production target compiles [provider.cpp](../cpp20/provider.cpp) and the existing freestanding byte primitives. The engine is C++20 without exceptions, RTTI, dynamic initialisers or an imported C++ runtime. The exported Common V2 ABI, host I/O helpers, existing GPT writer and digest implementation remain in use. The old C filesystem engine supplies historical test fixtures only. Neither a kernel mount nor an external filesystem utility performs provider operations.

| Area | Implementation |
| --- | --- |
| Disk layout | Explicit little-endian fields, checked block-group geometry, legacy and FILETYPE directory records, descriptor copies, sparse superblocks, reserved GDT and META_BG addressing |
| Files | Twelve direct pointers and all three indirect levels, sparse reads, writes across holes, pruning, zeroed tails, sector accounting, large-file limits |
| Namespace | Directory cursors, hard links, short and block-backed symlinks, cross-directory rename, cycle prevention, delayed reclamation after unlink with open file handles |
| Indexed directories | Legacy, half-MD4 and TEA hash families, hash intervals, collision continuation, exact name matching and index validation. Mutation clears the optional index flag, as in the [reference EXT2 directory writer](https://github.com/torvalds/linux/blob/v2.6.32/fs/ext2/dir.c). |
| Metadata | UID and GID high halves, mode and three EXT2 times, device numbers, FIFOs, sockets, shared external attributes, ingestion of inode-tail attributes, ACL validation, inheritance and chmod |
| Maintenance | Allocation and extent queries, trim on discard-capable hosts, check, scrub, conservative repair, resizing with fixed descriptor placement, native formatting and file relocation |

`format` variant 2 preserves the existing application default of 4096-byte blocks and 256-byte inodes. Explicit variant 0 uses 1024-byte blocks, 128-byte inodes and no dynamic-revision fields. [IfsExt2FormatOptions](../include/ext2_format.h) can be supplied through the host options for `ext2`. The planner and formatter share the layout calculation. A short final group is accommodated by redistributing the group sizes in multiples of eight blocks.

## Comparison with main

[Recorded comparison and independent checks](https://github.com/Infiltrator-Projects/Filesystem-EXT2/actions/runs/52682357677) at [f14f260b](https://github.com/Infiltrator-Projects/Filesystem-EXT2/tree/f14f260bbe05136b36caeb15dc0079b3d6c97008). The [branch workflow](https://github.com/Infiltrator-Projects/Filesystem-EXT2/actions/workflows/ext2-cxx20.yml?query=branch%3Arewrite%2Fext2-cxx20) repeats the comparison on each new commit, including the later changes to bound relocation memory. Each run identifies its exact source commit. Both builds use the same Common headers. The workflow checks the loaded module path before running the same [comparison executable](https://github.com/Infiltrator-Projects/Filesystem-EXT2/blob/d1224697753c5d272434c5bd4cbee6fbe7d84b80/tests/compare.c) twice. Observation mode records baseline failures without stopping the run. The rewrite must meet every expectation.

| Experiment | Pinned main | C++20 |
| --- | --- | --- |
| Replacing rename or unlink with a reported flush failure | 6 of 12 positions per operation and sector size left a zero-length destination | 0 of 8 per operation and sector size. Original bytes preserved. |
| 128 KiB handle write with a reported flush failure | 6 of 12 positions per sector size retained 64 KiB while reporting zero | 0 of 8 per sector size retained a partial write |
| Stop the process immediately after each successful rename or unlink barrier | 8 of 48 stops exposed a clean volume with an empty destination | 0 of 32. Each intermediate state refused read-only mount. Final states contained the completed operation. |
| Unmount with an open file | BUSY, stale mount, failed close, two outstanding allocations | BUSY, valid mount, successful close and retry, zero outstanding allocations |
| Short link with an external attribute | Readlink returned corruption | Exact target recovered after remount |
| Oversized truncate | Accepted an unaddressable file | Rejected and original size retained |
| Volume sizes from 32,768 to 32,839 blocks | 69 of 72 planning and formatting disagreements for each sector size | 0 of 72 for each sector size |
| Enumerate 512 distinct 120-byte names on a 4096-byte sector host | 16,195 read callbacks | 3,198 read callbacks |

The test discovers each implementation's actual number of flushes. The 67 failed expectations on main include repeated observations of the same cause. The read count measures host callbacks for one workload. It is not a general throughput benchmark.

## Independent validation

- [Original operating system](https://github.com/Infiltrator-Projects/Filesystem-EXT2/blob/d1224697753c5d272434c5bd4cbee6fbe7d84b80/tests/historical.sh) runs Debian Squeeze Linux 2.6.32-5-amd64 with its own EXT2 module and e2fsprogs 1.41.12 in QEMU TCG. The test checks downloaded package digests against the Debian archive index. The guest has no network or host disks. Six disposable images cover both provider and guest creation at 1, 2 and 4 KiB. The 1 KiB pair uses revision 0. The other pairs use revision 1. On the first boot Linux also creates the recovery directory expected by its checker on the initially empty provider root.
- The guest writes files, moves a hard link into a directory, creates a symbolic link, syncs, unmounts, checks and remounts. The C++20 provider opens each returned image, writes through a hard link and adds another file and links. A second guest boot checks these changes and writes a confirmation that host debugfs verifies. One disposable guest-created image has a free-block counter deliberately changed between boots. The period checker must repair it and then pass a read-only check.
- [Modern Linux and BOOT](https://github.com/Infiltrator-Projects/Filesystem-EXT2/blob/d1224697753c5d272434c5bd4cbee6fbe7d84b80/tests/sparse-exchange.sh) exercise both image origins, two inode densities and 512-byte and 4096-byte host sectors. A damaged reserved allocation bit must block modification without changing a byte.
- [Variant tests](https://github.com/Infiltrator-Projects/Filesystem-EXT2/blob/d1224697753c5d272434c5bd4cbee6fbe7d84b80/tests/variants.sh) cross-check nine driver-formatted geometries and twelve mke2fs geometries with e2fsck and debugfs. Three further indexed directories have 1,300 long names, an interior level and independently checked hash identifiers. An additional 36-group image spans two descriptor blocks. It exhausts ordinary inodes, checks trim accounting, refuses to shrink over live data and cycles through a shrink and grow after the tail is empty. Each driver geometry also exercises the final addressable file byte and the first invalid offset. The [operation harness](https://github.com/Infiltrator-Projects/Filesystem-EXT2/blob/d1224697753c5d272434c5bd4cbee6fbe7d84b80/tests/variants.c) covers sparse triple-indirect writes, resizing, symlinks, hard links, special objects, attributes, ACLs, labels and delayed unlink.
- [Fault injection](https://github.com/Infiltrator-Projects/Filesystem-EXT2/blob/d1224697753c5d272434c5bd4cbee6fbe7d84b80/tests/faults.c) interrupts every observed host read, write, allocation and flush during a write crossing the direct-pointer boundary. Write errors transfer half a sector first. All 413 single failures require exact restoration of the entire image. Separate tests cover cancellation, persistent flush failure and interrupted relocation. [Hosted sanitizers](https://github.com/Infiltrator-Projects/Filesystem-EXT2/blob/d1224697753c5d272434c5bd4cbee6fbe7d84b80/tests/sanitizers.sh) exercise address, leak and undefined-behaviour checks. The freestanding production binary has a separate ELF import and export audit.

## Operational limits

- EXT2 has no native journal. A returned I/O error lets the driver attempt rollback. Sudden loss of power does not. The stop tests cover durable callback boundaries, not arbitrary drive-cache behaviour or every possible torn multi-sector write.
- An exclusive first write uses an ownership scan. Its memory depends on the volume, inode population, directories and metadata. Ordinary writes retain original and replacement blocks for the request. A host memory failure aborts the operation. Relocation instead commits at most 256 KiB of file data per batch. A later failure reports completed bytes and requires a new plan. Policy 10 leaves an additional 10% gap after each relocated file.
- Automatic recovery is deliberately narrow. It reconciles unambiguous allocation and summary disagreements on supported conventional layouts. Unreachable inodes, duplicate owners, missing ownership, damaged trees and dirty sparse or reserved-descriptor layouts require independent checking. A last open handle can keep an unlinked inode live. Its volume stays marked unclean until final reclamation.
- Online resizing keeps descriptor placement fixed and requires an unused tail for shrinking. Moving descriptor tables and resizing META_BG or reserved-GDT media are outside this operation. The provider supports Linux creator semantics for writes. It rejects journalled formats, extents, 64-bit layouts and bigalloc.
- The historical matrix covers the reference x86-64 system. Other creator operating systems, larger-page architectures, maximum-capacity media, physical power interruption and full InfiltratorOS kernel or firmware deployment remain unqualified. Staged installation and an ELF audit are separate from distribution or release approval.

