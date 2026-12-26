#include "unit_test_framework.hpp"
#include "../apps/gui/gui_editor.hpp"
#include <initializer_list>
#include <string>

namespace {
using namespace agenttrace::gui;

// Drives the rule file editor with real ImGui input events, but without a window.
class EditorUnitTest : public agenttrace::testing::UnitTestCase {
public:
    std::string name() const override { return "EditorUnitTest"; }
    std::string suite() const override { return "editor"; }
protected:
    void set_up() override {
        ImGui::CreateContext();
        auto& io = ImGui::GetIO();
        io.IniFilename = nullptr;
        io.LogFilename = nullptr;
        io.DisplaySize = {800, 600};
        io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
        io.Fonts->AddFontDefault();
        unsigned char* pixels = nullptr;
        int width = 0, height = 0;
        io.Fonts->GetTexDataAsRGBA32(&pixels, &width, &height);
        theme::fonts = {};
        theme::apply("light", 1);
        text.clear();
        state = {};
        read_only = false;
    }
    void tear_down() override { ImGui::DestroyContext(); }
    void run() override {
        test("Markdown is split into colored runs", &EditorUnitTest::markdown);
        test("typing, new lines, undo and Escape", &EditorUnitTest::typing);
        test("caret, paging and scrolling in a long file", &EditorUnitTest::navigation);
        test("UTF-8 selection, deletion, undo, reloading and a full buffer", &EditorUnitTest::utf8_boundaries);
        test("read-only text cannot be changed", &EditorUnitTest::read_only_text);
        test("a one megabyte file stays usable", &EditorUnitTest::large_file);
    }
private:
    std::string text;
    widgets::EditorState state;
    bool read_only = false;
    ImVec2 scroll;

    bool frame() {
        auto& io = ImGui::GetIO();
        io.DeltaTime = 1.f / 60;
        ImGui::NewFrame();
        ImGui::SetNextWindowPos({0, 0});
        ImGui::SetNextWindowSize(io.DisplaySize);
        ImGui::Begin("test", nullptr, ImGuiWindowFlags_NoDecoration);
        ImGui::SetCursorScreenPos({20, 20});
        const bool changed = widgets::text_editor("editor", text, read_only, {500, 300}, state, 1);
        for (auto* window : ImGui::GetCurrentContext()->Windows)
            if (std::string(window->Name).find("##view") != std::string::npos && std::string(window->Name).find("##text") == std::string::npos)
                scroll = window->Scroll;
        ImGui::End();
        ImGui::Render();
        return changed;
    }
    void click(float x, float y) {
        auto& io = ImGui::GetIO();
        io.AddMousePosEvent(x, y); frame();
        io.AddMouseButtonEvent(0, true); frame();
        io.AddMouseButtonEvent(0, false); frame(); frame();
    }
    void press(ImGuiKey key, std::initializer_list<ImGuiKey> modifiers = {}) {
        auto& io = ImGui::GetIO();
        for (const auto modifier : modifiers) io.AddKeyEvent(modifier, true);
        io.AddKeyEvent(key, true); frame();
        io.AddKeyEvent(key, false);
        for (const auto modifier : modifiers) io.AddKeyEvent(modifier, false);
        frame(); frame();
    }
    void type(const char* utf8) { ImGui::GetIO().AddInputCharactersUTF8(utf8); frame(); frame(); }

