#include "BasicBlock.h"
#include "JitBlockCache.h"
#include "MemStream.h"
#include "offsetof_def.h"
#include "MipsJitter.h"
#include "Jitter_CodeGenFactory.h"
#include "xxhash.h"

#if defined(AOT_BUILD_CACHE) || defined(AOT_USE_CACHE)
#define AOT_ENABLED
#endif

#ifdef AOT_ENABLED

#include "xxhash.h"

#include "StdStream.h"
#include "StdStreamUtils.h"

#endif

#ifdef VTUNE_ENABLED
#include <jitprofiling.h>
#include "string_format.h"
#endif

#ifdef AOT_USE_CACHE

#pragma pack(push, 1)
struct AOT_BLOCK
{
	AOT_BLOCK_KEY key;
	void* fct;
};
#pragma pack(pop)

extern "C"
{
	extern AOT_BLOCK _aot_firstBlock;
	extern uint32 _aot_blockCount;
}

#endif

#define INVALID_LINK_SLOT (~0U)

CBasicBlock::CBasicBlock(CMIPS& context, uint32 begin, uint32 end, BLOCK_CATEGORY category)
    : m_begin(begin)
    , m_end(end)
    , m_category(category)
    , m_context(context)
#ifdef AOT_USE_CACHE
    , m_function(nullptr)
#endif
{
	assert(m_end >= m_begin);
	for(uint32 i = 0; i < LINK_SLOT_MAX; i++)
	{
#ifdef _DEBUG
		m_linkBlock[i] = nullptr;
#endif
		m_linkBlockTrampolineOffset[i] = INVALID_LINK_SLOT;
	}
}

#ifdef AOT_BUILD_CACHE

Framework::CStdStream* CBasicBlock::m_aotBlockOutputStream(nullptr);
std::mutex CBasicBlock::m_aotBlockOutputStreamMutex;

void CBasicBlock::SetAotBlockOutputStream(Framework::CStdStream* outputStream)
{
	assert(m_aotBlockOutputStream == nullptr || outputStream == nullptr);
	m_aotBlockOutputStream = outputStream;
}

#endif

bool CBasicBlock::BuildCacheKey(CJitBlockCache::CacheKey& cacheKey) const
{
#ifndef AOT_USE_CACHE
	auto& diskCache = CJitBlockCache::GetInstance();
	if(!diskCache.IsEnabled() || IsEmpty()
#ifdef DEBUGGER_INCLUDED
	   || HasBreakpoint()
#endif
	   || (m_end < m_begin) || (((m_end - m_begin) / 4) + 1 > 2048))
	{
		return false;
	}

	uintptr_t modBase = diskCache.GetModuleBase();
	uint32 modSize = diskCache.GetModuleImageSize();
	uintptr_t translatorPtr = reinterpret_cast<uintptr_t>(m_context.m_pAddrTranslator);
	if(translatorPtr != 0 && (translatorPtr < modBase || (translatorPtr - modBase) >= modSize))
	{
		return false;
	}

	uint32 instCount = ((m_end - m_begin) / 4) + 1;
	uint32 blockSizeByte = instCount * 4;
	uint32 blockData[2048];
	for(uint32 i = 0; i < instCount; ++i)
	{
		blockData[i] = m_context.m_pMemoryMap->GetInstruction(m_begin + (i * 4));
	}
	auto xxHash = XXH3_128bits(blockData, blockSizeByte);
	cacheKey.hashLo = xxHash.low64;
	cacheKey.hashHi = xxHash.high64;
	cacheKey.blockSizeByte = blockSizeByte;
	cacheKey.category = static_cast<uint32>(m_category);
	cacheKey.addrTranslatorRva = translatorPtr ? static_cast<uint32>(translatorPtr - modBase) : 0;
	cacheKey.extraFlags = GetCacheExtraFlags();
	return true;
#else
	return false;
#endif
}

