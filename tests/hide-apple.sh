#!/bin/bash
# Check -x (--hide-apple) and -X (--show-apple), which cancels it.
# psmisc has neither option, so these checks
# don't use tests/expected/ except to show that -x leaves a tree with no
# Apple processes alone. The rest run on the live system: launchd and
# configd are on every Mac, and the test makes its own small tree. The
# Finder and Dock checks need a login session and are skipped without one.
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

check apple-tool-shown "bash-+-md5
     \`-sleep" "$("$pstree" -x -l -A -T "$root")"

# The path from launchd down to our tree stays, Apple's processes included.
full=$("$pstree" -x -p -l -A -T)
check own-tree-in-full-tree "yes" \
    "$(grep -q "bash($root)" <<< "$full" && echo yes)"

# configd is Apple's and has nothing of ours below it: hidden, unless asked for.
configd=$(pgrep -x configd | head -1)
check configd-in-plain-tree "yes" \
    "$("$pstree" -p -l -A -T | grep -q "configd($configd)" && echo yes)"
check configd-hidden "no" \
    "$(grep -q "configd($configd)" <<< "$full" && echo yes || echo no)"
check asked-for-apple-pid "configd" "$("$pstree" -x -l -A -T "$configd")"
check asked-for-apple-pid-parents "launchd---configd" \
    "$("$pstree" -x -s -l -A -T "$configd")"
check highlighted-apple-pid "yes" \
    "$(TERM=xterm "$pstree" -x -H "$configd" -p -l -A -T |
        grep -q "configd($configd)" && echo yes)"

# Asking AppKit for the regular apps starts a thread in pstree, which
# must not show up as pstree's own.
name=$(basename "$pstree")
own=$("$pstree" -x -l -A $$)
check no-own-thread "yes" \
    "$(grep -q -- "-$name" <<< "$own" && ! grep -q "{$name}" <<< "$own" &&
        echo yes)"

# -X cancels an earlier -x, as from an alias; the last one given wins.
# A failed run prints no launchd, so it can't pass as hiding configd.
configd_state() {
    local out

    out=$("$pstree" "$@" -p -l -A -T)
    if ! grep -q "launchd(1)" <<< "$out"; then
        echo failed
    elif grep -q "configd($configd)" <<< "$out"; then
        echo shown
    else
        echo hidden
    fi
}
check show-apple-cancels "shown" "$(configd_state -x -X)"
check hide-apple-after-show "hidden" "$(configd_state -X -x)"
check long-show-apple "shown" "$(configd_state --hide-apple --show-apple)"
check long-hide-apple "hidden" "$(configd_state --show-apple --hide-apple)"

# Apps people open stay, even Apple's own; Apple's menu bar agents don't.
# Finder and the Dock run whenever someone is logged in. Outside the
# login session (Aqua), as over ssh, macOS may list no apps.
finder=$(pgrep -u "$(id -u)" -x Finder | head -1)
dock=$(pgrep -u "$(id -u)" -x Dock | head -1)
if [[ -n $finder && -n $dock && $(launchctl managername 2>/dev/null) == Aqua ]]; then
    check apple-app-shown "yes" \
        "$(grep -q "Finder($finder)" <<< "$full" && echo yes)"
    check apple-agent-hidden "no" \
        "$(grep -q "Dock($dock)" <<< "$full" && echo yes || echo no)"
else
    echo "skip apple-app-shown, apple-agent-hidden (no login session)"
fi

echo "$((total - failed))/$total passed"
((failed == 0))
