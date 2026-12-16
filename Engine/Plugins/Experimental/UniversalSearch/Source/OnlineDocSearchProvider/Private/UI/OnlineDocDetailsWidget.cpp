// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "UI/OnlineDocDetailsWidget.h"

#include "Columns/SlateDelegateColumns.h"
#include "Containers/StringFwd.h"
#include "Elements/Columns/TypedElementCompatibilityColumns.h"
#include "Elements/Columns/TypedElementMiscColumns.h"
#include "Elements/Framework/TypedElementAttributeBinding.h"
#include "SWebBrowserView.h"
#include "OnlineDocColumns.h"
#include "Widgets/Text/STextBlock.h"
#include "WebBrowserModule.h"

#define LOCTEXT_NAMESPACE "OnlineDocUniversalSearchModule"

//
// UOnlineDocLabelWidgetFactory
//

void UOnlineDocDetailsWidgetFactory::RegisterWidgetConstructors(
	UE::Editor::DataStorage::ICoreProvider& DataStorage,
	UE::Editor::DataStorage::IUiProvider& DataStorageUi) const
{
	using namespace UE::Editor::DataStorage::Queries;

	DataStorageUi.RegisterWidgetFactory<FOnlineDocDetailsWidgetConstructor>(
	DataStorageUi.FindPurpose(IUiProvider::FPurposeInfo("UniversalSearch", "SearchResult", "Details").GeneratePurposeID()),
		TColumn<FOnlineDocLinkColumn>() && TColumn<FOnlineDocTag>());
}




//
// FOnlineDocDetailsWidgetConstructor
//

FOnlineDocDetailsWidgetConstructor::FOnlineDocDetailsWidgetConstructor()
	: Super(StaticStruct())
{
	// SWebBrowserView never loads the module itself, so load it before the first widget is created.
	IWebBrowserModule::Get();
}

TSharedPtr<SWidget> FOnlineDocDetailsWidgetConstructor::CreateWidget(
	UE::Editor::DataStorage::ICoreProvider* DataStorage,
	UE::Editor::DataStorage::IUiProvider* DataStorageUi,
	UE::Editor::DataStorage::RowHandle DataRow,
	UE::Editor::DataStorage::RowHandle WidgetRow,
	const UE::Editor::DataStorage::FMetaDataView& Arguments)
{
	using namespace UE::Editor::DataStorage;

	if (!IWebBrowserModule::Get().IsWebModuleAvailable())
	{
		return SNew(STextBlock)
			.Text(LOCTEXT("WebBrowserModuleUnavailable", "Unable to display documentation: the web browser module is unavailable."));
	}

	FAttributeBinder Binder(DataRow, DataStorage);
	return SNew(SWebBrowserView)
		.InitialURL(Binder.BindData(&FOnlineDocLinkColumn::Url).Get())
		.ShowErrorMessage(false);
}

TConstArrayView<const UScriptStruct*> FOnlineDocDetailsWidgetConstructor::GetAdditionalColumnsList() const
{
	using namespace UE::Editor::DataStorage;
	static TTypedElementColumnTypeList<FOnlineDocDetailsWidgetTag> Columns;
	return Columns;
}


#undef LOCTEXT_NAMESPACE
