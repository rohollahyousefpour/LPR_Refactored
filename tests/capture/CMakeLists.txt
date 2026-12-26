# SDK-free dispatch test: always builds.
add_executable(test_camera_kind test_camera_kind.cpp)
target_link_libraries(test_camera_kind PRIVATE lpr_util)   # include path only
add_test(NAME camera_kind COMMAND test_camera_kind)

# Capture-flow test needs OpenCV (FrameItem holds cv::Mat).
if(TARGET lpr_capture)
  add_executable(test_capture_flow test_capture_flow.cpp)
  target_link_libraries(test_capture_flow PRIVATE lpr_capture)
  add_test(NAME capture_flow COMMAND test_capture_flow)
endif()

if(TARGET lpr_capture)
  add_executable(test_dual_capture test_dual_capture.cpp)
  target_link_libraries(test_dual_capture PRIVATE lpr_capture)
  add_test(NAME dual_capture COMMAND test_dual_capture)
endif()

# Start/stop stress for the GStreamer/VLC sources; skipped unless LPR_TEST_RTSP is set.
if(TARGET lpr_capture)
  add_executable(test_source_stop test_source_stop.cpp)
  target_link_libraries(test_source_stop PRIVATE lpr_capture)
  add_test(NAME source_stop COMMAND test_source_stop)
endif()

# Decoder setting of the GStreamer source (no camera needed).
if(TARGET lpr_capture AND "LPR_WITH_GSTREAMER" IN_LIST LPR_CAP_DEFS)
  add_executable(test_decoder_low_delay test_decoder_low_delay.cpp)
  target_link_libraries(test_decoder_low_delay PRIVATE lpr_capture)
  # Next to lpr.exe, where the GStreamer plugins are bundled.
  set_target_properties(test_decoder_low_delay PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")
  add_test(NAME decoder_low_delay COMMAND test_decoder_low_delay)
endif()
