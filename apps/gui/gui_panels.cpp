#include "gui_panels.hpp"

#include "imgui.h"
#include "win_dialogs.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <exception>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace agenttrace::gui {
namespace {

constexpr ImU32 col_ink = IM_COL32(232, 239, 251, 255);
constexpr ImU32 col_muted = IM_COL32(153, 173, 201, 255);
constexpr ImU32 col_dim = IM_COL32(108, 128, 158, 255);
constexpr ImU32 col_mint = IM_COL32(92, 222, 199, 255);
constexpr ImU32 col_blue = IM_COL32(137, 182, 255, 255);
constexpr ImU32 col_amber = IM_COL32(242, 189, 105, 255);
constexpr ImU32 col_rose = IM_COL32(246, 143, 152, 255);
constexpr ImU32 col_panel = IM_COL32(21, 33, 54, 255);
constexpr ImU32 col_panel_deep = IM_COL32(12, 21, 36, 255);
constexpr ImU32 col_border = IM_COL32(48, 68, 99, 255);
constexpr ImU32 col_selected = IM_COL32(38, 75, 108, 255);
constexpr ImU32 col_hover = IM_COL32(33, 57, 86, 255);
constexpr ImU32 col_primary = IM_COL32(40, 130, 148, 255);
constexpr ImU32 col_primary_hover = IM_COL32(54, 155, 172, 255);
constexpr ImU32 col_primary_active = IM_COL32(32, 108, 126, 255);
constexpr ImU32 col_secondary = IM_COL32(38, 58, 88, 255);
constexpr ImU32 col_secondary_hover = IM_COL32(52, 78, 116, 255);
constexpr ImU32 col_secondary_active = IM_COL32(31, 48, 74, 255);
constexpr ImU32 col_danger = IM_COL32(120, 48, 62, 255);
constexpr ImU32 col_danger_hover = IM_COL32(152, 62, 78, 255);
constexpr ImU32 col_danger_active = IM_COL32(96, 38, 50, 255);
constexpr ImU32 col_add_bg = IM_COL32(22, 78, 58, 255);
constexpr ImU32 col_add_fg = IM_COL32(170, 242, 200, 255);
constexpr ImU32 col_del_bg = IM_COL32(88, 35, 45, 255);
constexpr ImU32 col_del_fg = IM_COL32(255, 180, 186, 255);
constexpr ImU32 col_meta_bg = IM_COL32(24, 41, 68, 255);

ImU32 with_alpha(ImU32 color, int alpha) {
    return (color & 0x00FFFFFFu) | (static_cast<ImU32>(alpha & 0xFF) << 24);
}

float ui_scale() {
    return ImGui::GetFontSize() / 17.0f;
}

void text_color(ImU32 color, const char* text) {
    ImGui::PushStyleColor(ImGuiCol_Text, color);
    ImGui::TextUnformatted(text);
    ImGui::PopStyleColor();
}

void text_color_str(ImU32 color, const std::string& text) {
    text_color(color, text.c_str());
}

void wrapped_text(ImU32 color, const char* text) {
    ImGui::PushStyleColor(ImGuiCol_Text, color);
    ImGui::PushTextWrapPos(0.0f);
    ImGui::TextUnformatted(text);
    ImGui::PopTextWrapPos();
    ImGui::PopStyleColor();
}

void wrapped_str(ImU32 color, const std::string& text) {
    wrapped_text(color, text.c_str());
}

std::string fit_text(const std::string& text, float max_width) {
    if (max_width <= 0.0f) return {};
    if (ImGui::CalcTextSize(text.c_str()).x <= max_width) return text;
    const char* ellipsis = "...";
    const float ellipsis_width = ImGui::CalcTextSize(ellipsis).x;
    if (max_width <= ellipsis_width) return ellipsis;
    std::vector<std::size_t> cuts;
    cuts.push_back(0);
    for (std::size_t i = 0; i < text.size();) {
        const unsigned char byte = static_cast<unsigned char>(text[i]);
        std::size_t length = 1;
        if ((byte & 0x80) == 0) length = 1;
        else if ((byte & 0xE0) == 0xC0) length = 2;
        else if ((byte & 0xF0) == 0xE0) length = 3;
        else if ((byte & 0xF8) == 0xF0) length = 4;
        if (i + length > text.size()) length = text.size() - i;
        i += length;
        cuts.push_back(i);
    }
    std::size_t best = 0;
    for (std::size_t index = 1; index < cuts.size(); ++index) {
        const char* begin = text.c_str();
        const char* end = begin + cuts[index];
        const float width = ImGui::CalcTextSize(begin, end).x + ellipsis_width;
        if (width <= max_width) best = index;
        else break;
    }
    return text.substr(0, cuts[best]) + ellipsis;
}

std::string format_bytes(std::uintmax_t bytes) {
    char buffer[64];
    if (bytes < 1024) {
        std::snprintf(buffer, sizeof(buffer), "%llu B", static_cast<unsigned long long>(bytes));
    } else {
        const double kilobytes = static_cast<double>(bytes) / 1024.0;
        if (kilobytes < 1024.0) {
            std::snprintf(buffer, sizeof(buffer), "%.1f KB", kilobytes);
        } else {
            const double megabytes = kilobytes / 1024.0;
            if (megabytes < 1024.0) std::snprintf(buffer, sizeof(buffer), "%.1f MB", megabytes);
            else std::snprintf(buffer, sizeof(buffer), "%.2f GB", megabytes / 1024.0);
        }
    }
    return std::string(buffer);
}

std::string lower_ascii_copy(const std::string& input) {
    std::string output;
    output.reserve(input.size());
    for (const char ch : input) {
        const unsigned char byte = static_cast<unsigned char>(ch);
        if (byte >= 'A' && byte <= 'Z') output.push_back(static_cast<char>(byte + 32));
        else output.push_back(ch);
    }
    return output;
}

std::string trim_ascii_space(const std::string& text) {
    std::size_t begin = 0;
    std::size_t end = text.size();
    while (begin < end && (text[begin] == ' ' || text[begin] == '\t' || text[begin] == '\r' ||
                           text[begin] == '\n')) {
        ++begin;
    }
    while (end > begin && (text[end - 1] == ' ' || text[end - 1] == '\t' ||
                           text[end - 1] == '\r' || text[end - 1] == '\n')) {
        --end;
    }
    return text.substr(begin, end - begin);
}

// Makes NUL and other control bytes visible in diff rows so hidden suffixes
// cannot silently disappear. Backslash itself stays literal.
std::string escape_visible_text(const std::string& input) {
    static const char hex[] = "0123456789ABCDEF";
    std::string output;
    output.reserve(input.size());
    for (const unsigned char byte : input) {
        if (byte == 0) {
            output += "\\0";
        } else if (byte == '\t') {
            output += "\\t";
        } else if (byte == '\r') {
            output += "\\r";
        } else if (byte == '\n') {
            output += "\\n";
        } else if (byte < 0x20 || byte == 0x7F) {
            output += "\\x";
            output.push_back(hex[(byte >> 4) & 0x0F]);
            output.push_back(hex[byte & 0x0F]);
        } else {
            output.push_back(static_cast<char>(byte));
        }
    }
    return output;
}

int string_resize_callback(ImGuiInputTextCallbackData* data) {
    if (data->EventFlag == ImGuiInputTextFlags_CallbackResize) {
        std::string* value = static_cast<std::string*>(data->UserData);
        if (value != nullptr) {
            value->resize(static_cast<std::size_t>(data->BufTextLen));
            data->Buf = value->data();
        }
    }
    return 0;
}

bool input_text_string(const char* label, std::string& value, ImGuiInputTextFlags flags = 0) {
    if (value.capacity() < 32) value.reserve(64);
    const ImGuiInputTextFlags final_flags = flags | ImGuiInputTextFlags_CallbackResize;
    return ImGui::InputText(label, value.data(), value.capacity() + 1, final_flags,
                            string_resize_callback, &value);
}

bool input_text_with_hint_string(const char* label, const char* hint, std::string& value,
                                 ImGuiInputTextFlags flags = 0) {
    if (value.capacity() < 64) value.reserve(128);
    const ImGuiInputTextFlags final_flags = flags | ImGuiInputTextFlags_CallbackResize;
    return ImGui::InputTextWithHint(label, hint, value.data(), value.capacity() + 1, final_flags,
                                    string_resize_callback, &value);
}

bool input_text_multiline_string(const char* label, std::string& value, const ImVec2& size,
                                 ImGuiInputTextFlags flags = 0) {
    if (value.capacity() < 128) value.reserve(512);
    const ImGuiInputTextFlags final_flags = flags | ImGuiInputTextFlags_CallbackResize;
    return ImGui::InputTextMultiline(label, value.data(), value.capacity() + 1, size,
                                     final_flags, string_resize_callback, &value);
}

void draw_text_elided(ImDrawList* draw_list, const ImVec2& pos, ImU32 color, const std::string& text,
                      float max_width) {
    const std::string shown = fit_text(text, max_width);
    draw_list->AddText(pos, color, shown.c_str());
}

ImVec2 draw_badge_at(ImDrawList* draw_list, const ImVec2& pos, const char* label, ImU32 color) {
    const ImVec2 text_size = ImGui::CalcTextSize(label);
    const float s = ui_scale();
    const ImVec2 pad(6.0f * s, 2.0f * s);
    const ImVec2 size(text_size.x + pad.x * 2.0f, text_size.y + pad.y * 2.0f);
    draw_list->AddRectFilled(pos, ImVec2(pos.x + size.x, pos.y + size.y), with_alpha(color, 42),
                             size.y * 0.45f);
    draw_list->AddRect(pos, ImVec2(pos.x + size.x, pos.y + size.y), with_alpha(color, 110),
                       size.y * 0.45f, 0, 1.0f);
    draw_list->AddText(ImVec2(pos.x + pad.x, pos.y + pad.y), color, label);
    return size;
}

void badge(const char* label, ImU32 color) {
    const ImVec2 pos = ImGui::GetCursorScreenPos();
    const ImVec2 size = draw_badge_at(ImGui::GetWindowDrawList(), pos, label, color);
    ImGui::Dummy(size);
}

ImU32 source_color(AgentSourceKind kind) {
    switch (kind) {
    case AgentSourceKind::desktop_ide: return col_blue;
    case AgentSourceKind::vscode_plugin: return col_mint;
    case AgentSourceKind::cli: return col_amber;
    case AgentSourceKind::manual_import: return col_muted;
    }
    return col_muted;
}

ImU32 evidence_color(EvidenceStatus status) {
    switch (status) {
    case EvidenceStatus::write_success: return col_mint;
    case EvidenceStatus::write_failed: return col_rose;
    case EvidenceStatus::read_only: return col_muted;
    case EvidenceStatus::mention_only: return col_blue;
    case EvidenceStatus::unknown: return col_amber;
    }
    return col_amber;
}

ImU32 existence_color(DiskExistence existence) {
    switch (existence) {
    case DiskExistence::exists: return col_mint;
    case DiskExistence::missing: return col_rose;
    case DiskExistence::unknown: return col_amber;
    }
    return col_amber;
}

ImU32 tag_color(ManualTag tag) {
    switch (tag) {
    case ManualTag::none: return col_muted;
    case ManualTag::intermediate: return col_amber;
    case ManualTag::final_deliverable: return col_mint;
    }
    return col_muted;
}

ImU32 drift_color(RuleDriftStatus drift) {
    switch (drift) {
    case RuleDriftStatus::in_sync: return col_mint;
    case RuleDriftStatus::drifted: return col_amber;
    case RuleDriftStatus::missing: return col_blue;
    case RuleDriftStatus::unsupported: return col_muted;
    }
    return col_muted;
}

ImU32 stage_color(RuleSyncStage stage) {
    switch (stage) {
    case RuleSyncStage::idle: return col_muted;
    case RuleSyncStage::preview_ready: return col_blue;
    case RuleSyncStage::applied: return col_mint;
    case RuleSyncStage::rolled_back: return col_blue;
    case RuleSyncStage::failed: return col_rose;
    }
    return col_muted;
}

void section_title(const char* title) {
    const float s = ui_scale();
    const float line_height = ImGui::GetTextLineHeight();
    const ImVec2 pos = ImGui::GetCursorScreenPos();
    ImGui::GetWindowDrawList()->AddRectFilled(
        ImVec2(pos.x, pos.y + line_height * 0.12f),
        ImVec2(pos.x + 3.0f * s, pos.y + line_height * 0.88f), col_mint, 1.5f * s);
    ImGui::Indent(9.0f * s);
    text_color(col_ink, title);
    ImGui::Unindent(9.0f * s);
}

bool styled_button(const char* label, ImU32 base, ImU32 hovered, ImU32 active, bool enabled = true) {
    ImGui::PushStyleColor(ImGuiCol_Button, base);
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, hovered);
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, active);
    if (!enabled) ImGui::BeginDisabled(true);
    const bool pressed = ImGui::Button(label);
    if (!enabled) ImGui::EndDisabled();
    ImGui::PopStyleColor(3);
    return pressed && enabled;
}

bool primary_button(const char* label, bool enabled = true) {
    return styled_button(label, col_primary, col_primary_hover, col_primary_active, enabled);
}

bool secondary_button(const char* label, bool enabled = true) {
    return styled_button(label, col_secondary, col_secondary_hover, col_secondary_active, enabled);
}

bool danger_button(const char* label, bool enabled = true) {
    return styled_button(label, col_danger, col_danger_hover, col_danger_active, enabled);
}

bool small_secondary_button(const char* label, bool enabled = true) {
    const float s = ui_scale();
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(8.0f * s, 4.0f * s));
    const bool pressed = secondary_button(label, enabled);
    ImGui::PopStyleVar();
    return pressed;
}

bool chip_button(const char* label, bool active, ImU32 color) {
    const float s = ui_scale();
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(9.0f * s, 4.0f * s));
    const ImU32 base = active ? with_alpha(color, 140) : col_secondary;
    const ImU32 hovered = active ? with_alpha(color, 175) : col_secondary_hover;
    const ImU32 pressed = active ? with_alpha(color, 195) : col_secondary_active;
    const bool clicked = styled_button(label, base, hovered, pressed, true);
    ImGui::PopStyleVar();
    return clicked;
}

