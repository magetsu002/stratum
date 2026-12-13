#pragma once
#include <string_view>
#include <cstdint>
#include <filesystem>
#include <sys/types.h>

struct VolumeOwner {
    uid_t uid = 0;
    gid_t gid = 0;
};

int volume_command(std::string_view command, const char* directory, VolumeOwner owner = {});
bool in_test_guest();
void require_lifecycle();
void verify_privileged_directory(const std::filesystem::path& directory);

// Guest-only offline expansion; zero target sizes mean resume.
int resize_volume(const char* directory, std::uint64_t origin, std::uint64_t cache, bool plan_only = false);
