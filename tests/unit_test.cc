// What is easier to check directly than through the simulator.

#include <cstdio>
#include <cstdlib>
#include <random>

#include "../sim/linear.h"
#include "../sim/world.h"
#include "../src/codec.h"

namespace parley {
namespace {

#define CHECK(condition)                                                      \
  do {                                                                        \
    if (!(condition)) {                                                       \
      std::printf("%s:%d: %s is not true\n", __FILE__, __LINE__, #condition); \
      std::exit(1);                                                           \
    }                                                                         \
  } while (false)

void TestChecksum() {
  CHECK(Crc32c("123456789") == 0xe3069283);  // From RFC 3720.
  CHECK(Crc32c("") == 0);
}

void TestMessagesSurviveAndGarbageDoesNot() {
  Message m;
  m.type = Message::Type::kAppend;
  m.from = 1;
  m.to = 2;
  m.term = 7;
  m.index = 41;
  m.commit = 40;
  m.entries = {{6, "one"}, {7, ""}};
  std::string bytes = Encode(m);
  std::optional<Message> copy = Decode(bytes);
  CHECK(copy && Encode(*copy) == bytes && copy->entries[0].data == "one");
  for (size_t size = 0; size < bytes.size(); ++size) CHECK(!Decode(bytes.substr(0, size)));
  std::mt19937_64 random(1);
  for (int i = 0; i < 100'000; ++i) {
    std::string broken = bytes;
    for (int k = 0; k < 4; ++k) broken[random() % broken.size()] = static_cast<char>(random());
    Decode(broken);  // Must not crash or ask for absurd amounts of memory.
  }
}

Operation Op(uint64_t called, uint64_t returned, Command::Kind kind, std::string value, bool ok,
             std::string result) {
  return {called, returned, {0, 0, kind, "k", std::move(value), ""}, {ok, std::move(result)}};
}

void TestLinearizability() {
  using Kind = Command::Kind;
  constexpr uint64_t kNever = Operation::kNever;
  Operation put1 = Op(1, 2, Kind::kPut, "1", true, "");
  Operation put2 = Op(3, 6, Kind::kPut, "2", true, "");
  CHECK(Linearizable({put1, Op(3, 4, Kind::kGet, "", true, "1")}));
  CHECK(!Linearizable({put1, Op(3, 4, Kind::kGet, "", false, "")}));
  // Both values are fine while the second write is under way, but there is no way back.
  CHECK(Linearizable({put1, put2, Op(4, 5, Kind::kGet, "", true, "1")}));
  CHECK(Linearizable({put1, put2, Op(4, 5, Kind::kGet, "", true, "2")}));
  CHECK(!Linearizable(
      {put1, put2, Op(4, 5, Kind::kGet, "", true, "2"), Op(6, 7, Kind::kGet, "", true, "1")}));
  // Without an answer, a write may take effect late or never.
  Operation lost = Op(3, kNever, Kind::kPut, "2", false, "");
  CHECK(Linearizable(
      {put1, lost, Op(8, 9, Kind::kGet, "", true, "1"), Op(10, 11, Kind::kGet, "", true, "2")}));
  // Once each and not twice.
  Operation append = Op(3, kNever, Kind::kAppend, "x", false, "");
  CHECK(Linearizable({put1, append, Op(8, 9, Kind::kGet, "", true, "1x")}));
  CHECK(!Linearizable({put1, append, Op(8, 9, Kind::kGet, "", true, "1xx")}));
}

std::vector<const Slot*> Pointers(const std::vector<Slot>& slots) {
  std::vector<const Slot*> pointers;
  for (const Slot& slot : slots) pointers.push_back(&slot);
  return pointers;
}

std::string Describe(const Replica::Recovered& found) {
  std::string text = std::to_string(found.ballot.term) + "/" + std::to_string(found.ballot.vote);
  text += found.snapshot_damaged ? " !" : " ";
  text += std::to_string(found.snapshot_index);
  for (const Slot& slot : found.log) {
    text += " " + std::to_string(slot.term) + ":" + (slot.data ? *slot.data : "?");
  }
  return text;
}

// Runs a series of writes and pulls the plug before each of them. Afterwards the disk must hold
// the state before or after the operation that was interrupted, and nothing else.
void TestEveryCrash() {
  std::mt19937_64 random(3);
  std::vector<Slot> first = {{1, "a"}, {1, std::string(700, 'b')}, {2, ""}, {2, "d"}};
  std::vector<Slot> second = {{3, "e"}, {3, "f"}};
  std::vector<Slot> rest = {{3, "g"}, {3, "h"}};
  std::vector<Slot> third = {{4, "i"}, {4, "j"}, {4, "k"}};
  std::vector<std::function<void(Storage&)>> steps = {
      [&](Storage& s) { s.Save({2, 1}); },
      [&](Storage& s) { s.Append(1, Pointers(first)); },
      [&](Storage& s) { s.Save({3, 0}); },
      [&](Storage& s) { s.Append(3, Pointers(second)); },
      [&](Storage& s) { s.Reset({4, 3, "state"}, Pointers(rest)); },
      [&](Storage& s) { s.Append(5, Pointers(third)); },
  };
  auto read = [](SimDisk disk) {
    Replica::Recovered found;
    std::string snapshot;
    std::string error;
    std::optional<Storage> storage = Storage::Open(&disk, &found, &snapshot, &error);
    CHECK(storage);
    return Describe(found) + " " + snapshot;
  };
  int crashes = 0;
  for (int64_t at = 0;; ++at) {
    for (int repeat = 0; repeat < 200; ++repeat) {
      SimDisk disk;
      Replica::Recovered found;
      std::string snapshot;
      std::string error;
      std::optional<Storage> storage = Storage::Open(&disk, &found, &snapshot, &error);
      disk.crash_after = at;
      disk.power_loss = [] { throw Crash{}; };
      std::string before;
      std::string after;
      bool crashed = false;
      for (size_t i = 0; i < steps.size() && !crashed; ++i) {
        before = read(disk.Durable());
        SimDisk whole = disk.Durable();
        Replica::Recovered ignored;
        std::optional<Storage> other = Storage::Open(&whole, &ignored, &snapshot, &error);
        steps[i](*other);
        after = read(whole.Durable());
        try {
          steps[i](*storage);
        } catch (const Crash&) {
          crashed = true;
        }
      }
      if (!crashed) {
        CHECK(crashes > 2000);
        return;
      }
      ++crashes;
      disk.Lose(&random);
      std::string now = read(disk);
      if (now == before || now == after) continue;
      // An append may also have been finished in part. The log is then shorter than planned, but
      // what was there before and was not to be replaced has to be there still.
      now.pop_back();
      size_t same = 0;
      while (same < before.size() && before[same] == after[same]) ++same;
      CHECK(now.size() + 1 >= before.substr(0, same).rfind(' '));
      CHECK(before.starts_with(now) || after.starts_with(now));
    }
  }
}

void TestSameSeedSameWorld() {
  World one(42);
  World two(42);
  CHECK(!one.Run() && !two.Run());
  CHECK(one.statistics().messages == two.statistics().messages);
  CHECK(one.statistics().operations == two.statistics().operations);
}

}  // namespace
}  // namespace parley

int main() {
  parley::TestChecksum();
  parley::TestMessagesSurviveAndGarbageDoesNot();
  parley::TestLinearizability();
  parley::TestEveryCrash();
  parley::TestSameSeedSameWorld();
  std::printf("all good\n");
}
