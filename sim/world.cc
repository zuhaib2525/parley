#include "world.h"

#include <algorithm>
#include <cstdio>

#include "../src/codec.h"

namespace parley {

void SimDisk::Step() {
  if (crash_after >= 0 && crash_after-- == 0) throw Crash{};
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

void Statistics::operator+=(const Statistics& o) {
  operations += o.operations;
  entries += o.entries;
  elections += o.elections;
  crashes += o.crashes;
  crashes_while_writing += o.crashes_while_writing;
  partitions += o.partitions;
  rotten_sectors += o.rotten_sectors;
  starts_with_damage += o.starts_with_damage;
  messages += o.messages;
  messages_lost += o.messages_lost;
  virtual_seconds += o.virtual_seconds;
}

World::World(uint64_t seed, bool verbose) : random_(seed), verbose_(verbose) {
  uint32_t nodes = Chance(0.7) ? 3 : 5;
  servers_.resize(nodes);
  clients_.resize(2 + Pick(5));
  cut_.assign(nodes, std::vector<bool>(nodes, false));
  if (Chance(0.6)) loss_ = 0.1 * static_cast<double>(Pick(4)) / 3;
  if (Chance(0.4)) doubled_ = 0.05;
  if (Chance(0.5)) slow_ = 0.03;
  if (Chance(0.6)) rot_ = 0.5;
  if (Chance(0.5)) coup_ = 0.6;
  trouble_every_ = 200'000 + Pick(1'500'000);
  trouble_ends_ = 4'000'000 + Pick(16'000'000);
  options_.replica.nodes = nodes;
  options_.snapshot_every = Chance(0.7) ? 5 + Pick(60) : 100'000;
  options_.keep = Pick(20);
  // Entries that never travel apart hide bugs that depend on their order.
  if (Chance(0.6)) options_.replica.batch = 1 + Pick(4);
}

void World::Say(const std::string& what) {
  if (verbose_) std::printf("%9.3f  %s\n", static_cast<double>(now_) / 1e6, what.c_str());
}

std::optional<std::string> World::Run() {
  try {
    for (NodeId id = 0; id < servers_.size(); ++id) StartServer(id);
    for (uint64_t c = 0; c < clients_.size(); ++c) {
      At(Pick(500'000), [this, c] { NextOperation(c); });
    }
    At(trouble_every_, [this] { Trouble(); });
    At(trouble_ends_, [this] { Heal(); });
    // With all nodes up and connected, everything has to be answered soon.
    Time end = trouble_ends_ + 15'000'000;
    while (!events_.empty() && events_.top().time <= end) {
      Event event = events_.top();
      events_.pop();
      now_ = event.time;
      event.run();
    }
    CheckEnd();
  } catch (const Failure& failure) {
    return failure.what;
  }
  stats_.virtual_seconds = now_ / 1'000'000;
  return std::nullopt;
}

void World::StartServer(NodeId id) {
  Server& server = servers_[id];
  if (server.node) return;
  Node::Options options = options_;
  options.replica.id = id;
  options.replica.seed = random_();
  std::string error;
  auto send = [this](Message m) { Send(std::move(m)); };
  auto answer = [this, id](Response r) { Answer(id, r); };
  try {
    server.node = Node::Start(options, &server.disk, send, answer, &error);
  } catch (const Crash&) {
    return StopServer(id, true);
  }
  if (!server.node) throw Failure{"node " + std::to_string(id) + " cannot start: " + error};
  server.node->on_apply = [this, id](Index index, const Entry& entry) {
    OnApply(id, index, entry);
  };
  if (server.node->replica().damaged()) ++stats_.starts_with_damage;
  Say("node " + std::to_string(id) + " starts" +
      (server.node->replica().damaged() ? " with damage" : ""));
  server.tick = 7'000 + Pick(6'000);  // No two clocks run at the same speed.
  uint64_t life = ++server.life;
  At(now_ + server.tick, [this, id, life] { TickServer(id, life); });
}

void World::StopServer(NodeId id, bool while_writing) {
  Server& server = servers_[id];
  server.node.reset();
  server.disk.Lose(&random_);
  server.run_planned = false;
  server.paused_until = 0;
  ++server.life;
  ++stats_.crashes;
  stats_.crashes_while_writing += while_writing;
  Say("node " + std::to_string(id) + " crashes" + (while_writing ? " while writing" : ""));
  At(now_ + 10'000 + Pick(Chance(0.3) ? 5'000'000 : 500'000), [this, id] { StartServer(id); });
}

void World::Act(NodeId id, const std::function<void(Node&)>& action) {
  Server& server = servers_[id];
  action(*server.node);
  if (server.run_planned) return;
  server.run_planned = true;
  uint64_t life = server.life;
  // Other messages can arrive in the meantime and are then handled together.
  At(now_ + Pick(2'000), [this, id, life] {
    if (servers_[id].life == life) RunServer(id);
  });
}

void World::RunServer(NodeId id) {
  Server& server = servers_[id];
  server.run_planned = false;
  try {
    server.node->Run();
  } catch (const Crash&) {
    return StopServer(id, true);
  }
  CheckLeader(id);
}

void World::TickServer(NodeId id, uint64_t life) {
  if (servers_[id].life != life) return;
  if (now_ >= servers_[id].paused_until) Act(id, [](Node& node) { node.Tick(); });
  At(now_ + servers_[id].tick, [this, id, life] { TickServer(id, life); });
}

void World::Deliver(NodeId to, std::function<void(Node&)> action) {
  Server& server = servers_[to];
  if (!server.node) return;
  if (now_ < server.paused_until) {
    At(server.paused_until, [this, to, action = std::move(action)] { Deliver(to, action); });
    return;
  }
  Act(to, action);
}

void World::Send(Message m) {
  ++stats_.messages;
  std::string bytes = Encode(m);
  int copies = 1 + Chance(doubled_);
  for (int i = 0; i < copies; ++i) {
    if (cut_[m.from][m.to] || Chance(loss_)) {
      ++stats_.messages_lost;
      continue;
    }
    Time delay = 200 + Pick(4'000) + (Chance(slow_) ? Pick(1'500'000) : 0);
    At(now_ + delay, [this, from = m.from, to = m.to, bytes] {
      if (cut_[from][to]) return;
      Message message = *Decode(bytes);
      Deliver(to, [message](Node& node) { node.Receive(message); });
    });
  }
}

void World::NextOperation(uint64_t id) {
  Client& client = clients_[id];
  if (now_ >= trouble_ends_ + 5'000'000) return;
  Operation op;
  op.called = now_;
  op.command.client = id + 1;
  op.command.number = ++client.number;
  op.command.kind = static_cast<Command::Kind>(Pick(5));
  op.command.key = std::string(1, static_cast<char>('a' + Pick(3)));
  op.command.value = std::to_string(id) + "." + std::to_string(client.number) + " ";
  // A guess is more often right if it is about something this client has seen.
  if (op.command.kind == Command::Kind::kSwap && client.number > 1) {
    for (size_t i = history_.size(); i-- > 0;) {
      if (history_[i].command.client == id + 1 && history_[i].command.key == op.command.key) {
        op.command.expected = history_[i].result.value;
        break;
      }
    }
  }
  client.operation = history_.size();
  client.busy = true;
  history_.push_back(op);
  Try(id);
}

void World::Try(uint64_t id) {
  Client& client = clients_[id];
  uint64_t attempt = ++client.attempt;
  Command command = history_[client.operation].command;
  if (!Chance(loss_)) {
    At(now_ + 100 + Pick(3'000), [this, to = client.favourite, command] {
      Deliver(to, [command](Node& node) { node.Request(command); });
    });
  }
  At(now_ + 200'000 + Pick(800'000), [this, id, attempt] {
    if (!clients_[id].busy || clients_[id].attempt != attempt) return;
    clients_[id].favourite = static_cast<NodeId>(Pick(servers_.size()));
    Try(id);
  });
}

void World::Answer(NodeId, const Response& response) {
  if (Chance(loss_)) return;
  At(now_ + 100 + Pick(3'000), [this, response] {
    Client& client = clients_[response.client - 1];
    if (!client.busy || response.number != client.number) return;
    if (response.status == Response::Status::kDone) {
      history_[client.operation].returned = now_;
      history_[client.operation].result = response.result;
      client.busy = false;
      ++stats_.operations;
      At(now_ + 1 + Pick(Chance(0.1) ? 1'000'000 : 20'000),
         [this, id = response.client - 1] { NextOperation(id); });
      return;
    }
    client.favourite = response.leader != kNobody && Chance(0.8)
                           ? response.leader
                           : static_cast<NodeId>(Pick(servers_.size()));
    uint64_t attempt = ++client.attempt;
    At(now_ + Pick(50'000), [this, id = response.client - 1, attempt] {
      if (clients_[id].busy && clients_[id].attempt == attempt) Try(id);
    });
  });
}

void World::Trouble() {
  if (calm_) return;
  At(now_ + Pick(2 * trouble_every_), [this] { Trouble(); });
  NodeId id = static_cast<NodeId>(Pick(servers_.size()));
  Server& server = servers_[id];
  switch (Pick(8)) {
    case 0:
      if (server.node) StopServer(id, false);
      break;
    case 1:
    case 2:
      // Somewhere in the middle of its next writes.
      if (server.node) server.disk.crash_after = static_cast<int64_t>(Pick(12));
      break;
    case 3:
      for (NodeId i = 0; i < servers_.size(); ++i) {
        if (servers_[i].node) StopServer(i, false);
      }
      // A failure of the power supply may be more than that.
      for (NodeId i = 0; i < servers_.size(); ++i) {
        if (Chance(rot_)) Spoil(i);
      }
      break;
    case 4: {
      // Cuts the cluster in two, or a single direction of a single link.
      ++stats_.partitions;
      if (Chance(0.3)) {
        cut_[id][Pick(servers_.size())] = true;
      } else {
        std::vector<bool> side;
        for (size_t i = 0; i < servers_.size(); ++i) side.push_back(Chance(0.5));
        side[id] = !side[(id + 1) % side.size()];
        for (size_t i = 0; i < side.size(); ++i) {
          for (size_t j = 0; j < side.size(); ++j) cut_[i][j] = side[i] != side[j];
        }
      }
      Say("network cut");
      break;
    }
    case 5:
      for (auto& row : cut_) row.assign(row.size(), false);
      Say("network whole");
      break;
    case 6:
      server.paused_until = now_ + Pick(2'000'000);
      Say("node " + std::to_string(id) + " freezes");
      break;
    case 7:
      if (!Chance(rot_)) break;
      Spoil(id);
      break;
  }
}

void World::Spoil(NodeId id) {
  Server& server = servers_[id];
  for (int i = 0; i < 6; ++i) {
    SimDisk before = server.disk;
    if (!server.disk.Rot(&random_)) continue;
    // If the last good copy of something is gone, nobody can bring it back.
    if (!Survivable()) {
      server.disk = std::move(before);
      continue;
    }
    ++stats_.rotten_sectors;
    Say("disk of node " + std::to_string(id) + " rots");
  }
}

// Whether the disks, taken together, still hold everything that may have been committed: there
// has to be a node that can win an election once it has been given what it misses.
bool World::Survivable() {
  size_t n = servers_.size();
  std::vector<Replica::Recovered> disks(n);
  for (size_t i = 0; i < n; ++i) {
    SimDisk disk = servers_[i].disk.Durable();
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

void World::Heal() {
  Say("everything is repaired");
  calm_ = true;
  loss_ = doubled_ = slow_ = 0;
  for (auto& row : cut_) row.assign(row.size(), false);
  for (NodeId id = 0; id < servers_.size(); ++id) {
    servers_[id].disk.crash_after = -1;
    servers_[id].paused_until = 0;
    StartServer(id);
  }
}

void World::OnApply(NodeId id, Index index, const Entry& entry) {
  Agreed what{entry.term, Crc32c(entry.data), servers_[id].node->replica().term()};
  auto [it, first] = agreed_.insert({index, what});
  if (first) {
    ++stats_.entries;
  } else if (it->second.term != what.term || it->second.checksum != what.checksum) {
    throw Failure{"two nodes have applied different entries at " + std::to_string(index)};
  }
}

void World::CheckLeader(NodeId id) {
  const Replica& replica = servers_[id].node->replica();
  if (!replica.leads()) return;
  auto [it, first] = leaders_.insert({replica.term(), id});
  if (it->second != id) {
    throw Failure{"two leaders in term " + std::to_string(replica.term())};
  }
  if (!first) return;
  ++stats_.elections;
  Say("node " + std::to_string(id) + " leads in term " + std::to_string(replica.term()));
  // The first moments of a leader are the most delicate ones, so many do not survive them.
  // Those that fall silent first leave entries behind that nobody else has heard of.
  if (!calm_ && Chance(coup_)) {
    Time silent = Chance(0.4) ? 0 : Pick(8'000);
    At(now_ + silent, [this, id] {
      if (!calm_) cut_[id].assign(servers_.size(), true);
    });
    At(now_ + silent + Pick(Chance(0.5) ? 25'000 : 300'000), [this, id, life = servers_[id].life] {
      cut_[id].assign(servers_.size(), false);
      if (servers_[id].life == life && servers_[id].node && !calm_) StopServer(id, false);
    });
  }
  for (const auto& [index, what] : agreed_) {
    // A node that slept can still win an old term. It need not know what came after.
    if (what.when >= replica.term()) continue;
    if (index >= replica.first() && replica.TermAt(index) != what.term) {
      throw Failure{"the leader of term " + std::to_string(replica.term()) +
                    " lacks the committed entry " + std::to_string(index)};
    }
  }
}

void World::CheckEnd() {
  std::map<std::string, std::vector<Operation>> by_key;
  for (const Operation& op : history_) by_key[op.command.key].push_back(op);
  for (const auto& [key, operations] : by_key) {
    if (!Linearizable(operations))
      throw Failure{"the answers for key " + key + " contradict each other"};
  }
  for (const Client& client : clients_) {
    if (client.busy) throw Failure{"a client got no answer although everything works"};
  }
  const Node& first = *servers_[0].node;
  for (const Server& server : servers_) {
    if (server.node->applied() != first.applied()) throw Failure{"a node does not catch up"};
    for (const char* key : {"a", "b", "c"}) {
      Result mine = server.node->store().Get(key);
      Result other = first.store().Get(key);
      if (mine.ok != other.ok || mine.value != other.value) throw Failure{"the nodes differ"};
    }
  }
}

}  // namespace parley
