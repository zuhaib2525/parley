#pragma once

#include <cstdint>
#include <functional>
#include <map>
#include <random>
#include <string>
#include <vector>

#include "../src/disk.h"

namespace parley {

// Keeps in mind what has been synced. A crash decides about the rest sector by sector.
class SimDisk : public Disk {
 public:
  static constexpr uint64_t kSector = 512;

  std::vector<std::string> List() override;
  std::string Read(const std::string& file, uint64_t offset, uint64_t size) override;
  uint64_t Size(const std::string& file) override;
  void Write(const std::string& file, uint64_t offset, std::string_view data) override;
  void Sync(const std::string& file) override;
  void Remove(const std::string& file) override;

  void Lose(std::mt19937_64* random);
  // Damages a random sector. Returns false if there is nothing to damage.
  bool Rot(std::mt19937_64* random);
  SimDisk Durable() const;

  // The number of writes, syncs and removals until power_loss is called. Negative for never.
  int64_t crash_after = -1;
  std::function<void()> power_loss;

 private:
  struct File {
    std::string durable;
    std::string current;
    std::vector<std::pair<uint64_t, std::string>> pending;
  };
  void Step();
  std::map<std::string, File> files_;
};

// Whether the disks, taken together, still hold everything that may have been committed: there
// has to be a node that can win an election once it has been given what it misses.
bool Survivable(const std::vector<const SimDisk*>& disks);

}  // namespace parley
