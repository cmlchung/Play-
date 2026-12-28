#pragma once

#include "sound/SoundHandler.h"
#include <SLES/OpenSLES.h>
#include <SLES/OpenSLES_Android.h>

class CSH_OpenSL : public CSoundHandler
{
public:
	CSH_OpenSL();
	virtual ~CSH_OpenSL();

	static CSoundHandler* HandlerFactory();

	void Reset() override;
	void Write(int16*, unsigned int, unsigned int) override;
	bool HasFreeBuffers() override;
	void RecycleBuffers() override;
	void SetLatencyPreset(int preset) override { m_latencyPreset = (preset < 0) ? 0 : (preset > 2 ? 2 : preset); }
	int GetPreferredSpuBlockCount() const override
	{
		switch(m_latencyPreset)
		{
		case 0:
			return 30;  // Low (~30 ms chunks)
		case 2:
			return 120; // High (~120 ms chunks, Bluetooth / jitter-tolerant)
		default:
			return 60;  // Balanced (~60 ms chunks)
		}
	}

private:
	enum
	{
		BUFFER_COUNT = 5,
	};

	void CreateOutputMix();
	void CreateAudioPlayer();

	static void QueueCallback(SLAndroidSimpleBufferQueueItf, void*);
	void QueueCallbackImpl();

	SLObjectItf m_engineObject = nullptr;
	SLEngineItf m_engine = nullptr;

	SLObjectItf m_outputMixObject = nullptr;

	SLObjectItf m_playerObject = nullptr;
	SLPlayItf m_playerPlay = nullptr;
	SLAndroidSimpleBufferQueueItf m_playerQueue = nullptr;

	uint32 m_bufferCount = BUFFER_COUNT;
	int m_latencyPreset = 1;
};
