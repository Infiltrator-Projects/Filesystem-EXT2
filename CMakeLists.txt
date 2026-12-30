cmake_minimum_required(VERSION 3.20)
file(STRINGS "${CMAKE_CURRENT_SOURCE_DIR}/VERSION" FILESYSTEM_VERSION LIMIT_COUNT 1)
project(FilesystemEXT VERSION ${FILESYSTEM_VERSION} LANGUAGES C CXX)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
include(CTest)
include(FetchContent)
find_package(OpenSSL REQUIRED)
find_package(SQLite3 REQUIRED)
find_package(Threads REQUIRED)
set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
set(INFILTRATR_COMMON_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(INFILTRATR_COMMON_BUILD_SHARED OFF CACHE BOOL "" FORCE)
FetchContent_Declare(infiltratr_common
 GIT_REPOSITORY https://github.com/Infiltrator-Projects/Libraries.git
 GIT_TAG 2ae380271b60df3b68f12fec36ec495ef4c0abb9)
FetchContent_MakeAvailable(infiltratr_common)
# The embedded Common SDK is linked, not installed with filesystem runtime modules.
set_property(DIRECTORY "${infiltratr_common_SOURCE_DIR}" PROPERTY EXCLUDE_FROM_ALL TRUE)
file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/version.h" "#define LD_VERSION \"${PROJECT_VERSION}\"\n")
set(EXT_SRC "${CMAKE_CURRENT_SOURCE_DIR}/migration/defragmenter/native")
set_source_files_properties("${EXT_SRC}/ext_worker.c" PROPERTIES
 COMPILE_DEFINITIONS "main=ifs_ext_worker_main")
set_source_files_properties("${EXT_SRC}/ext_metadata_worker.c" PROPERTIES
 COMPILE_DEFINITIONS "main=ifs_ext_metadata_main")
add_library(ext-core OBJECT
 "${EXT_SRC}/ext_disk.c"
 "${EXT_SRC}/ext_common.c"
 "${EXT_SRC}/ext_catalog.c"
 "${EXT_SRC}/ext_plan.c"
 "${EXT_SRC}/ext_workspace.c"
 "${EXT_SRC}/ext_worker.c"
 "${EXT_SRC}/ext_metadata_worker.c"
 fixtures/ext_codec.c module/ext_fixture_bridge.c)
target_include_directories(ext-core PRIVATE "${EXT_SRC}" "${CMAKE_CURRENT_SOURCE_DIR}/fixtures/include" "${CMAKE_CURRENT_SOURCE_DIR}/compat"
 "${CMAKE_CURRENT_SOURCE_DIR}/include" "${CMAKE_CURRENT_BINARY_DIR}")
target_compile_definitions(ext-core PRIVATE _GNU_SOURCE _FILE_OFFSET_BITS=64)
target_compile_options(ext-core PRIVATE -Wall -Wextra -Wpedantic -Werror)
target_link_libraries(ext-core PUBLIC InfiltratrCommon::Common OpenSSL::Crypto SQLite::SQLite3 Threads::Threads)
# Only the new engine and the standalone memory primitives enter EXT2.so.
 add_library(ext-ext2-driver SHARED cpp20/provider.cpp)
 target_compile_options(ext-ext2-driver PRIVATE
  "$<$<COMPILE_LANGUAGE:CXX>:-fno-rtti;-fno-exceptions;-fno-threadsafe-statics;-fno-use-cxa-atexit>")
 set_target_properties(ext-ext2-driver PROPERTIES PREFIX "" OUTPUT_NAME "EXT2" SUFFIX ".so"
  C_VISIBILITY_PRESET hidden)
 # Both installed .deb and native .run carry this one ELF carrier, not an
 # alternate firmware-only package. No kernel driver or separate .so is shipped.
 target_compile_definitions(ext-ext2-driver PRIVATE _GNU_SOURCE _FILE_OFFSET_BITS=64)
 target_compile_options(ext-ext2-driver PRIVATE -Wall -Wextra -Wpedantic -Werror)
 target_link_options(ext-ext2-driver PRIVATE -Wl,-z,defs
  "-Wl,--version-script=${CMAKE_CURRENT_SOURCE_DIR}/module/v2-only.map")
 set_property(TARGET ext-ext2-driver APPEND PROPERTY LINK_DEPENDS
  "${CMAKE_CURRENT_SOURCE_DIR}/module/v2-only.map")
 target_include_directories(ext-ext2-driver PRIVATE
  "${EXT_SRC}" "${CMAKE_CURRENT_SOURCE_DIR}/fixtures/include" "${CMAKE_CURRENT_SOURCE_DIR}/compat"
  "${CMAKE_CURRENT_SOURCE_DIR}/include" "${CMAKE_CURRENT_BINARY_DIR}")
 # One standalone Common V2 ELF. Boot supplies a read-only host at run time.
 target_sources(ext-ext2-driver PRIVATE module/standalone.c)
 set_source_files_properties(module/standalone.c PROPERTIES COMPILE_OPTIONS "-fno-lto")
 set_target_properties(ext-ext2-driver PROPERTIES NO_SONAME TRUE)
 target_include_directories(ext-ext2-driver PRIVATE "${infiltratr_common_SOURCE_DIR}/include")
 target_compile_options(ext-ext2-driver PRIVATE -ffunction-sections -fdata-sections -fvisibility=hidden
   -ffreestanding -fno-builtin -fno-stack-protector -fno-tree-loop-distribute-patterns -mno-red-zone -mgeneral-regs-only -fcf-protection=none -U_FORTIFY_SOURCE -D_FORTIFY_SOURCE=0)
 # GCC training and sanitizer runs use compiler instrumentation. Never install
# those temporary objects. The final profile-use build must pass the ELF audit.
if("${CMAKE_CXX_FLAGS} ${CMAKE_CXX_FLAGS_RELEASE} ${CMAKE_C_FLAGS} ${CMAKE_C_FLAGS_RELEASE} ${CMAKE_SHARED_LINKER_FLAGS}" MATCHES "-f(profile-generate|sanitize)")
  set(IFS_TEST_INSTRUMENTED TRUE)
  target_link_options(ext-ext2-driver PRIVATE -Wl,-Bsymbolic)
  install(CODE [[message(FATAL_ERROR "Instrumented test output cannot be installed")]])
else()
  target_link_options(ext-ext2-driver PRIVATE
     -ffreestanding -fno-builtin -fno-stack-protector -fno-tree-loop-distribute-patterns -mno-red-zone -mgeneral-regs-only -fcf-protection=none -U_FORTIFY_SOURCE -D_FORTIFY_SOURCE=0
     -nostdlib -Wl,-Bsymbolic,-z,defs,-z,noexecstack,-z,relro,-z,now,-z,nopack-relative-relocs,-z,max-page-size=4096 -Wl,--gc-sections)
   add_custom_command(TARGET ext-ext2-driver POST_BUILD
     COMMAND bash "${CMAKE_CURRENT_SOURCE_DIR}/tests/check-single-driver.sh" "$<TARGET_FILE:ext-ext2-driver>"
     VERBATIM)
endif()
 if(BUILD_TESTING)
  add_executable(ext-ext2-module-test tests/test_module.c)
  target_compile_definitions(ext-ext2-module-test PRIVATE IFS_EXT_FORMAT_ID="ext2")
  target_include_directories(ext-ext2-module-test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/include" "${CMAKE_CURRENT_SOURCE_DIR}/compat")
  target_link_libraries(ext-ext2-module-test PRIVATE ext-ext2-driver InfiltratrCommon::Common)
  add_test(NAME ext-ext2-module-contract COMMAND ext-ext2-module-test)
  add_executable(ext2-native-format-test tests/test_ext2_format.c)
  target_link_libraries(ext2-native-format-test PRIVATE ext-ext2-driver InfiltratrCommon::Common)
  target_compile_options(ext2-native-format-test PRIVATE -Wall -Wextra -Wpedantic -Werror)
  add_test(NAME ext2-native-format COMMAND ext2-native-format-test)
  foreach(tool IN ITEMS compare variants faults)
    add_executable(ext2-${tool} tests/${tool}.c)
    target_link_libraries(ext2-${tool} PRIVATE ext-ext2-driver InfiltratrCommon::Common)
    target_compile_options(ext2-${tool} PRIVATE -Wall -Wextra -Wpedantic -Werror)
  endforeach()
  add_test(NAME ext2-fault-matrix COMMAND ext2-faults)
  add_test(NAME ext2-failure-comparison COMMAND ext2-compare)
  find_program(EXT2_E2FSCK NAMES e2fsck)
  if(EXT2_E2FSCK)
    add_test(NAME ext2-variant-exchange
      COMMAND bash "${CMAKE_CURRENT_SOURCE_DIR}/tests/variants.sh" "$<TARGET_FILE:ext2-variants>")
    add_test(NAME ext2-native-format-independent-oracle
      COMMAND sh "${CMAKE_CURRENT_SOURCE_DIR}/tests/ext2_format_oracle.sh"
              "$<TARGET_FILE:ext2-native-format-test>" "${EXT2_E2FSCK}")
  endif()
  # Prove the original EXT2 drop-in read/write interface survives the
  # addition of the Test Media fixture and full EXT defrag interface.
  add_executable(ext2-dropin-module-test tests/ext2_dropin_module_test.c)
  target_include_directories(ext2-dropin-module-test PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/native/filesystems/ext2/core"
    "${CMAKE_CURRENT_SOURCE_DIR}/native/filesystems/ext2/module")
  target_compile_options(ext2-dropin-module-test PRIVATE -Wall -Wextra -Wpedantic -Werror -UNDEBUG)
  target_compile_definitions(ext2-dropin-module-test PRIVATE IFS_TEST_COMMON_V2=1)
  # Exercise the native EXT2 engine from the test executable itself. Its
  # private entry points must never be exported by the installed EXT2.so.
  target_sources(ext2-dropin-module-test PRIVATE
    native/filesystems/ext2/core/ext2_core.c
    native/filesystems/ext2/core/ext2_engine.c
    native/filesystems/ext2/module/ext2_module.c)
  target_link_libraries(ext2-dropin-module-test PRIVATE ext-ext2-driver InfiltratrCommon::Common)
  add_test(NAME ext2-dropin-module-contract COMMAND ext2-dropin-module-test)
 endif()
 install(TARGETS ext-ext2-driver LIBRARY DESTINATION /System/Filesystems)
 install(FILES "${CMAKE_CURRENT_SOURCE_DIR}/docs/EXT2.pdf"
         DESTINATION /System/Resources/Documentation RENAME Filesystem-EXT2.pdf)

# The bitmap/descriptor cache regression came from Defragmenter, but the
# private EXT disk implementation and its native unit tests live here.
if(BUILD_TESTING)
 # The historical worker is retained only for independent regression testing;
 # it is NOT linked to or distributed with EXT2.so.
 add_library(ext-legacy-test-support SHARED
  $<TARGET_OBJECTS:ext-core>
  compat/legacy_services.c compat/runtime_alloc.c module/ext_module.c)
 target_include_directories(ext-legacy-test-support PRIVATE
   "${EXT_SRC}" "${CMAKE_CURRENT_SOURCE_DIR}/fixtures/include"
   "${CMAKE_CURRENT_SOURCE_DIR}/include"
   "${CMAKE_CURRENT_SOURCE_DIR}/compat"
   "${CMAKE_CURRENT_BINARY_DIR}")
 target_compile_definitions(ext-legacy-test-support PRIVATE
   _GNU_SOURCE _FILE_OFFSET_BITS=64 IFS_EXT_FORMAT_ID="ext2")
 target_link_libraries(ext-legacy-test-support PRIVATE
   InfiltratrCommon::Common OpenSSL::Crypto SQLite::SQLite3 Threads::Threads)
 add_library(ext-test-host STATIC tests/test_host_services.c)
 target_include_directories(ext-test-host PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/include" "${CMAKE_CURRENT_SOURCE_DIR}/compat")
 target_compile_definitions(ext-test-host PRIVATE _GNU_SOURCE _FILE_OFFSET_BITS=64)
 target_compile_options(ext-test-host PRIVATE -Wall -Wextra -Wpedantic -Werror)
 target_link_libraries(ext-test-host PUBLIC ext-legacy-test-support)
 add_executable(ext-bitmap-cache-test tests/test_ext_bitmap_cache.c)
 target_include_directories(ext-bitmap-cache-test PRIVATE
   "${CMAKE_CURRENT_SOURCE_DIR}/migration/defragmenter/native" "${CMAKE_CURRENT_SOURCE_DIR}/compat" "${CMAKE_CURRENT_SOURCE_DIR}/tests")
 target_compile_definitions(ext-bitmap-cache-test PRIVATE _GNU_SOURCE _FILE_OFFSET_BITS=64)
 target_compile_options(ext-bitmap-cache-test PRIVATE -Wall -Wextra -Wpedantic -Werror)
 target_link_libraries(ext-bitmap-cache-test PRIVATE ext-test-host InfiltratrCommon::Common OpenSSL::Crypto SQLite::SQLite3 Threads::Threads)
 add_test(NAME ext-bitmap-cache COMMAND ext-bitmap-cache-test)
endif()

if(BUILD_TESTING)
 add_executable(ext2-cross-format-denial-test tests/test_cross_format.c)
 target_include_directories(ext2-cross-format-denial-test PRIVATE
   "${CMAKE_CURRENT_SOURCE_DIR}/include"
   "${CMAKE_CURRENT_SOURCE_DIR}/fixtures/include"
   "${CMAKE_CURRENT_SOURCE_DIR}/compat")
 target_link_libraries(ext2-cross-format-denial-test PRIVATE ext-ext2-driver InfiltratrCommon::Common)
 target_compile_options(ext2-cross-format-denial-test PRIVATE -Wall -Wextra -Wpedantic -Werror)
 add_test(NAME ext2-rejects-other-formats COMMAND ext2-cross-format-denial-test)
endif()

# Validate the canonical EXT2 group layout independently of Linux VFS headers.
# This is the same core source compiled into EXT2.so and ext2.ko.
if(BUILD_TESTING)
 add_executable(ext2-metadata-layout-test
  tests/test_ext2_metadata_layout.c
  native/filesystems/ext2/core/ext2_core.c)
 target_include_directories(ext2-metadata-layout-test PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}/native/filesystems/ext2/core")
 target_compile_options(ext2-metadata-layout-test PRIVATE
  -Wall -Wextra -Wpedantic -Werror)
 add_test(NAME ext2-metadata-layout COMMAND ext2-metadata-layout-test)
endif()

if(BUILD_TESTING)
 add_executable(ext2-firmware-readonly-test tests/test_ext2_firmware_readonly.c)
 target_include_directories(ext2-firmware-readonly-test PRIVATE
  "${infiltratr_common_SOURCE_DIR}/include")
 target_compile_options(ext2-firmware-readonly-test PRIVATE
  -Wall -Wextra -Wpedantic -Werror)
 target_link_libraries(ext2-firmware-readonly-test PRIVATE ext-ext2-driver InfiltratrCommon::Common)
 add_test(NAME ext2-firmware-readonly-lease COMMAND ext2-firmware-readonly-test)
endif()

if(BUILD_TESTING)
 add_test(NAME ext2-no-legacy-public-abi
  COMMAND bash "${CMAKE_CURRENT_SOURCE_DIR}/tests/check_v2_exports.sh"
          "$<TARGET_FILE:ext-ext2-driver>")
endif()
