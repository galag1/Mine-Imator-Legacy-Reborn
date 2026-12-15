#include "Generated/GmlFunc.hpp"
#include "Generated/Scripts.hpp"

#include "AppHandler.hpp"
#include "AppWindow.hpp"
#include "Library/WaylandSupport.hpp"
#include "Render/GraphicsApiHandler.hpp"

#include <QCursor>
#include <QDesktopWidget>
#include <QGuiApplication>
#include <QScreen>

#if OS_ANDROID
#define OS_ANDROID_BOOL 1
#else
#define OS_ANDROID_BOOL 0
#endif

namespace CppProject
{
	IntType display_get_dpi_x()
	{
		QScreen* scr = (AppWin && AppWin->screen()) ? AppWin->screen() : QGuiApplication::primaryScreen();
		return scr ? (IntType)std::llround(scr->logicalDotsPerInchX()) : IntType(96);
	}

	IntType display_get_dpi_y()
	{
		QScreen* scr = (AppWin && AppWin->screen()) ? AppWin->screen() : QGuiApplication::primaryScreen();
		return scr ? (IntType)std::llround(scr->logicalDotsPerInchY()) : IntType(96);
	}

	IntType display_mouse_get_x()
	{
	#if defined(OS_WINDOWS)
		if (AppWindow::mouseEnableLock)
		{
			if (AppWin->winMouseLockActive)
			{
				int physDx = QCursor::pos().x() - AppWin->winMouseLockPhysPos.x();
				if (physDx == 0)
					return AppWin->winMouseLockLogicalPos.x();
				double totalX = AppWin->mouseLockRemX + (double)physDx / App->scale;
				return AppWin->winMouseLockLogicalPos.x() + (IntType)std::llround(totalX);
			}
			return (IntType)std::llround((double)QCursor::pos().x() / App->scale);
		}
	#endif
		if (AppWin->mouseLocked)
		{
			if (AppWin->waylandPointerLocked)
				return AppWin->mouseLockPos.x() + (IntType)std::llround(AppWin->waylandFrameDeltaX / App->scale);
			return AppWin->mouseLockPos.x() + AppWin->mouseLockFrameDx;
		}
		return (IntType)std::llround((double)AppWin->mousePos.x() / App->scale);
	}

	IntType display_mouse_get_y()
	{
	#if defined(OS_WINDOWS)
		if (AppWindow::mouseEnableLock)
		{
			if (AppWin->winMouseLockActive)
			{
				int physDy = QCursor::pos().y() - AppWin->winMouseLockPhysPos.y();
				if (physDy == 0)
					return AppWin->winMouseLockLogicalPos.y();
				double totalY = AppWin->mouseLockRemY + (double)physDy / App->scale;
				return AppWin->winMouseLockLogicalPos.y() + (IntType)std::llround(totalY);
			}
			return (IntType)std::llround((double)QCursor::pos().y() / App->scale);
		}
	#endif
		if (AppWin->mouseLocked)
		{
			if (AppWin->waylandPointerLocked)
				return AppWin->mouseLockPos.y() + (IntType)std::llround(AppWin->waylandFrameDeltaY / App->scale);
			return AppWin->mouseLockPos.y() + AppWin->mouseLockFrameDy;
		}
		return (IntType)std::llround((double)AppWin->mousePos.y() / App->scale);
	}

