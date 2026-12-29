#include "GSH_VulkanPresent.h"
#include "GSH_VulkanMemoryUtils.h"
#include "AppConfig.h"
#include "Log.h"
#include "MemStream.h"
#include <algorithm>
#include <cmath>
#include "vulkan/StructDefs.h"
#include "nuanceur/Builder.h"
#include "nuanceur/generators/SpirvShaderGenerator.h"

#define LOG_NAME ("gsh_vulkan_present")

using namespace GSH_Vulkan;

#define DESCRIPTOR_LOCATION_BUFFER_MEMORY 0
#define DESCRIPTOR_LOCATION_IMAGE_SWIZZLETABLE 2
#define DESCRIPTOR_LOCATION_TEXTURE_RESOLVED 0
#define DESCRIPTOR_LOCATION_TEXTURE_BLOOM_HALF 1
#define DESCRIPTOR_LOCATION_TEXTURE_BLOOM_QUARTER 2
#define DESCRIPTOR_LOCATION_TEXTURE_SSAO 3
#define DESCRIPTOR_LOCATION_BLOOM_SRC 0
#define DESCRIPTOR_LOCATION_SSAO_SRC 0
#define DESCRIPTOR_LOCATION_SSAO_DEPTH 1

//Module responsible for presenting frame buffer to surface

// clang-format off
const CPresent::PRESENT_VERTEX CPresent::g_vertexBufferContents[4] =
{
	//Pos           UV
	{  0.0f,  0.0f, 0.0f,  0.0f, },
	{  1.0f,  0.0f, 1.0f,  0.0f, },
	{  0.0f,  1.0f, 0.0f,  1.0f, },
	{  1.0f,  1.0f, 1.0f,  1.0f, },
};
// clang-format on

CPresent::CPresent(const ContextPtr& context)
    : m_context(context)
    , m_pipelineCache(context->device)
    , m_postProcessPipelineCache(context->device)
    , m_bloomPipelineCache(context->device)
    , m_depthPipelineCache(context->device)
    , m_ssaoPipelineCache(context->device)
{
	m_requestedPresentMode.store(
	    CAppConfig::GetInstance().GetPreferenceInteger(PREF_CGSHANDLER_VULKAN_PRESENT_MODE),
	    std::memory_order_relaxed);
	m_postProcessMode.store(
	    CAppConfig::GetInstance().GetPreferenceInteger(PREF_CGSHANDLER_POSTPROCESS_MODE),
	    std::memory_order_relaxed);
	m_visualEnhancement.store(
	    CAppConfig::GetInstance().GetPreferenceBoolean(PREF_CGSHANDLER_VISUAL_ENHANCEMENT),
	    std::memory_order_relaxed);
	CreateRenderPass();
	CreateResolveRenderPass();
	CreateDepthRenderPass();
	CreateSamplers();
	CreateVertexBuffer();

	CreateSwapChain();
}

CPresent::~CPresent()
{
	DestroySwapChain();
	DestroySsaoResources();
	DestroyBloomResources();
	DestroyResolveResources();
	for(const auto& presentCommandBuffer : m_presentCommandBuffers)
	{
		m_context->device.vkDestroyFence(m_context->device, presentCommandBuffer.execCompleteFence, nullptr);
	}
	if(m_nearestSampler != VK_NULL_HANDLE)
	{
		m_context->device.vkDestroySampler(m_context->device, m_nearestSampler, nullptr);
	}
	if(m_linearSampler != VK_NULL_HANDLE)
	{
		m_context->device.vkDestroySampler(m_context->device, m_linearSampler, nullptr);
	}
	if(m_ssaoDescSetLayout != VK_NULL_HANDLE)
	{
		m_context->device.vkDestroyDescriptorSetLayout(m_context->device, m_ssaoDescSetLayout, nullptr);
	}
	if(m_bloomDescSetLayout != VK_NULL_HANDLE)
	{
		m_context->device.vkDestroyDescriptorSetLayout(m_context->device, m_bloomDescSetLayout, nullptr);
	}
	if(m_postProcessDescSetLayout != VK_NULL_HANDLE)
	{
		m_context->device.vkDestroyDescriptorSetLayout(m_context->device, m_postProcessDescSetLayout, nullptr);
	}
	if(m_depthRenderPass != VK_NULL_HANDLE)
	{
		m_context->device.vkDestroyRenderPass(m_context->device, m_depthRenderPass, nullptr);
	}
	if(m_resolveRenderPass != VK_NULL_HANDLE)
	{
		m_context->device.vkDestroyRenderPass(m_context->device, m_resolveRenderPass, nullptr);
	}
	m_context->device.vkDestroyRenderPass(m_context->device, m_renderPass, nullptr);
}

void CPresent::ValidateSwapChain(const CGSHandler::PRESENTATION_PARAMS& presentationParams)
{
	m_swapChainValid =
	    (presentationParams.windowWidth == m_surfaceExtents.width) &&
	    (presentationParams.windowHeight == m_surfaceExtents.height) &&
	    (m_requestedPresentMode.load(std::memory_order_relaxed) == static_cast<int>(m_activePresentMode));
}

void CPresent::SetPresentMode(CGSHandler::VULKAN_PRESENT_MODE presentMode)
{
	m_requestedPresentMode.store(static_cast<int>(presentMode), std::memory_order_relaxed);
	if(presentMode != m_activePresentMode)
	{
		m_swapChainValid = false;
	}
}

void CPresent::SetPostProcessMode(CGSHandler::POSTPROCESS_MODE postProcessMode)
{
	m_postProcessMode.store(static_cast<int>(postProcessMode), std::memory_order_relaxed);
}

void CPresent::SetVisualEnhancement(bool enabled)
{
	m_visualEnhancement.store(enabled, std::memory_order_relaxed);
}

void CPresent::SetDepthInfo(const DEPTH_INFO& depthInfo)
{
	m_depthInfo = depthInfo;
}

void CPresent::SetPresentationViewport(const CGSHandler::PRESENTATION_VIEWPORT& presentationViewport)
{
	m_presentationViewport = presentationViewport;
}

void CPresent::DoPresent(const CGSHandler::DISPLAY_INFO& dispInfo)
{
	auto result = VK_SUCCESS;

	const bool presentModeChanged =
	    (m_requestedPresentMode.load(std::memory_order_relaxed) != static_cast<int>(m_activePresentMode));
	if((!m_swapChainValid || presentModeChanged) && (m_swapChain != VK_NULL_HANDLE))
	{
		m_context->device.vkQueueWaitIdle(m_context->queue);
		DestroySwapChain();
	}

	if(m_swapChain == VK_NULL_HANDLE)
	{
		//Try creating the swap chain
		CreateSwapChain();
		//If it's still not valid, nevermind presenting, try later
		if(m_swapChain == VK_NULL_HANDLE) return;
		assert(m_swapChainValid);
	}

	const auto& swapChainSemaphores = m_swapChainSemaphores[m_currentSwapChainSemaphoreIndex++];
	m_currentSwapChainSemaphoreIndex %= m_swapChainSemaphores.size();

	uint32_t imageIndex = 0;
	result = m_context->device.vkAcquireNextImageKHR(m_context->device, m_swapChain, UINT64_MAX, swapChainSemaphores.imageAcquireSemaphore, VK_NULL_HANDLE, &imageIndex);
	if((result == VK_ERROR_OUT_OF_DATE_KHR) || (result == VK_ERROR_SURFACE_LOST_KHR))
	{
		m_context->device.vkQueueWaitIdle(m_context->queue);
		DestroySwapChain();
		return;
	}
	if(result != VK_SUBOPTIMAL_KHR) CHECKVULKANERROR(result);

	UpdateBackbuffer(imageIndex, swapChainSemaphores, dispInfo);

	//Queue present
	{
		auto presentInfo = Framework::Vulkan::PresentInfoKHR();
		presentInfo.swapchainCount = 1;
		presentInfo.pSwapchains = &m_swapChain;
		presentInfo.pImageIndices = &imageIndex;
		presentInfo.waitSemaphoreCount = 1;
		presentInfo.pWaitSemaphores = &swapChainSemaphores.renderCompleteSemaphore;
		result = m_context->device.vkQueuePresentKHR(m_context->queue, &presentInfo);
		if(result == VK_ERROR_OUT_OF_DATE_KHR)
		{
			m_context->device.vkQueueWaitIdle(m_context->queue);
			DestroySwapChain();
			return;
		}
		if(result != VK_SUBOPTIMAL_KHR) CHECKVULKANERROR(result);
	}
}