void draw_highlighted_text(ImDrawList* draw_list, const ImVec2& pos, ImU32 color, const std::string& text,
                           const std::string& keyword, float max_width) {
    if (max_width <= 0.0f) return;
    const std::string shown = fit_text(text, max_width);
    const std::string lowered_shown = lower_ascii_copy(shown);
    const std::string lowered_keyword = lower_ascii_copy(keyword);
    const std::size_t match = lowered_keyword.empty()
                                  ? std::string::npos
                                  : lowered_shown.find(lowered_keyword);
    if (match == std::string::npos) {
        draw_list->AddText(pos, color, shown.c_str());
        return;
    }
    const std::string prefix = shown.substr(0, match);
    const std::string matched = shown.substr(match, keyword.size());
    const std::string suffix = shown.substr(match + keyword.size());
    ImVec2 cursor = pos;
    if (!prefix.empty()) {
        draw_list->AddText(cursor, color, prefix.c_str());
        cursor.x += ImGui::CalcTextSize(prefix.c_str()).x;
    }
    const float match_width = ImGui::CalcTextSize(matched.c_str()).x;
    draw_list->AddRectFilled(ImVec2(cursor.x - 1.0f, cursor.y - 1.0f),
                             ImVec2(cursor.x + match_width + 1.0f,
                                    cursor.y + ImGui::GetTextLineHeight() + 1.0f),
                             with_alpha(col_amber, 96), 2.0f);
    draw_list->AddText(cursor, col_ink, matched.c_str());
    cursor.x += match_width;
    if (!suffix.empty()) draw_list->AddText(cursor, color, suffix.c_str());
}

void draw_diff_rows(const std::vector<DiffLine>& lines) {
    const float s = ui_scale();
    const float line_height = ImGui::GetTextLineHeight();
    const float row_height = line_height + 4.0f * s;
    ImDrawList* draw_list = ImGui::GetWindowDrawList();
    std::vector<std::string> shown;
    shown.reserve(lines.size());
    float max_width = 0.0f;
    for (const auto& line : lines) {
        const char* marker = "  ";
        if (line.kind == DiffLineKind::added) marker = "+ ";
        else if (line.kind == DiffLineKind::removed) marker = "- ";
        std::string text = std::string(marker) + escape_visible_text(line.text);
        max_width = std::max(max_width, ImGui::CalcTextSize(text.c_str()).x + 20.0f * s);
        shown.push_back(std::move(text));
    }
    float viewport_width = ImGui::GetContentRegionAvail().x;
    if (viewport_width < 20.0f * s) viewport_width = 20.0f * s;
    const float content_width = std::max(viewport_width, max_width);
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0.0f, 0.0f));
    for (std::size_t i = 0; i < lines.size(); ++i) {
        const DiffLine& line = lines[i];
        ImU32 foreground = col_muted;
        ImU32 background = 0;
        switch (line.kind) {
        case DiffLineKind::added:
            foreground = col_add_fg;
            background = col_add_bg;
            break;
        case DiffLineKind::removed:
            foreground = col_del_fg;
            background = col_del_bg;
            break;
        case DiffLineKind::context:
            foreground = col_muted;
            background = 0;
            break;
        case DiffLineKind::meta:
            foreground = col_blue;
            background = col_meta_bg;
            break;
        }
        const ImVec2 row_pos = ImGui::GetCursorScreenPos();
        if (background != 0) {
            draw_list->AddRectFilled(row_pos,
                                     ImVec2(row_pos.x + content_width, row_pos.y + row_height),
                                     background);
        }
        draw_list->AddText(ImVec2(row_pos.x + 8.0f * s, row_pos.y + 2.0f * s), foreground,
                           shown[i].c_str());
        ImGui::Dummy(ImVec2(content_width, row_height));
    }
    ImGui::PopStyleVar();
}

struct PanelStyle {
    int color_count = 0;

    void push_color(ImGuiCol index, ImU32 color) {
        ImGui::PushStyleColor(index, color);
        ++color_count;
    }

    PanelStyle() {
        push_color(ImGuiCol_FrameBg, IM_COL32(16, 27, 46, 255));
        push_color(ImGuiCol_FrameBgHovered, IM_COL32(25, 42, 68, 255));
        push_color(ImGuiCol_FrameBgActive, IM_COL32(31, 52, 82, 255));
        push_color(ImGuiCol_Border, col_border);
        push_color(ImGuiCol_Header, col_selected);
        push_color(ImGuiCol_HeaderHovered, IM_COL32(42, 80, 116, 255));
        push_color(ImGuiCol_HeaderActive, IM_COL32(46, 92, 130, 255));
        push_color(ImGuiCol_TableHeaderBg, IM_COL32(27, 42, 66, 255));
        push_color(ImGuiCol_TableRowBg, IM_COL32(20, 32, 52, 255));
        push_color(ImGuiCol_TableRowBgAlt, IM_COL32(24, 37, 60, 255));
        push_color(ImGuiCol_TableBorderStrong, col_border);
        push_color(ImGuiCol_TableBorderLight, IM_COL32(38, 55, 82, 255));
        push_color(ImGuiCol_Button, col_secondary);
        push_color(ImGuiCol_ButtonHovered, col_secondary_hover);
        push_color(ImGuiCol_ButtonActive, col_secondary_active);
        push_color(ImGuiCol_TextDisabled, col_dim);
        push_color(ImGuiCol_CheckMark, col_mint);
        push_color(ImGuiCol_PopupBg, IM_COL32(18, 30, 49, 250));
        push_color(ImGuiCol_ModalWindowDimBg, IM_COL32(6, 12, 22, 175));
        push_color(ImGuiCol_Separator, IM_COL32(43, 62, 91, 255));
        push_color(ImGuiCol_ScrollbarBg, IM_COL32(14, 24, 40, 255));
        push_color(ImGuiCol_ScrollbarGrab, IM_COL32(52, 76, 108, 255));
        push_color(ImGuiCol_ScrollbarGrabHovered, IM_COL32(68, 98, 136, 255));
        push_color(ImGuiCol_ScrollbarGrabActive, IM_COL32(80, 116, 158, 255));
        push_color(ImGuiCol_TitleBgActive, IM_COL32(26, 43, 70, 255));
    }

    ~PanelStyle() {
        if (color_count > 0) ImGui::PopStyleColor(color_count);
    }

    PanelStyle(const PanelStyle&) = delete;
    PanelStyle& operator=(const PanelStyle&) = delete;
};

} // namespace

const char* ui_extra_glyphs() noexcept {
    // Covers every non-ASCII character used by the panels and MockGuiBackend.
    return
        u8"、。「」一丁三上下不与业两个中临为也习二于互交产享人仅仍从他付令以件任优会但位体何作使例依侧保信"
        u8"修倒候值做停偿元充先入全共关其具内再冒写冲准出击分切划列则刚创删别到制刷前剔剪功加动助勾包化匹区"
        u8"半协单占即原去参叉及反发取受变口只可台右同名后向含启告命和响器四回因团围图在地均块境增声处备复外"
        u8"多大失夹套如始子字存学安完定实审容密对导封射将小少尚尝就局展工左差已布带常并序库废建开异式引弹强"
        u8"归当录形彩影往径待得循微徽必志快态性恢息情意感成或户所手打执扫批找承把护报拆拟择持指按捕换据授探"
        u8"接控描提插搜摘操支收改放效敏数整文断新方无日时明映是显暂更替最有未本权束条来板构果架查柱标栏校样"
        u8"核根格框案桌档梳检模次止正此步段比毕求汇沟没法注洗流测消添清源溯滚漂演灰点烟焦照片版牌物特状独环"
        u8"现理生用由界留的盖盘目直看真知短确磁示禁移程稿空突窗章端笔符等答筛签简算管类精系索约纯线组终结给"
        u8"络统绪续维编缺网置职联聚能脚脱自至致色节英范草获落行补表被装要覆规视览言警计认讨议记论设访证评识"
        u8"词译试话询该详误说请诺读调责败贴资赖走起跑跨路车转轮软载辑输边过运近返进连述追退选逐通逻遵部配采"
        u8"重量钥钮链错键长闭问间队附除随雅零需静非靠面顶项顺须预题验骤骨黑鼠（），：；？"
        u8"探测本机目录候选授权并扫描所选默认全部不勾选仅检查目录是否存在确认后读取会话适配器不可用取消暂无候选";
}

struct GuiPanels::Impl {
    struct SnippetDraft {
        std::string title;
        std::string body;
    };

    IGuiBackend* backend = nullptr;
    void* owner_hwnd = nullptr;
    bool loaded = false;
    int active_tab = 0;
    std::string backend_label_cache = u8"本地只读索引";
    bool read_only_guard_cache = true;
    bool offline_cache = true;

    std::string toolbar_notice;
    bool toolbar_notice_error = false;
    bool request_agent_probe = false;
    std::vector<AgentDirectoryCandidate> agent_candidates;

    // --- Tab 1 state -------------------------------------------------------
    std::vector<AgentSourceInfo> sources;
    std::vector<ProjectSummary> projects;
    bool filter_allow[agent_source_kind_count] = {true, true, true, true};
    int selected_project = -1;
    std::string search_query;
    SearchResults results;
    int search_view = 0;
    std::string selected_session_id;
    std::string selected_turn_id;
    TurnDetail turn;
    bool has_turn = false;
    std::vector<char> turn_content_buf;
    std::string selected_file_key;
    std::string selected_file_turn_id;
    FileEvidence file_evidence;
    bool has_file = false;
    std::string file_error;
    std::string trace_notice;
    bool trace_notice_error = false;

    bool request_export_modal = false;
    MarkdownExportPreview export_preview;
    std::vector<char> export_preview_buf;
    std::string export_modal_notice;
    bool export_modal_notice_error = false;

    // --- Tab 2 state -------------------------------------------------------
    std::vector<RuleSnippet> snippets;
    std::vector<RuleTarget> targets;
    std::unordered_map<std::string, SnippetDraft> snippet_drafts;
    int selected_snippet = -1;
    std::string snippet_id;
    std::string snippet_title;
    std::string snippet_body;
    bool snippet_dirty = false;
    int selected_target = -1;
    RuleSyncPreview sync_preview;
    bool has_sync_preview = false;
    bool sync_preview_invalidated = false;
    int preview_file_index = 0;
    RuleRestorePreview restore_preview;
    bool has_restore_preview = false;
    RuleSyncStatus sync_status;
    std::string rules_notice;
    bool rules_notice_error = false;
    bool request_sync_confirm = false;
    bool request_restore_confirm = false;
    bool request_delete_confirm = false;
    std::string pending_delete_id;
    std::string pending_delete_title;

    // -----------------------------------------------------------------------
    // Data plumbing (all backend calls guarded against exceptions)
    // -----------------------------------------------------------------------

    template <typename Fn>
    ActionResult guarded(Fn&& fn) {
        try {
            return fn();
        } catch (const std::exception& error) {
            ActionResult result;
            result.ok = false;
            result.message = std::string(u8"操作失败：") + error.what();
            return result;
        } catch (...) {
            ActionResult result;
            result.ok = false;
            result.message = u8"操作失败：未知异常";
            return result;
        }
    }

    void notify_toolbar(bool ok, const std::string& message) {
        toolbar_notice = message;
        toolbar_notice_error = !ok;
    }

    void notify_trace(bool ok, const std::string& message) {
        trace_notice = message;
        trace_notice_error = !ok;
        notify_toolbar(ok, message);
    }

    void notify_rules(bool ok, const std::string& message) {
        rules_notice = message;
        rules_notice_error = !ok;
        notify_toolbar(ok, message);
    }

    void ensure_loaded() {
        if (backend == nullptr || loaded) return;
        try {
            backend_label_cache = backend->backend_label();
            read_only_guard_cache = backend->read_only_guard();
            offline_cache = backend->offline_mode();
        } catch (const std::exception& error) {
            backend_label_cache = u8"后端状态异常";
            notify_toolbar(false, std::string(u8"读取后端状态失败：") + error.what());
        } catch (...) {
            backend_label_cache = u8"后端状态异常";
            notify_toolbar(false, u8"读取后端状态失败：未知异常");
        }
        reload_all();
        loaded = true;
    }

    void reload_all() {
        if (backend == nullptr) return;
        try {
            sources = backend->list_sources();
            projects = backend->list_projects();
        } catch (const std::exception& error) {
            sources.clear();
            projects.clear();
            notify_toolbar(false, std::string(u8"加载项目与来源失败：") + error.what());
        } catch (...) {
            sources.clear();
            projects.clear();
            notify_toolbar(false, u8"加载项目与来源失败：未知异常");
        }
        if (selected_project >= static_cast<int>(projects.size())) selected_project = -1;
        run_search();
        reload_rule_data(true);
        invalidate_sync_preview(false);
        invalidate_restore_preview();
        if (!snippet_dirty) generate_sync_preview(true);
    }

    std::size_t search_offset = 0;
    void run_search(bool reset_page = true) {
        if (backend == nullptr) return;
        if (reset_page) search_offset = 0;
        SearchFilters filters;
        filters.offset = search_offset;
        filters.query = search_query;
        if (selected_project >= 0 && selected_project < static_cast<int>(projects.size())) {
            filters.project_id = projects[static_cast<std::size_t>(selected_project)].id;
        }
        for (int index = 0; index < agent_source_kind_count; ++index) {
            filters.allow[index] = filter_allow[index];
        }
        try {
            results = backend->search(filters);
        } catch (const std::exception& error) {
            results = SearchResults{};
            results.ok = false;
            results.error = std::string(u8"检索失败：") + error.what();
            results.notice = results.error;
        } catch (...) {
            results = SearchResults{};
            results.ok = false;
            results.error = u8"检索失败：未知异常";
            results.notice = results.error;
        }
    }

    void load_snippet_into_editor() {
        snippet_dirty = false;
        if (selected_snippet < 0 || selected_snippet >= static_cast<int>(snippets.size())) {
            snippet_id.clear();
            snippet_title.clear();
            snippet_body.clear();
            return;
        }
        const RuleSnippet& snippet = snippets[static_cast<std::size_t>(selected_snippet)];
        snippet_id = snippet.id;
        const auto draft = snippet_drafts.find(snippet_id);
        if (draft != snippet_drafts.end()) {
            snippet_title = draft->second.title;
            snippet_body = draft->second.body;
            snippet_dirty = true;
        } else {
            snippet_title = snippet.title;
            snippet_body = snippet.body;
            snippet_dirty = false;
        }
    }

    void update_current_draft() {
        if (!snippet_id.empty() && snippet_dirty) {
            snippet_drafts[snippet_id] = SnippetDraft{snippet_title, snippet_body};
        }
    }

