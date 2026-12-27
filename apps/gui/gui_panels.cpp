#include "gui_panels.hpp"
#include "scan_task.hpp"
#include "agenttrace/store.hpp"
#include <unordered_set>

#include "imgui.h"
#include "gui_theme.hpp"
#include "gui_widgets.hpp"
#include "gui_editor.hpp"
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

using widgets::Icon;
using widgets::Kind;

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

// One visible line never needs more than this many bytes; logs can be megabytes long.
constexpr std::size_t line_byte_limit = 2048;

std::string fit_text(std::string_view input, float max_width) {
    if (max_width <= 0.0f) return {};
    std::size_t length = std::min(input.size(), line_byte_limit);
    while (length < input.size() && length > 0 && (static_cast<unsigned char>(input[length]) & 0xC0) == 0x80) --length;
    const bool cut = length < input.size();
    const auto text = single_line_text(input.substr(0, length));
    if (!cut && ImGui::CalcTextSize(text.c_str()).x <= max_width) return text;
    const float room = max_width - ImGui::CalcTextSize("...").x;
    if (room <= 0.0f) return "...";
    const char* begin = text.c_str();
    const char* rest = begin;
    ImGui::GetFont()->CalcTextSizeA(ImGui::GetFontSize(), room, 0.0f, begin, begin + text.size(), &rest);
    return text.substr(0, static_cast<std::size_t>(rest - begin)) + "...";
}

// Paths are identified by their tail, so drop leading folders instead.
std::string fit_path(const std::string& path, float max_width) {
    if (max_width <= 0.0f) return {};
    if (ImGui::CalcTextSize(path.c_str()).x <= max_width) return path;
    float room = max_width - ImGui::CalcTextSize("...").x;
    std::size_t at = path.size();
    while (at > 0) {
        std::size_t previous = at - 1;
        while (previous > 0 && (static_cast<unsigned char>(path[previous]) & 0xC0) == 0x80) --previous;
        room -= ImGui::GetFont()->CalcTextSizeA(ImGui::GetFontSize(), 1e9f, 0.0f, path.data() + previous, path.data() + at).x;
        if (room < 0.0f) break;
        at = previous;
    }
    return "..." + path.substr(at);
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
    widgets::keep_text_on_escape(label);
    const ImGuiInputTextFlags final_flags = flags | ImGuiInputTextFlags_CallbackResize;
    return ImGui::InputTextMultiline(label, value.data(), value.capacity() + 1, size,
                                     final_flags, string_resize_callback, &value);
}

void draw_text_elided(ImDrawList* draw_list, const ImVec2& pos, ImU32 color, const std::string& text,
                      float max_width) {
    const std::string shown = fit_text(text, max_width);
    draw_list->AddText(pos, color, shown.c_str());
}

ImVec2 draw_badge_at(ImDrawList* draw_list, const ImVec2& pos, const char* label, ImU32 color, Icon icon=Icon::none) {
    theme::FontScope font(theme::fonts.small);
    const ImVec2 text_size = ImGui::CalcTextSize(label);
    const float s = ui_scale(), lead = icon==Icon::none ? 0.f : 18.f*s;
    const ImVec2 pad(7.0f * s, 2.0f * s);
    const ImVec2 size(text_size.x + lead + pad.x * 2.0f, text_size.y + pad.y * 2.0f);
    const ImVec2 end(pos.x + size.x, pos.y + size.y);
    draw_list->AddRectFilled(pos, end, theme::pill_background(color), size.y * 0.5f);
    draw_list->AddRect(pos, end, widgets::faded(color, .22f), size.y * 0.5f, 0, s);
    widgets::draw_icon(draw_list, icon, {pos.x + pad.x + 7*s, pos.y + size.y*.5f}, 15*s, color, 2.f);
    draw_list->AddText(ImVec2(pos.x + pad.x + lead, pos.y + pad.y), color, label);
    return size;
}

void badge(const char* label, ImU32 color, Icon icon=Icon::none) {
    const ImVec2 pos = ImGui::GetCursorScreenPos();
    const ImVec2 size = draw_badge_at(ImGui::GetWindowDrawList(), pos, label, color, icon);
    ImGui::Dummy(size);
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
std::string display_time(const std::string& stamp) {return single_line_text(agenttrace::local_timestamp(stamp));}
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

float button_width(const char* label,Icon icon=Icon::none,float padding=-1.f) {
    theme::FontScope font(theme::fonts.body);
    return widgets::button_width(label,icon,padding<0?ImGui::GetStyle().FramePadding.x:padding,ui_scale());
}
float small_button_width(const char* label,Icon icon=Icon::none){return button_width(label,icon,8*ui_scale());}
bool styled_button(Kind kind,Icon icon,const char* label,bool enabled=true,ImVec2 size={0,0},ImU32 ink=0) {
    theme::FontScope font(theme::fonts.body);
    widgets::ButtonOptions options;
    options.kind=kind;options.icon=icon;options.enabled=enabled;options.size=size;options.ink=ink;
    return widgets::button(label,options,ui_scale());
}
bool primary_button(const char* label,bool enabled=true,Icon icon=Icon::none){return styled_button(Kind::primary,icon,label,enabled);}
bool secondary_button(const char* label,bool enabled=true,Icon icon=Icon::none){return styled_button(Kind::neutral,icon,label,enabled);}
bool danger_button(const char* label,bool enabled=true,Icon icon=Icon::none){return styled_button(Kind::danger,icon,label,enabled);}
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
    const bool close=styled_button(Kind::ghost,Icon::close,"##dismiss",true,{side,side});
    if(layout) { layout->visible=true; layout->record_button(true); }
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

bool small_secondary_button(const char* label,bool enabled=true,Icon icon=Icon::none) {
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding,ImVec2(8*ui_scale(),6*ui_scale()));
    const bool clicked=secondary_button(label,enabled,icon);ImGui::PopStyleVar();return clicked;
}
bool chip_button(const char* label,bool active,ImU32 color,Icon icon=Icon::none) {
    return styled_button(active?Kind::selected:Kind::neutral,icon,label,true,{0,0},active?color:0);
}
bool menu_row(const char* label,Icon icon=Icon::none,bool selected=false,bool stay=false) {
    theme::FontScope font(theme::fonts.body);return widgets::menu_row(label,icon,selected,ui_scale(),stay);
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
    draw->AddRectFilled(origin,ImVec2(origin.x+size.x,origin.y+size.y),widgets::styled(palette().segment_track),10*s);
    draw->AddRect(origin,ImVec2(origin.x+size.x,origin.y+size.y),widgets::styled(palette().raise_border),10*s,0,s);
    ImGui::Dummy(size);const auto next=ImGui::GetCursorScreenPos();float x=origin.x+4*s;bool changed=false;
    ImGui::PushID(id);
    for(std::size_t i=0;i<labels.size();++i) {
        ImGui::PushID(static_cast<int>(i));const bool selected=active==static_cast<int>(i);
        const auto width=ImGui::CalcTextSize(labels[i]).x+24*s;ImGui::SetCursorScreenPos(ImVec2(x,origin.y+4*s));
const ImVec2 tab{width,size.y-8*s};
        if(selected)widgets::raised(draw,{x,origin.y+4*s},{x+tab.x,origin.y+4*s+tab.y},7*s,s,
            theme::light?widgets::neutral_surface():widgets::Surface{palette().raise_hover_top,palette().raise_hover_bottom,palette().border_strong});
        const auto ink=selected?(theme::light?palette().accent_ink:palette().ink):palette().sub;
        // The raised thumb is painted above, so the button itself only adds hover, label and focus.
        ImGui::PushStyleColor(ImGuiCol_Text,ink);ImGui::PushStyleColor(ImGuiCol_Button,theme::rgb(0,0));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered,selected?theme::rgb(0,0):palette().hover);
        ImGui::PushStyleColor(ImGuiCol_ButtonActive,selected?theme::rgb(0,0):palette().selected);
        ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize,0.f);
        if(ImGui::Button(labels[i],tab)){active=static_cast<int>(i);changed=true;}
        ImGui::PopStyleVar();ImGui::PopStyleColor(4);ImGui::PopID();x+=width+3*s;
    }
    ImGui::PopID();ImGui::SetCursorScreenPos(next);return changed;
}
bool disclosure(const char* label,bool& open) {
    const float s=ui_scale(),h=34*s,w=ImGui::GetContentRegionAvail().x;
    const auto p=ImGui::GetCursorScreenPos();auto* draw=ImGui::GetWindowDrawList();
    if(ImGui::InvisibleButton(label,{w,h},ImGuiButtonFlags_EnableNav))open=!open;
    const bool hover=ImGui::IsItemHovered();
    if(hover)draw->AddRectFilled(p,{p.x+w,p.y+h},palette().hover,7*s);
    const auto color=hover?palette().ink:palette().sub;const float x=p.x+14*s,y=p.y+h*.5f;
    widgets::draw_icon(draw,open?Icon::chevron_down:Icon::chevron_right,{x,y},15*s,color,2.f);
    theme::FontScope font(theme::fonts.small);
    draw->AddText({p.x+26*s,y-ImGui::GetFontSize()*.5f},color,label);
    return open;
}
bool disclosure(const char* label) {
    return disclosure(label,*ImGui::GetStateStorage()->GetBoolRef(ImGui::GetID(label)));
}
float small_checkbox_size(){return theme::fonts.small->FontSize+6*ui_scale();}
bool small_checkbox(const char* id,bool* value){return widgets::checkbox(id,value,small_checkbox_size(),ui_scale());}

struct TextSegment {std::string text;ImU32 color;};
// Draws as many whole segments as fit and returns the end position.
float draw_segments(ImDrawList* draw,ImVec2 at,float max_x,const std::vector<TextSegment>& segments) {
    const float gap=10*ui_scale();
    for(const auto& item:segments) {
        const float width=ImGui::CalcTextSize(item.text.c_str()).x;
        if(at.x+width>max_x)break;
        draw->AddText(at,item.color,item.text.c_str());at.x+=width+gap;
    }
    return at.x;
}
// Zero counters are noise; failures always come first so they are never cut off.
std::vector<TextSegment> evidence_segments(std::size_t written,std::size_t failed,std::size_t read,std::size_t mentioned) {
    std::vector<TextSegment> out;
    if(failed)out.push_back({u8"写失败 "+std::to_string(failed),palette().red});
    if(written)out.push_back({u8"写成功 "+std::to_string(written),palette().green});
    if(read)out.push_back({u8"读取 "+std::to_string(read),palette().sub});
    if(mentioned)out.push_back({u8"提及 "+std::to_string(mentioned),palette().muted});
    return out;
}
struct FileLook {Icon icon;ImU32 color;};
FileLook file_look(std::string_view path,bool directory) {
    if(directory)return {Icon::folder,palette().amber};
    const auto dot=path.find_last_of("./\\");
    if(dot!=std::string_view::npos&&path[dot]=='.') {
        const auto extension=lower_ascii_copy(std::string(path.substr(dot+1)));
        const auto any=[&](std::initializer_list<std::string_view> list){return std::find(list.begin(),list.end(),extension)!=list.end();};
        if(any({"png","jpg","jpeg","gif","bmp","webp","svg","ico","tif","tiff","exr","hdr","mp4","mov"}))
            return {Icon::image,theme::rgb(theme::light?0x076882:0x67D6EF)};
        if(any({"c","cc","cpp","cxx","h","hh","hpp","py","js","jsx","ts","tsx","rs","go","java","kt","cs","swift","rb","php","lua",
                "sh","ps1","bat","cmd","cmake","html","css","scss","vue","sql","json","jsonl","yaml","yml","toml","xml","glsl","hlsl","shader"}))
            return {Icon::code,theme::rgb(theme::light?0x7744BA:0xC8A6FF)};
    }
    return {Icon::file,palette().accent_ink};
}
void draw_file_icon(ImDrawList* draw,ImVec2 center,std::string_view path,bool directory) {
    const auto look=file_look(path,directory);const float s=ui_scale();
    widgets::icon_tile(draw,look.icon,center,28*s,look.color,s);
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
                             theme::light ? theme::rgb(0xFFE28A) : with_alpha(palette().amber, 110), 2.0f);
    draw_list->AddText(cursor, palette().ink, matched.c_str());
    cursor.x += match_width;
    if (!suffix.empty()) draw_list->AddText(cursor, color, suffix.c_str());
}

