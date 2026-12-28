#include "disk.h"

#include <algorithm>
#include <optional>

#include "../src/storage.h"

namespace parley {

void SimDisk::Step() {
  if (crash_after >= 0 && crash_after-- == 0) power_loss();
}

std::vector<std::string> SimDisk::List() {
  std::vector<std::string> names;
  for (const auto& [name, file] : files_) names.push_back(name);
  return names;
}

uint64_t SimDisk::Size(const std::string& file) {
  auto it = files_.find(file);
  return it == files_.end() ? 0 : it->second.current.size();
}

std::string SimDisk::Read(const std::string& file, uint64_t offset, uint64_t size) {
  auto it = files_.find(file);
  if (it == files_.end() || offset >= it->second.current.size()) return {};
  return it->second.current.substr(offset, size);
}

namespace {

void Overwrite(std::string* file, uint64_t offset, std::string_view data) {
  if (file->size() < offset + data.size()) file->resize(offset + data.size());
  file->replace(offset, data.size(), data);
}

}  // namespace

void SimDisk::Write(const std::string& file, uint64_t offset, std::string_view data) {
  Step();
  File& f = files_[file];
  Overwrite(&f.current, offset, data);
  f.pending.emplace_back(offset, data);
}

void SimDisk::Sync(const std::string& file) {
  Step();
  File& f = files_[file];
  for (const auto& [offset, data] : f.pending) Overwrite(&f.durable, offset, data);
  f.pending.clear();
}

void SimDisk::Remove(const std::string& file) {
  Step();
  files_.erase(file);
}

void SimDisk::Lose(std::mt19937_64* random) {
  uint64_t mood = (*random)() % 3;  // Nothing, some or all of it has reached the disk.
  for (auto& [name, f] : files_) {
    for (const auto& [offset, data] : f.pending) {
      for (uint64_t at = offset; at < offset + data.size();) {
        uint64_t next = std::min(offset + data.size(), (at / kSector + 1) * kSector);
        if (mood == 2 || (mood == 1 && (*random)() % 2 == 0)) {
          Overwrite(&f.durable, at, std::string_view(data).substr(at - offset, next - at));
        }
        at = next;
      }
    }
    f.pending.clear();
    f.current = f.durable;
  }
  crash_after = -1;
}

bool SimDisk::Rot(std::mt19937_64* random) {
  if (files_.empty()) return false;
  auto it = files_.begin();
  std::advance(it, (*random)() % files_.size());
  File& f = it->second;
  if (f.durable.empty()) return false;
  uint64_t sector = (*random)() % (f.durable.size() / kSector + 1);
  uint64_t begin = std::min<uint64_t>(sector * kSector, f.durable.size() - 1);
  uint64_t end = std::min<uint64_t>(begin + kSector, f.durable.size());
  bool whole = (*random)() % 2;
  for (uint64_t at = begin; at < end; ++at) {
    if (whole) f.durable[at] = static_cast<char>((*random)());
  }
  if (!whole)
    f.durable[begin + (*random)() % (end - begin)] ^= static_cast<char>(1 << (*random)() % 8);
  // A running node would only see it by reading the disk again.
  if (f.pending.empty()) f.current = f.durable;
  return true;
}

SimDisk SimDisk::Durable() const {
  SimDisk copy = *this;
  for (auto& [name, f] : copy.files_) {
    f.pending.clear();
    f.current = f.durable;
  }
  copy.crash_after = -1;
  return copy;
}

bool Survivable(const std::vector<const SimDisk*>& originals) {
  size_t n = originals.size();
  std::vector<Replica::Recovered> disks(n);
  for (size_t i = 0; i < n; ++i) {
    SimDisk disk = originals[i]->Durable();
    std::string snapshot;
    std::string error;
    if (!Storage::Open(&disk, &disks[i], &snapshot, &error)) return false;
  }
  auto last = [&](size_t i) { return disks[i].snapshot_index + disks[i].log.size(); };
  auto slot = [&](size_t i, Index index) -> const Slot* {
    if (index <= disks[i].snapshot_index || index > last(i)) return nullptr;
    return &disks[i].log[index - disks[i].snapshot_index - 1];
  };
  std::vector<Index> rebuilt(n);  // How far each node can get with the help of the others.
  for (size_t round = 0; round <= n * n; ++round) {
    for (size_t i = 0; i < n; ++i) {
      Index start = disks[i].snapshot_index;
      bool good = !disks[i].snapshot_damaged;
      for (size_t j = 0; j < n && !good; ++j) {
        // A log can be as long as that and still belong to a leader that lost out.
        const Slot* same = slot(j, start);
        bool agrees =
            disks[j].snapshot_index >= start || (same && same->term == disks[i].snapshot_term);
        good = rebuilt[j] >= start && agrees;
      }
      if (!good) continue;
      Index index = std::max(rebuilt[i], start);
      for (; const Slot* mine = slot(i, index + 1); ++index) {
        bool found = mine->data.has_value();
        for (size_t j = 0; j < n && !found; ++j) {
          const Slot* other = slot(j, index + 1);
          found = other && other->term == mine->term && other->data;
        }
        if (!found) break;
      }
      rebuilt[i] = index;
    }
  }
  for (size_t i = 0; i < n; ++i) {
    if (rebuilt[i] < last(i)) continue;
    auto place = [&](size_t j) {
      Term term = disks[j].log.empty() ? disks[j].snapshot_term : disks[j].log.back().term;
      return std::pair(term, last(j));
    };
    size_t votes = 0;
    for (size_t j = 0; j < n; ++j) votes += place(j) <= place(i);
    if (votes >= n / 2 + 1) return true;
  }
  return false;
}

}  // namespace parley
