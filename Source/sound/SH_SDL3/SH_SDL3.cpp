#include "SH_SDL3.h"
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <stdexcept>
#include <string>
#include <vector>

namespace
{
	constexpr unsigned int DEFAULT_SAMPLE_RATE = 44100;
	constexpr int CHANNELS = 2;
	constexpr double DEADZONE_MS = 10.0;

	// Dynamic rate control bounds (+-2.5% is inaudible and keeps audio locked to
	// 60 fps / frame pacing sleeps without dropping chunks or crackling).
	constexpr float MAX_RATE_DELTA = 0.025f;
	constexpr double RATE_GAIN = 0.0006;
	constexpr double AVG_ALPHA = 0.10;
	constexpr float RATIO_SMOOTH = 0.25f;
	constexpr float RATIO_APPLY_EPS = 0.0005f;
}

CSH_SDL3::CSH_SDL3(const std::string& deviceName, int latencyPreset)
    : m_deviceName(deviceName)
{
	ApplyLatencyPreset(latencyPreset);
	if(const char* logPath = std::getenv("PLAY_AUDIO_LOG"); logPath && *logPath)
	{
		m_logFile = std::fopen(logPath, "w");
	}
	if(!SDL_InitSubSystem(SDL_INIT_AUDIO))
	{
		if(m_logFile)
		{
			std::fclose(m_logFile);
			m_logFile = nullptr;
		}
		throw std::runtime_error(std::string("Couldn't initialize SDL3 audio subsystem: ") + SDL_GetError());
	}
	m_audioSubsysInit = true;
	try
	{
		InitializeStream(DEFAULT_SAMPLE_RATE);
	}
	catch(...)
	{
		SDL_QuitSubSystem(SDL_INIT_AUDIO);
		m_audioSubsysInit = false;
		if(m_logFile)
		{
			std::fclose(m_logFile);
			m_logFile = nullptr;
		}
		throw;
	}
}

CSH_SDL3::~CSH_SDL3()
{
	if(m_logFile)
	{
		std::fprintf(m_logFile, "SUMMARY writes=%u underruns=%u drops=%u resets=%u avgMs=%.1f ratio=%.4f\n",
		             m_writeCount, m_underrunCount, m_dropCount, m_resetCount, m_avgQueueMs, m_appliedRatio);
		std::fclose(m_logFile);
		m_logFile = nullptr;
	}
	DestroyStream();
	if(m_audioSubsysInit)
	{
		SDL_QuitSubSystem(SDL_INIT_AUDIO);
		m_audioSubsysInit = false;
	}
}

CSoundHandler* CSH_SDL3::HandlerFactory()
{
	return new CSH_SDL3();
}

CSoundHandler::FactoryFunction CSH_SDL3::GetFactoryFunction(const std::string& deviceName, int latencyPreset)
{
	return [deviceName, latencyPreset]() -> CSoundHandler* {
		return new CSH_SDL3(deviceName, latencyPreset);
	};
}

std::vector<std::string> CSH_SDL3::GetPlaybackDevices()
{
	std::vector<std::string> result;
	const bool wasInit = (SDL_WasInit(SDL_INIT_AUDIO) & SDL_INIT_AUDIO) != 0;
	if(!wasInit && !SDL_InitSubSystem(SDL_INIT_AUDIO))
	{
		return result;
	}
	int count = 0;
	SDL_AudioDeviceID* ids = SDL_GetAudioPlaybackDevices(&count);
	if(ids)
	{
		for(int i = 0; i < count; ++i)
		{
			const char* name = SDL_GetAudioDeviceName(ids[i]);
			if(name && *name)
			{
				result.emplace_back(name);
			}
		}
		SDL_free(ids);
	}
	if(!wasInit)
	{
		SDL_QuitSubSystem(SDL_INIT_AUDIO);
	}
	return result;
}

void CSH_SDL3::ApplyLatencyPreset(int preset)
{
	switch(preset)
	{
	case 0: // Low (~40 ms)
		m_targetQueueMs = 40.0;
		m_prerollMs = 28.0;
		m_dropThresholdMs = 95.0;
		m_hardResetMs = 135.0;
		m_underrunPadMs = 20.0;
		break;
	case 2: // High (~110 ms, Bluetooth / high-jitter)
		m_targetQueueMs = 110.0;
		m_prerollMs = 80.0;
		m_dropThresholdMs = 200.0;
		m_hardResetMs = 260.0;
		m_underrunPadMs = 48.0;
		break;
	default: // Balanced (~65 ms)
		m_targetQueueMs = 65.0;
		m_prerollMs = 48.0;
		m_dropThresholdMs = 135.0;
		m_hardResetMs = 180.0;
		m_underrunPadMs = 32.0;
		break;
	}
}

