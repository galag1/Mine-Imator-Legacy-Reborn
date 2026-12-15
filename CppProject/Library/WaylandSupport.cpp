#include "WaylandSupport.hpp"

#include <QByteArray>
#include <QGuiApplication>
#include <QLibrary>
#include <QWidget>
#include <QWindow>
#include <cstdint>
#include <cstring>

#if !defined(OS_WINDOWS) && !defined(OS_MAC) && !defined(OS_ANDROID)
	#include <dlfcn.h>
	#if __has_include(<qpa/qplatformnativeinterface.h>)
		#include <qpa/qplatformnativeinterface.h>
		#define MI_HAS_QT_PNI_HEADER 1
	#else
		#define MI_HAS_QT_PNI_HEADER 0
	#endif
#endif

namespace CppProject
{
	namespace WaylandSupport
	{
	#if defined(OS_WINDOWS) || defined(OS_MAC) || defined(OS_ANDROID)
		void ConfigurePlatformEnv() {}
		bool IsWaylandSession() { return false; }
		void* GetDisplay() { return nullptr; }
		void* GetSurface(QWidget*) { return nullptr; }
		bool LockPointer(QWidget*) { return false; }
		void UnlockPointer(QWidget*, double, double) {}
		bool IsPointerLocked(QWidget*) { return false; }
		bool ConsumeRelativeDelta(double& outDx, double& outDy) { outDx = 0.0; outDy = 0.0; return false; }
		void Shutdown() {}
	#else
		namespace
		{
			struct MiWlProxy;
			struct MiWlInterface;
			struct MiWlMessage
			{
				const char* name;
				const char* signature;
				const MiWlInterface** types;
			};
			struct MiWlInterface
			{
				const char* name;
				int version;
				int method_count;
				const MiWlMessage* methods;
				int event_count;
				const MiWlMessage* events;
			};

			typedef MiWlProxy* (*PFN_wl_proxy_marshal_constructor)(MiWlProxy*, uint32_t, const MiWlInterface*, ...);
			typedef MiWlProxy* (*PFN_wl_proxy_marshal_constructor_versioned)(MiWlProxy*, uint32_t, const MiWlInterface*, uint32_t, ...);
			typedef void (*PFN_wl_proxy_marshal)(MiWlProxy*, uint32_t, ...);
			typedef int (*PFN_wl_proxy_add_listener)(MiWlProxy*, void (**)(void), void*);
			typedef void (*PFN_wl_proxy_destroy)(MiWlProxy*);
			typedef int (*PFN_wl_display_roundtrip)(void*);
			typedef int (*PFN_wl_display_flush)(void*);

			struct WaylandState
			{
				bool probed = false;
				bool wlLibReady = false;
				QLibrary wlLib;

				PFN_wl_proxy_marshal_constructor pMarshalCtor = nullptr;
				PFN_wl_proxy_marshal_constructor_versioned pMarshalCtorVer = nullptr;
				PFN_wl_proxy_marshal pMarshal = nullptr;
				PFN_wl_proxy_add_listener pAddListener = nullptr;
				PFN_wl_proxy_destroy pDestroy = nullptr;
				PFN_wl_display_roundtrip pRoundtrip = nullptr;
				PFN_wl_display_flush pFlush = nullptr;

				const MiWlInterface* ifaceRegistry = nullptr;
				const MiWlInterface* ifaceSurface = nullptr;
				const MiWlInterface* ifacePointer = nullptr;
				const MiWlInterface* ifaceRegion = nullptr;

				void* display = nullptr;
				MiWlProxy* registry = nullptr;
				MiWlProxy* relMgr = nullptr;
				MiWlProxy* constraints = nullptr;

				QWidget* lockedWidget = nullptr;
				void* lockedSurface = nullptr;
				MiWlProxy* lockedPointer = nullptr;
				MiWlProxy* relPointer = nullptr;
				MiWlProxy* ownedSeatPointer = nullptr;
				bool lockActive = false;
				bool lockConfirmed = false;
				double relAccumX = 0.0;
				double relAccumY = 0.0;
			};

			WaylandState& State()
			{
				static WaylandState s;
				return s;
			}

			// Minimal stable protocol descriptors for relative-pointer-unstable-v1 & pointer-constraints-unstable-v1
			static const MiWlInterface* kNullTypes6[6] = { nullptr, nullptr, nullptr, nullptr, nullptr, nullptr };
			static const MiWlMessage kRelPointerReqs[1] = { { "destroy", "", kNullTypes6 } };
			static const MiWlMessage kRelPointerEvents[1] = { { "relative_motion", "uuffff", kNullTypes6 } };
			static const MiWlInterface kZwpRelativePointerV1Iface = {
				"zwp_relative_pointer_v1", 1, 1, kRelPointerReqs, 1, kRelPointerEvents
			};

