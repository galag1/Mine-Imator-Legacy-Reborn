#include "AndroidTouch.hpp"

#if OS_ANDROID
#include "AppHandler.hpp"
#include "AppWindow.hpp"

#include <QApplication>
#include <QElapsedTimer>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QPointer>
#include <QPushButton>
#include <QScreen>
#include <QTimer>
#include <QTouchEvent>
#include <QVBoxLayout>
#include <QWheelEvent>
#include <QWindow>
#include <cmath>

using namespace CppProject;

namespace
{
	// Density-independent pixels -> physical pixels
	int Dp(double dp)
	{
		QScreen* scr = QGuiApplication::primaryScreen();
		double dpi = scr ? scr->physicalDotsPerInch() : 160.0;
		if (!std::isfinite(dpi) || dpi < 100.0)
			dpi = 160.0;
		return (int)std::lround(dp * dpi / 160.0);
	}

	AppWindow* MainWin()
	{
		return AppHandler::handler ? AppHandler::handler->mainWindow : nullptr;
	}

	// Press and release a key combination on the main window, held for a few frames
	void SendShortcut(Qt::Key key, Qt::KeyboardModifiers mods)
	{
		AppWindow* w = MainWin();
		if (!w)
			return;
		QPointer<AppWindow> pw = w;
		if (mods & Qt::ControlModifier)
		{
			QKeyEvent e(QEvent::KeyPress, Qt::Key_Control, Qt::ControlModifier);
			QCoreApplication::sendEvent(w, &e);
		}
		if (mods & Qt::ShiftModifier)
		{
			QKeyEvent e(QEvent::KeyPress, Qt::Key_Shift, mods);
			QCoreApplication::sendEvent(w, &e);
		}
		QString text;
		if (key >= Qt::Key_A && key <= Qt::Key_Z && !(mods & Qt::ControlModifier))
			text = QString(QChar('a' + (key - Qt::Key_A)));
		else if (key == Qt::Key_Space)
			text = " ";
		QKeyEvent down(QEvent::KeyPress, key, mods, text);
		QCoreApplication::sendEvent(w, &down);
		QTimer::singleShot(110, [pw, key, mods, text]()
		{
			if (!pw)
				return;
			QKeyEvent up(QEvent::KeyRelease, key, mods, text);
			QCoreApplication::sendEvent(pw, &up);
			if (mods & Qt::ShiftModifier)
			{
				QKeyEvent e(QEvent::KeyRelease, Qt::Key_Shift, mods & ~Qt::ShiftModifier);
				QCoreApplication::sendEvent(pw, &e);
			}
			if (mods & Qt::ControlModifier)
			{
				QKeyEvent e(QEvent::KeyRelease, Qt::Key_Control, Qt::NoModifier);
				QCoreApplication::sendEvent(pw, &e);
			}
		});
	}

	// ------------------------------------------------------------------
	// Floating toolbar
	// ------------------------------------------------------------------
	class TouchToolbar : public QWidget
	{
	public:
		explicit TouchToolbar(QWidget* parent) : QWidget(parent)
		{
			setAttribute(Qt::WA_StyledBackground, true);
			setObjectName("miTouchBar");
			const int btn = Dp(46);
			const int radius = Dp(14);
			setStyleSheet(QString(
				"#miTouchBar { background: rgba(28, 30, 36, 215); border-radius: %1px; }"
				"QPushButton { color: white; background: rgba(255,255,255,22); border: none;"
				"  border-radius: %2px; font-size: %3px; font-weight: 600; }"
				"QPushButton:pressed { background: rgba(110, 200, 90, 200); }"
				"QPushButton:checked { background: rgba(110, 200, 90, 160); }"
				"QPushButton#miToggle { background: rgba(110, 200, 90, 230); }")
				.arg(radius).arg(Dp(11)).arg(Dp(11)));

			auto* lay = new QVBoxLayout(this);
			lay->setContentsMargins(Dp(6), Dp(6), Dp(6), Dp(6));
			lay->setSpacing(Dp(5));

			toggle = new QPushButton(QString::fromUtf8("\xe2\x98\xb0"), this); // ☰
			toggle->setObjectName("miToggle");
			toggle->setFixedSize(btn, btn);
			lay->addWidget(toggle);
			connect(toggle, &QPushButton::clicked, this, [this]() { SetOpen(!open); });

			struct Item { const char* label; Qt::Key key; Qt::KeyboardModifiers mods; };
			const Item items[] = {
				{ "Undo",   Qt::Key_Z,     Qt::ControlModifier },
				{ "Redo",   Qt::Key_Y,     Qt::ControlModifier },
				{ "Play",   Qt::Key_Space, Qt::NoModifier },
				{ "Key+",   Qt::Key_Q,     Qt::ControlModifier },
				{ "Move",   Qt::Key_G,     Qt::NoModifier },
				{ "Rotate", Qt::Key_R,     Qt::NoModifier },
				{ "Scale",  Qt::Key_S,     Qt::NoModifier },
				{ "Import", Qt::Key_I,     Qt::ControlModifier },
				{ "Save",   Qt::Key_S,     Qt::ControlModifier },
			};
			for (const Item& it : items)
			{
				auto* b = new QPushButton(it.label, this);
				b->setFixedSize(btn, btn);
				b->setFocusPolicy(Qt::NoFocus);
				const Qt::Key key = it.key;
				const Qt::KeyboardModifiers mods = it.mods;
				connect(b, &QPushButton::clicked, this, [key, mods]() { SendShortcut(key, mods); });
				lay->addWidget(b);
				buttons.append(b);
			}
			toggle->setFocusPolicy(Qt::NoFocus);
			SetOpen(true);
		}