bool CBasicBlock::Precompile(CJitBlockCache::PrecompiledBlock& outBlock)
{
#ifndef AOT_USE_CACHE
	auto& diskCache = CJitBlockCache::GetInstance();
	CJitBlockCache::CacheKey cacheKey{};
	if(!BuildCacheKey(cacheKey))
	{
		return false;
	}
	if(diskCache.Contains(cacheKey))
	{
		return false;
	}

	std::vector<CJitBlockCache::Reloc> relocs;
	bool allRelocsValid = true;

	Framework::CMemStream stream;
	{
		static thread_local std::unique_ptr<CMipsJitter> jitter;
		if(!jitter)
		{
			Jitter::CCodeGen* codeGen = Jitter::CreateCodeGen();
			jitter = std::make_unique<CMipsJitter>(codeGen);
		}

		auto* codeGen = jitter->GetCodeGen();
		codeGen->SetNakedBlocks(m_useNakedBlocks);
		const uint32 pinnedRefOffset = (m_useNakedBlocks && m_context.m_fastMemBase != nullptr)
		                                   ? static_cast<uint32>(offsetof(CMIPS, m_fastMemBase))
		                                   : ~0u;
		codeGen->SetPinnedRefOffset(pinnedRefOffset);

		codeGen->SetExternalSymbolReferencedHandler([&](auto symbol, auto offset, auto refType) {
			this->HandleExternalFunctionReference(symbol, offset, refType);
			uintptr_t base = diskCache.GetModuleBase();
			uint32 imgSize = diskCache.GetModuleImageSize();
			if(refType == Jitter::CCodeGen::SYMBOL_REF_TYPE::NATIVE_POINTER &&
			   symbol >= base && (symbol - base) < imgSize)
			{
				relocs.push_back({offset, static_cast<uint32>(symbol - base)});
			}
			else
			{
				allRelocsValid = false;
			}
		});
		jitter->SetStream(&stream);
		jitter->Begin();
		CompileRange(jitter.get());
		jitter->End();
	}

	if(!allRelocsValid || !IsCacheableAfterCompile() || stream.GetSize() == 0)
	{
		return false;
	}

	outBlock.key = cacheKey;
	outBlock.code.assign(stream.GetBuffer(), stream.GetBuffer() + stream.GetSize());
	outBlock.relocs = std::move(relocs);
	outBlock.linkNext = m_linkBlockTrampolineOffset[LINK_SLOT_NEXT];
	outBlock.linkBranch = m_linkBlockTrampolineOffset[LINK_SLOT_BRANCH];
	return true;
#else
	return false;
#endif
}

