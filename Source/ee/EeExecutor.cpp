#include "EeExecutor.h"
#include "../Ps2Const.h"
#include "../MemoryUtils.h"
#include "AlignedAlloc.h"
#include "EeBasicBlock.h"
#include "MA_EE.h"
#include "MemStream.h"
#include "MemoryFunction.h"
#include "X86Assembler.h"
#include "offsetof_def.h"
#include "xxhash.h"
#include <cstdlib>
#include <cstring>

#if defined(__unix__) || defined(__ANDROID__) || defined(__APPLE__)
#include <sys/mman.h>
#endif

#if defined(__APPLE__)

#include <TargetConditionals.h>

#if TARGET_CPU_ARM
#define DISABLE_PROTECTION
#define STATE_FLAVOR ARM_THREAD_STATE32
#define STATE_FLAVOR_COUNT ARM_THREAD_STATE32_COUNT
#elif TARGET_CPU_ARM64
#define STATE_FLAVOR ARM_THREAD_STATE64
#define STATE_FLAVOR_COUNT ARM_THREAD_STATE64_COUNT
#elif TARGET_CPU_X86
#define STATE_FLAVOR x86_THREAD_STATE32
#define STATE_FLAVOR_COUNT x86_THREAD_STATE32_COUNT
#elif TARGET_CPU_X86_64
#define STATE_FLAVOR x86_THREAD_STATE64
#define STATE_FLAVOR_COUNT x86_THREAD_STATE64_COUNT
#else
#error Unsupported CPU architecture
#endif

#if TARGET_OS_TV
#define DISABLE_PROTECTION
#endif

#endif

static CEeExecutor* g_eeExecutor = nullptr;

#if defined(_WIN32) && defined(_M_X64) && !defined(AOT_USE_CACHE) && !defined(AOT_BUILD_CACHE) && !defined(DEBUGGER_INCLUDED)
#define PLAY_EE_NAKED_SUPPORTED 1

