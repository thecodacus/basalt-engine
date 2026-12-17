// UploadContext, docs/design/06-Renderer.md section 6.2.11.
//
// Worker threads never call NVRHI: they decode asset data into the plain CPU
// structures below, hand the batch to an UploadContext and call Submit(),
// which only moves it into the mutex-protected queue GraphicsDevice owns. The
// main thread drains that queue in BeginFrame step 5, creates the GPU
// resources there and stores the handles in the target assets.
//
// The CPU structures are deliberately free of nvrhi types so a worker can fill
// one without touching the API-agnostic layer at all.

#pragma once

#include "Basalt/Asset/AssetTypes.h"
#include "Basalt/Asset/Mesh.h"
#include "Basalt/Asset/Texture2D.h"
#include "Basalt/Core/Base.h"

#include <glm/glm.hpp>

#include <cstdint>
#include <memory>
#include <mutex>
#include <utility>
#include <variant>
#include <vector>

namespace Basalt
{
	class GraphicsDevice;

	// The CPU description of a texture to upload: plain bytes plus the
	// descriptors the GPU texture needs (06 section 6.2.11). Mip 0 first, each
	// level tightly packed (04-AssetSystem.md section 4.4.2 step 3).
	struct TextureData
	{
		uint32_t Width = 0;
		uint32_t Height = 0;
		uint32_t MipCount = 1;
		TextureFormat Format = TextureFormat::Rgba8Srgb;
		std::vector<std::vector<uint8_t>> Mips;
	};

	// The CPU description of a mesh to upload: the same streams the blob codec
	// of 04-AssetSystem.md section 4.6.2 stores.
	struct MeshData
	{
		std::vector<glm::vec3> Positions;
		std::vector<VertexAttributes> Attributes;
		std::vector<uint32_t> Indices;
		std::vector<Submesh> Submeshes;
		std::vector<AssetHandle> DefaultMaterials;
	};

	// One queued request: the asset the GPU resources belong to, plus the CPU
	// data for it. std::variant rather than a tagged union so a worker cannot
	// queue a mesh with a texture payload by accident.
	struct TextureUpload
	{
		Ref<Texture2D> Target;
		TextureData Data;
	};

	struct MeshUpload
	{
		Ref<Mesh> Target;
		MeshData Data;
	};

	using UploadRequest = std::variant<TextureUpload, MeshUpload>;

	// The byte size a request contributes to the per-frame upload budget of
	// 06 section 6.2.11: the mip chain for a texture, the three streams for a
	// mesh. Exposed so the budget can be tested without a device.
	size_t GetUploadRequestBytes(const UploadRequest& request);

	// The mutex-protected pending-upload queue GraphicsDevice owns. Workers
	// push batches from any thread; only the main thread drains it.
	class UploadQueue
	{
	public:
		// Any thread. Moves `batch` into the queue.
		void Submit(std::vector<UploadRequest> batch);

		// Main thread. Removes and returns as many whole requests as fit in
		// `budgetBytes`; the rest wait for a later frame. Always takes at least
		// one request so a single oversized upload cannot stall the queue.
		std::vector<UploadRequest> Drain(size_t budgetBytes);

		[[nodiscard]] bool Empty() const;

	private:
		mutable std::mutex m_Mutex;
		std::vector<UploadRequest> m_Pending;
	};

	// A CPU-side batch of upload requests, built on any thread. It never calls
	// NVRHI; GraphicsDevice creates and fills the GPU objects when it drains
	// the queue (06 sections 6.2.1 and 6.2.11).
	//
	// NOTE (no producer yet): AddEnvironmentMap and EnvironmentData would let a worker
	// queue an environment map's GPU work (06-Renderer.md section 6.7.2). The work is
	// Asset/EnvironmentMapBlob.h's CookEnvironmentMapBlob, which blocks and runs on the
	// main thread, so today nothing has anything to queue it: the importer runs it
	// directly (04-AssetSystem.md section 4.4 step 4) and the loader uploads an already
	// cooked blob synchronously, the way Texture2D does. It arrives with the first
	// caller that needs the queue.
	class UploadContext
	{
	public:
		// Only GraphicsDevice::CreateUploadContext builds one: the batch has to
		// know which device's queue it feeds.
		UploadContext() = delete;
		UploadContext(const UploadContext&) = delete;
		UploadContext& operator=(const UploadContext&) = delete;
		UploadContext(UploadContext&&) = default;
		UploadContext& operator=(UploadContext&&) = default;

		// Any thread. `target` receives the GPU texture when the batch is
		// drained; the pixels themselves stay in `data` until then.
		void AddTexture(Ref<Texture2D> target, TextureData&& data);

		// Any thread. As AddTexture, for the three mesh streams.
		void AddMesh(Ref<Mesh> target, MeshData&& data);

		// Any thread, thread-safe. Hands the batch to the device's queue and
		// empties this context, so it can be reused for the next asset.
		void Submit();

	private:
		friend class GraphicsDevice;
		explicit UploadContext(std::shared_ptr<UploadQueue> queue) : m_Queue(std::move(queue)) {}

		std::shared_ptr<UploadQueue> m_Queue;
		std::vector<UploadRequest> m_Batch;
	};
} // namespace Basalt
