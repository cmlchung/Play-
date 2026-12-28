#include "InputProviderSDL.h"
#include "AppConfig.h"
#include "Log.h"
#include "PathUtils.h"
#include "string_format.h"
#include <SDL3/SDL.h>
#include <algorithm>
#include <chrono>

#define LOG_NAME ("input_sdl")

static constexpr int32 TRIGGER_THRESHOLD = 16384; // 50% pull

// clang-format off
const char* CInputProviderSDL::g_keyNames[CInputProviderSDL::KEYID_MAX] =
{
	"Left Stick (X Axis)",
	"Left Stick (Y Axis)",
	"Right Stick (X Axis)",
	"Right Stick (Y Axis)",
	"L2 / LT",
	"R2 / RT",
	"D-Pad Up",
	"D-Pad Down",
	"D-Pad Left",
	"D-Pad Right",
	"Start / Options",
	"Select / Share",
	"L3",
	"R3",
	"L1 / LB",
	"R1 / RB",
	"Cross / A",
	"Circle / B",
	"Square / X",
	"Triangle / Y"
};
// clang-format on

static CInputProviderSDL::KEYID MapSdlGamepadButton(uint8 button)
{
	switch(button)
	{
	case SDL_GAMEPAD_BUTTON_SOUTH:
		return CInputProviderSDL::KEYID_SOUTH;
	case SDL_GAMEPAD_BUTTON_EAST:
		return CInputProviderSDL::KEYID_EAST;
	case SDL_GAMEPAD_BUTTON_WEST:
		return CInputProviderSDL::KEYID_WEST;
	case SDL_GAMEPAD_BUTTON_NORTH:
		return CInputProviderSDL::KEYID_NORTH;
	case SDL_GAMEPAD_BUTTON_BACK:
		return CInputProviderSDL::KEYID_BACK;
	case SDL_GAMEPAD_BUTTON_START:
		return CInputProviderSDL::KEYID_START;
	case SDL_GAMEPAD_BUTTON_LEFT_STICK:
		return CInputProviderSDL::KEYID_LTHUMB;
	case SDL_GAMEPAD_BUTTON_RIGHT_STICK:
		return CInputProviderSDL::KEYID_RTHUMB;
	case SDL_GAMEPAD_BUTTON_LEFT_SHOULDER:
		return CInputProviderSDL::KEYID_LSHOULDER;
	case SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER:
		return CInputProviderSDL::KEYID_RSHOULDER;
	case SDL_GAMEPAD_BUTTON_DPAD_UP:
		return CInputProviderSDL::KEYID_DPAD_UP;
	case SDL_GAMEPAD_BUTTON_DPAD_DOWN:
		return CInputProviderSDL::KEYID_DPAD_DOWN;
	case SDL_GAMEPAD_BUTTON_DPAD_LEFT:
		return CInputProviderSDL::KEYID_DPAD_LEFT;
	case SDL_GAMEPAD_BUTTON_DPAD_RIGHT:
		return CInputProviderSDL::KEYID_DPAD_RIGHT;
	default:
		return CInputProviderSDL::KEYID_MAX;
	}
}

CInputProviderSDL::CInputProviderSDL()
{
	m_pollingThread = std::thread([this]() { PollThreadProc(); });

	// Wait until SDL_Init and initial connected gamepads are enumerated
	// so startup auto-detection immediately sees connected controllers.
	std::unique_lock<std::mutex> lock(m_initMutex);
	m_initCv.wait(lock, [this]() { return m_initialized; });
}

CInputProviderSDL::~CInputProviderSDL()
{
	m_pollingEnabled = false;
	if(m_pollingThread.joinable())
	{
		m_pollingThread.join();
	}
}

uint32 CInputProviderSDL::GetId() const
{
	return PROVIDER_ID;
}

