// Section 11.4.12's viewport camera commands,
// Editor/Source/Editor/Rpc/Handlers/ViewportCommands.h.

#include "ViewportCommands.h"

#include "../../EditorCamera.h"
#include "../../EditorContext.h"
#include "../../EditorLayer.h"
#include "../../Panels/ViewportPanel.h"
#include "../../Project/Project.h"
#include "../CommandRegistry.h"
#include "../RpcError.h"
#include "../SchemaBuilder.h"
#include "Basalt/FileSystem/FileSystem.h"
#include "Basalt/Reflection/EnumTraits.h"
#include "Basalt/Renderer/RenderScene.h"
#include "Basalt/Scene/Components.h"
#include "Basalt/Scene/Entity.h"
#include "Basalt/Scene/Scene.h"
#include "EntityRef.h"

#include <stb_image_write.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <limits>
#include <optional>
#include <string>
#include <vector>

namespace Basalt::Editor
{
	namespace
	{
		// Section 11.4.12: the folder holds at most this many screenshots.
		constexpr size_t MaxScreenshots = 500;

		// Section 11.4.12's `ReturnBase64`, which is what makes an image an MCP image
		// content block rather than a path on a disk the client cannot see.
		std::string ToBase64(const std::vector<uint8_t>& bytes)
		{
			static constexpr char Alphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
			std::string out;
			out.reserve(((bytes.size() + 2) / 3) * 4);
			size_t index = 0;
			for (; index + 3 <= bytes.size(); index += 3)
			{
				const std::uint32_t group = (static_cast<std::uint32_t>(bytes[index]) << 16) |
					(static_cast<std::uint32_t>(bytes[index + 1]) << 8) | bytes[index + 2];
				out.push_back(Alphabet[(group >> 18) & 0x3F]);
				out.push_back(Alphabet[(group >> 12) & 0x3F]);
				out.push_back(Alphabet[(group >> 6) & 0x3F]);
				out.push_back(Alphabet[group & 0x3F]);
			}
			if (index + 1 == bytes.size())
			{
				const std::uint32_t group = static_cast<std::uint32_t>(bytes[index]) << 16;
				out.push_back(Alphabet[(group >> 18) & 0x3F]);
				out.push_back(Alphabet[(group >> 12) & 0x3F]);
				out.append("==");
			}
			else if (index + 2 == bytes.size())
			{
				const std::uint32_t group =
					(static_cast<std::uint32_t>(bytes[index]) << 16) | (static_cast<std::uint32_t>(bytes[index + 1]) << 8);
				out.push_back(Alphabet[(group >> 18) & 0x3F]);
				out.push_back(Alphabet[(group >> 12) & 0x3F]);
				out.push_back(Alphabet[(group >> 6) & 0x3F]);
				out.push_back('=');
			}
			return out;
		}

		// Section 11.4.12's defaults, in physical pixels.
		constexpr uint32_t DefaultCaptureWidth = 1280;
		constexpr uint32_t DefaultCaptureHeight = 720;

		// Section 11.4.12's `captureSequence` defaults and bound: a small frame, and at
		// most 120 of them per call.
		constexpr uint32_t DefaultSequenceWidth = 640;
		constexpr uint32_t DefaultSequenceHeight = 360;
		constexpr uint64_t MaxSequenceShots = 120;

		// Section 11.4.12 bounds a queued run at 100000 frames, and a sequence queues at
		// most that many, so the wait bound is the same one `play.runFrames` uses.
		constexpr int64_t MaxWaitFrames = 100000;

		// Section 11.3.1: the two directions between the logical pixels a client thinks
		// in and the physical ones a frame is rendered at.
		uint32_t ScaleExtent(double logical, double scale)
		{
			const double scaled = logical * scale;
			if (scaled < 1.0) return 1u;
			return static_cast<uint32_t>(std::lround(scaled));
		}

		uint32_t ScaleOrigin(double logical, double scale, uint32_t extent)
		{
			const double scaled = std::floor(logical * scale);
			if (scaled <= 0.0) return 0u;
			if (scaled >= static_cast<double>(extent)) return extent > 0u ? extent - 1u : 0u;
			return static_cast<uint32_t>(scaled);
		}

		// Section 6.17's views, named the way the rest of the engine names them: the
		// reflection traits are what the toolbar combo and this answer share.
		std::string_view DebugViewName(DebugViewMode mode)
		{
			return Reflection::EnumName(mode);
		}

		std::vector<std::string> DebugViewNames()
		{
			std::vector<std::string> names;
			for (const std::string_view& name : Reflection::EnumTraits<DebugViewMode>::Names)
			{
				names.emplace_back(name);
			}
			return names;
		}

		// Section 11.4.12: the camera the viewport is looking through, which is the
		// editor's own unless a session is playing with Simulate off -- the same
		// condition ViewportPanel renders with.
		std::string ViewportCameraMode(EditorContext& context)
		{
			return context.IsPlaying() && !context.GetPlayOptions().Simulate ? "Game" : "Editor";
		}

		// The scene's camera entity: the one section 6.4.4 step 1 picks, the first active
		// one in creation order that is marked primary.
		Basalt::Entity PrimaryCameraEntity(Scene& scene)
		{
			for (Basalt::Entity& entity : scene.GetEntitiesInCreationOrder())
			{
				if (entity.IsValid() && entity.IsActive() && entity.HasComponent<Basalt::CameraComponent>() &&
					entity.GetComponent<Basalt::CameraComponent>().Primary)
				{
					return entity;
				}
			}
			return {};
		}

