#!/usr/bin/env bash
set -euo pipefail
PATCH_DIR="/mnt/d/myprojects/3pro/ag-work/turnipmetal/patches"
DIR="$HOME/unixnu-opd2513/ag-work/turnipmetal/repo"
COMMIT="13d1782c909ceb9c2be45ab45d6e3fd8f5826193"

mkdir -p "$(dirname "$DIR")"
if [ ! -d "$DIR/.git" ]; then
    git clone --filter=blob:none --no-checkout https://github.com/yzddmr6/TurnipMetal.git "$DIR"
fi
git -C "$DIR" fetch --depth 1 origin "$COMMIT"
git -C "$DIR" checkout --force "$COMMIT"
git -C "$DIR" reset --hard
git -C "$DIR" clean -fd

while IFS= read -r p || [ -n "$p" ]; do
    p="${p%$'\r'}"
    [ -z "$p" ] && continue
    echo "APPLY $p"
    patch --batch --forward --fuzz=0 -p1 -d "$DIR" -i "$PATCH_DIR/$p"
done < "$PATCH_DIR/series"

echo "=== PINS ==="
for f in "$DIR"/pins/*.toml; do
    echo "--- $(basename "$f") ---"
    cat "$f"
done
echo "=== TOOLS ==="
ls -la "$DIR/tools"
