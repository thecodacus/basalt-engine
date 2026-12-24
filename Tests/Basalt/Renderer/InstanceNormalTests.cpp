// The normal rows of an instance (docs/design/06-Renderer.md section 6.4.7 and
// 6.3.7): the shader rebuilds a surface normal from the three vectors the engine
// uploads by dotting each of them with the normal, so the three have to be the
// ROWS of transpose(inverse(3x3(World))) and not its columns.
//
// glm's operator[] hands out columns. Uploading the columns reassembles the
// transpose of the normal matrix, which for a rotation is its inverse, so the
// shader turns a surface's normal the opposite way and the lighting goes with it.
//
// The test does the shader's arithmetic rather than the engine's, so it fails on
// the day the two disagree again: ApplyShaderRows is ForwardLit.hlsl's transform
// of a normal written out, and ShaderRowsFromColumns is the bug, kept here so
// that every case below also proves it can fail. It needs no GPU and no scene, so
// the rule is checked on the machines that have neither.

#include "Basalt/Renderer/ShaderInterop.h"

#include <doctest.h>
#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>

using Basalt::InstanceData;

namespace
{
	constexpr float Epsilon = 1.0e-5f;

	// ForwardLit.hlsl and DepthPrepass.hlsl both turn a vector into world space
	// like this: one dot product per uploaded row.
	glm::vec3 ApplyShaderRows(const InstanceData& data, const glm::vec3& value)
	{
		return glm::vec3(glm::dot(glm::vec3(data.NormalRow0), value), glm::dot(glm::vec3(data.NormalRow1), value),
			glm::dot(glm::vec3(data.NormalRow2), value));
	}

	// What the shader has to produce: the normal matrix applied to the normal.
	// Section 6.4.7 -- the inverse transpose is what keeps a normal perpendicular
	// to the surface when the world matrix scales unevenly.
	glm::vec3 ExpectedNormal(const glm::mat4& world, const glm::vec3& normal)
	{
		return glm::transpose(glm::inverse(glm::mat3(world))) * normal;
	}

	// The bug, for the record: a world matrix's 3x3 columns uploaded in place of
	// its normal matrix's rows. Every case that claims a difference checks against
	// this rather than against a hand-computed number.
	glm::vec3 ShaderRowsFromColumns(const glm::mat4& world, const glm::vec3& normal)
	{
		const glm::mat3 columns = glm::transpose(glm::inverse(glm::mat3(world)));
		return glm::vec3(glm::dot(columns[0], normal), glm::dot(columns[1], normal), glm::dot(columns[2], normal));
	}

	InstanceData MakeInstance(const glm::mat4& world)
	{
		InstanceData data{};
		data.World = world;
		Basalt::FillInstanceNormalRows(data, world);
		return data;
	}

	// A vector with a component on all three axes: a transform that only moves one
	// of them can look right by accident.
	constexpr glm::vec3 OffAxisNormal{ 0.3f, 0.5f, 0.8f };
} // namespace