		RpcHandlerResult GetCamera(EditorLayer& layer, const Json::Document& params)
		{
			(void)params;
			EditorContext& context = layer.GetContext();
			const EditorCamera& camera = context.GetCamera();

			Json::Document result = Json::Document::object();
			result["Mode"] = ViewportCameraMode(context);
			result["Position"] = Json::Document::array({ camera.GetPosition().x, camera.GetPosition().y, camera.GetPosition().z });
			result["Rotation"] =
				Json::Document::array({ static_cast<double>(camera.GetPitch()), static_cast<double>(camera.GetYaw()), 0.0 });
			result["FocalDistance"] = static_cast<double>(camera.GetFocalDistance());
			result["Target"] = Json::Document::array({ camera.GetFocalPoint().x, camera.GetFocalPoint().y, camera.GetFocalPoint().z });
			result["FieldOfView"] = static_cast<double>(camera.GetSettings().FieldOfView);
			result["NearClip"] = static_cast<double>(camera.GetSettings().NearClip);
			result["FarClip"] = static_cast<double>(camera.GetSettings().FarClip);
			const ViewportPanel* viewport = layer.GetViewportPanel();
			result["DebugView"] = viewport != nullptr ? std::string(DebugViewName(viewport->GetDebugView())) : "Lit";
			return RpcHandlerResult::Ok(std::move(result));
		}

		RpcHandlerResult SetCamera(EditorLayer& layer, const Json::Document& params)
		{
			EditorContext& context = layer.GetContext();
			EditorCamera& camera = context.GetCamera();

			const glm::vec3 position =
				params.contains("Position") ? Json::ToVec3(params.at("Position"), "Position").GetValue() : camera.GetPosition();
			const float pitch =
				params.contains("Pitch") ? static_cast<float>(Json::ToFloat(params.at("Pitch"), "Pitch").GetValue()) : camera.GetPitch();
			const float yaw =
				params.contains("Yaw") ? static_cast<float>(Json::ToFloat(params.at("Yaw"), "Yaw").GetValue()) : camera.GetYaw();
			float focalDistance = params.contains("FocalDistance")
				? static_cast<float>(Json::ToFloat(params.at("FocalDistance"), "FocalDistance").GetValue())
				: camera.GetFocalDistance();

			if (params.contains("Target"))
			{
				// Section 11.4.12: a target places the camera so it looks at the point.
				// The camera keeps its orientation, so this moves the eye along the
				// focal ray rather than turning it, and a focal distance is the only way
				// to say how far back from the point the eye stands.
				const glm::vec3 target = Json::ToVec3(params.at("Target"), "Target").GetValue();
				const glm::vec3 forward = camera.GetForward();
				camera.SetPose(target - forward * focalDistance, pitch, yaw, focalDistance);
			}
			else
			{
				camera.SetPose(position, pitch, yaw, focalDistance);
			}

			const EditorCamera& applied = context.GetCamera();
			Json::Document result = Json::Document::object();
			result["Position"] = Json::Document::array({ applied.GetPosition().x, applied.GetPosition().y, applied.GetPosition().z });
			result["FocalDistance"] = static_cast<double>(applied.GetFocalDistance());
			return RpcHandlerResult::Ok(std::move(result));
		}

		RpcHandlerResult Focus(EditorLayer& layer, const Json::Document& params)
		{
			EditorContext& context = layer.GetContext();
			Scene* scene = context.GetActiveScene();
			if (scene == nullptr)
			{
				return RpcHandlerResult::FailedWith(MakeRpcError(RpcErrorCode::InvalidState, "there is no scene to focus in"));
			}
			const EntityRefResult resolved = ResolveEntityRef(*scene, params.at("Entity"));
			if (!resolved.Ok())
			{
				return RpcHandlerResult::FailedWith(resolved.Error);
			}

			// Section 11.4.12's `Padding` grows the box the camera frames. An entity
			// with no mesh has a box of a point, which the camera turns into a metre
			// around its centre (10-Editor.md section 10.3.13).
			Basalt::AABB bounds = layer.GetEntityBounds(resolved.Resolved);
			const glm::vec3 grow{ static_cast<float>(
				params.contains("Padding") ? Json::ToFloat(params.at("Padding"), "Padding").GetValue() : 0.1f) };
			bounds.Min -= grow;
			bounds.Max += grow;
			context.GetCamera().Focus(bounds);

			const glm::vec3 target = (bounds.Min + bounds.Max) * 0.5f;
			Json::Document result = Json::Document::object();
			result["Target"] = Json::Document::array({ target.x, target.y, target.z });
			result["FocalDistance"] = static_cast<double>(context.GetCamera().GetFocalDistance());
			return RpcHandlerResult::Ok(std::move(result));
		}

		// Section 11.4.12's default folder, created on the way. A screenshot and a
		// sequence are written to it alike, and a sequence's files sit beside the
		// screenshots rather than in a folder of their own because the prune below reads
		// this folder alone: a subfolder would keep its files forever.
		std::filesystem::path ScreenshotDirectory(const EditorContext& context)
		{
			const Project* project = context.GetActiveProject();
			std::filesystem::path directory =
				project != nullptr ? project->GetDirectory() / ".basalt" / "screenshots" : std::filesystem::path(".basalt/screenshots");
			std::error_code code;
			std::filesystem::create_directories(directory, code);
			return directory;
		}

