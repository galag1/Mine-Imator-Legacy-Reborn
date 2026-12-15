#include "AppHandler.hpp"
#include "AppWindow.hpp"

#include "Asset/AsyncLoader.hpp"
#include "Asset/Font.hpp"
#include "Asset/Shader.hpp"
#include "Asset/Sound.hpp"
#include "Asset/SpatialAudio.hpp"
#include "Asset/Surface.hpp"
#include "ErrorDialog.hpp"
#include "Generated/Scripts.hpp"
#include "Library/WaylandSupport.hpp"
#include "Render/GLWidget.hpp"
#include "Render/Displacement.hpp"
#include "Render/GraphicsApiHandler.hpp"
#include "Render/PrimitiveRenderer.hpp"
#include "Render/RendererBackend.hpp"
#include "Render/TexturePage.hpp"
#include "Render/VertexBufferRenderer.hpp"
#include "Render/VulkanContext.hpp"

#include <QDesktopWidget>
#include <QDir>
#include <QEventLoop>
#include <QGuiApplication>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMessageBox>
#include <QNetworkInterface>
#include <QProgressDialog>
#include <QScreen>
#include <QSet>
#include <QStyle>
#include <QTimer>
#include <QStandardPaths>

#ifdef OS_WINDOWS
#include <shobjidl.h>
#define USE_GPU 1
typedef unsigned long DWORD;
extern "C" __declspec(dllexport) DWORD NvOptimusEnablement = USE_GPU;
extern "C" __declspec(dllexport) DWORD AmdPowerXpressRequestHighPerformance = USE_GPU;
#endif

#if OS_ANDROID
#include <QDirIterator>
#include <QElapsedTimer>
#include <QPointer>
#include <QTouchEvent>
#include <QWindow>
#if HAVE_QT_ANDROIDEXTRAS
#include <QtAndroid>
#endif

// Copy the bundled datafiles (APK assets) to app storage once per build, return the folder
static QString AndroidPrepareData()
{
	const QString dst = QDir::homePath() + "/MineimatorData/";
	const QString stampPath = dst + "build.stamp";
	const QByteArray stamp = QByteArray(__DATE__ " " __TIME__);
	{
		QFile sf(stampPath);
		if (sf.open(QIODevice::ReadOnly) && sf.readAll() == stamp)
			return dst;
	}
	QDir(dst).removeRecursively();
	QDir().mkpath(dst);
	const QString srcRoot = "assets:/datafiles/";
	QDirIterator it(srcRoot, QDir::Files | QDir::NoDotAndDotDot | QDir::Hidden, QDirIterator::Subdirectories);
	while (it.hasNext())
	{
		const QString src = it.next();
		QString rel = src.mid(srcRoot.length());
		while (rel.startsWith("/"))
			rel.remove(0, 1);
		const QString out = dst + rel;
		QDir().mkpath(QFileInfo(out).path());
		QFile::remove(out);
		if (QFile::copy(src, out))
			QFile(out).setPermissions(QFile::ReadOwner | QFile::WriteOwner | QFile::ReadUser | QFile::WriteUser);
	}
	QFile sf(stampPath);
	if (sf.open(QIODevice::WriteOnly))
		sf.write(stamp);
	return dst;
}

// Touch -> mouse bridge for the Mine-imator canvas.
// Sends a hover move first, delays the press a little and keeps the button down
// for a few frames, so the GameMaker-style UI sees hover + press + release.
class AndroidTouchInput : public QObject
{
public:
	bool eventFilter(QObject* obj, QEvent* ev) override
	{
		const QEvent::Type t = ev->type();
		if (t != QEvent::TouchBegin && t != QEvent::TouchUpdate && t != QEvent::TouchEnd && t != QEvent::TouchCancel)
			return false;
		QWindow* qw = qobject_cast<QWindow*>(obj);
		if (!qw || !CppProject::AppHandler::handler)
			return false;
		CppProject::AppWindow* target = nullptr;
		for (CppProject::AppWindow* w : CppProject::AppHandler::handler->windows)
			if (w && w->windowHandle() == qw)
			{
				target = w;
				break;
			}
		if (!target)
			return false;
		QTouchEvent* te = static_cast<QTouchEvent*>(ev);
		if (te->touchPoints().isEmpty())
			return false;

		const QPoint screenPos = te->touchPoints().first().screenPos().toPoint();
		win = target;
		screen = screenPos;
		local = target->mapFromGlobal(screenPos);
		if (logCount < 30)
		{
			logCount++;
			CppProject::Printer::Line("Touch event " + QString::number((int)t) + " at " + QString::number(local.x()) + "," + QString::number(local.y()));
		}

		if (t == QEvent::TouchBegin)
		{
			if (pressed)
				Send(QEvent::MouseButtonRelease, Qt::LeftButton, Qt::NoButton);
			pressed = false;
			endPending = false;
			const int g = ++gen;
			Send(QEvent::MouseMove, Qt::NoButton, Qt::NoButton);
			QTimer::singleShot(45, this, [this, g]()
			{
				if (g != gen)
					return;
				Send(QEvent::MouseButtonPress, Qt::LeftButton, Qt::LeftButton);
				pressed = true;
				pressClock.start();
				if (endPending)
					ScheduleRelease();
			});
		}
		else if (t == QEvent::TouchUpdate)
			Send(QEvent::MouseMove, Qt::NoButton, pressed ? Qt::LeftButton : Qt::NoButton);
		else
		{
			endPending = true;
			if (pressed)
				ScheduleRelease();
		}
		ev->accept();
		return true;
	}

private:
	void Send(QEvent::Type type, Qt::MouseButton button, Qt::MouseButtons buttons)
	{
		if (!win)
			return;
		QMouseEvent me(type, QPointF(local), QPointF(screen), button, buttons, Qt::NoModifier);
		QCoreApplication::sendEvent(win, &me);
	}

