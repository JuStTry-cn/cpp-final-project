"""Optional CLI end-to-end smoke using only synthetic fixtures (Python standard library)."""
import hashlib
import pathlib
import re
import sqlite3
import subprocess
import sys
import tempfile

cli = pathlib.Path(sys.argv[1]).resolve()
fixtures = pathlib.Path(__file__).resolve().parent
checks = 0

def run(*args):
    global checks
    result = subprocess.run([str(cli), *map(str, args)], text=True, encoding="utf-8", capture_output=True)
    if result.returncode:
        raise RuntimeError(f"CLI failed ({result.returncode}): {args}\n{result.stdout}\n{result.stderr}")
    checks += 1
    return result.stdout, result.stderr

def reject(*args):
    global checks
    result = subprocess.run([str(cli), *map(str, args)], text=True, encoding="utf-8", capture_output=True)
    assert result.returncode != 0, f"Command unexpectedly accepted: {args}"
    checks += 1
    return result.stderr

assert "AgentTrace" in run("--version")[0]
assert "scan <root>" in run("--help")[0]
assert "PASS" in run("self-check")[0]
before = {p: hashlib.sha256(p.read_bytes()).hexdigest() for p in fixtures.rglob("*") if p.is_file()}
with tempfile.TemporaryDirectory(prefix="agenttrace-cli-") as temporary:
    root = pathlib.Path(temporary)
    db = root / "private-state" / "index.sqlite3"
    assert "discovered=4 errors=0" in run("scan", fixtures, "--db", db)[0]
    for text in ("显存", "矩阵"):
        output, _ = run("search", text, "--db", db)
        assert "hits=0" not in output
    located, _ = run("locate", "--db", db)
    lines = located.splitlines()
    sid = next(line.split("\t")[0].removeprefix("session=") for line in lines if "\tnative_id=A\t" in line)
    imported = next(line.split("\t")[0].removeprefix("session=") for line in lines if "\tnative_id=copilot-synthetic\t" in line)
    assert "imported=1" in next(line for line in lines if "native_id=copilot-synthetic" in line)
    assert sid in run("locate", "--db", db, "--session", sid)[0]
    trace, _ = run("trace", "/synthetic/course/report.md", "--db", db)
    for state in ("WriteSucceeded", "Mentioned", "WriteFailed", "Read", "CandidateDeliverable=1"):
        assert state in trace
    file_key = re.search(r"file_key=(file:[a-f0-9]+)", trace).group(1)
    assert "tagged" in run("tag", file_key, "final", "--db", db)[0]
    preview_path = root / "preview-must-not-exist.md"
    preview, diagnostics = run("export", "--session", imported, "--turns", "2", "--db", db, "--preview", "--out", preview_path)
    assert not preview_path.exists()
    assert "redactions=3" in diagnostics
    for secret in ("sk-syntheticSECRET123", "syntheticToken123", "syntheticKey123"):
        assert secret not in preview
    output = root / "redacted.md"
    run("export", "--session", imported, "--turns", "1,2", "--db", db, "--out", output)
    assert "[REDACTED]" in output.read_text(encoding="utf-8")
    assert "EXPORT_PROTECTED_" in reject("export", "--session", imported, "--all", "--db", db, "--out", db)
    assert "EXPORT_PROTECTED_ROOT" in reject("export", "--session", imported, "--all", "--db", db, "--out", fixtures / "desktop" / "scratch" / "process.txt")
    connection = sqlite3.connect(db)
    count_before = connection.execute("SELECT count(*) FROM events").fetchone()[0]
    run("import", fixtures / "cli.jsonl", "--kind", "cli", "--db", db)
    run("scan", fixtures, "--db", db)
    assert connection.execute("SELECT count(*) FROM events").fetchone()[0] == count_before
    assert connection.execute("PRAGMA foreign_key_check").fetchall() == []
    connection.close()
    benchmark, _ = run("bench", "--db", root / "bench.sqlite3", "--size-mb", "1")
    assert "synthetic_only=1" in benchmark
    assert float(re.search(r"query_p95_ms=([0-9.]+)", benchmark).group(1)) < 1000
    print(benchmark.strip())
after = {p: hashlib.sha256(p.read_bytes()).hexdigest() for p in before}
assert before == after, "Source fixture was modified"
print(f"PASS cli_e2e subprocess_checks={checks} source_hashes_preserved={len(before)}")

