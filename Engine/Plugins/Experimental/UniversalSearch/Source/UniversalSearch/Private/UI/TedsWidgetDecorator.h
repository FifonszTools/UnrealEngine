// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Widgets/SCompoundWidget.h"
#include "DataStorage/Handles.h"

struct FTypedElementWidgetConstructor;

class STedsWidgetDecorator : public SCompoundWidget
{
public:

	SLATE_BEGIN_ARGS(STedsWidgetDecorator)
		: _UiRowHandle(UE::Editor::DataStorage::InvalidRowHandle)
		, _Content() {}
		/** The UI Row this widget will be assigned to. */
		SLATE_ARGUMENT(UE::Editor::DataStorage::RowHandle, UiRowHandle)
		/** The actual widget content */
		SLATE_DEFAULT_SLOT(FArguments, Content)
	SLATE_END_ARGS()
	
	void Construct(const FArguments& InArgs);
	
	void SetContent(const TSharedRef<SWidget>& InContent);

	virtual FReply OnMouseButtonUp(const FGeometry& Geometry, const FPointerEvent& MouseEvent) override;
	virtual FReply OnMouseButtonDoubleClick(const FGeometry& Geometry, const FPointerEvent& MouseEvent) override;
	
private:
	
    UE::Editor::DataStorage::RowHandle UiRowHandle = UE::Editor::DataStorage::InvalidRowHandle;
};
