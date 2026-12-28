#include "GSH_VulkanMemoryUtils.h"
#include "../GSHandler.h"

using namespace GSH_Vulkan;

static uint32 GetPow2Shift(uint32 v)
{
	switch(v)
	{
	case 2:
		return 1;
	case 4:
		return 2;
	case 8:
		return 3;
	case 16:
		return 4;
	case 64:
		return 6;
	default:
		return 0;
	}
}

Nuanceur::CIntRvalue CMemoryUtils::ScaleByteAddress(Nuanceur::CShaderBuilder& b, Nuanceur::CIntValue addr1x,
                                                    Nuanceur::CIntValue plane, uint32 planeCount)
{
	using namespace Nuanceur;
	if(planeCount <= 1)
	{
		return addr1x & NewInt(b, CGSHandler::RAMSIZE - 1);
	}
	auto masked = addr1x & NewInt(b, CGSHandler::RAMSIZE - 1);
	auto word1x = masked >> NewInt(b, 2);
	auto byteLane = masked & NewInt(b, 3);
	const uint32 shift = GetPow2Shift(planeCount);
	if(shift != 0)
	{
		auto interleavedWord = (word1x << NewInt(b, static_cast<int32>(shift))) | plane;
		return (interleavedWord << NewInt(b, 2)) | byteLane;
	}
	else
	{
		auto interleavedWord = (word1x * NewInt(b, static_cast<int32>(planeCount))) + plane;
		return (interleavedWord << NewInt(b, 2)) | byteLane;
	}
}

Nuanceur::CIntRvalue CMemoryUtils::ScaleNibAddress(Nuanceur::CShaderBuilder& b, Nuanceur::CIntValue nibAddr1x,
                                                   Nuanceur::CIntValue plane, uint32 planeCount)
{
	using namespace Nuanceur;
	if(planeCount <= 1)
	{
		return nibAddr1x & NewInt(b, (CGSHandler::RAMSIZE * 2) - 1);
	}
	auto masked = nibAddr1x & NewInt(b, (CGSHandler::RAMSIZE * 2) - 1);
	auto word1x = masked >> NewInt(b, 3);
	auto nibLane = masked & NewInt(b, 7);
	const uint32 shift = GetPow2Shift(planeCount);
	if(shift != 0)
	{
		auto interleavedWord = (word1x << NewInt(b, static_cast<int32>(shift))) | plane;
		return (interleavedWord << NewInt(b, 3)) | nibLane;
	}
	else
	{
		auto interleavedWord = (word1x * NewInt(b, static_cast<int32>(planeCount))) + plane;
		return (interleavedWord << NewInt(b, 3)) | nibLane;
	}
}

