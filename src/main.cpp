#include "provision.hpp"
#include "volume_commands.hpp"
#include "terminal.hpp"
#include <algorithm>
#include <charconv>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <sys/statfs.h>
#include <sys/statvfs.h>
#include <sys/utsname.h>
#include <unistd.h>
#include <linux/magic.h>

namespace fs = std::filesystem;
using Bytes = std::uint64_t;
constexpr Bytes MiB = 1024 * 1024;
constexpr Bytes GiB = 1024 * MiB;
constexpr Bytes metadata = 128 * MiB;
constexpr Bytes reserve = GiB;
constexpr Bytes block = 256 * 1024;

Bytes add(Bytes a, Bytes b) {
    if (b > std::numeric_limits<Bytes>::max() - a)
        throw std::runtime_error("Size exceeds supported range");
    return a + b;
}

Bytes size_of(std::string_view value) {
    auto digit = value.find_first_not_of("0123456789");
    if (digit == 0 || digit == std::string_view::npos)
        throw std::runtime_error("Use a positive whole size with M or G, such as 20G");
    Bytes n{};
    const auto result = std::from_chars(value.data(), value.data() + digit, n);
    const auto unit = value.substr(digit);
    const Bytes scale = (unit == "G" || unit == "GiB") ? GiB :
                        (unit == "M" || unit == "MiB") ? MiB : 0;
    if (result.ec != std::errc{} || !n || !scale ||
        n > std::numeric_limits<Bytes>::max() / scale)
        throw std::runtime_error("Invalid size: use a positive whole number with M or G");
    return n * scale;
}

struct Location {
    fs::path path;
    struct statfs info {};
    Bytes available{};
    std::string type;
    bool writable{};
};

Location inspect(const char* input) {
    if (std::any_of(input, input + std::strlen(input), [](unsigned char c) { return c < 32 || c == 127; }))
        throw std::runtime_error("Directory path contains control characters");
    std::error_code error;
    auto path = fs::canonical(input, error);
    if (error || !fs::is_directory(path, error) || error)
        throw std::runtime_error("Not an existing directory: " + std::string(input));
    if (std::any_of(path.native().begin(), path.native().end(), [](unsigned char c) { return c < 32 || c == 127; }))
        throw std::runtime_error("Resolved path contains control characters");
    Location out{};
    out.path = path;
    struct statvfs usage {};
    if (statfs(path.c_str(), &out.info) || statvfs(path.c_str(), &usage))
        throw std::runtime_error("Cannot inspect directory: " + path.string());
    if (usage.f_frsize == 0 || usage.f_bavail > std::numeric_limits<Bytes>::max() / usage.f_frsize)
        throw std::runtime_error("Invalid filesystem capacity");
    out.available = static_cast<Bytes>(usage.f_bavail) * usage.f_frsize;
    out.writable = access(path.c_str(), W_OK | X_OK) == 0 && !(usage.f_flag & ST_RDONLY);
    const auto type = static_cast<unsigned long>(out.info.f_type);
    out.type = type == EXT4_SUPER_MAGIC ? "ext2/3/4" : type == BTRFS_SUPER_MAGIC ? "btrfs" : "unsupported";
    return out;
}

bool same_filesystem(const Location& a, const Location& b) {
    return a.info.f_type == b.info.f_type &&
           std::memcmp(&a.info.f_fsid, &b.info.f_fsid, sizeof(a.info.f_fsid)) == 0;
}

bool executable(std::string_view name) {
    const char* raw = std::getenv("PATH");
    std::string_view path = raw ? raw : "";
    while (!path.empty()) {
        const auto end = path.find(':');
        const auto part = path.substr(0, end);
        if (!part.empty()) {
            auto file = fs::path(part) / name;
            std::error_code error;
            if (fs::is_regular_file(file, error) && access(file.c_str(), X_OK) == 0) return true;
        }
        if (end == std::string_view::npos) break;
        path.remove_prefix(end + 1);
    }
    return false;
}

bool module_known(std::string_view name) {
    std::error_code error;
    if (fs::exists(fs::path("/sys/module") / name, error)) return true;
    struct utsname system {};
    if (uname(&system)) return false;
    auto root = fs::path("/lib/modules") / system.release;
    std::string target(name);
    std::replace(target.begin(), target.end(), '_', '-');
    for (const char* index : {"modules.dep", "modules.builtin"}) {
        std::ifstream file(root / index);
        std::string line;
        while (std::getline(file, line)) {
            const auto colon = line.find(':');
            auto filename = fs::path(line.substr(0, colon)).filename().string();
            std::replace(filename.begin(), filename.end(), '_', '-');
            if (filename == target + ".ko" || filename.starts_with(target + ".ko.")) return true;
        }
    }
    return false;
}