void CSH_SDL3::SetLatencyPreset(int preset)
{
	ApplyLatencyPreset(preset);
}

void CSH_SDL3::InitializeStream(unsigned int sampleRate)
{
	DestroyStream();

	SDL_AudioSpec spec = {};
	spec.format = SDL_AUDIO_S16;
	spec.channels = CHANNELS;
	spec.freq = static_cast<int>(sampleRate > 0 ? sampleRate : DEFAULT_SAMPLE_RATE);

	SDL_AudioDeviceID targetDev = SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK;
	if(!m_deviceName.empty())
	{
		int count = 0;
		SDL_AudioDeviceID* ids = SDL_GetAudioPlaybackDevices(&count);
		if(ids)
		{
			for(int i = 0; i < count; ++i)
			{
				const char* name = SDL_GetAudioDeviceName(ids[i]);
				if(name && m_deviceName == name)
				{
					targetDev = ids[i];
					break;
				}
			}
			SDL_free(ids);
		}
	}

	m_stream = SDL_OpenAudioDeviceStream(targetDev, &spec, nullptr, nullptr);
	if(!m_stream && targetDev != SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK)
	{
		m_stream = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, nullptr, nullptr);
	}
	if(!m_stream)
	{
		throw std::runtime_error(std::string("Couldn't open SDL3 audio stream: ") + SDL_GetError());
	}

	m_sampleRate = static_cast<unsigned int>(spec.freq);
	m_started = false;
	m_avgQueueMs = m_targetQueueMs;
	m_currentRatio = 1.0f;
	m_appliedRatio = 1.0f;
	if(m_logFile)
	{
		const char* drv = SDL_GetCurrentAudioDriver();
		std::fprintf(m_logFile, "INIT driver=%s freq=%u dev=%s targetMs=%.0f\n",
		             drv ? drv : "unknown", m_sampleRate,
		             m_deviceName.empty() ? "default" : m_deviceName.c_str(), m_targetQueueMs);
		std::fflush(m_logFile);
	}
}

void CSH_SDL3::DestroyStream()
{
	if(m_stream)
	{
		SDL_DestroyAudioStream(m_stream);
		m_stream = nullptr;
	}
	m_started = false;
}

void CSH_SDL3::Reset()
{
	if(!m_stream) return;
	SDL_PauseAudioStreamDevice(m_stream);
	SDL_ClearAudioStream(m_stream);
	SDL_SetAudioStreamFrequencyRatio(m_stream, 1.0f);
	m_started = false;
	m_avgQueueMs = m_targetQueueMs;
	m_currentRatio = 1.0f;
	m_appliedRatio = 1.0f;
}

void CSH_SDL3::RecycleBuffers()
{
}

bool CSH_SDL3::HasFreeBuffers()
{
	if(!m_stream) return false;
	const double bytesPerMs = (static_cast<double>(m_sampleRate) * CHANNELS * sizeof(int16)) / 1000.0;
	const int queuedBytes = SDL_GetAudioStreamQueued(m_stream);
	return (queuedBytes < 0) || (static_cast<double>(queuedBytes) / bytesPerMs < m_dropThresholdMs);
}

