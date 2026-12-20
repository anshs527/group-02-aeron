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

set(codec_dir "${CMAKE_BINARY_DIR}/generated")
set(codecs "${codec_dir}/hft_sbe/MessageHeader.h" "${codec_dir}/hft_sbe/Ping.h"
  "${codec_dir}/hft_sbe/Pong.h" "${codec_dir}/hft_sbe/NewOrder.h" "${codec_dir}/hft_sbe/Side.h"
  "${codec_dir}/hft_sbe/CancelOrder.h" "${codec_dir}/hft_sbe/OrderAccepted.h"
  "${codec_dir}/hft_sbe/OrderRejected.h" "${codec_dir}/hft_sbe/OrderCancelled.h"
  "${codec_dir}/hft_sbe/OrderExecuted.h" "${codec_dir}/hft_sbe/RequestType.h"
  "${codec_dir}/hft_sbe/RejectReason.h" "${codec_dir}/hft_sbe/Liquidity.h"
  "${codec_dir}/hft_sbe/ReplaceOrder.h" "${codec_dir}/hft_sbe/OrderReplaced.h"
  "${codec_dir}/hft_sbe/QueuePriority.h")
add_custom_command(OUTPUT ${codecs}
  COMMAND ${CMAKE_COMMAND} -E make_directory "${codec_dir}"
  COMMAND "${Java_JAVA_EXECUTABLE}" --add-opens java.base/jdk.internal.misc=ALL-UNNAMED
    -Dsbe.target.language=Cpp -Dsbe.output.dir=${codec_dir}
    -Dsbe.validation.stop.on.error=true -Dsbe.validation.warnings.fatal=true
    -jar "${HFT_SBE_JAR}" "${CMAKE_CURRENT_SOURCE_DIR}/schemas/trading.xml"
  DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/schemas/trading.xml" "${HFT_SBE_JAR}"
  COMMENT "Generating C++ codecs with SBE 1.35.0" VERBATIM)
add_custom_target(sbe_codecs DEPENDS ${codecs})

set(md_codecs)
foreach(message IN ITEMS MessageHeader Side LevelUpdate SnapshotBegin SnapshotLevel SnapshotEnd)
  list(APPEND md_codecs "${codec_dir}/hft_market_data_sbe/${message}.h")
endforeach()
add_custom_command(OUTPUT ${md_codecs}
  COMMAND ${CMAKE_COMMAND} -E make_directory "${codec_dir}"
  COMMAND "${Java_JAVA_EXECUTABLE}" --add-opens java.base/jdk.internal.misc=ALL-UNNAMED
    -Dsbe.target.language=Cpp -Dsbe.output.dir=${codec_dir}
    -Dsbe.validation.stop.on.error=true -Dsbe.validation.warnings.fatal=true
    -jar "${HFT_SBE_JAR}" "${CMAKE_CURRENT_SOURCE_DIR}/schemas/market_data.xml"
  DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/schemas/market_data.xml" "${HFT_SBE_JAR}"
  COMMENT "Generating market-data C++ codecs with SBE 1.35.0" VERBATIM)
