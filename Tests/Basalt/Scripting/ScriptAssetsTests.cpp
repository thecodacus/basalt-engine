// The `Assets` module and the `Asset` value, docs/design/09-Scripting.md
// section 9.6.9.
//
// What is being checked is the two ways in and the three ways out: a path and a
// handle find the same asset, the value answers with the handle, the type and
// the path the registry holds rather than with a snapshot taken when it was
// pushed, and two values naming one asset compare equal.

#include "Basalt/Asset/AssetManagerBase.h"
#include "Basalt/Asset/AssetMetadata.h"
#include "Basalt/Asset/AssetTypes.h"
#include "Basalt/Scene/Scene.h"
#include "Basalt/Scripting/ScriptEngine.h"
#include "Common/TestEnvironment.h"

#include <doctest.h>

#include <cstddef>
#include <string>
#include <vector>

namespace
{
	using Basalt::AssetHandle;
	using Basalt::AssetMetadata;
	using Basalt::AssetType;
	using Basalt::Ref;
	using Basalt::Scene;
	using Basalt::Scripting::ScriptEngine;

	// A registry with a handful of entries and no files behind them. The real
	// managers need paks, importers or a GPU, and none of that is what this module
	// reads: it asks the registry for a handle and for the metadata of one.
	class TestAssetManager : public Basalt::AssetManagerBase
	{
	public:
		void AddEntry(AssetHandle handle, AssetType type, const std::string& path)
		{
			AssetMetadata metadata;
			metadata.Handle = handle;
			metadata.Type = type;
			metadata.Path = path;
			RegisterMetadata(metadata);
		}

	protected:
		// Nothing is ever loaded here, so a path that resolves still has no object.
		Ref<Basalt::Asset> LoadAssetObject(AssetHandle) override { return nullptr; }
	};

	std::string Run(ScriptEngine& engine, const char* source)
	{
		const Basalt::Result<Basalt::Json::Document> result = engine.Evaluate(source);
		if (!result.IsOk()) return result.GetError().Message;
		const Basalt::Json::Document& value = result.GetValue();
		if (value.is_string()) return value.get<std::string>();
		return "<not a string>";
	}
} // namespace