void CPresent::UpdateBackbuffer(uint32 imageIndex, const SWAPCHAIN_SEMAPHORES& swapChainSemaphores, const CGSHandler::DISPLAY_INFO& dispInfo)
{
	auto result = VK_SUCCESS;

	const uint32 scaleNum = m_context->resolutionScaleNum;
	const uint32 scaleDen = m_context->resolutionScaleDen;
	const uint32 hrDispWidth = std::max<uint32>(1, (dispInfo.width * scaleNum) / scaleDen);
	const uint32 hrDispHeight = std::max<uint32>(1, (dispInfo.height * scaleNum) / scaleDen);
	const bool visualEnhancement = m_visualEnhancement.load(std::memory_order_relaxed);
	const bool useSsao = visualEnhancement && m_depthInfo.valid && (dispInfo.width > 0) && (dispInfo.height > 0);
	EnsureResolveResources(hrDispWidth, hrDispHeight);
	if(visualEnhancement)
	{
		EnsureBloomResources(hrDispWidth, hrDispHeight);
	}
	if(useSsao)
	{
		EnsureSsaoResources(dispInfo.width, dispInfo.height);
	}

	auto swapChainImage = m_swapChainImages[imageIndex];
	auto framebuffer = m_swapChainFramebuffers[imageIndex];

	auto frameCommandBuffer = PrepareCommandBuffer();
	auto commandBuffer = frameCommandBuffer.commandBuffer;

	auto commandBufferBeginInfo = Framework::Vulkan::CommandBufferBeginInfo();
	commandBufferBeginInfo.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
	result = m_context->device.vkBeginCommandBuffer(commandBuffer, &commandBufferBeginInfo);
	CHECKVULKANERROR(result);

	m_context->annotations.PushCommandLabel(commandBuffer, "Present");

	VkClearValue clearValue;
	clearValue.color = {{0.0f, 0.0f, 0.0f, 1.0f}};

	VkDeviceSize vertexBufferOffset = 0;
	VkBuffer vertexBuffer = m_vertexBuffer;

	// Pass 1: Resolve PS2 display layers 1:1 into internal-resolution VkImage
	{
		auto imageMemoryBarrier = Framework::Vulkan::ImageMemoryBarrier();
		imageMemoryBarrier.image = m_resolveImage;
		imageMemoryBarrier.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
		imageMemoryBarrier.newLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
		imageMemoryBarrier.srcAccessMask = VK_ACCESS_SHADER_READ_BIT;
		imageMemoryBarrier.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
		imageMemoryBarrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
		imageMemoryBarrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
		imageMemoryBarrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};

		m_context->device.vkCmdPipelineBarrier(commandBuffer,
		                                       VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
		                                       VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
		                                       0, 0, nullptr, 0, nullptr, 1, &imageMemoryBarrier);
	}

	{
		auto renderPassBeginInfo = Framework::Vulkan::RenderPassBeginInfo();
		renderPassBeginInfo.renderPass = m_resolveRenderPass;
		renderPassBeginInfo.renderArea.extent = {m_resolveWidth, m_resolveHeight};
		renderPassBeginInfo.clearValueCount = 1;
		renderPassBeginInfo.pClearValues = &clearValue;
		renderPassBeginInfo.framebuffer = m_resolveFramebuffer;

		m_context->device.vkCmdBeginRenderPass(commandBuffer, &renderPassBeginInfo, VK_SUBPASS_CONTENTS_INLINE);

		VkViewport viewport = {};
		viewport.x = 0.0f;
		viewport.y = 0.0f;
		viewport.width = static_cast<float>(m_resolveWidth);
		viewport.height = static_cast<float>(m_resolveHeight);
		viewport.maxDepth = 1.0f;
		m_context->device.vkCmdSetViewport(commandBuffer, 0, 1, &viewport);

		VkRect2D scissor = {};
		scissor.extent = {m_resolveWidth, m_resolveHeight};
		m_context->device.vkCmdSetScissor(commandBuffer, 0, 1, &scissor);

		for(const auto& dispLayer : dispInfo.layers)
		{
			if(!dispLayer.enabled) continue;

			float blendAlpha = std::min(static_cast<float>(dispLayer.constantAlpha) * 2.f / 255.f, 1.f);

			auto caps = make_convertible<PIPELINE_CAPS>(0);
			caps.bufPsm = dispLayer.psm;
			if(dispLayer.useConstantAlpha)
			{
				caps.blendMode = (blendAlpha != 1.0f) ? BLEND_MODE_CST_ALPHA : BLEND_MODE_NONE;
			}
			else
			{
				caps.blendMode = BLEND_MODE_SRC_ALPHA;
			}

			auto drawPipeline = m_pipelineCache.TryGetPipeline(caps);
			if(!drawPipeline)
			{
				drawPipeline = m_pipelineCache.RegisterPipeline(caps, CreateDrawPipeline(caps));
			}

			PRESENT_PARAMS presentParams = {};
			presentParams.bufAddress = dispLayer.bufPtr;
			presentParams.bufWidth = dispLayer.bufWidth;
			presentParams.dispWidth = dispInfo.width;
			presentParams.dispHeight = dispInfo.height;
			presentParams.layerX = dispLayer.offsetX;
			presentParams.layerY = dispLayer.offsetY;
			presentParams.layerWidth = dispLayer.width;
			presentParams.layerHeight = dispLayer.height;

			auto descriptorSet = PrepareDescriptorSet(drawPipeline->descriptorSetLayout, dispLayer.psm);

			m_context->device.vkCmdBindDescriptorSets(commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS, drawPipeline->pipelineLayout,
			                                          0, 1, &descriptorSet, 0, nullptr);
			m_context->device.vkCmdBindPipeline(commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS, drawPipeline->pipeline);

			float blendConstants[4] = {0, 0, 0, blendAlpha};
			m_context->device.vkCmdSetBlendConstants(commandBuffer, blendConstants);
			m_context->device.vkCmdPushConstants(commandBuffer, drawPipeline->pipelineLayout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(PRESENT_PARAMS), &presentParams);
			m_context->device.vkCmdBindVertexBuffers(commandBuffer, 0, 1, &vertexBuffer, &vertexBufferOffset);
			m_context->device.vkCmdDraw(commandBuffer, 4, 1, 0, 0);
		}

		m_context->device.vkCmdEndRenderPass(commandBuffer);
	}

	// Pass 1b: Optional Modern Arcade Bloom pyramid (half-res tight/mid glow + quarter-res wide halo)
	if(visualEnhancement)
	{
		auto runBloomPass = [&](BLOOM_TARGET& dst, VkDescriptorSet srcDescSet, uint32 pipelineMode,
		                        int32 srcW, int32 srcH, int32 stepXMilli, int32 stepYMilli) {
			{
				auto barrier = Framework::Vulkan::ImageMemoryBarrier();
				barrier.image = dst.image;
				barrier.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
				barrier.newLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
				barrier.srcAccessMask = VK_ACCESS_SHADER_READ_BIT;
				barrier.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
				barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
				barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
				barrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
				m_context->device.vkCmdPipelineBarrier(commandBuffer,
				                                       VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
				                                       VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
				                                       0, 0, nullptr, 0, nullptr, 1, &barrier);
			}

			auto rpBegin = Framework::Vulkan::RenderPassBeginInfo();
			rpBegin.renderPass = m_resolveRenderPass;
			rpBegin.renderArea.extent = {dst.width, dst.height};
			rpBegin.clearValueCount = 1;
			rpBegin.pClearValues = &clearValue;
			rpBegin.framebuffer = dst.framebuffer;
			m_context->device.vkCmdBeginRenderPass(commandBuffer, &rpBegin, VK_SUBPASS_CONTENTS_INLINE);

			VkViewport vp = {};
			vp.width = static_cast<float>(dst.width);
			vp.height = static_cast<float>(dst.height);
			vp.maxDepth = 1.0f;
			m_context->device.vkCmdSetViewport(commandBuffer, 0, 1, &vp);

			VkRect2D sc = {};
			sc.extent = {dst.width, dst.height};
			m_context->device.vkCmdSetScissor(commandBuffer, 0, 1, &sc);

			auto bloomPipe = m_bloomPipelineCache.TryGetPipeline(pipelineMode);
			if(!bloomPipe)
			{
				bloomPipe = m_bloomPipelineCache.RegisterPipeline(pipelineMode, CreateBloomPipeline(pipelineMode));
			}

			BLOOM_PARAMS bParams = {};
			bParams.srcWidth = srcW;
			bParams.srcHeight = srcH;
			bParams.stepXMilli = stepXMilli;
			bParams.stepYMilli = stepYMilli;

			m_context->device.vkCmdBindDescriptorSets(commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS, bloomPipe->pipelineLayout,
			                                          0, 1, &srcDescSet, 0, nullptr);
			m_context->device.vkCmdBindPipeline(commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS, bloomPipe->pipeline);
			m_context->device.vkCmdPushConstants(commandBuffer, bloomPipe->pipelineLayout, VK_SHADER_STAGE_FRAGMENT_BIT,
			                                     0, sizeof(BLOOM_PARAMS), &bParams);
			m_context->device.vkCmdBindVertexBuffers(commandBuffer, 0, 1, &vertexBuffer, &vertexBufferOffset);
			m_context->device.vkCmdDraw(commandBuffer, 4, 1, 0, 0);

			m_context->device.vkCmdEndRenderPass(commandBuffer);
		};

		// 1. Bright extract + 4-tap downsample into HalfA
		runBloomPass(m_bloomHalfA, m_bloomDescSetFromResolve, BLOOM_PIPELINE_EXTRACT,
		             static_cast<int32>(m_resolveWidth), static_cast<int32>(m_resolveHeight), 0, 0);
		// 2-3. Separable Gaussian blur on Half (tight + mid beam/thruster glow in HalfA)
		runBloomPass(m_bloomHalfB, m_bloomDescSetFromHalfA, BLOOM_PIPELINE_BLUR,
		             static_cast<int32>(m_bloomHalfA.width), static_cast<int32>(m_bloomHalfA.height), 1400, 0);
		runBloomPass(m_bloomHalfA, m_bloomDescSetFromHalfB, BLOOM_PIPELINE_BLUR,
		             static_cast<int32>(m_bloomHalfB.width), static_cast<int32>(m_bloomHalfB.height), 0, 1400);
		// 4-5. Separable Gaussian blur on Quarter (wide atmospheric glow in QuarterA)
		runBloomPass(m_bloomQuarterB, m_bloomDescSetFromHalfA, BLOOM_PIPELINE_BLUR,
		             static_cast<int32>(m_bloomQuarterB.width), static_cast<int32>(m_bloomQuarterB.height), 1800, 0);
		runBloomPass(m_bloomQuarterA, m_bloomDescSetFromQuarterB, BLOOM_PIPELINE_BLUR,
		             static_cast<int32>(m_bloomQuarterA.width), static_cast<int32>(m_bloomQuarterA.height), 0, 1800);
	}

	// Pass 1c-1f: Optional Depth-Buffer SSAO (native PS2 res depth resolve -> 16-tap SSAO -> separable bilateral blur)
	if(useSsao)
	{
		// 1c. Resolve PS2 Z-buffer (plane 0) into linearized R32_SFLOAT depth target
		{
			auto barrier = Framework::Vulkan::ImageMemoryBarrier();
			barrier.image = m_ssaoDepth.image;
			barrier.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
			barrier.newLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
			barrier.srcAccessMask = VK_ACCESS_SHADER_READ_BIT;
			barrier.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
			barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
			barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
			barrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
			m_context->device.vkCmdPipelineBarrier(commandBuffer,
			                                       VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
			                                       VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
			                                       0, 0, nullptr, 0, nullptr, 1, &barrier);

			VkClearValue depthClear = {};
			depthClear.color = {{0.0f, 0.0f, 0.0f, 1.0f}};
			auto rpBegin = Framework::Vulkan::RenderPassBeginInfo();
			rpBegin.renderPass = m_depthRenderPass;
			rpBegin.renderArea.extent = {m_ssaoDepth.width, m_ssaoDepth.height};
			rpBegin.clearValueCount = 1;
			rpBegin.pClearValues = &depthClear;
			rpBegin.framebuffer = m_ssaoDepth.framebuffer;
			m_context->device.vkCmdBeginRenderPass(commandBuffer, &rpBegin, VK_SUBPASS_CONTENTS_INLINE);

			VkViewport vp = {};
			vp.width = static_cast<float>(m_ssaoDepth.width);
			vp.height = static_cast<float>(m_ssaoDepth.height);
			vp.maxDepth = 1.0f;
			m_context->device.vkCmdSetViewport(commandBuffer, 0, 1, &vp);

			VkRect2D sc = {};
			sc.extent = {m_ssaoDepth.width, m_ssaoDepth.height};
			m_context->device.vkCmdSetScissor(commandBuffer, 0, 1, &sc);

			auto depthPipe = m_depthPipelineCache.TryGetPipeline(m_depthInfo.psm);
			if(!depthPipe)
			{
				depthPipe = m_depthPipelineCache.RegisterPipeline(m_depthInfo.psm, CreateDepthResolvePipeline(m_depthInfo.psm));
			}

			DEPTH_RESOLVE_PARAMS dParams = {};
			dParams.bufAddress = m_depthInfo.bufPtr;
			dParams.bufWidth = m_depthInfo.bufWidth;
			dParams.dispWidth = m_ssaoDepth.width;
			dParams.dispHeight = m_ssaoDepth.height;

			auto descSet = PrepareDescriptorSet(depthPipe->descriptorSetLayout, m_depthInfo.psm);
			m_context->device.vkCmdBindDescriptorSets(commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS, depthPipe->pipelineLayout,
			                                          0, 1, &descSet, 0, nullptr);
			m_context->device.vkCmdBindPipeline(commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS, depthPipe->pipeline);
			m_context->device.vkCmdPushConstants(commandBuffer, depthPipe->pipelineLayout, VK_SHADER_STAGE_FRAGMENT_BIT,
			                                     0, sizeof(DEPTH_RESOLVE_PARAMS), &dParams);
			m_context->device.vkCmdBindVertexBuffers(commandBuffer, 0, 1, &vertexBuffer, &vertexBufferOffset);
			m_context->device.vkCmdDraw(commandBuffer, 4, 1, 0, 0);

			m_context->device.vkCmdEndRenderPass(commandBuffer);
		}

		auto runSsaoPass = [&](BLOOM_TARGET& dst, VkDescriptorSet descSet, uint32 pipelineMode, int32 stepX, int32 stepY) {
			auto barrier = Framework::Vulkan::ImageMemoryBarrier();
			barrier.image = dst.image;
			barrier.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
			barrier.newLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
			barrier.srcAccessMask = VK_ACCESS_SHADER_READ_BIT;
			barrier.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
			barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
			barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
			barrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
			m_context->device.vkCmdPipelineBarrier(commandBuffer,
			                                       VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
			                                       VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
			                                       0, 0, nullptr, 0, nullptr, 1, &barrier);

			VkClearValue aoClear = {};
			aoClear.color = {{1.0f, 1.0f, 1.0f, 1.0f}};
			auto rpBegin = Framework::Vulkan::RenderPassBeginInfo();
			rpBegin.renderPass = m_resolveRenderPass;
			rpBegin.renderArea.extent = {dst.width, dst.height};
			rpBegin.clearValueCount = 1;
			rpBegin.pClearValues = &aoClear;
			rpBegin.framebuffer = dst.framebuffer;
			m_context->device.vkCmdBeginRenderPass(commandBuffer, &rpBegin, VK_SUBPASS_CONTENTS_INLINE);

			VkViewport vp = {};
			vp.width = static_cast<float>(dst.width);
			vp.height = static_cast<float>(dst.height);
			vp.maxDepth = 1.0f;
			m_context->device.vkCmdSetViewport(commandBuffer, 0, 1, &vp);

			VkRect2D sc = {};
			sc.extent = {dst.width, dst.height};
			m_context->device.vkCmdSetScissor(commandBuffer, 0, 1, &sc);

			auto ssaoPipe = m_ssaoPipelineCache.TryGetPipeline(pipelineMode);
			if(!ssaoPipe)
			{
				ssaoPipe = m_ssaoPipelineCache.RegisterPipeline(pipelineMode, CreateSsaoPipeline(pipelineMode));
			}

			SSAO_PARAMS sParams = {};
			sParams.width = static_cast<int32>(dst.width);
			sParams.height = static_cast<int32>(dst.height);
			sParams.stepX = stepX;
			sParams.stepY = stepY;

			m_context->device.vkCmdBindDescriptorSets(commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS, ssaoPipe->pipelineLayout,
			                                          0, 1, &descSet, 0, nullptr);
			m_context->device.vkCmdBindPipeline(commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS, ssaoPipe->pipeline);
			m_context->device.vkCmdPushConstants(commandBuffer, ssaoPipe->pipelineLayout, VK_SHADER_STAGE_FRAGMENT_BIT,
			                                     0, sizeof(SSAO_PARAMS), &sParams);
			m_context->device.vkCmdBindVertexBuffers(commandBuffer, 0, 1, &vertexBuffer, &vertexBufferOffset);
			m_context->device.vkCmdDraw(commandBuffer, 4, 1, 0, 0);

			m_context->device.vkCmdEndRenderPass(commandBuffer);
		};

		// 1d. 16-tap view-space horizon SSAO into m_ssaoA
		runSsaoPass(m_ssaoA, m_ssaoDescSetCompute, SSAO_PIPELINE_COMPUTE, 0, 0);
		// 1e-1f. Separable 5-tap depth-aware bilateral blur (m_ssaoA -> m_ssaoB -> m_ssaoA)
		runSsaoPass(m_ssaoB, m_ssaoDescSetBlurH, SSAO_PIPELINE_BLUR, 1, 0);
		runSsaoPass(m_ssaoA, m_ssaoDescSetBlurV, SSAO_PIPELINE_BLUR, 0, 1);
	}

	// Pass 2: Hardware-sampled upscale & post-processing onto swapchain image
	{
		auto imageMemoryBarrier = Framework::Vulkan::ImageMemoryBarrier();
		imageMemoryBarrier.image = swapChainImage;
		imageMemoryBarrier.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
		imageMemoryBarrier.newLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
		imageMemoryBarrier.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
		imageMemoryBarrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
		imageMemoryBarrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
		imageMemoryBarrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};

		m_context->device.vkCmdPipelineBarrier(commandBuffer, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
		                                       0, 0, nullptr, 0, nullptr, 1, &imageMemoryBarrier);
	}

	{
		auto renderPassBeginInfo = Framework::Vulkan::RenderPassBeginInfo();
		renderPassBeginInfo.renderPass = m_renderPass;
		renderPassBeginInfo.renderArea.extent = m_surfaceExtents;
		renderPassBeginInfo.clearValueCount = 1;
		renderPassBeginInfo.pClearValues = &clearValue;
		renderPassBeginInfo.framebuffer = framebuffer;

		m_context->device.vkCmdBeginRenderPass(commandBuffer, &renderPassBeginInfo, VK_SUBPASS_CONTENTS_INLINE);

		VkViewport viewport = {};
		viewport.x = m_presentationViewport.offsetX;
		viewport.y = m_presentationViewport.offsetY;
		viewport.width = m_presentationViewport.width;
		viewport.height = m_presentationViewport.height;
		viewport.maxDepth = 1.0f;
		m_context->device.vkCmdSetViewport(commandBuffer, 0, 1, &viewport);

		VkRect2D scissor = {};
		scissor.extent = m_surfaceExtents;
		m_context->device.vkCmdSetScissor(commandBuffer, 0, 1, &scissor);

		const int postProcessPref = m_postProcessMode.load(std::memory_order_relaxed);
		const uint32 postProcessMode = (postProcessPref >= CGSHandler::POSTPROCESS_NONE && postProcessPref <= CGSHandler::POSTPROCESS_FXAA)
		                                   ? static_cast<uint32>(postProcessPref)
		                                   : static_cast<uint32>(CGSHandler::POSTPROCESS_BILINEAR);
		const bool useLinearFilter = (postProcessMode != CGSHandler::POSTPROCESS_NONE);

		const uint32 vpW = static_cast<uint32>(std::max(1, m_presentationViewport.width));
		const uint32 vpH = static_cast<uint32>(std::max(1, m_presentationViewport.height));
		uint32 ssaaMode = 0;
		if(useLinearFilter && ((m_resolveWidth > vpW) || (m_resolveHeight > vpH)))
		{
			const float scaleX = static_cast<float>(m_resolveWidth) / static_cast<float>(vpW);
			const float scaleY = static_cast<float>(m_resolveHeight) / static_cast<float>(vpH);
			const float maxScale = std::max(scaleX, scaleY);
			if(maxScale > 2.25f)
			{
				ssaaMode = 2; // 9-tap 3x3 tent-weighted SSAA downscale
			}
			else if(maxScale > 1.05f)
			{
				ssaaMode = 1; // 4-tap RGSS rotated-grid SSAA downscale
			}
		}

		auto ppCaps = make_convertible<POSTPROCESS_CAPS>(0);
		ppCaps.postProcessMode = postProcessMode;
		ppCaps.useLinearFilter = useLinearFilter ? 1 : 0;
		ppCaps.visualEnhancement = visualEnhancement ? 1 : 0;
		ppCaps.ssaaMode = ssaaMode;
		ppCaps.hasSsao = useSsao ? 1 : 0;

		auto ppPipeline = m_postProcessPipelineCache.TryGetPipeline(ppCaps);
		if(!ppPipeline)
		{
			ppPipeline = m_postProcessPipelineCache.RegisterPipeline(ppCaps, CreatePostProcessPipeline(ppCaps));
		}

		POSTPROCESS_PARAMS ppParams = {};
		ppParams.srcWidth = m_resolveWidth;
		ppParams.srcHeight = m_resolveHeight;
		ppParams.vpWidth = vpW;
		ppParams.vpHeight = vpH;

		VkDescriptorSet ppDescSet = useLinearFilter ? m_postProcessDescSetLinear : m_postProcessDescSetNearest;

		m_context->device.vkCmdBindDescriptorSets(commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS, ppPipeline->pipelineLayout,
		                                          0, 1, &ppDescSet, 0, nullptr);
		m_context->device.vkCmdBindPipeline(commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS, ppPipeline->pipeline);
		m_context->device.vkCmdPushConstants(commandBuffer, ppPipeline->pipelineLayout, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(POSTPROCESS_PARAMS), &ppParams);
		m_context->device.vkCmdBindVertexBuffers(commandBuffer, 0, 1, &vertexBuffer, &vertexBufferOffset);
		m_context->device.vkCmdDraw(commandBuffer, 4, 1, 0, 0);

		m_context->device.vkCmdEndRenderPass(commandBuffer);
	}

	m_context->annotations.PopCommandLabel(commandBuffer);

	m_context->device.vkEndCommandBuffer(commandBuffer);

	//Submit command buffer
	{
		VkPipelineStageFlags pipelineStageFlags = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
		auto submitInfo = Framework::Vulkan::SubmitInfo();
		submitInfo.waitSemaphoreCount = 1;
		submitInfo.pWaitSemaphores = &swapChainSemaphores.imageAcquireSemaphore;
		submitInfo.pWaitDstStageMask = &pipelineStageFlags;
		submitInfo.commandBufferCount = 1;
		submitInfo.pCommandBuffers = &commandBuffer;
		submitInfo.signalSemaphoreCount = 1;
		submitInfo.pSignalSemaphores = &swapChainSemaphores.renderCompleteSemaphore;
		result = m_context->device.vkQueueSubmit(m_context->queue, 1, &submitInfo, frameCommandBuffer.execCompleteFence);
		CHECKVULKANERROR(result);
	}
}

CPresent::PRESENT_COMMANDBUFFER CPresent::PrepareCommandBuffer()
{
	auto result = VK_SUCCESS;

	//Find an available command buffer
	for(const auto& presentCommandBuffer : m_presentCommandBuffers)
	{
		result = m_context->device.vkGetFenceStatus(m_context->device, presentCommandBuffer.execCompleteFence);
		if(result == VK_SUCCESS)
		{
			result = m_context->device.vkResetFences(m_context->device, 1, &presentCommandBuffer.execCompleteFence);
			CHECKVULKANERROR(result);

			result = m_context->device.vkResetCommandBuffer(presentCommandBuffer.commandBuffer, VK_COMMAND_BUFFER_RESET_RELEASE_RESOURCES_BIT);
			CHECKVULKANERROR(result);

			return presentCommandBuffer;
		}
	}

	auto presentCommandBuffer = PRESENT_COMMANDBUFFER();
	presentCommandBuffer.commandBuffer = m_context->commandBufferPool.AllocateBuffer();

	{
		auto fenceCreateInfo = Framework::Vulkan::FenceCreateInfo();
		result = m_context->device.vkCreateFence(m_context->device, &fenceCreateInfo, nullptr, &presentCommandBuffer.execCompleteFence);
		CHECKVULKANERROR(result);
	}

	m_presentCommandBuffers.push_back(presentCommandBuffer);
	return presentCommandBuffer;
}

VkDescriptorSet CPresent::PrepareDescriptorSet(VkDescriptorSetLayout descriptorSetLayout, uint32 bufPsm)
{
	auto descriptorSetIterator = m_descriptorSetCache.find(bufPsm);
	if(descriptorSetIterator != std::end(m_descriptorSetCache))
	{
		return descriptorSetIterator->second;
	}

	auto result = VK_SUCCESS;
	VkDescriptorSet descriptorSet = VK_NULL_HANDLE;

	//Allocate descriptor set
	{
		auto setAllocateInfo = Framework::Vulkan::DescriptorSetAllocateInfo();
		setAllocateInfo.descriptorPool = m_context->descriptorPool;
		setAllocateInfo.descriptorSetCount = 1;
		setAllocateInfo.pSetLayouts = &descriptorSetLayout;

		result = m_context->device.vkAllocateDescriptorSets(m_context->device, &setAllocateInfo, &descriptorSet);
		CHECKVULKANERROR(result);
	}

	//Update descriptor set
	{
		VkDescriptorBufferInfo descriptorMemoryBufferInfo = {};
		descriptorMemoryBufferInfo.buffer = m_context->memoryBuffer;
		descriptorMemoryBufferInfo.range = VK_WHOLE_SIZE;

		VkDescriptorImageInfo descriptorSwizzleTableImageInfo = {};
		descriptorSwizzleTableImageInfo.imageView = m_context->GetSwizzleTable(bufPsm);
		descriptorSwizzleTableImageInfo.imageLayout = VK_IMAGE_LAYOUT_GENERAL;

		std::vector<VkWriteDescriptorSet> writes;

		{
			auto writeSet = Framework::Vulkan::WriteDescriptorSet();
			writeSet.dstSet = descriptorSet;
			writeSet.dstBinding = DESCRIPTOR_LOCATION_BUFFER_MEMORY;
			writeSet.descriptorCount = 1;
			writeSet.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
			writeSet.pBufferInfo = &descriptorMemoryBufferInfo;
			writes.push_back(writeSet);
		}

		{
			auto writeSet = Framework::Vulkan::WriteDescriptorSet();
			writeSet.dstSet = descriptorSet;
			writeSet.dstBinding = DESCRIPTOR_LOCATION_IMAGE_SWIZZLETABLE;
			writeSet.descriptorCount = 1;
			writeSet.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
			writeSet.pImageInfo = &descriptorSwizzleTableImageInfo;
			writes.push_back(writeSet);
		}

		m_context->device.vkUpdateDescriptorSets(m_context->device, writes.size(), writes.data(), 0, nullptr);
	}

	m_descriptorSetCache.insert(std::make_pair(bufPsm, descriptorSet));

	return descriptorSet;
}

