#pragma once

#include "gui_backend.hpp"

#include <memory>
#include <string_view>

namespace agenttrace::gui {

// Renders the full Chinese desktop workbench (top toolbar, two workspace tabs:
// session retrieval / artifact provenance and RuleSync rule management).
//
// The caller owns the ImGui window (Begin/End) and a backend instance that
// outlives this object. owner_hwnd is the real top-level window handle (HWND
// cast to void*), forwarded to native dialogs and clipboard operations.
// All rendering uses only IGuiBackend, so replacing MockGuiBackend with an
// agenttrace_core adapter requires no panel changes.
class GuiPanels final {
public:
    explicit GuiPanels(IGuiBackend* backend);
    ~GuiPanels();

    GuiPanels(const GuiPanels&) = delete;
    GuiPanels& operator=(const GuiPanels&) = delete;

    // Rebind to another backend; cached view state is reset on the next draw().
    void set_backend(IGuiBackend* backend);

    // Draws the complete workspace into the current ImGui window.
    void draw(void* owner_hwnd = nullptr);
    bool prepare_diagnostic_smoke(int frame); // --smoke --demo only, before NewFrame()
    bool show_demo_view(std::string_view name); // --smoke --demo only, before the first draw()
#ifdef AGENTTRACE_PANEL_TESTS
    struct PageState {
        float row_x=0,row_y=0,more_x=0,more_y=0,top_x=0,top_y=0,grant_x=0,grant_y=0;
        float final_x=0,final_y=0,clear_x=0,clear_y=0;
        float discard_x=0,discard_y=0,confirm_x=0,confirm_y=0;
        std::size_t offset=0,total=0,events=0;
        std::string first,selected,selected_session,selected_turn,first_session,first_hit,item75;
        std::size_t loaded=0,rendered_rows=0,row_index=0;
        float scroll_y=0,scroll_max=0,list_x=0,list_y=0,item75_x=0,item75_y=0,tag_x=0,tag_y=0;
        bool has_more=false;
        ManualTag tag=ManualTag::none;
        std::vector<std::string> keys;
    };
    PageState page_state() const;
#endif
    bool scanning() const noexcept;
    bool has_unsaved_changes() const;
    bool stop_for_close();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// UTF-8 text containing every non-ASCII character used by the panels and the
// mock backend. Integrators should append this to the font atlas glyph builder
// (builder.AddText(ui_extra_glyphs())) so labels such as 溯源 / 徽章 / 脱敏
// are always covered in addition to common Chinese ranges.
const char* ui_extra_glyphs() noexcept;

} // namespace agenttrace::gui
