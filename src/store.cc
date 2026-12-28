#include "store.h"

#include "codec.h"

namespace parley {

std::string Encode(const Command& c) {
  Writer w;
  w.Put(c.client).Put(c.number).Put(static_cast<uint8_t>(c.kind));
  return w.Put(c.key).Put(c.value).Put(c.expected).Take();
}

std::optional<Command> DecodeCommand(std::string_view bytes) {
  Reader r(bytes);
  Command c;
  c.client = r.Get<uint64_t>();
  c.number = r.Get<uint64_t>();
  auto kind = r.Get<uint8_t>();
  c.kind = static_cast<Command::Kind>(kind);
  c.key = r.GetString();
  c.value = r.GetString();
  c.expected = r.GetString();
  if (!r.done() || kind > static_cast<uint8_t>(Command::Kind::kSwap)) return std::nullopt;
  return c;
}

Result Store::Get(const std::string& key) const {
  auto it = values_.find(key);
  if (it == values_.end()) return {};
  return {true, it->second};
}

Result Store::Apply(const Command& c) {
  Session& session = sessions_[c.client];
  if (c.number <= session.number) return session.result;
  Result result{true, {}};
  switch (c.kind) {
    case Command::Kind::kGet:
      result = Get(c.key);
      break;
    case Command::Kind::kPut:
      values_[c.key] = c.value;
      break;
    case Command::Kind::kDelete:
      values_.erase(c.key);
      break;
    case Command::Kind::kAppend:
      values_[c.key] += c.value;
      break;
    case Command::Kind::kSwap: {
      Result now = Get(c.key);
      result = {now.value == c.expected, now.value};
      if (result.ok) values_[c.key] = c.value;
      break;
    }
  }
  session = {c.number, result};
  return result;
}

std::string Store::Save() const {
  Writer w;
  w.Put<uint64_t>(values_.size());
  for (const auto& [key, value] : values_) w.Put(key).Put(value);
  w.Put<uint64_t>(sessions_.size());
  for (const auto& [client, session] : sessions_) {
    w.Put(client).Put(session.number).Put(static_cast<uint8_t>(session.result.ok));
    w.Put(session.result.value);
  }
  return w.Take();
}

bool Store::Load(std::string_view bytes) {
  values_.clear();
  sessions_.clear();
  if (bytes.empty()) return true;
  Reader r(bytes);
  for (auto n = r.Get<uint64_t>(); n > 0 && r.ok(); --n) {
    std::string key = r.GetString();
    values_[std::move(key)] = r.GetString();
  }
  for (auto n = r.Get<uint64_t>(); n > 0 && r.ok(); --n) {
    Session& session = sessions_[r.Get<uint64_t>()];
    session.number = r.Get<uint64_t>();
    session.result.ok = r.Get<uint8_t>();
    session.result.value = r.GetString();
  }
  return r.done();
}

}  // namespace parley
