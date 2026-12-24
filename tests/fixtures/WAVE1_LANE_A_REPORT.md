# Wave 1 — Lane A delivery report

Date: 2026-12-24 (Asia/Shanghai). Workspace: /root/C++course/final_project in LHM-Ubuntu2204.

## Scope and source ownership

Implemented only Lane A source files and CMake additions for those sources/tests. No edits were made to apps/gui, src/rules, include/agenttrace/rules.hpp, the toolchains, or other workers' code. Existing core.hpp/database.hpp/paths.hpp and their implementations remain compatible. No commits, installers, publishing, or user conversation imports were performed.

The exact optional school_fixtures_seed.json path supplied in the task did not exist when read. All delivered fixture conversations, paths and fake keys were independently invented. No actual private conversation directory was enumerated, read, or written.

## Implemented behavior

- Registered read-only adapters: desktop_session, cline_task, copilot_export and cli_jsonl. import_source also accepts desktop/cline/cli aliases. Discovery is constrained to the explicit root. Directory discovery treats a desktop session as one source. Copilot session records carry imported=true and the export file's path, without claiming a native storage location.
- Desktop inventory includes transcript and process/artifact files in logical byte totals. File identity deduplicates hard links. Inventory alone supplies no successful-write evidence. Inventory additions/removals refresh even when transcript bytes do not change.
- Cline supports Anthropic content/tool_use/tool_result blocks and legacy XML tool calls/results. Tool result messages do not create user turns. Empty real inputs with image-only content still create turns. Known Codex event_msg/response_item duplicate user messages share one turn.
- JSONL uses a configurable fixed block buffer (default 64 KiB, capped at 1 MiB), a 4 MiB default record cap, explicit malformed/oversized-record diagnostics, and no commit of an unfinished trailing line. Oversized lines are consumed without retaining their full body. Records skipped after a newline advance the committed boundary.
- Checkpoints contain file identity, committed byte offset, and a SHA-256 fingerprint of the beginning and preceding boundary window (up to 4096 bytes each). Truncation, replacement, or changed checked boundaries trigger source rebuild. A transaction compares its expected checkpoint before writing, rejecting stale parallel readers. Index/evidence/checkpoint writes commit together under BEGIN IMMEDIATE.
- SQLite persistent indexes use WAL, foreign_keys=ON, prepared bound values, and a reverse index on postings(turn_id,term). Rebuilds retain stable user tags. Unchanged turns retain their postings during incremental ingestion.
- Tokenization validates UTF-8 scalar values, normalizes fullwidth ASCII/space, lowercases ASCII English words, and emits overlapping CJK bigrams. 显存泄漏 yields 显存 / 存泄 / 泄漏. Queries intersect shortest posting lists first, then verify normalized original text in one field (user/assistant/tool). A single Chinese character requires a project/source/session scope and uses substring verification.
- Evidence pairs only a unique, ordered call/return with matching session, branch and call_id; incompatible named tools do not pair. Supported file operations yield WriteSucceeded, WriteFailed, Read, Mentioned or UnknownResult. Missing/ambiguous/unconfirmed results stay unknown. Final assistant mentions add CandidateDeliverable plus a reason, with state Mentioned. Disk existence is queried independently; unsupported foreign path domains and UNC are reported as unknown rather than probed.
- Markdown export always masks sk-* tokens, Bearer credentials and common api_key/access_token/secret_key variants, including JSON quoting and uppercase environment keys. Linear pattern scanning avoids MinGW recursive-regex stack overflow on long text. All event text, arguments and provenance pass through redaction. Markdown identifies Agent, session, native ID, branch, turn, source path, committed record byte offset, JSON pointer, call ID and status.
- CLI commands implemented: --version, --help, self-check, scan, import, search, trace, locate, tag, export and bench. --preview writes no Markdown file. Output paths resolving to the index/WAL/SHM, source file, or a read-only desktop session directory are refused. No-db defaults use AGENTTRACE_DATA_DIR, otherwise LOCALAPPDATA/AgentTrace on Windows or XDG_DATA_HOME/agenttrace / ~/.local/share/agenttrace on Linux.
- bench generates only synthetic input and requires an empty index. It measures cold indexing, an approximately 1% byte append, 40 alternating 显存/矩阵 queries with P95, and process peak RSS/working set.

