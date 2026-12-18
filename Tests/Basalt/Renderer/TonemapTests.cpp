// "Tonemap: reference values" is 13-Testing.md section 13.3.2's tonemap row: the
// four tonemappers of 06-Renderer.md section 6.10.4, applied to the inputs
// {0, 0.18, 1, 10}, each output matching the CPU reference within 1/255.
//
// The reference below is the section's arithmetic written out again in double
// precision, matrices included. It is not a copy of the shader's source -- a test
// that mirrored the shader would only prove the shader is self-consistent -- so
// the two implementations agree because the specification says they must.
//
// The inputs come from the scene rather than from a texture upload, because the
// tonemap reads SceneColor and nothing else feeds it: the scene is one black-lit
// emissive plane at 0.18 and a smaller one at 1.0 over a black clear colour, with
// no light in the scene at all, so SceneColor holds exactly those values and the
// frame's HDR range is the emissive times the exposure. Exposure 1 gives the
// section's 0, 0.18 and 1; exposure 10 gives 0, 1.8 and 10. Both are asserted on:
// a frame that never reached an input would pass by never comparing it.
//
// What is compared is the presented image (SceneRenderer::GetOutput), not
// SceneColor: the tonemapper lives in the pass between the two, so a capture of
// SceneColor would be the same image four times over.

#include "Basalt/Asset/BuiltinAssets.h"
#include "Basalt/Asset/BuiltinMeshes.h"
#include "Basalt/Asset/Material.h"
#include "Basalt/Asset/RuntimeAssetManager.h"
#include "Basalt/Core/Base.h"
#include "Basalt/FileSystem/VirtualFileSystem.h"
#include "Basalt/Renderer/GraphicsDevice.h"
#include "Basalt/Renderer/MeshGpu.h"
#include "Basalt/Renderer/RenderScene.h"
#include "Basalt/Renderer/Renderer.h"
#include "Basalt/Renderer/SceneRenderer.h"
#include "Basalt/Scene/Components.h"
#include "Basalt/Scene/Scene.h"
#include "Basalt/Scene/TransformSystem.h"
#include "Common/GpuTestContext.h"

#include <doctest.h>
#include <glm/glm.hpp>
#include <glm/gtx/quaternion.hpp>
#include <nvrhi/nvrhi.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <format>
#include <string>

namespace
{
	using namespace Basalt;

	using Basalt::Testing::GpuTestContext;
	using Basalt::Testing::Image;

	constexpr AssetHandle PlaneHandle(1);
	constexpr AssetHandle GreyMaterialHandle(2);
	constexpr AssetHandle BrightMaterialHandle(3);

	bool MountEngineDirectory(VirtualFileSystem& fileSystem)
	{
		const std::filesystem::path exeDir = std::filesystem::path(BS_TEST_EXECUTABLE).parent_path();
		return fileSystem.MountDirectory("engine", exeDir, false).IsOk();
	}

	class TestAssetManager final : public RuntimeAssetManager
	{
	public:
		using RuntimeAssetManager::RuntimeAssetManager;

		template<typename T>
		AssetHandle Register(const Ref<T>& asset, AssetType type, const std::string& path, AssetHandle handle)
		{
			AssetMetadata metadata;
			metadata.Handle = handle;
			metadata.Type = type;
			metadata.Path = path;
			RegisterAsset(asset, metadata);
			return handle;
		}
	};

	// One cube mesh stretched into a plane, and two materials that emit grey and
	// reflect nothing: a base colour of black means no light can reach the surface
	// either, so a pixel of a plane is its emissive and nothing else.
	void BuildFixture(TestAssetManager& assets, GpuTestContext& context)
	{
		BuiltinAssets::Register(assets, &context.GetGraphicsDevice());

		const BuiltinMeshData cube = BuiltinMeshes::BuildCube();
		const Ref<Mesh> cubeMesh = CreateRef<Mesh>();
		cubeMesh->SetData(cube.Positions, cube.Attributes, cube.Indices, cube.Submeshes, {});
		REQUIRE(MeshGpu::Upload(context.GetGraphicsDevice(), *cubeMesh).IsOk());
		assets.Register(cubeMesh, AssetType::Mesh, "Meshes/Cube", PlaneHandle);

		const auto buildMaterial = [&](float emissive, const std::string& path, AssetHandle handle)
		{
			const Ref<Material> material = CreateRef<Material>();
			MaterialParameters parameters;
			parameters.BaseColor = glm::vec4(0.0f, 0.0f, 0.0f, 1.0f);
			parameters.Metallic = 0.0f;
			parameters.Roughness = 1.0f;
			parameters.Emissive = glm::vec3(emissive);
			material->SetParameters(parameters);
			assets.Register(material, AssetType::Material, path, handle);
		};
		buildMaterial(0.18f, "Materials/TonemapGrey", GreyMaterialHandle);
		buildMaterial(1.0f, "Materials/TonemapBright", BrightMaterialHandle);
	}

