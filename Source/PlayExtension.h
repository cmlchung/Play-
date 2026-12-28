#pragma once

#include <memory>
#include <string>
#include "Types.h"

class CPS2VM;
class CIopBios;

namespace Iop
{
	class CUsbDevice;
}

struct PlayOverlayState
{
	enum class Mode : uint8
	{
		Hidden = 0,
		Active = 1,
		Standby = 2,
		Spectating = 3,
		Replay = 4,
	};

	Mode mode = Mode::Hidden;
	bool visible = false;
	bool spectating = false;
	bool stallActive = false;
	uint32 replaySpeedPercent = 100u;
	bool replayPaused = false;
	bool replayEnded = false;
	uint32 viewedInputMask = 0u;
	int32 pingMs = -1;
	std::string viewing;
	std::string teamBlue;
	std::string teamRed;
	std::string nextUp;
	std::string stallText;
};

class IPlayExtension
{
public:
	virtual ~IPlayExtension() = default;

	virtual void ResetAndConfigure(CPS2VM& vm) = 0;
	virtual void OnExecutableChange(CPS2VM& vm) = 0;
	virtual void UpdateWidescreenPatch(CPS2VM& vm) = 0;

	virtual bool IsReplayPaused() const = 0;
	virtual void TickReplayPaused(CPS2VM& vm) = 0;
	virtual bool IsAudioMutedForFastForward() const = 0;
	virtual bool IsFastForwarding() const = 0;
	virtual bool IsRenderSkipped(const uint8* eeRam) const = 0;
	virtual bool ConsumeSuppressFlip() = 0;
	virtual bool ShouldSkipFrameLimit() const = 0;
	virtual uint32 GetReplaySpeedPercent() const = 0;
	virtual int ConsumePacingSleepMs() = 0;
	virtual void OnVBlankPostFrame(CPS2VM& vm, bool fastStep) = 0;
	virtual bool IsFrameDone(const uint8* eeRam) const = 0;

	virtual PlayOverlayState GetOverlayState() const = 0;
};

// Implemented by optional extension library when linked, or PlayExtensionStub.cpp in standalone builds.
std::unique_ptr<IPlayExtension> CreatePlayExtension();
std::unique_ptr<Iop::CUsbDevice> CreatePlayUsbExtensionDevice(CIopBios& bios, uint8* ram);
