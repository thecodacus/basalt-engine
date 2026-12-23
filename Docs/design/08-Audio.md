# 08 — Audio (miniaudio)

Units in this chapter:
- positions in metres (world space, right-handed, +Y up);
- volumes as linear gain factors (1.0 = unchanged, 0.0 = silent);
- pitch as a playback-rate multiplier (1.0 = original);
- time in seconds;
- sample rate in Hz.

miniaudio's version is pinned in [02-RepoAndBuild.md §2.3](02-RepoAndBuild.md). It is vendored as `ThirdParty/miniaudio/miniaudio.h` (plus `miniaudio.c` if the pinned release splits the implementation). **No header outside `Basalt/Source/Basalt/Audio/` includes miniaudio.**

## 8.1 Engine setup

### 8.1.1 Implementation translation unit

miniaudio **0.11.26** is vendored as `ThirdParty/miniaudio/miniaudio.h` + `miniaudio.c` and compiled into the static C library target `miniaudio` from `miniaudio_impl.c`. That file includes `stb_vorbis.c` header-only, then `miniaudio.c`, then the `stb_vorbis.c` implementation, which is miniaudio's documented way to enable Ogg Vorbis. Its PUBLIC definitions are `MA_NO_ENCODING` and `MA_NO_GENERATION`. **The exact file, definitions and platform link libraries are owned by [02-RepoAndBuild.md §2.3](02-RepoAndBuild.md).** `Basalt` links `miniaudio` PRIVATE.

**API verification:** every `ma_*` function, struct member, flag and enum value in this chapter was checked against `miniaudio.h` at tag `0.11.26`.

### 8.1.2 Types and public interface

All types live in namespace `Basalt`, in `Basalt/Source/Basalt/Audio/`. miniaudio types appear only in private members.

**`AudioGroup`** (`enum class`, `uint8_t`, serialized by name): `Master` = 0, `Music` = 1, `SFX` = 2.

**`AudioEngineSpecification`** (struct, passed to `Initialize`):

| Field | Type | Default | Range / meaning |
|---|---|---|---|
| `Headless` | bool | false | true → no device is opened; `Update` pulls frames in simulated time (§8.4) |
| `FileSystem` | `VirtualFileSystem*` | nullptr | non-owning; nullptr → `Application::Get().GetVirtualFileSystem()` |
| `SampleRate` | uint32 | 48000 | [22050, 192000] Hz |
| `Channels` | uint32 | 2 | fixed at 2 (stereo) in 1.0; any other value is clamped to 2 with a `Warn` |
| `MaxOneShotVoices` | uint32 | 64 | [8, 256] |
| `MasterVolume`, `MusicVolume`, `SFXVolume` | float | 1.0 each | [0, 1] |

**`OneShotParams`** (struct, passed to `PlayOneShot`):

| Field | Type | Default | Range / meaning |
|---|---|---|---|
| `Position` | `std::optional<glm::vec3>` | empty | set → spatial at this world position; empty → 2D |
| `Volume` | float | 1.0 | [0, 2] |
| `Pitch` | float | 1.0 | [0.1, 4] |
| `Group` | `AudioGroup` | `SFX` | — |
| `MinDistance` | float | 1.0 | [0.01, 10000] m; spatial only |
| `MaxDistance` | float | 50.0 | [MinDistance, 100000] m; spatial only |

**`VoiceHandle`** (value type): `Slot` (uint32, default `UINT32_MAX` = invalid) and `Serial` (uint64, default 0; detects stale handles). `IsValid()` returns `Slot != UINT32_MAX`.

**`AudioEngine`** (class; default-constructible, non-copyable; the destructor calls `Shutdown()`). Every operation is main-thread only (asserted). When the engine is disabled (§8.1.3 step 4) every operation is a no-op and returns its "empty" value.

