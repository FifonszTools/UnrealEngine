// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "SContentSourcesView.h"

#include "ContentBrowserConfig.h"
#include "ContentBrowserStyle.h"
#include "ContentBrowserUtils.h"
#include "ContentSources/ContentSourcesBarMenuContext.h"
#include "ContentSources/Columns/ContentSourcesColumns.h"
#include "DataStorage/Features.h"
#include "Elements/Columns/TypedElementSlateWidgetColumns.h"
#include "Elements/Framework/TypedElementQueryBuilder.h"
#include "Framework/Application/SlateApplication.h"
#include "Framework/MultiBox/MultiBoxBuilder.h"
#include "Framework/MultiBox/SToolBarButtonBlock.h"
#include "Styling/AppStyle.h"
#include "Widgets/Images/SImage.h"
#include "Widgets/Layout/SBorder.h"
#include "Widgets/Text/STextBlock.h"
#include "Types/ISlateMetaData.h"
#include "IContentBrowserSingleton.h"
#include "SLegacyContentSource.h"
#include "Misc/CoreDelegates.h"
#include "Styling/SlateStyle.h"
#include "Styling/SlateStyleRegistry.h"
#include "Styling/ToolBarStyle.h"
#include "ToolMenus.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/SLeafWidget.h"
#include "Widgets/SOverlay.h"
#include "Widgets/Layout/SWidgetSwitcher.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(SContentSourcesView)

#define LOCTEXT_NAMESPACE "SContentSourcesView"

namespace UE::Editor::ContentBrowser
{
	static bool bShowContentSourcesBar = false;
	static FAutoConsoleVariableRef CVarShowContentSourcesBar(
		TEXT("ContentBrowser.UI.ShowContentSourcesBar"),
		bShowContentSourcesBar,
		TEXT("Show the UI to swap between content sources (experimental)"));

	static FSimpleMulticastDelegate OnShowProjectContentSourceChangedEvent;
	static bool bShowProjectContentSource = true;
	static FAutoConsoleVariableRef CVarShowProjectContentSource(
		TEXT("ContentBrowser.UI.ShowProjectContentSource"),
		bShowProjectContentSource,
		TEXT("Show the \"Project\" content source. When off, the first registered content source is shown instead. "
			 "Ignored when no other content source is registered."),
		FConsoleVariableDelegate::CreateLambda([](IConsoleVariable*)
		{
			OnShowProjectContentSourceChangedEvent.Broadcast();
		}));

	// The menu of the source bar, and its child with no labels, each named as its toolbar style
	static const FName SourceBarMenuName(TEXT("ContentBrowser.SourceBar"));
	static const FName UnlabeledSourceBarMenuName(TEXT("ContentBrowser.SourceBar.Unlabeled"));

	// The tag of each content source button, before its name, which finds the button under a right-click
	static const FString ContentSourceButtonTagPrefix(TEXT("ContentBrowser.SourceBar."));

	// The icon of a content source at the icon size of its button style, as the buttons size to their icon
	static FSlateIcon MakeSourceBarIcon(const FSlateIcon& Icon, FName StyleName)
	{
		static FSlateStyleSet* IconStyle = []()
		{
			FSlateStyleSet* NewStyle = new FSlateStyleSet(TEXT("ContentBrowser.SourceBarIcons"));
			FSlateStyleRegistry::RegisterSlateStyle(*NewStyle);
			return NewStyle;
		}();
		const FSlateBrush* Brush = Icon.GetIcon();
		const FVector2f IconSize = UE::ContentBrowser::Private::FContentBrowserStyle::Get().GetWidgetStyle<FToolBarStyle>(StyleName).IconSize;
		if (!Brush || Brush == FStyleDefaults::GetNoBrush() || FVector2f(Brush->GetImageSize()) == IconSize)
		{
			return Icon;
		}
		const FName SizedName(*FString::Printf(TEXT("%s.%s.%g"), *Icon.GetStyleSetName().ToString(), *Icon.GetStyleName().ToString(), IconSize.Y));
		if (!IconStyle->GetOptionalBrush(SizedName, nullptr, nullptr))
		{
			FSlateBrush* SizedBrush = new FSlateBrush(*Brush);
			SizedBrush->ImageSize = IconSize;
			IconStyle->Set(SizedName, SizedBrush);
		}
		return FSlateIcon(IconStyle->GetStyleSetName(), SizedName);
	}