void CSH_SDL3::Write(int16* buffer, unsigned int sampleCount, unsigned int sampleRate)
{
	if(!m_stream || !buffer || sampleCount == 0) return;

	if(sampleRate > 0 && sampleRate != m_sampleRate)
	{
		SDL_AudioSpec srcSpec = {};
		srcSpec.format = SDL_AUDIO_S16;
		srcSpec.channels = CHANNELS;
		srcSpec.freq = static_cast<int>(sampleRate);
		if(SDL_SetAudioStreamFormat(m_stream, &srcSpec, nullptr))
		{
			m_sampleRate = sampleRate;
		}
	}

	const double bytesPerMs = (static_cast<double>(m_sampleRate) * CHANNELS * sizeof(int16)) / 1000.0;
	const int bufferBytes = static_cast<int>(sampleCount * sizeof(int16));
	const double chunkMs = static_cast<double>(bufferBytes) / bytesPerMs;

	int queuedBytes = SDL_GetAudioStreamQueued(m_stream);
	if(queuedBytes < 0) queuedBytes = 0;
	double queuedMs = static_cast<double>(queuedBytes) / bytesPerMs;

	// Hard sync cap: if a burst/stall ever caused large backlog, snap back into
	// sync immediately so audio can never lag behind netplay video.
	if(queuedMs > m_hardResetMs)
	{
		m_resetCount++;
		SDL_ClearAudioStream(m_stream);
		queuedBytes = 0;
		queuedMs = 0.0;
		m_avgQueueMs = m_targetQueueMs;
		m_currentRatio = 1.0f;
		if(m_appliedRatio != 1.0f)
		{
			SDL_SetAudioStreamFrequencyRatio(m_stream, 1.0f);
			m_appliedRatio = 1.0f;
		}
	}
	else if(queuedMs > m_dropThresholdMs)
	{
		m_dropCount++;
		// Excess above drop threshold: skip this small (~16 ms) chunk and gently
		// speed up playback so the queue returns cleanly to m_targetQueueMs.
		const float fastRatio = 1.0f + MAX_RATE_DELTA;
		m_currentRatio = fastRatio;
		if(std::fabs(m_currentRatio - m_appliedRatio) > RATIO_APPLY_EPS)
		{
			SDL_SetAudioStreamFrequencyRatio(m_stream, m_currentRatio);
			m_appliedRatio = m_currentRatio;
		}
		return;
	}

	// Recover cleanly from a hard underrun (e.g. VM pause or long network stall):
	// pad a brief silence cushion and apply a ~2 ms fade-in so playback resumes
	// without clicking or immediately re-underrunning on the next WASAPI pull.
	if(m_started && queuedBytes == 0)
	{
		m_underrunCount++;
		const unsigned int padFrames = static_cast<unsigned int>((m_sampleRate * m_underrunPadMs) / 1000.0);
		std::vector<int16> pad(padFrames * CHANNELS, 0);
		SDL_PutAudioStreamData(m_stream, pad.data(), static_cast<int>(pad.size() * sizeof(int16)));
		queuedMs = m_underrunPadMs;

		const unsigned int fadeFrames = std::min<unsigned int>(sampleCount / CHANNELS, m_sampleRate / 500); // ~2 ms
		if(fadeFrames > 1)
		{
			std::vector<int16> faded(buffer, buffer + sampleCount);
			for(unsigned int f = 0; f < fadeFrames; ++f)
			{
				const float g = static_cast<float>(f) / static_cast<float>(fadeFrames);
				faded[f * 2] = static_cast<int16>(faded[f * 2] * g);
				faded[f * 2 + 1] = static_cast<int16>(faded[f * 2 + 1] * g);
			}
			SDL_PutAudioStreamData(m_stream, faded.data(), bufferBytes);
		}
		else
		{
			SDL_PutAudioStreamData(m_stream, buffer, bufferBytes);
		}
		m_avgQueueMs = queuedMs + chunkMs;
		return;
	}

	SDL_PutAudioStreamData(m_stream, buffer, bufferBytes);
	m_writeCount++;
	const double postQueueMs = queuedMs + chunkMs;

	if(!m_started)
	{
		if(postQueueMs >= m_prerollMs)
		{
			SDL_ResumeAudioStreamDevice(m_stream);
			m_started = true;
			m_avgQueueMs = postQueueMs;
		}
		return;
	}

	// Dynamic rate control: smooth queue EMA + deadzone keeps playback bit-clean
	// at 1.0x during steady 60 fps while absorbing frame pacing sleeps and
	// dual-instance jitter without crackles or drift.
	m_avgQueueMs = m_avgQueueMs * (1.0 - AVG_ALPHA) + postQueueMs * AVG_ALPHA;
	const double errMs = m_avgQueueMs - m_targetQueueMs;

	float targetRatio = 1.0f;
	if(std::fabs(errMs) > DEADZONE_MS)
	{
		const double excess = errMs - ((errMs > 0.0) ? DEADZONE_MS : -DEADZONE_MS);
		const float delta = std::clamp(static_cast<float>(excess * RATE_GAIN), -MAX_RATE_DELTA, MAX_RATE_DELTA);
		targetRatio = 1.0f + delta;
	}

	m_currentRatio += (targetRatio - m_currentRatio) * RATIO_SMOOTH;
	if(std::fabs(m_currentRatio - 1.0f) < RATIO_APPLY_EPS && targetRatio == 1.0f)
	{
		m_currentRatio = 1.0f;
	}

	if(std::fabs(m_currentRatio - m_appliedRatio) >= RATIO_APPLY_EPS ||
	   (m_currentRatio == 1.0f && m_appliedRatio != 1.0f))
	{
		SDL_SetAudioStreamFrequencyRatio(m_stream, m_currentRatio);
		m_appliedRatio = m_currentRatio;
	}

	if(m_logFile && (m_writeCount % 60 == 0))
	{
		std::fprintf(m_logFile, "STAT w=%u qMs=%.1f avgMs=%.1f ratio=%.4f underruns=%u drops=%u resets=%u\n",
		             m_writeCount, postQueueMs, m_avgQueueMs, m_appliedRatio, m_underrunCount, m_dropCount, m_resetCount);
		std::fflush(m_logFile);
	}
}