	void AddCamera(Scene& scene, const glm::vec3& position)
	{
		Entity camera = scene.CreateEntity("Camera");
		CameraComponent& component = camera.AddComponent<CameraComponent>();
		component.FieldOfView = 50.0f;
		// Black: the background is the tonemapper's zero input, and any other clear
		// colour would be divided by the exposure before it got there.
		component.ClearColor = glm::vec4(0.0f, 0.0f, 0.0f, 1.0f);

		const glm::vec3 worldUp{ 0.0f, 1.0f, 0.0f };
		const glm::vec3 away = glm::vec3(0.0f, 0.0f, 1.0f);
		const glm::vec3 right = glm::normalize(glm::cross(worldUp, away));
		const glm::vec3 up = glm::cross(away, right);

		TransformComponent& transform = camera.GetOrAddComponent<TransformComponent>();
		transform.Translation = position;
		glm::mat4 rotation{ 1.0f };
		rotation[0] = glm::vec4(right, 0.0f);
		rotation[1] = glm::vec4(up, 0.0f);
		rotation[2] = glm::vec4(away, 0.0f);
		transform.Rotation = glm::quat_cast(rotation);
		scene.NotifyTransformChanged(camera);
	}

	// ---------------------------------------------------------------------------
	// The CPU reference of section 6.10.4, in double precision.
	// ---------------------------------------------------------------------------

	glm::dvec3 MultiplyRows(const double rows[3][3], const glm::dvec3& value)
	{
		return glm::dvec3(rows[0][0] * value.x + rows[0][1] * value.y + rows[0][2] * value.z,
			rows[1][0] * value.x + rows[1][1] * value.y + rows[1][2] * value.z,
			rows[2][0] * value.x + rows[2][1] * value.y + rows[2][2] * value.z);
	}

	double Clamp01(double value)
	{
		return value < 0.0 ? 0.0 : (value > 1.0 ? 1.0 : value);
	}

	// The inverse of the above. GpuTestContext::CaptureScene encodes SceneColor's
	// linear half floats with the same OETF, so the test decodes them again to get
	// the tonemap's input back; 8 bits of sRGB is a finer measure near black than
	// 8 bits of linear, which is what a frame of 0.18 grey needs.
	double SrgbToLinearReference(double value)
	{
		const double clamped = Clamp01(value);
		return clamped <= 0.04045 ? clamped / 12.92 : std::pow((clamped + 0.055) / 1.055, 2.4);
	}

	double LinearToSrgbReference(double value)
	{
		const double clamped = Clamp01(value);
		// The exact OETF of section 6.10.5, with the section's own 0.0031308 cut.
		return clamped <= 0.0031308 ? 12.92 * clamped : 1.055 * std::pow(clamped, 1.0 / 2.4) - 0.055;
	}

	glm::dvec3 TonemapAcesReference(const glm::dvec3& color)
	{
		constexpr double Input[3][3] = {
			{ 0.59719, 0.35458, 0.04823 },
			{ 0.07600, 0.90834, 0.01566 },
			{ 0.02840, 0.13383, 0.83777 },
		};
		constexpr double Output[3][3] = {
			{ 1.60475,  -0.53108, -0.07367 },
			{ -0.10208, 1.10813,  -0.00605 },
			{ -0.00327, -0.07276, 1.07602  },
		};
		const auto fit = [](double v) { return (v * (v + 0.0245786) - 0.000090537) / (v * (0.983729 * v + 0.4329510) + 0.238081); };
		const glm::dvec3 mapped = MultiplyRows(Input, color);
		const glm::dvec3 fitted{ fit(mapped.x), fit(mapped.y), fit(mapped.z) };
		const glm::dvec3 result = MultiplyRows(Output, fitted);
		return glm::dvec3(Clamp01(result.x), Clamp01(result.y), Clamp01(result.z));
	}

