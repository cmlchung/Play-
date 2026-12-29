#include "GSH_VulkanTextureCache.h"
#include "GSH_VulkanDrawUtils.h"
#include "GSH_VulkanMemoryUtils.h"
#include "AppConfig.h"
#include "Log.h"
#include "MemStream.h"
#include "StdStreamUtils.h"
#include "bitmap/JPEG.h"
#include "bitmap/PNG.h"
#include "string_format.h"
#include "vulkan/StructDefs.h"
#include "vulkan/Utils.h"
#include "nuanceur/Builder.h"
#include "nuanceur/generators/SpirvShaderGenerator.h"
#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#define LOG_NAME ("gsh_vulkan_texcache")

using namespace GSH_Vulkan;

namespace
{
	enum DECODE_DESCRIPTORS
	{
		DECODE_DESC_MEMORY = 0,
		DECODE_DESC_CLUT = 1,
		DECODE_DESC_SWIZZLETABLE = 2,
		DECODE_DESC_DSTBUFFER = 3,
	};

	uint32 CalcMipLevels(uint32 width, uint32 height)
	{
		uint32 dim = std::max(width, height);
		uint32 levels = 1;
		while(dim > 1)
		{
			dim >>= 1;
			levels++;
		}
		return levels;
	}

	inline uint64 SplitMix64(uint64 x)
	{
		x += 0x9E3779B97F4A7C15ULL;
		x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9ULL;
		x = (x ^ (x >> 27)) * 0x94D049BB133111EBULL;
		return x ^ (x >> 31);
	}

	inline uint64 FinalizeGpuHash(const uint32* lanes, uint32 width, uint32 height)
	{
		uint64 h1 = 0xCBF29CE484222325ULL ^ (static_cast<uint64>(width) << 16) ^ static_cast<uint64>(height);
		uint64 h2 = 0x84222325CBF29CE4ULL ^ (static_cast<uint64>(height) << 16) ^ static_cast<uint64>(width);
		for(uint32 i = 0; i < CTextureCache::HASH_LANES; i += 2)
		{
			const uint64 w64 = static_cast<uint64>(lanes[i]) | (static_cast<uint64>(lanes[i + 1]) << 32);
			h1 = (h1 ^ w64) * 0x100000001B3ULL;
			h2 = (h2 ^ ((w64 << 17) | (w64 >> 47))) * 0x9E3779B185EBCA87ULL;
		}
		return SplitMix64(h1 ^ SplitMix64(h2));
	}

	uint64 ComputePixelHashCpu(const uint8* rgbaPs2, uint32 width, uint32 height)
	{
		const uint32 pixelCount = width * height;
		const uint32 pixelMask = pixelCount - 1u;
		const uint32 step = std::max<uint32>(1u, pixelCount >> 12);
		const uint32 stepMask = step - 1u;
		uint32 lanes[CTextureCache::HASH_LANES];
		for(uint32 tid = 0; tid < CTextureCache::HASH_LANES; tid++)
		{
			uint32 acc = 2166136261u ^ tid;
			for(uint32 k = 0; k < 16u; k++)
			{
				const uint32 sidx = k * CTextureCache::HASH_LANES + tid;
				const uint32 pidx = ((sidx * step) + ((sidx >> 4) & stepMask)) & pixelMask;
				uint32 px = 0;
				std::memcpy(&px, rgbaPs2 + static_cast<size_t>(pidx) * 4u, 4);
				acc = (acc ^ px) * 16777619u;
			}
			lanes[tid] = acc;
		}
		return FinalizeGpuHash(lanes, width, height);
	}

	inline uint64 FastHash64(const uint8* data, size_t len, uint64 seed)
	{
		uint64 h1 = seed ^ 0xA0761D6478BD642FULL;
		uint64 h2 = seed ^ 0xE7037ED1A0B428DBULL;
		size_t i = 0;
		while(i + 16 <= len)
		{
			uint64 w0, w1;
			std::memcpy(&w0, data + i, 8);
			std::memcpy(&w1, data + i + 8, 8);
			h1 = (h1 ^ w0) * 0x9E3779B185EBCA87ULL;
			h2 = (h2 ^ w1) * 0xC2B2AE3D27D4EB4FULL;
			h1 = (h1 << 27) | (h1 >> 37);
			h2 = (h2 << 31) | (h2 >> 33);
			i += 16;
		}
		while(i + 8 <= len)
		{
			uint64 w;
			std::memcpy(&w, data + i, 8);
			h1 = (h1 ^ w) * 0x9E3779B185EBCA87ULL;
			i += 8;
		}
		uint64 tail = 0;
		for(size_t b = 0; i < len; i++, b += 8)
		{
			tail |= static_cast<uint64>(data[i]) << b;
		}
		h1 ^= tail;
		return SplitMix64(h1 ^ SplitMix64(h2 ^ static_cast<uint64>(len)));
	}

	uint32 PngCrc32(const uint8* data, size_t len)
	{
		static uint32 table[256];
		static bool initialized = false;
		if(!initialized)
		{
			for(uint32 i = 0; i < 256; i++)
			{
				uint32 c = i;
				for(int k = 0; k < 8; k++)
				{
					c = (c & 1u) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
				}
				table[i] = c;
			}
			initialized = true;
		}
		uint32 c = 0xFFFFFFFFu;
		for(size_t i = 0; i < len; i++)
		{
			c = table[(c ^ data[i]) & 0xFFu] ^ (c >> 8);
		}
		return c ^ 0xFFFFFFFFu;
	}

	void WriteBe32(std::vector<uint8>& out, uint32 v)
	{
		out.push_back(static_cast<uint8>((v >> 24) & 0xFFu));
		out.push_back(static_cast<uint8>((v >> 16) & 0xFFu));
		out.push_back(static_cast<uint8>((v >> 8) & 0xFFu));
		out.push_back(static_cast<uint8>(v & 0xFFu));
	}

	void WritePngChunk(std::vector<uint8>& out, const char type[4], const uint8* data, uint32 len)
	{
		WriteBe32(out, len);
		const size_t typePos = out.size();
		out.insert(out.end(), type, type + 4);
		if(len > 0)
		{
			out.insert(out.end(), data, data + len);
		}
		const uint32 crc = PngCrc32(out.data() + typePos, 4 + len);
		WriteBe32(out, crc);
	}

	bool WriteRgbaPng(const fs::path& path, const uint8* rgba, uint32 width, uint32 height)
	{
		const size_t rowBytes = static_cast<size_t>(width) * 4;
		const size_t rawSize = static_cast<size_t>(height) * (1 + rowBytes);
		std::vector<uint8> raw;
		raw.reserve(rawSize);
		for(uint32 y = 0; y < height; y++)
		{
			raw.push_back(0); // filter type 0 (None)
			const uint8* row = rgba + (static_cast<size_t>(y) * rowBytes);
			raw.insert(raw.end(), row, row + rowBytes);
		}

		// Build zlib stream using uncompressed DEFLATE stored blocks (max 65535 bytes/block)
		std::vector<uint8> zbuf;
		zbuf.reserve(rawSize + (rawSize / 65535 + 2) * 5 + 8);
		zbuf.push_back(0x78);
		zbuf.push_back(0x01);

		uint32 s1 = 1;
		uint32 s2 = 0;
		for(uint8 b : raw)
		{
			s1 = (s1 + b) % 65521u;
			s2 = (s2 + s1) % 65521u;
		}

		size_t offset = 0;
		while(offset < raw.size())
		{
			const size_t chunk = std::min<size_t>(65535, raw.size() - offset);
			const bool isFinal = (offset + chunk) >= raw.size();
			zbuf.push_back(isFinal ? 0x01 : 0x00);
			const uint16 len16 = static_cast<uint16>(chunk);
			const uint16 nlen16 = static_cast<uint16>(~len16);
			zbuf.push_back(static_cast<uint8>(len16 & 0xFFu));
			zbuf.push_back(static_cast<uint8>((len16 >> 8) & 0xFFu));
			zbuf.push_back(static_cast<uint8>(nlen16 & 0xFFu));
			zbuf.push_back(static_cast<uint8>((nlen16 >> 8) & 0xFFu));
			zbuf.insert(zbuf.end(), raw.begin() + offset, raw.begin() + offset + chunk);
			offset += chunk;
		}
		WriteBe32(zbuf, (s2 << 16) | s1);

		std::vector<uint8> png;
		png.reserve(zbuf.size() + 64);
		static const uint8 kSig[8] = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
		png.insert(png.end(), kSig, kSig + 8);

		std::vector<uint8> ihdr;
		WriteBe32(ihdr, width);
		WriteBe32(ihdr, height);
		ihdr.push_back(8); // bit depth
		ihdr.push_back(6); // RGBA
		ihdr.push_back(0); // compression
		ihdr.push_back(0); // filter
		ihdr.push_back(0); // interlace
		WritePngChunk(png, "IHDR", ihdr.data(), static_cast<uint32>(ihdr.size()));
		WritePngChunk(png, "IDAT", zbuf.data(), static_cast<uint32>(zbuf.size()));
		WritePngChunk(png, "IEND", nullptr, 0);

		try
		{
			auto stream = Framework::CreateOutputStdStream(path.native());
			stream.Write(png.data(), png.size());
			return true;
		}
		catch(...)
		{
			return false;
		}
	}

