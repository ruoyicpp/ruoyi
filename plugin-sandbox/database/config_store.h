#pragma once
#include <string>
namespace plugindb {
// Read/write only a host-selected file, never a request-supplied path. POSIX.
// Writes atomically replace an existing host-owned private config; no file creation.
bool readPrivateConfig(const std::string& path, std::string& json, std::string& error);
bool replacePrivateConfig(const std::string& path, const std::string& json, std::string& error);
}
