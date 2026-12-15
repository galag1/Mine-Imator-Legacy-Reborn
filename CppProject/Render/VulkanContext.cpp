#include "VulkanContext.hpp"

#include "FrameBuffer.hpp"
#include "Vertex.hpp"
#include "World/World.hpp"
#include "Asset/Shader.hpp"
#include "AppHandler.hpp"
#include "Library/WaylandSupport.hpp"
#include "Generated/GmlFunc.hpp"
#include "Generated/Scripts.hpp"

#include <QLibrary>
#include <QHash>
#include <QVector>
#include <QtGlobal>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <functional>
#include <vector>

#if __has_include(<vulkan/vulkan.h>)
	#define MI_HAS_VULKAN_HEADERS 1
	#define VK_NO_PROTOTYPES
	#ifdef OS_WINDOWS
		#define VK_USE_PLATFORM_WIN32_KHR
		#include <windows.h>
	#elif !defined(OS_MAC)
		// Forward-declare X11 Display & Window to avoid Xlib macro collisions (Bool, None, Status, etc.)
		typedef struct _XDisplay Display;
		typedef unsigned long Window;
		typedef unsigned long VisualID;
	#endif
	#include <vulkan/vulkan.h>
	#if !defined(OS_WINDOWS) && !defined(OS_MAC)
		#ifndef VK_KHR_XLIB_SURFACE_EXTENSION_NAME
			#define VK_KHR_XLIB_SURFACE_EXTENSION_NAME "VK_KHR_xlib_surface"
			typedef uint32_t VkXlibSurfaceCreateFlagsKHR;
			typedef struct VkXlibSurfaceCreateInfoKHR {
				VkStructureType sType;
				const void* pNext;
				VkXlibSurfaceCreateFlagsKHR flags;
				Display* dpy;
				Window window;
			} VkXlibSurfaceCreateInfoKHR;
			typedef VkResult (VKAPI_PTR *PFN_vkCreateXlibSurfaceKHR)(VkInstance instance, const VkXlibSurfaceCreateInfoKHR* pCreateInfo, const VkAllocationCallbacks* pAllocator, VkSurfaceKHR* pSurface);
		#endif
		static constexpr VkStructureType MI_VK_STRUCTURE_TYPE_XLIB_SURFACE_CREATE_INFO_KHR = (VkStructureType)1000004000;
		#ifndef VK_KHR_WAYLAND_SURFACE_EXTENSION_NAME
			#define VK_KHR_WAYLAND_SURFACE_EXTENSION_NAME "VK_KHR_wayland_surface"
			typedef uint32_t VkWaylandSurfaceCreateFlagsKHR;
			struct wl_display;
			struct wl_surface;
			typedef struct VkWaylandSurfaceCreateInfoKHR {
				VkStructureType sType;
				const void* pNext;
				VkWaylandSurfaceCreateFlagsKHR flags;
				struct wl_display* display;
				struct wl_surface* surface;
			} VkWaylandSurfaceCreateInfoKHR;
			typedef VkResult (VKAPI_PTR *PFN_vkCreateWaylandSurfaceKHR)(VkInstance instance, const VkWaylandSurfaceCreateInfoKHR* pCreateInfo, const VkAllocationCallbacks* pAllocator, VkSurfaceKHR* pSurface);
		#endif
		static constexpr VkStructureType MI_VK_STRUCTURE_TYPE_WAYLAND_SURFACE_CREATE_INFO_KHR = (VkStructureType)1000006000;
	#endif
#else
	#define MI_HAS_VULKAN_HEADERS 0
#endif

#if MI_HAS_VULKAN_HEADERS

#ifndef VK_API_VERSION_MAJOR
	#define VK_API_VERSION_MAJOR(version) (((uint32_t)(version) >> 22) & 0x7FU)
	#define VK_API_VERSION_MINOR(version) (((uint32_t)(version) >> 12) & 0x3FFU)
	#define VK_API_VERSION_PATCH(version) ((uint32_t)(version) & 0xFFFU)
#endif

namespace CppProject
{
	namespace
	{
		struct VkTexResource
		{
			VkImage image = VK_NULL_HANDLE;
			VkDeviceMemory memory = VK_NULL_HANDLE;
			VkImageView view = VK_NULL_HANDLE;
			uint32_t width = 0;
			uint32_t height = 0;
			uint32_t mipLevels = 1;
			VkFormat format = VK_FORMAT_R8G8B8A8_UNORM;
			VkImageLayout layout = VK_IMAGE_LAYOUT_UNDEFINED;
			bool owned = true;
			bool hasMips = false;
		};

		struct VkFbResource
		{
			VkTexResource color;
			VkTexResource depth;
			bool hasDepth = false;
			bool hdr = false;
			IntType colorTexId = 0;
			QSize size = { 0, 0 };
		};

		struct VkSamplerKey
		{
			bool filter = false;
			bool mipMap = false;
			IntType lodBias = 0;
			bool operator==(const VkSamplerKey& o) const
			{
				return filter == o.filter && mipMap == o.mipMap && lodBias == o.lodBias;
			}
		};
		inline uint qHash(const VkSamplerKey& k, uint seed = 0)
		{
			uint h = seed ^ (k.filter ? 1u : 0u) ^ (k.mipMap ? 2u : 0u);
			h = h * 16777619u ^ (uint)(k.lodBias + 128);
			return h;
		}

		struct VkRenderPassKey
		{
			uint8_t colorCount = 1;
			uint8_t hasDepth = 0;
			uint32_t colorFormats[8] = {};
			uint32_t depthFormat = 0;

			bool operator==(const VkRenderPassKey& o) const
			{
				if (colorCount != o.colorCount || hasDepth != o.hasDepth || depthFormat != o.depthFormat)
					return false;
				for (uint8_t i = 0; i < colorCount; i++)
					if (colorFormats[i] != o.colorFormats[i])
						return false;
				return true;
			}
		};
		inline uint qHash(const VkRenderPassKey& k, uint seed = 0)
		{
			uint h = seed ^ (uint)(k.colorCount | (k.hasDepth << 4));
			h = h * 16777619u ^ k.depthFormat;
			for (uint8_t i = 0; i < k.colorCount; i++)
				h = h * 16777619u ^ k.colorFormats[i];
			return h;
		}

		struct VkFramebufferKey
		{
			uintptr_t renderPass = 0;
			uint8_t colorCount = 1;
			uint8_t hasDepth = 0;
			uint32_t width = 0;
			uint32_t height = 0;
			uintptr_t views[9] = {};

			bool operator==(const VkFramebufferKey& o) const
			{
				if (renderPass != o.renderPass || colorCount != o.colorCount || hasDepth != o.hasDepth || width != o.width || height != o.height)
					return false;
				int total = colorCount + (hasDepth ? 1 : 0);
				for (int i = 0; i < total; i++)
					if (views[i] != o.views[i])
						return false;
				return true;
			}
		};
		inline uint qHash(const VkFramebufferKey& k, uint seed = 0)
		{
			uint h = seed ^ (uint)(k.renderPass) ^ (k.width << 8) ^ (k.height << 16);
			int total = k.colorCount + (k.hasDepth ? 1 : 0);
			for (int i = 0; i < total; i++)
				h = h * 16777619u ^ (uint)(k.views[i] ^ (k.views[i] >> 32));
			return h;
		}

		struct VkPipelineKey
		{
			uintptr_t vs = 0;
			uintptr_t fs = 0;
			uintptr_t renderPass = 0;
			uint8_t vertexFormat = 0;
			uint8_t renderMode = 0;
			uint8_t colorCount = 1;
			uint8_t cullMode = 0; // 0=none, 1=back, 2=front
			uint8_t depthTest = 0;
			uint8_t depthWrite = 0;
			uint8_t colorWrite = 1;
			uint8_t stencilMode = 0; // 0=off, 1=write, 2=test
			uint8_t blendSrc = 0;
			uint8_t blendDst = 0;
			uint8_t blendAlphaSrc = 0;
			uint8_t blendAlphaDst = 0;

			bool operator==(const VkPipelineKey& o) const
			{
				return std::memcmp(this, &o, sizeof(VkPipelineKey)) == 0;
			}
		};
		inline uint qHash(const VkPipelineKey& k, uint seed = 0)
		{
			const uint32_t* p = reinterpret_cast<const uint32_t*>(&k);
			size_t n = sizeof(VkPipelineKey) / sizeof(uint32_t);
			uint h = seed ^ 2166136261u;
			for (size_t i = 0; i < n; i++)
				h = (h ^ p[i]) * 16777619u;
			return h;
		}

		// Ring buffer: 32 MB coherent buffer for dynamic UBO/SSBO/VB/IB streaming
		static constexpr uint64_t kRingCapacity = 32ull * 1024ull * 1024ull;
		static constexpr uint32_t kMaxSamplers = 16;
		static constexpr uint32_t kMaxDescriptorSets = 4096;

		struct VkRuntime
		{
			bool ready = false;
			QLibrary vkLib;
		#if !defined(OS_WINDOWS) && !defined(OS_MAC)
			bool useWayland = false;
			void* wlDisplay = nullptr;
			PFN_vkCreateWaylandSurfaceKHR pvkCreateWaylandSurfaceKHR = nullptr;
			QLibrary x11Lib;
			Display* x11Display = nullptr;
			typedef Display* (*PFN_XOpenDisplay)(const char*);
			typedef int (*PFN_XCloseDisplay)(Display*);
			typedef int (*PFN_XSync)(Display*, int);
			PFN_XOpenDisplay pXOpenDisplay = nullptr;
			PFN_XCloseDisplay pXCloseDisplay = nullptr;
			PFN_XSync pXSync = nullptr;
			PFN_vkCreateXlibSurfaceKHR pvkCreateXlibSurfaceKHR = nullptr;
		#elif defined(OS_WINDOWS)
			PFN_vkCreateWin32SurfaceKHR pvkCreateWin32SurfaceKHR = nullptr;
		#endif

			// Global & instance function pointers
			PFN_vkGetInstanceProcAddr pvkGetInstanceProcAddr = nullptr;
			PFN_vkCreateInstance pvkCreateInstance = nullptr;
			PFN_vkDestroyInstance pvkDestroyInstance = nullptr;
			PFN_vkEnumeratePhysicalDevices pvkEnumeratePhysicalDevices = nullptr;
			PFN_vkGetPhysicalDeviceProperties pvkGetPhysicalDeviceProperties = nullptr;
			PFN_vkGetPhysicalDeviceMemoryProperties pvkGetPhysicalDeviceMemoryProperties = nullptr;
			PFN_vkGetPhysicalDeviceFormatProperties pvkGetPhysicalDeviceFormatProperties = nullptr;
			PFN_vkGetPhysicalDeviceQueueFamilyProperties pvkGetPhysicalDeviceQueueFamilyProperties = nullptr;
			PFN_vkGetPhysicalDeviceSurfaceSupportKHR pvkGetPhysicalDeviceSurfaceSupportKHR = nullptr;
			PFN_vkGetPhysicalDeviceSurfaceCapabilitiesKHR pvkGetPhysicalDeviceSurfaceCapabilitiesKHR = nullptr;
			PFN_vkGetPhysicalDeviceSurfaceFormatsKHR pvkGetPhysicalDeviceSurfaceFormatsKHR = nullptr;
			PFN_vkGetPhysicalDeviceSurfacePresentModesKHR pvkGetPhysicalDeviceSurfacePresentModesKHR = nullptr;
			PFN_vkDestroySurfaceKHR pvkDestroySurfaceKHR = nullptr;
			PFN_vkCreateDevice pvkCreateDevice = nullptr;
			PFN_vkGetDeviceProcAddr pvkGetDeviceProcAddr = nullptr;

			// Device function pointers
			PFN_vkDestroyDevice pvkDestroyDevice = nullptr;
			PFN_vkDeviceWaitIdle pvkDeviceWaitIdle = nullptr;
			PFN_vkGetDeviceQueue pvkGetDeviceQueue = nullptr;
			PFN_vkCreateCommandPool pvkCreateCommandPool = nullptr;
			PFN_vkDestroyCommandPool pvkDestroyCommandPool = nullptr;
			PFN_vkAllocateCommandBuffers pvkAllocateCommandBuffers = nullptr;
			PFN_vkFreeCommandBuffers pvkFreeCommandBuffers = nullptr;
			PFN_vkBeginCommandBuffer pvkBeginCommandBuffer = nullptr;
			PFN_vkEndCommandBuffer pvkEndCommandBuffer = nullptr;
			PFN_vkResetCommandBuffer pvkResetCommandBuffer = nullptr;
			PFN_vkQueueSubmit pvkQueueSubmit = nullptr;
			PFN_vkQueueWaitIdle pvkQueueWaitIdle = nullptr;
			PFN_vkCreateFence pvkCreateFence = nullptr;
			PFN_vkDestroyFence pvkDestroyFence = nullptr;
			PFN_vkWaitForFences pvkWaitForFences = nullptr;
			PFN_vkResetFences pvkResetFences = nullptr;
			PFN_vkCreateSemaphore pvkCreateSemaphore = nullptr;
			PFN_vkDestroySemaphore pvkDestroySemaphore = nullptr;
			PFN_vkCreateBuffer pvkCreateBuffer = nullptr;
			PFN_vkDestroyBuffer pvkDestroyBuffer = nullptr;
			PFN_vkGetBufferMemoryRequirements pvkGetBufferMemoryRequirements = nullptr;
			PFN_vkCreateImage pvkCreateImage = nullptr;
			PFN_vkDestroyImage pvkDestroyImage = nullptr;
			PFN_vkGetImageMemoryRequirements pvkGetImageMemoryRequirements = nullptr;
			PFN_vkAllocateMemory pvkAllocateMemory = nullptr;
			PFN_vkFreeMemory pvkFreeMemory = nullptr;
			PFN_vkBindBufferMemory pvkBindBufferMemory = nullptr;
			PFN_vkBindImageMemory pvkBindImageMemory = nullptr;
			PFN_vkMapMemory pvkMapMemory = nullptr;
			PFN_vkUnmapMemory pvkUnmapMemory = nullptr;
			PFN_vkCreateImageView pvkCreateImageView = nullptr;
			PFN_vkDestroyImageView pvkDestroyImageView = nullptr;
			PFN_vkCreateSampler pvkCreateSampler = nullptr;
			PFN_vkDestroySampler pvkDestroySampler = nullptr;
			PFN_vkCreateShaderModule pvkCreateShaderModule = nullptr;
			PFN_vkDestroyShaderModule pvkDestroyShaderModule = nullptr;
			PFN_vkCreateDescriptorSetLayout pvkCreateDescriptorSetLayout = nullptr;
			PFN_vkDestroyDescriptorSetLayout pvkDestroyDescriptorSetLayout = nullptr;
			PFN_vkCreateDescriptorPool pvkCreateDescriptorPool = nullptr;
			PFN_vkDestroyDescriptorPool pvkDestroyDescriptorPool = nullptr;
			PFN_vkResetDescriptorPool pvkResetDescriptorPool = nullptr;
			PFN_vkAllocateDescriptorSets pvkAllocateDescriptorSets = nullptr;
			PFN_vkUpdateDescriptorSets pvkUpdateDescriptorSets = nullptr;
			PFN_vkCreatePipelineLayout pvkCreatePipelineLayout = nullptr;
			PFN_vkDestroyPipelineLayout pvkDestroyPipelineLayout = nullptr;
			PFN_vkCreateRenderPass pvkCreateRenderPass = nullptr;
			PFN_vkDestroyRenderPass pvkDestroyRenderPass = nullptr;
			PFN_vkCreateFramebuffer pvkCreateFramebuffer = nullptr;
			PFN_vkDestroyFramebuffer pvkDestroyFramebuffer = nullptr;
			PFN_vkCreateGraphicsPipelines pvkCreateGraphicsPipelines = nullptr;
			PFN_vkDestroyPipeline pvkDestroyPipeline = nullptr;
			PFN_vkCreateSwapchainKHR pvkCreateSwapchainKHR = nullptr;
			PFN_vkDestroySwapchainKHR pvkDestroySwapchainKHR = nullptr;
			PFN_vkGetSwapchainImagesKHR pvkGetSwapchainImagesKHR = nullptr;
			PFN_vkAcquireNextImageKHR pvkAcquireNextImageKHR = nullptr;
			PFN_vkQueuePresentKHR pvkQueuePresentKHR = nullptr;

