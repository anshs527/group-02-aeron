cmake_minimum_required(VERSION 3.30)
project(hft_infra_optimizer VERSION 0.1.0 LANGUAGES C CXX)

if(CMAKE_SOURCE_DIR STREQUAL CMAKE_BINARY_DIR)
  message(FATAL_ERROR "Use an out-of-source build: cmake --preset debug")
endif()
if(NOT CMAKE_SYSTEM_NAME STREQUAL "Linux")
  message(FATAL_ERROR "This foundation targets Linux. On Windows use WSL2; other ports are not verified.")
endif()
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
option(HFT_SANITIZERS "ASan/UBSan on handwritten targets (not the driver)" OFF)
option(HFT_REQUIRE_REPLAY_TESTS "Fail configure if Node.js or Chrome is missing, so replay tests cannot silently drop out (CI)" OFF)
include(CTest)
include(cmake/Dependencies.cmake)

function(hft_target target)
  target_compile_options(${target} PRIVATE -Wall -Wextra -Wpedantic -Wconversion -Wsign-conversion -Werror)
  if(HFT_SANITIZERS)
    if(NOT CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
      message(FATAL_ERROR "HFT_SANITIZERS requires GCC or Clang on Linux")
    endif()
    target_compile_options(${target} PRIVATE -fsanitize=address,undefined -fno-omit-frame-pointer)
    target_link_options(${target} PRIVATE -fsanitize=address,undefined)
  endif()
endfunction()

include(cmake/SbeCodecs.cmake)

# Shared between tools/tests; a real shared library, with no Aeron dependency.
add_library(hft_common SHARED cpp/common/src/options.cpp cpp/common/src/protocol.cpp)
add_dependencies(hft_common sbe_codecs)
target_include_directories(hft_common PUBLIC cpp/common/include)
target_include_directories(hft_common SYSTEM PUBLIC "${codec_dir}")
hft_target(hft_common)

# Opt-in read-only event tap for live viewing (issue #72); no Aeron dependency.
add_library(hft_event_tap STATIC cpp/common/src/event_tap.cpp)
target_link_libraries(hft_event_tap PUBLIC hft_common)
hft_target(hft_event_tap)

add_library(hft_market_data STATIC cpp/common/src/market_data.cpp)
add_dependencies(hft_market_data market_data_codecs)
target_link_libraries(hft_market_data PUBLIC hft_common)
hft_target(hft_market_data)

add_library(hft_market_data_publisher STATIC cpp/exchange/src/market_data_publisher.cpp
  cpp/exchange/src/feed_session.cpp)
target_include_directories(hft_market_data_publisher PUBLIC cpp/exchange/include)
target_link_libraries(hft_market_data_publisher PUBLIC hft_market_data)
hft_target(hft_market_data_publisher)

add_library(hft_matching STATIC cpp/exchange/src/order_book.cpp)
target_include_directories(hft_matching PUBLIC cpp/exchange/include)
target_link_libraries(hft_matching PUBLIC hft_common)
hft_target(hft_matching)

add_library(hft_transport STATIC cpp/common/src/transport.cpp)
target_link_libraries(hft_transport PUBLIC hft_common aeron_client_wrapper aeron_static)
hft_target(hft_transport)

add_library(hft_market_data_transport STATIC cpp/common/src/market_data_transport.cpp)
target_link_libraries(hft_market_data_transport PUBLIC hft_market_data hft_transport)
hft_target(hft_market_data_transport)

# Exchange gateway: stateless command validation; no Aeron dependency.
add_library(hft_gateway STATIC cpp/exchange/src/gateway.cpp)
target_include_directories(hft_gateway PUBLIC cpp/exchange/include)
target_link_libraries(hft_gateway PUBLIC hft_common)
hft_target(hft_gateway)

add_library(hft_scripted_client STATIC cpp/trader/src/scenario.cpp cpp/trader/src/scripted_client.cpp)
target_include_directories(hft_scripted_client PUBLIC cpp/trader/include)
target_link_libraries(hft_scripted_client PUBLIC hft_common)
hft_target(hft_scripted_client)

add_library(hft_market_data_consumer STATIC cpp/trader/src/market_data_consumer.cpp)
target_include_directories(hft_market_data_consumer PUBLIC cpp/trader/include)
target_link_libraries(hft_market_data_consumer PUBLIC hft_market_data)
hft_target(hft_market_data_consumer)

add_executable(metrics_export cpp/tools/metrics_export/main.cpp)
target_include_directories(metrics_export PRIVATE cpp/common/include)
hft_target(metrics_export)

add_executable(aeron_positions cpp/tools/aeron_positions/main.cpp)
target_link_libraries(aeron_positions PRIVATE aeron_static)
hft_target(aeron_positions)

add_executable(local_exchange cpp/tools/local_exchange/main.cpp)
target_link_libraries(local_exchange PRIVATE hft_latency hft_transport hft_scripted_client hft_gateway hft_matching hft_market_data_publisher hft_market_data_transport hft_event_tap)
hft_target(local_exchange)
add_executable(event_tap_reader cpp/tools/event_tap_reader/main.cpp)
target_link_libraries(event_tap_reader PRIVATE hft_event_tap)
hft_target(event_tap_reader)
# Issue #71: captures a market-data gap and snapshot recovery as a replay trace.
add_executable(md_recovery_capture cpp/tools/md_recovery_capture/main.cpp)
target_link_libraries(md_recovery_capture PRIVATE hft_market_data_consumer hft_market_data_publisher hft_market_data_transport hft_matching)
hft_target(md_recovery_capture)
add_executable(scripted_trader cpp/tools/scripted_trader/main.cpp)
target_link_libraries(scripted_trader PRIVATE hft_transport hft_scripted_client)
hft_target(scripted_trader)

# Latency histograms over pinned HdrHistogram_c (issue #23); no Aeron dependency.
add_library(hft_latency STATIC cpp/common/src/latency_histogram.cpp)
target_include_directories(hft_latency PUBLIC cpp/common/include)
target_link_libraries(hft_latency PRIVATE hdr_histogram::hdr_histogram_core_static)
hft_target(hft_latency)

# Open-loop workload generator (issue #22): transport-free plan and accounting.
add_library(hft_workload STATIC cpp/trader/src/workload.cpp)
target_include_directories(hft_workload PUBLIC cpp/trader/include)
target_link_libraries(hft_workload PUBLIC hft_common hft_latency)
hft_target(hft_workload)
# Build and dependency identity for run metadata, generated in the build tree.
if(CMAKE_BUILD_TYPE)
  set(HFT_BUILD_TYPE "${CMAKE_BUILD_TYPE}")
else()
  set(HFT_BUILD_TYPE "unspecified")
endif()
if(HFT_SANITIZERS)
  set(HFT_BUILD_SANITIZERS "address,undefined")
else()
  set(HFT_BUILD_SANITIZERS "none")
endif()
configure_file(cmake/build_info.hpp.in "${CMAKE_BINARY_DIR}/generated/hft_build/build_info.hpp" @ONLY)
add_executable(workload_trader cpp/tools/workload_trader/main.cpp)
target_link_libraries(workload_trader PRIVATE hft_transport hft_workload)
target_include_directories(workload_trader SYSTEM PRIVATE "${CMAKE_BINARY_DIR}/generated")
hft_target(workload_trader)

foreach(role IN ITEMS ping pong)
  add_executable(aeron_${role} cpp/tools/aeron_${role}/main.cpp)
  target_link_libraries(aeron_${role} PRIVATE hft_transport)
  hft_target(aeron_${role})
endforeach()
# Use the statically linked native driver, avoiding runtime library-path setup.
set_target_properties(aeronmd_s PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
add_custom_target(hft_driver ALL DEPENDS aeronmd_s)

if(BUILD_TESTING)
  include(cmake/Tests.cmake)
endif()

add_custom_target(format-check
  COMMAND bash "${CMAKE_CURRENT_SOURCE_DIR}/scripts/format.sh" --check
  WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}" VERBATIM)
