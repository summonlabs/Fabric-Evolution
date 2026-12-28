// Fabric Evolution — one owner at every moment, and every acknowledged write behind it.
// Copyright 2026 Summon Software Labs.
// Licensed under the Apache License, Version 2.0.

#include "contract/world.hpp"

namespace fabric::evolution {

using contract::Blocked;
using contract::Unit;
using contract::unit_options;
using contract::World;
using contract::WorldOptions;

FABRIC_TEST(controller, a_second_campaign_starts_its_own_handoff) {
  World world;
  FABRIC_CHECK_OK(world.plan());
  FABRIC_CHECK_OK(world.preflight());
  FABRIC_CHECK_OK(world.start());
  FABRIC_CHECK_EQ(world.owner_component(), std::string("node-b"));
  FABRIC_CHECK_OK(world.target.write("region", "second owner"));
  Unit third(world.clock, unit_options(world.directory, "node-c", "3.0.0"));
  third.serve();
  FABRIC_CHECK_OK(world.plan(world.declare(world.target, third, "campaign-2")));
  FABRIC_CHECK_OK(world.preflight());
  FABRIC_CHECK_OK(world.start());
  FABRIC_CHECK_EQ(world.owner_component(), std::string("node-c"));
  FABRIC_CHECK_EQ(third.node().read_state("region").value_or(""), std::string("second owner"));
}

FABRIC_TEST(controller, writes_after_the_migration_reach_the_successor_migrated) {
  World world(WorldOptions{.target_schema = 2});
  world.reach(HandoffPhase::CaughtUp);
  FABRIC_CHECK_OK(world.source.write("region", "written late"));
  FABRIC_CHECK_OK(world.run());
  FABRIC_CHECK_EQ(world.target.node().read_state("zone").value_or("<absent>"), std::string("written late"));
  FABRIC_CHECK(!world.target.node().read_state("region").has_value());
}

FABRIC_TEST(controller, authority_moves_only_after_the_last_record) {
  World world(WorldOptions{.max_catch_up_rounds = 2, .max_records_per_round = 1});
  world.reach(HandoffPhase::CaughtUp);
  for (int index = 0; index < 6; ++index) {
    FABRIC_CHECK_OK(world.source.write("counter", std::to_string(index)));
  }
  while (world.phase() != HandoffPhase::PredecessorRetired) {
    const Status advanced = world.advance();
    FABRIC_CHECK(advanced.ok() || advanced.code() == ErrorCode::NotReady);
    if (world.owner_component() == "node-b") {
      FABRIC_CHECK_EQ(world.target.node().read_state("counter").value_or("<absent>"), std::string("5"));
    }
  }
}

FABRIC_TEST(controller, a_lost_reply_does_not_stop_the_catch_up) {
  World world;
  world.reach(HandoffPhase::SnapshotSynchronized);
  FABRIC_CHECK_OK(world.source.write("region", "replicated"));
  world.target.fault("node.apply_records", "drop_response");
  FABRIC_CHECK(!world.advance().ok());
  FABRIC_CHECK_OK(world.advance());
  FABRIC_CHECK_EQ(world.phase(), HandoffPhase::CaughtUp);
}

FABRIC_TEST(controller, records_of_a_restarted_predecessor_are_accepted) {
  World world;
  world.reach(HandoffPhase::Prepared);
  world.source.restart();
  FABRIC_CHECK_OK(world.reconcile());
  while (world.phase() != HandoffPhase::SnapshotSynchronized) {
    FABRIC_CHECK_OK(world.advance());
  }
  FABRIC_CHECK_OK(world.source.write("region", "after the restart"));
  FABRIC_CHECK_OK(world.run());
  FABRIC_CHECK_EQ(world.target.node().read_state("region").value_or(""), std::string("after the restart"));
}

FABRIC_TEST(controller, a_rewound_handoff_leaves_the_predecessor_fenced) {
  World world;
  world.reach(HandoffPhase::PredecessorFenced);
  world.target.restart();
  while (world.phase() != HandoffPhase::PredecessorRetired) {
    FABRIC_CHECK_OK(world.advance());
    FABRIC_CHECK(!world.source.node().report().has_authority);
  }
}

FABRIC_TEST(controller, an_endpoint_of_another_shard_gets_no_authority) {
  World world;
  world.source.close();
  world.source.options().shard = *ShardId::parse("shard-9");
  world.source.options().state_directory = world.directory.sub("elsewhere");
  world.source.serve();
  FABRIC_CHECK_OK(world.plan());
  FABRIC_CHECK_ERR(world.preflight(), ErrorCode::Conflict);
  FABRIC_CHECK(!world.source.node().report().has_authority);
}

FABRIC_TEST(controller, the_evidence_covers_the_version_that_runs) {
  World world;
  world.source.close();
  world.source.options().software = *SoftwareVersion::parse("1.5.0");
  world.source.serve();
  FABRIC_CHECK_OK(world.plan());
  FABRIC_CHECK_ERR(world.preflight(), ErrorCode::CompatibilityInsufficient);
}

FABRIC_TEST(controller, a_lease_is_on_record_before_it_is_delivered) {
  World world;
  world.reach(HandoffPhase::PredecessorFenced);
  {
    Blocked blocked(world.state_file());
    FABRIC_CHECK(!world.advance().ok());
    FABRIC_CHECK(!world.target.node().report().has_authority);
  }
  FABRIC_CHECK_OK(world.run());
  FABRIC_CHECK_EQ(world.owner_component(), std::string("node-b"));
}

FABRIC_TEST(controller, the_registry_never_sees_a_lease_end_before_its_holder) {
  World world;
  world.clock.tick(5);
  FABRIC_CHECK_OK(world.plan());
  FABRIC_CHECK_OK(world.preflight());
  const Json lease = world.owner();
  FABRIC_CHECK(json_u64_or(lease, "expires_at_ms", 0) >= world.source.node().report().lease_expires_at_ms);
}

FABRIC_TEST(controller, only_a_refusal_proves_that_the_predecessor_is_fenced) {
  World world;
  world.reach(HandoffPhase::AuthorityTransferred);
  world.source.fault("node.write", "drop_response");
  FABRIC_CHECK_ERR(world.advance(), ErrorCode::NotReady);
  FABRIC_CHECK_EQ(world.phase(), HandoffPhase::AuthorityTransferred);
  FABRIC_CHECK_OK(world.run());
}

FABRIC_TEST(controller, an_exhausted_window_does_not_strand_the_shard) {
  World world(WorldOptions{.max_duration_ms = 1000});
  world.reach(HandoffPhase::PredecessorFenced);
  world.clock.advance(2000);
  FABRIC_CHECK_OK(world.advance());
  FABRIC_CHECK_EQ(world.owner_component(), std::string("node-b"));
}

FABRIC_TEST(controller, a_failed_preflight_is_part_of_the_campaign_history) {
  World world;
  FABRIC_CHECK_OK(world.plan());
  world.target.close();
  FABRIC_CHECK(!world.preflight().ok());
  FABRIC_CHECK_EQ(world.state(), CampaignState::Failed);
  FABRIC_CHECK_EQ(world.controller->campaign()->events.back().to, CampaignState::Failed);
}

FABRIC_TEST(controller, a_component_restarted_before_the_start_gets_its_lease) {
  World world;
  FABRIC_CHECK_OK(world.plan());
  FABRIC_CHECK_OK(world.preflight());
  world.source.restart();
  FABRIC_CHECK_OK(world.start());
  FABRIC_CHECK_EQ(world.state(), CampaignState::Completed);
}

FABRIC_TEST(controller, a_start_can_be_repeated) {
  World world;
  FABRIC_CHECK_OK(world.plan());
  FABRIC_CHECK_OK(world.preflight());
  world.source.fault("node.status", "error");
  FABRIC_CHECK(!world.start().ok());
  FABRIC_CHECK_OK(world.start());
  FABRIC_CHECK_EQ(world.state(), CampaignState::Completed);
}

FABRIC_TEST(controller, the_window_opens_with_the_handoff) {
  World world;
  FABRIC_CHECK_OK(world.plan());
  FABRIC_CHECK_OK(world.preflight());
  world.clock.advance(world.settings.lease_ttl_ms + 1);
  world.source.fault("node.grant_authority", "error");
  FABRIC_CHECK(!world.start().ok());
  FABRIC_CHECK_OK(world.start());
  FABRIC_CHECK(world.controller->campaign()->window_started_at_ms != 0);
}

FABRIC_TEST(controller, start_continues_a_paused_campaign) {
  World world;
  world.reach(HandoffPhase::SnapshotSynchronized);
  FABRIC_CHECK_OK(world.pause());
  FABRIC_CHECK_OK(world.start());
  FABRIC_CHECK_EQ(world.state(), CampaignState::Completed);
}

}  // namespace fabric::evolution
