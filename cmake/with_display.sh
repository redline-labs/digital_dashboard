#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
#
# Runs a test that draws through OpenGL (add_project_test's NEEDS_GL).
#
# Qt's offscreen platform needs no display for widgets, but on Linux it gets its
# GL context from an X server. Where there is none this starts Xvfb, and Mesa
# renders in software. A display that is there is used: it may have a real GPU.
if [ -n "$DISPLAY" ]; then
    exec "$@"
fi
if ! command -v Xvfb >/dev/null; then
    echo "with_display.sh: no DISPLAY and no Xvfb; install xvfb to run this test" >&2
    exec "$@"
fi

# Not xvfb-run -a: it looks for a free number and then takes it, so two tests
# starting together can take the same one, and the loser is refused by the
# winner's server. With -displayfd the server claims a number itself, and says
# which once it is ready.
dir=$(mktemp -d) || exit 1
server=
trap '[ -z "$server" ] || kill "$server" 2>/dev/null; rm -rf "$dir"' EXIT
trap 'exit 143' HUP INT TERM
mkfifo "$dir/display" || exit 1
Xvfb -displayfd 3 -screen 0 1280x1024x24 -nolisten tcp 3>"$dir/display" >"$dir/log" 2>&1 &
server=$!
read -r number <"$dir/display"
if [ -z "$number" ]; then
    echo "with_display.sh: Xvfb did not start:" >&2
    cat "$dir/log" >&2
    exit 1
fi
DISPLAY=":$number" "$@"
