// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "GaussianSplatEditorToolkit.h"
#include "GaussianSplat.h"
#include "GaussianSplatEditorEdMode.h"

#include "Toolkit/GaussianSplatEditorModeUILayer.h"
#include "ViewModels/GaussianSplatEditorPreviewSettings.h"
#include "ViewModels/GaussianSplatEditorViewModel.h"
#include "Widgets/SGaussianSplatEditorViewport.h"

#include "AssetEditorModeManager.h"
#include "EditorModeManager.h"
#include "IDetailsView.h"
#include "Misc/App.h"
#include "Misc/MessageDialog.h"
#include "Modules/ModuleManager.h"
#include "PropertyEditorModule.h"
#include "Tools/EdModeInteractiveToolsContext.h"
#include "Widgets/Docking/SDockTab.h"

#define LOCTEXT_NAMESPACE "GaussianSplatEditorToolkit"

namespace GaussianSplatEditorToolkitPrivate
{
	const FName GaussianSplatEditorAppName = FName("GaussianSplatEditorApp");
	const FName ViewportTabId = FName("GaussianSplatEditor_Viewport");
	const FName DetailsTabId = FName("GaussianSplatEditor_Details");
	const FName PreviewSettingsTabId = FName("GaussianSplatEditor_PreviewSettings");

	FText GetApplyOnSaveMessage()
	{
		return LOCTEXT("ApplyOnSave", "Apply the {0} pending splat visibility changes to {1} before saving?\n(Selecting 'No' saves without them and keeps them pending.)");
	}

	TSharedRef<SDockTab> MakeDetailsTab(UObject* Object)
	{
		FPropertyEditorModule& PropertyEditorModule = FModuleManager::LoadModuleChecked<FPropertyEditorModule>("PropertyEditor");
		FDetailsViewArgs DetailsViewArgs;
		DetailsViewArgs.bHideSelectionTip = true;
		DetailsViewArgs.NameAreaSettings = FDetailsViewArgs::HideNameArea;
		TSharedRef<IDetailsView> DetailsView = PropertyEditorModule.CreateDetailView(DetailsViewArgs);
		DetailsView->SetObject(Object);

		return
			SNew(SDockTab)
			[
				DetailsView
			];
	}
}

void FGaussianSplatEditorToolkit::RegisterTabSpawners(const TSharedRef<class FTabManager>& InTabManager)
{
	using namespace GaussianSplatEditorToolkitPrivate;

	WorkspaceMenuCategory = InTabManager->AddLocalWorkspaceMenuCategory(LOCTEXT("WorkspaceMenu_GaussianSplatEditor", "Gaussian Splat Editor"));
	
	FAssetEditorToolkit::RegisterTabSpawners(InTabManager);

	InTabManager->RegisterTabSpawner(ViewportTabId, FOnSpawnTab::CreateSP(this, &FGaussianSplatEditorToolkit::SpawnTab_Viewport))
		.SetDisplayName(LOCTEXT("ViewportTab", "Viewport"))
		.SetGroup(WorkspaceMenuCategory.ToSharedRef());

	InTabManager->RegisterTabSpawner(DetailsTabId, FOnSpawnTab::CreateSP(this, &FGaussianSplatEditorToolkit::SpawnTab_Details))
		.SetDisplayName(LOCTEXT("DetailsTab", "Details"))
		.SetGroup(WorkspaceMenuCategory.ToSharedRef());

	InTabManager->RegisterTabSpawner(PreviewSettingsTabId, FOnSpawnTab::CreateSP(this, &FGaussianSplatEditorToolkit::SpawnTab_PreviewSettings))
		.SetDisplayName(LOCTEXT("PreviewSettingsTab", "Preview Settings"))
		.SetGroup(WorkspaceMenuCategory.ToSharedRef());
}

void FGaussianSplatEditorToolkit::UnregisterTabSpawners(const TSharedRef<class FTabManager>& InTabManager)
{
	using namespace GaussianSplatEditorToolkitPrivate;

	FAssetEditorToolkit::UnregisterTabSpawners(InTabManager);

	InTabManager->UnregisterTabSpawner(ViewportTabId);
	InTabManager->UnregisterTabSpawner(DetailsTabId);
	InTabManager->UnregisterTabSpawner(PreviewSettingsTabId);
}