CEeExecutor::NakedDispatcherFn CEeExecutor::GetNakedDispatcher()
{
	static CMemoryFunction s_dispatcher = []() {
		Framework::CMemStream stream;
		CX86Assembler a;
		a.SetStream(&stream);
		a.Begin();

		const auto rootLabel = a.CreateLabel();
		const auto loopLabel = a.CreateLabel();
		const auto slowLabel = a.CreateLabel();
		const auto doneLabel = a.CreateLabel();

		a.MarkLabel(rootLabel);

		// Save Win64 callee-saved GPRs (8 pushes = 64 bytes -> rsp % 16 == 8)
		a.Push(CX86Assembler::rBP);
		a.Push(CX86Assembler::rBX);
		a.Push(CX86Assembler::rSI);
		a.Push(CX86Assembler::rDI);
		a.Push(CX86Assembler::r12);
		a.Push(CX86Assembler::r13);
		a.Push(CX86Assembler::r14);
		a.Push(CX86Assembler::r15);

		// Allocate 0xD8 bytes -> rsp % 16 == 0:
		//   [rsp+0x00..0x1F] : 32-byte Win64 shadow space
		//   [rsp+0x20]       : codeTable (r8)
		//   [rsp+0x28]       : executor  (r9)
		//   [rsp+0x30..0xCF] : saved xmm6..xmm15 (16-byte aligned)
		//   [rsp+0xD0..0xD7] : alignment pad
		constexpr uint32 FRAME_SIZE = 0xD8u;
		a.SubIq(CX86Assembler::MakeRegisterAddress(CX86Assembler::rSP), FRAME_SIZE);

		static const CX86Assembler::XMMREGISTER kSavedXmms[10] = {
		    CX86Assembler::xMM6, CX86Assembler::xMM7, CX86Assembler::xMM8, CX86Assembler::xMM9, CX86Assembler::xMM10,
		    CX86Assembler::xMM11, CX86Assembler::xMM12, CX86Assembler::xMM13, CX86Assembler::xMM14, CX86Assembler::xMM15,
		};
		for(uint32 i = 0; i < 10; ++i)
		{
			a.MovapsVo(CX86Assembler::MakeIndRegOffAddress(CX86Assembler::rSP, 0x30u + i * 0x10u), kSavedXmms[i]);
		}

		a.MovEq(CX86Assembler::rBP, CX86Assembler::MakeRegisterAddress(CX86Assembler::rCX));
		a.MovEq(CX86Assembler::r15, CX86Assembler::MakeRegisterAddress(CX86Assembler::rDX));
		a.MovGq(CX86Assembler::MakeIndRegOffAddress(CX86Assembler::rSP, 0x20u), CX86Assembler::r8);
		a.MovGq(CX86Assembler::MakeIndRegOffAddress(CX86Assembler::rSP, 0x28u), CX86Assembler::r9);

		// Hot dispatch loop
		a.MarkLabel(loopLabel);
		a.CmpId(CX86Assembler::MakeIndRegOffAddress(CX86Assembler::rBP, static_cast<uint32>(offsetof(CMIPS, m_State.nHasException))), 0);
		a.JnzJx(doneLabel);
		a.CmpId(CX86Assembler::MakeIndRegOffAddress(CX86Assembler::rBP, static_cast<uint32>(offsetof(CMIPS, m_State.cycleQuota))), 0);
		a.JleJx(doneLabel);

		a.MovEd(CX86Assembler::rAX, CX86Assembler::MakeIndRegOffAddress(CX86Assembler::rBP, static_cast<uint32>(offsetof(CMIPS, m_State.nPC))));
		a.AndId(CX86Assembler::MakeRegisterAddress(CX86Assembler::rAX), 0x1FFFFFFFu);
		a.MovEd(CX86Assembler::rCX, CX86Assembler::MakeRegisterAddress(CX86Assembler::rAX));
		a.ShrEd(CX86Assembler::MakeRegisterAddress(CX86Assembler::rCX), 16);
		a.MovEq(CX86Assembler::rDX, CX86Assembler::MakeIndRegOffAddress(CX86Assembler::rSP, 0x20u));
		a.MovEq(CX86Assembler::rDX, CX86Assembler::MakeBaseOffIndexScaleAddress(CX86Assembler::rDX, 0, CX86Assembler::rCX, 8));
		a.TestEq(CX86Assembler::rDX, CX86Assembler::MakeRegisterAddress(CX86Assembler::rDX));
		a.JzJx(slowLabel);

		a.AndId(CX86Assembler::MakeRegisterAddress(CX86Assembler::rAX), 0xFFFCu);
		a.MovEq(CX86Assembler::rAX, CX86Assembler::MakeBaseOffIndexScaleAddress(CX86Assembler::rDX, 0, CX86Assembler::rAX, 2));
		a.TestEq(CX86Assembler::rAX, CX86Assembler::MakeRegisterAddress(CX86Assembler::rAX));
		a.JzJx(slowLabel);

		a.CallEd(CX86Assembler::MakeRegisterAddress(CX86Assembler::rAX));
		a.JmpJx(loopLabel);

		// Slow path: partition & compile missing block via C++ helper
		a.MarkLabel(slowLabel);
		a.MovEq(CX86Assembler::rCX, CX86Assembler::MakeIndRegOffAddress(CX86Assembler::rSP, 0x28u));
		a.MovIq(CX86Assembler::rAX, reinterpret_cast<uintptr_t>(&CEeExecutor::SlowLookupBlock));
		a.CallEd(CX86Assembler::MakeRegisterAddress(CX86Assembler::rAX));
		a.TestEq(CX86Assembler::rAX, CX86Assembler::MakeRegisterAddress(CX86Assembler::rAX));
		a.JzJx(doneLabel);
		a.CallEd(CX86Assembler::MakeRegisterAddress(CX86Assembler::rAX));
		a.JmpJx(loopLabel);

		// Restore state and return to C++
		a.MarkLabel(doneLabel);
		for(uint32 i = 0; i < 10; ++i)
		{
			a.MovapsVo(kSavedXmms[i], CX86Assembler::MakeIndRegOffAddress(CX86Assembler::rSP, 0x30u + i * 0x10u));
		}
		a.AddIq(CX86Assembler::MakeRegisterAddress(CX86Assembler::rSP), FRAME_SIZE);
		a.Pop(CX86Assembler::r15);
		a.Pop(CX86Assembler::r14);
		a.Pop(CX86Assembler::r13);
		a.Pop(CX86Assembler::r12);
		a.Pop(CX86Assembler::rDI);
		a.Pop(CX86Assembler::rSI);
		a.Pop(CX86Assembler::rBX);
		a.Pop(CX86Assembler::rBP);
		a.Ret();

		a.End();
		return CMemoryFunction(stream.GetBuffer(), stream.GetSize());
	}();
	return reinterpret_cast<NakedDispatcherFn>(s_dispatcher.GetCode());
}

