// AudioClip, docs/design/04-AssetSystem.md section 4.2.2 and 08-Audio.md
// section 8.3.1.
//
// The clip carries no sample data: miniaudio decodes the encoded file through
// the VFS bridge, the loose file in the editor and a raw pak entry at runtime.

#pragma once

#include "Basalt/Asset/Asset.h"
#include "Basalt/Core/Assert.h"

#include <cstdint>
#include <string>

namespace Basalt
{
	class AudioClip : public Asset
	{
	public:
		// The clip holds no sample data: miniaudio reads the encoded file
		// through the VFS, either the loose file in the editor or a raw entry
		// in the pak at runtime.
		enum class LoadMode : uint8_t
		{
			Decompress = 0,
			Stream = 1
		};

		[[nodiscard]] AssetType GetAssetType() const override { return AssetType::AudioClip; }

		void ReplaceContents(Asset& source) override
		{
			BS_CORE_ASSERT(source.GetAssetType() == AssetType::AudioClip, "AudioClip::ReplaceContents needs an AudioClip");
			const AudioClip& other = static_cast<const AudioClip&>(source);
			m_VfsPath = other.m_VfsPath;
			m_Mode = other.m_Mode;
			m_Duration = other.m_Duration;
			m_Channels = other.m_Channels;
			m_SampleRate = other.m_SampleRate;
			IncrementVersion();
		}

		[[nodiscard]] static AssetType GetStaticType() { return AssetType::AudioClip; }

		[[nodiscard]] const std::string& GetVfsPath() const { return m_VfsPath; }
		[[nodiscard]] LoadMode GetMode() const { return m_Mode; }
		[[nodiscard]] float GetDuration() const { return m_Duration; }
		[[nodiscard]] uint32_t GetChannels() const { return m_Channels; }
		[[nodiscard]] uint32_t GetSampleRate() const { return m_SampleRate; }

		// NOTE (M4.10): the importer fills these from the decoded file.
		void SetData(std::string vfsPath, LoadMode mode, float duration, uint32_t channels, uint32_t sampleRate)
		{
			m_VfsPath = std::move(vfsPath);
			m_Mode = mode;
			m_Duration = duration;
			m_Channels = channels;
			m_SampleRate = sampleRate;
		}

	private:
		std::string m_VfsPath;
		LoadMode m_Mode = LoadMode::Decompress;
		float m_Duration = 0.0f;
		uint32_t m_Channels = 0;
		uint32_t m_SampleRate = 0;
	};
}
