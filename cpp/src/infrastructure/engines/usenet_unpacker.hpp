#pragma once

#include "../child_process.hpp"

#include <json/json.h>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <optional>
#include <regex>
#include <sstream>
#include <string>
#include <vector>

// Repairs a downloaded folder with PAR2 files and unpacks its archives, with
// the programs par2 and unar. The files come from strangers, so nothing in
// them may name a place outside the folder.
namespace tf::infrastructure::engines::usenet
{

namespace fs = std::filesystem;

inline std::string first_bytes(const fs::path& path, std::size_t count)
{
    std::ifstream file(path, std::ios::binary);
    std::string text(count, '\0');
    file.read(text.data(), static_cast<std::streamsize>(count));
    text.resize(static_cast<std::size_t>(std::max<std::streamsize>(file.gcount(), 0)));
    return text;
}

inline std::vector<fs::path> files_in(const fs::path& folder)
{
    std::vector<fs::path> files;
    for (const auto& entry : fs::directory_iterator(folder))
        if (fs::is_regular_file(entry.symlink_status())) files.push_back(entry.path());
    std::sort(files.begin(), files.end());
    return files;
}

// A name that stays inside the folder it is used in
inline bool stays_inside(const std::string& name)
{
    if (name.empty() || name.find('\0') != std::string::npos || name.find('\\') != std::string::npos) return false;
    const fs::path path(name);
    return !path.is_absolute() && std::none_of(path.begin(), path.end(), [](const auto& part) { return part == ".."; });
}

inline bool is_par2(const fs::path& path) { return first_bytes(path, 8) == std::string("PAR2\0PKT", 8); }

// The recovery set a PAR2 file belongs to, or nothing if it is not usable.
inline std::optional<std::string> recovery_set(const fs::path& path)
{
    std::ifstream file(path, std::ios::binary);
    std::error_code error;
    const auto size = fs::file_size(path, error);
    std::optional<std::string> set;
    char header[64];
    for (std::uint64_t at = 0; !error && at + sizeof header <= size;)
    {
        file.seekg(static_cast<std::streamoff>(at));
        if (!file.read(header, sizeof header) || std::memcmp(header, "PAR2\0PKT", 8) != 0) break;
        std::uint64_t length = 0;
        for (int i = 7; i >= 0; --i) length = length << 8 | static_cast<unsigned char>(header[8 + i]);
        if (length < sizeof header || length > size - at) break;
        if (!set) set = std::string(header + 32, 16);
        if (std::memcmp(header + 48, "PAR 2.0\0FileDesc", 16) == 0 && length > sizeof header + 56 && length < 70000)
        {
            std::string name(length - sizeof header - 56, '\0');
            file.seekg(static_cast<std::streamoff>(at + sizeof header + 56));
            file.read(name.data(), static_cast<std::streamsize>(name.size()));
            name.resize(std::min(name.find('\0'), name.size()));
            if (!stays_inside(name)) throw std::runtime_error("The repair data names files outside the download");
        }
        at += length;
    }
    return set;
}

enum class Repair { Fine, NothingToCheck, Damaged, NoProgram };

// Check and repair the files, and give them back their names. Removes the
// PAR2 files when all is well.
inline Repair repair(const fs::path& folder, std::atomic<bool>& stop)
{
    std::map<std::string, std::vector<fs::path>> sets;
    std::vector<fs::path> others;
    for (const auto& path : files_in(folder))
        if (!is_par2(path)) others.push_back(path);
        else if (const auto set = recovery_set(path)) sets[*set].push_back(path);
    if (sets.empty()) return Repair::NothingToCheck;
    for (const auto& [id, files] : sets)
    {
        // The program only reads recovery data from files with the usual ending.
        std::vector<std::string> command{"par2", "repair", "-q", "-p", "-m256", "--"};
        for (auto path : files)
        {
            if (path.extension() != ".par2")
            {
                const auto named = fs::path(path.string() + ".par2");
                fs::rename(path, named);
                path = named;
            }
            command.push_back("./" + path.filename().string());
        }
        for (const auto& path : others) command.push_back("./" + path.filename().string());
        const auto result = run_process(command, folder, stop);
        if (result.status == 127) return Repair::NoProgram;
        if (result.status != 0) return Repair::Damaged;
        std::error_code ignored;
        // A damaged file under another name stays beside its repaired copy.
        for (const auto& path : others)
            if (result.output.find("File: \"" + path.filename().string() + "\" - found ") != std::string::npos) fs::remove(path, ignored);
        for (const auto& path : files_in(folder)) if (is_par2(path) && recovery_set(path) == id) fs::remove(path, ignored);
    }
    return Repair::Fine;
}

// Whether this is where an archive starts, and not one of its later parts.
inline bool starts_archive(const fs::path& path)
{
    auto name = path.filename().string();
    std::transform(name.begin(), name.end(), name.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    const auto start = first_bytes(path, 7);
    static const std::regex part(R"(\.part(\d+)\.rar$)");
    std::smatch match;
    if (start.starts_with("Rar!\x1A\x07"))
        return std::regex_search(name, match, part) ? match[1].str().find_first_not_of('0') != std::string::npos &&
                                                      std::stoul(match[1].str().substr(0, 9)) == 1
                                                    : name.ends_with(".rar") || name.ends_with(".001");
    if (start.starts_with("7z\xBC\xAF\x27\x1C")) return name.ends_with(".7z") || name.ends_with(".001");
    return start.starts_with("PK\x03\x04") && name.ends_with(".zip");
}

// Unpack the archives in a folder and remove them. Returns why something was
// left packed, or an empty text.
inline std::string unpack(const fs::path& folder, const fs::path& scratch, const std::string& password, std::atomic<bool>& stop)
{
    std::string problem;
    for (const auto& archive : files_in(folder))
    {
        if (!fs::exists(archive) || !starts_archive(archive)) continue;
        const auto name = archive.filename().string();
        const auto fail = [&](const std::string& reason) { problem += name + ": " + reason + "\n"; };
        const std::vector<std::string> sign_in = password.empty() ? std::vector<std::string>{} : std::vector<std::string>{"-password", password};

        std::vector<std::string> command{"lsar", "-json"};
        command.insert(command.end(), sign_in.begin(), sign_in.end());
        command.push_back("./" + name);
        const auto listed = run_process(command, folder, stop);
        if (listed.status == 127) return "The program unar is not installed on the server.\n";
        Json::Value list;
        std::string error;
        std::istringstream text(listed.output);
        if (!Json::parseFromStream(Json::CharReaderBuilder(), text, &list, &error) || !list.isObject() || !list["lsarContents"].isArray() ||
            list["lsarContents"].empty())
        {
            fail(password.empty() ? "it cannot be read. It may be damaged or need a password." : "it cannot be read with the password in the NZB file.");
            continue;
        }
        std::uint64_t size = 0;
        bool safe = true, locked = false;
        for (const auto& entry : list["lsarContents"])
        {
            const auto file = entry["XADFileName"].isString() ? entry["XADFileName"].asString() : "";
            const auto kind = [&](const char* key) { return entry.isMember(key) && entry[key].isConvertibleTo(Json::booleanValue) && entry[key].asBool(); };
            safe = safe && stays_inside(file) && !kind("XADIsLink") && !kind("XADIsHardLink") &&
                   !kind("XADIsCharacterDevice") && !kind("XADIsBlockDevice") && !kind("XADIsFIFO");
            locked = locked || kind("XADIsEncrypted");
            if (entry["XADFileSize"].isUInt64()) size += std::min<std::uint64_t>(entry["XADFileSize"].asUInt64(), 1ull << 50);
        }
        if (!safe) { fail("it contains links or files for other folders, so it was not unpacked."); continue; }
        if (locked && password.empty()) { fail("it needs a password, and the NZB file has none."); continue; }
        if (size > fs::space(folder).available) { fail("there is not enough free disk space to unpack it."); continue; }

        std::error_code ignored;
        fs::remove_all(scratch, ignored);
        fs::create_directories(scratch);
        command = {"unar", "-quiet", "-force-overwrite", "-no-directory", "-output-directory", scratch.string()};
        command.insert(command.end(), sign_in.begin(), sign_in.end());
        command.push_back("./" + name);
        if (run_process(command, folder, stop).status != 0)
        {
            fs::remove_all(scratch, ignored);
            fail(locked ? "the password is wrong, or it is damaged." : "it is damaged.");
            continue;
        }
        // Whatever the archive said: only plain files and folders that we can read.
        std::vector<fs::path> unwanted;
        for (fs::recursive_directory_iterator it(scratch), end; it != end; ++it)
        {
            const auto status = it->symlink_status();
            if (fs::is_directory(status)) fs::permissions(it->path(), fs::perms::owner_all, fs::perm_options::add);
            else if (fs::is_regular_file(status))
            {
                fs::permissions(it->path(), fs::perms::owner_read | fs::perms::owner_write, fs::perm_options::add);
                fs::permissions(it->path(), fs::perms::set_uid | fs::perms::set_gid, fs::perm_options::remove);
            }
            else unwanted.push_back(it->path());
        }
        for (const auto& path : unwanted) fs::remove(path, ignored);

        // Remove the archive before moving the files, which can have its name.
        for (const auto& volume : list["lsarProperties"]["XADVolumes"])
            if (volume.isString()) fs::remove(folder / fs::path(volume.asString()).filename(), ignored);
        fs::remove(archive, ignored);
        for (const auto& entry : fs::directory_iterator(scratch))
        {
            auto target = folder / entry.path().filename();
            for (int number = 1; fs::exists(fs::symlink_status(target)); ++number)
                target = folder / (entry.path().stem().string() + " (" + std::to_string(number) + ")" + entry.path().extension().string());
            fs::rename(entry.path(), target);
        }
        fs::remove_all(scratch, ignored);
    }
    return problem;
}

} // namespace tf::infrastructure::engines::usenet
