// SPDX-FileCopyrightText: Copyright 2026 Arm Limited and/or its affiliates <open-source-office@arm.com>
//
// SPDX-License-Identifier: Apache-2.0

#include <atomic>
#include <condition_variable>
#include <limits>
#include <mutex>
#include <sstream>

#include "../../test_includes.hpp"
#include "../../test_utilities.hpp"
#include "collector/collector_builder.hpp"
#include "collector/collector_manager.hpp"
#include "metric/metric_manager.hpp"
#include "output/summarizer.hpp"
#include "qnx_sysutil/qnx_sysutil_collector.hpp"
#include "qnx_sysutil/qnx_sysutil_metric_builder.hpp"
#include "qnx_sysutil/qnx_sysutil_operation_builder.hpp"
#include "serdes/protobuf_serdes.hpp"
#include "topology/topology_manager.hpp"

namespace {
using CpuSelection = astl::compat::optional<size_t>;

class QnxTestSink : public astl::IRawSampleSink {
 public:
  std::vector<astl::RawSampledData>                              samples;
  std::vector<astl::RawSampledData>                              markers;
  std::vector<astl::RawSampledData>                              records;
  std::unordered_map<astl::OperationId, astl::EmptyResultReason> outcomes;
  const astl::ITarget*                                           target{};
  astl_status_code                                               status{ASTL_STATUS_SUCCESS};
  unsigned                                                       batches{};

  auto SinkRawSamples(const astl::ITarget* source, std::span<astl::RawSampledData> values)
      -> astl_status_code override {
    target = source;
    ++batches;
    records.insert(records.end(), values.begin(), values.end());
    for (const auto& value : values) {
      (value.IsPauseResumeMarker() ? markers : samples).push_back(value);
    }
    return status;
  }
  auto SinkRawSampleOutcome(const astl::ITarget* source, astl::OperationId operation, astl::EmptyResultReason reason)
      -> void override {
    target              = source;
    outcomes[operation] = reason;
  }
};

auto CpuOperations(const std::vector<CpuSelection>& selected) -> astl::CollectionOperations {
  astl::OperationSequence reads;
  for (const auto cpu : selected) {
    reads.push_back(std::make_unique<astl::QnxCpuReadOperation>(cpu));
  }
  return {.operationsBeforeStart{},
          .operationsAtStart{},
          .operationsOnSample{std::move(reads)},
          .operationsAtStop{},
          .samplingInterval{},
          .requirements{astl::CollectorCapability{astl::CollectorType::QNX_SYSUTIL}}};
}

auto Parameters(astl_collection_mode_t mode = ASTL_COLLECTION_MODE_IMMEDIATE) -> astl_collection_params_t {
  astl_collection_params_t params{};
  params.collection_mode   = mode;
  params.sampling_interval = 1;
  return params;
}

struct QnxFixture {
  astl::QnxSysutilTarget target{
      std::vector<size_t>{0, 2}
  };
  astl::QnxCpuSnapshots current{
      {0, 100, 1000},
      {2, 100, 1000}
  };
  astl_status_code               status{ASTL_STATUS_SUCCESS};
  unsigned                       reads{};
  QnxTestSink                    sink;
  std::vector<astl::OperationId> ids;
  astl::QnxSysutilCollector      collector{
      std::vector<size_t>{0, 2},
      [this]() -> astl::compat::expected<astl::QnxCpuSnapshots, astl_status_code> {
        ++reads;
        if (status != ASTL_STATUS_SUCCESS) {
          return astl::compat::unexpected(status);
        }
        return current;
                          }
  };

  QnxFixture() { collector.SetRawSampleSink(&sink); }
  void Configure(astl_collection_mode_t           mode     = ASTL_COLLECTION_MODE_IMMEDIATE,
                 const std::vector<CpuSelection>& selected = {astl::compat::nullopt, size_t{0}, size_t{2}}) {
    auto operations = CpuOperations(selected);
    ids.clear();
    for (const auto& operation : operations.operationsOnSample) {
      ids.push_back(operation->GetId());
    }
    REQUIRE(collector.ConfigureCollection(astl::CollectionConfiguration{&target, std::move(operations),
                                                                        Parameters(mode)}) == ASTL_STATUS_SUCCESS);
  }
  void Advance() {
    current[0].monotonic_nanoseconds += 100;
    current[0].idle_nanoseconds += 100;
    current[1].monotonic_nanoseconds += 100;
  }
  void WarmUp() {
    REQUIRE(collector.ReadImmediate() == ASTL_STATUS_SUCCESS);
    CHECK(sink.samples.empty());
    for (const auto id : ids) {
      REQUIRE(sink.outcomes.contains(id));
      CHECK(sink.outcomes.at(id) == astl::EmptyResultReason::NO_NEW_SAMPLE);
    }
  }
};
}  // namespace

