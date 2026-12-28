#pragma once

#include <atomic>
#include <thread>
#include <vector>
#include "Types.h"
#include "EeExecutor.h"

class CMIPS;
class CPS2OS;

class CEePrecompiler
{
public:
	CEePrecompiler() = default;
	~CEePrecompiler();

	CEePrecompiler(const CEePrecompiler&) = delete;
	CEePrecompiler& operator=(const CEePrecompiler&) = delete;

	void Start(CPS2OS& os, const CMIPS& eeMips, const CEeExecutor& eeExecutor, const uint8* eeRam, uint32 eeRamSize);
	void Stop();

private:
	struct Job
	{
		std::vector<uint8> ramSnapshot;
		uint32 execStart = 0;
		uint32 execEnd = 0;
		uint32 entryPoint = 0;
		CMIPS::AddressTranslator addrTranslator = nullptr;
		CMIPS::TLBExceptionChecker tlbChecker = nullptr;
		bool usePageLookup = false;
		bool useFastMem = false;
		bool useNakedBlocks = false;
		bool useLeanEpilog = false;
		CEeExecutor::BlockFpRoundingModeMap fpRoundingModes;
		CEeExecutor::BlockFpUseAccurateAddSubSet fpUseAccurateAddSub;
		CEeExecutor::IdleLoopBlockMap idleLoopBlocks;
		bool fastMathEnabled = false;
	};

	void RunJob(Job job);

	std::atomic<bool> m_stop{false};
	std::thread m_coordinatorThread;
};
