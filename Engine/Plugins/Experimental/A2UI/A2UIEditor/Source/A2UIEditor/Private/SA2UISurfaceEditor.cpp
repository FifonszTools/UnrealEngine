// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "SA2UISurfaceEditor.h"

#include "A2UIBars.h"
#include "A2UICatalog.h"
#include "A2UIDataModel.h"
#include "A2UISurfaceProvider.h"
#include "A2UISurfaces.h"
#include "CoreGlobals.h"
#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "Framework/Docking/LayoutService.h"
#include "Framework/Docking/TabManager.h"
#include "Framework/MultiBox/MultiBoxBuilder.h"
#include "Internationalization/Text.h"
#include "Math/UnrealMathUtility.h"
#include "Templates/ValueOrError.h"
#include "SA2UISurface.h"
#include "SA2UISurfacePanel.h"
#include "Textures/SlateIcon.h"
#include "Widgets/Docking/SDockTab.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/SNullWidget.h"
#include "Widgets/SWindow.h"

#define LOCTEXT_NAMESPACE "A2UISurfaceEditor"

namespace UE::A2UI
{

void SA2UISurfaceEditor::Construct(const FArguments& InArgs, const TSharedRef<SDockTab>& InMajorTab, const TSharedPtr<SWindow>& InWindow)
{
	Provider = InArgs._Provider;
	checkf(Provider.IsValid(), TEXT("SA2UISurfaceEditor needs a surface provider."));
	Key = InArgs._Key;
	MajorTab = InMajorTab;
	Window = InWindow;
	InMajorTab->SetOnPersistVisualState(SDockTab::FOnPersistVisualState::CreateSP(this, &SA2UISurfaceEditor::SaveLayout));

	ChildSlot
	[
		SNew(SVerticalBox)
		+ SVerticalBox::Slot().AutoHeight()
		[
			SAssignNew(HeaderPanel, SA2UISurfacePanel)
				.Provider(Provider)
				.Key(Key)
				.RootComponentId(TEXT("header"))
				.bRootRequired(true)
				.bShowWithoutKey(true)
				.OnKeyPicked(this, &SA2UISurfaceEditor::ShowKey)
				.OnCloseRequested(this, &SA2UISurfaceEditor::RequestClose)
				.OnActionRan(this, &SA2UISurfaceEditor::HandleActionRan)
		]
		+ SVerticalBox::Slot().FillHeight(1.0f)
		[
			SAssignNew(TabHost, SBox)
		]
	];

	RebuildTabs();
	RebuildMenu();
	LayoutChangedHandle = OnSurfaceLayoutChanged().AddSP(this, &SA2UISurfaceEditor::HandleLayoutChanged);
	DataChangedHandle = OnSurfaceDataChanged().AddSP(this, &SA2UISurfaceEditor::HandleDataChanged);
}

SA2UISurfaceEditor::~SA2UISurfaceEditor()
{
	OnSurfaceLayoutChanged().Remove(LayoutChangedHandle);
	OnSurfaceDataChanged().Remove(DataChangedHandle);
	FTSTicker::GetCoreTicker().RemoveTicker(PendingRebuildHandle);
	if (TabManager.IsValid())
	{
		TabManager->SetMenuMultiBox(nullptr, nullptr);
		TabManager->UnregisterAllTabSpawners();
	}
}

void SA2UISurfaceEditor::ShowKey(const FString& InKey)
{
	Key = InKey;
	if (HeaderPanel.IsValid() && HeaderPanel->GetShownKey() != InKey)
	{
		HeaderPanel->ShowKey(InKey);
	}
	RebuildTabs();
	RebuildMenu();
	UpdateWindowTitle();
	for (const TPair<FName, TWeakPtr<SA2UISurfacePanel>>& Entry : Panels)
	{
		const TSharedPtr<SA2UISurfacePanel> Panel = Entry.Value.Pin();
		if (Panel.IsValid() && Panel->GetShownKey() != InKey)
		{
			Panel->ShowKey(InKey);
		}
	}
}

const FString& SA2UISurfaceEditor::GetShownKey() const
{
	return Key;
}

TArray<SA2UISurfaceEditor::FTabSpec> SA2UISurfaceEditor::ReadTabSpecs(EOrientation& OutOrientation) const
{
	OutOrientation = Orient_Vertical;
	const FString TabPrefix = FString::Printf(TEXT("A2UI.%s."), *Provider->GetSurfaceId().ToString());
	TArray<FTabSpec> Specs;
	TSharedPtr<FA2UIDataModel> DataModel;
	const auto IsVisible = [this, &DataModel](const FJsonObject& Object)
	{
		if (!Object.HasField(TEXT("visible")))
		{
			return true;
		}
		if (!DataModel.IsValid())
		{
			TSharedRef<FJsonObject> Root = MakeShared<FJsonObject>();
			if (!Key.IsEmpty())
			{
				const TValueOrError<TSharedRef<FJsonObject>, FString> Built = BuildSurfaceDataModel(*Provider, Key, FString());
				if (Built.HasValue())
				{
					Root = Built.GetValue();
				}
			}
			DataModel = MakeShared<FA2UIDataModel>(Root);
		}
		return ValueToBool(DataModel->ResolveProperty(Object.TryGetField(TEXT("visible")), FString()), false);
	};
	TArray<TSharedPtr<FJsonValue>> Components;
	GetSurfaceComponents(*Provider, Key, Components);
	for (const TSharedPtr<FJsonValue>& ComponentValue : Components)
	{
		const TSharedPtr<FJsonObject>* Component = nullptr;
		if (!ComponentValue.IsValid() || !ComponentValue->TryGetObject(Component) || (*Component)->GetStringField(TEXT("component")) != TEXT("Tabs") || !IsVisible(**Component))
		{
			continue;
		}

		const TArray<TSharedPtr<FJsonValue>>* Tabs = nullptr;
		if (!(*Component)->TryGetArrayField(TEXT("tabs"), Tabs))
		{
			continue;
		}
		FString Orientation;
		if ((*Component)->TryGetStringField(TEXT("orientation"), Orientation) && Orientation == TEXT("horizontal"))
		{
			OutOrientation = Orient_Horizontal;
		}
		for (const TSharedPtr<FJsonValue>& TabValue : *Tabs)
		{
			const TSharedPtr<FJsonObject>* Tab = nullptr;
			FString Child;
			if (TabValue.IsValid() && TabValue->TryGetObject(Tab) && (*Tab)->TryGetStringField(TEXT("child"), Child) && !Child.IsEmpty())
			{
				if (!IsVisible(**Tab))
				{
					continue;
				}
				FString Title;
				(*Tab)->TryGetStringField(TEXT("title"), Title);
				FString Stack;
				(*Tab)->TryGetStringField(TEXT("stack"), Stack);
				double Size = 1.0;
				(*Tab)->TryGetNumberField(TEXT("size"), Size);
				FString Icon;
				(*Tab)->TryGetStringField(TEXT("icon"), Icon);
				FString Pane;
				Stack.Split(TEXT("/"), &Stack, &Pane);
				double PaneSize = 1.0;
				(*Tab)->TryGetNumberField(TEXT("paneSize"), PaneSize);
				bool bActive = false;
				(*Tab)->TryGetBoolField(TEXT("active"), bActive);
				Specs.Add({ FName(*(TabPrefix + Child)), FText::FromString(Title.IsEmpty() ? Child : Title), Child, Stack, static_cast<float>(FMath::Max(Size, 0.01)), Icon, Pane, static_cast<float>(FMath::Max(PaneSize, 0.01)), bActive });
			}
		}
		break;
	}

	if (Specs.IsEmpty())
	{
		Specs.Add({ FName(*(TabPrefix + TEXT("root"))), LOCTEXT("SurfaceTabTitle", "Surface"), TEXT("root") });
	}
	return Specs;
}

void SA2UISurfaceEditor::RebuildTabs()
{
	const TSharedPtr<SDockTab> PinnedMajorTab = MajorTab.Pin();
	EOrientation Orientation = Orient_Vertical;
	TArray<FTabSpec> Specs = ReadTabSpecs(Orientation);
	if (!PinnedMajorTab.IsValid() || (TabManager.IsValid() && Specs == TabSpecs && Orientation == TabOrientation))
	{
		return;
	}

	if (TabManager.IsValid())
	{
		TabManager->SavePersistentLayout();
		TabManager->CloseAllAreas();
		TabManager->UnregisterAllTabSpawners();
	}
	Panels.Reset();
	TabSpecs = MoveTemp(Specs);
	TabOrientation = Orientation;

	TabManager = FGlobalTabmanager::Get()->NewTabManager(PinnedMajorTab.ToSharedRef());
	TabManager->SetAllowWindowMenuBar(true);
	TabManager->SetOnPersistLayout(FTabManager::FOnPersistLayout::CreateStatic([](const TSharedRef<FTabManager::FLayout>& LayoutToSave)
	{
		FLayoutSaveRestore::SaveToConfig(GEditorLayoutIni, LayoutToSave);
	}));
	const TSharedRef<FWorkspaceItem> MenuGroup = TabManager->AddLocalWorkspaceMenuCategory(Provider->GetDisplayName());
	FString LayoutName = TEXT("A2UIEditorLayout_") + Provider->GetSurfaceId().ToString();
	for (const FTabSpec& Spec : TabSpecs)
	{
		TabManager->RegisterTabSpawner(Spec.TabName, FOnSpawnTab::CreateSP(this, &SA2UISurfaceEditor::SpawnPanelTab, Spec.TabName))
			.SetDisplayName(Spec.Label)
			.SetIcon(FindSlateIcon(Spec.Icon, Provider->GetIcon()))
			.SetGroup(MenuGroup);
		LayoutName += TEXT("_") + Spec.RootComponentId;
		if (!Spec.Stack.IsEmpty() || !Spec.Pane.IsEmpty())
		{
			LayoutName += FString::Printf(TEXT("@%s/%s:%g:%g"), *Spec.Stack, *Spec.Pane, Spec.Size, Spec.PaneSize);
		}
		if (Spec.bActive)
		{
			LayoutName += TEXT("!");
		}
	}
	if (TabOrientation == Orient_Horizontal)
	{
		LayoutName += TEXT("_h");
	}

	// Tabs that name the same stack share it, in the order the stacks first appear; "outer/inner" names a pane, and a
	// stack with panes is split across the orientation. A stack is as big as the largest size among its tabs, a pane
	// as big as the largest paneSize, and a well shows its active tab, else its first, in front.
	struct FStackGroup
	{
		float Size = 0.0f;
		TArray<FString> PaneOrder;
		TMap<FString, TSharedRef<FTabManager::FStack>> Panes;
	};
	TArray<FString> GroupOrder;
	TMap<FString, FStackGroup> Groups;
	for (const FTabSpec& Spec : TabSpecs)
	{
		FStackGroup* Group = Groups.Find(Spec.Stack);
		if (Group == nullptr)
		{
			GroupOrder.Add(Spec.Stack);
			Group = &Groups.Add(Spec.Stack);
		}
		Group->Size = FMath::Max(Group->Size, Spec.Size);
		TSharedRef<FTabManager::FStack>* Pane = Group->Panes.Find(Spec.Pane);
		if (Pane == nullptr)
		{
			Group->PaneOrder.Add(Spec.Pane);
			Pane = &Group->Panes.Add(Spec.Pane, FTabManager::NewStack()->SetSizeCoefficient(Spec.PaneSize)->SetForegroundTab(Spec.TabName));
		}
		else if (Spec.PaneSize > (*Pane)->GetSizeCoefficient())
		{
			(*Pane)->SetSizeCoefficient(Spec.PaneSize);
		}
		(*Pane)->AddTab(Spec.TabName, ETabState::OpenedTab);
		if (Spec.bActive)
		{
			(*Pane)->SetForegroundTab(Spec.TabName);
		}
	}
	const TSharedRef<FTabManager::FArea> Area = FTabManager::NewPrimaryArea()->SetOrientation(TabOrientation);
	for (const FString& GroupId : GroupOrder)
	{
		const FStackGroup& Group = Groups.FindChecked(GroupId);
		if (Group.PaneOrder.Num() == 1)
		{
			Area->Split(Group.Panes.FindChecked(Group.PaneOrder[0])->SetSizeCoefficient(Group.Size));
			continue;
		}

		const TSharedRef<FTabManager::FSplitter> Splitter = FTabManager::NewSplitter()
			->SetOrientation(TabOrientation == Orient_Horizontal ? Orient_Vertical : Orient_Horizontal)
			->SetSizeCoefficient(Group.Size);
		for (const FString& PaneId : Group.PaneOrder)
		{
			Splitter->Split(Group.Panes.FindChecked(PaneId));
		}
		Area->Split(Splitter);
	}

	const TSharedRef<FTabManager::FLayout> Layout = FLayoutSaveRestore::LoadFromConfig(GEditorLayoutIni, FTabManager::NewLayout(FName(*LayoutName))->AddArea(Area));
	const TSharedPtr<SWidget> Content = TabManager->RestoreFrom(Layout, Window.Pin());
	// A saved layout can record every panel tab as closed, and the editor has no menu bar to reopen one from.
	for (const FTabSpec& Spec : TabSpecs)
	{
		if (!TabManager->FindExistingLiveTab(Spec.TabName).IsValid())
		{
			TabManager->TryInvokeTab(Spec.TabName);
		}
	}
	TabHost->SetContent(Content.IsValid() ? Content.ToSharedRef() : SNullWidget::NullWidget);
}

void SA2UISurfaceEditor::SaveLayout()
{
	if (TabManager.IsValid())
	{
		TabManager->SavePersistentLayout();
	}
}

void SA2UISurfaceEditor::HandleLayoutChanged()
{
	RebuildTabs();
	RebuildMenu();
}

// Deferred, so a burst of edits reads the tab entries once; the rebuild is a no-op while the visible set stands.
void SA2UISurfaceEditor::HandleDataChanged()
{
	if (PendingRebuildHandle.IsValid())
	{
		return;
	}

	PendingRebuildHandle = FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateSPLambda(this, [this](float)
	{
		PendingRebuildHandle.Reset();
		RebuildTabs();
		RebuildMenu();
		return false;
	}));
}

