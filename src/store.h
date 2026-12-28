#pragma once

#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>

#include "types.h"

namespace parley {

struct Command {
  enum class Kind : uint8_t { kGet, kPut, kDelete, kAppend, kSwap };

  // A client numbers its commands, so that one that is sent again is not carried out again.
  uint64_t client = 0;
  uint64_t number = 0;
  Kind kind = Kind::kGet;
  std::string key;
  std::string value;
  std::string expected;  // kSwap writes only if this is the current value. No value counts as "".
};

struct Result {
  bool ok = false;  // Whether there was a value for kGet, or whether kSwap wrote.
  std::string value;
};

std::string Encode(const Command& command);
std::optional<Command> DecodeCommand(std::string_view bytes);

// The state that is replicated: keys with values, and the last result of each client.
class Store {
 public:
  Result Apply(const Command& command);
  Result Get(const std::string& key) const;

  std::string Save() const;
  bool Load(std::string_view bytes);
  size_t size() const { return values_.size(); }

 private:
  struct Session {
    uint64_t number = 0;
    Result result;
  };
  std::unordered_map<std::string, std::string> values_;
  std::map<uint64_t, Session> sessions_;
};

}  // namespace parley
