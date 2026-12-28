#pragma once

#include <atomic>
#include <memory>
#include "GSH_VulkanContext.h"
#include "GSH_VulkanPipelineCache.h"
#include "vulkan/ShaderModule.h"
#include "vulkan/Buffer.h"
#include "vulkan/Image.h"

namespace GSH_Vulkan
{
	class CPresent
	{
	public:
		struct DEPTH_INFO
		{
			bool valid = false;
			uint32 bufPtr = 0;
			uint32 bufWidth = 0;
			uint32 psm = 0;
		};

		CPresent(const ContextPtr&);
		virtual ~CPresent();

		void ValidateSwapChain(const CGSHandler::PRESENTATION_PARAMS&);
		void SetPresentationViewport(const CGSHandler::PRESENTATION_VIEWPORT&);
		void SetPresentMode(CGSHandler::VULKAN_PRESENT_MODE);
		void SetPostProcessMode(CGSHandler::POSTPROCESS_MODE);
		void SetVisualEnhancement(bool);
		void SetDepthInfo(const DEPTH_INFO&);
		void DoPresent(const CGSHandler::DISPLAY_INFO&);

	private:
		enum BLEND_MODE
		{
			BLEND_MODE_NONE,
			BLEND_MODE_SRC_ALPHA,
			BLEND_MODE_CST_ALPHA,
		};

		typedef uint32 PipelineCapsInt;

		struct PIPELINE_CAPS : public convertible<PipelineCapsInt>
		{
			uint32 bufPsm : 6;
			uint32 blendMode : 2;
		};

		typedef uint32 PostProcessCapsInt;

		struct POSTPROCESS_CAPS : public convertible<PostProcessCapsInt>
		{
			uint32 postProcessMode : 3;
			uint32 useLinearFilter : 1;
			uint32 visualEnhancement : 1;
			uint32 ssaaMode : 2;
			uint32 hasSsao : 1;
		};

		enum BLOOM_PIPELINE_MODE
		{
			BLOOM_PIPELINE_EXTRACT = 0,
			BLOOM_PIPELINE_BLUR = 1,
		};

		enum SSAO_PIPELINE_MODE
		{
			SSAO_PIPELINE_COMPUTE = 0,
			SSAO_PIPELINE_BLUR = 1,
		};

		typedef CPipelineCache<PipelineCapsInt> PipelineCache;
		typedef CPipelineCache<PostProcessCapsInt> PostProcessPipelineCache;
		typedef CPipelineCache<uint32> BloomPipelineCache;
		typedef CPipelineCache<uint32> DepthPipelineCache;
		typedef CPipelineCache<uint32> SsaoPipelineCache;
		typedef std::unordered_map<uint32, VkDescriptorSet> DescriptorSetCache;

		struct PRESENT_COMMANDBUFFER
		{
			VkCommandBuffer commandBuffer = VK_NULL_HANDLE;
			VkFence execCompleteFence = VK_NULL_HANDLE;
		};
		typedef std::vector<PRESENT_COMMANDBUFFER> PresentCommandBufferArray;

		struct PRESENT_VERTEX
		{
			float x, y;
			float u, v;
		};

		struct PRESENT_PARAMS
		{
			uint32 bufAddress;
			uint32 bufWidth;
			uint32 dispWidth;
			uint32 dispHeight;
			uint32 layerX;
			uint32 layerY;
			uint32 layerWidth;
			uint32 layerHeight;
		};

		struct POSTPROCESS_PARAMS
		{
			uint32 srcWidth;
			uint32 srcHeight;
			uint32 vpWidth;
			uint32 vpHeight;
		};

		struct BLOOM_PARAMS
		{
			int32 srcWidth;
			int32 srcHeight;
			int32 stepXMilli;
			int32 stepYMilli;
		};

		struct DEPTH_RESOLVE_PARAMS
		{
			uint32 bufAddress;
			uint32 bufWidth;
			uint32 dispWidth;
			uint32 dispHeight;
		};

		struct SSAO_PARAMS
		{
			int32 width;
			int32 height;
			int32 stepX;
			int32 stepY;
		};

		struct SWAPCHAIN_SEMAPHORES
		{
			VkSemaphore imageAcquireSemaphore = VK_NULL_HANDLE;
			VkSemaphore renderCompleteSemaphore = VK_NULL_HANDLE;
		};

		void UpdateBackbuffer(uint32, const SWAPCHAIN_SEMAPHORES&, const CGSHandler::DISPLAY_INFO&);
		PRESENT_COMMANDBUFFER PrepareCommandBuffer();
		VkDescriptorSet PrepareDescriptorSet(VkDescriptorSetLayout, uint32);

		void CreateSwapChain();
		void CreateSwapChainImageViews();
		void CreateSwapChainFramebuffers();
		void DestroySwapChain();

		void CreateRenderPass();
		void CreateResolveRenderPass();
		void CreateDepthRenderPass();
		void CreateSamplers();
		void EnsureResolveResources(uint32, uint32);
		void DestroyResolveResources();
		void EnsureBloomResources(uint32, uint32);
		void DestroyBloomResources();
		void EnsureSsaoResources(uint32, uint32);
		void DestroySsaoResources();
		void UpdatePostProcessDescriptorSets();
		void UpdateBloomDescriptorSets();
		void UpdateSsaoDescriptorSets();
		void CreateVertexBuffer();

