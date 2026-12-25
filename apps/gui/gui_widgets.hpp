#pragma once
// Vector icons and raised surfaces shared by every panel. Everything is drawn as
// geometry, so it stays sharp at any DPI and needs no icon font or image file.
#include "gui_theme.hpp"
#include <imgui.h>
#include <imgui_internal.h>

#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <initializer_list>

namespace agenttrace::gui::widgets {

enum class Icon {
    none,chevron_left,chevron_right,chevron_down,chevron_up,close,plus,check,search,copy,upload,download,
    refresh,sun,moon,folder,folder_plus,file,image,code,chat,user,box,open,trash,shield,back,undo
};

// Paths live on a 24x24 grid; `size` is the edge of that grid in pixels.
inline void draw_icon(ImDrawList* draw,Icon icon,ImVec2 center,float size,ImU32 color,float weight=1.75f) {
    if(icon==Icon::none)return;
    constexpr float deg=IM_PI/180.f;
    const float k=size/24.f,width=std::max(1.f,weight*k);
    const ImVec2 origin{center.x-size*.5f,center.y-size*.5f};
    const auto at=[&](float x,float y){return ImVec2(origin.x+x*k,origin.y+y*k);};
    const auto path=[&](std::initializer_list<ImVec2> points,bool closed=false) {
        for(const auto& p:points)draw->PathLineTo(at(p.x,p.y));
        draw->PathStroke(color,closed?ImDrawFlags_Closed:0,width);
    };
    const auto circle=[&](float x,float y,float r){draw->AddCircle(at(x,y),r*k,color,0,width);};
    const auto box=[&](float x0,float y0,float x1,float y1,float r){draw->AddRect(at(x0,y0),at(x1,y1),color,r*k,0,width);};
    const auto folder=[&]{path({{3,17.5f},{3,6},{4.5f,4.5f},{9,4.5f},{11.5f,7.5f},{19.5f,7.5f},{21,9},{21,17.5f},{19.5f,19},{4.5f,19}},true);};
    const auto tray=[&]{path({{4,15},{4,18.5f},{5.5f,20},{18.5f,20},{20,18.5f},{20,15}});};
    switch(icon) {
    case Icon::none:break;
    case Icon::chevron_left:path({{14.5f,5.5f},{8,12},{14.5f,18.5f}});break;
    case Icon::chevron_right:path({{9.5f,5.5f},{16,12},{9.5f,18.5f}});break;
    case Icon::chevron_down:path({{5.5f,9},{12,15.5f},{18.5f,9}});break;
    case Icon::chevron_up:path({{5.5f,15},{12,8.5f},{18.5f,15}});break;
    case Icon::close:path({{6,6},{18,18}});path({{18,6},{6,18}});break;
    case Icon::plus:path({{12,5},{12,19}});path({{5,12},{19,12}});break;
    case Icon::check:path({{4.5f,12.5f},{9.8f,17.8f},{19.5f,7}});break;
    case Icon::search:circle(10.5f,10.5f,6.8f);path({{15.5f,15.5f},{20.5f,20.5f}});break;
    case Icon::copy:box(9,9,20.5f,20.5f,2.5f);path({{5.5f,15},{3.5f,13.5f},{3.5f,5},{5,3.5f},{13.5f,3.5f},{15,5.5f}});break;
    case Icon::upload:tray();path({{12,15.5f},{12,4}});path({{7,9},{12,4},{17,9}});break;
    case Icon::download:tray();path({{12,4},{12,15}});path({{7,10},{12,15},{17,10}});break;
    case Icon::refresh:
        draw->PathArcTo(at(12,12),8.2f*k,15*deg,318*deg);
        draw->PathLineTo(at(20.5f,8.3f));draw->PathStroke(color,0,width);
        path({{20.5f,3.2f},{20.5f,8.3f},{15.4f,8.3f}});break;
    case Icon::sun:
        circle(12,12,4.2f);
        for(int i=0;i<8;++i) {
            const float x=std::cos(i*45*deg),y=std::sin(i*45*deg);
            path({{12+x*7.4f,12+y*7.4f},{12+x*9.8f,12+y*9.8f}});
        }
        break;
    case Icon::moon:
        draw->PathArcTo(at(12,12),8.6f*k,0,270*deg);
        draw->PathArcTo(at(16.3f,7.7f),6.08f*k,225*deg,45*deg);
        draw->PathStroke(color,ImDrawFlags_Closed,width);break;
    case Icon::folder:folder();break;
    case Icon::folder_plus:folder();path({{12,10.2f},{12,16.4f}});path({{8.9f,13.3f},{15.1f,13.3f}});break;
    case Icon::file:
        path({{5,19.5f},{5,4.5f},{6.5f,3},{14,3},{19,8},{19,19.5f},{17.5f,21},{6.5f,21}},true);
        path({{13.5f,3.5f},{13.5f,8.5f},{18.5f,8.5f}});
        path({{8.5f,13},{15.5f,13}});path({{8.5f,16.8f},{13.5f,16.8f}});break;
    case Icon::image:
        box(3,4,21,20,3);circle(8.5f,9.3f,1.7f);
        path({{4,18},{10,12.6f},{13,15.4f},{16,12.2f},{20.5f,16.5f}});break;
    case Icon::code:path({{8,6.5f},{2.5f,12},{8,17.5f}});path({{16,6.5f},{21.5f,12},{16,17.5f}});path({{13.7f,4.5f},{10.3f,19.5f}});break;
    case Icon::chat:
        path({{5,4},{19,4},{20.5f,5.5f},{20.5f,15},{19,16.5f},{9.5f,16.5f},{5,20.5f},{5,16.5f},{3.5f,15},{3.5f,5.5f}},true);
        path({{7.8f,8.6f},{16.2f,8.6f}});path({{7.8f,12.2f},{13,12.2f}});break;
    case Icon::user:
        circle(12,8,4.2f);
        draw->PathArcTo(at(12,21),8*k,188*deg,352*deg);draw->PathStroke(color,0,width);break;
    case Icon::box:
        path({{12,2.8f},{20.5f,7.4f},{20.5f,16.6f},{12,21.2f},{3.5f,16.6f},{3.5f,7.4f}},true);
        path({{4,7.7f},{12,12},{20,7.7f}});path({{12,12},{12,21}});break;
    case Icon::open:path({{6.5f,17.5f},{17,7}});path({{8,7},{17,7},{17,16}});break;
    case Icon::trash:
        path({{4,6.8f},{20,6.8f}});path({{6,7},{7,19.5f},{8.5f,21},{15.5f,21},{17,19.5f},{18,7}});
        path({{9,6.5f},{9.6f,3.5f},{14.4f,3.5f},{15,6.5f}});path({{10,11},{10,16.5f}});path({{14,11},{14,16.5f}});break;
    case Icon::shield:
        path({{12,2.8f},{19.5f,5.8f},{19.5f,12},{17.4f,16.8f},{12,21.2f},{6.6f,16.8f},{4.5f,12},{4.5f,5.8f}},true);
        path({{8.6f,12},{11.2f,14.6f},{15.6f,9.6f}});break;
    case Icon::back:path({{19.5f,12},{5,12}});path({{11,6},{5,12},{11,18}});break;
    case Icon::undo:
        path({{8.5f,4.5f},{3.8f,9.2f},{8.5f,13.9f}});
        draw->PathLineTo(at(3.8f,9.2f));draw->PathLineTo(at(14.8f,9.2f));
        draw->PathArcTo(at(14.8f,14.6f),5.4f*k,-90*deg,90*deg);
        draw->PathLineTo(at(9.5f,20));draw->PathStroke(color,0,width);break;
    }
}

inline ImU32 faded(ImU32 color,float amount) {
    const auto alpha=static_cast<ImU32>(static_cast<float>(color>>IM_COL32_A_SHIFT)*amount);
    return (color&~IM_COL32_A_MASK)|(alpha<<IM_COL32_A_SHIFT);
}
// Colors passed below are plain theme colors; the current style alpha (disabled
// widgets) is applied here, in one place.
inline ImU32 styled(ImU32 color){return ImGui::GetColorU32(color);}

inline void gradient_rect(ImDrawList* draw,ImVec2 a,ImVec2 b,float rounding,ImU32 top,ImU32 bottom,ImDrawFlags corners=0) {
    const int first=draw->VtxBuffer.Size;
    draw->AddRectFilled(a,b,top,rounding,corners);
    if(top!=bottom)ImGui::ShadeVertsLinearColorGradientKeepAlpha(draw,first,draw->VtxBuffer.Size,a,{a.x,b.y},top,bottom);
}
// A blur approximated by a few widening, nearly transparent layers.
inline void soft_shadow(ImDrawList* draw,ImVec2 a,ImVec2 b,float rounding,float scale,float strength=1.f,ImU32 tint=IM_COL32(15,23,42,255)) {
    const float alpha=(theme::light?.017f:.085f)*strength;
    for(int i=4;i>0;--i) {
        const float grow=static_cast<float>(i)*.9f*scale,drop=1.5f*scale;
        draw->AddRectFilled({a.x-grow,a.y-grow+drop},{b.x+grow,b.y+grow+drop},styled(faded(tint,alpha)),rounding+grow);
    }
}
struct Surface {ImU32 top,bottom,border;float shadow=1.f;bool shine=true;};
inline void raised(ImDrawList* draw,ImVec2 a,ImVec2 b,float rounding,float scale,const Surface& look) {
    if(look.shadow>0)soft_shadow(draw,a,b,rounding,scale,look.shadow);
    gradient_rect(draw,a,b,rounding,styled(look.top),styled(look.bottom));
    if(look.border>>IM_COL32_A_SHIFT)draw->AddRect(a,b,styled(look.border),rounding,0,scale);
    // The lit upper edge is what separates a surface from a flat box on dark or colored fills.
    if(look.shine) {
        const float y=a.y+1.5f*scale;
        draw->AddLine({a.x+rounding,y},{b.x-rounding,y},styled(IM_COL32(255,255,255,theme::light?70:20)),scale);
    }
}
inline Surface neutral_surface(bool hovered=false,bool held=false) {
    const auto& p=theme::palette();
    if(held)return {p.raise_bottom,p.raise_bottom,p.control_border_hover,0.f,false};
    return hovered?Surface{p.raise_hover_top,p.raise_hover_bottom,p.control_border_hover}:Surface{p.raise_top,p.raise_bottom,p.raise_border};
}

enum class Kind {neutral,primary,danger,ghost,selected};
struct ButtonLook {Surface surface;ImU32 ink,icon;};
inline ButtonLook button_look(Kind kind,bool hovered,bool held,ImU32 ink) {
    const auto& p=theme::palette();
    const bool lit=hovered||held;
    switch(kind) {
    case Kind::primary:
        return {{held?p.accent_active:hovered?p.accent_hover:p.accent_top,held?p.accent_active:p.accent_bottom,p.accent_bottom,held?0.f:1.6f,!held},p.on_accent,p.on_accent};
    case Kind::danger:
        return {{p.red_bg,lit?p.diff_del:p.red_bg,faded(p.red,lit?.55f:.3f),held?0.f:.7f,false},p.red,p.red};
    case Kind::ghost:
        return {{lit?p.hover:0,lit?p.hover:0,0,0.f,false},ink?ink:p.sub,lit?p.ink:p.sub};
    case Kind::selected:
        return {{p.selected,p.selected,p.selection_border,0.f,false},ink?ink:p.accent_ink,ink?ink:p.accent_ink};
    case Kind::neutral:break;
    }
    return {neutral_surface(hovered,held),ink?ink:p.control_ink,ink?ink:lit?p.accent_ink:p.sub};
}

struct ButtonOptions {
    Kind kind=Kind::neutral;
    Icon icon=Icon::none;
    bool enabled=true,trailing=false;
    ImU32 ink=0;            // 0 keeps the color of the kind.
    ImVec2 size{0,0};       // 0 sizes to content.
    ImDrawFlags corners=0;  // Which corners a ghost highlight rounds; 0 means all.
};
constexpr float icon_edge=16.f,icon_gap=6.f,button_rounding=8.f;

inline float button_width(const char* label,Icon icon,float padding,float scale) {
    const float text=ImGui::CalcTextSize(label,nullptr,true).x;
    return text+2*padding+(icon==Icon::none?0.f:icon_edge*scale+(text>0?icon_gap*scale:0.f));
}
// Same layout, focus and activation behavior as ImGui::Button, with our own paint.
inline bool button(const char* label,const ButtonOptions& options,float scale) {
    auto* window=ImGui::GetCurrentWindow();
    if(window->SkipItems)return false;
    const auto& style=ImGui::GetStyle();
    const auto id=window->GetID(label);
    const auto text=ImGui::CalcTextSize(label,nullptr,true);
    const float content=button_width(label,options.icon,0,scale);
    const ImVec2 size{options.size.x>0?options.size.x:content+2*style.FramePadding.x,
                      options.size.y>0?options.size.y:ImGui::GetFontSize()+2*style.FramePadding.y};
    const auto a=window->DC.CursorPos;const ImVec2 b{a.x+size.x,a.y+size.y};
    if(!options.enabled)ImGui::BeginDisabled(true);
    ImGui::ItemSize(size,style.FramePadding.y);
    bool pressed=false;
    if(ImGui::ItemAdd({a,b},id)) {
        bool hovered=false,held=false;
        pressed=ImGui::ButtonBehavior({a,b},id,&hovered,&held);
        const auto look=button_look(options.kind,hovered,held&&hovered,options.ink);
        auto surface=look.surface;if(!options.enabled)surface.shadow=0;
        auto* draw=window->DrawList;const float rounding=button_rounding*scale;
        if(options.kind==Kind::ghost)draw->AddRectFilled(a,b,styled(surface.top),rounding,options.corners);
        else raised(draw,a,b,rounding,scale,surface);
        ImGui::RenderNavCursor({a,b},id);
        const float mid=(a.y+b.y)*.5f,edge=icon_edge*scale;
        float x=a.x+(size.x-content)*.5f;
        if(options.icon!=Icon::none&&!options.trailing) {
            draw_icon(draw,options.icon,{x+edge*.5f,mid},edge,styled(look.icon));x+=edge+icon_gap*scale;
        }
        if(text.x>0)draw->AddText({x,a.y+(size.y-text.y)*.5f},styled(look.ink),label,ImGui::FindRenderedTextEnd(label));
        if(options.icon!=Icon::none&&options.trailing)
            draw_icon(draw,options.icon,{a.x+(size.x+content)*.5f-edge*.5f,mid},edge,styled(look.icon));
    }
    if(!options.enabled)ImGui::EndDisabled();
    return pressed&&options.enabled;
}

inline bool checkbox(const char* id_text,bool* value,float edge,float scale) {
    auto* window=ImGui::GetCurrentWindow();
    if(window->SkipItems)return false;
    const auto id=window->GetID(id_text);
    const auto a=window->DC.CursorPos;const ImVec2 b{a.x+edge,a.y+edge};
    ImGui::ItemSize({edge,edge},(edge-ImGui::GetFontSize())*.5f);
    if(!ImGui::ItemAdd({a,b},id))return false;
    bool hovered=false,held=false;
    const bool pressed=ImGui::ButtonBehavior({a,b},id,&hovered,&held);
    if(pressed){*value=!*value;ImGui::MarkItemEdited(id);}
    // The box is slightly smaller than its hit area, so rows stay easy to click.
    const float inset=std::floor(1.5f*scale);const ImVec2 p{a.x+inset,a.y+inset},q{b.x-inset,b.y-inset};
    auto look=*value?button_look(Kind::primary,hovered,false,0).surface:neutral_surface(hovered,held);
    look.shadow*=.5f;look.shine=false;
    raised(window->DrawList,p,q,5*scale,scale,look);
    ImGui::RenderNavCursor({a,b},id);
    if(*value)draw_icon(window->DrawList,Icon::check,{(p.x+q.x)*.5f,(p.y+q.y)*.5f},(q.x-p.x)*.78f,styled(theme::palette().on_accent),3.2f);
    return pressed;
}

// Previous / next as one control with a divider. Returns -1, 0 or 1.
inline float step_pair_width(const char* prev,const char* next,float padding,float scale) {
    return button_width(prev,Icon::chevron_left,padding,scale)+button_width(next,Icon::chevron_right,padding,scale);
}
inline int step_pair(const char* prev,const char* next,bool can_prev,bool can_next,float scale) {
    const auto& style=ImGui::GetStyle();const float padding=style.FramePadding.x;
    const float left=button_width(prev,Icon::chevron_left,padding,scale),total=step_pair_width(prev,next,padding,scale);
    const float height=ImGui::GetFontSize()+2*style.FramePadding.y;
    const auto a=ImGui::GetCursorScreenPos();auto* draw=ImGui::GetWindowDrawList();
    raised(draw,a,{a.x+total,a.y+height},button_rounding*scale,scale,neutral_surface());
    ButtonOptions options;options.kind=Kind::ghost;options.ink=theme::palette().control_ink;
    int step=0;
    options.icon=Icon::chevron_left;options.enabled=can_prev;options.corners=ImDrawFlags_RoundCornersLeft;
    if(button(prev,options,scale))step=-1;
    ImGui::SameLine(0,0);
    options.icon=Icon::chevron_right;options.enabled=can_next;options.trailing=true;options.corners=ImDrawFlags_RoundCornersRight;
    if(button(next,options,scale))step=1;
    draw->AddRect(a,{a.x+total,a.y+height},styled(theme::palette().raise_border),button_rounding*scale,0,scale);
    draw->AddLine({a.x+left,a.y+8*scale},{a.x+left,a.y+height-8*scale},styled(theme::palette().raise_border),scale);
    return step;
}

// Whole pixels only: ImGui floors auto-sized popups, and a fractional padding
// would leave the content a hair too tall and bring up a scrollbar.
inline float popup_padding(float scale){return std::round(6*scale);}
// ImGui gives tooltips the main window's square corners; ours match the drop-downs.
inline void tooltip(const char* format,...) IM_FMTARGS(1);
inline void tooltip(const char* format,...) {
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding,ImGui::GetStyle().PopupRounding);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding,{std::round(12*theme::scale),std::round(9*theme::scale)});
    va_list args;va_start(args,format);ImGui::SetTooltipV(format,args);va_end(args);
    ImGui::PopStyleVar(2);
}
// Places the next popup under the last item, growing toward the middle of the window.
inline void popup_below_item(float scale) {
    const auto a=ImGui::GetItemRectMin(),b=ImGui::GetItemRectMax();
    const float room=ImGui::GetIO().DisplaySize.x*.5f;
    const bool right=(a.x+b.x)*.5f>room;
    ImGui::SetNextWindowPos({right?b.x:a.x,b.y+6*scale},ImGuiCond_Appearing,{right?1.f:0.f,0.f});
}

