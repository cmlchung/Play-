#include "VuExecutor.h"
#include "VuBasicBlock.h"
#include "VUShared.h"
#include "../Ps2Const.h"
#include "xxhash.h"

// clang-format off
const CVuExecutor::BLOCK_COMPILE_HINTS CVuExecutor::g_blockCompileHints[] =
{
	// Tri-Ace VU0 decompression code
	{ std::make_pair(uint128{0x3aa43f7c, 0xe932516c, 0x6786472d, 0xf5333e12}, 0x58U), VUShared::COMPILEHINT_USE_ACCURATE_ADDI },
};
// clang-format on

CVuExecutor::CVuExecutor(CMIPS& context, uint32 maxAddress)
    : CGenericMipsExecutor(context, maxAddress, BLOCK_CATEGORY_PS2_VU)
{
}

void CVuExecutor::SetBlockNoClamping(BlockNoClampingSet blockNoClamping)
{
	m_blockNoClamping = std::move(blockNoClamping);
}

void CVuExecutor::Reset()
{
	m_cachedBlocks.clear();
	m_blockNoClamping.clear();
	m_programFlagsDirty = true;
	m_programCompileHints = 0;
	CGenericMipsExecutor::Reset();
}

void CVuExecutor::ClearActiveBlocksInRange(uint32 start, uint32 end, bool executing)
{
	m_programFlagsDirty = true;
	CGenericMipsExecutor::ClearActiveBlocksInRange(start, end, executing);
}

void CVuExecutor::UpdateProgramCompileHints()
{
	if(!m_programFlagsDirty) return;
	m_programFlagsDirty = false;

	// Only apply microprogram-wide flag liveness analysis on VU1.
	// On VU0, EE can read MAC/Status flags directly via CFC2.
	if(m_maxAddress != PS2::MICROMEM1SIZE)
	{
		m_programCompileHints = 0;
		return;
	}

	auto map = m_context.m_pMemoryMap->GetInstructionMap(0);
	if(!map || !map->pPointer || (map->nEnd < (m_maxAddress - 1)))
	{
		m_programCompileHints = 0;
		return;
	}

	const auto* words = reinterpret_cast<const uint32*>(map->pPointer);
	bool readsSticky = false;
	bool readsMac = false;
	bool usesPipeTime = false;

	for(uint32 offset = 0; offset < m_maxAddress; offset += 8)
	{
		uint32 lo = words[offset / 4];
		uint32 hi = words[(offset / 4) + 1];

		uint32 hiOp = hi & 0x3Fu;
		if(hiOp == 0x3Fu)
		{
			if(((hi >> 6) & 0x1Fu) == 0x07u) // CLIP
			{
				usesPipeTime = true;
			}
		}
		else if(hiOp == 0x1Cu || hiOp == 0x20u || hiOp == 0x21u || hiOp == 0x24u || hiOp == 0x25u) // MULq, ADDq, MADDq, SUBq, MSUBq
		{
			usesPipeTime = true;
		}
		else if(hiOp == 0x3Cu)
		{
			uint32 vop = (hi >> 6) & 0x1Fu;
			if(vop == 0x07u || vop == 0x08u) // MULAq, ADDAq
			{
				usesPipeTime = true;
			}
		}
		else if(hiOp == 0x3Du)
		{
			uint32 vop = (hi >> 6) & 0x1Fu;
			if(vop == 0x08u || vop == 0x09u) // MADDAq, MSUBAq
			{
				usesPipeTime = true;
			}
		}

		if((hi & VUShared::VU_UPPEROP_BIT_I) == 0)
		{
			uint32 loOp = lo >> 25;
			if(loOp == 0x14u || loOp == 0x16u || loOp == 0x17u) // FSEQ, FSAND, FSOR
			{
				readsSticky = true;
				readsMac = true;
				usesPipeTime = true;
			}
			else if(loOp == 0x18u || loOp == 0x1Au || loOp == 0x1Bu) // FMEQ, FMAND, FMOR
			{
				readsMac = true;
				usesPipeTime = true;
			}
			else if(loOp == 0x10u || loOp == 0x12u || loOp == 0x13u || loOp == 0x1Cu) // FCEQ, FCAND, FCOR, FCGET
			{
				usesPipeTime = true;
			}
			else if(loOp == 0x40u) // LOWEROP
			{
				uint32 sub = lo & 0x3Fu;
				if(sub >= 0x3Cu) // VECTOR0..3
				{
					uint32 vop = (lo >> 6) & 0x1Fu;
					if(vop == 0x0Eu || vop == 0x19u || vop >= 0x1Cu) // DIV, SQRT, RSQRT, MFP, EFU ops
					{
						usesPipeTime = true;
					}
				}
			}
		}
	}

	uint32 newHints = 0;
	if(!readsSticky) newHints |= VUShared::COMPILEHINT_SKIP_STICKY_UPDATE;
	if(!readsMac) newHints |= VUShared::COMPILEHINT_SKIP_FMAC_UPDATE;
	if(!usesPipeTime) newHints |= VUShared::COMPILEHINT_SKIP_PIPE_TIME;

	// If newly uploaded microcode now requires flags/timings that previously
	// compiled blocks skipped, drop all active blocks so they recompile safely.
	if((m_programCompileHints & ~newHints) != 0)
	{
		CGenericMipsExecutor::ClearActiveBlocksInRange(0, m_maxAddress, false);
	}
	m_programCompileHints = newHints;
}

