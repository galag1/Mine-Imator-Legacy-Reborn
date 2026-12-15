#include "AppWindow.hpp"
#include "AppHandler.hpp"
#include "Asset/Shader.hpp"
#include "Asset/Surface.hpp"
#include "Library/WaylandSupport.hpp"
#include "Render/GLWidget.hpp"
#include "Render/GraphicsApiHandler.hpp"
#include "Render/RendererBackend.hpp"
#include "Render/VulkanContext.hpp"
#include "Generated/Scripts.hpp"

#include <QMimeData>
#include <QPaintEvent>
#include <QScreen>
#include <QSignalBlocker>
#include <QStyle>
#include <QTimer>

namespace CppProject
{
#if !OS_MAC
	BoolType AppWindow::mouseEnableLock = true;
#else
	BoolType AppWindow::mouseEnableLock = false;
#endif

	AppWindow::AppWindow(IntType id) : id(id)
	{
		if (VK_ACTIVE)
		{
			struct VkRenderWidget : public QWidget
			{
				VkRenderWidget()
				{
					setAttribute(Qt::WA_NativeWindow);
					setAttribute(Qt::WA_PaintOnScreen);
					setAttribute(Qt::WA_NoSystemBackground);
					setAttribute(Qt::WA_OpaquePaintEvent);
					setMouseTracking(true);
				}
				QPaintEngine* paintEngine() const override { return nullptr; }
				void paintEvent(QPaintEvent* event) override { event->accept(); }
				void mousePressEvent(QMouseEvent* event) override { event->ignore(); }
				void mouseReleaseEvent(QMouseEvent* event) override { event->ignore(); }
				void mouseMoveEvent(QMouseEvent* event) override { event->ignore(); }
			};
			vkWidget = new VkRenderWidget;
			QMainWindow::setCentralWidget(vkWidget);
			keyChecker = new KeyChecker(vkWidget);
			(void)vkWidget->winId();
			vkSwapchain = new VulkanSwapchain(vkWidget);
			vkSurface = new Surface;
		}
		else
		{
		#if API_OPENGL
			glWidget = new GLWidget;
			QMainWindow::setCentralWidget(glWidget);
			keyChecker = new KeyChecker(glWidget);
		#else
			// QWidget subclass for ignoring mouse events, WA_TransparentForMouseEvents attribute breaks mouse locking
			struct D3DWidget : public QWidget
			{
				void mousePressEvent(QMouseEvent* event) override { event->ignore(); }
				void mouseReleaseEvent(QMouseEvent* event) override { event->ignore(); }
				void mouseMoveEvent(QMouseEvent* event) override { event->ignore(); }
			};
			d3dWidget = new D3DWidget;
			d3dWidget->setMouseTracking(true);
			QMainWindow::setCentralWidget(d3dWidget);
			keyChecker = new KeyChecker(d3dWidget);

			// Create swapchain
			DXGI_SWAP_CHAIN_DESC swapchainDesc = {};
			swapchainDesc.BufferDesc.Width = 0;
			swapchainDesc.BufferDesc.Height = 0;
			swapchainDesc.BufferDesc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
			swapchainDesc.BufferDesc.RefreshRate = { 1, 60 };
			swapchainDesc.BufferDesc.Scaling = DXGI_MODE_SCALING_UNSPECIFIED;
			swapchainDesc.BufferDesc.ScanlineOrdering = DXGI_MODE_SCANLINE_ORDER_UNSPECIFIED;
			swapchainDesc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
			swapchainDesc.BufferCount = 2;
			swapchainDesc.SampleDesc.Count = 1;
			swapchainDesc.SampleDesc.Quality = 0;
			swapchainDesc.OutputWindow = (HWND)winId();
			swapchainDesc.Windowed = true;
			swapchainDesc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
			swapchainDesc.Flags = 0;
			HRESULT hr = DXGIFactory->CreateSwapChain(D3DDevice, &swapchainDesc, &d3dSwapchain);
			if (FAILED(hr))
			{
				// FLIP_SEQUENTIAL not supported on Windows 7
				swapchainDesc.SwapEffect = DXGI_SWAP_EFFECT_SEQUENTIAL;
				hr = DXGIFactory->CreateSwapChain(D3DDevice, &swapchainDesc, &d3dSwapchain);
			}
			D3DCheckError(hr);

			surface = new Surface;
		#endif
		}

		QWidget::setMouseTracking(true);
		QWidget::setAcceptDrops(true);
		if (!QWidget::acceptDrops())
			WARNING("setAcceptDrops failed");

		QWidget::setAttribute(Qt::WA_KeyCompression, true);
		QWidget::setMinimumSize(100, 50);
	}

