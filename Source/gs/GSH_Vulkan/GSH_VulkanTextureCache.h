#pragma once

#include <array>
#include <atomic>
#include <condition_variable>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#include "filesystem_def.h"
#include "Convertible.h"
#include "GSH_VulkanContext.h"
#include "GSH_VulkanFrameCommandBuffer.h"
#include "GSH_VulkanPipelineCache.h"
#include "vulkan/Buffer.h"
#include "vulkan/ShaderModule.h"
#include "../GSHandler.h"
#include "../GsPixelFormats.h"

namespace GSH_Vulkan
{
	class CTextureCache : public IFrameCommandBufferWriter
	{
	public:
		static constexpr uint32 NUM_VRAM_PAGES = CGSHandler::RAMSIZE / CGsPixelFormats::PAGESIZE;
		static constexpr uint32 NUM_VRAM_BLOCKS = CGSHandler::RAMSIZE / 256;
		static constexpr uint32 MAX_CACHE_ENTRIES = 256;
#ifdef __ANDROID__
		static constexpr size_t MAX_CACHE_VRAM_BYTES = 256ULL * 1024 * 1024;
#else
		static constexpr size_t MAX_CACHE_VRAM_BYTES = 512ULL * 1024 * 1024;
#endif
		static constexpr uint32 MAX_TEX_DIM = 1024;
		static constexpr uint32 MAX_REPLACEMENT_TEX_DIM = 4096;
		static constexpr uint32 HASH_LANES = 256;
		static constexpr uint32 HASH_SLOTS_PER_FRAME = 256;
		static constexpr uint32 DRAW_DESC_BINDING_HW_TEXTURE = 7;
		static constexpr uint32 DRAW_DESC_BINDING_HW_MATERIAL = 8;

		struct VRAM_PAGE_STATE
		{
			std::array<uint32, NUM_VRAM_PAGES> pageGenLow24;
			std::array<uint32, NUM_VRAM_PAGES> pageGenHigh8;
			std::array<uint64, NUM_VRAM_PAGES> pageHashLow24;
			std::array<uint64, NUM_VRAM_PAGES> pageHashHigh8;
			std::array<uint64, NUM_VRAM_BLOCKS> blockUploadHash;
			std::array<uint64, NUM_VRAM_PAGES / 64> pageIsRTLow24;
			std::array<uint64, NUM_VRAM_PAGES / 64> pageIsRTHigh8;
			uint64 hostTransferGen = 0;
			uint64 vramWriteGen = 0;
			uint64 reloadEpoch = 1;

			VRAM_PAGE_STATE()
			{
				Reset();
			}

			void Reset()
			{
				pageGenLow24.fill(1);
				pageGenHigh8.fill(1);
				pageHashLow24.fill(0);
				pageHashHigh8.fill(0);
				blockUploadHash.fill(0);
				pageIsRTLow24.fill(0);
				pageIsRTHigh8.fill(0);
				hostTransferGen++;
				vramWriteGen++;
				reloadEpoch++;
			}
		};

		struct TEXTURE_REQUEST
		{
			uint32 texBufAddr = 0;
			uint32 texBufWidth = 0;
			uint32 texWidth = 0;
			uint32 texHeight = 0;
			uint32 texPsm = 0;
			uint32 clutPsm = 0;
			uint32 texCsa = 0;
			uint32 texA0 = 0;
			uint32 texA1 = 0;
			bool texHasAlpha = false;
			bool texBlackIsTransparent = false;
			bool isIndexed = false;
			uint64 clutKey = 0;
			uint32 clutBufPtr = 0;
			uint32 clutBufferOffset = 0;
			bool linearFilter = false;
			bool clampU = false;
			bool clampV = false;
			uint32 fbFormat = 0;
			uint32 depthFormat = 0;
		};

		CTextureCache(const ContextPtr&, const FrameCommandBufferPtr&, VRAM_PAGE_STATE*);
		virtual ~CTextureCache();