// An action's message goes to every panel: the message line may be drawn by another panel than the one whose button ran.
void SA2UISurfaceEditor::HandleActionRan(const FString& Message, const FString& NewFieldName)
{
	if (HeaderPanel.IsValid())
	{
		HeaderPanel->Refresh(Message, NewFieldName);
	}
	for (const TPair<FName, TWeakPtr<SA2UISurfacePanel>>& Pair : Panels)
	{
		if (const TSharedPtr<SA2UISurfacePanel> Panel = Pair.Value.Pin())
		{
			Panel->Refresh(Message, NewFieldName);
		}
	}
}

TSharedRef<SDockTab> SA2UISurfaceEditor::SpawnPanelTab(const FSpawnTabArgs& Args, FName TabName)
{
	const FTabSpec* Spec = TabSpecs.FindByPredicate([TabName](const FTabSpec& Candidate)
	{
		return Candidate.TabName == TabName;
	});
	const TSharedRef<SA2UISurfacePanel> Panel = SNew(SA2UISurfacePanel)
		.Provider(Provider)
		.Key(Key)
		.RootComponentId(Spec ? Spec->RootComponentId : FString(TEXT("root")))
		.OnKeyPicked(this, &SA2UISurfaceEditor::ShowKey)
		.OnCloseRequested(this, &SA2UISurfaceEditor::RequestClose)
		.OnActionRan(this, &SA2UISurfaceEditor::HandleActionRan);
	Panels.Add(TabName, Panel);

	return SNew(SDockTab)
		.TabRole(ETabRole::PanelTab)
		.Label(Spec ? Spec->Label : FText::FromName(TabName))
		[
			Panel
		];
}

