// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "UI/ResultWidgets.h"

#include "DataStorage/Features.h"
#include "Columns/UniversalSearchWidgetColumns.h"
#include "Elements/Columns/TypedElementCompatibilityColumns.h"
#include "Elements/Columns/TypedElementIconOverrideColumns.h"
#include "Elements/Columns/TypedElementTypeInfoColumns.h"
#include "Elements/Columns/TypedElementMiscColumns.h"
#include "Elements/Interfaces/TypedElementDataStorageInterface.h"
#include "Elements/Interfaces/TypedElementDataStorageUiInterface.h"
#include "AssetDefinition.h"
#include "AssetDefinitionRegistry.h"
#include "AssetThumbnail.h"
#include "Containers/VersePath.h"
#include "Misc/PackageName.h"
#include "TedsAssetDataColumns.h"
#include "TedsTableViewerUtils.h"
#include "ThumbnailRendering/ThumbnailManager.h"
#include "Tabs/TabSearchColumns.h"
#include "UI/ResultActions.h"
#include "Styling/AppStyle.h"
#include "Styling/CoreStyle.h"
#include "Styling/StyleColors.h"
#include "UniversalSearchWorlds.h"
#include "Widgets/Images/SImage.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/Layout/SSpacer.h"
#include "Widgets/Text/STextBlock.h"
#include "Widgets/SBoxPanel.h"

#define LOCTEXT_NAMESPACE "UniversalSearchModule"

namespace UE::UniversalSearch::UI
{
	namespace Private
	{
		using namespace UE::Editor::DataStorage;

		static const FAssetData* GetRowAssetData(const ICoreProvider& Storage, RowHandle Row)
		{
			const FAssetDataColumn_Experimental* Column = Storage.IsRowAvailable(Row) ? Storage.GetColumn<FAssetDataColumn_Experimental>(Row) : nullptr;
			return Column && Column->AssetData.IsValid() ? &Column->AssetData : nullptr;
		}

		/** The asset a Verse class row stands for, through the Verse path registry's and TEDS asset data's relations. */
		static const FAssetData* GetVerseClassAssetData(const ICoreProvider& Storage, RowHandle ClassRow)
		{
			const RelationTypeHandle TypeInfoOf = Storage.FindRelationType(TEXT("VersePathTypeInfoOf"));
			const RelationTypeHandle VerseTypeAsset = Storage.FindRelationType(UE::Editor::AssetData::VerseTypeAssetRelationName);
			if (!Storage.IsValidRelationType(TypeInfoOf) || !Storage.IsValidRelationType(VerseTypeAsset))
			{
				return nullptr;
			}
			const RowHandle TypeInfoRow = Storage.GetRelationSubject(TypeInfoOf, ClassRow);
			return Storage.IsRowAvailable(TypeInfoRow) ? GetRowAssetData(Storage, Storage.GetRelationObject(VerseTypeAsset, TypeInfoRow)) : nullptr;
		}

		static const FAssetData* FindThumbnailAsset(const ICoreProvider& Storage, RowHandle Row)
		{
			if (const FAssetData* Own = GetRowAssetData(Storage, Row))
			{
				return Own;
			}
			if (const FAssetData* ClassAsset = GetVerseClassAssetData(Storage, Row))
			{
				return ClassAsset;
			}
			const RelationTypeHandle SubClass = Storage.FindRelationType(TEXT("VersePathSubClass"));
			const RowHandle SuperClassRow = Storage.IsValidRelationType(SubClass) ? Storage.GetRelationObject(SubClass, Row) : InvalidRowHandle;
			return Storage.IsRowAvailable(SuperClassRow) ? GetVerseClassAssetData(Storage, SuperClassRow) : nullptr;
		}
	}

	namespace Private
	{
		/** The icon of a result without a thumbnail: its type's icon. */
		static const FSlateBrush* FindResultIcon(ICoreProvider& Storage, RowHandle Row)
		{
			if (const FUniversalSearchTabColumn* Tab = Storage.GetColumn<FUniversalSearchTabColumn>(Row))
			{
				return Tab->Icon.GetOptionalIcon();
			}
			if (Storage.HasColumns<FTypedElementUObjectColumn>(Row) || Storage.HasColumns<FTypedElementClassTypeInfoColumn>(Row)
				|| Storage.HasColumns<FTypedElementIconOverrideColumn>(Row))
			{
				return TableViewerUtils::GetIconForRow(&Storage, Row);
			}
			const RelationTypeHandle TypeInfoOf = Storage.FindRelationType(TEXT("VersePathTypeInfoOf"));
			const RowHandle TypeInfoRow = Storage.IsValidRelationType(TypeInfoOf) ? Storage.GetRelationSubject(TypeInfoOf, Row) : InvalidRowHandle;
			if (Storage.IsRowAvailable(TypeInfoRow) && Storage.HasColumns<FTypedElementClassTypeInfoColumn>(TypeInfoRow))
			{
				return TableViewerUtils::GetIconForRow(&Storage, TypeInfoRow);
			}
			return nullptr;
		}
	}

