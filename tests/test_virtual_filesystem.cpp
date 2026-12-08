#include <gtest/gtest.h>

#include <narval/storage/virtual_filesystem.h>

namespace {

using narval::VirtualFilesystem;

class VirtualFilesystemTest : public ::testing::Test {
protected:
    VirtualFilesystem vfs{std::filesystem::temp_directory_path() / "narval-vfs-test"};
};

TEST_F(VirtualFilesystemTest, ResolvesExtPathInsideNamespace) {
    auto resolved = vfs.resolve("/ext/apps_data/test/save.bin");
    ASSERT_TRUE(resolved.has_value());
    EXPECT_TRUE(resolved.value().string().find("ext") != std::string::npos);
    EXPECT_TRUE(resolved.value().string().find("save.bin") != std::string::npos);
}

TEST_F(VirtualFilesystemTest, RejectsRelativePath) {
    EXPECT_FALSE(vfs.resolve("ext/evil").has_value());
}

TEST_F(VirtualFilesystemTest, RejectsUnknownNamespace) {
    EXPECT_FALSE(vfs.resolve("/root/etc/passwd").has_value());
}

TEST_F(VirtualFilesystemTest, RejectsDotDotEscape) {
    EXPECT_FALSE(vfs.resolve("/ext/../../etc/passwd").has_value());
    EXPECT_FALSE(vfs.resolve("/ext/../int/other").has_value());
}

TEST_F(VirtualFilesystemTest, AllowsNestedDotDotWithinNamespace) {
    auto resolved = vfs.resolve("/ext/a/b/../c");
    ASSERT_TRUE(resolved.has_value());
    EXPECT_TRUE(resolved.value().string().find("ext") != std::string::npos);
}

TEST_F(VirtualFilesystemTest, SupportsAllNamespaces) {
    for(const char* ns : {"/ext/x", "/int/x", "/any/x", "/data/x", "/assets/x"}) {
        EXPECT_TRUE(vfs.resolve(ns).has_value()) << ns;
    }
}

} // namespace