void draw_diff_rows(const std::vector<DiffLine>& lines) {
    theme::FontScope font(theme::fonts.mono);
    const float s = ui_scale();
    const float row_height = ImGui::GetTextLineHeight();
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
        const auto gutter=line.kind==DiffLineKind::added?palette().green_bg:(line.kind==DiffLineKind::removed?palette().red_bg:0);
        if(gutter)draw_list->AddRectFilled(row_pos,ImVec2(row_pos.x+96*s,row_pos.y+row_height),gutter);
        draw_list->AddText(ImVec2(row_pos.x+6*s,row_pos.y),palette().muted,line.old_line_no.c_str());
        draw_list->AddText(ImVec2(row_pos.x+50*s,row_pos.y),palette().muted,line.new_line_no.c_str());
        draw_list->AddLine(ImVec2(row_pos.x+96*s,row_pos.y),ImVec2(row_pos.x+96*s,row_pos.y+row_height),palette().border);
        draw_list->AddText(ImVec2(row_pos.x + 108.0f * s, row_pos.y), foreground,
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
        u8"单文件超过解码上限事件数数据库正忙或被锁定已跳大记录无可读对话非损坏日志行"
        u8"推每涉立荐“”丢之了份你供又应弃滑然瞬经继若见超还途遍那里";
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
    std::vector<AgentDirectoryCandidate> agent_candidates;
    std::vector<RuleDirectoryCandidate> rule_directories;
    bool show_missing_targets = false, request_rule_menu = false;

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
    std::vector<float> message_heights; // Wrapped heights of the current turn, measured once per width.
    float message_width = 0;
    bool sources_open = false, user_expanded = false, focus_search = false;
    std::string toast;
    double toast_until = 0;
    std::string pending_turn; // Applied once the frame has finished reading the lists.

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
    // Files opened in the editor, by target ID. Only the shown one may be unedited.
    struct OpenFile {
        RuleFileContent file;
        std::string text;
        widgets::EditorState editor;
        bool dirty = false;
    };
    std::unordered_map<std::string, OpenFile> open_files;
    std::string shown_file;
    int rule_view = 0; // 0 file content, 1 sync preview
    RuleSyncPreview sync_preview;
    bool has_sync_preview = false;
    bool sync_preview_invalidated = false;
    int preview_file_index = 0;
    RuleRestorePreview restore_preview;
    bool has_restore_preview = false;
    RuleSyncStatus sync_status;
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

    // Success is a short toast that never moves the layout. Failures stay in the banner.
    void notify_toolbar(bool ok, const std::string& message) {
        if (!ok) { toolbar_notice.show({ok, message}); return; }
        if (toolbar_notice.details.empty()) toolbar_notice.clear();
        toast = single_line_text(message);
        toast_until = ImGui::GetTime() + 3.5;
    }
    void notify_trace(bool ok, const std::string& message) { notify_toolbar(ok, message); }
    void notify_rules(bool ok, const std::string& message) { notify_toolbar(ok, message); }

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
    bool reset_list_scroll=true,load_more_requested=false,back_to_top=false;
    float list_scroll_y=0;
    int appended_frame=-2;
    std::size_t loaded_count() const {
        return search_view==2?results.files.size():search_view==1?results.keyword_hits.size():results.sessions.size();
    }
    void append_results() {
        if(!backend||scan.active()||!results.ok||!results.has_more)return;
        const auto before=loaded_count();auto filters=capture_filters();filters.offset=before;filters.limit=50;
        try {
            auto next=backend->search(filters);
            if(!next.ok){results.has_more=false;notify_trace(false,next.error);return;}
            const auto append=[](auto& rows,auto& batch,auto key) {
                std::unordered_set<std::string> keys;
                for(const auto& row:rows)keys.insert(key(row));
                for(auto& row:batch)if(keys.insert(key(row)).second)rows.push_back(std::move(row));
            };
            if(search_view==2)append(results.files,next.files,[](const auto& row){return row.file_key;});
            else if(search_view==1)append(results.keyword_hits,next.keyword_hits,[](const auto& row){
                return std::to_string(row.session_id.size())+":"+row.session_id+row.turn_id;
            });
            else append(results.sessions,next.sessions,[](const auto& row){return row.id;});
            results.total_count=next.total_count;
            results.has_more=next.has_more&&loaded_count()>before;
            appended_frame=ImGui::GetFrameCount();
        } catch(const std::exception& error){results.has_more=false;notify_trace(false,error.what());}
        catch(...){results.has_more=false;notify_trace(false,"LOAD_MORE_FAILED");}
    }
    void prepare_list_scroll() {
        if(reset_list_scroll||back_to_top) {
            ImGui::SetNextWindowScroll({0,0});reset_list_scroll=false;back_to_top=false;
        }
    }
    void draw_list_footer() {
        const auto s=ui_scale();const auto count=loaded_count();
        list_scroll_y=ImGui::GetScrollY();
        if(results.has_more) {
            theme::FontScope small(theme::fonts.small);
            text_color_str(palette().muted,u8"下滑继续加载 · 已显示 "+std::to_string(count)+" / "+std::to_string(results.total_count)+u8" 项");
            if(small_secondary_button(u8"加载更多"))load_more_requested=true;
#ifdef AGENTTRACE_PANEL_TESTS
            {const auto p=ImGui::GetItemRectMin(),q=ImGui::GetItemRectMax();page.more_x=(p.x+q.x)*.5f;page.more_y=(p.y+q.y)*.5f;}
#endif
            // ImGui publishes the new content extent at EndChild. Let one
            // layout frame settle after an append before testing its new end.
            if(ImGui::GetFrameCount()>appended_frame+1&&ImGui::GetScrollMaxY()>0&&
               ImGui::GetScrollY()>=ImGui::GetScrollMaxY()-180*s&&!scan.active())
                load_more_requested=true;
        } else if(count>50)text_color_str(palette().muted,u8"已显示全部 "+std::to_string(count)+u8" 项");
#ifdef AGENTTRACE_PANEL_TESTS
        page.scroll_y=list_scroll_y;page.scroll_max=ImGui::GetScrollMaxY();
        const auto pos=ImGui::GetWindowPos(),size=ImGui::GetWindowSize();
        page.list_x=pos.x+size.x*.5f;page.list_y=pos.y+size.y*.5f;
#endif
    }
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
        if (reset_page) {search_offset=0;reset_list_scroll=true;list_scroll_y=0;}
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

    // Files that do not exist yet stay out of the list until the user asks for them.
    bool target_visible(const RuleTarget& target) const {
        if (show_missing_targets || target.drift != RuleDriftStatus::missing || target.selected) return true;
        const auto open = open_files.find(target.id);
        return open != open_files.end() && open->second.dirty;
    }
    int hidden_target_count() const {
        return static_cast<int>(std::count_if(targets.begin(), targets.end(), [&](const auto& target) { return !target_visible(target); }));
    }
    int missing_target_count() const {
        return static_cast<int>(std::count_if(targets.begin(), targets.end(), [](const auto& target) { return target.drift == RuleDriftStatus::missing; }));
    }
    std::string focused_target_id() const {
        return selected_target >= 0 && selected_target < static_cast<int>(targets.size()) ? targets[static_cast<std::size_t>(selected_target)].id : std::string();
    }
    // Creating or removing a file reorders the list, so the focus follows the file, not the row.
    void focus_target(const std::string& id) {
        selected_target = -1;
        for (std::size_t index = 0; index < targets.size(); ++index) {
            if (targets[index].id == id) { selected_target = static_cast<int>(index); return; }
            if (selected_target < 0 && target_visible(targets[index])) selected_target = static_cast<int>(index);
        }
    }

    void refresh_rule_targets() {
        auto refreshed=backend->list_rule_targets();
        // A deleted Markdown file, moved directory or revoked grant must not
        // make a draft unreachable. It stays available for copying or discard.
        for(const auto& [id,open]:open_files) {
            if(!open.dirty||std::any_of(refreshed.begin(),refreshed.end(),[&](const auto& t){return t.id==id;}))continue;
            RuleTarget draft;draft.id=id;draft.path=open.file.path;draft.display_name=open.file.name;
            draft.editable=false;draft.drift=RuleDriftStatus::unsupported;
            draft.format_label=u8"文件不可用，已保留编辑稿";
            refreshed.push_back(std::move(draft));
        }
        targets=std::move(refreshed);
    }

    void refresh_targets_and_status() {
        if (backend == nullptr) return;
        const auto focused = focused_target_id();
        try {
            refresh_rule_targets();
            sync_status = backend->rule_sync_status();
        } catch (const std::exception& error) {
            notify_rules(false, std::string(u8"刷新规则目标失败：") + error.what());
            return;
        } catch (...) {
            notify_rules(false, u8"刷新规则目标失败：未知异常");
            return;
        }
        focus_target(focused);
    }

    void reload_rule_data(bool reset_selection) {
        if (backend == nullptr) return;
        const auto focused = reset_selection ? std::string() : focused_target_id();
        try {
            snippets = backend->list_rule_snippets();
            refresh_rule_targets();
            sync_status = backend->rule_sync_status();
        } catch (const std::exception& error) {
            notify_rules(false, std::string(u8"加载规则数据失败：") + error.what());
        } catch (...) {
            notify_rules(false, u8"加载规则数据失败：未知异常");
        }
        if (reset_selection) {
            selected_snippet = snippets.empty() ? -1 : 0;
        } else if (selected_snippet >= static_cast<int>(snippets.size())) {
            selected_snippet = snippets.empty() ? -1 : static_cast<int>(snippets.size()) - 1;
        }
        focus_target(focused);
        load_snippet_into_editor();
    }

    // Forget unedited copies, so that they are read from disk again.
    void drop_clean_files() {
        for (auto it = open_files.begin(); it != open_files.end();) it = it->second.dirty ? std::next(it) : open_files.erase(it);
        shown_file.clear();
    }

    OpenFile* current_file() {
        if (backend == nullptr || selected_target < 0 || selected_target >= static_cast<int>(targets.size())) return nullptr;
        const std::string& id = targets[static_cast<std::size_t>(selected_target)].id;
        if (shown_file != id) drop_clean_files();
        auto it = open_files.find(id);
        if (it == open_files.end()) {
            if (scan.active()) return nullptr; // The scan owns the backend.
            OpenFile opened;
            try { opened.file = backend->load_rule_file(id); }
            catch (const std::exception& error) { opened.file.message = error.what(); }
            opened.text = opened.file.text;
            const auto& path = opened.file.path;
            opened.editor.markdown = path.size() > 3 && path.compare(path.size() - 3, 3, ".md") == 0;
            it = open_files.emplace(id, std::move(opened)).first;
        }
        shown_file = id;
        return &it->second;
    }

    void save_rule_file() {
        auto* open = current_file();
        if (!open || !open->dirty || !open->file.editable || scan.active()) return;
        const std::string id = shown_file;
        const auto result = guarded([&]() { return backend->save_rule_file(id, open->text, open->file.version); });
        if (result.ok) {
            // Keep the caret: the text itself does not change.
            RuleFileContent saved;
            try { saved = backend->load_rule_file(id); } catch (const std::exception&) {}
            if (saved.ok && saved.text == open->text) { open->file = std::move(saved); open->dirty = false; }
            else {
                notify_rules(false,u8"文件已写入，但无法核实最新内容。已保留编辑稿，请先复制修改再重新载入。");
                invalidate_sync_preview(true);invalidate_restore_preview();refresh_targets_and_status();return;
            }
            invalidate_sync_preview(true);
            invalidate_restore_preview();
            refresh_targets_and_status();
        }
        notify_rules(result.ok, result.message);
    }

    // What must be saved before a sync may run; empty if nothing.
    std::string unsaved_before_sync() const {
        if (snippet_dirty||!snippet_drafts.empty()) return u8"规则片段有未保存的修改，保存后才能生成预览。";
        for (const auto& target : targets) {
            const auto it = open_files.find(target.id);
            if (target.selected && it != open_files.end() && it->second.dirty)
                return target.display_name + u8" 有未保存的修改，保存或放弃后才能同步。";
        }
        return {};
    }

    bool has_unsaved_changes() const {
        return snippet_dirty || !snippet_drafts.empty() ||
               std::any_of(open_files.begin(), open_files.end(), [](const auto& item) { return item.second.dirty; });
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
        if (const auto unsaved = unsaved_before_sync(); !unsaved.empty()) {
            sync_preview_invalidated = true;
            if (!quiet) notify_rules(false, unsaved);
            return;
        }
        const std::vector<std::string> ids = selected_sync_target_ids();
        if (ids.empty()) {
            sync_preview_invalidated = true;
            if (!quiet) notify_rules(false, u8"请先勾选至少一个可写目标文件，再生成预览");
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
                notify_rules(false, preview.message.empty() ? std::string(u8"无法生成预览")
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
    }

    void request_restore_preview() {
        if (backend == nullptr) return;
        if (!sync_status.can_rollback || sync_status.last_batch_id.empty()) {
            notify_rules(false, u8"没有可回滚的写入");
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
            notify_rules(false, preview.message.empty() ? std::string(u8"无法生成回滚预览")
                                                         : preview.message);
            return;
        }
        for(const auto& target:preview.files) {
            const auto it=open_files.find(target.target_id);
            if(it!=open_files.end()&&it->second.dirty) {
                invalidate_restore_preview();notify_rules(false,target.target_name+u8" 有未保存的修改，保存或放弃后才能回滚。");
                return;
            }
        }
        restore_preview = std::move(preview);
        has_restore_preview = true;
        request_restore_confirm = true;
    }

    void apply_sync_confirmed() {
        if (backend == nullptr) return;
        if(const auto pending=unsaved_before_sync();!pending.empty()){notify_rules(false,pending);return;}
        if (!has_sync_preview || sync_preview.plan_token.empty()) {
            notify_rules(false, u8"没有可确认的同步预览计划，请重新生成预览");
            return;
        }
        const std::string plan_token = sync_preview.plan_token;
        const ActionResult result = guarded([this, &plan_token]() {
            return backend->apply_rule_sync(plan_token);
        });
        invalidate_sync_preview(!result.ok);
        invalidate_restore_preview();
        drop_clean_files();
        refresh_targets_and_status();
        notify_rules(result.ok, result.message);
    }

    void apply_restore_confirmed() {
        if (backend == nullptr) return;
        if (!has_restore_preview || restore_preview.restore_plan_token.empty()) {
            notify_rules(false, u8"没有可确认的回滚预览计划，请重新生成回滚预览");
            return;
        }
        const std::string batch_id = restore_preview.batch_id;
        const std::string token = restore_preview.restore_plan_token;
        const ActionResult result = guarded([this, &batch_id, &token]() {
            return backend->apply_restore_batch(batch_id, token);
        });
        invalidate_restore_preview();
        invalidate_sync_preview(!result.ok);
        drop_clean_files();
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
        message_heights.clear(); user_expanded = false;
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
        for(auto& file:results.files)if(file.file_key==file_key)file.tag=tag;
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
        // Icons are the first thing to go when the window is narrow.
        bool icons=true;const auto icon=[&](Icon value){return icons?value:Icon::none;};
        float probe_w=0,workspace_w=0,import_w=0,rescan_w=0;const float mode_w=ImGui::GetFrameHeight();
        const auto measure=[&] {
            probe_w=button_width(u8"探测 Agent",icon(Icon::search));workspace_w=button_width(u8"关联工作区",icon(Icon::folder_plus));
            import_w=button_width(u8"导入",icon(Icon::download));rescan_w=button_width(u8"重扫",icon(Icon::refresh));
        };
        measure();
        const char* status=u8"只读 · 零网络";
        const auto status_extent=[&](const char* label){theme::FontScope small(theme::fonts.small);const auto size=ImGui::CalcTextSize(label);return ImVec2(size.x+32*s,size.y+4*s);};
        auto status_size=status_extent(status);
        std::vector<const char*> tabs={u8"会话与产物",u8"规则同步 (RuleSync)"};
        float brand_text_width;
        {theme::FontScope heading(theme::fonts.heading);brand_text_width=ImGui::CalcTextSize("AgentTrace").x;}
        bool show_brand_text=true;
        const auto actions=[&]{return probe_w+workspace_w+import_w+rescan_w+mode_w+4*gap+12*s+status_size.x;};
        float actions_w=actions();
        float brand_w=32*s+10*s+brand_text_width+24*s;
        if(2*margin+brand_w+segment_size(tabs).x+16*s+actions_w>width){icons=false;measure();actions_w=actions();}
        if(2*margin+brand_w+segment_size(tabs).x+16*s+actions_w>width){show_brand_text=false;brand_w=32*s+16*s;}
        if(2*margin+brand_w+segment_size(tabs).x+16*s+actions_w>width)tabs={u8"会话检索","RuleSync"};
        if(2*margin+brand_w+segment_size(tabs).x+16*s+actions_w>width){
            status=u8"只读 · 离线";status_size=status_extent(status);actions_w=actions();
        }
        const auto logo=ImVec2(window.x+margin,center_y-16*s);
        widgets::raised(draw,logo,ImVec2(logo.x+32*s,logo.y+32*s),9*s,s,widgets::button_look(Kind::primary,false,false,0).surface);
        {theme::FontScope heading(theme::fonts.heading);const auto letter=ImGui::CalcTextSize("A");
         draw->AddText(ImVec2(logo.x+(32*s-letter.x)*.5f,center_y-letter.y*.5f),palette().on_accent,"A");
         if(show_brand_text)draw->AddText(ImVec2(logo.x+42*s,center_y-ImGui::GetFontSize()*.5f),palette().ink,"AgentTrace");}
        const auto tab_size=segment_size(tabs);
        ImGui::SetCursorScreenPos(ImVec2(window.x+margin+brand_w,center_y-tab_size.y*.5f));
        segmented_control("##workspaces",tabs,active_tab);
        float x=window.x+width-margin-actions_w;
        const float button_h=ImGui::GetFrameHeight();
        const auto place=[&](){ImGui::SetCursorScreenPos(ImVec2(x,center_y-button_h*.5f));};
        place();if(agents.empty()?primary_button(u8"探测 Agent",true,icon(Icon::search)):secondary_button(u8"探测 Agent",true,icon(Icon::search)))pending_scan=ScanRequest{ScanKind::probe};x+=probe_w+gap;
        place();if(secondary_button(u8"关联工作区",true,icon(Icon::folder_plus)))pending_scan=ScanRequest{ScanKind::workspace_choices};
        if(ImGui::IsItemHovered())widgets::tooltip("%s",u8"授权工程或产物目录（如 Captures），仅只读核验磁盘存在性");
        x+=workspace_w+gap;
        place();if(secondary_button(u8"导入",true,icon(Icon::download)))ImGui::OpenPopup("##import_popup");x+=import_w+gap;
        widgets::popup_below_item(s);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding,{widgets::popup_padding(s),widgets::popup_padding(s)});ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing,{0,2*s});
        if(ImGui::BeginPopup("##import_popup")) {
            if(menu_row(u8"添加授权目录...",Icon::folder_plus)) {
                const auto picked=win::pick_folder(owner_hwnd,u8"选择要授权只读访问的会话根目录");
                if(picked.ok)pending_scan=ScanRequest{ScanKind::directory,picked.path_utf8};
                else if(!picked.cancelled)notify_toolbar(false,picked.message);
            }
            if(menu_row(u8"选择 JSON 会话文件...",Icon::file)) {
                const auto picked=win::pick_open_json(owner_hwnd,u8"选择要只读导入的 JSON 会话文件");
                if(picked.ok)pending_scan=ScanRequest{ScanKind::import_path,picked.path_utf8};
                else if(!picked.cancelled)notify_toolbar(false,picked.message);
            }
            if(menu_row(u8"选择会话或导出目录...",Icon::folder)) {
                const auto picked=win::pick_folder(owner_hwnd,u8"选择要只读导入的会话或导出目录");
                if(picked.ok)pending_scan=ScanRequest{ScanKind::import_path,picked.path_utf8};
                else if(!picked.cancelled)notify_toolbar(false,picked.message);
            }
            ImGui::EndPopup();
        }
        ImGui::PopStyleVar(2);
        place();if(secondary_button(u8"重扫",true,icon(Icon::refresh)))pending_scan=ScanRequest{ScanKind::rescan};if(ImGui::IsItemHovered())widgets::tooltip("%s",u8"重新扫描已授权来源（F5）");x+=rescan_w+gap;
        place();if(styled_button(Kind::neutral,theme::light?Icon::moon:Icon::sun,"##theme",true,{mode_w,mode_w})) {
            const auto result=guarded([&](){backend->set_theme_mode(theme::light?"dark":"light");return ActionResult{true,{}};});
            if(!result.ok)notify_toolbar(false,result.message);
        }
        if(ImGui::IsItemHovered())widgets::tooltip("%s",theme::light?u8"切换到深色主题":u8"切换到浅色主题");
        x+=mode_w+12*s;
        ImGui::SetCursorScreenPos(ImVec2(x,center_y-status_size.y*.5f));
        badge(status,read_only_guard_cache&&offline_cache?palette().green:palette().amber,Icon::shield);
        ImGui::SetCursorScreenPos(ImVec2(window.x,window.y+std::floor(59*s)));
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
            std::stable_partition(agent_candidates.begin(),agent_candidates.end(),
                [](const auto& item){return item.existence==DiskExistence::exists;});
            request_agent_probe=true;
            return;
        }
        invalidate_sync_preview(false);
        invalidate_restore_preview();
        if (completed.view) {
            auto& view=*completed.view;
            sources=std::move(view.sources);projects=std::move(view.projects);agents=std::move(view.agents);
            cached_bytes=view.logical_bytes;
            results=std::move(view.results);
            if(!workspace_refresh(completed.kind)){search_offset=0;reset_list_scroll=true;list_scroll_y=0;}
            selected_project=-1;
            for(std::size_t i=0;i<projects.size();++i)if(projects[i].id==view.project_id)selected_project=static_cast<int>(i);
            // Never leave stale details from a replaced source in the right pane.
            has_turn=false;has_file=false;turn={};file_evidence={};turn_content_buf.clear();
            selected_turn_id.clear();selected_session_id.clear();selected_file_key.clear();selected_file_turn_id.clear();
            file_error.clear();
            if(view.turn&&view.turn->ok) {
                turn=std::move(*view.turn);has_turn=true;message_heights.clear();user_expanded=false;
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
        const auto width=ImGui::GetContentRegionAvail().x-16*s, height=CompactNotice::height*s;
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
        if (styled_button(Kind::neutral,Icon::none,u8"取消扫描",true,{98*s,28*s})) scan.cancel();
        ImGui::EndDisabled();
        ImGui::SetCursorScreenPos(origin);ImGui::Dummy({width,height});
    }

    void draw_error_banner() {
        if (!toolbar_notice.visible()) return;
        const float s=ui_scale(), height=CompactNotice::height*s;
        const auto color=toolbar_notice.error?palette().red:palette().green;
        const auto origin=ImGui::GetCursorScreenPos();
        const float width=ImGui::GetContentRegionAvail().x-16*s;
        // The summary is drawn, not laid out as wrapped text. Reserve one row
        // regardless of the number of diagnostics or the length of a path.
        theme::FontScope font(theme::fonts.small);
        auto* draw=ImGui::GetWindowDrawList();
        draw->AddRectFilled(origin,{origin.x+width,origin.y+height},theme::pill_background(color),6*s);
        const float details_w=button_width(u8"查看详情"),close_w=button_width(u8"关闭",Icon::close);
        const float buttons=details_w+close_w+6*s;
        draw_text_elided(draw,{origin.x+10*s,origin.y+(height-ImGui::GetFontSize())*.5f},
                         color,toolbar_notice.summary,width-buttons-20*s);
        ImGui::PushID("toolbar_notice");
        ImGui::SetCursorScreenPos({origin.x+width-buttons,origin.y+5*s});
        if (styled_button(Kind::neutral,Icon::none,u8"查看详情",true,{details_w,28*s})) request_details=true;
        ImGui::SameLine(0,6*s);
        if (styled_button(Kind::neutral,Icon::close,u8"关闭",true,{close_w,28*s})) toolbar_notice.clear();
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
        if (secondary_button(u8"复制全部诊断",true,Icon::copy)) {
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

    template<class Paint> void pane(const char* id,ImVec2 size,ImU32 color,Paint paint) {
        const float s=ui_scale();
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding,ImVec2(16*s,14*s));
        ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding,0.f);
        ImGui::PushStyleColor(ImGuiCol_ChildBg,color);
        ImGui::BeginChild(id,size,ImGuiChildFlags_AlwaysUseWindowPadding);
        ImGui::PopStyleColor();ImGui::PopStyleVar();
        ImGui::PushStyleColor(ImGuiCol_ChildBg,theme::rgb(0,0)); // Lists inside a pane share its background.
        paint();
        ImGui::PopStyleColor();ImGui::EndChild();ImGui::PopStyleVar();
    }
    static ImVec2 pane_area(ImVec2 origin) {
        const auto window=ImGui::GetWindowPos(),size=ImGui::GetWindowSize();
        return {window.x+size.x-origin.x,window.y+size.y-origin.y};
    }
    // Panes touch each other and the window edges; one hairline separates them.
    void draw_trace_tab() {
        const float s=ui_scale();const auto origin=ImGui::GetCursorScreenPos(),size=pane_area(origin);
        const float left=std::floor(std::clamp(size.x*.16f,208*s,272*s));
        const float middle=std::floor(std::clamp(size.x*.32f,340*s,560*s));
        const float right=std::max(1.f,size.x-left-middle);
        pane("##trace_left",{left,size.y},palette().sidebar,[&](){draw_left_panel();});
        ImGui::SetCursorScreenPos({origin.x+left,origin.y});
        pane("##trace_middle",{middle,size.y},palette().canvas,[&](){draw_middle_panel();});
        ImGui::SetCursorScreenPos({origin.x+left+middle,origin.y});
        pane("##trace_right",{right,size.y},palette().surface,[&](){draw_right_panel();});
        auto* draw=ImGui::GetWindowDrawList();
        for(const float x:{origin.x+left,origin.x+left+middle})draw->AddLine({x,origin.y},{x,origin.y+size.y},palette().border,s);
    }

    void select_first_result() {
        has_file=false;has_turn=false;selected_session_id.clear();selected_turn_id.clear();selected_file_key.clear();
        if(!results.ok)return;
        if(search_view==1&&!results.keyword_hits.empty())select_turn(results.keyword_hits.front().turn_id,true);
        else if(search_view==2) {
            // Paging never opens an arbitrary (potentially huge) session or trace.
            selected_file_turn_id.clear();file_evidence={};turn={};
        } else for(const auto& session:results.sessions)if(!session.preview_turn_id.empty()){select_turn(session.preview_turn_id,true);break;}
    }
#ifdef AGENTTRACE_PANEL_TESTS
    PageState page;
#endif
    void refresh_results(bool reset=true) {
        run_search(reset);select_first_result();
    }
    void draw_group_row(int index,const std::string& title,std::size_t sessions,std::uintmax_t bytes) {
        const float s=ui_scale(),w=ImGui::GetContentRegionAvail().x,h=38*s;
        const bool active=grouping==0?(index<0?selected_agent.empty():selected_agent==title):selected_project==index;
        auto* draw=ImGui::GetWindowDrawList();const auto pos=ImGui::GetCursorScreenPos();
        ImGui::PushID(index);const bool clicked=ImGui::InvisibleButton("##scope",ImVec2(w,h),ImGuiButtonFlags_EnableNav);
        const bool hover=ImGui::IsItemHovered();const float mid=pos.y+h*.5f;
        if(active||hover)draw->AddRectFilled(pos,{pos.x+w,pos.y+h},active?palette().selected:palette().hover,7*s);
        draw->AddCircleFilled({pos.x+14*s,mid},4*s,index<0?palette().accent:grouping?palette().muted:agent_color(title));
        float count_width;
        {theme::FontScope small(theme::fonts.small);const auto count=std::to_string(sessions);
         count_width=ImGui::CalcTextSize(count.c_str()).x;
         draw->AddText({pos.x+w-12*s-count_width,mid-ImGui::GetFontSize()*.5f},active?palette().accent_ink:palette().muted,count.c_str());}
        draw_text_elided(draw,{pos.x+28*s,mid-ImGui::GetFontSize()*.5f},active?palette().accent_ink:palette().ink,title,w-52*s-count_width);
        if(hover) {
            auto tip=title+"\n"+std::to_string(sessions)+u8" 个会话 · "+format_bytes(bytes);
            if(grouping&&index>=0)tip+="\n"+projects[static_cast<std::size_t>(index)].root_path;
            widgets::tooltip("%s",tip.c_str());
        }
        ImGui::PopID();
        if(clicked){selected_project=grouping?index:-1;selected_agent=grouping||index<0?"":title;refresh_results();}
    }
    void draw_left_panel() {
        const float s=ui_scale();
        if(segmented_control("##group_by",{u8"按 Agent",u8"按项目"},grouping)) {
            selected_project=-1;selected_agent.clear();refresh_results();
        }
        std::size_t total=0;for(const auto& agent:agents)total+=agent.session_count;
        ImGui::Dummy({0,2*s});
        const float room=ImGui::GetContentRegionAvail().y,list=sources_open?std::min(230*s,room*.42f):0.f;
        const float footer=34*s+15*s+3*8*s+3*s+(sources_open?list+8*s:0.f);
        ImGui::BeginChild("##groups",{0,std::max(80*s,room-footer)});
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing,{0,2*s});
        // Copied on purpose: a click refreshes the lists that own these strings.
        const auto agent_rows=agents;const auto project_rows=projects;
        draw_group_row(-1,grouping?u8"全部项目":u8"全部 Agent",total,cached_bytes);
        if(grouping==0)for(std::size_t i=0;i<agent_rows.size();++i)draw_group_row(int(i),agent_rows[i].name,agent_rows[i].session_count,agent_rows[i].bytes);
        else for(std::size_t i=0;i<project_rows.size();++i)draw_group_row(int(i),project_rows[i].name,project_rows[i].session_count,project_rows[i].bytes);
        ImGui::PopStyleVar();ImGui::EndChild();ImGui::Separator();
        if(disclosure(u8"已授权来源",sources_open)) {
            ImGui::BeginChild("##sources",{0,list});
            {theme::FontScope font(theme::fonts.small); // Fonts must be popped before EndChild().
            if(sources.empty())text_color(palette().muted,u8"暂无授权来源");
            std::string remove;
            for(const auto& source:sources) {
                ImGui::PushID(source.root_path.c_str());
                const float start=ImGui::GetCursorPosX();
                const float right=ImGui::GetContentRegionAvail().x-small_button_width(u8"移除");
                ImGui::AlignTextToFramePadding();
                text_color_str(palette().sub,fit_text(source.name,right-8*s));
                ImGui::SameLine(start+right);
                if(small_secondary_button(u8"移除"))remove=source.root_path;
                if(ImGui::IsItemHovered())widgets::tooltip("%s",u8"仅从扫描列表中移除，不删除磁盘文件");
                text_color_str(palette().muted,fit_path(source.root_path,ImGui::GetContentRegionAvail().x));
                if(ImGui::IsItemHovered())widgets::tooltip("%s",source.root_path.c_str());
                ImGui::Separator();ImGui::PopID();
            }
            if(!remove.empty()) {
                auto result=guarded([&](){return backend->remove_authorized_source(remove);});
                if(result.ok) {
                    sources=backend->list_authorized_sources();
                    invalidate_sync_preview(false);invalidate_restore_preview();
                }
                notify_toolbar(result.ok,result.message);
            }}
            ImGui::EndChild();
        }
        theme::FontScope font(theme::fonts.small);
        text_color_str(palette().muted,fit_text(std::to_string(total)+u8" 个会话 · "+std::to_string(projects.size())+u8" 个项目 · "+format_bytes(cached_bytes),ImGui::GetContentRegionAvail().x));
    }
    void draw_middle_panel() {
        theme::FontScope body(theme::fonts.body);const float s=ui_scale(),w=ImGui::GetContentRegionAvail().x;
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding,{12*s,10*s});
        const bool has_query=!search_query.empty();
        const auto field=ImGui::GetCursorScreenPos();const float field_h=ImGui::GetFrameHeight();
        ImGui::SetNextItemWidth(has_query?w-button_width(u8"清空",Icon::close)-8*s:w);
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding,{38*s,10*s}); // Room for the magnifier.
        if(focus_search){ImGui::SetKeyboardFocusHere();focus_search=false;}
        const bool entered=input_text_with_hint_string("##search_input",u8"搜索对话、文件名或路径（Ctrl+F）",search_query,ImGuiInputTextFlags_EnterReturnsTrue);
        ImGui::PopStyleVar();widgets::focus_ring(s);
        widgets::draw_icon(ImGui::GetWindowDrawList(),Icon::search,{field.x+20*s,field.y+field_h*.5f},17*s,ImGui::IsItemActive()?palette().accent_ink:palette().muted);
        if(entered){
            const bool path_query=search_query.find_first_of("/\\.")!=std::string::npos;
            if(search_view!=2)search_view=search_query.empty()?0:path_query?2:1;
            refresh_results();
        }
        if(has_query){ImGui::SameLine(0,8*s);if(secondary_button(u8"清空",true,Icon::close)){search_query.clear();if(search_view!=2)search_view=0;refresh_results();}}
        ImGui::PopStyleVar();
        if(segmented_control("##search_views",{u8"全部会话",u8"搜索命中",u8"文件与产物"},search_view)) {
            if(search_view==0)search_query.clear();
            refresh_results();
        }
        const auto scope=selected_project>=0?projects[static_cast<std::size_t>(selected_project)].name:selected_agent;
        const auto count=search_view==0?results.sessions.size():search_view==1?results.keyword_hits.size():results.files.size();
        const auto head=ImGui::GetCursorScreenPos();const float row=30*s;
        const bool show_top=list_scroll_y>300*s;
        const float top_w=show_top?small_button_width(u8"回到顶部")+10*s:0;
        {theme::FontScope small(theme::fonts.small);
         const char* unit=search_view==0?u8" 个会话":search_view==1?u8" 个命中轮次":u8" 个文件";
         const auto caption=(results.has_more?u8"已显示 "+std::to_string(count)+" / "+std::to_string(results.total_count):u8"共 "+std::to_string(count))+unit;
         ImGui::GetWindowDrawList()->AddText({head.x+2*s,head.y+(row-ImGui::GetFontSize())*.5f},palette().sub,caption.c_str());
         if(!scope.empty()) {
             const float x=ImGui::CalcTextSize(caption.c_str()).x+14*s;
             const auto label=fit_text(scope,w-x-top_w-42*s)+"##scope_chip";
             ImGui::SetCursorScreenPos({head.x+x,head.y+3*s});
             ImGui::PushStyleVar(ImGuiStyleVar_FramePadding,{8*s,4*s});
             widgets::ButtonOptions chip;chip.kind=Kind::selected;chip.icon=Icon::close;chip.trailing=true;
             const bool clear=widgets::button(label.c_str(),chip,s);
             ImGui::PopStyleVar();
             if(ImGui::IsItemHovered())widgets::tooltip("%s",u8"清除筛选");
             if(clear){selected_agent.clear();selected_project=-1;refresh_results();}
         }}
        if(show_top) {
            ImGui::SetCursorScreenPos({head.x+w-top_w,head.y});
            if(small_secondary_button(u8"回到顶部"))back_to_top=true;
#ifdef AGENTTRACE_PANEL_TESTS
            {const auto p=ImGui::GetItemRectMin(),q=ImGui::GetItemRectMax();page.top_x=(p.x+q.x)*.5f;page.top_y=(p.y+q.y)*.5f;}
#endif
        }
        ImGui::SetCursorScreenPos({head.x,head.y+row+4*s});
        if(!results.ok){wrapped_str(palette().red,results.error);return;}
        auto size=ImGui::GetContentRegionAvail();size.y=std::max(80*s,size.y);
        if(search_view==0)draw_timeline_table(size);else if(search_view==1)draw_keyword_table(size);else draw_file_table(size);
    }

    void draw_result_card(const std::string& turn_id,const std::string& title,const std::string& snippet,
                          const std::vector<TextSegment>& meta,ImU32 dot,bool selected,
                          const std::string& keyword,const std::string& card_id,const std::string& timestamp) {
        theme::FontScope body(theme::fonts.body);const float s=ui_scale();const auto pos=ImGui::GetCursorScreenPos();
        const float width=ImGui::GetContentRegionAvail().x,height=92*s,pad=14*s;auto* draw=ImGui::GetWindowDrawList();
        ImGui::PushID(card_id.c_str());const bool clicked=ImGui::InvisibleButton("##result",ImVec2(width,height),ImGuiButtonFlags_EnableNav);
        const bool hovered=ImGui::IsItemHovered();
        if(ImGui::IsItemVisible()) {
            const ImVec2 end(pos.x+width,pos.y+height);
            widgets::soft_shadow(draw,pos,end,10*s,s,hovered?1.8f:1.f,selected?palette().accent:IM_COL32(15,23,42,255));
            draw->AddRectFilled(pos,end,palette().surface,10*s);
            if(selected)draw->AddRectFilled(pos,end,palette().selected,10*s);
            draw->AddRect(pos,end,selected?palette().selection_border:(hovered?palette().border_strong:palette().card_border),10*s,0,selected?1.5f*s:s);
            {theme::FontScope bold(theme::fonts.bold);draw_text_elided(draw,ImVec2(pos.x+pad,pos.y+13*s),palette().ink,title,width-2*pad);}
            theme::FontScope small(theme::fonts.small);
            draw_highlighted_text(draw,ImVec2(pos.x+pad,pos.y+39*s),palette().sub,snippet,keyword,width-2*pad);
            const auto time=display_time(timestamp);const float time_width=ImGui::CalcTextSize(time.c_str()).x,y=pos.y+64*s;
            draw->AddText({pos.x+width-pad-time_width,y},palette().muted,time.c_str());
            draw->AddCircleFilled({pos.x+pad+4*s,y+ImGui::GetFontSize()*.5f},3.5f*s,dot);
            draw_segments(draw,{pos.x+pad+14*s,y},pos.x+width-pad-time_width-10*s,meta);
            if(hovered)widgets::tooltip("%s\n%s",fit_text(title,720*s).c_str(),card_id.c_str());
        }
        ImGui::PopID();
        if(clicked&&!turn_id.empty())pending_turn=turn_id;
    }
    void draw_timeline_table(const ImVec2& size) {
        const float s=ui_scale();
        if(results.sessions.empty()) {
            if(!agents.empty()){draw_empty_hint(u8"没有匹配的会话",u8"换一个关键词，或清除左侧筛选后再试。");return;}
            draw_empty_hint(u8"还没有会话",u8"先探测本机 Agent，再勾选要读取的目录。全程只读，不联网。");
            ImGui::Spacing();ImGui::Indent(8*s);
            if(primary_button(u8"探测本机 Agent"))pending_scan=ScanRequest{ScanKind::probe};
            ImGui::Unindent(8*s);return;
        }
        prepare_list_scroll();
        ImGui::BeginChild("##timeline_cards",size);ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing,ImVec2(8*s,8*s));
        ImGuiListClipper clip;clip.Begin(int(results.sessions.size()),100*s);
        while(clip.Step())for(int i=clip.DisplayStart;i<clip.DisplayEnd;++i) {
            const auto& session=results.sessions[std::size_t(i)];
#ifdef AGENTTRACE_PANEL_TESTS
            ++page.rendered_rows;
#endif
            auto meta=evidence_segments(session.write_success,session.write_failed,0,session.mention_only);
            meta.insert(meta.begin(),{{session.agent_name,palette().sub},{std::to_string(session.turn_count)+u8" 轮",palette().muted}});
            draw_result_card(session.preview_turn_id,session.title,session.preview,meta,
                agent_color(session.agent_name),session.id==selected_session_id,search_query,session.id,session.timestamp);
        }
        draw_list_footer();ImGui::PopStyleVar();ImGui::EndChild();
    }
    void draw_keyword_table(const ImVec2& size) {
        const float s=ui_scale();
        if(search_query.empty()){draw_empty_hint(u8"输入关键词后回车",u8"支持两个字以上的中文词，或英文单词。");return;}
        if(results.keyword_hits.empty()){draw_empty_hint(u8"没有命中的轮次",u8"换一个关键词，或清除左侧筛选后再试。");return;}
        prepare_list_scroll();
        ImGui::BeginChild("##keyword_cards",size);ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing,ImVec2(8*s,8*s));
        ImGuiListClipper clip;clip.Begin(int(results.keyword_hits.size()),100*s);
        while(clip.Step())for(int i=clip.DisplayStart;i<clip.DisplayEnd;++i) {
            const auto& hit=results.keyword_hits[std::size_t(i)];
#ifdef AGENTTRACE_PANEL_TESTS
            ++page.rendered_rows;
#endif
            draw_result_card(hit.turn_id,hit.session_title,hit.snippet,
            {{hit.agent_name,palette().sub},{u8"第 "+std::to_string(hit.turn_index)+u8" 轮",palette().muted},
             {u8"命中 "+std::to_string(hit.match_count),palette().accent_ink},{hit.project_name,palette().muted}},
            agent_color(hit.agent_name),hit.turn_id==selected_turn_id,search_query,hit.turn_id,hit.timestamp);
        }
        draw_list_footer();ImGui::PopStyleVar();ImGui::EndChild();
    }

    void draw_file_table(const ImVec2& size) {
        const float s=ui_scale();
        if(results.files.empty()){draw_empty_hint(u8"没有匹配的文件",u8"清空关键词，或切换左侧的项目与 Agent。");return;}
        std::size_t picked=results.files.size();
        prepare_list_scroll();
        ImGui::BeginChild("##file_rows",size);ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing,{0,0});
        const float h=82*s,pad=12*s;ImGuiListClipper clip;clip.Begin(int(results.files.size()),h);
        while(clip.Step())for(int i=clip.DisplayStart;i<clip.DisplayEnd;++i) {
            const auto& file=results.files[std::size_t(i)];const bool selected=has_file&&file.file_key==selected_file_key;
            const auto p=ImGui::GetCursorScreenPos();const float w=ImGui::GetContentRegionAvail().x;auto* draw=ImGui::GetWindowDrawList();
            ImGui::PushID(i);if(ImGui::InvisibleButton("##file",{w,h},ImGuiButtonFlags_EnableNav))picked=std::size_t(i);ImGui::PopID();
#ifdef AGENTTRACE_PANEL_TESTS
            ++page.rendered_rows;
            if(ImGui::IsItemVisible()){page.row_index=std::size_t(i);page.row_x=p.x+60*s;page.row_y=p.y+h*.5f;}
            if(i==74){page.item75_x=p.x+60*s;page.item75_y=p.y+h*.5f;}
#endif
            const bool hover=ImGui::IsItemHovered();
            if(selected||hover)draw->AddRectFilled(p,{p.x+w,p.y+h-s},selected?palette().selected:palette().hover,8*s);
            draw_file_icon(draw,{p.x+pad+14*s,p.y+28*s},file.path,file.directory);
            const float x=p.x+pad+40*s,right=p.x+w-pad;
            float date_width;
            {theme::FontScope small(theme::fonts.small);const auto date=parse_timestamp(file.last_activity)?file.last_activity.substr(0,10):std::string{};
             date_width=ImGui::CalcTextSize(date.c_str()).x;draw->AddText({right-date_width,p.y+13*s},palette().muted,date.c_str());}
            draw_text_elided(draw,{x,p.y+11*s},palette().ink,file.display_name,right-date_width-12*s-x);
            {theme::FontScope small(theme::fonts.small);
             draw->AddText({x,p.y+34*s},palette().muted,fit_path(file.path,right-x).c_str());
             std::vector<TextSegment> state;
             if(file.tag!=ManualTag::none)state.push_back({manual_tag_label(file.tag),tag_color(file.tag)});
             if(file.existence!=DiskExistence::exists)state.push_back({disk_existence_label(file.existence),existence_color(file.existence)});
             float state_width=0;for(const auto& item:state)state_width+=ImGui::CalcTextSize(item.text.c_str()).x+10*s;
             draw_segments(draw,{right-state_width+10*s,p.y+55*s},right+s,state);
             draw_segments(draw,{x,p.y+55*s},right-state_width,evidence_segments(file.write_success,file.write_failed,file.read_only,file.mention_only));}
            draw->AddLine({p.x,p.y+h-s},{p.x+w,p.y+h-s},palette().border,s);
            if(hover)widgets::tooltip("%s",file.path.c_str());
        }
        draw_list_footer();ImGui::PopStyleVar();ImGui::EndChild();
        if(picked<results.files.size()) {
            const auto key=results.files[picked].file_key,sample=results.files[picked].sample_turn_id;
            has_turn=false;selected_session_id.clear();selected_turn_id.clear();
            if(!sample.empty())select_turn(sample,false);
            select_file(key,sample);
        }
    }

    void draw_turn_picker() {
        if(turn.turns.empty())return;
        const float s=ui_scale(),w=ImGui::GetContentRegionAvail().x;
        const auto pos=ImGui::GetCursorScreenPos();
const char* prev=u8"上一轮";const char* next=u8"下一轮";
        std::size_t index=0;for(std::size_t i=0;i<turn.turns.size();++i)if(turn.turns[i].id==turn.turn_id)index=i;
        const float steps=widgets::step_pair_width(prev,next,ImGui::GetStyle().FramePadding.x,s),field=w-steps-8*s;
        std::string target;
        auto label=u8"第 "+std::to_string(index+1)+" / "+std::to_string(turn.turns.size())+u8" 轮";
        if(!turn.turns[index].summary.empty())label+=u8"  ·  "+turn.turns[index].summary;
        if(widgets::begin_select("##jump",fit_text(label,field-52*s).c_str(),field,s)) {
            const float row_w=field-60*s;
            for(std::size_t i=0;i<turn.turns.size();++i){
                const auto& t=turn.turns[i];ImGui::PushID(int(i));
                const auto line=u8"第 "+std::to_string(t.ordinal)+u8" 轮  ·  "+(t.summary.empty()?u8"未记录用户提问":t.summary);
                if(menu_row((fit_text(line,row_w-28*s)+"##turn").c_str(),Icon::none,i==index))target=t.id;
                if(i==index)ImGui::SetItemDefaultFocus();
                ImGui::PopID();
            }
            ImGui::EndCombo();
        }
        ImGui::SetCursorScreenPos({pos.x+w-steps,pos.y});
        const int step=widgets::step_pair(prev,next,index>0,index+1<turn.turns.size(),s);
        if(step)target=turn.turns[step<0?index-1:index+1].id;
        if(!target.empty())select_turn(target,true);
    }
    // Each card is one target: click anywhere to reveal the location in Explorer.
    void draw_location_card() {
        const float s=ui_scale();const auto origin=ImGui::GetCursorScreenPos();
        const auto gap=10*s,w=(ImGui::GetContentRegionAvail().x-2*gap)/3.f,h=58*s;
        auto* draw=ImGui::GetWindowDrawList();
        const auto location=[&](int index,Icon icon,ImU32 color,const char* title,const std::string& path,bool available) {
            const auto x=origin.x+index*(w+gap),y=origin.y;
            ImGui::SetCursorScreenPos({x,y});ImGui::PushID(index);
            ImGui::BeginDisabled(!available);
            const bool clicked=ImGui::InvisibleButton("##location",{w,h},ImGuiButtonFlags_EnableNav);
            ImGui::EndDisabled();ImGui::PopID();
            const bool hover=available&&ImGui::IsItemHovered();
const bool held=hover&&ImGui::IsMouseDown(ImGuiMouseButton_Left);
            const ImVec2 a{x,y},b{x+w,y+h};
            if(path.empty()) { // Nothing recorded: keep the slot, but don't let it look clickable.
                draw->AddRectFilled(a,b,palette().elevated,10*s);draw->AddRect(a,b,palette().border,10*s,0,s);
            } else widgets::raised(draw,a,b,10*s,s,widgets::neutral_surface(hover,held));
            widgets::icon_tile(draw,icon,{x+28*s,y+h*.5f},34*s,path.empty()?palette().muted:color,s);
            const float tx=x+54*s;float right=x+w-12*s;
            if(available) {
                widgets::draw_icon(draw,Icon::open,{right-8*s,y+h*.5f},17*s,hover?palette().accent_ink:palette().muted,2.f);
                right-=26*s;
            }
            {theme::FontScope small(theme::fonts.small);draw_text_elided(draw,{tx,y+10*s},palette().sub,title,right-tx);}
            const auto name=path.substr(path.find_last_of("/\\")+1);
            draw_text_elided(draw,{tx,y+30*s},path.empty()?palette().muted:palette().ink,path.empty()?u8"未记录":name,right-tx);
            if(!path.empty()&&ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))widgets::tooltip(available?u8"在资源管理器中打开\n%s":"%s",path.c_str());
            if(clicked){const auto result=win::reveal_in_explorer(owner_hwnd,path);notify_trace(result.ok,result.message);}
        };
        const auto violet=theme::rgb(theme::light?0x7744BA:0xC8A6FF);
        location(0,Icon::chat,palette().accent_ink,u8"对话日志",turn.conversation_log_path,!turn.conversation_log_path.empty());
        const auto process=turn.intermediate_paths.empty()?std::string():turn.intermediate_paths.front();
        location(1,Icon::folder,palette().amber,u8"中间过程目录",process,!process.empty());
        if(!turn.artifact_directory.empty())location(2,Icon::box,violet,u8"产物目录",turn.artifact_directory,true);
        else if(turn.candidate_artifacts.empty())location(2,Icon::box,violet,u8"主要产物",{},false);
        else location(2,Icon::box,violet,u8"主要产物",turn.candidate_artifacts.front().path,turn.candidate_artifacts.front().existence==DiskExistence::exists);
        ImGui::SetCursorScreenPos({origin.x,origin.y+h+10*s});
    }
    // One scrolling reader. Heights are cached because a message can be megabytes long.
    void draw_turn_detail(float height) {
        const float s=ui_scale();
        ImGui::PushID(turn.turn_id.c_str());
        ImGui::BeginChild("##reader",{0,height});
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing,{6*s,6*s});
        const float width=ImGui::GetContentRegionAvail().x,wrap=width-24*s;
        if(message_heights.size()!=turn.messages.size()||std::abs(message_width-width)>.5f) {
            message_heights.clear();message_width=width;
            for(const auto& message:turn.messages)message_heights.push_back(ImGui::CalcTextSize(message.text.c_str(),nullptr,false,wrap).y);
        }
        auto* draw=ImGui::GetWindowDrawList();
        for(std::size_t i=0;i<turn.messages.size();++i) {
            const auto& message=turn.messages[i];ImGui::PushID(static_cast<int>(i));
            const bool user=message.role=="user";
            {theme::FontScope small(theme::fonts.small);
             if(i)ImGui::Dummy({0,2*s});
             const auto color=user?palette().accent_ink:palette().green;const auto at=ImGui::GetCursorScreenPos();
             widgets::draw_icon(draw,user?Icon::user:Icon::chat,{at.x+8*s,at.y+ImGui::GetFontSize()*.5f},16*s,color,2.f);
             ImGui::SetCursorScreenPos({at.x+22*s,at.y});text_color(color,user?u8"用户提问":u8"助手回复");}
            const float full=message_heights[i],limit=200*s;
            const bool folded=user&&!user_expanded&&full>limit+40*s;
            const float shown=folded?limit:full,pad=user?10*s:0.f,inset=user?12*s:0.f;
            const auto p=ImGui::GetCursorScreenPos();
            ImGui::Dummy({width,shown+2*pad});
            if(ImGui::IsItemVisible()) {
                if(user) {
                    const ImVec2 end{p.x+width,p.y+shown+2*pad};
                    draw->AddRectFilled(p,end,palette().elevated,9*s);draw->AddRect(p,end,palette().border,9*s,0,s);
                }
                const ImVec4 clip{p.x,p.y,p.x+width,p.y+shown+2*pad};
                draw->AddText(nullptr,0.f,{p.x+inset,p.y+pad},palette().ink,message.text.data(),message.text.data()+message.text.size(),wrap,&clip);
            }
            if(user&&full>limit+40*s&&small_secondary_button(folded?u8"展开全文":u8"收起",true,folded?Icon::chevron_down:Icon::chevron_up))user_expanded=!user_expanded;
            if(!message.raw.empty()&&disclosure(u8"注入的系统上下文（AGENTS.md / 环境信息）")) {
                theme::FontScope small(theme::fonts.small);wrapped_str(palette().sub,message.raw);
            }
            ImGui::PopID();
        }
        if(turn.messages.empty()||disclosure(u8"工具调用与原始记录")) {
            if(turn_content_buf.empty())turn_content_buf.push_back('\0');
            theme::FontScope font(theme::fonts.mono);
            ImGui::InputTextMultiline("##turn_content",turn_content_buf.data(),turn_content_buf.size(),ImVec2(-1,std::max(180*s,height*.6f)),ImGuiInputTextFlags_ReadOnly);
        }
        // Fade text out where it continues beyond the edge instead of slicing it.
        const auto top=ImGui::GetWindowPos();const float bottom=top.y+ImGui::GetWindowHeight(),fade=18*s;
        const auto solid=palette().surface,clear=with_alpha(solid,0);
        if(ImGui::GetScrollY()>1)draw->AddRectFilledMultiColor(top,{top.x+width,top.y+fade},solid,solid,clear,clear);
        if(ImGui::GetScrollY()<ImGui::GetScrollMaxY()-1)
            draw->AddRectFilledMultiColor({top.x,bottom-fade},{top.x+width,bottom},clear,clear,solid,solid);
        ImGui::PopStyleVar();ImGui::EndChild();ImGui::PopID();
    }
    void file_location_action(const std::string& path,DiskExistence state,bool authorized) {
        if(state==DiskExistence::unknown&&!authorized&&eligible_workspace_path(path)) {
            if(small_secondary_button(u8"授权目录"))pending_scan=ScanRequest{ScanKind::workspace_path,path};
            if(ImGui::IsItemHovered())widgets::tooltip("%s",u8"只读授权该文件所在目录，核验文件是否存在");
        } else if(small_secondary_button(u8"打开位置",state==DiskExistence::exists)) {
            const auto result=win::reveal_in_explorer(owner_hwnd,path);notify_trace(result.ok,result.message);
        }
    }
    static constexpr float file_step=50.f, section_head=34.f;
    void draw_session_files(float height) {
        const float s=ui_scale(),width=ImGui::GetContentRegionAvail().x;
        const auto head=ImGui::GetCursorScreenPos();auto* outer=ImGui::GetWindowDrawList();
        outer->AddLine({head.x,head.y},{head.x+width,head.y},palette().border,s);
        float x=head.x;
        {theme::FontScope bold(theme::fonts.bold);const auto title=u8"文件与产物  "+std::to_string(turn.files.size());
         outer->AddText({x,head.y+12*s},palette().ink,title.c_str());x+=ImGui::CalcTextSize(title.c_str()).x+14*s;}
        const bool unknown=std::any_of(turn.files.begin(),turn.files.end(),[](const auto& f){return !f.deferred&&f.existence==DiskExistence::unknown&&!f.authorized;});
        const float back=has_file?small_button_width(u8"返回对话",Icon::back):0.f;
        {theme::FontScope small(theme::fonts.small);
         const char* hint=turn.files.empty()?u8"本会话没有记录文件路径":has_file?"":unknown?u8"部分目录未授权，点「授权目录」可只读核验":u8"点击文件查看证据链";
         draw_text_elided(outer,{x,head.y+14*s},palette().muted,hint,head.x+width-back-x-10*s);}
        bool close=false;
        if(has_file){ImGui::SetCursorScreenPos({head.x+width-back,head.y+6*s});close=small_secondary_button(u8"返回对话",true,Icon::back);}
        ImGui::SetCursorScreenPos({head.x,head.y+(section_head+4)*s});
        if(turn.files.empty()||height<=0){ImGui::Dummy({0,0});if(close){has_file=false;selected_file_key.clear();}return;}
        std::string toggle_key,toggle_turn;
        ImGui::PushID(turn.session_id.c_str());ImGui::BeginChild("##related",{0,height});
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing,{4*s,0});
        int remaining_probes=4; // Spread newly visible rows over frames, including fast scrolls.
        const float step=file_step*s;ImGuiListClipper clip;clip.Begin(int(turn.files.size()),step);
        while(clip.Step())for(int i=clip.DisplayStart;i<clip.DisplayEnd;++i) {
            auto& f=turn.files[std::size_t(i)];ImGui::PushID(i);
            if(f.deferred&&remaining_probes>0&&!scan.active()) {
                --remaining_probes;
                try {backend->refresh_visible_file(f);}
                catch(const std::exception& e){notify_trace(false,e.what());}
            }
            const auto p=ImGui::GetCursorScreenPos();auto* draw=ImGui::GetWindowDrawList();
            const bool grant=!f.deferred&&f.existence==DiskExistence::unknown&&!f.authorized&&eligible_workspace_path(f.path);
            const auto w=ImGui::GetContentRegionAvail().x,open=small_button_width(grant?u8"授权目录":u8"打开位置");
            const auto status=f.write_success?EvidenceStatus::write_success:f.write_failed?EvidenceStatus::write_failed:
                f.read_only?EvidenceStatus::read_only:f.mention_only?EvidenceStatus::mention_only:EvidenceStatus::unknown;
            const bool candidate=f.tag==ManualTag::none&&f.candidate&&!f.write_success;
            const char* label=f.tag!=ManualTag::none?manual_tag_label(f.tag):candidate?u8"候选产物":evidence_status_label(status);
            const auto label_color=f.tag!=ManualTag::none?tag_color(f.tag):candidate?palette().accent_ink:evidence_color(status);
            const char* disk=f.deferred?u8"待核验":f.existence==DiskExistence::unknown&&!f.authorized?u8"未授权":disk_existence_label(f.existence);
            const bool selected=has_file&&selected_file_key==f.file_key;
            if(ImGui::InvisibleButton("##row",{w-open-8*s,step},ImGuiButtonFlags_EnableNav)){toggle_key=f.file_key;toggle_turn=f.sample_turn_id;}
            const bool hover=ImGui::IsItemHovered();
            if(hover)widgets::tooltip("%s",f.path.c_str());
            if(selected||hover)draw->AddRectFilled(p,{p.x+w-open-4*s,p.y+step-s},selected?palette().selected:palette().hover,7*s);
            const float mid=p.y+step*.5f;float text_right=p.x+w-open-16*s;
            draw_file_icon(draw,{p.x+20*s,mid},f.path,f.directory);
            {theme::FontScope small(theme::fonts.small);
             // Existing files are the normal case; only exceptions need words.
             if(f.existence!=DiskExistence::exists) {
                 text_right-=ImGui::CalcTextSize(disk).x;
                 draw->AddText({text_right,mid-ImGui::GetFontSize()*.5f},existence_color(f.existence),disk);text_right-=10*s;
             }
             const float label_width=ImGui::CalcTextSize(label).x+14*s;
             if(text_right-p.x>label_width+150*s){text_right-=label_width;draw_badge_at(draw,{text_right,mid-ImGui::GetFontSize()*.5f-2*s},label,label_color);text_right-=10*s;}}
            const float tx=p.x+44*s;
            draw_text_elided(draw,{tx,mid-19*s},palette().ink,f.display_name,text_right-tx);
            {theme::FontScope small(theme::fonts.small);
             const auto prefix=f.size_label.empty()?std::string():f.size_label+"  ·  ";
             const float used=ImGui::CalcTextSize(prefix.c_str()).x;
             if(used<text_right-tx) {
                 draw->AddText({tx,mid+3*s},palette().muted,prefix.c_str());
                 draw->AddText({tx+used,mid+3*s},palette().muted,fit_path(f.path.substr(0,f.path.find_last_of("/\\")),text_right-tx-used).c_str());
             }}
            ImGui::SetCursorScreenPos({p.x+w-open,mid-(theme::fonts.body->FontSize+12*s)*.5f});
            if(!f.deferred)file_location_action(f.path,f.existence,f.authorized);
            draw->AddLine({p.x,p.y+step-s},{p.x+w,p.y+step-s},palette().border,s);
            ImGui::SetCursorScreenPos({p.x,p.y+step});ImGui::PopID();
        }
        ImGui::PopStyleVar();ImGui::EndChild();ImGui::PopID();
        if(close||(!toggle_key.empty()&&has_file&&toggle_key==selected_file_key)){has_file=false;selected_file_key.clear();}
        else if(!toggle_key.empty())select_file(toggle_key,toggle_turn);
    }
    void draw_evidence_section() {
        const float s=ui_scale();
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding,{14*s,12*s});
        ImGui::PushStyleColor(ImGuiCol_ChildBg,palette().canvas);
        ImGui::BeginChild("##evidence",{0,std::max(220*s,ImGui::GetContentRegionAvail().y)},ImGuiChildFlags_AlwaysUseWindowPadding);
        ImGui::PopStyleColor();ImGui::PopStyleVar();
        const float width=ImGui::GetContentRegionAvail().x;
        {theme::FontScope bold(theme::fonts.bold);
         text_color_str(palette().ink,fit_text(file_evidence.display_name,width*.5f));}
        ImGui::SameLine(0,8*s);badge(disk_existence_label(file_evidence.existence),existence_color(file_evidence.existence));
        if(file_evidence.tag!=ManualTag::none){ImGui::SameLine(0,6*s);badge(manual_tag_label(file_evidence.tag),tag_color(file_evidence.tag));}
        {theme::FontScope mono(theme::fonts.mono);text_color_str(palette().sub,fit_path(file_evidence.path,width));}
        if(ImGui::IsItemHovered())widgets::tooltip("%s\n%s",file_evidence.path.c_str(),file_evidence.disk_state.c_str());

        const auto row=ImGui::GetCursorScreenPos();std::optional<ManualTag> tag;
        {theme::FontScope small(theme::fonts.small);ImGui::GetWindowDrawList()->AddText({row.x,row.y+7*s},palette().muted,u8"标记为");
         ImGui::SetCursorScreenPos({row.x+ImGui::CalcTextSize(u8"标记为").x+10*s,row.y});}
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding,{8*s,6*s});
        for(const auto option:{ManualTag::intermediate,ManualTag::final_deliverable}) {
            if(chip_button(manual_tag_label(option),file_evidence.tag==option,tag_color(option)))tag=option;
#ifdef AGENTTRACE_PANEL_TESTS
            {const auto p=ImGui::GetItemRectMin(),q=ImGui::GetItemRectMax();
             if(option==ManualTag::intermediate){page.tag_x=(p.x+q.x)*.5f;page.tag_y=(p.y+q.y)*.5f;}
             else {page.final_x=(p.x+q.x)*.5f;page.final_y=(p.y+q.y)*.5f;}}
#endif
            ImGui::SameLine(0,6*s);
        }
        if(file_evidence.tag!=ManualTag::none){
            if(chip_button(u8"清除标记",false,palette().sub))tag=ManualTag::none;
#ifdef AGENTTRACE_PANEL_TESTS
            {const auto p=ImGui::GetItemRectMin(),q=ImGui::GetItemRectMax();page.clear_x=(p.x+q.x)*.5f;page.clear_y=(p.y+q.y)*.5f;}
#endif
            ImGui::SameLine(0,6*s);
        }
        ImGui::PopStyleVar();
        const bool grant=file_evidence.existence==DiskExistence::unknown&&!file_evidence.authorized&&eligible_workspace_path(file_evidence.path);
        ImGui::SetCursorScreenPos({std::max(ImGui::GetCursorScreenPos().x,row.x+width-small_button_width(grant?u8"授权目录":u8"打开位置")),row.y});
        file_location_action(file_evidence.path,file_evidence.existence,file_evidence.authorized);
