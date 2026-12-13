#!/usr/bin/env python3
"""Qualify public guest-only resize and resume commands."""
import argparse
import pathlib

parser = argparse.ArgumentParser()
parser.add_argument('--legacy', required=True, type=pathlib.Path,
                    help='CLI built from pre-resize commit bb918bf')
args = parser.parse_args()
fault_script = pathlib.Path(__file__).with_name('cli_faults.py')
exec(compile(fault_script.read_text().split("first = vm('cli-crash'", 1)[0], str(fault_script), 'exec'))
binary(args.legacy.resolve(), '/usr/bin/stratum-legacy')
binary(shutil.which('resize2fs'), '/usr/bin/resize2fs')
first = vm('resize-cli-crash', setup + r'''
dir=/bulk/stratum-origin
stratum create /bulk /fast 128M 16M
dd if=/dev/urandom of="$dir/data/payload" bs=1M count=8
sync
echo EXPECTED "$(sha256sum "$dir/data/payload")"
if stratum resize "$dir" 256M 32M; then exit 1; fi
test ! -e "$dir/resize.intent"
test "$(stratum close "$dir")" = Closed
for sizes in '64M 16M' '128M 16M' '256M 33G' '256M 256M'; do
    if stratum resize "$dir" $sizes; then exit 1; fi
    test ! -e "$dir/resize.intent"
done
if stratum resume-resize "$dir"; then exit 1; fi
echo CLI_INVALID_REQUESTS_REJECTED
# Exercise a real allocation error after the legacy exclusion barrier.
if err=$( (trap '' XFSZ; ulimit -f 196608; stratum resize "$dir" 256M 32M) 2>&1); then exit 1; fi
echo "$err"
echo "$err" | grep -q 'Reserve expansion tail'
test -f "$dir/resize.intent"
grep -qx version=4 "$dir/volume.conf"
for command in open close status; do
    if stratum-legacy "$command" "$dir" >/tmp/old.log 2>&1; then exit 1; fi
    grep -q 'Unsupported volume configuration' /tmp/old.log
    if stratum "$command" "$dir" >/tmp/new.log 2>&1; then exit 1; fi
    grep -q 'Pending resize intent' /tmp/new.log
done
echo LEGACY_BARRIER_OK
echo CRASH_READY
sleep 90
''', disks, True)
expected = re.search(r'^EXPECTED ([0-9a-f]{64}) ', first, re.M).group(1)
vm('resize-cli-resume', both + r'''
dir=/bulk/stratum-origin
stratum resume-resize "$dir"
test ! -e "$dir/resize.intent"
grep -qx version=3 "$dir/volume.conf"
grep -qx origin_bytes=268435456 "$dir/volume.conf"
grep -qx cache_bytes=33554432 "$dir/volume.conf"
stratum open "$dir"
actual=$(sha256sum "$dir/data/payload" | cut -d ' ' -f 1)
echo RECOVERED "$actual"
test "$actual" = EXPECTED_HASH
dd if=/dev/urandom of="$dir/data/extra" bs=1M count=144
sync
extra=$(sha256sum "$dir/data/extra" | cut -d ' ' -f 1)
echo EXTRA_EXPECTED "$extra"
test "$(stratum close "$dir")" = Closed
# Test one-tier requests at different sizes.
stratum resize "$dir" 256M 48M
grep -qx cache_bytes=50331648 "$dir/volume.conf"
stratum resize "$dir" 320M 48M
grep -qx origin_bytes=335544320 "$dir/volume.conf"
stratum open "$dir"
test "$(sha256sum "$dir/data/payload" | cut -d ' ' -f 1)" = "$actual"
test "$(sha256sum "$dir/data/extra" | cut -d ' ' -f 1)" = "$extra"
test "$(stratum close "$dir")" = Closed
echo SINGLE_TIER_GROWTH_OK
origin=$(losetup --find --show --read-only --direct-io=on "$dir/origin.img")
e2fsck -fn "$origin"
fsctl attachro ext4 "$origin" /game
test "$(sha256sum /game/payload | cut -d ' ' -f 1)" = "$actual"
recovered=$(sha256sum /game/extra | cut -d ' ' -f 1)
echo EXTRA_RECOVERED "$recovered"
test "$recovered" = "$extra"
fsctl detach /game
losetup -d "$origin"
for f in /sys/block/loop*/loop/backing_file /sys/block/dm-*; do test ! -e "$f"; done
echo CLI_RESIZE_OK
fsctl detach /fast
fsctl detach /bulk
echo LAB_SUCCESS
trap - EXIT
poweroff -f
'''.replace('EXPECTED_HASH', expected), disks)
