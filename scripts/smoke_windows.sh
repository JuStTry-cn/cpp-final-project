#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
build=build/win64-mingw
version=$(sed -n 's/^CMAKE_PROJECT_VERSION:STATIC=//p' "$build/CMakeCache.txt")
[[ $version =~ ^[0-9]+\.[0-9]+\.[0-9]+$ ]]
win_temp=$(powershell.exe -NoProfile -NonInteractive -Command '[Console]::OutputEncoding = [Text.Encoding]::UTF8; [IO.Path]::GetTempPath()' | tr -d '\r')
sandbox=$(mktemp -d "$(wslpath -u "$win_temp")/AgentTrace-Smoke-XXXXXXXX")
cp "$build"/{agenttrace_tests,agenttrace_cli,AgentTrace}.exe "dist/AgentTrace-$version-win64-Setup.exe" scripts/smoke_windows.ps1 "$sandbox/"
cp -R tests/fixtures "$sandbox/fixtures"
cd "$sandbox"
echo "Windows TEMP: $(wslpath -w "$sandbox")"
powershell.exe -NoProfile -NonInteractive -ExecutionPolicy RemoteSigned -File ./smoke_windows.ps1 -VersionText "$version" 2>&1 | tee smoke-windows.log
