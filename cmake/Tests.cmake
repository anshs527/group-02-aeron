# Test targets share the root build directory and executable layout.
find_package(Python3 COMPONENTS Interpreter REQUIRED)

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
  COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/metrics_writer.py"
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
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_${suite}.py")
  set_tests_properties(python_${suite} PROPERTIES LABELS "unit;experiment" TIMEOUT 30
    ENVIRONMENT "PYTHONDONTWRITEBYTECODE=1")
endforeach()
add_test(NAME python_research
  COMMAND "${Python3_EXECUTABLE}" -m unittest discover -s "${CMAKE_CURRENT_SOURCE_DIR}/tests"
          -p "test_research_*.py")
set_tests_properties(python_research PROPERTIES LABELS "unit;experiment" TIMEOUT 30
  ENVIRONMENT "PYTHONDONTWRITEBYTECODE=1")
add_test(NAME python_experiment_recovery
  COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_experiment_recovery.py")
set_tests_properties(python_experiment_recovery PROPERTIES LABELS "integration;experiment"
  TIMEOUT 30 ENVIRONMENT "PYTHONDONTWRITEBYTECODE=1")
# Three short real trials (control, spin reference, healthy case); checks the
# record format and cited evidence only. Never submits a proposal.
add_test(NAME diagnosis_smoke
  COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/optimizer/diagnosis.py" smoke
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