		void SetOpen(bool o)
		{
			open = o;
			for (QPushButton* b : buttons)
				b->setVisible(open);
			adjustSize();
			Place();
		}

		void Place()
		{
			QWidget* p = parentWidget();
			if (!p)
				return;
			adjustSize();
			// Left edge, vertically centered (below the workbench / tool icons)
			int y = std::max(Dp(8), (p->height() - height()) / 2);
			move(Dp(6), y);
			raise();
		}

	private:
		QPushButton* toggle = nullptr;
		QVector<QPushButton*> buttons;
		bool open = true;
	};

	QPointer<TouchToolbar> toolbar;

	void EnsureToolbar()
	{
		AppWindow* w = MainWin();
		if (!w || !w->isVisible())
			return;
		if (!toolbar || toolbar->parentWidget() != w)
		{
			toolbar = new TouchToolbar(w);
			toolbar->show();
		}
		toolbar->Place();
	}

	// ------------------------------------------------------------------
	// Touch -> mouse / gestures
	// ------------------------------------------------------------------
	class TouchFilter : public QObject
	{
	public:
		bool eventFilter(QObject* obj, QEvent* ev) override
		{
			const QEvent::Type t = ev->type();
			if (t == QEvent::Resize && toolbar && obj == toolbar->parentWidget())
				QTimer::singleShot(0, []() { if (toolbar) toolbar->Place(); });

			if (t != QEvent::TouchBegin && t != QEvent::TouchUpdate && t != QEvent::TouchEnd && t != QEvent::TouchCancel)
				return false;
			QWindow* qw = qobject_cast<QWindow*>(obj);
			if (!qw || !AppHandler::handler)
				return false;
			AppWindow* target = nullptr;
			for (AppWindow* w : AppHandler::handler->windows)
				if (w && w->windowHandle() == qw)
				{
					target = w;
					break;
				}
			if (!target)
				return false;

			QTouchEvent* te = static_cast<QTouchEvent*>(ev);
			const QList<QTouchEvent::TouchPoint>& pts = te->touchPoints();
			if (pts.isEmpty())
				return false;

			// Let the floating toolbar get its own (synthesized) taps
			if (toolbar && toolbar->isVisible() && toolbar->parentWidget() == target && mode == Mode::None && t == QEvent::TouchBegin)
			{
				QPoint lp = toolbar->mapFromGlobal(pts.first().screenPos().toPoint());
				if (toolbar->rect().contains(lp))
					return false;
			}

			win = target;
			int active = 0;
			QPointF sum;
			for (const auto& p : pts)
				if (p.state() != Qt::TouchPointReleased)
				{
					active++;
					sum += p.screenPos();
				}

			if (logCount < 20)
			{
				logCount++;
				Printer::Line("Touch " + QString::number((int)t) + " points " + QString::number(active));
			}

			if (t == QEvent::TouchBegin)
				StartSingle(pts.first().screenPos().toPoint());
			else if (t == QEvent::TouchCancel || active == 0)
				EndAll();
			else if (active >= 2)
			{
				const QPointF c = sum / active;
				const QPointF a = pts[0].screenPos(), b = pts[1].screenPos();
				const double dist = std::hypot(a.x() - b.x(), a.y() - b.y());
				if (mode != Mode::Two)
					StartTwo(c.toPoint(), dist);
				else
					MoveTwo(c.toPoint(), dist);
			}
			else if (mode == Mode::Single)
				MoveSingle(pts.first().screenPos().toPoint());

			ev->accept();
			return true;
		}

	private:
		enum class Mode { None, Single, Two };

		void Mouse(QEvent::Type type, QPoint screenPos, Qt::MouseButton button, Qt::MouseButtons buttons, Qt::KeyboardModifiers mods = Qt::NoModifier)
		{
			if (!win)
				return;
			QMouseEvent me(type, QPointF(win->mapFromGlobal(screenPos)), QPointF(screenPos), button, buttons, mods);
			QCoreApplication::sendEvent(win, &me);
		}

		void Key(QEvent::Type type, Qt::Key key, Qt::KeyboardModifiers mods)
		{
			if (!win)
				return;
			QKeyEvent ke(type, key, mods);
			QCoreApplication::sendEvent(win, &ke);
		}

