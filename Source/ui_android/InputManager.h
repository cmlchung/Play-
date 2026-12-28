#pragma once

#include <mutex>
#include "Types.h"
#include "Singleton.h"

class CPH_Generic;

class CInputManager : public CSingleton<CInputManager>
{
public:
	void SetButtonState(int, bool);
	void SetAxisState(int, float);

private:
	void UpdateDpadState(CPH_Generic*);

	std::mutex m_buttonMutex;
	uint32 m_rawButtonMask = 0;
	uint32 m_stickDirMask = 0;
	float m_leftStickX = 0.0f;
	float m_leftStickY = 0.0f;
};
