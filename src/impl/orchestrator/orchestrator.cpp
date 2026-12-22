// SPDX-FileCopyrightText: Copyright 2026 Arm Limited and/or its affiliates <open-source-office@arm.com>
//
// SPDX-License-Identifier: Apache-2.0

#include "orchestrator/orchestrator.hpp"

#include <algorithm>  // for std::max used in bulk reserve heuristic
#include <filesystem>
#include <fstream>
#include <functional>  // for std::reference_wrapper in expected return types
#include <iterator>
#include <sstream>
#include <vector>

#include "astl/astl_errors.h"
#include "astl/astl_telemetry.h"
#include "astl_cxx_compat.hpp"
#include "astl_defines.hpp"
#include "astl_internal_status.hpp"
#include "astl_logger.hpp"
#include "astl_magic_enum.hpp"
#include "astl_scope_exit.hpp"
#include "common/lifecycle_event.hpp"
#include "common/string_pool.hpp"
#include "common/system_info.hpp"
#include "common/text_parse_utils.hpp"
#include "config/configuration_manager.hpp"  // for ConfigurationManager::GetConfiguration
#include "metric/metric_manager.hpp"
#include "orchestrator/orchestrator_builder.hpp"
#include "serdes/archive_utils.hpp"
#include "serdes/protobuf_serdes.hpp"

namespace astl {

// Definition of singleton instance pointer declared in orchestrator.hpp
std::unique_ptr<Orchestrator> Orchestrator::instance_{};

namespace {
// Processed samples use the same heuristic currently; kept distinct so future tuning can diverge independently.
// Growth heuristic for processed samples (kept distinct for future independent tuning)
constexpr std::size_t kProcSampleGrowthNumerator   = 3;
constexpr std::size_t kProcSampleGrowthDenominator = 2;
constexpr std::size_t kProcSampleGrowthBias        = 8;

constexpr std::size_t kDefaultSampleBatchSize = 1024;
constexpr std::size_t kMaximumSampleBatchSize = 1024 * 1024;

auto ResolveSampleBatchSize() -> std::size_t {
  const auto configured_value = GetEnvVar(EnvVar::ASTL_SAMPLE_BATCH_SIZE);
  if (configured_value.empty()) {
    return kDefaultSampleBatchSize;
  }

  const auto parsed_value = text::ParseUint64(configured_value);
  if (!parsed_value || *parsed_value == 0 || *parsed_value > kMaximumSampleBatchSize) {
    ASTL_LOG_WARNING("Ignoring invalid ASTL_SAMPLE_BATCH_SIZE='{}'; expected 1..{} and using default {}",
                     configured_value, kMaximumSampleBatchSize, kDefaultSampleBatchSize);
    return kDefaultSampleBatchSize;
  }
  return static_cast<std::size_t>(*parsed_value);
}

// The metric pipeline reports processed samples through a sink callback without carrying replay context.
// Thread-local state scopes that context to the synchronous replay on the current thread.
// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables)
thread_local const ITarget *g_batch_visit_target = nullptr;
// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables)
thread_local const IMetric *g_batch_visit_metric = nullptr;
// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables)
thread_local const Orchestrator::ProcessedSampleBatchConsumer *g_batch_visit_consumer = nullptr;

class BatchVisitContextGuard {
 public:
  BatchVisitContextGuard(const ITarget *target, const IMetric *metric,
                         const Orchestrator::ProcessedSampleBatchConsumer &consumer) {
    g_batch_visit_target   = target;
    g_batch_visit_metric   = metric;
    g_batch_visit_consumer = &consumer;
  }
  BatchVisitContextGuard(const BatchVisitContextGuard &)                     = delete;
  auto operator=(const BatchVisitContextGuard &) -> BatchVisitContextGuard & = delete;
  BatchVisitContextGuard(BatchVisitContextGuard &&)                          = delete;
  auto operator=(BatchVisitContextGuard &&) -> BatchVisitContextGuard &      = delete;
  ~BatchVisitContextGuard() {
    g_batch_visit_consumer = nullptr;
    g_batch_visit_metric   = nullptr;
    g_batch_visit_target   = nullptr;
  }
};

auto SerializeBatchWithRollback(const std::string &stable_target_key, const std::vector<RawSampledData> &samples,
                                const fs::path &cache_dir) -> astl_status_code {
  const auto      cache_path = cache_dir / (stable_target_key + kAstlFileExtension);
  std::error_code file_status_error;
  const bool      cache_existed     = fs::exists(cache_path, file_status_error);
  const bool      cache_was_regular = cache_existed && fs::is_regular_file(cache_path, file_status_error);
  const auto      previous_size     = cache_was_regular ? fs::file_size(cache_path, file_status_error) : 0;
  if (file_status_error) {
    return ASTL_STATUS_INTERNAL_ERROR;
  }

  const auto status = ProtobufSerDes::SerializeCurrentBatch(stable_target_key, samples, cache_dir);
  if (status == ASTL_STATUS_SUCCESS) {
    return status;
  }

  std::error_code rollback_error;
  if (cache_was_regular) {
    fs::resize_file(cache_path, previous_size, rollback_error);
  } else if (!cache_existed) {
    fs::remove(cache_path, rollback_error);
  }
  if (rollback_error) {
    ASTL_LOG_ERROR("Failed to roll back partial cache append for {}: {}", cache_path.string(),
                   rollback_error.message());
  }
  return status;
}

auto ProcessRawBatch(IMetricManager &metric_manager, const ITarget *target, std::vector<RawSampledData> samples,
                     const IMetric *metric = nullptr) -> astl_status_code {
  RawSamplesMap raw_samples;
  raw_samples.emplace(target, std::move(samples));
  return metric != nullptr ? metric_manager.ProcessRawSamplesForMetric(raw_samples, metric)
                           : metric_manager.ProcessRawSamples(raw_samples);
}

auto ReplaySerializedRawBatches(IMetricManager &metric_manager, const ITarget *target, std::istream &stream,
                                const IMetric *metric = nullptr) -> astl_status_code {
  ProtobufSerDes::RawSampleBatchReader reader{stream};
  while (true) {
    auto batch = reader.ReadNext();
    if (!batch) {
      return batch.error();
    }
    if (batch->empty()) {
      return ASTL_STATUS_SUCCESS;
    }
    if (const auto status = ProcessRawBatch(metric_manager, target, std::move(*batch), metric);
        status != ASTL_STATUS_SUCCESS) {
      return status;
    }
  }
}

auto VisitSampleSpanBatches(std::span<const ProcessedSampledData>             samples,
                            const Orchestrator::ProcessedSampleBatchConsumer &consumer, std::size_t sample_batch_size)
    -> astl_status_code {
  auto status = ASTL_STATUS_SUCCESS;
  for (std::size_t offset = 0; offset < samples.size() && status == ASTL_STATUS_SUCCESS; offset += sample_batch_size) {
    const auto count = std::min(sample_batch_size, samples.size() - offset);
    status           = consumer(samples.subspan(offset, count));
  }
  return status;
}

// Retains an optional bounded snapshot for reuse by a later API call. Batches have
// already been delivered to the caller's consumer before they are added here, so
// snapshot overflow never drops samples from the requested traversal. It only
// disables the reuse optimization and, for two-pass traversal, causes a replay.
class BoundedProcessedSampleSnapshot {
 public:
  explicit BoundedProcessedSampleSnapshot(std::size_t limit) : _limit{limit} { _samples.reserve(limit); }

  auto Add(std::span<const ProcessedSampledData> batch) -> void {
    if (_overflowed) {
      return;
    }
    if (batch.size() > _limit - _samples.size()) {
      _samples.clear();
      _overflowed = true;
      return;
    }
    _samples.insert(_samples.end(), batch.begin(), batch.end());
  }

  [[nodiscard]] auto Overflowed() const -> bool { return _overflowed; }
  auto               Take() -> std::vector<ProcessedSampledData> { return std::move(_samples); }

