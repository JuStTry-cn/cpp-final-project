#pragma once
// Plain text editor with line numbers and Markdown colors. ImGui handles typing,
// selection, clipboard and undo; this file adds scrolling in both directions, the
// gutter and the colored text. No platform calls, so tests can drive it directly.
#include "gui_theme.hpp"
#include "gui_widgets.hpp"
#include <imgui.h>
#include <imgui_internal.h>

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstddef>
#include <cstring>
#include "gui_backend.hpp"
#include <string>
#include <string_view>
#include <vector>

namespace agenttrace::gui::widgets {

struct EditorState {
    int caret=0,anchor=0;      // Byte offsets; they differ while text is selected.
    bool markdown=true,active=false,limit_reached=false;
    std::string measured_text;
    // Measured once per change of text or font.
    std::vector<int> lines;    // Offset of the first byte of every line.
    std::vector<bool> code;    // Line belongs to a ``` block.
    float text_width=0,font_size=0;
    int line_of(int offset) const {
        return std::max(0,static_cast<int>(std::upper_bound(lines.begin(),lines.end(),offset)-lines.begin())-1);
    }
    std::string_view line(const std::string& text,int index) const {
        const auto at=static_cast<std::size_t>(index);
        const auto begin=static_cast<std::size_t>(lines[at]);
        const auto end=at+1<lines.size()?static_cast<std::size_t>(lines[at+1])-1:text.size();
        return std::string_view(text).substr(begin,end-begin);
    }
};

inline float text_advance(std::string_view text) {
    return text.empty()?0.f:ImGui::GetFont()->CalcTextSizeA(ImGui::GetFontSize(),FLT_MAX,0,text.data(),text.data()+text.size()).x;
}
inline bool code_fence(std::string_view line) {
    const auto at=line.find_first_not_of(" \t");
    return at!=std::string_view::npos&&(line.substr(at,3)=="```"||line.substr(at,3)=="~~~");
}
inline void measure_editor(EditorState& state,const std::string& text) {
    state.measured_text=text;
    state.lines.assign(1,0);
    for(std::size_t at=0;(at=text.find('\n',at))!=std::string::npos;)state.lines.push_back(static_cast<int>(++at));
    state.code.assign(state.lines.size(),false);
    state.text_width=0;state.font_size=ImGui::GetFontSize();
    bool inside=false;
    for(int i=0;i<static_cast<int>(state.lines.size());++i) {
        const auto line=state.line(text,i);
        const bool fence=state.markdown&&code_fence(line);
        state.code[static_cast<std::size_t>(i)]=inside||fence;
        if(fence)inside=!inside;
        state.text_width=std::max(state.text_width,text_advance(line));
    }
}

struct TextRun {std::string_view text;ImU32 color;};
// Splits one line into colored runs that together are exactly that line.
inline std::vector<TextRun> markdown_runs(std::string_view line,bool code) {
    const auto& p=theme::palette();
    if(code)return {{line,p.green}};
    const auto start=line.find_first_not_of(" \t");
    if(start==std::string_view::npos)return {{line,p.ink}};
    const auto rest=line.substr(start);
    const auto level=rest.find_first_not_of('#');
    if(rest[0]=='#'&&level<=6&&(rest[level]==' '||rest[level]=='\t'))return {{line,p.accent_ink}};
    if(rest.substr(0,4)=="<!--")return {{line,p.muted}};
    if(rest[0]=='>')return {{line,p.sub}};
    std::vector<TextRun> runs;
    std::size_t marker=0; // Length of "- ", "* ", "+ " or "12. ".
    if((rest[0]=='-'||rest[0]=='*'||rest[0]=='+')&&rest.size()>1&&rest[1]==' ')marker=1;
    else {
        const auto digits=rest.find_first_not_of("0123456789");
        if(digits!=std::string_view::npos&&digits>0&&digits<4&&rest[digits]=='.'&&digits+1<rest.size()&&rest[digits+1]==' ')marker=digits+1;
    }
    std::size_t at=0;
    if(marker){at=start+marker;runs.push_back({line.substr(0,at),p.amber});}
    while(at<line.size()) {
        const auto open=line.find('`',at);
        const auto close=open==std::string_view::npos?open:line.find('`',open+1);
        if(close==std::string_view::npos){runs.push_back({line.substr(at),p.ink});break;}
        if(open>at)runs.push_back({line.substr(at,open-at),p.ink});
        runs.push_back({line.substr(open,close+1-open),p.green});at=close+1;
    }
    return runs;
}

struct EditorCall {std::string* text;EditorState* state;int page_rows;};
inline int editor_callback(ImGuiInputTextCallbackData* data) {
    auto& call=*static_cast<EditorCall*>(data->UserData);
    if(data->EventFlag==ImGuiInputTextFlags_CallbackResize) {
        call.text->resize(static_cast<std::size_t>(data->BufTextLen));data->Buf=call.text->data();
        return 0;
    }
    auto& state=*call.state;
    // Refuse an oversized edit as a whole. Clipping a paste at an arbitrary
    // byte could split a UTF-8 character or silently destroy selected content.
    if(static_cast<std::size_t>(data->BufTextLen)>max_rule_file_bytes&&
       call.text->size()<=max_rule_file_bytes) {
        std::memcpy(data->Buf,call.text->c_str(),call.text->size()+1);
        data->BufTextLen=static_cast<int>(call.text->size());data->BufDirty=true;
        data->CursorPos=data->SelectionEnd=state.caret;data->SelectionStart=state.anchor;
        state.limit_reached=true;
        return 0;
    }
    // The input is as tall as its text, so its own idea of a page is the whole file.
    const int page=(ImGui::IsKeyPressed(ImGuiKey_PageDown)?1:0)-(ImGui::IsKeyPressed(ImGuiKey_PageUp)?1:0);
    // Key events and an edit can share one frame. Old offsets are valid only
    // for the exact buffer that the line table describes.
    if(page!=0&&!state.lines.empty()&&std::string_view(data->Buf,static_cast<std::size_t>(data->BufTextLen))==state.measured_text) {
        const std::string_view text(data->Buf,static_cast<std::size_t>(data->BufTextLen));
        const int from=state.line_of(state.caret),last=static_cast<int>(state.lines.size())-1;
        const int to=std::clamp(from+page*call.page_rows,0,last);
        const auto offset=[&](int line){return static_cast<std::size_t>(state.lines[static_cast<std::size_t>(line)]);};
        const float x=text_advance(text.substr(offset(from),static_cast<std::size_t>(state.caret)-offset(from)));
        const auto end=to<last?offset(to+1)-1:text.size();
        const auto line=text.substr(offset(to),end-offset(to));
        const char* stop=line.data();
        if(!line.empty())ImGui::GetFont()->CalcTextSizeA(ImGui::GetFontSize(),x+1,0,line.data(),line.data()+line.size(),&stop);
        data->CursorPos=static_cast<int>(offset(to))+static_cast<int>(stop-line.data());
        data->SelectionStart=ImGui::GetIO().KeyShift?state.anchor:data->CursorPos;
        data->SelectionEnd=data->CursorPos;
    }
    state.caret=data->CursorPos;
    state.anchor=data->SelectionStart==data->SelectionEnd?data->CursorPos:
        (data->SelectionStart==data->CursorPos?data->SelectionEnd:data->SelectionStart);
    return 0;
}

// Escape in a multi-line ImGui input throws away everything typed since it got the
// focus. Leaving the field first keeps the text. Call right before the input.
inline void keep_text_on_escape(const char* label) {
    if(ImGui::GetActiveID()==ImGui::GetID(label)&&ImGui::IsKeyPressed(ImGuiKey_Escape,false))ImGui::ClearActiveID();
}

// Returns true when the text changed. `text` must be valid UTF-8 with LF line endings.
inline bool text_editor(const char* id,std::string& text,bool read_only,ImVec2 size,EditorState& state,float scale) {
    const auto& p=theme::palette();
    theme::FontScope font(theme::fonts.mono);
    const float line_height=ImGui::GetFontSize();
    const bool replaced=!state.lines.empty()&&state.measured_text!=text;
    if(replaced){state.caret=state.anchor=0;state.limit_reached=false;}
    if(state.lines.empty()||replaced||state.font_size!=line_height)measure_editor(state,text);
    const auto a=ImGui::GetCursorScreenPos();const ImVec2 b{a.x+size.x,a.y+size.y};
    auto* frame=ImGui::GetWindowDrawList();
    const float rounding=ImGui::GetStyle().FrameRounding;
    frame->AddRectFilled(a,b,styled(read_only?p.canvas:p.control),rounding);

    const auto digits=std::to_string(std::max<std::size_t>(100,state.lines.size())).size();
    const float gutter=text_advance("0")*static_cast<float>(digits)+22*scale,edge=std::ceil(scale);
    const ImVec2 pad{8*scale,8*scale},view_size{std::max(1.f,size.x-gutter-2*edge),std::max(1.f,size.y-2*edge)};
    ImGui::PushID(id);
    ImGui::SetCursorScreenPos({a.x+gutter+edge,a.y+edge});
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding,{0,0});
    ImGui::PushStyleColor(ImGuiCol_ChildBg,IM_COL32_BLACK_TRANS);
    ImGui::BeginChild("##view",view_size,ImGuiChildFlags_None,ImGuiWindowFlags_HorizontalScrollbar);
    auto* window=ImGui::GetCurrentWindow();
    const auto inner=window->InnerRect;
    // One spare line: text can be scrolled clear of the lower edge.
    const ImVec2 content{std::max(inner.GetWidth(),state.text_width+2*pad.x+line_height),
                         std::max(inner.GetHeight(),line_height*static_cast<float>(state.lines.size()+1)+2*pad.y)};
    const auto origin=ImGui::GetCursorScreenPos();
    const auto line_top=[&](int line){return origin.y+pad.y+line_height*static_cast<float>(line);};

