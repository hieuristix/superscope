add_executable(test_election election.cpp)
target_link_libraries(test_election PRIVATE superscope_core)
add_test(NAME election COMMAND test_election)

add_executable(test_sequencer sequencer.cpp)
target_link_libraries(test_sequencer PRIVATE superscope_core)
add_test(NAME sequencer COMMAND test_sequencer)

add_executable(test_failure failure.cpp)
target_link_libraries(test_failure PRIVATE superscope_core)
add_test(NAME failure COMMAND test_failure)

add_executable(test_aggregation aggregation.cpp)
target_link_libraries(test_aggregation PRIVATE superscope_core)
add_test(NAME aggregation COMMAND test_aggregation)
