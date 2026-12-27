#!/bin/bash
# checks that every layer of src/ includes only itself and the layers below it.
# the order is the layer table of docs/design.md 3.2, top first. app and server are both
# assembly roots: neither includes the other
# usage: tools/check_layers.sh [project_root]
set -u
ROOT="${1:-.}"
LAYERS="app server component sensor pipeline source encoder storage network protocol config model core util"

rank() {
    local index=0
    for layer in $LAYERS; do
        if [ "$layer" = "$1" ]; then
            echo "$index"
            return
        fi
        index=$((index + 1))
    done
    echo -1
}

# layers that share a row of the table may include each other
group() {
    case "$1" in
        app | server) echo 0 ;;
        encoder | storage) echo 6 ;;
        core | util) echo 12 ;;
        *) rank "$1" ;;
    esac
}

violations=0
while IFS= read -r line; do
    file="${line%%:*}"
    included="${line#*\"}"
    included="${included%%/*}"
    from="${file#"$ROOT"/src/}"
    from="${from%%/*}"
    from_rank=$(group "$from")
    to_rank=$(group "$included")
    if [ "$from_rank" -lt 0 ] || [ "$to_rank" -lt 0 ]; then
        continue
    fi
    if [ "$from" != "$included" ] && { [ "$to_rank" -lt "$from_rank" ] || { [ "$from_rank" -eq 0 ] && [ "$to_rank" -eq 0 ]; }; }; then
        echo "$line: [LAYER] $from includes the upper layer $included"
        violations=$((violations + 1))
    fi
done < <(grep -rn --include='*.h' --include='*.cpp' -E '^#include "[a-z]+/' "$ROOT/src")

if [ "$violations" -gt 0 ]; then
    echo "layers: $violations violation(s)"
    exit 1
fi
echo "layers: pass"