    const int old_caret=state.caret;
    EditorCall call{&text,&state,std::max(1,static_cast<int>(inner.GetHeight()/line_height)-2)};
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding,pad);
    ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize,0.f);
    for(const auto slot:{ImGuiCol_Text,ImGuiCol_FrameBg,ImGuiCol_NavCursor})ImGui::PushStyleColor(slot,IM_COL32_BLACK_TRANS);
    keep_text_on_escape("##text");
    if(replaced&&ImGui::GetActiveID()==ImGui::GetID("##text"))
        if(auto* input=ImGui::GetInputTextState(ImGui::GetID("##text")))input->ReloadUserBufAndMoveToEnd();
    const bool changed=ImGui::InputTextMultiline("##text",text.data(),text.capacity()+1,content,
        ImGuiInputTextFlags_CallbackResize|ImGuiInputTextFlags_CallbackAlways|ImGuiInputTextFlags_AllowTabInput|
        ImGuiInputTextFlags_NoHorizontalScroll|(read_only?ImGuiInputTextFlags_ReadOnly:0),editor_callback,&call);
    ImGui::PopStyleColor(3);ImGui::PopStyleVar(2);
    const bool active=state.active=ImGui::IsItemActive();
    if(changed){state.limit_reached=false;measure_editor(state,text);}
    state.caret=std::clamp(state.caret,0,static_cast<int>(text.size()));

    // This list is painted below the input, whose own text and caret are transparent.
    auto* draw=window->DrawList;
    const int count=static_cast<int>(state.lines.size());
    const int first=std::clamp(static_cast<int>((inner.Min.y-origin.y-pad.y)/line_height),0,count-1);
    const int last=std::clamp(static_cast<int>((inner.Max.y-origin.y-pad.y)/line_height),0,count-1);
    const int caret_line=state.line_of(state.caret);
    const auto caret_begin=static_cast<std::size_t>(state.lines[static_cast<std::size_t>(caret_line)]);
    const float caret_x=text_advance(std::string_view(text).substr(caret_begin,static_cast<std::size_t>(state.caret)-caret_begin));
    if(active)draw->AddRectFilled({inner.Min.x,line_top(caret_line)},{inner.Max.x,line_top(caret_line+1)},styled(p.hover));
    for(int i=first;i<=last;++i) {
        auto line=state.line(text,i);float x=origin.x+pad.x;
        // ImDrawList reserves vertices for the entire string, even outside its
        // clip rectangle. Crop very long lines at measured codepoint boundaries.
        if(line.size()>4096) {
            const auto span=[&](float width) {
                const char* stop=line.data();
                const auto measured=ImGui::GetFont()->CalcTextSizeA(line_height,width,0,line.data(),line.data()+line.size(),&stop);
                const auto n=static_cast<std::size_t>(stop-line.data());
                return std::make_pair(n,measured.x);
            };
            if(x<inner.Min.x) {
                const auto skipped=span(inner.Min.x-x);
                line.remove_prefix(skipped.first);x+=skipped.second;
            }
            if(!line.empty())line=line.substr(0,span(std::max(1.f,inner.Max.x-x+2*line_height)).first);
        }
        const auto runs=state.markdown?markdown_runs(line,state.code[static_cast<std::size_t>(i)]):std::vector<TextRun>{{line,p.ink}};
        for(const auto& run:runs)if(!run.text.empty()) {
            draw->AddText({x,line_top(i)},styled(run.color),run.text.data(),run.text.data()+run.text.size());
            x+=text_advance(run.text);
        }
    }
    if(active&&!read_only) {
        const auto* input=ImGui::GetInputTextState(ImGui::GetItemID());
        const float x=std::floor(origin.x+pad.x+caret_x);
        if(!input||input->CursorAnim<=0||std::fmod(input->CursorAnim,1.2f)<=.8f)
            draw->AddLine({x,line_top(caret_line)},{x,line_top(caret_line+1)},styled(p.ink),std::max(1.f,1.5f*scale));
    }
    if(active&&state.caret!=old_caret) {
        const float x=pad.x+caret_x,y=pad.y+line_height*static_cast<float>(caret_line);
        const float left=window->Scroll.x,top=window->Scroll.y,width=inner.GetWidth(),height=inner.GetHeight();
        if(x-pad.x<left)ImGui::SetScrollX(std::max(0.f,x-width*.25f));
        else if(x+2*pad.x>left+width)ImGui::SetScrollX(x-width*.75f);
        if(y-pad.y<top)ImGui::SetScrollY(std::max(0.f,y-pad.y));
        else if(y+line_height+pad.y>top+height)ImGui::SetScrollY(y+line_height+pad.y-height);
    }
    const float view_bottom=inner.Max.y;
    ImGui::EndChild();ImGui::PopStyleColor();ImGui::PopStyleVar();ImGui::PopID();

    frame->PushClipRect({a.x,a.y+edge},{a.x+gutter,view_bottom},true);
    for(int i=first;i<=last;++i) {
        const auto number=std::to_string(i+1);
        frame->AddText({a.x+gutter-14*scale-text_advance(number),line_top(i)},styled(active&&i==caret_line?p.ink:p.muted),number.c_str());
    }
    frame->PopClipRect();
    frame->AddLine({a.x+gutter-4*scale,a.y+edge},{a.x+gutter-4*scale,b.y-edge},styled(p.border),scale);
    frame->AddRect(a,b,styled(active?p.accent:p.control_border),rounding,0,scale);
    return changed;
}

} // namespace agenttrace::gui::widgets
