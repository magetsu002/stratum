# Research and experiments

## Experiment results

| Experiment | Result |
| --- | --- |
| Basic caching | 256 reads in 9.56 ms with a warm cache vs 2.724 s without caching |
| Cache capacity | 74.95% hit rate and 3.44x faster completion with a 256 MiB cache |
| Block size | Tested 32, 64 and 256 KiB blocks |
| Sequential prefetch | No net performance improvement |
| Guest restart | 2,048 cache hits with zero misses after restart |
| Interrupted guest | Flushed test write survived forced termination and reopening |
| Cache removal | Origin remained readable and all 128 MiB matched the expected data |
| File-backed filesystem | Direct I/O enabled, e2fsck passed and recovered file hash matched |
| Cache eviction | 256 demotions and 512 total promotions |
| CLI provisioning | Exclusive allocation, collision rollback and matching recovered file hash |
| C++ storage lifecycle | Direct kernel loop and device-mapper ioctls, busy-close rejection, invalid metadata rollback and verified reopening |
| Cross-process lifecycle | Duplicate open protection, backing file identity checks, clean close and verified reopening |
| Complete CLI | Initial format, automatic mounting, cache statistics, refusal of unsafe paths and foreign mounts, preserved file hash |
| Capacity reservation | Allocated origin blocks retained after formatting and trimming |
| CLI fault injection | Seven guest boots, three forced terminations, allocation rollback, filesystem ENOSPC, missing cache, sparse backing file and corrupt metadata rejection |
| Physical USB and NVMe | 73.3x faster median warm-cache random reads, 100% hits across four warm passes; full-volume scan 4.3% slower than bare USB |
| Physical cache pressure | 1.18x overall read throughput, 3.56x faster original-region revisit, 26.48% cumulative hit rate, no evictions during the short run; all writes and the full origin verified |
| Native pilot permissions | Opt-in binary tested without guest boot flag; authorized application user can write while backing files and administrative commands remain restricted |

The raw logs are available in [results](../results/). Native pilot evidence is recorded in [native-pilot.log](../results/native-pilot.log).

The earlier performance experiments use NVMe-backed virtual disks and simulated HDD latency. The physical USB experiment uses a SanDisk Cruzer Blade connected at USB 2.0 and an internal NVMe SSD, with regular backing files and no simulated delay. Actual HDD and gaming performance has not been measured. The CLI fault tests also interrupt initialization and an unsynced workload. Previously committed data is checked after reopening. The tests do not guarantee persistence of unsynced writes or simulate physical drive power loss. Origin-only recovery was tested with the cache disk absent, using a read-only filesystem check and mount. There is no automatic cache-loss recovery command.

## Running the experiments

The experiments were tested on an Arch-based Linux system running kernel 7.2.5-1-cachyos. Other distributions have not been tested.

Requirements:

- QEMU/KVM with access to /dev/kvm
- Matching kernel image and modules
- initcpio BusyBox
- Python 3 and GCC
- cpio, zstd, kmod and device-mapper
- ext4 and Btrfs utilities for the filesystem experiment
- getfattr and setfattr for the complete CLI experiment

Run from the repository root as a regular user, not root. Each experiment creates a new private lab directory in your home directory using disposable backing files.

```sh
python3 experiments/basic_cache.py
python3 experiments/cache_capacity.py
python3 experiments/block_size_and_recovery.py
python3 experiments/migration_and_eviction.py
python3 experiments/file_backed_filesystem.py
python3 experiments/cli_provisioning.py  # Requires the built CLI
python3 experiments/cli_lifecycle.py    # Requires the built test binaries
python3 experiments/cli_cross_process.py # Requires the built CLI
python3 experiments/cli_kernel_handoff.py # Requires the built CLI
python3 experiments/cli_offline_expansion.py # Disposable guest only; see offline-expansion.md
python3 experiments/cli_resize_journal.py # Requires the built guest test
python3 experiments/cli_resize_journal_crash.py # Disposable VM kill and reboot
python3 experiments/cli_resize_backing_crash.py # Partial tail and two forced VM restarts
python3 experiments/cli_resize_finish.py # Guest transaction and publication recovery
python3 experiments/cli_resize_faults.py # Staged manifest and in-tool interruption
# Build the pre-resize CLI from bb918bf separately before running:
python3 experiments/cli_resize.py --legacy /absolute/path/to/old/stratum
python3 experiments/cli_resize_coexistence.py # Read-only preflight and independent live volume
python3 experiments/cli_complete.py      # Requires the built CLI
python3 experiments/cli_faults.py        # Requires the built CLI
python3 experiments/cli_native_permissions.py # Requires default and native pilot builds
```

The kernel handoff experiment temporarily removes the management executable from the guest PATH after a successful create, verifies existing and new data, restores the executable, checks the same mapping, and verifies both files after reopening and through the read-only origin. It tests steady-state management independence, not interruption during initialization or resizing.

For this functional experiment only, pass `--tcg` to use QEMU software emulation when KVM is unavailable. Do not interpret its timings as performance benchmarks.

For the physical USB experiment, provide an existing writable directory on a mounted removable USB filesystem:

```sh
python3 experiments/physical_tiers.py /path/to/usb
```

This creates a new 128 MiB test image on the USB and separate cache, metadata and reference images on the host filesystem. It does not format or pass through a physical drive. The measured working set is 8 MiB with a 32 MiB cache. Results are specific to this workload and are not an HDD or game benchmark.

```sh
python3 experiments/physical_pressure.py /path/to/usb
```

The pressure experiment uses a 256 MiB origin and 32 MiB cache, with 70% localized requests in shifting 16 MiB regions and 30% requests distributed across the origin. It compares seven identical passes on USB, NVMe and the hybrid device, then writes 128 distinct 4 KiB blocks and verifies the entire origin before and after removing the mapping. This is a short test, not proof of sustained eviction performance.
