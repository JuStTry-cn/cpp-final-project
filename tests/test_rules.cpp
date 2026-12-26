#include "agenttrace/directory_walk.hpp"
#include "agenttrace/rules.hpp"
#include "agenttrace/core.hpp"
#include "unit_test_framework.hpp"
#include <nlohmann/json.hpp>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>
#include <map>
#include <random>
#include <stdexcept>
#include <thread>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <sddl.h>
#include <winioctl.h>
#else
#include <sys/resource.h>
#include <csignal>
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace {
using namespace agenttrace::rules;
using json = nlohmann::json;
std::string read(const fs::path& p) {
    std::ifstream input(p, std::ios::binary);
    if (!input) throw std::runtime_error("test read: " + p.u8string());
    return std::string(std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>());
}
void write(const fs::path& p, const std::string& bytes) {
    fs::create_directories(p.parent_path());
    std::ofstream output(p, std::ios::binary | std::ios::trunc);
    output.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    if (!output) throw std::runtime_error("test write: " + p.u8string());
}
json manifest(const fs::path& state, const std::string& batch) {
    return json::parse(read(state / "rules_journal" / batch / "manifest.json"));
}
const std::vector<RuleFragment> fragments = {{"safety", u8"请保留用户内容。\n", 20}, {"style", "Use C++17.\n", 10}};
fs::path project_path(const fs::path& base) { return base / fs::u8path(u8"项目 空间"); }
struct Fixture {
    fs::path base, project, state;
    DiscoveryOptions discovery;
    std::string first = std::string("\xef\xbb\xbf") + "# Human notes\r\nunchanged\r\n";
    std::string second = "private human notes\n";
    Fixture() {
        static unsigned count = 0;
        const auto id = std::to_string(std::chrono::high_resolution_clock::now().time_since_epoch().count()) + "-" + std::to_string(++count);
        base = fs::temp_directory_path() / ("agenttrace-rules-test-" + id);
        if (!fs::create_directory(base)) throw std::runtime_error("test temp collision");
        project = project_path(base); state = base / "state";
        fs::create_directory(project);
        discovery.project_roots = {project};
        discovery.selected_target_paths = std::vector<fs::path>{project / "AGENTS.md", project / "CLAUDE.md",
            project / "GEMINI.md", project / ".github/copilot-instructions.md"};
        write(project / "AGENTS.md", first); write(project / "CLAUDE.md", second);
        const auto synced = update_managed_block("", compose_rules(fragments)).bytes;
        write(project / "GEMINI.md", synced); write(project / ".github/copilot-instructions.md", synced);
    }
    ~Fixture() { std::error_code ec; fs::remove_all(base, ec); }
    SyncPlan plan() const { return make_sync_plan(discovery, fragments); }
};
ApplyOptions confirmed() { ApplyOptions o; o.confirmed = true; return o; }
std::map<std::string, std::string> tree(const fs::path& root) {
    std::map<std::string, std::string> result;
    agenttrace::walk_directory(root, [&](const fs::path& path, fs::file_status status, unsigned) {
        const auto key = path.lexically_relative(root).generic_u8string();
        if (fs::is_directory(status)) result[key + "/"] = "directory";
        else result[key] = read(path) + "|mtime=" + std::to_string(fs::last_write_time(path).time_since_epoch().count());
        return fs::is_directory(status);
    }, agenttrace::require_complete_walk);
    return result;
}
void no_target_temps(const fs::path& project) {
    agenttrace::walk_directory(project, [](const fs::path& path, fs::file_status status, unsigned) {
        REQUIRE(path.filename().u8string().rfind(".agenttrace-", 0) != 0);
        return fs::is_directory(status);
    }, agenttrace::require_complete_walk);
}
std::vector<std::string> raw_lines(const std::string& text) {
    std::vector<std::string> out;
    for (std::size_t p = 0; p < text.size();) {
        const auto e = text.find('\n', p);
        const auto end = e == std::string::npos ? text.size() : e + 1;
        out.push_back(text.substr(p, end - p)); p = end;
    }
    return out;
}
void check_diff(const std::string& a, const std::string& b) {
    const auto edits = diff_lines(a, b);
    std::string old, fresh;
    std::size_t old_no = 1, new_no = 1, distance = 0;
    for (const auto& line : edits) {
        const auto bytes = line.text + (line.has_newline ? "\n" : "");
        if (line.kind != DiffKind::Insert) { REQUIRE(line.old_line == old_no++); old += bytes; }
        else REQUIRE(line.old_line == 0);
        if (line.kind != DiffKind::Delete) { REQUIRE(line.new_line == new_no++); fresh += bytes; }
        else REQUIRE(line.new_line == 0);
        if (line.kind != DiffKind::Equal) ++distance;
    }
    REQUIRE(old == a); REQUIRE(fresh == b);
    const auto aa = raw_lines(a), bb = raw_lines(b);
    std::vector<std::vector<std::size_t>> oracle(aa.size() + 1, std::vector<std::size_t>(bb.size() + 1));
    for (std::size_t i = 0; i <= aa.size(); ++i) oracle[i][0] = i;
    for (std::size_t j = 0; j <= bb.size(); ++j) oracle[0][j] = j;
    for (std::size_t i = 1; i <= aa.size(); ++i)
        for (std::size_t j = 1; j <= bb.size(); ++j)
            oracle[i][j] = aa[i - 1] == bb[j - 1] ? oracle[i - 1][j - 1] : 1 + std::min(oracle[i - 1][j], oracle[i][j - 1]);
    REQUIRE(distance == oracle.back().back());
    const auto hunks = myers_diff(a, b, 2);
    REQUIRE(hunks.empty() == (a == b));
    for (const auto& h : hunks) {
        std::size_t oc = 0, nc = 0;
        for (const auto& l : h.lines) { if (l.kind != DiffKind::Insert) ++oc; if (l.kind != DiffKind::Delete) ++nc; }
        REQUIRE(oc == h.old_count && nc == h.new_count);
    }
}
class RuleSyncUnitTest : public agenttrace::testing::UnitTestCase {
public:
    std::string name() const override { return "RuleSyncUnitTest"; }
    std::string suite() const override { return "rules"; }
protected:
    void run() override {
        test("Myers minimal edit distance + 600 randomized DP oracles", &RuleSyncUnitTest::myers);
        test("managed blocks, BOM/CRLF, strict marker refusal", &RuleSyncUnitTest::blocks);
        test("global/project discovery + opt-in Cline + read-only formats", &RuleSyncUnitTest::discovery);
        test("batch sync, drift zero, preview/confirm restore and redo", &RuleSyncUnitTest::normal_and_restore);
        test("new target atomic creation, rollback and manual removal", &RuleSyncUnitTest::new_files_and_rollback);
        test("second-file failure and after-replace reverse compensation", &RuleSyncUnitTest::injected_failure);
        test("preview SHA-256 and manual restore conflicts", &RuleSyncUnitTest::conflicts);
        test("read-only source tree zero writes + path confinement", &RuleSyncUnitTest::read_only_sources);
        test("rule files in a read-only tree need explicit access", &RuleSyncUnitTest::read_only_exceptions);
        test("state lock + last-moment external edit refusal", &RuleSyncUnitTest::state_lock_and_checkpoint_conflict);
        test("real process crash at 4 stages + missing-file recovery", &RuleSyncUnitTest::crash_recovery);
        test("failed preparation leaves nothing to recover", &RuleSyncUnitTest::failed_preparation);
        test("recovery never undoes a later committed sync", &RuleSyncUnitTest::recovery_keeps_later_sync);
        test("recovery external-edit pause + corrupt-backup refusal", &RuleSyncUnitTest::crash_conflict_and_corrupt_backup);
        test("partial temp crash recovery + non-standard callback failure", &RuleSyncUnitTest::partial_temp_recovery);
        test("explicit selection + sealed preview and expected plan tokens", &RuleSyncUnitTest::selected_targets_and_plan_tokens);
        test("direct edit: line endings, authorization, restore", &RuleSyncUnitTest::direct_edit);
        test("Diff budgets + UTF-16/NUL + damaged marker refusal", &RuleSyncUnitTest::diff_budgets_and_encoding_refusal);
        test("whole-batch prebackup + foreign CREATE_NEW collision ownership", &RuleSyncUnitTest::whole_batch_backups_and_temp_ownership);
        test("temp hash/identity tamper + post-replace conflict evidence", &RuleSyncUnitTest::temp_tamper_and_actual_conflict_evidence);
        test("unknown states + retargeted journal + untrusted private state refusal", &RuleSyncUnitTest::unknown_untrusted_and_retargeted_recovery);
        test("trailing protected roots + restore source-tree refusal", &RuleSyncUnitTest::protected_trailing_roots_and_restore);
        test("native atomic visibility under concurrent readers", &RuleSyncUnitTest::native_atomic_visibility);
#ifdef _WIN32
        test("Windows case, aliases, UNC/device and NTFS reparse protection", &RuleSyncUnitTest::windows_case_alias_device_and_reparse);
        test("Windows occupied target handles + compensation", &RuleSyncUnitTest::windows_handle_conflict);
#endif
    }
private:
    void myers();
    void blocks();
    void discovery();
    void normal_and_restore();
    void new_files_and_rollback();
    void injected_failure();
    void conflicts();
    void read_only_sources();
    void read_only_exceptions();
    void state_lock_and_checkpoint_conflict();
    void crash_recovery();
    void failed_preparation();
    void recovery_keeps_later_sync();
    void crash_conflict_and_corrupt_backup();
    void partial_temp_recovery();
    void selected_targets_and_plan_tokens();
    void direct_edit();
    void diff_budgets_and_encoding_refusal();
    void whole_batch_backups_and_temp_ownership();
    void temp_tamper_and_actual_conflict_evidence();
    void unknown_untrusted_and_retargeted_recovery();
    void protected_trailing_roots_and_restore();
    void native_atomic_visibility();
#ifdef _WIN32
    void windows_case_alias_device_and_reparse();
    void windows_handle_conflict();
#endif
};
void RuleSyncUnitTest::myers() {
    for (const auto& pair : std::vector<std::pair<std::string, std::string>>{
        {"", ""}, {"", "one\n"}, {"one\n", ""}, {"same\n", "same\n"},
        {"a\nb\nc\n", "a\nc\n"}, {"a\nc\n", "a\nb\nc\n"},
        {u8"第一行\n第二行\n末行", u8"第一行\n替换内容\n新增\n末行"},
        {"a\r\n", "a\n"}, {"a", "a\n"}, {"\n", "\n\n"}}) check_diff(pair.first, pair.second);
    std::string old, fresh;
    for (int i = 0; i < 250; ++i) { old += "old-" + std::to_string(i) + "\n"; fresh += "new-" + std::to_string(i) + "\n"; }
    check_diff(old, fresh);
    std::mt19937 random(0x71aa3u);
    const std::vector<std::string> alphabet = {"a\n", "b\n", u8"中文\n", "\n", "q\r\n"};
    for (int trial = 0; trial < 600; ++trial) {
        std::string a, b;
        const auto n = random() % 18, m = random() % 18;
        for (unsigned i = 0; i < n; ++i) a += alphabet[random() % alphabet.size()];
        for (unsigned i = 0; i < m; ++i) b += alphabet[random() % alphabet.size()];
        if (random() % 2 && !a.empty()) a.pop_back();
        if (random() % 2 && !b.empty()) b.pop_back();
        check_diff(a, b);
    }
    REQUIRE(unified_diff("", "one\n", "old", "new") == "--- old\n+++ new\n@@ -0,0 +1,1 @@\n+one\n");
    REQUIRE(unified_diff("one\n", "", "old", "new") == "--- old\n+++ new\n@@ -1,1 +0,0 @@\n-one\n");
    REQUIRE(unified_diff("a", "b").find("\\ No newline at end of file") != std::string::npos);
    const std::string many = "0\n1\n2\n3\n4\n5\n6\n7\n8\n9\n10\n11\n12\n13\n";
    auto modified = many; modified.replace(modified.find("1\n"), 2, "X\n"); modified.replace(modified.find("12\n"), 3, "Y\n");
    REQUIRE(myers_diff(many, modified, 1).size() == 2);
    REQUIRE(myers_diff(many, modified, 100).size() == 1);
}
void RuleSyncUnitTest::blocks() {
    const auto canonical = compose_rules(fragments);
    REQUIRE(canonical == u8"Use C++17.\n\n请保留用户内容。\n");
    auto reversed = fragments; std::reverse(reversed.begin(), reversed.end()); REQUIRE(compose_rules(reversed) == canonical);
    REQUIRE(compose_rules({{"z", "Z", 1}, {"a", "A", 1}}) == "A\n\nZ\n");
    rejects([] { compose_rules({{"same", "A"}, {"same", "B"}}); });
    rejects([] { compose_rules({{"x", std::string(begin_marker)}}); });
    rejects([] { compose_rules({{"x", "\xff"}}); });
    const auto empty = update_managed_block("", "new\n");
    REQUIRE(empty.writable && empty.appended);
    REQUIRE(empty.bytes == std::string(begin_marker) + "\nnew\n" + std::string(end_marker) + "\n");
    const auto append = update_managed_block("human", "rule");
    REQUIRE(append.bytes.rfind("human\n", 0) == 0);
    REQUIRE(append.diagnostic.find(u8"文末追加") != std::string::npos);
    const std::string prefix = std::string("\xef\xbb\xbf") + "# 手工\r\n";
    const std::string suffix = "\r\nTAIL outside\n";
    const std::string original = prefix + std::string(begin_marker) + "\r\nOLD\r\n" + std::string(end_marker) + suffix;
    const auto updated = update_managed_block(original, "new\nnext\n");
    REQUIRE(updated.writable && !updated.appended);
    REQUIRE(updated.bytes == prefix + std::string(begin_marker) + "\r\nnew\r\nnext\r\n" + std::string(end_marker) + suffix);
    REQUIRE(update_managed_block(updated.bytes, "new\nnext\n").bytes == updated.bytes);
    REQUIRE(update_managed_block("\xef\xbb\xbf", "x").bytes.rfind(std::string("\xef\xbb\xbf") + std::string(begin_marker), 0) == 0);
    const std::string begin(begin_marker), end(end_marker);
    for (const auto& broken : std::vector<std::string>{begin, end, begin + "\nx", "x\n" + end,
        begin + "\n" + begin + "\n" + end + "\n" + end + "\n",
        begin + "\n" + end + "\n" + begin + "\n" + end + "\n", end + "\n" + begin + "\n",
        "inline " + begin + "\nx\n" + end, begin + " trailing\nx\n" + end}) {
        REQUIRE(inspect_managed_block(broken).state == MarkerState::Malformed);
        const auto refused = update_managed_block(broken, "x"); REQUIRE(!refused.writable && !refused.diagnostic.empty());
    }
}
void RuleSyncUnitTest::discovery() {
    Fixture f;
    write(f.project / ".cursorrules", "do not manage cursor"); write(f.project / ".windsurfrules", "do not manage windsurf");
    write(f.project / ".clinerules/selected.md", "selected human\n"); write(f.project / ".clinerules/manual.md", "unselected\n");
    f.discovery.selected_clinerules = {".clinerules/selected.md"};
    const auto global = f.base / "global"; fs::create_directory(global); f.discovery.global_roots = {global};
    const auto original = tree(f.base);
    auto display = f.discovery; display.selected_target_paths.reset();
    const auto found = discover_rules(display, fragments);
    REQUIRE(tree(f.base) == original);
    unsigned read_only = 0, missing = 0, synced = 0, drifted = 0;
    for (const auto& file : found) {
        REQUIRE(file.current_sha256 == agenttrace::sha256(file.bytes));
        if (file.status == DriftStatus::ReadOnlyDiscovered) { ++read_only; REQUIRE(!file.writable); }
        if (file.status == DriftStatus::Missing) ++missing;
        if (file.status == DriftStatus::InSync) { ++synced; REQUIRE(file.managed); }
        if (file.status == DriftStatus::Drifted) ++drifted;
    }
    REQUIRE(read_only == 3 && missing == 13 && synced == 2 && drifted == 3);
    f.discovery.selected_target_paths = std::vector<fs::path>{};
    for (const auto& root : {f.project, global})
        for (const auto& rel : {"AGENTS.md", "CLAUDE.md", "GEMINI.md", ".github/copilot-instructions.md", ".clinerules/selected.md"})
            f.discovery.selected_target_paths->push_back(root / rel);
    const auto plan = f.plan(); REQUIRE(plan.valid && plan.files.size() == 8);
    REQUIRE(tree(f.base) == original);
    f.discovery.selected_clinerules = {"../escape.md"}; rejects([&] { f.plan(); });
    write(f.project / "AGENTS.md", std::string(begin_marker) + "\nunterminated\n");
    f.discovery.selected_clinerules.clear();
    const auto malformed = f.plan(); REQUIRE(!malformed.valid && !malformed.diagnostics.empty());
    const auto rejected = RuleSync(f.state).apply(malformed, confirmed()); REQUIRE(!rejected.success && !fs::exists(f.state));
}
void RuleSyncUnitTest::normal_and_restore() {
    Fixture f; RuleSync engine(f.state);
    write(f.project / ".cursorrules", "read only cursor\n");
    const auto plan = f.plan(); REQUIRE(plan.valid && plan.files.size() == 2);
    REQUIRE(!engine.apply(plan).success); REQUIRE(!fs::exists(f.state));
    for (const auto& file : plan.files) {
        REQUIRE(!file.hunks.empty() && !file.diff.empty());
        REQUIRE(file.before_sha256 == agenttrace::sha256(file.before_bytes));
        REQUIRE(file.after_sha256 == agenttrace::sha256(file.after_bytes));
    }
    const auto applied = engine.apply(plan, confirmed());
    if (!applied.success) throw std::runtime_error(applied.diagnostic);
    REQUIRE(applied.success && !applied.batch_id.empty());
    for (const auto& file : plan.files) REQUIRE(read(file.path) == file.after_bytes);
    REQUIRE(read(f.project / ".cursorrules") == "read only cursor\n");
    REQUIRE(f.plan().files.empty());
    const auto journal = manifest(f.state, applied.batch_id);
    REQUIRE(journal["state"] == "committed" && journal["entries"].size() == 2);
    REQUIRE(read(f.state / "rules_journal" / applied.batch_id / "0.before") == f.first);
    REQUIRE(read(f.state / "rules_journal" / applied.batch_id / "1.before") == f.second);
    const auto no_op_state = f.base / "unused-state";
    REQUIRE(RuleSync(no_op_state).apply(f.plan(), confirmed()).success && !fs::exists(no_op_state));
    const auto restore = engine.preview_restore_batch(applied.batch_id);
    REQUIRE(restore.valid && restore.files.size() == 2 && restore.files[0].path.filename() == "CLAUDE.md");
    REQUIRE(!engine.restore_batch(applied.batch_id, restore).success);
    auto injection = confirmed(); injection.fail_after_index = 1;
    const auto failed_restore = engine.restore_batch(applied.batch_id, restore, injection);
    REQUIRE(!failed_restore.success && failed_restore.rolled_back);
    for (const auto& file : plan.files) REQUIRE(read(file.path) == file.after_bytes);
    const auto restored = engine.restore_batch(applied.batch_id, restore, confirmed());
    if (!restored.success) throw std::runtime_error(restored.diagnostic);
    REQUIRE(read(f.project / "AGENTS.md") == f.first && read(f.project / "CLAUDE.md") == f.second);
    const auto redo = engine.preview_restore_batch(restored.batch_id);
    REQUIRE(redo.valid && engine.restore_batch(restored.batch_id, redo, confirmed()).success);
    REQUIRE(f.plan().files.empty()); no_target_temps(f.project);
    REQUIRE(engine.recover_interrupted_batches().empty());
}
void RuleSyncUnitTest::new_files_and_rollback() {
    Fixture f;
    fs::remove(f.project / "AGENTS.md"); fs::remove(f.project / ".github/copilot-instructions.md"); fs::remove(f.project / ".github");
    const auto plan = f.plan(); REQUIRE(plan.files.size() == 3 && !plan.files[0].before_exists);
    RuleSync engine(f.state); auto options = confirmed(); options.fail_after_index = 1;
    const auto failure = engine.apply(plan, options);
    REQUIRE(!failure.success && failure.rolled_back && !failure.conflict);
    REQUIRE(!fs::exists(f.project / "AGENTS.md") && !fs::exists(f.project / ".github"));
    REQUIRE(read(f.project / "CLAUDE.md") == f.second);
    REQUIRE(manifest(f.state, failure.batch_id)["state"] == "rolled_back");
    const auto applied = engine.apply(plan, confirmed()); REQUIRE(applied.success);
    REQUIRE(fs::exists(f.project / ".github/copilot-instructions.md"));
    const auto restore = engine.preview_restore_batch(applied.batch_id);
    REQUIRE(restore.valid && engine.restore_batch(applied.batch_id, restore, confirmed()).success);
    REQUIRE(!fs::exists(f.project / "AGENTS.md") && !fs::exists(f.project / ".github/copilot-instructions.md"));
    REQUIRE(read(f.project / "CLAUDE.md") == f.second); no_target_temps(f.project);
}
void RuleSyncUnitTest::injected_failure() {
    Fixture f; RuleSync engine(f.state); const auto plan = f.plan();
    auto options = confirmed(); options.fail_after_index = 1;
    const auto failed = engine.apply(plan, options);
    if (!failed.rolled_back) throw std::runtime_error(failed.diagnostic);
    REQUIRE(!failed.success && failed.rolled_back);
    REQUIRE(read(f.project / "AGENTS.md") == f.first && read(f.project / "CLAUDE.md") == f.second);
    const auto m = manifest(f.state, failed.batch_id);
    REQUIRE(m["state"] == "rolled_back" && m["entries"][0]["status"] == "rolled_back");
    options.fail_after_index.reset();
    options.checkpoint = [](TransactionStage stage, std::size_t index) {
        if (stage == TransactionStage::Replaced && index == 1) throw std::runtime_error("failure after second native replacement");
    };
    const auto after_replace = engine.apply(plan, options);
    REQUIRE(!after_replace.success && after_replace.rolled_back);
    REQUIRE(read(f.project / "AGENTS.md") == f.first && read(f.project / "CLAUDE.md") == f.second);
    no_target_temps(f.project);
}
void RuleSyncUnitTest::conflicts() {
    Fixture f; const auto plan = f.plan(); RuleSync engine(f.state);
    write(f.project / "CLAUDE.md", "external edit");
    const auto conflict = engine.apply(plan, confirmed());
    REQUIRE(!conflict.success && conflict.conflict && !fs::exists(f.state));
    REQUIRE(read(f.project / "AGENTS.md") == f.first && read(f.project / "CLAUDE.md") == "external edit");
    write(f.project / "CLAUDE.md", f.second);
    auto modified = plan; modified.files[0].after_bytes += "tamper";
    REQUIRE(engine.apply(modified, confirmed()).conflict && !fs::exists(f.state));
    modified = plan; modified.files[0].after_sha256 = agenttrace::sha256("tamper");
    REQUIRE(engine.apply(modified, confirmed()).conflict);
    const auto applied = engine.apply(plan, confirmed()); REQUIRE(applied.success);
    const auto preview = engine.preview_restore_batch(applied.batch_id); REQUIRE(preview.valid);
    write(f.project / "AGENTS.md", "later external edit");
    REQUIRE(!engine.preview_restore_batch(applied.batch_id).valid);
    REQUIRE(engine.restore_batch(applied.batch_id, preview, confirmed()).conflict);
    REQUIRE(read(f.project / "AGENTS.md") == "later external edit");
    rejects([&] { engine.preview_restore_batch("../escape").files.at(0); });
}
void RuleSyncUnitTest::read_only_sources() {
    Fixture f;
    const auto before = tree(f.project); f.discovery.read_only_roots = {f.project};
    const auto plan = f.plan(); REQUIRE(!plan.valid && plan.files.empty());
    const auto result = RuleSync(f.state, {f.project}).apply(plan, confirmed());
    REQUIRE(!result.success && tree(f.project) == before && !fs::exists(f.state));
    f.discovery.read_only_roots.clear(); const auto writable_plan = f.plan();
    const auto reject_target = RuleSync(f.state, {f.project}).apply(writable_plan, confirmed());
    REQUIRE(!reject_target.success && reject_target.conflict && !fs::exists(f.state));
    const auto reject_state = RuleSync(f.project / "forbidden-state", {f.project}).apply(writable_plan, confirmed());
    REQUIRE(!reject_state.success && reject_state.conflict && tree(f.project) == before);
#ifndef _WIN32
    fs::permissions(f.project / "AGENTS.md", fs::perms::owner_read, fs::perm_options::replace);
    const auto mode_reject = RuleSync(f.state).apply(writable_plan, confirmed());
    REQUIRE(!mode_reject.success && !fs::exists(f.state));
    fs::permissions(f.project / "AGENTS.md", fs::perms::owner_all, fs::perm_options::replace);
    const auto linked = f.base / "linked"; fs::create_directory_symlink(f.project, linked);
    auto linked_options = f.discovery; linked_options.project_roots = {linked};
    rejects([&] { make_sync_plan(linked_options, fragments); });
#endif
}
void RuleSyncUnitTest::state_lock_and_checkpoint_conflict() {
    Fixture f; RuleSync engine(f.state); const auto plan = f.plan();
    auto options = confirmed(); bool attempted = false;
    options.checkpoint = [&](TransactionStage stage, std::size_t index) {
        if (stage == TransactionStage::Prepared && index == 0) {
            const auto nested = engine.apply(plan, confirmed());
            REQUIRE(!nested.success && nested.diagnostic.find("locked") != std::string::npos); attempted = true;
        }
    };
    REQUIRE(engine.apply(plan, options).success && attempted);
    Fixture altered; RuleSync altered_engine(altered.state); const auto altered_plan = altered.plan();
    options.checkpoint = [&](TransactionStage stage, std::size_t index) {
        if (stage == TransactionStage::Prepared && !index) write(altered.project / "AGENTS.md", "racing external writer");
    };
    const auto rejected = altered_engine.apply(altered_plan, options);
    REQUIRE(!rejected.success && rejected.conflict && !rejected.rolled_back);
    REQUIRE(read(altered.project / "AGENTS.md") == "racing external writer");
    const auto recovery = altered_engine.recover_interrupted_batches();
    REQUIRE(recovery.size() == 1 && recovery[0].conflict && !recovery[0].recovered);
    REQUIRE(read(altered.project / "AGENTS.md") == "racing external writer");
}
[[noreturn]] void crash_child(const fs::path& base, TransactionStage stage, std::size_t index) {
    DiscoveryOptions o; o.project_roots = {project_path(base)};
    o.selected_target_paths = std::vector<fs::path>{project_path(base) / "AGENTS.md", project_path(base) / "CLAUDE.md",
        project_path(base) / "GEMINI.md", project_path(base) / ".github/copilot-instructions.md"};
    if (fs::exists(base / "read-only-project")) o.read_only_roots = o.rule_access_roots = {project_path(base)};
    auto options = confirmed();
    options.checkpoint = [=](TransactionStage current, std::size_t i) { if (current == stage && i == index) std::_Exit(73); };
    const auto result = RuleSync(base / "state", o.read_only_roots, o.rule_access_roots).apply(make_sync_plan(o, fragments), options);
    (void)result; std::_Exit(74);
}
void spawn_crash(const Fixture& f, TransactionStage stage, std::size_t index) {
#ifdef _WIN32
    const auto stage_s = std::to_wstring(static_cast<int>(stage)), index_s = std::to_wstring(index);
    REQUIRE(SetEnvironmentVariableW(L"AGENTTRACE_RULES_TEST_CRASH_DIR", f.base.c_str()) != 0);
    REQUIRE(SetEnvironmentVariableW(L"AGENTTRACE_RULES_TEST_CRASH_STAGE", stage_s.c_str()) != 0);
    REQUIRE(SetEnvironmentVariableW(L"AGENTTRACE_RULES_TEST_CRASH_INDEX", index_s.c_str()) != 0);
    std::vector<wchar_t> exe(32768); const auto size = GetModuleFileNameW(nullptr, exe.data(), static_cast<DWORD>(exe.size()));
    REQUIRE(size > 0 && size < exe.size());
    const std::wstring original = GetCommandLineW(); std::vector<wchar_t> command(original.begin(), original.end()); command.push_back(0);
    STARTUPINFOW startup{}; startup.cb = sizeof(startup); PROCESS_INFORMATION process{};
    const BOOL created = CreateProcessW(exe.data(), command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &startup, &process);
    SetEnvironmentVariableW(L"AGENTTRACE_RULES_TEST_CRASH_DIR", nullptr);
    SetEnvironmentVariableW(L"AGENTTRACE_RULES_TEST_CRASH_STAGE", nullptr);
    SetEnvironmentVariableW(L"AGENTTRACE_RULES_TEST_CRASH_INDEX", nullptr);
    REQUIRE(created != 0);
    const auto wait = WaitForSingleObject(process.hProcess, 30000);
    if (wait != WAIT_OBJECT_0) TerminateProcess(process.hProcess, 75);
    DWORD exit_code = 0; GetExitCodeProcess(process.hProcess, &exit_code);
    CloseHandle(process.hThread); CloseHandle(process.hProcess);
    REQUIRE(wait == WAIT_OBJECT_0 && exit_code == 73);
#else
    const auto pid = ::fork(); REQUIRE(pid >= 0);
    if (pid == 0) crash_child(f.base, stage, index);
    int status = 0; REQUIRE(::waitpid(pid, &status, 0) == pid);
    REQUIRE(WIFEXITED(status) && WEXITSTATUS(status) == 73);
#endif
}
std::string only_batch(const fs::path& state) {
    std::vector<std::string> batches;
    agenttrace::walk_directory(state / "rules_journal", [&](const fs::path& path, fs::file_status status, unsigned) {
        if (fs::is_directory(status)) batches.push_back(path.filename().u8string());
        return false;
    }, agenttrace::require_complete_walk);
    REQUIRE(batches.size() == 1); return batches[0];
}
void RuleSyncUnitTest::crash_recovery() {
    for (const auto stage : {TransactionStage::Prepared, TransactionStage::TempFlushed, TransactionStage::Replaced, TransactionStage::Recorded}) {
        Fixture f; const auto index = stage == TransactionStage::Recorded ? 1u : 0u;
        spawn_crash(f, stage, index);
        const auto batch = only_batch(f.state); const auto m = manifest(f.state, batch);
        REQUIRE(m["state"] == "applying");
        if (stage == TransactionStage::Replaced) {
            REQUIRE(m["entries"][0]["status"] == "replaced");
            REQUIRE(read(f.project / "AGENTS.md") != f.first);
        }
        const auto recovered = recover_interrupted_batches(f.state);
        REQUIRE(recovered.size() == 1 && recovered[0].recovered && !recovered[0].conflict);
        REQUIRE(read(f.project / "AGENTS.md") == f.first && read(f.project / "CLAUDE.md") == f.second);
        REQUIRE(manifest(f.state, batch)["state"] == "rolled_back");
        REQUIRE(recover_interrupted_batches(f.state).empty()); no_target_temps(f.project);
    }
    Fixture fresh; fs::remove(fresh.project / "AGENTS.md");
    spawn_crash(fresh, TransactionStage::Replaced, 0);
    REQUIRE(fs::exists(fresh.project / "AGENTS.md"));
    const auto recovered = RuleSync(fresh.state).recover_interrupted_batches();
    REQUIRE(recovered.size() == 1 && recovered[0].recovered && !fs::exists(fresh.project / "AGENTS.md"));
}
void RuleSyncUnitTest::recovery_keeps_later_sync() {
    // The user syncs again after a crash. Recovering the first batch must not undo the second.
    for (const auto stage : {TransactionStage::Prepared, TransactionStage::TempFlushed, TransactionStage::Replaced}) {
        Fixture f; spawn_crash(f, stage, 0);
        const auto later = f.plan(); REQUIRE(!later.files.empty());
        const auto applied = RuleSync(f.state).apply(later, confirmed()); REQUIRE(applied.success);
        const auto agents = read(f.project / "AGENTS.md"), claude = read(f.project / "CLAUDE.md");
        REQUIRE(agents != f.first && claude != f.second);
        const auto recovery = RuleSync(f.state).recover_interrupted_batches();
        REQUIRE(recovery.size() == 1 && recovery[0].conflict && !recovery[0].recovered);
        REQUIRE(read(f.project / "AGENTS.md") == agents && read(f.project / "CLAUDE.md") == claude);
        const auto restore = RuleSync(f.state).preview_restore_batch(applied.batch_id);
        REQUIRE(restore.valid && RuleSync(f.state).restore_batch(applied.batch_id, restore, confirmed()).success);
        REQUIRE(read(f.project / "CLAUDE.md") == f.second);
    }
}
void RuleSyncUnitTest::failed_preparation() {
    Fixture f; RuleSync engine(f.state); const auto applied = engine.apply(f.plan(), confirmed()); REQUIRE(applied.success);
    const auto journal = f.state / "rules_journal";
    const auto count = [&] { std::size_t n = 0; for (const auto& e : fs::directory_iterator(journal)) n += fs::is_directory(e.status()); return n; };
    // A process that died before writing its manifest changed no target.
    const auto leftover = journal / "0-unfinished"; fs::create_directory(leftover);
    write(leftover / "0.before", "backup");
#ifndef _WIN32
    fs::permissions(leftover, fs::perms::owner_all);
    fs::permissions(leftover / "0.before", fs::perms::owner_read | fs::perms::owner_write);
#endif
    const auto recovery = engine.recover_interrupted_batches();
    REQUIRE(recovery.size() == 1 && !recovery[0].conflict && !recovery[0].recovered && fs::exists(leftover / "0.before"));
    fs::remove_all(leftover); REQUIRE(engine.recover_interrupted_batches().empty());
#ifndef _WIN32
    // Fail plan.json as a full disk would, after the backups were written.
    const auto restore = engine.preview_restore_batch(applied.batch_id); REQUIRE(restore.valid);
    const auto agents = read(f.project / "AGENTS.md"); const auto batches = count();
    struct rlimit saved{}; REQUIRE(::getrlimit(RLIMIT_FSIZE, &saved) == 0);
    const auto handler = std::signal(SIGXFSZ, SIG_IGN);
    auto small = saved; small.rlim_cur = 1024; REQUIRE(::setrlimit(RLIMIT_FSIZE, &small) == 0);
    const auto failed = engine.restore_batch(applied.batch_id, restore, confirmed());
    ::setrlimit(RLIMIT_FSIZE, &saved); std::signal(SIGXFSZ, handler);
    REQUIRE(!failed.success && failed.batch_id.empty() && count() == batches);
    REQUIRE(read(f.project / "AGENTS.md") == agents && engine.recover_interrupted_batches().empty());
#else
    (void)count;
#endif
}
void RuleSyncUnitTest::crash_conflict_and_corrupt_backup() {
    Fixture external; spawn_crash(external, TransactionStage::Replaced, 0);
    write(external.project / "AGENTS.md", "external edit after crash");
    const auto recovery = RuleSync(external.state).recover_interrupted_batches();
    REQUIRE(recovery.size() == 1 && recovery[0].conflict && !recovery[0].recovered);
    REQUIRE(read(external.project / "AGENTS.md") == "external edit after crash");
    Fixture corrupt; spawn_crash(corrupt, TransactionStage::Replaced, 0);
    const auto changed_bytes = read(corrupt.project / "AGENTS.md"); const auto batch = only_batch(corrupt.state);
    write(corrupt.state / "rules_journal" / batch / "0.before", "corrupt backup");
    const auto refused = RuleSync(corrupt.state).recover_interrupted_batches();
    REQUIRE(refused.size() == 1 && refused[0].conflict && !refused[0].recovered);
    REQUIRE(read(corrupt.project / "AGENTS.md") == changed_bytes);
}
void RuleSyncUnitTest::partial_temp_recovery() {
    Fixture f; spawn_crash(f, TransactionStage::TempFlushed, 0);
    const auto batch = only_batch(f.state); const auto m = manifest(f.state, batch);
    const auto temp = f.project / fs::u8path(m["entries"][0]["temp"].get<std::string>());
    REQUIRE(fs::exists(temp)); write(temp, "partial write interrupted before fsync");
    const auto recovered = RuleSync(f.state).recover_interrupted_batches();
    REQUIRE(recovered.size() == 1 && !recovered[0].recovered && recovered[0].conflict);
    REQUIRE(read(f.project / "AGENTS.md") == f.first && fs::exists(temp));
    REQUIRE(read(temp) == "partial write interrupted before fsync");
    Fixture unknown_exception;
    auto options = confirmed(); options.checkpoint = [](TransactionStage stage, std::size_t) {
        if (stage == TransactionStage::Replaced) throw 7;
    };
    const auto failure = RuleSync(unknown_exception.state).apply(unknown_exception.plan(), options);
    REQUIRE(!failure.success && failure.rolled_back);
    REQUIRE(read(unknown_exception.project / "AGENTS.md") == unknown_exception.first);
}
void RuleSyncUnitTest::selected_targets_and_plan_tokens() {
    Fixture f;
    auto unselected = f.discovery; unselected.selected_target_paths.reset();
    const auto missing = make_sync_plan(unselected, fragments);
    REQUIRE(!missing.valid && missing.files.empty());
    REQUIRE(!RuleSync(f.state).apply(missing, confirmed()).success && !fs::exists(f.state));
    unselected.selected_target_paths = std::vector<fs::path>{};
    const auto none = make_sync_plan(unselected, fragments);
    REQUIRE(none.valid && none.files.empty() && RuleSync(f.state).apply(none, confirmed()).success);
    f.discovery.selected_target_paths = std::vector<fs::path>{f.project / "AGENTS.md"};
    write(f.project / "CLAUDE.md", "<!-- AGENTTRACE:BEGN -->\n<!-- AGENTTRACE:EDN -->");
    const auto one = f.plan();
    REQUIRE(one.valid && one.files.size() == 1 && one.files[0].path.filename() == "AGENTS.md");
    REQUIRE(!one.plan_token.empty() && one.plan_token == one.plan_sha256 && one.authorized_target_paths.size() == 1);
    auto options = confirmed(); options.expected_plan_token = "wrong-preview-token";
    REQUIRE(RuleSync(f.state).apply(one, options).conflict && !fs::exists(f.state));
    auto forged = one; forged.files[0].path = f.project / "CLAUDE.md";
    options.expected_plan_token = one.plan_token;
    REQUIRE(RuleSync(f.state).apply(forged, options).conflict && !fs::exists(f.state));
    auto other = f.discovery; other.selected_target_paths = std::vector<fs::path>{f.project / "GEMINI.md"};
    const auto different_preview = make_sync_plan(other, {{"different", "new rules"}});
    REQUIRE(RuleSync(f.state).apply(different_preview, options).conflict && !fs::exists(f.state));
    const auto untouched = read(f.project / "CLAUDE.md");
    REQUIRE(RuleSync(f.state).apply(one, options).success);
    REQUIRE(read(f.project / "CLAUDE.md") == untouched);
    other.selected_target_paths = std::vector<fs::path>{f.base / "outside" / "AGENTS.md"};
    REQUIRE(!make_sync_plan(other, fragments).valid);
    other.selected_target_paths = std::vector<fs::path>{f.project / ".clinerules/manual.md"};
    write(f.project / ".clinerules/manual.md", "unapproved cline");
    REQUIRE(!make_sync_plan(other, fragments).valid);
    other.selected_target_paths = std::vector<fs::path>{f.project / ".cursorrules"};
    rejects([&] { make_sync_plan(other, fragments); });
}
void RuleSyncUnitTest::direct_edit() {
    const std::string bom = "\xef\xbb\xbf";
    REQUIRE(editable_text(bom + "a\r\nb\n") == std::string("a\nb\n"));
    REQUIRE(!editable_text("\xff\xfe") && !editable_text(std::string("a\0b", 3)) && !editable_text("\xc3"));
    REQUIRE(merge_edited_text(bom + "a\r\nb\r\nc", "a\nX\nY\nc") == bom + "a\r\nX\r\nY\r\nc");
    REQUIRE(merge_edited_text("a\nb\r\nc\n", "a\nb\nc\nd") == "a\nb\r\nc\nd"); // Mixed endings stay as they were.
    REQUIRE(merge_edited_text("", "new\n") == "new\n" && merge_edited_text("a\r\n", "").empty());
    std::mt19937 random(0x5eed);
    const std::vector<std::string> pieces = {"a\n", "b\r\n", "\n", "\r\n", u8"中\r\n", "c"};
    for (int trial = 0; trial < 400; ++trial) {
        std::string original = trial % 3 ? "" : bom, edited;
        for (auto i = random() % 9; i > 0; --i) original += pieces[random() % pieces.size()];
        REQUIRE(merge_edited_text(original, *editable_text(original)) == original);
        for (auto i = random() % 9; i > 0; --i) edited += *editable_text(pieces[random() % pieces.size()]);
        REQUIRE(editable_text(merge_edited_text(original, edited)) == edited);
    }

    Fixture f; RuleSync engine(f.state);
    const auto target = f.project / "AGENTS.md", other = f.project / "CLAUDE.md";
    auto options = f.discovery; options.selected_target_paths = std::vector<fs::path>{target};
    std::string large;
    for (int i = 0; i < 3000; ++i) large += "rule " + std::to_string(i) + "\n"; // Beyond the minimal diff budget.
    const auto plan = make_edit_plan(options, large);
    REQUIRE(plan.valid && plan.files.size() == 1 && plan.files[0].hunks.size() == 1);
    const auto applied = engine.apply(plan, confirmed());
    REQUIRE(applied.success && read(target) == large && read(other) == f.second);
    REQUIRE(make_edit_plan(options, large).files.empty());
    const auto restore = engine.preview_restore_batch(applied.batch_id);
    REQUIRE(restore.valid && restore.files.at(0).hunks.at(0).old_count == 3000);
    REQUIRE(engine.restore_batch(applied.batch_id, restore, confirmed()).success && read(target) == f.first);

    rejects<DiffBudgetExceeded>([&]{make_edit_plan(options,std::string(100001,'\n'));});
    REQUIRE(read(target)==f.first);
    const auto stale = make_edit_plan(options, "mine\n");
    write(target, "theirs\n");
    REQUIRE(!engine.apply(stale, confirmed()).success && read(target) == "theirs\n");
    REQUIRE(!engine.apply(make_edit_plan(options, "<!-- AGENTTRACE:BEGIN -->\n"), confirmed()).success && read(target) == "theirs\n");
    options.selected_target_paths = std::vector<fs::path>{target, other};
    REQUIRE(!make_edit_plan(options, "x").valid);
    options.selected_target_paths = {};
    REQUIRE(!make_edit_plan(options, "x").valid);
    options.selected_target_paths = std::vector<fs::path>{f.project / "notes.md"};
    rejects([&] { make_edit_plan(options, "x"); });
    options.selected_target_paths = std::vector<fs::path>{target}; options.read_only_roots = {f.project};
    REQUIRE(!make_edit_plan(options, "x").valid);
}
void RuleSyncUnitTest::read_only_exceptions() {
    const auto protect_project = [](Fixture& f) {
        write(f.project / "sessions/chat.jsonl", "session\n"); write(f.base / "read-only-project", "");
        f.discovery.read_only_roots = f.discovery.rule_access_roots = {f.project};
    };
    {
        Fixture f; protect_project(f);
        const auto before = tree(f.project); const auto plan = f.plan();
        REQUIRE(plan.valid && plan.files.size() == 2 && plan.rule_exceptions.size() == 4);
        // Neither the plan alone nor access to another directory is enough.
        for (const auto& access : std::vector<std::vector<fs::path>>{{}, {f.base / "other"}, {f.project / "sessions"}})
            REQUIRE(RuleSync(f.state, {f.project}, access).apply(plan, confirmed()).conflict);
        REQUIRE(RuleSync(f.state).apply(plan, confirmed()).conflict);
        const RuleSync engine(f.state, {f.project}, {f.project});
        auto forged = plan; forged.rule_exceptions.push_back(f.project / "sessions/chat.jsonl");
        REQUIRE(!engine.apply(forged, confirmed()).success);
        forged = plan; forged.source_batch_id = "made-up";
        REQUIRE(!RuleSync(f.state, {f.project}).apply(forged, confirmed()).success);
        REQUIRE(tree(f.project) == before && !fs::exists(f.state));

        auto failing = confirmed(); failing.fail_after_index = 1;
        const auto failed = engine.apply(plan, failing);
        REQUIRE(!failed.success && failed.rolled_back && read(f.project / "AGENTS.md") == f.first && read(f.project / "CLAUDE.md") == f.second);
        const auto applied = engine.apply(plan, confirmed());
        REQUIRE(applied.success && read(f.project / "AGENTS.md") != f.first && read(f.project / "sessions/chat.jsonl") == "session\n");
        no_target_temps(f.project);
        // Undoing needs no new grant: the journal names the files this batch was allowed to write.
        const RuleSync strict(f.state, {f.project});
        const auto restore = strict.preview_restore_batch(applied.batch_id); REQUIRE(restore.valid);
        REQUIRE(strict.restore_batch(applied.batch_id, restore, confirmed()).success && read(f.project / "AGENTS.md") == f.first);
    }
    for (const auto stage : {TransactionStage::TempFlushed, TransactionStage::Replaced}) {
        Fixture f; protect_project(f); spawn_crash(f, stage, 0);
        const auto recovered = RuleSync(f.state, {f.project}).recover_interrupted_batches();
        REQUIRE(recovered.size() == 1 && recovered[0].recovered && !recovered[0].conflict);
        REQUIRE(read(f.project / "AGENTS.md") == f.first && read(f.project / "CLAUDE.md") == f.second); no_target_temps(f.project);
    }
    Fixture fresh; protect_project(fresh); fs::remove_all(fresh.project / ".github"); fs::remove(fresh.project / "GEMINI.md");
    REQUIRE(!fresh.plan().valid); // Would create a folder in the read-only tree.
    fresh.discovery.selected_target_paths = std::vector<fs::path>{fresh.project / "GEMINI.md"};
    const auto created = RuleSync(fresh.state, {fresh.project}, {fresh.project}).apply(fresh.plan(), confirmed());
    REQUIRE(created.success && fs::exists(fresh.project / "GEMINI.md"));
}
void RuleSyncUnitTest::diff_budgets_and_encoding_refusal() {
    DiffBudget budget;
    budget.max_bytes = 4; rejects([&] { diff_lines("123", "45", budget); });
    budget = {}; budget.max_lines = 3; rejects([&] { myers_diff("a\nb\n", "c\nd\n", 3, budget); });
    budget = {}; budget.max_edit_distance = 3; rejects([&] { diff_lines("a\nb\n", "c\nd\n", budget); });
    budget = {}; budget.max_trace_bytes = sizeof(int); rejects([&] { diff_lines("a", "b", budget); });
    std::string a, b;
    for (int i = 0; i < 600; ++i) { a += "old" + std::to_string(i) + "\n"; b += "new" + std::to_string(i) + "\n"; }
    rejects([&] { diff_lines(a, b); });
    Fixture f; f.discovery.diff_budget.max_edit_distance = 0;
    const auto over = f.plan();
    REQUIRE(!over.valid && !over.diagnostics.empty());
    REQUIRE(over.diagnostics[0].find("DiffBudgetExceeded") != std::string::npos);
    REQUIRE(!RuleSync(f.state).apply(over, confirmed()).success && !fs::exists(f.state));
    for (const auto& bytes : std::vector<std::string>{
        std::string("\xff\xfeX\0", 4), std::string("\xfe\xff\0X", 4), std::string("human\0tail", 10), "\xff"}) {
        const auto block = inspect_managed_block(bytes), dummy = inspect_managed_block("");
        REQUIRE(block.state == MarkerState::Malformed && dummy.state == MarkerState::Absent);
        const auto update = update_managed_block(bytes, "safe");
        REQUIRE(!update.writable && update.diagnostic.find("UnsupportedEncoding") != std::string::npos);
        write(f.project / "AGENTS.md", bytes); f.discovery.diff_budget = {};
        const auto invalid = f.plan();
        REQUIRE(!invalid.valid && !RuleSync(f.state).apply(invalid, confirmed()).success && !fs::exists(f.state));
    }
    REQUIRE(!update_managed_block("safe", std::string("rule\0binary", 11)).writable);
    rejects([] { compose_rules({{"binary", std::string("rule\0binary", 11)}}); });
    for (const auto& broken : std::vector<std::string>{
        "<!-- AGENTTRACE:BEGN -->\nx\n<!-- AGENTTRACE:EDN -->",
        "<!-- AGENTTRCE:BEGIN -->\nx\n<!-- AGENTTRCE:END -->",
        "<!-- AGENTTRACE:BE\nx\n<!-- AGENTTRACE:EN", "<!-- AGENT\nx\n<!-- AGEN",
        "<!-- AGENTTRACE:BEGIN -> inline <!-- AGENTTRACE:END ->",
        "<!- AGENTTRACE:BEGIN -->\nx\n<!- AGENTTRACE:END -->",
        "<!-- AGNETTRACE:BEGN -->\nx\n<!-- AGNETTRACE:END -->"}) {
        REQUIRE(inspect_managed_block(broken).state == MarkerState::Malformed);
        REQUIRE(!update_managed_block(broken, "safe").writable);
    }
    // Ordinary prose, generics and comments are not damaged markers.
    for (const std::string text : {"Return `List<AgentTask>` from the scheduler.", "See <AgentTool> docs", "if agentTokens < 5",
                                   "<!-- agent -->", "<!-- agents and tools -->", "AgentTrace: a local tool", "x < 5 in agent traces"}) {
        REQUIRE(inspect_managed_block(text).state == MarkerState::Absent);
        const auto update = update_managed_block(text + "\n", text);
        REQUIRE(update.writable && update_managed_block(update.bytes, text).bytes == update.bytes);
    }
    REQUIRE(compose_rules({{"a", "Keep x < 5.", 0}, {"b", "Prefer AgentTask objects. <!-- note -->", 1}}).find("AgentTask") != std::string::npos);
    rejects([] { compose_rules({{"x", "ok\n<!-- AGENTTRACE:BEGN -->"}}); });
    const auto h = myers_diff("one\n", "two\n");
    REQUIRE(unified_diff(h, "old", "new") == unified_diff("one\n", "two\n", "old", "new"));
}
void RuleSyncUnitTest::whole_batch_backups_and_temp_ownership() {
    Fixture f; RuleSync engine(f.state); const auto plan = f.plan(); auto options = confirmed();
    unsigned prepared = 0; fs::path foreign;
    options.checkpoint = [&](TransactionStage stage, std::size_t index) {
        if (stage != TransactionStage::Prepared) return;
        ++prepared;
        const auto batch = only_batch(f.state); const auto m = manifest(f.state, batch);
        REQUIRE(m["entries"].size() == plan.files.size());
        REQUIRE(fs::exists(f.state / "rules_journal" / batch / "plan.json"));
        for (std::size_t j = 0; j < plan.files.size(); ++j) {
            REQUIRE(read(plan.files[j].path) == plan.files[j].before_bytes);
            REQUIRE(read(f.state / "rules_journal" / batch / (std::to_string(j) + ".before")) == plan.files[j].before_bytes);
        }
        if (!index) {
            foreign = plan.files[0].path.parent_path() / fs::u8path(m["entries"][0]["temp"].get<std::string>());
            write(foreign, "foreign CREATE_NEW collision: must survive");
        }
    };
    const auto applied = engine.apply(plan, options);
    if (!applied.success) throw std::runtime_error(applied.diagnostic);
    REQUIRE(prepared == plan.files.size() && fs::exists(foreign));
    REQUIRE(read(foreign) == "foreign CREATE_NEW collision: must survive");
    const auto m = manifest(f.state, applied.batch_id);
    REQUIRE(fs::u8path(m["entries"][0]["temp"].get<std::string>()) != foreign.filename());
    fs::remove(foreign); no_target_temps(f.project);
    Fixture raced; RuleSync raced_engine(raced.state); const auto raced_plan = raced.plan();
    options.checkpoint = [&](TransactionStage stage, std::size_t index) {
        if (stage == TransactionStage::TempFlushed && !index) write(raced.project / "CLAUDE.md", "late external second-target edit");
    };
    const auto aborted = raced_engine.apply(raced_plan, options);
    REQUIRE(!aborted.success && aborted.conflict);
    REQUIRE(read(raced.project / "AGENTS.md") == raced.first);
    REQUIRE(read(raced.project / "CLAUDE.md") == "late external second-target edit");
}
void RuleSyncUnitTest::temp_tamper_and_actual_conflict_evidence() {
    for (bool replace_identity : {false, true}) {
        Fixture f; RuleSync engine(f.state); const auto plan = f.plan(); fs::path temp, original;
        auto options = confirmed();
        options.checkpoint = [&](TransactionStage stage, std::size_t index) {
            if (stage != TransactionStage::TempFlushed || index) return;
            const auto m = manifest(f.state, only_batch(f.state));
            temp = f.project / fs::u8path(m["entries"][0]["temp"].get<std::string>());
            if (replace_identity) {
                original = f.base / "original-owned-temp"; fs::rename(temp, original);
                write(temp, plan.files[0].after_bytes);
            } else write(temp, "external temp tamper");
        };
        const auto failed = engine.apply(plan, options);
        REQUIRE(!failed.success && failed.conflict && !failed.rolled_back);
        REQUIRE(read(f.project / "AGENTS.md") == f.first && read(f.project / "CLAUDE.md") == f.second);
        REQUIRE(fs::exists(temp));
        if (replace_identity) REQUIRE(fs::exists(original) && read(temp) == plan.files[0].after_bytes);
        else REQUIRE(read(temp) == "external temp tamper");
        const auto recovery = engine.recover_interrupted_batches();
        REQUIRE(recovery.size() == 1 && recovery[0].conflict && !recovery[0].recovered && fs::exists(temp));
    }
    Fixture f; RuleSync engine(f.state); auto options = confirmed();
    options.checkpoint = [&](TransactionStage stage, std::size_t index) {
        if (stage == TransactionStage::Replaced && !index) write(f.project / "AGENTS.md", "external post-replace edit");
    };
    const auto failed = engine.apply(f.plan(), options);
    REQUIRE(!failed.success && failed.conflict && !failed.rolled_back);
    REQUIRE(read(f.project / "AGENTS.md") == "external post-replace edit");
    const auto m = manifest(f.state, failed.batch_id);
    REQUIRE(m["state"] == "recovery_conflict");
    REQUIRE(m["entries"][0]["failure_observed_sha256"] == agenttrace::sha256("external post-replace edit"));
    REQUIRE(m["entries"][0].contains("actual_identity"));
}
void RuleSyncUnitTest::unknown_untrusted_and_retargeted_recovery() {
    for (int mode = 0; mode < 3; ++mode) {
        Fixture f; spawn_crash(f, TransactionStage::Prepared, 0);
        const auto batch = only_batch(f.state); auto m = manifest(f.state, batch);
        const auto before = tree(f.project);
        const auto outside = f.base / "outside" / "AGENTS.md"; write(outside, f.first);
        if (!mode) m["state"] = "unknown_future_state";
        else if (mode == 1) m["entries"][0]["status"] = "unknown_future_entry";
        else m["entries"][0]["path"] = outside.u8string();
        write(f.state / "rules_journal" / batch / "manifest.json", m.dump(2));
        const auto recovery = RuleSync(f.state).recover_interrupted_batches();
        REQUIRE(recovery.size() == 1 && recovery[0].conflict && !recovery[0].recovered);
        REQUIRE(tree(f.project) == before && read(outside) == f.first);
    }
    Fixture public_state; spawn_crash(public_state, TransactionStage::Prepared, 0);
#ifdef _WIN32
    PSECURITY_DESCRIPTOR descriptor = nullptr;
    REQUIRE(ConvertStringSecurityDescriptorToSecurityDescriptorW(L"D:P(A;OICI;FA;;;WD)", SDDL_REVISION_1, &descriptor, nullptr) != 0);
    const auto changed = SetFileSecurityW(public_state.state.c_str(), DACL_SECURITY_INFORMATION | PROTECTED_DACL_SECURITY_INFORMATION, descriptor);
    LocalFree(descriptor); REQUIRE(changed != 0);
#else
    fs::permissions(public_state.state, fs::perms::owner_all | fs::perms::group_read, fs::perm_options::replace);
#endif
    const auto before = tree(public_state.project);
    const auto refused = RuleSync(public_state.state).recover_interrupted_batches();
    REQUIRE(refused.size() == 1 && refused[0].conflict && tree(public_state.project) == before);
}
void RuleSyncUnitTest::protected_trailing_roots_and_restore() {
    {
        Fixture f; const auto logs = f.base / "logs"; write(logs / "AGENTS.md", "read-only synthetic source tree");
        DiscoveryOptions discovery; discovery.project_roots = {logs};
        discovery.selected_target_paths = std::vector<fs::path>{logs / "AGENTS.md"};
        const auto plan = make_sync_plan(discovery, fragments);
#ifdef _WIN32
        const auto spelled = fs::path(logs.native() + L"\\");
        REQUIRE(spelled.native().find(L"\\logs\\") != std::wstring::npos);
#else
        const auto spelled = fs::path(logs.native() + "/");
        REQUIRE(spelled.native().find("/logs/") != std::string::npos);
#endif
        const auto before = tree(logs);
        REQUIRE(plan.valid && RuleSync(f.state, {spelled}).apply(plan, confirmed()).conflict);
        REQUIRE(tree(logs) == before && !fs::exists(f.state));
    }
    for (const std::string suffix : {"/", "\\", "//"}) {
        Fixture f; const auto plan = f.plan(); const auto before = tree(f.project);
        const auto root = fs::u8path(f.project.u8string() + suffix);
        const auto refused = RuleSync(f.state, {root}).apply(plan, confirmed());
        REQUIRE(!refused.success && refused.conflict && !fs::exists(f.state) && tree(f.project) == before);
        auto discovery = f.discovery; discovery.read_only_roots = {root};
        const auto protected_plan = make_sync_plan(discovery, fragments);
        REQUIRE(!protected_plan.valid && protected_plan.files.empty());
    }
    Fixture restore; RuleSync engine(restore.state);
    const auto applied = engine.apply(restore.plan(), confirmed()); REQUIRE(applied.success);
    const auto preview = engine.preview_restore_batch(applied.batch_id); REQUIRE(preview.valid);
    const auto before = tree(restore.project);
    const auto refused = RuleSync(restore.state, {fs::u8path(restore.project.u8string() + "/")}).restore_batch(applied.batch_id, preview, confirmed());
    REQUIRE(!refused.success && refused.conflict && tree(restore.project) == before);
#ifndef _WIN32
    Fixture alias; const auto alias_path = alias.base / "read-only-alias";
    fs::create_directory_symlink(alias.project, alias_path);
    const auto original = tree(alias.project);
    REQUIRE(RuleSync(alias.state, {alias_path}).apply(alias.plan(), confirmed()).conflict);
    REQUIRE(tree(alias.project) == original && !fs::exists(alias.state));
#endif
}
#ifdef _WIN32
void make_test_junction(const fs::path& link, const fs::path& target) {
    fs::create_directory(link);
    const std::wstring substitute = L"\\??\\" + target.native(), print = target.native();
    struct JunctionHeader { DWORD tag; WORD length, reserved, sub_offset, sub_length, print_offset, print_length; };
    const auto path_bytes = (substitute.size() + print.size() + 2) * sizeof(wchar_t);
    std::vector<unsigned char> buffer(sizeof(JunctionHeader) + path_bytes, 0);
    JunctionHeader header{IO_REPARSE_TAG_MOUNT_POINT, static_cast<WORD>(8 + path_bytes), 0, 0,
        static_cast<WORD>(substitute.size() * sizeof(wchar_t)), static_cast<WORD>((substitute.size() + 1) * sizeof(wchar_t)),
        static_cast<WORD>(print.size() * sizeof(wchar_t))};
    std::memcpy(buffer.data(), &header, sizeof(header));
    std::memcpy(buffer.data() + sizeof(header), substitute.c_str(), (substitute.size() + 1) * sizeof(wchar_t));
    std::memcpy(buffer.data() + sizeof(header) + header.print_offset, print.c_str(), (print.size() + 1) * sizeof(wchar_t));
    const HANDLE h = CreateFileW(link.c_str(), GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
        FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    REQUIRE(h != INVALID_HANDLE_VALUE); DWORD returned = 0;
    const auto ok = DeviceIoControl(h, FSCTL_SET_REPARSE_POINT, buffer.data(), static_cast<DWORD>(buffer.size()), nullptr, 0, &returned, nullptr);
    const auto error = GetLastError(); CloseHandle(h);
    if (!ok) throw std::runtime_error("NTFS test junction creation failed: " + std::to_string(error));
}
void RuleSyncUnitTest::windows_case_alias_device_and_reparse() {
    Fixture f; const auto plan = f.plan(); const auto before = tree(f.project);
    auto upper = f.project.native(); CharUpperBuffW(upper.data(), static_cast<DWORD>(upper.size()));
    const auto refused = RuleSync(f.state, {fs::path(upper + L"\\")}).apply(plan, confirmed());
    REQUIRE(!refused.success && refused.conflict && tree(f.project) == before && !fs::exists(f.state));
    for (const auto& root : {fs::path(L"\\\\server\\share\\logs\\"), fs::path(L"\\\\?\\C:\\logs\\"),
                             fs::path(L"\\\\.\\C:\\logs\\"), fs::path(L"C:logs"), fs::path(L"\\??\\C:\\logs")})
        rejects([&] { RuleSync unsafe(root); });
    auto selected = f.discovery;
    for (const auto& p : {f.project / "AGENTS.md.", f.project / "AGENTS.md ", f.project / "AGENTS.md:stream",
                         f.base / "PROJEC~1" / "AGENTS.md"}) {
        selected.selected_target_paths = std::vector<fs::path>{p};
        rejects([&] { make_sync_plan(selected, fragments); });
    }
    std::vector<wchar_t> short_name(32768);
    const auto count = GetShortPathNameW(f.project.c_str(), short_name.data(), static_cast<DWORD>(short_name.size()));
    REQUIRE(count > 0 && count < short_name.size());
    const auto short_path = fs::path(short_name.data());
    if (short_path.native().find(L'~') != std::wstring::npos)
        REQUIRE(RuleSync(f.state, {short_path}).apply(plan, confirmed()).conflict);
    const auto link = f.base / "junction-alias"; make_test_junction(link, f.project);
    REQUIRE((GetFileAttributesW(link.c_str()) & FILE_ATTRIBUTE_REPARSE_POINT) != 0);
    auto discovery = f.discovery; discovery.project_roots = {link};
    discovery.selected_target_paths = std::vector<fs::path>{link / "AGENTS.md"};
    rejects([&] { make_sync_plan(discovery, fragments); });
    REQUIRE(RuleSync(f.state, {link}).apply(plan, confirmed()).conflict);
    REQUIRE(tree(f.project) == before && !fs::exists(f.state));
    REQUIRE(RemoveDirectoryW(link.c_str()) != 0);
    std::cout << "  NTFS case-insensitive roots, trailing separators, aliases, UNC/devices and real junctions refused\n";
}
#endif
void RuleSyncUnitTest::native_atomic_visibility() {
    Fixture f; RuleSync engine(f.state);
#ifdef _WIN32
    std::vector<wchar_t> volume(32768), filesystem(128);
    REQUIRE(GetVolumePathNameW(f.base.c_str(), volume.data(), static_cast<DWORD>(volume.size())) != 0);
    REQUIRE(GetVolumeInformationW(volume.data(), nullptr, 0, nullptr, nullptr, nullptr, filesystem.data(), static_cast<DWORD>(filesystem.size())) != 0);
    REQUIRE(std::wstring(filesystem.data()) == L"NTFS");
    std::cout << "  Windows filesystem: NTFS; ReplaceFileW/MoveFileExW exercised\n";
#endif
    const std::string big_a(64 * 1024, 'A'), big_b(64 * 1024, 'B');
    const auto a_bytes = update_managed_block(f.first, big_a).bytes, b_bytes = update_managed_block(f.first, big_b).bytes;
    const auto target = f.project / "AGENTS.md";
    std::atomic<bool> done{false}; std::atomic<unsigned> observations{0}, invalid{0}, read_errors{0}, native_error{0}, first_other_error{0}, invalid_content{0};
    std::thread reader([&] {
        while (!done.load()) {
            std::string bytes;
#ifdef _WIN32
            const HANDLE handle = CreateFileW(target.c_str(), GENERIC_READ,
                FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
            if (handle == INVALID_HANDLE_VALUE) {
                const auto error = GetLastError(); native_error = error; ++read_errors;
                // ReplaceFileW can briefly reject a new open or hide the name; retry.
                // Atomic visibility here means every successful snapshot has all old or all new bytes.
                if (error != ERROR_SHARING_VIOLATION && error != ERROR_FILE_NOT_FOUND) {
                    first_other_error = error; ++invalid;
                }
                continue;
            }
            std::vector<char> buffer(512 * 1024); DWORD count = 0;
            const BOOL ok = ReadFile(handle, buffer.data(), static_cast<DWORD>(buffer.size()), &count, nullptr);
            const auto error = ok ? ERROR_SUCCESS : GetLastError(); CloseHandle(handle);
            if (!ok) { native_error = error; ++read_errors; ++invalid; continue; }
            bytes.assign(buffer.data(), count);
#else
            std::ifstream input(target, std::ios::binary);
            if (!input) { ++invalid; continue; }
            bytes.assign(std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>());
#endif
            if (bytes != f.first && bytes != a_bytes && bytes != b_bytes) { ++invalid; ++invalid_content; }
            ++observations;
        }
    });
    std::string error;
    try {
        for (int i = 0; i < 8; ++i) {
            const auto p = make_sync_plan(f.discovery, {{"large", i % 2 ? big_b : big_a}});
            const auto r = engine.apply(p, confirmed());
            if (!r.success) throw std::runtime_error(r.diagnostic);
        }
    } catch (const std::exception& e) { error = e.what(); }
    done = true; reader.join();
    if (!error.empty()) throw std::runtime_error(error);
    if (invalid) std::cerr << "atomic observations=" << observations << " invalid=" << invalid << " read_errors=" << read_errors << " native_error=" << native_error << " other_error=" << first_other_error << " invalid_content=" << invalid_content << std::endl;
    REQUIRE(observations > 0 && invalid == 0);
    REQUIRE(read(target) == b_bytes);
#ifdef _WIN32
    std::cout << "  NTFS successful snapshots intact; transient new-open retries (errors 2/32)=" << read_errors << "\n";
#endif
    no_target_temps(f.project);
}
#ifdef _WIN32
void RuleSyncUnitTest::windows_handle_conflict() {
    Fixture f; const auto plan = f.plan(); RuleSync engine(f.state);
    for (const auto index : {0u, 1u}) {
        const auto p = plan.files[index].path;
        const HANDLE held = CreateFileW(p.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                         nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        REQUIRE(held != INVALID_HANDLE_VALUE);
        const auto rejected = engine.apply(plan, confirmed()); CloseHandle(held);
        if (rejected.success || !rejected.rolled_back) throw std::runtime_error("handle conflict: " + rejected.diagnostic);
        REQUIRE(!rejected.success && rejected.rolled_back && rejected.conflict);
        REQUIRE(rejected.diagnostic.find("ReplaceFileW") != std::string::npos);
        REQUIRE(read(f.project / "AGENTS.md") == f.first && read(f.project / "CLAUDE.md") == f.second);
        no_target_temps(f.project);
    }
    std::cout << "  Windows occupied handles: both first/second target rejected; reverse rollback passed\n";
}
#endif
} // namespace

void add_rule_tests(agenttrace::testing::TestRunner& runner) { runner.add<RuleSyncUnitTest>(); }

#ifdef _WIN32
// The crash tests restart this program; such a child applies one sync and dies half-way.
void run_rule_crash_child() {
    const DWORD count = GetEnvironmentVariableW(L"AGENTTRACE_RULES_TEST_CRASH_DIR", nullptr, 0);
    if (count) {
        std::vector<wchar_t> path(count), stage(32), index(32);
        GetEnvironmentVariableW(L"AGENTTRACE_RULES_TEST_CRASH_DIR", path.data(), count);
        GetEnvironmentVariableW(L"AGENTTRACE_RULES_TEST_CRASH_STAGE", stage.data(), static_cast<DWORD>(stage.size()));
        GetEnvironmentVariableW(L"AGENTTRACE_RULES_TEST_CRASH_INDEX", index.data(), static_cast<DWORD>(index.size()));
        crash_child(fs::path(path.data()), static_cast<TransactionStage>(std::wcstol(stage.data(), nullptr, 10)), std::wcstoul(index.data(), nullptr, 10));
    }
}
#endif
