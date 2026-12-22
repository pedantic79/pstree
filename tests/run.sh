#!/bin/bash
# Compare pstree's output on the tree from mktree.sh with psmisc's.
#
#   tests/run.sh ./pstree           check against tests/expected/
#   tests/run.sh pstree --record    rewrite tests/expected/; run this on
#                                   Linux with psmisc's pstree (see record.sh)
#
# Output is normalized before comparing: numbers become N and the current
# user name becomes USER, since PIDs and users differ between machines.

set -u

pstree=$1
mode=${2:-check}
dir=$(cd "$(dirname "$0")" && pwd)
user=$(id -un)

kill_tree() {
    local child

    for child in $(pgrep -P "$1"); do
        kill_tree "$child"
    done
    kill "$1" 2>/dev/null
}

normalize() {
    sed -E -e 's/[0-9]+/N/g' -e "s/([(,])$user([),])/\\1USER\\2/g"
}

root=$("$dir/mktree.sh")
trap 'kill_tree "$root"' EXIT
sleep 1

mkdir -p "$dir/expected"
failed=0
total=0

while IFS= read -r line; do
    case $line in '#'* | '') continue ;; esac

    name=${line%%:*}
    read -r -a opts <<< "${line#*:}"
    loose=0
    if [[ $name == '~'* ]]; then
        loose=1
        name=${name#\~}
    fi
    expected="$dir/expected/$name.txt"
    total=$((total + 1))

    actual=$(COLUMNS=60 "$pstree" ${opts[@]+"${opts[@]}"} "$root" | normalize)

    if [[ $mode == --record ]]; then
        printf '%s\n' "$actual" > "$expected"
        echo "recorded $name"
        continue
    fi

    want=$(cat "$expected")
    if ((loose)); then
        actual=$(tr -s ' ' <<< "$actual")
        want=$(tr -s ' ' <<< "$want")
    fi

    if [[ $actual == "$want" ]]; then
        echo "ok   $name"
    else
        echo "FAIL $name (pstree ${opts[*]+${opts[*]}})"
        diff -u <(printf '%s\n' "$want") <(printf '%s\n' "$actual") | sed 's/^/     /'
        failed=$((failed + 1))
    fi
done < "$dir/cases.txt"

if [[ $mode != --record ]]; then
    echo "$((total - failed))/$total passed"
    ((failed == 0))
fi
