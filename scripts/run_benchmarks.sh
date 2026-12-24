#!/usr/bin/env bash
# Examples: bash scripts/run_benchmarks.sh 10MB
#           BENCH_KEEP_DATA=1 bash scripts/run_benchmarks.sh 10MB 100MB 1GB
# Requires g++, Python 3 with sqlite3, GNU /usr/bin/time, and the integrated CLI.
set -euo pipefail
project_root=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd -P)
for bench_tool in g++ python3 mktemp; do
    command -v "$bench_tool" >/dev/null || { echo "Missing dependency: $bench_tool" >&2; exit 2; }
done
[[ -x /usr/bin/time ]] || { echo 'GNU /usr/bin/time is required for measured peak RSS.' >&2; exit 2; }
bench_cli=${BENCH_CLI:-"$project_root/build/linux-relwithdebinfo/agenttrace_cli"}
[[ -x "$bench_cli" ]] || { echo "Build the integrated CLI first: $bench_cli" >&2; exit 2; }
mkdir -p -- "$project_root/build/benchmarks"
bench_run=$(mktemp -d "$project_root/build/benchmarks/run-$(date -u +%Y%m%dT%H%M%SZ)-XXXXXX")
g++ -O2 -std=c++17 -Wall -Wextra -Wpedantic -Werror \
    "$project_root/tools/bench_gen.cpp" -o "$bench_run/bench_gen"
python3 - "$project_root" "$bench_run" "$bench_cli" "$@" <<'PY'
import csv
import datetime
import hashlib
import json
import math
import os
from pathlib import Path
import platform
import re
import shutil
import signal
import sqlite3
import subprocess
import sys
import time
import threading

root, run_root, cli = (Path(value).resolve() for value in sys.argv[1:4])
sizes = sys.argv[4:] or ["10MB", "100MB", "1GB"]
seed = int(os.environ.get("BENCH_SEED", "20261224"))
query_runs = int(os.environ.get("BENCH_QUERY_RUNS", "20"))  # Per query, excluding one warmup.
stage_timeout = int(os.environ.get("BENCH_STAGE_TIMEOUT", "3600"))
keep_data = os.environ.get("BENCH_KEEP_DATA", "0") == "1"
if not 0 <= seed <= (1 << 64) - 1 or not 1 <= query_runs <= 1000 or stage_timeout < 1:
    raise SystemExit("BENCH_SEED must be uint64; BENCH_QUERY_RUNS 1..1000; BENCH_STAGE_TIMEOUT >=1")
if not all(re.fullmatch(r"[0-9]+(?:B|KB|KIB|MB|MIB|GB|GIB)?", size.upper()) for size in sizes):
    raise SystemExit("Sizes must be integers with B/KB/MB/GB/KiB/MiB/GiB suffixes")
if len(set(size.upper() for size in sizes)) != len(sizes):
    raise SystemExit("Specify each size once per run")
queries = ["显存", "矩阵", "重构", "memory", "refactor", "zznomatchagenttracezz"]
columns = ["size", "status", "base_bytes", "increment_bytes", "increment_percent", "sources", "base_turns",
           "cold_build_ms", "increment_1pct_ms", "rebuild_ms", "query_p50_ms", "query_p95_ms",
           "cold_peak_rss_kib", "increment_peak_rss_kib", "rebuild_peak_rss_kib", "query_peak_rss_kib",
           "index_bytes", "index_to_corpus_ratio", "index_to_source_logs_ratio", "logical_consistency",
           "query_consistency", "error"]
rows = [dict(size=size, status="pending") for size in sizes]
query_rows = []
command_counter = 0
started = datetime.datetime.now(datetime.timezone.utc).isoformat()

def small_command(args):
    process = subprocess.run(args, cwd=root, capture_output=True, text=True, encoding="utf-8", errors="replace")
    return process.stdout.strip() if process.returncode == 0 else "unavailable"

