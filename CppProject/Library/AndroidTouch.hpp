#pragma once

// Phone layer for Mine-imator (Android only):
//  - touch -> mouse: tap/drag = left, long press = right click,
//    2-finger drag = pan, pinch = zoom
//  - "assistive ball": a draggable floating button that opens a big, simple
//    menu with every Mine-imator feature (menus, workbench, tools, timeline)
namespace AndroidTouch
{
	void Install();

	// Requests that must run inside the Mine-imator frame (handled in toolbar_draw)
	enum Request
	{
		REQ_NONE = 0,
		REQ_FILE,
		REQ_EDIT,
		REQ_RENDER,
		REQ_VIEW,
		REQ_HELP,
		REQ_BENCH,
		REQ_ADVANCED
	};
	int TakeRequest();
}
