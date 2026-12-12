// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Recording/EditorViewportRegistry.h"

#if WITH_EDITOR

#include "Editor.h"
#include "RealtimeRecorderEditorSubsystem.h"
#include "SceneCaptureRecordingTypes.h"
#include "SEditorViewport.h"
#include "Slate/SceneViewport.h"

namespace UE::SceneCaptureToolset::Recording
{
	namespace
	{
		URealtimeRecorderEditorSubsystem* GetViewportSubsystem()
		{
			return GEditor ? GEditor->GetEditorSubsystem<URealtimeRecorderEditorSubsystem>() : nullptr;
		}

		ESceneCaptureViewportKind ToSceneCaptureKind(ERealtimeRecorderViewportKind Kind)
		{
			return Kind == ERealtimeRecorderViewportKind::LevelEditor ? ESceneCaptureViewportKind::LevelEditor : ESceneCaptureViewportKind::AssetEditor;
		}
	}

	TArray<FSceneCaptureEditorViewport> ListEditorViewports()
	{
		check(IsInGameThread());
		TArray<FSceneCaptureEditorViewport> Viewports;
		URealtimeRecorderEditorSubsystem* const Subsystem = GetViewportSubsystem();
		if (!Subsystem)
		{
			return Viewports;
		}
		for (FRealtimeRecorderEditorViewport& Listed : Subsystem->ListEditorViewports())
		{
			FSceneCaptureEditorViewport& Viewport = Viewports.AddDefaulted_GetRef();
			Viewport.ViewportId = Listed.ViewportId;
			Viewport.Kind = ToSceneCaptureKind(Listed.Kind);
			Viewport.DisplayName = MoveTemp(Listed.DisplayName);
			Viewport.AssetPath = MoveTemp(Listed.AssetPath);
			Viewport.Size = Listed.Size;
			Viewport.bIsLastInteracted = Listed.bIsLastInteracted;
			Viewport.bIsVisible = Listed.bIsVisible;
		}
		return Viewports;
	}

	bool ResolveEditorViewport(const FGuid& ViewportId, FResolvedEditorViewport& OutViewport, FString& OutError)
	{
		check(IsInGameThread());
		OutViewport = FResolvedEditorViewport();
		URealtimeRecorderEditorSubsystem* const Subsystem = GetViewportSubsystem();
		if (!Subsystem)
		{
			OutError = TEXT("Found no editor viewport: the editor's viewport registry (Realtime Recorder Editor) is not running.");
			return false;
		}
		FRealtimeRecorderResolvedEditorViewport Resolved;
		if (!Subsystem->ResolveEditorViewport(ViewportId, Resolved, OutError))
		{
			return false;
		}
		OutViewport.Widget = MoveTemp(Resolved.Widget);
		OutViewport.SceneViewport = MoveTemp(Resolved.SceneViewport);
		OutViewport.DisplayName = MoveTemp(Resolved.DisplayName);
		OutViewport.bIsShown = Resolved.bIsShown;
		return true;
	}

#if WITH_DEV_AUTOMATION_TESTS
	TSharedPtr<SEditorViewport> FindEditorViewportForTesting(const FGuid& ViewportId)
	{
		URealtimeRecorderEditorSubsystem* const Subsystem = GetViewportSubsystem();
		return Subsystem ? Subsystem->FindEditorViewport(ViewportId) : nullptr;
	}
#endif
}

#endif // WITH_EDITOR