	// Draws the color of each source which has one as a line on the left of its button, found by its tag
	class SSourceBarColorMarks : public SLeafWidget
	{
	public:
		SLATE_BEGIN_ARGS(SSourceBarColorMarks) {}
		SLATE_END_ARGS()

		void Construct(const FArguments&, TFunction<TSharedPtr<SWidget>()> InGetBar, TFunction<TOptional<FLinearColor>(FName)> InGetColor)
		{
			GetBar = MoveTemp(InGetBar);
			GetColor = MoveTemp(InGetColor);
			SetVisibility(EVisibility::HitTestInvisible);
			// The buttons move and the colors change without invalidating this widget
			ForceVolatile(true);
		}

		virtual FVector2D ComputeDesiredSize(float) const override
		{
			return FVector2D::ZeroVector;
		}

		virtual int32 OnPaint(const FPaintArgs& Args, const FGeometry& AllottedGeometry, const FSlateRect& MyCullingRect, FSlateWindowElementList& OutDrawElements,
			int32 LayerId, const FWidgetStyle& InWidgetStyle, bool bParentEnabled) const override
		{
			const TSharedPtr<SWidget> PinnedBar = GetBar ? GetBar() : TSharedPtr<SWidget>();
			if (!PinnedBar || !GetColor)
			{
				return LayerId;
			}
			const FSlateBrush* WhiteBrush = FAppStyle::GetBrush("WhiteBrush");
			constexpr float LineWidth = 2.f;
			constexpr float LineHeight = 20.f;
			// The tag is on the toolbar block and on the content of its button: the innermost one, found last, is the button
			TMap<FName, FGeometry> Buttons;
			TFunction<void(SWidget&)> FindButtons = [&](SWidget& Widget)
			{
				// The clipped buttons are not in the children of the clipping box
				if (!Widget.GetVisibility().IsVisible())
				{
					return;
				}
				for (const TSharedRef<FTagMetaData>& TagMetaData : Widget.GetAllMetaData<FTagMetaData>())
				{
					const FString TagString = TagMetaData->Tag.ToString();
					if (TagString.StartsWith(ContentSourceButtonTagPrefix, ESearchCase::CaseSensitive))
					{
						Buttons.Add(FName(TagString.RightChop(ContentSourceButtonTagPrefix.Len())), Widget.GetPaintSpaceGeometry());
					}
				}
				FChildren* Children = Widget.GetAllChildren();
				for (int32 Index = 0; Children && Index < Children->Num(); ++Index)
				{
					FindButtons(Children->GetChildAt(Index).Get());
				}
			};
			FindButtons(*PinnedBar);
			for (const TPair<FName, FGeometry>& Button : Buttons)
			{
				const TOptional<FLinearColor> Color = GetColor(Button.Key);
				if (!Color.IsSet())
				{
					continue;
				}
				const FGeometry& ButtonGeometry = Button.Value;
				const FVector2f Position = AllottedGeometry.AbsoluteToLocal(ButtonGeometry.GetAbsolutePosition());
				const FVector2f Size = AllottedGeometry.AbsoluteToLocal(ButtonGeometry.GetAbsolutePosition() + ButtonGeometry.GetAbsoluteSize()) - Position;
				const float Height = FMath::Min(LineHeight, Size.Y);
				FSlateDrawElement::MakeBox(OutDrawElements, LayerId,
					AllottedGeometry.ToPaintGeometry(FVector2f(LineWidth, Height), FSlateLayoutTransform(FVector2f(Position.X - LineWidth - 1.f, Position.Y + (Size.Y - Height) * 0.5f))),
					WhiteBrush, ESlateDrawEffect::None, Color->CopyWithNewOpacity(0.8f) * InWidgetStyle.GetColorAndOpacityTint());
			}
			return LayerId;
		}

	private:
		TFunction<TSharedPtr<SWidget>()> GetBar;
		TFunction<TOptional<FLinearColor>(FName)> GetColor;
	};

