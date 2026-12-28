// Fabric Evolution — a manifest is admitted for what it says.
// Copyright 2026 Summon Software Labs.
// Licensed under the Apache License, Version 2.0.

#include "fabric/evolution/manifest.hpp"
#include "support/cluster.hpp"
#include "support/test_harness.hpp"

namespace fabric::evolution {
namespace {

EvolutionManifest declared(std::uint32_t target_schema = 2) {
  const ComponentSpec source =
      test::make_spec("node-a", "1.0.0", "1.0", 1, 41000, test::standard_features());
  const ComponentSpec target =
      test::make_spec("node-b", "2.0.0", "1.1", target_schema, 41001, test::standard_features());
  return test::make_manifest(source, target, test::make_decision(source, target));
}

// The manifest as an author writes it: without a digest, one step changed.
Json with_step(const char* key, Json value) {
  Json document = to_json(declared());
  Json step = document.find("migrations")->at(0);
  step.set(key, std::move(value));
  document.set("migrations", Json::array({step}));
  document.erase("digest");
  return document;
}

}  // namespace

FABRIC_TEST(manifest, a_boundary_written_as_text_is_not_ignored) {
  Json document = with_step("irreversible_boundary", Json("true"));
  FABRIC_CHECK_ERR(manifest_from_json(document), ErrorCode::Malformed);
}

FABRIC_TEST(manifest, a_step_written_as_irreversible_is_not_read_as_reversible) {
  FABRIC_CHECK_ERR(manifest_from_json(with_step("reversible", Json("false"))), ErrorCode::Malformed);
  FABRIC_CHECK_ERR(manifest_from_json(with_step("deterministic", Json("false"))), ErrorCode::Malformed);
}

FABRIC_TEST(manifest, step_evidence_of_the_wrong_type_is_refused) {
  FABRIC_CHECK_ERR(manifest_from_json(with_step("evidence_digest", Json(17))), ErrorCode::Malformed);
}

FABRIC_TEST(manifest, a_digest_of_the_wrong_type_is_not_sealed_over) {
  Json document = to_json(declared());
  document.set("digest", Json(17));
  FABRIC_CHECK_ERR(manifest_from_json(document), ErrorCode::Malformed);
}

FABRIC_TEST(manifest, decision_evidence_of_the_wrong_type_is_not_sealed_over) {
  Json document = to_json(declared().compatibility);
  document.set("evidence_digest", Json(17));
  FABRIC_CHECK_ERR(compatibility_decision_from_json(document), ErrorCode::Malformed);
}

FABRIC_TEST(manifest, every_declared_step_is_on_the_path) {
  EvolutionManifest manifest = declared(3);
  MigrationStepSpec stray = manifest.migrations.back();
  stray.id = *MigrationStepId::parse("step-stray");
  stray.from = SchemaVersion::from_value(7);
  stray.to = SchemaVersion::from_value(8);
  manifest.migrations.push_back(stray);
  FABRIC_CHECK_ERR(manifest.validate(), ErrorCode::MigrationFailure);
}

FABRIC_TEST(manifest, a_step_without_an_inverse_is_not_reversible) {
  EvolutionManifest manifest = declared();
  manifest.migrations.front().function = "remove_field";
  manifest.migrations.front().parameters = Json::object({{"key", Json("region")}});
  FABRIC_CHECK_ERR(manifest.validate(), ErrorCode::Malformed);
}

FABRIC_TEST(manifest, a_rollback_needs_the_permission_of_the_registry) {
  EvolutionManifest manifest = declared();
  manifest.compatibility.rollback_permitted = false;
  FABRIC_CHECK_OK(manifest.compatibility.seal());
  manifest.rollback.kind = RollbackKind::RollbackToPredecessor;
  FABRIC_CHECK_ERR(manifest.validate(), ErrorCode::CompatibilityInsufficient);
}

}  // namespace fabric::evolution
