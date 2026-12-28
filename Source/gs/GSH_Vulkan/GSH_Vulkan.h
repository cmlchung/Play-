#pragma once

#include "vulkan/VulkanDef.h"
#include "vulkan/Instance.h"
#include "vulkan/Image.h"
#include "GSH_VulkanContext.h"
#include "GSH_VulkanFrameCommandBuffer.h"
#include "GSH_VulkanClutLoad.h"
#include "GSH_VulkanDraw.h"
#include "GSH_VulkanPresent.h"
#include "GSH_VulkanTextureCache.h"
#include "GSH_VulkanTransferHost.h"
#include "GSH_VulkanTransferLocal.h"
#include <vector>
#include <map>
#include <cstring>
#include "../GSHandler.h"
#include "../GsDebuggerInterface.h"
#include "../GsCachedArea.h"
#include "../GsTextureCache.h"

class CGSH_Vulkan : public CGSHandler, public CGsDebuggerInterface
{
public:
	CGSH_Vulkan();
	virtual ~CGSH_Vulkan() = default;

	static Framework::Vulkan::CInstance CreateInstance(bool);

	void SetPresentationParams(const CGSHandler::PRESENTATION_PARAMS&) override;

	void ProcessHostToLocalTransfer() override;
	void ProcessLocalToHostTransfer() override;
	void ProcessLocalToLocalTransfer() override;
	void ProcessClutTransfer(uint32, uint32) override;

	uint8* GetRam() const override;

	Framework::CBitmap GetScreenshot() override;

	//Debugger Interface
	bool GetDepthTestingEnabled() const override;
	void SetDepthTestingEnabled(bool) override;

	bool GetAlphaBlendingEnabled() const override;
	void SetAlphaBlendingEnabled(bool) override;

	bool GetAlphaTestingEnabled() const override;
	void SetAlphaTestingEnabled(bool) override;

	Framework::CBitmap GetFramebuffer(uint64) override;
	Framework::CBitmap GetDepthbuffer(uint64, uint64) override;
	Framework::CBitmap GetTexture(uint64, uint32, uint64, uint64, uint32) override;
	int GetFramebufferScale() override;

	const VERTEX* GetInputVertices() const override;

protected:
	void WriteRegisterImpl(uint8, uint64) override;
	void InitializeImpl() override;
	void ReleaseImpl() override;
	void ResetImpl() override;
	void NotifyPreferencesChangedImpl() override;
	void MarkNewFrame() override;
	void FlipImpl(const DISPLAY_INFO&) override;
	void BeginTransferWrite() override;
	void TransferWrite(const uint8*, uint32) override;
	void WriteBackMemoryCache() override;
	void SyncMemoryCache() override;
	void SyncCLUT(const TEX0&) override;

	Framework::Vulkan::CInstance m_instance;
	GSH_Vulkan::ContextPtr m_context;

private:
	struct CLUTKEY : public convertible<uint64>
	{
		uint32 idx4 : 1;
		uint32 cbp : 14;
		uint32 cpsm : 4;
		uint32 csm : 1;
		uint32 csa : 5;
		uint32 cbw : 6;
		uint32 cou : 6;
		uint32 cov : 10;
		uint32 reserved : 16;
	};
	static_assert(sizeof(CLUTKEY) == sizeof(uint64), "CLUTKEY too big for an uint64");

	enum
	{
		CLUT_CACHE_SIZE = 32,
	};

	struct REG_STATE
	{
		bool isValid = false;
		uint64 tex1 = 0;
		uint64 miptbp1 = 0;
		uint64 miptbp2 = 0;
	};

	struct LOCAL_TO_HOST_XFER_HISTORY
	{
		static constexpr int MAX_FRAME_COUNT = 16;
		static constexpr int RECURRING_THRESHOLD = 4;

		std::array<bool, MAX_FRAME_COUNT> used = {};
		int frameCount = 0;

		void Advance()
		{
			frameCount++;
			if(frameCount == MAX_FRAME_COUNT)
			{
				memmove(used.data(), used.data() + 1, sizeof(bool) * MAX_FRAME_COUNT - 1);
				frameCount--;
				used[frameCount] = false;
			}
		}

		void MarkUsed()
		{
			used[frameCount] = true;
		}

		bool IsRecurring() const
		{
			if(frameCount != (MAX_FRAME_COUNT - 1)) return false;
			auto result = std::count_if(std::begin(used), std::end(used), [](bool used) { return used; });
			return result >= RECURRING_THRESHOLD;
		}

