// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "DataStorage/CommonTypes.h"
#include "Widgets/Pickers/TedsPickerDelegates.h"

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "CoreTypes.h"
#include "Input/Reply.h"
#include "Internationalization/Text.h"
#include "Layout/Visibility.h"
#include "Misc/Optional.h"
#include "Templates/SharedPointer.h"
#include "Types/SlateEnums.h"
#include "UObject/NameTypes.h"
#include "UObject/TopLevelAssetPath.h"
#include "Widgets/SCompoundWidget.h"

class FMenuBuilder;
enum class EThumbnailSize : uint8;
struct FGeometry;
struct FPointerEvent;
struct FVirtualPathColumn_Experimental;

namespace UE::Editor::DataStorage
{
	class ICoreProvider;
	class STedsTableViewer;
} // namespace UE::Editor::DataStorage

namespace UE::Editor::DataStorage::QueryStack
{
	class FRowFilterNode;
	class IRowNode;
} // namespace UE::Editor::DataStorage::QueryStack

namespace UE::Editor::AssetData
{
	// Lists the Content Browser assets of a set of classes with standard asset widgets.
	class STedsAssetPickerContext : public SCompoundWidget
	{
	public:
		SLATE_BEGIN_ARGS(STedsAssetPickerContext)
			: _AutohideSearchBar(false)
			, _GenerateRowToolTips(true)
			, _ExpandToolTipsByDefault(true)
			{}
			// Lists the Content Browser assets of these classes and their subclasses; none lists nothing.
			SLATE_ARGUMENT(TArray<FTopLevelAssetPath>, RootClasses)

			// When true, the search bar is hidden and searching is disabled.
			SLATE_ARGUMENT(bool, AutohideSearchBar)

			// When true, each row builds an SRowToolTip.
			SLATE_ARGUMENT(bool, GenerateRowToolTips)

			// When true, row tooltips open with their extended details shown; when false they open collapsed to the summary until Ctrl+Alt is held.
			SLATE_ARGUMENT(bool, ExpandToolTipsByDefault)

			// Stable identity used to persist the picker options per picker instance.
			// When unset, the options are not persisted and last only for this widget's lifetime
			// (mirrors FAssetPickerConfig::SaveSettingsName).
			SLATE_ARGUMENT(FName, SaveSettingsName)

			// Seconds the picker has to be filtering before its progress bar shows; unset follows TEDS.AssetPicker.ProgressBarDelay.
			SLATE_ARGUMENT(TOptional<float>, ProgressBarDelayOverride)

			// Asked once per listed Content Browser asset row: return true to filter the row out of the picker, false to list it.
			SLATE_EVENT(FOnShouldFilterRow, OnShouldFilterAsset)

			// Reports the selected Content Browser asset row; InvalidRowHandle is a cleared selection.
			SLATE_EVENT(FOnSelectionChanged, OnSelectionChanged)
		SLATE_END_ARGS()

		TEDSASSETDATA_API void Construct(const FArguments& InArgs);

		TEDSASSETDATA_API virtual FReply OnMouseWheel(const FGeometry& MyGeometry, const FPointerEvent& MouseEvent) override;
		TEDSASSETDATA_API virtual void Tick(const FGeometry& AllottedGeometry, const double InCurrentTime, const float InDeltaTime) override;

	private:
		TSharedRef<SWidget> MakeTableViewer(const TSharedPtr<DataStorage::QueryStack::IRowNode>& InViewerRowsNode);
		TSharedRef<SWidget> MakeToolbar(bool bSearchingEnabled);
		TSharedRef<SWidget> MakeViewOptionsMenu();
		void AddThumbnailSizeSection(FMenuBuilder& MenuBuilder);
		void AddTooltipExpansionSection(FMenuBuilder& MenuBuilder);

		void RestoreThumbnailSize();
		void SetThumbnailSize(EThumbnailSize NewSize);
		bool IsThumbnailSizeChecked(EThumbnailSize Size) const;

		void InitializeTooltipExpansion(bool bExpandToolTips);
		void ToggleExpandToolTips();
		bool AreToolTipsExpanded() const;

		TSharedRef<DataStorage::QueryStack::FRowFilterNode> MakeSearchFilterNode(const TSharedRef<DataStorage::QueryStack::IRowNode>& InRowSource);
		bool MatchesSearchText(const FVirtualPathColumn_Experimental& VirtualPathColumn) const;
		void OnSearchTextChanged(const FText& InSearchText);

		TOptional<float> GetFilterProgress() const;
		EVisibility GetFilterProgressVisibility() const;

		// The number of listed assets, with the number selected when there is a selection.
		FText GetItemCountText() const;

		// Forwards the table viewer's selection to OnSelectionChanged.
		void OnAssetPickerSelectionChanged(DataStorage::RowHandle Row, ESelectInfo::Type SelectInfo);

		FOnSelectionChanged OnSelectionChanged;

		// The data storage feature this context was constructed against.
		DataStorage::ICoreProvider* Storage = nullptr;

		TSharedPtr<DataStorage::QueryStack::FRowFilterNode> AssetFilterNode;
		TSharedPtr<DataStorage::QueryStack::FRowFilterNode> SearchFilterNode;
		TSharedPtr<DataStorage::QueryStack::IRowNode> ViewerRowsNode;
		// The whitespace-separated search terms, all of which a listed row's virtual path contains.
		TArray<FString> SearchTokens;

		TOptional<float> ProgressBarDelayOverride;
		// When the current filtering started; unset while nothing is filtering.
		TOptional<double> FilterProgressStartTime;
		bool bHasProgressBarDelayElapsed = false;

		// None disables persistence.
		FName SaveSettingsName;

		TSharedPtr<DataStorage::STedsTableViewer> TableViewer;
		EThumbnailSize CurrentThumbnailSize{};
		bool bGenerateRowToolTips = true;
	};
} // namespace UE::Editor::AssetData
