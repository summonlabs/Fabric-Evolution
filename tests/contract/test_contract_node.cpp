// Fabric Evolution — what a component stores, and what it answers for.
// Copyright 2026 Summon Software Labs.
// Licensed under the Apache License, Version 2.0.

#include <fstream>

#include "contract/world.hpp"

namespace fabric::evolution {
namespace {

using contract::Blocked;
using contract::fields;
using contract::token_of;
using contract::Unit;
using contract::unit_options;

struct Bench {
  contract::TestClock clock;
  test::TempDir directory{"contract"};
  Unit unit;

  explicit Bench(std::uint32_t schema = 1)
      : unit(clock, unit_options(directory, "node-a", "1.0.0", schema)) {
    unit.open();
  }
  void own(std::uint64_t generation = 1) { FABRIC_CHECK_OK(unit.grant(generation, token_of(generation))); }
  void reopen() {
    unit.close();
    unit.open();
  }
  std::string value(const std::string& key) { return unit.node().read_state(key).value_or("<absent>"); }
  Json records_since(std::uint64_t from) {
    auto answer = unit.ask("node.read_since", fields({{"from_lsn", Json(from)}, {"max_records", Json(512)}}));
    FABRIC_CHECK_OK(answer);
    return answer.take();
  }
};

void damage(const std::string& path) {
  std::fstream stream(path, std::ios::in | std::ios::out | std::ios::binary);
  stream.seekp(-2, std::ios::end);
  stream.put('\x5A');
}

}  // namespace

FABRIC_TEST(node, a_damaged_state_file_stops_the_boot_despite_its_older_copy) {
  Bench bench;
  bench.own();
  FABRIC_CHECK_OK(bench.unit.write("region", "first"));
  FABRIC_CHECK_OK(bench.unit.write("region", "second"));
  bench.unit.close();
  damage(bench.unit.file("state.fxi"));
  FABRIC_CHECK_ERR(bench.unit.try_open(), ErrorCode::IntegrityFailure);
}

FABRIC_TEST(node, a_missing_state_file_is_not_a_fresh_component) {
  Bench bench;
  bench.own();
  FABRIC_CHECK_OK(bench.unit.write("region", "stored"));
  bench.unit.close();
  std::filesystem::remove(bench.unit.file("state.fxi"));
  FABRIC_CHECK_ERR(bench.unit.try_open(), ErrorCode::IntegrityFailure);
}

FABRIC_TEST(node, a_state_with_many_fields_boots_again) {
  Bench bench;
  Unit source(bench.clock, unit_options(bench.directory, "node-s"));
  source.open();
  FABRIC_CHECK_OK(source.grant(1, token_of(1)));
  FABRIC_CHECK_OK(bench.unit.prepare(source));
  StateDocument document(SchemaVersion::from_value(1));
  Json content = Json::object();
  for (int index = 0; index < 66000; ++index) {
    content.set("k" + std::to_string(index), Json("v"));
  }
  const Json header =
      fields({{"schema", Json(1)}, {"lsn", Json(5)}, {"fields", content}});
  const Json image = fields({{"id", Json(1)},
                             {"lsn", Json(5)},
                             {"schema", Json(1)},
                             {"digest", Json(sha256(header.dump()).to_hex())},
                             {"fields", content}});
  FABRIC_CHECK_OK(bench.unit.install(image));
  bench.reopen();
  FABRIC_CHECK_EQ(bench.value("k65999"), std::string("v"));
}

FABRIC_TEST(node, a_refused_write_leaves_no_trace) {
  Bench bench;
  bench.own();
  FABRIC_CHECK_OK(bench.unit.write("region", "stored"));
  {
    Blocked blocked(bench.unit.file("state.fxi"));
    FABRIC_CHECK(!bench.unit.write("region", "refused").ok());
  }
  FABRIC_CHECK_EQ(bench.value("region"), std::string("stored"));
  FABRIC_CHECK_EQ(bench.unit.node().lsn().value(), static_cast<std::uint64_t>(1));
  FABRIC_CHECK_OK(bench.unit.write("zone", "accepted"));
  bench.reopen();
  const Json answer = bench.records_since(1);
  FABRIC_CHECK_EQ(answer.find("records")->size(), static_cast<std::size_t>(1));
  FABRIC_CHECK_EQ(json_string_or(answer.find("records")->at(0), "value", ""), std::string("accepted"));
}

FABRIC_TEST(node, a_refused_grant_confers_nothing) {
  Bench bench;
  {
    Blocked blocked(bench.unit.file("state.fxi"));
    FABRIC_CHECK(!bench.unit.grant(1, token_of(1)).ok());
  }
  FABRIC_CHECK(!bench.unit.node().report().has_authority);
}

FABRIC_TEST(node, an_older_grant_does_not_replace_a_newer_one) {
  Bench bench;
  bench.own(5);
  FABRIC_CHECK_ERR(bench.unit.grant(4, token_of(4)), ErrorCode::StaleGeneration);
  FABRIC_CHECK_EQ(bench.unit.node().report().generation.value(), static_cast<std::uint64_t>(5));
}

FABRIC_TEST(node, a_fence_outdates_the_grant_that_is_still_on_its_way) {
  Bench bench;
  bench.own(1);
  FABRIC_CHECK_OK(bench.unit.ask("node.fence", fields({{"handoff", Json(1)},
                                                       {"fence_id", Json(1)},
                                                       {"target", to_json(bench.unit.node().incarnation())},
                                                       {"epoch", Json(1)},
                                                       {"generation", Json(2)}})));
  FABRIC_CHECK(!bench.unit.grant(1, token_of(1)).ok());
  FABRIC_CHECK(!bench.unit.node().report().has_authority);
  bench.own(3);
}

FABRIC_TEST(node, a_grant_for_an_earlier_incarnation_is_refused) {
  Bench bench;
  const Json earlier = to_json(bench.unit.node().incarnation());
  bench.reopen();
  FABRIC_CHECK_ERR(bench.unit.ask("node.grant_authority",
                                  fields({{"handoff", Json(1)},
                                          {"target", earlier},
                                          {"epoch", Json(1)},
                                          {"generation", Json(1)},
                                          {"token", Json(token_of(1).to_compact_string())},
                                          {"mode", Json("mutating")},
                                          {"ttl_ms", Json(8000)}})),
                   ErrorCode::StaleIncarnation);
}

FABRIC_TEST(node, a_fenced_lease_cannot_be_confirmed_again) {
  Bench bench;
  bench.own();
  FABRIC_CHECK_OK(bench.unit.ask("node.fence", fields({{"handoff", Json(1)},
                                                       {"fence_id", Json(1)},
                                                       {"target", to_json(bench.unit.node().incarnation())}})));
  FABRIC_CHECK(!bench.unit.ask("node.reattest", fields({{"token", Json(token_of(1).to_compact_string())}})).ok());
  FABRIC_CHECK(!bench.unit.node().report().has_authority);
}

FABRIC_TEST(node, a_restarted_component_remembers_its_lease_but_not_its_authority) {
  Bench bench;
  bench.own(5);
  bench.reopen();
  FABRIC_CHECK_EQ(bench.unit.node().report().generation.value(), static_cast<std::uint64_t>(5));
  FABRIC_CHECK(!bench.unit.node().report().has_authority);
  FABRIC_CHECK_ERR(
      bench.unit.ask("node.reattest", fields({{"token", Json(token_of(5).to_compact_string())}})),
      ErrorCode::StaleIncarnation);
  FABRIC_CHECK_ERR(bench.unit.grant(4, token_of(4)), ErrorCode::StaleGeneration);
  bench.own(6);
}

FABRIC_TEST(node, a_retired_component_stays_retired) {
  Bench bench;
  bench.own();
  FABRIC_CHECK_OK(bench.unit.ask("node.retire", fields({{"handoff", Json(1)}})));
  FABRIC_CHECK_OK(bench.unit.ask("node.fence", fields({{"handoff", Json(1)},
                                                       {"fence_id", Json(1)},
                                                       {"target", to_json(bench.unit.node().incarnation())}})));
  FABRIC_CHECK_ERR(bench.unit.grant(9, token_of(9)), ErrorCode::NotAuthoritative);
}

FABRIC_TEST(node, a_claim_for_another_shard_writes_nothing) {
  Bench bench;
  bench.own();
  AuthorityClaim claim = bench.unit.claim();
  claim.shard = *ShardId::parse("shard-9");
  FABRIC_CHECK_ERR(bench.unit.write(claim, "region", "elsewhere"), ErrorCode::NotAuthoritative);
}

FABRIC_TEST(node, readiness_compares_the_whole_schema_number) {
  Bench bench;
  Unit source(bench.clock, unit_options(bench.directory, "node-s"));
  source.open();
  FABRIC_CHECK_OK(source.grant(1, token_of(1)));
  FABRIC_CHECK_OK(bench.unit.prepare(source));
  auto answer = bench.unit.ask("node.readiness", fields({{"handoff", Json(1)},
                                                         {"target_lsn", Json(0)},
                                                         {"target_schema", Json((1ULL << 32U) + 1U)}}));
  FABRIC_CHECK_OK(answer);
  FABRIC_CHECK_EQ(json_bool_or(answer.value(), "ready", true), false);
}

FABRIC_TEST(node, a_record_log_of_large_values_boots_again) {
  Bench bench;
  Unit target(bench.clock, unit_options(bench.directory, "node-t"));
  target.open();
  bench.own();
  FABRIC_CHECK_OK(target.prepare(bench.unit));
  FABRIC_CHECK_OK(target.install(bench.unit.snapshot()));
  const std::string value(60000, 'v');
  std::uint64_t lsn = 0;
  for (int batch = 0; batch < 3; ++batch) {
    Json records = Json::array();
    for (int index = 0; index < 400; ++index) {
      ReplicationRecord record;
      record.lsn = LogSequenceNumber::from_value(++lsn);
      record.key = "payload";
      record.value = value;
      record.epoch = EpochNumber::from_value(1);
      record.generation = Generation::from_value(1);
      record.origin = bench.unit.node().incarnation();
      record.digest = replication_record_digest(record);
      records.push_back(record.to_json());
    }
    FABRIC_CHECK_OK(target.ask("node.apply_records", fields({{"handoff", Json(1)},
                                                             {"source", bench.unit.binding()},
                                                             {"records", std::move(records)}})));
  }
  target.close();
  FABRIC_CHECK_OK(target.try_open());
  FABRIC_CHECK_EQ(target.node().lsn().value(), lsn);
}

FABRIC_TEST(node, a_shortened_window_says_so_from_the_start) {
  Bench bench;
  bench.unit.close();
  bench.unit.options().max_log_records = 4;
  bench.unit.open();
  bench.own();
  for (int index = 0; index < 10; ++index) {
    FABRIC_CHECK_OK(bench.unit.write("counter", std::to_string(index)));
  }
  FABRIC_CHECK_EQ(json_bool_or(bench.records_since(0), "truncated", false), true);
}

FABRIC_TEST(node, a_damaged_log_tail_leaves_no_gap_in_the_window) {
  Bench bench;
  bench.own();
  for (int index = 1; index <= 5; ++index) {
    FABRIC_CHECK_OK(bench.unit.write("counter", std::to_string(index)));
  }
  bench.unit.close();
  std::filesystem::resize_file(bench.unit.file("records.fxr"),
                               std::filesystem::file_size(bench.unit.file("records.fxr")) - 3);
  bench.unit.open();
  bench.own();
  FABRIC_CHECK_OK(bench.unit.write("counter", "6"));
  // Record 5 is gone, so nothing before it can be continued from the window.
  FABRIC_CHECK_EQ(json_bool_or(bench.records_since(4), "truncated", false), true);
  bench.reopen();
  const Json answer = bench.records_since(5);
  FABRIC_CHECK_EQ(answer.find("records")->size(), static_cast<std::size_t>(1));
  FABRIC_CHECK_EQ(json_string_or(answer.find("records")->at(0), "value", ""), std::string("6"));
}

FABRIC_TEST(node, a_batch_of_large_records_fits_a_frame) {
  Bench bench;
  bench.unit.close();
  bench.unit.serve();
  bench.own();
  for (int index = 0; index < 24; ++index) {
    FABRIC_CHECK_OK(bench.unit.write("payload", std::string(60000, 'v')));
  }
  RpcRequest request;
  request.id = "1";
  request.op = "node.read_since";
  request.body = fields({{"from_lsn", Json(0)}, {"max_records", Json(512)}});
  const auto response = rpc_call("127.0.0.1", bench.unit.options().port, request, ServerOptions{});
  FABRIC_CHECK_OK(response);
  FABRIC_CHECK_OK(response.value().status);
  FABRIC_CHECK(response.value().body.find("records")->size() > 0);
}

}  // namespace fabric::evolution