	void display_mouse_set(IntType x, IntType y)
	{
		const bool anyButtonDown = AppWin->mouseDown.value(mb_left) || AppWin->mouseDown.value(mb_right) || AppWin->mouseDown.value(mb_middle);
	#if defined(OS_WINDOWS)
		if (AppWindow::mouseEnableLock)
		{
			if (!anyButtonDown)
			{
				AppWin->winMouseLockActive = false;
				AppWin->mouseLockRemX = 0.0;
				AppWin->mouseLockRemY = 0.0;
				QPoint target((int)std::llround((double)x * App->scale), (int)std::llround((double)y * App->scale));
				if (QCursor::pos() != target)
					QCursor::setPos(target);
				return;
			}
			if (!AppWin->winMouseLockActive)
			{
				AppWin->winMouseLockActive = true;
				AppWin->winMouseLockLogicalPos = QPoint((int)x, (int)y);
				AppWin->winMouseLockPhysPos = QCursor::pos();
				AppWin->mouseLockRemX = 0.0;
				AppWin->mouseLockRemY = 0.0;
				return;
			}
			QPoint curPhys = QCursor::pos();
			if (x != AppWin->winMouseLockLogicalPos.x() || y != AppWin->winMouseLockLogicalPos.y())
			{
				AppWin->winMouseLockLogicalPos = QPoint((int)x, (int)y);
				AppWin->winMouseLockPhysPos = QPoint((int)std::llround((double)x * App->scale), (int)std::llround((double)y * App->scale));
				AppWin->mouseLockRemX = 0.0;
				AppWin->mouseLockRemY = 0.0;
			}
			else if (curPhys != AppWin->winMouseLockPhysPos)
			{
				double totalX = AppWin->mouseLockRemX + (double)(curPhys.x() - AppWin->winMouseLockPhysPos.x()) / App->scale;
				double totalY = AppWin->mouseLockRemY + (double)(curPhys.y() - AppWin->winMouseLockPhysPos.y()) / App->scale;
				AppWin->mouseLockRemX = totalX - (double)std::llround(totalX);
				AppWin->mouseLockRemY = totalY - (double)std::llround(totalY);
			}
			if (curPhys != AppWin->winMouseLockPhysPos)
				QCursor::setPos(AppWin->winMouseLockPhysPos);
			return;
		}
	#endif
		const bool isWayland = WaylandSupport::IsWaylandSession();
		if (isWayland && !anyButtonDown)
		{
			if (AppWin->waylandPointerLocked)
			{
				double hintX = std::clamp((double)x * App->scale, 0.0, (double)std::max(0, AppWin->width() - 1));
				double hintY = std::clamp((double)y * App->scale, 0.0, (double)std::max(0, AppWin->height() - 1));
				WaylandSupport::UnlockPointer(AppWin, hintX, hintY);
				AppWin->mousePos = AppWin->mouseLastPos = QPoint((int)std::llround(hintX), (int)std::llround(hintY));
				AppWin->waylandPointerLocked = false;
				AppWin->waylandVirtualWrap = false;
				AppWin->waylandFrameDeltaX = 0.0;
				AppWin->waylandFrameDeltaY = 0.0;
				AppWin->waylandRemX = 0.0;
				AppWin->waylandRemY = 0.0;
			}
			AppWin->mouseLocked = false;
			return;
		}
		if (!AppWin->mouseLocked)
		{
			AppWin->mouseLocked = true;
			AppWin->mouseLockPos = QPoint((int)x, (int)y);
			AppWin->mouseLockWinPos = QPoint((int)std::llround(AppWin->mousePos.x() / App->scale), (int)std::llround(AppWin->mousePos.y() / App->scale));
			if (AppWindow::mouseEnableLock && isWayland)
			{
				AppWin->waylandPointerLocked = WaylandSupport::LockPointer(AppWin);
				AppWin->waylandVirtualWrap = false;
				AppWin->waylandFrameDeltaX = 0.0;
				AppWin->waylandFrameDeltaY = 0.0;
				AppWin->waylandRemX = 0.0;
				AppWin->waylandRemY = 0.0;
			}
		}
		else if (AppWin->waylandPointerLocked)
		{
			AppWin->mouseLockPos = QPoint((int)x, (int)y);
			AppWin->waylandVirtualWrap = false;
		}
		else if (AppWindow::mouseEnableLock && !AppWin->ignoreNextWarpJump && !isWayland && !OS_ANDROID_BOOL)
		{
			const int margin = 48;
			QPoint p = AppWin->mousePos;
			if (AppWin->width() > margin * 3 && AppWin->height() > margin * 3 &&
				(p.x() < margin || p.x() > AppWin->width() - margin || p.y() < margin || p.y() > AppWin->height() - margin))
			{
				QPoint center(AppWin->width() / 2, AppWin->height() / 2);
				AppWin->warpTarget = center;
				AppWin->ignoreNextWarpJump = true;
				QCursor::setPos(AppWin->mapToGlobal(center));
				AppWin->mousePos = AppWin->mouseLastPos = center;
			}
		}
	}

