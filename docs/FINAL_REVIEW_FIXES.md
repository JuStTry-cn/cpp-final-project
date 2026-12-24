# 终审 P0 / P1 修复与验收记录

日期：2026-12-24。工程：LHM-Ubuntu2204:/root/C++course/final_project。
本记录更新 Wave 2 的终审结果；之前的 42 秒增量刷新和旧安装包哈希保留在 Wave 2 报告中作为历史基线。

## 已完成的 3 项 P0

### 1. 重启后新增规则片段不再覆盖旧内容

gui_panels.cpp 新增片段不再分配 local-1 等固定编号，而是传空 ID。save_rule_snippet 的契约统一为：

- 空 ID：仅新增，由后端生成包含随机量的稳定标识，检查现有片段，禁止覆盖。
- 非空 ID：仅更新已存在记录；不存在时返回 SNIPPET_UPDATE_MISSING，不能进行 upsert。

真实与 Mock 后端遵守同一契约。面板刷新后按新出现的 ID 选中新片段。
回归：先持久化旧片段及 legacy local-1 内容，重建 RealGuiBackend 模拟重启，再新增；验证片段数增加、所有 ID 唯一、旧正文逐字保留，并拒绝调用方指定未知 ID 的更新。

### 2. 核心路径尾分隔符与受管规则文件名保护