void* CEeExecutor::SlowLookupBlock(CEeExecutor* self)
{
	uint32 address = self->m_context.m_State.nPC & self->m_addressMask;
	auto block = self->m_blockLookup.FindBlockAt(address);
	if(block->IsEmpty())
	{
		self->PartitionFunction(address);
		block = self->FindBlockStartingAt(address);
		assert(!block->IsEmpty());
	}
	return block->GetCode();
}
#endif

CEeExecutor::CEeExecutor(CMIPS& context, uint8* ram, uint8* fastMemBase)
    : CGenericMipsExecutor(context, 0x20000000, BLOCK_CATEGORY_PS2_EE)
    , m_ram(ram)
    , m_fastMemBase(fastMemBase)
{
	m_pageSize = framework_getpagesize();
#ifdef PLAY_EE_NAKED_SUPPORTED
	const char* noNaked = std::getenv("PLAY_NO_NAKED");
	m_useNakedBlocks = !(noNaked && noNaked[0] == '1');
	const char* noLean = std::getenv("PLAY_NO_LEAN_EPILOG");
	m_useLeanEpilog = m_useNakedBlocks && !(noLean && noLean[0] == '1');
#endif
}

int CEeExecutor::Execute(int cycles)
{
	int rem = 0;
#ifdef PLAY_EE_NAKED_SUPPORTED
	if(m_useNakedBlocks)
	{
		m_context.m_State.cycleQuota = cycles;
		GetNakedDispatcher()(&m_context, m_fastMemBase, m_blockLookup.GetCodeTable(), this);
		m_context.m_State.nHasException &= ~MIPS_EXCEPTION_STATUS_QUOTADONE;
		rem = m_context.m_State.cycleQuota;
	}
	else
#endif
	{
		rem = CGenericMipsExecutor::Execute(cycles);
	}
	if(!m_pendingNoFastMemBlocks.empty())
	{
		FlushPendingNoFastMemBlocks();
	}
	return rem;
}

void CEeExecutor::FlushPendingNoFastMemBlocks()
{
	for(uint32 blockPc : m_pendingNoFastMemBlocks)
	{
		if(m_noFastMemBlocks.insert(blockPc).second)
		{
			CGenericMipsExecutor::ClearActiveBlocksInRange(blockPc, blockPc + 4, false);
		}
	}
	m_pendingNoFastMemBlocks.clear();
}

void CEeExecutor::SetBlockFpRoundingModes(BlockFpRoundingModeMap blockFpRoundingModes)
{
	m_blockFpRoundingModes = std::move(blockFpRoundingModes);
}

void CEeExecutor::SetBlockFpUseAccurateAddSub(BlockFpUseAccurateAddSubSet blockFpUseAccurateAddSub)
{
	m_blockFpUseAccurateAddSub = std::move(blockFpUseAccurateAddSub);
}

void CEeExecutor::SetIdleLoopBlocks(IdleLoopBlockMap idleLoopBlocks)
{
	m_idleLoopBlocks = std::move(idleLoopBlocks);
}

void CEeExecutor::SetFastMathEnabled(bool enabled)
{
	m_fastMathEnabled = enabled;
}

void CEeExecutor::AddExceptionHandler()
{
	assert(g_eeExecutor == nullptr);
	g_eeExecutor = this;

#ifdef DISABLE_PROTECTION
	return;
#endif

#if defined(_WIN32)
	m_handler = AddVectoredExceptionHandler(TRUE, &CEeExecutor::HandleException);
	assert(m_handler != NULL);
#elif defined(__unix__) || defined(__ANDROID__)
	struct sigaction sigAction;
	sigAction.sa_handler = nullptr;
	sigAction.sa_sigaction = &HandleException;
	sigAction.sa_flags = SA_SIGINFO;
	sigemptyset(&sigAction.sa_mask);
	int result = sigaction(SIGSEGV, &sigAction, nullptr);
	assert(result >= 0);
#elif defined(__APPLE__) && !TARGET_OS_TV
	if(!m_running)
	{
		kern_return_t result = mach_port_allocate(mach_task_self(), MACH_PORT_RIGHT_RECEIVE, &m_port);
		assert(result == KERN_SUCCESS);

		m_running = true;
		m_handlerThread = std::thread([this]() { HandlerThreadProc(); });
	}

	AttachExceptionHandlerToThread();
#endif
}

