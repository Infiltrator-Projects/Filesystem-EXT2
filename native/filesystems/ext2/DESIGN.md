# EXT2 canonical implementation

EXT2 in this repository is the canonical Infiltrator Projects EXT2 implementation. The source tree is authoritative.

There must be one EXT2 engine only. No FUSE, vendored, reference, compatibility, or alternate implementation belongs in the active source tree or application catalogue.

The production implementation is the native Common V2 provider; hosted and freestanding profiles share format semantics. Earlier operating-system adapter sources are historical/test provenance and are not alternate production engines. EXT2 remains separate from EXT3 and EXT4 even where the formats share concepts.

Qualification requires supported-target builds, destructive read/write verification, independently created test media, and source review confirming that the active implementation is project-authored code.
