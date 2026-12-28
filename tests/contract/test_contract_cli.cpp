// Fabric Evolution — the programs do not guess at an option they cannot read.
// Copyright 2026 Summon Software Labs.
// Licensed under the Apache License, Version 2.0.

#include "support/cluster.hpp"
#include "support/test_harness.hpp"

namespace fabric::evolution {
namespace {

int exit_code_of(const char* program, std::vector<std::string> arguments) {
  auto process = test::ChildProcess::spawn(program, arguments);
  FABRIC_CHECK_OK(process);
  (void)process.value().drain();
  return process.value().wait();
}

}  // namespace

FABRIC_TEST(cli, a_component_refuses_a_number_it_cannot_read) {
  test::TempDir directory("contract");
  FABRIC_CHECK_EQ(exit_code_of(FABRIC_EVOLUTION_NODE_BINARY,
                               {"--state-dir", directory.sub("node"), "--schema", "2x", "--run-ms", "100"}),
                  2);
}

FABRIC_TEST(cli, a_component_refuses_a_feature_it_does_not_know) {
  test::TempDir directory("contract");
  FABRIC_CHECK_EQ(
      exit_code_of(FABRIC_EVOLUTION_NODE_BINARY, {"--state-dir", directory.sub("node"), "--features",
                                                  "snapshot_transfer,snapshot_transfr", "--run-ms", "100"}),
      2);
}

FABRIC_TEST(cli, the_controller_refuses_a_number_it_cannot_read) {
  test::TempDir directory("contract");
  FABRIC_CHECK_EQ(exit_code_of(FABRIC_EVOLUTION_CONTROLLER_BINARY,
                               {"--state-dir", directory.sub("controller"), "--lease-ttl-ms", "9s",
                                "--run-ms", "100"}),
                  2);
}

FABRIC_TEST(cli, the_client_refuses_an_endpoint_and_a_deadline_it_cannot_read) {
  FABRIC_CHECK_EQ(test::run_cli({"--controller", "127.0.0.1:1x", "status"}).exit_code, 2);
  FABRIC_CHECK_EQ(
      test::run_cli({"--controller", "127.0.0.1:1", "--deadline-ms", "2s", "status"}).exit_code, 2);
}

}  // namespace fabric::evolution
