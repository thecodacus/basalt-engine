// "Math: reversed-Z projections", docs/design/13-Testing.md section 13.3.2:
// the projection functions of 06-Renderer.md section 6.1.2 are compared
// against that section's tables entry by entry, and the depth round-trip
// formulas are checked at 100 random points per matrix: 1e-6 relative for
// the perspective round-trip, 1e-6 of the depth range for the orthographic
// one (float32 storage rounding of the matrix entries sets the floor; see
// Close and CloseRange below). CPU-only maths, so this lives in the Unit
// suite even though the test name is documented under the Renderer rows of
// 13-Testing.md.

#include "Basalt/Math/Projection.h"

#include <doctest.h>
#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <cmath>
#include <random>

namespace
{
	constexpr float Pi = 3.14159265358979323846f;

	// The tolerances 06-Renderer.md section 6.1.2 asks for. The round trips
	// below evaluate in double, so the only error left is the float32 storage
	// rounding of the matrix entries themselves.
	//
	// Close: relative, for the table entries and the perspective round-trip
	// (both 1e-6, the tolerances 06-Renderer.md section 6.1.2 asks for). The
	// round-trip error is the float32 storage rounding of the z entries
	// m22 = n / (f - n) and m32 = f * n / (f - n): both are O(n), the inverse
	// zLinear = n * f / (d * (f - n) + n) amplifies their rounding by at most
	// (f - n) / n near the far plane, and the worst case measures at 5.7e-8
	// relative over the test's f / n = 833 - 1e-6 bounds it with 17x margin.
	// Any wrong entry or convention still deviates by orders of magnitude
	// more, so the round trip stays a strong check.
	//
	// CloseRange: 1e-6 of the depth range (f - n), for the orthographic
	// round-trip. Its inverse f - d * (f - n) is well conditioned, but the
	// recovered zLinear inherits the storage rounding of the matrix entries:
	// with m22 = 1 / (f - n) and m32 = f / (f - n) rounded to float32, the
	// clip z misses by at most 2^-24 * (|z_view| + f) / (f - n), so the
	// recovered zLinear misses by at most 2^-24 * (|z_view| + f) <= 2^-23 * f,
	// which 1e-6 * (f - n) bounds with margin at every n/f ratio the engine
	// uses. A relative tolerance could not: at f / n = 30 it would demand
	// precision float32 storage cannot provide, at any evaluation precision.
	bool Close(double a, double b, double relTol = 1e-6)
	{
		return std::fabs(a - b) <= relTol * std::max(1.0, std::fabs(b));
	}
	bool CloseRange(double a, double b, double range)
	{
		return std::fabs(a - b) <= 1e-6 * range;
	}

	// The depth-buffer value of an NDC z. Vulkan's clip volume is 0 <= z <= w,
	// so NDC z already is the depth-buffer value: the viewport maps NDC z
	// linearly onto its [minZ, maxZ] = [0, 1] range without remapping (Vulkan
	// spec, "Primitive Clipping"; 06-Renderer.md 6.1.1). The near plane is 1.0
	// and the far plane 0.0; the linearise formulas of 6.1.2 take this value.
	double DepthOf(double ndcZ)
	{
		return ndcZ;
	}

	// Compares one matrix against an expected one, naming the failing entry.
	void CheckMatrix(const glm::mat4& actual, const glm::mat4& expected, const char* name)
	{
		for (int column = 0; column < 4; ++column)
		{
			for (int row = 0; row < 4; ++row)
			{
				const bool entriesMatch = Close(actual[column][row], expected[column][row]);
				CHECK_MESSAGE(entriesMatch, name << " entry mismatch at column " << column << ", row " << row);
			}
		}
	}
}

