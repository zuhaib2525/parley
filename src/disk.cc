#include "disk.h"

#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>

namespace parley {

namespace {

[[noreturn]] void Fail(const char* what, const std::string& file) {
  std::fprintf(stderr, "parley: cannot %s %s: %s\n", what, file.c_str(), std::strerror(errno));
  std::exit(1);
}

void Flush(int fd, const std::string& file) {
#ifdef __APPLE__
  // On macOS, fsync leaves the data in the cache of the drive.
  if (fcntl(fd, F_FULLFSYNC) == 0) return;
  if (fsync(fd) != 0) Fail("sync", file);
#else
  if (fdatasync(fd) != 0) Fail("sync", file);
#endif
}

}  // namespace

RealDisk::RealDisk(std::string directory) : directory_(std::move(directory)) {
  std::filesystem::create_directories(directory_);
  lock_ = open(directory_.c_str(), O_RDONLY | O_CLOEXEC);
  if (lock_ < 0) Fail("open", directory_);
  if (flock(lock_, LOCK_EX | LOCK_NB) != 0) Fail("lock", directory_);
}

RealDisk::~RealDisk() {
  for (const auto& [file, fd] : open_) close(fd);
  close(lock_);
}

int RealDisk::Open(const std::string& file, bool create) {
  if (auto it = open_.find(file); it != open_.end()) return it->second;
  std::string path = directory_ + "/" + file;
  int fd = open(path.c_str(), O_RDWR | O_CLOEXEC);
  if (fd < 0 && errno == ENOENT) {
    if (!create) return -1;
    fd = open(path.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0644);
    if (fd >= 0 && fsync(lock_) != 0) Fail("sync", directory_);
  }
  if (fd < 0) Fail("open", path);
  return open_[file] = fd;
}

std::vector<std::string> RealDisk::List() {
  std::vector<std::string> files;
  for (const auto& item : std::filesystem::directory_iterator(directory_)) {
    files.push_back(item.path().filename().string());
  }
  return files;
}

uint64_t RealDisk::Size(const std::string& file) {
  int fd = Open(file, false);
  struct stat info;
  if (fd < 0) return 0;
  if (fstat(fd, &info) != 0) Fail("examine", file);
  return static_cast<uint64_t>(info.st_size);
}

std::string RealDisk::Read(const std::string& file, uint64_t offset, uint64_t size) {
  int fd = Open(file, false);
  if (fd < 0) return {};
  std::string data(size, '\0');
  size_t done = 0;
  while (done < size) {
    ssize_t n = pread(fd, data.data() + done, size - done, static_cast<off_t>(offset + done));
    if (n < 0 && errno == EINTR) continue;
    // A sector that cannot be read is as good as one with a wrong checksum.
    if (n < 0 && errno == EIO) break;
    if (n < 0) Fail("read", file);
    if (n == 0) {
      data.resize(done);
      break;
    }
    done += static_cast<size_t>(n);
  }
  return data;
}

void RealDisk::Write(const std::string& file, uint64_t offset, std::string_view data) {
  int fd = Open(file, true);
  while (!data.empty()) {
    ssize_t n = pwrite(fd, data.data(), data.size(), static_cast<off_t>(offset));
    if (n < 0 && errno == EINTR) continue;
    if (n < 0) Fail("write", file);
    data.remove_prefix(static_cast<size_t>(n));
    offset += static_cast<uint64_t>(n);
  }
}

void RealDisk::Sync(const std::string& file) { Flush(Open(file, true), file); }

void RealDisk::Remove(const std::string& file) {
  if (auto it = open_.find(file); it != open_.end()) {
    close(it->second);
    open_.erase(it);
  }
  if (unlink((directory_ + "/" + file).c_str()) != 0 && errno != ENOENT) Fail("remove", file);
  if (fsync(lock_) != 0) Fail("sync", directory_);
}

}  // namespace parley
