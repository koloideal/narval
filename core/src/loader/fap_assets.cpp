#include <narval/loader/fap_assets.h>

#include <cstdint>
#include <fstream>

// Binary layout of the .fapassets section, from firmware
// lib/flipper_application/application_assets.c:
//   u32 magic 0x4F4C5A44, u32 version 1, u32 dirs_count, u32 files_count
//   signature: u32 length + bytes
//   dirs:  count x (u32 length + path bytes)
//   files: count x (u32 path length + path bytes, u32 data length + data bytes)
namespace narval {
namespace {

constexpr std::uint32_t assets_magic = 0x4f4c5a44;

struct Reader {
    std::span<const std::byte> data;
    std::size_t position = 0;

    bool u32(std::uint32_t& out) {
        if(position + 4 > data.size()) return false;
        out = static_cast<std::uint32_t>(data[position])
            | static_cast<std::uint32_t>(data[position + 1]) << 8
            | static_cast<std::uint32_t>(data[position + 2]) << 16
            | static_cast<std::uint32_t>(data[position + 3]) << 24;
        position += 4;
        return true;
    }

    bool blob(std::span<const std::byte>& out, std::uint32_t length) {
        if(position + length > data.size()) return false;
        out = data.subspan(position, length);
        position += length;
        return true;
    }
};

Error assets_error(const std::string& message) {
    return Error::make(ErrorCode::InvalidFormat, "fap assets: " + message);
}

// Archive path entries are length-prefixed but frequently carry a trailing
// NUL terminator inside that length — firmware consumers never notice because
// they treat the bytes as a cstring. The terminator is stripped here so the
// path semantics are explicit instead of accidental.
std::string normalized_entry_path(std::string relative) {
    if(!relative.empty() && relative.back() == '\0') relative.pop_back();
    return relative;
}

// Anything absolute or escaping upward would write outside the per-app jail,
// so those entries are rejected rather than normalized into compliance.
bool path_safe(const std::string& relative) {
    if(relative.empty() || relative.front() == '/' || relative.front() == '\\') return false;
    if(relative.find('\0') != std::string::npos) return false;
    for(const auto& component : std::filesystem::path{relative}) {
        if(component.string() == "..") return false;
    }
    return true;
}

} // namespace

Result<bool> extract_fap_assets(
    const ElfFile& elf,
    std::span<const std::byte> fap_bytes,
    const std::filesystem::path& vfs_root,
    const std::string& appid) {

    const ElfSection* section = elf.find_section(".fapassets");
    if(section == nullptr || section->size == 0) {
        return Result<bool>::success(false);
    }
    if(static_cast<std::uint64_t>(section->offset) + section->size > fap_bytes.size()) {
        return Result<bool>::failure(assets_error("section outside file bounds"));
    }

    Reader reader{fap_bytes.subspan(section->offset, section->size)};
    std::uint32_t magic = 0;
    std::uint32_t version = 0;
    std::uint32_t dirs_count = 0;
    std::uint32_t files_count = 0;
    if(!reader.u32(magic) || !reader.u32(version) || !reader.u32(dirs_count) || !reader.u32(files_count)) {
        return Result<bool>::failure(assets_error("truncated header"));
    }
    if(magic != assets_magic || version != 1) {
        return Result<bool>::failure(assets_error("bad magic or version"));
    }
    if(dirs_count > 4096 || files_count > 16384) {
        return Result<bool>::failure(assets_error("implausible entry counts"));
    }

    // Signature blob: present in the archive but only used by the firmware to
    // skip re-extraction; Narval extracts fresh every load.
    std::uint32_t signature_length = 0;
    std::span<const std::byte> signature;
    if(!reader.u32(signature_length) || !reader.blob(signature, signature_length)) {
        return Result<bool>::failure(assets_error("truncated signature"));
    }

    const std::filesystem::path base = vfs_root / "ext" / "apps_assets" / appid;
    std::error_code error;

    for(std::uint32_t i = 0; i < dirs_count; ++i) {
        std::uint32_t length = 0;
        std::span<const std::byte> path_bytes;
        if(!reader.u32(length) || length == 0 || length > 1024 || !reader.blob(path_bytes, length)) {
            return Result<bool>::failure(assets_error("truncated directory entry"));
        }
        const std::string relative = normalized_entry_path(
            std::string{reinterpret_cast<const char*>(path_bytes.data()), length});
        if(!path_safe(relative)) {
            return Result<bool>::failure(assets_error("unsafe directory path"));
        }
        std::filesystem::create_directories(base / relative, error);
        if(error) {
            return Result<bool>::failure(assets_error("cannot create dir: " + relative));
        }
    }

    for(std::uint32_t i = 0; i < files_count; ++i) {
        std::uint32_t path_length = 0;
        std::span<const std::byte> path_bytes;
        if(!reader.u32(path_length) || path_length == 0 || path_length > 1024 || !reader.blob(path_bytes, path_length)) {
            return Result<bool>::failure(assets_error("truncated file path entry"));
        }
        std::uint32_t data_length = 0;
        std::span<const std::byte> file_data;
        if(!reader.u32(data_length) || !reader.blob(file_data, data_length)) {
            return Result<bool>::failure(assets_error("truncated file data"));
        }
        const std::string relative = normalized_entry_path(
            std::string{reinterpret_cast<const char*>(path_bytes.data()), path_length});
        if(!path_safe(relative)) {
            return Result<bool>::failure(assets_error("unsafe file path"));
        }
        const std::filesystem::path target = base / relative;
        std::filesystem::create_directories(target.parent_path(), error);
        std::ofstream stream(target, std::ios::binary | std::ios::trunc);
        if(!stream) {
            return Result<bool>::failure(assets_error("cannot write: " + relative));
        }
        stream.write(reinterpret_cast<const char*>(file_data.data()), static_cast<std::streamsize>(file_data.size()));
    }

    return Result<bool>::success(true);
}

} // namespace narval
