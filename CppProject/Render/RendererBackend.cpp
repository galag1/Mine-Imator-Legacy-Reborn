#include "RendererBackend.hpp"

#include "Generated/Scripts.hpp"

#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLibrary>
#include <QStringList>
#include <algorithm>
#include <cstdint>
#include <vector>

#if __has_include(<vulkan/vulkan.h>)
	#define VK_NO_PROTOTYPES
	#include <vulkan/vulkan.h>
	#define MI_HAS_VULKAN_HEADER 1
#else
	#define MI_HAS_VULKAN_HEADER 0
#endif

#ifndef VK_API_VERSION_MAJOR
	#define VK_API_VERSION_MAJOR(version) (((uint32_t)(version) >> 22) & 0x7FU)
	#define VK_API_VERSION_MINOR(version) (((uint32_t)(version) >> 12) & 0x3FFU)
	#define VK_API_VERSION_PATCH(version) ((uint32_t)(version) & 0xFFFU)
#endif

namespace CppProject
{
	namespace
	{
		struct RendererBackendState
		{
			IntType preferred = e_gfx_OPENGL;
			IntType active = e_gfx_OPENGL;
			bool initialized = false;
			bool vulkanHwAvailable = false;
			QString vulkanDeviceName;
			QString vulkanApiVersion;
		};

		RendererBackendState& GetRendererState()
		{
			static RendererBackendState s;
			return s;
		}

		IntType ClampBackend(IntType b)
		{
		#ifdef OS_WINDOWS
			if (b == e_gfx_DIRECTX11) return e_gfx_DIRECTX11;
			if (b == e_gfx_VULKAN) return e_gfx_VULKAN;
			return e_gfx_DIRECTX11;
		#else
			if (b == e_gfx_VULKAN) return e_gfx_VULKAN;
			return e_gfx_OPENGL;
		#endif
		}

		QString BackendDisplayName(IntType b)
		{
			switch (ClampBackend(b))
			{
				case e_gfx_DIRECTX11: return QStringLiteral("DirectX 11");
				case e_gfx_VULKAN:    return QStringLiteral("Vulkan (Experimental)");
				default:              return QStringLiteral("OpenGL");
			}
		}

	#if !MI_HAS_VULKAN_HEADER
		#ifdef _WIN32
			#define VKAPI_PTR __stdcall
		#else
			#define VKAPI_PTR
		#endif
		typedef void* VkInstance;
		typedef void* VkPhysicalDevice;
		typedef int32_t VkResult;
		typedef uint32_t VkFlags;
		struct VkApplicationInfo
		{
			int32_t sType;
			const void* pNext;
			const char* pApplicationName;
			uint32_t applicationVersion;
			const char* pEngineName;
			uint32_t engineVersion;
			uint32_t apiVersion;
		};
		struct VkInstanceCreateInfo
		{
			int32_t sType;
			const void* pNext;
			VkFlags flags;
			const VkApplicationInfo* pApplicationInfo;
			uint32_t enabledLayerCount;
			const char* const* ppEnabledLayerNames;
			uint32_t enabledExtensionCount;
			const char* const* ppEnabledExtensionNames;
		};
		struct VkPhysicalDeviceProperties
		{
			uint32_t apiVersion;
			uint32_t driverVersion;
			uint32_t vendorID;
			uint32_t deviceID;
			uint32_t deviceType;
			char deviceName[256];
			uint8_t pipelineCacheUUID[16];
			uint8_t padding[2048];
		};
		typedef void (VKAPI_PTR* PFN_vkVoidFunction)(void);
		typedef PFN_vkVoidFunction (VKAPI_PTR* PFN_vkGetInstanceProcAddr)(VkInstance, const char*);
		typedef VkResult (VKAPI_PTR* PFN_vkEnumerateInstanceVersion)(uint32_t*);
		typedef VkResult (VKAPI_PTR* PFN_vkCreateInstance)(const VkInstanceCreateInfo*, const void*, VkInstance*);
		typedef void (VKAPI_PTR* PFN_vkDestroyInstance)(VkInstance, const void*);
		typedef VkResult (VKAPI_PTR* PFN_vkEnumeratePhysicalDevices)(VkInstance, uint32_t*, VkPhysicalDevice*);
		typedef void (VKAPI_PTR* PFN_vkGetPhysicalDeviceProperties)(VkPhysicalDevice, VkPhysicalDeviceProperties*);
		static constexpr int32_t VK_STRUCTURE_TYPE_APPLICATION_INFO = 0;
		static constexpr int32_t VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO = 1;
		static constexpr VkResult VK_SUCCESS = 0;
		static constexpr uint32_t VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU = 2;
		static constexpr uint32_t VK_API_VERSION_1_0 = (1u << 22);
		static inline uint32_t VK_API_VERSION_MAJOR(uint32_t v) { return v >> 22; }
		static inline uint32_t VK_API_VERSION_MINOR(uint32_t v) { return (v >> 12) & 0x3FFu; }
		static inline uint32_t VK_API_VERSION_PATCH(uint32_t v) { return v & 0xFFFu; }
	#endif

