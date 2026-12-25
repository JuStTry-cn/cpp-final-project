#pragma once
#include <imgui.h>
#include <string_view>

namespace agenttrace::gui::theme {
constexpr ImU32 rgb(unsigned value, unsigned alpha=255) {
    return IM_COL32((value>>16)&255,(value>>8)&255,value&255,alpha);
}
struct Tokens {
    ImU32 canvas,sidebar,surface,elevated,hover,selected,border,border_strong,ink,sub,muted;
    ImU32 accent,accent_hover,accent_active,accent_soft,accent_ink,on_accent;
    ImU32 green_bg,green,red_bg,red,amber_bg,amber,blue_bg,blue,diff_add,diff_del;
    ImU32 control,control_hover,control_border,control_border_hover,control_ink;
    ImU32 segment_track,segment_active,card_border,card_shadow,header,selection_border;
    ImU32 raise_top,raise_bottom,raise_hover_top,raise_hover_bottom,raise_border,accent_top,accent_bottom;
};
inline const Tokens obsidian={
    rgb(0x0B0D12),rgb(0x11141C),rgb(0x171B24),rgb(0x202634),rgb(0x2B3242),rgb(0x1A273D),
    rgb(0x2C3445),rgb(0x3E4A61),rgb(0xF3F5F8),rgb(0xA6AFC0),rgb(0x8995AA),
    rgb(0x3B82F6),rgb(0x2563EB),rgb(0x1D4ED8),rgb(0x4F8CFF,36),rgb(0x7CB0FF),rgb(0xFFFFFF),
    rgb(0x132D23),rgb(0x4ADE80),rgb(0x31161C),rgb(0xFB7185),rgb(0x302512),rgb(0xFBBF24),
    rgb(0x15253D),rgb(0x60A5FA),rgb(0x22C55E,33),rgb(0xF43F5E,36),
    rgb(0x222733),rgb(0x2B3242),rgb(0x3A4254),rgb(0x3E4A61),rgb(0xF3F5F8),
    rgb(0x111722),rgb(0x263042),rgb(0x2C3445),rgb(0x000000,24),rgb(0x11141C),rgb(0x4F8CFF),
    rgb(0x293041),rgb(0x1F2531),rgb(0x333C50),rgb(0x283041),rgb(0x39435A),rgb(0x3F83F7),rgb(0x245FE0)};
inline const Tokens studio={
    rgb(0xEEF2F7),rgb(0xF8FAFC),rgb(0xFFFFFF),rgb(0xF1F5F9),rgb(0xE8EEF5),rgb(0xF0F6FF),
    rgb(0xDCE3EE),rgb(0xCBD5E1),rgb(0x101828),rgb(0x475467),rgb(0x64748B),
    rgb(0x2563EB),rgb(0x1D4ED8),rgb(0x1E40AF),rgb(0x2563EB,23),rgb(0x1D4ED8),rgb(0xFFFFFF),
    rgb(0xECFDF3),rgb(0x067647),rgb(0xFEF3F2),rgb(0xB42318),rgb(0xFFFAEB),rgb(0xB54708),
    rgb(0xEFF8FF),rgb(0x175CD3),rgb(0xE6FFEC),rgb(0xFFEBE9),
    rgb(0xFFFFFF),rgb(0xF1F5F9),rgb(0xCBD5E1),rgb(0x94A3B8),rgb(0x1E293B),
    rgb(0xE8EDF4),rgb(0xFFFFFF),rgb(0xD6DFEB),rgb(0x0F172A,15),rgb(0xFFFFFF),rgb(0x2563EB),
    rgb(0xFFFFFF),rgb(0xF5F8FC),rgb(0xFBFDFF),rgb(0xE9F0FA),rgb(0xD3DCE8),rgb(0x3370F0),rgb(0x1D55D6)};
struct FontStack {ImFont* body=nullptr;ImFont* bold=nullptr;ImFont* heading=nullptr;ImFont* small=nullptr;ImFont* mono=nullptr;};
inline FontStack fonts;
inline bool light=false;
inline float scale=1.f;
inline const Tokens& palette(){return light?studio:obsidian;}
struct FontScope {
    bool pushed;
    explicit FontScope(ImFont* font):pushed(font!=nullptr){if(pushed)ImGui::PushFont(font);}
    ~FontScope(){if(pushed)ImGui::PopFont();}
};
inline ImU32 pill_background(ImU32 foreground) {
    const auto& p=palette();
    if(foreground==p.green)return p.green_bg;
    if(foreground==p.red)return p.red_bg;
    if(foreground==p.amber)return p.amber_bg;
    if(foreground==p.blue)return p.blue_bg;
    if(foreground==p.accent_ink||foreground==p.accent)return p.selected;
    return p.elevated;
}
inline void apply(std::string_view mode,float dpi_scale) {
    light=mode=="light";scale=dpi_scale;
    ImGuiStyle fresh;auto& s=ImGui::GetStyle();s=fresh;
    s.WindowPadding={16,14};s.FramePadding={12,8};s.ItemSpacing={8,8};s.ItemInnerSpacing={6,4};
    s.FrameRounding=8;s.ChildRounding=9;s.PopupRounding=10;s.ScrollbarRounding=8;
    s.GrabRounding=6;s.TabRounding=7;s.ScrollbarSize=10;s.WindowRounding=0;
    s.WindowBorderSize=0;s.ChildBorderSize=0;s.PopupBorderSize=1;s.FrameBorderSize=1;
    s.CellPadding={10,8};s.IndentSpacing=16;
    const auto& p=palette();auto* c=s.Colors;
    // Initialize every slot, then explicitly map every color in this ImGui version.
    for(int i=0;i<ImGuiCol_COUNT;++i)c[i]=ImGui::ColorConvertU32ToFloat4(p.canvas);
    const auto set=[&](ImGuiCol index,ImU32 value){c[index]=ImGui::ColorConvertU32ToFloat4(value);};
    set(ImGuiCol_Text,p.ink);set(ImGuiCol_TextDisabled,p.muted);
    set(ImGuiCol_WindowBg,p.canvas);set(ImGuiCol_ChildBg,p.surface);set(ImGuiCol_PopupBg,p.surface);
    set(ImGuiCol_Border,p.control_border);set(ImGuiCol_BorderShadow,rgb(0,0));
    set(ImGuiCol_FrameBg,p.control);set(ImGuiCol_FrameBgHovered,p.control_hover);set(ImGuiCol_FrameBgActive,p.selected);
    set(ImGuiCol_TitleBg,p.sidebar);set(ImGuiCol_TitleBgActive,p.sidebar);set(ImGuiCol_TitleBgCollapsed,p.canvas);
    set(ImGuiCol_MenuBarBg,p.sidebar);set(ImGuiCol_ScrollbarBg,rgb(0,0));
    set(ImGuiCol_ScrollbarGrab,p.border_strong);set(ImGuiCol_ScrollbarGrabHovered,p.muted);set(ImGuiCol_ScrollbarGrabActive,p.sub);
    set(ImGuiCol_CheckMark,p.accent);set(ImGuiCol_SliderGrab,p.accent);set(ImGuiCol_SliderGrabActive,p.accent_active);
    set(ImGuiCol_Button,p.control);set(ImGuiCol_ButtonHovered,p.control_hover);set(ImGuiCol_ButtonActive,p.selected);
    set(ImGuiCol_Header,p.elevated);set(ImGuiCol_HeaderHovered,p.hover);set(ImGuiCol_HeaderActive,p.selected);
    set(ImGuiCol_Separator,p.border);set(ImGuiCol_SeparatorHovered,p.border_strong);set(ImGuiCol_SeparatorActive,p.accent);
    set(ImGuiCol_ResizeGrip,p.border);set(ImGuiCol_ResizeGripHovered,p.accent_hover);set(ImGuiCol_ResizeGripActive,p.accent);
    set(ImGuiCol_Tab,p.elevated);set(ImGuiCol_TabHovered,p.hover);set(ImGuiCol_TabSelected,p.selected);
    set(ImGuiCol_TabSelectedOverline,p.accent);set(ImGuiCol_TabDimmed,p.canvas);set(ImGuiCol_TabDimmedSelected,p.elevated);
    set(ImGuiCol_TabDimmedSelectedOverline,p.border_strong);
    set(ImGuiCol_PlotLines,p.blue);set(ImGuiCol_PlotLinesHovered,p.accent_hover);
    set(ImGuiCol_PlotHistogram,p.accent);set(ImGuiCol_PlotHistogramHovered,p.accent_hover);
    set(ImGuiCol_TableHeaderBg,p.elevated);set(ImGuiCol_TableBorderStrong,p.border);set(ImGuiCol_TableBorderLight,p.border);
    set(ImGuiCol_TableRowBg,p.surface);set(ImGuiCol_TableRowBgAlt,p.surface);
    set(ImGuiCol_TextLink,p.accent_ink);set(ImGuiCol_TextSelectedBg,p.accent_soft);set(ImGuiCol_DragDropTarget,p.accent);
    set(ImGuiCol_NavCursor,p.accent);set(ImGuiCol_NavWindowingHighlight,p.accent_ink);
    set(ImGuiCol_NavWindowingDimBg,rgb(0x101828,80));set(ImGuiCol_ModalWindowDimBg,rgb(0x000000,light?64:150));
    s.ScaleAllSizes(dpi_scale);
}
} // namespace agenttrace::gui::theme
