#include <narval/loader/fap_package.h>

#include <narval/domain/binary_reader.h>

#include <algorithm>

namespace narval {
namespace {

Error manifest_error(std::string message) {
    return Error::make(ErrorCode::InvalidFormat, "FAP manifest: " + std::move(message));
}

template<typename T>
Result<T> require_manifest_field(Result<T> result, const char* field) {
    if(!result) {
        return Result<T>::failure(Error::make(
            result.error().code,
            std::string("FAP manifest: failed to read ") + field + ": " + result.error().message));
    }
    return result;
}

} // namespace

Result<FapManifest> parse_fap_manifest(std::span<const std::byte> data) {
    if(data.size() < FapManifest::serialized_size) {
        return Result<FapManifest>::failure(manifest_error("section is smaller than manifest v1"));
    }

    FapManifest manifest;

    auto magic = require_manifest_field(detail::read_le32(data, 0), "manifest_magic");
    if(!magic) return Result<FapManifest>::failure(magic.error());
    manifest.magic = magic.value();

    auto version = require_manifest_field(detail::read_le32(data, 4), "manifest_version");
    if(!version) return Result<FapManifest>::failure(version.error());
    manifest.manifest_version = version.value();

    auto api_minor = require_manifest_field(detail::read_le16(data, 8), "api_version.minor");
    if(!api_minor) return Result<FapManifest>::failure(api_minor.error());
    auto api_major = require_manifest_field(detail::read_le16(data, 10), "api_version.major");
    if(!api_major) return Result<FapManifest>::failure(api_major.error());
    manifest.api_version.minor = api_minor.value();
    manifest.api_version.major = api_major.value();

    auto target = require_manifest_field(detail::read_le16(data, 12), "hardware_target_id");
    if(!target) return Result<FapManifest>::failure(target.error());
    manifest.hardware_target_id = target.value();

    auto stack = require_manifest_field(detail::read_le16(data, 14), "stack_size");
    if(!stack) return Result<FapManifest>::failure(stack.error());
    manifest.stack_size = stack.value();

    auto app_version = require_manifest_field(detail::read_le32(data, 16), "app_version");
    if(!app_version) return Result<FapManifest>::failure(app_version.error());
    manifest.app_version = app_version.value();

    std::size_t name_length = 0;
    while(name_length < FapManifest::max_name_length && data[20 + name_length] != std::byte{0}) {
        ++name_length;
    }
    manifest.name.reserve(name_length);
    for(std::size_t i = 0; i < name_length; ++i) {
        manifest.name.push_back(static_cast<char>(data[20 + i]));
    }

    manifest.has_icon = data[52] != std::byte{0};
    for(std::size_t i = 0; i < FapManifest::max_icon_size; ++i) {
        manifest.icon[i] = static_cast<std::uint8_t>(data[53 + i]);
    }

    if(manifest.magic != FapManifest::expected_magic) {
        return Result<FapManifest>::failure(manifest_error("bad magic"));
    }
    if(manifest.manifest_version != FapManifest::supported_version) {
        return Result<FapManifest>::failure(Error::make(
            ErrorCode::Unsupported,
            "FAP manifest: unsupported manifest version " + std::to_string(manifest.manifest_version)));
    }

    return Result<FapManifest>::success(std::move(manifest));
}

Result<FapPackage> FapPackage::parse(std::span<const std::byte> bytes) {
    auto elf_result = ElfFile::parse(bytes);
    if(!elf_result) {
        return Result<FapPackage>::failure(elf_result.error());
    }

    ElfFile elf = std::move(elf_result.value());
    if(elf.type() != 1) {
        return Result<FapPackage>::failure(Error::make(
            ErrorCode::InvalidFormat,
            "FAP: expected ET_REL relocatable ELF"));
    }

    const ElfSection* meta_section = elf.find_section(".fapmeta");
    if(meta_section == nullptr) {
        return Result<FapPackage>::failure(Error::make(
            ErrorCode::InvalidFormat,
            "FAP: missing .fapmeta section"));
    }

    auto meta_data = elf.section_data(*meta_section);
    if(!meta_data) {
        return Result<FapPackage>::failure(meta_data.error());
    }

    auto manifest = parse_fap_manifest(meta_data.value());
    if(!manifest) {
        return Result<FapPackage>::failure(manifest.error());
    }

    return Result<FapPackage>::success(FapPackage{std::move(elf), std::move(manifest.value())});
}

} // namespace narval
