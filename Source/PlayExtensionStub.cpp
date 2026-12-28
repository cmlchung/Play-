#include "PlayExtension.h"
#include "iop/UsbDevice.h"

namespace
{
	class CPlayExtensionStub final : public IPlayExtension
	{
	public:
		void ResetAndConfigure(CPS2VM&) override {}
		void OnExecutableChange(CPS2VM&) override {}
		void UpdateWidescreenPatch(CPS2VM&) override {}

		bool IsReplayPaused() const override { return false; }
		void TickReplayPaused(CPS2VM&) override {}
		bool IsAudioMutedForFastForward() const override { return false; }
		bool IsFastForwarding() const override { return false; }
		bool IsRenderSkipped(const uint8*) const override { return false; }
		bool ConsumeSuppressFlip() override { return false; }
		bool ShouldSkipFrameLimit() const override { return false; }
		uint32 GetReplaySpeedPercent() const override { return 100u; }
		int ConsumePacingSleepMs() override { return 0; }
		void OnVBlankPostFrame(CPS2VM&, bool) override {}
		bool IsFrameDone(const uint8*) const override { return false; }

		PlayOverlayState GetOverlayState() const override { return {}; }
	};
}

std::unique_ptr<IPlayExtension> CreatePlayExtension()
{
	return std::make_unique<CPlayExtensionStub>();
}

std::unique_ptr<Iop::CUsbDevice> CreatePlayUsbExtensionDevice(CIopBios&, uint8*)
{
	return nullptr;
}
