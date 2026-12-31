#pragma once

#include <algorithm>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <memory>
#include <new>
#include <span>
#include <stdexcept>
#include <utility>

#include "cursiv/syntax-tree/CstNode.hpp"
#include "cursiv/text/TextOffset.hpp"
#include "cursiv/utils/Cancellation.hpp"
#include "cursiv/utils/macros.hpp"

// The postorder run a tree is made of: one `CstNode` per record, in the
// order they close, record index is the node id -- what an engine writes is
// what every reader reads.

namespace cursiv {

// The records, and how many. The buffer is not a vector: a vector's only way
// to hand out room is `resize`, which value-initialises what the writer is
// about to overwrite.
class CstRun {
 public:
  CstRun() = default;
  // A move carries the records, never a watch: the stop belongs to the
  // parse writing the source.
  CstRun(CstRun&& other) noexcept { *this = std::move(other); }
  CstRun& operator=(CstRun&& other) noexcept {
    if (this == &other) return *this;
    _r = std::move(other._r);
    _cap = std::exchange(other._cap, 0);
    _mark = _cap;
    _stop = nullptr;
    _records = std::exchange(other._records, 0);
    _reserveHint = std::exchange(other._reserveHint, 0);
    other._mark = 0;
    other._stop = nullptr;
    return *this;
  }

  // Room for `records` now; the room past the records is never written.
  // Where `later`, the records a text of `later` bytes takes at most, is
  // more, a growth goes in one step to what the whole text takes at the
  // density read so far.
  void reserveRecords(std::size_t records, std::size_t later = 0) {
    _reserveHint =
        static_cast<std::uint32_t>(later < kMaxRecords ? later : kMaxRecords);
    if (records > kMaxRecords) records = kMaxRecords;
    if (records > _cap) reallocate(records);
  }

  // Copies the records into an empty run in cancellable blocks.
  std::span<CstNode> copyFrom(const CstRun& source,
                              const CancellationToken& stop) {
    assert(empty());
    reserveRecords(source._records);
    for (std::size_t offset = 0; offset < source._records;
         offset += kWatchedRecords) {
      throwIfCancelled(stop);
      const auto count = std::min(source._records - offset, kWatchedRecords);
      std::memcpy(&_r[offset], &source._r[offset], count * sizeof(CstNode));
    }
    _records = source._records;
    rearm();
    return all();
  }

  // The records from `records` on are room again: the buffer stays.
  void truncate(NodeCount records) {
    assert(records <= _records);
    _records = records;
  }
  void clear() { truncate(0); }

  // Ends the writing: the tree keeps little room past its records, unless the
  // smaller buffer is refused.
  void settle() noexcept {
    if (_cap - _records <= _records / 4) return;
    try {
      reallocate(_records);
    } catch (const std::bad_alloc&) {
    }
  }

  // Check cancellation at the capacity check for the scope of one parse.
  class Watch {
   public:
    Watch(CstRun& run, const CancellationToken& stop) : _run(run), _stop(stop) {
      _run._stop = _stop.stop_possible() ? &_stop : nullptr;
      _run.rearm();
    }
    ~Watch() {
      _run._stop = nullptr;
      _run.rearm();
    }
    Watch(const Watch&) = delete;
    Watch& operator=(const Watch&) = delete;

   private:
    CstRun& _run;
    const CancellationToken _stop;
  };

  [[nodiscard]] NodeCount records() const { return _records; }
  [[nodiscard]] bool empty() const { return _records == 0; }
  [[nodiscard]] std::span<CstNode> all() { return {_r.get(), _records}; }

  // How many records fit before the next capacity or cancellation check.
  [[nodiscard]] std::size_t room() const { return _mark - _records; }
  // Room for `need` records in all, a watched stop read first.
  CURSIV_COLD CURSIV_NOINLINE void makeRoom(std::size_t need) {
    if (_stop != nullptr) throwIfCancelled(*_stop);
    if (need > _cap) grow(need);
    rearm();
  }