void FGaussianSplatEditorToolkit::Initialize(const EToolkitMode::Type Mode, const TSharedPtr< class IToolkitHost >& InitToolkitHost, UGaussianSplat* Asset)
{
	using namespace GaussianSplatEditorToolkitPrivate;

	if (!::IsValid(Asset))
	{
		return;
	}

	ViewModel = MakeShared<FGaussianSplatEditorViewModel>();
	ViewModel->Initialize(this, Asset);

	// Created before InitAssetEditor so the viewport spawned during it shares this manager
	EditorModeManager = MakeShared<FAssetEditorModeManager>();

	const TSharedRef<FTabManager::FLayout> StandaloneDefaultLayout = FTabManager::NewLayout("Standalone_GaussianSplatEditor_Layout_V6")
		->AddArea
		(
			FTabManager::NewPrimaryArea()->SetOrientation(Orient_Horizontal)
			->Split(
				FTabManager::NewStack()
				->SetSizeCoefficient(0.15f)
				->SetHideTabWell(true)
				// Its spawner is registered once the mode toolkit is hosted, which then opens the tab here
				->AddTab(UAssetEditorUISubsystem::TopLeftTabID, ETabState::ClosedTab)
			)
			->Split(
				FTabManager::NewStack()
				->SetSizeCoefficient(0.65f)
				->SetHideTabWell(true)
				->AddTab(ViewportTabId, ETabState::OpenedTab)
			)
			->Split
			(
				FTabManager::NewSplitter()->SetOrientation(Orient_Vertical)
				->SetSizeCoefficient(0.2f)
				->Split
				(
					FTabManager::NewStack()
					->SetSizeCoefficient(0.7f)
					->AddTab(DetailsTabId, ETabState::OpenedTab)
				)
				->Split
				(
					FTabManager::NewStack()
					->SetSizeCoefficient(0.3f)
					->AddTab(PreviewSettingsTabId, ETabState::OpenedTab)
				)
			)
		);

	constexpr bool bCreateDefaultStandaloneMenu = true;
	constexpr bool bCreateDefaultToolbar = true;
	InitAssetEditor(Mode, InitToolkitHost, GaussianSplatEditorAppName, StandaloneDefaultLayout, bCreateDefaultStandaloneMenu, bCreateDefaultToolbar, Asset);

	// Must exist before the mode is activated, since activation hosts the mode toolkit
	ModeUILayer = MakeShared<FGaussianSplatEditorModeUILayer>(&GetToolkitHost().Get(), WorkspaceMenuCategory.ToSharedRef());

	EditorModeManager->SetDefaultMode(UGaussianSplatEditorEdMode::Id);
	EditorModeManager->ActivateDefaultMode();
	if (UGaussianSplatEditorEdMode* SplatMode = Cast<UGaussianSplatEditorEdMode>(EditorModeManager->GetActiveScriptableMode(UGaussianSplatEditorEdMode::Id)))
	{
		SplatMode->SetViewModel(ViewModel);
	}
	if (UModeManagerInteractiveToolsContext* ToolsContext = EditorModeManager->GetInteractiveToolsContext())
	{
		ToolsContext->SetViewportInteractionsEnabled(true);
	}
}

void FGaussianSplatEditorToolkit::OnToolkitHostingStarted(const TSharedRef<IToolkit>& Toolkit)
{
	if (ModeUILayer)
	{
		ModeUILayer->OnToolkitHostingStarted(Toolkit);
	}
}

void FGaussianSplatEditorToolkit::OnToolkitHostingFinished(const TSharedRef<IToolkit>& Toolkit)
{
	if (ModeUILayer)
	{
		ModeUILayer->OnToolkitHostingFinished(Toolkit);
	}
}