void print_bytes(Bytes n) {
    std::cout << std::fixed << std::setprecision(2) << static_cast<long double>(n) / GiB << " GiB";
}

void show(const char* name, const Location& location, Bytes required) {
    std::cout << terminal::paint(name, terminal::Tone::heading) << ": "
              << location.path.string() << " (" << location.type << ")\n"
              << "  Available: ";
    print_bytes(location.available);
    std::cout << "\n  Required with reserve: ";
    print_bytes(required);
    std::cout << '\n';
}

int plan(char** argv, bool create = false, bool prepare_only = false, VolumeOwner owner = {}) {
    if (create) {
        require_lifecycle();
        if (prepare_only && !in_test_guest()) throw std::runtime_error("Raw preparation is guest-test only");
    }
    const auto origin_size = size_of(argv[4]);
    const auto cache_size = size_of(argv[5]);
    if (cache_size >= origin_size)
        throw std::runtime_error("Cache must be smaller than the origin");
    // Conservative prototype bound; metadata sizing is not yet validated for large caches.
    if (cache_size > 32 * GiB)
        throw std::runtime_error("This prototype only plans caches up to 32 GiB");
    const auto origin_required = add(origin_size, reserve);
    const auto cache_required = add(add(cache_size, metadata), reserve);
    const auto origin = inspect(argv[2]);
    const auto cache = inspect(argv[3]);
    bool ready = true;
    std::cout << terminal::paint(create ? "Stratum volume preparation" : "Stratum storage plan (read only)",
                                 terminal::Tone::heading) << "\n\n";
    show("Origin", origin, origin_required);
    show("Cache", cache, cache_required);
    std::cout << "\nMetadata allowance: 128 MiB\nCache block: " << block / 1024
              << " KiB\nMode: writethrough / SMQ\n\n";
    auto fail = [&](std::string_view message) {
        std::cout << terminal::paint("Blocked:", terminal::Tone::error) << ' ' << message << '\n';
        ready = false;
    };
    if (!origin.writable || !cache.writable) fail("Both directories must be writable by the current user");
    if (origin.type == "unsupported" || cache.type == "unsupported") fail("Backing filesystem must be ext-family or Btrfs");
    if (same_filesystem(origin, cache)) {
        std::cout << terminal::paint("Warning:", terminal::Tone::warning)
                  << " Both paths share a filesystem. No separate fast tier is demonstrated.\n";
        const auto combined = add(add(origin_size, cache_size), add(metadata, reserve));
        std::cout << "Combined requirement with shared reserve: ";
        print_bytes(combined);
        std::cout << '\n';
        if (combined > std::min(origin.available, cache.available)) fail("Insufficient combined free space");
    } else if (origin_required > origin.available || cache_required > cache.available) {
        fail("Insufficient free space");
    }
    if (cache.type == "btrfs") std::cout << "Btrfs cache files will need NOCOW before allocation.\n";
    for (const char* tool : {"dmsetup", "losetup", "mkfs.ext4", "e2fsck"})
        if (!executable(tool)) fail(std::string("Missing executable: ") + tool);
    if (cache.type == "btrfs" && !executable("chattr")) fail("Missing executable: chattr");
    for (const char* module : {"dm_cache", "dm_cache_smq", "loop"})
        if (!module_known(module)) fail(std::string("Kernel support not detected: ") + module);
    std::cout << '\n' << terminal::paint(ready ? "Preliminary checks passed." : "Plan blocked.",
                           ready ? terminal::Tone::success : terminal::Tone::error) << '\n';
    if (create && ready) {
        if (!in_test_guest()) {
            for (const char* module : {"dm_cache", "dm_cache_smq", "loop"})
                if (!fs::exists(fs::path("/sys/module") / module))
                    throw std::runtime_error(std::string("Load kernel module before creating a volume: ") + module);
            if (same_filesystem(origin, cache))
                throw std::runtime_error("Native pilot requires separate backing filesystems");
        }
        verify_privileged_directory(fs::absolute(argv[2]).lexically_normal());
        verify_privileged_directory(fs::absolute(argv[3]).lexically_normal());
        verify_privileged_directory(origin.path);
        verify_privileged_directory(cache.path);
        provision(origin.path, cache.path, origin_size, cache_size, !prepare_only);
        if (!prepare_only) return volume_command("initialize", (origin.path / "stratum-origin").c_str(), owner);
    } else std::cout << "No files or storage mappings were created.\n";
    return ready ? 0 : 1;
}

