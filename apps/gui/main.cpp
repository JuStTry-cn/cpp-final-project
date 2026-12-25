#include "agenttrace/core.hpp"
#include "agenttrace/paths.hpp"
#include "agenttrace/rules.hpp"
#include "real_backend.hpp"
#include "gui_panels.hpp"
#include "gui_theme.hpp"
#include "agenttrace/store.hpp"
#include <nlohmann/json.hpp>
#include <chrono>
#include <memory>
#include <windows.h>
#include <shellapi.h>
#include <shlobj.h>
#include <d3d11.h>
#include <dwmapi.h>
#include <wrl/client.h>
#include <imgui.h>
#include <imgui_internal.h> // ErrorCallback: hidden checks fail on any unbalanced widget call.
#include <imgui_impl_win32.h>
#include <imgui_impl_dx11.h>
#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <map>
#include <string>
#include <vector>

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND, UINT, WPARAM, LPARAM);

namespace {
using Microsoft::WRL::ComPtr;
constexpr wchar_t window_class[] = L"AgentTraceDesktop";
namespace theme=agenttrace::gui::theme;
void titlebar_theme(HWND hwnd,bool light) {
    const BOOL dark=light?FALSE:TRUE;
    if(FAILED(DwmSetWindowAttribute(hwnd,20,&dark,sizeof(dark))))
        (void)DwmSetWindowAttribute(hwnd,19,&dark,sizeof(dark));
    const COLORREF caption=light?RGB(255,255,255):RGB(17,20,28);
    (void)DwmSetWindowAttribute(hwnd,35,&caption,sizeof(caption));
}

float pending_scale = 0; // Set by WM_DPICHANGED, consumed between frames by run().

LRESULT CALLBACK window_proc(HWND hwnd, UINT message, WPARAM w, LPARAM l) {
    if (ImGui_ImplWin32_WndProcHandler(hwnd, message, w, l)) return 1;
    switch (message) {
    case WM_GETMINMAXINFO: {
        // Three panes need this much room; scale it, but never beyond the screen.
        const float scale = ImGui_ImplWin32_GetDpiScaleForHwnd(hwnd);
        reinterpret_cast<MINMAXINFO*>(l)->ptMinTrackSize = POINT{
            std::min<LONG>(LONG(1080 * scale), GetSystemMetrics(SM_CXSCREEN) * 9 / 10),
            std::min<LONG>(LONG(640 * scale), GetSystemMetrics(SM_CYSCREEN) * 8 / 10)};
        return 0;
    }
    case WM_CLOSE: PostQuitMessage(0); return 0;
    case WM_DPICHANGED: {
        const RECT& r = *reinterpret_cast<RECT*>(l);
        pending_scale = std::clamp(float(LOWORD(w)) / 96.f, 1.f, 2.f);
        SetWindowPos(hwnd, nullptr, r.left, r.top, r.right - r.left, r.bottom - r.top,
                     SWP_NOZORDER | SWP_NOACTIVATE);
        return 0;
    }
    }
    return DefWindowProcW(hwnd, message, w, l);
}

struct Graphics {
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    ComPtr<IDXGISwapChain> swap;
    ComPtr<ID3D11RenderTargetView> view;
    UINT width = 0, height = 0;
    bool warp = false;