			// Command buffer functions
			PFN_vkCmdPipelineBarrier pvkCmdPipelineBarrier = nullptr;
			PFN_vkCmdCopyBuffer pvkCmdCopyBuffer = nullptr;
			PFN_vkCmdCopyBufferToImage pvkCmdCopyBufferToImage = nullptr;
			PFN_vkCmdCopyImageToBuffer pvkCmdCopyImageToBuffer = nullptr;
			PFN_vkCmdBlitImage pvkCmdBlitImage = nullptr;
			PFN_vkCmdBeginRenderPass pvkCmdBeginRenderPass = nullptr;
			PFN_vkCmdEndRenderPass pvkCmdEndRenderPass = nullptr;
			PFN_vkCmdClearAttachments pvkCmdClearAttachments = nullptr;
			PFN_vkCmdSetViewport pvkCmdSetViewport = nullptr;
			PFN_vkCmdSetScissor pvkCmdSetScissor = nullptr;
			PFN_vkCmdBindPipeline pvkCmdBindPipeline = nullptr;
			PFN_vkCmdBindDescriptorSets pvkCmdBindDescriptorSets = nullptr;
			PFN_vkCmdBindVertexBuffers pvkCmdBindVertexBuffers = nullptr;
			PFN_vkCmdBindIndexBuffer pvkCmdBindIndexBuffer = nullptr;
			PFN_vkCmdDrawIndexed pvkCmdDrawIndexed = nullptr;

			// Handles
			VkInstance instance = VK_NULL_HANDLE;
			VkPhysicalDevice physDev = VK_NULL_HANDLE;
			VkDevice device = VK_NULL_HANDLE;
			uint32_t queueFamily = 0;
			VkQueue queue = VK_NULL_HANDLE;
			VkPhysicalDeviceProperties devProps = {};
			VkPhysicalDeviceMemoryProperties memProps = {};

			VkFormat depthStencilFormat = VK_FORMAT_D32_SFLOAT_S8_UINT;
			VkFormat hdrColorFormat = VK_FORMAT_R32G32B32A32_SFLOAT;
			bool hdrUsesHalf = false;

			VkCommandPool cmdPool = VK_NULL_HANDLE;
			VkCommandBuffer frameCmd = VK_NULL_HANDLE;
			VkFence frameFence = VK_NULL_HANDLE;
			bool cmdRecording = false;
			bool renderPassActive = false;
			VkRenderPass activeRenderPass = VK_NULL_HANDLE;
			VkRenderPassKey activeRpKey = {};
			QSize activeExtent = { 0, 0 };

			// Streaming ring buffer
			VkBuffer ringBuf = VK_NULL_HANDLE;
			VkDeviceMemory ringMem = VK_NULL_HANDLE;
			uint8_t* ringMapped = nullptr;
			uint64_t ringOffset = 0;
			uint64_t minSsboAlign = 256;

			// Descriptors & dummy fallbacks
			VkDescriptorSetLayout descLayout = VK_NULL_HANDLE;
			VkPipelineLayout pipelineLayout = VK_NULL_HANDLE;
			VkDescriptorPool descPool = VK_NULL_HANDLE;
			uint32_t descSetsUsed = 0;
			VkTexResource dummyTex;

			// Caches & registries
			QHash<VkSamplerKey, VkSampler> samplerCache;
			QHash<VkRenderPassKey, VkRenderPass> renderPassCache;
			QHash<VkFramebufferKey, VkFramebuffer> framebufferCache;
			QHash<VkPipelineKey, VkPipeline> pipelineCache;

			IntType nextTexId = 1;
			QHash<IntType, VkTexResource*> textures;
			QHash<const FrameBuffer*, VkFbResource*> frameBuffers;

			std::vector<std::function<void()>> deferredCleanup;

			// Current target & dynamic bindings
			FrameBuffer* activeFbo = nullptr;
			FrameBuffer* mrtFbos[8] = {};
			IntType mrtMaxIndex = 0;

			bool boundIsDynamic = false;
			VkMeshBuffers boundStaticMesh = {};
			uint64_t boundDynVbOffset = 0;
			uint64_t boundDynIbOffset = 0;

			// Tracked render state
			bool culling = false;
			bool cullFront = false;
			bool depthTest = false;
			bool depthWrite = false;
			bool colorWrite = true;
			int stencilMode = 0;
			IntType blendSrc = bm_src_alpha;
			IntType blendDst = bm_inv_src_alpha;
			IntType blendAlphaSrc = bm_src_alpha;
			IntType blendAlphaDst = bm_inv_src_alpha;
		};

		VkRuntime& R()
		{
			static VkRuntime r;
			return r;
		}

		uint64_t AlignUp(uint64_t val, uint64_t align)
		{
			if (align <= 1) return val;
			return ((val + align - 1) / align) * align;
		}

		uint32_t FindMemoryType(uint32_t typeFilter, VkMemoryPropertyFlags props)
		{
			const VkPhysicalDeviceMemoryProperties& mp = R().memProps;
			for (uint32_t i = 0; i < mp.memoryTypeCount; i++)
			{
				if ((typeFilter & (1u << i)) && (mp.memoryTypes[i].propertyFlags & props) == props)
					return i;
			}
			for (uint32_t i = 0; i < mp.memoryTypeCount; i++)
			{
				if (typeFilter & (1u << i))
					return i;
			}
			return 0;
		}

		bool CreateRawBuffer(uint64_t size, VkBufferUsageFlags usage, VkMemoryPropertyFlags memProps, VkBuffer& outBuf, VkDeviceMemory& outMem)
		{
			VkRuntime& r = R();
			VkBufferCreateInfo bi = {};
			bi.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
			bi.size = std::max<uint64_t>(size, 16);
			bi.usage = usage;
			bi.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
			if (r.pvkCreateBuffer(r.device, &bi, nullptr, &outBuf) != VK_SUCCESS)
				return false;

			VkMemoryRequirements mr = {};
			r.pvkGetBufferMemoryRequirements(r.device, outBuf, &mr);

			VkMemoryAllocateInfo ai = {};
			ai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
			ai.allocationSize = mr.size;
			ai.memoryTypeIndex = FindMemoryType(mr.memoryTypeBits, memProps);
			if (r.pvkAllocateMemory(r.device, &ai, nullptr, &outMem) != VK_SUCCESS)
			{
				r.pvkDestroyBuffer(r.device, outBuf, nullptr);
				outBuf = VK_NULL_HANDLE;
				return false;
			}
			r.pvkBindBufferMemory(r.device, outBuf, outMem, 0);
			return true;
		}