	FDelayedAutoRegisterHelper SContentSourcesView::SourceBarMenuRegistration(
	EDelayedRegisterRunPhase::EndOfEngineInit, UE_MODULE_NAME,
	[]
	{
		if (!ensureAlways(!UToolMenus::Get()->IsMenuRegistered(SourceBarMenuName)))
		{
			return;
		}
		
		FToolMenuOwnerScoped OwnerScoped(UE_MODULE_NAME);
		// Last, after the sections of the other modules. Registered rather than added to the generated menu, which a refresh would rebuild
		UToolMenus::Get()->RegisterMenu(ContentSourcesBarContextMenuName)->AddDynamicSection(TEXT("SourceBarView"),
			FNewToolMenuDelegate::CreateLambda([](UToolMenu* InMenu)
			{
				const UContentSourcesViewMenuContext* ViewContext = InMenu->FindContext<UContentSourcesViewMenuContext>();
				const TSharedPtr<SContentSourcesView> View = ViewContext ? ViewContext->ContentSourcesWidget.Pin() : nullptr;
				if (!View)
				{
					return;
				}
				const bool bLabelsShown = View->AreSourceBarLabelsShown();
				InMenu->AddSection(TEXT("SourceBarView"), LOCTEXT("SourceBarViewSection", "View"), FToolMenuInsert(NAME_None, EToolMenuInsertType::Last))
					.AddMenuEntry(
						TEXT("ToggleSourceBarLabels"),
						bLabelsShown ? LOCTEXT("HideSourceBarLabels", "Hide Labels") : LOCTEXT("ShowSourceBarLabels", "Show Labels"),
						FText(),
						FSlateIcon(),
						FUIAction(FExecuteAction::CreateLambda([WeakView = View.ToWeakPtr(), bLabelsShown]()
						{
							if (const TSharedPtr<SContentSourcesView> PinnedView = WeakView.Pin())
							{
								PinnedView->SetSourceBarLabelsShown(!bLabelsShown);
							}
						})));
			}));
		// The same entries in both menus. Not a parent and a child: a generated menu takes its style from the root of its hierarchy
		const FNewToolMenuSectionDelegate MakeSourceEntries = FNewToolMenuSectionDelegate::CreateLambda([](FToolMenuSection& InSection)
			{
				if (const UContentSourcesViewMenuContext* Context = InSection.FindContext<UContentSourcesViewMenuContext>())
				{
					if (const TSharedPtr<SContentSourcesView> ContentSourceWidgetPin = Context->ContentSourcesWidget.Pin())
					{
						// A button with no label shows only its icon, with its name in its tooltip
						const bool bShowLabels = ContentSourceWidgetPin->AreSourceBarLabelsShown();
						const FText ProjectName = LOCTEXT("LegacyContentSourceName", "Project");
						// Legacy Content Source entry
						InSection.AddEntry(
							FToolMenuEntry::InitToolBarButton(
								FName("LegacyContentSource"),
								FUIAction(
									FExecuteAction::CreateLambda([Context]()
									{
										if (TSharedPtr<SContentSourcesView> ContextContentSourceWidget = Context->ContentSourcesWidget.Pin())
										{
											ContextContentSourceWidget->ActivateLegacyContentSource();
										}
									}),
									FCanExecuteAction(),
									FIsActionChecked::CreateLambda([Context]()
									{
										if (TSharedPtr<SContentSourcesView> ContextContentSourceWidget = Context->ContentSourcesWidget.Pin())
										{
											return ContextContentSourceWidget->IsLegacyContentSourceActive();
										}
										return false;
									}),
									FIsActionButtonVisible::CreateLambda([Context]()
									{
										if (TSharedPtr<SContentSourcesView> ContextContentSourceWidget = Context->ContentSourcesWidget.Pin())
										{
											return ContextContentSourceWidget->HasLegacyContentSource();
										}
										return false;
									})),
									bShowLabels ? ProjectName : FText::GetEmpty(),
									ProjectName,
									FSlateIcon(UE::ContentBrowser::Private::FContentBrowserStyle::Get().GetStyleSetName(),
										"ContentBrowser.Sources.ProjectIcon"),
								EUserInterfaceActionType::ToggleButton
							));

						// Regular Content Sources
						TOptional<FName> PreviousGroup;
						auto MakeSourceEntry = [Context, &InSection, bShowLabels, &PreviousGroup](const TSharedRef<IContentSource>& ContentSource)
						{
							const FName Group = ContentSource->GetSourceBarGroup();
							if (PreviousGroup.IsSet() && PreviousGroup.GetValue() != Group)
							{
								InSection.AddSeparator(NAME_None);
							}
							PreviousGroup = Group;
							const FName BarStyleName = bShowLabels ? SourceBarMenuName : UnlabeledSourceBarMenuName;
							const FName StyleName = ContentSource->HasCompactSourceBarButton()
								? ISlateStyle::Join(BarStyleName, ".Compact") : BarStyleName;
							// Weak, because the garbage collection frees the generated menu only some time after the Content
							// Browser closes, and the content source keeps its TEDS observers until it is released
							const FUIAction Action(
									FExecuteAction::CreateLambda([WeakContentSource = ContentSource.ToWeakPtr(), Context]()
									{
										const TSharedPtr<IContentSource> PinnedContentSource = WeakContentSource.Pin();
										const TSharedPtr<SContentSourcesView> ContextContentSourceWidget = Context->ContentSourcesWidget.Pin();
										if (ContextContentSourceWidget && PinnedContentSource)
										{
											ContextContentSourceWidget->ActivateContentSource(PinnedContentSource.ToSharedRef());
										}
									}),
									FCanExecuteAction(),
									FIsActionChecked::CreateLambda([WeakContentSource = ContentSource.ToWeakPtr(), Context]()
									{
										const TSharedPtr<IContentSource> PinnedContentSource = WeakContentSource.Pin();
										const TSharedPtr<SContentSourcesView> ContextContentSourceWidget = Context->ContentSourcesWidget.Pin();
										if (ContextContentSourceWidget && PinnedContentSource)
										{
											return ContextContentSourceWidget->IsContentSourceActive(PinnedContentSource.ToSharedRef());
										}
										return false;
									}));
							const FName SourceName = ContentSource->GetName();
							const FText DisplayName = ContentSource->GetDisplayName();
							const FSlateIcon MenuIcon = ContentSource->GetIcon();
							const FName Tag(ContentSourceButtonTagPrefix + SourceName.ToString());
							// Bound, as a content source can change its name, such as a palette with unsaved changes
							const TAttribute<FText> LiveName = TAttribute<FText>::CreateLambda([WeakContentSource = ContentSource.ToWeakPtr(), DisplayName]()
							{
								const TSharedPtr<IContentSource> PinnedContentSource = WeakContentSource.Pin();
								return PinnedContentSource ? PinnedContentSource->GetDisplayName() : DisplayName;
							});
							FToolMenuEntry Entry = FToolMenuEntry::InitToolBarButton(SourceName, Action,
								bShowLabels ? LiveName : TAttribute<FText>(FText::GetEmpty()), LiveName, MakeSourceBarIcon(MenuIcon, StyleName),
								EUserInterfaceActionType::ToggleButton, Tag);
							// Built by hand for its entry in the overflow menu, which has the right-click menu of the bar. The
							// overflow menu is another window, out of reach of OnSourceBarMouseButtonUp
							Entry.ToolBarData.ConstructLegacy = FNewToolBarDelegateLegacy::CreateLambda(
								[Action, SourceName, LiveName, MenuIcon, Tag, Label = Entry.Label, Icon = Entry.Icon, Context,
									StyleOverride = StyleName != BarStyleName ? StyleName : NAME_None](FToolBarBuilder& ToolBarBuilder, UToolMenu*)
								{
									ToolBarBuilder.BeginStyleOverride(StyleOverride);
									const TSharedPtr<FToolBarButtonBlock> Block = ToolBarBuilder.AddToolBarButton(Action, SourceName, Label,
										LiveName, Icon, EUserInterfaceActionType::ToggleButton, Tag);
									ToolBarBuilder.EndStyleOverride();
									Block->SetCustomMenuDelegate(FNewMenuDelegate::CreateLambda(
										[Action, SourceName, LiveName, MenuIcon, Tag, Context](FMenuBuilder& MenuBuilder)
										{
											const TSharedRef<SWidget> Content = SNew(SBorder)
												.BorderImage(FStyleDefaults::GetNoBrush())
												.Padding(0.0f)
												.OnMouseButtonUp_Lambda([SourceName, Context](const FGeometry&, const FPointerEvent& MouseEvent)
												{
													const TSharedPtr<SContentSourcesView> View = Context->ContentSourcesWidget.Pin();
													if (MouseEvent.GetEffectingButton() != EKeys::RightMouseButton || !View || !MouseEvent.GetEventPath())
													{
														return FReply::Unhandled();
													}
													View->OpenSourceBarContextMenu(SourceName, *MouseEvent.GetEventPath(), MouseEvent.GetScreenSpacePosition());
													return FReply::Handled();
												})
												[
													SNew(SHorizontalBox)
													+ SHorizontalBox::Slot()
													.AutoWidth()
													.VAlign(VAlign_Center)
													.Padding(2.0f, 0.0f, 6.0f, 0.0f)
													[
														SNew(SImage)
														.DesiredSizeOverride(FVector2D(16.0f, 16.0f))
														.ColorAndOpacity(FSlateColor::UseForeground())
														.Image(MenuIcon.GetIcon())
													]
													+ SHorizontalBox::Slot()
													.FillWidth(1.0f)
													.VAlign(VAlign_Center)
													.Padding(2.0f, 0.0f, 6.0f, 0.0f)
													[
														SNew(STextBlock)
														.TextStyle(FAppStyle::Get(), "Menu.Label")
														.Text(LiveName)
													]
												];
											MenuBuilder.AddMenuEntry(Action, Content, NAME_None, LiveName,
												EUserInterfaceActionType::ToggleButton, Tag);
										}));
								});
							InSection.AddEntry(Entry);
						};

						ContentSourceWidgetPin->ForEachContentSource(MakeSourceEntry);
					}
				}
			});
		for (const FName MenuName : { SourceBarMenuName, UnlabeledSourceBarMenuName })
		{
			UToolMenu* ToolBar = UToolMenus::Get()->RegisterMenu(MenuName, NAME_None, EMultiBoxType::VerticalToolBar);
			ToolBar->SetStyleSet(&UE::ContentBrowser::Private::FContentBrowserStyle::Get());
			ToolBar->StyleName = MenuName; // Style name is the same as the menu entry name
			ToolBar->AddSection("Sources").AddDynamicEntry(NAME_None, MakeSourceEntries);
		}
	});
	
