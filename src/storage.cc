#include "storage.h"

#include <algorithm>
#include <cassert>

#include "codec.h"

namespace parley {

namespace {

constexpr uint64_t kSector = 4096;
constexpr uint64_t kHeaderSize = 64;
constexpr uint64_t kPerBlock = kSector / kHeaderSize;
constexpr uint64_t kNowhere = ~uint64_t{0};
constexpr const char* kState = "state";

// Fixed-size records end in a checksum of the rest.
std::string Seal(Writer w, size_t size) {
  std::string bytes = w.Take();
  assert(bytes.size() <= size - 4);
  bytes.resize(size - 4);
  uint32_t crc = Crc32c(bytes);
  return bytes.append(reinterpret_cast<const char*>(&crc), 4);
}

bool Intact(std::string_view bytes, size_t size) {
  if (bytes.size() != size) return false;
  uint32_t crc;
  std::memcpy(&crc, bytes.data() + size - 4, 4);
  // A record of zeros must not pass, since that is what a hole in a file looks like.
  return crc == Crc32c(bytes.substr(0, size - 4)) &&
         bytes.find_first_not_of('\0') != std::string_view::npos;
}

bool Blank(std::string_view bytes) {
  return bytes.find_first_not_of('\0') == std::string_view::npos;
}

}  // namespace

std::string Storage::Name(const char* kind, uint64_t generation) {
  return std::string(kind) + "-" + std::to_string(generation);
}

std::string Storage::EncodeHeader(const Header& h) {
  Writer w;
  w.Put(h.index).Put(h.term).Put(h.term_before).Put(h.offset).Put(h.size);
  w.Put(h.checksum);
  return Seal(std::move(w), kHeaderSize);
}

std::optional<Storage::Header> Storage::DecodeHeader(std::string_view bytes) {
  if (!Intact(bytes, kHeaderSize)) return std::nullopt;
  Reader r(bytes);
  Header h;
  h.index = r.Get<Index>();
  h.term = r.Get<Term>();
  h.term_before = r.Get<Term>();
  h.offset = r.Get<uint64_t>();
  h.size = r.Get<uint64_t>();
  h.checksum = r.Get<uint32_t>();
  return h;
}

std::optional<Storage> Storage::Open(Disk* disk, Replica::Recovered* found, std::string* snapshot,
                                     std::string* error) {
  Storage s(disk);
  *found = {};
  snapshot->clear();
  if (!s.ReadState(error)) return std::nullopt;
  for (const std::string& file : disk->List()) {
    // Left over from a change of generations that did not finish.
    bool current = file == kState || file == Name("snap", s.generation_) ||
                   file == Name("log", s.generation_) || file == Name("index", s.generation_);
    if (!current) disk->Remove(file);
  }
  if (s.generation_ == 0) {
    s.Reset({}, {});
    return s;
  }

  std::string name = Name("snap", s.generation_);
  std::optional<Snapshot> header;
  uint64_t size = 0;
  uint32_t checksum = 0;
  for (uint64_t copy : {0, 1}) {
    std::string bytes = disk->Read(name, copy * kSector, kHeaderSize);
    if (!Intact(bytes, kHeaderSize)) continue;
    Reader r(bytes);
    r.Get<uint64_t>();
    header = Snapshot{r.Get<Index>(), r.Get<Term>(), {}};
    size = r.Get<uint64_t>();
    checksum = r.Get<uint32_t>();
  }
  if (!header) {
    *error = "both headers of the snapshot are damaged";
    return std::nullopt;
  }
  *snapshot = disk->Read(name, 2 * kSector, size);
  found->ballot = s.ballot_;
  found->snapshot_index = s.base_ = header->index;
  found->snapshot_term = s.base_term_ = header->term;
  if (snapshot->size() != size || Crc32c(*snapshot) != checksum) {
    found->snapshot_damaged = true;
    snapshot->clear();
  }
  if (!s.ReadLog(found, error)) return std::nullopt;
  return s;
}

bool Storage::ReadState(std::string* error) {
  std::string copies[2];
  bool intact[2];
  for (uint64_t copy : {0, 1}) {
    copies[copy] = disk_->Read(kState, copy * kSector, kHeaderSize);
    intact[copy] = Intact(copies[copy], kHeaderSize);
    if (!intact[copy]) continue;
    Reader r(copies[copy]);
    auto sequence = r.Get<uint64_t>();
    if (sequence <= sequence_) continue;
    sequence_ = sequence;
    ballot_.term = r.Get<Term>();
    ballot_.vote = r.Get<NodeId>();
    generation_ = r.Get<uint64_t>();
  }
  if (intact[0] && intact[1] && copies[0] == copies[1]) return true;
  if (!intact[0] && !intact[1]) {
    // The second copy is only written when the first one is safe. If there never was a second
    // one, this node has not done anything yet.
    if (Blank(copies[1])) return true;
    *error = "both copies of the term and vote are damaged";
    return false;
  }
  WriteState();
  return true;
}

void Storage::WriteState() {
  ++sequence_;
  Writer w;
  w.Put(sequence_).Put(ballot_.term).Put(ballot_.vote).Put(generation_);
  std::string bytes = Seal(std::move(w), kHeaderSize);
  // One after the other, so that a crash can only spoil one of them.
  for (uint64_t copy : {0, 1}) {
    disk_->Write(kState, copy * kSector, bytes);
    disk_->Sync(kState);
  }
}

void Storage::Save(const Ballot& ballot) {
  ballot_ = ballot;
  WriteState();
}

bool Storage::ReadLog(Replica::Recovered* found, std::string* error) {
  std::string name = Name("index", generation_);
  std::string log = Name("log", generation_);
  uint64_t slots = disk_->Size(name) / (2 * kSector) * kPerBlock + kPerBlock;
  std::vector<std::optional<Header>> all(slots);
  std::vector<bool> blank(slots);
  std::vector<bool> worn(slots);
  for (uint64_t block = 0; block * kPerBlock < slots; ++block) {
    std::string bytes = disk_->Read(name, block * 2 * kSector, 2 * kSector);
    bytes.resize(2 * kSector);
    for (uint64_t i = 0; i < kPerBlock; ++i) {
      uint64_t slot = block * kPerBlock + i;
      std::string_view one = std::string_view(bytes).substr(i * kHeaderSize, kHeaderSize);
      std::string_view two = std::string_view(bytes).substr(kSector + i * kHeaderSize, kHeaderSize);
      std::optional<Header> a = DecodeHeader(one);
      std::optional<Header> b = DecodeHeader(two);
      all[slot] = a ? a : b;
      // Both copies are written before anybody hears of the entry, so one blank copy means that
      // there was none. The other one may be damaged all the same, as the disk does not care.
      blank[slot] = !a && !b && (Blank(one) || Blank(two));
      worn[slot] = one != two;
    }
  }
  end_ = disk_->Size(log);

  Term term = base_term_;
  bool rewrite = false;
  for (uint64_t slot = 0; slot < slots && !blank[slot]; ++slot) {
    Header h;
    if (all[slot]) {
      h = *all[slot];
      // Left over from a log that has been replaced, or from a write that was not finished. If it
      // still fits what is before it, it is genuine, since index and term determine all of the
      // log up to there. Then there is no harm in keeping it.
      if (h.term_before != term) break;
    } else {
      // Both copies are gone. The next header knows the term, though.
      if (slot + 1 == slots || !all[slot + 1]) {
        *error = "both headers of the last entry are damaged";
        return false;
      }
      h.index = base_ + slot + 1;
      h.term = all[slot + 1]->term_before;
      h.term_before = term;
      h.offset = kNowhere;
      worn[slot] = true;
    }
    term = h.term;
    rewrite |= worn[slot];
    headers_.push_back(h);
    Slot entry{h.term, std::nullopt};
    if (h.offset != kNowhere) {
      std::string data = disk_->Read(log, h.offset, h.size);
      if (data.size() == h.size && Crc32c(data) == h.checksum) entry.data = std::move(data);
    }
    found->log.push_back(std::move(entry));
  }
  if (rewrite) WriteHeaders(headers_);
  return true;
}

void Storage::WriteHeaders(std::span<const Header> headers) {
  if (headers.empty()) return;
  std::string name = Name("index", generation_);
  while (!headers.empty()) {
    uint64_t slot = headers.front().index - base_ - 1;
    uint64_t place = slot % kPerBlock;
    size_t count = std::min<size_t>(headers.size(), kPerBlock - place);
    std::string bytes;
    for (const Header& h : headers.first(count)) bytes += EncodeHeader(h);
    uint64_t offset = slot / kPerBlock * 2 * kSector + place * kHeaderSize;
    disk_->Write(name, offset, bytes);
    disk_->Write(name, offset + kSector, bytes);
    headers = headers.subspan(count);
  }
  disk_->Sync(name);
}

void Storage::AppendTo(Index from, Term before, std::span<const Slot* const> entries) {
  std::string data;
  std::vector<Header> added;
  for (const Slot* entry : entries) {
    Header h;
    h.index = from + added.size();
    h.term = entry->term;
    h.term_before = before;
    h.offset = kNowhere;
    if (entry->data) {
      h.offset = end_ + data.size();
      h.size = entry->data->size();
      h.checksum = Crc32c(*entry->data);
      data += *entry->data;
    }
    before = h.term;
    added.push_back(h);
  }
  std::string log = Name("log", generation_);
  if (!data.empty()) {
    disk_->Write(log, end_, data);
    disk_->Sync(log);
    end_ += data.size();
  }
  WriteHeaders(added);
  headers_.insert(headers_.end(), added.begin(), added.end());
}

void Storage::Append(Index from, std::span<const Slot* const> entries) {
  assert(from > base_ && from <= base_ + headers_.size() + 1);
  headers_.resize(from - base_ - 1);
  AppendTo(from, headers_.empty() ? base_term_ : headers_.back().term, entries);
}

void Storage::Repair(Index index, const Slot& entry) {
  Header& h = headers_[index - base_ - 1];
  assert(h.term == entry.term && entry.data);
  std::string log = Name("log", generation_);
  bool moved = h.offset == kNowhere;
  if (moved) {
    h.offset = end_;
    h.size = entry.data->size();
    h.checksum = Crc32c(*entry.data);
    end_ += h.size;
  }
  assert(h.size == entry.data->size() && h.checksum == Crc32c(*entry.data));
  disk_->Write(log, h.offset, *entry.data);
  disk_->Sync(log);
  if (moved) WriteHeaders({&h, 1});
}

void Storage::Reset(const Snapshot& snapshot, std::span<const Slot* const> log) {
  uint64_t old = generation_++;
  std::string name = Name("snap", generation_);
  Writer w;
  // The generation is only there so that the header is never all zeros.
  w.Put(generation_).Put(snapshot.index).Put(snapshot.term).Put<uint64_t>(snapshot.data.size());
  w.Put(Crc32c(snapshot.data));
  std::string header = Seal(std::move(w), kHeaderSize);
  disk_->Write(name, 0, header);
  disk_->Write(name, kSector, header);
  if (!snapshot.data.empty()) disk_->Write(name, 2 * kSector, snapshot.data);
  disk_->Sync(name);

  base_ = snapshot.index;
  base_term_ = snapshot.term;
  end_ = 0;
  headers_.clear();
  AppendTo(base_ + 1, base_term_, log);
  WriteState();
  if (old == 0) return;
  for (const char* kind : {"snap", "log", "index"}) disk_->Remove(Name(kind, old));
}

}  // namespace parley