// Drop-down field. Pair with ImGui::EndCombo() when it returns true.
inline bool begin_select(const char* id,const char* preview,float width,float scale) {
    const auto a=ImGui::GetCursorScreenPos();const ImVec2 b{a.x+width,a.y+ImGui::GetFrameHeight()};
    const auto& p=theme::palette();auto* draw=ImGui::GetWindowDrawList();
    const bool hovered=ImGui::IsWindowHovered()&&ImGui::IsMouseHoveringRect(a,b);
    raised(draw,a,b,button_rounding*scale,scale,neutral_surface(hovered));
    ImGui::SetNextItemWidth(width);
    for(const auto slot:{ImGuiCol_FrameBg,ImGuiCol_FrameBgHovered,ImGuiCol_FrameBgActive,ImGuiCol_Border})
        ImGui::PushStyleColor(slot,IM_COL32_BLACK_TRANS);
    // The popup must keep its own border, so only the field runs with these colors.
    const ImU32 border=p.border_strong;
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding,{popup_padding(scale),popup_padding(scale)});
    const bool open=ImGui::BeginCombo(id,preview,ImGuiComboFlags_HeightLarge|ImGuiComboFlags_NoArrowButton);
    ImGui::PopStyleVar();ImGui::PopStyleColor(4);
    if(open) {
        draw->AddRect(a,b,p.accent,button_rounding*scale,0,1.5f*scale);
        const auto pos=ImGui::GetWindowPos(),size=ImGui::GetWindowSize();
        auto* popup=ImGui::GetWindowDrawList();popup->PushClipRectFullScreen();
        popup->AddRect(pos,{pos.x+size.x,pos.y+size.y},border,ImGui::GetStyle().PopupRounding,0,scale);
        popup->PopClipRect();
    }
    draw_icon(draw,open?Icon::chevron_up:Icon::chevron_down,{b.x-19*scale,(a.y+b.y)*.5f},icon_edge*scale,styled(open||hovered?p.accent_ink:p.sub));
    return open;
}