| Operation | Inputs → output | Behaviour |
|---|---|---|
| `Initialize` | `const AudioEngineSpecification&` → `Result<void>` | §8.1.3. Example: `Initialize({ .Headless = true })` |
| `Shutdown` | — | §8.1.4; idempotent |
| `IsInitialized` | → bool | true after a successful `Initialize` until `Shutdown` |
| `HasDevice` | → bool | false when headless or after the no-device fallback |
| `SetGroupVolume` | `AudioGroup`, float → — | clamps to [0, 1]; §8.6 |
| `GetGroupVolume` | `AudioGroup` → float | current group volume |
| `SetListener` | position, forward, up (`glm::vec3`, world space) → — | §8.4 step 1 |
| `PlayOneShot` | `const Ref<AudioClip>&`, `const OneShotParams&` → `VoiceHandle` | §8.5; invalid handle on failure |
| `StopOneShot` | `VoiceHandle` → — | §8.5; stale or invalid handle → no-op |
| `StopAll` | — | stops all one-shots and every registered `AudioSourceInstance` (§8.6) |
| `PauseAll` | bool paused → — | §8.6 |
| `Update` | float deltaTime (scaled frame delta, s) → — | §8.4 step 3 |
| `ReadFrames` | `float* output`, uint32 frameCount → uint32 frames read | headless only (asserted); interleaved stereo f32; advances the mix |
| `GetLastHeadlessMix` | → `std::span<const float>` | headless only; the frames pulled by the last `Update` |
| `GetNativeEngine` | → `ma_engine*` | for `AudioSourceInstance` only |
| `GetNativeGroup` | `AudioGroup` → `ma_sound_group*` | nullptr for `Master` (the sound routes to the engine endpoint) |
| `RegisterSource` / `UnregisterSource` | `AudioSourceInstance*` → — | non-owning registry used by `PauseAll`/`StopAll` |

`AudioEngine` private state (required, because §8.1.3–§8.6 refer to it):

| Member | Type | Meaning |
|---|---|---|
| `m_Specification` | `AudioEngineSpecification` | the clamped spec |
| `m_Vfs` | `EngineAudioVfs` (§8.2) | declared before `m_ResourceManager` so it outlives it |
| `m_ResourceManager` | `ma_resource_manager` | decoded-data cache |
| `m_Engine` | `ma_engine` | — |
| `m_MusicGroup`, `m_SFXGroup` | `ma_sound_group` | — |
| `m_Voices` | `std::vector<OneShotVoice>` | size `MaxOneShotVoices`, allocated once in `Initialize` |
| `m_Sources` | `std::vector<AudioSourceInstance*>` | non-owning registry |
| `m_NextSerial` | uint64 | starts at 1 |
| `m_HeadlessMix` | `std::vector<float>` | headless scratch buffer, reused |
| `m_Initialized`, `m_HasDevice`, `m_Paused` | bool | false initially |

Each `OneShotVoice` holds `Sound` (`ma_sound`), `Initialized` (bool: `ma_sound_init` succeeded and `ma_sound_uninit` has not been called yet), `InUse` (bool), `Serial` (uint64: the value of `m_NextSerial` when it started) and `PausedByEngine` (bool).

**`AudioSourceInstance`** (class; non-copyable, non-movable). Constructed with `(AudioEngine&, const AudioSourceComponent&)` on the main thread: it registers itself with the engine and calls `InitSound`. The destructor stops the sound, calls `ma_sound_uninit` and unregisters. All operations are main-thread only.

| Operation | Inputs → output | Behaviour |
|---|---|---|
| `Play` | — | from the start if stopped, from the cursor if paused; no playable clip → `Warn` once per instance (§8.3.2) |
| `Stop` | — | stops and rewinds to 0 |
| `Pause` | — | stops and keeps the cursor; sets `m_Paused` |
| `Resume` | — | continues if paused; otherwise no-op |
| `IsPlaying`, `IsPaused` | → bool | — |
| `Seek` | float seconds → — | clamped to [0, clip length] |
| `GetPlaybackPosition` | → float s | — |
| `GetLength` | → float s | 0 when there is no clip |
| `ApplyComponent` | `const AudioSourceComponent&`, `AudioSourceChange` → — | applies the changed fields (§8.3.2) |
| `SetWorldTransform` | position, forward (`glm::vec3`) → — | §8.4 step 2 |
| `SetEnginePaused` | bool → — | used by `PauseAll` (§8.6) |
| `SetEntityActive` | bool active → — | inactive → pause, remembering whether it was playing; active → resume only if it was |

