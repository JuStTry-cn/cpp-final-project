#pragma once
#include "agenttrace/models.hpp"
#include <cstddef>
#include <cstdint>
#include <string>
#include <stdexcept>
#include <vector>
namespace agenttrace {
class Store;
class NeedsScopeError : public std::invalid_argument {
public: NeedsScopeError() : std::invalid_argument("NEEDS_SCOPE: select a project, source or session") {}
};
struct SearchQuery {
    std::string text, project_id, source, session_id;
    std::size_t limit = 100, offset = 0;
    // Single Chinese codepoint queries require at least one explicit scope.
    bool include_tools = true;
    std::string agent_name{};
};
struct SearchHit {
    RecordId turn_id, session_id, project_id;
    std::string source, branch, snippet, matched_field;
    std::uint64_t ordinal = 0;
    std::string timestamp;  // as written by the agent
    std::int64_t time = 0;  // the same in milliseconds since 1970, 0 if unknown
};
// Newest first, undated hits last; hits of the same time keep the order of the conversation.
bool newer_hit(const SearchHit& a, const SearchHit& b);
std::string centered_snippet(std::string_view text, std::string_view query, std::size_t max_bytes = 600);
std::string normalize_search_text(std::string_view text);
std::vector<std::string> tokenize(std::string_view text);
std::vector<SearchHit> search(const Store& store, const SearchQuery& query);
}