## All added public header APIs

Signatures below omit parameter names only where their meaning is already explicit. The headers are the definitive contracts; no SQLite or JSON types appear in them.

### models.hpp

RecordId is std::string. Public model/value types:
SourceRecord, ProjectRecord, SessionRecord, TurnRecord, EventRecord, FileRecord, FileEvidence, UserTag, Diagnostic, StreamCheckpoint, ImportBatch and ImportReport.

SessionRecord includes id/source_id/project_id, native_id, branch, title, agent, source_path, imported and logical_bytes.
TurnRecord includes id/session_id, branch, ordinal, user_text, assistant_text, tool_text and timestamp.
EventRecord includes id/session_id/turn_id, branch, role, timestamp, call_id, tool_name, status, text, arguments, source_path, json_pointer, source_offset and indexable.
FileRecord includes key, PathDomain, original_path, normalized_path, exists_now, existence_known and logical_bytes.
FileEvidence includes id/file_key/session_id/turn_id/event_id, branch/call_id, state, candidate_deliverable, reason and source provenance.
ImportBatch carries normalized vectors, diagnostics, checkpoint, optional expected_checkpoint, incremental and unchanged.

~~~cpp
enum class EvidenceState {
    WriteSucceeded, WriteFailed, Read, Mentioned, UnknownResult
};
const char* to_string(EvidenceState) noexcept;
EvidenceState evidence_state(std::string_view name);
std::string stable_id(std::string_view domain, std::string_view value);
~~~

### sources.hpp

~~~cpp
struct ReadOptions {
    std::filesystem::path authorized_root;
    bool allow_unc = false;
    std::size_t block_bytes = 64 * 1024;
    std::size_t max_record_bytes = 4 * 1024 * 1024;
    std::size_t max_tool_index_bytes = 64 * 1024;
    std::optional<StreamCheckpoint> checkpoint;
    std::vector<SessionRecord> prior_sessions;
};
class ISourceAdapter {
public:
    virtual ~ISourceAdapter() = default;
    virtual std::string kind() const = 0;
    virtual bool accepts(const std::filesystem::path&) const = 0;
    virtual ImportBatch read(const std::filesystem::path&,
                             const ReadOptions& = {}) const = 0;
};
class AdapterRegistry final {
public:
    static AdapterRegistry& instance();
    void add(std::unique_ptr<ISourceAdapter>);
    const ISourceAdapter& get(std::string_view kind) const;
    const ISourceAdapter& detect(const std::filesystem::path&) const;
    std::vector<std::string> kinds() const;
};
struct SourceLocation { std::filesystem::path path; std::string kind; };
std::vector<SourceLocation> discover_sources(
    const std::filesystem::path& root, const ReadOptions& = {});
ImportReport import_source(Store&, const std::filesystem::path&,
                           std::string kind = "auto", ReadOptions = {});
~~~

Prefer import_source for application ingestion: it loads persisted stream context/checkpoints and commits normalized records through Store. ISourceAdapter::read is a read-only low-level parsing API.

### store.hpp

~~~cpp
struct StoreStats {
    std::uint64_t sources, sessions, turns, events, files, postings;
};
std::filesystem::path default_data_directory();
class Store final {
public:
    explicit Store(const std::filesystem::path& database_path = {});
    ~Store();
    Store(const Store&) = delete;
    Store& operator=(const Store&) = delete;
    const std::filesystem::path& path() const noexcept;
    ImportReport ingest(ImportBatch);
    std::optional<StreamCheckpoint> checkpoint(std::string_view source_path) const;
    std::vector<SourceRecord> sources() const;
    std::vector<ProjectRecord> projects() const;
    std::vector<SessionRecord> sessions(std::string_view project_id = {}) const;
    std::optional<SessionRecord> session(std::string_view id) const;
    std::vector<TurnRecord> turns(std::string_view session_id) const;
    std::vector<EventRecord> events(std::string_view session_id) const;
    std::vector<FileRecord> files(std::string_view session_id = {}) const;
    std::vector<FileEvidence> trace(std::string_view path_or_key) const;
    void tag(std::string_view file_key, std::string_view tag);
    std::vector<UserTag> tags(std::string_view file_key = {}) const;
    std::vector<SearchHit> search(const SearchQuery&) const;
    StoreStats stats() const;
};
~~~

