#include "agenttrace/core.hpp"
#include "agenttrace/paths.hpp"
#include "agenttrace/rules.hpp"
#include "real_backend.hpp"
#include "gui_panels.hpp"
#include <nlohmann/json.hpp>
#include <chrono>
#include <memory>
#include <windows.h>
#include <shellapi.h>
#include <shlobj.h>
#include <d3d11.h>
#include <wrl/client.h>
#include <imgui.h>
#include <imgui_impl_win32.h>
#include <imgui_impl_dx11.h>
#include <algorithm>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND, UINT, WPARAM, LPARAM);

namespace {
using Microsoft::WRL::ComPtr;
constexpr wchar_t window_class[] = L"AgentTraceDesktop";
constexpr ImU32 panel = IM_COL32(24, 36, 57, 255);

LRESULT CALLBACK window_proc(HWND hwnd, UINT message, WPARAM w, LPARAM l) {
    if (ImGui_ImplWin32_WndProcHandler(hwnd, message, w, l)) return 1;
    switch (message) {
    case WM_GETMINMAXINFO:
        reinterpret_cast<MINMAXINFO*>(l)->ptMinTrackSize = POINT{800, 520};
        return 0;
    case WM_CLOSE: PostQuitMessage(0); return 0;
    case WM_DPICHANGED: {
        const RECT& r = *reinterpret_cast<RECT*>(l);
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
    // The smoke window is hidden. Read only our own back buffer, not the desktop.
    // Require bright text pixels as well as the dark background, not just Present().
    bool has_content() const {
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
        unsigned bright = 0, dark = 0;
        for (UINT y = 0; y < desc.Height; ++y) {
            const auto* row = static_cast<const unsigned char*>(map.pData) + y * map.RowPitch;
            for (UINT x = 0; x < desc.Width; ++x) {
                const auto green = row[4 * x + 1];
                if (green > 180) ++bright;
                if (green < 60) ++dark;
            }
        }
        context->Unmap(staging.Get(), 0);
        return bright > 100 && dark > 100;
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
    std::vector<char> data;
    bool load(float scale) {
        auto& atlas = *ImGui::GetIO().Fonts;
        ImFontGlyphRangesBuilder builder;
        builder.AddRanges(atlas.GetGlyphRangesChineseSimplifiedCommon());
        builder.AddText(u8"离线只读本地工作台项目与来源全部会话对文件证据检索关键词输入轮次载入已启用未选择目录等待接入桌面插件导出命令行存储路径原始位置过程候选产物操作类型写成功失败仅读取仅提及安全自检通过内数据库欢迎使用不扫描任何个人记录版本复制准备就绪条视图将显示在这里暂无当前阶段功能测试中文显卡硬件软件渲染");
        builder.AddText(agenttrace::gui::ui_extra_glyphs());
        builder.AddText(agenttrace::gui::real_backend_glyphs());
        builder.BuildRanges(&ranges);
        wchar_t folder[MAX_PATH]{};
        if (FAILED(SHGetFolderPathW(nullptr, CSIDL_FONTS, nullptr, SHGFP_TYPE_CURRENT, folder))) return false;
        for (const auto* name : {L"msyh.ttc", L"simhei.ttf", L"simsun.ttc", L"Deng.ttf"}) {
            std::ifstream file(std::filesystem::path(folder) / name, std::ios::binary | std::ios::ate);
            const auto length = file.tellg();
            if (length <= 0 || length > 64 * 1024 * 1024) continue;
            data.resize(static_cast<size_t>(length));
            if (!file.seekg(0).read(data.data(), length)) continue;
            ImFontConfig cfg;
            cfg.FontDataOwnedByAtlas = false;
            cfg.FontNo = 0;
            cfg.OversampleH = cfg.OversampleV = 1;
            ImFont* font = atlas.AddFontFromMemoryTTF(data.data(), static_cast<int>(data.size()),
                                                      17 * scale, &cfg, ranges.Data);
            if (font && atlas.Build() && font->FindGlyphNoFallback(L'中') && font->FindGlyphNoFallback(L'文') &&
                font->FindGlyphNoFallback(L'源')) {
                bool complete = true;
                const auto text = agenttrace::to_utf16(std::string(agenttrace::gui::ui_extra_glyphs()) + agenttrace::gui::real_backend_glyphs());
                for (char16_t c : text) if (c > 32 && !font->FindGlyphNoFallback(static_cast<ImWchar>(c))) complete = false;
                if (complete) return true;
            }
            atlas.Clear();
        }
        return false;
    }
};

void workspace(agenttrace::gui::GuiPanels& panels, HWND window) {
    const auto& io = ImGui::GetIO();
    ImGui::SetNextWindowPos({0, 0}); ImGui::SetNextWindowSize(io.DisplaySize);
    ImGui::Begin("AgentTrace", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove);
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
int run(HWND window, bool smoke, bool force_warp, bool demo, const std::filesystem::path& state) {
    std::unique_ptr<agenttrace::gui::IGuiBackend> backend;
    if (demo) backend = std::make_unique<agenttrace::gui::MockGuiBackend>();
    else backend = std::make_unique<agenttrace::gui::RealGuiBackend>(state);
    agenttrace::gui::GuiPanels panels(backend.get());
    Graphics graphics;
    if (!graphics.create(window, force_warp)) return 10;
    Ui ui;
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    auto& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.LogFilename = nullptr;
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    const float scale = std::clamp(ImGui_ImplWin32_GetDpiScaleForHwnd(window), 1.f, 2.f);
    if (!ui.fonts.load(scale)) return 11;
    auto& style = ImGui::GetStyle();
    style.WindowPadding = {20, 18}; style.ItemSpacing = {12, 10}; style.FramePadding = {12, 9};
    style.ChildRounding = 9; style.FrameRounding = 6; style.ScaleAllSizes(scale);
    style.Colors[ImGuiCol_WindowBg] = ImGui::ColorConvertU32ToFloat4(IM_COL32(14, 23, 39, 255));
    style.Colors[ImGuiCol_ChildBg] = ImGui::ColorConvertU32ToFloat4(panel);
    style.Colors[ImGuiCol_Button] = ImGui::ColorConvertU32ToFloat4(IM_COL32(32, 93, 112, 255));
    ui.platform = ImGui_ImplWin32_Init(window);
    if (!ui.platform) return 12;
    ui.renderer = ImGui_ImplDX11_Init(graphics.device.Get(), graphics.context.Get());
    if (!ui.renderer || !ImGui_ImplDX11_CreateDeviceObjects() || !io.Fonts->TexID) return 13;
    if (!smoke) ShowWindow(window, SW_SHOWDEFAULT);
    for (;;) {
        MSG msg{};
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            if (msg.message == WM_QUIT) return smoke ? 14 : 0;
            TranslateMessage(&msg); DispatchMessageW(&msg);
        }
        if (IsIconic(window)) { WaitMessage(); continue; }
        RECT r{}; GetClientRect(window, &r);
        if (!graphics.resize(r.right, r.bottom)) return 15;
        ImGui_ImplDX11_NewFrame(); ImGui_ImplWin32_NewFrame(); ImGui::NewFrame();
        workspace(panels, window);
        ImGui::Render();
        auto* draw = ImGui::GetDrawData();
        if (!draw || draw->TotalVtxCount == 0) return 16;
        const float clear[]{.06f, .09f, .15f, 1};
        graphics.context->OMSetRenderTargets(1, graphics.view.GetAddressOf(), nullptr);
        graphics.context->ClearRenderTargetView(graphics.view.Get(), clear);
        ImGui_ImplDX11_RenderDrawData(draw);
        if (smoke && !graphics.has_content()) return 19;
        const HRESULT hr = graphics.swap->Present(1, 0);
        if (FAILED(hr) || FAILED(graphics.device->GetDeviceRemovedReason())) return 17;
        if (smoke) {
            if (const auto* real = dynamic_cast<agenttrace::gui::RealGuiBackend*>(backend.get())) {
                const nlohmann::json report = {{"backend", "real"}, {"warp", graphics.warp},
                    {"vertices", draw->TotalVtxCount}, {"all_ui_glyphs", true}, {"back_buffer_pixels", true},
                    {"width", graphics.width}, {"height", graphics.height}};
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
    bool smoke = false, warp = false, demo = false;
    std::filesystem::path state;
    for (int i = 1; i < argc; ++i) {
        if (std::wstring_view(argv[i]) == L"--smoke") smoke = true;
        else if (std::wstring_view(argv[i]) == L"--warp") warp = true;
        else if (std::wstring_view(argv[i]) == L"--demo") demo = true;
        else if (std::wstring_view(argv[i]) == L"--state-dir" && i + 1 < argc) state = argv[++i];
        else { LocalFree(argv); return 2; }
    }
    LocalFree(argv);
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
        CW_USEDEFAULT, CW_USEDEFAULT, std::min(int(1120 * scale), GetSystemMetrics(SM_CXSCREEN)),
        std::min(int(740 * scale), GetSystemMetrics(SM_CYSCREEN)), nullptr, nullptr, instance, nullptr);
    if (!window) return 4;
    int result = 18;
    std::string detail;
    try { result = run(window, smoke, warp, demo, state); }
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
