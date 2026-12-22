// SPDX-FileCopyrightText: Copyright 2026 Arm Limited and/or its affiliates <open-source-office@arm.com>
//
// SPDX-License-Identifier: Apache-2.0

#include <google/protobuf/stubs/common.h>
#include <google/protobuf/util/delimited_message_util.h>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <filesystem>
#include <fstream>
#include <limits>
#include <random>
#include <sstream>
#include <string_view>

#include "../../mock_classes.hpp"
#include "../../test_utilities.hpp"
#include "astl/astl_errors.h"
#include "astl_cxx_compat.hpp"
#include "capabilities.hpp"
#include "common/lifecycle_event.hpp"
#include "metric/delta_metric.hpp"
#include "metric/event_metric.hpp"
#include "metric/finite_set_metric.hpp"
#include "metric/metric_manager.hpp"
#include "metric/rate_metric.hpp"
#include "metric/sampled_value_metric.hpp"
#include "orchestrator/orchestrator.hpp"
#include "procfs/procfs_composite_metricconfig.hpp"
#include "qnx_sysutil/qnx_sysutil_metric_builder.hpp"
#include "qnx_sysutil/qnx_sysutil_operation_builder.hpp"
#include "scmi/scmi_clock_correlation.hpp"
#include "scmi/scmi_operation_builder.hpp"
#include "scmi/scmi_target.hpp"
#include "serdes/archive_utils.hpp"
#include "serdes/metrics.pb.h"
#include "serdes/protobuf_serdes.hpp"
#include "serdes/raw_samples.pb.h"  // AUTO-GENERATED RawSampleBatch
#include "serdes/targets.pb.h"      // AUTO-GENERATED Target
#include "topology/i_topology_manager.hpp"
#include "topology/topology_manager.hpp"

namespace fs = std::filesystem;

using astl::AstlValue;
using astl::OperationId;
using astl::RawSampledData;
using astl::SampleTimestamp;

using astl::ProtobufSerDes::Deserialize;
using astl::ProtobufSerDes::Serialize;

namespace {

struct TrackingProcessedSampleSink : astl::IProcessedSampleSink {
  std::vector<const astl::IMetric*>       producers;
  std::vector<astl::ProcessedSampledData> samples;

  auto SinkProcessedSamples(const astl::ITarget* target, const astl::IMetric* metric,
                            std::span<const astl::ProcessedSampledData> processed_samples)
      -> astl_status_code override {
    (void)target;
    producers.insert(producers.end(), processed_samples.size(), metric);
    samples.insert(samples.end(), processed_samples.begin(), processed_samples.end());
    return ASTL_STATUS_SUCCESS;
  }
};

RawSampledData MakeSample(OperationId operation_id, AstlValue value, int64_t ts_us) {
  RawSampledData sample{operation_id, std::move(value)};
  sample.raw_tick = static_cast<uint64_t>(ts_us);
  return sample;
}

auto MakeTarget(std::string name, std::string description, astl::CollectorType collector_type,
                astl::compat::optional<std::string> uuid                = astl::compat::nullopt,
                astl::compat::optional<std::string> collector_path_name = astl::compat::nullopt)
    -> std::unique_ptr<astl::Target> {
  return std::make_unique<astl::Target>(
      std::move(name), std::move(description), collector_type, nullptr,
      astl::TargetMetadata{.uuid = std::move(uuid), .collector_target_path = std::move(collector_path_name)});
}

// Helper to install a single SCMI target named "tlm-0" into the Orchestrator
const astl::ITarget* InstallSingleScmiTargetTlm0() {
  REQUIRE(InitializeTestRuntime() == ASTL_STATUS_SUCCESS);
  auto orch_expected = astl::Orchestrator::GetInstance();
  REQUIRE(orch_expected.has_value());

  auto* orch = orch_expected->get().get();
  REQUIRE(orch != nullptr);

  std::vector<std::unique_ptr<astl::ITarget>> targets;
  targets.push_back(
      MakeTarget("tlm-0", "unit-test target", astl::CollectorType::SCMI, "0xCAFEBABECAFEBABECAFEBABEBEEF0000"));
  REQUIRE(orch->SetTargets(std::move(targets)) == ASTL_STATUS_SUCCESS);

  const auto& current_targets = orch->GetTargets();
  REQUIRE_FALSE(current_targets.empty());
  REQUIRE(current_targets[0] != nullptr);
  REQUIRE(current_targets[0]->Name() == "tlm-0");

  return current_targets[0].get();
}

astl::protobuf::MetricManager BuildValidMetricManagerProto() {
  astl::protobuf::MetricManager proto_mgr;

  // Capabilities: expose SCMI collector
  proto_mgr.add_capabilities(static_cast<astl::protobuf::CollectorType>(astl::CollectorType::SCMI));

  // Metrics: one ASTL_METRIC_VALUE bound to target "tlm-0"
  auto* proto_metrics_vec = proto_mgr.mutable_metrics();
  auto* raw               = proto_metrics_vec->add_metrics();
  raw->set_metric_id("test_metric");
  raw->add_target_ids("tlm-0");

  auto* cfg = raw->mutable_config();
  cfg->set_metric_name("test_metric");
  cfg->set_description("unit-test metric");
  cfg->set_units(static_cast<astl::protobuf::AstlUnits>(ASTL_UNITS_CELSIUS));
  cfg->set_value_type(static_cast<astl::protobuf::AstlValueType>(ASTL_VALUE_UINT64));
  cfg->set_input_value_type(static_cast<astl::protobuf::AstlValueType>(ASTL_VALUE_UINT64));
  cfg->set_metric_type(static_cast<astl::protobuf::AstlMetricType>(ASTL_METRIC_VALUE));
  cfg->set_identifier(static_cast<astl::protobuf::AstlMetricIdentifier>(ASTL_METRIC_IDENTIFIER_UNKNOWN));
  cfg->set_collector_type(static_cast<astl::protobuf::CollectorType>(astl::CollectorType::SCMI));

  return proto_mgr;
}

auto AddCounterToMetricManagerProto(astl::protobuf::MetricManager& proto_mgr, std::string_view counter_id = "counter")
    -> astl::protobuf::RawMetric* {
  auto* raw = proto_mgr.mutable_counters()->add_metrics();
  raw->set_metric_id(std::string{counter_id});
  raw->add_target_ids("tlm-0");

  auto* cfg = raw->mutable_config();
  cfg->set_metric_name(std::string{counter_id});
  cfg->set_description("unit-test counter");
  cfg->set_units(static_cast<astl::protobuf::AstlUnits>(ASTL_UNITS_NONE));
  cfg->set_value_type(static_cast<astl::protobuf::AstlValueType>(ASTL_VALUE_UINT64));
  cfg->set_input_value_type(static_cast<astl::protobuf::AstlValueType>(ASTL_VALUE_UINT64));
  cfg->set_metric_type(static_cast<astl::protobuf::AstlMetricType>(ASTL_METRIC_VALUE));
  cfg->set_identifier(static_cast<astl::protobuf::AstlMetricIdentifier>(ASTL_METRIC_IDENTIFIER_UNKNOWN));
  cfg->set_collector_type(static_cast<astl::protobuf::CollectorType>(astl::CollectorType::SCMI));

  return raw;
}

auto MakeCaps(astl::CollectorType collector_type) -> astl::Capabilities {
  std::vector<astl::CollectorCapability> collector_caps{astl::CollectorCapability{collector_type}};
  std::vector<astl::SystemCapability>    system_caps{astl::SystemCapability{}};
  return astl::Capabilities{std::move(collector_caps), std::move(system_caps)};
}

}  // namespace

// NOLINTBEGIN(readability-magic-numbers,readability-function-cognitive-complexity)
TEST_CASE("Serialize/Deserialize round-trip for all supported scalar types") {
  std::vector<RawSampledData> input;
  input.push_back(MakeSample(1, AstlValue{uint8_t{7}}, 10));
  input.push_back(MakeSample(2, AstlValue{uint16_t{1024}}, 20));
  input.push_back(MakeSample(3, AstlValue{uint32_t{424242}}, 30));
  input.push_back(MakeSample(4, AstlValue{uint64_t{9000000000ULL}}, 40));
  input.push_back(MakeSample(5, AstlValue{3.5F}, 50));
  input.push_back(MakeSample(6, AstlValue{6.25}, 60));
  input.push_back(MakeSample(7, AstlValue{true}, 70));

  std::stringstream str_stream(std::ios::in | std::ios::out | std::ios::binary);
  REQUIRE(astl::ProtobufSerDes::Serialize(input, str_stream) == ASTL_STATUS_SUCCESS);

  str_stream.seekg(0);
  auto out_or = astl::ProtobufSerDes::Deserialize<std::vector<RawSampledData>>(str_stream);
  REQUIRE(out_or.has_value());
  const auto& out = *out_or;

  REQUIRE(out.size() == input.size());
  for (size_t i = 0; i < input.size(); ++i) {
    REQUIRE(out[i].operation_id == input[i].operation_id);
    REQUIRE(out[i].raw_tick == input[i].raw_tick);
    REQUIRE(out[i].value == input[i].value);
  }
}
// NOLINTEND(readability-magic-numbers,readability-function-cognitive-complexity)

TEST_CASE("SerializeCurrentBatch returns NO_DATA_COLLECTED on empty input") {
  std::vector<RawSampledData> empty;
  REQUIRE(astl::ProtobufSerDes::SerializeCurrentBatch("serdes_empty_test", empty, "") == ASTL_STATUS_NO_DATA_COLLECTED);
}

// NOLINTBEGIN(readability-magic-numbers,readability-function-cognitive-complexity)
TEST_CASE("SerializeCurrentBatch writes one batch that Deserialize can read") {
  // Unique target file
  std::random_device                      random_device;
  std::mt19937                            gen(random_device());
  std::uniform_int_distribution<uint64_t> dis;
  const auto                              rand      = std::to_string(dis(gen));
  const fs::path                          dir       = "tmp";
  const auto                              file_path = dir / ("serdes_on_disk_test_" + rand + ".astl");
  TempFileGuard                           guard{dir};

  // Clean slate
  std::error_code err_code;
  fs::create_directories(file_path.parent_path(), err_code);
  fs::remove(file_path, err_code);

  std::vector<RawSampledData> batch;
  batch.push_back(MakeSample(11, AstlValue{uint64_t{42}}, 123));

  REQUIRE(astl::ProtobufSerDes::SerializeCurrentBatch("serdes_on_disk_test_" + rand, batch, dir) ==
          ASTL_STATUS_SUCCESS);

  // Read file and ensure a single RawSampleBatch parses and matches
  std::ifstream ifs(file_path, std::ios::binary);
  REQUIRE(ifs.good());

  auto out_or = astl::ProtobufSerDes::Deserialize<std::vector<RawSampledData>>(ifs);
  REQUIRE(out_or.has_value());
  REQUIRE(out_or->size() == 1);
  REQUIRE(out_or->at(0).operation_id == 11);
}
// NOLINTEND(readability-magic-numbers,readability-function-cognitive-complexity)

// NOLINTBEGIN(readability-magic-numbers)
TEST_CASE("RawSampleBatchReader reads each serialized batch separately") {
  const std::vector<RawSampledData> batch1{
      MakeSample(1, AstlValue{uint64_t{10}}, 100),
      MakeSample(1, AstlValue{uint64_t{20}}, 200),
  };
  const std::vector<RawSampledData> batch2{
      MakeSample(2, AstlValue{uint64_t{30}}, 300),
  };

  std::stringstream str_stream(std::ios::in | std::ios::out | std::ios::binary);
  REQUIRE(astl::ProtobufSerDes::Serialize(batch1, str_stream) == ASTL_STATUS_SUCCESS);
  REQUIRE(astl::ProtobufSerDes::Serialize(batch2, str_stream) == ASTL_STATUS_SUCCESS);

  str_stream.seekg(0);
  astl::ProtobufSerDes::RawSampleBatchReader reader{str_stream};

  auto first_batch = reader.ReadNext();
  REQUIRE(first_batch.has_value());
  REQUIRE(first_batch->size() == 2);
  REQUIRE(first_batch->at(0).operation_id == 1);
  REQUIRE(first_batch->at(0).value == AstlValue{uint64_t{10}});
  REQUIRE(first_batch->at(1).value == AstlValue{uint64_t{20}});

  auto second_batch = reader.ReadNext();
  REQUIRE(second_batch.has_value());
  REQUIRE(second_batch->size() == 1);
  REQUIRE(second_batch->at(0).operation_id == 2);
  REQUIRE(second_batch->at(0).value == AstlValue{uint64_t{30}});

  auto eof = reader.ReadNext();
  REQUIRE(eof.has_value());
  REQUIRE(eof->empty());
}

TEST_CASE("RawSampleBatchReader returns parse errors") {
  std::stringstream str_stream(std::ios::in | std::ios::out | std::ios::binary);
  str_stream << "not a protobuf";

  str_stream.seekg(0);
  astl::ProtobufSerDes::RawSampleBatchReader reader{str_stream};
  const auto                                 result = reader.ReadNext();

  REQUIRE_FALSE(result.has_value());
  REQUIRE(result.error() == ASTL_STATUS_INTERNAL_ERROR);
}
// NOLINTEND(readability-magic-numbers)

