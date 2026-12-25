#include "gui_panels.hpp"
#include "scan_task.hpp"
#include "agenttrace/store.hpp"
#include <unordered_set>

#include "imgui.h"
#include "gui_theme.hpp"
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

const theme::Tokens& palette(){return theme::palette();}

ImU32 with_alpha(ImU32 color, int alpha) {
    return (color & 0x00FFFFFFu) | (static_cast<ImU32>(alpha & 0xFF) << 24);
}

float ui_scale() {
    return theme::fonts.body?theme::fonts.body->FontSize/17.5f:theme::scale;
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

std::string fit_text(std::string_view input, float max_width) {
    const auto text = single_line_text(input);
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

ImVec2 draw_badge_at(ImDrawList* draw_list, const ImVec2& pos, const char* label, ImU32 color,ImFont* override_font=nullptr) {
    theme::FontScope font(override_font?override_font:theme::fonts.small);
    const ImVec2 text_size = ImGui::CalcTextSize(label);
    const float s = ui_scale();
    const ImVec2 pad(6.0f * s, 2.0f * s);
    const ImVec2 size(text_size.x + pad.x * 2.0f, text_size.y + pad.y * 2.0f);
    draw_list->AddRectFilled(pos, ImVec2(pos.x + size.x, pos.y + size.y), theme::pill_background(color),
                             size.y * 0.45f);
    draw_list->AddText(ImVec2(pos.x + pad.x, pos.y + pad.y), color, label);
    return size;
}

void badge(const char* label, ImU32 color,ImFont* font=nullptr) {
    const ImVec2 pos = ImGui::GetCursorScreenPos();
    const ImVec2 size = draw_badge_at(ImGui::GetWindowDrawList(), pos, label, color,font);
    ImGui::Dummy(size);
}

ImU32 source_color(AgentSourceKind kind) {
    switch (kind) {
    case AgentSourceKind::desktop_ide: return palette().blue;
    case AgentSourceKind::vscode_plugin: return palette().green;
    case AgentSourceKind::cli: return palette().amber;
    case AgentSourceKind::manual_import: return palette().sub;
    }
    return palette().sub;
}

ImU32 agent_color(std::string_view name) {
    if(name=="Codex CLI")return palette().green;
    if(name=="Claude Code")return theme::rgb(theme::light?0xB74722:0xFFA887);
    if(name=="CodeBuddy")return palette().blue;
    if(name=="WorkBuddy")return palette().amber;
    if(name=="VS Code Cline"||name=="Cline")return theme::rgb(theme::light?0x076882:0x67D6EF);
    if(name=="DeepSeek Harness")return theme::rgb(theme::light?0x5448B9:0xACB4FF);
    if(name=="Qoder")return theme::rgb(theme::light?0xAF326D:0xF9A8D4);
    if(name=="Cursor"||name=="Antigravity")return theme::rgb(theme::light?0x7744BA:0xC8A6FF);
    if(name=="GitHub Copilot")return palette().blue;
    if(name=="Gemini CLI")return theme::rgb(theme::light?0x076882:0x67D6EF);
    if(name=="Continue")return palette().amber;
    if(name=="Trae")return theme::rgb(theme::light?0xAF326D:0xF9A8D4);
    return palette().sub;
}
std::string display_time(const std::string& stamp) {
    auto text=single_line_text(stamp);
    if(text.size()>=16&&text[4]=='-'&&text[7]=='-'){text.resize(16);if(text[10]=='T')text[10]=' ';}
    return text;
}
ImU32 evidence_color(EvidenceStatus status) {
    switch (status) {
    case EvidenceStatus::write_success: return palette().green;
    case EvidenceStatus::write_failed: return palette().red;
    case EvidenceStatus::read_only: return palette().sub;
    case EvidenceStatus::mention_only: return palette().blue;
    case EvidenceStatus::unknown: return palette().amber;
    }
    return palette().amber;
}

ImU32 existence_color(DiskExistence existence) {
    switch (existence) {
    case DiskExistence::exists: return palette().green;
    case DiskExistence::missing: return palette().red;
    case DiskExistence::unknown: return palette().amber;
    }
    return palette().amber;
}

ImU32 tag_color(ManualTag tag) {
    switch (tag) {
    case ManualTag::none: return palette().sub;
    case ManualTag::intermediate: return palette().amber;
    case ManualTag::final_deliverable: return palette().green;
    }
    return palette().sub;
}

ImU32 drift_color(RuleDriftStatus drift) {
    switch (drift) {
    case RuleDriftStatus::in_sync: return palette().green;
    case RuleDriftStatus::drifted: return palette().amber;
    case RuleDriftStatus::missing: return palette().blue;
    case RuleDriftStatus::unsupported: return palette().sub;
    }
    return palette().sub;
}

void section_title(const char* title) {
    theme::FontScope font(theme::fonts.heading);
    text_color(palette().ink, title);
}

float button_width(const char* label,float padding=-1.f) {
    theme::FontScope font(theme::fonts.body);
    return ImGui::CalcTextSize(label).x+2*(padding<0?ImGui::GetStyle().FramePadding.x:padding);
}
bool body_button(const char* label,const ImVec2& size=ImVec2(0,0)) {
    theme::FontScope font(theme::fonts.body);return ImGui::Button(label,size);
}
bool styled_button(const char* label,ImU32 base,ImU32 hovered,ImU32 active,bool enabled=true,bool outlined=true) {
    theme::FontScope font(theme::fonts.body);const auto s=ui_scale();
    ImGui::PushStyleColor(ImGuiCol_Button,base);ImGui::PushStyleColor(ImGuiCol_ButtonHovered,hovered);
    ImGui::PushStyleColor(ImGuiCol_ButtonActive,active);ImGui::PushStyleColor(ImGuiCol_Border,palette().control_border);
    ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize,outlined?s:0.f);
    if(!enabled)ImGui::BeginDisabled(true);
    const bool pressed=body_button(label);
    if(!enabled)ImGui::EndDisabled();
    if(outlined&&enabled&&ImGui::IsItemHovered())ImGui::GetWindowDrawList()->AddRect(
        ImGui::GetItemRectMin(),ImGui::GetItemRectMax(),palette().control_border_hover,7*s,0,s);
    ImGui::PopStyleVar();ImGui::PopStyleColor(4);return pressed&&enabled;
}
bool primary_button(const char* label,bool enabled=true) {
    ImGui::PushStyleColor(ImGuiCol_Text,palette().on_accent);
    const bool pressed=styled_button(label,palette().accent,palette().accent_hover,palette().accent_active,enabled,false);
    ImGui::PopStyleColor();return pressed;
}
bool secondary_button(const char* label,bool enabled=true) {
    ImGui::PushStyleColor(ImGuiCol_Text,palette().control_ink);
    const bool pressed=styled_button(label,palette().control,palette().control_hover,palette().selected,enabled);
    ImGui::PopStyleColor();return pressed;
}
bool danger_button(const char* label,bool enabled=true) {
    ImGui::PushStyleColor(ImGuiCol_Text,palette().red);
    const bool pressed=styled_button(label,palette().red_bg,palette().diff_del,palette().red_bg,enabled);
    ImGui::PopStyleColor();return pressed;
}
struct DiagnosticLayout {
    bool visible=false, aligned=true, wrapped=false;
    ImVec2 dismiss, close;

    void record_button(bool header) {
        const auto min=ImGui::GetItemRectMin(), max=ImGui::GetItemRectMax();
        const auto origin=ImGui::GetWindowPos(), pad=ImGui::GetStyle().WindowPadding;
        (header?dismiss:close)={(min.x+max.x)/2,(min.y+max.y)/2};
        aligned &= std::abs(max.x-origin.x-ImGui::GetWindowWidth()+pad.x)<2;
        aligned &= header ? std::abs(min.y-origin.y-pad.y)<2
                          : std::abs(max.y-origin.y-ImGui::GetWindowHeight()+pad.y)<2;
    }
};

// Explicit widths keep the right edge stable even for wrapped text or long paths.
// On dismissal the popup is already balanced; callers must not run any actions.
bool begin_modal(const char* id, float width, float height=0, bool* dismissed=nullptr, DiagnosticLayout* layout=nullptr) {
    const auto display=ImGui::GetIO().DisplaySize;
    const float s=ui_scale();
    ImGui::SetNextWindowSize({std::min(width*s,display.x-32*s),std::min(height*s,display.y*.8f)});
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding,12*s);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize,s);
    const bool open=ImGui::BeginPopupModal(id,nullptr,ImGuiWindowFlags_NoTitleBar|ImGuiWindowFlags_NoResize|
        ImGuiWindowFlags_NoSavedSettings|(height?0:ImGuiWindowFlags_AlwaysAutoResize));
    ImGui::PopStyleVar(2);
    if(!open)return false;

    const float side=ImGui::GetFrameHeight(),right=ImGui::GetCursorPosX()+ImGui::GetContentRegionAvail().x;
    {
        theme::FontScope font(theme::fonts.heading);
        ImGui::AlignTextToFramePadding();
        const auto title=std::string_view(id).substr(0,std::string_view(id).find("##"));
        ImGui::TextUnformatted(id,id+title.size());
    }
    ImGui::SameLine(right-side);
    ImGui::PushStyleColor(ImGuiCol_Button,IM_COL32(0,0,0,0));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered,palette().hover);
    ImGui::PushStyleColor(ImGuiCol_ButtonActive,palette().selected);
    ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize,0.f);
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding,{0,0});
    bool close=false;
    {
        theme::FontScope font(theme::fonts.heading);
        close=ImGui::Button(u8"×##dismiss",{side,side});
    }
    if(layout) { layout->visible=true; layout->record_button(true); }
    ImGui::PopStyleVar(2);ImGui::PopStyleColor(3);
    if(close || (ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows) &&
                 ImGui::IsKeyPressed(ImGuiKey_Escape,false))) {
        if(dismissed)*dismissed=true;
        ImGui::CloseCurrentPopup();ImGui::EndPopup();return false;
    }
    ImGui::Separator();
    return true;
}

// The optional auxiliary action has already been submitted on the left.
bool modal_cancel(const char* primary=nullptr, bool after_auxiliary=false) {
    const char* label=primary?u8"取消":u8"关闭";
    if(after_auxiliary)ImGui::SameLine();
    const float width=button_width(label)+(primary?button_width(primary)+ImGui::GetStyle().ItemSpacing.x:0.f);
    ImGui::SetCursorPosX(ImGui::GetCursorPosX()+std::max(0.f,ImGui::GetContentRegionAvail().x-width));
    const bool cancel=secondary_button(label);
    if(cancel)ImGui::CloseCurrentPopup();
    if(primary)ImGui::SameLine();
    return cancel;
}

bool small_secondary_button(const char* label,bool enabled=true) {
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding,ImVec2(8*ui_scale(),6*ui_scale()));
    const bool clicked=secondary_button(label,enabled);ImGui::PopStyleVar();return clicked;
}
bool chip_button(const char* label,bool active,ImU32 color) {
    ImGui::PushStyleColor(ImGuiCol_Text,active?color:palette().control_ink);
    const bool clicked=styled_button(label,active?palette().selected:palette().control,palette().control_hover,palette().selected);
    if(active)ImGui::GetWindowDrawList()->AddRect(ImGui::GetItemRectMin(),ImGui::GetItemRectMax(),palette().selection_border,7*ui_scale(),0,ui_scale());
    ImGui::PopStyleColor();return clicked;
}
ImVec2 segment_size(const std::vector<const char*>& labels) {
    theme::FontScope font(theme::fonts.body);const float s=ui_scale();float width=8*s;
    for(const auto* label:labels)width+=ImGui::CalcTextSize(label).x+24*s;
    width+=3*s*static_cast<float>(labels.size()-1);
    return ImVec2(width,ImGui::GetFontSize()+24*s);
}
bool segmented_control(const char* id,const std::vector<const char*>& labels,int& active) {
    theme::FontScope font(theme::fonts.body);const auto s=ui_scale();const auto size=segment_size(labels);
    const auto origin=ImGui::GetCursorScreenPos();auto* draw=ImGui::GetWindowDrawList();
    draw->AddRectFilled(origin,ImVec2(origin.x+size.x,origin.y+size.y),palette().segment_track,9*s);
    draw->AddRect(origin,ImVec2(origin.x+size.x,origin.y+size.y),palette().control_border,9*s,0,s);
    ImGui::Dummy(size);const auto next=ImGui::GetCursorScreenPos();float x=origin.x+4*s;bool changed=false;
    ImGui::PushID(id);
    for(std::size_t i=0;i<labels.size();++i) {
        ImGui::PushID(static_cast<int>(i));const bool selected=active==static_cast<int>(i);
        const auto width=ImGui::CalcTextSize(labels[i]).x+24*s;ImGui::SetCursorScreenPos(ImVec2(x,origin.y+4*s));
        ImGui::PushStyleColor(ImGuiCol_Text,selected?(theme::light?palette().accent_ink:palette().ink):palette().sub);
        ImGui::PushStyleColor(ImGuiCol_Button,selected?palette().segment_active:theme::rgb(0,0));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered,selected?palette().segment_active:palette().hover);
        ImGui::PushStyleColor(ImGuiCol_ButtonActive,palette().selected);
        ImGui::PushStyleColor(ImGuiCol_Border,selected?(theme::light?palette().control_border:palette().selection_border):theme::rgb(0,0));
        ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize,selected?s:0.f);
        if(body_button(labels[i],ImVec2(width,size.y-8*s))){active=static_cast<int>(i);changed=true;}
        ImGui::PopStyleVar();ImGui::PopStyleColor(5);ImGui::PopID();x+=width+3*s;
    }
    ImGui::PopID();ImGui::SetCursorScreenPos(next);return changed;
}
bool disclosure(const char* label,ImGuiTreeNodeFlags flags=0) {
    theme::FontScope font(theme::fonts.body);
    ImGui::PushStyleColor(ImGuiCol_Header,palette().elevated);
    ImGui::PushStyleColor(ImGuiCol_HeaderHovered,palette().hover);ImGui::PushStyleColor(ImGuiCol_HeaderActive,palette().elevated);
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding,ImVec2(12*ui_scale(),8*ui_scale()));
    const bool open=ImGui::CollapsingHeader(label,flags);
    ImGui::GetWindowDrawList()->AddRect(ImGui::GetItemRectMin(),ImGui::GetItemRectMax(),palette().border,7*ui_scale(),0,ui_scale());
    ImGui::PopStyleVar();ImGui::PopStyleColor(3);return open;
}

