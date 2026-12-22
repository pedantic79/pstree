#!/bin/bash
# Record tests/expected/ from psmisc's own pstree, built in a Linux
# container from the upstream commit this port is based on.
#
#   tests/record.sh [COMMIT]      needs docker

set -eu

commit=${1:-f3b51bdc90b6b5cb610528cce3d8262a932d50f0}
dir=$(cd "$(dirname "$0")" && pwd)

docker run --rm -v "$dir:/tests" debian:trixie bash -c "
    set -eu
    apt-get update -qq
    apt-get install -y -qq gcc libncurses-dev procps curl ca-certificates >/dev/null

    curl -fsSL https://gitlab.com/psmisc/psmisc/-/archive/$commit/psmisc-$commit.tar.gz | tar xz -C /tmp
    gcc -O2 -DVERSION='\"upstream\"' -o /usr/local/bin/pstree /tmp/psmisc-$commit/src/pstree.c -lncurses

    # A regular user, so -u shows the same user change as on macOS
    useradd -m tester
    cp -r /tests /tmp/tests && chown -R tester /tmp/tests
    su tester -c '/tmp/tests/run.sh /usr/local/bin/pstree --record'
    rm -rf /tests/expected && cp -r /tmp/tests/expected /tests/expected
"
