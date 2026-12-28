#!/usr/bin/env bash
# Builds the WebAssembly version into build-web/site (needs emsdk activated).
set -euo pipefail
cd "$(dirname "$0")/.."
emcmake cmake -B build-web -S . -DCMAKE_BUILD_TYPE=Release
cmake --build build-web -j"$(nproc)"
rm -rf build-web/site
mkdir -p build-web/site
cp build-web/index.html build-web/index.js build-web/index.wasm build-web/site/
cp -r web/vendor build-web/site/vendor
touch build-web/site/.nojekyll
python3 tools/gen_library.py songs build-web/site
