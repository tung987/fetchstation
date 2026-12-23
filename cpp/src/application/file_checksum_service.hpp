#pragma once
#include "../infrastructure/persistence/sqlite_file_checksum_repository.hpp"
#include <openssl/evp.h>
#include <array>
#include <filesystem>
#include <fstream>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

namespace tf::application {
namespace fs = std::filesystem;
using tf::infrastructure::persistence::FileChecksum;

class FileChecksumService {
public:
    explicit FileChecksumService(tf::infrastructure::persistence::SqliteFileChecksumRepository& cache)
        : cache_(cache) {}

    static FileChecksum hash_file(const fs::path& path, const std::string& name) {
        if (!fs::is_regular_file(path) || fs::is_symlink(path))
            throw std::runtime_error("File unavailable");
        std::ifstream input(path, std::ios::binary);
        if (!input) throw std::runtime_error("Cannot open file");
        std::array<const EVP_MD*, 3> algorithms{EVP_md5(), EVP_sha1(), EVP_sha256()};
        using Context = std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)>;
        std::array<Context, 3> contexts{
            Context(EVP_MD_CTX_new(), EVP_MD_CTX_free),
            Context(EVP_MD_CTX_new(), EVP_MD_CTX_free),
            Context(EVP_MD_CTX_new(), EVP_MD_CTX_free)};
        for (unsigned i = 0; i < 3; ++i)
            if (!contexts[i] || EVP_DigestInit_ex(contexts[i].get(), algorithms[i], nullptr) != 1)
                throw std::runtime_error("Digest initialization failed");
        std::vector<char> buffer(1024 * 1024);
        std::int64_t count = 0;
        while (input.read(buffer.data(), buffer.size()) || input.gcount()) {
            const auto size = static_cast<std::size_t>(input.gcount());
            count += static_cast<std::int64_t>(size);
            for (auto& context : contexts)
                if (EVP_DigestUpdate(context.get(), buffer.data(), size) != 1)
                    throw std::runtime_error("Digest update failed");
        }
        if (input.bad()) throw std::runtime_error("File read failed");
        std::array<std::string, 3> digests;
        constexpr char hex[] = "0123456789abcdef";
        for (unsigned i = 0; i < 3; ++i) {
            unsigned char result[EVP_MAX_MD_SIZE];
            unsigned length = 0;
            if (EVP_DigestFinal_ex(contexts[i].get(), result, &length) != 1)
                throw std::runtime_error("Digest finalization failed");
            for (unsigned j = 0; j < length; ++j) {
                digests[i] += hex[result[j] >> 4];
                digests[i] += hex[result[j] & 15];
            }
        }
        return {name, digests[0], digests[1], digests[2], count};
    }

    FileChecksum get(const std::string& transfer_id, const fs::path& path,
                     const std::string& name) {
        if (!fs::is_regular_file(path) || fs::is_symlink(path))
            throw std::runtime_error("File unavailable");
        const auto size = static_cast<std::int64_t>(fs::file_size(path));
        if (auto cached = cache_.get(transfer_id, name, size)) return *cached;
        auto checksum = hash_file(path, name);
        cache_.put(transfer_id, checksum);
        return checksum;
    }
private:
    tf::infrastructure::persistence::SqliteFileChecksumRepository& cache_;
};
} // namespace tf::application
