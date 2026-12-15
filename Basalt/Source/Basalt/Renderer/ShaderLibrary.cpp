// ShaderLibrary, docs/design/06-Renderer.md section 6.3.4.

#include "Basalt/Renderer/ShaderLibrary.h"

#include "Basalt/Core/Log.h"
#include "Basalt/FileSystem/VirtualFileSystem.h"

#include <ShaderMake/ShaderBlob.h>

#include <algorithm>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace Basalt
{
	struct ShaderLibrary::Impl
	{
		nvrhi::IDevice* Device = nullptr;
		VirtualFileSystem* FileSystem = nullptr;

		// Compiled blob bytes keyed by "<file>|<entry>"; an empty vector means
		// the blob is absent and must not be looked up again.
		std::map<std::string, std::vector<uint8_t>> Blobs;

		// Shader handles (null on failure, so misses are cached too) keyed by
		// "<file>|<entry>|<sorted defines>".
		std::map<std::string, nvrhi::ShaderHandle> Shaders;

		// Keys already reported through BS_CORE_ERROR_TAG.
		std::set<std::string> ReportedKeys;
	};

	ShaderLibrary::ShaderLibrary(nvrhi::IDevice* device, VirtualFileSystem* fileSystem) : m_Impl(std::make_unique<Impl>())
	{
		m_Impl->Device = device;
		m_Impl->FileSystem = fileSystem;
	}

	ShaderLibrary::~ShaderLibrary() = default;

	nvrhi::ShaderHandle ShaderLibrary::Get(
		std::string_view file, std::string_view entry, nvrhi::ShaderType type, std::span<const ShaderDefine> defines)
	{
		const std::string blobKey = std::string(file) + "|" + std::string(entry);

		// A cache key stable under define reordering: sorted "NAME=VALUE" pairs.
		std::vector<ShaderDefine> sortedDefines(defines.begin(), defines.end());
		std::stable_sort(sortedDefines.begin(), sortedDefines.end(),
			[](const ShaderDefine& left, const ShaderDefine& right) { return left.Name < right.Name; });

		std::string shaderKey = blobKey + "|";
		for (const ShaderDefine& define : sortedDefines)
		{
			shaderKey += define.Name + "=" + std::to_string(define.Value) + ";";
		}

		auto cacheHit = m_Impl->Shaders.find(shaderKey);
		if (cacheHit != m_Impl->Shaders.end())
		{
			return cacheHit->second;
		}

		auto reportMiss = [&]()
		{
			m_Impl->Shaders[shaderKey] = nullptr;
			if (m_Impl->ReportedKeys.insert(shaderKey).second)
			{
				BS_CORE_ERROR_TAG("Renderer", "Shader entry not found: {} {} (defines: {})", file, entry, shaderKey);
			}
		};

		// Read the blob at most once per (file, entry).
		auto blobIt = m_Impl->Blobs.find(blobKey);
		if (blobIt == m_Impl->Blobs.end())
		{
			std::string extensionless(file);
			const std::string suffix = ".hlsl";
			if (extensionless.size() >= suffix.size() &&
				extensionless.compare(extensionless.size() - suffix.size(), suffix.size(), suffix) == 0)
			{
				extensionless.erase(extensionless.size() - suffix.size());
			}
			const std::string virtualPath = "engine://Shaders/" + extensionless + "_" + std::string(entry) + ".spirv";
			Result<std::vector<uint8_t>> blobBytes = m_Impl->FileSystem->ReadBytes(virtualPath);
			if (!blobBytes.IsOk())
			{
				BS_CORE_ERROR_TAG("Renderer", "Failed to read shader blob '{}': {}", virtualPath, blobBytes.GetError().Message);
				m_Impl->Blobs[blobKey] = {};
			}
			else
			{
				blobIt = m_Impl->Blobs.emplace(blobKey, std::move(blobBytes.GetValue())).first;
			}
		}
		const std::vector<uint8_t>& blob = blobIt->second;
		if (blob.empty())
		{
			reportMiss();
			return nullptr;
		}

		// ShaderMake matches permutations by name and value as strings. The names
		// and values are materialised first and the ShaderConstant array is built
		// afterwards: ShaderConstant only stores const char*, so the strings must
		// outlive it. Interleaving push_back with .c_str() would dangle as soon as
		// the name/value vectors reallocate on a later entry.
		std::vector<std::string> constantNames;
		std::vector<std::string> constantValues;
		constantNames.reserve(sortedDefines.size());
		constantValues.reserve(sortedDefines.size());
		for (const ShaderDefine& define : sortedDefines)
		{
			constantNames.push_back(define.Name);
			constantValues.push_back(std::to_string(define.Value));
		}
		std::vector<ShaderMake::ShaderConstant> constants;
		constants.reserve(sortedDefines.size());
		for (size_t index = 0; index < sortedDefines.size(); ++index)
		{
			constants.push_back({ constantNames[index].c_str(), constantValues[index].c_str() });
		}

		const void* binary = nullptr;
		size_t binarySize = 0;
		// A config file never declares more defines than uint32_t can hold; the
		// cast only silences -Wconversion on the container size.
		const uint32_t constantCount = static_cast<uint32_t>(constants.size());
		if (!ShaderMake::FindPermutationInBlob(blob.data(), blob.size(), constants.data(), constantCount, &binary, &binarySize) ||
			binary == nullptr || binarySize == 0)
		{
			BS_CORE_ERROR_TAG(
				"Renderer", "{}", ShaderMake::FormatShaderNotFoundMessage(blob.data(), blob.size(), constants.data(), constantCount));
			reportMiss();
			return nullptr;
		}

		nvrhi::ShaderDesc shaderDesc;
		shaderDesc.shaderType = type;
		shaderDesc.debugName = shaderKey;
		shaderDesc.entryName = std::string(entry);
		nvrhi::ShaderHandle handle = m_Impl->Device->createShader(shaderDesc, binary, binarySize);
		if (!handle)
		{
			reportMiss();
			return nullptr;
		}
		m_Impl->Shaders[shaderKey] = handle;
		return handle;
	}

	void ShaderLibrary::Reload()
	{
		m_Impl->Blobs.clear();
		m_Impl->Shaders.clear();
		m_Impl->ReportedKeys.clear();
	}
}
