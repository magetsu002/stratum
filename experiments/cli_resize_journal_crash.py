#!/usr/bin/env python3
"""Interrupt a disposable VM after persisting an intent, before any growth."""
import pathlib

fault_script = pathlib.Path(__file__).with_name('cli_faults.py')
prefix = fault_script.read_text().split("first = vm('cli-crash'", 1)[0]
exec(compile(prefix, str(fault_script), 'exec'))
helper = fs_script.parent.parent / 'build' / 'cli' / 'stratum-resize-journal-guest'
if not helper.is_file():
    sys.exit('Build the C++ guest test first')
binary(helper, '/usr/bin/resize-journal-test')
binary(shutil.which('sed'), '/usr/bin/sed')
first = vm('resize-intent-crash', setup + r'''
dir=/bulk/stratum-origin
stratum create /bulk /fast 128M 16M
dd if=/dev/urandom of="$dir/data/payload" bs=1M count=8
sync
echo EXPECTED "$(sha256sum "$dir/data/payload")"
test "$(stratum close "$dir")" = Closed
id=$(sed -n 's/^id=//p' "$dir/volume.conf")
resize-journal-test begin "$id"
# No backing-size mutation. Kill only after the durable intent exists.
echo CRASH_READY
sleep 90
''', disks, True)
match = re.search(r'^EXPECTED ([0-9a-f]{64}) ', first, re.M)
if not match:
    raise SystemExit('Missing expected payload hash')
vm('resize-intent-reboot', both + r'''
dir=/bulk/stratum-origin
id=$(sed -n 's/^id=//p' "$dir/volume.conf")
resize-journal-test read "$id"
for command in open close status; do
    if stratum "$command" "$dir" >/tmp/blocked.log 2>&1; then exit 1; fi
    grep -q 'Pending resize intent' /tmp/blocked.log
done
for f in /sys/block/loop*/loop/backing_file /sys/block/dm-*; do test ! -e "$f"; done
echo REBOOT_INTENT_BLOCKED
# Retirement here is safe only because this test never grew a backing file.
test "$(stat -c %s "$dir/origin.img")" = 134217728
test "$(stat -c %s /fast/stratum-cache/cache.img)" = 16777216
resize-journal-test retire "$id"
stratum open "$dir"
actual=$(sha256sum "$dir/data/payload" | cut -d ' ' -f 1)
echo RECOVERED "$actual"
test "$actual" = EXPECTED_HASH
test "$(stratum close "$dir")" = Closed
fsctl detach /fast
fsctl detach /bulk
echo LAB_SUCCESS
trap - EXIT
poweroff -f
'''.replace('EXPECTED_HASH', match.group(1)), disks)
