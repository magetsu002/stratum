#!/usr/bin/env python3
"""Qualify filesystem expansion and atomic manifest publication in a guest."""
import pathlib

fault_script = pathlib.Path(__file__).with_name('cli_faults.py')
prefix = fault_script.read_text().split("first = vm('cli-crash'", 1)[0]
exec(compile(prefix, str(fault_script), 'exec'))
helper = fs_script.parent.parent / 'build' / 'cli' / 'stratum-resize-journal-guest'
if not helper.is_file():
    sys.exit('Build the C++ guest test first')
binary(helper, '/usr/bin/resize-journal-test')
for tool in ['sed', 'resize2fs']:
    binary(shutil.which(tool), '/usr/bin/' + tool)
common = r'''
dir=/bulk/stratum-origin
id=$(sed -n 's/^id=//p' "$dir/volume.conf")
blocked() {
    if stratum open "$dir" >/tmp/blocked.log 2>&1; then exit 1; fi
    grep -q 'Pending resize intent' /tmp/blocked.log
    for f in /sys/block/loop*/loop/backing_file /sys/block/dm-*; do test ! -e "$f"; done
}
'''
first = vm('resize-published-crash', setup + r'''
dir=/bulk/stratum-origin
stratum create /bulk /fast 128M 16M
dd if=/dev/urandom of="$dir/data/payload" bs=1M count=8
sync
echo EXPECTED "$(sha256sum "$dir/data/payload")"
test "$(stratum close "$dir")" = Closed
''' + common + r'''
resize-journal-test begin "$id"
resize-journal-test publish "$id"
grep -qx origin_bytes=268435456 "$dir/volume.conf"
grep -qx cache_bytes=33554432 "$dir/volume.conf"
test ! -e "$dir/volume.conf.resize-new"
blocked
echo PUBLISHED_INTENT_BLOCKED
echo CRASH_READY
sleep 90
''', disks, True)
match = re.search(r'^EXPECTED ([0-9a-f]{64}) ', first, re.M)
if not match:
    raise SystemExit('Missing expected hash')
vm('resize-published-resume', both + common + r'''
resize-journal-test read "$id"
blocked
before=$(sha256sum "$dir/volume.conf")
resize-journal-test finish "$id"
test "$(sha256sum "$dir/volume.conf")" = "$before"
test ! -e "$dir/resize.intent"
test ! -e "$dir/volume.conf.resize-new"
stratum open "$dir"
actual=$(sha256sum "$dir/data/payload" | cut -d ' ' -f 1)
echo RECOVERED "$actual"
test "$actual" = EXPECTED_HASH
dd if=/dev/urandom of="$dir/data/extra" bs=1M count=144
sync
extra=$(sha256sum "$dir/data/extra" | cut -d ' ' -f 1)
echo EXTRA_EXPECTED "$extra"
test "$(stratum close "$dir")" = Closed
stratum open "$dir"
test "$(sha256sum "$dir/data/payload" | cut -d ' ' -f 1)" = "$actual"
test "$(sha256sum "$dir/data/extra" | cut -d ' ' -f 1)" = "$extra"
test "$(stratum close "$dir")" = Closed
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
echo EXPANDED_PAYLOADS_VERIFIED
fsctl detach /fast
fsctl detach /bulk
echo LAB_SUCCESS
trap - EXIT
poweroff -f
'''.replace('EXPECTED_HASH', match.group(1)), disks)
