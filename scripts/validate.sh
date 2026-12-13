#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "${BASH_SOURCE[0]}")/.."

cmake -S . -B build/cli -DCMAKE_BUILD_TYPE=Release
cmake --build build/cli --parallel
ctest --test-dir build/cli --output-on-failure

python3 -W error::SyntaxWarning -m py_compile experiments/*.py
mkdir -p build
for source in experiments/*.c; do
    gcc -std=gnu17 -O2 -Wall -Wextra -Werror -pthread "$source" -o "build/$(basename "$source" .c)"
done

for log in results/{01-basic,02-pressure,adaptive,aging,reboot,crash-reopen,cache-absent,filesystem}.log; do
    grep -qx LAB_SUCCESS "$log"
done
grep -qx CRASH_READY results/interruption.log
if grep -qiE 'LAB_FAILURE|mismatch block' results/*.log; then
    echo "Unexpected failure marker in archived results" >&2
    exit 1
fi
expected=$(awk '/^EXPECTED / {print $2}' results/filesystem.log)
recovered=$(awk '/^RECOVERED / {print $2}' results/filesystem.log)
test -n "$expected"
test "$expected" = "$recovered"
grep -qx LAB_SUCCESS results/cli-provisioning.log
grep -qx ROLLBACK_OK results/cli-provisioning.log
grep -qx COLLISION_OK results/cli-provisioning.log
expected=$(awk '/^EXPECTED / {print $2}' results/cli-provisioning.log)
recovered=$(awk '/^RECOVERED / {print $2}' results/cli-provisioning.log)
test -n "$expected"
test "$expected" = "$recovered"
for marker in LAB_SUCCESS ALIAS_ROLLBACK_OK LOOP_ROLLBACK_OK TABLE_ROLLBACK_OK BUSY_CLOSE_OK CLEAN_CLOSE_OK REOPEN_OK; do
    grep -qx "$marker" results/cli-lifecycle.log
done
expected=$(awk '/^EXPECTED / {print $2}' results/cli-lifecycle.log)
recovered=$(awk '/^RECOVERED / {print $2}' results/cli-lifecycle.log)
test -n "$expected"
test "$expected" = "$recovered"
for marker in LAB_SUCCESS EXTERNAL_LOOP_OK DUPLICATE_OPEN_OK BUSY_CLOSE_OK IDENTITY_MISMATCH_OK CLEAN_CLOSE_OK REOPEN_OK; do
    grep -qx "$marker" results/cli-cross-process.log
done
expected=$(awk '/^EXPECTED / {print $2}' results/cli-cross-process.log)
recovered=$(awk '/^RECOVERED / {print $2}' results/cli-cross-process.log)
test -n "$expected"
test "$expected" = "$recovered"
for marker in LAB_SUCCESS PRIVILEGE_PATH_OK SYMLINK_REJECTION_OK RESERVATION_OK CREATE_OK STATISTICS_OK BUSY_CLOSE_OK CLEAN_CLOSE_OK MOUNTPOINT_OK NO_REFORMAT_OK FOREIGN_MOUNT_OK REOPEN_OK; do
    grep -qx "$marker" results/cli-complete.log
done
expected=$(awk '/^EXPECTED / {print $2}' results/cli-complete.log)
recovered=$(awk '/^RECOVERED / {print $2}' results/cli-complete.log)
test -n "$expected"
test "$expected" = "$recovered"
for name in cli-crash cli-unsynced-crash cli-init-interrupt; do
    grep -qx CRASH_READY "results/$name.log"
done
for name in cli-crash-reopen cli-unsynced-reopen cli-cache-absent cli-init-reopen; do
    grep -qx LAB_SUCCESS "results/$name.log"
done
grep -qx ALLOCATION_ROLLBACK_OK results/cli-crash.log
for marker in RESTART_OK FILESYSTEM_FULL_OK MISSING_FILE_OK SPARSE_REJECTION_OK SPARSE_CLOSE_OK CORRUPT_METADATA_OK; do
    grep -qx "$marker" results/cli-crash-reopen.log
done
grep -qx COMMITTED_DATA_OK results/cli-unsynced-reopen.log
grep -qx MISSING_TIER_OK results/cli-cache-absent.log
grep -qx INIT_INTERRUPTION_OK results/cli-init-reopen.log
expected=$(awk '/^EXPECTED / {print $2}' results/cli-crash.log)
test -n "$expected"
for name in cli-crash-reopen cli-unsynced-reopen cli-cache-absent; do
    recovered=$(awk '/^RECOVERED / {print $2}' "results/$name.log")
    test "$expected" = "$recovered"
done
grep -qx LAB_SUCCESS results/physical-tiers.log
test "$(grep -c '^RESULT .*verified=yes$' results/physical-tiers.log)" -eq 17
grep -qx LAB_SUCCESS results/physical-pressure.log
grep -qx ORIGIN_WRITE_OK results/physical-pressure.log
test "$(grep -c '^RESULT .*verified=yes$' results/physical-pressure.log)" -eq 26
grep -q '^RESULT verify /dev/mapper/hybrid .*verified=yes$' results/physical-pressure.log
grep -q '^RESULT verify /dev/vda .*verified=yes$' results/physical-pressure.log
for marker in LAB_SUCCESS NATIVE_GATE_OK USER_ACCESS_OK CLOSED_ACCESS_OK NATIVE_REOPEN_OK; do
    grep -qx "$marker" results/native-permissions.log
done
grep -qx NATIVE_REBOOT_OK results/native-pilot.log
grep -qx 'REBOOT_SQLITE_OK 10000' results/native-pilot.log
test "$(awk '/^PAYLOAD_SHA256 / {print $2}' results/native-pilot.log)" = "$(awk '/^REBOOT_SHA256 / {print $2}' results/native-pilot.log)"
for marker in NATIVE_ORIGIN_RECOVERY_OK NATIVE_RESTORE_OK; do
    grep -qx "$marker" results/native-pilot.log
done
expected=$(awk '/^PAYLOAD_SHA256 / {print $2}' results/native-pilot.log)
test -n "$expected"
for marker in ORIGIN_RECOVERY_SHA256 RESTORED_SHA256; do
    test "$expected" = "$(awk -v marker="$marker" '$1 == marker {print $2}' results/native-pilot.log)"
done
for log in results/offline-expansion-{kvm,tcg}.log; do
    test "$(grep -c '^INCOMPLETE_MANIFEST_BLOCKED$' "$log")" -eq 3
    for marker in CACHE_EXPANSION_OK ORIGIN_EXPANSION_OK ORIGIN_HASHES_OK LAB_SUCCESS; do
        grep -qx "$marker" "$log"
    done
    for payload in BEFORE AFTER; do
        expected=$(awk -v marker="${payload}_EXPECTED" '$1 == marker {print $2}' "$log")
        recovered=$(awk -v marker="${payload}_RECOVERED" '$1 == marker {print $2}' "$log")
        test -n "$expected"
        test "$expected" = "$recovered"
    done
    grep -q '^FS_EXIT 0 ' "$log"
done
for marker in LIFECYCLE_LOCK_OK INTENT_PERSISTED INTENT_REOPEN_OK INTENT_RETIRED BACKING_BYTES_UNCHANGED LAB_SUCCESS; do
    grep -qx "$marker" results/resize-journal.log
done
test "$(grep -c '^LIFECYCLE_BLOCKED$' results/resize-journal.log)" -eq 3
test "$(grep -c '^INVALID_INTENT_REJECTED$' results/resize-journal.log)" -eq 2
grep -q '^FS_EXIT 0 ' results/resize-journal.log
for marker in INTENT_PERSISTED CRASH_READY 'BOOT_EXIT resize-intent-crash -9' INTENT_REOPEN_OK REBOOT_INTENT_BLOCKED INTENT_RETIRED LAB_SUCCESS 'BOOT_EXIT resize-intent-reboot 0'; do
    grep -qx "$marker" results/resize-journal-crash.log
done
expected=$(awk '$1 == "EXPECTED" {print $2}' results/resize-journal-crash.log)
test -n "$expected"
test "$expected" = "$(awk '$1 == "RECOVERED" {print $2}' results/resize-journal-crash.log)"
log=results/resize-backing-crash.log
for marker in UNSAFE_BACKING_REJECTED ATTACHED_GROWTH_REJECTED ALLOCATION_FAILURE_BLOCKED PARTIAL_TAIL_PERSISTED ORIGIN_GROWTH_RESUMED BOTH_TAILS_RESERVED ORIGINAL_BYTES_UNCHANGED INTENT_RETAINED LAB_SUCCESS 'BOOT_EXIT resize-partial-tail -9' 'BOOT_EXIT resize-origin-resume -9' 'BOOT_EXIT resize-cache-resume 0'; do
    grep -qx "$marker" "$log"
done
test "$(grep -c '^CRASH_READY$' "$log")" -eq 2
test "$(grep -c '^ORIGIN_TAIL_RESERVED$' "$log")" -eq 3
test "$(grep -c '^CACHE_TAIL_RESERVED$' "$log")" -eq 2
for name in PAYLOAD ORIGIN CACHE META MANIFEST; do
    expected=$(awk -v marker="${name}_EXPECTED" '$1 == marker {print $2}' "$log")
    test -n "$expected"
    test "$expected" = "$(awk -v marker="${name}_RECOVERED" '$1 == marker {print $2}' "$log")"
done
log=results/resize-finish.log
for marker in INTENT_PERSISTED PUBLISHED_INTENT_BLOCKED CRASH_READY 'BOOT_EXIT resize-published-crash -9' INTENT_REOPEN_OK RESIZE_TRANSACTION_COMPLETE EXPANDED_PAYLOADS_VERIFIED LAB_SUCCESS 'BOOT_EXIT resize-published-resume 0'; do
    grep -qx "$marker" "$log"
done
test "$(grep -c '^FILESYSTEM_EXPANSION_VERIFIED$' "$log")" -eq 2
test "$(grep -c '^MANIFEST_PUBLICATION_VERIFIED$' "$log")" -eq 2
for prefix in '' EXTRA_; do
    expected=$(awk -v marker="${prefix}EXPECTED" '$1 == marker {print $2}' "$log")
    test -n "$expected"
    test "$expected" = "$(awk -v marker="${prefix}RECOVERED" '$1 == marker {print $2}' "$log")"
done
log=results/resize-faults.log
for marker in MANIFEST_STAGED STAGED_RESUME_OK RESIZE_TOOL_WRITE_COMPLETED TOOL_RESUME_OK 'BOOT_EXIT resize-staged-crash -9' 'BOOT_EXIT resize-staged-resume 0' 'BOOT_EXIT resize-tool-crash -9' 'BOOT_EXIT resize-tool-resume 0'; do
    grep -qx "$marker" "$log"
done
test "$(grep -c '^CRASH_READY$' "$log")" -eq 2
test "$(grep -c '^LAB_SUCCESS$' "$log")" -eq 2
test "$(awk '$1 == "EXPECTED" {print $2; exit}' "$log")" = "$(awk '$1 == "STAGED_RECOVERED" {print $2}' "$log")"
test "$(awk '$1 == "EXPECTED" {v=$2} END {print v}' "$log")" = "$(awk '$1 == "TOOL_RECOVERED" {print $2}' "$log")"
log=results/resize-cli.log
for marker in CLI_INVALID_REQUESTS_REJECTED LEGACY_BARRIER_OK CRASH_READY 'BOOT_EXIT resize-cli-crash -9' SINGLE_TIER_GROWTH_OK CLI_RESIZE_OK LAB_SUCCESS 'BOOT_EXIT resize-cli-resume 0'; do
    grep -qx "$marker" "$log"
done
test "$(grep -c '^RESIZE_TRANSACTION_COMPLETE$' "$log")" -eq 3
for prefix in '' EXTRA_; do
    expected=$(awk -v marker="${prefix}EXPECTED" '$1 == marker {print $2}' "$log")
    test -n "$expected"
    test "$expected" = "$(awk -v marker="${prefix}RECOVERED" '$1 == marker {print $2}' "$log")"
done
for marker in PLAN_BYTES_UNCHANGED CAPACITY_FAILURE_UNCHANGED OWN_ATTACHMENT_REJECTED UNRELATED_VOLUME_PRESERVED LAB_SUCCESS 'BOOT_EXIT resize-coexistence 0'; do
    grep -qx "$marker" results/resize-coexistence.log
done
for marker in NATIVE_GATE_OK NATIVE_RESIZE_PLAN_UNCHANGED LAB_SUCCESS; do
    grep -qx "$marker" results/native-resize-plan.log
done
grep -q '^FS_EXIT 0 ' results/native-resize-plan.log
echo "Local validation passed."
