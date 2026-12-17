// "Build: every dependency links" (docs/design/13-Testing.md section 13.3.2).
// One trivial call into every third-party library; every call must succeed
// and return the documented value.

#include <GLFW/glfw3.h>

// clang-format off
// Jolt.h must be the first Jolt header included; it defines the warning
// suppression macros the other Jolt headers rely on.
#include <Jolt/Jolt.h>
// clang-format on
#include <Jolt/Core/Factory.h>
#include <Jolt/Core/TempAllocator.h>
#include <Jolt/RegisterTypes.h>
#include <cgltf.h>
#include <doctest.h>
#include <entt/entt.hpp>
#include <glm/glm.hpp>
#include <lauxlib.h>
#include <lua.h>
#include <meshoptimizer.h>
#include <mikktspace.h>
// miniaudio.h is a C header whose inline helpers use C-style casts. The
// engine compiles it as C with warnings off (02 section 2.3.2), but this
// test includes it as C++, where clang diagnoses the casts while GCC does
// not; scope the diagnostic to the include so both compilers stay quiet.
// MSVC has no such pragma and reports an unknown one as C4068.
#if defined(__clang__) || defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wold-style-cast"
#endif
#include <miniaudio.h>
#if defined(__clang__) || defined(__GNUC__)
#pragma GCC diagnostic pop
#endif
#include <nlohmann/json.hpp>
#include <nvrhi/nvrhi.h>
#include <sol/sol.hpp>
#include <spdlog/sinks/null_sink.h>
#include <spdlog/spdlog.h>
#include <stb_image.h>
#include <tinyexr.h>
#include <zstd.h>

#include <cstring>
#include <string>

