#include "linear.h"

#include <algorithm>
#include <unordered_set>

namespace parley {

namespace {

struct Search {
  const std::vector<Operation>& ops;
  std::vector<char> done;
  size_t open;  // Answered operations that have no place yet.
  std::unordered_set<std::string> seen{};

  // `first` is the first operation without a place.
  bool From(size_t first, const Store& state) {
    if (open == 0) return true;
    while (done[first]) ++first;
    Result now = state.Get("");
    std::string key(done.begin() + static_cast<ptrdiff_t>(first), done.end());
    key.erase(key.find_last_not_of('\0') + 1);
    key += '\2' + std::to_string(first) + (now.ok ? '=' : '-') + now.value;
    if (!seen.insert(std::move(key)).second) return false;

    // Only operations that were called before the first answer can be next.
    uint64_t limit = Operation::kNever;
    for (size_t i = first; i < ops.size() && ops[i].called < limit; ++i) {
      if (!done[i]) limit = std::min(limit, ops[i].returned);
    }
    for (size_t i = first; i < ops.size() && ops[i].called <= limit; ++i) {
      if (done[i]) continue;
      Store next = state;
      Command command = ops[i].command;
      command.client = i + 1;
      Result result = next.Apply(command);
      bool answered = ops[i].returned != Operation::kNever;
      if (answered && (result.ok != ops[i].result.ok || result.value != ops[i].result.value)) {
        continue;
      }
      done[i] = 1;
      open -= answered;
      Store clean;
      if (Result value = next.Get(""); value.ok) {
        clean.Apply({0, 1, Command::Kind::kPut, "", value.value, ""});
      }
      if (From(first, clean)) return true;
      done[i] = 0;
      open += answered;
    }
    return false;
  }
};

}  // namespace

bool Linearizable(std::vector<Operation> ops) {
  std::ranges::sort(ops, {}, &Operation::called);
  size_t answered = 0;
  for (Operation& op : ops) {
    op.command.key.clear();
    op.command.number = 1;
    answered += op.returned != Operation::kNever;
  }
  Search search{ops, std::vector<char>(ops.size(), 0), answered};
  return search.From(0, Store());
}

}  // namespace parley
