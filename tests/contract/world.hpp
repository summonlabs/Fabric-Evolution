// Fabric Evolution — components and a controller in one process, for the contract cases.
// Copyright 2026 Summon Software Labs.
// Licensed under the Apache License, Version 2.0.

#pragma once

#include <atomic>
#include <filesystem>
#include <memory>
#include <string>
#include <utility>

#if defined(_WIN32)
#include <process.h>
#else
#include <unistd.h>
#endif

#include "fabric/evolution/controller.hpp"
#include "support/cluster.hpp"
#include "support/test_harness.hpp"

namespace fabric::evolution::contract {

// Time moves only when a case says so, or by a fixed step for every look at it.
class TestClock final : public Clock {
 public:
  [[nodiscard]] TimestampMs now_ms() const override { return now_.fetch_add(step_.load()); }
  void advance(TimestampMs delta) { now_ += delta; }
  void tick(TimestampMs step) { step_ = step; }

 private:
  mutable std::atomic<TimestampMs> now_{1'000'000};
  std::atomic<TimestampMs> step_{0};
};

// While it lives, the durable file cannot be replaced: a directory stands where
// the new version would be written first.
class Blocked {
 public:
  explicit Blocked(const std::string& path)
#if defined(_WIN32)
      : obstacle_(path + ".tmp-" + std::to_string(_getpid())) {
#else
      : obstacle_(path + ".tmp-" + std::to_string(::getpid())) {
#endif
    std::filesystem::create_directory(obstacle_);
  }
  ~Blocked() {
    std::error_code ignored;
    std::filesystem::remove(obstacle_, ignored);
  }
  Blocked(const Blocked&) = delete;
  Blocked& operator=(const Blocked&) = delete;

 private:
  std::string obstacle_;
};

inline Json fields(std::initializer_list<std::pair<const std::string, Json>> values) {
  return Json::object(values);
}

// One component.
class Unit {
 public:
  Unit(TestClock& clock, NodeOptions options) : options_(std::move(options)), clock_(&clock) {}
  ~Unit() { close(); }
  Unit(const Unit&) = delete;
  Unit& operator=(const Unit&) = delete;

  [[nodiscard]] Status try_open() {
    node_ = std::make_unique<ControlPlaneNode>(options_, *clock_);
    const Status opened = node_->open();
    if (!opened.ok()) {
      node_.reset();
    }
    return opened;
  }
  void open() { FABRIC_CHECK_OK(try_open()); }
  void serve() {
    open();
    FABRIC_CHECK_OK(node_->start_server());
    options_.port = node_->port();  // a restarted component keeps its endpoint
  }
  void close() { node_.reset(); }
  void restart() {
    close();
    serve();
  }

  [[nodiscard]] ControlPlaneNode& node() { return *node_; }
  [[nodiscard]] NodeOptions& options() { return options_; }
  [[nodiscard]] std::string file(const std::string& name) const {
    return options_.state_directory + "/" + name;
  }

  [[nodiscard]] Result<Json> ask(const std::string& op, Json body = Json::object()) {
    RpcRequest request;
    request.id = "contract";
    request.op = op;
    request.body = std::move(body);
    RpcResponse response = node_->handle(request, RequestContext{});
    if (!response.status.ok()) {
      return response.status;
    }
    return std::move(response.body);
  }
  void fault(const std::string& op, const std::string& action, std::uint32_t count = 1) {
    node_->set_fault(op, action, count);
  }

  [[nodiscard]] Status grant(std::uint64_t generation, const AuthorityToken& token,
                             std::uint64_t ttl_ms = 8000) {
    return ask("node.grant_authority", fields({{"handoff", Json(1)},
                                               {"epoch", Json(1)},
                                               {"generation", Json(generation)},
                                               {"token", Json(token.to_compact_string())},
                                               {"mode", Json("mutating")},
                                               {"ttl_ms", Json(ttl_ms)}}))
        .status();
  }
  [[nodiscard]] AuthorityClaim claim() {
    const NodeReport report = node_->report();
    AuthorityClaim out;
    out.shard = options_.shard;
    out.incarnation = report.incarnation;
    out.epoch = report.epoch;
    out.generation = report.generation;
    out.token = report.token;
    return out;
  }
  [[nodiscard]] Status write(const AuthorityClaim& claim, const std::string& key, const std::string& value) {
    return ask("node.write",
               fields({{"claim", to_json(claim)}, {"key", Json(key)}, {"value", Json(value)}}))
        .status();
  }
  [[nodiscard]] Status write(const std::string& key, const std::string& value) {
    return write(claim(), key, value);
  }
  [[nodiscard]] Json binding(std::uint64_t schema = 1) {
    const NodeReport report = node_->report();
    return fields({{"incarnation", to_json(report.incarnation)},
                   {"epoch", Json(report.epoch.value())},
                   {"generation", Json(report.generation.value())},
                   {"token", Json(report.token.to_compact_string())},
                   {"schema", Json(schema)},
                   {"handoff", Json(1)}});
  }
  // Prepares this component as the successor of `source`.
  [[nodiscard]] Status prepare(Unit& source, std::uint64_t target_schema = 0) {
    return ask("node.prepare",
               fields({{"handoff", Json(1)},
                       {"role", Json("successor")},
                       {"target_software", Json(options_.software.to_string())},
                       {"target_protocol", Json(options_.protocol.to_string())},
                       {"target_schema", Json(target_schema == 0 ? options_.schema.value() : target_schema)},
                       {"source", source.binding()}}))
        .status();
  }
  [[nodiscard]] Json snapshot() {
    auto taken = ask("node.snapshot", fields({{"handoff", Json(1)}}));
    FABRIC_CHECK_OK(taken);
    return *taken.value().find("snapshot");
  }
  [[nodiscard]] Status install(const Json& snapshot) {
    return ask("node.install_snapshot", fields({{"handoff", Json(1)}, {"snapshot", snapshot}})).status();
  }