void CBasicBlock::Compile()
{
#ifndef AOT_USE_CACHE
	auto& diskCache = CJitBlockCache::GetInstance();
	CJitBlockCache::CacheKey cacheKey{};
	bool canUseCache = BuildCacheKey(cacheKey);
	if(canUseCache)
	{
		uint32 linkNext = INVALID_LINK_SLOT;
		uint32 linkBranch = INVALID_LINK_SLOT;
		if(diskCache.TryLoad(cacheKey, m_function, linkNext, linkBranch))
		{
			m_linkBlockTrampolineOffset[LINK_SLOT_NEXT] = linkNext;
			m_linkBlockTrampolineOffset[LINK_SLOT_BRANCH] = linkBranch;
			return;
		}
	}

	std::vector<CJitBlockCache::Reloc> relocs;
	bool allRelocsValid = true;

	Framework::CMemStream stream;
	{
		static thread_local std::unique_ptr<CMipsJitter> jitter;
		if(!jitter)
		{
			Jitter::CCodeGen* codeGen = Jitter::CreateCodeGen();
			jitter = std::make_unique<CMipsJitter>(codeGen);
		}

		auto* codeGen = jitter->GetCodeGen();
		codeGen->SetNakedBlocks(m_useNakedBlocks);
		const uint32 pinnedRefOffset = (m_useNakedBlocks && m_context.m_fastMemBase != nullptr)
		                                   ? static_cast<uint32>(offsetof(CMIPS, m_fastMemBase))
		                                   : ~0u;
		codeGen->SetPinnedRefOffset(pinnedRefOffset);

		codeGen->SetExternalSymbolReferencedHandler([&](auto symbol, auto offset, auto refType) {
			this->HandleExternalFunctionReference(symbol, offset, refType);
			if(canUseCache)
			{
				uintptr_t base = diskCache.GetModuleBase();
				uint32 imgSize = diskCache.GetModuleImageSize();
				if(refType == Jitter::CCodeGen::SYMBOL_REF_TYPE::NATIVE_POINTER &&
				   symbol >= base && (symbol - base) < imgSize)
				{
					relocs.push_back({offset, static_cast<uint32>(symbol - base)});
				}
				else
				{
					allRelocsValid = false;
				}
			}
		});
		jitter->SetStream(&stream);
		jitter->Begin();
		CompileRange(jitter.get());
		jitter->End();
	}

	m_function = CMemoryFunction(stream.GetBuffer(), stream.GetSize());

	if(canUseCache && allRelocsValid && IsCacheableAfterCompile())
	{
		diskCache.Store(cacheKey, stream.GetBuffer(), stream.GetSize(), relocs,
		                m_linkBlockTrampolineOffset[LINK_SLOT_NEXT],
		                m_linkBlockTrampolineOffset[LINK_SLOT_BRANCH]);
	}

#ifdef VTUNE_ENABLED
	if(iJIT_IsProfilingActive() == iJIT_SAMPLING_ON)
	{
		iJIT_Method_Load jmethod = {};
		jmethod.method_id = iJIT_GetNewMethodID();
		jmethod.class_file_name = "";
		jmethod.source_file_name = __FILE__;

		jmethod.method_load_address = m_function.GetCode();
		jmethod.method_size = m_function.GetSize();
		jmethod.line_number_size = 0;

		auto functionName = string_format("BasicBlock_0x%08X_0x%08X", m_begin, m_end);

		jmethod.method_name = const_cast<char*>(functionName.c_str());
		iJIT_NotifyEvent(iJVM_EVENT_TYPE_METHOD_LOAD_FINISHED, reinterpret_cast<void*>(&jmethod));
	}
#endif

#endif

#ifdef AOT_ENABLED

	size_t blockSize = ((m_end - m_begin) / 4) + 1;
	size_t blockSizeByte = blockSize * 4;
	auto blockData = new uint32[blockSize];

	if(!IsEmpty())
	{
		for(uint32 i = 0; i < blockSize; i++)
		{
			blockData[i] = m_context.m_pMemoryMap->GetInstruction(m_begin + (i * 4));
		}
	}
	else
	{
		//The empty block has no data per se
		assert(blockSize == 1);
		blockData[0] = ~0;
	}

	auto xxHash = XXH3_128bits(blockData, blockSizeByte);
	uint128 hash;
	memcpy(&hash, &xxHash, sizeof(xxHash));

#endif

#ifdef AOT_USE_CACHE

	AOT_BLOCK* blocksBegin = &_aot_firstBlock;
	AOT_BLOCK* blocksEnd = blocksBegin + _aot_blockCount;

	AOT_BLOCK blockRef = {{m_category, hash, blockSizeByte}, nullptr};

	static const auto blockComparer =
	    [](const AOT_BLOCK& item1, const AOT_BLOCK& item2) {
		    return item1.key < item2.key;
	    };

	//	assert(std::is_sorted(blocksBegin, blocksEnd, blockComparer));

	bool blockExists = std::binary_search(blocksBegin, blocksEnd, blockRef, blockComparer);
	auto blockIterator = std::lower_bound(blocksBegin, blocksEnd, blockRef, blockComparer);

	assert(blockExists);
	assert(blockIterator != blocksEnd);
	assert(blockIterator->key.hash == hash);
	assert(blockIterator->key.size == blockSizeByte);

	m_function = reinterpret_cast<void (*)(void*)>(blockIterator->fct);

#endif

#ifdef AOT_BUILD_CACHE
	if(m_aotBlockOutputStream)
	{
		std::lock_guard<std::mutex> lock(m_aotBlockOutputStreamMutex);

		m_aotBlockOutputStream->Write32(m_category);
		m_aotBlockOutputStream->Write(&hash, sizeof(hash));
		m_aotBlockOutputStream->Write32(blockSizeByte);
		m_aotBlockOutputStream->Write(blockData, blockSizeByte);
	}
#endif
}

void CBasicBlock::AddBlockCompileHints(uint32 compileHints)
{
	m_blockCompileHints |= compileHints;
}

bool CBasicBlock::ComputeLoopsOnItself() const
{
	if(IsEmpty() || m_begin == m_end)
	{
		return false;
	}
	uint32 branchInstAddr = m_end - 4;
	uint32 inst = m_context.m_pMemoryMap->GetInstruction(branchInstAddr);
	if(m_context.m_pArch->IsInstructionBranch(&m_context, branchInstAddr, inst) != MIPS_BRANCH_NORMAL)
	{
		return false;
	}
	uint32 target = m_context.m_pArch->GetInstructionEffectiveAddress(&m_context, branchInstAddr, inst);
	if(target == MIPS_INVALID_PC)
	{
		return false;
	}
	return target == m_begin;
}

