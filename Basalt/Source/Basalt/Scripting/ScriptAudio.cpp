// The `Audio` module and the AudioSource component methods, docs/design/
// 09-Scripting.md sections 9.6.11 and 9.6.7.

#include "ScriptAudio.h"

#include "Basalt/Asset/AssetManagerBase.h"
#include "Basalt/Asset/AudioClip.h"
#include "Basalt/Audio/AudioEngine.h"
#include "Basalt/Audio/AudioSourceInstance.h"
#include "Basalt/Scene/Scene.h"
#include "Basalt/Scripting/ScriptApiBinding.h"
#include "Basalt/Scripting/ScriptAssets.h"
#include "Basalt/Scripting/ScriptEngine.h"
#include "Basalt/Scripting/ScriptEntity.h"
#include "Basalt/Scripting/ScriptValueTypes.h"

#include <glm/glm.hpp>
#include <lauxlib.h>
#include <lua.h>

#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace Basalt::Scripting
{
	namespace
	{
		// The session's engine, which is how the module reaches the running scene
		// and its audio engine. One VM is bound at a time, the shape
		// ScriptPhysics.cpp and ScriptTime.cpp already use.
		ScriptEngine* g_Engine = nullptr;
		const ScriptApiRegistry* g_Registry = nullptr;

		// The message shape section 9.6.7's methods use: "<Component>:<method>: …".
		[[noreturn]] void Report(lua_State* state, std::string_view component, std::string_view method, const std::string& message)
		{
			ScriptRaise(state, "%.*s:%.*s: %.*s", static_cast<int>(component.size()), component.data(), static_cast<int>(method.size()),
				method.data(), static_cast<int>(message.size()), message.c_str());
		}

		// --- reaching the systems ---

		// The session's audio engine. Every entry point of the `Audio` module
		// starts here, because outside a session with an engine there is nothing to
		// play on (section 9.5's verification order). `function` names the call in
		// the message.
		AudioEngine* RequireAudio(lua_State* state, std::string_view function)
		{
			AudioEngine* const audio = g_Engine == nullptr ? nullptr : g_Engine->GetAudioEngine();
			if (audio == nullptr)
			{
				ScriptRaise(state, "Audio.%.*s: audio is not running", static_cast<int>(function.size()), function.data());
			}
			return audio;
		}

		// The asset manager of the scene being driven, the way ScriptAssets.cpp
		// reaches it: nullptr before `OnSceneStart` and after `OnSceneStop`.
		[[nodiscard]] AssetManagerBase* AssetManagerOf()
		{
			if (g_Engine == nullptr) return nullptr;
			Scene* const scene = g_Engine->GetActiveScene();
			return scene != nullptr ? scene->GetRuntimeContext().Assets : nullptr;
		}

		// The entity a component method was called on. Section 9.5.3's two rules,
		// in the two messages ScriptPhysics.cpp gives the same methods: a method
		// belongs to one component, and a proxy names the entity it was taken from
		// rather than holding it.
		Entity RequireOwner(lua_State* state, std::string_view component, std::string_view method)
		{
			// A dot call hands the method no self at all, so there is no value to name a
			// type of: what the script did is worth more than a type that is not there.
			if (lua_isnone(state, 1))
			{
				ScriptRaise(state, "%.*s:%.*s: must be called on a %.*s, as in entity.%.*s:%.*s(...); got no self at all",
					static_cast<int>(component.size()), component.data(), static_cast<int>(method.size()), method.data(),
					static_cast<int>(component.size()), component.data(), static_cast<int>(component.size()), component.data(),
					static_cast<int>(method.size()), method.data());
			}

			const ComponentProxy* const proxy = ScriptProxyAt(state, 1);
			if (proxy == nullptr || proxy->Descriptor == nullptr || proxy->Descriptor->Name != component)
			{
				const std::string got = ScriptTypeName(state, 1);
				ScriptRaise(state, "%.*s:%.*s: must be called on a %.*s, as in entity.%.*s:%.*s(...); got a %s",
					static_cast<int>(component.size()), component.data(), static_cast<int>(method.size()), method.data(),
					static_cast<int>(component.size()), component.data(), static_cast<int>(component.size()), component.data(),
					static_cast<int>(method.size()), method.data(), got.c_str());
			}
			const Scene* const scene = proxy->Owner.Context;
			const Entity entity = scene == nullptr ? Entity{} : scene->FindEntityByUUID(proxy->Owner.ID);
			if (!entity.IsValid() || entity.GetHandle() != proxy->Owner.Handle)
			{
				const std::string label = proxy->Owner.Name + "#" + proxy->Owner.ID.ToString();
				ScriptRaise(state, "Entity '%s' has been destroyed", label.c_str());
			}
			return entity;
		}

		// The running scene's audio source for the entity a component method was
		// called on. A scene that is not running has no sources, which section 9.5's
		// verification order names as "<system> is not running".
		AudioSourceInstance* RequireSource(lua_State* state, std::string_view component, std::string_view method)
		{
			const Entity entity = RequireOwner(state, component, method);
			const Scene* const scene = entity.GetScene();
			AudioSourceInstance* const source = scene == nullptr ? nullptr : scene->GetAudioSource(entity);
			if (source == nullptr)
			{
				Report(state, component, method, "audio is not running");
			}
			return source;
		}

		// --- reading arguments, section 9.5.4 ---

		float ReadNumber(lua_State* state, int index, std::string_view what, std::string_view function)
		{
			if (!lua_isnumber(state, index))
			{
				ScriptRaise(state, "Audio.%.*s: expects a number for %.*s, got %s", static_cast<int>(function.size()), function.data(),
					static_cast<int>(what.size()), what.data(), ScriptTypeName(state, index).c_str());
			}
			return static_cast<float>(lua_tonumber(state, index));
		}

		// Section 9.6.11's `group`: "Master", "Music" or "SFX", the three names the
		// reflected enum carries.
		AudioGroup ReadGroup(lua_State* state, int index, std::string_view function)
		{
			if (!lua_isstring(state, index))
			{
				ScriptRaise(state, "Audio.%.*s: expects a group name ('Master', 'Music' or 'SFX'), got %s",
					static_cast<int>(function.size()), function.data(), ScriptTypeName(state, index).c_str());
			}
			const std::string_view group = lua_tostring(state, index);
			if (group == "Master") return AudioGroup::Master;
			if (group == "Music") return AudioGroup::Music;
			if (group == "SFX") return AudioGroup::SFX;
			ScriptRaise(state, "Audio.%.*s: expects 'Master', 'Music' or 'SFX', got '%.*s'", static_cast<int>(function.size()),
				function.data(), static_cast<int>(group.size()), group.data());
		}

		// The `Asset` usertype at `index`, or nullptr. The same metatable check
		// ScriptAssets.cpp makes, since the `Asset` value is what section 9.6.9
		// hands out and what section 9.6.11's `clip` accepts.
		[[nodiscard]] const AssetHandle* AssetAt(lua_State* state, int index)
		{
			if (lua_getmetatable(state, index) == 0) return nullptr;
			lua_getfield(state, -1, "__name");
			const bool match = lua_isstring(state, -1) != 0 && std::string_view{ lua_tostring(state, -1) } == AssetMetatableName();
			lua_pop(state, 2);
			if (!match) return nullptr;
			return static_cast<const AssetHandle*>(lua_touserdata(state, index));
		}

		// Section 9.6.11's `clip`: an `Asset` or a path. A path the registry does
		// not know resolves to no clip, which PlayOneShot answers with nil and the
		// engine's once-per-clip warning (section 8.8); an asset that is not an
		// AudioClip raises, the way the section's table says.
		Ref<AudioClip> ReadClip(lua_State* state, int index, std::string_view function)
		{
			AssetManagerBase* const assets = AssetManagerOf();
			if (assets == nullptr)
			{
				ScriptRaise(state, "Audio.%.*s: audio is not running", static_cast<int>(function.size()), function.data());
			}

			AssetHandle handle;
			if (const AssetHandle* const asset = AssetAt(state, index); asset != nullptr)
			{
				handle = *asset;
			}
			else if (lua_type(state, index) == LUA_TSTRING)
			{
				std::size_t length = 0;
				const char* const text = lua_tolstring(state, index, &length);
				handle = assets->FindAssetByPath(std::string_view(text, length));
				if (!assets->IsAssetHandleValid(handle))
				{
					// The engine warns once per null clip; handing it nothing is the
					// same answer a broken handle gets, so the script sees nil.
					return nullptr;
				}
			}
			else
			{
				ScriptRaise(state, "Audio.%.*s: expects an AudioClip or a path, got %s", static_cast<int>(function.size()), function.data(),
					ScriptTypeName(state, index).c_str());
			}

			const AssetMetadata* const metadata = assets->GetMetadata(handle);
			if (metadata == nullptr || metadata->Type != AssetType::AudioClip)
			{
				ScriptRaise(state, "Audio.%.*s: expects an AudioClip, got a %s asset", static_cast<int>(function.size()), function.data(),
					AssetTypeToString(metadata != nullptr ? metadata->Type : AssetType::None));
			}
			const Ref<Asset> resolved = assets->GetAsset(handle);
			if (resolved == nullptr) return nullptr;
			return std::dynamic_pointer_cast<AudioClip>(resolved);
		}

		// The optional trailing Vec3 of `PlayOneShot`, or nothing at all.
		std::optional<glm::vec3> ReadOptionalPosition(lua_State* state, int index, std::string_view function)
		{
			if (lua_isnoneornil(state, index)) return std::nullopt;
			std::string name;
			std::vector<float> components;
			if (!ReadScriptValue(state, index, name, components) || name != "Vec3" || components.size() != 3)
			{
				ScriptRaise(state, "Audio.%.*s: expects a Vec3 position, got %s", static_cast<int>(function.size()), function.data(),
					ScriptTypeName(state, index).c_str());
			}
			return glm::vec3{ components[0], components[1], components[2] };
		}

		// --- section 9.6.11's module ---

		// The `Voice` table StopOneShot reads back: the slot and the serial that
		// make the handle unique, section 8.1.2's VoiceHandle.
		void PushVoice(lua_State* state, VoiceHandle handle)
		{
			lua_createtable(state, 0, 2);
			lua_pushinteger(state, static_cast<std::int64_t>(handle.Slot));
			lua_setfield(state, -2, "Slot");
			lua_pushinteger(state, static_cast<std::int64_t>(handle.Serial));
			lua_setfield(state, -2, "Serial");
		}

		int PlayOneShot(lua_State* state)
		{
			constexpr std::string_view function = "PlayOneShot";
			AudioEngine* const audio = RequireAudio(state, function);
			const Ref<AudioClip> clip = ReadClip(state, 1, function);

			OneShotParams params;
			params.Position = ReadOptionalPosition(state, 2, function);
			if (!lua_isnoneornil(state, 3)) params.Volume = ReadNumber(state, 3, "volume", function);
			if (!lua_isnoneornil(state, 4)) params.Group = ReadGroup(state, 4, function);

			const VoiceHandle voice = audio->PlayOneShot(clip, params);
			if (!voice.IsValid())
			{
				// The engine has already warned about the clip; the script is told
				// with nil, section 9.6.11's table.
				lua_pushnil(state);
				return 1;
			}
			PushVoice(state, voice);
			return 1;
		}

		int StopOneShot(lua_State* state)
		{
			constexpr std::string_view function = "StopOneShot";
			AudioEngine* const audio = RequireAudio(state, function);

			VoiceHandle voice;
			if (!lua_istable(state, 1))
			{
				ScriptRaise(
					state, "Audio.StopOneShot: expects the Voice table PlayOneShot returned, got %s", ScriptTypeName(state, 1).c_str());
			}
			lua_getfield(state, 1, "Slot");
			if (!lua_isinteger(state, -1))
			{
				ScriptRaise(state, "Audio.StopOneShot: the Voice table has no integer 'Slot' field");
			}
			voice.Slot = static_cast<uint32_t>(lua_tointeger(state, -1));
			lua_pop(state, 1);
			lua_getfield(state, 1, "Serial");
			if (!lua_isinteger(state, -1))
			{
				ScriptRaise(state, "Audio.StopOneShot: the Voice table has no integer 'Serial' field");
			}
			voice.Serial = static_cast<uint64_t>(lua_tointeger(state, -1));
			lua_pop(state, 1);

			// A voice that already finished or was stolen is a no-op, section 8.5.
			audio->StopOneShot(voice);
			return 0;
		}

		int SetGroupVolume(lua_State* state)
		{
			constexpr std::string_view function = "SetGroupVolume";
			AudioEngine* const audio = RequireAudio(state, function);
			const AudioGroup group = ReadGroup(state, 1, function);
			const float volume = ReadNumber(state, 2, "volume", function);
			// The engine clamps into [0, 1] and warns once per group (section 8.8).
			audio->SetGroupVolume(group, volume);
			return 0;
		}

		int GetGroupVolume(lua_State* state)
		{
			constexpr std::string_view function = "GetGroupVolume";
			AudioEngine* const audio = RequireAudio(state, function);
			const AudioGroup group = ReadGroup(state, 1, function);
			lua_pushnumber(state, audio->GetGroupVolume(group));
			return 1;
		}

		int StopAll(lua_State* state)
		{
			constexpr std::string_view function = "StopAll";
			RequireAudio(state, function)->StopAll();
			return 0;
		}

		struct FunctionInfo
		{
			std::string_view Name;
			ScriptFunction Function;
			std::string_view Signature;
			std::string_view Description;
			std::string_view Example;
		};

		// Section 9.6.11's table, in its order.
		const std::array<FunctionInfo, 5> Functions = {
			FunctionInfo{ "PlayOneShot",    &PlayOneShot,
						 "PlayOneShot(clip: Asset, position: Vec3?, volume: number?, group: string?): Voice|nil",   "Plays `clip` once, at `position` when given and `volume` (clamped to [0, 2]) in the named group "
				"(\"Master\", \"Music\" or \"SFX\", default \"SFX\"). Returns the `Voice` table `{ Slot, Serial }`, or nil when the "
				"clip cannot play",				 "local voice = Audio.PlayOneShot(clip, Vec3(0, 0, 0), 0.8)" },
			FunctionInfo{ "StopOneShot",    &StopOneShot,    "StopOneShot(voice: Voice): void",
						 "Stops the voice `PlayOneShot` returned. A voice that already finished or was stolen by a newer "
				"one-shot is a no",																																  "Audio.StopOneShot(voice)"                                  },
			FunctionInfo{ "SetGroupVolume", &SetGroupVolume, "SetGroupVolume(group: string, volume: number): void",
						 "Sets the volume of one of the three groups, clamped into [0, 1]",                                                                          "Audio.SetGroupVolume(\"Music\", 0.5)"                      },
			FunctionInfo{ "GetGroupVolume", &GetGroupVolume, "GetGroupVolume(group: string): number",
						 "The current volume of one of the three groups",																							"local v = Audio.GetGroupVolume(\"SFX\")"                   },
			FunctionInfo{ "StopAll",        &StopAll,        "StopAll(): void",                                     "Stops every playing source and one-shot voice", "Audio.StopAll()"                                           },
		};
	} // namespace

	// --- section 9.6.7's AudioSource methods ---

	int AudioSourcePlay(lua_State* state)
	{
		constexpr std::string_view component = "AudioSource";
		RequireSource(state, component, "Play")->Play();
		return 0;
	}

	int AudioSourceStop(lua_State* state)
	{
		constexpr std::string_view component = "AudioSource";
		RequireSource(state, component, "Stop")->Stop();
		return 0;
	}

	int AudioSourcePause(lua_State* state)
	{
		constexpr std::string_view component = "AudioSource";
		RequireSource(state, component, "Pause")->Pause();
		return 0;
	}

	int AudioSourceResume(lua_State* state)
	{
		constexpr std::string_view component = "AudioSource";
		RequireSource(state, component, "Resume")->Resume();
		return 0;
	}

	int AudioSourceIsPlaying(lua_State* state)
	{
		constexpr std::string_view component = "AudioSource";
		// Section 8.8: a broken engine answers false rather than raising, and a
		// source with no clip is simply not playing.
		lua_pushboolean(state, RequireSource(state, component, "IsPlaying")->IsPlaying());
		return 1;
	}

	int AudioSourceIsPaused(lua_State* state)
	{
		constexpr std::string_view component = "AudioSource";
		lua_pushboolean(state, RequireSource(state, component, "IsPaused")->IsPaused());
		return 1;
	}

	int AudioSourceSeek(lua_State* state)
	{
		constexpr std::string_view component = "AudioSource";
		const float seconds = ReadNumber(state, 2, "seconds", component);
		// The instance clamps into [0, length], section 8.3.2.
		RequireSource(state, component, "Seek")->Seek(seconds);
		return 0;
	}

	int AudioSourceGetPlaybackPosition(lua_State* state)
	{
		constexpr std::string_view component = "AudioSource";
		lua_pushnumber(state, RequireSource(state, component, "GetPlaybackPosition")->GetPlaybackPosition());
		return 1;
	}

	int AudioSourceGetLength(lua_State* state)
	{
		constexpr std::string_view component = "AudioSource";
		lua_pushnumber(state, RequireSource(state, component, "GetLength")->GetLength());
		return 1;
	}

	void DescribeScriptAudio(ScriptApiRegistry& registry)
	{
		for (const FunctionInfo& info : Functions)
		{
			registry.Register({ .ID = 0,
				.Module = "Audio",
				.Name = std::string(info.Name),
				.Kind = ScriptApiKind::Function,
				.Signature = std::string(info.Signature),
				.Description = std::string(info.Description),
				.Example = std::string(info.Example),
				.CallCount = 0 });
		}
	}

	void BindScriptAudio(lua_State* state, const ScriptApiRegistry* registry, ScriptEngine* engine)
	{
		g_Engine = engine;
		g_Registry = registry;

		lua_createtable(state, 0, static_cast<int>(Functions.size()));
		// The table's absolute index: installing a function pushes it first, which
		// moves the table down one.
		const int table = lua_absindex(state, -1);

		if (registry == nullptr)
		{
			// The scratch state that parses a schema counts nothing (section 9.5.1).
			for (const FunctionInfo& info : Functions)
			{
				lua_pushcfunction(state, info.Function);
				lua_setfield(state, table, std::string(info.Name).c_str());
			}
			lua_setglobal(state, "Audio");
			return;
		}

		// The macro pushes the function, sets it on the table and counts the call, so
		// the module needs none of that itself.
		for (const FunctionInfo& info : Functions)
		{
			BS_SCRIPT_FUNCTION(*g_Registry, table, "Audio", info.Name, info.Function);
		}
		lua_setglobal(state, "Audio");
	}
} // namespace Basalt::Scripting