	void ScheduleRelease()
	{
		const int g = gen;
		const int delay = std::max(0, 70 - (int)pressClock.elapsed());
		QTimer::singleShot(delay, this, [this, g]()
		{
			if (g != gen || !pressed)
				return;
			Send(QEvent::MouseButtonRelease, Qt::LeftButton, Qt::NoButton);
			pressed = false;
			endPending = false;
		});
	}

	QPointer<CppProject::AppWindow> win;
	QPoint local, screen;
	QElapsedTimer pressClock;
	bool pressed = false, endPending = false;
	int gen = 0, logCount = 0;
};

static void AndroidRequestStorage()
{
#if HAVE_QT_ANDROIDEXTRAS
	const QStringList perms = { "android.permission.WRITE_EXTERNAL_STORAGE", "android.permission.READ_EXTERNAL_STORAGE" };
	QtAndroid::requestPermissionsSync(perms);
#endif
	QDir().mkpath("/storage/emulated/0/Download/0MATOR");
	QFile::remove("/storage/emulated/0/Download/0MATOR/Mine-imator-log.txt");
}
#endif

int main(int argc, char* argv[])
{
	return (new CppProject::AppHandler(argc, argv))->Run();
}

namespace CppProject
{
	void tl_ext_sync_live_audio();

	AppHandler* AppHandler::handler = nullptr;
	Random::ThreadData Random::threadData[OPENMP_MAX_THREADS];
	IntType Printer::indent = 0;