TEST_SUITE("Unit")
{
	TEST_CASE("Renderer: an instance's normal rows are the rows of the normal matrix")
	{
		// A sphere rolled a quarter turn about X, and the point of it whose
		// normal ends up facing a light above and in front. Whichever matrix the
		// engine uploads decides which half of the sphere is lit.
		const glm::mat4 rolled = glm::rotate(glm::mat4(1.0f), glm::radians(90.0f), glm::vec3(1.0f, 0.0f, 0.0f));
		const glm::vec3 towardLight = glm::normalize(glm::vec3(0.0f, 0.6f, 0.8f));
		const glm::vec3 litSideNormal = glm::transpose(glm::mat3(rolled)) * towardLight;

		const glm::vec3 turned = ApplyShaderRows(MakeInstance(rolled), litSideNormal);
		CHECK(glm::distance(turned, ExpectedNormal(rolled, litSideNormal)) < Epsilon);

		// The lit side stays toward the light...
		CHECK(glm::dot(turned, towardLight) > 0.999f);
		// ...and the columns would have put it exactly on the far side, which is
		// the pixel the bug got wrong: the same sphere, lit from the other end.
		CHECK(glm::dot(ShaderRowsFromColumns(rolled, litSideNormal), towardLight) < -0.999f);

		// All nine entries have to be right, not just the one this normal reads. The
		// columns differ on eight of the nine: X is the axis of the roll, and a
		// rotation leaves its own axis where it is whichever way it turns.
		for (int axis = 0; axis < 3; ++axis)
		{
			const glm::vec3 basis = glm::vec3(static_cast<float>(axis == 0), static_cast<float>(axis == 1), static_cast<float>(axis == 2));
			CHECK(glm::distance(ApplyShaderRows(MakeInstance(rolled), basis), ExpectedNormal(rolled, basis)) < Epsilon);
			if (axis != 0)
			{
				CHECK(glm::distance(ShaderRowsFromColumns(rolled, basis), ExpectedNormal(rolled, basis)) > Epsilon);
			}
		}
	}

	TEST_CASE("Renderer: an upright object hides the wrong rows and a rolled one cannot")
	{
		// Recorded because it is the reason the bug survived the sample games:
		// every one of them stands upright, and for an upright object the normals
		// that face the camera and the light are turned about Y alone. Both
		// matrices leave an up-facing normal exactly where it was, so the top of
		// every sphere in every sample was lit correctly by the wrong code.
		const glm::mat4 spun = glm::rotate(glm::mat4(1.0f), glm::radians(37.0f), glm::vec3(0.0f, 1.0f, 0.0f));
		const glm::vec3 up{ 0.0f, 1.0f, 0.0f };

		CHECK(glm::distance(ApplyShaderRows(MakeInstance(spun), up), up) < Epsilon);
		CHECK(glm::distance(ShaderRowsFromColumns(spun, up), up) < Epsilon);

		// Turn the same object onto its side and the two part company at once.
		const glm::mat4 toppled = glm::rotate(spun, glm::radians(90.0f), glm::vec3(1.0f, 0.0f, 0.0f));
		CHECK(glm::distance(ApplyShaderRows(MakeInstance(toppled), up), ExpectedNormal(toppled, up)) < Epsilon);
		CHECK(glm::distance(ShaderRowsFromColumns(toppled, up), ExpectedNormal(toppled, up)) > Epsilon);
	}

	TEST_CASE("Renderer: an unevenly scaled mesh keeps its normals perpendicular")
	{
		// A squashed sphere: the normal of a surface point is no longer the
		// direction the point moved, and the inverse transpose is the whole
		// reason it is in the instance at all (6.4.7).
		const glm::mat4 squashed = glm::scale(glm::mat4(1.0f), glm::vec3(4.0f, 0.25f, 1.0f));
		const glm::vec3 normal{ 0.6f, 0.0f, 0.8f };

		const InstanceData data = MakeInstance(squashed);
		const glm::vec3 turned = ApplyShaderRows(data, normal);
		CHECK(glm::distance(turned, ExpectedNormal(squashed, normal)) < Epsilon);

		// Perpendicular to the surface it came from. A tangent of the unit sphere
		// where the normal is `normal` moves by the world matrix; the normal moves
		// by the normal matrix; and the inverse transpose is exactly the machine
		// that keeps the two perpendicular after an uneven squash (6.4.7).
		const glm::vec3 surfaceNormal = glm::normalize(normal);
		const glm::vec3 tangent = glm::normalize(glm::cross(surfaceNormal, glm::vec3(0.0f, 0.0f, 1.0f)));
		CHECK(std::abs(glm::dot(ApplyShaderRows(data, surfaceNormal), glm::mat3(squashed) * tangent)) < Epsilon);

		// Scaling and turning together is the case a normal matrix exists for,
		// and the one the columns get most wrong.
		const glm::mat4 tilted = glm::rotate(squashed, glm::radians(60.0f), glm::vec3(1.0f, 0.0f, 0.0f));
		CHECK(glm::distance(ApplyShaderRows(MakeInstance(tilted), OffAxisNormal), ExpectedNormal(tilted, OffAxisNormal)) < Epsilon);
		CHECK(glm::distance(ShaderRowsFromColumns(tilted, OffAxisNormal), ExpectedNormal(tilted, OffAxisNormal)) > Epsilon);
	}

	TEST_CASE("Renderer: a collapsed instance falls back to the linear part instead of NaN")
	{
		// Section 6.4.4 rejects a non-finite world matrix before it gets here, so
		// the only way to a singular matrix is a zero scale. One degenerate object
		// gets wrong normals; NaN would spread over every pixel it touches.
		const glm::mat4 collapsed = glm::scale(glm::mat4(1.0f), glm::vec3(0.0f, 1.0f, 1.0f));
		const glm::vec3 turned = ApplyShaderRows(MakeInstance(collapsed), OffAxisNormal);
		CHECK(glm::all(glm::equal(glm::vec3(turned), turned)));
		CHECK(glm::distance(turned, glm::mat3(collapsed) * OffAxisNormal) < Epsilon);
	}
}