void CPresent::CreateSwapChain()
{
	assert(!m_context->device.IsEmpty());
	assert(m_swapChain == VK_NULL_HANDLE);
	assert(m_swapChainImages.empty());

	auto result = VK_SUCCESS;

	VkSurfaceCapabilitiesKHR surfaceCaps = {};
	result = m_context->instance->vkGetPhysicalDeviceSurfaceCapabilitiesKHR(m_context->physicalDevice, m_context->surface, &surfaceCaps);
	if(result == VK_ERROR_SURFACE_LOST_KHR)
	{
		return;
	}
	CHECKVULKANERROR(result);
	m_surfaceExtents = surfaceCaps.currentExtent;

	const auto requestedMode = static_cast<CGSHandler::VULKAN_PRESENT_MODE>(
	    m_requestedPresentMode.load(std::memory_order_relaxed));

	std::vector<VkPresentModeKHR> availableModes;
	{
		uint32_t modeCount = 0;
		result = m_context->instance->vkGetPhysicalDeviceSurfacePresentModesKHR(m_context->physicalDevice, m_context->surface, &modeCount, nullptr);
		if(result == VK_SUCCESS && modeCount > 0)
		{
			availableModes.resize(modeCount);
			result = m_context->instance->vkGetPhysicalDeviceSurfacePresentModesKHR(m_context->physicalDevice, m_context->surface, &modeCount, availableModes.data());
			if(result != VK_SUCCESS) availableModes.clear();
		}
	}

	auto hasMode = [&](VkPresentModeKHR mode) {
		return std::find(availableModes.begin(), availableModes.end(), mode) != availableModes.end();
	};

	VkPresentModeKHR selectedMode = VK_PRESENT_MODE_FIFO_KHR;
	switch(requestedMode)
	{
	case CGSHandler::VULKAN_PRESENT_MODE_IMMEDIATE:
		if(hasMode(VK_PRESENT_MODE_IMMEDIATE_KHR))
			selectedMode = VK_PRESENT_MODE_IMMEDIATE_KHR;
		else if(hasMode(VK_PRESENT_MODE_MAILBOX_KHR))
			selectedMode = VK_PRESENT_MODE_MAILBOX_KHR;
		else
			selectedMode = VK_PRESENT_MODE_FIFO_KHR;
		break;
	case CGSHandler::VULKAN_PRESENT_MODE_FIFO:
		selectedMode = VK_PRESENT_MODE_FIFO_KHR;
		break;
	case CGSHandler::VULKAN_PRESENT_MODE_MAILBOX:
	default:
		if(hasMode(VK_PRESENT_MODE_MAILBOX_KHR))
			selectedMode = VK_PRESENT_MODE_MAILBOX_KHR;
		else if(hasMode(VK_PRESENT_MODE_FIFO_RELAXED_KHR))
			selectedMode = VK_PRESENT_MODE_FIFO_RELAXED_KHR;
		else
			selectedMode = VK_PRESENT_MODE_FIFO_KHR;
		break;
	}

	// MAILBOX needs 3 images for non-blocking latest-frame replacement;
	// IMMEDIATE and FIFO use 2 images (double buffering) to avoid an extra frame of swapchain latency.
	uint32_t desiredImageCount = (selectedMode == VK_PRESENT_MODE_MAILBOX_KHR) ? 3u : 2u;
	uint32_t minImageCount = std::max(desiredImageCount, surfaceCaps.minImageCount);
	if(surfaceCaps.maxImageCount > 0)
	{
		minImageCount = std::min(minImageCount, surfaceCaps.maxImageCount);
	}

	const char* modeName = "FIFO";
	if(selectedMode == VK_PRESENT_MODE_MAILBOX_KHR) modeName = "MAILBOX";
	else if(selectedMode == VK_PRESENT_MODE_IMMEDIATE_KHR) modeName = "IMMEDIATE";
	else if(selectedMode == VK_PRESENT_MODE_FIFO_RELAXED_KHR) modeName = "FIFO_RELAXED";
	CLog::GetInstance().Print(LOG_NAME, "Creating Vulkan swapchain: presentMode=%s, minImageCount=%u (extent=%ux%u).\r\n",
	                          modeName, minImageCount, m_surfaceExtents.width, m_surfaceExtents.height);

	auto swapChainCreateInfo = Framework::Vulkan::SwapchainCreateInfoKHR();
	swapChainCreateInfo.surface = m_context->surface;
	//Make sure to check that MAX_FRAMES in CFrameCommandBuffer is at least as big as minImageCount
	swapChainCreateInfo.minImageCount = minImageCount;
	swapChainCreateInfo.imageFormat = m_context->surfaceFormat.format;
	swapChainCreateInfo.imageColorSpace = m_context->surfaceFormat.colorSpace;
	swapChainCreateInfo.imageExtent = m_surfaceExtents;
	swapChainCreateInfo.imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
	swapChainCreateInfo.preTransform = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;
	swapChainCreateInfo.imageArrayLayers = 1;
	swapChainCreateInfo.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
	swapChainCreateInfo.queueFamilyIndexCount = 0;
	swapChainCreateInfo.pQueueFamilyIndices = nullptr;
	swapChainCreateInfo.presentMode = selectedMode;
	swapChainCreateInfo.clipped = VK_TRUE;
	swapChainCreateInfo.compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;

	result = m_context->device.vkCreateSwapchainKHR(m_context->device, &swapChainCreateInfo, nullptr, &m_swapChain);
	if(result == VK_ERROR_SURFACE_LOST_KHR)
	{
		return;
	}
	CHECKVULKANERROR(result);

	uint32_t imageCount = 0;
	result = m_context->device.vkGetSwapchainImagesKHR(m_context->device, m_swapChain, &imageCount, nullptr);
	CHECKVULKANERROR(result);

	m_swapChainImages.resize(imageCount);
	result = m_context->device.vkGetSwapchainImagesKHR(m_context->device, m_swapChain, &imageCount, m_swapChainImages.data());
	CHECKVULKANERROR(result);

	for(int i = 0; i < imageCount; i++)
	{
		SWAPCHAIN_SEMAPHORES swapChainSemaphores;

		{
			auto semaphoreCreateInfo = Framework::Vulkan::SemaphoreCreateInfo();
			auto result = m_context->device.vkCreateSemaphore(m_context->device, &semaphoreCreateInfo, nullptr, &swapChainSemaphores.imageAcquireSemaphore);
			CHECKVULKANERROR(result);
		}

		{
			auto semaphoreCreateInfo = Framework::Vulkan::SemaphoreCreateInfo();
			auto result = m_context->device.vkCreateSemaphore(m_context->device, &semaphoreCreateInfo, nullptr, &swapChainSemaphores.renderCompleteSemaphore);
			CHECKVULKANERROR(result);
		}

		m_swapChainSemaphores.push_back(swapChainSemaphores);
	}

	CreateSwapChainImageViews();
	CreateSwapChainFramebuffers();

	m_activePresentMode = requestedMode;
	m_swapChainValid = true;
}

void CPresent::CreateSwapChainImageViews()
{
	assert(!m_context->device.IsEmpty());
	assert(m_swapChainImageViews.empty());

	for(const auto& image : m_swapChainImages)
	{
		auto imageViewCreateInfo = Framework::Vulkan::ImageViewCreateInfo();
		imageViewCreateInfo.format = m_context->surfaceFormat.format;
		imageViewCreateInfo.viewType = VK_IMAGE_VIEW_TYPE_2D;
		imageViewCreateInfo.image = image;
		imageViewCreateInfo.components =
		    {
		        VK_COMPONENT_SWIZZLE_R, VK_COMPONENT_SWIZZLE_G,
		        VK_COMPONENT_SWIZZLE_B, VK_COMPONENT_SWIZZLE_A};
		imageViewCreateInfo.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};

		VkImageView imageView = VK_NULL_HANDLE;
		auto result = m_context->device.vkCreateImageView(m_context->device, &imageViewCreateInfo, nullptr, &imageView);
		CHECKVULKANERROR(result);
		m_swapChainImageViews.push_back(imageView);
	}
}

void CPresent::CreateSwapChainFramebuffers()
{
	assert(!m_context->device.IsEmpty());
	assert(!m_swapChainImageViews.empty());

	for(const auto& imageView : m_swapChainImageViews)
	{
		auto frameBufferCreateInfo = Framework::Vulkan::FramebufferCreateInfo();
		frameBufferCreateInfo.renderPass = m_renderPass;
		frameBufferCreateInfo.attachmentCount = 1;
		frameBufferCreateInfo.pAttachments = &imageView;
		frameBufferCreateInfo.width = m_surfaceExtents.width;
		frameBufferCreateInfo.height = m_surfaceExtents.height;
		frameBufferCreateInfo.layers = 1;

		VkFramebuffer framebuffer = VK_NULL_HANDLE;
		auto result = m_context->device.vkCreateFramebuffer(m_context->device, &frameBufferCreateInfo, nullptr, &framebuffer);
		CHECKVULKANERROR(result);
		m_swapChainFramebuffers.push_back(framebuffer);
	}
}

void CPresent::DestroySwapChain()
{
	for(auto swapChainFramebuffer : m_swapChainFramebuffers)
	{
		m_context->device.vkDestroyFramebuffer(m_context->device, swapChainFramebuffer, nullptr);
	}
	for(auto swapChainImageView : m_swapChainImageViews)
	{
		m_context->device.vkDestroyImageView(m_context->device, swapChainImageView, nullptr);
	}
	for(const auto& swapChainSemaphores : m_swapChainSemaphores)
	{
		m_context->device.vkDestroySemaphore(m_context->device, swapChainSemaphores.imageAcquireSemaphore, nullptr);
		m_context->device.vkDestroySemaphore(m_context->device, swapChainSemaphores.renderCompleteSemaphore, nullptr);
	}
	m_context->device.vkDestroySwapchainKHR(m_context->device, m_swapChain, nullptr);

	m_swapChainImages.clear();
	m_swapChainImageViews.clear();
	m_swapChainFramebuffers.clear();
	m_swapChainSemaphores.clear();
	m_currentSwapChainSemaphoreIndex = 0;
	m_swapChain = VK_NULL_HANDLE;
}

void CPresent::CreateRenderPass()
{
	assert(m_renderPass == VK_NULL_HANDLE);

	auto result = VK_SUCCESS;

	VkAttachmentDescription colorAttachment = {};
	colorAttachment.format = m_context->surfaceFormat.format;
	colorAttachment.samples = VK_SAMPLE_COUNT_1_BIT;
	colorAttachment.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
	colorAttachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
	colorAttachment.initialLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
	colorAttachment.finalLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;

	VkAttachmentReference colorRef = {};
	colorRef.attachment = 0;
	colorRef.layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;

	VkSubpassDescription subpass = {};
	subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
	subpass.colorAttachmentCount = 1;
	subpass.pColorAttachments = &colorRef;

	auto renderPassCreateInfo = Framework::Vulkan::RenderPassCreateInfo();
	renderPassCreateInfo.attachmentCount = 1;
	renderPassCreateInfo.pAttachments = &colorAttachment;
	renderPassCreateInfo.subpassCount = 1;
	renderPassCreateInfo.pSubpasses = &subpass;

	result = m_context->device.vkCreateRenderPass(m_context->device, &renderPassCreateInfo, nullptr, &m_renderPass);
	CHECKVULKANERROR(result);
}

void CPresent::CreateResolveRenderPass()
{
	assert(m_resolveRenderPass == VK_NULL_HANDLE);

	VkAttachmentDescription colorAttachment = {};
	colorAttachment.format = VK_FORMAT_R8G8B8A8_UNORM;
	colorAttachment.samples = VK_SAMPLE_COUNT_1_BIT;
	colorAttachment.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
	colorAttachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
	colorAttachment.initialLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
	colorAttachment.finalLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

	VkAttachmentReference colorRef = {};
	colorRef.attachment = 0;
	colorRef.layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;

	VkSubpassDescription subpass = {};
	subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
	subpass.colorAttachmentCount = 1;
	subpass.pColorAttachments = &colorRef;

	VkSubpassDependency dependency = {};
	dependency.srcSubpass = 0;
	dependency.dstSubpass = VK_SUBPASS_EXTERNAL;
	dependency.srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
	dependency.dstStageMask = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
	dependency.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
	dependency.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;

	auto renderPassCreateInfo = Framework::Vulkan::RenderPassCreateInfo();
	renderPassCreateInfo.attachmentCount = 1;
	renderPassCreateInfo.pAttachments = &colorAttachment;
	renderPassCreateInfo.subpassCount = 1;
	renderPassCreateInfo.pSubpasses = &subpass;
	renderPassCreateInfo.dependencyCount = 1;
	renderPassCreateInfo.pDependencies = &dependency;

	auto result = m_context->device.vkCreateRenderPass(m_context->device, &renderPassCreateInfo, nullptr, &m_resolveRenderPass);
	CHECKVULKANERROR(result);
}

void CPresent::CreateDepthRenderPass()
{
	assert(m_depthRenderPass == VK_NULL_HANDLE);

	VkAttachmentDescription colorAttachment = {};
	colorAttachment.format = VK_FORMAT_R32_SFLOAT;
	colorAttachment.samples = VK_SAMPLE_COUNT_1_BIT;
	colorAttachment.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
	colorAttachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
	colorAttachment.initialLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
	colorAttachment.finalLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

	VkAttachmentReference colorRef = {};
	colorRef.attachment = 0;
	colorRef.layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;

	VkSubpassDescription subpass = {};
	subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
	subpass.colorAttachmentCount = 1;
	subpass.pColorAttachments = &colorRef;

	VkSubpassDependency dependency = {};
	dependency.srcSubpass = 0;
	dependency.dstSubpass = VK_SUBPASS_EXTERNAL;
	dependency.srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
	dependency.dstStageMask = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
	dependency.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
	dependency.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;

	auto renderPassCreateInfo = Framework::Vulkan::RenderPassCreateInfo();
	renderPassCreateInfo.attachmentCount = 1;
	renderPassCreateInfo.pAttachments = &colorAttachment;
	renderPassCreateInfo.subpassCount = 1;
	renderPassCreateInfo.pSubpasses = &subpass;
	renderPassCreateInfo.dependencyCount = 1;
	renderPassCreateInfo.pDependencies = &dependency;

	auto result = m_context->device.vkCreateRenderPass(m_context->device, &renderPassCreateInfo, nullptr, &m_depthRenderPass);
	CHECKVULKANERROR(result);
}

void CPresent::CreateSamplers()
{
	auto makeSampler = [&](VkFilter filter) -> VkSampler {
		auto samplerInfo = Framework::Vulkan::SamplerCreateInfo();
		samplerInfo.magFilter = filter;
		samplerInfo.minFilter = filter;
		samplerInfo.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
		samplerInfo.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
		samplerInfo.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
		samplerInfo.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
		samplerInfo.maxLod = 0.0f;

		VkSampler sampler = VK_NULL_HANDLE;
		auto result = m_context->device.vkCreateSampler(m_context->device, &samplerInfo, nullptr, &sampler);
		CHECKVULKANERROR(result);
		return sampler;
	};

	m_nearestSampler = makeSampler(VK_FILTER_NEAREST);
	m_linearSampler = makeSampler(VK_FILTER_LINEAR);

	VkDescriptorSetLayoutBinding ppBindings[4] = {};
	ppBindings[0].binding = DESCRIPTOR_LOCATION_TEXTURE_RESOLVED;
	ppBindings[0].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
	ppBindings[0].descriptorCount = 1;
	ppBindings[0].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
	ppBindings[1].binding = DESCRIPTOR_LOCATION_TEXTURE_BLOOM_HALF;
	ppBindings[1].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
	ppBindings[1].descriptorCount = 1;
	ppBindings[1].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
	ppBindings[2].binding = DESCRIPTOR_LOCATION_TEXTURE_BLOOM_QUARTER;
	ppBindings[2].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
	ppBindings[2].descriptorCount = 1;
	ppBindings[2].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
	ppBindings[3].binding = DESCRIPTOR_LOCATION_TEXTURE_SSAO;
	ppBindings[3].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
	ppBindings[3].descriptorCount = 1;
	ppBindings[3].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;

	auto setLayoutCreateInfo = Framework::Vulkan::DescriptorSetLayoutCreateInfo();
	setLayoutCreateInfo.bindingCount = 4;
	setLayoutCreateInfo.pBindings = ppBindings;

	auto result = m_context->device.vkCreateDescriptorSetLayout(m_context->device, &setLayoutCreateInfo, nullptr, &m_postProcessDescSetLayout);
	CHECKVULKANERROR(result);

	VkDescriptorSetLayout layouts[2] = {m_postProcessDescSetLayout, m_postProcessDescSetLayout};
	VkDescriptorSet sets[2] = {VK_NULL_HANDLE, VK_NULL_HANDLE};
	auto allocInfo = Framework::Vulkan::DescriptorSetAllocateInfo();
	allocInfo.descriptorPool = m_context->descriptorPool;
	allocInfo.descriptorSetCount = 2;
	allocInfo.pSetLayouts = layouts;

	result = m_context->device.vkAllocateDescriptorSets(m_context->device, &allocInfo, sets);
	CHECKVULKANERROR(result);
	m_postProcessDescSetNearest = sets[0];
	m_postProcessDescSetLinear = sets[1];

	VkDescriptorSetLayoutBinding bloomBinding = {};
	bloomBinding.binding = DESCRIPTOR_LOCATION_BLOOM_SRC;
	bloomBinding.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
	bloomBinding.descriptorCount = 1;
	bloomBinding.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;

	auto bloomLayoutInfo = Framework::Vulkan::DescriptorSetLayoutCreateInfo();
	bloomLayoutInfo.bindingCount = 1;
	bloomLayoutInfo.pBindings = &bloomBinding;

	result = m_context->device.vkCreateDescriptorSetLayout(m_context->device, &bloomLayoutInfo, nullptr, &m_bloomDescSetLayout);
	CHECKVULKANERROR(result);

	VkDescriptorSetLayout bloomLayouts[4] = {m_bloomDescSetLayout, m_bloomDescSetLayout, m_bloomDescSetLayout, m_bloomDescSetLayout};
	VkDescriptorSet bloomSets[4] = {VK_NULL_HANDLE, VK_NULL_HANDLE, VK_NULL_HANDLE, VK_NULL_HANDLE};
	auto bloomAllocInfo = Framework::Vulkan::DescriptorSetAllocateInfo();
	bloomAllocInfo.descriptorPool = m_context->descriptorPool;
	bloomAllocInfo.descriptorSetCount = 4;
	bloomAllocInfo.pSetLayouts = bloomLayouts;

	result = m_context->device.vkAllocateDescriptorSets(m_context->device, &bloomAllocInfo, bloomSets);
	CHECKVULKANERROR(result);
	m_bloomDescSetFromResolve = bloomSets[0];
	m_bloomDescSetFromHalfA = bloomSets[1];
	m_bloomDescSetFromHalfB = bloomSets[2];
	m_bloomDescSetFromQuarterB = bloomSets[3];

	VkDescriptorSetLayoutBinding ssaoBindings[2] = {};
	ssaoBindings[0].binding = DESCRIPTOR_LOCATION_SSAO_SRC;
	ssaoBindings[0].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
	ssaoBindings[0].descriptorCount = 1;
	ssaoBindings[0].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
	ssaoBindings[1].binding = DESCRIPTOR_LOCATION_SSAO_DEPTH;
	ssaoBindings[1].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
	ssaoBindings[1].descriptorCount = 1;
	ssaoBindings[1].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;

	auto ssaoLayoutInfo = Framework::Vulkan::DescriptorSetLayoutCreateInfo();
	ssaoLayoutInfo.bindingCount = 2;
	ssaoLayoutInfo.pBindings = ssaoBindings;

	result = m_context->device.vkCreateDescriptorSetLayout(m_context->device, &ssaoLayoutInfo, nullptr, &m_ssaoDescSetLayout);
	CHECKVULKANERROR(result);

	VkDescriptorSetLayout ssaoLayouts[3] = {m_ssaoDescSetLayout, m_ssaoDescSetLayout, m_ssaoDescSetLayout};
	VkDescriptorSet ssaoSets[3] = {VK_NULL_HANDLE, VK_NULL_HANDLE, VK_NULL_HANDLE};
	auto ssaoAllocInfo = Framework::Vulkan::DescriptorSetAllocateInfo();
	ssaoAllocInfo.descriptorPool = m_context->descriptorPool;
	ssaoAllocInfo.descriptorSetCount = 3;
	ssaoAllocInfo.pSetLayouts = ssaoLayouts;

	result = m_context->device.vkAllocateDescriptorSets(m_context->device, &ssaoAllocInfo, ssaoSets);
	CHECKVULKANERROR(result);
	m_ssaoDescSetCompute = ssaoSets[0];
	m_ssaoDescSetBlurH = ssaoSets[1];
	m_ssaoDescSetBlurV = ssaoSets[2];
}

