#!/usr/bin/env bash
# Builds a fully static `coreflow` and packs it, with Guide.md, examples, libraries and configs,
# into dist/coreflow-<version>-<os>-<arch>.tar.gz (+ .sha256).
#
#   scripts/package_release.sh            # JOBS=2 by default
#   JOBS=8 scripts/package_release.sh
#   BUILD_DIR=/tmp/cf-static scripts/package_release.sh
#
# Nothing is committed or published; dist/ and the build directory are git-ignored.
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BUILD_DIR="${BUILD_DIR:-$ROOT/build/release-static}"
DIST_DIR="${DIST_DIR:-$ROOT/dist}"
JOBS="${JOBS:-2}"

VERSION="$(sed -n 's/^ *VERSION \([0-9][0-9.]*\).*/\1/p' "$ROOT/CMakeLists.txt" | head -1)"
OS="$(uname -s | tr '[:upper:]' '[:lower:]')"
ARCH="$(uname -m)"
NAME="coreflow-${VERSION}-${OS}-${ARCH}"
STAGE="$DIST_DIR/$NAME"

echo "==> configuring static Release build in $BUILD_DIR"
cmake -S "$ROOT" -B "$BUILD_DIR" -G Ninja \
  -DCMAKE_BUILD_TYPE=Release \
  -DCOREFLOW_BUILD_TESTS=OFF \
  -DCOREFLOW_BUILD_BENCHMARKS=OFF \
  -DCOREFLOW_ENABLE_SANITIZERS=OFF \
  -DCMAKE_EXE_LINKER_FLAGS="-static"

echo "==> building (-j$JOBS)"
cmake --build "$BUILD_DIR" --target coreflow -j "$JOBS"

BIN="$BUILD_DIR/app/coreflow"
if ldd "$BIN" >/dev/null 2>&1; then
  echo "error: $BIN is not statically linked:" >&2
  ldd "$BIN" >&2
  exit 1
fi

echo "==> assembling $STAGE"
rm -rf "$STAGE"
mkdir -p "$STAGE/bin"
install -m 755 "$BIN" "$STAGE/bin/coreflow"
strip "$STAGE/bin/coreflow" || true
cp -r "$ROOT/examples" "$ROOT/libraries" "$ROOT/configs" "$STAGE/"
cp "$ROOT/packaging/Guide.md" "$ROOT/README.md" "$ROOT/LICENSE" "$STAGE/"

{
  echo "CoreFlow $VERSION"
  echo "built:    $(date -u +%Y-%m-%dT%H:%M:%SZ)"
  echo "platform: $OS $ARCH (statically linked, no runtime dependencies)"
  echo "compiler: $(c++ --version | head -1)"
  echo "commit:   $(git -C "$ROOT" rev-parse --short HEAD 2>/dev/null || echo unknown)"
} > "$STAGE/BUILD_INFO.txt"

echo "==> smoke test of the packaged binary"
"$STAGE/bin/coreflow" --version
SMOKE="$(mktemp -d)"
trap 'rm -rf "$SMOKE"' EXIT
(cd "$STAGE" && ./bin/coreflow synth examples/full_adder.v --output "$SMOKE/fa" --no-graphs -q) | grep -q "PROVEN_EQUIVALENT"
(cd "$STAGE" && ./bin/coreflow synth --config configs/full_adder.yaml --output "$SMOKE/cfg" --no-graphs -q) >/dev/null
echo "    synth + verification OK"

echo "==> creating archive"
mkdir -p "$DIST_DIR"
tar -C "$DIST_DIR" -czf "$DIST_DIR/$NAME.tar.gz" "$NAME"
(cd "$DIST_DIR" && sha256sum "$NAME.tar.gz" > "$NAME.tar.gz.sha256")
echo
ls -lh "$DIST_DIR/$NAME.tar.gz"
cat "$DIST_DIR/$NAME.tar.gz.sha256"
