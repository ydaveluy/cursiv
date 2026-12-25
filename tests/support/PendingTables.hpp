#pragma once

#include <barrier>
#include <thread>

#include "cursiv/utils/ConcurrentTable.hpp"

namespace support {

// Frees the released tables no reader can still hold: a table collects as it
// goes.
inline void collect_pending_tables() {
  const cursiv::detail::ConcurrentTable<int, int> gone;
}

// Runs `act` while another thread reads `table`, which must hold an entry:
// what `act` releases is held back by that read, and stays pending after it.
template <class Act>
void while_another_thread_reads(
    const cursiv::detail::ConcurrentTable<int, int>& table, Act act) {
  std::barrier reading(2), acted(2);
  std::thread other([&] {
    table.forEach([&](const auto&, int) {
      reading.arrive_and_wait();
      acted.arrive_and_wait();
    });
  });
  reading.arrive_and_wait();
  act();
  acted.arrive_and_wait();
  other.join();
}

}  // namespace support
