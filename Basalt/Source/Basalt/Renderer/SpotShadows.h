// Copyright (c) 2024 Basalt Contributors. Licensed under the Apache License, version 2.0. See LICENSE.

#pragma once

#include "Basalt/Core/Base.h"

#include <glm/glm.hpp>

#include <vector>

namespace Basalt
{
	// Section 6.8.6's three tile sizes, as the level of the atlas quadtree that holds
	// them: level 0 is a 4 x 4 grid of SpotAtlasResolution / 4 tiles, every level-0
	// tile splits into four of SpotAtlasResolution / 8, and every level-1 tile splits
	// into four of SpotAtlasResolution / 16. A level-l tile is therefore 2^(2-l) level-2
	// leaves wide, so the atlas holds 16, 64 and 256 of them and the deepest level
	// covers all 256 leaves of a 16 x 16 grid.
	enum class SpotTileLevel : uint32_t
	{
		// At least half the screen height: a quarter of the atlas per edge, so a 4 x 4
		// grid of them.
		Large = 0,
		// From a sixth: an eighth of the atlas, 8 x 8 of them.
		Medium = 1,
		// Anything smaller, which is most of them: a sixteenth, 16 x 16.
		Small = 2,
	};

	// How many leaves across a tile at this level is: the smallest tile is one leaf and
	// every step up doubles it, so a quarter is 4 x 4 of them and an eighth 2 x 2.
	[[nodiscard]] constexpr uint32_t SpotTileLeafWidth(SpotTileLevel level)
	{
		return 1u << (2u - static_cast<uint32_t>(level));
	}

	// How many leaves a tile at this level covers.
	[[nodiscard]] constexpr uint32_t SpotTileLeafCount(SpotTileLevel level)
	{
		const uint32_t width = SpotTileLeafWidth(level);
		return width * width;
	}

	// The number of tiles at this level, which is the square of how many fit across: 16
	// quarters, 64 eighths and 256 sixteenths.
	[[nodiscard]] constexpr uint32_t SpotTileNodeCount(SpotTileLevel level)
	{
		const uint32_t across = 16u / SpotTileLeafWidth(level);
		return across * across;
	}

	// The leaves of the atlas: 16 x 16 of them, so 256 bits is the whole quadtree.
	constexpr uint32_t SpotAtlasLeafCount = 256u;

	// One shadow-casting spot light the renderer is deciding about (section 6.8.6).
	struct SpotShadowRequest
	{
		glm::vec3 Position{ 0.0f, 0.0f, 0.0f };
		// Unit, world: the direction the cone points.
		glm::vec3 Direction{ 0.0f, 0.0f, -1.0f };
		// Radians, half angles.
		float OuterAngle = 0.0f;
		float InnerAngle = 0.0f;
		// Metres.
		float Range = 0.0f;
		// Metres, for the penumbra width the lookup derives (section 6.8.6 step 6).
		float SourceRadius = 0.0f;
		// The fraction of the screen's half height the light's bounding sphere covers,
		// clamped to 0..1. Section 6.8.6 sorts by it and sizes the tile by it.
		float Importance = 0.0f;
		// The light's index in the frame's clustered light list, which is where the
		// shader reads the tile index back from.
		uint32_t LightIndex = 0;
	};

	// Where one request landed in the atlas.
	struct SpotAtlasAllocation
	{
		// The atlas texel rectangle: the tile's origin and its edge length.
		uint32_t Left = 0;
		uint32_t Top = 0;
		uint32_t Size = 0;
		// The light the tile belongs to, and the index of the request that asked for it.
		uint32_t LightIndex = 0;
		uint32_t RequestIndex = 0;
		SpotTileLevel Level = SpotTileLevel::Small;
	};

	// The whole frame's decision (section 6.8.6).
	struct SpotShadowLayout
	{
		uint32_t AtlasResolution = 0;
		// In the order the requests were sorted, so index i of the vector is index i of
		// ShadowConstants::SpotShadows.
		std::vector<SpotAtlasAllocation> Allocations;
		// Requests that got no tile, as indices into the input vector. Section 6.8.6:
		// they are drawn without shadows and logged at Trace.
		std::vector<uint32_t> Unshadowed;
	};

	// Section 6.8.6's Projection row: the light's own view and projection for its
	// tile. The fov is the outer cone's widened by a tenth and capped, so a caster at
	// the very edge of the cone still lands in the tile.
	[[nodiscard]] constexpr float SpotShadowMaxFov()
	{
		return 2.9670597283903604f; // 170 degrees in radians.
	}

	struct SpotShadowView
	{
		glm::mat4 ViewProjection{ 0.0f };
		// Metres, section 6.8.6 step 6's near and far.
		float NearClip = 0.0f;
		float FarClip = 0.0f;
		// tan(fov / 2), which section 6.8.6 step 6 turns a world penumbra width into
		// UVs and step 7 turns a UV radius back into texels.
		float TanHalfFov = 0.0f;
	};

	[[nodiscard]] SpotShadowView BuildSpotShadowView(const SpotShadowRequest& request);

	// Section 6.8.6's selection and allocation. `requests` arrives in importance order
	// -- the caller sorts, because it is the caller that knows the camera -- and at most
	// `cap` of them are shadowed. The allocator is a quadtree over the atlas: a request
	// asks for the level its importance picks, takes the first free tile at that level,
	// and if none is free retries one level down. Splitting a free parent is never a
	// separate step, because a free parent's children are free by definition, so the
	// search from the requested level downwards already finds them.
	[[nodiscard]] SpotShadowLayout LayoutSpotShadows(
		const std::vector<SpotShadowRequest>& requests, uint32_t atlasResolution, uint32_t cap);

	// The size class section 6.8.6's table gives an importance.
	[[nodiscard]] constexpr SpotTileLevel SpotTileLevelForImportance(float importance)
	{
		if (importance >= 0.5f)
		{
			return SpotTileLevel::Large;
		}
		return importance >= 0.15f ? SpotTileLevel::Medium : SpotTileLevel::Small;
	}
} // namespace Basalt
