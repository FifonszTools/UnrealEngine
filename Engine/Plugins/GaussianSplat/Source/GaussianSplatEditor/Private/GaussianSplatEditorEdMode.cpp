// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "GaussianSplatEditorEdMode.h"

#include "GaussianSplat.h"
#include "GaussianSplatComponent.h"
#include "GaussianSplatEditSession.h"
#include "GaussianSplatEditorCommands.h"
#include "Toolkit/GaussianSplatEditorModeToolkit.h"
#include "Tools/GaussianSplatEditorTools.h"
#include "ViewModels/GaussianSplatEditorViewModel.h"

#include "InteractiveToolManager.h"
#include "InteractiveToolQueryInterfaces.h"
#include "ScopedTransaction.h"
#include "Settings/EditorStyleSettings.h"
#include "Textures/SlateIcon.h"
#include "Tools/EdModeInteractiveToolsContext.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(GaussianSplatEditorEdMode)

#define LOCTEXT_NAMESPACE "GaussianSplatEditorEdMode"

namespace GaussianSplatEditorEdModePrivate
{
	/** Weight of the selection color blended over selected splats */
	constexpr float SelectionTintWeight = 0.6f;
}

const FEditorModeID UGaussianSplatEditorEdMode::Id(TEXT("GaussianSplatEditorEdMode"));

UGaussianSplatEditorEdMode::UGaussianSplatEditorEdMode()
{
	Info = FEditorModeInfo(Id, LOCTEXT("ModeName", "Gaussian Splat"), FSlateIcon(), false);
}

void UGaussianSplatEditorEdMode::SetViewModel(const TSharedPtr<FGaussianSplatEditorViewModel>& InViewModel)
{
	using namespace GaussianSplatEditorEdModePrivate;

	if (const TSharedPtr<FGaussianSplatEditorViewModel> OldViewModel = WeakViewModel.Pin())
	{
		OldViewModel->OnSourcePreviewChanged().Remove(OnSourcePreviewChangedHandle);
		OldViewModel->SetShowSourcePreview(false);
	}
	OnSourcePreviewChangedHandle.Reset();
	WeakViewModel = InViewModel;

	if (!EditSession)
	{
		EditSession = NewObject<UGaussianSplatEditSession>(this);
	}
	EditSession->Initialize(InViewModel ? InViewModel->GetAsset() : nullptr, InViewModel ? InViewModel->GetGaussianSplatComponent() : nullptr);

	FLinearColor SelectionColor = GetDefault<UEditorStyleSettings>()->SelectionColor;
	SelectionColor.A = SelectionTintWeight;
	EditSession->SetSelectionColor(SelectionColor);

	if (InViewModel)
	{
		OnSourcePreviewChangedHandle = InViewModel->OnSourcePreviewChanged().AddUObject(this, &UGaussianSplatEditorEdMode::OnSourcePreviewChanged);
		OnSourcePreviewChanged();
	}
}

bool UGaussianSplatEditorEdMode::CanEditSplats(FText* OutReason) const
{
	auto Fail = [OutReason](const FText& Reason)
	{
		if (OutReason)
		{
			*OutReason = Reason;
		}
		return false;
	};

	const UGaussianSplat* Asset = EditSession ? EditSession->GetSourceAsset() : nullptr;
	if (!Asset)
	{
		return Fail(LOCTEXT("NoAsset", "There is no splat asset to select from."));
	}

	if (EditSession->IsPreviewingResult())
	{
		return Fail(LOCTEXT("PreviewingResult", "Turn off Preview Result to select splats."));
	}

	if (Asset->GetNumSplats() <= 0)
	{
		return Fail(LOCTEXT("NoSplats", "The asset has no splats."));
	}

	const TSharedPtr<FGaussianSplatEditorViewModel> ViewModel = WeakViewModel.Pin();
	if (ViewModel && !Asset->CanRenderSourcePreviewFinestLOD(ViewModel->GetPreviewSHDegree()))
	{
		return Fail(LOCTEXT("TooLargeToEdit", "The asset is too large to show edits at full detail."));
	}

	return true;
}

bool UGaussianSplatEditorEdMode::IsPaintToolActive() const
{
	UInteractiveToolManager* ToolManager = GetToolManager();
	const UInteractiveTool* ActiveTool = ToolManager ? ToolManager->GetActiveTool(EToolSide::Mouse) : nullptr;
	return ActiveTool && ActiveTool->IsA<UGaussianSplatEditorToolPaintSelection>();
}