		bool IsEmpty() const
		{
			if(frameCount != (MAX_FRAME_COUNT - 1)) return false;
			auto result = std::count_if(std::begin(used), std::end(used), [](bool used) { return used; });
			return result == 0;
		}
	};

	virtual void PresentBackbuffer() = 0;

	std::vector<VkPhysicalDevice> GetPhysicalDevices();
	uint32 GetPhysicalDeviceIndex(const std::vector<VkPhysicalDevice>&) const;
	std::vector<uint32_t> GetRenderQueueFamilies(VkPhysicalDevice);
	std::vector<VkSurfaceFormatKHR> GetDeviceSurfaceFormats(VkPhysicalDevice);

	void CreateDevice(VkPhysicalDevice);
	void CreateDescriptorPool();
	void CreateMemoryBuffer();
	void CreateClutBuffer();
	void CreatePipelineObjects();
	void CreateMemorySyncPipelines();
	void DestroyMemorySyncPipelines();
	GS_RESOLUTION_SCALE GetDesiredResolutionScale() const;
	void UploadMemoryCacheToAllPlanes();
	void DownloadMemoryCacheFromPlane0();
	void RecreateResolutionResources(GS_RESOLUTION_SCALE);

	void ProcessPrim(uint64);
	void VertexKick(uint8, uint64);
	void SetRenderingContext(uint64);

	void Prim_Point();
	void Prim_Line();
	void Prim_Triangle();
	void Prim_Sprite();

	int32 FindCachedClut(const CLUTKEY&) const;
	void ClearClutCache();
	void CheckSpriteCachedClutInvalidation(const CGsSpriteRect&);
	static CLUTKEY MakeCachedClutKey(const TEX0&, const TEXCLUT&);

	Framework::CBitmap GetFramebufferImpl(uint64);
	Framework::CBitmap GetDepthbufferImpl(uint64, uint64);
	Framework::CBitmap GetTextureImpl(uint64, uint32, uint64, uint64, uint32);

	template <typename PixelIndexor, uint32 mask = ~0U>
	static Framework::CBitmap ReadImage32(uint8* ram, uint32 bufferPtr, uint32 bufferWidth, uint32 width, uint32 height)
	{
		auto bitmap = Framework::CBitmap(width, height, 32);
		auto bitmapPixels = reinterpret_cast<uint32*>(bitmap.GetPixels());
		PixelIndexor indexor(ram, bufferPtr, bufferWidth);
		for(unsigned int y = 0; y < height; y++)
		{
			for(unsigned int x = 0; x < width; x++)
			{
				uint32 pixel = indexor.GetPixel(x, y) & mask;
				uint32 r = (pixel & 0x000000FF) >> 0;
				uint32 g = (pixel & 0x0000FF00) >> 8;
				uint32 b = (pixel & 0x00FF0000) >> 16;
				uint32 a = (pixel & 0xFF000000) >> 24;
				(*bitmapPixels) = b | (g << 8) | (r << 16) | (a << 24);
				bitmapPixels++;
			}
		}
		return bitmap;
	}

	template <typename PixelIndexor>
	static Framework::CBitmap ReadImage16(uint8* ram, uint32 bufferPtr, uint32 bufferWidth, uint32 width, uint32 height)
	{
		auto bitmap = Framework::CBitmap(width, height, 32);
		auto bitmapPixels = reinterpret_cast<uint32*>(bitmap.GetPixels());
		PixelIndexor indexor(ram, bufferPtr, bufferWidth);
		for(unsigned int y = 0; y < height; y++)
		{
			for(unsigned int x = 0; x < width; x++)
			{
				uint16 pixel = indexor.GetPixel(x, y);
				uint32 r = ((pixel & 0x001F) >> 0) << 3;
				uint32 g = ((pixel & 0x03E0) >> 5) << 3;
				uint32 b = ((pixel & 0x7C00) >> 10) << 3;
				uint32 a = (((pixel & 0x8000) >> 15) != 0) ? 0xFF : 0;
				(*bitmapPixels) = b | (g << 8) | (r << 16) | (a << 24);
				bitmapPixels++;
			}
		}
		return bitmap;
	}

	template <typename PixelIndexor>
	static Framework::CBitmap ReadImage8(uint8* ram, uint32 bufferPtr, uint32 bufferWidth, uint32 width, uint32 height)
	{
		auto bitmap = Framework::CBitmap(width, height, 8);
		auto bitmapPixels = reinterpret_cast<uint8*>(bitmap.GetPixels());
		PixelIndexor indexor(ram, bufferPtr, bufferWidth);
		for(unsigned int y = 0; y < height; y++)
		{
			for(unsigned int x = 0; x < width; x++)
			{
				uint8 pixel = indexor.GetPixel(x, y);
				(*bitmapPixels) = pixel;
				bitmapPixels++;
			}
		}
		return bitmap;
	}