BasicBlockPtr CVuExecutor::BlockFactory(CMIPS& context, uint32 begin, uint32 end)
{
	UpdateProgramCompileHints();

	uint32 blockSize = ((end - begin) + 4) / 4;
	uint32 blockSizeByte = blockSize * 4;

	auto map = m_context.m_pMemoryMap->GetInstructionMap(begin);
	assert(m_context.m_pMemoryMap->GetInstructionMap(end) == map);
	uint32 localBegin = begin - map->nStart;
	auto blockMemory = reinterpret_cast<const uint32*>(reinterpret_cast<uint8*>(map->pPointer) + localBegin);

	auto xxHash = XXH3_128bits(blockMemory, blockSizeByte);
	uint128 hash;
	memcpy(&hash, &xxHash, sizeof(xxHash));
	static_assert(sizeof(hash) == sizeof(xxHash));
	auto blockKey = std::make_pair(hash, blockSizeByte);

	uint32 blockHints = m_programCompileHints;
	auto blockCompileHintsIterator = std::find_if(std::begin(g_blockCompileHints), std::end(g_blockCompileHints),
	                                              [&](const auto& item) { return item.blockKey == blockKey; });
	if(blockCompileHintsIterator != std::end(g_blockCompileHints))
	{
		blockHints |= blockCompileHintsIterator->hints;
	}
	if(auto blockNoClamping = m_blockNoClamping.find(blockKey);
	   blockNoClamping != std::end(m_blockNoClamping))
	{
		blockHints |= VUShared::COMPILEHINT_NO_CLAMPING;
	}

	//Don't use the cached blocks if we have a breakpoint in our block range.
	bool hasBreakpoint = m_context.HasBreakpointInRange(begin, end);
	if(!hasBreakpoint)
	{
		auto beginBlockIterator = m_cachedBlocks.lower_bound(blockKey);
		auto endBlockIterator = m_cachedBlocks.upper_bound(blockKey);
		BasicBlockPtr compatibleBlock;
		//Check if we have a block that has the same contents, hints, and range.
		for(auto blockIterator = beginBlockIterator; blockIterator != endBlockIterator; blockIterator++)
		{
			const auto& basicBlock(blockIterator->second);
			if(basicBlock->GetBlockCompileHints() != blockHints) continue;
			if(basicBlock->GetBeginAddress() == begin && basicBlock->GetEndAddress() == end)
			{
				return basicBlock;
			}
			if(!compatibleBlock)
			{
				compatibleBlock = basicBlock;
			}
		}
		//Check if we have a block that has the same contents and hints but not the same range. Reuse the code of that block if that's the case.
		if(compatibleBlock)
		{
			auto result = std::make_shared<CVuBasicBlock>(context, begin, end, m_blockCategory);
			result->AddBlockCompileHints(blockHints);
			result->CopyFunctionFrom(compatibleBlock);
			m_cachedBlocks.insert(std::make_pair(blockKey, result));
			return result;
		}
	}

	//Totally new block, build it from scratch
	auto result = std::make_shared<CVuBasicBlock>(context, begin, end, m_blockCategory);
	result->AddBlockCompileHints(blockHints);

	result->Compile();
	if(!hasBreakpoint)
	{
		m_cachedBlocks.insert(std::make_pair(blockKey, result));
	}
	return result;
}

void CVuExecutor::PartitionFunction(uint32 startAddress)
{
	uint32 endAddress = std::min<uint32>(startAddress + MAX_BLOCK_SIZE - 4, m_maxAddress - 4);
	uint32 branchAddress = MIPS_INVALID_PC;
	for(uint32 address = startAddress; address < endAddress; address += 8)
	{
		uint32 addrLo = address + 0;
		uint32 addrHi = address + 4;
		uint32 lowerOp = m_context.m_pMemoryMap->GetInstruction(addrLo);
		uint32 upperOp = m_context.m_pMemoryMap->GetInstruction(addrHi);
		auto branchType = m_context.m_pArch->IsInstructionBranch(&m_context, addrLo, lowerOp);
		if(upperOp & VUShared::VU_UPPEROP_BIT_E)
		{
			endAddress = address + 0xC;
			break;
		}
		else if((branchType == MIPS_BRANCH_NONE) && (upperOp & (VUShared::VU_UPPEROP_BIT_D | VUShared::VU_UPPEROP_BIT_T)))
		{
			endAddress = address + 0x04;
			break;
		}
		else if(branchType == MIPS_BRANCH_NORMAL)
		{
			branchAddress = m_context.m_pArch->GetInstructionEffectiveAddress(&m_context, addrLo, lowerOp);
			endAddress = address + 0xC;
			break;
		}
		else if(branchType == MIPS_BRANCH_NODELAY)
		{
			//Should never happen
			assert(false);
		}
	}
	assert((endAddress - startAddress) <= MAX_BLOCK_SIZE);
	CreateBlock(startAddress, endAddress);
	auto block = static_cast<CVuBasicBlock*>(FindBlockStartingAt(startAddress));
	if(block->IsLinkable())
	{
		SetupBlockLinks(startAddress, endAddress, branchAddress);
	}
}
