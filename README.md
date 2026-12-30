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

Filesystem-EXT2 1.0.34 implements the second extended filesystem for InfiltratorOS. The reference is [Linux 2.6.32 EXT2](https://github.com/torvalds/linux/tree/v2.6.32/fs/ext2), covering the original revision 0 and dynamic revision 1. [Native compatibility](docs/NATIVE-COMPATIBILITY.md) records the format rules, build requirements, tests and limits of this source tree. The earlier 1.0.33 release has a [separate qualification record](docs/CXX20-QUALIFICATION.md).

## 2. On-disk architecture and invariants

Superblock and group descriptors locate inode and block allocation bitmaps and inode tables. File data may use direct and indirect block references; validate range and allocation ownership before mutation.

## 3. Common V2 implementation and capabilities

The production target builds one freestanding C++20 implementation of `EXT2.so`. It exports the existing `infiltrator_filesystem_api_v2` C entry point. The Common V2 host supplies bounded sector I/O, memory, durability and optional services. The existing C implementation and platform adapters remain available for comparison and fixture tests. The installed driver does not link them.

The provider implements core operations, file and directory handles, POSIX metadata, hard and symbolic links, special inodes, extended attributes, ACLs, format profiles, volume maintenance, physical allocation queries and relocation. Format variant 2 keeps the existing 4 KiB Linux revision 1 default. Variant 0 selects 1 KiB revision 0. The [layout and mount options](include/ext2_format.h) select other native geometries, features and Linux policies. Common V2 defines how the host calls the provider. All EXT2 format decisions are local. The driver exposes no snapshots, alternate data streams, extents-based storage or journal.

## 4. Integrity, mutation, allocation and recovery

Writable hosts must have exclusive access and durable flushes. The provider checks ownership before its first normal mutation. A rename, unlink or file write stages its complete change before issuing writes. Reported I/O errors trigger restoration of the original blocks. When restoration fails the session rejects further I/O. An abrupt stop can still require native checking. EXT2 has no journal.

An explicit repair can restore unambiguous ownership, link counts, allocation maps, directory parent references and summaries. It can reconnect intact files and directory trees under `/lost+found`. A selected backup superblock can be inspected read-only. Restoring the primary requires a separate request. Duplicate block owners stop repair. Resizing supports traditional, reserved descriptor and META_BG layouts and protects live files in the tail of a shrinking volume.

Relocation uses a separate plan and bounded batches. Each batch writes and reads back the destination before changing live pointers. Releasing the plan permits ordinary mutation again. The verifier checks the payload, sparse mapping, placement, free space and ownership after the move.

## 5. Build, installation and release

Build the freestanding amd64 driver offline from this checkout with GCC, GNU binutils, Bash and standard command-line tools.

```sh
make
bash standalone/build.sh --profile aggressive --output build/native/EXT2.so
```

The default output is `build/EXT2.so`. The [ABI header](include/infiltratr/filesystem_module_v2.h) is included. Neither build fetches code or requires another project, a system SDK, libc headers, C++ library headers or an external filesystem library. Each build checks for zero undefined dynamic symbols, zero shared library requirements and a single Common V2 entry point.

`make install DESTDIR="$PWD/stage"` stages the module and manual. The Debian package installs `/System/Filesystems/EXT2.so` and `/System/Resources/Documentation/Filesystem-EXT2.pdf`. Its source-first installer accepts `--source DIRECTORY` for an offline build from a matching checkout or archive. See [packaging and test tools](docs/NATIVE-COMPATIBILITY.md#building-and-verifying) for details.

## 6. Qualification and limitations

The [branch workflow](https://github.com/Infiltrator-Projects/Filesystem-EXT2/actions/workflows/ext2-cxx20.yml?query=branch%3Arewrite%2Fext2-native-completion) verifies the [provider](docs/PROVIDER.sha256) and [release inputs](docs/RELEASE.sha256). It tests both media origins in an original Linux 2.6.32 guest, Linux utilities, BOOT under UEFI Secure Boot, offline packages, rollback, fault injection and hosted sanitizers. Each run identifies the exact source commit. [Test coverage and limits](docs/NATIVE-COMPATIBILITY.md#verification-matrix) distinguish the reference guest from wider-block image checks and physical hardware.

## 7. Technical references and provenance

- [C++20 driver](cpp20/provider.cpp) and [historical C provider](module/ext2_common.c)
- [Native design](native/filesystems/ext2/DESIGN.md)
- [Migration and source history](MIGRATION_STATUS.md)
- [Original-format reference source](docs/EXT2.pdfstreams) and [PDF](docs/EXT2.pdf)
- [Project philosophy](docs/PHILOSOPHY.md)
- [Common ABI](https://github.com/Infiltrator-Projects/Libraries)

The original-format reference and historical migration notes describe different evidence from the current production provider. When descriptions disagree, the current exported descriptor, implementation, executable tests and exact-revision release evidence take precedence.

The [engineering reference](docs/EXT2-TECHNICAL-REFERENCE.md) adds field-level original-format guidance. The earlier manual is retained as a historical appendix in the PDF.
