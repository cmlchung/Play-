#include "GSH_Vulkan.h"
#include <cstring>
#include "std_experimental_map.h"
#include "../GsPixelFormats.h"
#include "../GsTransferRange.h"
#include "Log.h"
#include "AppConfig.h"
#include "GSH_VulkanPlatformDefs.h"
#include "GSH_VulkanDrawDesktop.h"
#include "GSH_VulkanDrawMobile.h"
#include "GSH_VulkanDeviceInfo.h"
#include "vulkan/Loader.h"
#include "vulkan/StructDefs.h"
#include "vulkan/StructChain.h"
#include "vulkan/Utils.h"
#include "vulkan/ShaderModule.h"
#include "MemStream.h"
#include "nuanceur/Builder.h"
#include "nuanceur/generators/SpirvShaderGenerator.h"

#define LOG_NAME ("gsh_vulkan")

using namespace GSH_Vulkan;

static uint32 MakeColor(uint8 r, uint8 g, uint8 b, uint8 a)
{
	return (a << 24) | (b << 16) | (g << 8) | (r);
}

static uint16 RGBA32ToRGBA16(uint32 inputColor)
{
	uint32 result = 0;
	result |= ((inputColor & 0x000000F8) >> (0 + 3)) << 0;
	result |= ((inputColor & 0x0000F800) >> (8 + 3)) << 5;
	result |= ((inputColor & 0x00F80000) >> (16 + 3)) << 10;
	result |= ((inputColor & 0x80000000) >> 31) << 15;
	return result;
}

template <typename StorageFormat>
static Framework::Vulkan::CImage CreateSwizzleTable(Framework::Vulkan::CDevice& device,
                                                    const VkPhysicalDeviceMemoryProperties& memoryProperties, VkQueue queue, Framework::Vulkan::CCommandBufferPool& commandBufferPool)
{
	auto result = Framework::Vulkan::CImage(device, memoryProperties,
	                                        VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
	                                        VK_FORMAT_R32_UINT, StorageFormat::PAGEWIDTH, StorageFormat::PAGEHEIGHT);
	result.Fill(queue, commandBufferPool, memoryProperties,
	            CGsPixelFormats::CPixelIndexor<StorageFormat>::GetPageOffsets());
	result.SetLayout(queue, commandBufferPool, VK_IMAGE_LAYOUT_GENERAL);
	return result;
}

CGSH_Vulkan::CGSH_Vulkan()
{
	m_context = std::make_shared<CContext>();
}

Framework::Vulkan::CInstance CGSH_Vulkan::CreateInstance(bool useValidationLayers)
{
	auto instanceCreateInfo = Framework::Vulkan::InstanceCreateInfo();

	std::vector<const char*> layers;
#if defined(_DEBUG)
	static const char* validationLayerName = "VK_LAYER_KHRONOS_validation";
	if(useValidationLayers)
	{
		useValidationLayers = Framework::Vulkan::CLoader::GetInstance().IsInstanceLayerPresent(validationLayerName);
	}
	if(useValidationLayers)
	{
		layers.push_back(validationLayerName);
	}
#endif

	std::vector<const char*> extensions;
	extensions.push_back(VK_KHR_SURFACE_EXTENSION_NAME);
	extensions.push_back(VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME);
#if GSH_VULKAN_USE_ANNOTATIONS
	if(
	    Framework::Vulkan::CLoader::GetInstance().IsInstanceExtensionPresent(VK_EXT_DEBUG_UTILS_EXTENSION_NAME)
#if defined(__ANDROID__)
	    || useValidationLayers //On Android, the validation layer implements the debug utils extension, but it doesn't seem to be reported properly
#endif
	)
	{
		extensions.push_back(VK_EXT_DEBUG_UTILS_EXTENSION_NAME);
	}
#endif
#ifdef _WIN32
	extensions.push_back(VK_KHR_WIN32_SURFACE_EXTENSION_NAME);
#endif
#ifdef __APPLE__
#if TARGET_OS_IPHONE
	extensions.push_back(VK_MVK_IOS_SURFACE_EXTENSION_NAME);
#else
	extensions.push_back(VK_MVK_MACOS_SURFACE_EXTENSION_NAME);
#endif
#endif
#ifdef __linux__
#ifdef __ANDROID__
	extensions.push_back(VK_KHR_ANDROID_SURFACE_EXTENSION_NAME);
#else
	extensions.push_back(VK_KHR_XCB_SURFACE_EXTENSION_NAME);
#endif
#endif

	auto appInfo = Framework::Vulkan::ApplicationInfo();
	appInfo.pApplicationName = "Play!";
	appInfo.pEngineName = "Play!";
#if GSH_VULKAN_IS_DESKTOP
	appInfo.apiVersion = VK_API_VERSION_1_2;
#elif GSH_VULKAN_IS_MOBILE
	appInfo.apiVersion = VK_API_VERSION_1_0;
#else
#error Unsupported Vulkan flavor
#endif

	instanceCreateInfo.pApplicationInfo = &appInfo;
	instanceCreateInfo.enabledExtensionCount = static_cast<uint32>(extensions.size());
	instanceCreateInfo.ppEnabledExtensionNames = extensions.data();
	instanceCreateInfo.enabledLayerCount = static_cast<uint32>(layers.size());
	instanceCreateInfo.ppEnabledLayerNames = layers.data();
	return Framework::Vulkan::CInstance(instanceCreateInfo);
}

void CGSH_Vulkan::InitializeImpl()
{
	assert(!m_instance.IsEmpty());
	m_context->instance = &m_instance;

	auto physicalDevices = GetPhysicalDevices();
	assert(!physicalDevices.empty());
	auto physicalDeviceIndex = GetPhysicalDeviceIndex(physicalDevices);
	m_context->physicalDevice = physicalDevices[physicalDeviceIndex];

	auto renderQueueFamilies = GetRenderQueueFamilies(m_context->physicalDevice);
	assert(!renderQueueFamilies.empty());
	auto renderQueueFamily = renderQueueFamilies[0];

	m_instance.vkGetPhysicalDeviceMemoryProperties(m_context->physicalDevice, &m_context->physicalDeviceMemoryProperties);

	if(m_context->surface)
	{
		auto surfaceFormats = GetDeviceSurfaceFormats(m_context->physicalDevice);
		assert(surfaceFormats.size() > 0);
		int surfaceFormatIndex = 0;
		//Look for a suitable surface format
		for(int i = 0; i < surfaceFormats.size(); i++)
		{
			const auto& surfaceFormat = surfaceFormats[i];
			if(surfaceFormat.colorSpace != VK_COLORSPACE_SRGB_NONLINEAR_KHR)
			{
				continue;
			}
			if(
			    (surfaceFormat.format == VK_FORMAT_B8G8R8A8_UNORM) ||
			    (surfaceFormat.format == VK_FORMAT_R8G8B8A8_UNORM))
			{
				surfaceFormatIndex = i;
				break;
			}
		}
		m_context->surfaceFormat = surfaceFormats[surfaceFormatIndex];
	}

	CreateDevice(m_context->physicalDevice);
	m_context->device.vkGetDeviceQueue(m_context->device, renderQueueFamily, 0, &m_context->queue);
	m_context->commandBufferPool = Framework::Vulkan::CCommandBufferPool(m_context->device, renderQueueFamily);
	{
		const auto scale = GetDesiredResolutionScale();
		m_context->resolutionScaleNum = scale.num;
		m_context->resolutionScaleDen = scale.den;
	}

	CreateDescriptorPool();
	CreateMemoryBuffer();
	CreateClutBuffer();

	m_swizzleTablePSMCT32 = CreateSwizzleTable<CGsPixelFormats::STORAGEPSMCT32>(m_context->device, m_context->physicalDeviceMemoryProperties, m_context->queue, m_context->commandBufferPool);
	m_swizzleTablePSMCT16 = CreateSwizzleTable<CGsPixelFormats::STORAGEPSMCT16>(m_context->device, m_context->physicalDeviceMemoryProperties, m_context->queue, m_context->commandBufferPool);
	m_swizzleTablePSMCT16S = CreateSwizzleTable<CGsPixelFormats::STORAGEPSMCT16S>(m_context->device, m_context->physicalDeviceMemoryProperties, m_context->queue, m_context->commandBufferPool);
	m_swizzleTablePSMT8 = CreateSwizzleTable<CGsPixelFormats::STORAGEPSMT8>(m_context->device, m_context->physicalDeviceMemoryProperties, m_context->queue, m_context->commandBufferPool);
	m_swizzleTablePSMT4 = CreateSwizzleTable<CGsPixelFormats::STORAGEPSMT4>(m_context->device, m_context->physicalDeviceMemoryProperties, m_context->queue, m_context->commandBufferPool);
	m_swizzleTablePSMZ32 = CreateSwizzleTable<CGsPixelFormats::STORAGEPSMZ32>(m_context->device, m_context->physicalDeviceMemoryProperties, m_context->queue, m_context->commandBufferPool);
	m_swizzleTablePSMZ16 = CreateSwizzleTable<CGsPixelFormats::STORAGEPSMZ16>(m_context->device, m_context->physicalDeviceMemoryProperties, m_context->queue, m_context->commandBufferPool);
	m_swizzleTablePSMZ16S = CreateSwizzleTable<CGsPixelFormats::STORAGEPSMZ16S>(m_context->device, m_context->physicalDeviceMemoryProperties, m_context->queue, m_context->commandBufferPool);

	m_context->swizzleTablePSMCT32View = m_swizzleTablePSMCT32.CreateImageView();
	m_context->swizzleTablePSMCT16View = m_swizzleTablePSMCT16.CreateImageView();
	m_context->swizzleTablePSMCT16SView = m_swizzleTablePSMCT16S.CreateImageView();
	m_context->swizzleTablePSMT8View = m_swizzleTablePSMT8.CreateImageView();
	m_context->swizzleTablePSMT4View = m_swizzleTablePSMT4.CreateImageView();
	m_context->swizzleTablePSMZ32View = m_swizzleTablePSMZ32.CreateImageView();
	m_context->swizzleTablePSMZ16View = m_swizzleTablePSMZ16.CreateImageView();
	m_context->swizzleTablePSMZ16SView = m_swizzleTablePSMZ16S.CreateImageView();

	m_context->annotations.SetImageName(m_swizzleTablePSMCT32, "Swizzle Table PSMCT32");
	m_context->annotations.SetImageName(m_swizzleTablePSMCT16, "Swizzle Table PSMCT16");
	m_context->annotations.SetImageName(m_swizzleTablePSMCT16S, "Swizzle Table PSMCT16S");
	m_context->annotations.SetImageName(m_swizzleTablePSMT8, "Swizzle Table PSMT8");
	m_context->annotations.SetImageName(m_swizzleTablePSMT4, "Swizzle Table PSMT4");
	m_context->annotations.SetImageName(m_swizzleTablePSMZ32, "Swizzle Table PSMZ32");
	m_context->annotations.SetImageName(m_swizzleTablePSMZ16, "Swizzle Table PSMZ16");
	m_context->annotations.SetImageName(m_swizzleTablePSMZ16S, "Swizzle Table PSMZ16S");

	m_context->annotations.SetImageViewName(m_context->swizzleTablePSMCT32View, "Swizzle Table View PSMCT32");
	m_context->annotations.SetImageViewName(m_context->swizzleTablePSMCT16View, "Swizzle Table View PSMCT16");
	m_context->annotations.SetImageViewName(m_context->swizzleTablePSMCT16SView, "Swizzle Table View PSMCT16S");
	m_context->annotations.SetImageViewName(m_context->swizzleTablePSMT8View, "Swizzle Table View PSMT8");
	m_context->annotations.SetImageViewName(m_context->swizzleTablePSMT4View, "Swizzle Table View PSMT4");
	m_context->annotations.SetImageViewName(m_context->swizzleTablePSMZ32View, "Swizzle Table View PSMZ32");
	m_context->annotations.SetImageViewName(m_context->swizzleTablePSMZ16View, "Swizzle Table View PSMZ16");
	m_context->annotations.SetImageViewName(m_context->swizzleTablePSMZ16SView, "Swizzle Table View PSMZ16S");

	CreatePipelineObjects();
}

void CGSH_Vulkan::ReleaseImpl()
{
	ResetImpl();

	//Flush any pending rendering commands
	m_context->device.vkQueueWaitIdle(m_context->queue);

	m_clutLoad.reset();
	m_draw.reset();
	m_present.reset();
	m_textureCache.reset();
	m_transferHost.reset();
	m_transferLocal.reset();
	m_frameCommandBuffer.reset();
	DestroyMemorySyncPipelines();

	m_context->device.vkDestroyImageView(m_context->device, m_context->swizzleTablePSMCT32View, nullptr);
	m_context->device.vkDestroyImageView(m_context->device, m_context->swizzleTablePSMCT16View, nullptr);
	m_context->device.vkDestroyImageView(m_context->device, m_context->swizzleTablePSMCT16SView, nullptr);
	m_context->device.vkDestroyImageView(m_context->device, m_context->swizzleTablePSMT8View, nullptr);
	m_context->device.vkDestroyImageView(m_context->device, m_context->swizzleTablePSMT4View, nullptr);
	m_context->device.vkDestroyImageView(m_context->device, m_context->swizzleTablePSMZ32View, nullptr);
	m_context->device.vkDestroyImageView(m_context->device, m_context->swizzleTablePSMZ16View, nullptr);
	m_context->device.vkDestroyImageView(m_context->device, m_context->swizzleTablePSMZ16SView, nullptr);

	m_swizzleTablePSMCT32.Reset();
	m_swizzleTablePSMCT16.Reset();
	m_swizzleTablePSMCT16S.Reset();
	m_swizzleTablePSMT8.Reset();
	m_swizzleTablePSMT4.Reset();
	m_swizzleTablePSMZ32.Reset();
	m_swizzleTablePSMZ16.Reset();
	m_swizzleTablePSMZ16S.Reset();

	m_context->device.vkDestroyDescriptorPool(m_context->device, m_context->descriptorPool, nullptr);
	m_context->clutBuffer.Reset();
	m_context->memoryBuffer.Reset();
	m_context->memoryBufferCopy.Reset();
	m_context->memoryBufferTransfer.Reset();
	m_context->commandBufferPool.Reset();
	m_context->device.Reset();

	delete[] m_memoryCache;
	m_memoryCache = nullptr;
}

void CGSH_Vulkan::ResetImpl()
{
	m_vtxCount = 0;
	m_primitiveType = PRIM_INVALID;
	m_pendingPrim = false;
	m_pendingPrimValue = 0;
	m_regState.isValid = false;
	ClearClutCache();
	m_lastHwTexLookup.valid = false;
	m_lastFbNotify = LAST_FB_NOTIFY{};
	m_lastDepthNotify = LAST_FB_NOTIFY{};
	if(m_textureCache)
	{
		m_textureCache->ResetCache();
	}
	else
	{
		m_vramPageState.Reset();
	}
	memset(m_memoryCache, 0, RAMSIZE);
	WriteBackMemoryCache();
}

