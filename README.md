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

On clean 4 KiB EXT2 volumes created by mke2fs, file operations also accept sparse-super groups with 256-byte inodes, contiguous group metadata and a single primary descriptor block. The allocator checks the reserved descriptor space and both allocation bitmaps before use. The directory index feature may be present, but an indexed parent is outside this writer's supported set. Online resizing, recovery and relocation retain their original geometry restrictions. A dirty sparse-super volume requires independent filesystem checking.

The hosted Common V2 descriptor exposes probe, mount/unmount, stat, directory listing, read, write and create; volume query, sync, label read and native format; mode retrieval; allocation mapping; and extent mapping plus relocation plan, execute, verify and recovery. The freestanding read-only build excludes hosted mutation and relocation. These are declared operations, not a claim of complete EXT2 mutation or recovery across all media; the native engine's per-operation feature and integrity restrictions apply. The canonical entry point is `infiltrator_filesystem_api_v2`. Consumers must negotiate the actual profile and operation masks and use bounded, partition-relative host I/O. A source-level callback does not by itself establish that every format variant or host profile is qualified.

## 4. Integrity, mutation, allocation and recovery

A hosted CREATE callback is not evidence of arbitrary filesystem repair or crash-atomic writes. EXT2 has no native journal; relocation and recovery need their own qualification. For destructive operations, require the applicable exclusive writable host, durability contract and format-specific validation. Never silently substitute a kernel or FUSE driver or treat a rejected or unavailable operation as success. Preserve original disk-format semantics; relocation and recovery are separate from ordinary file I/O.

## 5. Build, installation and release

The target installation is `/System/Filesystems/EXT2.so` and `/System/Resources/Documentation/Filesystem-EXT2.pdf`. The project release policy is a portable amd64 DEB and a CPU-native source-first RUN, with GitHub's automatic source archive; do not treat this policy statement as verification of the current installer payload. The release workflow is the authoritative executable build and package specification. Historical adapters and test artifacts are not additional production filesystem authorities.

## 6. Qualification and limitations

[Recorded qualification workflow](https://github.com/Infiltrator-Projects/Filesystem-EXT2/actions/runs/45534075017) · [Current workflows](https://github.com/Infiltrator-Projects/Filesystem-EXT2/actions?query=branch%3Amain). A successful workflow establishes the tested scope only, not complete original-format parity, physical-media crash safety, or production BOOT/kernel integration. Use disposable images for destructive qualification.

## 7. Technical references and provenance

- [Provider implementation](module/ext2_common.c)
- [Native design](native/filesystems/ext2/DESIGN.md)
- [Migration and source history](MIGRATION_STATUS.md)
- [Original-format reference source](docs/EXT2.pdfstreams) and [PDF](docs/EXT2.pdf)
- [Project philosophy](docs/PHILOSOPHY.md)
- [Common ABI](https://github.com/Infiltrator-Projects/Libraries)

The original-format reference and historical migration notes describe different evidence from the current production provider. When descriptions disagree, the current exported descriptor, implementation, executable tests and exact-revision release evidence take precedence.

The [engineering reference](docs/EXT2-TECHNICAL-REFERENCE.md) adds field-level original-format guidance. The earlier manual is retained as a historical appendix in the PDF.
