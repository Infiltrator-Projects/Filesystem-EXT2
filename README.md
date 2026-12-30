# Filesystem-EXT2

## Mandatory original operating-system compatibility

**Modern implementation; original filesystem behaviour; complete native compatibility.** This is a binding engineering requirement for this provider, not a claim that qualification is already complete.

- The authoritative target is the original on-disk format and the original operating system(s) for each supported historical version and variant. Use original specifications, manuals, reference implementations and observed original-system behaviour; a modern driver or utility is an independent oracle, not a substitute for the original system.
- Media created or modified by the Common V2 provider must be recognised and usable by the original system, and original-system media must be usable by the provider. Verify bidirectional creation, reading, writing, modification, remounting and native checking/repair wherever applicable. For non-file formats, apply the equivalent native lifecycle and semantics.
- Preserve native signatures, structures, allocation rules, metadata, names, limits, feature flags, ordering, recovery semantics and variant boundaries. Implement every applicable original feature; do not invent unsupported features or silently substitute another format. Default to the original-compatible profile; later legitimate native variants must be explicitly selected where necessary.
- Better algorithms, caching, memory management, indexing, allocation and defragmentation are encouraged only when their externally observable behaviour and resulting media remain fully compatible. No private on-disk journals, reserved-field markers, proprietary extensions or modernised format semantics. Do not consume reserved space contrary to original rules.
- The production implementation remains the canonical Common V2 shared object; no kernel VFS/FUSE, external formatter or alternate production engine may substitute for it. External implementations may be used as independent test oracles only.
- Qualification must include original-system interoperability on genuine hardware or an authentic original OS running in emulation/virtualisation, including both media origins, native limits and variants, and applicable native recovery/maintenance. Record OS/version, geometry, exact source revision, operations, evidence and limitations. Modern-tool exchange, internal tests, packaging, and publication are separate evidence; none alone establishes original-system parity. Never weaken tests or report unsupported operations as successful.
- Treat any discovered incompatibility as a defect, even after a stable release. Keep implementation completion, original-system interoperability and release status distinct; explicitly record unverified scope and do not claim full compatibility before it is demonstrated.


## 1. Purpose and format scope

Second extended filesystem, without a native journal. This repository owns the format-specific implementation of `EXT2.so` for InfiltratorOS.

## 2. On-disk architecture and invariants

Superblock and group descriptors locate inode and block allocation bitmaps and inode tables. File data may use direct and indirect block references; validate range and allocation ownership before mutation.

## 3. Common V2 implementation and capabilities

The production target builds one freestanding C++20 implementation of `EXT2.so`. It exports the existing `infiltrator_filesystem_api_v2` C entry point. The Common V2 host supplies bounded sector I/O, memory, durability and optional services. The existing C implementation and platform adapters remain available for comparison and fixture tests. The installed driver does not link them.

The provider implements core operations, file and directory handles, POSIX metadata, hard and symbolic links, special inodes, extended attributes, ACLs, format profiles, volume maintenance, physical allocation queries and relocation. Format variant 2 keeps the existing 4 KiB Linux revision 1 default. Variant 0 selects 1 KiB revision 0. The [format options](include/ext2_format.h) select other native geometries. See the [implementation and test record](docs/CXX20-QUALIFICATION.md) for the tested combinations and limits.

## 4. Integrity, mutation, allocation and recovery

Writable hosts must have exclusive access and durable flushes. The provider checks ownership before its first normal mutation. A rename, unlink or file write stages its complete change before issuing writes. Reported I/O errors trigger restoration of the original blocks. When restoration fails the session rejects further I/O. An abrupt stop can still require native checking. EXT2 has no journal.

Relocation uses a separate plan and bounded batches. Each batch writes and reads back the destination before changing live pointers. Releasing the plan permits ordinary mutation again. The verifier checks the payload, sparse mapping, placement, free space and ownership after the move.

## 5. Build, installation and release

The target installation is `/System/Filesystems/EXT2.so` and `/System/Resources/Documentation/Filesystem-EXT2.pdf`. The project release policy is a portable amd64 DEB and a CPU-native source-first RUN, with GitHub's automatic source archive; do not treat this policy statement as verification of the current installer payload. The release workflow is the authoritative executable build and package specification. Historical adapters and test artifacts are not additional production filesystem authorities.

## 6. Qualification and limitations

[Branch qualification runs](https://github.com/Infiltrator-Projects/Filesystem-EXT2/actions/workflows/ext2-cxx20.yml?query=branch%3Arewrite%2Fext2-cxx20) cover the original Linux 2.6.32 guest, current Linux and BOOT, independent filesystem tools, fault injection, a pinned baseline and hosted sanitizers. The [qualification record](docs/CXX20-QUALIFICATION.md) explains what the results establish. Use disposable images for destructive tests. The [rewrite qualification run](https://github.com/Infiltrator-Projects/Filesystem-EXT2/actions/runs/52683788297) tested the C++20 source before promotion. The release build checks both [provider hashes](docs/PROVIDER.sha256) and [release inputs](docs/RELEASE.sha256) before packaging.

## 7. Technical references and provenance

- [C++20 driver](cpp20/provider.cpp) and [historical C provider](module/ext2_common.c)
- [Native design](native/filesystems/ext2/DESIGN.md)
- [Migration and source history](MIGRATION_STATUS.md)
- [Original-format reference source](docs/EXT2.pdfstreams) and [PDF](docs/EXT2.pdf)
- [Project philosophy](docs/PHILOSOPHY.md)
- [Common ABI](https://github.com/Infiltrator-Projects/Libraries)

The original-format reference and historical migration notes describe different evidence from the current production provider. When descriptions disagree, the current exported descriptor, implementation, executable tests and exact-revision release evidence take precedence.

The [engineering reference](docs/EXT2-TECHNICAL-REFERENCE.md) adds field-level original-format guidance. The earlier manual is retained as a historical appendix in the PDF.