	glm::dvec3 TonemapAgxReference(const glm::dvec3& color)
	{
		// Section 6.10.4 gives the AgX matrices as columns, which is what this array
		// is: rows of a column-major matrix.
		constexpr double Inset[3][3] = {
			{ 0.842479062253094,  0.0784335999999992, 0.0792237451477643 },
			{ 0.0423282422610123, 0.878468636469772,  0.0791661274605434 },
			{ 0.0423756549057051, 0.0784336,          0.879142973793104  },
		};
		constexpr double Outset[3][3] = {
			{ 1.19687900512017,    -0.0980208811401368, -0.0990297440797205 },
			{ -0.0528968517574562, 1.15190312990417,    -0.0989611768448433 },
			{ -0.0529716355144438, -0.0980434501171241, 1.15107367264116    },
		};
		const auto logEncode = [](double channel)
		{
			// The range the section gives, written into the lambda because a constexpr
			// of the enclosing scope is not captured by a capture-less one.
			constexpr double MinEv = -12.47393;
			constexpr double MaxEv = 4.026069;
			const double clamped = std::clamp(std::log2(std::max(channel, 1e-10)), MinEv, MaxEv);
			return (clamped - MinEv) / (MaxEv - MinEv);
		};
		const auto sigmoid = [](double v)
		{
			const double x2 = v * v;
			const double x4 = x2 * x2;
			return 15.5 * x4 * x2 - 40.14 * x4 * v + 31.96 * x4 - 6.868 * x2 * v + 0.4298 * x2 + 0.1191 * v - 0.00232;
		};
		const glm::dvec3 encoded = MultiplyRows(Inset, color);
		const glm::dvec3 compressed{ sigmoid(logEncode(encoded.x)), sigmoid(logEncode(encoded.y)), sigmoid(logEncode(encoded.z)) };
		const glm::dvec3 display = MultiplyRows(Outset, compressed);
		return glm::dvec3(Clamp01(std::pow(std::max(display.x, 0.0), 2.2)), Clamp01(std::pow(std::max(display.y, 0.0), 2.2)),
			Clamp01(std::pow(std::max(display.z, 0.0), 2.2)));
	}

	glm::dvec3 TonemapKhronosNeutralReference(const glm::dvec3& color)
	{
		constexpr double StartCompression = 0.8 - 0.04;
		constexpr double Desaturation = 0.15;
		const double x = std::min({ color.x, color.y, color.z });
		const double offset = x < 0.08 ? x - 6.25 * x * x : 0.04;
		const glm::dvec3 shifted = color - offset;
		const double peak = std::max({ shifted.x, shifted.y, shifted.z });
		if (peak < StartCompression)
		{
			return shifted;
		}
		const double d = 1.0 - StartCompression;
		const double newPeak = 1.0 - d * d / (peak + d - StartCompression);
		const glm::dvec3 compressed = shifted * (newPeak / peak);
		const double g = 1.0 - 1.0 / (Desaturation * (peak - newPeak) + 1.0);
		return glm::dvec3(compressed.x + (newPeak - compressed.x) * g, compressed.y + (newPeak - compressed.y) * g,
			compressed.z + (newPeak - compressed.z) * g);
	}

	glm::dvec3 TonemapReference(TonemapperType tonemapper, const glm::dvec3& color)
	{
		switch (tonemapper)
		{
			case TonemapperType::AgX:
				return TonemapAgxReference(color);
			case TonemapperType::KhronosNeutral:
				return TonemapKhronosNeutralReference(color);
			case TonemapperType::Linear:
				return glm::dvec3(Clamp01(color.x), Clamp01(color.y), Clamp01(color.z));
			case TonemapperType::ACES:
				break;
		}
		return TonemapAcesReference(color);
	}