		void ProbeVulkanHardware(RendererBackendState& st)
		{
			st.vulkanHwAvailable = false;
			st.vulkanDeviceName.clear();
			st.vulkanApiVersion.clear();

			QStringList candidates;
		#ifdef OS_WINDOWS
			candidates << QStringLiteral("vulkan-1.dll");
		#elif defined(OS_MAC)
			candidates << QStringLiteral("libMoltenVK.dylib") << QStringLiteral("libvulkan.1.dylib");
		#else
			candidates << QStringLiteral("libvulkan.so.1") << QStringLiteral("libvulkan.so");
		#endif

			QLibrary vkLib;
			for (const QString& cand : candidates)
			{
				vkLib.setFileName(cand);
				if (vkLib.load())
					break;
			}
			if (!vkLib.isLoaded())
				return;

			auto pGetInstProc = reinterpret_cast<PFN_vkGetInstanceProcAddr>(vkLib.resolve("vkGetInstanceProcAddr"));
			auto pCreateInstance = pGetInstProc
				? reinterpret_cast<PFN_vkCreateInstance>(pGetInstProc(nullptr, "vkCreateInstance"))
				: reinterpret_cast<PFN_vkCreateInstance>(vkLib.resolve("vkCreateInstance"));
			auto pEnumInstVer = pGetInstProc
				? reinterpret_cast<PFN_vkEnumerateInstanceVersion>(pGetInstProc(nullptr, "vkEnumerateInstanceVersion"))
				: reinterpret_cast<PFN_vkEnumerateInstanceVersion>(vkLib.resolve("vkEnumerateInstanceVersion"));

			if (!pGetInstProc || !pCreateInstance)
			{
				vkLib.unload();
				return;
			}

			uint32_t instVer = VK_API_VERSION_1_0;
			if (pEnumInstVer)
				pEnumInstVer(&instVer);

			VkApplicationInfo appInfo = {};
			appInfo.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
			appInfo.pApplicationName = "Mine-imator Legacy Reborn";
			appInfo.applicationVersion = 1;
			appInfo.pEngineName = "Mine-imator";
			appInfo.engineVersion = 1;
			appInfo.apiVersion = VK_API_VERSION_1_0;

			VkInstanceCreateInfo createInfo = {};
			createInfo.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
			createInfo.pApplicationInfo = &appInfo;

			VkInstance instance = nullptr;
			if (pCreateInstance(&createInfo, nullptr, &instance) != VK_SUCCESS || !instance)
			{
				vkLib.unload();
				return;
			}

			auto pDestroyInstance = reinterpret_cast<PFN_vkDestroyInstance>(pGetInstProc(instance, "vkDestroyInstance"));
			auto pEnumDevices = reinterpret_cast<PFN_vkEnumeratePhysicalDevices>(pGetInstProc(instance, "vkEnumeratePhysicalDevices"));
			auto pGetProps = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties>(pGetInstProc(instance, "vkGetPhysicalDeviceProperties"));

			if (pEnumDevices && pGetProps)
			{
				uint32_t devCount = 0;
				if (pEnumDevices(instance, &devCount, nullptr) == VK_SUCCESS && devCount > 0)
				{
					std::vector<VkPhysicalDevice> devs(devCount);
					if (pEnumDevices(instance, &devCount, devs.data()) == VK_SUCCESS && devCount > 0)
					{
						VkPhysicalDeviceProperties bestProps = {};
						bool hasAny = false;
						for (uint32_t i = 0; i < devCount; i++)
						{
							VkPhysicalDeviceProperties props = {};
							pGetProps(devs[i], &props);
							if (!hasAny || props.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU)
							{
								bestProps = props;
								hasAny = true;
								if (props.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU)
									break;
							}
						}
						if (hasAny)
						{
							st.vulkanHwAvailable = true;
							st.vulkanDeviceName = QString::fromUtf8(bestProps.deviceName).trimmed();
							uint32_t v = std::min(instVer, bestProps.apiVersion);
							st.vulkanApiVersion = QString("%1.%2.%3")
								.arg(VK_API_VERSION_MAJOR(v))
								.arg(VK_API_VERSION_MINOR(v))
								.arg(VK_API_VERSION_PATCH(v));
						}
					}
				}
			}

			if (pDestroyInstance)
				pDestroyInstance(instance, nullptr);
			vkLib.unload();
		}