void CEeExecutor::RemoveExceptionHandler()
{
#ifndef DISABLE_PROTECTION

#if defined(_WIN32)
	RemoveVectoredExceptionHandler(m_handler);
#elif defined(__APPLE__) && !TARGET_OS_TV
	m_running = false;
	m_handlerThread.join();
#endif

#endif //!DISABLE_PROTECTION

	g_eeExecutor = nullptr;
}

void CEeExecutor::AttachExceptionHandlerToThread()
{
	//Only necessary for macOS and iOS since the handler is set on a thread basis
#if defined(__APPLE__) && !TARGET_OS_TV
	assert(m_running);

	auto result = mach_port_insert_right(mach_task_self(), m_port, m_port, MACH_MSG_TYPE_MAKE_SEND);
	assert(result == KERN_SUCCESS);

	result = thread_set_exception_ports(mach_thread_self(), EXC_MASK_BAD_ACCESS, m_port, EXCEPTION_STATE | MACH_EXCEPTION_CODES, STATE_FLAVOR);
	assert(result == KERN_SUCCESS);

	result = mach_port_mod_refs(mach_task_self(), m_port, MACH_PORT_RIGHT_SEND, -1);
	assert(result == KERN_SUCCESS);
#endif
}

void CEeExecutor::Reset()
{
	SetMemoryProtected(m_ram, PS2::EE_RAM_SIZE, false);
	m_cachedBlocks.clear();
	m_blockFpRoundingModes.clear();
	m_idleLoopBlocks.clear();
	m_noFastMemBlocks.clear();
	m_pendingNoFastMemBlocks.clear();
	m_fastMathEnabled = false;
	CGenericMipsExecutor::Reset();
}

void CEeExecutor::ClearActiveBlocksInRange(uint32 start, uint32 end, bool executing)
{
	uint32 rangeSize = end - start;
	SetMemoryProtected(m_ram + start, rangeSize, false);
	CGenericMipsExecutor::ClearActiveBlocksInRange(start, end, executing);
}