void CGSH_Vulkan::SetPresentationParams(const CGSHandler::PRESENTATION_PARAMS& presentationParams)
{
	CGSHandler::SetPresentationParams(presentationParams);
	if(m_present)
	{
		m_present->ValidateSwapChain(presentationParams);
	}
}

void CGSH_Vulkan::NotifyPreferencesChangedImpl()
{
	CGSHandler::NotifyPreferencesChangedImpl();

	const auto desiredScale = GetDesiredResolutionScale();
	if((desiredScale.num != m_context->resolutionScaleNum) ||
	   (desiredScale.den != m_context->resolutionScaleDen))
	{
		RecreateResolutionResources(desiredScale);
	}

	if(m_present)
	{
		const auto presentMode = static_cast<VULKAN_PRESENT_MODE>(
		    CAppConfig::GetInstance().GetPreferenceInteger(PREF_CGSHANDLER_VULKAN_PRESENT_MODE));
		m_present->SetPresentMode(presentMode);

		const auto postProcessMode = static_cast<POSTPROCESS_MODE>(
		    CAppConfig::GetInstance().GetPreferenceInteger(PREF_CGSHANDLER_POSTPROCESS_MODE));
		m_present->SetPostProcessMode(postProcessMode);

		const bool visualEnhancement =
		    CAppConfig::GetInstance().GetPreferenceBoolean(PREF_CGSHANDLER_VISUAL_ENHANCEMENT);
		m_present->SetVisualEnhancement(visualEnhancement);
	}

	if(m_textureCache)
	{
		const bool hdTextures =
		    CAppConfig::GetInstance().GetPreferenceBoolean(PREF_CGSHANDLER_HD_TEXTURES);
		m_textureCache->SetReplacementsEnabled(hdTextures);
	}
}

void CGSH_Vulkan::MarkNewFrame()
{
	m_lastHwTexLookup.valid = false;
	m_drawCallCount = m_frameCommandBuffer->GetFlushCount();
	m_frameCommandBuffer->ResetFlushCount();
	m_frameCommandBuffer->EndFrame();
	m_frameCommandBuffer->BeginFrame();
	CGSHandler::MarkNewFrame();
}

void CGSH_Vulkan::FlipImpl(const DISPLAY_INFO& dispInfo)
{
	if(m_present)
	{
		auto zbuf = make_convertible<ZBUF>(m_nReg[GS_REG_ZBUF_1]);
		const uint32 zPsm = zbuf.nPsm | 0x30;
		uint32 zBufWidth = 0;
		if(dispInfo.layers[0].enabled && (dispInfo.layers[0].bufWidth != 0))
		{
			zBufWidth = dispInfo.layers[0].bufWidth;
		}
		else
		{
			auto frame = make_convertible<FRAME>(m_nReg[GS_REG_FRAME_1]);
			zBufWidth = frame.GetWidth();
		}
		CPresent::DEPTH_INFO depthInfo = {};
		depthInfo.valid = (zBufWidth != 0) &&
		                  ((zPsm == PSMZ32) || (zPsm == PSMZ24) || (zPsm == PSMZ16) || (zPsm == PSMZ16S));
		depthInfo.bufPtr = zbuf.GetBasePtr();
		depthInfo.bufWidth = zBufWidth;
		depthInfo.psm = zPsm;
		m_present->SetDepthInfo(depthInfo);
		m_present->SetPresentationViewport(GetPresentationViewport());
		m_present->DoPresent(dispInfo);
	}

	PresentBackbuffer();
	for(auto& xferHistoryPair : m_xferHistory)
	{
		xferHistoryPair.second.Advance();
	}
	std::experimental::erase_if(m_xferHistory,
	                            [](const auto& xferTrackerPair) { return xferTrackerPair.second.IsEmpty(); });
	CGSHandler::FlipImpl(dispInfo);
}

std::vector<VkPhysicalDevice> CGSH_Vulkan::GetPhysicalDevices()
{
	auto result = VK_SUCCESS;

	uint32_t physicalDeviceCount = 0;
	result = m_instance.vkEnumeratePhysicalDevices(m_instance, &physicalDeviceCount, nullptr);
	CHECKVULKANERROR(result);

	std::vector<VkPhysicalDevice> physicalDevices(physicalDeviceCount);
	result = m_instance.vkEnumeratePhysicalDevices(m_instance, &physicalDeviceCount, physicalDevices.data());
	CHECKVULKANERROR(result);

	return physicalDevices;
}

uint32 CGSH_Vulkan::GetPhysicalDeviceIndex(const std::vector<VkPhysicalDevice>& physicalDevices) const
{
	auto selectedDevice = CDeviceInfo::GetInstance().GetSelectedDevice();
	for(uint32 i = 0; i < physicalDevices.size(); i++)
	{
		const auto& physicalDevice = physicalDevices[i];
		VkPhysicalDeviceProperties physicalDeviceProperties = {};
		m_instance.vkGetPhysicalDeviceProperties(physicalDevice, &physicalDeviceProperties);
		if(
		    (physicalDeviceProperties.deviceID == selectedDevice.deviceId) &&
		    (physicalDeviceProperties.vendorID == selectedDevice.vendorId))
		{
			return i;
		}
	}
	assert(false);
	return 0;
}

std::vector<uint32_t> CGSH_Vulkan::GetRenderQueueFamilies(VkPhysicalDevice physicalDevice)
{
	auto result = VK_SUCCESS;
	std::vector<uint32_t> renderQueueFamilies;

	uint32_t queueFamilyCount = 0;
	m_instance.vkGetPhysicalDeviceQueueFamilyProperties(physicalDevice, &queueFamilyCount, nullptr);

	CLog::GetInstance().Print(LOG_NAME, "Found %d queue families.\r\n", queueFamilyCount);

	std::vector<VkQueueFamilyProperties> queueFamilyPropertiesArray(queueFamilyCount);
	m_instance.vkGetPhysicalDeviceQueueFamilyProperties(physicalDevice, &queueFamilyCount, queueFamilyPropertiesArray.data());

	for(uint32_t queueFamilyIndex = 0; queueFamilyIndex < queueFamilyCount; queueFamilyIndex++)
	{
		bool graphicsSupported = false;

		CLog::GetInstance().Print(LOG_NAME, "Queue Family Info:\r\n");

		const auto& queueFamilyProperties = queueFamilyPropertiesArray[queueFamilyIndex];
		CLog::GetInstance().Print(LOG_NAME, "Queue Count:    %d\r\n", queueFamilyProperties.queueCount);
		CLog::GetInstance().Print(LOG_NAME, "Operating modes:\r\n");
		if(queueFamilyProperties.queueFlags & VK_QUEUE_GRAPHICS_BIT)
		{
			graphicsSupported = true;
			CLog::GetInstance().Print(LOG_NAME, "  Graphics\r\n");
		}
		if(queueFamilyProperties.queueFlags & VK_QUEUE_COMPUTE_BIT)
		{
			CLog::GetInstance().Print(LOG_NAME, "  Compute\r\n");
		}
		if(queueFamilyProperties.queueFlags & VK_QUEUE_TRANSFER_BIT)
		{
			CLog::GetInstance().Print(LOG_NAME, "  Transfer\r\n");
		}
		if(queueFamilyProperties.queueFlags & VK_QUEUE_SPARSE_BINDING_BIT)
		{
			CLog::GetInstance().Print(LOG_NAME, "  Sparse Binding\r\n");
		}

		VkBool32 surfaceSupported = VK_FALSE;
		if(m_context->surface)
		{
			result = m_instance.vkGetPhysicalDeviceSurfaceSupportKHR(physicalDevice, queueFamilyIndex, m_context->surface, &surfaceSupported);
			CHECKVULKANERROR(result);

			CLog::GetInstance().Print(LOG_NAME, "Supports surface: %d\r\n", surfaceSupported);
		}

		if(graphicsSupported && (!m_context->surface || surfaceSupported))
		{
			renderQueueFamilies.push_back(queueFamilyIndex);
		}
	}

	return renderQueueFamilies;
}

std::vector<VkSurfaceFormatKHR> CGSH_Vulkan::GetDeviceSurfaceFormats(VkPhysicalDevice physicalDevice)
{
	assert(m_context->surface != VK_NULL_HANDLE);

	auto result = VK_SUCCESS;

	uint32_t surfaceFormatCount = 0;
	result = m_instance.vkGetPhysicalDeviceSurfaceFormatsKHR(physicalDevice, m_context->surface, &surfaceFormatCount, nullptr);
	CHECKVULKANERROR(result);

	CLog::GetInstance().Print(LOG_NAME, "Found %d surface formats.\r\n", surfaceFormatCount);

	std::vector<VkSurfaceFormatKHR> surfaceFormats(surfaceFormatCount);
	result = m_instance.vkGetPhysicalDeviceSurfaceFormatsKHR(physicalDevice, m_context->surface, &surfaceFormatCount, surfaceFormats.data());
	CHECKVULKANERROR(result);

	for(const auto& surfaceFormat : surfaceFormats)
	{
		CLog::GetInstance().Print(LOG_NAME, "Surface Format Info:\r\n");

		CLog::GetInstance().Print(LOG_NAME, "Format:      %d\r\n", surfaceFormat.format);
		CLog::GetInstance().Print(LOG_NAME, "Color Space: %d\r\n", surfaceFormat.colorSpace);
	}

	return surfaceFormats;
}

void CGSH_Vulkan::CreateDevice(VkPhysicalDevice physicalDevice)
{
	assert(m_context->device.IsEmpty());

	VkPhysicalDeviceProperties deviceProperties = {};
	m_context->instance->vkGetPhysicalDeviceProperties(physicalDevice, &deviceProperties);

	VkPhysicalDeviceFeatures supportedFeatures = {};
	if(auto getFeatures = reinterpret_cast<PFN_vkGetPhysicalDeviceFeatures>(
	       Framework::Vulkan::CLoader::GetInstance().vkGetInstanceProcAddr(*m_context->instance, "vkGetPhysicalDeviceFeatures")))
	{
		getFeatures(physicalDevice, &supportedFeatures);
	}

	bool supportsLinearBlitRGBA8 = false;
	if(auto getFormatProps = reinterpret_cast<PFN_vkGetPhysicalDeviceFormatProperties>(
	       Framework::Vulkan::CLoader::GetInstance().vkGetInstanceProcAddr(*m_context->instance, "vkGetPhysicalDeviceFormatProperties")))
	{
		VkFormatProperties formatProps = {};
		getFormatProps(physicalDevice, VK_FORMAT_R8G8B8A8_UNORM, &formatProps);
		const VkFormatFeatureFlags requiredFlags =
		    VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT |
		    VK_FORMAT_FEATURE_BLIT_SRC_BIT |
		    VK_FORMAT_FEATURE_BLIT_DST_BIT;
		supportsLinearBlitRGBA8 = (formatProps.optimalTilingFeatures & requiredFlags) == requiredFlags;
	}

	float queuePriorities[] = {1.0f};

	auto deviceQueueCreateInfo = Framework::Vulkan::DeviceQueueCreateInfo();
	deviceQueueCreateInfo.flags = 0;
	deviceQueueCreateInfo.queueFamilyIndex = 0;
	deviceQueueCreateInfo.queueCount = 1;
	deviceQueueCreateInfo.pQueuePriorities = queuePriorities;

	std::vector<const char*> enabledExtensions;
	enabledExtensions.push_back(VK_KHR_SWAPCHAIN_EXTENSION_NAME);
#if GSH_VULKAN_IS_DESKTOP
	enabledExtensions.push_back(VK_EXT_FRAGMENT_SHADER_INTERLOCK_EXTENSION_NAME);
#endif

	std::vector<const char*> enabledLayers;

	Framework::Vulkan::CStructChain createDeviceStructs;

#if GSH_VULKAN_IS_DESKTOP
	{
		auto physicalDeviceFeaturesInvocationInterlock = Framework::Vulkan::PhysicalDeviceFragmentShaderInterlockFeaturesEXT();
		physicalDeviceFeaturesInvocationInterlock.fragmentShaderPixelInterlock = VK_TRUE;
		createDeviceStructs.AddStruct(physicalDeviceFeaturesInvocationInterlock);
	}
#endif

	{
		auto physicalDeviceFeatures2 = Framework::Vulkan::PhysicalDeviceFeatures2KHR();
#ifndef __APPLE__
		//MoltenVK doesn't report this properly (probably due to mobile devices supporting buffer stores and not image stores)
		physicalDeviceFeatures2.features.fragmentStoresAndAtomics = VK_TRUE;
#endif
#if GSH_VULKAN_IS_DESKTOP
		physicalDeviceFeatures2.features.shaderInt16 = VK_TRUE;
		if(supportedFeatures.samplerAnisotropy)
		{
			physicalDeviceFeatures2.features.samplerAnisotropy = VK_TRUE;
		}
		if(deviceProperties.limits.pointSizeRange[1] > 1.0f)
		{
			physicalDeviceFeatures2.features.largePoints = VK_TRUE;
		}
#endif
		createDeviceStructs.AddStruct(physicalDeviceFeatures2);
	}

#if GSH_VULKAN_IS_DESKTOP
	{
		auto physicalDeviceVulkan12Features = Framework::Vulkan::PhysicalDeviceVulkan12Features();
		physicalDeviceVulkan12Features.shaderInt8 = VK_TRUE;
		physicalDeviceVulkan12Features.storageBuffer8BitAccess = VK_TRUE;
		physicalDeviceVulkan12Features.uniformAndStorageBuffer8BitAccess = VK_TRUE;
		createDeviceStructs.AddStruct(physicalDeviceVulkan12Features);
	}

	{
		auto physicalDevice16BitStorageFeatures = Framework::Vulkan::PhysicalDevice16BitStorageFeatures();
		physicalDevice16BitStorageFeatures.storageBuffer16BitAccess = VK_TRUE;
		physicalDevice16BitStorageFeatures.uniformAndStorageBuffer16BitAccess = VK_TRUE;
		createDeviceStructs.AddStruct(physicalDevice16BitStorageFeatures);
	}
#endif

	auto deviceCreateInfo = Framework::Vulkan::DeviceCreateInfo();
	deviceCreateInfo.pNext = createDeviceStructs.GetNext();
	deviceCreateInfo.flags = 0;
	deviceCreateInfo.enabledLayerCount = static_cast<uint32>(enabledLayers.size());
	deviceCreateInfo.ppEnabledLayerNames = enabledLayers.data();
	deviceCreateInfo.enabledExtensionCount = static_cast<uint32>(enabledExtensions.size());
	deviceCreateInfo.ppEnabledExtensionNames = enabledExtensions.data();
	deviceCreateInfo.queueCreateInfoCount = 1;
	deviceCreateInfo.pQueueCreateInfos = &deviceQueueCreateInfo;

	m_context->device = Framework::Vulkan::CDevice(m_instance, physicalDevice, deviceCreateInfo);

	{
		m_context->storageBufferAlignment = deviceProperties.limits.minStorageBufferOffsetAlignment;
		m_context->computeWorkgroupInvocations = deviceProperties.limits.maxComputeWorkGroupInvocations;
		m_context->maxPointSize = deviceProperties.limits.pointSizeRange[1];
		m_context->maxSamplerAnisotropy = supportedFeatures.samplerAnisotropy ? std::min(16.0f, deviceProperties.limits.maxSamplerAnisotropy) : 1.0f;
		m_context->supportsLinearBlitRGBA8 = supportsLinearBlitRGBA8;
#if GSH_VULKAN_IS_DESKTOP
		uint32 maxDim = std::min(deviceProperties.limits.maxImageDimension2D,
		                         std::min(deviceProperties.limits.maxFramebufferWidth, deviceProperties.limits.maxFramebufferHeight));
		uint64 maxDeviceLocalHeap = 0;
		for(uint32 i = 0; i < m_context->physicalDeviceMemoryProperties.memoryHeapCount; i++)
		{
			const auto& heap = m_context->physicalDeviceMemoryProperties.memoryHeaps[i];
			if((heap.flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) != 0)
			{
				maxDeviceLocalHeap = std::max<uint64>(maxDeviceLocalHeap, heap.size);
			}
		}
		uint32 maxScale = 1;
		for(uint32 candidate : {2u, 3u, 4u, 8u})
		{
			const uint64 ssboBytes = static_cast<uint64>(RAMSIZE) * candidate * candidate;
			const uint64 totalBytes = ssboBytes * 3; // memoryBuffer + memoryBufferCopy + R8 drawImage
			if((2048u * candidate <= maxDim) &&
			   (ssboBytes <= deviceProperties.limits.maxStorageBufferRange) &&
			   ((maxDeviceLocalHeap == 0) || (totalBytes <= (maxDeviceLocalHeap * 3) / 4)))
			{
				maxScale = candidate;
			}
		}
		m_context->maxResolutionScale = maxScale;
#else
		m_context->maxResolutionScale = 1;
#endif
	}

	m_context->annotations = decltype(m_context->annotations)(m_context->instance, &m_context->device);
}