std::string CInputProviderSDL::GetTargetDescription(const BINDINGTARGET& target) const
{
	const uint32 slot = target.deviceId[0];
	std::string deviceLabel;
	{
		std::lock_guard<std::mutex> lock(m_devicesMutex);
		if(slot < MAX_DEVICES && m_slots[slot].connected && !m_slots[slot].name.empty())
		{
			deviceLabel = string_format("Gamepad %u (%s)", slot + 1, m_slots[slot].name.c_str());
		}
		else
		{
			deviceLabel = string_format("Gamepad %u", slot + 1);
		}
	}

	if(target.keyId < KEYID_MAX)
	{
		return string_format("%s : %s", deviceLabel.c_str(), g_keyNames[target.keyId]);
	}
	if(target.keyId >= KEYID_RAW_HAT_BASE)
	{
		return string_format("%s : Hat %u", deviceLabel.c_str(), target.keyId - KEYID_RAW_HAT_BASE);
	}
	if(target.keyId >= KEYID_RAW_AXIS_BASE)
	{
		return string_format("%s : Axis %u", deviceLabel.c_str(), target.keyId - KEYID_RAW_AXIS_BASE);
	}
	if(target.keyId >= KEYID_RAW_BUTTON_BASE)
	{
		return string_format("%s : Button %u", deviceLabel.c_str(), target.keyId - KEYID_RAW_BUTTON_BASE);
	}
	return string_format("%s : Key %u", deviceLabel.c_str(), target.keyId);
}

std::vector<DEVICEINFO> CInputProviderSDL::GetDevices() const
{
	std::vector<DEVICEINFO> devices;
	std::lock_guard<std::mutex> lock(m_devicesMutex);
	for(uint32 slot = 0; slot < MAX_DEVICES; ++slot)
	{
		const auto& s = m_slots[slot];
		if(!s.connected) continue;
		DeviceIdType deviceId = {slot, 0, 0, 0, 0, 0};
		std::string label = s.name.empty()
		                        ? string_format("SDL Gamepad %u", slot + 1)
		                        : string_format("SDL Gamepad %u (%s)", slot + 1, s.name.c_str());
		devices.push_back({PROVIDER_ID, deviceId, label});
	}
	return devices;
}

void CInputProviderSDL::SetVibration(DeviceIdType deviceId, uint8 largeMotor, uint8 smallMotor)
{
	const uint32 slot = deviceId[0];
	if(slot >= MAX_DEVICES) return;
	std::lock_guard<std::mutex> lock(m_rumbleMutex);
	m_rumbleQueue.push_back({slot, largeMotor, smallMotor});
}

bool CInputProviderSDL::HasConnectedGamepad() const
{
	std::lock_guard<std::mutex> lock(m_devicesMutex);
	return HasConnectedGamepadUnlocked();
}

std::string CInputProviderSDL::GetPrimaryGamepadName() const
{
	std::lock_guard<std::mutex> lock(m_devicesMutex);
	for(uint32 slot = 0; slot < MAX_DEVICES; ++slot)
	{
		if(m_slots[slot].connected && m_slots[slot].isGamepad && !m_slots[slot].name.empty())
		{
			return m_slots[slot].name;
		}
	}
	for(uint32 slot = 0; slot < MAX_DEVICES; ++slot)
	{
		if(m_slots[slot].connected && !m_slots[slot].name.empty())
		{
			return m_slots[slot].name;
		}
	}
	return {};
}

