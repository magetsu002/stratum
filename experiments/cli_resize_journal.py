#!/usr/bin/env python3
"""Exercise the resize intent lifecycle gate in a disposable VM."""
import pathlib

provision_script = pathlib.Path(__file__).with_name('cli_provisioning.py')
prefix = provision_script.read_text().split('mkdir /fast/stratum-cache', 1)[0]
exec(compile(prefix + "'''\n", str(provision_script), 'exec'))
helper = fs_script.parent.parent / 'build' / 'cli' / 'stratum-resize-journal-guest'
if not helper.is_file():
    sys.exit('Build the C++ guest test first')
binary(helper, '/usr/bin/resize-journal-test')
for tool in ['sed', 'ln']:
    binary(shutil.which(tool), '/usr/bin/' + tool)

init += r'''
dir=/bulk/stratum-origin
stratum create /bulk /fast 128M 16M
dd if=/dev/urandom of="$dir/data/payload" bs=1M count=8
sync
expected=$(sha256sum "$dir/data/payload")
test "$(stratum close "$dir")" = Closed
id=$(sed -n 's/^id=//p' "$dir/volume.conf")
resize-journal-test lock "$id"
before=$(sha256sum "$dir/volume.conf" "$dir/origin.img" /fast/stratum-cache/cache.img /fast/stratum-cache/metadata.img)
blocked() {
    for command in open close status; do
        if stratum "$command" "$dir" >/tmp/blocked.log 2>&1; then exit 1; fi
        grep -q 'Pending resize intent' /tmp/blocked.log
    done
    for f in /sys/block/loop*/loop/backing_file /sys/block/dm-*; do test ! -e "$f"; done
    echo LIFECYCLE_BLOCKED
}
resize-journal-test begin "$id"
blocked
resize-journal-test read "$id"
resize-journal-test retire "$id"
# A torn or invalid journal must fail closed, not be silently ignored.
echo STRATUM_RESIZE_V1 >"$dir/resize.intent"
chmod 600 "$dir/resize.intent"
blocked
resize-journal-test reject "$id"
rm "$dir/resize.intent"
ln -s /missing "$dir/resize.intent"
blocked
resize-journal-test reject "$id"
rm "$dir/resize.intent"
test "$(sha256sum "$dir/volume.conf" "$dir/origin.img" /fast/stratum-cache/cache.img /fast/stratum-cache/metadata.img)" = "$before"
echo BACKING_BYTES_UNCHANGED
stratum open "$dir"
test "$(sha256sum "$dir/data/payload")" = "$expected"
test "$(stratum close "$dir")" = Closed
fsctl detach /fast
fsctl detach /bulk
echo LAB_SUCCESS
trap - EXIT
poweroff -f
'''
suffix = fs_script.read_text().split("(root/'init').write_text", 1)[1]
suffix = "(root/'init').write_text" + suffix
suffix = suffix.replace("256<<20", "2048<<20")
suffix = suffix.replace("panic=-1", "panic=-1 stratum.lifecycle_test=1")
suffix = suffix.replace("filesystem.log", "resize-journal.log")
exec(compile(suffix, str(fs_script), 'exec'))
