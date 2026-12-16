// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "SourceControlViewportToolTips.h"
#include "SourceControlViewportUtils.h"
#include "Framework/Application/SlateApplication.h"
#include "Widgets/SToolTip.h"
#include "Widgets/SCanvas.h"
#include "Fonts/FontMeasure.h"
#include "DataStorage/Features.h"
#include "Editor.h"
#include "Elements/Columns/TypedElementPackageColumns.h"
#include "Elements/Columns/TypedElementVisibilityColumns.h"
#include "Elements/Framework/TypedElementRegistry.h"
#include "Elements/Framework/TypedElementSelectionSet.h"
#include "Elements/Interfaces/TedsTypedElementBridgeInterface.h"
#include "Elements/Interfaces/TypedElementDataStorageInterface.h"
#include "HitProxies.h"
#include "LevelEditor.h"
#include "ISourceControlModule.h"
#include "ISourceControlProvider.h"
#include "Selection.h"
#include "SLevelViewport.h"

#define LOCTEXT_NAMESPACE "SourceControlViewportToolTips"

FSourceControlViewportToolTips::FSourceControlViewportToolTips()
{
}

FSourceControlViewportToolTips::~FSourceControlViewportToolTips()
{
	FTSTicker::RemoveTicker(TickHandle);
	TickHandle.Reset();
}

void FSourceControlViewportToolTips::Init()
{
	TickHandle = FTSTicker::GetCoreTicker().AddTicker(
		FTickerDelegate::CreateRaw(this, &FSourceControlViewportToolTips::Tick)
	);
}

void FSourceControlViewportToolTips::SetEnabled(bool bInEnabled)
{
	bEnabled = bInEnabled;
}

bool FSourceControlViewportToolTips::Tick(float DeltaTime)
{
	UpdateCanvas(DeltaTime);
	return true;
}

void FSourceControlViewportToolTips::UpdateCanvas(float DeltaTime)
{
	if (CanvasWidget.IsValid())
	{
		// Remove the canvas if the active viewport changed.
		if (GCurrentLevelEditingViewportClient != nullptr)
		{
			TSharedPtr<SLevelViewport> LevelViewportWidget = StaticCastSharedPtr<SLevelViewport>(GCurrentLevelEditingViewportClient->GetEditorViewportWidget());
			if (LevelViewportWidget != ViewportWidget)
			{
				RemoveCanvas();
			}
		}
	}

	if (CanvasWidget.IsValid() && !bEnabled)
	{
		// Remove the canvas if the tooltips got disabled.
		RemoveCanvas();
	}

	if (!CanvasWidget.IsValid() && bEnabled)
	{
		// Insert the canvas if the active viewport is perspective.
		InsertCanvas();
	}

	if (CanvasWidget.IsValid() && ToolTipWidget.IsValid() && ViewportWidget.IsValid())
	{
		if (TSharedPtr<SLevelViewport> ViewportWidgetPtr = ViewportWidget.Pin())
		{
			FViewport* Viewport = ViewportWidgetPtr->GetViewportClient()->Viewport;
			if (Viewport && Viewport->GetRenderTargetTexture())
			{
				int32 MouseX = Viewport->GetMouseX();
				int32 MouseY = Viewport->GetMouseY();
				if (ActorMouseX != MouseX || ActorMouseY != MouseY)
				{
					UpdateToolTip(FTypedElementHandle());
					DelayTime = 0;

					ActorMouseX = MouseX;
					ActorMouseY = MouseY;
				}
				else
				{
					DelayTime += DeltaTime;
				}

				if (DelayTime >= 0.15f) // See: Slate.TooltipSummonDelay
				{
					// Covers actors and entities alike.
					HHitProxy* HitProxy = Viewport->GetHitProxy(MouseX, MouseY);
					UpdateToolTip(HitProxy != nullptr ? HitProxy->GetElementHandle() : FTypedElementHandle());
				}
			}
			else
			{
				UpdateToolTip(FTypedElementHandle());
			}
		}
	}
}