		bool CreateRawImage(uint32_t w, uint32_t h, uint32_t mips, VkFormat fmt, VkImageUsageFlags usage, VkImageAspectFlags aspect, VkTexResource& outTex)
		{
			VkRuntime& r = R();
			outTex = VkTexResource();
			outTex.width = std::max(1u, w);
			outTex.height = std::max(1u, h);
			outTex.mipLevels = std::max(1u, mips);
			outTex.format = fmt;

			VkImageCreateInfo ii = {};
			ii.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
			ii.imageType = VK_IMAGE_TYPE_2D;
			ii.format = fmt;
			ii.extent = { outTex.width, outTex.height, 1 };
			ii.mipLevels = outTex.mipLevels;
			ii.arrayLayers = 1;
			ii.samples = VK_SAMPLE_COUNT_1_BIT;
			ii.tiling = VK_IMAGE_TILING_OPTIMAL;
			ii.usage = usage;
			ii.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
			ii.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
			if (r.pvkCreateImage(r.device, &ii, nullptr, &outTex.image) != VK_SUCCESS)
				return false;

			VkMemoryRequirements mr = {};
			r.pvkGetImageMemoryRequirements(r.device, outTex.image, &mr);
			VkMemoryAllocateInfo ai = {};
			ai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
			ai.allocationSize = mr.size;
			ai.memoryTypeIndex = FindMemoryType(mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
			if (r.pvkAllocateMemory(r.device, &ai, nullptr, &outTex.memory) != VK_SUCCESS)
			{
				r.pvkDestroyImage(r.device, outTex.image, nullptr);
				outTex.image = VK_NULL_HANDLE;
				return false;
			}
			r.pvkBindImageMemory(r.device, outTex.image, outTex.memory, 0);

			VkImageViewCreateInfo vi = {};
			vi.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
			vi.image = outTex.image;
			vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
			vi.format = fmt;
			vi.subresourceRange.aspectMask = aspect;
			vi.subresourceRange.baseMipLevel = 0;
			vi.subresourceRange.levelCount = outTex.mipLevels;
			vi.subresourceRange.baseArrayLayer = 0;
			vi.subresourceRange.layerCount = 1;
			if (r.pvkCreateImageView(r.device, &vi, nullptr, &outTex.view) != VK_SUCCESS)
				return false;

			return true;
		}

		void EnsureFrameCmdRecording()
		{
			VkRuntime& r = R();
			if (r.cmdRecording)
				return;
			VkCommandBufferBeginInfo bi = {};
			bi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
			bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
			r.pvkBeginCommandBuffer(r.frameCmd, &bi);
			r.cmdRecording = true;
		}

		void EndRenderPassIfActive()
		{
			VkRuntime& r = R();
			if (r.renderPassActive)
			{
				r.pvkCmdEndRenderPass(r.frameCmd);
				r.renderPassActive = false;
				r.activeRenderPass = VK_NULL_HANDLE;
			}
		}

		void CmdTransitionImage(VkCommandBuffer cmd, VkImage img, VkImageAspectFlags aspect, VkImageLayout oldLayout, VkImageLayout newLayout, uint32_t mipLevels = 1, uint32_t baseMip = 0)
		{
			if (oldLayout == newLayout)
				return;

			VkImageMemoryBarrier b = {};
			b.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
			b.oldLayout = oldLayout;
			b.newLayout = newLayout;
			b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
			b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
			b.image = img;
			b.subresourceRange.aspectMask = aspect;
			b.subresourceRange.baseMipLevel = baseMip;
			b.subresourceRange.levelCount = mipLevels;
			b.subresourceRange.baseArrayLayer = 0;
			b.subresourceRange.layerCount = 1;

			VkPipelineStageFlags srcStage = VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT;
			VkPipelineStageFlags dstStage = VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT;

			auto setAccess = [](VkImageLayout layout, VkAccessFlags& access, VkPipelineStageFlags& stage) {
				switch (layout)
				{
					case VK_IMAGE_LAYOUT_UNDEFINED:
						access = 0; stage = VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT; break;
					case VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL:
						access = VK_ACCESS_TRANSFER_WRITE_BIT; stage = VK_PIPELINE_STAGE_TRANSFER_BIT; break;
					case VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL:
						access = VK_ACCESS_TRANSFER_READ_BIT; stage = VK_PIPELINE_STAGE_TRANSFER_BIT; break;
					case VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL:
						access = VK_ACCESS_SHADER_READ_BIT; stage = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT; break;
					case VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL:
						access = VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
						stage = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT; break;
					case VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL:
						access = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
						stage = VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT; break;
					case VK_IMAGE_LAYOUT_PRESENT_SRC_KHR:
						access = 0; stage = VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT; break;
					default:
						access = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
						stage = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT; break;
				}
			};
			setAccess(oldLayout, b.srcAccessMask, srcStage);
			setAccess(newLayout, b.dstAccessMask, dstStage);

			R().pvkCmdPipelineBarrier(cmd, srcStage, dstStage, 0, 0, nullptr, 0, nullptr, 1, &b);
		}

		void TransitionTexResource(VkTexResource& tex, VkImageAspectFlags aspect, VkImageLayout newLayout)
		{
			if (tex.image == VK_NULL_HANDLE || tex.layout == newLayout)
				return;
			EnsureFrameCmdRecording();
			CmdTransitionImage(R().frameCmd, tex.image, aspect, tex.layout, newLayout, tex.mipLevels, 0);
			tex.layout = newLayout;
		}

		void RunDeferredCleanups()
		{
			VkRuntime& r = R();
			if (r.deferredCleanup.empty())
				return;
			auto pending = std::move(r.deferredCleanup);
			r.deferredCleanup.clear();
			for (auto& fn : pending)
				fn();
		}

		void SubmitFrameCommandBuffer(VkSemaphore waitSem = VK_NULL_HANDLE, VkSemaphore signalSem = VK_NULL_HANDLE)
		{
			VkRuntime& r = R();
			EndRenderPassIfActive();

			if (r.cmdRecording)
			{
				r.pvkEndCommandBuffer(r.frameCmd);
				r.cmdRecording = false;

				VkSubmitInfo si = {};
				si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
				si.commandBufferCount = 1;
				si.pCommandBuffers = &r.frameCmd;
				VkPipelineStageFlags waitStage = VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
				if (waitSem != VK_NULL_HANDLE)
				{
					si.waitSemaphoreCount = 1;
					si.pWaitSemaphores = &waitSem;
					si.pWaitDstStageMask = &waitStage;
				}
				if (signalSem != VK_NULL_HANDLE)
				{
					si.signalSemaphoreCount = 1;
					si.pSignalSemaphores = &signalSem;
				}
				r.pvkResetFences(r.device, 1, &r.frameFence);
				r.pvkQueueSubmit(r.queue, 1, &si, r.frameFence);
				r.pvkWaitForFences(r.device, 1, &r.frameFence, VK_TRUE, UINT64_MAX);
				r.pvkResetCommandBuffer(r.frameCmd, 0);
			}

			r.ringOffset = 0;
			if (r.descPool != VK_NULL_HANDLE && r.descSetsUsed > 0)
			{
				r.pvkResetDescriptorPool(r.device, r.descPool, 0);
				r.descSetsUsed = 0;
			}
			RunDeferredCleanups();
		}

		uint64_t AllocRingSlice(const void* data, uint64_t size, uint64_t align, void*& outPtr)
		{
			VkRuntime& r = R();
			uint64_t allocSize = std::max<uint64_t>(size, 16);
			uint64_t off = AlignUp(r.ringOffset, std::max<uint64_t>(align, 16));
			if (off + allocSize > kRingCapacity)
			{
				SubmitFrameCommandBuffer();
				off = 0;
			}
			outPtr = r.ringMapped + off;
			if (data && size > 0)
				std::memcpy(outPtr, data, (size_t)size);
			r.ringOffset = off + allocSize;
			return off;
		}

		uint64_t AllocRingSlice(const void* data, uint64_t size, uint64_t align)
		{
			void* unused = nullptr;
			return AllocRingSlice(data, size, align, unused);
		}

		VkRenderPass GetOrCreateRenderPass(const VkRenderPassKey& key)
		{
			VkRuntime& r = R();
			if (r.renderPassCache.contains(key))
				return r.renderPassCache[key];

			std::vector<VkAttachmentDescription> atts(key.colorCount + (key.hasDepth ? 1 : 0));
			std::vector<VkAttachmentReference> colorRefs(key.colorCount);
			for (uint8_t i = 0; i < key.colorCount; i++)
			{
				atts[i].format = (VkFormat)key.colorFormats[i];
				atts[i].samples = VK_SAMPLE_COUNT_1_BIT;
				atts[i].loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
				atts[i].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
				atts[i].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
				atts[i].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
				atts[i].initialLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
				atts[i].finalLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;

				colorRefs[i].attachment = i;
				colorRefs[i].layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
			}

			VkAttachmentReference depthRef = {};
			if (key.hasDepth)
			{
				uint8_t di = key.colorCount;
				atts[di].format = (VkFormat)key.depthFormat;
				atts[di].samples = VK_SAMPLE_COUNT_1_BIT;
				atts[di].loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
				atts[di].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
				atts[di].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
				atts[di].stencilStoreOp = VK_ATTACHMENT_STORE_OP_STORE;
				atts[di].initialLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
				atts[di].finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;

				depthRef.attachment = di;
				depthRef.layout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
			}

			VkSubpassDescription subpass = {};
			subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
			subpass.colorAttachmentCount = key.colorCount;
			subpass.pColorAttachments = colorRefs.data();
			subpass.pDepthStencilAttachment = key.hasDepth ? &depthRef : nullptr;

			VkRenderPassCreateInfo rpInfo = {};
			rpInfo.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
			rpInfo.attachmentCount = (uint32_t)atts.size();
			rpInfo.pAttachments = atts.data();
			rpInfo.subpassCount = 1;
			rpInfo.pSubpasses = &subpass;

			VkRenderPass rp = VK_NULL_HANDLE;
			if (r.pvkCreateRenderPass(r.device, &rpInfo, nullptr, &rp) != VK_SUCCESS)
				return VK_NULL_HANDLE;
			r.renderPassCache[key] = rp;
			return rp;
		}

		VkFramebuffer GetOrCreateFramebuffer(const VkFramebufferKey& key)
		{
			VkRuntime& r = R();
			if (r.framebufferCache.contains(key))
				return r.framebufferCache[key];

			VkImageView viewArr[9] = {};
			int total = key.colorCount + (key.hasDepth ? 1 : 0);
			for (int i = 0; i < total; i++)
				viewArr[i] = (VkImageView)key.views[i];

			VkFramebufferCreateInfo fbi = {};
			fbi.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
			fbi.renderPass = (VkRenderPass)key.renderPass;
			fbi.attachmentCount = (uint32_t)total;
			fbi.pAttachments = viewArr;
			fbi.width = key.width;
			fbi.height = key.height;
			fbi.layers = 1;

			VkFramebuffer fb = VK_NULL_HANDLE;
			if (r.pvkCreateFramebuffer(r.device, &fbi, nullptr, &fb) != VK_SUCCESS)
				return VK_NULL_HANDLE;
			r.framebufferCache[key] = fb;
			return fb;
		}

		void InvalidateFramebuffersForViews(VkImageView v1, VkImageView v2)
		{
			VkRuntime& r = R();
			QVector<VkFramebufferKey> eraseKeys;
			for (auto it = r.framebufferCache.constBegin(); it != r.framebufferCache.constEnd(); ++it)
			{
				const VkFramebufferKey& k = it.key();
				int total = k.colorCount + (k.hasDepth ? 1 : 0);
				for (int i = 0; i < total; i++)
				{
					if ((v1 && k.views[i] == (uintptr_t)v1) || (v2 && k.views[i] == (uintptr_t)v2))
					{
						eraseKeys.append(k);
						break;
					}
				}
			}
			for (const VkFramebufferKey& k : eraseKeys)
			{
				VkFramebuffer oldFb = r.framebufferCache.take(k);
				if (oldFb != VK_NULL_HANDLE)
				{
					r.deferredCleanup.push_back([oldFb]() {
						R().pvkDestroyFramebuffer(R().device, oldFb, nullptr);
					});
				}
			}
		}

		void BeginRenderPassIfNeeded()
		{
			VkRuntime& r = R();
			if (r.renderPassActive)
				return;
			if (!r.activeFbo || !r.frameBuffers.contains(r.activeFbo))
				return;

			VkFbResource* baseRes = r.frameBuffers[r.activeFbo];
			if (!baseRes || baseRes->color.image == VK_NULL_HANDLE)
				return;

			EnsureFrameCmdRecording();

			uint8_t colorCount = 1;
			VkFbResource* colorFbs[8] = {};
			colorFbs[0] = baseRes;
			for (IntType i = 1; i <= r.mrtMaxIndex && i < 8; i++)
			{
				if (r.mrtFbos[i] && r.frameBuffers.contains(r.mrtFbos[i]))
				{
					colorFbs[i] = r.frameBuffers[r.mrtFbos[i]];
					colorCount = (uint8_t)(i + 1);
				}
				else
					break;
			}

			VkRenderPassKey rpKey = {};
			rpKey.colorCount = colorCount;
			rpKey.hasDepth = baseRes->hasDepth ? 1 : 0;
			rpKey.depthFormat = (uint32_t)baseRes->depth.format;

			VkFramebufferKey fbKey = {};
			fbKey.colorCount = colorCount;
			fbKey.hasDepth = rpKey.hasDepth;
			fbKey.width = baseRes->color.width;
			fbKey.height = baseRes->color.height;

			for (uint8_t i = 0; i < colorCount; i++)
			{
				TransitionTexResource(colorFbs[i]->color, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
				rpKey.colorFormats[i] = (uint32_t)colorFbs[i]->color.format;
				fbKey.views[i] = (uintptr_t)colorFbs[i]->color.view;
			}
			if (baseRes->hasDepth)
			{
				TransitionTexResource(baseRes->depth, VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL);
				fbKey.views[colorCount] = (uintptr_t)baseRes->depth.view;
			}

			VkRenderPass rp = GetOrCreateRenderPass(rpKey);
			fbKey.renderPass = (uintptr_t)rp;
			VkFramebuffer vkFb = GetOrCreateFramebuffer(fbKey);
			if (!rp || !vkFb)
				return;

			VkRenderPassBeginInfo bi = {};
			bi.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
			bi.renderPass = rp;
			bi.framebuffer = vkFb;
			bi.renderArea.offset = { 0, 0 };
			bi.renderArea.extent = { fbKey.width, fbKey.height };

			r.pvkCmdBeginRenderPass(r.frameCmd, &bi, VK_SUBPASS_CONTENTS_INLINE);

			VkViewport vp = {};
			vp.x = 0.0f;
			vp.y = 0.0f;
			vp.width = (float)fbKey.width;
			vp.height = (float)fbKey.height;
			vp.minDepth = 0.0f;
			vp.maxDepth = 1.0f;
			r.pvkCmdSetViewport(r.frameCmd, 0, 1, &vp);

			VkRect2D sc = {};
			sc.offset = { 0, 0 };
			sc.extent = { fbKey.width, fbKey.height };
			r.pvkCmdSetScissor(r.frameCmd, 0, 1, &sc);

			r.renderPassActive = true;
			r.activeRenderPass = rp;
			r.activeRpKey = rpKey;
			r.activeExtent = QSize((int)fbKey.width, (int)fbKey.height);
		}

		VkBlendFactor ToVkBlendFactor(IntType gmlFactor, bool isAlphaChannel)
		{
			switch (gmlFactor)
			{
				case bm_zero: return VK_BLEND_FACTOR_ZERO;
				case bm_one: return VK_BLEND_FACTOR_ONE;
				case bm_src_color: return isAlphaChannel ? VK_BLEND_FACTOR_SRC_ALPHA : VK_BLEND_FACTOR_SRC_COLOR;
				case bm_inv_src_color: return isAlphaChannel ? VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA : VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR;
				case bm_src_alpha: return VK_BLEND_FACTOR_SRC_ALPHA;
				case bm_inv_src_alpha: return VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
				case bm_dest_alpha: return VK_BLEND_FACTOR_DST_ALPHA;
				case bm_inv_dest_alpha: return VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA;
				case bm_dest_color: return isAlphaChannel ? VK_BLEND_FACTOR_DST_ALPHA : VK_BLEND_FACTOR_DST_COLOR;
				case bm_inv_dest_color: return isAlphaChannel ? VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA : VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR;
				case bm_src_alpha_sat: return VK_BLEND_FACTOR_SRC_ALPHA_SATURATE;
				default: return VK_BLEND_FACTOR_ONE;
			}
		}

		VkSampler GetOrCreateSampler(bool filter, bool mipMap, IntType lodBias)
		{
			VkRuntime& r = R();
			VkSamplerKey k = { filter, mipMap, lodBias };
			if (r.samplerCache.contains(k))
				return r.samplerCache[k];

			VkSamplerCreateInfo sci = {};
			sci.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
			sci.magFilter = filter ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
			sci.minFilter = filter ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
			sci.mipmapMode = mipMap ? VK_SAMPLER_MIPMAP_MODE_LINEAR : VK_SAMPLER_MIPMAP_MODE_NEAREST;
			sci.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
			sci.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
			sci.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
			sci.mipLodBias = (float)lodBias;
			sci.minLod = 0.0f;
			sci.maxLod = mipMap ? VK_LOD_CLAMP_NONE : 0.0f;

			VkSampler samp = VK_NULL_HANDLE;
			if (r.pvkCreateSampler(r.device, &sci, nullptr, &samp) == VK_SUCCESS)
				r.samplerCache[k] = samp;
			return samp;
		}

		VkPipeline GetOrCreatePipeline(const VkPipelineKey& k)
		{
			VkRuntime& r = R();
			if (r.pipelineCache.contains(k))
				return r.pipelineCache[k];

			VkPipelineShaderStageCreateInfo stages[2] = {};
			stages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
			stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
			stages[0].module = (VkShaderModule)k.vs;
			stages[0].pName = "main";
			stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
			stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
			stages[1].module = (VkShaderModule)k.fs;
			stages[1].pName = "main";

			VkVertexInputBindingDescription binding = {};
			binding.binding = 0;
			binding.inputRate = VK_VERTEX_INPUT_RATE_VERTEX;
			std::vector<VkVertexInputAttributeDescription> attrs;

			switch (k.vertexFormat)
			{
				case Shader::PRIMITIVE:
					binding.stride = sizeof(PrimitiveVertex);
					attrs.push_back({ 0, 0, VK_FORMAT_R32G32B32_SFLOAT, 0 });
					attrs.push_back({ 1, 0, VK_FORMAT_R32G32B32A32_SFLOAT, 12 });
					attrs.push_back({ 2, 0, VK_FORMAT_R32G32_SFLOAT, 28 });
					break;
				case Shader::VERTEX_BUFFER:
					binding.stride = sizeof(Vertex);
					attrs.push_back({ 0, 0, VK_FORMAT_R32G32B32_SFLOAT, 0 });
					attrs.push_back({ 1, 0, VK_FORMAT_R32_UINT, 12 });
					attrs.push_back({ 2, 0, VK_FORMAT_R32_UINT, 16 });
					attrs.push_back({ 3, 0, VK_FORMAT_R32G32_SFLOAT, 20 });
					attrs.push_back({ 4, 0, VK_FORMAT_R32_UINT, 28 });
					attrs.push_back({ 5, 0, VK_FORMAT_R32_UINT, 32 });
					break;
				case Shader::WORLD:
					binding.stride = sizeof(WorldVertex);
					attrs.push_back({ 0, 0, VK_FORMAT_R32_UINT, 0 });
					attrs.push_back({ 1, 0, VK_FORMAT_R32_UINT, 4 });
					break;
				default:
					return VK_NULL_HANDLE;
			}

			VkPipelineVertexInputStateCreateInfo vi = {};
			vi.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
			vi.vertexBindingDescriptionCount = 1;
			vi.pVertexBindingDescriptions = &binding;
			vi.vertexAttributeDescriptionCount = (uint32_t)attrs.size();
			vi.pVertexAttributeDescriptions = attrs.data();

			VkPipelineInputAssemblyStateCreateInfo ia = {};
			ia.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
			switch (k.renderMode)
			{
				case Shader::TRIANGLE_LIST:  ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST; break;
				case Shader::TRIANGLE_STRIP: ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP; break;
				case Shader::LINE_LIST:      ia.topology = VK_PRIMITIVE_TOPOLOGY_LINE_LIST; break;
				case Shader::LINE_STRIP:     ia.topology = VK_PRIMITIVE_TOPOLOGY_LINE_STRIP; break;
				case Shader::POINT_LIST:     ia.topology = VK_PRIMITIVE_TOPOLOGY_POINT_LIST; break;
				default:                     ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST; break;
			}

			VkPipelineViewportStateCreateInfo vp = {};
			vp.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
			vp.viewportCount = 1;
			vp.scissorCount = 1;

			VkPipelineRasterizationStateCreateInfo rs = {};
			rs.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
			rs.polygonMode = VK_POLYGON_MODE_FILL;
			rs.lineWidth = 1.0f;
			rs.frontFace = VK_FRONT_FACE_CLOCKWISE; // After gl_Position.y = -gl_Position.y, matches GL_CW
			if (k.cullMode == 0) rs.cullMode = VK_CULL_MODE_NONE;
			else if (k.cullMode == 2) rs.cullMode = VK_CULL_MODE_FRONT_BIT;
			else rs.cullMode = VK_CULL_MODE_BACK_BIT;

			VkPipelineMultisampleStateCreateInfo ms = {};
			ms.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
			ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;

			VkPipelineDepthStencilStateCreateInfo ds = {};
			ds.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;
			ds.depthTestEnable = (k.depthTest && k.stencilMode != 2) ? VK_TRUE : VK_FALSE;
			ds.depthWriteEnable = (k.depthWrite && k.stencilMode != 2) ? VK_TRUE : VK_FALSE;
			ds.depthCompareOp = VK_COMPARE_OP_LESS_OR_EQUAL;
			if (k.stencilMode == 1)
			{
				ds.stencilTestEnable = VK_TRUE;
				ds.front.compareOp = VK_COMPARE_OP_ALWAYS;
				ds.front.passOp = VK_STENCIL_OP_REPLACE;
				ds.front.failOp = VK_STENCIL_OP_KEEP;
				ds.front.depthFailOp = VK_STENCIL_OP_KEEP;
				ds.front.compareMask = 0xFF;
				ds.front.writeMask = 0xFF;
				ds.front.reference = 1;
				ds.back = ds.front;
			}
			else if (k.stencilMode == 2)
			{
				ds.stencilTestEnable = VK_TRUE;
				ds.front.compareOp = VK_COMPARE_OP_EQUAL;
				ds.front.passOp = VK_STENCIL_OP_KEEP;
				ds.front.failOp = VK_STENCIL_OP_KEEP;
				ds.front.depthFailOp = VK_STENCIL_OP_KEEP;
				ds.front.compareMask = 0xFF;
				ds.front.writeMask = 0x00;
				ds.front.reference = 1;
				ds.back = ds.front;
			}

			VkPipelineColorBlendAttachmentState cbAtts[8] = {};
			for (uint8_t i = 0; i < k.colorCount; i++)
			{
				cbAtts[i].blendEnable = (k.stencilMode == 1) ? VK_FALSE : VK_TRUE;
				cbAtts[i].srcColorBlendFactor = ToVkBlendFactor(k.blendSrc, false);
				cbAtts[i].dstColorBlendFactor = ToVkBlendFactor(k.blendDst, false);
				cbAtts[i].colorBlendOp = VK_BLEND_OP_ADD;
				cbAtts[i].srcAlphaBlendFactor = ToVkBlendFactor(k.blendAlphaSrc, true);
				cbAtts[i].dstAlphaBlendFactor = ToVkBlendFactor(k.blendAlphaDst, true);
				cbAtts[i].alphaBlendOp = VK_BLEND_OP_ADD;
				cbAtts[i].colorWriteMask = k.colorWrite
					? (VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT)
					: 0;
			}

			VkPipelineColorBlendStateCreateInfo cb = {};
			cb.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
			cb.attachmentCount = k.colorCount;
			cb.pAttachments = cbAtts;

			VkDynamicState dynStates[2] = { VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR };
			VkPipelineDynamicStateCreateInfo dyn = {};
			dyn.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
			dyn.dynamicStateCount = 2;
			dyn.pDynamicStates = dynStates;

			VkGraphicsPipelineCreateInfo pci = {};
			pci.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
			pci.stageCount = 2;
			pci.pStages = stages;
			pci.pVertexInputState = &vi;
			pci.pInputAssemblyState = &ia;
			pci.pViewportState = &vp;
			pci.pRasterizationState = &rs;
			pci.pMultisampleState = &ms;
			pci.pDepthStencilState = &ds;
			pci.pColorBlendState = &cb;
			pci.pDynamicState = &dyn;
			pci.layout = r.pipelineLayout;
			pci.renderPass = (VkRenderPass)k.renderPass;
			pci.subpass = 0;

			VkPipeline pipe = VK_NULL_HANDLE;
			if (r.pvkCreateGraphicsPipelines(r.device, VK_NULL_HANDLE, 1, &pci, nullptr, &pipe) != VK_SUCCESS)
				return VK_NULL_HANDLE;
			r.pipelineCache[k] = pipe;
			return pipe;
		}
	}

	// =========================================================================
	// Swapchain per AppWindow
	// =========================================================================
	struct VulkanSwapchain::Impl
	{
		QWidget* widget = nullptr;
		VkSurfaceKHR surface = VK_NULL_HANDLE;
		VkSwapchainKHR swapchain = VK_NULL_HANDLE;
		std::vector<VkImage> images;
		VkFormat format = VK_FORMAT_B8G8R8A8_UNORM;
		VkExtent2D extent = { 0, 0 };
		VkSemaphore imageAvailSem = VK_NULL_HANDLE;
		VkSemaphore renderDoneSem = VK_NULL_HANDLE;
		bool dirty = true;

		bool EnsureSurface()
		{
			if (surface != VK_NULL_HANDLE)
				return true;
			VkRuntime& r = R();
			if (!widget)
				return false;
			WId wid = widget->winId();
			if (!wid)
				return false;
		#if !defined(OS_WINDOWS) && !defined(OS_MAC)
			if (r.useWayland)
			{
				if (!r.wlDisplay || !r.pvkCreateWaylandSurfaceKHR)
					return false;
				void* wlSurf = WaylandSupport::GetSurface(widget);
				if (!wlSurf)
					return false;
				VkWaylandSurfaceCreateInfoKHR ci = {};
				ci.sType = MI_VK_STRUCTURE_TYPE_WAYLAND_SURFACE_CREATE_INFO_KHR;
				ci.display = reinterpret_cast<struct wl_display*>(r.wlDisplay);
				ci.surface = reinterpret_cast<struct wl_surface*>(wlSurf);
				if (r.pvkCreateWaylandSurfaceKHR(r.instance, &ci, nullptr, &surface) != VK_SUCCESS)
					return false;
			}
			else
			{
				if (!r.x11Display || !r.pvkCreateXlibSurfaceKHR)
					return false;
				if (r.pXSync)
					r.pXSync(r.x11Display, 0);
				VkXlibSurfaceCreateInfoKHR ci = {};
				ci.sType = MI_VK_STRUCTURE_TYPE_XLIB_SURFACE_CREATE_INFO_KHR;
				ci.dpy = r.x11Display;
				ci.window = (Window)wid;
				if (r.pvkCreateXlibSurfaceKHR(r.instance, &ci, nullptr, &surface) != VK_SUCCESS)
					return false;
			}
		#elif defined(OS_WINDOWS)
			if (!r.pvkCreateWin32SurfaceKHR)
				return false;
			VkWin32SurfaceCreateInfoKHR ci = {};
			ci.sType = VK_STRUCTURE_TYPE_WIN32_SURFACE_CREATE_INFO_KHR;
			ci.hinstance = GetModuleHandle(nullptr);
			ci.hwnd = (HWND)wid;
			if (r.pvkCreateWin32SurfaceKHR(r.instance, &ci, nullptr, &surface) != VK_SUCCESS)
				return false;
		#endif
			return surface != VK_NULL_HANDLE;
		}

		void DestroySwapchain()
		{
			VkRuntime& r = R();
			if (r.ready && r.device != VK_NULL_HANDLE)
				r.pvkDeviceWaitIdle(r.device);
			if (swapchain != VK_NULL_HANDLE)
			{
				r.pvkDestroySwapchainKHR(r.device, swapchain, nullptr);
				swapchain = VK_NULL_HANDLE;
			}
			images.clear();
		}

		bool EnsureSwapchain()
		{
			if (!EnsureSurface())
				return false;
			if (!widget || widget->width() <= 0 || widget->height() <= 0)
				return false;
			if (swapchain != VK_NULL_HANDLE && !dirty)
				return true;

			VkRuntime& r = R();
			VkSurfaceCapabilitiesKHR caps = {};
			if (r.pvkGetPhysicalDeviceSurfaceCapabilitiesKHR(r.physDev, surface, &caps) != VK_SUCCESS)
				return false;

			uint32_t w = caps.currentExtent.width;
			uint32_t h = caps.currentExtent.height;
			const double dpr = std::max(1.0, (double)widget->devicePixelRatioF());
			const int physW = (int)std::llround(widget->width() * dpr);
			const int physH = (int)std::llround(widget->height() * dpr);
			if (w == 0xFFFFFFFFu || w == 0)
				w = (uint32_t)std::clamp(physW, (int)caps.minImageExtent.width, (int)caps.maxImageExtent.width);
			if (h == 0xFFFFFFFFu || h == 0)
				h = (uint32_t)std::clamp(physH, (int)caps.minImageExtent.height, (int)caps.maxImageExtent.height);
			if (w == 0 || h == 0)
				return false;

			uint32_t fmtCount = 0;
			r.pvkGetPhysicalDeviceSurfaceFormatsKHR(r.physDev, surface, &fmtCount, nullptr);
			std::vector<VkSurfaceFormatKHR> fmts(fmtCount);
			if (fmtCount > 0)
				r.pvkGetPhysicalDeviceSurfaceFormatsKHR(r.physDev, surface, &fmtCount, fmts.data());

			VkSurfaceFormatKHR chosen = fmts.empty() ? VkSurfaceFormatKHR{ VK_FORMAT_B8G8R8A8_UNORM, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR } : fmts[0];
			for (const auto& sf : fmts)
			{
				if ((sf.format == VK_FORMAT_B8G8R8A8_UNORM || sf.format == VK_FORMAT_R8G8B8A8_UNORM) &&
					sf.colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR)
				{
					chosen = sf;
					break;
				}
			}

			VkPresentModeKHR pMode = VK_PRESENT_MODE_FIFO_KHR;
			uint32_t pmCount = 0;
			r.pvkGetPhysicalDeviceSurfacePresentModesKHR(r.physDev, surface, &pmCount, nullptr);
			std::vector<VkPresentModeKHR> pms(pmCount);
			if (pmCount > 0)
				r.pvkGetPhysicalDeviceSurfacePresentModesKHR(r.physDev, surface, &pmCount, pms.data());
			bool wantUnlim = (global::_app && global::_app->setting_fps_unlimited > 0);
			if (wantUnlim)
			{
				for (auto pm : pms)
				{
					if (pm == VK_PRESENT_MODE_IMMEDIATE_KHR) { pMode = pm; break; }
					if (pm == VK_PRESENT_MODE_MAILBOX_KHR) pMode = pm;
				}
			}

			uint32_t imgCount = std::max<uint32_t>(caps.minImageCount + 1, 2);
			if (caps.maxImageCount > 0 && imgCount > caps.maxImageCount)
				imgCount = caps.maxImageCount;

			VkSwapchainKHR oldSc = swapchain;
			if (oldSc != VK_NULL_HANDLE && r.device != VK_NULL_HANDLE)
				r.pvkDeviceWaitIdle(r.device);

			VkCompositeAlphaFlagBitsKHR compAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
			if (!(caps.supportedCompositeAlpha & VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR))
			{
				if (caps.supportedCompositeAlpha & VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR)
					compAlpha = VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR;
				else if (caps.supportedCompositeAlpha & VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR)
					compAlpha = VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR;
				else if (caps.supportedCompositeAlpha & VK_COMPOSITE_ALPHA_POST_MULTIPLIED_BIT_KHR)
					compAlpha = VK_COMPOSITE_ALPHA_POST_MULTIPLIED_BIT_KHR;
			}

			VkSwapchainCreateInfoKHR sci = {};
			sci.sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR;
			sci.surface = surface;
			sci.minImageCount = imgCount;
			sci.imageFormat = chosen.format;
			sci.imageColorSpace = chosen.colorSpace;
			sci.imageExtent = { w, h };
			sci.imageArrayLayers = 1;
			sci.imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
			sci.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
			sci.preTransform = caps.currentTransform;
			sci.compositeAlpha = compAlpha;
			sci.presentMode = pMode;
			sci.clipped = VK_TRUE;
			sci.oldSwapchain = oldSc;

			VkSwapchainKHR newSc = VK_NULL_HANDLE;
			VkResult res = r.pvkCreateSwapchainKHR(r.device, &sci, nullptr, &newSc);
			if (oldSc != VK_NULL_HANDLE)
				r.pvkDestroySwapchainKHR(r.device, oldSc, nullptr);
			if (res != VK_SUCCESS || newSc == VK_NULL_HANDLE)
			{
				swapchain = VK_NULL_HANDLE;
				return false;
			}

			swapchain = newSc;
			format = chosen.format;
			extent = { w, h };
			dirty = false;

			uint32_t actualImgs = 0;
			r.pvkGetSwapchainImagesKHR(r.device, swapchain, &actualImgs, nullptr);
			images.resize(actualImgs);
			if (actualImgs > 0)
				r.pvkGetSwapchainImagesKHR(r.device, swapchain, &actualImgs, images.data());

			if (imageAvailSem == VK_NULL_HANDLE)
			{
				VkSemaphoreCreateInfo sm = {};
				sm.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
				r.pvkCreateSemaphore(r.device, &sm, nullptr, &imageAvailSem);
				r.pvkCreateSemaphore(r.device, &sm, nullptr, &renderDoneSem);
			}
			return !images.empty();
		}
	};

	VulkanSwapchain::VulkanSwapchain(QWidget* targetWidget) : d(new Impl)
	{
		d->widget = targetWidget;
	}

	VulkanSwapchain::~VulkanSwapchain()
	{
		if (!d)
			return;
		VkRuntime& r = R();
		d->DestroySwapchain();
		if (r.ready && r.device != VK_NULL_HANDLE)
		{
			if (d->imageAvailSem != VK_NULL_HANDLE) r.pvkDestroySemaphore(r.device, d->imageAvailSem, nullptr);
			if (d->renderDoneSem != VK_NULL_HANDLE) r.pvkDestroySemaphore(r.device, d->renderDoneSem, nullptr);
		}
		if (r.ready && d->surface != VK_NULL_HANDLE && r.pvkDestroySurfaceKHR)
			r.pvkDestroySurfaceKHR(r.instance, d->surface, nullptr);
		delete d;
		d = nullptr;
	}

	void VulkanSwapchain::MarkDirty()
	{
		if (d)
			d->dirty = true;
	}

	void VulkanSwapchain::Present(FrameBuffer* srcFbo)
	{
		VkRuntime& r = R();
		if (!r.ready || !d || !srcFbo || !r.frameBuffers.contains(srcFbo))
		{
			SubmitFrameCommandBuffer();
			return;
		}
		if (!d->EnsureSwapchain())
		{
			SubmitFrameCommandBuffer();
			return;
		}

		VkFbResource* fbRes = r.frameBuffers[srcFbo];
		if (!fbRes || fbRes->color.image == VK_NULL_HANDLE)
		{
			SubmitFrameCommandBuffer();
			return;
		}

		EndRenderPassIfActive();

		uint32_t imgIdx = 0;
		VkResult acq = r.pvkAcquireNextImageKHR(r.device, d->swapchain, UINT64_MAX, d->imageAvailSem, VK_NULL_HANDLE, &imgIdx);
		if (acq == VK_ERROR_OUT_OF_DATE_KHR)
		{
			d->dirty = true;
			SubmitFrameCommandBuffer();
			return;
		}
		if (acq != VK_SUCCESS && acq != VK_SUBOPTIMAL_KHR)
		{
			SubmitFrameCommandBuffer();
			return;
		}
		if (acq == VK_SUBOPTIMAL_KHR)
			d->dirty = true;

		EnsureFrameCmdRecording();
		VkImage scImg = d->images[imgIdx];
		TransitionTexResource(fbRes->color, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
		CmdTransitionImage(r.frameCmd, scImg, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);

		VkImageBlit blit = {};
		blit.srcSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
		blit.srcOffsets[0] = { 0, 0, 0 };
		blit.srcOffsets[1] = { (int32_t)fbRes->color.width, (int32_t)fbRes->color.height, 1 };
		blit.dstSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
		blit.dstOffsets[0] = { 0, 0, 0 };
		blit.dstOffsets[1] = { (int32_t)d->extent.width, (int32_t)d->extent.height, 1 };
		const bool integerScale =
			(d->extent.width >= fbRes->color.width && d->extent.height >= fbRes->color.height &&
			 fbRes->color.width > 0 && fbRes->color.height > 0 &&
			 (d->extent.width % fbRes->color.width == 0) && (d->extent.height % fbRes->color.height == 0));
		r.pvkCmdBlitImage(r.frameCmd, fbRes->color.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, scImg, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &blit, integerScale ? VK_FILTER_NEAREST : VK_FILTER_LINEAR);

		CmdTransitionImage(r.frameCmd, scImg, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR);
		TransitionTexResource(fbRes->color, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);

		SubmitFrameCommandBuffer(d->imageAvailSem, d->renderDoneSem);

		VkPresentInfoKHR pi = {};
		pi.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR;
		pi.waitSemaphoreCount = 1;
		pi.pWaitSemaphores = &d->renderDoneSem;
		pi.swapchainCount = 1;
		pi.pSwapchains = &d->swapchain;
		pi.pImageIndices = &imgIdx;
		VkResult pres = r.pvkQueuePresentKHR(r.queue, &pi);
		if (pres == VK_ERROR_OUT_OF_DATE_KHR || pres == VK_SUBOPTIMAL_KHR)
			d->dirty = true;
	}

	// =========================================================================
	// VulkanContext Public Implementation
	// =========================================================================
	namespace VulkanContext
	{
		bool Init()
		{
			VkRuntime& r = R();
			if (r.ready)
				return true;

			QStringList cands;
		#ifdef OS_WINDOWS
			cands << QStringLiteral("vulkan-1.dll");
		#else
			cands << QStringLiteral("libvulkan.so.1") << QStringLiteral("libvulkan.so");
		#endif
			for (const QString& c : cands)
			{
				r.vkLib.setFileName(c);
				if (r.vkLib.load())
					break;
			}
			if (!r.vkLib.isLoaded())
			{
				WARNING("Vulkan: could not load Vulkan loader library");
				return false;
			}

			r.pvkGetInstanceProcAddr = reinterpret_cast<PFN_vkGetInstanceProcAddr>(r.vkLib.resolve("vkGetInstanceProcAddr"));
			r.pvkCreateInstance = r.pvkGetInstanceProcAddr
				? reinterpret_cast<PFN_vkCreateInstance>(r.pvkGetInstanceProcAddr(nullptr, "vkCreateInstance"))
				: reinterpret_cast<PFN_vkCreateInstance>(r.vkLib.resolve("vkCreateInstance"));
			if (!r.pvkGetInstanceProcAddr || !r.pvkCreateInstance)
			{
				WARNING("Vulkan: vkGetInstanceProcAddr / vkCreateInstance missing");
				r.vkLib.unload();
				return false;
			}

		#if !defined(OS_WINDOWS) && !defined(OS_MAC)
			r.useWayland = WaylandSupport::IsWaylandSession();
			if (r.useWayland)
			{
				r.wlDisplay = WaylandSupport::GetDisplay();
				if (!r.wlDisplay)
				{
					WARNING("Vulkan: could not acquire Wayland display for swapchain");
					r.vkLib.unload();
					return false;
				}
			}
			else
			{
				r.x11Lib.setFileName(QStringLiteral("libX11.so.6"));
				if (!r.x11Lib.load())
				{
					r.x11Lib.setFileName(QStringLiteral("libX11.so"));
					r.x11Lib.load();
				}
				if (r.x11Lib.isLoaded())
				{
					r.pXOpenDisplay = reinterpret_cast<VkRuntime::PFN_XOpenDisplay>(r.x11Lib.resolve("XOpenDisplay"));
					r.pXCloseDisplay = reinterpret_cast<VkRuntime::PFN_XCloseDisplay>(r.x11Lib.resolve("XCloseDisplay"));
					r.pXSync = reinterpret_cast<VkRuntime::PFN_XSync>(r.x11Lib.resolve("XSync"));
					if (r.pXOpenDisplay)
						r.x11Display = r.pXOpenDisplay(nullptr);
				}
				if (!r.x11Display)
				{
					WARNING("Vulkan: could not open X11 display for swapchain");
					r.vkLib.unload();
					return false;
				}
			}
		#endif

			std::vector<const char*> instExts = { VK_KHR_SURFACE_EXTENSION_NAME };
		#ifdef OS_WINDOWS
			instExts.push_back(VK_KHR_WIN32_SURFACE_EXTENSION_NAME);
		#else
			instExts.push_back(r.useWayland ? VK_KHR_WAYLAND_SURFACE_EXTENSION_NAME : VK_KHR_XLIB_SURFACE_EXTENSION_NAME);
		#endif

			VkApplicationInfo appInfo = {};
			appInfo.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
			appInfo.pApplicationName = "Mine-imator Legacy Reborn";
			appInfo.applicationVersion = 1;
			appInfo.pEngineName = "Mine-imator";
			appInfo.engineVersion = 1;
			appInfo.apiVersion = VK_API_VERSION_1_1;

			VkInstanceCreateInfo ici = {};
			ici.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
			ici.pApplicationInfo = &appInfo;
			ici.enabledExtensionCount = (uint32_t)instExts.size();
			ici.ppEnabledExtensionNames = instExts.data();

			if (r.pvkCreateInstance(&ici, nullptr, &r.instance) != VK_SUCCESS || !r.instance)
			{
				appInfo.apiVersion = VK_API_VERSION_1_0;
				if (r.pvkCreateInstance(&ici, nullptr, &r.instance) != VK_SUCCESS || !r.instance)
				{
					WARNING("Vulkan: vkCreateInstance failed");
					Shutdown();
					return false;
				}
			}

		#define VK_INST_PROC(fn) r.p##fn = reinterpret_cast<PFN_##fn>(r.pvkGetInstanceProcAddr(r.instance, #fn))
			VK_INST_PROC(vkDestroyInstance);
			VK_INST_PROC(vkEnumeratePhysicalDevices);
			VK_INST_PROC(vkGetPhysicalDeviceProperties);
			VK_INST_PROC(vkGetPhysicalDeviceMemoryProperties);
			VK_INST_PROC(vkGetPhysicalDeviceFormatProperties);
			VK_INST_PROC(vkGetPhysicalDeviceQueueFamilyProperties);
			VK_INST_PROC(vkGetPhysicalDeviceSurfaceSupportKHR);
			VK_INST_PROC(vkGetPhysicalDeviceSurfaceCapabilitiesKHR);
			VK_INST_PROC(vkGetPhysicalDeviceSurfaceFormatsKHR);
			VK_INST_PROC(vkGetPhysicalDeviceSurfacePresentModesKHR);
			VK_INST_PROC(vkDestroySurfaceKHR);
			VK_INST_PROC(vkCreateDevice);
			VK_INST_PROC(vkGetDeviceProcAddr);
		#if !defined(OS_WINDOWS) && !defined(OS_MAC)
			if (r.useWayland)
				r.pvkCreateWaylandSurfaceKHR = reinterpret_cast<PFN_vkCreateWaylandSurfaceKHR>(r.pvkGetInstanceProcAddr(r.instance, "vkCreateWaylandSurfaceKHR"));
			else
				r.pvkCreateXlibSurfaceKHR = reinterpret_cast<PFN_vkCreateXlibSurfaceKHR>(r.pvkGetInstanceProcAddr(r.instance, "vkCreateXlibSurfaceKHR"));
		#elif defined(OS_WINDOWS)
			VK_INST_PROC(vkCreateWin32SurfaceKHR);
		#endif
		#undef VK_INST_PROC

			uint32_t devCount = 0;
			r.pvkEnumeratePhysicalDevices(r.instance, &devCount, nullptr);
			if (devCount == 0)
			{
				WARNING("Vulkan: no physical devices found");
				Shutdown();
				return false;
			}
			std::vector<VkPhysicalDevice> devs(devCount);
			r.pvkEnumeratePhysicalDevices(r.instance, &devCount, devs.data());

			int bestScore = -1;
			for (VkPhysicalDevice pd : devs)
			{
				VkPhysicalDeviceProperties props = {};
				r.pvkGetPhysicalDeviceProperties(pd, &props);
				uint32_t qfCount = 0;
				r.pvkGetPhysicalDeviceQueueFamilyProperties(pd, &qfCount, nullptr);
				std::vector<VkQueueFamilyProperties> qfs(qfCount);
				r.pvkGetPhysicalDeviceQueueFamilyProperties(pd, &qfCount, qfs.data());
				for (uint32_t q = 0; q < qfCount; q++)
				{
					if (qfs[q].queueFlags & VK_QUEUE_GRAPHICS_BIT)
					{
						int score = (props.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU) ? 100 : 10;
						if (score > bestScore)
						{
							bestScore = score;
							r.physDev = pd;
							r.queueFamily = q;
							r.devProps = props;
						}
						break;
					}
				}
			}
			if (r.physDev == VK_NULL_HANDLE)
			{
				WARNING("Vulkan: no graphics queue family available");
				Shutdown();
				return false;
			}
			r.pvkGetPhysicalDeviceMemoryProperties(r.physDev, &r.memProps);
			r.minSsboAlign = std::max<uint64_t>(16, r.devProps.limits.minStorageBufferOffsetAlignment);

			float qPrio = 1.0f;
			VkDeviceQueueCreateInfo qci = {};
			qci.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
			qci.queueFamilyIndex = r.queueFamily;
			qci.queueCount = 1;
			qci.pQueuePriorities = &qPrio;

			const char* devExts[] = { VK_KHR_SWAPCHAIN_EXTENSION_NAME };
			VkDeviceCreateInfo dci = {};
			dci.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
			dci.queueCreateInfoCount = 1;
			dci.pQueueCreateInfos = &qci;
			dci.enabledExtensionCount = 1;
			dci.ppEnabledExtensionNames = devExts;

			if (r.pvkCreateDevice(r.physDev, &dci, nullptr, &r.device) != VK_SUCCESS || !r.device)
			{
				WARNING("Vulkan: vkCreateDevice failed");
				Shutdown();
				return false;
			}

		#define VK_DEV_PROC(fn) r.p##fn = reinterpret_cast<PFN_##fn>(r.pvkGetDeviceProcAddr(r.device, #fn))
			VK_DEV_PROC(vkDestroyDevice);
			VK_DEV_PROC(vkDeviceWaitIdle);
			VK_DEV_PROC(vkGetDeviceQueue);
			VK_DEV_PROC(vkCreateCommandPool);
			VK_DEV_PROC(vkDestroyCommandPool);
			VK_DEV_PROC(vkAllocateCommandBuffers);
			VK_DEV_PROC(vkFreeCommandBuffers);
			VK_DEV_PROC(vkBeginCommandBuffer);
			VK_DEV_PROC(vkEndCommandBuffer);
			VK_DEV_PROC(vkResetCommandBuffer);
			VK_DEV_PROC(vkQueueSubmit);
			VK_DEV_PROC(vkQueueWaitIdle);
			VK_DEV_PROC(vkCreateFence);
			VK_DEV_PROC(vkDestroyFence);
			VK_DEV_PROC(vkWaitForFences);
			VK_DEV_PROC(vkResetFences);
			VK_DEV_PROC(vkCreateSemaphore);
			VK_DEV_PROC(vkDestroySemaphore);
			VK_DEV_PROC(vkCreateBuffer);
			VK_DEV_PROC(vkDestroyBuffer);
			VK_DEV_PROC(vkGetBufferMemoryRequirements);
			VK_DEV_PROC(vkCreateImage);
			VK_DEV_PROC(vkDestroyImage);
			VK_DEV_PROC(vkGetImageMemoryRequirements);
			VK_DEV_PROC(vkAllocateMemory);
			VK_DEV_PROC(vkFreeMemory);
			VK_DEV_PROC(vkBindBufferMemory);
			VK_DEV_PROC(vkBindImageMemory);
			VK_DEV_PROC(vkMapMemory);
			VK_DEV_PROC(vkUnmapMemory);
			VK_DEV_PROC(vkCreateImageView);
			VK_DEV_PROC(vkDestroyImageView);
			VK_DEV_PROC(vkCreateSampler);
			VK_DEV_PROC(vkDestroySampler);
			VK_DEV_PROC(vkCreateShaderModule);
			VK_DEV_PROC(vkDestroyShaderModule);
			VK_DEV_PROC(vkCreateDescriptorSetLayout);
			VK_DEV_PROC(vkDestroyDescriptorSetLayout);
			VK_DEV_PROC(vkCreateDescriptorPool);
			VK_DEV_PROC(vkDestroyDescriptorPool);
			VK_DEV_PROC(vkResetDescriptorPool);
			VK_DEV_PROC(vkAllocateDescriptorSets);
			VK_DEV_PROC(vkUpdateDescriptorSets);
			VK_DEV_PROC(vkCreatePipelineLayout);
			VK_DEV_PROC(vkDestroyPipelineLayout);
			VK_DEV_PROC(vkCreateRenderPass);
			VK_DEV_PROC(vkDestroyRenderPass);
			VK_DEV_PROC(vkCreateFramebuffer);
			VK_DEV_PROC(vkDestroyFramebuffer);
			VK_DEV_PROC(vkCreateGraphicsPipelines);
			VK_DEV_PROC(vkDestroyPipeline);
			VK_DEV_PROC(vkCreateSwapchainKHR);
			VK_DEV_PROC(vkDestroySwapchainKHR);
			VK_DEV_PROC(vkGetSwapchainImagesKHR);
			VK_DEV_PROC(vkAcquireNextImageKHR);
			VK_DEV_PROC(vkQueuePresentKHR);
			VK_DEV_PROC(vkCmdPipelineBarrier);
			VK_DEV_PROC(vkCmdCopyBuffer);
			VK_DEV_PROC(vkCmdCopyBufferToImage);
			VK_DEV_PROC(vkCmdCopyImageToBuffer);
			VK_DEV_PROC(vkCmdBlitImage);
			VK_DEV_PROC(vkCmdBeginRenderPass);
			VK_DEV_PROC(vkCmdEndRenderPass);
			VK_DEV_PROC(vkCmdClearAttachments);
			VK_DEV_PROC(vkCmdSetViewport);
			VK_DEV_PROC(vkCmdSetScissor);
			VK_DEV_PROC(vkCmdBindPipeline);
			VK_DEV_PROC(vkCmdBindDescriptorSets);
			VK_DEV_PROC(vkCmdBindVertexBuffers);
			VK_DEV_PROC(vkCmdBindIndexBuffer);
			VK_DEV_PROC(vkCmdDrawIndexed);
		#undef VK_DEV_PROC

			r.pvkGetDeviceQueue(r.device, r.queueFamily, 0, &r.queue);

			// Probe depth-stencil & HDR formats supported on this physical device
			VkFormatProperties fp = {};
			r.pvkGetPhysicalDeviceFormatProperties(r.physDev, VK_FORMAT_D32_SFLOAT_S8_UINT, &fp);
			if (fp.optimalTilingFeatures & VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT)
				r.depthStencilFormat = VK_FORMAT_D32_SFLOAT_S8_UINT;
			else
				r.depthStencilFormat = VK_FORMAT_D24_UNORM_S8_UINT;

			r.pvkGetPhysicalDeviceFormatProperties(r.physDev, VK_FORMAT_R32G32B32A32_SFLOAT, &fp);
			const VkFormatFeatureFlags needHdr = VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT;
			if ((fp.optimalTilingFeatures & needHdr) == needHdr)
			{
				r.hdrColorFormat = VK_FORMAT_R32G32B32A32_SFLOAT;
				r.hdrUsesHalf = false;
			}
			else
			{
				r.hdrColorFormat = VK_FORMAT_R16G16B16A16_SFLOAT;
				r.hdrUsesHalf = true;
			}

			// Command pool, command buffer, fence
			VkCommandPoolCreateInfo cpi = {};
			cpi.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
			cpi.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
			cpi.queueFamilyIndex = r.queueFamily;
			if (r.pvkCreateCommandPool(r.device, &cpi, nullptr, &r.cmdPool) != VK_SUCCESS)
			{
				Shutdown();
				return false;
			}

			VkCommandBufferAllocateInfo cbai = {};
			cbai.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
			cbai.commandPool = r.cmdPool;
			cbai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
			cbai.commandBufferCount = 1;
			r.pvkAllocateCommandBuffers(r.device, &cbai, &r.frameCmd);

			VkFenceCreateInfo fci = {};
			fci.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
			fci.flags = VK_FENCE_CREATE_SIGNALED_BIT;
			r.pvkCreateFence(r.device, &fci, nullptr, &r.frameFence);

			// Ring buffer (32 MB coherent)
			if (!CreateRawBuffer(kRingCapacity,
				VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
				VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
				r.ringBuf, r.ringMem))
			{
				WARNING("Vulkan: failed to allocate streaming ring buffer");
				Shutdown();
				return false;
			}
			r.pvkMapMemory(r.device, r.ringMem, 0, kRingCapacity, 0, (void**)&r.ringMapped);

			// Universal descriptor set layout (binding 0 = _StaticUBO SSBO, binding 1 = _BatchSSBO SSBO, bindings 2..17 = 16 combined image samplers)
			std::vector<VkDescriptorSetLayoutBinding> bindings;
			VkDescriptorSetLayoutBinding b0 = {};
			b0.binding = 0;
			b0.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
			b0.descriptorCount = 1;
			b0.stageFlags = VK_SHADER_STAGE_ALL_GRAPHICS;
			bindings.push_back(b0);

			VkDescriptorSetLayoutBinding b1 = b0;
			b1.binding = 1;
			bindings.push_back(b1);

			for (uint32_t s = 0; s < kMaxSamplers; s++)
			{
				VkDescriptorSetLayoutBinding bs = {};
				bs.binding = 2 + s;
				bs.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
				bs.descriptorCount = 1;
				bs.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT | VK_SHADER_STAGE_VERTEX_BIT;
				bindings.push_back(bs);
			}

			VkDescriptorSetLayoutCreateInfo dsl = {};
			dsl.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
			dsl.bindingCount = (uint32_t)bindings.size();
			dsl.pBindings = bindings.data();
			r.pvkCreateDescriptorSetLayout(r.device, &dsl, nullptr, &r.descLayout);

			VkPipelineLayoutCreateInfo pli = {};
			pli.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
			pli.setLayoutCount = 1;
			pli.pSetLayouts = &r.descLayout;
			r.pvkCreatePipelineLayout(r.device, &pli, nullptr, &r.pipelineLayout);

			VkDescriptorPoolSize poolSizes[2] = {
				{ VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, kMaxDescriptorSets * 2 },
				{ VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, kMaxDescriptorSets * kMaxSamplers }
			};
			VkDescriptorPoolCreateInfo dpci = {};
			dpci.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
			dpci.maxSets = kMaxDescriptorSets;
			dpci.poolSizeCount = 2;
			dpci.pPoolSizes = poolSizes;
			r.pvkCreateDescriptorPool(r.device, &dpci, nullptr, &r.descPool);

			// 1x1 white dummy texture
			CreateRawImage(1, 1, 1, VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, VK_IMAGE_ASPECT_COLOR_BIT, r.dummyTex);
			uint32_t whitePx = 0xFFFFFFFFu;
			uint64_t upOff = AllocRingSlice(&whitePx, 4, 16);
			EnsureFrameCmdRecording();
			CmdTransitionImage(r.frameCmd, r.dummyTex.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
			VkBufferImageCopy bic = {};
			bic.bufferOffset = upOff;
			bic.imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
			bic.imageExtent = { 1, 1, 1 };
			r.pvkCmdCopyBufferToImage(r.frameCmd, r.ringBuf, r.dummyTex.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &bic);
			CmdTransitionImage(r.frameCmd, r.dummyTex.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
			r.dummyTex.layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
			SubmitFrameCommandBuffer();

			r.ready = true;
			QString devStr = QString::fromUtf8(r.devProps.deviceName).trimmed();
			uint32_t v = r.devProps.apiVersion;
			DEBUG(QString("Vulkan initialized: %1 (API %2.%3.%4)")
				.arg(devStr)
				.arg(VK_API_VERSION_MAJOR(v))
				.arg(VK_API_VERSION_MINOR(v))
				.arg(VK_API_VERSION_PATCH(v)));
			return true;
		}

		void Shutdown()
		{
			VkRuntime& r = R();
			if (r.device != VK_NULL_HANDLE)
			{
				if (r.pvkDeviceWaitIdle) r.pvkDeviceWaitIdle(r.device);
				RunDeferredCleanups();

				for (auto it = r.pipelineCache.begin(); it != r.pipelineCache.end(); ++it)
					r.pvkDestroyPipeline(r.device, it.value(), nullptr);
				r.pipelineCache.clear();

				for (auto it = r.framebufferCache.begin(); it != r.framebufferCache.end(); ++it)
					r.pvkDestroyFramebuffer(r.device, it.value(), nullptr);
				r.framebufferCache.clear();

				for (auto it = r.renderPassCache.begin(); it != r.renderPassCache.end(); ++it)
					r.pvkDestroyRenderPass(r.device, it.value(), nullptr);
				r.renderPassCache.clear();

				for (auto it = r.samplerCache.begin(); it != r.samplerCache.end(); ++it)
					r.pvkDestroySampler(r.device, it.value(), nullptr);
				r.samplerCache.clear();

				if (r.dummyTex.view) r.pvkDestroyImageView(r.device, r.dummyTex.view, nullptr);
				if (r.dummyTex.image) r.pvkDestroyImage(r.device, r.dummyTex.image, nullptr);
				if (r.dummyTex.memory) r.pvkFreeMemory(r.device, r.dummyTex.memory, nullptr);
				r.dummyTex = VkTexResource();

				if (r.descPool) { r.pvkDestroyDescriptorPool(r.device, r.descPool, nullptr); r.descPool = VK_NULL_HANDLE; }
				if (r.pipelineLayout) { r.pvkDestroyPipelineLayout(r.device, r.pipelineLayout, nullptr); r.pipelineLayout = VK_NULL_HANDLE; }
				if (r.descLayout) { r.pvkDestroyDescriptorSetLayout(r.device, r.descLayout, nullptr); r.descLayout = VK_NULL_HANDLE; }
				if (r.ringMapped) { r.pvkUnmapMemory(r.device, r.ringMem); r.ringMapped = nullptr; }
				if (r.ringBuf) { r.pvkDestroyBuffer(r.device, r.ringBuf, nullptr); r.ringBuf = VK_NULL_HANDLE; }
				if (r.ringMem) { r.pvkFreeMemory(r.device, r.ringMem, nullptr); r.ringMem = VK_NULL_HANDLE; }
				if (r.frameFence) { r.pvkDestroyFence(r.device, r.frameFence, nullptr); r.frameFence = VK_NULL_HANDLE; }
				if (r.cmdPool) { r.pvkDestroyCommandPool(r.device, r.cmdPool, nullptr); r.cmdPool = VK_NULL_HANDLE; }

				if (r.pvkDestroyDevice) r.pvkDestroyDevice(r.device, nullptr);
				r.device = VK_NULL_HANDLE;
			}
			if (r.instance != VK_NULL_HANDLE && r.pvkDestroyInstance)
			{
				r.pvkDestroyInstance(r.instance, nullptr);
				r.instance = VK_NULL_HANDLE;
			}
		#if !defined(OS_WINDOWS) && !defined(OS_MAC)
			r.useWayland = false;
			r.wlDisplay = nullptr;
			r.pvkCreateWaylandSurfaceKHR = nullptr;
			if (r.x11Display && r.pXCloseDisplay)
			{
				r.pXCloseDisplay(r.x11Display);
				r.x11Display = nullptr;
			}
			if (r.x11Lib.isLoaded())
				r.x11Lib.unload();
		#endif
			if (r.vkLib.isLoaded())
				r.vkLib.unload();
			r.ready = false;
		}

		bool IsReady() { return R().ready; }
		uintptr_t GetDeviceHandle() { return (uintptr_t)R().device; }
		IntType GetMaxSize() { return std::min<IntType>(16384, (IntType)R().devProps.limits.maxImageDimension2D); }
		void FlushAndWait() { SubmitFrameCommandBuffer(); }

		void* CreateShaderModule(const void* spvData, size_t spvBytes)
		{
			VkRuntime& r = R();
			if (!r.ready || !spvData || spvBytes < 4)
				return nullptr;
			VkShaderModuleCreateInfo ci = {};
			ci.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
			ci.codeSize = spvBytes;
			ci.pCode = reinterpret_cast<const uint32_t*>(spvData);
			VkShaderModule mod = VK_NULL_HANDLE;
			if (r.pvkCreateShaderModule(r.device, &ci, nullptr, &mod) != VK_SUCCESS)
				return nullptr;
			return (void*)mod;
		}

		void DestroyShaderModule(void* mod)
		{
			VkRuntime& r = R();
			if (!r.ready || !mod)
				return;
			VkShaderModule m = (VkShaderModule)mod;
			QVector<VkPipelineKey> dead;
			for (auto it = r.pipelineCache.constBegin(); it != r.pipelineCache.constEnd(); ++it)
			{
				if (it.key().vs == (uintptr_t)m || it.key().fs == (uintptr_t)m)
					dead.append(it.key());
			}
			for (const VkPipelineKey& k : dead)
			{
				VkPipeline p = r.pipelineCache.take(k);
				r.deferredCleanup.push_back([p]() { R().pvkDestroyPipeline(R().device, p, nullptr); });
			}
			r.deferredCleanup.push_back([m]() { R().pvkDestroyShaderModule(R().device, m, nullptr); });
		}

		IntType CreateTexture(const QImage& img)
		{
			VkRuntime& r = R();
			if (!r.ready || img.isNull() || img.width() <= 0 || img.height() <= 0)
				return 0;

			QImage rgba = (img.format() == QImage::Format_RGBA8888) ? img : img.convertToFormat(QImage::Format_RGBA8888);
			uint32_t w = (uint32_t)rgba.width();
			uint32_t h = (uint32_t)rgba.height();
			uint32_t mips = 1u + (uint32_t)std::floor(std::log2(std::max(w, h)));

			VkTexResource* tr = new VkTexResource;
			if (!CreateRawImage(w, h, mips, VK_FORMAT_R8G8B8A8_UNORM,
				VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
				VK_IMAGE_ASPECT_COLOR_BIT, *tr))
			{
				delete tr;
				return 0;
			}

			const uint64_t byteCount = (uint64_t)w * (uint64_t)h * 4ull;
			void* dstPtr = nullptr;
			bool directRing = (byteCount <= kRingCapacity / 4);
			VkBuffer srcBuf = VK_NULL_HANDLE;
			VkDeviceMemory srcMem = VK_NULL_HANDLE;
			uint64_t srcOff = 0;

			auto copyRows = [&](uchar* out) {
				uint32_t rowBytes = w * 4;
				for (uint32_t y = 0; y < h; y++)
					std::memcpy(out + y * rowBytes, rgba.constScanLine((int)y), rowBytes);
			};

			if (directRing)
			{
				srcOff = AllocRingSlice(nullptr, byteCount, 16, dstPtr);
				copyRows((uchar*)dstPtr);
				srcBuf = r.ringBuf;
			}
			else
			{
				if (!CreateRawBuffer(byteCount, VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
					VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, srcBuf, srcMem))
				{
					r.pvkDestroyImageView(r.device, tr->view, nullptr);
					r.pvkDestroyImage(r.device, tr->image, nullptr);
					r.pvkFreeMemory(r.device, tr->memory, nullptr);
					delete tr;
					return 0;
				}
				void* mp = nullptr;
				r.pvkMapMemory(r.device, srcMem, 0, byteCount, 0, &mp);
				copyRows((uchar*)mp);
				r.pvkUnmapMemory(r.device, srcMem);
			}

			EndRenderPassIfActive();
			EnsureFrameCmdRecording();
			CmdTransitionImage(r.frameCmd, tr->image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, mips, 0);

			VkBufferImageCopy bic = {};
			bic.bufferOffset = srcOff;
			bic.imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
			bic.imageExtent = { w, h, 1 };
			r.pvkCmdCopyBufferToImage(r.frameCmd, srcBuf, tr->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &bic);

			CmdTransitionImage(r.frameCmd, tr->image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, mips, 0);
			tr->layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

			if (!directRing)
			{
				r.deferredCleanup.push_back([srcBuf, srcMem]() {
					R().pvkDestroyBuffer(R().device, srcBuf, nullptr);
					R().pvkFreeMemory(R().device, srcMem, nullptr);
				});
			}

			IntType id = r.nextTexId++;
			r.textures[id] = tr;
			return id;
		}

		void DestroyTexture(IntType id)
		{
			VkRuntime& r = R();
			if (!r.ready || id <= 0 || !r.textures.contains(id))
				return;
			VkTexResource* tr = r.textures.take(id);
			if (!tr)
				return;
			if (tr->owned)
			{
				r.deferredCleanup.push_back([tr]() {
					VkRuntime& rt = R();
					if (tr->view) rt.pvkDestroyImageView(rt.device, tr->view, nullptr);
					if (tr->image) rt.pvkDestroyImage(rt.device, tr->image, nullptr);
					if (tr->memory) rt.pvkFreeMemory(rt.device, tr->memory, nullptr);
					delete tr;
				});
			}
			else
				delete tr;
		}

		void GenerateMipmaps(IntType id)
		{
			VkRuntime& r = R();
			if (!r.ready || id <= 0 || !r.textures.contains(id))
				return;
			VkTexResource* tr = r.textures[id];
			if (!tr || !tr->owned || tr->hasMips || tr->mipLevels <= 1)
				return;

			VkFormatProperties fp = {};
			r.pvkGetPhysicalDeviceFormatProperties(r.physDev, tr->format, &fp);
			if (!(fp.optimalTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT))
			{
				tr->hasMips = true;
				return;
			}

			EndRenderPassIfActive();
			EnsureFrameCmdRecording();

			CmdTransitionImage(r.frameCmd, tr->image, VK_IMAGE_ASPECT_COLOR_BIT, tr->layout, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, tr->mipLevels, 0);

			int32_t mw = (int32_t)tr->width;
			int32_t mh = (int32_t)tr->height;
			for (uint32_t i = 1; i < tr->mipLevels; i++)
			{
				CmdTransitionImage(r.frameCmd, tr->image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, 1, i - 1);

				VkImageBlit blit = {};
				blit.srcSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, i - 1, 0, 1 };
				blit.srcOffsets[1] = { mw, mh, 1 };
				blit.dstSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, i, 0, 1 };
				blit.dstOffsets[1] = { std::max(1, mw / 2), std::max(1, mh / 2), 1 };
				r.pvkCmdBlitImage(r.frameCmd, tr->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, tr->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &blit, VK_FILTER_LINEAR);

				CmdTransitionImage(r.frameCmd, tr->image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, 1, i - 1);
				mw = std::max(1, mw / 2);
				mh = std::max(1, mh / 2);
			}
			CmdTransitionImage(r.frameCmd, tr->image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, 1, tr->mipLevels - 1);
			tr->layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
			tr->hasMips = true;
		}

		void DestroyFrameBuffer(FrameBuffer* fb)
		{
			VkRuntime& r = R();
			if (!fb || !r.frameBuffers.contains(fb))
				return;

			if (r.activeFbo == fb)
			{
				EndRenderPassIfActive();
				r.activeFbo = nullptr;
			}
			for (int i = 0; i < 8; i++)
				if (r.mrtFbos[i] == fb)
					r.mrtFbos[i] = nullptr;

			VkFbResource* res = r.frameBuffers.take(fb);
			if (res->colorTexId > 0)
				r.textures.remove(res->colorTexId);

			InvalidateFramebuffersForViews(res->color.view, res->depth.view);
			r.deferredCleanup.push_back([res]() {
				VkRuntime& rt = R();
				if (res->color.view) rt.pvkDestroyImageView(rt.device, res->color.view, nullptr);
				if (res->color.image) rt.pvkDestroyImage(rt.device, res->color.image, nullptr);
				if (res->color.memory) rt.pvkFreeMemory(rt.device, res->color.memory, nullptr);
				if (res->depth.view) rt.pvkDestroyImageView(rt.device, res->depth.view, nullptr);
				if (res->depth.image) rt.pvkDestroyImage(rt.device, res->depth.image, nullptr);
				if (res->depth.memory) rt.pvkFreeMemory(rt.device, res->depth.memory, nullptr);
				delete res;
			});
		}

		void CreateFrameBuffer(FrameBuffer* fb, QSize size, bool depthBuffer, bool hdr)
		{
			VkRuntime& r = R();
			if (!r.ready || !fb)
				return;

			IntType maxS = GetMaxSize();
			QSize clamped(std::clamp(size.width(), 1, (int)maxS), std::clamp(size.height(), 1, (int)maxS));
			if (r.frameBuffers.contains(fb))
			{
				VkFbResource* cur = r.frameBuffers[fb];
				if (cur->size == clamped && cur->hasDepth == depthBuffer && cur->hdr == hdr)
					return;
				DestroyFrameBuffer(fb);
			}

			VkFbResource* res = new VkFbResource;
			res->size = clamped;
			res->hasDepth = depthBuffer;
			res->hdr = hdr;

			VkFormat colorFmt = hdr ? r.hdrColorFormat : VK_FORMAT_R8G8B8A8_UNORM;
			CreateRawImage((uint32_t)clamped.width(), (uint32_t)clamped.height(), 1, colorFmt,
				VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
				VK_IMAGE_ASPECT_COLOR_BIT, res->color);

			if (depthBuffer)
			{
				CreateRawImage((uint32_t)clamped.width(), (uint32_t)clamped.height(), 1, r.depthStencilFormat,
					VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
					VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT, res->depth);

				// Create depth-only view? Framebuffer attachment uses full depth+stencil view; for depth+stencil, imageView must include both depth&stencil when render pass uses both! Keep depth view with DEPTH|STENCIL as CreateRawImage does.
			}

			// Register non-owning alias pointing to the exact same VkTexResource so layout transitions stay in sync
			res->color.owned = false;
			res->colorTexId = r.nextTexId++;
			r.textures[res->colorTexId] = &res->color;
			r.frameBuffers[fb] = res;
		}

		IntType GetFrameBufferColorTexId(const FrameBuffer* fb)
		{
			VkRuntime& r = R();
			if (!fb || !r.frameBuffers.contains(fb))
				return 0;
			return r.frameBuffers[fb]->colorTexId;
		}

		bool BeginFrameBuffer(FrameBuffer* fb)
		{
			VkRuntime& r = R();
			if (!r.ready || !fb || !r.frameBuffers.contains(fb))
				return false;
			EndRenderPassIfActive();
			r.activeFbo = fb;
			for (int i = 0; i < 8; i++)
				r.mrtFbos[i] = nullptr;
			r.mrtFbos[0] = fb;
			r.mrtMaxIndex = 0;
			return true;
		}

		void EndFrameBuffer(FrameBuffer* fb)
		{
			VkRuntime& r = R();
			if (!r.ready)
				return;
			EndRenderPassIfActive();
			if (fb && r.frameBuffers.contains(fb))
			{
				VkFbResource* res = r.frameBuffers[fb];
				TransitionTexResource(res->color, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
			}
			if (r.activeFbo == fb)
				r.activeFbo = nullptr;
		}

		void SetMRTIndex(IntType index, FrameBuffer* fb)
		{
			VkRuntime& r = R();
			if (!r.ready || index < 0 || index >= 8)
				return;
			if (index == 0)
				return;
			EndRenderPassIfActive();
			r.mrtFbos[index] = fb;
			if (index > r.mrtMaxIndex)
				r.mrtMaxIndex = index;
		}

		void ResetMRT()
		{
			VkRuntime& r = R();
			if (!r.ready)
				return;
			EndRenderPassIfActive();
			for (IntType i = 1; i <= r.mrtMaxIndex && i < 8; i++)
			{
				if (r.mrtFbos[i] && r.frameBuffers.contains(r.mrtFbos[i]))
				{
					VkFbResource* res = r.frameBuffers[r.mrtFbos[i]];
					TransitionTexResource(res->color, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
				}
				r.mrtFbos[i] = nullptr;
			}
			r.mrtMaxIndex = 0;
		}

		static float HalfToFloat(uint16_t h)
		{
			uint32_t sign = (uint32_t)(h & 0x8000u) << 16;
			uint32_t exp = (h >> 10) & 0x1Fu;
			uint32_t mant = h & 0x03FFu;
			uint32_t bits = 0;
			if (exp == 0)
			{
				if (mant == 0) bits = sign;
				else
				{
					exp = 1;
					while ((mant & 0x0400u) == 0) { mant <<= 1; exp--; }
					mant &= 0x03FFu;
					bits = sign | ((exp + 112u) << 23) | (mant << 13);
				}
			}
			else if (exp == 31)
				bits = sign | 0x7F800000u | (mant << 13);
			else
				bits = sign | ((exp + 112u) << 23) | (mant << 13);
			float out;
			std::memcpy(&out, &bits, sizeof(out));
			return out;
		}

		void CopyFrameBufferData(FrameBuffer* fb, bool color, uchar* dst)
		{
			VkRuntime& r = R();
			if (!r.ready || !fb || !r.frameBuffers.contains(fb) || !dst)
				return;
			VkFbResource* res = r.frameBuffers[fb];
			if (!color && !res->hasDepth)
				return;

			VkTexResource& tex = color ? res->color : res->depth;
			VkImageAspectFlags aspect = color ? VK_IMAGE_ASPECT_COLOR_BIT : VK_IMAGE_ASPECT_DEPTH_BIT;
			VkImageLayout fullAspect = color ? VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL : VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
			VkImageAspectFlags fullAspectMask = color ? VK_IMAGE_ASPECT_COLOR_BIT : (VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT);

			uint32_t srcPixelBytes = 4;
			if (color && res->hdr)
				srcPixelBytes = r.hdrUsesHalf ? 8 : 16;
			uint64_t totalSrcBytes = (uint64_t)tex.width * (uint64_t)tex.height * srcPixelBytes;

			VkBuffer stageBuf = VK_NULL_HANDLE;
			VkDeviceMemory stageMem = VK_NULL_HANDLE;
			if (!CreateRawBuffer(totalSrcBytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT,
				VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, stageBuf, stageMem))
				return;

			EndRenderPassIfActive();
			EnsureFrameCmdRecording();

			VkImageLayout restoreLayout = tex.layout;
			if (restoreLayout == VK_IMAGE_LAYOUT_UNDEFINED)
				restoreLayout = fullAspect;
			CmdTransitionImage(r.frameCmd, tex.image, fullAspectMask, tex.layout, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);

			VkBufferImageCopy bic = {};
			bic.imageSubresource = { aspect, 0, 0, 1 };
			bic.imageExtent = { tex.width, tex.height, 1 };
			r.pvkCmdCopyImageToBuffer(r.frameCmd, tex.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, stageBuf, 1, &bic);

			CmdTransitionImage(r.frameCmd, tex.image, fullAspectMask, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, restoreLayout);
			tex.layout = restoreLayout;

			SubmitFrameCommandBuffer();

			void* mapped = nullptr;
			r.pvkMapMemory(r.device, stageMem, 0, totalSrcBytes, 0, &mapped);
			size_t count = (size_t)tex.width * (size_t)tex.height;
			if (color)
			{
				if (!res->hdr)
				{
					std::memcpy(dst, mapped, count * 4);
				}
				else if (!r.hdrUsesHalf)
				{
					std::memcpy(dst, mapped, count * 16);
				}
				else
				{
					const uint16_t* hptr = reinterpret_cast<const uint16_t*>(mapped);
					float* fdst = reinterpret_cast<float*>(dst);
					for (size_t i = 0; i < count * 4; i++)
						fdst[i] = HalfToFloat(hptr[i]);
				}
			}
			else
			{
				uint32_t* outD = reinterpret_cast<uint32_t*>(dst);
				if (r.depthStencilFormat == VK_FORMAT_D32_SFLOAT_S8_UINT)
				{
					const float* fsrc = reinterpret_cast<const float*>(mapped);
					for (size_t i = 0; i < count; i++)
					{
						uint32_t d24 = (uint32_t)std::clamp((double)fsrc[i] * 16777215.0, 0.0, 16777215.0);
						outD[i] = d24 << 8;
					}
				}
				else
				{
					const uint32_t* u32 = reinterpret_cast<const uint32_t*>(mapped);
					for (size_t i = 0; i < count; i++)
						outD[i] = (u32[i] & 0xFFFFFFu) << 8;
				}
			}
			r.pvkUnmapMemory(r.device, stageMem);
			r.pvkDestroyBuffer(r.device, stageBuf, nullptr);
			r.pvkFreeMemory(r.device, stageMem, nullptr);
		}

		void ClearColor(QColor color)
		{
			VkRuntime& r = R();
			if (!r.ready)
				return;
			BeginRenderPassIfNeeded();
			if (!r.renderPassActive)
				return;

			VkClearAttachment atts[8] = {};
			for (uint8_t i = 0; i < r.activeRpKey.colorCount; i++)
			{
				atts[i].aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
				atts[i].colorAttachment = i;
				atts[i].clearValue.color.float32[0] = (float)color.redF();
				atts[i].clearValue.color.float32[1] = (float)color.greenF();
				atts[i].clearValue.color.float32[2] = (float)color.blueF();
				atts[i].clearValue.color.float32[3] = (float)color.alphaF();
			}
			VkClearRect rect = {};
			rect.rect.offset = { 0, 0 };
			rect.rect.extent = { (uint32_t)r.activeExtent.width(), (uint32_t)r.activeExtent.height() };
			rect.layerCount = 1;
			r.pvkCmdClearAttachments(r.frameCmd, r.activeRpKey.colorCount, atts, 1, &rect);
		}

		void ClearDepth()
		{
			VkRuntime& r = R();
			if (!r.ready)
				return;
			BeginRenderPassIfNeeded();
			if (!r.renderPassActive || !r.activeRpKey.hasDepth)
				return;

			VkClearAttachment att = {};
			att.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
			att.clearValue.depthStencil.depth = 1.0f;
			VkClearRect rect = {};
			rect.rect.extent = { (uint32_t)r.activeExtent.width(), (uint32_t)r.activeExtent.height() };
			rect.layerCount = 1;
			r.pvkCmdClearAttachments(r.frameCmd, 1, &att, 1, &rect);
		}

		void ClearStencil()
		{
			VkRuntime& r = R();
			if (!r.ready)
				return;
			BeginRenderPassIfNeeded();
			if (!r.renderPassActive || !r.activeRpKey.hasDepth)
				return;

			VkClearAttachment att = {};
			att.aspectMask = VK_IMAGE_ASPECT_STENCIL_BIT;
			att.clearValue.depthStencil.stencil = 0;
			VkClearRect rect = {};
			rect.rect.extent = { (uint32_t)r.activeExtent.width(), (uint32_t)r.activeExtent.height() };
			rect.layerCount = 1;
			r.pvkCmdClearAttachments(r.frameCmd, 1, &att, 1, &rect);
		}

		void SetCulling(bool enabled) { R().culling = enabled; }
		void SetCullFrontFace(bool enabled) { R().cullFront = enabled; }
		void SetDepthTest(bool enabled) { R().depthTest = enabled; }
		void SetDepthWrite(bool enabled) { R().depthWrite = enabled; }
		void SetBlendingFuncs(IntType src, IntType dest, IntType alphasrc, IntType alphadest)
		{
			VkRuntime& r = R();
			r.blendSrc = src;
			r.blendDst = dest;
			r.blendAlphaSrc = alphasrc;
			r.blendAlphaDst = alphadest;
		}
		void SetColorMask(bool enabled) { R().colorWrite = enabled; }
		void SetStencilMode(int mode) { R().stencilMode = mode; }

		bool CreateMeshBuffers(VkMeshBuffers& mb, const void* vData, uint64_t vBytes, const void* iData, uint64_t iBytes)
		{
			VkRuntime& r = R();
			if (!r.ready || !vBytes || !iBytes)
				return false;

			DestroyMeshBuffers(mb);
			VkBuffer vb = VK_NULL_HANDLE, ib = VK_NULL_HANDLE;
			VkDeviceMemory vm = VK_NULL_HANDLE, im = VK_NULL_HANDLE;

			// Use HOST_VISIBLE | HOST_COHERENT directly for simplicity + fast UpdateVertexBuffer
			if (!CreateRawBuffer(vBytes, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT,
				VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, vb, vm))
				return false;
			if (!CreateRawBuffer(iBytes, VK_BUFFER_USAGE_INDEX_BUFFER_BIT,
				VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, ib, im))
			{
				r.pvkDestroyBuffer(r.device, vb, nullptr);
				r.pvkFreeMemory(r.device, vm, nullptr);
				return false;
			}

			void* vp = nullptr;
			r.pvkMapMemory(r.device, vm, 0, vBytes, 0, &vp);
			std::memcpy(vp, vData, (size_t)vBytes);
			r.pvkUnmapMemory(r.device, vm);

			void* ip = nullptr;
			r.pvkMapMemory(r.device, im, 0, iBytes, 0, &ip);
			std::memcpy(ip, iData, (size_t)iBytes);
			r.pvkUnmapMemory(r.device, im);

			mb.vertexBuffer = (void*)vb;
			mb.vertexMemory = (void*)vm;
			mb.vertexSize = vBytes;
			mb.indexBuffer = (void*)ib;
			mb.indexMemory = (void*)im;
			mb.indexSize = iBytes;
			return true;
		}

		bool UpdateMeshVertexBuffer(VkMeshBuffers& mb, const void* vData, uint64_t vBytes)
		{
			VkRuntime& r = R();
			if (!r.ready || !mb.vertexBuffer || !mb.vertexMemory || !vData || !vBytes)
				return false;
			uint64_t copyLen = std::min(vBytes, mb.vertexSize);
			void* vp = nullptr;
			r.pvkMapMemory(r.device, (VkDeviceMemory)mb.vertexMemory, 0, copyLen, 0, &vp);
			std::memcpy(vp, vData, (size_t)copyLen);
			r.pvkUnmapMemory(r.device, (VkDeviceMemory)mb.vertexMemory);
			return true;
		}

		void DestroyMeshBuffers(VkMeshBuffers& mb)
		{
			VkRuntime& r = R();
			VkBuffer vb = (VkBuffer)mb.vertexBuffer;
			VkDeviceMemory vm = (VkDeviceMemory)mb.vertexMemory;
			VkBuffer ib = (VkBuffer)mb.indexBuffer;
			VkDeviceMemory im = (VkDeviceMemory)mb.indexMemory;
			mb = VkMeshBuffers();
			if (!r.ready || (!vb && !ib))
				return;
			r.deferredCleanup.push_back([vb, vm, ib, im]() {
				VkRuntime& rt = R();
				if (vb) rt.pvkDestroyBuffer(rt.device, vb, nullptr);
				if (vm) rt.pvkFreeMemory(rt.device, vm, nullptr);
				if (ib) rt.pvkDestroyBuffer(rt.device, ib, nullptr);
				if (im) rt.pvkFreeMemory(rt.device, im, nullptr);
			});
		}

		void BindStaticBuffers(const VkMeshBuffers& mb)
		{
			VkRuntime& r = R();
			r.boundIsDynamic = false;
			r.boundStaticMesh = mb;
		}

		void BindDynamicBuffers(const void* vData, uint64_t vBytes, const void* iData, uint64_t iBytes)
		{
			VkRuntime& r = R();
			r.boundIsDynamic = true;
			// Flush if ring or descriptor pool can't fit upcoming dynamic buffers + uniforms in one go
			if (r.ringOffset + vBytes + iBytes + 512 * 1024 > kRingCapacity || r.descSetsUsed >= kMaxDescriptorSets - 4)
				SubmitFrameCommandBuffer();
			r.boundDynVbOffset = AllocRingSlice(vData, vBytes, 16);
			r.boundDynIbOffset = AllocRingSlice(iData, iBytes, 16);
		}

		void SubmitDraw(
			void* vsModule,
			void* fsModule,
			int vertexFormat,
			int renderMode,
			IntType numIndices,
			const void* staticUniformData,
			uint32_t staticUniformBytes,
			const void* batchUniformData,
			uint32_t batchUniformBytes,
			IntType numSamplers,
			const IntType* samplerTexIds,
			const BoolType* samplerFilters,
			const BoolType* samplerMipMaps,
			IntType lodBias)
		{
			VkRuntime& r = R();
			if (!r.ready || !vsModule || !fsModule || numIndices <= 0)
				return;

			// Ensure all sampled images are in SHADER_READ_ONLY_OPTIMAL BEFORE entering/resuming render pass
			VkImageView sampViews[kMaxSamplers] = {};
			VkSampler sampObjs[kMaxSamplers] = {};
			for (uint32_t s = 0; s < kMaxSamplers; s++)
			{
				VkTexResource* tr = &r.dummyTex;
				if ((IntType)s < numSamplers && samplerTexIds && samplerTexIds[s] > 0 && r.textures.contains(samplerTexIds[s]))
					tr = r.textures[samplerTexIds[s]];

				if (tr->layout != VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL)
				{
					// Never transition a texture currently bound as render target
					bool isBoundTarget = false;
					if (r.activeFbo && r.frameBuffers.contains(r.activeFbo))
					{
						VkFbResource* af = r.frameBuffers[r.activeFbo];
						if (af->color.image == tr->image) isBoundTarget = true;
					}
					for (IntType mi = 1; mi <= r.mrtMaxIndex && mi < 8; mi++)
					{
						if (r.mrtFbos[mi] && r.frameBuffers.contains(r.mrtFbos[mi]) && r.frameBuffers[r.mrtFbos[mi]]->color.image == tr->image)
							isBoundTarget = true;
					}
					if (isBoundTarget)
					{
						tr = &r.dummyTex;
					}
					else
					{
						EndRenderPassIfActive();
						TransitionTexResource(*tr, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
					}
				}
				sampViews[s] = tr->view;
				bool filt = ((IntType)s < numSamplers && samplerFilters) ? (bool)samplerFilters[s] : false;
				bool mip = ((IntType)s < numSamplers && samplerMipMaps && tr->hasMips) ? (bool)samplerMipMaps[s] : false;
				sampObjs[s] = GetOrCreateSampler(filt, mip, lodBias);
			}

			// Reserve ring space BEFORE beginning render pass (SubmitFrameCommandBuffer must not run if needed? Wait: if ring is almost full, flush before BeginRenderPassIfNeeded!)
			uint64_t statLen = std::max<uint64_t>(staticUniformBytes, 16);
			uint64_t batchLen = std::max<uint64_t>(batchUniformBytes, 16);
			if (r.ringOffset + statLen + batchLen + 1024 > kRingCapacity || r.descSetsUsed >= kMaxDescriptorSets - 2)
			{
				// NOTE: If dynamic buffers were just allocated on the previous BindDynamicBuffers call, we checked +512KB margin there!
				SubmitFrameCommandBuffer();
			}

			uint64_t statOff = AllocRingSlice(staticUniformData, staticUniformBytes, r.minSsboAlign);
			uint64_t batchOff = AllocRingSlice(batchUniformData, batchUniformBytes, r.minSsboAlign);

			VkDescriptorSetAllocateInfo dsai = {};
			dsai.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
			dsai.descriptorPool = r.descPool;
			dsai.descriptorSetCount = 1;
			dsai.pSetLayouts = &r.descLayout;
			VkDescriptorSet dset = VK_NULL_HANDLE;
			if (r.pvkAllocateDescriptorSets(r.device, &dsai, &dset) != VK_SUCCESS)
			{
				SubmitFrameCommandBuffer();
				if (r.pvkAllocateDescriptorSets(r.device, &dsai, &dset) != VK_SUCCESS)
					return;
				statOff = AllocRingSlice(staticUniformData, staticUniformBytes, r.minSsboAlign);
				batchOff = AllocRingSlice(batchUniformData, batchUniformBytes, r.minSsboAlign);
			}
			r.descSetsUsed++;

			VkDescriptorBufferInfo bufInfos[2] = {};
			bufInfos[0] = { r.ringBuf, statOff, statLen };
			bufInfos[1] = { r.ringBuf, batchOff, batchLen };

			VkDescriptorImageInfo imgInfos[kMaxSamplers] = {};
			VkWriteDescriptorSet writes[2 + kMaxSamplers] = {};
			writes[0].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
			writes[0].dstSet = dset;
			writes[0].dstBinding = 0;
			writes[0].descriptorCount = 1;
			writes[0].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
			writes[0].pBufferInfo = &bufInfos[0];

			writes[1] = writes[0];
			writes[1].dstBinding = 1;
			writes[1].pBufferInfo = &bufInfos[1];

			for (uint32_t s = 0; s < kMaxSamplers; s++)
			{
				imgInfos[s].sampler = sampObjs[s];
				imgInfos[s].imageView = sampViews[s];
				imgInfos[s].imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

				writes[2 + s].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
				writes[2 + s].dstSet = dset;
				writes[2 + s].dstBinding = 2 + s;
				writes[2 + s].descriptorCount = 1;
				writes[2 + s].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
				writes[2 + s].pImageInfo = &imgInfos[s];
			}
			r.pvkUpdateDescriptorSets(r.device, 2 + kMaxSamplers, writes, 0, nullptr);

			BeginRenderPassIfNeeded();
			if (!r.renderPassActive)
				return;

			VkPipelineKey pk = {};
			pk.vs = (uintptr_t)vsModule;
			pk.fs = (uintptr_t)fsModule;
			pk.renderPass = (uintptr_t)r.activeRenderPass;
			pk.vertexFormat = (uint8_t)vertexFormat;
			pk.renderMode = (uint8_t)renderMode;
			pk.colorCount = r.activeRpKey.colorCount;
			pk.cullMode = r.culling ? (r.cullFront ? 2 : 1) : 0;
			pk.depthTest = r.depthTest ? 1 : 0;
			pk.depthWrite = r.depthWrite ? 1 : 0;
			pk.colorWrite = r.colorWrite ? 1 : 0;
			pk.stencilMode = (uint8_t)r.stencilMode;
			pk.blendSrc = (uint8_t)r.blendSrc;
			pk.blendDst = (uint8_t)r.blendDst;
			pk.blendAlphaSrc = (uint8_t)r.blendAlphaSrc;
			pk.blendAlphaDst = (uint8_t)r.blendAlphaDst;

			VkPipeline pipe = GetOrCreatePipeline(pk);
			if (pipe == VK_NULL_HANDLE)
				return;

			r.pvkCmdBindPipeline(r.frameCmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe);
			r.pvkCmdBindDescriptorSets(r.frameCmd, VK_PIPELINE_BIND_POINT_GRAPHICS, r.pipelineLayout, 0, 1, &dset, 0, nullptr);

			if (r.boundIsDynamic)
			{
				VkDeviceSize off = r.boundDynVbOffset;
				r.pvkCmdBindVertexBuffers(r.frameCmd, 0, 1, &r.ringBuf, &off);
				r.pvkCmdBindIndexBuffer(r.frameCmd, r.ringBuf, r.boundDynIbOffset, VK_INDEX_TYPE_UINT32);
			}
			else
			{
				if (!r.boundStaticMesh.vertexBuffer || !r.boundStaticMesh.indexBuffer)
					return;
				VkBuffer vb = (VkBuffer)r.boundStaticMesh.vertexBuffer;
				VkBuffer ib = (VkBuffer)r.boundStaticMesh.indexBuffer;
				VkDeviceSize off = 0;
				r.pvkCmdBindVertexBuffers(r.frameCmd, 0, 1, &vb, &off);
				r.pvkCmdBindIndexBuffer(r.frameCmd, ib, 0, VK_INDEX_TYPE_UINT32);
			}

			r.pvkCmdDrawIndexed(r.frameCmd, (uint32_t)numIndices, 1, 0, 0, 0);
		}
	}
}
#else
namespace CppProject
{
	struct VulkanSwapchain::Impl {};

	VulkanSwapchain::VulkanSwapchain(QWidget*) {}
	VulkanSwapchain::~VulkanSwapchain() {}
	void VulkanSwapchain::MarkDirty() {}
	void VulkanSwapchain::Present(FrameBuffer*) {}

	namespace VulkanContext
	{
		bool Init() { return false; }
		void Shutdown() {}
		bool IsReady() { return false; }
		uintptr_t GetDeviceHandle() { return 0; }
		IntType GetMaxSize() { return 4096; }
		void FlushAndWait() {}
		void* CreateShaderModule(const void*, size_t) { return nullptr; }
		void DestroyShaderModule(void*) {}
		IntType CreateTexture(const QImage&) { return 0; }
		void DestroyTexture(IntType) {}
		void GenerateMipmaps(IntType) {}
		void CreateFrameBuffer(FrameBuffer*, QSize, bool, bool) {}
		void DestroyFrameBuffer(FrameBuffer*) {}
		IntType GetFrameBufferColorTexId(const FrameBuffer*) { return 0; }
		bool BeginFrameBuffer(FrameBuffer*) { return false; }
		void EndFrameBuffer(FrameBuffer*) {}
		void CopyFrameBufferData(FrameBuffer*, bool, uchar*) {}
		void SetMRTIndex(IntType, FrameBuffer*) {}
		void ResetMRT() {}
		void ClearColor(QColor) {}
		void ClearDepth() {}
		void SetCulling(bool) {}
		void SetCullFrontFace(bool) {}
		void SetDepthTest(bool) {}
		void SetDepthWrite(bool) {}
		void SetBlendingFuncs(IntType, IntType, IntType, IntType) {}
		void SetColorMask(bool) {}
		void SetStencilMode(int) {}
		void ClearStencil() {}
		bool CreateMeshBuffers(VkMeshBuffers&, const void*, uint64_t, const void*, uint64_t) { return false; }
		bool UpdateMeshVertexBuffer(VkMeshBuffers&, const void*, uint64_t) { return false; }
		void DestroyMeshBuffers(VkMeshBuffers&) {}
		void BindStaticBuffers(const VkMeshBuffers&) {}
		void BindDynamicBuffers(const void*, uint64_t, const void*, uint64_t) {}
		void SubmitDraw(void*, void*, int, int, IntType, const void*, uint32_t, const void*, uint32_t, IntType, const IntType*, const BoolType*, const BoolType*, IntType) {}
	}
}
#endif