	TSharedRef<SWidget> MakeResultThumbnail(UE::Editor::DataStorage::RowHandle Item, float Size)
	{
		using namespace UE::Editor::DataStorage;

		TSharedRef<SBox> Box = SNew(SBox).WidthOverride(Size).HeightOverride(Size).HAlign(HAlign_Center).VAlign(VAlign_Center);
		ICoreProvider* Teds = GetMutableDataStorageFeature<ICoreProvider>(StorageFeatureName);
		const FAssetData* AssetData = Teds ? Private::FindThumbnailAsset(*Teds, Item) : nullptr;
		if (!AssetData)
		{
			// Either a thumbnail or an icon, at the icon's size.
			if (const FSlateBrush* Icon = Teds ? Private::FindResultIcon(*Teds, Item) : nullptr)
			{
				Box->SetContent(SNew(SImage).Image(Icon).DesiredSizeOverride(FVector2D(16.0f, 16.0f)).ColorAndOpacity(FSlateColor::UseForeground()));
			}
		}
		else if (UThumbnailManager::Get().GetSharedThumbnailPool().IsValid())
		{
			const TSharedRef<FAssetThumbnail> Thumbnail = MakeShared<FAssetThumbnail>(*AssetData, FMath::CeilToInt32(Size), FMath::CeilToInt32(Size),
				UThumbnailManager::Get().GetSharedThumbnailPool());
			FAssetThumbnailConfig Config;
			Config.bAllowFadeIn = true;
			Config.bForceGenericThumbnail = false;
			// The widget keeps the thumbnail alive through its attributes; it renders when first painted.
			Box->SetContent(Thumbnail->MakeThumbnailWidget(Config));
		}
		return Box;
	}

	namespace Private
	{
		/** What kind of asset an asset without a Verse type is, such as "unreal:Static Mesh". */
		static FText GetUnrealAssetKind(const FAssetData& AssetData)
		{
			const UAssetDefinition* Definition = UAssetDefinitionRegistry::Get() ? UAssetDefinitionRegistry::Get()->GetAssetDefinitionForAsset(AssetData) : nullptr;
			const FText Kind = Definition
				? Definition->GetAssetDisplayName(AssetData)
				: FText::FromString(FName::NameToDisplayString(AssetData.AssetClassPath.GetAssetName().ToString(), false));
			return FText::Format(LOCTEXT("UnrealAssetKind", "unreal:{0}"), Kind);
		}

		/** What a Verse type derives from, such as "verse:material", past the <Name>_reflected class asset reflection generates. */
		static FText GetVerseTypeKind(const ICoreProvider& Storage, RowHandle Row)
		{
			const RelationTypeHandle SubClass = Storage.FindRelationType(TEXT("VersePathSubClass"));
			auto GetSuper = [&Storage, SubClass](RowHandle Class)
				{
					return Storage.IsValidRelationType(SubClass) ? Storage.GetRelationObject(SubClass, Class) : InvalidRowHandle;
				};
			RowHandle SuperRow = GetSuper(Row);
			FName SuperName = Storage.IsRowAvailable(SuperRow) ? GetVersePathName(Storage, SuperRow) : NAME_None;
			if (SuperName.ToString().EndsWith(TEXT("_reflected")))
			{
				SuperRow = GetSuper(SuperRow);
				SuperName = Storage.IsRowAvailable(SuperRow) ? GetVersePathName(Storage, SuperRow) : NAME_None;
			}
			return SuperName.IsNone()
				? LOCTEXT("VerseKind", "verse")
				: FText::Format(LOCTEXT("VerseTypeKind", "verse:{0}"), FText::FromName(SuperName));
		}

