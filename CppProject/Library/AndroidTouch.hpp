#pragma once

// Phone touch layer for Mine-imator (Android only):
//  - 1 finger: tap / drag = left mouse (select, gizmos, orbit view)
//  - long press: right click
//  - 2 fingers: drag = pan view (Shift + drag), pinch = zoom (mouse wheel)
//  - floating toolbar with big buttons (undo, redo, play, keyframe, save, import, tools)
namespace AndroidTouch
{
	void Install();
}