TEST_SUITE("Unit")
{
	TEST_CASE("Build: every dependency links")
	{
		// GLFW: version query (needs no window and no display).
		{
			int major = 0, minor = 0, revision = 0;
			glfwGetVersion(&major, &minor, &revision);
			CHECK(major >= 3);
		}

		// glm: a vector operation.
		{
			const glm::vec3 a(1.0f, 2.0f, 3.0f);
			const glm::vec3 b(4.0f, 0.0f, -1.0f);
			const glm::vec3 sum = a + b;
			CHECK(sum.x == doctest::Approx(5.0f));
			CHECK(sum.y == doctest::Approx(2.0f));
			CHECK(sum.z == doctest::Approx(2.0f));
		}

		// EnTT: registry create/destroy.
		{
			entt::registry registry;
			const entt::entity entity = registry.create();
			CHECK(registry.valid(entity));
			registry.destroy(entity);
			CHECK_FALSE(registry.valid(entity));
		}

		// Jolt: default allocator and factory registration.
		{
			// The allocator function pointers are null until the platform
			// defaults are registered (Jolt 5.x).
			JPH::RegisterDefaultAllocator();
			JPH::TempAllocatorImpl allocator(4096);
			void* memory = allocator.Allocate(64);
			CHECK(memory != nullptr);
			allocator.Free(memory, 64);

			JPH::Factory::sInstance = new JPH::Factory();
			JPH::RegisterTypes();
			CHECK(JPH::Factory::sInstance->Find("BoxShapeSettings") != nullptr);
			CHECK(JPH::Factory::sInstance->Find("BodyCreationSettings") != nullptr);
			delete JPH::Factory::sInstance;
			JPH::Factory::sInstance = nullptr;
		}

		// Lua: state open/close.
		{
			lua_State* state = luaL_newstate();
			CHECK(state != nullptr);
			lua_close(state);
		}

		// sol2: a state on the C++-compiled Lua.
		{
			sol::state lua;
			lua["basaltDependencyCheck"] = 42;
			CHECK(lua["basaltDependencyCheck"].get<int>() == 42);
		}

		// miniaudio: version string.
		{
			const char* version = ma_version_string();
			CHECK(version != nullptr);
			CHECK(std::strlen(version) > 0);
		}

		// spdlog: a logger that discards everything.
		{
			auto logger = spdlog::create<spdlog::sinks::null_sink_mt>("DependencyLinkTest");
			logger->info("spdlog is linked");
			spdlog::drop("DependencyLinkTest");
		}

		// nlohmann/json: a parse.
		{
			const nlohmann::json value = nlohmann::json::parse(R"({"answer": 42})");
			CHECK(value["answer"].get<int>() == 42);
		}

		// cgltf: parse the Box sample model.
		{
			cgltf_options options = {};
			cgltf_data* data = nullptr;
			const std::string path = std::string(BS_TEST_DATA_DIR) + "/glTF/Box/Box.glb";
			CHECK(cgltf_parse_file(&options, path.c_str(), &data) == cgltf_result_success);
			REQUIRE(data != nullptr);
			CHECK(data->meshes_count >= 1);
			cgltf_free(data);
		}

		// stb: an image info query on the checker texture.
		{
			const std::string path = std::string(BS_TEST_DATA_DIR) + "/Textures/Checker_256.png";
			int width = 0, height = 0, components = 0;
			CHECK(stbi_info(path.c_str(), &width, &height, &components) == 1);
			CHECK(width == 256);
			CHECK(height == 256);
			CHECK(components == 4);
		}

		// tinyexr: the version-header parser runs and reports a clean error
		// for a missing file (v1.0.13 exposes no version string).
		{
			EXRVersion version = {};
			const int result = ParseEXRVersionFromFile(&version, "BasaltDoesNotExist.exr");
			CHECK(result != 0);
		}

		// zstd: the version number.
		{
			CHECK(ZSTD_versionNumber() > 0);
		}

		// meshoptimizer: vertex-cache optimisation on a quad.
		{
			unsigned int indices[6] = { 0, 1, 2, 2, 3, 0 };
			unsigned int remapped[6];
			meshopt_optimizeVertexCache(remapped, indices, 6, 4);
			for (const unsigned int remappedIndex : remapped)
				CHECK(remappedIndex < 4);
		}

		// MikkTSpace: tangent generation on a quad.
		{
			struct QuadData
			{
				float Positions[4][3] = {
					{ 0, 0, 0 },
                    { 1, 0, 0 },
                    { 1, 0, 1 },
                    { 0, 0, 1 }
				};
				float Normals[4][3] = {
					{ 0, 1, 0 },
                    { 0, 1, 0 },
                    { 0, 1, 0 },
                    { 0, 1, 0 }
				};
				float Texcoords[4][2] = {
					{ 0, 0 },
                    { 1, 0 },
                    { 1, 1 },
                    { 0, 1 }
				};
				float Tangents[4][4] = {};
			} quad;

			SMikkTSpaceInterface spaceInterface = {};
			spaceInterface.m_getNumFaces = [](const SMikkTSpaceContext*) -> int { return 2; };
			spaceInterface.m_getNumVerticesOfFace = [](const SMikkTSpaceContext*, const int) -> int { return 3; };
			spaceInterface.m_getPosition = [](const SMikkTSpaceContext* context, float out[], const int face, const int vertex)
			{
				static const int QuadIndices[2][3] = {
					{ 0, 1, 2 },
                    { 0, 2, 3 }
				};
				std::memcpy(out, static_cast<QuadData*>(context->m_pUserData)->Positions[QuadIndices[face][vertex]], sizeof(float) * 3);
			};
			spaceInterface.m_getNormal = [](const SMikkTSpaceContext* context, float out[], const int face, const int vertex)
			{
				static const int QuadIndices[2][3] = {
					{ 0, 1, 2 },
                    { 0, 2, 3 }
				};
				std::memcpy(out, static_cast<QuadData*>(context->m_pUserData)->Normals[QuadIndices[face][vertex]], sizeof(float) * 3);
			};
			spaceInterface.m_getTexCoord = [](const SMikkTSpaceContext* context, float out[], const int face, const int vertex)
			{
				static const int QuadIndices[2][3] = {
					{ 0, 1, 2 },
                    { 0, 2, 3 }
				};
				std::memcpy(out, static_cast<QuadData*>(context->m_pUserData)->Texcoords[QuadIndices[face][vertex]], sizeof(float) * 2);
			};
			spaceInterface.m_setTSpaceBasic =
				[](const SMikkTSpaceContext* context, const float tangent[], const float sign, const int face, const int vertex)
			{
				static const int QuadIndices[2][3] = {
					{ 0, 1, 2 },
                    { 0, 2, 3 }
				};
				auto* data = static_cast<QuadData*>(context->m_pUserData);
				std::memcpy(data->Tangents[QuadIndices[face][vertex]], tangent, sizeof(float) * 3);
				data->Tangents[QuadIndices[face][vertex]][3] = sign;
			};

			SMikkTSpaceContext context = {};
			context.m_pInterface = &spaceInterface;
			context.m_pUserData = &quad;
			CHECK(genTangSpaceDefault(&context));
		}

		// NVRHI: a format-info query (no device needed).
		{
			const nvrhi::FormatInfo& info = nvrhi::getFormatInfo(nvrhi::Format::RGBA8_UNORM);
			CHECK(std::strcmp(info.name, "RGBA8_UNORM") == 0);
			CHECK(info.bytesPerBlock == 4);
			CHECK(info.blockSize == 1);
			CHECK(info.kind == nvrhi::FormatKind::Normalized);
		}
	}
}