void draw_highlighted_text(ImDrawList* draw_list, const ImVec2& pos, ImU32 color, const std::string& text,
                           const std::string& keyword, float max_width) {
    if (max_width <= 0.0f) return;
    const std::string shown = fit_text(text, max_width);
    const std::string lowered_shown = lower_ascii_copy(shown);
    const std::string lowered_keyword = lower_ascii_copy(single_line_text(keyword));
    const std::size_t match = lowered_keyword.empty()
                                  ? std::string::npos
                                  : lowered_shown.find(lowered_keyword);
    if (match == std::string::npos) {
        draw_list->AddText(pos, color, shown.c_str());
        return;
    }
    const std::string prefix = shown.substr(0, match);
    const std::string matched = shown.substr(match, lowered_keyword.size());
    const std::string suffix = shown.substr(match + lowered_keyword.size());
    ImVec2 cursor = pos;
    if (!prefix.empty()) {
        draw_list->AddText(cursor, color, prefix.c_str());
        cursor.x += ImGui::CalcTextSize(prefix.c_str()).x;
    }
    const float match_width = ImGui::CalcTextSize(matched.c_str()).x;
    draw_list->AddRectFilled(ImVec2(cursor.x - 1.0f, cursor.y - 1.0f),
                             ImVec2(cursor.x + match_width + 1.0f,
                                    cursor.y + ImGui::GetTextLineHeight() + 1.0f),
                             with_alpha(palette().amber, 96), 2.0f);
    draw_list->AddText(cursor, palette().ink, matched.c_str());
    cursor.x += match_width;
    if (!suffix.empty()) draw_list->AddText(cursor, color, suffix.c_str());
}

void draw_diff_rows(const std::vector<DiffLine>& lines) {
    theme::FontScope font(theme::fonts.mono);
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
        max_width = std::max(max_width, ImGui::CalcTextSize(text.c_str()).x + 120.0f * s);
        shown.push_back(std::move(text));
    }
    float viewport_width = ImGui::GetContentRegionAvail().x;
    if (viewport_width < 20.0f * s) viewport_width = 20.0f * s;
    const float content_width = std::max(viewport_width, max_width);
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0.0f, 0.0f));
    for (std::size_t i = 0; i < lines.size(); ++i) {
        const DiffLine& line = lines[i];
        ImU32 foreground = palette().sub;
        ImU32 background = 0;
        switch (line.kind) {
        case DiffLineKind::added:
            foreground = palette().green;
            background = palette().diff_add;
            break;
        case DiffLineKind::removed:
            foreground = palette().red;
            background = palette().diff_del;
            break;
        case DiffLineKind::context:
            foreground = palette().sub;
            background = 0;
            break;
        case DiffLineKind::meta:
            foreground = palette().blue;
            background = palette().blue_bg;
            break;
        }
        const ImVec2 row_pos = ImGui::GetCursorScreenPos();
        if (background != 0) {
            draw_list->AddRectFilled(row_pos,
                                     ImVec2(row_pos.x + content_width, row_pos.y + row_height),
                                     background);
        }
        const auto gutter=line.kind==DiffLineKind::added?palette().green_bg:(line.kind==DiffLineKind::removed?palette().red_bg:palette().elevated);
        draw_list->AddRectFilled(row_pos,ImVec2(row_pos.x+96*s,row_pos.y+row_height),gutter);
        draw_list->AddText(ImVec2(row_pos.x+6*s,row_pos.y+2*s),palette().muted,line.old_line_no.c_str());
        draw_list->AddText(ImVec2(row_pos.x+50*s,row_pos.y+2*s),palette().muted,line.new_line_no.c_str());
        draw_list->AddLine(ImVec2(row_pos.x+96*s,row_pos.y),ImVec2(row_pos.x+96*s,row_pos.y+row_height),palette().border);
        draw_list->AddText(ImVec2(row_pos.x + 108.0f * s, row_pos.y + 2.0f * s), foreground,
                           shown[i].c_str());
        ImGui::Dummy(ImVec2(content_width, row_height));
    }
    ImGui::PopStyleVar();
}

} // namespace