		void NotifyHostTransfer(uint32 addr, uint32 size, uint32 dstPsm, uint32 dstBufWidth,
		                        uint32 dsax, uint32 dsay, uint32 rrw, uint32 rrh,
		                        const uint8* xferData, size_t xferSize);
		void NotifyLocalTransfer(uint32 dstAddr, uint32 dstSize, uint32 dstPsm);
		void NotifyFramebufferWrite(uint32 addr, uint32 size, bool writesLow24, bool writesHigh8);
		void NotifyMemoryReload();
		void ResetCache();
		void SetReplacementsEnabled(bool enabled);

		VkDescriptorSet GetOrCreateTexture(const TEXTURE_REQUEST& req, const std::function<void()>& flushRenderPass, bool* outHasMaterial = nullptr);

		void OnBeginFrame() override;
		void PreFlushFrameCommandBuffer() override;
		void PostFlushFrameCommandBuffer() override;

		static bool RequiresAlphaExpansion(uint32 textureFormat, uint32 clutFormat);

	private:
		typedef uint32 DecodeCapsInt;

		struct DECODE_CAPS : public convertible<DecodeCapsInt>
		{
			uint32 textureFormat : 6;
			uint32 clutFormat : 6;
			uint32 textureHasAlpha : 1;
			uint32 textureBlackIsTransparent : 1;
		};
		static_assert(sizeof(DECODE_CAPS) == sizeof(DecodeCapsInt));

		struct DECODE_PUSHCONSTANTS
		{
			uint32 texBufAddr;
			uint32 texBufWidth;
			uint32 texWidth;
			uint32 texHeight;
			uint32 texCsa;
			uint32 texA0;
			uint32 texA1;
			uint32 reserved;
		};
		static_assert(sizeof(DECODE_PUSHCONSTANTS) == 32);

		struct HASH_PUSHCONSTANTS
		{
			uint32 pixelMask;
			uint32 step;
			uint32 slotOffset;
			uint32 stepMask;
		};
		static_assert(sizeof(HASH_PUSHCONSTANTS) == 16);

		struct TEXTURE_KEY
		{
			uint64 texContentHash = 0;
			uint64 clutContentHash = 0;
			uint32 texBufWidth = 0;
			uint16 texWidth = 0;
			uint16 texHeight = 0;
			uint8 texPsm = 0;
			uint8 clutPsm = 0;
			uint8 texCsa = 0;
			uint8 expandFlags = 0;
			uint8 texA0 = 0;
			uint8 texA1 = 0;
			uint16 pad = 0;
			uint64 clutKey = 0;

			bool operator==(const TEXTURE_KEY& rhs) const
			{
				return (texContentHash == rhs.texContentHash) &&
				       (clutContentHash == rhs.clutContentHash) &&
				       (texBufWidth == rhs.texBufWidth) &&
				       (texWidth == rhs.texWidth) &&
				       (texHeight == rhs.texHeight) &&
				       (texPsm == rhs.texPsm) &&
				       (clutPsm == rhs.clutPsm) &&
				       (texCsa == rhs.texCsa) &&
				       (expandFlags == rhs.expandFlags) &&
				       (texA0 == rhs.texA0) &&
				       (texA1 == rhs.texA1) &&
				       (clutKey == rhs.clutKey);
			}
		};

		struct TEXTURE_KEY_HASH
		{
			size_t operator()(const TEXTURE_KEY& k) const
			{
				uint64 h = 14695981039346656037ULL;
				auto mix = [&](uint64 v) {
					h ^= v;
					h *= 1099511628211ULL;
				};
				mix(k.texContentHash);
				mix(k.clutContentHash);
				mix((static_cast<uint64>(k.texBufWidth) << 32) |
				    (static_cast<uint64>(k.texWidth) << 16) | k.texHeight);
				mix((static_cast<uint64>(k.texPsm) << 40) | (static_cast<uint64>(k.clutPsm) << 32) |
				    (static_cast<uint64>(k.texCsa) << 24) | (static_cast<uint64>(k.expandFlags) << 16) |
				    (static_cast<uint64>(k.texA0) << 8) | k.texA1);
				mix(k.clutKey);
				return static_cast<size_t>(h);
			}
		};

		struct DRAW_DESC_KEY
		{
			uint8 fbFormat = 0;
			uint8 depthFormat = 0;
			uint8 samplerIdx = 0;

