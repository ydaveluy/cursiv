#include "cursiv/engine/grammar/WritesOnce.hpp"

#include <algorithm>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>

#include "cursiv/engine/grammar/Refused.hpp"
#include "cursiv/engine/grammar/Worklist.hpp"
#include "cursiv/engine/parser/Bits.hpp"

namespace cursiv::engine::gen {

namespace {

class Check {
 public:
  Check(GrammarImage& image, const LowerDesc& desc) : _image(image) {
    for (const RowDesc* row : desc.rows)
      if (row->member && row->member->storage != detail::FieldStorage::vector &&
          _number.try_emplace(row->member, _names.size()).second)
        _names.push_back(row->member->name);
    if (_names.empty()) return;
    _todo.assign(1, 0);
    _queued.assign(1, true);
  }

  // A rule waits under the rules it meets first, and is read again when one it
  // calls is found to write more into the node it hands over.
  void run() {
    while (!_todo.empty()) {
      _rule = _todo.back();
      const std::size_t waiting = _todo.size();
      const ImageStageDesc& stage = _image.stage(_rule);
      Bits wrote = none_of();
      switch (stage.kind) {
        case ImageRuleKind::node:
          wrote = written(_image.node(*stage.body)).members;
          break;
        case ImageRuleKind::infix: {
          // Its node is its primary's, or one of its levels' with their
          // members written.
          const std::uint32_t primary = _image.rule(*stage.primary);
          wrote = made(primary);
          Bits operands = none_of();
          unsigned twice = none;
          for (const RowDesc* row : {stage.leftRow, stage.rightRow})
            if (const auto m = member(row); m != none && !add(operands, m))
              twice = m;
          for (const auto& level : stage.levels) {
            // A binary level writes both operands; a prefix or postfix level
            // builds its own node: its operand member, then its operator's.
            const Association group = level.group;
            const bool unary =
                group == Association::Prefix || group == Association::Postfix;
            const unsigned operand = member(level.operandRow);
            if (!unary && twice != none) refuse(twice, "twice");
            if (!unary) wrote.merge(operands);
            if (operand != none) wrote.set(operand);
            for (const auto& op : level.ops)
              if (const auto m = member(op.row); m != none) {
                if (unary ? m == operand : operands.test(m)) refuse(m, "twice");
                wrote.set(m);
              }
          }
          break;
        }
        default:
          break;
      }
      slot(_seen, _rule) = true;
      if (_todo.size() != waiting) continue;
      _todo.pop_back();
      _queued[_rule] = false;
      if (!known(_rule).merge(wrote)) continue;
      for (const std::uint32_t user : slot(_users, _rule)) schedule(user);
    }
  }

 private:
  // What an expression wrote into the node of the place it stands in;
  // `renewed` where that node is a new one from there on, `members` then
  // being the new one's and `first` what the node before it received.
  struct Wrote {
    Bits members, first;
    bool renewed = false;
  };

  template <class T>
  static T& slot(std::vector<T>& of, std::uint32_t index) {
    if (index >= of.size()) of.resize(index + 1);
    return of[index];
  }

  void schedule(std::uint32_t rule) {
    if (slot(_queued, rule)) return;
    slot(_queued, rule) = true;
    _todo.push_back(rule);
  }

  Bits none_of() const { return Bits(_names.size()); }
  static bool add(Bits& to, unsigned m) {
    const bool fresh = !to.test(m);
    to.set(m);
    return fresh;
  }
  Bits& known(std::uint32_t rule) {
    if (rule >= _made.size()) _made.resize(rule + 1, none_of());
    return _made[rule];
  }

  // What the node a rule hands over has written, as known so far; the rule
  // being read is read again when more is known.
  Bits made(std::uint32_t rule) {
    const ImageRuleKind kind = _image.stage(rule).kind;
    if (kind != ImageRuleKind::node && kind != ImageRuleKind::infix)
      return none_of();
    if (!slot(_seen, _rule)) {
      auto& users = slot(_users, rule);
      if (users.empty() || users.back() != _rule) users.push_back(_rule);
      if (!slot(_seen, rule)) schedule(rule);
    }
    return known(rule);
  }

  static constexpr unsigned none = ~0u;
  unsigned member(const RowDesc* row) const {
    const auto it = _number.find(row ? row->member : nullptr);
    return it != _number.end() ? it->second : none;
  }

