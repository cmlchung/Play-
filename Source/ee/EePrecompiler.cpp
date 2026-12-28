#include "EePrecompiler.h"
#include "EeBasicBlock.h"
#include "MA_EE.h"
#include "COP_VU.h"
#include "PS2OS.h"
#include "../COP_SCU.h"
#include "../COP_FPU.h"
#include "../JitBlockCache.h"
#include "../MIPS.h"
#include "Log.h"
#include "xxhash.h"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <fenv.h>
#include "../FpUtils.h"

#if defined(_WIN32) && defined(_M_X64) && !defined(AOT_USE_CACHE) && !defined(DEBUGGER_INCLUDED) && !defined(_DEBUG)
#define PLAY_EE_PRECOMPILE_SUPPORTED 1
#define NOMINMAX
#include <windows.h>
#endif

#define LOG_NAME ("ee_precompiler")

namespace
{
	struct BlockRange
	{
		uint32 start;
		uint32 end;
	};

	bool IsUnconditionalNonLinkBranch(uint32 opcode)
	{
		uint32 top = (opcode >> 26) & 0x3Fu;
		if(top == 0x02u) return true;                                  // J
		if(top == 0x00u && (opcode & 0x3Fu) == 0x08u) return true;     // JR
		if((opcode & 0xFFFF0000u) == 0x10000000u) return true;         // BEQ r0, r0
		if(opcode == 0x42000018u) return true;                         // ERET
		return false;
	}

	struct WorkerContext
	{
		CMIPS mips;
		CMA_EE arch;
		CCOP_SCU cop0;
		CCOP_FPU cop1;
		CCOP_VU cop2;
		void* dummyPageLookup = nullptr;

		WorkerContext(uint8* ramSnapshot, uint32 ramSize,
		              CMIPS::AddressTranslator addrTranslator,
		              CMIPS::TLBExceptionChecker tlbChecker,
		              bool usePageLookup,
		              bool useFastMem)
		    : mips(MEMORYMAP_ENDIAN_LSBF, false)
		    , cop0(MIPS_REGSIZE_64)
		    , cop1(MIPS_REGSIZE_64)
		    , cop2(MIPS_REGSIZE_64)
		{
			mips.m_pMemoryMap->InsertReadMap(0x00000000, ramSize - 1, ramSnapshot, 0x00);
			mips.m_pMemoryMap->InsertInstructionMap(0x00000000, ramSize - 1, ramSnapshot, 0x00);
			mips.m_pArch = &arch;
			mips.m_pCOP[0] = &cop0;
			mips.m_pCOP[1] = &cop1;
			mips.m_pCOP[2] = &cop2;
			mips.m_pAddrTranslator = addrTranslator;
			mips.m_TLBExceptionChecker = tlbChecker;
			if(usePageLookup)
			{
				mips.m_pageLookup = &dummyPageLookup;
			}
			if(useFastMem)
			{
				mips.m_fastMemBase = reinterpret_cast<uint8*>(1);
			}
		}

		~WorkerContext()
		{
			// Prevent ~CMIPS() from deleting our stack dummy pointer
			mips.m_pageLookup = nullptr;
			mips.m_fastMemBase = nullptr;
		}
	};
}

CEePrecompiler::~CEePrecompiler()
{
	Stop();
}

void CEePrecompiler::Stop()
{
	m_stop.store(true, std::memory_order_release);
	if(m_coordinatorThread.joinable())
	{
		m_coordinatorThread.join();
	}
	m_stop.store(false, std::memory_order_relaxed);
}