			uint32 ToInt() const
			{
				return static_cast<uint32>(fbFormat) |
				       (static_cast<uint32>(depthFormat) << 8) |
				       (static_cast<uint32>(samplerIdx) << 16);
			}
		};

		struct GPU_IMAGE
		{
			VkImage image = VK_NULL_HANDLE;
			VkDeviceMemory memory = VK_NULL_HANDLE;
			VkImageView imageView = VK_NULL_HANDLE;
			uint32 width = 0;
			uint32 height = 0;
			uint32 mipLevels = 1;
			VkDeviceSize vramBytes = 0;
		};

		struct PENDING_HASH_JOB
		{
			TEXTURE_KEY key;
			uint32 slot = 0;
			uint32 texWidth = 0;
			uint32 texHeight = 0;
		};

		struct RETIRED_RESOURCES
		{
			std::vector<GPU_IMAGE> images;
			std::vector<VkDescriptorSet> descSets;
			std::vector<VkDescriptorSet> matDescSets;
			std::vector<Framework::Vulkan::CBuffer> stagingBuffers;
			std::vector<PENDING_HASH_JOB> hashJobs;
		};

		struct CACHE_ENTRY
		{
			GPU_IMAGE gpuImage;
			GPU_IMAGE matImage;
			uint64 lastUsedSerial = 0;
			uint64 replacementHash = 0;
			uint64 checkedPreloadGen = 0;
			bool pendingAsyncUpgrade = false;
			std::unordered_map<uint32, VkDescriptorSet> drawDescSets;
		};

		struct PRELOADED_IMAGE
		{
			uint32 width = 0;
			uint32 height = 0;
			std::vector<uint8> rgba;
		};

		struct PRELOAD_JOB
		{
			uint64 hash = 0;
			fs::path path;
			bool isMaterial = false;
		};

		struct STREAM_ADDR_TRACKER
		{
			uint64 lastMissSerial = 0;
			uint32 recentUniqueMisses = 0;
			uint64 cooldownUntilSerial = 0;
		};

		void CreateSamplers();
		void CreateDrawDescriptorResources();
		void CreateDecodeStagingBuffer();
		void CreateHashResources();
		Framework::Vulkan::CShaderModule CreateHashComputeShader();
		void RecordGpuPixelHash(uint32 texWidth, uint32 texHeight, uint32 slot);
		void ProcessCompletedHashJobs(uint32 frameIdx);

		PIPELINE CreateDecodePipeline(const DECODE_CAPS&);
		Framework::Vulkan::CShaderModule CreateDecodeComputeShader(const DECODE_CAPS&);
		VkDescriptorSet PrepareDecodeDescriptorSet(VkDescriptorSetLayout, uint32 texPsm);

		GPU_IMAGE CreateTextureImage(uint32 width, uint32 height);
		void DestroyGpuImage(GPU_IMAGE&);
		void RetireEntryResources(CACHE_ENTRY&, uint32 currentFrame);
		void CollectRetiredForFrame(uint32 frameIdx);
		void EvictOldestEntry(uint32 currentFrame, const CACHE_ENTRY* skipEntry = nullptr);

		VkDescriptorSet AcquireDrawDescriptorSet(CACHE_ENTRY&, uint32 fbFormat, uint32 depthFormat, uint32 samplerIdx);
		void RecordMipmapChain(VkCommandBuffer, const GPU_IMAGE&);
		void RecordDecodeAndMipmap(const TEXTURE_REQUEST&, const GPU_IMAGE&);

		void InitTextureReplacementAndDump();
		void ScanReplacementDirectory();
		void StartPreloadThread();
		void StopPreloadThread();
		void PreloadWorkerLoop();
		void QueuePriorityPreload(uint64 hash, const fs::path& path, bool isMaterial);
		bool UploadRgbaImage(const PRELOADED_IMAGE& img, uint32 currentFrame, GPU_IMAGE& outImage);
		uint64 ComputeDeterministicReplacementHash(const TEXTURE_REQUEST&, uint64 texContentHash, uint8 texCsa, uint8 clutPsm) const;
		bool TryLoadImageFile(const fs::path& path, bool convertPs2Alpha, uint32 currentFrame, GPU_IMAGE& outImage);
		bool TryLoadReplacementTexture(uint64 hash, uint32 currentFrame, GPU_IMAGE& outImage, bool* outPending = nullptr);
		bool TryLoadMaterialMap(uint64 hash, uint32 currentFrame, GPU_IMAGE& outImage, bool* outPending = nullptr);
		void DumpDecodedTexture(uint32 width, uint32 height);

