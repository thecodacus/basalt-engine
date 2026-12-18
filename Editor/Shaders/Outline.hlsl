// Selection outline, docs/design/06-Renderer.md section 6.12.3.
//
// Pass 12h, drawn over Output after the frame's post chain. It reads the entity ID
// buffer and a per-PickId mask, and paints a ring around whatever the selection
// covers: orange where a selected entity's own silhouette is, yellow where only a
// descendant's is.
//
// The IDs are read with Load rather than a sampler: the ring is a nearest-neighbour
// operation by construction -- a filtered id would blend two entities' ids into a
// value neither of them has -- and Load needs no sampler at all.

#include "Common/Fullscreen.hlsli"

// Section 6.12.3's mask: 0 = not selected, 1 = selected, 2 = a descendant of a
// selected entity. One entry per PickId, indexed by the ID the entity ID pass wrote.
// The entity ID pass clears the buffer to 0 at the start of every frame and index 0
// is the frame's "nothing" entry, so every value read here is an index the mask was
// sized for: the pass that filled it and this one run in the same frame.
Texture2D<uint> EntityId : register(t0, space1);
StructuredBuffer<uint> SelectionMask : register(t1, space1);

// Section 6.12.3's offsets, in internal texels: the four direct neighbours first, then
// the four two-steps-out and the four diagonals. Only the orange ring may use the wider
// set -- a descendant's ring is drawn from the four direct neighbours alone -- so the
// first four are what `index < 4` means below.
static const int2 NeighbourOffsets[12] =
{
	int2(-1, 0), int2(1, 0), int2(0, -1), int2(0, 1),
	int2(-2, 0), int2(2, 0), int2(0, -2), int2(0, 2),
	int2(-1, -1), int2(1, 1), int2(-1, 1), int2(1, -1)
};

float4 OutlinePS(FullscreenVSOutput input) : SV_Target0
{
	uint width = 0;
	uint height = 0;
	EntityId.GetDimensions(width, height);
	const int2 internalSize = int2(width, height);

	// The ID buffer is at the internal resolution and the frame is at the output one,
	// so this pixel's texel is mapped across rather than sampled. At a 1:1 RenderScale
	// it is the pixel itself.
	const int2 internalPixel = int2(clamp(input.UV * float2(width, height), float2(0.0, 0.0), float2(width - 1, height - 1)));

	if (SelectionMask[EntityId.Load(int3(internalPixel, 0))] != 0u)
	{
		// The ring is drawn *around* the selection, never over it: a selected entity
		// keeps its own shading.
		discard;
	}

	bool anySelected = false;
	bool anyDescendant = false;
	[unroll]
	for (int index = 0; index < 12; ++index)
	{
		const int2 sample = internalPixel + NeighbourOffsets[index];
		if (any(sample.x < 0 || sample.y < 0 || sample.x >= internalSize.x || sample.y >= internalSize.y))
		{
			continue;
		}
		const uint mask = SelectionMask[EntityId.Load(int3(sample, 0))];
		anySelected |= mask == 1u;
		// The yellow ring is the narrower of the two, so it looks at the four direct
		// neighbours only (section 6.12.3).
		if (index < 4)
		{
			anyDescendant |= mask == 2u;
		}
	}

	// Section 6.12.3: orange at alpha 1 for a selected neighbour, yellow at 0.8 for a
	// descendant only. Both are given in sRGB, which is what Output holds, and the
	// blend is SrcAlpha / OneMinusSrcAlpha.
	if (anySelected)
	{
		return float4(1.0, 0.5, 0.0, 1.0);
	}
	if (anyDescendant)
	{
		return float4(1.0, 0.85, 0.2, 0.8);
	}
	discard;
	return float4(0.0, 0.0, 0.0, 0.0);
}