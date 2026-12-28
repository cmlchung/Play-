#include "GSH_VulkanDrawDesktop.h"
#include "string_format.h"
#include "MemStream.h"
#include "vulkan/StructDefs.h"
#include "nuanceur/Builder.h"
#include "nuanceur/generators/SpirvShaderGenerator.h"
#include "GSH_VulkanDrawUtils.h"
#include "GSH_VulkanMemoryUtils.h"
#include "../GSHandler.h"
#include "../GsPixelFormats.h"

enum DESCRIPTORS
{
	DESCRIPTOR_LOCATION_BUFFER_MEMORY,
	DESCRIPTOR_LOCATION_BUFFER_MEMORY_COPY,
	DESCRIPTOR_LOCATION_IMAGE_CLUT,
	DESCRIPTOR_LOCATION_IMAGE_SWIZZLETABLE_TEX,
	DESCRIPTOR_LOCATION_IMAGE_SWIZZLETABLE_FB,
	DESCRIPTOR_LOCATION_IMAGE_SWIZZLETABLE_DEPTH,
	DESCRIPTOR_LOCATION_UNIFORM_MIPPARAMS,
	DESCRIPTOR_LOCATION_TEXTURE_HARDWARE,
	DESCRIPTOR_LOCATION_TEXTURE_MATERIAL,
};

using namespace GSH_Vulkan;

CDrawDesktop::CDrawDesktop(const ContextPtr& context, const FrameCommandBufferPtr& frameCommandBuffer)
    : CDraw(context, frameCommandBuffer)
{
	CreateRenderPass();
	CreateDrawImage();
	CreateFramebuffer();
}

CDrawDesktop::~CDrawDesktop()
{
	m_context->device.vkDestroyFramebuffer(m_context->device, m_framebuffer, nullptr);
	m_context->device.vkDestroyRenderPass(m_context->device, m_renderPass, nullptr);
	m_context->device.vkDestroyImageView(m_context->device, m_drawImageView, nullptr);
}

void CDrawDesktop::CreateRenderPass()
{
	assert(m_renderPass == VK_NULL_HANDLE);

	auto result = VK_SUCCESS;

	VkAttachmentDescription colorAttachment = {};
	colorAttachment.format = VK_FORMAT_R8_UNORM;
	colorAttachment.samples = VK_SAMPLE_COUNT_1_BIT;
	colorAttachment.loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
	colorAttachment.storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
	colorAttachment.initialLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
	colorAttachment.finalLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;

	VkAttachmentReference colorRef = {};
	colorRef.attachment = 0;
	colorRef.layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;

	VkSubpassDescription subpass = {};
	subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
	subpass.pColorAttachments = &colorRef;
	subpass.colorAttachmentCount = 1;

	VkSubpassDependency subpassDependency = {};
	subpassDependency.srcSubpass = 0;
	subpassDependency.srcStageMask = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
	subpassDependency.srcAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
	subpassDependency.dstSubpass = 0;
	subpassDependency.dstStageMask = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
	subpassDependency.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
	subpassDependency.dependencyFlags = VK_DEPENDENCY_BY_REGION_BIT;

	auto renderPassCreateInfo = Framework::Vulkan::RenderPassCreateInfo();
	renderPassCreateInfo.subpassCount = 1;
	renderPassCreateInfo.pSubpasses = &subpass;
	renderPassCreateInfo.attachmentCount = 1;
	renderPassCreateInfo.pAttachments = &colorAttachment;
	renderPassCreateInfo.dependencyCount = 1;
	renderPassCreateInfo.pDependencies = &subpassDependency;

	result = m_context->device.vkCreateRenderPass(m_context->device, &renderPassCreateInfo, nullptr, &m_renderPass);
	CHECKVULKANERROR(result);
}

void CDrawDesktop::CreateFramebuffer()
{
	assert(m_renderPass != VK_NULL_HANDLE);
	assert(m_framebuffer == VK_NULL_HANDLE);

	const uint32 scaledDrawAreaSize = (DRAW_AREA_SIZE * m_context->resolutionScaleNum) / m_context->resolutionScaleDen;

	auto frameBufferCreateInfo = Framework::Vulkan::FramebufferCreateInfo();
	frameBufferCreateInfo.renderPass = m_renderPass;
	frameBufferCreateInfo.width = scaledDrawAreaSize;
	frameBufferCreateInfo.height = scaledDrawAreaSize;
	frameBufferCreateInfo.layers = 1;
	frameBufferCreateInfo.attachmentCount = 1;
	frameBufferCreateInfo.pAttachments = &m_drawImageView;

	auto result = m_context->device.vkCreateFramebuffer(m_context->device, &frameBufferCreateInfo, nullptr, &m_framebuffer);
	CHECKVULKANERROR(result);
}

void CDrawDesktop::CreateDrawImage()
{
	//This image is needed for MoltenVK/Metal which seem to discard pixels
	//that don't write to any color attachment
	const uint32 scaledDrawAreaSize = (DRAW_AREA_SIZE * m_context->resolutionScaleNum) / m_context->resolutionScaleDen;

	m_drawImage = Framework::Vulkan::CImage(m_context->device, m_context->physicalDeviceMemoryProperties,
	                                        VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT, VK_FORMAT_R8_UNORM, scaledDrawAreaSize, scaledDrawAreaSize);

	m_drawImage.SetLayout(m_context->queue, m_context->commandBufferPool, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);

	m_drawImageView = m_drawImage.CreateImageView();
}

