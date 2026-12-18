// SPDX-FileCopyrightText: Copyright 2026 Arm Limited and/or its affiliates <open-source-office@arm.com>
//
// SPDX-License-Identifier: Apache-2.0

#ifdef __QNX__
#  include <sys/syspage.h>
#  include <sys/utsname.h>
#  include <unistd.h>

#  include <algorithm>
#  include <cstdint>
#  include <format>
#  include <set>
#  include <string>
#  include <string_view>

#  include "common/qnx_memory_source.hpp"
#  include "common/system_info.hpp"

namespace astl {
namespace {
auto ConfigString(int key) -> std::string {
  std::string result(confstr(key, nullptr, 0), '\0');
  if (result.empty()) {
    return {};
  }
  const auto length = confstr(key, result.data(), result.size());
  // The configured value can change between calls. Never publish a truncated string.
  if (length == 0 || length > result.size()) {
    return {};
  }
  result.resize(length - 1);
  return result;
}

auto SectionCount(const syspage_array_info& section, size_t minimum_size) -> size_t {
  if (section.element_size < minimum_size || section.entry_off + section.entry_size > _syspage_ptr->total_size) {
    return 0;
  }
  return section.entry_size / section.element_size;
}

auto SystemString(size_t offset) -> std::string_view {
  const auto& strings = _syspage_ptr->strings;
  if (offset >= strings.entry_size || strings.entry_off + strings.entry_size > _syspage_ptr->total_size) {
    return {};
  }
  const std::string_view table{SYSPAGE_ENTRY(strings)->data, strings.entry_size};
  const auto             tail   = table.substr(offset);
  const auto             length = tail.find('\0');
  return length == std::string_view::npos ? std::string_view{} : tail.substr(0, length);
}

void ReadProcessors(PlatformInfoData& info) {
  info.core_count  = _syspage_ptr->num_cpu;
  const auto count = std::min<size_t>(info.core_count, SectionCount(_syspage_ptr->cpuinfo, sizeof(cpuinfo_entry)));
  std::set<std::string_view> names;
  uint64_t                   flags = UINT64_MAX;
  for (size_t i = 0; i < count; ++i) {
    const auto* cpu  = SYSPAGE_ARRAY_IDX(cpuinfo, i);
    const auto  name = SystemString(cpu->name);
    if (!name.empty() && names.insert(name).second) {
      if (!info.cpu_type.empty()) {
        info.cpu_type += ", ";
      }
      info.cpu_type += name;
    }
    flags &= cpu->flags;
  }
  // Report only features present on every configured CPU.
  if (count == 0 || count != info.core_count) {
    return;
  }
  const auto add_feature = [&](uint64_t mask, std::string_view name) {
    if ((flags & mask) != 0) {
      if (!info.cpu_features.empty()) {
        info.cpu_features += ' ';
      }
      info.cpu_features += name;
    }
  };
  add_feature(CPU_FLAG_FPU, "fpu");
  add_feature(CPU_FLAG_MMU, "mmu");
#  ifdef __aarch64__
  add_feature(AARCH64_CPU_FLAG_SIMD, "asimd");
  add_feature(AARCH64_CPU_FLAG_LSE, "atomics");
  add_feature(AARCH64_CPU_FLAG_AES, "aes");
  add_feature(AARCH64_CPU_FLAG_PMULL, "pmull");
  add_feature(AARCH64_CPU_FLAG_SHA1, "sha1");
  add_feature(AARCH64_CPU_FLAG_SHA256, "sha2");
  add_feature(AARCH64_CPU_FLAG_SVE, "sve");
#  endif
}

void ReadCaches(PlatformInfoData& info) {
  // Cache table indices are not levels. Do not multiply shared descriptors by the CPU count.
  const auto            count = SectionCount(_syspage_ptr->cacheattr, sizeof(cacheattr_entry));
  std::set<uint32_t>    line_sizes;
  std::set<std::string> descriptions;
  for (size_t i = 0; i < count; ++i) {
    const auto* cache       = SYSPAGE_ARRAY_IDX(cacheattr, i);
    const bool  data        = (cache->flags & CACHE_FLAG_DATA) != 0;
    const bool  instruction = (cache->flags & CACHE_FLAG_INSTR) != 0;
    if (cache->line_size == 0 || (!data && !instruction)) {
      continue;
    }
    if (data) {
      line_sizes.insert(cache->line_size);
    }
    if (cache->num_lines != 0) {
      const auto  bytes = static_cast<uint64_t>(cache->line_size) * cache->num_lines;
      const auto* kind  = data ? "Data" : "Instruction";
      if (data && instruction) {
        kind = "Unified";
      }
      descriptions.insert(std::format("{} {} bytes", kind, bytes));
    }
  }
  if (line_sizes.size() == 1) {
    info.cache_line_size_bytes = *line_sizes.begin();
  }
  for (const auto& description : descriptions) {
    if (!info.cache_info.empty()) {
      info.cache_info += ", ";
    }
    info.cache_info += description;
  }
}
}  // namespace

auto CaptureQnxPlatformInfo() -> PlatformInfoData {
  PlatformInfoData info{};
  struct utsname   uts{};
  if (uname(&uts) == 0) {
    info.os_name        = uts.sysname;
    info.kernel_name    = uts.sysname;
    info.kernel_release = uts.release;
    info.kernel_version = uts.version;
    info.hostname       = uts.nodename;
    // On QNX the machine identifies the board, not the instruction set.
    info.soc_name = uts.machine;
  }
  info.architecture = ConfigString(_CS_ARCHITECTURE);
  info.vendor_id    = ConfigString(_CS_HW_PROVIDER);
  ReadProcessors(info);
  ReadCaches(info);
  const auto count = SectionCount(_syspage_ptr->asinfo, sizeof(asinfo_entry));
  for (size_t i = 0; i < count; ++i) {
    if (SystemString(SYSPAGE_ARRAY_IDX(asinfo, i)->name) == "fdt") {
      info.boot_info = "device-tree";
      break;
    }
  }
  const auto memory = ReadQnxMemorySnapshot();
  if (memory && memory->IsValid()) {
    info.memory_total_bytes = memory->total;
  }
  return info;
}
}  // namespace astl
#endif  // __QNX__