	// Section 6.10.4's whole pixel as the test sees it: no bloom (step 2) and no
	// debug view, so what is left is steps 1, 3, 4, 5, 6 and 8. The vignette of step
	// 5 is `amount`, and its distance is measured from the pixel's own UV, whose
	// origin is the top-left (Common/Fullscreen.hlsli) -- the same origin the readback
	// images use, so no flip is involved anywhere in this test.
	glm::dvec3 PixelReference(
		TonemapperType tonemapper, const glm::dvec3& hdr, double amount, uint32_t column, uint32_t row, uint32_t width, uint32_t height)
	{
		const glm::dvec3 unvignetted = TonemapReference(tonemapper, hdr);
		const double u = (static_cast<double>(column) + 0.5) / static_cast<double>(width);
		const double v = (static_cast<double>(row) + 0.5) / static_cast<double>(height);
		const double distance = std::sqrt((u - 0.5) * (u - 0.5) + (v - 0.5) * (v - 0.5)) * 1.41421356;
		const double falloff = 1.0 - amount * distance * distance;
		const glm::dvec3 tone = unvignetted * falloff;
		return glm::dvec3(LinearToSrgbReference(tone.x), LinearToSrgbReference(tone.y), LinearToSrgbReference(tone.z));
	}

	// One frame of the test: a tonemapper, the manual exposure that sets the frame's
	// HDR range, and the vignette of step 5.
	struct TonemapCase
	{
		TonemapperType Tonemapper;
		float ManualExposure;
		float Vignette;
		const char* Name;
	};

} // namespace