			static const MiWlInterface* kRelMgrGetTypes[2] = { &kZwpRelativePointerV1Iface, nullptr };
			static const MiWlMessage kRelMgrReqs[2] = {
				{ "destroy", "", kNullTypes6 },
				{ "get_relative_pointer", "no", kRelMgrGetTypes }
			};
			static const MiWlInterface kZwpRelativePointerMgrV1Iface = {
				"zwp_relative_pointer_manager_v1", 1, 2, kRelMgrReqs, 0, nullptr
			};

			static const MiWlInterface* kLockedSetRegionTypes[1] = { nullptr };
			static const MiWlMessage kLockedPointerReqs[3] = {
				{ "destroy", "", kNullTypes6 },
				{ "set_cursor_position_hint", "ff", kNullTypes6 },
				{ "set_region", "?o", kLockedSetRegionTypes }
			};
			static const MiWlMessage kLockedPointerEvents[2] = {
				{ "locked", "", kNullTypes6 },
				{ "unlocked", "", kNullTypes6 }
			};
			static const MiWlInterface kZwpLockedPointerV1Iface = {
				"zwp_locked_pointer_v1", 1, 3, kLockedPointerReqs, 2, kLockedPointerEvents
			};

			static const MiWlInterface* kLockPointerTypes[5] = { &kZwpLockedPointerV1Iface, nullptr, nullptr, nullptr, nullptr };
			static const MiWlInterface* kConfinePointerTypes[5] = { nullptr, nullptr, nullptr, nullptr, nullptr };
			static const MiWlMessage kConstraintsReqs[3] = {
				{ "destroy", "", kNullTypes6 },
				{ "lock_pointer", "noo?ou", kLockPointerTypes },
				{ "confine_pointer", "noo?ou", kConfinePointerTypes }
			};
			static const MiWlInterface kZwpPointerConstraintsV1Iface = {
				"zwp_pointer_constraints_v1", 1, 3, kConstraintsReqs, 0, nullptr
			};

			static void* GetQtWaylandClientHandle()
			{
				static void* handle = []() -> void* {
					// Qt loads the Wayland platform plugin with RTLD_LOCAL, so open the already-loaded libQt5WaylandClient handle directly
					void* h = dlopen("libQt5WaylandClient.so.5", RTLD_LAZY | RTLD_NOLOAD);
					if (!h)
						h = dlopen("libQt5WaylandClient.so", RTLD_LAZY | RTLD_NOLOAD);
					if (!h)
						h = dlopen("libQt5WaylandClient.so.5", RTLD_LAZY | RTLD_LOCAL);
					return h ? h : RTLD_DEFAULT;
				}();
				return handle;
			}

			static void* QueryWaylandIntegrationResource(const char* key)
			{
				if (!qGuiApp)
					return nullptr;
				QPlatformNativeInterface* pni = QGuiApplication::platformNativeInterface();
				if (!pni)
					return nullptr;
				QByteArray ba(key);
			#if MI_HAS_QT_PNI_HEADER
				return pni->nativeResourceForIntegration(ba);
			#else
				typedef void* (*PFN_NativeResInt)(void*, const QByteArray&);
				static PFN_NativeResInt fn = reinterpret_cast<PFN_NativeResInt>(
					dlsym(GetQtWaylandClientHandle(), "_ZN15QtWaylandClient23QWaylandNativeInterface28nativeResourceForIntegrationERK10QByteArray"));
				return fn ? fn(pni, ba) : nullptr;
			#endif
			}

			static void* QueryWaylandWindowResource(const char* key, QWindow* win)
			{
				if (!qGuiApp || !win)
					return nullptr;
				QPlatformNativeInterface* pni = QGuiApplication::platformNativeInterface();
				if (!pni)
					return nullptr;
				QByteArray ba(key);
			#if MI_HAS_QT_PNI_HEADER
				return pni->nativeResourceForWindow(ba, win);
			#else
				typedef void* (*PFN_NativeResWin)(void*, const QByteArray&, QWindow*);
				static PFN_NativeResWin fn = reinterpret_cast<PFN_NativeResWin>(
					dlsym(GetQtWaylandClientHandle(), "_ZN15QtWaylandClient23QWaylandNativeInterface23nativeResourceForWindowERK10QByteArrayP7QWindow"));
				return fn ? fn(pni, ba, win) : nullptr;
			#endif
			}