		// Section 11.4.12's `<yyyyMMdd-HHmmss-SSS>`, the stamp both defaults carry.
		std::string ScreenshotStamp()
		{
			const auto now = std::chrono::system_clock::now();
			const std::time_t seconds = std::chrono::system_clock::to_time_t(now);
			const std::uint64_t milliseconds =
				static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()).count()) % 1000u;
			std::tm parts{};
#if defined(_WIN32)
			localtime_s(&parts, &seconds);
#else
			localtime_r(&seconds, &parts);
#endif
			// Wide enough for the worst case GCC computes rather than the one that
			// happens: the six int fields of `struct tm` are not bounded by the format,
			// and -Wformat-truncation is an error here.
			char stamp[96] = { 0 };
			std::snprintf(stamp, sizeof(stamp), "%04d%02d%02d-%02d%02d%02d-%03llu", parts.tm_year + 1900, parts.tm_mon + 1, parts.tm_mday,
				parts.tm_hour, parts.tm_min, parts.tm_sec, static_cast<unsigned long long>(milliseconds));
			return stamp;
		}

		std::filesystem::path DefaultScreenshotPath(const EditorContext& context, std::string_view camera)
		{
			return ScreenshotDirectory(context) / (ScreenshotStamp() + "-" + std::string(camera) + ".png");
		}

		// Section 11.4.12: the folder keeps at most 500 screenshots and the oldest go.
		// The limit is applied after every write, so a project that has been captured
		// into for a long time does not fill its disk.
		void PruneScreenshotFolder(const std::filesystem::path& directory, size_t limit)
		{
			std::vector<std::pair<std::filesystem::file_time_type, std::filesystem::path>> files;
			std::error_code code;
			for (const auto& entry : std::filesystem::directory_iterator(directory, code))
			{
				if (!entry.is_regular_file() || entry.path().extension() != ".png")
				{
					continue;
				}
				files.emplace_back(entry.last_write_time(), entry.path());
			}
			if (code || files.size() <= limit)
			{
				return;
			}

			std::sort(files.begin(), files.end(), [](const auto& left, const auto& right) { return left.first < right.first; });
			for (size_t index = 0; index < files.size() - limit; ++index)
			{
				std::error_code removal;
				std::filesystem::remove(files[index].second, removal);
			}
		}

		// Section 6.17's view by name, as the three image commands take it.
		std::optional<Basalt::DebugViewMode> ParseDebugView(const std::string& name)
		{
			for (uint32_t value = 0; value <= static_cast<uint32_t>(DebugViewMode::Wireframe); ++value)
			{
				if (DebugViewName(static_cast<DebugViewMode>(value)) == name)
				{
					return static_cast<DebugViewMode>(value);
				}
			}
			return std::nullopt;
		}

		// Section 11.4.12's `Width`/`Height`/`DebugView`, from whichever default the
		// command asks for: a screenshot is 1280x720, a sequence 640x360.
		struct CaptureView
		{
			uint32_t Width = 0;
			uint32_t Height = 0;
			Basalt::DebugViewMode DebugView = Basalt::DebugViewMode::Lit;
			RpcErrorObject Error;
			bool Failed = false;
		};

		CaptureView ReadCaptureView(const Json::Document& params, uint32_t defaultWidth, uint32_t defaultHeight)
		{
			CaptureView view;
			view.Width =
				params.contains("Width") ? static_cast<uint32_t>(Json::ToUInt32(params.at("Width"), "Width").GetValue()) : defaultWidth;
			view.Height =
				params.contains("Height") ? static_cast<uint32_t>(Json::ToUInt32(params.at("Height"), "Height").GetValue()) : defaultHeight;
			if (params.contains("DebugView"))
			{
				const std::optional<Basalt::DebugViewMode> mode = ParseDebugView(params.at("DebugView").get<std::string>());
				if (!mode.has_value())
				{
					view.Failed = true;
					view.Error = MakeRpcError(RpcErrorCode::ValidationFailed, "DebugView must be one of section 6.17's debug views");
					return view;
				}
				view.DebugView = *mode;
			}
			return view;
		}

		// Section 11.4.12's `Camera`, as the three commands that take one share it: the
		// name the answer and the default path use, and the view the panel builds.
		//
		// `Mode` stays `CaptureCamera::Panel` for the editor camera, because the panel's
		// own choice -- the editor camera in Edit and with Simulate on, the scene's
		// primary camera otherwise -- is what "Editor" means to the person looking at
		// the panel. `Game` needs no entity either: `BuildRenderScene` has already put
		// the primary camera in the frame, so there is nothing to override.
		struct CameraChoice
		{
			std::string Name = "Editor";
			CaptureCamera Mode = CaptureCamera::Panel;
			Basalt::Entity Entity;
			RpcErrorObject Error;
			bool Failed = false;
		};

		CameraChoice ChooseCamera(EditorContext& context, const Json::Document& params)
		{
			CameraChoice choice;
			choice.Name = ViewportCameraMode(context);
			if (!params.contains("Camera"))
			{
				// Section 11.4.12's default: the game camera while playing, the
				// editor's own otherwise.
				if (context.IsPlaying() && !context.GetPlayOptions().Simulate)
				{
					choice.Name = "Game";
				}
				return choice;
			}

			const Json::Document& camera = params.at("Camera");
			// Section 11.3.2: an entity may be named by its UUID, which is a string
			// like the two names below, so the names are tried first and the UUID is
			// what a string that is neither turns out to be.
			const bool isName = camera.is_string() && (camera.get<std::string>() == "Editor" || camera.get<std::string>() == "Game");
			if (isName)
			{
				choice.Name = camera.get<std::string>();
				if (choice.Name == "Editor")
				{
					choice.Mode = CaptureCamera::Editor;
				}
				else if (choice.Name == "Game")
				{
					Scene* scene = context.GetActiveScene();
					if (scene != nullptr && !PrimaryCameraEntity(*scene).IsValid())
					{
						choice.Failed = true;
						choice.Error = MakeRpcError(RpcErrorCode::NotFound, "the scene has no primary camera");
						return choice;
					}
				}
				else
				{
					choice.Failed = true;
					choice.Error = MakeRpcError(RpcErrorCode::ValidationFailed, "Camera must be \"Editor\", \"Game\" or an entity");
				}
				return choice;
			}

			Scene* scene = context.GetActiveScene();
			if (scene == nullptr)
			{
				choice.Failed = true;
				choice.Error = MakeRpcError(RpcErrorCode::InvalidState, "there is no scene to capture");
				return choice;
			}
			// A UUID is an entity like { ID } is; anything else the schema let
			// through is neither a name nor an entity, and the caller gets to know.
			const EntityRefResult resolved = ResolveEntityRef(*scene, camera);
			if (!resolved.Ok())
			{
				choice.Failed = true;
				choice.Error = resolved.Error;
				return choice;
			}
			choice.Mode = CaptureCamera::Entity;
			choice.Entity = resolved.Resolved;
			choice.Name = "Entity";
			return choice;
		}

		// Writes one picture of a frame, at the size the pixels are. Every command that
		// produces files goes through here, so a sequence and a screenshot fail and
		// succeed the same way.
		bool WritePng(
			const std::filesystem::path& path, const std::vector<uint8_t>& pixels, uint32_t width, uint32_t height, RpcErrorObject& error)
		{
			const std::filesystem::path parent = path.parent_path();
			std::error_code code;
			std::filesystem::create_directories(parent, code);

			const bool written = stbi_write_png(FileSystem::ToUtf8(path).c_str(), static_cast<int>(width), static_cast<int>(height), 4,
				pixels.data(), static_cast<int>(width * 4));
			if (!written)
			{
				error = MakeRpcError(RpcErrorCode::IoError, "the PNG could not be written to '" + FileSystem::ToUtf8(path) + "'");
				return false;
			}
			return true;
		}

		RpcHandlerResult Screenshot(EditorLayer& layer, const Json::Document& params)
		{
			EditorContext& context = layer.GetContext();
			ViewportPanel* viewport = layer.GetViewportPanel();
			if (viewport == nullptr)
			{
				return RpcHandlerResult::FailedWith(MakeRpcError(RpcErrorCode::InvalidState, "the viewport panel has not been created"));
			}

			const CaptureView view = ReadCaptureView(params, DefaultCaptureWidth, DefaultCaptureHeight);
			if (view.Failed) return RpcHandlerResult::FailedWith(view.Error);
			const CameraChoice choice = ChooseCamera(context, params);
			if (choice.Failed) return RpcHandlerResult::FailedWith(choice.Error);

			ViewportCaptureSpecification capture;
			capture.Width = view.Width;
			capture.Height = view.Height;
			capture.DebugView = view.DebugView;
			capture.Camera = choice.Mode;
			capture.CameraEntity = choice.Entity;
			capture.Overlays = params.contains("Overlays") && params.at("Overlays").get<bool>();

			std::optional<std::vector<uint8_t>> pixels = viewport->Capture(context, capture);
			if (!pixels.has_value())
			{
				return RpcHandlerResult::FailedWith(
					MakeRpcError(RpcErrorCode::InvalidState, "the viewport cannot render a frame: there is no device, project or scene"));
			}

			// Section 11.4.12: an absolute path, or one relative to the project.
			std::filesystem::path path = params.contains("Path") ? std::filesystem::path(params.at("Path").get<std::string>())
																 : DefaultScreenshotPath(context, choice.Name);
			if (!path.is_absolute())
			{
				const Project* project = context.GetActiveProject();
				if (project == nullptr)
				{
					return RpcHandlerResult::FailedWith(MakeRpcError(RpcErrorCode::InvalidState, "there is no project to write to"));
				}
				path = project->GetDirectory() / path;
			}
			// Section 11.4.12: the file is a PNG whatever it is called, and a caller that
			// asked for .jpg gets a PNG under that name, which is a trap rather than a
			// feature.
			if (path.extension() != ".png")
			{
				return RpcHandlerResult::FailedWith(MakeRpcError(RpcErrorCode::ValidationFailed, "Path must end in .png"));
			}

			const uint32_t width = capture.Width;
			const uint32_t height = capture.Height;
			RpcErrorObject writeError;
			if (!WritePng(path, *pixels, width, height, writeError))
			{
				return RpcHandlerResult::FailedWith(writeError);
			}

			if (path.has_parent_path() && path.parent_path().filename() == ".basalt")
			{
				PruneScreenshotFolder(path.parent_path() / "screenshots", MaxScreenshots);
			}

			Json::Document result = Json::Document::object();
			result["PngPath"] = FileSystem::ToUtf8(path);
			result["Width"] = width;
			result["Height"] = height;
			result["Frame"] = static_cast<std::int64_t>(layer.GetFrameCount());
			std::error_code sizeCode;
			const std::uintmax_t writtenBytes = std::filesystem::file_size(path, sizeCode);
			result["Bytes"] = sizeCode ? 0 : static_cast<std::int64_t>(writtenBytes);
			if (params.contains("ReturnBase64") && params.at("ReturnBase64").get<bool>())
			{
				result["PngBase64"] = ToBase64(*pixels);
			}
			return RpcHandlerResult::Ok(std::move(result));
		}

		// Section 11.4.12's `viewport.pick`: one frame rendered at the size the caller
		// names, and the entity under one pixel of it. `X` and `Y` are in logical pixels
		// (§11.3.1), so both are converted with the editor's content scale and the frame
		// is rendered in physical ones.
		RpcHandlerResult Pick(EditorLayer& layer, const Json::Document& params)
		{
			EditorContext& context = layer.GetContext();
			ViewportPanel* viewport = layer.GetViewportPanel();
			if (viewport == nullptr)
			{
				return RpcHandlerResult::FailedWith(MakeRpcError(RpcErrorCode::InvalidState, "the viewport panel has not been created"));
			}

			const CaptureView view = ReadCaptureView(params, DefaultCaptureWidth, DefaultCaptureHeight);
			if (view.Failed) return RpcHandlerResult::FailedWith(view.Error);
			const CameraChoice choice = ChooseCamera(context, params);
			if (choice.Failed) return RpcHandlerResult::FailedWith(choice.Error);

			// The schema bounds `X` against 0..8192 and `Width` against 16..8192, which
			// is not the same as one inside the other, so the pair is checked here where
			// both are known.
			const double x = Json::ToFloat(params.at("X"), "X").GetValue();
			const double y = Json::ToFloat(params.at("Y"), "Y").GetValue();
			if (x < 0.0 || y < 0.0 || x >= static_cast<double>(view.Width) || y >= static_cast<double>(view.Height))
			{
				return RpcHandlerResult::FailedWith(
					MakeRpcError(RpcErrorCode::ValidationFailed, "X and Y must lie inside the view of Width x Height"));
			}

			const double scale = context.GetContentScale();
			const uint32_t width = ScaleExtent(view.Width, scale);
			const uint32_t height = ScaleExtent(view.Height, scale);

			ViewportPickSpecification pick;
			pick.Width = width;
			pick.Height = height;
			pick.X = ScaleOrigin(x, scale, width);
			pick.Y = ScaleOrigin(y, scale, height);
			pick.Camera = choice.Mode;
			pick.CameraEntity = choice.Entity;

			const std::optional<Basalt::UUID> entity = viewport->Pick(context, pick);
			if (!entity.has_value())
			{
				return RpcHandlerResult::FailedWith(
					MakeRpcError(RpcErrorCode::InvalidState, "the viewport cannot render a frame: there is no device, project or scene"));
			}

			Json::Document result = Json::Document::object();
			// Section 11.4.12: `PickImmediate` answers the null UUID for empty space,
			// which the wire reports as null rather than as an id nobody owns.
			result["Entity"] = *entity == Basalt::UUID{} ? Json::Document() : Json::FromUUID(*entity);
			return RpcHandlerResult::Ok(std::move(result));
		}

		// Where a sequence has got to. The pictures are taken between queued batches, so
		// that each one is of the frame the section names: `StepPlay` queues frames and
		// the editor runs one per frame, and a capture never advances the simulation.
		enum class SequenceStage
		{
			// Queue the next batch and wait for it.
			Queue,
			// The batch ran and its frame is a picture.
			Capture,
			// Every frame the call owes has run and every picture is taken.
			Done,
		};

		// Section 11.4.12's `viewport.captureSequence`: a session is advanced a batch of
		// `Every` frames at a time and a picture is taken after each batch, which is what
		// flag F asks a client to be prepared for.
		RpcHandlerResult CaptureSequence(EditorLayer& layer, const Json::Document& params)
		{
			EditorContext& context = layer.GetContext();
			ViewportPanel* viewport = layer.GetViewportPanel();
			if (viewport == nullptr)
			{
				return RpcHandlerResult::FailedWith(MakeRpcError(RpcErrorCode::InvalidState, "the viewport panel has not been created"));
			}
			if (!context.IsPlaying())
			{
				return RpcHandlerResult::FailedWith(MakeRpcError(RpcErrorCode::InvalidState, "a sequence needs a play session"));
			}

			const uint64_t frames = static_cast<uint64_t>(params.at("Frames").get<int64_t>());
			const uint64_t every = params.contains("Every") ? static_cast<uint64_t>(params.at("Every").get<int64_t>()) : 1u;
			// Section 11.4.12 bounds the number of pictures rather than the ratio, and a
			// schema cannot say `Frames / Every <= 120`, so it is said here. A call whose
			// `Every` is longer than `Frames` would answer with no picture at all, which
			// is a caller's mistake rather than an answer.
			if (frames < every || frames / every > MaxSequenceShots)
			{
				return RpcHandlerResult::FailedWith(
					MakeRpcError(RpcErrorCode::ValidationFailed, "Frames / Every must be between 1 and 120"));
			}

			const CaptureView view = ReadCaptureView(params, DefaultSequenceWidth, DefaultSequenceHeight);
			if (view.Failed) return RpcHandlerResult::FailedWith(view.Error);
			const CameraChoice choice = ChooseCamera(context, params);
			if (choice.Failed) return RpcHandlerResult::FailedWith(choice.Error);

			struct Sequence
			{
				ViewportCaptureSpecification Specification;
				std::filesystem::path Directory;
				std::string Stamp;
				uint64_t Remaining = 0;
				uint64_t Every = 1;
				uint64_t Shots = 0;
				uint64_t Taken = 0;
				int64_t Waited = 0;
				SequenceStage Stage = SequenceStage::Queue;
				std::vector<std::string> Paths;
			};
			const auto sequence = std::make_shared<Sequence>();
			sequence->Specification.Width = view.Width;
			sequence->Specification.Height = view.Height;
			sequence->Specification.DebugView = view.DebugView;
			sequence->Specification.Camera = choice.Mode;
			sequence->Specification.CameraEntity = choice.Entity;
			// The stamp is taken once, so the pictures of one sequence are neighbours in
			// the folder and beside the screenshots, which is what the prune reads.
			sequence->Directory = ScreenshotDirectory(context);
			sequence->Stamp = ScreenshotStamp();
			sequence->Remaining = frames;
			sequence->Every = every;
			sequence->Shots = frames / every;

			return RpcHandlerResult::Deferred(
				[&layer, viewport, sequence](EditorContext& waiting) -> ContinuationAnswer
				{
					// A session that was stopped while the sequence was running cannot
					// give the frames it was asked for (10-Editor.md section 10.5.1).
					if (!waiting.IsPlaying())
					{
						return ContinuationAnswer::FailedAnswer(
							MakeRpcError(RpcErrorCode::InvalidState, "the play session stopped during the sequence"));
					}

					if (waiting.GetPendingStepFrames() != 0)
					{
						if (++sequence->Waited > MaxWaitFrames)
						{
							return ContinuationAnswer::FailedAnswer(RpcTimeout("the sequence did not run"));
						}
						return ContinuationAnswer::PendingAnswer();
					}
					sequence->Waited = 0;

					if (sequence->Stage == SequenceStage::Capture)
					{
						sequence->Stage = SequenceStage::Queue;
						const std::optional<std::vector<uint8_t>> pixels = viewport->Capture(waiting, sequence->Specification);
						if (!pixels.has_value())
						{
							return ContinuationAnswer::FailedAnswer(MakeRpcError(
								RpcErrorCode::InvalidState, "the viewport cannot render a frame: there is no device or scene"));
						}

						const uint32_t index = static_cast<uint32_t>(sequence->Taken);
						char name[64] = { 0 };
						std::snprintf(name, sizeof(name), "%s-seq-%03u.png", sequence->Stamp.c_str(), index);
						const std::filesystem::path path = sequence->Directory / name;
						RpcErrorObject error;
						if (!WritePng(path, *pixels, sequence->Specification.Width, sequence->Specification.Height, error))
						{
							return ContinuationAnswer::FailedAnswer(error);
						}
						sequence->Paths.emplace_back(FileSystem::ToUtf8(path));
						++sequence->Taken;

						// A batch that is shorter than `Every` is the remainder of
						// `Frames`: it is run, but nothing is taken after it, because
						// the pictures are of frames `k * Every`.
						sequence->Stage = sequence->Remaining > 0 ? SequenceStage::Queue : SequenceStage::Done;
					}

					if (sequence->Stage == SequenceStage::Done)
					{
						PruneScreenshotFolder(sequence->Directory, MaxScreenshots);

						Json::Document pictures = Json::Document::array();
						for (const std::string& path : sequence->Paths)
						{
							pictures.push_back(Json::Document(path));
						}
						Json::Document result = Json::Document::object();
						result["PngPaths"] = std::move(pictures);
						result["Frame"] = static_cast<std::int64_t>(layer.GetFrameCount());
						return ContinuationAnswer::ValueAnswer(std::move(result));
					}

					const uint64_t batch = std::min(sequence->Every, sequence->Remaining);
					sequence->Remaining -= batch;
					const Result<void> queued = layer.StepPlay(static_cast<uint32_t>(batch));
					if (queued.IsError())
					{
						return ContinuationAnswer::FailedAnswer(RpcInvalidState("play",
							queued.GetError().Message.empty() ? std::string("the frames could not be queued") : queued.GetError().Message));
					}
					sequence->Stage = batch == sequence->Every ? SequenceStage::Capture : SequenceStage::Done;
					return ContinuationAnswer::PendingAnswer();
				});
		}

		// Section 11.4.12's `viewport.captureRenderDoc`.
		//
		// NOTE (implementation, M10.6): the in-app API is loaded only when the editor was
		// started with `--renderdoc`, and this build has no loader for it, so the
		// documented precondition is the only answer this command can give -- the same
		// answer it gives with `--renderdoc`, which the NOTE in section 11.4.12 records.
		// The reason rides in `data.Reason` so a client can tell it from a busy editor,
		// and the F12 shortcut of 10-Editor.md section 10.3.12 calls this command and
		// shows what it says.
		RpcHandlerResult CaptureRenderDoc(EditorLayer& layer)
		{
			(void)layer;
			RpcErrorObject error = MakeRpcError(RpcErrorCode::InvalidState, "RenderDoc is not loaded (start the editor with --renderdoc)");
			error.Data["Reason"] = "RenderDocNotLoaded";
			return RpcHandlerResult::FailedWith(std::move(error));
		}

		RpcHandlerResult SetDebugView(EditorLayer& layer, const Json::Document& params)
		{
			ViewportPanel* viewport = layer.GetViewportPanel();
			if (viewport == nullptr)
			{
				return RpcHandlerResult::FailedWith(MakeRpcError(RpcErrorCode::InvalidState, "the viewport panel has not been created"));
			}

			const std::string mode = params.at("View").get<std::string>();
			const std::optional<Basalt::DebugViewMode> view = ParseDebugView(mode);
			if (!view.has_value())
			{
				return RpcHandlerResult::FailedWith(
					MakeRpcError(RpcErrorCode::ValidationFailed, "View must be one of section 6.17's debug views"));
			}

			// Section 11.4.12 answers with the view the panel was showing, so a client
			// can put it back without a second call.
			const Basalt::DebugViewMode previous = viewport->GetDebugView();
			viewport->SetDebugView(*view);
			Json::Document result = Json::Document::object();
			result["Previous"] = std::string(DebugViewName(previous));
			return RpcHandlerResult::Ok(std::move(result));
		}
	} // namespace

	void RegisterViewportCommands(CommandRegistry& registry, EditorLayer& layer)
	{
		RpcCommandInfo info;

		info.Method = "viewport.getCamera";
		info.Description = "The camera the viewport is looking through.";
		info.Flags = static_cast<RpcCommandFlags>(static_cast<uint32_t>(RpcCommandFlag::RequiresProject));
		info.ParamsSchema = ParamsSchemaBuilder().Build();
		info.Example = Json::Document::object();
		Json::Document cameraSchema = Json::Document::object();
		cameraSchema["properties"] = Json::Document::object();
		cameraSchema["properties"]["Mode"] = Schema::Enum({ "Editor", "Primary" });
		cameraSchema["properties"]["Position"] = Schema::Vector(3);
		cameraSchema["properties"]["Rotation"] = Schema::Vector(3);
		cameraSchema["properties"]["FocalDistance"] = Schema::Number(0.0, 1e6);
		cameraSchema["properties"]["Target"] = Schema::Vector(3);
		cameraSchema["properties"]["FieldOfView"] = Schema::Number(1.0, 179.0);
		cameraSchema["properties"]["DebugView"] = Schema::String();
		info.ResultSchema = cameraSchema;
		registry.Register(info, [&layer](EditorContext&, const Json::Document& params) { return GetCamera(layer, params); });

		info = RpcCommandInfo{};
		info.Method = "viewport.setCamera";
		info.Description = "Places the editor camera.";
		info.Flags = static_cast<RpcCommandFlags>(
			static_cast<uint32_t>(RpcCommandFlag::Mutating) | static_cast<uint32_t>(RpcCommandFlag::RequiresProject));
		info.ParamsSchema = ParamsSchemaBuilder()
								.Add("Position", Schema::Vector(3))
								.Number("Pitch", -89.0, 89.0)
								.Number("Yaw", -360.0, 360.0)
								.Number("FocalDistance", 0.05, 100000.0)
								.Add("Target", Schema::Vector(3))
								.Build();
		info.Example = Json::Document::object();
		Json::Document setSchema = Json::Document::object();
		setSchema["properties"] = Json::Document::object();
		setSchema["properties"]["Position"] = Schema::Vector(3);
		setSchema["properties"]["FocalDistance"] = Schema::Number(0.0, 1e6);
		info.ResultSchema = setSchema;
		registry.Register(info, [&layer](EditorContext&, const Json::Document& params) { return SetCamera(layer, params); });

		info = RpcCommandInfo{};
		info.Method = "viewport.focus";
		info.Description = "Frames an entity in the viewport.";
		info.Flags = static_cast<RpcCommandFlags>(static_cast<uint32_t>(RpcCommandFlag::Mutating) |
			static_cast<uint32_t>(RpcCommandFlag::RequiresProject) | static_cast<uint32_t>(RpcCommandFlag::Undoable));
		info.ParamsSchema = ParamsSchemaBuilder().Entity("Entity", true).Number("Padding", 0.0, 1000.0).Build();
		info.Example = Json::Document::object();
		Json::Document focusSchema = Json::Document::object();
		focusSchema["properties"] = Json::Document::object();
		focusSchema["properties"]["Target"] = Schema::Vector(3);
		focusSchema["properties"]["FocalDistance"] = Schema::Number(0.0, 1e6);
		info.ResultSchema = focusSchema;
		registry.Register(info, [&layer](EditorContext&, const Json::Document& params) { return Focus(layer, params); });

		info = RpcCommandInfo{};
		info.Method = "viewport.screenshot";
		info.Description = "A PNG of the viewport at a size that is asked for, from a camera that is named.";
		info.Flags = static_cast<RpcCommandFlags>(static_cast<uint32_t>(RpcCommandFlag::RequiresProject));
		info.ParamsSchema = ParamsSchemaBuilder()
								.Add("Camera", Schema::AnyOf({ Schema::Enum({ "Editor", "Game" }), Schema::EntityRef() }))
								.Integer("Width", 16, 8192)
								.Integer("Height", 16, 8192)
								.Add("Path", Schema::String())
								.Add("Overlays", Schema::Boolean())
								.Enum("DebugView", DebugViewNames())
								.Add("ReturnBase64", Schema::Boolean())
								.Build();
		info.Example = Json::Document::object();
		info.Example["Width"] = 1280;
		info.Example["Height"] = 720;
		info.Example["Camera"] = "Editor";
		Json::Document shotSchema = Json::Document::object();
		shotSchema["properties"] = Json::Document::object();
		shotSchema["properties"]["Path"] = Schema::String();
		shotSchema["properties"]["Width"] = Schema::Integer(0, 8192);
		shotSchema["properties"]["Height"] = Schema::Integer(0, 8192);
		shotSchema["properties"]["Bytes"] = Schema::Integer(0, 100000000);
		shotSchema["properties"]["PngBase64"] = Schema::String();
		info.ResultSchema = shotSchema;
		registry.Register(info, [&layer](EditorContext&, const Json::Document& params) { return Screenshot(layer, params); });

		info = RpcCommandInfo{};
		info.Method = "viewport.pick";
		info.Description = "The entity under a pixel of a view of the size that is asked for.";
		info.Flags = static_cast<RpcCommandFlags>(
			static_cast<uint32_t>(RpcCommandFlag::RequiresProject) | static_cast<uint32_t>(RpcCommandFlag::FrameSpanning));
		info.ParamsSchema = ParamsSchemaBuilder()
								.Add("Camera", Schema::AnyOf({ Schema::Enum({ "Editor", "Game" }), Schema::EntityRef() }))
								.Number("X", 0.0, 8192.0, true)
								.Number("Y", 0.0, 8192.0, true)
								.Integer("Width", 16, 8192)
								.Integer("Height", 16, 8192)
								.Enum("DebugView", DebugViewNames())
								.Build();
		info.Example = Json::Document::object();
		info.Example["X"] = 640.0;
		info.Example["Y"] = 360.0;
		Json::Document pickSchema = Json::Document::object();
		pickSchema["properties"] = Json::Document::object();
		pickSchema["properties"]["Entity"] = Schema::FreeFormObject();
		info.ResultSchema = pickSchema;
		registry.Register(info, [&layer](EditorContext&, const Json::Document& params) { return Pick(layer, params); });

		info = RpcCommandInfo{};
		info.Method = "viewport.captureSequence";
		info.Description = "Advances a play session and captures a PNG every Nth frame.";
		info.Flags = static_cast<RpcCommandFlags>(static_cast<uint32_t>(RpcCommandFlag::Mutating) |
			static_cast<uint32_t>(RpcCommandFlag::RequiresProject) | static_cast<uint32_t>(RpcCommandFlag::RequiresPlay) |
			static_cast<uint32_t>(RpcCommandFlag::FrameSpanning));
		info.ParamsSchema = ParamsSchemaBuilder()
								.Add("Camera", Schema::AnyOf({ Schema::Enum({ "Editor", "Game" }), Schema::EntityRef() }))
								.Integer("Frames", 1, 6000, true)
								.Integer("Every", 1, 600)
								.Integer("Width", 16, 8192)
								.Integer("Height", 16, 8192)
								.Enum("DebugView", DebugViewNames())
								.Build();
		info.Example = Json::Document::object();
		info.Example["Frames"] = 60;
		info.Example["Every"] = 20;
		Json::Document sequenceSchema = Json::Document::object();
		sequenceSchema["properties"] = Json::Document::object();
		sequenceSchema["properties"]["PngPaths"] = Schema::List(Schema::String());
		sequenceSchema["properties"]["Frame"] = Schema::Integer(0, 100000000);
		info.ResultSchema = sequenceSchema;
		registry.Register(info, [&layer](EditorContext&, const Json::Document& params) { return CaptureSequence(layer, params); });

		info = RpcCommandInfo{};
		info.Method = "viewport.captureRenderDoc";
		info.Description = "One full engine frame as a RenderDoc capture, for GPU debugging.";
		// Section 11.4.12's flags: it works in Edit and in play mode, windowed or
		// headless, and spans the frame it captures.
		info.Flags = static_cast<RpcCommandFlags>(static_cast<uint32_t>(RpcCommandFlag::FrameSpanning));
		info.ParamsSchema = ParamsSchemaBuilder().Build();
		info.Example = Json::Document::object();
		Json::Document captureSchema = Json::Document::object();
		captureSchema["properties"] = Json::Document::object();
		captureSchema["properties"]["CapturePath"] = Schema::String();
		captureSchema["properties"]["Frame"] = Schema::Integer(0, 100000000);
		info.ResultSchema = captureSchema;
		registry.Register(info, [&layer](EditorContext&, const Json::Document&) { return CaptureRenderDoc(layer); });

		info = RpcCommandInfo{};
		info.Method = "viewport.setDebugView";
		info.Description = "Chooses the viewport's debug view (section 6.17).";
		info.Flags = static_cast<RpcCommandFlags>(
			static_cast<uint32_t>(RpcCommandFlag::Mutating) | static_cast<uint32_t>(RpcCommandFlag::RequiresProject));
		info.ParamsSchema = ParamsSchemaBuilder().Enum("View", DebugViewNames(), true).Build();
		info.Example = Json::Document::object();
		info.Example["View"] = "Overdraw";
		Json::Document debugSchema = Json::Document::object();
		debugSchema["properties"] = Json::Document::object();
		debugSchema["properties"]["Previous"] = Schema::String();
		info.ResultSchema = debugSchema;
		registry.Register(info, [&layer](EditorContext&, const Json::Document& params) { return SetDebugView(layer, params); });
	}
} // namespace Basalt::Editor