PIPELINE CDrawDesktop::CreateDrawPipeline(const PIPELINE_CAPS& caps)
{
	PIPELINE drawPipeline;

	auto vertexShader = CreateVertexShader(caps);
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
			setLayoutBinding.binding = DESCRIPTOR_LOCATION_BUFFER_MEMORY_COPY;
			setLayoutBinding.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
			setLayoutBinding.descriptorCount = 1;
			setLayoutBinding.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
			setLayoutBindings.push_back(setLayoutBinding);
		}

		{
			VkDescriptorSetLayoutBinding setLayoutBinding = {};
			setLayoutBinding.binding = DESCRIPTOR_LOCATION_IMAGE_SWIZZLETABLE_FB;
			setLayoutBinding.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
			setLayoutBinding.descriptorCount = 1;
			setLayoutBinding.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
			setLayoutBindings.push_back(setLayoutBinding);
		}

		{
			VkDescriptorSetLayoutBinding setLayoutBinding = {};
			setLayoutBinding.binding = DESCRIPTOR_LOCATION_IMAGE_SWIZZLETABLE_DEPTH;
			setLayoutBinding.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
			setLayoutBinding.descriptorCount = 1;
			setLayoutBinding.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
			setLayoutBindings.push_back(setLayoutBinding);
		}

		if(caps.hasTexture)
		{
			if(caps.textureUseHardwareImage)
			{
				VkDescriptorSetLayoutBinding setLayoutBinding = {};
				setLayoutBinding.binding = DESCRIPTOR_LOCATION_TEXTURE_HARDWARE;
				setLayoutBinding.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
				setLayoutBinding.descriptorCount = 1;
				setLayoutBinding.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
				setLayoutBindings.push_back(setLayoutBinding);

				if(caps.HasHardwareMaterialMap())
				{
					VkDescriptorSetLayoutBinding matBinding = {};
					matBinding.binding = DESCRIPTOR_LOCATION_TEXTURE_MATERIAL;
					matBinding.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
					matBinding.descriptorCount = 1;
					matBinding.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
					setLayoutBindings.push_back(matBinding);
				}
			}
			else
			{
				{
					VkDescriptorSetLayoutBinding setLayoutBinding = {};
					setLayoutBinding.binding = DESCRIPTOR_LOCATION_IMAGE_SWIZZLETABLE_TEX;
					setLayoutBinding.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
					setLayoutBinding.descriptorCount = 1;
					setLayoutBinding.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
					setLayoutBindings.push_back(setLayoutBinding);
				}

				if(CGsPixelFormats::IsPsmIDTEX(caps.textureFormat))
				{
					VkDescriptorSetLayoutBinding setLayoutBinding = {};
					setLayoutBinding.binding = DESCRIPTOR_LOCATION_IMAGE_CLUT;
					setLayoutBinding.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC;
					setLayoutBinding.descriptorCount = 1;
					setLayoutBinding.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
					setLayoutBindings.push_back(setLayoutBinding);
				}

				if(caps.textureUseDynamicMipLOD)
				{
					VkDescriptorSetLayoutBinding setLayoutBinding = {};
					setLayoutBinding.binding = DESCRIPTOR_LOCATION_UNIFORM_MIPPARAMS;
					setLayoutBinding.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
					setLayoutBinding.descriptorCount = 1;
					setLayoutBinding.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
					setLayoutBindings.push_back(setLayoutBinding);
				}
			}
		}

		auto setLayoutCreateInfo = Framework::Vulkan::DescriptorSetLayoutCreateInfo();
		setLayoutCreateInfo.bindingCount = static_cast<uint32>(setLayoutBindings.size());
		setLayoutCreateInfo.pBindings = setLayoutBindings.data();

		result = m_context->device.vkCreateDescriptorSetLayout(m_context->device, &setLayoutCreateInfo, nullptr, &drawPipeline.descriptorSetLayout);
		CHECKVULKANERROR(result);
	}

	{
		VkPushConstantRange pushConstantInfo = {};
		pushConstantInfo.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
		pushConstantInfo.offset = 0;
		pushConstantInfo.size = sizeof(DRAW_PIPELINE_PUSHCONSTANTS);

		auto pipelineLayoutCreateInfo = Framework::Vulkan::PipelineLayoutCreateInfo();
		pipelineLayoutCreateInfo.pushConstantRangeCount = 1;
		pipelineLayoutCreateInfo.pPushConstantRanges = &pushConstantInfo;
		pipelineLayoutCreateInfo.setLayoutCount = 1;
		pipelineLayoutCreateInfo.pSetLayouts = &drawPipeline.descriptorSetLayout;

		result = m_context->device.vkCreatePipelineLayout(m_context->device, &pipelineLayoutCreateInfo, nullptr, &drawPipeline.pipelineLayout);
		CHECKVULKANERROR(result);
	}

	auto inputAssemblyInfo = Framework::Vulkan::PipelineInputAssemblyStateCreateInfo();
	switch(caps.primitiveType)
	{
	default:
		assert(false);
	case PIPELINE_PRIMITIVE_TRIANGLE:
		inputAssemblyInfo.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
		break;
	case PIPELINE_PRIMITIVE_LINE:
		inputAssemblyInfo.topology = VK_PRIMITIVE_TOPOLOGY_LINE_LIST;
		break;
	case PIPELINE_PRIMITIVE_POINT:
		inputAssemblyInfo.topology = VK_PRIMITIVE_TOPOLOGY_POINT_LIST;
		break;
	}

	auto vertexAttributes = GetVertexAttributes();

	VkVertexInputBindingDescription binding = {};
	binding.stride = sizeof(PRIM_VERTEX);
	binding.inputRate = VK_VERTEX_INPUT_RATE_VERTEX;

	auto vertexInputInfo = Framework::Vulkan::PipelineVertexInputStateCreateInfo();
	vertexInputInfo.vertexBindingDescriptionCount = 1;
	vertexInputInfo.pVertexBindingDescriptions = &binding;
	vertexInputInfo.vertexAttributeDescriptionCount = static_cast<uint32>(vertexAttributes.size());
	vertexInputInfo.pVertexAttributeDescriptions = vertexAttributes.data();

	auto rasterStateInfo = Framework::Vulkan::PipelineRasterizationStateCreateInfo();
	rasterStateInfo.polygonMode = VK_POLYGON_MODE_FILL;
	rasterStateInfo.cullMode = VK_CULL_MODE_NONE;
	rasterStateInfo.lineWidth = 1.0f;

	// On desktop (non-Apple) GPUs, disable writes to the dummy color attachment to avoid wasted ROP bandwidth.
	// MoltenVK/Metal requires a live color write mask or it may discard fragment invocations.
	VkPipelineColorBlendAttachmentState blendAttachment = {};
#ifdef __APPLE__
	blendAttachment.colorWriteMask = 0xf;
#else
	blendAttachment.colorWriteMask = 0;
#endif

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
	pipelineCreateInfo.renderPass = m_renderPass;
	pipelineCreateInfo.layout = drawPipeline.pipelineLayout;

	result = m_context->device.vkCreateGraphicsPipelines(m_context->device, VK_NULL_HANDLE, 1, &pipelineCreateInfo, nullptr, &drawPipeline.pipeline);
	CHECKVULKANERROR(result);

	return drawPipeline;
}

VkDescriptorSet CDrawDesktop::PrepareDescriptorSet(VkDescriptorSetLayout descriptorSetLayout, const DESCRIPTORSET_CAPS& caps)
{
	auto descriptorSetIterator = m_descriptorSetCache.find(caps);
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

	auto& frame = m_frames[caps.frameNumber];

	//Update descriptor set
	{
		VkDescriptorBufferInfo descriptorMemoryBufferInfo = {};
		descriptorMemoryBufferInfo.buffer = m_context->memoryBuffer;
		descriptorMemoryBufferInfo.range = VK_WHOLE_SIZE;

		VkDescriptorBufferInfo descriptorMemoryCopyBufferInfo = {};
#ifndef __APPLE__
		descriptorMemoryCopyBufferInfo.buffer = caps.textureUseMemoryCopy ? m_context->memoryBufferCopy : m_context->memoryBuffer;
#else
		descriptorMemoryCopyBufferInfo.buffer = m_context->memoryBufferCopy;
#endif
		descriptorMemoryCopyBufferInfo.range = VK_WHOLE_SIZE;

		VkDescriptorBufferInfo descriptorClutBufferInfo = {};
		descriptorClutBufferInfo.buffer = m_context->clutBuffer;
		descriptorClutBufferInfo.range = sizeof(uint32) * CGSHandler::CLUTENTRYCOUNT;

		VkDescriptorBufferInfo descriptorMipParamsUniformInfo = {};
		descriptorMipParamsUniformInfo.buffer = frame.mipParamsBuffer;
		descriptorMipParamsUniformInfo.range = sizeof(DRAW_PIPELINE_MIPPARAMS_UNIFORMS);

		VkDescriptorImageInfo descriptorTexSwizzleTableImageInfo = {};
		descriptorTexSwizzleTableImageInfo.imageView = m_context->GetSwizzleTable(caps.textureFormat);
		descriptorTexSwizzleTableImageInfo.imageLayout = VK_IMAGE_LAYOUT_GENERAL;

		VkDescriptorImageInfo descriptorFbSwizzleTableImageInfo = {};
		descriptorFbSwizzleTableImageInfo.imageView = m_context->GetSwizzleTable(caps.framebufferFormat);
		descriptorFbSwizzleTableImageInfo.imageLayout = VK_IMAGE_LAYOUT_GENERAL;

		VkDescriptorImageInfo descriptorDepthSwizzleTableImageInfo = {};
		descriptorDepthSwizzleTableImageInfo.imageView = m_context->GetSwizzleTable(caps.depthbufferFormat);
		descriptorDepthSwizzleTableImageInfo.imageLayout = VK_IMAGE_LAYOUT_GENERAL;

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
			writeSet.dstBinding = DESCRIPTOR_LOCATION_BUFFER_MEMORY_COPY;
			writeSet.descriptorCount = 1;
			writeSet.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
			writeSet.pBufferInfo = &descriptorMemoryCopyBufferInfo;
			writes.push_back(writeSet);
		}

		{
			auto writeSet = Framework::Vulkan::WriteDescriptorSet();
			writeSet.dstSet = descriptorSet;
			writeSet.dstBinding = DESCRIPTOR_LOCATION_IMAGE_SWIZZLETABLE_FB;
			writeSet.descriptorCount = 1;
			writeSet.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
			writeSet.pImageInfo = &descriptorFbSwizzleTableImageInfo;
			writes.push_back(writeSet);
		}

		{
			auto writeSet = Framework::Vulkan::WriteDescriptorSet();
			writeSet.dstSet = descriptorSet;
			writeSet.dstBinding = DESCRIPTOR_LOCATION_IMAGE_SWIZZLETABLE_DEPTH;
			writeSet.descriptorCount = 1;
			writeSet.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
			writeSet.pImageInfo = &descriptorDepthSwizzleTableImageInfo;
			writes.push_back(writeSet);
		}

		if(caps.hasTexture)
		{
			{
				auto writeSet = Framework::Vulkan::WriteDescriptorSet();
				writeSet.dstSet = descriptorSet;
				writeSet.dstBinding = DESCRIPTOR_LOCATION_IMAGE_SWIZZLETABLE_TEX;
				writeSet.descriptorCount = 1;
				writeSet.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
				writeSet.pImageInfo = &descriptorTexSwizzleTableImageInfo;
				writes.push_back(writeSet);
			}

			if(CGsPixelFormats::IsPsmIDTEX(caps.textureFormat))
			{
				auto writeSet = Framework::Vulkan::WriteDescriptorSet();
				writeSet.dstSet = descriptorSet;
				writeSet.dstBinding = DESCRIPTOR_LOCATION_IMAGE_CLUT;
				writeSet.descriptorCount = 1;
				writeSet.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC;
				writeSet.pBufferInfo = &descriptorClutBufferInfo;
				writes.push_back(writeSet);
			}

			if(caps.textureUseDynamicMipLOD)
			{
				auto writeSet = Framework::Vulkan::WriteDescriptorSet();
				writeSet.dstSet = descriptorSet;
				writeSet.dstBinding = DESCRIPTOR_LOCATION_UNIFORM_MIPPARAMS;
				writeSet.descriptorCount = 1;
				writeSet.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
				writeSet.pBufferInfo = &descriptorMipParamsUniformInfo;
				writes.push_back(writeSet);
			}
		}

		m_context->device.vkUpdateDescriptorSets(m_context->device, static_cast<uint32_t>(writes.size()), writes.data(), 0, nullptr);
	}

	m_descriptorSetCache.insert(std::make_pair(caps, descriptorSet));

	return descriptorSet;
}

