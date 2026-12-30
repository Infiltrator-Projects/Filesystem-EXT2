# SPDX-License-Identifier: GPL-3.0-or-later
cmake_minimum_required(VERSION 3.20)
file(STRINGS VERSION FILESYSTEM_VERSION LIMIT_COUNT 1)
project(FilesystemEXT VERSION ${FILESYSTEM_VERSION} LANGUAGES C CXX)
include(CTest)
set(CMAKE_C_STANDARD 11)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

# The ABI header is part of the source tree. No SDK, network fetch or
# external filesystem implementation participates in the driver build.
add_library(ext-ext2-driver SHARED cpp20/provider.cpp module/standalone.c)
target_include_directories(ext-ext2-driver PUBLIC include)
set_target_properties(ext-ext2-driver PROPERTIES PREFIX "" OUTPUT_NAME "EXT2" SUFFIX ".so" NO_SONAME TRUE)
set_source_files_properties(module/standalone.c PROPERTIES COMPILE_OPTIONS "-fno-lto")
set(exports "${CMAKE_CURRENT_SOURCE_DIR}/module/v2-only.map")
set_property(TARGET ext-ext2-driver APPEND PROPERTY LINK_DEPENDS "${exports}")
target_compile_options(ext-ext2-driver PRIVATE
  -Wall -Wextra -Wpedantic -Werror -ffunction-sections -fdata-sections -fvisibility=hidden
  -ffreestanding -fno-builtin -fno-stack-protector -fno-tree-loop-distribute-patterns
  -mno-red-zone -mgeneral-regs-only -fcf-protection=none -U_FORTIFY_SOURCE -D_FORTIFY_SOURCE=0
  "$<$<COMPILE_LANGUAGE:CXX>:-fno-rtti;-fno-exceptions;-fno-threadsafe-statics;-fno-use-cxa-atexit>")
target_link_options(ext-ext2-driver PRIVATE -Wl,-z,defs,-Bsymbolic "-Wl,--version-script=${exports}")
if("${CMAKE_CXX_FLAGS} ${CMAKE_CXX_FLAGS_RELEASE} ${CMAKE_C_FLAGS} ${CMAKE_C_FLAGS_RELEASE} ${CMAKE_SHARED_LINKER_FLAGS}" MATCHES "-f(profile-generate|sanitize)")
  install(CODE [[message(FATAL_ERROR "Instrumented test output cannot be installed")]])
else()
  target_link_options(ext-ext2-driver PRIVATE -nostdlib -ffreestanding -fno-builtin
    -fno-stack-protector -fno-tree-loop-distribute-patterns -mno-red-zone -mgeneral-regs-only -fcf-protection=none
    -Wl,-z,noexecstack,-z,relro,-z,now,-z,nopack-relative-relocs,-z,max-page-size=4096 -Wl,--gc-sections)
  add_custom_command(TARGET ext-ext2-driver POST_BUILD
    COMMAND bash "${CMAKE_CURRENT_SOURCE_DIR}/tests/check-single-driver.sh" "$<TARGET_FILE:ext-ext2-driver>"
    VERBATIM)
  install(TARGETS ext-ext2-driver LIBRARY DESTINATION /System/Filesystems)
  install(FILES docs/EXT2.pdf DESTINATION /System/Resources/Documentation RENAME Filesystem-EXT2.pdf)
endif()

