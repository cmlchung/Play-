#pragma once

#include <SDL3/SDL.h>
#include <cstdio>
#include <string>
#include <vector>
#include "../SoundHandler.h"

class CSH_SDL3 : public CSoundHandler
{
public:
	explicit CSH_SDL3(const std::string& deviceName = {}, int latencyPreset = 1);
	virtual ~CSH_SDL3();

	static CSoundHandler* HandlerFactory();
	static FactoryFunction GetFactoryFunction(const std::string& deviceName, int latencyPreset);
	static std::vector<std::string> GetPlaybackDevices();

	void Reset() override;
	bool HasFreeBuffers() override;
	void RecycleBuffers() override;
	void Write(int16*, unsigned int, unsigned int) override;
	int GetPreferredSpuBlockCount() const override { return 16; }
	void SetLatencyPreset(int preset) override;

private:
	void InitializeStream(unsigned int sampleRate);
	void DestroyStream();
	void ApplyLatencyPreset(int preset);

	SDL_AudioStream* m_stream = nullptr;
	std::string m_deviceName;
	unsigned int m_sampleRate = 44100;
	bool m_audioSubsysInit = false;
	bool m_started = false;
	double m_targetQueueMs = 65.0;
	double m_prerollMs = 48.0;
	double m_dropThresholdMs = 135.0;
	double m_hardResetMs = 180.0;
	double m_underrunPadMs = 32.0;
	double m_avgQueueMs = 65.0;
	float m_currentRatio = 1.0f;
	float m_appliedRatio = 1.0f;

	FILE* m_logFile = nullptr;
	unsigned int m_writeCount = 0;
	unsigned int m_underrunCount = 0;
	unsigned int m_dropCount = 0;
	unsigned int m_resetCount = 0;
};
