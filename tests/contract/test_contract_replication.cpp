// Fabric Evolution — a successor takes all of what it is given, or nothing.
// Copyright 2026 Summon Software Labs.
// Licensed under the Apache License, Version 2.0.

#include "contract/world.hpp"

namespace fabric::evolution {
namespace {

using contract::Blocked;
using contract::fields;
using contract::token_of;
using contract::Unit;
using contract::unit_options;

// A predecessor with three writes and a prepared successor holding a snapshot.
struct Pair {
  contract::TestClock clock;
  test::TempDir directory{"contract"};
  Unit source;
  Unit target;

  explicit Pair(std::uint32_t target_schema = 1)
      : source(clock, unit_options(directory, "node-a")),
        target(clock, unit_options(directory, "node-b", "2.0.0", target_schema)) {
    source.open();
    target.open();
    FABRIC_CHECK_OK(source.grant(1, token_of(1)));
    for (const char* value : {"one", "two", "three"}) {
      FABRIC_CHECK_OK(source.write("region", value));
    }
    FABRIC_CHECK_OK(target.prepare(source));
    FABRIC_CHECK_OK(target.install(source.snapshot()));
  }
  Json records(std::uint64_t from) {
    auto answer = source.ask("node.read_since", fields({{"from_lsn", Json(from)}, {"max_records", Json(512)}}));
    FABRIC_CHECK_OK(answer);
    return *answer.value().find("records");
  }
  Status apply(Json entries) {
    return target
        .ask("node.apply_records",
             fields({{"handoff", Json(1)}, {"source", source.binding()}, {"records", std::move(entries)}}))
        .status();
  }
  Status migrate() {
    MigrationStepSpec rename;
    rename.id = *MigrationStepId::parse("rename");
    rename.from = SchemaVersion::from_value(1);
    rename.to = SchemaVersion::from_value(2);
    rename.function = "rename_field";
    rename.parameters.set("from", Json("region"));
    rename.parameters.set("to", Json("zone"));
    rename.deterministic = true;
    rename.reversible = true;
    return target
        .ask("node.migrate", fields({{"handoff", Json(1)}, {"steps", Json::array({to_json(rename)})}}))
        .status();
  }
  std::string value(const std::string& key) { return target.node().read_state(key).value_or("<absent>"); }
};

}  // namespace

FABRIC_TEST(replication, a_refused_batch_applies_none_of_its_records) {
  Pair pair;
  FABRIC_CHECK_OK(pair.source.write("region", "four"));
  FABRIC_CHECK_OK(pair.source.write("region", "five"));
  FABRIC_CHECK_OK(pair.source.write("region", "six"));
  const Json all = pair.records(3);
  FABRIC_CHECK(!pair.apply(Json::array({all.at(0), all.at(2)})).ok());
  FABRIC_CHECK_EQ(pair.value("region"), std::string("three"));
  FABRIC_CHECK_EQ(pair.target.node().lsn().value(), static_cast<std::uint64_t>(3));
  FABRIC_CHECK_OK(pair.apply(all));
  FABRIC_CHECK_EQ(pair.value("region"), std::string("six"));
}

FABRIC_TEST(replication, a_batch_that_is_not_durable_was_not_applied) {
  Pair pair;
  FABRIC_CHECK_OK(pair.source.write("region", "four"));
  {
    Blocked blocked(pair.target.file("state.fxi"));
    FABRIC_CHECK(!pair.apply(pair.records(3)).ok());
  }
  FABRIC_CHECK_EQ(pair.value("region"), std::string("three"));
  FABRIC_CHECK_OK(pair.apply(pair.records(3)));
}

FABRIC_TEST(replication, a_snapshot_that_is_not_durable_was_not_installed) {
  Pair pair;
  FABRIC_CHECK_OK(pair.source.write("region", "four"));
  const Json image = pair.source.snapshot();
  {
    Blocked blocked(pair.target.file("state.fxi"));
    FABRIC_CHECK(!pair.target.install(image).ok());
  }
  FABRIC_CHECK_EQ(pair.value("region"), std::string("three"));
  FABRIC_CHECK_EQ(pair.target.node().lsn().value(), static_cast<std::uint64_t>(3));
}

FABRIC_TEST(replication, a_migration_that_is_not_durable_was_not_applied) {
  Pair pair(2);
  {
    Blocked blocked(pair.target.file("state.fxi"));
    FABRIC_CHECK(!pair.migrate().ok());
  }
  FABRIC_CHECK_EQ(pair.target.node().schema().value(), static_cast<std::uint32_t>(1));
  FABRIC_CHECK_OK(pair.migrate());
}

FABRIC_TEST(replication, a_replayed_snapshot_does_not_overwrite_the_owner) {
  Pair pair;
  const Json image = pair.source.snapshot();
  FABRIC_CHECK_OK(pair.target.grant(3, token_of(3)));
  FABRIC_CHECK_OK(pair.target.write("region", "written by the owner"));
  FABRIC_CHECK_ERR(pair.target.install(image), ErrorCode::IllegalTransition);
  FABRIC_CHECK_EQ(pair.value("region"), std::string("written by the owner"));
}

FABRIC_TEST(replication, an_owner_is_not_prepared_as_a_successor) {
  Pair pair;
  FABRIC_CHECK_OK(pair.target.grant(3, token_of(3)));
  FABRIC_CHECK_ERR(pair.target.prepare(pair.source), ErrorCode::IllegalTransition);
}

FABRIC_TEST(replication, replayed_records_do_not_reach_the_owner) {
  Pair pair;
  FABRIC_CHECK_OK(pair.source.write("region", "four"));
  const Json late = pair.records(3);
  FABRIC_CHECK_OK(pair.target.grant(3, token_of(3)));
  FABRIC_CHECK_ERR(pair.apply(late), ErrorCode::IllegalTransition);
  FABRIC_CHECK_EQ(pair.value("region"), std::string("three"));
}

FABRIC_TEST(replication, source_records_are_not_added_to_a_migrated_state) {
  Pair pair(2);
  FABRIC_CHECK_OK(pair.migrate());
  FABRIC_CHECK_OK(pair.source.write("region", "four"));
  FABRIC_CHECK_ERR(pair.apply(pair.records(3)), ErrorCode::MigrationFailure);
  FABRIC_CHECK_EQ(pair.value("region"), std::string("<absent>"));
}

FABRIC_TEST(replication, only_a_prepared_successor_is_migrated) {
  contract::TestClock clock;
  test::TempDir directory("contract");
  Unit unit(clock, unit_options(directory, "node-a"));
  unit.open();
  MigrationStepSpec step;
  step.id = *MigrationStepId::parse("step");
  step.from = SchemaVersion::from_value(1);
  step.to = SchemaVersion::from_value(2);
  step.function = "identity";
  FABRIC_CHECK_ERR(
      unit.ask("node.migrate", fields({{"handoff", Json(1)}, {"steps", Json::array({to_json(step)})}})),
      ErrorCode::IllegalTransition);
}

FABRIC_TEST(replication, a_successor_runs_the_schema_the_manifest_names) {
  Pair pair;
  FABRIC_CHECK_ERR(pair.target.prepare(pair.source, 2), ErrorCode::MigrationFailure);
}

}  // namespace fabric::evolution