	bool HasMaterialSuffix(const std::string& stem)
	{
		if(stem.size() < 20) return false;
		std::string tail = stem.substr(stem.size() - 4);
		std::transform(tail.begin(), tail.end(), tail.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
		return (tail == "_nrm") || (tail == "_mat") || (tail == "-nrm") || (tail == "-mat");
	}

	bool TryParseHexHashPrefix(const std::string& stem, uint64& outHash)
	{
		if(stem.size() < 16) return false;
		if((stem.size() > 16) && (stem[16] != '_') && (stem[16] != '-')) return false;
		uint64 val = 0;
		for(size_t i = 0; i < 16; i++)
		{
			const char c = stem[i];
			uint64 nib = 0;
			if(c >= '0' && c <= '9') nib = static_cast<uint64>(c - '0');
			else if(c >= 'a' && c <= 'f') nib = static_cast<uint64>(c - 'a' + 10);
			else if(c >= 'A' && c <= 'F') nib = static_cast<uint64>(c - 'A' + 10);
			else return false;
			val = (val << 4) | nib;
		}
		outHash = val;
		return true;
	}

	// Strip APP1..APP15 (EXIF/ICC/XMP) markers so Framework::CJPEG handles baseline JPEGs from any encoder
	bool LoadJpegStripped(const fs::path& path, Framework::CBitmap& outBmp)
	{
		std::vector<uint8> raw;
		try
		{
			auto stream = Framework::CreateInputStdStream(path.native());
			stream.Seek(0, Framework::STREAM_SEEK_END);
			const uint64 sz = stream.Tell();
			if(sz < 4 || sz > (64ULL * 1024 * 1024)) return false;
			stream.Seek(0, Framework::STREAM_SEEK_SET);
			raw.resize(static_cast<size_t>(sz));
			stream.Read(raw.data(), raw.size());
		}
		catch(...)
		{
			return false;
		}

		if(raw[0] != 0xFF || raw[1] != 0xD8) return false;

		std::vector<uint8> cleaned;
		cleaned.reserve(raw.size());
		cleaned.push_back(0xFF);
		cleaned.push_back(0xD8);

		size_t pos = 2;
		while(pos + 1 < raw.size())
		{
			if(raw[pos] != 0xFF)
			{
				cleaned.insert(cleaned.end(), raw.begin() + pos, raw.end());
				break;
			}
			while(pos < raw.size() && raw[pos] == 0xFF) pos++;
			if(pos >= raw.size()) break;
			const uint8 marker = raw[pos++];
			if(marker == 0xD9)
			{
				cleaned.push_back(0xFF);
				cleaned.push_back(0xD9);
				break;
			}
			if(marker == 0xDA)
			{
				// Start of Scan: copy marker + entropy-coded data through end of file verbatim
				cleaned.push_back(0xFF);
				cleaned.push_back(marker);
				cleaned.insert(cleaned.end(), raw.begin() + pos, raw.end());
				break;
			}
			if((marker >= 0xD0 && marker <= 0xD7) || marker == 0x01)
			{
				cleaned.push_back(0xFF);
				cleaned.push_back(marker);
				continue;
			}
			if(pos + 2 > raw.size()) break;
			const uint16 segLen = static_cast<uint16>((static_cast<uint16>(raw[pos]) << 8) | raw[pos + 1]);
			if(segLen < 2 || (pos + segLen) > raw.size()) break;
			const bool stripApp = (marker >= 0xE1 && marker <= 0xEF);
			if(!stripApp)
			{
				cleaned.push_back(0xFF);
				cleaned.push_back(marker);
				cleaned.insert(cleaned.end(), raw.begin() + pos, raw.begin() + pos + segLen);
			}
			pos += segLen;
		}

		try
		{
			Framework::CMemStream memStream;
			memStream.Write(cleaned.data(), cleaned.size());
			memStream.Seek(0, Framework::STREAM_SEEK_SET);
			outBmp = Framework::CJPEG::ReadBitmap(memStream);
			return !outBmp.IsEmpty();
		}
		catch(...)
		{
			return false;
		}
	}

#ifdef __ANDROID__
	static constexpr size_t MAX_PRELOAD_BYTES = 128ULL * 1024 * 1024;
#else
	static constexpr size_t MAX_PRELOAD_BYTES = 512ULL * 1024 * 1024;
#endif

	bool DecodeImageFileToRgba(const fs::path& path, bool convertPs2Alpha, uint32 maxDim, uint32& outW, uint32& outH, std::vector<uint8>& outRgba)
	{
		std::string ext = path.extension().string();
		std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
		const bool isJpg = (ext == ".jpg") || (ext == ".jpeg");

		Framework::CBitmap bmp;
		if(isJpg)
		{
			if(!LoadJpegStripped(path, bmp))
			{
				return false;
			}
		}
		else
		{
			try
			{
				auto stream = Framework::CreateInputStdStream(path.native());
				stream.Seek(0, Framework::STREAM_SEEK_END);
				const uint64 sz = stream.Tell();
				if(sz < 24 || sz > (64ULL * 1024 * 1024))
				{
					return false;
				}
				stream.Seek(0, Framework::STREAM_SEEK_SET);
				uint8 hdr[24] = {};
				if(stream.Read(hdr, sizeof(hdr)) != sizeof(hdr))
				{
					return false;
				}
				static const uint8 kPngSig[8] = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
				if(std::memcmp(hdr, kPngSig, sizeof(kPngSig)) != 0 ||
				   hdr[12] != 'I' || hdr[13] != 'H' || hdr[14] != 'D' || hdr[15] != 'R')
				{
					return false;
				}
				const uint32 ihdrW = (static_cast<uint32>(hdr[16]) << 24) | (static_cast<uint32>(hdr[17]) << 16) |
				                     (static_cast<uint32>(hdr[18]) << 8) | static_cast<uint32>(hdr[19]);
				const uint32 ihdrH = (static_cast<uint32>(hdr[20]) << 24) | (static_cast<uint32>(hdr[21]) << 16) |
				                     (static_cast<uint32>(hdr[22]) << 8) | static_cast<uint32>(hdr[23]);
				if((ihdrW < 8) || (ihdrH < 8) || (ihdrW > maxDim) || (ihdrH > maxDim))
				{
					return false;
				}
				stream.Seek(0, Framework::STREAM_SEEK_SET);
				bmp = Framework::CPNG::ReadBitmap(stream);
			}
			catch(...)
			{
				return false;
			}
		}

		const uint32 w = bmp.GetWidth();
		const uint32 h = bmp.GetHeight();
		const uint32 bpp = bmp.GetBitsPerPixel();
		if((w < 8) || (h < 8) || (w > maxDim) || (h > maxDim) || ((bpp != 24) && (bpp != 32)))
		{
			return false;
		}

		outW = w;
		outH = h;
		outRgba.resize(static_cast<size_t>(w) * h * 4);
		uint8* dst = outRgba.data();
		const uint8* srcPixels = bmp.GetPixels();
		const uint32 srcPitch = bmp.GetPitch();
		if(bpp == 32)
		{
			for(uint32 y = 0; y < h; y++)
			{
				const uint8* srcRow = srcPixels + (static_cast<size_t>(y) * srcPitch);
				uint8* dstRow = dst + (static_cast<size_t>(y) * w * 4);
				for(uint32 x = 0; x < w; x++)
				{
					dstRow[x * 4 + 0] = srcRow[x * 4 + 0];
					dstRow[x * 4 + 1] = srcRow[x * 4 + 1];
					dstRow[x * 4 + 2] = srcRow[x * 4 + 2];
					dstRow[x * 4 + 3] = convertPs2Alpha
					                        ? static_cast<uint8>((static_cast<uint32>(srcRow[x * 4 + 3]) + 1u) >> 1)
					                        : srcRow[x * 4 + 3];
				}
			}
		}
		else
		{
			const uint8 defaultAlpha = convertPs2Alpha ? 0x80 : 0xFF;
			for(uint32 y = 0; y < h; y++)
			{
				const uint8* srcRow = srcPixels + (static_cast<size_t>(y) * srcPitch);
				uint8* dstRow = dst + (static_cast<size_t>(y) * w * 4);
				for(uint32 x = 0; x < w; x++)
				{
					dstRow[x * 4 + 0] = srcRow[x * 3 + 0];
					dstRow[x * 4 + 1] = srcRow[x * 3 + 1];
					dstRow[x * 4 + 2] = srcRow[x * 3 + 2];
					dstRow[x * 4 + 3] = defaultAlpha;
				}
			}
		}
		return true;
	}
}

CTextureCache::CTextureCache(const ContextPtr& context, const FrameCommandBufferPtr& frameCommandBuffer, VRAM_PAGE_STATE* pageState)
    : m_context(context)
    , m_frameCommandBuffer(frameCommandBuffer)
    , m_pageState(pageState)
    , m_decodePipelines(context->device)
{
	assert(m_pageState != nullptr);
	CreateSamplers();
	CreateDrawDescriptorResources();
	CreateDecodeStagingBuffer();
	CreateHashResources();
	InitTextureReplacementAndDump();
}

CTextureCache::~CTextureCache()
{
	StopPreloadThread();

	for(auto& pair : m_entries)
	{
		DestroyGpuImage(pair.second.gpuImage);
		DestroyGpuImage(pair.second.matImage);
	}
	m_entries.clear();
	m_cacheVramBytes = 0;

	for(uint32 i = 0; i < CFrameCommandBuffer::MAX_FRAMES; i++)
	{
		for(auto& img : m_retired[i].images)
		{
			DestroyGpuImage(img);
		}
		m_retired[i].images.clear();
		m_retired[i].descSets.clear();
		m_retired[i].matDescSets.clear();
		m_retired[i].stagingBuffers.clear();
		m_retired[i].hashJobs.clear();
	}
	m_freeDrawDescSets.clear();
	m_freeDrawMatDescSets.clear();

	if(m_hashReadbackMapped != nullptr)
	{
		m_context->device.vkUnmapMemory(m_context->device, m_hashReadbackBuffer.GetMemory());
		m_hashReadbackMapped = nullptr;
	}
	if(m_hashPipeline != VK_NULL_HANDLE)
	{
		m_context->device.vkDestroyPipeline(m_context->device, m_hashPipeline, nullptr);
		m_hashPipeline = VK_NULL_HANDLE;
	}
	if(m_hashPipelineLayout != VK_NULL_HANDLE)
	{
		m_context->device.vkDestroyPipelineLayout(m_context->device, m_hashPipelineLayout, nullptr);
		m_hashPipelineLayout = VK_NULL_HANDLE;
	}
	if(m_hashDescSetLayout != VK_NULL_HANDLE)
	{
		m_context->device.vkDestroyDescriptorSetLayout(m_context->device, m_hashDescSetLayout, nullptr);
		m_hashDescSetLayout = VK_NULL_HANDLE;
	}

	for(int f = 0; f < 2; f++)
	{
		for(int u = 0; u < 2; u++)
		{
			for(int v = 0; v < 2; v++)
			{
				if(m_samplers[f][u][v] != VK_NULL_HANDLE)
				{
					m_context->device.vkDestroySampler(m_context->device, m_samplers[f][u][v], nullptr);
					m_samplers[f][u][v] = VK_NULL_HANDLE;
				}
			}
		}
	}

	if(m_drawDescPool != VK_NULL_HANDLE)
	{
		m_context->device.vkDestroyDescriptorPool(m_context->device, m_drawDescPool, nullptr);
		m_drawDescPool = VK_NULL_HANDLE;
	}
	if(m_drawMatDescSetLayout != VK_NULL_HANDLE)
	{
		m_context->device.vkDestroyDescriptorSetLayout(m_context->device, m_drawMatDescSetLayout, nullptr);
		m_drawMatDescSetLayout = VK_NULL_HANDLE;
	}
	if(m_drawDescSetLayout != VK_NULL_HANDLE)
	{
		m_context->device.vkDestroyDescriptorSetLayout(m_context->device, m_drawDescSetLayout, nullptr);
		m_drawDescSetLayout = VK_NULL_HANDLE;
	}
}

bool CTextureCache::RequiresAlphaExpansion(uint32 textureFormat, uint32 clutFormat)
{
	if(CGsPixelFormats::IsPsmIDTEX(textureFormat))
	{
		return (clutFormat == CGSHandler::PSMCT16) ||
		       (clutFormat == CGSHandler::PSMCT16S);
	}
	return (textureFormat == CGSHandler::PSMCT24) ||
	       (textureFormat == CGSHandler::PSMCT16) ||
	       (textureFormat == CGSHandler::PSMCT16S) ||
	       (textureFormat == CGSHandler::PSMZ16) ||
	       (textureFormat == CGSHandler::PSMZ16S);
}

void CTextureCache::CreateSamplers()
{
	const bool enableAniso = (m_context->maxSamplerAnisotropy > 1.0f);
	for(int linear = 0; linear < 2; linear++)
	{
		for(int clampU = 0; clampU < 2; clampU++)
		{
			for(int clampV = 0; clampV < 2; clampV++)
			{
				auto samplerInfo = Framework::Vulkan::SamplerCreateInfo();
				samplerInfo.magFilter = linear ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
				samplerInfo.minFilter = linear ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
				samplerInfo.mipmapMode = linear ? VK_SAMPLER_MIPMAP_MODE_LINEAR : VK_SAMPLER_MIPMAP_MODE_NEAREST;
				samplerInfo.addressModeU = clampU ? VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE : VK_SAMPLER_ADDRESS_MODE_REPEAT;
				samplerInfo.addressModeV = clampV ? VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE : VK_SAMPLER_ADDRESS_MODE_REPEAT;
				samplerInfo.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
				samplerInfo.mipLodBias = 0.0f;
				samplerInfo.anisotropyEnable = (linear && enableAniso) ? VK_TRUE : VK_FALSE;
				samplerInfo.maxAnisotropy = (linear && enableAniso) ? m_context->maxSamplerAnisotropy : 1.0f;
				samplerInfo.compareEnable = VK_FALSE;
				samplerInfo.minLod = 0.0f;
				samplerInfo.maxLod = linear ? VK_LOD_CLAMP_NONE : 0.0f;
				samplerInfo.borderColor = VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK;
				samplerInfo.unnormalizedCoordinates = VK_FALSE;

				auto result = m_context->device.vkCreateSampler(m_context->device, &samplerInfo, nullptr, &m_samplers[linear][clampU][clampV]);
				CHECKVULKANERROR(result);
			}
		}
	}
}

void CTextureCache::CreateDrawDescriptorResources()
{
	// Matches CDrawDesktop Set 0 layout when caps.hasTexture && caps.textureUseHardwareImage:
	//   binding 0: memoryBuffer (STORAGE_BUFFER)
	//   binding 1: memoryBufferCopy (STORAGE_BUFFER)
	//   binding 4: fbSwizzleTable (STORAGE_IMAGE)
	//   binding 5: depthSwizzleTable (STORAGE_IMAGE)
	//   binding 7: hwTexture (COMBINED_IMAGE_SAMPLER)
	//   binding 8: hwMaterial (COMBINED_IMAGE_SAMPLER, optional companion normal/specular/cavity map)
	VkDescriptorSetLayoutBinding bindings[6] = {};

	bindings[0].binding = 0;
	bindings[0].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
	bindings[0].descriptorCount = 1;
	bindings[0].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;

	bindings[1].binding = 1;
	bindings[1].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
	bindings[1].descriptorCount = 1;
	bindings[1].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;

	bindings[2].binding = 4;
	bindings[2].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
	bindings[2].descriptorCount = 1;
	bindings[2].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;

	bindings[3].binding = 5;
	bindings[3].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
	bindings[3].descriptorCount = 1;
	bindings[3].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;

	bindings[4].binding = DRAW_DESC_BINDING_HW_TEXTURE;
	bindings[4].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
	bindings[4].descriptorCount = 1;
	bindings[4].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;

	bindings[5].binding = DRAW_DESC_BINDING_HW_MATERIAL;
	bindings[5].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
	bindings[5].descriptorCount = 1;
	bindings[5].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;

	auto layoutInfo = Framework::Vulkan::DescriptorSetLayoutCreateInfo();
	layoutInfo.bindingCount = 5;
	layoutInfo.pBindings = bindings;

	auto result = m_context->device.vkCreateDescriptorSetLayout(m_context->device, &layoutInfo, nullptr, &m_drawDescSetLayout);
	CHECKVULKANERROR(result);

	layoutInfo.bindingCount = 6;
	result = m_context->device.vkCreateDescriptorSetLayout(m_context->device, &layoutInfo, nullptr, &m_drawMatDescSetLayout);
	CHECKVULKANERROR(result);

	static constexpr uint32 MAX_DRAW_DESC_SETS = 2048;
	VkDescriptorPoolSize poolSizes[3] = {};
	poolSizes[0].type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
	poolSizes[0].descriptorCount = MAX_DRAW_DESC_SETS * 2;
	poolSizes[1].type = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
	poolSizes[1].descriptorCount = MAX_DRAW_DESC_SETS * 2;
	poolSizes[2].type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
	poolSizes[2].descriptorCount = MAX_DRAW_DESC_SETS * 2;

	auto poolInfo = Framework::Vulkan::DescriptorPoolCreateInfo();
	poolInfo.poolSizeCount = 3;
	poolInfo.pPoolSizes = poolSizes;
	poolInfo.maxSets = MAX_DRAW_DESC_SETS;

	result = m_context->device.vkCreateDescriptorPool(m_context->device, &poolInfo, nullptr, &m_drawDescPool);
	CHECKVULKANERROR(result);
}

void CTextureCache::CreateDecodeStagingBuffer()
{
	const VkDeviceSize bufferSize = static_cast<VkDeviceSize>(MAX_TEX_DIM) * MAX_TEX_DIM * sizeof(uint32);
	m_decodeStagingBuffer = Framework::Vulkan::CBuffer(
	    m_context->device,
	    m_context->physicalDeviceMemoryProperties,
	    VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
	    VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT,
	    bufferSize);
	m_context->annotations.SetBufferName(m_decodeStagingBuffer, "Texture Cache Decode Staging");
}

Framework::Vulkan::CShaderModule CTextureCache::CreateHashComputeShader()
{
	using namespace Nuanceur;

	auto b = CShaderBuilder();
	b.SetMetadata(CShaderBuilder::METADATA_LOCALSIZE_X, 64);

	{
		auto gid = CInt4Lvalue(b.CreateInputInt(Nuanceur::SEMANTIC_SYSTEM_GIID));
		auto srcBuffer = CArrayUintValue(b.CreateUniformArrayUint("srcBuffer", 0));
		auto dstBuffer = CArrayUintValue(b.CreateUniformArrayUint("dstBuffer", 1));
		auto params = CInt4Lvalue(b.CreateUniformInt4("params", Nuanceur::UNIFORM_UNIT_PUSHCONSTANT));

		auto pixelMask = ToUint(params->x());
		auto step = ToUint(params->y());
		auto slotOffset = params->z();
		auto stepMask = ToUint(params->w());

		auto tidInt = gid->x();
		auto tid = ToUint(tidInt);
		auto acc = CUintLvalue(b.CreateVariableUint("acc"));
		acc = NewUint(b, 2166136261u) ^ tid;
		auto prime = NewUint(b, 16777619u);

		for(uint32 k = 0; k < 16u; k++)
		{
			auto sidx = tid + NewUint(b, k * HASH_LANES);
			auto stagger = (sidx >> NewUint(b, 4u)) & stepMask;
			auto pidx = ((sidx * step) + stagger) & pixelMask;
			auto px = Load(srcBuffer, ToInt(pidx));
			acc = (acc ^ px) * prime;
		}
		Store(dstBuffer, slotOffset + tidInt, acc);
	}

	Framework::CMemStream stream;
	Nuanceur::CSpirvShaderGenerator::Generate(stream, b, Nuanceur::CSpirvShaderGenerator::SHADER_TYPE_COMPUTE);
	stream.Seek(0, Framework::STREAM_SEEK_SET);
	return Framework::Vulkan::CShaderModule(m_context->device, stream);
}

void CTextureCache::CreateHashResources()
{
	const VkDeviceSize totalBytes =
	    static_cast<VkDeviceSize>(CFrameCommandBuffer::MAX_FRAMES) * HASH_SLOTS_PER_FRAME * HASH_LANES * sizeof(uint32);
	m_hashReadbackBuffer = Framework::Vulkan::CBuffer(
	    m_context->device,
	    m_context->physicalDeviceMemoryProperties,
	    VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
	    VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
	    totalBytes);
	m_context->annotations.SetBufferName(m_hashReadbackBuffer, "Texture Cache Hash Readback");

	void* mapped = nullptr;
	auto res = m_context->device.vkMapMemory(m_context->device, m_hashReadbackBuffer.GetMemory(), 0, totalBytes, 0, &mapped);
	if(res == VK_SUCCESS && mapped)
	{
		m_hashReadbackMapped = reinterpret_cast<const uint32*>(mapped);
	}

	VkDescriptorSetLayoutBinding bindings[2] = {};
	bindings[0].binding = 0;
	bindings[0].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
	bindings[0].descriptorCount = 1;
	bindings[0].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
	bindings[1].binding = 1;
	bindings[1].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
	bindings[1].descriptorCount = 1;
	bindings[1].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;

	auto layoutInfo = Framework::Vulkan::DescriptorSetLayoutCreateInfo();
	layoutInfo.bindingCount = 2;
	layoutInfo.pBindings = bindings;
	res = m_context->device.vkCreateDescriptorSetLayout(m_context->device, &layoutInfo, nullptr, &m_hashDescSetLayout);
	CHECKVULKANERROR(res);

	VkPushConstantRange pcRange = {};
	pcRange.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
	pcRange.offset = 0;
	pcRange.size = sizeof(HASH_PUSHCONSTANTS);

	auto pipeLayoutInfo = Framework::Vulkan::PipelineLayoutCreateInfo();
	pipeLayoutInfo.setLayoutCount = 1;
	pipeLayoutInfo.pSetLayouts = &m_hashDescSetLayout;
	pipeLayoutInfo.pushConstantRangeCount = 1;
	pipeLayoutInfo.pPushConstantRanges = &pcRange;
	res = m_context->device.vkCreatePipelineLayout(m_context->device, &pipeLayoutInfo, nullptr, &m_hashPipelineLayout);
	CHECKVULKANERROR(res);

	auto computeShader = CreateHashComputeShader();
	auto pipeInfo = Framework::Vulkan::ComputePipelineCreateInfo();
	pipeInfo.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
	pipeInfo.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
	pipeInfo.stage.pName = "main";
	pipeInfo.stage.module = computeShader;
	pipeInfo.layout = m_hashPipelineLayout;
	res = m_context->device.vkCreateComputePipelines(m_context->device, VK_NULL_HANDLE, 1, &pipeInfo, nullptr, &m_hashPipeline);
	CHECKVULKANERROR(res);

	auto allocInfo = Framework::Vulkan::DescriptorSetAllocateInfo();
	allocInfo.descriptorPool = m_context->descriptorPool;
	allocInfo.descriptorSetCount = 1;
	allocInfo.pSetLayouts = &m_hashDescSetLayout;
	res = m_context->device.vkAllocateDescriptorSets(m_context->device, &allocInfo, &m_hashDescSet);
	CHECKVULKANERROR(res);

	VkDescriptorBufferInfo srcInfo = {};
	srcInfo.buffer = m_decodeStagingBuffer;
	srcInfo.range = VK_WHOLE_SIZE;

	VkDescriptorBufferInfo dstInfo = {};
	dstInfo.buffer = m_hashReadbackBuffer;
	dstInfo.range = VK_WHOLE_SIZE;

	VkWriteDescriptorSet writes[2] = {};
	writes[0] = Framework::Vulkan::WriteDescriptorSet();
	writes[0].dstSet = m_hashDescSet;
	writes[0].dstBinding = 0;
	writes[0].descriptorCount = 1;
	writes[0].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
	writes[0].pBufferInfo = &srcInfo;

	writes[1] = Framework::Vulkan::WriteDescriptorSet();
	writes[1].dstSet = m_hashDescSet;
	writes[1].dstBinding = 1;
	writes[1].descriptorCount = 1;
	writes[1].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
	writes[1].pBufferInfo = &dstInfo;

	m_context->device.vkUpdateDescriptorSets(m_context->device, 2, writes, 0, nullptr);
}

void CTextureCache::RecordGpuPixelHash(uint32 texWidth, uint32 texHeight, uint32 slot)
{
	auto commandBuffer = m_frameCommandBuffer->GetCommandBuffer();
	const uint32 pixelCount = texWidth * texHeight;
	const uint32 step = std::max<uint32>(1u, pixelCount >> 12);

	// Ensure decode shader write to m_decodeStagingBuffer is visible to hash compute read
	{
		auto memBarrier = Framework::Vulkan::MemoryBarrier();
		memBarrier.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
		memBarrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
		m_context->device.vkCmdPipelineBarrier(
		    commandBuffer,
		    VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
		    VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
		    0, 1, &memBarrier, 0, nullptr, 0, nullptr);
	}

	HASH_PUSHCONSTANTS pc = {};
	pc.pixelMask = pixelCount - 1u;
	pc.step = step;
	pc.slotOffset = slot * HASH_LANES;
	pc.stepMask = step - 1u;

	m_context->device.vkCmdBindDescriptorSets(commandBuffer, VK_PIPELINE_BIND_POINT_COMPUTE, m_hashPipelineLayout,
	                                          0, 1, &m_hashDescSet, 0, nullptr);
	m_context->device.vkCmdBindPipeline(commandBuffer, VK_PIPELINE_BIND_POINT_COMPUTE, m_hashPipeline);
	m_context->device.vkCmdPushConstants(commandBuffer, m_hashPipelineLayout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(pc), &pc);
	m_context->device.vkCmdDispatch(commandBuffer, HASH_LANES / 64u, 1, 1);
}

void CTextureCache::ProcessCompletedHashJobs(uint32 frameIdx)
{
	auto& jobs = m_retired[frameIdx].hashJobs;
	if(jobs.empty()) return;

	const bool useReplacements = m_replacementsEnabled && (!m_replacementPaths.empty() || !m_materialPaths.empty());
	if(useReplacements && (m_hashReadbackMapped != nullptr))
	{
		for(const auto& job : jobs)
		{
			auto entryIt = m_entries.find(job.key);
			if(entryIt == m_entries.end()) continue;

			const uint64 pixelHash = FinalizeGpuHash(m_hashReadbackMapped + static_cast<size_t>(job.slot) * HASH_LANES,
			                                         job.texWidth, job.texHeight);
			auto& entry = entryIt->second;
			entry.replacementHash = pixelHash;

			auto albIt = m_replacementPaths.find(pixelHash);
			auto matIt = m_materialPaths.find(pixelHash);
			const bool hasAlb = (albIt != m_replacementPaths.end());
			const bool hasMat = (matIt != m_materialPaths.end());
			if(hasAlb || hasMat)
			{
				entry.pendingAsyncUpgrade = true;
				entry.checkedPreloadGen = ~0ULL;
				if(m_preloadThread.joinable())
				{
					std::lock_guard<std::mutex> lock(m_preloadMutex);
					if(hasAlb && (m_preloadedAlbedos.find(pixelHash) == m_preloadedAlbedos.end()) &&
					   (m_failedAlbedoHashes.find(pixelHash) == m_failedAlbedoHashes.end()))
					{
						QueuePriorityPreload(pixelHash, albIt->second, false);
					}
					if(hasMat && (m_preloadedMaterials.find(pixelHash) == m_preloadedMaterials.end()) &&
					   (m_failedMaterialHashes.find(pixelHash) == m_failedMaterialHashes.end()))
					{
						QueuePriorityPreload(pixelHash, matIt->second, true);
					}
				}
			}
		}
	}
	jobs.clear();
}

bool CTextureCache::IsRenderTargetPage(uint32 page, bool checkLow24, bool checkHigh8) const
{
	const uint64 mask = 1ULL << (page & 63);
	const uint32 word = page >> 6;
	if(checkLow24 && ((m_pageState->pageIsRTLow24[word] & mask) != 0)) return true;
	if(checkHigh8 && ((m_pageState->pageIsRTHigh8[word] & mask) != 0)) return true;
	return false;
}

void CTextureCache::SetRenderTargetPage(uint32 page, bool affectLow24, bool affectHigh8, bool isRT)
{
	const uint64 mask = 1ULL << (page & 63);
	const uint32 word = page >> 6;
	if(affectLow24)
	{
		if(isRT) m_pageState->pageIsRTLow24[word] |= mask;
		else m_pageState->pageIsRTLow24[word] &= ~mask;
	}
	if(affectHigh8)
	{
		if(isRT) m_pageState->pageIsRTHigh8[word] |= mask;
		else m_pageState->pageIsRTHigh8[word] &= ~mask;
	}
}

bool CTextureCache::AnyPageIsRenderTarget(uint32 firstPage, uint32 pageCount, bool checkLow24, bool checkHigh8) const
{
	const uint32 endPage = std::min<uint32>(NUM_VRAM_PAGES, firstPage + pageCount);
	for(uint32 p = firstPage; p < endPage; p++)
	{
		if(IsRenderTargetPage(p, checkLow24, checkHigh8)) return true;
	}
	return (firstPage >= endPage);
}

uint64 CTextureCache::ComputeContentHash(uint32 firstPage, uint32 pageCount, bool useLow24, bool useHigh8) const
{
	uint64 h = 14695981039346656037ULL;
	const uint32 endPage = std::min<uint32>(NUM_VRAM_PAGES, firstPage + pageCount);
	for(uint32 p = firstPage; p < endPage; p++)
	{
		if(useLow24)
		{
			const uint64 v = m_pageState->pageHashLow24[p];
			h ^= (v != 0) ? v : (static_cast<uint64>(m_pageState->pageGenLow24[p]) | (static_cast<uint64>(p) << 32));
			h *= 1099511628211ULL;
		}
		if(useHigh8)
		{
			const uint64 v = m_pageState->pageHashHigh8[p];
			h ^= (v != 0) ? v : (static_cast<uint64>(m_pageState->pageGenHigh8[p]) | (static_cast<uint64>(p) << 32));
			h *= 1099511628211ULL;
		}
	}
	return h;
}

void CTextureCache::NotifyHostTransfer(uint32 addr, uint32 size, uint32 dstPsm, uint32 dstBufWidth,
                                       uint32 dsax, uint32 dsay, uint32 rrw, uint32 rrh,
                                       const uint8* xferData, size_t xferSize)
{
	if(size == 0 || addr >= CGSHandler::RAMSIZE) return;
	const bool writesHigh8 = !CGsPixelFormats::IsPsm24Bits(dstPsm);
	const bool writesLow24 = !CGsPixelFormats::IsPsmUpperByte(dstPsm);
	const uint32 endByte = std::min<uint32>(CGSHandler::RAMSIZE, addr + size);
	const uint32 firstPage = addr / CGsPixelFormats::PAGESIZE;
	const uint32 lastPage = (endByte - 1) / CGsPixelFormats::PAGESIZE;

	const uint64 layoutSeed =
	    (static_cast<uint64>(dstPsm) << 48) ^
	    (static_cast<uint64>(dstBufWidth) << 32) ^
	    (static_cast<uint64>(rrw) << 16) ^
	    static_cast<uint64>(rrh) ^
	    (static_cast<uint64>(dsax) << 40) ^
	    (static_cast<uint64>(dsay) << 24);
	const uint64 xferHash = (xferData && xferSize > 0)
	                            ? FastHash64(xferData, xferSize, layoutSeed)
	                            : SplitMix64(layoutSeed ^ m_pageState->hostTransferGen);
	const bool isSubPage = (firstPage == lastPage) && (xferSize < 4096);

	for(uint32 p = firstPage; p <= lastPage; p++)
	{
		const uint64 pageTag = SplitMix64(xferHash ^ static_cast<uint64>(p - firstPage));
		if(writesLow24)
		{
			m_pageState->pageGenLow24[p]++;
			m_pageState->pageHashLow24[p] = isSubPage ? SplitMix64(m_pageState->pageHashLow24[p] ^ pageTag) : pageTag;
		}
		if(writesHigh8)
		{
			m_pageState->pageGenHigh8[p]++;
			m_pageState->pageHashHigh8[p] = isSubPage ? SplitMix64(m_pageState->pageHashHigh8[p] ^ pageTag) : pageTag;
		}
		SetRenderTargetPage(p, writesLow24, writesHigh8, false);
	}
	const uint32 firstBlock = addr >> 8;
	const uint32 lastBlock = (endByte - 1) >> 8;
	for(uint32 b = firstBlock; b <= lastBlock; b++)
	{
		m_pageState->blockUploadHash[b] = (b == firstBlock) ? xferHash : SplitMix64(xferHash ^ static_cast<uint64>(b - firstBlock));
	}
	m_pageState->hostTransferGen++;
	m_pageState->vramWriteGen++;
}

void CTextureCache::NotifyLocalTransfer(uint32 dstAddr, uint32 dstSize, uint32 dstPsm)
{
	if(dstSize == 0 || dstAddr >= CGSHandler::RAMSIZE) return;
	const bool writesHigh8 = !CGsPixelFormats::IsPsm24Bits(dstPsm);
	const bool writesLow24 = !CGsPixelFormats::IsPsmUpperByte(dstPsm);
	const uint32 endByte = std::min<uint32>(CGSHandler::RAMSIZE, dstAddr + dstSize);
	const uint32 firstPage = dstAddr / CGsPixelFormats::PAGESIZE;
	const uint32 lastPage = (endByte - 1) / CGsPixelFormats::PAGESIZE;
	for(uint32 p = firstPage; p <= lastPage; p++)
	{
		if(writesLow24)
		{
			m_pageState->pageGenLow24[p]++;
			m_pageState->pageHashLow24[p] = 0;
		}
		if(writesHigh8)
		{
			m_pageState->pageGenHigh8[p]++;
			m_pageState->pageHashHigh8[p] = 0;
		}
		SetRenderTargetPage(p, writesLow24, writesHigh8, true);
	}
	const uint32 firstBlock = dstAddr >> 8;
	const uint32 lastBlock = (endByte - 1) >> 8;
	for(uint32 b = firstBlock; b <= lastBlock; b++)
	{
		m_pageState->blockUploadHash[b] = 0;
	}
	m_pageState->vramWriteGen++;
}

void CTextureCache::NotifyFramebufferWrite(uint32 addr, uint32 size, bool writesLow24, bool writesHigh8)
{
	if(size == 0 || addr >= CGSHandler::RAMSIZE || (!writesLow24 && !writesHigh8)) return;
	const uint32 endByte = std::min<uint32>(CGSHandler::RAMSIZE, addr + size);
	const uint32 firstPage = addr / CGsPixelFormats::PAGESIZE;
	const uint32 lastPage = (endByte - 1) / CGsPixelFormats::PAGESIZE;
	bool anyChanged = false;
	for(uint32 p = firstPage; p <= lastPage; p++)
	{
		const bool flipLow = writesLow24 && !IsRenderTargetPage(p, true, false);
		const bool flipHigh = writesHigh8 && !IsRenderTargetPage(p, false, true);
		if(flipLow || flipHigh)
		{
			if(flipLow)
			{
				m_pageState->pageGenLow24[p]++;
				m_pageState->pageHashLow24[p] = 0;
			}
			if(flipHigh)
			{
				m_pageState->pageGenHigh8[p]++;
				m_pageState->pageHashHigh8[p] = 0;
			}
			SetRenderTargetPage(p, flipLow, flipHigh, true);
			anyChanged = true;
		}
	}
	if(anyChanged)
	{
		m_pageState->vramWriteGen++;
	}
}

void CTextureCache::NotifyMemoryReload()
{
	m_pageState->reloadEpoch++;
	for(uint32 p = 0; p < NUM_VRAM_PAGES; p++)
	{
		m_pageState->pageGenLow24[p]++;
		m_pageState->pageGenHigh8[p]++;
		m_pageState->pageHashLow24[p] = 0;
		m_pageState->pageHashHigh8[p] = 0;
	}
	m_pageState->blockUploadHash.fill(0);
	m_pageState->vramWriteGen++;
}

void CTextureCache::ResetCache()
{
	const uint32 currentFrame = m_frameCommandBuffer->GetCurrentFrame();
	for(auto& pair : m_entries)
	{
		RetireEntryResources(pair.second, currentFrame);
	}
	m_entries.clear();
	m_streamTrackers.clear();
	m_pageState->Reset();
}

void CTextureCache::SetReplacementsEnabled(bool enabled)
{
	if(enabled == m_replacementsEnabled) return;
	m_replacementsEnabled = enabled;
	if(!m_replacementsEnabled)
	{
		StopPreloadThread();
		std::lock_guard<std::mutex> lock(m_preloadMutex);
		m_priorityPreloadQueue.clear();
		m_startupPreloadQueue.clear();
		m_queuedAlbedoHashes.clear();
		m_queuedMaterialHashes.clear();
		m_preloadedAlbedos.clear();
		m_preloadedMaterials.clear();
		m_failedAlbedoHashes.clear();
		m_failedMaterialHashes.clear();
		m_preloadBytes = 0;
	}
	else if(!m_replacementsScanned)
	{
		ScanReplacementDirectory();
	}
	else if(!m_replacementPaths.empty() || !m_materialPaths.empty())
	{
		StartPreloadThread();
	}
	// Evict GPU entries without resetting VRAM page hashes so active stage textures swap live on the next frame
	const uint32 currentFrame = m_frameCommandBuffer->GetCurrentFrame();
	for(auto& pair : m_entries)
	{
		RetireEntryResources(pair.second, currentFrame);
	}
	m_entries.clear();
}

void CTextureCache::OnBeginFrame()
{
	const uint32 currentFrame = m_frameCommandBuffer->GetCurrentFrame();
	CollectRetiredForFrame(currentFrame);
}

void CTextureCache::PreFlushFrameCommandBuffer()
{
	const uint32 currentFrame = m_frameCommandBuffer->GetCurrentFrame();
	if(!m_retired[currentFrame].hashJobs.empty())
	{
		auto commandBuffer = m_frameCommandBuffer->GetCommandBuffer();
		auto memBarrier = Framework::Vulkan::MemoryBarrier();
		memBarrier.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
		memBarrier.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
		m_context->device.vkCmdPipelineBarrier(
		    commandBuffer,
		    VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
		    VK_PIPELINE_STAGE_HOST_BIT,
		    0, 1, &memBarrier, 0, nullptr, 0, nullptr);
	}
}

void CTextureCache::PostFlushFrameCommandBuffer()
{
	m_frameSerial++;
}

CTextureCache::GPU_IMAGE CTextureCache::CreateTextureImage(uint32 width, uint32 height)
{
	GPU_IMAGE resultImg;
	resultImg.width = width;
	resultImg.height = height;
	resultImg.mipLevels = m_context->supportsLinearBlitRGBA8 ? CalcMipLevels(width, height) : 1;

	VkImageUsageFlags usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
	if(resultImg.mipLevels > 1)
	{
		usage |= VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
	}

	{
		auto imageInfo = Framework::Vulkan::ImageCreateInfo();
		imageInfo.imageType = VK_IMAGE_TYPE_2D;
		imageInfo.format = VK_FORMAT_R8G8B8A8_UNORM;
		imageInfo.extent = {width, height, 1};
		imageInfo.mipLevels = resultImg.mipLevels;
		imageInfo.arrayLayers = 1;
		imageInfo.samples = VK_SAMPLE_COUNT_1_BIT;
		imageInfo.tiling = VK_IMAGE_TILING_OPTIMAL;
		imageInfo.usage = usage;
		imageInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
		imageInfo.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;

		auto res = m_context->device.vkCreateImage(m_context->device, &imageInfo, nullptr, &resultImg.image);
		CHECKVULKANERROR(res);
	}

	{
		VkMemoryRequirements memReqs = {};
		m_context->device.vkGetImageMemoryRequirements(m_context->device, resultImg.image, &memReqs);
		resultImg.vramBytes = memReqs.size;

		auto allocInfo = Framework::Vulkan::MemoryAllocateInfo();
		allocInfo.allocationSize = memReqs.size;
		allocInfo.memoryTypeIndex = Framework::Vulkan::GetMemoryTypeIndex(
		    m_context->physicalDeviceMemoryProperties, memReqs.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
		assert(allocInfo.memoryTypeIndex != VULKAN_MEMORY_TYPE_INVALID);

		auto res = m_context->device.vkAllocateMemory(m_context->device, &allocInfo, nullptr, &resultImg.memory);
		CHECKVULKANERROR(res);

		res = m_context->device.vkBindImageMemory(m_context->device, resultImg.image, resultImg.memory, 0);
		CHECKVULKANERROR(res);
	}

	{
		auto viewInfo = Framework::Vulkan::ImageViewCreateInfo();
		viewInfo.image = resultImg.image;
		viewInfo.viewType = VK_IMAGE_VIEW_TYPE_2D;
		viewInfo.format = VK_FORMAT_R8G8B8A8_UNORM;
		viewInfo.components = {
		    VK_COMPONENT_SWIZZLE_R, VK_COMPONENT_SWIZZLE_G,
		    VK_COMPONENT_SWIZZLE_B, VK_COMPONENT_SWIZZLE_A};
		viewInfo.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, resultImg.mipLevels, 0, 1};

		auto res = m_context->device.vkCreateImageView(m_context->device, &viewInfo, nullptr, &resultImg.imageView);
		CHECKVULKANERROR(res);
	}

	return resultImg;
}

void CTextureCache::DestroyGpuImage(GPU_IMAGE& img)
{
	if(img.imageView != VK_NULL_HANDLE)
	{
		m_context->device.vkDestroyImageView(m_context->device, img.imageView, nullptr);
		img.imageView = VK_NULL_HANDLE;
	}
	if(img.image != VK_NULL_HANDLE)
	{
		m_context->device.vkDestroyImage(m_context->device, img.image, nullptr);
		img.image = VK_NULL_HANDLE;
	}
	if(img.memory != VK_NULL_HANDLE)
	{
		m_context->device.vkFreeMemory(m_context->device, img.memory, nullptr);
		img.memory = VK_NULL_HANDLE;
	}
}

void CTextureCache::RetireEntryResources(CACHE_ENTRY& entry, uint32 currentFrame)
{
	auto& retired = m_retired[currentFrame];
	const bool hasMaterial = (entry.matImage.image != VK_NULL_HANDLE);
	const size_t entryBytes = static_cast<size_t>(entry.gpuImage.vramBytes + entry.matImage.vramBytes);
	m_cacheVramBytes = (m_cacheVramBytes >= entryBytes) ? (m_cacheVramBytes - entryBytes) : 0;
	if(entry.gpuImage.image != VK_NULL_HANDLE)
	{
		retired.images.push_back(entry.gpuImage);
		entry.gpuImage = GPU_IMAGE{};
	}
	if(hasMaterial)
	{
		retired.images.push_back(entry.matImage);
		entry.matImage = GPU_IMAGE{};
	}
	auto& targetDescList = hasMaterial ? retired.matDescSets : retired.descSets;
	for(const auto& pair : entry.drawDescSets)
	{
		if(pair.second != VK_NULL_HANDLE)
		{
			targetDescList.push_back(pair.second);
		}
	}
	entry.drawDescSets.clear();
}

void CTextureCache::CollectRetiredForFrame(uint32 frameIdx)
{
	auto& retired = m_retired[frameIdx];
	for(auto& img : retired.images)
	{
		DestroyGpuImage(img);
	}
	retired.images.clear();

	if(!retired.descSets.empty())
	{
		m_freeDrawDescSets.insert(m_freeDrawDescSets.end(), retired.descSets.begin(), retired.descSets.end());
		retired.descSets.clear();
	}
	if(!retired.matDescSets.empty())
	{
		m_freeDrawMatDescSets.insert(m_freeDrawMatDescSets.end(), retired.matDescSets.begin(), retired.matDescSets.end());
		retired.matDescSets.clear();
	}
	retired.stagingBuffers.clear();
	ProcessCompletedHashJobs(frameIdx);
}

void CTextureCache::EvictOldestEntry(uint32 currentFrame, const CACHE_ENTRY* skipEntry)
{
	if(m_entries.empty()) return;
	auto oldestIt = m_entries.end();
	for(auto it = m_entries.begin(); it != m_entries.end(); ++it)
	{
		if(&it->second == skipEntry) continue;
		if((oldestIt == m_entries.end()) || (it->second.lastUsedSerial < oldestIt->second.lastUsedSerial))
		{
			oldestIt = it;
		}
	}
	if(oldestIt == m_entries.end()) return;
	RetireEntryResources(oldestIt->second, currentFrame);
	m_entries.erase(oldestIt);
}

VkDescriptorSet CTextureCache::AcquireDrawDescriptorSet(CACHE_ENTRY& entry, uint32 fbFormat, uint32 depthFormat, uint32 samplerIdx)
{
	DRAW_DESC_KEY dKey;
	dKey.fbFormat = static_cast<uint8>(fbFormat);
	dKey.depthFormat = static_cast<uint8>(depthFormat);
	dKey.samplerIdx = static_cast<uint8>(samplerIdx);
	const uint32 keyInt = dKey.ToInt();

	auto it = entry.drawDescSets.find(keyInt);
	if(it != entry.drawDescSets.end())
	{
		return it->second;
	}

	const bool hasMaterial = (entry.matImage.image != VK_NULL_HANDLE);
	auto& freeList = hasMaterial ? m_freeDrawMatDescSets : m_freeDrawDescSets;
	VkDescriptorSetLayout layout = hasMaterial ? m_drawMatDescSetLayout : m_drawDescSetLayout;

	VkDescriptorSet descSet = VK_NULL_HANDLE;
	if(!freeList.empty())
	{
		descSet = freeList.back();
		freeList.pop_back();
	}
	else
	{
		auto allocInfo = Framework::Vulkan::DescriptorSetAllocateInfo();
		allocInfo.descriptorPool = m_drawDescPool;
		allocInfo.descriptorSetCount = 1;
		allocInfo.pSetLayouts = &layout;

		auto res = m_context->device.vkAllocateDescriptorSets(m_context->device, &allocInfo, &descSet);
		if(res != VK_SUCCESS)
		{
			return VK_NULL_HANDLE;
		}
	}

	const uint32 linear = (samplerIdx >> 2) & 1;
	const uint32 clampU = (samplerIdx >> 1) & 1;
	const uint32 clampV = samplerIdx & 1;

	VkDescriptorBufferInfo memInfo = {};
	memInfo.buffer = m_context->memoryBuffer;
	memInfo.range = VK_WHOLE_SIZE;

	VkDescriptorBufferInfo memCopyInfo = {};
#ifndef __APPLE__
	memCopyInfo.buffer = m_context->memoryBuffer;
#else
	memCopyInfo.buffer = m_context->memoryBufferCopy;
#endif
	memCopyInfo.range = VK_WHOLE_SIZE;

	VkDescriptorImageInfo fbSwizzleInfo = {};
	fbSwizzleInfo.imageView = m_context->GetSwizzleTable(fbFormat);
	fbSwizzleInfo.imageLayout = VK_IMAGE_LAYOUT_GENERAL;

	VkDescriptorImageInfo depthSwizzleInfo = {};
	depthSwizzleInfo.imageView = m_context->GetSwizzleTable(depthFormat);
	depthSwizzleInfo.imageLayout = VK_IMAGE_LAYOUT_GENERAL;

	VkDescriptorImageInfo hwTexInfo = {};
	hwTexInfo.sampler = m_samplers[linear][clampU][clampV];
	hwTexInfo.imageView = entry.gpuImage.imageView;
	hwTexInfo.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

	VkDescriptorImageInfo hwMatInfo = {};
	hwMatInfo.sampler = m_samplers[1][clampU][clampV];
	hwMatInfo.imageView = entry.matImage.imageView;
	hwMatInfo.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

	VkWriteDescriptorSet writes[6] = {
	    Framework::Vulkan::WriteDescriptorSet(),
	    Framework::Vulkan::WriteDescriptorSet(),
	    Framework::Vulkan::WriteDescriptorSet(),
	    Framework::Vulkan::WriteDescriptorSet(),
	    Framework::Vulkan::WriteDescriptorSet(),
	    Framework::Vulkan::WriteDescriptorSet(),
	};

	writes[0].dstSet = descSet;
	writes[0].dstBinding = 0;
	writes[0].descriptorCount = 1;
	writes[0].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
	writes[0].pBufferInfo = &memInfo;

	writes[1].dstSet = descSet;
	writes[1].dstBinding = 1;
	writes[1].descriptorCount = 1;
	writes[1].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
	writes[1].pBufferInfo = &memCopyInfo;

	writes[2].dstSet = descSet;
	writes[2].dstBinding = 4;
	writes[2].descriptorCount = 1;
	writes[2].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
	writes[2].pImageInfo = &fbSwizzleInfo;

	writes[3].dstSet = descSet;
	writes[3].dstBinding = 5;
	writes[3].descriptorCount = 1;
	writes[3].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
	writes[3].pImageInfo = &depthSwizzleInfo;

	writes[4].dstSet = descSet;
	writes[4].dstBinding = DRAW_DESC_BINDING_HW_TEXTURE;
	writes[4].descriptorCount = 1;
	writes[4].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
	writes[4].pImageInfo = &hwTexInfo;

	if(hasMaterial)
	{
		writes[5].dstSet = descSet;
		writes[5].dstBinding = DRAW_DESC_BINDING_HW_MATERIAL;
		writes[5].descriptorCount = 1;
		writes[5].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
		writes[5].pImageInfo = &hwMatInfo;
	}

	m_context->device.vkUpdateDescriptorSets(m_context->device, hasMaterial ? 6u : 5u, writes, 0, nullptr);
	entry.drawDescSets[keyInt] = descSet;
	return descSet;
}

PIPELINE CTextureCache::CreateDecodePipeline(const DECODE_CAPS& caps)
{
	PIPELINE pipe;
	auto computeShader = CreateDecodeComputeShader(caps);

	std::vector<VkDescriptorSetLayoutBinding> bindings;
	{
		VkDescriptorSetLayoutBinding b = {};
		b.binding = DECODE_DESC_MEMORY;
		b.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
		b.descriptorCount = 1;
		b.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
		bindings.push_back(b);
	}
	if(CGsPixelFormats::IsPsmIDTEX(caps.textureFormat))
	{
		VkDescriptorSetLayoutBinding b = {};
		b.binding = DECODE_DESC_CLUT;
		b.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC;
		b.descriptorCount = 1;
		b.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
		bindings.push_back(b);
	}
	{
		VkDescriptorSetLayoutBinding b = {};
		b.binding = DECODE_DESC_SWIZZLETABLE;
		b.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
		b.descriptorCount = 1;
		b.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
		bindings.push_back(b);
	}
	{
		VkDescriptorSetLayoutBinding b = {};
		b.binding = DECODE_DESC_DSTBUFFER;
		b.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
		b.descriptorCount = 1;
		b.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
		bindings.push_back(b);
	}

	auto layoutInfo = Framework::Vulkan::DescriptorSetLayoutCreateInfo();
	layoutInfo.bindingCount = static_cast<uint32>(bindings.size());
	layoutInfo.pBindings = bindings.data();
	auto res = m_context->device.vkCreateDescriptorSetLayout(m_context->device, &layoutInfo, nullptr, &pipe.descriptorSetLayout);
	CHECKVULKANERROR(res);

	VkPushConstantRange pcRange = {};
	pcRange.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
	pcRange.offset = 0;
	pcRange.size = sizeof(DECODE_PUSHCONSTANTS);

	auto pipeLayoutInfo = Framework::Vulkan::PipelineLayoutCreateInfo();
	pipeLayoutInfo.setLayoutCount = 1;
	pipeLayoutInfo.pSetLayouts = &pipe.descriptorSetLayout;
	pipeLayoutInfo.pushConstantRangeCount = 1;
	pipeLayoutInfo.pPushConstantRanges = &pcRange;
	res = m_context->device.vkCreatePipelineLayout(m_context->device, &pipeLayoutInfo, nullptr, &pipe.pipelineLayout);
	CHECKVULKANERROR(res);

	auto pipeInfo = Framework::Vulkan::ComputePipelineCreateInfo();
	pipeInfo.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
	pipeInfo.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
	pipeInfo.stage.pName = "main";
	pipeInfo.stage.module = computeShader;
	pipeInfo.layout = pipe.pipelineLayout;

	res = m_context->device.vkCreateComputePipelines(m_context->device, VK_NULL_HANDLE, 1, &pipeInfo, nullptr, &pipe.pipeline);
	CHECKVULKANERROR(res);

	return pipe;
}

Framework::Vulkan::CShaderModule CTextureCache::CreateDecodeComputeShader(const DECODE_CAPS& caps)
{
	using namespace Nuanceur;

	auto b = CShaderBuilder();
	b.SetMetadata(CShaderBuilder::METADATA_LOCALSIZE_X, 8);
	b.SetMetadata(CShaderBuilder::METADATA_LOCALSIZE_Y, 8);

	{
		auto gid = CInt4Lvalue(b.CreateInputInt(Nuanceur::SEMANTIC_SYSTEM_GIID));
		auto memoryBuffer = CArrayUintValue(b.CreateUniformArrayUint("memoryBuffer", DECODE_DESC_MEMORY));
		auto texSwizzleTable = CImageUint2DValue(b.CreateImage2DUint(DECODE_DESC_SWIZZLETABLE));
		auto dstBuffer = CArrayUintValue(b.CreateUniformArrayUint("dstBuffer", DECODE_DESC_DSTBUFFER));

		auto params0 = CInt4Lvalue(b.CreateUniformInt4("params0", Nuanceur::UNIFORM_UNIT_PUSHCONSTANT));
		auto params1 = CInt4Lvalue(b.CreateUniformInt4("params1", Nuanceur::UNIFORM_UNIT_PUSHCONSTANT));

		auto texBufAddr = params0->x();
		auto texBufWidth = params0->y();
		auto texWidth = params0->z();
		auto texHeight = params0->w();
		auto texCsa = params1->x();
		auto texA0 = ToFloat(params1->y()) * NewFloat(b, 1.0f / 255.0f);
		auto texA1 = ToFloat(params1->z()) * NewFloat(b, 1.0f / 255.0f);

		auto pos = gid->xy();
		BeginIf(b, (pos->x() >= texWidth) || (pos->y() >= texHeight));
		{
			Return(b);
		}
		EndIf(b);

		const uint32 planeCount = m_context->GetPlaneCount();
		auto texColor = CFloat4Lvalue(b.CreateVariableFloat("texColor"));
		if(CGsPixelFormats::IsPsmIDTEX(caps.textureFormat))
		{
			auto clutBuffer = CArrayUintValue(b.CreateUniformArrayUint("clutBuffer", DECODE_DESC_CLUT));
			texColor = CDrawUtils::GetTextureColor(b, caps.textureFormat, caps.clutFormat, pos,
			                                       memoryBuffer, clutBuffer, texSwizzleTable,
			                                       texBufAddr, texBufWidth, texCsa,
			                                       NewInt(b, 0), planeCount);
		}
		else
		{
			texColor = CDrawUtils::GetTextureColor(b, caps.textureFormat, caps.clutFormat, pos,
			                                       memoryBuffer, memoryBuffer, texSwizzleTable,
			                                       texBufAddr, texBufWidth, texCsa,
			                                       NewInt(b, 0), planeCount);
		}

		if(caps.textureHasAlpha)
		{
			CDrawUtils::ExpandAlpha(b, caps.textureFormat, caps.clutFormat, caps.textureBlackIsTransparent, texColor, texA0, texA1);
		}

		auto packed = CMemoryUtils::Vec4ToPSM32(b, texColor);
		auto dstIdx = (pos->y() * texWidth) + pos->x();
		Store(dstBuffer, dstIdx, packed);
	}

	Framework::CMemStream stream;
	Nuanceur::CSpirvShaderGenerator::Generate(stream, b, Nuanceur::CSpirvShaderGenerator::SHADER_TYPE_COMPUTE);
	stream.Seek(0, Framework::STREAM_SEEK_SET);
	return Framework::Vulkan::CShaderModule(m_context->device, stream);
}

VkDescriptorSet CTextureCache::PrepareDecodeDescriptorSet(VkDescriptorSetLayout layout, uint32 texPsm)
{
	auto it = m_decodeDescSetCache.find(texPsm);
	if(it != m_decodeDescSetCache.end())
	{
		return it->second;
	}

	VkDescriptorSet descSet = VK_NULL_HANDLE;
	auto allocInfo = Framework::Vulkan::DescriptorSetAllocateInfo();
	allocInfo.descriptorPool = m_context->descriptorPool;
	allocInfo.descriptorSetCount = 1;
	allocInfo.pSetLayouts = &layout;

	auto res = m_context->device.vkAllocateDescriptorSets(m_context->device, &allocInfo, &descSet);
	CHECKVULKANERROR(res);

	VkDescriptorBufferInfo memInfo = {};
	memInfo.buffer = m_context->memoryBuffer;
	memInfo.range = VK_WHOLE_SIZE;

	VkDescriptorBufferInfo clutInfo = {};
	clutInfo.buffer = m_context->clutBuffer;
	clutInfo.range = sizeof(uint32) * CGSHandler::CLUTENTRYCOUNT;

	VkDescriptorImageInfo swizzleInfo = {};
	swizzleInfo.imageView = m_context->GetSwizzleTable(texPsm);
	swizzleInfo.imageLayout = VK_IMAGE_LAYOUT_GENERAL;

	VkDescriptorBufferInfo dstInfo = {};
	dstInfo.buffer = m_decodeStagingBuffer;
	dstInfo.range = VK_WHOLE_SIZE;

	std::vector<VkWriteDescriptorSet> writes;
	{
		auto w = Framework::Vulkan::WriteDescriptorSet();
		w.dstSet = descSet;
		w.dstBinding = DECODE_DESC_MEMORY;
		w.descriptorCount = 1;
		w.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
		w.pBufferInfo = &memInfo;
		writes.push_back(w);
	}
	if(CGsPixelFormats::IsPsmIDTEX(texPsm))
	{
		auto w = Framework::Vulkan::WriteDescriptorSet();
		w.dstSet = descSet;
		w.dstBinding = DECODE_DESC_CLUT;
		w.descriptorCount = 1;
		w.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC;
		w.pBufferInfo = &clutInfo;
		writes.push_back(w);
	}
	{
		auto w = Framework::Vulkan::WriteDescriptorSet();
		w.dstSet = descSet;
		w.dstBinding = DECODE_DESC_SWIZZLETABLE;
		w.descriptorCount = 1;
		w.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
		w.pImageInfo = &swizzleInfo;
		writes.push_back(w);
	}
	{
		auto w = Framework::Vulkan::WriteDescriptorSet();
		w.dstSet = descSet;
		w.dstBinding = DECODE_DESC_DSTBUFFER;
		w.descriptorCount = 1;
		w.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
		w.pBufferInfo = &dstInfo;
		writes.push_back(w);
	}

	m_context->device.vkUpdateDescriptorSets(m_context->device, static_cast<uint32>(writes.size()), writes.data(), 0, nullptr);
	m_decodeDescSetCache[texPsm] = descSet;
	return descSet;
}

void CTextureCache::RecordDecodeAndMipmap(const TEXTURE_REQUEST& req, const GPU_IMAGE& gpuImage)
{
	const bool needsExpand = req.texHasAlpha && RequiresAlphaExpansion(req.texPsm, req.clutPsm);
	auto caps = make_convertible<DECODE_CAPS>(0);
	caps.textureFormat = req.texPsm;
	caps.clutFormat = req.isIndexed ? req.clutPsm : 0;
	caps.textureHasAlpha = needsExpand ? 1 : 0;
	caps.textureBlackIsTransparent = (needsExpand && req.texBlackIsTransparent) ? 1 : 0;

	auto pipe = m_decodePipelines.TryGetPipeline(caps);
	if(!pipe)
	{
		pipe = m_decodePipelines.RegisterPipeline(caps, CreateDecodePipeline(caps));
	}

	auto descSet = PrepareDecodeDescriptorSet(pipe->descriptorSetLayout, req.texPsm);
	auto commandBuffer = m_frameCommandBuffer->GetCommandBuffer();

	m_context->annotations.PushCommandLabel(commandBuffer, string_format("TexCache Decode (0x%06X %ux%u)", req.texBufAddr, req.texWidth, req.texHeight).c_str());

	// 1. Ensure prior writes to memoryBuffer/clutBuffer and prior reads from m_decodeStagingBuffer have completed
	{
		auto barrier = Framework::Vulkan::MemoryBarrier();
		barrier.srcAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
		barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
		m_context->device.vkCmdPipelineBarrier(
		    commandBuffer,
		    VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,
		    VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
		    0, 1, &barrier, 0, nullptr, 0, nullptr);
	}

	// 2. Dispatch GPU decode compute shader into m_decodeStagingBuffer
	DECODE_PUSHCONSTANTS pc = {};
	pc.texBufAddr = req.texBufAddr;
	pc.texBufWidth = req.texBufWidth;
	pc.texWidth = req.texWidth;
	pc.texHeight = req.texHeight;
	pc.texCsa = req.texCsa;
	pc.texA0 = req.texA0;
	pc.texA1 = req.texA1;

	const uint32 dynCount = req.isIndexed ? 1u : 0u;
	const uint32 dynOffset = req.clutBufferOffset;
	m_context->device.vkCmdBindDescriptorSets(commandBuffer, VK_PIPELINE_BIND_POINT_COMPUTE, pipe->pipelineLayout,
	                                          0, 1, &descSet, dynCount, req.isIndexed ? &dynOffset : nullptr);
	m_context->device.vkCmdBindPipeline(commandBuffer, VK_PIPELINE_BIND_POINT_COMPUTE, pipe->pipeline);
	m_context->device.vkCmdPushConstants(commandBuffer, pipe->pipelineLayout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(pc), &pc);
	m_context->device.vkCmdDispatch(commandBuffer, (req.texWidth + 7) / 8, (req.texHeight + 7) / 8, 1);

	// 3. Barrier: compute write -> transfer read, and transition all mip levels UNDEFINED -> TRANSFER_DST_OPTIMAL
	{
		auto memBarrier = Framework::Vulkan::MemoryBarrier();
		memBarrier.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
		memBarrier.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;

		auto imgBarrier = Framework::Vulkan::ImageMemoryBarrier();
		imgBarrier.image = gpuImage.image;
		imgBarrier.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
		imgBarrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
		imgBarrier.srcAccessMask = 0;
		imgBarrier.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
		imgBarrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
		imgBarrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
		imgBarrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, gpuImage.mipLevels, 0, 1};

		m_context->device.vkCmdPipelineBarrier(
		    commandBuffer,
		    VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
		    VK_PIPELINE_STAGE_TRANSFER_BIT,
		    0, 1, &memBarrier, 0, nullptr, 1, &imgBarrier);
	}

