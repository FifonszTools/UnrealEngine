// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "AssetViewTypes.h"
#include "ContentBrowserCommands.h"
#include "ContentBrowserMenuContexts.h"
#include "ContentBrowserMenuUtils.h"
#include "HAL/IConsoleManager.h"
#include "Misc/AssetAccessRestrictions.h"
#include "Misc/DelayedAutoRegister.h"
#include "SAssetView.h"
#include "SContentBrowser.h"
#include "SDocumentationToolTip.h"
#include "ToolMenu.h"
#include "ToolMenus.h"
#include "UObject/NameTypes.h"
#include "UObject/Package.h"
#include "Widgets/Text/SRichTextBlock.h"

#define LOCTEXT_NAMESPACE "ContentBrowser"

namespace UE::Editor::ContentBrowser
{
	namespace Private
	{
		bool IsEpicInternalAssetFeatureEnabled()
		{
			static IConsoleVariable* CVar = IConsoleManager::Get().FindConsoleVariable(TEXT("AssetTools.EnableEpicInternalAssetFeature"));
			return ensure(CVar) ? CVar->GetBool() : false;
		}

		TSharedRef<SWidget> GetExtendedToolTipMouseWheel()
		{
			constexpr float ExtendedToolTipPadding = 8.f;
			return SNew(SBox)
					.Padding(ExtendedToolTipPadding)
					[
						SNew(SRichTextBlock)
						.DecoratorStyleSet(&FAppStyle::Get())
						.TextStyle(&FAppStyle::GetWidgetStyle<FTextBlockStyle>("RichTextBlock.DarkText"))
						.Text(LOCTEXT("CustomSizeToolTip",
							"Hold <RichTextBlock.BoldDarkText>Ctrl</> and use the <RichTextBlock.BoldDarkText>Scroll Wheel</> to scale the thumbnails."
							"\nHold <RichTextBlock.BoldDarkText>Ctrl+Shift</> and use the <RichTextBlock.BoldDarkText>Scroll Wheel</> to cycle through predefined thumbnail sizes."))
					];
		}

		TSharedRef<IToolTip> GetThumbnailSizeToolTip()
		{
			return SNew(SToolTip)
					.BorderImage(FAppStyle::GetBrush("ToolTip.BrightBackground"))
					.TextMargin(FMargin(1.f, 0.f))
					.Content()
					[
						SNew(SDocumentationToolTip)
						.OverrideExtendedToolTipContent(GetExtendedToolTipMouseWheel())
						[
							SNew(STextBlock)
							.ColorAndOpacity(FLinearColor::Black)
							.Text(LOCTEXT("ThumbnailSizeToolTip", "Adjust the size of thumbnails."))
						]
					];
		}

		TSharedRef<SWidget> GetThumbnailSizeWidget()
		{
			return SNew(STextBlock)
				.Text(LOCTEXT("ThumbnailSize", "Thumbnail Size"))
				.ToolTip(GetThumbnailSizeToolTip());
		}
	}
}

