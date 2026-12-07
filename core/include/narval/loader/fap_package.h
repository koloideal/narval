#pragma once

#include <narval/domain/error.h>
#include <narval/domain/manifest.h>
#include <narval/loader/elf_file.h>

#include <span>

namespace narval {

struct FapPackage {
    ElfFile elf;
    FapManifest manifest;

    static Result<FapPackage> parse(std::span<const std::byte> bytes);
};

Result<FapManifest> parse_fap_manifest(std::span<const std::byte> data);

} // namespace narval