void CPresent::EnsureResolveResources(uint32 width, uint32 height)
{
	if((m_resolveWidth == width) && (m_resolveHeight == height) && (m_resolveFramebuffer != VK_NULL_HANDLE))
	{
		return;
	}

	if(m_resolveFramebuffer != VK_NULL_HANDLE)
	{
		m_context->device.vkQueueWaitIdle(m_context->queue);
		DestroySsaoResources();
		DestroyBloomResources();
		DestroyResolveResources();
	}

	m_resolveImage = Framework::Vulkan::CImage(
	    m_context->device, m_context->physicalDeviceMemoryProperties,
	    VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
	    VK_FORMAT_R8G8B8A8_UNORM, width, height);
	m_context->annotations.SetImageName(m_resolveImage, "Present Resolve Image");
	m_resolveImageView = m_resolveImage.CreateImageView();

	auto fbInfo = Framework::Vulkan::FramebufferCreateInfo();
	fbInfo.renderPass = m_resolveRenderPass;
	fbInfo.attachmentCount = 1;
	fbInfo.pAttachments = &m_resolveImageView;
	fbInfo.width = width;
	fbInfo.height = height;
	fbInfo.layers = 1;

	auto result = m_context->device.vkCreateFramebuffer(m_context->device, &fbInfo, nullptr, &m_resolveFramebuffer);
	CHECKVULKANERROR(result);

	m_resolveWidth = width;
	m_resolveHeight = height;

	UpdatePostProcessDescriptorSets();
}

void CPresent::DestroyResolveResources()
{
	if(m_resolveFramebuffer != VK_NULL_HANDLE)
	{
		m_context->device.vkDestroyFramebuffer(m_context->device, m_resolveFramebuffer, nullptr);
		m_resolveFramebuffer = VK_NULL_HANDLE;
	}
	if(m_resolveImageView != VK_NULL_HANDLE)
	{
		m_context->device.vkDestroyImageView(m_context->device, m_resolveImageView, nullptr);
		m_resolveImageView = VK_NULL_HANDLE;
	}
	m_resolveImage.Reset();
	m_resolveWidth = 0;
	m_resolveHeight = 0;
}

void CPresent::EnsureBloomResources(uint32 width, uint32 height)
{
	const uint32 halfW = std::max<uint32>(1, width / 2);
	const uint32 halfH = std::max<uint32>(1, height / 2);
	const uint32 quarterW = std::max<uint32>(1, width / 4);
	const uint32 quarterH = std::max<uint32>(1, height / 4);

	if((m_bloomHalfA.width == halfW) && (m_bloomHalfA.height == halfH) &&
	   (m_bloomHalfA.framebuffer != VK_NULL_HANDLE))
	{
		return;
	}

	m_context->device.vkQueueWaitIdle(m_context->queue);
	DestroyBloomResources();

	auto createTarget = [&](BLOOM_TARGET& t, uint32 w, uint32 h, const char* name) {
		t.image = Framework::Vulkan::CImage(
		    m_context->device, m_context->physicalDeviceMemoryProperties,
		    VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
		    VK_FORMAT_R8G8B8A8_UNORM, w, h);
		m_context->annotations.SetImageName(t.image, name);
		t.view = t.image.CreateImageView();

		auto fbInfo = Framework::Vulkan::FramebufferCreateInfo();
		fbInfo.renderPass = m_resolveRenderPass;
		fbInfo.attachmentCount = 1;
		fbInfo.pAttachments = &t.view;
		fbInfo.width = w;
		fbInfo.height = h;
		fbInfo.layers = 1;

		auto res = m_context->device.vkCreateFramebuffer(m_context->device, &fbInfo, nullptr, &t.framebuffer);
		CHECKVULKANERROR(res);

		t.width = w;
		t.height = h;
	};

	createTarget(m_bloomHalfA, halfW, halfH, "Present Bloom Half A");
	createTarget(m_bloomHalfB, halfW, halfH, "Present Bloom Half B");
	createTarget(m_bloomQuarterA, quarterW, quarterH, "Present Bloom Quarter A");
	createTarget(m_bloomQuarterB, quarterW, quarterH, "Present Bloom Quarter B");

	UpdateBloomDescriptorSets();
	UpdatePostProcessDescriptorSets();
}

void CPresent::DestroyBloomResources()
{
	auto destroyTarget = [&](BLOOM_TARGET& t) {
		if(t.framebuffer != VK_NULL_HANDLE)
		{
			m_context->device.vkDestroyFramebuffer(m_context->device, t.framebuffer, nullptr);
			t.framebuffer = VK_NULL_HANDLE;
		}
		if(t.view != VK_NULL_HANDLE)
		{
			m_context->device.vkDestroyImageView(m_context->device, t.view, nullptr);
			t.view = VK_NULL_HANDLE;
		}
		t.image.Reset();
		t.width = 0;
		t.height = 0;
	};

	destroyTarget(m_bloomHalfA);
	destroyTarget(m_bloomHalfB);
	destroyTarget(m_bloomQuarterA);
	destroyTarget(m_bloomQuarterB);
}

void CPresent::UpdateBloomDescriptorSets()
{
	VkDescriptorImageInfo infos[4] = {};
	infos[0].sampler = m_linearSampler;
	infos[0].imageView = m_resolveImageView;
	infos[0].imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

	infos[1].sampler = m_linearSampler;
	infos[1].imageView = m_bloomHalfA.view;
	infos[1].imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

	infos[2].sampler = m_linearSampler;
	infos[2].imageView = m_bloomHalfB.view;
	infos[2].imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

	infos[3].sampler = m_linearSampler;
	infos[3].imageView = m_bloomQuarterB.view;
	infos[3].imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

	VkDescriptorSet dstSets[4] = {
	    m_bloomDescSetFromResolve,
	    m_bloomDescSetFromHalfA,
	    m_bloomDescSetFromHalfB,
	    m_bloomDescSetFromQuarterB,
	};

	VkWriteDescriptorSet writes[4] = {
	    Framework::Vulkan::WriteDescriptorSet(),
	    Framework::Vulkan::WriteDescriptorSet(),
	    Framework::Vulkan::WriteDescriptorSet(),
	    Framework::Vulkan::WriteDescriptorSet(),
	};

	for(uint32 i = 0; i < 4; i++)
	{
		writes[i].dstSet = dstSets[i];
		writes[i].dstBinding = DESCRIPTOR_LOCATION_BLOOM_SRC;
		writes[i].descriptorCount = 1;
		writes[i].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
		writes[i].pImageInfo = &infos[i];
	}

	m_context->device.vkUpdateDescriptorSets(m_context->device, 4, writes, 0, nullptr);
}

void CPresent::EnsureSsaoResources(uint32 width, uint32 height)
{
	if((m_ssaoDepth.width == width) && (m_ssaoDepth.height == height) &&
	   (m_ssaoDepth.framebuffer != VK_NULL_HANDLE))
	{
		return;
	}

	m_context->device.vkQueueWaitIdle(m_context->queue);
	DestroySsaoResources();

	auto createTarget = [&](BLOOM_TARGET& t, VkFormat fmt, VkRenderPass rp, uint32 w, uint32 h, const char* name) {
		t.image = Framework::Vulkan::CImage(
		    m_context->device, m_context->physicalDeviceMemoryProperties,
		    VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
		    fmt, w, h);
		m_context->annotations.SetImageName(t.image, name);
		t.view = t.image.CreateImageView();

		auto fbInfo = Framework::Vulkan::FramebufferCreateInfo();
		fbInfo.renderPass = rp;
		fbInfo.attachmentCount = 1;
		fbInfo.pAttachments = &t.view;
		fbInfo.width = w;
		fbInfo.height = h;
		fbInfo.layers = 1;

		auto res = m_context->device.vkCreateFramebuffer(m_context->device, &fbInfo, nullptr, &t.framebuffer);
		CHECKVULKANERROR(res);

		t.width = w;
		t.height = h;
	};

	createTarget(m_ssaoDepth, VK_FORMAT_R32_SFLOAT, m_depthRenderPass, width, height, "Present SSAO Linear Depth");
	createTarget(m_ssaoA, VK_FORMAT_R8G8B8A8_UNORM, m_resolveRenderPass, width, height, "Present SSAO A");
	createTarget(m_ssaoB, VK_FORMAT_R8G8B8A8_UNORM, m_resolveRenderPass, width, height, "Present SSAO B");

	UpdateSsaoDescriptorSets();
	UpdatePostProcessDescriptorSets();
}

void CPresent::DestroySsaoResources()
{
	auto destroyTarget = [&](BLOOM_TARGET& t) {
		if(t.framebuffer != VK_NULL_HANDLE)
		{
			m_context->device.vkDestroyFramebuffer(m_context->device, t.framebuffer, nullptr);
			t.framebuffer = VK_NULL_HANDLE;
		}
		if(t.view != VK_NULL_HANDLE)
		{
			m_context->device.vkDestroyImageView(m_context->device, t.view, nullptr);
			t.view = VK_NULL_HANDLE;
		}
		t.image.Reset();
		t.width = 0;
		t.height = 0;
	};

	destroyTarget(m_ssaoDepth);
	destroyTarget(m_ssaoA);
	destroyTarget(m_ssaoB);
}

void CPresent::UpdateSsaoDescriptorSets()
{
	VkDescriptorImageInfo depthInfo = {};
	depthInfo.sampler = m_nearestSampler;
	depthInfo.imageView = m_ssaoDepth.view;
	depthInfo.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

	VkDescriptorImageInfo aoAInfo = {};
	aoAInfo.sampler = m_nearestSampler;
	aoAInfo.imageView = m_ssaoA.view;
	aoAInfo.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

	VkDescriptorImageInfo aoBInfo = {};
	aoBInfo.sampler = m_nearestSampler;
	aoBInfo.imageView = m_ssaoB.view;
	aoBInfo.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

	VkWriteDescriptorSet writes[6] = {
	    Framework::Vulkan::WriteDescriptorSet(),
	    Framework::Vulkan::WriteDescriptorSet(),
	    Framework::Vulkan::WriteDescriptorSet(),
	    Framework::Vulkan::WriteDescriptorSet(),
	    Framework::Vulkan::WriteDescriptorSet(),
	    Framework::Vulkan::WriteDescriptorSet(),
	};

	auto fillWrite = [](VkWriteDescriptorSet& w, VkDescriptorSet set, uint32 binding, const VkDescriptorImageInfo* info) {
		w.dstSet = set;
		w.dstBinding = binding;
		w.descriptorCount = 1;
		w.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
		w.pImageInfo = info;
	};

	fillWrite(writes[0], m_ssaoDescSetCompute, DESCRIPTOR_LOCATION_SSAO_SRC, &depthInfo);
	fillWrite(writes[1], m_ssaoDescSetCompute, DESCRIPTOR_LOCATION_SSAO_DEPTH, &depthInfo);
	fillWrite(writes[2], m_ssaoDescSetBlurH, DESCRIPTOR_LOCATION_SSAO_SRC, &aoAInfo);
	fillWrite(writes[3], m_ssaoDescSetBlurH, DESCRIPTOR_LOCATION_SSAO_DEPTH, &depthInfo);
	fillWrite(writes[4], m_ssaoDescSetBlurV, DESCRIPTOR_LOCATION_SSAO_SRC, &aoBInfo);
	fillWrite(writes[5], m_ssaoDescSetBlurV, DESCRIPTOR_LOCATION_SSAO_DEPTH, &depthInfo);

	m_context->device.vkUpdateDescriptorSets(m_context->device, 6, writes, 0, nullptr);
}

void CPresent::UpdatePostProcessDescriptorSets()
{
	VkImageView bloomHalfView = (m_bloomHalfA.view != VK_NULL_HANDLE) ? m_bloomHalfA.view : m_resolveImageView;
	VkImageView bloomQuarterView = (m_bloomQuarterA.view != VK_NULL_HANDLE) ? m_bloomQuarterA.view : m_resolveImageView;
	VkImageView ssaoView = (m_ssaoA.view != VK_NULL_HANDLE) ? m_ssaoA.view : m_resolveImageView;

	VkDescriptorImageInfo nearestInfo = {};
	nearestInfo.sampler = m_nearestSampler;
	nearestInfo.imageView = m_resolveImageView;
	nearestInfo.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

	VkDescriptorImageInfo linearInfo = {};
	linearInfo.sampler = m_linearSampler;
	linearInfo.imageView = m_resolveImageView;
	linearInfo.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

	VkDescriptorImageInfo bloomHalfInfo = {};
	bloomHalfInfo.sampler = m_linearSampler;
	bloomHalfInfo.imageView = bloomHalfView;
	bloomHalfInfo.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

	VkDescriptorImageInfo bloomQuarterInfo = {};
	bloomQuarterInfo.sampler = m_linearSampler;
	bloomQuarterInfo.imageView = bloomQuarterView;
	bloomQuarterInfo.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

	VkDescriptorImageInfo ssaoInfo = {};
	ssaoInfo.sampler = m_linearSampler;
	ssaoInfo.imageView = ssaoView;
	ssaoInfo.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

	VkWriteDescriptorSet writes[8] = {
	    Framework::Vulkan::WriteDescriptorSet(),
	    Framework::Vulkan::WriteDescriptorSet(),
	    Framework::Vulkan::WriteDescriptorSet(),
	    Framework::Vulkan::WriteDescriptorSet(),
	    Framework::Vulkan::WriteDescriptorSet(),
	    Framework::Vulkan::WriteDescriptorSet(),
	    Framework::Vulkan::WriteDescriptorSet(),
	    Framework::Vulkan::WriteDescriptorSet(),
	};

	writes[0].dstSet = m_postProcessDescSetNearest;
	writes[0].dstBinding = DESCRIPTOR_LOCATION_TEXTURE_RESOLVED;
	writes[0].descriptorCount = 1;
	writes[0].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
	writes[0].pImageInfo = &nearestInfo;

	writes[1].dstSet = m_postProcessDescSetNearest;
	writes[1].dstBinding = DESCRIPTOR_LOCATION_TEXTURE_BLOOM_HALF;
	writes[1].descriptorCount = 1;
	writes[1].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
	writes[1].pImageInfo = &bloomHalfInfo;

	writes[2].dstSet = m_postProcessDescSetNearest;
	writes[2].dstBinding = DESCRIPTOR_LOCATION_TEXTURE_BLOOM_QUARTER;
	writes[2].descriptorCount = 1;
	writes[2].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
	writes[2].pImageInfo = &bloomQuarterInfo;

	writes[3].dstSet = m_postProcessDescSetNearest;
	writes[3].dstBinding = DESCRIPTOR_LOCATION_TEXTURE_SSAO;
	writes[3].descriptorCount = 1;
	writes[3].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
	writes[3].pImageInfo = &ssaoInfo;

	writes[4].dstSet = m_postProcessDescSetLinear;
	writes[4].dstBinding = DESCRIPTOR_LOCATION_TEXTURE_RESOLVED;
	writes[4].descriptorCount = 1;
	writes[4].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
	writes[4].pImageInfo = &linearInfo;

	writes[5].dstSet = m_postProcessDescSetLinear;
	writes[5].dstBinding = DESCRIPTOR_LOCATION_TEXTURE_BLOOM_HALF;
	writes[5].descriptorCount = 1;
	writes[5].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
	writes[5].pImageInfo = &bloomHalfInfo;

	writes[6].dstSet = m_postProcessDescSetLinear;
	writes[6].dstBinding = DESCRIPTOR_LOCATION_TEXTURE_BLOOM_QUARTER;
	writes[6].descriptorCount = 1;
	writes[6].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
	writes[6].pImageInfo = &bloomQuarterInfo;

	writes[7].dstSet = m_postProcessDescSetLinear;
	writes[7].dstBinding = DESCRIPTOR_LOCATION_TEXTURE_SSAO;
	writes[7].descriptorCount = 1;
	writes[7].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
	writes[7].pImageInfo = &ssaoInfo;

	m_context->device.vkUpdateDescriptorSets(m_context->device, 8, writes, 0, nullptr);
}