	AppHandler::AppHandler(int& argc, char* argv[])
	{
		try
		{
			// Disable DPI scaling
			QCoreApplication::setAttribute(Qt::AA_DisableHighDpiScaling);

			// Prefer native Wayland on Wayland Linux sessions (with automatic xcb fallback)
			WaylandSupport::ConfigurePlatformEnv();

			// Create graphics API handler
			new GraphicsApiHandler;

			// Create application
			handler = this;
			new QApplication(argc, argv);
			QCoreApplication::setApplicationName(APP_STORAGE_NAME);
			QApplication::setApplicationDisplayName(APP_DISPLAY_NAME);
			QApplication::setDesktopFileName("mine-imator-legacy-reborn");
			checkStartup = QCoreApplication::arguments().contains("--check-startup");
			prepareVulkanShaderCache = QCoreApplication::arguments().contains("--prepare-vulkan-shader-cache");
			for (int ai = 1; ai < QCoreApplication::arguments().size(); ai++)
			{
				const QString arg = QCoreApplication::arguments().at(ai);
				if (arg.startsWith("-"))
					continue;
				const QString ext = QFileInfo(arg).suffix().toLower();
				if (QFileInfo::exists(arg) && (ext == "miproject" || ext == "mproj" || ext == "mani" || ext == "zip" || ext.startsWith("backup")))
				{
					pendingCliProject = arg;
					break;
				}
			}
		#if OS_WINDOWS
			SetCurrentProcessExplicitAppUserModelID(L"OmarDotContent.MineImator.LegacyReborn");
			prepareShaderCache = QCoreApplication::arguments().contains("--prepare-shader-cache");
		#endif

		#if OS_ANDROID
			AndroidRequestStorage();
			qApp->installEventFilter(new AndroidTouchInput);
		#endif

			// Initialize string table
			StringType::AddQThread(QThread::currentThread());
			StringType::AddGMLStrings();

			// Set paths
			QDir().mkpath(user_directory_get());
			QDir().mkpath(projects_directory_get());
			file_delete_lib(log_file);

		#if OS_ANDROID
			gmlGlobal::working_directory = AndroidPrepareData();
			QDir::setCurrent(gmlGlobal::working_directory);
		#elif RELEASE_MODE
			gmlGlobal::working_directory = QCoreApplication::applicationDirPath() + "/";
		#else
			gmlGlobal::working_directory = QDir::currentPath() + "/";
			DEBUG("Debug mode enabled");
		#endif
			DEBUG("Mine-imator version " + mineimator_version_full + " (" + mineimator_version_date + ")");
		#if OS_WINDOWS
			BOOL is64Bit;
			IsWow64Process((HANDLE)qApp->applicationPid(), &is64Bit);
			DEBUG("Platform: Windows " + QString(is64Bit ? "x64" : "x86"));
		#ifdef _WIN64
			DEBUG("Executable: 64-bit");
		#else
			DEBUG("Executable: 32-bit");
		#endif
		#elif OS_MAC
			DEBUG("Platform: MacOS");
		#else
			DEBUG("Platform: Linux");
		#endif
			DEBUG("OS: " + os_get());
			DEBUG("Qt platform: " + QGuiApplication::platformName());
			DEBUG("working_directory: " + gmlGlobal::working_directory);
			DEBUG("user_directory: " + user_directory_get());
			renderer_backend_init_startup(user_directory_get());
			QScreen* primaryScr = QGuiApplication::primaryScreen();
			const int logicalDpi = primaryScr ? (int)std::llround(primaryScr->logicalDotsPerInchX()) : 96;
			DEBUG("DPI: " + NumStr(logicalDpi));
			omp_set_num_threads(std::min(omp_get_max_threads(), OPENMP_MAX_THREADS));
			DEBUG("OpenMP max threads: " + NumStr(omp_get_max_threads()));

			// Create temporary folder
		#if OS_WINDOWS
			gmlGlobal::game_save_id = QStandardPaths::standardLocations(QStandardPaths::AppDataLocation)[0] + "/";
		#else
			gmlGlobal::game_save_id = QDir::tempPath() + "/" + StringType(APP_STORAGE_NAME) + "_tmp/";
		#endif
			if (QDir(gmlGlobal::game_save_id).exists())
				DEBUG("Found temporary folder " + gmlGlobal::game_save_id);
			else if (QDir().mkdir(gmlGlobal::game_save_id))
				DEBUG("Created temporary folder " + gmlGlobal::game_save_id);
			else
				FATAL("Could not create temporary folder " + gmlGlobal::game_save_id);

			DEBUG("Minecraft saves: " + world_import_get_saves_dir());

			// Set globals
			gmlGlobal::room_speed = 60;
			gmlGlobal::delta_time = 1.0;
			gmlGlobal::GM_runtime_version = "NA";
			gmlGlobal::async_load = ds_map_create();
			fpsLastUpdate = QDateTime::currentDateTime();
			startTime = QDateTime::currentDateTime().toMSecsSinceEpoch();
			randomize();

			// Map cursors
			cursorMap[cr_none] = Qt::BlankCursor;
			cursorMap[cr_default] = Qt::ArrowCursor;
			cursorMap[cr_beam] = Qt::IBeamCursor;
			cursorMap[cr_drag] = Qt::ClosedHandCursor;
			cursorMap[cr_size_nesw] = Qt::SizeBDiagCursor;
			cursorMap[cr_size_ns] = Qt::SizeVerCursor;
			cursorMap[cr_size_nwse] = Qt::SizeFDiagCursor;
			cursorMap[cr_size_we] = Qt::SizeHorCursor;
			cursorMap[cr_size_all] = Qt::SizeAllCursor;
			cursorMap[cr_handpoint] = Qt::PointingHandCursor;

			// Map Qt/GML key codes
			keyMap[Qt::Key_Alt] = vk_alt;
			keyMap[Qt::Key_Control] = vk_control;
			keyMap[Qt::Key_Shift] = vk_shift;
			keyMap[Qt::Key_Backspace] = vk_backspace;
			keyMap[Qt::Key_Delete] = vk_delete;
			keyMap[Qt::Key_Down] = vk_down;
			keyMap[Qt::Key_End] = vk_end;
			keyMap[Qt::Key_Return] = keyMap[Qt::Key_Enter] = vk_enter;
			keyMap[Qt::Key_Escape] = vk_escape;
			keyMap[Qt::Key_F1] = vk_f1;
			keyMap[Qt::Key_F2] = vk_f2;
			keyMap[Qt::Key_F3] = vk_f3;
			keyMap[Qt::Key_F4] = vk_f4;
			keyMap[Qt::Key_F5] = vk_f5;
			keyMap[Qt::Key_F6] = vk_f6;
			keyMap[Qt::Key_F7] = vk_f7;
			keyMap[Qt::Key_F8] = vk_f8;
			keyMap[Qt::Key_F9] = vk_f9;
			keyMap[Qt::Key_F10] = vk_f10;
			keyMap[Qt::Key_F11] = vk_f11;
			keyMap[Qt::Key_F12] = vk_f12;
			keyMap[Qt::Key_Home] = vk_home;
			keyMap[Qt::Key_Insert] = vk_insert;
			keyMap[Qt::Key_Left] = vk_left;
			keyMap[Qt::Key_multiply] = vk_multiply;
			keyMap[Qt::Key_PageDown] = vk_pagedown;
			keyMap[Qt::Key_PageUp] = vk_pageup;
			keyMap[Qt::Key_Pause] = vk_pause;
			keyMap[Qt::Key_Print] = vk_printscreen;
			keyMap[Qt::Key_Right] = vk_right;
			keyMap[Qt::Key_Space] = vk_space;
			keyMap[Qt::Key_Tab] = vk_tab;
			keyMap[Qt::Key_Backtab] = vk_tab;
			keyMap[Qt::Key_Up] = vk_up;
			for (int k = Qt::Key_A; k <= Qt::Key_Z; k++)
				keyMap[k] = k;
			for (int k = Qt::Key_0; k <= Qt::Key_9; k++)
				keyMap[k] = k;

			if (prepareVulkanShaderCache)
			{
				const bool ok = Shader::PrepareAllVulkanShaderCache();
				if (ok)
					DEBUG("Packaged Vulkan shader cache prepared");
				startupCheckResult = ok ? 0 : 1;
				return;
			}

			// Initialize native Vulkan backend BEFORE D3D11/window creation if selected
			// (On Windows, running D3D11 GFX->Init() first would populate prRenderer and D3D11 shaders
			// and cause Vulkan's App->LoadResources() call to early-return with null Vulkan resources.)
			const bool wantVulkan = !checkStartup && !prepareShaderCache && renderer_backend_wants_vulkan();
			if (wantVulkan)
			{
				if (VulkanContext::Init())
				{
					renderer_backend_set_active(e_gfx_VULKAN);
					startingGraphics = true;
					GFX->Init();
					startingGraphics = false;
					if (Shader::allShaders.isEmpty() || !PR || !PR->GetShader() || !PR->GetShader()->IsLoaded())
						WARNING("Vulkan initialized but core shaders failed to load; check Data/ShaderCache/Vulkan and shaderc library");
				}
				else
				{
					WARNING("Vulkan initialization failed; falling back to default graphics backend");
				}
			}

		#if API_D3D11
			// Initialize Direct3D graphics unless Vulkan is already active
			if (!VK_ACTIVE)
			{
				if (prepareShaderCache && !QDir().mkpath(QCoreApplication::applicationDirPath() + "/Data/ShaderCache"))
					FATAL("Could not create the packaged shader cache directory");
				startingGraphics = !checkStartup && !prepareShaderCache;
				GFX->Init();
				startingGraphics = false;
				if (checkStartup || prepareShaderCache)
				{
					if (prepareShaderCache)
					{
						// Precompile lazy World Importer preview shaders (normally created in Preview::Preview())
						// and any other bundled .vsh shaders not instantiated during GFX->Init().
						QSet<QString> loadedNames;
						for (const Shader* shader : Shader::allShaders)
							if (shader)
								loadedNames.insert(shader->name);

						auto ensureShader = [&](const QString& shaderName, Shader::VertexFormat fmt, BoolType batch)
						{
							if (loadedNames.contains(shaderName))
								return;
							loadedNames.insert(shaderName);
							new Shader(shaderName, fmt, batch);
						};

						ensureShader("world_checker", Shader::PRIMITIVE, false);
						ensureShader("world_preview", Shader::WORLD, false);
						ensureShader("world_box", Shader::VERTEX_BUFFER, true);
						ensureShader("world_box_resize", Shader::VERTEX_BUFFER, true);
						ensureShader("world_player", Shader::VERTEX_BUFFER, true);

						QString shaderDir =
						#if DEBUG_MODE
							QString(ASSETS_DIR "/Shaders");
						#else
							QString(":/Shaders");
						#endif
						const QStringList vshFiles = QDir(shaderDir).entryList(QStringList() << "*.vsh", QDir::Files, QDir::Name);
						for (const QString& file : vshFiles)
						{
							const QString base = file.left(file.size() - 4);
							ensureShader(base, Shader::UNKNOWN, false);
						}
					}
					bool valid = !Shader::allShaders.isEmpty();
					for (const Shader* shader : Shader::allShaders)
						if (!shader->IsLoaded())
						{
							WARNING("Shader check failed: " + shader->name);
							valid = false;
						}
					if (!valid)
					{
						startupCheckResult = 1;
						return;
					}
					if (prepareShaderCache)
					{
						if (!Shader::PrepareAllVulkanShaderCache())
						{
							WARNING("Vulkan SPIR-V shader cache preparation failed");
							startupCheckResult = 1;
							return;
						}
						DEBUG("Packaged shader cache prepared");
						startupCheckResult = 0;
						return;
					}
				}
			}
		#endif

			// Initialize audio
			try
			{
				DEBUG("Initialize OpenAL");
				openALDevice = alcOpenDevice(nullptr);
				if (!openALDevice)
					throw QString("alcOpenDevice failed");

				openALContext = alcCreateContext(openALDevice, nullptr);
				if (!openALContext)
					throw QString("alcCreateContext failed");

				if (!alcMakeContextCurrent(openALContext))
					throw QString("alcMakeContextCurrent failed");

				DEBUG("Audio is supported");
				audioSupported = true;
				SpatialAudioEngine::Instance().Init();
			}
			catch (const QString& err)
			{
				DEBUG("Audio not supported: " + err);
				audioSupported = false;
			}

			// Create main window
			AddWindow();

		}
		catch (const QString& ex)
		{
			graphicsLoading.reset();
			if (checkStartup || prepareShaderCache || prepareVulkanShaderCache)
			{
				startupCheckResult = 1;
				return;
			}
			new ErrorDialog(ex);
			qApp->exit(1);
		}
	}