    void markdown() {
        const auto& p = theme::palette();
        for (const std::string line : {"", "   ", "# Title", "#tag", "- item `code` rest", "12. step", "1.5 ratio", "a `b", "``", "> quote",
                                       "<!-- AGENTTRACE:BEGIN -->", "**bold** `x``y`", u8"- 中文 `代码`"}) {
            std::string joined;
            for (const auto& run : widgets::markdown_runs(line, false)) joined += run.text;
            REQUIRE(joined == line);
        }
        REQUIRE(widgets::markdown_runs("## Title", false).at(0).color == p.accent_ink);
        REQUIRE(widgets::markdown_runs("#tag", false).at(0).color == p.ink);
        REQUIRE(widgets::markdown_runs("# Title", true).at(0).color == p.green);
        const auto runs = widgets::markdown_runs("- a `b` c", false);
        REQUIRE(runs.size() == 4 && runs[0].text == "-" && runs[2].text == "`b`" && runs[2].color == p.green);
        text = "one\n```\n# code\n```\n# title\n";
        frame();
        REQUIRE(state.lines == (std::vector<int>{0, 4, 8, 15, 19, 27}));
        REQUIRE(state.code == (std::vector<bool>{false, true, true, true, false, false}));
    }
    void typing() {
        click(300, 200);
        type(u8"规则 A");
        press(ImGuiKey_Enter);
        type("b");
        press(ImGuiKey_Tab);
        REQUIRE(text == u8"规则 A\nb\t");
        REQUIRE(state.caret == int(text.size()) && state.lines.size() == 2);
        press(ImGuiKey_Z, {ImGuiMod_Ctrl});
        REQUIRE(text != u8"规则 A\nb\t");
        press(ImGuiKey_Y, {ImGuiMod_Ctrl});
        REQUIRE(text == u8"规则 A\nb\t");
        press(ImGuiKey_Escape);
        REQUIRE(text == u8"规则 A\nb\t"); // ImGui alone would have restored the empty text.
        type("ignored");
        REQUIRE(text == u8"规则 A\nb\t");
    }
    void navigation() {
        for (int i = 0; i < 400; ++i) text += "line " + std::to_string(i) + (i == 200 ? std::string(300, 'w') : "") + "\n";
        frame();
        click(200, 40);
        const int start = state.line_of(state.caret);
        REQUIRE(start <= 2 && scroll.y == 0);
        press(ImGuiKey_PageDown);
        const int page = state.line_of(state.caret) - start;
        REQUIRE(page > 5 && page < 40);
        press(ImGuiKey_PageDown, {ImGuiMod_Shift});
        REQUIRE(state.line_of(state.caret) == start + 2 * page && state.line_of(state.anchor) == start + page);
        REQUIRE(scroll.y > 0);
        press(ImGuiKey_PageUp);
        press(ImGuiKey_PageUp);
        REQUIRE(state.line_of(state.caret) == start && state.anchor == state.caret);
        press(ImGuiKey_End, {ImGuiMod_Ctrl});
        REQUIRE(state.caret == int(text.size()) && scroll.y > 400 * ImGui::GetFontSize() - 300);
        press(ImGuiKey_PageDown);
        REQUIRE(state.caret == int(text.size()));
        press(ImGuiKey_Home, {ImGuiMod_Ctrl});
        REQUIRE(state.caret == 0 && scroll.y == 0 && scroll.x == 0);
        while (state.line_of(state.caret) < 200) press(ImGuiKey_DownArrow);
        press(ImGuiKey_End);
        REQUIRE(scroll.x > 0);
        press(ImGuiKey_Home);
        REQUIRE(scroll.x == 0);
    }
    void utf8_boundaries() {
        click(200,40);
        type(u8"甲乙丙");
        press(ImGuiKey_LeftArrow,{ImGuiMod_Shift});
        REQUIRE(state.caret==6&&state.anchor==9);
        press(ImGuiKey_Backspace);REQUIRE(text==u8"甲乙"&&state.caret==6);
        press(ImGuiKey_Z,{ImGuiMod_Ctrl});REQUIRE(text==u8"甲乙丙");
        press(ImGuiKey_Y,{ImGuiMod_Ctrl});REQUIRE(text==u8"甲乙");
        press(ImGuiKey_Enter);type(u8"末");press(ImGuiKey_Backspace);
        REQUIRE(text==u8"甲乙\n"&&state.lines.size()==2);
        press(ImGuiKey_Backspace);REQUIRE(text==u8"甲乙"&&state.caret==6);
        press(ImGuiKey_A,{ImGuiMod_Ctrl});press(ImGuiKey_Delete);
        REQUIRE(text.empty()&&state.caret==0&&state.lines.size()==1);
        type("a\nb\nc");text.clear();frame();frame();
        REQUIRE(text.empty()&&state.lines.size()==1);
        text.assign(max_rule_file_bytes-1,'a');frame();frame();
        press(ImGuiKey_End,{ImGuiMod_Ctrl});type(u8"字");
        REQUIRE(text.size()==max_rule_file_bytes-1&&text.back()=='a'&&state.limit_reached);
        type("x");REQUIRE(text.size()==max_rule_file_bytes&&text.back()=='x'&&!state.limit_reached);
        REQUIRE(ImGui::GetDrawData()->TotalVtxCount<20000);
    }
    void read_only_text() {
        text = "fixed\n";
        read_only = true;
        click(200, 40);
        type("x");
        press(ImGuiKey_Backspace);
        press(ImGuiKey_Enter);
        REQUIRE(text == "fixed\n");
    }
    void large_file() {
        while (text.size() < 1000000) text += u8"- 一行普通的规则正文 with `code`\n";
        const auto before = text.size();
        frame();
        click(200, 40);
        press(ImGuiKey_End, {ImGuiMod_Ctrl});
        type("z");
        REQUIRE(text.size() == before + 1 && text.back() == 'z');
        // Only visible lines are drawn, so the size of the file does not matter.
        REQUIRE(ImGui::GetDrawData()->TotalVtxCount < 20000);
    }
};
} // namespace

void add_editor_tests(agenttrace::testing::TestRunner& runner) { runner.add<EditorUnitTest>(); }
