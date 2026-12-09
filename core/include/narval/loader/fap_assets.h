#pragma once

#include <cstddef>
#include <filesystem>
#include <narval/domain/error.h>
#include <narval/loader/elf_file.h>
#include <string>

namespace narval {

// Extracts the embedded .fapassets archive of a fap into the virtual storage
// root, mirroring what the firmware loader does in application_assets.c:
// archive entries land at /ext/apps_assets/<appid>/ relative paths.
// Returns success-with-noop when the image carries no assets section.
Result<bool> extract_fap_assets(
    const ElfFile& elf,
    std::span<const std::byte> fap_bytes,
    const std::filesystem::path& vfs_root,
    const std::string& appid);

} // namespace narval