void SA2UISurfaceEditor::RebuildMenu()
{
	if (!TabManager.IsValid() || !HeaderPanel.IsValid())
	{
		return;
	}

	const TSharedRef<SA2UISurface> Surface = HeaderPanel->GetSurface();
	const TSharedPtr<FJsonObject> MenuComponent = Surface->FindComponent(TEXT("menu"));
	if (!MenuComponent.IsValid() || MenuComponent->GetStringField(TEXT("component")) != TEXT("MenuBar"))
	{
		TabManager->SetMenuMultiBox(nullptr, nullptr);
		return;
	}

	FMenuBarBuilder Builder(nullptr);
	const TWeakPtr<FTabManager> WeakTabManager = TabManager;
	BuildMenuBar(FA2UIBuildContext{ MenuComponent.ToSharedRef(), FString(), Surface->GetModel(), *Surface }, Builder, [WeakTabManager](FMenuBuilder& MenuBuilder)
	{
		if (const TSharedPtr<FTabManager> Pinned = WeakTabManager.Pin())
		{
			Pinned->PopulateLocalTabSpawnerMenu(MenuBuilder);
		}
	}, TabManager);
	const TSharedRef<SWidget> MenuWidget = Builder.MakeWidget();
	TabManager->SetMenuMultiBox(Builder.GetMultiBox(), MenuWidget);
}

FText SA2UISurfaceEditor::GetTitle() const
{
	if (Key.IsEmpty())
	{
		return Provider->GetDisplayName();
	}

	int32 SlashIndex = INDEX_NONE;
	return FText::FromString(Key.FindLastChar(TEXT('/'), SlashIndex) ? Key.Mid(SlashIndex + 1) : Key);
}

void SA2UISurfaceEditor::UpdateWindowTitle()
{
	const TSharedPtr<SDockTab> PinnedMajorTab = MajorTab.Pin();
	if (!PinnedMajorTab.IsValid() || !PinnedMajorTab->IsForeground())
	{
		return;
	}

	const TSharedPtr<SWindow> ParentWindow = PinnedMajorTab->GetParentWindow();
	if (ParentWindow.IsValid() && ParentWindow != FGlobalTabmanager::Get()->GetRootWindow())
	{
		ParentWindow->SetTitle(GetTitle());
	}
}

void SA2UISurfaceEditor::RequestClose()
{
	if (const TSharedPtr<SDockTab> PinnedMajorTab = MajorTab.Pin())
	{
		PinnedMajorTab->RequestCloseTab();
	}
}

} // namespace UE::A2UI

#undef LOCTEXT_NAMESPACE