		void LoadEarlyPreferenceFromJson(RendererBackendState& st, const QString& userDir)
		{
			st.preferred = renderer_backend_default();
			QFile f(userDir + QStringLiteral("settings.midata"));
			if (!f.open(QIODevice::ReadOnly))
				return;
			QJsonParseError err;
			QJsonDocument doc = QJsonDocument::fromJson(f.readAll(), &err);
			if (err.error != QJsonParseError::NoError || !doc.isObject())
				return;
			QJsonObject root = doc.object();
			QJsonObject prog = root.value(QStringLiteral("program")).toObject();
			if (!prog.contains(QStringLiteral("graphics_backend")))
				return;
			QJsonValue val = prog.value(QStringLiteral("graphics_backend"));
			if (val.isString())
				st.preferred = renderer_backend_from_name(StringType(val.toString()));
			else if (val.isDouble())
				st.preferred = ClampBackend((IntType)val.toInt());
		}
	}

	IntType renderer_backend_default()
	{
	#if API_D3D11
		return e_gfx_DIRECTX11;
	#else
		return e_gfx_OPENGL;
	#endif
	}

	void renderer_backend_init_startup(const QString& userDir)
	{
		RendererBackendState& st = GetRendererState();
		if (st.initialized)
			return;
		st.initialized = true;
		st.active = renderer_backend_default();

		LoadEarlyPreferenceFromJson(st, userDir);
		ProbeVulkanHardware(st);

		DEBUG("Renderer preference: " + BackendDisplayName(st.preferred) + " (default: " + BackendDisplayName(st.active) + ")");
		if (st.vulkanHwAvailable)
			DEBUG("Vulkan hardware: " + st.vulkanDeviceName + " (Vulkan " + st.vulkanApiVersion + ")");
		else
			DEBUG("Vulkan hardware: not detected");
	}

	IntType renderer_backend_get_preferred()
	{
		return GetRendererState().preferred;
	}

	void renderer_backend_set_preferred(IntType backend)
	{
		GetRendererState().preferred = ClampBackend(backend);
	}

	IntType renderer_backend_get_active()
	{
		return GetRendererState().active;
	}

	void renderer_backend_set_active(IntType backend)
	{
		GetRendererState().active = ClampBackend(backend);
	}

	BoolType renderer_backend_wants_vulkan()
	{
		const RendererBackendState& st = GetRendererState();
		return (st.preferred == e_gfx_VULKAN && st.vulkanHwAvailable);
	}

	BoolType renderer_backend_is_vulkan_active()
	{
		return (GetRendererState().active == e_gfx_VULKAN);
	}

	StringType renderer_backend_name(IntType backend)
	{
		switch (ClampBackend(backend))
		{
			case e_gfx_DIRECTX11: return StringType("directx11");
			case e_gfx_VULKAN:    return StringType("vulkan");
			default:              return StringType("opengl");
		}
	}

	IntType renderer_backend_from_name(const StringType& name)
	{
		QString s = name.QStr().trimmed().toLower();
		if (s == QStringLiteral("directx11") || s == QStringLiteral("dx11") || s == QStringLiteral("d3d11") || s == QStringLiteral("1"))
			return e_gfx_DIRECTX11;
		if (s == QStringLiteral("vulkan") || s == QStringLiteral("vk") || s == QStringLiteral("2"))
			return e_gfx_VULKAN;
		if (s == QStringLiteral("opengl") || s == QStringLiteral("gl") || s == QStringLiteral("0"))
			return e_gfx_OPENGL;
		return renderer_backend_default();
	}

	BoolType renderer_backend_is_vulkan_hw_available()
	{
		return GetRendererState().vulkanHwAvailable;
	}

	StringType renderer_backend_get_status_text()
	{
		const RendererBackendState& st = GetRendererState();
		const IntType active = renderer_backend_get_active();
		const IntType pref = st.preferred;

		QStringList parts;
		parts << (QStringLiteral("Active renderer: ") + BackendDisplayName(active));
		if (st.vulkanHwAvailable)
			parts << QString("Vulkan GPU: %1 (%2)").arg(st.vulkanDeviceName, st.vulkanApiVersion);
		else
			parts << QStringLiteral("Vulkan GPU: not detected");

		if (pref != active && pref == e_gfx_VULKAN && !st.vulkanHwAvailable)
			parts << QString("No Vulkan GPU detected; keeping %1.").arg(BackendDisplayName(active));

		return StringType(parts.join(QStringLiteral(" | ")));
	}

	void action_setting_graphics_backend(ScopeAny self, VarType val)
	{
		const IntType prev = renderer_backend_get_preferred();
		const IntType next = ClampBackend(val.ToInt());
		renderer_backend_set_preferred(next);
		if (next != prev && next != renderer_backend_get_active())
		{
			ScopeAny appScope = (global::_app) ? ScopeAny(global::_app->id) : self;
			if (next == e_gfx_VULKAN && !renderer_backend_is_vulkan_hw_available())
				toast_new(appScope, e_toast_WARNING, StringType(QString("No Vulkan GPU detected; keeping %1.").arg(BackendDisplayName(renderer_backend_get_active()))));
			else
				toast_new(appScope, e_toast_INFO, text_get({ /*"alertrestartprogram"*/ STR(29) }));
		}
	}
}
