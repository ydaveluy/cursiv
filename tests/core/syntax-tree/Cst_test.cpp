// The CST runtime alone, no grammar involved: postorder commit, subtree
// sizes and spans, growth, the parent inserted in front of trailing trivia,
// reverse navigation, what a move and a reset leave behind.

#include "cursiv/syntax-tree/Cst.hpp"

#include <cstddef>
#include <cstring>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#include "cursiv/Check.hpp"
#include "cursiv/grammar/ElementId.hpp"
#include "cursiv/syntax-tree/CstBuilder.hpp"
#include "cursiv/syntax-tree/CstLeaf.hpp"
#include "cursiv/syntax-tree/CstNode.hpp"
#include "cursiv/syntax-tree/CstRun.hpp"
#include "cursiv/syntax-tree/CstUtils.hpp"
#include "cursiv/syntax-tree/ParseDiagnostic.hpp"
#include "support/Throws.hpp"

namespace {

// `ab cd` as: Pair( Word[0,2), Space[2,3) hidden, Word[3,5) ). The element
// ids are 0, 1 and 2 and stay numbers here: what they name is the grammar's
// answer, and this test is about the tape.
void build_pair(cursiv::Cst& cst) {
  cursiv::CstRun& run = cursiv::CstBuilder(cst).stream();
  run.leaf(0, 2, 0);
  run.hidden(2, 3, 1);
  run.leaf(3, 5, 0);
  run.close(0, 5, 4, 2);
}

void basics() {
  cursiv::Cst cst{"ab cd"};
  build_pair(cst);

  CHECK(cst.size() == 4);
  CHECK(cst[3].subtreeSize == 4);  // the parent covers everything
  CHECK(cst[3].begin == 0 && cst[3].end == 5);
  CHECK(cst.childless(0) && cst.childless(2));
  CHECK(!cst.childless(3));
  CHECK(cst.text(0) == "ab");
  CHECK(cst.text(2) == "cd");
  CHECK(cst.text(3) == "ab cd");
  CHECK(cst[0].element() == 0 && cst[3].element() == 2);
  CHECK(cst.subtreeBegin(3) == 0);
  CHECK(cst.contains(3, 1));

  // The predicate bits: leaves are leaves, the trivia leaf is hidden, nothing
  // is recovered, the parent is neither.
  CHECK(cst.childless(0) && cst.childless(1) && cst.childless(2));
  CHECK(!cst.childless(3));
  CHECK(cst[1].isHidden() && !cst[0].isHidden() && !cst[3].isHidden());

  // Reverse children: last child first, hidden leaf included.
  std::vector<cursiv::NodeId> children;
  for (cursiv::NodeId id : cst.reverseChildren(3)) children.push_back(id);
  CHECK(children.size() == 3);
  CHECK(children[0] == 2 && children[1] == 1 && children[2] == 0);
}

// The run doubles as it grows, and every record written survives the moves.
void growth_keeps_the_records() {
  std::string big(20000, 'x');
  cursiv::Cst cst{std::string_view(big)};
  cursiv::CstRun& run = cursiv::CstBuilder(cst).stream();
  for (int i = 0; i < 10000; ++i)
    run.leaf(static_cast<cursiv::TextOffset>(i),
             static_cast<cursiv::TextOffset>(i + 1), 0);
  CHECK(cst.size() == 10000);
  CHECK(cst[0].begin == 0);
  CHECK(cst[9999].begin == 9999);
}

void a_large_document_is_reserved_for() {
  cursiv::Cst cst;
  cursiv::CstBuilder b(cst);
  b.stream().reserveRecords(0, std::size_t{72} << 20);
  b.stream().leaf(0, 1, 0);
  CHECK(cst.size() == 1);
}

void a_moved_or_settled_run_grows_again() {
  cursiv::CstRun run;
  run.reserveRecords(0, std::size_t{256} << 10);
  CHECK(run.records() == 0);
  cursiv::CstRun moved(std::move(run));
  run = std::move(moved);
  constexpr cursiv::NodeCount count = 1024 * 1024;
  for (cursiv::NodeCount i = 0; i < count; ++i) run.leaf(i, i + 1, 0);
  CHECK(run.records() == count);
  CHECK(run.at(0).begin == 0);
  CHECK(run.at(count / 2).end == count / 2 + 1);
  CHECK(run.at(count - 1).end == count);

  run.truncate(1);
  run.settle();
  CHECK(!run.room() && run.at(0).end == 1);
  run.leaf(1, 2, 0);
  CHECK(run.records() == 2 && run.at(0).end == 1 && run.at(1).end == 2);
  run.clear();
  run.settle();
  CHECK(run.empty() && !run.room());
  run.leaf(0, 1, 0);
  CHECK(run.records() == 1);
}

// A watched run reads the stop once per run of records, at the check that
// guards its capacity; the watch ends with its scope and never travels with a
// move.
void a_watched_run_answers_a_stop_within_a_run_of_records() {
  constexpr cursiv::NodeCount kRun = 64 * 1024;
  cursiv::CancellationTokenSource source;
  cursiv::CstRun run;
  run.reserveRecords(std::size_t{4} * kRun);
  cursiv::NodeCount written = 0;
  {
    cursiv::CstRun::Watch watch(run, source.get_token());
    for (; written < kRun / 2; ++written) run.leaf(written, written + 1, 0);
    source.request_stop();
    CHECK(support::throws<cursiv::OperationCancelled>([&] {
      for (; written < 4 * kRun; ++written) run.leaf(written, written + 1, 0);
    }));
  }
  CHECK(written <= kRun);

  // Unwatched again: the stop is no longer read, and the capacity still grows.
  for (cursiv::NodeCount i = 0; i < 4 * kRun; ++i) run.leaf(i, i + 1, 0);
  CHECK(run.records() == written + 4 * kRun);

  cursiv::CstRun watched;
  cursiv::CstRun::Watch watch(watched, source.get_token());
  cursiv::CstRun moved(std::move(watched));
  for (cursiv::NodeCount i = 0; i < 4 * kRun; ++i) moved.leaf(i, i + 1, 0);
  CHECK(moved.records() == 4 * kRun);
}

void entry_defaults() {
  cursiv::Cst cst{"ab cd"};
  build_pair(cst);
  // Entry binding is the parser's (a friend); a bare tree has none.
  CHECK(!cst.hasEntry());
  CHECK(!cst.accepted());
  CHECK(cst.entryRoot() == cursiv::kNoNode);
}

void moved_from_is_empty() {
  cursiv::Cst cst{"ab cd"};
  build_pair(cst);

  cursiv::Cst taken = std::move(cst);
  CHECK(taken.size() == 4);
  CHECK(taken.text(3) == "ab cd");

  CHECK(cst.size() == 0);
  CHECK(cst.text().empty());
  CHECK(!cst.hasEntry());
  CHECK(!cst.accepted());
  CHECK(cst.entryRoot() == cursiv::kNoNode);
  CHECK(cst.entryBegin() == 0);

  // Reusable afterwards: `reset` rebuilds the pool the move took away.
  cst.reset("zz");
  cursiv::CstBuilder(cst).stream().leaf(0, 2, 0);
  CHECK(cst.size() == 1 && cst.text(0) == "zz");

  // Move-assignment leaves the same state, and self-assignment is a no-op.
  cursiv::Cst sink;
  sink = std::move(cst);
  CHECK(sink.size() == 1 && cst.size() == 0);
  // Through an indirection: gcc rejects the literal self-move under
  // -Werror=self-move, and aliasing callers are exactly what the guard is for.
  const auto move_into = [](cursiv::Cst& to, cursiv::Cst& from) {
    to = std::move(from);
  };
  move_into(sink, sink);
  CHECK(sink.size() == 1 && sink.text(0) == "zz");
}

// A repair belongs to the tree until it is taken: it moves with the tree and
// goes with a reset.
void repairs_follow_the_tree() {
  cursiv::Cst cst{"ab cd"};
  cursiv::CstBuilder b(cst);
  b.noteRepair(cursiv::DiagnosticKind::Deleted, cursiv::kNoElement, 0, 2);
  CHECK(cst.recovered());

  cursiv::Cst taken = std::move(cst);
  CHECK(!cst.recovered() && b.takeRepairs().empty());
  cursiv::CstBuilder t(taken);
  const auto repairs = t.takeRepairs();
  CHECK(repairs.size() == 1 &&
        repairs[0].kind == cursiv::DiagnosticKind::Deleted);
  CHECK(taken.recovered() && t.takeRepairs().empty());

  // A work-bound note repairs nothing: it is kept, and the tree is
  // not recovered by it alone.
  cursiv::Cst bounded{"ab cd"};
  cursiv::CstBuilder w(bounded);
  w.noteRepair(cursiv::DiagnosticKind::Bounded, cursiv::kNoElement, 0, 5);
  CHECK(!bounded.recovered());
  w.noteRepair(cursiv::DiagnosticKind::Deleted, cursiv::kNoElement, 0, 2);
  CHECK(bounded.recovered() && w.takeRepairs().size() == 2);

  // A second parse on the same tree starts clean.
  t.noteRepair(cursiv::DiagnosticKind::Deleted, cursiv::kNoElement, 0, 2);
  taken.reset("zz");
  CHECK(!taken.recovered() && t.takeRepairs().empty());
  CHECK(taken.size() == 0 && taken.text() == "zz");

  // A repair equal to the one before is the same fault; one that names other
  // alternatives is another.
  cursiv::Cst closers{"ab"};
  cursiv::CstBuilder c(closers);
  const auto insert = [&c](std::vector<cursiv::ElementId> also) {
    c.noteRepair(cursiv::DiagnosticKind::Inserted, 1, 1, 1, std::move(also));
  };
  insert({2});
  insert({2});
  insert({3});
  const auto kept = c.takeRepairs();
  CHECK(kept.size() == 2 &&
        kept.back().also == std::vector<cursiv::ElementId>{3});
}

// The leaves are found from the records: the first ending past an offset, the
// one before a record and the next one, over parents, trivia and an empty
// record.
void leaves_are_found_from_the_records() {
  const std::string_view text = "ab cd ef";
  cursiv::Cst cst{text};
  {
    cursiv::CstRun& run = cursiv::CstBuilder(cst).stream();
    run.leaf(0, 2, 0);      // 0
    run.hidden(2, 3, 0);    // 1
    run.leaf(3, 5, 0);      // 2
    run.close(0, 5, 4, 0);  // 3, a parent
    run.hidden(5, 6, 0);    // 4, trailing trivia
    run.leaf(6, 6, 0);      // 5, an empty record
    run.leaf(6, 8, 0);      // 6
    run.close(6, 8, 3, 0);  // 7, a parent
  }
  CHECK(cst.size() == 8 && !cst.childless(3) && !cst.childless(7));
  CHECK(cst.leafAfter(0) == 0 && cst.leafAfter(1) == 0);
  CHECK(cst.leafAfter(2) == 1 && cst.leafAfter(3) == 2);
  CHECK(cst.leafAfter(5) == 4 && cst.leafAfter(6) == 6);
  CHECK(cst.leafAfter(8) == cst.size() && cst.leafAfter(99) == cst.size());
  CHECK(cst.leafBefore(4) == 2 && cst.leafBefore(6) == 5);
  CHECK(cst.leafBefore(cst.size()) == 6 && cst.leafBefore(1) == 0);
  CHECK(cst.nextLeaf(2) == 4 && cst.nextLeaf(4) == 5);
  CHECK(cst.nextLeaf(6) == cst.size());
  const cursiv::CstLeaf trivia = cst.asLeaf(4);
  CHECK(trivia.id == 4 && trivia.hidden && trivia.begin == 5 &&
        trivia.end == 6);
}

// The leaf at an offset holds its byte: hidden or not, never an empty one, and
// none in a gap or past the end.
void a_leaf_is_found_at_an_offset() {
  cursiv::Cst cst{"ab  cd ef"};
  CHECK(!cursiv::findLeafAtOffset(cst, 0));
  {
    cursiv::CstRun& run = cursiv::CstBuilder(cst).stream();
    run.leaf(0, 2, 0);      // 0, then a gap
    run.leaf(4, 4, 0);      // 1, an empty record
    run.leaf(4, 6, 0);      // 2
    run.close(0, 6, 4, 0);  // 3, a parent
    run.hidden(6, 7, 0);    // 4
    run.close(0, 9, 6, 0);  // 5, a parent past its last leaf
  }
  const auto at = [&](cursiv::TextOffset offset) {
    return cursiv::findLeafAtOffset(cst, offset).id;
  };
  CHECK(at(0) == 0 && at(1) == 0);
  CHECK(at(2) == cursiv::kNoNode && at(3) == cursiv::kNoNode);
  CHECK(at(4) == 2 && at(5) == 2 && at(6) == 4);
  CHECK(at(7) == cursiv::kNoNode && at(99) == cursiv::kNoNode);
}

}  // namespace

int main() {
  cursiv::test::countExpectations();
  basics();
  growth_keeps_the_records();
  a_large_document_is_reserved_for();
  a_moved_or_settled_run_grows_again();
  a_watched_run_answers_a_stop_within_a_run_of_records();
  entry_defaults();
  moved_from_is_empty();
  repairs_follow_the_tree();
  leaves_are_found_from_the_records();
  a_leaf_is_found_at_an_offset();
  return cursiv::test::report("Cst_test");
}