VolumeOwner parse_owner(std::string_view value) {
    const auto colon = value.find(':');
    if (colon == std::string_view::npos) throw std::runtime_error("Use numeric UID:GID for --owner");
    auto number = [](std::string_view part) {
        unsigned long n{};
        const auto r = std::from_chars(part.data(), part.data() + part.size(), n);
        if (r.ec != std::errc{} || r.ptr != part.data() + part.size() || n == 0 ||
            n >= std::numeric_limits<uid_t>::max() || n >= std::numeric_limits<gid_t>::max())
            throw std::runtime_error("Use nonzero numeric UID:GID for --owner");
        return n;
    };
    return {static_cast<uid_t>(number(value.substr(0, colon))),
            static_cast<gid_t>(number(value.substr(colon + 1)))};
}

void help() {
    std::cout << terminal::paint("Stratum", terminal::Tone::heading)
              << " - experimental hybrid storage for Linux\n\n"
              << terminal::paint("Usage:", terminal::Tone::label) << '\n'
              << "  stratum plan   <origin-dir> <cache-dir> <origin-size> <cache-size>\n"
              << "  stratum create <origin-dir> <cache-dir> <origin-size> <cache-size> [--owner UID:GID]\n"
              << "  stratum open   <volume-dir>\n"
              << "  stratum status <volume-dir>\n"
              << "  stratum close  <volume-dir>\n"
              << "  stratum resize-plan <volume-dir> <origin-size> <cache-size>\n"
              << "  stratum resize <volume-dir> <origin-size> <cache-size> (guest-test only)\n"
              << "  stratum resume-resize <volume-dir> (guest-test only)\n"
              << "  stratum --help | --version\n\n"
              << terminal::paint("Example:", terminal::Tone::label) << '\n'
              << "  stratum plan /mnt/media ~/cache 200G 20G\n\n"
              << "Sizes use binary M (MiB) or G (GiB).\n"
              << "Plan checks capacity without writing.\n"
#ifdef STRATUM_NATIVE_PILOT
              << "Experimental native lifecycle requires root. Use only disposable storage.\n";
#else
              << "Storage changes are guest-test only.\n";
#endif
}

int main(int argc, char** argv) {
    try {
        if (argc == 1 || (argc == 2 && std::string_view(argv[1]) == "--help")) { help(); return 0; }
        if (argc == 2 && std::string_view(argv[1]) == "--version") {
            std::cout << "Stratum " << STRATUM_VERSION
#ifdef STRATUM_NATIVE_PILOT
                      << " (native pilot)"
#else
                      << " (guest lifecycle only)"
#endif
                      << '\n';
            return 0;
        }
        if (argc == 6 && std::string_view(argv[1]) == "plan") return plan(argv);
        if (argc == 6 && std::string_view(argv[1]) == "create") return plan(argv, true);
        if (argc == 8 && std::string_view(argv[1]) == "create" && std::string_view(argv[6]) == "--owner")
            return plan(argv, true, false, parse_owner(argv[7]));
        if (argc == 7 && std::string_view(argv[1]) == "create" &&
            std::string_view(argv[6]) == "--prepare-only") return plan(argv, true, true);
        if (argc == 5 && std::string_view(argv[1]) == "resize-plan")
            return resize_volume(argv[2], size_of(argv[3]), size_of(argv[4]), true);
        if (argc == 5 && std::string_view(argv[1]) == "resize")
            return resize_volume(argv[2], size_of(argv[3]), size_of(argv[4]));
        if (argc == 3 && std::string_view(argv[1]) == "resume-resize")
            return resize_volume(argv[2], 0, 0);
        if (argc == 3) {
            const std::string_view command(argv[1]);
            if (command == "open" || command == "close" || command == "status")
                return volume_command(command, argv[2]);
        }
        help();
        std::cerr << "Invalid command or arguments.\n";
        return 2;
    } catch (const std::exception& error) {
        std::cerr << terminal::paint("Error:", terminal::Tone::error, STDERR_FILENO)
                  << ' ' << error.what() << '\n';
        return 2;
    }
}
