#pragma once
#include "agenttrace/models.hpp"
#include <filesystem>
namespace agenttrace {
FileRecord describe_file(std::string_view original_path, const std::filesystem::path& base = {});
void refresh_existence(FileRecord& file, const std::vector<std::filesystem::path>& authorized_roots = {});
void build_turns_and_evidence(ImportBatch& batch, std::size_t max_tool_index_bytes = 64 * 1024);
}