void CMemoryUtils::SplitScaledPos(Nuanceur::CShaderBuilder& b, Nuanceur::CInt2Value hrPos, uint32 scaleNum, uint32 scaleDen,
                                  Nuanceur::CInt2Lvalue& outPs2Pos, Nuanceur::CIntLvalue& outPlane)
{
	using namespace Nuanceur;
	if(scaleNum == 1 && scaleDen == 1)
	{
		outPs2Pos = hrPos->xy();
		outPlane = NewInt(b, 0);
	}
	else if(scaleNum == 5 && scaleDen == 4)
	{
		// 1.25x: 5x5 high-res tile maps injectively onto 4x4 PS2 pixels across 4 planes.
		// Exact division by 5 for 0 <= x <= 16383: q = (x * 13108) >> 16, r = x - q * 5.
		auto mul5 = NewInt(b, 13108);
		auto shift16 = NewInt(b, 16);
		auto five = NewInt(b, 5);
		auto one = NewInt(b, 1);
		auto two = NewInt(b, 2);
		auto three = NewInt(b, 3);
		auto qX = (hrPos->x() * mul5) >> shift16;
		auto qY = (hrPos->y() * mul5) >> shift16;
		auto rX = hrPos->x() - (qX * five);
		auto rY = hrPos->y() - (qY * five);
		auto ps2X = (qX << two) + (rX - ((rX + three) >> two));
		auto ps2Y = (qY << two) + (rY - ((rY + three) >> two));
		auto subX = (rX & one) & (one - (rX >> one));
		auto subY = (rY & one) & (one - (rY >> one));
		outPs2Pos = NewInt2(ps2X, ps2Y);
		outPlane = (subY << one) | subX;
	}
	else if(scaleNum == 3 && scaleDen == 2)
	{
		// 1.5x: 3x3 high-res tile maps injectively onto 2x2 PS2 pixels across 4 planes.
		// Exact division by 3 for 0 <= x <= 32767: q = (x * 21846) >> 16, r = x - q * 3.
		auto mul3 = NewInt(b, 21846);
		auto shift16 = NewInt(b, 16);
		auto three = NewInt(b, 3);
		auto one = NewInt(b, 1);
		auto qX = (hrPos->x() * mul3) >> shift16;
		auto qY = (hrPos->y() * mul3) >> shift16;
		auto rX = hrPos->x() - (qX * three);
		auto rY = hrPos->y() - (qY * three);
		auto ps2X = (qX << one) + (rX >> one);
		auto ps2Y = (qY << one) + (rY >> one);
		auto subX = rX & one;
		auto subY = rY & one;
		outPs2Pos = NewInt2(ps2X, ps2Y);
		outPlane = (subY << one) | subX;
	}
	else if(scaleNum == 3 && scaleDen == 1)
	{
		// 3x: exact division by 3 for 0 <= x <= 32767
		auto mul3 = NewInt(b, 21846);
		auto shift16 = NewInt(b, 16);
		auto three = NewInt(b, 3);
		auto ps2X = (hrPos->x() * mul3) >> shift16;
		auto ps2Y = (hrPos->y() * mul3) >> shift16;
		auto subX = hrPos->x() - (ps2X * three);
		auto subY = hrPos->y() - (ps2Y * three);
		outPs2Pos = NewInt2(ps2X, ps2Y);
		outPlane = (subY * three) + subX;
	}
	else
	{
		const uint32 shift = GetPow2Shift(scaleNum);
		if(shift != 0)
		{
			auto shiftInt = NewInt(b, static_cast<int32>(shift));
			auto maskInt = NewInt(b, static_cast<int32>(scaleNum - 1));
			auto ps2X = hrPos->x() >> shiftInt;
			auto ps2Y = hrPos->y() >> shiftInt;
			auto subX = hrPos->x() & maskInt;
			auto subY = hrPos->y() & maskInt;
			outPs2Pos = NewInt2(ps2X, ps2Y);
			outPlane = (subY << shiftInt) | subX;
		}
		else
		{
			auto scaleInt = NewInt(b, static_cast<int32>(scaleNum));
			auto ps2X = hrPos->x() / scaleInt;
			auto ps2Y = hrPos->y() / scaleInt;
			auto subX = hrPos->x() % scaleInt;
			auto subY = hrPos->y() % scaleInt;
			outPs2Pos = NewInt2(ps2X, ps2Y);
			outPlane = (subY * scaleInt) + subX;
		}
	}
}

Nuanceur::CIntRvalue CMemoryUtils::GetPixelAddress_PSMT4(Nuanceur::CShaderBuilder& b, Nuanceur::CImageUint2DValue swizzleTable,
                                                         Nuanceur::CIntValue bufAddress, Nuanceur::CIntValue bufWidth, Nuanceur::CInt2Value position)
{
	constexpr int32 pageWidthShift = Log2Pow2(CGsPixelFormats::STORAGEPSMT4::PAGEWIDTH);
	constexpr int32 pageHeightShift = Log2Pow2(CGsPixelFormats::STORAGEPSMT4::PAGEHEIGHT);
	constexpr int32 pageSizeShift = Log2Pow2(CGsPixelFormats::PAGESIZE);
	auto pageWidthShiftInt = NewInt(b, pageWidthShift);
	auto pageHeightShiftInt = NewInt(b, pageHeightShift);
	auto pageNum = (position->x() >> pageWidthShiftInt) + (((position->y() >> pageHeightShiftInt) * bufWidth) >> pageWidthShiftInt);
	auto pagePos = NewInt2(position->x() & NewInt(b, CGsPixelFormats::STORAGEPSMT4::PAGEWIDTH - 1),
	                       position->y() & NewInt(b, CGsPixelFormats::STORAGEPSMT4::PAGEHEIGHT - 1));
	auto pageOffset = ToInt(Load(swizzleTable, pagePos)->x());
	return ((bufAddress + (pageNum << NewInt(b, pageSizeShift))) << NewInt(b, 1)) + pageOffset;
}