// In the Unit suite like every other CPU-only case: doctest turns a suite name
// into a CTest label, and a case in no suite carries no label.
TEST_SUITE("Unit")
{
	TEST_CASE("Scripting: assets")
	{
		Basalt::Testing::TestEnvironment Environment;
		TestAssetManager Assets;
		const AssetHandle Texture = AssetHandle(0x1000);
		const AssetHandle Mesh = AssetHandle(0x1001);
		Assets.AddEntry(Texture, AssetType::Texture2D, "Textures/Helmet.png");
		Assets.AddEntry(Mesh, AssetType::Mesh, "Models/Helmet.glb#Mesh:Helmet");

		// The manager is handed to the scene the way a runtime session hands it over
		// (section 5.1.2 step 1): the scene keeps its own copy.
		Basalt::RuntimeContext Context;
		Context.Assets = &Assets;
		Scene World{ "AssetsTest" };
		REQUIRE_MESSAGE(World.OnRuntimeStart(Context).IsOk(), "the scene starts");
		ScriptEngine Engine;
		REQUIRE_MESSAGE(Engine.BeginSession({}).IsOk(), "the session starts");

		// Section 9.6.9's lookups need the scene's manager, and the session is bound
		// before any scene exists.
		CHECK_MESSAGE(Run(Engine, "return Assets.Get('Textures/Helmet.png')").find("no scene") != std::string::npos,
			"before the scene starts there is nothing to look in");

		Engine.OnSceneStart(World);

		SUBCASE("a path and a handle find the same asset")
		{
			CHECK_MESSAGE(
				Run(Engine, "return tostring(Assets.Get('Textures/Helmet.png') == nil)") == "false", "a known path gives a value");
			CHECK_MESSAGE(Run(Engine, "return Assets.Get('Textures/Helmet.png').ID") == "0000000000001000", "and it names the handle");
			CHECK_MESSAGE(
				Run(Engine, "return Assets.GetByID('0000000000001000').Path") == "Textures/Helmet.png", "the handle finds it too");
			CHECK_MESSAGE(Run(Engine, "return tostring(Assets.Get('Models/Nope.png') == nil)") == "true", "a missing path gives nil");
			CHECK_MESSAGE(Run(Engine, "return tostring(Assets.GetByID('0000000000009999') == nil)") == "true", "so does an unknown handle");
		}

		SUBCASE("the three fields answer what the registry holds")
		{
			CHECK_MESSAGE(Run(Engine, "return Assets.Get('Textures/Helmet.png').Type") == "Texture2D", "the type");
			CHECK_MESSAGE(Run(Engine, "return Assets.Get('Models/Helmet.glb#Mesh:Helmet').Type") == "Mesh", "and a sub-asset's type");
			CHECK_MESSAGE(Run(Engine, "return Assets.Get('Models/Helmet.glb#Mesh:Helmet').Path") == "Models/Helmet.glb#Mesh:Helmet",
				"and the path with its sub-asset key");
			// A field the value does not have reads nil rather than raising: an
			// `Asset` is a value type, and a value type answers the way Lua does.
			CHECK_MESSAGE(
				Run(Engine, "return tostring(Assets.Get('Textures/Helmet.png').Colour == nil)") == "true", "an unknown field is nil");
			CHECK_MESSAGE(Run(Engine, "Assets.Get('Textures/Helmet.png').ID = 'x'").find("read-only") != std::string::npos,
				"and writing one is refused");
		}

		SUBCASE("two values naming one asset are equal")
		{
			CHECK_MESSAGE(Run(Engine, "return tostring(Assets.Get('Textures/Helmet.png') == Assets.GetByID('0000000000001000'))") == "true",
				"the same handle compares equal");
			CHECK_MESSAGE(
				Run(Engine, "return tostring(Assets.Get('Textures/Helmet.png') == Assets.Get('Models/Helmet.glb#Mesh:Helmet'))") == "false",
				"a different one does not");
			CHECK_MESSAGE(Run(Engine, "return tostring(Assets.Get('Textures/Helmet.png') == 'Textures/Helmet.png')") == "false",
				"and neither does the path it came from");
			CHECK_MESSAGE(Run(Engine, "return tostring(Assets.Get('Textures/Helmet.png'))").find("0000000000001000") != std::string::npos,
				"and printing one names it");
		}

		SUBCASE("a bad argument raises")
		{
			CHECK_MESSAGE(Run(Engine, "return Assets.Get(1)").find("must be a string") != std::string::npos, "a number is not a path");
			CHECK_MESSAGE(Run(Engine, "return Assets.GetByID('nope')").find("16-digit handle") != std::string::npos, "and not a handle");
			CHECK_MESSAGE(Run(Engine, "return Assets.GetByID('')").find("16-digit handle") != std::string::npos, "not an empty one");
		}

		SUBCASE("a missing path warns once")
		{
			// Section 9.6.9's rule, and the reason a game can ask for an optional asset
			// every frame without filling the log.
			CHECK_MESSAGE(Run(Engine, "Assets.Get('Textures/Gone.png') return 'asked'") == "asked", "the first ask answers");
			CHECK_MESSAGE(Run(Engine, "Assets.Get('Textures/Gone.png') return 'asked'") == "asked", "and so does the second");

			std::size_t warnings = 0;
			for (const Basalt::LogRecord& record : Environment.GetLogRecords(Basalt::LogLevel::Warn))
			{
				if (record.Message.find("Textures/Gone.png") != std::string::npos) ++warnings;
			}
			const std::string warned = "but it warns about it once, not " + std::to_string(warnings) + " times";
			CHECK_MESSAGE(warnings == 1, warned);
		}
	}
}