files() refreshes existence on every call. trace() accepts an absolute source-domain path or stable file:* key. Use returned stable session/file/turn IDs for GUI selection and tags; ordinal is a per-session user-turn number. final and intermediate tags replace one another, while custom tags coexist.

### search.hpp

~~~cpp
struct SearchQuery {
    std::string text, project_id, source, session_id;
    std::size_t limit = 100;
    bool include_tools = true;
};
struct SearchHit {
    RecordId turn_id, session_id, project_id;
    std::string source, branch, snippet, matched_field;
    std::uint64_t ordinal = 0;
};
std::string normalize_search_text(std::string_view);
std::vector<std::string> tokenize(std::string_view);
std::vector<SearchHit> search(const Store&, const SearchQuery&);
~~~

project_id accepts a stable ID or exact project name/root; source accepts a source ID or adapter kind. All scope constraints are combined. English terms match indexed words; this is not fuzzy matching. Include search.hpp when consuming Store::search results.

### evidence.hpp

~~~cpp
FileRecord describe_file(std::string_view original_path,
                         const std::filesystem::path& base = {});
void refresh_existence(FileRecord&);
void build_turns_and_evidence(ImportBatch&,
                             std::size_t max_tool_index_bytes = 64 * 1024);
~~~

describe_file does lexical path normalization and a native local existence check; it does not create or write that file. build_turns_and_evidence preserves inventory and reconstructs turns/evidence from events. Low-level evidence building itself does not persist anything.

### exporter.hpp

~~~cpp
struct RedactionPreview {
    std::string markdown;
    std::size_t redactions = 0;
};
struct ExportOptions {
    std::string session_id;
    std::vector<std::uint64_t> turns;
};
std::string redact(std::string_view, std::size_t* replacements = nullptr);
RedactionPreview export_markdown(const Store&, const ExportOptions&);
~~~

An empty turns vector exports every user turn in the selected session. Invalid session IDs/ordinals throw. export_markdown returns masked content only, with no filesystem side effect; CLI separately performs the explicit output write.

## Tests and reproduction

Linux compiler: Ubuntu GCC/G++ 13.4.0. Windows cross compiler package: gcc/g++-mingw-w64-x86-64-posix 10.3.0-14ubuntu1+24.3, whose banner is "10-posix 20220113" and compiler macros are 10.0.0. Language level: C++17. Existing presets/toolchains were retained.

~~~text
cmake --build --preset linux-relwithdebinfo
ctest --preset linux-relwithdebinfo --output-on-failure
cmake --build --preset win64-mingw
~~~

Both builds passed. Linux CTest: 10/10 passed (sha256, unicode, paths, sqlite, core_adapters, core_search, core_evidence, core_stream, core_export, core_persistence).

Windows native execution: copied agenttrace_tests.exe, agenttrace_cli.exe and fixtures to:
C:\Users\shuxin\AppData\Local\Temp\AgentTrace-LaneA-3171a67326074d2e9d34720aae41e1d6

Set AGENTTRACE_FIXTURES to its fixtures directory and ran agenttrace_tests.exe on the Windows host: all 10 suites passed, process exit 0. The native test log is windows-tests.txt in that directory. No Wine was used. Creating a symlink was unavailable under that Windows token, so that one creation-dependent check emitted a note; symlink escape rejection was executed and passed on Linux. Hard-link deduplication and inventory changes were tested on both platforms.