			static void OnRegistryGlobal(void* data, MiWlProxy* registry, uint32_t name, const char* interfaceName, uint32_t version)
			{
				WaylandState* st = static_cast<WaylandState*>(data);
				if (!st || !interfaceName || !st->pMarshalCtorVer)
					return;
				if (!st->relMgr && std::strcmp(interfaceName, "zwp_relative_pointer_manager_v1") == 0)
				{
					uint32_t bindVer = (version >= 1) ? 1u : version;
					st->relMgr = st->pMarshalCtorVer(registry, 0 /* WL_REGISTRY_BIND */, &kZwpRelativePointerMgrV1Iface, bindVer,
						name, kZwpRelativePointerMgrV1Iface.name, bindVer, nullptr);
				}
				else if (!st->constraints && std::strcmp(interfaceName, "zwp_pointer_constraints_v1") == 0)
				{
					uint32_t bindVer = (version >= 1) ? 1u : version;
					st->constraints = st->pMarshalCtorVer(registry, 0 /* WL_REGISTRY_BIND */, &kZwpPointerConstraintsV1Iface, bindVer,
						name, kZwpPointerConstraintsV1Iface.name, bindVer, nullptr);
				}
			}

			static void OnRegistryGlobalRemove(void*, MiWlProxy*, uint32_t) {}

			struct RegistryListener
			{
				void (*global)(void*, MiWlProxy*, uint32_t, const char*, uint32_t);
				void (*global_remove)(void*, MiWlProxy*, uint32_t);
			};
			static const RegistryListener kRegistryListener = { OnRegistryGlobal, OnRegistryGlobalRemove };

			static void OnRelativeMotion(void* data, MiWlProxy*, uint32_t, uint32_t, int32_t dx, int32_t dy, int32_t, int32_t)
			{
				WaylandState* st = static_cast<WaylandState*>(data);
				if (!st || !st->lockActive)
					return;
				st->relAccumX += (double)dx / 256.0;
				st->relAccumY += (double)dy / 256.0;
			}

			struct RelativePointerListener
			{
				void (*relative_motion)(void*, MiWlProxy*, uint32_t, uint32_t, int32_t, int32_t, int32_t, int32_t);
			};
			static const RelativePointerListener kRelPointerListener = { OnRelativeMotion };

			static void OnPointerLocked(void* data, MiWlProxy*)
			{
				WaylandState* st = static_cast<WaylandState*>(data);
				if (st)
					st->lockConfirmed = true;
			}

			static void OnPointerUnlocked(void* data, MiWlProxy*)
			{
				WaylandState* st = static_cast<WaylandState*>(data);
				if (st)
					st->lockConfirmed = false;
			}

			struct LockedPointerListener
			{
				void (*locked)(void*, MiWlProxy*);
				void (*unlocked)(void*, MiWlProxy*);
			};
			static const LockedPointerListener kLockedPointerListener = { OnPointerLocked, OnPointerUnlocked };