    void refresh_snippets_only() {
        if (backend == nullptr) return;
        try {
            snippets = backend->list_rule_snippets();
        } catch (const std::exception& error) {
            notify_rules(false, std::string(u8"刷新规则片段失败：") + error.what());
            return;
        } catch (...) {
            notify_rules(false, u8"刷新规则片段失败：未知异常");
            return;
        }
        if (selected_snippet >= static_cast<int>(snippets.size())) {
            selected_snippet = snippets.empty() ? -1 : static_cast<int>(snippets.size()) - 1;
        }
    }

    void refresh_targets_and_status() {
        if (backend == nullptr) return;
        try {
            targets = backend->list_rule_targets();
            sync_status = backend->rule_sync_status();
        } catch (const std::exception& error) {
            notify_rules(false, std::string(u8"刷新规则目标失败：") + error.what());
            return;
        } catch (...) {
            notify_rules(false, u8"刷新规则目标失败：未知异常");
            return;
        }
        if (selected_target >= static_cast<int>(targets.size())) {
            selected_target = targets.empty() ? -1 : static_cast<int>(targets.size()) - 1;
        }
    }

    void reload_rule_data(bool reset_selection) {
        if (backend == nullptr) return;
        try {
            snippets = backend->list_rule_snippets();
            targets = backend->list_rule_targets();
            sync_status = backend->rule_sync_status();
        } catch (const std::exception& error) {
            notify_rules(false, std::string(u8"加载规则数据失败：") + error.what());
        } catch (...) {
            notify_rules(false, u8"加载规则数据失败：未知异常");
        }
        if (reset_selection) {
            selected_snippet = snippets.empty() ? -1 : 0;
            selected_target = targets.empty() ? -1 : 0;
        } else {
            if (selected_snippet >= static_cast<int>(snippets.size())) {
                selected_snippet = snippets.empty() ? -1 : static_cast<int>(snippets.size()) - 1;
            }
            if (selected_target >= static_cast<int>(targets.size())) {
                selected_target = targets.empty() ? -1 : static_cast<int>(targets.size()) - 1;
            }
        }
        load_snippet_into_editor();
    }

    void invalidate_sync_preview(bool show_hint) {
        has_sync_preview = false;
        sync_preview = RuleSyncPreview{};
        preview_file_index = 0;
        if (show_hint) sync_preview_invalidated = true;
    }

    void invalidate_restore_preview() {
        has_restore_preview = false;
        restore_preview = RuleRestorePreview{};
    }

    int selected_editable_count() const {
        int count = 0;
        for (const auto& target : targets) {
            if (target.selected && target.editable) ++count;
        }
        return count;
    }

    std::vector<std::string> selected_sync_target_ids() const {
        std::vector<std::string> ids;
        for (const auto& target : targets) {
            if (target.selected && target.editable) ids.push_back(target.id);
        }
        return ids;
    }

    void generate_sync_preview(bool quiet) {
        if (backend == nullptr) return;
        has_sync_preview = false;
        sync_preview = RuleSyncPreview{};
        preview_file_index = 0;
        sync_preview_invalidated = false;
        if (snippet_dirty) {
            sync_preview_invalidated = true;
            if (!quiet) notify_rules(false, u8"当前片段有未保存修改，请先保存后再生成预览 Diff");
            return;
        }
        const std::vector<std::string> ids = selected_sync_target_ids();
        if (ids.empty()) {
            sync_preview_invalidated = true;
            if (!quiet) notify_rules(false, u8"请先勾选至少一个可写目标文件，再生成预览 Diff");
            return;
        }
        RuleSyncPreview preview;
        try {
            preview = backend->preview_rule_sync(ids, snippets);
        } catch (const std::exception& error) {
            preview.ok = false;
            preview.message = std::string(u8"生成同步预览失败：") + error.what();
        } catch (...) {
            preview.ok = false;
            preview.message = u8"生成同步预览失败：未知异常";
        }
        if (!preview.ok || preview.plan_token.empty()) {
            sync_preview_invalidated = true;
            if (!quiet) {
                notify_rules(false, preview.message.empty() ? std::string(u8"无法生成预览 Diff")
                                                             : preview.message);
            }
            return;
        }
        sync_preview = std::move(preview);
        has_sync_preview = true;
        sync_preview_invalidated = false;
        preview_file_index = 0;
        bool focus_found = false;
        if (selected_target >= 0 && selected_target < static_cast<int>(targets.size())) {
            const std::string& focused_id = targets[static_cast<std::size_t>(selected_target)].id;
            for (std::size_t index = 0; index < sync_preview.files.size(); ++index) {
                if (sync_preview.files[index].target_id == focused_id) {
                    preview_file_index = static_cast<int>(index);
                    focus_found = true;
                    break;
                }
            }
        }
        if (!focus_found) {
            for (std::size_t index = 0; index < sync_preview.files.size(); ++index) {
                if (!sync_preview.files[index].up_to_date) {
                    preview_file_index = static_cast<int>(index);
                    break;
                }
            }
        }
        if (!quiet) rules_notice.clear();
    }

    void request_restore_preview() {
        if (backend == nullptr) return;
        if (!sync_status.can_rollback || sync_status.last_batch_id.empty()) {
            notify_rules(false, u8"没有可回滚的上次同步批次");
            return;
        }
        RuleRestorePreview preview;
        try {
            preview = backend->preview_restore_batch(sync_status.last_batch_id);
        } catch (const std::exception& error) {
            preview.ok = false;
            preview.message = std::string(u8"生成回滚预览失败：") + error.what();
        } catch (...) {
            preview.ok = false;
            preview.message = u8"生成回滚预览失败：未知异常";
        }
        if (!preview.ok || preview.restore_plan_token.empty()) {
            invalidate_restore_preview();
            notify_rules(false, preview.message.empty() ? std::string(u8"无法生成反向 Diff 预览")
                                                         : preview.message);
            return;
        }
        restore_preview = std::move(preview);
        has_restore_preview = true;
        request_restore_confirm = true;
    }

    void apply_sync_confirmed() {
        if (backend == nullptr) return;
        if (!has_sync_preview || sync_preview.plan_token.empty()) {
            notify_rules(false, u8"没有可确认的同步预览计划，请重新生成预览 Diff");
            return;
        }
        const std::string plan_token = sync_preview.plan_token;
        const ActionResult result = guarded([this, &plan_token]() {
            return backend->apply_rule_sync(plan_token);
        });
        invalidate_sync_preview(true);
        invalidate_restore_preview();
        refresh_targets_and_status();
        notify_rules(result.ok, result.message);
    }

    void apply_restore_confirmed() {
        if (backend == nullptr) return;
        if (!has_restore_preview || restore_preview.restore_plan_token.empty()) {
            notify_rules(false, u8"没有可确认的回滚预览计划，请重新生成反向 Diff 预览");
            return;
        }
        const std::string batch_id = restore_preview.batch_id;
        const std::string token = restore_preview.restore_plan_token;
        const ActionResult result = guarded([this, &batch_id, &token]() {
            return backend->apply_restore_batch(batch_id, token);
        });
        invalidate_restore_preview();
        invalidate_sync_preview(true);
        refresh_targets_and_status();
        notify_rules(result.ok, result.message);
    }

    void select_turn(const std::string& turn_id, bool auto_select_artifact) {
        if (backend == nullptr || turn_id.empty()) return;
        TurnDetail loaded;
        try {
            loaded = backend->load_turn(turn_id);
        } catch (const std::exception& error) {
            notify_trace(false, std::string(u8"加载轮次失败：") + error.what());
            return;
        } catch (...) {
            notify_trace(false, u8"加载轮次失败：未知异常");
            return;
        }
        if (!loaded.ok || loaded.turn_id.empty()) {
            notify_trace(false, loaded.error.empty() ? std::string(u8"未找到该轮次记录") : loaded.error);
            return;
        }
        turn = std::move(loaded);
        has_turn = true;
        selected_turn_id = turn.turn_id;
        selected_session_id = turn.session_id;
        turn_content_buf.assign(turn.content.begin(), turn.content.end());
        turn_content_buf.push_back('\0');
        if (auto_select_artifact && !turn.candidate_artifacts.empty()) {
            select_file(turn.candidate_artifacts.front().file_key, turn.turn_id);
        }
    }

    void select_file(const std::string& file_key, const std::string& context_turn_id) {
        if (backend == nullptr || file_key.empty()) return;
        FileEvidence evidence;
        try {
            evidence = backend->load_file_evidence(file_key, context_turn_id);
        } catch (const std::exception& error) {
            evidence.ok = false;
            evidence.error = std::string(u8"加载文件证据失败：") + error.what();
        } catch (...) {
            evidence.ok = false;
            evidence.error = u8"加载文件证据失败：未知异常";
        }
        if (!evidence.ok) {
            has_file = false;
            file_evidence = FileEvidence{};
            selected_file_key.clear();
            selected_file_turn_id.clear();
            file_error = evidence.error.empty() ? std::string(u8"未找到该文件的溯源记录") : evidence.error;
            notify_trace(false, file_error);
            return;
        }
        file_error.clear();
        selected_file_key = file_key;
        selected_file_turn_id = context_turn_id;
        file_evidence = std::move(evidence);
        has_file = true;
    }

    void apply_file_tag(ManualTag tag) {
        if (backend == nullptr || !has_file) return;
        const std::string file_key = file_evidence.file_key;
        const std::string context_turn_id = file_evidence.turn_id;
        ActionResult result;
        if (tag == ManualTag::none) {
            result = guarded([this, &file_key]() { return backend->clear_file_tag(file_key); });
        } else {
            result = guarded([this, &file_key, tag]() { return backend->set_file_tag(file_key, tag); });
        }
        if (!result.ok) {
            notify_trace(false, result.message);
            return;
        }
        try {
            file_evidence = backend->load_file_evidence(file_key, context_turn_id);
            has_file = file_evidence.ok;
        } catch (const std::exception& error) {
            notify_trace(false, std::string(u8"刷新文件证据失败：") + error.what());
            return;
        } catch (...) {
            notify_trace(false, u8"刷新文件证据失败：未知异常");
            return;
        }
        if (has_turn) {
            try {
                TurnDetail refreshed = backend->load_turn(turn.turn_id);
                if (refreshed.ok) turn.candidate_artifacts = std::move(refreshed.candidate_artifacts);
            } catch (...) {
                // Best-effort refresh of the location card; evidence and tag already saved.
            }
        }
        run_search();
        notify_trace(true, result.message);
    }

    void open_export_modal() {
        if (backend == nullptr || !has_turn) return;
        MarkdownExportPreview preview;
        try {
            preview = backend->preview_markdown(turn.turn_id);
        } catch (const std::exception& error) {
            preview.ok = false;
            preview.error = std::string(u8"生成脱敏预览失败：") + error.what();
        } catch (...) {
            preview.ok = false;
            preview.error = u8"生成脱敏预览失败：未知异常";
        }
        export_preview = std::move(preview);
        export_preview_buf.clear();
        if (export_preview.ok) {
            export_preview_buf.assign(export_preview.markdown_text.begin(),
                                      export_preview.markdown_text.end());
        }
        export_preview_buf.push_back('\0');
        export_modal_notice.clear();
        export_modal_notice_error = false;
        request_export_modal = true;
    }

    void add_snippet() {
        if (backend == nullptr) return;
        RuleSnippet snippet;
        // Empty ID is create-only. The backend allocates an ID after checking persisted snippets.
        const auto previous = snippets;
        snippet.title = u8"新规则片段";
        snippet.body = u8"在此输入规则正文。";
        snippet.enabled = true;
        const ActionResult result =
            guarded([this, &snippet]() { return backend->save_rule_snippet(snippet); });
        if (!result.ok) {
            notify_rules(false, result.message);
            return;
        }
        refresh_snippets_only();
        for (std::size_t index = 0; index < snippets.size(); ++index) {
            if (std::none_of(previous.begin(), previous.end(), [&](const auto& old) { return old.id == snippets[index].id; })) {
                selected_snippet = static_cast<int>(index);
                break;
            }
        }
        load_snippet_into_editor();
        invalidate_sync_preview(true);
        notify_rules(true, result.message);
    }

    void save_current_snippet() {
        if (backend == nullptr) return;
        if (selected_snippet < 0 || selected_snippet >= static_cast<int>(snippets.size())) return;
        const std::string title = trim_ascii_space(snippet_title);
        if (title.empty()) {
            notify_rules(false, u8"规则片段标题不能为空");
            return;
        }
        RuleSnippet snippet;
        snippet.id = snippet_id;
        snippet.title = title;
        snippet.body = snippet_body;
        snippet.enabled = snippets[static_cast<std::size_t>(selected_snippet)].enabled;
        const ActionResult result =
            guarded([this, &snippet]() { return backend->save_rule_snippet(snippet); });
        if (!result.ok) {
            notify_rules(false, result.message);
            return;
        }
        refresh_snippets_only();
        snippet_drafts.erase(snippet_id);
        snippet_title = title;
        snippet_dirty = false;
        invalidate_sync_preview(true);
        notify_rules(true, result.message);
    }

    void confirm_delete_snippet(const std::string& id) {
        if (backend == nullptr) return;
        const bool was_selected = (snippet_id == id);
        const ActionResult result =
            guarded([this, &id]() { return backend->delete_rule_snippet(id); });
        if (!result.ok) {
            notify_rules(false, result.message);
            return;
        }
        snippet_drafts.erase(id);
        refresh_snippets_only();
        if (was_selected) {
            if (selected_snippet >= static_cast<int>(snippets.size())) {
                selected_snippet = snippets.empty() ? -1 : static_cast<int>(snippets.size()) - 1;
            }
            load_snippet_into_editor();
        }
        invalidate_sync_preview(true);
        notify_rules(true, result.message);
    }

    // -----------------------------------------------------------------------
    // Shared UI building blocks
    // -----------------------------------------------------------------------

    void card_begin() {
        const float s = ui_scale();
        ImGui::BeginGroup();
        ImGui::Dummy(ImVec2(0.0f, 2.0f * s));
        ImGui::Indent(9.0f * s);
    }

    void card_end() {
        const float s = ui_scale();
        ImGui::Unindent(9.0f * s);
        ImGui::Dummy(ImVec2(0.0f, 2.0f * s));
        ImGui::EndGroup();
        const ImVec2 min = ImGui::GetItemRectMin();
        const ImVec2 max = ImGui::GetItemRectMax();
        ImGui::GetWindowDrawList()->AddRect(ImVec2(min.x + 1.0f, min.y + 1.0f),
                                            ImVec2(max.x - 1.0f, max.y - 1.0f), col_border, 8.0f * ui_scale(),
                                            0, 1.0f);
    }

