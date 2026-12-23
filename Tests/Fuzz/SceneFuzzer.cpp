// SceneFuzzer, docs/design/02-RepoAndBuild.md section 2.2.8's fuzz-target table:
// the bytes libFuzzer hands over are parsed as a scene file and deserialized into a
// fresh Scene, and the target passes when none of them crashes it or trips a
// sanitizer. Error results are the expected outcome of most inputs -- a scene file
// is a schema the loader has to refuse politely, and "refuse politely" is exactly
// what an out-of-bounds read does not do.
//
// Built only with BS_BUILD_FUZZERS and run only by the nightly `fuzz` job
// (13-Testing.md section 13.8.4); it is not registered with CTest. The committed
// corpus in Tests/Data/Fuzz/Scenes/ seeds it.

#include "Basalt/Core/Log.h"
#include "Basalt/Reflection/ComponentRegistry.h"
#include "Basalt/Scene/Scene.h"
#include "Basalt/Scene/SceneSerializer.h"
#include "Basalt/Scene/TransformSystem.h"
#include "Basalt/Serialization/JsonUtils.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>

namespace
{
	// The component registry drives deserialization: a fuzzed field name is looked up
	// in it, and a fuzzed component type is only known if it is registered.
	void Initialize()
	{
		Basalt::ComponentRegistry::Shutdown();
		Basalt::ComponentRegistry::Initialize();
	}
} // namespace

extern "C" int LLVMFuzzerInitialize(int* argc, char*** argv)
{
	Initialize();
	// libFuzzer parses its own flags out of the command line; anything else there is
	// the corpus directory, which libFuzzer consumes itself.
	(void)argc;
	(void)argv;
	return 0;
}

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, const std::size_t size)
{
	// A scene file is JSON text and a fuzz input is bytes: it may hold NULs, a cut
	// UTF-8 sequence or a truncated number. The parser is the first thing that has to
	// survive that, and a syntax error is a rejection rather than a crash.
	const std::string text(reinterpret_cast<const char*>(data), size);
	const Basalt::Result<Basalt::Json::Document> parsed = Basalt::Json::Parse(text, "fuzz");
	if (!parsed.IsOk()) return 0;

	auto scene = std::make_shared<Basalt::Scene>("Fuzz");
	const Basalt::Result<void> loaded = Basalt::SceneSerializer::Deserialize(parsed.GetValue(), *scene);
	if (!loaded.IsOk()) return 0;

	// A file that loaded has to be a scene the rest of the engine can use, so it is
	// used here the way the engine uses it: world transforms computed, and the scene
	// written back out. A load that produced a broken scene is caught here rather than
	// in a game.
	Basalt::TransformSystem::Update(*scene);
	const Basalt::Json::Document again = Basalt::SceneSerializer::Serialize(*scene);
	if (!again.is_object()) return 0;

	return 0;
}