FDelayedAutoRegisterHelper SAssetView::AssetViewOptionsMenuRegistration(
	EDelayedRegisterRunPhase::EndOfEngineInit, UE_MODULE_NAME,
	[]
	{
		using namespace UE::Editor::ContentBrowser;

		FToolMenuOwnerScoped OwnerScoped(UE_MODULE_NAME);

		static const FName AssetViewOptionsMenuName("ContentBrowser.AssetViewOptions");
		UToolMenu* Menu = UToolMenus::Get()->RegisterMenu(AssetViewOptionsMenuName);
		Menu->bCloseSelfOnly = true;

		Menu->AddDynamicSection(NAME_Default, FNewToolMenuDelegate::CreateLambda([](UToolMenu* InMenu)
		{
			FName OwningContentBrowserName = NAME_None;
			FFiltersAdditionalParams FilterParams;
			if (UContentBrowserAssetViewContextMenuContext* Context = InMenu->FindContext<UContentBrowserAssetViewContextMenuContext>())
			{
				if (Context->AssetView.IsValid())
				{
					auto SetEntryOrder = [](FToolMenuEntry& InEntry)
					{
						// (entry name, entry to place after) map. If the named entry isn't found, the entry will not have an explicit order.
						static const TMap<FName, FName> EntryOrder = {
							{ "ShowFolders", "ShowFavorite" },
							{ "ShowEmptyFolders", "ShowFolders" },
							{ "OrganizeFolders", "ShowEmptyFolders" }
						};

						if (const FName* InsertAfterEntry = EntryOrder.Find(InEntry.Name))
						{
							InEntry.InsertPosition = FToolMenuInsert(*InsertAfterEntry, EToolMenuInsertType::After);
						}
					};

					const TSharedRef<SAssetView> AssetView = Context->AssetView.Pin().ToSharedRef();

					// ViewType Section
					{
						FToolMenuSection& ViewTypeSection = InMenu->FindOrAddSection(
							"AssetViewType",
							LOCTEXT("ViewTypeHeading", "View Type"));

						ViewTypeSection.AddMenuEntryWithCommandList(FContentBrowserCommands::Get().GridViewShortcut, AssetView->Commands);
						ViewTypeSection.AddMenuEntryWithCommandList(FContentBrowserCommands::Get().ListViewShortcut, AssetView->Commands);
						ViewTypeSection.AddMenuEntryWithCommandList(FContentBrowserCommands::Get().ColumnViewShortcut, AssetView->Commands);

						const FText CustomViewLabel = AssetView->ViewExtender
							? AssetView->ViewExtender->GetViewDisplayName()
							: LOCTEXT("CustomViewOption", "Custom");

						const FText CustomViewTooltip = AssetView->ViewExtender
							? AssetView->ViewExtender->GetViewTooltipText()
							: LOCTEXT("CustomViewOptionToolTip", "A user specified custom view.");

						ViewTypeSection.AddMenuEntry(
							"CustomView",
							CustomViewLabel,
							CustomViewTooltip,
							FSlateIcon(),
							FUIAction(
								FExecuteAction::CreateSP(AssetView, &SAssetView::SetCurrentViewTypeFromMenu, EAssetViewType::Custom),
								FCanExecuteAction(),
								FIsActionChecked::CreateSP(AssetView, &SAssetView::IsCurrentViewType, EAssetViewType::Custom),
								FIsActionButtonVisible::CreateSP(AssetView, &SAssetView::IsCustomViewSet)
							),
							EUserInterfaceActionType::RadioButton
						);
					}

					// Thumbnails Section
					{
						const FToolMenuInsert ThumbnailSectionInsert("Search", EToolMenuInsertType::After);
						FToolMenuSection& ThumbnailSection = InMenu->FindOrAddSection(
							"AssetThumbnails",
							LOCTEXT("ThumbnailsHeading", "Thumbnails"),
							ThumbnailSectionInsert);

						auto CreateThumbnailSizeSubMenu = [AssetView = &AssetView.Get()](UToolMenu* SubMenu)
						{
							FToolMenuSection& SizeSection = SubMenu->FindOrAddSection("ThumbnailSizes");

							for (int32 EnumValue = static_cast<int32>(EThumbnailSize::Tiny); EnumValue < static_cast<int32>(EThumbnailSize::MAX); ++EnumValue)
							{
								SizeSection.AddMenuEntry(
									FName(FString::Printf(TEXT("ThumbnailSizeValue_%d"), EnumValue)),
									SAssetView::ThumbnailSizeToDisplayName((EThumbnailSize)EnumValue),
									FText::GetEmpty(),
									FSlateIcon(),
									FUIAction(
										FExecuteAction::CreateSP(AssetView, &SAssetView::OnThumbnailSizeChanged, (EThumbnailSize)EnumValue),
										FCanExecuteAction::CreateSP(AssetView, &SAssetView::IsThumbnailScalingAllowed),
										FIsActionChecked::CreateSP(AssetView, &SAssetView::IsThumbnailSizeChecked, (EThumbnailSize)EnumValue)
									),
									EUserInterfaceActionType::RadioButton
								);
							}
						};

						ThumbnailSection.AddEntry(FToolMenuEntry::InitSubMenu(
							"ThumbnailSize",
							FToolUIActionChoice(),
							Private::GetThumbnailSizeWidget(),
							FNewToolMenuDelegate::CreateSPLambda(AssetView, CreateThumbnailSizeSubMenu),
							false
						));

						ThumbnailSection.AddMenuEntry(
							"ThumbnailEditMode",
							LOCTEXT("ThumbnailEditModeOption", "Thumbnail Edit Mode"),
							LOCTEXT("ThumbnailEditModeOptionToolTip", "Toggle thumbnail editing mode. When in this mode you can rotate the camera on 3D thumbnails by dragging them."),
							FSlateIcon(),
							FUIAction(
								FExecuteAction::CreateSP(AssetView, &SAssetView::ToggleThumbnailEditMode),
								FCanExecuteAction::CreateSP(AssetView, &SAssetView::IsThumbnailEditModeAllowed),
								FIsActionChecked::CreateSP(AssetView, &SAssetView::IsThumbnailEditMode)
							),
							EUserInterfaceActionType::ToggleButton
						);

						ThumbnailSection.AddMenuEntry(
							"RealTimeThumbnails",
							LOCTEXT("RealTimeThumbnailsOption", "Real-Time Thumbnails"),
							LOCTEXT("RealTimeThumbnailsOptionToolTip", "Renders the assets thumbnails in real-time"),
							FSlateIcon(),
							FUIAction(
								FExecuteAction::CreateSP(AssetView, &SAssetView::ToggleRealTimeThumbnails),
								FCanExecuteAction::CreateSP(AssetView, &SAssetView::CanShowRealTimeThumbnails),
								FIsActionChecked::CreateSP(AssetView, &SAssetView::IsShowingRealTimeThumbnails)
							),
							EUserInterfaceActionType::ToggleButton
						);
					}

					// AssetDetails Section
					{
						const FToolMenuInsert AssetDetailsSectionInsert("Search", EToolMenuInsertType::After);
						FToolMenuSection& AssetDetailsSection = InMenu->FindOrAddSection(
							"AssetDetails",
							LOCTEXT("AssetDetailsName", "Asset Details"),
							AssetDetailsSectionInsert);

						AssetDetailsSection.AddMenuEntry(
							"ThumbnailTooltip",
							LOCTEXT("ThumbnailTooltipExpanded", "Always Expand Tooltips"),
							LOCTEXT("ThumbnailTooltipExpandedTooltip", "Toggle Asset and Folder tooltip expansion default state"),
							FSlateIcon(),
							FUIAction(
									FExecuteAction::CreateSP(AssetView, &SAssetView::ToggleTooltipExpandedState),
									FCanExecuteAction(),
									FIsActionChecked::CreateSP(AssetView, &SAssetView::IsTooltipExpandedByDefault)
								),
							EUserInterfaceActionType::ToggleButton);
					}

					// Show/View Section
					{
						FToolMenuSection& ShowSection = InMenu->FindOrAddSection(
							"Show",
							LOCTEXT("ShowHeading", "Show"));

						const FText ShowFoldersLabel = LOCTEXT("ShowFoldersOption_NewStyle", "Folders");
						SetEntryOrder(
							ShowSection.AddMenuEntry(
								"ShowFolders",
								ShowFoldersLabel,
								LOCTEXT("ShowFoldersOptionToolTip", "Show folders in the view as well as assets?"),
								FSlateIcon(),
								FUIAction(
									FExecuteAction::CreateSP(AssetView, &SAssetView::ToggleShowFolders),
									FCanExecuteAction::CreateSP(AssetView, &SAssetView::IsToggleShowFoldersAllowed),
									FIsActionChecked::CreateSP(AssetView, &SAssetView::IsShowingFolders)
								),
								EUserInterfaceActionType::ToggleButton
							)
						);

						const FText ShowEmptyFoldersLabel = LOCTEXT("ShowEmptyFoldersOption_NewStyle", "Empty Folders");
						SetEntryOrder(
							ShowSection.AddMenuEntry(
								"ShowEmptyFolders",
								ShowEmptyFoldersLabel,
								LOCTEXT("ShowEmptyFoldersOptionToolTip", "Show empty folders in the view as well as assets?"),
								FSlateIcon(),
								FUIAction(
									FExecuteAction::CreateSP(AssetView, &SAssetView::ToggleShowEmptyFolders),
									FCanExecuteAction::CreateSP(AssetView, &SAssetView::IsToggleShowEmptyFoldersAllowed),
									FIsActionChecked::CreateSP(AssetView, &SAssetView::IsShowingEmptyFolders)
								),
								EUserInterfaceActionType::ToggleButton
							)
						);

						const FText ShowFavoriteLabel = LOCTEXT("ShowFavoriteOptions_NewStyle", "Favorites");
						ShowSection.AddMenuEntry(
							"ShowFavorite",
							ShowFavoriteLabel,
							LOCTEXT("ShowFavoriteOptionToolTip", "Show the favorite folders in the view?"),
							FSlateIcon(),
							FUIAction(
								FExecuteAction::CreateSP(AssetView, &SAssetView::ToggleShowFavorites),
								FCanExecuteAction::CreateSP(AssetView, &SAssetView::IsToggleShowFavoritesAllowed),
								FIsActionChecked::CreateSP(AssetView, &SAssetView::IsShowingFavorites)
							),
							EUserInterfaceActionType::ToggleButton
						);

						SetEntryOrder(
							ShowSection.AddMenuEntry(
								"OrganizeFolders",
								LOCTEXT("OrganizeFoldersOption", "Organize Folders"),
								LOCTEXT("OrganizeFoldersOptionToolTip", "Organize folders in the view?"),
								FSlateIcon(),
								FUIAction(
									FExecuteAction::CreateSP(AssetView, &SAssetView::ToggleOrganizeFolders),
									FCanExecuteAction(),
									FIsActionChecked::CreateSP(AssetView, &SAssetView::IsOrganizingFolders)
								),
								EUserInterfaceActionType::ToggleButton
							)
						);

						if (AssetView->bShowPathViewFilters)
						{
							ShowSection.AddSubMenu(
								"PathViewFilters",
								LOCTEXT("PathViewFilters", "Path View Filters"),
								LOCTEXT("PathViewFilters_ToolTip", "Path View Filters"),
								FNewToolMenuDelegate());
						}
					}

					// Content Section
					{
						FToolMenuSection& ContentSection = InMenu->FindOrAddSection(
							"Content",
							FText::GetEmpty(),
							FToolMenuInsert("Show", EToolMenuInsertType::After));

						ContentSection.AddSeparator("ContentSeparator");

						const FText ShowAllFolderLabel = LOCTEXT("ShowAllFolderOption_NewStyle", "All Folder");
						SetEntryOrder(
							ContentSection.AddMenuEntry(
								"ShowAllFolder",
								ShowAllFolderLabel,
								LOCTEXT("ShowAllFolderOptionToolTip", "Show the all folder in the view?"),
								FSlateIcon(),
								FUIAction(
									FExecuteAction::CreateSP(AssetView, &SAssetView::ToggleShowAllFolder),
									FCanExecuteAction(),
									FIsActionChecked::CreateSP(AssetView, &SAssetView::IsShowingAllFolder)
								),
								EUserInterfaceActionType::ToggleButton
							)
						);
					}

					// Show Access Badges Section
					{
						FToolMenuSection& ShowSection = InMenu->FindOrAddSection(
							"ShowAccessBadges",
							LOCTEXT("ShowAccessBadgesHeading", "Show Access Badges"),
							FToolMenuInsert("Content", EToolMenuInsertType::After));

						if (AssetView->bShowAssetAccessSpecifier)
						{
							auto AddAssetAccessSpecifierIconEntry = [AssetView, &ShowSection](FName InEntryName, EAssetAccessSpecifier InAssetAccessSpecifier, FName InIconStyleName)
								{
									const FText AssetAccessSpecifierText = AssetAccessSpecifierAsText(InAssetAccessSpecifier);
									ShowSection.AddMenuEntry(
										InEntryName,
										AssetAccessSpecifierText,
										FText::Format(LOCTEXT("ShowAssetAccessSpecifierIconOptionToolTip", "Show the {0} access badge on asset thumbnails?"), AssetAccessSpecifierText),
										FSlateIcon(FAppStyle::GetAppStyleSetName(), InIconStyleName),
										FUIAction(
											FExecuteAction::CreateSP(AssetView, &SAssetView::ToggleShowAssetAccessSpecifierIcon, InAssetAccessSpecifier),
											FCanExecuteAction(),
											FIsActionChecked::CreateSP(AssetView, &SAssetView::IsShowingAssetAccessSpecifierIcon, InAssetAccessSpecifier)
										),
										EUserInterfaceActionType::ToggleButton
									);
								};

							AddAssetAccessSpecifierIconEntry("ShowPublicAssetAccessSpecifierIcon", EAssetAccessSpecifier::Public, FAssetViewItem::GetPublicAssetAccessSpecifierIconStyleName(TEXT(".Small")));
							if (UE::Editor::ContentBrowser::Private::IsEpicInternalAssetFeatureEnabled())
							{
								AddAssetAccessSpecifierIconEntry("ShowEpicInternalAssetAccessSpecifierIcon", EAssetAccessSpecifier::EpicInternal, FAssetViewItem::GetEpicInternalAssetAccessSpecifierIconStyleName(TEXT(".Small")));
							}
							AddAssetAccessSpecifierIconEntry("ShowPrivateAssetAccessSpecifierIcon", EAssetAccessSpecifier::Private, FAssetViewItem::GetPrivateAssetAccessSpecifierIconStyleName(TEXT(".Small")));
						}
					}

					// Search Section
					{
						FToolMenuSection& SearchSection = InMenu->FindOrAddSection(
							"Search",
							LOCTEXT("SearchHeading", "Search"),
							FToolMenuInsert("ShowAccessBadges", EToolMenuInsertType::After));

						SearchSection.AddMenuEntry(
							"IncludeClassName",
							LOCTEXT("IncludeClassNameOption", "Search Asset Class Names"),
							LOCTEXT("IncludeClassesNameOptionTooltip", "Include asset type names in search criteria?  (e.g. Blueprint, Texture, Sound)"),
							FSlateIcon(),
							FUIAction(
								FExecuteAction::CreateSP(AssetView, &SAssetView::ToggleIncludeClassNames),
								FCanExecuteAction::CreateSP(AssetView, &SAssetView::IsToggleIncludeClassNamesAllowed),
								FIsActionChecked::CreateSP(AssetView, &SAssetView::IsIncludingClassNames)
							),
							EUserInterfaceActionType::ToggleButton
						);

						SearchSection.AddMenuEntry(
							"IncludeAssetPath",
							LOCTEXT("IncludeAssetPathOption", "Search Asset Path"),
							LOCTEXT("IncludeAssetPathOptionTooltip", "Include entire asset path in search criteria?"),
							FSlateIcon(),
							FUIAction(
								FExecuteAction::CreateSP(AssetView, &SAssetView::ToggleIncludeAssetPaths),
								FCanExecuteAction::CreateSP(AssetView, &SAssetView::IsToggleIncludeAssetPathsAllowed),
								FIsActionChecked::CreateSP(AssetView, &SAssetView::IsIncludingAssetPaths)
							),
							EUserInterfaceActionType::ToggleButton
						);

						SearchSection.AddMenuEntry(
							"IncludeCollectionName",
							LOCTEXT("IncludeCollectionNameOption", "Search Collection Names"),
							LOCTEXT("IncludeCollectionNameOptionTooltip", "Include Collection names in search criteria?"),
							FSlateIcon(),
							FUIAction(
								FExecuteAction::CreateSP(AssetView, &SAssetView::ToggleIncludeCollectionNames),
								FCanExecuteAction::CreateSP(AssetView, &SAssetView::IsToggleIncludeCollectionNamesAllowed),
								FIsActionChecked::CreateSP(AssetView, &SAssetView::IsIncludingCollectionNames)
							),
							EUserInterfaceActionType::ToggleButton
						);
					}

					// Manage Section
					{
						// @note: This section is used elsewhere - @see: SContentBrowser::ExtendViewOptionsMenu
						FToolMenuSection& Section = InMenu->FindOrAddSection("Manage", LOCTEXT("ManageHeading", "Manage"), FToolMenuInsert("Search", EToolMenuInsertType::After));
					}

					// Asset Columns/List Section
					if (AssetView->GetColumnViewVisibility() == EVisibility::Visible || AssetView->GetListViewVisibility() == EVisibility::Visible)
					{
						{
							FToolMenuSection& Section = InMenu->FindOrAddSection("AssetColumns", LOCTEXT("ToggleColumnsHeading", "Columns"), FToolMenuInsert("Search", EToolMenuInsertType::After));

							Section.AddMenuEntry(
								"ResetColumns",
								LOCTEXT("ResetColumns", "Reset Columns"),
								LOCTEXT("ResetColumnsToolTip", "Reset all columns to be visible again."),
								FSlateIcon(),
								FUIAction(FExecuteAction::CreateSP(AssetView, &SAssetView::ResetColumns)),
								EUserInterfaceActionType::Button
							);
						}
					}

					// Asset Columns Section
					if (AssetView->GetColumnViewVisibility() == EVisibility::Visible)
					{
						{
							FToolMenuSection& Section = InMenu->FindOrAddSection("AssetColumns", LOCTEXT("ToggleColumnsHeading", "Columns"), FToolMenuInsert("Search", EToolMenuInsertType::After));

							Section.AddMenuEntry(
								"ExportColumns",
								LOCTEXT("ExportColumns", "Export to CSV"),
								LOCTEXT("ExportColumnsToolTip", "Export column data to CSV."),
								FSlateIcon(),
								FUIAction(FExecuteAction::CreateSP(AssetView, &SAssetView::ExportColumns)),
								EUserInterfaceActionType::Button
							);
						}
					}

					AssetView->PopulateFilterAdditionalParams(FilterParams);
				}

				if (Context->OwningContentBrowser.IsValid())
				{
					OwningContentBrowserName = Context->OwningContentBrowser.Pin()->GetInstanceName();
				}
			}

			ContentBrowserMenuUtils::AddFiltersToMenu(InMenu, OwningContentBrowserName, FilterParams);
		}));
	});

