#pragma once
#include "provisioner.h"

namespace plugindb {
// Pure installation-gate compiler. No admin identity, TLS or filesystem needed.
ProvisionPlan buildSqlitePlan(const ProvisionConfig&);
// POSIX/Linux secure publication; HAVE_SQLITE3 is required for execution.
// Creates an UNENCRYPTED SQLite database (SQLCipher is a separate phase).
// Caller must serialize administration and deny runtime reads/writes/DDL of
// __plugindb_host_metadata (including indirect access through triggers/views).
// This module does not install a runtime authorizer or change service dispatch.
ProvisionResult provisionSqlite(const ProvisionConfig&);
} // namespace plugindb
