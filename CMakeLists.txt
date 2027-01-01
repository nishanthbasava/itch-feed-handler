cmake_minimum_required(VERSION 3.25)
project(itch_feed_handler LANGUAGES CXX)

# C++20, strictly: fail if the compiler can't do it, and no GNU extensions.
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Default to an optimized build when none is requested.
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

# Our warning flags live on a target instead of being global, so they apply
# to our code but not to third-party code such as GoogleTest. They are
# C++-only: nvcc does not take -Wall itself, so CUDA files hand the same
# flags to their host compiler instead.
add_library(itchbook_warnings INTERFACE)
target_compile_options(itchbook_warnings INTERFACE
  $<$<COMPILE_LANGUAGE:CXX>:-Wall;-Wextra;-Werror>
  $<$<COMPILE_LANGUAGE:CUDA>:-Xcompiler=-Wall,-Wextra,-Werror>)

# The library itself is header-only for now: "linking" to it just adds
# include/ to the include path, so code writes #include "itchbook/...".
add_library(itchbook INTERFACE)
target_include_directories(itchbook INTERFACE ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(itchbook INTERFACE itchbook_warnings)

# Download and build GoogleTest as part of our build, pinned to a release.
include(FetchContent)
FetchContent_Declare(
  googletest
  GIT_REPOSITORY https://github.com/google/googletest.git
  GIT_TAG        v1.17.0
  GIT_SHALLOW    TRUE
)
set(INSTALL_GTEST OFF CACHE BOOL "" FORCE)
FetchContent_MakeAvailable(googletest)

# Command-line programs. Built by every preset, so CI compiles them with the
# same warnings and sanitizers as the tests.
add_executable(itch_replay apps/replay.cpp)
target_link_libraries(itch_replay PRIVATE itchbook)

add_executable(itch_bars apps/itch_bars.cpp)
target_link_libraries(itch_bars PRIVATE itchbook)

add_executable(backtest apps/backtest.cpp)
target_link_libraries(backtest PRIVATE itchbook)

# The CUDA backtester, wherever nvcc exists: a Linux box with the toolkit,
# or the Modal image gpu/modal_run.py builds. This Mac has no nvcc and
# skips it, like the fuzzer; the code still gets compile-checked in CI.
include(CheckLanguage)
check_language(CUDA)
if(CMAKE_CUDA_COMPILER)
  enable_language(CUDA)
  set(CMAKE_CUDA_STANDARD 20)
  set(CMAKE_CUDA_STANDARD_REQUIRED ON)
  if(NOT DEFINED CMAKE_CUDA_ARCHITECTURES)
    # "native" targets whatever GPU the build machine has. CI has none, so
    # it pins an architecture explicitly (see ci.yml).
    set(CMAKE_CUDA_ARCHITECTURES native)
  endif()

  add_library(itchbook_cuda STATIC cuda/sweep_cuda.cu)
  target_include_directories(itchbook_cuda PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/cuda)
  target_link_libraries(itchbook_cuda PUBLIC itchbook)

  add_executable(backtest_gpu apps/backtest_gpu.cpp)
  target_link_libraries(backtest_gpu PRIVATE itchbook itchbook_cuda)
else()
  message(STATUS "No CUDA compiler; skipping the GPU backtester")
endif()

# The fuzzer needs libFuzzer. Being Clang is not enough: Apple's Command Line
# Tools are Clang but do not ship the runtime (full Xcode and Linux clang do),
# so test that a fuzzer actually links. The target picks up whatever
# sanitizers the preset sets; the debug preset's ASan+UBSan is the combination
# that turns bad reads into reported crashes, so fuzz under that.
include(CheckCXXSourceCompiles)
set(CMAKE_REQUIRED_FLAGS "-fsanitize=fuzzer")
check_cxx_source_compiles("
  extern \"C\" int LLVMFuzzerTestOneInput(const unsigned char*, unsigned long) { return 0; }
" ITCHBOOK_HAS_LIBFUZZER)
unset(CMAKE_REQUIRED_FLAGS)
if(ITCHBOOK_HAS_LIBFUZZER)
  add_executable(itch_fuzz fuzz/feed_fuzzer.cpp)
  target_link_libraries(itch_fuzz PRIVATE itchbook)
  target_compile_options(itch_fuzz PRIVATE -fsanitize=fuzzer)
  target_link_options(itch_fuzz PRIVATE -fsanitize=fuzzer)
else()
  message(STATUS "No libFuzzer runtime; skipping the itch_fuzz target")
endif()

enable_testing()
add_subdirectory(tests)