	AppHandler::~AppHandler()
	{
		AsyncLoader::Instance().Shutdown();
		StringType::qThreadActive = false;

		if (audioSupported)
		{
			SpatialAudioEngine::Instance().Shutdown();
			alcMakeContextCurrent(nullptr);
			alcDestroyContext(openALContext);
			alcCloseDevice(openALDevice);
		}

		if (VK_ACTIVE)
			VulkanContext::Shutdown();

		WaylandSupport::Shutdown();
	}

	int AppHandler::Run()
	{
		if (startupCheckResult >= 0)
			return startupCheckResult;
		return qApp->exec();
	}

	bool AppHandler::ShowGraphicsLoading(const QString& detail)
	{
		if (!startingGraphics)
			return false;
		if (!graphicsLoading)
		{
			graphicsLoading = std::make_unique<QProgressDialog>(tr("Preparing Mine-imator graphics…"), QString(), 0, 0);
			graphicsLoading->setWindowTitle(APP_DISPLAY_NAME);
			graphicsLoading->setWindowFlags(Qt::SplashScreen);
			graphicsLoading->setCancelButton(nullptr);
			graphicsLoading->setMinimumWidth(340);
			graphicsLoading->show();
			graphicsLoading->repaint();
			QApplication::processEvents(QEventLoop::ExcludeUserInputEvents);
			DEBUG("Graphics loading screen shown after " + NumStr(GetMsec()) + " ms");
		}
		if (!detail.isEmpty())
		{
			graphicsLoading->setLabelText(tr("Preparing Mine-imator graphics…\n%1").arg(detail));
			QApplication::processEvents(QEventLoop::ExcludeUserInputEvents);
		}
		return true;
	}

