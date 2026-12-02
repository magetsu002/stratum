#!/usr/bin/env python3
"""Verify mounted I/O without the Stratum executable in a disposable VM."""
import argparse
import pathlib

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument('--tcg', action='store_true', help='Use software emulation for functional testing only')
args = parser.parse_args()
vm_accel = 'tcg' if args.tcg else 'kvm'

provision_script = pathlib.Path(__file__).with_name('cli_provisioning.py')
prefix = provision_script.read_text().split('mkdir /fast/stratum-cache', 1)[0]
exec(compile(prefix + "'''\n", str(provision_script), 'exec'))
binary(shutil.which('mv'), '/usr/bin/mv')

init += r'''
dir=/bulk/stratum-origin
target=$dir/data
stratum create /bulk /fast 128M 16M
before=$(stratum status "$dir")
mapping=$(echo "$before" | grep '^Open: /dev/dm-')
echo "$before" | grep -qx 'Filesystem: mounted'
dd if=/dev/urandom of="$target/before" bs=1M count=8
sync
expected=$(sha256sum "$target/before")

# create has exited. Remove the executable from PATH inside this guest
# to demonstrate that no management invocation is needed for mounted I/O.
mv /usr/bin/stratum /usr/bin/stratum.saved
hash -r
test ! -e /usr/bin/stratum
if command -v stratum; then exit 1; fi
test "$(sha256sum "$target/before")" = "$expected"
dd if=/dev/urandom of="$target/after" bs=1M count=8
sync
after=$(sha256sum "$target/after")
test "$(sha256sum "$target/before")" = "$expected"
echo KERNEL_IO_WITHOUT_CLI_OK

mv /usr/bin/stratum.saved /usr/bin/stratum
report=$(stratum status "$dir")
test "$(echo "$report" | grep '^Open: /dev/dm-')" = "$mapping"
echo "$report" | grep -qx 'Filesystem: mounted'
test "$(stratum open "$dir")" = "Open: $target"
test "$(sha256sum "$target/after")" = "$after"
echo EXISTING_MAPPING_ADOPTED_OK

test "$(stratum close "$dir")" = Closed
stratum open "$dir"
test "$(sha256sum "$target/before")" = "$expected"
test "$(sha256sum "$target/after")" = "$after"
test "$(stratum close "$dir")" = Closed
for f in /sys/block/loop*/loop/backing_file /sys/block/dm-*; do test ! -e "$f"; done
echo REOPEN_OK

origin=$(losetup --find --show --read-only --direct-io=on "$dir/origin.img")
e2fsck -fn "$origin"
fsctl attachro ext4 "$origin" /game
test "$(sha256sum /game/before | cut -d ' ' -f 1)" = "$(echo "$expected" | cut -d ' ' -f 1)"
test "$(sha256sum /game/after | cut -d ' ' -f 1)" = "$(echo "$after" | cut -d ' ' -f 1)"
fsctl detach /game
losetup -d "$origin"
fsctl detach /fast
fsctl detach /bulk
echo ORIGIN_HASHES_OK
echo LAB_SUCCESS
trap - EXIT
poweroff -f
'''
binary(shutil.which('cut'), '/usr/bin/cut')
suffix = fs_script.read_text().split("(root/'init').write_text", 1)[1]
suffix = "(root/'init').write_text" + suffix
suffix = suffix.replace("256<<20", "2048<<20")
suffix = suffix.replace("panic=-1", "panic=-1 stratum.lifecycle_test=1")
suffix = suffix.replace("filesystem.log", "kernel-handoff.log")
exec(compile(suffix, str(fs_script), 'exec'))