  [[noreturn]] void refuse(unsigned m, std::string_view how) const {
    throw Refused(
        "rule " + std::string(_image.rules[_rule]->name) +
        " writes the member '" + std::string(_names[m]) + "' " +
        std::string(how) +
        ": a member that holds one value is written once into a node");
  }

  void check_overlap(const Bits& a, const Bits& b, std::string_view how) const {
    a.each([&](std::size_t m) {
      if (b.test(m)) refuse(static_cast<unsigned>(m), how);
    });
  }

  Wrote written(ImageId root) {
    const auto children = [&](ImageId id) {
      const auto& n = _image.nodes[id];
      // Conditions read without writing into the node.
      const auto count =
          n.kind == ImageKind::andOf || n.kind == ImageKind::notOf ? 0u
                                                                   : n.count;
      return std::span(_image.children).subspan(n.first, count);
    };
    _writes.clear();
    return postorder(root, _writes, children, [&](ImageId id, auto parts) {
      const auto& n = _image.nodes[id];
      const auto child = [&](std::uint32_t i) -> const Wrote& {
        return _writes.at(parts[i]);
      };
      Wrote out{none_of(), none_of()};
      switch (n.kind) {
        case ImageKind::ref:
          out.members = made(n.a);
          out.first = out.members;
          return out;
        case ImageKind::choice:
          // A new node from there on where every alternative opens one.
          out.renewed = n.count != 0;
          for (std::uint32_t i = 0; i < n.count; ++i) {
            const Wrote& alternative = child(i);
            out.members.merge(alternative.members);
            out.first.merge(alternative.first);
            out.renewed = out.renewed && alternative.renewed;
          }
          return out;
        case ImageKind::unordered:
          // Any two items can be neighbours in either order. Any item can
          // write first or last, and a required renewal separates the nodes.
          for (std::uint32_t i = 0; i < n.count; ++i) {
            const Wrote& part = child(i);
            check_overlap(out.members, part.first, "twice");
            check_overlap(out.first, part.members, "twice");
            out.members.merge(part.members);
            out.first.merge(part.first);
            out.renewed |= part.renewed;
          }
          return out;
        case ImageKind::repeat: {
          out = child(0);
          if (n.n > 1)
            check_overlap(out.members, out.first,
                          "at every turn of a repetition");
          out.renewed &= n.m != 0;
          return out;
        }
        case ImageKind::assign:
        case ImageKind::append:
        case ImageKind::flag: {
          // What the value is made of writes into its own node.
          if (n.kind == ImageKind::flag) out = child(0);
          if (const auto m = member(n.row); m != none) {
            if (!add(out.members, m)) refuse(m, "twice");
            if (!out.renewed) out.first.set(m);
          }
          return out;
        }
        case ImageKind::nest: {
          // The node so far goes into a member of a new one, which is written
          // from there on, until a nest in what it reads makes another.
          out = child(0);
          if (const auto m = member(n.row); m != none) {
            if (out.first.test(m)) refuse(m, "twice");
            if (!out.renewed) out.members.set(m);
          }
          out.renewed = true;
          out.first.clear();
          return out;
        }
        default:
          break;
      }
      // Anything else reads its parts one after the other.
      for (std::uint32_t i = 0; i < parts.size(); ++i) {
        const Wrote& part = child(i);
        check_overlap(part.first, out.members, "twice");
        if (!out.renewed) out.first.merge(part.first);
        if (part.renewed) {
          out.members = part.members;
          out.renewed = true;
          continue;
        }
        out.members.merge(part.members);
      }
      return out;
    });
  }

  GrammarImage& _image;
  std::unordered_map<ImageId, Wrote> _writes;
  std::unordered_map<const MemberDesc*, unsigned> _number;
  std::vector<std::string_view> _names;
  // Per rule: what the node it hands over has written, the rules that read
  // that, whether it was met, and whether it waits to be read.
  std::vector<Bits> _made;
  std::vector<std::vector<std::uint32_t>> _users;
  std::vector<char> _seen;
  std::vector<char> _queued;
  std::vector<std::uint32_t> _todo;
  std::uint32_t _rule = 0;
};

}  // namespace

void check_writes_once(GrammarImage& image, const LowerDesc& desc) {
  Check(image, desc).run();
}

}  // namespace cursiv::engine::gen
