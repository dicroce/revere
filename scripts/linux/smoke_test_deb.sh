#!/bin/bash
#
# Checks a Revere .deb on a clean system: installs it the way a user would
# (apt resolves its Depends), runs it headless until the web UI answers, and
# checks that its video parsers load and that the FFmpeg it carries is revere's
# LGPL build.
#
# Usage: smoke_test_deb.sh <path to the .deb>
#
# Run as root in a throwaway container of the oldest release the package
# should install on, e.g.
#   docker run --rm -v "$PWD/dist:/dist:ro" -v "$PWD/scripts:/scripts:ro" \
#       ubuntu:24.04 bash /scripts/linux/smoke_test_deb.sh /dist/revere-v0.0.51-linux-amd64.deb
#
# A build machine has the -dev packages installed, so a dependency missing
# from the package's Depends only shows up on a system without them.

set -uo pipefail

deb="${1:?usage: smoke_test_deb.sh <path to the .deb>}"
[ -f "$deb" ] || { echo "::error::no .deb at $deb"; exit 1; }

export DEBIAN_FRONTEND=noninteractive
fail=0

echo "=== Depends ==="
depends="$(dpkg-deb -f "$deb" Depends)"
echo "$depends" | tr ',' '\n'

echo "=== installing $deb ==="
apt-get update || { echo "::error::apt-get update failed"; exit 1; }
# apt needs a path with a slash to take a file, not a package name.
case "$deb" in */*) ;; *) deb="./$deb";; esac
apt-get install -y --no-install-recommends curl || { echo "::error::couldn't install curl"; exit 1; }
apt-get install -y "$deb" || { echo "::error::the .deb didn't install"; exit 1; }

# Every library the installed files load must resolve: from the package
# itself (/opt/revere) or from a package its Depends pulled in. A plugin is
# loaded by revere, which already has /opt/revere's libraries, so they count
# as found for it too.
echo "=== unresolved libraries ==="
while IFS= read -r bin; do
    miss="$(LD_LIBRARY_PATH=/opt/revere ldd "$bin" 2>/dev/null | grep 'not found' || true)"
    if [ -n "$miss" ]; then
        echo "::error::unresolved libraries in $bin:"; echo "$miss"
        fail=1
    fi
done < <(find /opt/revere -maxdepth 2 -type f \( -name revere -o -name vision -o -name '*.so' -o -name '*.so.*' \))
[ "$fail" -eq 0 ] && echo "none"

# Headless: it must stay up and serve the web UI.
echo "=== running revere --headless ==="
mkdir -p /tmp/revere-data/secret
cd /opt/revere
timeout --preserve-status 20s ./revere --headless \
    --data-dir /tmp/revere-data --secret-dir /tmp/revere-data/secret > /tmp/revere_run.log 2>&1 &
app=$!
web=000
for _ in $(seq 1 30); do
    web="$(curl -s -o /dev/null -w '%{http_code}' http://127.0.0.1:8088/ || true)"
    [ "$web" = "200" ] && break
    sleep 0.5
done
wait "$app"; rc=$?
echo "=== BEGIN app output ==="; cat /tmp/revere_run.log; echo "=== END app output ==="
echo "web UI: $web, exit: $rc"
# 143 = still running when timeout sent SIGTERM; it exits 0 on SIGTERM.
case "$rc" in
    0|143) ;;
    *) echo "::error::revere exited abnormally (rc=$rc)"; fail=1;;
esac
[ "$web" = "200" ] || { echo "::error::web UI did not answer (got $web)"; fail=1; }

# Without an H.264 and an H.265 parser everything above still passes, but no
# camera records. The tool comes only now, so that it can't bring in a library
# that the package should have asked for.
echo "=== video parsers ==="
apt-get install -y --no-install-recommends gstreamer1.0-tools > /dev/null || { echo "::error::couldn't install gstreamer1.0-tools"; exit 1; }
bash "$(dirname "$0")/check_video_parsers.sh" /opt/revere/gstreamer_plugins || fail=1

# The .deb must carry exactly one FFmpeg, revere's LGPL build, and must not
# depend on the distribution's (GPL) FFmpeg or on gst-libav.
echo "=== FFmpeg ==="
if echo "$depends" | grep -qE 'libav(codec|format|util)|libsw(scale|resample)|libpostproc|gstreamer1.0-libav'; then
    echo "::error::the .deb depends on the distribution's FFmpeg or gst-libav"; fail=1
fi
dpkg-deb -c "$deb" | grep -E 'lib(av|sw|postproc)' || true
# One FFmpeg: every libavcodec file (the install may copy the .so symlinks as
# files) is soname 62, ours, and each is the LGPL build.
mapfile -t avcodec < <(find /opt/revere -type f -name 'libavcodec.so*')
[ "${#avcodec[@]}" -ge 1 ] || { echo "::error::no libavcodec in /opt/revere"; fail=1; }
majors="$(printf '%s\n' "${avcodec[@]}" | sed -nE 's/.*libavcodec\.so\.([0-9]+).*/\1/p' | sort -u | tr '\n' ' ')"
echo "libavcodec majors: $majors"
[ "$majors" = "62 " ] || { echo "::error::libavcodec majors '$majors' in /opt/revere (expected only 62)"; fail=1; }
for lib in "${avcodec[@]}"; do
    # grep -a on the file, not strings | grep -q (fails under pipefail).
    grep -aq "LGPL version 3 or later" "$lib" || { echo "::error::$lib isn't revere's LGPL build"; fail=1; }
done
# What the installed revere actually loads.
ldd /opt/revere/revere | grep -E 'lib(av|sw)' || true
if ldd /opt/revere/revere | grep -E 'lib(av|sw)' | grep -qv '/opt/revere/'; then
    echo "::error::revere loads an FFmpeg library from outside /opt/revere"; fail=1
fi
if find /opt/revere -name 'lib*.so*' | grep -qE '/lib(postproc|x264|x265|faad)[.-]'; then
    echo "::error::the .deb carries a GPL library"; fail=1
fi
if find /opt/revere -name 'libgst*.so' | grep -qE '/libgst(libav|x264|x265|faad|mpeg2dec|a52dec|dtsdec|mpeg2enc|mplex|resindvd)\.so'; then
    echo "::error::the .deb carries a GPL GStreamer plugin"; fail=1
fi

# Live view goes out over SRT. Last: python3 is for this check only.
echo "=== SRT ==="
apt-get install -y --no-install-recommends python3 > /dev/null || { echo "::error::couldn't install python3"; exit 1; }
python3 "$(dirname "$0")/../check_srt.py" /opt/revere || fail=1

[ "$fail" -eq 0 ] || { echo "::error::.deb smoke test failed"; exit 1; }
echo ".deb smoke test OK: installs on a clean system, serves the web UI, loads its video parsers, one LGPL FFmpeg"