uint64 CBasicBlock::GetCacheExtraFlags() const
{
	uint64 flags = static_cast<uint64>(m_blockCompileHints);
	if(m_context.m_pageLookup != nullptr) flags |= (1ULL << 32);
	if(m_context.m_TLBExceptionChecker != nullptr) flags |= (1ULL << 33);
	if(ComputeLoopsOnItself()) flags |= (1ULL << 34);
	if(m_context.m_fastMemBase != nullptr) flags |= (1ULL << 39);
	if(m_useNakedBlocks) flags |= (1ULL << 40);
	if(m_useNakedBlocks && m_context.m_fastMemBase != nullptr) flags |= (1ULL << 41);
	if(m_useLeanEpilog) flags |= (1ULL << 42);
	return flags;
}

void CBasicBlock::CompileRange(CMipsJitter* jitter)
{
	if(IsEmpty())
	{
		jitter->JumpTo(reinterpret_cast<void*>(&EmptyBlockHandler));
		return;
	}

	bool loopsOnItself = ComputeLoopsOnItself();

	m_context.m_pArch->SetCompileHints(m_blockCompileHints);

	CompileProlog(jitter);
	jitter->MarkFirstBlockLabel();

	for(uint32 address = m_begin; address <= m_end; address += 4)
	{
		m_context.m_pArch->CompileInstruction(
		    address,
		    jitter,
		    &m_context, address - m_begin);
		//Sanity check
		assert(jitter->IsStackEmpty());
	}

	jitter->MarkLastBlockLabel();
	CompileEpilog(jitter, loopsOnItself);
}

void CBasicBlock::CompileProlog(CMipsJitter* jitter)
{
#ifdef DEBUGGER_INCLUDED
	if(HasBreakpoint())
	{
		jitter->PushCtx();
		jitter->Call(reinterpret_cast<void*>(&BreakpointFilter), 1, Jitter::CJitter::RETURN_VALUE_32);

		jitter->PushCst(0);
		jitter->BeginIf(Jitter::CONDITION_EQ);
		{
			jitter->JumpTo(reinterpret_cast<void*>(&BreakpointHandler));
		}
		jitter->EndIf();
	}
#endif
}

CBasicBlock::EPILOG_BRANCH_TYPE CBasicBlock::ComputeEpilogBranchType() const
{
	if(IsEmpty() || (m_category != BLOCK_CATEGORY_PS2_EE && m_category != BLOCK_CATEGORY_PS2_IOP))
	{
		return EPILOG_BRANCH_TYPE::CONDITIONAL;
	}

	bool hasDirect = false;
	bool hasIndirect = false;

	for(uint32 addr = m_begin; addr <= m_end; addr += 4)
	{
		uint32 inst = m_context.m_pMemoryMap->GetInstruction(addr);
		auto bt = m_context.m_pArch->IsInstructionBranch(&m_context, addr, inst);
		if(bt == MIPS_BRANCH_NONE) continue;

		uint32 op = (inst >> 26) & 0x3Fu;
		uint32 rs = (inst >> 21) & 0x1Fu;
		uint32 rt = (inst >> 16) & 0x1Fu;
		uint32 fn = inst & 0x3Fu;

		if(op == 0x02u || op == 0x03u ||                                 // J, JAL
		   ((op == 0x04u || op == 0x14u) && rs == rt) ||                 // BEQ/BEQL rX, rX
		   (op == 0x06u && rs == 0u) ||                                  // BLEZ r0
		   (op == 0x01u && rs == 0u && (rt == 0x01u || rt == 0x11u)))    // BGEZ/BGEZAL r0
		{
			hasDirect = true;
		}
		else if((op == 0x00u && (fn == 0x08u || fn == 0x09u)) ||         // JR, JALR
		        (inst == 0x42000018u))                                   // ERET
		{
			hasIndirect = true;
		}
		else if(bt == MIPS_BRANCH_NODELAY)
		{
			// SYSCALL, BREAK, IOP dynamic-link ADDIU r0, r0, imm: does not write nDelayedJumpAddr
			continue;
		}
		else
		{
			return EPILOG_BRANCH_TYPE::CONDITIONAL;
		}
	}

	if(hasDirect && hasIndirect) return EPILOG_BRANCH_TYPE::CONDITIONAL;
	if(hasDirect) return EPILOG_BRANCH_TYPE::ALWAYS_DIRECT;
	if(hasIndirect) return EPILOG_BRANCH_TYPE::ALWAYS_INDIRECT;
	return EPILOG_BRANCH_TYPE::NONE;
}

