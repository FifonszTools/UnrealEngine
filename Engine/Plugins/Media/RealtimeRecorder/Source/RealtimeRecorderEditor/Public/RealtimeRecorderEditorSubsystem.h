// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "EditorSubsystem.h"
#include "Math/IntPoint.h"
#include "Misc/Guid.h"
#include "RecorderViewportIds.h"
#include "Templates/SharedPointer.h"

#include "RealtimeRecorderEditorSubsystem.generated.h"

#define UE_API REALTIMERECORDEREDITOR_API

class FSceneViewport;
class SEditorViewport;
class SWidget;
class FWeakWidgetPath;
class FWidgetPath;
struct FFocusEvent;

namespace UE::RealtimeRecorder
{
	class IVideoProducer;
}

/** Category of an open editor viewport. */
UENUM()
enum class ERealtimeRecorderViewportKind : uint8
{
	/** A level editor viewport pane. */
	LevelEditor,
	/** An asset editor's viewport, such as the Static Mesh or Skeletal Mesh Editor's preview. */
	AssetEditor,
};

/** An open editor viewport, from ListEditorViewports. */
USTRUCT(MinimalAPI)
struct FRealtimeRecorderEditorViewport
{
	GENERATED_BODY()

	/** Pass as a request's ViewportId. Valid while the viewport is open; never reused, even by a later editor session. */
	UPROPERTY()
	FGuid ViewportId;

	/** Whether this is a level editor or asset editor viewport. */
	UPROPERTY()
	ERealtimeRecorderViewportKind Kind = ERealtimeRecorderViewportKind::LevelEditor;

	/** Human-readable label, e.g. "Level Viewport (Perspective)" or "SK_Mannequin (Skeletal Mesh Editor)". */
	UPROPERTY()
	FString DisplayName;

	/** Object path of the asset an asset editor edits; empty for level viewports and when unknown. */
	UPROPERTY()
	FString AssetPath;

	/** Current viewport dimensions in pixels. */
	UPROPERTY()
	FIntPoint Size = FIntPoint::ZeroValue;

	/** True for the viewport the user last interacted with while it is shown, else the active level viewport. */
	UPROPERTY()
	bool bIsLastInteracted = false;

	/** True when shown and presenting frames now; a hidden viewport records as a gap. */
	UPROPERTY()
	bool bIsVisible = false;
};

/** An editor viewport resolved for recording or capture. */
struct FRealtimeRecorderResolvedEditorViewport
{
	/** The resolved Slate editor viewport widget. */
	TSharedPtr<SEditorViewport> Widget;
	/** What the widget presents: for a level viewport playing PIE in place, the game's viewport. */
	TSharedPtr<FSceneViewport> SceneViewport;
	/** Whether this is a level editor or asset editor viewport. */
	ERealtimeRecorderViewportKind Kind = ERealtimeRecorderViewportKind::LevelEditor;
	/** Human-readable label for the viewport. */
	FString DisplayName;
	/** Object path of the edited asset; empty for level viewports and when unknown. */
	FString AssetPath;
	/** False for a viewport in a background tab or a hidden or minimized window, which presents no frames. */
	bool bIsShown = false;
};

/**
 * Owns editor viewport discovery and resolution: ListEditorViewports assigns stable ViewportIds that
 * URealtimeRecorderSubsystem requests and C++ callers accept, and ResolveEditorViewport maps them back.
 */
UCLASS(MinimalAPI)
class UE_EXPERIMENTAL(6.0, "The Realtime Recorder API may change without deprecation.") URealtimeRecorderEditorSubsystem : public UEditorSubsystem
{
	GENERATED_BODY()

public:
	UE_API virtual void Initialize(FSubsystemCollectionBase& Collection) override;
	UE_API virtual void Deinitialize() override;

	/**
	 * The open level and asset editor viewports with a scene. Level viewport panes hidden by the layout are left out;
	 * background-tab asset editors are listed with bIsVisible false.
	 */
	UFUNCTION(Category = "Realtime Recorder")
	UE_API TArray<FRealtimeRecorderEditorViewport> ListEditorViewports();

	/**
	 * ViewportId's viewport when it is valid, otherwise the active level viewport; either may be hidden, which bIsShown
	 * says. False with OutError, a complete sentence, when ViewportId is unknown or closed or no viewport exists.
	 */
	UE_API bool ResolveEditorViewport(const FGuid& ViewportId, FRealtimeRecorderResolvedEditorViewport& OutViewport, FString& OutError);

	/** A producer recording ResolveEditorViewport's viewport as presented, overlays included. Null with OutError. */
	UE_API TSharedPtr<UE::RealtimeRecorder::IVideoProducer, ESPMode::ThreadSafe> MakeViewportProducer(const FGuid& ViewportId, FString& OutError);

	/** The live widget with ViewportId from ListEditorViewports, or null. */
	UE_API TSharedPtr<SEditorViewport> FindEditorViewport(const FGuid& ViewportId);

private:
	void HandleFocusChanging(const FFocusEvent& FocusEvent, const FWeakWidgetPath& OldWidgetPath, const TSharedPtr<SWidget>& OldFocusedWidget,
		const FWidgetPath& NewWidgetPath, const TSharedPtr<SWidget>& NewFocusedWidget);

	UE::RealtimeRecorder::TRecorderViewportIds<SEditorViewport> ViewportIds;
	TWeakPtr<SEditorViewport> LastInteractedViewport;
	FDelegateHandle FocusChangingHandle;
};

#undef UE_API
