#!/bin/bash
# Check -x (--hide-apple) and -X (--show-apple), which cancels it.
# psmisc has neither option, so these checks
# don't use tests/expected/ except to show that -x leaves a tree with no
# Apple processes alone. The rest run on the live system: launchd,
# configd, Finder and the Dock are on every Mac with someone logged in,
# and the test makes its own small tree.
#
#   tests/hide-apple.sh ./pstree

set -u

pstree=$(cd "$(dirname "$1")" && pwd)/$(basename "$1")
dir=$(cd "$(dirname "$0")" && pwd)
failed=0
total=0

kill_tree() {
    local child

    for child in $(pgrep -P "$1"); do
        kill_tree "$child"
    done
    kill "$1" 2>/dev/null
}

# check NAME WANT ACTUAL
check() {
    total=$((total + 1))
    if [[ $3 == "$2" ]]; then
        echo "ok   $1"
    else
        echo "FAIL $1"
        diff -u <(printf '%s\n' "$2") <(printf '%s\n' "$3") | sed 's/^/     /'
        failed=$((failed + 1))
    fi
}

# Every psmisc case again with -x: bash and sleep aren't Apple's, so
# nothing may change.
wrapper=$(mktemp -d)
trap 'rm -rf "$wrapper"' EXIT
printf '#!/bin/sh\nexec "%s" -x "$@"\n' "$pstree" > "$wrapper/pstree"
chmod +x "$wrapper/pstree"
total=$((total + 1))
if "$dir/run.sh" "$wrapper/pstree" > "$wrapper/out"; then
    echo "ok   psmisc-cases-unchanged ($(tail -1 "$wrapper/out"))"
else
    echo "FAIL psmisc-cases-unchanged"
    sed 's/^/     /' "$wrapper/out"
    failed=$((failed + 1))
fi

# An Apple tool started by our own process stays: /sbin/md5 under bash.
root=$(bash -c 'sleep 300 | /sbin/md5; :' </dev/null >/dev/null 2>&1 & echo $!)
trap 'kill_tree "$root"; rm -rf "$wrapper"' EXIT
sleep 1

check apple-tool-under-own-process \
    "$("$pstree" -A -T "$root")" "$("$pstree" -x -A -T "$root")"
check apple-tool-shown "bash-+-md5
     \`-sleep" "$("$pstree" -x -A -T "$root")"

# The path from launchd down to our tree stays, Apple's processes included.
check own-path-kept \
    "$("$pstree" -s -p -A -T "$root")" "$("$pstree" -x -s -p -A -T "$root")"
full=$("$pstree" -x -p -l -A -T)
check own-tree-in-full-tree "yes" \
    "$(grep -q "bash($root)" <<< "$full" && echo yes)"

# configd is Apple's and has nothing of ours below it: hidden, unless asked for.
configd=$(pgrep -x configd | head -1)
check configd-in-plain-tree "yes" \
    "$("$pstree" -p -l -A -T | grep -q "configd($configd)" && echo yes)"
check configd-hidden "no" \
    "$(grep -q "configd($configd)" <<< "$full" && echo yes || echo no)"
check asked-for-apple-pid "configd" "$("$pstree" -x "$configd")"
check asked-for-apple-pid-parents "launchd---configd" \
    "$("$pstree" -x -s -A "$configd")"

# -X cancels an earlier -x, as from an alias; the last one given wins.
check show-apple-cancels "yes" \
    "$("$pstree" -x -X -p -l -A -T | grep -q "configd($configd)" && echo yes)"
check show-apple-long-option "yes" \
    "$("$pstree" --hide-apple --show-apple -p -l -A -T |
        grep -q "configd($configd)" && echo yes)"
check hide-apple-after-show "no" \
    "$("$pstree" -X -x -p -l -A -T |
        grep -q "configd($configd)" && echo yes || echo no)"

# Apps people open stay, even Apple's own; Apple's menu bar agents don't.
# Finder and the Dock run whenever someone is logged in.
finder=$(pgrep -x Finder | head -1)
dock=$(pgrep -x Dock | head -1)
check apple-app-shown "yes" \
    "$(grep -q "Finder($finder)" <<< "$full" && echo yes)"
check apple-agent-hidden "no" \
    "$(grep -q "Dock($dock)" <<< "$full" && echo yes || echo no)"

plain=$("$pstree" -A -T | wc -l)
hidden=$("$pstree" -x -A -T | wc -l)
check much-shorter "yes" "$( ((hidden * 2 < plain)) && echo yes)"

echo "$((total - failed))/$total passed"
((failed == 0))