			static bool EnsureProtocolsBound()
			{
				WaylandState& st = State();
				if (st.probed)
					return st.wlLibReady && st.relMgr && st.constraints;
				st.probed = true;

				if (!IsWaylandSession())
					return false;

				st.display = GetDisplay();
				if (!st.display)
					return false;

				st.wlLib.setFileName(QStringLiteral("libwayland-client.so.0"));
				if (!st.wlLib.load())
				{
					st.wlLib.setFileName(QStringLiteral("libwayland-client.so"));
					if (!st.wlLib.load())
						return false;
				}

				st.pMarshalCtor = reinterpret_cast<PFN_wl_proxy_marshal_constructor>(st.wlLib.resolve("wl_proxy_marshal_constructor"));
				st.pMarshalCtorVer = reinterpret_cast<PFN_wl_proxy_marshal_constructor_versioned>(st.wlLib.resolve("wl_proxy_marshal_constructor_versioned"));
				st.pMarshal = reinterpret_cast<PFN_wl_proxy_marshal>(st.wlLib.resolve("wl_proxy_marshal"));
				st.pAddListener = reinterpret_cast<PFN_wl_proxy_add_listener>(st.wlLib.resolve("wl_proxy_add_listener"));
				st.pDestroy = reinterpret_cast<PFN_wl_proxy_destroy>(st.wlLib.resolve("wl_proxy_destroy"));
				st.pRoundtrip = reinterpret_cast<PFN_wl_display_roundtrip>(st.wlLib.resolve("wl_display_roundtrip"));
				st.pFlush = reinterpret_cast<PFN_wl_display_flush>(st.wlLib.resolve("wl_display_flush"));

				st.ifaceRegistry = reinterpret_cast<const MiWlInterface*>(st.wlLib.resolve("wl_registry_interface"));
				st.ifaceSurface = reinterpret_cast<const MiWlInterface*>(st.wlLib.resolve("wl_surface_interface"));
				st.ifacePointer = reinterpret_cast<const MiWlInterface*>(st.wlLib.resolve("wl_pointer_interface"));
				st.ifaceRegion = reinterpret_cast<const MiWlInterface*>(st.wlLib.resolve("wl_region_interface"));

				if (!st.pMarshalCtor || !st.pMarshalCtorVer || !st.pMarshal || !st.pAddListener || !st.pDestroy ||
					!st.pRoundtrip || !st.pFlush || !st.ifaceRegistry || !st.ifaceSurface || !st.ifacePointer || !st.ifaceRegion)
				{
					return false;
				}

				// Patch runtime interface pointers into protocol type tables
				kRelMgrGetTypes[1] = st.ifacePointer;
				kLockedSetRegionTypes[0] = st.ifaceRegion;
				kLockPointerTypes[1] = st.ifaceSurface;
				kLockPointerTypes[2] = st.ifacePointer;
				kLockPointerTypes[3] = st.ifaceRegion;
				kConfinePointerTypes[1] = st.ifaceSurface;
				kConfinePointerTypes[2] = st.ifacePointer;
				kConfinePointerTypes[3] = st.ifaceRegion;

				st.wlLibReady = true;

				// wl_display::get_registry opcode = 1
				st.registry = st.pMarshalCtor(reinterpret_cast<MiWlProxy*>(st.display), 1u, st.ifaceRegistry, nullptr);
				if (!st.registry)
					return false;

				st.pAddListener(st.registry, reinterpret_cast<void (**)(void)>(const_cast<RegistryListener*>(&kRegistryListener)), &st);
				st.pRoundtrip(st.display);

				if (st.relMgr && st.constraints)
					DEBUG("Wayland: relative pointer & pointer constraints enabled");
				else
					DEBUG("Wayland: compositor does not advertise pointer constraints / relative pointer; using fallback lock");

				return st.relMgr && st.constraints;
			}
		}

		void ConfigurePlatformEnv()
		{
			if (qEnvironmentVariableIsEmpty("QT_QPA_PLATFORM") && !qEnvironmentVariableIsEmpty("WAYLAND_DISPLAY"))
				qputenv("QT_QPA_PLATFORM", "wayland;xcb");
		}

		bool IsWaylandSession()
		{
			return qGuiApp && QGuiApplication::platformName().contains(QStringLiteral("wayland"), Qt::CaseInsensitive);
		}

		void* GetDisplay()
		{
			if (!IsWaylandSession())
				return nullptr;
			void* dpy = QueryWaylandIntegrationResource("wl_display");
			if (!dpy)
				dpy = QueryWaylandIntegrationResource("display");
			return dpy;
		}

		void* GetSurface(QWidget* widget)
		{
			if (!IsWaylandSession() || !widget)
				return nullptr;
			QWindow* win = widget->windowHandle();
			if (!win)
			{
				(void)widget->winId();
				win = widget->windowHandle();
			}
			if (!win && widget->window())
				win = widget->window()->windowHandle();
			if (!win)
				return nullptr;
			return QueryWaylandWindowResource("surface", win);
		}

