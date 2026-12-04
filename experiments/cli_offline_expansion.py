#!/usr/bin/env python3
"""Qualify offline expansion of existing Stratum volumes in a disposable VM."""
import argparse
import pathlib

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument('--tcg', action='store_true', help='Functional software emulation only')
args = parser.parse_args()
vm_accel = 'tcg' if args.tcg else 'kvm'
provision_script = pathlib.Path(__file__).with_name('cli_provisioning.py')
prefix = provision_script.read_text().split('mkdir /fast/stratum-cache', 1)[0]
exec(compile(prefix + "'''\n", str(provision_script), 'exec'))
for tool in ['resize2fs', 'blockdev', 'sed', 'cut']:
    binary(shutil.which(tool), '/usr/bin/' + tool)

init += r'''
dir=/bulk/stratum-origin
target=$dir/data
fast=/fast/stratum-cache
stratum create /bulk /fast 128M 16M
dd if=/dev/urandom of="$target/before" bs=1M count=8
sync
expected=$(sha256sum "$target/before")
stratum status "$dir"
test "$(stratum close "$dir")" = Closed

# The following are guest-only kernel qualification steps, not a user-facing
# resize command. Never grow the origin filesystem behind a retained cache.
check_detached() {
    for f in /sys/block/loop*/loop/backing_file /sys/block/dm-*; do
        test ! -e "$f"
    done
}
expect_incomplete_blocked() {
    if stratum open "$dir" >/tmp/resize-blocked.log 2>&1; then
        echo UNEXPECTED_OPEN
        exit 1
    fi
    grep -q 'incorrectly sized' /tmp/resize-blocked.log
    check_detached
    echo INCOMPLETE_MANIFEST_BLOCKED
}
update_manifest() {
    # Keep the format-marker xattr on the existing inode. Not crash-atomic.
    sed -e "s/^origin_bytes=.*/origin_bytes=$1/" \
        -e "s/^cache_bytes=.*/cache_bytes=$2/" "$dir/volume.conf" >/tmp/expanded.conf
    cat /tmp/expanded.conf >"$dir/volume.conf"
    sync
}
check_detached
# Cache-only growth: leave origin and cache metadata unchanged.
fallocate -o 16777216 -l 16777216 "$fast/cache.img"
sync
test "$(stat -c %s "$fast/cache.img")" = 33554432
expect_incomplete_blocked
update_manifest 134217728 33554432
stratum open "$dir"
test "$(sha256sum "$target/before")" = "$expected"
stratum status "$dir" | grep -E '^Cache blocks: [0-9]+/128$'
test "$(stratum close "$dir")" = Closed
check_detached
echo CACHE_EXPANSION_OK

# Origin growth through the cache mapping keeps existing cached data coherent.
fallocate -o 134217728 -l 134217728 "$dir/origin.img"
sync
test "$(stat -c %s "$dir/origin.img")" = 268435456
expect_incomplete_blocked
origin=$(losetup --find --show --direct-io=on "$dir/origin.img")
cache=$(losetup --find --show --direct-io=on "$fast/cache.img")
meta=$(losetup --find --show --direct-io=on "$fast/metadata.img")
dmsetup --noudevsync --noudevrules create resize-lab --table "0 524288 cache $meta $cache $origin 512 2 writethrough no_discard_passdown smq 0"
dmsetup mknodes
test "$(blockdev --getsize64 /dev/mapper/resize-lab)" = 268435456
e2fsck -fn /dev/mapper/resize-lab
# resize2fs requires a recorded forced check, not only a read-only scan.
e2fsck -fp /dev/mapper/resize-lab
resize2fs /dev/mapper/resize-lab
sync
e2fsck -fn /dev/mapper/resize-lab
dmsetup --noudevsync --noudevrules remove resize-lab
losetup -d "$meta" "$cache" "$origin"
check_detached
expect_incomplete_blocked
update_manifest 268435456 33554432
stratum open "$dir"
test "$(sha256sum "$target/before")" = "$expected"
# The new file alone exceeds the entire old 128 MiB volume.
dd if=/dev/urandom of="$target/after" bs=1M count=144
sync
after=$(sha256sum "$target/after")
test "$(stratum close "$dir")" = Closed
stratum open "$dir"
test "$(sha256sum "$target/before")" = "$expected"
test "$(sha256sum "$target/after")" = "$after"
test "$(stratum close "$dir")" = Closed
check_detached
echo ORIGIN_EXPANSION_OK

origin=$(losetup --find --show --read-only --direct-io=on "$dir/origin.img")
e2fsck -fn "$origin"
fsctl attachro ext4 "$origin" /game
test "$(sha256sum /game/before | cut -d ' ' -f 1)" = "$(echo "$expected" | cut -d ' ' -f 1)"
test "$(sha256sum /game/after | cut -d ' ' -f 1)" = "$(echo "$after" | cut -d ' ' -f 1)"
echo BEFORE_EXPECTED "$expected"
echo BEFORE_RECOVERED "$(sha256sum /game/before)"
echo AFTER_EXPECTED "$after"
echo AFTER_RECOVERED "$(sha256sum /game/after)"
fsctl detach /game
losetup -d "$origin"
check_detached
fsctl detach /fast
fsctl detach /bulk
echo ORIGIN_HASHES_OK
echo LAB_SUCCESS
trap - EXIT
poweroff -f
'''
suffix = fs_script.read_text().split("(root/'init').write_text", 1)[1]
suffix = "(root/'init').write_text" + suffix
suffix = suffix.replace("256<<20", "2048<<20")
suffix = suffix.replace("panic=-1", "panic=-1 stratum.lifecycle_test=1")
suffix = suffix.replace("filesystem.log", "offline-expansion.log")
exec(compile(suffix, str(fs_script), 'exec'))