void UGaussianSplatEditorEdMode::SetPreviewResult(bool bInPreviewResult)
{
	if (!EditSession)
	{
		return;
	}

	EditSession->SetPreviewResult(bInPreviewResult);
	if (bInPreviewResult)
	{
		EndActiveTool();
	}
	UpdateEditView();
}

void UGaussianSplatEditorEdMode::Enter()
{
	Super::Enter();

	struct FSelectionToolEntry
	{
		TSharedPtr<FUICommandInfo> Command;
		UClass* ToolClass;
	};

	const FGaussianSplatEditorCommands& Commands = FGaussianSplatEditorCommands::Get();
	const FSelectionToolEntry SelectionTools[] =
	{
		{ Commands.BoxSelection, UGaussianSplatEditorToolBoxSelection::StaticClass() },
		{ Commands.PolygonalSelection, UGaussianSplatEditorToolPolygonalSelection::StaticClass() },
		{ Commands.LassoSelection, UGaussianSplatEditorToolLassoSelection::StaticClass() },
		{ Commands.PaintSelection, UGaussianSplatEditorToolPaintSelection::StaticClass() },
	};

	for (const FSelectionToolEntry& SelectionTool : SelectionTools)
	{
		UGaussianSplatEditorToolBuilder* Builder = NewObject<UGaussianSplatEditorToolBuilder>(this);
		Builder->ToolClass = SelectionTool.ToolClass;
		Builder->Mode = this;
		RegisterTool(SelectionTool.Command, SelectionTool.ToolClass->GetName(), Builder);
	}

	if (const TSharedPtr<FGaussianSplatEditorViewModel> ViewModel = WeakViewModel.Pin())
	{
		SetViewModel(ViewModel);
	}
}

void UGaussianSplatEditorEdMode::Exit()
{
	if (const TSharedPtr<FGaussianSplatEditorViewModel> ViewModel = WeakViewModel.Pin())
	{
		ViewModel->OnSourcePreviewChanged().Remove(OnSourcePreviewChangedHandle);
		ViewModel->SetShowSourcePreview(false);
	}
	OnSourcePreviewChangedHandle.Reset();

	// Pending changes are discarded, so closing without Apply leaves the asset unchanged
	if (EditSession)
	{
		EditSession->Shutdown();
		EditSession = nullptr;
	}

	Super::Exit();
}

void UGaussianSplatEditorEdMode::ModeTick(float DeltaTime)
{
	Super::ModeTick(DeltaTime);

	UpdateEditView();
}

void UGaussianSplatEditorEdMode::CreateToolkit()
{
	Toolkit = MakeShared<FGaussianSplatEditorModeToolkit>();
}

void UGaussianSplatEditorEdMode::BindCommands()
{
	Super::BindCommands();

	const TSharedRef<FUICommandList>& CommandList = Toolkit->GetToolkitCommands();
	CommandList->MapAction(
		FGaussianSplatEditorCommands::Get().ObjectSelection,
		FExecuteAction::CreateUObject(this, &UGaussianSplatEditorEdMode::EndActiveTool),
		FCanExecuteAction(),
		FIsActionChecked::CreateWeakLambda(this, [this]()
		{
			const UInteractiveToolManager* ToolManager = GetToolManager();
			return !ToolManager || !ToolManager->HasAnyActiveTool();
		}));
	CommandList->MapAction(
		FGaussianSplatEditorCommands::Get().CancelSelection,
		FExecuteAction::CreateUObject(this, &UGaussianSplatEditorEdMode::CancelActiveToolAction),
		FCanExecuteAction(),
		FGetActionCheckState(),
		FIsActionButtonVisible(),
		EUIActionRepeatMode::RepeatDisabled);
	CommandList->MapAction(
		FGaussianSplatEditorCommands::Get().InvertSelection,
		FExecuteAction::CreateUObject(this, &UGaussianSplatEditorEdMode::InvertSelection),
		FCanExecuteAction::CreateWeakLambda(this, [this]()
		{
			const UInteractiveToolManager* ToolManager = GetToolManager();
			return CanEditSplats() && ToolManager && ToolManager->HasAnyActiveTool();
		}));
	CommandList->MapAction(
		FGaussianSplatEditorCommands::Get().HideSelected,
		FExecuteAction::CreateUObject(this, &UGaussianSplatEditorEdMode::HideSelected),
		FCanExecuteAction::CreateWeakLambda(this, [this]()
		{
			return EditSession && EditSession->HasSelectedVisibleSplats();
		}));
}

TMap<FName, TArray<TSharedPtr<FUICommandInfo>>> UGaussianSplatEditorEdMode::GetModeCommands() const
{
	return FGaussianSplatEditorCommands::Get().GetToolCommands();
}