void CGSH_Vulkan::CreateDescriptorPool()
{
	std::vector<VkDescriptorPoolSize> poolSizes;

	{
		VkDescriptorPoolSize poolSize = {};
		poolSize.type = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
		poolSize.descriptorCount = 0x800;
		poolSizes.push_back(poolSize);
	}

	{
		VkDescriptorPoolSize poolSize = {};
		poolSize.type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
		poolSize.descriptorCount = 0x800;
		poolSizes.push_back(poolSize);
	}

	{
		VkDescriptorPoolSize poolSize = {};
		poolSize.type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC;
		poolSize.descriptorCount = 0x800;
		poolSizes.push_back(poolSize);
	}

	{
		VkDescriptorPoolSize poolSize = {};
		poolSize.type = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
		poolSize.descriptorCount = 0x800;
		poolSizes.push_back(poolSize);
	}

	{
		VkDescriptorPoolSize poolSize = {};
		poolSize.type = VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT;
		poolSize.descriptorCount = 0x800;
		poolSizes.push_back(poolSize);
	}

	{
		VkDescriptorPoolSize poolSize = {};
		poolSize.type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
		poolSize.descriptorCount = 0x100;
		poolSizes.push_back(poolSize);
	}

	auto descriptorPoolCreateInfo = Framework::Vulkan::DescriptorPoolCreateInfo();
	descriptorPoolCreateInfo.poolSizeCount = static_cast<uint32>(poolSizes.size());
	descriptorPoolCreateInfo.pPoolSizes = poolSizes.data();
	descriptorPoolCreateInfo.maxSets = 0x1000;

	auto result = m_context->device.vkCreateDescriptorPool(m_context->device, &descriptorPoolCreateInfo, nullptr, &m_context->descriptorPool);
	CHECKVULKANERROR(result);
}

GS_RESOLUTION_SCALE CGSH_Vulkan::GetDesiredResolutionScale() const
{
	const int factor = CAppConfig::GetInstance().GetPreferenceInteger(PREF_CGSHANDLER_RESOLUTION_FACTOR);
	auto scale = DecodeResolutionScale(factor);
	if(m_context->maxResolutionScale <= 1)
	{
		return {1, 1};
	}
	if(scale.den > 1)
	{
		// Fractional scales (1.25x, 1.5x) require at least 2x hardware headroom (4 planes)
		return (m_context->maxResolutionScale >= 2) ? scale : GS_RESOLUTION_SCALE{1, 1};
	}
	if(scale.num > m_context->maxResolutionScale)
	{
		scale.num = m_context->maxResolutionScale;
	}
	return scale;
}

void CGSH_Vulkan::CreateMemoryBuffer()
{
	assert(m_context->memoryBuffer.IsEmpty());

	const VkDeviceSize scaledRamSize =
	    static_cast<VkDeviceSize>(RAMSIZE) * m_context->GetPlaneCount();

	m_context->memoryBuffer = Framework::Vulkan::CBuffer(m_context->device,
	                                                     m_context->physicalDeviceMemoryProperties,
	                                                     VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
	                                                     VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT,
	                                                     scaledRamSize);
	m_context->annotations.SetBufferName(m_context->memoryBuffer, "GS Memory");

	if(!m_memoryCache)
	{
		m_memoryCache = new uint8[RAMSIZE];
		memset(m_memoryCache, 0, RAMSIZE);
	}

	m_context->memoryBufferCopy = Framework::Vulkan::CBuffer(m_context->device,
	                                                         m_context->physicalDeviceMemoryProperties,
	                                                         VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
	                                                         VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT,
	                                                         scaledRamSize);
	m_context->annotations.SetBufferName(m_context->memoryBufferCopy, "GS Memory Copy");

	if(m_context->memoryBufferTransfer.IsEmpty())
	{
		m_context->memoryBufferTransfer = Framework::Vulkan::CBuffer(m_context->device,
		                                                             m_context->physicalDeviceMemoryProperties,
		                                                             VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
		                                                             VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
		                                                             RAMSIZE);
		m_context->annotations.SetBufferName(m_context->memoryBufferTransfer, "GS Memory Transfer");
	}

	CreateMemorySyncPipelines();
	UploadMemoryCacheToAllPlanes();

	if(m_textureCache)
	{
		m_textureCache->NotifyMemoryReload();
	}
}

void CGSH_Vulkan::CreateMemorySyncPipelines()
{
	assert(m_memorySyncDescSetLayout == VK_NULL_HANDLE);
	if(m_context->GetPlaneCount() <= 1)
	{
		return;
	}

	auto result = VK_SUCCESS;
	const uint32 planeCount = m_context->GetPlaneCount();
	static constexpr uint32 LOCAL_SIZE = 256;

	{
		VkDescriptorSetLayoutBinding bindings[2] = {};
		bindings[0].binding = 0;
		bindings[0].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
		bindings[0].descriptorCount = 1;
		bindings[0].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
		bindings[1].binding = 1;
		bindings[1].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
		bindings[1].descriptorCount = 1;
		bindings[1].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;

		auto createInfo = Framework::Vulkan::DescriptorSetLayoutCreateInfo();
		createInfo.bindingCount = 2;
		createInfo.pBindings = bindings;
		result = m_context->device.vkCreateDescriptorSetLayout(m_context->device, &createInfo, nullptr, &m_memorySyncDescSetLayout);
		CHECKVULKANERROR(result);
	}

	{
		VkPushConstantRange pushConstant = {};
		pushConstant.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
		pushConstant.offset = 0;
		pushConstant.size = sizeof(uint32) * 4;

		auto layoutCreateInfo = Framework::Vulkan::PipelineLayoutCreateInfo();
		layoutCreateInfo.setLayoutCount = 1;
		layoutCreateInfo.pSetLayouts = &m_memorySyncDescSetLayout;
		layoutCreateInfo.pushConstantRangeCount = 1;
		layoutCreateInfo.pPushConstantRanges = &pushConstant;
		result = m_context->device.vkCreatePipelineLayout(m_context->device, &layoutCreateInfo, nullptr, &m_memorySyncPipelineLayout);
		CHECKVULKANERROR(result);
	}

	{
		auto allocInfo = Framework::Vulkan::DescriptorSetAllocateInfo();
		allocInfo.descriptorPool = m_context->descriptorPool;
		allocInfo.descriptorSetCount = 1;
		allocInfo.pSetLayouts = &m_memorySyncDescSetLayout;
		result = m_context->device.vkAllocateDescriptorSets(m_context->device, &allocInfo, &m_memorySyncDescSet);
		CHECKVULKANERROR(result);

		VkDescriptorBufferInfo memBufInfo = {};
		memBufInfo.buffer = m_context->memoryBuffer;
		memBufInfo.range = VK_WHOLE_SIZE;

		VkDescriptorBufferInfo xferBufInfo = {};
		xferBufInfo.buffer = m_context->memoryBufferTransfer;
		xferBufInfo.range = VK_WHOLE_SIZE;

		VkWriteDescriptorSet writes[2] = {};
		writes[0] = Framework::Vulkan::WriteDescriptorSet();
		writes[0].dstSet = m_memorySyncDescSet;
		writes[0].dstBinding = 0;
		writes[0].descriptorCount = 1;
		writes[0].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
		writes[0].pBufferInfo = &memBufInfo;

		writes[1] = Framework::Vulkan::WriteDescriptorSet();
		writes[1].dstSet = m_memorySyncDescSet;
		writes[1].dstBinding = 1;
		writes[1].descriptorCount = 1;
		writes[1].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
		writes[1].pBufferInfo = &xferBufInfo;

		m_context->device.vkUpdateDescriptorSets(m_context->device, 2, writes, 0, nullptr);
	}

	// Expand 1x transfer buffer -> interleaved scaled memoryBuffer
	{
		using namespace Nuanceur;
		auto b = CShaderBuilder();
		b.SetMetadata(CShaderBuilder::METADATA_LOCALSIZE_X, LOCAL_SIZE);
		{
			auto gid = CInt4Lvalue(b.CreateInputInt(Nuanceur::SEMANTIC_SYSTEM_GIID));
			auto memoryBuffer = CArrayUintValue(b.CreateUniformArrayUint("memoryBuffer", 0));
			auto transferBuffer = CArrayUintValue(b.CreateUniformArrayUint("transferBuffer", 1));
			auto params = CInt4Lvalue(b.CreateUniformInt4("syncParams", Nuanceur::UNIFORM_UNIT_PUSHCONSTANT));
			auto wordOffset = params->x();
			auto wordCount = params->y();
			auto idx = gid->x();
			auto plane = gid->z();
			BeginIf(b, idx >= wordCount);
			{
				Return(b);
			}
			EndIf(b);
			auto srcWord = wordOffset + idx;
			auto val = Load(transferBuffer, srcWord);
			auto dstWord = (srcWord * NewInt(b, static_cast<int32>(planeCount))) + plane;
			Store(memoryBuffer, dstWord, val);
		}
		Framework::CMemStream stream;
		Nuanceur::CSpirvShaderGenerator::Generate(stream, b, Nuanceur::CSpirvShaderGenerator::SHADER_TYPE_COMPUTE);
		stream.Seek(0, Framework::STREAM_SEEK_SET);
		auto shader = Framework::Vulkan::CShaderModule(m_context->device, stream);

		auto createInfo = Framework::Vulkan::ComputePipelineCreateInfo();
		createInfo.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
		createInfo.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
		createInfo.stage.pName = "main";
		createInfo.stage.module = shader;
		createInfo.layout = m_memorySyncPipelineLayout;
		result = m_context->device.vkCreateComputePipelines(m_context->device, VK_NULL_HANDLE, 1, &createInfo, nullptr, &m_expandMemoryPipeline);
		CHECKVULKANERROR(result);
	}

	// Extract Plane 0 from interleaved scaled memoryBuffer -> 1x transfer buffer
	{
		using namespace Nuanceur;
		auto b = CShaderBuilder();
		b.SetMetadata(CShaderBuilder::METADATA_LOCALSIZE_X, LOCAL_SIZE);
		{
			auto gid = CInt4Lvalue(b.CreateInputInt(Nuanceur::SEMANTIC_SYSTEM_GIID));
			auto memoryBuffer = CArrayUintValue(b.CreateUniformArrayUint("memoryBuffer", 0));
			auto transferBuffer = CArrayUintValue(b.CreateUniformArrayUint("transferBuffer", 1));
			auto params = CInt4Lvalue(b.CreateUniformInt4("syncParams", Nuanceur::UNIFORM_UNIT_PUSHCONSTANT));
			auto wordOffset = params->x();
			auto wordCount = params->y();
			auto idx = gid->x();
			BeginIf(b, idx >= wordCount);
			{
				Return(b);
			}
			EndIf(b);
			auto dstWord = wordOffset + idx;
			auto srcWord = dstWord * NewInt(b, static_cast<int32>(planeCount));
			auto val = Load(memoryBuffer, srcWord);
			Store(transferBuffer, dstWord, val);
		}
		Framework::CMemStream stream;
		Nuanceur::CSpirvShaderGenerator::Generate(stream, b, Nuanceur::CSpirvShaderGenerator::SHADER_TYPE_COMPUTE);
		stream.Seek(0, Framework::STREAM_SEEK_SET);
		auto shader = Framework::Vulkan::CShaderModule(m_context->device, stream);

		auto createInfo = Framework::Vulkan::ComputePipelineCreateInfo();
		createInfo.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
		createInfo.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
		createInfo.stage.pName = "main";
		createInfo.stage.module = shader;
		createInfo.layout = m_memorySyncPipelineLayout;
		result = m_context->device.vkCreateComputePipelines(m_context->device, VK_NULL_HANDLE, 1, &createInfo, nullptr, &m_extractMemoryPipeline);
		CHECKVULKANERROR(result);
	}
}

void CGSH_Vulkan::DestroyMemorySyncPipelines()
{
	if(m_expandMemoryPipeline != VK_NULL_HANDLE)
	{
		m_context->device.vkDestroyPipeline(m_context->device, m_expandMemoryPipeline, nullptr);
		m_expandMemoryPipeline = VK_NULL_HANDLE;
	}
	if(m_extractMemoryPipeline != VK_NULL_HANDLE)
	{
		m_context->device.vkDestroyPipeline(m_context->device, m_extractMemoryPipeline, nullptr);
		m_extractMemoryPipeline = VK_NULL_HANDLE;
	}
	if(m_memorySyncPipelineLayout != VK_NULL_HANDLE)
	{
		m_context->device.vkDestroyPipelineLayout(m_context->device, m_memorySyncPipelineLayout, nullptr);
		m_memorySyncPipelineLayout = VK_NULL_HANDLE;
	}
	if(m_memorySyncDescSetLayout != VK_NULL_HANDLE)
	{
		m_context->device.vkDestroyDescriptorSetLayout(m_context->device, m_memorySyncDescSetLayout, nullptr);
		m_memorySyncDescSetLayout = VK_NULL_HANDLE;
	}
	m_memorySyncDescSet = VK_NULL_HANDLE;
}

