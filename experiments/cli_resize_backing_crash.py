#!/usr/bin/env python3
"""Qualify retrying backing-file expansion across disposable VM crashes."""
import pathlib

fault_script = pathlib.Path(__file__).with_name('cli_faults.py')
prefix = fault_script.read_text().split("first = vm('cli-crash'", 1)[0]
exec(compile(prefix, str(fault_script), 'exec'))
helper = fs_script.parent.parent / 'build' / 'cli' / 'stratum-resize-journal-guest'
if not helper.is_file():
    sys.exit('Build the C++ guest test first')
binary(helper, '/usr/bin/resize-journal-test')
binary(shutil.which('sed'), '/usr/bin/sed')

common = r'''
dir=/bulk/stratum-origin
fast=/fast/stratum-cache
id=$(sed -n 's/^id=//p' "$dir/volume.conf")
blocked() {
    if stratum open "$dir" >/tmp/blocked.log 2>&1; then exit 1; fi
    grep -q 'Pending resize intent' /tmp/blocked.log
    for f in /sys/block/loop*/loop/backing_file /sys/block/dm-*; do test ! -e "$f"; done
}
'''
first = vm('resize-partial-tail', setup + r'''
dir=/bulk/stratum-origin
fast=/fast/stratum-cache
stratum create /bulk /fast 128M 16M
dd if=/dev/urandom of="$dir/data/payload" bs=1M count=8
sync
echo PAYLOAD_EXPECTED "$(sha256sum "$dir/data/payload")"
test "$(stratum close "$dir")" = Closed
echo ORIGIN_EXPECTED "$(sha256sum "$dir/origin.img")"
echo CACHE_EXPECTED "$(sha256sum "$fast/cache.img")"
echo META_EXPECTED "$(sha256sum "$fast/metadata.img")"
echo MANIFEST_EXPECTED "$(sha256sum "$dir/volume.conf")"
''' + common + r'''
resize-journal-test begin "$id"
# All backing files must pass preflight before the first allocation.
chmod 644 "$fast/cache.img"
if resize-journal-test grow-both "$id" >/tmp/unsafe.log 2>&1; then exit 1; fi
grep -q 'Unsafe expansion backing' /tmp/unsafe.log
chmod 600 "$fast/cache.img"
test "$(stat -c %s "$dir/origin.img")" = 134217728
test "$(stat -c %s "$fast/cache.img")" = 16777216
echo UNSAFE_BACKING_REJECTED
loop=$(losetup --find --show --read-only --direct-io=on "$dir/origin.img")
if resize-journal-test grow-both "$id" >/tmp/attached.log 2>&1; then exit 1; fi
grep -q 'detached backing devices' /tmp/attached.log
losetup -d "$loop"
echo ATTACHED_GROWTH_REJECTED
# File-size limit forces the kernel allocation operation to fail.
if err=$( (trap '' XFSZ; ulimit -f 196608; resize-journal-test grow-both "$id") 2>&1); then exit 1; fi
echo "$err"
echo "$err" | grep -q 'Reserve expansion tail'
test "$(stat -c %s "$fast/cache.img")" = 16777216
blocked
echo ALLOCATION_FAILURE_BLOCKED
# Simulate a durable partially allocated tail, without touching old bytes.
fallocate -o 134217728 -l 16777216 "$dir/origin.img"
test "$(stat -c %s "$dir/origin.img")" = 150994944
sync
echo PARTIAL_TAIL_PERSISTED
echo CRASH_READY
sleep 90
''', disks, True)

hashes = {}
for label in ('PAYLOAD', 'ORIGIN', 'CACHE', 'META', 'MANIFEST'):
    match = re.search(r'^' + label + r'_EXPECTED ([0-9a-f]{64}) ', first, re.M)
    if not match:
        raise SystemExit('Missing hash: ' + label)
    hashes[label] = match.group(1)

vm('resize-origin-resume', both + common + r'''
resize-journal-test read "$id"
test "$(stat -c %s "$dir/origin.img")" = 150994944
test "$(stat -c %s "$fast/cache.img")" = 16777216
blocked
resize-journal-test grow-origin "$id"
test "$(stat -c %s "$dir/origin.img")" = 268435456
test "$(stat -c %s "$fast/cache.img")" = 16777216
blocked
echo ORIGIN_GROWTH_RESUMED
echo CRASH_READY
sleep 90
''', disks, True)

final = both + common + r'''
resize-journal-test read "$id"
blocked
resize-journal-test grow-both "$id"
# Repeating the exact same operation must be harmless.
resize-journal-test grow-both "$id"
test "$(stat -c %s "$dir/origin.img")" = 268435456
test "$(stat -c %s "$fast/cache.img")" = 33554432
test "$(stat -c %s "$fast/metadata.img")" = 134217728
blocked
echo BOTH_TAILS_RESERVED
origin_hash=$(dd if="$dir/origin.img" bs=1M count=128 | sha256sum | cut -d ' ' -f 1)
cache_hash=$(dd if="$fast/cache.img" bs=1M count=16 | sha256sum | cut -d ' ' -f 1)
meta_hash=$(sha256sum "$fast/metadata.img" | cut -d ' ' -f 1)
manifest_hash=$(sha256sum "$dir/volume.conf" | cut -d ' ' -f 1)
echo ORIGIN_RECOVERED "$origin_hash"
echo CACHE_RECOVERED "$cache_hash"
echo META_RECOVERED "$meta_hash"
echo MANIFEST_RECOVERED "$manifest_hash"
test "$origin_hash" = ORIGIN_HASH
test "$cache_hash" = CACHE_HASH
test "$meta_hash" = META_HASH
test "$manifest_hash" = MANIFEST_HASH
echo ORIGINAL_BYTES_UNCHANGED
origin=$(losetup --find --show --read-only --direct-io=on "$dir/origin.img")
e2fsck -fn "$origin"
fsctl attachro ext4 "$origin" /game
actual=$(sha256sum /game/payload | cut -d ' ' -f 1)
echo PAYLOAD_RECOVERED "$actual"
test "$actual" = PAYLOAD_HASH
fsctl detach /game
losetup -d "$origin"
blocked
test -f "$dir/resize.intent"
echo INTENT_RETAINED
fsctl detach /fast
fsctl detach /bulk
echo LAB_SUCCESS
trap - EXIT
poweroff -f
'''
for label, digest in hashes.items():
    final = final.replace(label + '_HASH', digest)
vm('resize-cache-resume', final, disks)
