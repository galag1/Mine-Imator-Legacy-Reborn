#include "AndroidTouch.hpp"

#if OS_ANDROID
#include "AppHandler.hpp"
#include "AppWindow.hpp"

#include <QApplication>
#include <QElapsedTimer>
#include <QGridLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QMouseEvent>
#include <QPainter>
#include <QPointer>
#include <QPropertyAnimation>
#include <QPushButton>
#include <QScreen>
#include <QSettings>
#include <QTimer>
#include <QTouchEvent>
#include <QVBoxLayout>
#include <QWheelEvent>
#include <QWindow>
#include <cmath>
#if HAVE_QT_ANDROIDEXTRAS
#include <QtAndroid>
#endif

using namespace CppProject;

namespace
{
	int pendingRequest = AndroidTouch::REQ_NONE;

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

	// 0 = landscape, 1 = portrait
	void ApplyOrientation(int o)
	{
	#if HAVE_QT_ANDROIDEXTRAS
		const int value = (o == 1) ? 7 /* SENSOR_PORTRAIT */ : 6 /* SENSOR_LANDSCAPE */;
		QtAndroid::runOnAndroidThread([value]()
		{
			QtAndroid::androidActivity().callMethod<void>("setRequestedOrientation", "(I)V", value);
		});
	#else
		(void)o;
	#endif
	}

	// ------------------------------------------------------------------
	// Big menu panel
	// ------------------------------------------------------------------
	class BallMenu : public QWidget
	{
	public:
		explicit BallMenu(QWidget* parent) : QWidget(parent)
		{
			setAttribute(Qt::WA_StyledBackground, true);
			setObjectName("miMenu");
			setStyleSheet(QString(
				"#miMenu { background: rgba(22, 24, 30, 238); border-radius: %1px; }"
				"QLabel { color: rgba(255,255,255,150); font-size: %2px; font-weight: 700; padding-left: %3px; }"
				"QPushButton { color: white; border: none; border-radius: %4px; font-size: %5px; font-weight: 600; padding: 0 %3px; }"
				"QPushButton[sec=\"quick\"] { background: #2f7d3a; }"
				"QPushButton[sec=\"add\"] { background: #6a3fb5; }"
				"QPushButton[sec=\"tools\"] { background: #1f6fa8; }"
				"QPushButton[sec=\"menu\"] { background: #b5652a; }"
				"QPushButton[sec=\"app\"] { background: #444a55; }"
				"QPushButton:pressed { background: #8fd16f; color: #10200c; }")
				.arg(Dp(18)).arg(Dp(10)).arg(Dp(4)).arg(Dp(12)).arg(Dp(12)));

			grid = new QGridLayout(this);
			grid->setContentsMargins(Dp(12), Dp(10), Dp(12), Dp(12));
			grid->setHorizontalSpacing(Dp(7));
			grid->setVerticalSpacing(Dp(6));

			Section("QUICK");
			Add("quick", "Undo",     [] { SendShortcut(Qt::Key_Z, Qt::ControlModifier); });
			Add("quick", "Redo",     [] { SendShortcut(Qt::Key_Y, Qt::ControlModifier); });
			Add("quick", "Play",     [] { SendShortcut(Qt::Key_Space, Qt::NoModifier); });
			Add("quick", "Keyframe", [] { SendShortcut(Qt::Key_Q, Qt::ControlModifier); });
			Add("quick", "Save",     [] { SendShortcut(Qt::Key_S, Qt::ControlModifier); });

			Section("ADD");
			Add("add", "Character / Block", [] { pendingRequest = AndroidTouch::REQ_BENCH; });
			Add("add", "Import file",       [] { SendShortcut(Qt::Key_I, Qt::ControlModifier); });
			Add("add", "Duplicate",         [] { SendShortcut(Qt::Key_D, Qt::ControlModifier); });
			Add("add", "Delete",            [] { SendShortcut(Qt::Key_R, Qt::ControlModifier); });

			Section("TOOLS");
			Add("tools", "Select", [] { SendShortcut(Qt::Key_W, Qt::NoModifier); });
			Add("tools", "Move",   [] { SendShortcut(Qt::Key_G, Qt::NoModifier); });
			Add("tools", "Rotate", [] { SendShortcut(Qt::Key_R, Qt::NoModifier); });
			Add("tools", "Scale",  [] { SendShortcut(Qt::Key_S, Qt::NoModifier); });
			Add("tools", "Bend",   [] { SendShortcut(Qt::Key_B, Qt::NoModifier); });

			Section("MENUS (all Mine-imator features)");
			Add("menu", "File",   [] { pendingRequest = AndroidTouch::REQ_FILE; });
			Add("menu", "Edit",   [] { pendingRequest = AndroidTouch::REQ_EDIT; });
			Add("menu", "Render", [] { pendingRequest = AndroidTouch::REQ_RENDER; });
			Add("menu", "View",   [] { pendingRequest = AndroidTouch::REQ_VIEW; });
			Add("menu", "Help",   [] { pendingRequest = AndroidTouch::REQ_HELP; });

			Section("APP");
			Add("app", "Advanced mode", [] { pendingRequest = AndroidTouch::REQ_ADVANCED; });
			Add("app", "Rotate screen", []
			{
				QSettings s;
				const int o = s.value("android/orientation", 0).toInt() == 0 ? 1 : 0;
				s.setValue("android/orientation", o);
				ApplyOrientation(o);
			});
			Add("app", "Close", [] {});
			hide();
		}

