// Cluster light culling, docs/design/06-Renderer.md section 6.6.4. One thread
// per cluster: the group gathers the bounding spheres of 128 lights into
// groupshared memory, every thread tests its cluster's AABB against all of
// them, and the surviving indices go to ClusterLightIndices. 128 threads per
// group, so ClusterCount / 128 = 27 groups.

#include "Common/ShaderInterop.hlsli"
#include "Common/Clusters.hlsli"

cbuffer ViewConstantsBuffer : register(b0, space0)
{
	ViewConstants View;
};

StructuredBuffer<LightData> Lights : register(t0, space0);
StructuredBuffer<ClusterAABB> ClusterAABBs : register(t1, space0);
RWStructuredBuffer<uint> ClusterLightCounts : register(u1, space0);
RWStructuredBuffer<uint> ClusterLightIndices : register(u2, space0);
RWStructuredBuffer<uint> RendererFeedback : register(u3, space0);

// The view-space bounding sphere of a light (06-Renderer.md section 6.6.4 step
// 2.1). A negative radius is the "nothing here" marker for a thread that loaded
// no light, which no AABB can contain; a zero-radius sphere at the origin could
// otherwise produce a false hit in the cluster that owns the eye.
float4 LightBoundingSphere(LightData light, float4x4 view)
{
	const float3 viewPosition = mul(float4(light.Position, 1.0f), view).xyz;

	if (light.Type == 1u)
	{
		// Spot: Wronski 2017. A cone wider than 45 degrees is bounded by the
		// sphere through its base circle; a narrower one by the sphere over the
		// whole slant height, whose centre sits half the reach from the apex.
		const float cosOuter = light.CosOuterAngle;
		if (cosOuter < 0.70710678118654752f) // cos(pi / 4)
		{
			const float3 centre = light.Position + light.Direction * (light.Range * cosOuter);
			return float4(mul(float4(centre, 1.0f), view).xyz, light.Range * sqrt(1.0f - cosOuter * cosOuter));
		}
		if (cosOuter > 0.0f)
		{
			const float reach = light.Range / (2.0f * cosOuter);
			const float3 centre = light.Position + light.Direction * reach;
			return float4(mul(float4(centre, 1.0f), view).xyz, reach);
		}
		// A cone of 90 degrees or wider: the sphere over the whole hemisphere of
		// the range, centred on the light.
		return float4(viewPosition, light.Range);
	}

	return float4(viewPosition, light.Range);
}

groupshared float4 g_Spheres[ClusterLightBatch];

[numthreads(128, 1, 1)]
void LightCullingCS(uint3 groupId : SV_GroupID, uint3 groupThreadId : SV_GroupThreadID,
                    uint3 dispatchThreadId : SV_DispatchThreadID)
{
	const uint cluster = dispatchThreadId.x;
	const uint thread = groupThreadId.x;

	// A cluster past the end of the grid still takes part in the batch loop, so
	// that the barriers stay uniform; it simply writes nothing.
	const bool active = cluster < ClusterCount;

	uint count = 0u;
	bool overflow = false;
	ClusterAABB box;
	box.Min = float4(0.0f, 0.0f, 0.0f, 0.0f);
	box.Max = box.Min;
	if (active)
	{
		box = ClusterAABBs[cluster];
	}

	const uint lightCount = View.LightCount;
	const uint batches = (lightCount + ClusterLightBatch - 1u) / ClusterLightBatch;
	[loop] for (uint batch = 0u; batch < batches; ++batch)
	{
		const uint base = batch * ClusterLightBatch;

		// Step 2.1: this thread loads light base + thread, if there is one.
		g_Spheres[thread] = float4(0.0f, 0.0f, 0.0f, -1.0f);
		const uint lightIndex = base + thread;
		if (lightIndex < lightCount)
		{
			g_Spheres[thread] = LightBoundingSphere(Lights[lightIndex], View.View);
		}

		GroupMemoryBarrierWithGroupSync();

		// Step 2.3: every thread tests its cluster against every sphere of the
		// batch. The bound is uniform across the group, so the loop needs no
		// divergence to stay converged.
		const uint inBatch = min(ClusterLightBatch, lightCount - base);
		[loop] for (uint j = 0u; j < inBatch; ++j)
		{
			const float4 sphere = g_Spheres[j];
			if (!SphereIntersectsAABB(sphere.xyz, sphere.w, box.Min.xyz, box.Max.xyz))
			{
				continue;
			}
			if (count < ClusterMaxLights)
			{
				if (active)
				{
					ClusterLightIndices[cluster * ClusterMaxLights + count] = base + j;
				}
				++count;
			}
			else
			{
				overflow = true;
			}
		}

		GroupMemoryBarrierWithGroupSync();
	}

	if (active)
	{
		ClusterLightCounts[cluster] = count;
	}
	if (overflow)
	{
		// Step 4: the counter is read back two frames later and turned into one
		// warning (section 6.6.4).
		InterlockedAdd(RendererFeedback[0], 1u);
	}
}