	void SContentSourcesView::Construct(const FArguments& InArgs)
	{
		LegacyContentSource = InArgs._LegacyContentSource;
		ContentBrowserName = InArgs._ContentBrowserName;
		if (const FContentBrowserInstanceConfig* Config = ContentBrowserName.IsNone() ? nullptr : ContentBrowserUtils::GetConstInstanceConfig(ContentBrowserName))
		{
			bShowSourceBarLabels = Config->bShowSourceBarLabels;
		}
		OnLegacyContentSourceEnabledEvent = InArgs._OnLegacyContentSourceEnabled;
		OnLegacyContentSourceDisabledEvent = InArgs._OnLegacyContentSourceDisabled;
		
		// The widths of the bar with and without labels: a button of the style of the bar and its padding
		constexpr float ContentSourceBarWidth = 64.0f;
		constexpr float UnlabeledContentSourceBarWidth = 44.0f;

		UpdateContentSourcesList();
		IContentBrowserSingleton::Get().OnContentSourceFactoriesChanged().AddSP(this, &SContentSourcesView::OnContentSourcesChanged);
		OnShowProjectContentSourceChangedEvent.AddSP(this, &SContentSourcesView::OnContentSourcesChanged);
		FCoreDelegates::OnEnginePreExit.AddSP(this, &SContentSourcesView::OnEnginePreExit);

		TSharedRef<SWidget> LegacyContentSourceWidget = LegacyContentSource ? LegacyContentSource.ToSharedRef() : SNullWidget::NullWidget;
		
		ChildSlot
		[
			SNew(SHorizontalBox)
			+ SHorizontalBox::Slot()
			.Padding(0.0f)
			.AutoWidth()
			[
				SNew(SBorder)
				.Visibility_Lambda([]()
				{
					return bShowContentSourcesBar ? EVisibility::Visible : EVisibility::Collapsed;
				})
				.BorderImage(FAppStyle::Get().GetBrush("Brushes.Recessed"))
				.OnMouseButtonUp(this, &SContentSourcesView::OnSourceBarMouseButtonUp)
				[
					SNew(SOverlay)
					+ SOverlay::Slot()
					[
						SAssignNew(SourcesBarContainer, SBox)
						.WidthOverride_Lambda([this, ContentSourceBarWidth, UnlabeledContentSourceBarWidth]()
						{
							return bShowSourceBarLabels ? ContentSourceBarWidth : UnlabeledContentSourceBarWidth;
						})
						[
							CreateSourceBar()
						]
					]
					+ SOverlay::Slot()
					[
						SNew(SSourceBarColorMarks,
							[WeakThis = SharedThis(this).ToWeakPtr()]() -> TSharedPtr<SWidget>
							{
								const TSharedPtr<SContentSourcesView> PinnedThis = WeakThis.Pin();
								return PinnedThis ? TSharedPtr<SWidget>(PinnedThis->SourcesBarContainer) : TSharedPtr<SWidget>();
							},
							[WeakThis = SharedThis(this).ToWeakPtr()](FName SourceName)
							{
								TOptional<FLinearColor> Color;
								if (const TSharedPtr<SContentSourcesView> PinnedThis = WeakThis.Pin())
								{
									PinnedThis->ForEachContentSource([SourceName, &Color](const TSharedRef<IContentSource>& ContentSource)
									{
										if (ContentSource->GetName() == SourceName)
										{
											Color = ContentSource->GetSourceBarColor();
										}
									});
								}
								return Color;
							})
					]
				]
			]
			+ SHorizontalBox::Slot()
			[
				SAssignNew(LegacyWidgetSwitcher, SWidgetSwitcher)
				+SWidgetSwitcher::Slot()
				[
					LegacyContentSourceWidget
				]
				+SWidgetSwitcher::Slot()
				[
					SAssignNew(ContentSourceWidget, SContentSource)
					.ContentBrowserName(InArgs._ContentBrowserName)
				]
			]
		];
		
		ChooseActiveContentSource();
	}