Nuanceur::CUintRvalue CMemoryUtils::Memory_Read32(Nuanceur::CShaderBuilder& b, Nuanceur::CArrayUintValue memoryBuffer, Nuanceur::CIntValue address)
{
	auto wordAddress = address >> NewInt(b, 2);
	return Load(memoryBuffer, wordAddress);
}

Nuanceur::CUintRvalue CMemoryUtils::Memory_Read24(Nuanceur::CShaderBuilder& b, Nuanceur::CArrayUintValue memoryBuffer, Nuanceur::CIntValue address)
{
	auto wordAddress = address >> NewInt(b, 2);
	return Load(memoryBuffer, wordAddress) & NewUint(b, 0xFFFFFF);
}

Nuanceur::CUintRvalue CMemoryUtils::Memory_Read16(Nuanceur::CShaderBuilder& b, Nuanceur::CArrayUintValue memoryBuffer, Nuanceur::CIntValue address)
{
	auto wordAddress = address >> NewInt(b, 2);
	auto shiftAmount = (ToUint(address) & NewUint(b, 2)) << NewUint(b, 3);
	auto pixel = Load(memoryBuffer, wordAddress);
	return (pixel >> shiftAmount) & NewUint(b, 0xFFFF);
}

Nuanceur::CUintRvalue CMemoryUtils::Memory_Read8(Nuanceur::CShaderBuilder& b, Nuanceur::CArrayUintValue memoryBuffer, Nuanceur::CIntValue address)
{
	auto wordAddress = address >> NewInt(b, 2);
	auto shiftAmount = (ToUint(address) & NewUint(b, 3)) << NewUint(b, 3);
	auto pixel = Load(memoryBuffer, wordAddress);
	return (pixel >> shiftAmount) & NewUint(b, 0xFF);
}

Nuanceur::CUintRvalue CMemoryUtils::Memory_Read4(Nuanceur::CShaderBuilder& b, Nuanceur::CArrayUintValue memoryBuffer, Nuanceur::CIntValue nibAddress)
{
	auto wordAddress = nibAddress >> NewInt(b, 3);
	auto shiftAmount = (ToUint(nibAddress) & NewUint(b, 7)) << NewUint(b, 2);
	auto pixel = Load(memoryBuffer, wordAddress);
	return (pixel >> shiftAmount) & NewUint(b, 0xF);
}

void CMemoryUtils::Memory_Write32(Nuanceur::CShaderBuilder& b, Nuanceur::CArrayUintValue memoryBuffer, Nuanceur::CIntValue address, Nuanceur::CUintValue value)
{
	auto wordAddress = address >> NewInt(b, 2);
	Store(memoryBuffer, wordAddress, value);
}

void CMemoryUtils::Memory_Write24(Nuanceur::CShaderBuilder& b, Nuanceur::CArrayUintValue memoryBuffer, Nuanceur::CIntValue address, Nuanceur::CUintValue value)
{
	auto wordAddress = address >> NewInt(b, 2);
	auto mask = NewUint(b, 0xFF000000);
	AtomicAnd(memoryBuffer, wordAddress, mask);
	AtomicOr(memoryBuffer, wordAddress, value);
}

void CMemoryUtils::Memory_Write24(Nuanceur::CShaderBuilder& b, Nuanceur::CArrayUcharValue memoryBuffer8, Nuanceur::CArrayUshortValue memoryBuffer16, Nuanceur::CIntValue address, Nuanceur::CUintValue value)
{
	Store(memoryBuffer16, address >> NewInt(b, 1), ToUshort(value));
	Store(memoryBuffer8, address + NewInt(b, 2), ToUchar(value >> NewUint(b, 16)));
}

void CMemoryUtils::Memory_Write16(Nuanceur::CShaderBuilder& b, Nuanceur::CArrayUintValue memoryBuffer, Nuanceur::CIntValue address, Nuanceur::CUintValue value)
{
	auto wordAddress = address >> NewInt(b, 2);
	auto shiftAmount = (ToUint(address) & NewUint(b, 2)) << NewUint(b, 3);
	auto mask = NewUint(b, 0xFFFFFFFF) ^ (NewUint(b, 0xFFFF) << shiftAmount);
	auto valueWord = value << shiftAmount;
	AtomicAnd(memoryBuffer, wordAddress, mask);
	AtomicOr(memoryBuffer, wordAddress, valueWord);
}

