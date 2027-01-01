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
    COMMAND bash "${CMAKE_CURRENT_SOURCE_DIR}/standalone/audit-elf.sh" "$<TARGET_FILE:ext-ext2-driver>"
    VERBATIM)
  install(FILES "$<TARGET_FILE:ext-ext2-driver>" DESTINATION /System/Libraries/Filesystems RENAME "ext2.so")
  install(FILES docs/EXT2.pdf DESTINATION /System/Resources/Manuals/Filesystems RENAME "ext2.pdf")
endif()

if(BUILD_TESTING)
  add_executable(ext2-spec tests/suite.cpp)
  target_include_directories(ext2-spec PRIVATE include)
  target_link_libraries(ext2-spec PRIVATE ${CMAKE_DL_LIBS})
  target_compile_options(ext2-spec PRIVATE -Wall -Wextra -Wpedantic -Werror)
  add_dependencies(ext2-spec ext-ext2-driver)
  foreach(group IN ITEMS layout objects recovery integration lifecycle controls)
    add_test(NAME ext2-${group} COMMAND ext2-spec "$<TARGET_FILE:ext-ext2-driver>" "${group}")
  endforeach()
  find_program(EXT2_E2FSCK e2fsck)
  if(EXT2_E2FSCK)
    add_test(NAME ext2-wide-defaults COMMAND bash "${CMAKE_CURRENT_SOURCE_DIR}/tests/independent.sh"
             "$<TARGET_FILE:ext2-spec>" "$<TARGET_FILE:ext-ext2-driver>" wide-defaults)
    add_test(NAME ext2-interchange COMMAND bash "${CMAKE_CURRENT_SOURCE_DIR}/tests/independent.sh"
             "$<TARGET_FILE:ext2-spec>" "$<TARGET_FILE:ext-ext2-driver>")
  endif()
endif()
