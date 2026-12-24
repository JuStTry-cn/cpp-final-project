#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
sha256sum --quiet -c third_party/SHA256SUMS
cmake --preset win64-mingw
cmake --build --preset win64-mingw
build=$PWD/build/win64-mingw
version=$(sed -n 's/^CMAKE_PROJECT_VERSION:STATIC=//p' "$build/CMakeCache.txt")
[[ $version =~ ^[0-9]+\.[0-9]+\.[0-9]+$ ]]
stage="$build/stage"
cmake --install "$build" --prefix "$stage"
for exe in "$stage/AgentTrace.exe" "$stage/agenttrace_cli.exe" "$build/agenttrace_tests.exe"; do
  echo "Checking imports: $(basename "$exe")"
  imports=$(x86_64-w64-mingw32-objdump -p "$exe" | awk '/DLL Name:/{print tolower($3)}')
  [[ -n $imports ]]
  for dll in $imports; do
    case "$dll" in
      kernel32.dll|msvcrt.dll|shell32.dll|user32.dll|gdi32.dll|imm32.dll|d3d11.dll|d3dcompiler_47.dll|dxgi.dll|dwmapi.dll|ole32.dll|comdlg32.dll|advapi32.dll) echo "  $dll" ;;
      *) echo "Unexpected import: $dll" >&2; exit 1 ;;
    esac
  done
done
mkdir -p dist
output="$PWD/dist/AgentTrace-$version-win64-Setup.exe"
makensis -V3 "-DVERSION=$version" "-DSTAGE=$stage" "-DOUTPUT=$output" packaging/windows/installer.nsi
sha256sum "$output"
