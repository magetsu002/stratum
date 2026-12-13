# Stratum

**Give slow storage a fast cache.**

Stratum is an experimental Linux utility for combining the capacity of an HDD with the speed of an SSD, without repartitioning either drive.

It uses the Linux device mapper and regular backing files. Applications see a normal ext4 filesystem.

> [!WARNING]
> Stratum is a research prototype. Native operation has been tested on one Arch-based system with disposable data. Do not use it for important files or as a substitute for backups.

## How it works

```text
     HDD / USB              SSD
     origin.img      cache.img + metadata.img
          |                    |
          +------- dm-cache ---+
                     |
               ext4 volume
                     |
                applications
```

Frequently accessed blocks move into the SSD cache. Writethrough mode keeps writes on the origin, and discard passdown is disabled to preserve allocated space.

No physical partitions are passed to dm-cache.

## Quick start

Requires Linux, a C++20 compiler, CMake and Python 3 for tests.

```sh
cmake -S . -B build/cli -DCMAKE_BUILD_TYPE=Release
cmake --build build/cli

./build/cli/stratum plan /mnt/media ~/cache 200G 20G
```

Planning is read-only. The directories must exist. M and G are binary MiB and GiB.

The default build restricts storage changes to the isolated test guest. See [installation and removal](docs/install.md) for staging and system installation.

## Commands

| Command | Purpose |
| --- | --- |
| `plan` | Check capacity and prerequisites without writing |
| `create` | Allocate, initialize and open a new volume |
| `open` | Reopen an existing volume without formatting |
| `status` | Inspect cache statistics and filesystem state |
| `close` | Safely close the filesystem and release the mapping |
| `resize-plan` | Check an offline expansion request without changing storage (guest or root native pilot) |
| `resize` | Expand a closed volume (guest-test only) |
| `resume-resize` | Resume a pending expansion (guest-test only) |

The CLI uses color in interactive terminals and plain text when redirected. Set `NO_COLOR=1` to disable color.

## Native pilot

The native build is explicitly opt-in. Build as a regular user:

```sh
cmake -S . -B build/native -DCMAKE_BUILD_TYPE=Release \
  -DBUILD_TESTING=OFF -DSTRATUM_ENABLE_NATIVE_PILOT=ON
cmake --build build/native
```

Use only dedicated, separately mounted ext4 or Btrfs backing filesystems under administrator-controlled paths. Load the loop, dm_cache and dm_cache_smq kernel modules first.

See the [native pilot guide](docs/native-pilot.md) for usage, permissions, limitations and safe shutdown.

## Performance

Measured on a SanDisk USB 2.0 flash drive and an internal NVMe SSD. The physical benchmarks use QEMU with direct I/O and no simulated delay.

| Workload | Result |
| --- | --- |
| Repeated 8 MiB hot region | **73.3x** faster median warm-cache reads |
| Shifting regions, 32 MiB cache | **1.18x** overall read throughput |
| Original-region revisit | **3.56x** faster |
| Mostly uncached full scan | 4.3% longer than bare USB |
| Native warmed 64 MiB file | 66% of NVMe throughput on the third pass |

The native test also retained its data and cache across a clean system reboot. No actual HDD or game performance has been measured.

## Research

The benchmarks are workload-specific, not general performance promises.

- [Research and experiment instructions](docs/research.md)
- [Raw benchmark and fault-injection logs](results/)
- [Native pilot evidence](results/native-pilot.log)

## Validation

```sh
./scripts/validate.sh
```

Builds and tests the CLI, compiles benchmark programs and checks archived results. It does not rerun virtual machine experiments. CI is manually triggered.

## Reference

[Linux dm-cache documentation](https://docs.kernel.org/admin-guide/device-mapper/cache.html)

## License

[MIT](LICENSE)
