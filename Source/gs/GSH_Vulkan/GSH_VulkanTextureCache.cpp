#include "GSH_VulkanTextureCache.h"
#include "GSH_VulkanDrawUtils.h"
#include "GSH_VulkanMemoryUtils.h"
#include "MemStream.h"
#include "string_format.h"
#include "vulkan/StructDefs.h"
#include "vulkan/Utils.h"
#include "nuanceur/Builder.h"
#include "nuanceur/generators/SpirvShaderGenerator.h"
#include <algorithm>
#include <cstring>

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
}

CTextureCache::~CTextureCache()
{
	for(auto& pair : m_entries)
	{
		DestroyGpuImage(pair.second.gpuImage);
	}
	m_entries.clear();

	for(uint32 i = 0; i < CFrameCommandBuffer::MAX_FRAMES; i++)
	{
		for(auto& img : m_retired[i].images)
		{
			DestroyGpuImage(img);
		}
		m_retired[i].images.clear();
		m_retired[i].descSets.clear();
	}
	m_freeDrawDescSets.clear();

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
	VkDescriptorSetLayoutBinding bindings[5] = {};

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

	auto layoutInfo = Framework::Vulkan::DescriptorSetLayoutCreateInfo();
	layoutInfo.bindingCount = 5;
	layoutInfo.pBindings = bindings;

	auto result = m_context->device.vkCreateDescriptorSetLayout(m_context->device, &layoutInfo, nullptr, &m_drawDescSetLayout);
	CHECKVULKANERROR(result);

	static constexpr uint32 MAX_DRAW_DESC_SETS = 2048;
	VkDescriptorPoolSize poolSizes[3] = {};
	poolSizes[0].type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
	poolSizes[0].descriptorCount = MAX_DRAW_DESC_SETS * 2;
	poolSizes[1].type = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
	poolSizes[1].descriptorCount = MAX_DRAW_DESC_SETS * 2;
	poolSizes[2].type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
	poolSizes[2].descriptorCount = MAX_DRAW_DESC_SETS;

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

void CTextureCache::OnBeginFrame()
{
	const uint32 currentFrame = m_frameCommandBuffer->GetCurrentFrame();
	CollectRetiredForFrame(currentFrame);
}

void CTextureCache::PreFlushFrameCommandBuffer()
{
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
	if(entry.gpuImage.image != VK_NULL_HANDLE)
	{
		retired.images.push_back(entry.gpuImage);
		entry.gpuImage = GPU_IMAGE{};
	}
	for(const auto& pair : entry.drawDescSets)
	{
		if(pair.second != VK_NULL_HANDLE)
		{
			retired.descSets.push_back(pair.second);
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
}

void CTextureCache::EvictOldestEntry(uint32 currentFrame)
{
	if(m_entries.empty()) return;
	auto oldestIt = m_entries.begin();
	for(auto it = m_entries.begin(); it != m_entries.end(); ++it)
	{
		if(it->second.lastUsedSerial < oldestIt->second.lastUsedSerial)
		{
			oldestIt = it;
		}
	}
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

	VkDescriptorSet descSet = VK_NULL_HANDLE;
	if(!m_freeDrawDescSets.empty())
	{
		descSet = m_freeDrawDescSets.back();
		m_freeDrawDescSets.pop_back();
	}
	else
	{
		auto allocInfo = Framework::Vulkan::DescriptorSetAllocateInfo();
		allocInfo.descriptorPool = m_drawDescPool;
		allocInfo.descriptorSetCount = 1;
		allocInfo.pSetLayouts = &m_drawDescSetLayout;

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

	VkWriteDescriptorSet writes[5] = {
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

	m_context->device.vkUpdateDescriptorSets(m_context->device, 5, writes, 0, nullptr);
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
		barrier.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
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

	// 5. Generate hardware mipmap chain via linear blit
	int32 mipW = static_cast<int32>(req.texWidth);
	int32 mipH = static_cast<int32>(req.texHeight);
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

	m_context->annotations.PopCommandLabel(commandBuffer);
}

VkDescriptorSet CTextureCache::GetOrCreateTexture(const TEXTURE_REQUEST& req, const std::function<void()>& flushRenderPass)
{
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
		it->second.lastUsedSerial = m_frameSerial;
		return AcquireDrawDescriptorSet(it->second, req.fbFormat, req.depthFormat, samplerIdx);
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

	// Cache miss: evict oldest if full, create new VkImage, decode & mipmap
	if(m_entries.size() >= MAX_CACHE_ENTRIES)
	{
		EvictOldestEntry(currentFrame);
	}

	flushRenderPass();

	CACHE_ENTRY newEntry;
	newEntry.gpuImage = CreateTextureImage(req.texWidth, req.texHeight);
	newEntry.lastUsedSerial = m_frameSerial;

	RecordDecodeAndMipmap(req, newEntry.gpuImage);

	auto [insertedIt, inserted] = m_entries.emplace(key, std::move(newEntry));
	return AcquireDrawDescriptorSet(insertedIt->second, req.fbFormat, req.depthFormat, samplerIdx);
}
