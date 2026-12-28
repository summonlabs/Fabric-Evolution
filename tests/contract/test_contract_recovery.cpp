// Fabric Evolution — rollback, lost replies and controller restarts.
// Copyright 2026 Summon Software Labs.
// Licensed under the Apache License, Version 2.0.

#include "contract/world.hpp"

namespace fabric::evolution {

using contract::Blocked;
using contract::World;
using contract::WorldOptions;

FABRIC_TEST(recovery, one_controller_decides_for_a_state_directory) {
  World world;
  EvolutionController second(world.controller_options(), world.registry, world.clock);
  FABRIC_CHECK(!second.open().ok());
}

FABRIC_TEST(recovery, a_missing_state_file_is_not_a_new_controller) {
  World world;
  world.reach(HandoffPhase::Prepared);
  world.controller.reset();
  std::filesystem::remove(world.state_file());
  world.open_controller();
  FABRIC_CHECK(world.controller->handoff().has_value());
}

FABRIC_TEST(recovery, a_transition_that_is_not_durable_did_not_happen) {
  World world;
  world.reach(HandoffPhase::SnapshotSynchronized);
  {
    Blocked blocked(world.state_file());
    FABRIC_CHECK(!world.pause().ok());
  }
  FABRIC_CHECK_EQ(world.state(), CampaignState::Running);
}

FABRIC_TEST(recovery, a_plan_that_is_not_durable_was_not_admitted) {
  World world;
  {
    Blocked blocked(world.state_file());
    FABRIC_CHECK(!world.plan().ok());
  }
  FABRIC_CHECK(!world.controller->campaign().has_value());
}

FABRIC_TEST(recovery, reconciliation_acknowledges_a_fence_that_is_in_effect) {
  World world;
  world.reach(HandoffPhase::ReadinessVerified);
  world.source.fault("node.fence", "drop_response");
  FABRIC_CHECK_ERR(world.advance(), ErrorCode::NotReady);
  FABRIC_CHECK_OK(world.reconcile());
  FABRIC_CHECK_OK(world.run());
  FABRIC_CHECK_EQ(world.owner_component(), std::string("node-b"));
}

FABRIC_TEST(recovery, an_aborted_campaign_never_gives_its_successor_authority) {
  World world;
  world.reach(HandoffPhase::CaughtUp);
  world.target.close();
  FABRIC_CHECK_OK(world.abort());
  world.clock.advance(world.settings.lease_ttl_ms + 1);
  world.target.serve();
  FABRIC_CHECK_OK(world.reconcile());
  FABRIC_CHECK(!world.target.node().report().has_authority);
  FABRIC_CHECK_EQ(world.owner_component(), std::string("node-a"));
}

FABRIC_TEST(recovery, an_abort_settles_an_unconfirmed_grant_first) {
  World world;
  world.reach(HandoffPhase::PredecessorFenced);
  world.target.fault("node.grant_authority", "drop_response");
  FABRIC_CHECK(!world.advance().ok());
  FABRIC_CHECK(world.target.node().report().has_authority);
  world.target.fault("node.retire", "error");
  FABRIC_CHECK(!world.abort().ok());
  FABRIC_CHECK(!world.source.node().report().has_authority);
  FABRIC_CHECK_OK(world.abort());
  FABRIC_CHECK(!world.target.node().report().has_authority);
  FABRIC_CHECK(world.source.node().report().has_authority);
}

FABRIC_TEST(recovery, an_abort_completes_a_fence_and_restores_the_owner) {
  World world;
  world.reach(HandoffPhase::ReadinessVerified);
  world.source.fault("node.fence", "drop_response");
  FABRIC_CHECK_ERR(world.advance(), ErrorCode::NotReady);
  FABRIC_CHECK_OK(world.abort());
  FABRIC_CHECK_EQ(world.owner_component(), std::string("node-a"));
  FABRIC_CHECK_OK(world.source.write("region", "still served"));
}

FABRIC_TEST(recovery, an_unfinished_rollback_never_moves_forward) {
  World world;
  world.reach(HandoffPhase::PredecessorFenced);
  world.source.fault("node.grant_authority", "error");
  FABRIC_CHECK_ERR(world.abort(), ErrorCode::NotReady);
  FABRIC_CHECK_EQ(world.state(), CampaignState::Aborting);
  FABRIC_CHECK_ERR(world.advance(), ErrorCode::NotReady);
  FABRIC_CHECK(!world.target.node().report().has_authority);
  FABRIC_CHECK_OK(world.abort());
  FABRIC_CHECK_EQ(world.state(), CampaignState::Aborted);
  FABRIC_CHECK_OK(world.source.write("region", "restored"));
}

FABRIC_TEST(recovery, a_boundary_crossed_behind_a_lost_reply_is_on_record) {
  World world(WorldOptions{.target_schema = 2, .irreversible = true});
  world.reach(HandoffPhase::SnapshotSynchronized);
  world.target.fault("node.migrate", "drop_response");
  FABRIC_CHECK(!world.advance().ok());
  FABRIC_CHECK(world.controller->campaign()->irreversible_boundary_crossed);
  FABRIC_CHECK_OK(world.abort());
  FABRIC_CHECK_EQ(world.state(), CampaignState::Completed);
}

}  // namespace fabric::evolution
