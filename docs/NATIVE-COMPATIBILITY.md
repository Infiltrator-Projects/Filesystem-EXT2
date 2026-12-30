# EXT2 1.0.34 native compatibility

> Historical record. The former tests are pinned to the previous tree. For current behaviour see the [Linux conformance laboratory](../tests/README.md) and [offline handbook](EXT2-TECHNICAL-REFERENCE.md).

This source follows the [Linux 2.6.32 EXT2 definitions](https://github.com/torvalds/linux/blob/v2.6.32/include/linux/ext2_fs.h), [driver](https://github.com/torvalds/linux/tree/v2.6.32/fs/ext2) and [e2fsprogs 1.41.12](https://github.com/tytso/e2fsprogs/tree/v1.41.12). The implementation targets Linux revision 0 and dynamic revision 1. The [1.0.33 record](CXX20-QUALIFICATION.md) describes the earlier release.

[Historical qualification of the driver at 0e578e72](https://github.com/Infiltrator-Projects/Filesystem-EXT2/actions/runs/52699095234) passed all 14 CTest tests, the ten-disk Linux exchange, both firmware sector sizes, independent media checks, the behavioural comparison and hosted sanitizers. Both build profiles and the CPU-native package were built offline. The [branch workflow](https://github.com/Infiltrator-Projects/Filesystem-EXT2/actions/workflows/ext2-cxx20.yml?query=branch%3Arewrite%2Fext2-native-completion) identifies each exact source revision. The [release workflow](https://github.com/Infiltrator-Projects/Filesystem-EXT2/actions/workflows/native-release.yml) verifies the package and published downloads.

## Building and verifying

From the root of the source tree on amd64 Linux, run any of the following commands independently. The first two build the same portable profile.

```sh
make
bash standalone/build.sh --output build/EXT2.so
bash standalone/build.sh --profile aggressive --output build/native/EXT2.so
```

The freestanding build uses GCC with C++20 and C11 support, the compiler's freestanding headers, GNU binutils, Bash and ordinary shell utilities. Make is optional with the direct command. The command uses `-nostdinc` with the compiler include directory and links with `-nostdlib`. The module contains the C++20 engine and local byte primitives. No external library, sibling checkout, SDK download or package installation is involved.

The [local interface header](../include/infiltratr/filesystem_module_v2.h) is the [pinned Common V2 header](https://github.com/Infiltrator-Projects/Libraries/blob/2ae380271b60df3b68f12fec36ec495ef4c0abb9/include/infiltratr/filesystem_module_v2.h). Its SHA-256 is recorded in [PROVIDER.sha256](PROVIDER.sha256). Common V2 supplies the calling convention and host services. Storage, allocation, timing, entropy and flushes come through the host callbacks as applicable. No filesystem algorithm is delegated to the host.

[Offline qualification](https://github.com/Infiltrator-Projects/Filesystem-EXT2/blob/d1224697753c5d272434c5bd4cbee6fbe7d84b80/tests/offline.sh) copies an allowlist to an empty directory without Git metadata and builds both profiles inside a network namespace with no external connectivity. The [ELF check](https://github.com/Infiltrator-Projects/Filesystem-EXT2/blob/d1224697753c5d272434c5bd4cbee6fbe7d84b80/tests/check-single-driver.sh) requires zero dynamic imports, zero shared library requirements and a single export named `infiltrator_filesystem_api_v2`.

Debian packaging uses `dpkg-deb` and the manual generator. Both profiles are checked for empty dependency fields. The small source-first RUN accepts a local source tree with matching manifests. Without a local tree, it obtains the pinned EXT2 revision from GitHub. To build the package offline, pass the source tree first and give an absolute output directory.

```sh
bash dist/*.run --source "$PWD" --build-only --output "$PWD/build/packages"
```

`make test` uses CMake and CTest for the regression harness. The full workflow separately uses external tools including e2fsprogs, Python, QEMU, OVMF, Linux, BOOT and signing utilities. Those tools create independent media, check results and run guests. They are absent from the installed driver.

## Native behaviour

| Area | Behaviour |
| --- | --- |
| Format | Variant 0 selects 1 KiB blocks, revision 0 and 128-byte inodes. Variant 2 retains the InfiltratorOS default of 4 KiB blocks, revision 1 and 256-byte inodes. Explicit layout options select block and inode sizes, group widths, sparse copies, FILETYPE, EA and large file features, directory indexing, reserved blocks and identities, a resize inode or META_BG. |
| Files | Direct and single, double and triple indirect pointers, sparse subtrees, zeroed tails, pruning, sector accounting, hard links and delayed unlink. The first qualifying write sets LARGE_FILE on dynamic media. Revision 0 stays at its native limit unless an upgrade was explicitly enabled. Feature changes propagate to backup superblocks. |
| Namespace | Classic and FILETYPE records, case-sensitive names, relative and absolute symlinks, inline and block targets, directory moves, special files and device numbers. Indexed lookup validates legacy, half-MD4 and TEA trees. Like the [reference directory writer](https://github.com/torvalds/linux/blob/v2.6.32/fs/ext2/dir.c), modification clears the optional index flag and keeps the directory readable by a linear scan. |
| Ownership | Full owner and group halves, legacy 16-bit IDs, setgid and BSD group inheritance, creation masks and reserved-space ownership. Native flags follow [Linux inode creation](https://github.com/torvalds/linux/blob/v2.6.32/fs/ext2/ialloc.c) and type masks. Immutable and append-only protections apply to namespace and data changes. |
| Metadata | Signed second-resolution access, modification and change times. Relative access-time updates are the default when a writable host supplies a clock. POSIX access and default ACLs, mode equivalence, inheritance, shared external EA blocks, copy on write, and preservation of existing inode-tail attributes. |
| Reserved data | Inode 1 protects listed defective blocks without reading their payloads. Its indirect pages are separately owned, following [e2fsprogs accounting](https://github.com/tytso/e2fsprogs/blob/v1.41.12/lib/ext2fs/bb_inode.c). Reserved inode 5 can own loader data without a name. Inode 7 holds the resize reservations. |
| Maintenance | Allocation maps, file mapping, discard where available, verified bounded relocation, ownership checks, scrub and repair. Resize handles classical descriptor growth, reserved descriptors and META_BG copies. Live data or active handles that prevent a safe shrink cause refusal. |

[EXT2 options](../include/ext2_format.h) are passed as host options for `ext2`. Use the byte size of exactly one of `IfsExt2FormatOptions`, `IfsExt2LayoutOptions` or `IfsExt2MountOptions`. The layout structure contains the original format options. The mount structure supplies the creating UID, GID and umask. Host authorisation remains with the caller.

- `IFS_EXT2_GRPID` and `IFS_EXT2_SYSVGROUPS` select group inheritance. `IFS_EXT2_NO_UID32` selects legacy owner storage. The provider honours the corresponding on-disk default options.
- `IFS_EXT2_NOATIME`, `IFS_EXT2_NODIRATIME` and `IFS_EXT2_STRICTATIME` control time updates. Read-only hosts never write access times.
- `IFS_EXT2_UPGRADE_REV0` permits revision promotion for dynamic-only metadata or large files. The host must request this explicitly.
- A nonzero `superblock_1k` selects a native backup in 1024-byte units, matching Linux `sb=`. Inspecting it read-only does not restore anything. A writable restore requires `IFS_EXT2_RESTORE_PRIMARY`, a valid backup location and an ownership check. Contradictory primary geometry blocks restoration.
- Explicit repair can reconcile unambiguous ownership, bitmaps, summary and sector counts, EA references, link counts, entry types and parent references. It can reconnect intact detached files and subtrees under `/lost+found/#<inode>`. `IFS_EXT2_RECONNECT` enables that step during a dirty mount. Conflicting owners, irrecoverable trees or ambiguous parentage stop repair.

## Verification matrix

| Check | Scope |
| --- | --- |
| [Original guest](https://github.com/Infiltrator-Projects/Filesystem-EXT2/blob/d1224697753c5d272434c5bd4cbee6fbe7d84b80/tests/historical.sh) | Debian Squeeze Linux 2.6.32-5-amd64 with its own EXT2 module and e2fsprogs 1.41.12 under QEMU TCG. Six images cover both origins at 1, 2 and 4 KiB. Four more use reserved descriptor blocks or META_BG. The driver grows both guest-created layouts from 24 to 36 groups before returning them to the reference kernel. Two boots check content in both directions, remounts, links, the same inherited flags on kernel and provider children, and period repair of an injected counter error. |
| [Independent image checks](https://github.com/Infiltrator-Projects/Filesystem-EXT2/blob/d1224697753c5d272434c5bd4cbee6fbe7d84b80/tests/variants.sh) | Nine driver and twelve mke2fs geometries at 1–4 KiB, indexed directories with 1,300 long names per hash family, 36 groups, 285 listed bad blocks, reserved loader data, and 8–64 KiB blocks checked with e2fsck and debugfs. The resize matrix includes both origins and three layouts across a descriptor boundary. |
| [Native policy and repair](https://github.com/Infiltrator-Projects/Filesystem-EXT2/blob/d1224697753c5d272434c5bd4cbee6fbe7d84b80/tests/native.c) | Owner and timestamp boundaries, group inheritance, reversible revision promotion, attribute sharing, orphan reconnection, duplicate-owner refusal, alternate superblock inspection and restore, rollback and remount. |
| [Injected failures](https://github.com/Infiltrator-Projects/Filesystem-EXT2/blob/d1224697753c5d272434c5bd4cbee6fbe7d84b80/tests/faults.c) | 413 allocation, read, write and flush failures across 512-byte and 4096-byte sectors. The harness checks the original bytes, cancellation and recovery from interrupted relocation. [Sanitizers](https://github.com/Infiltrator-Projects/Filesystem-EXT2/blob/d1224697753c5d272434c5bd4cbee6fbe7d84b80/tests/sanitizers.sh) check hosted memory, leaks and undefined behaviour. |
| [Firmware](https://github.com/Infiltrator-Projects/Filesystem-EXT2/blob/d1224697753c5d272434c5bd4cbee6fbe7d84b80/tests/efi-exchange.sh) | BOOT 0.1.729, OVMF Secure Boot with disposable keys, signed Linux and initramfs handoff on 512-byte and 4096-byte sectors. Each test compares all 1 GiB of its EXT2 partition before and after boot. |

The original x86-64 guest covers block sizes up to its 4 KiB page size. The wider-block cases establish image interoperability with the independent utilities. Maximum-capacity physical devices, other creator operating systems, other CPU architectures, real power cuts and deployment in a full InfiltratorOS kernel remain unverified. The provider requires exclusive writable access and durable host flushes. A failed write can be rolled back while the host is available. Sudden power loss can require checking because EXT2 has no native journal.

The first writable ownership scan needs memory proportional to the volume and allocated metadata. Staged writes retain the prior contents until completion. Relocation commits at most 256 KiB of file data per batch. Journalled filesystems, extents, 64-bit block layouts, bigalloc, named streams and snapshots fall outside this EXT2 target.
