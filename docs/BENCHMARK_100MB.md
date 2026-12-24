# 100MB 真实端到端压测摘要

2026-12-24 在 WSL `LHM-Ubuntu2204` 完成一次 100MB 纯合成多来源端到端压测，退出码 **0**，`logical_consistency=PASS`、`query_consistency=PASS`。本次先复制已编译 CLI 到独立临时路径，未运行 `cmake --build`；本任务仅更新两份文档，另按约定生成和备份 build/ 报表；并行任务的源码改动不属于这次测量。

## 实测结果

| 指标 | 数值 |
|---|---:|
| 基础语料 / 追加字节 | 104,857,600 / 1,048,576（精确 1%） |
| 来源 / 基础用户轮次 | 300 / 101,899 |
| 冷建索引 | 91202.768227 ms |
| 1% 追加刷新 | 59414.241571 ms |
| 独立全量重建 | 94529.884181 ms |
| 端到端查询 P50 / P95 | 689.251927 / 1346.636265 ms |
| 冷建 / 增量 / 重建 RSS | 12056 / 13164 / 11808 KiB |
| 计时查询样本最大 RSS | 81456 KiB（79.55 MiB） |
| 索引体积 | 1164599296 字节（1110.65 MiB） |
| 索引 / 追加后全语料 | 10.996519183168317 倍 |
| 索引 / 追加后来源日志 | 11.569268348934271 倍 |
| 逻辑 / 查询一致性 | PASS / PASS |

## 完整 CSV

```csv
size,status,base_bytes,increment_bytes,increment_percent,sources,base_turns,cold_build_ms,increment_1pct_ms,rebuild_ms,query_p50_ms,query_p95_ms,cold_peak_rss_kib,increment_peak_rss_kib,rebuild_peak_rss_kib,query_peak_rss_kib,index_bytes,index_to_corpus_ratio,index_to_source_logs_ratio,logical_consistency,query_consistency,error
100MB,passed,104857600,1048576,1.0,300,101899,91202.768227,59414.241571,94529.884181,689.251927,1346.636265,12056,13164,11808,81456,1164599296,10.996519183168317,11.569268348934271,PASS,PASS,
```

## 运行环境

以下为测量开始时脚本保存的环境记录；工作树提交信息与二进制身份分别记录，实际被测程序以 CLI SHA-256 为准：

```json
{
  "started_utc": "2026-12-24T13:00:29.262793+00:00",
  "platform": "Linux-6.18.58.1-microsoft-standard-WSL2-x86_64-with-glibc2.35",
  "python": "3.10.12",
  "compiler": "g++ (Ubuntu 13.4.0-6ubuntu1~22~ppa2) 13.4.0",
  "cli_version": "AgentTrace 0.1.0",
  "cli_sha256": "44661e25fbeed7ff568970c14b9855a64e50dabed43de9fe5d9ea406742ad946",
  "git_commit": "f1fe44ffb9febce050635dcb523ca150f2ca06f6",
  "git_dirty": false,
  "seed": 20261224,
  "query_runs_per_term": 20,
  "run_directory": "/root/C++course/final_project/build/benchmarks/run-20261224T130027Z-jWmdCH",
  "synthetic_only": true,
  "keep_data": false,
  "cpu": "AMD Ryzen 7 9800X3D 8-Core Processor",
  "memory": "22546296 kB"
}
```

执行命令：

```bash
cp build/linux-relwithdebinfo/agenttrace_cli /tmp/agenttrace_cli_bench_100mb
chmod 700 /tmp/agenttrace_cli_bench_100mb
BENCH_CLI=/tmp/agenttrace_cli_bench_100mb BENCH_STAGE_TIMEOUT=900 bash scripts/run_benchmarks.sh 100MB
```

原始 stdout/stderr、RSS、语料清单及逐表摘要：`build/benchmarks/run-20261224T130027Z-jWmdCH`；独立备份：`build/benchmark-100mb-report.md`、`build/benchmark-100mb-report.csv`。成功档位的生成语料和两个数据库已由脚本清理，临时 CLI 已在回填后移除。

测量口径：100MB 按 100 MiB 计算，使用约 1MiB 分组的 300 个小来源；不是单个 100MB 会话文件。冷建仅指新空数据库，未清理 OS 页缓存；六种查询每词预热一次并计时 20 次，P50/P95 为 120 个端到端进程样本的 nearest-rank，包含启动、数据库打开和输出。1% 刷新包含桌面清单与 Cline JSON 文档重读。RSS 仅指被测 CLI 进程，排除生成器与 Python 校验；索引大小包含当时存在的 WAL/SHM。一致性排除 `checkpoints.revision` CAS 运行期计数，并检查业务表、SQLite 完整性/外键与查询命中集合。单轮、未要求独占后台负载，不作统计扩展结论；1GB 未运行。

既有 10MB 行保留在 [课程报告蓝本](COURSE_REPORT_OUTLINE.md) 第 7.4 节，本次 100MB 快照与该记录使用相同 CLI SHA-256。
