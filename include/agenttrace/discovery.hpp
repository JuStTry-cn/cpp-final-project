#pragma once
#include "agenttrace/scan_control.hpp"
#include <filesystem>
#include "agenttrace/models.hpp"
#include <string>
#include <vector>

namespace agenttrace {
struct AgentDirectory {
    std::filesystem::path path;
    std::string name, adapter_kind;
};
// Metadata only. These functions do not read conversations or confer access.
// Only a known profile directory itself may be a local junction. Its parents,
// resolved target and every suffix component must independently pass no-links.
std::filesystem::path resolve_profile_directory(const std::filesystem::path& profile);
// Workspace-only: map a local fixed-drive junction in a directory path.
// Callers must validate the suffix and enforce authorization on the result.
std::filesystem::path resolve_workspace_directory(const std::filesystem::path& directory);
std::vector<AgentDirectory> discover_local_agents(const std::filesystem::path& container,
                                                  std::vector<Diagnostic>* diagnostics = nullptr,
                                                  const std::atomic<bool>* stop_flag = nullptr,
                                                  const ScanProgress& progress = {});
bool is_zstd_jsonl(const std::filesystem::path& path);
bool is_orca_sessions(const std::filesystem::path& path);
const char* agent_only_child(const std::filesystem::path& directory);
bool skip_agent_runtime_path(const std::filesystem::path&);
bool skip_agent_directory(const std::filesystem::path& path);
}