Core regression coverage includes:
- Four adapters, read-only source hashes, all recorded JSON pointers resolving in original JSON, imported Copilot provenance.
- Cline tool results / XML results and Codex mirrored input turn handling.
- Unique-file logical bytes, artifact inventory without write proof, inventory changes without transcript append.
- 显存 / 矩阵 two-character hits, overlapping Chinese bigrams, fullwidth/lowercase handling, scoped one-character fallback, source/project filters, same-field verification and stale posting removal.
- A successful write -> B text mention -> C failed write -> D successful edit of the same pathname, intentionally reusing call IDs across sessions; candidate deliveries; Read; UnknownResult; cross-branch isolation.
- 7-byte streaming chunks, restart/resume, unfinished line offsets, oversized-line diagnostics, truncation, identity replacement, changed boundary fingerprint, stable turns and repeated import idempotence.
- Atomic rollback preserving checkpoint/index after a foreign-key failure, stale-reader checkpoint rejection, WAL persistence and foreign-key integrity.
- Tag persistence, independent live file deletion detection, fake-secret masking, selective turn export, long tool exclusion from text index while preserving export, and 400,000-character credential redaction without stack recursion.

Optional Python CLI acceptance:
~~~text
python3 tests/fixtures/verify_cli.py build/linux-relwithdebinfo/agenttrace_cli
python <local-fixtures>\verify_cli.py <local-bin>\agenttrace_cli.exe
~~~

The CLI acceptance script runs 17 subprocess checks on each platform: version/help/self-check, scan, both Chinese queries, locate/scope, trace states/candidate flag, tag, preview without output, masked export, refusal to overwrite index/source directories, idempotent import/rescan and bench. It also checks database foreign-key integrity and unchanged source fixture hashes.

## Measured synthetic performance

These are local single-run measurements, not cross-machine guarantees. Input generation is outside the indexing timers. "Cold" means a new empty database/new generated source, not a flushed OS page cache. The incremental timer includes reloading persisted events needed for turn/evidence reconstruction; unchanged turn postings are retained. Query P95 uses 40 alternating 显存 and 矩阵 queries, limit=100.

| Host / synthetic input | Cold build ms | ~1% append ms | Query P95 ms | Peak process bytes |
| --- | ---: | ---: | ---: | ---: |
| Linux / 1,048,610 bytes, 6,440 user records | 661.208 | 67.5183 | 5.12498 | 25,186,304 |
| Windows native / same 1 MiB generator | 1,271.33 | 145.814 | 10.505 | 24,899,584 |
| Linux / 10,485,874 bytes, 64,006 user records | 9,702.81 | 691.045 | 79.7978 | 178,020,352 |

10 MiB append: 104,960 bytes / 640 records. Peak memory is getrusage process RSS on Linux and K32GetProcessMemoryInfo peak working set on Windows. Timings and memory include the command's own runtime and SQLite resources. The small core query assertion also measured both Chinese queries under one second on each host.

## Limits relevant to integration

- Source parsing is offline and read-only. Adapters understand the tested standard/native shapes; unrecognized proprietary variants need additional synthetic fixtures. They do not automatically inspect real user profile locations.
- JSONL input buffering and individual record size are bounded; the normalized import batch and historical events used for turn/evidence reconstruction are retained in memory. Total ingestion memory therefore scales with event volume; this is not a constant-memory multi-gigabyte importer.
- Checkpoints detect identity changes/truncation and checked boundary rewrites. An in-place rewrite strictly in an unchecked middle region, with the same identity, length and checked boundaries, is outside that checkpoint scheme's detection.
- Export JSON documents (Cline/Copilot) have a separate 256 MiB allocation cap. Long tool bodies (over the default 64 KiB) remain in stored raw events and export, but are absent from turn tool full-text indexing.
- UTF-8 validation, width folding and ASCII case folding are implemented; full Unicode NFC/NFKC/locale stemming is not claimed.
- UNC scanning is disabled by default and requires explicit API options and a supplied authorized root. Cross-domain path existence remains unknown. No network source is probed just to report file existence.
- Arbitrary shell command success is not classified as proof that a named file was written. Confirmed writes require supported file-operation calls and an explicit matched successful return.
- GUI wiring, RuleSync integration, packaging and visual/manual acceptance belong to the other lanes/coordinator and were not changed by this worker.