FDelayedAutoRegisterHelper SAssetView::ToolBarMenuExtensionRegistration(
	EDelayedRegisterRunPhase::EndOfEngineInit, UE_MODULE_NAME,
	[]
	{
		static const FName ToolBarName("ContentBrowser.ToolBar");
		if (UToolMenu* ToolBarMenu = UToolMenus::Get()->ExtendMenu(ToolBarName))
		{
			FToolMenuSection& SortSection = ToolBarMenu->FindOrAddSection("Sort");
			SortSection.InsertPosition = FToolMenuInsert("Search", EToolMenuInsertType::After);
			SortSection.ResizeParams.Wrapping.Allow = true;
			SortSection.ResizeParams.Wrapping.Priority = 10;

			SortSection.AddDynamicEntry(
				"Sort",
				FNewToolMenuSectionDelegate::CreateLambda([](FToolMenuSection& InSection)
				{
					if (const UContentBrowserToolbarMenuContext* Context = InSection.FindContext<UContentBrowserToolbarMenuContext>())
					{
						if (Context->AssetView.IsValid())
						{
							const TSharedRef<SAssetView> AssetView = Context->AssetView.Pin().ToSharedRef();

							const TAttribute<FSlateIcon> GetIcon = TAttribute<FSlateIcon>::Create(
								TAttribute<FSlateIcon>::FGetter::CreateSPLambda(
									AssetView,
									[AssetView = &AssetView.Get()]()
									{
										EColumnSortMode::Type ActiveSortMode = EColumnSortMode::Ascending;
										if (const TSharedPtr<FAssetViewSortManager> StrongSortManager = AssetView->GetSortManager().Pin())
										{
											// @note: we don't use Secondary priorities, so this should change if/when we do
											ActiveSortMode = StrongSortManager->GetSortMode(EColumnSortPriority::Primary);
										}

										return ActiveSortMode == EColumnSortMode::Ascending
											? FSlateIcon(FAppStyle::Get().GetStyleSetName(), "Icons.SortDown")
											: FSlateIcon(FAppStyle::Get().GetStyleSetName(), "Icons.SortUp");
									}));

							FToolUIAction SortAction;
							SortAction.IsActionVisibleDelegate = FToolMenuIsActionButtonVisible::CreateSPLambda(
								AssetView,
								[AssetView = &AssetView.Get()](const FToolMenuContext&)
								{
									// Sort button only visible in Tile view mode - others have their own sorting UI representation.
									return AssetView->IsCurrentViewType(EAssetViewType::Tile);
								});

							FToolMenuEntry& SortEntry = InSection.AddEntry(
								FToolMenuEntry::InitComboButton(
									"Sort",
									FToolUIActionChoice(SortAction),
									FNewToolMenuChoice(
										FNewToolMenuDelegate::CreateSP(
											AssetView,
											&SAssetView::PopulateSortingButtonMenu)),
									FText::GetEmpty(), // Empty as button...
									LOCTEXT("SortToolTip", "Sorting options for the current asset view."),
									GetIcon));
						}
					}
				}));
		}
	});

