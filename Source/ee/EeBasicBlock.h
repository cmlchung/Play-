#pragma once

#include "BasicBlock.h"

class CEeBasicBlock : public CBasicBlock
{
public:
	using CBasicBlock::CBasicBlock;

	void SetFpRoundingMode(Jitter::CJitter::ROUNDINGMODE);
	void SetIsIdleLoopBlock();

protected:
	void CompileProlog(CMipsJitter*) override;
	void CompileEpilog(CMipsJitter*, bool) override;
	uint64 GetCacheExtraFlags() const override
	{
		return CBasicBlock::GetCacheExtraFlags() |
		       (static_cast<uint64>(static_cast<uint32>(m_fpRoundingMode) & 0x7u) << 35) |
		       (m_isIdleLoopBlock ? (1ULL << 38) : 0ULL);
	}

private:
	bool IsCodeIdleLoopBlock() const;

	static constexpr auto DEFAULT_FP_ROUNDING_MODE = Jitter::CJitter::ROUND_TRUNCATE;
	Jitter::CJitter::ROUNDINGMODE m_fpRoundingMode = DEFAULT_FP_ROUNDING_MODE;

	bool m_isIdleLoopBlock = false;
};