	void SContentSourcesView::ForEachContentSource(const TFunctionRef<void(const TSharedRef<IContentSource>&)>& InFunctor)
	{
		for (const TSharedRef<IContentSource>& ContentSource : ContentSources)
		{
			InFunctor(ContentSource);
		}
	}

	void SContentSourcesView::ActivateContentSource(const TSharedRef<IContentSource>& InContentSource)
	{
		// If this content source is already active, do nothing
		if (ActiveContentSource == InContentSource)
		{
			return;
		}
		
		ActiveContentSource = InContentSource;

		// If the legacy content source was previously active, disable it and notify
		if (bIsLegacyContentSourceActive)
		{
			bIsLegacyContentSourceActive = false;
			OnLegacyContentSourceDisabledEvent.ExecuteIfBound();
		}
		
		LegacyWidgetSwitcher->SetActiveWidgetIndex(1);
		ContentSourceWidget->SetContentSource(ActiveContentSource);
	}

	bool SContentSourcesView::IsContentSourceActive(const TSharedRef<IContentSource>& InContentSource) const
	{
		return ActiveContentSource == InContentSource;
	}

	FName SContentSourcesView::GetActiveContentSourceName() const
	{
		return (!bIsLegacyContentSourceActive && ActiveContentSource) ? ActiveContentSource->GetName() : NAME_None;
	}

