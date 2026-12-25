# Task A：多 Agent 家族、规则白名单与授权探测

日期：2026-12-24。所有新增回归数据均在临时目录中合成；未读取真实用户会话正文。只参考任务提供的纯键名骨架文件，未枚举其周边会话目录。未修改 `scripts/run_benchmarks.sh` 或 `docs/COURSE_REPORT_OUTLINE.md`；100MB 压测由另一任务负责。

## 适配范围

| 家族 | 支持的结构与行为 |
| --- | --- |
| Claude Code | 递归 JSONL；外层 `sessionId`、`gitBranch`、`cwd` 和内层 `message`；字符串/文本块、`tool_use`/`tool_result`；`attachment.snapshot.workingDirectory`；运营元数据不产生新轮次 |
| Codex CLI | 递归 rollout JSONL；`session_meta`、`turn_context`、`response_item`；input/output 文本与按 `call_id` 配对的函数调用/结果 |
| CodeBuddy | 顶层 role/content、sessionId/cwd、毫秒时间戳转 UTC ISO、独立 aiTitle 元数据；`startsNewUserRequest=false` 归属现有轮次 |
| Antigravity / Orca | 根级 transcript 与会话目录下 `.system_generated/logs/transcript.jsonl`；递归发现 brain 会话，统计该会话 scratch 和顶层 Markdown 等资产，按文件身份去重 |
| DeepSeek Harness | `dsh_session`：identity 与 rows 的 title/goal/workingDirectory/turnOutline.val；递归提取字符串、数组、对象摘要，以 summary 标签保留出处 |
| WorkBuddy | `workbuddy_history`：expert-history.json 的 sessions 映射、会话标题与可读消息；仅元数据的历史项保留会话记录但不伪造用户轮次；子目录 JSONL/JSON 可读会话 |
| Qoder | 通用可读 JSONL / `generic_json`；支持 `sessionId/messages`，不会因此冒充 Copilot 导出；不支持的容器返回零会话与诊断 |
| Cline / Copilot | 保留既有适配器；Copilot 自动识别使用 requests 结构，歧义旧格式可显式 `--kind copilot_export` 导入 |

静态注册适配器共 7 类：`desktop_session`、`cline_task`、`copilot_export`、`cli_jsonl`、`dsh_session`、`workbuddy_history`、`generic_json`。CLI 的 `--kind` 增加 `dsh`、`workbuddy` 别名和 `generic_json`。目录可使用显式 `scan <root> --db <outside-source-db>`；GUI 添加/导入目录使用递归发现。

JSONL 保留固定块、记录上限、半行延迟提交、检查点身份与边界指纹验证。解析版本升为 `agenttrace-parser-v3`，已有索引的 v2 数据库结构保持兼容；下次授权重扫时会重建旧解析版本的来源。源文件仍通过只读身份校验句柄访问，链接、重解析点、越界路径与未授权 UNC 保护继续生效。

目录资产与摘要都不构成写成功凭据。Claude 的显式 `is_error=false` 工具结果可作为成功回执；缺少明确结果仍按未知结果处理。DSH 的标题保留在 SessionRecord，目标与大纲保存为 summary 事件，不生成用户轮次；仅实际 messages 中的用户正文可以起轮，不重建缺失的完整对话。Qoder 或 WorkBuddy 的不可读、加密或无会话存储不会被解密或伪造为可读会话。

## RuleSync

增加 `CODEBUDDY.md`、`WORKBUDDY.md` 和显式选中的 `.qoder/rules/<name>.md`。数据库与导出路径的受管规则名保护同步扩展，大小写无关。

对显式提供的全局根补充 `.codex/AGENTS.md`、`.gemini/GEMINI.md`、`.claude/CLAUDE.md`、`.codebuddy/CODEBUDDY.md`。缺失文件显示 Missing；只有精确勾选的绝对路径进入计划。库不会自行推断 HOME 后读取规则。GUI 也可分别添加 `.codex`、`.claude` 等具体全局规则目录，避免将整个用户目录作为规则保护根。

Qoder 的未选择 Markdown 可只读发现；实际写入仍要求 `selected_target_paths`、预览令牌、确认，以及原有备份/哈希/只读源树验证。GUI 和 CLI 均支持新增路径的预览、应用与反向预览恢复。

## GUI 授权探测

顶部“探测本机 Agent”打开候选弹窗，列出八个家族的 11 个标准路径候选，包括 WorkBuddy 和 Qoder 的 AppData 变体。显示路径、目录三态存在性和适配器；每次打开、重新探测与重启后都默认不勾选。

探测仅检查目录元数据，不读取文件内容、不递归扫描、不写入授权根。点击“授权并扫描所选”后，后端先校验整批候选 ID，再逐个通过既有授权扫描入口和 `Store::register_authorized_source_root` 持久化授权。取消或空选择不会获得扫描权限。新增中文全部纳入 `ui_extra_glyphs()`。