	void AppHandler::LoadResources()
	{
		if (prRenderer)
			return;

		DEBUG("Load resources");

		// Create renderers
		prRenderer = new PrimitiveRenderer;
		vbRenderer = new VertexBufferRenderer;

		// First texture page
		new TexturePage;

		// Load sprites and shaders into memory
		Shader::Init();
		Asset::Load();

		// GPU settings
		gpu_set_blendenable(true);
		gpu_set_blendmode(bm_normal);
		gpu_set_ztestenable(false);
		gpu_set_zwriteenable(false);
		gpu_set_cullmode(cull_counterclockwise);

		DEBUG("Resources loaded");

		// Start application loop
		stepTimer.start(10, this);
	}

	AppWindow* AppHandler::AddWindow(QRect rect, IntType id, AppWindow* from)
	{
		// Create main window
		AppWindow* win = new AppWindow(id);
		mouseWindow = win;
		windows.append(win);

		// Set as main
		if (!mainWindow)
			mainWindow = win;

		if (rect == QRect()) // Show minimized if no rect given (on Wayland, map normally so GL/Vulkan initializes)
		{
			if (WaylandSupport::IsWaylandSession())
			{
				win->resize(1280, 720);
				win->ShowNormal();
			}
			else
				win->showMinimized();
		}
		else if (from) // Show relative to a window
		{
			if (WaylandSupport::IsWaylandSession())
				win->resize(rect.width(), rect.height());
			else
				win->setGeometry(from->x() + rect.x(), from->y() + rect.y() + QApplication::style()->pixelMetric(QStyle::PM_TitleBarHeight) + 4, rect.width(), rect.height());
			win->ShowNormal();
		}
		else
		{
			if (WaylandSupport::IsWaylandSession())
				win->resize(rect.width(), rect.height());
			else
				win->setGeometry(rect);
			win->ShowNormal();
		}

		win->UpdateSize();
		return win;
	}