    bool create(HWND hwnd, bool force_warp) {
        DXGI_SWAP_CHAIN_DESC desc{};
        desc.BufferCount = 2;
        desc.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        desc.OutputWindow = hwnd;
        desc.SampleDesc.Count = 1;
        desc.Windowed = TRUE;
        for (auto driver : {D3D_DRIVER_TYPE_HARDWARE, D3D_DRIVER_TYPE_WARP}) {
            warp = driver == D3D_DRIVER_TYPE_WARP;
            if (!warp && force_warp) continue;
            if (SUCCEEDED(D3D11CreateDeviceAndSwapChain(nullptr, driver, nullptr, 0, nullptr, 0,
                    D3D11_SDK_VERSION, &desc, swap.ReleaseAndGetAddressOf(),
                    device.ReleaseAndGetAddressOf(), nullptr, context.ReleaseAndGetAddressOf()))) return true;
        }
        return false;
    }
    // Inspect only our own hidden back buffer with theme-relative contrast.
    bool has_content(const std::filesystem::path& dump = {}) const {
        ComPtr<ID3D11Texture2D> source, staging;
        if (FAILED(swap->GetBuffer(0, IID_PPV_ARGS(source.GetAddressOf())))) return false;
        D3D11_TEXTURE2D_DESC desc{};
        source->GetDesc(&desc);
        desc.BindFlags = 0;
        desc.MiscFlags = 0;
        desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        desc.Usage = D3D11_USAGE_STAGING;
        if (FAILED(device->CreateTexture2D(&desc, nullptr, staging.GetAddressOf()))) return false;
        context->CopyResource(staging.Get(), source.Get());
        D3D11_MAPPED_SUBRESOURCE map{};
        if (FAILED(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &map))) return false;
        struct Unmap { ID3D11DeviceContext* c; ID3D11Texture2D* t; ~Unmap(){c->Unmap(t,0);} } unmap{context.Get(),staging.Get()};
        const auto luminance=[](unsigned r,unsigned g,unsigned b){return (r*54+g*183+b*19)/256;};
        const auto canvas=theme::palette().canvas;
        const auto base=luminance(canvas&255,(canvas>>8)&255,(canvas>>16)&255);
        std::uint64_t contrasted=0,background=0;unsigned low=255,high=0;
        for (UINT y = 0; y < desc.Height; ++y) {
            const auto* row = static_cast<const unsigned char*>(map.pData) + y * map.RowPitch;
            for (UINT x = 0; x < desc.Width; ++x) {
                const auto value=luminance(row[4*x],row[4*x+1],row[4*x+2]);
                const auto distance=value>base?value-base:base-value;
                if(distance>60)++contrasted;
                if(distance<20)++background;
                low=std::min(low,value);high=std::max(high,value);
            }
        }
        if(contrasted<100||background<std::uint64_t(desc.Width)*desc.Height/20||high-low<80)return false;
        if(dump.empty())return true;
        HANDLE output=CreateFileW(dump.c_str(),GENERIC_WRITE,FILE_SHARE_READ,nullptr,CREATE_NEW,FILE_ATTRIBUTE_NORMAL|FILE_FLAG_OPEN_REPARSE_POINT,nullptr);
        if(output==INVALID_HANDLE_VALUE)throw std::runtime_error("BMP_TARGET_EXISTS_OR_UNAVAILABLE");
        struct Close {HANDLE h;~Close(){CloseHandle(h);}}close{output};
        const auto write=[&](const void* data,DWORD length){DWORD n=0;if(!WriteFile(output,data,length,&n,nullptr)||n!=length)throw std::runtime_error("BMP_WRITE_FAILED");};
        BITMAPFILEHEADER header{};BITMAPINFOHEADER info{};const auto row_bytes=desc.Width*4;
        info.biSize=sizeof(info);info.biWidth=static_cast<LONG>(desc.Width);info.biHeight=static_cast<LONG>(desc.Height);
        info.biPlanes=1;info.biBitCount=32;info.biCompression=BI_RGB;info.biSizeImage=row_bytes*desc.Height;
        header.bfType=0x4D42;header.bfOffBits=sizeof(header)+sizeof(info);header.bfSize=header.bfOffBits+info.biSizeImage;
        write(&header,sizeof(header));write(&info,sizeof(info));std::vector<unsigned char> bgra(row_bytes);
        for(UINT y=desc.Height;y>0;--y){
            const auto* row=static_cast<const unsigned char*>(map.pData)+(y-1)*map.RowPitch;
            for(UINT x=0;x<desc.Width;++x){bgra[4*x]=row[4*x+2];bgra[4*x+1]=row[4*x+1];bgra[4*x+2]=row[4*x];bgra[4*x+3]=255;}
            write(bgra.data(),row_bytes);
        }
        if(!FlushFileBuffers(output))throw std::runtime_error("BMP_FLUSH_FAILED");
        return true;
    }
    bool resize(UINT w, UINT h) {
        if (view && width == w && height == h) return true;
        context->OMSetRenderTargets(0, nullptr, nullptr);
        view.Reset();
        if (FAILED(swap->ResizeBuffers(0, w, h, DXGI_FORMAT_UNKNOWN, 0))) return false;
        ComPtr<ID3D11Texture2D> buffer;
        if (FAILED(swap->GetBuffer(0, IID_PPV_ARGS(buffer.GetAddressOf()))) ||
            FAILED(device->CreateRenderTargetView(buffer.Get(), nullptr, view.GetAddressOf()))) return false;
        width = w; height = h;
        return true;
    }
};

