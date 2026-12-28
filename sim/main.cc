#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "world.h"

namespace {

constexpr const char* kUsage =
    "usage: parley-sim [--from SEED] [--runs N] [--threads N]   try seeds, stop at a failure\n"
    "       parley-sim --replay SEED                           show what happens in one\n";

}  // namespace

int main(int argc, char** argv) {
  uint64_t from = 1;
  uint64_t runs = 1000;
  unsigned threads = std::max(1u, std::thread::hardware_concurrency());
  for (int i = 1; i < argc; i += 2) {
    if (i + 1 == argc) return std::fputs(kUsage, stderr), 2;
    uint64_t value = std::strtoull(argv[i + 1], nullptr, 10);
    if (std::strcmp(argv[i], "--replay") == 0) {
      parley::World world(value, true);
      std::optional<std::string> failure = world.Run();
      std::printf("%s\n", failure ? failure->c_str() : "nothing went wrong");
      return failure ? 1 : 0;
    }
    if (std::strcmp(argv[i], "--from") == 0) {
      from = value;
    } else if (std::strcmp(argv[i], "--runs") == 0) {
      runs = value;
    } else if (std::strcmp(argv[i], "--threads") == 0) {
      threads = static_cast<unsigned>(value);
    } else {
      return std::fputs(kUsage, stderr), 2;
    }
  }

  auto began = std::chrono::steady_clock::now();
  std::atomic<uint64_t> next = 0;
  std::atomic<bool> stop = false;
  std::mutex mutex;
  parley::Statistics total;
  uint64_t done = 0;
  auto work = [&] {
    for (uint64_t i; !stop && (i = next++) < runs;) {
      parley::World world(from + i);
      std::optional<std::string> failure = world.Run();
      std::lock_guard lock(mutex);
      ++done;
      total += world.statistics();
      if (failure && !stop.exchange(true)) {
        std::printf("seed %llu: %s\n", static_cast<unsigned long long>(from + i), failure->c_str());
      }
    }
  };
  std::vector<std::thread> pool;
  for (unsigned i = 0; i < threads; ++i) pool.emplace_back(work);
  for (std::thread& thread : pool) thread.join();

  double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - began).count();
  auto show = [](const char* what, uint64_t n) {
    std::printf("%12llu %s\n", static_cast<unsigned long long>(n), what);
  };
  show("runs", done);
  show("operations answered", total.operations);
  show("entries agreed on", total.entries);
  show("elections", total.elections);
  show("crashes", total.crashes);
  show("of them in the middle of writing", total.crashes_while_writing);
  show("network cuts", total.partitions);
  show("sectors gone bad", total.rotten_sectors);
  show("starts with damaged data", total.starts_with_damage);
  show("messages", total.messages);
  show("of them lost", total.messages_lost);
  show("simulated seconds", total.virtual_seconds);
  std::printf("%12.1f real seconds\n", seconds);
  return stop ? 1 : 0;
}