新增/扩展 API：

```cpp
std::vector<SourceLocation> discover_sources(
    const std::filesystem::path&, const ReadOptions& = {},
    std::vector<Diagnostic>* diagnostics = nullptr);

// DiscoveryOptions 新字段：
std::vector<fs::path> selected_qoder_rules;

// IGuiBackend / RealGuiBackend：
std::vector<AgentDirectoryCandidate> probe_agent_directories();
ActionResult scan_agent_candidates(const std::vector<std::string>& ids);

struct AgentProbeRoots {
    std::filesystem::path home, roaming_appdata, local_appdata;
};
explicit RealGuiBackend(std::filesystem::path state_directory = {},
    ProtectedRoots roots = {},
    std::optional<AgentProbeRoots> probe_roots = std::nullopt);
```

`AgentDirectoryCandidate` 含 id/name/path/adapter_kind、三态 existence、默认 false 的 selected 和 diagnostic。测试注入合成 home/AppData；正式环境路径只在用户点击探测后解析，构造后端和 smoke 首帧不会探测用户会话目录。

## 验证证据

- Linux GCC 13 构建成功；CTest 11/11 通过（边界加固后的最终运行 5.42 秒）。
- Win64 MinGW 构建成功；PE 系统 DLL 白名单通过，无附带外部运行库 DLL。
- Windows NTFS 全部 11 套件通过，含本次家族适配与候选探测测试；RuleSync 21 组、21476 条断言通过。
- Windows 真实后端硬件与 WARP 首帧、默认临时状态 smoke、Mock 演示 smoke 通过。
- NSIS 在独立中文临时目录静默安装、核对文件与快捷方式、安装后真实 GUI 启动、静默卸载通过，用户哨兵文件保留。最初发现旧测试安装，保留现场后由协调器通过其 Uninstall.exe 清理，再重跑。
- `verify_cli.py`：17 个子进程检查通过、9 个来源文件哈希保持；`verify_rules_cli.py`：14 个检查通过。
- `git diff --check` 通过。

安装包：`dist/AgentTrace-0.1.0-win64-Setup.exe`。

SHA-256：`2cc7db487adac4955051df476865b60728d750ecccb588f1cd842462c323899d`。

最终宿主机日志：`C:\Users\shuxin\AppData\Local\Temp\AgentTrace-Smoke-igAhqq1L\smoke-windows.log`。

新增测试在 `tests/test_core_engine.cpp` 与 `tests/test_gui_backend.cpp`，覆盖嵌套发现、中文查询、工具证据、分支与原生 ID、时间戳与标题更新、摘要指针、资产去重、只读源文件快照、显式规则计划/恢复、缺失全局规则、受管路径拒写、探测无授权副作用和仅选择目录扫描。Windows 普通用户创建符号链接可能不可用；该情况有明确 NOTE，规则套件的 NTFS junction/重解析点测试实际执行并通过。

## 终审边界加固（task_ab1844117e7d）

本次仅修改 `src/sources/adapters.cpp`、`tests/test_core_engine.cpp` 和本报告。

1. 通用 JSON 只遍历明确命名的 `messages`、`message`、`history`、`conversation`、`conversations`、`turns`、`sessions` 容器和根级消息数组。不会在任意对象子树搜寻 role/content；settings、stats、config、telemetry、operation 等配置或运营子树被忽略。顶层有 operation 字段的 JSONL 行，即使 role=user，也不会生成事件或轮次。DSH 只有标题、目标或大纲时不生成用户轮次，摘要仍保留来源指针。
2. 桌面资产遍历一旦拒绝某目录条目，会在异常分支立即 `disable_recursion_pending()`。新增 Linux 目录符号链接与 Windows 原生 NTFS junction 回归，验证拒绝日志只包含链接入口，根外子文件既未被枚举也未入库，外目录快照保持不变。
3. 每份 JSON 在建 DOM 前受 16 MiB 文件上限和 SAX 预检保护；JSONL 的每条记录也经过 SAX 预检。限制包括深度 64、每份 JSON/每条记录最多 200000 节点（含键）、单字符串在普通 JSON 中最多 1 MiB、在 JSONL 中不超过行上限（v6）、元数据 4 KiB，拒绝非标量 cwd/session/title 等上下文。JSONL 保留最多 4 MiB 的记录缓冲，较小的调用者上限仍生效。

每个来源还有累计 200000 个事件、64 MiB 解码/输出字符串预算；重复写入事件的 cwd 等上下文副本也计入，避免小输入放大成巨大事件集合。最多保存 10000 条 JSONL 诊断，避免无效行放大诊断内存。v6 解析器对格式不正确或超限的 JSONL 行回滚会话、事件及解码计费，记录该行起始字节偏移并继续。整源预算异常仍直接中止来源读取，不会被普通坏行跳过逻辑吞掉，亦不会调用 `Store::ingest` 提交半批。