	bool SContentSourcesView::ActivateContentSource(FName ContentSourceName)
	{
		const TSharedRef<IContentSource>* Found = ContentSources.FindByPredicate(
			[ContentSourceName](const TSharedRef<IContentSource>& Source) { return Source->GetName() == ContentSourceName; });
		if (!Found)
		{
			return false;
		}
		// A copy, as activating can change ContentSources
		const TSharedRef<IContentSource> ContentSource = *Found;
		ActivateContentSource(ContentSource);
		return true;
	}

	bool SContentSourcesView::SyncToRows(FName ContentSourceName, TConstArrayView<UE::Editor::DataStorage::RowHandle> Rows)
	{
		using namespace UE::Editor::DataStorage;
		using namespace UE::Editor::DataStorage::Queries;

		const TSharedRef<IContentSource>* Found = ContentSources.FindByPredicate(
			[ContentSourceName](const TSharedRef<IContentSource>& Source) { return Source->GetName() == ContentSourceName; });
		ICoreProvider* Storage = GetMutableDataStorageFeature<ICoreProvider>(StorageFeatureName);
		if (!Found || !Storage)
		{
			return false;
		}
		// A copy, as activating can change ContentSources
		const TSharedRef<IContentSource> ContentSource = *Found;
		ActivateContentSource(ContentSource);

		// The view of a content source is a TEDS widget, which handles the request on its widget row
		TArray<RowHandle> ViewRows;
		const QueryHandle Query = Storage->RegisterQuery(Select().ReadOnly<FContentSourceColumn, FTypedElementSlateWidgetReferenceColumn>().Compile());
		Storage->RunQuery(Query, CreateDirectQueryCallbackBinding(
			[&ViewRows, Source = &ContentSource.Get()](const IDirectQueryContext& Context,
				const FContentSourceColumn* SourceColumns, const FTypedElementSlateWidgetReferenceColumn* WidgetColumns)
			{
				const TConstArrayView<RowHandle> Handles = Context.GetRowHandles();
				for (int32 Index = 0; Index < Handles.Num(); ++Index)
				{
					if (SourceColumns[Index].ContentSource.Pin().Get() == Source && WidgetColumns[Index].Widget.IsValid())
					{
						ViewRows.Add(Handles[Index]);
					}
				}
			}));
		Storage->UnregisterQuery(Query);
		for (const RowHandle ViewRow : ViewRows)
		{
			Storage->AddColumn(ViewRow, FContentSourceSyncRequestColumn{ .Rows = TArray<RowHandle>(Rows) });
		}
		return !ViewRows.IsEmpty();
	}