    void draw_empty_hint(const char* title, const char* body) {
        const float s = ui_scale();
        ImGui::Dummy(ImVec2(0.0f, 22.0f * s));
        ImGui::Indent(8.0f * s);
        text_color(col_ink, title);
        ImGui::Spacing();
        wrapped_text(col_muted, body);
        ImGui::Unindent(8.0f * s);
    }

    void draw_main_tab(const char* label, int tab_index) {
        const float s = ui_scale();
        const bool active = active_tab == tab_index;
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(15.0f * s, 8.0f * s));
        ImGui::PushStyleColor(ImGuiCol_Button, active ? col_primary : col_secondary);
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, active ? col_primary_hover : col_secondary_hover);
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, active ? col_primary_active : col_secondary_active);
        const bool pressed = ImGui::Button(label);
        ImGui::PopStyleColor(3);
        ImGui::PopStyleVar();
        if (active) {
            const ImVec2 min = ImGui::GetItemRectMin();
            const ImVec2 max = ImGui::GetItemRectMax();
            ImGui::GetWindowDrawList()->AddRectFilled(
                ImVec2(min.x + 4.0f * s, max.y - 3.0f * s), ImVec2(max.x - 4.0f * s, max.y),
                col_mint, 1.5f * s);
        }
        if (pressed && active_tab != tab_index) active_tab = tab_index;
    }

    // -----------------------------------------------------------------------
    // Top bar
    // -----------------------------------------------------------------------

    void draw_top_bar() {
        const float s = ui_scale();
        ImGuiStyle& style = ImGui::GetStyle();

        text_color(col_mint, "AgentTrace");
        ImGui::SameLine(0.0f, 6.0f * s);
        text_color(col_dim, "/");
        ImGui::SameLine(0.0f, 6.0f * s);
        text_color(col_ink, u8"本地工作台");
        ImGui::SameLine(0.0f, 10.0f * s);
        text_color_str(col_dim, backend_label_cache);

        const char* guard_label = u8"源目录只读";
        const char* offline_label = u8"零网络";
        const float guard_w = ImGui::CalcTextSize(guard_label).x + 12.0f * s;
        const float offline_w = ImGui::CalcTextSize(offline_label).x + 12.0f * s;
        const float right_w = guard_w + offline_w + 8.0f * s;
        const float window_width = ImGui::GetWindowWidth();
        const float target_x = window_width - style.WindowPadding.x - right_w;
        if (target_x > 120.0f * s) {
            ImGui::SameLine(target_x);
            badge(guard_label, read_only_guard_cache ? col_mint : col_amber);
            ImGui::SameLine(0.0f, 8.0f * s);
            badge(offline_label, offline_cache ? col_blue : col_amber);
        } else {
            ImGui::SameLine(0.0f, 8.0f * s);
            badge(guard_label, read_only_guard_cache ? col_mint : col_amber);
            ImGui::SameLine(0.0f, 6.0f * s);
            badge(offline_label, offline_cache ? col_blue : col_amber);
        }

        ImGui::Spacing();
        if (secondary_button(u8"探测本机 Agent")) {
            const auto result = guarded([this]() {
                agent_candidates = backend->probe_agent_directories();
                for (auto& candidate : agent_candidates) candidate.selected = false;
                request_agent_probe = true;
                return ActionResult{true, {}};
            });
            if (!result.ok) notify_toolbar(false, result.message);
        }
        ImGui::SameLine();
        if (secondary_button(u8"添加授权目录")) {
            const win::DialogResult picked =
                win::pick_folder(owner_hwnd, u8"选择要授权只读访问的会话根目录");
            if (picked.ok) {
                const ActionResult result = guarded([this, &picked]() {
                    return backend->add_authorized_directory(picked.path_utf8);
                });
                if (result.ok) reload_all();
                notify_toolbar(result.ok, result.message);
            } else if (!picked.cancelled) {
                notify_toolbar(false, picked.message);
            }
        }
        ImGui::SameLine();
        if (secondary_button(u8"手动导入 JSON/目录")) {
            ImGui::OpenPopup("##import_popup");
        }
        if (ImGui::BeginPopup("##import_popup")) {
            if (ImGui::MenuItem(u8"选择 JSON 会话文件...")) {
                const win::DialogResult picked =
                    win::pick_open_json(owner_hwnd, u8"选择要只读导入的 JSON 会话文件");
                if (picked.ok) {
                    const ActionResult result = guarded([this, &picked]() {
                        return backend->import_path(picked.path_utf8);
                    });
                    if (result.ok) reload_all();
                    notify_toolbar(result.ok, result.message);
                } else if (!picked.cancelled) {
                    notify_toolbar(false, picked.message);
                }
                ImGui::CloseCurrentPopup();
            }
            if (ImGui::MenuItem(u8"选择会话或导出目录...")) {
                const win::DialogResult picked =
                    win::pick_folder(owner_hwnd, u8"选择要只读导入的会话或导出目录");
                if (picked.ok) {
                    const ActionResult result = guarded([this, &picked]() {
                        return backend->import_path(picked.path_utf8);
                    });
                    if (result.ok) reload_all();
                    notify_toolbar(result.ok, result.message);
                } else if (!picked.cancelled) {
                    notify_toolbar(false, picked.message);
                }
                ImGui::CloseCurrentPopup();
            }
            ImGui::EndPopup();
        }
        ImGui::SameLine();
        if (secondary_button(u8"重新扫描索引")) {
            const ActionResult result = guarded([this]() { return backend->rebuild_index(); });
            if (result.ok) reload_all();
            notify_toolbar(result.ok, result.message);
        }
        if (!toolbar_notice.empty() && !toolbar_notice_error) {
            const float remaining = ImGui::GetContentRegionAvail().x;
            if (remaining > 40.0f * s) {
                ImGui::SameLine(0.0f, 10.0f * s);
                text_color_str(col_mint, fit_text(toolbar_notice, remaining));
            }
        }

        ImGui::Spacing();
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(8.0f * s, 6.0f * s));
        draw_main_tab(u8"会话检索与产物溯源", 0);
        ImGui::SameLine();
        draw_main_tab(u8"RuleSync 规则统一管理", 1);
        ImGui::PopStyleVar();
        ImGui::Spacing();
    }

    void draw_error_banner() {
        std::string banner;
        if (active_tab == 0 && !results.ok && !results.error.empty()) {
            banner = results.error;
        } else if (toolbar_notice_error && !toolbar_notice.empty()) {
            banner = toolbar_notice;
        }
        if (banner.empty()) return;
        const float s = ui_scale();
        const ImVec2 start = ImGui::GetCursorScreenPos();
        ImGui::Indent(10.0f * s);
        wrapped_str(col_rose, u8"错误：" + banner);
        const ImVec2 end = ImGui::GetItemRectMax();
        ImGui::Unindent(10.0f * s);
        ImGui::GetWindowDrawList()->AddRectFilled(ImVec2(start.x, start.y + 1.0f * s),
                                                  ImVec2(start.x + 3.0f * s, end.y), col_rose,
                                                  1.5f * s);
        ImGui::Spacing();
    }

    // -----------------------------------------------------------------------
    // Tab 1: session retrieval and artifact provenance
    // -----------------------------------------------------------------------

    void draw_trace_tab() {
        const float spacing = ImGui::GetStyle().ItemSpacing.x;
        const ImVec2 available = ImGui::GetContentRegionAvail();
        const float left_width = available.x * 0.22f;
        const float middle_width = available.x * 0.38f;
        float right_width = available.x - left_width - middle_width - spacing * 2.0f;
        if (right_width < 200.0f) right_width = 200.0f;
        const float height = available.y;

        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(12.0f * ui_scale(), 12.0f * ui_scale()));
        ImGui::PushStyleColor(ImGuiCol_ChildBg, col_panel);
        ImGui::BeginChild("##trace_left", ImVec2(left_width, height),
                          ImGuiChildFlags_Borders | ImGuiChildFlags_AlwaysUseWindowPadding);
        draw_left_panel();
        ImGui::EndChild();
        ImGui::SameLine();
        ImGui::BeginChild("##trace_middle", ImVec2(middle_width, height),
                          ImGuiChildFlags_Borders | ImGuiChildFlags_AlwaysUseWindowPadding);
        draw_middle_panel();
        ImGui::EndChild();
        ImGui::SameLine();
        ImGui::BeginChild("##trace_right", ImVec2(right_width, height),
                          ImGuiChildFlags_Borders | ImGuiChildFlags_AlwaysUseWindowPadding);
        draw_right_panel();
        ImGui::EndChild();
        ImGui::PopStyleColor();
        ImGui::PopStyleVar();
    }

    void draw_project_row(int index, const char* title, std::size_t sessions, std::uintmax_t bytes) {
        const float s = ui_scale();
        const float line_height = ImGui::GetTextLineHeight();
        const float row_height = line_height * 2.0f + 12.0f * s;
        const ImVec2 pos = ImGui::GetCursorScreenPos();
        const float width = ImGui::GetContentRegionAvail().x;
        const bool selected = selected_project == index;

        ImGui::PushID(index + 2);
        const bool clicked = ImGui::Selectable("##project_row", selected, 0, ImVec2(width, row_height));
        ImGui::PopID();

        ImDrawList* draw_list = ImGui::GetWindowDrawList();
        if (selected) {
            draw_list->AddRectFilled(pos, ImVec2(pos.x + 3.0f * s, pos.y + row_height), col_mint,
                                     1.5f * s);
        }
        const float text_x = pos.x + (selected ? 10.0f * s : 8.0f * s);
        const float text_width = width - (text_x - pos.x) - 4.0f * s;
        draw_text_elided(draw_list, ImVec2(text_x, pos.y + 4.0f * s), col_ink, title, text_width);
        const std::string meta =
            std::to_string(sessions) + u8" 个会话 / " + format_bytes(bytes);
        draw_text_elided(draw_list, ImVec2(text_x, pos.y + line_height + 7.0f * s), col_muted, meta,
                         text_width);
        if (clicked) {
            selected_project = index;
            run_search();
        }
    }

    void draw_left_panel() {
        const float s = ui_scale();
        section_title(u8"项目");
        ImGui::Spacing();

        std::size_t total_sessions = 0;
        std::uintmax_t total_bytes = 0;
        for (const auto& project : projects) {
            total_sessions += project.session_count;
        }
        total_bytes = backend->total_logical_bytes();
        draw_project_row(-1, u8"全部项目", total_sessions, total_bytes);
        for (std::size_t index = 0; index < projects.size(); ++index) {
            const ProjectSummary& project = projects[index];
            draw_project_row(static_cast<int>(index), project.name.c_str(), project.session_count,
                             project.bytes);
        }

        ImGui::Spacing();
        ImGui::Separator();
        ImGui::Spacing();
        section_title(u8"Agent 来源筛选");
        ImGui::Spacing();

        for (int kind_index = 0; kind_index < agent_source_kind_count; ++kind_index) {
            const AgentSourceKind kind = static_cast<AgentSourceKind>(kind_index);
            ImGui::PushID(kind_index);
            const bool changed = ImGui::Checkbox(agent_source_label(kind), &filter_allow[kind_index]);
            if (changed) run_search();

            std::uintmax_t category_bytes = 0;
            for (const auto& source : sources) {
                if (agent_source_index(source.kind) == kind_index) category_bytes += source.bytes;
            }
            if (category_bytes > 0) {
                ImGui::SameLine(0.0f, 8.0f * s);
                text_color_str(col_dim, format_bytes(category_bytes));
            }

            for (const auto& source : sources) {
                if (agent_source_index(source.kind) != kind_index) continue;
                ImGui::Indent(ImGui::GetFontSize() * 1.05f);
                wrapped_str(col_muted, source.name);
                wrapped_str(col_dim, source.root_path);
                std::string size_line = u8"占用空间 " + format_bytes(source.bytes);
                text_color_str(col_dim, size_line);
                ImGui::Unindent(ImGui::GetFontSize() * 1.05f);
                ImGui::Spacing();
            }
            ImGui::PopID();
        }
    }

    void draw_middle_panel() {
        const float s = ui_scale();
        ImGuiStyle& style = ImGui::GetStyle();

        const float available_width = ImGui::GetContentRegionAvail().x;
        const float search_width = ImGui::CalcTextSize(u8"检索").x + style.FramePadding.x * 2.0f;
        const float clear_width = ImGui::CalcTextSize(u8"清空").x + style.FramePadding.x * 2.0f;
        float input_width = available_width - search_width - clear_width -
                            style.ItemSpacing.x * 2.0f - 4.0f * s;
        if (input_width < 80.0f * s) input_width = 80.0f * s;
        ImGui::SetNextItemWidth(input_width);
        const bool entered = input_text_with_hint_string(
            "##search_input", u8"输入关键词，回车检索", search_query,
            ImGuiInputTextFlags_EnterReturnsTrue);
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip(u8"支持中文两字短词，例如「索引」「路径」");
        }
        ImGui::SameLine();
        if (primary_button(u8"检索")) run_search();
        if (entered) run_search();
        ImGui::SameLine();
        const bool can_clear = !search_query.empty();
        if (secondary_button(u8"清空", can_clear)) {
            search_query.clear();
            run_search();
        }

        ImGui::Spacing();
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(8.0f * s, 5.0f * s));
        if (chip_button(u8"会话时间线", search_view == 0, col_primary)) search_view = 0;
        if (ImGui::IsItemHovered()) ImGui::SetTooltip(u8"跨 Agent 会话时间线");
        ImGui::SameLine(0.0f, 6.0f * s);
        if (chip_button(u8"关键词命中", search_view == 1, col_primary)) search_view = 1;
        if (ImGui::IsItemHovered()) ImGui::SetTooltip(u8"关键词命中轮次");
        ImGui::SameLine(0.0f, 6.0f * s);
        if (chip_button(u8"文件溯源", search_view == 2, col_primary)) search_view = 2;
        if (ImGui::IsItemHovered()) ImGui::SetTooltip(u8"项目文件溯源");
        ImGui::PopStyleVar();

        ImGui::Spacing();
        const char* view_title = u8"跨 Agent 会话时间线";
        std::string view_count;
        if (search_view == 0) {
            view_title = u8"跨 Agent 会话时间线";
            view_count = std::to_string(results.sessions.size()) + u8" 个会话";
        } else if (search_view == 1) {
            view_title = u8"关键词命中轮次";
            view_count = std::to_string(results.keyword_hits.size()) + u8" 个命中";
        } else {
            view_title = u8"项目文件溯源";
            view_count = std::to_string(results.files.size()) + u8" 个文件";
        }
        section_title(view_title);
        ImGui::SameLine(0.0f, 8.0f * s);
        text_color_str(col_dim, view_count);
        if (search_offset > 0) {
            ImGui::SameLine();
            if (ImGui::SmallButton(u8"上一页")) { search_offset = search_offset >= 50 ? search_offset - 50 : 0; run_search(false); }
        }
        if (results.has_more) {
            ImGui::SameLine();
            if (ImGui::SmallButton(u8"下一页")) { search_offset += 50; run_search(false); }
        }
        ImGui::Spacing();

        if (!results.ok) {
            wrapped_str(col_rose, results.error.empty() ? std::string(u8"检索失败") : results.error);
            return;
        }

        ImVec2 table_size = ImGui::GetContentRegionAvail();
        if (table_size.x < 60.0f * s) table_size.x = 60.0f * s;
        if (table_size.y < 80.0f * s) table_size.y = 80.0f * s;
        if (search_view == 0) draw_timeline_table(table_size);
        else if (search_view == 1) draw_keyword_table(table_size);
        else draw_file_table(table_size);
    }

    void draw_timeline_table(const ImVec2& size) {
        if (results.sessions.empty()) {
            draw_empty_hint(u8"暂无会话", u8"尝试调整项目或 Agent 来源筛选，或清空搜索关键词。");
            return;
        }
        const float s = ui_scale();
        const float line_height = ImGui::GetTextLineHeight();
        const float row_height = line_height * 3.0f + 18.0f * s;
        const ImGuiTableFlags flags = ImGuiTableFlags_ScrollY | ImGuiTableFlags_RowBg |
                                      ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_SizingFixedFit |
                                      ImGuiTableFlags_NoSavedSettings;
        if (!ImGui::BeginTable("##timeline_table", 2, flags, size)) return;
        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableSetupColumn(u8"会话摘要 / 轮次", ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableSetupColumn(u8"证据统计",
                                ImGuiTableColumnFlags_WidthFixed | ImGuiTableColumnFlags_NoResize,
                                112.0f * s);
        ImGui::TableHeadersRow();

        for (std::size_t index = 0; index < results.sessions.size(); ++index) {
            const SessionSummary& session = results.sessions[index];
            const bool selected = session.id == selected_session_id;
            ImGui::PushID(static_cast<int>(index));
            ImGui::TableNextRow(ImGuiTableRowFlags_None, row_height);
            if (selected) ImGui::TableSetBgColor(ImGuiTableBgTarget_RowBg1, col_selected);
            ImGui::TableNextColumn();

            const ImVec2 cell_pos = ImGui::GetCursorScreenPos();
            float cell_width = ImGui::GetContentRegionAvail().x;
            if (cell_width < 20.0f * s) cell_width = 20.0f * s;
            const bool clicked = ImGui::InvisibleButton("##row", ImVec2(cell_width, row_height));
            if (ImGui::IsItemHovered() && !selected) {
                ImGui::TableSetBgColor(ImGuiTableBgTarget_RowBg0, col_hover);
            }
            if (clicked) select_turn(session.preview_turn_id, true);

            ImDrawList* draw_list = ImGui::GetWindowDrawList();
            const ImVec2 badge_pos(cell_pos.x, cell_pos.y + 2.0f * s);
            const ImVec2 badge_size =
                draw_badge_at(draw_list, badge_pos, agent_source_badge(session.source_kind),
                              source_color(session.source_kind));
            draw_text_elided(draw_list,
                             ImVec2(badge_pos.x + badge_size.x + 6.0f * s,
                                    badge_pos.y + (badge_size.y - line_height) * 0.5f),
                             col_ink, session.title, cell_width - badge_size.x - 8.0f * s);
            const float line2_y = badge_pos.y + badge_size.y + 4.0f * s;
            draw_text_elided(draw_list, ImVec2(cell_pos.x, line2_y), col_muted, session.preview,
                             cell_width);
            const std::string meta = session.agent_name + u8" / " +
                                     std::to_string(session.turn_count) + u8" 轮 / " +
                                     session.timestamp;
            draw_text_elided(draw_list, ImVec2(cell_pos.x, line2_y + line_height + 3.0f * s), col_dim,
                             meta, cell_width);
            ImGui::PopID();

            ImGui::TableNextColumn();
            ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(4.0f * s, 3.0f * s));
            const std::string ok_line = u8"成功写 " + std::to_string(session.write_success);
            const std::string bad_line = u8"失败写 " + std::to_string(session.write_failed);
            const std::string rest_line = u8"读 " + std::to_string(session.read_only) + u8"  提及 " +
                                          std::to_string(session.mention_only);
            text_color_str(col_mint, ok_line);
            text_color_str(session.write_failed > 0 ? col_rose : col_muted, bad_line);
            text_color_str(col_muted, rest_line);
            ImGui::PopStyleVar();
        }
        ImGui::EndTable();
    }

    void draw_keyword_table(const ImVec2& size) {
        if (search_query.empty()) {
            draw_empty_hint(u8"等待输入关键词",
                            u8"输入任意中文或英文关键词后回车，可检索跨 Agent 轮次；支持两字短词。");
            return;
        }
        if (results.keyword_hits.empty()) {
            draw_empty_hint(u8"没有命中轮次",
                            u8"未在当前项目与来源筛选下找到匹配关键词的轮次。");
            return;
        }
        const float s = ui_scale();
        const float line_height = ImGui::GetTextLineHeight();
        const float row_height = line_height * 3.0f + 18.0f * s;
        const std::string& keyword = search_query;
        const ImGuiTableFlags flags = ImGuiTableFlags_ScrollY | ImGuiTableFlags_RowBg |
                                      ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_SizingFixedFit |
                                      ImGuiTableFlags_NoSavedSettings;
        if (!ImGui::BeginTable("##keyword_table", 2, flags, size)) return;
        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableSetupColumn(u8"命中轮次", ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableSetupColumn(u8"来源 / 命中",
                                ImGuiTableColumnFlags_WidthFixed | ImGuiTableColumnFlags_NoResize,
                                104.0f * s);
        ImGui::TableHeadersRow();

        for (std::size_t index = 0; index < results.keyword_hits.size(); ++index) {
            const KeywordHit& hit = results.keyword_hits[index];
            const bool selected = hit.turn_id == selected_turn_id;
            ImGui::PushID(static_cast<int>(index));
            ImGui::TableNextRow(ImGuiTableRowFlags_None, row_height);
            if (selected) ImGui::TableSetBgColor(ImGuiTableBgTarget_RowBg1, col_selected);
            ImGui::TableNextColumn();

            const ImVec2 cell_pos = ImGui::GetCursorScreenPos();
            float cell_width = ImGui::GetContentRegionAvail().x;
            if (cell_width < 20.0f * s) cell_width = 20.0f * s;
            const bool clicked = ImGui::InvisibleButton("##row", ImVec2(cell_width, row_height));
            if (ImGui::IsItemHovered() && !selected) {
                ImGui::TableSetBgColor(ImGuiTableBgTarget_RowBg0, col_hover);
            }
            if (clicked) select_turn(hit.turn_id, true);

            ImDrawList* draw_list = ImGui::GetWindowDrawList();
            const ImVec2 badge_pos(cell_pos.x, cell_pos.y + 2.0f * s);
            const ImVec2 badge_size = draw_badge_at(draw_list, badge_pos,
                                                    agent_source_badge(hit.source_kind),
                                                    source_color(hit.source_kind));
            draw_text_elided(draw_list,
                             ImVec2(badge_pos.x + badge_size.x + 6.0f * s,
                                    badge_pos.y + (badge_size.y - line_height) * 0.5f),
                             col_ink, hit.session_title, cell_width - badge_size.x - 8.0f * s);
            const float line2_y = badge_pos.y + badge_size.y + 4.0f * s;
            draw_highlighted_text(draw_list, ImVec2(cell_pos.x, line2_y), col_muted, hit.snippet,
                                  keyword, cell_width);
            const std::string meta = hit.timestamp + u8" / " + hit.project_name;
            draw_text_elided(draw_list, ImVec2(cell_pos.x, line2_y + line_height + 3.0f * s), col_dim,
                             meta, cell_width);
            ImGui::PopID();

            ImGui::TableNextColumn();
            ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(4.0f * s, 3.0f * s));
            const float column_width = ImGui::GetContentRegionAvail().x;
            text_color_str(col_ink, fit_text(hit.agent_name, column_width));
            text_color_str(col_muted, u8"轮次 #" + std::to_string(hit.turn_index));
            text_color_str(col_blue, u8"命中 " + std::to_string(hit.match_count) + u8" 次");
            ImGui::PopStyleVar();
        }
        ImGui::EndTable();
    }

    void draw_file_table(const ImVec2& size) {
        if (results.files.empty()) {
            draw_empty_hint(u8"没有匹配的文件", u8"尝试清空关键词，或切换项目与 Agent 来源筛选。");
            return;
        }
        const float s = ui_scale();
        const float line_height = ImGui::GetTextLineHeight();
        const float row_height = line_height * 3.0f + 18.0f * s;
        const ImGuiTableFlags flags = ImGuiTableFlags_ScrollY | ImGuiTableFlags_RowBg |
                                      ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_SizingFixedFit |
                                      ImGuiTableFlags_NoSavedSettings;
        if (!ImGui::BeginTable("##file_table", 2, flags, size)) return;
        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableSetupColumn(u8"文件 / 证据计数", ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableSetupColumn(u8"状态 / 标签",
                                ImGuiTableColumnFlags_WidthFixed | ImGuiTableColumnFlags_NoResize,
                                116.0f * s);
        ImGui::TableHeadersRow();

        for (std::size_t index = 0; index < results.files.size(); ++index) {
            const FileProvenanceSummary& file = results.files[index];
            const bool selected = file.file_key == selected_file_key;
            ImGui::PushID(static_cast<int>(index));
            ImGui::TableNextRow(ImGuiTableRowFlags_None, row_height);
            if (selected) ImGui::TableSetBgColor(ImGuiTableBgTarget_RowBg1, col_selected);
            ImGui::TableNextColumn();

            const ImVec2 cell_pos = ImGui::GetCursorScreenPos();
            float cell_width = ImGui::GetContentRegionAvail().x;
            if (cell_width < 20.0f * s) cell_width = 20.0f * s;
            const bool clicked = ImGui::InvisibleButton("##row", ImVec2(cell_width, row_height));
            if (ImGui::IsItemHovered() && !selected) {
                ImGui::TableSetBgColor(ImGuiTableBgTarget_RowBg0, col_hover);
            }
            if (clicked) {
                if (!file.sample_turn_id.empty()) select_turn(file.sample_turn_id, false);
                select_file(file.file_key, file.sample_turn_id);
                if (has_file && selected_file_key == file.file_key) {
                    notify_trace(true, u8"已载入文件证据链：" + file.display_name);
                }
            }

            ImDrawList* draw_list = ImGui::GetWindowDrawList();
            const float line1_y = cell_pos.y + 3.0f * s;
            const float line2_y = line1_y + line_height + 4.0f * s;
            const float line3_y = line2_y + line_height + 4.0f * s;
            draw_text_elided(draw_list, ImVec2(cell_pos.x, line1_y), col_ink, file.display_name,
                             cell_width);
            draw_text_elided(draw_list, ImVec2(cell_pos.x, line2_y), col_dim, file.path, cell_width);

            struct CountSegment {
                std::string text;
                ImU32 color;
            };
            std::vector<CountSegment> segments;
            segments.push_back(
                CountSegment{u8"写成功 " + std::to_string(file.write_success), col_mint});
            segments.push_back(CountSegment{
                u8"失败写 " + std::to_string(file.write_failed),
                file.write_failed > 0 ? col_rose : col_muted});
            segments.push_back(CountSegment{u8"读 " + std::to_string(file.read_only), col_muted});
            segments.push_back(
                CountSegment{u8"提及 " + std::to_string(file.mention_only), col_blue});
            float x = cell_pos.x;
            const float max_x = cell_pos.x + cell_width;
            for (const auto& segment : segments) {
                const float segment_width = ImGui::CalcTextSize(segment.text.c_str()).x;
                if (x + segment_width > max_x && x > cell_pos.x) break;
                draw_list->AddText(ImVec2(x, line3_y), segment.color, segment.text.c_str());
                x += segment_width + 8.0f * s;
            }
            ImGui::PopID();

            ImGui::TableNextColumn();
            ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(4.0f * s, 3.0f * s));
            badge(disk_existence_label(file.existence), existence_color(file.existence));
            badge(manual_tag_label(file.tag), tag_color(file.tag));
            const float column_width = ImGui::GetContentRegionAvail().x;
            const std::string activity_date =
                file.last_activity.size() >= 10 ? file.last_activity.substr(0, 10) : file.last_activity;
            text_color_str(col_dim, fit_text(activity_date, column_width));
            ImGui::PopStyleVar();
        }
        ImGui::EndTable();
    }

    void draw_location_card() {
        const float s = ui_scale();
        card_begin();
        text_color(col_ink, u8"存放位置");
        ImGui::Spacing();

        auto draw_path_row = [this](const char* label, const std::string& path,
                                    const char* button_id) {
            text_color(col_muted, label);
            wrapped_str(col_dim, path.empty() ? std::string(u8"未记录") : path);
            ImGui::PushID(button_id);
            if (small_secondary_button(u8"打开所在文件夹", !path.empty())) {
                const win::DialogResult result = win::reveal_in_explorer(owner_hwnd, path);
                notify_trace(result.ok, result.message);
            }
            ImGui::PopID();
        };

        draw_path_row(u8"对话日志文件位置", turn.conversation_log_path, "log_folder");
        ImGui::Spacing();

        text_color(col_muted, u8"中间过程目录位置");
        if (turn.intermediate_paths.empty()) {
            text_color(col_dim, u8"未发现中间过程目录");
        } else {
            ImGui::PushID("scope_intermediate");
            for (std::size_t index = 0; index < turn.intermediate_paths.size(); ++index) {
                const std::string& path = turn.intermediate_paths[index];
                ImGui::PushID(static_cast<int>(index));
                wrapped_str(col_dim, path);
                if (small_secondary_button(u8"打开所在文件夹")) {
                    const win::DialogResult result = win::reveal_in_explorer(owner_hwnd, path);
                    notify_trace(result.ok, result.message);
                }
                ImGui::PopID();
            }
            ImGui::PopID();
        }
        ImGui::Spacing();

        text_color(col_muted, u8"候选最终产物列表");
        if (turn.candidate_artifacts.empty()) {
            text_color(col_dim, u8"未发现候选最终产物");
        } else {
            ImGui::PushID("scope_candidates");
            for (std::size_t index = 0; index < turn.candidate_artifacts.size(); ++index) {
                const CandidateArtifact& artifact = turn.candidate_artifacts[index];
                ImGui::PushID(static_cast<int>(index));
                ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(6.0f * s, 3.0f * s));
                text_color(col_ink, artifact.display_name.c_str());
                if (artifact.tag != ManualTag::none) {
                    ImGui::SameLine(0.0f, 6.0f * s);
                    badge(manual_tag_label(artifact.tag), tag_color(artifact.tag));
                }
                if (artifact.existence != DiskExistence::exists) {
                    ImGui::SameLine(0.0f, 6.0f * s);
                    badge(disk_existence_label(artifact.existence),
                          existence_color(artifact.existence));
                }
                ImGui::PopStyleVar();
                wrapped_str(col_dim, artifact.path);
                if (small_secondary_button(u8"查看证据链")) {
                    select_file(artifact.file_key, turn.turn_id);
                    if (has_file && selected_file_key == artifact.file_key) {
                        notify_trace(true, u8"已载入文件证据链：" + artifact.display_name);
                    }
                }
                ImGui::SameLine();
                if (small_secondary_button(u8"打开所在文件夹")) {
                    const win::DialogResult result = win::reveal_in_explorer(owner_hwnd, artifact.path);
                    notify_trace(result.ok, result.message);
                }
                ImGui::PopID();
            }
            ImGui::PopID();
        }
        card_end();
    }

    void draw_turn_detail() {
        section_title(u8"只读长文本轮次详情");
        wrapped_text(col_dim, u8"只读查看，可使用鼠标选中复制；原始内容不会被修改。");
        ImGui::Spacing();
        const float box_height = ImGui::GetFontSize() * 8.0f;
        if (turn_content_buf.empty()) turn_content_buf.push_back('\0');
        ImGui::InputTextMultiline("##turn_content", turn_content_buf.data(), turn_content_buf.size(),
                                  ImVec2(ImGui::GetContentRegionAvail().x, box_height),
                                  ImGuiInputTextFlags_ReadOnly);
        ImGui::Spacing();
        if (primary_button(u8"复制整轮内容")) {
            const win::DialogResult result = win::copy_text_to_clipboard(owner_hwnd, turn.content);
            notify_trace(result.ok, result.message);
        }
        ImGui::SameLine();
        if (secondary_button(u8"脱敏预览并导出 Markdown")) open_export_modal();
    }

    void draw_evidence_section() {
        const float s = ui_scale();
        section_title(u8"文件证据链与手动打标");
        ImGui::Spacing();
        if (!has_file) {
            if (!file_error.empty()) {
                wrapped_str(col_rose, file_error);
                ImGui::Spacing();
            }
            draw_empty_hint(u8"尚未选择文件",
                            u8"在中间列表或候选最终产物中选择文件，即可查看跨 Agent 证据链并手动打标。");
            ImGui::Spacing();
            text_color(col_dim, u8"证据状态图例：");
            badge(evidence_status_label(EvidenceStatus::write_success),
                  evidence_color(EvidenceStatus::write_success));
            ImGui::SameLine(0.0f, 6.0f * s);
            badge(evidence_status_label(EvidenceStatus::write_failed),
                  evidence_color(EvidenceStatus::write_failed));
            ImGui::SameLine(0.0f, 6.0f * s);
            badge(evidence_status_label(EvidenceStatus::read_only),
                  evidence_color(EvidenceStatus::read_only));
            badge(evidence_status_label(EvidenceStatus::mention_only),
                  evidence_color(EvidenceStatus::mention_only));
            ImGui::SameLine(0.0f, 6.0f * s);
            badge(evidence_status_label(EvidenceStatus::unknown),
                  evidence_color(EvidenceStatus::unknown));
            return;
        }

        card_begin();
        text_color(col_ink, file_evidence.display_name.c_str());
        ImGui::SameLine(0.0f, 6.0f * s);
        badge(disk_existence_label(file_evidence.existence),
              existence_color(file_evidence.existence));
        ImGui::SameLine(0.0f, 6.0f * s);
        badge(manual_tag_label(file_evidence.tag), tag_color(file_evidence.tag));
        wrapped_str(col_dim, file_evidence.path);
        wrapped_str(col_muted, file_evidence.disk_state);
        if (!file_evidence.turn_id.empty()) {
            std::string context = u8"证据上下文轮次：" + file_evidence.turn_id;
            text_color_str(col_dim, context);
        }
        ImGui::Spacing();
        text_color(col_muted, u8"人工标签");
        if (chip_button(u8"中间过程", file_evidence.tag == ManualTag::intermediate, col_amber)) {
            apply_file_tag(ManualTag::intermediate);
        }
        ImGui::SameLine(0.0f, 6.0f * s);
        if (chip_button(u8"最终交付", file_evidence.tag == ManualTag::final_deliverable, col_mint)) {
            apply_file_tag(ManualTag::final_deliverable);
        }
        ImGui::SameLine(0.0f, 6.0f * s);
        if (chip_button(u8"清除标记", file_evidence.tag == ManualTag::none, col_muted)) {
            apply_file_tag(ManualTag::none);
        }
        card_end();
        ImGui::Spacing();

        if (file_evidence.timeline.empty()) {
            text_color(col_dim, u8"暂无证据记录，无法形成跨 Agent 证据链。");
            return;
        }

        const float line_height = ImGui::GetTextLineHeight();
        const float row_height = line_height * 3.0f + 18.0f * s;
        const ImGuiTableFlags flags = ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH |
                                      ImGuiTableFlags_SizingFixedFit | ImGuiTableFlags_NoSavedSettings;
        if (ImGui::BeginTable("##evidence_table", 2, flags)) {
            ImGui::TableSetupColumn(u8"Agent 与证据", ImGuiTableColumnFlags_WidthStretch);
            ImGui::TableSetupColumn(u8"状态与磁盘",
                                    ImGuiTableColumnFlags_WidthFixed | ImGuiTableColumnFlags_NoResize,
                                    96.0f * s);
            ImGui::TableHeadersRow();
            for (std::size_t index = 0; index < file_evidence.timeline.size(); ++index) {
                const EvidenceEvent& event = file_evidence.timeline[index];
                ImGui::PushID(static_cast<int>(index));
                ImGui::TableNextRow(ImGuiTableRowFlags_None, row_height);
                ImGui::TableNextColumn();
                const ImVec2 cell_pos = ImGui::GetCursorScreenPos();
                float cell_width = ImGui::GetContentRegionAvail().x;
                if (cell_width < 20.0f * s) cell_width = 20.0f * s;
                ImDrawList* draw_list = ImGui::GetWindowDrawList();
                const ImVec2 badge_pos(cell_pos.x, cell_pos.y + 2.0f * s);
                const ImVec2 badge_size =
                    draw_badge_at(draw_list, badge_pos, agent_source_badge(event.source_kind),
                                  source_color(event.source_kind));
                const float text_x = badge_pos.x + badge_size.x + 5.0f * s;
                const float text_y = badge_pos.y + (badge_size.y - line_height) * 0.5f;
                const float remaining = cell_pos.x + cell_width - text_x;
                const std::string head = event.agent_name + u8" / " + event.tool_name;
                draw_text_elided(draw_list, ImVec2(text_x, text_y), col_ink, head, remaining);
                const float line2_y = badge_pos.y + badge_size.y + 4.0f * s;
                draw_text_elided(draw_list, ImVec2(cell_pos.x, line2_y), col_dim, event.timestamp,
                                 cell_width);
                draw_text_elided(draw_list, ImVec2(cell_pos.x, line2_y + line_height + 3.0f * s),
                                 col_muted, event.summary, cell_width);

                ImGui::TableNextColumn();
                const ImVec2 status_pos = ImGui::GetCursorScreenPos();
                draw_badge_at(draw_list, ImVec2(status_pos.x, status_pos.y + 2.0f * s),
                              evidence_status_label(event.status), evidence_color(event.status));
                ImVec2 disk_pos = ImGui::GetCursorScreenPos();
                disk_pos.y += line_height + 10.0f * s;
                draw_text_elided(draw_list, disk_pos,
                                 existence_color(file_evidence.existence),
                                 disk_existence_label(file_evidence.existence),
                                 ImGui::GetContentRegionAvail().x);
                ImGui::PopID();
            }
            ImGui::EndTable();
        }
    }

    void draw_right_panel() {
        const float s = ui_scale();
        if (!trace_notice.empty() && !trace_notice_error) {
            wrapped_str(col_mint, trace_notice);
            ImGui::Spacing();
        }
        if (has_turn) {
            section_title(u8"当前会话与轮次");
            ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(6.0f * s, 4.0f * s));
            badge(agent_source_badge(turn.source_kind), source_color(turn.source_kind));
            ImGui::SameLine(0.0f, 6.0f * s);
            text_color(col_ink, fit_text(turn.session_title, ImGui::GetContentRegionAvail().x).c_str());
            ImGui::PopStyleVar();
            const std::string meta = turn.project_name + u8" / " + turn.agent_name + u8" / 轮次 #" +
                                     std::to_string(turn.turn_index) + u8" / " + turn.timestamp;
            wrapped_str(col_muted, meta);
            ImGui::Spacing();
            draw_location_card();
            ImGui::Spacing();
            draw_turn_detail();
            ImGui::Spacing();
            ImGui::Separator();
            ImGui::Spacing();
        } else {
            section_title(u8"当前会话与轮次");
            draw_empty_hint(u8"尚未选择轮次",
                            u8"在中间列表中选择会话或关键词命中轮次，即可查看存放位置、只读详情与脱敏导出。");
            ImGui::Spacing();
            ImGui::Separator();
            ImGui::Spacing();
        }
        draw_evidence_section();
    }

    // -----------------------------------------------------------------------
    // Tab 2: RuleSync rule management
    // -----------------------------------------------------------------------

    void draw_rulesync_tab() {
        const float s = ui_scale();
        const float spacing = ImGui::GetStyle().ItemSpacing.x;
        const ImVec2 available = ImGui::GetContentRegionAvail();
        const float left_width = available.x * 0.32f;
        const float right_width = available.x - left_width - spacing;
        const float total_height = available.y;

        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(12.0f * s, 11.0f * s));
        ImGui::PushStyleColor(ImGuiCol_ChildBg, col_panel);
        ImGui::BeginChild("##rules_left", ImVec2(left_width, total_height),
                          ImGuiChildFlags_Borders | ImGuiChildFlags_AlwaysUseWindowPadding);
        draw_rules_left();
        ImGui::EndChild();
        ImGui::PopStyleColor();

        ImGui::SameLine();
        ImGui::BeginGroup();
        float targets_height = total_height * 0.34f;
        if (targets_height < 150.0f * s) targets_height = 150.0f * s;
        if (targets_height > total_height - 140.0f * s) {
            targets_height = total_height > 140.0f * s ? total_height - 140.0f * s : total_height * 0.34f;
        }
        ImGui::BeginChild("##rule_targets", ImVec2(right_width, targets_height),
                          ImGuiChildFlags_Borders | ImGuiChildFlags_AlwaysUseWindowPadding);
        draw_rule_targets();
        ImGui::EndChild();
        ImGui::Spacing();
        float diff_height = total_height - targets_height - ImGui::GetStyle().ItemSpacing.y;
        if (diff_height < 80.0f * s) diff_height = 80.0f * s;
        ImGui::BeginChild("##rule_diff", ImVec2(right_width, diff_height),
                          ImGuiChildFlags_Borders | ImGuiChildFlags_AlwaysUseWindowPadding);
        draw_rule_diff();
        ImGui::EndChild();
        ImGui::EndGroup();
        ImGui::PopStyleVar();
    }

    void draw_rules_left() {
        const float s = ui_scale();
        ImGuiStyle& style = ImGui::GetStyle();
        section_title(u8"模块化规则片段");
        ImGui::SameLine(0.0f, 10.0f * s);
        if (primary_button(u8"新增片段")) add_snippet();
        if (!rules_notice.empty()) {
            const float width = ImGui::GetContentRegionAvail().x;
            if (width > 40.0f * s) {
                text_color_str(rules_notice_error ? col_rose : col_mint,
                               fit_text(rules_notice, width));
            }
        }

        const float list_height = std::max(140.0f * s,
                                           ImGui::GetContentRegionAvail().y * 0.34f);
        ImGui::PushStyleColor(ImGuiCol_ChildBg, col_panel_deep);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(8.0f * s, 7.0f * s));
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(6.0f * s, 5.0f * s));
        ImGui::BeginChild("##snippet_list", ImVec2(0.0f, list_height),
                          ImGuiChildFlags_Borders | ImGuiChildFlags_AlwaysUseWindowPadding);
        if (snippets.empty()) {
            wrapped_text(col_dim, u8"暂无规则片段，点击「新增片段」开始编辑。");
        } else {
            for (std::size_t index = 0; index < snippets.size(); ++index) {
                const bool is_selected = selected_snippet == static_cast<int>(index);
                const bool has_draft = snippet_drafts.find(snippets[index].id) != snippet_drafts.end();
                ImGui::PushID(static_cast<int>(index));
                bool enabled = snippets[index].enabled;
                if (ImGui::Checkbox("##snippet_enabled", &enabled)) {
                    const ActionResult result = guarded([this, &index, enabled]() {
                        return backend->set_rule_snippet_enabled(snippets[index].id, enabled);
                    });
                    if (result.ok) {
                        snippets[index].enabled = enabled;
                        invalidate_sync_preview(true);
                        notify_rules(true, result.message);
                    } else {
                        notify_rules(false, result.message);
                    }
                }
                if (ImGui::IsItemHovered()) {
                    ImGui::SetTooltip("%s", enabled ? u8"点击停用此片段" : u8"点击启用此片段");
                }
                ImGui::SameLine(0.0f, 6.0f * s);
                const float row_width = ImGui::GetContentRegionAvail().x;
                const std::string shown = fit_text(snippets[index].title, row_width - 4.0f * s);
                const std::string label = shown + "##snippet_row";
                ImU32 title_color = snippets[index].enabled ? col_ink : col_dim;
                if (has_draft) title_color = col_amber;
                ImGui::PushStyleColor(ImGuiCol_Text, title_color);
                const bool clicked = ImGui::Selectable(label.c_str(), is_selected, 0,
                                                       ImVec2(row_width, 0.0f));
                ImGui::PopStyleColor();
                if (clicked && selected_snippet != static_cast<int>(index)) {
                    selected_snippet = static_cast<int>(index);
                    load_snippet_into_editor();
                }
                ImGui::PopID();
            }
        }
        ImGui::EndChild();
        ImGui::PopStyleVar();
        ImGui::PopStyleVar();
        ImGui::PopStyleColor();

        ImGui::Spacing();
        ImGui::Separator();
        ImGui::Spacing();
        section_title(u8"编辑片段");
        ImGui::Spacing();

        if (selected_snippet < 0 || selected_snippet >= static_cast<int>(snippets.size())) {
            wrapped_text(col_dim, u8"请选择左侧片段，或点击「新增片段」。");
            return;
        }

        text_color(col_muted, u8"片段标题");
        ImGui::SetNextItemWidth(-1.0f);
        if (input_text_string("##snippet_title", snippet_title)) {
            snippet_dirty = true;
            update_current_draft();
            invalidate_sync_preview(true);
        }
        ImGui::Spacing();
        text_color(col_muted, u8"片段正文");
        const float remaining = ImGui::GetContentRegionAvail().y;
        const float button_row_height = ImGui::GetFrameHeight();
        float body_height = remaining - button_row_height - style.ItemSpacing.y - 2.0f * s;
        if (body_height < 84.0f * s) body_height = 84.0f * s;
        const float body_width = ImGui::GetContentRegionAvail().x;
        if (input_text_multiline_string("##snippet_body", snippet_body, ImVec2(body_width, body_height))) {
            snippet_dirty = true;
            update_current_draft();
            invalidate_sync_preview(true);
        }
        if (primary_button(u8"保存修改", snippet_dirty)) save_current_snippet();
        ImGui::SameLine();
        if (snippet_dirty) {
            badge(u8"未保存草稿", col_amber);
            ImGui::SameLine(0.0f, 6.0f * s);
        }
        if (danger_button(u8"删除片段")) {
            pending_delete_id = snippets[static_cast<std::size_t>(selected_snippet)].id;
            pending_delete_title = snippets[static_cast<std::size_t>(selected_snippet)].title;
            request_delete_confirm = true;
        }
    }

    void draw_rule_targets() {
        const float s = ui_scale();
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(8.0f * s, 4.0f * s));

        section_title(u8"规则目标文件");
        ImGui::SameLine();
        if (ImGui::SmallButton(u8"授权规则目录")) ImGui::OpenPopup("##authorize_rule_root");
        if (ImGui::BeginPopup("##authorize_rule_root")) {
            for (const auto scope : {RuleScope::project, RuleScope::global}) {
                if (ImGui::MenuItem(scope == RuleScope::project ? u8"添加项目规则目录..." : u8"添加全局规则目录...")) {
                    const auto picked = win::pick_folder(owner_hwnd, u8"选择允许写入规则文件的目录");
                    if (picked.ok) {
                        const auto result = guarded([&]() { return backend->add_rule_directory(picked.path_utf8, scope); });
                        if (result.ok) reload_rule_data(true);
                        notify_toolbar(result.ok, result.message);
                    } else if (!picked.cancelled) notify_toolbar(false, picked.message);
                }
            }
            ImGui::EndPopup();
        }
        ImGui::SameLine(0.0f, 10.0f * s);
        text_color_str(col_dim, u8"已勾选 " + std::to_string(selected_editable_count()) +
                                    u8" 个同步目标 / 点击行聚焦并切换预览文件");
        ImGui::Spacing();

        const float line_height = ImGui::GetTextLineHeight();
        const float row_height = line_height + 13.0f * s;
        const ImGuiTableFlags flags = ImGuiTableFlags_ScrollY | ImGuiTableFlags_RowBg |
                                      ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_SizingFixedFit |
                                      ImGuiTableFlags_NoSavedSettings;
        ImVec2 table_size = ImGui::GetContentRegionAvail();
        if (table_size.y < 40.0f * s) table_size.y = 40.0f * s;
        if (!ImGui::BeginTable("##rule_targets_table", 4, flags, table_size)) {
            ImGui::PopStyleVar();
            return;
        }
        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableSetupColumn(u8"同步",
                                ImGuiTableColumnFlags_WidthFixed | ImGuiTableColumnFlags_NoResize,
                                50.0f * s);
        ImGui::TableSetupColumn(u8"目标文件", ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableSetupColumn(u8"范围",
                                ImGuiTableColumnFlags_WidthFixed | ImGuiTableColumnFlags_NoResize,
                                56.0f * s);
        ImGui::TableSetupColumn(u8"漂移状态",
                                ImGuiTableColumnFlags_WidthFixed | ImGuiTableColumnFlags_NoResize,
                                84.0f * s);
        ImGui::TableHeadersRow();

        for (std::size_t index = 0; index < targets.size(); ++index) {
            RuleTarget& target = targets[index];
            const bool focused = selected_target == static_cast<int>(index);
            ImGui::PushID(static_cast<int>(index));
            ImGui::TableNextRow(ImGuiTableRowFlags_None, row_height);
            if (focused) ImGui::TableSetBgColor(ImGuiTableBgTarget_RowBg1, col_selected);

            ImGui::TableNextColumn();
            bool checked = target.selected;
            if (!target.editable) ImGui::BeginDisabled(true);
            if (ImGui::Checkbox("##target_selected", &checked)) {
                const ActionResult result = guarded([this, &target, checked]() {
                    return backend->set_rule_target_selected(target.id, checked);
                });
                if (result.ok) {
                    target.selected = checked;
                    invalidate_sync_preview(true);
                    rules_notice.clear();
                } else {
                    notify_rules(false, result.message);
                }
            }
            if (!target.editable) {
                ImGui::EndDisabled();
                if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
                    ImGui::SetTooltip(u8"非 Markdown 文件只读，不可参与同步");
                }
            }

            ImGui::TableNextColumn();
            const ImVec2 cell_pos = ImGui::GetCursorScreenPos();
            float cell_width = ImGui::GetContentRegionAvail().x;
            if (cell_width < 20.0f * s) cell_width = 20.0f * s;
            const bool clicked = ImGui::InvisibleButton("##target_focus",
                                                        ImVec2(cell_width, row_height));
            if (ImGui::IsItemHovered() && !focused) {
                ImGui::TableSetBgColor(ImGuiTableBgTarget_RowBg0, col_hover);
                ImGui::SetTooltip("%s", (target.path + u8"  [" + target.format_label + u8"]").c_str());
            }
            if (clicked) {
                selected_target = static_cast<int>(index);
                if (has_sync_preview) {
                    for (std::size_t file_index = 0; file_index < sync_preview.files.size();
                         ++file_index) {
                        if (sync_preview.files[file_index].target_id == target.id) {
                            preview_file_index = static_cast<int>(file_index);
                            break;
                        }
                    }
                }
            }
            ImDrawList* draw_list = ImGui::GetWindowDrawList();
            const ImU32 name_color = target.editable ? col_ink : col_dim;
            const ImU32 path_color = target.editable ? col_dim : with_alpha(col_dim, 150);
            const float text_y = cell_pos.y + 5.0f * s;
            const float name_width = ImGui::CalcTextSize(target.display_name.c_str()).x;
            const bool show_path = cell_width - name_width - 14.0f * s > 24.0f * s;
            draw_text_elided(draw_list, ImVec2(cell_pos.x, text_y), name_color, target.display_name,
                             cell_width);
            if (show_path) {
                const float path_x = cell_pos.x + name_width + 10.0f * s;
                draw_text_elided(draw_list, ImVec2(path_x, text_y), path_color, target.path,
                                 cell_pos.x + cell_width - path_x);
            }

            ImGui::TableNextColumn();
            ImVec2 scope_pos = ImGui::GetCursorScreenPos();
            scope_pos.y += 5.0f * s;
            draw_badge_at(ImGui::GetWindowDrawList(), scope_pos, rule_scope_label(target.scope),
                          target.scope == RuleScope::global ? col_blue : col_mint);

            ImGui::TableNextColumn();
            ImVec2 drift_pos = ImGui::GetCursorScreenPos();
            drift_pos.y += 5.0f * s;
            draw_badge_at(ImGui::GetWindowDrawList(), drift_pos, rule_drift_label(target.drift),
                          drift_color(target.drift));

            ImGui::PopID();
        }
        ImGui::EndTable();
        ImGui::PopStyleVar();
    }

    void draw_rule_diff() {
        const float s = ui_scale();
        const bool can_sync = has_sync_preview && !sync_preview.plan_token.empty() &&
                              sync_preview.changed_files > 0 && !snippet_dirty;
        const bool can_rollback = sync_status.can_rollback && !sync_status.last_batch_id.empty();

        section_title(u8"Diff 预览");
        ImGui::SameLine(0.0f, 10.0f * s);
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(9.0f * s, 5.0f * s));
        if (secondary_button(u8"生成预览 Diff")) generate_sync_preview(false);
        ImGui::SameLine(0.0f, 6.0f * s);
        if (primary_button(u8"确认并原子同步", can_sync)) request_sync_confirm = true;
        ImGui::SameLine(0.0f, 6.0f * s);
        if (danger_button(u8"回滚上次同步", can_rollback)) request_restore_preview();
        ImGui::PopStyleVar();

        RuleSyncStage display_stage = sync_status.stage;
        std::string display_message = sync_status.message;
        if (has_sync_preview) {
            display_stage = RuleSyncStage::preview_ready;
            display_message = sync_preview.message;
        } else if (sync_status.stage == RuleSyncStage::idle && sync_preview_invalidated) {
            display_stage = RuleSyncStage::preview_ready;
            display_message = u8"预览已作废，请重新点击「生成预览 Diff」";
        }
        badge(rule_sync_stage_label(display_stage), stage_color(display_stage));
        ImGui::SameLine(0.0f, 7.0f * s);
        {
            const float message_width = ImGui::GetContentRegionAvail().x;
            text_color_str(display_stage == RuleSyncStage::failed ? col_rose : col_muted,
                           fit_text(display_message, message_width));
        }
        if (sync_status.can_rollback && !sync_status.last_target_name.empty()) {
            text_color_str(col_dim, fit_text(u8"上次同步：" + sync_status.last_target_name + u8" / " +
                                                 sync_status.last_time,
                                             ImGui::GetContentRegionAvail().x));
        }

        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(6.0f * s, 2.5f * s));
        if (has_sync_preview && !sync_preview.files.empty()) {
            if (preview_file_index < 0 ||
                preview_file_index >= static_cast<int>(sync_preview.files.size())) {
                preview_file_index = 0;
            }
            std::string combo_label = u8"查看文件：" +
                                      sync_preview.files[static_cast<std::size_t>(preview_file_index)].target_name;
            const RuleDiffPreview& selected_preview =
                sync_preview.files[static_cast<std::size_t>(preview_file_index)];
            if (selected_preview.up_to_date) {
                combo_label += u8" [无变更]";
            } else {
                combo_label += " [+" + std::to_string(selected_preview.added_lines) + " / -" +
                               std::to_string(selected_preview.removed_lines) + "]";
            }
            ImGui::SetNextItemWidth(-1.0f);
            if (ImGui::BeginCombo("##preview_file_combo", combo_label.c_str())) {
                for (std::size_t index = 0; index < sync_preview.files.size(); ++index) {
                    const RuleDiffPreview& file = sync_preview.files[index];
                    std::string item = file.target_name;
                    if (file.up_to_date) {
                        item += u8" [无变更]";
                    } else {
                        item += " [+" + std::to_string(file.added_lines) + " / -" +
                                std::to_string(file.removed_lines) + "]";
                    }
                    const bool is_selected = static_cast<int>(index) == preview_file_index;
                    if (ImGui::Selectable(item.c_str(), is_selected)) {
                        preview_file_index = static_cast<int>(index);
                    }
                    if (is_selected) ImGui::SetItemDefaultFocus();
                }
                ImGui::EndCombo();
            }
            text_color_str(col_dim, fit_text(u8"目标：" + selected_preview.target_name + u8" / " +
                                                 selected_preview.target_path,
                                             ImGui::GetContentRegionAvail().x));
            wrapped_str(col_muted, u8"前 SHA-256  " + selected_preview.before_sha256);
            wrapped_str(col_muted, u8"后 SHA-256  " + selected_preview.after_sha256);
            if (!selected_preview.managed_block_note.empty()) {
                wrapped_str(col_dim, u8"受管区块说明：" + selected_preview.managed_block_note);
            }
            if (selected_preview.up_to_date) {
                text_color(col_mint, u8"没有差异：该目标内容与启用片段一致。");
            } else {
                text_color_str(col_blue, u8"变更统计：+" + std::to_string(selected_preview.added_lines) +
                                             u8" 新增行 / -" +
                                             std::to_string(selected_preview.removed_lines) +
                                             u8" 删除行");
            }
        } else if (snippet_dirty) {
            wrapped_text(col_amber, u8"当前片段有未保存的修改，请先保存后再生成预览 Diff。");
        } else if (sync_preview_invalidated) {
            wrapped_text(col_amber,
                         u8"目标选择或规则片段已变更，请重新生成预览 Diff 后再确认同步。");
        } else {
            text_color(col_dim, u8"点击「生成预览 Diff」查看整批受影响文件的逐行差异。");
        }
        ImGui::PopStyleVar();

        ImGui::Spacing();
        ImVec2 diff_size = ImGui::GetContentRegionAvail();
        if (diff_size.y < 60.0f * s) diff_size.y = 60.0f * s;
        ImGui::PushStyleColor(ImGuiCol_ChildBg, col_panel_deep);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 4.0f * s));
        ImGui::BeginChild("##diff_lines", diff_size,
                          ImGuiChildFlags_Borders | ImGuiChildFlags_AlwaysUseWindowPadding,
                          ImGuiWindowFlags_HorizontalScrollbar);
        if (has_sync_preview && !sync_preview.files.empty()) {
            const std::size_t index =
                static_cast<std::size_t>(preview_file_index < static_cast<int>(sync_preview.files.size()) &&
                                                 preview_file_index >= 0
                                             ? preview_file_index
                                             : 0);
            const RuleDiffPreview& file_preview = sync_preview.files[index];
            if (!file_preview.up_to_date && !file_preview.lines.empty()) {
                draw_diff_rows(file_preview.lines);
            } else {
                ImGui::Dummy(ImVec2(0.0f, 4.0f * s));
                ImGui::Indent(8.0f * s);
                text_color(col_dim, u8"该文件没有差异。");
                ImGui::Unindent(8.0f * s);
            }
        } else {
            ImGui::Dummy(ImVec2(0.0f, 4.0f * s));
            ImGui::Indent(8.0f * s);
            text_color(col_dim, u8"暂无可显示的 Diff 内容。");
            ImGui::Unindent(8.0f * s);
        }
        ImGui::EndChild();
        ImGui::PopStyleVar();
        ImGui::PopStyleColor();
    }

    // -----------------------------------------------------------------------
    // Popups and modals
    // -----------------------------------------------------------------------

    void draw_export_modal() {
        const float s = ui_scale();
        const char* modal_id = u8"脱敏预览与 Markdown 导出##export_modal";
        if (request_export_modal) {
            ImGui::OpenPopup(modal_id);
            request_export_modal = false;
        }
        ImGui::SetNextWindowSizeConstraints(ImVec2(620.0f * s, 0.0f), ImVec2(720.0f * s, 4000.0f * s));
        if (!ImGui::BeginPopupModal(modal_id, nullptr, ImGuiWindowFlags_AlwaysAutoResize)) return;
        if (!export_preview.ok) {
            wrapped_str(col_rose,
                        export_preview.error.empty() ? std::string(u8"无法生成导出预览")
                                                     : export_preview.error);
        } else {
            wrapped_text(col_ink, u8"脱敏预览（只读快照，导出只使用该预览快照）");
            const std::string info = u8"已脱敏 " + std::to_string(export_preview.redacted_items) +
                                     u8" 处敏感信息；导出内容保持只读来源不变。";
            wrapped_str(col_muted, info);
            if (export_preview_buf.empty()) export_preview_buf.push_back('\0');
            ImGui::InputTextMultiline("##export_preview", export_preview_buf.data(),
                                      export_preview_buf.size(), ImVec2(560.0f * s, 220.0f * s),
                                      ImGuiInputTextFlags_ReadOnly);
            wrapped_str(col_dim, u8"建议文件名：" + export_preview.suggested_filename);
            wrapped_str(col_dim, u8"预览快照标识：" + export_preview.preview_id);
        }
        if (!export_modal_notice.empty()) {
            wrapped_str(export_modal_notice_error ? col_rose : col_mint, export_modal_notice);
        }
        ImGui::Spacing();
        if (export_preview.ok) {
            if (primary_button(u8"导出到文件...")) {
                const win::DialogResult picked = win::pick_save_markdown(
                    owner_hwnd, u8"导出脱敏 Markdown", export_preview.suggested_filename);
                if (picked.ok) {
                    const ActionResult result = guarded([this, &picked]() {
                        return backend->export_markdown(export_preview.preview_id, picked.path_utf8);
                    });
                    export_modal_notice = result.message;
                    export_modal_notice_error = !result.ok;
                    if (result.ok) {
                        notify_toolbar(true, result.message);
                        ImGui::CloseCurrentPopup();
                    }
                } else if (!picked.cancelled) {
                    export_modal_notice = picked.message;
                    export_modal_notice_error = true;
                }
            }
            ImGui::SameLine();
            if (secondary_button(u8"复制 Markdown")) {
                const win::DialogResult result =
                    win::copy_text_to_clipboard(owner_hwnd, export_preview.markdown_text);
                export_modal_notice = result.message;
                export_modal_notice_error = !result.ok;
                if (result.ok) notify_toolbar(true, result.message);
            }
            ImGui::SameLine();
        }
        if (secondary_button(u8"关闭")) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }

    void draw_sync_confirm_modal() {
        const float s = ui_scale();
        const char* modal_id = u8"确认同步计划##sync_modal";
        if (request_sync_confirm) {
            ImGui::OpenPopup(modal_id);
            request_sync_confirm = false;
        }
        ImGui::SetNextWindowSizeConstraints(ImVec2(540.0f * s, 0.0f), ImVec2(680.0f * s, 4000.0f * s));
        if (!ImGui::BeginPopupModal(modal_id, nullptr, ImGuiWindowFlags_AlwaysAutoResize)) return;
        const bool has_plan = has_sync_preview && !sync_preview.plan_token.empty() &&
                              sync_preview.changed_files > 0;
        wrapped_text(col_ink, u8"即将按当前预览计划写入以下目标文件的受管区块：");
        if (!has_plan) {
            wrapped_text(col_amber, u8"当前没有可确认的预览计划，请先生成预览 Diff。");
        } else {
            for (const auto& file : sync_preview.files) {
                if (file.up_to_date) continue;
                wrapped_str(col_muted, std::string(u8"- ") + file.target_name + "  /  " +
                                           file.target_path + "  (+" +
                                           std::to_string(file.added_lines) + " / -" +
                                           std::to_string(file.removed_lines) + ")");
            }
        }
        wrapped_text(col_amber,
                     u8"异常时会尝试倒序补偿，不承诺跨文件强原子；非受管区块内容保持逐字节不变。");
        wrapped_text(col_dim, u8"确认时仅提交当前 plan_token，不会重新计算或写入未预览的文件。");
        ImGui::Spacing();
        if (primary_button(u8"确认并同步", has_plan)) {
            apply_sync_confirmed();
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (secondary_button(u8"取消")) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }

    void draw_restore_confirm_modal() {
        const float s = ui_scale();
        const char* modal_id = u8"确认回滚（反向 Diff 预览）##restore_modal";
        if (request_restore_confirm) {
            ImGui::OpenPopup(modal_id);
            request_restore_confirm = false;
        }
        ImGui::SetNextWindowSizeConstraints(ImVec2(720.0f * s, 0.0f), ImVec2(840.0f * s, 4000.0f * s));
        if (!ImGui::BeginPopupModal(modal_id, nullptr, ImGuiWindowFlags_AlwaysAutoResize)) return;
        if (!has_restore_preview || !restore_preview.ok || restore_preview.restore_plan_token.empty()) {
            wrapped_text(col_amber, u8"反向 Diff 预览已失效，请重新点击「回滚上次同步」。");
            ImGui::Spacing();
            if (secondary_button(u8"关闭")) {
                invalidate_restore_preview();
                ImGui::CloseCurrentPopup();
            }
            ImGui::EndPopup();
            return;
        }
        wrapped_text(col_ink, u8"以下为反向 Diff 预览，确认后将按 restore_plan_token 回滚：");
        wrapped_str(col_muted, u8"批次 " + restore_preview.batch_id + u8" / " +
                                    restore_preview.message);
        const float content_width = 680.0f * s;
        ImGui::PushStyleColor(ImGuiCol_ChildBg, col_panel_deep);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(8.0f * s, 8.0f * s));
        ImGui::BeginChild("##restore_files", ImVec2(content_width, 360.0f * s),
                          ImGuiChildFlags_Borders | ImGuiChildFlags_AlwaysUseWindowPadding);
        for (std::size_t index = 0; index < restore_preview.files.size(); ++index) {
            const RuleDiffPreview& file = restore_preview.files[index];
            ImGui::PushID(static_cast<int>(index));
            std::string heading = file.target_name + "  [+" + std::to_string(file.added_lines) +
                                  " / -" + std::to_string(file.removed_lines) + "]";
            text_color_str(col_ink, heading);
            wrapped_str(col_dim, file.target_path);
            wrapped_str(col_muted, u8"前 SHA-256  " + file.before_sha256);
            wrapped_str(col_muted, u8"后 SHA-256  " + file.after_sha256);
            if (!file.managed_block_note.empty()) wrapped_str(col_dim, file.managed_block_note);
            const float row_h = ImGui::GetTextLineHeight() + 4.0f * s;
            float diff_height = static_cast<float>(file.lines.size()) * row_h + 12.0f * s;
            if (diff_height < 56.0f * s) diff_height = 56.0f * s;
            if (diff_height > 150.0f * s) diff_height = 150.0f * s;
            ImGui::PushStyleColor(ImGuiCol_ChildBg, col_panel);
            ImGui::BeginChild("##restore_diff", ImVec2(0.0f, diff_height),
                              ImGuiChildFlags_Borders | ImGuiChildFlags_AlwaysUseWindowPadding,
                              ImGuiWindowFlags_HorizontalScrollbar);
            if (file.lines.empty()) {
                text_color(col_dim, u8"该文件没有差异。");
            } else {
                draw_diff_rows(file.lines);
            }
            ImGui::EndChild();
            ImGui::PopStyleColor();
            if (index + 1 < restore_preview.files.size()) {
                ImGui::Spacing();
                ImGui::Separator();
                ImGui::Spacing();
            }
            ImGui::PopID();
        }
        ImGui::EndChild();
        ImGui::PopStyleVar();
        ImGui::PopStyleColor();
        wrapped_text(col_amber,
                     u8"确认后将调用 apply_restore_batch(batch_id, restore_plan_token) 写入上述反向变更；异常时会尝试倒序补偿，不承诺跨文件强原子。");
        ImGui::Spacing();
        if (danger_button(u8"确认回滚")) {
            apply_restore_confirmed();
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (secondary_button(u8"取消")) {
            invalidate_restore_preview();
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }

    void draw_delete_confirm_modal() {
        const float s = ui_scale();
        const char* modal_id = u8"确认删除片段##delete_modal";
        if (request_delete_confirm) {
            ImGui::OpenPopup(modal_id);
            request_delete_confirm = false;
        }
        ImGui::SetNextWindowSizeConstraints(ImVec2(450.0f * s, 0.0f), ImVec2(600.0f * s, 4000.0f * s));
        if (!ImGui::BeginPopupModal(modal_id, nullptr, ImGuiWindowFlags_AlwaysAutoResize)) return;
        wrapped_text(col_ink,
                     (u8"确认删除规则片段「" + pending_delete_title + u8"」？").c_str());
        wrapped_text(col_amber,
                     u8"此操作会改变后续生成的规则内容，但不会自动写入目标文件。");
        ImGui::Spacing();
        if (danger_button(u8"确认删除")) {
            confirm_delete_snippet(pending_delete_id);
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (secondary_button(u8"取消")) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }

    void draw_agent_probe_modal() {
        const auto s = ui_scale();
        const char* modal_id = u8"探测本机 Agent 目录##agent_probe";
        if (request_agent_probe) { ImGui::OpenPopup(modal_id); request_agent_probe = false; }
        ImGui::SetNextWindowSizeConstraints(ImVec2(680.0f*s, 0), ImVec2(920.0f*s, 1000.0f*s));
        if (!ImGui::BeginPopupModal(modal_id, nullptr, ImGuiWindowFlags_AlwaysAutoResize)) return;
        wrapped_text(col_muted, u8"默认全部不勾选。仅检查目录是否存在，确认授权后读取会话。");
        ImGui::BeginChild("##agent_candidates", ImVec2(760.0f*s, 400.0f*s), true);
        for (auto& candidate : agent_candidates) {
            ImGui::PushID(candidate.id.c_str());
            const bool available = candidate.existence == DiskExistence::exists;
            if (!available) ImGui::BeginDisabled(true);
            ImGui::Checkbox(candidate.name.c_str(), &candidate.selected);
            if (!available) ImGui::EndDisabled();
            ImGui::SameLine();
            text_color(available ? col_mint : col_dim, disk_existence_label(candidate.existence));
            wrapped_str(col_muted, candidate.path);
            wrapped_str(col_dim, std::string(u8"适配器：") + candidate.adapter_kind);
            if (!candidate.diagnostic.empty()) wrapped_str(col_amber, candidate.diagnostic);
            ImGui::Separator(); ImGui::PopID();
        }
        if (agent_candidates.empty()) wrapped_text(col_dim, u8"暂无候选目录");
        ImGui::EndChild();
        std::vector<std::string> selected;
        for (const auto& candidate : agent_candidates) if (candidate.selected && candidate.existence == DiskExistence::exists) selected.push_back(candidate.id);
        if (primary_button(u8"授权并扫描所选", !selected.empty())) {
            const auto result = guarded([this, &selected]() { return backend->scan_agent_candidates(selected); });
            reload_all(); notify_toolbar(result.ok, result.message); ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (secondary_button(u8"取消")) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }

    void draw_modals() {
        draw_agent_probe_modal();
        draw_export_modal();
        draw_sync_confirm_modal();
        draw_restore_confirm_modal();
        draw_delete_confirm_modal();
    }

    // -----------------------------------------------------------------------
    // Frame entry
    // -----------------------------------------------------------------------

    void draw() {
        if (backend == nullptr) {
            text_color(col_muted, u8"未连接数据后端");
            return;
        }
        ensure_loaded();
        PanelStyle panel_style;
        draw_top_bar();
        draw_error_banner();
        if (active_tab == 0) draw_trace_tab();
        else draw_rulesync_tab();
        draw_modals();
    }
};

GuiPanels::GuiPanels(IGuiBackend* backend) : impl_(std::make_unique<Impl>()) {
    impl_->backend = backend;
}

GuiPanels::~GuiPanels() = default;

void GuiPanels::set_backend(IGuiBackend* backend) {
    if (impl_->backend == backend) return;
    impl_->backend = backend;
    impl_->loaded = false;
    impl_->owner_hwnd = nullptr;
    impl_->has_turn = false;
    impl_->has_file = false;
    impl_->selected_turn_id.clear();
    impl_->selected_session_id.clear();
    impl_->selected_file_key.clear();
    impl_->selected_file_turn_id.clear();
    impl_->file_error.clear();
    impl_->trace_notice.clear();
    impl_->toolbar_notice.clear();
    impl_->toolbar_notice_error = false;
    impl_->rules_notice.clear();
    impl_->snippet_drafts.clear();
    impl_->invalidate_sync_preview(false);
    impl_->invalidate_restore_preview();
    impl_->sync_preview_invalidated = false;
    impl_->request_export_modal = false;
    impl_->request_sync_confirm = false;
    impl_->request_restore_confirm = false;
    impl_->request_delete_confirm = false;
}

void GuiPanels::draw(void* owner_hwnd) {
    if (!impl_) return;
    impl_->owner_hwnd = owner_hwnd;
    impl_->draw();
}

} // namespace agenttrace::gui