Private state: `m_Engine` (`AudioEngine&`, non-owning; the engine outlives every source), `m_Sound` (`ma_sound`), `m_SoundInitialized` (bool), `m_Paused` (paused by script/API), `m_PausedByEngine` (paused by `PauseAll`), `m_PausedByInactive` (paused because the entity became inactive), `m_ClipHandle` (`AssetHandle`, 0), `m_Group` (`AudioGroup`, `SFX`). Private helpers: `InitSound(component) → Result<void>` (re)creates `m_Sound` (§8.3.2); `UninitSound()` releases it if initialised.

**Ownership:**
- `Application` owns one `AudioEngine` by value. It is initialised after the VFS and before layers, and shut down after layers are popped.
- Each running `Scene` owns its `AudioSourceInstance`s (`m_AudioSources`, an `std::unordered_map<entt::entity, Scope<AudioSourceInstance>>`, plus `m_AudioSourceOrder` in creation order for iteration; [05-ECS-Scene.md §5.1.2](05-ECS-Scene.md)).
  - **Created:** in `OnRuntimeStart` (after physics, before scripts; [05-ECS-Scene.md §5.7.4](05-ECS-Scene.md)), and when the component is added at runtime. A source whose `PlayOnStart` is true and whose entity is active starts playing when it is created.
  - **Destroyed:** at the destroy-queue flush, on component removal, and in `OnRuntimeStop` (after scripts, before physics).
  - **Activation:** when the entity becomes inactive, `SetEntityActive(false)` pauses the source; when it becomes active, `SetEntityActive(true)` resumes it if it was playing ([05-ECS-Scene.md §5.7.3](05-ECS-Scene.md)).
- `AudioClip` assets are owned by the asset manager. Decoded PCM is owned by miniaudio's resource manager, keyed by VFS path and reference-counted per `ma_sound` that uses it.

**Threading:**
- Every `AudioEngine` and `AudioSourceInstance` method is main-thread only (asserted).
- miniaudio's device thread and resource-manager job thread run internally and call only the VFS callbacks (§8.2), which must be thread-safe.

### 8.1.3 Initialize

`AudioEngine::Initialize(spec)`:

1. Clamp the spec to the ranges above, with one `Warn` per clamped value (tag `Audio`).
2. `m_Vfs.Initialize(spec.FileSystem ? *spec.FileSystem : Application::Get().GetVirtualFileSystem())` (§8.2).
3. Create the resource manager: `ma_resource_manager_config_init()`, then set the fields below and call `ma_resource_manager_init(&config, &m_ResourceManager)`.

   | `ma_resource_manager_config` field | Value | Why |
   |---|---|---|
   | `pVFS` | `&m_Vfs` | all reads go through the VFS (§8.2) |
   | `decodedFormat` | `ma_format_f32` | — |
   | `decodedChannels` | 0 | keep the source channel count |
   | `decodedSampleRate` | `spec.SampleRate` | resample once at decode time |
   | `jobThreadCount` | 1 | — |

   Failure → return `ErrorCode::AudioInitFailed` with `ma_result_description(result)`.
4. Create the engine: `ma_engine_config_init()`, then set the fields below and call `ma_engine_init(&config, &m_Engine)`.

   | `ma_engine_config` field | Value |
   |---|---|
   | `pResourceManager` | `&m_ResourceManager` |
   | `channels` | `spec.Channels` |
   | `sampleRate` | `spec.SampleRate` |
   | `listenerCount` | 1 |
   | `noDevice` | `MA_TRUE` if `spec.Headless`, else `MA_FALSE` |
   | `periodSizeInMilliseconds` | 10 |

   - If `Headless == false` and init fails (no audio device, no backend): log `Warn` `"No audio device available (<description>); audio runs silently"`, set `ec.noDevice = MA_TRUE`, and retry. `m_HasDevice = false`. A missing sound card is never fatal.
   - If the retry also fails: uninit the resource manager and return `ErrorCode::AudioInitFailed`. This is **not fatal**: `Application` logs `Error` and continues with a disabled `AudioEngine`, where every call is a no-op and `PlayOneShot` returns an invalid handle ([01-Architecture.md](01-Architecture.md), startup step 13).