	void AppHandler::timerEvent(QTimerEvent* event)
	{
		stepTimer.stop();
		
		// True frame-to-frame delta_time in microseconds
		double frameElapsedMs = frameTimer.ElapsedMs();
		if (frameElapsedMs > 0.0 && frameElapsedMs < 5000.0)
			gmlGlobal::delta_time = std::max(100.0, frameElapsedMs * 1000.0);
		else
			gmlGlobal::delta_time = 1000000.0 / 60.0;
		frameTimer.Reset();
		fpsTimer.Reset();

		// Debug
		if (keyboard_check_pressed(vk_f6) && dev_mode)
		{
			move_all_to_texture_page();
			TexturePage::Debug();
		}

		// Loop through opened windows
		bool drewStartScreen = false;
		for (AppWindow* win : windows)
		{
			if (win->closing)
				continue;

			currentWindow = win;

			// Set mouse to widget window
			win->waylandFrameDeltaX = 0.0;
			win->waylandFrameDeltaY = 0.0;
			if (mouseWindow == win)
			{
				if (AppWin->mouseLocked)
				{
					double rawDx = 0.0, rawDy = 0.0;
					if (AppWin->waylandPointerLocked && WaylandSupport::ConsumeRelativeDelta(rawDx, rawDy))
					{
						if (AppWin->waylandVirtualWrap)
						{
							AppWin->waylandVirtualX += rawDx;
							AppWin->waylandVirtualY += rawDy;
							gmlGlobal::mouse_x = (IntType)std::llround(AppWin->waylandVirtualX / scale);
							gmlGlobal::mouse_y = (IntType)std::llround(AppWin->waylandVirtualY / scale);
						}
						else
						{
							double totalX = AppWin->waylandRemX + rawDx / scale;
							double totalY = AppWin->waylandRemY + rawDy / scale;
							IntType wholeX = (IntType)std::llround(totalX);
							IntType wholeY = (IntType)std::llround(totalY);
							AppWin->waylandRemX = totalX - (double)wholeX;
							AppWin->waylandRemY = totalY - (double)wholeY;
							AppWin->waylandFrameDeltaX = (double)wholeX * scale;
							AppWin->waylandFrameDeltaY = (double)wholeY * scale;
							gmlGlobal::mouse_x = AppWin->mouseLockWinPos.x() + wholeX;
							gmlGlobal::mouse_y = AppWin->mouseLockWinPos.y() + wholeY;
						}
					}
					else
					{
						double totalX = AppWin->mouseLockRemX + (double)(AppWin->mousePos.x() - AppWin->mouseLastPos.x()) / scale;
						double totalY = AppWin->mouseLockRemY + (double)(AppWin->mousePos.y() - AppWin->mouseLastPos.y()) / scale;
						IntType wholeX = (IntType)std::llround(totalX);
						IntType wholeY = (IntType)std::llround(totalY);
						AppWin->mouseLockRemX = totalX - (double)wholeX;
						AppWin->mouseLockRemY = totalY - (double)wholeY;
						AppWin->mouseLockFrameDx = wholeX;
						AppWin->mouseLockFrameDy = wholeY;
						gmlGlobal::mouse_x = AppWin->mouseLockWinPos.x() + wholeX;
						gmlGlobal::mouse_y = AppWin->mouseLockWinPos.y() + wholeY;
					}
				}
				else
				{
					AppWin->mouseLockFrameDx = 0;
					AppWin->mouseLockFrameDy = 0;
					gmlGlobal::mouse_x = (IntType)std::floor((double)win->mousePos.x() / scale);
					gmlGlobal::mouse_y = (IntType)std::floor((double)win->mousePos.y() / scale);
				}
			}
			else
				gmlGlobal::mouse_x = gmlGlobal::mouse_y = -1;
			
			if (!GFX->StartOffScreenRender())
				continue;
			const QSize logicalSize(
				std::max(1, (int)std::ceil((double)win->width() / scale)),
				std::max(1, (int)std::ceil((double)win->height() / scale)));
			GFX->surface = win->GetSurface();
			GFX->surface->BeginUse(logicalSize);

			GFX->ClearColor(QColor(0, 0, 0, 255));
			GFX->ClearDepth();
			GFX->shader = PR->GetShader();
			GFX->shader->BeginUse();
			
			// Run application
			try
			{
				// Start
				if (!global::_app)
				{
					new app;
					app_event_create(global::_app->id);
				}

				app_event_step(global::_app->id);
				if (!pendingCliProject.isEmpty() && global::_app && global::_app->window_state == "startup")
				{
					QString cliPath = pendingCliProject;
					pendingCliProject.clear();
					action_toolbar_open(ScopeAny(global::_app->id), { StringType(cliPath) });
					if (global::_app->project_folder != "")
						global::_app->window_state = "";
				}
				drewStartScreen = checkStartup && global::_app->window_state == "startup";
				app_event_draw(global::_app->id);
			}
			catch (AppEndRequest)
			{
				DEBUG("App end requested");
				if (checkStartup)
				{
					qApp->exit(1);
					return;
				}
			
				GFX->shader->EndUse();
				if (GFX->surface)
					GFX->surface->EndUse();
				stepTimer.stop();
				mainWindow->forceClose = true;
				mainWindow->close();
				return;
			}
			catch (const QString& ex)
			{
				if (checkStartup)
				{
					qApp->exit(1);
					return;
				}
				stepTimer.stop();
				new ErrorDialog(ex);
				qApp->exit(1);
				return;
			}

			GFX->SubmitBatch();
			GFX->shader->EndUse();
			if (GFX->surface)
				GFX->surface->EndUse();
		#if API_OPENGL
			if (!VK_ACTIVE)
				GFX->glFinish();
		#endif

			win->mouseWheel = 0;
			win->mouseLastPos = win->mousePos;
			if (win->mouseUnlock)
			{
				win->mouseLocked = win->mouseUnlock = false;
				win->winMouseLockActive = false;
				win->mouseLockRemX = 0.0;
				win->mouseLockRemY = 0.0;
				win->mouseLockFrameDx = 0;
				win->mouseLockFrameDy = 0;
				if (win->waylandPointerLocked)
				{
					double hintX = std::clamp(win->waylandVirtualWrap ? win->waylandVirtualX : (double)win->mousePos.x(), 0.0, (double)std::max(0, win->width() - 1));
					double hintY = std::clamp(win->waylandVirtualWrap ? win->waylandVirtualY : (double)win->mousePos.y(), 0.0, (double)std::max(0, win->height() - 1));
					WaylandSupport::UnlockPointer(win, hintX, hintY);
					win->mousePos = win->mouseLastPos = QPoint((int)std::llround(hintX), (int)std::llround(hintY));
					win->waylandPointerLocked = false;
					win->waylandVirtualWrap = false;
					win->waylandFrameDeltaX = 0.0;
					win->waylandFrameDeltaY = 0.0;
					win->waylandRemX = 0.0;
					win->waylandRemY = 0.0;
				}
			}

			win->Present();
			win->UpdateSize();
			if (win == mainWindow && global::_app)
			{
				if (!loadingScreenPresented && global::_app->window_state == "load_assets")
				{
					loadingScreenPresented = true;
					DEBUG("Minecraft loading screen shown after " + NumStr(GetMsec()) + " ms");
				}
				if (graphicsLoading)
					graphicsLoading.reset();
			}
		}

		VB->EndFrame();
		DisplacementEndFrame();
		if (drewStartScreen)
		{
			DEBUG("Startup check passed");
			qApp->exit(0);
			return;
		}
		currentWindow = mainWindow;
		blocked = false;

		// Reset pressed & release key states
		for (IntType key : keyStateMap.keys())
			keyStateMap[key].pressed = keyStateMap[key].released = false;
		for (IntType key : keyWinStateMap.keys())
			keyWinStateMap[key].pressed = keyWinStateMap[key].released = false;
		keyStateMap[vk_nokey].pressed = keyStateMap[vk_nokey].released = true;

		// Add new window(s)
		if (global::_app->window_state == "")
		{
			for (const AddedWindow& addWin : addedWindows)
			{
				AppWindow* win = AddWindow(addWin.rect, addWin.id, addWin.from);
				if (addWin.maximize)
					win->Maximize();
			}
			addedWindows.clear();
		}

		// Track work time and update rolling FPS every 500ms
		double workMs = fpsTimer.ElapsedMs();
		fpsWorkMsAccum += workMs;
		fpsFrameCount++;
		
		QDateTime now = QDateTime::currentDateTime();
		qint64 sinceLastMs = fpsLastUpdate.msecsTo(now);
		if (sinceLastMs >= 500)
		{
			double sec = sinceLastMs / 1000.0;
			gmlGlobal::fps = std::max(IntType(1), (IntType)std::llround(fpsFrameCount / std::max(0.001, sec)));
			double avgWorkMs = fpsWorkMsAccum / std::max(IntType(1), fpsFrameCount);
			gmlGlobal::fps_real = (avgWorkMs > 0.01) ? (IntType)std::llround(1000.0 / avgWorkMs) : IntType(9999);
			
			fpsFrameCount = 0;
			fpsWorkMsAccum = 0.0;
			fpsLastUpdate = now;

			// Clean unused data
			VecType::CleanHeapData();
			Font::CleanUnused();
			Mesh<>::CleanBuffers();
			StringType::GetCurrentQThreadData()->mainTable.Clean();

			// Reload shader when debugging
			Shader::CheckReload();
		}

		// Delete finished sounds and sync live 3D spatial audio state
		SoundInstance::CleanSounds();
		tl_ext_sync_live_audio();

		// Schedule next step using dynamic FPS cap / unlimited / unfocused throttle
		bool unlimited = false;
		double targetFps = std::max(15.0, (double)gmlGlobal::room_speed);
		if (global::_app)
		{
			bool exporting = (global::_app->window_state == "export_movie" || global::_app->window_state == "export_image");
			bool unfocused = (QApplication::activeWindow() == nullptr);
			
			if (exporting)
				unlimited = true;
			else if (unfocused && (bool)global::_app->setting_fps_unfocused_limit)
				targetFps = std::clamp((double)global::_app->setting_fps_unfocused, 5.0, 60.0);
			else if ((bool)global::_app->setting_fps_unlimited)
				unlimited = true;
			else
				targetFps = std::clamp((double)global::_app->setting_fps_cap, 15.0, 360.0);
		}
		
		int delayMs = 0;
		if (!unlimited)
		{
			double targetMs = 1000.0 / targetFps;
			delayMs = std::max(1, (int)std::floor(targetMs - workMs));
		}
	#if API_OPENGL
		else if (mainWindow && !VK_ACTIVE && mainWindow->glWidget && mainWindow->glWidget->swapPending)
		{
			// Yield briefly so Qt processes QEvent::Paint instead of starving UI repaints
			delayMs = 1;
		}
	#endif
		stepTimer.start(delayMs, Qt::PreciseTimer, this);
	}

