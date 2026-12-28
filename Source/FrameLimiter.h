#pragma once

#include <chrono>
#include "Types.h"

#ifdef _WIN32
#include <Windows.h>
#endif

class CFrameLimiter
{
public:
	CFrameLimiter();
	~CFrameLimiter();

	void BeginFrame();
	void EndFrame();
	void DelayPhase(int extraMs);

	void SetFrameRate(uint32);
	void SetSpeedPercent(uint32);

private:
	void UpdateFrameDuration();

	typedef std::chrono::steady_clock::time_point TimePoint;

	uint32 m_baseFps = 0;
	uint32 m_speedPercent = 100;
	std::chrono::nanoseconds m_minFrameDuration = std::chrono::nanoseconds(0);
	bool m_frameStarted = false;
	bool m_hasDeadline = false;
	TimePoint m_nextFrameTime;

#ifdef _WIN32
	HANDLE m_timer = 0;
#endif
};
