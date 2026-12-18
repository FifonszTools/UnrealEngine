// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/UnrealString.h"
#include "DataStorage/Handles.h"
#include "Internationalization/Text.h"
#include "Templates/SharedPointer.h"
#include "Widgets/DeclarativeSyntaxSupport.h"
#include "Widgets/SCompoundWidget.h"
#include "WritableSignal.h"

class SDockTab;

namespace UE::A2UI
{
	class IA2UISurfaceProvider;
}

namespace UE::Editor::DataStorage
{
	class ICoreProvider;
	class IUiProvider;
}

/**
 * One document tab of the Verse Class Editor.
 *
 * The tab is a scope in the Editor Scope Tree and a navigation context under it. Showing a class navigates the context
 * to the class's target, which the target is then ViewedBy until it is closed from the Open Tabs menu.
 *
 * The tab draws one ToolMenus toolbar (VerseClassEditorMenus.h): its native sections, Open Tabs, the navigation bar and
 * the space picker, with what the features of the class shown contribute placed among them. Everything under it is the context's navigation content, built through TEDS
 * UI purposes as SNavigationPane builds it: each class is shown in a Feature Orchestrator pane, which the context names
 * as its targets' view purpose. The panes find what they're hosted with in the tab's scope data, and their features,
 * the surface's feature files (A2UIFeatures.h), give them their tabs, spaces, menu bar and toolbar entries.
 */
class SVerseClassEditor : public SCompoundWidget
{
public:
	SLATE_BEGIN_ARGS(SVerseClassEditor) {}
		SLATE_ARGUMENT(TSharedPtr<UE::A2UI::IA2UISurfaceProvider>, Provider)
	SLATE_END_ARGS()

	void Construct(const FArguments& InArgs, const TSharedRef<SDockTab>& InMajorTab);

	virtual ~SVerseClassEditor() override;

	/** Navigates the tab to the class, opening it if this tab doesn't view it yet. */
	void ShowClass(const FString& ClassPath);

	/** The Verse path of the class shown, empty when none is. */
	const FString& GetShownClassPath() const { return ShownClassPath; }

	/** The navigation context row of the tab. */
	UE::Editor::DataStorage::RowHandle GetContextRow() const { return ContextRow; }

	/** The shown class's name, as an asset editor's tab is its asset's name. */
	FText GetTitle() const;

	void RequestClose();

	TSharedRef<SWidget> MakeOpenTabsMenu();
	TSharedRef<SWidget> MakeNavigationBar();
	TSharedRef<SWidget> MakeSpacePicker();

private:
	/** The tab's scope, with the data the panes built under it read. */
	void CreateEditorScope();
	void CreateNavigationContext();
	void DestroyNavigationContext();
	void OnNavigationChanged(UE::Editor::DataStorage::RowHandle ChangedRow);

	TSharedRef<SWidget> MakeToolbar();
	void RunAction(const FString& Script, const FText& Description);
	void CloseTarget(UE::Editor::DataStorage::RowHandle TargetRow);

	void UpdateWindowTitle();

	TSharedPtr<UE::A2UI::IA2UISurfaceProvider> Provider;
	TWeakPtr<SDockTab> MajorTab;
	UE::Editor::DataStorage::ICoreProvider* DataStorage = nullptr;

	/** The tab's scope in the Editor Scope Tree, the navigation context's parent. */
	UE::Editor::DataStorage::RowHandle EditorScopeRow = UE::Editor::DataStorage::InvalidRowHandle;

	/** The navigation context this tab is. */
	UE::Editor::DataStorage::RowHandle ContextRow = UE::Editor::DataStorage::InvalidRowHandle;

	/** The navigation bar every generated toolbar shows, see MakeNavigationBar. */
	TSharedPtr<SWidget> NavigationBar;

	UE::Editor::DataStorage::RowHandle ShownTarget = UE::Editor::DataStorage::InvalidRowHandle;
	FString ShownClassPath;

	/** ShownTarget, for the panes: the tab's scope data hands it to them as the target the tab shows. */
	UE::Signals::TWritableSignal<UE::Editor::DataStorage::RowHandle>::FPtr ShownTargetSignal = MakeShared<UE::Signals::TWritableSignal<UE::Editor::DataStorage::RowHandle>>();
};
