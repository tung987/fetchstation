#pragma once

#include "../../application/password_hasher.hpp"
#include <argon2.h>
#include <openssl/crypto.h>
#include <openssl/evp.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <random>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace tf::infrastructure::security
{

// Hashes with Argon2id. Also verifies the unsalted MD5 hashes that imported
// PHP TorrentFlux accounts have, so those users can log in and be upgraded.
class Argon2IdPasswordHasher final : public tf::application::PasswordHasher
{
public:
    static constexpr uint32_t kLanes = 4;
    static constexpr uint32_t kHashLen = 32;
    static constexpr uint32_t kSaltLen = 16;

    // Defaults follow the OWASP recommendations for Argon2id.
    explicit Argon2IdPasswordHasher(int iterations = 3, int memory_kb = 65536)
        : iterations_(static_cast<uint32_t>(std::max(1, iterations))),
          memory_kb_(static_cast<uint32_t>(std::max(8 * static_cast<int>(kLanes), memory_kb))) {}

    std::string hash(std::string_view password) override
    {
        std::random_device device;
        std::array<uint8_t, kSaltLen> salt;
        for (auto& byte : salt) byte = static_cast<uint8_t>(device());

        std::vector<char> encoded(argon2_encodedlen(iterations_, memory_kb_, kLanes, kSaltLen, kHashLen, Argon2_id) + 1);
        const int result = argon2id_hash_encoded(iterations_, memory_kb_, kLanes, password.data(), password.size(),
                                                 salt.data(), salt.size(), kHashLen, encoded.data(), encoded.size());
        if (result != ARGON2_OK)
            throw std::runtime_error(std::string("Cannot hash password: ") + argon2_error_message(result));
        return encoded.data();
    }

    bool verify(std::string_view password, const std::string& encoded_hash) override
    {
        if (is_legacy_md5(encoded_hash))
        {
            std::string expected = encoded_hash;
            std::transform(expected.begin(), expected.end(), expected.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            const auto actual = md5(password);
            return actual.size() == expected.size() && CRYPTO_memcmp(actual.data(), expected.data(), actual.size()) == 0;
        }
        return argon2id_verify(encoded_hash.c_str(), password.data(), password.size()) == ARGON2_OK;
    }

    bool needs_rehash(const std::string& encoded_hash) override { return !encoded_hash.starts_with("$argon2id$"); }

private:
    static bool is_legacy_md5(const std::string& hash)
    {
        return hash.size() == 32 && hash.find_first_not_of("0123456789abcdefABCDEF") == std::string::npos;
    }

    static std::string md5(std::string_view text)
    {
        std::array<unsigned char, EVP_MAX_MD_SIZE> digest;
        unsigned int size = 0;
        if (EVP_Digest(text.data(), text.size(), digest.data(), &size, EVP_md5(), nullptr) != 1) return "";
        constexpr char hex[] = "0123456789abcdef";
        std::string result;
        for (unsigned int i = 0; i < size; ++i) { result += hex[digest[i] >> 4]; result += hex[digest[i] & 15]; }
        return result;
    }

    const uint32_t iterations_;
    const uint32_t memory_kb_;
};

} // namespace tf::infrastructure::security