	IntType AppHandler::GetMsec() const
	{
		return QDateTime::currentDateTime().toMSecsSinceEpoch() - startTime;
	}

	int AppHandler::ExecDialog(QDialog* dialog)
	{
		GFX->SubmitBatch();

		// Clear keys
		for (IntType key : keyStateMap.keys())
			keyStateMap[key] = {};
		for (IntType key : keyWinStateMap.keys())
			keyWinStateMap[key] = {};

		blocked = true;
		int res = dialog->exec();

		GFX->StartOffScreenRender();

		return res;
	}

	void AppHandler::SetKeyDown(QKeyEvent* event, BoolType down)
	{
		QVector<IntType> keys = {};
		switch (event->key())
		{
			case Qt::Key_Alt: keys = { vk_alt, vk_ralt, vk_lalt }; break;
			case Qt::Key_Control: keys = { vk_control, vk_rcontrol, vk_lcontrol }; break;
			case Qt::Key_Shift: keys = { vk_shift, vk_rshift, vk_lshift }; break;
			default:
			{
				int qtKey = event->key();
				bool isKeypad = (event->modifiers() & Qt::KeypadModifier) != 0;
				if (isKeypad && qtKey >= Qt::Key_0 && qtKey <= Qt::Key_9)
					keys = { vk_numpad0 + (qtKey - Qt::Key_0) };
				else if (isKeypad && qtKey == Qt::Key_Plus)
					keys = { vk_add };
				else if (isKeypad && qtKey == Qt::Key_Minus)
					keys = { vk_subtract };
				else if (isKeypad && qtKey == Qt::Key_Asterisk)
					keys = { vk_multiply };
				else if (isKeypad && qtKey == Qt::Key_Slash)
					keys = { vk_divide };
				else if (isKeypad && qtKey == Qt::Key_Period)
					keys = { vk_decimal };
				else if (keyMap.contains(qtKey)) // Mapped key (includes A-Z, 0-9, F-keys, arrows, Space, Tab, etc.)
					keys = { keyMap.value(qtKey) };
				else
				{
					IntType nvk = event->nativeVirtualKey();
				#if defined(OS_UNIX)
					if (nvk == 0 && qtKey > 0 && qtKey < 0x100)
						nvk = qtKey;
					// X11 / Wayland XKB KeySyms for lowercase letters 'a'..'z' (0x61..0x7A) -> uppercase GML ord('A'..'Z') (65..90)
					if (nvk >= 0x61 && nvk <= 0x7A)
						nvk -= 32;
				#endif
					keys = { nvk };
				}
				break;
			}
		}

		// Update key states
		for (IntType key : keys)
			keyStateMap[key].SetDown(down);

		// Set last key
		if (keys.length() && down)
			gmlGlobal::keyboard_lastkey = keys[0];

		// Update vk_nokey/vk_anykey down state
		keyStateMap[vk_nokey].down = true;
		keyStateMap[vk_anykey].down = false;

		QHashIterator<IntType, KeyState> it(keyStateMap);
		while (it.hasNext())
		{
			it.next();
			if (it.key() == vk_nokey || !it.value().down)
				continue;
			
			keyStateMap[vk_nokey].down = false;
			keyStateMap[vk_anykey].down = true;
			break;
		}

	#if DEBUG_MODE && 0
		QString keyStr = "";
		for (IntType key : keys)
			keyStr += NumStr(key) + " ";
		DEBUG(QString(down ? "KeyPress" : "KeyRelease") + " key=" + NumStr(event->key()) + ", nativeVirtualKey=" + NumStr(event->nativeVirtualKey()) + ", nativeScanCode=" + NumStr(event->nativeScanCode()) + " => " + keyStr);
	#endif
	}