if(BUILD_TESTING)
  function(driver_test target file)
    add_executable(${target} tests/${file}.c)
    target_link_libraries(${target} PRIVATE ext-ext2-driver)
    target_compile_options(${target} PRIVATE -Wall -Wextra -Wpedantic -Werror -UNDEBUG)
  endfunction()
  driver_test(ext-ext2-module-test test_module)
  target_compile_definitions(ext-ext2-module-test PRIVATE IFS_EXT_FORMAT_ID="ext2")
  add_test(NAME ext-ext2-module-contract COMMAND ext-ext2-module-test)
  driver_test(ext2-native-format-test test_ext2_format)
  add_test(NAME ext2-native-format COMMAND ext2-native-format-test)
  foreach(tool IN ITEMS compare variants faults native)
    driver_test(ext2-${tool} ${tool})
  endforeach()
  add_test(NAME ext2-native-semantics COMMAND bash "${CMAKE_CURRENT_SOURCE_DIR}/tests/native.sh" "$<TARGET_FILE:ext2-native>")
  add_test(NAME ext2-fault-matrix COMMAND ext2-faults)
  add_test(NAME ext2-failure-comparison COMMAND ext2-compare)
  driver_test(ext2-cross-format-denial-test test_cross_format)
  add_test(NAME ext2-rejects-other-formats COMMAND ext2-cross-format-denial-test)
  driver_test(ext2-firmware-readonly-test test_ext2_firmware_readonly)
  add_test(NAME ext2-firmware-readonly-lease COMMAND ext2-firmware-readonly-test)
  driver_test(ext2-partition-test filesystem_partition_v2)
  add_test(NAME ext2-partition COMMAND ext2-partition-test)
  add_test(NAME ext2-no-legacy-public-abi COMMAND bash "${CMAKE_CURRENT_SOURCE_DIR}/tests/check_v2_exports.sh" "$<TARGET_FILE:ext-ext2-driver>")

  set(native native/filesystems/ext2)
  driver_test(ext2-dropin-module-test ext2_dropin_module_test)
  target_include_directories(ext2-dropin-module-test PRIVATE ${native}/core ${native}/module)
  target_compile_definitions(ext2-dropin-module-test PRIVATE IFS_TEST_COMMON_V2=1)
  target_sources(ext2-dropin-module-test PRIVATE ${native}/core/ext2_core.c
    ${native}/core/ext2_engine.c ${native}/module/ext2_module.c)
  add_test(NAME ext2-dropin-module-contract COMMAND ext2-dropin-module-test)
  add_executable(ext2-metadata-layout-test tests/test_ext2_metadata_layout.c ${native}/core/ext2_core.c)
  target_include_directories(ext2-metadata-layout-test PRIVATE ${native}/core)
  target_compile_options(ext2-metadata-layout-test PRIVATE -Wall -Wextra -Wpedantic -Werror -UNDEBUG)
  add_test(NAME ext2-metadata-layout COMMAND ext2-metadata-layout-test)

  # Exercise the historical bitmap reader in isolation with file-backed I/O.
  add_executable(ext-bitmap-cache-test tests/test_ext_bitmap_cache.c tests/test_host_services.c
    compat/legacy_services.c compat/runtime_alloc.c)
  target_include_directories(ext-bitmap-cache-test PRIVATE migration/defragmenter/native include compat tests)
  target_compile_definitions(ext-bitmap-cache-test PRIVATE _GNU_SOURCE _FILE_OFFSET_BITS=64)
  target_compile_options(ext-bitmap-cache-test PRIVATE -ffunction-sections -fdata-sections -Wall -Wextra -Wpedantic -Werror)
  target_link_options(ext-bitmap-cache-test PRIVATE -Wl,--gc-sections)
  add_test(NAME ext-bitmap-cache COMMAND ext-bitmap-cache-test)

  find_program(EXT2_E2FSCK NAMES e2fsck)
  if(EXT2_E2FSCK)
    add_test(NAME ext2-variant-exchange COMMAND bash "${CMAKE_CURRENT_SOURCE_DIR}/tests/variants.sh" "$<TARGET_FILE:ext2-variants>")
    add_test(NAME ext2-native-format-independent-oracle COMMAND sh "${CMAKE_CURRENT_SOURCE_DIR}/tests/ext2_format_oracle.sh"
      "$<TARGET_FILE:ext2-native-format-test>" "${EXT2_E2FSCK}")
  endif()
endif()
