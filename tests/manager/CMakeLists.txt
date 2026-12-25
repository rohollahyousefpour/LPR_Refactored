if(TARGET lpr_manager)
  add_executable(test_camera_manager test_camera_manager.cpp)
  target_link_libraries(test_camera_manager PRIVATE lpr_manager)
  add_test(NAME camera_manager COMMAND test_camera_manager)
endif()

if(TARGET lpr_manager)
  add_executable(test_detection_worker test_detection_worker.cpp)
  target_link_libraries(test_detection_worker PRIVATE lpr_manager)
  add_test(NAME detection_worker COMMAND test_detection_worker)
endif()

if(TARGET lpr_manager)
  add_executable(test_detection_interleave test_detection_interleave.cpp)
  target_link_libraries(test_detection_interleave PRIVATE lpr_manager)
  add_test(NAME detection_interleave COMMAND test_detection_interleave)
endif()

if(TARGET lpr_manager)
  add_executable(test_burst_passes test_burst_passes.cpp)
  target_link_libraries(test_burst_passes PRIVATE lpr_manager)
  add_test(NAME burst_passes COMMAND test_burst_passes)
endif()

# Manual latency probe (not a ctest): lag_probe <type_of_link> <address> [delayMs] [seconds].
if(TARGET lpr_manager)
  add_executable(lag_probe lag_probe.cpp)
  target_link_libraries(lag_probe PRIVATE lpr_manager)
endif()
