# AgentTrace：离线会话检索与文件溯源工作台

AgentTrace 是一个 C++17 课程项目，提供 Windows 中文桌面程序和 Linux / Windows 命令行工具，解决同时使用多种 AI 编程 Agent 时的三个问题：

- **找对话**：Claude Code、Codex CLI、Antigravity、Qoder 等工具的会话各存各的。AgentTrace 把它们放进同一个索引，支持中文搜索。
- **查文件**：一个文件是谁写的、写入成功没有、还有谁只是提到过它，都能查到原始记录。
- **管规则**：`AGENTS.md`、`CLAUDE.md` 等规则文件统一编辑，写入前先看差异，写入后可以回滚。

程序全程离线，对会话和工作区目录只读；唯一的例外是你明确授权的规则文件。启动时不会自动搜索你的会话，只读取你明确授权的目录。

![会话与产物，浅色主题](docs/images/workbench-light.png)

| 文件证据链 | 规则同步 | 深色主题 |
|---|---|---|
| ![文件证据链](docs/images/evidence.png) | ![规则同步](docs/images/rulesync.png) | ![深色主题](docs/images/workbench-dark.png) |

截图来自 `--demo` 演示数据，其中的 Cursor、Continue、Gemini CLI、Trae 只用来展示界面，实际支持范围见下表。操作步骤见[用户指南](docs/USER_GUIDE.md)。

## 核心功能

- **多来源只读导入**：8 种适配器，覆盖下表中的 Agent。同一 Agent 的多个目录在界面里合并显示。
- **中文检索**：自己实现的倒排索引，中文按相邻两字、英文按单词切分，可按 Agent、项目、会话筛选。
- **五种文件证据**：写入成功、写入失败、仅读取、仅提及、结果未知。只有工具调用配对到明确的成功返回，才算写入成功。文件现在是否在磁盘上单独显示。
- **脱敏导出**：先预览、再保存为 Markdown，保存的内容与预览完全一致。只创建新文件，不覆盖已有文件，也不写进会话、工作区或规则目录。
- **规则同步（RuleSync）**：只改文件里的受管区块。写入前整批备份，写入时核对哈希，中途出错会还原，之后也能回滚。
- **直接编辑规则文件**：点一个目标文件就能查看和修改全文，带行号和 Markdown 着色。保存前自动备份，文件被其他程序改过时拒绝覆盖。
- **桌面界面**：浅色和深色主题，扫描在后台进行并可随时取消，支持高分屏缩放。

### 支持的 Agent

| Agent | 默认位置 | 适配器 |
|---|---|---|
| Antigravity | `~/.gemini/antigravity/brain`、`%APPDATA%/orca/agy-sessions` | `desktop_session` |
| Claude Code | `~/.claude/projects` | `cli_jsonl` |
| Codex CLI | `~/.codex/sessions`、`~/.codex/archived_sessions` | `cli_jsonl` |
| CodeBuddy | `~/.codebuddy/projects` | `cli_jsonl` |
| WorkBuddy | `~/.workbuddy`、`%APPDATA%/WorkBuddy` | `workbuddy_history`、`generic_json`、`cli_jsonl` |
| DeepSeek Harness | `~/.dsh` 下的会话和会话摘要 | `cli_jsonl`、`dsh_session` |
| Qoder | `~/.qoder`、`%APPDATA%/com.qodercn.app.stable`、`%APPDATA%/qoder-cn` | `qoder_sqlite`、`generic_json`、`cli_jsonl` |
| Cline（VS Code） | `%APPDATA%/Code/User/globalStorage/saoudrizwan.claude-dev/tasks` | `cline_task` |
| VS Code Copilot | 手动导入导出的 JSON | `copilot_export` |

`cli_jsonl` 也能直接读取 `.jsonl.zst` 和 `.jsonl.zstd` 压缩日志，不生成明文临时文件。

规则同步可写入 `AGENTS.md`、`CLAUDE.md`、`GEMINI.md`、`CODEBUDDY.md`、`WORKBUDDY.md`、`.github/copilot-instructions.md`，以及明确选择的 `.clinerules/*.md` 和 `.qoder/rules/*.md`。`.cursorrules`、`.windsurfrules` 只展示，不写入。

## 运行桌面程序

安装 `AgentTrace-0.1.0-win64-Setup.exe`，或直接运行 `AgentTrace.exe`。适用于 Windows 10/11 x64，不需要额外的运行库。