// NOLINTBEGIN(readability-magic-numbers)
TEST_CASE("Deserialize errors when VALUE_NOT_SET") {
  // Craft a RawSampleBatch with one sample missing the oneof value.
  astl::protobuf::RawSampleBatch batch;
  auto*                          sample = batch.add_samples();
  sample->set_operation_id(1);
  sample->set_timestamp_us(999);  // no value set → VALUE_NOT_SET

  std::stringstream str_stream(std::ios::in | std::ios::out | std::ios::binary);
  REQUIRE(google::protobuf::util::SerializeDelimitedToOstream(batch, &str_stream));

  str_stream.seekg(0);
  auto out_or = astl::ProtobufSerDes::Deserialize<std::vector<RawSampledData>>(str_stream);
  REQUIRE_FALSE(out_or.has_value());
  REQUIRE(out_or.error() == ASTL_STATUS_INVALID_VALUE_TYPE);
}
// NOLINTEND(readability-magic-numbers)

// NOLINTBEGIN(readability-magic-numbers)
TEST_CASE("Deserialize errors on operation_id overflow") {
  // Build a protobuf batch directly with out-of-range operation_id.
  astl::protobuf::RawSampleBatch batch;
  auto*                          sample = batch.add_samples();
  sample->set_operation_id(std::numeric_limits<uint32_t>::max());  // likely > OperationId max
  sample->set_timestamp_us(1);
  auto* value = sample->mutable_value();
  value->set_uint32_value(7);

  std::stringstream str_stream(std::ios::in | std::ios::out | std::ios::binary);
  REQUIRE(google::protobuf::util::SerializeDelimitedToOstream(batch, &str_stream));

  str_stream.seekg(0);
  auto out_or = astl::ProtobufSerDes::Deserialize<std::vector<RawSampledData>>(str_stream);
  REQUIRE_FALSE(out_or.has_value());
  REQUIRE(out_or.error() == ASTL_STATUS_INVALID_VALUE_TYPE);
}
// NOLINTEND(readability-magic-numbers)

// NOLINTBEGIN(readability-magic-numbers)
TEST_CASE("Deserialize errors on invalid operation_id marker") {
  astl::protobuf::RawSampleBatch batch;
  auto*                          sample = batch.add_samples();
  sample->set_operation_id(astl::kOperationIdInvalid);
  sample->set_timestamp_us(1);
  auto* value = sample->mutable_value();
  value->set_uint32_value(7);

  std::stringstream str_stream(std::ios::in | std::ios::out | std::ios::binary);
  REQUIRE(google::protobuf::util::SerializeDelimitedToOstream(batch, &str_stream));

  str_stream.seekg(0);
  auto out_or = astl::ProtobufSerDes::Deserialize<std::vector<RawSampledData>>(str_stream);
  REQUIRE_FALSE(out_or.has_value());
  REQUIRE(out_or.error() == ASTL_STATUS_INVALID_VALUE_TYPE);
}
// NOLINTEND(readability-magic-numbers)

TEST_CASE("Deserialize fails with corrupt data") {
  std::stringstream str_stream(std::ios::in | std::ios::out | std::ios::binary);
  str_stream << "not a protobuf";
  str_stream.seekg(0);

  auto out_or = astl::ProtobufSerDes::Deserialize<std::vector<RawSampledData>>(str_stream);
  REQUIRE_FALSE(out_or.has_value());
  REQUIRE(out_or.error() == ASTL_STATUS_INTERNAL_ERROR);
}

TEST_CASE("Serialize(ITopologyManager) + Deserialize<unique_ptr<ITopologyManager>> round-trip") {
  // Build a topology with two targets
  std::vector<std::unique_ptr<astl::ITarget>> vec;
  vec.push_back(std::make_unique<astl::ScmiTarget>("socket 1 telemetry", "Target discovered via SCMI", "tlm-1", nullptr,
                                                   std::string{"0xCAFEBABECAFEBABECAFEBABEBEEF0000"}));
  vec.push_back(std::make_unique<astl::ScmiTarget>("socket 0 telemetry", "Target discovered via SCMI", "tlm-0", nullptr,
                                                   std::string{"0xCAFEBABECAFEBABECAFEBABEBEEF0000"}));

  astl::TopologyManager topology_manager(std::move(vec));

  // Serialize to a stream
  std::stringstream str_stream(std::ios::in | std::ios::out | std::ios::binary);
  REQUIRE(astl::ProtobufSerDes::Serialize(topology_manager, str_stream) == ASTL_STATUS_SUCCESS);

  // Deserialize back
  str_stream.seekg(0);
  auto topology_manager_or_error =
      astl::ProtobufSerDes::Deserialize<std::unique_ptr<astl::ITopologyManager>>(str_stream);
  REQUIRE(topology_manager_or_error.has_value());
  auto rebuilt = std::move(*topology_manager_or_error);
  REQUIRE(rebuilt);

  // Verify topology contents
  const auto& targets = rebuilt->GetTargets();
  REQUIRE(targets.size() == 2);

  // Check first target properties
  {
    const auto& target_0 = *targets[0];
    REQUIRE(target_0.Name() == "socket 1 telemetry");
    REQUIRE(target_0.GetCollectorType() == astl::CollectorType::SCMI);
    REQUIRE(target_0.CollectorTargetPath().has_value());
    REQUIRE(*target_0.CollectorTargetPath() == "tlm-1");
    const auto* scmi_target_0 = dynamic_cast<const astl::ScmiTarget*>(&target_0);
    REQUIRE(scmi_target_0 != nullptr);
    REQUIRE(scmi_target_0->TelemetrySubdirectory() == "tlm-1");

    astl_target_props_t props{};
    REQUIRE(target_0.GetProperties(&props) == ASTL_STATUS_SUCCESS);
    REQUIRE(std::string{props.description ? props.description : ""} == "Target discovered via SCMI");
    REQUIRE(std::string{props.id ? props.id : ""} == "0xCAFEBABECAFEBABECAFEBABEBEEF0000");
  }

  // Check second target properties
  {
    const auto& target_1 = *targets[1];
    REQUIRE(target_1.Name() == "socket 0 telemetry");
    REQUIRE(target_1.GetCollectorType() == astl::CollectorType::SCMI);
    REQUIRE(target_1.CollectorTargetPath().has_value());
    REQUIRE(*target_1.CollectorTargetPath() == "tlm-0");
    const auto* scmi_target_1 = dynamic_cast<const astl::ScmiTarget*>(&target_1);
    REQUIRE(scmi_target_1 != nullptr);
    REQUIRE(scmi_target_1->TelemetrySubdirectory() == "tlm-0");

    astl_target_props_t props{};
    REQUIRE(target_1.GetProperties(&props) == ASTL_STATUS_SUCCESS);
    REQUIRE(std::string{props.description ? props.description : ""} == "Target discovered via SCMI");
    REQUIRE(std::string{props.id ? props.id : ""} == "0xCAFEBABECAFEBABECAFEBABEBEEF0000");
  }
}

TEST_CASE("Deserialize<unique_ptr<ITopologyManager>> rejects SCMI targets without scmi_sysfs_subdirectory") {
  astl::protobuf::TargetList proto_list;
  auto*                      proto_target = proto_list.add_targets();
  proto_target->set_name("socket 0 telemetry");
  proto_target->set_description("Target discovered via SCMI");
  proto_target->set_collector_type(static_cast<astl::protobuf::CollectorType>(astl::CollectorType::SCMI));
  proto_target->set_id("0xCAFEBABECAFEBABECAFEBABEBEEF0000");

  std::stringstream str_stream(std::ios::in | std::ios::out | std::ios::binary);
  REQUIRE(proto_list.SerializeToOstream(&str_stream));

  str_stream.seekg(0);
  auto topology_manager_or_error =
      astl::ProtobufSerDes::Deserialize<std::unique_ptr<astl::ITopologyManager>>(str_stream);
  REQUIRE_FALSE(topology_manager_or_error.has_value());
  REQUIRE(topology_manager_or_error.error() == ASTL_STATUS_INVALID_VALUE_TYPE);
}

TEST_CASE("MetricHandle + SampledValueMetric: protobuf round-trip", "[MetricHandle][SampledValueMetric][protobuf]") {
  REQUIRE(InitializeTestRuntime() == ASTL_STATUS_SUCCESS);
  auto orch_expected = astl::Orchestrator::GetInstance();
  REQUIRE(orch_expected.has_value());

  auto* orch = orch_expected->get().get();
  REQUIRE(orch != nullptr);

  {
    std::vector<std::unique_ptr<astl::ITarget>> targets;
    targets.push_back(
        MakeTarget("tlm-0", "unit-test target", astl::CollectorType::UNKNOWN, "0xCAFEBABECAFEBABECAFEBABEBEEF0000"));
    REQUIRE(orch->SetTargets(std::move(targets)) == ASTL_STATUS_SUCCESS);
  }

  const auto& targets = orch->GetTargets();
  REQUIRE_FALSE(targets.empty());

  const astl::ITarget* tgt = targets[0].get();
  REQUIRE(tgt != nullptr);
  REQUIRE(tgt->Name() == "tlm-0");

  astl::MetricHandle handle;
  handle.config = std::make_unique<astl::MetricConfig>(
      "test_metric", "unit-test metric", ASTL_UNITS_CELSIUS, ASTL_VALUE_UINT64, ASTL_METRIC_IDENTIFIER_UNKNOWN,
      ASTL_METRIC_VALUE, astl::CollectorType::UNKNOWN, astl::NullOperationBuilder{});

  REQUIRE(handle.config);
  REQUIRE(handle.config->MetricType() == ASTL_METRIC_VALUE);
  REQUIRE(handle.config->ValueType() == ASTL_VALUE_UINT64);
  REQUIRE(handle.config->InputValueType() == ASTL_VALUE_UINT64);

  auto metric = std::make_unique<astl::SampledValueMetric>(handle.config.get(),  // const MetricConfig*
                                                           tgt,                  // const ITarget*
                                                           nullptr);             // IProcessedSampleSink*

  handle.target_to_metric_map.emplace(tgt, std::move(metric));
  REQUIRE(handle.target_to_metric_map.size() == 1);

  std::stringstream cache_stream(std::ios::in | std::ios::out | std::ios::binary);
  REQUIRE(astl::ProtobufSerDes::Serialize(handle, cache_stream) == ASTL_STATUS_SUCCESS);

  cache_stream.seekg(0);
  auto metric_handles_or_err =
      astl::ProtobufSerDes::Deserialize<std::vector<std::unique_ptr<astl::MetricHandle>>>(cache_stream, targets);
  REQUIRE(metric_handles_or_err.has_value());

  auto rebuilt = std::move(*metric_handles_or_err);

  const auto& rebuilt_metric_handle = rebuilt.at(0);
  REQUIRE(rebuilt_metric_handle->config != nullptr);
  REQUIRE(rebuilt_metric_handle->config->Name() == "test_metric");
  REQUIRE(rebuilt_metric_handle->config->Description() == "unit-test metric");
  REQUIRE(rebuilt_metric_handle->config->MetricType() == ASTL_METRIC_VALUE);
  REQUIRE(rebuilt_metric_handle->config->ValueType() == ASTL_VALUE_UINT64);
  REQUIRE(rebuilt_metric_handle->config->InputValueType() == ASTL_VALUE_UINT64);
  REQUIRE(rebuilt_metric_handle->config->Units() == ASTL_UNITS_CELSIUS);

  REQUIRE(rebuilt_metric_handle->target_to_metric_map.size() == 1);

  auto it = rebuilt_metric_handle->target_to_metric_map.begin();
  REQUIRE(it != rebuilt_metric_handle->target_to_metric_map.end());

  const astl::ITarget*                  tgt_after   = it->first;
  const std::unique_ptr<astl::IMetric>& metric_uptr = it->second;
  auto*                                 sv_after    = dynamic_cast<astl::SampledValueMetric*>(metric_uptr.get());

  REQUIRE(tgt_after != nullptr);
  REQUIRE(metric_uptr != nullptr);
  REQUIRE(sv_after != nullptr);

  REQUIRE(sv_after->Summarize() == ASTL_STATUS_SUCCESS);
}