PIPELINE CPresent::CreateDrawPipeline(const PIPELINE_CAPS& caps)
{
	PIPELINE drawPipeline;

	auto vertexShader = CreateVertexShader();
	auto fragmentShader = CreateFragmentShader(caps);

	auto result = VK_SUCCESS;

	{
		std::vector<VkDescriptorSetLayoutBinding> setLayoutBindings;

		{
			VkDescriptorSetLayoutBinding setLayoutBinding = {};
			setLayoutBinding.binding = DESCRIPTOR_LOCATION_BUFFER_MEMORY;
			setLayoutBinding.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
			setLayoutBinding.descriptorCount = 1;
			setLayoutBinding.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
			setLayoutBindings.push_back(setLayoutBinding);
		}

		{
			VkDescriptorSetLayoutBinding setLayoutBinding = {};
			setLayoutBinding.binding = DESCRIPTOR_LOCATION_IMAGE_SWIZZLETABLE;
			setLayoutBinding.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
			setLayoutBinding.descriptorCount = 1;
			setLayoutBinding.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
			setLayoutBindings.push_back(setLayoutBinding);
		}

		auto setLayoutCreateInfo = Framework::Vulkan::DescriptorSetLayoutCreateInfo();
		setLayoutCreateInfo.bindingCount = static_cast<uint32>(setLayoutBindings.size());
		setLayoutCreateInfo.pBindings = setLayoutBindings.data();

		result = m_context->device.vkCreateDescriptorSetLayout(m_context->device, &setLayoutCreateInfo, nullptr, &drawPipeline.descriptorSetLayout);
		CHECKVULKANERROR(result);
	}

	{
		VkPushConstantRange pushConstantInfo = {};
		pushConstantInfo.stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
		pushConstantInfo.offset = 0;
		pushConstantInfo.size = sizeof(PRESENT_PARAMS);

		auto pipelineLayoutCreateInfo = Framework::Vulkan::PipelineLayoutCreateInfo();
		pipelineLayoutCreateInfo.pushConstantRangeCount = 1;
		pipelineLayoutCreateInfo.pPushConstantRanges = &pushConstantInfo;
		pipelineLayoutCreateInfo.setLayoutCount = 1;
		pipelineLayoutCreateInfo.pSetLayouts = &drawPipeline.descriptorSetLayout;

		result = m_context->device.vkCreatePipelineLayout(m_context->device, &pipelineLayoutCreateInfo, nullptr, &drawPipeline.pipelineLayout);
		CHECKVULKANERROR(result);
	}

	auto inputAssemblyInfo = Framework::Vulkan::PipelineInputAssemblyStateCreateInfo();
	inputAssemblyInfo.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP;

	std::vector<VkVertexInputAttributeDescription> vertexAttributes;

	{
		VkVertexInputAttributeDescription positionVertexAttributeDesc = {};
		positionVertexAttributeDesc.format = VK_FORMAT_R32G32_SFLOAT;
		positionVertexAttributeDesc.offset = offsetof(PRESENT_VERTEX, x);
		positionVertexAttributeDesc.location = 0;
		vertexAttributes.push_back(positionVertexAttributeDesc);
	}

	{
		VkVertexInputAttributeDescription texCoordVertexAttributeDesc = {};
		texCoordVertexAttributeDesc.format = VK_FORMAT_R32G32_SFLOAT;
		texCoordVertexAttributeDesc.offset = offsetof(PRESENT_VERTEX, u);
		texCoordVertexAttributeDesc.location = 1;
		vertexAttributes.push_back(texCoordVertexAttributeDesc);
	}

	VkVertexInputBindingDescription binding = {};
	binding.stride = sizeof(PRESENT_VERTEX);
	binding.inputRate = VK_VERTEX_INPUT_RATE_VERTEX;

	auto vertexInputInfo = Framework::Vulkan::PipelineVertexInputStateCreateInfo();
	vertexInputInfo.vertexBindingDescriptionCount = 1;
	vertexInputInfo.pVertexBindingDescriptions = &binding;
	vertexInputInfo.vertexAttributeDescriptionCount = vertexAttributes.size();
	vertexInputInfo.pVertexAttributeDescriptions = vertexAttributes.data();

	auto rasterStateInfo = Framework::Vulkan::PipelineRasterizationStateCreateInfo();
	rasterStateInfo.polygonMode = VK_POLYGON_MODE_FILL;
	rasterStateInfo.cullMode = VK_CULL_MODE_NONE;
	rasterStateInfo.lineWidth = 1.0f;

	VkPipelineColorBlendAttachmentState blendAttachment = {};
	blendAttachment.colorWriteMask = 0xF;
	switch(caps.blendMode)
	{
	case BLEND_MODE_NONE:
		break;
	case BLEND_MODE_SRC_ALPHA:
		blendAttachment.blendEnable = true;
		blendAttachment.srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
		blendAttachment.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
		break;
	case BLEND_MODE_CST_ALPHA:
		blendAttachment.blendEnable = true;
		blendAttachment.srcColorBlendFactor = VK_BLEND_FACTOR_CONSTANT_COLOR;
		blendAttachment.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_COLOR;
	}

	auto colorBlendStateInfo = Framework::Vulkan::PipelineColorBlendStateCreateInfo();
	colorBlendStateInfo.attachmentCount = 1;
	colorBlendStateInfo.pAttachments = &blendAttachment;

	auto viewportStateInfo = Framework::Vulkan::PipelineViewportStateCreateInfo();
	viewportStateInfo.viewportCount = 1;
	viewportStateInfo.scissorCount = 1;

	auto depthStencilStateInfo = Framework::Vulkan::PipelineDepthStencilStateCreateInfo();

	auto multisampleStateInfo = Framework::Vulkan::PipelineMultisampleStateCreateInfo();
	multisampleStateInfo.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;

	static const VkDynamicState dynamicStates[] =
	    {
	        VK_DYNAMIC_STATE_VIEWPORT,
	        VK_DYNAMIC_STATE_SCISSOR,
	        VK_DYNAMIC_STATE_BLEND_CONSTANTS,
	    };
	auto dynamicStateInfo = Framework::Vulkan::PipelineDynamicStateCreateInfo();
	dynamicStateInfo.pDynamicStates = dynamicStates;
	dynamicStateInfo.dynamicStateCount = sizeof(dynamicStates) / sizeof(dynamicStates[0]);

	VkPipelineShaderStageCreateInfo shaderStages[2] =
	    {
	        {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO},
	        {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO},
	    };

	shaderStages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
	shaderStages[0].module = vertexShader;
	shaderStages[0].pName = "main";
	shaderStages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
	shaderStages[1].module = fragmentShader;
	shaderStages[1].pName = "main";

	auto pipelineCreateInfo = Framework::Vulkan::GraphicsPipelineCreateInfo();
	pipelineCreateInfo.stageCount = 2;
	pipelineCreateInfo.pStages = shaderStages;
	pipelineCreateInfo.pInputAssemblyState = &inputAssemblyInfo;
	pipelineCreateInfo.pVertexInputState = &vertexInputInfo;
	pipelineCreateInfo.pRasterizationState = &rasterStateInfo;
	pipelineCreateInfo.pColorBlendState = &colorBlendStateInfo;
	pipelineCreateInfo.pViewportState = &viewportStateInfo;
	pipelineCreateInfo.pDepthStencilState = &depthStencilStateInfo;
	pipelineCreateInfo.pMultisampleState = &multisampleStateInfo;
	pipelineCreateInfo.pDynamicState = &dynamicStateInfo;
	pipelineCreateInfo.renderPass = m_resolveRenderPass;
	pipelineCreateInfo.layout = drawPipeline.pipelineLayout;

	result = m_context->device.vkCreateGraphicsPipelines(m_context->device, VK_NULL_HANDLE, 1, &pipelineCreateInfo, nullptr, &drawPipeline.pipeline);
	CHECKVULKANERROR(result);

	return drawPipeline;
}

Framework::Vulkan::CShaderModule CPresent::CreateVertexShader()
{
	using namespace Nuanceur;

	auto b = CShaderBuilder();

	{
		auto inputPosition = CFloat4Lvalue(b.CreateInput(Nuanceur::SEMANTIC_POSITION));
		auto inputTexCoord = CFloat4Lvalue(b.CreateInput(Nuanceur::SEMANTIC_TEXCOORD));

		auto outputPosition = CFloat4Lvalue(b.CreateOutput(Nuanceur::SEMANTIC_SYSTEM_POSITION));
		auto outputTexCoord = CFloat4Lvalue(b.CreateOutput(Nuanceur::SEMANTIC_TEXCOORD));

		auto presentParams = CInt4Lvalue(b.CreateUniformInt4("presentParams", Nuanceur::UNIFORM_UNIT_PUSHCONSTANT));
		auto presentRectParams = CInt4Lvalue(b.CreateUniformInt4("presentRectParams", Nuanceur::UNIFORM_UNIT_PUSHCONSTANT));
		auto dispSize = presentParams->zw();
		auto layerPos = presentRectParams->xy();
		auto layerSize = presentRectParams->zw();

		auto localPos = (inputPosition->xy() * ToFloat(layerSize)) + ToFloat(layerPos);

		auto projScale = NewFloat2(b, 2, 2) / ToFloat(dispSize);
		auto projOffset = NewFloat2(b, -1, -1);
		auto projPos = (localPos * projScale) + projOffset;

		outputPosition = NewFloat4(projPos, NewFloat2(b, 0.0f, 1.0f));
		outputTexCoord = inputTexCoord->xyzw();
	}

	Framework::CMemStream shaderStream;
	Nuanceur::CSpirvShaderGenerator::Generate(shaderStream, b, Nuanceur::CSpirvShaderGenerator::SHADER_TYPE_VERTEX);
	shaderStream.Seek(0, Framework::STREAM_SEEK_SET);
	return Framework::Vulkan::CShaderModule(m_context->device, shaderStream);
}

Framework::Vulkan::CShaderModule CPresent::CreateFragmentShader(const PIPELINE_CAPS& caps)
{
	using namespace Nuanceur;

	auto b = CShaderBuilder();

	{
		auto inputPosition = CFloat4Lvalue(b.CreateInput(Nuanceur::SEMANTIC_SYSTEM_POSITION));
		auto inputTexCoord = CFloat4Lvalue(b.CreateInput(Nuanceur::SEMANTIC_TEXCOORD));

		auto outputColor = CFloat4Lvalue(b.CreateOutput(Nuanceur::SEMANTIC_SYSTEM_COLOR));
		auto memoryBuffer = CArrayUintValue(b.CreateUniformArrayUint("memoryBuffer", DESCRIPTOR_LOCATION_BUFFER_MEMORY));
		auto swizzleTable = CImageUint2DValue(b.CreateImage2DUint(DESCRIPTOR_LOCATION_IMAGE_SWIZZLETABLE));

		auto presentBufParams = CInt4Lvalue(b.CreateUniformInt4("presentBufParams", Nuanceur::UNIFORM_UNIT_PUSHCONSTANT));
		auto presentRectParams = CInt4Lvalue(b.CreateUniformInt4("presentRectParams", Nuanceur::UNIFORM_UNIT_PUSHCONSTANT));
		auto bufAddress = presentBufParams->x();
		auto bufWidth = presentBufParams->y();
		auto layerSize = presentRectParams->zw();

		const uint32 scaleNum = m_context->resolutionScaleNum;
		const uint32 scaleDen = m_context->resolutionScaleDen;
		const uint32 planeCount = m_context->GetPlaneCount();
		const bool isScaled = (planeCount > 1);

		auto hrLayerSize = CInt2Lvalue(b.CreateVariableInt("hrLayerSize"));
		if(isScaled)
		{
			auto scaled = layerSize * NewInt2(b, static_cast<int32>(scaleNum), static_cast<int32>(scaleNum));
			if(scaleDen > 1)
			{
				hrLayerSize = scaled / NewInt2(b, static_cast<int32>(scaleDen), static_cast<int32>(scaleDen));
			}
			else
			{
				hrLayerSize = scaled;
			}
		}
		else
		{
			hrLayerSize = layerSize;
		}

		auto maxX = hrLayerSize->x() - NewInt(b, 1);
		auto maxY = hrLayerSize->y() - NewInt(b, 1);
		auto screenPos = ToInt(inputTexCoord->xy() * ToFloat(hrLayerSize));
		auto clampedX = Clamp(screenPos->x(), NewInt(b, 0), maxX);
		auto clampedY = Clamp(screenPos->y(), NewInt(b, 0), maxY);
		auto ps2Pos = CInt2Lvalue(b.CreateTemporaryInt());
		auto plane = CIntLvalue(b.CreateTemporaryInt());
		CMemoryUtils::SplitScaledPos(b, NewInt2(clampedX, clampedY), scaleNum, scaleDen, ps2Pos, plane);

		switch(caps.bufPsm)
		{
		default:
			assert(false);
			[[fallthrough]];
		case CGSHandler::PSMCT32:
		case CGSHandler::PSMCT24:
		{
			auto address = CMemoryUtils::ScaleByteAddress(
			    b, CMemoryUtils::GetPixelAddress<CGsPixelFormats::STORAGEPSMCT32>(b, swizzleTable, bufAddress, bufWidth, ps2Pos),
			    plane, planeCount);
			auto imageColor = CMemoryUtils::Memory_Read32(b, memoryBuffer, address);
			outputColor = CMemoryUtils::PSM32ToVec4(b, imageColor);
		}
		break;
		case CGSHandler::PSMCT16:
		case CGSHandler::PSMCT16S:
		{
			auto address = CMemoryUtils::ScaleByteAddress(
			    b, CMemoryUtils::GetPixelAddress<CGsPixelFormats::STORAGEPSMCT16>(b, swizzleTable, bufAddress, bufWidth, ps2Pos),
			    plane, planeCount);
			auto imageColor = CMemoryUtils::Memory_Read16(b, memoryBuffer, address);
			outputColor = CMemoryUtils::PSM16ToVec4(b, imageColor);
		}
		break;
		}
	}

	Framework::CMemStream shaderStream;
	Nuanceur::CSpirvShaderGenerator::Generate(shaderStream, b, Nuanceur::CSpirvShaderGenerator::SHADER_TYPE_FRAGMENT);
	shaderStream.Seek(0, Framework::STREAM_SEEK_SET);
	return Framework::Vulkan::CShaderModule(m_context->device, shaderStream);
}

PIPELINE CPresent::CreatePostProcessPipeline(const POSTPROCESS_CAPS& caps)
{
	PIPELINE drawPipeline;
	// m_postProcessDescSetLayout is owned by CPresent, keep pipeline.descriptorSetLayout null to avoid double destroy.

	auto vertexShader = CreatePostProcessVertexShader();
	auto fragmentShader = CreatePostProcessFragmentShader(caps);

	VkPushConstantRange pushConstantInfo = {};
	pushConstantInfo.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
	pushConstantInfo.offset = 0;
	pushConstantInfo.size = sizeof(POSTPROCESS_PARAMS);

	auto pipelineLayoutCreateInfo = Framework::Vulkan::PipelineLayoutCreateInfo();
	pipelineLayoutCreateInfo.pushConstantRangeCount = 1;
	pipelineLayoutCreateInfo.pPushConstantRanges = &pushConstantInfo;
	pipelineLayoutCreateInfo.setLayoutCount = 1;
	pipelineLayoutCreateInfo.pSetLayouts = &m_postProcessDescSetLayout;

	auto result = m_context->device.vkCreatePipelineLayout(m_context->device, &pipelineLayoutCreateInfo, nullptr, &drawPipeline.pipelineLayout);
	CHECKVULKANERROR(result);

	auto inputAssemblyInfo = Framework::Vulkan::PipelineInputAssemblyStateCreateInfo();
	inputAssemblyInfo.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP;

	std::vector<VkVertexInputAttributeDescription> vertexAttributes;
	{
		VkVertexInputAttributeDescription posAttr = {};
		posAttr.format = VK_FORMAT_R32G32_SFLOAT;
		posAttr.offset = offsetof(PRESENT_VERTEX, x);
		posAttr.location = 0;
		vertexAttributes.push_back(posAttr);

		VkVertexInputAttributeDescription uvAttr = {};
		uvAttr.format = VK_FORMAT_R32G32_SFLOAT;
		uvAttr.offset = offsetof(PRESENT_VERTEX, u);
		uvAttr.location = 1;
		vertexAttributes.push_back(uvAttr);
	}

	VkVertexInputBindingDescription binding = {};
	binding.stride = sizeof(PRESENT_VERTEX);
	binding.inputRate = VK_VERTEX_INPUT_RATE_VERTEX;

	auto vertexInputInfo = Framework::Vulkan::PipelineVertexInputStateCreateInfo();
	vertexInputInfo.vertexBindingDescriptionCount = 1;
	vertexInputInfo.pVertexBindingDescriptions = &binding;
	vertexInputInfo.vertexAttributeDescriptionCount = static_cast<uint32_t>(vertexAttributes.size());
	vertexInputInfo.pVertexAttributeDescriptions = vertexAttributes.data();

	auto rasterStateInfo = Framework::Vulkan::PipelineRasterizationStateCreateInfo();
	rasterStateInfo.polygonMode = VK_POLYGON_MODE_FILL;
	rasterStateInfo.cullMode = VK_CULL_MODE_NONE;
	rasterStateInfo.lineWidth = 1.0f;

	VkPipelineColorBlendAttachmentState blendAttachment = {};
	blendAttachment.colorWriteMask = 0xF;

	auto colorBlendStateInfo = Framework::Vulkan::PipelineColorBlendStateCreateInfo();
	colorBlendStateInfo.attachmentCount = 1;
	colorBlendStateInfo.pAttachments = &blendAttachment;

	auto viewportStateInfo = Framework::Vulkan::PipelineViewportStateCreateInfo();
	viewportStateInfo.viewportCount = 1;
	viewportStateInfo.scissorCount = 1;

	auto depthStencilStateInfo = Framework::Vulkan::PipelineDepthStencilStateCreateInfo();

	auto multisampleStateInfo = Framework::Vulkan::PipelineMultisampleStateCreateInfo();
	multisampleStateInfo.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;

	static const VkDynamicState dynamicStates[] = {
	    VK_DYNAMIC_STATE_VIEWPORT,
	    VK_DYNAMIC_STATE_SCISSOR,
	};
	auto dynamicStateInfo = Framework::Vulkan::PipelineDynamicStateCreateInfo();
	dynamicStateInfo.pDynamicStates = dynamicStates;
	dynamicStateInfo.dynamicStateCount = sizeof(dynamicStates) / sizeof(dynamicStates[0]);

	VkPipelineShaderStageCreateInfo shaderStages[2] = {
	    {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO},
	    {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO},
	};
	shaderStages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
	shaderStages[0].module = vertexShader;
	shaderStages[0].pName = "main";
	shaderStages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
	shaderStages[1].module = fragmentShader;
	shaderStages[1].pName = "main";

	auto pipelineCreateInfo = Framework::Vulkan::GraphicsPipelineCreateInfo();
	pipelineCreateInfo.stageCount = 2;
	pipelineCreateInfo.pStages = shaderStages;
	pipelineCreateInfo.pInputAssemblyState = &inputAssemblyInfo;
	pipelineCreateInfo.pVertexInputState = &vertexInputInfo;
	pipelineCreateInfo.pRasterizationState = &rasterStateInfo;
	pipelineCreateInfo.pColorBlendState = &colorBlendStateInfo;
	pipelineCreateInfo.pViewportState = &viewportStateInfo;
	pipelineCreateInfo.pDepthStencilState = &depthStencilStateInfo;
	pipelineCreateInfo.pMultisampleState = &multisampleStateInfo;
	pipelineCreateInfo.pDynamicState = &dynamicStateInfo;
	pipelineCreateInfo.renderPass = m_renderPass;
	pipelineCreateInfo.layout = drawPipeline.pipelineLayout;

	result = m_context->device.vkCreateGraphicsPipelines(m_context->device, VK_NULL_HANDLE, 1, &pipelineCreateInfo, nullptr, &drawPipeline.pipeline);
	CHECKVULKANERROR(result);

	return drawPipeline;
}

Framework::Vulkan::CShaderModule CPresent::CreatePostProcessVertexShader()
{
	using namespace Nuanceur;

	auto b = CShaderBuilder();
	{
		auto inputPosition = CFloat4Lvalue(b.CreateInput(Nuanceur::SEMANTIC_POSITION));
		auto inputTexCoord = CFloat4Lvalue(b.CreateInput(Nuanceur::SEMANTIC_TEXCOORD));

		auto outputPosition = CFloat4Lvalue(b.CreateOutput(Nuanceur::SEMANTIC_SYSTEM_POSITION));
		auto outputTexCoord = CFloat4Lvalue(b.CreateOutput(Nuanceur::SEMANTIC_TEXCOORD));

		auto projPos = (inputPosition->xy() * NewFloat2(b, 2.0f, 2.0f)) + NewFloat2(b, -1.0f, -1.0f);
		outputPosition = NewFloat4(projPos, NewFloat2(b, 0.0f, 1.0f));
		outputTexCoord = inputTexCoord->xyzw();
	}

	Framework::CMemStream shaderStream;
	Nuanceur::CSpirvShaderGenerator::Generate(shaderStream, b, Nuanceur::CSpirvShaderGenerator::SHADER_TYPE_VERTEX);
	shaderStream.Seek(0, Framework::STREAM_SEEK_SET);
	return Framework::Vulkan::CShaderModule(m_context->device, shaderStream);
}