 private:
  std::size_t                       _limit;
  bool                              _overflowed{false};
  std::vector<ProcessedSampledData> _samples;
};

auto GetSampleOperationIds(const CollectionOperations &operations) -> std::vector<OperationId> {
  std::vector<OperationId> operation_ids;
  operation_ids.reserve(operations.operationsOnSample.size());
  for (const auto &operation : operations.operationsOnSample) {
    if (operation) {
      operation_ids.push_back(operation->GetId());
    }
  }
  return operation_ids;
}
}  // namespace

namespace fs = std::filesystem;

Orchestrator::Orchestrator(std::unique_ptr<ITopologyManager>  topology_manager,
                           std::unique_ptr<ICollectorManager> collector_manager,
                           std::unique_ptr<IMetricManager>    metric_manager,
                           std::unique_ptr<IOutputManager> output_manager, fs::path cache_dir_path)
    : _topology_manager{std::move(topology_manager)},
      _collector_manager{std::move(collector_manager)},
      _metric_manager{std::move(metric_manager)},
      _output_manager{std::move(output_manager)},
      _cache_dir{cache_dir_path},
      _sample_batch_size{ResolveSampleBatchSize()} {
  if (!_topology_manager || !_collector_manager || !_metric_manager || !_output_manager) {
    throw std::invalid_argument(
        "Orchestrator requires non-null inputs for topology, collector, metric, and output managers.");
  }
  // Initialize state for known targets
  for (auto const &target_ptr : _topology_manager->GetTargets()) {
    _target_collection_states[target_ptr.get()] = TargetCollectionState::UNCONFIGURED;
  }
  if (_collector_manager->RegisterRawSampleSink(this) != ASTL_STATUS_SUCCESS) {
    throw std::runtime_error("Unable to register raw sample sink");
  }
  if (_metric_manager->RegisterProcessedSampleSink(this) != ASTL_STATUS_SUCCESS) {
    (void)_collector_manager->UnregisterRawSampleSink(this);
    throw std::runtime_error("Unable to register processed sample sink");
  }
}

Orchestrator::~Orchestrator() {
  // Best-effort cleanup; ignore status in destructor.
  std::error_code err_code;
  std::filesystem::remove_all(_cache_dir, err_code);
  if (err_code) {
    ASTL_LOG_WARNING("Orchestrator destructor failed to remove cache dir '{}': {}", _cache_dir.string(),
                     err_code.message());
  }
  if (_collector_manager) {
    (void)_collector_manager->UnregisterRawSampleSink(this);
  }
  if (_metric_manager) {
    (void)_metric_manager->UnregisterProcessedSampleSink(this);
  }
}

auto Orchestrator::InitializeInstance(std::unique_ptr<ITopologyManager>  topology_manager,
                                      std::unique_ptr<ICollectorManager> collector_manager,
                                      std::unique_ptr<IMetricManager>    metric_manager,
                                      std::unique_ptr<IOutputManager> output_manager, fs::path cache_dir_path) -> void {
  // Serialize singleton construction to prevent racing double-initialization.
  std::scoped_lock lock(GetMutex());
  if (!Orchestrator::instance_) {
    Orchestrator::instance_ =
        std::make_unique<Orchestrator>(std::move(topology_manager), std::move(collector_manager),
                                       std::move(metric_manager), std::move(output_manager), cache_dir_path);
  }
}

auto Orchestrator::GetInstance() noexcept
    -> astl::compat::expected<std::reference_wrapper<std::unique_ptr<Orchestrator>>, astl_status_code> {
  std::scoped_lock lock(GetMutex());
  if (!instance_) {
    return astl::compat::unexpected(ASTL_STATUS_NOT_INITIALIZED);
  }
  return std::ref(instance_);
}

auto Orchestrator::PublishInstance(std::unique_ptr<Orchestrator> runtime) -> void {
  std::scoped_lock lock(GetMutex());
  instance_ = std::move(runtime);
}

auto Orchestrator::ResetInstance() -> void {
  // Ensure teardown cannot race with concurrent GetInstance/InitializeInstance.
  std::scoped_lock lock(GetMutex());
  instance_.reset();
}

auto Orchestrator::SwapInstanceForTest(std::unique_ptr<Orchestrator> new_instance) -> std::unique_ptr<Orchestrator> {
  std::scoped_lock lock(GetMutex());
  auto             original_instance = std::move(instance_);
  instance_                          = std::move(new_instance);
  return original_instance;
}

auto Orchestrator::GetMutex() -> std::mutex & {
  static std::mutex initialization_mutex;
  return initialization_mutex;
}

auto Orchestrator::GetTargets() const -> std::vector<std::unique_ptr<ITarget>> const & {
  return _topology_manager->GetTargets();
}

auto Orchestrator::SetTargets(std::vector<std::unique_ptr<ITarget>> new_targets) -> astl_status_code {
  // note, this function is really only of use in test harnesses right now.
  // there are strong dependencies from the metric manager's metric handles to targets managed by the topology manager.
  // so changing targets at runtime in a production scenario is not currently supported
  // - must delete all metrics to avoid use-after-free, and assume test code will add necessary new metrics
  _topology_manager->SetTargets(std::move(new_targets));
  // Synchronize internal collection state machine maps with updated targets list.
  // We cannot assume SetTargets is only called at initialization time; tests (and potential
  // dynamic topology discovery) may replace the target vector post-construction. Ensure each
  // new target receives an Unconfigured state entry and prune removed targets.
  {
    std::lock_guard                                            state_lock(_collection_state_mutex);
    std::unordered_map<const ITarget *, TargetCollectionState> updated_states;
    for (auto const &target_ptr : _topology_manager->GetTargets()) {
      const ITarget *raw            = target_ptr.get();
      auto           state_iterator = _target_collection_states.find(raw);
      if (state_iterator != _target_collection_states.end()) {
        // Preserve existing state if target persists.
        updated_states[raw] = state_iterator->second;
      } else {
        // Initialize brand new target entry.
        updated_states[raw] = TargetCollectionState::UNCONFIGURED;
      }
    }
    _target_collection_states.swap(updated_states);
  }
  {
    std::lock_guard raw_samples_lock(_raw_samples_mtx);
    _no_cache_targets.clear();
  }
  _metric_manager->RemoveAllMetrics();
  return ASTL_STATUS_SUCCESS;
}

auto Orchestrator::ValidateCollectionConfigurationTarget(const ITarget *target, std::string_view operation_name) const
    -> astl_status_code {
  const std::vector<std::unique_ptr<ITarget>> &targets = _topology_manager->GetTargets();
  auto                                         index   = std::find_if(std::begin(targets), std::end(targets),
                                                                      [target](auto const &owned_target) { return owned_target.get() == target; });
  if (index == std::end(targets)) {
    return ASTL_STATUS_INVALID_TARGET_HANDLE;
  }
  if (!_metric_manager) {
    ASTL_LOG_ERROR("{} called with null MetricManager", operation_name);
    return ASTL_STATUS_INTERNAL_ERROR;
  }
  if (!_collector_manager) {
    ASTL_LOG_ERROR("{} called with null CollectorManager", operation_name);
    return ASTL_STATUS_INTERNAL_ERROR;
  }

  return ASTL_STATUS_SUCCESS;
}

auto Orchestrator::ConfigureCounterCollection(const ITarget *target, const astl_collection_params_t *collection_params,
                                              std::span<const astl_counter_handle_t> counters,
                                              CollectionConfigureResetPolicy         reset_policy) -> astl_status_code {
  std::lock_guard configure_lock(_configure_mutex);
  const auto      validation_status =
      ValidateCollectionConfigurationTarget(target, "Orchestrator::ConfigureCounterCollection");
  if (validation_status != ASTL_STATUS_SUCCESS) {
    return validation_status;
  }

  auto available_counters_or_error = _metric_manager->GetAvailableCounters(target);
  if (!available_counters_or_error.has_value()) {
    return available_counters_or_error.error();
  }
  const auto available_counters = available_counters_or_error.value();
  for (const auto &counter : counters) {
    if (std::ranges::find(available_counters, counter) == available_counters.end()) {
      ASTL_LOG_ERROR("Counter is not supported on target");
      return ASTL_STATUS_COUNTER_NOT_SUPPORTED_ON_TARGET;
    }
  }
  auto reset_status = ResetOperationIdsForCleanConfigure(target, reset_policy);
  if (reset_status != ASTL_STATUS_SUCCESS) {
    return reset_status;
  }
  return ConfigureCollectionOperations(target, collection_params,
                                       _metric_manager->GetCounterRequiredOperations(counters, target));
}

auto Orchestrator::ConfigureMetricCollection(const ITarget *target, const astl_collection_params_t *collection_params,
                                             std::span<const astl_metric_handle_t> metrics,
                                             CollectionConfigureResetPolicy        reset_policy) -> astl_status_code {
  std::lock_guard configure_lock(_configure_mutex);
  const auto      validation_status =
      ValidateCollectionConfigurationTarget(target, "Orchestrator::ConfigureMetricCollection");
  if (validation_status != ASTL_STATUS_SUCCESS) {
    return validation_status;
  }
  const auto expected_available_metrics = _metric_manager->GetAvailableMetrics(target);
  if (!expected_available_metrics.has_value()) {
    return expected_available_metrics.error();
  }
  const auto available_metrics = expected_available_metrics.value();

  for (const auto &metric : metrics) {
    if (std::ranges::find(available_metrics, metric) == available_metrics.end()) {
      ASTL_LOG_ERROR("Metric is not supported on target");
      return ASTL_STATUS_METRIC_NOT_SUPPORTED_ON_TARGET;
    }
  }
  auto reset_status = ResetOperationIdsForCleanConfigure(target, reset_policy);
  if (reset_status != ASTL_STATUS_SUCCESS) {
    return reset_status;
  }
  return ConfigureCollectionOperations(target, collection_params,
                                       _metric_manager->GetRequiredOperations(metrics, target));
}

auto Orchestrator::ConfigureCollectionOperations(
    const ITarget *target, const astl_collection_params_t *collection_params,
    astl::compat::expected<CollectionOperations, astl_status_code> operations) -> astl_status_code {
  if (!operations) {
    return IsInternalStatus(operations.error()) ? operations.error() : ASTL_STATUS_INTERNAL_ERROR;
  }
  const auto       active_operation_ids = GetSampleOperationIds(operations.value());
  astl_status_code status =
      _collector_manager->ConfigureCollectionOnTarget(target, *collection_params, std::move(operations.value()));
  if (status != ASTL_STATUS_SUCCESS) {
    ASTL_LOG_ERROR("Failed to configure collection on target: {}", astlStatusString(status));
    return status;
  }
  return CompleteCollectionConfiguration(target, *collection_params, active_operation_ids);
}

auto Orchestrator::CompleteCollectionConfiguration(const ITarget *target, const astl_collection_params_t &params,
                                                   std::span<const OperationId> active_operation_ids)
    -> astl_status_code {
  // The caller holds _configure_mutex through publication of both the mapping and CONFIGURED state.
  auto status = _metric_manager->ClearStaleOperationStateForTarget(target, active_operation_ids);
  if (status == ASTL_STATUS_SUCCESS) {
    status = ResetTargetCollectionArtifacts(target);
  }
  if (status != ASTL_STATUS_SUCCESS) {
    ClearFailedCollectionConfiguration(target);
    return status;
  }

  // SCMI data events and timestamp rates are ready now. Keep these per-operation anchors for
  // every acquisition in this configuration: replacing an anchor while retaining sample history
  // can move normalized timestamps backwards even when the hardware timestamps increase.
  auto correlations = _collector_manager->GetNativeClockSnapshot(target);
  if (!correlations) {
    const auto error = correlations.error();
    ClearFailedCollectionConfiguration(target);
    return error;
  }
  _metric_manager->SetClockCorrelations(*correlations);
  ResetFinalOutputEmissionState();
  {
    std::lock_guard raw_samples_lock(_raw_samples_mtx);
    if ((params.flags & ASTL_NO_CACHING) != 0U) {
      _no_cache_targets.insert(target);
    } else {
      _no_cache_targets.erase(target);
    }
  }
  {
    std::lock_guard state_lock(_collection_state_mutex);
    _target_collection_states[target] = TargetCollectionState::CONFIGURED;
  }
  return ASTL_STATUS_SUCCESS;
}

auto Orchestrator::ClearFailedCollectionConfiguration(const ITarget *target) -> void {
  {
    std::lock_guard state_lock(_collection_state_mutex);
    _target_collection_states[target] = TargetCollectionState::UNCONFIGURED;
  }
  // Attempt every cleanup step even if one fails, preserving the original configuration error.
  const auto collector_status = _collector_manager->ClearConfiguredCollectionOnTarget(target);
  const auto metric_status    = _metric_manager->ClearStaleOperationStateForTarget(target, {});
  const auto artifact_status  = ResetTargetCollectionArtifacts(target);
  if (collector_status != ASTL_STATUS_SUCCESS || metric_status != ASTL_STATUS_SUCCESS ||
      artifact_status != ASTL_STATUS_SUCCESS) {
    ASTL_LOG_ERROR("Failed configuration cleanup on target {}: collector={}, metric={}, artifacts={}", target->Name(),
                   astlStatusString(collector_status), astlStatusString(metric_status),
                   astlStatusString(artifact_status));
  }
  {
    std::lock_guard raw_samples_lock(_raw_samples_mtx);
    _no_cache_targets.erase(target);
  }
  ResetFinalOutputEmissionState();
}

auto Orchestrator::ResetTargetCollectionArtifacts(const ITarget *target) -> astl_status_code {
  if (!target) {
    return ASTL_STATUS_BAD_ARGUMENT;
  }
  const auto stable_target_key = GetStableTargetKey(*target);

  {
    std::scoped_lock cache_lock{_cache_file_mtx};
    InvalidateRecentProcessedMetricSamples();
  }

  {
    std::lock_guard raw_lock(_raw_samples_mtx);
    _raw_samples.erase(target);
  }
  {
    std::lock_guard processed_lock(_processed_samples_mtx);
    _processed_samples.erase(target);
  }
  {
    std::lock_guard state_lock(_collection_state_mutex);
    _target_pause_timestamps.erase(target);
    _target_resume_timestamps.erase(target);
  }

  std::error_code remove_error;
  fs::remove(_cache_dir / (stable_target_key + kAstlFileExtension), remove_error);
  if (remove_error && remove_error != std::errc::no_such_file_or_directory) {
    ASTL_LOG_ERROR("Failed to remove cached samples for target {}: {}", target->Name(), remove_error.message());
    return ASTL_STATUS_INTERNAL_ERROR;
  }

  return ASTL_STATUS_SUCCESS;
}

auto Orchestrator::ResetAllCollectionArtifacts() -> astl_status_code {
  for (const auto &target : _topology_manager->GetTargets()) {
    const auto status = ResetTargetCollectionArtifacts(target.get());
    if (status != ASTL_STATUS_SUCCESS) {
      return status;
    }
  }

  {
    std::lock_guard raw_lock(_raw_samples_mtx);
    _raw_samples.clear();
    _no_cache_targets.clear();
  }
  {
    std::lock_guard processed_lock(_processed_samples_mtx);
    _processed_samples.clear();
  }
  {
    std::lock_guard state_lock(_collection_state_mutex);
    _target_pause_timestamps.clear();
    _target_resume_timestamps.clear();
  }

  return ASTL_STATUS_SUCCESS;
}

auto Orchestrator::ResetOperationIdsForCleanConfigure(const ITarget                 *target,
                                                      CollectionConfigureResetPolicy reset_policy) -> astl_status_code {
  bool should_reset = reset_policy == CollectionConfigureResetPolicy::AUTOMATIC;
  {
    std::lock_guard state_lock(_collection_state_mutex);
    for (const auto &[configured_target, state] : _target_collection_states) {
      if (state == TargetCollectionState::STARTING || state == TargetCollectionState::STARTED ||
          state == TargetCollectionState::PAUSED) {
        return ASTL_STATUS_COLLECTION_ALREADY_RUNNING;
      }
      if (state == TargetCollectionState::CONFIGURED && configured_target != target) {
        should_reset = false;
      }
    }
  }

  if (!should_reset) {
    return ASTL_STATUS_SUCCESS;
  }

  return ResetCollectionStateForCleanConfigureLocked();
}

auto Orchestrator::ResetCollectionStateForCleanConfigure() -> astl_status_code {
  std::lock_guard configure_lock(_configure_mutex);
  {
    std::lock_guard state_lock(_collection_state_mutex);
    for (const auto &[target, state] : _target_collection_states) {
      (void)target;
      if (state == TargetCollectionState::STARTING || state == TargetCollectionState::STARTED ||
          state == TargetCollectionState::PAUSED) {
        return ASTL_STATUS_COLLECTION_ALREADY_RUNNING;
      }
    }
  }

  return ResetCollectionStateForCleanConfigureLocked();
}

auto Orchestrator::ResetCollectionStateForCleanConfigureLocked() -> astl_status_code {
  const auto collector_reset_status = _collector_manager->ClearConfiguredCollections();
  if (collector_reset_status != ASTL_STATUS_SUCCESS) {
    return collector_reset_status;
  }
  MarkAllTargetsUnconfigured();
  const auto reset_status = ResetAllCollectionArtifacts();
  if (reset_status != ASTL_STATUS_SUCCESS) {
    return reset_status;
  }
  _metric_manager->ClearCollectionOperationState();
  // All previous samples have been removed: this is now a fresh live session.
  ClearLoadedPlatformInfo();
  CaptureSessionWallClockCorrelation();
  Operation::ResetOperationIdAllocator();
  ResetFinalOutputEmissionState();
  return ASTL_STATUS_SUCCESS;
}

auto Orchestrator::MarkAllTargetsUnconfigured() -> void {
  std::lock_guard state_lock(_collection_state_mutex);
  for (auto &[target, state] : _target_collection_states) {
    (void)target;
    state = TargetCollectionState::UNCONFIGURED;
  }
}

auto Orchestrator::ResetFinalOutputEmissionState() -> void {
  _perfetto_emission_state.store(FinalOutputEmissionState::NOT_EMITTED, std::memory_order_release);
  _intervalcsv_emission_state.store(FinalOutputEmissionState::NOT_EMITTED, std::memory_order_release);
  _final_rebuild_attempted.store(false, std::memory_order_release);
}

auto Orchestrator::TryBeginFinalOutputEmission(std::atomic<FinalOutputEmissionState> &emission_state) -> bool {
  auto expected = FinalOutputEmissionState::NOT_EMITTED;
  return emission_state.compare_exchange_strong(expected, FinalOutputEmissionState::EMITTING, std::memory_order_acq_rel,
                                                std::memory_order_acquire);
}

auto Orchestrator::FinishFinalOutputEmission(std::atomic<FinalOutputEmissionState> &emission_state,
                                             bool                                   emission_succeeded) -> void {
  emission_state.store(emission_succeeded ? FinalOutputEmissionState::EMITTED : FinalOutputEmissionState::NOT_EMITTED,
                       std::memory_order_release);
}
auto Orchestrator::StartCollectionImpl(const ITarget *target, bool start_paused) -> astl_status_code {
  std::lock_guard configure_lock(_configure_mutex);
  if (!_collector_manager) {
    ASTL_LOG_ERROR("Orchestrator::StartCollection called with null CollectorManager");
    return ASTL_STATUS_INTERNAL_ERROR;
  }
  const std::vector<std::unique_ptr<ITarget>> &targets = _topology_manager->GetTargets();
  auto                                         index   = std::find_if(std::begin(targets), std::end(targets),
                                                                      [target](auto const &owned_target) { return owned_target.get() == target; });
  if (index == std::end(targets)) {
    return ASTL_STATUS_INVALID_TARGET_HANDLE;
  }
  {
    std::lock_guard state_lock(_collection_state_mutex);
    auto            state_iterator = _target_collection_states.find(target);
    if (state_iterator == _target_collection_states.end()) {
      return ASTL_STATUS_INVALID_TARGET_HANDLE;
    }
    if (const auto status = CheckCollectionLifecycleAction(state_iterator->second, CollectionLifecycleAction::START);
        status != ASTL_STATUS_SUCCESS) {
      return status;
    }
    state_iterator->second = TargetCollectionState::STARTING;
  }
  std::unique_lock lock{_raw_samples_mtx};
  _raw_samples[target].clear();
  lock.unlock();  // in case _collector_manager runs operations on Start that try to sink samples to us

  const auto start_status = _collector_manager->StartOnTarget(target);
  if (start_status != ASTL_STATUS_SUCCESS) {
    // Re-acquire lock and guard against a concurrent StopCollection that may have already
    // transitioned us out of STARTING while StartOnTarget() was in flight.
    std::lock_guard state_lock(_collection_state_mutex);
    auto            it = _target_collection_states.find(target);
    if (it != _target_collection_states.end() && it->second == TargetCollectionState::STARTING) {
      it->second = TargetCollectionState::CONFIGURED;
    }
    return start_status;
  }

  if (!start_paused) {
    std::lock_guard state_lock(_collection_state_mutex);
    auto            it = _target_collection_states.find(target);
    if (it != _target_collection_states.end() && it->second == TargetCollectionState::STARTING) {
      it->second = TargetCollectionState::STARTED;
    }
    return ASTL_STATUS_SUCCESS;
  }

  auto pause_status = _collector_manager->PauseOnTarget(target);
  if (pause_status == ASTL_STATUS_SUCCESS) {
    // A pause event is about to be recorded; ensure the lifecycle-event metric exists for it.
    EnsureLifecycleEventMetricForTarget(target);
    std::lock_guard state_lock(_collection_state_mutex);
    auto            it = _target_collection_states.find(target);
    if (it != _target_collection_states.end() && it->second == TargetCollectionState::STARTING) {
      it->second = TargetCollectionState::PAUSED;
    }
    _target_pause_timestamps[target] = std::chrono::steady_clock::now();
    return ASTL_STATUS_SUCCESS;
  }

  const auto rollback_status = _collector_manager->StopOnTarget(target);
  {
    std::lock_guard raw_samples_lock(_raw_samples_mtx);
    _raw_samples[target].clear();
  }
  {
    std::lock_guard state_lock(_collection_state_mutex);
    auto            it = _target_collection_states.find(target);
    if (it != _target_collection_states.end() && it->second == TargetCollectionState::STARTING) {
      it->second =
          (rollback_status == ASTL_STATUS_SUCCESS) ? TargetCollectionState::CONFIGURED : TargetCollectionState::STARTED;
    }
  }
  if (rollback_status != ASTL_STATUS_SUCCESS) {
    ASTL_LOG_ERROR("Failed to roll back collection start after pause request failed: {}",
                   astlStatusString(rollback_status));
    return rollback_status;
  }
  if (pause_status == astl::kInternalNotImplemented) {
    return ASTL_STATUS_PAUSE_UNSUPPORTED;
  }
  return pause_status;
}

auto Orchestrator::StartCollection(const ITarget *target) -> astl_status_code {
  return StartCollectionImpl(target, false);
}

auto Orchestrator::StartCollectionPaused(const ITarget *target) -> astl_status_code {
  return StartCollectionImpl(target, true);
}

auto Orchestrator::RollbackStartedCollectionToConfigured(const ITarget *target) -> astl_status_code {
  if (!target) {
    return ASTL_STATUS_BAD_ARGUMENT;
  }
  if (!_collector_manager) {
    ASTL_LOG_ERROR("Orchestrator::RollbackStartedCollectionToConfigured called with null CollectorManager");
    return ASTL_STATUS_INTERNAL_ERROR;
  }

  const auto stop_status = _collector_manager->StopOnTarget(target);
  if (stop_status != ASTL_STATUS_SUCCESS) {
    return stop_status;
  }

  const auto reset_status = ResetTargetCollectionArtifacts(target);
  if (reset_status != ASTL_STATUS_SUCCESS) {
    return reset_status;
  }
  ResetFinalOutputEmissionState();

  {
    std::lock_guard state_lock(_collection_state_mutex);
    _target_collection_states[target] = TargetCollectionState::CONFIGURED;
  }

  return ASTL_STATUS_SUCCESS;
}

auto Orchestrator::ReadImmediate(const ITarget *target) -> astl_status_code {
  std::lock_guard configure_lock(_configure_mutex);
  if (!_collector_manager) {
    ASTL_LOG_ERROR("Orchestrator::ReadImmediate called with null CollectorManager");
    return ASTL_STATUS_INTERNAL_ERROR;
  }
  if (!_metric_manager) {
    ASTL_LOG_ERROR("Orchestrator::ReadImmediate called with null MetricManager");
    return ASTL_STATUS_INTERNAL_ERROR;
  }

  {
    std::lock_guard state_lock(_collection_state_mutex);
    const auto      state = _target_collection_states.find(target);
    if (state != _target_collection_states.end() && state->second == TargetCollectionState::UNCONFIGURED) {
      return ASTL_STATUS_COLLECTION_NOT_CONFIGURED;
    }
  }

  return _collector_manager->ReadImmediateOnTarget(target);
}

auto Orchestrator::PauseCollection(const ITarget *target) -> astl_status_code {
  const std::vector<std::unique_ptr<ITarget>> &targets = _topology_manager->GetTargets();
  auto                                         index   = std::find_if(std::begin(targets), std::end(targets),
                                                                      [target](auto const &owned_target) { return owned_target.get() == target; });
  if (index == std::end(targets)) {
    return ASTL_STATUS_INVALID_TARGET_HANDLE;
  }
  astl_status_code collector_status{ASTL_STATUS_SUCCESS};
  {
    std::lock_guard state_lock(_collection_state_mutex);
    auto            state_iterator = _target_collection_states.find(target);
    if (state_iterator == _target_collection_states.end()) {
      return ASTL_STATUS_INVALID_TARGET_HANDLE;
    }
    if (const auto status = CheckCollectionLifecycleAction(state_iterator->second, CollectionLifecycleAction::PAUSE);
        status != ASTL_STATUS_SUCCESS) {
      return status;
    }
  }
  // A pause event is about to be recorded; ensure the lifecycle-event metric exists for it.
  EnsureLifecycleEventMetricForTarget(target);
  collector_status = _collector_manager->PauseOnTarget(target);
  if (collector_status != ASTL_STATUS_SUCCESS) {
    if (collector_status == astl::kInternalNotImplemented) {
      return ASTL_STATUS_PAUSE_UNSUPPORTED;
    }
    return collector_status;
  }
  {
    std::lock_guard state_lock(_collection_state_mutex);
    _target_collection_states[target] = TargetCollectionState::PAUSED;
    _target_pause_timestamps[target]  = std::chrono::steady_clock::now();
  }
  return ASTL_STATUS_SUCCESS;
}

auto Orchestrator::ResumeCollection(const ITarget *target) -> astl_status_code {
  const std::vector<std::unique_ptr<ITarget>> &targets = _topology_manager->GetTargets();
  auto                                         index   = std::find_if(std::begin(targets), std::end(targets),
                                                                      [target](auto const &owned_target) { return owned_target.get() == target; });
  if (index == std::end(targets)) {
    return ASTL_STATUS_INVALID_TARGET_HANDLE;
  }
  astl_status_code collector_status{ASTL_STATUS_SUCCESS};
  {
    std::lock_guard state_lock(_collection_state_mutex);
    auto            state_iterator = _target_collection_states.find(target);
    if (state_iterator == _target_collection_states.end()) {
      return ASTL_STATUS_INVALID_TARGET_HANDLE;
    }
    if (const auto status = CheckCollectionLifecycleAction(state_iterator->second, CollectionLifecycleAction::RESUME);
        status != ASTL_STATUS_SUCCESS) {
      return status;
    }
  }
  // A resume event is about to be recorded; ensure the lifecycle-event metric exists for it.
  EnsureLifecycleEventMetricForTarget(target);
  collector_status = _collector_manager->ResumeOnTarget(target);
  if (collector_status != ASTL_STATUS_SUCCESS) {
    if (collector_status == astl::kInternalNotImplemented) {
      return ASTL_STATUS_RESUME_UNSUPPORTED;
    }
    return collector_status;
  }
  {
    std::lock_guard state_lock(_collection_state_mutex);
    _target_collection_states[target] = TargetCollectionState::STARTED;
    _target_resume_timestamps[target] = std::chrono::steady_clock::now();
  }
  return ASTL_STATUS_SUCCESS;
}

auto Orchestrator::ValidateStopCollectionTarget(const ITarget *target) const -> astl_status_code {
  auto status = ASTL_STATUS_SUCCESS;
  if (!_metric_manager) {
    ASTL_LOG_ERROR("null _metric_manager in Orchestrator::StopCollection");
    status = ASTL_STATUS_INTERNAL_ERROR;
  } else if (!_collector_manager) {
    ASTL_LOG_ERROR("null _collector_manager in Orchestrator::StopCollection");
    status = ASTL_STATUS_INTERNAL_ERROR;
  } else {
    const std::vector<std::unique_ptr<ITarget>> &targets = _topology_manager->GetTargets();
    const auto                                   index   = std::find_if(std::begin(targets), std::end(targets),
                                                                        [target](auto const &owned_target) { return owned_target.get() == target; });
    if (index == std::end(targets)) {
      status = ASTL_STATUS_INVALID_TARGET_HANDLE;
    } else {
      std::lock_guard state_lock(_collection_state_mutex);
      const auto      state_iterator = _target_collection_states.find(target);
      if (state_iterator == _target_collection_states.end()) {
        status = ASTL_STATUS_INVALID_TARGET_HANDLE;
      } else {
        status = CheckCollectionLifecycleAction(state_iterator->second, CollectionLifecycleAction::STOP);
      }
    }
  }
  return status;
}

auto Orchestrator::FlushPendingRawSamples(const ITarget *target) -> astl_status_code {
  std::scoped_lock cache_lock{_cache_file_mtx};
  std::lock_guard  raw_lock{_raw_samples_mtx};
  const auto       iter = _raw_samples.find(target);
  if (iter == _raw_samples.end() || iter->second.empty()) {
    return ASTL_STATUS_SUCCESS;
  }
  const auto status = SerializeBatchWithRollback(GetStableTargetKey(*target), iter->second, _cache_dir);
  if (status != ASTL_STATUS_SUCCESS) {
    ASTL_LOG_ERROR("Failed to serialize remaining samples for {}", target->Name());
    return status;
  }
  iter->second.clear();
  return ASTL_STATUS_SUCCESS;
}

auto Orchestrator::StopCollection(const ITarget *target) -> astl_status_code {
  if (const auto validation_status = ValidateStopCollectionTarget(target); validation_status != ASTL_STATUS_SUCCESS) {
    return validation_status;
  }

  auto status = _collector_manager->StopOnTarget(target);  // finalize collector state
  if (status != ASTL_STATUS_SUCCESS) {
    return status;
  }

  status = FlushPendingRawSamples(target);
  if (status != ASTL_STATUS_SUCCESS) {
    return status;
  }

  // if we've now stopped collection on all the targets, finalize metric processing and output
  if (!_collector_manager->IsAnyTargetBeingCollected()) {
    // Emit Perfetto trace (if requested) after metrics are summarized (processed samples complete)
    EmitPerfettoTraceIfRequested();

    // Emit Interval CSV trace (if requested) after metrics are summarized (processed samples complete)
    EmitIntervalCsvIfRequested();

    // Emit Summary CSV (if requested) after metrics are summarized (processed samples complete)
    EmitSummaryCsvIfRequested();
  }
  {
    std::lock_guard state_lock(_collection_state_mutex);
    _target_collection_states[target] = TargetCollectionState::STOPPED;
  }

  return ASTL_STATUS_SUCCESS;
}

auto Orchestrator::EmitPerfettoTraceIfRequested() -> void {
  if (!TryBeginFinalOutputEmission(_perfetto_emission_state)) {
    return;
  }

  std::string perfetto_path = astl::RuntimeOptions().OutputPath(astl::RuntimeOptions().perfetto_path);
  if (perfetto_path.empty()) {
    FinishFinalOutputEmission(_perfetto_emission_state, false);
    return;  // no-op if unset
  }
  EnsureFinalEmissionProcessedSamplesRebuilt();
  // Acquire processed samples snapshot under lock to avoid race with late sample insertion.
  std::lock_guard processed_lock{_processed_samples_mtx};
  if (_processed_samples.empty()) {
    ASTL_LOG_INFO("Perfetto trace requested but no processed samples available; emitting empty trace");
  }
  if (!_output_manager) {
    ASTL_LOG_ERROR("EmitPerfettoTraceIfRequested: OutputManager unavailable");
    FinishFinalOutputEmission(_perfetto_emission_state, false);
    return;
  }
  // Dispatch all processed samples via OutputManager using PERFETTO type.
  astl_status_code status =
      _output_manager->OutputProcessedSamples(_processed_samples, OutputType::PERFETTO, nullptr, nullptr);
  if (status != ASTL_STATUS_SUCCESS) {
    ASTL_LOG_ERROR("EmitPerfettoTraceIfRequested: failed to emit Perfetto trace (status={})", status);
    FinishFinalOutputEmission(_perfetto_emission_state, false);
    return;
  }
  FinishFinalOutputEmission(_perfetto_emission_state, true);
  ASTL_LOG_INFO("Perfetto trace emission completed (env path='{}')", perfetto_path);
}

auto Orchestrator::EmitIntervalCsvIfRequested() -> void {
  if (!TryBeginFinalOutputEmission(_intervalcsv_emission_state)) {
    return;
  }

  std::string csv_path = astl::RuntimeOptions().OutputPath(astl::RuntimeOptions().interval_csv_path);
  if (csv_path.empty()) {
    FinishFinalOutputEmission(_intervalcsv_emission_state, false);
    return;  // nothing to do
  }
  EnsureFinalEmissionProcessedSamplesRebuilt();

  std::lock_guard processed_lock{_processed_samples_mtx};
  if (!_output_manager) {
    ASTL_LOG_ERROR("EmitIntervalCsvIfRequested: OutputManager unavailable");
    FinishFinalOutputEmission(_intervalcsv_emission_state, false);
    return;
  }
  astl_status_code status =
      _output_manager->OutputProcessedSamples(_processed_samples, OutputType::INTERVAL_CSV, nullptr, nullptr);
  if (status != ASTL_STATUS_SUCCESS) {
    ASTL_LOG_ERROR("EmitIntervalCsvIfRequested: failed to emit interval CSV (status={})", status);
    FinishFinalOutputEmission(_intervalcsv_emission_state, false);
    return;
  }
  FinishFinalOutputEmission(_intervalcsv_emission_state, true);
  ASTL_LOG_INFO("Interval CSV emission completed (env path='{}')", csv_path);
}

auto Orchestrator::EmitSummaryCsvIfRequested() -> void {
  std::string csv_path = astl::GetEnvVar(astl::EnvVar::ASTL_OUTPUT_SUMMARY_CSV);
  if (csv_path.empty()) {
    return;  // no-op if unset
  }

  EnsureFinalEmissionProcessedSamplesRebuilt();

  // Acquire processed samples snapshot under lock to avoid race with late sample insertion.
  std::lock_guard processed_lock{_processed_samples_mtx};
  if (_processed_samples.empty()) {
    ASTL_LOG_INFO("Summary CSV requested but no processed samples available; emitting empty file");
  }
  if (!_output_manager) {
    ASTL_LOG_ERROR("EmitSummaryCsvIfRequested: OutputManager unavailable");
    return;
  }
  // Dispatch all processed samples via OutputManager using SUMMARY_CSV type.
  astl_status_code status =
      _output_manager->OutputProcessedSamples(_processed_samples, OutputType::SUMMARY_CSV, nullptr, nullptr);
  if (status != ASTL_STATUS_SUCCESS) {
    ASTL_LOG_ERROR("EmitSummaryCsvIfRequested: failed to emit summary CSV (status={})", status);
    return;
  }
  ASTL_LOG_INFO("Summary CSV emission completed (env path='{}')", csv_path);
}

auto Orchestrator::EnsureFinalEmissionProcessedSamplesRebuilt() const -> void {
  if (_final_rebuild_attempted.exchange(true, std::memory_order_acq_rel)) {
    return;
  }
  RebuildProcessedSamplesForAllTargets();
}

auto Orchestrator::RebuildProcessedSamplesForAllTargets() const -> void {
  // Ensure _processed_samples is fully populated before emission.
  // Rebuild each target at most once to avoid repeated cache replay work.
  if (!_metric_manager || !_topology_manager) {
    return;
  }
  if (_cache_dir.empty()) {
    return;
  }

  for (const auto &target : _topology_manager->GetTargets()) {
    // Rebuild is only meaningful if a cached raw-sample batch exists for this target.
    // This avoids expensive and unnecessary metric-manager probing in no-samples paths.
    const auto cache_file_path = _cache_dir / (GetStableTargetKey(*target) + kAstlFileExtension);
    if (!fs::exists(cache_file_path)) {
      continue;
    }

    std::scoped_lock            visit_lock{_batch_visit_mtx};
    std::scoped_lock            cache_lock{_cache_file_mtx};
    std::vector<RawSampledData> trailing_samples;
    {
      std::scoped_lock raw_lock{_raw_samples_mtx};
      if (const auto raw_it = _raw_samples.find(target.get()); raw_it != _raw_samples.end()) {
        trailing_samples = raw_it->second;
      }
    }

    std::ifstream stream{cache_file_path, std::ios::binary};
    if (!stream) {
      ASTL_LOG_ERROR("Failed to open raw sample cache for final output: {}", cache_file_path.string());
      continue;
    }
    // Final output interfaces consume a complete ProcessedSamplesMap. Rebuild every metric for
    // this target in one cache pass instead of invoking the single-metric batch visitor once per
    // metric, which makes report generation scale quadratically with the metric count.
    if (const auto status = ProcessRawSampleCacheStream(target.get(), stream, trailing_samples);
        status != ASTL_STATUS_SUCCESS) {
      ASTL_LOG_ERROR("Failed to rebuild processed samples for final output on target {} (status={})", target->Name(),
                     status);
    }
  }
}

auto Orchestrator::SinkRawSampleOutcome(const ITarget *target, OperationId operation_id, astl::EmptyResultReason reason)
    -> void {
  {
    std::scoped_lock raw_lock{_raw_samples_mtx};
    if (!_no_cache_targets.contains(target)) {
      return;
    }
  }
  std::scoped_lock processing_lock{_metric_processing_mtx};
  _metric_manager->RecordRawSampleOutcome(target, operation_id, reason);
}

auto Orchestrator::SinkRawSamples(const ITarget *target, std::span<RawSampledData> raw_samples) -> astl_status_code {
  if (!target) {
    ASTL_LOG_ERROR("Orchestrator::SinkSamples called with null target");
    return ASTL_STATUS_BAD_ARGUMENT;
  }

  /* Get the target name - just for logging */
  astl_target_props_t properties;
  auto                result = target->GetProperties(&properties);
  if (result != ASTL_STATUS_SUCCESS) {
    return result;
  }
  ASTL_LOG_DEBUG("Received {} samples for target {}", raw_samples.size(), properties.name);
  const auto stable_target_key = GetStableTargetKey(*target);

  if (!raw_samples.empty()) [[likely]] {
    bool cache_suppressed = false;
    {
      std::scoped_lock lock{_raw_samples_mtx};
      cache_suppressed = _no_cache_targets.contains(target);
    }
    if (cache_suppressed) {
      std::vector<RawSampledData> samples_to_process{raw_samples.begin(), raw_samples.end()};
      RawSamplesMap               uncached_samples{
                        {target, std::move(samples_to_process)}
      };
      std::scoped_lock processing_lock{_metric_processing_mtx};
      return _metric_manager->ProcessRawSamples(uncached_samples);
    }

    const auto append_status = AppendCachedRawSamples(target, raw_samples, stable_target_key);
    if (append_status != ASTL_STATUS_SUCCESS) {
      return append_status;
    }

    // Preserve per-sample debug logging (separate pass keeps insertion branch-predictable / cache-friendly).
    for (const auto &sample : raw_samples) {
      auto timestamp_ns = sample.raw_tick;
      auto value        = sample.value;
      ASTL_LOG_DEBUG("Raw Sample - raw_tick: {}, value: {}", timestamp_ns, value);
    }
  }

  return ASTL_STATUS_SUCCESS;
}

auto Orchestrator::AppendCachedRawSamples(const ITarget *target, std::span<RawSampledData> raw_samples,
                                          const std::string &stable_target_key) -> astl_status_code {
  std::scoped_lock cache_lock{_cache_file_mtx};
  InvalidateRecentProcessedMetricSamples();
  std::size_t input_offset{0};
  while (input_offset < raw_samples.size()) {
    std::scoped_lock raw_lock{_raw_samples_mtx};
    auto            &pending = _raw_samples[target];
    pending.reserve(_sample_batch_size);
    const auto count = std::min(_sample_batch_size - pending.size(), raw_samples.size() - input_offset);
    pending.insert(pending.end(), raw_samples.begin() + static_cast<std::ptrdiff_t>(input_offset),
                   raw_samples.begin() + static_cast<std::ptrdiff_t>(input_offset + count));
    input_offset += count;
    if (pending.size() != _sample_batch_size) {
      continue;
    }

    const auto status = SerializeBatchWithRollback(stable_target_key, pending, _cache_dir);
    if (status == ASTL_STATUS_SUCCESS) {
      pending.clear();
      continue;
    }
    return status;
  }
  return ASTL_STATUS_SUCCESS;
}

auto Orchestrator::ConsumeProcessedMetricSamplesIfUncached(const IMetric *metric, const ITarget *target) -> void {
  if (!metric || !target) {
    return;
  }
  {
    std::scoped_lock raw_lock{_raw_samples_mtx};
    if (!_no_cache_targets.contains(target)) {
      return;
    }
  }

  std::scoped_lock processing_lock{_metric_processing_mtx};
  bool             consumed = false;
  {
    std::scoped_lock processed_lock{_processed_samples_mtx};
    auto             target_it = _processed_samples.find(target);
    if (target_it != _processed_samples.end()) {
      consumed = target_it->second.erase(metric) != 0;
      if (target_it->second.empty()) {
        _processed_samples.erase(target_it);
      }
    }
  }
  if (consumed) {
    _metric_manager->ClearEmptyResultReason(metric);
  }
}

auto Orchestrator::SinkProcessedSamples(const ITarget *target, const IMetric *metric,
                                        std::span<const ProcessedSampledData> processed_samples) -> astl_status_code {
  if (!target) {
    ASTL_LOG_ERROR("Orchestrator::SinkProcessedSamples called with null target");
    return ASTL_STATUS_BAD_ARGUMENT;
  }

  if (!metric) {
    ASTL_LOG_ERROR("Orchestrator::SinkProcessedSamples called with null metric");
    return ASTL_STATUS_BAD_ARGUMENT;
  }

  ASTL_LOG_DEBUG("Received {} samples for metric {} on target {}", processed_samples.size(), metric->Name(),
                 target->Name());

  if (g_batch_visit_consumer != nullptr && target == g_batch_visit_target) {
    return metric == g_batch_visit_metric ? (*g_batch_visit_consumer)(processed_samples) : ASTL_STATUS_SUCCESS;
  }

  {
    std::scoped_lock lock{_processed_samples_mtx};
    auto            &metric_map = _processed_samples[target];
    auto            &vec        = metric_map[metric];
    // Batch reserve up-front to avoid repeated reallocations when adding N new processed samples.
    if (vec.capacity() < vec.size() + processed_samples.size()) {
      auto required = vec.size() + processed_samples.size();
      // Same growth heuristic (1.5x + bias) abstracted via named constants.
      auto new_cap = static_cast<size_t>((required * kProcSampleGrowthNumerator / kProcSampleGrowthDenominator) +
                                         kProcSampleGrowthBias);
      vec.reserve(new_cap);
    }
    for (const auto &sample : processed_samples) {
      vec.push_back(sample);
      auto timestamp_ns = sample.timestamp.time_since_epoch().count();
      auto value        = sample.value;
      ASTL_LOG_DEBUG("Processed Sample - timestamp (ns since epoch): {}, value: {}", timestamp_ns, value);
    }
  }

  return ASTL_STATUS_SUCCESS;
}

auto Orchestrator::VisitProcessedMetricSampleBatches(const IMetric *metric, const ITarget *target,
                                                     const ProcessedSampleBatchConsumer &consumer) const
    -> astl_status_code {
  if (!metric || !target || !consumer || !_metric_manager) {
    return ASTL_STATUS_BAD_ARGUMENT;
  }

  std::scoped_lock visit_lock{_batch_visit_mtx};
  std::scoped_lock cache_lock{_cache_file_mtx};
  if (const auto recent_status = VisitRecentProcessedMetricSamples(metric, target, consumer)) {
    return *recent_status;
  }
  InvalidateRecentProcessedMetricSamples();
  std::vector<RawSampledData> trailing_samples;
  {
    std::scoped_lock raw_lock{_raw_samples_mtx};
    if (const auto raw_it = _raw_samples.find(target); raw_it != _raw_samples.end()) {
      trailing_samples = raw_it->second;
    }
  }

  const fs::path cache_path = _cache_dir / (GetStableTargetKey(*target) + kAstlFileExtension);
  const bool     has_cache  = fs::exists(cache_path);
  if (!has_cache && trailing_samples.empty()) {
    return VisitInMemoryProcessedMetricSampleBatches(metric, target, consumer);
  }
  if (has_cache && !fs::is_regular_file(cache_path)) {
    ASTL_LOG_ERROR("Raw sample cache path {} is not a regular file", cache_path.string());
    return ASTL_STATUS_INTERNAL_ERROR;
  }
  return VisitRawMetricSampleBatchesAndRemember(
      RawMetricBatchSource{metric, target, has_cache ? cache_path : fs::path{}, trailing_samples}, consumer);
}

auto Orchestrator::VisitRawMetricSampleBatchesAndRemember(const RawMetricBatchSource         &source,
                                                          const ProcessedSampleBatchConsumer &consumer) const
    -> astl_status_code {
  BoundedProcessedSampleSnapshot recent_snapshot{_sample_batch_size};
  const auto                     collecting_consumer = [&](std::span<const ProcessedSampledData> batch) {
    const auto status = consumer(batch);
    if (status == ASTL_STATUS_SUCCESS) {
      recent_snapshot.Add(batch);
    }
    return status;
  };
  const auto status = VisitRawMetricSampleBatches(source.metric, source.target, collecting_consumer, source.cache_path,
                                                  source.trailing_samples);
  if (status == ASTL_STATUS_SUCCESS && !recent_snapshot.Overflowed()) {
    RememberRecentProcessedMetricSamples(source.metric, source.target, recent_snapshot.Take());
  }
  return status;
}

auto Orchestrator::VisitProcessedMetricSampleBatchesTwice(const IMetric *metric, const ITarget *target,
                                                          const ProcessedSampleBatchConsumer &first_consumer,
                                                          const ProcessedSampleBatchConsumer &second_consumer,
                                                          astl::EmptyResultReason            *empty_reason) const
    -> astl_status_code {
  auto status = ASTL_STATUS_SUCCESS;
  if (metric == nullptr) {
    status = ASTL_STATUS_BAD_ARGUMENT;
  } else if (target == nullptr) {
    status = ASTL_STATUS_BAD_ARGUMENT;
  } else if (!first_consumer) {
    status = ASTL_STATUS_BAD_ARGUMENT;
  } else if (!second_consumer) {
    status = ASTL_STATUS_BAD_ARGUMENT;
  } else if (!_metric_manager) {
    status = ASTL_STATUS_BAD_ARGUMENT;
  }

  if (status != ASTL_STATUS_SUCCESS) {
    return status;
  }

  if (empty_reason) {
    *empty_reason = astl::EmptyResultReason::UNKNOWN;
    if (const auto uncached_status =
            VisitUncachedMetricSamplesWithReason(metric, target, first_consumer, second_consumer, *empty_reason)) {
      return *uncached_status;
    }
  }

  std::scoped_lock visit_lock{_batch_visit_mtx};
  std::scoped_lock cache_lock{_cache_file_mtx};
  if (const auto recent_status =
          VisitRecentProcessedMetricSamplesTwice(metric, target, first_consumer, second_consumer)) {
    return *recent_status;
  }
  InvalidateRecentProcessedMetricSamples();

  std::vector<RawSampledData> trailing_samples;
  {
    std::scoped_lock raw_lock{_raw_samples_mtx};
    if (const auto raw_it = _raw_samples.find(target); raw_it != _raw_samples.end()) {
      trailing_samples = raw_it->second;
    }
  }

  const fs::path cache_path = _cache_dir / (GetStableTargetKey(*target) + kAstlFileExtension);
  const bool     has_cache  = fs::exists(cache_path);
  if (!has_cache && trailing_samples.empty()) {
    status = VisitInMemoryProcessedMetricSampleBatchesTwice(metric, target, first_consumer, second_consumer);
  } else if (has_cache && !fs::is_regular_file(cache_path)) {
    status = ASTL_STATUS_INTERNAL_ERROR;
  } else {
    status = VisitRawMetricSampleBatchesTwice(
        RawMetricBatchSource{metric, target, has_cache ? cache_path : fs::path{}, trailing_samples}, first_consumer,
        second_consumer);
  }
  return status;
}

auto Orchestrator::VisitUncachedMetricSamplesWithReason(const IMetric *metric, const ITarget *target,
                                                        const ProcessedSampleBatchConsumer &first_consumer,
                                                        const ProcessedSampleBatchConsumer &second_consumer,
                                                        astl::EmptyResultReason            &empty_reason) const
    -> astl::compat::optional<astl_status_code> {
  {
    std::scoped_lock raw_lock{_raw_samples_mtx};
    if (!_no_cache_targets.contains(target)) {
      return astl::compat::nullopt;
    }
  }
  // Snapshot samples and their diagnostic while collector processing is excluded.
  std::scoped_lock processing_lock{_metric_processing_mtx};
  bool             has_samples = false;
  const auto       inspect     = [&](std::span<const ProcessedSampledData> samples) {
    has_samples = has_samples || !samples.empty();
    return first_consumer(samples);
  };
  const auto status = VisitInMemoryProcessedMetricSampleBatchesTwice(metric, target, inspect, second_consumer);
  if (status == ASTL_STATUS_SUCCESS && !has_samples) {
    empty_reason = _metric_manager->GetEmptyResultReason(metric);
  }
  return status;
}

auto Orchestrator::VisitRawMetricSampleBatchesTwice(const RawMetricBatchSource         &source,
                                                    const ProcessedSampleBatchConsumer &first_consumer,
                                                    const ProcessedSampleBatchConsumer &second_consumer) const
    -> astl_status_code {
  BoundedProcessedSampleSnapshot recent_snapshot{_sample_batch_size};
  const auto                     collecting_consumer = [&](std::span<const ProcessedSampledData> batch) {
    const auto status = first_consumer(batch);
    if (status == ASTL_STATUS_SUCCESS) {
      recent_snapshot.Add(batch);
    }
    return status;
  };
  auto status = VisitRawMetricSampleBatches(source.metric, source.target, collecting_consumer, source.cache_path,
                                            source.trailing_samples);
  if (status != ASTL_STATUS_SUCCESS) {
    return status;
  }
  if (recent_snapshot.Overflowed()) {
    return VisitRawMetricSampleBatches(source.metric, source.target, second_consumer, source.cache_path,
                                       source.trailing_samples);
  }

  auto samples = recent_snapshot.Take();
  status       = VisitSampleSpanBatches(samples, second_consumer, _sample_batch_size);
  if (status == ASTL_STATUS_SUCCESS) {
    RememberRecentProcessedMetricSamples(source.metric, source.target, std::move(samples));
  }
  return status;
}

auto Orchestrator::VisitRecentProcessedMetricSamples(const IMetric *metric, const ITarget *target,
                                                     const ProcessedSampleBatchConsumer &consumer) const
    -> astl::compat::optional<astl_status_code> {
  if (_recent_processed_metric != metric || _recent_processed_target != target) {
    return astl::compat::nullopt;
  }
  return VisitSampleSpanBatches(_recent_processed_samples, consumer, _sample_batch_size);
}

auto Orchestrator::VisitRecentProcessedMetricSamplesTwice(const IMetric *metric, const ITarget *target,
                                                          const ProcessedSampleBatchConsumer &first_consumer,
                                                          const ProcessedSampleBatchConsumer &second_consumer) const
    -> astl::compat::optional<astl_status_code> {
  const auto first_status = VisitRecentProcessedMetricSamples(metric, target, first_consumer);
  if (!first_status || *first_status != ASTL_STATUS_SUCCESS) {
    return first_status;
  }
  return VisitRecentProcessedMetricSamples(metric, target, second_consumer);
}

auto Orchestrator::RememberRecentProcessedMetricSamples(const IMetric *metric, const ITarget *target,
                                                        std::vector<ProcessedSampledData> samples) const -> void {
  _recent_processed_target  = target;
  _recent_processed_metric  = metric;
  _recent_processed_samples = std::move(samples);
}

auto Orchestrator::InvalidateRecentProcessedMetricSamples() const -> void {
  _recent_processed_target = nullptr;
  _recent_processed_metric = nullptr;
  _recent_processed_samples.clear();
}

auto Orchestrator::VisitInMemoryProcessedMetricSampleBatchesTwice(
    const IMetric *metric, const ITarget *target, const ProcessedSampleBatchConsumer &first_consumer,
    const ProcessedSampleBatchConsumer &second_consumer) const -> astl_status_code {
  std::scoped_lock samples_lock{_processed_samples_mtx};
  const auto       target_it = _processed_samples.find(target);
  auto             status    = ASTL_STATUS_SUCCESS;
  if (target_it != _processed_samples.end()) {
    const auto metric_it = target_it->second.find(metric);
    if (metric_it != target_it->second.end()) {
      const auto samples = std::span<const ProcessedSampledData>{metric_it->second};
      status             = VisitSampleSpanBatches(samples, first_consumer, _sample_batch_size);
      if (status == ASTL_STATUS_SUCCESS) {
        status = VisitSampleSpanBatches(samples, second_consumer, _sample_batch_size);
      }
    }
  }
  return status;
}

auto Orchestrator::VisitInMemoryProcessedMetricSampleBatches(const IMetric *metric, const ITarget *target,
                                                             const ProcessedSampleBatchConsumer &consumer) const
    -> astl_status_code {
  std::scoped_lock samples_lock{_processed_samples_mtx};
  const auto       target_it = _processed_samples.find(target);
  if (target_it == _processed_samples.end()) {
    return ASTL_STATUS_SUCCESS;
  }
  const auto metric_it = target_it->second.find(metric);
  if (metric_it == target_it->second.end()) {
    return ASTL_STATUS_SUCCESS;
  }

  const auto samples = std::span<const ProcessedSampledData>{metric_it->second};
  for (std::size_t offset = 0; offset < samples.size(); offset += _sample_batch_size) {
    const auto count  = std::min(_sample_batch_size, samples.size() - offset);
    const auto status = consumer(samples.subspan(offset, count));
    if (status != ASTL_STATUS_SUCCESS) {
      return status;
    }
  }
  return ASTL_STATUS_SUCCESS;
}

auto Orchestrator::VisitRawMetricSampleBatches(const IMetric *metric, const ITarget *target,
                                               const ProcessedSampleBatchConsumer &consumer, const fs::path &cache_path,
                                               std::span<const RawSampledData> trailing_samples) const
    -> astl_status_code {
  const BatchVisitContextGuard context_guard{target, metric, consumer};
  if (cache_path.empty()) {
    std::istringstream empty_stream{std::string{}, std::ios::binary};
    return ProcessRawSampleCacheStream(target, empty_stream, trailing_samples);
  }
  std::ifstream stream{cache_path, std::ios::binary};
  if (!stream) {
    return ASTL_STATUS_INTERNAL_ERROR;
  }
  return ProcessRawSampleCacheStream(target, stream, trailing_samples);
}

auto Orchestrator::GetPauseMarkersSnapshot() const -> PauseMarkersMap {
  // Resolve each target's pause-event metric directly from MetricManager — no opaque handle
  std::unordered_map<const ITarget *, const IMetric *> target_to_pause_metric;
  {
    std::lock_guard state_lock{_collection_state_mutex};
    for (const auto &[target, collection_state] : _target_collection_states) {
      static_cast<void>(collection_state);
      if (const auto *pause_metric = _metric_manager->GetLifecycleEventMetricOnTarget(target);
          pause_metric != nullptr) {
        target_to_pause_metric[target] = pause_metric;
      }
    }
  }

  // Phase 2: snapshot timestamps from _processed_samples under the mutex.
  PauseMarkersMap result;
  std::lock_guard lock{_processed_samples_mtx};
  for (const auto &[target, pause_metric] : target_to_pause_metric) {
    const auto target_it = _processed_samples.find(target);
    if (target_it == _processed_samples.end()) {
      continue;
    }
    const auto metric_it = target_it->second.find(pause_metric);
    if (metric_it == target_it->second.end()) {
      continue;
    }
    auto &timestamps = result[target];
    timestamps.reserve(metric_it->second.size());
    for (const auto &sample : metric_it->second) {
      // Filter to pause events only (value=0).  Resume events (value=1) share the same
      // EventMetric but must not be passed to ComputeTimeWeightedAverage as pause boundaries.
      const auto *val = std::get_if<uint64_t>(&sample.value.value);
      if (val != nullptr && *val == 0) {
        timestamps.push_back(sample.timestamp);
      }
    }
  }
  return result;
}

auto Orchestrator::RegisterLifecycleEventMetricForTarget(const ITarget *target) -> astl_status_code {
  if (!target || !_metric_manager) {
    return ASTL_STATUS_BAD_ARGUMENT;
  }
  // Already registered for this target — MetricManager will reject the duplicate metric id
  // gracefully, but we can skip work by checking the dedicated map.
  if (_metric_manager->GetLifecycleEventMetricOnTarget(target) != nullptr) {
    return ASTL_STATUS_SUCCESS;
  }

  // Use a target-scoped name to avoid conflicts when multiple targets are configured.
  const std::string                 metric_name = std::string{"astl_lifecycle_events."} + target->Name();
  EventMetricConfig::ValueToInfoMap event_values{
      {AstlValue{static_cast<uint64_t>(LifecycleEventType::PAUSE)},
       {std::string{kLifecyclePauseEventName}, "Collection paused on this target"}                                 },
      {AstlValue{static_cast<uint64_t>(LifecycleEventType::RESUME)},
       {std::string{kLifecycleResumeEventName}, "Collection resumed on this target"}                               },
      {AstlValue{static_cast<uint64_t>(LifecycleEventType::CROP_BEGIN)},
       {std::string{kLifecycleCropBeginEventName}, "Start boundary of a sample crop window applied to this target"}},
      {AstlValue{static_cast<uint64_t>(LifecycleEventType::CROP_END)},
       {std::string{kLifecycleCropEndEventName}, "End boundary of a sample crop window applied to this target"}    },
  };
  auto cfg = std::make_unique<EventMetricConfig>(metric_name, "ASTL lifecycle events (pause, resume, crop boundary)",
                                                 ASTL_UNITS_NONE, ASTL_VALUE_UINT64, ASTL_METRIC_IDENTIFIER_UNKNOWN,
                                                 CollectorType::ASTL_NATIVE, NullOperationBuilder{},
                                                 std::move(event_values), true);

  const auto status = _metric_manager->RegisterMetric(std::move(cfg), {target});
  if (status != ASTL_STATUS_SUCCESS) {
    ASTL_LOG_ERROR("Orchestrator: failed to register lifecycle-event metric for target '{}': {}", target->Name(),
                   astlStatusString(status));
    return status;
  }

  // MetricManager::RegisterMetric stores the explicitly marked event metric in its lifecycle map.
  ASTL_LOG_DEBUG("Orchestrator: registered lifecycle-event metric '{}' for target '{}'", metric_name, target->Name());
  return ASTL_STATUS_SUCCESS;
}

void Orchestrator::EnsureLifecycleEventMetricForTarget(const ITarget *target) {
  const auto status = RegisterLifecycleEventMetricForTarget(target);
  if (status != ASTL_STATUS_SUCCESS) {
    ASTL_LOG_WARNING(
        "Orchestrator: lifecycle-event metric registration failed for '{}' ({}); lifecycle events for this target "
        "will not be recorded.",
        target ? target->Name() : "<null>", astlStatusString(status));
  }
}

/**
 * @brief Check whether samples for a target and metric are already materialized in memory.
 */
auto Orchestrator::HasProcessedMetricSamples(const IMetric *metric, const ITarget *target) const -> bool {
  std::scoped_lock lock{_processed_samples_mtx};

  const auto target_it = _processed_samples.find(target);
  if (target_it == _processed_samples.end()) {
    return false;
  }
  return target_it->second.contains(metric);
}

auto Orchestrator::ProcessRawSampleCacheStream(const ITarget *target, std::istream &file_stream,
                                               std::span<const RawSampledData> trailing_samples) const
    -> astl_status_code {
  std::scoped_lock processing_lock{_metric_processing_mtx};

  // Rebuild processed samples from raw cache using a clean per-target metric state.
  // This avoids replaying into delta/rate metrics that still hold an old "previous sample".
  const auto reset_status = g_batch_visit_metric != nullptr
                                ? _metric_manager->ResetMetricOnTarget(target, g_batch_visit_metric)
                                : _metric_manager->ResetMetricsOnTarget(target);
  if (reset_status != ASTL_STATUS_SUCCESS) {
    return reset_status;
  }

  {
    std::scoped_lock lock{_processed_samples_mtx};
    if (g_batch_visit_metric == nullptr) {
      _processed_samples.erase(target);
    } else if (const auto target_it = _processed_samples.find(target); target_it != _processed_samples.end()) {
      target_it->second.erase(g_batch_visit_metric);
      if (target_it->second.empty()) {
        _processed_samples.erase(target_it);
      }
    }
  }

  const auto replay_status = ReplaySerializedRawBatches(*_metric_manager, target, file_stream, g_batch_visit_metric);
  if (replay_status != ASTL_STATUS_SUCCESS) {
    return replay_status;
  }

  if (!trailing_samples.empty()) {
    const auto trailing_status = ProcessRawBatch(
        *_metric_manager, target, std::vector<RawSampledData>{trailing_samples.begin(), trailing_samples.end()},
        g_batch_visit_metric);
    if (trailing_status != ASTL_STATUS_SUCCESS) {
      return trailing_status;
    }
  }

  // A single-metric replay must not summarize the entire inventory for every
  // statistics request. ResetMetricOnTarget has validated ownership of this
  // mutable metric, and the processing lock protects its state during replay.
  auto *replayed_metric = const_cast<IMetric *>(g_batch_visit_metric);  // NOLINT(cppcoreguidelines-pro-type-const-cast)
  if (auto summarize_status = replayed_metric ? replayed_metric->Summarize() : _metric_manager->SummarizeMetrics();
      summarize_status != ASTL_STATUS_SUCCESS) {
    return summarize_status;
  }

  return ASTL_STATUS_SUCCESS;
}

auto Orchestrator::ReplayRawSampleCacheForTarget(const ITarget *target) const -> astl_status_code {
  const fs::path file_path = _cache_dir / (GetStableTargetKey(*target) + kAstlFileExtension);

  if (!fs::exists(fs::path(_cache_dir))) {
    ASTL_LOG_DEBUG("No cache directory exists; skipping raw sample deserialization for target {}", target->Name());
    return ASTL_STATUS_SUCCESS;
  }

  if (!fs::exists(file_path)) {
    ASTL_LOG_INFO("No cached raw sample file exists for target {}; returning no samples", target->Name());
    return ASTL_STATUS_SUCCESS;
  }

  if (!fs::is_regular_file(file_path)) {
    ASTL_LOG_ERROR("Raw sample cache path {} is not a regular file", file_path.string());
    return ASTL_STATUS_INTERNAL_ERROR;
  }

  std::ifstream file_stream(file_path, std::ios::binary);
  if (!file_stream) {
    ASTL_LOG_ERROR("Failed to open {} for reading", file_path.string());
    return ASTL_STATUS_INTERNAL_ERROR;
  }

  const auto replay_status = ProcessRawSampleCacheStream(target, file_stream);
  if (replay_status != ASTL_STATUS_SUCCESS) {
    ASTL_LOG_ERROR("Failed to replay raw sample batches from {}: {}", file_path.string(),
                   astlStatusString(replay_status));
  }
  return replay_status;
}

auto Orchestrator::MaterializeProcessedMetricSamplesForMutation(const IMetric *metric, const ITarget *target) const
    -> astl_status_code {
  if (!metric || !target) {
    return ASTL_STATUS_BAD_ARGUMENT;
  }
  if (!_metric_manager) {
    return ASTL_STATUS_INTERNAL_ERROR;
  }

  // 1) Fast path
  if (HasProcessedMetricSamples(metric, target)) {
    return ASTL_STATUS_SUCCESS;
  }

  // 2) Rebuild from the raw-sample cache file if it exists.
  const auto replay_status = ReplayRawSampleCacheForTarget(target);
  if (replay_status != ASTL_STATUS_SUCCESS) {
    return replay_status;
  }

  // 3) Retry
  if (HasProcessedMetricSamples(metric, target)) {
    return ASTL_STATUS_SUCCESS;
  }

  ASTL_LOG_WARNING("No samples found while materializing metric {} on target {}", metric->Name(), target->Name());
  return ASTL_STATUS_SUCCESS;
}

auto Orchestrator::GetTargetCollectionState(const ITarget *target) const
    -> astl::compat::expected<TargetCollectionState, astl_status_code> {
  if (!target) {
    return astl::compat::unexpected(ASTL_STATUS_BAD_ARGUMENT);
  }
  // Verify target is part of current topology to avoid stale pointer queries after SetTargets.
  const auto &targets = _topology_manager->GetTargets();
  auto        index   = std::find_if(std::begin(targets), std::end(targets),
                                     [target](auto const &owned_target) { return owned_target.get() == target; });
  if (index == std::end(targets)) {
    return astl::compat::unexpected(ASTL_STATUS_INVALID_TARGET_HANDLE);
  }
  std::lock_guard state_lock(_collection_state_mutex);
  auto            state_iterator = _target_collection_states.find(target);
  if (state_iterator == _target_collection_states.end()) {
    return astl::compat::unexpected(ASTL_STATUS_INVALID_TARGET_HANDLE);
  }
  return state_iterator->second;
}

auto Orchestrator::GetAllTargetCollectionStates() const -> std::unordered_map<const ITarget *, TargetCollectionState> {
  std::lock_guard state_lock(_collection_state_mutex);
  return _target_collection_states;  // copy
}

auto Orchestrator::TargetCollectionStateToString(TargetCollectionState state) -> std::string_view {
  // magic_enum provides compile-time reflection for enum names without maintaining a manual mapping array.
  // This reduces maintenance risk when adding states and avoids switch/default boilerplate.
  auto state_name_view = magic_enum::enum_name(state);
  if (state_name_view.empty()) {
    return std::string_view{"UNKNOWN_STATE"};
  }
  return state_name_view;  // string_view to static storage provided by magic_enum
}

auto Orchestrator::SaveToFile(std::filesystem::path file_path) -> astl_status_code {
  const auto instance = GetInstance();
  if (!instance) {
    return instance.error();
  }
  const auto      &orchestrator = instance->get();
  std::scoped_lock lock{orchestrator->_cache_file_mtx};
  return ProtobufSerDes::SaveSession(*orchestrator->_topology_manager, *orchestrator->_metric_manager,
                                     orchestrator->_cache_dir, file_path);
}

auto Orchestrator::SaveStateToCacheDir() -> astl_status_code { return SaveToFile({}); }

auto Orchestrator::LoadFromFile(fs::path file_path, fs::path cache_dir_path) -> astl_status_code {
  auto status = mz::UnzipDirectory(file_path.string(), cache_dir_path.string());

  if (status != ASTL_STATUS_SUCCESS) {
    ASTL_LOG_ERROR("Failed to unzip ASTL file {}: {}", file_path.string(), astlStatusString(status));
    return status;
  }

  status = LoadStringPoolFromCacheDir(cache_dir_path);
  if (status != ASTL_STATUS_SUCCESS) {
    ASTL_LOG_ERROR("Failed to deserialize string pool from cache dir {}: {}", cache_dir_path.string(),
                   astlStatusString(status));
    return status;
  }

  return ASTL_STATUS_SUCCESS;
}

// ---------------------------------------------------------------------------
// Internal helpers for crop operations
// ---------------------------------------------------------------------------

namespace {

auto WindowEndPrecedesStart(uint64_t end_ts, uint64_t start_ts) noexcept -> bool {
  return end_ts != 0U && start_ts != 0U && end_ts < start_ts;
}

auto MaxWindowEnd(uint64_t lhs, uint64_t rhs) noexcept -> uint64_t {
  if (lhs == 0U || rhs == 0U) {
    return 0U;
  }
  return std::max(lhs, rhs);
}

auto ConsolidateCropWindows(std::span<const astl_crop_window_t> windows) -> std::vector<astl_crop_window_t> {
  if (windows.empty()) {
    return {};
  }

  std::vector<astl_crop_window_t> consolidated{windows.begin(), windows.end()};
  std::sort(consolidated.begin(), consolidated.end(), [](const auto &lhs, const auto &rhs) {
    if (lhs.start_ts == rhs.start_ts) {
      if (lhs.end_ts == 0U) {
        return false;
      }
      if (rhs.end_ts == 0U) {
        return true;
      }
      return lhs.end_ts < rhs.end_ts;
    }
    if (lhs.start_ts == 0U) {
      return true;
    }
    if (rhs.start_ts == 0U) {
      return false;
    }
    return lhs.start_ts < rhs.start_ts;
  });

  auto write_it = consolidated.begin();
  for (auto read_it = std::next(consolidated.begin()); read_it != consolidated.end(); ++read_it) {
    if (!WindowEndPrecedesStart(write_it->end_ts, read_it->start_ts)) {
      write_it->end_ts = MaxWindowEnd(write_it->end_ts, read_it->end_ts);
      continue;
    }

    ++write_it;
    if (write_it != read_it) {
      *write_it = *read_it;
    }
  }
  consolidated.erase(std::next(write_it), consolidated.end());
  return consolidated;
}

/// Returns true when @p ts_ns falls inside at least one of the @p windows.
auto IsTimestampWithinWindows(uint64_t ts_ns, std::span<const astl_crop_window_t> windows) noexcept -> bool {
  return std::any_of(windows.begin(), windows.end(), [ts_ns](const astl_crop_window_t &window) {
    const bool after_start = (window.start_ts == 0U || ts_ns >= window.start_ts);
    const bool before_end  = (window.end_ts == 0U || ts_ns <= window.end_ts);
    return after_start && before_end;
  });
}

/// Filter @p samples in-place, retaining only those within @p windows.
auto FilterProcessedSamples(std::vector<ProcessedSampledData> &samples, std::span<const astl_crop_window_t> windows)
    -> void {
  auto remove_it = std::remove_if(samples.begin(), samples.end(), [&](const ProcessedSampledData &sample) {
    const auto ts_ns = static_cast<uint64_t>(sample.timestamp.time_since_epoch().count());
    return !IsTimestampWithinWindows(ts_ns, windows);
  });
  samples.erase(remove_it, samples.end());
}

/// Filter @p raw_samples in-place using @p correlations to convert HW ticks to nanoseconds.
auto FilterRawSamples(std::vector<RawSampledData> &raw_samples, const ClockCorrelationMap &correlations,
                      std::span<const astl_crop_window_t> windows) -> void {
  auto remove_it = std::remove_if(raw_samples.begin(), raw_samples.end(), [&](const RawSampledData &sample) -> bool {
    uint64_t ts_ns = 0U;
    if (sample.IsPauseResumeMarker()) {
      // Pause/resume markers store CLOCK_MONOTONIC_RAW nanoseconds directly in raw_tick.
      ts_ns = sample.raw_tick;
    } else {
      const auto corr_it = correlations.find(sample.operation_id);
      if (corr_it == correlations.end()) {
        // No clock correlation available — conservatively keep the sample.
        return false;
      }
      ts_ns = static_cast<uint64_t>(
          NormalizeToCorrelatedRawTimestamp(sample.raw_tick, corr_it->second).time_since_epoch().count());
    }
    return !IsTimestampWithinWindows(ts_ns, windows);
  });
  raw_samples.erase(remove_it, raw_samples.end());
}

auto RemoveCacheFile(const fs::path &cache_file_path, const char *description) -> astl_status_code {
  std::error_code error_code;
  fs::remove(cache_file_path, error_code);
  if (error_code) {
    ASTL_LOG_ERROR("RemoveCacheFile: failed to remove {} {}: {}", description, cache_file_path.string(),
                   error_code.message());
    return ASTL_STATUS_INTERNAL_ERROR;
  }
  return ASTL_STATUS_SUCCESS;
}

auto WriteFilteredRawSampleBatch(std::ofstream &out_stream, const fs::path &temp_cache_file_path,
                                 const std::vector<RawSampledData> &raw_samples) -> astl_status_code {
  if (!out_stream.is_open()) {
    out_stream.open(temp_cache_file_path, std::ios::binary | std::ios::out);
    if (!out_stream) {
      ASTL_LOG_ERROR("WriteFilteredRawSampleBatch: failed to create filtered cache file {}",
                     temp_cache_file_path.string());
      return ASTL_STATUS_INTERNAL_ERROR;
    }
  }

  const auto write_status = ProtobufSerDes::Serialize(raw_samples, out_stream);
  if (write_status != ASTL_STATUS_SUCCESS) {
    ASTL_LOG_ERROR("WriteFilteredRawSampleBatch: failed to serialize filtered raw samples to {}: {}",
                   temp_cache_file_path.string(), astlStatusString(write_status));
  }
  return write_status;
}

auto WriteFilteredRawSampleBatches(std::istream &in_stream, const fs::path &temp_cache_file_path, const auto &filter)
    -> astl::compat::expected<bool, astl_status_code> {
  std::ofstream                        out_stream;
  bool                                 wrote_filtered_samples = false;
  ProtobufSerDes::RawSampleBatchReader reader{in_stream};

  while (true) {
    auto raw_samples_or_error = reader.ReadNext();
    if (!raw_samples_or_error) {
      return astl::compat::unexpected(raw_samples_or_error.error());
    }
    if (raw_samples_or_error->empty()) {
      if (in_stream.bad()) {
        return astl::compat::unexpected(ASTL_STATUS_FILE_ERROR);
      }
      if (wrote_filtered_samples) {
        out_stream.close();
        if (out_stream.fail()) {
          return astl::compat::unexpected(ASTL_STATUS_FILE_ERROR);
        }
      }
      return wrote_filtered_samples;
    }

    auto raw_samples = std::move(*raw_samples_or_error);
    filter(raw_samples);
    if (raw_samples.empty()) {
      continue;
    }

    const auto write_status = WriteFilteredRawSampleBatch(out_stream, temp_cache_file_path, raw_samples);
    if (write_status != ASTL_STATUS_SUCCESS) {
      return astl::compat::unexpected(write_status);
    }

    wrote_filtered_samples = true;
  }
}

auto ReplaceRawSampleCacheFile(const fs::path &cache_file_path, const fs::path &temp_cache_file_path)
    -> astl_status_code {
  const auto remove_status = RemoveCacheFile(cache_file_path, "raw sample cache file");
  if (remove_status != ASTL_STATUS_SUCCESS) {
    (void)RemoveCacheFile(temp_cache_file_path, "stale temp cache file");
    return remove_status;
  }

  std::error_code error_code;
  fs::rename(temp_cache_file_path, cache_file_path, error_code);
  if (error_code) {
    ASTL_LOG_ERROR("ReplaceRawSampleCacheFile: failed to replace raw sample cache file {}: {}",
                   cache_file_path.string(), error_code.message());
    (void)RemoveCacheFile(temp_cache_file_path, "stale temp cache file");
    return ASTL_STATUS_INTERNAL_ERROR;
  }

  return ASTL_STATUS_SUCCESS;
}

}  // namespace

namespace ProtobufSerDes {
namespace {
// Track actual output. For example, the first input to a delta metric produces no sample.
struct SampledInstances final : IProcessedSampleSink {
  SessionSelection selection;

