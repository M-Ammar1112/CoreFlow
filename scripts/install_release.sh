#!/usr/bin/env bash
# Installs dist/coreflow-<ver>-<os>-<arch>.tar.gz into a tools directory, keeping every release.
#   sudo scripts/install_release.sh [TOOLS_DIR=/tools]
# Layout:  TOOLS/releases/<YYYY-MM-DD_HHMM>/coreflow-<ver>-<os>-<arch>/   (kept, never deleted)
#          TOOLS/current/coreflow  -> the newest release directory
#          TOOLS/coreflow          -> TOOLS/current/coreflow            (so TOOLS/coreflow/bin stays on PATH)
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
TOOLS="${1:-/tools}"
TAR="$(ls -t "$ROOT"/dist/coreflow-*-linux-*.tar.gz | head -1)"
OWNER="${SUDO_USER:-$(id -un)}"
STAMP="$(date +%F_%H%M)"

mkdir -p "$TOOLS/releases" "$TOOLS/current"

# one-time migration of an old unversioned install (a real directory) into releases/<its date>/
for old in "$TOOLS"/coreflow-*-linux-*; do
  [ -d "$old" ] && [ ! -L "$old" ] || continue
  ostamp="$(date -r "$old" +%F_%H%M)"
  mkdir -p "$TOOLS/releases/$ostamp-previous"
  mv "$old" "$TOOLS/releases/$ostamp-previous/"
  echo "kept previous release as $TOOLS/releases/$ostamp-previous/$(basename "$old")"
done

REL="$TOOLS/releases/$STAMP"
mkdir -p "$REL"
tar -xzf "$TAR" -C "$REL"
DIR="$REL/$(ls "$REL" | head -1)"
"$DIR/bin/coreflow" --version

ln -sfn "$DIR" "$TOOLS/current/coreflow"
# replace the old top-level link (symlink or nothing); refuse to clobber a real directory
if [ -e "$TOOLS/coreflow" ] && [ ! -L "$TOOLS/coreflow" ]; then
  echo "warning: $TOOLS/coreflow is a real directory, not touching it" >&2
else
  ln -sfn "$TOOLS/current/coreflow" "$TOOLS/coreflow"
fi
chown -R "$OWNER" "$TOOLS/releases" "$TOOLS/current" 2>/dev/null || true
echo "installed $(basename "$TAR") -> $DIR"
echo "current -> $(readlink -f "$TOOLS/current/coreflow")"
