#pragma once

#include <cstdint>
#include <map>
#include <string>
#include <string_view>
#include <vector>

namespace parley {

// The files of one node. What was written may be lost in a crash, wholly or by sectors, until
// Sync returns. Removing a file and creating one are durable by themselves.
class Disk {
 public:
  virtual ~Disk() = default;
  virtual std::vector<std::string> List() = 0;
  // Reads less than asked for at the end of the file, and nothing if there is no file.
  virtual std::string Read(const std::string& file, uint64_t offset, uint64_t size) = 0;
  virtual uint64_t Size(const std::string& file) = 0;
  virtual void Write(const std::string& file, uint64_t offset, std::string_view data) = 0;
  virtual void Sync(const std::string& file) = 0;
  virtual void Remove(const std::string& file) = 0;
};

// A directory. Any error ends the process, because after a failed fsync nobody knows what is on
// the disk. Finding out is what recovery is for.
class RealDisk : public Disk {
 public:
  explicit RealDisk(std::string directory);
  ~RealDisk() override;
  std::vector<std::string> List() override;
  std::string Read(const std::string& file, uint64_t offset, uint64_t size) override;
  uint64_t Size(const std::string& file) override;
  void Write(const std::string& file, uint64_t offset, std::string_view data) override;
  void Sync(const std::string& file) override;
  void Remove(const std::string& file) override;

 private:
  int Open(const std::string& file, bool create);

  std::string directory_;
  int lock_ = -1;
  std::map<std::string, int> open_;
};

}  // namespace parley