// Keep ranges and TTF bytes alive until ImGui destroys the font atlas.
struct Fonts {
    ImVector<ImWchar> ranges;
    std::map<std::wstring,std::vector<char>> files;
    std::filesystem::path folder;
    void* bytes(const wchar_t* name,int& length) {
        auto& data=files[name];
        if(data.empty()){
            std::ifstream input(folder/name,std::ios::binary|std::ios::ate);const auto size=input.tellg();
            if(size<=0||size>64*1024*1024)return nullptr;
            data.resize(static_cast<std::size_t>(size));
            if(!input.seekg(0).read(data.data(),size)){data.clear();return nullptr;}
        }
        length=static_cast<int>(data.size());return data.data();
    }
    ImFont* add(const wchar_t* name,float size,const ImWchar* glyphs,bool merge=false,float drop=0) {
        int length=0;void* data=bytes(name,length);if(!data)return nullptr;
        ImFontConfig config;config.FontDataOwnedByAtlas=false;config.FontNo=0;
        config.OversampleH=1;config.OversampleV=1;config.MergeMode=merge;config.GlyphOffset.y=drop;
        return ImGui::GetIO().Fonts->AddFontFromMemoryTTF(data,length,size,&config,glyphs);
    }
    bool load(float scale) {
        auto& atlas = *ImGui::GetIO().Fonts;
        // Pack five faces tightly, including on 200% DPI displays. Don't round
        // a large RGBA upload up to the next power-of-two height.
        atlas.TexDesiredWidth=scale>1.5f?8192:4096;
        atlas.Flags|=ImFontAtlasFlags_NoPowerOfTwoHeight;
        ImFontGlyphRangesBuilder builder;
        builder.AddRanges(atlas.GetGlyphRangesChineseSimplifiedCommon());
        // GB2312 levels 1+2 are contiguous in Windows CP936 except for five
        // unassigned cells at the end of row D7. Decode the 6,763 cells once.
        std::string encoded;
        for(int row=0xB0;row<=0xF7;++row)
            for(int cell=0xA1;cell<=(row==0xD7?0xF9:0xFE);++cell) {
                encoded+=static_cast<char>(row);encoded+=static_cast<char>(cell);
            }
        std::wstring hanzi(6763,0);
        if(MultiByteToWideChar(936,MB_ERR_INVALID_CHARS,encoded.data(),static_cast<int>(encoded.size()),
                               hanzi.data(),static_cast<int>(hanzi.size()))!=6763)return false;
        for(auto c:hanzi)builder.AddChar(static_cast<ImWchar>(c));
        builder.AddText(u8"离线只读本地工作台项目与来源全部会话对文件证据检索关键词输入轮次载入已启用未选择目录等待接入桌面插件导出命令行存储路径原始位置过程候选产物操作类型写成功失败仅读取仅提及安全自检通过内数据库欢迎使用不扫描任何个人记录版本复制准备就绪条视图将显示在这里暂无当前阶段功能测试中文显卡硬件软件渲染");
        builder.AddText(agenttrace::gui::ui_extra_glyphs());
        builder.AddText(agenttrace::gui::real_backend_glyphs());
        builder.AddText(u8"● · → USER ASSISTANT 深色主题 浅色主题");builder.BuildRanges(&ranges);
        wchar_t path[MAX_PATH]{};
        if(FAILED(SHGetFolderPathW(nullptr,CSIDL_FONTS,nullptr,SHGFP_TYPE_CURRENT,path)))return false;
        folder=path;const wchar_t* body=L"msyh.ttc";int length=0;if(!bytes(body,length))return false;
        const auto* heading=bytes(L"msyhbd.ttc",length)?L"msyhbd.ttc":body;
        // YaHei omits the two navigation triangles; merge only those symbols at each size.
        static const ImWchar arrows[]{0x25B6,0x25B6,0x25C0,0x25C0,0};
        const auto face=[&](const wchar_t* file,float size){
            auto* font=add(file,size*scale,ranges.Data);
            if(font)add(L"seguisym.ttf",size*scale,arrows,true);
            return font;
        };
        theme::fonts.body=face(body,17.5f);theme::fonts.bold=face(heading,17.5f);
        theme::fonts.heading=face(heading,22.f);
        theme::fonts.small=face(body,15.f);static const ImWchar ascii[]{0x20,0x7E,0};
        const float drop=std::round(2.5f*scale);
        theme::fonts.mono=add(L"consola.ttf",16.f*scale,ascii,false,drop);
        if(!theme::fonts.mono||!add(body,17.5f*scale,ranges.Data,true,drop)||!add(L"seguisym.ttf",16.f*scale,arrows,true,drop))return false;
        if(!theme::fonts.body||!theme::fonts.bold||!theme::fonts.heading||!theme::fonts.small||!atlas.Build())return false;
        // Taller lines for code and rule text. ImGui has no line spacing; the glyphs keep their size.
        theme::fonts.mono->FontSize=std::round(21.f*scale);
        if(atlas.TexWidth<=0||atlas.TexHeight<=0||atlas.TexWidth>8192||atlas.TexHeight>8192)return false;
        const auto text=agenttrace::to_utf16(std::string(agenttrace::gui::ui_extra_glyphs())+agenttrace::gui::real_backend_glyphs()+u8"● · → 浏览器◀▶");
        for(auto* font:{theme::fonts.body,theme::fonts.bold,theme::fonts.heading,theme::fonts.small,theme::fonts.mono}) {
            for(char16_t c:text)if(c>32&&!font->FindGlyphNoFallback(static_cast<ImWchar>(c)))return false;
            for(auto c:hanzi)if(!font->FindGlyphNoFallback(static_cast<ImWchar>(c)))return false;
        }
        ImGui::GetIO().FontDefault=theme::fonts.body;return true;
    }
};

