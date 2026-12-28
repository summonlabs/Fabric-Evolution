// Fabric Evolution — every reversible step has an exact inverse, every optional field may be absent.
// Copyright 2026 Summon Software Labs.
// Licensed under the Apache License, Version 2.0.

#include "fabric/evolution/migration.hpp"
#include "support/test_harness.hpp"

namespace fabric::evolution {
namespace {

MigrationStepSpec step(const char* function, std::initializer_list<std::pair<const char*, const char*>> args) {
  MigrationStepSpec out;
  out.id = *MigrationStepId::parse("step");
  out.from = SchemaVersion::from_value(1);
  out.to = SchemaVersion::from_value(2);
  out.function = function;
  for (const auto& arg : args) {
    out.parameters.set(arg.first, Json(arg.second));
  }
  out.deterministic = true;
  out.reversible = true;
  return out;
}

StateDocument document(std::initializer_list<std::pair<const char*, const char*>> fields) {
  StateDocument out(SchemaVersion::from_value(1));
  for (const auto& field : fields) {
    FABRIC_CHECK_OK(out.put(field.first, field.second));
  }
  return out;
}

void check_round_trip(const MigrationStepSpec& spec, const StateDocument& original) {
  StateMigrator migrator;
  StateDocument working = original;
  FABRIC_CHECK_OK(migrator.migrate_forward(working, {spec}));
  FABRIC_CHECK_OK(migrator.migrate_backward(working, {spec}));
  FABRIC_CHECK_EQ(working.digest(), original.digest());
}

}  // namespace

FABRIC_TEST(migration, a_reversible_addition_never_replaces_a_field) {
  StateDocument state = document({{"tier", "gold"}});
  FABRIC_CHECK_ERR(
      StateMigrator().migrate_forward(state, {step("add_field", {{"key", "tier"}, {"value", "basic"}})}),
      ErrorCode::MigrationFailure);
  FABRIC_CHECK_EQ(state.get("tier").value_or(""), std::string("gold"));
}

FABRIC_TEST(migration, an_unwrapped_value_can_be_wrapped_again) {
  check_round_trip(step("unwrap_value", {{"key", "zone"}, {"prefix", "z:"}, {"suffix", ":v2"}}),
                   document({{"zone", "z:eu:v2"}}));
}

FABRIC_TEST(migration, an_optional_field_may_be_absent_in_every_step) {
  StateDocument state = document({{"other", "kept"}});
  FABRIC_CHECK_OK(StateMigrator().migrate_forward(
      state, {step("unwrap_value",
                   {{"key", "zone"}, {"prefix", "z:"}, {"suffix", ":v2"}, {"optional", "true"}})}));
  StateDocument second = document({{"other", "kept"}});
  FABRIC_CHECK_OK(StateMigrator().migrate_forward(
      second, {step("lowercase_field", {{"key", "zone"}, {"optional", "true"}})}));
}

FABRIC_TEST(migration, an_optional_step_without_its_field_can_be_undone) {
  check_round_trip(step("rename_field", {{"from", "region"}, {"to", "zone"}, {"optional", "true"}}),
                   document({{"other", "kept"}}));
}

FABRIC_TEST(migration, a_reverse_step_without_its_arguments_is_refused) {
  StateDocument state(SchemaVersion::from_value(2));
  FABRIC_CHECK_ERR(StateMigrator().migrate_backward(state, {step("add_field", {})}),
                   ErrorCode::Unsupported);
}

}  // namespace fabric::evolution