		PIPELINE CreateDrawPipeline(const PIPELINE_CAPS&);
		Framework::Vulkan::CShaderModule CreateVertexShader();
		Framework::Vulkan::CShaderModule CreateFragmentShader(const PIPELINE_CAPS&);

		PIPELINE CreatePostProcessPipeline(const POSTPROCESS_CAPS&);
		Framework::Vulkan::CShaderModule CreatePostProcessVertexShader();
		Framework::Vulkan::CShaderModule CreatePostProcessFragmentShader(const POSTPROCESS_CAPS&);

		PIPELINE CreateBloomPipeline(uint32);
		Framework::Vulkan::CShaderModule CreateBloomFragmentShader(uint32);

		PIPELINE CreateDepthResolvePipeline(uint32);
		Framework::Vulkan::CShaderModule CreateDepthResolveFragmentShader(uint32);

		PIPELINE CreateSsaoPipeline(uint32);
		Framework::Vulkan::CShaderModule CreateSsaoFragmentShader(uint32);

		static const PRESENT_VERTEX g_vertexBufferContents[4];

		ContextPtr m_context;

		VkExtent2D m_surfaceExtents;
		VkSwapchainKHR m_swapChain = VK_NULL_HANDLE;
		std::vector<VkImage> m_swapChainImages;
		std::vector<VkImageView> m_swapChainImageViews;
		std::vector<VkFramebuffer> m_swapChainFramebuffers;
		std::vector<SWAPCHAIN_SEMAPHORES> m_swapChainSemaphores;
		uint32 m_currentSwapChainSemaphoreIndex = 0;
		bool m_swapChainValid = false;
		std::atomic<int> m_requestedPresentMode = CGSHandler::VULKAN_PRESENT_MODE_MAILBOX;
		CGSHandler::VULKAN_PRESENT_MODE m_activePresentMode = CGSHandler::VULKAN_PRESENT_MODE_MAILBOX;
		std::atomic<int> m_postProcessMode = CGSHandler::POSTPROCESS_BILINEAR;
		std::atomic<bool> m_visualEnhancement = false;
		DEPTH_INFO m_depthInfo;
		CGSHandler::PRESENTATION_VIEWPORT m_presentationViewport;
		VkRenderPass m_renderPass = VK_NULL_HANDLE;
		VkRenderPass m_resolveRenderPass = VK_NULL_HANDLE;
		VkRenderPass m_depthRenderPass = VK_NULL_HANDLE;
		Framework::Vulkan::CImage m_resolveImage;
		VkImageView m_resolveImageView = VK_NULL_HANDLE;
		VkFramebuffer m_resolveFramebuffer = VK_NULL_HANDLE;
		uint32 m_resolveWidth = 0;
		uint32 m_resolveHeight = 0;

		struct BLOOM_TARGET
		{
			Framework::Vulkan::CImage image;
			VkImageView view = VK_NULL_HANDLE;
			VkFramebuffer framebuffer = VK_NULL_HANDLE;
			uint32 width = 0;
			uint32 height = 0;
		};
		BLOOM_TARGET m_bloomHalfA;
		BLOOM_TARGET m_bloomHalfB;
		BLOOM_TARGET m_bloomQuarterA;
		BLOOM_TARGET m_bloomQuarterB;
		BLOOM_TARGET m_ssaoDepth;
		BLOOM_TARGET m_ssaoA;
		BLOOM_TARGET m_ssaoB;

		VkSampler m_nearestSampler = VK_NULL_HANDLE;
		VkSampler m_linearSampler = VK_NULL_HANDLE;
		VkDescriptorSetLayout m_postProcessDescSetLayout = VK_NULL_HANDLE;
		VkDescriptorSet m_postProcessDescSetNearest = VK_NULL_HANDLE;
		VkDescriptorSet m_postProcessDescSetLinear = VK_NULL_HANDLE;
		VkDescriptorSetLayout m_bloomDescSetLayout = VK_NULL_HANDLE;
		VkDescriptorSet m_bloomDescSetFromResolve = VK_NULL_HANDLE;
		VkDescriptorSet m_bloomDescSetFromHalfA = VK_NULL_HANDLE;
		VkDescriptorSet m_bloomDescSetFromHalfB = VK_NULL_HANDLE;
		VkDescriptorSet m_bloomDescSetFromQuarterB = VK_NULL_HANDLE;
		VkDescriptorSetLayout m_ssaoDescSetLayout = VK_NULL_HANDLE;
		VkDescriptorSet m_ssaoDescSetCompute = VK_NULL_HANDLE;
		VkDescriptorSet m_ssaoDescSetBlurH = VK_NULL_HANDLE;
		VkDescriptorSet m_ssaoDescSetBlurV = VK_NULL_HANDLE;
		Framework::Vulkan::CBuffer m_vertexBuffer;
		PresentCommandBufferArray m_presentCommandBuffers;
		PipelineCache m_pipelineCache;
		PostProcessPipelineCache m_postProcessPipelineCache;
		BloomPipelineCache m_bloomPipelineCache;
		DepthPipelineCache m_depthPipelineCache;
		SsaoPipelineCache m_ssaoPipelineCache;
		DescriptorSetCache m_descriptorSetCache;
	};

	typedef std::shared_ptr<CPresent> PresentPtr;
}
