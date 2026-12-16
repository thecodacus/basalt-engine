// Cluster AABB build, docs/design/06-Renderer.md section 6.6.4. One thread per
// cluster: unproject the tile's four corners to the two depth-slice planes and
// take the AABB of the eight resulting points. 64 threads per group, so
// ClusterCount / 64 = 54 groups.
//
// The pass only runs when the projection or the internal size changed, so the
// AABBs of a still camera cost nothing.

#include "Common/ShaderInterop.hlsli"
#include "Common/Clusters.hlsli"

cbuffer ViewConstantsBuffer : register(b0, space0)
{
	ViewConstants View;
};

RWStructuredBuffer<ClusterAABB> ClusterAABBs : register(u0, space0);

[numthreads(64, 1, 1)]
void ClusterBuildCS(uint3 dispatchThreadId : SV_DispatchThreadID)
{
	const uint cluster = dispatchThreadId.x;
	if (cluster >= ClusterCount)
	{
		return;
	}

	const uint x = cluster % ClusterCountX;
	const uint y = (cluster / ClusterCountX) % ClusterCountY;
	const uint slice = cluster / (ClusterCountX * ClusterCountY);

	const float width = View.ViewportSize.x;
	const float height = View.ViewportSize.y;

	// Tile pixel rectangle, clamped so a size that is not a multiple of the
	// cluster counts still gets a non-empty tile (06 section 6.6.4 step 1).
	const float px0 = float(x) * View.ClusterTileSizeX;
	const float py0 = float(y) * View.ClusterTileSizeY;
	const float px1 = min(px0 + View.ClusterTileSizeX, width);
	const float py1 = min(py0 + View.ClusterTileSizeY, height);

	// NDC is Y-up: top = +1 (06 section 6.1.1).
	const float ndcLeft = (px0 / width) * 2.0f - 1.0f;
	const float ndcRight = (px1 / width) * 2.0f - 1.0f;
	const float ndcTop = 1.0f - (py0 / height) * 2.0f;
	const float ndcBottom = 1.0f - (py1 / height) * 2.0f;

	// The slice bounds follow from the same scale and bias the shaders that
	// bin a fragment by depth use, so the grid cannot drift from it: slice k is
	// the range of zLinear where floor(log(z) * Scale + Bias) == k, which for a
	// perspective camera is n * (fc / n)^(k / 24) and for an orthographic one
	// n + k / Scale (06-Renderer.md section 6.6.4).
	float sliceNear;
	float sliceFar;
	if ((View.Flags & ViewFlagOrthographic) != 0u)
	{
		sliceNear = View.NearClip + float(slice) / View.ClusterSliceScale;
		sliceFar = View.NearClip + float(slice + 1.0f) / View.ClusterSliceScale;
	}
	else
	{
		const float t = (float(slice) - View.ClusterSliceBias) / View.ClusterSliceScale;
		sliceNear = exp(t);
		sliceFar = exp(t + 1.0f / View.ClusterSliceScale);
	}

	float3 corners[8];
	int count = 0;

	if ((View.Flags & ViewFlagOrthographic) != 0u)
	{
		// Linear slices: the tile corners are directly at the two slice
		// distances, with the view-space x and y of an orthographic projection.
		// Unprojecting at w = 1 also gives the depth sign of the near plane,
		// because an orthographic projection leaves x and y alone.
		const float4 orthoLeftBottom = mul(float4(min(ndcLeft, ndcRight), min(ndcTop, ndcBottom), 1.0f, 1.0f), View.InverseProjection);
		const float4 orthoRightBottom = mul(float4(max(ndcLeft, ndcRight), min(ndcTop, ndcBottom), 1.0f, 1.0f), View.InverseProjection);
		const float4 orthoLeftTop = mul(float4(min(ndcLeft, ndcRight), max(ndcTop, ndcBottom), 1.0f, 1.0f), View.InverseProjection);
		const float4 orthoRightTop = mul(float4(max(ndcLeft, ndcRight), max(ndcTop, ndcBottom), 1.0f, 1.0f), View.InverseProjection);
		const float zSign = orthoLeftBottom.z >= 0.0f ? 1.0f : -1.0f;

		corners[count++] = float3(orthoLeftBottom.xy, zSign * sliceNear);
		corners[count++] = float3(orthoRightBottom.xy, zSign * sliceNear);
		corners[count++] = float3(orthoLeftTop.xy, zSign * sliceNear);
		corners[count++] = float3(orthoRightTop.xy, zSign * sliceNear);
		corners[count++] = float3(orthoLeftBottom.xy, zSign * sliceFar);
		corners[count++] = float3(orthoRightBottom.xy, zSign * sliceFar);
		corners[count++] = float3(orthoLeftTop.xy, zSign * sliceFar);
		corners[count++] = float3(orthoRightTop.xy, zSign * sliceFar);
	}
	else
	{
		// Unproject the four corners at NDC depth 1.0 -- the near plane in
		// reversed-Z -- and slide each one along the eye ray out to the two
		// slice planes: q = p * (zPlane / p.z).
		const float2 cornersNdc[4] = {
			float2(ndcLeft, ndcTop),
			float2(ndcRight, ndcTop),
			float2(ndcLeft, ndcBottom),
			float2(ndcRight, ndcBottom),
		};
		[unroll] for (int c = 0; c < 4; ++c)
		{
			float4 near = mul(float4(cornersNdc[c], 1.0f, 1.0f), View.InverseProjection);
			const float3 p = near.xyz / near.w;
			// The eye is the view-space origin, so the ray is the line through p.
			// p.z carries the depth sign of the near plane, which is what the
			// slice planes have to sit on too; assuming it would put the whole
			// grid on the wrong side of the eye for the other handedness.
			const float zSign = p.z >= 0.0f ? 1.0f : -1.0f;
			corners[count++] = float3(p.xy * (zSign * sliceNear / p.z), zSign * sliceNear);
			corners[count++] = float3(p.xy * (zSign * sliceFar / p.z), zSign * sliceFar);
		}
	}

	float3 boxMin = corners[0];
	float3 boxMax = corners[0];
	[unroll] for (int i = 1; i < 8; ++i)
	{
		boxMin = min(boxMin, corners[i]);
		boxMax = max(boxMax, corners[i]);
	}

	ClusterAABBs[cluster].Min = float4(boxMin, 0.0f);
	ClusterAABBs[cluster].Max = float4(boxMax, 0.0f);
}