void CGSH_Vulkan::CreatePipelineObjects()
{
	m_frameCommandBuffer = std::make_shared<CFrameCommandBuffer>(m_context);
	m_clutLoad = std::make_shared<CClutLoad>(m_context, m_frameCommandBuffer);
#if GSH_VULKAN_IS_DESKTOP
	m_draw = std::make_shared<CDrawDesktop>(m_context, m_frameCommandBuffer);
	m_textureCache = std::make_shared<CTextureCache>(m_context, m_frameCommandBuffer, &m_vramPageState);
#elif GSH_VULKAN_IS_MOBILE
	m_draw = std::make_shared<CDrawMobile>(m_context, m_frameCommandBuffer);
#else
#error Unsupported Vulkan flavor
#endif
	if(m_context->surface)
	{
		m_present = std::make_shared<CPresent>(m_context);
	}
	m_transferHost = std::make_shared<CTransferHost>(m_context, m_frameCommandBuffer);
	m_transferLocal = std::make_shared<CTransferLocal>(m_context, m_frameCommandBuffer);

	m_frameCommandBuffer->RegisterWriter(m_draw.get());
	if(m_textureCache)
	{
		m_frameCommandBuffer->RegisterWriter(m_textureCache.get());
	}
	m_frameCommandBuffer->RegisterWriter(m_transferHost.get());
	m_frameCommandBuffer->BeginFrame();
}

void CGSH_Vulkan::UploadMemoryCacheToAllPlanes()
{
	auto result = VK_SUCCESS;

	{
		void* bufferPtr = nullptr;
		result = m_context->device.vkMapMemory(m_context->device, m_context->memoryBufferTransfer.GetMemory(), 0, RAMSIZE, 0, &bufferPtr);
		CHECKVULKANERROR(result);
		memcpy(bufferPtr, m_memoryCache, RAMSIZE);
		m_context->device.vkUnmapMemory(m_context->device, m_context->memoryBufferTransfer.GetMemory());
	}

	auto commandBuffer = m_context->commandBufferPool.AllocateBuffer();
	auto commandBufferBeginInfo = Framework::Vulkan::CommandBufferBeginInfo();
	commandBufferBeginInfo.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
	result = m_context->device.vkBeginCommandBuffer(commandBuffer, &commandBufferBeginInfo);
	CHECKVULKANERROR(result);

	const uint32 planeCount = m_context->GetPlaneCount();
	if(planeCount <= 1)
	{
		VkBufferCopy copy = {};
		copy.srcOffset = 0;
		copy.dstOffset = 0;
		copy.size = RAMSIZE;
		m_context->device.vkCmdCopyBuffer(commandBuffer, m_context->memoryBufferTransfer, m_context->memoryBuffer, 1, &copy);
	}
	else
	{
		const uint32 wordCount = RAMSIZE / 4;
		uint32 params[4] = {0, wordCount, planeCount, 0};
		m_context->device.vkCmdBindDescriptorSets(commandBuffer, VK_PIPELINE_BIND_POINT_COMPUTE, m_memorySyncPipelineLayout, 0, 1, &m_memorySyncDescSet, 0, nullptr);
		m_context->device.vkCmdBindPipeline(commandBuffer, VK_PIPELINE_BIND_POINT_COMPUTE, m_expandMemoryPipeline);
		m_context->device.vkCmdPushConstants(commandBuffer, m_memorySyncPipelineLayout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(params), params);
		m_context->device.vkCmdDispatch(commandBuffer, (wordCount + 255) / 256, 1, planeCount);
	}

	result = m_context->device.vkEndCommandBuffer(commandBuffer);
	CHECKVULKANERROR(result);

	auto submitInfo = Framework::Vulkan::SubmitInfo();
	submitInfo.commandBufferCount = 1;
	submitInfo.pCommandBuffers = &commandBuffer;
	result = m_context->device.vkQueueSubmit(m_context->queue, 1, &submitInfo, VK_NULL_HANDLE);
	CHECKVULKANERROR(result);

	result = m_context->device.vkQueueWaitIdle(m_context->queue);
	CHECKVULKANERROR(result);

	m_context->commandBufferPool.FreeBuffer(commandBuffer);
}

void CGSH_Vulkan::DownloadMemoryCacheFromPlane0()
{
	auto result = VK_SUCCESS;

	auto commandBuffer = m_context->commandBufferPool.AllocateBuffer();
	auto commandBufferBeginInfo = Framework::Vulkan::CommandBufferBeginInfo();
	commandBufferBeginInfo.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
	result = m_context->device.vkBeginCommandBuffer(commandBuffer, &commandBufferBeginInfo);
	CHECKVULKANERROR(result);

	const uint32 planeCount = m_context->GetPlaneCount();
	if(planeCount <= 1)
	{
		VkBufferCopy copy = {};
		copy.srcOffset = 0;
		copy.dstOffset = 0;
		copy.size = RAMSIZE;
		m_context->device.vkCmdCopyBuffer(commandBuffer, m_context->memoryBuffer, m_context->memoryBufferTransfer, 1, &copy);
	}
	else
	{
		const uint32 wordCount = RAMSIZE / 4;
		uint32 params[4] = {0, wordCount, planeCount, 0};
		m_context->device.vkCmdBindDescriptorSets(commandBuffer, VK_PIPELINE_BIND_POINT_COMPUTE, m_memorySyncPipelineLayout, 0, 1, &m_memorySyncDescSet, 0, nullptr);
		m_context->device.vkCmdBindPipeline(commandBuffer, VK_PIPELINE_BIND_POINT_COMPUTE, m_extractMemoryPipeline);
		m_context->device.vkCmdPushConstants(commandBuffer, m_memorySyncPipelineLayout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(params), params);
		m_context->device.vkCmdDispatch(commandBuffer, (wordCount + 255) / 256, 1, 1);

		auto barrier = Framework::Vulkan::MemoryBarrier();
		barrier.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
		barrier.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
		m_context->device.vkCmdPipelineBarrier(commandBuffer, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_HOST_BIT,
		                                       0, 1, &barrier, 0, nullptr, 0, nullptr);
	}

	result = m_context->device.vkEndCommandBuffer(commandBuffer);
	CHECKVULKANERROR(result);

	auto submitInfo = Framework::Vulkan::SubmitInfo();
	submitInfo.commandBufferCount = 1;
	submitInfo.pCommandBuffers = &commandBuffer;
	result = m_context->device.vkQueueSubmit(m_context->queue, 1, &submitInfo, VK_NULL_HANDLE);
	CHECKVULKANERROR(result);

	result = m_context->device.vkQueueWaitIdle(m_context->queue);
	CHECKVULKANERROR(result);

	m_context->commandBufferPool.FreeBuffer(commandBuffer);

	{
		void* bufferPtr = nullptr;
		result = m_context->device.vkMapMemory(m_context->device, m_context->memoryBufferTransfer.GetMemory(), 0, RAMSIZE, 0, &bufferPtr);
		CHECKVULKANERROR(result);
		memcpy(m_memoryCache, bufferPtr, RAMSIZE);
		m_context->device.vkUnmapMemory(m_context->device, m_context->memoryBufferTransfer.GetMemory());
	}
}

void CGSH_Vulkan::RecreateResolutionResources(GS_RESOLUTION_SCALE newScale)
{
	CLog::GetInstance().Print(LOG_NAME, "Changing Vulkan internal resolution scale from %u/%ux to %u/%ux.\r\n",
	                          m_context->resolutionScaleNum, m_context->resolutionScaleDen,
	                          newScale.num, newScale.den);

	SyncMemoryCache();

	if(m_frameCommandBuffer)
	{
		m_frameCommandBuffer->EndFrame();
	}
	m_context->device.vkQueueWaitIdle(m_context->queue);

	m_clutLoad.reset();
	m_draw.reset();
	m_present.reset();
	m_textureCache.reset();
	m_transferHost.reset();
	m_transferLocal.reset();
	m_frameCommandBuffer.reset();
	DestroyMemorySyncPipelines();

	m_context->device.vkDestroyDescriptorPool(m_context->device, m_context->descriptorPool, nullptr);
	m_context->descriptorPool = VK_NULL_HANDLE;
	m_context->memoryBuffer.Reset();
	m_context->memoryBufferCopy.Reset();

	m_context->resolutionScaleNum = newScale.num;
	m_context->resolutionScaleDen = newScale.den;

	CreateDescriptorPool();
	CreateMemoryBuffer();
	CreatePipelineObjects();

	m_regState.isValid = false;
	ClearClutCache();
	m_lastHwTexLookup.valid = false;
	m_lastFbNotify = LAST_FB_NOTIFY{};
	m_lastDepthNotify = LAST_FB_NOTIFY{};
}

void CGSH_Vulkan::CreateClutBuffer()
{
	assert(m_context->clutBuffer.IsEmpty());

	static const uint32 clutBufferSize = CLUTENTRYCOUNT * sizeof(uint32) * CLUT_CACHE_SIZE;
	m_context->clutBuffer = Framework::Vulkan::CBuffer(m_context->device,
	                                                   m_context->physicalDeviceMemoryProperties,
	                                                   VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
	                                                   VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT,
	                                                   clutBufferSize);
	m_context->annotations.SetBufferName(m_context->clutBuffer, "CLUT Buffer");
}

void CGSH_Vulkan::ProcessPrim(uint64 data)
{
	unsigned int newPrimitiveType = static_cast<unsigned int>(data & 0x07);
	if(newPrimitiveType != m_primitiveType)
	{
		m_draw->FlushVertices();
	}
	m_primitiveType = newPrimitiveType;
	switch(m_primitiveType)
	{
	case PRIM_POINT:
		m_vtxCount = 1;
		break;
	case PRIM_LINE:
	case PRIM_LINESTRIP:
		m_vtxCount = 2;
		break;
	case PRIM_TRIANGLE:
	case PRIM_TRIANGLESTRIP:
	case PRIM_TRIANGLEFAN:
		m_vtxCount = 3;
		break;
	case PRIM_SPRITE:
		m_vtxCount = 2;
		break;
	}
}

void CGSH_Vulkan::VertexKick(uint8 registerId, uint64 data)
{
	if(m_pendingPrim)
	{
		m_pendingPrim = false;
		ProcessPrim(m_pendingPrimValue);
	}

	if(m_vtxCount == 0) return;

	bool drawingKick = (registerId == GS_REG_XYZ2) || (registerId == GS_REG_XYZF2);
	bool fog = (registerId == GS_REG_XYZF2) || (registerId == GS_REG_XYZF3);

	if(!m_drawEnabled) drawingKick = false;

	if(fog)
	{
		m_vtxBuffer[m_vtxCount - 1].position = data & 0x00FFFFFFFFFFFFFFULL;
		m_vtxBuffer[m_vtxCount - 1].rgbaq = m_nReg[GS_REG_RGBAQ];
		m_vtxBuffer[m_vtxCount - 1].uv = m_nReg[GS_REG_UV];
		m_vtxBuffer[m_vtxCount - 1].st = m_nReg[GS_REG_ST];
		m_vtxBuffer[m_vtxCount - 1].fog = static_cast<uint8>(data >> 56);
	}
	else
	{
		m_vtxBuffer[m_vtxCount - 1].position = data;
		m_vtxBuffer[m_vtxCount - 1].rgbaq = m_nReg[GS_REG_RGBAQ];
		m_vtxBuffer[m_vtxCount - 1].uv = m_nReg[GS_REG_UV];
		m_vtxBuffer[m_vtxCount - 1].st = m_nReg[GS_REG_ST];
		m_vtxBuffer[m_vtxCount - 1].fog = static_cast<uint8>(m_nReg[GS_REG_FOG] >> 56);
	}

	m_vtxCount--;

	if(m_vtxCount == 0)
	{
		if((m_nReg[GS_REG_PRMODECONT] & 1) != 0)
		{
			m_primitiveMode <<= m_nReg[GS_REG_PRIM];
		}
		else
		{
			m_primitiveMode <<= m_nReg[GS_REG_PRMODE];
		}

		if(drawingKick)
		{
			SetRenderingContext(m_primitiveMode);
		}

		switch(m_primitiveType)
		{
		case PRIM_POINT:
			if(drawingKick) Prim_Point();
			m_vtxCount = 1;
			break;
		case PRIM_LINE:
			if(drawingKick) Prim_Line();
			m_vtxCount = 2;
			break;
		case PRIM_LINESTRIP:
			if(drawingKick) Prim_Line();
			memcpy(&m_vtxBuffer[1], &m_vtxBuffer[0], sizeof(VERTEX));
			m_vtxCount = 1;
			break;
		case PRIM_TRIANGLE:
			if(drawingKick) Prim_Triangle();
			m_vtxCount = 3;
			break;
		case PRIM_TRIANGLESTRIP:
			if(drawingKick) Prim_Triangle();
			memcpy(&m_vtxBuffer[2], &m_vtxBuffer[1], sizeof(VERTEX));
			memcpy(&m_vtxBuffer[1], &m_vtxBuffer[0], sizeof(VERTEX));
			m_vtxCount = 1;
			break;
		case PRIM_TRIANGLEFAN:
			if(drawingKick) Prim_Triangle();
			memcpy(&m_vtxBuffer[1], &m_vtxBuffer[0], sizeof(VERTEX));
			m_vtxCount = 1;
			break;
		case PRIM_SPRITE:
			if(drawingKick) Prim_Sprite();
			m_vtxCount = 2;
			break;
		}
	}
}

static std::pair<uint32, uint32> GetMipLevelInfo(uint32 level, const CGSHandler::MIPTBP1& miptbp1, const CGSHandler::MIPTBP2& miptbp2)
{
	switch(level)
	{
	default:
		assert(false);
		return std::pair<uint32, uint32>(0, 0);
	case 1:
		return std::pair<uint32, uint32>(miptbp1.GetTbp1(), miptbp1.GetTbw1());
	case 2:
		return std::pair<uint32, uint32>(miptbp1.GetTbp2(), miptbp1.GetTbw2());
	case 3:
		return std::pair<uint32, uint32>(miptbp1.GetTbp3(), miptbp1.GetTbw3());
	case 4:
		return std::pair<uint32, uint32>(miptbp2.GetTbp4(), miptbp2.GetTbw4());
	case 5:
		return std::pair<uint32, uint32>(miptbp2.GetTbp5(), miptbp2.GetTbw5());
	case 6:
		return std::pair<uint32, uint32>(miptbp2.GetTbp6(), miptbp2.GetTbw6());
	}
}

