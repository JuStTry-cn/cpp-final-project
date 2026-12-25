# AgentTrace synthetic fixtures

These files contain invented coursework conversations, paths and fake tokens only. No private conversation directories were accessed. The optional school_fixtures_seed.json at the supplied exact path was unavailable.

desktop/transcript.jsonl covers A successful write, B mention only, C failed write and D another successful edit of the same pathname, read evidence and an unmatched write call. All four sessions intentionally reuse the same call ID to expose cross-session pairing bugs. scratch and artifacts files represent directory inventory only.
cline/task/api_conversation_history.json covers Anthropic tool results and legacy Cline XML read results without creating extra user turns.
copilot-export.json is an imported VS Code requests/response document containing fake secrets for redaction checks.
cli.jsonl is a Codex-shaped stream with session metadata and tool calls.

Optional CLI acceptance (Python 3.9+, standard library): python3 tests/fixtures/verify_cli.py build/linux-relwithdebinfo/agenttrace_cli. On Windows, copy fixtures beside the test executable and set AGENTTRACE_FIXTURES to that local directory when running agenttrace_tests.exe; the source fixture hashes must remain unchanged. CMake defines the source fixture path for Linux tests.


`zstd/` contains synthetic Zstandard v1.5.7 frames with checksums. The `.frame`
extension keeps them out of ordinary discovery until copied into test directories.
To regenerate from this directory using the upstream v1.5.7 CLI (not required for tests):

```sh
zstd -q -3 -c zstd/rollout.txt > zstd/rollout.frame
head -c 1048576 /dev/zero | zstd -q -3 -c > zstd/zeros.frame
```

`zeros.frame` expands to 1 MiB. Tests concatenate 65 copies to check the cumulative
64 MiB output limit without allocating a 65 MiB input or linking a compressor.