TEST_SUITE("Gpu")
{
	TEST_CASE("Tonemap: reference values")
	{
		GpuTestContext context;
		REQUIRE(context.GetDevice() != nullptr);

		VirtualFileSystem fileSystem;
		REQUIRE(MountEngineDirectory(fileSystem));

		TestAssetManager assets;
		const Result<void> initialized = Renderer::Initialize(context.GetGraphicsDevice(), fileSystem);
		REQUIRE(initialized.IsOk());
		BuildFixture(assets, context);

		constexpr uint32_t width = 320;
		constexpr uint32_t height = 180;

		Scene scene;
		// Three inputs, three regions of the frame: the 0.18 plane covers most of it
		// but not all, so the clear colour shows above and below it; the 1.0 plane is
		// 2 m in front of the camera and 0.6 m across, so it sits inside the grey with
		// an edge in the frame to sample.
		Entity plane = scene.CreateEntity("Plane");
		TransformComponent& planeTransform = plane.GetOrAddComponent<TransformComponent>();
		// A 50-degree lens 4 m from a 3 m tall plane leaves bands of the clear colour
		// at the top and the bottom of a 16:9 frame; a plane that filled the frame
		// would leave the tonemapper's zero input off the screen.
		planeTransform.Scale = glm::vec3(8.0f, 3.0f, 0.2f);
		scene.NotifyTransformChanged(plane);
		MeshComponent& planeMesh = plane.AddComponent<MeshComponent>();
		planeMesh.Mesh = PlaneHandle;
		planeMesh.Materials = { GreyMaterialHandle };

		Entity bright = scene.CreateEntity("Bright");
		TransformComponent& brightTransform = bright.GetOrAddComponent<TransformComponent>();
		brightTransform.Translation = glm::vec3(0.5f, 0.0f, 2.0f);
		brightTransform.Scale = glm::vec3(0.6f, 0.6f, 0.2f);
		scene.NotifyTransformChanged(bright);
		MeshComponent& brightMesh = bright.AddComponent<MeshComponent>();
		brightMesh.Mesh = PlaneHandle;
		brightMesh.Materials = { BrightMaterialHandle };

		AddCamera(scene, glm::vec3(0.0f, 0.0f, 4.0f));

		SceneRendererSpecification specification;
		specification.DebugName = "TonemapReference";
		specification.OutputWidth = width;
		specification.OutputHeight = height;
		SceneRenderer sceneRenderer(context.GetGraphicsDevice(), assets, specification);

		// The values SceneColor holds: the emissive planes and the black background.
		// Section 6.6.2 divides the clear by the exposure and leaves geometry alone,
		// and a black clear is zero either way.
		const double sceneValues[3] = { 0.0, 0.18, 1.0 };

		// One case per curve, and one more for the vignette of step 5. Manual exposure,
		// so the multiplier is a number the test can compute rather than one the
		// histogram chose: Compensation 0 gives 2^0 = 1, and -log2(10) asks for 10,
		// which is what puts the section's largest input on the screen.
		const TonemapCase cases[] = {
			{ TonemapperType::ACES,           0.0f,              0.0f, "ACES"                          },
			{ TonemapperType::AgX,            0.0f,              0.0f, "AgX"                           },
			{ TonemapperType::KhronosNeutral, 0.0f,              0.0f, "KhronosNeutral"                },
			{ TonemapperType::Linear,         0.0f,              0.0f, "Linear"                        },
			{ TonemapperType::ACES,           -std::log2(10.0f), 0.0f, "ACES at exposure 10"           },
			{ TonemapperType::AgX,            -std::log2(10.0f), 0.0f, "AgX at exposure 10"            },
			{ TonemapperType::KhronosNeutral, -std::log2(10.0f), 0.0f, "KhronosNeutral at exposure 10" },
			{ TonemapperType::Linear,         -std::log2(10.0f), 0.0f, "Linear at exposure 10"         },
			{ TonemapperType::ACES,           0.0f,              0.6f, "ACES with a vignette"          },
		};

		// Three frames: the exposure snaps on the first, and the stats' read-back is
		// two frames behind, so the third is the first the CPU can see.
		constexpr uint32_t frames = 3;
		constexpr uint32_t sceneStep = 3;
		constexpr uint32_t compareStep = 5;

		{
			for (const TonemapCase& testCase : cases)
			{
				const TonemapperType tonemapper = testCase.Tonemapper;
				const float manualExposure = testCase.ManualExposure;
				const std::string name = testCase.Name;
				CAPTURE(name);
				const auto sceneOfFrame = [&](uint32_t)
				{
					RenderScene renderScene;
					Basalt::TransformSystem::Update(scene);
					scene.BuildRenderScene(renderScene, &assets, width, height);
					renderScene.DeltaTime = 1.0f / 60.0f;
					renderScene.PostProcess.Exposure = ExposureMode::Manual;
					renderScene.PostProcess.ManualExposure = manualExposure;
					renderScene.PostProcess.ExposureCompensation = 0.0f;
					// Step 2 is a no-op only with bloom off, so it is pinned rather
					// than left to the component's default of on. The vignette is the
					// case's own: zero for the eight curve cases, and a value the
					// reference below applies for the last one.
					renderScene.PostProcess.Bloom = false;
					renderScene.PostProcess.Vignette = testCase.Vignette;
					renderScene.PostProcess.ToneMapper = tonemapper;
					// The picture is read back from Output, which is FXAA's target, and
					// the filter moves a pixel or two at every edge of the scene's
					// planes. What is measured here is the curve, so section 6.10.7's
					// pass is pinned to its copy half.
					renderScene.PostProcess.AA = AntiAliasingMode::None;
					renderScene.ResetTemporalState = true;
					return renderScene;
				};

				// The frame's SceneColor, sRGB-encoded by the capture, is a check on what
				// the test believes the input is: it is 8-bit, which is enough to see
				// whether a stray light or an IBL dummy added anything to the planes. The
				// decode below puts the tonemap's input back. SceneColor is RGBA16_FLOAT
				// and CaptureRendererTexture is not set up for that format, so this goes
				// through the capture that was written for it.
				const Image encodedScene = context.CaptureScene(sceneRenderer, sceneOfFrame, width, height, frames);
				const Image presented = context.CaptureRendererTexture(
					sceneRenderer, sceneOfFrame, sceneRenderer.GetOutput(), width, height, frames, nvrhi::ResourceStates::RenderTarget);

				const bool sizesMatch = presented.Width == width && presented.Height == height;
				REQUIRE_MESSAGE(sizesMatch, "the presented image is not the size of the frame");

				const double exposure = static_cast<double>(sceneRenderer.GetStats().Exposure);
				const bool appliedExposure = std::abs(exposure - std::pow(2.0, -static_cast<double>(manualExposure))) < 1e-4;
				CHECK_MESSAGE(appliedExposure, std::format("{} did not get the manual exposure the scene asked for", name));

				// The section's inputs have to be on the frame, and the frame's own
				// pixels have to say so: a frame that never reached one would pass by
				// never comparing it. The readback is quantised to 8 bits, so the match
				// is to within one step of it, scaled by the exposure.
				const double wanted[3] = { sceneValues[0], sceneValues[1], sceneValues[2] };
				bool present[3] = { false, false, false };
				for (uint32_t row = 0; row < height; row += sceneStep)
				{
					for (uint32_t column = 0; column < width; column += sceneStep)
					{
						const size_t offset = (static_cast<size_t>(row) * width + column) * 4;
						const double value = SrgbToLinearReference(encodedScene.Pixels[offset] / 255.0);
						for (uint32_t index = 0; index < 3; ++index)
						{
							// 8 bits of sRGB, decoded, is worth about 0.001 of linear at
							// this level; anything looser would let a stray contribution
							// pass for one of the frame's three values.
							if (std::abs(value - wanted[index]) <= 0.005)
							{
								present[index] = true;
							}
						}
					}
				}
				const bool allInputsPresent = present[0] && present[1] && present[2];
				CHECK_MESSAGE(
					allInputsPresent, std::format("{} at exposure {} is missing one of the frame's three values", name, exposure));

				// Steps 1 to 8 of the section, pixel by pixel, on a grid fine enough to cross both
				// planes and their edge. The reference takes its input from the capture rather
				// than from the emissive constants, because the edge pixels hold an interpolated
				// value only the capture knows. The input is 8 bits of sRGB, which is worth a
				// fraction of an 8-bit step of output here.
				int worstErrorIn255ths = 0;
				// How much the vignette changes the frame's own pixels: a shader that
				// ignored step 5 would still agree with a reference that forgot it, so
				// the vignette case has to show that the two references differ.
				int largestVignetteDifference = 0;
				uint32_t samples = 0;
				for (uint32_t row = 0; row < height; row += compareStep)
				{
					for (uint32_t column = 0; column < width; column += compareStep)
					{
						const size_t offset = (static_cast<size_t>(row) * width + column) * 4;
						const glm::dvec3 hdr(SrgbToLinearReference(encodedScene.Pixels[offset] / 255.0) * exposure,
							SrgbToLinearReference(encodedScene.Pixels[offset + 1] / 255.0) * exposure,
							SrgbToLinearReference(encodedScene.Pixels[offset + 2] / 255.0) * exposure);
						const glm::dvec3 tone = PixelReference(tonemapper, hdr, testCase.Vignette, column, row, width, height);
						const glm::dvec3 plain = PixelReference(tonemapper, hdr, 0.0, column, row, width, height);
						// glm's vectors refuse a runtime index, so the four channels of a
						// pixel are copied out before the comparison.
						const double expected[4] = { tone.x, tone.y, tone.z, 0.299 * tone.x + 0.587 * tone.y + 0.114 * tone.z };
						const double unvignetted[4] = { plain.x, plain.y, plain.z, 0.299 * plain.x + 0.587 * plain.y + 0.114 * plain.z };
						for (uint32_t channel = 0; channel < 4; ++channel)
						{
							const double reference = expected[channel];
							const double actual = presented.Pixels[offset + channel] / 255.0;
							const int error = static_cast<int>((std::abs(reference - actual) * 255.0) + 0.5);
							worstErrorIn255ths = std::max(worstErrorIn255ths, error);
							const int difference = static_cast<int>((std::abs(unvignetted[channel] - reference) * 255.0) + 0.5);
							largestVignetteDifference = std::max(largestVignetteDifference, difference);
							++samples;
						}
					}
				}
				printf("%s at exposure %f: %u samples, worst error %d of 255\n", name.c_str(), exposure, samples, worstErrorIn255ths);
				fflush(stdout);

				// The step-7 dither is worth half an 8-bit step and the quantisation another half,
				// which together are exactly the section's tolerance.
				const bool withinTolerance = worstErrorIn255ths <= 1;
				CHECK_MESSAGE(withinTolerance, std::format("the {} curve is {} of 255 away from the reference", name, worstErrorIn255ths));
				if (testCase.Vignette != 0.0f)
				{
					// A shader that ignored step 5 would still agree with a reference
					// that forgot it, so the vignette case shows the two differ.
					const bool vignetteIsVisible = largestVignetteDifference > 1;
					CHECK_MESSAGE(vignetteIsVisible,
						std::format(
							"a vignette of {} changes nothing, so this case proves nothing", static_cast<double>(testCase.Vignette)));
				}
			}
		}

		context.GetGraphicsDevice().WaitIdle();
		Renderer::Shutdown();
	}
}
