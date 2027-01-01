#!/bin/bash
# All clients and the mock watcher use synthetic data. No RDP endpoint is opened.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
root=${RAILPLUS_ROOT:-$HOME/application/freerdp-railplus}
build="$root/build-rp8"
cmake --build "$build" --parallel "${JOBS:-8}" --target railplus-test-icons railplus-test-tray railplus-test-focus railplus-test-ime railplus-test-perf railplus-test-sync railplus-test-dirty railplus-test-pixmap
"$build/client/X11/railplus-test-pixmap"
"$build/client/X11/railplus-test-sync"
"$build/client/X11/railplus-test-dirty"
"$build/client/X11/railplus-test-perf"
"$build/client/X11/railplus-test-ime"
RAILPLUS_FOCUS=sync "$build/client/X11/railplus-test-focus"
"$build/client/X11/railplus-test-icons"
G_DEBUG=fatal-warnings dbus-run-session -- /usr/bin/python3 "$here/test_sni.py" "$build/client/X11/railplus-test-tray"
PYTHONDONTWRITEBYTECODE=1 /usr/bin/python3 -m unittest discover -s "$here/launcher/tests"
