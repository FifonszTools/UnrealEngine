// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "UI/TedsWidgetDecorator.h"

#include "Columns/SlateDelegateColumns.h"
#include "DataStorage/Features.h"
#include "Elements/Columns/TypedElementMiscColumns.h"
#include "Elements/Interfaces/TypedElementDataStorageInterface.h"
#include "Framework/Application/SlateApplication.h"
#include "Layout/WidgetPath.h"
#include "UI/ResultActions.h"

void STedsWidgetDecorator::Construct(const FArguments& InArgs)
{
	UiRowHandle = InArgs._UiRowHandle;

	ChildSlot
	[
		InArgs._Content.Widget
	];
}

void STedsWidgetDecorator::SetContent(const TSharedRef< SWidget >& InContent)
{
	ChildSlot
	[
		InContent
	];
}

FReply STedsWidgetDecorator::OnMouseButtonUp(const FGeometry& Geometry, const FPointerEvent& MouseEvent)
{
	using namespace UE::Editor::DataStorage;

	if (MouseEvent.GetEffectingButton() == EKeys::RightMouseButton)
	{
		if (ICoreProvider* Teds = GetMutableDataStorageFeature<ICoreProvider>(StorageFeatureName))
		{
			// The TEDS actions for the result; the label widget's own menu only when there are none
			TSharedPtr<SWidget> WidgetMenu;
			if (FWidgetContextMenuColumn* ContextMenu = Teds->GetColumn<FWidgetContextMenuColumn>(UiRowHandle);
				ContextMenu && ContextMenu->OnContextMenuOpening && ContextMenu->OnContextMenuOpening->IsBound())
			{
				WidgetMenu = ContextMenu->OnContextMenuOpening->Execute();
			}
			const FTypedElementRowReferenceColumn* DataRow = Teds->GetColumn<FTypedElementRowReferenceColumn>(UiRowHandle);
			const TSharedPtr<SWidget> MenuWidget = DataRow ? UE::UniversalSearch::UI::ResultActions::MakeMenu(*Teds, DataRow->Row, WidgetMenu) : WidgetMenu;
			{
				if (MenuWidget)
				{
					FVector2f SummonLocation = MouseEvent.GetScreenSpacePosition();
					FWidgetPath WidgetPath = MouseEvent.GetEventPath() != nullptr ? *MouseEvent.GetEventPath() : FWidgetPath();
					FSlateApplication::Get().PushMenu(AsShared(), WidgetPath, MenuWidget.ToSharedRef(), SummonLocation, 
						FPopupTransitionEffect(FPopupTransitionEffect::ContextMenu));

					return FReply::Handled().ReleaseMouseCapture();
				}
			}
		}
	}
	return FReply::Unhandled();
}

FReply STedsWidgetDecorator::OnMouseButtonDoubleClick(const FGeometry& Geometry, const FPointerEvent& MouseEvent)
{
	using namespace UE::Editor::DataStorage;

	if (MouseEvent.GetEffectingButton() == EKeys::LeftMouseButton)
	{
		if (ICoreProvider* Teds = GetMutableDataStorageFeature<ICoreProvider>(StorageFeatureName))
		{
			if (const FTypedElementRowReferenceColumn* DataRow = Teds->GetColumn<FTypedElementRowReferenceColumn>(UiRowHandle);
				DataRow && UE::UniversalSearch::UI::ResultActions::RunDefault(*Teds, DataRow->Row))
			{
				// Closes the search palette, as Enter does.
				FSlateApplication::Get().DismissMenuByWidget(AsShared());
				return FReply::Handled();
			}
			if (FWidgetDoubleClickedColumn* ContextMenu = Teds->GetColumn<FWidgetDoubleClickedColumn>(UiRowHandle);
				ContextMenu && ContextMenu->OnMouseButtonDoubleClick && ContextMenu->OnMouseButtonDoubleClick->IsBound())
			{
				ContextMenu->OnMouseButtonDoubleClick->Execute(UiRowHandle);
			}
		}
	}
	return FReply::Unhandled();
}