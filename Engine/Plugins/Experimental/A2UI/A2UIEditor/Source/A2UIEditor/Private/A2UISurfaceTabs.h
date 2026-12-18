// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/Map.h"
#include "Containers/UnrealString.h"
#include "Templates/SharedPointer.h"
#include "UObject/NameTypes.h"

class SDockTab;

namespace UE::A2UI
{

class IA2UISurfaceProvider;
class SA2UISurfaceEditor;

/**
 * One menu entry per registered surface provider, opening that surface's windows as an asset editor opens: a major
 * tab placed where the Asset Editor Open Location preference says, its own window by default. A surface has one
 * window per key, as an asset editor has one per asset; opening a key that is already shown brings its window to the
 * front. The menu entry runs the provider's open script when it has one, a pick that opens the picked key's window;
 * otherwise it brings the last window to the front, or opens one without a key when none is open.
 */
class FA2UISurfaceTabs
{
public:
	void Start();

	void Stop();

	void AddProvider(const TSharedRef<IA2UISurfaceProvider>& Provider);

	void RemoveProvider(FName SurfaceId);

	void OpenEditor(FName SurfaceId, const FString& Key = FString());

	/** @see IA2UIEditorModule::SetSurfaceEditorOpener */
	void SetEditorOpener(FName SurfaceId, TFunction<void(const FString&)> Opener);

private:
	struct FOpenWindow
	{
		TWeakPtr<SA2UISurfaceEditor> Editor;
		TWeakPtr<SDockTab> MajorTab;
	};

	struct FEntry
	{
		TSharedRef<IA2UISurfaceProvider> Provider;
		FName TabName;
		TArray<FOpenWindow> OpenWindows;
		bool bMenuRegistered = false;
	};

	static void CloseWindows(const TArray<FOpenWindow>& OpenWindows);

	void RegisterMenus();

	TMap<FName, FEntry> Entries;

	/** Surfaces whose windows another editor opens. Kept apart from Entries, since they may be set before the provider is added. */
	TMap<FName, TFunction<void(const FString&)>> EditorOpeners;

	TSharedPtr<bool> AliveToken;
	bool bStarted = false;
};

} // namespace UE::A2UI
