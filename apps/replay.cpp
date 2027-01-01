// Replays an ITCH 5.0 capture file through the order book and checks that
// the book stayed consistent with the exchange's for the whole file.
//
//   itch_replay data/07302019.NASDAQ_ITCH50
//
// The check: every execute, cancel, delete and replace must refer to an order
// we currently hold, and no add may reuse a live id. The exchange only sends
// those messages for orders that exist on its book, so a single miss means
// ours has diverged: a parser offset is wrong, a message type is mishandled,
// or the file is damaged. Unit tests cover the cases we thought of; a full
// day of real data covers the ones we did not.
//
// Exit status: 0 the file replayed cleanly, 1 a check failed, 2 the file
// could not be read or the arguments were wrong.
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <exception>
#include <iostream>
#include <string>

#include "itchbook/book_builder.hpp"
#include "itchbook/file_reader.hpp"

namespace {

// 282229684 -> "282,229,684". Counts this large are unreadable otherwise.
std::string with_commas(std::uint64_t n) {
  std::string s = std::to_string(n);
  for (std::size_t i = s.size(); i > 3; i -= 3) s.insert(i - 3, ",");
  return s;
}

void row(const char* label, std::uint64_t n) {
  std::cout << "  " << label << with_commas(n) << '\n';
}

}  // namespace

int main(int argc, char** argv) {
  if (argc != 2) {
    std::cerr << "usage: " << argv[0] << " <ITCH 5.0 file>\n";
    return 2;
  }

  try {
    const itchbook::MappedFile file(argv[1]);
    itchbook::BookBuilder builder;
    const auto start = std::chrono::steady_clock::now();
    const itchbook::ReadStats read = itchbook::for_each_message(file.bytes(), builder);
    const auto stop = std::chrono::steady_clock::now();
    const double seconds = std::chrono::duration<double>(stop - start).count();
    const itchbook::BuildStats& s = builder.stats();

    std::cout << "file\n";
    row("bytes               ", file.bytes().size());
    row("messages            ", read.messages);
    row("unparsed            ", read.unparsed);
    row("stocks              ", builder.directory().size());
    row("system events       ", builder.system_events().size());
    std::cout << "applied to the book\n";
    row("adds                ", s.adds);
    row("executions          ", s.executions);
    row("cancels             ", s.cancels);
    row("deletes             ", s.deletes);
    row("replaces            ", s.replaces);
    std::cout << "rejected\n";
    row("duplicate adds      ", s.duplicate_adds);
    row("unknown executions  ", s.unknown_executions);
    row("unknown cancels     ", s.unknown_cancels);
    row("unknown deletes     ", s.unknown_deletes);
    row("unknown replaces    ", s.unknown_replaces);
    std::cout << "end of file\n";
    row("orders still live   ", builder.market().order_count());
    // The whole walk, including the kernel paging the file in: what the clock
    // says a day takes, not a cache-warm best case. Use the release preset;
    // sanitized builds measure the sanitizer.
    if (read.messages != 0 && seconds > 0) {
      std::cout << "speed\n";
      row("messages / second   ",
          static_cast<std::uint64_t>(static_cast<double>(read.messages) / seconds));
      row("ns / message        ",
          static_cast<std::uint64_t>(seconds * 1e9 / static_cast<double>(read.messages)));
    }

    // Report every failed check, not just the first.
    bool ok = true;
    if (!read.complete) {
      std::cout << "FAIL: the file ends in the middle of a message (" << with_commas(read.bytes_consumed)
                << " bytes were usable)\n";
      ok = false;
    }
    if (read.unparsed != 0) {
      std::cout << "FAIL: " << with_commas(read.unparsed) << " messages could not be parsed\n";
      ok = false;
    }
    if (s.rejected() != 0) {
      std::cout << "FAIL: " << with_commas(s.rejected()) << " events could not be applied\n";
      ok = false;
    }
    // A whole day runs from the start-of-messages event to end-of-messages.
    // Anything else is a partial capture, which can replay cleanly and still
    // not be the file it claims to be.
    const auto& events = builder.system_events();
    if (events.empty() ||
        events.front().code != itchbook::SystemEventCode::StartOfMessages ||
        events.back().code != itchbook::SystemEventCode::EndOfMessages) {
      std::cout << "FAIL: the capture is not a whole day (start or end of messages missing)\n";
      ok = false;
    }
    if (ok) std::cout << "OK: every event found its order\n";
    return ok ? EXIT_SUCCESS : EXIT_FAILURE;
  } catch (const std::exception& e) {
    std::cerr << "error: " << e.what() << '\n';
    return 2;
  }
}