Framework::Vulkan::CShaderModule CDrawDesktop::CreateFragmentShader(const PIPELINE_CAPS& caps)
{
	using namespace Nuanceur;

	auto b = CShaderBuilder();

	{
		//Inputs
		auto inputPosition = CFloat4Lvalue(b.CreateInput(Nuanceur::SEMANTIC_SYSTEM_POSITION));
		auto inputDepth = CFloat4Lvalue(b.CreateInput(Nuanceur::SEMANTIC_TEXCOORD, 1));
		auto inputColor = CFloat4Lvalue(b.CreateInput(Nuanceur::SEMANTIC_TEXCOORD, 2));
		auto inputTexCoord = CFloat4Lvalue(b.CreateInput(Nuanceur::SEMANTIC_TEXCOORD, 3));
		auto inputFog = CFloat4Lvalue(b.CreateInput(Nuanceur::SEMANTIC_TEXCOORD, 4));

		//Outputs
		auto outputColor = CFloat4Lvalue(b.CreateOutput(Nuanceur::SEMANTIC_SYSTEM_COLOR));

		auto memoryBuffer = CArrayUintValue(b.CreateUniformArrayUint("memoryBuffer", DESCRIPTOR_LOCATION_BUFFER_MEMORY, Nuanceur::SYMBOL_ATTRIBUTE_COHERENT));
		auto memoryBufferCopy = CArrayUintValue(b.CreateUniformArrayUint("memoryBufferCopy", DESCRIPTOR_LOCATION_BUFFER_MEMORY_COPY));
		auto clutBuffer = CArrayUintValue(b.CreateUniformArrayUint("clutBuffer", DESCRIPTOR_LOCATION_IMAGE_CLUT));
		auto texSwizzleTable = CImageUint2DValue(b.CreateImage2DUint(DESCRIPTOR_LOCATION_IMAGE_SWIZZLETABLE_TEX));
		auto fbSwizzleTable = CImageUint2DValue(b.CreateImage2DUint(DESCRIPTOR_LOCATION_IMAGE_SWIZZLETABLE_FB));
		auto depthSwizzleTable = CImageUint2DValue(b.CreateImage2DUint(DESCRIPTOR_LOCATION_IMAGE_SWIZZLETABLE_DEPTH));

		//Push constants
		auto fbDepthParams = CInt4Lvalue(b.CreateUniformInt4("fbDepthParams", Nuanceur::UNIFORM_UNIT_PUSHCONSTANT));
		auto texParams0 = CInt4Lvalue(b.CreateUniformInt4("texParams0", Nuanceur::UNIFORM_UNIT_PUSHCONSTANT));
		auto texParams1 = CInt4Lvalue(b.CreateUniformInt4("texParams1", Nuanceur::UNIFORM_UNIT_PUSHCONSTANT));
		auto texParams2 = CInt4Lvalue(b.CreateUniformInt4("texParams2", Nuanceur::UNIFORM_UNIT_PUSHCONSTANT));
		auto alphaFbParams = CInt4Lvalue(b.CreateUniformInt4("alphaFbParams", Nuanceur::UNIFORM_UNIT_PUSHCONSTANT));
		auto fogColor = CFloat4Lvalue(b.CreateUniformFloat4("fogColor", Nuanceur::UNIFORM_UNIT_PUSHCONSTANT));

		//Uniforms
		auto mipParams0 = CInt4Lvalue(b.CreateUniformInt4("mipParams0", DESCRIPTOR_LOCATION_UNIFORM_MIPPARAMS));
		auto mipParams1 = CInt4Lvalue(b.CreateUniformInt4("mipParams1", DESCRIPTOR_LOCATION_UNIFORM_MIPPARAMS));
		auto mipParams2 = CInt4Lvalue(b.CreateUniformInt4("mipParams2", DESCRIPTOR_LOCATION_UNIFORM_MIPPARAMS));
		auto mipParams3 = CInt4Lvalue(b.CreateUniformInt4("mipParams3", DESCRIPTOR_LOCATION_UNIFORM_MIPPARAMS));
		auto mipParams4 = CFloat4Lvalue(b.CreateUniformFloat4("mipParams4", DESCRIPTOR_LOCATION_UNIFORM_MIPPARAMS));

		auto texBufAddress = CIntLvalue(b.CreateVariableInt("texBufAddress"));
		auto texBufWidth = CIntLvalue(b.CreateVariableInt("texBufWidth"));
		auto texMipLevel = CIntLvalue(b.CreateVariableInt("texMipLevel"));

		auto fbBufAddress = fbDepthParams->x();
		auto fbBufWidth = fbDepthParams->y();
		auto depthBufAddress = fbDepthParams->z();
		auto depthBufWidth = fbDepthParams->w();

		texBufAddress = texParams0->x();
		texBufWidth = texParams0->y();
		auto texSize = texParams0->zw();

		texMipLevel = texParams1->x();
		auto texCsa = texParams1->y();
		auto texA0 = ToFloat(texParams1->z()) * NewFloat(b, 1.0f / 255.f);
		auto texA1 = ToFloat(texParams1->w()) * NewFloat(b, 1.0f / 255.f);

		auto clampMin = texParams2->xy();
		auto clampMax = texParams2->zw();

		auto fbWriteMask = ToUint(alphaFbParams->x());
		auto alphaFix = alphaFbParams->y();
		auto alphaRef = alphaFbParams->z();

		auto srcDepth = ToUint(inputDepth->x() * NewFloat(b, DEPTH_MAX));

		//TODO: Try vectorized shift
		//auto imageColor = ToUint(inputColor * NewFloat4(b, 255.f, 255.f, 255.f, 255.f));

		const uint32 scaleNum = m_context->resolutionScaleNum;
		const uint32 scaleDen = m_context->resolutionScaleDen;
		const uint32 planeCount = m_context->GetPlaneCount();
		const bool isScaled = (planeCount > 1);
		const bool sampleHighResTexture =
		    isScaled &&
		    (caps.textureFormat != CGSHandler::PSMT8) &&
		    (caps.textureFormat != CGSHandler::PSMT4);

		auto textureColor = CFloat4Lvalue(b.CreateVariableFloat("textureColor"));
		textureColor = NewFloat4(b, 1, 1, 1, 1);

		if(caps.hasTexture)
		{
			auto hwMatSample = CFloat4Lvalue(caps.HasHardwareMaterialMap() ? b.CreateVariableFloat("hwMatSample") : textureColor.symbol);

			if(caps.textureUseHardwareImage)
			{
				auto hwTexture = CTexture2DValue(b.CreateTexture2D(DESCRIPTOR_LOCATION_TEXTURE_HARDWARE));
				auto rcpQ = NewFloat(b, 1.0f) / inputTexCoord->z();
				auto textureSt = CFloat2Lvalue(b.CreateVariableFloat("hwTextureSt"));
				textureSt = inputTexCoord->xy() * NewFloat2(rcpQ, rcpQ);
				if((caps.texClampU == CGSHandler::CLAMP_MODE_REGION_CLAMP) || (caps.texClampV == CGSHandler::CLAMP_MODE_REGION_CLAMP))
				{
					auto invTexSize = NewFloat2(b, 1.0f, 1.0f) / ToFloat(texSize);
					auto half = NewFloat2(b, 0.5f, 0.5f);
					auto uvMin = (ToFloat(clampMin) + half) * invTexSize;
					auto uvMax = (ToFloat(clampMax) + half) * invTexSize;
					auto zero2 = NewFloat2(b, 0.0f, 0.0f);
					auto clampedSt = Clamp(NewFloat4(textureSt, zero2), NewFloat4(uvMin, zero2), NewFloat4(uvMax, zero2));
					if((caps.texClampU == CGSHandler::CLAMP_MODE_REGION_CLAMP) && (caps.texClampV == CGSHandler::CLAMP_MODE_REGION_CLAMP))
					{
						textureSt = clampedSt->xy();
					}
					else if(caps.texClampU == CGSHandler::CLAMP_MODE_REGION_CLAMP)
					{
						textureSt = NewFloat2(clampedSt->x(), textureSt->y());
					}
					else
					{
						textureSt = NewFloat2(textureSt->x(), clampedSt->y());
					}
				}
				textureColor = Sample(hwTexture, textureSt);
				if(caps.HasHardwareMaterialMap())
				{
					auto hwMaterial = CTexture2DValue(b.CreateTexture2D(DESCRIPTOR_LOCATION_TEXTURE_MATERIAL));
					hwMatSample = Sample(hwMaterial, textureSt);
				}
			}
			else
			{
				auto clampCoordinates =
				    [&](CInt2Value textureIuv) {
					    auto clampU = CDrawUtils::ClampTexCoord(b, caps.texClampU, textureIuv->x(), texSize->x(), clampMin->x(), clampMax->x());
					    auto clampV = CDrawUtils::ClampTexCoord(b, caps.texClampV, textureIuv->y(), texSize->y(), clampMin->y(), clampMax->y());
					    return NewInt2(clampU, clampV);
				    };

				auto getTextureColor =
				    [&](CInt2Value textureIuv, CIntValue texMipLevel, CIntValue texPlane, CFloat4Lvalue& textureColor) {
					    auto mipIuv = NewInt2(textureIuv->x() >> texMipLevel, textureIuv->y() >> texMipLevel);
#ifndef __APPLE__
					    // Sample textures through the non-coherent binding so GPU L1 cache stays enabled.
					    // PrepareDescriptorSet binds memoryBufferCopy when textureUseMemoryCopy is set,
					    // or memoryBuffer directly otherwise.
					    auto textureSource = memoryBufferCopy;
#else
					    auto textureSource = caps.textureUseMemoryCopy ? memoryBufferCopy : memoryBuffer;
#endif
					    textureColor = CDrawUtils::GetTextureColor(b, caps.textureFormat, caps.clutFormat, mipIuv,
					                                               textureSource, clutBuffer, texSwizzleTable, texBufAddress, texBufWidth, texCsa,
					                                               texPlane, planeCount);
					    if(caps.textureHasAlpha)
					    {
						    CDrawUtils::ExpandAlpha(b, caps.textureFormat, caps.clutFormat, caps.textureBlackIsTransparent, textureColor, texA0, texA1);
					    }
				    };

				auto rcpQ = NewFloat(b, 1.0f) / inputTexCoord->z();
				auto textureSt = CFloat2Lvalue(b.CreateVariableFloat("textureSt"));
				textureSt = inputTexCoord->xy() * NewFloat2(rcpQ, rcpQ);

				if(caps.textureUseDynamicMipLOD)
				{
					auto mipBuf1 = mipParams0->xy();
					auto mipBuf2 = mipParams0->zw();
					auto mipBuf3 = mipParams1->xy();
					auto mipBuf4 = mipParams1->zw();
					auto mipBuf5 = mipParams2->xy();
					auto mipBuf6 = mipParams2->zw();
					auto maxMip = mipParams3->x();
					auto mipL = mipParams3->y();
					auto mipK = mipParams4->x();

					auto lodBias = NewFloat(b, -0.03125f);

					auto expandedMipL = ToFloat(NewInt(b, 1) << mipL);
					auto mipLevelP = Log2(Abs(rcpQ));
					auto mipLevelR = Trunc((mipLevelP * expandedMipL) + mipK + lodBias);
					auto mipLevel = Min(ToInt(mipLevelR), maxMip);

#define ASSIGN_MIP(a)                     \
	BeginIf(b, mipLevel == NewInt(b, a)); \
	{                                     \
		texMipLevel = NewInt(b, a);       \
		texBufAddress = mipBuf##a->x();   \
		texBufWidth = mipBuf##a->y();     \
	}                                     \
	EndIf(b);
					ASSIGN_MIP(1);
					ASSIGN_MIP(2);
					ASSIGN_MIP(3);
					ASSIGN_MIP(4);
					ASSIGN_MIP(5);
					ASSIGN_MIP(6);
#undef ASSIGN_MIP
				}

				auto texCoordF = textureSt * ToFloat(texSize);
				auto texPlane = CIntLvalue(b.CreateVariableInt("texPlane"));
				if(sampleHighResTexture)
				{
					if(scaleNum == 5 && scaleDen == 4)
					{
						auto hrUv = ToInt(texCoordF * NewFloat2(b, 1.25f, 1.25f)) & NewInt2(b, 0x3FFF, 0x3FFF);
						auto mul5 = NewInt(b, 13108);
						auto shift16 = NewInt(b, 16);
						auto five = NewInt(b, 5);
						auto one = NewInt(b, 1);
						auto qX = (hrUv->x() * mul5) >> shift16;
						auto qY = (hrUv->y() * mul5) >> shift16;
						auto rX = hrUv->x() - (qX * five);
						auto rY = hrUv->y() - (qY * five);
						auto texSubX = (rX & one) & (one - (rX >> one));
						auto texSubY = (rY & one) & (one - (rY >> one));
						texPlane = (texSubY << one) | texSubX;
					}
					else if(scaleNum == 3 && scaleDen == 2)
					{
						auto hrUv = ToInt(texCoordF * NewFloat2(b, 1.5f, 1.5f)) & NewInt2(b, 0x7FFF, 0x7FFF);
						auto mul3 = NewInt(b, 21846);
						auto shift16 = NewInt(b, 16);
						auto three = NewInt(b, 3);
						auto one = NewInt(b, 1);
						auto qX = (hrUv->x() * mul3) >> shift16;
						auto qY = (hrUv->y() * mul3) >> shift16;
						auto texSubX = (hrUv->x() - (qX * three)) & one;
						auto texSubY = (hrUv->y() - (qY * three)) & one;
						texPlane = (texSubY << one) | texSubX;
					}
					else
					{
						auto scaleF = NewFloat2(b, static_cast<float>(scaleNum), static_cast<float>(scaleNum));
						auto fracUv = Fract(texCoordF);
						auto subUv = ToInt(fracUv * scaleF);
						auto texSubX = Clamp(subUv->x(), NewInt(b, 0), NewInt(b, static_cast<int32>(scaleNum - 1)));
						auto texSubY = Clamp(subUv->y(), NewInt(b, 0), NewInt(b, static_cast<int32>(scaleNum - 1)));
						if((scaleNum & (scaleNum - 1)) == 0)
						{
							int32 shift = 0;
							for(uint32 v = scaleNum; v > 1; v >>= 1) shift++;
							texPlane = (texSubY << NewInt(b, shift)) | texSubX;
						}
						else
						{
							texPlane = (texSubY * NewInt(b, static_cast<int32>(scaleNum))) + texSubX;
						}
					}
				}
				else
				{
					texPlane = NewInt(b, 0);
				}

				if(caps.textureUseLinearFiltering)
				{
					//Linear Sampling
					//-------------------------------------

					auto textureLinearPos = CFloat2Lvalue(b.CreateVariableFloat("textureLinearPos"));
					auto textureLinearAb = CFloat2Lvalue(b.CreateVariableFloat("textureLinearAb"));
					auto textureIuv0 = CInt2Lvalue(b.CreateVariableInt("textureIuv0"));
					auto textureIuv1 = CInt2Lvalue(b.CreateVariableInt("textureIuv1"));
					auto textureColorA = CFloat4Lvalue(b.CreateVariableFloat("textureColorA"));
					auto textureColorB = CFloat4Lvalue(b.CreateVariableFloat("textureColorB"));
					auto textureColorC = CFloat4Lvalue(b.CreateVariableFloat("textureColorC"));
					auto textureColorD = CFloat4Lvalue(b.CreateVariableFloat("textureColorD"));

					textureLinearPos = texCoordF + NewFloat2(b, -0.5f, -0.5f);
					//Check if ST is infinite due to being divided by a Q equal to zero.
					//Happens in map rendering for Simple 2000 Series Vol. 90 - The OneeChambara 2.
					textureLinearAb = Mix(Fract(textureLinearPos), NewFloat2(b, 0, 0), IsInf(textureSt));

					if(isScaled)
					{
						auto flooredPos = NewFloat2(textureLinearPos->x() - textureLinearAb->x(),
						                            textureLinearPos->y() - textureLinearAb->y());
						textureIuv0 = ToInt(flooredPos);
					}
					else
					{
						textureIuv0 = ToInt(textureLinearPos);
					}
					textureIuv1 = textureIuv0 + NewInt2(b, 1, 1);

					auto textureClampIuv0 = clampCoordinates(textureIuv0);
					auto textureClampIuv1 = clampCoordinates(textureIuv1);

					getTextureColor(NewInt2(textureClampIuv0->x(), textureClampIuv0->y()), texMipLevel, texPlane, textureColorA);
					getTextureColor(NewInt2(textureClampIuv1->x(), textureClampIuv0->y()), texMipLevel, texPlane, textureColorB);
					getTextureColor(NewInt2(textureClampIuv0->x(), textureClampIuv1->y()), texMipLevel, texPlane, textureColorC);
					getTextureColor(NewInt2(textureClampIuv1->x(), textureClampIuv1->y()), texMipLevel, texPlane, textureColorD);

					auto fx4 = NewFloat4(textureLinearAb->x(), textureLinearAb->x(), textureLinearAb->x(), textureLinearAb->x());
					auto fy4 = NewFloat4(textureLinearAb->y(), textureLinearAb->y(), textureLinearAb->y(), textureLinearAb->y());
					auto topColor = textureColorA + ((textureColorB - textureColorA) * fx4);
					auto botColor = textureColorC + ((textureColorD - textureColorC) * fx4);
					textureColor = topColor + ((botColor - topColor) * fy4);
				}
				else
				{
					//Point Sampling
					//------------------------------
					auto texelPos = ToInt(texCoordF);
					auto clampTexPos = clampCoordinates(texelPos);
					getTextureColor(clampTexPos, texMipLevel, texPlane, textureColor);
				}
			}

			switch(caps.textureFunction)
			{
			case CGSHandler::TEX0_FUNCTION_MODULATE:
				textureColor = textureColor * inputColor * NewFloat4(b, 2, 2, 2, 2);
				textureColor = Clamp(textureColor, NewFloat4(b, 0, 0, 0, 0), NewFloat4(b, 1, 1, 1, 1));
				if(!caps.textureHasAlpha)
				{
					textureColor = NewFloat4(textureColor->xyz(), inputColor->w());
				}
				break;
			case CGSHandler::TEX0_FUNCTION_DECAL:
				if(!caps.textureHasAlpha)
				{
					textureColor = NewFloat4(textureColor->xyz(), inputColor->w());
				}
				break;
			case CGSHandler::TEX0_FUNCTION_HIGHLIGHT:
			{
				auto tempColor = (textureColor->xyz() * inputColor->xyz() * NewFloat3(b, 2, 2, 2)) + inputColor->www();
				if(caps.textureHasAlpha)
				{
					textureColor = NewFloat4(tempColor, inputColor->w() + textureColor->w());
				}
				else
				{
					textureColor = NewFloat4(tempColor, inputColor->w());
				}
				textureColor = Clamp(textureColor, NewFloat4(b, 0, 0, 0, 0), NewFloat4(b, 1, 1, 1, 1));
			}
			break;
			case CGSHandler::TEX0_FUNCTION_HIGHLIGHT2:
			{
				auto tempColor = (textureColor->xyz() * inputColor->xyz() * NewFloat3(b, 2, 2, 2)) + inputColor->www();
				if(caps.textureHasAlpha)
				{
					textureColor = NewFloat4(tempColor, textureColor->w());
				}
				else
				{
					textureColor = NewFloat4(tempColor, inputColor->w());
				}
				textureColor = Clamp(textureColor, NewFloat4(b, 0, 0, 0, 0), NewFloat4(b, 1, 1, 1, 1));
			}
			break;
			default:
				assert(false);
				break;
			}

			if(caps.HasHardwareMaterialMap())
			{
				// Companion normal/specular/cavity map (R=Nx, G=Ny, B=Specular/Glass mask, A=Cavity AO)
				auto zero = NewFloat(b, 0.0f);
				auto one = NewFloat(b, 1.0f);
				auto two = NewFloat(b, 2.0f);

				auto clampF = [&](const CFloatValue& v, float lo, float hi) {
					return Clamp(NewFloat4(v, zero, zero, zero),
					             NewFloat4(b, lo, lo, lo, lo),
					             NewFloat4(b, hi, hi, hi, hi))
					    ->x();
				};

				auto nx = (hwMatSample->x() * two) - one;
				auto ny = (hwMatSample->y() * two) - one;
				auto specMask = hwMatSample->z() * one;
				auto cavityAo = hwMatSample->w() * one;

				// Second-order Taylor approximation of sqrt(1 - nx^2 - ny^2)
				auto nxy2 = clampF((nx * nx) + (ny * ny), 0.0f, 0.90f);
				auto nz = one - (NewFloat(b, 0.5f) * nxy2) - (NewFloat(b, 0.125f) * nxy2 * nxy2);

				// Overhead-left daylight directional relief (neutral = 1.0 on flat normals)
				auto nDotL = clampF((nx * NewFloat(b, -0.48f)) + (ny * NewFloat(b, -0.58f)) + (nz * NewFloat(b, 0.657f)), 0.0f, 1.0f);
				auto relief = nDotL * NewFloat(b, 1.522f);
				auto diffuseFactor = clampF(NewFloat(b, 0.46f) + (NewFloat(b, 0.54f) * relief), 0.44f, 1.42f);
				auto cavityFactor = NewFloat(b, 0.46f) + (NewFloat(b, 0.54f) * cavityAo);
				auto shadeFactor = diffuseFactor * cavityFactor;

				// Dynamic screen-angle view vector for moving sky reflections & sun glints
				const float scaledW = 640.0f * static_cast<float>(scaleNum) / static_cast<float>(scaleDen);
				const float scaledH = 448.0f * static_cast<float>(scaleNum) / static_cast<float>(scaleDen);
				auto sx = (clampF(inputPosition->x() * NewFloat(b, 1.0f / scaledW), 0.0f, 1.0f) * two) - one;
				auto sy = (clampF(inputPosition->y() * NewFloat(b, 1.0f / scaledH), 0.0f, 1.0f) * two) - one;

				auto hx = NewFloat(b, -0.48f) - (NewFloat(b, 0.38f) * sx);
				auto hy = NewFloat(b, -0.58f) - (NewFloat(b, 0.32f) * sy);
				auto hz = NewFloat(b, 1.527f);
				auto hDotN = clampF(((nx * hx) + (ny * hy) + (nz * hz)) * NewFloat(b, 0.585f), 0.0f, 1.0f);
				auto s2 = hDotN * hDotN;
				auto s4 = s2 * s2;
				auto s8 = s4 * s4;

				// Gate reflections smoothly off during fade-to-black while keeping full sky reflections on shadowed daytime facades
				auto envScale = CFloatLvalue(b.CreateVariableFloat("envScale"));
				if(caps.textureFunction == CGSHandler::TEX0_FUNCTION_DECAL)
				{
					envScale = NewFloat(b, 1.0f);
				}
				else
				{
					envScale = clampF((inputColor->x() + inputColor->y() + inputColor->z()) * NewFloat(b, 1.8f), 0.0f, 1.0f);
				}

				auto reflBand = clampF(NewFloat(b, 0.48f) - (NewFloat(b, 0.38f) * sy) - (NewFloat(b, 0.72f) * ny) + (NewFloat(b, 0.32f) * nx) + (NewFloat(b, 0.18f) * sx), 0.08f, 1.0f);
				auto skyAmt = specMask * (NewFloat(b, 0.14f) + (NewFloat(b, 0.34f) * reflBand)) * cavityFactor * envScale;
				auto sunAmt = specMask * s8 * NewFloat(b, 0.62f) * cavityFactor * envScale;
				auto invSky = one - skyAmt;

				auto baseR = (textureColor->x() * shadeFactor * invSky) + (NewFloat(b, 0.64f) * skyAmt) + (NewFloat(b, 1.00f) * sunAmt);
				auto baseG = (textureColor->y() * shadeFactor * invSky) + (NewFloat(b, 0.84f) * skyAmt) + (NewFloat(b, 0.97f) * sunAmt);
				auto baseB = (textureColor->z() * shadeFactor * invSky) + (NewFloat(b, 1.00f) * skyAmt) + (NewFloat(b, 0.90f) * sunAmt);
				auto origAlpha = textureColor->w() * one;

				textureColor = Clamp(NewFloat4(baseR, baseG, baseB, origAlpha),
				                     NewFloat4(b, 0.0f, 0.0f, 0.0f, 0.0f),
				                     NewFloat4(b, 1.0f, 1.0f, 1.0f, 1.0f));
			}
		}
		else
		{
			textureColor = inputColor->xyzw();
		}

		if(caps.hasFog)
		{
			auto fogMixColor = Mix(textureColor->xyz(), fogColor->xyz(), inputFog->xxx());
			textureColor = NewFloat4(fogMixColor, textureColor->w());
		}

		auto writeColor = CBoolLvalue(b.CreateVariableBool("writeColor"));
		auto writeDepth = CBoolLvalue(b.CreateVariableBool("writeDepth"));
		auto writeAlpha = CBoolLvalue(b.CreateVariableBool("writeAlpha"));

		writeColor = NewBool(b, true);
		writeDepth = NewBool(b, true);
		writeAlpha = NewBool(b, true);

		auto hrPos = ToInt(inputPosition->xy());
		auto screenPos = CInt2Lvalue(b.CreateVariableInt("screenPos"));
		auto plane = CIntLvalue(b.CreateVariableInt("plane"));
		CMemoryUtils::SplitScaledPos(b, hrPos, scaleNum, scaleDen, screenPos, plane);

		switch(caps.scanMask)
		{
		default:
			assert(false);
			[[fallthrough]];
		case 0:
			break;
		case 2:
		{
			auto write = (screenPos->y() & NewInt(b, 1)) != NewInt(b, 0);
			writeColor = write;
			writeDepth = write;
		}
		break;
		case 3:
		{
			auto write = (screenPos->y() & NewInt(b, 1)) == NewInt(b, 0);
			writeColor = write;
			writeDepth = write;
		}
		break;
		}

		auto fbAddress = CIntLvalue(b.CreateVariableInt("fbAddress"));
		auto depthAddress = CIntLvalue(b.CreateVariableInt("depthAddress"));

		switch(caps.framebufferFormat)
		{
		default:
			assert(false);
			[[fallthrough]];
		case CGSHandler::PSMCT32:
		case CGSHandler::PSMCT24:
		case CGSHandler::PSMZ32:
		case CGSHandler::PSMZ24:
			fbAddress = CMemoryUtils::GetPixelAddress<CGsPixelFormats::STORAGEPSMCT32>(
			    b, fbSwizzleTable, fbBufAddress, fbBufWidth, screenPos);
			break;
		case CGSHandler::PSMCT16:
		case CGSHandler::PSMCT16S:
		case CGSHandler::PSMZ16S:
			fbAddress = CMemoryUtils::GetPixelAddress<CGsPixelFormats::STORAGEPSMCT16>(
			    b, fbSwizzleTable, fbBufAddress, fbBufWidth, screenPos);
			break;
		}

		switch(caps.depthbufferFormat)
		{
		default:
			assert(false);
			[[fallthrough]];
		case CGSHandler::PSMZ32:
		case CGSHandler::PSMZ24:
			depthAddress = CMemoryUtils::GetPixelAddress<CGsPixelFormats::STORAGEPSMZ32>(
			    b, depthSwizzleTable, depthBufAddress, depthBufWidth, screenPos);
			break;
		case CGSHandler::PSMZ16:
		case CGSHandler::PSMZ16S:
			depthAddress = CMemoryUtils::GetPixelAddress<CGsPixelFormats::STORAGEPSMZ16>(
			    b, depthSwizzleTable, depthBufAddress, depthBufWidth, screenPos);
			break;
		}

		//Prevent writing out of bounds (seems to cause wierd issues
		//on Intel GPUs with games such as SNK vs. Capcom: SVC Chaos)
		fbAddress = CMemoryUtils::ScaleByteAddress(b, fbAddress, plane, planeCount);
		depthAddress = CMemoryUtils::ScaleByteAddress(b, depthAddress, plane, planeCount);

		auto srcIColor = CInt4Lvalue(b.CreateVariableInt("srcIColor"));
		srcIColor = ToInt(textureColor->xyzw() * NewFloat4(b, 255.f, 255.f, 255.f, 255.f));

		CDrawUtils::AlphaTest(b, caps.alphaTestFunction, caps.alphaTestFailAction, srcIColor, alphaRef,
		                      writeColor, writeDepth, writeAlpha);

		BeginInvocationInterlock(b);

		auto dstPixel = CUintLvalue(b.CreateVariableUint("dstPixel"));
		auto dstDepth = CUintLvalue(b.CreateVariableUint("dstDepth"));
		auto dstIColor = CInt4Lvalue(b.CreateVariableInt("dstIColor"));

		auto finalPixel = CUintLvalue(b.CreateVariableUint("finalPixel"));
		auto finalIColor = CInt4Lvalue(b.CreateVariableInt("finalIColor"));

		bool canDiscardAlpha =
		    (caps.alphaTestFunction != CGSHandler::ALPHA_TEST_ALWAYS) &&
		    (caps.alphaTestFailAction == CGSHandler::ALPHA_TEST_FAIL_RGBONLY);
		bool needsDstColor = (caps.hasAlphaBlending != 0) || (caps.maskColor != 0) || canDiscardAlpha || (caps.hasDstAlphaTest != 0);
		if(needsDstColor)
		{
			switch(caps.framebufferFormat)
			{
			default:
				assert(false);
				[[fallthrough]];
			case CGSHandler::PSMCT32:
			case CGSHandler::PSMZ32:
			{
				dstPixel = CMemoryUtils::Memory_Read32(b, memoryBuffer, fbAddress);
				dstIColor = CMemoryUtils::PSM32ToIVec4(b, dstPixel);
			}
			break;
			case CGSHandler::PSMCT24:
			case CGSHandler::PSMZ24:
			{
				dstPixel = CMemoryUtils::Memory_Read24(b, memoryBuffer, fbAddress);
				dstIColor = CMemoryUtils::PSM32ToIVec4(b, dstPixel);
			}
			break;
			case CGSHandler::PSMCT16:
			case CGSHandler::PSMCT16S:
			case CGSHandler::PSMZ16S:
			{
				dstPixel = CMemoryUtils::Memory_Read16(b, memoryBuffer, fbAddress);
				dstIColor = CMemoryUtils::PSM16ToIVec4(b, dstPixel);
			}
			break;
			}
		}
		else
		{
			dstPixel = NewUint(b, 0);
			dstIColor = NewInt4(b, 0, 0, 0, 0);
		}

		if(caps.hasDstAlphaTest)
		{
			CDrawUtils::DestinationAlphaTest(b, caps.framebufferFormat, caps.dstAlphaTestRef, dstPixel, writeColor, writeDepth);
		}

		bool needsDstDepth = (caps.depthTestFunction == CGSHandler::DEPTH_TEST_GEQUAL) ||
		                     (caps.depthTestFunction == CGSHandler::DEPTH_TEST_GREATER);
		if(needsDstDepth)
		{
			dstDepth = CDrawUtils::GetDepth(b, caps.depthbufferFormat, depthAddress, memoryBuffer);
		}

		auto depthTestResult = CBoolLvalue(b.CreateVariableBool("depthTestResult"));
		switch(caps.depthTestFunction)
		{
		case CGSHandler::DEPTH_TEST_ALWAYS:
			depthTestResult = NewBool(b, true);
			break;
		case CGSHandler::DEPTH_TEST_NEVER:
			depthTestResult = NewBool(b, false);
			break;
		case CGSHandler::DEPTH_TEST_GEQUAL:
			depthTestResult = srcDepth >= dstDepth;
			break;
		case CGSHandler::DEPTH_TEST_GREATER:
			depthTestResult = srcDepth > dstDepth;
			break;
		}

		BeginIf(b, !depthTestResult);
		{
			writeColor = NewBool(b, false);
			writeDepth = NewBool(b, false);
		}
		EndIf(b);

		if(caps.hasAlphaBlending)
		{
			//Blend
			auto alphaA = CDrawUtils::GetAlphaABD(b, caps.alphaA, srcIColor, dstIColor);
			auto alphaB = CDrawUtils::GetAlphaABD(b, caps.alphaB, srcIColor, dstIColor);
			auto alphaC = CDrawUtils::GetAlphaC(b, caps.alphaC, srcIColor, dstIColor, alphaFix);
			auto alphaD = CDrawUtils::GetAlphaABD(b, caps.alphaD, srcIColor, dstIColor);

			auto blendedRGB = ShiftRightArithmetic((alphaA - alphaB) * alphaC, NewInt3(b, 7, 7, 7)) + alphaD;
			auto blendedIColor = NewInt4(blendedRGB, srcIColor->w());
			if(caps.colClamp)
			{
				finalIColor = Clamp(blendedIColor, NewInt4(b, 0, 0, 0, 0), NewInt4(b, 255, 255, 255, 255));
			}
			else
			{
				finalIColor = blendedIColor & NewInt4(b, 255, 255, 255, 255);
			}
		}
		else
		{
			finalIColor = srcIColor->xyzw();
		}

		if(caps.fba)
		{
			finalIColor = NewInt4(finalIColor->xyz(), finalIColor->w() | NewInt(b, 0x80));
		}

		if(canDiscardAlpha)
		{
			BeginIf(b, !writeAlpha);
			{
				finalIColor = NewInt4(finalIColor->xyz(), dstIColor->w());
			}
			EndIf(b);
		}

		BeginIf(b, writeColor);
		{
			switch(caps.framebufferFormat)
			{
			default:
				assert(false);
				[[fallthrough]];
			case CGSHandler::PSMCT32:
			case CGSHandler::PSMCT24:
			case CGSHandler::PSMZ32:
			case CGSHandler::PSMZ24:
			{
				finalPixel = CMemoryUtils::IVec4ToPSM32(b, finalIColor);
			}
			break;
			case CGSHandler::PSMCT16:
			case CGSHandler::PSMCT16S:
			case CGSHandler::PSMZ16S:
			{
				finalPixel = CMemoryUtils::IVec4ToPSM16(b, finalIColor);
			}
			break;
			}

			finalPixel = (finalPixel & fbWriteMask) | (dstPixel & ~fbWriteMask);

			CDrawUtils::WriteToFramebuffer(b, caps.framebufferFormat, memoryBuffer, fbAddress, finalPixel);
		}
		EndIf(b);

		if(caps.writeDepth)
		{
			BeginIf(b, writeDepth);
			{
				CDrawUtils::WriteToDepthbuffer(b, caps.depthbufferFormat, memoryBuffer, depthAddress, srcDepth);
			}
			EndIf(b);
		}

		EndInvocationInterlock(b);

		outputColor = ToFloat(finalIColor) / NewFloat4(b, 255.f, 255.f, 255.f, 255.f);
	}

	Framework::CMemStream shaderStream;
	Nuanceur::CSpirvShaderGenerator::Generate(shaderStream, b, Nuanceur::CSpirvShaderGenerator::SHADER_TYPE_FRAGMENT);
	shaderStream.Seek(0, Framework::STREAM_SEEK_SET);
	return Framework::Vulkan::CShaderModule(m_context->device, shaderStream);
}

