#include "FrameLimiter.h"
#include <cassert>
#include <thread>

CFrameLimiter::CFrameLimiter()
{
#ifdef _WIN32
	timeBeginPeriod(1);
#ifdef CREATE_WAITABLE_TIMER_HIGH_RESOLUTION
	m_timer = CreateWaitableTimerExW(NULL, NULL, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
#endif
	if(m_timer == NULL)
	{
		m_timer = CreateWaitableTimer(NULL, TRUE, NULL);
	}
#endif
}

CFrameLimiter::~CFrameLimiter()
{
#ifdef _WIN32
	if(m_timer != NULL)
	{
		CloseHandle(m_timer);
	}
	timeEndPeriod(1);
#endif
}

void CFrameLimiter::BeginFrame()
{
	assert(!m_frameStarted);
	if(!m_hasDeadline)
	{
		m_nextFrameTime = std::chrono::steady_clock::now();
		m_hasDeadline = true;
	}
	m_frameStarted = true;
}

void CFrameLimiter::EndFrame()
{
	assert(m_frameStarted);
	m_frameStarted = false;

	if(m_minFrameDuration.count() <= 0)
	{
		m_hasDeadline = false;
		return;
	}

	auto now = std::chrono::steady_clock::now();
	if(!m_hasDeadline)
	{
		m_nextFrameTime = now + m_minFrameDuration;
		m_hasDeadline = true;
	}
	else
	{
		m_nextFrameTime += m_minFrameDuration;
	}

	// Allow small timer overshoot (~4 ms) to average out to exact FPS,
	// but resync immediately after stalls/pauses/netplay hitches so we never
	// burst above target FPS and overfill the audio queue.
	constexpr auto maxSlack = std::chrono::milliseconds(4);
	if(now > m_nextFrameTime)
	{
		if((now - m_nextFrameTime) > maxSlack)
		{
			m_nextFrameTime = now;
		}
		return;
	}

	auto delay = m_nextFrameTime - now;
#ifdef _WIN32
	if(m_timer != NULL)
	{
		int64 wait100ns = delay.count() / 100;
		if(wait100ns > 0)
		{
			LARGE_INTEGER ft = {};
			ft.QuadPart = -wait100ns;
			SetWaitableTimer(m_timer, &ft, 0, NULL, NULL, 0);
			WaitForSingleObject(m_timer, INFINITE);
		}
	}
#elif defined(__APPLE__) || defined(__EMSCRIPTEN__)
	//Sleeping for the whole delay on some platforms doesn't provide a good enough resolution
	while(std::chrono::steady_clock::now() < m_nextFrameTime)
	{
		std::this_thread::sleep_for(std::chrono::microseconds(250));
	}
#else
	std::this_thread::sleep_for(delay);
#endif
}

void CFrameLimiter::DelayPhase(int extraMs)
{
	if(extraMs > 0 && m_hasDeadline)
	{
		m_nextFrameTime += std::chrono::milliseconds(extraMs);
	}
}

void CFrameLimiter::SetFrameRate(uint32 fps)
{
	m_baseFps = fps;
	UpdateFrameDuration();
}

void CFrameLimiter::SetSpeedPercent(uint32 speedPercent)
{
	if(speedPercent == 0) speedPercent = 100;
	if(m_speedPercent == speedPercent) return;
	m_speedPercent = speedPercent;
	UpdateFrameDuration();
}

void CFrameLimiter::UpdateFrameDuration()
{
	if(m_baseFps == 0 || m_speedPercent == 0)
	{
		m_minFrameDuration = std::chrono::nanoseconds(0);
	}
	else
	{
		m_minFrameDuration = std::chrono::nanoseconds(
		    (1000000000LL * 100LL) / (static_cast<int64>(m_baseFps) * static_cast<int64>(m_speedPercent)));
	}
	m_hasDeadline = false;
}
