#include "GSH_VulkanPresent.h"
#include "GSH_VulkanMemoryUtils.h"
#include "AppConfig.h"
#include "Log.h"
#include "MemStream.h"
#include <algorithm>
#include "vulkan/StructDefs.h"
#include "nuanceur/Builder.h"
#include "nuanceur/generators/SpirvShaderGenerator.h"

#define LOG_NAME ("gsh_vulkan_present")

using namespace GSH_Vulkan;

#define DESCRIPTOR_LOCATION_BUFFER_MEMORY 0
#define DESCRIPTOR_LOCATION_IMAGE_SWIZZLETABLE 2
#define DESCRIPTOR_LOCATION_TEXTURE_RESOLVED 0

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
{
	m_requestedPresentMode.store(
	    CAppConfig::GetInstance().GetPreferenceInteger(PREF_CGSHANDLER_VULKAN_PRESENT_MODE),
	    std::memory_order_relaxed);
	m_postProcessMode.store(
	    CAppConfig::GetInstance().GetPreferenceInteger(PREF_CGSHANDLER_POSTPROCESS_MODE),
	    std::memory_order_relaxed);
	CreateRenderPass();
	CreateResolveRenderPass();
	CreateSamplers();
	CreateVertexBuffer();

	CreateSwapChain();
}