  // With `Roomed`, the writer made the room first: `room`.
  template <bool Roomed = false>
  CURSIV_ALWAYS_INLINE void leaf(TextOffset begin, TextOffset end,
                                 std::uint32_t element) {
    put<Roomed>(begin, end, 1, element, false, false);
  }
  CURSIV_ALWAYS_INLINE void hidden(TextOffset begin, TextOffset end,
                                   std::uint32_t element) {
    put(begin, end, 1, element, true, false);
  }
  CURSIV_ALWAYS_INLINE void repairedLeaf(TextOffset begin, TextOffset end,
                                         std::uint32_t element) {
    put(begin, end, 1, element, false, true);
  }
  template <bool Roomed = false>
  CURSIV_ALWAYS_INLINE void close(TextOffset begin, TextOffset end,
                                  NodeCount extent, std::uint32_t element) {
    put<Roomed>(begin, end, extent, element, false, false);
  }

  // A word index is a base subtracted from a coordinate, so it is asserted to
  // stand inside the run.
  [[nodiscard]] const CstNode& at(std::size_t i) const {
    assert(i < _records && "a word index stands inside its own run");
    return _r[i];
  }
  [[nodiscard]] CstNode& at(std::size_t i) {
    assert(i < _records && "a word index stands inside its own run");
    return _r[i];
  }

 private:
  CURSIV_ALWAYS_INLINE static void fill(CstNode& n, TextOffset begin,
                                        TextOffset end, NodeCount extent,
                                        std::uint32_t element, bool hidden,
                                        bool recovered) {
    n.begin = begin;
    n.end = end;
    n.subtreeSize = extent;
    n.setEngine(element);
    n.setHidden(hidden);
    n.setRecovered(recovered);
  }

  template <bool Roomed = false>
  CURSIV_ALWAYS_INLINE void put(TextOffset begin, TextOffset end,
                                NodeCount extent, std::uint32_t element,
                                bool hidden, bool recovered) {
    if (!Roomed && room() == 0) [[unlikely]]
      makeRoom(_records + 1);
    assert(room() != 0);
    fill(_r[_records++], begin, end, extent, element, hidden, recovered);
  }
  // The room's end, or sooner where a stop is watched.
  void rearm() {
    _mark = _stop != nullptr && _cap - _records > kWatchedRecords
                ? _records + kWatchedRecords
                : _cap;
  }
  // The one id-space check: every writer grows
  // through here, to what the whole text takes at the density read so far, and
  // to the double without one.
  void grow(std::size_t need) {
    if (need > kMaxRecords) [[unlikely]]
      throw std::overflow_error("cursiv: CST exceeds the node-id space");
    std::size_t want = _cap == 0 ? 64 : _cap * 2;
    if (const TextOffset read = _records == 0 ? 0 : _r[_records - 1].end;
        _reserveHint > _cap && read != 0) {
      // Forecast from the observed density, a quarter more at least. On 32-bit
      // targets grow past 16 MiB in steps.
      const double whole =
          _records *
          std::max(1.25, 1.125 * static_cast<double>(_reserveHint) / read);
      std::size_t most = _reserveHint;
      if constexpr (sizeof(std::size_t) == 4)
        most = std::min(
            most, std::max(want, (std::size_t{16} << 20) / sizeof(CstNode)));
      want =
          static_cast<std::size_t>(std::min(static_cast<double>(most), whole));
    }
    reallocate(want < need ? need : want < kMaxRecords ? want : kMaxRecords);
  }
  // It never zeroes: only the records already written are carried over, the
  // rest is room.
  void reallocate(std::size_t cap) {
    auto made = std::make_unique_for_overwrite<CstNode[]>(cap);
    if (_records != 0)
      std::memcpy(made.get(), _r.get(), _records * sizeof(CstNode));
    _r = std::move(made);
    _cap = cap;
    rearm();
  }

  // `kNoNode` is no record, and a count is stated as an id too.
  static constexpr std::size_t kByBytes =
      std::numeric_limits<std::size_t>::max() / sizeof(CstNode);
  static constexpr std::size_t kMaxRecords =
      kByBytes < kNoNode - 1 ? kByBytes : kNoNode - 1;
  // About a millisecond of parsing between two reads of a watched stop.
  static constexpr std::size_t kWatchedRecords = 64 * 1024;

  std::unique_ptr<CstNode[]> _r;
  std::size_t _cap = 0;
  // Where a write leaves the per-record path: `_cap`, or the next read of
  // the watched stop.
  std::size_t _mark = 0;
  const CancellationToken* _stop = nullptr;
  NodeCount _records = 0;
  std::uint32_t _reserveHint = 0;
};

}  // namespace cursiv