void CGSH_Vulkan::SetRenderingContext(uint64 primReg)
{
	auto prim = make_convertible<PRMODE>(primReg);

	unsigned int context = prim.nContext;

	auto offset = make_convertible<XYOFFSET>(m_nReg[GS_REG_XYOFFSET_1 + context]);
	auto frame = make_convertible<FRAME>(m_nReg[GS_REG_FRAME_1 + context]);
	auto zbuf = make_convertible<ZBUF>(m_nReg[GS_REG_ZBUF_1 + context]);
	auto tex0 = make_convertible<TEX0>(m_nReg[GS_REG_TEX0_1 + context]);
	auto tex1 = make_convertible<TEX1>(m_nReg[GS_REG_TEX1_1 + context]);
	auto miptbp1 = make_convertible<MIPTBP1>(m_nReg[GS_REG_MIPTBP1_1 + context]);
	auto miptbp2 = make_convertible<MIPTBP2>(m_nReg[GS_REG_MIPTBP2_1 + context]);
	auto clamp = make_convertible<CLAMP>(m_nReg[GS_REG_CLAMP_1 + context]);
	auto alpha = make_convertible<ALPHA>(m_nReg[GS_REG_ALPHA_1 + context]);
	auto scissor = make_convertible<SCISSOR>(m_nReg[GS_REG_SCISSOR_1 + context]);
	auto test = make_convertible<TEST>(m_nReg[GS_REG_TEST_1 + context]);
	auto texA = make_convertible<TEXA>(m_nReg[GS_REG_TEXA]);
	auto fogCol = make_convertible<FOGCOL>(m_nReg[GS_REG_FOGCOL]);
	auto scanMask = m_nReg[GS_REG_SCANMSK] & 3;
	auto colClamp = m_nReg[GS_REG_COLCLAMP] & 1;
	auto fba = m_nReg[GS_REG_FBA_1 + context] & 1;

	auto pipelineCaps = make_convertible<CDraw::PIPELINE_CAPS>(0);
	if(prim.nTexture)
	{
		pipelineCaps.hasTexture = 1;
		pipelineCaps.textureHasAlpha = tex0.nColorComp;
		pipelineCaps.textureBlackIsTransparent = texA.nAEM;
		pipelineCaps.textureFunction = tex0.nFunction;
		pipelineCaps.texClampU = clamp.nWMS;
		pipelineCaps.texClampV = clamp.nWMT;
		pipelineCaps.textureFormat = tex0.nPsm;
		pipelineCaps.clutFormat = tex0.nCPSM;
	}
	pipelineCaps.hasFog = prim.nFog;
	pipelineCaps.scanMask = scanMask;
	pipelineCaps.hasAlphaBlending = prim.nAlpha && m_alphaBlendingEnabled;
	pipelineCaps.colClamp = colClamp;
	pipelineCaps.fba = fba;
	pipelineCaps.hasDstAlphaTest = test.nDestAlphaEnabled;
	pipelineCaps.dstAlphaTestRef = test.nDestAlphaMode;
	pipelineCaps.writeDepth = (zbuf.nMask == 0) && (test.nDepthEnabled != 0); //Depth test disabled -> no writes to depth buffer
	pipelineCaps.framebufferFormat = frame.nPsm;
	pipelineCaps.depthbufferFormat = zbuf.nPsm | 0x30;

	switch(m_primitiveType)
	{
	default:
		assert(false);
		[[fallthrough]];
	case PRIM_TRIANGLE:
	case PRIM_TRIANGLEFAN:
	case PRIM_TRIANGLESTRIP:
	case PRIM_SPRITE:
		pipelineCaps.primitiveType = CDraw::PIPELINE_PRIMITIVE_TRIANGLE;
		break;
	case PRIM_LINE:
	case PRIM_LINESTRIP:
		pipelineCaps.primitiveType = CDraw::PIPELINE_PRIMITIVE_LINE;
		break;
	case PRIM_POINT:
		pipelineCaps.primitiveType = CDraw::PIPELINE_PRIMITIVE_POINT;
		break;
	}

	uint32 fbWriteMask = ~frame.nMask;

	uint32 texBufPtr = tex0.GetBufPtr();
	uint32 texBufWidth = tex0.GetBufWidth();
	uint32 texMipLevel = 0;

	if(prim.nTexture)
	{
		bool minLinear = false;
		bool magLinear = false;

		switch(tex1.nMinFilter)
		{
		case MIN_FILTER_NEAREST:
		case MIN_FILTER_NEAREST_MIP_NEAREST:
		case MIN_FILTER_NEAREST_MIP_LINEAR:
			minLinear = false;
			break;
		case MIN_FILTER_LINEAR:
		case MIN_FILTER_LINEAR_MIP_NEAREST:
		case MIN_FILTER_LINEAR_MIP_LINEAR:
			minLinear = true;
			break;
		}

		switch(tex1.nMagFilter)
		{
		case MAG_FILTER_NEAREST:
			magLinear = false;
			break;
		case MAG_FILTER_LINEAR:
			magLinear = true;
			break;
		}

		//Ignore min filter if we don't have mipmap levels.
		if(tex1.nMaxMip == 0)
		{
			minLinear = magLinear;
		}
		else
		{
			bool hasMip = (tex1.nMinFilter >= MIN_FILTER_NEAREST_MIP_NEAREST);
			if(hasMip)
			{
				if(tex1.nLODMethod == LOD_CALC_STATIC)
				{
					int k = trunc(tex1.GetK());
					texMipLevel = std::clamp<int>(k, 0, tex1.nMaxMip);
					if(texMipLevel != 0)
					{
						auto mipLevelInfo = GetMipLevelInfo(texMipLevel, miptbp1, miptbp2);
						texBufPtr = mipLevelInfo.first;
						texBufWidth = mipLevelInfo.second;
					}
				}
				else
				{
					pipelineCaps.textureUseDynamicMipLOD = true;
				}
			}
		}

		pipelineCaps.textureUseLinearFiltering = (minLinear && magLinear);
	}

	if(prim.nAlpha)
	{
		pipelineCaps.alphaA = alpha.nA;
		pipelineCaps.alphaB = alpha.nB;
		pipelineCaps.alphaC = alpha.nC;
		pipelineCaps.alphaD = alpha.nD;
	}

	pipelineCaps.depthTestFunction = test.nDepthMethod;
	if(!test.nDepthEnabled || !m_depthTestingEnabled)
	{
		pipelineCaps.depthTestFunction = CGSHandler::DEPTH_TEST_ALWAYS;
	}

	//Disable depth writes if both frame buffer and z buffer share the same address
	//TODO: This could be refined to check if there's actually no frame buffer writes
	//(ie.: fbmsk, alpha testing)
	if(frame.GetBasePtr() == zbuf.GetBasePtr())
	{
		pipelineCaps.writeDepth = false;
	}

	pipelineCaps.alphaTestFunction = test.nAlphaMethod;
	pipelineCaps.alphaTestFailAction = test.nAlphaFail;
	if(!test.nAlphaEnabled || !m_alphaTestingEnabled)
	{
		pipelineCaps.alphaTestFunction = CGSHandler::ALPHA_TEST_ALWAYS;
	}

	//Convert alpha testing to write masking if possible
	if(
	    (pipelineCaps.alphaTestFunction == CGSHandler::ALPHA_TEST_NEVER) &&
	    (pipelineCaps.alphaTestFailAction == CGSHandler::ALPHA_TEST_FAIL_FBONLY))
	{
		pipelineCaps.alphaTestFunction = CGSHandler::ALPHA_TEST_ALWAYS;
		pipelineCaps.writeDepth = 0;
	}

	if(
	    (pipelineCaps.alphaTestFunction == CGSHandler::ALPHA_TEST_NEVER) &&
	    (pipelineCaps.alphaTestFailAction == CGSHandler::ALPHA_TEST_FAIL_RGBONLY))
	{
		pipelineCaps.alphaTestFunction = CGSHandler::ALPHA_TEST_ALWAYS;
		pipelineCaps.writeDepth = 0;
		fbWriteMask &= 0x00FFFFFF;
	}

	switch(frame.nPsm)
	{
	case CGSHandler::PSMCT32:
	case CGSHandler::PSMZ32:
		pipelineCaps.maskColor = (fbWriteMask != 0xFFFFFFFF);
		break;
	case CGSHandler::PSMCT24:
	case CGSHandler::PSMZ24:
		fbWriteMask = fbWriteMask & 0x00FFFFFF;
		pipelineCaps.maskColor = (fbWriteMask != 0x00FFFFFF);
		break;
	case CGSHandler::PSMCT16:
	case CGSHandler::PSMCT16S:
	case CGSHandler::PSMZ16S:
		fbWriteMask = RGBA32ToRGBA16(fbWriteMask) & 0xFFFF;
		pipelineCaps.maskColor = (fbWriteMask != 0xFFFF);
		break;
	default:
		assert(false);
		break;
	}

	//Check if we need to save a copy of RAM because primitive writes to texture area
	bool needsTextureCopy = false;
	uint32 memoryCopyAddress = 0;
	uint32 memoryCopySize = 0;
	if((m_primitiveType == PRIM_SPRITE) && pipelineCaps.hasTexture)
	{
		uint32 texBufPtr = tex0.GetBufPtr();
		uint32 frameBufPtr = frame.GetBasePtr();
		uint32 depthBufPtr = zbuf.GetBasePtr();
		bool isTexUpperBytePsm = CGsPixelFormats::IsPsmUpperByte(tex0.nPsm);
		{
			bool isFrame24Bits = CGsPixelFormats::IsPsm24Bits(frame.nPsm);
			needsTextureCopy |= (texBufPtr == frameBufPtr) && !(isTexUpperBytePsm && isFrame24Bits);
		}
		if(pipelineCaps.writeDepth)
		{
			bool isDepth24Bits = CGsPixelFormats::IsPsm24Bits(zbuf.nPsm);
			needsTextureCopy |= (texBufPtr == depthBufPtr) && !(isTexUpperBytePsm && isDepth24Bits);
		}
		if(needsTextureCopy)
		{
			CGsCachedArea textureArea;
			textureArea.SetArea(tex0.nPsm, tex0.nBufPtr, tex0.GetBufWidth(), tex0.GetHeight());
			memoryCopyAddress = texBufPtr;
			memoryCopySize = textureArea.GetSize();
			if((memoryCopyAddress + memoryCopySize) > RAMSIZE)
			{
				//Some games (Castlevania: Curse of Darkness) have a texture that goes beyond
				//RAMSIZE, make sure we stay inside bounds.
				memoryCopySize = RAMSIZE - memoryCopyAddress;
			}
			m_draw->SetMemoryCopyParams(memoryCopyAddress, memoryCopySize);
		}
	}
	pipelineCaps.textureUseMemoryCopy = needsTextureCopy;

	if(m_textureCache)
	{
		// Invalidate any host-uploaded texture pages overlapped by framebuffer/depthbuffer draws (channel-aware:
		// 24-bit PSMCT24/PSMZ24 writes only affect Low24, leaving PSMT8H/PSMT4HL/PSMT4HH upper-byte textures intact!)
		const uint32 drawHeight = std::min<uint32>(scissor.scay1 + 1, 512u);
		const uint32 fbAddr = frame.GetBasePtr();
		const uint32 fbWidth = frame.GetWidth();
		if(fbWriteMask != 0 && fbWidth != 0 && drawHeight != 0)
		{
			const bool fbIs24 = CGsPixelFormats::IsPsm24Bits(frame.nPsm);
			const bool fbWritesLow24 = ((fbWriteMask & 0x00FFFFFF) != 0);
			const bool fbWritesHigh8 = !fbIs24 && ((fbWriteMask & 0xFF000000) != 0);
			const uint32 fbPsmKey = frame.nPsm | (fbWritesLow24 ? 0x100u : 0u) | (fbWritesHigh8 ? 0x200u : 0u);
			if((m_lastFbNotify.addr != fbAddr) || (m_lastFbNotify.width != fbWidth) ||
			   (m_lastFbNotify.height < drawHeight) || (m_lastFbNotify.psm != fbPsmKey) ||
			   (m_lastFbNotify.hostGen != m_vramPageState.hostTransferGen))
			{
				const auto fbPageSize = CGsPixelFormats::GetPsmPageSize(frame.nPsm);
				const uint32 fbPagesX = (fbWidth + fbPageSize.first - 1) / fbPageSize.first;
				const uint32 fbPagesY = (drawHeight + fbPageSize.second - 1) / fbPageSize.second;
				m_textureCache->NotifyFramebufferWrite(fbAddr, fbPagesX * fbPagesY * CGsPixelFormats::PAGESIZE, fbWritesLow24, fbWritesHigh8);
				m_lastFbNotify = {fbAddr, fbWidth, drawHeight, fbPsmKey, m_vramPageState.hostTransferGen};
			}
		}
		if(pipelineCaps.writeDepth && fbWidth != 0 && drawHeight != 0)
		{
			const uint32 depthAddr = zbuf.GetBasePtr();
			const uint32 depthPsm = zbuf.nPsm | 0x30;
			const bool depthWritesHigh8 = !CGsPixelFormats::IsPsm24Bits(depthPsm);
			if((m_lastDepthNotify.addr != depthAddr) || (m_lastDepthNotify.width != fbWidth) ||
			   (m_lastDepthNotify.height < drawHeight) || (m_lastDepthNotify.psm != depthPsm) ||
			   (m_lastDepthNotify.hostGen != m_vramPageState.hostTransferGen))
			{
				const auto depthPageSize = CGsPixelFormats::GetPsmPageSize(depthPsm);
				const uint32 depthPagesX = (fbWidth + depthPageSize.first - 1) / depthPageSize.first;
				const uint32 depthPagesY = (drawHeight + depthPageSize.second - 1) / depthPageSize.second;
				m_textureCache->NotifyFramebufferWrite(depthAddr, depthPagesX * depthPagesY * CGsPixelFormats::PAGESIZE, true, depthWritesHigh8);
				m_lastDepthNotify = {depthAddr, fbWidth, drawHeight, depthPsm, m_vramPageState.hostTransferGen};
			}
		}
	}

	VkDescriptorSet hwTextureDescSet = VK_NULL_HANDLE;
	uint32 hwRegionClampU = 0;
	uint32 hwRegionClampV = 0;
	bool hwHasMaterial = false;
	if(m_textureCache && prim.nTexture)
	{
		const uint64 curClutKey = m_activeClutValid ? static_cast<uint64>(m_activeClutKey) : 0ULL;
		const bool fastHit =
		    m_lastHwTexLookup.valid &&
		    (m_lastHwTexLookup.tex0 == tex0) &&
		    (m_lastHwTexLookup.tex1 == tex1) &&
		    (m_lastHwTexLookup.clamp == clamp) &&
		    (m_lastHwTexLookup.texA == texA) &&
		    (m_lastHwTexLookup.fbFormat == pipelineCaps.framebufferFormat) &&
		    (m_lastHwTexLookup.depthFormat == pipelineCaps.depthbufferFormat) &&
		    (m_lastHwTexLookup.needsTextureCopy == needsTextureCopy) &&
		    (m_lastHwTexLookup.clutValid == m_activeClutValid) &&
		    (m_lastHwTexLookup.clutKey == curClutKey) &&
		    (m_lastHwTexLookup.clutOffset == m_activeClutBufferOffset) &&
		    (m_lastHwTexLookup.vramWriteGen == m_vramPageState.vramWriteGen);

		if(fastHit)
		{
			hwTextureDescSet = m_lastHwTexLookup.descSet;
			hwRegionClampU = m_lastHwTexLookup.regionClampU;
			hwRegionClampV = m_lastHwTexLookup.regionClampV;
			hwHasMaterial = m_lastHwTexLookup.hasMaterial;
		}
		else
		{
			auto resolveClampAxis = [](uint32 mode, uint32 minVal, uint32 maxVal, uint32 texDim, bool& outSamplerClamp, uint32& outShaderRegionClamp) -> bool {
				switch(mode)
				{
				case CLAMP_MODE_REPEAT:
					outSamplerClamp = false;
					outShaderRegionClamp = 0;
					return true;
				case CLAMP_MODE_CLAMP:
					outSamplerClamp = true;
					outShaderRegionClamp = 0;
					return true;
				case CLAMP_MODE_REGION_CLAMP:
					outSamplerClamp = true;
					if((minVal == 0) && (maxVal >= (texDim - 1)))
					{
						outShaderRegionClamp = 0;
					}
					else if(minVal <= maxVal)
					{
						outShaderRegionClamp = CLAMP_MODE_REGION_CLAMP;
					}
					else
					{
						return false;
					}
					return true;
				case CLAMP_MODE_REGION_REPEAT:
					// Full-texture repeat via REGION_REPEAT: (coord & (texDim - 1)) | 0
					if((minVal == (texDim - 1)) && (maxVal == 0))
					{
						outSamplerClamp = false;
						outShaderRegionClamp = 0;
						return true;
					}
					return false;
				default:
					return false;
				}
			};

			bool samplerClampU = false, samplerClampV = false;
			const bool clampOk =
			    resolveClampAxis(clamp.nWMS, clamp.GetMinU(), clamp.GetMaxU(), tex0.GetWidth(), samplerClampU, hwRegionClampU) &&
			    resolveClampAxis(clamp.nWMT, clamp.GetMinV(), clamp.GetMaxV(), tex0.GetHeight(), samplerClampV, hwRegionClampV);
			const bool isIndexed = CGsPixelFormats::IsPsmIDTEX(tex0.nPsm);
			const bool clutOk = !isIndexed || (m_activeClutValid && (m_activeClutKey.csm == 0));

			if(!needsTextureCopy && !pipelineCaps.textureUseDynamicMipLOD && (texMipLevel == 0) && clampOk && clutOk)
			{
				CTextureCache::TEXTURE_REQUEST req;
				req.texBufAddr = texBufPtr;
				req.texBufWidth = texBufWidth;
				req.texWidth = tex0.GetWidth();
				req.texHeight = tex0.GetHeight();
				req.texPsm = tex0.nPsm;
				req.clutPsm = tex0.nCPSM;
				req.texCsa = tex0.nCSA * 0x10;
				req.texA0 = texA.nTA0;
				req.texA1 = texA.nTA1;
				req.texHasAlpha = (tex0.nColorComp != 0);
				req.texBlackIsTransparent = (texA.nAEM != 0);
				req.isIndexed = isIndexed;
				req.clutKey = isIndexed ? curClutKey : 0ULL;
				req.clutBufPtr = isIndexed ? m_activeClutBufPtr : 0;
				req.clutBufferOffset = isIndexed ? m_activeClutBufferOffset : 0;
				req.linearFilter = (pipelineCaps.textureUseLinearFiltering != 0);
				req.clampU = samplerClampU;
				req.clampV = samplerClampV;
				req.fbFormat = pipelineCaps.framebufferFormat;
				req.depthFormat = pipelineCaps.depthbufferFormat;

				hwTextureDescSet = m_textureCache->GetOrCreateTexture(req, [this]() { m_draw->FlushRenderPass(); }, &hwHasMaterial);
			}

			m_lastHwTexLookup.valid = true;
			m_lastHwTexLookup.tex0 = tex0;
			m_lastHwTexLookup.tex1 = tex1;
			m_lastHwTexLookup.clamp = clamp;
			m_lastHwTexLookup.texA = texA;
			m_lastHwTexLookup.fbFormat = pipelineCaps.framebufferFormat;
			m_lastHwTexLookup.depthFormat = pipelineCaps.depthbufferFormat;
			m_lastHwTexLookup.needsTextureCopy = needsTextureCopy;
			m_lastHwTexLookup.clutValid = m_activeClutValid;
			m_lastHwTexLookup.clutKey = curClutKey;
			m_lastHwTexLookup.clutOffset = m_activeClutBufferOffset;
			m_lastHwTexLookup.vramWriteGen = m_vramPageState.vramWriteGen;
			m_lastHwTexLookup.descSet = hwTextureDescSet;
			m_lastHwTexLookup.regionClampU = hwRegionClampU;
			m_lastHwTexLookup.regionClampV = hwRegionClampV;
			m_lastHwTexLookup.hasMaterial = hwHasMaterial;
		}

		if(hwTextureDescSet != VK_NULL_HANDLE)
		{
			pipelineCaps.textureUseHardwareImage = 1;
			pipelineCaps.textureFormat = hwHasMaterial ? 1 : 0;
			pipelineCaps.clutFormat = 0;
			pipelineCaps.textureBlackIsTransparent = 0;
			pipelineCaps.textureUseLinearFiltering = 0;
			pipelineCaps.texClampU = hwRegionClampU;
			pipelineCaps.texClampV = hwRegionClampV;
			pipelineCaps.textureUseDynamicMipLOD = 0;
			pipelineCaps.textureUseMemoryCopy = 0;
		}
	}

	const bool needsPushTexRegion = (hwRegionClampU != 0) || (hwRegionClampV != 0);
	m_draw->SetPipelineCaps(pipelineCaps);
	m_draw->SetHardwareTexture(hwTextureDescSet);
	m_draw->SetFramebufferParams(frame.GetBasePtr(), frame.GetWidth(), fbWriteMask);
	m_draw->SetDepthbufferParams(zbuf.GetBasePtr(), frame.GetWidth());
	if(!pipelineCaps.textureUseHardwareImage || needsPushTexRegion)
	{
		m_draw->SetTextureParams(texBufPtr, texBufWidth, tex0.GetWidth(), tex0.GetHeight(), texMipLevel, tex0.nCSA * 0x10);
	}
	if(
	    pipelineCaps.textureUseDynamicMipLOD &&
	    (!m_regState.isValid ||
	     (m_regState.tex1 != tex1) ||
	     (m_regState.miptbp1 != miptbp1) ||
	     (m_regState.miptbp2 != miptbp2)))
	{
		CDraw::MipBufs mipBufs;
		for(int i = 1; i <= tex1.nMaxMip; i++)
		{
			mipBufs[i - 1] = GetMipLevelInfo(i, miptbp1, miptbp2);
		}
		for(int i = tex1.nMaxMip + 1; i <= 6; i++)
		{
			mipBufs[i - 1] = std::pair<uint32, uint32>(0, 0);
		}
		m_draw->SetMipParams(mipBufs, tex1.nMaxMip, tex1.GetK(), tex1.nLODL);
	}
	if(!pipelineCaps.textureUseHardwareImage)
	{
		m_draw->SetTextureAlphaParams(texA.nTA0, texA.nTA1);
	}
	if(!pipelineCaps.textureUseHardwareImage || needsPushTexRegion)
	{
		m_draw->SetTextureClampParams(
		    clamp.GetMinU(), clamp.GetMinV(),
		    clamp.GetMaxU(), clamp.GetMaxV());
	}
	m_draw->SetFogParams(
	    static_cast<float>(fogCol.nFCR) / 255.f,
	    static_cast<float>(fogCol.nFCG) / 255.f,
	    static_cast<float>(fogCol.nFCB) / 255.f);
	m_draw->SetAlphaBlendingParams(alpha.nFix);
	m_draw->SetAlphaTestParams(test.nAlphaRef);
	m_draw->SetScissor(scissor.scax0, scissor.scay0,
	                   scissor.scax1 - scissor.scax0 + 1,
	                   scissor.scay1 - scissor.scay0 + 1);

	m_fbBasePtr = frame.GetBasePtr();

	m_primOfsX = offset.GetX();
	m_primOfsY = offset.GetY();

	m_texWidth = tex0.GetWidth();
	m_texHeight = tex0.GetHeight();

	m_regState.isValid = true;
	m_regState.tex1 = tex1;
	m_regState.miptbp1 = miptbp1;
	m_regState.miptbp2 = miptbp2;
}

