# Wave 2 全量集成与验收报告

日期：2026-12-24。工作目录：WSL LHM-Ubuntu2204:/root/C++course/final_project。

> 本文保留 Wave 2 初次合龙的历史测量及产物哈希；之后的 3 项 P0 / 3 项 P1 修复、最新安装包和约 2.58 秒增量刷新结果见 [终审修复报告](FINAL_REVIEW_FIXES.md)。

本报告记录已亲自运行的集成结果，使用合成语料；没有扫描或读取用户真实隐私会话。没有提交 Git、推送、发布或修改用户正式数据目录。安装测试按任务要求在独立 Windows TEMP 沙盒中静默安装并卸载。

## 集成内容

### 构建与测试注册

CMake 将 RuleSync 的三个实现加入 agenttrace_core；agenttrace_tests 加入 test_rules.cpp、test_gui_backend.cpp 与真实后端，注册 rules 为第 11 个 CTest 套件。真实后端回归放在 core_persistence 套件内，因此保留指定的 11 套名称。

Windows AgentTrace 目标编译 main、win_dialogs、gui_panels 和 real_backend，链接所需系统库。GUI 和 CLI 用 -Wall -Wextra -Wpedantic -Werror 构建。安装包 PE 校验白名单增加系统 advapi32.dll（用于私有 ACL），未增加外部运行库 DLL。

### 真实 GUI 后端

新增 apps/gui/real_backend.hpp、real_backend.cpp，实现完整 IGuiBackend：

- 默认使用本地真实 Store，启动不扫描目录。--state-dir 可指定独立状态目录；--demo 才使用 MockGuiBackend。
- 状态目录使用当前用户私有权限。界面配置用 RuleSync 复用的私有状态文档写入器原子保存；所有来源和规则根在创建/打开 Store 时显式传给 ProtectedRoots。
- 添加目录时立即扫描；后续手动刷新只重扫原来明确选择的路径。单文件导入不会扩大为扫描整个父目录；此边界经过持久化重启回归。
- 来源展示 root 为授权范围，详情使用具体源文件路径；Copilot 标记为导入。全局容量直接取 StoreStats.logical_bytes。
- SearchQuery.limit/offset 分页；界面提供上一页/下一页。NeedsScopeError 转为友好提示。
- 按稳定 file_key 溯源，映射 DiskExistence 三态；轮次详情通过 get_turn_detail，标签分别调用 tag 与 clear_file_tag。
- preview_markdown 缓存完整 ExportPreview 与 preview_id；export_markdown 直接将缓存的同一个对象传给 save_export(..., store.protected_roots())，不重算、不裸写。
- 规则目录必须单独显式授权；日志中出现的项目路径不自动转为规则写入权限。勾选的绝对路径传入 selected_target_paths。
- 同步缓存 SyncPlan，令牌绑定确认；片段或选择变化即清除缓存。ApplyOptions 同时传 confirmed=true 和 expected_plan_token。
- 恢复通过 preview_restore_batch 缓存反向计划，确认时将同一计划传给 restore_batch。RuleSync 始终接收 Store 已保护的只读源树。

main.cpp 在 BuildRanges 前加入 ui_extra_glyphs 和真实后端标签字形；完整检查这些字形存在。Backend 与 GuiPanels 在渲染循环外持久构造，在顶层 Begin/End 内调用 panels.draw(hwnd)。--smoke 默认独立临时真实状态，退出清理；显式 --state-dir 时保留 smoke.json 证据。

### 规则 CLI

apps/cli/rules_commands.cpp 提供：

~~~text
rules discover --root <dir> [--global-root <dir>] [--state-dir <dir>] [--db <index>]
rules plan --root <dir> --target <absolute-file> --fragment <md> [--text <rules>] [--empty]
rules apply --plan-token <token> --confirm [--state-dir <dir>]
rules restore --batch <id> [--state-dir <dir>]
rules restore --batch <id> --plan-token <reverse-token> --confirm [--state-dir <dir>]
rules recover [--state-dir <dir>] [--db <index>]
~~~

root/global-root/target/fragment/source-root 支持重复参数。plan 和 restore 预览保存到私有 rules/cli-plans/<token>.json；确认时只读取缓存，且由核心再次验证令牌、哈希、路径和保护根。没有 --confirm、没有 token、磁盘变化或源树目标均拒绝。恢复保留严格 schema/state 检查。

### 脚本与文档

- run_benchmarks.sh 对逻辑表指纹显式排除 checkpoints.revision 运行期 CAS 计数，其他业务字段保持比较。
- smoke_windows.ps1 显式逐套运行 11 个 Windows 测试；验证规则 CLI、真实后端硬件/WARP/安装后渲染回执、演示模式，以及静默安装、哈希/快捷方式/HKCU、卸载与哨兵。
- README 改为当前集成版中文说明，包含双目标构建、测试、压测、安装包、授权边界和 CLI 工作流。
- USER_GUIDE 同步真实启动方式、独立规则授权、分页、单文件刷新、实际状态路径和显式恢复。
- ARCHITECTURE 保留并明确标注 Phase 0 历史基线。

## 已运行的验收

