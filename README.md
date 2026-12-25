# AgentTrace：离线会话检索与文件溯源工作台

AgentTrace 是一个 C++17 课程项目，提供 Windows 中文桌面界面与 Linux / Windows 命令行。它把用户明确授权的多种 Agent 会话整理为“来源—项目—会话—用户轮次—事件—文件证据”，支持中文检索、反向溯源、人工标签、脱敏 Markdown 导出和带事务备份的 RuleSync。

应用启动不会主动搜索用户的私人会话目录。GUI 默认连接真实 SQLite 后端；只有显式使用 --demo 时才显示内存演示数据。

## 核心功能

- 四种只读适配器：桌面合成会话目录 desktop_session（transcript.jsonl、scratch/、artifacts/）、Cline 任务、VS Code Copilot 导出 JSON、CLI JSONL（含 Codex `.jsonl.zst` 归档）。
- `.jsonl.zst` 只读流式解压，不生成明文临时文件；解压总量及窗口分别限 64 MiB。归档内证据和行诊断使用**解压后**的字节偏移。检查点按压缩文件身份、大小、修改时间和首尾指纹复用，变化则整份重建。损坏、截断或超限的归档不会替换已有索引。
- JSONL 单行上限 4 MiB，元数据上限 4096 字节，嵌套最多 64 层。超限行跳过并报告偏移，其他行继续处理；整源预算耗尽仍会终止该源。升级到解析器 v6 后点「重扫」即可重建旧检查点。
- SQLite WAL 持久化；自研中文重叠双字 / 英文词元倒排索引，支持项目、来源、会话筛选及分页。单字中文查询需要先限定范围。
- 文件证据严格分为 WriteSucceeded / WriteFailed / Read / Mentioned / UnknownResult。目录归属和最后回复中的点名不能证明写入成功；磁盘存在性独立显示为存在、缺失或未知。
- 手动设置或清除 intermediate / final 标签；全局容量按唯一文件逻辑字节统计。
- Markdown 先生成脱敏快照，保存时使用同一份缓存内容；安全写入器只创建新文件，拒绝源树、规则目录、状态目录、索引及链接 / 重解析点路径。
- RuleSync 仅管理明确勾选的 Markdown 目标。预览令牌绑定路径与前后哈希；整批先备份，再逐项替换；支持反向预览、确认恢复和受保护的中断恢复。