#ifdef AGENTTRACE_PANEL_TESTS
        if(grant){const auto p=ImGui::GetItemRectMin(),q=ImGui::GetItemRectMax();page.grant_x=(p.x+q.x)*.5f;page.grant_y=(p.y+q.y)*.5f;}
#endif

        ImGui::Spacing();
        {theme::FontScope bold(theme::fonts.bold);
         text_color_str(palette().ink,u8"证据链  "+std::to_string(file_evidence.timeline.size()));}
        std::string jump;
        if(file_evidence.timeline.empty())text_color(palette().muted,u8"没有证据记录。");
        else {
            const float step=50*s;ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing,{0,0});
            ImGuiListClipper clip;clip.Begin(int(file_evidence.timeline.size()),step);
            while(clip.Step())for(int i=clip.DisplayStart;i<clip.DisplayEnd;++i) {
                const auto& event=file_evidence.timeline[std::size_t(i)];const auto p=ImGui::GetCursorScreenPos();
                const float w=ImGui::GetContentRegionAvail().x;auto* draw=ImGui::GetWindowDrawList();
                const bool target=!event.turn_id.empty(),here=event.turn_id==selected_turn_id;
                ImGui::PushID(i);
                if(ImGui::InvisibleButton("##event",{w,step},ImGuiButtonFlags_EnableNav)&&target&&!here)jump=event.turn_id;
                ImGui::PopID();
                const bool hover=ImGui::IsItemHovered();
                if(hover){
                    if(target&&!here)draw->AddRectFilled({p.x+20*s,p.y},{p.x+w,p.y+step},palette().hover,7*s);
                    widgets::tooltip("%s\n%s",fit_text(event.summary,720*s).c_str(),!target?u8"没有对应的轮次":here?u8"就是当前轮次":u8"点击跳转到这一轮");
                }
                const float cx=p.x+8*s,cy=p.y+17*s;
                if(i>0)draw->AddLine({cx,p.y},{cx,cy},palette().border_strong,1.5f*s);
                if(i+1<int(file_evidence.timeline.size()))draw->AddLine({cx,cy},{cx,p.y+step},palette().border_strong,1.5f*s);
                draw->AddCircleFilled({cx,cy},7*s,palette().canvas);
                draw->AddCircleFilled({cx,cy},4.5f*s,evidence_color(event.status));
                const float x=p.x+28*s;float right=p.x+w-8*s;
                {theme::FontScope small(theme::fonts.small);const char* label=evidence_status_label(event.status);
                 right-=ImGui::CalcTextSize(label).x+14*s;draw_badge_at(draw,{right,p.y+7*s},label,evidence_color(event.status));right-=10*s;}
                const auto agent=fit_text(event.agent_name,(right-x)*.6f);
                draw->AddText({x,p.y+8*s},palette().ink,agent.c_str());
                const float tool=x+ImGui::CalcTextSize(agent.c_str()).x+10*s;
                theme::FontScope small(theme::fonts.small);
                draw_text_elided(draw,{tool,p.y+10*s},palette().sub,event.tool_name,right-tool);
                const auto time=display_time(event.timestamp);draw->AddText({x,p.y+29*s},palette().muted,time.c_str());
                const float summary=x+ImGui::CalcTextSize(time.c_str()).x+12*s;
                draw_text_elided(draw,{summary,p.y+29*s},palette().sub,event.summary,p.x+w-8*s-summary);
            }
            ImGui::PopStyleVar();
        }
        ImGui::EndChild();
        if(tag)apply_file_tag(*tag);
        else if(!jump.empty())select_turn(jump,true);
    }

    void draw_right_panel() {
        const float s=ui_scale();
        const auto row=ImGui::GetCursorScreenPos();const float width=ImGui::GetContentRegionAvail().x,height=ImGui::GetFrameHeight();
        if(!has_turn) {
            draw_empty_hint(u8"还没有选中会话",u8"在中间的列表里选一个会话、命中轮次或文件，这里会显示对话内容、存放位置和文件证据链。");
            if(has_file){ImGui::Spacing();draw_evidence_section();}
            return;
        }
        const float copy_w=button_width(u8"复制整轮",Icon::copy),export_w=button_width(u8"脱敏导出 MD",Icon::upload),actions_w=copy_w+export_w+8*s;
        {theme::FontScope heading(theme::fonts.heading);const auto shown=fit_text(turn.session_title,std::max(40*s,width-actions_w-16*s));
         ImGui::GetWindowDrawList()->AddText(ImVec2(row.x,row.y+(height-ImGui::GetFontSize())*.5f),palette().ink,shown.c_str());}
        ImGui::SetCursorScreenPos(ImVec2(row.x+width-actions_w,row.y));
        if(secondary_button(u8"复制整轮",true,Icon::copy)){const auto result=win::copy_text_to_clipboard(owner_hwnd,turn.content);notify_trace(result.ok,result.message);}
        ImGui::SetCursorScreenPos(ImVec2(row.x+width-export_w,row.y));
        if(primary_button(u8"脱敏导出 MD",true,Icon::upload))open_export_modal();
        ImGui::SetCursorScreenPos(ImVec2(row.x,row.y+height+6*s));
        badge(fit_text(turn.agent_name,width*.4f).c_str(),agent_color(turn.agent_name));ImGui::SameLine(0,8*s);
        {theme::FontScope small(theme::fonts.small);ImGui::SetCursorPosY(ImGui::GetCursorPosY()+2*s);
         text_color_str(palette().sub,fit_text(turn.project_name+u8" · "+display_time(turn.timestamp),ImGui::GetContentRegionAvail().x));}
        if(ImGui::IsItemHovered())widgets::tooltip("%s\n%s",fit_text(turn.session_title,720*s).c_str(),turn.project_name.c_str());
        ImGui::SetCursorScreenPos({row.x,ImGui::GetCursorScreenPos().y+2*s});
        draw_turn_picker();
        ImGui::SetCursorScreenPos({row.x,ImGui::GetCursorScreenPos().y+2*s});
        draw_location_card();
        // The conversation takes whatever the file list does not need. Opening a file
        // swaps the conversation for its evidence chain, so neither is squeezed.
        const float room=ImGui::GetContentRegionAvail().y,rows=float(turn.files.size())*file_step*s,head=(section_head+4)*s,gap=8*s;
        if(has_file) {
            draw_session_files(std::min(rows,std::max(2*file_step*s,room*.34f)));
            draw_evidence_section();
        } else {
            const float files=std::min(rows,std::max(2*file_step*s,room*.45f));
            draw_turn_detail(std::max(150*s,room-files-head-2*gap));
            draw_session_files(files);
        }
    }


    // -----------------------------------------------------------------------
    // Tab 2: RuleSync rule management
    // -----------------------------------------------------------------------

    void draw_rulesync_tab() {
        const float s=ui_scale();const auto origin=ImGui::GetCursorScreenPos(),size=pane_area(origin);
        const float left=std::floor(std::clamp(size.x*.3f,320*s,520*s)),right=std::max(1.f,size.x-left);
        const int listed=static_cast<int>(targets.size())-hidden_target_count()+(missing_target_count()?1:0);
        const float rows=static_cast<float>(std::max(2,listed))*target_step*s+76*s;
        const float top=std::floor(std::clamp(rows,std::min(150*s,size.y*.4f),std::max(150*s,size.y*.4f)));
        pane("##rules_left",{left,size.y},palette().sidebar,[&](){draw_rules_left();});
        ImGui::SetCursorScreenPos({origin.x+left,origin.y});
        pane("##rule_targets",{right,top},palette().surface,[&](){draw_rule_targets();});
        ImGui::SetCursorScreenPos({origin.x+left,origin.y+top});
        pane("##rule_diff",{right,std::max(120*s,size.y-top)},palette().surface,[&](){draw_rule_lower();});
        auto* draw=ImGui::GetWindowDrawList();
        draw->AddLine({origin.x+left,origin.y},{origin.x+left,origin.y+size.y},palette().border,s);
        draw->AddLine({origin.x+left,origin.y+top},{origin.x+size.x,origin.y+top},palette().border,s);
    }
    static constexpr float target_step=40.f;

    // Section heading on the left, right-aligned actions on the same line.
    // Returns the row origin; the caller places its buttons and then calls end_heading().
    ImVec2 heading_row(const char* title) {
        theme::FontScope heading(theme::fonts.heading);const auto p=ImGui::GetCursorScreenPos();
        ImGui::GetWindowDrawList()->AddText({p.x,p.y+(heading_height()-ImGui::GetFontSize())*.5f},palette().ink,title);
        return p;
    }
    static float heading_height(){return theme::fonts.body->FontSize+16*ui_scale();}
    static void end_heading(ImVec2 p){ImGui::SetCursorScreenPos({p.x,p.y+heading_height()+8*ui_scale()});}

    void draw_rules_left() {
        const float s=ui_scale();const float width=ImGui::GetContentRegionAvail().x;
        const auto head=heading_row(u8"规则片段");
        ImGui::SetCursorScreenPos({head.x+width-button_width(u8"新建",Icon::plus),head.y});
        if(secondary_button(u8"新建",true,Icon::plus))add_snippet();
        end_heading(head);

        const float row=36*s;
        const float list=std::min(static_cast<float>(std::max<std::size_t>(1,snippets.size()))*(row+2*s),std::max(3*row,ImGui::GetContentRegionAvail().y*.36f));
        int clicked=-1;
        ImGui::BeginChild("##snippet_list",{0,list});
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing,{0,0});
        if(snippets.empty())wrapped_text(palette().muted,u8"还没有规则片段，点击「新建」开始编辑。");
        for(std::size_t index=0;index<snippets.size();++index) {
            ImGui::PushID(static_cast<int>(index));
            const bool selected=selected_snippet==static_cast<int>(index);
            const bool draft=snippet_drafts.find(snippets[index].id)!=snippet_drafts.end();
            const auto p=ImGui::GetCursorScreenPos();const float w=ImGui::GetContentRegionAvail().x,box=small_checkbox_size();
            auto* draw=ImGui::GetWindowDrawList();
            ImGui::SetCursorScreenPos({p.x+box+18*s,p.y});
            if(ImGui::InvisibleButton("##snippet",{std::max(1.f,w-box-18*s),row},ImGuiButtonFlags_EnableNav))clicked=static_cast<int>(index);
            if(selected||ImGui::IsItemHovered())draw->AddRectFilled(p,{p.x+w,p.y+row},selected?palette().selected:palette().hover,7*s);
            const auto color=draft?palette().amber:!snippets[index].enabled?palette().muted:selected?palette().accent_ink:palette().ink;
            const auto title=draft?snippets[index].title+u8" · 未保存":snippets[index].title;
            draw_text_elided(draw,{p.x+box+20*s,p.y+(row-ImGui::GetFontSize())*.5f},color,title,w-box-30*s);
            ImGui::SetCursorScreenPos({p.x+10*s,p.y+(row-box)*.5f});
            bool enabled=snippets[index].enabled;
            if(small_checkbox("##snippet_enabled",&enabled)) {
                const auto result=guarded([this,index,enabled]() {
                    return backend->set_rule_snippet_enabled(snippets[index].id,enabled);
                });
                if(result.ok){snippets[index].enabled=enabled;invalidate_sync_preview(true);}
                notify_rules(result.ok,result.message);
            }
            if(ImGui::IsItemHovered())widgets::tooltip("%s",enabled?u8"点击停用此片段":u8"点击启用此片段");
            ImGui::SetCursorScreenPos({p.x,p.y+row});ImGui::Dummy({0,2*s});
            ImGui::PopID();
        }
        ImGui::PopStyleVar();ImGui::EndChild();
        if(clicked>=0&&clicked!=selected_snippet){selected_snippet=clicked;load_snippet_into_editor();}

        ImGui::Spacing();ImGui::Separator();ImGui::Spacing();
        if(selected_snippet<0||selected_snippet>=static_cast<int>(snippets.size())) {
            wrapped_text(palette().muted,u8"选择一个片段后可在这里编辑。");
            return;
        }
        {theme::FontScope small(theme::fonts.small);text_color(palette().sub,u8"标题");}
        ImGui::SetNextItemWidth(-1.f);
        const auto edited=[&](){snippet_dirty=true;update_current_draft();invalidate_sync_preview(true);};
        if(input_text_string("##snippet_title",snippet_title))edited();
        widgets::focus_ring(s);
        {theme::FontScope small(theme::fonts.small);text_color(palette().sub,u8"正文（Markdown）");}
        const float footer=ImGui::GetFrameHeight()+15*s+3*8*s;
        if(input_text_multiline_string("##snippet_body",snippet_body,{ImGui::GetContentRegionAvail().x,std::max(84*s,ImGui::GetContentRegionAvail().y-footer)}))edited();
        widgets::focus_ring(s);
        const auto actions=ImGui::GetCursorScreenPos();
        if(primary_button(u8"保存修改",snippet_dirty,Icon::check))save_current_snippet();
        if(snippet_dirty){ImGui::SameLine();ImGui::AlignTextToFramePadding();text_color(palette().amber,u8"未保存");}
        ImGui::SetCursorScreenPos({actions.x+width-button_width(u8"删除片段",Icon::trash),actions.y});
        if(danger_button(u8"删除片段",true,Icon::trash)) {
            pending_delete_id=snippets[static_cast<std::size_t>(selected_snippet)].id;
            pending_delete_title=snippets[static_cast<std::size_t>(selected_snippet)].title;
            request_delete_confirm=true;
        }
        theme::FontScope small(theme::fonts.small);
        text_color_str(palette().muted,fit_text(u8"同步只改受管区块，区块外的内容原样保留。",width));
    }

    void draw_rule_targets() {
        const float s=ui_scale();const float width=ImGui::GetContentRegionAvail().x;
        const auto head=heading_row(u8"目标文件");
        {theme::FontScope small(theme::fonts.small);
         const auto caption=u8"已勾选 "+std::to_string(selected_editable_count())+" / "+std::to_string(static_cast<int>(targets.size())-hidden_target_count());
         ImGui::GetWindowDrawList()->AddText({head.x+theme::fonts.heading->CalcTextSizeA(theme::fonts.heading->FontSize,1e9f,0,u8"目标文件").x+14*s,
             head.y+(heading_height()-ImGui::GetFontSize())*.5f+2*s},palette().muted,caption.c_str());}
        ImGui::SetCursorScreenPos({head.x+width-button_width(u8"授权规则目录",Icon::folder_plus),head.y});
        if(secondary_button(u8"授权规则目录",true,Icon::folder_plus)) {
            open_rule_directory_menu();
        }
        if(request_rule_menu){request_rule_menu=false;open_rule_directory_menu();}
        widgets::popup_below_item(s);
        ImGui::SetNextWindowSizeConstraints({0,0},{1e9f,ImGui::GetIO().DisplaySize.y*.7f});
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding,{widgets::popup_padding(s),widgets::popup_padding(s)});ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing,{0,2*s});
        if(ImGui::BeginPopup("##authorize_rule_root")){draw_rule_directory_menu();ImGui::EndPopup();}
        ImGui::PopStyleVar(2);
        end_heading(head);

        if(targets.empty()){wrapped_text(palette().muted,u8"还没有目标文件。点击“授权规则目录”，会列出本机已有的规则文件。");return;}
        if(selected_target>=0&&!target_visible(targets[static_cast<std::size_t>(selected_target)]))focus_target({});
        ImGui::BeginChild("##rule_target_rows",{0,0});
        const int hidden=hidden_target_count(),missing=missing_target_count();
        if(hidden==static_cast<int>(targets.size()))
            wrapped_text(palette().muted,u8"已授权的目录里还没有规则文件。点击“授权规则目录”，可以添加其他目录。");
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing,{0,0});
        const float row=target_step*s,box=small_checkbox_size();
        for(std::size_t index=0;index<targets.size();++index) {
            auto& target=targets[index];if(!target_visible(target))continue;
            ImGui::PushID(static_cast<int>(index));
            const bool focused=selected_target==static_cast<int>(index);
            const auto p=ImGui::GetCursorScreenPos();const float w=ImGui::GetContentRegionAvail().x,mid=p.y+row*.5f;
            auto* draw=ImGui::GetWindowDrawList();
            ImGui::SetCursorScreenPos({p.x+box+18*s,p.y});
            const bool clicked=ImGui::InvisibleButton("##target_focus",{std::max(1.f,w-box-18*s),row},ImGuiButtonFlags_EnableNav);
            const bool hover=ImGui::IsItemHovered();
            if(hover)widgets::tooltip("%s\n%s",target.path.c_str(),target.format_label.c_str());
            if(focused||hover)draw->AddRectFilled(p,{p.x+w,p.y+row-s},focused?palette().selected:palette().hover,7*s);
            if(clicked) {
                selected_target=static_cast<int>(index);rule_view=0;
                drop_clean_files(); // A second click reads the file again.
                if(has_sync_preview)for(std::size_t file=0;file<sync_preview.files.size();++file)
                    if(sync_preview.files[file].target_id==target.id){preview_file_index=static_cast<int>(file);break;}
            }
            float right=p.x+w-10*s;
            {theme::FontScope small(theme::fonts.small);const float y=mid-ImGui::GetFontSize()*.5f;
             const char* drift=rule_drift_label(target.drift);right-=ImGui::CalcTextSize(u8"未创建").x+14*s;
             draw_badge_at(draw,{right,y-2*s},drift,drift_color(target.drift));
             const char* scope=rule_scope_label(target.scope);right-=ImGui::CalcTextSize(scope).x+16*s;
             draw->AddText({right,y},palette().muted,scope);right-=16*s;}
            const auto open=open_files.find(target.id);const bool unsaved=open!=open_files.end()&&open->second.dirty;
            const float x=p.x+box+20*s;const auto name=fit_text(unsaved?target.display_name+u8" · 未保存":target.display_name,(right-x)*.6f);
            draw->AddText({x,mid-ImGui::GetFontSize()*.5f},unsaved?palette().amber:target.editable?palette().ink:palette().muted,name.c_str());
            const float path=x+ImGui::CalcTextSize(name.c_str()).x+14*s;
            {theme::FontScope small(theme::fonts.small);
             if(right-path>40*s)draw->AddText({path,mid-ImGui::GetFontSize()*.5f+s},palette().muted,fit_path(target.path,right-path).c_str());}
            ImGui::SetCursorScreenPos({p.x+10*s,mid-box*.5f});
            bool checked=target.selected;
            ImGui::BeginDisabled(!target.editable);
            if(small_checkbox("##target_selected",&checked)) {
                const auto result=guarded([this,&target,checked](){return backend->set_rule_target_selected(target.id,checked);});
                if(result.ok){target.selected=checked;invalidate_sync_preview(true);}
                else notify_rules(false,result.message);
            }
            ImGui::EndDisabled();
            if(!target.editable&&ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))widgets::tooltip("%s",u8"非 Markdown 文件只读，不参与同步");
            draw->AddLine({p.x,p.y+row-s},{p.x+w,p.y+row-s},palette().border,s);
            ImGui::SetCursorScreenPos({p.x,p.y+row});ImGui::Dummy({0,0});
            ImGui::PopID();
        }
        if(hidden||(show_missing_targets&&missing)) {
            const auto label=show_missing_targets?std::string(u8"收起未创建的文件"):u8"显示 "+std::to_string(hidden)+u8" 个未创建的文件";
            const auto p=ImGui::GetCursorScreenPos();auto* draw=ImGui::GetWindowDrawList();
            const float w=ImGui::CalcTextSize(label.c_str()).x+box+30*s;
            if(ImGui::InvisibleButton("##toggle_missing",{w,row},ImGuiButtonFlags_EnableNav))show_missing_targets=!show_missing_targets;
            const auto color=ImGui::IsItemHovered()?palette().accent_ink:palette().sub;
            widgets::draw_icon(draw,show_missing_targets?Icon::chevron_up:Icon::chevron_down,{p.x+10*s+box*.5f,p.y+row*.5f},widgets::icon_edge*s,color);
            draw->AddText({p.x+box+20*s,p.y+(row-ImGui::GetFontSize())*.5f},color,label.c_str());
        }
        ImGui::PopStyleVar();ImGui::EndChild();
    }

    void open_rule_directory_menu() {
        rule_directories.clear();
        const auto result=guarded([&](){rule_directories=backend->probe_rule_directories();return ActionResult{true,{}};});
        if(!result.ok)notify_toolbar(false,result.message);
        ImGui::OpenPopup("##authorize_rule_root");
    }

    // Lists what is already on this computer first, so that nobody has to guess a folder.
    void draw_rule_directory_menu() {
        const float s=ui_scale();
        const auto authorize=[&](const std::string& path,RuleScope scope) {
            const auto result=guarded([&](){return backend->add_rule_directory(path,scope);});
            if(result.ok) {
                reload_rule_data(true);
                for(std::size_t index=0;index<targets.size();++index) // Show the new directory's file at once.
                    if(target_visible(targets[index])&&targets[index].path.size()>path.size()&&targets[index].path.compare(0,path.size(),path)==0) {
                        selected_target=static_cast<int>(index);rule_view=0;break;
                    }
            }
            notify_toolbar(result.ok,result.message);
        };
        const auto caption=[&](const char* text) {
            theme::FontScope small(theme::fonts.small);
            ImGui::Dummy({0,3*s});ImGui::SetCursorPosX(ImGui::GetCursorPosX()+10*s);text_color(palette().muted,text);
        };
        const auto note=[&](const std::string& text,ImU32 color) {
            theme::FontScope small(theme::fonts.small);
            ImGui::SetCursorPosX(ImGui::GetCursorPosX()+36*s);text_color_str(color,fit_path(text,460*s));
            if(ImGui::IsItemHovered())widgets::tooltip("%s",text.c_str());
        };
        const auto rows=[&](bool found) {
            for(const auto& item:rule_directories) {
                if(item.files.empty()==found)continue;
                std::string files;for(const auto& file:item.files)files+=(files.empty()?"":u8"、")+file;
                auto label=(item.added?u8"已授权 ":u8"授权 ")+item.name+(found?u8"（"+files+u8"）":std::string());
                ImGui::PushID(item.id.c_str());
                ImGui::BeginDisabled(item.added||!item.blocked.empty());
                if(menu_row(label.c_str(),item.added?Icon::check:Icon::folder_plus))authorize(item.path,item.scope);
                ImGui::EndDisabled();
                note(item.path,palette().muted);
                if(const auto& remark=item.blocked.empty()?item.note:item.blocked;!remark.empty()){
                    theme::FontScope small(theme::fonts.small);
                    ImGui::SetCursorPosX(ImGui::GetCursorPosX()+36*s);
                    ImGui::PushTextWrapPos(ImGui::GetCursorPosX()+460*s);text_color_str(palette().amber,remark);ImGui::PopTextWrapPos();
                }
                ImGui::Dummy({0,3*s});
                ImGui::PopID();
            }
        };
        const bool any=std::any_of(rule_directories.begin(),rule_directories.end(),[](const auto& item){return !item.files.empty();});
        const bool empty=std::any_of(rule_directories.begin(),rule_directories.end(),[](const auto& item){return item.files.empty();});
        caption(any?u8"本机已有的规则文件":u8"没有在 Agent 目录和已知项目里找到规则文件");
        if(any)rows(true);
        if(empty){ImGui::Separator();caption(u8"还没有规则文件的 Agent 目录");rows(false);}
        ImGui::Separator();
        for(const auto scope:{RuleScope::project,RuleScope::global}) {
            if(!menu_row(scope==RuleScope::project?u8"添加项目规则目录...":u8"添加全局规则目录...",Icon::folder_plus))continue;
            const auto picked=win::pick_folder(owner_hwnd,u8"选择允许写入规则文件的目录");
            if(picked.ok)authorize(picked.path_utf8,scope);
            else if(!picked.cancelled)notify_toolbar(false,picked.message);
        }
    }

    void draw_rule_lower() {
        if(rule_view==0)draw_rule_editor();
        else draw_rule_diff();
    }
    // Tabs on the left; the caller places its buttons at the returned row.
    ImVec2 rule_view_row() {
        const auto p=ImGui::GetCursorScreenPos();
        const std::vector<const char*> labels={u8"文件内容",u8"变更预览"};
        const float drop=(heading_height()-segment_size(labels).y)*.5f;
        ImGui::SetCursorScreenPos({p.x,p.y+drop});segmented_control("##rule_view",labels,rule_view);
        return p;
    }
    bool can_rollback() const {return sync_status.can_rollback&&!sync_status.last_batch_id.empty();}
    void rollback_button(float gap) {
        if(!can_rollback())return;
        if(danger_button(u8"回滚上次写入",true,Icon::undo))request_restore_preview();
        ImGui::SameLine(0,gap);
    }
    float rollback_width(float gap) const {return can_rollback()?button_width(u8"回滚上次写入",Icon::undo)+gap:0.f;}

    void draw_rule_editor() {
        const float s=ui_scale(),width=ImGui::GetContentRegionAvail().x,gap=8*s;
        auto* open=current_file();
        const auto head=rule_view_row();
        const bool dirty=open&&open->dirty,saves=open&&open->file.ok&&open->file.editable;
        const char* reload=dirty?u8"放弃修改":u8"重新载入";
        const float actions=rollback_width(gap)+button_width(reload,Icon::refresh)+gap+button_width(u8"保存",Icon::check);
        ImGui::SetCursorScreenPos({head.x+width-actions,head.y});
        rollback_button(gap);
        const bool reset=secondary_button(reload,open!=nullptr,Icon::refresh);
#ifdef AGENTTRACE_PANEL_TESTS
        page.discard_x=ImGui::GetItemRectMin().x+10;page.discard_y=ImGui::GetItemRectMin().y+10;
#endif
        if(ImGui::IsItemHovered())widgets::tooltip("%s",dirty?u8"丢弃未保存的修改，重新读取磁盘上的文件":u8"重新读取磁盘上的文件");
        ImGui::SameLine(0,gap);
        bool save=primary_button(u8"保存",saves&&dirty,Icon::check);
        if(ImGui::IsItemHovered())widgets::tooltip("%s",u8"保存到这个文件（Ctrl+S），旧内容会先备份");
        end_heading(head);ImGui::Dummy({0,2*s});
        if(!open){wrapped_text(palette().muted,u8"在上方选择一个文件，就可以在这里查看和修改。");return;}

        const auto& file=open->file;
        const auto row=ImGui::GetCursorScreenPos();auto* draw=ImGui::GetWindowDrawList();
        const auto name=file.name+(open->editor.markdown?" (Markdown)":"")+(dirty?" *":"");
        draw->AddText(theme::fonts.bold,theme::fonts.bold->FontSize,row,dirty?palette().amber:palette().ink,name.c_str());
        const float after=theme::fonts.bold->CalcTextSizeA(theme::fonts.bold->FontSize,1e9f,0,name.c_str()).x+14*s;
        {theme::FontScope small(theme::fonts.small);const float y=row.y+2*s;
         std::string note=file.message;auto color=palette().amber;
         if(open->editor.limit_reached)note=u8"输入超过 1 MB，本次修改未应用";
         if(note.empty()&&!file.exists){note=u8"文件还不存在，保存后会创建";color=palette().blue;}
         else if(note.empty()&&!open->editor.lines.empty()) {
             const auto& at=open->editor;const int line=at.line_of(at.caret);
             int column=1;
             for(int i=at.lines[static_cast<std::size_t>(line)];i<at.caret;++i)
                 if((static_cast<unsigned char>(open->text[static_cast<std::size_t>(i)])&0xC0)!=0x80)++column;
             note=u8"第 "+std::to_string(line+1)+u8" 行，第 "+std::to_string(column)+u8" 列";color=palette().muted;
         }
         const auto shown=fit_text(note,width*.5f);const float note_width=ImGui::CalcTextSize(shown.c_str()).x;
         draw->AddText({row.x+width-note_width,y},color,shown.c_str());
         if(const float room=width-after-note_width-16*s;room>40*s)
             draw->AddText({row.x+after,y},palette().muted,fit_path(file.path,room).c_str());}
        ImGui::Dummy({width,theme::fonts.bold->FontSize+2*s});
        if(ImGui::IsItemHovered())widgets::tooltip("%s",file.path.c_str());

        if(file.ok) {
            ImGui::PushID(file.id.c_str());
            if(widgets::text_editor("##rule_file",open->text,!file.editable,
                                    {width,std::max(60*s,ImGui::GetContentRegionAvail().y)},open->editor,s))
                open->dirty=open->text!=file.text;
            ImGui::PopID();
            save|=open->dirty&&(open->editor.active||!ImGui::IsAnyItemActive())&&!ImGui::IsPopupOpen("",ImGuiPopupFlags_AnyPopupId|ImGuiPopupFlags_AnyPopupLevel)&&
                  ImGui::IsKeyChordPressed(ImGuiMod_Ctrl|ImGuiKey_S);
        }
        if(reset&&open->dirty)pending_discard=shown_file;
        else if(reset){open_files.erase(shown_file);shown_file.clear();}
        else if(save)save_rule_file();
    }

    void draw_rule_diff() {
        const float s=ui_scale(),width=ImGui::GetContentRegionAvail().x,gap=8*s;
        const auto unsaved=unsaved_before_sync();
        const bool can_sync=has_sync_preview&&!sync_preview_invalidated&&sync_preview.ok&&
                            !sync_preview.plan_token.empty()&&sync_preview.changed_files>0&&unsaved.empty();
        const bool stale=!has_sync_preview||sync_preview_invalidated;

        const auto head=rule_view_row();
        const char* generate=stale?u8"生成预览":u8"重新生成";
        const float actions=button_width(generate,Icon::refresh)+gap+button_width(u8"确认同步",Icon::check)+rollback_width(gap);
        ImGui::SetCursorScreenPos({head.x+width-actions,head.y});
        rollback_button(gap);
        // The one emphasized button is always the next step.
        if(stale&&unsaved.empty()?primary_button(generate,true,Icon::refresh):secondary_button(generate,unsaved.empty(),Icon::refresh))generate_sync_preview(false);
        ImGui::SameLine(0,gap);
        if(can_sync?primary_button(u8"确认同步",true,Icon::check):secondary_button(u8"确认同步",false,Icon::check))request_sync_confirm=true;
        end_heading(head);

        const bool failed=!has_sync_preview&&sync_status.stage==RuleSyncStage::failed;
        std::string message=has_sync_preview?sync_preview.message:sync_status.message;
        auto color=failed?palette().red:palette().sub;
        if(!unsaved.empty()){message=unsaved;color=palette().amber;}
        else if(sync_preview_invalidated&&!failed){message=u8"目标或片段已变更，请重新生成预览。";color=palette().amber;}
        {theme::FontScope small(theme::fonts.small);
         if(can_rollback()&&!sync_status.last_target_name.empty())message+=u8"  ·  上次写入 "+sync_status.last_target_name+" "+sync_status.last_time;
         if(!message.empty()){text_color_str(color,fit_text(message,width));if(ImGui::IsItemHovered())widgets::tooltip("%s",message.c_str());}}

        const RuleDiffPreview* file=nullptr;
        if(has_sync_preview&&!sync_preview.files.empty()) {
            if(preview_file_index<0||preview_file_index>=static_cast<int>(sync_preview.files.size()))preview_file_index=0;
            const auto label=[](const RuleDiffPreview& item) {
                return item.target_name+(item.up_to_date?std::string(u8"   无变更"):"   +"+std::to_string(item.added_lines)+" / -"+std::to_string(item.removed_lines));
            };
            if(widgets::begin_select("##preview_file_combo",fit_text(label(sync_preview.files[static_cast<std::size_t>(preview_file_index)]),width-52*s).c_str(),width,s)) {
                for(std::size_t index=0;index<sync_preview.files.size();++index) {
                    const bool selected=static_cast<int>(index)==preview_file_index;
                    ImGui::PushID(static_cast<int>(index));
                    if(menu_row(label(sync_preview.files[index]).c_str(),Icon::file,selected))preview_file_index=static_cast<int>(index);
                    if(selected)ImGui::SetItemDefaultFocus();
                    ImGui::PopID();
                }
                ImGui::EndCombo();
            }
            file=&sync_preview.files[static_cast<std::size_t>(preview_file_index)];
            theme::FontScope small(theme::fonts.small);
            const auto hashes=file->before_sha256.substr(0,8)+" → "+file->after_sha256.substr(0,8);
            const float hash_width=ImGui::CalcTextSize(hashes.c_str()).x;
            text_color_str(palette().muted,fit_path(file->target_path,width-hash_width-20*s));
            if(ImGui::IsItemHovered())widgets::tooltip("%s\n%s",file->target_path.c_str(),file->managed_block_note.c_str());
            ImGui::SameLine(ImGui::GetStyle().WindowPadding.x+width-hash_width);
            text_color_str(palette().muted,hashes);
            if(ImGui::IsItemHovered())widgets::tooltip("SHA-256\n%s\n%s",file->before_sha256.c_str(),file->after_sha256.c_str());
        }
        ImGui::PushStyleColor(ImGuiCol_ChildBg,palette().canvas);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding,ImVec2(0.f,4.f*s));
        ImGui::BeginChild("##diff_lines",{0,std::max(60*s,ImGui::GetContentRegionAvail().y)},
                          ImGuiChildFlags_Borders|ImGuiChildFlags_AlwaysUseWindowPadding,ImGuiWindowFlags_HorizontalScrollbar);
        if(file&&!file->up_to_date&&!file->lines.empty())draw_diff_rows(file->lines);
        else {
            ImGui::Dummy({0,8*s});ImGui::Indent(14*s);
            text_color(palette().muted,file?u8"内容已经一致，不需要同步。":u8"生成预览后，这里会逐行显示将要写入的变更。");
            ImGui::Unindent(14*s);
        }
        ImGui::EndChild();ImGui::PopStyleVar();ImGui::PopStyleColor();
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
            wrapped_text(palette().ink, u8"导出的就是下面这份内容，请先检查一遍。");
            const std::string info = u8"已脱敏 " + std::to_string(export_preview.redacted_items) +
                                     u8" 处敏感信息，原始会话不会被修改。";
            wrapped_str(palette().sub, info);
            if (export_preview_buf.empty()) export_preview_buf.push_back('\0');
            ImGui::InputTextMultiline("##export_preview", export_preview_buf.data(),
                                      export_preview_buf.size(), ImVec2(-1, std::min(220*s,ImGui::GetIO().DisplaySize.y*.32f)),
                                      ImGuiInputTextFlags_ReadOnly);
            wrapped_str(palette().muted, u8"建议文件名：" + export_preview.suggested_filename);
        }
        if (!export_modal_notice.empty()) {
            wrapped_str(export_modal_notice_error ? palette().red : palette().green, export_modal_notice);
        }
        ImGui::Spacing();
        if (export_preview.ok) {
            if (secondary_button(u8"复制 Markdown",true,Icon::copy)) {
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
        wrapped_text(palette().ink, u8"将写入以下文件的受管区块：");
        if (!has_plan) {
            wrapped_text(palette().amber, u8"没有可写入的变更，请先生成预览。");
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
                     u8"写入前会备份全部文件。中途出错时按相反顺序逐个还原，但多个文件不会在同一瞬间一起切换。");
        wrapped_text(palette().muted, u8"只写入预览过的内容；文件若在预览后被改动，本次同步会被拒绝。");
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
        const char* modal_id = u8"回滚上次写入##restore_modal";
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
            wrapped_text(palette().amber, u8"预览已失效，请重新点击「回滚上次写入」。");
            ImGui::Spacing();
            if(modal_cancel())invalidate_restore_preview();
            ImGui::EndPopup();
            return;
        }
        wrapped_text(palette().ink, u8"确认后会写入以下变更，恢复到上次写入之前的内容：");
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
                     u8"文件若在那之后又被改动，回滚会被拒绝，不会覆盖你的修改。");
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
        wrapped_text(palette().sub, u8"目前只检查了目录是否存在。勾选并授权后，才会读取其中的会话。");
        if (secondary_button(u8"探测其他目录...",true,Icon::search)) {
            const auto picked = win::pick_folder(owner_hwnd, u8"选择自定义目录探测");
            if (picked.ok) {
                pending_scan=ScanRequest{ScanKind::custom_probe,picked.path_utf8};
                ImGui::CloseCurrentPopup();
            } else if (!picked.cancelled) probe_message = picked.message;
        }
        if (!probe_message.empty()) wrapped_str(palette().sub, probe_message);
        ImGui::SetNextWindowSizeConstraints({0,0},{1e9f,std::min(440*s,ImGui::GetIO().DisplaySize.y*.5f)});
        ImGui::BeginChild("##agent_candidates",{0,0},ImGuiChildFlags_AutoResizeY|ImGuiChildFlags_Borders);
        for(auto& candidate:agent_candidates) {
            ImGui::PushID(candidate.id.c_str());
            const bool available=candidate.existence==DiskExistence::exists;
            ImGui::BeginDisabled(!available);small_checkbox("##pick",&candidate.selected);ImGui::EndDisabled();
            ImGui::SameLine(0,10*s);ImGui::BeginGroup();
            text_color_str(available?palette().ink:palette().muted,candidate.name);
            ImGui::SameLine(0,10*s);
            {theme::FontScope small(theme::fonts.small);
             text_color(available?palette().green:palette().muted,available?u8"已找到":disk_existence_label(candidate.existence));
             ImGui::SameLine(0,10*s);text_color_str(palette().muted,candidate.adapter_kind);
             text_color_str(palette().sub,fit_path(candidate.path,ImGui::GetContentRegionAvail().x));
             if(ImGui::IsItemHovered())widgets::tooltip("%s",candidate.path.c_str());
             if(!candidate.diagnostic.empty())wrapped_str(palette().amber,candidate.diagnostic);}
            ImGui::EndGroup();ImGui::Separator();ImGui::PopID();
        }
        if(agent_candidates.empty())wrapped_text(palette().muted,u8"没有找到已知的 Agent 目录，可以手动选择一个目录。");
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
        bool auto_changed=small_checkbox("##auto_workspaces",&auto_workspaces);
        ImGui::SameLine(0,10*s);text_color(palette().ink,u8"扫描会话时自动授权涉及的本地项目目录（仅只读核验存在性，绝不写入）");
        if(ImGui::IsItemClicked()){auto_workspaces=!auto_workspaces;auto_changed=true;}
        if(auto_changed) {
            pending_scan=ScanRequest{ScanKind::workspace_auto};pending_scan->enable_auto=auto_workspaces;
            ImGui::CloseCurrentPopup();
        }
        {theme::FontScope small(theme::fonts.small);
         wrapped_text(palette().sub,u8"开启后，每次扫描或重扫会自动把对话中出现的本地工程目录加入只读核验区（自动跳过系统目录和已删除目录）。");}
        ImGui::Separator();
        const auto lower=[](std::string text){for(auto& c:text)if(c>='A'&&c<='Z')c=char(c+32);return text;};
        ImGui::SetNextItemWidth(std::min(320*s,ImGui::GetContentRegionAvail().x*.4f));
        ImGui::InputTextWithHint("##workspace_filter",u8"筛选目录，如 3DGS 或 Captures",workspace_filter,sizeof(workspace_filter));
        widgets::focus_ring(s);
        const auto filter=lower(workspace_filter);
        const auto matches=[&](const std::string& path){return filter.empty()||lower(path).find(filter)!=std::string::npos;};
        ImGui::SameLine();
        if(secondary_button(u8"全选推荐"))for(auto& item:suggestions)if(matches(item.path))item.checked=true;
        const auto button_center=[](){
            const auto a=ImGui::GetItemRectMin(),b=ImGui::GetItemRectMax();
            return ImVec2((a.x+b.x)*.5f,(a.y+b.y)*.5f);
        };
        select_all_at=button_center();
        if(ImGui::IsItemHovered())widgets::tooltip(u8"仅勾选当前筛选出的目录");
        ImGui::SameLine();
        if(secondary_button(u8"取消全选"))for(auto& item:suggestions)item.checked=false;
        clear_all_at=button_center();
        ImGui::SameLine();
        const auto selected=std::count_if(suggestions.begin(),suggestions.end(),[](const auto& item){return item.checked;});
        ImGui::AlignTextToFramePadding();
        text_color_str(selected?palette().blue:palette().muted,u8"已选 "+std::to_string(selected));
        const float body=ImGui::GetContentRegionAvail().y-ImGui::GetFrameHeightWithSpacing()-ImGui::GetStyle().ItemSpacing.y;
        const float granted=workspaces.empty()?std::min(body*.35f,84*s):body*.36f;
        ImGui::BeginChild("##recommendations",{0,std::max(64*s,body-granted)},true);
        section_title(u8"建议关联的目录");
        bool any=false;
        for(std::size_t i=0;i<suggestions.size();++i) {
            auto& choice=suggestions[i];if(!matches(choice.path))continue;
            any=true;ImGui::PushID(int(i));small_checkbox("##allow",&choice.checked);ImGui::SameLine(0,10*s);
            const std::string note=choice.frequency?u8"提到 "+std::to_string(choice.frequency)+u8" 次":std::string(u8"手动添加");
            float note_w;{theme::FontScope small(theme::fonts.small);note_w=ImGui::CalcTextSize(note.c_str()).x;}
            const float path_w=ImGui::GetContentRegionAvail().x-note_w-16*s,right=ImGui::GetCursorPosX()+path_w+16*s;
            text_color_str(palette().ink,fit_path(choice.path,path_w));
            if(ImGui::IsItemHovered())widgets::tooltip("%s",choice.path.c_str());
            if(ImGui::IsItemClicked())choice.checked=!choice.checked;
            ImGui::SameLine(right);
            {theme::FontScope small(theme::fonts.small);text_color_str(palette().muted,note);}
            ImGui::PopID();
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
        if(secondary_button(u8"手动选择目录...",true,Icon::folder_plus)) {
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
    std::string pending_discard,discard_id;
    void draw_discard_modal() {
        const char* modal=u8"放弃未保存的修改##discard_rule";
        if(!pending_discard.empty()) {
            discard_id=std::move(pending_discard);pending_discard.clear();
            ImGui::OpenPopup(modal);
        }
        if(!begin_modal(modal,520))return;
        wrapped_text(palette().sub,u8"将丢弃这份编辑稿，重新读取磁盘上的文件。");
        modal_cancel(u8"放弃修改");
        const bool confirmed=danger_button(u8"放弃修改");
#ifdef AGENTTRACE_PANEL_TESTS
        page.confirm_x=ImGui::GetItemRectMin().x+10;page.confirm_y=ImGui::GetItemRectMin().y+10;
#endif
        if(confirmed) {
            open_files.erase(discard_id);
            if(shown_file==discard_id)shown_file.clear();
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }
    void draw_modals() {
        draw_discard_modal();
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

    void shortcuts(bool busy) {
        if(busy||ImGui::IsPopupOpen("",ImGuiPopupFlags_AnyPopupId|ImGuiPopupFlags_AnyPopupLevel))return;
        if(ImGui::IsKeyChordPressed(ImGuiMod_Ctrl|ImGuiKey_F)){active_tab=0;focus_search=true;}
        if(ImGui::IsKeyPressed(ImGuiKey_F5,false))pending_scan=ScanRequest{ScanKind::rescan};
    }

    void draw_toast() {
        const double left=toast_until-ImGui::GetTime();
        if(toast.empty()||left<=0)return;
        const float s=ui_scale();const auto display=ImGui::GetIO().DisplaySize;
        const int alpha=static_cast<int>(255*std::min(1.0,left/.3));
        const auto text=fit_text(toast,std::min(640*s,display.x-80*s));
        const float w=ImGui::CalcTextSize(text.c_str()).x+52*s,h=42*s;
        const ImVec2 p{(display.x-w)*.5f,display.y-h-24*s};auto* draw=ImGui::GetForegroundDrawList();
        draw->AddRectFilled({p.x,p.y+3*s},{p.x+w,p.y+h+3*s},theme::rgb(0,alpha/6),10*s);
        draw->AddRectFilled(p,{p.x+w,p.y+h},with_alpha(palette().elevated,alpha),10*s);
        draw->AddRect(p,{p.x+w,p.y+h},with_alpha(palette().border_strong,alpha),10*s,0,s);
        widgets::draw_icon(draw,Icon::check,{p.x+20*s,p.y+h*.5f},16*s,with_alpha(palette().green,alpha),2.6f);
        draw->AddText({p.x+36*s,p.y+(h-ImGui::GetFontSize())*.5f},with_alpha(palette().ink,alpha),text.c_str());
    }

    void draw() {
        if (backend == nullptr) {
            text_color(palette().sub, u8"未连接数据后端");
            return;
        }
        ensure_loaded();
        load_more_requested=false;
#ifdef AGENTTRACE_PANEL_TESTS
        page.rendered_rows=0;page.item75_x=page.item75_y=page.grant_x=page.grant_y=0;
#endif
        if(auto completed=scan.poll())finish_scan(std::move(*completed));
        const bool busy=scan.active();
        ImGui::BeginDisabled(busy);
        draw_top_bar();
        ImGui::EndDisabled();
        shortcuts(busy);
        if(busy||toolbar_notice.visible()) {
            const auto window=ImGui::GetWindowPos();const float s=ui_scale();
            ImGui::SetCursorScreenPos({window.x+16*s,window.y+66*s});
            if(busy)draw_scan_banner();else draw_error_banner();
            ImGui::SetCursorScreenPos({window.x,window.y+std::floor((74+CompactNotice::height)*s)});
        }
        ImGui::BeginDisabled(busy);
        if (active_tab == 0) draw_trace_tab();
        else draw_rulesync_tab();
        ImGui::EndDisabled();
        if(!busy)draw_modals();
        if(!pending_turn.empty()){const auto id=std::move(pending_turn);pending_turn.clear();select_turn(id,true);}
        draw_toast();
        if(load_more_requested&&!pending_scan)append_results();
        // Transfer exclusive backend access only after all widgets have finished
        // reading this frame. Captures contain owned strings, never ImGui buffers.
        if(pending_scan && !busy) {
            auto request=std::move(*pending_scan);pending_scan.reset();
            auto filters=capture_filters();
            if(workspace_refresh(request.kind)) {
                request.loaded_count=loaded_count();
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
#ifdef AGENTTRACE_PANEL_TESTS
GuiPanels::PageState GuiPanels::page_state() const {
    auto page=impl_->page;page.offset=impl_->search_offset;page.total=impl_->results.total_count;
    page.loaded=impl_->loaded_count();page.has_more=impl_->results.has_more;
    if(impl_->search_view==2)for(const auto& row:impl_->results.files)page.keys.push_back(row.file_key);
    else if(impl_->search_view==1)for(const auto& row:impl_->results.keyword_hits)page.keys.push_back(row.turn_id);
    else for(const auto& row:impl_->results.sessions)page.keys.push_back(row.id);
    page.selected_session=impl_->selected_session_id;page.selected_turn=impl_->selected_turn_id;
    if(!impl_->results.sessions.empty())page.first_session=impl_->results.sessions.front().id;
    if(!impl_->results.keyword_hits.empty())page.first_hit=impl_->results.keyword_hits.front().turn_id;
    if(impl_->results.files.size()>74)page.item75=impl_->results.files[74].file_key;
    if(impl_->has_file)page.tag=impl_->file_evidence.tag;
    if(!impl_->results.files.empty())page.first=impl_->results.files.front().file_key;
    if(impl_->has_file){page.selected=impl_->selected_file_key;page.events=impl_->file_evidence.timeline.size();}
    return page;
}
#endif
bool GuiPanels::scanning() const noexcept {return impl_->scan.active();}
bool GuiPanels::has_unsaved_changes() const {return impl_->has_unsaved_changes();}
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
    impl_->toast.clear();
    impl_->toolbar_notice.clear();
    impl_->request_details = false;
    impl_->snippet_drafts.clear();
    impl_->open_files.clear();
    impl_->shown_file.clear();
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

// Hidden demo only: opens one screen so every view can be rendered and reviewed.
bool GuiPanels::show_demo_view(std::string_view name) {
    auto& ui=*impl_;
    ui.ensure_loaded();
    const auto search=[&](int view,const char* query) {
        ui.search_view=view;ui.search_query=query;ui.refresh_results();
    };
    if(name=="sessions"){search(0,"");return true;}
    if(name=="synthetic-hits"){search(1,"synthetic");return true;}
    if(name=="dpi")return true;
    if(name=="empty"){search(0,"zzz-no-match");return true;}
    if(name=="hits"){search(1,"SQLite");return true;}
    if(name=="files"){search(2,"");return true;}
    if(name=="projects"){ui.grouping=1;return true;}
    if(name=="evidence") {
        search(2,"main.cpp");if(ui.results.files.empty())return false;
        const auto& row=ui.results.files.front();
        if(!row.sample_turn_id.empty())ui.select_turn(row.sample_turn_id,true);
        ui.select_file(row.file_key,row.sample_turn_id);return ui.has_file;
    }
    if(name=="rules"){ui.active_tab=1;ui.rule_view=1;return true;}
    if(name=="edit"){ui.active_tab=1;return ui.current_file()!=nullptr;}
    if(name=="edited") {
        ui.active_tab=1;auto* open=ui.current_file();if(!open)return false;
        open->text+=u8"- 新增一条规则，见 `docs/USER_GUIDE.md`。\n";open->dirty=true;return true;
    }
    if(name=="rulemenu"){ui.active_tab=1;ui.request_rule_menu=true;return true;}
    if(name=="sync"){ui.active_tab=1;ui.request_sync_confirm=true;return ui.has_sync_preview;}
    if(name=="export"){ui.open_export_modal();return ui.export_preview.ok;}
    if(name=="probe"){ui.agent_candidates=ui.backend->probe_agent_directories();ui.request_agent_probe=true;return true;}
    if(name=="notice"){ui.notify_toolbar(false,u8"扫描完成：已收录 2 · 失败 1");return true;}
    return false;
}

void GuiPanels::draw(void* owner_hwnd) {
    if (!impl_) return;
    impl_->owner_hwnd = owner_hwnd;
    impl_->draw();
}

} // namespace agenttrace::gui