CPresent::~CPresent()
{
	DestroySwapChain();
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
	if(m_postProcessDescSetLayout != VK_NULL_HANDLE)
	{
		m_context->device.vkDestroyDescriptorSetLayout(m_context->device, m_postProcessDescSetLayout, nullptr);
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
	EnsureResolveResources(hrDispWidth, hrDispHeight);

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

		auto ppCaps = make_convertible<POSTPROCESS_CAPS>(0);
		ppCaps.postProcessMode = postProcessMode;
		ppCaps.useLinearFilter = useLinearFilter ? 1 : 0;

		auto ppPipeline = m_postProcessPipelineCache.TryGetPipeline(ppCaps);
		if(!ppPipeline)
		{
			ppPipeline = m_postProcessPipelineCache.RegisterPipeline(ppCaps, CreatePostProcessPipeline(ppCaps));
		}

		POSTPROCESS_PARAMS ppParams = {};
		ppParams.srcWidth = m_resolveWidth;
		ppParams.srcHeight = m_resolveHeight;
		ppParams.vpWidth = static_cast<uint32>(std::max(1, m_presentationViewport.width));
		ppParams.vpHeight = static_cast<uint32>(std::max(1, m_presentationViewport.height));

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

	VkDescriptorSetLayoutBinding binding = {};
	binding.binding = DESCRIPTOR_LOCATION_TEXTURE_RESOLVED;
	binding.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
	binding.descriptorCount = 1;
	binding.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;

	auto setLayoutCreateInfo = Framework::Vulkan::DescriptorSetLayoutCreateInfo();
	setLayoutCreateInfo.bindingCount = 1;
	setLayoutCreateInfo.pBindings = &binding;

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

void CPresent::UpdatePostProcessDescriptorSets()
{
	VkDescriptorImageInfo nearestInfo = {};
	nearestInfo.sampler = m_nearestSampler;
	nearestInfo.imageView = m_resolveImageView;
	nearestInfo.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

	VkDescriptorImageInfo linearInfo = {};
	linearInfo.sampler = m_linearSampler;
	linearInfo.imageView = m_resolveImageView;
	linearInfo.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

	VkWriteDescriptorSet writes[2] = {
	    Framework::Vulkan::WriteDescriptorSet(),
	    Framework::Vulkan::WriteDescriptorSet(),
	};

	writes[0].dstSet = m_postProcessDescSetNearest;
	writes[0].dstBinding = DESCRIPTOR_LOCATION_TEXTURE_RESOLVED;
	writes[0].descriptorCount = 1;
	writes[0].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
	writes[0].pImageInfo = &nearestInfo;

	writes[1].dstSet = m_postProcessDescSetLinear;
	writes[1].dstBinding = DESCRIPTOR_LOCATION_TEXTURE_RESOLVED;
	writes[1].descriptorCount = 1;
	writes[1].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
	writes[1].pImageInfo = &linearInfo;

	m_context->device.vkUpdateDescriptorSets(m_context->device, 2, writes, 0, nullptr);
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

		switch(caps.postProcessMode)
		{
		default:
		case CGSHandler::POSTPROCESS_NONE:
		case CGSHandler::POSTPROCESS_BILINEAR:
		{
			outputColor = Sample(resolvedTex, inputTexCoord->xy());
		}
		break;

		case CGSHandler::POSTPROCESS_SHARP_BILINEAR:
		{
			auto zero = NewFloat(b, 0.0f);
			auto one = NewFloat(b, 1.0f);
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
			outputColor = Sample(resolvedTex, NewFloat2(uSharp, vSharp));
		}
		break;

		case CGSHandler::POSTPROCESS_CAS:
		{
			// AMD FidelityFX Contrast Adaptive Sharpening (5 hardware-filtered taps)
			auto zero = NewFloat(b, 0.0f);
			auto one = NewFloat(b, 1.0f);
			auto invX = one / srcSizeF->x();
			auto invY = one / srcSizeF->y();
			auto u = inputTexCoord->x();
			auto v = inputTexCoord->y();

			auto c = Sample(resolvedTex, NewFloat2(u, v));
			auto n = Sample(resolvedTex, NewFloat2(u, v - invY));
			auto s = Sample(resolvedTex, NewFloat2(u, v + invY));
			auto w = Sample(resolvedTex, NewFloat2(u - invX, v));
			auto e = Sample(resolvedTex, NewFloat2(u + invX, v));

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
			outputColor = NewFloat4(outR, outG, outB, one);
		}
		break;

		case CGSHandler::POSTPROCESS_FXAA:
		{
			// Fast luminance-based edge-directed FXAA (9 hardware-filtered taps)
			auto one = NewFloat(b, 1.0f);
			auto invX = one / srcSizeF->x();
			auto invY = one / srcSizeF->y();
			auto u = inputTexCoord->x();
			auto v = inputTexCoord->y();

			auto rgbM = Sample(resolvedTex, NewFloat2(u, v));
			auto rgbNW = Sample(resolvedTex, NewFloat2(u - invX, v - invY));
			auto rgbNE = Sample(resolvedTex, NewFloat2(u + invX, v - invY));
			auto rgbSW = Sample(resolvedTex, NewFloat2(u - invX, v + invY));
			auto rgbSE = Sample(resolvedTex, NewFloat2(u + invX, v + invY));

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

			auto dirX = clampF(dirX0 * rcpDirMin, NewFloat(b, -8.0f), NewFloat(b, 8.0f)) * invX;
			auto dirY = clampF(dirY0 * rcpDirMin, NewFloat(b, -8.0f), NewFloat(b, 8.0f)) * invY;

			auto t1 = Sample(resolvedTex, NewFloat2(u + (dirX * NewFloat(b, -0.1666667f)), v + (dirY * NewFloat(b, -0.1666667f))));
			auto t2 = Sample(resolvedTex, NewFloat2(u + (dirX * NewFloat(b, 0.1666667f)), v + (dirY * NewFloat(b, 0.1666667f))));
			auto rgbA = (t1 + t2) * NewFloat4(b, 0.5f, 0.5f, 0.5f, 0.5f);

			auto t3 = Sample(resolvedTex, NewFloat2(u + (dirX * NewFloat(b, -0.5f)), v + (dirY * NewFloat(b, -0.5f))));
			auto t4 = Sample(resolvedTex, NewFloat2(u + (dirX * NewFloat(b, 0.5f)), v + (dirY * NewFloat(b, 0.5f))));
			auto rgbB = (rgbA * NewFloat4(b, 0.5f, 0.5f, 0.5f, 0.5f)) + ((t3 + t4) * NewFloat4(b, 0.25f, 0.25f, 0.25f, 0.25f));

			auto lumaB = calcLuma(rgbB);

			auto fxaaColor = CFloat4Lvalue(b.CreateVariableFloat("fxaaColor"));
			fxaaColor = rgbB;
			BeginIf(b, (lumaB < lumaMin) || (lumaMax < lumaB));
			{
				fxaaColor = rgbA;
			}
			EndIf(b);

			outputColor = NewFloat4(fxaaColor->xyz(), rgbM->w());
		}
		break;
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
