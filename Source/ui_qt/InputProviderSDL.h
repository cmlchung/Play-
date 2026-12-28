#pragma once

#include "input/InputProvider.h"
#include "signal/Signal.h"
#include <array>
#include <atomic>
#include <condition_variable>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

struct SDL_Gamepad;
struct SDL_Joystick;

class CInputProviderSDL : public CInputProvider
{
public:
	static constexpr uint32 PROVIDER_ID = 'sdl3';
	static constexpr uint32 MAX_DEVICES = 8;

	// Order intentionally matches legacy CInputProviderXInput::KEYID (0..19)
	// so existing XInput profiles migrate seamlessly.
	enum KEYID : uint32
	{
		KEYID_LTHUMB_X = 0,
		KEYID_LTHUMB_Y,
		KEYID_RTHUMB_X,
		KEYID_RTHUMB_Y,
		KEYID_LTRIGGER,
		KEYID_RTRIGGER,
		KEYID_DPAD_UP,
		KEYID_DPAD_DOWN,
		KEYID_DPAD_LEFT,
		KEYID_DPAD_RIGHT,
		KEYID_START,
		KEYID_BACK,
		KEYID_LTHUMB,
		KEYID_RTHUMB,
		KEYID_LSHOULDER,
		KEYID_RSHOULDER,
		KEYID_SOUTH, // Cross / A
		KEYID_EAST,  // Circle / B
		KEYID_WEST,  // Square / X
		KEYID_NORTH, // Triangle / Y
		KEYID_MAX,

		// Fallback ranges for non-gamepad raw joysticks
		KEYID_RAW_BUTTON_BASE = 0x1000,
		KEYID_RAW_AXIS_BASE = 0x2000,
		KEYID_RAW_HAT_BASE = 0x3000,
	};

	CInputProviderSDL();
	virtual ~CInputProviderSDL();

	uint32 GetId() const override;
	std::string GetTargetDescription(const BINDINGTARGET&) const override;
	std::vector<DEVICEINFO> GetDevices() const override;
	void SetVibration(DeviceIdType deviceId, uint8 largeMotor, uint8 smallMotor) override;

	bool HasConnectedGamepad() const;
	std::string GetPrimaryGamepadName() const;
	static std::string SanitizeProfileName(const std::string& rawName);

	static BINDINGTARGET MakeBindingTarget(uint32 deviceSlot, KEYID keyId);
	static BINDINGTARGET MakeMotorTarget(uint32 deviceSlot);

	using OnGamepadConnectionChangedSignal = Framework::CSignal<void(bool hasGamepad)>;
	using OnGamepadConnectionChangedConnection = OnGamepadConnectionChangedSignal::Connection;
	OnGamepadConnectionChangedSignal OnGamepadConnectionChanged;

private:
	struct DEVICE_SLOT
	{
		bool connected = false;
		bool isGamepad = false;
		uint32 instanceId = 0;
		SDL_Gamepad* gamepad = nullptr;
		SDL_Joystick* joystick = nullptr;
		std::string name;
		bool lTriggerPressed = false;
		bool rTriggerPressed = false;
		uint32 pressedButtonMask = 0;
	};

	struct RUMBLE_REQUEST
	{
		uint32 slot = 0;
		uint8 largeMotor = 0;
		uint8 smallMotor = 0;
	};

	struct RESET_STATE
	{
		bool needed = false;
		uint32 slot = 0;
		bool prevLTrig = false;
		bool prevRTrig = false;
		uint32 prevMask = 0;
	};

	void PollThreadProc();
	void OpenDevice(uint32 instanceId);
	void CloseDeviceByInstanceId(uint32 instanceId);
	RESET_STATE CloseSlotUnlocked(uint32 slot, bool resetInputs);
	void EmitResetInputs(const RESET_STATE& reset);
	int FindSlotByInstanceIdUnlocked(uint32 instanceId) const;
	bool HasConnectedGamepadUnlocked() const;
	void LoadExternalMappings();

	void ReportButton(uint32 slot, uint32 keyId, bool pressed);
	void ReportAxis(uint32 slot, uint32 keyId, int32 rawValue);
	void ReportPovHat(uint32 slot, uint32 keyId, uint8 sdlHatValue);

	static const char* g_keyNames[KEYID_MAX];

	std::atomic<bool> m_pollingEnabled{true};
	std::thread m_pollingThread;

	mutable std::mutex m_devicesMutex;
	std::array<DEVICE_SLOT, MAX_DEVICES> m_slots;

	std::mutex m_rumbleMutex;
	std::vector<RUMBLE_REQUEST> m_rumbleQueue;

	std::mutex m_initMutex;
	std::condition_variable m_initCv;
	bool m_initialized = false;
};