std::string CInputProviderSDL::SanitizeProfileName(const std::string& rawName)
{
	std::string out;
	out.reserve(rawName.size());
	bool prevSpace = true;
	for(unsigned char ch : rawName)
	{
		const bool isAlnum = (ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9');
		if(isAlnum || ch == '-' || ch == '_')
		{
			out.push_back(static_cast<char>(ch));
			prevSpace = false;
		}
		else if(!prevSpace)
		{
			// Replace spaces, dots (avoid fs::path::replace_extension truncation), and forbidden filename chars with a single space
			out.push_back(' ');
			prevSpace = true;
		}
	}
	while(!out.empty() && (out.back() == ' ' || out.back() == '-' || out.back() == '_'))
	{
		out.pop_back();
	}
	while(!out.empty() && (out.front() == ' ' || out.front() == '-' || out.front() == '_'))
	{
		out.erase(out.begin());
	}
	constexpr size_t kMaxProfileLen = 48;
	if(out.size() > kMaxProfileLen)
	{
		out.resize(kMaxProfileLen);
		while(!out.empty() && out.back() == ' ')
		{
			out.pop_back();
		}
	}
	std::string lower = out;
	for(char& c : lower)
	{
		if(c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
	}
	if(out.empty() || lower == "default")
	{
		return "Controller";
	}
	return out;
}

bool CInputProviderSDL::HasConnectedGamepadUnlocked() const
{
	for(const auto& slot : m_slots)
	{
		if(slot.connected && slot.isGamepad)
		{
			return true;
		}
	}
	return false;
}

BINDINGTARGET CInputProviderSDL::MakeBindingTarget(uint32 deviceSlot, KEYID keyId)
{
	DeviceIdType deviceId = {deviceSlot, 0, 0, 0, 0, 0};
	const bool isAxis = (keyId == KEYID_LTHUMB_X || keyId == KEYID_LTHUMB_Y ||
	                     keyId == KEYID_RTHUMB_X || keyId == KEYID_RTHUMB_Y);
	return BINDINGTARGET(PROVIDER_ID, deviceId, keyId,
	                     isAxis ? BINDINGTARGET::KEYTYPE::AXIS : BINDINGTARGET::KEYTYPE::BUTTON);
}

BINDINGTARGET CInputProviderSDL::MakeMotorTarget(uint32 deviceSlot)
{
	DeviceIdType deviceId = {deviceSlot, 0, 0, 0, 0, 0};
	return BINDINGTARGET(PROVIDER_ID, deviceId, static_cast<uint32>(-1), BINDINGTARGET::KEYTYPE::MOTOR);
}

void CInputProviderSDL::LoadExternalMappings()
{
	// Optionally load a user-supplied gamecontrollerdb.txt from Play Data Files or app dir.
	auto tryLoad = [](const fs::path& path) {
		if(fs::exists(path))
		{
			auto pathStr = Framework::PathUtils::GetNativeStringFromPath(path);
			int added = SDL_AddGamepadMappingsFromFile(pathStr.c_str());
			if(added >= 0)
			{
				CLog::GetInstance().Print(LOG_NAME, "Loaded %d SDL gamepad mappings from %s.\r\n", added, pathStr.c_str());
			}
		}
	};

	tryLoad(CAppConfig::GetInstance().GetBasePath() / "gamecontrollerdb.txt");
	if(const char* basePath = SDL_GetBasePath())
	{
		tryLoad(fs::path(basePath) / "gamecontrollerdb.txt");
	}
}

int CInputProviderSDL::FindSlotByInstanceIdUnlocked(uint32 instanceId) const
{
	for(uint32 i = 0; i < MAX_DEVICES; ++i)
	{
		if(m_slots[i].connected && m_slots[i].instanceId == instanceId)
		{
			return static_cast<int>(i);
		}
	}
	return -1;
}

void CInputProviderSDL::OpenDevice(uint32 instanceId)
{
	bool prevHasGamepad = false;
	bool newHasGamepad = false;
	bool opened = false;

	{
		std::lock_guard<std::mutex> lock(m_devicesMutex);
		prevHasGamepad = HasConnectedGamepadUnlocked();

		const int existingSlot = FindSlotByInstanceIdUnlocked(instanceId);
		if(existingSlot >= 0)
		{
			// Already open; if it was raw joystick and is now recognized as a gamepad, upgrade it.
			auto& slot = m_slots[existingSlot];
			if(!slot.isGamepad && SDL_IsGamepad(instanceId))
			{
				if(slot.joystick)
				{
					SDL_CloseJoystick(slot.joystick);
					slot.joystick = nullptr;
				}
				slot.gamepad = SDL_OpenGamepad(instanceId);
				if(slot.gamepad)
				{
					slot.isGamepad = true;
					const char* name = SDL_GetGamepadName(slot.gamepad);
					slot.name = name ? name : "";
					opened = true;
				}
			}
			newHasGamepad = HasConnectedGamepadUnlocked();
		}
		else
		{
			int freeSlot = -1;
			for(uint32 i = 0; i < MAX_DEVICES; ++i)
			{
				if(!m_slots[i].connected)
				{
					freeSlot = static_cast<int>(i);
					break;
				}
			}
			if(freeSlot >= 0)
			{
				auto& slot = m_slots[freeSlot];
				if(SDL_IsGamepad(instanceId))
				{
					SDL_Gamepad* gp = SDL_OpenGamepad(instanceId);
					if(gp)
					{
						slot.connected = true;
						slot.isGamepad = true;
						slot.instanceId = instanceId;
						slot.gamepad = gp;
						slot.joystick = nullptr;
						const char* name = SDL_GetGamepadName(gp);
						slot.name = name ? name : "";
						slot.lTriggerPressed = false;
						slot.rTriggerPressed = false;
						slot.pressedButtonMask = 0;
						opened = true;
						CLog::GetInstance().Print(LOG_NAME, "Connected SDL gamepad slot %d: %s\r\n", freeSlot, slot.name.c_str());
					}
				}
				else
				{
					SDL_Joystick* joy = SDL_OpenJoystick(instanceId);
					if(joy)
					{
						slot.connected = true;
						slot.isGamepad = false;
						slot.instanceId = instanceId;
						slot.gamepad = nullptr;
						slot.joystick = joy;
						const char* name = SDL_GetJoystickName(joy);
						slot.name = name ? name : "";
						slot.lTriggerPressed = false;
						slot.rTriggerPressed = false;
						slot.pressedButtonMask = 0;
						opened = true;
						CLog::GetInstance().Print(LOG_NAME, "Connected SDL raw joystick slot %d: %s\r\n", freeSlot, slot.name.c_str());
					}
				}
			}
			newHasGamepad = HasConnectedGamepadUnlocked();
		}
	}

	if(opened)
	{
		OnGamepadConnectionChanged(newHasGamepad);
	}
}

CInputProviderSDL::RESET_STATE CInputProviderSDL::CloseSlotUnlocked(uint32 slotIdx, bool resetInputs)
{
	RESET_STATE reset;
	auto& slot = m_slots[slotIdx];
	if(!slot.connected) return reset;

	const bool wasGamepad = slot.isGamepad;
	if(slot.gamepad)
	{
		SDL_CloseGamepad(slot.gamepad);
		slot.gamepad = nullptr;
	}
	if(slot.joystick)
	{
		SDL_CloseJoystick(slot.joystick);
		slot.joystick = nullptr;
	}

	if(resetInputs && wasGamepad)
	{
		reset.needed = true;
		reset.slot = slotIdx;
		reset.prevMask = slot.pressedButtonMask;
		reset.prevLTrig = slot.lTriggerPressed;
		reset.prevRTrig = slot.rTriggerPressed;
	}

	slot.connected = false;
	slot.isGamepad = false;
	slot.instanceId = 0;
	slot.name.clear();
	slot.lTriggerPressed = false;
	slot.rTriggerPressed = false;
	slot.pressedButtonMask = 0;

	return reset;
}

void CInputProviderSDL::EmitResetInputs(const RESET_STATE& reset)
{
	if(!reset.needed) return;
	ReportAxis(reset.slot, KEYID_LTHUMB_X, 0);
	ReportAxis(reset.slot, KEYID_LTHUMB_Y, 0);
	ReportAxis(reset.slot, KEYID_RTHUMB_X, 0);
	ReportAxis(reset.slot, KEYID_RTHUMB_Y, 0);
	if(reset.prevLTrig) ReportButton(reset.slot, KEYID_LTRIGGER, false);
	if(reset.prevRTrig) ReportButton(reset.slot, KEYID_RTRIGGER, false);
	for(uint32 k = KEYID_DPAD_UP; k < KEYID_MAX; ++k)
	{
		if(reset.prevMask & (1u << k))
		{
			ReportButton(reset.slot, k, false);
		}
	}
}

void CInputProviderSDL::CloseDeviceByInstanceId(uint32 instanceId)
{
	bool prevHasGamepad = false;
	bool newHasGamepad = false;
	bool closed = false;
	RESET_STATE reset;

	{
		std::lock_guard<std::mutex> lock(m_devicesMutex);
		prevHasGamepad = HasConnectedGamepadUnlocked();
		const int slotIdx = FindSlotByInstanceIdUnlocked(instanceId);
		if(slotIdx >= 0)
		{
			CLog::GetInstance().Print(LOG_NAME, "Disconnected SDL device slot %d (%s)\r\n", slotIdx, m_slots[slotIdx].name.c_str());
			reset = CloseSlotUnlocked(static_cast<uint32>(slotIdx), true);
			closed = true;
		}
		newHasGamepad = HasConnectedGamepadUnlocked();
	}

	EmitResetInputs(reset);

	if(closed)
	{
		OnGamepadConnectionChanged(newHasGamepad);
	}
}

void CInputProviderSDL::PollThreadProc()
{
	// Qt owns the window, so SDL must allow background joystick/gamepad events.
	SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");
	SDL_SetHint(SDL_HINT_JOYSTICK_HIDAPI, "1");
	SDL_SetHint(SDL_HINT_JOYSTICK_HIDAPI_PS4, "1");
	SDL_SetHint(SDL_HINT_JOYSTICK_HIDAPI_PS5, "1");
	SDL_SetHint(SDL_HINT_JOYSTICK_HIDAPI_SWITCH, "1");
	SDL_SetHint(SDL_HINT_JOYSTICK_HIDAPI_XBOX, "1");
	SDL_SetHint(SDL_HINT_JOYSTICK_ENHANCED_REPORTS, "1");

	const bool sdlOk = SDL_InitSubSystem(SDL_INIT_GAMEPAD | SDL_INIT_JOYSTICK);
	if(!sdlOk)
	{
		CLog::GetInstance().Warn(LOG_NAME, "SDL_Init failed: %s\r\n", SDL_GetError());
		{
			std::lock_guard<std::mutex> lock(m_initMutex);
			m_initialized = true;
		}
		m_initCv.notify_all();
		return;
	}

	LoadExternalMappings();

	// Enumerate any controllers already attached at startup.
	SDL_UpdateGamepads();
	int joyCount = 0;
	if(SDL_JoystickID* joys = SDL_GetJoysticks(&joyCount))
	{
		for(int i = 0; i < joyCount; ++i)
		{
			OpenDevice(joys[i]);
		}
		SDL_free(joys);
	}

	// Drain initial connection events generated during SDL_Init so we don't duplicate opens.
	SDL_Event initEv;
	while(SDL_PollEvent(&initEv))
	{
		if(initEv.type == SDL_EVENT_GAMEPAD_ADDED || initEv.type == SDL_EVENT_JOYSTICK_ADDED)
		{
			OpenDevice(initEv.jdevice.which);
		}
	}

	{
		std::lock_guard<std::mutex> lock(m_initMutex);
		m_initialized = true;
	}
	m_initCv.notify_all();

	while(m_pollingEnabled)
	{
		// Process queued vibration updates on the SDL thread.
		std::vector<RUMBLE_REQUEST> rumbles;
		{
			std::lock_guard<std::mutex> lock(m_rumbleMutex);
			rumbles.swap(m_rumbleQueue);
		}
		if(!rumbles.empty())
		{
			std::lock_guard<std::mutex> lock(m_devicesMutex);
			for(const auto& req : rumbles)
			{
				if(req.slot >= MAX_DEVICES || !m_slots[req.slot].connected) continue;
				const uint16 lowFreq = static_cast<uint16>(req.largeMotor) * 257u;
				const uint16 highFreq = static_cast<uint16>(req.smallMotor) * 257u;
				const uint32 durationMs = (lowFreq || highFreq) ? 2000u : 0u;
				if(m_slots[req.slot].gamepad)
				{
					SDL_RumbleGamepad(m_slots[req.slot].gamepad, lowFreq, highFreq, durationMs);
				}
				else if(m_slots[req.slot].joystick)
				{
					SDL_RumbleJoystick(m_slots[req.slot].joystick, lowFreq, highFreq, durationMs);
				}
			}
		}

		SDL_Event event;
		while(SDL_PollEvent(&event))
		{
			switch(event.type)
			{
			case SDL_EVENT_GAMEPAD_ADDED:
			case SDL_EVENT_JOYSTICK_ADDED:
				OpenDevice(event.jdevice.which);
				break;

			case SDL_EVENT_GAMEPAD_REMOVED:
			case SDL_EVENT_JOYSTICK_REMOVED:
				CloseDeviceByInstanceId(event.jdevice.which);
				break;

			case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
			case SDL_EVENT_GAMEPAD_BUTTON_UP:
			{
				const bool pressed = (event.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN);
				const KEYID keyId = MapSdlGamepadButton(event.gbutton.button);
				if(keyId == KEYID_MAX) break;

				int slotIdx = -1;
				{
					std::lock_guard<std::mutex> lock(m_devicesMutex);
					slotIdx = FindSlotByInstanceIdUnlocked(event.gbutton.which);
					if(slotIdx >= 0)
					{
						if(pressed)
							m_slots[slotIdx].pressedButtonMask |= (1u << keyId);
						else
							m_slots[slotIdx].pressedButtonMask &= ~(1u << keyId);
					}
				}
				if(slotIdx >= 0)
				{
					ReportButton(static_cast<uint32>(slotIdx), keyId, pressed);
				}
				break;
			}

			case SDL_EVENT_GAMEPAD_AXIS_MOTION:
			{
				int slotIdx = -1;
				bool emitTrigger = false;
				KEYID triggerKey = KEYID_MAX;
				bool triggerPressed = false;
				KEYID axisKey = KEYID_MAX;

				{
					std::lock_guard<std::mutex> lock(m_devicesMutex);
					slotIdx = FindSlotByInstanceIdUnlocked(event.gaxis.which);
					if(slotIdx >= 0)
					{
						auto& slot = m_slots[slotIdx];
						switch(event.gaxis.axis)
						{
						case SDL_GAMEPAD_AXIS_LEFTX:
							axisKey = KEYID_LTHUMB_X;
							break;
						case SDL_GAMEPAD_AXIS_LEFTY:
							axisKey = KEYID_LTHUMB_Y;
							break;
						case SDL_GAMEPAD_AXIS_RIGHTX:
							axisKey = KEYID_RTHUMB_X;
							break;
						case SDL_GAMEPAD_AXIS_RIGHTY:
							axisKey = KEYID_RTHUMB_Y;
							break;
						case SDL_GAMEPAD_AXIS_LEFT_TRIGGER:
							triggerPressed = (event.gaxis.value >= TRIGGER_THRESHOLD);
							if(triggerPressed != slot.lTriggerPressed)
							{
								slot.lTriggerPressed = triggerPressed;
								emitTrigger = true;
								triggerKey = KEYID_LTRIGGER;
							}
							break;
						case SDL_GAMEPAD_AXIS_RIGHT_TRIGGER:
							triggerPressed = (event.gaxis.value >= TRIGGER_THRESHOLD);
							if(triggerPressed != slot.rTriggerPressed)
							{
								slot.rTriggerPressed = triggerPressed;
								emitTrigger = true;
								triggerKey = KEYID_RTRIGGER;
							}
							break;
						default:
							break;
						}
					}
				}

				if(slotIdx >= 0)
				{
					if(axisKey != KEYID_MAX)
					{
						ReportAxis(static_cast<uint32>(slotIdx), axisKey, event.gaxis.value);
					}
					else if(emitTrigger)
					{
						ReportButton(static_cast<uint32>(slotIdx), triggerKey, triggerPressed);
					}
				}
				break;
			}

			case SDL_EVENT_JOYSTICK_BUTTON_DOWN:
			case SDL_EVENT_JOYSTICK_BUTTON_UP:
			{
				int slotIdx = -1;
				{
					std::lock_guard<std::mutex> lock(m_devicesMutex);
					slotIdx = FindSlotByInstanceIdUnlocked(event.jbutton.which);
					if(slotIdx >= 0 && m_slots[slotIdx].isGamepad)
					{
						slotIdx = -1; // Already handled by SDL_EVENT_GAMEPAD_BUTTON_*
					}
				}
				if(slotIdx >= 0)
				{
					ReportButton(static_cast<uint32>(slotIdx), KEYID_RAW_BUTTON_BASE + event.jbutton.button,
					             event.type == SDL_EVENT_JOYSTICK_BUTTON_DOWN);
				}
				break;
			}

			case SDL_EVENT_JOYSTICK_AXIS_MOTION:
			{
				int slotIdx = -1;
				{
					std::lock_guard<std::mutex> lock(m_devicesMutex);
					slotIdx = FindSlotByInstanceIdUnlocked(event.jaxis.which);
					if(slotIdx >= 0 && m_slots[slotIdx].isGamepad)
					{
						slotIdx = -1;
					}
				}
				if(slotIdx >= 0)
				{
					ReportAxis(static_cast<uint32>(slotIdx), KEYID_RAW_AXIS_BASE + event.jaxis.axis, event.jaxis.value);
				}
				break;
			}

			case SDL_EVENT_JOYSTICK_HAT_MOTION:
			{
				int slotIdx = -1;
				{
					std::lock_guard<std::mutex> lock(m_devicesMutex);
					slotIdx = FindSlotByInstanceIdUnlocked(event.jhat.which);
					if(slotIdx >= 0 && m_slots[slotIdx].isGamepad)
					{
						slotIdx = -1;
					}
				}
				if(slotIdx >= 0)
				{
					ReportPovHat(static_cast<uint32>(slotIdx), KEYID_RAW_HAT_BASE + event.jhat.hat, event.jhat.value);
				}
				break;
			}

			default:
				break;
			}
		}

		std::this_thread::sleep_for(std::chrono::milliseconds(2));
	}

	{
		std::lock_guard<std::mutex> lock(m_devicesMutex);
		for(uint32 i = 0; i < MAX_DEVICES; ++i)
		{
			CloseSlotUnlocked(i, false);
		}
	}

	SDL_QuitSubSystem(SDL_INIT_GAMEPAD | SDL_INIT_JOYSTICK);
}

void CInputProviderSDL::ReportButton(uint32 slot, uint32 keyId, bool pressed)
{
	BINDINGTARGET tgt;
	tgt.providerId = PROVIDER_ID;
	tgt.deviceId[0] = slot;
	tgt.keyType = BINDINGTARGET::KEYTYPE::BUTTON;
	tgt.keyId = keyId;
	OnInput(tgt, pressed ? 1 : 0);
}

void CInputProviderSDL::ReportAxis(uint32 slot, uint32 keyId, int32 rawValue)
{
	BINDINGTARGET tgt;
	tgt.providerId = PROVIDER_ID;
	tgt.deviceId[0] = slot;
	tgt.keyType = BINDINGTARGET::KEYTYPE::AXIS;
	tgt.keyId = keyId;
	uint32 cvtValue = (rawValue == 0)
	                      ? BINDINGTARGET::AXIS_NEUTRAL
	                      : std::min<uint32>((rawValue + 0x8000) >> 8, BINDINGTARGET::AXIS_MAX);
	OnInput(tgt, cvtValue);
}

void CInputProviderSDL::ReportPovHat(uint32 slot, uint32 keyId, uint8 sdlHatValue)
{
	BINDINGTARGET tgt;
	tgt.providerId = PROVIDER_ID;
	tgt.deviceId[0] = slot;
	tgt.keyType = BINDINGTARGET::KEYTYPE::POVHAT;
	tgt.keyId = keyId;

	uint32 povVal = BINDINGTARGET::POVHAT_MAX;
	switch(sdlHatValue)
	{
	case SDL_HAT_UP:
		povVal = 0;
		break;
	case SDL_HAT_RIGHTUP:
		povVal = 1;
		break;
	case SDL_HAT_RIGHT:
		povVal = 2;
		break;
	case SDL_HAT_RIGHTDOWN:
		povVal = 3;
		break;
	case SDL_HAT_DOWN:
		povVal = 4;
		break;
	case SDL_HAT_LEFTDOWN:
		povVal = 5;
		break;
	case SDL_HAT_LEFT:
		povVal = 6;
		break;
	case SDL_HAT_LEFTUP:
		povVal = 7;
		break;
	default:
		povVal = BINDINGTARGET::POVHAT_MAX;
		break;
	}
	OnInput(tgt, povVal);
}