TEST_CASE("QNX CPU utilization handles idle busy and wide cumulative counters", "[qnx_sysutil]") {
  using astl::CalculateQnxCpuUtilization;
  CHECK(*CalculateQnxCpuUtilization({0, 100, 1000}, {0, 200, 1100}) == Catch::Approx(0.0));
  CHECK(*CalculateQnxCpuUtilization({0, 100, 1000}, {0, 100, 1100}) == Catch::Approx(100.0));
  CHECK(*CalculateQnxCpuUtilization({2, 100, 1000}, {2, 175, 1100}) == Catch::Approx(25.0));
  constexpr uint64_t wide_elapsed = 17477362246067780644ULL;
  REQUIRE(*CalculateQnxCpuUtilization({0, 0, 0}, {0, 0, wide_elapsed}) == 100.0);
  const auto max = std::numeric_limits<uint64_t>::max();
  CHECK(*CalculateQnxCpuUtilization({2, max - 100, max - 100}, {2, max - 25, max}) == Catch::Approx(25.0));
}

TEST_CASE("QNX aggregate weights elapsed CPU time and avoids integer sum overflow", "[qnx_sysutil]") {
  const astl::QnxCpuSnapshots previous{
      {0, 0, 0},
      {2, 0, 0}
  };
  const astl::QnxCpuSnapshots unequal_intervals{
      {0, 0,   100},
      {2, 300, 300}
  };
  const auto weighted = astl::CalculateQnxTotalCpuUtilization(previous, unequal_intervals);
  REQUIRE(weighted.has_value());
  CHECK(*weighted == Catch::Approx(25.0));
  constexpr uint64_t          wide_elapsed = 17477362246067780644ULL;
  const astl::QnxCpuSnapshots wide{
      {0, 0, wide_elapsed},
      {2, 0, wide_elapsed}
  };
  CHECK(*astl::CalculateQnxTotalCpuUtilization(previous, wide) == 100.0);
}

TEST_CASE("QNX invalid counters and changed CPU identities do not become percentages", "[qnx_sysutil]") {
  using astl::CalculateQnxCpuUtilization;
  CHECK_FALSE(CalculateQnxCpuUtilization({0, 100, 1000}, {0, 100, 1000}));
  CHECK_FALSE(CalculateQnxCpuUtilization({0, 100, 1000}, {0, 100, 999}));
  CHECK_FALSE(CalculateQnxCpuUtilization({0, 100, 1000}, {0, 99, 1100}));
  CHECK_FALSE(CalculateQnxCpuUtilization({0, 100, 1000}, {0, 201, 1100}));
  CHECK_FALSE(CalculateQnxCpuUtilization({0, 100, 1000}, {2, 100, 1100}));
  const astl::QnxCpuSnapshots previous{
      {0, 100, 1000},
      {2, 100, 1000}
  };
  const astl::QnxCpuSnapshots current{
      {0, 200, 1100},
      {2, 100, 1100}
  };
  CHECK(*astl::CalculateQnxTotalCpuUtilization(previous, current) == Catch::Approx(50.0));
  CHECK_FALSE(astl::CalculateQnxTotalCpuUtilization({}, {}));
  CHECK_FALSE(astl::CalculateQnxTotalCpuUtilization({}, current));
  CHECK_FALSE(astl::CalculateQnxTotalCpuUtilization(previous, std::span{current}.first(1)));
  auto invalid = current;
  SECTION("one invalid CPU invalidates the total") { invalid[0].idle_nanoseconds = 201; }
  SECTION("same count different identities") { invalid[1].cpu = 1; }
  SECTION("reordered identities") { std::swap(invalid[0], invalid[1]); }
  CHECK_FALSE(astl::CalculateQnxTotalCpuUtilization(previous, invalid));
}