5. `ma_sound_group_init(&m_Engine, 0, nullptr, &m_MusicGroup)` and the same for `m_SFXGroup` (both attached to the engine endpoint).
6. Set the volumes: `ma_engine_set_volume(&m_Engine, MasterVolume)`, `ma_sound_group_set_volume(&m_MusicGroup, MusicVolume)`, `ma_sound_group_set_volume(&m_SFXGroup, SFXVolume)`.
7. Listener defaults:
   - `ma_engine_listener_set_position(&m_Engine, 0, 0, 0, 0)`;
   - `ma_engine_listener_set_direction(&m_Engine, 0, 0, 0, -1)`;
   - `ma_engine_listener_set_world_up(&m_Engine, 0, 0, 1, 0)`.
8. `m_Voices.resize(MaxOneShotVoices)`. Voices are not initialised until used.
9. `m_Initialized = true`; log `Info` `"Audio initialised: <backend name or 'no device'>, <rate> Hz"`.

**Device loss** (headphones unplugged, default device changed): miniaudio reroutes to the new default device where the backend supports it (WASAPI, Core Audio, PulseAudio/PipeWire). If the device stops (`ma_device_notification_type_stopped` with no restart), the engine logs `Warn` once and continues. Sounds keep advancing their state, and nothing is heard until the device returns. No engine code depends on the device running.

### 8.1.4 Shutdown

1. `StopAll()`.
2. Uninit every initialised one-shot voice (`ma_sound_uninit`).
3. Every registered `AudioSourceInstance` must already be destroyed. Scenes are stopped before `Application` shuts audio down; `BS_CORE_ASSERT(m_Sources.empty())`.
4. `ma_sound_group_uninit(&m_SFXGroup)`, `ma_sound_group_uninit(&m_MusicGroup)`.
5. `ma_engine_uninit(&m_Engine)`.
6. `ma_resource_manager_uninit(&m_ResourceManager)`.
7. `m_Vfs.Shutdown()`.

## 8.2 VFS bridge (`EngineAudioVfs`)

miniaudio reads files through `ma_vfs_callbacks`. The engine implements them over `VirtualFileSystem` so clips load from `Assets/` in the editor and from the `.pak` at runtime through the same code.

`EngineAudioVfs` is a struct in `Basalt/Source/Basalt/Audio/`:
- **`Callbacks`** (`ma_vfs_callbacks`) **must be its first member**, because miniaudio casts the `ma_vfs*` it is given to `ma_vfs_callbacks*`.
- **`Vfs`** (`VirtualFileSystem*`, non-owning, default nullptr).
- **`Initialize(VirtualFileSystem&)`** stores the pointer and fills `Callbacks` with static functions implementing the table below; **`Shutdown()`** clears the pointer.