void CEePrecompiler::Start(CPS2OS& os, const CMIPS& eeMips, const CEeExecutor& eeExecutor, const uint8* eeRam, uint32 eeRamSize)
{
	Stop();

#ifdef PLAY_EE_PRECOMPILE_SUPPORTED
	if(!CJitBlockCache::GetInstance().IsEnabled()) return;

	const char* env = std::getenv("PLAY_JIT_PRECOMPILE");
	if(env && env[0] == '0') return;

	const uint32 hwThreads = std::thread::hardware_concurrency();
	if(hwThreads < 3) return;

	CELF32* elf = os.GetELF();
	if(!elf || !eeRam || eeRamSize == 0) return;

	auto execRange = os.GetExecutableRange();
	uint32 execStart = execRange.first & ~3u;
	uint32 execEnd = execRange.second & ~3u;
	if(execStart >= execEnd || execEnd > eeRamSize) return;

	// Compute max loaded ELF address (including data/.rodata segments for pointer table scanning)
	uint32 copyEnd = execEnd;
	const auto& header = elf->GetHeader();
	for(unsigned int i = 0; i < header.nProgHeaderCount; ++i)
	{
		auto p = elf->GetProgram(i);
		if(p && p->nFileSize > 0 && p->nVAddress < eeRamSize)
		{
			uint64 segEnd = static_cast<uint64>(p->nVAddress) + p->nFileSize;
			if(segEnd <= eeRamSize)
			{
				copyEnd = std::max<uint32>(copyEnd, static_cast<uint32>(segEnd));
			}
		}
	}
	copyEnd = std::min<uint32>(eeRamSize, (copyEnd + 0xFFFu) & ~0xFFFu);
	if(copyEnd < execEnd || copyEnd < 0x1000u) return;

	Job job;
	job.ramSnapshot.resize(copyEnd);
	std::memcpy(job.ramSnapshot.data(), eeRam, copyEnd);
	job.execStart = execStart;
	job.execEnd = execEnd;
	job.entryPoint = header.nEntryPoint & ~3u;
	job.addrTranslator = eeMips.m_pAddrTranslator;
	job.tlbChecker = eeMips.m_TLBExceptionChecker;
	job.usePageLookup = (eeMips.m_pageLookup != nullptr);
	job.useFastMem = (eeMips.m_fastMemBase != nullptr);
	job.useNakedBlocks = eeExecutor.IsNakedBlocksEnabled();
	job.useLeanEpilog = eeExecutor.IsLeanEpilogEnabled();
	job.fpRoundingModes = eeExecutor.GetBlockFpRoundingModes();
	job.fpUseAccurateAddSub = eeExecutor.GetBlockFpUseAccurateAddSub();
	job.idleLoopBlocks = eeExecutor.GetIdleLoopBlocks();
	job.fastMathEnabled = eeExecutor.IsFastMathEnabled();

	m_stop.store(false, std::memory_order_release);
	m_coordinatorThread = std::thread([this, job = std::move(job)]() mutable {
		SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
		RunJob(std::move(job));
	});
#else
	(void)os;
	(void)eeMips;
	(void)eeExecutor;
	(void)eeRam;
	(void)eeRamSize;
#endif
}