TEST_CASE("QNX selected CPUs share one snapshot and keep sparse logical IDs", "[qnx_sysutil]") {
  QnxFixture fixture;
  SECTION("aggregate and both CPUs") { fixture.Configure(); }
  SECTION("selected CPU only") { fixture.Configure(ASTL_COLLECTION_MODE_IMMEDIATE, {size_t{2}}); }
  fixture.WarmUp();
  CHECK(fixture.reads == 1);
  fixture.Advance();
  REQUIRE(fixture.collector.ReadImmediate() == ASTL_STATUS_SUCCESS);
  CHECK(fixture.reads == 2);
  REQUIRE(fixture.sink.samples.size() == fixture.ids.size());
  CHECK(fixture.sink.batches == 1);
  CHECK(fixture.sink.target == &fixture.target);
  CHECK(fixture.sink.samples.back().get<double>() == Catch::Approx(100.0));
  if (fixture.ids.size() == 3) {
    CHECK(fixture.sink.samples[0].get<double>() == Catch::Approx(50.0));
    CHECK(fixture.sink.samples[1].get<double>() == Catch::Approx(0.0));
  }
  for (size_t index = 0; index < fixture.ids.size(); ++index) {
    CHECK(fixture.sink.samples[index].operation_id == fixture.ids[index]);
    CHECK(fixture.sink.samples[index].raw_tick == fixture.sink.samples.front().raw_tick);
  }
}

TEST_CASE("QNX dropped intervals preserve real baselines and unaffected CPU samples", "[qnx_sysutil]") {
  QnxFixture fixture;
  fixture.Configure();
  fixture.WarmUp();
  fixture.current = {
      {0, 201, 1100},
      {2, 200, 1100}
  };
  REQUIRE(fixture.collector.ReadImmediate() == ASTL_STATUS_SUCCESS);
  REQUIRE(fixture.sink.samples.size() == 1);
  CHECK(fixture.sink.samples.front().operation_id == fixture.ids[2]);
  CHECK(fixture.sink.outcomes.at(fixture.ids[0]) == astl::EmptyResultReason::SAMPLE_DROPPED);
  CHECK(fixture.sink.outcomes.at(fixture.ids[1]) == astl::EmptyResultReason::SAMPLE_DROPPED);
  fixture.sink.samples.clear();
  fixture.current = {
      {0, 301, 1200},
      {2, 300, 1200}
  };
  REQUIRE(fixture.collector.ReadImmediate() == ASTL_STATUS_SUCCESS);
  REQUIRE(fixture.sink.samples.size() == 3);
  for (const auto& sample : fixture.sink.samples) {
    CHECK(sample.get<double>() == Catch::Approx(0.0));
    CHECK(fixture.sink.outcomes.at(sample.operation_id) == astl::EmptyResultReason::UNKNOWN);
  }
}

TEST_CASE("QNX native failures and topology changes reset rather than bridge intervals", "[qnx_sysutil]") {
  QnxFixture fixture;
  fixture.Configure();
  fixture.WarmUp();
  astl_status_code expected = ASTL_STATUS_BAD_CONFIGURATION;
  SECTION("native clock failure") {
    fixture.status = ASTL_STATUS_INTERNAL_ERROR;
    expected       = fixture.status;
  }
  SECTION("CPU removed") { fixture.current.pop_back(); }
  SECTION("CPU identity replaced") { fixture.current[1].cpu = 1; }
  SECTION("CPU identities reordered") { std::swap(fixture.current[0], fixture.current[1]); }
  SECTION("CPU identity duplicated") { fixture.current[1].cpu = 0; }
  REQUIRE(fixture.collector.ReadImmediate() == expected);
  CHECK(fixture.sink.samples.empty());
  fixture.status  = ASTL_STATUS_SUCCESS;
  fixture.current = {
      {0, 200, 1100},
      {2, 100, 1100}
  };
  fixture.WarmUp();
  fixture.Advance();
  REQUIRE(fixture.collector.ReadImmediate() == ASTL_STATUS_SUCCESS);
  REQUIRE(fixture.sink.samples.size() == 3);
  CHECK(fixture.sink.samples.front().get<double>() == Catch::Approx(50.0));
}

