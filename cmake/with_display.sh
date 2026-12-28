#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
#
# Runs a test that draws through OpenGL (add_project_test's NEEDS_GL).
#
# Qt's offscreen platform needs no display for widgets, but on Linux it gets its
# GL context from an X server. Where there is none this starts Xvfb, and Mesa
# renders in software. A display that is there is used: it may have a real GPU.
if [ -z "$DISPLAY" ]; then
    if command -v xvfb-run >/dev/null; then
        # -a tries another server number when one is taken: tests run in parallel.
        exec xvfb-run -a "$@"
    fi
    echo "with_display.sh: no DISPLAY and no xvfb-run; install xvfb to run this test" >&2
fi
exec "$@"