**Callback contract** (all may be called on miniaudio's job thread *and* the main thread at the same time, so each file handle is used by one thread at a time, but different handles are used concurrently):

| Callback | Behaviour |
|---|---|
| `onOpen(pVFS, pFilePath, openMode, pFile)` | `openMode` must be `MA_OPEN_MODE_READ`; otherwise return `MA_ACCESS_DENIED`. `pFilePath` is the VFS URI the engine passed to `ma_sound_init_from_file` (always `assets://...` or `engine://...`). Call `Vfs->OpenRead(path)` → `Scope<IFileReader>`. Not found → `MA_DOES_NOT_EXIST`; other failure → `MA_ERROR`. On success, `*pFile = reader.release()` (ownership passes to miniaudio until `onClose`). |
| `onOpenW` | returns `MA_NOT_IMPLEMENTED`; the engine never uses wide paths (VFS URIs are UTF-8) |
| `onClose(pVFS, file)` | `delete static_cast<IFileReader*>(file)`; return `MA_SUCCESS` |
| `onRead(pVFS, file, pDst, sizeInBytes, pBytesRead)` | `reader->Read(pDst, size)` → bytes read. 0 bytes at end of file → `MA_AT_END`; I/O error → `MA_IO_ERROR`. |
| `onWrite` | `MA_ACCESS_DENIED` |
| `onSeek(pVFS, file, offset, origin)` | translate `ma_seek_origin_start/current/end` to `IFileReader::Seek`; out of range → `MA_BAD_SEEK` |
| `onTell(pVFS, file, pCursor)` | `reader->Tell()` |
| `onInfo(pVFS, file, pInfo)` | `pInfo->sizeInBytes = reader->GetSize()` |

`VirtualFileSystem::OpenRead` and `IFileReader` are defined in [03-CoreSystems.md §3.8](03-CoreSystems.md):
- for loose files the reader wraps a `std::FILE*`;
- at runtime, audio files are stored as **uncompressed raw-file pak entries** ([04-AssetSystem.md §4.6.3](04-AssetSystem.md)), and `PakArchive::OpenRawFile` gives a reader over the entry's byte range, so streaming seeks and reads directly.

`IFileReader::Read` returns `Result<size_t>`. An error maps to `MA_IO_ERROR`; `Seek` errors map to `MA_BAD_SEEK`.

## 8.3 Assets and components

### 8.3.1 `AudioClip` asset

The `AudioClip` class, its import settings (`LoadMode`: `Auto`, `Decompress` or `Stream`; `Auto` → `Stream` when the duration is ≥ 10 s) and its importer are defined in [04-AssetSystem.md §4.2.2 and §4.4.6](04-AssetSystem.md). The clip object holds only `VfsPath`, `Mode`, `Duration`, `Channels` and `SampleRate`; miniaudio reads the encoded file through §8.2. Supported formats: WAV (PCM 8/16/24/32-bit and float), FLAC, MP3, Ogg Vorbis.

**Measuring a file at import time** is `Basalt::ProbeAudioFile(path, reportName)` in `Basalt/Source/Basalt/Audio/AudioProbe.h`: it opens the file with miniaudio's file decoder, checks the channel count and decodes the first 1024 frames, and returns `AudioProbe { Channels, SampleRate, PcmFrames, DurationSeconds }`. It needs no engine, no device and no scene, which is why the editor's importer can call it while the audio engine of M13.1 does not exist yet; it is also the only place in the engine, besides `EngineAudioVfs`, that includes `miniaudio.h`, which keeps miniaudio a PRIVATE dependency of `Basalt` ([02-RepoAndBuild.md §2.2.6](02-RepoAndBuild.md)). NOTE (M13.1): the probe may be rebuilt on §8.2 so both paths read through the virtual file system; it is not part of the runtime contract. Miniaudio trims encoder delay and padding, so a 1 s clip measures 1.000000 s in every container the engine supports.

**Missing or failed clips** resolve to the built-in error asset **`SilentClip`** (handle `0000000000000050`, `engine://Audio/SilentClip`, `VfsPath` empty, flagged `Error`; [04-AssetSystem.md §4.8–§4.9](04-AssetSystem.md)). The audio engine treats any clip with an empty `VfsPath` or the `Error` flag as **no playable clip**.

### 8.3.2 `AudioSourceComponent`

Fields (defined in [05-ECS-Scene.md §5.2](05-ECS-Scene.md)), with their ranges and how runtime changes apply:

| Field | Type | Default | Range | Runtime change applies by |
|---|---|---|---|---|
| `Clip` | AudioClip handle | null | — | `InitSound` again; playback stops |
| `Volume` | float | 1.0 | [0, 2] | `ma_sound_set_volume` |
| `Pitch` | float | 1.0 | [0.1, 4] | `ma_sound_set_pitch` |
| `Loop` | bool | false | — | `ma_sound_set_looping` |
| `PlayOnStart` | bool | false | — | read only when the instance is created |
| `Spatial` | bool | true | — | `ma_sound_set_spatialization_enabled` |
| `MinDistance` | float | 1.0 | [0.01, 10000] m | `ma_sound_set_min_distance` |
| `MaxDistance` | float | 50.0 | [0.02, 100000] m; if `≤ MinDistance` → `MinDistance + 0.01`, Warn | `ma_sound_set_max_distance` |
| `Rolloff` | float | 1.0 | [0, 10] | `ma_sound_set_rolloff` |
| `Group` | enum `AudioGroup` | `SFX` | `Master` (0), `Music` (1), `SFX` (2) | `InitSound` again (the group is fixed at init); playback stops |

`AudioSourceChange` is a flag enum with one bit per row. The component's `OnChanged` hook passes the changed field's bit to `ApplyComponent`.

**`InitSound(component)`:**
1. `UninitSound()`.
2. No clip (`Clip == 0`), or the clip resolves to `SilentClip` or any clip with an empty `VfsPath` → return OK; the instance is silent, and `Play()` logs `Warn` once per instance: `"AudioSource on '<name>' has no playable clip"`.
3. `flags = (clip.Mode == Stream ? MA_SOUND_FLAG_STREAM : MA_SOUND_FLAG_DECODE)`. No `MA_SOUND_FLAG_ASYNC`: loads are synchronous, so `Play()` right after creation is audible and tests are deterministic.
4. `ma_sound_init_from_file(engine, clip.VfsPath.c_str(), flags, groupOrNull, nullptr, &m_Sound)`. Failure → `Error` `"Failed to load audio clip '<path>': <description>"` and return the error. The instance stays silent.
5. Apply all of the component's fields as in the table above, plus `ma_sound_set_attenuation_model(&m_Sound, ma_attenuation_model_inverse)`, `ma_sound_set_doppler_factor(&m_Sound, 0.0f)`, `ma_sound_set_positioning(&m_Sound, ma_positioning_absolute)`.

**`AudioListenerComponent`:** field `Active: bool` (default true). The first entity in creation order with an active `AudioListener` (and an active entity) is the listener. With none, the scene's active camera entity is the listener. With neither, the listener stays at the origin facing −Z.

## 8.4 Per-frame update

Step 8 of [05-ECS-Scene.md §5.8](05-ECS-Scene.md), after `TransformSystem::Update` and the destroy flush:

1. **Listener:** world position, forward (−Z axis of the world rotation) and up (+Y axis) of the listener entity → `AudioEngine::SetListener` → `ma_engine_listener_set_position/direction/world_up`.
2. **Sources:** for each `AudioSourceInstance` in entity creation order whose `Spatial` is true: `SetWorldTransform(worldPosition, worldForward)` → `ma_sound_set_position` and `ma_sound_set_direction`.
3. **`AudioEngine::Update(deltaTime)`:** in **headless** mode, first pull `frames = round(deltaTime × SampleRate)` frames (48000 by default) with `ma_engine_read_pcm_frames` into `m_HeadlessMix` (resized to `frames × 2` floats, interleaved stereo f32). Playback therefore advances in **simulated** time: deterministic runs hear exactly the frames they simulate, and tests inspect `GetLastHeadlessMix()`. Then, for each voice with `InUse && Initialized`, if `ma_sound_at_end(&voice.Sound)` → `ma_sound_uninit`, `Initialized = false`, `InUse = false`.

In the editor in edit mode, only the content-browser preview voice exists. `AudioEngine::Update(ts)` still runs every frame from `EditorLayer`, with the real frame delta.

## 8.5 One-shot voice pool

`PlayOneShot(clip, params)`:

1. If the engine is disabled, or the clip is null or in error → `Warn` once per clip handle, return an invalid handle.
2. **Pick a slot:** the lowest-index slot with `InUse == false`. If none is free, **steal** the in-use slot with the smallest `Serial` (the oldest one-shot): `ma_sound_stop` + `ma_sound_uninit`.
3. `ma_sound_init_from_file(engine, clip.VfsPath, MA_SOUND_FLAG_DECODE, group(params.Group), nullptr, &slot.Sound)`. One-shots always decode; the resource manager shares decoded data with other sounds of the same clip, so this costs no extra memory. Failure → `Error` once per clip, return an invalid handle.
4. Apply `Volume` and `Pitch`. If `Position` is set: spatialization on, the position, min/max distance, inverse attenuation, doppler 0. Otherwise spatialization off.
5. `ma_sound_start(&slot.Sound)`; `slot.InUse = true; slot.Initialized = true; slot.Serial = m_NextSerial++;` If the engine is paused, start it paused (`PausedByEngine = true`, not started).
6. Return `{ slotIndex, slot.Serial }`.

`StopOneShot(handle)`: if `handle.Serial` equals the slot's current `Serial` → stop + uninit and free the slot; otherwise no-op.

**Sound-source sounds (`AudioSourceInstance`) do not use the pool** and have no count limit.

## 8.6 Pause, stop and volumes

- `PauseAll(true)`: for every one-shot in use and every registered source whose sound is playing: `ma_sound_stop` (keeps the cursor) and `PausedByEngine = true`. `PauseAll(false)`: `ma_sound_start` on everything with `PausedByEngine`, then clear the flag. A source paused by a script (`m_Paused`) stays paused.
- **Called by:** editor play-mode Pause/Resume; `Scene.SetPaused` from Lua; window focus loss in the runtime when the project setting `Audio.MuteWhenUnfocused` is true (default true).

> **Implementation note (focus).** The third caller is `RuntimeSession::SetWindowFocused(bool)`, which `GameLayer::OnEvent` drives from
> `WindowFocusEvent` / `WindowLostFocusEvent` and `RuntimeSessionOptions::MuteAudioWhenUnfocused` turns on from the manifest's
> `Audio.MuteWhenUnfocused` -- the project's own setting, copied into `game.json` at export. The rule lives in the session because the
> session owns both the audio engine and the running scene while the caller owns the window; it remembers that *it* is the reason the
> game is silent, so a focus it never took resumes nothing, and a session that was not asked to mute -- a play session in the editor,
> a script test, both of which share the window the user is working in -- ignores the call. Only the pause the session applied is lifted:
> a source a script paused or an entity deactivated stays as it was, which is the reason 8.1.2 keeps apart.
- `StopAll()`: stop and uninit all one-shots; `Stop()` every registered source.
- **Group volumes:**
  - Master → `ma_engine_set_volume`;
  - Music/SFX → `ma_sound_group_set_volume`;
  - all clamped to [0, 1].

  The effective gain of a sound = Volume × group volume × master volume × spatial attenuation.

## 8.7 Audio project settings

`<Game>.bsproj` → `Settings.Audio`:

```json
"Audio": {
  "MasterVolume": 1.0,
  "MusicVolume": 0.8,
  "SFXVolume": 1.0,
  "SampleRate": 48000,
  "MaxOneShotVoices": 64,
  "MuteWhenUnfocused": true
}
```

| Key | Type | Default | Range |
|---|---|---|---|
| `MasterVolume`, `MusicVolume`, `SFXVolume` | float | 1.0 each | [0, 1] |
| `SampleRate` | int | 48000 | [22050, 192000] |
| `MaxOneShotVoices` | int | 64 | [8, 256] |
| `MuteWhenUnfocused` | bool | true | — |

Lua `Audio.SetGroupVolume` changes volumes for the running session only. Persisting player volume preferences is the game's job, via `Storage` ([09-Scripting.md §9.6.15](09-Scripting.md)).

> **Implementation note.** The editor honours this section: `Editor/Source/Editor/Project/Project.h`'s `ReadAudioSettings`
> reads it with the clamping §8.1.2 asks of every entry point, `EditorContext::ApplyProjectAudioVolumes` puts the three group
> volumes into a running engine, and `EditorContext::ReconfigureAudio` re-initialises the engine when a project opens and when a
> play session starts. The split is §8.1.2's own: the volumes are live because a user dragging one expects to hear it, while the
> rate and the voice count are fixed at Initialize and so are applied at the moments a user asks for something rather than on
> every step of a drag. `SetProjectSettingsCommand` applies the volumes on execute and on undo alike, so the Project Settings
> panel and `project.setSettings` give the engine one answer. `MuteWhenUnfocused` belongs to the game, not to the editor: it is
> `RuntimeSession::SetWindowFocused`'s rule (§8.8's note).

