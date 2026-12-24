# Pinned sources (unmodified byte copies)

No build-time download. From the repository root: `sha256sum -c third_party/SHA256SUMS`.

* SQLite 3.55.0: https://www.sqlite.org/2026/sqlite-amalgamation-3550000.zip (sqlite3.c and sqlite3.h).
  Official download page SHA3-256 `d1ae05ff834bde94ce8d795034d3727ea12fae09711b96703539ba580b824214` verified before extraction.
* https://github.com/nlohmann/json tag v3.12.0 `55f93686c01528224f448c19128836e7df245f72`: single_include/nlohmann/json.hpp and LICENSE.MIT.
* https://github.com/ocornut/imgui tag v1.91.9b `f5befd2d29e66809cd1110a152e375a7f1981f06`: four core translation units, core headers including stb, Win32/DX11 backends and LICENSE.txt.
* https://github.com/okdshin/PicoSHA2 `161cb3fc4170fa7a3eca9e582cebd27cc4d1fe29`: picosha2.h and LICENSE.

GitHub files were compared byte-for-byte via Git blob IDs from the corresponding GitHub trees before generating the local SHA-256 inventory. For updates, recheck upstream, refresh licenses in THIRD_PARTY_NOTICES.txt, regenerate the manifest from the four dependency directories, and run both test suites. Do not normalize line endings of vendored files.