void CGSH_Vulkan::Prim_Point()
{
	auto xyz = make_convertible<XYZ>(m_vtxBuffer[0].position);
	auto rgbaq = make_convertible<RGBAQ>(m_vtxBuffer[0].rgbaq);

	float x = xyz.GetX();
	float y = xyz.GetY();
	uint32 z = xyz.nZ;

	x -= m_primOfsX;
	y -= m_primOfsY;

	auto color = MakeColor(
	    rgbaq.nR, rgbaq.nG,
	    rgbaq.nB, rgbaq.nA);

	// clang-format off
	CDraw::PRIM_VERTEX vertex =
	{
		//x, y, z, color, s, t, q, f
		  x, y, z, color, 0, 0, 1, 0,
	};
	// clang-format on

	m_draw->AddVertices(&vertex, &vertex + 1);
}

void CGSH_Vulkan::Prim_Line()
{
	XYZ pos[2];
	pos[0] <<= m_vtxBuffer[1].position;
	pos[1] <<= m_vtxBuffer[0].position;

	float x1 = pos[0].GetX(), x2 = pos[1].GetX();
	float y1 = pos[0].GetY(), y2 = pos[1].GetY();
	uint32 z1 = pos[0].nZ, z2 = pos[1].nZ;

	RGBAQ rgbaq[2];
	rgbaq[0] <<= m_vtxBuffer[1].rgbaq;
	rgbaq[1] <<= m_vtxBuffer[0].rgbaq;

	x1 -= m_primOfsX;
	x2 -= m_primOfsX;

	y1 -= m_primOfsY;
	y2 -= m_primOfsY;

	float s[2] = {0, 0};
	float t[2] = {0, 0};
	float q[2] = {1, 1};

	if(m_primitiveMode.nTexture)
	{
		if(m_primitiveMode.nUseUV)
		{
			UV uv[3];
			uv[0] <<= m_vtxBuffer[1].uv;
			uv[1] <<= m_vtxBuffer[0].uv;

			s[0] = uv[0].GetU() / static_cast<float>(m_texWidth);
			s[1] = uv[1].GetU() / static_cast<float>(m_texWidth);

			t[0] = uv[0].GetV() / static_cast<float>(m_texHeight);
			t[1] = uv[1].GetV() / static_cast<float>(m_texHeight);

			m_lastLineU = s[0];
			m_lastLineV = t[0];
		}
		else
		{
			ST st[2];
			st[0] <<= m_vtxBuffer[1].st;
			st[1] <<= m_vtxBuffer[0].st;

			s[0] = st[0].nS;
			s[1] = st[1].nS;
			t[0] = st[0].nT;
			t[1] = st[1].nT;

			q[0] = rgbaq[0].nQ;
			q[1] = rgbaq[1].nQ;
		}
	}

	auto color1 = MakeColor(
	    rgbaq[0].nR, rgbaq[0].nG,
	    rgbaq[0].nB, rgbaq[0].nA);

	auto color2 = MakeColor(
	    rgbaq[1].nR, rgbaq[1].nG,
	    rgbaq[1].nB, rgbaq[1].nA);

	// clang-format off
	CDraw::PRIM_VERTEX vertices[] =
	{
		{	x1, y1, z1, color1, s[0], t[0], q[0], 0 },
		{	x2, y2, z2, color2, s[1], t[1], q[1], 0 },
	};
	// clang-format on

	m_draw->AddVertices(std::begin(vertices), std::end(vertices));
}

void CGSH_Vulkan::Prim_Triangle()
{
	XYZ pos[3];
	pos[0] <<= m_vtxBuffer[2].position;
	pos[1] <<= m_vtxBuffer[1].position;
	pos[2] <<= m_vtxBuffer[0].position;

	float x1 = pos[0].GetX(), x2 = pos[1].GetX(), x3 = pos[2].GetX();
	float y1 = pos[0].GetY(), y2 = pos[1].GetY(), y3 = pos[2].GetY();
	uint32 z1 = pos[0].nZ, z2 = pos[1].nZ, z3 = pos[2].nZ;

	RGBAQ rgbaq[3];
	rgbaq[0] <<= m_vtxBuffer[2].rgbaq;
	rgbaq[1] <<= m_vtxBuffer[1].rgbaq;
	rgbaq[2] <<= m_vtxBuffer[0].rgbaq;

	x1 -= m_primOfsX;
	x2 -= m_primOfsX;
	x3 -= m_primOfsX;

	y1 -= m_primOfsY;
	y2 -= m_primOfsY;
	y3 -= m_primOfsY;

	float s[3] = {0, 0, 0};
	float t[3] = {0, 0, 0};
	float q[3] = {1, 1, 1};

	float f[3] = {0, 0, 0};

	if(m_primitiveMode.nFog)
	{
		f[0] = static_cast<float>(0xFF - m_vtxBuffer[2].fog) / 255.0f;
		f[1] = static_cast<float>(0xFF - m_vtxBuffer[1].fog) / 255.0f;
		f[2] = static_cast<float>(0xFF - m_vtxBuffer[0].fog) / 255.0f;
	}

	if(m_primitiveMode.nTexture)
	{
		if(m_primitiveMode.nUseUV)
		{
			UV uv[3];
			uv[0] <<= m_vtxBuffer[2].uv;
			uv[1] <<= m_vtxBuffer[1].uv;
			uv[2] <<= m_vtxBuffer[0].uv;

			s[0] = uv[0].GetU() / static_cast<float>(m_texWidth);
			s[1] = uv[1].GetU() / static_cast<float>(m_texWidth);
			s[2] = uv[2].GetU() / static_cast<float>(m_texWidth);

			t[0] = uv[0].GetV() / static_cast<float>(m_texHeight);
			t[1] = uv[1].GetV() / static_cast<float>(m_texHeight);
			t[2] = uv[2].GetV() / static_cast<float>(m_texHeight);
		}
		else
		{
			ST st[3];
			st[0] <<= m_vtxBuffer[2].st;
			st[1] <<= m_vtxBuffer[1].st;
			st[2] <<= m_vtxBuffer[0].st;

			s[0] = st[0].nS;
			s[1] = st[1].nS;
			s[2] = st[2].nS;
			t[0] = st[0].nT;
			t[1] = st[1].nT;
			t[2] = st[2].nT;

			q[0] = rgbaq[0].nQ;
			q[1] = rgbaq[1].nQ;
			q[2] = rgbaq[2].nQ;
		}
	}

	auto color1 = MakeColor(
	    rgbaq[0].nR, rgbaq[0].nG,
	    rgbaq[0].nB, rgbaq[0].nA);

	auto color2 = MakeColor(
	    rgbaq[1].nR, rgbaq[1].nG,
	    rgbaq[1].nB, rgbaq[1].nA);

	auto color3 = MakeColor(
	    rgbaq[2].nR, rgbaq[2].nG,
	    rgbaq[2].nB, rgbaq[2].nA);

	if(m_primitiveMode.nShading == 0)
	{
		//Flat shaded triangles use the last color set
		color1 = color2 = color3;
	}

	// clang-format off
	CDraw::PRIM_VERTEX vertices[] =
	{
		{	x1, y1, z1, color1, s[0], t[0], q[0], f[0]},
		{	x2, y2, z2, color2, s[1], t[1], q[1], f[1]},
		{	x3, y3, z3, color3, s[2], t[2], q[2], f[2]},
	};
	// clang-format on

	m_draw->AddVertices(std::begin(vertices), std::end(vertices));
}

