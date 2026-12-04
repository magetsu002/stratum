#include "resize_journal.hpp"
#include "resize_backing.hpp"
#include "resize_transaction.hpp"
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <sys/wait.h>
#include <unistd.h>

namespace {
void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}
template<class F> void rejects(F action) {
    try { action(); } catch (const std::exception&) { return; }
    throw std::runtime_error("Expected operation to be rejected");
}
bool guest() {
    std::ifstream input("/proc/cmdline");
    std::string word;
    while (input >> word) if (word == "stratum.lifecycle_test=1") return true;
    return false;
}
}

int main(int argc, char** argv) {
    try {
        require(getuid() == 0 && geteuid() == 0 && guest(), "Disposable guest only");
        require(argc == 3, "Expected command and identity");
        const std::string command(argv[1]);
        const std::filesystem::path dir("/bulk/stratum-origin");
        stratum::ResizeIntent intent{argv[2], 128ULL << 20, 16ULL << 20, 256ULL << 20, 32ULL << 20};
        stratum::VolumeLock lock(dir);
        if (command == "begin") {
            require(!lock.pending(), "Unexpected pending intent");
            auto invalid = intent;
            invalid.new_origin = invalid.old_origin / 2;
            rejects([&] { lock.begin(invalid); });
            require(!lock.pending(), "Invalid request created an intent");
            lock.begin(intent);
            require(lock.pending() && lock.read() == intent, "Intent not persisted");
            rejects([&] { lock.begin(intent); });
            std::cout << "INTENT_PERSISTED\n" << std::flush;
            // Abrupt process exit, without running destructors.
            _exit(0);
        } else if (command == "grow-origin" || command == "grow-both") {
            qualify_backing_growth(lock, intent, command == "grow-origin", dir, "/fast/stratum-cache");
        } else if (command == "finish" || command == "publish") {
            qualify_resize_finish(lock, intent, command == "publish", dir, "/fast/stratum-cache");
        } else if (command == "read") {
            require(lock.pending() && lock.read() == intent, "Intent mismatch");
            auto wrong = intent;
            wrong.new_origin += 1ULL << 20;
            rejects([&] { lock.retire(wrong); });
            require(lock.pending(), "Mismatched retirement removed intent");
            std::cout << "INTENT_REOPEN_OK\n";
        } else if (command == "retire") {
            lock.retire(intent);
            require(!lock.pending(), "Intent remains");
            std::cout << "INTENT_RETIRED\n";
        } else if (command == "reject") {
            require(lock.pending(), "Malformed marker not detected");
            rejects([&] { (void)lock.read(); });
            std::cout << "INVALID_INTENT_REJECTED\n";
        } else if (command == "lock") {
            const auto child = fork();
            require(child >= 0, "fork failed");
            if (child == 0) {
                try { stratum::VolumeLock other(dir); } catch (const std::exception&) { _exit(0); }
                _exit(1);
            }
            int status{};
            require(waitpid(child, &status, 0) == child && WIFEXITED(status) &&
                    WEXITSTATUS(status) == 0, "Concurrent lock was not rejected");
            std::cout << "LIFECYCLE_LOCK_OK\n";
        } else throw std::runtime_error("Unknown guest test");
        return 0;
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