		bool IsRenderTargetPage(uint32 page, bool checkLow24, bool checkHigh8) const;
		void SetRenderTargetPage(uint32 page, bool affectLow24, bool affectHigh8, bool isRT);
		bool AnyPageIsRenderTarget(uint32 firstPage, uint32 pageCount, bool checkLow24, bool checkHigh8) const;
		uint64 ComputeContentHash(uint32 firstPage, uint32 pageCount, bool useLow24, bool useHigh8) const;

		ContextPtr m_context;
		FrameCommandBufferPtr m_frameCommandBuffer;
		VRAM_PAGE_STATE* m_pageState = nullptr;

		CPipelineCache<DecodeCapsInt> m_decodePipelines;
		std::unordered_map<uint32, VkDescriptorSet> m_decodeDescSetCache;
		Framework::Vulkan::CBuffer m_decodeStagingBuffer;

		Framework::Vulkan::CBuffer m_hashReadbackBuffer;
		const uint32* m_hashReadbackMapped = nullptr;
		VkDescriptorSetLayout m_hashDescSetLayout = VK_NULL_HANDLE;
		VkPipelineLayout m_hashPipelineLayout = VK_NULL_HANDLE;
		VkPipeline m_hashPipeline = VK_NULL_HANDLE;
		VkDescriptorSet m_hashDescSet = VK_NULL_HANDLE;

		VkDescriptorSetLayout m_drawDescSetLayout = VK_NULL_HANDLE;
		VkDescriptorSetLayout m_drawMatDescSetLayout = VK_NULL_HANDLE;
		VkDescriptorPool m_drawDescPool = VK_NULL_HANDLE;
		std::vector<VkDescriptorSet> m_freeDrawDescSets;
		std::vector<VkDescriptorSet> m_freeDrawMatDescSets;

		VkSampler m_samplers[2][2][2] = {};

		std::unordered_map<TEXTURE_KEY, CACHE_ENTRY, TEXTURE_KEY_HASH> m_entries;
		size_t m_cacheVramBytes = 0;
		std::unordered_map<uint64, STREAM_ADDR_TRACKER> m_streamTrackers;
		RETIRED_RESOURCES m_retired[CFrameCommandBuffer::MAX_FRAMES];
		uint64 m_frameSerial = 1;

		std::unordered_map<uint64, fs::path> m_replacementPaths;
		std::unordered_map<uint64, fs::path> m_materialPaths;
		std::unordered_set<uint64> m_dumpedHashes;
		bool m_replacementsEnabled = true;
		bool m_replacementsScanned = false;
		bool m_dumpEnabled = false;
		fs::path m_dumpDir;

		// Async background preload state (protects decoded RGBA8 CPU buffers & job queues)
		std::mutex m_preloadMutex;
		std::condition_variable m_preloadCv;
		std::thread m_preloadThread;
		bool m_preloadCancel = false;
		std::deque<PRELOAD_JOB> m_priorityPreloadQueue;
		std::deque<PRELOAD_JOB> m_startupPreloadQueue;
		std::unordered_set<uint64> m_queuedAlbedoHashes;
		std::unordered_set<uint64> m_queuedMaterialHashes;
		std::unordered_map<uint64, std::shared_ptr<PRELOADED_IMAGE>> m_preloadedAlbedos;
		std::unordered_map<uint64, std::shared_ptr<PRELOADED_IMAGE>> m_preloadedMaterials;
		std::unordered_set<uint64> m_failedAlbedoHashes;
		std::unordered_set<uint64> m_failedMaterialHashes;
		size_t m_preloadBytes = 0;
		std::atomic<uint64> m_preloadReadyGen{0};
	};

	typedef std::shared_ptr<CTextureCache> TextureCachePtr;
}