bool FGaussianSplatEditorToolkit::OnRequestClose(EAssetEditorCloseReason InCloseReason)
{
	// No prompt when the asset itself is going away
	if (InCloseReason != EAssetEditorCloseReason::AssetForceDeleted && InCloseReason != EAssetEditorCloseReason::AssetUnloadingOrInvalid)
	{
		const FText Message = LOCTEXT("ApplyOnClose", "Apply the {0} pending splat visibility changes to {1}?\n(Selecting 'No' discards them.)");
		if (!PromptToApplyPendingChanges(Message))
		{
			return false;
		}
	}
	return FAssetEditorToolkit::OnRequestClose(InCloseReason);
}

void FGaussianSplatEditorToolkit::SaveAsset_Execute()
{
	if (PromptToApplyPendingChanges(GaussianSplatEditorToolkitPrivate::GetApplyOnSaveMessage()))
	{
		FAssetEditorToolkit::SaveAsset_Execute();
	}
}

void FGaussianSplatEditorToolkit::SaveAssetAs_Execute()
{
	if (PromptToApplyPendingChanges(GaussianSplatEditorToolkitPrivate::GetApplyOnSaveMessage()))
	{
		FAssetEditorToolkit::SaveAssetAs_Execute();
	}
}

UGaussianSplatEditorEdMode* FGaussianSplatEditorToolkit::GetSplatMode() const
{
	return EditorModeManager ? Cast<UGaussianSplatEditorEdMode>(EditorModeManager->GetActiveScriptableMode(UGaussianSplatEditorEdMode::Id)) : nullptr;
}

bool FGaussianSplatEditorToolkit::PromptToApplyPendingChanges(const FText& Message) const
{
	UGaussianSplatEditorEdMode* SplatMode = GetSplatMode();
	const int64 NumPending = SplatMode ? SplatMode->GetNumPendingChanges() : 0;
	if (NumPending == 0 || FApp::IsUnattended() || UE::IsRunningUnattendedScript())
	{
		return true;
	}

	const UGaussianSplat* Asset = ViewModel ? ViewModel->GetAsset() : nullptr;
	const FText AssetName = Asset ? FText::FromName(Asset->GetFName()) : FText::GetEmpty();
	switch (FMessageDialog::Open(EAppMsgType::YesNoCancel, FText::Format(Message, FText::AsNumber(NumPending), AssetName)))
	{
		case EAppReturnType::Yes:
			SplatMode->ApplyPendingChanges();
			return true;

		case EAppReturnType::No:
			return true;

		default:
			return false;
	}
}

FName FGaussianSplatEditorToolkit::GetToolkitFName() const
{
	return FName("GaussianSplatEditor");
}

FText FGaussianSplatEditorToolkit::GetBaseToolkitName() const
{
	return LOCTEXT("AppLabel", "Gaussian Splat Editor");
}

FString FGaussianSplatEditorToolkit::GetWorldCentricTabPrefix() const
{
	return LOCTEXT("WorldCentricTabPrefix", "Gaussian Splat ").ToString();
}

FLinearColor FGaussianSplatEditorToolkit::GetWorldCentricTabColorScale() const
{
	return FLinearColor::White;
}

TSharedRef<SDockTab> FGaussianSplatEditorToolkit::SpawnTab_Viewport(const FSpawnTabArgs& Args)
{
	using namespace GaussianSplatEditorToolkitPrivate;

	check(Args.GetTabId().TabType == ViewportTabId);

	return
		SNew(SDockTab)
		[
			SNew(SGaussianSplatEditorViewport, ViewModel)
			.ModeTools(EditorModeManager)
		];
}

TSharedRef<SDockTab> FGaussianSplatEditorToolkit::SpawnTab_Details(const FSpawnTabArgs& Args)
{
	using namespace GaussianSplatEditorToolkitPrivate;

	check(Args.GetTabId().TabType == DetailsTabId);

	return MakeDetailsTab(ViewModel->GetAsset());
}

TSharedRef<SDockTab> FGaussianSplatEditorToolkit::SpawnTab_PreviewSettings(const FSpawnTabArgs& Args)
{
	using namespace GaussianSplatEditorToolkitPrivate;

	check(Args.GetTabId().TabType == PreviewSettingsTabId);

	return MakeDetailsTab(ViewModel->GetPreviewSettings());
}

#undef LOCTEXT_NAMESPACE
