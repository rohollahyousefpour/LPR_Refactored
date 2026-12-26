add_executable(test_log test_log.cpp)
target_link_libraries(test_log PRIVATE lpr_log)
add_test(NAME log COMMAND test_log)

add_executable(test_log_mask test_log_mask.cpp)
target_link_libraries(test_log_mask PRIVATE lpr_log)
add_test(NAME log_mask COMMAND test_log_mask)
