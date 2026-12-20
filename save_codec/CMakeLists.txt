# Standalone host-only build of the TASK-004 ownership codec and save-write admission tests.
# NOT part of the game build: this top-level directory is outside soh/, so soh/CMakeLists.txt's
# soh/*.cpp glob cannot match it, and it is not add_subdirectory'ed.
#
# Full codec tests (requires the nlohmann_json package):
#   cmake -S save_codec -B /tmp/save_codec_build -DOOT_GOLDEN_DIR=<planning repo>/tools/golden
#   cmake --build /tmp/save_codec_build && ctest --test-dir /tmp/save_codec_build --output-on-failure
# The SaveWriteGate test has no third-party dependency and is always available.
cmake_minimum_required(VERSION 3.16)
project(ootsplit_codec CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

find_package(nlohmann_json QUIET)
set(OOT_GOLDEN_DIR "" CACHE PATH "tools/golden directory of oot-coop-planning (consumed by path, never copied)")
option(OOT_SANITIZE "Build with AddressSanitizer + UndefinedBehaviorSanitizer" OFF)

if(nlohmann_json_FOUND)
  add_library(ootsplit_codec STATIC OwnershipCodec.cpp SlotClassifier.cpp SlotMeta.cpp)
  target_link_libraries(ootsplit_codec PUBLIC nlohmann_json::nlohmann_json)
  target_compile_options(ootsplit_codec PRIVATE -Wall -Wextra -Wpedantic -Werror)
  add_executable(ootsplit_codec_test tests/OwnershipCodecTest.cpp)
  target_link_libraries(ootsplit_codec_test PRIVATE ootsplit_codec)
  target_compile_options(ootsplit_codec_test PRIVATE -Wall -Wextra -Wpedantic -Werror)
  add_executable(ootsplit_slot_test tests/SlotClassifierTest.cpp)
  target_link_libraries(ootsplit_slot_test PRIVATE ootsplit_codec)
  target_compile_options(ootsplit_slot_test PRIVATE -Wall -Wextra -Wpedantic -Werror)

  if(OOT_SANITIZE)
    foreach(t ootsplit_codec ootsplit_codec_test ootsplit_slot_test)
      target_compile_options(${t} PRIVATE -fsanitize=address,undefined -fno-sanitize-recover=undefined -fno-omit-frame-pointer)
      target_link_options(${t} PRIVATE -fsanitize=address,undefined)
    endforeach()
  endif()

  if(OOT_GOLDEN_DIR)
    add_test(NAME ootsplit_codec_golden COMMAND ootsplit_codec_test ${OOT_GOLDEN_DIR})
    add_test(NAME ootsplit_slot_golden COMMAND ootsplit_slot_test ${OOT_GOLDEN_DIR})
  endif()
else()
  message(WARNING "nlohmann_json package not found; ownership codec targets are disabled")
endif()

add_executable(save_write_gate_test tests/SaveWriteGateTest.cpp)

target_compile_options(save_write_gate_test PRIVATE -Wall -Wextra -Wpedantic -Werror)

add_library(ootsplit_atomic_save STATIC AtomicSaveFile.cpp)
target_compile_options(ootsplit_atomic_save PRIVATE -Wall -Wextra -Wpedantic -Werror)

if(nlohmann_json_FOUND)
  add_library(ootsplit_save_file_storage STATIC SaveFileStorage.cpp SplitSaveTestWriter.cpp)
  target_link_libraries(ootsplit_save_file_storage PUBLIC ootsplit_codec ootsplit_atomic_save)
  target_compile_options(ootsplit_save_file_storage PRIVATE -Wall -Wextra -Wpedantic -Werror)
  add_executable(save_file_storage_test tests/SaveFileStorageTest.cpp)
  target_link_libraries(save_file_storage_test PRIVATE ootsplit_save_file_storage)
  target_compile_options(save_file_storage_test PRIVATE -Wall -Wextra -Wpedantic -Werror)
  if(OOT_GOLDEN_DIR)
    add_test(NAME save_file_storage_test COMMAND save_file_storage_test ${OOT_GOLDEN_DIR})
  endif()
endif()
add_executable(atomic_save_file_test tests/AtomicSaveFileTest.cpp)
target_link_libraries(atomic_save_file_test PRIVATE ootsplit_atomic_save)
target_compile_options(atomic_save_file_test PRIVATE -Wall -Wextra -Wpedantic -Werror)

enable_testing()
add_test(NAME save_write_gate_test COMMAND save_write_gate_test)
add_test(NAME atomic_save_file_test COMMAND atomic_save_file_test)