	void AppHandler::SetWinKeyDown(IntType keyCode, BoolType down)
	{
	#if OS_WINDOWS
		IntType key = 0;
		switch (keyCode)
		{
			case 312: key = vk_ralt; break;
			case 56: key = vk_lalt; break;
			case 285: key = vk_rcontrol; break;
			case 29: key = vk_lcontrol; break;
			case 54: key = vk_rshift; break;
			case 42: key = vk_lshift; break;
		}

		if (key)
		{
			keyWinStateMap[key].SetDown(down);

			// Set last key
			if (down)
				gmlGlobal::keyboard_lastkey = key;
		}
	#endif
	}

	void AppHandler::KeyState::SetDown(BoolType down)
	{
		if (down && !this->down)
			pressed = true;
		if (!down && this->down)
			released = true;
		this->down = down;

		if (pressed)
		{
			App->keyStateMap[vk_nokey].pressed = false;
			App->keyStateMap[vk_anykey].pressed = true;
		}

		if (released)
		{
			App->keyStateMap[vk_nokey].released = false;
			App->keyStateMap[vk_anykey].released = true;
		}
	}

	void AppHandler::HttpProgress(const HttpRequest& request, IntType received, IntType total)
	{
		GFX->StartOffScreenRender();
		Map& asyncMap = DsMap(gmlGlobal::async_load);
		asyncMap["id"] = request.id;
		asyncMap["status"] = 1;
		asyncMap["sizeDownloaded"] = received;
		asyncMap["contentLength"] = total;
		app_event_http(ScopeAny(global::_app->id));
	}

	void AppHandler::HttpResponse(const HttpRequest& request)
	{
		GFX->StartOffScreenRender();
		Map& asyncMap = DsMap(gmlGlobal::async_load);
		asyncMap["id"] = request.id;
		asyncMap["http_status"] = request.data->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
		if (request.data->error())
		{
			asyncMap["status"] = -1;
			WARNING("Error fetching " + request.url + ":\n" + request.data->errorString());
		}
		else
		{
			asyncMap["status"] = 0;
			asyncMap["result"] = QString(request.data->readAll());
		}

		app_event_http(ScopeAny(global::_app->id));
		if (request.data)
			request.data->deleteLater();
	}
}
