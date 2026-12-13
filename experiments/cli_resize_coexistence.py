#!/usr/bin/env python3
"""Test resize preflight and coexistence with an unrelated live volume."""
import pathlib

source = pathlib.Path(__file__).with_name('cli_resize_finish.py')
exec(compile(source.read_text().split("first = vm('resize-published-crash'", 1)[0], str(source), 'exec'))

vm('resize-coexistence', setup + r'''
dir=/bulk/stratum-origin
fast=/fast/stratum-cache
stratum create /bulk /fast 128M 16M
echo primary >"$dir/data/payload"
sync
test "$(stratum close "$dir")" = Closed
mkdir /bulk/other /fast/other
stratum create /bulk/other /fast/other 64M 8M
other=/bulk/other/stratum-origin
echo unrelated >"$other/data/payload"
sync
before=$(sha256sum "$dir/volume.conf" "$dir/origin.img" "$fast/cache.img" "$fast/metadata.img")
stratum resize-plan "$dir" 256M 32M
test ! -e "$dir/resize.intent"
test "$before" = "$(sha256sum "$dir/volume.conf" "$dir/origin.img" "$fast/cache.img" "$fast/metadata.img")"
echo PLAN_BYTES_UNCHANGED
# Impossible capacity must leave no journal or version-4 manifest.
if stratum resize "$dir" 4G 32M >/tmp/space.log 2>&1; then exit 1; fi
grep -q 'Insufficient expansion free space' /tmp/space.log
test ! -e "$dir/resize.intent"
test "$before" = "$(sha256sum "$dir/volume.conf" "$dir/origin.img" "$fast/cache.img" "$fast/metadata.img")"
echo CAPACITY_FAILURE_UNCHANGED
# A loop attached to this volume must still block changes.
for backing in "$dir/origin.img" "$fast/cache.img" "$fast/metadata.img"; do
    loop=$(losetup --find --show --read-only --direct-io=on "$backing")
    if stratum resize-plan "$dir" 256M 32M >/tmp/loop.log 2>&1; then exit 1; fi
    grep -q 'detached backing devices' /tmp/loop.log
    losetup -d "$loop"
    test ! -e "$dir/resize.intent"
done
echo OWN_ATTACHMENT_REJECTED
stratum resize "$dir" 256M 32M
stratum open "$dir"
test "$(cat "$dir/data/payload")" = primary
test "$(cat "$other/data/payload")" = unrelated
stratum status "$other" | grep -qx 'Filesystem: mounted'
echo still-live >>"$other/data/payload"
sync
test "$(stratum close "$dir")" = Closed
test "$(stratum close "$other")" = Closed
stratum open "$other"
grep -qx still-live "$other/data/payload"
test "$(stratum close "$other")" = Closed
for f in /sys/block/loop*/loop/backing_file /sys/block/dm-*; do test ! -e "$f"; done
echo UNRELATED_VOLUME_PRESERVED
fsctl detach /fast
fsctl detach /bulk
echo LAB_SUCCESS
trap - EXIT
poweroff -f
''', disks)
