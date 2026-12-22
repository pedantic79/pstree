#!/bin/bash
# Start a fixed process tree and print its root PID. The same tree is
# built on Linux (to record psmisc's output) and on macOS (to test).
#
#   bash─┬─bash───sleep        (long arguments, for -a)
#        ├─bash───sleep        (long argv[0], so -a cuts a short last argument)
#        ├─bash───2*[sleep]
#        └─2*[sleep]

bash -c '
  sleep 300 &
  sleep 300 &
  bash -c "sleep 300 & sleep 300 & wait" &
  bash -c "sleep 301; :" first-argument second-argument \
       a-much-longer-third-argument-that-does-not-fit-in-sixty-columns fourth &
  exec -a /usr/local/libexec/argv-zero-is-long/bash bash -c "sleep 302; :" first second &
  wait
' </dev/null >/dev/null 2>&1 &   # don't hold the caller's pipe open
echo $!