void CBasicBlock::CompileEpilog(CMipsJitter* jitter, bool loopsOnItself)
{
	const uint32 instCount = ((m_end - m_begin) / 4) + 1;

	if(!m_useLeanEpilog)
	{
		//Update cycle quota
		jitter->PushRel(offsetof(CMIPS, m_State.cycleQuota));
		jitter->PushCst(instCount);
		jitter->Sub();
		jitter->PullRel(offsetof(CMIPS, m_State.cycleQuota));

		jitter->PushRel(offsetof(CMIPS, m_State.cycleQuota));
		jitter->PushCst(0);
		jitter->BeginIf(Jitter::CONDITION_LE);
		{
			jitter->PushRel(offsetof(CMIPS, m_State.nHasException));
			jitter->PushCst(MIPS_EXCEPTION_STATUS_QUOTADONE);
			jitter->Or();
			jitter->PullRel(offsetof(CMIPS, m_State.nHasException));
		}
		jitter->EndIf();
	}

	const auto emitBranchPath = [&](bool allowBranchLink) {
		jitter->PushRel(offsetof(CMIPS, m_State.nDelayedJumpAddr));
		jitter->PullRel(offsetof(CMIPS, m_State.nPC));

		jitter->PushCst(MIPS_INVALID_PC);
		jitter->PullRel(offsetof(CMIPS, m_State.nDelayedJumpAddr));

		if(loopsOnItself)
		{
			if(m_useLeanEpilog)
			{
				jitter->PushRel(offsetof(CMIPS, m_State.cycleQuota));
				jitter->PushCst(instCount);
				jitter->Sub();
				jitter->PullRel(offsetof(CMIPS, m_State.cycleQuota));

				jitter->PushRel(offsetof(CMIPS, m_State.cycleQuota));
				jitter->PushCst(0);
				jitter->BeginIf(Jitter::CONDITION_GT);
				{
					jitter->PushRel(offsetof(CMIPS, m_State.nHasException));
					jitter->PushCst(0);
					jitter->BeginIf(Jitter::CONDITION_EQ);
					{
						jitter->Goto(jitter->GetFirstBlockLabel());
					}
					jitter->EndIf();
				}
				jitter->EndIf();
			}
			else
			{
				jitter->PushRel(offsetof(CMIPS, m_State.nHasException));
				jitter->PushCst(0);
				jitter->BeginIf(Jitter::CONDITION_EQ);
				{
					jitter->Goto(jitter->GetFirstBlockLabel());
				}
				jitter->EndIf();
			}
		}
		else if(allowBranchLink)
		{
#if !defined(AOT_BUILD_CACHE) && !defined(__EMSCRIPTEN__)
			if(m_useLeanEpilog)
			{
				jitter->JumpToDynamicWithQuota(
				    reinterpret_cast<void*>(&BranchBlockTrampoline),
				    instCount,
				    offsetof(CMIPS, m_State.cycleQuota),
				    offsetof(CMIPS, m_State.nHasException));
			}
			else
			{
				jitter->PushRel(offsetof(CMIPS, m_State.nHasException));
				jitter->PushCst(0);
				jitter->BeginIf(Jitter::CONDITION_EQ);
				{
					jitter->JumpToDynamic(reinterpret_cast<void*>(&BranchBlockTrampoline));
				}
				jitter->EndIf();
			}
#endif
		}
		else if(m_useLeanEpilog)
		{
			jitter->PushRel(offsetof(CMIPS, m_State.cycleQuota));
			jitter->PushCst(instCount);
			jitter->Sub();
			jitter->PullRel(offsetof(CMIPS, m_State.cycleQuota));
		}
	};

	const auto emitFallthroughPath = [&]() {
		jitter->PushRel(offsetof(CMIPS, m_State.nPC));
		jitter->PushCst(m_end - m_begin + 4);
		jitter->Add();
		jitter->PullRel(offsetof(CMIPS, m_State.nPC));

#if !defined(AOT_BUILD_CACHE) && !defined(__EMSCRIPTEN__)
		if(m_useLeanEpilog)
		{
			jitter->JumpToDynamicWithQuota(
			    reinterpret_cast<void*>(&NextBlockTrampoline),
			    instCount,
			    offsetof(CMIPS, m_State.cycleQuota),
			    offsetof(CMIPS, m_State.nHasException));
		}
		else
		{
			jitter->PushRel(offsetof(CMIPS, m_State.nHasException));
			jitter->PushCst(0);
			jitter->BeginIf(Jitter::CONDITION_EQ);
			{
				jitter->JumpToDynamic(reinterpret_cast<void*>(&NextBlockTrampoline));
			}
			jitter->EndIf();
		}
#endif
	};

	switch(ComputeEpilogBranchType())
	{
	case EPILOG_BRANCH_TYPE::NONE:
		emitFallthroughPath();
		break;
	case EPILOG_BRANCH_TYPE::ALWAYS_DIRECT:
		emitBranchPath(true);
		break;
	case EPILOG_BRANCH_TYPE::ALWAYS_INDIRECT:
		emitBranchPath(false);
		break;
	case EPILOG_BRANCH_TYPE::CONDITIONAL:
	default:
		jitter->PushCst(MIPS_INVALID_PC);
		jitter->PushRel(offsetof(CMIPS, m_State.nDelayedJumpAddr));
		jitter->BeginIf(Jitter::CONDITION_NE);
		{
			emitBranchPath(true);
		}
		jitter->Else();
		{
			emitFallthroughPath();
		}
		jitter->EndIf();
		break;
	}
}