add_custom_target(market_data_codecs DEPENDS ${md_codecs})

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
  add_executable(hft_market_data_allocation_tests tests/market_data_allocation_test.cpp)
  target_link_libraries(hft_market_data_allocation_tests PRIVATE hft_market_data_publisher hft_matching GTest::gtest_main)
  hft_target(hft_market_data_allocation_tests)
  add_test(NAME market_data_allocations COMMAND hft_market_data_allocation_tests)
  set_tests_properties(market_data_allocations PROPERTIES LABELS "unit;market-data" TIMEOUT 20)
  add_executable(hft_market_data_ipc_tests tests/market_data_ipc_test.cpp)
  target_link_libraries(hft_market_data_ipc_tests PRIVATE hft_market_data_publisher hft_market_data_transport hft_matching GTest::gtest_main)
  target_compile_definitions(hft_market_data_ipc_tests PRIVATE HFT_EXCHANGE_BIN="$<TARGET_FILE:local_exchange>")
  add_dependencies(hft_market_data_ipc_tests local_exchange)
  hft_target(hft_market_data_ipc_tests)
  add_test(NAME ipc_market_data COMMAND bash "${CMAKE_CURRENT_SOURCE_DIR}/scripts/market_data_ipc.sh" "${CMAKE_BINARY_DIR}")
  set_tests_properties(ipc_market_data PROPERTIES LABELS "integration;market-data" TIMEOUT 90)
  add_executable(hft_market_data_consumer_ipc_tests tests/market_data_consumer_ipc_test.cpp)
  target_link_libraries(hft_market_data_consumer_ipc_tests PRIVATE hft_market_data_consumer hft_market_data_publisher hft_market_data_transport hft_matching GTest::gtest_main)
  hft_target(hft_market_data_consumer_ipc_tests)
  add_test(NAME ipc_market_data_consumer COMMAND bash "${CMAKE_CURRENT_SOURCE_DIR}/scripts/market_data_ipc.sh" "${CMAKE_BINARY_DIR}" hft_market_data_consumer_ipc_tests)
  set_tests_properties(ipc_market_data_consumer PROPERTIES LABELS "integration;market-data" TIMEOUT 90)
  add_executable(hft_market_data_publisher_tests tests/market_data_publisher_test.cpp)
  target_link_libraries(hft_market_data_publisher_tests PRIVATE hft_market_data_publisher hft_matching GTest::gtest_main)
  hft_target(hft_market_data_publisher_tests)
  add_test(NAME market_data_publisher COMMAND hft_market_data_publisher_tests)
  set_tests_properties(market_data_publisher PROPERTIES LABELS "unit;market-data" TIMEOUT 20)
  add_executable(hft_market_data_consumer_tests tests/market_data_consumer_test.cpp)
  target_link_libraries(hft_market_data_consumer_tests PRIVATE hft_market_data_consumer hft_market_data_publisher hft_matching GTest::gtest_main)
  hft_target(hft_market_data_consumer_tests)
  add_test(NAME market_data_consumer COMMAND hft_market_data_consumer_tests)
  set_tests_properties(market_data_consumer PROPERTIES LABELS "unit;market-data" TIMEOUT 60)
  add_executable(hft_event_tap_tests tests/event_tap_test.cpp)
  target_link_libraries(hft_event_tap_tests PRIVATE hft_event_tap GTest::gtest_main)
  hft_target(hft_event_tap_tests)
  add_test(NAME event_tap COMMAND hft_event_tap_tests)
  set_tests_properties(event_tap PROPERTIES LABELS "unit;replay" TIMEOUT 120
    ENVIRONMENT "HFT_EVENT_TAP_READER=$<TARGET_FILE:event_tap_reader>")
  find_package(Python3 COMPONENTS Interpreter REQUIRED)
  add_test(NAME replay_live_relay
    COMMAND "${Python3_EXECUTABLE}" -I "${CMAKE_CURRENT_SOURCE_DIR}/tests/replay_live_test.py")
  set_tests_properties(replay_live_relay PROPERTIES LABELS "unit;replay" TIMEOUT 60)
  # Viewer model check; optional because Node.js is not a project dependency.
  find_program(HFT_NODE node)
  if(HFT_REQUIRE_REPLAY_TESTS AND NOT HFT_NODE)
    message(FATAL_ERROR "HFT_REQUIRE_REPLAY_TESTS is ON but node was not found; the replay viewer tests would not run")
  endif()
  if(HFT_NODE)
    add_test(NAME replay_viewer_model
      COMMAND "${HFT_NODE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/replay_viewer_test.js")
    set_tests_properties(replay_viewer_model PROPERTIES LABELS "unit;replay" TIMEOUT 20)
    # Issue #64: the viewer's contract validator on the shared conformance cases.
    add_test(NAME replay_contract_viewer
      COMMAND "${HFT_NODE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/replay_contract_test.js")
    set_tests_properties(replay_contract_viewer PROPERTIES LABELS "unit;replay" TIMEOUT 20)
    # Issue #66: playback controls and validated file loading.
    add_test(NAME replay_playback
      COMMAND "${HFT_NODE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/replay_playback_test.js")
    set_tests_properties(replay_playback PROPERTIES LABELS "unit;replay" TIMEOUT 30)
    # Issue #67: order flow nodes, edges and dots from observed connections.
    add_test(NAME replay_flow
      COMMAND "${HFT_NODE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/replay_flow_test.js")
    set_tests_properties(replay_flow PROPERTIES LABELS "unit;replay" TIMEOUT 30)
    # Issue #69: event inspector and order lifecycles.
    add_test(NAME replay_inspect
      COMMAND "${HFT_NODE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/replay_inspect_test.js")
    set_tests_properties(replay_inspect PROPERTIES LABELS "unit;replay" TIMEOUT 30)
    # Issue #71: market-data recovery status, subscriber path and inspector.
    add_test(NAME replay_md
      COMMAND "${HFT_NODE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/replay_md_test.js")
    set_tests_properties(replay_md PROPERTIES LABELS "unit;replay;market-data" TIMEOUT 30)
  endif()
  # Issue #64: the producer's contract validator on the same conformance cases.
  add_test(NAME replay_contract
    COMMAND "${Python3_EXECUTABLE}" -I "${CMAKE_CURRENT_SOURCE_DIR}/tests/replay_contract_test.py")
  set_tests_properties(replay_contract PROPERTIES LABELS "unit;replay" TIMEOUT 30)
  # Issue #70: the bundled verified recording, checked offline (no exchange).
  add_test(NAME replay_recording
    COMMAND "${Python3_EXECUTABLE}" -I "${CMAKE_CURRENT_SOURCE_DIR}/tests/replay_package_test.py")
  set_tests_properties(replay_recording PROPERTIES LABELS "unit;replay" TIMEOUT 60)
  # Issue #71: the bundled market-data recovery recording, checked offline, and
  # a fresh capture over a real Aeron IPC driver compared with it.
  add_test(NAME md_recovery_recording
    COMMAND "${Python3_EXECUTABLE}" -I "${CMAKE_CURRENT_SOURCE_DIR}/tests/md_recovery_test.py")
  set_tests_properties(md_recovery_recording PROPERTIES LABELS "unit;replay;market-data" TIMEOUT 60)
  add_test(NAME md_recovery_capture
    COMMAND "${Python3_EXECUTABLE}" -I "${CMAKE_CURRENT_SOURCE_DIR}/tests/md_recovery_test.py" --capture "${CMAKE_BINARY_DIR}")
  set_tests_properties(md_recovery_capture PROPERTIES LABELS "integration;replay;market-data" TIMEOUT 120)
  # Real-browser check of the bundled demo; optional because no browser is a
  # project dependency. Exit 77 (no browser) is reported as skipped.
  find_program(HFT_CHROME NAMES google-chrome google-chrome-stable chromium chromium-browser "Google Chrome"
    PATHS "/Applications/Google Chrome.app/Contents/MacOS" NO_CACHE)
  if(HFT_REQUIRE_REPLAY_TESTS AND NOT HFT_CHROME)
    message(FATAL_ERROR "HFT_REQUIRE_REPLAY_TESTS is ON but no Chrome or Chromium was found; replay_browser would not run")
  endif()
  if(HFT_CHROME)
    add_test(NAME replay_browser
      COMMAND "${Python3_EXECUTABLE}" -I "${CMAKE_CURRENT_SOURCE_DIR}/tests/replay_browser_check.py" --chrome "${HFT_CHROME}")
    set_tests_properties(replay_browser PROPERTIES LABELS "integration;replay" TIMEOUT 120 SKIP_RETURN_CODE 77)
  endif()
  foreach(scenario IN ITEMS acceptance stalled-reader live-relay capture)
    add_test(NAME event_tap_${scenario}
      COMMAND bash "${CMAKE_CURRENT_SOURCE_DIR}/scripts/event_tap.sh" "${CMAKE_BINARY_DIR}" "${scenario}")
    set_tests_properties(event_tap_${scenario} PROPERTIES LABELS "integration;replay" TIMEOUT 90)
  endforeach()
  add_executable(hft_local_options_tests tests/local_trading_options_test.cpp)
  target_link_libraries(hft_local_options_tests PRIVATE hft_transport GTest::gtest_main)
  hft_target(hft_local_options_tests)
  add_test(NAME local_trading_options COMMAND hft_local_options_tests)
  set_tests_properties(local_trading_options PROPERTIES LABELS unit TIMEOUT 20)
  add_executable(hft_market_data_tests tests/market_data_test.cpp)
  target_link_libraries(hft_market_data_tests PRIVATE hft_market_data hft_matching GTest::gtest_main)
  hft_target(hft_market_data_tests)
  add_test(NAME market_data COMMAND hft_market_data_tests)
  set_tests_properties(market_data PROPERTIES LABELS "unit;codec;market-data" TIMEOUT 20)
  add_executable(metrics_writer_peer tests/metrics_writer_peer.cpp)
  target_include_directories(metrics_writer_peer PRIVATE cpp/common/include)
  target_link_options(metrics_writer_peer PRIVATE -Wl,--wrap=posix_fallocate)
  hft_target(metrics_writer_peer)
  add_test(NAME metrics_writer
    COMMAND python3 "${CMAKE_CURRENT_SOURCE_DIR}/tests/metrics_writer.py"
      $<TARGET_FILE:metrics_writer_peer> $<TARGET_FILE:metrics_export>)
  set_tests_properties(metrics_writer PROPERTIES LABELS integration TIMEOUT 20)
  add_test(NAME metrics_launcher
    COMMAND bash "${CMAKE_CURRENT_SOURCE_DIR}/tests/metrics_launcher.sh" "${CMAKE_BINARY_DIR}")
  set_tests_properties(metrics_launcher PROPERTIES LABELS integration TIMEOUT 100)
  add_test(NAME local_trading_concurrent
    COMMAND bash "${CMAKE_CURRENT_SOURCE_DIR}/scripts/local_trading_concurrent.sh" "${CMAKE_BINARY_DIR}")
  set_tests_properties(local_trading_concurrent PROPERTIES LABELS integration TIMEOUT 55)
  add_executable(local_trading_peer tests/local_trading_peer.cpp)
  target_link_libraries(local_trading_peer PRIVATE hft_transport)
  hft_target(local_trading_peer)
  foreach(scenario IN ITEMS happy replace no-driver no-peer wrong-response missing-response session-closed identity-reject invalid-command peer-exit duplicate-response misrouted-response wrong-book exchange-crash disconnect-after-command duplicate-command restart slow-consumer stalled-consumer)
    add_test(NAME local_trading_${scenario}
      COMMAND bash "${CMAKE_CURRENT_SOURCE_DIR}/scripts/local_trading.sh" --test-metrics "${CMAKE_BINARY_DIR}" "${scenario}")
    set_tests_properties(local_trading_${scenario} PROPERTIES LABELS integration TIMEOUT 50)
  endforeach()
  foreach(scenario IN ITEMS happy no-peer disconnect-after-command slow-consumer stalled-consumer)
    add_test(NAME local_trading_udp_${scenario}
      COMMAND bash "${CMAKE_CURRENT_SOURCE_DIR}/scripts/local_trading.sh" --test-metrics "${CMAKE_BINARY_DIR}" "${scenario}" udp)
    set_tests_properties(local_trading_udp_${scenario} PROPERTIES
      LABELS "integration;udp" RESOURCE_LOCK local_trading_udp TIMEOUT 50)
  endforeach()
  add_executable(hft_unit_tests tests/common_test.cpp tests/protocol_test.cpp
    tests/order_protocol_test.cpp tests/trading_protocol_test.cpp)
  target_link_libraries(hft_unit_tests PRIVATE hft_common GTest::gtest_main)
  hft_target(hft_unit_tests)
  add_test(NAME unit COMMAND hft_unit_tests)
  set_tests_properties(unit PROPERTIES LABELS unit TIMEOUT 20)

  add_executable(hft_scripted_client_tests tests/scripted_client_test.cpp)
  target_link_libraries(hft_scripted_client_tests PRIVATE hft_scripted_client hft_gateway hft_matching
    GTest::gtest_main)
  target_compile_definitions(hft_scripted_client_tests PRIVATE
    HFT_ACCEPTANCE_FIXTURE="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/acceptance/partial_fill_then_cancel.txt"
    HFT_REPLACE_FIXTURE="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/acceptance/replace_priority_and_fills.txt")
  hft_target(hft_scripted_client_tests)
  # Fixture parsing is slow under ASan, so the replace-fixture cases (issue #38)
  # run as their own test to keep each one inside the 20-second limit.
  add_test(NAME scripted_client COMMAND hft_scripted_client_tests --gtest_filter=-*Replace*)
  set_tests_properties(scripted_client PROPERTIES LABELS "unit;client" TIMEOUT 20)
  add_test(NAME scripted_client_replace COMMAND hft_scripted_client_tests --gtest_filter=*Replace*)
  set_tests_properties(scripted_client_replace PROPERTIES LABELS "unit;client" TIMEOUT 20)

  add_executable(hft_matching_tests tests/order_book_test.cpp)
  target_link_libraries(hft_matching_tests PRIVATE hft_matching GTest::gtest_main)
  hft_target(hft_matching_tests)
  add_test(NAME matching COMMAND hft_matching_tests)
  set_tests_properties(matching PROPERTIES LABELS "unit;matching" TIMEOUT 20)

  add_executable(hft_workload_tests tests/workload_test.cpp)
  target_link_libraries(hft_workload_tests PRIVATE hft_workload hft_gateway hft_matching
    GTest::gtest_main)
  target_compile_definitions(hft_workload_tests PRIVATE
    HFT_WORKLOAD_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/workload")
  hft_target(hft_workload_tests)
  add_test(NAME workload COMMAND hft_workload_tests)
  set_tests_properties(workload PROPERTIES LABELS "unit;workload" TIMEOUT 20)
  add_executable(hft_latency_histogram_tests tests/latency_histogram_test.cpp)
  target_link_libraries(hft_latency_histogram_tests PRIVATE hft_latency GTest::gtest_main)
  hft_target(hft_latency_histogram_tests)
  add_test(NAME latency_histogram COMMAND hft_latency_histogram_tests)
  set_tests_properties(latency_histogram PROPERTIES LABELS "unit;workload" TIMEOUT 20)
  # Isolated executable: it replaces global operator new to count allocations.
  add_executable(hft_workload_allocation_tests tests/workload_allocation_test.cpp)
  target_link_libraries(hft_workload_allocation_tests PRIVATE hft_workload GTest::gtest_main)
  hft_target(hft_workload_allocation_tests)
  add_test(NAME workload_allocations COMMAND hft_workload_allocation_tests)
  set_tests_properties(workload_allocations PROPERTIES LABELS "unit;workload" TIMEOUT 20)
  # Real trading loop over native-driver IPC: local_exchange plus workload_trader.
  foreach(scenario IN ITEMS steady burst repeat overload)
    add_test(NAME local_workload_${scenario}
      COMMAND bash "${CMAKE_CURRENT_SOURCE_DIR}/scripts/local_workload.sh" "${CMAKE_BINARY_DIR}" "${scenario}")
    set_tests_properties(local_workload_${scenario} PROPERTIES
      LABELS "integration;workload" TIMEOUT 60)
  endforeach()

  set_tests_properties(local_workload_overload PROPERTIES ENVIRONMENT "HFT_TEST_OVERLOAD_METRICS=1")

  # Python experiment controller (#30-#32) and bottleneck diagnosis (#35).
  # Pure logic runs as unit tests; anything that starts processes is integration.
  foreach(suite IN ITEMS experiment experiment_search diagnosis session_sample host_session)
    add_test(NAME python_${suite}
      COMMAND python3 "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_${suite}.py")
    set_tests_properties(python_${suite} PROPERTIES LABELS "unit;experiment" TIMEOUT 30
      ENVIRONMENT "PYTHONDONTWRITEBYTECODE=1")
  endforeach()
  add_test(NAME python_experiment_recovery
    COMMAND python3 "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_experiment_recovery.py")
  set_tests_properties(python_experiment_recovery PROPERTIES LABELS "integration;experiment"
    TIMEOUT 30 ENVIRONMENT "PYTHONDONTWRITEBYTECODE=1")
  # Three short real trials (control, spin reference, healthy case); checks the
  # record format and cited evidence only. Never submits a proposal.
  add_test(NAME diagnosis_smoke
    COMMAND python3 "${CMAKE_CURRENT_SOURCE_DIR}/scripts/diagnosis.py" smoke
      --build "${CMAKE_BINARY_DIR}")
  set_tests_properties(diagnosis_smoke PROPERTIES LABELS "integration;experiment" TIMEOUT 120
    ENVIRONMENT "PYTHONDONTWRITEBYTECODE=1")

  add_executable(hft_matching_exception_tests tests/order_book_exception_test.cpp)
  target_link_libraries(hft_matching_exception_tests PRIVATE hft_matching GTest::gtest_main)
  hft_target(hft_matching_exception_tests)
  add_test(NAME matching_exceptions COMMAND hft_matching_exception_tests)
  set_tests_properties(matching_exceptions PROPERTIES LABELS "unit;matching" TIMEOUT 20)

  add_executable(hft_gateway_tests tests/gateway_test.cpp)
  target_link_libraries(hft_gateway_tests PRIVATE hft_gateway GTest::gtest_main)
  hft_target(hft_gateway_tests)
  add_test(NAME gateway COMMAND hft_gateway_tests)
  set_tests_properties(gateway PROPERTIES LABELS "unit;gateway" TIMEOUT 20)

  add_executable(hft_trading_ipc_tests tests/trading_transport_test.cpp)
  target_link_libraries(hft_trading_ipc_tests PRIVATE hft_transport GTest::gtest_main)
  hft_target(hft_trading_ipc_tests)
  add_test(NAME ipc_trading
    COMMAND bash "${CMAKE_CURRENT_SOURCE_DIR}/scripts/trading_ipc.sh" "${CMAKE_BINARY_DIR}")
  set_tests_properties(ipc_trading PROPERTIES LABELS integration TIMEOUT 60)

  add_executable(aeron_fault_peer tests/aeron_fault_peer.cpp)
  target_link_libraries(aeron_fault_peer PRIVATE hft_transport)
  hft_target(aeron_fault_peer)
  foreach(scenario IN ITEMS happy no-peer no-driver no-response truncated wrong-correlation wrong-template)
    add_test(NAME ipc_${scenario}
      COMMAND bash "${CMAKE_CURRENT_SOURCE_DIR}/scripts/ipc_smoke.sh"
        "${CMAKE_BINARY_DIR}" "${scenario}")
    set_tests_properties(ipc_${scenario} PROPERTIES LABELS integration TIMEOUT 45)
  endforeach()
endif()

add_custom_target(format-check
  COMMAND bash "${CMAKE_CURRENT_SOURCE_DIR}/scripts/format.sh" --check
  WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}" VERBATIM)