TEST_CASE("QNX lifecycle boundaries reset CPU history", "[qnx_sysutil]") {
  QnxFixture fixture;
  fixture.Configure();
  fixture.WarmUp();
  REQUIRE(fixture.collector.StartCollection() == ASTL_STATUS_SUCCESS);
  fixture.Advance();
  fixture.WarmUp();
  fixture.Advance();
  REQUIRE(fixture.collector.ReadImmediate() == ASTL_STATUS_SUCCESS);
  REQUIRE(fixture.sink.samples.size() == 3);
  fixture.sink.samples.clear();
  REQUIRE(fixture.collector.PauseCollection() == ASTL_STATUS_SUCCESS);
  REQUIRE(fixture.sink.markers.size() == 1);
  CHECK(fixture.sink.markers[0].get<uint64_t>() == 0);
  fixture.Advance();
  fixture.WarmUp();  // Explicit immediate reads while paused remain allowed.
  REQUIRE(fixture.collector.ResumeCollection() == ASTL_STATUS_SUCCESS);
  REQUIRE(fixture.sink.markers.size() == 2);
  CHECK(fixture.sink.markers[1].get<uint64_t>() == 1);
  CHECK(fixture.sink.markers[1].raw_tick >= fixture.sink.markers[0].raw_tick);
  fixture.Advance();
  fixture.WarmUp();
  REQUIRE(fixture.collector.StopCollection() == ASTL_STATUS_SUCCESS);
  CHECK(fixture.collector.ReadImmediate() == ASTL_STATUS_BAD_CONFIGURATION);
  CHECK(fixture.collector.StartCollection() == ASTL_STATUS_INVALID_STATE_TRANSITION);
  fixture.Configure();
  REQUIRE(fixture.collector.StartCollection() == ASTL_STATUS_SUCCESS);
  fixture.Advance();
  fixture.WarmUp();
  REQUIRE(fixture.collector.StopCollection() == ASTL_STATUS_SUCCESS);
  fixture.Configure();
  fixture.Advance();
  fixture.WarmUp();
  REQUIRE(fixture.collector.ClearCollectionState() == ASTL_STATUS_SUCCESS);
  CHECK(fixture.collector.ReadImmediate() == ASTL_STATUS_BAD_CONFIGURATION);
}

TEST_CASE("QNX snapshot collection measures start to stop without exposing warmup as an error", "[qnx_sysutil]") {
  QnxFixture fixture;
  fixture.Configure(ASTL_COLLECTION_MODE_SNAPSHOT);
  REQUIRE(fixture.collector.StartCollection() == ASTL_STATUS_SUCCESS);
  CHECK(fixture.sink.samples.empty());
  CHECK(fixture.reads == 1);
  fixture.Advance();
  REQUIRE(fixture.collector.StopCollection() == ASTL_STATUS_SUCCESS);
  REQUIRE(fixture.sink.samples.size() == 3);
  CHECK(fixture.reads == 2);
  CHECK(fixture.sink.samples.front().get<double>() == Catch::Approx(50.0));
}

TEST_CASE("QNX collector propagates sink errors without emitting fabricated values", "[qnx_sysutil]") {
  QnxFixture fixture;
  fixture.Configure();
  fixture.WarmUp();
  fixture.sink.status = ASTL_STATUS_INTERNAL_ERROR;
  fixture.Advance();
  CHECK(fixture.collector.ReadImmediate() == ASTL_STATUS_INTERNAL_ERROR);
  REQUIRE(fixture.sink.samples.size() == 3);
  CHECK(fixture.sink.samples.front().get<double>() == Catch::Approx(50.0));
}

TEST_CASE("QNX configuration rejects foreign operations and missing selected CPUs", "[qnx_sysutil]") {
  QnxFixture fixture;
  auto       operations = CpuOperations({astl::compat::nullopt});
  SECTION("foreign operation") {
    operations.operationsOnSample.clear();
    operations.operationsOnSample.push_back(std::make_unique<astl::Operation>());
  }
  SECTION("offline CPU within index range") { operations = CpuOperations({size_t{1}}); }
  SECTION("unknown CPU") { operations = CpuOperations({size_t{100}}); }
  CHECK(fixture.collector.ConfigureCollection(astl::CollectionConfiguration{&fixture.target, std::move(operations),
                                                                            Parameters()}) == ASTL_STATUS_BAD_ARGUMENT);
  CHECK(fixture.reads == 0);
  CHECK(fixture.collector.ReadImmediate() == ASTL_STATUS_BAD_CONFIGURATION);
}