	AppWindow::~AppWindow()
	{
		if (waylandPointerLocked)
		{
			WaylandSupport::UnlockPointer(this);
			waylandPointerLocked = false;
		}
		if (vkSwapchain)
		{
			delete vkSwapchain;
			vkSwapchain = nullptr;
		}
		if (vkSurface)
		{
			delete vkSurface;
			vkSurface = nullptr;
		}
	#if API_D3D11
		delete surface;
	#endif
	}

	void AppWindow::ShowNormal()
	{
	#if OS_ANDROID
		QMainWindow::showFullScreen();
	#else
		QMainWindow::showNormal();
	#endif
	#if API_OPENGL
		if (!VK_ACTIVE && glWidget)
			glWidget->widgetRender = true;
	#endif
	}

	void AppWindow::Maximize()
	{
	#if API_OPENGL && OS_MAC
		if (!VK_ACTIVE && glWidget)
		{
			glWidget->hide(); // Mac OS fix
			QMainWindow::showMaximized();
			glWidget->show();
		}
		else
			QMainWindow::showMaximized();
	#elif OS_ANDROID
		QMainWindow::showFullScreen();
	#else
		QMainWindow::showMaximized();
	#endif

	#if API_OPENGL
		if (!VK_ACTIVE && GFX && GFX->glContext && GFX->glOffScreenSurface)
		{
			GFX->StartOffScreenRender();
			if (GFX->surface)
				GFX->surface->BeginUse();
			if (GFX->shader && GFX->shader->IsLoaded())
			{
				GFX->shader->program->bind();
				GFX->glBindVertexArray(GFX->glCurrentVboId);
			}
		}
	#endif
	}

	void AppWindow::UpdateSize()
	{
		if (newSize == QSize(0, 0))
			return;

		newSize.rwidth() *= App->scale;
		newSize.rheight() *= App->scale;
	#if OS_ANDROID
		// Phone: every app window fills the screen
		QMainWindow::showFullScreen();
	#else
		if (WaylandSupport::IsWaylandSession())
		{
			QMainWindow::resize(newSize);
			if (!isVisible())
				QMainWindow::showNormal();
		}
		else
		{
			QScreen* targetScreen = this->screen() ? this->screen() : qApp->primaryScreen();
			if (targetScreen)
				QMainWindow::setGeometry(QStyle::alignedRect(Qt::LeftToRight, Qt::AlignCenter, newSize, targetScreen->geometry()));
			else
				QMainWindow::resize(newSize);
			QTimer::singleShot(100, this, [this]()
				{
					QMainWindow::showNormal();
					QMainWindow::activateWindow();
				});
		}
	#endif

	#if API_OPENGL
		if (!VK_ACTIVE && glWidget)
			glWidget->widgetRender = true;
	#endif
		newSize = { 0, 0 };
	}

	Surface* AppWindow::GetSurface() const
	{
		if (VK_ACTIVE)
			return vkSurface;
	#if API_D3D11
		return surface;
	#else
		return glWidget->swapchain[glWidget->swapchainIndex];
	#endif
	}

