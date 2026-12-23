#pragma once

#include <openssl/evp.h>
#include <openssl/pem.h>
#include <openssl/rand.h>
#include <openssl/x509v3.h>

#include <chrono>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <memory>
#include <stdexcept>
#include <string>

#include <fcntl.h>
#include <unistd.h>

namespace tf::infrastructure::security
{

// The certificate and private key for HTTPS, as PEM files.
struct TlsFiles
{
    std::filesystem::path certificate;
    std::filesystem::path key;

    // Throws unless both files can be read and belong together. The web
    // framework would otherwise end the program without a useful message.
    void check() const
    {
        const auto certificate_data = read_certificate();
        const auto file = open_for_reading(key);
        const Key key_data(PEM_read_PrivateKey(file.get(), nullptr, nullptr, nullptr), EVP_PKEY_free);
        if (!key_data) throw std::runtime_error("No usable private key without a passphrase in " + key.string());
        if (X509_check_private_key(certificate_data.get(), key_data.get()) != 1)
            throw std::runtime_error(key.string() + " is not the key of " + certificate.string());
    }

    bool valid_for(std::chrono::seconds duration) const
    {
        std::time_t until = std::time(nullptr) + duration.count();
        return X509_cmp_time(X509_get0_notAfter(read_certificate().get()), &until) > 0;
    }

    // The server's own certificate in this directory, created when it is
    // missing, damaged or about to expire. Browsers warn about it, as nobody
    // vouches for it, but the connection is encrypted.
    static TlsFiles self_signed(const std::filesystem::path& directory)
    {
        const TlsFiles files{directory / "certificate.pem", directory / "key.pem"};
        try
        {
            files.check();
            if (files.valid_for(std::chrono::hours(24 * 30))) return files;
        }
        catch (const std::runtime_error&) {}  // Replaced below
        std::filesystem::create_directories(directory);
        files.create();
        return files;
    }

private:
    using File = std::unique_ptr<std::FILE, int (*)(std::FILE*)>;
    using Key = std::unique_ptr<EVP_PKEY, void (*)(EVP_PKEY*)>;
    using Certificate = std::unique_ptr<X509, void (*)(X509*)>;

    static File open_for_reading(const std::filesystem::path& path)
    {
        File file(std::fopen(path.c_str(), "r"), std::fclose);
        if (!file) throw std::runtime_error("Cannot read " + path.string());
        return file;
    }

    Certificate read_certificate() const
    {
        const auto file = open_for_reading(certificate);
        Certificate result(PEM_read_X509(file.get(), nullptr, nullptr, nullptr), X509_free);
        if (!result) throw std::runtime_error("No certificate in " + certificate.string());
        return result;
    }

    static void require(bool success)
    {
        if (!success) throw std::runtime_error("Could not create a certificate for HTTPS");
    }

    void create() const
    {
        const Key new_key(EVP_EC_gen("P-256"), EVP_PKEY_free);
        const Certificate made(X509_new(), X509_free);
        require(new_key && made);

        unsigned char serial[16];
        require(RAND_bytes(serial, sizeof serial) == 1);
        serial[0] = (serial[0] & 0x7f) | 0x40;  // Positive and never shorter
        const std::unique_ptr<BIGNUM, void (*)(BIGNUM*)> number(BN_bin2bn(serial, sizeof serial, nullptr), BN_free);
        require(number && BN_to_ASN1_INTEGER(number.get(), X509_get_serialNumber(made.get())));

        require(X509_set_version(made.get(), X509_VERSION_3) == 1);
        X509_gmtime_adj(X509_getm_notBefore(made.get()), -24 * 60 * 60);         // Clocks differ
        X509_gmtime_adj(X509_getm_notAfter(made.get()), 820L * 24 * 60 * 60);    // Some systems accept no more than 825 days
        auto* name = X509_get_subject_name(made.get());
        require(X509_NAME_add_entry_by_txt(name, "CN", MBSTRING_ASC,
                    reinterpret_cast<const unsigned char*>("FetchStation"), -1, -1, 0) == 1 &&
                X509_set_issuer_name(made.get(), name) == 1 &&
                X509_set_pubkey(made.get(), new_key.get()) == 1);
        for (const auto& [type, value] : {
                 std::pair{NID_basic_constraints, "critical,CA:FALSE"},
                 std::pair{NID_key_usage, "critical,digitalSignature"},
                 std::pair{NID_ext_key_usage, "serverAuth"},
                 std::pair{NID_subject_alt_name, "DNS:localhost,IP:127.0.0.1,IP:::1"}})
        {
            const std::unique_ptr<X509_EXTENSION, void (*)(X509_EXTENSION*)> extension(
                X509V3_EXT_conf_nid(nullptr, nullptr, type, value), X509_EXTENSION_free);
            require(extension && X509_add_ext(made.get(), extension.get(), -1) == 1);
        }
        require(X509_sign(made.get(), new_key.get(), EVP_sha256()) > 0);

        write(key, 0600, [&](std::FILE* file) {
            return PEM_write_PrivateKey(file, new_key.get(), nullptr, nullptr, 0, nullptr, nullptr);
        });
        write(certificate, 0644, [&](std::FILE* file) { return PEM_write_X509(file, made.get()); });
    }

    // Written beside the target and renamed, so that no half file is ever used
    template <typename Writer>
    static void write(const std::filesystem::path& path, mode_t mode, const Writer& writer)
    {
        const auto temporary = path.string() + ".new";
        std::filesystem::remove(temporary);
        const int descriptor = ::open(temporary.c_str(), O_WRONLY | O_CREAT | O_EXCL, mode);
        if (descriptor < 0) throw std::runtime_error("Cannot write " + path.string());
        std::FILE* file = ::fdopen(descriptor, "w");
        const bool written = file && writer(file) == 1;
        if (!file) ::close(descriptor);
        else if (std::fclose(file) != 0 || !written) throw std::runtime_error("Cannot write " + path.string());
        std::filesystem::rename(temporary, path);
    }
};

} // namespace tf::infrastructure::security
