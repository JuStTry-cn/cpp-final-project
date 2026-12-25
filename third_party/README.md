# Pinned sources (vendored for offline builds)

No build-time download. From the repository root: `sha256sum -c third_party/SHA256SUMS`.

* SQLite 3.55.0: https://www.sqlite.org/2026/sqlite-amalgamation-3550000.zip (sqlite3.c and sqlite3.h).
  Official download page SHA3-256 `d1ae05ff834bde94ce8d795034d3727ea12fae09711b96703539ba580b824214` verified before extraction.
* https://github.com/nlohmann/json tag v3.12.0 `55f93686c01528224f448c19128836e7df245f72`: single_include/nlohmann/json.hpp and LICENSE.MIT.
* https://github.com/ocornut/imgui tag v1.91.9b `f5befd2d29e66809cd1110a152e375a7f1981f06`: four core translation units, core headers including stb, Win32/DX11 backends and LICENSE.txt.
* https://github.com/okdshin/PicoSHA2 `161cb3fc4170fa7a3eca9e582cebd27cc4d1fe29`: picosha2.h and LICENSE.
* https://github.com/facebook/zstd tag v1.5.7 `f8745da6ff1ad1e7bab384bd1f9d742439278e99` (BSD-3-Clause).
  Source: `https://codeload.github.com/facebook/zstd/tar.gz/refs/tags/v1.5.7`,
  SHA-256 `37d7284556b20954e56e1ca85b80226768902e2edabd3b649e9e72c0c9012ee3`.
  Check the archive SHA-256 and `gzip -dc zstd.tar.gz | git get-tar-commit-id`.
  From the extracted tree run `(cd build/single_file_libs && ./create_single_file_decoder.sh)`
  with Python >= 3.8 (upstream combine.py). Copy `build/single_file_libs/zstddeclib.c`,
  `lib/zstd.h`, `lib/zstd_errors.h` and `LICENSE` unchanged into `third_party/zstd/`.
  No compressor, external DLL or generation step is needed to build or run the tests.

The original GitHub files (excluding the Zstd archive described above) were compared byte-for-byte via Git blob IDs from the corresponding GitHub trees before generating the local SHA-256 inventory. For updates, recheck upstream, refresh licenses in THIRD_PARTY_NOTICES.txt, regenerate the manifest from the five dependency directories, and run both test suites. Do not normalize line endings of vendored files.
