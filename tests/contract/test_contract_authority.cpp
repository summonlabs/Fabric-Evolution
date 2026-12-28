// Fabric Evolution — who may mutate a shard, and which history may be forgotten.
// Copyright 2026 Summon Software Labs.
// Licensed under the Apache License, Version 2.0.

#include "fabric/evolution/authority.hpp"
#include "fabric/evolution/handoff.hpp"
#include "support/test_harness.hpp"

namespace fabric::evolution {
namespace {

ShardId shard() { return *ShardId::parse("shard-0"); }

IncarnationId holder(const char* name, std::uint64_t boot = 1) {
  return IncarnationId(*ComponentId::parse(name),
                       IncarnationUuid::parse("00112233445566778899aabbccddeeff").value(),
                       BootCounter::from_value(boot));
}

struct Desk {
  ManualClock clock;
  SeededTokenSource tokens{3};
  AuthorityRegistry registry{clock};

  Desk() {
    registry.set_token_source(&tokens);
    FABRIC_CHECK_OK(registry.establish(shard(), EpochNumber::from_value(1)));
  }
  Result<AuthorityLease> grant(const IncarnationId& to, AuthorityMode mode = AuthorityMode::Mutating,
                               std::uint64_t ttl_ms = 1000) {
    GrantRequest request;
    request.shard = shard();
    request.holder = to;
    request.mode = mode;
    request.ttl_ms = ttl_ms;
    return registry.grant(request);
  }
  std::vector<FenceRecord> fences() { return registry.view(shard()).value().fences; }
};

}  // namespace

FABRIC_TEST(authority, a_grant_without_a_mode_keeps_the_writers_claim) {
  Desk desk;
  const auto lease = desk.grant(holder("node-a"));
  FABRIC_CHECK_OK(lease);
  FABRIC_CHECK_OK(desk.grant(holder("node-b"), AuthorityMode::None));
  AuthorityClaim claim;
  claim.shard = shard();
  claim.incarnation = lease.value().holder;
  claim.epoch = lease.value().epoch;
  claim.generation = lease.value().generation;
  claim.token = lease.value().token;
  FABRIC_CHECK_OK(desk.registry.validate_claim(claim, AuthorityMode::Mutating));
}

FABRIC_TEST(authority, the_active_writer_outlives_a_long_history) {
  Desk desk;
  FABRIC_CHECK_OK(desk.grant(holder("node-a"), AuthorityMode::Mutating, 1000000));
  for (int reader = 0; reader < 300; ++reader) {
    FABRIC_CHECK_OK(desk.grant(holder("node-c"), AuthorityMode::ReadOnlyShared, 1));
    desk.clock.advance(1);
  }
  FABRIC_CHECK_ERR(desk.grant(holder("node-b")), ErrorCode::AuthorityConflict);
}

FABRIC_TEST(authority, an_unanswered_fence_outlives_a_long_history) {
  Desk desk;
  FABRIC_CHECK_OK(desk.grant(holder("node-a")));
  FABRIC_CHECK_OK(desk.registry.request_fence(shard(), holder("node-a"), "unanswered"));
  const FenceId unanswered = desk.fences().front().id;
  desk.clock.advance(1000);
  for (int round = 0; round < 300; ++round) {
    FABRIC_CHECK_OK(desk.grant(holder("node-b")));
    FABRIC_CHECK_OK(desk.registry.request_fence(shard(), holder("node-b"), "answered"));
    FABRIC_CHECK_OK(
        desk.registry.acknowledge_fence(shard(), holder("node-b"), desk.fences().back().id));
  }
  FABRIC_CHECK_OK(desk.registry.acknowledge_fence(shard(), holder("node-a"), unanswered));
}

FABRIC_TEST(authority, a_new_lease_can_be_fenced_after_an_unanswered_fence) {
  Desk desk;
  FABRIC_CHECK_OK(desk.grant(holder("node-a")));
  FABRIC_CHECK_OK(desk.registry.request_fence(shard(), holder("node-a"), "unanswered"));
  desk.clock.advance(1000);  // the fenced lease lapses without an acknowledgement
  FABRIC_CHECK_OK(desk.grant(holder("node-a")));
  FABRIC_CHECK_OK(desk.registry.request_fence(shard(), holder("node-a"), "the new lease"));
  FABRIC_CHECK(!desk.registry.view(shard()).value().mutating.has_value());
}

FABRIC_TEST(authority, a_retired_predecessor_ends_the_handoff) {
  FABRIC_CHECK_ERR(validate_handoff_transition(HandoffPhase::PredecessorRetired, HandoffPhase::Aborted),
                   ErrorCode::IllegalTransition);
  FABRIC_CHECK_ERR(validate_handoff_transition(HandoffPhase::PredecessorRetired, HandoffPhase::Failed),
                   ErrorCode::IllegalTransition);
}

}  // namespace fabric::evolution