	// 4. Copy decoded RGBA8 buffer -> mip level 0
	{
		VkBufferImageCopy copyRegion = {};
		copyRegion.bufferOffset = 0;
		copyRegion.bufferRowLength = req.texWidth;
		copyRegion.bufferImageHeight = req.texHeight;
		copyRegion.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
		copyRegion.imageOffset = {0, 0, 0};
		copyRegion.imageExtent = {req.texWidth, req.texHeight, 1};

		m_context->device.vkCmdCopyBufferToImage(commandBuffer, m_decodeStagingBuffer, gpuImage.image,
		                                         VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copyRegion);
	}

	RecordMipmapChain(commandBuffer, gpuImage);

	m_context->annotations.PopCommandLabel(commandBuffer);
}

void CTextureCache::RecordMipmapChain(VkCommandBuffer commandBuffer, const GPU_IMAGE& gpuImage)
{
	// Generate hardware mipmap chain via linear blit
	int32 mipW = static_cast<int32>(gpuImage.width);
	int32 mipH = static_cast<int32>(gpuImage.height);
	for(uint32 mip = 1; mip < gpuImage.mipLevels; mip++)
	{
		// Transition mip-1: TRANSFER_DST -> TRANSFER_SRC
		{
			auto imgBarrier = Framework::Vulkan::ImageMemoryBarrier();
			imgBarrier.image = gpuImage.image;
			imgBarrier.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
			imgBarrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
			imgBarrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
			imgBarrier.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
			imgBarrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
			imgBarrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
			imgBarrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, mip - 1, 1, 0, 1};

			m_context->device.vkCmdPipelineBarrier(
			    commandBuffer,
			    VK_PIPELINE_STAGE_TRANSFER_BIT,
			    VK_PIPELINE_STAGE_TRANSFER_BIT,
			    0, 0, nullptr, 0, nullptr, 1, &imgBarrier);
		}

		const int32 nextW = (mipW > 1) ? (mipW / 2) : 1;
		const int32 nextH = (mipH > 1) ? (mipH / 2) : 1;

		VkImageBlit blit = {};
		blit.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, mip - 1, 0, 1};
		blit.srcOffsets[0] = {0, 0, 0};
		blit.srcOffsets[1] = {mipW, mipH, 1};
		blit.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, mip, 0, 1};
		blit.dstOffsets[0] = {0, 0, 0};
		blit.dstOffsets[1] = {nextW, nextH, 1};

		m_context->device.vkCmdBlitImage(commandBuffer,
		                                 gpuImage.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
		                                 gpuImage.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
		                                 1, &blit, VK_FILTER_LINEAR);

		// Transition mip-1: TRANSFER_SRC -> SHADER_READ_ONLY
		{
			auto imgBarrier = Framework::Vulkan::ImageMemoryBarrier();
			imgBarrier.image = gpuImage.image;
			imgBarrier.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
			imgBarrier.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
			imgBarrier.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
			imgBarrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
			imgBarrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
			imgBarrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
			imgBarrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, mip - 1, 1, 0, 1};

			m_context->device.vkCmdPipelineBarrier(
			    commandBuffer,
			    VK_PIPELINE_STAGE_TRANSFER_BIT,
			    VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
			    0, 0, nullptr, 0, nullptr, 1, &imgBarrier);
		}

		mipW = nextW;
		mipH = nextH;
	}

	// Transition last mip level: TRANSFER_DST -> SHADER_READ_ONLY
	{
		auto imgBarrier = Framework::Vulkan::ImageMemoryBarrier();
		imgBarrier.image = gpuImage.image;
		imgBarrier.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
		imgBarrier.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
		imgBarrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
		imgBarrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
		imgBarrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
		imgBarrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
		imgBarrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, gpuImage.mipLevels - 1, 1, 0, 1};

		m_context->device.vkCmdPipelineBarrier(
		    commandBuffer,
		    VK_PIPELINE_STAGE_TRANSFER_BIT,
		    VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
		    0, 0, nullptr, 0, nullptr, 1, &imgBarrier);
	}
}

