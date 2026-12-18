// SPDX-FileCopyrightText: Copyright 2026 Arm Limited and/or its affiliates <open-source-office@arm.com>
//
// SPDX-License-Identifier: Apache-2.0

#ifndef QNX_SYSUTIL_COLLECTOR_HPP_
#define QNX_SYSUTIL_COLLECTOR_HPP_

#include <mutex>

#include "collector/collection_configuration.hpp"
#include "collector/i_collector.hpp"
#include "collector/periodic_sampler.hpp"
#include "common/collection_lifecycle.hpp"
#include "qnx_sysutil/qnx_cpu_source.hpp"
#include "qnx_sysutil/qnx_memory_source.hpp"

namespace astl {
class QnxSysutilCollector : public ICollector {
 public:
  QnxSysutilCollector(std::vector<size_t> processors, QnxCpuSnapshotReader read_cpu,
                      QnxMemorySnapshotReader read_memory = {});
  ~QnxSysutilCollector() override;
  QnxSysutilCollector(const QnxSysutilCollector&)                    = delete;
  auto operator=(const QnxSysutilCollector&) -> QnxSysutilCollector& = delete;
  QnxSysutilCollector(QnxSysutilCollector&&)                         = delete;
  auto operator=(QnxSysutilCollector&&) -> QnxSysutilCollector&      = delete;

  auto GetCapabilities() const -> CollectorCapability override;
  auto SetRawSampleSink(IRawSampleSink* raw_sample_sink) -> void override;
  auto ConfigureCollection(CollectionConfiguration&& configuration) -> astl_status_code override;
  auto ClearCollectionState() -> astl_status_code override;
  auto StartCollection() -> astl_status_code override;
  auto PauseCollection() -> astl_status_code override;
  auto ResumeCollection() -> astl_status_code override;
  auto StopCollection() -> astl_status_code override;
  auto GetNativeClockSnapshot() -> astl::compat::expected<ClockCorrelationMap, astl_status_code> override;
  auto ReadImmediate() -> astl_status_code override;

 private:
  using CollectionState = CollectionLifecycleState;
  auto ValidateOperations(const OperationSequence& operations) const -> astl_status_code;
  auto ReadCpuFrame() -> astl::compat::expected<QnxCpuSnapshots, astl_status_code>;
  auto ExecuteCollectionOperations(const OperationSequence& operations) -> astl_status_code;
  auto EmitLifecycleMarker(RawSampledData marker) -> astl_status_code;
  auto StopIntervalSampling() -> void;

  const std::vector<size_t> _processors;
  QnxCpuSnapshotReader      _read_cpu;
  QnxMemorySnapshotReader   _read_memory;
  // Only the preceding observation is retained; raw/processed history belongs to ASTL's existing sinks.
  QnxCpuSnapshots                                 _previous;
  IRawSampleSink*                                 _sample_sink{nullptr};
  CollectionState                                 _collection_state{CollectionState::UNCONFIGURED};
  astl::compat::optional<CollectionConfiguration> _configuration;
  mutable std::mutex                              _collection_mutex;
  std::unique_ptr<PeriodicSampler>                _periodic_sampler;
};
}  // namespace astl
#endif