普通 JSONL 累计用量写入带边界摘要校验的 `limits-v1` 检查点指纹，与索引同事务提交；多次小增量不能重置预算。旧格式指纹只会触发有界重建。超限失败保留原有事件、轮次、postings、已提交偏移、revision 与指纹；按既有安全契约，显式授权的只读源根仍会持久化。数据库 schema 不变。

`.jsonl.zst` 采用 `zstd-v1` 检查点，记录压缩文件 ID、大小、句柄修改时间、首尾各最多 4096 字节的 SHA-256 指纹及解析器版本。未变时不解压；变化时从头解析。证据和行诊断偏移均以解压后的字节为准，检查点偏移则为压缩文件末尾。解压输出总计最多 64 MiB（串联帧合并计算），解码窗口也最多 64 MiB；损坏、截断、超限或取消时不提交。

新增合成反例覆盖：运营行强行 role=user、配置里的嵌套消息样例、真实会话旁的配置子树、WorkBuddy sessions 中的 config、DSH 仅标题/大纲、目录符号链接/真实 junction、超深结构、超节点 JSON 与 JSONL、超 16 MiB 文件、超长或对象型上下文、超单字符串、合法 4 KiB 上下文造成的输出放大、200001 事件、累计字节超限，以及已成功导入后的增量超限原子性。

上述最终构建的 Linux 和 Windows 均 11/11，Windows RuleSync 21 组 21476 条断言、CLI 17+14、PE 白名单、硬件/WARP/安装后真实 GUI 首帧、NSIS 静默安装卸载均通过，`git diff --check` 通过。此前 100MB 压测没有在本次重跑；新的单源预算是明确的资源限制，历史压测结果不能直接视为该有界解析版本的大来源容量承诺。

## 迁移目录与本地联接（补充）

- **精确授权**：在“探测本机 Agent”中，标准配置目录如 `.codex`、`.dsh`、`.workbuddy` 若已迁移，候选展示本地真实路径和“解析自联接目录”提示。Codex 的 `sessions` 和存在的 `archived_sessions` 分开授权。自定义根请点“选择自定义目录探测（如 C:\agent）”，检查候选并勾选，再点“授权并扫描所选”。探测本身不读取会话、不注册来源；列表合并后重置勾选。探测只看最多六层目录，单次限 50,000 个条目，超过时请选择更小的根。
- **整棵树授权**：也可以用“导入 → 添加授权目录”或 `agenttrace_cli scan C:\agent --db D:\AgentTraceState\index.sqlite3`。这会把整个输入根注册为只读保护区，其中的规则文件默认也不能修改。若希望编辑或同步 `codex-home\AGENTS.md`，请在桌面程序里点“授权规则目录”单独授权该目录：只放行其中的规则文件，其余内容仍然只读。命令行 `rules plan` 没有这个例外。大容器递归扫描跳过程序、缓存、迁移备份及链接；对 `.jsonl.zst` 使用内置 Zstandard 解压器流式读取，其余 `.zstd`、`.zst` 仍报告 `COMPRESSED_ZSTD_UNSUPPORTED`。Qoder 安装目录不是会话源。
- **规则**：在 RuleSync → 授权规则目录 → 探测全局规则目录中检查真实路径，授权相应配置目录，再勾选具体规则并确认 Diff。无需授权整个用户主目录。CLI 显式提供全局根时也展示解析后的标准规则候选，`--target` 只能指定真实无链接路径。
- **限制**：仅在已知配置目录的发现步骤允许解析单个本地目录联接。Windows 先检查挂载点重解析缓冲，只接受本机固定盘的绝对盘符目标；Linux 只接受无其他链接的本地目录目标。自定义容器、会话扫描、规则写入仍拒绝直接使用链接，不跟随扫描中遇到的联接，禁止远程共享、设备路径或嵌套重解析点。只使用合成测试目录验证，未导入真实历史。

## 后台扫描与取消

- 探测、添加目录、文件导入、勾选授权、重扫和完成后的结果查询在同一后台任务执行。扫描期间使用上次的列表快照，避免 UI 每帧访问正在写入的数据库；同一窗口不可重复启动扫描。顶部显示当前来源和检查项数，移动条表示仍在工作，不表示准确剩余时间。完成后主线程接收新快照。
- 点击“取消扫描”后，程序在下一次检查点停止，不会强行终止正在运行的系统调用。已提交来源与明确授予的只读权限保留；当前来源的未完成事务回滚，断点与索引一起更新或一起放弃。可用“重扫”继续。关闭窗口时请求停止并回收线程，不让后台线程继续访问已销毁的对象。
- 递归发现和单次目录盘点最多检查 50,000 项。遇到 `SCAN_ENTRY_BUDGET_REACHED` 请改选会话子目录，不能把本次结果当作完整目录清单。跳过 Chromium / Electron 的缓存、扩展、临时目录及 `User/History`，但保留正常会话根下的 `history/` 和 `history.jsonl`。