def file_hash(path):
    digest = hashlib.sha256()
    with path.open("rb") as stream:
        for block in iter(lambda: stream.read(1024 * 1024), b""):
            digest.update(block)
    return digest.hexdigest()

environment = dict(started_utc=started, platform=platform.platform(), python=sys.version.split()[0],
                   compiler=small_command(["g++", "--version"]).splitlines()[0],
                   cli_version=small_command([str(cli), "--version"]), cli_sha256=file_hash(cli),
                   git_commit=small_command(["git", "rev-parse", "HEAD"]),
                   git_dirty=small_command(["git", "status", "--porcelain"]) != "",
                   seed=seed, query_runs_per_term=query_runs, run_directory=str(run_root),
                   synthetic_only=True, keep_data=keep_data)
for path, key, prefix in [(Path("/proc/cpuinfo"), "cpu", "model name"), (Path("/proc/meminfo"), "memory", "MemTotal")]:
    if path.exists():
        environment[key] = next((line.split(":", 1)[1].strip() for line in path.read_text().splitlines()
                                 if line.startswith(prefix)), "unknown")
(run_root / "environment.json").write_text(json.dumps(environment, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")

def percentile(samples, fraction):
    ordered = sorted(samples)
    return ordered[max(0, math.ceil(len(ordered) * fraction) - 1)]

def measure(label, args):
    global command_counter
    command_counter += 1
    name = f"{command_counter:05d}-{label}"
    stdout_path, stderr_path, rss_path = (run_root / (name + suffix) for suffix in [".out", ".err", ".rss"])
    command = ["/usr/bin/time", "-f", "%M", "-o", str(rss_path), *map(str, args)]
    begin = time.perf_counter_ns()
    with stdout_path.open("wb") as output, stderr_path.open("wb") as errors:
        process = subprocess.Popen(command, cwd=root, stdout=output, stderr=errors, start_new_session=True)
        expired = threading.Event()
        def terminate_overdue():
            expired.set()
            try:
                os.killpg(process.pid, signal.SIGKILL)
            except ProcessLookupError:
                pass
        deadline = threading.Timer(stage_timeout, terminate_overdue)
        deadline.daemon = True
        deadline.start()
        try:
            # Blocking wait avoids timeout polling quantizing short query measurements.
            code = process.wait()
            finish = time.perf_counter_ns()
        finally:
            deadline.cancel()
        if expired.is_set():
            raise RuntimeError(f"Timeout after {stage_timeout}s: {label}; logs: {name}")
    milliseconds = (finish - begin) / 1_000_000
    rss_lines = rss_path.read_text().splitlines() if rss_path.exists() else []
    rss = next((int(line) for line in reversed(rss_lines) if line.isdigit()), None)
    if code or rss is None:
        error = stderr_path.read_text(encoding="utf-8", errors="replace")[-2000:]
        raise RuntimeError(f"{label} exited {code}, peak RSS={rss}; {error}; logs: {name}")
    return dict(ms=milliseconds, rss_kib=rss, stdout=stdout_path, stderr=stderr_path)

def scan(label, corpus, database, expected_sources):
    result = measure(label, [cli, "scan", corpus, "--db", database])
    text = result["stdout"].read_text(encoding="utf-8")
    summary = re.search(r"discovered=(\d+) errors=(\d+)\s*$", text)
    if summary is None or tuple(map(int, summary.groups())) != (expected_sources, 0):
        raise RuntimeError(f"{label}: source count/errors mismatch; inspect {result['stdout']}")
    if result["stderr"].stat().st_size:
        raise RuntimeError(f"{label}: synthetic sources produced diagnostics; inspect {result['stderr']}")
    return result

def query(label, text, database):
    result = measure(label, [cli, "search", text, "--db", database])
    lines = result["stdout"].read_text(encoding="utf-8").splitlines()
    if not lines or not re.fullmatch(r"hits=\d+", lines[-1]):
        raise RuntimeError(f"Invalid query result: {result['stdout']}")
    result["hits"] = int(lines[-1][5:])
    # Ordering of equally ranked hits is not a logical database property.
    result["normalized_hits"] = sorted(lines[:-1])
    if (text == queries[-1]) != (result["hits"] == 0):
        raise RuntimeError(f"Unexpected positive/negative query result for {text!r}")
    return result

def readonly_db(path):
    if not path.is_file():
        raise RuntimeError(f"Missing database: {path}")
    return sqlite3.connect(path.as_uri() + "?mode=ro", uri=True)

def database_fingerprint(path):
    result = {}
    with readonly_db(path) as connection:
        if connection.execute("PRAGMA integrity_check").fetchone()[0] != "ok":
            raise RuntimeError("SQLite integrity_check failed")
        if connection.execute("PRAGMA foreign_key_check").fetchone() is not None:
            raise RuntimeError("SQLite foreign_key_check failed")
        tables = [row[0] for row in connection.execute(
            "SELECT name FROM sqlite_master WHERE type='table' AND name NOT LIKE 'sqlite_%' ORDER BY name")]
        for table in tables:
            quoted = '"' + table.replace('"', '""') + '"'
            names = [row[1] for row in connection.execute(f"PRAGMA table_info({quoted})")]
            # CAS revisions count successful commits, not logical source content.
            runtime_columns = {"checkpoints": {"revision"}}
            names = [name for name in names if name not in runtime_columns.get(table, set())]
            order = ",".join('"' + name.replace('"', '""') + '"' for name in names)
            digest = hashlib.sha256(json.dumps(names, separators=(",", ":")).encode())
            count = 0
            for record in connection.execute(f"SELECT {order} FROM {quoted} ORDER BY {order}"):
                digest.update(json.dumps(record, ensure_ascii=False, separators=(",", ":")).encode("utf-8") + b"\n")
                count += 1
            result[table] = dict(rows=count, sha256=digest.hexdigest())
    return result

def evidence_counts(path):
    with readonly_db(path) as connection:
        return dict(connection.execute("SELECT state,COUNT(*) FROM evidence GROUP BY state"))

def index_bytes(database):
    return sum(path.stat().st_size for path in [database, Path(str(database) + "-wal"), Path(str(database) + "-shm")] if path.exists())

def safe_child(parent, relative):
    path = (parent / relative).resolve()
    if path == parent or parent not in path.parents:
        raise RuntimeError(f"Manifest path escapes generated corpus: {relative}")
    return path

def apply_increment(dataset, manifest):
    corpus, packages = dataset / "corpus", dataset / "increment"
    actual = 0
    for item in manifest["appends"]:
        target, package = safe_child(corpus, item["target"]), safe_child(packages, item["package"])
        if target.stat().st_size != item["before_bytes"] or package.stat().st_size != item["package_bytes"]:
            raise RuntimeError("Increment input size does not match manifest")
        if item["mode"] == "jsonl_append":
            with target.open("ab") as out, package.open("rb") as source:
                shutil.copyfileobj(source, out, 1024 * 1024)
        elif item["mode"] == "json_array_append":
            original, append = target.read_bytes(), package.read_bytes()
            if not original.startswith(b"[\n") or not original.endswith(b"\n]\n") or not append.startswith(b"[\n") or not append.endswith(b"\n]\n"):
                raise RuntimeError("Cline array framing changed")
            rewritten = original[:-3] + b",\n" + append[2:]
            json.loads(rewritten)  # Validate before replacing this entirely synthetic fixture.
            temp = target.with_name(target.name + ".benchmark-tmp")
            with temp.open("xb") as out:
                out.write(rewritten)
            os.replace(temp, target)
        else:
            raise RuntimeError("Unknown increment mode")
        if target.stat().st_size != item["after_bytes"]:
            raise RuntimeError("Applied increment has the wrong byte size")
        actual += target.stat().st_size - item["before_bytes"]
    if actual != manifest["increment_bytes"] or actual != manifest["base_bytes"] // 100:
        raise RuntimeError("Increment is not exactly floor(base_bytes/100)")
    return actual

def display(value, decimals=2):
    if value is None or value == "":
        return "—"
    return f"{value:.{decimals}f}" if isinstance(value, float) else str(value).replace("|", "\\|").replace("\n", " ")

def atomic_text(path, text):
    temp = path.with_name(path.name + ".tmp")
    temp.write_text(text, encoding="utf-8")
    os.replace(temp, path)

def write_reports():
    report_csv = root / "build/benchmark-report.csv"
    temp_csv = report_csv.with_suffix(".csv.tmp")
    with temp_csv.open("w", newline="", encoding="utf-8") as stream:
        writer = csv.DictWriter(stream, fieldnames=columns, extrasaction="ignore")
        writer.writeheader()
        writer.writerows(rows)
    os.replace(temp_csv, report_csv)
    query_csv = root / "build/benchmark-query-latencies.csv"
    query_temp = query_csv.with_suffix(".csv.tmp")
    with query_temp.open("w", newline="", encoding="utf-8") as stream:
        writer = csv.DictWriter(stream, fieldnames=["size", "query", "iteration", "milliseconds", "peak_rss_kib", "hits"])
        writer.writeheader()
        writer.writerows(query_rows)
    os.replace(query_temp, query_csv)
    lines = ["# AgentTrace 合成语料压测报告", "", f"生成时间（UTC）：{started}", "",
             "所有输入均由独立 C++17 生成器产生，不包含真实用户会话；MB/GB 分别按 MiB/GiB 解释。", "",
             "## 测量口径", "",
             "- 冷建索引 = 新建空数据库后的首次全源扫描；未清理 Linux/WSL 的操作系统页缓存，语料刚生成后文件页可能已缓存。",
             "- 1% 增量 = 先在原路径追加 floor(base_bytes/100) 字节，再刷新全部来源；生成与应用追加包的时间不计入索引耗时。",
             "- CLI/桌面 JSONL 保留 inode 并追加，Cline JSON 数组按文档重写后由适配器全量重读；不得把整次增量时间称为只解析新增字节。",
             f"- 每个查询先预热 1 次，再测 {query_runs} 次；P50/P95 使用 nearest-rank，统计包含独立 CLI 启动、数据库打开与结果输出，非纯内核查询延迟。",
             "- 峰值 RSS 由 GNU /usr/bin/time 对每个 CLI 进程测得，单位 KiB；冷建/增量/全量重建分别记录，未将生成器或校验脚本内存混入。",
             "- 索引大小包括数据库本体及当时存在的 -wal/-shm；膨胀率分别以追加后全部语料和仅可索引来源日志为分母。",
             "- 一致性比较增量与同路径全量重建后业务表的排序行 SHA-256、行数、SQLite 完整性和外键检查；排除 checkpoints.revision 这一运行期 CAS 提交计数，并比较六组查询的命中集合；不比较物理数据库文件字节。",
             "", "## 环境与可复现参数", "", "```json", json.dumps(environment, ensure_ascii=False, indent=2), "```", "",
             "## 分档结果", "",
             "| 档位 | 状态 | 冷建 ms | 1% 增量 ms | 全量重建 ms | 查询 P50 ms | 查询 P95 ms | 冷建/增量 RSS MiB | 索引 MiB | 索引/全语料 | 逻辑/查询一致性 |",
             "|---|---|---:|---:|---:|---:|---:|---:|---:|---:|---|"]
    for row in rows:
        rss = "/".join(display(row.get(key, 0) / 1024) if row.get(key) is not None else "—"
                       for key in ["cold_peak_rss_kib", "increment_peak_rss_kib"])
        fields = [row["size"], row["status"], row.get("cold_build_ms"), row.get("increment_1pct_ms"),
                  row.get("rebuild_ms"), row.get("query_p50_ms"), row.get("query_p95_ms"), rss,
                  row["index_bytes"] / 1048576 if "index_bytes" in row else None,
                  row.get("index_to_corpus_ratio"),
                  f"{row.get('logical_consistency', '—')}/{row.get('query_consistency', '—')}"]
        lines.append("| " + " | ".join(display(value) for value in fields) + " |")
    lines += ["", "## 每种查询（追加后索引，端到端进程延迟）", "",
              "| 档位 | 查询 | 样本数 | P50 ms | P95 ms | 最大 RSS MiB |", "|---|---|---:|---:|---:|---:|"]
    for size in sizes:
        for text in queries:
            selected = [record for record in query_rows if record["size"] == size and record["query"] == text]
            if not selected:
                continue
            samples = [record["milliseconds"] for record in selected]
            fields = [size, text, len(samples), percentile(samples, .5), percentile(samples, .95),
                      max(record["peak_rss_kib"] for record in selected) / 1024]
            lines.append("| " + " | ".join(display(value) for value in fields) + " |")
    lines += ["", "## 原始证据与限制", "",
              f"- 原始标准输出/错误、逐进程 RSS、环境、语料清单和逐表一致性摘要：`{run_root.relative_to(root)}`。",
              "- 汇总 CSV：`build/benchmark-report.csv`；逐查询 CSV：`build/benchmark-query-latencies.csv`。",
              f"- 保留生成语料及两个数据库：{'是' if keep_data else '否；成功档位自动清理，失败档位保留'}；可用 BENCH_KEEP_DATA=1 保留下一次运行。",
              "- 合成文本、固定中文词比例和分片分布不能代表所有真实插件版本或用户负载；1GB 档位是否完成以本表状态为准。",
              "- 性能数字只适用于本次环境、版本、参数和测量口径；未运行项目保持 pending，失败不填造数字。"]
    for row in rows:
        if row.get("error"):
            lines.append(f"- {row['size']} 失败原因：{display(row['error'])}")
    atomic_text(root / "build/benchmark-report.md", "\n".join(lines) + "\n")

help_text = small_command([str(cli), "--help"])
if "scan <root>" not in help_text or "search <query>" not in help_text:
    for row in rows:
        row.update(status="blocked", error="Integrated CLI scan/search interface is not available; finish Wave 2 integration first")
    write_reports()
    raise SystemExit("Wave 2 CLI is not integrated; see build/benchmark-report.md")

write_reports()
failed = False
for number, row in enumerate(rows):
    size = row["size"]
    dataset = run_root / "data" / f"{number:02d}-{size}"
    dataset.parent.mkdir(exist_ok=True)
    row["status"] = "running"
    write_reports()
    try:
        print(f"[{size}] generate deterministic synthetic corpus", flush=True)
        measure(f"{number}-generate", [run_root / "bench_gen", "--out", dataset, "--size", size, "--seed", seed])
        manifest = json.loads((dataset / "manifest.json").read_text(encoding="utf-8"))
        if not manifest["synthetic_only"]:
            raise RuntimeError("Refusing a non-synthetic corpus")
        corpus = dataset / "corpus"
        actual_base = sum(path.stat().st_size for path in corpus.rglob("*") if path.is_file())
        if actual_base != manifest["base_bytes"]:
            raise RuntimeError("Corpus byte count differs from manifest")
        shutil.copyfile(dataset / "manifest.json", run_root / f"{number}-corpus-manifest.json")
        row.update(base_bytes=actual_base, increment_bytes=manifest["increment_bytes"],
                   increment_percent=manifest["increment_bytes"] * 100 / actual_base,
                   sources=len(manifest["sources"]), base_turns=manifest["base_stats"]["user_turns"])
        incremental_db, rebuild_db = dataset / "index-incremental.sqlite3", dataset / "index-rebuild.sqlite3"
        print(f"[{size}] cold build of {row['sources']} sources", flush=True)
        cold = scan(f"{number}-cold", corpus, incremental_db, row["sources"])
        row.update(cold_build_ms=cold["ms"], cold_peak_rss_kib=cold["rss_kib"])
        counts = evidence_counts(incremental_db)
        for state in manifest["primary_evidence_states"] + manifest["additional_evidence_states"]:
            if counts.get(state, 0) < 1:
                raise RuntimeError(f"Expected evidence state missing from index: {state}")
        apply_increment(dataset, manifest)
        print(f"[{size}] refresh after exact 1% source append", flush=True)
        increment = scan(f"{number}-increment", corpus, incremental_db, row["sources"])
        row.update(increment_1pct_ms=increment["ms"], increment_peak_rss_kib=increment["rss_kib"], index_bytes=index_bytes(incremental_db))
        row["index_to_corpus_ratio"] = row["index_bytes"] / (actual_base + manifest["increment_bytes"])
        row["index_to_source_logs_ratio"] = row["index_bytes"] / (manifest["source_log_bytes"] + manifest["increment_bytes"])
        incremental_fingerprint = database_fingerprint(incremental_db)
        expected_queries = {}
        for text in queries:
            expected_queries[text] = query(f"{number}-warmup", text, incremental_db)
        for iteration in range(query_runs):
            # Rotate order so one term is not always measured immediately after warmup.
            order = queries[iteration % len(queries):] + queries[:iteration % len(queries)]
            for text in order:
                result = query(f"{number}-query", text, incremental_db)
                if result["normalized_hits"] != expected_queries[text]["normalized_hits"]:
                    raise RuntimeError("Repeated query results changed without a source update")
                query_rows.append(dict(size=size, query=text, iteration=iteration + 1,
                                       milliseconds=result["ms"], peak_rss_kib=result["rss_kib"], hits=result["hits"]))
        selected = [record for record in query_rows if record["size"] == size]
        samples = [record["milliseconds"] for record in selected]
        row.update(query_p50_ms=percentile(samples, .5), query_p95_ms=percentile(samples, .95),
                   query_peak_rss_kib=max(record["peak_rss_kib"] for record in selected))
        print(f"[{size}] independent rebuild and full logical consistency check", flush=True)
        rebuild = scan(f"{number}-rebuild", corpus, rebuild_db, row["sources"])
        row.update(rebuild_ms=rebuild["ms"], rebuild_peak_rss_kib=rebuild["rss_kib"])
        rebuild_fingerprint = database_fingerprint(rebuild_db)
        row["logical_consistency"] = "PASS" if incremental_fingerprint == rebuild_fingerprint else "FAIL"
        query_equal = True
        for text in queries:
            result = query(f"{number}-verify", text, rebuild_db)
            query_equal &= result["normalized_hits"] == expected_queries[text]["normalized_hits"]
        row["query_consistency"] = "PASS" if query_equal else "FAIL"
        detail = dict(incremental=incremental_fingerprint, rebuilt=rebuild_fingerprint,
                      evidence_before_increment=counts, evidence_after_increment=evidence_counts(incremental_db),
                      logical_consistency=row["logical_consistency"], query_consistency=row["query_consistency"])
        (run_root / f"{number}-consistency.json").write_text(json.dumps(detail, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
        if row["logical_consistency"] != "PASS" or not query_equal:
            raise RuntimeError("Incremental/full rebuild consistency mismatch; inspect the per-table digest report")
        row["status"] = "passed"
        if not keep_data:
            resolved = dataset.resolve()
            if dataset.is_symlink() or run_root not in resolved.parents or resolved.parent != run_root / "data":
                raise RuntimeError("Refusing cleanup outside this run's generated data directory")
            shutil.rmtree(dataset)
        print(f"[{size}] PASS cold={row['cold_build_ms']:.2f}ms increment={row['increment_1pct_ms']:.2f}ms P95={row['query_p95_ms']:.2f}ms", flush=True)
    except Exception as error:
        failed = True
        row.update(status="failed", error=str(error))
        print(f"[{size}] FAILED: {error}", file=sys.stderr, flush=True)
    finally:
        write_reports()
    if failed:
        break
print(f"Markdown report: {root / 'build/benchmark-report.md'}", flush=True)
print(f"Summary CSV: {root / 'build/benchmark-report.csv'}", flush=True)
raise SystemExit(1 if failed else 0)
PY