void CGSH_Vulkan::Prim_Sprite()
{
	XYZ pos[2];
	pos[0] <<= m_vtxBuffer[1].position;
	pos[1] <<= m_vtxBuffer[0].position;

	float x1 = pos[0].GetX(), y1 = pos[0].GetY();
	float x2 = pos[1].GetX(), y2 = pos[1].GetY();
	uint32 z = pos[1].nZ;

	RGBAQ rgbaq[2];
	rgbaq[0] <<= m_vtxBuffer[1].rgbaq;
	rgbaq[1] <<= m_vtxBuffer[0].rgbaq;

	x1 -= m_primOfsX;
	x2 -= m_primOfsX;

	y1 -= m_primOfsY;
	y2 -= m_primOfsY;

	float s[2] = {0, 0};
	float t[2] = {0, 0};

	float f = 0;

	if(m_primitiveMode.nFog)
	{
		f = static_cast<float>(0xFF - m_vtxBuffer[0].fog) / 255.0f;
	}

	if(m_primitiveMode.nTexture)
	{
		if(m_primitiveMode.nUseUV)
		{
			UV uv[2];
			uv[0] <<= m_vtxBuffer[1].uv;
			uv[1] <<= m_vtxBuffer[0].uv;

			s[0] = uv[0].GetU() / static_cast<float>(m_texWidth);
			s[1] = uv[1].GetU() / static_cast<float>(m_texWidth);

			t[0] = uv[0].GetV() / static_cast<float>(m_texHeight);
			t[1] = uv[1].GetV() / static_cast<float>(m_texHeight);
		}
		else
		{
			ST st[2];

			st[0] <<= m_vtxBuffer[1].st;
			st[1] <<= m_vtxBuffer[0].st;

			float q1 = rgbaq[1].nQ;
			float q2 = rgbaq[0].nQ;
			if(q1 == 0) q1 = 1;
			if(q2 == 0) q2 = 1;

			s[0] = st[0].nS / q1;
			s[1] = st[1].nS / q2;

			t[0] = st[0].nT / q1;
			t[1] = st[1].nT / q2;
		}
	}

	auto color = MakeColor(
	    rgbaq[1].nR, rgbaq[1].nG,
	    rgbaq[1].nB, rgbaq[1].nA);

	// clang-format off
	CDraw::PRIM_VERTEX vertices[] =
	{
		{x1, y1, z, color, s[0], t[0], 1, f},
		{x2, y1, z, color, s[1], t[0], 1, f},
		{x1, y2, z, color, s[0], t[1], 1, f},

		{x1, y2, z, color, s[0], t[1], 1, f},
		{x2, y1, z, color, s[1], t[0], 1, f},
		{x2, y2, z, color, s[1], t[1], 1, f},
	};
	// clang-format on

	{
		const auto topLeftCorner = vertices;
		const auto bottomRightCorner = vertices + 5;
		CGsSpriteRect rect(topLeftCorner->x, topLeftCorner->y, bottomRightCorner->x, bottomRightCorner->y);
		CheckSpriteCachedClutInvalidation(rect);
	}

	m_draw->AddVertices(std::begin(vertices), std::end(vertices));
}

void CGSH_Vulkan::ClearClutCache()
{
	memset(&m_clutStates, 0, sizeof(m_clutStates));
	m_lastClutFillCacheIndex = -1;
	m_lastClutFillPointer = -1;
	m_activeClutValid = false;
	m_activeClutKey <<= 0;
	m_activeClutBufPtr = 0;
	m_activeClutBufferOffset = 0;
	m_lastHwTexLookup.valid = false;
}

int32 CGSH_Vulkan::FindCachedClut(const CLUTKEY& key) const
{
	for(uint32 i = 0; i < CLUT_CACHE_SIZE; i++)
	{
		if(m_clutStates[i] == key)
		{
			return i;
		}
	}
	return -1;
}

void CGSH_Vulkan::CheckSpriteCachedClutInvalidation(const CGsSpriteRect& rect)
{
	//This is specific to Gran Turismo 4, but could be expanded to work with other games
	//GT4 writes to an area in GS RAM then uses this as a CLUT in one of its post-processing effects.
	//We flush the whole CLUT cache if we find a sprite draw that writes to any previous location of cached cluts
	if((rect.left == 0) && (rect.top == 0) && (rect.GetWidth() == 8) && (rect.GetHeight() == 16))
	{
		bool foundClut = false;
		for(uint32 i = 0; i < CLUT_CACHE_SIZE; i++)
		{
			uint32 cbpBasePtr = m_clutStates[i].cbp * 0x100;
			if(cbpBasePtr == m_fbBasePtr)
			{
				foundClut = true;
				break;
			}
		}
		if(foundClut)
		{
			memset(&m_clutStates, 0, sizeof(m_clutStates));
			m_draw->FlushVertices();
		}
	}
}

CGSH_Vulkan::CLUTKEY CGSH_Vulkan::MakeCachedClutKey(const TEX0& tex0, const TEXCLUT& texClut)
{
	auto clutKey = make_convertible<CLUTKEY>(0);
	clutKey.idx4 = CGsPixelFormats::IsPsmIDTEX4(tex0.nPsm);
	clutKey.cbp = tex0.nCBP;
	clutKey.cpsm = tex0.nCPSM;
	clutKey.csm = tex0.nCSM;
	clutKey.csa = tex0.nCSA;
	clutKey.cbw = texClut.nCBW;
	clutKey.cou = texClut.nCOU;
	clutKey.cov = texClut.nCOV;
	return clutKey;
}

/////////////////////////////////////////////////////////////
// Other Functions
/////////////////////////////////////////////////////////////

void CGSH_Vulkan::WriteRegisterImpl(uint8 registerId, uint64 data)
{
	//Some games such as Silent Hill 2 don't finish their transfers
	//completely: make sure we push the data to the GS's RAM nevertheless.
	if(!m_xferBuffer.empty() && (registerId != GS_REG_HWREG))
	{
		ProcessHostToLocalTransfer();
	}

	CGSHandler::WriteRegisterImpl(registerId, data);

	switch(registerId)
	{
	case GS_REG_PRIM:
		//Check if previous primitive set was a line
		if(m_primitiveType == PRIM_LINE)
		{
			//Virtua Fighter 2, Sega Rally 95 (and others):
			//Draws lines and uses result as CLUT for next draw calls.

			//Optimization: We check if the last drawn line UV matches what might currently be in the CLUT
			//If it's different, we force reset all saved CLUTs, otherwise, we assume we can keep
			//what we had previously. This helps reducing the number of compute dispatch needed to update the CLUT

			//Optimization lead: The game draws lines to update the CLUT area very often, but a lot of times
			//the result doesn't seem to be used. We could probably save a lot by not drawing these lines.

			if(
			    (m_clutLineU != m_lastLineU) ||
			    (m_clutLineV != m_lastLineV))
			{
				ClearClutCache();
			}
			m_clutLineU = m_lastLineU;
			m_clutLineV = m_lastLineV;
		}
		m_pendingPrim = true;
		m_pendingPrimValue = data;
		break;

	case GS_REG_XYZ2:
	case GS_REG_XYZ3:
	case GS_REG_XYZF2:
	case GS_REG_XYZF3:
		VertexKick(registerId, data);
		break;
	}
}

void CGSH_Vulkan::ProcessHostToLocalTransfer()
{
	//Flush previous cached info
	ClearClutCache();
	m_draw->FlushRenderPass();

	auto bltBuf = make_convertible<BITBLTBUF>(m_nReg[GS_REG_BITBLTBUF]);
	auto trxReg = make_convertible<TRXREG>(m_nReg[GS_REG_TRXREG]);
	auto trxPos = make_convertible<TRXPOS>(m_nReg[GS_REG_TRXPOS]);

	m_transferHost->Params.bufAddress = bltBuf.GetDstPtr();
	m_transferHost->Params.bufWidth = bltBuf.GetDstWidth();
	m_transferHost->Params.rrw = trxReg.nRRW;
	m_transferHost->Params.dsax = trxPos.nDSAX;
	m_transferHost->Params.dsay = trxPos.nDSAY;

	auto pipelineCaps = make_convertible<CTransferHost::PIPELINE_CAPS>(0);
	pipelineCaps.dstFormat = bltBuf.nDstPsm;

	m_transferHost->SetPipelineCaps(pipelineCaps);
	m_transferHost->DoTransfer(m_xferBuffer);

	if(m_textureCache && (trxReg.nRRW != 0) && (trxReg.nRRH != 0))
	{
		auto [dstAddr, dstSize] = GsTransfer::GetDstRange(bltBuf, trxReg, trxPos);
		m_textureCache->NotifyHostTransfer(dstAddr, dstSize, bltBuf.nDstPsm, bltBuf.GetDstWidth(),
		                                   trxPos.nDSAX, trxPos.nDSAY, trxReg.nRRW, trxReg.nRRH,
		                                   m_xferBuffer.data(), m_xferBuffer.size());
	}

	m_xferBuffer.clear();
}

void CGSH_Vulkan::ProcessLocalToHostTransfer()
{
	bool readsEnabled = CAppConfig::GetInstance().GetPreferenceBoolean(PREF_CGSHANDLER_GS_RAM_READS_ENABLED);
	if(readsEnabled)
	{
		m_draw->FlushRenderPass();

		auto bltBuf = make_convertible<BITBLTBUF>(m_nReg[GS_REG_BITBLTBUF]);
		auto trxReg = make_convertible<TRXREG>(m_nReg[GS_REG_TRXREG]);
		auto trxPos = make_convertible<TRXPOS>(m_nReg[GS_REG_TRXPOS]);

		m_xferHistory.insert(std::make_pair(bltBuf, LOCAL_TO_HOST_XFER_HISTORY{}));
		auto transfer = m_xferHistory.find(bltBuf);
		transfer->second.MarkUsed();

		auto [copyBase, copySize] = GsTransfer::GetSrcRange(bltBuf, trxReg, trxPos);

		//Some games do that, example: Star Ocean 3
		assert((copyBase + copySize) <= RAMSIZE);
		if(copyBase >= RAMSIZE)
		{
			//Huh, something really wierd happened
			return;
		}
		if((copyBase + copySize) > RAMSIZE)
		{
			copySize = RAMSIZE - copyBase;
		}

		auto& srcBuffer = m_context->memoryBuffer;
		auto& dstBuffer = m_context->memoryBufferTransfer;

		auto commandBuffer = m_frameCommandBuffer->GetCommandBuffer();

		const uint32 planeCount = m_context->GetPlaneCount();
		if(planeCount <= 1)
		{
			{
				auto memoryBarrier = Framework::Vulkan::MemoryBarrier();
				memoryBarrier.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
				memoryBarrier.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;

				m_context->device.vkCmdPipelineBarrier(commandBuffer, VK_PIPELINE_STAGE_ALL_GRAPHICS_BIT, VK_PIPELINE_STAGE_ALL_GRAPHICS_BIT,
				                                       0, 1, &memoryBarrier, 0, nullptr, 0, nullptr);
			}

			{
				VkBufferCopy bufferCopy = {};
				bufferCopy.size = copySize;
				bufferCopy.dstOffset = copyBase;
				bufferCopy.srcOffset = copyBase;
				m_context->device.vkCmdCopyBuffer(commandBuffer, srcBuffer, dstBuffer, 1, &bufferCopy);
			}
		}
		else
		{
			{
				auto memoryBarrier = Framework::Vulkan::MemoryBarrier();
				memoryBarrier.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
				memoryBarrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;

				m_context->device.vkCmdPipelineBarrier(commandBuffer,
				                                       VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
				                                       VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
				                                       0, 1, &memoryBarrier, 0, nullptr, 0, nullptr);
			}

			const uint32 wordOffset = copyBase / 4;
			const uint32 wordEnd = std::min<uint32>(RAMSIZE / 4, (copyBase + copySize + 3) / 4);
			const uint32 wordCount = (wordEnd > wordOffset) ? (wordEnd - wordOffset) : 0;
			if(wordCount > 0)
			{
				uint32 params[4] = {wordOffset, wordCount, planeCount, 0};
				m_context->device.vkCmdBindDescriptorSets(commandBuffer, VK_PIPELINE_BIND_POINT_COMPUTE, m_memorySyncPipelineLayout, 0, 1, &m_memorySyncDescSet, 0, nullptr);
				m_context->device.vkCmdBindPipeline(commandBuffer, VK_PIPELINE_BIND_POINT_COMPUTE, m_extractMemoryPipeline);
				m_context->device.vkCmdPushConstants(commandBuffer, m_memorySyncPipelineLayout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(params), params);
				m_context->device.vkCmdDispatch(commandBuffer, (wordCount + 255) / 256, 1, 1);

				auto hostBarrier = Framework::Vulkan::MemoryBarrier();
				hostBarrier.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
				hostBarrier.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
				m_context->device.vkCmdPipelineBarrier(commandBuffer, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_HOST_BIT,
				                                       0, 1, &hostBarrier, 0, nullptr, 0, nullptr);
			}
		}

		if(!transfer->second.IsRecurring())
		{
			m_frameCommandBuffer->Flush();
			m_context->device.vkQueueWaitIdle(m_context->queue);
		}

		void* bufferPtr = nullptr;
		auto result = m_context->device.vkMapMemory(m_context->device, dstBuffer.GetMemory(), copyBase, copySize, 0, &bufferPtr);
		CHECKVULKANERROR(result);

		memcpy(m_memoryCache + copyBase, bufferPtr, copySize);

		m_context->device.vkUnmapMemory(m_context->device, dstBuffer.GetMemory());
	}
}

