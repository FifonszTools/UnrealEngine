// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Delegates/Delegate.h"
#include "Layout/Visibility.h"
#include "Templates/SharedPointer.h"
#include "UObject/NameTypes.h"

class FText;
class SWidget;

/**
 * The panels a debugger view lays out side by side, and which of them the user hid. The choice is one for the whole
 * debugger: the debugger makes a new view for each path it shows, and a panel hidden in one stays hidden in the next,
 * whichever kind of view that is.
 */
namespace UE::VerseCodeModelDebugger
{

/** The outline of the module a view is on, or of the module around the class it is on. */
extern const FName ModulePanelName;

/** The panel showing the code of the path a view is on. */
extern const FName CodePanelName;

/** The details panel of the path a view is on. */
extern const FName DetailsPanelName;

bool IsViewPanelHidden(FName PanelName);

void SetViewPanelHidden(FName PanelName, bool bIsHidden);

/** Collapsed while the panel is hidden, for the frame a view puts the panel in. */
EVisibility GetViewPanelVisibility(FName PanelName);

/**
 * The toggle that shows and hides a panel, for the toggle row of a view.
 *
 * @param OnToggled Called after the choice changed, for a view that has more to do than collapse the panel's frame.
 */
TSharedRef<SWidget> MakeViewPanelToggle(FName PanelName, const FText& Label, FSimpleDelegate OnToggled = FSimpleDelegate());

/** The toggle of the Code panel. */
TSharedRef<SWidget> MakeCodePanelToggle();

/** The toggle of the Details panel. */
TSharedRef<SWidget> MakeDetailsPanelToggle();

} // namespace UE::VerseCodeModelDebugger
