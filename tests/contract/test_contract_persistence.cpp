// Fabric Evolution — the epoch journal and the files under it.
// Copyright 2026 Summon Software Labs.
// Licensed under the Apache License, Version 2.0.

#include "contract/world.hpp"

namespace fabric::evolution {
namespace {

EpochEvent event(std::uint64_t at_ms) {
  EpochEvent out;
  out.shard = *ShardId::parse("shard-0");
  out.epoch = EpochNumber::from_value(1);
  out.generation = Generation::from_value(1);
  out.at_ms = at_ms;
  return out;
}

void cut_tail(const std::string& path) {
  std::filesystem::resize_file(path, std::filesystem::file_size(path) - 3);
}

}  // namespace

FABRIC_TEST(persistence, events_behind_a_damaged_tail_are_readable_again) {
  test::TempDir directory("contract");
  const std::string path = directory.sub("epochs.fxr");
  EpochLog first(path);
  FABRIC_CHECK_OK(first.append(event(1)));
  FABRIC_CHECK_OK(first.append(event(2)));
  cut_tail(path);
  EpochLog second(path);
  FABRIC_CHECK_OK(second.replay());
  FABRIC_CHECK(second.tail_damaged());
  FABRIC_CHECK_OK(second.append(event(3)));
  EpochLog third(path);
  FABRIC_CHECK_OK(third.replay());
  FABRIC_CHECK_EQ(third.size(), static_cast<std::size_t>(2));
  FABRIC_CHECK_EQ(third.events().back().at_ms, static_cast<TimestampMs>(3));
}

FABRIC_TEST(persistence, a_journal_that_cannot_be_shortened_still_takes_events) {
  test::TempDir directory("contract");
  const std::string path = directory.sub("epochs.fxr");
  EpochLog log(path, 1);
  contract::Blocked blocked(path);
  FABRIC_CHECK_OK(log.append(event(1)));
  FABRIC_CHECK_OK(log.append(event(2)));
  FABRIC_CHECK_OK(log.append(event(3)));
}

FABRIC_TEST(persistence, a_replay_leaves_the_retained_events_in_the_file) {
  test::TempDir directory("contract");
  const std::string path = directory.sub("epochs.fxr");
  EpochLog writer(path, 100);
  for (std::uint64_t index = 1; index <= 10; ++index) {
    FABRIC_CHECK_OK(writer.append(event(index)));
  }
  EpochLog reader(path, 4);
  FABRIC_CHECK_OK(reader.replay());
  FABRIC_CHECK_EQ(reader.size(), static_cast<std::size_t>(4));
  const auto stored = read_records(path);
  FABRIC_CHECK_OK(stored);
  FABRIC_CHECK_EQ(stored.value().records.size(), static_cast<std::size_t>(4));
}

FABRIC_TEST(persistence, an_unreadable_record_is_not_replaced_by_an_older_one) {
  test::TempDir directory("contract");
  const std::string path = directory.sub("record.fxi");
  FABRIC_CHECK_OK(write_integrity_file(path, "first", true));
  FABRIC_CHECK_OK(write_integrity_file(path, "second", true));
  // Something is there that cannot be opened as a file. That is not damage.
  std::filesystem::remove(path);
  std::filesystem::create_directory(path);
  const auto recovered = read_integrity_file_with_recovery(path, true);
  std::filesystem::remove(path);
  FABRIC_CHECK(!recovered.ok());
}

FABRIC_TEST(persistence, a_log_may_be_larger_than_one_integrity_file) {
  test::TempDir directory("contract");
  const std::string path = directory.sub("records.fxr");
  const std::string record(kMaxRecordBytes, 'r');
  for (int index = 0; index < 9; ++index) {
    FABRIC_CHECK_OK(append_record(path, record));
  }
  const auto stored = read_records(path);
  FABRIC_CHECK_OK(stored);
  FABRIC_CHECK_EQ(stored.value().records.size(), static_cast<std::size_t>(9));
}

}  // namespace fabric::evolution