void CTextureCache::InitTextureReplacementAndDump()
{
	m_replacementPaths.clear();
	m_materialPaths.clear();
	m_dumpedHashes.clear();
	m_dumpEnabled = false;
	m_replacementsScanned = false;
	m_replacementsEnabled = CAppConfig::GetInstance().GetPreferenceBoolean(PREF_CGSHANDLER_HD_TEXTURES);

	fs::path baseTexDir;
	try
	{
		baseTexDir = CAppConfig::GetInstance().GetBasePath() / "textures";
	}
	catch(...)
	{
	}

	if(m_replacementsEnabled)
	{
		ScanReplacementDirectory();
	}

	if(const char* envDump = std::getenv("PLAY_TEX_DUMP"))
	{
		if(envDump[0] != '\0' && std::strcmp(envDump, "0") != 0)
		{
			m_dumpDir = (std::strcmp(envDump, "1") == 0) ? (baseTexDir / "dump") : fs::path(envDump);
			std::error_code ec;
			fs::create_directories(m_dumpDir, ec);
			if(!ec)
			{
				m_dumpEnabled = true;
				CLog::GetInstance().Print(LOG_NAME, "Texture dumping enabled -> '%s'.\r\n", m_dumpDir.string().c_str());
			}
		}
	}
}

void CTextureCache::ScanReplacementDirectory()
{
	StopPreloadThread();
	m_replacementPaths.clear();
	m_materialPaths.clear();
	m_replacementsScanned = true;

	fs::path baseTexDir;
	try
	{
		baseTexDir = CAppConfig::GetInstance().GetBasePath() / "textures";
	}
	catch(...)
	{
	}

	fs::path replaceDir = baseTexDir / "replacements";
	if(const char* envRep = std::getenv("PLAY_TEX_REPLACEMENTS"))
	{
		if(envRep[0] != '\0')
		{
			replaceDir = fs::path(envRep);
		}
	}

	std::error_code ec;
	if(!replaceDir.empty() && fs::exists(replaceDir, ec) && fs::is_directory(replaceDir, ec))
	{
		for(const auto& entry : fs::recursive_directory_iterator(replaceDir, fs::directory_options::skip_permission_denied, ec))
		{
			if(ec) break;
			if(!entry.is_regular_file(ec)) continue;
			std::string ext = entry.path().extension().string();
			std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
			const bool isPng = (ext == ".png");
			const bool isJpg = (ext == ".jpg") || (ext == ".jpeg");
			if(!isPng && !isJpg) continue;
			const std::string stem = entry.path().stem().string();
			uint64 hash = 0;
			if(TryParseHexHashPrefix(stem, hash))
			{
				auto& targetMap = HasMaterialSuffix(stem) ? m_materialPaths : m_replacementPaths;
				// Prefer PNG over JPEG if both exist for the same hash
				auto existing = targetMap.find(hash);
				if((existing == targetMap.end()) || isPng)
				{
					targetMap[hash] = entry.path();
				}
			}
		}
		if(!m_replacementPaths.empty() || !m_materialPaths.empty())
		{
			CLog::GetInstance().Print(LOG_NAME, "Indexed %zu HD texture replacement(s) and %zu material map(s) from '%s'.\r\n",
			                          m_replacementPaths.size(), m_materialPaths.size(), replaceDir.string().c_str());
			StartPreloadThread();
		}
	}
}