TEST_CASE("MetricHandle + SampledValueMetric preserves input_value_type through protobuf",
          "[MetricHandle][SampledValueMetric][protobuf]") {
  const auto units = GENERATE(ASTL_UNITS_WATTS, ASTL_UNITS_BYTESPERSEC, ASTL_UNITS_COUNTPERSEC);
  REQUIRE(InitializeTestRuntime() == ASTL_STATUS_SUCCESS);
  auto orch_expected = astl::Orchestrator::GetInstance();
  REQUIRE(orch_expected.has_value());
  auto* orch = orch_expected->get().get();
  REQUIRE(orch != nullptr);

  {
    std::vector<std::unique_ptr<astl::ITarget>> targets;
    targets.push_back(
        MakeTarget("tlm-0", "unit-test target", astl::CollectorType::UNKNOWN, "0xCAFEBABECAFEBABECAFEBABEBEEF0000"));
    REQUIRE(orch->SetTargets(std::move(targets)) == ASTL_STATUS_SUCCESS);
  }
  const auto& targets = orch->GetTargets();
  REQUIRE_FALSE(targets.empty());
  const astl::ITarget* target = targets[0].get();
  REQUIRE(target != nullptr);

  astl::MetricHandle handle;
  handle.config = std::make_unique<astl::MetricConfig>(
      "scaled_metric", "scaled metric", units, ASTL_VALUE_FLOAT64, ASTL_METRIC_IDENTIFIER_UNKNOWN, ASTL_METRIC_VALUE,
      astl::CollectorType::UNKNOWN, astl::NullOperationBuilder{}, astl::IdentityFormula{}, ASTL_VALUE_UINT64);
  REQUIRE(handle.config != nullptr);
  REQUIRE(handle.config->ValueType() == ASTL_VALUE_FLOAT64);
  REQUIRE(handle.config->InputValueType() == ASTL_VALUE_UINT64);

  auto metric = std::make_unique<astl::SampledValueMetric>(handle.config.get(), target, nullptr);
  handle.target_to_metric_map.emplace(target, std::move(metric));

  std::stringstream cache_stream(std::ios::in | std::ios::out | std::ios::binary);
  REQUIRE(astl::ProtobufSerDes::Serialize(handle, cache_stream) == ASTL_STATUS_SUCCESS);

  cache_stream.seekg(0);
  auto rebuilt_or_err =
      astl::ProtobufSerDes::Deserialize<std::vector<std::unique_ptr<astl::MetricHandle>>>(cache_stream, targets);
  REQUIRE(rebuilt_or_err.has_value());
  REQUIRE(rebuilt_or_err->size() == 1);
  const auto& rebuilt = rebuilt_or_err->at(0);
  REQUIRE(rebuilt != nullptr);
  REQUIRE(rebuilt->config != nullptr);
  REQUIRE(rebuilt->config->ValueType() == ASTL_VALUE_FLOAT64);
  REQUIRE(rebuilt->config->InputValueType() == ASTL_VALUE_UINT64);
  REQUIRE(rebuilt->config->Units() == units);
}

TEST_CASE("MetricHandle + FiniteSetMetric: protobuf round-trip", "[MetricHandle][FiniteSetMetric][protobuf]") {
  REQUIRE(InitializeTestRuntime() == ASTL_STATUS_SUCCESS);
  auto orch_expected = astl::Orchestrator::GetInstance();
  REQUIRE(orch_expected.has_value());

  auto* orch = orch_expected->get().get();
  REQUIRE(orch != nullptr);

  {
    std::vector<std::unique_ptr<astl::ITarget>> targets;
    targets.push_back(
        MakeTarget("tlm-0", "unit-test target", astl::CollectorType::UNKNOWN, "0xCAFEBABECAFEBABECAFEBABEBEEF0000"));
    REQUIRE(orch->SetTargets(std::move(targets)) == ASTL_STATUS_SUCCESS);
  }

  const auto& targets = orch->GetTargets();
  REQUIRE_FALSE(targets.empty());

  const astl::ITarget* tgt = targets[0].get();
  REQUIRE(tgt != nullptr);
  REQUIRE(tgt->Name() == "tlm-0");

  // Build a finite set + labels for a simple UINT64 finite set metric
  astl::FiniteSetMetric::FiniteSet finite_set = {
      astl::AstlValue{uint64_t{0}},
      astl::AstlValue{uint64_t{1}},
      astl::AstlValue{uint64_t{2}},
  };

  astl::FiniteSetMetricConfig::ValueToInfoMap state_info = {
      {astl::AstlValue{uint64_t{0}}, {"STATE_ZERO", "Value is zero"}},
      {astl::AstlValue{uint64_t{1}}, {"STATE_ONE", "Value is one"}  },
      {astl::AstlValue{uint64_t{2}}, {"STATE_TWO", "Value is two"}  },
  };

  astl::MetricHandle handle;
  handle.config = std::make_unique<astl::FiniteSetMetricConfig>(
      "finite_test_metric", "finite-set unit-test metric", ASTL_UNITS_NONE, ASTL_VALUE_UINT64,
      ASTL_METRIC_FINITE_SET_VALUE, ASTL_METRIC_IDENTIFIER_UNKNOWN, astl::CollectorType::UNKNOWN,
      astl::NullOperationBuilder{}, finite_set, state_info);

  REQUIRE(handle.config);
  REQUIRE(handle.config->MetricType() == ASTL_METRIC_FINITE_SET_VALUE);
  REQUIRE(handle.config->ValueType() == ASTL_VALUE_UINT64);
  REQUIRE(handle.config->InputValueType() == ASTL_VALUE_UINT64);

  auto* finite_cfg = dynamic_cast<astl::FiniteSetMetricConfig*>(handle.config.get());
  REQUIRE(finite_cfg != nullptr);

  auto metric = std::make_unique<astl::FiniteSetMetric>(finite_cfg,  // FiniteSetMetricConfig*
                                                        tgt,         // const ITarget*
                                                        nullptr);    // IProcessedSampleSink*

  handle.target_to_metric_map.emplace(tgt, std::move(metric));
  REQUIRE(handle.target_to_metric_map.size() == 1);

  // Serialize
  std::stringstream cache_stream(std::ios::in | std::ios::out | std::ios::binary);
  REQUIRE(astl::ProtobufSerDes::Serialize(handle, cache_stream) == ASTL_STATUS_SUCCESS);

  // Deserialize
  cache_stream.seekg(0);
  auto metric_handles_or_err =
      astl::ProtobufSerDes::Deserialize<std::vector<std::unique_ptr<astl::MetricHandle>>>(cache_stream, targets);
  REQUIRE(metric_handles_or_err.has_value());

  auto rebuilt = std::move(*metric_handles_or_err);
  REQUIRE(rebuilt.size() == 1);

  const auto& rebuilt_metric_handle = rebuilt.at(0);
  REQUIRE(rebuilt_metric_handle->config != nullptr);

  // Check config properties
  REQUIRE(rebuilt_metric_handle->config->Name() == "finite_test_metric");
  REQUIRE(rebuilt_metric_handle->config->Description() == "finite-set unit-test metric");
  REQUIRE(rebuilt_metric_handle->config->MetricType() == ASTL_METRIC_FINITE_SET_VALUE);
  REQUIRE(rebuilt_metric_handle->config->ValueType() == ASTL_VALUE_UINT64);
  REQUIRE(rebuilt_metric_handle->config->InputValueType() == ASTL_VALUE_UINT64);
  REQUIRE(rebuilt_metric_handle->config->Units() == ASTL_UNITS_NONE);

  auto* rebuilt_finite_cfg = dynamic_cast<astl::FiniteSetMetricConfig*>(rebuilt_metric_handle->config.get());
  REQUIRE(rebuilt_finite_cfg != nullptr);

  REQUIRE(rebuilt_metric_handle->target_to_metric_map.size() == 1);

  auto it = rebuilt_metric_handle->target_to_metric_map.begin();
  REQUIRE(it != rebuilt_metric_handle->target_to_metric_map.end());

  const astl::ITarget*                  tgt_after   = it->first;
  const std::unique_ptr<astl::IMetric>& metric_uptr = it->second;
  auto*                                 fs_after    = dynamic_cast<astl::FiniteSetMetric*>(metric_uptr.get());

  REQUIRE(tgt_after != nullptr);
  REQUIRE(metric_uptr != nullptr);
  REQUIRE(fs_after != nullptr);

  // The finite set should match what we configured (size-wise at least)
  const auto& finite_set_after = fs_after->GetFiniteSet();
  REQUIRE(finite_set_after.size() == 3);
  REQUIRE(finite_set_after.contains(astl::AstlValue{uint64_t{0}}));
  REQUIRE(finite_set_after.contains(astl::AstlValue{uint64_t{1}}));
  REQUIRE(finite_set_after.contains(astl::AstlValue{uint64_t{2}}));

  // State labels AND descriptions must survive the round-trip
  const auto& rebuilt_state_info = rebuilt_finite_cfg->GetStateInfo();
  REQUIRE(rebuilt_state_info.size() == 3);
  REQUIRE(rebuilt_state_info.at(astl::AstlValue{uint64_t{0}}).state_name == "STATE_ZERO");
  REQUIRE(rebuilt_state_info.at(astl::AstlValue{uint64_t{0}}).state_description == "Value is zero");
  REQUIRE(rebuilt_state_info.at(astl::AstlValue{uint64_t{1}}).state_name == "STATE_ONE");
  REQUIRE(rebuilt_state_info.at(astl::AstlValue{uint64_t{1}}).state_description == "Value is one");
  REQUIRE(rebuilt_state_info.at(astl::AstlValue{uint64_t{2}}).state_name == "STATE_TWO");
  REQUIRE(rebuilt_state_info.at(astl::AstlValue{uint64_t{2}}).state_description == "Value is two");

  // Summarize should still succeed
  REQUIRE(fs_after->Summarize() == ASTL_STATUS_SUCCESS);
}

TEST_CASE("Serialize(MetricHandle) covers null config and empty target map", "[MetricHandle][protobuf]") {
  {
    astl::MetricHandle handle;
    std::stringstream  cache_stream(std::ios::in | std::ios::out | std::ios::binary);
    REQUIRE(astl::ProtobufSerDes::Serialize(handle, cache_stream) == ASTL_STATUS_INTERNAL_ERROR);
  }

  {
    astl::MetricHandle handle;
    handle.config = std::make_unique<astl::MetricConfig>("empty_metric", "empty", ASTL_UNITS_NONE, ASTL_VALUE_UINT64,
                                                         ASTL_METRIC_IDENTIFIER_UNKNOWN, ASTL_METRIC_VALUE,
                                                         astl::CollectorType::SCMI, astl::NullOperationBuilder{});
    std::stringstream cache_stream(std::ios::in | std::ios::out | std::ios::binary);
    REQUIRE(astl::ProtobufSerDes::Serialize(handle, cache_stream) == ASTL_STATUS_SUCCESS);
  }
}

TEST_CASE("Serialize(IMetricManager) rejects non-concrete metric manager", "[MetricManager][protobuf]") {
  MockMetricManager mock_metric_manager;
  std::stringstream cache_stream(std::ios::in | std::ios::out | std::ios::binary);

  REQUIRE(astl::ProtobufSerDes::Serialize(static_cast<const astl::IMetricManager&>(mock_metric_manager),
                                          cache_stream) == ASTL_STATUS_BAD_ARGUMENT);
}

TEST_CASE("Serialize(IMetricManager) round-trip through MetricManager", "[MetricManager][protobuf]") {
  std::vector<std::unique_ptr<astl::ITarget>> targets;
  targets.push_back(
      MakeTarget("tlm-0", "unit-test target", astl::CollectorType::SCMI, "0xCAFEBABECAFEBABECAFEBABEBEEF0000"));
  const astl::ITarget* tgt = targets[0].get();
  REQUIRE(tgt != nullptr);

  auto cfg = std::make_unique<astl::MetricConfig>(
      "test_metric", "unit-test metric", ASTL_UNITS_CELSIUS, ASTL_VALUE_UINT64, ASTL_METRIC_IDENTIFIER_UNKNOWN,
      ASTL_METRIC_VALUE, astl::CollectorType::SCMI, astl::ScmiOperationBuilder{astl::ScmiDataEventId{0x24}});
  REQUIRE(cfg != nullptr);

  astl::MetricManager metric_manager{MakeCaps(astl::CollectorType::SCMI)};
  REQUIRE(metric_manager.RegisterMetric(std::move(cfg), {tgt}) == ASTL_STATUS_SUCCESS);

  auto metrics_or_err = metric_manager.GetAvailableMetrics(tgt);
  REQUIRE(metrics_or_err.has_value());
  REQUIRE(metrics_or_err->size() == 1);
  const astl_metric_handle_t metric_handle = metrics_or_err->front();

  auto operations_or_err = metric_manager.GetRequiredOperations({&metric_handle, 1}, tgt);
  REQUIRE(operations_or_err.has_value());
  REQUIRE(operations_or_err->operationsOnSample.size() == 1);
  const auto operation_id = operations_or_err->operationsOnSample.front()->GetId();

  // Act: serialize via the IMetricManager overload (dynamic_cast inside)
  std::stringstream cache_stream(std::ios::in | std::ios::out | std::ios::binary);
  const auto        status =
      astl::ProtobufSerDes::Serialize(static_cast<const astl::IMetricManager&>(metric_manager), cache_stream);

  // Assert
  REQUIRE(status == ASTL_STATUS_SUCCESS);
  REQUIRE(cache_stream.tellp() > 0);

  cache_stream.seekg(0);
  auto rebuilt_or_err = astl::ProtobufSerDes::Deserialize<std::unique_ptr<astl::IMetricManager>>(cache_stream, targets);
  REQUIRE(rebuilt_or_err.has_value());

  auto rebuilt_mgr = std::move(rebuilt_or_err.value());
  REQUIRE(rebuilt_mgr != nullptr);

  // Basic sanity: metric still available on the same target
  auto rebuilt_metrics_or_err = rebuilt_mgr->GetAvailableMetrics(tgt);
  REQUIRE(rebuilt_metrics_or_err.has_value());
  auto handles = rebuilt_metrics_or_err.value();
  REQUIRE(handles.size() == 1);

  const auto* rebuilt_handle = static_cast<const astl::MetricHandle*>(rebuilt_metrics_or_err.value()[0]);
  REQUIRE(rebuilt_handle != nullptr);
  REQUIRE(rebuilt_handle->config != nullptr);

  REQUIRE(rebuilt_handle->config->Name() == "test_metric");
  REQUIRE(rebuilt_handle->config->Description() == "unit-test metric");
  REQUIRE(rebuilt_handle->config->MetricType() == ASTL_METRIC_VALUE);
  REQUIRE(rebuilt_handle->config->ValueType() == ASTL_VALUE_UINT64);
  REQUIRE(rebuilt_handle->config->InputValueType() == ASTL_VALUE_UINT64);
  REQUIRE(rebuilt_handle->config->Units() == ASTL_UNITS_CELSIUS);

  REQUIRE(rebuilt_handle->target_to_metric_map.size() == 1);
  auto rebuilt_it = rebuilt_handle->target_to_metric_map.find(tgt);
  REQUIRE(rebuilt_it != rebuilt_handle->target_to_metric_map.end());
  REQUIRE(rebuilt_it->second != nullptr);

  astl::ClockCorrelationMap corr;
  corr[operation_id] = astl::OperationClockCorrelation{astl::ProcessedSampleTimestamp{std::chrono::nanoseconds{0}},
                                                       uint64_t{0}, astl::MakeTickRatio<astl::SampleMicroseconds>()};
  rebuilt_mgr->SetClockCorrelations(corr);

  astl::RawSamplesMap samples_map;
  samples_map[tgt] = {MakeSample(operation_id, AstlValue{uint64_t{99}}, 1000)};  // NOLINT
  REQUIRE(rebuilt_mgr->ProcessRawSamples(samples_map) == ASTL_STATUS_SUCCESS);
}