	GSH_Vulkan::FrameCommandBufferPtr m_frameCommandBuffer;
	GSH_Vulkan::ClutLoadPtr m_clutLoad;
	GSH_Vulkan::DrawPtr m_draw;
	GSH_Vulkan::PresentPtr m_present;
	GSH_Vulkan::TextureCachePtr m_textureCache;
	GSH_Vulkan::TransferHostPtr m_transferHost;
	GSH_Vulkan::TransferLocalPtr m_transferLocal;

	VkDescriptorSetLayout m_memorySyncDescSetLayout = VK_NULL_HANDLE;
	VkPipelineLayout m_memorySyncPipelineLayout = VK_NULL_HANDLE;
	VkPipeline m_expandMemoryPipeline = VK_NULL_HANDLE;
	VkPipeline m_extractMemoryPipeline = VK_NULL_HANDLE;
	VkDescriptorSet m_memorySyncDescSet = VK_NULL_HANDLE;

	uint8* m_memoryCache = nullptr;

	//Draw context
	VERTEX m_vtxBuffer[3];
	uint32 m_vtxCount = 0;
	bool m_pendingPrim = false;
	uint64 m_pendingPrimValue = 0;
	uint32 m_primitiveType = 0;
	PRMODE m_primitiveMode;
	REG_STATE m_regState;
	uint32 m_fbBasePtr = 0;
	float m_primOfsX = 0;
	float m_primOfsY = 0;
	uint32 m_texWidth = 0;
	uint32 m_texHeight = 0;
	CLUTKEY m_clutStates[CLUT_CACHE_SIZE];
	uint32 m_nextClutCacheIndex = 0;
	uint32 m_lastClutFillCacheIndex = -1;
	uint32 m_lastClutFillPointer = 0;
	bool m_activeClutValid = false;
	CLUTKEY m_activeClutKey;
	uint32 m_activeClutBufPtr = 0;
	uint32 m_activeClutBufferOffset = 0;
	GSH_Vulkan::CTextureCache::VRAM_PAGE_STATE m_vramPageState;

	// Fast-path caches to avoid per-triangle work in SetRenderingContext
	struct LAST_FB_NOTIFY
	{
		uint32 addr = ~0u;
		uint32 width = 0;
		uint32 height = 0;
		uint32 psm = ~0u;
		uint64 hostGen = ~0ULL;
	};
	LAST_FB_NOTIFY m_lastFbNotify;
	LAST_FB_NOTIFY m_lastDepthNotify;

	struct LAST_HW_TEX_LOOKUP
	{
		bool valid = false;
		uint64 tex0 = 0;
		uint64 tex1 = 0;
		uint64 clamp = 0;
		uint64 texA = 0;
		uint32 fbFormat = 0;
		uint32 depthFormat = 0;
		bool needsTextureCopy = false;
		bool clutValid = false;
		uint64 clutKey = 0;
		uint32 clutOffset = 0;
		uint64 vramWriteGen = ~0ULL;
		VkDescriptorSet descSet = VK_NULL_HANDLE;
		uint32 regionClampU = 0;
		uint32 regionClampV = 0;
		bool hasMaterial = false;
	};
	LAST_HW_TEX_LOOKUP m_lastHwTexLookup;

	std::vector<uint8> m_xferBuffer;
	std::map<uint64, LOCAL_TO_HOST_XFER_HISTORY> m_xferHistory;

	//Optimization for Virtua Fighter 2, Sega Rally 95
	float m_lastLineU = 0;
	float m_lastLineV = 0;
	float m_clutLineU = 0;
	float m_clutLineV = 0;

	bool m_depthTestingEnabled = true;
	bool m_alphaBlendingEnabled = true;
	bool m_alphaTestingEnabled = true;

	Framework::Vulkan::CImage m_swizzleTablePSMCT32;
	Framework::Vulkan::CImage m_swizzleTablePSMCT16;
	Framework::Vulkan::CImage m_swizzleTablePSMCT16S;
	Framework::Vulkan::CImage m_swizzleTablePSMT8;
	Framework::Vulkan::CImage m_swizzleTablePSMT4;
	Framework::Vulkan::CImage m_swizzleTablePSMZ32;
	Framework::Vulkan::CImage m_swizzleTablePSMZ16;
	Framework::Vulkan::CImage m_swizzleTablePSMZ16S;
};