// One rounded row inside a popup menu or drop-down; choosing it closes the popup unless `stay` is set.
inline bool menu_row(const char* label,Icon icon,bool selected,float scale,bool stay=false) {
    auto* window=ImGui::GetCurrentWindow();
    if(window->SkipItems)return false;
    const auto& p=theme::palette();const auto id=window->GetID(label);
    const float lead=icon==Icon::none?0.f:26*scale,tail=selected?28*scale:0.f;
    const auto text=ImGui::CalcTextSize(label,nullptr,true);
    const ImVec2 size{std::max(ImGui::GetContentRegionAvail().x,text.x+lead+tail+20*scale),text.y+15*scale};
    const auto a=window->DC.CursorPos;const ImVec2 b{a.x+size.x,a.y+size.y};
    ImGui::ItemSize(size);
    if(!ImGui::ItemAdd({a,b},id))return false;
    bool hovered=false,held=false;
    const bool pressed=ImGui::ButtonBehavior({a,b},id,&hovered,&held);
    if(hovered||selected)window->DrawList->AddRectFilled(a,b,styled(selected?p.selected:p.hover),7*scale);
    ImGui::RenderNavCursor({a,b},id);
    const float mid=(a.y+b.y)*.5f;
    draw_icon(window->DrawList,icon,{a.x+18*scale,mid},icon_edge*scale,styled(hovered?p.accent_ink:p.sub));
    window->DrawList->AddText({a.x+10*scale+lead,mid-text.y*.5f},styled(selected?p.accent_ink:p.ink),label,ImGui::FindRenderedTextEnd(label));
    if(selected)draw_icon(window->DrawList,Icon::check,{b.x-18*scale,mid},icon_edge*scale,styled(p.accent_ink),2.2f);
    if(pressed&&!stay)ImGui::CloseCurrentPopup();
    return pressed;
}