		void ShowCentered()
		{
			QWidget* p = parentWidget();
			if (!p)
				return;
			adjustSize();
			const int w = std::min(width(), p->width() - Dp(16));
			const int h = std::min(height(), p->height() - Dp(16));
			resize(w, h);
			move((p->width() - w) / 2, (p->height() - h) / 2);
			show();
			raise();
		}

	private:
		void Section(const QString& title)
		{
			if (col != 0)
			{
				row++;
				col = 0;
			}
			auto* l = new QLabel(title, this);
			grid->addWidget(l, row++, 0, 1, cols);
		}

		template<typename F> void Add(const char* sec, const QString& text, F fn)
		{
			auto* b = new QPushButton(text, this);
			b->setProperty("sec", sec);
			b->setFocusPolicy(Qt::NoFocus);
			b->setMinimumSize(Dp(96), Dp(46));
			connect(b, &QPushButton::clicked, this, [this, fn]()
			{
				hide();
				fn();
			});
			grid->addWidget(b, row, col);
			if (++col >= cols)
			{
				col = 0;
				row++;
			}
		}

		QGridLayout* grid = nullptr;
		int row = 0, col = 0;
		const int cols = 5;
	};

	// ------------------------------------------------------------------
	// Assistive ball
	// ------------------------------------------------------------------
	class AssistiveBall : public QWidget
	{
	public:
		explicit AssistiveBall(QWidget* parent) : QWidget(parent)
		{
			setFixedSize(Dp(54), Dp(54));
			setAttribute(Qt::WA_TranslucentBackground, true);
			menu = new BallMenu(parent);
			QSettings s;
			rel = QPointF(s.value("android/ballX", 0.0).toDouble(), s.value("android/ballY", 0.35).toDouble());
		}

		BallMenu* Menu() const { return menu; }

		void Place()
		{
			QWidget* p = parentWidget();
			if (!p)
				return;
			const int x = (int)std::lround(rel.x() * (p->width() - width()));
			const int y = (int)std::lround(rel.y() * (p->height() - height()));
			move(std::clamp(x, 0, std::max(0, p->width() - width())), std::clamp(y, 0, std::max(0, p->height() - height())));
			raise();
			if (menu->isVisible())
				menu->ShowCentered();
		}

	protected:
		void paintEvent(QPaintEvent*) override
		{
			QPainter p(this);
			p.setRenderHint(QPainter::Antialiasing, true);
			const QRectF r = QRectF(rect()).adjusted(2, 2, -2, -2);
			p.setPen(QPen(QColor(120, 210, 90, dragging ? 255 : 220), Dp(3)));
			p.setBrush(QColor(20, 22, 28, menu->isVisible() ? 245 : 190));
			p.drawEllipse(r);
			// three lines icon
			p.setPen(QPen(QColor(255, 255, 255, 235), Dp(3), Qt::SolidLine, Qt::RoundCap));
			const double cx = r.center().x(), cy = r.center().y(), w = r.width() * 0.22;
			for (int i = -1; i <= 1; i++)
				p.drawLine(QPointF(cx - w, cy + i * Dp(7)), QPointF(cx + w, cy + i * Dp(7)));
		}

		void mousePressEvent(QMouseEvent* e) override
		{
			pressPos = e->globalPos();
			startPos = pos();
			dragging = false;
		}

		void mouseMoveEvent(QMouseEvent* e) override
		{
			const QPoint d = e->globalPos() - pressPos;
			if (!dragging && d.manhattanLength() > Dp(8))
				dragging = true;
			if (dragging && parentWidget())
			{
				QPoint np = startPos + d;
				np.setX(std::clamp(np.x(), 0, parentWidget()->width() - width()));
				np.setY(std::clamp(np.y(), 0, parentWidget()->height() - height()));
				move(np);
				update();
			}
		}

		void mouseReleaseEvent(QMouseEvent*) override
		{
			QWidget* par = parentWidget();
			if (!dragging)
			{
				if (menu->isVisible())
					menu->hide();
				else
					menu->ShowCentered();
				raise();
				update();
				return;
			}
			dragging = false;
			if (!par)
				return;
			// Snap to the nearest side
			const int targetX = (x() + width() / 2 < par->width() / 2) ? 0 : par->width() - width();
			auto* anim = new QPropertyAnimation(this, "pos", this);
			anim->setDuration(180);
			anim->setEasingCurve(QEasingCurve::OutCubic);
			anim->setEndValue(QPoint(targetX, y()));
			anim->start(QAbstractAnimation::DeleteWhenStopped);
			rel = QPointF(targetX == 0 ? 0.0 : 1.0, par->height() > height() ? (double)y() / (par->height() - height()) : 0.0);
			QSettings s;
			s.setValue("android/ballX", rel.x());
			s.setValue("android/ballY", rel.y());
			update();
		}

