#include "EntityPicker.h"

#include "Basalt/Core/Log.h"
#include "Basalt/Renderer/FrameResources.h"
#include "Basalt/Renderer/RenderScene.h"
#include "Basalt/Renderer/SceneRenderer.h"

#include <algorithm>

namespace Basalt::Editor
{
	bool EntityPicker::RequestPick(Basalt::SceneRenderer& renderer, uint32_t outputX, uint32_t outputY)
	{
		if (m_Pending)
		{
			// Section 6.12.2: a click while a pick is still pending is dropped rather than
			// queued. Two picks in flight would need more bookkeeping for a question the
			// user has already stopped caring about.
			return false;
		}

		// The next free slot. The ring guarantees it is free: at most one request is in
		// flight, so three slots hold the request and the two frames of latency.
		const std::size_t slot = (m_Active + 1) % SlotCount;
		Slot& target = m_Slots[slot];
		target.PickIds.clear();
		std::tie(target.X, target.Y) = ToInternal(renderer, outputX, outputY);
		target.FramesWaiting = 0;
		target.CopyIssued = false;
		m_Active = slot;
		m_Pending = true;
		return true;
	}

	void EntityPicker::Execute(nvrhi::ICommandList* commandList, const Basalt::RenderContext& context)
	{
		if (!m_Pending)
		{
			return;
		}

		Slot& slot = m_Slots[m_Active];
		if (slot.CopyIssued)
		{
			return;
		}

		Basalt::FrameResources* resources = context.Resources != nullptr ? const_cast<Basalt::FrameResources*>(context.Resources) : nullptr;
		nvrhi::ITexture* entityId = resources != nullptr ? resources->GetEntityId() : nullptr;
		if (entityId == nullptr || context.Device == nullptr || context.Scene == nullptr)
		{
			// No entity ID pass: the renderer was not built with one, or the shader blobs
			// are missing. Picking then does nothing, which is what section 6.16 asks of a
			// missing pass -- and the frame goes on without it.
			return;
		}

		nvrhi::IStagingTexture* staging = GetStaging(*context.Device);
		if (staging == nullptr)
		{
			return;
		}

		// The table of the frame being recorded, which is the frame whose pixels the click
		// landed on.
		slot.PickIds = context.Scene->PickIdToEntity;

		// This command list has already drawn the IDs in this pass, so it knows the target
		// is a render target and the copy's barrier starts from there (section 6.6.2).
		const nvrhi::TextureSubresourceSet entire{};
		commandList->beginTrackingTextureState(entityId, entire, nvrhi::ResourceStates::RenderTarget);

		nvrhi::TextureSlice destination;
		destination.width = 1;
		destination.height = 1;
		destination.depth = 1;
		nvrhi::TextureSlice source;
		source.x = slot.X;
		source.y = slot.Y;
		source.width = 1;
		source.height = 1;
		source.depth = 1;
		commandList->copyTexture(staging, destination, entityId, source);

		m_Device = context.Device;
		slot.CopyIssued = true;
	}

	std::optional<Basalt::UUID> EntityPicker::PollResult()
	{
		if (!m_Pending)
		{
			return std::nullopt;
		}

		Slot& slot = m_Slots[m_Active];
		if (!slot.CopyIssued)
		{
			// The frame that was asked to copy has not run yet -- or never will, because
			// there is no entity ID pass. Nothing to answer.
			return std::nullopt;
		}

		++slot.FramesWaiting;
		if (slot.FramesWaiting < FramesUntilReadable)
		{
			return std::nullopt;
		}

		std::optional<uint32_t> pickId = ReadBack();
		const std::optional<Basalt::UUID> result = pickId.has_value() ? Resolve(*pickId, slot.PickIds) : std::nullopt;
		Cancel();
		if (!pickId.has_value())
		{
			return std::nullopt;
		}
		if (!result.has_value() && *pickId != 0)
		{
			// The id was in the buffer but not in the table the click landed on: the entity
			// was destroyed between the frame and the readback. Empty space, not an error.
			BS_CORE_WARN_TAG("Editor", "a pick returned entity id {} which the scene no longer holds", *pickId);
		}
		// Section 6.12.2: an answer is always an answer. Empty space is the null UUID,
		// which tells the caller to clear the selection.
		return result.has_value() ? result : std::optional<Basalt::UUID>{ Basalt::UUID::Invalid() };
	}

