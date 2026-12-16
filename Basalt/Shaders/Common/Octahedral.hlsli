// Octahedral encoding of a unit vector into two floats, Cigolle et al. 2014.
// The formulas are docs/design/06-Renderer.md section 6.6.3, verbatim. The
// depth/normal prepass stores the encoded view-space normal in an RG16_SNORM
// target; GTAO and the editor's normal debug view decode it.

// Encodes a unit vector to [-1, 1]^2. The input need not be normalised; only
// the direction matters.
float2 OctEncode(float3 n)
{
	float absSum = abs(n.x) + abs(n.y) + abs(n.z);
	float2 p = n.xy / absSum;
	if (n.z >= 0.0)
	{
		return p;
	}
	float2 wrapped;
	wrapped.x = (1.0 - abs(p.y)) * (p.x >= 0.0 ? 1.0 : -1.0);
	wrapped.y = (1.0 - abs(p.x)) * (p.y >= 0.0 ? 1.0 : -1.0);
	return wrapped;
}

// Decodes [-1, 1]^2 back to a unit vector.
float3 OctDecode(float2 f)
{
	float3 n;
	n.xy = f;
	n.z = 1.0 - abs(f.x) - abs(f.y);
	float t = saturate(-n.z);
	n.x += n.x >= 0.0 ? -t : t;
	n.y += n.y >= 0.0 ? -t : t;
	return normalize(n);
}