	void AppWindow::Present()
	{
		if (VK_ACTIVE)
		{
			if (vkSwapchain && vkSurface)
				vkSwapchain->Present(vkSurface->frameBuffer);
			return;
		}
	#if API_D3D11
		D3DContext->OMSetRenderTargets(1, &d3dRTV, nullptr);
		D3D11_VIEWPORT viewport = { 0, 0, (float)width(), (float)height(), 0.0, 1.0 };
		D3DContext->RSSetViewports(1, &viewport);

		// Disable blending
		float blendFactor[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
		ID3D11BlendState* prevState = nullptr;
		D3DContext->OMGetBlendState(&prevState, nullptr, nullptr);
		D3DContext->OMSetBlendState(GFX->d3dNoBlendState, blendFactor, 0xFFFFFFFF);

		// Draw rendered surface (already sized to logical scaled dimensions; PR projects with surface->ortho)
		GFX->surface = surface;
		GFX->SetCulling(false);
		const bool fractionalScale = std::abs(App->scale - std::round(App->scale)) > 0.001;
		gpu_set_texfilter(fractionalScale);
		draw_surface_ext(surface->id, 0, 0, 1.0, 1.0, 0.0, -1, 1.0);
		GFX->SubmitBatch();
		GFX->SetCulling(true);

		d3dSwapchain->Present(0, 0);

		// Restore blending
		D3DContext->OMSetBlendState(prevState, blendFactor, 0xFFFFFFFF);
	#else
		// Redo frame if blocked, otherwise publish completed swapchain surface and schedule paint
		if (!App->blocked)
		{
			glWidget->presentIndex = glWidget->swapchainIndex;
			glWidget->swapchainIndex = 1 - glWidget->swapchainIndex;
			glWidget->swapPending = true;
		}
		glWidget->update();
	#endif
	}

	bool AppWindow::event(QEvent* event)
	{
		if (event->type() == QEvent::WindowActivate && !closing)
		{
			if (keyChecker)
				keyChecker->setFocus();
		}
		else if (event->type() == QEvent::WindowDeactivate && !closing)
		{
			// Clear keys and mouse lock state so Alt-Tab never leaves inputs stuck
			for (IntType key : App->keyStateMap.keys())
				App->keyStateMap[key] = {};
			for (IntType key : App->keyWinStateMap.keys())
				App->keyWinStateMap[key] = {};
			mouseDown.clear();
			mouseLocked = false;
			mouseUnlock = false;
			winMouseLockActive = false;
			mouseLockRemX = 0.0;
			mouseLockRemY = 0.0;
			mouseLockFrameDx = 0;
			mouseLockFrameDy = 0;
			if (waylandPointerLocked)
			{
				double hintX = std::clamp(waylandVirtualWrap ? waylandVirtualX : (double)mousePos.x(), 0.0, (double)std::max(0, width() - 1));
				double hintY = std::clamp(waylandVirtualWrap ? waylandVirtualY : (double)mousePos.y(), 0.0, (double)std::max(0, height() - 1));
				WaylandSupport::UnlockPointer(this, hintX, hintY);
				waylandPointerLocked = false;
				waylandVirtualWrap = false;
				waylandFrameDeltaX = 0.0;
				waylandFrameDeltaY = 0.0;
				waylandRemX = 0.0;
				waylandRemY = 0.0;
			}
			ignoreNextWarpJump = false;
		}

		return QMainWindow::event(event);
	}

	void AppWindow::resizeEvent(QResizeEvent* event)
	{
		const double s = std::clamp((double)App->scale, 0.5, 3.0);
		const QSize logicalSize(
			std::max(1, (int)std::ceil((double)width() / s)),
			std::max(1, (int)std::ceil((double)height() / s)));
		if (VK_ACTIVE)
		{
			if (vkSurface)
				vkSurface->Resize(logicalSize);
			if (vkSwapchain)
				vkSwapchain->MarkDirty();
			return;
		}
	#if API_D3D11
		surface->Resize(logicalSize);
		releaseAndReset(d3dRTV);

		D3DCheckError(d3dSwapchain->ResizeBuffers(2, width(), height(), DXGI_FORMAT_B8G8R8A8_UNORM, 0));

		// Create RTV from window swapchain backbuffer
		ID3D11Texture2D* backBufferTex = nullptr;
		d3dSwapchain->GetBuffer(0, __uuidof(ID3D11Texture2D), (LPVOID*)&backBufferTex);
		if (!backBufferTex)
			FATAL("Could not get back buffer texture");
		else
			D3DCheckError(D3DDevice->CreateRenderTargetView(backBufferTex, NULL, &d3dRTV));
		backBufferTex->Release();
	#endif
	}

	void AppWindow::closeEvent(QCloseEvent* event)
	{
		if (closing)
		{
			event->accept();
			return;
		}

		// Confirm close
		if (App->mainWindow == this)
		{
			if (!forceClose && global::_app)
			{
				if (!app_event_game_end(ScopeAny(global::_app->id)))
				{
					event->ignore();
					return;
				}
			}

			closing = true;
			if (waylandPointerLocked)
			{
				WaylandSupport::UnlockPointer(this);
				waylandPointerLocked = false;
			}
			QVector<AppWindow*> windowsCopy = App->windows;
			for (AppWindow* appWindow : windowsCopy)
			{
				if (appWindow == this)
					continue;
				appWindow->id = 0;
				appWindow->close();
			}
			App->deleteLater();
			qApp->quit();
		}
		else
		{
			closing = true;
			if (id)
				window_event_closed(id);

			if (App->mouseWindow == this)
				App->mouseWindow = App->mainWindow;
			App->windows.removeOne(this);
		}

		event->accept();
	}

	ArrType MimeDataToFiles(const QMimeData* mimeData)
	{
		ArrType files;
		if (mimeData->hasUrls())
			for (QUrl url : mimeData->urls())
				files.Append(StringType(url.toLocalFile()));

		return files;
	}

	void AppWindow::dragEnterEvent(QDragEnterEvent* event)
	{
		ArrType files = MimeDataToFiles(event->mimeData());
		if (files.Size() && window_drop_enter(ScopeAny(global::_app->id), files))
			event->accept();
		else
			event->ignore();
	}

	void AppWindow::dragMoveEvent(QDragMoveEvent* event)
	{
		ArrType files = MimeDataToFiles(event->mimeData());
		if (files.Size() && window_drop_enter(ScopeAny(global::_app->id), files))
			event->accept();
		else
			event->ignore();
	}

	void AppWindow::dropEvent(QDropEvent* event)
	{
		GFX->StartOffScreenRender();
		window_drop(ScopeAny(global::_app->id), MimeDataToFiles(event->mimeData()));
		event->acceptProposedAction();
	}

	KeyChecker::KeyChecker(QWidget* parent) : QLineEdit(parent)
	{
		QWidget::setAcceptDrops(false);
		QWidget::setContextMenuPolicy(Qt::NoContextMenu);
		QWidget::unsetCursor();
		QWidget::setAttribute(Qt::WA_MacShowFocusRect, 0);
		QLineEdit::setEchoMode(QLineEdit::NoEcho);
		QWidget::connect(this, &QLineEdit::textChanged, [this](const QString& newText)
			{
				if (!newText.isEmpty())
				{
					gmlGlobal::keyboard_string += newText;
					QSignalBlocker blocker(this);
					QLineEdit::clear();
				}
			});

		QWidget::setFocus();
		QWidget::hide();
	}

	void KeyChecker::keyPressEvent(QKeyEvent* event)
	{
		if (!event->isAutoRepeat() && event->key() == Qt::Key_F11 && event->modifiers() == Qt::NoModifier)
		{
			if (AppWin)
			{
				if (AppWin->isFullScreen())
					AppWin->ShowNormal();
				else
					AppWin->showFullScreen();
			}
			event->accept();
			return;
		}
		if (!event->isAutoRepeat())
		{
			// Send key to AppHandler
			App->SetKeyDown(event, true);
			App->SetWinKeyDown(event->nativeScanCode(), true);
		}

		const bool hasShortcutMod = (event->modifiers() & (Qt::ControlModifier | Qt::MetaModifier)) != 0;
		if (event->key() == Qt::Key_Backspace && !hasShortcutMod)
		{
			if (gmlGlobal::keyboard_string.GetLength() > 0)
				gmlGlobal::keyboard_string = gmlGlobal::keyboard_string.Left(gmlGlobal::keyboard_string.GetLength() - 1);
		}
		else if (!hasShortcutMod &&
			!event->matches(QKeySequence::Copy) && !event->matches(QKeySequence::Cut) && !event->matches(QKeySequence::Paste))
		{
			QLineEdit::keyPressEvent(event);
		}

		// Accept so Qt does not re-propagate the same QKeyEvent to AppWindow::keyPressEvent
		event->accept();
	}

	void KeyChecker::keyReleaseEvent(QKeyEvent* event)
	{
		if (!event->isAutoRepeat())
		{
			// Send key to AppHandler
			App->SetKeyDown(event, false);
			App->SetWinKeyDown(event->nativeScanCode(), false);
		}

		QLineEdit::keyReleaseEvent(event);

		// Accept so Qt does not re-propagate the same QKeyEvent to AppWindow::keyReleaseEvent
		event->accept();
	}

	void AppWindow::mousePressEvent(QMouseEvent* event)
	{
		App->mouseWindow = this;
		mousePos = event->pos();
		switch (event->button())
		{
			case Qt::LeftButton: mouseDown[mb_left] = true; break;
			case Qt::RightButton: mouseDown[mb_right] = true; break;
			case Qt::MiddleButton: mouseDown[mb_middle] = true; break;
		}
	}

	void AppWindow::mouseReleaseEvent(QMouseEvent* event)
	{
		switch (event->button())
		{
			case Qt::LeftButton: mouseDown[mb_left] = false; break;
			case Qt::RightButton: mouseDown[mb_right] = false; break;
			case Qt::MiddleButton: mouseDown[mb_middle] = false; break;
		}
		if (!mouseDown.value(mb_left) && !mouseDown.value(mb_right) && !mouseDown.value(mb_middle))
		{
			mouseUnlock = true;
			winMouseLockActive = false;
			mouseLockRemX = 0.0;
			mouseLockRemY = 0.0;
			mouseLockFrameDx = 0;
			mouseLockFrameDy = 0;
			if (waylandPointerLocked)
			{
				double hintX = std::clamp(waylandVirtualWrap ? waylandVirtualX : (double)mousePos.x(), 0.0, (double)std::max(0, width() - 1));
				double hintY = std::clamp(waylandVirtualWrap ? waylandVirtualY : (double)mousePos.y(), 0.0, (double)std::max(0, height() - 1));
				WaylandSupport::UnlockPointer(this, hintX, hintY);
				mousePos = mouseLastPos = QPoint((int)std::llround(hintX), (int)std::llround(hintY));
				mouseLocked = false;
				mouseUnlock = false;
				waylandPointerLocked = false;
				waylandVirtualWrap = false;
				waylandFrameDeltaX = 0.0;
				waylandFrameDeltaY = 0.0;
				waylandRemX = 0.0;
				waylandRemY = 0.0;
			}
		}
		ignoreNextWarpJump = false;
	}

	void AppWindow::mouseMoveEvent(QMouseEvent* event)
	{
		App->mouseWindow = this;
		if (waylandPointerLocked)
			return;
		QPoint p = event->pos();
		if (ignoreNextWarpJump)
		{
			if ((p - warpTarget).manhattanLength() <= 64)
			{
				mousePos = mouseLastPos = p;
				ignoreNextWarpJump = false;
				return;
			}
			// Ignore stale pre-warp motion events from the window edge
			if ((p - warpTarget).manhattanLength() > 200)
				return;
			ignoreNextWarpJump = false;
		}
		mousePos = p;
	}

	void AppWindow::wheelEvent(QWheelEvent* event)
	{
		if (event->angleDelta().y() < 0)
			mouseWheel = -1;
		else if (event->angleDelta().y() > 0)
			mouseWheel = 1;
		else
			mouseWheel = 0;
	}

	void AppWindow::keyPressEvent(QKeyEvent* event)
	{
		if (keyChecker)
		{
			keyChecker->keyPressEvent(event);
			return;
		}
		QMainWindow::keyPressEvent(event);
	}

	void AppWindow::keyReleaseEvent(QKeyEvent* event)
	{
		if (keyChecker)
		{
			keyChecker->keyReleaseEvent(event);
			return;
		}
		QMainWindow::keyReleaseEvent(event);
	}
}
