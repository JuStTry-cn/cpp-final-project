#pragma once
#include "agenttrace/models.hpp"
#include <cstddef>
#include <string>
#include <vector>
namespace agenttrace {
class Store;
struct ExportPreview { std::string markdown; std::size_t redactions = 0; std::string snapshot_sha256; std::uint64_t turn_ordinal=0; };
using RedactionPreview = ExportPreview;
struct ExportOptions { std::string session_id; std::vector<std::uint64_t> turns; std::string turn_id{}; };
std::string redact(std::string_view input, std::size_t* replacements = nullptr);
void save_export(const ExportPreview& preview, const std::string& target_path, const ProtectedRoots& roots);
RedactionPreview export_markdown(const Store& store, const ExportOptions& options);
}