void CBasicBlock::Execute()
{
	m_function(&m_context);

	assert(m_context.m_State.nGPR[0].nV0 == 0);
	assert(m_context.m_State.nGPR[0].nV1 == 0);
	assert(m_context.m_State.nGPR[0].nV2 == 0);
	assert(m_context.m_State.nGPR[0].nV3 == 0);
	assert((m_context.m_State.nPC & 3) == 0);
	assert(m_context.m_State.nCOP2[0].nV0 == 0x00000000);
	assert(m_context.m_State.nCOP2[0].nV1 == 0x00000000);
	assert(m_context.m_State.nCOP2[0].nV2 == 0x00000000);
	assert(m_context.m_State.nCOP2[0].nV3 == 0x3F800000);
	assert(m_context.m_State.nCOP2VI[0] == 0);
}

uint32 CBasicBlock::GetBeginAddress() const
{
	return m_begin;
}

uint32 CBasicBlock::GetEndAddress() const
{
	return m_end;
}

bool CBasicBlock::IsCompiled() const
{
#ifndef AOT_USE_CACHE
	return !m_function.IsEmpty();
#else
	return (m_function != nullptr);
#endif
}

bool CBasicBlock::IsEmpty() const
{
	return (m_begin == MIPS_INVALID_PC) &&
	       (m_end == MIPS_INVALID_PC);
}

uint32 CBasicBlock::GetRecycleCount() const
{
	return m_recycleCount;
}

void CBasicBlock::SetRecycleCount(uint32 recycleCount)
{
	m_recycleCount = recycleCount;
}

bool CBasicBlock::HasLinkSlot(LINK_SLOT linkSlot) const
{
	return m_linkBlockTrampolineOffset[linkSlot] != INVALID_LINK_SLOT;
}

BlockOutLinkPointer CBasicBlock::GetOutLink(LINK_SLOT linkSlot) const
{
	assert(linkSlot < LINK_SLOT_MAX);
	return m_outLinks[linkSlot];
}

void CBasicBlock::SetOutLink(LINK_SLOT linkSlot, BlockOutLinkPointer link)
{
	assert(linkSlot < LINK_SLOT_MAX);
	m_outLinks[linkSlot] = link;
}

void CBasicBlock::LinkBlock(LINK_SLOT linkSlot, CBasicBlock* otherBlock)
{
#if !defined(AOT_ENABLED) && !defined(__EMSCRIPTEN__)
	assert(!IsEmpty());
	assert(!otherBlock->IsEmpty());
	assert(linkSlot < LINK_SLOT_MAX);
	assert(m_linkBlockTrampolineOffset[linkSlot] != INVALID_LINK_SLOT);
#ifdef _DEBUG
	assert(m_linkBlock[linkSlot] == nullptr);
	m_linkBlock[linkSlot] = otherBlock;
#endif
	auto patchValue = reinterpret_cast<uintptr_t>(otherBlock->m_function.GetCode());
	auto code = reinterpret_cast<uint8*>(m_function.GetCode());
	m_function.BeginModify();
	*reinterpret_cast<uintptr_t*>(code + m_linkBlockTrampolineOffset[linkSlot]) = patchValue;
	m_function.EndModify();
#endif //!AOT_ENABLED && !__EMSCRIPTEN__
}

