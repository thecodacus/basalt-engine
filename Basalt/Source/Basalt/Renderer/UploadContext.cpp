#include "Basalt/Renderer/UploadContext.h"

#include "Basalt/Core/Log.h"

namespace Basalt
{
	size_t GetUploadRequestBytes(const UploadRequest& request)
	{
		return std::visit(
			[](const auto& upload)
			{
				using Upload = std::remove_cvref_t<decltype(upload)>;
				if constexpr (std::is_same_v<Upload, TextureUpload>)
				{
					size_t bytes = 0;
					for (const std::vector<uint8_t>& mip : upload.Data.Mips)
						bytes += mip.size();
					return bytes;
				}
				else
				{
					const size_t vertexBytes = upload.Data.Positions.size() * sizeof(glm::vec3);
					const size_t attributeBytes = upload.Data.Attributes.size() * sizeof(VertexAttributes);
					const size_t indexBytes = upload.Data.Indices.size() * sizeof(uint32_t);
					return vertexBytes + attributeBytes + indexBytes;
				}
			},
			request);
	}

	void UploadQueue::Submit(std::vector<UploadRequest> batch)
	{
		const std::lock_guard<std::mutex> lock(m_Mutex);
		m_Pending.insert(m_Pending.end(), std::make_move_iterator(batch.begin()), std::make_move_iterator(batch.end()));
	}

	std::vector<UploadRequest> UploadQueue::Drain(size_t budgetBytes)
	{
		std::vector<UploadRequest> drained;
		std::lock_guard<std::mutex> lock(m_Mutex);
		size_t spent = 0;
		size_t index = 0;
		for (; index < m_Pending.size(); ++index)
		{
			const size_t bytes = GetUploadRequestBytes(m_Pending[index]);
			// The first request always goes, however large: deferring it would
			// defer everything behind it forever.
			if (index > 0 && spent + bytes > budgetBytes) break;
			spent += bytes;
			drained.push_back(std::move(m_Pending[index]));
		}
		if (index > 0)
		{
			m_Pending.erase(m_Pending.begin(), m_Pending.begin() + static_cast<ptrdiff_t>(index));
		}
		return drained;
	}

	bool UploadQueue::Empty() const
	{
		const std::lock_guard<std::mutex> lock(m_Mutex);
		return m_Pending.empty();
	}

	void UploadContext::AddTexture(Ref<Texture2D> target, TextureData&& data)
	{
		if (!target)
		{
			BS_CORE_WARN_TAG("Renderer", "UploadContext::AddTexture got a null Texture2D; the request is dropped");
			return;
		}
		m_Batch.emplace_back(TextureUpload{ std::move(target), std::move(data) });
	}

	void UploadContext::AddMesh(Ref<Mesh> target, MeshData&& data)
	{
		if (!target)
		{
			BS_CORE_WARN_TAG("Renderer", "UploadContext::AddMesh got a null Mesh; the request is dropped");
			return;
		}
		m_Batch.emplace_back(MeshUpload{ std::move(target), std::move(data) });
	}

	void UploadContext::Submit()
	{
		if (m_Batch.empty()) return;
		if (!m_Queue)
		{
			BS_CORE_WARN_TAG("Renderer", "UploadContext::Submit has no queue; {} requests are dropped", m_Batch.size());
			m_Batch.clear();
			return;
		}
		m_Queue->Submit(std::move(m_Batch));
		m_Batch.clear();
	}
} // namespace Basalt