		// ---- one finger ----
		void StartSingle(QPoint p)
		{
			ReleaseLeft();
			mode = Mode::Single;
			start = last = p;
			moved = false;
			longPressed = false;
			endPending = false;
			const int g = ++gen;
			Mouse(QEvent::MouseMove, p, Qt::NoButton, Qt::NoButton);
			// Press a little later so the UI sees the hover first
			QTimer::singleShot(45, this, [this, g]()
			{
				if (g != gen || mode != Mode::Single)
					return;
				Mouse(QEvent::MouseButtonPress, last, Qt::LeftButton, Qt::LeftButton);
				leftDown = true;
				pressClock.start();
				if (endPending)
					ScheduleLeftRelease();
			});
			// Long press = right click
			QTimer::singleShot(550, this, [this, g]()
			{
				if (g != gen || mode != Mode::Single || moved || endPending)
					return;
				longPressed = true;
				ReleaseLeft(true);
				Mouse(QEvent::MouseButtonPress, last, Qt::RightButton, Qt::RightButton);
				QTimer::singleShot(70, this, [this]()
				{
					Mouse(QEvent::MouseButtonRelease, last, Qt::RightButton, Qt::NoButton);
				});
			});
		}

		void MoveSingle(QPoint p)
		{
			if ((p - start).manhattanLength() > Dp(10))
				moved = true;
			last = p;
			if (longPressed)
				return;
			Mouse(QEvent::MouseMove, p, Qt::NoButton, leftDown ? Qt::LeftButton : Qt::NoButton);
		}

		void ScheduleLeftRelease()
		{
			const int g = gen;
			const int delay = std::max(0, 70 - (int)pressClock.elapsed());
			QTimer::singleShot(delay, this, [this, g]()
			{
				if (g != gen)
					return;
				ReleaseLeft();
				mode = Mode::None;
			});
		}

		void ReleaseLeft(bool cancelOutside = false)
		{
			if (!leftDown)
				return;
			Mouse(QEvent::MouseButtonRelease, last, Qt::LeftButton, Qt::NoButton);
			leftDown = false;
			(void)cancelOutside;
		}

		// ---- two fingers: drag = pan (Shift + left drag), pinch = zoom (wheel) ----
		void StartTwo(QPoint c, double dist)
		{
			++gen; // cancels pending single-finger press / long press
			ReleaseLeft();
			mode = Mode::Two;
			twoCenter = c;
			pinchRef = dist;
			panning = false;
			Mouse(QEvent::MouseMove, c, Qt::NoButton, Qt::NoButton);
		}

		void MoveTwo(QPoint c, double dist)
		{
			// Pinch zoom
			const double step = Dp(28);
			while (dist - pinchRef > step)
			{
				Wheel(c, 120);
				pinchRef += step;
			}
			while (pinchRef - dist > step)
			{
				Wheel(c, -120);
				pinchRef -= step;
			}

			// Pan
			if (!panning && (c - twoCenter).manhattanLength() > Dp(12))
			{
				panning = true;
				Key(QEvent::KeyPress, Qt::Key_Shift, Qt::ShiftModifier);
				Mouse(QEvent::MouseMove, twoCenter, Qt::NoButton, Qt::NoButton, Qt::ShiftModifier);
				Mouse(QEvent::MouseButtonPress, twoCenter, Qt::LeftButton, Qt::LeftButton, Qt::ShiftModifier);
			}
			if (panning)
				Mouse(QEvent::MouseMove, c, Qt::NoButton, Qt::LeftButton, Qt::ShiftModifier);
			last = c;
		}

		void Wheel(QPoint c, int delta)
		{
			if (!win)
				return;
			const QPointF lp = win->mapFromGlobal(c);
			QWheelEvent we(lp, QPointF(c), QPoint(0, 0), QPoint(0, delta), Qt::NoButton, Qt::NoModifier, Qt::NoScrollPhase, false);
			QCoreApplication::sendEvent(win, &we);
		}

		void EndAll()
		{
			if (mode == Mode::Two)
			{
				if (panning)
				{
					Mouse(QEvent::MouseButtonRelease, last, Qt::LeftButton, Qt::NoButton, Qt::ShiftModifier);
					Key(QEvent::KeyRelease, Qt::Key_Shift, Qt::NoModifier);
				}
				panning = false;
				mode = Mode::None;
				++gen;
				return;
			}
			if (mode == Mode::Single)
			{
				endPending = true;
				if (longPressed)
				{
					mode = Mode::None;
					++gen;
				}
				else if (leftDown)
					ScheduleLeftRelease();
				// else: the delayed press will see endPending and release right after
			}
		}

		QPointer<AppWindow> win;
		Mode mode = Mode::None;
		QPoint start, last, twoCenter;
		double pinchRef = 0.0;
		bool moved = false, longPressed = false, endPending = false, leftDown = false, panning = false;
		QElapsedTimer pressClock;
		int gen = 0, logCount = 0;
	};
}

namespace AndroidTouch
{
	void Install()
	{
		qApp->installEventFilter(new TouchFilter);
		// Add the toolbar once the main window is up, and keep it on top
		QTimer* t = new QTimer(qApp);
		QObject::connect(t, &QTimer::timeout, []() { EnsureToolbar(); });
		t->start(700);
	}
}
#else
namespace AndroidTouch
{
	void Install() {}
}
#endif
