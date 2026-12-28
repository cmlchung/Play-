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
		CPresent(const ContextPtr&);
		virtual ~CPresent();

		void ValidateSwapChain(const CGSHandler::PRESENTATION_PARAMS&);
		void SetPresentationViewport(const CGSHandler::PRESENTATION_VIEWPORT&);
		void SetPresentMode(CGSHandler::VULKAN_PRESENT_MODE);
		void SetPostProcessMode(CGSHandler::POSTPROCESS_MODE);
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
		};

		typedef CPipelineCache<PipelineCapsInt> PipelineCache;
		typedef CPipelineCache<PostProcessCapsInt> PostProcessPipelineCache;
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
		void CreateSamplers();
		void EnsureResolveResources(uint32, uint32);
		void DestroyResolveResources();
		void UpdatePostProcessDescriptorSets();
		void CreateVertexBuffer();

		PIPELINE CreateDrawPipeline(const PIPELINE_CAPS&);
		Framework::Vulkan::CShaderModule CreateVertexShader();
		Framework::Vulkan::CShaderModule CreateFragmentShader(const PIPELINE_CAPS&);

		PIPELINE CreatePostProcessPipeline(const POSTPROCESS_CAPS&);
		Framework::Vulkan::CShaderModule CreatePostProcessVertexShader();
		Framework::Vulkan::CShaderModule CreatePostProcessFragmentShader(const POSTPROCESS_CAPS&);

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
		CGSHandler::PRESENTATION_VIEWPORT m_presentationViewport;
		VkRenderPass m_renderPass = VK_NULL_HANDLE;
		VkRenderPass m_resolveRenderPass = VK_NULL_HANDLE;
		Framework::Vulkan::CImage m_resolveImage;
		VkImageView m_resolveImageView = VK_NULL_HANDLE;
		VkFramebuffer m_resolveFramebuffer = VK_NULL_HANDLE;
		uint32 m_resolveWidth = 0;
		uint32 m_resolveHeight = 0;
		VkSampler m_nearestSampler = VK_NULL_HANDLE;
		VkSampler m_linearSampler = VK_NULL_HANDLE;
		VkDescriptorSetLayout m_postProcessDescSetLayout = VK_NULL_HANDLE;
		VkDescriptorSet m_postProcessDescSetNearest = VK_NULL_HANDLE;
		VkDescriptorSet m_postProcessDescSetLinear = VK_NULL_HANDLE;
		Framework::Vulkan::CBuffer m_vertexBuffer;
		PresentCommandBufferArray m_presentCommandBuffers;
		PipelineCache m_pipelineCache;
		PostProcessPipelineCache m_postProcessPipelineCache;
		DescriptorSetCache m_descriptorSetCache;
	};

	typedef std::shared_ptr<CPresent> PresentPtr;
}
