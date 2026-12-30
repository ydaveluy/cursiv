#include "cursiv/grammar/GrammarSource.hpp"

#include <algorithm>
#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

namespace cursiv {

std::string GrammarSource::ruleClosure(std::string_view name,
                                       const CancellationToken& token) const {
  throwIfCancelled(token);
  const auto first = std::ranges::find(rules, name, &Rule::name);
  if (first == rules.end()) return {};
  std::vector queue{static_cast<std::size_t>(first - rules.begin())};
  std::vector<bool> seen(rules.size());
  seen[queue.front()] = true;
  std::string out;
  for (std::size_t i = 0; i < queue.size(); ++i) {
    throwIfCancelled(token);
    const Rule& rule = rules[queue[i]];
    if (!out.empty()) out += '\n';
    out += rule.text;
    for (const std::size_t reached : rule.dependencies) {
      if (seen[reached]) continue;
      seen[reached] = true;
      queue.push_back(reached);
    }
  }
  return out;
}

}  // namespace cursiv