## 8.8 Error handling summary

| Situation | Behaviour |
|---|---|
| No audio device or backend | `Warn`, engine runs without a device (silent), everything else works |
| Engine init fails completely | `Error`, audio disabled, all calls are no-ops, `PlayOneShot` returns an invalid handle, Lua `AudioSource:IsPlaying()` returns false |
| Clip handle null, missing or failed (→ `SilentClip`) | `AudioSource:Play()` → `Warn` once per instance, silent |
| Clip fails to decode | `Error` once per clip, silent |
| Out-of-range field values | clamped by `ComponentDescriptor::Set`, `Warn` once per entity and field |
| Playing on a paused engine | queued as paused; starts on resume |
| One-shot pool exhausted | the oldest one-shot is stolen (no log; this is normal behaviour) |
| VFS read error mid-stream | miniaudio stops that sound; `Warn` once per sound: `"Audio stream error on '<path>'"` |

## 8.9 Editor behaviour

- Play mode Pause → `PauseAll(true)`; Stop → the scene's sources are destroyed and `StopAll()` is called.
- **Clip preview** in the content browser: one dedicated preview `ma_sound` owned by the editor layer, 2D in group `Master`. Play/Stop buttons; selecting another asset stops the preview.
- Spatial sources draw their `MinDistance` (solid) and `MaxDistance` (dashed) spheres when selected.

