#include <gtest/gtest.h>

#include "application/file_copier.hpp"

#include <fstream>
#include <iterator>
#include <optional>
#include <stdlib.h>

namespace fs = std::filesystem;
using tf::application::FileCopier;
using State = FileCopier::State;

namespace
{
class FileCopierTest : public ::testing::Test
{
protected:
    FileCopierTest()
    {
        auto name = (fs::temp_directory_path() / "fs-copy-XXXXXX").string();
        root = fs::canonical(::mkdtemp(name.data()));
        fs::create_directories(root / "Films/Extras");
        fs::create_directories(root / "Other");
        write("Films/film.mkv", std::string(3000000, 'f'));
        write("Films/Extras/more.txt", "more");
        write("a.txt", "one");
    }
    ~FileCopierTest() override
    {
        copier.reset();
        fs::remove_all(root);
    }
    void write(const std::string& name, const std::string& text) const { std::ofstream(root / name, std::ios::binary) << text; }
    std::string read(const std::string& name) const
    {
        std::ifstream file(root / name, std::ios::binary);
        return {std::istreambuf_iterator<char>(file), {}};
    }
    void start() { copier.emplace(root, [this](const fs::path& path) { return refuse ? refuse(path) : std::string(); }); }
    FileCopier::Job job(std::uint64_t id)
    {
        for (const auto& job : copier->list()) if (job.id == id) return job;
        ADD_FAILURE() << "unknown job";
        return {};
    }
    FileCopier::Job finish(std::uint64_t id)
    {
        for (int i = 0; i < 5000; ++i)
        {
            const auto now = job(id);
            if (now.state == State::Done || now.state == State::Cancelled) return now;
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        ADD_FAILURE() << "never finished";
        return {};
    }
    FileCopier::Job copy(const std::vector<std::string>& names, const std::string& folder)
    {
        if (!copier) start();
        std::vector<fs::path> sources;
        for (const auto& name : names) sources.push_back(root / name);
        return finish(copier->add(sources, folder.empty() ? root : root / folder));
    }

    fs::path root;
    std::function<std::string(const fs::path&)> refuse;
    std::optional<FileCopier> copier;
};
} // namespace

TEST_F(FileCopierTest, CopiesFilesAndFoldersWithTheirTimes)
{
    const auto time = fs::file_time_type::clock::now() - std::chrono::hours(1000);
    fs::last_write_time(root / "a.txt", time);
    write("Films/empty", "");
    write("Films/.tf-part", "partial");
    fs::create_symlink("film.mkv", root / "Films/link");
    fs::last_write_time(root / "Films", time);  // Adding files changes it
    const auto done = copy({"Films", "a.txt"}, "Other");
    EXPECT_EQ(done.state, State::Done);
    EXPECT_TRUE(done.problems.empty()) << done.problems.front();
    EXPECT_EQ(done.copied, 2u);
    EXPECT_EQ(done.name, "Films");
    EXPECT_EQ(done.total, 3000007);
    EXPECT_EQ(done.done, done.total);
    EXPECT_EQ(read("Other/Films/film.mkv"), read("Films/film.mkv"));
    EXPECT_EQ(read("Other/Films/Extras/more.txt"), "more");
    EXPECT_TRUE(fs::is_empty(root / "Other/Films/empty"));
    EXPECT_EQ(fs::read_symlink(root / "Other/Films/link"), "film.mkv");
    EXPECT_FALSE(fs::exists(root / "Other/Films/.tf-part"));
    EXPECT_LT(std::chrono::abs(fs::last_write_time(root / "Other/a.txt") - time), std::chrono::seconds(1));
    EXPECT_LT(std::chrono::abs(fs::last_write_time(root / "Other/Films") - time), std::chrono::seconds(1));
    write("Other/a.txt", "changed");
    EXPECT_EQ(read("a.txt"), "one");
}

TEST_F(FileCopierTest, NeverReplacesAndGoesOnWithTheOthers)
{
    write("Other/a.txt", "keep");
    write("b.txt", "two");
    const auto done = copy({"a.txt", "missing", "b.txt"}, "Other");
    EXPECT_EQ(done.copied, 1u);
    ASSERT_EQ(done.problems.size(), 2u);
    EXPECT_EQ(done.problems[0], "a.txt: There is already something with that name.");
    EXPECT_EQ(done.problems[1].substr(0, 9), "missing: ");
    EXPECT_EQ(read("Other/a.txt"), "keep");
    EXPECT_EQ(read("Other/b.txt"), "two");
    EXPECT_EQ(copy({"Films"}, "Films/Extras").problems, (std::vector<std::string>{"A folder cannot be copied into itself."}));
    EXPECT_TRUE(fs::is_directory(root / "Films/Extras"));
}

TEST_F(FileCopierTest, NumbersACopyInTheSameFolder)
{
    write("a (2).txt", "taken");
    EXPECT_TRUE(copy({"a.txt"}, "").problems.empty());
    EXPECT_EQ(read("a (3).txt"), "one");
    EXPECT_EQ(read("a (2).txt"), "taken");
    fs::create_directory(root / "Vol.1");
    EXPECT_TRUE(copy({"Vol.1"}, "").problems.empty());
    EXPECT_TRUE(fs::is_directory(root / "Vol.1 (2)"));
    EXPECT_EQ(FileCopier::numbered(".profile", 2, false), ".profile (2)");
    EXPECT_EQ(FileCopier::numbered("name", 2, false), "name (2)");
}

TEST_F(FileCopierTest, StopsAndLeavesNothingHalfDone)
{
    write("big", "");
    fs::resize_file(root / "big", 400000000);
    start();
    const auto big = copier->add({root / "a.txt", root / "big"}, root / "Other");
    const auto next = copier->add({root / "a.txt"}, root / "Films");
    const auto third = copier->add({root / "a.txt"}, root / "Films/Extras");
    while (job(big).done <= 3 && job(big).state != State::Done) std::this_thread::yield();
    EXPECT_EQ(job(next).state, State::Waiting);
    EXPECT_TRUE(copier->cancel(next));
    EXPECT_TRUE(copier->cancel(big));
    EXPECT_EQ(finish(big).state, State::Cancelled);
    EXPECT_EQ(job(big).copied, 1u);
    EXPECT_TRUE(fs::exists(root / "Other/a.txt"));  // Was complete
    EXPECT_FALSE(fs::exists(root / "Other/big"));
    EXPECT_EQ(finish(third).copied, 1u);
    EXPECT_FALSE(fs::exists(root / "Films/a.txt"));
    EXPECT_FALSE(fs::exists(root / ".tf-copies"));
    EXPECT_TRUE(copier->cancel(big));  // Dismissed
    EXPECT_EQ(copier->list().size(), 2u);
    EXPECT_FALSE(copier->cancel(big));
}

TEST_F(FileCopierTest, ClearsWhatAStoppedServerLeft)
{
    write("big", "");
    fs::resize_file(root / "big", 400000000);
    start();
    const auto id = copier->add({root / "big"}, root / "Other");
    while (job(id).done == 0 && job(id).state != State::Done) std::this_thread::yield();
    copier.reset();  // Does not wait for the rest
    EXPECT_FALSE(fs::exists(root / "Other/big"));
    fs::create_directories(root / ".tf-copies/7/half");
    EXPECT_TRUE(copy({"a.txt"}, "Other").problems.empty());
    EXPECT_FALSE(fs::exists(root / ".tf-copies"));
}

TEST_F(FileCopierTest, SaysWhyItCannot)
{
    refuse = [this](const fs::path& path) { return path == root / "a.txt" ? "It is still downloading." : ""; };
    EXPECT_EQ(copy({"a.txt"}, "Other").problems, (std::vector<std::string>{"It is still downloading."}));
    write("huge", "");
    std::error_code error;
    fs::resize_file(root / "huge", fs::space(root).available + 1000000000, error);
    if (!error) EXPECT_EQ(copy({"huge"}, "Other").problems, (std::vector<std::string>{"There is not enough space on the disk."}));
    EXPECT_TRUE(fs::is_empty(root / "Other"));
}