		/**
		 * The class or module a Verse field or function is in, such as "field of my_device", "var of my_device" for a var, or "function of
		 * my_device". Empty for other rows.
		 */
		static FText GetVerseFieldDetail(const ICoreProvider& Storage, RowHandle Row)
		{
			static const UScriptStruct* FieldTag = FindObject<UScriptStruct>(nullptr, TEXT("/Script/TedsVersePathRegistry.VersePathKindFieldTag"));
			static const UScriptStruct* VarTag = FindObject<UScriptStruct>(nullptr, TEXT("/Script/TedsVersePathRegistry.VersePathIsVarTag"));
			static const UScriptStruct* FunctionTag = FindObject<UScriptStruct>(nullptr, TEXT("/Script/TedsVersePathRegistry.VersePathKindFunctionTag"));
			const bool bIsFunction = FunctionTag && Storage.HasColumns(Row, TConstArrayView<const UScriptStruct*>(&FunctionTag, 1));
			if (!bIsFunction && (!FieldTag || !Storage.HasColumns(Row, TConstArrayView<const UScriptStruct*>(&FieldTag, 1))))
			{
				return FText::GetEmpty();
			}
			const RelationTypeHandle ChildOf = Storage.FindRelationType(TEXT("VersePathChildOf"));
			const RowHandle Parent = Storage.IsValidRelationType(ChildOf) ? Storage.GetRelationObject(ChildOf, Row) : InvalidRowHandle;
			// The row, not the name, as a Verse name can be None.
			const bool bHasParent = Storage.IsRowAvailable(Parent);
			const FName ParentName = bHasParent ? GetVersePathName(Storage, Parent) : NAME_None;
			const bool bIsVar = VarTag && Storage.HasColumns(Row, TConstArrayView<const UScriptStruct*>(&VarTag, 1));
			if (bIsFunction)
			{
				return !bHasParent
					? LOCTEXT("VerseFunction", "function")
					: FText::Format(LOCTEXT("VerseFunctionOf", "function of {0}"), FText::FromName(ParentName));
			}
			if (!bHasParent)
			{
				return bIsVar ? LOCTEXT("VerseVar", "var") : LOCTEXT("VerseField", "field");
			}
			return FText::Format(bIsVar ? LOCTEXT("VerseVarOf", "var of {0}") : LOCTEXT("VerseFieldOf", "field of {0}"), FText::FromName(ParentName));
		}

		/** The name of the Verse module that hosts a prefab asset: the last segment of its Verse path's parent. Empty for other assets. */
		static FText GetPrefabModule(const FAssetData& AssetData)
		{
			static const FTopLevelAssetPath PrefabClassPath(TEXT("/Script/Entity"), TEXT("EntityPrefab"));
			const UClass* PrefabClass = FindObject<UClass>(PrefabClassPath);
			const UClass* AssetClass = PrefabClass ? FindObject<UClass>(AssetData.AssetClassPath) : nullptr;
			if (!AssetClass || !AssetClass->IsChildOf(PrefabClass))
			{
				return FText::GetEmpty();
			}
			const UE::Core::FVersePath VersePath = FPackageName::GetVersePath(AssetData.GetSoftObjectPath().GetAssetPath());
			TArray<FString> Segments;
			if (VersePath.IsValid())
			{
				VersePath.ToString().ParseIntoArray(Segments, TEXT("/"));
			}
			// The first segment is the domain, such as yourname@epic.com, not a module.
			return Segments.Num() >= 3 ? FText::FromString(Segments[Segments.Num() - 2]) : FText::GetEmpty();
		}

		/**
		 * What a result is or where it is, shown after its label: a prefab's module, an entity's level or editor, or a type's
		 * kind and base.
		 */
		static FText GetResultDetail(const ICoreProvider& Storage, RowHandle Row)
		{
			if (const FAssetDataColumn_Experimental* Asset = Storage.GetColumn<FAssetDataColumn_Experimental>(Row))
			{
				const FText Module = GetPrefabModule(Asset->AssetData);
				return Module.IsEmpty() ? GetUnrealAssetKind(Asset->AssetData) : Module;
			}
			if (const UScriptStruct* VerseNameColumn = GetVersePathNameColumn();
				VerseNameColumn && Storage.HasColumns(Row, TConstArrayView<const UScriptStruct*>(&VerseNameColumn, 1)))
			{
				const FText FieldDetail = GetVerseFieldDetail(Storage, Row);
				return FieldDetail.IsEmpty() ? GetVerseTypeKind(Storage, Row) : FieldDetail;
			}
			if (const FTypedElementWorldColumn* World = Storage.GetColumn<FTypedElementWorldColumn>(Row))
			{
				return GetEditorWorldDisplayName(World->World.Get());
			}
			if (const FTypedElementClassTypeInfoColumn* Class = Storage.GetColumn<FTypedElementClassTypeInfoColumn>(Row))
			{
				const UClass* Super = Class->TypeInfo.IsValid() ? Class->TypeInfo->GetSuperClass() : nullptr;
				return Super
					? FText::Format(LOCTEXT("ClassDetail", "Class : {0}"), FText::FromString(Super->GetName()))
					: LOCTEXT("ClassDetailNoBase", "Class");
			}
			if (const FTypedElementScriptStructTypeInfoColumn* Struct = Storage.GetColumn<FTypedElementScriptStructTypeInfoColumn>(Row))
			{
				const UStruct* Super = Struct->TypeInfo.IsValid() ? Struct->TypeInfo->GetSuperStruct() : nullptr;
				return Super
					? FText::Format(LOCTEXT("StructDetail", "Struct : {0}"), FText::FromString(Super->GetName()))
					: LOCTEXT("StructDetailNoBase", "Struct");
			}
			return FText::GetEmpty();
		}

