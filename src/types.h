#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace parley {

using NodeId = uint32_t;
using Term = uint64_t;
using Index = uint64_t;

inline constexpr NodeId kNobody = ~NodeId{0};

struct Entry {
  Term term = 0;
  std::string data;  // Empty for the entry with which a leader starts its term.
};

// An entry as a replica remembers it. When the disk lost the data, the term is still known, and
// index and term together say exactly which data it was.
struct Slot {
  Term term = 0;
  std::optional<std::string> data;
};

struct Snapshot {
  Index index = 0;
  Term term = 0;
  std::string data;
};

struct Ballot {
  Term term = 0;
  NodeId vote = kNobody;
};

struct Message {
  enum class Type : uint8_t {
    kPreVote,
    kPreVoteReply,
    kVote,
    kVoteReply,
    kAppend,
    kAppendReply,
    kSnapshot,  // From the leader or, after a Fetch, from anybody.
    kFetch,     // Asks for an entry, or for a snapshot if index is 0.
    kFetched,
  };

  Type type = Type::kAppend;
  NodeId from = 0;
  NodeId to = 0;
  Term term = 0;

  // The last entry for votes, the entry before the first one for kAppend, and the last entry
  // that is safely stored for kAppendReply.
  Index index = 0;
  Term index_term = 0;

  Index commit = 0;
  uint64_t probe = 0;  // Proves to a leader that it was still in office. See Replica::Read.
  bool ok = false;
  Index hint = 0;     // Where to continue after a kAppend that did not fit.
  Index damaged = 0;  // The first entry that has to be sent again.
  bool wants_snapshot = false;
  std::vector<Entry> entries;
  std::string snapshot;
};

}  // namespace parley