	Basalt::UUID EntityPicker::PickImmediate(
		Basalt::SceneRenderer& renderer, const Basalt::RenderScene& scene, uint32_t outputX, uint32_t outputY)
	{
		if (!RequestPick(renderer, outputX, outputY))
		{
			// A pick is in flight, and its click is the one the user made. The RPC reports
			// empty space rather than blocking: it runs on the main thread between frames,
			// so there is nothing to wait for.
			BS_CORE_WARN_TAG("Editor", "a pick was already in flight; the request was dropped");
			return Basalt::UUID::Invalid();
		}

		// The frame that records the copy is rendered here, which is what makes the path
		// synchronous: the hook draws the IDs and copies the texel out in the same command
		// list, and the wait below is the only one the caller never sees.
		renderer.Render(scene);
		if (m_Device == nullptr || !m_Slots[m_Active].CopyIssued)
		{
			Cancel();
			return Basalt::UUID::Invalid();
		}

		std::optional<uint32_t> pickId = ReadBack();
		std::optional<Basalt::UUID> result = pickId.has_value() ? Resolve(*pickId, m_Slots[m_Active].PickIds) : std::nullopt;
		Cancel();
		return result.has_value() ? *result : Basalt::UUID::Invalid();
	}

	void EntityPicker::Cancel()
	{
		m_Pending = false;
		m_Active = SlotCount;
	}

	std::pair<uint32_t, uint32_t> EntityPicker::ToInternal(Basalt::SceneRenderer& renderer, uint32_t outputX, uint32_t outputY)
	{
		const uint32_t internalWidth = renderer.GetInternalWidth();
		const uint32_t internalHeight = renderer.GetInternalHeight();
		const uint32_t outputWidth = renderer.GetOutputWidth();
		const uint32_t outputHeight = renderer.GetOutputHeight();
		if (internalWidth == 0 || internalHeight == 0 || outputWidth == 0 || outputHeight == 0)
		{
			return { 0, 0 };
		}

		// Section 6.12.2 step 1: floor(x * internal / output). The point ImGui reports is
		// already in image pixels -- the panel measures the image's rectangle -- so the
		// only conversion left is the resolution the renderer draws at. A point outside the
		// buffer is clamped rather than rejected: a click one pixel past the edge should not
		// lose the click.
		const uint64_t scaledX = static_cast<uint64_t>(outputX) * internalWidth / outputWidth;
		const uint64_t scaledY = static_cast<uint64_t>(outputY) * internalHeight / outputHeight;
		return { static_cast<uint32_t>(std::min<uint64_t>(scaledX, internalWidth - 1)),
			static_cast<uint32_t>(std::min<uint64_t>(scaledY, internalHeight - 1)) };
	}

	nvrhi::IStagingTexture* EntityPicker::GetStaging(nvrhi::IDevice& device)
	{
		if (m_Staging && m_Staging->getDesc().format == nvrhi::Format::R32_UINT)
		{
			return m_Staging;
		}
		m_Staging = nullptr;
		nvrhi::TextureDesc description;
		description.width = 1;
		description.height = 1;
		description.setFormat(nvrhi::Format::R32_UINT);
		description.isRenderTarget = false;
		description.initialState = nvrhi::ResourceStates::CopyDest;
		m_Staging = device.createStagingTexture(description, nvrhi::CpuAccessMode::Read);
		if (!m_Staging)
		{
			BS_CORE_ERROR_TAG("Editor", "the pick readback texture could not be created");
		}
		return m_Staging;
	}

	std::optional<uint32_t> EntityPicker::ReadBack()
	{
		if (m_Device == nullptr || !m_Staging)
		{
			return std::nullopt;
		}

		// Section 6.12.2 step 3: the copy has to have run. The frame counter above is what
		// arranges that, and the wait makes it certain rather than likely.
		m_Device->waitForIdle();

		size_t rowPitch = 0;
		void* mapped = m_Device->mapStagingTexture(m_Staging, nvrhi::TextureSlice(), nvrhi::CpuAccessMode::Read, &rowPitch);
		if (mapped == nullptr)
		{
			return std::nullopt;
		}
		// Read the value before unmapping: the mapping stops being valid with the call.
		const uint32_t pickId = *static_cast<const uint32_t*>(mapped);
		m_Device->unmapStagingTexture(m_Staging);
		return pickId;
	}

	std::optional<Basalt::UUID> EntityPicker::Resolve(uint32_t pickId, const std::vector<Basalt::UUID>& pickIds)
	{
		// Section 6.12.1: 0 is "not pickable" -- empty space, the sky, or a pixel nothing
		// drew -- and an id is its index in the table the frame rendered.
		if (pickId == 0 || pickId >= pickIds.size())
		{
			return std::nullopt;
		}
		return pickIds[pickId];
	}
} // namespace Basalt::Editor
