#include "GltfImporter.h"

#include "Basalt/Asset/AssetSerializer.h"
#include "Basalt/Asset/Material.h"
#include "Basalt/Asset/Mesh.h"
#include "Basalt/Asset/Prefab.h"
#include "Basalt/Asset/Texture2D.h"
#include "Basalt/Core/Log.h"
#include "Basalt/Core/UUID.h"
#include "Basalt/FileSystem/FileSystem.h"
#include "Basalt/Scene/Components.h"
#include "Basalt/Scene/Scene.h"
#include "Basalt/Scene/SceneSerializer.h"
#include "ModelManifest.h"
#include "SettingsReader.h"
#include "TextureAssets.h"

#include <cgltf.h>
#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtx/matrix_decompose.hpp>
#include <meshoptimizer.h>
#include <mikktspace.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <limits>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace Basalt::Editor
{
	namespace
	{
		enum class NormalMode : uint8_t
		{
			None = 0,
			Flat = 1,
			Smooth = 2,
		};

		enum class TangentMode : uint8_t
		{
			IfMissing = 0,
			Always = 1,
		};

		// Section 4.4.1's Model row after reading it.
		struct ModelSettings
		{
			float Scale = 1.0f;
			NormalMode RecalculateNormals = NormalMode::None;
			TangentMode GenerateTangents = TangentMode::IfMissing;
			bool ImportMaterials = true;
			bool OptimizeMeshes = true;
		};

		ModelSettings ReadSettings(const Json::Document& settings, std::string_view assetPath, std::vector<std::string>& warnings)
		{
			static const std::vector<std::string_view> KnownKeys = { "Scale", "RecalculateNormals", "GenerateTangents", "ImportMaterials",
				"OptimizeMeshes" };
			const SettingsReader reader(settings, assetPath, warnings);
			reader.ReportUnknownKeys(KnownKeys);

			ModelSettings result;

			if (const std::optional<float> scale = reader.Float("Scale"); scale.has_value())
			{
				const float value = *scale;
				if (value < 0.0001f || value > 10000.0f)
				{
					reader.Warn("Scale is outside 0.0001-10000; clamped");
					result.Scale = std::clamp(value, 0.0001f, 10000.0f);
				}
				else
				{
					result.Scale = value;
				}
			}

			const std::string normals = reader.Enum("RecalculateNormals", "None");
			if (normals == "Flat")
				result.RecalculateNormals = NormalMode::Flat;
			else if (normals == "Smooth")
				result.RecalculateNormals = NormalMode::Smooth;
			else if (normals != "None")
			{
				reader.Warn("RecalculateNormals is not one of None, Flat, Smooth; the default is used");
			}

			const std::string tangents = reader.Enum("GenerateTangents", "IfMissing");
			if (tangents == "Always")
				result.GenerateTangents = TangentMode::Always;
			else if (tangents != "IfMissing")
			{
				reader.Warn("GenerateTangents is not one of IfMissing, Always; the default is used");
			}

			if (const std::optional<bool> materials = reader.Boolean("ImportMaterials"); materials.has_value())
			{
				result.ImportMaterials = *materials;
			}
			if (const std::optional<bool> optimise = reader.Boolean("OptimizeMeshes"); optimise.has_value())
			{
				result.OptimizeMeshes = *optimise;
			}
			return result;
		}

		// Section 4.4.4's name rules: `/`, `#` and `:` would break the `.meta`
		// key and the asset path, so they become underscores.
		std::string SanitiseName(std::string_view name)
		{
			std::string result(name);
			std::replace(result.begin(), result.end(), '/', '_');
			std::replace(result.begin(), result.end(), '#', '_');
			std::replace(result.begin(), result.end(), ':', '_');
			return result;
		}

		std::string NameOr(const char* name, std::string_view fallback)
		{
			if (name == nullptr || name[0] == '\0') return std::string(fallback);
			return SanitiseName(name);
		}

		// Section 4.4.4's deterministic entity UUID: a hash of the parent handle
		// and the node index, rolled into the range random UUIDs use, so a
		// re-import produces the same IDs and prefab overrides survive.
		UUID DeterministicNodeUuid(AssetHandle parent, uint32_t nodeIndex)
		{
			alignas(uint64_t) uint8_t buffer[16] = {};
			const uint64_t parentValue = parent.GetValue();
			std::memcpy(buffer, &parentValue, sizeof(parentValue));
			std::memcpy(buffer + 8, "node", 5);
			std::memcpy(buffer + 12, &nodeIndex, sizeof(nodeIndex));
			const uint64_t hash = FileSystem::HashBytes(std::span(buffer, sizeof(buffer)));
			constexpr uint64_t lowerBound = BuiltinHandleLimit;
			constexpr uint64_t upperBound = 0x7FFFFFFFFFFFFFFFULL;
			return UUID(lowerBound + (hash % (upperBound - lowerBound + 1)));
		}

		// One glTF primitive as the vertex data of one submesh, before the mesh
		// concatenation.
		struct PrimitiveGeometry
		{
			std::vector<glm::vec3> Positions;
			std::vector<VertexAttributes> Attributes;
			std::vector<uint32_t> Indices;
			// The material index this primitive names, or -1.
			int MaterialIndex = -1;
			bool HasNormalMap = false;
			bool HasUv = false;
			bool HasTangent = false;
			bool HasNormal = false;
			// mikktspace writes here; the result is copied into Attributes.
			std::vector<glm::vec4> Tangents;
			// Section 4.4.4: a Warn when the material uses a texture but the
			// primitive has no UVs.
			bool MissingUvWarning = false;
			bool HasAnyTexture = false;
		};

		// mikktspace walks triangles through these callbacks. The mesh stays
		// indexed, so a face reads its three vertices through the index buffer;
		// the results are written back per face-vertex and gathered into the
		// per-vertex array afterwards.
		struct MikkContext
		{
			const std::vector<glm::vec3>* Positions;
			const std::vector<VertexAttributes>* Attributes;
			const std::vector<uint32_t>* Indices;
			std::vector<glm::vec4>* Tangents;
		};

		int MikkGetNumFaces(const SMikkTSpaceContext* context)
		{
			const auto* meshData = static_cast<const MikkContext*>(context->m_pUserData);
			return static_cast<int>(meshData->Indices->size() / 3);
		}

		int MikkGetNumVerticesOfFace(const SMikkTSpaceContext*, const int)
		{
			return 3;
		}

		// The index of the vertex a face-vertex reads. A primitive that shares no
		// vertices with another keeps its own, and an out-of-range index is
		// clamped so a broken file cannot read past the arrays.
		uint32_t MikkVertexIndex(const MikkContext* meshData, int face, int vertex)
		{
			const size_t faceVertex = static_cast<size_t>(face) * 3 + static_cast<size_t>(vertex);
			if (faceVertex < meshData->Indices->size()) return (*meshData->Indices)[faceVertex];
			const size_t last = meshData->Indices->empty() ? 0 : meshData->Indices->back();
			const size_t limit = std::min(meshData->Positions->size(), static_cast<size_t>(last) + 1);
			return limit == 0 ? 0 : static_cast<uint32_t>(limit - 1);
		}

		void MikkGetPosition(const SMikkTSpaceContext* context, float out[3], const int face, const int vertex)
		{
			const auto* meshData = static_cast<const MikkContext*>(context->m_pUserData);
			const glm::vec3 position = (*meshData->Positions)[MikkVertexIndex(meshData, face, vertex)];
			out[0] = position.x;
			out[1] = position.y;
			out[2] = position.z;
		}

		void MikkGetNormal(const SMikkTSpaceContext* context, float out[3], const int face, const int vertex)
		{
			const auto* meshData = static_cast<const MikkContext*>(context->m_pUserData);
			const glm::vec3 normal = (*meshData->Attributes)[MikkVertexIndex(meshData, face, vertex)].Normal;
			out[0] = normal.x;
			out[1] = normal.y;
			out[2] = normal.z;
		}

		void MikkGetTexCoord(const SMikkTSpaceContext* context, float out[2], const int face, const int vertex)
		{
			const auto* meshData = static_cast<const MikkContext*>(context->m_pUserData);
			const glm::vec2 uv = (*meshData->Attributes)[MikkVertexIndex(meshData, face, vertex)].UV0;
			out[0] = uv.x;
			out[1] = uv.y;
		}

		// mikktspace's sign is the negative of the `w` a glTF file ships: an
		// exporter builds its UVs with the image's top-left origin, which flips the
		// handedness. Storing `-sign` is what makes a primitive imported with
		// GenerateTangents = Always carry the tangents it already had, which is
		// what section 4.4.4 asks for and what NormalTangentMirrorTest measures.
		// NOTE (M5): the renderer's normal-map sampling has to agree with this
		// sign; the golden images are what will show it.
		void MikkSetTSpaceBasic(
			const SMikkTSpaceContext* context, const float tangent[3], const float sign, const int face, const int vertex)
		{
			auto* meshData = static_cast<MikkContext*>(context->m_pUserData);
			glm::vec4& target = (*meshData->Tangents)[MikkVertexIndex(meshData, face, vertex)];
			target = glm::vec4(tangent[0], tangent[1], tangent[2], sign < 0.0f ? 1.0f : -1.0f);
		}

		// The Frisvad (2012) orthonormal basis: a tangent built from the normal
		// alone, used when a primitive has no UVs for mikktspace.
		glm::vec4 FrisvadBasis(const glm::vec3& sourceNormal)
		{
			const glm::vec3 normal = glm::normalize(sourceNormal);
			// The axis the normal is closest to is the one its cross product is
			// longest against.
			glm::vec3 reference = std::abs(normal.x) <= std::abs(normal.y) && std::abs(normal.x) <= std::abs(normal.z)
				? glm::vec3(1.0f, 0.0f, 0.0f)
				: (std::abs(normal.y) <= std::abs(normal.z) ? glm::vec3(0.0f, 1.0f, 0.0f) : glm::vec3(0.0f, 0.0f, 1.0f));
			glm::vec3 tangent = glm::cross(normal, reference);
			if (glm::length(tangent) < 1.0e-4f) tangent = glm::cross(normal, glm::vec3(0.0f, 0.0f, 1.0f));
			return glm::vec4(glm::normalize(tangent), 1.0f);
		}

		void BuildMikkTSpaceTangents(PrimitiveGeometry& geometry)
		{
			MikkContext context{};
			context.Positions = &geometry.Positions;
			context.Attributes = &geometry.Attributes;
			context.Indices = &geometry.Indices;
			context.Tangents = &geometry.Tangents;

			SMikkTSpaceInterface mikkInterface{};
			mikkInterface.m_getNumFaces = &MikkGetNumFaces;
			mikkInterface.m_getNumVerticesOfFace = &MikkGetNumVerticesOfFace;
			mikkInterface.m_getPosition = &MikkGetPosition;
			mikkInterface.m_getNormal = &MikkGetNormal;
			mikkInterface.m_getTexCoord = &MikkGetTexCoord;
			mikkInterface.m_setTSpaceBasic = &MikkSetTSpaceBasic;
			mikkInterface.m_setTSpace = nullptr;

			SMikkTSpaceContext mikkContext{};
			mikkContext.m_pInterface = &mikkInterface;
			mikkContext.m_pUserData = &context;
			(void)genTangSpaceDefault(&mikkContext);
		}

		// Section 4.4.4: mikktspace, unless the primitive has no UVs, in which case
		// the Frisvad basis is used with a Warn. A primitive whose material needs no
		// tangents keeps the (1,0,0,1) default.
		void ApplyTangents(PrimitiveGeometry& geometry, const ModelSettings& settings, const std::string& primitiveName,
			std::vector<std::string>& warnings)
		{
			const bool needsTangents = geometry.HasNormalMap || settings.GenerateTangents == TangentMode::Always;
			if (!needsTangents || geometry.HasTangent) return;

			if (!geometry.HasUv)
			{
				warnings.push_back(primitiveName + " has no TEXCOORD_0; its tangents are built from the normal");
				for (VertexAttributes& attribute : geometry.Attributes)
					attribute.Tangent = FrisvadBasis(attribute.Normal);
				return;
			}

			geometry.Tangents.assign(geometry.Positions.size(), glm::vec4(0.0f, 0.0f, 0.0f, 1.0f));
			BuildMikkTSpaceTangents(geometry);
			for (size_t index = 0; index < geometry.Attributes.size(); ++index)
			{
				const glm::vec4& tangent = geometry.Tangents[index];
				if (glm::length(glm::vec3(tangent)) < 1.0e-6f)
				{
					// A vertex no triangle reached keeps the normal basis.
					geometry.Attributes[index].Tangent = FrisvadBasis(geometry.Attributes[index].Normal);
					continue;
				}
				geometry.Attributes[index].Tangent = glm::vec4(glm::normalize(glm::vec3(tangent)), tangent.w);
			}
			geometry.Tangents.clear();
			geometry.Tangents.shrink_to_fit();
		}

		// Section 4.4.4's OptimizeMeshes, per primitive. The vertices live in two
		// streams, so the remap form of meshoptimizer is used for both.
		void OptimizePrimitive(PrimitiveGeometry& geometry)
		{
			if (geometry.Indices.empty() || geometry.Positions.empty()) return;

			std::vector<uint32_t> cacheOrder(geometry.Indices.size());
			meshopt_optimizeVertexCache(cacheOrder.data(), geometry.Indices.data(), geometry.Indices.size(), geometry.Positions.size());
			geometry.Indices = std::move(cacheOrder);

			std::vector<uint32_t> remap(geometry.Positions.size());
			const size_t uniqueCount =
				meshopt_optimizeVertexFetchRemap(remap.data(), geometry.Indices.data(), geometry.Indices.size(), geometry.Positions.size());

			std::vector<uint32_t> indices(geometry.Indices.size());
			meshopt_remapIndexBuffer(indices.data(), geometry.Indices.data(), geometry.Indices.size(), remap.data());
			geometry.Indices = std::move(indices);

			std::vector<glm::vec3> positions(uniqueCount);
			meshopt_remapVertexBuffer(
				positions.data(), geometry.Positions.data(), geometry.Positions.size(), sizeof(glm::vec3), remap.data());
			geometry.Positions = std::move(positions);

			std::vector<VertexAttributes> attributes(uniqueCount);
			meshopt_remapVertexBuffer(
				attributes.data(), geometry.Attributes.data(), geometry.Attributes.size(), sizeof(VertexAttributes), remap.data());
			geometry.Attributes = std::move(attributes);
		}

		// Section 4.4.4's RecalculateNormals = Flat: the primitive is de-indexed
		// and every triangle gets its face normal, as the glTF spec requires.
		void FlattenNormals(PrimitiveGeometry& geometry)
		{
			std::vector<glm::vec3> positions;
			std::vector<VertexAttributes> attributes;
			std::vector<uint32_t> indices;
			positions.reserve(geometry.Indices.size());
			attributes.reserve(geometry.Indices.size());
			indices.reserve(geometry.Indices.size());
			for (size_t index = 0; index + 2 < geometry.Indices.size(); index += 3)
			{
				const uint32_t first = geometry.Indices[index];
				const uint32_t second = geometry.Indices[index + 1];
				const uint32_t third = geometry.Indices[index + 2];
				const glm::vec3 faceNormal = glm::normalize(glm::cross(
					geometry.Positions[second] - geometry.Positions[first], geometry.Positions[third] - geometry.Positions[first]));
				const uint32_t order[3] = { first, second, third };
				for (const uint32_t source : order)
				{
					positions.push_back(geometry.Positions[source]);
					VertexAttributes attribute = geometry.Attributes[source];
					attribute.Normal = faceNormal;
					attributes.push_back(attribute);
					indices.push_back(static_cast<uint32_t>(indices.size()));
				}
			}
			geometry.Positions = std::move(positions);
			geometry.Attributes = std::move(attributes);
			geometry.Indices = std::move(indices);
		}

		// RecalculateNormals = Smooth: the area-weighted average of the face
		// normals of every triangle that uses the vertex.
		void SmoothNormals(PrimitiveGeometry& geometry)
		{
			std::vector<glm::vec3> sums(geometry.Positions.size(), glm::vec3(0.0f));
			for (size_t index = 0; index + 2 < geometry.Indices.size(); index += 3)
			{
				const uint32_t order[3] = { geometry.Indices[index], geometry.Indices[index + 1], geometry.Indices[index + 2] };
				const glm::vec3 edgeA = geometry.Positions[order[1]] - geometry.Positions[order[0]];
				const glm::vec3 edgeB = geometry.Positions[order[2]] - geometry.Positions[order[0]];
				const glm::vec3 face = glm::cross(edgeA, edgeB); // twice the area
				for (const uint32_t vertex : order)
					sums[vertex] += face;
			}
			for (size_t index = 0; index < geometry.Attributes.size(); ++index)
			{
				const float length = glm::length(sums[index]);
				if (length > 0.0f) geometry.Attributes[index].Normal = sums[index] / length;
			}
		}

		// TRIANGLE_STRIP alternates the winding of odd triangles; TRIANGLE_FAN
		// emits (0, i, i+1). Both become triangle lists.
		std::vector<uint32_t> ConvertToLists(const cgltf_primitive* primitive, const std::vector<uint32_t>& source)
		{
			std::vector<uint32_t> result;
			if (primitive->type == cgltf_primitive_type_triangle_strip)
			{
				result.reserve(source.size());
				for (size_t index = 0; index + 2 < source.size(); index += 3)
				{
					const uint32_t first = source[index];
					const uint32_t second = source[index + 1];
					const uint32_t third = source[index + 2];
					if ((index / 3) % 2 == 0)
					{
						result.insert(result.end(), { first, second, third });
					}
					else
					{
						result.insert(result.end(), { third, second, first });
					}
				}
				return result;
			}
			result.reserve(source.size() / 3 * 9);
			for (size_t index = 1; index + 1 < source.size(); ++index)
			{
				result.insert(result.end(), { source[0], source[index], source[index + 1] });
			}
			return result;
		}

		std::vector<uint32_t> ReadIndices(const cgltf_accessor* accessor)
		{
			const size_t count = accessor->count;
			std::vector<uint32_t> indices(count);
			if (count == 0) return indices;
			cgltf_accessor_unpack_indices(accessor, indices.data(), sizeof(uint32_t), count);
			return indices;
		}

		std::vector<float> ReadFloats(const cgltf_accessor* accessor, uint32_t components)
		{
			std::vector<float> values(accessor->count * components);
			if (accessor->count == 0) return values;
			cgltf_accessor_unpack_floats(accessor, values.data(), values.size());
			return values;
		}

		const cgltf_attribute* FindAttribute(const cgltf_primitive* primitive, cgltf_attribute_type type, cgltf_int index)
		{
			for (cgltf_size i = 0; i < primitive->attributes_count; ++i)
			{
				const cgltf_attribute& attribute = primitive->attributes[i];
				if (attribute.type == type && attribute.index == index) return &attribute;
			}
			return nullptr;
		}

		AABB BoundsOf(const std::vector<glm::vec3>& positions, uint32_t offset, uint32_t count)
		{
			AABB bounds;
			bounds.Min = glm::vec3(std::numeric_limits<float>::max());
			bounds.Max = glm::vec3(std::numeric_limits<float>::lowest());
			for (uint32_t index = offset; index < offset + count && index < positions.size(); ++index)
			{
				bounds.Min = glm::min(bounds.Min, positions[index]);
				bounds.Max = glm::max(bounds.Max, positions[index]);
			}
			if (offset + count > positions.size() || count == 0)
			{
				bounds.Min = glm::vec3(0.0f);
				bounds.Max = glm::vec3(0.0f);
			}
			return bounds;
		}

		// Section 4.4's name rules for a sub-asset key, and the handles of
		// section 4.4.4's last paragraph: a key the `.meta` already has keeps its
		// handle, a new key gets a fresh UUID, and a repeat gets `_n`.
		struct KeyedName
		{
			std::string Name;
			std::string Key;
			AssetHandle Handle = AssetHandle(0);
		};

		void AssignKeys(std::vector<KeyedName>& names, std::string_view tag, const std::map<std::string, AssetHandle>& existing)
		{
			std::map<std::string, uint32_t> seen;
			for (KeyedName& name : names)
			{
				uint32_t repeat = 0;
				std::string candidate = name.Name;
				while (seen.contains(std::string(tag) + ":" + candidate))
				{
					candidate = name.Name + "_" + std::to_string(++repeat);
				}
				seen[candidate] = repeat;
				name.Key = std::string(tag) + ":" + candidate;
				if (const auto found = existing.find(name.Key); found != existing.end())
				{
					name.Handle = found->second;
				}
				else
				{
					name.Handle = UUID();
				}
				name.Name = candidate;
			}
		}

		const char* CgltfResultName(cgltf_result result)
		{
			switch (result)
			{
				case cgltf_result_success:
					return "success";
				case cgltf_result_data_too_short:
					return "data too short";
				case cgltf_result_unknown_format:
					return "unknown format";
				case cgltf_result_invalid_json:
					return "invalid json";
				case cgltf_result_invalid_gltf:
					return "invalid gltf";
				case cgltf_result_invalid_options:
					return "invalid options";
				case cgltf_result_file_not_found:
					return "file not found";
				case cgltf_result_io_error:
					return "io error";
				case cgltf_result_out_of_memory:
					return "out of memory";
				case cgltf_result_legacy_gltf:
					return "legacy gltf";
				default:
					return "unknown";
			}
		}

		// Section 4.4.4 step 2: the three extensions the importer implements.
		bool IsSupportedExtension(const char* name)
		{
			if (name == nullptr) return false;
			return std::strcmp(name, "KHR_materials_emissive_strength") == 0 || std::strcmp(name, "KHR_texture_transform") == 0 ||
				std::strcmp(name, "KHR_materials_unlit") == 0;
		}

		// Section 4.4.4 step 3: everything the importer ignores, one Warn per
		// category.
		void ReportIgnoredFeatures(const cgltf_data* data, std::string_view assetPath, std::vector<std::string>& warnings)
		{
			const std::string path(assetPath);
			if (data->cameras_count > 0) warnings.push_back(path + ": cameras are ignored");
			if (data->skins_count > 0) warnings.push_back(path + ": skins are ignored");
			if (data->animations_count > 0) warnings.push_back(path + ": animations are ignored");
			for (cgltf_size index = 0; index < data->extensions_used_count; ++index)
			{
				const char* name = data->extensions_used[index];
				if (name != nullptr && std::strcmp(name, "KHR_lights_punctual") == 0)
				{
					warnings.push_back(std::string(path) + ": KHR_lights_punctual is ignored");
					break;
				}
			}
			bool morphTargets = false;
			bool vertexAttributes = false;
			for (cgltf_size meshIndex = 0; meshIndex < data->meshes_count && !vertexAttributes; ++meshIndex)
			{
				const cgltf_mesh& mesh = data->meshes[meshIndex];
				if (mesh.target_names_count > 0) morphTargets = true;
				for (cgltf_size primitive = 0; primitive < mesh.primitives_count; ++primitive)
				{
					const cgltf_primitive& prim = mesh.primitives[primitive];
					if (prim.targets_count > 0) morphTargets = true;
					for (cgltf_size attribute = 0; attribute < prim.attributes_count; ++attribute)
					{
						const cgltf_attribute& item = prim.attributes[attribute];
						if (item.type == cgltf_attribute_type_color || item.type == cgltf_attribute_type_joints ||
							item.type == cgltf_attribute_type_weights || (item.type == cgltf_attribute_type_texcoord && item.index > 0))
						{
							vertexAttributes = true;
						}
					}
				}
			}
			if (morphTargets) warnings.push_back(std::string(path) + ": morph targets are ignored");
			if (vertexAttributes)
				warnings.push_back(std::string(path) + ": COLOR_n, JOINTS_n, WEIGHTS_n and TEXCOORD_1 and higher are ignored");
		}

		// The image bytes of a glTF image: a buffer view (a GLB or an embedded
		// buffer), a base64 data URI, or a file next to the glTF.
		Result<std::vector<uint8_t>> ReadImageBytes(const cgltf_image& image, const std::filesystem::path& sourcePath)
		{
			if (image.buffer_view != nullptr)
			{
				const uint8_t* bytes = cgltf_buffer_view_data(image.buffer_view);
				if (bytes == nullptr) return MakeError(ErrorCode::CorruptAsset, "an image buffer view holds no data");
				return std::vector<uint8_t>(bytes, bytes + image.buffer_view->size);
			}
			if (image.uri == nullptr) return MakeError(ErrorCode::CorruptAsset, "an image has no data");

			const std::string uri(image.uri);
			if (uri.starts_with("data:"))
			{
				const std::string::size_type comma = uri.find(',');
				if (comma == std::string::npos) return MakeError(ErrorCode::CorruptAsset, "a data URI has no comma");
				void* decoded = nullptr;
				cgltf_size size = 0;
				const cgltf_options options = {};
				if (cgltf_load_buffer_base64(&options, uri.size() - comma - 1, uri.c_str() + comma + 1, &decoded) != cgltf_result_success)
				{
					return MakeError(ErrorCode::CorruptAsset, "a data URI is not base64");
				}
				// cgltf allocates with malloc and hands the pointer over, so it is
				// taken into a unique_ptr with free as its deleter.
				const std::unique_ptr<void, void (*)(void*)> owned(decoded, &std::free);
				std::vector<uint8_t> bytes(static_cast<size_t>(size));
				std::memcpy(bytes.data(), owned.get(), bytes.size());
				return bytes;
			}

			// A file beside the glTF. The URI is percent-encoded; cgltf decodes it
			// in place, so the copy is what it works on.
			std::vector<char> decoded(uri.begin(), uri.end());
			decoded.push_back('\0');
			cgltf_decode_uri(decoded.data());
			const std::string decodedUri(decoded.data());
			const std::filesystem::path relative = FileSystem::FromUtf8(decodedUri);
			const Result<std::vector<uint8_t>> bytes = FileSystem::ReadBytes(sourcePath.parent_path() / relative);
			if (bytes.IsError()) return MakeError(bytes.GetError().Code, "the image '{}' cannot be read", uri);
			return bytes.GetValue();
		}

		// PNG or JPEG only (section 4.4.4): anything else leaves the material slot
		// at its default.
		bool IsSupportedImage(const cgltf_image& image)
		{
			const std::string mime(image.mime_type != nullptr ? image.mime_type : "");
			if (mime == "image/png") return true;
			if (mime == "image/jpeg") return true;
			if (image.uri != nullptr)
			{
				const std::string uri(image.uri);
				if (uri.starts_with("data:image/png") || uri.starts_with("data:image/jpg") || uri.starts_with("data:image/jpeg"))
					return true;
				const std::filesystem::path path(uri);
				const std::string extension = FileSystem::ToUtf8(path.extension());
				return extension == ".png" || extension == ".jpg" || extension == ".jpeg";
			}
			return false;
		}

		// glTF 2.0 section 4.9 makes every key of a sampler optional, and cgltf stores an
		// omitted one as `cgltf_filter_type_undefined`, which is not a value the
		// specification defines. Section 4.4.4's mapping asks for the defaults instead:
		// magFilter LINEAR, minFilter NEAREST_MIPMAP_LINEAR, REPEAT on both wraps. Reading
		// cgltf's zero as "not one of the *_MIPMAP_* values" built a one-level image for
		// every file whose sampler says nothing, which is most of the Khronos sample
		// models (NOTE at the sampler mapping of section 4.4.4).
		cgltf_filter_type MagnificationFilterOf(cgltf_filter_type value)
		{
			return value == cgltf_filter_type_undefined ? cgltf_filter_type_linear : value;
		}

		cgltf_filter_type MinificationFilterOf(cgltf_filter_type value)
		{
			return value == cgltf_filter_type_undefined ? cgltf_filter_type_nearest_mipmap_linear : value;
		}

		// The wrap enumeration has no "undefined" member, so the zero cgltf leaves behind
		// is compared as the number it is.
		cgltf_wrap_mode WrapOf(cgltf_wrap_mode value)
		{
			return static_cast<int>(value) == 0 ? cgltf_wrap_mode_repeat : value;
		}

		// Section 4.4.4's sampler mapping.
		SamplerSettings SamplerOf(const cgltf_data* data, int samplerIndex, bool* generateMips)
		{
			SamplerSettings sampler;
			// A texture view with no sampler takes the same defaults, and so does one
			// whose index is out of range.
			const cgltf_sampler* source =
				samplerIndex >= 0 && samplerIndex < static_cast<int>(data->samplers_count) ? &data->samplers[samplerIndex] : nullptr;
			const cgltf_filter_type mag = source != nullptr ? MagnificationFilterOf(source->mag_filter) : cgltf_filter_type_linear;
			const cgltf_filter_type min =
				source != nullptr ? MinificationFilterOf(source->min_filter) : cgltf_filter_type_nearest_mipmap_linear;
			sampler.Filter = mag == cgltf_filter_type_nearest ? TextureFilter::Nearest : TextureFilter::Anisotropic;
			*generateMips = min == cgltf_filter_type_nearest_mipmap_nearest || min == cgltf_filter_type_linear_mipmap_nearest ||
				min == cgltf_filter_type_nearest_mipmap_linear || min == cgltf_filter_type_linear_mipmap_linear;
			const auto addressOf = [](cgltf_wrap_mode mode)
			{
				if (mode == cgltf_wrap_mode_clamp_to_edge) return TextureWrap::ClampToEdge;
				if (mode == cgltf_wrap_mode_mirrored_repeat) return TextureWrap::MirroredRepeat;
				return TextureWrap::Repeat;
			};
			sampler.WrapU = addressOf(source != nullptr ? WrapOf(source->wrap_s) : cgltf_wrap_mode_repeat);
			sampler.WrapV = addressOf(source != nullptr ? WrapOf(source->wrap_t) : cgltf_wrap_mode_repeat);
			return sampler;
		}

		// The glTF default of a texture view's scale is 1, and the parser only
		// fills it in when the extension data is there.
		float ScaleOf(const cgltf_texture_view& view)
		{
			return view.texture != nullptr ? view.scale : 1.0f;
		}

		bool MaterialUsesTexture(const cgltf_data* data, const cgltf_material* material)
		{
			if (material == nullptr) return false;
			(void)data;
			const cgltf_texture_view views[5] = { material->pbr_metallic_roughness.base_color_texture,
				material->pbr_metallic_roughness.metallic_roughness_texture, material->normal_texture, material->occlusion_texture,
				material->emissive_texture };
			for (const cgltf_texture_view& view : views)
			{
				if (view.texture != nullptr && view.texture->image != nullptr) return true;
			}
			return false;
		}

		// Section 4.4.4's mesh table for one primitive. Returns false when the
		// primitive is skipped, which is reported through `warnings`.
		bool BuildPrimitive(const cgltf_data* data, const cgltf_primitive& primitive, const std::string& meshName, size_t primitiveIndex,
			const ModelSettings& settings, PrimitiveGeometry& out, std::string& reason)
		{
			const cgltf_attribute* positionAttribute = FindAttribute(&primitive, cgltf_attribute_type_position, 0);
			if (positionAttribute == nullptr)
			{
				reason = "Primitive " + meshName + "/" + std::to_string(primitiveIndex) + " has no POSITION";
				return false;
			}
			const std::vector<float> rawPositions = ReadFloats(positionAttribute->data, 3);
			const size_t vertexCount = positionAttribute->data->count;
			out.Positions.resize(vertexCount);
			for (size_t index = 0; index < vertexCount; ++index)
			{
				out.Positions[index] =
					glm::vec3(rawPositions[index * 3], rawPositions[index * 3 + 1], rawPositions[index * 3 + 2]) * settings.Scale;
			}

			out.Attributes.resize(vertexCount);
			for (VertexAttributes& attribute : out.Attributes)
			{
				attribute.Normal = glm::vec3(0.0f, 0.0f, 1.0f);
				attribute.Tangent = glm::vec4(1.0f, 0.0f, 0.0f, 1.0f);
				attribute.UV0 = glm::vec2(0.0f);
			}

			const cgltf_attribute* normalAttribute = FindAttribute(&primitive, cgltf_attribute_type_normal, 0);
			if (normalAttribute != nullptr)
			{
				out.HasNormal = true;
				const std::vector<float> normals = ReadFloats(normalAttribute->data, 3);
				for (size_t index = 0; index < vertexCount; ++index)
				{
					out.Attributes[index].Normal =
						glm::normalize(glm::vec3(normals[index * 3], normals[index * 3 + 1], normals[index * 3 + 2]));
				}
			}

			const cgltf_attribute* uvAttribute = FindAttribute(&primitive, cgltf_attribute_type_texcoord, 0);
			if (uvAttribute != nullptr)
			{
				out.HasUv = true;
				out.HasAnyTexture = MaterialUsesTexture(data, primitive.material);
				const std::vector<float> uvs = ReadFloats(uvAttribute->data, 2);
				for (size_t index = 0; index < vertexCount; ++index)
				{
					out.Attributes[index].UV0 = glm::vec2(uvs[index * 2], uvs[index * 2 + 1]);
				}
			}

			const cgltf_attribute* tangentAttribute = FindAttribute(&primitive, cgltf_attribute_type_tangent, 0);
			if (tangentAttribute != nullptr)
			{
				out.HasTangent = true;
				const std::vector<float> tangents = ReadFloats(tangentAttribute->data, 4);
				for (size_t index = 0; index < vertexCount; ++index)
				{
					// Section 4.4.4: `w` is the bitangent sign, so its magnitude
					// carries no information.
					const float sign = tangents[index * 4 + 3] < 0.0f ? -1.0f : 1.0f;
					out.Attributes[index].Tangent = glm::vec4(tangents[index * 4], tangents[index * 4 + 1], tangents[index * 4 + 2], sign);
				}
			}

			if (primitive.indices != nullptr)
			{
				out.Indices = ReadIndices(primitive.indices);
			}
			else
			{
				out.Indices.resize(vertexCount);
				for (size_t index = 0; index < vertexCount; ++index)
					out.Indices[index] = static_cast<uint32_t>(index);
			}
			if (primitive.type != cgltf_primitive_type_triangles)
			{
				out.Indices = ConvertToLists(&primitive, out.Indices);
			}

			out.MaterialIndex = primitive.material != nullptr ? static_cast<int>(primitive.material - data->materials) : -1;
			out.HasNormalMap = primitive.material != nullptr && primitive.material->normal_texture.texture != nullptr;
			out.MissingUvWarning = !out.HasUv && out.HasAnyTexture;
			return true;
		}

		// The image's file stem when it has no name, else `Image_<i>`.
		std::string ImageStemName(const cgltf_image& image, size_t imageIndex)
		{
			if (image.uri != nullptr && !std::string(image.uri).starts_with("data:"))
			{
				const std::filesystem::path path(FileSystem::FromUtf8(image.uri));
				if (!path.stem().empty()) return SanitiseName(path.stem().generic_string());
			}
			return "Image_" + std::to_string(imageIndex);
		}

		// Section 4.4.4's texture table: one plan per distinct
		// (image, colour space, sampler) triple used by an imported material.
		struct TexturePlan
		{
			size_t ImageIndex = 0;
			int SamplerIndex = -1;
			TextureUsage Usage = TextureUsage::Color;
			std::string Name;
			std::string Key;
			AssetHandle Handle = AssetHandle(0);
			// KTX2, WebP and anything stb cannot read: no sub-asset, and the
			// material slot stays at its default.
			bool Skipped = false;
		};

		int SamplerIndexOf(const cgltf_data* data, const cgltf_texture_view& view)
		{
			if (view.texture == nullptr || view.texture->sampler == nullptr) return -1;
			return static_cast<int>(view.texture->sampler - data->samplers);
		}

		// The triples of every imported material, in the order the materials and
		// their slots appear.
		void PlanTextures(const cgltf_data* data, const std::set<const cgltf_mesh*>& importedMeshes, std::vector<TexturePlan>& plans,
			std::map<std::string, size_t>& tripleToPlan, std::vector<std::string>& warnings)
		{
			const auto tripleKey = [](size_t image, int sampler, TextureUsage usage)
			{ return std::to_string(image) + "|" + (usage == TextureUsage::Color ? "srgb" : "linear") + "|" + std::to_string(sampler); };

			std::set<const cgltf_material*> materials;
			for (const cgltf_mesh& mesh : std::span(data->meshes, data->meshes_count))
			{
				if (!importedMeshes.contains(&mesh)) continue;
				for (cgltf_size index = 0; index < mesh.primitives_count; ++index)
				{
					if (mesh.primitives[index].material != nullptr) materials.insert(mesh.primitives[index].material);
				}
			}

			for (const cgltf_material& material : std::span(data->materials, data->materials_count))
			{
				if (!materials.contains(&material)) continue;
				const cgltf_texture_view views[5] = { material.pbr_metallic_roughness.base_color_texture,
					material.pbr_metallic_roughness.metallic_roughness_texture, material.normal_texture, material.occlusion_texture,
					material.emissive_texture };
				const TextureUsage usages[5] = { TextureUsage::Color, TextureUsage::Data, TextureUsage::NormalMap, TextureUsage::Data,
					TextureUsage::Color };
				for (size_t slot = 0; slot < 5; ++slot)
				{
					const cgltf_texture_view& view = views[slot];
					if (view.texture == nullptr) continue;
					if (view.texcoord != 0)
						warnings.push_back("a texture uses texCoord " + std::to_string(view.texcoord) + "; UV0 is used");
					cgltf_image& image = *view.texture->image;
					const size_t imageIndex = static_cast<size_t>(&image - data->images);
					const int samplerIndex = SamplerIndexOf(data, view);
					const std::string key = tripleKey(imageIndex, samplerIndex, usages[slot]);
					if (tripleToPlan.contains(key)) continue;

					TexturePlan plan;
					plan.ImageIndex = imageIndex;
					plan.SamplerIndex = samplerIndex;
					plan.Usage = usages[slot];
					plan.Skipped = !IsSupportedImage(image);
					if (plan.Skipped)
					{
						const std::string mime(image.mime_type != nullptr ? image.mime_type : "unknown");
						warnings.push_back("image " + std::to_string(imageIndex) + " is " + mime + "; only PNG and JPEG are imported");
						tripleToPlan.emplace(key, plans.size());
						plans.push_back(plan);
						continue;
					}
					plan.Name = NameOr(image.name, ImageStemName(image, imageIndex));
					tripleToPlan.emplace(key, plans.size());
					plans.push_back(plan);
				}
			}
		}

		// Section 4.4.4's texture key suffixes: `:Linear` when the same image is
		// also used as colour data, `:S<index>` when one image and colour space
		// appear with two samplers.
		void AssignTextureKeys(std::vector<TexturePlan>& plans, const std::map<std::string, AssetHandle>& existing)
		{
			std::set<size_t> colourImages;
			for (const TexturePlan& plan : plans)
			{
				if (plan.Usage == TextureUsage::Color) colourImages.insert(plan.ImageIndex);
			}
			std::map<std::pair<size_t, TextureUsage>, std::set<int>> samplersPerUse;
			for (const TexturePlan& plan : plans)
			{
				samplersPerUse[{ plan.ImageIndex, plan.Usage }].insert(plan.SamplerIndex);
			}

			std::vector<KeyedName> names;
			names.reserve(plans.size());
			for (const TexturePlan& plan : plans)
			{
				KeyedName name;
				name.Name = plan.Name;
				names.push_back(name);
			}
			AssignKeys(names, SubAssetKeyTag(AssetType::Texture2D), existing);

			for (size_t index = 0; index < plans.size(); ++index)
			{
				TexturePlan& plan = plans[index];
				if (plan.Skipped) continue;
				std::string name = names[index].Name;
				if (plan.Usage != TextureUsage::Color && colourImages.contains(plan.ImageIndex)) name += ":Linear";
				if (samplersPerUse[{ plan.ImageIndex, plan.Usage }].size() > 1) name += ":S" + std::to_string(plan.SamplerIndex);
				plan.Key = std::string{ SubAssetKeyTag(AssetType::Texture2D) } + ":" + name;
				plan.Handle = names[index].Handle;
				plan.Name = name;
			}
		}

		// One texture sub-asset's blob: decode the image and build the chain with
		// the sampler the glTF file named.
		Result<std::vector<uint8_t>> BuildTextureBlobForPlan(
			const cgltf_data* data, const TexturePlan& plan, const std::filesystem::path& sourcePath, const ImportContext& context)
		{
			const cgltf_image& image = data->images[plan.ImageIndex];
			const Result<std::vector<uint8_t>> bytes = ReadImageBytes(image, sourcePath);
			if (bytes.IsError()) return MakeError(bytes.GetError().Code, "{}", bytes.GetError().Message);

			const Result<DecodedImage> decoded = DecodeImage(bytes.GetValue(), plan.Usage);
			if (decoded.IsError()) return MakeError(decoded.GetError().Code, "{}", decoded.GetError().Message);

			bool generateMips = true;
			const SamplerSettings sampler = SamplerOf(data, plan.SamplerIndex, &generateMips);

			TextureBuildOptions options;
			options.GenerateMips = generateMips;
			// Section 4.4.4: the other texture settings are the Texture
			// importer's defaults.
			options.MaxSize = 4096;
			options.Sampler = sampler;
			options.CancelRequested = context.CancelRequested;
			return BuildTextureBlob(decoded.GetValue(), plan.Usage, options);
		}

		// Section 4.4.4's material table.
		Result<std::vector<uint8_t>> BuildMaterialBlob(const cgltf_data* data, const cgltf_material& material,
			const std::map<std::string, size_t>& tripleToPlan, const std::vector<TexturePlan>& plans, std::vector<std::string>& warnings,
			std::vector<AssetHandle>& dependencies)
		{
			const auto handleOf = [&](const cgltf_texture_view& view, TextureUsage usage) -> AssetHandle
			{
				if (view.texture == nullptr || view.texture->image == nullptr) return AssetHandle(0);
				const size_t imageIndex = static_cast<size_t>(view.texture->image - data->images);
				const std::string key = std::to_string(imageIndex) + "|" + (usage == TextureUsage::Color ? "srgb" : "linear") + "|" +
					std::to_string(SamplerIndexOf(data, view));
				const auto found = tripleToPlan.find(key);
				if (found == tripleToPlan.end()) return AssetHandle(0);
				const TexturePlan& plan = plans[found->second];
				if (plan.Skipped) return AssetHandle(0);
				dependencies.push_back(plan.Handle);
				return plan.Handle;
			};

			MaterialParameters parameters;
			const cgltf_pbr_metallic_roughness& pbr = material.pbr_metallic_roughness;
			parameters.BaseColor =
				glm::vec4(pbr.base_color_factor[0], pbr.base_color_factor[1], pbr.base_color_factor[2], pbr.base_color_factor[3]);
			// glTF defaults the factors to 1; a .mat file defaults to 0 and 0.5
			// (section 4.2.2), and an import keeps what the file said.
			parameters.Metallic = pbr.metallic_factor;
			parameters.Roughness = pbr.roughness_factor;
			parameters.BaseColorMap = handleOf(pbr.base_color_texture, TextureUsage::Color);
			parameters.MetallicRoughnessMap = handleOf(pbr.metallic_roughness_texture, TextureUsage::Data);
			parameters.NormalMap = handleOf(material.normal_texture, TextureUsage::NormalMap);
			parameters.NormalScale = ScaleOf(material.normal_texture);
			parameters.OcclusionMap = handleOf(material.occlusion_texture, TextureUsage::Data);
			parameters.OcclusionStrength = ScaleOf(material.occlusion_texture);
			parameters.Emissive = glm::vec3(material.emissive_factor[0], material.emissive_factor[1], material.emissive_factor[2]);
			parameters.EmissiveMap = handleOf(material.emissive_texture, TextureUsage::Color);
			parameters.EmissiveStrength = material.has_emissive_strength ? material.emissive_strength.emissive_strength : 1.0f;
			parameters.Alpha = material.alpha_mode == cgltf_alpha_mode_mask ? AlphaMode::Mask
				: material.alpha_mode == cgltf_alpha_mode_blend             ? AlphaMode::Blend
																			: AlphaMode::Opaque;
			parameters.AlphaCutoff = material.alpha_cutoff;
			parameters.DoubleSided = material.double_sided != 0;
			parameters.Shading = material.unlit != 0 ? ShadingModel::Unlit : ShadingModel::Lit;

			// Section 4.4.4: only the base colour's transform is carried.
			const cgltf_texture_view& baseColor = pbr.base_color_texture;
			if (baseColor.has_transform)
			{
				parameters.UVOffset = glm::vec2(baseColor.transform.offset[0], baseColor.transform.offset[1]);
				parameters.UVScale = glm::vec2(baseColor.transform.scale[0], baseColor.transform.scale[1]);
				// glTF stores radians counter-clockwise; the field is degrees.
				parameters.UVRotation = glm::degrees(baseColor.transform.rotation);
			}
			const auto transformDiffers = [](const cgltf_texture_transform& a, const cgltf_texture_transform& b)
			{
				return a.offset[0] != b.offset[0] || a.offset[1] != b.offset[1] || a.scale[0] != b.scale[0] || a.scale[1] != b.scale[1] ||
					a.rotation != b.rotation;
			};
			const cgltf_texture_view others[4] = { pbr.metallic_roughness_texture, material.normal_texture, material.occlusion_texture,
				material.emissive_texture };
			for (const cgltf_texture_view& view : others)
			{
				if (view.has_transform && baseColor.has_transform && transformDiffers(view.transform, baseColor.transform))
				{
					warnings.emplace_back("a texture transform differs from the base colour's; it is ignored");
					break;
				}
			}

			auto asset = CreateRef<Material>();
			// SetParameters clamps every field to its range with one Warn each.
			asset->SetParameters(parameters);
			return AssetSerializer::Serialize(*asset);
		}

		// Section 4.4.4's prefab: the node hierarchy of the selected scene, with
		// deterministic entity UUIDs so a re-import keeps prefab overrides.
		Result<ImportedSubAsset> BuildPrefab(const cgltf_data* data, const cgltf_scene* scene, const ImportContext& context,
			const std::map<const cgltf_mesh*, AssetHandle>& meshHandles, const ModelSettings& settings, std::vector<std::string>& warnings,
			const std::map<std::string, AssetHandle>& existing)
		{
			Scene sceneState("GltfImport");
			const UUID rootId = DeterministicNodeUuid(context.Handle, 0xFFFFFFFFu);
			const Entity root = sceneState.CreateEntityWithUUID(rootId, FileSystem::ToUtf8(context.SourcePath.stem()));

			std::vector<const cgltf_node*> roots;
			if (scene != nullptr)
			{
				for (cgltf_size index = 0; index < scene->nodes_count; ++index)
					roots.push_back(scene->nodes[index]);
			}
			else
			{
				// No scene: every node that is no other node's child, in index order.
				for (cgltf_size index = 0; index < data->nodes_count; ++index)
				{
					if (data->nodes[index].parent == nullptr) roots.push_back(&data->nodes[index]);
				}
			}

			uint32_t nodeCounter = 0;
			std::function<void(const cgltf_node*, Entity)> addNode = [&](const cgltf_node* node, Entity parent)
			{
				const uint32_t nodeIndex = static_cast<uint32_t>(node - data->nodes);
				const UUID id = DeterministicNodeUuid(context.Handle, nodeIndex);
				const std::string name =
					node->name != nullptr && node->name[0] != '\0' ? SanitiseName(node->name) : "Node_" + std::to_string(nodeIndex);
				Entity entity = sceneState.CreateEntityWithUUID(id, name, parent);

				glm::vec3 translation(0.0f);
				glm::quat rotation = glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
				glm::vec3 scale(1.0f);
				if (node->has_matrix)
				{
					glm::vec3 decomposedScale(1.0f);
					glm::vec3 skew(0.0f);
					glm::quat decomposedRotation(1.0f, 0.0f, 0.0f, 0.0f);
					glm::vec3 decomposedTranslation(0.0f);
					glm::mat4 matrix(1.0f);
					for (int column = 0; column < 4; ++column)
					{
						for (int row = 0; row < 4; ++row)
							matrix[column][row] = node->matrix[column * 4 + row];
					}
					glm::vec4 perspective(1.0f, 1.0f, 1.0f, 1.0f);
					glm::decompose(matrix, decomposedScale, decomposedRotation, decomposedTranslation, skew, perspective);
					translation = decomposedTranslation;
					rotation = decomposedRotation;
					scale = decomposedScale;
					// Section 4.4.4: a skew is not representable, so it is dropped.
					const float skewAmount = std::max({ std::abs(skew.x), std::abs(skew.y), std::abs(skew.z) });
					if (skewAmount > 1.0e-4f)
					{
						warnings.push_back("node '" + name + "' has a skew; it is dropped");
					}
				}
				else
				{
					if (node->has_translation) translation = glm::vec3(node->translation[0], node->translation[1], node->translation[2]);
					if (node->has_rotation)
						rotation = glm::quat(node->rotation[3], node->rotation[0], node->rotation[1], node->rotation[2]);
					if (node->has_scale) scale = glm::vec3(node->scale[0], node->scale[1], node->scale[2]);
				}

				TransformComponent& transform = entity.GetOrAddComponent<TransformComponent>();
				transform.Translation = translation * settings.Scale;
				transform.Rotation = rotation;
				transform.Scale = scale;

				if (node->mesh != nullptr)
				{
					const auto found = meshHandles.find(node->mesh);
					if (found != meshHandles.end())
					{
						MeshComponent& mesh = entity.GetOrAddComponent<MeshComponent>();
						mesh.Mesh = found->second;
						// Section 4.4.4: an empty list, so the mesh's default
						// materials apply.
						mesh.Materials.clear();
					}
				}
				++nodeCounter;

				for (cgltf_size index = 0; index < node->children_count; ++index)
					addNode(node->children[index], entity);
			};

			for (const cgltf_node* node : roots)
				addNode(node, root);

			Json::Document document;
			document["Format"] = "Prefab";
			document["Version"] = 1;
			document["Root"] = rootId.ToString();
			document["Entities"] = SceneSerializer::SerializeEntities(sceneState, root);

			auto prefab = CreateRef<Prefab>();
			prefab->SetData(std::move(document), rootId);
			Result<std::vector<uint8_t>> blob = AssetSerializer::Serialize(*prefab);
			if (blob.IsError()) return MakeError(blob.GetError().Code, "{}", blob.GetError().Message);

			// The prefab's name is the file stem, and its handle follows the
			// section 4.4.4 rules like every other sub-asset.
			std::vector<KeyedName> names;
			names.push_back(KeyedName{ SanitiseName(FileSystem::ToUtf8(context.SourcePath.stem())), {}, AssetHandle(0) });
			AssignKeys(names, "Prefab", existing);

			ImportedSubAsset asset;
			asset.Key = names.front().Key;
			asset.Type = AssetType::Prefab;
			asset.Handle = names.front().Handle;
			asset.Blob = std::move(blob).GetValue();
			asset.Dependencies.reserve(meshHandles.size());
			for (const auto& [mesh, handle] : meshHandles)
				asset.Dependencies.push_back(handle);
			std::sort(asset.Dependencies.begin(), asset.Dependencies.end());
			return asset;
		}
	} // namespace

	namespace
	{
		bool ImportCancelled(const ImportContext& context)
		{
			return context.CancelRequested != nullptr && context.CancelRequested->load(std::memory_order_relaxed);
		}
	} // namespace

	std::span<const std::string_view> GltfImporter::GetExtensions() const
	{
		// Section 4.1's extension table: the two glTF containers.
		static const std::vector<std::string_view> Extensions = { ".gltf", ".glb" };
		return Extensions;
	}

	Json::Document GltfImporter::GetDefaultSettings() const
	{
		// Section 4.4.1's Model row.
		Json::Document settings = Json::Document::object();
		settings["Scale"] = 1.0;
		settings["RecalculateNormals"] = "None";
		settings["GenerateTangents"] = "IfMissing";
		settings["ImportMaterials"] = true;
		settings["OptimizeMeshes"] = true;
		return settings;
	}

	// Section 4.4's rule: the settings are read and reported, and for a model
	// nothing in them can fail an import, so this always succeeds.
	Result<void> GltfImporter::ValidateSettings(const Json::Document& settings) const
	{
		std::vector<std::string> warnings;
		(void)ReadSettings(settings, "<settings>", warnings);
		for (const std::string& warning : warnings)
			BS_CORE_WARN_TAG("Asset", "'{}'", warning);
		return {};
	}

	// Section 4.4.4.
	Result<ImportResult> GltfImporter::Import(const ImportContext& context)
	{
		const std::string pathUtf8 = FileSystem::ToUtf8(context.SourcePath);
		const Result<std::vector<uint8_t>> source = FileSystem::ReadBytes(context.SourcePath);
		if (source.IsError()) return MakeError(source.GetError().Code, "{}", source.GetError().Message);

		std::vector<std::string> warnings;
		const ModelSettings settings = ReadSettings(context.Settings, context.AssetsRelativePath, warnings);

		// Step 1: parse, load the external buffers, validate. Every exit path frees
		// the parse, so the data lives in a guard.
		// NOTE: cgltf v1.15 accepts only the legacy "index" key of a texture view,
		// not the glTF 2.0 "texture" key, so a file that uses it would lose its
		// textures. Recorded as Q28 in 17-OpenQuestions.md; the vendored file is
		// not patched.
		cgltf_options options = {};
		cgltf_data* data = nullptr;
		cgltf_result parsed = cgltf_parse(&options, source.GetValue().data(), source.GetValue().size(), &data);
		if (parsed != cgltf_result_success) return MakeError(ErrorCode::UnsupportedFormat, "glTF parse error: {}", CgltfResultName(parsed));
		struct DataGuard
		{
			cgltf_data* Data;
			~DataGuard() { cgltf_free(Data); }
		} guard{ data };

		parsed = cgltf_load_buffers(&options, data, pathUtf8.c_str());
		if (parsed != cgltf_result_success) return MakeError(ErrorCode::UnsupportedFormat, "glTF parse error: {}", CgltfResultName(parsed));
		parsed = cgltf_validate(data);
		if (parsed != cgltf_result_success) return MakeError(ErrorCode::UnsupportedFormat, "glTF parse error: {}", CgltfResultName(parsed));

		// Step 2: the extensions this importer implements.
		for (cgltf_size index = 0; index < data->extensions_required_count; ++index)
		{
			const char* name = data->extensions_required[index];
			if (!IsSupportedExtension(name))
				return MakeError(ErrorCode::UnsupportedFormat, "Required glTF extension not supported: {}", name == nullptr ? "?" : name);
		}
		{
			std::string listed;
			for (cgltf_size index = 0; index < data->extensions_used_count; ++index)
			{
				const char* name = data->extensions_used[index];
				if (name == nullptr || IsSupportedExtension(name)) continue;
				if (!listed.empty()) listed += ", ";
				listed += name;
			}
			if (!listed.empty()) warnings.push_back("Unused glTF extensions: " + listed);
		}

		// Step 3: what the importer ignores, one Warn per category.
		ReportIgnoredFeatures(data, context.AssetsRelativePath, warnings);

		// The scene: the file's scene, else the first one, else every root node.
		const cgltf_scene* selectedScene = nullptr;
		if (data->scene != nullptr)
			selectedScene = data->scene;
		else if (data->scenes_count > 0)
			selectedScene = &data->scenes[0];
		if (selectedScene == nullptr && data->scenes_count > 1)
			warnings.push_back("the file holds " + std::to_string(data->scenes_count) + " scenes; the first is imported");

		// The meshes the selected scene reaches through its nodes.
		std::set<const cgltf_mesh*> importedMeshes;
		std::function<void(const cgltf_node*)> markMeshes = [&](const cgltf_node* node)
		{
			if (node->mesh != nullptr) importedMeshes.insert(node->mesh);
			for (cgltf_size index = 0; index < node->children_count; ++index)
				markMeshes(node->children[index]);
		};
		if (selectedScene != nullptr)
		{
			for (cgltf_size index = 0; index < selectedScene->nodes_count; ++index)
				markMeshes(selectedScene->nodes[index]);
		}
		else
		{
			for (cgltf_size index = 0; index < data->nodes_count; ++index)
			{
				if (data->nodes[index].parent == nullptr) markMeshes(&data->nodes[index]);
			}
		}
		if (importedMeshes.empty()) return MakeError(ErrorCode::UnsupportedFormat, "the glTF file holds no mesh");

		// The sub-assets, in the order they are produced. Handles are decided up
		// front: a material names its textures' handles and a mesh its materials'.
		std::vector<ImportedSubAsset> subAssets;
		const std::map<std::string, AssetHandle> existing = context.ExistingSubAssets;

		// Textures.
		std::vector<TexturePlan> plans;
		std::map<std::string, size_t> tripleToPlan;
		if (settings.ImportMaterials)
		{
			PlanTextures(data, importedMeshes, plans, tripleToPlan, warnings);
			AssignTextureKeys(plans, existing);
		}

		// Materials: the ones an imported primitive references, in the order they
		// are first reached.
		std::map<const cgltf_material*, AssetHandle> materialHandles;
		std::vector<KeyedName> materialNames;
		std::vector<const cgltf_material*> materialOrder;
		if (settings.ImportMaterials)
		{
			std::set<const cgltf_material*> seen;
			for (const cgltf_mesh& mesh : std::span(data->meshes, data->meshes_count))
			{
				if (!importedMeshes.contains(&mesh)) continue;
				for (cgltf_size index = 0; index < mesh.primitives_count; ++index)
				{
					const cgltf_material* material = mesh.primitives[index].material;
					if (material == nullptr || seen.contains(material)) continue;
					seen.insert(material);
					KeyedName name;
					name.Name = NameOr(material->name, "Material_" + std::to_string(material - data->materials));
					materialNames.push_back(name);
					materialOrder.push_back(material);
				}
			}
			AssignKeys(materialNames, "Material", existing);
			for (size_t index = 0; index < materialOrder.size(); ++index)
			{
				materialHandles[materialOrder[index]] = materialNames[index].Handle;
			}
		}

		// Meshes: one `Mesh` sub-asset per imported glTF mesh, its primitives
		// appended in glTF order.
		std::vector<KeyedName> meshNames;
		std::vector<const cgltf_mesh*> meshOrder;
		for (const cgltf_mesh& mesh : std::span(data->meshes, data->meshes_count))
		{
			if (!importedMeshes.contains(&mesh)) continue;
			KeyedName name;
			name.Name = NameOr(mesh.name, "Mesh_" + std::to_string(&mesh - data->meshes));
			meshNames.push_back(name);
			meshOrder.push_back(&mesh);
		}
		AssignKeys(meshNames, "Mesh", existing);

		std::map<const cgltf_mesh*, AssetHandle> meshHandles;
		size_t meshCursor = 0;
		for (const cgltf_mesh* mesh : meshOrder)
		{
			if (ImportCancelled(context)) return MakeError(ErrorCode::Cancelled, "the import was cancelled");
			const KeyedName name = meshNames[meshCursor];
			++meshCursor;

			std::vector<glm::vec3> positions;
			std::vector<VertexAttributes> attributes;
			std::vector<uint32_t> indices;
			std::vector<Submesh> submeshes;
			std::vector<AssetHandle> defaultMaterials;
			std::vector<AssetHandle> materialDependencies;

			for (cgltf_size index = 0; index < mesh->primitives_count; ++index)
			{
				const cgltf_primitive& primitive = mesh->primitives[index];
				const std::string primitiveName = name.Name + "/" + std::to_string(index);
				if (primitive.type != cgltf_primitive_type_triangles && primitive.type != cgltf_primitive_type_triangle_strip &&
					primitive.type != cgltf_primitive_type_triangle_fan)
				{
					warnings.push_back("primitive " + primitiveName + " is not a triangle");
					continue;
				}

				PrimitiveGeometry geometry;
				std::string reason;
				if (!BuildPrimitive(data, primitive, name.Name, index, settings, geometry, reason))
				{
					warnings.push_back(reason);
					continue;
				}
				if (geometry.MissingUvWarning)
					warnings.push_back("primitive " + primitiveName + " has no TEXCOORD_0 but its material uses a texture");
				if (geometry.Positions.empty() || geometry.Indices.size() < 3 || geometry.Indices.size() % 3 != 0)
				{
					warnings.push_back("primitive " + primitiveName + " has no triangle");
					continue;
				}

				// Section 4.4.4's order: normals, then tangents, then optimisation.
				if (!geometry.HasNormal || settings.RecalculateNormals == NormalMode::Flat) FlattenNormals(geometry);
				if (settings.RecalculateNormals == NormalMode::Smooth) SmoothNormals(geometry);
				ApplyTangents(geometry, settings, primitiveName, warnings);
				if (settings.OptimizeMeshes) OptimizePrimitive(geometry);

				Submesh submesh;
				submesh.IndexOffset = static_cast<uint32_t>(indices.size());
				submesh.IndexCount = static_cast<uint32_t>(geometry.Indices.size());
				submesh.VertexOffset = static_cast<uint32_t>(positions.size());
				submesh.VertexCount = static_cast<uint32_t>(geometry.Positions.size());
				submesh.LocalBounds = BoundsOf(geometry.Positions, 0, static_cast<uint32_t>(geometry.Positions.size()));
				submesh.Name = name.Name + "_" + std::to_string(index);
				submeshes.push_back(submesh);

				positions.insert(positions.end(), geometry.Positions.begin(), geometry.Positions.end());
				attributes.insert(attributes.end(), geometry.Attributes.begin(), geometry.Attributes.end());
				indices.insert(indices.end(), geometry.Indices.begin(), geometry.Indices.end());
				const auto material =
					geometry.MaterialIndex >= 0 ? materialHandles.find(data->materials + geometry.MaterialIndex) : materialHandles.end();
				const AssetHandle handle = material != materialHandles.end() ? material->second : AssetHandle(0);
				defaultMaterials.push_back(handle);
				if (handle != AssetHandle(0) &&
					std::find(materialDependencies.begin(), materialDependencies.end(), handle) == materialDependencies.end())
				{
					materialDependencies.push_back(handle);
				}
			}
			if (positions.empty()) continue;

			auto meshAsset = CreateRef<Mesh>();
			meshAsset->SetData(positions, attributes, indices, submeshes, defaultMaterials);
			const Result<std::vector<uint8_t>> blob = AssetSerializer::Serialize(*meshAsset);
			if (blob.IsError()) return MakeError(blob.GetError().Code, "{}", blob.GetError().Message);

			ImportedSubAsset subAsset;
			subAsset.Key = name.Key;
			subAsset.Type = AssetType::Mesh;
			subAsset.Handle = name.Handle;
			subAsset.Blob = blob.GetValue();
			subAsset.Dependencies = std::move(materialDependencies);
			subAssets.push_back(std::move(subAsset));
			meshHandles[mesh] = name.Handle;
		}

		// The texture blobs, after the meshes so a heavy file does not build
		// textures a mesh then discards.
		for (const TexturePlan& plan : plans)
		{
			if (plan.Skipped) continue;
			if (ImportCancelled(context)) return MakeError(ErrorCode::Cancelled, "the import was cancelled");
			const Result<std::vector<uint8_t>> blob = BuildTextureBlobForPlan(data, plan, context.SourcePath, context);
			if (blob.IsError()) return MakeError(blob.GetError().Code, "{}", blob.GetError().Message);

			ImportedSubAsset subAsset;
			subAsset.Key = plan.Key;
			subAsset.Type = AssetType::Texture2D;
			subAsset.Handle = plan.Handle;
			subAsset.Blob = blob.GetValue();
			subAssets.push_back(std::move(subAsset));
		}

		// The materials, whose blobs name the texture handles.
		for (size_t index = 0; index < materialOrder.size(); ++index)
		{
			if (ImportCancelled(context)) return MakeError(ErrorCode::Cancelled, "the import was cancelled");
			std::vector<AssetHandle> dependencies;
			const Result<std::vector<uint8_t>> blob =
				BuildMaterialBlob(data, *materialOrder[index], tripleToPlan, plans, warnings, dependencies);
			if (blob.IsError()) return MakeError(blob.GetError().Code, "{}", blob.GetError().Message);

			ImportedSubAsset subAsset;
			subAsset.Key = materialNames[index].Key;
			subAsset.Type = AssetType::Material;
			subAsset.Handle = materialNames[index].Handle;
			subAsset.Blob = blob.GetValue();
			subAsset.Dependencies = std::move(dependencies);
			subAssets.push_back(std::move(subAsset));
		}

		// The prefab, last: it names the mesh handles.
		{
			const Result<ImportedSubAsset> prefab = BuildPrefab(data, selectedScene, context, meshHandles, settings, warnings, existing);
			if (prefab.IsError()) return MakeError(prefab.GetError().Code, "{}", prefab.GetError().Message);
			subAssets.push_back(prefab.GetValue());
		}

		ImportResult result;
		result.SubAssets = std::move(subAssets);
		// Section 4.4.9: a model's dependencies are its sub-assets.
		for (const ImportedSubAsset& subAsset : result.SubAssets)
			result.Dependencies.push_back(subAsset.Handle);

		// Section 4.6.2's EMDL: the model asset itself has no runtime class, so
		// its blob is the manifest of what the import produced.
		std::vector<ModelManifestEntry> manifest;
		manifest.reserve(result.SubAssets.size());
		for (const ImportedSubAsset& subAsset : result.SubAssets)
		{
			manifest.push_back(ModelManifestEntry{ subAsset.Handle, subAsset.Type, subAsset.Key });
		}
		const Result<std::vector<uint8_t>> manifestBlob = WriteModelManifest(manifest);
		if (manifestBlob.IsError()) return MakeError(manifestBlob.GetError().Code, "{}", manifestBlob.GetError().Message);
		result.Blob = manifestBlob.GetValue();

		result.Warnings = std::move(warnings);
		return result;
	}
} // namespace Basalt::Editor
