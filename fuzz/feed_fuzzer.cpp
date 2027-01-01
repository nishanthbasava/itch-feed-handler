// libFuzzer entry point: feeds arbitrary bytes through the same path a
// capture file takes — framing walk, parser, book builder.
//
// The file reader and parser face untrusted input (a downloaded capture, a
// network feed later) and read it by raw offset, which is exactly the code
// shape fuzzing is good at breaking. The unit tests check inputs we thought
// of; the fuzzer mutates its way to the ones we did not, guided by coverage.
// The book builder is included so junk events — adds with colliding ids,
// executions of orders that do not exist — pound the containers too.
//
// Build under the debug preset, so AddressSanitizer and UBSan turn a stray
// read into a crash the fuzzer can report:
//
//   cmake --build --preset debug --target itch_fuzz
//   mkdir -p corpus && cp tests/data/sample.itch50 corpus/
//   ./build/debug/itch_fuzz corpus
//
// Any crash is saved as a crash-* file; replaying it under a debugger is
// `./build/debug/itch_fuzz crash-<hash>`.
//
// CMake skips this target where the libFuzzer runtime is missing — notably
// Apple's Command Line Tools. CI fuzzes on Linux clang, which ships it.
#include <cstddef>
#include <cstdint>

#include "itchbook/book_builder.hpp"
#include "itchbook/file_reader.hpp"

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
  itchbook::BookBuilder builder;
  itchbook::for_each_message({data, size}, builder);
  return 0;
}
