#include <gtest/gtest.h>
#include "../src/application/file_checksum_service.hpp"
#include "../src/infrastructure/persistence/schema_manager.hpp"
#include <chrono>

namespace fs = std::filesystem;
using namespace tf::infrastructure::persistence;

TEST(FileChecksumTest, KnownDigestsAndPersistentCache) {
    const auto path = fs::temp_directory_path() /
        ("tf_checksum_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    fs::create_directories(path);
    {
        std::ofstream(path / "test.txt", std::ios::binary) << "abc";
        SqliteDatabase db((path / "cache.db").string());
        SchemaManager::initialize(db);
        SqliteFileChecksumRepository cache(db);
        tf::application::FileChecksumService service(cache);
        auto value = service.get("transfer-1", path / "test.txt", "test.txt");
        EXPECT_EQ(value.size, 3);
        EXPECT_EQ(value.md5, "900150983cd24fb0d6963f7d28e17f72");
        EXPECT_EQ(value.sha1, "a9993e364706816aba3e25717850c26c9cd0d89d");
        EXPECT_EQ(value.sha256, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
        EXPECT_EQ(cache.get("transfer-1", "test.txt", 3)->sha256, value.sha256);
        EXPECT_FALSE(cache.get("transfer-1", "test.txt", 4).has_value());
    }
    fs::remove_all(path);
}

TEST(FileChecksumTest, WorksInTheBackgroundAndSkipsMissingFiles) {
    const auto path = fs::temp_directory_path() /
        ("tf_checksum_background_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    fs::create_directories(path);
    {
        std::ofstream(path / "a.txt", std::ios::binary) << "abc";
        std::ofstream(path / "b.txt", std::ios::binary) << "abc";
        SqliteDatabase db((path / "cache.db").string());
        SchemaManager::initialize(db);
        SqliteFileChecksumRepository cache(db);
        tf::application::FileChecksumService service(cache);
        EXPECT_EQ(service.state("t", path / "a.txt", "a.txt").state, "none");
        for (const char* name : {"a.txt", "gone.txt", "b.txt"}) service.request("t", path / name, name);
        const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (service.state("t", path / "b.txt", "b.txt").state != "done" && std::chrono::steady_clock::now() < end)
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        for (const char* name : {"a.txt", "b.txt"}) {
            const auto file = service.state("t", path / name, name);
            EXPECT_EQ(file.state, "done") << name;
            EXPECT_EQ(file.checksum.md5, "900150983cd24fb0d6963f7d28e17f72") << name;
        }
        EXPECT_EQ(service.state("t", path / "gone.txt", "gone.txt").state, "missing");

        // Closing the server does not wait for a large file.
        std::ofstream(path / "large", std::ios::binary).close();
        fs::resize_file(path / "large", std::uintmax_t{1} << 40);
        service.request("t", path / "large", "large");
    }
    fs::remove_all(path);
}

TEST(FileChecksumTest, StreamsAcrossChunkBoundary) {
    const auto path = fs::temp_directory_path() /
        ("tf_checksum_large_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    {
        std::ofstream stream(path, std::ios::binary);
        std::string chunk(1024 * 1024 + 1, 'a');
        stream.write(chunk.data(), chunk.size());
    }
    auto value = tf::application::FileChecksumService::hash_file(path, "large");
    EXPECT_EQ(value.size, 1048577);
    EXPECT_EQ(value.md5.size(), 32);
    EXPECT_EQ(value.sha1.size(), 40);
    EXPECT_EQ(value.sha256.size(), 64);
    fs::remove(path);
}
