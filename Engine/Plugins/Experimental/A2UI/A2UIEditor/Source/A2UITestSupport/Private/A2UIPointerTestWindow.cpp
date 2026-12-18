// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "A2UIPointerTestWindow.h"

#include "Containers/Set.h"
#include "Framework/Application/SlateApplication.h"
#include "HAL/IConsoleManager.h"
#include "ImageCore.h"
#include "ImageUtils.h"
#include "Input/Events.h"
#include "InputCoreTypes.h"
#include "Layout/Geometry.h"
#include "Layout/WidgetPath.h"
#include "Math/Color.h"
#include "Math/IntVector.h"
#include "Misc/App.h"
#include "Misc/CommandLine.h"
#include "Misc/Parse.h"
#include "Misc/Paths.h"
#include "Misc/ScopeExit.h"
#include "Rendering/DrawElements.h"
#include "Styling/WidgetStyle.h"
#include "Widgets/SWidget.h"
#include "Widgets/SWindow.h"

namespace UE::A2UI
{

namespace PointerTestWindowPrivate
{

static FPointerEvent MakePointerEvent(const FVector2f& Position, const FVector2f& LastPosition, bool bPressed, const FKey& EffectingButton)
{
	TSet<FKey> PressedButtons;
	if (bPressed)
	{
		PressedButtons.Add(EKeys::LeftMouseButton);
	}
	return FPointerEvent(FSlateApplication::CursorPointerIndex, Position, LastPosition, PressedButtons, EffectingButton, 0.0f, FModifierKeysState());
}

static bool SaveWindowPicture(const TSharedRef<SWindow>& Window, const FString& Filename)
{
	// What the pointer just changed, such as a pane built for a new selection or a longer tooltip, is laid out by a
	// paint and only drawn right by the next.
	FSlateApplication::Get().ForceRedrawWindow(Window);
	FSlateApplication::Get().ForceRedrawWindow(Window);

	TArray<FColor> Pixels;
	FIntVector Size = FIntVector::ZeroValue;
	if (!FSlateApplication::Get().TakeScreenshot(Window, Pixels, Size))
	{
		return false;
	}

	for (FColor& Pixel : Pixels)
	{
		Pixel.A = 255;
	}
	return FImageUtils::SaveImageByExtension(*Filename, FImageView(Pixels.GetData(), Size.X, Size.Y));
}

} // namespace PointerTestWindowPrivate

FA2UIPointerTestWindow::FA2UIPointerTestWindow(const TSharedRef<SWidget>& Content, const FVector2D& ClientSize)
	: Window(SNew(SWindow)
		.ClientSize(FVector2f(ClientSize))
		.AutoCenter(EAutoCenter::None)
		.SupportsMaximize(false)
		.SupportsMinimize(false)
		[
			Content
		])
{
	FSlateApplication::Get().AddWindow(Window, true);
	Redraw();
}

FA2UIPointerTestWindow::~FA2UIPointerTestWindow()
{
	// A window kept by an object the garbage collector frees may outlive Slate.
	if (!FSlateApplication::IsInitialized())
	{
		return;
	}

	// Only what this window started or holds: it may be closed long after its last use, with the user at work.
	FSlateApplication& Slate = FSlateApplication::Get();
	if (bPressed)
	{
		Slate.CancelDragDrop();
		Release();
	}
	if (Slate.HasFocusedDescendants(Window))
	{
		Slate.ClearKeyboardFocus(EFocusCause::SetDirectly);
	}
	Window->RequestDestroyWindow();
}

void FA2UIPointerTestWindow::Redraw()
{
	// Slate skips painting when it cannot render, which would leave the hit test grid empty.
	IConsoleVariable* SkipDrawing = IConsoleManager::Get().FindConsoleVariable(TEXT("Slate.SkipWidgetDrawingInHeadlessMode"));
	const bool bSkippedDrawing = SkipDrawing != nullptr && SkipDrawing->GetBool();
	if (bSkippedDrawing)
	{
		SkipDrawing->Set(false);
	}
	ON_SCOPE_EXIT
	{
		if (bSkippedDrawing)
		{
			SkipDrawing->Set(true);
		}
	};

	// Twice: a widget built since the last paint is only measured by the first.
	FSlateApplication::Get().ForceRedrawWindow(Window);
	FSlateApplication::Get().ForceRedrawWindow(Window);
}

FVector2f FA2UIPointerTestWindow::GetPoint(const TSharedRef<SWidget>& Widget, const FVector2f& Coordinates)
{
	return Widget->GetTickSpaceGeometry().GetAbsolutePositionAtCoordinates(Coordinates);
}

bool FA2UIPointerTestWindow::IsUnderPointer(const TSharedRef<SWidget>& Widget, const FVector2f& Position) const
{
	const FWidgetPath Path = FSlateApplication::Get().LocateWindowUnderMouse(Position, FSlateApplication::Get().GetInteractiveTopLevelWindows());
	return Path.IsValid() && Path.ContainsWidget(&Widget.Get());
}

void FA2UIPointerTestWindow::Press(const FVector2f& Position)
{
	LastPosition = Position;
	bPressed = true;
	FSlateApplication::Get().ProcessMouseButtonDownEvent(Window->GetNativeWindow(), PointerTestWindowPrivate::MakePointerEvent(Position, LastPosition, bPressed, EKeys::LeftMouseButton));
}

void FA2UIPointerTestWindow::MoveTo(const FVector2f& Position)
{
	FSlateApplication::Get().ProcessMouseMoveEvent(PointerTestWindowPrivate::MakePointerEvent(Position, LastPosition, bPressed, FKey()));
	LastPosition = Position;
}

void FA2UIPointerTestWindow::Release()
{
	bPressed = false;
	FSlateApplication::Get().ProcessMouseButtonUpEvent(PointerTestWindowPrivate::MakePointerEvent(LastPosition, LastPosition, bPressed, EKeys::LeftMouseButton));
}

bool FA2UIPointerTestWindow::PressAndPull(const FVector2f& Position)
{
	Press(Position);
	MoveTo(Position + FVector2f(0.0f, 4.0f));
	MoveTo(Position + FVector2f(0.0f, 8.0f));
	return FSlateApplication::Get().IsDragDropping();
}

bool FA2UIPointerTestWindow::Drag(const TSharedRef<SWidget>& From, const TSharedRef<SWidget>& To)
{
	const bool bDragging = PressAndPull(GetPoint(From));
	MoveTo(GetPoint(To));
	Release();
	return bDragging;
}

void FA2UIPointerTestWindow::PressKey(const FKey& Key, uint32 KeyCode)
{
	const FKeyEvent Event(Key, FModifierKeysState(), 0, false, KeyCode, KeyCode);
	FSlateApplication::Get().ProcessKeyDownEvent(Event);
	FSlateApplication::Get().ProcessKeyUpEvent(Event);
}

void FA2UIPointerTestWindow::PressEscape()
{
	PressKey(EKeys::Escape, 0x1B);
}

void FA2UIPointerTestWindow::PressEnter()
{
	PressKey(EKeys::Enter, 0x0D);
}

void FA2UIPointerTestWindow::Type(TCHAR Character)
{
	FSlateApplication::Get().ProcessKeyCharEvent(FCharacterEvent(Character, FModifierKeysState(), 0, false));
}

int32 FA2UIPointerTestWindow::CountBoxesPaintedOver(const TSharedRef<SWidget>& Widget)
{
	FSlateWindowElementList Elements(Window);
	Window->PaintWindow(FSlateApplication::Get().GetCurrentTime(), 0.0f, Elements, FWidgetStyle(), true);
	const FGeometry Geometry = Widget->GetPaintSpaceGeometry();
	int32 Count = 0;
	for (const FSlateBoxElement& Box : Elements.GetUncachedDrawElements().Get<static_cast<uint8>(EElementType::ET_Box)>())
	{
		if (FVector2f(Box.GetPosition()).Equals(FVector2f(Geometry.GetAbsolutePosition()), 0.5f) && FVector2f(Box.GetLocalSize()).Equals(FVector2f(Geometry.GetAbsoluteSize()), 0.5f))
		{
			++Count;
		}
	}
	return Count;
}

bool FA2UIPointerTestWindow::SaveScreenshot(const FString& Name)
{
	using namespace PointerTestWindowPrivate;

	FString Folder;
	if (!FApp::CanEverRender() || !FParse::Value(FCommandLine::Get(), TEXT("A2UIScreenshots="), Folder) || Folder.IsEmpty())
	{
		return false;
	}

	bool bSaved = SaveWindowPicture(Window, Folder / Name + TEXT(".png"));
	for (const TSharedRef<SWindow>& TopLevelWindow : FSlateApplication::Get().GetTopLevelWindows())
	{
		if (TopLevelWindow->GetType() == EWindowType::CursorDecorator)
		{
			bSaved &= SaveWindowPicture(TopLevelWindow, Folder / Name + TEXT("-tooltip.png"));
		}
	}
	return bSaved;
}

} // namespace UE::A2UI