void CTextureCache::StopPreloadThread()
{
	{
		std::lock_guard<std::mutex> lock(m_preloadMutex);
		m_preloadCancel = true;
	}
	m_preloadCv.notify_all();
	if(m_preloadThread.joinable())
	{
		m_preloadThread.join();
	}
	std::lock_guard<std::mutex> lock(m_preloadMutex);
	m_preloadCancel = false;
}

void CTextureCache::StartPreloadThread()
{
	StopPreloadThread();
	{
		std::lock_guard<std::mutex> lock(m_preloadMutex);
		m_priorityPreloadQueue.clear();
		m_startupPreloadQueue.clear();
		m_queuedAlbedoHashes.clear();
		m_queuedMaterialHashes.clear();
		m_preloadedAlbedos.clear();
		m_preloadedMaterials.clear();
		m_failedAlbedoHashes.clear();
		m_failedMaterialHashes.clear();
		m_preloadBytes = 0;

		// Interleave each albedo texture with its companion material map so pairs become ready together
		std::unordered_set<uint64> queuedMat;
		for(const auto& pair : m_replacementPaths)
		{
			m_startupPreloadQueue.push_back(PRELOAD_JOB{pair.first, pair.second, false});
			auto matIt = m_materialPaths.find(pair.first);
			if(matIt != m_materialPaths.end())
			{
				m_startupPreloadQueue.push_back(PRELOAD_JOB{matIt->first, matIt->second, true});
				queuedMat.insert(matIt->first);
			}
		}
		for(const auto& pair : m_materialPaths)
		{
			if(queuedMat.find(pair.first) == queuedMat.end())
			{
				m_startupPreloadQueue.push_back(PRELOAD_JOB{pair.first, pair.second, true});
			}
		}
	}
	m_preloadThread = std::thread(&CTextureCache::PreloadWorkerLoop, this);
}

