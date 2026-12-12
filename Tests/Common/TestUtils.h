// Test utilities, docs/design/13-Testing.md section 13.2.5.
//
// Small helpers shared across the test suites: component-wise near comparison
// for the glm math types, and whole-file text I/O. The scene-aware utilities
// of section 13.2.5 (make test scene, make entity with all components, run
// frames) arrive with the scene system in M3.
//
// NOTE (M3): add MakeTestScene, MakeEntityWithAllComponents and RunFrames here.

#pragma once

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include <filesystem>
#include <string>
#include <string_view>

namespace Basalt::Testing::TestUtils
{
	// True when every component of a differs from the corresponding component
	// of b by at most eps. For quat, a is within eps of b or of -b, because q
	// and -q are the same rotation (13-Testing.md section 13.1.1). Callers wrap
	// the result in a doctest CHECK so a failure points at the call site.
	bool CheckNear(const glm::vec2& a, const glm::vec2& b, float eps = 1e-5f);
	bool CheckNear(const glm::vec3& a, const glm::vec3& b, float eps = 1e-5f);
	bool CheckNear(const glm::vec4& a, const glm::vec4& b, float eps = 1e-5f);
	bool CheckNear(const glm::mat4& a, const glm::mat4& b, float eps = 1e-5f);
	bool CheckNear(const glm::quat& a, const glm::quat& b, float eps = 1e-5f);

	// Whole-file UTF-8 read and write; throws std::runtime_error on failure.
	std::string ReadTextFile(const std::filesystem::path& path);
	void WriteTextFile(const std::filesystem::path& path, std::string_view content);
}