TEST_SUITE("Unit")
{
	TEST_CASE("Math: reversed-Z projections")
	{
		// A fixed seed keeps the test reproducible.
		std::mt19937 generator(0x1A5BA01BU);

		// --- PerspectiveReversedZ: the 6.1.2 table, then the round trip. ---
		const float fovY = 60.0f / 180.0f * Pi;
		const float aspect = 16.0f / 9.0f;
		const float nearClip = 0.3f;
		const float farClip = 250.0f;
		const glm::mat4 perspective = Basalt::Math::PerspectiveReversedZ(fovY, aspect, nearClip, farClip);

		const float t = std::tan(fovY * 0.5f);
		glm::mat4 expectedPerspective{};
		expectedPerspective[0][0] = 1.0f / (aspect * t);
		expectedPerspective[1][1] = 1.0f / t;
		expectedPerspective[2][2] = nearClip / (farClip - nearClip);
		expectedPerspective[2][3] = -1.0f;
		expectedPerspective[3][2] = nearClip * farClip / (farClip - nearClip);
		CheckMatrix(perspective, expectedPerspective, "PerspectiveReversedZ");

		// The section's own check: z = -n gives depth 1, z = -f gives depth 0.
		const glm::vec4 atNear = perspective * glm::vec4(0.0f, 0.0f, -nearClip, 1.0f);
		const bool nearDepthIsOne = Close(DepthOf(atNear.z / atNear.w), 1.0);
		CHECK_MESSAGE(nearDepthIsOne, "the near plane must map to depth 1");
		const glm::vec4 atFar = perspective * glm::vec4(0.0f, 0.0f, -farClip, 1.0f);
		const bool farDepthIsZero = Close(DepthOf(atFar.z / atFar.w), 0.0);
		CHECK_MESSAGE(farDepthIsZero, "the far plane must map to depth 0");

		// 100 random view points: clip w = -z_view, and the shader's
		// linearisation zLinear = n * f / (d * (f - n) + n) recovers -z from
		// the depth-buffer value d.
		std::uniform_real_distribution<float> spread(-5.0f, 5.0f);
		std::uniform_real_distribution<float> viewDepth(-farClip, -nearClip);
		const glm::dmat4 perspectiveDouble = perspective;
		const double pn = nearClip;
		const double pf = farClip;
		for (int point = 0; point < 100; ++point)
		{
			const glm::vec4 viewPoint(spread(generator), spread(generator), viewDepth(generator), 1.0f);
			const glm::dvec4 clip = perspectiveDouble * glm::dvec4(viewPoint);
			const bool wIsMinusZ = Close(clip.w, -viewPoint.z);
			CHECK_MESSAGE(wIsMinusZ, "clip w must be -z_view, point " << point);
			const double d = DepthOf(clip.z / clip.w);
			const double zLinear = pn * pf / (d * (pf - pn) + pn);
			const bool roundTrips = Close(zLinear, -viewPoint.z);
			CHECK_MESSAGE(roundTrips, "the linearised depth must recover -z_view, point " << point);
		}

		// --- OrthographicReversedZ(height, aspect, n, f). ---
		const float height = 4.8f;
		const float orthoAspect = 1.5f;
		const float orthoNear = 2.0f;
		const float orthoFar = 60.0f;
		const glm::mat4 ortho = Basalt::Math::OrthographicReversedZ(height, orthoAspect, orthoNear, orthoFar);

		const float h = height * 0.5f;
		const float w = h * orthoAspect;
		glm::mat4 expectedOrtho{};
		expectedOrtho[0][0] = 1.0f / w;
		expectedOrtho[1][1] = 1.0f / h;
		expectedOrtho[2][2] = 1.0f / (orthoFar - orthoNear);
		expectedOrtho[3][2] = orthoFar / (orthoFar - orthoNear);
		expectedOrtho[3][3] = 1.0f;
		CheckMatrix(ortho, expectedOrtho, "OrthographicReversedZ(height, aspect, n, f)");

		// 100 random points of the volume: w = 1 and the linear depth
		// zLinear = f - d * (f - n) recovers -z.
		std::uniform_real_distribution<float> lateral(-w, w);
		std::uniform_real_distribution<float> vertical(-h, h);
		std::uniform_real_distribution<float> orthoViewDepth(-orthoFar, -orthoNear);
		const glm::dmat4 orthoDouble = ortho;
		const double on = orthoNear;
		const double of = orthoFar;
		for (int point = 0; point < 100; ++point)
		{
			const glm::vec4 viewPoint(lateral(generator), vertical(generator), orthoViewDepth(generator), 1.0f);
			const glm::dvec4 clip = orthoDouble * glm::dvec4(viewPoint);
			const bool wIsOne = Close(clip.w, 1.0f);
			CHECK_MESSAGE(wIsOne, "the orthographic clip w must be 1, point " << point);
			const double d = DepthOf(clip.z / clip.w);
			const double zLinear = of - d * (of - on);
			const bool roundTrips = CloseRange(zLinear, -viewPoint.z, of - on);
			CHECK_MESSAGE(roundTrips, "the linearised depth must recover -z_view, point " << point);
		}

		// --- OrthographicReversedZ(l, r, b, t, n, f). ---
		const float left = -3.0f;
		const float right = 5.0f;
		const float bottom = -2.0f;
		const float top = 4.0f;
		const float offNear = 1.5f;
		const float offFar = 80.0f;
		const glm::mat4 offCentre = Basalt::Math::OrthographicReversedZ(left, right, bottom, top, offNear, offFar);

		glm::mat4 expectedOffCentre{};
		expectedOffCentre[0][0] = 2.0f / (right - left);
		expectedOffCentre[3][0] = -(right + left) / (right - left);
		expectedOffCentre[1][1] = 2.0f / (top - bottom);
		expectedOffCentre[3][1] = -(top + bottom) / (top - bottom);
		expectedOffCentre[2][2] = 1.0f / (offFar - offNear);
		expectedOffCentre[3][2] = offFar / (offFar - offNear);
		expectedOffCentre[3][3] = 1.0f;
		CheckMatrix(offCentre, expectedOffCentre, "OrthographicReversedZ(l, r, b, t, n, f)");

		// The volume corners map to the NDC corners: NVRHI's NDC is Y-up, so
		// the bottom edge (b) is NDC y = -1 (the bottom row) and the top edge
		// (t) is y = +1, and near is depth 1, far is depth 0.
		const glm::vec4 bottomLeft = offCentre * glm::vec4(left, bottom, -offNear, 1.0f);
		const bool bottomLeftCorner =
			Close(bottomLeft.x, -1.0f) && Close(bottomLeft.y, -1.0f) && Close(DepthOf(bottomLeft.z / bottomLeft.w), 1.0);
		CHECK_MESSAGE(bottomLeftCorner, "(l, b, -n) must map to the near bottom-left NDC corner");
		const glm::vec4 topRight = offCentre * glm::vec4(right, top, -offFar, 1.0f);
		const bool topRightCorner = Close(topRight.x, 1.0f) && Close(topRight.y, 1.0f) && Close(DepthOf(topRight.z / topRight.w), 0.0);
		CHECK_MESSAGE(topRightCorner, "(r, t, -f) must map to the far top-right NDC corner");

		// 100 random points of the off-centre volume, same round trip.
		std::uniform_real_distribution<float> offX(left, right);
		std::uniform_real_distribution<float> offY(bottom, top);
		std::uniform_real_distribution<float> offViewDepth(-offFar, -offNear);
		const glm::dmat4 offCentreDouble = offCentre;
		const double offn = offNear;
		const double offf = offFar;
		for (int point = 0; point < 100; ++point)
		{
			const glm::vec4 viewPoint(offX(generator), offY(generator), offViewDepth(generator), 1.0f);
			const glm::dvec4 clip = offCentreDouble * glm::dvec4(viewPoint);
			const bool wIsOne = Close(clip.w, 1.0f);
			CHECK_MESSAGE(wIsOne, "the orthographic clip w must be 1, point " << point);
			const double d = DepthOf(clip.z / clip.w);
			const double zLinear = offf - d * (offf - offn);
			const bool roundTrips = CloseRange(zLinear, -viewPoint.z, offf - offn);
			CHECK_MESSAGE(roundTrips, "the linearised depth must recover -z_view, point " << point);
		}

		// --- LookAt is glm::lookAtRH (06-Renderer.md section 6.1.2). ---
		const glm::vec3 eye(2.0f, 3.0f, 4.0f);
		const glm::vec3 target(-1.0f, 0.5f, 0.0f);
		const glm::vec3 up(0.0f, 1.0f, 0.0f);
		const glm::mat4 lookAt = Basalt::Math::LookAt(eye, target, up);
		CheckMatrix(lookAt, glm::lookAtRH(eye, target, up), "LookAt");

		// The target sits straight ahead at the eye-target distance.
		const glm::vec4 targetInView = lookAt * glm::vec4(target, 1.0f);
		const float distance = glm::length(target - eye);
		const bool targetIsStraightAhead = Close(targetInView.x, 0.0f) && Close(targetInView.y, 0.0f) && Close(targetInView.z, -distance);
		CHECK_MESSAGE(targetIsStraightAhead, "the target must project to (0, 0, -distance) in view space");
	}
}