~~~powershell
.\AgentTrace.exe                                # 正常启动
.\AgentTrace.exe --demo                         # 演示数据，所有操作只在内存中进行
.\AgentTrace.exe --theme light                  # 指定主题：light 或 dark
.\AgentTrace.exe --state-dir "D:\AgentTraceData" # 指定数据目录
.\AgentTrace.exe --warp                         # 显卡初始化失败时改用软件渲染
~~~

索引、设置和规则备份默认放在 `%LOCALAPPDATA%\AgentTrace`，也可用环境变量 `AGENTTRACE_DATA_DIR` 指定。第一次使用 `--state-dir` 时应指向一个还不存在的目录，由程序创建并设为仅当前用户和 SYSTEM 可访问；自己建好的普通目录会因权限不符被拒绝。数据目录不能放在会话目录或规则目录里。

## 构建

依赖：CMake ≥ 3.22、Ninja、GCC/G++ 13、MinGW-w64 x86_64（POSIX 线程，GCC 10.3）、windres、NSIS 3。第三方源码固定在 `third_party`，构建和打包都不需要联网。

~~~bash
sha256sum -c third_party/SHA256SUMS

# Linux：命令行工具和测试
cmake --preset linux-relwithdebinfo
cmake --build --preset linux-relwithdebinfo
ctest --preset linux-relwithdebinfo --output-on-failure

# Windows：交叉编译并生成安装包 dist/AgentTrace-0.1.0-win64-Setup.exe
bash scripts/package_win64.sh
~~~

Windows 程序静态链接 C/C++ 运行库，打包脚本会检查它只依赖系统 DLL。

## 测试

测试用类来组织，框架在 `tests/unit_test_framework.hpp`，只依赖标准库：

- `UnitTestCase` 是所有测试类的抽象基类。子类在 `run()` 里登记测试方法；每个方法执行前后都会调用 `set_up()` 和 `tear_down()`，使用独立的临时目录或数据库，互不影响。
- `TestRunner` 负责筛选、执行和汇总。某个测试失败后，其余测试照常执行，程序最后返回非零值。

| 测试类 | CTest 套件 | 测试内容 |
|---|---|---|
| `Sha256UnitTest` | `sha256` | 标准向量、长输入 |
| `UnicodeUnitTest` | `unicode` | UTF-8 / UTF-16 转换、非法编码 |
| `TimeUnitTest` | `unicode` | 时间解析、时区换算 |
| `PathUnitTest` | `paths` | Windows、POSIX、WSL 路径规范化和拒绝规则 |
| `SqliteUnitTest` | `sqlite` | 参数绑定、错误处理 |
| `AdapterUnitTest` | `core_adapters` | 各 Agent 的发现与解析、扫描取消、大小限制 |
| `SearchUnitTest` | `core_search` | 中英文分词、筛选、分页、摘要 |
| `EvidenceUnitTest` | `core_evidence` | 五种证据、路径识别、标签 |
| `StreamUnitTest` | `core_stream` | 压缩日志、并行扫描、增量导入、并发提交 |
| `ExportUnitTest` | `core_export` | 脱敏、预览与导出保护 |
| `PersistenceUnitTest` | `core_persistence` | 重新打开、中断恢复、数据库校验 |
| `GuiBackendUnitTest` | `core_persistence` | 桌面程序后端：授权、后台扫描、规则同步、规则文件编辑、设置 |
| `EditorUnitTest` | `editor` | 规则编辑器：输入、撤销、翻页、滚动、只读、大文件 |
| `RuleSyncUnitTest` | `rules` | 差异算法、受管区块、事务、崩溃恢复、NTFS 行为 |

测试程序可以独立运行，不依赖 CTest：

~~~bash
build/linux-relwithdebinfo/agenttrace_tests                  # 全部
build/linux-relwithdebinfo/agenttrace_tests core_search      # 一个套件
build/linux-relwithdebinfo/agenttrace_tests SearchUnitTest   # 一个测试类
build/linux-relwithdebinfo/agenttrace_tests --list           # 列出套件和测试类
~~~

`AdapterUnitTest` 和 `PersistenceUnitTest` 会调用同目录下的 `agenttrace_cli`。在 Windows 上单独复制测试程序时，要一起复制 `agenttrace_cli.exe`，并把环境变量 `AGENTTRACE_FIXTURES` 指向 `tests/fixtures`。

命令行工具另有两份端到端脚本：

~~~bash
python3 tests/verify_rules_cli.py build/linux-relwithdebinfo/agenttrace_cli
python3 tests/fixtures/verify_cli.py build/linux-relwithdebinfo/agenttrace_cli
~~~

`bash scripts/smoke_windows.sh` 在真实 Windows 上做整体验收：原生测试、命令行、界面首帧、安装、启动和卸载。它需要先用 `scripts/package_win64.sh` 打包；如果本机已经装了 AgentTrace，脚本会拒绝继续，不会覆盖。