		bool LockPointer(QWidget* widget)
		{
			if (!widget || !IsWaylandSession())
				return false;
			WaylandState& st = State();
			if (st.lockActive && st.lockedWidget == widget)
				return true;
			if (st.lockActive)
				UnlockPointer(nullptr);

			if (!EnsureProtocolsBound())
				return false;

			void* wlSurface = GetSurface(widget->window() ? widget->window() : widget);
			void* wlPointer = QueryWaylandIntegrationResource("wl_pointer");
			if (!wlPointer)
			{
				void* wlSeat = QueryWaylandIntegrationResource("wl_seat");
				if (wlSeat && st.pMarshalCtor && st.ifacePointer)
				{
					// wl_seat::get_pointer (opcode 0) fallback
					st.ownedSeatPointer = st.pMarshalCtor(reinterpret_cast<MiWlProxy*>(wlSeat), 0u, st.ifacePointer, nullptr);
					wlPointer = st.ownedSeatPointer;
				}
			}
			if (!wlSurface || !wlPointer)
			{
				DEBUG(QString("Wayland: pointer lock skipped (surface=%1 pointer=%2)").arg(wlSurface ? "ok" : "null", wlPointer ? "ok" : "null"));
				return false;
			}

			// zwp_pointer_constraints_v1::lock_pointer (opcode 1), lifetime = 2 (PERSISTENT)
			st.lockedPointer = st.pMarshalCtor(st.constraints, 1u, &kZwpLockedPointerV1Iface, nullptr, wlSurface, wlPointer, nullptr, 2u);
			if (!st.lockedPointer)
				return false;
			st.pAddListener(st.lockedPointer, reinterpret_cast<void (**)(void)>(const_cast<LockedPointerListener*>(&kLockedPointerListener)), &st);

			// zwp_relative_pointer_manager_v1::get_relative_pointer (opcode 1)
			st.relPointer = st.pMarshalCtor(st.relMgr, 1u, &kZwpRelativePointerV1Iface, nullptr, wlPointer);
			if (!st.relPointer)
			{
				st.pMarshal(st.lockedPointer, 0u);
				st.pDestroy(st.lockedPointer);
				st.lockedPointer = nullptr;
				return false;
			}
			st.pAddListener(st.relPointer, reinterpret_cast<void (**)(void)>(const_cast<RelativePointerListener*>(&kRelPointerListener)), &st);

			st.lockedWidget = widget;
			st.lockedSurface = wlSurface;
			st.lockActive = true;
			st.lockConfirmed = false;
			st.relAccumX = 0.0;
			st.relAccumY = 0.0;
			st.pFlush(st.display);
			return true;
		}

		void UnlockPointer(QWidget* widget, double hintX, double hintY)
		{
			WaylandState& st = State();
			if (!st.lockActive && !st.lockedPointer && !st.relPointer)
				return;
			if (widget && st.lockedWidget && st.lockedWidget != widget)
				return;

			if (st.lockedPointer && st.pMarshal && hintX >= 0.0 && hintY >= 0.0)
			{
				// zwp_locked_pointer_v1::set_cursor_position_hint (opcode 1, wl_fixed_t)
				int32_t fx = (int32_t)std::llround(hintX * 256.0);
				int32_t fy = (int32_t)std::llround(hintY * 256.0);
				st.pMarshal(st.lockedPointer, 1u, fx, fy);
				if (st.lockedSurface)
					st.pMarshal(reinterpret_cast<MiWlProxy*>(st.lockedSurface), 6u /* wl_surface::commit */);
			}
			if (st.relPointer && st.pMarshal && st.pDestroy)
			{
				st.pMarshal(st.relPointer, 0u); // destroy
				st.pDestroy(st.relPointer);
				st.relPointer = nullptr;
			}
			if (st.lockedPointer && st.pMarshal && st.pDestroy)
			{
				st.pMarshal(st.lockedPointer, 0u); // destroy
				st.pDestroy(st.lockedPointer);
				st.lockedPointer = nullptr;
			}
			if (st.ownedSeatPointer && st.pDestroy)
			{
				st.pDestroy(st.ownedSeatPointer);
				st.ownedSeatPointer = nullptr;
			}
			if (st.display && st.pFlush)
				st.pFlush(st.display);

			st.lockedWidget = nullptr;
			st.lockedSurface = nullptr;
			st.lockActive = false;
			st.lockConfirmed = false;
			st.relAccumX = 0.0;
			st.relAccumY = 0.0;
		}

		bool IsPointerLocked(QWidget* widget)
		{
			WaylandState& st = State();
			if (!st.lockActive)
				return false;
			return (!widget || st.lockedWidget == widget);
		}

		bool ConsumeRelativeDelta(double& outDx, double& outDy)
		{
			WaylandState& st = State();
			if (!st.lockActive)
			{
				outDx = 0.0;
				outDy = 0.0;
				return false;
			}
			outDx = st.relAccumX;
			outDy = st.relAccumY;
			st.relAccumX = 0.0;
			st.relAccumY = 0.0;
			return true;
		}

		void Shutdown()
		{
			UnlockPointer(nullptr);
			WaylandState& st = State();
			if (st.pMarshal && st.pDestroy)
			{
				if (st.constraints) { st.pMarshal(st.constraints, 0u); st.pDestroy(st.constraints); st.constraints = nullptr; }
				if (st.relMgr) { st.pMarshal(st.relMgr, 0u); st.pDestroy(st.relMgr); st.relMgr = nullptr; }
				if (st.registry) { st.pDestroy(st.registry); st.registry = nullptr; }
			}
			if (st.wlLib.isLoaded())
				st.wlLib.unload();
			st.display = nullptr;
			st.wlLibReady = false;
			st.probed = false;
		}
	#endif
	}
}