Framework::Vulkan::CShaderModule CPresent::CreatePostProcessFragmentShader(const POSTPROCESS_CAPS& caps)
{
	using namespace Nuanceur;

	auto b = CShaderBuilder();
	{
		auto inputTexCoord = CFloat4Lvalue(b.CreateInput(Nuanceur::SEMANTIC_TEXCOORD));
		auto outputColor = CFloat4Lvalue(b.CreateOutput(Nuanceur::SEMANTIC_SYSTEM_COLOR));
		auto resolvedTex = CTexture2DValue(b.CreateTexture2D(DESCRIPTOR_LOCATION_TEXTURE_RESOLVED));

		auto ppParams = CInt4Lvalue(b.CreateUniformInt4("ppParams", Nuanceur::UNIFORM_UNIT_PUSHCONSTANT));
		auto srcSizeF = ToFloat(ppParams->xy());
		auto vpSizeF = ToFloat(ppParams->zw());

		auto minF = [&](CFloatValue a, CFloatValue bv) -> CFloatRvalue {
			return ((a + bv) - Abs(a - bv)) * NewFloat(b, 0.5f);
		};
		auto maxF = [&](CFloatValue a, CFloatValue bv) -> CFloatRvalue {
			return ((a + bv) + Abs(a - bv)) * NewFloat(b, 0.5f);
		};
		auto clampF = [&](CFloatValue x, CFloatValue lo, CFloatValue hi) -> CFloatRvalue {
			return minF(maxF(x, lo), hi);
		};

		auto zero = NewFloat(b, 0.0f);
		auto one = NewFloat(b, 1.0f);

		// Adaptive SSAA downsampling when internal resolution exceeds viewport resolution:
		//   ssaaMode 0: 1-tap (upscaling or 1:1)
		//   ssaaMode 1: 4-tap Rotated-Grid SSAA (1.05x..2.25x downscale)
		//   ssaaMode 2: 9-tap 3x3 tent-weighted SSAA (>2.25x downscale, e.g. 4x->720p, 8x->1080p)
		auto sampleRgss = [&](CFloatValue su, CFloatValue sv) -> CFloat4Rvalue {
			auto scaleX = srcSizeF->x() / vpSizeF->x();
			auto scaleY = srcSizeF->y() / vpSizeF->y();
			auto rX = maxF(scaleX - one, zero) * NewFloat(b, 0.5f) / srcSizeF->x();
			auto rY = maxF(scaleY - one, zero) * NewFloat(b, 0.5f) / srcSizeF->y();
			auto rXMinor = rX * NewFloat(b, 0.35f);
			auto rYMinor = rY * NewFloat(b, 0.35f);
			auto t0 = Sample(resolvedTex, NewFloat2(su - rX, sv - rYMinor));
			auto t1 = Sample(resolvedTex, NewFloat2(su + rXMinor, sv - rY));
			auto t2 = Sample(resolvedTex, NewFloat2(su - rXMinor, sv + rY));
			auto t3 = Sample(resolvedTex, NewFloat2(su + rX, sv + rYMinor));
			return (t0 + t1 + t2 + t3) * NewFloat4(b, 0.25f, 0.25f, 0.25f, 0.25f);
		};

		auto sampleSsaa = [&](CFloatValue su, CFloatValue sv) -> CFloat4Rvalue {
			if(caps.ssaaMode == 2)
			{
				auto scaleX = srcSizeF->x() / vpSizeF->x();
				auto scaleY = srcSizeF->y() / vpSizeF->y();
				auto rX = maxF(scaleX - one, zero) * NewFloat(b, 0.40f) / srcSizeF->x();
				auto rY = maxF(scaleY - one, zero) * NewFloat(b, 0.40f) / srcSizeF->y();
				auto c = Sample(resolvedTex, NewFloat2(su, sv));
				auto n = Sample(resolvedTex, NewFloat2(su, sv - rY));
				auto s = Sample(resolvedTex, NewFloat2(su, sv + rY));
				auto w = Sample(resolvedTex, NewFloat2(su - rX, sv));
				auto e = Sample(resolvedTex, NewFloat2(su + rX, sv));
				auto nw = Sample(resolvedTex, NewFloat2(su - rX, sv - rY));
				auto ne = Sample(resolvedTex, NewFloat2(su + rX, sv - rY));
				auto sw = Sample(resolvedTex, NewFloat2(su - rX, sv + rY));
				auto se = Sample(resolvedTex, NewFloat2(su + rX, sv + rY));
				auto wCenter = NewFloat4(b, 0.20f, 0.20f, 0.20f, 0.20f);
				auto wCard = NewFloat4(b, 0.125f, 0.125f, 0.125f, 0.125f);
				auto wCorner = NewFloat4(b, 0.075f, 0.075f, 0.075f, 0.075f);
				return (c * wCenter) + ((n + s + w + e) * wCard) + ((nw + ne + sw + se) * wCorner);
			}
			else if(caps.ssaaMode == 1)
			{
				return sampleRgss(su, sv);
			}
			return Sample(resolvedTex, NewFloat2(su, sv));
		};

		// Neighbor tap for CAS/FXAA: full RGSS when downsampling so edges are evaluated on resolved pixels
		auto sampleNeighbor = [&](CFloatValue su, CFloatValue sv) -> CFloat4Rvalue {
			if(caps.ssaaMode >= 1)
			{
				return sampleRgss(su, sv);
			}
			return Sample(resolvedTex, NewFloat2(su, sv));
		};

		auto stepX = one / minF(srcSizeF->x(), vpSizeF->x());
		auto stepY = one / minF(srcSizeF->y(), vpSizeF->y());

		auto baseColor = CFloat4Lvalue(b.CreateVariableFloat("baseColor"));
		const bool runGentleCas = (caps.visualEnhancement != 0) && (caps.postProcessMode == CGSHandler::POSTPROCESS_BILINEAR);

		if(runGentleCas)
		{
			// Gentle AMD FidelityFX CAS (0.30 strength) stacked with Modern Arcade when base mode is Bilinear
			auto u = inputTexCoord->x();
			auto v = inputTexCoord->y();

			auto c = sampleSsaa(u, v);
			auto n = sampleNeighbor(u, v - stepY);
			auto s = sampleNeighbor(u, v + stepY);
			auto w = sampleNeighbor(u - stepX, v);
			auto e = sampleNeighbor(u + stepX, v);

			auto casChannel = [&](CFloatValue cc, CFloatValue cn, CFloatValue cs, CFloatValue cw, CFloatValue ce) -> CFloatRvalue {
				auto mn = minF(cc, minF(minF(cn, cs), minF(cw, ce)));
				auto mx = maxF(cc, maxF(maxF(cn, cs), maxF(cw, ce)));
				auto amp = clampF(minF(mn, one - mx) / maxF(mx, NewFloat(b, 1e-4f)), zero, one);
				auto s0 = (amp + NewFloat(b, 0.5f)) * NewFloat(b, 0.5f);
				auto s1 = (s0 + (amp / s0)) * NewFloat(b, 0.5f);
				auto ampSqrt = clampF(minF((s1 + (amp / s1)) * NewFloat(b, 0.5f), amp * NewFloat(b, 8.0f)), zero, one);
				auto weight = ampSqrt * NewFloat(b, -0.140845f);
				auto num = cc + ((cn + cs + cw + ce) * weight);
				auto den = one + (NewFloat(b, 4.0f) * weight);
				return clampF(num / den, zero, one);
			};

			auto outR = casChannel(c->x(), n->x(), s->x(), w->x(), e->x());
			auto outG = casChannel(c->y(), n->y(), s->y(), w->y(), e->y());
			auto outB = casChannel(c->z(), n->z(), s->z(), w->z(), e->z());
			baseColor = NewFloat4(outR, outG, outB, one);
		}
		else
		{
			switch(caps.postProcessMode)
			{
			default:
			case CGSHandler::POSTPROCESS_NONE:
			case CGSHandler::POSTPROCESS_BILINEAR:
			{
				baseColor = sampleSsaa(inputTexCoord->x(), inputTexCoord->y());
			}
			break;

			case CGSHandler::POSTPROCESS_SHARP_BILINEAR:
			{
				if(caps.ssaaMode > 0)
				{
					baseColor = sampleSsaa(inputTexCoord->x(), inputTexCoord->y());
				}
				else
				{
					auto half = NewFloat(b, 0.5f);
					auto scaleX = maxF(vpSizeF->x() / srcSizeF->x(), one);
					auto scaleY = maxF(vpSizeF->y() / srcSizeF->y(), one);
					auto px = clampF((inputTexCoord->x() * srcSizeF->x()) - half, zero, srcSizeF->x() - one);
					auto py = clampF((inputTexCoord->y() * srcSizeF->y()) - half, zero, srcSizeF->y() - one);
					auto x0 = ToFloat(ToInt(px));
					auto y0 = ToFloat(ToInt(py));
					auto fx = clampF((((px - x0) - half) * scaleX) + half, zero, one);
					auto fy = clampF((((py - y0) - half) * scaleY) + half, zero, one);
					auto uSharp = (x0 + half + fx) / srcSizeF->x();
					auto vSharp = (y0 + half + fy) / srcSizeF->y();
					baseColor = Sample(resolvedTex, NewFloat2(uSharp, vSharp));
				}
			}
			break;

			case CGSHandler::POSTPROCESS_CAS:
			{
				// AMD FidelityFX Contrast Adaptive Sharpening (output-pitch with SSAA when downsampling)
				auto u = inputTexCoord->x();
				auto v = inputTexCoord->y();

				auto c = sampleSsaa(u, v);
				auto n = sampleNeighbor(u, v - stepY);
				auto s = sampleNeighbor(u, v + stepY);
				auto w = sampleNeighbor(u - stepX, v);
				auto e = sampleNeighbor(u + stepX, v);

				auto casChannel = [&](CFloatValue cc, CFloatValue cn, CFloatValue cs, CFloatValue cw, CFloatValue ce) -> CFloatRvalue {
					auto mn = minF(cc, minF(minF(cn, cs), minF(cw, ce)));
					auto mx = maxF(cc, maxF(maxF(cn, cs), maxF(cw, ce)));
					auto amp = clampF(minF(mn, one - mx) / maxF(mx, NewFloat(b, 1e-4f)), zero, one);
					auto s0 = (amp + NewFloat(b, 0.5f)) * NewFloat(b, 0.5f);
					auto s1 = (s0 + (amp / s0)) * NewFloat(b, 0.5f);
					auto ampSqrt = clampF(minF((s1 + (amp / s1)) * NewFloat(b, 0.5f), amp * NewFloat(b, 8.0f)), zero, one);
					auto weight = ampSqrt * NewFloat(b, -0.17857f);
					auto num = cc + ((cn + cs + cw + ce) * weight);
					auto den = one + (NewFloat(b, 4.0f) * weight);
					return clampF(num / den, zero, one);
				};

				auto outR = casChannel(c->x(), n->x(), s->x(), w->x(), e->x());
				auto outG = casChannel(c->y(), n->y(), s->y(), w->y(), e->y());
				auto outB = casChannel(c->z(), n->z(), s->z(), w->z(), e->z());
				baseColor = NewFloat4(outR, outG, outB, one);
			}
			break;

			case CGSHandler::POSTPROCESS_FXAA:
			{
				// Fast luminance-based edge-directed FXAA (output-pitch with SSAA when downsampling)
				auto u = inputTexCoord->x();
				auto v = inputTexCoord->y();

				auto rgbM = sampleSsaa(u, v);
				auto rgbNW = sampleNeighbor(u - stepX, v - stepY);
				auto rgbNE = sampleNeighbor(u + stepX, v - stepY);
				auto rgbSW = sampleNeighbor(u - stepX, v + stepY);
				auto rgbSE = sampleNeighbor(u + stepX, v + stepY);

				auto calcLuma = [&](CFloat4Value col) -> CFloatRvalue {
					return (col->x() * NewFloat(b, 0.299f)) + (col->y() * NewFloat(b, 0.587f)) + (col->z() * NewFloat(b, 0.114f));
				};

				auto lumaM = calcLuma(rgbM);
				auto lumaNW = calcLuma(rgbNW);
				auto lumaNE = calcLuma(rgbNE);
				auto lumaSW = calcLuma(rgbSW);
				auto lumaSE = calcLuma(rgbSE);

				auto lumaMin = minF(lumaM, minF(minF(lumaNW, lumaNE), minF(lumaSW, lumaSE)));
				auto lumaMax = maxF(lumaM, maxF(maxF(lumaNW, lumaNE), maxF(lumaSW, lumaSE)));

				auto dirX0 = (lumaSW + lumaSE) - (lumaNW + lumaNE);
				auto dirY0 = (lumaNW + lumaSW) - (lumaNE + lumaSE);

				auto dirReduce = maxF((lumaNW + lumaNE + lumaSW + lumaSE) * NewFloat(b, 0.03125f), NewFloat(b, 0.0078125f));
				auto rcpDirMin = one / (minF(Abs(dirX0), Abs(dirY0)) + dirReduce);

				auto dirX = clampF(dirX0 * rcpDirMin, NewFloat(b, -8.0f), NewFloat(b, 8.0f)) * stepX;
				auto dirY = clampF(dirY0 * rcpDirMin, NewFloat(b, -8.0f), NewFloat(b, 8.0f)) * stepY;

				auto t1 = sampleNeighbor(u + (dirX * NewFloat(b, -0.1666667f)), v + (dirY * NewFloat(b, -0.1666667f)));
				auto t2 = sampleNeighbor(u + (dirX * NewFloat(b, 0.1666667f)), v + (dirY * NewFloat(b, 0.1666667f)));
				auto rgbA = (t1 + t2) * NewFloat4(b, 0.5f, 0.5f, 0.5f, 0.5f);

				auto t3 = sampleNeighbor(u + (dirX * NewFloat(b, -0.5f)), v + (dirY * NewFloat(b, -0.5f)));
				auto t4 = sampleNeighbor(u + (dirX * NewFloat(b, 0.5f)), v + (dirY * NewFloat(b, 0.5f)));
				auto rgbB = (rgbA * NewFloat4(b, 0.5f, 0.5f, 0.5f, 0.5f)) + ((t3 + t4) * NewFloat4(b, 0.25f, 0.25f, 0.25f, 0.25f));

				auto lumaB = calcLuma(rgbB);

				auto fxaaColor = CFloat4Lvalue(b.CreateVariableFloat("fxaaColor"));
				fxaaColor = rgbB;
				BeginIf(b, (lumaB < lumaMin) || (lumaMax < lumaB));
				{
					fxaaColor = rgbA;
				}
				EndIf(b);

				baseColor = NewFloat4(fxaaColor->xyz(), rgbM->w());
			}
			break;
			}
		}

		if(caps.visualEnhancement != 0)
		{
			// Modern Arcade enhancement: CRT gamma + contrast curve + saturation-aware vibrance + dual-tier bloom
			auto bloomHalfTex = CTexture2DValue(b.CreateTexture2D(DESCRIPTOR_LOCATION_TEXTURE_BLOOM_HALF));
			auto bloomQuarterTex = CTexture2DValue(b.CreateTexture2D(DESCRIPTOR_LOCATION_TEXTURE_BLOOM_QUARTER));

			auto zero = NewFloat(b, 0.0f);
			auto one = NewFloat(b, 1.0f);
			auto pivot = NewFloat(b, 0.45f);
			auto contrast = NewFloat(b, 1.08f);

			auto toneChannel = [&](CFloatValue c) -> CFloatRvalue {
				auto cc = clampF(c, zero, one);
				// Smooth CRT gamma approximation (~pow(c, 1.10))
				auto g = cc * (NewFloat(b, 0.88f) + (NewFloat(b, 0.12f) * cc));
				return clampF(((g - pivot) * contrast) + pivot, zero, one);
			};

			auto r = toneChannel(baseColor->x());
			auto g = toneChannel(baseColor->y());
			auto bl = toneChannel(baseColor->z());

			auto luma = (r * NewFloat(b, 0.2126f)) + (g * NewFloat(b, 0.7152f)) + (bl * NewFloat(b, 0.0722f));
			auto maxC = maxF(r, maxF(g, bl));
			auto minC = minF(r, minF(g, bl));
			auto sat = clampF(maxC - minC, zero, one);
			auto vibScale = one + (NewFloat(b, 0.24f) * (one - sat));

			auto vr = CFloatLvalue(b.CreateVariableFloat("vr"));
			auto vg = CFloatLvalue(b.CreateVariableFloat("vg"));
			auto vb = CFloatLvalue(b.CreateVariableFloat("vb"));
			vr = clampF(luma + ((r - luma) * vibScale), zero, one);
			vg = clampF(luma + ((g - luma) * vibScale), zero, one);
			vb = clampF(luma + ((bl - luma) * vibScale), zero, one);

			if(caps.hasSsao != 0)
			{
				auto ssaoTex = CTexture2DValue(b.CreateTexture2D(DESCRIPTOR_LOCATION_TEXTURE_SSAO));
				auto ao = clampF(Sample(ssaoTex, inputTexCoord->xy())->x(), NewFloat(b, 0.44f), one);
				// Subtle cool sky-bounce tint inside ambient occlusion shadows
				auto aoG = NewFloat(b, 0.05f) + (NewFloat(b, 0.95f) * ao);
				auto aoB = NewFloat(b, 0.10f) + (NewFloat(b, 0.90f) * ao);
				vr = vr * ao;
				vg = vg * aoG;
				vb = vb * aoB;
			}

			auto bHalf = Sample(bloomHalfTex, inputTexCoord->xy());
			auto bQuarter = Sample(bloomQuarterTex, inputTexCoord->xy());
			auto bloomW = NewFloat(b, 0.58f);
			auto halfW = NewFloat(b, 0.55f);
			auto quarterW = NewFloat(b, 0.65f);

			auto br = clampF(((bHalf->x() * halfW) + (bQuarter->x() * quarterW)) * bloomW, zero, one);
			auto bg = clampF(((bHalf->y() * halfW) + (bQuarter->y() * quarterW)) * bloomW, zero, one);
			auto bb = clampF(((bHalf->z() * halfW) + (bQuarter->z() * quarterW)) * bloomW, zero, one);

			// Screen blend preserves vivid emissives without hard clipping
			auto outR = one - ((one - vr) * (one - br));
			auto outG = one - ((one - vg) * (one - bg));
			auto outB = one - ((one - vb) * (one - bb));

			outputColor = NewFloat4(outR, outG, outB, one);
		}
		else
		{
			outputColor = baseColor->xyzw();
		}
	}

	Framework::CMemStream shaderStream;
	Nuanceur::CSpirvShaderGenerator::Generate(shaderStream, b, Nuanceur::CSpirvShaderGenerator::SHADER_TYPE_FRAGMENT);
	shaderStream.Seek(0, Framework::STREAM_SEEK_SET);
	return Framework::Vulkan::CShaderModule(m_context->device, shaderStream);
}