void CEePrecompiler::RunJob(Job job)
{
#ifdef PLAY_EE_PRECOMPILE_SUPPORTED
	const auto t0 = std::chrono::steady_clock::now();

	const uint32 ramSize = static_cast<uint32>(job.ramSnapshot.size());
	const uint32 execStart = job.execStart;
	const uint32 execEnd = job.execEnd;
	const uint32 maxBlocks = 250000;

	std::vector<BlockRange> blocks;
	blocks.reserve(32768);

	{
		WorkerContext discoverCtx(job.ramSnapshot.data(), ramSize,
		                          job.addrTranslator, job.tlbChecker, job.usePageLookup, job.useFastMem);

		const uint32 spanWords = (execEnd - execStart) / 4;
		std::vector<uint8> visited(spanWords, 0);
		std::deque<uint32> queue;

		auto tryEnqueue = [&](uint32 addr) {
			if(addr < execStart || addr >= execEnd || (addr & 3u) != 0) return;
			uint32 idx = (addr - execStart) >> 2;
			if(!visited[idx])
			{
				visited[idx] = 1;
				queue.push_back(addr);
			}
		};

		auto drainQueue = [&](uint32& maxBlockEnd) {
			while(!queue.empty() && blocks.size() < maxBlocks)
			{
				if(m_stop.load(std::memory_order_relaxed)) return;

				uint32 startAddr = queue.front();
				queue.pop_front();

				uint32 maxEnd = std::min<uint32>(startAddr + 0x1000u, execEnd - 4u);
				uint32 endAddr = maxEnd;
				uint32 branchAddr = MIPS_INVALID_PC;
				uint32 branchOp = 0;

				for(uint32 addr = startAddr; addr < maxEnd; addr += 4u)
				{
					uint32 opcode = discoverCtx.mips.m_pMemoryMap->GetInstruction(addr);
					auto branchType = discoverCtx.arch.IsInstructionBranch(&discoverCtx.mips, addr, opcode);
					if(branchType == MIPS_BRANCH_NORMAL)
					{
						branchAddr = discoverCtx.arch.GetInstructionEffectiveAddress(&discoverCtx.mips, addr, opcode);
						branchOp = opcode;
						endAddr = addr + 4u;
						if(endAddr < execEnd)
						{
							uint32 endOpcode = discoverCtx.mips.m_pMemoryMap->GetInstruction(endAddr);
							if(discoverCtx.arch.IsInstructionBranch(&discoverCtx.mips, endAddr, endOpcode) == MIPS_BRANCH_NORMAL)
							{
								endAddr = addr;
							}
						}
						else
						{
							endAddr = addr;
						}
						break;
					}
					else if(branchType == MIPS_BRANCH_NODELAY)
					{
						branchOp = opcode;
						endAddr = addr;
						break;
					}
				}

				if(endAddr >= execEnd || endAddr < startAddr) continue;

				blocks.push_back({startAddr, endAddr});
				if(endAddr > maxBlockEnd) maxBlockEnd = endAddr;

				if(branchAddr != MIPS_INVALID_PC)
				{
					tryEnqueue(branchAddr);
				}
				if(!IsUnconditionalNonLinkBranch(branchOp))
				{
					tryEnqueue(endAddr + 4u);
				}
			}
		};

		uint32 textEnd = execStart;

		// Wave 1: Entry-point reachable CFG (boot, init, main loop) — compiled first
		tryEnqueue(job.entryPoint);
		drainQueue(textEnd);
		if(m_stop.load(std::memory_order_relaxed)) return;

		// Wave 2a: All MIPS stack-frame prologues (addiu sp, sp, -N) inside executable range
		for(uint32 addr = execStart; addr < execEnd; addr += 4u)
		{
			uint32 op = discoverCtx.mips.m_pMemoryMap->GetInstruction(addr);
			if((op & 0xFFFF8000u) == 0x27BD8000u)
			{
				tryEnqueue(addr);
			}
		}
		drainQueue(textEnd);
		if(m_stop.load(std::memory_order_relaxed)) return;

		// Wave 2b: Function pointers & switch jump tables in data/.rodata regions pointing into [execStart, textEnd]
		uint32 dataStart = std::min<uint32>(ramSize, (textEnd + 4u) & ~3u);
		if(textEnd > execStart && dataStart < ramSize)
		{
			const uint32* words = reinterpret_cast<const uint32*>(job.ramSnapshot.data());
			const uint32 startWord = dataStart >> 2;
			const uint32 endWord = ramSize >> 2;
			for(uint32 w = startWord; w < endWord; ++w)
			{
				uint32 val = words[w];
				if(val >= execStart && val <= textEnd && (val & 3u) == 0)
				{
					tryEnqueue(val);
				}
			}
			drainQueue(textEnd);
		}
	}

	if(m_stop.load(std::memory_order_relaxed) || blocks.empty()) return;

	const uint32 hwThreads = std::thread::hardware_concurrency();
	const uint32 workerCount = std::clamp(hwThreads > 2 ? (hwThreads - 2) : 1u, 1u, 8u);

	std::atomic<size_t> nextIdx{0};
	std::atomic<uint32> compiledCount{0};
	std::atomic<uint32> skippedCount{0};

	const size_t totalBlocks = blocks.size();
	constexpr size_t CHUNK_SIZE = 64;

	auto workerFn = [&]() {
		SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
		fesetround(FE_TOWARDZERO);
		FpUtils::SetDenormalHandlingMode();

		WorkerContext ctx(job.ramSnapshot.data(), ramSize,
		                  job.addrTranslator, job.tlbChecker, job.usePageLookup, job.useFastMem);

		std::vector<CJitBlockCache::PrecompiledBlock> batch;
		batch.reserve(CHUNK_SIZE);

		uint32 localCompiled = 0;
		uint32 localSkipped = 0;

		while(!m_stop.load(std::memory_order_relaxed))
		{
			size_t beginIdx = nextIdx.fetch_add(CHUNK_SIZE, std::memory_order_relaxed);
			if(beginIdx >= totalBlocks) break;
			size_t endIdx = std::min(beginIdx + CHUNK_SIZE, totalBlocks);

			batch.clear();
			for(size_t i = beginIdx; i < endIdx; ++i)
			{
				if(m_stop.load(std::memory_order_relaxed)) break;

				const uint32 start = blocks[i].start;
				const uint32 end = blocks[i].end;

				CEeBasicBlock block(ctx.mips, start, end, BLOCK_CATEGORY_PS2_EE);
				block.SetUseNakedBlocks(job.useNakedBlocks);
				block.SetUseLeanEpilog(job.useLeanEpilog);

				if(!job.fpRoundingModes.empty())
				{
					if(auto it = job.fpRoundingModes.find(start); it != job.fpRoundingModes.end())
					{
						block.SetFpRoundingMode(it->second);
					}
				}
				bool fpUseAccurateAddSub = !job.fpUseAccurateAddSub.empty() && job.fpUseAccurateAddSub.count(start) != 0;
				if(fpUseAccurateAddSub)
				{
					block.AddBlockCompileHints(CMA_EE::COMPILEHINT_FPU_USE_ACCURATE_ADD_SUB);
				}
				if(job.fastMathEnabled && !fpUseAccurateAddSub)
				{
					bool readsCop2Flags = false;
					for(uint32 a = start; a <= end; a += 4)
					{
						const uint32 inst = ctx.mips.m_pMemoryMap->GetInstruction(a);
						if(((inst >> 21) & 0x7FFu) == ((0x12u << 5) | 2u))
						{
							const uint32 rd = (inst >> 11) & 0x1Fu;
							if(rd == 16u || rd == 17u)
							{
								readsCop2Flags = true;
								break;
							}
						}
					}
					uint32 hints = CMA_EE::COMPILEHINT_FPU_NO_CLAMP | CMA_EE::COMPILEHINT_VU0_NO_CLAMP;
					if(!readsCop2Flags)
					{
						hints |= CMA_EE::COMPILEHINT_VU0_SKIP_FLAGS;
					}
					block.AddBlockCompileHints(hints);
				}
				if(!job.idleLoopBlocks.empty())
				{
					if(auto it = job.idleLoopBlocks.find(start); it != job.idleLoopBlocks.end())
					{
						if(!it->second.has_value())
						{
							block.SetIsIdleLoopBlock();
						}
						else
						{
							uint32 blockSize = (end - start) + 4u;
							if(blockSize <= 8192u)
							{
								uint32 blockData[2048];
								uint32 count = blockSize >> 2;
								for(uint32 k = 0; k < count; ++k)
								{
									blockData[k] = ctx.mips.m_pMemoryMap->GetInstruction(start + (k << 2));
								}
								auto xxHash = XXH3_128bits(blockData, blockSize);
								uint128 hash;
								std::memcpy(&hash, &xxHash, sizeof(xxHash));
								if(std::make_pair(hash, blockSize) == it->second.value())
								{
									block.SetIsIdleLoopBlock();
								}
							}
						}
					}
				}

				CJitBlockCache::PrecompiledBlock compiled;
				if(block.Precompile(compiled))
				{
					batch.push_back(std::move(compiled));
					++localCompiled;
				}
				else
				{
					++localSkipped;
				}
			}

			if(!batch.empty())
			{
				CJitBlockCache::GetInstance().StoreBatch(batch);
			}
		}

		compiledCount.fetch_add(localCompiled, std::memory_order_relaxed);
		skippedCount.fetch_add(localSkipped, std::memory_order_relaxed);
	};

	std::vector<std::thread> workers;
	workers.reserve(workerCount);
	for(uint32 i = 0; i < workerCount; ++i)
	{
		workers.emplace_back(workerFn);
	}
	for(auto& t : workers)
	{
		t.join();
	}

	CJitBlockCache::GetInstance().Flush();

	const auto t1 = std::chrono::steady_clock::now();
	const double elapsedMs = std::chrono::duration<double, std::milli>(t1 - t0).count();
	CLog::GetInstance().Print(LOG_NAME, "Precompile finished (%u workers): %zu blocks discovered, %u compiled, %u cached/skipped in %.1f ms.\r\n",
	                          workerCount, totalBlocks, compiledCount.load(), skippedCount.load(), elapsedMs);
#else
	(void)job;
#endif
}
