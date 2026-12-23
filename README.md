# pstree for macOS

[psmisc](https://gitlab.com/psmisc/psmisc)'s `pstree`, ported to macOS. The
tree drawing, compaction and options are psmisc's own code; only the part that
reads processes was rewritten, to use `sysctl(3)` and libproc instead of
Linux's `/proc`.

```
$ pstree 89957
bash─┬─bash───2*[sleep]
     ├─2*[bash───sleep]
     └─2*[sleep]

$ pstree -p 89957
bash(89957)─┬─bash(89961)─┬─sleep(89964)
            │             └─sleep(89966)
            ├─bash(89962)───sleep(89965)
            ├─bash(89963)───sleep(89967)
            ├─sleep(89959)
            └─sleep(89960)

$ pstree
launchd─┬─...
        ├─2*[ANECompilerService]
        ├─Finder───6*[{Finder}]
        ...
```

Based on psmisc `master` at commit `f3b51bd` (after v23.7). Licensed GPL-2.0
or later, like psmisc; see `COPYING`.

## Build and install

```sh
make
make test                         # compares against psmisc's output, see below
make install PREFIX=/usr/local    # installs bin/pstree and the man page
```

Needs the Xcode command line tools. `PREFIX` defaults to `/usr/local`.

## Hiding Apple's processes

macOS starts hundreds of its own processes, so most of a plain `pstree` is
launchd's children. `pstree -x` (`--hide-apple`) leaves them out:

```
$ pstree -x
launchd─┬─Google Chrome─┬─...
        │               └─50*[{Google Chrome}]
        ├─Safari───12*[{Safari}]
        ├─Terminal─┬─login───zsh───pstree
        │          └─6*[{Terminal}]
        └─ssh-agent
```

A process is Apple's when its executable is in a directory that System
Integrity Protection reserves for macOS: `/System/` (which also covers
Safari's cryptexes, but not the writable Data volume `/System/Volumes/Data/`),
`/Library/Apple/`, `/usr/libexec/`, `/usr/sbin/` and `/sbin/`. `/bin` and
`/usr/bin` are left out, since shells, `ssh` and `git` run from there. Apps
you open count as yours even when they are Apple's: any process macOS lists as
a regular app, one in the Dock and the ⌘-Tab switcher, stays (`apps.m` asks
AppKit for the list). Apple's menu bar items and background agents don't. Only
subtrees made of nothing but Apple's processes are hidden: Apple's processes
stay on the path down to anything else (so `launchd───Terminal───login───zsh`
stays), and below anything else (so a `ping` or `lsof` you run stays). The PID
you ask for, or highlight with `-H`, is always shown.

To hide them by default, use an alias. `-X` (`--show-apple`) cancels an
earlier `-x`, so it brings back the full tree:

```
$ alias pstree='pstree -x'
$ pstree -X
```

psmisc has neither option. `tests/hide-apple.sh` tests them: it reruns
psmisc's cases with `-x`, which must not change them, and checks the
hiding on the live system.

## Differences from psmisc on Linux

- **Other users' processes.** macOS only gives a process's arguments, threads
  and full name to its owner and to root. Without `sudo`, other users'
  processes show no `{threads}`, show just their name under `-a`, and their
  names come from the kernel's 16-character `p_comm`, lengthened from the
  executable's file name when it was cut off.
- **Longer names.** Your own processes show names up to the executable's
  full name, where Linux cuts at 15 characters.
- **Thread IDs.** `-p` shows macOS's 64-bit thread IDs for threads, which
  are separate from PIDs.
- **Removed options:** `-k` (kernel threads), `-N` and `-S` (namespaces) and
  `-Z` (SELinux/AppArmor contexts) have no macOS equivalent.
- **Unreadable arguments** show the plain name. psmisc keeps `(name)` for
  processes whose argument list is empty, and still does here.
- **UTF-8 by default** when output is a terminal with a UTF-8 locale. psmisc
  does this too, but only when built with NLS; the port always calls
  `setlocale()`.
- Upstream prints a debug line (`dump tree pid=...`) for `pstree USER`; it
  is removed.

## Tests

`tests/run.sh` starts a small fixed process tree (`tests/mktree.sh`), runs
`pstree` on it with each option set in `tests/cases.txt`, and compares the
output with `tests/expected/`. Those files are psmisc's own output, recorded
by `tests/record.sh`, which builds upstream `pstree.c` in a Debian container
(needs Docker) and runs the same tree there.

PIDs and user names differ between machines, so numbers become `N` and your
user name becomes `USER` before comparing.

## Known upstream quirk

With `-a`, psmisc only reads as much of each command line as fits on screen.
When that cuts the last argument short, the piece is printed without a space
before it (`bash -c sleep 302; :fi`). Linux psmisc does the same, and the
`args` test case records it.
