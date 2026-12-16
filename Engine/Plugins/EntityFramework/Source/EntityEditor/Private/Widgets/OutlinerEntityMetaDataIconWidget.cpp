// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Widgets/OutlinerEntityMetaDataIconWidget.h"

#include "Columns/EntityMetaDataColumns.h"
#include "Elements/Columns/TypedElementTypeInfoColumns.h"
#include "Elements/Framework/TypedElementQueryBuilder.h"
#include "Elements/Interfaces/TypedElementDataStorageUiInterface.h"
#include "Widgets/Images/SLayeredImage.h"
#include "Widgets/OutlinerEntityMetaDataTextWidget.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(OutlinerEntityMetaDataIconWidget)

void UOutlinerEntityMetaDataIconWidgetFactory::RegisterWidgetConstructors(UE::Editor::DataStorage::ICoreProvider& DataStorage, UE::Editor::DataStorage::IUiProvider& DataStorageUi) const
{
	using namespace UE::Editor::DataStorage;
	using namespace UE::Editor::DataStorage::Queries;

	// The generic icon asks for the type columns only. This one also asks for the metadata tag, so it is the one chosen for a metadata row.
	DataStorageUi.RegisterWidgetFactory<FOutlinerEntityMetaDataIconWidgetConstructor>(DataStorageUi.FindPurpose(IUiProvider::FPurposeInfo("SceneOutliner", "RowLabel", "Icon").GeneratePurposeID()), TColumn<FEntityMetaDataTag>() && (TColumn<FTypedElementClassTypeInfoColumn>() || TColumn<FTypedElementScriptStructTypeInfoColumn>()));
}

FOutlinerEntityMetaDataIconWidgetConstructor::FOutlinerEntityMetaDataIconWidgetConstructor()
	: Super(FOutlinerEntityMetaDataIconWidgetConstructor::StaticStruct())
{
}

TSharedPtr<SWidget> FOutlinerEntityMetaDataIconWidgetConstructor::CreateWidget(UE::Editor::DataStorage::ICoreProvider* DataStorage, UE::Editor::DataStorage::IUiProvider* DataStorageUi, UE::Editor::DataStorage::RowHandle TargetRow, UE::Editor::DataStorage::RowHandle WidgetRow, const UE::Editor::DataStorage::FMetaDataView& Arguments)
{
	const TSharedPtr<SWidget> IconWidget = Super::CreateWidget(DataStorage, DataStorageUi, TargetRow, WidgetRow, Arguments);

	// The generic icon is a layered image. Only the color of its first image is replaced.
	if (IconWidget.IsValid() && IconWidget->GetType() == FName(TEXT("SLayeredImage")))
	{
		StaticCastSharedPtr<SLayeredImage>(IconWidget)->SetColorAndOpacity(UE::EntityEditor::NotLoadedEntityLook::GetNameAndIconColor());
	}

	return IconWidget;
}

const FOutlinerIconWidgetLogic& FOutlinerEntityMetaDataIconWidgetConstructor::GetLogic() const
{
	static FOutlinerIconWidgetLogic Logic;
	return Logic;
}
