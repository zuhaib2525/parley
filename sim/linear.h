#pragma once

#include <cstdint>
#include <limits>
#include <string>
#include <vector>

#include "../src/store.h"

namespace parley {

// What one client asked for and what it was told. Times are those of the client.
struct Operation {
  static constexpr uint64_t kNever = std::numeric_limits<uint64_t>::max();
  uint64_t called = 0;
  uint64_t returned = kNever;  // Without an answer it may have happened at any time, or not at all.
  Command command;
  Result result;
};

// Whether there is an order of the operations on one key that respects their times and in which
// every answer is right. This is the search of Wing and Gong with the cache of Lowe.
bool Linearizable(std::vector<Operation> operations);

}  // namespace parley
