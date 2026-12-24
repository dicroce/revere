#!/bin/bash
#
# Checks that GStreamer loads an H.264 and an H.265 parser from a package's own
# plugin folder. Without them Revere still starts and serves its web UI, but it
# can't record a camera.
#
# A plugin can be in the package and still not load: GStreamer refuses one built
# for a newer version than its own, or one that misses a library.
#
# Usage: check_video_parsers.sh <plugin folder> [library folders, separated by ':']
#
# Needs gst-inspect-1.0 (gstreamer1.0-tools on Debian and Ubuntu). Run it on the
# system the package is for. An AppImage brings its own GStreamer: give its
# library folders, so that this one does the loading.

set -uo pipefail

plugins="${1:?usage: check_video_parsers.sh <plugin folder> [library folders]}"
libraries="${2:-}"
[ -d "$plugins" ] || { echo "::error::no plugin folder at $plugins"; exit 1; }
command -v gst-inspect-1.0 > /dev/null || { echo "::error::gst-inspect-1.0 isn't installed"; exit 1; }

work="$(mktemp -d)"
trap 'rm -rf "$work"' EXIT
mkdir "$work/no-plugins"

# Only the package's plugins: one installed on this system would hide that ours doesn't load.
inspect()
{
    env GST_PLUGIN_SYSTEM_PATH_1_0="$work/no-plugins" GST_PLUGIN_PATH_1_0="$plugins" GST_REGISTRY_1_0="$work/registry.bin" \
        ${libraries:+LD_LIBRARY_PATH="$libraries"} "$@"
}

fail=0
for parser in h264parse h265parse; do
    if out="$(inspect gst-inspect-1.0 "$parser" 2>&1)"; then
        echo "$parser: $(echo "$out" | awk '$1 == "Filename" {print $2; exit}'), version $(echo "$out" | awk '$1 == "Version" {print $2; exit}')"
    else
        echo "::error::GStreamer loads no $parser from $plugins"
        fail=1
    fi
done

if [ "$fail" -ne 0 ]; then
    echo "=== why (GStreamer's own messages) ==="
    rm -f "$work/registry.bin"
    inspect env GST_DEBUG_NO_COLOR=1 GST_DEBUG=GST_PLUGIN_LOADING:4,GST_REGISTRY:2 gst-inspect-1.0 h264parse 2>&1 \
        | grep -iE "videoparsers|incompatible|not loading|cannot open|WARN|ERROR" | head -20
    ls -la "$plugins"
    exit 1
fi