void CDrawDesktop::FlushVertices()
{
	uint32 vertexCount = m_passVertexEnd - m_passVertexStart;
	if(vertexCount == 0) return;

	auto& frame = m_frames[m_frameCommandBuffer->GetCurrentFrame()];
	auto commandBuffer = m_frameCommandBuffer->GetCommandBuffer();

	if(m_pipelineCaps.textureUseMemoryCopy)
	{
		assert(!m_renderPassBegun);

		//We need to keep a copy of the memory (word-interleaved across all subpixel planes)
		const VkDeviceSize planeCount = m_context->GetPlaneCount();
		VkBufferCopy bufferCopy = {};
		bufferCopy.srcOffset = static_cast<VkDeviceSize>(m_memoryCopyAddress) * planeCount;
		bufferCopy.dstOffset = static_cast<VkDeviceSize>(m_memoryCopyAddress) * planeCount;
		bufferCopy.size = static_cast<VkDeviceSize>(m_memoryCopySize) * planeCount;

		m_context->device.vkCmdCopyBuffer(commandBuffer, m_context->memoryBuffer, m_context->memoryBufferCopy, 1, &bufferCopy);

		m_memoryCopyRegion.Reset();
	}

	//Find pipeline and create it if we've never encountered it before
	auto drawPipeline = m_pipelineCache.TryGetPipeline(m_pipelineCaps);
	if(!drawPipeline)
	{
		drawPipeline = m_pipelineCache.RegisterPipeline(m_pipelineCaps, CreateDrawPipeline(m_pipelineCaps));
	}

	const uint32 scaleNum = m_context->resolutionScaleNum;
	const uint32 scaleDen = m_context->resolutionScaleDen;
	const uint32 scaledDrawAreaSize = (DRAW_AREA_SIZE * scaleNum) / scaleDen;

	{
		VkViewport viewport = {};
		viewport.width = static_cast<float>(scaledDrawAreaSize);
		viewport.height = static_cast<float>(scaledDrawAreaSize);
		viewport.maxDepth = 1.0f;
		m_context->device.vkCmdSetViewport(commandBuffer, 0, 1, &viewport);

		const uint32 scX0 = (m_scissorX * scaleNum) / scaleDen;
		const uint32 scY0 = (m_scissorY * scaleNum) / scaleDen;
		const uint32 scX1 = ((m_scissorX + m_scissorWidth) * scaleNum + scaleDen - 1) / scaleDen;
		const uint32 scY1 = ((m_scissorY + m_scissorHeight) * scaleNum + scaleDen - 1) / scaleDen;

		VkRect2D scissor = {};
		scissor.offset.x = scX0;
		scissor.offset.y = scY0;
		scissor.extent.width = (scX1 > scX0) ? (scX1 - scX0) : 0;
		scissor.extent.height = (scY1 > scY0) ? (scY1 - scY0) : 0;
		m_context->device.vkCmdSetScissor(commandBuffer, 0, 1, &scissor);
	}

	if(!m_renderPassBegun)
	{
		m_context->annotations.PushCommandLabel(commandBuffer, string_format("Draw (FBP: 0x%06X, ZBP: 0x%06X)", m_pushConstants.fbBufAddr, m_pushConstants.depthBufAddr).c_str());

		auto memoryBarrier = Framework::Vulkan::MemoryBarrier();
		memoryBarrier.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
		memoryBarrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;

		m_context->device.vkCmdPipelineBarrier(commandBuffer,
		                                       VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,
		                                       VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
		                                       0, 1, &memoryBarrier, 0, nullptr, 0, nullptr);

		auto renderPassBeginInfo = Framework::Vulkan::RenderPassBeginInfo();
		renderPassBeginInfo.renderPass = m_renderPass;
		renderPassBeginInfo.renderArea.extent.width = scaledDrawAreaSize;
		renderPassBeginInfo.renderArea.extent.height = scaledDrawAreaSize;
		renderPassBeginInfo.framebuffer = m_framebuffer;
		m_context->device.vkCmdBeginRenderPass(commandBuffer, &renderPassBeginInfo, VK_SUBPASS_CONTENTS_INLINE);

		m_renderPassBegun = true;
	}

	//Add a barrier to ensure reads/writes are complete before writing to GS memory
	//On Apple M1 GPU, this doesn't seem to be supported and needed, so we disable it
	//Not sure about Intel GPUs on macOS though
#ifndef __APPLE__
	{
		auto memoryBarrier = Framework::Vulkan::MemoryBarrier();
		memoryBarrier.srcAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
		memoryBarrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;

		m_context->device.vkCmdPipelineBarrier(commandBuffer, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
		                                       VK_DEPENDENCY_BY_REGION_BIT, 1, &memoryBarrier, 0, nullptr, 0, nullptr);
	}
#endif

	VkDescriptorSet descriptorSet = VK_NULL_HANDLE;
	std::vector<uint32> descriptorDynamicOffsets;

	if(m_pipelineCaps.hasTexture && m_pipelineCaps.textureUseHardwareImage)
	{
		assert(m_hardwareTextureDescSet != VK_NULL_HANDLE);
		descriptorSet = m_hardwareTextureDescSet;
	}
	else
	{
		auto descriptorSetCaps = make_convertible<DESCRIPTORSET_CAPS>(0);
		descriptorSetCaps.hasTexture = m_pipelineCaps.hasTexture;
		descriptorSetCaps.textureUseMemoryCopy = m_pipelineCaps.textureUseMemoryCopy;
		descriptorSetCaps.framebufferFormat = m_pipelineCaps.framebufferFormat;
		descriptorSetCaps.depthbufferFormat = m_pipelineCaps.depthbufferFormat;
		descriptorSetCaps.textureFormat = m_pipelineCaps.textureFormat;
		descriptorSetCaps.textureUseDynamicMipLOD = m_pipelineCaps.textureUseDynamicMipLOD;
		descriptorSetCaps.frameNumber = m_frameCommandBuffer->GetCurrentFrame();

		descriptorSet = PrepareDescriptorSet(drawPipeline->descriptorSetLayout, descriptorSetCaps);

		//Ordering for dynamic offsets
		static_assert(DESCRIPTOR_LOCATION_IMAGE_CLUT < DESCRIPTOR_LOCATION_UNIFORM_MIPPARAMS);

		if(m_pipelineCaps.hasTexture && CGsPixelFormats::IsPsmIDTEX(m_pipelineCaps.textureFormat))
		{
			descriptorDynamicOffsets.push_back(m_clutBufferOffset);
		}
		if(m_pipelineCaps.hasTexture && m_pipelineCaps.textureUseDynamicMipLOD)
		{
			descriptorDynamicOffsets.push_back(m_mipParamsIndex * sizeof(DRAW_PIPELINE_MIPPARAMS_UNIFORMS));
		}
	}

	m_context->device.vkCmdBindDescriptorSets(commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS, drawPipeline->pipelineLayout,
	                                          0, 1, &descriptorSet, static_cast<uint32_t>(descriptorDynamicOffsets.size()), descriptorDynamicOffsets.data());

	m_context->device.vkCmdBindPipeline(commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS, drawPipeline->pipeline);

	VkDeviceSize vertexBufferOffset = (m_passVertexStart * sizeof(PRIM_VERTEX));
	VkBuffer vertexBuffer = frame.vertexBuffer;
	m_context->device.vkCmdBindVertexBuffers(commandBuffer, 0, 1, &vertexBuffer, &vertexBufferOffset);

	m_context->device.vkCmdPushConstants(commandBuffer, drawPipeline->pipelineLayout, VK_SHADER_STAGE_FRAGMENT_BIT,
	                                     0, sizeof(DRAW_PIPELINE_PUSHCONSTANTS), &m_pushConstants);

	m_context->device.vkCmdDraw(commandBuffer, vertexCount, 1, 0, 0);

	m_passVertexStart = m_passVertexEnd;
}

void CDrawDesktop::FlushRenderPass()
{
	FlushVertices();
	if(m_renderPassBegun)
	{
		auto commandBuffer = m_frameCommandBuffer->GetCommandBuffer();
		m_context->device.vkCmdEndRenderPass(commandBuffer);
		m_context->annotations.PopCommandLabel(commandBuffer);
		m_renderPassBegun = false;
	}
}
