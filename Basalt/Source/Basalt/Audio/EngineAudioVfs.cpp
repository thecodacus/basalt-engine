// The miniaudio virtual-file-system bridge: docs/design/08-Audio.md section 8.2.

#include "Basalt/Audio/EngineAudioVfs.h"

#include "Basalt/Core/Log.h"
#include "Basalt/FileSystem/VirtualFileSystem.h"

namespace Basalt
{
	namespace
	{
		// The reader miniaudio holds between onOpen and onClose. miniaudio owns
		// it for that span (section 8.2's ownership rule); onClose deletes it.
		using Reader = IFileReader;

		constexpr const char* Tag = "Audio";

		ma_result OnOpen(ma_vfs* pVfs, const char* pFilePath, ma_uint32 openMode, ma_vfs_file* pFile)
		{
			auto* self = static_cast<EngineAudioVfs*>(pVfs);
			if (self->Vfs == nullptr)
			{
				return MA_ERROR;
			}
			// miniaudio only ever opens for reading; a write would be a bug in the
			// caller, not something to support.
			if ((openMode & MA_OPEN_MODE_READ) == 0)
			{
				return MA_ACCESS_DENIED;
			}
			Result<Scope<Reader>> opened = self->Vfs->OpenRead(pFilePath);
			if (!opened.IsOk())
			{
				// A missing clip is the common case (an unimported asset, a pak that
				// does not carry it); miniaudio turns MA_DOES_NOT_EXIST into a clear
				// "file not found" rather than a generic error.
				return opened.GetError().Code == ErrorCode::FileNotFound ? MA_DOES_NOT_EXIST : MA_ERROR;
			}
			// Ownership passes to miniaudio until onClose; the wrapper carries the path
			// so a mid-stream error can name it (section 8.8).
			*pFile = new AudioVfsStream(std::move(opened.GetValue()), pFilePath);
			return MA_SUCCESS;
		}

		ma_result OnOpenW(ma_vfs*, const wchar_t*, ma_uint32, ma_vfs_file*)
		{
			// The engine never uses wide paths: every VFS URI is UTF-8.
			return MA_NOT_IMPLEMENTED;
		}

		ma_result OnClose(ma_vfs*, ma_vfs_file file)
		{
			delete static_cast<AudioVfsStream*>(file);
			return MA_SUCCESS;
		}

		ma_result OnRead(ma_vfs*, ma_vfs_file file, void* pDst, size_t sizeInBytes, size_t* pBytesRead)
		{
			auto* reader = static_cast<Reader*>(file);
			const Result<size_t> read = reader->Read({ static_cast<uint8_t*>(pDst), sizeInBytes });
			if (!read.IsOk())
			{
				return MA_IO_ERROR;
			}
			// 0 bytes is end of file, which miniaudio reads as MA_AT_END.
			if (read.GetValue() == 0)
			{
				*pBytesRead = 0;
				return MA_AT_END;
			}
			*pBytesRead = read.GetValue();
			return MA_SUCCESS;
		}

		ma_result OnWrite(ma_vfs*, ma_vfs_file, const void*, size_t, size_t*)
		{
			// The audio VFS is read-only.
			return MA_ACCESS_DENIED;
		}

		ma_result OnSeek(ma_vfs*, ma_vfs_file file, ma_int64 offset, ma_seek_origin origin)
		{
			auto* reader = static_cast<Reader*>(file);
			SeekOrigin base = SeekOrigin::Begin;
			switch (origin)
			{
				case ma_seek_origin_start:
					base = SeekOrigin::Begin;
					break;
				case ma_seek_origin_current:
					base = SeekOrigin::Current;
					break;
				case ma_seek_origin_end:
					base = SeekOrigin::End;
					break;
			}
			const Result<void> seeked = reader->Seek(offset, base);
			return seeked.IsOk() ? MA_SUCCESS : MA_BAD_SEEK;
		}

		ma_result OnTell(ma_vfs*, ma_vfs_file file, ma_int64* pCursor)
		{
			auto* reader = static_cast<Reader*>(file);
			*pCursor = static_cast<ma_int64>(reader->Tell());
			return MA_SUCCESS;
		}

		ma_result OnInfo(ma_vfs*, ma_vfs_file file, ma_file_info* pInfo)
		{
			auto* reader = static_cast<Reader*>(file);
			pInfo->sizeInBytes = static_cast<ma_uint64>(reader->GetSize());
			return MA_SUCCESS;
		}
	} // namespace

	Result<size_t> AudioVfsStream::Read(std::span<uint8_t> destination)
	{
		Result<size_t> const read = m_Inner->Read(destination);
		if (read.IsError() && !m_Warned)
		{
			m_Warned = true;
			BS_CORE_WARN_TAG(Tag, "Audio stream error on '{}'", m_Path);
		}
		return read;
	}

	Result<void> AudioVfsStream::Seek(int64_t offset, SeekOrigin origin)
	{
		return m_Inner->Seek(offset, origin);
	}

	uint64_t AudioVfsStream::Tell() const
	{
		return m_Inner->Tell();
	}

	uint64_t AudioVfsStream::GetSize() const
	{
		return m_Inner->GetSize();
	}

	void EngineAudioVfs::Initialize(VirtualFileSystem& vfs)
	{
		Vfs = &vfs;
		Callbacks.onOpen = &OnOpen;
		Callbacks.onOpenW = &OnOpenW;
		Callbacks.onClose = &OnClose;
		Callbacks.onRead = &OnRead;
		Callbacks.onWrite = &OnWrite;
		Callbacks.onSeek = &OnSeek;
		Callbacks.onTell = &OnTell;
		Callbacks.onInfo = &OnInfo;
	}

	void EngineAudioVfs::Shutdown()
	{
		Vfs = nullptr;
	}
} // namespace Basalt
