// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreMinimal.h"
#include "Containers/Ticker.h"

class SLevelViewport;
class SCanvas;
class SToolTip;

struct FTypedElementHandle;

// Adds a tooltip widget to the viewport.
class FSourceControlViewportToolTips : public TSharedFromThis<FSourceControlViewportToolTips, ESPMode::ThreadSafe>
{
public:
	FSourceControlViewportToolTips();
	~FSourceControlViewportToolTips();

public:
	void Init();
	void SetEnabled(bool bInEnabled);

	bool Tick(float DeltaTime);

private:
	void UpdateCanvas(float DeltaTime);
	void UpdateToolTip(const FTypedElementHandle& InElementHandle);

	void InsertCanvas();
	void RemoveCanvas();

	FVector2D GetToolTipSize() const;
	FVector2D GetToolTipPosition() const;

private:
	/* The ticker handle */
	FTSTicker::FDelegateHandle TickHandle;

	/* The canvas widget */
	TSharedPtr<SCanvas> CanvasWidget;

	/* The tooltip widget that'll be positioned on the canvas */
	TSharedPtr<SToolTip> ToolTipWidget;

	/* The viewport in which the canvas widget is added */
	TWeakPtr<SLevelViewport> ViewportWidget;

	/* The tooltip text determined for the hovered actor or entity */
	FText ToolTipText;

	/* The previous mouse coordinates */
	int32 ActorMouseX = 0;
	int32 ActorMouseY = 0;

	/* The time since the actor became relevant */
	float DelayTime = 0;

	/* The enabled state of the tooltips */
	bool bEnabled = false;
};