	bool SContentSourcesView::HasLegacyContentSource() const
	{
		if (!LegacyContentSource.IsValid())
		{
			return false;
		}

		// Keep the Project content source when no other one is registered, so the Content Browser is never empty
		return bShowProjectContentSource || ContentSources.IsEmpty();
	}

	bool SContentSourcesView::IsLegacyContentSourceActive() const
	{
		return HasLegacyContentSource() && bIsLegacyContentSourceActive;
	}

	void SContentSourcesView::ActivateLegacyContentSource()
	{
		// If the legacy content source doesn't exist, or it is already active - do nothing
		if (HasLegacyContentSource() && !IsLegacyContentSourceActive())
		{
			bIsLegacyContentSourceActive = true;
			OnLegacyContentSourceEnabledEvent.ExecuteIfBound();
			
			LegacyWidgetSwitcher->SetActiveWidgetIndex(0);
			ActiveContentSource = nullptr;

			// Set the currently active content source widget as nullptr to empty the widget contents 
			ContentSourceWidget->SetContentSource(ActiveContentSource);
		}
	}

	void SContentSourcesView::ChooseActiveContentSource()
	{
		ActiveContentSource = nullptr;

		// If the legacy content source is available, it gets priority
		if (HasLegacyContentSource())
		{
			ActivateLegacyContentSource();
		}
		else if (ContentSources.Num())
		{
			ActivateContentSource(ContentSources[0]);
		}
		// If there is no legacy content source and no known content sources - just set our contents to SNullWidget for now
		else
		{
			ChildSlot
			[
				SNullWidget::NullWidget
			];
		}
	}

	bool SContentSourcesView::AreSourceBarLabelsShown() const
	{
		return bShowSourceBarLabels;
	}

	void SContentSourcesView::SetSourceBarLabelsShown(bool bInShown)
	{
		if (bShowSourceBarLabels == bInShown)
		{
			return;
		}
		bShowSourceBarLabels = bInShown;
		UContentBrowserConfig* Config = UContentBrowserConfig::Get();
		if (!ContentBrowserName.IsNone() && Config)
		{
			Config->Instances.FindOrAdd(ContentBrowserName).bShowSourceBarLabels = bInShown;
			Config->SaveEditorConfig();
		}
		SourcesBarContainer->SetContent(CreateSourceBar());
	}

	FReply SContentSourcesView::OnSourceBarMouseButtonUp(const FGeometry& MyGeometry, const FPointerEvent& MouseEvent)
	{
		const FWidgetPath* EventPath = MouseEvent.GetEventPath();
		if (MouseEvent.GetEffectingButton() != EKeys::RightMouseButton || !EventPath)
		{
			return FReply::Unhandled();
		}
		// The source of the button under the cursor, by the tag of its button
		FName ContentSourceName;
		for (int32 Index = EventPath->Widgets.Num() - 1; Index >= 0 && ContentSourceName.IsNone(); --Index)
		{
			for (const TSharedRef<FTagMetaData>& TagMetaData : EventPath->Widgets[Index].Widget->GetAllMetaData<FTagMetaData>())
			{
				const FString TagString = TagMetaData->Tag.ToString();
				if (TagString.StartsWith(ContentSourceButtonTagPrefix, ESearchCase::CaseSensitive))
				{
					ContentSourceName = FName(TagString.RightChop(ContentSourceButtonTagPrefix.Len()));
					break;
				}
			}
		}
		OpenSourceBarContextMenu(ContentSourceName, *EventPath, MouseEvent.GetScreenSpacePosition());
		return FReply::Handled();
	}

	void SContentSourcesView::OpenSourceBarContextMenu(FName ContentSourceName, const FWidgetPath& WidgetPath, const FVector2f& ScreenPosition)
	{
		if (UToolMenu* Menu = MakeSourceBarContextMenu(ContentSourceName))
		{
			FSlateApplication::Get().PushMenu(AsShared(), WidgetPath, UToolMenus::Get()->GenerateWidget(Menu),
				ScreenPosition, FPopupTransitionEffect::ContextMenu);
		}
	}