TEST_CASE("QNX immediate reads use the common manager's typed empty outcomes", "[qnx_sysutil]") {
  astl::QnxSysutilTarget target{
      std::vector<size_t>{0, 2}
  };
  astl::QnxCpuSnapshots current{
      {0, 100, 1000},
      {2, 100, 1000}
  };
  astl_status_code read_status = ASTL_STATUS_SUCCESS;
  auto             collector   = std::make_unique<astl::QnxSysutilCollector>(
      std::vector<size_t>{0, 2}, [&]() -> astl::compat::expected<astl::QnxCpuSnapshots, astl_status_code> {
        if (read_status != ASTL_STATUS_SUCCESS) {
          return astl::compat::unexpected(read_status);
        }
        return current;
      });
  std::unordered_map<const astl::ITarget*, std::vector<std::unique_ptr<astl::ICollector>>> owned;
  owned[&target].push_back(std::move(collector));
  astl::CollectorManager manager{std::move(owned)};
  QnxTestSink            sink;
  REQUIRE(manager.RegisterRawSampleSink(&sink) == ASTL_STATUS_SUCCESS);
  REQUIRE(manager.ConfigureCollectionOnTarget(&target, Parameters(),
                                              CpuOperations({astl::compat::nullopt, size_t{0}, size_t{2}})) ==
          ASTL_STATUS_SUCCESS);
  REQUIRE(manager.StartOnTarget(&target) == ASTL_STATUS_SUCCESS);
  REQUIRE(manager.ReadImmediateOnTarget(&target) == ASTL_STATUS_NO_NEW_SAMPLE);
  CHECK(sink.samples.empty());
  auto   expected       = ASTL_STATUS_SUCCESS;
  size_t expected_count = 3;
  SECTION("all valid") {
    current = {
        {0, 200, 1100},
        {2, 100, 1100}
    };
  }
  SECTION("partial valid batch succeeds") {
    current = {
        {0, 201, 1100},
        {2, 100, 1100}
    };
    expected_count = 1;
  }
  SECTION("no elapsed time is a dropped interval") {
    expected       = ASTL_STATUS_SAMPLE_DROPPED;
    expected_count = 0;
  }
  SECTION("native error is not a warmup outcome") {
    read_status    = ASTL_STATUS_INTERNAL_ERROR;
    expected       = read_status;
    expected_count = 0;
  }
  CHECK(manager.ReadImmediateOnTarget(&target) == expected);
  CHECK(sink.samples.size() == expected_count);
  CHECK(manager.StopOnTarget(&target) == ASTL_STATUS_SUCCESS);
  CHECK(manager.UnregisterRawSampleSink(&sink) == ASTL_STATUS_SUCCESS);
}

TEST_CASE("QNX sampling joins before clearing or destroying collector state", "[qnx_sysutil]") {
  astl::QnxSysutilTarget  target{std::vector<size_t>{0}};
  std::mutex              mutex;
  std::condition_variable sampled;
  unsigned                reads = 0;
  QnxTestSink             sink;
  {
    astl::QnxSysutilCollector collector{std::vector<size_t>{0},
                                        [&]() -> astl::compat::expected<astl::QnxCpuSnapshots, astl_status_code> {
                                          std::lock_guard lock{mutex};
                                          ++reads;
                                          sampled.notify_one();
                                          return astl::QnxCpuSnapshots{
                                              {0, 0, reads * uint64_t{100}}
                                          };
                                        }};
    collector.SetRawSampleSink(&sink);
    REQUIRE(collector.ConfigureCollection(astl::CollectionConfiguration{&target, CpuOperations({size_t{0}}),
                                                                        Parameters(ASTL_COLLECTION_MODE_SAMPLING)}) ==
            ASTL_STATUS_SUCCESS);
    REQUIRE(collector.StartCollection() == ASTL_STATUS_SUCCESS);
    CHECK(collector.ClearCollectionState() == ASTL_STATUS_COLLECTION_ALREADY_RUNNING);
    {
      std::unique_lock lock{mutex};
      REQUIRE(sampled.wait_for(lock, std::chrono::seconds{5}, [&] { return reads >= 2; }));
    }
    SECTION("explicit stop then clear") {
      REQUIRE(collector.StopCollection() == ASTL_STATUS_SUCCESS);
      REQUIRE(collector.ClearCollectionState() == ASTL_STATUS_SUCCESS);
      CHECK(collector.ReadImmediate() == ASTL_STATUS_BAD_CONFIGURATION);
    }
    SECTION("destruction while sampling") {}
  }
  REQUIRE_FALSE(sink.samples.empty());
  for (const auto& sample : sink.samples) {
    CHECK(sample.get<double>() == 100.0);
  }
}