void CGSH_Vulkan::ProcessLocalToLocalTransfer()
{
	//Flush previous cached info
	ClearClutCache();
	m_draw->FlushRenderPass();

	auto bltBuf = make_convertible<BITBLTBUF>(m_nReg[GS_REG_BITBLTBUF]);
	auto trxReg = make_convertible<TRXREG>(m_nReg[GS_REG_TRXREG]);
	auto trxPos = make_convertible<TRXPOS>(m_nReg[GS_REG_TRXPOS]);

	assert(trxPos.nDIR == 0);

	m_transferLocal->Params.srcBufAddress = bltBuf.GetSrcPtr();
	m_transferLocal->Params.srcBufWidth = bltBuf.GetSrcWidth();
	m_transferLocal->Params.dstBufAddress = bltBuf.GetDstPtr();
	m_transferLocal->Params.dstBufWidth = bltBuf.GetDstWidth();
	m_transferLocal->Params.ssax = trxPos.nSSAX;
	m_transferLocal->Params.ssay = trxPos.nSSAY;
	m_transferLocal->Params.dsax = trxPos.nDSAX;
	m_transferLocal->Params.dsay = trxPos.nDSAY;
	m_transferLocal->Params.rrw = trxReg.nRRW;
	m_transferLocal->Params.rrh = trxReg.nRRH;

	auto pipelineCaps = make_convertible<CTransferLocal::PIPELINE_CAPS>(0);
	pipelineCaps.srcFormat = bltBuf.nSrcPsm;
	pipelineCaps.dstFormat = bltBuf.nDstPsm;

	if(bltBuf.GetSrcPtr() == bltBuf.GetDstPtr())
	{
		//If src and dst pointers are the same, we need to copy the memory area in our memoryBufferCopy.
		//This is needed for Tairyou Jigoku for a scrolling effect in the sewer level.
		//TODO: Handle overlapping regions (even if memory addresses don't match)

		auto [transferAddress, transferSize] = GsTransfer::GetSrcRange(bltBuf, trxReg, trxPos);

		//Since GetSrcRange returns values in page granularity, it's possible that we obtain an
		//[address, size] pair that goes beyond RAM's range. Happens in FF12's intro level.
		if((transferAddress + transferSize) > RAMSIZE)
		{
			transferSize = RAMSIZE - transferAddress;
		}

		auto commandBuffer = m_frameCommandBuffer->GetCommandBuffer();

		const VkDeviceSize planeCount = m_context->GetPlaneCount();
		VkBufferCopy bufferCopy = {};
		bufferCopy.srcOffset = static_cast<VkDeviceSize>(transferAddress) * planeCount;
		bufferCopy.dstOffset = static_cast<VkDeviceSize>(transferAddress) * planeCount;
		bufferCopy.size = static_cast<VkDeviceSize>(transferSize) * planeCount;

		m_context->device.vkCmdCopyBuffer(commandBuffer, m_context->memoryBuffer, m_context->memoryBufferCopy, 1, &bufferCopy);

		pipelineCaps.srcUseMemoryCopy = true;
	}

	m_transferLocal->SetPipelineCaps(pipelineCaps);
	m_transferLocal->DoTransfer();

	if(m_textureCache && (trxReg.nRRW != 0) && (trxReg.nRRH != 0))
	{
		auto [dstAddr, dstSize] = GsTransfer::GetDstRange(bltBuf, trxReg, trxPos);
		m_textureCache->NotifyLocalTransfer(dstAddr, dstSize, bltBuf.nDstPsm);
	}
}

void CGSH_Vulkan::ProcessClutTransfer(uint32 csa, uint32)
{
}

void CGSH_Vulkan::BeginTransferWrite()
{
	assert(m_xferBuffer.empty());
	m_xferBuffer.clear();
}

void CGSH_Vulkan::TransferWrite(const uint8* imageData, uint32 length)
{
	m_xferBuffer.insert(m_xferBuffer.end(), imageData, imageData + length);
}

void CGSH_Vulkan::WriteBackMemoryCache()
{
	if(m_frameCommandBuffer)
	{
		m_frameCommandBuffer->Flush();
	}
	m_context->device.vkQueueWaitIdle(m_context->queue);

	UploadMemoryCacheToAllPlanes();

	if(m_textureCache)
	{
		m_textureCache->NotifyMemoryReload();
	}
}

void CGSH_Vulkan::SyncMemoryCache()
{
	if(m_frameCommandBuffer)
	{
		m_frameCommandBuffer->Flush();
	}
	m_context->device.vkQueueWaitIdle(m_context->queue);

	DownloadMemoryCacheFromPlane0();
}

void CGSH_Vulkan::SyncCLUT(const TEX0& tex0)
{
	if(!CGsPixelFormats::IsPsmIDTEX(tex0.nPsm)) return;
	if(!ProcessCLD(tex0))
	{
		//We haven't loaded anything, but it's possible that this draw call will reference data from a previous load.
		//Tales of Destiny games will do that, loading 256 CLUT entries and then not loading but referencing the entries.
		if((tex0.nCSM == 0) && CGsPixelFormats::IsPsmIDTEX4(tex0.nPsm) &&
		   (m_lastClutFillCacheIndex != -1) && (m_lastClutFillPointer == tex0.nCBP))
		{
			uint32 clutBufferOffset = sizeof(uint32) * CLUTENTRYCOUNT * m_lastClutFillCacheIndex;
			m_draw->SetClutBufferOffset(clutBufferOffset);
			m_activeClutBufferOffset = clutBufferOffset;
			m_activeClutKey = m_clutStates[m_lastClutFillCacheIndex];
			m_activeClutBufPtr = m_activeClutKey.cbp * 0x100;
			m_activeClutValid = true;
		}
		return;
	}

	auto texClut = make_convertible<TEXCLUT>(m_nReg[GS_REG_TEXCLUT]);

	auto clutKey = MakeCachedClutKey(tex0, texClut);
	int32 clutCacheIndex = FindCachedClut(clutKey);
	if(clutCacheIndex == -1)
	{
		clutCacheIndex = m_nextClutCacheIndex++;
		m_nextClutCacheIndex %= CLUT_CACHE_SIZE;
		m_clutStates[clutCacheIndex] = clutKey;

		m_draw->FlushRenderPass();
		uint32 clutBufferOffset = sizeof(uint32) * CLUTENTRYCOUNT * clutCacheIndex;
		m_clutLoad->DoClutLoad(clutBufferOffset, tex0, texClut);
	}

	uint32 clutBufferOffset = sizeof(uint32) * CLUTENTRYCOUNT * clutCacheIndex;
	m_draw->SetClutBufferOffset(clutBufferOffset);
	m_activeClutBufferOffset = clutBufferOffset;
	m_activeClutKey = clutKey;
	m_activeClutBufPtr = tex0.GetCLUTPtr();
	m_activeClutValid = true;

	if(tex0.nCSM == 0)
	{
		if(CGsPixelFormats::IsPsmIDTEX8(tex0.nPsm))
		{
			m_lastClutFillCacheIndex = clutCacheIndex;
			m_lastClutFillPointer = tex0.nCBP;
		}
		else if(m_lastClutFillPointer != tex0.nCBP)
		{
			//If we have a IDTEX4 texture, but it's from a different place, invalidate
			m_lastClutFillCacheIndex = -1;
		}
	}
	else
	{
		m_lastClutFillCacheIndex = -1;
	}
}

uint8* CGSH_Vulkan::GetRam() const
{
	return m_memoryCache;
}

Framework::CBitmap CGSH_Vulkan::GetScreenshot()
{
	return Framework::CBitmap();
}

bool CGSH_Vulkan::GetDepthTestingEnabled() const
{
	return m_depthTestingEnabled;
}

void CGSH_Vulkan::SetDepthTestingEnabled(bool depthTestingEnabled)
{
	m_depthTestingEnabled = depthTestingEnabled;
}

bool CGSH_Vulkan::GetAlphaBlendingEnabled() const
{
	return m_alphaBlendingEnabled;
}

void CGSH_Vulkan::SetAlphaBlendingEnabled(bool alphaBlendingEnabled)
{
	m_alphaBlendingEnabled = alphaBlendingEnabled;
}

bool CGSH_Vulkan::GetAlphaTestingEnabled() const
{
	return m_alphaTestingEnabled;
}

void CGSH_Vulkan::SetAlphaTestingEnabled(bool alphaTestingEnabled)
{
	m_alphaTestingEnabled = alphaTestingEnabled;
}

Framework::CBitmap CGSH_Vulkan::GetFramebuffer(uint64 frameReg)
{
	Framework::CBitmap result;
	SendGSCall([&]() { result = GetFramebufferImpl(frameReg); }, true);
	return result;
}

Framework::CBitmap CGSH_Vulkan::GetDepthbuffer(uint64 frameReg, uint64 zbufReg)
{
	Framework::CBitmap result;
	SendGSCall([&]() { result = GetDepthbufferImpl(frameReg, zbufReg); }, true);
	return result;
}

Framework::CBitmap CGSH_Vulkan::GetTexture(uint64 tex0Reg, uint32 maxMip, uint64 miptbp1Reg, uint64 miptbp2Reg, uint32 mipLevel)
{
	Framework::CBitmap result;
	SendGSCall([&]() { result = GetTextureImpl(tex0Reg, maxMip, miptbp1Reg, miptbp2Reg, mipLevel); }, true);
	return result;
}

int CGSH_Vulkan::GetFramebufferScale()
{
	return static_cast<int>(m_context->resolutionScaleNum / m_context->resolutionScaleDen);
}

const CGSHandler::VERTEX* CGSH_Vulkan::GetInputVertices() const
{
	return m_vtxBuffer;
}

Framework::CBitmap CGSH_Vulkan::GetFramebufferImpl(uint64 frameReg)
{
	auto frame = make_convertible<FRAME>(frameReg);

	SyncMemoryCache();

	uint32 frameWidth = frame.GetWidth();
	uint32 frameHeight = 1024;
	Framework::CBitmap bitmap;

	switch(frame.nPsm)
	{
	case PSMCT32:
	{
		bitmap = ReadImage32<CGsPixelFormats::CPixelIndexorPSMCT32>(GetRam(), frame.GetBasePtr(),
		                                                            frame.nWidth, frameWidth, frameHeight);
	}
	break;
	case PSMCT24:
	{
		bitmap = ReadImage32<CGsPixelFormats::CPixelIndexorPSMCT32, 0x00FFFFFF>(GetRam(), frame.GetBasePtr(),
		                                                                        frame.nWidth, frameWidth, frameHeight);
	}
	break;
	case PSMCT16:
	{
		bitmap = ReadImage16<CGsPixelFormats::CPixelIndexorPSMCT16>(GetRam(), frame.GetBasePtr(),
		                                                            frame.nWidth, frameWidth, frameHeight);
	}
	break;
	case PSMCT16S:
	{
		bitmap = ReadImage16<CGsPixelFormats::CPixelIndexorPSMCT16S>(GetRam(), frame.GetBasePtr(),
		                                                             frame.nWidth, frameWidth, frameHeight);
	}
	break;
	default:
		assert(false);
		break;
	}
	return bitmap;
}

Framework::CBitmap CGSH_Vulkan::GetDepthbufferImpl(uint64 frameReg, uint64 zbufReg)
{
	auto frame = make_convertible<FRAME>(frameReg);
	auto zbuf = make_convertible<ZBUF>(zbufReg);

	SyncMemoryCache();

	uint32 frameWidth = frame.GetWidth();
	uint32 frameHeight = 1024;
	Framework::CBitmap bitmap;

	switch(zbuf.nPsm | 0x30)
	{
	case PSMZ32:
	{
		bitmap = ReadImage32<CGsPixelFormats::CPixelIndexorPSMZ32>(GetRam(), zbuf.GetBasePtr(),
		                                                           frame.nWidth, frameWidth, frameHeight);
	}
	break;
	case PSMZ24:
	{
		bitmap = ReadImage32<CGsPixelFormats::CPixelIndexorPSMZ32, 0x00FFFFFF>(GetRam(), zbuf.GetBasePtr(),
		                                                                       frame.nWidth, frameWidth, frameHeight);
	}
	break;
	case PSMZ16S:
	{
		bitmap = ReadImage16<CGsPixelFormats::CPixelIndexorPSMZ16S>(GetRam(), zbuf.GetBasePtr(),
		                                                            frame.nWidth, frameWidth, frameHeight);
	}
	break;
	default:
		assert(false);
		break;
	}

	return bitmap;
}

Framework::CBitmap CGSH_Vulkan::GetTextureImpl(uint64 tex0Reg, uint32 maxMip, uint64 miptbp1Reg, uint64 miptbp2Reg, uint32 mipLevel)
{
	auto tex0 = make_convertible<TEX0>(tex0Reg);
	auto miptbp1 = make_convertible<MIPTBP1>(miptbp1Reg);
	auto miptbp2 = make_convertible<MIPTBP2>(miptbp2Reg);

	auto width = std::max<uint32>(tex0.GetWidth() >> mipLevel, 1);
	auto height = std::max<uint32>(tex0.GetHeight() >> mipLevel, 1);
	auto [tbp, tbw] =
	    [&]() {
		    switch(mipLevel)
		    {
		    default:
			    assert(false);
			    [[fallthrough]];
		    case 0:
			    return std::make_pair(tex0.GetBufPtr(), tex0.GetBufWidth());
		    case 1:
		    case 2:
		    case 3:
		    case 4:
		    case 5:
		    case 6:
			    return GetMipLevelInfo(mipLevel, miptbp1, miptbp2);
		    }
	    }();
	assert((tbw & 0x3F) == 0);
	tbw /= 64;

	SyncMemoryCache();

	Framework::CBitmap bitmap;

	switch(tex0.nPsm)
	{
	case PSMCT32:
		bitmap = ReadImage32<CGsPixelFormats::CPixelIndexorPSMCT32>(GetRam(), tbp, tbw, width, height);
		break;
	case PSMCT24:
		bitmap = ReadImage32<CGsPixelFormats::CPixelIndexorPSMCT32, 0x00FFFFFF>(GetRam(), tbp, tbw, width, height);
		break;
	case PSMCT16:
		bitmap = ReadImage16<CGsPixelFormats::CPixelIndexorPSMCT16>(GetRam(), tbp, tbw, width, height);
		break;
	case PSMCT16S:
		bitmap = ReadImage16<CGsPixelFormats::CPixelIndexorPSMCT16S>(GetRam(), tbp, tbw, width, height);
		break;
	case PSMT8:
		bitmap = ReadImage8<CGsPixelFormats::CPixelIndexorPSMT8>(GetRam(), tbp, tbw, width, height);
		break;
	case PSMT4:
		bitmap = ReadImage8<CGsPixelFormats::CPixelIndexorPSMT4>(GetRam(), tbp, tbw, width, height);
		break;
	}

	return bitmap;
}