PIPELINE CPresent::CreateBloomPipeline(uint32 mode)
{
	PIPELINE drawPipeline;
	// m_bloomDescSetLayout is owned by CPresent, keep pipeline.descriptorSetLayout null to avoid double destroy.

	auto vertexShader = CreatePostProcessVertexShader();
	auto fragmentShader = CreateBloomFragmentShader(mode);

	VkPushConstantRange pushConstantInfo = {};
	pushConstantInfo.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
	pushConstantInfo.offset = 0;
	pushConstantInfo.size = sizeof(BLOOM_PARAMS);

	auto pipelineLayoutCreateInfo = Framework::Vulkan::PipelineLayoutCreateInfo();
	pipelineLayoutCreateInfo.pushConstantRangeCount = 1;
	pipelineLayoutCreateInfo.pPushConstantRanges = &pushConstantInfo;
	pipelineLayoutCreateInfo.setLayoutCount = 1;
	pipelineLayoutCreateInfo.pSetLayouts = &m_bloomDescSetLayout;

	auto result = m_context->device.vkCreatePipelineLayout(m_context->device, &pipelineLayoutCreateInfo, nullptr, &drawPipeline.pipelineLayout);
	CHECKVULKANERROR(result);

	auto inputAssemblyInfo = Framework::Vulkan::PipelineInputAssemblyStateCreateInfo();
	inputAssemblyInfo.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP;

	std::vector<VkVertexInputAttributeDescription> vertexAttributes;
	{
		VkVertexInputAttributeDescription posAttr = {};
		posAttr.format = VK_FORMAT_R32G32_SFLOAT;
		posAttr.offset = offsetof(PRESENT_VERTEX, x);
		posAttr.location = 0;
		vertexAttributes.push_back(posAttr);

		VkVertexInputAttributeDescription uvAttr = {};
		uvAttr.format = VK_FORMAT_R32G32_SFLOAT;
		uvAttr.offset = offsetof(PRESENT_VERTEX, u);
		uvAttr.location = 1;
		vertexAttributes.push_back(uvAttr);
	}

	VkVertexInputBindingDescription binding = {};
	binding.stride = sizeof(PRESENT_VERTEX);
	binding.inputRate = VK_VERTEX_INPUT_RATE_VERTEX;

	auto vertexInputInfo = Framework::Vulkan::PipelineVertexInputStateCreateInfo();
	vertexInputInfo.vertexBindingDescriptionCount = 1;
	vertexInputInfo.pVertexBindingDescriptions = &binding;
	vertexInputInfo.vertexAttributeDescriptionCount = static_cast<uint32_t>(vertexAttributes.size());
	vertexInputInfo.pVertexAttributeDescriptions = vertexAttributes.data();

	auto rasterStateInfo = Framework::Vulkan::PipelineRasterizationStateCreateInfo();
	rasterStateInfo.polygonMode = VK_POLYGON_MODE_FILL;
	rasterStateInfo.cullMode = VK_CULL_MODE_NONE;
	rasterStateInfo.lineWidth = 1.0f;

	VkPipelineColorBlendAttachmentState blendAttachment = {};
	blendAttachment.colorWriteMask = 0xF;

	auto colorBlendStateInfo = Framework::Vulkan::PipelineColorBlendStateCreateInfo();
	colorBlendStateInfo.attachmentCount = 1;
	colorBlendStateInfo.pAttachments = &blendAttachment;

	auto viewportStateInfo = Framework::Vulkan::PipelineViewportStateCreateInfo();
	viewportStateInfo.viewportCount = 1;
	viewportStateInfo.scissorCount = 1;

	auto depthStencilStateInfo = Framework::Vulkan::PipelineDepthStencilStateCreateInfo();

	auto multisampleStateInfo = Framework::Vulkan::PipelineMultisampleStateCreateInfo();
	multisampleStateInfo.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;

	static const VkDynamicState dynamicStates[] = {
	    VK_DYNAMIC_STATE_VIEWPORT,
	    VK_DYNAMIC_STATE_SCISSOR,
	};
	auto dynamicStateInfo = Framework::Vulkan::PipelineDynamicStateCreateInfo();
	dynamicStateInfo.pDynamicStates = dynamicStates;
	dynamicStateInfo.dynamicStateCount = sizeof(dynamicStates) / sizeof(dynamicStates[0]);

	VkPipelineShaderStageCreateInfo shaderStages[2] = {
	    {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO},
	    {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO},
	};
	shaderStages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
	shaderStages[0].module = vertexShader;
	shaderStages[0].pName = "main";
	shaderStages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
	shaderStages[1].module = fragmentShader;
	shaderStages[1].pName = "main";

	auto pipelineCreateInfo = Framework::Vulkan::GraphicsPipelineCreateInfo();
	pipelineCreateInfo.stageCount = 2;
	pipelineCreateInfo.pStages = shaderStages;
	pipelineCreateInfo.pInputAssemblyState = &inputAssemblyInfo;
	pipelineCreateInfo.pVertexInputState = &vertexInputInfo;
	pipelineCreateInfo.pRasterizationState = &rasterStateInfo;
	pipelineCreateInfo.pColorBlendState = &colorBlendStateInfo;
	pipelineCreateInfo.pViewportState = &viewportStateInfo;
	pipelineCreateInfo.pDepthStencilState = &depthStencilStateInfo;
	pipelineCreateInfo.pMultisampleState = &multisampleStateInfo;
	pipelineCreateInfo.pDynamicState = &dynamicStateInfo;
	pipelineCreateInfo.renderPass = m_resolveRenderPass;
	pipelineCreateInfo.layout = drawPipeline.pipelineLayout;

	result = m_context->device.vkCreateGraphicsPipelines(m_context->device, VK_NULL_HANDLE, 1, &pipelineCreateInfo, nullptr, &drawPipeline.pipeline);
	CHECKVULKANERROR(result);

	return drawPipeline;
}

Framework::Vulkan::CShaderModule CPresent::CreateBloomFragmentShader(uint32 mode)
{
	using namespace Nuanceur;

	auto b = CShaderBuilder();
	{
		auto inputTexCoord = CFloat4Lvalue(b.CreateInput(Nuanceur::SEMANTIC_TEXCOORD));
		auto outputColor = CFloat4Lvalue(b.CreateOutput(Nuanceur::SEMANTIC_SYSTEM_COLOR));
		auto srcTex = CTexture2DValue(b.CreateTexture2D(DESCRIPTOR_LOCATION_BLOOM_SRC));

		auto bParams = CInt4Lvalue(b.CreateUniformInt4("bloomParams", Nuanceur::UNIFORM_UNIT_PUSHCONSTANT));
		auto srcSizeF = ToFloat(bParams->xy());
		auto stepMilliF = ToFloat(bParams->zw());

		auto minF = [&](CFloatValue a, CFloatValue bv) -> CFloatRvalue {
			return ((a + bv) - Abs(a - bv)) * NewFloat(b, 0.5f);
		};
		auto maxF = [&](CFloatValue a, CFloatValue bv) -> CFloatRvalue {
			return ((a + bv) + Abs(a - bv)) * NewFloat(b, 0.5f);
		};
		auto clampF = [&](CFloatValue x, CFloatValue lo, CFloatValue hi) -> CFloatRvalue {
			return minF(maxF(x, lo), hi);
		};

		auto zero = NewFloat(b, 0.0f);
		auto one = NewFloat(b, 1.0f);
		auto invX = one / srcSizeF->x();
		auto invY = one / srcSizeF->y();
		auto u = inputTexCoord->x();
		auto v = inputTexCoord->y();

		if(mode == BLOOM_PIPELINE_EXTRACT)
		{
			// 4-tap box downsample + soft-knee chromatic bright-pass extract
			auto ox = invX * NewFloat(b, 0.5f);
			auto oy = invY * NewFloat(b, 0.5f);
			auto s0 = Sample(srcTex, NewFloat2(u - ox, v - oy));
			auto s1 = Sample(srcTex, NewFloat2(u + ox, v - oy));
			auto s2 = Sample(srcTex, NewFloat2(u - ox, v + oy));
			auto s3 = Sample(srcTex, NewFloat2(u + ox, v + oy));
			auto avg = (s0 + s1 + s2 + s3) * NewFloat4(b, 0.25f, 0.25f, 0.25f, 0.25f);

			auto r = avg->x();
			auto g = avg->y();
			auto bl = avg->z();
			auto luma = (r * NewFloat(b, 0.2126f)) + (g * NewFloat(b, 0.7152f)) + (bl * NewFloat(b, 0.0722f));
			auto maxC = maxF(r, maxF(g, bl));

			// Luminance-weighted bright-pass so emissives (sabers, thrusters, explosions) bloom without washing out blue skies
			auto energy = (luma * NewFloat(b, 0.75f)) + (maxC * NewFloat(b, 0.25f));
			auto thresh = NewFloat(b, 0.78f);
			auto knee = NewFloat(b, 0.12f);
			auto soft = clampF((energy - thresh) + knee, zero, knee * NewFloat(b, 2.0f));
			auto softCurve = (soft * soft) / ((knee * NewFloat(b, 4.0f)) + NewFloat(b, 1e-5f));
			auto contrib = maxF(softCurve, energy - thresh) / maxF(energy, NewFloat(b, 1e-4f));

			auto br = clampF(r * contrib, zero, one);
			auto bg = clampF(g * contrib, zero, one);
			auto bb = clampF(bl * contrib, zero, one);

			// Gently boost emissive bloom saturation so pink sabers & blue thrusters keep rich color
			auto bLuma = (br * NewFloat(b, 0.2126f)) + (bg * NewFloat(b, 0.7152f)) + (bb * NewFloat(b, 0.0722f));
			auto satBoost = NewFloat(b, 1.35f);
			auto outR = clampF(bLuma + ((br - bLuma) * satBoost), zero, one);
			auto outG = clampF(bLuma + ((bg - bLuma) * satBoost), zero, one);
			auto outB = clampF(bLuma + ((bb - bLuma) * satBoost), zero, one);

			outputColor = NewFloat4(outR, outG, outB, one);
		}
		else
		{
			// 9-tap separable Gaussian blur using 5 hardware bilinear taps
			auto stepX = stepMilliF->x() * NewFloat(b, 0.001f) * invX;
			auto stepY = stepMilliF->y() * NewFloat(b, 0.001f) * invY;

			auto o1 = NewFloat(b, 1.38461538f);
			auto o2 = NewFloat(b, 3.23076923f);
			auto w0 = NewFloat4(b, 0.22702703f, 0.22702703f, 0.22702703f, 0.22702703f);
			auto w1 = NewFloat4(b, 0.31621622f, 0.31621622f, 0.31621622f, 0.31621622f);
			auto w2 = NewFloat4(b, 0.07027027f, 0.07027027f, 0.07027027f, 0.07027027f);

			auto c0 = Sample(srcTex, NewFloat2(u, v)) * w0;
			auto c1a = Sample(srcTex, NewFloat2(u + (stepX * o1), v + (stepY * o1)));
			auto c1b = Sample(srcTex, NewFloat2(u - (stepX * o1), v - (stepY * o1)));
			auto c2a = Sample(srcTex, NewFloat2(u + (stepX * o2), v + (stepY * o2)));
			auto c2b = Sample(srcTex, NewFloat2(u - (stepX * o2), v - (stepY * o2)));

			auto sum = c0 + ((c1a + c1b) * w1) + ((c2a + c2b) * w2);
			outputColor = NewFloat4(sum->xyz(), one);
		}
	}

	Framework::CMemStream shaderStream;
	Nuanceur::CSpirvShaderGenerator::Generate(shaderStream, b, Nuanceur::CSpirvShaderGenerator::SHADER_TYPE_FRAGMENT);
	shaderStream.Seek(0, Framework::STREAM_SEEK_SET);
	return Framework::Vulkan::CShaderModule(m_context->device, shaderStream);
}

PIPELINE CPresent::CreateDepthResolvePipeline(uint32 depthPsm)
{
	PIPELINE drawPipeline;

	auto vertexShader = CreatePostProcessVertexShader();
	auto fragmentShader = CreateDepthResolveFragmentShader(depthPsm);

	auto result = VK_SUCCESS;

	{
		VkDescriptorSetLayoutBinding bindings[2] = {};
		bindings[0].binding = DESCRIPTOR_LOCATION_BUFFER_MEMORY;
		bindings[0].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
		bindings[0].descriptorCount = 1;
		bindings[0].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
		bindings[1].binding = DESCRIPTOR_LOCATION_IMAGE_SWIZZLETABLE;
		bindings[1].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
		bindings[1].descriptorCount = 1;
		bindings[1].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;

		auto setLayoutCreateInfo = Framework::Vulkan::DescriptorSetLayoutCreateInfo();
		setLayoutCreateInfo.bindingCount = 2;
		setLayoutCreateInfo.pBindings = bindings;

		result = m_context->device.vkCreateDescriptorSetLayout(m_context->device, &setLayoutCreateInfo, nullptr, &drawPipeline.descriptorSetLayout);
		CHECKVULKANERROR(result);
	}

	VkPushConstantRange pushConstantInfo = {};
	pushConstantInfo.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
	pushConstantInfo.offset = 0;
	pushConstantInfo.size = sizeof(DEPTH_RESOLVE_PARAMS);

	auto pipelineLayoutCreateInfo = Framework::Vulkan::PipelineLayoutCreateInfo();
	pipelineLayoutCreateInfo.pushConstantRangeCount = 1;
	pipelineLayoutCreateInfo.pPushConstantRanges = &pushConstantInfo;
	pipelineLayoutCreateInfo.setLayoutCount = 1;
	pipelineLayoutCreateInfo.pSetLayouts = &drawPipeline.descriptorSetLayout;

	result = m_context->device.vkCreatePipelineLayout(m_context->device, &pipelineLayoutCreateInfo, nullptr, &drawPipeline.pipelineLayout);
	CHECKVULKANERROR(result);

	auto inputAssemblyInfo = Framework::Vulkan::PipelineInputAssemblyStateCreateInfo();
	inputAssemblyInfo.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP;

	std::vector<VkVertexInputAttributeDescription> vertexAttributes;
	{
		VkVertexInputAttributeDescription posAttr = {};
		posAttr.format = VK_FORMAT_R32G32_SFLOAT;
		posAttr.offset = offsetof(PRESENT_VERTEX, x);
		posAttr.location = 0;
		vertexAttributes.push_back(posAttr);

		VkVertexInputAttributeDescription uvAttr = {};
		uvAttr.format = VK_FORMAT_R32G32_SFLOAT;
		uvAttr.offset = offsetof(PRESENT_VERTEX, u);
		uvAttr.location = 1;
		vertexAttributes.push_back(uvAttr);
	}

	VkVertexInputBindingDescription binding = {};
	binding.stride = sizeof(PRESENT_VERTEX);
	binding.inputRate = VK_VERTEX_INPUT_RATE_VERTEX;

	auto vertexInputInfo = Framework::Vulkan::PipelineVertexInputStateCreateInfo();
	vertexInputInfo.vertexBindingDescriptionCount = 1;
	vertexInputInfo.pVertexBindingDescriptions = &binding;
	vertexInputInfo.vertexAttributeDescriptionCount = static_cast<uint32_t>(vertexAttributes.size());
	vertexInputInfo.pVertexAttributeDescriptions = vertexAttributes.data();

	auto rasterStateInfo = Framework::Vulkan::PipelineRasterizationStateCreateInfo();
	rasterStateInfo.polygonMode = VK_POLYGON_MODE_FILL;
	rasterStateInfo.cullMode = VK_CULL_MODE_NONE;
	rasterStateInfo.lineWidth = 1.0f;

	VkPipelineColorBlendAttachmentState blendAttachment = {};
	blendAttachment.colorWriteMask = 0xF;

	auto colorBlendStateInfo = Framework::Vulkan::PipelineColorBlendStateCreateInfo();
	colorBlendStateInfo.attachmentCount = 1;
	colorBlendStateInfo.pAttachments = &blendAttachment;

	auto viewportStateInfo = Framework::Vulkan::PipelineViewportStateCreateInfo();
	viewportStateInfo.viewportCount = 1;
	viewportStateInfo.scissorCount = 1;

	auto depthStencilStateInfo = Framework::Vulkan::PipelineDepthStencilStateCreateInfo();

	auto multisampleStateInfo = Framework::Vulkan::PipelineMultisampleStateCreateInfo();
	multisampleStateInfo.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;

	static const VkDynamicState dynamicStates[] = {
	    VK_DYNAMIC_STATE_VIEWPORT,
	    VK_DYNAMIC_STATE_SCISSOR,
	};
	auto dynamicStateInfo = Framework::Vulkan::PipelineDynamicStateCreateInfo();
	dynamicStateInfo.pDynamicStates = dynamicStates;
	dynamicStateInfo.dynamicStateCount = sizeof(dynamicStates) / sizeof(dynamicStates[0]);

	VkPipelineShaderStageCreateInfo shaderStages[2] = {
	    {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO},
	    {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO},
	};
	shaderStages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
	shaderStages[0].module = vertexShader;
	shaderStages[0].pName = "main";
	shaderStages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
	shaderStages[1].module = fragmentShader;
	shaderStages[1].pName = "main";

	auto pipelineCreateInfo = Framework::Vulkan::GraphicsPipelineCreateInfo();
	pipelineCreateInfo.stageCount = 2;
	pipelineCreateInfo.pStages = shaderStages;
	pipelineCreateInfo.pInputAssemblyState = &inputAssemblyInfo;
	pipelineCreateInfo.pVertexInputState = &vertexInputInfo;
	pipelineCreateInfo.pRasterizationState = &rasterStateInfo;
	pipelineCreateInfo.pColorBlendState = &colorBlendStateInfo;
	pipelineCreateInfo.pViewportState = &viewportStateInfo;
	pipelineCreateInfo.pDepthStencilState = &depthStencilStateInfo;
	pipelineCreateInfo.pMultisampleState = &multisampleStateInfo;
	pipelineCreateInfo.pDynamicState = &dynamicStateInfo;
	pipelineCreateInfo.renderPass = m_depthRenderPass;
	pipelineCreateInfo.layout = drawPipeline.pipelineLayout;

	result = m_context->device.vkCreateGraphicsPipelines(m_context->device, VK_NULL_HANDLE, 1, &pipelineCreateInfo, nullptr, &drawPipeline.pipeline);
	CHECKVULKANERROR(result);

	return drawPipeline;
}

Framework::Vulkan::CShaderModule CPresent::CreateDepthResolveFragmentShader(uint32 depthPsm)
{
	using namespace Nuanceur;

	auto b = CShaderBuilder();
	{
		auto inputTexCoord = CFloat4Lvalue(b.CreateInput(Nuanceur::SEMANTIC_TEXCOORD));
		auto outputColor = CFloat4Lvalue(b.CreateOutput(Nuanceur::SEMANTIC_SYSTEM_COLOR));
		auto memoryBuffer = CArrayUintValue(b.CreateUniformArrayUint("memoryBuffer", DESCRIPTOR_LOCATION_BUFFER_MEMORY));
		auto swizzleTable = CImageUint2DValue(b.CreateImage2DUint(DESCRIPTOR_LOCATION_IMAGE_SWIZZLETABLE));

		auto dParams = CInt4Lvalue(b.CreateUniformInt4("depthParams", Nuanceur::UNIFORM_UNIT_PUSHCONSTANT));
		auto bufAddress = dParams->x();
		auto bufWidth = dParams->y();
		auto dispSize = dParams->zw();

		const uint32 planeCount = m_context->GetPlaneCount();

		auto maxX = dispSize->x() - NewInt(b, 1);
		auto maxY = dispSize->y() - NewInt(b, 1);
		auto screenPos = ToInt(inputTexCoord->xy() * ToFloat(dispSize));
		auto clampedX = Clamp(screenPos->x(), NewInt(b, 0), maxX);
		auto clampedY = Clamp(screenPos->y(), NewInt(b, 0), maxY);
		auto ps2Pos = NewInt2(clampedX, clampedY);

		auto rawZ = CUintLvalue(b.CreateVariableUint("rawZ"));
		float maxZScale = 16777215.0f;

		switch(depthPsm)
		{
		default:
		case CGSHandler::PSMZ32:
		{
			auto address = CMemoryUtils::ScaleByteAddress(
			    b, CMemoryUtils::GetPixelAddress<CGsPixelFormats::STORAGEPSMZ32>(b, swizzleTable, bufAddress, bufWidth, ps2Pos),
			    NewInt(b, 0), planeCount);
			rawZ = CMemoryUtils::Memory_Read32(b, memoryBuffer, address) >> NewUint(b, 8u);
			maxZScale = 16777215.0f;
		}
		break;
		case CGSHandler::PSMZ24:
		{
			auto address = CMemoryUtils::ScaleByteAddress(
			    b, CMemoryUtils::GetPixelAddress<CGsPixelFormats::STORAGEPSMZ32>(b, swizzleTable, bufAddress, bufWidth, ps2Pos),
			    NewInt(b, 0), planeCount);
			rawZ = CMemoryUtils::Memory_Read32(b, memoryBuffer, address) & NewUint(b, 0x00FFFFFFu);
			maxZScale = 16777215.0f;
		}
		break;
		case CGSHandler::PSMZ16:
		case CGSHandler::PSMZ16S:
		{
			auto address = CMemoryUtils::ScaleByteAddress(
			    b, CMemoryUtils::GetPixelAddress<CGsPixelFormats::STORAGEPSMCT16>(b, swizzleTable, bufAddress, bufWidth, ps2Pos),
			    NewInt(b, 0), planeCount);
			rawZ = CMemoryUtils::Memory_Read16(b, memoryBuffer, address);
			maxZScale = 65535.0f;
		}
		break;
		}

		auto zero = NewFloat(b, 0.0f);
		auto one = NewFloat(b, 1.0f);
		auto linZ = CFloatLvalue(b.CreateVariableFloat("linZ"));
		linZ = zero;
		BeginIf(b, rawZ != NewUint(b, 0u));
		{
			auto zF = ToFloat(rawZ);
			linZ = NewFloat(b, maxZScale) / zF;
		}
		EndIf(b);

		outputColor = NewFloat4(linZ, zero, zero, one);
	}

	Framework::CMemStream shaderStream;
	Nuanceur::CSpirvShaderGenerator::Generate(shaderStream, b, Nuanceur::CSpirvShaderGenerator::SHADER_TYPE_FRAGMENT);
	shaderStream.Seek(0, Framework::STREAM_SEEK_SET);
	return Framework::Vulkan::CShaderModule(m_context->device, shaderStream);
}