  auto SinkProcessedSamples(const ITarget *target, const IMetric *metric, std::span<const ProcessedSampledData> samples)
      -> astl_status_code override {
    if (!samples.empty()) {
      selection.targets.insert(target);
      selection.metrics.insert(metric);
    }
    return ASTL_STATUS_SUCCESS;
  }
};

auto WriteMetadata(const fs::path &path, const auto &manager, const SessionSelection &selection) -> astl_status_code {
  std::ofstream stream(path, std::ios::binary);
  if (!stream) {
    return ASTL_STATUS_FILE_OPEN_FAILED;
  }
  const auto status = Serialize(manager, stream, &selection);
  stream.close();
  return stream.fail() ? ASTL_STATUS_FILE_ERROR : status;
}

// Reuse cached bytes on filesystems with hard links. Fall back to a copy elsewhere.
auto StageSessionFile(const fs::path &source, const fs::path &destination) -> bool {
  std::error_code error;
  fs::create_hard_link(source, destination, error);
  return !error || fs::copy_file(source, destination, error);
}

auto SaveTargetSamples(const ITarget *target, IMetricManager &replay,
                       const MetricManager::TargetOperationToMetricMap &routes_by_target,
                       const SessionSelection &selection, const fs::path &cache_dir, const fs::path &staging_dir)
    -> astl_status_code {
  if (target == nullptr) {
    return ASTL_STATUS_SUCCESS;
  }
  const auto      name = GetStableTargetKey(*target) + kAstlFileExtension;
  const auto      path = cache_dir / name;
  std::error_code error;
  const auto      file_status = fs::status(path, error);
  if (file_status.type() == fs::file_type::not_found) {
    return ASTL_STATUS_SUCCESS;
  }
  if (error || !fs::is_regular_file(file_status)) {
    ASTL_LOG_ERROR("SaveSession: invalid raw sample cache file {}", path.string());
    return ASTL_STATUS_FILE_ERROR;
  }
  std::ifstream stream(path, std::ios::binary);
  if (!stream) {
    return ASTL_STATUS_FILE_OPEN_FAILED;
  }
  if (const auto status = ReplaySerializedRawBatches(replay, target, stream); status != ASTL_STATUS_SUCCESS) {
    return status;
  }
  if (stream.bad()) {
    return ASTL_STATUS_FILE_ERROR;
  }
  if (staging_dir.empty() || !selection.targets.contains(target)) {
    return ASTL_STATUS_SUCCESS;
  }
  const auto &routes = routes_by_target.at(target);
  if (std::ranges::all_of(routes, [&](const auto &entry) { return selection.metrics.contains(entry.second); })) {
    return StageSessionFile(path, staging_dir / name) ? ASTL_STATUS_SUCCESS : ASTL_STATUS_FILE_ERROR;
  }

  // Keep all inputs of sampled metrics, including warm-up values and pause boundaries.
  stream.clear();
  stream.seekg(0);
  auto written = WriteFilteredRawSampleBatches(stream, staging_dir / name, [&](auto &batch) {
    std::erase_if(batch, [&](const auto &sample) {
      return !sample.IsPauseResumeMarker() && !selection.metrics.contains(routes.at(sample.operation_id));
    });
  });
  if (!written) {
    return written.error();
  }
  return *written ? ASTL_STATUS_SUCCESS : ASTL_STATUS_FILE_ERROR;
}

}  // namespace

auto SaveSession(const ITopologyManager &topology, const IMetricManager &metrics, const fs::path &cache_dir,
                 const fs::path &archive) -> astl_status_code {
  const auto *manager = dynamic_cast<const MetricManager *>(&metrics);
  if (!manager) {
    return ASTL_STATUS_BAD_ARGUMENT;
  }

  std::error_code error;
  fs::create_directories(cache_dir, error);
  if (error) {
    return ASTL_STATUS_FILE_ERROR;
  }

  // Build a private replay manager from just the configured instances. Processing the live
  // manager here would reset stateful metrics and deliver duplicate samples to its registered sinks.
  std::stringstream definitions;
  {
    std::lock_guard  lock(manager->_mutex);
    SessionSelection configured;
    for (const auto &[target, routes] : manager->_replay_operation_to_metric_map) {
      for (const auto &[id, metric] : routes) {
        configured.metrics.insert(metric);
      }
    }
    for (const auto &[target, metric] : manager->_target_to_lifecycle_event_metric) {
      configured.metrics.insert(metric);
    }
    if (const auto status = Serialize(*manager, definitions, &configured); status != ASTL_STATUS_SUCCESS) {
      return status;
    }
  }
  Logger::ScopedOutputSuppression suppress_output;
  SampledInstances                sampled;
  auto replay = Deserialize<std::unique_ptr<MetricManager>>(definitions, topology.GetTargets());
  if (!replay) {
    return replay.error();
  }
  if (const auto status = (*replay)->RegisterProcessedSampleSink(&sampled); status != ASTL_STATUS_SUCCESS) {
    return status;
  }

  // Stage only session files. The live cache can also contain uncollected samples or
  // unrelated metadata (including the global string pool) from a previous load.
  const auto staging_dir = archive.empty() ? fs::path{} : cache_dir / "session";
  if (!staging_dir.empty() && !fs::create_directory(staging_dir, error)) {
    return ASTL_STATUS_FILE_ERROR;
  }
  astl::compat::scope_exit cleanup([&] {
    if (!staging_dir.empty()) {
      fs::remove_all(staging_dir, error);
    }
  });

  for (const auto &target : topology.GetTargets()) {
    const auto status = SaveTargetSamples(target.get(), **replay, (*replay)->_target_to_operation_to_metric_map,
                                          sampled.selection, cache_dir, staging_dir);
    if (status != ASTL_STATUS_SUCCESS) {
      return status;
    }
  }

  if (const auto status = WriteMetadata(cache_dir / kTopologyManagerFileName, topology, sampled.selection);
      status != ASTL_STATUS_SUCCESS) {
    return status;
  }
  if (const auto status = WriteMetadata(cache_dir / kMetricManagerFileName, **replay, sampled.selection);
      status != ASTL_STATUS_SUCCESS) {
    return status;
  }
  if (const auto status = SavePlatformInfoToCacheDir(cache_dir); status != ASTL_STATUS_SUCCESS || archive.empty()) {
    return status;
  }
  for (const auto *name : {kTopologyManagerFileName, kMetricManagerFileName, kPlatformInfoFileName}) {
    if (!StageSessionFile(cache_dir / name, staging_dir / name)) {
      return ASTL_STATUS_FILE_ERROR;
    }
  }
  return mz::ZipDirectory(staging_dir, archive);
}
}  // namespace ProtobufSerDes

auto Orchestrator::EnsureProcessedSamplesLoadedForTarget(const ITarget *target) -> void {
  auto metric_handles_result = _metric_manager->GetAvailableMetrics(target);
  if (metric_handles_result) {
    for (const auto *const handle : *metric_handles_result) {
      auto metric_result = _metric_manager->GetMetricOnTarget(handle, target);
      if (metric_result) {
        (void)MaterializeProcessedMetricSamplesForMutation(*metric_result, target);
      }
    }
  }

  auto counter_handles_result = _metric_manager->GetAvailableCounters(target);
  if (counter_handles_result) {
    for (const auto *const handle : *counter_handles_result) {
      auto counter_result = _metric_manager->GetCounterOnTarget(handle, target);
      if (counter_result) {
        (void)MaterializeProcessedMetricSamplesForMutation(*counter_result, target);
      }
    }
  }
}

auto Orchestrator::FilterProcessedSamplesOnTarget(const ITarget *target, std::span<const astl_crop_window_t> windows)
    -> void {
  std::lock_guard lock{_processed_samples_mtx};
  auto            target_it = _processed_samples.find(target);
  if (target_it == _processed_samples.end()) {
    return;
  }

  for (auto &metric_samples : target_it->second) {
    FilterProcessedSamples(metric_samples.second, windows);
  }
}

auto Orchestrator::FilterRawSamplesOnTarget(const ITarget *target, const ClockCorrelationMap &correlations,
                                            std::span<const astl_crop_window_t> windows) -> void {
  std::lock_guard raw_lock{_raw_samples_mtx};
  auto            raw_it = _raw_samples.find(target);
  if (raw_it != _raw_samples.end() && !raw_it->second.empty()) {
    FilterRawSamples(raw_it->second, correlations, windows);
  }
}

auto Orchestrator::FilterRawSampleCacheFile(const ITarget *target, const ClockCorrelationMap &correlations,
                                            std::span<const astl_crop_window_t> windows) -> astl_status_code {
  const auto cache_file_path = _cache_dir / (GetStableTargetKey(*target) + kAstlFileExtension);
  if (!fs::exists(cache_file_path)) {
    return ASTL_STATUS_SUCCESS;
  }

  std::ifstream in_stream(cache_file_path, std::ios::binary);
  if (!in_stream) {
    ASTL_LOG_ERROR("FilterRawSampleCacheFile: failed to open raw sample cache file {}", cache_file_path.string());
    return ASTL_STATUS_INTERNAL_ERROR;
  }

  auto temp_cache_file_path = cache_file_path;
  temp_cache_file_path += ".tmp";

  const auto remove_status = RemoveCacheFile(temp_cache_file_path, "stale temp cache file");
  if (remove_status != ASTL_STATUS_SUCCESS) {
    return remove_status;
  }

  auto wrote_filtered_samples = WriteFilteredRawSampleBatches(
      in_stream, temp_cache_file_path, [&](auto &samples) { FilterRawSamples(samples, correlations, windows); });
  in_stream.close();
  if (!wrote_filtered_samples) {
    ASTL_LOG_ERROR("FilterRawSampleCacheFile: failed to filter raw sample cache file {}: {}", cache_file_path.string(),
                   astlStatusString(wrote_filtered_samples.error()));
    (void)RemoveCacheFile(temp_cache_file_path, "stale temp cache file");
    return wrote_filtered_samples.error();
  }

  if (!*wrote_filtered_samples) {
    return RemoveCacheFile(cache_file_path, "raw sample cache file");
  }

  return ReplaceRawSampleCacheFile(cache_file_path, temp_cache_file_path);
}

auto Orchestrator::CropSamplesOnTarget(const ITarget *target, std::span<const astl_crop_window_t> windows)
    -> astl_status_code {
  if (!target) {
    return ASTL_STATUS_BAD_ARGUMENT;
  }
  if (!_metric_manager) {
    return ASTL_STATUS_INTERNAL_ERROR;
  }

  const auto consolidated_windows = ConsolidateCropWindows(windows);
  windows                         = std::span<const astl_crop_window_t>{consolidated_windows};

  // Reject crop while collection is STARTED or PAUSED on this target.
  {
    auto state_result = GetTargetCollectionState(target);
    if (!state_result) {
      return state_result.error();
    }
    if (*state_result == TargetCollectionState::STARTED || *state_result == TargetCollectionState::PAUSED) {
      return ASTL_STATUS_COLLECTION_NOT_STOPPED;
    }
  }

  // Step 1: Ensure processed samples for all metrics on this target are populated in memory.
  // Materialization triggers lazy rebuild from disk when samples are not yet loaded.
  // Must be called without _processed_samples_mtx held.
  EnsureProcessedSamplesLoadedForTarget(target);

  // Step 2: Filter in-memory processed samples for all metrics on this target.
  FilterProcessedSamplesOnTarget(target, windows);

  // Obtain clock correlations once; used for both in-memory and on-disk raw sample filtering.
  const ClockCorrelationMap correlations = _metric_manager->GetClockCorrelations();

  // Step 3: Filter in-memory raw samples for this target (non-empty only before StopCollection is called,
  // but handled defensively here).
  FilterRawSamplesOnTarget(target, correlations, windows);

  // Step 4: Filter the on-disk raw sample cache file.
  const auto cache_filter_status = FilterRawSampleCacheFile(target, correlations, windows);
  if (cache_filter_status != ASTL_STATUS_SUCCESS) {
    return cache_filter_status;
  }

  // Step 5: Inject CROP_BEGIN / CROP_END lifecycle events for each window boundary.
  // Injected after filtering so the crop events themselves are never cropped out.
  // Ensure the lifecycle-event metric exists before recording any crop boundary events.
  EnsureLifecycleEventMetricForTarget(target);
  for (const auto &window : consolidated_windows) {
    if (window.start_ts != 0U) {
      const ProcessedSampleTimestamp begin_ts{
          std::chrono::duration<int64_t, std::nano>{static_cast<int64_t>(window.start_ts)}};
      const auto inject_status = _metric_manager->InjectLifecycleEvent(
          target, static_cast<uint64_t>(LifecycleEventType::CROP_BEGIN), begin_ts);
      if (inject_status != ASTL_STATUS_SUCCESS) {
        ASTL_LOG_WARNING("CropSamplesOnTarget: failed to inject crop-begin event for '{}' ({})", target->Name(),
                         astlStatusString(inject_status));
      }
    }
    if (window.end_ts != 0U) {
      const ProcessedSampleTimestamp end_ts{
          std::chrono::duration<int64_t, std::nano>{static_cast<int64_t>(window.end_ts)}};
      const auto inject_status =
          _metric_manager->InjectLifecycleEvent(target, static_cast<uint64_t>(LifecycleEventType::CROP_END), end_ts);
      if (inject_status != ASTL_STATUS_SUCCESS) {
        ASTL_LOG_WARNING("CropSamplesOnTarget: failed to inject crop-end event for '{}' ({})", target->Name(),
                         astlStatusString(inject_status));
      }
    }
  }
  {
    std::scoped_lock cache_lock{_cache_file_mtx};
    InvalidateRecentProcessedMetricSamples();
  }
  return ASTL_STATUS_SUCCESS;
}

}  // namespace astl