void CBasicBlock::UnlinkBlock(LINK_SLOT linkSlot)
{
#if !defined(AOT_ENABLED) && !defined(__EMSCRIPTEN__)
	assert(!IsEmpty());
	assert(linkSlot < LINK_SLOT_MAX);
	assert(m_linkBlockTrampolineOffset[linkSlot] != INVALID_LINK_SLOT);
#ifdef _DEBUG
	assert(m_linkBlock[linkSlot] != nullptr);
	m_linkBlock[linkSlot] = nullptr;
#endif
	auto patchValue = (linkSlot == LINK_SLOT_NEXT) ? reinterpret_cast<uintptr_t>(&NextBlockTrampoline) : reinterpret_cast<uintptr_t>(&BranchBlockTrampoline);
	auto code = reinterpret_cast<uint8*>(m_function.GetCode());
	m_function.BeginModify();
	*reinterpret_cast<uintptr_t*>(code + m_linkBlockTrampolineOffset[linkSlot]) = patchValue;
	m_function.EndModify();
#endif //!AOT_ENABLED && !__EMSCRIPTEN__
}

void CBasicBlock::HandleExternalFunctionReference(uintptr_t symbol, uint32 offset, Jitter::CCodeGen::SYMBOL_REF_TYPE refType)
{
	if(symbol == reinterpret_cast<uintptr_t>(&NextBlockTrampoline))
	{
		assert(refType == Jitter::CCodeGen::SYMBOL_REF_TYPE::NATIVE_POINTER);
		assert(m_linkBlockTrampolineOffset[LINK_SLOT_NEXT] == INVALID_LINK_SLOT);
		m_linkBlockTrampolineOffset[LINK_SLOT_NEXT] = offset;
	}
	else if(symbol == reinterpret_cast<uintptr_t>(&BranchBlockTrampoline))
	{
		assert(refType == Jitter::CCodeGen::SYMBOL_REF_TYPE::NATIVE_POINTER);
		assert(m_linkBlockTrampolineOffset[LINK_SLOT_BRANCH] == INVALID_LINK_SLOT);
		m_linkBlockTrampolineOffset[LINK_SLOT_BRANCH] = offset;
	}
}

void CBasicBlock::CopyFunctionFrom(const std::shared_ptr<CBasicBlock>& other)
{
#ifndef AOT_USE_CACHE
	m_function = other->m_function.CreateInstance();
	std::copy(std::begin(other->m_linkBlockTrampolineOffset), std::end(other->m_linkBlockTrampolineOffset), m_linkBlockTrampolineOffset);
#ifdef _DEBUG
	std::copy(std::begin(other->m_linkBlock), std::end(other->m_linkBlock), m_linkBlock);
#endif
	if(
	    HasLinkSlot(LINK_SLOT_NEXT)
#ifdef _DEBUG
	    && m_linkBlock[LINK_SLOT_NEXT]
#endif
	)
	{
		UnlinkBlock(LINK_SLOT_NEXT);
	}
	if(
	    HasLinkSlot(LINK_SLOT_BRANCH)
#ifdef _DEBUG
	    && m_linkBlock[LINK_SLOT_BRANCH]
#endif
	)
	{
		UnlinkBlock(LINK_SLOT_BRANCH);
	}
#else
	m_function = basicBlock->m_function;
#endif
}

#ifdef DEBUGGER_INCLUDED

bool CBasicBlock::HasBreakpoint() const
{
	return m_context.HasBreakpointInRange(GetBeginAddress(), GetEndAddress());
}

uint32 CBasicBlock::BreakpointFilter(CMIPS* context)
{
	return context->m_executor->FilterBreakpoint();
}

void CBasicBlock::BreakpointHandler(CMIPS* context)
{
	assert(context->m_State.nHasException == MIPS_EXCEPTION_NONE);
	context->m_State.nHasException = MIPS_EXCEPTION_BREAKPOINT;
}

#endif

void EmptyBlockHandler(CMIPS* context)
{
	context->m_emptyBlockHandler(context);
}

static volatile uint32 g_blockTrampolineSink = 0;

void NextBlockTrampoline(CMIPS* context)
{
	g_blockTrampolineSink = 1;
}

void BranchBlockTrampoline(CMIPS* context)
{
	g_blockTrampolineSink = 2;
}
