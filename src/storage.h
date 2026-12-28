#pragma once

#include <optional>
#include <span>
#include <string>
#include <vector>

#include "disk.h"
#include "replica.h"
#include "types.h"

namespace parley {

// Keeps the ballot, the log and the last snapshot of a node on its disk, and tells apart what a
// crash left unfinished from what went bad later.
//
//   state     Term, vote and the number of the current generation, twice.
//   snap-G    A snapshot, with two copies of its header.
//   log-G     The data of the entries after it, one after the other.
//   index-G   A header for each entry with its term, place and checksum. Blocks of 64 headers
//             alternate with a copy of the same block.
//
// An entry is written to the log and synced before its header is written. So if there is a
// header but the data does not match it, the data was there once and has been damaged since. The
// header still says which entry it was, and another node can supply it. Nothing is lost by
// dropping an entry without a header, because nobody has been told that it was stored.
//
// A new snapshot starts a new generation, and the old files remain until the state names it.
class Storage {
 public:
  // Reads everything back. Returns nullopt, with the reason in *error, if the disk no longer
  // says what this node has promised. It must not take part any more then.
  static std::optional<Storage> Open(Disk* disk, Replica::Recovered* found, std::string* snapshot,
                                     std::string* error);

  // Everything is durable when these return.
  void Save(const Ballot& ballot);
  void Append(Index from, std::span<const Slot* const> entries);  // Replaces what was there.
  void Repair(Index index, const Slot& entry);
  void Reset(const Snapshot& snapshot, std::span<const Slot* const> log);

 private:
  struct Header {
    Index index = 0;
    Term term = 0;
    Term term_before = 0;
    uint64_t offset = 0;
    uint64_t size = 0;
    uint32_t checksum = 0;
  };

  explicit Storage(Disk* disk) : disk_(disk) {}

  static std::string EncodeHeader(const Header& header);
  static std::optional<Header> DecodeHeader(std::string_view bytes);
  static std::string Name(const char* kind, uint64_t generation);

  bool ReadState(std::string* error);
  void WriteState();
  bool ReadLog(Replica::Recovered* found, std::string* error);
  void WriteHeaders(std::span<const Header> headers);
  void AppendTo(Index from, Term before, std::span<const Slot* const> entries);

  Disk* disk_;
  Ballot ballot_;
  uint64_t sequence_ = 0;
  uint64_t generation_ = 0;

  Index base_ = 0;  // The index of the snapshot.
  Term base_term_ = 0;
  uint64_t end_ = 0;  // Of the log file.
  std::vector<Header> headers_;
};

}  // namespace parley
