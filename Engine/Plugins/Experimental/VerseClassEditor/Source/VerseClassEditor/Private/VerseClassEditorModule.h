// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "Delegates/IDelegateInstance.h"
#include "Modules/ModuleInterface.h"
#include "Templates/SharedPointer.h"
#include "UObject/NameTypes.h"

class SDockTab;
class SVerseClassEditor;

namespace UE::VerseClassEditor
{
	class FClassTargetProvider;

	/** Where a class opened through FVerseClassEditorModule::OpenEditor is shown. */
	enum class EOpenMode : uint8
	{
		/** In the tab in front in the active window, else the tab used last. A tab is opened only when there is none. */
		ReuseTab,
		/** In a tab of its own, opened for it. */
		NewTab,
	};
}

/**
 * The Verse Class Editor: takes the Verse class surface's windows over from the A2UI editor, registers the surface's
 * feature and space files with A2UI Features, and tells the A2UI editor that the surface's data changed whenever
 * the code model does, so open panels refresh. Navigation resolves the code model's classes to the editor's class
 * targets, and a navigation from outside any navigation context opens the class in a new tab.
 */
class FVerseClassEditorModule : public IModuleInterface
{
public:
	virtual void StartupModule() override;
	virtual void ShutdownModule() override;

	static FVerseClassEditorModule& Get();
	static bool IsAvailable();

	/**
	 * Shows the class in a Verse Class Editor tab, which is brought to the front.
	 * @param Key The Verse path of the class to show. Empty only brings a tab forward, opening one if there is none.
	 * @param Mode Whether an existing tab is reused or a new one is opened.
	 */
	void OpenEditor(const FString& Key, UE::VerseClassEditor::EOpenMode Mode = UE::VerseClassEditor::EOpenMode::ReuseTab);

private:
	struct FOpenEditor
	{
		TWeakPtr<SVerseClassEditor> Editor;
		TWeakPtr<SDockTab> MajorTab;
	};

	static void NotifySurfaceDataChanged();
	void WatchCodeModel();

	/**
	 * The tab a class opened from anywhere is shown in by default: the tab in front in the active window, else the tab
	 * used last.
	 */
	TSharedPtr<SVerseClassEditor> FindEditorToShowIn() const;

	/** A document tab, placed where the Asset Editor Open Location preference says, as an asset editor's would be. */
	TSharedPtr<SVerseClassEditor> OpenNewEditor();

	/**
	 * The fallback navigator: what the path resolves to, in a new tab, which is left alone when the path resolves to
	 * nothing. The tab is a navigation context like any other: the navigation shows the target as its settings say.
	 */
	bool NavigateInNewEditor(const FString& Path, FString& OutError);

	/** Marks the editor as used last and brings its tab and window to the front. */
	void BringToFront(const TSharedRef<SVerseClassEditor>& Editor);

	TArray<FOpenEditor> Editors;

	static inline const FName FallbackNavigatorName = TEXT("VerseClassEditor");
	TSharedPtr<UE::VerseClassEditor::FClassTargetProvider> ClassTargetProvider;

	FDelegateHandle PostEngineInitHandle;
	FDelegateHandle ModelChangedHandle;
	FDelegateHandle ClassEditedHandle;
	FDelegateHandle ClassSavedHandle;
};