FDelayedAutoRegisterHelper SAssetView::NavigationBarMenuExtensionRegistration(
	EDelayedRegisterRunPhase::EndOfEngineInit, UE_MODULE_NAME,
	[]
	{
		static const FName NavigationBarName("ContentBrowser.NavigationBar");
		if (UToolMenu* NavigationBarMenu = UToolMenus::Get()->ExtendMenu(NavigationBarName))
		{
			FToolMenuSection& AssetViewInfoSection = NavigationBarMenu->FindOrAddSection("AssetViewInfo", { }, FToolMenuInsert("History", EToolMenuInsertType::Last));
			AssetViewInfoSection.Alignment = EToolMenuSectionAlign::Last;

			AssetViewInfoSection.AddDynamicEntry(
				"AssetViewInfo",
				FNewToolMenuSectionDelegate::CreateLambda([](FToolMenuSection& InSection)
				{
					if (const UContentBrowserToolbarMenuContext* Context = InSection.FindContext<UContentBrowserToolbarMenuContext>())
					{
						if (Context->AssetView.IsValid())
						{
							const TSharedRef<SAssetView> AssetView = Context->AssetView.Pin().ToSharedRef();

							FToolMenuEntry& AssetViewInfoEntry = InSection.AddEntry(
								FToolMenuEntry::InitWidget(
									"AssetViewInfo",
									SNew(SBox)
									.Padding(FMargin(4, 0, 4, 0))
									[
										SNew(SHorizontalBox)
										+ SHorizontalBox::Slot()
										.HAlign(HAlign_Left)
										.FillWidth(1.0f)
										[
											SNew(STextBlock)
											.Text(AssetView, &SAssetView::GetAssetCountText)
										]
										+ SHorizontalBox::Slot()
										.HAlign(HAlign_Right)
										.FillWidth(1.0f)
										[
											SNew(STextBlock)
											.Text(AssetView, &SAssetView::GetMajorityAssetTypeText)
											.Visibility(AssetView, &SAssetView::GetMajorityAssetTypeTextVisibility)
											.ToolTipText(AssetView, &SAssetView::GetMajorityAssetTypeToolTipText)
										]
									],
									FText::GetEmpty()));
							AssetViewInfoEntry.WidgetData.StyleParams.VerticalAlignment = VAlign_Center;
							AssetViewInfoEntry.WidgetData.StyleParams.HorizontalAlignment = HAlign_Fill;
							AssetViewInfoEntry.WidgetData.StyleParams.FillSize = 1.0f;
							AssetViewInfoEntry.WidgetData.StyleParams.SizeRule = FSizeParam::SizeRule_Stretch;
						}
					}
				}));
		}
	});

#undef LOCTEXT_NAMESPACE