		static TSharedRef<SWidget> AddResultDetail(const ICoreProvider& Storage, RowHandle Row, TSharedRef<SWidget> Label)
		{
			const FText Detail = GetResultDetail(Storage, Row);
			if (Detail.IsEmpty())
			{
				return Label;
			}
			// The detail gives way first when the row is too narrow, ending in an ellipsis.
			return SNew(SHorizontalBox)
				+ SHorizontalBox::Slot()
				.AutoWidth()
				[
					Label
				]
				+ SHorizontalBox::Slot()
				.FillWidth(1.0f)
				.Padding(6.0f, 0.0f, 0.0f, 0.0f)
				[
					SNew(STextBlock)
						.Text(Detail)
						.Font(GetResultFont())
						.ToolTipText(Detail)
						.OverflowPolicy(ETextOverflowPolicy::Ellipsis)
						.ColorAndOpacity(FSlateColor::UseSubduedForeground())
				];
		}
	}

	const UScriptStruct* GetVersePathNameColumn()
	{
		static const UScriptStruct* NameColumn = FindObject<UScriptStruct>(nullptr, TEXT("/Script/TedsVersePathRegistry.VersePathNameSegmentColumn"));
		return NameColumn;
	}

	FName GetVersePathName(const UE::Editor::DataStorage::ICoreProvider& Storage, UE::Editor::DataStorage::RowHandle Row)
	{
		const UScriptStruct* NameColumn = GetVersePathNameColumn();
		static const FNameProperty* NameProperty = NameColumn ? FindFProperty<FNameProperty>(NameColumn, TEXT("NameSegment")) : nullptr;
		const void* Column = NameProperty ? Storage.GetColumnData(Row, NameColumn) : nullptr;
		return Column ? NameProperty->GetPropertyValue_InContainer(Column) : NAME_None;
	}

	const FSlateFontInfo& GetResultFont()
	{
		static const FSlateFontInfo Font = FCoreStyle::GetDefaultFontStyle("Regular", 11);
		return Font;
	}

	TSharedRef<SWidget> MakeResultLabel(UE::Editor::DataStorage::RowHandle Item)
	{
		using namespace UE::Editor::DataStorage;

		ICoreProvider* Teds = GetMutableDataStorageFeature<ICoreProvider>(StorageFeatureName);
		IUiProvider* TedsUi = GetMutableDataStorageFeature<IUiProvider>(UiFeatureName);
		if (Teds && TedsUi)
		{
			TArray<TWeakObjectPtr<const UScriptStruct>> ColumnTypes;
			Teds->ListColumns(Item, [&ColumnTypes](const UScriptStruct& ColumnType)
				{
					ColumnTypes.Add(&ColumnType);
				});
			
			IUiProvider::FWidgetConstructorPtr Constructor;

			RowHandle PurposeRow =
				TedsUi->FindPurpose(IUiProvider::FPurposeInfo("UniversalSearch", "SearchResult", "Label").GeneratePurposeID());
			IUiProvider::EMatchApproach Match = IUiProvider::EMatchApproach::LongestMatch;
			
			TedsUi->CreateWidgetConstructors(PurposeRow, Match, ColumnTypes, FMetaDataView(),
					[&Constructor](IUiProvider::FWidgetConstructorPtr WidgetConstructor, TConstArrayView<TWeakObjectPtr<const UScriptStruct>>)
						{
							Constructor = MoveTemp(WidgetConstructor);
							return false;
						});

			if (Constructor)
			{
				RowHandle UiRow = Teds->AddRow(Teds->FindTable(TableViewerUtils::GetWidgetTableName()));
				Teds->AddColumn(UiRow, FTypedElementRowReferenceColumn{ .Row = Item });
				Teds->AddColumn<FUniversalSearchDecoratorWidgetTag>(UiRow);

				if (TSharedPtr<SWidget> Widget = TedsUi->ConstructWidget(UiRow, *Constructor, FMetaDataView()))
				{
					return Private::AddResultDetail(*Teds, Item, Widget.ToSharedRef());
				}
			}
			return SNew(STextBlock)
				.Text(FText::AsNumber(Item.AsNumber()))
				.Font(GetResultFont());
		}
		else
		{
			return SNew(STextBlock)
				.Text(LOCTEXT("MissingTedsError", "<Data Storage not available>"))
				.Font(GetResultFont());
		}
	}
} // namespace UE::UniversalSearch::UI

#undef LOCTEXT_NAMESPACE
