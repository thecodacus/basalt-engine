#include "Common/TestUtils.h"

#include <cmath>
#include <fstream>
#include <sstream>
#include <stdexcept>
#include <string>

namespace Basalt::Testing::TestUtils
{
	namespace
	{
		// True when the first `count` components of a and b all differ by at
		// most eps. glm vectors and quaternions are contiguous, so &v[0] walks
		// their components.
		bool ComponentsNear(const float* a, const float* b, size_t count, float eps)
		{
			for (size_t i = 0; i < count; ++i)
				if (std::fabs(a[i] - b[i]) > eps) return false;
			return true;
		}

		// NOTE (M1.10): std::filesystem::path::string() converts through the
		// native narrow encoding (the ANSI code page on Windows). The sanctioned
		// replacement is FileSystem::ToUtf8, which arrives with the file system
		// in M1.10 (14-CodeStyle.md section 14.3.2). Test code funnels every
		// path-to-string conversion through here so the ban keeps a single,
		// reviewed escape hatch.
		std::string PathToNativeString(const std::filesystem::path& path)
		{
			return path.string(); // check-allow: string()
		}
	}

	bool CheckNear(const glm::vec2& a, const glm::vec2& b, float eps)
	{
		return ComponentsNear(&a[0], &b[0], 2, eps);
	}

	bool CheckNear(const glm::vec3& a, const glm::vec3& b, float eps)
	{
		return ComponentsNear(&a[0], &b[0], 3, eps);
	}

	bool CheckNear(const glm::vec4& a, const glm::vec4& b, float eps)
	{
		return ComponentsNear(&a[0], &b[0], 4, eps);
	}

	bool CheckNear(const glm::mat4& a, const glm::mat4& b, float eps)
	{
		for (int column = 0; column < 4; ++column)
			for (int row = 0; row < 4; ++row)
				if (std::fabs(a[column][row] - b[column][row]) > eps) return false;
		return true;
	}

	bool CheckNear(const glm::quat& a, const glm::quat& b, float eps)
	{
		// q and -q are the same rotation (13-Testing.md section 13.1.1).
		const glm::quat negativeB = -b;
		return ComponentsNear(&a[0], &b[0], 4, eps) || ComponentsNear(&a[0], &negativeB[0], 4, eps);
	}

	std::string ReadTextFile(const std::filesystem::path& path)
	{
		std::ifstream file(path, std::ios::binary);
		if (!file) throw std::runtime_error("cannot read file: " + PathToNativeString(path));
		// Read through an ostringstream's rdbuf() instead of the
		// istreambuf_iterator/string-iterator constructor: GCC 13's
		// -Wnull-dereference misfires on the inlined streambuf iterator path
		// at -O3 (false positive inside <streambuf>).
		std::ostringstream contents;
		contents << file.rdbuf();
		return contents.str();
	}

	void WriteTextFile(const std::filesystem::path& path, std::string_view content)
	{
		std::ofstream file(path, std::ios::binary | std::ios::trunc);
		if (!file) throw std::runtime_error("cannot write file: " + PathToNativeString(path));
		file.write(content.data(), static_cast<std::streamsize>(content.size()));
		if (!file) throw std::runtime_error("failed to write file: " + PathToNativeString(path));
	}
}
