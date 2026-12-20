set(codec_dir "${CMAKE_BINARY_DIR}/generated")

function(hft_generate_sbe target schema namespace)
  set(schema_path "${CMAKE_CURRENT_SOURCE_DIR}/schemas/${schema}")
  set(headers)
  foreach(message IN LISTS ARGN)
    list(APPEND headers "${codec_dir}/${namespace}/${message}.h")
  endforeach()

  add_custom_command(OUTPUT ${headers}
    COMMAND ${CMAKE_COMMAND} -E make_directory "${codec_dir}"
    COMMAND "${Java_JAVA_EXECUTABLE}" --add-opens java.base/jdk.internal.misc=ALL-UNNAMED
      -Dsbe.target.language=Cpp -Dsbe.output.dir=${codec_dir}
      -Dsbe.validation.stop.on.error=true -Dsbe.validation.warnings.fatal=true
      -jar "${HFT_SBE_JAR}" "${schema_path}"
    DEPENDS "${schema_path}" "${HFT_SBE_JAR}"
    COMMENT "Generating C++ codecs from ${schema} with SBE 1.35.0"
    VERBATIM)
  add_custom_target(${target} DEPENDS ${headers})
endfunction()

hft_generate_sbe(sbe_codecs trading.xml hft_sbe
  MessageHeader Ping Pong NewOrder Side CancelOrder OrderAccepted OrderRejected
  OrderCancelled OrderExecuted RequestType RejectReason Liquidity ReplaceOrder
  OrderReplaced QueuePriority)
hft_generate_sbe(market_data_codecs market_data.xml hft_market_data_sbe
  MessageHeader Side LevelUpdate SnapshotBegin SnapshotLevel SnapshotEnd)