	IntType display_reset(IntType, IntType)
	{
		// Do nothing
		return 0;
	}

	IntType window_get_height()
	{
		return std::max<IntType>(1, (IntType)std::ceil((double)AppWin->height() / App->scale));
	}

	IntType window_get_width()
	{
		return std::max<IntType>(1, (IntType)std::ceil((double)AppWin->width() / App->scale));
	}

	IntType window_get_x()
	{
		return (IntType)std::llround((double)AppWin->x() / App->scale);
	}

	IntType window_get_y()
	{
		return (IntType)std::llround((double)AppWin->y() / App->scale);
	}

	StringType window_handle()
	{
		// Do nothing
		return "";
	}

	void window_mouse_set(IntType x, IntType y)
	{
		if (WaylandSupport::IsWaylandSession())
		{
			if (AppWin->waylandPointerLocked && AppWin->waylandVirtualWrap)
			{
				AppWin->waylandVirtualX = (double)x * App->scale;
				AppWin->waylandVirtualY = (double)y * App->scale;
				return;
			}
			display_mouse_set(x, y);
			AppWin->mouseLockWinPos = QPoint((int)x, (int)y);
			return;
		}
		QPoint global = AppWin->mapToGlobal({ (int)std::llround(x * App->scale), (int)std::llround(y * App->scale) });
		display_mouse_set((IntType)std::llround(global.x() / App->scale), (IntType)std::llround(global.y() / App->scale));
		AppWin->mouseLockWinPos = QPoint((int)x, (int)y);
	}

	BoolType wayland_engage_virtual_wrap()
	{
		if (!AppWin || !AppWindow::mouseEnableLock || !WaylandSupport::IsWaylandSession())
			return false;
		const bool anyButtonDown = AppWin->mouseDown.value(mb_left) || AppWin->mouseDown.value(mb_right) || AppWin->mouseDown.value(mb_middle);
		if (!anyButtonDown)
			return false;
		if (AppWin->waylandPointerLocked)
		{
			if (!AppWin->waylandVirtualWrap)
			{
				AppWin->waylandVirtualWrap = true;
				AppWin->waylandVirtualX = (double)AppWin->mousePos.x();
				AppWin->waylandVirtualY = (double)AppWin->mousePos.y();
			}
			return true;
		}
		if (!WaylandSupport::LockPointer(AppWin))
			return false;
		AppWin->mouseLocked = true;
		AppWin->mouseLockWinPos = QPoint((int)std::llround(AppWin->mousePos.x() / App->scale), (int)std::llround(AppWin->mousePos.y() / App->scale));
		AppWin->waylandPointerLocked = true;
		AppWin->waylandVirtualWrap = true;
		AppWin->waylandVirtualX = (double)AppWin->mousePos.x();
		AppWin->waylandVirtualY = (double)AppWin->mousePos.y();
		AppWin->waylandFrameDeltaX = 0.0;
		AppWin->waylandFrameDeltaY = 0.0;
		AppWin->waylandRemX = 0.0;
		AppWin->waylandRemY = 0.0;
		return true;
	}

	void window_set_caption(StringType caption)
	{
		QString title = caption;
		const QString originalName = "Mine-imator";
		if (title.compare(originalName, Qt::CaseInsensitive) == 0 || title.endsWith(" - " + originalName, Qt::CaseInsensitive))
			title.replace(title.size() - originalName.size(), originalName.size(), APP_DISPLAY_NAME);
		AppWin->setWindowTitle(title);
	}

	void window_set_cursor(IntType cursor)
	{
		AppWin->setCursor(App->cursorMap[cursor]);
	}