TEST_CASE("Loaded MetricManager replays two metrics independently without live routes",
          "[MetricManager][protobuf][loaded-session]") {
  std::vector<std::unique_ptr<astl::ITarget>> targets;
  targets.push_back(MakeTarget("tlm-0", "unit-test target", astl::CollectorType::SCMI));
  const auto* target = targets.front().get();

  astl::MetricManager manager{MakeCaps(astl::CollectorType::SCMI)};
  for (const auto& [name, event_id] : {
           std::pair{"metric0", astl::ScmiDataEventId{0x24}},
           std::pair{"metric1", astl::ScmiDataEventId{0x25}}
  }) {
    auto config = std::make_unique<astl::MetricConfig>(name, "unit-test metric", ASTL_UNITS_NONE, ASTL_VALUE_UINT64,
                                                       ASTL_METRIC_IDENTIFIER_UNKNOWN, ASTL_METRIC_VALUE,
                                                       astl::CollectorType::SCMI, astl::ScmiOperationBuilder{event_id});
    REQUIRE(manager.RegisterMetric(std::move(config), {target}) == ASTL_STATUS_SUCCESS);
  }
  auto handles = manager.GetAvailableMetrics(target);
  REQUIRE(handles.has_value());
  REQUIRE(handles->size() == 2);
  auto operations = manager.GetRequiredOperations(*handles, target);
  REQUIRE(operations.has_value());
  REQUIRE(operations->operationsOnSample.size() == 2);
  const auto                                 operation0 = operations->operationsOnSample[0]->GetId();
  const auto                                 operation1 = operations->operationsOnSample[1]->GetId();
  astl::scmi_detail::ClockCorrelationMinimum minimum{1000};
  REQUIRE(minimum.ConsiderSample(1000, astl::ProcessedSampleTimestamp{std::chrono::nanoseconds{1'000'000}}) ==
          ASTL_STATUS_SUCCESS);
  REQUIRE(minimum.ConsiderSample(2000, astl::ProcessedSampleTimestamp{std::chrono::nanoseconds{1'998'000}}) ==
          ASTL_STATUS_SUCCESS);
  REQUIRE(minimum.Correlation());
  manager.SetClockCorrelations({
      {operation0, *minimum.Correlation()                                                                                         },
      {operation1, astl::OperationClockCorrelation{astl::ProcessedSampleTimestamp{std::chrono::nanoseconds{0}},
                                                   uint64_t{0}, astl::MakeTickRatio<astl::SampleMicroseconds>()}},
  });

  std::stringstream stream(std::ios::in | std::ios::out | std::ios::binary);
  REQUIRE(astl::ProtobufSerDes::Serialize(manager, stream) == ASTL_STATUS_SUCCESS);
  stream.seekg(0);
  auto loaded = astl::ProtobufSerDes::Deserialize<std::unique_ptr<astl::MetricManager>>(stream, targets);
  REQUIRE(loaded.has_value());
  CHECK((*loaded)->GetClockCorrelations() == manager.GetClockCorrelations());
  auto loaded_handles = (*loaded)->GetAvailableMetrics(target);
  REQUIRE(loaded_handles.has_value());
  REQUIRE(loaded_handles->size() == 2);
  const auto* metric0 = (*loaded)->GetMetricOnTarget((*loaded_handles)[0], target).value();
  const auto* metric1 = (*loaded)->GetMetricOnTarget((*loaded_handles)[1], target).value();

  astl::MetricManagerTestAccessor::ClearLiveOperationRoutes(**loaded);
  TrackingProcessedSampleSink sink;
  REQUIRE((*loaded)->RegisterProcessedSampleSink(&sink) == ASTL_STATUS_SUCCESS);
  astl::RawSamplesMap raw_samples{
      {target,
       {MakeSample(operation0, AstlValue{uint64_t{17}}, 1000), MakeSample(operation1, AstlValue{uint64_t{29}}, 1000)}}
  };

  REQUIRE((*loaded)->ProcessRawSamplesForMetric(raw_samples, metric0) == ASTL_STATUS_SUCCESS);
  REQUIRE(sink.producers == std::vector<const astl::IMetric*>{metric0});
  REQUIRE(sink.samples.size() == 1);
  REQUIRE(sink.samples.front().value == AstlValue{uint64_t{17}});
  CHECK(sink.samples.front().timestamp.time_since_epoch().count() == 998'000);

  sink.producers.clear();
  sink.samples.clear();
  REQUIRE((*loaded)->ProcessRawSamplesForMetric(raw_samples, metric1) == ASTL_STATUS_SUCCESS);
  REQUIRE(sink.producers == std::vector<const astl::IMetric*>{metric1});
  REQUIRE(sink.samples.size() == 1);
  REQUIRE(sink.samples.front().value == AstlValue{uint64_t{29}});
}

TEST_CASE("Serialize(IMetricManager) round-trips procfs composite metrics", "[MetricManager][protobuf]") {
  std::vector<std::unique_ptr<astl::ITarget>> targets;
  targets.push_back(MakeTarget("procfs", "unit-test procfs target", astl::CollectorType::PROCFS));
  const astl::ITarget* target = targets.front().get();
  REQUIRE(target != nullptr);

  std::vector<astl::ProcfsCompositeMetricConfig::InputBinding> inputs;
  inputs.push_back({
      "total", astl::procfs::KeyValueField{"meminfo", "MemTotal", ASTL_VALUE_UINT64}
  });
  inputs.push_back({
      "available", astl::procfs::KeyValueField{"meminfo", "MemAvailable", ASTL_VALUE_UINT64}
  });
  auto config = std::make_unique<astl::ProcfsCompositeMetricConfig>(astl::ProcfsCompositeMetricConfig::CreateParams{
      .name          = "memory-used",
      .description   = "Memory used",
      .units         = ASTL_UNITS_BYTES,
      .value_type    = ASTL_VALUE_UINT64,
      .identifier    = ASTL_METRIC_IDENTIFIER_UNKNOWN,
      .metric_type   = ASTL_METRIC_VALUE,
      .inputs        = std::move(inputs),
      .formula_text  = "max(total - available, 0)",
      .metric_groups = {},
      .metric_id     = "procfs::memory-used",
  });

  astl::MetricManager metric_manager{MakeCaps(astl::CollectorType::PROCFS)};
  REQUIRE(metric_manager.RegisterMetric(std::move(config), {target}) == ASTL_STATUS_SUCCESS);
  auto metrics = metric_manager.GetAvailableMetrics(target);
  REQUIRE(metrics.has_value());
  REQUIRE(metrics->size() == 1);

  const auto* const metric_handle = metrics->front();
  auto              operations    = metric_manager.GetRequiredOperations({&metric_handle, 1}, target);
  REQUIRE(operations.has_value());
  REQUIRE(operations->operationsOnSample.size() == 2);
  const auto first_operation_id  = operations->operationsOnSample[0]->GetId();
  const auto second_operation_id = operations->operationsOnSample[1]->GetId();

  std::stringstream cache_stream(std::ios::in | std::ios::out | std::ios::binary);
  REQUIRE(Serialize(static_cast<const astl::IMetricManager&>(metric_manager), cache_stream) == ASTL_STATUS_SUCCESS);
  cache_stream.seekg(0);

  auto rebuilt = Deserialize<std::unique_ptr<astl::IMetricManager>>(cache_stream, targets);
  REQUIRE(rebuilt.has_value());
  auto rebuilt_manager = std::move(*rebuilt);

  auto rebuilt_metrics = rebuilt_manager->GetAvailableMetrics(target);
  REQUIRE(rebuilt_metrics.has_value());
  REQUIRE(rebuilt_metrics->size() == 1);
  const auto* rebuilt_handle = static_cast<const astl::MetricHandle*>(rebuilt_metrics->front());
  REQUIRE(dynamic_cast<const astl::ProcfsCompositeMetricConfig*>(rebuilt_handle->config.get()) != nullptr);

  astl::ClockCorrelationMap correlations;
  correlations[first_operation_id] =
      astl::OperationClockCorrelation{astl::ProcessedSampleTimestamp{std::chrono::nanoseconds{0}}, uint64_t{0},
                                      astl::MakeTickRatio<astl::SampleMicroseconds>()};
  correlations[second_operation_id] = correlations[first_operation_id];
  rebuilt_manager->SetClockCorrelations(correlations);

  astl::RawSamplesMap samples;
  samples[target] = {
      MakeSample(first_operation_id, AstlValue{uint64_t{100}}, 1000),
      MakeSample(second_operation_id, AstlValue{uint64_t{25}}, 1000),
  };
  REQUIRE(rebuilt_manager->ProcessRawSamples(samples) == ASTL_STATUS_SUCCESS);
}

// NOLINTBEGIN(readability-magic-numbers,readability-function-cognitive-complexity)
TEST_CASE("Saving a session retains only target-specific outputs and their inputs", "[protobuf][save-session]") {
  const auto    dir = fs::temp_directory_path() / ("astl-session-" + std::to_string(std::random_device{}()));
  TempFileGuard cleanup{dir};
  const auto    cache   = dir / "cache";
  const auto    output  = dir / "output";
  const auto    archive = dir / "session.astl";

  std::vector<std::unique_ptr<astl::ITarget>> targets;
  for (const auto* name : {"tlm-0", "tlm-1", "tlm-2"}) {
    targets.push_back(std::make_unique<astl::ScmiTarget>(name, "", name));
  }
  astl::TopologyManager topology{std::move(targets)};
  auto                  proto  = BuildValidMetricManagerProto();
  auto*                 shared = proto.mutable_metrics()->mutable_metrics(0);
  shared->add_target_ids("tlm-1");
  shared->add_target_ids("tlm-2");
  shared->mutable_config()->add_metric_groups("sampled");
  proto.add_metric_groups()->set_group_name("sampled");
  auto* delta = proto.mutable_metrics()->add_metrics();
  *delta      = *shared;
  delta->set_metric_id("delta");
  delta->mutable_config()->set_metric_name("delta");
  delta->mutable_config()->set_metric_type(astl::protobuf::ASTL_METRIC_DELTA);
  delta->mutable_config()->set_metric_groups(0, "unused");
  proto.add_metric_groups()->set_group_name("unused");
  AddCounterToMetricManagerProto(proto)->add_target_ids("tlm-1");
  AddCounterToMetricManagerProto(proto, "unused_counter");

  const auto route = [&](OperationId operation_id, const char* target, const char* name) {
    auto* entry = proto.add_operation_to_metric_map();
    entry->set_operation_id(operation_id);
    entry->set_target_id(target);
    entry->set_metric_id(name);
    auto* clock = proto.add_clock_correlations();
    clock->set_operation_id(operation_id);
    auto* ticks = clock->mutable_correlation()->mutable_ticks();
    ticks->set_num(1000);
    ticks->set_den(1);
  };
  route(1, "tlm-0", "test_metric");
  route(2, "tlm-0", "delta");
  route(3, "tlm-1", "counter");
  route(4, "tlm-1", "test_metric");
  route(5, "tlm-2", "delta");

  std::stringstream definitions;
  REQUIRE(proto.SerializeToOstream(&definitions));
  TrackingProcessedSampleSink original_sink;
  auto manager = Deserialize<std::unique_ptr<astl::MetricManager>>(definitions, topology.GetTargets());
  REQUIRE(manager);
  REQUIRE((*manager)->RegisterProcessedSampleSink(&original_sink) == ASTL_STATUS_SUCCESS);
  const auto batch = [&](size_t target, OperationId operation_id, uint64_t value, int64_t tick) {
    const auto key = astl::GetStableTargetKey(*topology.GetTargets().at(target));
    REQUIRE(astl::ProtobufSerDes::SerializeCurrentBatch(key, {MakeSample(operation_id, AstlValue{value}, tick)},
                                                        cache) == ASTL_STATUS_SUCCESS);
  };
  // The delta has a raw input but no output. The second target only produced counter samples.
  batch(0, 2, 7, 1);
  batch(0, 1, 11, 2);
  batch(0, 1, 0, 3);
  batch(1, 3, 21, 4);
  batch(2, 5, 9, 5);
  std::ofstream(cache / "string_pool.json") << R"({"strings":["stale"]})";

  REQUIRE(astl::ProtobufSerDes::SaveSession(topology, **manager, cache, archive) == ASTL_STATUS_SUCCESS);
  CHECK(original_sink.samples.empty());
  CHECK((*manager)->GetClockCorrelations().size() == 5);
  REQUIRE(astl::mz::UnzipDirectory(archive, output) == ASTL_STATUS_SUCCESS);
  CHECK_FALSE(fs::exists(output / "scmi__tlm-2.astl"));
  CHECK_FALSE(fs::exists(output / "string_pool.json"));

  std::ifstream topology_file(output / astl::kTopologyManagerFileName, std::ios::binary);
  auto          loaded = Deserialize<std::unique_ptr<astl::ITopologyManager>>(topology_file);
  REQUIRE(loaded);
  const auto& retained = (*loaded)->GetTargets();
  REQUIRE(retained.size() == 2);
  REQUIRE(retained[0]->Name() == "tlm-0");
  REQUIRE(retained[1]->Name() == "tlm-1");

  std::ifstream               metric_file(output / astl::kMetricManagerFileName, std::ios::binary);
  TrackingProcessedSampleSink sink;
  auto                        replay = Deserialize<std::unique_ptr<astl::MetricManager>>(metric_file, retained);
  REQUIRE(replay);
  REQUIRE((*replay)->RegisterProcessedSampleSink(&sink) == ASTL_STATUS_SUCCESS);
  CHECK((*replay)->GetClockCorrelations().size() == 2);
  CHECK((*replay)->GetMetricGroups().size() == 1);
  CHECK((*replay)->GetNumAvailableMetrics(retained[0].get()) == 1);
  CHECK((*replay)->GetNumAvailableCounters(retained[0].get()) == 0);
  CHECK((*replay)->GetNumAvailableMetrics(retained[1].get()) == 0);
  CHECK((*replay)->GetNumAvailableCounters(retained[1].get()) == 1);
  for (const auto& target : retained) {
    std::ifstream data(output / (astl::GetStableTargetKey(*target) + astl::kAstlFileExtension), std::ios::binary);
    auto          raw = Deserialize<std::vector<RawSampledData>>(data);
    REQUIRE(raw);
    astl::RawSamplesMap samples;
    samples.emplace(target.get(), std::move(*raw));
    REQUIRE((*replay)->ProcessRawSamples(samples) == ASTL_STATUS_SUCCESS);
  }
  REQUIRE(sink.samples.size() == 3);
  CHECK(sink.producers[0]->Id() == "test_metric");
  CHECK(sink.producers[1] == sink.producers[0]);
  CHECK(sink.producers[2]->Id() == "counter");
  CHECK(sink.samples[0].get<uint64_t>() == 11);
  CHECK(sink.samples[1].get<uint64_t>() == 0);
  CHECK(sink.samples[2].get<uint64_t>() == 21);
  CHECK(sink.samples[0].timestamp.time_since_epoch().count() == 2000);
  CHECK(sink.samples[1].timestamp.time_since_epoch().count() == 3000);
  CHECK(sink.samples[2].timestamp.time_since_epoch().count() == 4000);

  // A cache read failure must not be mistaken for a target with no samples.
  const auto data_path = cache / "scmi__tlm-0.astl";
  fs::rename(data_path, dir / "original");
  fs::create_directory(data_path);
  CHECK(astl::ProtobufSerDes::SaveSession(topology, **manager, cache, archive) == ASTL_STATUS_FILE_ERROR);
  CHECK_FALSE(fs::exists(cache / "session"));
  fs::remove(data_path);
  fs::rename(dir / "original", data_path);

  // Saving must leave the original delta input available for the next sample.
  batch(0, 2, 12, 6);
  REQUIRE(astl::ProtobufSerDes::SaveSession(topology, **manager, cache, archive) == ASTL_STATUS_SUCCESS);
  REQUIRE(astl::mz::UnzipDirectory(archive, dir / "updated") == ASTL_STATUS_SUCCESS);
  std::ifstream                 updated(dir / "updated" / astl::kMetricManagerFileName, std::ios::binary);
  astl::protobuf::MetricManager updated_proto;
  REQUIRE(updated_proto.ParseFromIstream(&updated));
  CHECK(updated_proto.metrics().metrics_size() == 2);
  CHECK(updated_proto.metric_groups_size() == 2);
  CHECK(updated_proto.operation_to_metric_map_size() == 3);
  CHECK(updated_proto.clock_correlations_size() == 3);
}

// NOLINTEND(readability-magic-numbers,readability-function-cognitive-complexity)

TEST_CASE("Serialize(IMetricManager) round-trips counters through MetricManager", "[MetricManager][protobuf]") {
  std::vector<std::unique_ptr<astl::ITarget>> targets;
  targets.push_back(
      MakeTarget("tlm-0", "unit-test target", astl::CollectorType::SCMI, "0xCAFEBABECAFEBABECAFEBABEBEEF0000"));
  const astl::ITarget* target = targets[0].get();
  REQUIRE(target != nullptr);

  astl::MetricManager metric_manager{MakeCaps(astl::CollectorType::SCMI)};
  auto                counter_config = std::make_unique<astl::MetricConfig>(
      astl::MetricConfig::RawCounterInfo{
                         .name = "raw_counter", .id = "counter::raw_counter", .type = ASTL_COUNTER_TYPE_VALUE},
      "unit-test counter", ASTL_UNITS_NONE, ASTL_VALUE_UINT64, ASTL_METRIC_IDENTIFIER_UNKNOWN, ASTL_METRIC_VALUE,
      astl::CollectorType::SCMI, astl::ScmiOperationBuilder{astl::ScmiDataEventId{0x42}}, astl::IdentityFormula{},
      ASTL_VALUE_UINT64);

  REQUIRE(metric_manager.RegisterCounter(std::move(counter_config), {target}) == ASTL_STATUS_SUCCESS);

  auto counters_or_err = metric_manager.GetAvailableCounters(target);
  REQUIRE(counters_or_err.has_value());
  REQUIRE(counters_or_err->size() == 1);

  const astl_counter_handle_t counter_handle = counters_or_err->front();
  auto operations_or_err = metric_manager.GetCounterRequiredOperations({&counter_handle, 1}, target);
  REQUIRE(operations_or_err.has_value());
  REQUIRE(operations_or_err->operationsOnSample.size() == 1);
  const auto operation_id = operations_or_err->operationsOnSample.front()->GetId();

  std::stringstream cache_stream(std::ios::in | std::ios::out | std::ios::binary);
  REQUIRE(astl::ProtobufSerDes::Serialize(static_cast<const astl::IMetricManager&>(metric_manager), cache_stream) ==
          ASTL_STATUS_SUCCESS);

  cache_stream.seekg(0);
  auto rebuilt_or_err = astl::ProtobufSerDes::Deserialize<std::unique_ptr<astl::IMetricManager>>(cache_stream, targets);
  REQUIRE(rebuilt_or_err.has_value());
  auto rebuilt_mgr = std::move(rebuilt_or_err.value());
  REQUIRE(rebuilt_mgr != nullptr);

  auto rebuilt_counters_or_err = rebuilt_mgr->GetAvailableCounters(target);
  REQUIRE(rebuilt_counters_or_err.has_value());
  REQUIRE(rebuilt_counters_or_err->size() == 1);

  astl_counter_props_t props{};
  REQUIRE(rebuilt_mgr->GetCounterProperties(rebuilt_counters_or_err->front(), &props) == ASTL_STATUS_SUCCESS);
  REQUIRE(std::string{props.name} == "raw_counter");
  REQUIRE(std::string{props.description} == "unit-test counter");
  REQUIRE(props.value_type == ASTL_VALUE_UINT64);
  REQUIRE(props.counter_type == ASTL_COUNTER_TYPE_VALUE);

  astl::ClockCorrelationMap corr;
  corr[operation_id] = astl::OperationClockCorrelation{astl::ProcessedSampleTimestamp{std::chrono::nanoseconds{0}},
                                                       uint64_t{0}, astl::MakeTickRatio<astl::SampleMicroseconds>()};
  rebuilt_mgr->SetClockCorrelations(corr);

  astl::RawSamplesMap samples_map;
  samples_map[target] = {MakeSample(operation_id, AstlValue{uint64_t{99}}, 1000)};  // NOLINT
  REQUIRE(rebuilt_mgr->ProcessRawSamples(samples_map) == ASTL_STATUS_SUCCESS);
}

TEST_CASE("Deserialize<MetricManager> defaults legacy counter types to COUNT", "[MetricManager][protobuf]") {
  const auto* target    = InstallSingleScmiTargetTlm0();
  const auto& targets   = astl::Orchestrator::GetInstance()->get()->GetTargets();
  auto        proto_mgr = BuildValidMetricManagerProto();
  AddCounterToMetricManagerProto(proto_mgr);
  std::stringstream cache_stream(std::ios::in | std::ios::out | std::ios::binary);
  REQUIRE(proto_mgr.SerializeToOstream(&cache_stream));
  cache_stream.seekg(0);
  auto rebuilt = astl::ProtobufSerDes::Deserialize<std::unique_ptr<astl::MetricManager>>(cache_stream, targets);
  REQUIRE(rebuilt.has_value());
  auto counters = (*rebuilt)->GetAvailableCounters(target);
  REQUIRE(counters.has_value());
  REQUIRE(counters->size() == 1);
  astl_counter_props_t props{};
  REQUIRE((*rebuilt)->GetCounterProperties(counters->front(), &props) == ASTL_STATUS_SUCCESS);
  REQUIRE(props.counter_type == ASTL_COUNTER_TYPE_COUNT);
}

TEST_CASE("Deserialize<MetricManager> rejects malformed counter payloads", "[MetricManager][protobuf]") {
  InstallSingleScmiTargetTlm0();
  const auto& orch    = astl::Orchestrator::GetInstance()->get();
  const auto& targets = orch->GetTargets();

  auto deserialize = [&targets](astl::protobuf::MetricManager& proto_mgr) {
    std::stringstream cache_stream(std::ios::in | std::ios::out | std::ios::binary);
    REQUIRE(proto_mgr.SerializeToOstream(&cache_stream));
    cache_stream.seekg(0);
    return astl::ProtobufSerDes::Deserialize<std::unique_ptr<astl::MetricManager>>(cache_stream, targets);
  };

  SECTION("missing target ids") {
    auto  proto_mgr = BuildValidMetricManagerProto();
    auto* raw       = AddCounterToMetricManagerProto(proto_mgr);
    raw->clear_target_ids();

    auto mgr_or_err = deserialize(proto_mgr);
    REQUIRE_FALSE(mgr_or_err.has_value());
    REQUIRE(mgr_or_err.error() == ASTL_STATUS_INVALID_VALUE_TYPE);
  }

  SECTION("duplicate target ids") {
    auto  proto_mgr = BuildValidMetricManagerProto();
    auto* raw       = AddCounterToMetricManagerProto(proto_mgr);
    raw->add_target_ids("tlm-0");

    auto mgr_or_err = deserialize(proto_mgr);
    REQUIRE_FALSE(mgr_or_err.has_value());
    REQUIRE(mgr_or_err.error() == ASTL_STATUS_INVALID_VALUE_TYPE);
  }

  SECTION("unknown target id") {
    auto  proto_mgr = BuildValidMetricManagerProto();
    auto* raw       = AddCounterToMetricManagerProto(proto_mgr);
    raw->set_target_ids(0, "missing-target");

    auto mgr_or_err = deserialize(proto_mgr);
    REQUIRE_FALSE(mgr_or_err.has_value());
    REQUIRE(mgr_or_err.error() == ASTL_STATUS_INVALID_VALUE_TYPE);
  }

  SECTION("invalid counter type") {
    auto  proto_mgr = BuildValidMetricManagerProto();
    auto* raw       = AddCounterToMetricManagerProto(proto_mgr);
    raw->mutable_config()->set_counter_type(99);

    auto mgr_or_err = deserialize(proto_mgr);
    REQUIRE_FALSE(mgr_or_err.has_value());
    REQUIRE(mgr_or_err.error() == ASTL_STATUS_INVALID_VALUE_TYPE);
  }

  SECTION("duplicate counter ids") {
    auto proto_mgr = BuildValidMetricManagerProto();
    AddCounterToMetricManagerProto(proto_mgr, "duplicate_counter");
    AddCounterToMetricManagerProto(proto_mgr, "duplicate_counter");

    auto mgr_or_err = deserialize(proto_mgr);
    REQUIRE_FALSE(mgr_or_err.has_value());
    REQUIRE(mgr_or_err.error() == ASTL_STATUS_INVALID_VALUE_TYPE);
  }
}

TEST_CASE("Deserialize<vector<MetricHandle>> rejects malformed metric payloads", "[MetricHandle][protobuf]") {
  std::vector<std::unique_ptr<astl::ITarget>> targets;
  targets.push_back(
      MakeTarget("tlm-0", "unit-test target", astl::CollectorType::SCMI, "0xCAFEBABECAFEBABECAFEBABEBEEF0000"));

  SECTION("missing target ids") {
    astl::protobuf::RawMetricVec proto_metrics;
    auto*                        raw = proto_metrics.add_metrics();
    raw->set_metric_id("test_metric");

    auto* cfg = raw->mutable_config();
    cfg->set_metric_name("test_metric");
    cfg->set_description("unit-test metric");
    cfg->set_units(static_cast<astl::protobuf::AstlUnits>(ASTL_UNITS_CELSIUS));
    cfg->set_value_type(static_cast<astl::protobuf::AstlValueType>(ASTL_VALUE_UINT64));
    cfg->set_input_value_type(static_cast<astl::protobuf::AstlValueType>(ASTL_VALUE_UINT64));
    cfg->set_metric_type(static_cast<astl::protobuf::AstlMetricType>(ASTL_METRIC_VALUE));
    cfg->set_identifier(static_cast<astl::protobuf::AstlMetricIdentifier>(ASTL_METRIC_IDENTIFIER_UNKNOWN));
    cfg->set_collector_type(static_cast<astl::protobuf::CollectorType>(astl::CollectorType::SCMI));

    std::stringstream cache_stream(std::ios::in | std::ios::out | std::ios::binary);
    REQUIRE(proto_metrics.SerializeToOstream(&cache_stream));
    cache_stream.seekg(0);

    auto handles_or_err =
        astl::ProtobufSerDes::Deserialize<std::vector<std::unique_ptr<astl::MetricHandle>>>(cache_stream, targets);
    REQUIRE_FALSE(handles_or_err.has_value());
    REQUIRE(handles_or_err.error() == ASTL_STATUS_INVALID_VALUE_TYPE);
  }

  SECTION("unknown target id") {
    astl::protobuf::RawMetricVec proto_metrics;
    auto*                        raw = proto_metrics.add_metrics();
    raw->set_metric_id("test_metric");
    raw->add_target_ids("missing-target");

    auto* cfg = raw->mutable_config();
    cfg->set_metric_name("test_metric");
    cfg->set_description("unit-test metric");
    cfg->set_units(static_cast<astl::protobuf::AstlUnits>(ASTL_UNITS_CELSIUS));
    cfg->set_value_type(static_cast<astl::protobuf::AstlValueType>(ASTL_VALUE_UINT64));
    cfg->set_input_value_type(static_cast<astl::protobuf::AstlValueType>(ASTL_VALUE_UINT64));
    cfg->set_metric_type(static_cast<astl::protobuf::AstlMetricType>(ASTL_METRIC_VALUE));
    cfg->set_identifier(static_cast<astl::protobuf::AstlMetricIdentifier>(ASTL_METRIC_IDENTIFIER_UNKNOWN));
    cfg->set_collector_type(static_cast<astl::protobuf::CollectorType>(astl::CollectorType::SCMI));

    std::stringstream cache_stream(std::ios::in | std::ios::out | std::ios::binary);
    REQUIRE(proto_metrics.SerializeToOstream(&cache_stream));
    cache_stream.seekg(0);

    auto handles_or_err =
        astl::ProtobufSerDes::Deserialize<std::vector<std::unique_ptr<astl::MetricHandle>>>(cache_stream, targets);
    REQUIRE_FALSE(handles_or_err.has_value());
    REQUIRE(handles_or_err.error() == ASTL_STATUS_INVALID_VALUE_TYPE);
  }

  SECTION("finite set metric missing finite set payload") {
    astl::protobuf::RawMetricVec proto_metrics;
    auto*                        raw = proto_metrics.add_metrics();
    raw->set_metric_id("finite_metric");
    raw->add_target_ids("tlm-0");

    auto* cfg = raw->mutable_config();
    cfg->set_metric_name("finite_metric");
    cfg->set_description("unit-test finite metric");
    cfg->set_units(static_cast<astl::protobuf::AstlUnits>(ASTL_UNITS_NONE));
    cfg->set_value_type(static_cast<astl::protobuf::AstlValueType>(ASTL_VALUE_UINT64));
    cfg->set_input_value_type(static_cast<astl::protobuf::AstlValueType>(ASTL_VALUE_UINT64));
    cfg->set_metric_type(static_cast<astl::protobuf::AstlMetricType>(ASTL_METRIC_FINITE_SET_VALUE));
    cfg->set_identifier(static_cast<astl::protobuf::AstlMetricIdentifier>(ASTL_METRIC_IDENTIFIER_UNKNOWN));
    cfg->set_collector_type(static_cast<astl::protobuf::CollectorType>(astl::CollectorType::SCMI));

    std::stringstream cache_stream(std::ios::in | std::ios::out | std::ios::binary);
    REQUIRE(proto_metrics.SerializeToOstream(&cache_stream));
    cache_stream.seekg(0);

    auto handles_or_err =
        astl::ProtobufSerDes::Deserialize<std::vector<std::unique_ptr<astl::MetricHandle>>>(cache_stream, targets);
    REQUIRE_FALSE(handles_or_err.has_value());
    REQUIRE(handles_or_err.error() == ASTL_STATUS_INVALID_VALUE_TYPE);
  }
}

TEST_CASE("Deserialize<MetricManager> fails on invalid protobuf input", "[MetricManager][protobuf]") {
  std::stringstream cache_stream(std::ios::in | std::ios::out | std::ios::binary);
  cache_stream << "this is not a valid MetricManager protobuf";

  cache_stream.seekg(0);
  auto mgr_or_err = astl::ProtobufSerDes::Deserialize<std::unique_ptr<astl::MetricManager>>(cache_stream, {});

  REQUIRE_FALSE(mgr_or_err.has_value());
  REQUIRE(mgr_or_err.error() == ASTL_STATUS_INTERNAL_ERROR);
}

TEST_CASE(
    "Deserialize<MetricManager> rebuilds capabilities, metrics "
    "and operation map",
    "[MetricManager][protobuf]") {
  // Arrange: Orchestrator with a target that matches the proto's target_id
  InstallSingleScmiTargetTlm0();
  const auto& orch    = astl::Orchestrator::GetInstance()->get();
  const auto& targets = orch->GetTargets();

  auto proto_mgr = BuildValidMetricManagerProto();

  // Add one operation->(metric,target) mapping
  auto* op_entry = proto_mgr.add_operation_to_metric_map();
  op_entry->set_operation_id(42U);  // NOLINT
  op_entry->set_metric_id("test_metric");
  op_entry->set_target_id("tlm-0");

  std::stringstream cache_stream(std::ios::in | std::ios::out | std::ios::binary);
  REQUIRE(proto_mgr.SerializeToOstream(&cache_stream));
  cache_stream.seekg(0);

  // Act
  auto mgr_or_err = Deserialize<std::unique_ptr<astl::MetricManager>>(cache_stream, targets);

  // Assert: deserialization succeeds and at least one metric handle exists
  REQUIRE(mgr_or_err.has_value());
  auto mgr = std::move(mgr_or_err.value());
  REQUIRE(mgr != nullptr);

  // Use the rebuilt routing map to prove the operation map is target-scoped and functional.
  auto metrics_or_err = mgr->GetAvailableMetrics(targets[0].get());
  REQUIRE(metrics_or_err.has_value());
  REQUIRE_FALSE(metrics_or_err->empty());
  const auto* first_handle = static_cast<const astl::MetricHandle*>((*metrics_or_err)[0]);
  REQUIRE(first_handle != nullptr);
  REQUIRE(first_handle->config != nullptr);
  REQUIRE(first_handle->config->InputValueType() == first_handle->config->ValueType());

  astl::ClockCorrelationMap corr;
  corr[42U] = astl::OperationClockCorrelation{astl::ProcessedSampleTimestamp{std::chrono::nanoseconds{0}}, uint64_t{0},
                                              astl::MakeTickRatio<astl::SampleMicroseconds>()};
  mgr->SetClockCorrelations(corr);

  astl::RawSamplesMap samples_map;
  samples_map[targets[0].get()] = {MakeSample(42U, AstlValue{uint64_t{77}}, 1000)};  // NOLINT
  REQUIRE(mgr->ProcessRawSamples(samples_map) == ASTL_STATUS_SUCCESS);
}

TEST_CASE("Deserialize<MetricManager> rejects metric groups without top-level metadata", "[MetricManager][protobuf]") {
  InstallSingleScmiTargetTlm0();
  const auto& orch    = astl::Orchestrator::GetInstance()->get();
  const auto& targets = orch->GetTargets();

  auto proto_mgr = BuildValidMetricManagerProto();
  proto_mgr.mutable_metrics()->mutable_metrics(0)->mutable_config()->add_metric_groups("thermal");

  std::stringstream cache_stream(std::ios::in | std::ios::out | std::ios::binary);
  REQUIRE(proto_mgr.SerializeToOstream(&cache_stream));
  cache_stream.seekg(0);

  auto mgr_or_err = Deserialize<std::unique_ptr<astl::MetricManager>>(cache_stream, targets);
  REQUIRE_FALSE(mgr_or_err.has_value());
  REQUIRE(mgr_or_err.error() == ASTL_STATUS_BAD_CONFIGURATION);
}

TEST_CASE("Deserialize<MetricManager> restores explicit lifecycle event association", "[MetricManager][protobuf]") {
  InstallSingleScmiTargetTlm0();
  const auto& targets   = astl::Orchestrator::GetInstance()->get()->GetTargets();
  auto        proto_mgr = BuildValidMetricManagerProto();
  auto*       config    = proto_mgr.mutable_metrics()->mutable_metrics(0)->mutable_config();
  config->set_metric_type(static_cast<astl::protobuf::AstlMetricType>(ASTL_METRIC_EVENT));
  config->set_units(static_cast<astl::protobuf::AstlUnits>(ASTL_UNITS_NONE));
  config->set_collector_type(static_cast<astl::protobuf::CollectorType>(astl::CollectorType::ASTL_NATIVE));
  auto* event = config->mutable_event_metric();
  event->set_is_lifecycle_event(true);
  auto* mapping = event->add_value_names();
  mapping->mutable_value()->set_uint64_value(static_cast<uint64_t>(astl::LifecycleEventType::PAUSE));
  mapping->set_name(std::string{astl::kLifecyclePauseEventName});
  mapping->set_description("Collection paused on this target");

  std::stringstream cache_stream(std::ios::in | std::ios::out | std::ios::binary);
  REQUIRE(proto_mgr.SerializeToOstream(&cache_stream));
  cache_stream.seekg(0);
  auto manager = Deserialize<std::unique_ptr<astl::MetricManager>>(cache_stream, targets);
  REQUIRE(manager.has_value());
  REQUIRE((*manager)->GetLifecycleEventMetricOnTarget(targets[0].get()) != nullptr);
  auto handles = (*manager)->GetAvailableMetrics(targets[0].get());
  REQUIRE(handles.has_value());
  const auto* handle       = static_cast<const astl::MetricHandle*>((*handles)[0]);
  const auto* event_config = dynamic_cast<const astl::EventMetricConfig*>(handle->config.get());
  REQUIRE(event_config != nullptr);
  REQUIRE(event_config->IsLifecycleEvent());
  REQUIRE(event_config->GetEventValueInfo().at(astl::AstlValue{uint64_t{0}}).name == astl::kLifecyclePauseEventName);

  // Lifecycle events are valid outputs even with no ordinary operation routes.
  TrackingProcessedSampleSink sink;
  REQUIRE((*manager)->RegisterProcessedSampleSink(&sink) == ASTL_STATUS_SUCCESS);
  astl::RawSamplesMap samples;
  samples[targets[0].get()].push_back(RawSampledData::PauseMarker(astl::ProcessedSampleTimestamp{}));
  REQUIRE((*manager)->ProcessRawSamples(samples) == ASTL_STATUS_SUCCESS);
  REQUIRE(sink.samples.size() == 1);
  CHECK(sink.samples.front().get<uint64_t>() == 0);
}

TEST_CASE("Deserialize<MetricManager> rejects event configs without explicit event payload",
          "[MetricManager][protobuf]") {
  InstallSingleScmiTargetTlm0();
  const auto& targets   = astl::Orchestrator::GetInstance()->get()->GetTargets();
  auto        proto_mgr = BuildValidMetricManagerProto();
  proto_mgr.mutable_metrics()->mutable_metrics(0)->mutable_config()->set_metric_type(
      static_cast<astl::protobuf::AstlMetricType>(ASTL_METRIC_EVENT));

  std::stringstream cache_stream(std::ios::in | std::ios::out | std::ios::binary);
  REQUIRE(proto_mgr.SerializeToOstream(&cache_stream));
  cache_stream.seekg(0);
  auto manager = Deserialize<std::unique_ptr<astl::MetricManager>>(cache_stream, targets);
  REQUIRE_FALSE(manager.has_value());
  REQUIRE(manager.error() == ASTL_STATUS_INVALID_VALUE_TYPE);
}

TEST_CASE("Deserialize<MetricManager> rejects floating-point event metrics", "[MetricManager][protobuf]") {
  InstallSingleScmiTargetTlm0();
  const auto& targets   = astl::Orchestrator::GetInstance()->get()->GetTargets();
  auto        proto_mgr = BuildValidMetricManagerProto();
  auto*       config    = proto_mgr.mutable_metrics()->mutable_metrics(0)->mutable_config();
  config->set_metric_type(static_cast<astl::protobuf::AstlMetricType>(ASTL_METRIC_EVENT));
  config->set_value_type(static_cast<astl::protobuf::AstlValueType>(ASTL_VALUE_FLOAT32));
  config->mutable_event_metric();

  std::stringstream cache_stream(std::ios::in | std::ios::out | std::ios::binary);
  REQUIRE(proto_mgr.SerializeToOstream(&cache_stream));
  cache_stream.seekg(0);
  auto manager = Deserialize<std::unique_ptr<astl::MetricManager>>(cache_stream, targets);
  REQUIRE_FALSE(manager.has_value());
  REQUIRE(manager.error() == ASTL_STATUS_INVALID_VALUE_TYPE);
}

TEST_CASE("Deserialize<MetricManager> rejects reserved lifecycle names on ordinary event metrics",
          "[MetricManager][protobuf]") {
  InstallSingleScmiTargetTlm0();
  const auto& targets   = astl::Orchestrator::GetInstance()->get()->GetTargets();
  auto        proto_mgr = BuildValidMetricManagerProto();
  auto*       config    = proto_mgr.mutable_metrics()->mutable_metrics(0)->mutable_config();
  config->set_metric_type(static_cast<astl::protobuf::AstlMetricType>(ASTL_METRIC_EVENT));
  auto* mapping = config->mutable_event_metric()->add_value_names();
  mapping->mutable_value()->set_uint64_value(static_cast<uint64_t>(astl::LifecycleEventType::PAUSE));
  mapping->set_name(std::string{astl::kLifecyclePauseEventName});
  mapping->set_description("Reserved lifecycle event");

  std::stringstream cache_stream(std::ios::in | std::ios::out | std::ios::binary);
  REQUIRE(proto_mgr.SerializeToOstream(&cache_stream));
  cache_stream.seekg(0);
  auto manager = Deserialize<std::unique_ptr<astl::MetricManager>>(cache_stream, targets);
  REQUIRE_FALSE(manager.has_value());
  REQUIRE(manager.error() == ASTL_STATUS_BAD_CONFIGURATION);
}

TEST_CASE("Deserialize<MetricManager> rejects malformed procfs composite metrics", "[MetricManager][protobuf]") {
  InstallSingleScmiTargetTlm0();
  const auto& targets = astl::Orchestrator::GetInstance()->get()->GetTargets();

  const auto build_composite_proto = []() {
    auto  proto_manager = BuildValidMetricManagerProto();
    auto* config        = proto_manager.mutable_metrics()->mutable_metrics(0)->mutable_config();
    config->set_collector_type(static_cast<astl::protobuf::CollectorType>(astl::CollectorType::PROCFS));
    auto* composite = config->mutable_procfs_composite();
    composite->add_input_names("first");
    composite->add_input_names("second");
    composite->set_formula("first + second");
    return proto_manager;
  };

  const auto deserialize = [&targets](astl::protobuf::MetricManager& proto_manager) {
    std::stringstream cache_stream(std::ios::in | std::ios::out | std::ios::binary);
    REQUIRE(proto_manager.SerializeToOstream(&cache_stream));
    cache_stream.seekg(0);
    return Deserialize<std::unique_ptr<astl::MetricManager>>(cache_stream, targets);
  };

  SECTION("duplicate input names") {
    auto  proto_manager = build_composite_proto();
    auto* composite = proto_manager.mutable_metrics()->mutable_metrics(0)->mutable_config()->mutable_procfs_composite();
    composite->set_input_names(1, "first");
    for (uint32_t operation_id : {41U, 42U}) {
      auto* operation = proto_manager.add_operation_to_metric_map();
      operation->set_operation_id(operation_id);
      operation->set_metric_id("test_metric");
      operation->set_target_id("tlm-0");
    }

    auto result = deserialize(proto_manager);
    REQUIRE_FALSE(result.has_value());
    REQUIRE(result.error() == ASTL_STATUS_INVALID_VALUE_TYPE);
  }
}

TEST_CASE("Deserialize<MetricManager> rejects invalid operation map references", "[MetricManager][protobuf]") {
  InstallSingleScmiTargetTlm0();
  const auto& orch    = astl::Orchestrator::GetInstance()->get();
  const auto& targets = orch->GetTargets();

  for (const auto operation_id :
       {static_cast<uint32_t>(astl::kOperationIdInvalid), static_cast<uint32_t>(astl::kOperationIdInvalid) + 1U}) {
    DYNAMIC_SECTION("invalid operation id " << operation_id) {
      auto proto_mgr = BuildValidMetricManagerProto();

      auto* op_entry = proto_mgr.add_operation_to_metric_map();
      op_entry->set_operation_id(operation_id);
      op_entry->set_metric_id("test_metric");
      op_entry->set_target_id("tlm-0");

      std::stringstream cache_stream(std::ios::in | std::ios::out | std::ios::binary);
      REQUIRE(proto_mgr.SerializeToOstream(&cache_stream));
      cache_stream.seekg(0);

      auto mgr_or_err = Deserialize<std::unique_ptr<astl::MetricManager>>(cache_stream, targets);
      REQUIRE_FALSE(mgr_or_err.has_value());
      REQUIRE(mgr_or_err.error() == ASTL_STATUS_INVALID_VALUE_TYPE);
    }
  }

  SECTION("unknown metric id") {
    auto proto_mgr = BuildValidMetricManagerProto();

    auto* op_entry = proto_mgr.add_operation_to_metric_map();
    op_entry->set_operation_id(42U);
    op_entry->set_metric_id("missing_metric");
    op_entry->set_target_id("tlm-0");

    std::stringstream cache_stream(std::ios::in | std::ios::out | std::ios::binary);
    REQUIRE(proto_mgr.SerializeToOstream(&cache_stream));
    cache_stream.seekg(0);

    auto mgr_or_err = Deserialize<std::unique_ptr<astl::MetricManager>>(cache_stream, targets);
    REQUIRE_FALSE(mgr_or_err.has_value());
    REQUIRE(mgr_or_err.error() == ASTL_STATUS_INVALID_VALUE_TYPE);
  }

  SECTION("unknown target id for valid metric") {
    auto proto_mgr = BuildValidMetricManagerProto();

    auto* op_entry = proto_mgr.add_operation_to_metric_map();
    op_entry->set_operation_id(42U);
    op_entry->set_metric_id("test_metric");
    op_entry->set_target_id("missing-target");

    std::stringstream cache_stream(std::ios::in | std::ios::out | std::ios::binary);
    REQUIRE(proto_mgr.SerializeToOstream(&cache_stream));
    cache_stream.seekg(0);

    auto mgr_or_err = Deserialize<std::unique_ptr<astl::MetricManager>>(cache_stream, targets);
    REQUIRE_FALSE(mgr_or_err.has_value());
    REQUIRE(mgr_or_err.error() == ASTL_STATUS_INVALID_VALUE_TYPE);
  }
}

TEST_CASE("Deserialize<MetricManager> rejects duplicate metric ids", "[MetricManager][protobuf]") {
  std::vector<std::unique_ptr<astl::ITarget>> targets;
  targets.push_back(
      MakeTarget("tlm-0", "unit-test target", astl::CollectorType::SCMI, "0xCAFEBABECAFEBABECAFEBABEBEEF0000"));

  auto  proto_mgr        = BuildValidMetricManagerProto();
  auto* duplicate_metric = proto_mgr.mutable_metrics()->add_metrics();
  duplicate_metric->set_metric_id("test_metric");
  duplicate_metric->add_target_ids("tlm-0");

  auto* cfg = duplicate_metric->mutable_config();
  cfg->set_metric_name("duplicate_test_metric");
  cfg->set_description("duplicate unit-test metric");
  cfg->set_units(static_cast<astl::protobuf::AstlUnits>(ASTL_UNITS_CELSIUS));
  cfg->set_value_type(static_cast<astl::protobuf::AstlValueType>(ASTL_VALUE_UINT64));
  cfg->set_input_value_type(static_cast<astl::protobuf::AstlValueType>(ASTL_VALUE_UINT64));
  cfg->set_metric_type(static_cast<astl::protobuf::AstlMetricType>(ASTL_METRIC_VALUE));
  cfg->set_identifier(static_cast<astl::protobuf::AstlMetricIdentifier>(ASTL_METRIC_IDENTIFIER_UNKNOWN));
  cfg->set_collector_type(static_cast<astl::protobuf::CollectorType>(astl::CollectorType::SCMI));

  std::stringstream cache_stream(std::ios::in | std::ios::out | std::ios::binary);
  REQUIRE(proto_mgr.SerializeToOstream(&cache_stream));
  cache_stream.seekg(0);

  auto mgr_or_err = Deserialize<std::unique_ptr<astl::MetricManager>>(cache_stream, targets);
  REQUIRE_FALSE(mgr_or_err.has_value());
  REQUIRE(mgr_or_err.error() == ASTL_STATUS_INVALID_VALUE_TYPE);
}

TEST_CASE("MetricHandle protobuf round-trips grouped metrics across supported concrete types",
          "[MetricHandle][protobuf][roundtrip]") {
  REQUIRE(InitializeTestRuntime() == ASTL_STATUS_SUCCESS);
  auto orch_expected = astl::Orchestrator::GetInstance();
  REQUIRE(orch_expected.has_value());

  auto* orch = orch_expected->get().get();
  REQUIRE(orch != nullptr);

  {
    std::vector<std::unique_ptr<astl::ITarget>> targets;
    targets.push_back(
        MakeTarget("tlm-0", "unit-test target 0", astl::CollectorType::SCMI, "0xCAFEBABECAFEBABECAFEBABEBEEF0000"));
    targets.push_back(
        MakeTarget("tlm-1", "unit-test target 1", astl::CollectorType::SCMI, "0xCAFEBABECAFEBABECAFEBABEBEEF0001"));
    REQUIRE(orch->SetTargets(std::move(targets)) == ASTL_STATUS_SUCCESS);
  }

  const auto& targets = orch->GetTargets();
  REQUIRE(targets.size() == 2);
  const astl::ITarget* target0 = targets[0].get();
  const astl::ITarget* target1 = targets[1].get();
  REQUIRE(target0 != nullptr);
  REQUIRE(target1 != nullptr);

  SECTION("event metric preserves groups and both targets") {
    astl::MetricHandle                      handle;
    astl::EventMetricConfig::ValueToInfoMap mappings{
        {astl::AstlValue{uint64_t{0}}, {std::string{astl::kLifecyclePauseEventName}, "Collection paused"}  },
        {astl::AstlValue{uint64_t{1}}, {std::string{astl::kLifecycleResumeEventName}, "Collection resumed"}},
    };
    handle.config = std::make_unique<astl::EventMetricConfig>(
        "event_metric", "event metric with groups", ASTL_UNITS_NONE, ASTL_VALUE_UINT64, ASTL_METRIC_IDENTIFIER_UNKNOWN,
        astl::CollectorType::SCMI, astl::NullOperationBuilder{}, std::move(mappings), true, astl::IdentityFormula{},
        ASTL_VALUE_UINT64, std::vector<std::string>{"thermal", "lifecycle"});
    auto* cfg = dynamic_cast<astl::EventMetricConfig*>(handle.config.get());
    REQUIRE(cfg != nullptr);

    handle.target_to_metric_map.emplace(target0, std::make_unique<astl::EventMetric>(cfg, target0, nullptr));
    handle.target_to_metric_map.emplace(target1, std::make_unique<astl::EventMetric>(cfg, target1, nullptr));

    std::stringstream cache_stream(std::ios::in | std::ios::out | std::ios::binary);
    REQUIRE(Serialize(handle, cache_stream) == ASTL_STATUS_SUCCESS);

    cache_stream.seekg(0);
    auto rebuilt_or_err = Deserialize<std::vector<std::unique_ptr<astl::MetricHandle>>>(cache_stream, targets);
    REQUIRE(rebuilt_or_err.has_value());
    REQUIRE(rebuilt_or_err->size() == 1);

    const auto& rebuilt = rebuilt_or_err->at(0);
    REQUIRE(rebuilt->config != nullptr);
    REQUIRE(rebuilt->config->MetricType() == ASTL_METRIC_EVENT);
    REQUIRE(rebuilt->config->MetricGroups() == std::vector<std::string>{"thermal", "lifecycle"});
    const auto* rebuilt_event_config = dynamic_cast<const astl::EventMetricConfig*>(rebuilt->config.get());
    REQUIRE(rebuilt_event_config != nullptr);
    REQUIRE(rebuilt_event_config->IsLifecycleEvent());
    REQUIRE(rebuilt_event_config->GetEventValueInfo().size() == 2);
    REQUIRE(rebuilt_event_config->GetEventValueInfo().at(astl::AstlValue{uint64_t{1}}).name ==
            astl::kLifecycleResumeEventName);
    REQUIRE(rebuilt->target_to_metric_map.size() == 2);
    REQUIRE(dynamic_cast<astl::EventMetric*>(rebuilt->target_to_metric_map.at(target0).get()) != nullptr);
    REQUIRE(dynamic_cast<astl::EventMetric*>(rebuilt->target_to_metric_map.at(target1).get()) != nullptr);
  }

  SECTION("delta metric round-trips") {
    astl::MetricHandle handle;
    handle.config = std::make_unique<astl::MetricConfig>(
        "delta_metric", "delta metric", ASTL_UNITS_NONE, ASTL_VALUE_UINT64, ASTL_METRIC_IDENTIFIER_UNKNOWN,
        ASTL_METRIC_DELTA, astl::CollectorType::SCMI, astl::NullOperationBuilder{});
    auto* cfg = handle.config.get();

    handle.target_to_metric_map.emplace(target0, std::make_unique<astl::DeltaMetric>(cfg, target0, nullptr));
    handle.target_to_metric_map.emplace(target1, std::make_unique<astl::DeltaMetric>(cfg, target1, nullptr));

    std::stringstream cache_stream(std::ios::in | std::ios::out | std::ios::binary);
    REQUIRE(Serialize(handle, cache_stream) == ASTL_STATUS_SUCCESS);

    cache_stream.seekg(0);
    auto rebuilt_or_err = Deserialize<std::vector<std::unique_ptr<astl::MetricHandle>>>(cache_stream, targets);
    REQUIRE(rebuilt_or_err.has_value());
    REQUIRE(rebuilt_or_err->size() == 1);
    REQUIRE(rebuilt_or_err->at(0)->config->MetricType() == ASTL_METRIC_DELTA);
    REQUIRE(rebuilt_or_err->at(0)->target_to_metric_map.size() == 2);
    REQUIRE(dynamic_cast<astl::DeltaMetric*>(rebuilt_or_err->at(0)->target_to_metric_map.at(target0).get()) != nullptr);
    REQUIRE(dynamic_cast<astl::DeltaMetric*>(rebuilt_or_err->at(0)->target_to_metric_map.at(target1).get()) != nullptr);
  }

  SECTION("rate metric round-trips") {
    astl::MetricHandle handle;
    handle.config = std::make_unique<astl::MetricConfig>(
        "rate_metric", "rate metric", ASTL_UNITS_NONE, ASTL_VALUE_UINT64, ASTL_METRIC_IDENTIFIER_UNKNOWN,
        ASTL_METRIC_RATE, astl::CollectorType::SCMI, astl::NullOperationBuilder{});
    auto* cfg = handle.config.get();

    handle.target_to_metric_map.emplace(target0, std::make_unique<astl::RateMetric>(cfg, target0, nullptr));
    handle.target_to_metric_map.emplace(target1, std::make_unique<astl::RateMetric>(cfg, target1, nullptr));

    std::stringstream cache_stream(std::ios::in | std::ios::out | std::ios::binary);
    REQUIRE(Serialize(handle, cache_stream) == ASTL_STATUS_SUCCESS);

    cache_stream.seekg(0);
    auto rebuilt_or_err = Deserialize<std::vector<std::unique_ptr<astl::MetricHandle>>>(cache_stream, targets);
    REQUIRE(rebuilt_or_err.has_value());
    REQUIRE(rebuilt_or_err->size() == 1);
    REQUIRE(rebuilt_or_err->at(0)->config->MetricType() == ASTL_METRIC_RATE);
    REQUIRE(rebuilt_or_err->at(0)->target_to_metric_map.size() == 2);
    REQUIRE(dynamic_cast<astl::RateMetric*>(rebuilt_or_err->at(0)->target_to_metric_map.at(target0).get()) != nullptr);
    REQUIRE(dynamic_cast<astl::RateMetric*>(rebuilt_or_err->at(0)->target_to_metric_map.at(target1).get()) != nullptr);
  }
}

TEST_CASE("Serialize(MetricHandle) rejects unsupported metric types", "[MetricHandle][protobuf]") {
  REQUIRE(InitializeTestRuntime() == ASTL_STATUS_SUCCESS);
  auto orch_expected = astl::Orchestrator::GetInstance();
  REQUIRE(orch_expected.has_value());
  auto* orch = orch_expected->get().get();
  REQUIRE(orch != nullptr);

  {
    std::vector<std::unique_ptr<astl::ITarget>> targets;
    targets.push_back(
        MakeTarget("tlm-0", "unit-test target", astl::CollectorType::SCMI, "0xCAFEBABECAFEBABECAFEBABEBEEF0000"));
    REQUIRE(orch->SetTargets(std::move(targets)) == ASTL_STATUS_SUCCESS);
  }

  const astl::ITarget* target = orch->GetTargets()[0].get();
  REQUIRE(target != nullptr);

  astl::MetricHandle handle;
  handle.config = std::make_unique<astl::MetricConfig>(
      "unknown_metric", "unsupported metric", ASTL_UNITS_NONE, ASTL_VALUE_UINT64, ASTL_METRIC_IDENTIFIER_UNKNOWN,
      ASTL_METRIC_UNKNOWN, astl::CollectorType::SCMI, astl::NullOperationBuilder{});
  handle.target_to_metric_map.emplace(target,
                                      std::make_unique<astl::SampledValueMetric>(handle.config.get(), target, nullptr));

  std::stringstream cache_stream(std::ios::in | std::ios::out | std::ios::binary);
  REQUIRE(Serialize(handle, cache_stream) == ASTL_STATUS_INTERNAL_ERROR);
}

TEST_CASE("QNX sysutil CPU and memory samples replay without native access",
          "[MetricManager][protobuf][qnx_sysutil][loaded-session]") {
  const auto configuration = astl::AstlConfiguration::CreateConfiguration();
  REQUIRE(configuration.has_value());
  astl::BackendTargets targets;
  targets.push_back(std::make_unique<astl::QnxSysutilTarget>(std::vector<size_t>{0, 2}, true));
  const auto*         target = targets.front().get();
  astl::MetricManager manager{
      MakeCaps(astl::CollectorType::QNX_SYSUTIL), {{"cpu", "CPU"}, {"memory", "Memory"}}
  };
  REQUIRE(astl::RegisterQnxSysutilMetrics(*configuration,
                                          {
                                              {astl::CollectorType::QNX_SYSUTIL, {target}}
  },
                                          &manager) == ASTL_STATUS_SUCCESS);
  const auto handles = manager.GetAvailableMetrics(target);
  REQUIRE(handles.has_value());
  REQUIRE(handles->size() == 6);
  const auto operations = manager.GetRequiredOperations(*handles, target);
  REQUIRE(operations.has_value());
  REQUIRE(operations->operationsOnSample.size() == 6);
  astl::ClockCorrelationMap   correlations;
  std::vector<RawSampledData> raw;
  for (const auto& operation : operations->operationsOnSample) {
    const auto* read = dynamic_cast<const astl::QnxSysutilReadOperation*>(operation.get());
    REQUIRE(read != nullptr);
    switch (read->field) {
      case astl::QnxSysutilField::CPU_UTILIZATION: {
        double value = 25.0;
        if (read->cpu) {
          value = *read->cpu == 0 ? 50.0 : 0.0;
        }
        raw.push_back(MakeSample(operation->GetId(), AstlValue{value}, 1000));
        break;
      }
      case astl::QnxSysutilField::MEMORY_TOTAL:
        raw.push_back(MakeSample(operation->GetId(), AstlValue{uint64_t{1} << 34}, 1000));
        break;
      case astl::QnxSysutilField::MEMORY_USED:
        raw.push_back(MakeSample(operation->GetId(), AstlValue{uint64_t{3} << 32}, 1000));
        break;
      case astl::QnxSysutilField::MEMORY_UTILIZATION:
        raw.push_back(MakeSample(operation->GetId(), AstlValue{75.0}, 1000));
        break;
    }
    correlations[operation->GetId()] =
        astl::OperationClockCorrelation{astl::ProcessedSampleTimestamp{std::chrono::nanoseconds{0}}, uint64_t{0},
                                        astl::MakeTickRatio<astl::SampleMicroseconds>()};
  }
  manager.SetClockCorrelations(correlations);
  std::stringstream metric_stream;
  std::stringstream topology_stream;
  std::stringstream sample_stream;
  REQUIRE(Serialize(static_cast<const astl::IMetricManager&>(manager), metric_stream) == ASTL_STATUS_SUCCESS);
  astl::TopologyManager topology{std::move(targets)};
  REQUIRE(Serialize(topology, topology_stream) == ASTL_STATUS_SUCCESS);
  REQUIRE(Serialize(raw, sample_stream) == ASTL_STATUS_SUCCESS);
  auto restored_topology = Deserialize<std::unique_ptr<astl::ITopologyManager>>(topology_stream);
  REQUIRE(restored_topology.has_value());
  const auto& restored_targets = (*restored_topology)->GetTargets();
  REQUIRE(restored_targets.size() == 1);
  const auto* restored_target = restored_targets.front().get();
  CHECK(restored_target->GetCollectorType() == astl::CollectorType::QNX_SYSUTIL);
  CHECK(restored_target->Name() == "sysutil");
  CHECK(astl::GetStableTargetKey(*restored_target) == "qnx_sysutil__sysutil");
  auto restored = Deserialize<std::unique_ptr<astl::MetricManager>>(metric_stream, restored_targets);
  REQUIRE(restored.has_value());
  auto restored_raw = Deserialize<std::vector<RawSampledData>>(sample_stream);
  REQUIRE(restored_raw.has_value());
  REQUIRE(restored_raw->size() == raw.size());
  for (size_t index = 0; index < raw.size(); ++index) {
    CHECK((*restored_raw)[index].operation_id == raw[index].operation_id);
    CHECK((*restored_raw)[index].raw_tick == raw[index].raw_tick);
    CHECK((*restored_raw)[index].value == raw[index].value);
  }
  CHECK((*restored)->GetClockCorrelations() == correlations);
  TrackingProcessedSampleSink sink;
  REQUIRE((*restored)->RegisterProcessedSampleSink(&sink) == ASTL_STATUS_SUCCESS);
  astl::RawSamplesMap samples{
      {restored_target, std::move(*restored_raw)}
  };
  REQUIRE((*restored)->ProcessRawSamples(samples) == ASTL_STATUS_SUCCESS);
  REQUIRE(sink.samples.size() == 6);
  std::unordered_map<std::string, AstlValue> actual;
  for (size_t index = 0; index < sink.samples.size(); ++index) {
    actual.emplace(sink.producers[index]->Name(), sink.samples[index].value);
    CHECK(sink.samples[index].timestamp.time_since_epoch().count() == 1'000'000);
  }
  CHECK(actual == std::unordered_map<std::string, AstlValue>{
                      {"cpu.total.utilization", AstlValue{25.0}             },
                      {"cpu.0.utilization",     AstlValue{50.0}             },
                      {"cpu.2.utilization",     AstlValue{0.0}              },
                      {"memory.total",          AstlValue{uint64_t{1} << 34}},
                      {"memory.used",           AstlValue{uint64_t{3} << 32}},
                      {"memory.utilization",    AstlValue{75.0}             }
  });
  const auto restored_handles = (*restored)->GetAvailableMetrics(restored_target);
  REQUIRE(restored_handles.has_value());
  for (const auto* handle : *restored_handles) {
    astl_metric_props_t properties{};
    REQUIRE((*restored)->GetProperties(handle, &properties) == ASTL_STATUS_SUCCESS);
    const bool percent = std::string_view{properties.name}.ends_with(".utilization");
    CHECK(properties.units == (percent ? ASTL_UNITS_PERCENT : ASTL_UNITS_BYTES));
    CHECK(properties.value_type == (percent ? ASTL_VALUE_FLOAT64 : ASTL_VALUE_UINT64));
    CHECK(properties.metric_type == ASTL_METRIC_VALUE);
  }
}
