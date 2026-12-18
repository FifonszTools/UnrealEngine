// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/Map.h"
#include "Containers/Ticker.h"
#include "Containers/UnrealString.h"
#include "Delegates/IDelegateInstance.h"
#include "Internationalization/Text.h"
#include "Templates/SharedPointer.h"
#include "Types/SlateEnums.h"
#include "UObject/NameTypes.h"
#include "Widgets/DeclarativeSyntaxSupport.h"
#include "Widgets/SCompoundWidget.h"

class FSpawnTabArgs;
class FTabManager;
class SBox;
class SDockTab;
class SWindow;

namespace UE::A2UI
{

class IA2UISurfaceProvider;
class SA2UISurfacePanel;

/**
 * A surface's window, shaped like an asset editor's: the layout's "menu" MenuBar component drawn in the window's title
 * area, the "header" component under it, then one dockable panel tab per entry of the shown layout's "tabs"
 * component, each drawing the component that entry names. Publishing a layout with a different tab list rebuilds the
 * tabs, so tabs come and go without a recompile. Each entry may name a stack and a size, and the component an
 * orientation, which give the tabs their first arrangement; how the user rearranges them is kept in the editor layout
 * ini, one arrangement per surface, tab list and set of hints. A show action raised in the menu, the header or any
 * tab switches the whole window to the picked key; a close action closes the window. The title is the shown key's
 * last segment, as an asset editor's tab is its asset's name, and the provider's display name while no key is shown.
 */
class SA2UISurfaceEditor : public SCompoundWidget
{
public:
	SLATE_BEGIN_ARGS(SA2UISurfaceEditor) {}
		SLATE_ARGUMENT(TSharedPtr<IA2UISurfaceProvider>, Provider)
		SLATE_ARGUMENT(FString, Key)
	SLATE_END_ARGS()

	void Construct(const FArguments& InArgs, const TSharedRef<SDockTab>& MajorTab, const TSharedPtr<SWindow>& Window);

	virtual ~SA2UISurfaceEditor() override;

	void ShowKey(const FString& Key);

	const FString& GetShownKey() const;

	FText GetTitle() const;

	void RequestClose();

private:
	struct FTabSpec
	{
		FName TabName;
		FText Label;
		FString RootComponentId;
		FString Stack;
		float Size = 1.0f;
		FString Icon;
		FString Pane;
		float PaneSize = 1.0f;
		bool bActive = false;

		bool operator==(const FTabSpec& Other) const
		{
			return TabName == Other.TabName && RootComponentId == Other.RootComponentId && Label.ToString() == Other.Label.ToString()
				&& Stack == Other.Stack && Size == Other.Size && Icon == Other.Icon && Pane == Other.Pane && PaneSize == Other.PaneSize && bActive == Other.bActive;
		}
	};

	TArray<FTabSpec> ReadTabSpecs(EOrientation& OutOrientation) const;
	void RebuildTabs();
	void RebuildMenu();
	void UpdateWindowTitle();
	void SaveLayout();
	void HandleLayoutChanged();
	void HandleDataChanged();
	void HandleActionRan(const FString& Message, const FString& NewFieldName);
	TSharedRef<SDockTab> SpawnPanelTab(const FSpawnTabArgs& Args, FName TabName);

	TSharedPtr<IA2UISurfaceProvider> Provider;
	TWeakPtr<SDockTab> MajorTab;
	TWeakPtr<SWindow> Window;
	TSharedPtr<SBox> TabHost;
	TSharedPtr<SA2UISurfacePanel> HeaderPanel;
	TSharedPtr<FTabManager> TabManager;
	TArray<FTabSpec> TabSpecs;
	EOrientation TabOrientation = Orient_Vertical;
	TMap<FName, TWeakPtr<SA2UISurfacePanel>> Panels;
	FDelegateHandle LayoutChangedHandle;
	FDelegateHandle DataChangedHandle;
	FTSTicker::FDelegateHandle PendingRebuildHandle;
	FString Key;
};

} // namespace UE::A2UI