	void window_set_min_height(IntType height)
	{
		AppWin->setMinimumHeight(height);
	}

	void window_set_min_width(IntType width)
	{
		AppWin->setMinimumWidth(width);
	}

	void window_set_rectangle(IntType, IntType, IntType, IntType)
	{
		// Do nothing
	}

	void window_set_size(IntType width, IntType height)
	{
		AppWin->newSize = { (int)width, (int)height };
	}

	IntType window_get_current()
	{
		return AppWin->id;
	}

	void window_create(IntType window, IntType x, IntType y, IntType width, IntType height)
	{
		x *= App->scale;
		y *= App->scale;
		width *= App->scale;
		height *= App->scale;
		ds_list_add({ global::window_list, window });
		GFX->SubmitBatch();
		App->addedWindows.append({ window, QRect(x, y, width, height), AppWin });
	}

	void window_close(IntType window)
	{
		for (AppWindow* win : App->windows)
		{
			if (win->id == window)
			{
				win->close();
				return;
			}
		}
	}

	BoolType window_mouse_is_active(IntType window)
	{
		return (App->mouseWindow->id == window);
	}

	void window_mouse_set_permission(BoolType enabled)
	{
		AppWindow::mouseEnableLock = enabled;
	}

	BoolType window_mouse_get_permission()
	{
		return AppWindow::mouseEnableLock;
	}

	void window_state_save(IntType window)
	{
		AppWindow* saveWin = App->mainWindow;

		for (AppWindow* win : App->windows)
			if (win->id == window)
				saveWin = win;

		int x, y, w, h;
		saveWin->geometry().getRect(&x, &y, &w, &h);
		json_save_var("rect", ArrType::From({ x, y, w, h }));
		json_save_var_bool("maximized", saveWin->isMaximized());
	}

	static QRect EnsureRectOnScreen(const QRect& rect)
	{
		QScreen* primary = QGuiApplication::primaryScreen();
		const QRect fallbackAvail = primary ? primary->availableGeometry() : QRect(0, 0, 1280, 720);
		if (rect.width() <= 0 || rect.height() <= 0)
			return fallbackAvail;

		if (WaylandSupport::IsWaylandSession())
		{
			QSize clampedSize(std::clamp(rect.width(), 320, fallbackAvail.width()),
				std::clamp(rect.height(), 240, fallbackAvail.height()));
			return QRect(QPoint(0, 0), clampedSize);
		}

		for (QScreen* screen : QGuiApplication::screens())
		{
			QRect inter = rect.intersected(screen->availableGeometry());
			if (inter.width() >= 100 && inter.height() >= 60)
				return rect;
		}
		QSize clampedSize(std::min(rect.width(), fallbackAvail.width()), std::min(rect.height(), fallbackAvail.height()));
		QPoint center = fallbackAvail.center() - QPoint(clampedSize.width() / 2, clampedSize.height() / 2);
		return QRect(center, clampedSize);
	}

	void window_state_restore(IntType window, IntType mapId)
	{
		ds_list_add({ global::window_list, window });

		const Map& map = DsMap(mapId);
		const List& rectList = DsList(map.Value("rect"));
		QRect rect = EnsureRectOnScreen(QRect(rectList.Value(0), rectList.Value(1), rectList.Value(2), rectList.Value(3)));
		BoolType maximized = map.Value("maximized").Int();
		App->addedWindows.append({ window, rect, nullptr, maximized });
	}

	void window_main_restore(VarType rect, BoolType maximize)
	{
		if (rect == null_)
			App->mainWindow->Maximize();

		else
		{
			QRect safeRect = EnsureRectOnScreen(QRect(rect[0], rect[1], rect[2], rect[3]));
			if (WaylandSupport::IsWaylandSession())
			{
				App->mainWindow->resize(safeRect.size());
				if (maximize)
					App->mainWindow->Maximize();
				else
					App->mainWindow->ShowNormal();
			}
			else
			{
				App->mainWindow->setGeometry(safeRect);
				if (maximize)
					App->mainWindow->Maximize();
			}
		}
	}
}