const char* ui_extra_glyphs() noexcept {
    // Covers every non-ASCII character used by the panels and MockGuiBackend.
    return
        u8"·×…→▶◀●、。「」一丁三上下不与业两个中临为主义也习二于互些交产享人仅仍从他付令以件任优会但位体何作使例依"
        u8"侧便保信修倒候值做停偿允元充先入全共关其具内再冒写冲准出击分切划列则刚创初删别到制刷前剔剪功加动助勾包化匹区半"
        u8"协单占即压原去参叉及反发取受变口句只可台右同名后向否含启告命和响唯器四回因团围固图在地均坏块型境增声处备复外多"
        u8"大失夹套如始子字存学安完定实审容密寸对导封射将小少尚尝就尺局展工左差已布带帧常并序库废建开异式引张弹强归当录形"
        u8"彩影往径待得循微徽必志快态性恢息情意感成或户所手才打执扫批找承把护报拆拒拟择持指按捕损换据授探接控描提插搜摘撤操"
        u8"支收改放效敏数整文断新方无日旧时明映是显暂更替最有未本机权束条来板构析果架柄染查柱标栏校样核根格框案桌档梳检概"
        u8"模次止正此步段比毕求汇沟没法注洗流浅测消深添清渲源溯滚滤漂演灰点烟焦照片版牌物特状独环现理生用由界留的盖盘目直"
        u8"相看真知短码确磁示禁离私积移程稿空突窗章端笔符第等答筛签简算管类精系索约纯纳线组细终结给络绝统绪续维编缩缺网置"
        u8"职联聚能脚脱自至致色节英范草获落行补表被装要覆规视览角解言警计认讨议记许论设访证评识诊词译试话询该详误说请诺读"
        u8"调责败贴资赖走起跑跨路跳车转轮软载辑输边达过运近返这进连述追退适选逐通逻遵部配采重量钥钮链销锁错键长闭问间队附"
        u8"限除随隐雅零需静非靠面页顶项顺须预题验骤骨黑默鼠（），：；？"
        u8"推每涉立荐";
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

    CompactNotice toolbar_notice;
    ScanTask scan;
    std::optional<ScanRequest> pending_scan;
    std::uintmax_t cached_bytes=0;
    bool request_details = false;
    std::string diagnostic_copy_status;
    DiagnosticLayout diagnostic_layout;
    bool request_agent_probe = false;
    std::string probe_message;
    std::vector<AgentDirectoryCandidate> agent_candidates, global_profiles;

    // --- Tab 1 state -------------------------------------------------------
    std::vector<AgentSourceInfo> sources;
    std::vector<ProjectSummary> projects;
    bool filter_allow[agent_source_kind_count] = {true, true, true, true};
    int selected_project = -1;
    int grouping=0;
    std::vector<AgentGroup> agents;
    std::string selected_agent;
    bool request_workspace=false,auto_workspaces=false;
    char workspace_filter[192]{};
    ImVec2 select_all_at{},clear_all_at{}; // Hidden DX11 demo checks use ImGui coordinates, not the OS pointer.
    std::vector<std::string> workspaces,removed_workspaces;
    std::vector<WorkspaceChoice> suggestions;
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
        toolbar_notice.show({ok, message});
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
        for(const auto& session:results.sessions)if(!session.preview_turn_id.empty()){select_turn(session.preview_turn_id,true);break;}
        loaded = true;
    }

    void reload_all() {
        if (backend == nullptr) return;
        try {
            sources = backend->list_authorized_sources();
            projects = backend->list_projects();
            agents = backend->list_agents();
            cached_bytes = backend->total_logical_bytes();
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
    SearchFilters capture_filters() const {
        SearchFilters filters;
        filters.offset = search_offset;
        filters.query = search_query;
        filters.agent_name=selected_agent;
        filters.include_files=search_view==2;
        filters.files_page=search_view==2;
        if (selected_project >= 0 && selected_project < static_cast<int>(projects.size())) {
            filters.project_id = projects[static_cast<std::size_t>(selected_project)].id;
        }
        for (int index = 0; index < agent_source_kind_count; ++index) {
            filters.allow[index] = filter_allow[index];
        }
        return filters;
    }
    void run_search(bool reset_page = true) {
        if (backend == nullptr || scan.active()) return;
        if (reset_page) search_offset = 0;
        const auto filters=capture_filters();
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
        if (!results.ok) notify_toolbar(false, results.error);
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

    void select_turn(std::string turn_id, bool reset_file) {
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
        if(reset_file){has_file=false;selected_file_key.clear();file_error.clear();file_evidence={};}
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
                if (refreshed.ok) turn=std::move(refreshed);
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

    float card_width=0;
    void card_begin() {
        const float s=ui_scale();card_width=ImGui::GetContentRegionAvail().x;
        ImGui::BeginGroup();ImGui::Dummy(ImVec2(0,12*s));ImGui::Indent(12*s);
    }
    void card_end() {
        const float s=ui_scale();ImGui::Unindent(12*s);ImGui::Dummy(ImVec2(card_width,12*s));ImGui::EndGroup();
        const auto min=ImGui::GetItemRectMin(),max=ImGui::GetItemRectMax();
        ImGui::GetWindowDrawList()->AddRect(ImVec2(min.x+.5f*s,min.y+.5f*s),ImVec2(max.x-.5f*s,max.y-.5f*s),palette().card_border,9*s,0,s);
    }

    void draw_empty_hint(const char* title, const char* body) {
        const float s = ui_scale();
        ImGui::Dummy(ImVec2(0.0f, 22.0f * s));
        ImGui::Indent(8.0f * s);
        text_color(palette().ink, title);
        ImGui::Spacing();
        wrapped_text(palette().sub, body);
        ImGui::Unindent(8.0f * s);
    }

    void draw_top_bar() {
        theme::FontScope body(theme::fonts.body);
        const float s=ui_scale();const auto window=ImGui::GetWindowPos();const float width=ImGui::GetWindowWidth();
        const float center_y=window.y+29*s, margin=16*s, gap=8*s;
        auto* draw=ImGui::GetWindowDrawList();
        draw->AddRectFilled(window,ImVec2(window.x+width,window.y+58*s),palette().header);
        draw->AddLine(ImVec2(window.x,window.y+58*s),ImVec2(window.x+width,window.y+58*s),palette().border,s);
        const char* mode_label=theme::light?u8"深色":u8"浅色";
        const float probe_w=button_width(u8"探测 Agent"),workspace_w=button_width(u8"关联工作区"),import_w=button_width(u8"导入");
        const float rescan_w=button_width(u8"重扫"),mode_w=button_width(mode_label);
        const char* status=u8"● 只读 · 零网络";
        const auto status_extent=[&](const char* label){theme::FontScope small(theme::fonts.small);const auto size=ImGui::CalcTextSize(label);return ImVec2(size.x+12*s,size.y+4*s);};
        auto status_size=status_extent(status);
        std::vector<const char*> tabs={u8"会话与产物",u8"规则同步 (RuleSync)"};
        float brand_text_width;
        {theme::FontScope heading(theme::fonts.heading);brand_text_width=ImGui::CalcTextSize("AgentTrace").x;}
        bool show_brand_text=true;
        float actions_w=probe_w+workspace_w+import_w+rescan_w+mode_w+4*gap+12*s+status_size.x;
        float brand_w=32*s+10*s+brand_text_width+24*s;
        if(2*margin+brand_w+segment_size(tabs).x+16*s+actions_w>width){show_brand_text=false;brand_w=32*s+16*s;}
        if(2*margin+brand_w+segment_size(tabs).x+16*s+actions_w>width)tabs={u8"会话检索","RuleSync"};
        if(2*margin+brand_w+segment_size(tabs).x+16*s+actions_w>width){
            status=u8"● 只读 · 离线";status_size=status_extent(status);
            actions_w=probe_w+workspace_w+import_w+rescan_w+mode_w+4*gap+12*s+status_size.x;
        }
        const auto logo=ImVec2(window.x+margin,center_y-16*s);
        draw->AddRectFilled(logo,ImVec2(logo.x+32*s,logo.y+32*s),palette().accent,8*s);
        {theme::FontScope heading(theme::fonts.heading);const auto letter=ImGui::CalcTextSize("A");
         draw->AddText(ImVec2(logo.x+(32*s-letter.x)*.5f,center_y-letter.y*.5f),palette().on_accent,"A");
         if(show_brand_text)draw->AddText(ImVec2(logo.x+42*s,center_y-ImGui::GetFontSize()*.5f),palette().ink,"AgentTrace");}
        const auto tab_size=segment_size(tabs);
        ImGui::SetCursorScreenPos(ImVec2(window.x+margin+brand_w,center_y-tab_size.y*.5f));
        segmented_control("##workspaces",tabs,active_tab);
        float x=window.x+width-margin-actions_w;
        const float button_h=ImGui::GetFrameHeight();
        const auto place=[&](){ImGui::SetCursorScreenPos(ImVec2(x,center_y-button_h*.5f));};
        place();if(primary_button(u8"探测 Agent"))pending_scan=ScanRequest{ScanKind::probe};x+=probe_w+gap;
        place();if(secondary_button(u8"关联工作区"))pending_scan=ScanRequest{ScanKind::workspace_choices};
        if(ImGui::IsItemHovered())ImGui::SetTooltip(u8"授权工程或产物目录（如 Captures），仅只读核验磁盘存在性");
        x+=workspace_w+gap;
        place();if(secondary_button(u8"导入"))ImGui::OpenPopup("##import_popup");x+=import_w+gap;
        if(ImGui::BeginPopup("##import_popup")) {
            if(ImGui::MenuItem(u8"添加授权目录...")) {
                const auto picked=win::pick_folder(owner_hwnd,u8"选择要授权只读访问的会话根目录");
                if(picked.ok)pending_scan=ScanRequest{ScanKind::directory,picked.path_utf8};
                else if(!picked.cancelled)notify_toolbar(false,picked.message);
            }
            if(ImGui::MenuItem(u8"选择 JSON 会话文件...")) {
                const auto picked=win::pick_open_json(owner_hwnd,u8"选择要只读导入的 JSON 会话文件");
                if(picked.ok)pending_scan=ScanRequest{ScanKind::import_path,picked.path_utf8};
                else if(!picked.cancelled)notify_toolbar(false,picked.message);
            }
            if(ImGui::MenuItem(u8"选择会话或导出目录...")) {
                const auto picked=win::pick_folder(owner_hwnd,u8"选择要只读导入的会话或导出目录");
                if(picked.ok)pending_scan=ScanRequest{ScanKind::import_path,picked.path_utf8};
                else if(!picked.cancelled)notify_toolbar(false,picked.message);
            }
            ImGui::EndPopup();
        }
        place();if(secondary_button(u8"重扫"))pending_scan=ScanRequest{ScanKind::rescan};x+=rescan_w+gap;
        place();if(secondary_button(mode_label)) {
            const auto result=guarded([&](){backend->set_theme_mode(theme::light?"dark":"light");return ActionResult{true,{}};});
            if(!result.ok)notify_toolbar(false,result.message);
        }
        if(ImGui::IsItemHovered())ImGui::SetTooltip("%s",theme::light?u8"深色主题 / Obsidian Dark":u8"浅色主题 / Studio Light");
        x+=mode_w+12*s;
        ImGui::SetCursorScreenPos(ImVec2(x,center_y-status_size.y*.5f));
        badge(status,read_only_guard_cache&&offline_cache?palette().green:palette().amber);
        ImGui::SetCursorScreenPos(ImVec2(window.x+margin,window.y+72*s));
    }


    void finish_scan(ScanOutput completed) {
        auto& action=completed.result;
        if(completed.kind==ScanKind::workspace_auto&&action.ok&&!completed.auto_workspaces) {
            auto_workspaces=false;request_workspace=true;
            toolbar_notice.show(std::move(action));return;
        }
        if(completed.kind==ScanKind::workspace_choices) {
            if(!action.ok||action.cancelled){notify_toolbar(action.ok,action.cancelled?u8"已取消扫描":action.message);return;}
            workspaces=std::move(completed.workspaces);suggestions=std::move(completed.suggestions);
            removed_workspaces.clear();workspace_filter[0]=0;
            for(auto& item:suggestions)item.checked=false;
            auto_workspaces=completed.auto_workspaces;request_workspace=true;
            return;
        }
        if (completed.kind==ScanKind::probe || completed.kind==ScanKind::custom_probe) {
            if (action.cancelled || !action.ok) {
                notify_toolbar(action.ok,action.cancelled?u8"已取消扫描":action.message);
                return;
            }
            auto& found=completed.candidates;
            if (completed.kind==ScanKind::probe) {
                agent_candidates=std::move(found);
                probe_message.clear();
            } else {
                std::unordered_set<std::string> ids;
                for(const auto& item:found)ids.insert(item.id);
                agent_candidates.erase(std::remove_if(agent_candidates.begin(),agent_candidates.end(),
                    [&](const auto& old){return ids.count(old.id);}),agent_candidates.end());
                probe_message=found.empty()?std::string(u8"未发现可用候选"):
                    u8"候选目录："+std::to_string(found.size())+u8"，请勾选后授权并扫描所选";
                agent_candidates.insert(agent_candidates.begin(),std::make_move_iterator(found.begin()),std::make_move_iterator(found.end()));
            }
            for(auto& item:agent_candidates)item.selected=false;
            request_agent_probe=true;
            return;
        }
        invalidate_sync_preview(false);
        invalidate_restore_preview();
        if (completed.view) {
            auto& view=*completed.view;
            sources=std::move(view.sources);projects=std::move(view.projects);agents=std::move(view.agents);
            cached_bytes=view.logical_bytes;results=std::move(view.results);
            selected_project=-1;
            if(!workspace_refresh(completed.kind))search_offset=0;
            for(std::size_t i=0;i<projects.size();++i)if(projects[i].id==view.project_id)selected_project=static_cast<int>(i);
            // Never leave stale details from a replaced source in the right pane.
            has_turn=false;has_file=false;turn={};file_evidence={};turn_content_buf.clear();
            selected_turn_id.clear();selected_session_id.clear();selected_file_key.clear();selected_file_turn_id.clear();
            trace_notice.clear();file_error.clear();
            if(view.turn&&view.turn->ok) {
                turn=std::move(*view.turn);has_turn=true;
                selected_session_id=turn.session_id;selected_turn_id=turn.turn_id;
                turn_content_buf.assign(turn.content.begin(),turn.content.end());turn_content_buf.push_back('\0');
            }
            if(view.evidence&&view.evidence->ok) {
                file_evidence=std::move(*view.evidence);has_file=true;
                selected_file_key=file_evidence.file_key;selected_file_turn_id=file_evidence.turn_id;
            }
            if(!has_turn&&!has_file)select_first_result();
        } else {
            // Even a failed or cancelled first import may have persisted a grant.
            sources=backend->list_authorized_sources();
        }
        toolbar_notice.show(std::move(action));
    }

    void draw_scan_banner() {
        const auto state=scan.snapshot();
        const auto s=ui_scale();const auto origin=ImGui::GetCursorScreenPos();
        const auto width=ImGui::GetContentRegionAvail().x, height=CompactNotice::height*s;
        const bool cancelling=scan.stopping();
        auto* draw=ImGui::GetWindowDrawList();
        draw->AddRectFilled(origin,{origin.x+width,origin.y+height},palette().blue_bg,6*s);
        const auto name=state.name.empty()?std::string(u8"准备中"):state.name;
        const auto detail=state.sessions?u8" · 已处理 "+std::to_string(state.processed)+"/"+
            std::to_string(state.sessions)+u8" 个会话":std::string(u8" · 识别会话中");
        const std::string label=(cancelling?u8"正在取消":state.refreshing?u8"正在刷新列表":u8"正在扫描")+
            std::string(u8" (第 ")+std::to_string(state.current)+"/"+std::to_string(state.total)+u8" 个目录"+
            (state.refreshing?std::string():detail)+u8")："+fit_text(name,width*.38f);
        draw_text_elided(draw,{origin.x+10*s,origin.y+(height-ImGui::GetFontSize())*.5f},palette().blue,label,width-126*s);
        const auto length=std::max(1.f,width-10*s)/static_cast<float>(std::max<std::size_t>(1,state.total));
        const auto pulse=static_cast<float>(std::fmod(ImGui::GetTime()*.65,1.0));
        const float left=origin.x+5*s+length*(state.current-1);
        const auto fraction=state.sessions?static_cast<float>(state.processed)/state.sessions:0.f;
        draw->AddRectFilled({origin.x+5*s,origin.y+height-3*s},{left+length*fraction,origin.y+height},palette().accent);
        if(!state.sessions)draw->AddRectFilled({left+length*.75f*pulse,origin.y+height-3*s},
                            {left+length*(.75f*pulse+.25f),origin.y+height},palette().blue);
        ImGui::SetCursorScreenPos({origin.x+width-106*s,origin.y+5*s});
        ImGui::BeginDisabled(cancelling || state.refreshing);
        if (body_button(u8"取消扫描",{98*s,28*s})) scan.cancel();
        ImGui::EndDisabled();
        ImGui::SetCursorScreenPos(origin);ImGui::Dummy({width,height});
    }

    void draw_error_banner() {
        if (!toolbar_notice.visible()) return;
        const float s=ui_scale(), height=CompactNotice::height*s;
        const auto color=toolbar_notice.error?palette().red:palette().green;
        const auto origin=ImGui::GetCursorScreenPos();
        const float width=ImGui::GetContentRegionAvail().x;
        // The summary is drawn, not laid out as wrapped text. Reserve one row
        // regardless of the number of diagnostics or the length of a path.
        theme::FontScope font(theme::fonts.small);
        auto* draw=ImGui::GetWindowDrawList();
        draw->AddRectFilled(origin,{origin.x+width,origin.y+height},theme::pill_background(color),6*s);
        const float details_w=button_width(u8"查看详情"),close_w=button_width(u8"× 关闭");
        const float buttons=details_w+close_w+6*s;
        draw_text_elided(draw,{origin.x+10*s,origin.y+(height-ImGui::GetFontSize())*.5f},
                         color,toolbar_notice.summary,width-buttons-20*s);
        ImGui::PushID("toolbar_notice");
        ImGui::SetCursorScreenPos({origin.x+width-buttons,origin.y+5*s});
        if (body_button(u8"查看详情",{details_w,28*s})) request_details=true;
        ImGui::SameLine(0,6*s);
        if (body_button(u8"× 关闭",{close_w,28*s})) toolbar_notice.clear();
        ImGui::PopID();
        ImGui::SetCursorScreenPos(origin);
        ImGui::Dummy({width,height});
    }

    void draw_notice_details() {
        const char* id=u8"诊断详情##notice_details";
        if (request_details) { ImGui::OpenPopup(id); request_details=false; diagnostic_copy_status.clear(); }
        diagnostic_layout={};
        if (!begin_modal(id,840,520,nullptr,&diagnostic_layout)) return;
        ImGui::BeginChild("##diagnostic_lines",{0,-ImGui::GetFrameHeightWithSpacing()},
                          ImGuiChildFlags_Borders,ImGuiWindowFlags_HorizontalScrollbar);
        // Wrap typical reports, including long paths without any whitespace.
        // Keep fixed-height clipping and horizontal scrolling for very large scans.
        const auto count=static_cast<int>(toolbar_notice.details.size());
        const bool wrap=count<=256;
        if(wrap)ImGui::PushTextWrapPos(0.f);
        text_color_str(palette().ink,toolbar_notice.summary);
        ImGui::Separator();
        const auto draw_line=[&](int i) {
            const auto& line=toolbar_notice.details[static_cast<std::size_t>(i)];
            text_color_str(line.error?palette().red:palette().sub,
                std::to_string(i+1)+(line.error?u8"  错误  ":u8"  提示  ")+line.text);
        };
        if(wrap) {
            for(int i=0;i<count;++i)draw_line(i);
            diagnostic_layout.wrapped=count>0&&ImGui::GetItemRectSize().y>ImGui::GetTextLineHeight();
            ImGui::PopTextWrapPos();
        } else {
            ImGuiListClipper clipper;
            clipper.Begin(count);
            while(clipper.Step())for(int i=clipper.DisplayStart;i<clipper.DisplayEnd;++i)draw_line(i);
        }
        ImGui::EndChild();
        if (secondary_button(u8"复制全部诊断")) {
            std::string text=toolbar_notice.summary;
            for(const auto& line:toolbar_notice.details)text+="\r\n"+line.text;
            const auto result=win::copy_text_to_clipboard(owner_hwnd,text);
            diagnostic_copy_status=result.ok?u8"已复制":u8"复制失败";
        }
        if(!diagnostic_copy_status.empty()) {
            ImGui::SameLine();text_color_str(palette().sub,diagnostic_copy_status);
        }
        modal_cancel(nullptr,true);
        diagnostic_layout.record_button(false);
        ImGui::EndPopup();
    }

    // -----------------------------------------------------------------------
    // Tab 1: session retrieval and artifact provenance
    // -----------------------------------------------------------------------

    void draw_trace_tab() {
        const float s=ui_scale();const auto available=ImGui::GetContentRegionAvail();
        const float usable=std::max(1.f,available.x-2*s);
        const float left=std::clamp(usable*.19f,242*s,326*s);
        const float middle=std::max(354*s,usable*.34f);
        const float right=std::max(1.f,usable-left-middle);
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing,ImVec2(s,0));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding,ImVec2(16*s,14*s));
        ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding,0.f);
        const auto child=[&](const char* id,float child_width,ImU32 color,auto paint){
            ImGui::PushStyleColor(ImGuiCol_ChildBg,color);
            ImGui::BeginChild(id,ImVec2(child_width,available.y),ImGuiChildFlags_AlwaysUseWindowPadding);
            ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing,ImVec2(8*s,8*s));
            paint();ImGui::PopStyleVar();ImGui::EndChild();ImGui::PopStyleColor();
        };
        child("##trace_left",left,palette().sidebar,[&](){draw_left_panel();});
        const auto a=ImGui::GetItemRectMax();ImGui::GetWindowDrawList()->AddLine(ImVec2(a.x,a.y-available.y),a,palette().border,s);
        ImGui::SameLine(0,s);child("##trace_middle",middle,palette().canvas,[&](){draw_middle_panel();});
        const auto b=ImGui::GetItemRectMax();ImGui::GetWindowDrawList()->AddLine(ImVec2(b.x,b.y-available.y),b,palette().border,s);
        ImGui::SameLine(0,s);child("##trace_right",right,palette().surface,[&](){draw_right_panel();});
        ImGui::PopStyleVar(3);
    }


    void select_first_result() {
        has_file=false;has_turn=false;selected_session_id.clear();selected_turn_id.clear();selected_file_key.clear();
        if(!results.ok)return;
        if(search_view==1&&!results.keyword_hits.empty())select_turn(results.keyword_hits.front().turn_id,true);
        else if(search_view==2&&!results.files.empty()) {
            const auto& file=results.files.front();
            if(!file.sample_turn_id.empty())select_turn(file.sample_turn_id,true);
            select_file(file.file_key,file.sample_turn_id);
        } else for(const auto& session:results.sessions)if(!session.preview_turn_id.empty()){select_turn(session.preview_turn_id,true);break;}
    }
    void refresh_results(bool reset=true) {run_search(reset);select_first_result();}
    void draw_group_row(int index,const std::string& title,std::size_t sessions,std::uintmax_t bytes) {
        const float s=ui_scale(),w=ImGui::GetContentRegionAvail().x,h=55*s;
        const bool active=grouping==0?(index<0?selected_agent.empty():selected_agent==title):selected_project==index;
        auto* draw=ImGui::GetWindowDrawList();const auto pos=ImGui::GetCursorScreenPos();
        ImGui::PushID(index);const bool clicked=ImGui::InvisibleButton("##scope",ImVec2(w,h));
        const bool hover=ImGui::IsItemHovered();
        if(active||hover)draw->AddRectFilled(pos,{pos.x+w,pos.y+h},active?palette().selected:palette().hover,8*s);
        if(active)draw->AddRect(pos,{pos.x+w,pos.y+h},palette().selection_border,8*s,0,s);
        draw->AddCircleFilled({pos.x+14*s,pos.y+17*s},4*s,index<0?palette().accent:grouping?palette().muted:agent_color(title));
        draw_text_elided(draw,{pos.x+27*s,pos.y+7*s},active?palette().accent_ink:palette().ink,title,w-34*s);
        {theme::FontScope small(theme::fonts.small);
         const auto count=std::to_string(sessions)+u8" 个会话";const auto size=format_bytes(bytes);
         draw->AddText({pos.x+27*s,pos.y+31*s},palette().sub,count.c_str());
         draw->AddText({pos.x+w-12*s-ImGui::CalcTextSize(size.c_str()).x,pos.y+31*s},palette().muted,size.c_str());}
        if(hover)ImGui::SetTooltip("%s",grouping&&index>=0?projects[index].root_path.c_str():title.c_str());
        if(clicked){selected_project=grouping?index:-1;selected_agent=grouping||index<0?"":title;refresh_results();}
        ImGui::PopID();
    }
    void draw_left_panel() {
        const float s=ui_scale();
        if(segmented_control("##group_by",{u8"按 Agent",u8"按项目"},grouping)) {
            selected_project=-1;selected_agent.clear();refresh_results();
        }
        std::size_t total=0;for(const auto& agent:agents)total+=agent.session_count;
        ImGui::Spacing();
        const auto h=std::max(130*s,ImGui::GetContentRegionAvail().y-100*s);
        ImGui::BeginChild("##groups",{0,h});
        draw_group_row(-1,grouping?u8"全部项目":u8"全部 Agent",total,cached_bytes);
        if(grouping==0)for(std::size_t i=0;i<agents.size();++i)draw_group_row(int(i),agents[i].name,agents[i].session_count,agents[i].bytes);
        else for(std::size_t i=0;i<projects.size();++i)draw_group_row(int(i),projects[i].name,projects[i].session_count,projects[i].bytes);
        ImGui::EndChild();ImGui::Separator();
        if(disclosure(u8"已授权来源")) {
            theme::FontScope font(theme::fonts.small);
            if(sources.empty())text_color(palette().muted,u8"暂无授权来源");
            std::string remove;
            for(const auto& source:sources) {
                ImGui::PushID(source.root_path.c_str());
                const float start=ImGui::GetCursorPosX();
                const float right=ImGui::GetContentRegionAvail().x-button_width(u8"移除",8*s);
                ImGui::AlignTextToFramePadding();
                text_color_str(palette().sub,fit_text(source.name,right-8*s));
                ImGui::SameLine(start+right);
                if(small_secondary_button(u8"移除"))remove=source.root_path;
                if(ImGui::IsItemHovered())ImGui::SetTooltip(u8"仅从扫描列表中移除，不删除磁盘文件");
                wrapped_str(palette().muted,source.root_path);
                ImGui::Separator();ImGui::PopID();
            }
            if(!remove.empty()) {
                auto result=backend->remove_authorized_source(remove);
                if(result.ok) {
                    sources=backend->list_authorized_sources();
                    invalidate_sync_preview(false);invalidate_restore_preview();
                }
                toolbar_notice.show(std::move(result));
            }
        }
        {theme::FontScope font(theme::fonts.small);text_color_str(palette().muted,std::to_string(agents.size())+u8" 个 Agent  ·  "+std::to_string(projects.size())+u8" 个项目");}
        const auto bar=ImGui::GetCursorScreenPos();float x=bar.x,w=ImGui::GetContentRegionAvail().x;
        for(const auto& a:agents) {
            float end=x+(total?w*float(a.session_count)/float(total):0);
            ImGui::GetWindowDrawList()->AddRectFilled({x,bar.y},{end,bar.y+4*s},agent_color(a.name),2*s);x=end;
        }
        ImGui::Dummy({w,5*s});
    }
    void draw_middle_panel() {
        theme::FontScope body(theme::fonts.body);const float s=ui_scale(),w=ImGui::GetContentRegionAvail().x;
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding,{10*s,9*s});
        const bool has_query=!search_query.empty();
        ImGui::SetNextItemWidth(has_query?w-button_width(u8"清空")-8*s:w);
        const bool entered=input_text_with_hint_string("##search_input",u8"搜索对话内容、文件名或路径，回车检索",search_query,ImGuiInputTextFlags_EnterReturnsTrue);
        if(entered){
            const bool path_query=search_query.find_first_of("/\\.")!=std::string::npos;
            if(search_view!=2)search_view=search_query.empty()?0:path_query?2:1;
            refresh_results();
        }
        if(has_query){ImGui::SameLine(0,8*s);if(secondary_button(u8"清空")){search_query.clear();search_view=0;refresh_results();}}
        ImGui::PopStyleVar();ImGui::Spacing();
        if(segmented_control("##search_views",{u8"全部会话",u8"搜索命中",u8"文件与产物"},search_view)) {
            if(search_view==0)search_query.clear();
            refresh_results();
        }
        const bool scoped=selected_project>=0||!selected_agent.empty();
        const auto scope=selected_project>=0?projects[selected_project].name:selected_agent;
        const auto count=search_view==0?results.sessions.size():search_view==1?results.keyword_hits.size():results.files.size();
        const bool paged=results.has_more||search_offset;
        const auto head=ImGui::GetCursorScreenPos();
        const float page_w=button_width(u8"◀",8*s)+button_width(u8"▶",8*s)+6*s;
        {theme::FontScope small(theme::fonts.small);
         const auto caption=scoped?u8"当前："+scope:search_view==0?u8"会话列表":search_view==1?u8"匹配的轮次":u8"关联文件";
         auto shown=fit_text(caption,w-(paged?page_w+10*s:0)-(scoped?108:58)*s);
         ImGui::SetCursorScreenPos({head.x,head.y+5*s});badge(shown.c_str(),scoped?palette().blue:palette().sub);
         if(scoped){ImGui::SameLine();if(ImGui::SmallButton(u8"× 清除")){selected_agent.clear();selected_project=-1;refresh_results();}}
         else {ImGui::SameLine();text_color_str(palette().muted,std::to_string(count)+u8" 项");}}
        if(paged) {
            ImGui::SetCursorScreenPos({head.x+w-page_w,head.y});
            if(small_secondary_button(u8"◀",search_offset>0)){search_offset=search_offset>=50?search_offset-50:0;refresh_results(false);}
            ImGui::SameLine(0,6*s);if(small_secondary_button(u8"▶",results.has_more)){search_offset+=50;refresh_results(false);}
        }
        ImGui::SetCursorScreenPos({head.x,head.y+39*s});
        if(!results.ok){wrapped_str(palette().red,results.error);return;}
        auto size=ImGui::GetContentRegionAvail();size.y=std::max(80*s,size.y);
        if(search_view==0)draw_timeline_table(size);else if(search_view==1)draw_keyword_table(size);else draw_file_table(size);
    }

    void draw_result_card(const std::string& turn_id,const std::string& title,const std::string& snippet,
                          const std::string& meta,AgentSourceKind kind,const std::string& agent,bool selected,
                          const std::string& keyword={},const std::string& card_id={},const std::string& timestamp={}) {
        theme::FontScope body(theme::fonts.body);const float s=ui_scale();const auto pos=ImGui::GetCursorScreenPos();
        const float width=ImGui::GetContentRegionAvail().x,height=122*s,pad=14*s;auto* draw=ImGui::GetWindowDrawList();
        ImGui::PushID((card_id.empty()?turn_id:card_id).c_str());const bool clicked=ImGui::InvisibleButton("##result",ImVec2(width,height));
        const bool hovered=ImGui::IsItemHovered();
        draw->AddLine(ImVec2(pos.x+9*s,pos.y+height+s),ImVec2(pos.x+width-9*s,pos.y+height+s),palette().card_shadow,s);
        draw->AddRectFilled(pos,ImVec2(pos.x+width,pos.y+height),selected?palette().selected:palette().surface,10*s);
        draw->AddRect(pos,ImVec2(pos.x+width,pos.y+height),selected?palette().selection_border:(hovered?palette().border_strong:palette().card_border),10*s,0,selected?1.5f*s:s);
        if(selected)draw->AddRectFilled(ImVec2(pos.x+1.5f*s,pos.y+12*s),ImVec2(pos.x+5*s,pos.y+height-12*s),palette().selection_border,1.75f*s);
        {theme::FontScope small(theme::fonts.small);
         auto time=display_time(timestamp);
         time=fit_text(time,width*.49f);const float time_width=ImGui::CalcTextSize(time.c_str()).x;
         const auto label=fit_text(agent,std::max(20*s,width-2*pad-time_width-20*s));
         const auto badge_size=draw_badge_at(draw,ImVec2(pos.x+pad,pos.y+12*s),label.c_str(),agent.empty()?source_color(kind):agent_color(agent));
         draw->AddText(ImVec2(pos.x+width-pad-time_width,pos.y+12*s+(badge_size.y-ImGui::GetFontSize())*.5f),palette().muted,time.c_str());}
        {theme::FontScope bold(theme::fonts.bold);draw_text_elided(draw,ImVec2(pos.x+pad,pos.y+40*s),palette().ink,title,width-2*pad);}
        if(hovered)ImGui::SetTooltip("%s\n%s",title.c_str(),card_id.c_str());
        {theme::FontScope small(theme::fonts.small);
         draw_highlighted_text(draw,ImVec2(pos.x+pad,pos.y+68*s),palette().sub,snippet,keyword,width-2*pad);
         draw_text_elided(draw,ImVec2(pos.x+pad,pos.y+94*s),palette().muted,meta,width-2*pad);}
        if(clicked&&!turn_id.empty())select_turn(turn_id,true);
        ImGui::PopID();
    }
    void draw_timeline_table(const ImVec2& size) {
        if(results.sessions.empty()){draw_empty_hint(u8"暂无会话",u8"添加授权目录，或探测本机 Agent 后选择要读取的来源。");return;}
        ImGui::BeginChild("##timeline_cards",size);ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing,ImVec2(8*ui_scale(),12*ui_scale()));
        for(const auto& session:results.sessions)draw_result_card(session.preview_turn_id,session.title,session.preview,
            std::to_string(session.turn_count)+u8" 轮 · 写成功 "+std::to_string(session.write_success)+u8" · 提及 "+std::to_string(session.mention_only),
            session.source_kind,session.agent_name,session.id==selected_session_id,search_query,session.id,session.timestamp);
        ImGui::PopStyleVar();ImGui::EndChild();
    }
    void draw_keyword_table(const ImVec2& size) {
        if(search_query.empty()){draw_empty_hint(u8"等待输入关键词",u8"搜索中文两字短词，或英文关键词。");return;}
        if(results.keyword_hits.empty()){draw_empty_hint(u8"没有命中轮次",u8"尝试调整项目与来源筛选。");return;}
        ImGui::BeginChild("##keyword_cards",size);ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing,ImVec2(8*ui_scale(),12*ui_scale()));
        for(const auto& hit:results.keyword_hits)draw_result_card(hit.turn_id,hit.session_title,hit.snippet,
            u8"轮次 #"+std::to_string(hit.turn_index)+u8" · 命中 "+std::to_string(hit.match_count)+u8" · "+hit.project_name,
            hit.source_kind,hit.agent_name,hit.turn_id==selected_turn_id,search_query,{},hit.timestamp);
        ImGui::PopStyleVar();ImGui::EndChild();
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
            if (selected) ImGui::TableSetBgColor(ImGuiTableBgTarget_RowBg1, palette().selected);
            ImGui::TableNextColumn();

            const ImVec2 cell_pos = ImGui::GetCursorScreenPos();
            float cell_width = ImGui::GetContentRegionAvail().x;
            if (cell_width < 20.0f * s) cell_width = 20.0f * s;
            const bool clicked = ImGui::InvisibleButton("##row", ImVec2(cell_width, row_height));
            if (ImGui::IsItemHovered() && !selected) {
                ImGui::TableSetBgColor(ImGuiTableBgTarget_RowBg0, palette().hover);
            }
            if (clicked) {
                if (!file.sample_turn_id.empty()) select_turn(file.sample_turn_id, false);else has_turn=false;
                select_file(file.file_key, file.sample_turn_id);
                if (has_file && selected_file_key == file.file_key) {
                    notify_trace(true, u8"已载入文件证据链：" + file.display_name);
                }
            }

            ImDrawList* draw_list = ImGui::GetWindowDrawList();
            const float line1_y = cell_pos.y + 3.0f * s;
            const float line2_y = line1_y + line_height + 4.0f * s;
            const float line3_y = line2_y + line_height + 4.0f * s;
            draw_text_elided(draw_list, ImVec2(cell_pos.x, line1_y), palette().ink, file.display_name,
                             cell_width);
            draw_text_elided(draw_list, ImVec2(cell_pos.x, line2_y), palette().muted, file.path, cell_width);

            struct CountSegment {
                std::string text;
                ImU32 color;
            };
            std::vector<CountSegment> segments;
            segments.push_back(
                CountSegment{u8"写成功 " + std::to_string(file.write_success), palette().green});
            segments.push_back(CountSegment{
                u8"失败写 " + std::to_string(file.write_failed),
                file.write_failed > 0 ? palette().red : palette().sub});
            segments.push_back(CountSegment{u8"读 " + std::to_string(file.read_only), palette().sub});
            segments.push_back(
                CountSegment{u8"提及 " + std::to_string(file.mention_only), palette().blue});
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
            text_color_str(palette().muted, fit_text(activity_date, column_width));
            ImGui::PopStyleVar();
        }
        ImGui::EndTable();
    }

    void draw_turn_picker() {
        if(turn.turns.empty())return;
        const float s=ui_scale(),w=ImGui::GetContentRegionAvail().x;
        const auto pos=ImGui::GetCursorScreenPos();
        const char* prev=u8"◀ 上一轮";const char* next=u8"下一轮 ▶";
        std::size_t index=0;for(std::size_t i=0;i<turn.turns.size();++i)if(turn.turns[i].id==turn.turn_id)index=i;
        const auto label=u8"第 "+std::to_string(index+1)+" / "+std::to_string(turn.turns.size())+u8" 轮";
        const float left=button_width(prev),right=button_width(next);
        std::string target;
        if(secondary_button(prev,index>0))target=turn.turns[index-1].id;
        ImGui::SetCursorScreenPos({pos.x+left+8*s,pos.y});
        ImGui::SetNextItemWidth(w-left-right-16*s);
        ImGui::PushStyleColor(ImGuiCol_FrameBg,palette().selected);ImGui::PushStyleColor(ImGuiCol_Text,palette().accent_ink);
        const bool open=ImGui::BeginCombo("##jump",label.c_str(),ImGuiComboFlags_HeightLarge);
        ImGui::PopStyleColor(2);
        if(open) {
            for(std::size_t i=0;i<turn.turns.size();++i){
                const auto& t=turn.turns[i];ImGui::PushID(int(i));
                const auto line=u8"第 "+std::to_string(t.ordinal)+u8" 轮  ·  "+(t.summary.empty()?u8"未记录用户提问":t.summary);
                if(ImGui::Selectable(fit_text(line,w-36*s).c_str(),i==index))target=t.id;
                if(i==index)ImGui::SetItemDefaultFocus();
                ImGui::PopID();
            }
            ImGui::EndCombo();
        }
        ImGui::SetCursorScreenPos({pos.x+w-right,pos.y});
        if(secondary_button(next,index+1<turn.turns.size()))target=turn.turns[index+1].id;
        if(!target.empty())select_turn(target,true);
    }
    void draw_location_card() {
        const float s=ui_scale();const auto origin=ImGui::GetCursorScreenPos();
        const auto gap=8*s,w=(ImGui::GetContentRegionAvail().x-2*gap)/3.f,h=94*s;
        auto* draw=ImGui::GetWindowDrawList();
        const auto location=[&](int index,const char* title,const std::string& path) {
            ImGui::PushID(index);
            const auto x=origin.x+index*(w+gap),y=origin.y;
            draw->AddRectFilled({x,y},{x+w,y+h},palette().elevated,8*s);
            draw->AddRect({x,y},{x+w,y+h},palette().card_border,8*s,0,s);
            {theme::FontScope small(theme::fonts.small);
             draw_text_elided(draw,{x+10*s,y+8*s},palette().sub,title,w-20*s);}
            const auto name=path.substr(path.find_last_of("/\\")+1);
            draw_text_elided(draw,{x+10*s,y+30*s},index==2&&!path.empty()?palette().accent_ink:palette().ink,
                path.empty()?u8"未记录":name,w-20*s);
            ImGui::SetCursorScreenPos({x+10*s,y+55*s});
            if(small_secondary_button(u8"打开目录",!path.empty()&&(index!=2||!turn.artifact_directory.empty()||turn.candidate_artifacts.front().existence==DiskExistence::exists))){const auto result=win::reveal_in_explorer(owner_hwnd,path);notify_trace(result.ok,result.message);}
            if(ImGui::IsMouseHoveringRect({x,y},{x+w,y+h})&&!path.empty())ImGui::SetTooltip("%s",path.c_str());
            ImGui::PopID();
        };
        location(0,u8"对话日志",turn.conversation_log_path);
        location(1,u8"中间过程目录",turn.intermediate_paths.empty()?std::string():turn.intermediate_paths.front());
        if(!turn.artifact_directory.empty())location(2,u8"产物目录",turn.artifact_directory);
        else location(2,u8"主要产物 / 目录",turn.candidate_artifacts.empty()?std::string():turn.candidate_artifacts.front().path);
        ImGui::SetCursorScreenPos({origin.x,origin.y+h+10*s});
    }
    void draw_turn_detail() {
        const float s=ui_scale();
        const float available=ImGui::GetContentRegionAvail().y;
        const auto h=std::clamp(available*.38f,150*s,260*s);
        ImGui::PushID(turn.turn_id.c_str());
        ImGui::BeginChild("##reader",{0,h});
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing,{6*s,7*s});
        for(std::size_t i=0;i<turn.messages.size();++i) {
            const auto& message=turn.messages[i];ImGui::PushID(static_cast<int>(i));
            const bool user=message.role=="user";
            badge(user?u8"USER · 用户提问":u8"ASSISTANT · 助手回复",user?palette().blue:palette().green);
            const auto width=ImGui::GetContentRegionAvail().x;
            const float height=std::min(240*s,ImGui::CalcTextSize(message.text.c_str(),nullptr,false,width-26*s).y+22*s);
            ImGui::PushStyleColor(ImGuiCol_ChildBg,user?palette().elevated:palette().canvas);
            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding,{12*s,10*s});
            ImGui::BeginChild("##bubble",{0,height},ImGuiChildFlags_AlwaysUseWindowPadding);
            wrapped_str(palette().ink,message.text);
            ImGui::EndChild();ImGui::PopStyleVar();ImGui::PopStyleColor();
            if(!message.raw.empty()&&disclosure(u8"查看注入的系统上下文（AGENTS.md / 环境信息）")) {
                theme::FontScope small(theme::fonts.small);wrapped_str(palette().sub,message.raw);
            }
            ImGui::PopID();
        }
        if(turn.messages.empty()||disclosure(u8"工具调用与原始记录")) {
            if(turn_content_buf.empty())turn_content_buf.push_back('\0');
            theme::FontScope font(theme::fonts.mono);
            ImGui::InputTextMultiline("##turn_content",turn_content_buf.data(),turn_content_buf.size(),ImVec2(-1,180*s),ImGuiInputTextFlags_ReadOnly);
        }
        ImGui::PopStyleVar();ImGui::EndChild();ImGui::PopID();
    }
    void file_location_action(const std::string& path,DiskExistence state,bool authorized) {
        if(state==DiskExistence::unknown&&!authorized&&eligible_workspace_path(path)) {
            if(small_secondary_button(u8"授权目录"))pending_scan=ScanRequest{ScanKind::workspace_path,path};
            if(ImGui::IsItemHovered())ImGui::SetTooltip(u8"一键只读授权该文件所在目录，立即核验是否存在并支持打开");
        } else if(small_secondary_button(u8"打开位置",state==DiskExistence::exists)) {
            const auto result=win::reveal_in_explorer(owner_hwnd,path);notify_trace(result.ok,result.message);
        }
    }
    void draw_session_files() {
        const float s=ui_scale();
        section_title(u8"本会话关联的文件与产物");ImGui::SameLine();badge(std::to_string(turn.files.size()).c_str(),palette().blue);
        if(turn.files.empty()){text_color(palette().muted,u8"本会话没有记录文件路径。 ");return;}
        bool unknown=false;
        for(const auto& f:turn.files)unknown|=f.existence==DiskExistence::unknown&&!f.authorized;
        if(unknown){theme::FontScope small(theme::fonts.small);wrapped_text(palette().sub,u8"点击「授权目录」只读核验，或在顶栏「关联工作区」批量选择。");}
        {theme::FontScope small(theme::fonts.small);
         text_color(palette().muted,u8"选择文件查看跨 Agent 记录，或标记为中间产物、最终产物。");}
        const float step=58*s;
        const float h=std::min(float(turn.files.size())*step,std::max(2*step,ImGui::GetContentRegionAvail().y*(has_file?.48f:1.f)));
        ImGui::PushID(turn.session_id.c_str());ImGui::BeginChild("##related",{0,h});
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing,{4*s,0});
        ImGuiListClipper clip;clip.Begin(int(turn.files.size()),step);
        while(clip.Step())for(int i=clip.DisplayStart;i<clip.DisplayEnd;++i) {
            const auto& f=turn.files[std::size_t(i)];ImGui::PushID(i);
            const auto p=ImGui::GetCursorScreenPos();auto* draw=ImGui::GetWindowDrawList();
            const auto w=ImGui::GetContentRegionAvail().x,open=button_width(u8"打开位置",8*s);
            const auto status=f.write_success?EvidenceStatus::write_success:f.write_failed?EvidenceStatus::write_failed:
                f.read_only?EvidenceStatus::read_only:f.mention_only?EvidenceStatus::mention_only:EvidenceStatus::unknown;
            const char* label=f.tag==ManualTag::final_deliverable?u8"最终产物":f.tag==ManualTag::intermediate?u8"中间产物":
                f.candidate&&!f.write_success?u8"候选产物":status==EvidenceStatus::mention_only?u8"对话提及":status==EvidenceStatus::read_only?u8"读取":evidence_status_label(status);
            const char* disk=f.existence==DiskExistence::unknown&&!f.authorized?u8"未授权工作区":disk_existence_label(f.existence);
            const bool selected=has_file&&selected_file_key==f.file_key;
            if(ImGui::InvisibleButton("##row",{w-open-8*s,step})) {
                if(selected){has_file=false;selected_file_key.clear();}
                else select_file(f.file_key,f.sample_turn_id);
            }
            const bool hover=ImGui::IsItemHovered();
            if(hover)ImGui::SetTooltip("%s\n%s  %s",f.path.c_str(),f.size_label.c_str(),f.candidate?u8"助手回复中的候选产物":"");
            if(selected||hover)draw->AddRectFilled(p,{p.x+w,p.y+step},selected?palette().selected:palette().hover,6*s);
            float disk_width,label_width;
            {theme::FontScope small(theme::fonts.small);
             disk_width=ImGui::CalcTextSize(disk).x+12*s;label_width=ImGui::CalcTextSize(label).x+12*s;}
            const float disk_x=p.x+w-open-8*s-disk_width;
            const bool show_label=disk_x-p.x>label_width+130*s;
            const float x=show_label?disk_x-label_width-6*s:disk_x;
            const float mid=p.y+step*.5f;
            const auto color=f.directory?palette().amber:palette().accent_ink;
            draw->AddRect({p.x+5*s,mid-6*s},{p.x+18*s,mid+6*s},color,2*s,0,1.4f*s);
            if(f.directory)draw->AddRectFilled({p.x+5*s,mid-9*s},{p.x+12*s,mid-5*s},color,1*s);
            else for(int j:{-2,2})draw->AddLine({p.x+8*s,mid+j*s},{p.x+15*s,mid+j*s},color,s);
            draw_text_elided(draw,{p.x+28*s,mid-20*s},palette().ink,f.display_name,x-p.x-34*s);
            {theme::FontScope small(theme::fonts.small);
             const auto path=f.path.substr(0,f.path.find_last_of("/\\"));
             auto caption=path;
             if(!f.size_label.empty())caption=f.size_label+u8"  ·  "+path;
             draw_text_elided(draw,{p.x+28*s,mid+4*s},palette().muted,caption,x-p.x-34*s);}
            if(show_label)draw_badge_at(draw,{x,mid-10*s},label,f.tag!=ManualTag::none?tag_color(f.tag):f.candidate?palette().accent_ink:evidence_color(status));
            draw_badge_at(draw,{disk_x,mid-10*s},disk,existence_color(f.existence));
            ImGui::SetCursorScreenPos({p.x+w-open,mid-(theme::fonts.body->FontSize+12*s)*.5f});
            file_location_action(f.path,f.existence,f.authorized);
            draw->AddLine({p.x,p.y+step-s},{p.x+w,p.y+step-s},palette().border,s);
            ImGui::SetCursorScreenPos({p.x,p.y+step});ImGui::PopID();
        }
        ImGui::PopStyleVar();ImGui::EndChild();ImGui::PopID();
    }
    void draw_evidence_section() {
        if(!has_file)return;
        const float s=ui_scale();
        section_title(u8"跨 Agent 证据链与手动打标");
        ImGui::Spacing();
        card_begin();
        float badge_width;
        {theme::FontScope small(theme::fonts.small);badge_width=ImGui::CalcTextSize(disk_existence_label(file_evidence.existence)).x+ImGui::CalcTextSize(manual_tag_label(file_evidence.tag)).x+36*s;}
        text_color_str(palette().ink,fit_text(file_evidence.display_name,std::max(40*s,ImGui::GetContentRegionAvail().x-badge_width-24*s)));
        ImGui::SameLine(0.0f, 6.0f * s);
        badge(disk_existence_label(file_evidence.existence),
              existence_color(file_evidence.existence));
        ImGui::SameLine(0.0f, 6.0f * s);
        badge(manual_tag_label(file_evidence.tag), tag_color(file_evidence.tag));
        {theme::FontScope mono(theme::fonts.mono);
         text_color_str(palette().sub,fit_text(file_evidence.path,std::max(20*s,ImGui::GetContentRegionAvail().x-24*s)));
         if(ImGui::IsItemHovered())ImGui::SetTooltip("%s",file_evidence.path.c_str());}
        ImGui::AlignTextToFramePadding();
        text_color_str(palette().sub,fit_text(file_evidence.disk_state,ImGui::GetContentRegionAvail().x-button_width(u8"授权目录",8*s)-32*s));
        ImGui::SameLine(0,10*s);
        file_location_action(file_evidence.path,file_evidence.existence,file_evidence.authorized);

        ImGui::Spacing();
        text_color(palette().sub, u8"人工标签");
        if (chip_button(u8"中间产物", file_evidence.tag == ManualTag::intermediate, palette().amber)) {
            apply_file_tag(ManualTag::intermediate);
        }
        ImGui::SameLine(0.0f, 6.0f * s);
        if (chip_button(u8"最终产物", file_evidence.tag == ManualTag::final_deliverable, palette().green)) {
            apply_file_tag(ManualTag::final_deliverable);
        }
        ImGui::SameLine(0.0f, 6.0f * s);
        if (chip_button(u8"清除标记", file_evidence.tag == ManualTag::none, palette().sub)) {
            apply_file_tag(ManualTag::none);
        }
        card_end();
        ImGui::Spacing();

        if (file_evidence.timeline.empty()) {
            text_color(palette().muted, u8"暂无证据记录，无法形成跨 Agent 证据链。");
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
                draw_text_elided(draw_list, ImVec2(text_x, text_y), palette().ink, head, remaining);
                const float line2_y = badge_pos.y + badge_size.y + 4.0f * s;
                draw_text_elided(draw_list, ImVec2(cell_pos.x, line2_y), palette().muted, event.timestamp,
                                 cell_width);
                draw_text_elided(draw_list, ImVec2(cell_pos.x, line2_y + line_height + 3.0f * s),
                                 palette().sub, event.summary, cell_width);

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
        const float s=ui_scale();
        if(!trace_notice.empty()&&!trace_notice_error){wrapped_str(palette().green,trace_notice);ImGui::Spacing();}
        const auto row=ImGui::GetCursorScreenPos();const float width=ImGui::GetContentRegionAvail().x,height=ImGui::GetFrameHeight();
        if(has_turn) {
            const float copy_w=button_width(u8"复制整轮"),export_w=button_width(u8"脱敏导出 MD"),actions_w=copy_w+export_w+8*s;
            {theme::FontScope heading(theme::fonts.heading);const auto shown=fit_text(turn.session_title,std::max(40*s,width-actions_w-16*s));
             ImGui::GetWindowDrawList()->AddText(ImVec2(row.x,row.y+(height-ImGui::GetFontSize())*.5f),palette().ink,shown.c_str());}
            ImGui::SetCursorScreenPos(ImVec2(row.x+width-actions_w,row.y));
            if(secondary_button(u8"复制整轮")){const auto result=win::copy_text_to_clipboard(owner_hwnd,turn.content);notify_trace(result.ok,result.message);}
            ImGui::SetCursorScreenPos(ImVec2(row.x+width-export_w,row.y));
            if(primary_button(u8"脱敏导出 MD"))open_export_modal();
            ImGui::SetCursorScreenPos(ImVec2(row.x,row.y+height+8*s));
            badge(fit_text(turn.agent_name,width*.4f).c_str(),agent_color(turn.agent_name));ImGui::SameLine(0,8*s);
            {theme::FontScope small(theme::fonts.small);const auto meta=turn.project_name+u8" · "+display_time(turn.timestamp);
             text_color_str(palette().sub,fit_text(meta,ImGui::GetContentRegionAvail().x));}
            if(ImGui::IsItemHovered())ImGui::SetTooltip("%s\n%s",turn.session_title.c_str(),turn.project_name.c_str());
            ImGui::Spacing();draw_turn_picker();draw_location_card();draw_turn_detail();
            ImGui::Separator();draw_session_files();
        } else {
            ImGui::SetCursorScreenPos(ImVec2(row.x,row.y+(height-theme::fonts.heading->FontSize)*.5f));
            section_title(u8"当前会话与轮次");ImGui::SetCursorScreenPos(ImVec2(row.x,row.y+height+8*s));
            draw_empty_hint(u8"尚未选择轮次",u8"在中间列表中选择会话或关键词命中轮次，即可查看存放位置、只读详情与脱敏导出。");
            ImGui::Spacing();ImGui::Separator();ImGui::Spacing();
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
        ImGui::PushStyleColor(ImGuiCol_ChildBg, palette().surface);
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
        if (primary_button(u8"+ 新建")) add_snippet();
        if (!rules_notice.empty()) {
            const float width = ImGui::GetContentRegionAvail().x;
            if (width > 40.0f * s) {
                text_color_str(rules_notice_error ? palette().red : palette().green,
                               fit_text(rules_notice, width));
            }
        }

        const float list_height = std::max(140.0f * s,
                                           ImGui::GetContentRegionAvail().y * 0.34f);
        ImGui::PushStyleColor(ImGuiCol_ChildBg, palette().canvas);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(8.0f * s, 7.0f * s));
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(6.0f * s, 5.0f * s));
        ImGui::BeginChild("##snippet_list", ImVec2(0.0f, list_height),
                          ImGuiChildFlags_Borders | ImGuiChildFlags_AlwaysUseWindowPadding);
        if (snippets.empty()) {
            wrapped_text(palette().muted, u8"暂无规则片段，点击「新增片段」开始编辑。");
        } else {
            for (std::size_t index = 0; index < snippets.size(); ++index) {
                const bool is_selected = selected_snippet == static_cast<int>(index);
                const bool has_draft = snippet_drafts.find(snippets[index].id) != snippet_drafts.end();
                const auto row_start=ImGui::GetCursorScreenPos();
                const auto row_extent=ImGui::GetContentRegionAvail().x;
                ImGui::GetWindowDrawList()->AddRectFilled(row_start,ImVec2(row_start.x+row_extent,row_start.y+39*s),is_selected?palette().selected:palette().surface,7*s);
                ImGui::Dummy(ImVec2(0,3*s));ImGui::Indent(7*s);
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
                ImU32 title_color = snippets[index].enabled ? palette().ink : palette().muted;
                if (has_draft) title_color = palette().amber;
                ImGui::PushStyleColor(ImGuiCol_Text, title_color);
                const bool clicked = ImGui::Selectable(label.c_str(), is_selected, 0,
                                                       ImVec2(row_width, 0.0f));
                ImGui::PopStyleColor();
                if (clicked && selected_snippet != static_cast<int>(index)) {
                    selected_snippet = static_cast<int>(index);
                    load_snippet_into_editor();
                }
                ImGui::PopID();ImGui::Unindent(7*s);ImGui::Dummy(ImVec2(0,4*s));
            }
        }
        ImGui::EndChild();
        ImGui::PopStyleVar();
        ImGui::PopStyleVar();
        ImGui::PopStyleColor();

        ImGui::Spacing();
        ImGui::Separator();
        ImGui::Spacing();
        ImGui::PushStyleColor(ImGuiCol_ChildBg,palette().elevated);
        ImGui::BeginChild("##managed_block_note",ImVec2(0,78*s),ImGuiChildFlags_AlwaysUseWindowPadding);
        {theme::FontScope font(theme::fonts.small);text_color(palette().accent_ink,u8"受管区块");
         wrapped_text(palette().sub,u8"只同步受管区块，区块外内容保留。先预览 Diff，再确认写入。");}
        ImGui::EndChild();ImGui::PopStyleColor();ImGui::Spacing();
        section_title(u8"编辑片段");
        ImGui::Spacing();

        if (selected_snippet < 0 || selected_snippet >= static_cast<int>(snippets.size())) {
            wrapped_text(palette().muted, u8"请选择左侧片段，或点击「新增片段」。");
            return;
        }

        text_color(palette().sub, u8"片段标题");
        ImGui::SetNextItemWidth(-1.0f);
        if (input_text_string("##snippet_title", snippet_title)) {
            snippet_dirty = true;
            update_current_draft();
            invalidate_sync_preview(true);
        }
        ImGui::Spacing();
        text_color(palette().sub, u8"片段正文");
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
            badge(u8"未保存草稿", palette().amber);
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
        if (secondary_button(u8"授权规则目录")) {
            global_profiles.clear();
            ImGui::OpenPopup("##authorize_rule_root");
        }
        if (ImGui::BeginPopup("##authorize_rule_root")) {
            if (body_button(u8"探测全局规则目录")) {
                const auto result = guarded([&]() {
                    global_profiles = backend->probe_global_rule_directories();
                    return ActionResult{!global_profiles.empty(), u8"未发现可用候选"};
                });
                if (!result.ok) notify_toolbar(false, result.message);
            }
            for (const auto& profile : global_profiles) {
                ImGui::PushID(profile.id.c_str());
                text_color_str(palette().sub, profile.path);
                if (!profile.diagnostic.empty()) text_color_str(palette().amber, profile.diagnostic);
                if (ImGui::MenuItem((u8"授权 " + profile.name).c_str())) {
                    const auto result = guarded([&]() { return backend->add_rule_directory(profile.path, RuleScope::global); });
                    if (result.ok) reload_rule_data(true);
                    notify_toolbar(result.ok, result.message);
                }
                ImGui::PopID();
            }
            ImGui::Separator();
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
        text_color_str(palette().muted, u8"已勾选 " + std::to_string(selected_editable_count()) +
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
            if (focused) ImGui::TableSetBgColor(ImGuiTableBgTarget_RowBg1, palette().selected);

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
                ImGui::TableSetBgColor(ImGuiTableBgTarget_RowBg0, palette().hover);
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
            const ImU32 name_color = target.editable ? palette().ink : palette().muted;
            const ImU32 path_color = target.editable ? palette().muted : with_alpha(palette().muted, 150);
            const float text_y = cell_pos.y + 5.0f * s;
            const float name_width = ImGui::CalcTextSize(target.display_name.c_str()).x;
            const bool show_path = cell_width - name_width - 14.0f * s > 24.0f * s;
            draw_text_elided(draw_list, ImVec2(cell_pos.x, text_y), name_color, target.display_name,
                             cell_width);
            if (show_path) {
                const float path_x = cell_pos.x + name_width + 10.0f * s;
                theme::FontScope mono(theme::fonts.mono);
                draw_text_elided(draw_list, ImVec2(path_x, text_y), path_color, target.path,
                                 cell_pos.x + cell_width - path_x);
            }

            ImGui::TableNextColumn();
            ImVec2 scope_pos = ImGui::GetCursorScreenPos();
            scope_pos.y += 5.0f * s;
            draw_badge_at(ImGui::GetWindowDrawList(), scope_pos, rule_scope_label(target.scope),
                          target.scope == RuleScope::global ? palette().blue : palette().green);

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
        const bool can_rollback = sync_status.can_rollback && !sync_status.last_batch_id.empty();

        section_title(u8"Diff 预览");
        ImGui::SameLine(0.0f, 10.0f * s);
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(9.0f * s, 5.0f * s));
        if (secondary_button(u8"生成预览 Diff")) generate_sync_preview(false);
        ImGui::SameLine(0.0f, 6.0f * s);
        const bool can_sync = has_sync_preview && !sync_preview_invalidated && sync_preview.ok &&
                              !sync_preview.plan_token.empty() && sync_preview.changed_files > 0 && !snippet_dirty;
        if (primary_button(u8"确认并原子同步", can_sync)) request_sync_confirm = true;
        ImGui::SameLine(0.0f, 6.0f * s);
        if (danger_button(u8"回滚上次同步", can_rollback)) request_restore_preview();
        ImGui::PopStyleVar();

        std::string display_message = has_sync_preview ? sync_preview.message : sync_status.message;
        if (sync_preview_invalidated && sync_status.stage != RuleSyncStage::failed)
            display_message = u8"预览已作废，请重新点击「生成预览 Diff」";
        badge(can_sync ? rule_sync_stage_label(RuleSyncStage::preview_ready) : u8"待生成预览",
              can_sync ? palette().blue : palette().sub);
        ImGui::SameLine(0.0f, 7.0f * s);
        {
            const float message_width = ImGui::GetContentRegionAvail().x;
            text_color_str(!has_sync_preview && sync_status.stage == RuleSyncStage::failed ? palette().red : palette().sub,
                           fit_text(display_message, message_width));
        }
        if (sync_status.can_rollback && !sync_status.last_target_name.empty()) {
            text_color_str(palette().muted, fit_text(u8"上次同步：" + sync_status.last_target_name + u8" / " +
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
            text_color_str(palette().muted, fit_text(u8"目标：" + selected_preview.target_name + u8" / " +
                                                 selected_preview.target_path,
                                             ImGui::GetContentRegionAvail().x));
            {theme::FontScope mono(theme::fonts.mono);
             const auto hashes=selected_preview.before_sha256.substr(0,12)+"  →  "+selected_preview.after_sha256.substr(0,12);
             badge(hashes.c_str(),palette().sub,theme::fonts.mono);
             if(ImGui::IsItemHovered())ImGui::SetTooltip("before SHA-256: %s\nafter SHA-256:  %s",selected_preview.before_sha256.c_str(),selected_preview.after_sha256.c_str());}
            if (!selected_preview.managed_block_note.empty()) {
                wrapped_str(palette().muted, u8"受管区块说明：" + selected_preview.managed_block_note);
            }
            if (selected_preview.up_to_date) {
                text_color(palette().green, u8"没有差异：该目标内容与启用片段一致。");
            } else {
                text_color_str(palette().blue, u8"变更统计：+" + std::to_string(selected_preview.added_lines) +
                                             u8" 新增行 / -" +
                                             std::to_string(selected_preview.removed_lines) +
                                             u8" 删除行");
            }
        } else if (snippet_dirty) {
            wrapped_text(palette().amber, u8"当前片段有未保存的修改，请先保存后再生成预览 Diff。");
        } else if (sync_preview_invalidated) {
            wrapped_text(palette().amber,
                         u8"目标选择或规则片段已变更，请重新生成预览 Diff 后再确认同步。");
        } else {
            text_color(palette().muted, u8"点击「生成预览 Diff」查看整批受影响文件的逐行差异。");
        }
        ImGui::PopStyleVar();

        ImGui::Spacing();
        ImVec2 diff_size = ImGui::GetContentRegionAvail();
        if (diff_size.y < 60.0f * s) diff_size.y = 60.0f * s;
        ImGui::PushStyleColor(ImGuiCol_ChildBg, palette().canvas);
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
                text_color(palette().muted, u8"该文件没有差异。");
                ImGui::Unindent(8.0f * s);
            }
        } else {
            ImGui::Dummy(ImVec2(0.0f, 4.0f * s));
            ImGui::Indent(8.0f * s);
            text_color(palette().muted, u8"暂无可显示的 Diff 内容。");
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
        if (!begin_modal(modal_id,660)) return;
        if (!export_preview.ok) {
            wrapped_str(palette().red,
                        export_preview.error.empty() ? std::string(u8"无法生成导出预览")
                                                     : export_preview.error);
        } else {
            wrapped_text(palette().ink, u8"脱敏预览（只读快照，导出只使用该预览快照）");
            const std::string info = u8"已脱敏 " + std::to_string(export_preview.redacted_items) +
                                     u8" 处敏感信息；导出内容保持只读来源不变。";
            wrapped_str(palette().sub, info);
            if (export_preview_buf.empty()) export_preview_buf.push_back('\0');
            ImGui::InputTextMultiline("##export_preview", export_preview_buf.data(),
                                      export_preview_buf.size(), ImVec2(-1, std::min(220*s,ImGui::GetIO().DisplaySize.y*.32f)),
                                      ImGuiInputTextFlags_ReadOnly);
            wrapped_str(palette().muted, u8"建议文件名：" + export_preview.suggested_filename);
            wrapped_str(palette().muted, u8"预览快照标识：" + export_preview.preview_id);
        }
        if (!export_modal_notice.empty()) {
            wrapped_str(export_modal_notice_error ? palette().red : palette().green, export_modal_notice);
        }
        ImGui::Spacing();
        if (export_preview.ok) {
            if (secondary_button(u8"复制 Markdown")) {
                const win::DialogResult result =
                    win::copy_text_to_clipboard(owner_hwnd, export_preview.markdown_text);
                export_modal_notice = result.message;
                export_modal_notice_error = !result.ok;
                if (result.ok) notify_toolbar(true, result.message);
            }
            modal_cancel(u8"导出到文件...",true);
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
        } else modal_cancel();
        ImGui::EndPopup();
    }

    void draw_sync_confirm_modal() {
        const char* modal_id = u8"确认同步计划##sync_modal";
        if (request_sync_confirm) {
            ImGui::OpenPopup(modal_id);
            request_sync_confirm = false;
        }
        if (!begin_modal(modal_id,640)) return;
        const bool has_plan = has_sync_preview && !sync_preview.plan_token.empty() &&
                              sync_preview.changed_files > 0;
        wrapped_text(palette().ink, u8"即将按当前预览计划写入以下目标文件的受管区块：");
        if (!has_plan) {
            wrapped_text(palette().amber, u8"当前没有可确认的预览计划，请先生成预览 Diff。");
        } else {
            ImGui::SetNextWindowSizeConstraints({0,0},{ImGui::GetIO().DisplaySize.x,ImGui::GetIO().DisplaySize.y*.4f});
            ImGui::BeginChild("##sync_files",{0,0},ImGuiChildFlags_AutoResizeY|ImGuiChildFlags_Borders);
            for (const auto& file : sync_preview.files) {
                if (file.up_to_date) continue;
                wrapped_str(palette().sub, std::string(u8"- ") + file.target_name + "  /  " +
                                           file.target_path + "  (+" +
                                           std::to_string(file.added_lines) + " / -" +
                                           std::to_string(file.removed_lines) + ")");
            }
            ImGui::EndChild();
        }
        wrapped_text(palette().amber,
                     u8"异常时会尝试倒序补偿，不承诺跨文件强原子；非受管区块内容保持逐字节不变。");
        wrapped_text(palette().muted, u8"确认时仅提交当前 plan_token，不会重新计算或写入未预览的文件。");
        ImGui::Spacing();
        modal_cancel(u8"确认并同步");
        if (primary_button(u8"确认并同步", has_plan)) {
            apply_sync_confirmed();
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }

    void draw_restore_confirm_modal() {
        const float s = ui_scale();
        const char* modal_id = u8"确认回滚（反向 Diff 预览）##restore_modal";
        if (request_restore_confirm) {
            ImGui::OpenPopup(modal_id);
            request_restore_confirm = false;
        }
        bool dismissed=false;
        if (!begin_modal(modal_id,800,0,&dismissed)) {
            if(dismissed)invalidate_restore_preview();
            return;
        }
        if (!has_restore_preview || !restore_preview.ok || restore_preview.restore_plan_token.empty()) {
            wrapped_text(palette().amber, u8"反向 Diff 预览已失效，请重新点击「回滚上次同步」。");
            ImGui::Spacing();
            if(modal_cancel())invalidate_restore_preview();
            ImGui::EndPopup();
            return;
        }
        wrapped_text(palette().ink, u8"以下为反向 Diff 预览，确认后将按 restore_plan_token 回滚：");
        wrapped_str(palette().sub, u8"批次 " + restore_preview.batch_id + u8" / " +
                                    restore_preview.message);
        const float content_width = ImGui::GetContentRegionAvail().x;
        ImGui::PushStyleColor(ImGuiCol_ChildBg, palette().canvas);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(8.0f * s, 8.0f * s));
        ImGui::BeginChild("##restore_files", ImVec2(content_width, std::min(360*s,ImGui::GetIO().DisplaySize.y*.42f)),
                          ImGuiChildFlags_Borders | ImGuiChildFlags_AlwaysUseWindowPadding);
        for (std::size_t index = 0; index < restore_preview.files.size(); ++index) {
            const RuleDiffPreview& file = restore_preview.files[index];
            ImGui::PushID(static_cast<int>(index));
            std::string heading = file.target_name + "  [+" + std::to_string(file.added_lines) +
                                  " / -" + std::to_string(file.removed_lines) + "]";
            text_color_str(palette().ink, heading);
            wrapped_str(palette().muted, file.target_path);
            wrapped_str(palette().sub, u8"前 SHA-256  " + file.before_sha256);
            wrapped_str(palette().sub, u8"后 SHA-256  " + file.after_sha256);
            if (!file.managed_block_note.empty()) wrapped_str(palette().muted, file.managed_block_note);
            const float row_h = ImGui::GetTextLineHeight() + 4.0f * s;
            float diff_height = static_cast<float>(file.lines.size()) * row_h + 12.0f * s;
            if (diff_height < 56.0f * s) diff_height = 56.0f * s;
            if (diff_height > 150.0f * s) diff_height = 150.0f * s;
            ImGui::PushStyleColor(ImGuiCol_ChildBg, palette().surface);
            ImGui::BeginChild("##restore_diff", ImVec2(0.0f, diff_height),
                              ImGuiChildFlags_Borders | ImGuiChildFlags_AlwaysUseWindowPadding,
                              ImGuiWindowFlags_HorizontalScrollbar);
            if (file.lines.empty()) {
                text_color(palette().muted, u8"该文件没有差异。");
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
        wrapped_text(palette().amber,
                     u8"确认后将调用 apply_restore_batch(batch_id, restore_plan_token) 写入上述反向变更；异常时会尝试倒序补偿，不承诺跨文件强原子。");
        ImGui::Spacing();
        if(modal_cancel(u8"确认回滚"))invalidate_restore_preview();
        if (danger_button(u8"确认回滚")) {
            apply_restore_confirmed();
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }

    void draw_delete_confirm_modal() {
        const char* modal_id = u8"确认删除片段##delete_modal";
        if (request_delete_confirm) {
            ImGui::OpenPopup(modal_id);
            request_delete_confirm = false;
        }
        if (!begin_modal(modal_id,520)) return;
        wrapped_text(palette().ink,
                     (u8"确认删除规则片段「" + pending_delete_title + u8"」？").c_str());
        wrapped_text(palette().amber,
                     u8"此操作会改变后续生成的规则内容，但不会自动写入目标文件。");
        ImGui::Spacing();
        modal_cancel(u8"确认删除");
        if (danger_button(u8"确认删除")) {
            confirm_delete_snippet(pending_delete_id);
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }

    void draw_agent_probe_modal() {
        const auto s = ui_scale();
        const char* modal_id = u8"探测本机 Agent 目录##agent_probe";
        if (request_agent_probe) { ImGui::OpenPopup(modal_id); request_agent_probe = false; }
        if (!begin_modal(modal_id,820)) return;
        wrapped_text(palette().sub, u8"默认全部不勾选。仅检查目录是否存在，确认授权后读取会话。");
        if (secondary_button(u8"选择自定义目录探测（如 C:\\agent）")) {
            const auto picked = win::pick_folder(owner_hwnd, u8"选择自定义目录探测");
            if (picked.ok) {
                pending_scan=ScanRequest{ScanKind::custom_probe,picked.path_utf8};
                ImGui::CloseCurrentPopup();
            } else if (!picked.cancelled) probe_message = picked.message;
        }
        if (!probe_message.empty()) wrapped_str(palette().sub, probe_message);
        ImGui::BeginChild("##agent_candidates", ImVec2(0,std::min(400*s,ImGui::GetIO().DisplaySize.y*.48f)), true);
        for (auto& candidate : agent_candidates) {
            ImGui::PushID(candidate.id.c_str());
            const bool available = candidate.existence == DiskExistence::exists;
            if (!available) ImGui::BeginDisabled(true);
            ImGui::Checkbox(candidate.name.c_str(), &candidate.selected);
            if (!available) ImGui::EndDisabled();
            ImGui::SameLine();
            text_color(available ? palette().green : palette().muted, disk_existence_label(candidate.existence));
            wrapped_str(palette().sub, candidate.path);
            wrapped_str(palette().muted, std::string(u8"适配器：") + candidate.adapter_kind);
            if (!candidate.diagnostic.empty()) wrapped_str(palette().amber, candidate.diagnostic);
            ImGui::Separator(); ImGui::PopID();
        }
        if (agent_candidates.empty()) wrapped_text(palette().muted, u8"暂无候选目录");
        ImGui::EndChild();
        std::vector<std::string> selected;
        for (const auto& candidate : agent_candidates) if (candidate.selected && candidate.existence == DiskExistence::exists) selected.push_back(candidate.id);
        modal_cancel(u8"授权并扫描所选");
        if (primary_button(u8"授权并扫描所选", !selected.empty())) {
            pending_scan=ScanRequest{ScanKind::candidates,{},std::move(selected)};
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }

    void draw_workspace_modal() {
        const auto s=ui_scale();const char* id=u8"关联工作区  ·  只读核验##workspaces_modal";
        if(request_workspace) {
            request_workspace=false;
            ImGui::OpenPopup(id);
        }
        if(!begin_modal(id,860,650))return;
        if(ImGui::Checkbox(u8"扫描会话时自动授权涉及的本地项目目录（仅只读核验存在性，绝不写入）",&auto_workspaces)) {
            pending_scan=ScanRequest{ScanKind::workspace_auto};pending_scan->enable_auto=auto_workspaces;
            ImGui::CloseCurrentPopup();
        }
        {theme::FontScope small(theme::fonts.small);
         wrapped_text(palette().sub,u8"开启后，每次扫描或重扫会自动把对话中出现的本地工程目录加入只读核验区（自动跳过系统目录和已删除目录）。");}
        ImGui::Separator();
        const auto lower=[](std::string text){for(auto& c:text)if(c>='A'&&c<='Z')c=char(c+32);return text;};
        ImGui::SetNextItemWidth(std::min(320*s,ImGui::GetContentRegionAvail().x*.4f));
        ImGui::InputTextWithHint("##workspace_filter",u8"筛选目录，如 3DGS 或 Captures",workspace_filter,sizeof(workspace_filter));
        const auto filter=lower(workspace_filter);
        const auto matches=[&](const std::string& path){return filter.empty()||lower(path).find(filter)!=std::string::npos;};
        ImGui::SameLine();
        if(small_secondary_button(u8"全选推荐"))for(auto& item:suggestions)if(matches(item.path))item.checked=true;
        const auto button_center=[](){
            const auto a=ImGui::GetItemRectMin(),b=ImGui::GetItemRectMax();
            return ImVec2((a.x+b.x)*.5f,(a.y+b.y)*.5f);
        };
        select_all_at=button_center();
        if(ImGui::IsItemHovered())ImGui::SetTooltip(u8"仅勾选当前筛选出的目录");
        ImGui::SameLine();
        if(small_secondary_button(u8"取消全选"))for(auto& item:suggestions)item.checked=false;
        clear_all_at=button_center();
        ImGui::SameLine();
        const auto selected=std::count_if(suggestions.begin(),suggestions.end(),[](const auto& item){return item.checked;});
        badge((u8"已选 "+std::to_string(selected)).c_str(),palette().blue);
        const float body=ImGui::GetContentRegionAvail().y-ImGui::GetFrameHeightWithSpacing()-ImGui::GetStyle().ItemSpacing.y;
        const float granted=workspaces.empty()?std::min(body*.35f,84*s):body*.36f;
        ImGui::BeginChild("##recommendations",{0,std::max(64*s,body-granted)},true);
        section_title(u8"建议关联的目录");
        bool any=false;
        for(std::size_t i=0;i<suggestions.size();++i) {
            auto& choice=suggestions[i];if(!matches(choice.path))continue;
            any=true;ImGui::PushID(int(i));ImGui::Checkbox("##allow",&choice.checked);ImGui::SameLine();
            badge(choice.frequency?(std::to_string(choice.frequency)+u8" 次").c_str():u8"手动",palette().blue);ImGui::SameLine();
            wrapped_str(palette().ink,choice.path);ImGui::PopID();
        }
        if(!any)text_color(palette().muted,u8"暂无匹配的推荐，可手动选择目录。");
        ImGui::EndChild();
        ImGui::BeginChild("##roots",{0,std::max(52*s,granted)},true);
        section_title(u8"已授权工作区");
        if(workspaces.empty())text_color(palette().muted,u8"暂未关联外部目录");
        for(std::size_t i=0;i<workspaces.size();++i){
            const auto& path=workspaces[i];if(!matches(path))continue;
            ImGui::PushID(int(i));
            auto it=std::find(removed_workspaces.begin(),removed_workspaces.end(),path);
            const bool remove=it!=removed_workspaces.end();
            if(small_secondary_button(remove?u8"撤销移除":u8"移除")) {
                if(remove)removed_workspaces.erase(it);else removed_workspaces.push_back(path);
            }
            ImGui::SameLine();wrapped_str(remove?palette().red:palette().ink,path);ImGui::PopID();
        }
        ImGui::EndChild();
        if(secondary_button(u8"手动选择目录...")) {
            const auto picked=win::pick_folder(owner_hwnd,u8"选择工程或产物目录");
            if(picked.ok){workspace_filter[0]=0;suggestions.insert(suggestions.begin(),{picked.path_utf8,0,true});}
            else if(!picked.cancelled)notify_toolbar(false,picked.message);
        }
        std::vector<std::string> grants;
        for(const auto& choice:suggestions)if(choice.checked)grants.push_back(choice.path);
        modal_cancel(u8"确认授权并刷新",true);
        if(primary_button(u8"确认授权并刷新",!grants.empty()||!removed_workspaces.empty())) {
            pending_scan=ScanRequest{ScanKind::workspace,{},grants,removed_workspaces};ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }
    void draw_modals() {
        draw_workspace_modal();
        draw_notice_details();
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
            text_color(palette().sub, u8"未连接数据后端");
            return;
        }
        ensure_loaded();
        if(auto completed=scan.poll())finish_scan(std::move(*completed));
        const bool busy=scan.active();
        ImGui::BeginDisabled(busy);
        draw_top_bar();
        ImGui::EndDisabled();
        if(busy)draw_scan_banner();else draw_error_banner();
        ImGui::BeginDisabled(busy);
        if (active_tab == 0) draw_trace_tab();
        else draw_rulesync_tab();
        ImGui::EndDisabled();
        if(!busy)draw_modals();
        // Transfer exclusive backend access only after all widgets have finished
        // reading this frame. Captures contain owned strings, never ImGui buffers.
        if(pending_scan && !busy) {
            auto request=std::move(*pending_scan);pending_scan.reset();
            auto filters=capture_filters();
            if(workspace_refresh(request.kind)) {
                if(has_turn)request.turn_id=selected_turn_id;
                if(has_file){request.file_key=selected_file_key;request.file_turn_id=selected_file_turn_id;}
            } else filters.offset=0;
            try {scan.start(*backend,std::move(request),std::move(filters));}
            catch(const std::exception& error){notify_toolbar(false,error.what());}
        }
    }
};

GuiPanels::GuiPanels(IGuiBackend* backend) : impl_(std::make_unique<Impl>()) {
    impl_->backend = backend;
}

GuiPanels::~GuiPanels() = default;
bool GuiPanels::scanning() const noexcept {return impl_->scan.active();}
bool GuiPanels::stop_for_close() {
    impl_->scan.request_shutdown();
    (void)impl_->scan.poll();
    return !scanning();
}

void GuiPanels::set_backend(IGuiBackend* backend) {
    if (impl_->backend == backend) return;
    impl_->scan.shutdown();
    impl_->pending_scan.reset();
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
    impl_->request_details = false;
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

// Hidden demo only: exercise real ImGui hit testing, never the OS pointer.
// Each cycle opens the modal, lets layout settle, presses/releases a control,
// and renders a further frame so the next cycle can assert it actually closed.
bool GuiPanels::prepare_diagnostic_smoke(int frame) {
    auto& io=ImGui::GetIO();
    io.ClearEventsQueue();
    io.DeltaTime=1.f/30;
    const auto& layout=impl_->diagnostic_layout;
    if(frame>=21) {
        if(frame==21) {
            if(layout.visible)return false;
            impl_->toolbar_notice.clear();
            impl_->select_turn("t-th-002-2",true);
            impl_->suggestions=impl_->backend->suggest_external_workspace_roots();
            impl_->request_workspace=true;
        }
        const auto& choices=impl_->suggestions;
        if(choices.empty()||impl_->auto_workspaces)return false;
        if(frame==24||frame==26||frame==28) {
            for(const auto& item:choices)if(item.checked!=(frame==26))return false;
        }
        if(frame>=24&&frame<=27) {
            const auto at=frame<26?impl_->select_all_at:impl_->clear_all_at;
            if(at.x<=0||at.x>=io.DisplaySize.x||at.y<=0||at.y>=io.DisplaySize.y)return false;
            io.AddMousePosEvent(at.x,at.y);io.AddMouseButtonEvent(0,frame%2==0);
        }
        if(frame==28||frame==29)io.AddKeyEvent(ImGuiKey_Escape,frame==28);
        return true;
    }
    const int cycle=frame/7, step=frame%7;
    if(step==0) {
        if(layout.visible)return false;
        impl_->toolbar_notice.show({false,u8"扫描完成：已收录 2 · 失败 1",{
            {"",u8"Antigravity (Orca)  |  已收录 1"},
            {"",u8"Antigravity (本地 .gemini)  |  已收录 1"},
            {"SCAN_LINK_OR_ACCESS_REFUSED",R"(SCAN_LINK_OR_ACCESS_REFUSED  |  C:\Users\demo\AppData\Roaming\orca\agy-sessions\synthetic-session\brain\synthetic-uuid\evil_link:0)",true}}});
        impl_->request_details=true;
    } else if(step==4||step==5) {
        if(step==4&&(!layout.visible||!layout.aligned||!layout.wrapped))return false;
        if(cycle==2)io.AddKeyEvent(ImGuiKey_Escape,step==4);
        else {
            const auto at=cycle==0?layout.dismiss:layout.close;
            io.AddMousePosEvent(at.x,at.y);
            io.AddMouseButtonEvent(0,step==4);
        }
    }
    return true;
}

void GuiPanels::draw(void* owner_hwnd) {
    if (!impl_) return;
    impl_->owner_hwnd = owner_hwnd;
    impl_->draw();
}

} // namespace agenttrace::gui