## 8.10 Scripting surface (summary; the full reference is in [09-Scripting.md §9.6](09-Scripting.md))

- `AudioSource` component: `Play()`, `Stop()`, `Pause()`, `Resume()`, `IsPlaying()`, `IsPaused()`, `Seek(s)`, `GetPlaybackPosition()`, `GetLength()`, plus the reflected fields of §8.3.2.
- `Audio` module: `PlayOneShot(clip, [position], [volume], [group])` → a voice handle, `StopOneShot(handle)`, `SetGroupVolume(group, v)`, `GetGroupVolume(group)`, `StopAll()`.

## 8.11 Tests (minimum)

Every test initialises the engine with `Headless = true` and the default spec unless it says otherwise. Clips come from `Tests/Data/Audio/` ([13-Testing.md §13.3.1](13-Testing.md)); "the sine clip" is `Sine440_1s.wav` (440 Hz, 1 s, amplitude 0.5), loaded with `LoadMode = Decompress` and `Spatial = false` unless the row says otherwise.

| Test | Given | When | Then |
|---|---|---|---|
| `Audio: headless init` | the default spec with `Headless = true` | `Initialize` | it returns OK and `HasDevice() == false` |
| `Audio: play produces signal` | a source playing the sine clip at volume 1 | `Update(0.1)`; then `Stop()` and `Update(0.1)` | the first mix has 4800 frames with RMS > 0.1; the second mix has RMS 0 |
| `Audio: volume and groups` | the sine-clip source in group `SFX` | SFX volume set to 0.5; then master volume set to 0 | the RMS is half the full-volume RMS within 1%; then it is 0 |
| `Audio: pause/resume` | a playing source | `Pause()`, `Update(0.1)` three times, `Resume()` | `GetPlaybackPosition()` does not change while paused and continues from the same position after `Resume` |
| `Audio: one-shot stealing` | `MaxOneShotVoices = 8` and 8 one-shots playing | a 9th `PlayOneShot`; then `StopOneShot` with the first handle | the 9th takes the slot with the oldest serial; the stale `StopOneShot` is a no-op |
| `Audio: spatial attenuation` | two sources playing the sine clip with `Spatial = true`, the inverse model, min 1 m, max 50 m; listener at the origin facing −Z | one at 2 m, one at 20 m, each played alone for `Update(0.1)` | the RMS at 2 m is greater than at 20 m |
| `Audio: formats` | `Sine440_1s.wav`, `.flac`, `.mp3` and `.ogg` | each plays in `Stream` and in `Decompress` mode | every combination decodes and gives RMS > 0 |
| `Audio: pak VFS` | a test pak containing the sine clip as a raw entry, mounted at `assets://` | the clip is played | RMS > 0 |
| `Audio: missing clip` | a source with `Clip = 0` | `Play()` twice | exactly one warning is logged and the mix RMS is 0 |
