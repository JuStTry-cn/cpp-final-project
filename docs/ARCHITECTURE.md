# AgentTrace 0.1.0 · Phase 0 历史基线

> 以下记录保留最初骨架的边界，不代表当前集成版。当前实现与验收见 [README](../README.md) 和 [Wave 2 集成报告](WAVE2_INTEGRATION.md)。

本阶段交付的是**可安装的工程骨架**。三栏界面用于验证中文/输入、复制版本和内存库自检；搜索栏不关联真实数据。程序不自动查找会话，不修改规则，不需要网络或额外 C++ 运行库。

## 目标和边界

- `agenttrace_core`：C++17 静态库。`src/domain` 提供版本、PicoSHA2 封装和自检，`src/index` 管理 RAII SQLite 内存连接、预编译单条语句与绑定值（禁用扩展加载）。`src/paths` 严格校验 UTF-8/UTF-16，区分 Windows 盘符、POSIX 与 WSL 共享路径；不访问磁盘，不把 `/mnt/c` 无条件映射成 Windows 盘，也不把路径统一小写。词法归一化不是访问授权，后续文件访问仍需校验授权根、链接和重解析点。
- 预留 `src/sources`、`evidence`、`rules`、`export`。后续只读适配器与受控规则写入独立，不能复用写入口访问会话。当前仅有 `:memory:`，无持久索引或同步逻辑。
- `agenttrace_cli`、`agenttrace_tests` 双平台共用；Linux CTest 分套件，Windows 在真实宿主跑，不用 Wine 冒充宿主验证。
- `AgentTrace.exe` 仅 Windows x64：Win32 Unicode 消息 + ImGui Win32/DX11 后端，显式开启 MinGW IME。硬件设备创建失败退 WARP，可用 `--warp` 强制。系统字体优先微软雅黑 TTC 第 0 面，依次回退黑体、宋体、等线；不分发字体，使用简中常用字及界面字，不保证生僻字。未安装中文字体时报告错误（退出 11）。`--smoke` 隐藏窗口，检查关键中文字形、着色器/纹理、非空绘制数据、DX11 自身后缓冲明暗像素和 Present 后退出；不是 IME 候选定位、实际屏幕显示或剪贴板人工验收。

## 复现（WSL Ubuntu 22.04，仓库根目录）

构建前需预装原生 GCC/G++、CMake ≥3.22、Ninja、MinGW-w64 x86_64 POSIX C/C++、windres、NSIS 3。源码和许可见 `third_party/README.md`、`THIRD_PARTY_NOTICES.txt`；构建/打包不下载任何内容。两个 preset 分开缓存，勿混用对象文件。

```bash
sha256sum -c third_party/SHA256SUMS
cmake --preset linux-relwithdebinfo
cmake --build --preset linux-relwithdebinfo
ctest --preset linux-relwithdebinfo --output-on-failure
build/linux-relwithdebinfo/agenttrace_cli self-check
cmake --preset win64-mingw
cmake --build --preset win64-mingw
scripts/package_win64.sh
scripts/smoke_windows.sh
```

`package_win64.sh` 重跑增量构建，`cmake --install` 暂存到 `build/win64-mingw/stage`，检查 PE 系统 DLL 白名单，调用 Unicode NSIS 输出 `dist/AgentTrace-0.1.0-win64-Setup.exe`。面向 Windows 10/11 x64，需要系统 `D3DCompiler_47.dll`；安装程序本身是 NSIS x86 Unicode 引导器，负载为 x64。默认安装到 `%LOCALAPPDATA%\Programs\AgentTrace`，仅写当前用户注册表和快捷方式。已有同名安装或快捷方式时拒绝覆盖，先卸载旧版；卸载器不递归删除安装目录。

`scripts/smoke_windows.sh` **会在当前 Windows 用户下短暂安装并卸载**，要求 WSL 互操作与交互式桌面。它先将已构建的程序、安装包及测试脚本复制至独立 `%TEMP%\AgentTrace-Smoke-*`（保留副本便于复查），仅当前 PowerShell 进程使用 RemoteSigned，测试 PATH 仅含系统目录。若已有同名快捷方式或注册项则拒绝安装。测试静默 `/S /D=...`（`/D=` 在最后，目录含中文与空格），核验版本、安装文件哈希、快捷方式、卸载清单与哨兵文件。自动测试不代表已验证其他机器、离线干净镜像或签名信誉。
