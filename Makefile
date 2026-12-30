# SPDX-License-Identifier: GPL-3.0-or-later
OUT ?= build
DRIVER := $(OUT)/EXT2.so
SUITE := $(OUT)/ext2-spec
.PHONY: all test check linux exchange wide-defaults early handbook reference install clean
all: $(DRIVER)
$(OUT):
	mkdir -p "$@"
$(DRIVER): VERSION $(wildcard cpp20/* include/*.h include/infiltratr/*.h module/*) standalone/build.sh standalone/audit-elf.sh | $(OUT)
	bash standalone/build.sh --output "$@"
$(SUITE): tests/suite.cpp $(wildcard tests/*.hpp include/*.h include/infiltratr/*.h) | $(OUT)
	$(CXX) -std=c++20 -O2 -Wall -Wextra -Wpedantic -Werror -Iinclude "$<" -ldl -o "$@"
test: $(DRIVER) $(SUITE)
	"$(SUITE)" "$(DRIVER)"
check: $(DRIVER) $(SUITE)
	@set -e; for group in layout objects recovery integration; do "$(SUITE)" "$(DRIVER)" "$$group"; done
handbook: $(DRIVER) $(SUITE)
	python3 tests/handbook.py "$(SUITE)" "$(DRIVER)"
early: $(DRIVER) $(SUITE)
	bash tests/linux/early.sh "$(SUITE)" "$(DRIVER)"
linux: $(DRIVER) $(SUITE)
	bash tests/linux/qemu.sh "$(SUITE)" "$(DRIVER)"
exchange: $(DRIVER) $(SUITE)
	bash tests/independent.sh "$(SUITE)" "$(DRIVER)"
wide-defaults: $(DRIVER) $(SUITE)
	bash tests/independent.sh "$(SUITE)" "$(DRIVER)" wide-defaults
reference:
	sha256sum --quiet --strict -c reference/SOURCES.sha256
	sha256sum --quiet --strict -c docs/PROVIDER.sha256
	sha256sum --quiet --strict -c docs/RELEASE.sha256
install: $(DRIVER)
	@test "$$(head -c 5 docs/EXT2.pdf)" = '%PDF-'
	install -Dm0644 "$(DRIVER)" "$(DESTDIR)/System/Filesystems/EXT2.so"
	install -Dm0644 docs/EXT2.pdf "$(DESTDIR)/System/Resources/Documentation/Filesystem-EXT2.pdf"
clean:
	rm -rf -- "$(OUT)"