所有测试只用合成数据，不读取真实会话。界面的自动检查不能代替人工操作和输入法测试。

## 命令行示例

索引必须放在会话目录之外。下面的例子只扫描仓库自带的合成样例：

~~~bash
CLI=build/linux-relwithdebinfo/agenttrace_cli
DB=build/demo-state/index.sqlite3

$CLI scan tests/fixtures --db $DB
$CLI search 显存 --db $DB --limit 20
$CLI search 显存 --agent "Antigravity" --db $DB
$CLI locate --db $DB                                         # 列出会话及其位置
$CLI trace /synthetic/course/report.md --db $DB              # 查一个文件的证据
$CLI export --session SESSION_ID --all --preview --db $DB    # 预览脱敏导出
~~~

`SESSION_ID` 换成 `locate` 输出里 `session=` 后面的完整值，以 `session:` 开头。`import` 用来导入单个文件，扫描整个目录请用 `scan`。完整参数见 `--help`。

规则同步分两步：`plan` 生成预览和令牌，`apply` 只执行这份预览。`TOKEN`、`BATCH`、`REVERSE_TOKEN` 换成命令输出的值：

~~~bash
mkdir -p build/rule-example
ROOT="$PWD/build/rule-example"
STATE="$PWD/build/rule-state"

$CLI rules plan --root "$ROOT" --target "$ROOT/AGENTS.md" --text "Use C++17." --state-dir "$STATE"
$CLI rules apply --plan-token TOKEN --confirm --state-dir "$STATE"

$CLI rules restore --batch BATCH --state-dir "$STATE"        # 预览回滚
$CLI rules restore --batch BATCH --plan-token REVERSE_TOKEN --confirm --state-dir "$STATE"
$CLI rules recover --state-dir "$STATE"                      # 处理中断的同步
~~~

## 工作方式与限制

- **扫描**：最多 4 个线程同时解析，由一个线程写入数据库。某个来源出错只影响它自己；取消时，已提交的部分会保留。
- **增量更新**：日志没变就跳过；JSONL 日志追加时只读新内容，被截断或替换时重建该来源；JSON 文件每次整份重读。只改了附件、日志没变时，附件清单不会更新。
- **升级**：解析器版本现为 `agenttrace-parser-v10`。从旧版本升级后点一次「重扫」，旧记录会按新规则重建，不需要删除索引。
- **大小限制**：JSONL 单行 4 MiB，超过的行会跳过并给出提示；压缩日志解压后最多 64 MiB；JSON 文件最多 16 MiB。
- **断电**：数据库使用 WAL 和 `synchronous=NORMAL`。程序崩溃不会损坏索引，突然断电可能丢失最近的改动，包括手动标记。
- **脱敏**：识别常见的 API key、access token、secret key、`Authorization` 头、`Bearer` 和 `sk-` 密钥，**不识别** `password=...` 这类普通写法。分享前请自己再看一遍。
- **本地存储不加密**：索引里有可搜索的会话内容，请自行保护好数据目录。

## 性能测试

~~~bash
bash scripts/run_benchmarks.sh 10MB
bash scripts/run_benchmarks.sh 10MB 100MB
~~~

脚本用合成数据测量建立索引、追加 1% 后刷新、完整重建和查询的耗时，并核对增量结果与完整重建一致。结果写到 `build/benchmark-report.md`。已完成 10MB 和 100MB 两档，见[修复记录](docs/FINAL_REVIEW_FIXES.md)和 [100MB 报告](docs/BENCHMARK_100MB.md)；1GB 没有跑过。

## 目录结构

| 目录 | 内容 |
|---|---|
| `include/agenttrace`、`src` | 核心库：来源、索引、证据、导出、规则、路径 |
| `apps/cli` | 命令行工具 |
| `apps/gui` | 桌面程序：界面、控件、主题、后端 |
| `tests` | 测试框架、测试类和合成样例 |
| `scripts`、`packaging` | 打包、验收和性能测试脚本，安装包定义 |
| `third_party` | 固定版本的第三方源码，许可见 [THIRD_PARTY_NOTICES.txt](THIRD_PARTY_NOTICES.txt) |

开发阶段的记录：[架构基线](docs/ARCHITECTURE.md)、[集成验收](docs/WAVE2_INTEGRATION.md)、[终审修复](docs/FINAL_REVIEW_FIXES.md)、[Agent 适配](docs/TASK_A_AGENT_FAMILIES.md)。这些记录写于当时的版本，与本文不一致时以本文为准。