void CMemoryUtils::Memory_Write16(Nuanceur::CShaderBuilder& b, Nuanceur::CArrayUshortValue memoryBuffer, Nuanceur::CIntValue address, Nuanceur::CUintValue value)
{
	Store(memoryBuffer, address >> NewInt(b, 1), ToUshort(value));
}

void CMemoryUtils::Memory_Write8(Nuanceur::CShaderBuilder& b, Nuanceur::CArrayUintValue memoryBuffer, Nuanceur::CIntValue address, Nuanceur::CUintValue value)
{
	auto wordAddress = address >> NewInt(b, 2);
	auto shiftAmount = (ToUint(address) & NewUint(b, 3)) << NewUint(b, 3);
	auto mask = NewUint(b, 0xFFFFFFFF) ^ (NewUint(b, 0xFF) << shiftAmount);
	auto valueWord = value << shiftAmount;
	AtomicAnd(memoryBuffer, wordAddress, mask);
	AtomicOr(memoryBuffer, wordAddress, valueWord);
}

void CMemoryUtils::Memory_Write8(Nuanceur::CShaderBuilder& b, Nuanceur::CArrayUcharValue memoryBuffer, Nuanceur::CIntValue address, Nuanceur::CUintValue value)
{
	Store(memoryBuffer, address, ToUchar(value));
}

void CMemoryUtils::Memory_Write4(Nuanceur::CShaderBuilder& b, Nuanceur::CArrayUintValue memoryBuffer, Nuanceur::CIntValue nibAddress, Nuanceur::CUintValue value)
{
	auto wordAddress = nibAddress >> NewInt(b, 3);
	auto shiftAmount = (ToUint(nibAddress) & NewUint(b, 7)) << NewUint(b, 2);
	auto mask = NewUint(b, 0xFFFFFFFF) ^ (NewUint(b, 0xF) << shiftAmount);
	auto valueWord = value << shiftAmount;
	AtomicAnd(memoryBuffer, wordAddress, mask);
	AtomicOr(memoryBuffer, wordAddress, valueWord);
}

Nuanceur::CFloat4Rvalue CMemoryUtils::PSM32ToVec4(Nuanceur::CShaderBuilder& b, Nuanceur::CUintValue inputColor)
{
	auto colorR = (inputColor >> NewUint(b, 0)) & NewUint(b, 0xFF);
	auto colorG = (inputColor >> NewUint(b, 8)) & NewUint(b, 0xFF);
	auto colorB = (inputColor >> NewUint(b, 16)) & NewUint(b, 0xFF);
	auto colorA = (inputColor >> NewUint(b, 24)) & NewUint(b, 0xFF);

	auto inv255 = NewFloat(b, 1.0f / 255.f);
	auto colorFloatR = ToFloat(colorR) * inv255;
	auto colorFloatG = ToFloat(colorG) * inv255;
	auto colorFloatB = ToFloat(colorB) * inv255;
	auto colorFloatA = ToFloat(colorA) * inv255;

	return NewFloat4(colorFloatR, colorFloatG, colorFloatB, colorFloatA);
}

Nuanceur::CFloat4Rvalue CMemoryUtils::PSM16ToVec4(Nuanceur::CShaderBuilder& b, Nuanceur::CUintValue inputColor)
{
	auto colorR = (inputColor >> NewUint(b, 0)) & NewUint(b, 0x1F);
	auto colorG = (inputColor >> NewUint(b, 5)) & NewUint(b, 0x1F);
	auto colorB = (inputColor >> NewUint(b, 10)) & NewUint(b, 0x1F);
	auto colorA = (inputColor >> NewUint(b, 15)) & NewUint(b, 0x1);

	auto inv31 = NewFloat(b, 1.0f / 31.f);
	auto colorFloatR = ToFloat(colorR) * inv31;
	auto colorFloatG = ToFloat(colorG) * inv31;
	auto colorFloatB = ToFloat(colorB) * inv31;
	auto colorFloatA = ToFloat(colorA);

	return NewFloat4(colorFloatR, colorFloatG, colorFloatB, colorFloatA);
}

