// FileSystem and VirtualFileSystem tests, docs/design/13-Testing.md section
// 13.3.2 (the four M1.10 tests).

#include "Basalt/FileSystem/FileSystem.h"

#include "Basalt/FileSystem/VirtualFileSystem.h"
#include "Common/TestEnvironment.h"

#include <doctest.h>

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

using Basalt::DirectoryEntry;
using Basalt::ErrorCode;
using Basalt::FileSystem;
using Basalt::VirtualFileSystem;
using Basalt::Testing::TestEnvironment;

TEST_SUITE("Unit")
{
	TEST_CASE("FileSystem: atomic write replaces file")
	{
		TestEnvironment env;

		const auto path = env.GetTempDirectory() / "data.txt";
		REQUIRE(FileSystem::WriteText(path, "old").IsOk());

		CHECK(FileSystem::WriteText(path, "new contents").IsOk());
		const auto text = FileSystem::ReadText(path);
		REQUIRE(text.IsOk());
		CHECK(text.GetValue() == "new contents");

		// The rename leaves no temp file behind, and the write path removes
		// stale ones up front.
		const auto entries = FileSystem::ListDirectory(env.GetTempDirectory(), false);
		REQUIRE(entries.IsOk());
		for (const DirectoryEntry& entry : entries.GetValue())
			CHECK_FALSE(FileSystem::ToUtf8(entry.Path.filename()).starts_with("data.txt.tmp-"));
	}

	TEST_CASE("FileSystem: interrupted write keeps old file")
	{
		TestEnvironment env;

		const auto path = env.GetTempDirectory() / "data.txt";
		REQUIRE(FileSystem::WriteText(path, "old").IsOk());

		// A crash mid-write leaves a temp file behind; the next write removes
		// it and the original file survives untouched until the rename.
		const auto staleTemp = env.GetTempDirectory() / "data.txt.tmp-99999-0";
		REQUIRE(FileSystem::WriteText(staleTemp, "partial").IsOk());

		const auto before = FileSystem::ReadText(path);
		REQUIRE(before.IsOk());
		CHECK(before.GetValue() == "old");

		CHECK(FileSystem::WriteText(path, "new").IsOk());
		const auto after = FileSystem::ReadText(path);
		REQUIRE(after.IsOk());
		CHECK(after.GetValue() == "new");
		CHECK_FALSE(std::filesystem::exists(staleTemp));
	}

	TEST_CASE("FileSystem: reads a file whole, whatever its size")
	{
		TestEnvironment env;

		// A derived-data entry is tens of megabytes, and reading it a character at a
		// time cost seconds. The read takes the size first and fills the buffer in
		// one go, so what is pinned here is that the size is right at a scale no
		// stream buffer covers, and that the two sizes that are not a normal file
		// behave the way callers expect.
		constexpr size_t size = 6 * 1024 * 1024;
		const auto path = env.GetTempDirectory() / "large.bin";
		std::vector<uint8_t> written(size);
		for (size_t index = 0; index < size; ++index)
		{
			written[index] = static_cast<uint8_t>(index * 31u + (index / 4096u));
		}
		REQUIRE(FileSystem::WriteBytes(path, written).IsOk());

		const auto read = FileSystem::ReadBytes(path);
		REQUIRE(read.IsOk());
		CHECK(read.GetValue().size() == size);
		CHECK(read.GetValue() == written);

		// An empty file is empty, not a failure: callers treat a zero-length asset
		// as an asset with nothing in it.
		const auto empty = env.GetTempDirectory() / "empty.bin";
		REQUIRE(FileSystem::WriteBytes(empty, {}).IsOk());
		const auto emptyRead = FileSystem::ReadBytes(empty);
		REQUIRE(emptyRead.IsOk());
		CHECK(emptyRead.GetValue().empty());

		// A directory has no size to read; that is an error, not a crash and not an
		// empty read.
		const auto directory = FileSystem::ReadBytes(env.GetTempDirectory());
		CHECK(directory.IsError());
	}

	TEST_CASE("FileSystem: vfs resolves mount points")
	{
		TestEnvironment env;

		const auto& temp = env.GetTempDirectory();
		const auto assetsRoot = temp / "assets";
		const auto engineRoot = temp / "engine";
		const auto userRoot = temp / "user";
		REQUIRE(FileSystem::CreateDirectories(assetsRoot).IsOk());
		REQUIRE(FileSystem::CreateDirectories(engineRoot).IsOk());
		REQUIRE(FileSystem::CreateDirectories(userRoot).IsOk());

		VirtualFileSystem vfs;
		REQUIRE(vfs.MountDirectory("assets", assetsRoot, true).IsOk());
		REQUIRE(vfs.MountDirectory("engine", engineRoot, false).IsOk());
		REQUIRE(vfs.MountDirectory("user", userRoot, true).IsOk());

		const auto assets = vfs.ResolveToDisk("assets://A/b.png");
		REQUIRE(assets.IsOk());
		CHECK(assets.GetValue() == assetsRoot / "A" / "b.png");

		const auto engine = vfs.ResolveToDisk("engine://Meshes/Cube");
		REQUIRE(engine.IsOk());
		CHECK(engine.GetValue() == engineRoot / "Meshes" / "Cube");

		const auto user = vfs.ResolveToDisk("user://Storage.json");
		REQUIRE(user.IsOk());
		CHECK(user.GetValue() == userRoot / "Storage.json");

		// An unmounted scheme is not a syntax error; it resolves to NotFound.
		const auto unknown = vfs.ResolveToDisk("foo://x");
		CHECK(unknown.IsError());
		CHECK(unknown.GetError().Code == ErrorCode::NotFound);
	}

	TEST_CASE("FileSystem: vfs rejects escaping paths")
	{
		TestEnvironment env;

		const auto& temp = env.GetTempDirectory();
		VirtualFileSystem vfs;
		REQUIRE(vfs.MountDirectory("assets", temp / "assets", true).IsOk());
		REQUIRE(vfs.MountDirectory("engine", temp / "engine", false).IsOk());
		REQUIRE(vfs.MountDirectory("user", temp / "user", true).IsOk());

		// ".." escaping the mount root and absolute paths are syntax errors.
		const auto escaping = vfs.ResolveToDisk("assets://../secret");
		CHECK(escaping.IsError());
		CHECK(escaping.GetError().Code == ErrorCode::InvalidArgument);

		const auto absolute = vfs.ResolveToDisk("/etc/passwd");
		CHECK(absolute.IsError());
		CHECK(absolute.GetError().Code == ErrorCode::InvalidArgument);
	}
}