void CTextureCache::QueuePriorityPreload(uint64 hash, const fs::path& path, bool isMaterial)
{
	auto& queuedSet = isMaterial ? m_queuedMaterialHashes : m_queuedAlbedoHashes;
	if(queuedSet.insert(hash).second)
	{
		m_priorityPreloadQueue.push_back(PRELOAD_JOB{hash, path, isMaterial});
		m_preloadCv.notify_one();
	}
}

void CTextureCache::PreloadWorkerLoop()
{
	while(true)
	{
		PRELOAD_JOB job;
		bool hasJob = false;
		{
			std::unique_lock<std::mutex> lock(m_preloadMutex);
			m_preloadCv.wait(lock, [&]() {
				return m_preloadCancel ||
				       !m_priorityPreloadQueue.empty() ||
				       (!m_startupPreloadQueue.empty() && (m_preloadBytes < MAX_PRELOAD_BYTES));
			});
			if(m_preloadCancel) break;

			if(!m_priorityPreloadQueue.empty())
			{
				job = std::move(m_priorityPreloadQueue.front());
				m_priorityPreloadQueue.pop_front();
				hasJob = true;
			}
			else if(!m_startupPreloadQueue.empty() && (m_preloadBytes < MAX_PRELOAD_BYTES))
			{
				job = std::move(m_startupPreloadQueue.front());
				m_startupPreloadQueue.pop_front();
				hasJob = true;
			}

			if(hasJob)
			{
				auto& loadedMap = job.isMaterial ? m_preloadedMaterials : m_preloadedAlbedos;
				auto& failedSet = job.isMaterial ? m_failedMaterialHashes : m_failedAlbedoHashes;
				if((loadedMap.find(job.hash) != loadedMap.end()) || (failedSet.find(job.hash) != failedSet.end()))
				{
					auto& queuedSet = job.isMaterial ? m_queuedMaterialHashes : m_queuedAlbedoHashes;
					queuedSet.erase(job.hash);
					continue;
				}
			}
		}

		if(!hasJob) continue;

		auto img = std::make_shared<PRELOADED_IMAGE>();
		const bool ok = DecodeImageFileToRgba(job.path, !job.isMaterial, MAX_REPLACEMENT_TEX_DIM, img->width, img->height, img->rgba);

		{
			std::lock_guard<std::mutex> lock(m_preloadMutex);
			auto& queuedSet = job.isMaterial ? m_queuedMaterialHashes : m_queuedAlbedoHashes;
			queuedSet.erase(job.hash);
			if(m_preloadCancel) break;

			if(ok)
			{
				auto& loadedMap = job.isMaterial ? m_preloadedMaterials : m_preloadedAlbedos;
				if(loadedMap.find(job.hash) == loadedMap.end())
				{
					m_preloadBytes += img->rgba.size();
					loadedMap.emplace(job.hash, std::move(img));
				}
			}
			else
			{
				auto& failedSet = job.isMaterial ? m_failedMaterialHashes : m_failedAlbedoHashes;
				failedSet.insert(job.hash);
			}
			m_preloadReadyGen.fetch_add(1, std::memory_order_release);
		}
	}
}