void FSourceControlViewportToolTips::UpdateToolTip(const FTypedElementHandle& InElementHandle)
{
	using namespace UE::Editor::DataStorage;

	ToolTipText = FText::GetEmpty();

	UTypedElementRegistry* Registry = UTypedElementRegistry::GetInstance();
	UTypedElementSelectionSet* SelectionSet = GEditor != nullptr ? GEditor->GetSelectedActors()->GetElementSelectionSet() : nullptr;
	ICoreProvider* DataStorage = GetMutableDataStorageFeature<ICoreProvider>(StorageFeatureName);
	if (InElementHandle && Registry != nullptr && SelectionSet != nullptr && DataStorage != nullptr)
	{
		// Actors are selected instead of their components, and their row owns the package.
		const FTypedElementHandle ElementHandle = SelectionSet->GetSelectionElement(InElementHandle, ETypedElementSelectionMethod::Primary);

		RowHandle Row = InvalidRowHandle;
		if (TTypedElement<ITedsTypedElementBridgeInterface> BridgeElement = Registry->GetElement<ITedsTypedElementBridgeInterface>(ElementHandle))
		{
			Row = BridgeElement.GetRowHandle();
		}

		const FTypedElementPackageReference* PackageReference = DataStorage->IsRowAvailable(Row) ? DataStorage->GetColumn<FTypedElementPackageReference>(Row) : nullptr;
		const FVisibleInEditorColumn* Visibility = DataStorage->IsRowAvailable(Row) ? DataStorage->GetColumn<FVisibleInEditorColumn>(Row) : nullptr;

		const bool bExternal = PackageReference != nullptr && DataStorage->HasColumns<FTedsPrimaryPackageObjectTag>(Row);
		const bool bIgnored = !bExternal;
		const bool bSelected = SelectionSet->IsElementSelected(ElementHandle, FTypedElementIsSelectedOptions());
		const bool bHidden = Visibility != nullptr && !Visibility->bIsVisibleInEditor;
		if (!bIgnored && !bSelected && !bHidden)
		{
			if (const FTypedElementPackageFilePathOnDiskColumn* FilePath = DataStorage->GetColumn<FTypedElementPackageFilePathOnDiskColumn>(PackageReference->Row))
			{
				const FString& SourceFileName = FilePath->FilePathOnDisk;

				ISourceControlModule& SourceControlModule = ISourceControlModule::Get();
				ISourceControlProvider& SourceControlProvider = SourceControlModule.GetProvider();
				if (SourceControlModule.IsEnabled())
				{
					FSourceControlStatePtr State = SourceControlProvider.GetState(SourceFileName, EStateCacheUsage::Use);
					if (State.IsValid() && State->IsSourceControlled())
					{
						FString Who;

						bool bNotAtHeadRevision = !State->IsCurrent();
						bool bCheckedOutByOtherUser = State->IsCheckedOutOther(&Who);
						bool bCheckedOut = State->IsCheckedOut();
						bool bOpenForAdd = State->IsAdded();

						bool bNotAtHeadRevisionEnabled = false;
						bool bCheckedOutByOtherUserEnabled = false;
						bool bCheckedOutEnabled = false;
						bool bOpenForAddEnabled = false;

						if (TSharedPtr<SLevelViewport> ViewportWidgetPtr = ViewportWidget.Pin())
						{
							bNotAtHeadRevisionEnabled = SourceControlViewportUtils::GetFeedbackEnabled(ViewportWidgetPtr->GetViewportClient().Get(), ESourceControlStatus::NotAtHeadRevision);
							bCheckedOutByOtherUserEnabled = SourceControlViewportUtils::GetFeedbackEnabled(ViewportWidgetPtr->GetViewportClient().Get(), ESourceControlStatus::CheckedOutByOtherUser);
							bCheckedOutEnabled = SourceControlViewportUtils::GetFeedbackEnabled(ViewportWidgetPtr->GetViewportClient().Get(), ESourceControlStatus::CheckedOut);
							bOpenForAddEnabled = SourceControlViewportUtils::GetFeedbackEnabled(ViewportWidgetPtr->GetViewportClient().Get(), ESourceControlStatus::OpenForAdd);
						}

						if (bNotAtHeadRevision && bNotAtHeadRevisionEnabled)
						{
							ToolTipText = LOCTEXT("NotAtHeadRevision", "File(s) out of sync");
						}
						else if (bCheckedOutByOtherUser && bCheckedOutByOtherUserEnabled)
						{
							ToolTipText = FText::Format(LOCTEXT("CheckedOutOtherUser", "File(s) checked out by {0}"), FText::FromString(Who));
						}
						else if (bCheckedOut && bCheckedOutEnabled)
						{
							ToolTipText = LOCTEXT("CheckedOut", "File(s) checked out by you");
						}
						else if (bOpenForAdd && bOpenForAddEnabled)
						{
							ToolTipText = LOCTEXT("OpenForAdd", "File(s) added by you");
						}
					}
				}
			}
		}
	}

	ToolTipWidget->SetVisibility(ToolTipText.IsEmpty() ? EVisibility::Hidden : EVisibility::Visible);
}