// A tinted tile behind an icon: gives file rows and cards a clear anchor.
inline void icon_tile(ImDrawList* draw,Icon icon,ImVec2 center,float edge,ImU32 color,float scale) {
    const float h=edge*.5f;const ImVec2 a{center.x-h,center.y-h},b{center.x+h,center.y+h};
    const float base=theme::light?.10f:.16f;
    gradient_rect(draw,a,b,edge*.27f,styled(faded(color,base)),styled(faded(color,base)));
    draw->AddRect(a,b,styled(faded(color,base*1.6f)),edge*.27f,0,scale);
    draw_icon(draw,icon,center,edge*.58f,styled(color));
}

// Call right after an input: an accent outline with a soft halo while it is focused.
inline void focus_ring(float scale) {
    if(!ImGui::IsItemActive())return;
    const auto a=ImGui::GetItemRectMin(),b=ImGui::GetItemRectMax();const auto& p=theme::palette();
    const float r=ImGui::GetStyle().FrameRounding,w=1.5f*scale;auto* draw=ImGui::GetWindowDrawList();
    draw->AddRect({a.x-w,a.y-w},{b.x+w,b.y+w},faded(p.accent,.22f),r+w,0,2*w);
    draw->AddRect(a,b,p.accent,r,0,scale);
}

} // namespace agenttrace::gui::widgets
