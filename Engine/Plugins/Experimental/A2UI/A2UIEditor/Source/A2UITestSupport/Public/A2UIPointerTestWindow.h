// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/UnrealString.h"
#include "HAL/Platform.h"
#include "Math/Vector2D.h"
#include "Templates/SharedPointer.h"

class SWidget;
class SWindow;
struct FKey;

namespace UE::A2UI
{

/**
 * A window over a widget that takes pointer and key input as the platform sends it, so Slate's own hit testing, drag
 * detection, drag over and drop run. For tests and tools: a headless editor (-nullrhi) has no pointer, and Slate skips
 * painting when it cannot render, which leaves the hit test grid empty; the window paints itself on Redraw all the
 * same. One at a time: the pointer is Slate's cursor.
 */
class A2UITESTSUPPORT_API FA2UIPointerTestWindow
{
public:
	/** Opens a window of ClientSize over Content and paints it once. */
	explicit FA2UIPointerTestWindow(const TSharedRef<SWidget>& Content, const FVector2D& ClientSize = FVector2D(900.0, 700.0));

	/** Lets go of the button if it is down, cancelling the drag it holds, takes the keyboard focus out of the window and closes it. */
	~FA2UIPointerTestWindow();

	FA2UIPointerTestWindow(const FA2UIPointerTestWindow&) = delete;
	FA2UIPointerTestWindow& operator=(const FA2UIPointerTestWindow&) = delete;

	/** Lays out and paints the window; call it after the content changed and before the pointer is used again. */
	void Redraw();

	/** A point of a painted widget in screen space: Coordinates go from 0,0 at its top left to 1,1 at its bottom right. */
	static FVector2f GetPoint(const TSharedRef<SWidget>& Widget, const FVector2f& Coordinates = FVector2f(0.5f, 0.5f));

	/** True when a press at Position would be routed through Widget. */
	bool IsUnderPointer(const TSharedRef<SWidget>& Widget, const FVector2f& Position) const;

	/** Presses the left button at Position, in screen space. */
	void Press(const FVector2f& Position);

	/** Moves the pointer to Position, in screen space, with the button as Press or Release left it. */
	void MoveTo(const FVector2f& Position);

	/** Lets go of the left button where the pointer is. */
	void Release();

	/** Presses and moves down past the drag threshold, in two steps as a hand does; true when Slate is then dragging. */
	bool PressAndPull(const FVector2f& Position);

	/** Pulls From's centre, moves to To's centre and lets go; false when no drag started. */
	bool Drag(const TSharedRef<SWidget>& From, const TSharedRef<SWidget>& To);

	/** Sends Key down then up, with no modifier, to the widget that has the keyboard focus. */
	void PressKey(const FKey& Key, uint32 KeyCode);

	/** PressKey for Escape, which cancels a drag. */
	void PressEscape();

	/** PressKey for Enter. */
	void PressEnter();

	/** Types a character into the widget that has the keyboard focus. */
	void Type(TCHAR Character);

	/** How many boxes the window paints exactly over the widget: a drop indicator is one, drawn over the row it marks. */
	int32 CountBoxesPaintedOver(const TSharedRef<SWidget>& Widget);

	/**
	 * Saves a picture of the window as Name.png, and of the drag tooltip as Name-tooltip.png while a drag is on, in the
	 * folder the command line names with -A2UIScreenshots=. False, and nothing saved, without that folder or without a
	 * renderer: run the editor with -RenderOffscreen in place of -nullrhi to get pictures.
	 */
	bool SaveScreenshot(const FString& Name);

private:
	TSharedRef<SWindow> Window;
	FVector2f LastPosition = FVector2f::ZeroVector;
	bool bPressed = false;
};

} // namespace UE::A2UI
