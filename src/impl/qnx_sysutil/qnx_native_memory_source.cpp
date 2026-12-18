// SPDX-FileCopyrightText: Copyright 2026 Arm Limited and/or its affiliates <open-source-office@arm.com>
//
// SPDX-License-Identifier: Apache-2.0

#include "qnx_sysutil/qnx_memory_source.hpp"

#ifdef ASTL_INCLUDE_QNX_SYSUTIL
#  include <sys/memmsg.h>
#  include <sys/neutrino.h>

#  include <cerrno>
#  include <cstring>

#  include "astl_logger.hpp"

namespace astl {
auto ReadQnxMemorySnapshot() -> astl::compat::expected<QnxMemorySnapshot, astl_status_code> {
  // QNX support article 000002150: NOFD queries system RAM without opening a typed memory object.
  mem_info_t message{};
  message.i.type = _MEM_INFO;
  message.i.fd   = NOFD;
  if (MsgSend(MEMMGR_COID, &message.i, sizeof(message.i), &message.o, sizeof(message.o)) != 0) {
    const auto error = errno;
    ASTL_LOG_ERROR("QNX system utilization: memory query failed: errno {} ({})", error, std::strerror(error));
    return astl::compat::unexpected(ASTL_STATUS_INTERNAL_ERROR);
  }
  const auto& info = message.o.info;
  return QnxMemorySnapshot{info.__posix_tmi_total, info.posix_tmi_length};
}
}  // namespace astl
#endif  // ASTL_INCLUDE_QNX_SYSUTIL