void workspace(agenttrace::gui::GuiPanels& panels, HWND window) {
    const auto& io = ImGui::GetIO();
    ImGui::SetNextWindowPos({0, 0}); ImGui::SetNextWindowSize(io.DisplaySize);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {0, 0}); // Panes reach the window edges.
    ImGui::Begin("AgentTrace", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoScrollWithMouse);
    ImGui::PopStyleVar();
    panels.draw(window);
    ImGui::End();
}

struct Ui {
    Fonts fonts;
    bool platform = false, renderer = false;
    ~Ui() {
        if (renderer) ImGui_ImplDX11_Shutdown();
        if (platform) ImGui_ImplWin32_Shutdown();
        if (ImGui::GetCurrentContext()) ImGui::DestroyContext();
    }
};
int run(HWND window, bool smoke, bool force_warp, bool demo, bool diagnostics, bool compact, const std::filesystem::path& state,
        const std::string& initial_theme,const std::filesystem::path& dump,const std::string& view,
        const std::vector<ImVec2>& clicks) {
    std::unique_ptr<agenttrace::gui::IGuiBackend> backend;
    if (demo) backend = std::make_unique<agenttrace::gui::MockGuiBackend>();
    else backend = std::make_unique<agenttrace::gui::RealGuiBackend>(state);
    if(!initial_theme.empty())backend->set_theme_mode(initial_theme);
    if(!dump.empty()) {
        agenttrace::ProtectedRoots roots;
        if(const auto* real=dynamic_cast<agenttrace::gui::RealGuiBackend*>(backend.get()))
            roots=agenttrace::Store::inspect_protected_roots(real->state_directory()/"index.sqlite3");
        agenttrace::validate_export_path(dump,roots);
    }
    agenttrace::gui::GuiPanels panels(backend.get());
    const int settle=view.empty()?0:5+5*int(clicks.size()); // Popups and auto-sized children need a few frames.
    Graphics graphics;
    if (!graphics.create(window, force_warp)) return 10;
    Ui ui;
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    auto& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    int widget_errors = 0;
    if (smoke) {
        ImGui::GetCurrentContext()->ErrorCallbackUserData = &widget_errors;
        ImGui::GetCurrentContext()->ErrorCallback = [](ImGuiContext*, void* count, const char*) { ++*static_cast<int*>(count); };
    }
    io.LogFilename = nullptr;
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    float scale = std::clamp(ImGui_ImplWin32_GetDpiScaleForHwnd(window), 1.f, 2.f);
    const auto font_start=std::chrono::steady_clock::now();
    if (!ui.fonts.load(scale)) return 11;
    const auto font_ms=std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now()-font_start).count();
    auto applied_theme=backend->theme_mode();theme::apply(applied_theme,scale);titlebar_theme(window,theme::light);
    ui.platform = ImGui_ImplWin32_Init(window);
    if (!ui.platform) return 12;
    ui.renderer = ImGui_ImplDX11_Init(graphics.device.Get(), graphics.context.Get());
    if (!ui.renderer || !ImGui_ImplDX11_CreateDeviceObjects() || !io.Fonts->TexID) return 13;
    if (!smoke) ShowWindow(window, SW_SHOWDEFAULT);
    if(!view.empty()&&!panels.show_demo_view(view))return 21;
    if(view=="dpi") {RECT r{};GetWindowRect(window,&r);SendMessageW(window,WM_DPICHANGED,MAKEWPARAM(144,144),reinterpret_cast<LPARAM>(&r));}
    int smoke_frame=0;
    bool closing=false;
    for (;;) {
        MSG msg{};
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            if (msg.message == WM_QUIT) {
                if (!smoke && !closing && panels.has_unsaved_changes() &&
                    MessageBoxW(window, L"规则同步里有未保存的修改，关闭后会丢失。\n\n确定要关闭吗？", L"AgentTrace",
                                MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2) != IDYES) continue;
                if (!panels.scanning()) return smoke ? 14 : 0;
                closing=true;continue;
            }
            TranslateMessage(&msg); DispatchMessageW(&msg);
        }
        if (closing) {
            if (panels.stop_for_close()) return 0;
            MsgWaitForMultipleObjects(0, nullptr, FALSE, 16, QS_ALLINPUT);
            continue;
        }
        if (IsIconic(window)) { WaitMessage(); continue; }
        RECT r{}; GetClientRect(window, &r);
        if (!graphics.resize(r.right, r.bottom)) return 15;
        const auto current_theme=panels.scanning()?applied_theme:backend->theme_mode();
        if(current_theme!=applied_theme){applied_theme=current_theme;theme::apply(applied_theme,scale);titlebar_theme(window,theme::light);}
        if(pending_scale>0&&pending_scale!=scale) {
            // Moved to a display with another DPI: rebuild glyphs at the native size.
            scale=pending_scale;
            ImGui_ImplDX11_InvalidateDeviceObjects();
            io.Fonts->Clear();ui.fonts.ranges.clear();io.FontDefault=nullptr;theme::fonts={};
            if(!ui.fonts.load(scale))return 11;
            theme::apply(applied_theme,scale);
        }
        pending_scale=0;
        ImGui_ImplDX11_NewFrame(); ImGui_ImplWin32_NewFrame();
        if (diagnostics) {
            if (!panels.prepare_diagnostic_smoke(smoke_frame)) return 30+smoke_frame;
            if (smoke_frame==30) return 0;
        }
        if (smoke && !clicks.empty()) {
            // Scripted clicks for hidden demo checks; the OS pointer is never touched.
            io.ClearEventsQueue();
            const int step=smoke_frame-3,index=step/5;
            if(step>=0&&index<int(clicks.size())) {
                const auto at=clicks[std::size_t(index)];io.AddMousePosEvent(at.x,at.y);
                if(step%5==1||step%5==2)io.AddMouseButtonEvent(0,step%5==1);
            }
        }
        ImGui::NewFrame();
        workspace(panels, window);
        ImGui::Render();
        if (widget_errors) return 22;
        auto* draw = ImGui::GetDrawData();
        if (!draw || draw->TotalVtxCount == 0) return 16;
        const auto canvas=ImGui::ColorConvertU32ToFloat4(theme::palette().canvas);
        const float clear[]{canvas.x,canvas.y,canvas.z,1};
        graphics.context->OMSetRenderTargets(1, graphics.view.GetAddressOf(), nullptr);
        graphics.context->ClearRenderTargetView(graphics.view.Get(), clear);
        ImGui_ImplDX11_RenderDrawData(draw);
        if (smoke && !diagnostics && smoke_frame<settle) {graphics.swap->Present(1,0);++smoke_frame;continue;}
        if (smoke && (!diagnostics || smoke_frame==(compact?24:3)) && !graphics.has_content(dump)) return 19;
        const HRESULT hr = graphics.swap->Present(1, 0);
        if (FAILED(hr) || FAILED(graphics.device->GetDeviceRemovedReason())) return 17;
        if (diagnostics) { ++smoke_frame; continue; }
        if (smoke) {
            if (const auto* real = dynamic_cast<agenttrace::gui::RealGuiBackend*>(backend.get())) {
                const nlohmann::json report = {{"backend", "real"}, {"warp", graphics.warp},
                    {"vertices", draw->TotalVtxCount}, {"all_ui_glyphs", true}, {"back_buffer_pixels", true},
                    {"width", graphics.width}, {"height", graphics.height},{"theme",applied_theme},
                    {"gb2312_hanzi",6763},{"font_ms",font_ms},{"atlas_width",io.Fonts->TexWidth},{"atlas_height",io.Fonts->TexHeight},
                    {"font_stack",4},{"theme_colors",ImGuiCol_COUNT}};
                agenttrace::rules::save_state_document(real->state_directory(), "smoke.json", report.dump(2));
            }
            return 0;
        }
        MsgWaitForMultipleObjects(0, nullptr, FALSE, hr == DXGI_STATUS_OCCLUDED ? 200 : 30, QS_ALLINPUT);
    }
}
}

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int) {
    int argc = 0;
    auto argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (!argv) return 2;
    bool smoke = false, warp = false, demo = false, compact = false, diagnostics = false;
    std::filesystem::path state,dump;
    std::string initial_theme,view;
    std::vector<ImVec2> clicks;
    for (int i = 1; i < argc; ++i) {
        if (std::wstring_view(argv[i]) == L"--smoke") smoke = true;
        else if (std::wstring_view(argv[i]) == L"--smoke-diagnostics") diagnostics = true;
        else if (std::wstring_view(argv[i]) == L"--smoke-compact") compact = true;
        else if (std::wstring_view(argv[i]) == L"--warp") warp = true;
        else if (std::wstring_view(argv[i]) == L"--demo") demo = true;
        else if (std::wstring_view(argv[i]) == L"--state-dir" && i + 1 < argc) state = argv[++i];
        else if(std::wstring_view(argv[i])==L"--dump-bmp"&&i+1<argc)dump=argv[++i];
        else if(std::wstring_view(argv[i])==L"--click"&&i+1<argc) {
            float x=0,y=0;if(swscanf(argv[++i],L"%f,%f",&x,&y)!=2){LocalFree(argv);return 2;}
            clicks.push_back({x,y});
        }
        else if(std::wstring_view(argv[i])==L"--view"&&i+1<argc) {
            for(const wchar_t c:std::wstring_view(argv[++i]))view+=c<128?static_cast<char>(c):'?';
        }
        else if(std::wstring_view(argv[i])==L"--theme"&&i+1<argc) {
            const std::wstring_view mode=argv[++i];
            if(mode!=L"dark"&&mode!=L"light"){LocalFree(argv);return 2;}
            initial_theme=mode==L"light"?"light":"dark";
        }
        else { LocalFree(argv); return 2; }
    }
    LocalFree(argv);
    if(((!dump.empty()||compact)&&!smoke)||(diagnostics&&(!smoke||!demo))||
       (!view.empty()&&(!smoke||(!demo&&state.empty())||diagnostics))||(!clicks.empty()&&view.empty()))return 2;
    bool owned_smoke_state = false;
    if (smoke && !demo && state.empty()) {
        state = std::filesystem::temp_directory_path() / ("AgentTrace-GuiSmoke-" +
            std::to_string(GetCurrentProcessId()) + "-" +
            std::to_string(std::chrono::high_resolution_clock::now().time_since_epoch().count()));
        owned_smoke_state = true;
    }
    struct SmokeCleanup {
        std::filesystem::path path;
        bool owned;
        ~SmokeCleanup() {
            if (!owned) return;
            try {
                const auto parent = std::filesystem::absolute(std::filesystem::temp_directory_path()).lexically_normal();
                const auto target = std::filesystem::absolute(path).lexically_normal();
                if (target.parent_path() != parent || target.filename().u8string().rfind("AgentTrace-GuiSmoke-", 0) != 0) return;
                agenttrace::validate_no_links(target, true);
                std::error_code ec; std::filesystem::remove_all(target, ec);
            } catch (...) {}
        }
    } cleanup{state, owned_smoke_state};
    ImGui_ImplWin32_EnableDpiAwareness();
    WNDCLASSW wc{};
    wc.lpfnWndProc = window_proc; wc.hInstance = instance; wc.lpszClassName = window_class;
    wc.hIcon = LoadIconW(instance, MAKEINTRESOURCEW(1)); wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    if (!wc.hIcon || !RegisterClassW(&wc)) return 3;
    const auto scale = ImGui_ImplWin32_GetDpiScaleForMonitor(MonitorFromPoint({0, 0}, MONITOR_DEFAULTTOPRIMARY));
    HWND window = CreateWindowExW(0, window_class, L"AgentTrace", WS_OVERLAPPEDWINDOW,
        CW_USEDEFAULT, CW_USEDEFAULT, std::min(int(1760 * scale), GetSystemMetrics(SM_CXSCREEN)),
        std::min(int(1000 * scale), GetSystemMetrics(SM_CYSCREEN)-40), nullptr, nullptr, instance, nullptr);
    if (!window) return 4;
    if(compact) {
        RECT client{},outer{};GetClientRect(window,&client);GetWindowRect(window,&outer);
        SetWindowPos(window,nullptr,0,0,1280+outer.right-outer.left-client.right,800+outer.bottom-outer.top-client.bottom,
                     SWP_NOMOVE|SWP_NOZORDER|SWP_NOACTIVATE);
    }
    int result = 18;
    std::string detail;
    try { result = run(window, smoke, warp, demo, diagnostics, compact, state,initial_theme,dump,view,clicks); }
    catch (const std::exception& e) { result = 20; detail = e.what(); }
    catch (...) { result = 20; }
    DestroyWindow(window);
    UnregisterClassW(window_class, instance);
    if (result && !smoke) MessageBoxW(nullptr, result == 11 ? L"Please install a Chinese font (Microsoft YaHei or SimSun)." :
        L"Cannot initialize the desktop. Try --warp or a new --state-dir.", L"AgentTrace", MB_ICONERROR);
    if (result == 20 && !smoke && !detail.empty()) {
        const auto message = agenttrace::to_utf16(detail);
        MessageBoxW(nullptr, std::wstring(message.begin(), message.end()).c_str(), L"AgentTrace backend", MB_ICONERROR);
    }
    return result;
}
