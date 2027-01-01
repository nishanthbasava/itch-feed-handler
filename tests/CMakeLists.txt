include(GoogleTest)

# One test binary; later commits add their test files to this list.
add_executable(itchbook_tests
  smoke_test.cpp
  endian_test.cpp
  messages_test.cpp
  parser_test.cpp
  file_reader_test.cpp
  moldudp64_test.cpp
  directory_test.cpp
  order_map_test.cpp
  order_book_test.cpp
  book_builder_test.cpp
  bbo_tap_test.cpp
  bars_test.cpp
  bars_file_test.cpp
  strategy_test.cpp
  sweep_test.cpp
)
target_link_libraries(itchbook_tests PRIVATE itchbook GTest::gtest_main)

# The GPU-vs-CPU differential test rides along where CUDA is available.
if(CMAKE_CUDA_COMPILER)
  target_sources(itchbook_tests PRIVATE sweep_cuda_test.cpp)
  target_link_libraries(itchbook_tests PRIVATE itchbook_cuda)
endif()

# Registers each TEST() with CTest individually, so `ctest` lists them by name.
gtest_discover_tests(itchbook_tests)
