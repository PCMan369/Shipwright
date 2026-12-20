cmake_minimum_required(VERSION 3.16)
project(enemy_sync_protocol_tests LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_executable(enemy_sync_protocol_test tests/EnemySyncProtocolTest.cpp)
target_include_directories(enemy_sync_protocol_test PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/../soh/soh/Network/Anchor)
target_compile_options(enemy_sync_protocol_test PRIVATE -Wall -Wextra -Wpedantic -Werror)

enable_testing()
add_test(NAME enemy_sync_protocol_test COMMAND enemy_sync_protocol_test)
