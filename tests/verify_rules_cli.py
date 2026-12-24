"""Cross-platform CLI RuleSync acceptance; all files are synthetic and temporary."""
import pathlib
import re
import subprocess
import sys
import tempfile

cli = pathlib.Path(sys.argv[1]).resolve()
checks = 0
def call(*args, ok=True):
    global checks
    result = subprocess.run([str(cli), *map(str, args)], capture_output=True, text=True, encoding="utf-8")
    checks += 1
    if (result.returncode == 0) != ok:
        raise RuntimeError(f"Unexpected rules CLI exit: {args}\n{result.stdout}\n{result.stderr}")
    return result.stdout

with tempfile.TemporaryDirectory(prefix="agenttrace-rules-cli-") as temporary:
    root = pathlib.Path(temporary)
    project, state = root / "project", root / "state"
    project.mkdir()
    a, b = project / "AGENTS.md", project / "CLAUDE.md"
    a.write_text("manual A\n", encoding="utf-8")
    b.write_text("manual B\n", encoding="utf-8")
    call("rules", "discover", "--root", project, "--state-dir", state)
    text = call("rules", "plan", "--root", project, "--target", a, "--text", "Use C++17.", "--state-dir", state)
    token = re.search(r"^plan_token=([0-9a-f]{64})$", text, re.M).group(1)
    call("rules", "apply", "--plan-token", token, "--state-dir", state, ok=False)
    result = call("rules", "apply", "--plan-token", token, "--confirm", "--state-dir", state)
    batch = re.search(r"^batch_id=(.+)$", result, re.M).group(1)
    assert "AGENTTRACE:BEGIN" in a.read_text(encoding="utf-8")
    assert b.read_text(encoding="utf-8") == "manual B\n"
    reverse = call("rules", "restore", "--batch", batch, "--state-dir", state)
    reverse_token = re.search(r"^plan_token=([0-9a-f]{64})$", reverse, re.M).group(1)
    applied_bytes = a.read_bytes()
    rejected = call("rules", "apply", "--plan-token", reverse_token, "--confirm", "--state-dir", state, ok=False)
    assert a.read_bytes() == applied_bytes, "apply must refuse a restore token before any write"
    call("rules", "restore", "--batch", "wrong-batch", "--plan-token", reverse_token, "--confirm", "--state-dir", state, ok=False)
    assert a.read_bytes() == applied_bytes
    a.write_text("external concurrent edit\n", encoding="utf-8")
    call("rules", "restore", "--batch", batch, "--plan-token", reverse_token, "--confirm", "--state-dir", state, ok=False)
    assert a.read_text(encoding="utf-8") == "external concurrent edit\n"
    # Put the exact applied state back, then confirm the previously cached reverse snapshot.
    cached = __import__("json").loads((state / "rules" / "cli-plans" / (token + ".json")).read_text(encoding="utf-8"))
    a.write_text(cached["files"][0]["after_bytes"], encoding="utf-8", newline="")
    call("rules", "restore", "--batch", batch, "--plan-token", reverse_token, "--confirm", "--state-dir", state)
    assert a.read_text(encoding="utf-8") == "manual A\n"
    call("rules", "recover", "--state-dir", state)
    source = root / "source"
    source.mkdir()
    (source / "transcript.jsonl").write_text('{"role":"user","content":"synthetic"}\n', encoding="utf-8")
    protected = source / "AGENTS.md"
    protected.write_text("source sentinel", encoding="utf-8")
    call("scan", source, "--db", state / "index.sqlite3")
    call("rules", "plan", "--root", source, "--target", protected, "--text", "forbidden", "--state-dir", state, ok=False)
    assert protected.read_text(encoding="utf-8") == "source sentinel"
    assert not (source / "rules_journal").exists()
    empty = root / "empty-source"
    empty.mkdir()
    call("scan", str(empty) + "/", "--db", state / "index.sqlite3")
    # The authorization was persisted despite having no recognized sessions.
    empty_sentinel = empty / "AGENTS.md"
    empty_sentinel.write_text("empty source sentinel", encoding="utf-8")
    call("rules", "plan", "--root", empty, "--target", empty_sentinel, "--text", "forbidden", "--state-dir", state, ok=False)
    assert empty_sentinel.read_text(encoding="utf-8") == "empty source sentinel"
print(f"PASS rules_cli subprocess_checks={checks} cached previews, confirmation, source guard and restore")