BasicBlockPtr CEeExecutor::BlockFactory(CMIPS& context, uint32 start, uint32 end)
{
	uint32 blockSize = (end - start) + 4;

	//Kernel area is below 0x100000 and isn't protected. Some games will write code in there
	//but it is safe to assume that it won't change (code writes some data just besides itself
	//so it keeps generating exceptions, making the game slower)
	if(start >= 0x100000 && start < PS2::EE_RAM_SIZE)
	{
		SetMemoryProtected(m_ram + start, blockSize, true);
	}

	auto blockMemory = reinterpret_cast<uint32*>(alloca(blockSize));
	for(uint32 address = start; address <= end; address += 4)
	{
		uint32 index = (address - start) / 4;
		uint32 opcode = m_context.m_pMemoryMap->GetInstruction(address);
		blockMemory[index] = opcode;
	}

	auto xxHash = XXH3_128bits(blockMemory, blockSize);
	uint128 hash;
	memcpy(&hash, &xxHash, sizeof(xxHash));
	static_assert(sizeof(hash) == sizeof(xxHash));
	auto blockKey = std::make_pair(hash, blockSize);

	bool hasBreakpoint = m_context.HasBreakpointInRange(start, end);

	std::optional<Jitter::CJitter::ROUNDINGMODE> blockFpRoundingModeOverride;
	if(auto blockFpRoundingModeIterator = m_blockFpRoundingModes.find(start);
	   blockFpRoundingModeIterator != std::end(m_blockFpRoundingModes))
	{
		blockFpRoundingModeOverride = blockFpRoundingModeIterator->second;
	}

	bool isIdleLoopBlockOverride = false;
	if(auto idleLoopBlockIterator = m_idleLoopBlocks.find(start);
	   idleLoopBlockIterator != std::end(m_idleLoopBlocks))
	{
		const auto& checkBlockKey = idleLoopBlockIterator->second;
		if(!checkBlockKey.has_value() || (checkBlockKey.value() == blockKey))
		{
			isIdleLoopBlockOverride = true;
		}
	}

	bool fpUseAccurateAddSub = (m_blockFpUseAccurateAddSub.count(start) != 0);
	bool noFastMem = (m_noFastMemBlocks.count(start) != 0);

	bool isCacheableBlock = !hasBreakpoint && !blockFpRoundingModeOverride.has_value() && !isIdleLoopBlockOverride && !fpUseAccurateAddSub && !noFastMem;
	if(isCacheableBlock)
	{
		auto blockIterator = m_cachedBlocks.find(blockKey);
		if(blockIterator != std::end(m_cachedBlocks))
		{
			const auto& basicBlock(blockIterator->second);
			if(basicBlock->GetBeginAddress() == start && basicBlock->GetEndAddress() == end)
			{
				uint32 recycleCount = basicBlock->GetRecycleCount();
				basicBlock->SetRecycleCount(std::min<uint32>(RECYCLE_NOLINK_THRESHOLD, recycleCount + 1));
				return basicBlock;
			}
			else
			{
				auto result = std::make_shared<CEeBasicBlock>(context, start, end, m_blockCategory);
				result->SetUseNakedBlocks(m_useNakedBlocks);
				result->SetUseLeanEpilog(m_useLeanEpilog);
				result->CopyFunctionFrom(basicBlock);
				return result;
			}
		}
	}

	auto result = std::make_shared<CEeBasicBlock>(context, start, end, m_blockCategory);
	result->SetUseNakedBlocks(m_useNakedBlocks);
	result->SetUseLeanEpilog(m_useLeanEpilog);
	if(blockFpRoundingModeOverride.has_value())
	{
		result->SetFpRoundingMode(blockFpRoundingModeOverride.value());
	}
	if(isIdleLoopBlockOverride)
	{
		result->SetIsIdleLoopBlock();
	}
	if(fpUseAccurateAddSub)
	{
		result->AddBlockCompileHints(CMA_EE::COMPILEHINT_FPU_USE_ACCURATE_ADD_SUB);
	}
	if(noFastMem)
	{
		result->AddBlockCompileHints(CMA_EE::COMPILEHINT_NO_FASTMEM);
	}
	if(m_fastMathEnabled && !fpUseAccurateAddSub)
	{
		bool readsCop2Flags = false;
		const uint32 instCount = blockSize >> 2;
		for(uint32 i = 0; i < instCount; ++i)
		{
			const uint32 inst = blockMemory[i];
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
		result->AddBlockCompileHints(hints);
	}

	result->Compile();
	if(isCacheableBlock)
	{
		m_cachedBlocks.insert(std::make_pair(blockKey, result));
	}
	return result;
}

bool CEeExecutor::HandleAccessFault(intptr_t ptr)
{
	ptrdiff_t addr = reinterpret_cast<uint8*>(ptr) - m_ram;
	if(addr >= 0 && addr < PS2::EE_RAM_SIZE)
	{
		addr &= ~(m_pageSize - 1);
		ClearActiveBlocksInRange(addr, addr + m_pageSize, true);
		return true;
	}
	return false;
}

void CEeExecutor::SetMemoryProtected(void* addr, size_t size, bool protect)
{
#ifdef DISABLE_PROTECTION
	return;
#endif

#if defined(_WIN32)
	DWORD oldProtect = 0;
	BOOL result = VirtualProtect(addr, size, protect ? PAGE_READONLY : PAGE_READWRITE, &oldProtect);
	assert(result == TRUE);
#elif defined(__EMSCRIPTEN__)
	//Not supported on JavaScript/WebAssembly env
#elif defined(__unix__) || defined(__ANDROID__) || defined(__APPLE__)
	uintptr_t addrValue = reinterpret_cast<uintptr_t>(addr) & ~(m_pageSize - 1);
	addr = reinterpret_cast<void*>(addrValue);
	size = size + (m_pageSize - 1) & ~(m_pageSize - 1);
	int result = mprotect(addr, size, protect ? PROT_READ : PROT_READ | PROT_WRITE);
	assert(result >= 0);
#else
	assert(false);
#endif
}

#if defined(_WIN32)

LONG WINAPI CEeExecutor::HandleException(_EXCEPTION_POINTERS* exceptionInfo)
{
	return g_eeExecutor->HandleExceptionInternal(exceptionInfo);
}

#if defined(_M_X64)
static DWORD64* GetContextGpr(PCONTEXT ctx, uint8 reg)
{
	switch(reg & 0x0Fu)
	{
	case 0: return &ctx->Rax;
	case 1: return &ctx->Rcx;
	case 2: return &ctx->Rdx;
	case 3: return &ctx->Rbx;
	case 4: return &ctx->Rsp;
	case 5: return &ctx->Rbp;
	case 6: return &ctx->Rsi;
	case 7: return &ctx->Rdi;
	case 8: return &ctx->R8;
	case 9: return &ctx->R9;
	case 10: return &ctx->R10;
	case 11: return &ctx->R11;
	case 12: return &ctx->R12;
	case 13: return &ctx->R13;
	case 14: return &ctx->R14;
	case 15: return &ctx->R15;
	default: return &ctx->Rax;
	}
}

static M128A* GetContextXmm(PCONTEXT ctx, uint8 reg)
{
	return &ctx->Xmm0 + (reg & 0x0Fu);
}

bool CEeExecutor::HandleFastMemFault(PCONTEXT ctx, uintptr_t faultAddr)
{
	if(!m_fastMemBase) return false;
	const uintptr_t base = reinterpret_cast<uintptr_t>(m_fastMemBase);
	if(faultAddr < base || faultAddr >= (base + 0x100000000ULL)) return false;
	if(ctx->Rbp != reinterpret_cast<DWORD64>(&m_context)) return false;

	const uint32 guestAddr = static_cast<uint32>(faultAddr - base);
	const uint8* p = reinterpret_cast<const uint8*>(ctx->Rip);

	bool op16 = false;
	bool hasRex = false;
	uint8 rex = 0;
	bool isVex = false;
	uint8 vexR = 0;

	while(*p == 0x66u)
	{
		op16 = true;
		++p;
	}

	if((*p & 0xF0u) == 0x40u)
	{
		hasRex = true;
		rex = *p++;
	}
	else if(*p == 0xC5u)
	{
		isVex = true;
		++p;
		const uint8 b1 = *p++;
		vexR = ((b1 >> 7) & 1u) ^ 1u;
	}
	else if(*p == 0xC4u)
	{
		isVex = true;
		++p;
		const uint8 b1 = *p++;
		const uint8 b2 = *p++;
		(void)b2;
		if((b1 & 0x1Fu) != 1u) return false;
		vexR = ((b1 >> 7) & 1u) ^ 1u;
	}

	enum class OpKind
	{
		Load8,
		Load16,
		Load32,
		Load64,
		Load128,
		Store8,
		Store16,
		Store32,
		Store64,
		Store128,
		StoreImm8,
		StoreImm16,
		StoreImm32,
		StoreImm64,
	};

	OpKind kind;
	const bool rexW = (rex & 0x08u) != 0;
	if(isVex)
	{
		const uint8 op = *p++;
		if(op == 0x28u || op == 0x10u) kind = OpKind::Load128;
		else if(op == 0x29u || op == 0x11u) kind = OpKind::Store128;
		else return false;
	}
	else
	{
		const uint8 op = *p++;
		if(op == 0x0Fu)
		{
			const uint8 op2 = *p++;
			if(op2 == 0xB6u) kind = OpKind::Load8;
			else if(op2 == 0xB7u) kind = OpKind::Load16;
			else if(op2 == 0x28u || op2 == 0x10u) kind = OpKind::Load128;
			else if(op2 == 0x29u || op2 == 0x11u) kind = OpKind::Store128;
			else return false;
		}
		else if(op == 0x8Bu) kind = rexW ? OpKind::Load64 : OpKind::Load32;
		else if(op == 0x89u) kind = rexW ? OpKind::Store64 : (op16 ? OpKind::Store16 : OpKind::Store32);
		else if(op == 0x88u) kind = OpKind::Store8;
		else if(op == 0xC6u) kind = OpKind::StoreImm8;
		else if(op == 0xC7u) kind = rexW ? OpKind::StoreImm64 : (op16 ? OpKind::StoreImm16 : OpKind::StoreImm32);
		else return false;
	}

	const uint8 modrm = *p++;
	const uint8 mod = (modrm >> 6) & 3u;
	const uint8 reg = static_cast<uint8>(((modrm >> 3) & 7u) | ((isVex ? vexR : ((rex >> 2) & 1u)) << 3));
	const uint8 rm = modrm & 7u;
	if(mod == 3u) return false;

	if(rm == 4u)
	{
		const uint8 sib = *p++;
		if(mod == 0u && (sib & 7u) == 5u) p += 4;
	}
	else if(mod == 0u && rm == 5u)
	{
		p += 4;
	}

	if(mod == 1u) p += 1;
	else if(mod == 2u) p += 4;

	switch(kind)
	{
	case OpKind::Load8:
		*GetContextGpr(ctx, reg) = static_cast<DWORD64>(MemoryUtils_GetByteProxy(&m_context, guestAddr) & 0xFFu);
		break;
	case OpKind::Load16:
		*GetContextGpr(ctx, reg) = static_cast<DWORD64>(MemoryUtils_GetHalfProxy(&m_context, guestAddr) & 0xFFFFu);
		break;
	case OpKind::Load32:
		*GetContextGpr(ctx, reg) = static_cast<DWORD64>(MemoryUtils_GetWordProxy(&m_context, guestAddr));
		break;
	case OpKind::Load64:
		*GetContextGpr(ctx, reg) = static_cast<DWORD64>(MemoryUtils_GetDoubleProxy(&m_context, guestAddr));
		break;
	case OpKind::Load128:
	{
		uint128 val = MemoryUtils_GetQuadProxy(&m_context, guestAddr);
		std::memcpy(GetContextXmm(ctx, reg), &val, 16);
		break;
	}
	case OpKind::Store8:
	{
		uint32 val = (!hasRex && reg >= 4u)
		                 ? static_cast<uint32>((*GetContextGpr(ctx, reg - 4u) >> 8) & 0xFFu)
		                 : static_cast<uint32>(*GetContextGpr(ctx, reg) & 0xFFu);
		MemoryUtils_SetByteProxy(&m_context, val, guestAddr);
		break;
	}
	case OpKind::Store16:
		MemoryUtils_SetHalfProxy(&m_context, static_cast<uint32>(*GetContextGpr(ctx, reg) & 0xFFFFu), guestAddr);
		break;
	case OpKind::Store32:
		MemoryUtils_SetWordProxy(&m_context, static_cast<uint32>(*GetContextGpr(ctx, reg)), guestAddr);
		break;
	case OpKind::Store64:
		MemoryUtils_SetDoubleProxy(&m_context, static_cast<uint64>(*GetContextGpr(ctx, reg)), guestAddr);
		break;
	case OpKind::Store128:
	{
		uint128 val;
		std::memcpy(&val, GetContextXmm(ctx, reg), 16);
		MemoryUtils_SetQuadProxy(&m_context, val, guestAddr);
		break;
	}
	case OpKind::StoreImm8:
	{
		const uint8 imm = *p++;
		MemoryUtils_SetByteProxy(&m_context, static_cast<uint32>(imm), guestAddr);
		break;
	}
	case OpKind::StoreImm16:
	{
		uint16 imm = 0;
		std::memcpy(&imm, p, 2);
		p += 2;
		MemoryUtils_SetHalfProxy(&m_context, static_cast<uint32>(imm), guestAddr);
		break;
	}
	case OpKind::StoreImm32:
	{
		uint32 imm = 0;
		std::memcpy(&imm, p, 4);
		p += 4;
		MemoryUtils_SetWordProxy(&m_context, imm, guestAddr);
		break;
	}
	case OpKind::StoreImm64:
	{
		int32 simm = 0;
		std::memcpy(&simm, p, 4);
		p += 4;
		MemoryUtils_SetDoubleProxy(&m_context, static_cast<uint64>(static_cast<int64>(simm)), guestAddr);
		break;
	}
	}

	ctx->Rip = reinterpret_cast<DWORD64>(p);

	const uint32 blockPc = m_context.m_State.nPC & m_addressMask;
	if(m_noFastMemBlocks.count(blockPc) == 0)
	{
		m_pendingNoFastMemBlocks.push_back(blockPc);
	}
	return true;
}
#endif

LONG CEeExecutor::HandleExceptionInternal(_EXCEPTION_POINTERS* exceptionInfo)
{
	auto exceptionRecord = exceptionInfo->ExceptionRecord;
	if(exceptionRecord->ExceptionCode == EXCEPTION_ACCESS_VIOLATION)
	{
		const uintptr_t faultAddr = static_cast<uintptr_t>(exceptionRecord->ExceptionInformation[1]);
		if(HandleAccessFault(static_cast<intptr_t>(faultAddr)))
		{
			return EXCEPTION_CONTINUE_EXECUTION;
		}
#if defined(_M_X64)
		if(HandleFastMemFault(exceptionInfo->ContextRecord, faultAddr))
		{
			return EXCEPTION_CONTINUE_EXECUTION;
		}
#endif
	}
	return EXCEPTION_CONTINUE_SEARCH;
}

#elif defined(__unix__) || defined(__ANDROID__)

void CEeExecutor::HandleException(int sigId, siginfo_t* sigInfo, void* baseContext)
{
	g_eeExecutor->HandleExceptionInternal(sigId, sigInfo, baseContext);
}

void CEeExecutor::HandleExceptionInternal(int sigId, siginfo_t* sigInfo, void* baseContext)
{
	if(sigId != SIGSEGV) return;
	if(HandleAccessFault(reinterpret_cast<intptr_t>(sigInfo->si_addr)))
	{
		return;
	}
	signal(SIGSEGV, SIG_DFL);
}

#elif defined(__APPLE__) && !TARGET_OS_TV

void CEeExecutor::HandlerThreadProc()
{
#pragma pack(push, 4)
	struct INPUT_MESSAGE
	{
		mach_msg_header_t head;
		NDR_record_t ndr;
		exception_type_t exception;
		mach_msg_type_number_t codeCount;
		intptr_t code[2];
		int flavor;
		mach_msg_type_number_t stateCount;
		natural_t state[STATE_FLAVOR_COUNT];
		mach_msg_trailer_t trailer;
	};
	struct OUTPUT_MESSAGE
	{
		mach_msg_header_t head;
		NDR_record_t ndr;
		kern_return_t result;
		int flavor;
		mach_msg_type_number_t stateCount;
		natural_t state[STATE_FLAVOR_COUNT];
	};
#pragma pack(pop)

	while(m_running)
	{
		kern_return_t result = KERN_SUCCESS;

		INPUT_MESSAGE inMsg;
		result = mach_msg(&inMsg.head, MACH_RCV_MSG | MACH_RCV_LARGE | MACH_RCV_TIMEOUT, 0, sizeof(inMsg), m_port, 1000, MACH_PORT_NULL);
		if(result == MACH_RCV_TIMED_OUT) continue;
		assert(result == KERN_SUCCESS);

		assert(inMsg.head.msgh_id == 2406); //MACH_EXCEPTION_RAISE_RPC
		assert(inMsg.flavor == STATE_FLAVOR);
		assert(inMsg.stateCount == STATE_FLAVOR_COUNT);

		bool success = HandleAccessFault(inMsg.code[1]);

		OUTPUT_MESSAGE outMsg;
		outMsg.head.msgh_bits = MACH_MSGH_BITS(MACH_MSGH_BITS_REMOTE(inMsg.head.msgh_bits), 0);
		outMsg.head.msgh_remote_port = inMsg.head.msgh_remote_port;
		outMsg.head.msgh_local_port = MACH_PORT_NULL;
		outMsg.head.msgh_id = inMsg.head.msgh_id + 100;
		outMsg.head.msgh_size = sizeof(outMsg);
		outMsg.ndr = inMsg.ndr;

		if(success)
		{
			outMsg.result = KERN_SUCCESS;
			outMsg.flavor = STATE_FLAVOR;
			outMsg.stateCount = STATE_FLAVOR_COUNT;
			memcpy(outMsg.state, inMsg.state, STATE_FLAVOR_COUNT * sizeof(natural_t));
		}
		else
		{
			outMsg.result = KERN_FAILURE;
			outMsg.flavor = 0;
			outMsg.stateCount = 0;
		}

		result = mach_msg(&outMsg.head, MACH_SEND_MSG | MACH_RCV_LARGE, sizeof(outMsg), 0, MACH_PORT_NULL, MACH_MSG_TIMEOUT_NONE, MACH_PORT_NULL);
		assert(result == KERN_SUCCESS);
	}
}

#endif