void UGaussianSplatEditorEdMode::OnToolStarted(UInteractiveToolManager* Manager, UInteractiveTool* Tool)
{
	const UGaussianSplatEditorSelectionToolBase* SelectionTool = Cast<UGaussianSplatEditorSelectionToolBase>(Tool);
	if (!SelectionTool)
	{
		return;
	}

	GetToolManager()->DisplayMessage(SelectionTool->GetToolMessage(), EToolMessageLevel::UserNotification);
}

void UGaussianSplatEditorEdMode::OnToolEnded(UInteractiveToolManager* Manager, UInteractiveTool* Tool)
{
	if (!Cast<UGaussianSplatEditorSelectionToolBase>(Tool))
	{
		return;
	}

	GetToolManager()->DisplayMessage(FText::GetEmpty(), EToolMessageLevel::UserNotification);
}

void UGaussianSplatEditorEdMode::CancelActiveToolAction()
{
	UInteractiveToolManager* ToolManager = GetToolManager();
	IInteractiveToolNestedAcceptCancelAPI* CancelAPI = ToolManager ? Cast<IInteractiveToolNestedAcceptCancelAPI>(ToolManager->GetActiveTool(EToolSide::Mouse)) : nullptr;
	if (CancelAPI && CancelAPI->CanCurrentlyNestedCancel() && CancelAPI->ExecuteNestedCancelCommand())
	{
		return;
	}

	if (EditSession)
	{
		EditSession->ClearSelection();
	}
}

bool UGaussianSplatEditorEdMode::HasSelection() const
{
	return EditSession && EditSession->HasSelectedSplats();
}

void UGaussianSplatEditorEdMode::InvertSelection()
{
	if (EditSession)
	{
		EditSession->InvertSelection();
	}
}

void UGaussianSplatEditorEdMode::HideSelected()
{
	if (EditSession)
	{
		const FScopedTransaction Transaction(LOCTEXT("HideSelectedTransaction", "Hide Selected Splats"));
		EditSession->HideSelected();
	}
}


int64 UGaussianSplatEditorEdMode::GetNumPendingChanges() const
{
	return EditSession ? EditSession->GetNumPendingHides() + EditSession->GetNumPendingUnhides() : 0;
}

void UGaussianSplatEditorEdMode::ApplyPendingChanges()
{
	if (EditSession && EditSession->HasPendingChanges())
	{
		EndActiveTool();

		const FScopedTransaction Transaction(LOCTEXT("ApplyTransaction", "Apply Splat Visibility"));
		EditSession->Apply();
	}
}

void UGaussianSplatEditorEdMode::EndActiveTool()
{
	UInteractiveToolManager* ToolManager = GetToolManager();
	if (ToolManager && ToolManager->HasAnyActiveTool())
	{
		ToolManager->DeactivateTool(EToolSide::Mouse, EToolShutdownType::Completed);
		if (EditSession)
		{
			EditSession->ClearSelection();
		}
	}
}

void UGaussianSplatEditorEdMode::UpdateEditView()
{
	const TSharedPtr<FGaussianSplatEditorViewModel> ViewModel = WeakViewModel.Pin();
	if (!ViewModel || !EditSession)
	{
		return;
	}

	const UInteractiveToolManager* ToolManager = GetToolManager();
	const bool bToolActive = ToolManager && ToolManager->HasAnyActiveTool();

	// Covers tools ended by the tools framework, eg: undoing their activation, which skips EndActiveTool. Switching
	// tools ends and starts within one call, so the selection is kept across a switch.
	if (!bToolActive && EditSession->HasSelectedSplats())
	{
		EditSession->ClearSelection();
	}

	// CanEditSplats also covers Preview Result
	const bool bCanEdit = CanEditSplats();
	const bool bShowSourcePreview = bCanEdit && (bToolActive || EditSession->HasPendingChanges());
	ViewModel->SetShowSourcePreview(bShowSourcePreview);

	// Masks only cover LOD0, so edits are drawn correctly only while LOD0 is drawn
	EditSession->SetForceFinestLOD(bShowSourcePreview || EditSession->IsPreviewingResult());

	if (bToolActive && !bCanEdit)
	{
		EndActiveTool();
	}
}

void UGaussianSplatEditorEdMode::OnSourcePreviewChanged()
{
	const TSharedPtr<FGaussianSplatEditorViewModel> ViewModel = WeakViewModel.Pin();
	if (EditSession)
	{
		EditSession->SetSourcePreview(ViewModel ? ViewModel->GetSourcePreview() : nullptr);
	}
}

#undef LOCTEXT_NAMESPACE