 private:
  NodeOptions options_;
  TestClock* clock_;
  std::unique_ptr<ControlPlaneNode> node_;
};

inline NodeOptions unit_options(const test::TempDir& directory, const std::string& component,
                                const std::string& software = "1.0.0", std::uint32_t schema = 1) {
  NodeOptions options;
  options.component = *ComponentId::parse(component);
  options.shard = *ShardId::parse("shard-0");
  options.state_directory = directory.sub(component);
  options.software = *SoftwareVersion::parse(software);
  options.schema = SchemaVersion::from_value(schema);
  options.features = test::standard_features();
  options.worker_threads = 4;
  return options;
}

inline AuthorityToken token_of(std::uint64_t seed) { return SeededTokenSource(seed).next_token(); }

struct WorldOptions {
  std::uint32_t target_schema = 1;
  bool irreversible = false;
  std::uint64_t max_duration_ms = 3600000;
  std::uint64_t lease_ttl_ms = 8000;
  std::size_t max_catch_up_rounds = 128;
  std::size_t max_records_per_round = 256;
};

// A predecessor, a successor and the controller that moves the shard.
class World {
 public:
  explicit World(const WorldOptions& options = WorldOptions{})
      : settings(options),
        source(clock, unit_options(directory, "node-a")),
        target(clock, unit_options(directory, "node-b", "2.0.0", options.target_schema)) {
    source.serve();
    target.serve();
    manifest = declare(source, target, "campaign-1");
    open_controller();
  }

  [[nodiscard]] EvolutionManifest declare(Unit& from, Unit& to, const std::string& campaign) {
    const auto spec = [](Unit& unit) {
      return test::make_spec(unit.options().component.str(), unit.options().software.to_string(),
                             unit.options().protocol.to_string(), unit.node().schema().value(),
                             unit.options().port, test::standard_features());
    };
    const ComponentSpec from_spec = spec(from);
    ComponentSpec to_spec = spec(to);
    to_spec.schema = to.options().schema;
    const CompatibilityDecision decision = test::make_decision(from_spec, to_spec);
    registry.add(decision);
    return test::make_manifest(from_spec, to_spec, decision, campaign, settings.irreversible, 1000000,
                               settings.max_duration_ms);
  }

  [[nodiscard]] ControllerOptions controller_options() const {
    ControllerOptions options;
    options.controller_id = *ComponentId::parse("controller");
    options.state_directory = directory.sub("controller");
    options.lease_ttl_ms = settings.lease_ttl_ms;
    options.max_catch_up_rounds = settings.max_catch_up_rounds;
    options.max_records_per_round = settings.max_records_per_round;
    return options;
  }
  void open_controller() {
    controller = std::make_unique<EvolutionController>(controller_options(), registry, clock);
    FABRIC_CHECK_OK(controller->open());
  }
  [[nodiscard]] std::string state_file() const { return directory.sub("controller") + "/controller.fxi"; }

  Status plan(const EvolutionManifest& declared) {
    Explanation explanation("contract", "contract");
    return controller->plan(declared, explanation).status();
  }
  Status plan() { return plan(manifest); }
  Status preflight() {
    Explanation explanation("contract", "contract");
    return controller->preflight(explanation).status();
  }
  Status start() {
    Explanation explanation("contract", "contract");
    return controller->start(explanation).status();
  }
  Status advance() {
    Explanation explanation("contract", "contract");
    return controller->advance(explanation).status();
  }
  Status run() {
    Explanation explanation("contract", "contract");
    return controller->run_to_completion(explanation).status();
  }
  Status pause() {
    Explanation explanation("contract", "contract");
    return controller->pause(explanation).status();
  }
  Status abort() {
    Explanation explanation("contract", "contract");
    return controller->abort(explanation).status();
  }
  Status reconcile() {
    Explanation explanation("contract", "contract");
    return controller->reconcile(explanation).status();
  }

  [[nodiscard]] HandoffPhase phase() const {
    const auto handoff = controller->handoff();
    return handoff.has_value() ? handoff->phase : HandoffPhase::NotStarted;
  }
  [[nodiscard]] CampaignState state() const { return controller->campaign()->state; }
  // The lease the controller regards as the shard's mutating authority.
  [[nodiscard]] Json owner() const {
    const Json shards = controller->authority_json();
    const Json* mutating = shards.at(0).find("mutating");
    return mutating == nullptr ? Json() : *mutating;
  }
  [[nodiscard]] std::string owner_component() const {
    const Json lease = owner();
    return lease.is_null() ? std::string("nobody") : json_string_or(*lease.find("holder"), "component", "");
  }

  void reach(HandoffPhase wanted) {
    FABRIC_CHECK_OK(plan());
    FABRIC_CHECK_OK(preflight());
    while (phase() != wanted) {
      FABRIC_CHECK_OK(advance());
    }
  }

  WorldOptions settings;
  TestClock clock;
  test::TempDir directory{"contract"};
  StaticCompatibilityRegistry registry;
  Unit source;
  Unit target;
  EvolutionManifest manifest;
  std::unique_ptr<EvolutionController> controller;
};

}  // namespace fabric::evolution::contract
