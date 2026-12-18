#pragma once

#include "Basalt/Core/UUID.h"
#include "Basalt/Renderer/SceneRenderer.h"

#include <nvrhi/nvrhi.h>

#include <array>
#include <cstddef>
#include <optional>
#include <utility>
#include <vector>

namespace Basalt
{
	struct RenderScene;
	class SceneRenderer;
} // namespace Basalt

namespace Basalt::Editor
{
	/// Section 6.12.2: click picking, which reads the entity ID pass rather than tracing
	/// a ray against the triangles.
	///
	/// The picker is a pass hook of its own, registered at `PassHookPoint::AfterPrepass`
	/// *after* the entity ID pass (section 6.12.1), so the copy of the one texel under the
	/// cursor is recorded into the frame's own command list right after the pass that
	/// filled it. That is not a convenience: NVRHI tracks a texture's layout per command
	/// list, and a second command list copying out of a texture the renderer draws into
	/// leaves the renderer's list with a layout it does not know about.
	///
	/// The readback is asynchronous, so a click costs frames of latency:
	///
	///   1. frame N: `RequestPick` scales the point into the renderer's internal
	///      resolution; the frame renders, and `Execute` copies that texel into a staging
	///      texture and keeps the `PickIdToEntity` table of the frame;
	///   2. frame N+2: `PollResult` maps the staging texture, resolves the PickId through
	///      the table it kept, and returns the entity -- or the null UUID when the pixel
	///      was empty space.
	///
	/// The table is kept because the one that was current when the click landed is not the
	/// one that is current two frames later: an entity can be created or destroyed in
	/// between, and an index into the wrong table would select the wrong entity. Three
	/// slots is more than the two frames of latency need.
	///
	/// A second click while a pick is in flight is dropped (section 6.12.2), so only one
	/// request is ever in flight and the class needs no queue.
	///
	/// Main thread only. Not for the runtime, which has no cursor and registers no hooks.
	class EntityPicker final : public Basalt::RenderPassHook
	{
	public:
		/// Asks for the entity under a point of a viewport, in output pixels with the
		/// origin at the top left, which is what ImGui reports. The next frame that
		/// renders copies that texel out.
		///
		/// Returns false when a pick is still in flight, in which case the click is
		/// dropped.
		bool RequestPick(Basalt::SceneRenderer& renderer, uint32_t outputX, uint32_t outputY);

		/// Returns nothing while the pick is still in flight. Once it is ready the answer
		/// is always there: the entity under the pixel, or the null UUID when the pixel was
		/// empty space and the caller should clear the selection (section 6.12.2).
		///
		/// Call it once per frame after the viewport rendered.
		std::optional<Basalt::UUID> PollResult();

		/// Section 6.12.2's synchronous path, for the `viewport.pick` RPC: renders the
		/// frame -- which is where the copy of the texel is recorded -- waits for the device
		/// and answers now. The null UUID is empty space, as it is everywhere else.
		///
		/// It renders, so it is for a caller that has nothing on screen yet: a frame that is
		/// already rendered does not get a second copy.
		[[nodiscard]] Basalt::UUID PickImmediate(
			Basalt::SceneRenderer& renderer, const Basalt::RenderScene& scene, uint32_t outputX, uint32_t outputY);

		/// Forgets any pick in flight. The scene is being replaced, so an index into its
		/// old table would mean nothing.
		void Cancel();

		/// True while a pick is in flight, which is when a new click is dropped.
		[[nodiscard]] bool IsPending() const { return m_Pending; }

		// Section 6.6.10: records the copy of the pending pick into the frame's command
		// list. It does nothing when no pick is waiting.
		void Execute(nvrhi::ICommandList* commandList, const Basalt::RenderContext& context) override;

		[[nodiscard]] const char* GetName() const override { return "PickReadback"; }

	private:
		struct Slot
		{
			// The table of the frame the click landed on, by value: it is not the current
			// one by the time the readback completes.
			std::vector<Basalt::UUID> PickIds;
			// The pick's coordinates in the renderer's internal resolution.
			uint32_t X = 0;
			uint32_t Y = 0;
			// How many frames have passed since the copy was recorded.
			uint32_t FramesWaiting = 0;
			// True once the frame has recorded the copy.
			bool CopyIssued = false;
		};

		// Section 6.12.2's three-slot ring: the table of frame N has to outlive the two
		// frames of latency the readback costs.
		static constexpr std::size_t SlotCount = 3;
		// The frames that pass before the copy can be read: one for the frame that
		// recorded it to run, and one more for section 6.12.2's "two frames later" (the
		// read itself waits on the device, so this is about the frame count, not about
		// safety).
		static constexpr uint32_t FramesUntilReadable = 2;

		// Scales an output-pixel point into the renderer's internal resolution and clamps
		// it inside the buffer.
		[[nodiscard]] static std::pair<uint32_t, uint32_t> ToInternal(Basalt::SceneRenderer& renderer, uint32_t outputX, uint32_t outputY);

		// The 1x1 R32_UINT staging texture, made on the frame's device.
		[[nodiscard]] nvrhi::IStagingTexture* GetStaging(nvrhi::IDevice& device);

		// Maps the staging texture and reads the PickId out of it.
		[[nodiscard]] std::optional<uint32_t> ReadBack();

		// Resolves a PickId through a table: 0 is empty space, and an index the table does
		// not hold means the entity was destroyed since the frame was rendered.
		[[nodiscard]] static std::optional<Basalt::UUID> Resolve(uint32_t pickId, const std::vector<Basalt::UUID>& pickIds);

		std::array<Slot, SlotCount> m_Slots;
		// The slot the current pick is in, or SlotCount when none is pending.
		std::size_t m_Active = SlotCount;
		bool m_Pending = false;
		nvrhi::StagingTextureHandle m_Staging;
		// The device of the frame that recorded the copy, which is what the mapping and
		// the wait go through. Null until one has.
		nvrhi::IDevice* m_Device = nullptr;
	};
} // namespace Basalt::Editor