| 验收命令 | 实测结果 |
| --- | --- |
| cmake --build --preset linux-relwithdebinfo && ctest --preset linux-relwithdebinfo --output-on-failure | 11/11 通过；最新完整运行约 3.69 秒 |
| cmake --build --preset win64-mingw && bash scripts/package_win64.sh | 编译、第三方哈希、PE 系统 DLL 白名单、NSIS 打包全部通过 |
| bash scripts/smoke_windows.sh | 退出 0；Windows 宿主 11 套、规则 CLI、真实 GUI、WARP、安装/启动/卸载全部通过 |
| bash scripts/run_benchmarks.sh 10MB | 退出 0；增量/全量逻辑一致性与六类查询集合一致性 PASS |
| git diff --check | 退出 0，无格式错误 |
| python3 tests/verify_rules_cli.py build/linux-relwithdebinfo/agenttrace_cli | Linux 10 项命令检查通过；Windows 原生同脚本 10 项通过 |
| python3 tests/fixtures/verify_cli.py build/linux-relwithdebinfo/agenttrace_cli | Linux 17 项检查通过；Windows 原生同脚本 17 项通过，源夹具哈希保持不变 |

Linux GCC：13.4.0。MinGW 包：10.3.0-14ubuntu1+24.3，横幅 10-posix。Windows 测试直接在宿主 NTFS 运行，没有使用 Wine。

rules 子套件：Linux 19 个场景组 / 21,395 条断言；Windows NTFS 21 个场景组 / 21,468 条断言。包含真实 junction、大小写/别名/尾分隔符、临时身份/哈希篡改保留、整批预备份、未知日志拒绝和四个实际进程崩溃点。

真实后端集成回归覆盖：默认不扫描、单文件导入不读取邻居、重启后仍保持精确刷新范围、两页关键词命中、单字查询提示、三态存在性、设置/清除标签、源更新后仍保存完全相同脱敏快照、禁止写入源树/状态树、规则单目标写入和未选文件不变、片段编辑使令牌失效、反向恢复冲突拒绝及成功还原。

## Windows 宿主与安装包证据

最新完整沙盒：
C:\Users\shuxin\AppData\Local\Temp\AgentTrace-Smoke-6TANOl3J

- 完整脚本日志：该目录下 smoke-windows.log。
- gui-state-hardware/smoke.json：backend=real，WARP=false，2768 个顶点，完整 UI 字形与自身后缓冲像素通过。
- gui-state-warp/smoke.json：backend=real，WARP=true，2768 个顶点，完整 UI 字形与像素通过。
- gui-state-installed/smoke.json：安装后真实 GUI 首帧通过。
- --smoke 自动临时状态与 --smoke --demo 均退出 0。
- NSIS 静默安装到含中文与空格的测试目录；卸载后文件、HKCU 和快捷方式移除，用户哨兵保留；脚本随后仅清理测试哨兵及空安装目录。
- Windows 普通符号链接创建权限不可用的测试输出 NOTE；Linux 符号链接逃逸测试已执行，Windows 另外实际创建 NTFS junction 验证重解析点拒绝，未将 NOTE 隐藏为已测。

最终安装包：
dist/AgentTrace-0.1.0-win64-Setup.exe

大小：3,803,732 字节。
SHA-256：7d574183b4288a6509311428177fc1626e125acd27b95729d4f429cc08da8d6f

AgentTrace.exe 实际导入均为系统 DLL：
advapi32、d3d11、d3dcompiler_47、dwmapi、gdi32、imm32、kernel32、msvcrt、ole32、shell32、user32。
agenttrace_cli.exe 导入 advapi32、kernel32、msvcrt；tests 另用 user32。没有外部分发 DLL。

## 10MB 合成压测

最终报告：build/benchmark-report.md、build/benchmark-report.csv、build/benchmark-query-latencies.csv。
原始运行目录：build/benchmarks/run-20261224T105702Z-uyrc6r。

基础语料：10,485,760 字节、30 个来源、10,217 用户轮次；精确追加 104,857 字节。每类查询预热一次后测 20 次，总计 120 次端到端 CLI 查询，包含独立进程启动与数据库打开。

| 指标 | 本次实测 |
| --- | ---: |
| 冷建空索引 | 4,071.21 ms |
| 精确 1% 追加后全部来源刷新 | 42,061.84 ms |
| 独立全量重建 | 4,122.00 ms |
| 查询 P50 / P95 | 75.68 / 124.86 ms |
| 冷建 / 增量峰值 RSS | 11.10 / 12.20 MiB |
| 索引体积 | 105.86 MiB |
| 索引 / 追加后全部语料 | 10.48 倍 |
| 业务表 / 查询集合一致性 | PASS / PASS |

显存与矩阵各自 20 次查询 P95 分别为 76.92 ms、77.66 ms。五种文件证据状态在基础和追加后都存在，SQLite 完整性及外键检查通过。

这些是本机合成分片数据的一轮测量，不是跨机器保证；没有清空 OS 页缓存。1% 刷新包含 Cline 文档重读、目录盘点、证据/索引重建与持久化，实测明显慢于冷建，未声称按新增字节常数成本处理。100MB 和 1GB 未在本任务运行，仍标为未测。

## 保留边界

- 自动 smoke 验证真实绘制链与后端首帧，不代表人工走查所有交互、IME 候选定位、多显示器/DPI 或所有插件版本。
- 状态目录必须与源树/规则目录隔离；旧目录不满足私有权限时拒绝使用。启动不会自动恢复或改写规则；恢复需显式运行命令并处理冲突。
- schema 1 旧日志、未知状态、授权/身份不符、备份或临时文件篡改均暂停自动恢复，不会盲目补偿。
- 运行期 CAS revision 排除于逻辑等价比对，源内容、偏移、身份、证据和索引没有被排除。
