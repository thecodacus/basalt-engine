// The cascade fitting of docs/design/06-Renderer.md section 6.8.3: one camera
// and one directional light in, four orthographic light-space matrices out.
//
// It is a pure function of the inputs -- no device, no scene, no state -- which
// is deliberate. The three properties that make cascades usable are all
// arithmetic: the split scheme, the rotation-invariant bounding sphere that
// keeps the shadow map from changing size as the camera turns, and the texel
// snapping that keeps it from shimmering as the camera translates. Each is
// checkable on its own (the test "Shadows: cascade fit"), and each is easy to
// get subtly wrong in a way that only shows up as a shimmer in a rendered
// frame, where nothing says which of the three broke.
//
// Section 6.8.1's resource is created by SceneRenderer, which owns the frame
// resources; this file only produces the numbers that go into ShadowConstants
// (section 6.3.7) and the render states of section 6.8.2.

#pragma once

#include "Basalt/Core/Base.h"

#include <glm/glm.hpp>

#include <array>
#include <cstdint>

namespace Basalt
{
	// The ShadowConstants array of section 6.3.7 holds four. The light component
	// carries 1..4 (05-ECS-Scene.md section 5.2) and a quality preset's cap is at
	// most this (section 6.10.6), so min of the two is at most four; the cap itself
	// arrives with the presets of section 6.10.6 (NOTE (M7.6)).
	constexpr uint32_t MaxCascadeCount = 4u;

	// Section 6.8.3's lambda: the blend between the logarithmic and uniform
	// schemes. Zhang et al. 2006; the spec names the reference.
	constexpr float CascadeSplitWeight = 0.75f;

	// Section 6.8.3 step 4 puts the light eye this far beyond the sphere, which is
	// what lets casters outside the slice -- a building behind the camera -- cast
	// into it without a depth clamp.
	constexpr float CascadeLightExtension = 100.0f;

	// Section 6.8.3 step 3 rounds the bounding sphere's radius up to a multiple of
	// 1/16 m. Quantising it means a camera that moves by less than that does not
	// resize the sphere, and therefore does not change the shadow map at all.
	constexpr float CascadeRadiusQuantisation = 16.0f;

	// Everything section 6.8.3 reads. The camera fields are the ones
	// RenderCamera carries (section 6.4.1); the light fields come from the first
	// directional light that casts shadows.
	struct CascadeFitInput
	{
		// World to view. Its inverse is the camera's world matrix, which section
		// 6.8.3 step 2 needs to put the frustum corners back in the world.
		glm::mat4 View{ 1.0f };
		bool IsOrthographic = false;
		// Radians, the full vertical field of view. Only the perspective branch
		// reads it.
		float VerticalFov = 1.0471976f;
		// Metres, the visible vertical extent. Only the orthographic branch reads it.
		float OrthographicHeight = 10.0f;
		float AspectRatio = 16.0f / 9.0f;
		float NearClip = 0.1f;
		float FarClip = 1000.0f;

		// World, unit length: the direction from the surface towards the light.
		// Section 6.8.3 step 4 negates it to get the direction light travels.
		glm::vec3 DirectionToLight{ 0.0f, 1.0f, 0.0f };

		// Section 6.8.3's s is min(ShadowDistance, FarClip) and C is min
		// (CascadeCount, the preset cap), both in [1, 4]. res is the shadow map's
		// edge in texels and is used only to report the texel world size.
		float ShadowDistance = 100.0f;
		uint32_t CascadeCount = MaxCascadeCount;
		uint32_t CascadeResolution = 2048u;
	};

	// What section 6.8.3 produces. Every array is sized MaxCascadeCount, and the
	// entries past CascadeCount hold the values section 6.8.3 step 1 asks for --
	// the unused splits are s -- so a caller can copy the whole array into
	// ShadowConstants without a second pass over the unused half.
	struct CascadeFitOutput
	{
		// Section 6.8.3 step 1: the far linear depth of each cascade.
		std::array<float, MaxCascadeCount> Splits{};
		// Step 6: world to cascade clip space, NDC xy in [-1, 1] over the whole
		// orthographic volume and reversed-Z depth over [0, 2r + 100].
		std::array<glm::mat4, MaxCascadeCount> ViewProjection{};
		// Step 5: the far - near of each cascade's projection, metres.
		std::array<float, MaxCascadeCount> DepthRange{};
		// Step 5: metres per shadow texel.
		std::array<float, MaxCascadeCount> TexelWorldSize{};
		// The bounding sphere of step 3, in world space. Not part of
		// ShadowConstants; the tests and any debug draw need it, and it is the one
		// number that says whether the fit did something sensible.
		std::array<glm::vec3, MaxCascadeCount> SphereCenters{};
		std::array<float, MaxCascadeCount> SphereRadii{};

		// Section 6.8.3's s: the depth the last cascade ends at, which is also what
		// the unused splits hold. Zero when no cascade could be fitted.
		float ShadowDistance = 0.0f;
		// How many cascades were fitted, 0..MaxCascadeCount. Zero means the light
		// casts no shadows this frame and the caller leaves ShadowIndex at
		// NoShadowIndex.
		uint32_t CascadeCount = 0u;
	};

	// Fits the cascades of section 6.8.3. Fills every field of `output`, including
	// the ones it cannot use: with no cascade fitted, CascadeCount is 0,
	// ShadowDistance is 0 and the splits, ranges and texel sizes are all 0, so a
	// caller that copies the result wholesale still leaves nothing stale behind.
	void FitCascades(const CascadeFitInput& input, CascadeFitOutput& output);
} // namespace Basalt
