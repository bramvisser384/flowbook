add_executable(lob_tests
  test_order_book.cpp
  test_replay_engine.cpp
  test_synthetic_generator.cpp
)
target_link_libraries(lob_tests PRIVATE lob_core gtest_main)
target_compile_features(lob_tests PRIVATE cxx_std_17)

include(GoogleTest)
gtest_discover_tests(lob_tests)
