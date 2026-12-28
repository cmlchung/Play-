#pragma once

#include "nuanceur/Builder.h"
#include "../GsPixelFormats.h"

namespace GSH_Vulkan
{
	class CMemoryUtils
	{
	public:
		static constexpr int32 Log2Pow2(uint32 v)
		{
			int32 s = 0;
			while(v > 1)
			{
				v >>= 1;
				s++;
			}
			return s;
		}

		template <typename StorageFormat>
		static Nuanceur::CIntRvalue GetPixelAddress(Nuanceur::CShaderBuilder& b, Nuanceur::CImageUint2DValue swizzleTable,
		                                            Nuanceur::CIntValue bufAddress, Nuanceur::CIntValue bufWidth, Nuanceur::CInt2Value position)
		{
			constexpr int32 pageWidthShift = Log2Pow2(StorageFormat::PAGEWIDTH);
			constexpr int32 pageHeightShift = Log2Pow2(StorageFormat::PAGEHEIGHT);
			constexpr int32 pageSizeShift = Log2Pow2(CGsPixelFormats::PAGESIZE);
			auto pageWidthShiftInt = NewInt(b, pageWidthShift);
			auto pageHeightShiftInt = NewInt(b, pageHeightShift);
			auto pageNum = (position->x() >> pageWidthShiftInt) + (((position->y() >> pageHeightShiftInt) * bufWidth) >> pageWidthShiftInt);
			auto pagePos = NewInt2(position->x() & NewInt(b, StorageFormat::PAGEWIDTH - 1),
			                       position->y() & NewInt(b, StorageFormat::PAGEHEIGHT - 1));
			auto pageOffset = ToInt(Load(swizzleTable, pagePos)->x());
			return bufAddress + (pageNum << NewInt(b, pageSizeShift)) + pageOffset;
		}

		static Nuanceur::CIntRvalue GetPixelAddress_PSMT4(Nuanceur::CShaderBuilder&, Nuanceur::CImageUint2DValue, Nuanceur::CIntValue, Nuanceur::CIntValue, Nuanceur::CInt2Value);

		static Nuanceur::CIntRvalue ScaleByteAddress(Nuanceur::CShaderBuilder&, Nuanceur::CIntValue, Nuanceur::CIntValue, uint32);
		static Nuanceur::CIntRvalue ScaleNibAddress(Nuanceur::CShaderBuilder&, Nuanceur::CIntValue, Nuanceur::CIntValue, uint32);
		static void SplitScaledPos(Nuanceur::CShaderBuilder&, Nuanceur::CInt2Value, uint32, uint32, Nuanceur::CInt2Lvalue&, Nuanceur::CIntLvalue&);

		static Nuanceur::CUintRvalue Memory_Read32(Nuanceur::CShaderBuilder&, Nuanceur::CArrayUintValue, Nuanceur::CIntValue);
		static Nuanceur::CUintRvalue Memory_Read24(Nuanceur::CShaderBuilder&, Nuanceur::CArrayUintValue, Nuanceur::CIntValue);
		static Nuanceur::CUintRvalue Memory_Read16(Nuanceur::CShaderBuilder&, Nuanceur::CArrayUintValue, Nuanceur::CIntValue);
		static Nuanceur::CUintRvalue Memory_Read8(Nuanceur::CShaderBuilder&, Nuanceur::CArrayUintValue, Nuanceur::CIntValue);
		static Nuanceur::CUintRvalue Memory_Read4(Nuanceur::CShaderBuilder&, Nuanceur::CArrayUintValue, Nuanceur::CIntValue);

		static void Memory_Write32(Nuanceur::CShaderBuilder&, Nuanceur::CArrayUintValue, Nuanceur::CIntValue, Nuanceur::CUintValue);
		static void Memory_Write24(Nuanceur::CShaderBuilder&, Nuanceur::CArrayUintValue, Nuanceur::CIntValue, Nuanceur::CUintValue);
		static void Memory_Write24(Nuanceur::CShaderBuilder&, Nuanceur::CArrayUcharValue, Nuanceur::CArrayUshortValue, Nuanceur::CIntValue, Nuanceur::CUintValue);
		static void Memory_Write16(Nuanceur::CShaderBuilder&, Nuanceur::CArrayUintValue, Nuanceur::CIntValue, Nuanceur::CUintValue);
		static void Memory_Write16(Nuanceur::CShaderBuilder&, Nuanceur::CArrayUshortValue, Nuanceur::CIntValue, Nuanceur::CUintValue);
		static void Memory_Write8(Nuanceur::CShaderBuilder&, Nuanceur::CArrayUintValue, Nuanceur::CIntValue, Nuanceur::CUintValue);
		static void Memory_Write8(Nuanceur::CShaderBuilder&, Nuanceur::CArrayUcharValue, Nuanceur::CIntValue, Nuanceur::CUintValue);
		static void Memory_Write4(Nuanceur::CShaderBuilder&, Nuanceur::CArrayUintValue, Nuanceur::CIntValue, Nuanceur::CUintValue);

		static Nuanceur::CFloat4Rvalue PSM32ToVec4(Nuanceur::CShaderBuilder&, Nuanceur::CUintValue);
		static Nuanceur::CFloat4Rvalue PSM16ToVec4(Nuanceur::CShaderBuilder&, Nuanceur::CUintValue);

		static Nuanceur::CUintRvalue Vec4ToPSM32(Nuanceur::CShaderBuilder&, Nuanceur::CFloat4Value);
		static Nuanceur::CUintRvalue Vec4ToPSM16(Nuanceur::CShaderBuilder&, Nuanceur::CFloat4Value);

		static Nuanceur::CInt4Rvalue PSM32ToIVec4(Nuanceur::CShaderBuilder&, Nuanceur::CUintValue);
		static Nuanceur::CInt4Rvalue PSM16ToIVec4(Nuanceur::CShaderBuilder&, Nuanceur::CUintValue);

		static Nuanceur::CUintRvalue IVec4ToPSM32(Nuanceur::CShaderBuilder&, Nuanceur::CInt4Value);
		static Nuanceur::CUintRvalue IVec4ToPSM16(Nuanceur::CShaderBuilder&, Nuanceur::CInt4Value);
	};
}