	UToolMenu* SContentSourcesView::MakeSourceBarContextMenu(FName ContentSourceName)
	{
		UContentSourcesBarMenuContext* Context = NewObject<UContentSourcesBarMenuContext>();
		Context->ContentSourceName = ContentSourceName;
		if (const TSharedRef<IContentSource>* ContentSource = ContentSources.FindByPredicate(
			[ContentSourceName](const TSharedRef<IContentSource>& Source) { return Source->GetName() == ContentSourceName; }))
		{
			Context->ContentSource = *ContentSource;
		}
		FToolMenuContext MenuContext(Context);
		UContentSourcesViewMenuContext* ViewContext = NewObject<UContentSourcesViewMenuContext>();
		ViewContext->ContentSourcesWidget = SharedThis(this);
		MenuContext.AddObject(ViewContext);
		return UToolMenus::Get()->GenerateMenu(ContentSourcesBarContextMenuName, MenuContext);
	}

	TSharedRef<SWidget> SContentSourcesView::CreateSourceBar()
	{
		FToolMenuContext MenuContext;
		UContentSourcesViewMenuContext* CommonContextObject = NewObject<UContentSourcesViewMenuContext>();
		CommonContextObject->ContentSourcesWidget = SharedThis(this);
		MenuContext.AddObject(CommonContextObject);
		// The smaller buttons of a bar with no labels. A registered menu of its own, as UToolMenus rebuilds a menu widget from the
		// registered menu, which would lose a style set on the generated one
		return UToolMenus::Get()->GenerateWidget(bShowSourceBarLabels ? SourceBarMenuName : UnlabeledSourceBarMenuName, MenuContext);
	}

	void SContentSourcesView::OnContentSourcesChanged()
	{
		UpdateContentSourcesList();
		SourcesBarContainer->SetContent(CreateSourceBar());

		// If the Project content source is active but now hidden, choose a new one
		if (bIsLegacyContentSourceActive && !HasLegacyContentSource())
		{
			ChooseActiveContentSource();
		}
		// If the active content source does not exist in the list of known content sources anymore, choose a new one
		else if (ActiveContentSource && !ContentSources.Contains(ActiveContentSource.ToSharedRef()))
		{
			// A factory registered again under the same name made a new content source, so keep that one active
			const FName ActiveContentSourceName = ActiveContentSource->GetName();
			if (const TSharedRef<IContentSource>* NewContentSource = ContentSources.FindByPredicate(
				[&ActiveContentSourceName](const TSharedRef<IContentSource>& ContentSource) { return ContentSource->GetName() == ActiveContentSourceName; }))
			{
				ActivateContentSource(*NewContentSource);
			}
			else
			{
				ChooseActiveContentSource();
			}
		}
	}

	void SContentSourcesView::UpdateContentSourcesList()
	{
		// Keep the content source of each factory that is still registered, so the active content source stays in the list
		TArray<TSharedRef<IContentSource>> PreviousContentSources = MoveTemp(ContentSources);
		TMap<FName, FDelegateHandle> PreviousFactoryHandles = MoveTemp(ContentSourceFactoryHandles);
		ContentSources.Reset();
		ContentSourceFactoryHandles.Reset();
		IContentBrowserSingleton::Get().ForEachContentSourceFactory([this, &PreviousContentSources, &PreviousFactoryHandles]
			(const FName& Name, const IContentBrowserSingleton::FContentSourceFactory& Factory)
		{
			ContentSourceFactoryHandles.Add(Name, Factory.GetHandle());

			// A factory registered again under the same name has a new handle, so it makes a new content source
			const bool bIsSameFactory = PreviousFactoryHandles.FindRef(Name) == Factory.GetHandle();
			if (const TSharedRef<IContentSource>* PreviousContentSource = bIsSameFactory
				? PreviousContentSources.FindByPredicate([&Name](const TSharedRef<IContentSource>& ContentSource) { return ContentSource->GetName() == Name; })
				: nullptr)
			{
				ContentSources.Add(*PreviousContentSource);
			}
			else
			{
				ContentSources.Add(Factory.Execute());
			}
		});
	}

	void SContentSourcesView::OnEnginePreExit()
	{
		IContentBrowserSingleton::Get().OnContentSourceFactoriesChanged().RemoveAll(this);
		OnShowProjectContentSourceChangedEvent.RemoveAll(this);

		// Release every content source before the modules that own them shut down
		ContentSources.Reset();
		ContentSourceFactoryHandles.Reset();
		ActiveContentSource.Reset();
		ContentSourceWidget->SetContentSource(nullptr);
		SourcesBarContainer->SetContent(SNullWidget::NullWidget);
	}
}

#undef LOCTEXT_NAMESPACE