TEST_CASE("QNX sysutil registers only portable CPU metrics with stable identities", "[qnx_sysutil]") {
  const auto configuration = astl::AstlConfiguration::CreateConfiguration();
  REQUIRE(configuration.has_value());
  astl::QnxSysutilTarget target{
      std::vector<size_t>{0, 2}
  };
  const astl::Capabilities capabilities{{astl::CollectorCapability{astl::CollectorType::QNX_SYSUTIL}},
                                        {astl::SystemCapability{}}};
  astl::MetricManager      manager{
      capabilities, {{"cpu", "CPU"}, {"memory", "Memory"}}
  };
  REQUIRE(astl::RegisterQnxSysutilMetrics(*configuration,
                                          {
                                              {astl::CollectorType::QNX_SYSUTIL, {&target}}
  },
                                          &manager) == ASTL_STATUS_SUCCESS);
  const auto metrics = manager.GetAvailableMetrics(&target);
  REQUIRE(metrics.has_value());
  REQUIRE(metrics->size() == 3);
  std::vector<std::string> names;
  for (const auto* metric : *metrics) {
    astl_metric_props_t props{};
    REQUIRE(manager.GetProperties(metric, &props) == ASTL_STATUS_SUCCESS);
    names.emplace_back(props.name);
    CHECK(props.value_type == ASTL_VALUE_FLOAT64);
    CHECK(props.units == ASTL_UNITS_PERCENT);
    CHECK(props.metric_type == ASTL_METRIC_VALUE);
  }
  std::ranges::sort(names);
  CHECK(names == std::vector<std::string>{"cpu.0.utilization", "cpu.2.utilization", "cpu.total.utilization"});
  const auto groups = manager.GetMetricGroups(&target);
  REQUIRE(groups.has_value());
  REQUIRE(groups->size() == 1);
  astl_metric_group_props_t group{};
  REQUIRE(manager.GetMetricGroupProperties(groups->front(), &group) == ASTL_STATUS_SUCCESS);
  CHECK(std::string{group.name} == "cpu");
  const auto grouped_metrics = manager.GetMetricsInGroup(groups->front());
  REQUIRE(grouped_metrics.has_value());
  CHECK(grouped_metrics->size() == 3);
  CHECK(target.Processors() == std::vector<size_t>{0, 2});
  CHECK(target.Name() == "sysutil");
  CHECK(target.GetCollectorType() == astl::CollectorType::QNX_SYSUTIL);
  CHECK(astl::GetStableTargetKey(target) == "qnx_sysutil__sysutil");
}

TEST_CASE("QNX sysutil allowlist follows native build availability", "[qnx_sysutil]") {
  ScopedOption selected(astl::RuntimeOptions().collectors, "qnx_sysutil");
  const auto   configuration = astl::AstlConfiguration::CreateConfiguration();
#ifdef ASTL_INCLUDE_QNX_SYSUTIL
  REQUIRE(configuration.has_value());
  CHECK(configuration->collectors.IsEnabled(astl::CollectorType::QNX_SYSUTIL));
  CHECK_FALSE(configuration->collectors.IsEnabled(astl::CollectorType::PROCFS));
  CHECK_FALSE(configuration->collectors.IsEnabled(astl::CollectorType::SCMI));
#else
  REQUIRE_FALSE(configuration.has_value());
  CHECK(configuration.error() == ASTL_STATUS_BAD_CONFIGURATION);
#endif
}

TEST_CASE("QNX snapshot resume establishes a new baseline and retries failed acquisition", "[qnx_sysutil]") {
  QnxFixture fixture;
  fixture.Configure(ASTL_COLLECTION_MODE_SNAPSHOT);
  REQUIRE(fixture.collector.StartCollection() == ASTL_STATUS_SUCCESS);
  fixture.Advance();
  REQUIRE(fixture.collector.PauseCollection() == ASTL_STATUS_SUCCESS);
  fixture.current = {
      {0, 200,  2000},
      {2, 1000, 2000}
  };
  SECTION("successful resume") {}
  SECTION("failed resume remains paused and is retryable") {
    fixture.status = ASTL_STATUS_INTERNAL_ERROR;
    REQUIRE(fixture.collector.ResumeCollection() == ASTL_STATUS_INTERNAL_ERROR);
    CHECK(fixture.sink.samples.empty());
    REQUIRE(fixture.sink.markers.size() == 1);
    CHECK(fixture.sink.markers[0].get<uint64_t>() == 0);
    fixture.status = ASTL_STATUS_SUCCESS;
  }
  REQUIRE(fixture.collector.ResumeCollection() == ASTL_STATUS_SUCCESS);
  CHECK(fixture.sink.samples.empty());
  REQUIRE(fixture.sink.markers.size() == 2);
  CHECK(fixture.sink.markers[1].get<uint64_t>() == 1);
  fixture.Advance();
  REQUIRE(fixture.collector.StopCollection() == ASTL_STATUS_SUCCESS);
  REQUIRE(fixture.sink.samples.size() == 3);
  CHECK(fixture.sink.samples[0].get<double>() == Catch::Approx(50.0));
  CHECK(fixture.sink.samples[1].get<double>() == Catch::Approx(0.0));
  CHECK(fixture.sink.samples[2].get<double>() == Catch::Approx(100.0));
}