models.cpp 的安全绝对路径规范在包含比较前剥离非根路径末尾的 / 和 \，保留真正根路径；适配器和授权注册使用相同规范。
validate_state_path 现在对大小写无关的 AGENTS.md、CLAUDE.md、GEMINI.md、copilot-instructions.md 及 .clinerules/*.md 返回 STATE_MANAGED_RULE_REFUSED。

检查在任何状态目录创建、SQLite 建库前执行；导出同样保留受管文件名保护。
回归包括：

- 带 / 或 \ 的授权根仍包含自身与子文件。
- 直接适配器读取、带尾分隔符的源目录导入与 CLI 扫描成功。
- 源树内 --db、含尾分隔符的源根、大小写混合的受管 --db 路径拒绝。
- 被拒绝操作前后比较目录、文件哈希与修改时间，不遗留目录、数据库或 sidecar。

### 3. 恢复令牌隔离与跨客户端授权根一致

rules apply 明确要求缓存计划 source_batch_id 为空；恢复令牌返回 RESTORE_TOKEN_REQUIRES_RULES_RESTORE 并提示使用 rules restore。
rules restore 确认必须满足缓存 source_batch_id == --batch，否则返回 RESTORE_BATCH_TOKEN_MISMATCH。

新增公开 API：
~~~cpp
void Store::register_authorized_source_root(const std::filesystem::path& path);
~~~

授权根以 kind='source' 写入 safety_roots。CLI 在发现/解析前、GUI 在授权操作内、直接 import_source 在适配器读取前注册；即使目录为空或导入失败也保留。
Store::protected_roots 与只读 Store::inspect_protected_roots 均返回这些源根，GUI 和 CLI 不再依赖各自的内存配置猜测保护范围。
注册拒绝空/NUL、链接、非目录根，以及会让数据库处于源树内的授权，不创建源目录。

回归覆盖 CLI 空目录、失败 Cline 导入、GUI 空目录/失败导入、重新打开同库后的源根可见性和写入禁止；规则 CLI 脚本加入恢复令牌误用及错误批次的零写入检查。

## 已完成的 3 项 P1

### 4. 级联索引与精确旧 v2 兼容

增加：

~~~sql
CREATE INDEX IF NOT EXISTS events_turn ON events(turn_id);
CREATE INDEX IF NOT EXISTS evidence_turn ON evidence(turn_id);
CREATE INDEX IF NOT EXISTS evidence_event ON evidence(event_id);
CREATE INDEX IF NOT EXISTS session_files_key ON session_files(file_key);
~~~

数据库仍使用 application_id=1096045123、user_version=2。
只读预检精确比较完整 schema，只接受：

1. 当前完整 v2 schema。
2. 精确的旧 v2 schema，仅缺上述全部四个索引。

其他 schema、错误索引定义、额外/替换对象和非本应用库继续拒绝。WAL 中有效 schema 也作同样检查。
Store 打开后在单个 BEGIN IMMEDIATE / COMMIT 内执行 CREATE INDEX IF NOT EXISTS 补齐，避免只完成部分迁移；inspect_protected_roots 本身不进行迁移。

回归从本应用库移除四个索引模拟旧版，先确认只读检查不改盘，再打开补齐四个索引且版本仍为 2；随后将 events_turn 改成错误列索引，确认拒绝并保持磁盘快照不变。

### 5. 首帧 / 查询去除嵌套重复读取

Store::files 每次调用只取得一次 protected_roots 和存在性授权根，再刷新各文件。
新增批量读取接口：

~~~cpp
std::map<RecordId, std::vector<RecordId>> Store::file_sessions() const;
std::vector<FileEvidence> Store::all_file_evidence() const;
~~~

真实后端单次查询建立 QueryView，集中读取来源、项目、会话、文件、成员关系、证据及标签。会话证据计数一次聚合；文件视图直接查成员映射，移除逐文件重新查询每个会话文件的嵌套循环和逐文件标签 SQL。
轮次详情不再为获得项目/来源名称重新构造含全部文件溯源的会话摘要。
回归验证无证据的库存文件仍显示、写入计数准确、分页/标签/现有导出行为保持正确。未宣称另行测得 GUI 全场景性能提升倍数。

### 6. 已提交操作的元数据失败反馈

RuleSync 核心返回成功后，真实后端立即保留 applied / rolled_back 状态、batch_id 和可回滚状态。
后续 ui-settings.json 保存失败只追加 WARNING_METADATA_NOT_PERSISTED，ActionResult.ok 仍为 true，消息明确包含 batch_id；不再将已写入成功误报为失败。

跨平台回归以同名目录阻止 ui-settings.json 写入，分别执行同步和反向恢复，检查：

- 核心目标确实已写入/已恢复。
- 返回成功、正确 batch_id 和元数据警告。
- 内存状态仍为 applied / rolled_back。
- 冲突反馈没有触发重复写入或伪称回滚。

## 必须验收命令的实际结果

| 命令 | 结果 |
| --- | --- |
| cmake --build --preset linux-relwithdebinfo && ctest --preset linux-relwithdebinfo --output-on-failure | 11/11 通过，含全部新增核心与 GUI 后端回归 |
| cmake --build --preset win64-mingw && bash scripts/package_win64.sh && bash scripts/smoke_windows.sh | 通过；Windows 原生 11 套、硬件/WARP/安装后真实 GUI、NSIS 安装启动卸载全部退出 0 |
| python3 tests/fixtures/verify_cli.py build/linux-relwithdebinfo/agenttrace_cli | 17 项命令检查通过，源夹具哈希不变 |
| python3 tests/verify_rules_cli.py build/linux-relwithdebinfo/agenttrace_cli | 14 项命令检查通过，含恢复令牌误用与空源授权保护 |
| bash scripts/run_benchmarks.sh 10MB | PASS，增量/重建业务表、外键/完整性与六类查询集合一致 |
| git diff --check | 退出 0，无格式错误 |

额外在 Windows 原生执行同两份 Python CLI 脚本，17 项和 14 项均通过。
编译环境保持 GCC 13.4.0、MinGW POSIX GCC 10.3 包；GUI / CLI 的 -Wall -Wextra -Wpedantic -Werror 仍通过。
RuleSync 原生 NTFS 子套件继续通过 21 个场景组 / 21,468 条断言。Windows 普通符号链接创建权限的 NOTE 保留；实际 junction 保护测试通过。

## 新 10MB 测量与历史对照

固定种子 20261224，30 个合成来源，基础总字节 10,485,760；精确追加 104,857 字节。
查询共六类，每类预热后测 20 次；P95 包含 CLI 启动、数据库打开和输出。没有清空 OS 页缓存。

| 指标 | 修复前历史运行 | 修复后最终运行 |
| --- | ---: | ---: |
| 冷建 ms | 4071.21 | 4465.27 |
| 1% 追加刷新 ms | 42061.84 | 2578.46 |
| 独立全量重建 ms | 4122.00 | 4525.75 |
| 查询 P50 / P95 ms | 75.68 / 124.86 | 75.28 / 126.01 |
| 冷建 / 增量 RSS MiB | 11.10 / 12.20 | 11.12 / 12.30 |
| 索引 MiB | 105.86 | 110.90 |
| 逻辑 / 查询一致性 | PASS / PASS | PASS / PASS |

本机单轮对照的增量刷新约快 16.3 倍（约减少 93.9%）；四个级联索引减少删除时的全表扫描，但增加索引体积和维护成本。上述倍数不是跨机器或全部格式保证，也没有把不同测量的冷建或查询变化描述为稳定提升。

最终原始目录：build/benchmarks/run-20261224T112134Z-uwphk0。
最终报表：build/benchmark-report.md、build/benchmark-report.csv、build/benchmark-query-latencies.csv。
上一轮修复后复测也通过，刷新为 2590.75 ms；最终表采用最新完整运行的 2578.46 ms。
100MB / 1GB 仍未运行，人工 IME / 全部交互走查仍未验收。

## 最新 Windows 产物与日志

安装包：dist/AgentTrace-0.1.0-win64-Setup.exe。
大小：3,822,697 字节。
SHA-256：3513dee2da1b10ac1278c47a57ea41d24358a5d9f8fa6c92aa568b5b85e0a395。

最新完整 Windows 宿主沙盒：
C:\Users\shuxin\AppData\Local\Temp\AgentTrace-Smoke-21AOyGe5

smoke-windows.log 保存完整测试与安装卸载记录；gui-state-hardware、gui-state-warp、gui-state-installed 的 smoke.json 记录 backend=real、完整字形、自身后缓冲像素和非空绘制数据。
Windows 额外 Python CLI 回归位于 TEMP\AgentTrace-FinalReview-P0P1。

本次只使用工程合成样例和临时状态；没有读取用户真实隐私会话，没有提交或推送仓库。