uint64 CTextureCache::ComputeDeterministicReplacementHash(const TEXTURE_REQUEST& req, uint64 texContentHash, uint8 texCsa, uint8 clutPsm) const
{
	uint64 texDetHash = m_pageState->blockUploadHash[req.texBufAddr >> 8];
	if(texDetHash == 0)
	{
		texDetHash = texContentHash;
	}
	uint64 clutDetHash = 0;
	if(req.isIndexed && (req.clutBufPtr < CGSHandler::RAMSIZE))
	{
		clutDetHash = m_pageState->blockUploadHash[req.clutBufPtr >> 8];
	}
	const uint64 meta =
	    (static_cast<uint64>(req.texWidth) << 48) ^
	    (static_cast<uint64>(req.texHeight) << 32) ^
	    (static_cast<uint64>(req.texPsm) << 16) ^
	    (static_cast<uint64>(texCsa) << 8) ^
	    static_cast<uint64>(clutPsm);
	return SplitMix64(texDetHash ^ SplitMix64(clutDetHash ^ meta));
}

bool CTextureCache::UploadRgbaImage(const PRELOADED_IMAGE& img, uint32 currentFrame, GPU_IMAGE& outImage)
{
	const uint32 w = img.width;
	const uint32 h = img.height;
	const VkDeviceSize byteSize = static_cast<VkDeviceSize>(img.rgba.size());
	if((w < 8) || (h < 8) || (byteSize != static_cast<VkDeviceSize>(w) * h * 4))
	{
		return false;
	}

	auto stagingBuffer = Framework::Vulkan::CBuffer(
	    m_context->device,
	    m_context->physicalDeviceMemoryProperties,
	    VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
	    VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
	    byteSize);

	void* mapped = nullptr;
	auto res = m_context->device.vkMapMemory(m_context->device, stagingBuffer.GetMemory(), 0, byteSize, 0, &mapped);
	if(res != VK_SUCCESS || !mapped)
	{
		return false;
	}
	std::memcpy(mapped, img.rgba.data(), static_cast<size_t>(byteSize));
	m_context->device.vkUnmapMemory(m_context->device, stagingBuffer.GetMemory());

	outImage = CreateTextureImage(w, h);
	auto commandBuffer = m_frameCommandBuffer->GetCommandBuffer();

	{
		auto imgBarrier = Framework::Vulkan::ImageMemoryBarrier();
		imgBarrier.image = outImage.image;
		imgBarrier.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
		imgBarrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
		imgBarrier.srcAccessMask = 0;
		imgBarrier.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
		imgBarrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
		imgBarrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
		imgBarrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, outImage.mipLevels, 0, 1};
		m_context->device.vkCmdPipelineBarrier(
		    commandBuffer,
		    VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
		    VK_PIPELINE_STAGE_TRANSFER_BIT,
		    0, 0, nullptr, 0, nullptr, 1, &imgBarrier);
	}

	{
		VkBufferImageCopy copyRegion = {};
		copyRegion.bufferOffset = 0;
		copyRegion.bufferRowLength = w;
		copyRegion.bufferImageHeight = h;
		copyRegion.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
		copyRegion.imageOffset = {0, 0, 0};
		copyRegion.imageExtent = {w, h, 1};
		m_context->device.vkCmdCopyBufferToImage(commandBuffer, stagingBuffer, outImage.image,
		                                         VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copyRegion);
	}

	RecordMipmapChain(commandBuffer, outImage);
	m_retired[currentFrame].stagingBuffers.push_back(std::move(stagingBuffer));
	return true;
}

bool CTextureCache::TryLoadImageFile(const fs::path& path, bool convertPs2Alpha, uint32 currentFrame, GPU_IMAGE& outImage)
{
	PRELOADED_IMAGE decoded;
	if(!DecodeImageFileToRgba(path, convertPs2Alpha, MAX_REPLACEMENT_TEX_DIM, decoded.width, decoded.height, decoded.rgba))
	{
		return false;
	}
	return UploadRgbaImage(decoded, currentFrame, outImage);
}

bool CTextureCache::TryLoadReplacementTexture(uint64 hash, uint32 currentFrame, GPU_IMAGE& outImage, bool* outPending)
{
	if(outPending) *outPending = false;
	auto it = m_replacementPaths.find(hash);
	if(it == m_replacementPaths.end()) return false;

	std::shared_ptr<PRELOADED_IMAGE> preloaded;
	{
		std::lock_guard<std::mutex> lock(m_preloadMutex);
		auto preIt = m_preloadedAlbedos.find(hash);
		if(preIt != m_preloadedAlbedos.end())
		{
			preloaded = preIt->second;
			if(m_preloadBytes > (MAX_PRELOAD_BYTES * 3) / 4)
			{
				m_preloadBytes -= preloaded->rgba.size();
				m_preloadedAlbedos.erase(preIt);
				m_preloadCv.notify_one();
			}
		}
		else if(m_failedAlbedoHashes.find(hash) != m_failedAlbedoHashes.end())
		{
			return false;
		}
		else if(m_preloadThread.joinable())
		{
			QueuePriorityPreload(hash, it->second, false);
			if(outPending) *outPending = true;
			return false;
		}
	}

	if(preloaded)
	{
		return UploadRgbaImage(*preloaded, currentFrame, outImage);
	}
	return TryLoadImageFile(it->second, true, currentFrame, outImage);
}

bool CTextureCache::TryLoadMaterialMap(uint64 hash, uint32 currentFrame, GPU_IMAGE& outImage, bool* outPending)
{
	if(outPending) *outPending = false;
	auto it = m_materialPaths.find(hash);
	if(it == m_materialPaths.end()) return false;

	std::shared_ptr<PRELOADED_IMAGE> preloaded;
	{
		std::lock_guard<std::mutex> lock(m_preloadMutex);
		auto preIt = m_preloadedMaterials.find(hash);
		if(preIt != m_preloadedMaterials.end())
		{
			preloaded = preIt->second;
			if(m_preloadBytes > (MAX_PRELOAD_BYTES * 3) / 4)
			{
				m_preloadBytes -= preloaded->rgba.size();
				m_preloadedMaterials.erase(preIt);
				m_preloadCv.notify_one();
			}
		}
		else if(m_failedMaterialHashes.find(hash) != m_failedMaterialHashes.end())
		{
			return false;
		}
		else if(m_preloadThread.joinable())
		{
			QueuePriorityPreload(hash, it->second, true);
			if(outPending) *outPending = true;
			return false;
		}
	}

	if(preloaded)
	{
		return UploadRgbaImage(*preloaded, currentFrame, outImage);
	}
	return TryLoadImageFile(it->second, false, currentFrame, outImage);
}

