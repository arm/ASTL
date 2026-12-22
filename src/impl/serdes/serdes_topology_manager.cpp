// SPDX-FileCopyrightText: Copyright 2026 Arm Limited and/or its affiliates <open-source-office@arm.com>
//
// SPDX-License-Identifier: Apache-2.0

#include "astl_cxx_compat.hpp"
#include "scmi/scmi_target.hpp"
#include "serdes/protobuf_serdes.hpp"
#include "serdes/targets.pb.h"  // AUTO-GENERATED FILE. Re-render using cmake proto_gen target.
#include "topology/topology_manager.hpp"

namespace astl::ProtobufSerDes {

static auto SerializeTarget(const ITarget& target, astl::protobuf::Target* proto_target) -> astl_status_code {
  astl_target_props_t props{};
  if (auto status = target.GetProperties(&props); status != ASTL_STATUS_SUCCESS) {
    ASTL_LOG_ERROR("Failed to get target properties for target {}", target.Name());
    return status;
  }

  proto_target->set_name(target.Name());
  if (props.description != nullptr) {
    proto_target->set_description(props.description);
  }
  proto_target->set_collector_type(target.GetCollectorType() == CollectorType::UNKNOWN
                                       ? astl::protobuf::COLLECTOR_TYPE_UNKNOWN
                                       : static_cast<astl::protobuf::CollectorType>(target.GetCollectorType()));

  // Parent currently unused -> skip _parent_handle
  if (props.id != nullptr) {
    proto_target->set_id(props.id);
  }
  if (target.GetCollectorType() == CollectorType::SCMI) {
    const auto collector_target_path = target.CollectorTargetPath();
    if (!collector_target_path.has_value() || collector_target_path->empty()) {
      ASTL_LOG_ERROR("SerializeTarget: SCMI target '{}' is missing scmi_sysfs_subdirectory metadata", target.Name());
      return ASTL_STATUS_INVALID_VALUE_TYPE;
    }
    proto_target->set_scmi_sysfs_subdirectory(std::string{*collector_target_path});
  }

  return ASTL_STATUS_SUCCESS;
}

auto Serialize(const ITopologyManager& topology_manager, std::ostream& output_stream, const SessionSelection* selection)
    -> astl_status_code {
  const auto& targets = topology_manager.GetTargets();
  if (targets.size() > static_cast<size_t>(std::numeric_limits<int>::max())) {
    ASTL_LOG_ERROR("Too many targets to serialize: {}", targets.size());
    return ASTL_STATUS_INTERNAL_ERROR;
  }

  astl::protobuf::TargetList proto_list;
  proto_list.mutable_targets()->Reserve(static_cast<int>(targets.size()));

  for (const auto& target_uptr : targets) {
    if (!target_uptr || (selection != nullptr && !selection->targets.contains(target_uptr.get()))) {
      continue;
    }
    auto* proto_target = proto_list.add_targets();
    if (auto status = SerializeTarget(*target_uptr, proto_target); status != ASTL_STATUS_SUCCESS) {
      ASTL_LOG_ERROR("Failed to serialize target {}", target_uptr->Name());
      return status;
    }
  }

  if (!proto_list.SerializeToOstream(&output_stream)) {
    ASTL_LOG_ERROR("Failed to serialize TargetList to output stream");
    return ASTL_STATUS_INTERNAL_ERROR;
  }

  return ASTL_STATUS_SUCCESS;
}

template <>
auto Deserialize<std::unique_ptr<ITopologyManager>>(std::istream& input_stream)
    -> astl::compat::expected<std::unique_ptr<ITopologyManager>, astl_status_code> {
  astl::protobuf::TargetList proto_list;
  if (!proto_list.ParseFromIstream(&input_stream)) {
    ASTL_LOG_ERROR("Failed to parse TargetList from input stream");
    return astl::compat::unexpected(ASTL_STATUS_INTERNAL_ERROR);
  }

  std::vector<std::unique_ptr<ITarget>> targets;
  targets.reserve(static_cast<size_t>(proto_list.targets_size()));

  for (const auto& proto_target : proto_list.targets()) {
    const std::string& name = proto_target.name();
    if (name.empty()) {
      ASTL_LOG_ERROR("Target with empty name found in protobuf TargetList");
      return astl::compat::unexpected(ASTL_STATUS_INVALID_VALUE_TYPE);
    }
    const std::string& description = proto_target.description();
    const auto         collector   = proto_target.collector_type() == astl::protobuf::COLLECTOR_TYPE_UNKNOWN
                                         ? CollectorType::UNKNOWN
                                         : static_cast<CollectorType>(proto_target.collector_type());

    astl::compat::optional<std::string> id{astl::compat::nullopt};
    if (!proto_target.id().empty()) {
      id = proto_target.id();
    }

    std::unique_ptr<ITarget> target;
    if (collector == CollectorType::SCMI) {
      if (!proto_target.has_scmi_sysfs_subdirectory() || proto_target.scmi_sysfs_subdirectory().empty()) {
        ASTL_LOG_ERROR("Deserialize<ITopologyManager>: SCMI target '{}' is missing scmi_sysfs_subdirectory metadata",
                       name);
        return astl::compat::unexpected(ASTL_STATUS_INVALID_VALUE_TYPE);
      }
      target = std::make_unique<ScmiTarget>(name, description, proto_target.scmi_sysfs_subdirectory(), nullptr, id);
    } else {
      target =
          std::make_unique<Target>(name, description, collector, nullptr,
                                   astl::TargetMetadata{.uuid = id, .collector_target_path = astl::compat::nullopt});
    }

    targets.push_back(std::move(target));
  }

  auto topology_manager = std::make_unique<TopologyManager>(std::move(targets));
  return topology_manager;
}

}  // namespace astl::ProtobufSerDes
