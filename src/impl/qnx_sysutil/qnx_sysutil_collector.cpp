// SPDX-FileCopyrightText: Copyright 2026 Arm Limited and/or its affiliates <open-source-office@arm.com>
//
// SPDX-License-Identifier: Apache-2.0

#include "qnx_sysutil/qnx_sysutil_collector.hpp"

#include <algorithm>

#include "collector/clock_snapshot.hpp"
#include "collector/collector_lifecycle_helpers.hpp"
#include "collector/collector_mode_helpers.hpp"
#include "common/monotonic_raw_clock.hpp"
#include "qnx_sysutil/qnx_sysutil_operation_builder.hpp"

namespace astl {
namespace {
auto QnxNativeNow() -> uint64_t {
  if (ClockMonotonicRaw::TestTimeEnabled()) {
    return static_cast<uint64_t>(
        std::chrono::time_point_cast<SampleMicroseconds>(ClockMonotonicRaw::now()).time_since_epoch().count());
  }
  return static_cast<uint64_t>(
      std::chrono::time_point_cast<SampleMicroseconds>(std::chrono::steady_clock::now()).time_since_epoch().count());
}
}  // namespace

QnxSysutilCollector::QnxSysutilCollector(std::vector<size_t> processors, QnxCpuSnapshotReader read_snapshot)
    : _processors(std::move(processors)), _read_snapshot(std::move(read_snapshot)) {}
QnxSysutilCollector::~QnxSysutilCollector() { StopIntervalSampling(); }

auto QnxSysutilCollector::GetCapabilities() const -> CollectorCapability {
  return CollectorCapability{CollectorType::QNX_SYSUTIL};
}
auto QnxSysutilCollector::SetRawSampleSink(IRawSampleSink* raw_sample_sink) -> void {
  std::scoped_lock lock{_collection_mutex};
  _sample_sink = raw_sample_sink;
}

auto QnxSysutilCollector::ValidateOperations(const OperationSequence& operations) const -> astl_status_code {
  for (const auto& operation : operations) {
    const auto* read = dynamic_cast<const QnxCpuReadOperation*>(operation.get());
    if (read == nullptr || (read->cpu && !std::binary_search(_processors.begin(), _processors.end(), *read->cpu))) {
      return ASTL_STATUS_BAD_ARGUMENT;
    }
  }
  return ASTL_STATUS_SUCCESS;
}

auto QnxSysutilCollector::ConfigureCollection(CollectionConfiguration&& configuration) -> astl_status_code {
  std::scoped_lock lock{_collection_mutex};
  if (_collection_state != CollectionState::UNCONFIGURED && _collection_state != CollectionState::CONFIGURED &&
      _collection_state != CollectionState::STOPPED) {
    return ASTL_STATUS_BAD_CONFIGURATION;
  }
  if (!_read_snapshot || _processors.empty() || !std::ranges::is_sorted(_processors) ||
      std::adjacent_find(_processors.begin(), _processors.end()) != _processors.end() ||
      configuration.Target() == nullptr || configuration.Target()->GetCollectorType() != CollectorType::QNX_SYSUTIL) {
    return ASTL_STATUS_BAD_CONFIGURATION;
  }
  const auto& phases = configuration.Operations();
  for (const auto* operations : {&phases.operationsBeforeStart, &phases.operationsAtStart, &phases.operationsOnSample,
                                 &phases.operationsAtStop}) {
    if (const auto status = ValidateOperations(*operations); status != ASTL_STATUS_SUCCESS) {
      return status;
    }
  }
  _previous.clear();
  _configuration    = std::move(configuration);
  _collection_state = CollectionState::CONFIGURED;
  return ExecuteCollectionOperations(_configuration->Operations().operationsBeforeStart);
}

auto QnxSysutilCollector::ClearCollectionState() -> astl_status_code {
  std::scoped_lock lock{_collection_mutex};
  if (_collection_state == CollectionState::STARTED || _collection_state == CollectionState::PAUSED) {
    return ASTL_STATUS_COLLECTION_ALREADY_RUNNING;
  }
  _previous.clear();
  _configuration.reset();
  _collection_state = CollectionState::UNCONFIGURED;
  return ASTL_STATUS_SUCCESS;
}

auto QnxSysutilCollector::StartCollection() -> astl_status_code {
  std::scoped_lock lock{_collection_mutex};
  if (const auto status = CheckCollectionLifecycleAction(_collection_state, CollectionLifecycleAction::START);
      status != ASTL_STATUS_SUCCESS) {
    return status;
  }
  if (!_configuration) {
    return ASTL_STATUS_BAD_CONFIGURATION;
  }
  _previous.clear();
  const auto status = collector_detail::ExecuteStartMode(
      *_configuration, [this](const auto& operations) { return ExecuteCollectionOperations(operations); },
      [this] {
        return StartPeriodicSamplerForCollector(this, *_configuration, _periodic_sampler, "QnxSysutilCollector");
      });
  if (status == ASTL_STATUS_SUCCESS) {
    _collection_state = CollectionState::STARTED;
  }
  return status;
}

auto QnxSysutilCollector::PauseCollection() -> astl_status_code {
  std::scoped_lock lock{_collection_mutex};
  return collector_detail::PauseCollectionLifecycle(_collection_state, _periodic_sampler.get(), [this] {
    _previous.clear();
    return EmitLifecycleMarker(RawSampledData::PauseMarker(ClockMonotonicRaw::now()));
  });
}

auto QnxSysutilCollector::ResumeCollection() -> astl_status_code {
  std::scoped_lock lock{_collection_mutex};
  if (const auto status = CheckCollectionLifecycleAction(_collection_state, CollectionLifecycleAction::RESUME);
      status != ASTL_STATUS_SUCCESS) {
    return status;
  }
  _previous.clear();
  // Snapshot mode has no periodic read to prime the new interval before StopCollection.
  if (_configuration->CollectionParams().collection_mode == ASTL_COLLECTION_MODE_SNAPSHOT) {
    if (const auto status = ExecuteCollectionOperations(_configuration->Operations().operationsOnSample);
        status != ASTL_STATUS_SUCCESS) {
      return status;
    }
  }
  return collector_detail::ResumeCollectionLifecycle(_collection_state, _periodic_sampler.get(), [this] {
    return EmitLifecycleMarker(RawSampledData::ResumeMarker(ClockMonotonicRaw::now()));
  });
}

auto QnxSysutilCollector::StopCollection() -> astl_status_code {
  // Joining under the collection mutex would deadlock with a pending sample.
  StopIntervalSampling();
  std::scoped_lock lock{_collection_mutex};
  if (const auto status = CheckCollectionLifecycleAction(_collection_state, CollectionLifecycleAction::STOP);
      status != ASTL_STATUS_SUCCESS) {
    return status;
  }
  if (!_configuration) {
    return ASTL_STATUS_BAD_CONFIGURATION;
  }
  const auto status = collector_detail::ExecuteStopMode(
      *_configuration, [this](const auto& operations) { return ExecuteCollectionOperations(operations); });
  if (status == ASTL_STATUS_SUCCESS) {
    _previous.clear();
    _collection_state = CollectionState::STOPPED;
  }
  return status;
}

auto QnxSysutilCollector::ReadImmediate() -> astl_status_code {
  std::scoped_lock lock{_collection_mutex};
  if ((_collection_state != CollectionState::STARTED && _collection_state != CollectionState::CONFIGURED &&
       _collection_state != CollectionState::PAUSED) ||
      !_configuration) {
    return ASTL_STATUS_BAD_CONFIGURATION;
  }
  return ExecuteCollectionOperations(_configuration->Operations().operationsOnSample);
}

auto QnxSysutilCollector::GetNativeClockSnapshot() -> astl::compat::expected<ClockCorrelationMap, astl_status_code> {
  std::scoped_lock lock{_collection_mutex};
  return CaptureOperationClockSnapshot(_configuration, &QnxNativeNow, "QnxSysutilCollector");
}

auto QnxSysutilCollector::ExecuteCollectionOperations(const OperationSequence& operations) -> astl_status_code {
  if (operations.empty()) {
    return ASTL_STATUS_SUCCESS;
  }
  // Clear stale diagnostics even when acquisition fails before producing a frame.
  if (_sample_sink) {
    for (const auto& operation : operations) {
      _sample_sink->SinkRawSampleOutcome(_configuration->Target(), operation->GetId(), EmptyResultReason::UNKNOWN);
    }
  }
  auto snapshot = _read_snapshot();
  if (!snapshot) {
    _previous.clear();
    return snapshot.error();
  }
  if (snapshot->size() != _processors.size() ||
      !std::equal(snapshot->begin(), snapshot->end(), _processors.begin(),
                  [](const QnxCpuSnapshot& cpu, size_t expected) { return cpu.cpu == expected; })) {
    _previous.clear();
    ASTL_LOG_ERROR("QnxSysutilCollector: online CPU identities changed; rediscover and configure the target");
    return ASTL_STATUS_BAD_CONFIGURATION;
  }

  std::vector<RawSampledData> samples;
  samples.reserve(operations.size());
  const auto native_tick = QnxNativeNow();
  const bool warmup      = _previous.empty();
  for (const auto& operation : operations) {
    const auto& read = dynamic_cast<const QnxCpuReadOperation&>(*operation);  // Validated during configuration.
    astl::compat::optional<double> value;
    if (!warmup) {
      if (read.cpu) {
        const auto position = static_cast<size_t>(std::lower_bound(_processors.begin(), _processors.end(), *read.cpu) -
                                                  _processors.begin());
        value               = CalculateQnxCpuUtilization(_previous[position], (*snapshot)[position]);
      } else {
        value = CalculateQnxTotalCpuUtilization(_previous, *snapshot);
      }
    }
    if (value) {
      samples.emplace_back(operation->GetId(), AstlValue{*value}, native_tick);
    } else if (_sample_sink) {
      _sample_sink->SinkRawSampleOutcome(_configuration->Target(), operation->GetId(),
                                         warmup ? EmptyResultReason::NO_NEW_SAMPLE : EmptyResultReason::SAMPLE_DROPPED);
    }
  }
  // Rebaseline to the actual observation after an invalid interval; never shift idle time to another interval.
  _previous = std::move(*snapshot);
  return !samples.empty() && _sample_sink != nullptr ? _sample_sink->SinkRawSamples(_configuration->Target(), samples)
                                                     : ASTL_STATUS_SUCCESS;
}

auto QnxSysutilCollector::EmitLifecycleMarker(RawSampledData marker) -> astl_status_code {
  // Lifecycle markers carry normalized nanoseconds, unlike the native microsecond sample ticks.
  return _sample_sink ? _sample_sink->SinkRawSamples(_configuration->Target(), {&marker, 1}) : ASTL_STATUS_SUCCESS;
}

auto QnxSysutilCollector::StopIntervalSampling() -> void { _periodic_sampler.reset(); }
}  // namespace astl
