#pragma once
#include "agenttrace/scan_control.hpp"
#include "agenttrace/models.hpp"
#include <filesystem>
namespace agenttrace {
FileRecord describe_file(std::string_view original_path, const std::filesystem::path& base = {});
// Workspace grants permit verified local junction aliases; sources never do.
void refresh_existence(FileRecord& file, const std::vector<std::filesystem::path>& workspace_roots = {},
                       const std::vector<std::filesystem::path>& source_roots = {}, bool known_directory_alias = false);
void build_turns_and_evidence(ImportBatch& batch, std::size_t max_tool_index_bytes = 64 * 1024,
                              const std::atomic<bool>* stop_flag = nullptr);
}

