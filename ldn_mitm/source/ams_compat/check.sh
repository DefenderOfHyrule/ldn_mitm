#!/bin/sh
set -u

here=$(cd "$(dirname "$0")" && pwd)
libs=$(cd "$here/../../../Atmosphere-libs" 2>/dev/null && pwd) || {
    echo "ams_compat: Atmosphere-libs not found (run: git submodule update --init)" >&2
    exit 1
}

upstream="$libs/libstratosphere/source/hos/hos_version_api.cpp"
override="$here/hos_version_api.cpp"
expected_diff="$here/hos_version_api.expected.diff"
expected_uses="$here/max_version_uses.txt"

if ! command -v diff >/dev/null 2>&1; then
    echo "ams_compat: 'diff' not available, skipping the upstream check" >&2
    exit 0
fi

current_diff() {
    diff -u "$upstream" "$override" | tail -n +3 | tr -d '\r'
}

current_uses() {
    (
        cd "$libs" &&
        grep -rn -E 'Version_Max|Version_Current|TargetFirmware_Max|TargetFirmware_Current|ATMOSPHERE_TARGET_FIRMWARE_MAX|ATMOSPHERE_TARGET_FIRMWARE_CURRENT' \
            libstratosphere/source libstratosphere/include libvapours/include
    ) | tr -d '\r' \
      | grep -v -E '^(libvapours/include/vapours/ams/ams_target_firmware\.h|libstratosphere/include/stratosphere/hos/hos_types\.hpp|libstratosphere/source/hos/hos_version_api\.cpp):' \
      | sed -E 's/^([^:]+):[0-9]+:/\1: /; s/[[:space:]]+/ /g; s/ $//' \
      | LC_ALL=C sort
}

if [ "${1:-}" = "--update" ]; then
    current_diff > "$expected_diff"
    current_uses > "$expected_uses"
    echo "ams_compat: recorded the current state of Atmosphere-libs."
    echo "            Review the changes to $(basename "$expected_diff") and $(basename "$expected_uses") before committing."
    exit 0
fi

status=0
tmp=${TMPDIR:-/tmp}/ams_compat.$$
trap 'rm -f "$tmp".*' EXIT INT TERM

current_diff > "$tmp.diff"
if ! tr -d '\r' < "$expected_diff" | cmp -s - "$tmp.diff"; then
    status=1
    cat >&2 <<EOF

ams_compat: upstream hos_version_api.cpp changed.
  upstream: Atmosphere-libs/libstratosphere/source/hos/hos_version_api.cpp
  override: ldn_mitm/source/ams_compat/hos_version_api.cpp
The override replaces that file at link time, so upstream's change would be
silently dropped. Copy the new upstream file over the override, re-apply the
"ldn_mitm:" change (and keep the header comment), then run
  sh ldn_mitm/source/ams_compat/check.sh --update
Difference between the recorded and the current upstream -> override diff:
EOF
    tr -d '\r' < "$expected_diff" | diff - "$tmp.diff" >&2
fi

current_uses > "$tmp.uses"
if ! tr -d '\r' < "$expected_uses" | cmp -s - "$tmp.uses"; then
    status=1
    cat >&2 <<EOF

ams_compat: uses of hos::Version_Max / Version_Current in Atmosphere-libs changed.
Check that none of the new lines refuses to run on a firmware newer than the
library knows (an abort or failure when GetVersion() > Version_Max); if one does,
ldn_mitm needs a second override. Then run
  sh ldn_mitm/source/ams_compat/check.sh --update
Changes (< recorded, > now):
EOF
    tr -d '\r' < "$expected_uses" | diff - "$tmp.uses" >&2
fi

if [ $status -ne 0 ]; then
    echo "" >&2
    echo "(To build anyway: make AMS_COMPAT_CHECK=0)" >&2
fi
exit $status