Nuanceur::CUintRvalue CMemoryUtils::Vec4ToPSM32(Nuanceur::CShaderBuilder& b, Nuanceur::CFloat4Value inputColor)
{
	auto colorR = ToUint(inputColor->x() * NewFloat(b, 255.f)) << NewUint(b, 0);
	auto colorG = ToUint(inputColor->y() * NewFloat(b, 255.f)) << NewUint(b, 8);
	auto colorB = ToUint(inputColor->z() * NewFloat(b, 255.f)) << NewUint(b, 16);
	auto colorA = ToUint(inputColor->w() * NewFloat(b, 255.f)) << NewUint(b, 24);
	return colorR | colorG | colorB | colorA;
}

Nuanceur::CUintRvalue CMemoryUtils::Vec4ToPSM16(Nuanceur::CShaderBuilder& b, Nuanceur::CFloat4Value inputColor)
{
	auto colorR = ToUint(inputColor->x() * NewFloat(b, 31.f)) << NewUint(b, 0);
	auto colorG = ToUint(inputColor->y() * NewFloat(b, 31.f)) << NewUint(b, 5);
	auto colorB = ToUint(inputColor->z() * NewFloat(b, 31.f)) << NewUint(b, 10);
	auto colorA = ToUint(inputColor->w() * NewFloat(b, 255.f)) >> NewUint(b, 7) << NewUint(b, 15);
	return colorR | colorG | colorB | colorA;
}

Nuanceur::CInt4Rvalue CMemoryUtils::PSM32ToIVec4(Nuanceur::CShaderBuilder& b, Nuanceur::CUintValue inputColor)
{
	auto colorR = (inputColor >> NewUint(b, 0)) & NewUint(b, 0xFF);
	auto colorG = (inputColor >> NewUint(b, 8)) & NewUint(b, 0xFF);
	auto colorB = (inputColor >> NewUint(b, 16)) & NewUint(b, 0xFF);
	auto colorA = (inputColor >> NewUint(b, 24)) & NewUint(b, 0xFF);

	auto colorFloatR = ToInt(colorR);
	auto colorFloatG = ToInt(colorG);
	auto colorFloatB = ToInt(colorB);
	auto colorFloatA = ToInt(colorA);

	return NewInt4(colorFloatR, colorFloatG, colorFloatB, colorFloatA);
}

Nuanceur::CInt4Rvalue CMemoryUtils::PSM16ToIVec4(Nuanceur::CShaderBuilder& b, Nuanceur::CUintValue inputColor)
{
	auto colorR = (inputColor >> NewUint(b, 0)) & NewUint(b, 0x1F);
	auto colorG = (inputColor >> NewUint(b, 5)) & NewUint(b, 0x1F);
	auto colorB = (inputColor >> NewUint(b, 10)) & NewUint(b, 0x1F);
	auto colorA = (inputColor >> NewUint(b, 15)) & NewUint(b, 0x1);

	auto colorFloatR = ToInt(colorR) * NewInt(b, 8);
	auto colorFloatG = ToInt(colorG) * NewInt(b, 8);
	auto colorFloatB = ToInt(colorB) * NewInt(b, 8);
	auto colorFloatA = ToInt(colorA) * NewInt(b, 128);

	return NewInt4(colorFloatR, colorFloatG, colorFloatB, colorFloatA);
}

Nuanceur::CUintRvalue CMemoryUtils::IVec4ToPSM32(Nuanceur::CShaderBuilder& b, Nuanceur::CInt4Value inputColor)
{
	auto colorR = ToUint(inputColor->x()) << NewUint(b, 0);
	auto colorG = ToUint(inputColor->y()) << NewUint(b, 8);
	auto colorB = ToUint(inputColor->z()) << NewUint(b, 16);
	auto colorA = ToUint(inputColor->w()) << NewUint(b, 24);
	return colorR | colorG | colorB | colorA;
}

Nuanceur::CUintRvalue CMemoryUtils::IVec4ToPSM16(Nuanceur::CShaderBuilder& b, Nuanceur::CInt4Value inputColor)
{
	auto colorR = ToUint(inputColor->x()) >> NewUint(b, 3) << NewUint(b, 0);
	auto colorG = ToUint(inputColor->y()) >> NewUint(b, 3) << NewUint(b, 5);
	auto colorB = ToUint(inputColor->z()) >> NewUint(b, 3) << NewUint(b, 10);
	auto colorA = ToUint(inputColor->w()) >> NewUint(b, 7) << NewUint(b, 15);
	return colorR | colorG | colorB | colorA;
}
