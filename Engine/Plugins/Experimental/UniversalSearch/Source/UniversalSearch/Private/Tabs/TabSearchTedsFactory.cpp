// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Tabs/TabSearchTedsFactory.h"

#include "DataStorage/Queries/Conditions.h"
#include "Elements/Interfaces/TypedElementDataStorageInterface.h"
#include "Elements/Interfaces/TypedElementQueryStorageInterfaces.h"
#include "Standard/StandardOperationSystems.h"
#include "Tabs/TabSearchColumns.h"
#include "Tabs/TabSearchIndex.h"
#include "TedsOperationColumns.h"
#include "TedsOperationInput.h"
#include "UI/ResultWidgets.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/SNullWidget.h"
#include "Widgets/Text/STextBlock.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(TabSearchTedsFactory)

#define LOCTEXT_NAMESPACE "UniversalSearchTabs"

namespace UE::UniversalSearch::Tabs::Private
{
	using namespace UE::Editor::DataStorage;

	static bool ProbeOpen(const ICoreProvider& Storage, RowHandle Input)
	{
		return Storage.HasColumns<FUniversalSearchTabColumn>(Operations::Utilities::GetSourceRow(Storage, Input));
	}

	static bool TestOpen(ICoreProvider& Storage, RowHandle Input)
	{
		FTabIndex* Index = FTabIndex::Get();
		FText Description = LOCTEXT("NoTabIndex", "Panels can't be searched.");
		const bool bCanOpen = Index && Index->CanOpen(Operations::Utilities::GetSourceRow(Storage, Input), Description);
		if (FText* InputDescription = Operations::Utilities::GetDescriptionPtr(Storage, Input))
		{
			*InputDescription = MoveTemp(Description);
		}
		return bCanOpen;
	}

	static TOptional<Operations::FResult> ApplyOpen(ICoreProvider& Storage, RowHandle Input)
	{
		if (!TestOpen(Storage, Input) || !FTabIndex::Get()->Open(Operations::Utilities::GetSourceRow(Storage, Input)))
		{
			return {};
		}
		return Operations::FResult();
	}
}

void UUniversalSearchTabTedsFactory::RegisterTables(UE::Editor::DataStorage::ICoreProvider& DataStorage)
{
	using namespace UE::Editor::DataStorage;
	DataStorage.RegisterTable(TTypedElementColumnTypeList<FUniversalSearchTabColumn>(), UE::UniversalSearch::Tabs::TabTableName);
}

void UUniversalSearchTabTedsFactory::PostRegister(UE::Editor::DataStorage::ICoreProvider& DataStorage)
{
	using namespace UE::Editor::DataStorage;
	using namespace UE::UniversalSearch::Tabs;

	FTabIndex::Startup(DataStorage);
	if (UOpenOperationSystem* OperationSystem = DataStorage.FindFactory<UOpenOperationSystem>())
	{
		OpenOperationRow = OperationSystem->AddOperation(TEXT("OpenTab"), &UE::UniversalSearch::Tabs::Private::ApplyOpen,
			&UE::UniversalSearch::Tabs::Private::TestOpen, &UE::UniversalSearch::Tabs::Private::ProbeOpen);
		if (DataStorage.IsRowAvailable(OpenOperationRow))
		{
			DataStorage.AddColumn(OpenOperationRow, Operations::FLabelColumn{ .Value = LOCTEXT("TabLabel", "Panel") });
		}
	}
}

void UUniversalSearchTabTedsFactory::PreShutdown(UE::Editor::DataStorage::ICoreProvider& DataStorage)
{
	if (DataStorage.IsRowAvailable(OpenOperationRow))
	{
		DataStorage.RemoveRow(OpenOperationRow);
	}
	OpenOperationRow = UE::Editor::DataStorage::InvalidRowHandle;
	UE::UniversalSearch::Tabs::FTabIndex::Shutdown();
}

void UUniversalSearchTabTedsFactory::RegisterWidgetConstructors(UE::Editor::DataStorage::ICoreProvider& DataStorage,
	UE::Editor::DataStorage::IUiProvider& DataStorageUi) const
{
	using namespace UE::Editor::DataStorage;
	using namespace UE::Editor::DataStorage::Queries;

	DataStorageUi.RegisterWidgetFactory<FUniversalSearchTabLabelWidgetConstructor>(
		DataStorageUi.FindPurpose(IUiProvider::FPurposeInfo("UniversalSearch", "SearchResult", "Label").GeneratePurposeID()),
		TColumn<FUniversalSearchTabColumn>());
}

FUniversalSearchTabLabelWidgetConstructor::FUniversalSearchTabLabelWidgetConstructor()
	: Super(StaticStruct())
{
}

TSharedPtr<SWidget> FUniversalSearchTabLabelWidgetConstructor::CreateWidget(UE::Editor::DataStorage::ICoreProvider* DataStorage,
	UE::Editor::DataStorage::IUiProvider* DataStorageUi, UE::Editor::DataStorage::RowHandle DataRow,
	UE::Editor::DataStorage::RowHandle WidgetRow, const UE::Editor::DataStorage::FMetaDataView& Arguments)
{
	const FUniversalSearchTabColumn* Tab = DataStorage ? DataStorage->GetColumn<FUniversalSearchTabColumn>(DataRow) : nullptr;
	if (!Tab)
	{
		return SNullWidget::NullWidget;
	}
	// The groups give way first when the row is too narrow, as the other results' details do.
	return SNew(SHorizontalBox)
		+ SHorizontalBox::Slot()
		.AutoWidth()
		[
			SNew(STextBlock)
				.Text(Tab->Label)
				.ToolTipText(Tab->ToolTip.IsEmpty() ? Tab->Label : Tab->ToolTip)
				.Font(UE::UniversalSearch::UI::GetResultFont())
		]
		+ SHorizontalBox::Slot()
		.FillWidth(1.0f)
		.Padding(6.0f, 0.0f, 0.0f, 0.0f)
		[
			SNew(STextBlock)
				.Text(Tab->Path)
				.ToolTipText(Tab->Path)
				.Font(UE::UniversalSearch::UI::GetResultFont())
				.OverflowPolicy(ETextOverflowPolicy::Ellipsis)
				.ColorAndOpacity(FSlateColor::UseSubduedForeground())
		];
}

#undef LOCTEXT_NAMESPACE