	private:
		QPointer<BallMenu> menu;
		QPointF rel;
		QPoint pressPos, startPos;
		bool dragging = false;
	};

	QPointer<AssistiveBall> ball;

	void EnsureBall()
	{
		AppWindow* w = MainWin();
		if (!w || !w->isVisible())
			return;
		if (!ball || ball->parentWidget() != w)
		{
			ball = new AssistiveBall(w);
			ball->show();
		}
		ball->Place();
	}

	bool OverOverlay(AppWindow* target, QPoint screenPos)
	{
		if (!ball || ball->parentWidget() != target)
			return false;
		if (ball->isVisible() && ball->rect().contains(ball->mapFromGlobal(screenPos)))
			return true;
		BallMenu* m = ball->Menu();
		return m && m->isVisible() && m->rect().contains(m->mapFromGlobal(screenPos));
	}

	// ------------------------------------------------------------------
	// Touch -> mouse / gestures on the Mine-imator canvas
	// ------------------------------------------------------------------
	class TouchFilter : public QObject
	{
	public:
		bool eventFilter(QObject* obj, QEvent* ev) override
		{
			const QEvent::Type t = ev->type();
			if (t == QEvent::Resize && ball && obj == ball->parentWidget())
				QTimer::singleShot(0, []() { if (ball) ball->Place(); });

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

			if (t == QEvent::TouchBegin)
			{
				const QPoint sp = pts.first().screenPos().toPoint();
				// Ball / menu handle their own taps (Qt turns them into mouse events)
				overlayTouch = OverOverlay(target, sp);
				if (overlayTouch)
					return false;
				// Tap outside the open menu closes it
				if (ball && ball->Menu() && ball->Menu()->isVisible())
				{
					ball->Menu()->hide();
					ball->update();
					swallow = true;
					ev->accept();
					return true;
				}
				swallow = false;
			}
			if (overlayTouch)
			{
				if (t == QEvent::TouchEnd || t == QEvent::TouchCancel)
					overlayTouch = false;
				return false;
			}
			if (swallow)
			{
				if (t == QEvent::TouchEnd || t == QEvent::TouchCancel)
					swallow = false;
				ev->accept();
				return true;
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
			QTimer::singleShot(40, this, [this, g]()
			{
				if (g != gen || mode != Mode::Single)
					return;
				Mouse(QEvent::MouseButtonPress, last, Qt::LeftButton, Qt::LeftButton);
				leftDown = true;
				pressClock.start();
				if (endPending)
					ScheduleLeftRelease();
			});
			QTimer::singleShot(550, this, [this, g]()
			{
				if (g != gen || mode != Mode::Single || moved || endPending)
					return;
				longPressed = true;
				ReleaseLeft();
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
			const int delay = std::max(0, 60 - (int)pressClock.elapsed());
			QTimer::singleShot(delay, this, [this, g]()
			{
				if (g != gen)
					return;
				ReleaseLeft();
				mode = Mode::None;
			});
		}

		void ReleaseLeft()
		{
			if (!leftDown)
				return;
			Mouse(QEvent::MouseButtonRelease, last, Qt::LeftButton, Qt::NoButton);
			leftDown = false;
		}

		void StartTwo(QPoint c, double dist)
		{
			++gen;
			ReleaseLeft();
			mode = Mode::Two;
			twoCenter = c;
			pinchRef = dist;
			panning = false;
			Mouse(QEvent::MouseMove, c, Qt::NoButton, Qt::NoButton);
		}

		void MoveTwo(QPoint c, double dist)
		{
			const double step = Dp(26);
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
			}
		}

		QPointer<AppWindow> win;
		Mode mode = Mode::None;
		QPoint start, last, twoCenter;
		double pinchRef = 0.0;
		bool moved = false, longPressed = false, endPending = false, leftDown = false, panning = false;
		bool overlayTouch = false, swallow = false;
		QElapsedTimer pressClock;
		int gen = 0;
	};
}

namespace AndroidTouch
{
	void Install()
	{
		QCoreApplication::setOrganizationName("KikeyDeveloper");
		qApp->installEventFilter(new TouchFilter);
		QSettings s;
		if (s.value("android/orientation", 0).toInt() == 1)
			ApplyOrientation(1);
		QTimer* t = new QTimer(qApp);
		QObject::connect(t, &QTimer::timeout, []() { EnsureBall(); });
		t->start(700);
	}

	int TakeRequest()
	{
		const int r = pendingRequest;
		pendingRequest = REQ_NONE;
		return r;
	}
}
#else
namespace AndroidTouch
{
	void Install() {}
	int TakeRequest() { return REQ_NONE; }
}
#endif
