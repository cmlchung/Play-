#pragma once

#ifdef _WIN32
#define NOMINMAX
#include <Windows.h>
#elif defined(__APPLE__)
#include <TargetConditionals.h>
#include <mach/mach.h>
#include <thread>
#elif defined(__unix__)
#include <signal.h>
#endif

#include <optional>
#include <unordered_set>
#include <vector>

#include "../GenericMipsExecutor.h"

class CEeExecutor : public CGenericMipsExecutor<BlockLookupTwoWay>
{
public:
	using CachedBlockKey = std::pair<uint128, uint32>;
	using IdleLoopBlockMap = std::map<uint32, std::optional<CachedBlockKey>>;
	using BlockFpUseAccurateAddSubSet = std::set<uint32>;
	using BlockFpRoundingModeMap = std::map<uint32, Jitter::CJitter::ROUNDINGMODE>;

	CEeExecutor(CMIPS&, uint8*, uint8* fastMemBase = nullptr);
	virtual ~CEeExecutor() = default;

	int Execute(int) override;

	void SetBlockFpRoundingModes(BlockFpRoundingModeMap);
	void SetBlockFpUseAccurateAddSub(BlockFpUseAccurateAddSubSet);
	void SetIdleLoopBlocks(IdleLoopBlockMap);
	void SetFastMathEnabled(bool);

	const BlockFpRoundingModeMap& GetBlockFpRoundingModes() const { return m_blockFpRoundingModes; }
	const BlockFpUseAccurateAddSubSet& GetBlockFpUseAccurateAddSub() const { return m_blockFpUseAccurateAddSub; }
	const IdleLoopBlockMap& GetIdleLoopBlocks() const { return m_idleLoopBlocks; }
	bool IsFastMathEnabled() const { return m_fastMathEnabled; }
	bool IsNakedBlocksEnabled() const { return m_useNakedBlocks; }
	bool IsLeanEpilogEnabled() const { return m_useLeanEpilog; }

	void AddExceptionHandler();
	void RemoveExceptionHandler();

	void AttachExceptionHandlerToThread();

	void Reset() override;
	void ClearActiveBlocksInRange(uint32, uint32, bool) override;

	BasicBlockPtr BlockFactory(CMIPS&, uint32, uint32) override;

private:
	typedef std::map<CachedBlockKey, BasicBlockPtr> CachedBlockMap;
	CachedBlockMap m_cachedBlocks;

	IdleLoopBlockMap m_idleLoopBlocks;
	BlockFpUseAccurateAddSubSet m_blockFpUseAccurateAddSub;
	BlockFpRoundingModeMap m_blockFpRoundingModes;
	bool m_fastMathEnabled = false;

	uint8* m_ram = nullptr;
	uint8* m_fastMemBase = nullptr;
	bool m_useNakedBlocks = false;
	bool m_useLeanEpilog = false;
	size_t m_pageSize = 0;

	std::unordered_set<uint32> m_noFastMemBlocks;
	std::vector<uint32> m_pendingNoFastMemBlocks;

	bool HandleAccessFault(intptr_t);
	void FlushPendingNoFastMemBlocks();
	void SetMemoryProtected(void*, size_t, bool);

#if defined(_WIN32)
	static LONG CALLBACK HandleException(_EXCEPTION_POINTERS*);
	LONG HandleExceptionInternal(_EXCEPTION_POINTERS*);
#if defined(_M_X64)
	bool HandleFastMemFault(PCONTEXT, uintptr_t);
	using NakedDispatcherFn = void (*)(void*, void*, void* const* const*, void*);
	static NakedDispatcherFn GetNakedDispatcher();
	static void* SlowLookupBlock(CEeExecutor*);
#endif

	LPVOID m_handler = NULL;
#elif defined(__unix__) || defined(__ANDROID__)
	static void HandleException(int, siginfo_t*, void*);
	void HandleExceptionInternal(int, siginfo_t*, void*);
#elif defined(__APPLE__) && !TARGET_OS_TV
	void HandlerThreadProc();

	mach_port_t m_port = MACH_PORT_NULL;
	std::thread m_handlerThread;
	std::atomic<bool> m_running = false;
#endif
};