RuleSync 支持 AGENTS.md、CLAUDE.md、GEMINI.md、.github/copilot-instructions.md 和明确选择的 .clinerules/*.md。非 Markdown 规则仅作只读展示。

## 扫描与重扫

- 找到桌面会话日志后，发现阶段不再进入该会话的子树。首次导入或日志有新记录时，分别抽样会话根目录、`scratch/`、`artifacts/` 的前 32 项，不递归子目录；`.system_generated/` 仅浅查链接，日志单独核验。目录快捷入口不代表成功写入的证据。
- 重扫会核验日志检查点；未变时不刷新上述快照。只改动附件不会立即更新清单，原有 v6 索引也保留至日志更新。容量统计仅包含已收录的文件，不是整个目录占用。
- 同时最多 4 个只读解析线程，8 个在途槽位，单写者按发现顺序每组最多 24 个来源提交，大批数据提前提交。坏源触发回滚并逐源重试；取消保留已提交组。GUI 计数按识别到的会话来源推进，一个来源可能含多个会话。
- 索引使用 SQLite WAL、`synchronous=NORMAL`。进程崩溃不破坏事务原子性；突然断电或系统崩溃时，最近提交的更改（包括手动标签）可能丢失。此设置不等同于 `FULL` 的断电持久性。

## 构建环境

工程位于 WSL LHM-Ubuntu2204 的 /root/C++course/final_project。构建依赖 CMake ≥ 3.22、Ninja、GCC/G++ 13、MinGW-w64 x86_64 POSIX GCC 10.3 包、windres 和 NSIS 3；压测还需 Python 3 与 GNU /usr/bin/time。

第三方源码已固定在 third_party，构建和打包不下载依赖。Windows 可执行文件静态链接 C/C++ 运行库，只依赖系统 DLL；不附带额外运行库 DLL。编译器包 10.3.0-14ubuntu1+24.3 的版本横幅显示为 10-posix。

在仓库根目录执行：

~~~bash
sha256sum -c third_party/SHA256SUMS
cmake --preset linux-relwithdebinfo
cmake --build --preset linux-relwithdebinfo
ctest --preset linux-relwithdebinfo --output-on-failure

cmake --preset win64-mingw
cmake --build --preset win64-mingw
bash scripts/package_win64.sh
bash scripts/smoke_windows.sh

bash scripts/run_benchmarks.sh 10MB
git diff --check
~~~

CTest 共 11 套：sha256、unicode、paths、sqlite、core_adapters、core_search、core_evidence、core_stream、core_export、core_persistence、rules。core_persistence 还执行真实 GUI 后端的授权、分页、缓存导出和 RuleSync 接入测试；rules 套件包含 Windows 原生 NTFS 路径与事务断言。

## 运行桌面工作台

从 Windows 启动 build/win64-mingw/AgentTrace.exe，或安装生成的 dist/AgentTrace-0.1.0-win64-Setup.exe。

~~~powershell
.\AgentTrace.exe
.\AgentTrace.exe --state-dir "C:\Temp\AgentTrace-Private-New"
.\AgentTrace.exe --warp
.\AgentTrace.exe --demo
~~~

默认 GUI 状态目录为 %LOCALAPPDATA%\AgentTrace（也支持 AGENTTRACE_DATA_DIR）；--state-dir 可指定独立目录。新目录会使用当前用户与 SYSTEM 的私有 ACL。已存在且不满足私有权限要求的目录会拒绝使用，可选择新的独立状态目录。索引、界面配置和规则备份都留在本机，状态目录不能放在授权源树或规则目录内。

界面使用方式：

1. 点击“探测 Agent”后勾选日志来源，或通过“导入”选择具体文件或目录。已有 v2 索引不需要删除；升级后请点击一次“重扫”，让旧版检查点按 v5 解析器重新建立证据。未授权过独立版 Antigravity 的用户需先在“探测 Agent”勾选对应来源。
2. 左栏默认按具体 Agent 汇总，同一 Agent 的归档和当前会话合并显示。Antigravity 兼容本地 `.gemini/antigravity/brain` 和 Orca 的 `orca/agy-sessions`，两处来源可分别授权，在左栏合并为一组。可切换“按项目”，回车搜索，或切到“文件与产物”按路径检索。右栏可直接跳到任一轮。显示层省略的提示词可展开，复制整轮仍包含原文。
3. “写入成功”需要结构化工具和对应的成功返回。命令、MCP 或回复中的显式路径仅表示提及；最终回复中的路径是候选产物，不代表文件存在或确已交付。点击文件可查看跨 Agent 历史或手动打标。
4. 文件行及证据链里的“授权目录”可直接只读核验该文件的父目录（目录本身则授权该目录）。也可从“关联工作区”按关键字筛选，手动添加或点“全选推荐”再确认。候选默认不勾选，按频次最多显示 64 个；筛选时只全选匹配项，“取消全选”会清除所有勾选。
   - “扫描会话时自动授权”默认关闭，开关立即保存到本机 `ui-settings.json`。开启时和此后每次导入、扫描所选 Agent 或重扫后，后台最多新增 64 个合法外部目录，可取消；不会跟随网络路径或不安全的链接，会跳过系统目录、盘符根和已删除目录。只探测 Agent 而未确认扫描不会触发授权。
   - 关闭只停止新增。可逐条移除已有授权并确认，不会删除磁盘文件或撤销其他来源授权。若仍开着自动授权，后续扫描可能再次加入已移除的推荐目录。
   - 工作区不是会话导入根，不允许在其中执行规则写入或导出。只读核验会解析本地固定盘安全联接；目录统计仅计直接子文件，最多检查 1024 项。
5. 先检查脱敏预览，再导出到源树、工作区、规则树及状态目录之外的新文件。在 RuleSync 页单独授权规则目录，勾选目标并核对 Diff。恢复必须先生成反向预览，再确认同一批次与同一令牌。

--demo 的所有操作均为内存模拟，不写真实规则或导出文件。--smoke 默认使用独立临时真实后端状态目录并在退出时清理；也可显式传入临时 --state-dir 保留 smoke.json 渲染证据，绝不使用正式数据目录。

~~~powershell
.\AgentTrace.exe --smoke
.\AgentTrace.exe --smoke --warp
.\AgentTrace.exe --smoke --state-dir "C:\Temp\AgentTrace-Smoke-New"
~~~

字体从 Windows 系统中文字体加载，包含 GB2312 一、二级全部 6,763 个汉字和 UI 字符。自动 smoke 检查无回退字形、图集尺寸、字体构建耗时、三栏真实后端首帧、非空绘制数据、自身 DX11 后缓冲像素及 Present；它不等同于完整的人工交互 / IME 验收。

## CLI 示例

索引必须放在授权来源之外。以下示例仅扫描仓库自带合成夹具：

~~~bash
build/linux-relwithdebinfo/agenttrace_cli --help
build/linux-relwithdebinfo/agenttrace_cli self-check
build/linux-relwithdebinfo/agenttrace_cli scan tests/fixtures --db build/demo-state/index.sqlite3
build/linux-relwithdebinfo/agenttrace_cli search 显存 --db build/demo-state/index.sqlite3 --limit 20 --offset 0
build/linux-relwithdebinfo/agenttrace_cli search 显存 --agent "Antigravity" --db build/demo-state/index.sqlite3
build/linux-relwithdebinfo/agenttrace_cli locate --db build/demo-state/index.sqlite3
~~~

import 支持 --kind auto|cline|copilot_export|desktop|cli；trace 使用绝对路径或稳定 file_key；tag 写入人工标签。export 需要 --session 及 --turns 1,2 或 --all，可用 --preview 查看快照，--out 指定全新的 Markdown 文件。完整参数以 --help 为准。

规则 CLI 的 plan 会把完整预览保存到私有状态目录，apply 直接读取同一缓存；不会在确认时重新生成规则。将 TOKEN、BATCH、REVERSE_TOKEN 替换为命令输出的真实值：

~~~bash
mkdir -p build/rule-example
CLI=build/linux-relwithdebinfo/agenttrace_cli

$CLI rules discover --root "$PWD/build/rule-example" --state-dir "$PWD/build/rule-state"
$CLI rules plan --root "$PWD/build/rule-example" \
  --target "$PWD/build/rule-example/AGENTS.md" \
  --text "Use C++17. Preserve user-authored content." \
  --state-dir "$PWD/build/rule-state"
$CLI rules apply --plan-token TOKEN --confirm --state-dir "$PWD/build/rule-state"

$CLI rules restore --batch BATCH --state-dir "$PWD/build/rule-state"
$CLI rules restore --batch BATCH --plan-token REVERSE_TOKEN --confirm --state-dir "$PWD/build/rule-state"
$CLI rules recover --state-dir "$PWD/build/rule-state"
~~~

--root / --project-root、--global-root、--target、--fragment、--source-root 可重复指定。--fragment 读取用户明确选择的片段文件；--empty 显式生成空受管正文。传 --db 时会读取该索引已持久化的源树保护策略；旧 schema 1、未知状态、日志损坏或外部修改会暂停恢复，保留证据供人工处理。

补充命令行端到端验证：

~~~bash
python3 tests/verify_rules_cli.py build/linux-relwithdebinfo/agenttrace_cli
python3 tests/fixtures/verify_cli.py build/linux-relwithdebinfo/agenttrace_cli
~~~

## Windows 安装包与宿主验收

scripts/package_win64.sh 校验第三方文件哈希、构建并暂存二进制、检查 PE 系统 DLL 白名单，然后生成 NSIS 安装包。默认安装到当前用户本地程序目录，创建当前用户快捷方式与卸载信息。

scripts/smoke_windows.sh 会在独立 Windows TEMP 沙盒中执行：

- 全部 11 套原生 Windows 测试，含真实后端与 NTFS RuleSync；
- CLI 自检及规则发现、缓存计划、确认应用、反向恢复和 recover；
- 真实 GUI 的自动临时状态、硬件 / WARP 首帧与演示模式；
- 安装包静默安装、安装后启动、文件哈希与快捷方式 / 注册表检查、静默卸载；
- 验证卸载保留用户哨兵文件，再清理该测试哨兵。

如果发现已有同名安装、注册项或快捷方式，脚本会拒绝覆盖。运行日志 smoke-windows.log、GUI smoke.json 与测试沙盒位置会保留在终端输出指向的 TEMP 目录中。

## 压测与限制

~~~bash
bash scripts/run_benchmarks.sh 10MB
# 按需扩大；没有执行的档位不能视为已通过：
BENCH_KEEP_DATA=1 bash scripts/run_benchmarks.sh 10MB 100MB 1GB
~~~

脚本使用独立 C++17 生成器，记录冷建、精确 1% 字节追加后的刷新、独立全量重建、六类查询延迟与逐进程峰值 RSS，并比较所有业务表和命中集合。逻辑比对排除 checkpoints.revision 运行期 CAS 提交计数，保留源内容、偏移、身份、证据及索引等业务字段。

输出为 build/benchmark-report.md、build/benchmark-report.csv、build/benchmark-query-latencies.csv；原始日志位于 build/benchmarks/。冷建指空数据库，不代表清空 OS 页缓存。增量刷新包含 Cline JSON 文档重读及历史证据重建，可能比冷建耗时更长，不能把它描述为只解析新增字节。

其他边界：JSONL 单条记录有大小上限；超长工具正文默认不入全文索引；未知文件存在性不推测为缺失；自动脱敏不能代替分享前的人工审阅；本地存储不等于加密。仅用合成数据验收，没有读取用户的真实隐私会话。

## 文档与代码索引

- [用户指南](docs/USER_GUIDE.md)
- [Wave 2 集成与完整验收报告](docs/WAVE2_INTEGRATION.md)
- [终审 P0/P1 修复、旧 v2 兼容与最新性能结果](docs/FINAL_REVIEW_FIXES.md)
- [课程报告提纲与测量口径](docs/COURSE_REPORT_OUTLINE.md)
- [架构与 Phase 0 基线](docs/ARCHITECTURE.md)
- [Lane A API 及回归记录（阶段记录）](tests/fixtures/WAVE1_LANE_A_REPORT.md)
- 核心公开接口：include/agenttrace/
- GUI 后端与面板：apps/gui/
- CLI：apps/cli/
- 合成语料与测试：tests/
- 第三方许可：[THIRD_PARTY_NOTICES.txt](THIRD_PARTY_NOTICES.txt)