TEST_CASE("QNX clock correlation covers configured operations without reading idle clocks", "[qnx_sysutil]") {
  QnxFixture fixture;
  const auto unconfigured = fixture.collector.GetNativeClockSnapshot();
  REQUIRE(unconfigured.has_value());
  CHECK(unconfigured->empty());
  fixture.Configure();
  const auto clocks = fixture.collector.GetNativeClockSnapshot();
  REQUIRE(clocks.has_value());
  REQUIRE(clocks->size() == fixture.ids.size());
  CHECK(fixture.reads == 0);
  for (const auto id : fixture.ids) {
    REQUIRE(clocks->contains(id));
    CHECK(clocks->at(id).ticks == astl::MakeTickRatio<astl::SampleMicroseconds>());
    CHECK(clocks->at(id) == clocks->at(fixture.ids.front()));
  }
}

TEST_CASE("QNX pause markers preserve time-weighted summaries through replay", "[qnx_sysutil][protobuf][pause]") {
  struct TestClock {
    TestClock() { astl::ClockMonotonicRaw::SetTestTime(astl::ProcessedSampleTimestamp{}); }
    ~TestClock() { astl::ClockMonotonicRaw::ResetTestTime(); }
    TestClock(const TestClock&)                      = delete;
    auto operator=(const TestClock&) -> TestClock&   = delete;
    TestClock(TestClock&&)                           = delete;
    auto        operator=(TestClock&&) -> TestClock& = delete;
    static void AtSeconds(int64_t seconds) {
      astl::ClockMonotonicRaw::SetTestTime(astl::ProcessedSampleTimestamp{std::chrono::seconds{seconds}});
    }
  } clock;
  struct ProcessedSink : astl::IProcessedSampleSink {
    std::vector<astl::ProcessedSampledData> samples;
    auto SinkProcessedSamples(const astl::ITarget* /*target*/, const astl::IMetric* /*metric*/,
                              std::span<const astl::ProcessedSampledData> values) -> astl_status_code override {
      samples.insert(samples.end(), values.begin(), values.end());
      return ASTL_STATUS_SUCCESS;
    }
  } live_sink, replay_sink;
  QnxFixture fixture;
  const auto configuration = astl::AstlConfiguration::CreateConfiguration();
  REQUIRE(configuration.has_value());
  const astl::Capabilities capabilities{{astl::CollectorCapability{astl::CollectorType::QNX_SYSUTIL}},
                                        {astl::SystemCapability{}}};
  astl::MetricManager      manager{capabilities, {{"cpu", "CPU"}}};
  REQUIRE(astl::RegisterQnxSysutilMetrics(*configuration,
                                          {
                                              {astl::CollectorType::QNX_SYSUTIL, {&fixture.target}}
  },
                                          &manager) == ASTL_STATUS_SUCCESS);
  const auto handles = manager.GetAvailableMetrics(&fixture.target);
  REQUIRE(handles.has_value());
  astl_metric_handle_t selected{};
  for (const auto* handle : *handles) {
    astl_metric_props_t props{};
    REQUIRE(manager.GetProperties(handle, &props) == ASTL_STATUS_SUCCESS);
    if (std::string{props.name} == "cpu.2.utilization") {
      selected = handle;
    }
  }
  REQUIRE(selected != nullptr);
  auto operations = manager.GetRequiredOperations({&selected, 1}, &fixture.target);
  REQUIRE(operations.has_value());
  REQUIRE(fixture.collector.ConfigureCollection(astl::CollectionConfiguration{&fixture.target, std::move(*operations),
                                                                              Parameters()}) == ASTL_STATUS_SUCCESS);
  const auto correlations = fixture.collector.GetNativeClockSnapshot();
  REQUIRE(correlations.has_value());
  manager.SetClockCorrelations(*correlations);
  REQUIRE(fixture.collector.StartCollection() == ASTL_STATUS_SUCCESS);
  REQUIRE(fixture.collector.ReadImmediate() == ASTL_STATUS_SUCCESS);
  TestClock::AtSeconds(1);
  fixture.Advance();
  REQUIRE(fixture.collector.ReadImmediate() == ASTL_STATUS_SUCCESS);  // 100% before the pause.
  TestClock::AtSeconds(2);
  REQUIRE(fixture.collector.PauseCollection() == ASTL_STATUS_SUCCESS);
  TestClock::AtSeconds(10);
  REQUIRE(fixture.collector.ResumeCollection() == ASTL_STATUS_SUCCESS);
  REQUIRE(fixture.collector.ReadImmediate() == ASTL_STATUS_SUCCESS);  // Fresh post-resume baseline.
  for (int64_t seconds : {11, 12}) {
    TestClock::AtSeconds(seconds);
    fixture.Advance();
    fixture.current[1].idle_nanoseconds += 100;
    REQUIRE(fixture.collector.ReadImmediate() == ASTL_STATUS_SUCCESS);  // 0% after the pause.
  }
  REQUIRE(fixture.collector.StopCollection() == ASTL_STATUS_SUCCESS);
  REQUIRE(fixture.sink.samples.size() == 3);
  REQUIRE(fixture.sink.markers.size() == 2);
  CHECK(fixture.sink.markers[0].raw_tick == 2'000'000'000ULL);
  CHECK(fixture.sink.markers[1].raw_tick == 10'000'000'000ULL);
  CHECK(fixture.sink.markers[0].get<uint64_t>() == 0);
  CHECK(fixture.sink.markers[1].get<uint64_t>() == 1);
  std::stringstream metric_stream;
  std::stringstream sample_stream;
  REQUIRE(astl::ProtobufSerDes::Serialize(manager, metric_stream) == ASTL_STATUS_SUCCESS);
  REQUIRE(astl::ProtobufSerDes::Serialize(fixture.sink.records, sample_stream) == ASTL_STATUS_SUCCESS);
  REQUIRE(manager.RegisterProcessedSampleSink(&live_sink) == ASTL_STATUS_SUCCESS);
  astl::RawSamplesMap raw{
      {&fixture.target, fixture.sink.records}
  };
  REQUIRE(manager.ProcessRawSamples(raw) == ASTL_STATUS_SUCCESS);
  astl::BackendTargets targets;
  targets.push_back(std::make_unique<astl::Target>("sysutil", "saved QNX target", astl::CollectorType::QNX_SYSUTIL));
  auto replay = astl::ProtobufSerDes::Deserialize<std::unique_ptr<astl::MetricManager>>(metric_stream, targets);
  REQUIRE(replay.has_value());
  auto records = astl::ProtobufSerDes::Deserialize<std::vector<astl::RawSampledData>>(sample_stream);
  REQUIRE(records.has_value());
  REQUIRE((*replay)->RegisterProcessedSampleSink(&replay_sink) == ASTL_STATUS_SUCCESS);
  astl::RawSamplesMap replay_raw{
      {targets.front().get(), *records}
  };
  REQUIRE((*replay)->ProcessRawSamples(replay_raw) == ASTL_STATUS_SUCCESS);
  std::vector<astl::ProcessedSampleTimestamp> pauses;
  for (const auto& record : *records) {
    if (record.IsPauseResumeMarker() && record.get<uint64_t>() == 0) {
      pauses.emplace_back(std::chrono::nanoseconds{record.raw_tick});
    }
  }
  REQUIRE(pauses.size() == 1);
  REQUIRE(live_sink.samples.size() == 3);
  REQUIRE(replay_sink.samples.size() == 3);
  const auto live_summary   = astl::ComputeTimeWeightedAverage(live_sink.samples, pauses);
  const auto replay_summary = astl::ComputeTimeWeightedAverage(replay_sink.samples, pauses);
  REQUIRE(live_summary.has_value());
  REQUIRE(replay_summary.has_value());
  CHECK(live_summary->value() == astl::AstlValue{50.0});
  CHECK(replay_summary->value() == live_summary->value());
  const auto without_pause = astl::ComputeTimeWeightedAverage(replay_sink.samples, {});
  REQUIRE(without_pause.has_value());
  CHECK(without_pause->value() == astl::AstlValue{90.91});
}