void CTextureCache::DumpDecodedTexture(uint32 width, uint32 height)
{
	const VkDeviceSize byteSize = static_cast<VkDeviceSize>(width) * height * 4;
	auto readback = Framework::Vulkan::CBuffer(
	    m_context->device,
	    m_context->physicalDeviceMemoryProperties,
	    VK_BUFFER_USAGE_TRANSFER_DST_BIT,
	    VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
	    byteSize);

	auto commandBuffer = m_frameCommandBuffer->GetCommandBuffer();
	{
		auto memBarrier = Framework::Vulkan::MemoryBarrier();
		memBarrier.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_READ_BIT;
		memBarrier.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
		m_context->device.vkCmdPipelineBarrier(
		    commandBuffer,
		    VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,
		    VK_PIPELINE_STAGE_TRANSFER_BIT,
		    0, 1, &memBarrier, 0, nullptr, 0, nullptr);
	}

	VkBufferCopy copyRegion = {};
	copyRegion.srcOffset = 0;
	copyRegion.dstOffset = 0;
	copyRegion.size = byteSize;
	m_context->device.vkCmdCopyBuffer(commandBuffer, m_decodeStagingBuffer, readback, 1, &copyRegion);

	m_frameCommandBuffer->Flush();
	m_context->device.vkQueueWaitIdle(m_context->queue);

	void* mapped = nullptr;
	if(m_context->device.vkMapMemory(m_context->device, readback.GetMemory(), 0, byteSize, 0, &mapped) == VK_SUCCESS && mapped)
	{
		const uint8* src = reinterpret_cast<const uint8*>(mapped);
		const uint64 pixelHash = ComputePixelHashCpu(src, width, height);
		if(!m_dumpedHashes.insert(pixelHash).second)
		{
			m_context->device.vkUnmapMemory(m_context->device, readback.GetMemory());
			return;
		}
		std::vector<uint8> rgba(static_cast<size_t>(byteSize));
		for(size_t i = 0; i < static_cast<size_t>(width) * height; i++)
		{
			rgba[i * 4 + 0] = src[i * 4 + 0];
			rgba[i * 4 + 1] = src[i * 4 + 1];
			rgba[i * 4 + 2] = src[i * 4 + 2];
			// Expand PS2 GS alpha [0..128] -> standard PNG alpha [0..255]
			const uint32 a = static_cast<uint32>(src[i * 4 + 3]) * 2u;
			rgba[i * 4 + 3] = static_cast<uint8>(std::min<uint32>(255u, a));
		}
		m_context->device.vkUnmapMemory(m_context->device, readback.GetMemory());

		char nameBuf[64];
		std::snprintf(nameBuf, sizeof(nameBuf), "%016llx_%ux%u.png",
		              static_cast<unsigned long long>(pixelHash), width, height);
		WriteRgbaPng(m_dumpDir / nameBuf, rgba.data(), width, height);
	}
}

VkDescriptorSet CTextureCache::GetOrCreateTexture(const TEXTURE_REQUEST& req, const std::function<void()>& flushRenderPass, bool* outHasMaterial)
{
	if(outHasMaterial) *outHasMaterial = false;
	if(req.texWidth < 8 || req.texHeight < 8 || req.texWidth > MAX_TEX_DIM || req.texHeight > MAX_TEX_DIM)
	{
		return VK_NULL_HANDLE;
	}
	if(req.texBufWidth == 0 || req.texBufAddr >= CGSHandler::RAMSIZE)
	{
		return VK_NULL_HANDLE;
	}

	// Compute VRAM pages covered by texel data
	const auto pageSize = CGsPixelFormats::GetPsmPageSize(req.texPsm);
	const uint32 pageCountX = (req.texBufWidth + pageSize.first - 1) / pageSize.first;
	const uint32 pageCountY = (req.texHeight + pageSize.second - 1) / pageSize.second;
	const uint32 texByteSize = pageCountX * pageCountY * CGsPixelFormats::PAGESIZE;
	if(texByteSize == 0 || (req.texBufAddr + texByteSize) > CGSHandler::RAMSIZE)
	{
		return VK_NULL_HANDLE;
	}

	const uint32 texFirstPage = req.texBufAddr / CGsPixelFormats::PAGESIZE;
	const uint32 texLastPage = (req.texBufAddr + texByteSize - 1) / CGsPixelFormats::PAGESIZE;
	const uint32 texPageCount = texLastPage - texFirstPage + 1;

	const bool texUsesHigh8 = !CGsPixelFormats::IsPsm24Bits(req.texPsm);
	const bool texUsesLow24 = !CGsPixelFormats::IsPsmUpperByte(req.texPsm);
	if(AnyPageIsRenderTarget(texFirstPage, texPageCount, texUsesLow24, texUsesHigh8))
	{
		return VK_NULL_HANDLE;
	}

	uint64 clutContentHash = 0;
	if(req.isIndexed)
	{
		if(req.clutBufPtr >= CGSHandler::RAMSIZE)
		{
			return VK_NULL_HANDLE;
		}
		// CSM1 CLUT is at most 256 * 4 = 1024 bytes (16x16 PSMCT32), can straddle at most 2 pages
		const uint32 clutByteSize = CGsPixelFormats::IsPsmIDTEX8(req.texPsm) ? 1024u : 256u;
		const uint32 clutEnd = std::min<uint32>(CGSHandler::RAMSIZE, req.clutBufPtr + clutByteSize);
		const uint32 clutFirstPage = req.clutBufPtr / CGsPixelFormats::PAGESIZE;
		const uint32 clutLastPage = (clutEnd - 1) / CGsPixelFormats::PAGESIZE;
		const uint32 clutPageCount = clutLastPage - clutFirstPage + 1;
		const bool clutUsesHigh8 = !CGsPixelFormats::IsPsm24Bits(req.clutPsm);
		if(AnyPageIsRenderTarget(clutFirstPage, clutPageCount, true, clutUsesHigh8))
		{
			return VK_NULL_HANDLE;
		}
		clutContentHash = ComputeContentHash(clutFirstPage, clutPageCount, true, clutUsesHigh8);
	}

	const uint64 texContentHash = ComputeContentHash(texFirstPage, texPageCount, texUsesLow24, texUsesHigh8);

	// Build content-based cache key (survives per-frame EE->GS texture re-streaming into the same VRAM slot!)
	TEXTURE_KEY key;
	key.texContentHash = texContentHash;
	key.clutContentHash = clutContentHash;
	key.texBufWidth = req.texBufWidth;
	key.texWidth = static_cast<uint16>(req.texWidth);
	key.texHeight = static_cast<uint16>(req.texHeight);
	key.texPsm = static_cast<uint8>(req.texPsm);
	key.clutPsm = req.isIndexed ? static_cast<uint8>(req.clutPsm) : 0;
	key.texCsa = (req.isIndexed && !CGsPixelFormats::IsPsmIDTEX8(req.texPsm)) ? static_cast<uint8>(req.texCsa) : 0;
	const bool needsExpand = req.texHasAlpha && RequiresAlphaExpansion(req.texPsm, req.clutPsm);
	key.expandFlags = needsExpand ? static_cast<uint8>(1u | (req.texBlackIsTransparent ? 2u : 0u)) : 0u;
	key.texA0 = needsExpand ? static_cast<uint8>(req.texA0) : 0u;
	key.texA1 = needsExpand ? static_cast<uint8>(req.texA1) : 0u;
	key.clutKey = req.isIndexed ? req.clutKey : 0ULL;

	const uint32 currentFrame = m_frameCommandBuffer->GetCurrentFrame();
	const uint32 samplerIdx = (req.linearFilter ? 4u : 0u) | (req.clampU ? 2u : 0u) | (req.clampV ? 1u : 0u);

	auto it = m_entries.find(key);
	if(it != m_entries.end())
	{
		auto& entry = it->second;
		entry.lastUsedSerial = m_frameSerial;
		if(entry.pendingAsyncUpgrade)
		{
			const uint64 curGen = m_preloadReadyGen.load(std::memory_order_acquire);
			if(curGen != entry.checkedPreloadGen)
			{
				entry.checkedPreloadGen = curGen;
				bool upgradeReady = false;
				{
					std::lock_guard<std::mutex> lock(m_preloadMutex);
					const uint64 h = entry.replacementHash;
					const bool needAlb = (m_replacementPaths.find(h) != m_replacementPaths.end());
					const bool needMat = (m_materialPaths.find(h) != m_materialPaths.end());
					const bool albDone = !needAlb || (m_preloadedAlbedos.find(h) != m_preloadedAlbedos.end()) || (m_failedAlbedoHashes.find(h) != m_failedAlbedoHashes.end());
					const bool matDone = !needMat || (m_preloadedMaterials.find(h) != m_preloadedMaterials.end()) || (m_failedMaterialHashes.find(h) != m_failedMaterialHashes.end());
					upgradeReady = albDone && matDone;
				}
				if(upgradeReady)
				{
					flushRenderPass();
					const uint64 h = entry.replacementHash;
					RetireEntryResources(entry, currentFrame);
					bool albPending = false;
					bool matPending = false;
					const bool rep = TryLoadReplacementTexture(h, currentFrame, entry.gpuImage, &albPending);
					TryLoadMaterialMap(h, currentFrame, entry.matImage, &matPending);
					if(!rep)
					{
						entry.gpuImage = CreateTextureImage(req.texWidth, req.texHeight);
						RecordDecodeAndMipmap(req, entry.gpuImage);
					}
					m_cacheVramBytes += static_cast<size_t>(entry.gpuImage.vramBytes + entry.matImage.vramBytes);
					entry.pendingAsyncUpgrade = albPending || matPending;
					while((m_entries.size() > 1) && (m_cacheVramBytes > MAX_CACHE_VRAM_BYTES))
					{
						EvictOldestEntry(currentFrame, &entry);
					}
				}
			}
		}
		if(outHasMaterial) *outHasMaterial = (entry.matImage.image != VK_NULL_HANDLE);
		return AcquireDrawDescriptorSet(entry, req.fbFormat, req.depthFormat, samplerIdx);
	}

	// Guard against true streaming FMV/animated textures (brand-new unique content hashes every frame at the same slot).
	// Note: static textures re-streamed into the same slot will HIT m_entries above and bypass this guard completely!
	const uint64 slotKey = (static_cast<uint64>(req.texBufAddr) << 32) |
	                       (static_cast<uint64>(req.texWidth) << 16) |
	                       static_cast<uint64>(req.texHeight);
	auto& tracker = m_streamTrackers[slotKey];
	if(m_frameSerial < tracker.cooldownUntilSerial)
	{
		if(m_frameSerial != tracker.lastMissSerial)
		{
			tracker.lastMissSerial = m_frameSerial;
			tracker.cooldownUntilSerial = m_frameSerial + 90;
		}
		return VK_NULL_HANDLE;
	}
	if((tracker.lastMissSerial != 0) && ((m_frameSerial - tracker.lastMissSerial) <= 2))
	{
		tracker.recentUniqueMisses++;
		// Allow up to 16 distinct static textures to populate a shared scratch slot before flagging as FMV stream
		if(tracker.recentUniqueMisses >= 16)
		{
			tracker.cooldownUntilSerial = m_frameSerial + 90;
			tracker.recentUniqueMisses = 0;
			tracker.lastMissSerial = m_frameSerial;
			return VK_NULL_HANDLE;
		}
	}
	else
	{
		tracker.recentUniqueMisses = 0;
	}
	tracker.lastMissSerial = m_frameSerial;

	// Cache miss: evict oldest entries while over slot count or VRAM budget, then create new VkImage
	while(!m_entries.empty() && ((m_entries.size() >= MAX_CACHE_ENTRIES) || (m_cacheVramBytes >= MAX_CACHE_VRAM_BYTES)))
	{
		EvictOldestEntry(currentFrame);
	}

	flushRenderPass();

	CACHE_ENTRY newEntry;
	newEntry.lastUsedSerial = m_frameSerial;
	newEntry.gpuImage = CreateTextureImage(req.texWidth, req.texHeight);
	RecordDecodeAndMipmap(req, newEntry.gpuImage);

	const bool useReplacements = m_replacementsEnabled && (!m_replacementPaths.empty() || !m_materialPaths.empty());
	if(useReplacements && (m_hashPipeline != VK_NULL_HANDLE) && (m_hashReadbackMapped != nullptr))
	{
		auto& hashJobs = m_retired[currentFrame].hashJobs;
		if(hashJobs.size() < HASH_SLOTS_PER_FRAME)
		{
			const uint32 slot = currentFrame * HASH_SLOTS_PER_FRAME + static_cast<uint32>(hashJobs.size());
			RecordGpuPixelHash(req.texWidth, req.texHeight, slot);
			hashJobs.push_back({key, slot, req.texWidth, req.texHeight});
		}
	}

	if(m_dumpEnabled)
	{
		DumpDecodedTexture(req.texWidth, req.texHeight);
	}

	m_cacheVramBytes += static_cast<size_t>(newEntry.gpuImage.vramBytes + newEntry.matImage.vramBytes);
	auto [insertedIt, inserted] = m_entries.emplace(key, std::move(newEntry));
	if(outHasMaterial) *outHasMaterial = (insertedIt->second.matImage.image != VK_NULL_HANDLE);
	return AcquireDrawDescriptorSet(insertedIt->second, req.fbFormat, req.depthFormat, samplerIdx);
}