PIPELINE CPresent::CreateSsaoPipeline(uint32 mode)
{
	PIPELINE drawPipeline;
	// m_ssaoDescSetLayout is owned by CPresent, keep pipeline.descriptorSetLayout null to avoid double destroy.

	auto vertexShader = CreatePostProcessVertexShader();
	auto fragmentShader = CreateSsaoFragmentShader(mode);

	VkPushConstantRange pushConstantInfo = {};
	pushConstantInfo.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
	pushConstantInfo.offset = 0;
	pushConstantInfo.size = sizeof(SSAO_PARAMS);

	auto pipelineLayoutCreateInfo = Framework::Vulkan::PipelineLayoutCreateInfo();
	pipelineLayoutCreateInfo.pushConstantRangeCount = 1;
	pipelineLayoutCreateInfo.pPushConstantRanges = &pushConstantInfo;
	pipelineLayoutCreateInfo.setLayoutCount = 1;
	pipelineLayoutCreateInfo.pSetLayouts = &m_ssaoDescSetLayout;

	auto result = m_context->device.vkCreatePipelineLayout(m_context->device, &pipelineLayoutCreateInfo, nullptr, &drawPipeline.pipelineLayout);
	CHECKVULKANERROR(result);

	auto inputAssemblyInfo = Framework::Vulkan::PipelineInputAssemblyStateCreateInfo();
	inputAssemblyInfo.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP;

	std::vector<VkVertexInputAttributeDescription> vertexAttributes;
	{
		VkVertexInputAttributeDescription posAttr = {};
		posAttr.format = VK_FORMAT_R32G32_SFLOAT;
		posAttr.offset = offsetof(PRESENT_VERTEX, x);
		posAttr.location = 0;
		vertexAttributes.push_back(posAttr);

		VkVertexInputAttributeDescription uvAttr = {};
		uvAttr.format = VK_FORMAT_R32G32_SFLOAT;
		uvAttr.offset = offsetof(PRESENT_VERTEX, u);
		uvAttr.location = 1;
		vertexAttributes.push_back(uvAttr);
	}

	VkVertexInputBindingDescription binding = {};
	binding.stride = sizeof(PRESENT_VERTEX);
	binding.inputRate = VK_VERTEX_INPUT_RATE_VERTEX;

	auto vertexInputInfo = Framework::Vulkan::PipelineVertexInputStateCreateInfo();
	vertexInputInfo.vertexBindingDescriptionCount = 1;
	vertexInputInfo.pVertexBindingDescriptions = &binding;
	vertexInputInfo.vertexAttributeDescriptionCount = static_cast<uint32_t>(vertexAttributes.size());
	vertexInputInfo.pVertexAttributeDescriptions = vertexAttributes.data();

	auto rasterStateInfo = Framework::Vulkan::PipelineRasterizationStateCreateInfo();
	rasterStateInfo.polygonMode = VK_POLYGON_MODE_FILL;
	rasterStateInfo.cullMode = VK_CULL_MODE_NONE;
	rasterStateInfo.lineWidth = 1.0f;

	VkPipelineColorBlendAttachmentState blendAttachment = {};
	blendAttachment.colorWriteMask = 0xF;

	auto colorBlendStateInfo = Framework::Vulkan::PipelineColorBlendStateCreateInfo();
	colorBlendStateInfo.attachmentCount = 1;
	colorBlendStateInfo.pAttachments = &blendAttachment;

	auto viewportStateInfo = Framework::Vulkan::PipelineViewportStateCreateInfo();
	viewportStateInfo.viewportCount = 1;
	viewportStateInfo.scissorCount = 1;

	auto depthStencilStateInfo = Framework::Vulkan::PipelineDepthStencilStateCreateInfo();

	auto multisampleStateInfo = Framework::Vulkan::PipelineMultisampleStateCreateInfo();
	multisampleStateInfo.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;

	static const VkDynamicState dynamicStates[] = {
	    VK_DYNAMIC_STATE_VIEWPORT,
	    VK_DYNAMIC_STATE_SCISSOR,
	};
	auto dynamicStateInfo = Framework::Vulkan::PipelineDynamicStateCreateInfo();
	dynamicStateInfo.pDynamicStates = dynamicStates;
	dynamicStateInfo.dynamicStateCount = sizeof(dynamicStates) / sizeof(dynamicStates[0]);

	VkPipelineShaderStageCreateInfo shaderStages[2] = {
	    {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO},
	    {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO},
	};
	shaderStages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
	shaderStages[0].module = vertexShader;
	shaderStages[0].pName = "main";
	shaderStages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
	shaderStages[1].module = fragmentShader;
	shaderStages[1].pName = "main";

	auto pipelineCreateInfo = Framework::Vulkan::GraphicsPipelineCreateInfo();
	pipelineCreateInfo.stageCount = 2;
	pipelineCreateInfo.pStages = shaderStages;
	pipelineCreateInfo.pInputAssemblyState = &inputAssemblyInfo;
	pipelineCreateInfo.pVertexInputState = &vertexInputInfo;
	pipelineCreateInfo.pRasterizationState = &rasterStateInfo;
	pipelineCreateInfo.pColorBlendState = &colorBlendStateInfo;
	pipelineCreateInfo.pViewportState = &viewportStateInfo;
	pipelineCreateInfo.pDepthStencilState = &depthStencilStateInfo;
	pipelineCreateInfo.pMultisampleState = &multisampleStateInfo;
	pipelineCreateInfo.pDynamicState = &dynamicStateInfo;
	pipelineCreateInfo.renderPass = m_resolveRenderPass;
	pipelineCreateInfo.layout = drawPipeline.pipelineLayout;

	result = m_context->device.vkCreateGraphicsPipelines(m_context->device, VK_NULL_HANDLE, 1, &pipelineCreateInfo, nullptr, &drawPipeline.pipeline);
	CHECKVULKANERROR(result);

	return drawPipeline;
}

Framework::Vulkan::CShaderModule CPresent::CreateSsaoFragmentShader(uint32 mode)
{
	using namespace Nuanceur;

	auto b = CShaderBuilder();
	{
		auto inputTexCoord = CFloat4Lvalue(b.CreateInput(Nuanceur::SEMANTIC_TEXCOORD));
		auto outputColor = CFloat4Lvalue(b.CreateOutput(Nuanceur::SEMANTIC_SYSTEM_COLOR));
		auto srcTex = CTexture2DValue(b.CreateTexture2D(DESCRIPTOR_LOCATION_SSAO_SRC));
		auto depthTex = CTexture2DValue(b.CreateTexture2D(DESCRIPTOR_LOCATION_SSAO_DEPTH));

		auto sParams = CInt4Lvalue(b.CreateUniformInt4("ssaoParams", Nuanceur::UNIFORM_UNIT_PUSHCONSTANT));
		auto sizeF = ToFloat(sParams->xy());
		auto stepF = ToFloat(sParams->zw());

		auto minF = [&](CFloatValue a, CFloatValue bv) -> CFloatRvalue {
			return ((a + bv) - Abs(a - bv)) * NewFloat(b, 0.5f);
		};
		auto maxF = [&](CFloatValue a, CFloatValue bv) -> CFloatRvalue {
			return ((a + bv) + Abs(a - bv)) * NewFloat(b, 0.5f);
		};
		auto clampF = [&](CFloatValue x, CFloatValue lo, CFloatValue hi) -> CFloatRvalue {
			return minF(maxF(x, lo), hi);
		};

		auto zero = NewFloat(b, 0.0f);
		auto one = NewFloat(b, 1.0f);
		auto two = NewFloat(b, 2.0f);
		auto invW = one / sizeF->x();
		auto invH = one / sizeF->y();
		auto u = inputTexCoord->x();
		auto v = inputTexCoord->y();

		if(mode == SSAO_PIPELINE_COMPUTE)
		{
			auto centerZ = Sample(depthTex, NewFloat2(u, v))->x();
			auto outAo = CFloatLvalue(b.CreateVariableFloat("outAo"));
			outAo = one;

			// Only shade valid 3D geometry (skip empty Z / 2D screens and far sky dome)
			BeginIf(b, (zero < centerZ) && (centerZ < NewFloat(b, 4200.0f)));
			{
				// View-space projection constants (16:9 widescreen, ~55 deg vFOV)
				auto scaleX = NewFloat(b, 1.7777778f * 0.52f);
				auto scaleY = NewFloat(b, 0.52f);

				auto viewX = [&](CFloatValue uu, CFloatValue zz) -> CFloatRvalue {
					return ((uu * two) - one) * scaleX * zz;
				};
				auto viewY = [&](CFloatValue vv, CFloatValue zz) -> CFloatRvalue {
					return ((vv * two) - one) * scaleY * zz;
				};

				auto cx = viewX(u, centerZ);
				auto cy = viewY(v, centerZ);

				// Edge-preserving normal reconstruction using min-difference depth derivatives
				auto zR = Sample(depthTex, NewFloat2(u + invW, v))->x();
				auto zL = Sample(depthTex, NewFloat2(u - invW, v))->x();
				auto zD = Sample(depthTex, NewFloat2(u, v + invH))->x();
				auto zU = Sample(depthTex, NewFloat2(u, v - invH))->x();

				auto dxX = CFloatLvalue(b.CreateVariableFloat("dxX"));
				auto dxY = CFloatLvalue(b.CreateVariableFloat("dxY"));
				auto dxZ = CFloatLvalue(b.CreateVariableFloat("dxZ"));
				dxX = viewX(u + invW, zR) - cx;
				dxY = viewY(v, zR) - cy;
				dxZ = zR - centerZ;
				BeginIf(b, (zero < zL) && ((Abs(centerZ - zL) < Abs(zR - centerZ)) || (zR == zero)));
				{
					dxX = cx - viewX(u - invW, zL);
					dxY = cy - viewY(v, zL);
					dxZ = centerZ - zL;
				}
				EndIf(b);

				auto dyX = CFloatLvalue(b.CreateVariableFloat("dyX"));
				auto dyY = CFloatLvalue(b.CreateVariableFloat("dyY"));
				auto dyZ = CFloatLvalue(b.CreateVariableFloat("dyZ"));
				dyX = viewX(u, zD) - cx;
				dyY = viewY(v + invH, zD) - cy;
				dyZ = zD - centerZ;
				BeginIf(b, (zero < zU) && ((Abs(centerZ - zU) < Abs(zD - centerZ)) || (zD == zero)));
				{
					dyX = cx - viewX(u, zU);
					dyY = cy - viewY(v - invH, zU);
					dyZ = centerZ - zU;
				}
				EndIf(b);

				auto nRawX = (dxY * dyZ) - (dxZ * dyY);
				auto nRawY = (dxZ * dyX) - (dxX * dyZ);
				auto nRawZ = (dxX * dyY) - (dxY * dyX);
				auto nVec = Normalize(NewFloat4(nRawX, nRawY, nRawZ, zero));

				auto nx = CFloatLvalue(b.CreateVariableFloat("nx"));
				auto ny = CFloatLvalue(b.CreateVariableFloat("ny"));
				auto nz = CFloatLvalue(b.CreateVariableFloat("nz"));
				nx = nVec->x();
				ny = nVec->y();
				nz = nVec->z();
				// Ensure normal faces camera (-Z)
				BeginIf(b, zero < nz);
				{
					nx = zero - nx;
					ny = zero - ny;
					nz = zero - nz;
				}
				EndIf(b);

				// 2x2 pixel checkerboard rotation (4 angles: 0, 11.25, 22.5, 33.75 deg) to break banding
				auto pxI = ToInt(u * sizeF->x());
				auto pyI = ToInt(v * sizeF->y());
				auto rotIdx = (pxI & NewInt(b, 1)) + ((pyI & NewInt(b, 1)) << NewInt(b, 1));
				auto rotCos = CFloatLvalue(b.CreateVariableFloat("rotCos"));
				auto rotSin = CFloatLvalue(b.CreateVariableFloat("rotSin"));
				rotCos = one;
				rotSin = zero;
				BeginIf(b, rotIdx == NewInt(b, 1));
				{
					rotCos = NewFloat(b, 0.9807853f);
					rotSin = NewFloat(b, 0.1950903f);
				}
				EndIf(b);
				BeginIf(b, rotIdx == NewInt(b, 2));
				{
					rotCos = NewFloat(b, 0.9238795f);
					rotSin = NewFloat(b, 0.3826834f);
				}
				EndIf(b);
				BeginIf(b, rotIdx == NewInt(b, 3));
				{
					rotCos = NewFloat(b, 0.8314696f);
					rotSin = NewFloat(b, 0.5555702f);
				}
				EndIf(b);

				auto occ = CFloatLvalue(b.CreateVariableFloat("occ"));
				occ = zero;

				auto worldMax = maxF(centerZ * NewFloat(b, 0.14f), NewFloat(b, 0.5f));
				auto invWorldMax2 = one / (worldMax * worldMax);
				auto biasCos = NewFloat(b, 0.14f);

				// 8 directions x 2 radii = 16 taps (isotropic in 16:9 screen space)
				static constexpr int kNumDirs = 8;
				static constexpr float kRadii[2] = {4.5f, 11.0f};
				static constexpr float kPi = 3.14159265358979323846f;

				for(int d = 0; d < kNumDirs; ++d)
				{
					const float ang = (2.0f * kPi * static_cast<float>(d)) / static_cast<float>(kNumDirs);
					auto baseC = NewFloat(b, std::cos(ang));
					auto baseS = NewFloat(b, std::sin(ang));
					auto dirX = (baseC * rotCos) - (baseS * rotSin);
					auto dirY = (baseS * rotCos) + (baseC * rotSin);

					for(int rIdx = 0; rIdx < 2; ++rIdx)
					{
						// Scale X radius by 9/16 * (640/448) ~= 0.8036 so sampling disk is circular in 16:9
						auto rU = NewFloat(b, kRadii[rIdx] * 0.8036f) * invW;
						auto rV = NewFloat(b, kRadii[rIdx]) * invH;
						auto su = u + (dirX * rU);
						auto sv = v + (dirY * rV);
						auto sZ = Sample(depthTex, NewFloat2(su, sv))->x();

						BeginIf(b, zero < sZ);
						{
							auto vx = viewX(su, sZ) - cx;
							auto vy = viewY(sv, sZ) - cy;
							auto vz = sZ - centerZ;
							auto dist2 = (vx * vx) + (vy * vy) + (vz * vz) + NewFloat(b, 1e-4f);
							auto vDir = Normalize(NewFloat4(vx, vy, vz, zero));
							auto ndotv = (nx * vDir->x()) + (ny * vDir->y()) + (nz * vDir->z());
							auto aoRaw = maxF(zero, ndotv - biasCos);
							auto rangeW = clampF(one - (dist2 * invWorldMax2), zero, one);
							occ = occ + (aoRaw * rangeW);
						}
						EndIf(b);
					}
				}

				auto skyFade = clampF(one - ((centerZ - NewFloat(b, 2200.0f)) / NewFloat(b, 2000.0f)), zero, one);
				auto finalOcc = clampF(occ * NewFloat(b, (1.05f * 2.2f / 16.0f)) * skyFade, zero, NewFloat(b, 0.56f));
				outAo = one - finalOcc;
			}
			EndIf(b);

			outputColor = NewFloat4(outAo, outAo, outAo, one);
		}
		else
		{
			// 5-tap separable depth-aware bilateral blur
			auto centerAo = Sample(srcTex, NewFloat2(u, v))->x();
			auto centerZ = Sample(depthTex, NewFloat2(u, v))->x();
			auto acc = CFloatLvalue(b.CreateVariableFloat("acc"));
			auto wSum = CFloatLvalue(b.CreateVariableFloat("wSum"));
			acc = centerAo;
			wSum = one;

			auto invCenterZ = one / maxF(centerZ, one);
			auto du = stepF->x() * invW;
			auto dv = stepF->y() * invH;

			static constexpr int kOffsets[4] = {-2, -1, 1, 2};
			static constexpr float kSpatialW[4] = {0.65f, 0.90f, 0.90f, 0.65f};
			for(int i = 0; i < 4; ++i)
			{
				auto offF = NewFloat(b, static_cast<float>(kOffsets[i]));
				auto suv = NewFloat2(u + (du * offF), v + (dv * offF));
				auto sAo = Sample(srcTex, suv)->x();
				auto sZ = Sample(depthTex, suv)->x();
				auto relDz = Abs(sZ - centerZ) * invCenterZ;
				auto w = NewFloat(b, kSpatialW[i]) / (one + (relDz * relDz * NewFloat(b, 1200.0f)));
				acc = acc + (sAo * w);
				wSum = wSum + w;
			}

			auto blurred = acc / wSum;
			outputColor = NewFloat4(blurred, blurred, blurred, one);
		}
	}

	Framework::CMemStream shaderStream;
	Nuanceur::CSpirvShaderGenerator::Generate(shaderStream, b, Nuanceur::CSpirvShaderGenerator::SHADER_TYPE_FRAGMENT);
	shaderStream.Seek(0, Framework::STREAM_SEEK_SET);
	return Framework::Vulkan::CShaderModule(m_context->device, shaderStream);
}

void CPresent::CreateVertexBuffer()
{
	auto result = VK_SUCCESS;

	m_vertexBuffer = Framework::Vulkan::CBuffer(
	    m_context->device, m_context->physicalDeviceMemoryProperties,
	    VK_BUFFER_USAGE_VERTEX_BUFFER_BIT, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, sizeof(g_vertexBufferContents));

	{
		void* bufferMemoryData = nullptr;
		result = m_context->device.vkMapMemory(m_context->device, m_vertexBuffer.GetMemory(), 0, VK_WHOLE_SIZE, 0, &bufferMemoryData);
		CHECKVULKANERROR(result);
		memcpy(bufferMemoryData, g_vertexBufferContents, sizeof(g_vertexBufferContents));
		m_context->device.vkUnmapMemory(m_context->device, m_vertexBuffer.GetMemory());
	}
}