void FSourceControlViewportToolTips::InsertCanvas()
{
	check(!CanvasWidget.IsValid());
	check(!ToolTipWidget.IsValid());
	check(!ViewportWidget.IsValid());

	if (GCurrentLevelEditingViewportClient != nullptr && GCurrentLevelEditingViewportClient->IsPerspective())
	{
		TSharedPtr<SLevelViewport> LevelViewport = StaticCastSharedPtr<SLevelViewport>(GCurrentLevelEditingViewportClient->GetEditorViewportWidget());
		if (LevelViewport.IsValid())
		{
			CanvasWidget = SNew(SCanvas)
			+SCanvas::Slot()
				.Position(this, &FSourceControlViewportToolTips::GetToolTipPosition)
				.Size(this, &FSourceControlViewportToolTips::GetToolTipSize)
			[
				SAssignNew(ToolTipWidget, SToolTip)
				.Font(FCoreStyle::Get().GetFontStyle("ToolTip.Font"))
				.Text_Lambda([this]() { return ToolTipText; })
				.Visibility(EVisibility::Hidden)
			];

			ViewportWidget = LevelViewport;
			ViewportWidget.Pin()->AddOverlayWidget(CanvasWidget.ToSharedRef());
		}
	}
}

void FSourceControlViewportToolTips::RemoveCanvas()
{
	if (TSharedPtr<SLevelViewport> ViewportWidgetPtr = ViewportWidget.Pin())
	{
		ViewportWidgetPtr->RemoveOverlayWidget(CanvasWidget.ToSharedRef());
	}

	CanvasWidget.Reset();
	ToolTipWidget.Reset();
	ViewportWidget.Reset();
}

FVector2D FSourceControlViewportToolTips::GetToolTipPosition() const
{
	FVector2D Result = FVector2D::Zero();

	// Taken from SlateUser.cpp
	static const FVector2f TooltipOffsetFromMouse(12.0f, 8.0f);
	static const FVector2f TooltipOffsetFromForceField(4.0f, 3.0f);

	if (TSharedPtr<SLevelViewport> ViewportWidgetPtr = ViewportWidget.Pin())
	{
		FIntPoint ViewportOrigin;
		FIntPoint ViewportSize;
		ViewportWidgetPtr->GetViewportClient()->GetViewportDimensions(ViewportOrigin, ViewportSize);

		int32 MouseX = 0;
		int32 MouseY = 0;
		if (FViewport* Viewport = ViewportWidgetPtr->GetViewportClient()->Viewport)
		{
			MouseX = Viewport->GetMouseX();
			MouseY = Viewport->GetMouseY();
		}

		FVector2D ToolTipPos(MouseX + TooltipOffsetFromMouse.X, MouseY + TooltipOffsetFromMouse.Y);
		FVector2D ToolTipSize = GetToolTipSize();
	
		if (ToolTipPos.X + ToolTipSize.X + TooltipOffsetFromForceField.X > ViewportSize.X)
		{
			// Flip tooltip left so we don't overflow on the right.
			ToolTipPos.X = MouseX - TooltipOffsetFromMouse.X - ToolTipSize.X;
		}
		if (ToolTipPos.Y + ToolTipSize.Y + TooltipOffsetFromForceField.Y > ViewportSize.Y)
		{
			// Flip tooltip up so we don't overflow on the bottom.
			ToolTipPos.Y = MouseY - TooltipOffsetFromMouse.Y - ToolTipSize.Y;
		}

		Result = ToolTipPos;
	}

	return Result;
}

FVector2D FSourceControlViewportToolTips::GetToolTipSize() const
{
	FVector2D Result = FVector2D::Zero();
	
	if (ToolTipWidget.IsValid())
	{
		FSlateFontInfo FontInfo = FCoreStyle::Get().GetFontStyle("ToolTip.Font");

		FVector2f TextSize = FSlateApplication::Get().GetRenderer()->GetFontMeasureService()->Measure(ToolTipText, FontInfo);
		FVector2f TextMargin = FVector2f(2 * 11.f, 2 * 11.f);

		Result = FVector2D(TextSize + TextMargin);
	}

	return Result;
}

#undef LOCTEXT_NAMESPACE