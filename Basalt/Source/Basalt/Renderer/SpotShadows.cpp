// Section 6.8.6's tile allocation and per-spot projection. Both are pure: the atlas is
// laid out from the requests alone, so a test can check the packing without a device and
// the renderer cannot get a different answer from the one the shader is told about.

#include "Basalt/Renderer/SpotShadows.h"

#include "Basalt/Math/Projection.h"

#include <algorithm>
#include <array>
#include <cmath>

namespace Basalt
{
	namespace
	{
		// The top-left leaf of the tile at `level` and `index`, in a 16 x 16 grid of
		// atlas sixteenths indexed row-major. A tile at a level is 2^(2-level) leaves
		// wide, so a quarter spans 4 x 4 leaves, an eighth 2 x 2 and a sixteenth one --
		// which is the same quadtree read the other way round.
		void TileLeafOrigin(SpotTileLevel level, uint32_t index, uint32_t& outRow, uint32_t& outColumn)
		{
			// How many of these tiles fit across the atlas: the reciprocal of the leaf
			// width, in tiles.
			const uint32_t across = 16u / SpotTileLeafWidth(level);
			outRow = (index / across) * SpotTileLeafWidth(level);
			outColumn = (index % across) * SpotTileLeafWidth(level);
		}
	} // namespace

	SpotShadowView BuildSpotShadowView(const SpotShadowRequest& request)
	{
		SpotShadowView view;
		// Section 6.8.6's Projection row. The widening of the outer angle keeps a
		// caster grazing the edge of the cone inside the tile; the cap keeps a very
		// wide cone from asking for a projection whose near plane is behind it.
		const float fov = std::min(2.0f * request.OuterAngle * 1.1f, SpotShadowMaxFov());
		view.TanHalfFov = std::tan(0.5f * fov);
		// Step 6's near and far: a near clip proportional to the range but bounded,
		// because a light of 0.1 m range would otherwise put its near plane a
		// centimetre out and spend its whole depth buffer on the first millimetre.
		view.NearClip = std::clamp(0.01f * request.Range, 0.02f, 0.5f);
		view.FarClip = request.Range;

		// The same degenerate-up case section 6.8.3 step 4 has: a light pointing
		// straight down or up would get a zero basis from LookAt.
		const glm::vec3 direction =
			glm::length(request.Direction) > 0.0f ? glm::normalize(request.Direction) : glm::vec3{ 0.0f, 0.0f, -1.0f };
		const glm::vec3 up = std::abs(direction.y) > 0.99f ? glm::vec3{ 0.0f, 0.0f, 1.0f } : glm::vec3{ 0.0f, 1.0f, 0.0f };
		const glm::mat4 lightView = Math::LookAt(request.Position, request.Position + direction, up);
		view.ViewProjection = Math::PerspectiveReversedZ(fov, 1.0f, view.NearClip, view.FarClip) * lightView;
		return view;
	}

	SpotShadowLayout LayoutSpotShadows(const std::vector<SpotShadowRequest>& requests, uint32_t atlasResolution, uint32_t cap)
	{
		SpotShadowLayout layout;
		layout.AtlasResolution = atlasResolution;

		// A 256-bit mask is the whole quadtree: one bit per leaf, a sixteenth of the
		// atlas. Every tile at every level is then a rectangle of this mask, and "is
		// this tile free" is a test of whether any of its bits are set -- which is why
		// the allocator needs no per-level bookkeeping, and why a free parent's children
		// are free by construction.
		std::array<uint64_t, SpotAtlasLeafCount / 64u> occupied{};
		const auto isFree = [&occupied](uint32_t row, uint32_t column, uint32_t width)
		{
			for (uint32_t dr = 0; dr < width; ++dr)
			{
				for (uint32_t dc = 0; dc < width; ++dc)
				{
					const uint32_t leaf = (row + dr) * 16u + (column + dc);
					if ((occupied[leaf / 64u] & (1ull << (leaf % 64u))) != 0u)
					{
						return false;
					}
				}
			}
			return true;
		};
		const auto occupy = [&occupied](uint32_t row, uint32_t column, uint32_t width)
		{
			for (uint32_t dr = 0; dr < width; ++dr)
			{
				for (uint32_t dc = 0; dc < width; ++dc)
				{
					const uint32_t leaf = (row + dr) * 16u + (column + dc);
					occupied[leaf / 64u] |= 1ull << (leaf % 64u);
				}
			}
		};

		const uint32_t leafTexels = atlasResolution / 16u;

		for (uint32_t request = 0; request < requests.size(); ++request)
		{
			if (request >= cap || leafTexels == 0u)
			{
				layout.Unshadowed.push_back(request);
				continue;
			}

			const SpotTileLevel wanted = SpotTileLevelForImportance(requests[request].Importance);
			// Section 6.8.6's three steps, minus the split: a request takes the first
			// free tile at its own level, and if the atlas has no room for one it
			// retries at the next level down. Walking the levels in order covers the
			// split case without a special one -- a free level-0 tile has four free
			// level-1 children inside it, and the search stops at the requested level.
			for (uint32_t attempt = static_cast<uint32_t>(wanted); attempt <= 2u; ++attempt)
			{
				const auto level = static_cast<SpotTileLevel>(attempt);
				const uint32_t width = SpotTileLeafWidth(level);
				uint32_t placedRow = 0;
				uint32_t placedColumn = 0;
				bool placed = false;
				for (uint32_t index = 0; index < SpotTileNodeCount(level); ++index)
				{
					uint32_t row = 0;
					uint32_t column = 0;
					TileLeafOrigin(level, index, row, column);
					if (!isFree(row, column, width))
					{
						continue;
					}
					occupy(row, column, width);
					placedRow = row;
					placedColumn = column;
					placed = true;
					break;
				}
				if (placed)
				{
					SpotAtlasAllocation allocation;
					// The tile's edge in texels: `width` leaves, each a sixteenth of the
					// atlas.
					allocation.Left = placedColumn * leafTexels;
					allocation.Top = placedRow * leafTexels;
					allocation.Size = width * leafTexels;
					allocation.LightIndex = requests[request].LightIndex;
					allocation.RequestIndex = request;
					allocation.Level = level;
					layout.Allocations.push_back(allocation);
					break;
				}
			}

			// Still nothing: section 6.8.6's last step. The light is drawn without a
			// shadow, which the caller logs at Trace.
			if (layout.Allocations.empty() || layout.Allocations.back().RequestIndex != request)
			{
				layout.Unshadowed.push_back(request);
			}
		}

		return layout;
	}

} // namespace Basalt
