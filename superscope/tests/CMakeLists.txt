add_executable(test_election election.cpp)
target_link_libraries(test_election PRIVATE superscope_core)
add_test(NAME election COMMAND test_election)
