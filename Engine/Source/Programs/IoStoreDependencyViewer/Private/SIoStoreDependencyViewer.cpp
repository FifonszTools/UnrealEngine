// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "SIoStoreDependencyViewer.h"
#include "CoreMinimal.h"
#include "IoStoreDependencyViewer.h"
#include "IoStoreConfigHelpers.h"
#include "IoStoreLoader.h"
#include "SDependencyGraphPanel.h"
#include "SCloudDownloadDialog.h"
#include "Containers/Ticker.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/Input/SCheckBox.h"
#include "Widgets/Input/SSearchBox.h"
#include "Widgets/Input/SComboBox.h"
#include "Widgets/Input/SSpinBox.h"
#include "Widgets/Layout/SBorder.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/Layout/SSplitter.h"
#include "Widgets/Layout/SScrollBox.h"
#include "Widgets/Layout/SWrapBox.h"
#include "Widgets/SWindow.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/Text/STextBlock.h"
#include "Widgets/Text/SMultiLineEditableText.h"
#include "Widgets/Views/SListView.h"
#include "Widgets/Views/STableRow.h"
#include "DesktopPlatformModule.h"
#include "ContainerGraph.h"
#include "IDesktopPlatform.h"
#include "Misc/MessageDialog.h"
#include "Misc/CommandLine.h"
#include "Framework/Application/SlateApplication.h"
#include "Framework/MultiBox/MultiBoxBuilder.h"
#include "SLogWindow.h"
#include "SSearchSummaryPanel.h"
#include "Styling/AppStyle.h"
#include "HAL/PlatformApplicationMisc.h"
#include "Misc/Paths.h"
#include "HAL/PlatformFileManager.h"
#include "GenericPlatform/GenericPlatformFile.h"
#include "Tasks/Task.h"
#include "Dom/JsonObject.h"
#include "Serialization/JsonSerializer.h"
#include "Misc/FileHelper.h"
#include "IImageWrapper.h"
#include "IImageWrapperModule.h"
#include "Modules/ModuleManager.h"
#if PLATFORM_WINDOWS
#include "Windows/AllowWindowsPlatformTypes.h"
#include "Windows/WindowsHWrapper.h"
#include "Windows/HideWindowsPlatformTypes.h"
#endif

#define LOCTEXT_NAMESPACE "IoStoreDependencyViewer"

// ============================================================================
// FContainerLoadingProgress — Slate-only progress dialog
// Observes the loader via the widget's active timer polling Loader->PollProgress()
// ============================================================================

enum class EContainerLoadSeverity : uint8
{
	Warning,
	Error
};

struct FContainerLoadError
{
	FString ContainerName;
	FString ErrorMessage;
	EContainerLoadSeverity Severity;

	FContainerLoadError(const FString& InName, const FString& InMessage, EContainerLoadSeverity InSeverity)
		: ContainerName(InName), ErrorMessage(InMessage), Severity(InSeverity)
	{}
};

class FContainerLoadingProgress
{
public:
	FContainerLoadingProgress(int32 TotalContainers)
		: TotalTocs(TotalContainers)
		, bLoadingFinished(false)
		, bUserRequestedClose(false)
	{
		ProgressWindow = SNew(SWindow)
			.Title(FText::FromString(TEXT("Loading Containers")))
			.ClientSize(FVector2f(600.f, 400.f))
			.SupportsMaximize(false)
			.SupportsMinimize(false)
			.IsTopmostWindow(true);

		ProgressWindow->SetOnWindowClosed(FOnWindowClosed::CreateLambda([this](const TSharedRef<SWindow>&)
		{
			bUserRequestedClose = true;
		}));

		ProgressWindow->SetContent(
			SNew(SVerticalBox)
			+ SVerticalBox::Slot()
			.AutoHeight()
			.Padding(20.0f, 20.0f, 20.0f, 10.0f)
			.VAlign(VAlign_Top)
			.HAlign(HAlign_Center)
			[
				SAssignNew(ProgressText, STextBlock)
				.Text(FText::FromString(FString::Printf(TEXT("Loading 0/%d containers (0 active)..."), TotalContainers)))
			]
			+ SVerticalBox::Slot()
			.FillHeight(1.0f)
			.Padding(20.0f, 0.0f, 20.0f, 10.0f)
			[
				SNew(SBorder)
				.BorderImage(FAppStyle::GetBrush("ToolPanel.GroupBorder"))
				.Padding(5.0f)
				[
					SNew(SScrollBox)
					+ SScrollBox::Slot()
					[
						SAssignNew(ErrorText, STextBlock)
						.AutoWrapText(true)
						.Text(FText::FromString(TEXT("")))
					]
				]
			]
			+ SVerticalBox::Slot()
			.AutoHeight()
			.Padding(20.0f, 0.0f, 20.0f, 20.0f)
			.HAlign(HAlign_Center)
			[
				SAssignNew(OkButton, SButton)
				.Text(LOCTEXT("OkButton", "OK"))
				.IsEnabled(false)
				.OnClicked_Lambda([this]()
				{
					bUserRequestedClose = true;
					if (ProgressWindow.IsValid())
					{
						ProgressWindow->RequestDestroyWindow();
					}
					return FReply::Handled();
				})
			]
		);

		FSlateApplication::Get().AddWindow(ProgressWindow.ToSharedRef(), true);
		ProgressWindow->BringToFront();
	}

	void SetProgressText(const FString& Text)
	{
		if (ProgressText.IsValid())
		{
			ProgressText->SetText(FText::FromString(Text));
		}
	}

	void AddError(const FString& ContainerName, const FString& ErrorMessage)
	{
		LoadErrors.Add(FContainerLoadError(ContainerName, ErrorMessage, EContainerLoadSeverity::Error));
	}

	void AddWarning(const FString& ContainerName, const FString& WarningMessage)
	{
		LoadErrors.Add(FContainerLoadError(ContainerName, WarningMessage, EContainerLoadSeverity::Warning));
	}

	void AddStatusMessage(const FString& Message)
	{
		StatusLog.Add(Message);
	}

	void SetFinished()
	{
		bLoadingFinished = true;
		UpdateErrorStatusDisplay();
		if (OkButton.IsValid())
		{
			OkButton->SetEnabled(true);
		}
	}

	void Refresh()
	{
		UpdateErrorStatusDisplay();
	}

	bool IsUserRequestedClose() const { return bUserRequestedClose; }
	TSharedPtr<SWindow> GetWindow() const { return ProgressWindow; }
	int32 GetErrorCount() const { return LoadErrors.Num(); }

private:
	void UpdateErrorStatusDisplay()
	{
		if (!ErrorText.IsValid())
		{
			return;
		}

		FString LogDisplay;

		TArray<const FContainerLoadError*> Errors;
		TArray<const FContainerLoadError*> Warnings;
		for (const FContainerLoadError& LoadError : LoadErrors)
		{
			if (LoadError.Severity == EContainerLoadSeverity::Error)
			{
				Errors.Add(&LoadError);
			}
			else
			{
				Warnings.Add(&LoadError);
			}
		}

		if (Errors.Num() > 0)
		{
			LogDisplay += TEXT("=== ERRORS ===\n\n");
			for (const FContainerLoadError* Error : Errors)
			{
				LogDisplay += FString::Printf(TEXT("[%s]: %s\n\n"), *Error->ContainerName, *Error->ErrorMessage);
			}
		}

		if (Warnings.Num() > 0)
		{
			if (Errors.Num() > 0)
			{
				LogDisplay += TEXT("\n");
			}
			LogDisplay += TEXT("=== WARNINGS ===\n\n");
			for (const FContainerLoadError* Warning : Warnings)
			{
				LogDisplay += FString::Printf(TEXT("[%s]: %s\n\n"), *Warning->ContainerName, *Warning->ErrorMessage);
			}
		}

		if (StatusLog.Num() > 0)
		{
			if (Errors.Num() > 0 || Warnings.Num() > 0)
			{
				LogDisplay += TEXT("\n");
			}
			LogDisplay += TEXT("=== STATUS ===\n\n");
			for (const FString& StatusMsg : StatusLog)
			{
				LogDisplay += StatusMsg + TEXT("\n");
			}
		}

		if (LoadErrors.Num() == 0 && StatusLog.Num() == 0)
		{
			LogDisplay = TEXT("Loading...");
		}

		ErrorText->SetText(FText::FromString(LogDisplay));
	}

	TSharedPtr<SWindow> ProgressWindow;
	TSharedPtr<STextBlock> ProgressText;
	TSharedPtr<STextBlock> ErrorText;
	TSharedPtr<SButton> OkButton;

	TArray<FContainerLoadError> LoadErrors;
	TArray<FString> StatusLog;

	int32 TotalTocs;
	bool bLoadingFinished;
	bool bUserRequestedClose;
};

// ============================================================================
// SIoStoreDependencyViewer::Construct
// ============================================================================

void SIoStoreDependencyViewer::Construct(const FArguments& InArgs)
{
	FString InitialPath = InArgs._InitialPath;

	// Create the loader — widget's thin consumer
	Loader = MakeShared<FIoStoreLoader>();

	// Initialize graph view mode options
	GraphViewModeOptions.Add(MakeShared<FString>(TEXT("Selected Asset Dependencies")));
	GraphViewModeOptions.Add(MakeShared<FString>(TEXT("All Assets")));
	GraphViewModeOptions.Add(MakeShared<FString>(TEXT("Container Dependencies")));

	ContainerVariantOptions.Add(MakeShared<FString>(TEXT(".utoc")));
	ContainerVariantOptions.Add(MakeShared<FString>(TEXT(".uondemandtoc")));

	// Order matters: the combo highlights Options[0] on open, so it must match the panel default.
	ContainerLayoutOptions.Add(MakeShared<FString>(TEXT("Clustered")));
	ContainerLayoutOptions.Add(MakeShared<FString>(TEXT("Layered")));

	// Build file menu bar
	FMenuBarBuilder MenuBarBuilder(nullptr);
	MenuBarBuilder.AddPullDownMenu(
		LOCTEXT("FileMenu", "File"),
		LOCTEXT("FileMenuTooltip", "File operations"),
		FNewMenuDelegate::CreateSP(this, &SIoStoreDependencyViewer::MakeFileMenu));
	TSharedRef<SWidget> MenuBarWidget = MenuBarBuilder.MakeWidget();

	ChildSlot
	[
		SNew(SVerticalBox)

		// File menu bar
		+ SVerticalBox::Slot()
		.AutoHeight()
		[
			MenuBarWidget
		]

		// Toolbar (Load/Refresh/Clear/Cloud actions live in the File menu now;
		// only navigation + status remain on the toolbar).
		+ SVerticalBox::Slot()
		.AutoHeight()
		.Padding(2.0f)
		[
			SNew(SHorizontalBox)
			+ SHorizontalBox::Slot()
			.AutoWidth()
			.Padding(2.0f)
			[
				SNew(SButton)
				.Text(LOCTEXT("NavigateBack", "<"))
				.ToolTipText(LOCTEXT("NavigateBackTooltip", "Go to previous asset"))
				.OnClicked(this, &SIoStoreDependencyViewer::OnNavigateBackClicked)
				.IsEnabled(this, &SIoStoreDependencyViewer::CanNavigateBack)
			]
			+ SHorizontalBox::Slot()
			.AutoWidth()
			.Padding(2.0f)
			[
				SNew(SButton)
				.Text(LOCTEXT("NavigateForward", ">"))
				.ToolTipText(LOCTEXT("NavigateForwardTooltip", "Go to next asset"))
				.OnClicked(this, &SIoStoreDependencyViewer::OnNavigateForwardClicked)
				.IsEnabled(this, &SIoStoreDependencyViewer::CanNavigateForward)
			]
			+ SHorizontalBox::Slot()
			.FillWidth(1.0f)
			.HAlign(HAlign_Right)
			.Padding(2.0f)
			[
				SAssignNew(StatusText, STextBlock)
				.Text(LOCTEXT("ReadyStatus", "Ready - Load a directory containing .utoc/.uondemandtoc files"))
			]
		]

		// Partial-load banner: the list and graph below look the same over part of a build as
		// over all of it, so a load that rejected containers has to say so on screen.
		+ SVerticalBox::Slot()
		.AutoHeight()
		.Padding(2.0f)
		[
			SNew(SBorder)
			.Visibility(this, &SIoStoreDependencyViewer::GetPartialLoadBannerVisibility)
			.BorderImage(FAppStyle::GetBrush("WhiteBrush"))
			.BorderBackgroundColor(FLinearColor(0.55f, 0.12f, 0.0f))
			.Padding(6.0f)
			[
				// Wrapping in a narrow window can still make the text tall; past this height it
				// scrolls so the panels below keep their space.
				SNew(SBox)
				.MaxDesiredHeight(96.0f)
				[
					SNew(SScrollBox)
					+ SScrollBox::Slot()
					[
						SNew(STextBlock)
						.Text(this, &SIoStoreDependencyViewer::GetPartialLoadBannerText)
						.ColorAndOpacity(FLinearColor::White)
						.AutoWrapText(true)
					]
				]
			]
		]

		// Main content area
		+ SVerticalBox::Slot()
		.FillHeight(1.0f)
		[
			SNew(SSplitter)
			.Orientation(Orient_Horizontal)

			// Left panel: Asset list with search
			+ SSplitter::Slot()
			.Value(0.25f)
			[
				SNew(SVerticalBox)
				+ SVerticalBox::Slot()
				.AutoHeight()
				.Padding(4.0f)
				[
					SNew(SHorizontalBox)
					+ SHorizontalBox::Slot()
					.FillWidth(1.0f)
					[
						SAssignNew(SearchBox, SSearchBox)
						.HintText(LOCTEXT("SearchHint", "Search by name, chunk ID, or package ID..."))
						.OnTextChanged(this, &SIoStoreDependencyViewer::OnSearchTextChanged)
					]
					+ SHorizontalBox::Slot()
					.AutoWidth()
					.VAlign(VAlign_Center)
					.Padding(6.0f, 0.0f, 0.0f, 0.0f)
					[
						SAssignNew(SearchIncludeTagsCheckBox, SCheckBox)
						.IsChecked(ECheckBoxState::Unchecked)
						.ToolTipText(LOCTEXT("SearchTagsTooltip",
							"When enabled, the search box also matches asset tag strings."))
						.OnCheckStateChanged_Lambda([this](ECheckBoxState NewState)
						{
							bSearchIncludeTags = (NewState == ECheckBoxState::Checked);
							UpdateAssetList();
						})
						[
							SNew(STextBlock).Text(LOCTEXT("SearchTagsLabel", "Match tags"))
						]
					]
				]
				+ SVerticalBox::Slot()
				.FillHeight(1.0f)
				[
					SNew(SBorder)
					.BorderImage(FAppStyle::GetBrush("ToolPanel.GroupBorder"))
					.Padding(4.0f)
					[
						SAssignNew(AssetListView, SListView<TSharedPtr<FIoStoreAssetInfo>>)
						.ListItemsSource(&FilteredAssets)
						.OnGenerateRow(this, &SIoStoreDependencyViewer::OnGenerateRowForAssetList)
						.OnSelectionChanged(this, &SIoStoreDependencyViewer::OnAssetListSelectionChanged)
						.SelectionMode(ESelectionMode::Single)
					]
				]

				// Search summary panel — async rollup of size + per-extension counts over
				// FilteredAssets. Collapsed by default; debounce kick-off lives at the
				// tail of UpdateAssetList().
				+ SVerticalBox::Slot()
				.AutoHeight()
				[
					SAssignNew(SearchSummaryPanel, SSearchSummaryPanel)
				]
			]

			// Middle panel: Asset info and dependencies
			+ SSplitter::Slot()
			.Value(0.35f)
			[
				SNew(SVerticalBox)

				+ SVerticalBox::Slot()
				.AutoHeight()
				.Padding(4.0f)
				[
					SNew(SBorder)
					.BorderImage(FAppStyle::GetBrush("ToolPanel.GroupBorder"))
					.Padding(8.0f)
					[
						SNew(SVerticalBox)
						+ SVerticalBox::Slot()
						.AutoHeight()
						[
							SNew(STextBlock)
							.Text(LOCTEXT("AssetInfoHeader", "Asset Information"))
							.Font(FAppStyle::GetFontStyle("BoldFont"))
						]
						+ SVerticalBox::Slot()
						.AutoHeight()
						.Padding(0.0f, 4.0f, 0.0f, 0.0f)
						[
							// Read-only editable so the asset details can be selected and Ctrl+C'd.
							// STextBlock would be display-only; IsReadOnly(true) blocks edits but
							// keeps selection + clipboard.
							SAssignNew(AssetInfoText, SMultiLineEditableText)
							.Text(LOCTEXT("NoAssetSelected", "Select an asset to view details"))
							.AutoWrapText(true)
							.IsReadOnly(true)
						]
					]
				]

				+ SVerticalBox::Slot()
				.FillHeight(0.33f)
				.Padding(4.0f)
				[
					SNew(SBorder)
					.BorderImage(FAppStyle::GetBrush("ToolPanel.GroupBorder"))
					.Padding(4.0f)
					[
						SNew(SVerticalBox)
						+ SVerticalBox::Slot()
						.AutoHeight()
						.Padding(4.0f)
						[
							SNew(STextBlock)
							.Text(LOCTEXT("ReferencersHeader", "Referencers (Assets that depend on this)"))
							.Font(FAppStyle::GetFontStyle("BoldFont"))
						]
						+ SVerticalBox::Slot()
						.FillHeight(1.0f)
						[
							SAssignNew(ReferencersListView, SListView<TSharedPtr<FAssetDependency>>)
							.ListItemsSource(&CurrentReferencers)
							.OnGenerateRow(this, &SIoStoreDependencyViewer::OnGenerateRowForDependencyList)
							.OnSelectionChanged(this, &SIoStoreDependencyViewer::OnDependencyListSelectionChanged)
							.SelectionMode(ESelectionMode::Single)
							.OnContextMenuOpening(this, &SIoStoreDependencyViewer::OnReferencersContextMenuOpening)
						]
					]
				]

				+ SVerticalBox::Slot()
				.FillHeight(0.33f)
				.Padding(4.0f)
				[
					SNew(SBorder)
					.BorderImage(FAppStyle::GetBrush("ToolPanel.GroupBorder"))
					.Padding(4.0f)
					[
						SNew(SVerticalBox)
						+ SVerticalBox::Slot()
						.AutoHeight()
						.Padding(4.0f)
						[
							SNew(STextBlock)
							.Text(LOCTEXT("HardDepsHeader", "Hard Dependencies"))
							.Font(FAppStyle::GetFontStyle("BoldFont"))
						]
						+ SVerticalBox::Slot()
						.FillHeight(1.0f)
						[
							SAssignNew(HardDependenciesListView, SListView<TSharedPtr<FAssetDependency>>)
							.ListItemsSource(&CurrentHardDependencies)
							.OnGenerateRow(this, &SIoStoreDependencyViewer::OnGenerateRowForDependencyList)
							.OnSelectionChanged(this, &SIoStoreDependencyViewer::OnDependencyListSelectionChanged)
							.SelectionMode(ESelectionMode::Single)
							.OnContextMenuOpening(this, &SIoStoreDependencyViewer::OnHardDepsContextMenuOpening)
						]
					]
				]

				+ SVerticalBox::Slot()
				.FillHeight(0.33f)
				.Padding(4.0f)
				[
					SNew(SBorder)
					.BorderImage(FAppStyle::GetBrush("ToolPanel.GroupBorder"))
					.Padding(4.0f)
					[
						SNew(SVerticalBox)
						+ SVerticalBox::Slot()
						.AutoHeight()
						.Padding(4.0f)
						[
							SNew(STextBlock)
							.Text(LOCTEXT("SoftDepsHeader", "Soft Dependencies"))
							.Font(FAppStyle::GetFontStyle("BoldFont"))
						]
						+ SVerticalBox::Slot()
						.FillHeight(1.0f)
						[
							SAssignNew(SoftDependenciesListView, SListView<TSharedPtr<FAssetDependency>>)
							.ListItemsSource(&CurrentSoftDependencies)
							.OnGenerateRow(this, &SIoStoreDependencyViewer::OnGenerateRowForDependencyList)
							.OnSelectionChanged(this, &SIoStoreDependencyViewer::OnDependencyListSelectionChanged)
							.SelectionMode(ESelectionMode::Single)
							.OnContextMenuOpening(this, &SIoStoreDependencyViewer::OnSoftDepsContextMenuOpening)
						]
					]
				]
			]

			// Right panel: Dependency graph with depth control
			+ SSplitter::Slot()
			.Value(0.4f)
			[
				SNew(SVerticalBox)

				+ SVerticalBox::Slot()
				.AutoHeight()
				.Padding(4.0f, 4.0f, 4.0f, 2.0f)
				[
					SNew(SWrapBox)
					// Wraps rather than clips: the container controls only appear in container
					// mode, and with them the row is wider than the graph panel at common
					// window sizes, which silently cut off whichever control came last.
					.UseAllottedSize(true)
					+ SWrapBox::Slot()
					.VAlign(VAlign_Center)
					.Padding(4.0f, 0.0f)
					[
						SNew(STextBlock)
						.Text(LOCTEXT("ViewModeLabel", "View:"))
					]
					+ SWrapBox::Slot()
					.Padding(4.0f, 0.0f)
					[
						SAssignNew(GraphViewModeComboBox, SComboBox<TSharedPtr<FString>>)
						.OptionsSource(&GraphViewModeOptions)
						.OnGenerateWidget(this, &SIoStoreDependencyViewer::OnGenerateGraphViewModeWidget)
						.OnSelectionChanged(this, &SIoStoreDependencyViewer::OnGraphViewModeChanged)
						.Content()
						[
							SNew(STextBlock)
							.Text(this, &SIoStoreDependencyViewer::GetCurrentGraphViewModeText)
						]
					]
					+ SWrapBox::Slot()
					.VAlign(VAlign_Center)
					.Padding(10.0f, 0.0f)
					[
						SNew(STextBlock)
						.Text(LOCTEXT("ContainerVariantLabel", "Follow:"))
					]
					+ SWrapBox::Slot()
					.Padding(4.0f, 0.0f)
					[
						SNew(SComboBox<TSharedPtr<FString>>)
						.OptionsSource(&ContainerVariantOptions)
						// Without this the dropdown opens with nothing highlighted, even though the
						// closed-state label reads correctly (it binds to the preference, not to the
						// combo's own selection). Options[0] is ".utoc", matching the enum default.
						.InitiallySelectedItem(ContainerVariantOptions.Num() > 0 ? ContainerVariantOptions[0] : nullptr)
						.OnGenerateWidget(this, &SIoStoreDependencyViewer::OnGenerateContainerVariantWidget)
						.OnSelectionChanged(this, &SIoStoreDependencyViewer::OnContainerVariantChanged)
						.ToolTipText(LOCTEXT("ContainerVariantTooltip",
							"Tie-breaker for chunks that exist in both a .utoc and its .uondemandtoc twin. "
							"A dependency present in only one of the pair always resolves to that one."))
						.Content()
						[
							SNew(STextBlock)
							.Text(this, &SIoStoreDependencyViewer::GetCurrentContainerVariantText)
						]
					]
					// Layout controls, shared by the container and all-assets graphs: the
					// layout decides whether cycles are ringed or collapsed, and the edge count
					// decides whether you see structure or a mesh -- on a real build 130 edges
					// span five orders of magnitude and the top 20 carry 83% of the weight.
					+ SWrapBox::Slot()
					.VAlign(VAlign_Center)
					.Padding(10.0f, 0.0f)
					[
						SNew(STextBlock)
						.Text(LOCTEXT("ContainerLayoutLabel", "Layout:"))
						.Visibility(this, &SIoStoreDependencyViewer::GetContainerControlsVisibility)
					]
					+ SWrapBox::Slot()
					.Padding(4.0f, 0.0f)
					[
						SNew(SComboBox<TSharedPtr<FString>>)
						.OptionsSource(&ContainerLayoutOptions)
						.InitiallySelectedItem(ContainerLayoutOptions.Num() > 0 ? ContainerLayoutOptions[0] : nullptr)
						.OnGenerateWidget(this, &SIoStoreDependencyViewer::OnGenerateContainerLayoutWidget)
						.OnSelectionChanged(this, &SIoStoreDependencyViewer::OnContainerLayoutChanged)
						.Visibility(this, &SIoStoreDependencyViewer::GetContainerControlsVisibility)
						.ToolTipText(LOCTEXT("ContainerLayoutTooltip",
							"Clustered rings each tightly coupled group and orbits the rest around the "
							"largest. Layered stacks them in dependency order, which needs cycles "
							"collapsed first."))
						.Content()
						[
							SNew(STextBlock)
							.Text(this, &SIoStoreDependencyViewer::GetCurrentContainerLayoutText)
						]
					]
					+ SWrapBox::Slot()
					.VAlign(VAlign_Center)
					.Padding(10.0f, 0.0f)
					[
						SNew(STextBlock)
						.Text(LOCTEXT("ClusterThresholdLabel", "Group:"))
						.Visibility(this, &SIoStoreDependencyViewer::GetContainerControlsVisibility)
					]
					+ SWrapBox::Slot()
					.Padding(4.0f, 0.0f)
					[
						SNew(SSpinBox<int32>)
						.MinValue(0)
						.MaxValue(2000000)
						.Delta(1000)
						.MinDesiredWidth(80.0f)
						.Value(this, &SIoStoreDependencyViewer::GetClusterThreshold)
						.OnValueCommitted(this, &SIoStoreDependencyViewer::OnClusterThresholdCommitted)
						.OnEndSliderMovement(this, &SIoStoreDependencyViewer::SetClusterThresholdFromSlider)
						.Visibility(this, &SIoStoreDependencyViewer::GetContainerControlsVisibility)
						.ToolTipText(LOCTEXT("ClusterThresholdTooltip",
							"How many asset references two paks must share to be ringed together. "
							"There is no right value -- lower it until the groups mean something for "
							"the build you are looking at, since a value tuned on one build does not "
							"carry to another."))
					]
					+ SWrapBox::Slot()
					.VAlign(VAlign_Center)
					.Padding(10.0f, 0.0f)
					[
						SNew(STextBlock)
						.Text(LOCTEXT("MaxEdgesLabel", "Edges:"))
						.Visibility(this, &SIoStoreDependencyViewer::GetContainerOnlyControlsVisibility)
					]
					+ SWrapBox::Slot()
					.Padding(4.0f, 0.0f)
					[
						SNew(SSpinBox<int32>)
						.MinValue(0)
						.MaxValue(500)
						.MinDesiredWidth(60.0f)
						.Value(this, &SIoStoreDependencyViewer::GetMaxContainerEdges)
						// Committed, not changed: SSpinBox fires OnValueChanged for every step of a
						// drag, and each step would rebuild the whole container graph on the game
						// thread.
						.OnValueCommitted(this, &SIoStoreDependencyViewer::OnMaxContainerEdgesCommitted)
						.OnEndSliderMovement(this, &SIoStoreDependencyViewer::SetMaxContainerEdgesFromSlider)
						.Visibility(this, &SIoStoreDependencyViewer::GetContainerOnlyControlsVisibility)
						.ToolTipText(LOCTEXT("MaxEdgesTooltip",
							"How many of the heaviest pak-to-pak dependencies to draw. 0 draws all of "
							"them, which on a real build is a mesh."))
					]
					+ SWrapBox::Slot()
					.VAlign(VAlign_Center)
					.Padding(10.0f, 0.0f)
					[
						SNew(STextBlock)
						.Text(LOCTEXT("DepthLabel", "Graph Depth:"))
						.Visibility(this, &SIoStoreDependencyViewer::GetDepthControlsVisibility)
					]
					+ SWrapBox::Slot()
					.Padding(4.0f, 0.0f)
					[
						SNew(SSpinBox<int32>)
						.MinValue(1)
						.MaxValue(10)
						.Value(this, &SIoStoreDependencyViewer::GetCurrentDepth)
						.OnValueChanged(this, &SIoStoreDependencyViewer::OnDepthChanged)
						.Visibility(this, &SIoStoreDependencyViewer::GetDepthControlsVisibility)
					]
					+ SWrapBox::Slot()
					.VAlign(VAlign_Center)
					.Padding(10.0f, 0.0f)
					[
						SNew(STextBlock)
						.Text(LOCTEXT("ReferencerDepthLabel", "Referencer Depth:"))
						.Visibility(this, &SIoStoreDependencyViewer::GetDepthControlsVisibility)
					]
					+ SWrapBox::Slot()
					.Padding(4.0f, 0.0f)
					[
						SNew(SSpinBox<int32>)
						.MinValue(0)
						.MaxValue(10)
						.Value(this, &SIoStoreDependencyViewer::GetCurrentReferencerDepth)
						.OnValueChanged(this, &SIoStoreDependencyViewer::OnReferencerDepthChanged)
						.Visibility(this, &SIoStoreDependencyViewer::GetDepthControlsVisibility)
					]
					+ SWrapBox::Slot()
					.Padding(10.0f, 0.0f)
					[
						SNew(SButton)
						.Text(LOCTEXT("ZoomToFit", "Zoom to Fit"))
						.OnClicked(this, &SIoStoreDependencyViewer::OnZoomToFitClicked)
					]
					+ SWrapBox::Slot()
					.Padding(4.0f, 0.0f)
					[
						SNew(SButton)
						.Text(LOCTEXT("FocusSelected", "Focus Selected"))
						.ToolTipText(LOCTEXT("FocusSelectedTip",
							"Centre the graph on the selected asset. All Assets draws the whole build, so this is how a selection is found in it."))
						.IsEnabled(this, &SIoStoreDependencyViewer::IsFocusSelectedEnabled)
						.OnClicked(this, &SIoStoreDependencyViewer::OnFocusSelectedClicked)
					]
				]

				+ SVerticalBox::Slot()
				.AutoHeight()
				.Padding(4.0f, 2.0f, 4.0f, 4.0f)
				[
					SNew(SHorizontalBox)
					+ SHorizontalBox::Slot()
					.AutoWidth()
					.VAlign(VAlign_Center)
					.Padding(4.0f, 0.0f)
					[
						SNew(STextBlock)
						.Text(LOCTEXT("GraphSearchLabel", "Search:"))
					]
					+ SHorizontalBox::Slot()
					.FillWidth(1.0f)
					.Padding(4.0f, 0.0f)
					[
						SAssignNew(GraphSearchBox, SSearchBox)
						.HintText(LOCTEXT("GraphSearchHint", "Regex pattern..."))
						.OnTextChanged(this, &SIoStoreDependencyViewer::OnGraphSearchTextChanged)
					]
				]

				+ SVerticalBox::Slot()
				.FillHeight(1.0f)
				.Padding(4.0f)
				[
					SNew(SBorder)
					.BorderImage(FAppStyle::GetBrush("ToolPanel.GroupBorder"))
					.Padding(0.0f)
					[
						SAssignNew(GraphPanel, SDependencyGraphPanel)
						.OnExportContainerAssets_Lambda(
							[this](FString Container, EContainerJustificationDirection Direction)
						{
							ExportContainerAssets(MoveTemp(Container), Direction);
						})
						.OnNodeActivated_Lambda([this](TSharedPtr<FIoStoreAssetInfo> Asset)
						{
							// Double-click in the graph navigates to that asset, matching
							// the behaviour of selecting it from the asset list.
							if (Asset.IsValid())
							{
								NavigateToAsset(Asset, /*bAddToHistory=*/true);
							}
						})
					]
				]
			]
		]
	];

	// Registered before anything can start the pump. Each returns true while it still needs
	// ticking; the pump stands down once they all report idle.
	AddPumpConsumer([this]()
	{
		PollAsyncOperation();
		return IsOperationInProgress();
	});
	AddPumpConsumer([this]() { return TickSearchDebounce(); });
	AddPumpConsumer([this]()
	{
		DrainContainerExportResult();
		// IsBusy, not IsInFlight: a worker that published between the drain and this check has a
		// result waiting, and reporting idle would strand it with the status stuck mid-export.
		return ContainerExport.IsBusy();
	});

	// Auto-load if path specified
	if (!InitialPath.IsEmpty())
	{
		RegisterActiveTimer(0.1f, FWidgetActiveTimerDelegate::CreateLambda(
			[this, InitialPath](double, float) -> EActiveTimerReturnType
			{
				LoadFromDirectory(InitialPath);
				return EActiveTimerReturnType::Stop;
			}));
	}
}

// ============================================================================
// Destructor
// ============================================================================

SIoStoreDependencyViewer::~SIoStoreDependencyViewer()
{
	// Wait for any in-flight background task before destroying data
	WaitForBackgroundTask();

	// Clear text widgets FIRST to prevent ICU shutdown crash
	if (StatusText.IsValid())
	{
		StatusText->SetText(FText::GetEmpty());
	}
	if (AssetInfoText.IsValid())
	{
		AssetInfoText->SetText(FText::GetEmpty());
	}

	if (AssetListView.IsValid())
	{
		AssetListView->ClearSelection();
	}
	if (HardDependenciesListView.IsValid())
	{
		HardDependenciesListView->ClearSelection();
	}
	if (SoftDependenciesListView.IsValid())
	{
		SoftDependenciesListView->ClearSelection();
	}
	if (GraphPanel.IsValid())
	{
		GraphPanel->RebuildGraph(nullptr, 0);
		GraphPanel->SetAssetGraph(nullptr);
	}

	// Drop the loader — its destructor waits for any in-flight task
	Loader.Reset();

	FilteredAssets.Empty();
	CurrentHardDependencies.Empty();
	CurrentSoftDependencies.Empty();
	CurrentReferencers.Empty();
	CurrentSelectedAsset.Reset();

	StatusText.Reset();
	AssetInfoText.Reset();
	AssetListView.Reset();
	HardDependenciesListView.Reset();
	SoftDependenciesListView.Reset();
	SearchBox.Reset();
	SearchIncludeTagsCheckBox.Reset();
	GraphPanel.Reset();
}

// ============================================================================
// IsOperationInProgress / WaitForBackgroundTask
// ============================================================================

bool SIoStoreDependencyViewer::IsOperationInProgress() const
{
	// Summary panel reads FIoStoreAssetInfo storage off-thread without taking the
	// loader's SharedDataLock; the export entry walks the same storage under lock.
	// Including the panel here gates BeginExport*ToJson and the script runner's
	// poll loop on the worker draining, so the two never overlap.
	// The container export walks the same asset storage, and the script runner polls this to know
	// when a step has finished -- without it a scripted export advances before the file exists.
	return (Loader.IsValid() && Loader->IsOperationInProgress())
		|| (SearchSummaryPanel.IsValid() && SearchSummaryPanel->IsBusy())
		|| ContainerExport.IsBusy();
}

void SIoStoreDependencyViewer::WaitForBackgroundTask()
{
	// The container export walks the same FIoStoreAssetInfo storage, so it is joined here for the
	// same reason as the panel below: closing mid-export would otherwise race engine shutdown.
	ContainerExport.Wait();

	// Drain the panel first so its worker stops touching FIoStoreAssetInfo before
	// Loader->WaitForBackgroundTask() drops the loader's task handle (and ClearData
	// callers go on to drop AllAssets).
	if (SearchSummaryPanel.IsValid())
	{
		SearchSummaryPanel->WaitForBackgroundTask();
	}
	if (Loader.IsValid())
	{
		Loader->WaitForBackgroundTask();
	}
}

// ============================================================================
// Button handlers
// ============================================================================

FReply SIoStoreDependencyViewer::OnLoadDirectoryClicked()
{
	if (IsOperationInProgress()) return FReply::Handled();

	IDesktopPlatform* DesktopPlatform = FDesktopPlatformModule::Get();
	if (!DesktopPlatform)
	{
		return FReply::Handled();
	}

	FString SelectedDirectory;
	const bool bOpened = DesktopPlatform->OpenDirectoryDialog(
		FSlateApplication::Get().FindBestParentWindowHandleForDialogs(nullptr),
		TEXT("Select Cooked Build Directory (e.g., .../WindowsClient/FortniteGame/Content/Paks)"),
		TEXT(""),
		SelectedDirectory
	);

	if (bOpened)
	{
		LoadFromDirectory(SelectedDirectory);
	}

	return FReply::Handled();
}

FReply SIoStoreDependencyViewer::OnRefreshClicked()
{
	if (IsOperationInProgress()) return FReply::Handled();
	UpdateAssetList();
	StatusText->SetText(FText::FromString(FString::Printf(TEXT("Refreshed - %d assets displayed"), FilteredAssets.Num())));
	return FReply::Handled();
}

FReply SIoStoreDependencyViewer::OnClearClicked()
{
	if (IsOperationInProgress()) return FReply::Handled();
	ClearAllData();
	StatusText->SetText(LOCTEXT("Cleared", "Cleared all data"));
	return FReply::Handled();
}

FReply SIoStoreDependencyViewer::OnCloudDownloadClicked()
{
	if (IsOperationInProgress()) return FReply::Handled();

	// Don't clear current data here — if the user cancels the dialog they should keep
	// what they had loaded. ClearAllData runs inside BeginLoadCloudBuild only when
	// a download was actually initiated and we're about to load the new build.

	TSharedRef<SWindow> CloudDownloadWindow = SNew(SWindow)
		.Title(LOCTEXT("CloudDownloadTitle", "Cloud Download"))
		.ClientSize(FVector2f(800.f, 600.f))
		.SupportsMaximize(false)
		.SupportsMinimize(false);

	TSharedRef<SCloudDownloadDialog> CloudDownloadDialog = SNew(SCloudDownloadDialog, CloudDownloadWindow);
	CloudDownloadWindow->SetContent(CloudDownloadDialog);

	FSlateApplication::Get().AddModalWindow(CloudDownloadWindow, FSlateApplication::Get().GetActiveTopLevelWindow());

	// If download was initiated and completed, auto-load the downloaded files
	if (CloudDownloadDialog->WasDownloadInitiated())
	{
		FString DownloadDir = CloudDownloadDialog->GetDownloadDirectory();
		if (!DownloadDir.IsEmpty() && FPaths::DirectoryExists(DownloadDir))
		{
			// Build a config from the dialog, invoke BeginLoadCloudBuild
			IoStoreConfig::FCloudBuildConfig Config;
			Config.Namespace = CloudDownloadDialog->GetCloudNamespace();
			Config.BucketId = CloudDownloadDialog->GetCloudBucket();
			Config.BuildId = CloudDownloadDialog->GetCloudBuildId();
			Config.Host = CloudDownloadDialog->GetProxyUrl();
			Config.DownloadDirectory = DownloadDir;
			Config.bPartialDownload = CloudDownloadDialog->WasPartialDownloadUsed();

			// Give zen.exe time to finish background operations before scanning for files
			UE_LOGF(LogIoStoreDependencyViewer, Display, "Waiting for file system to stabilize...");
			FPlatformProcess::Sleep(1.0f);

			BeginLoadCloudBuild(Config);
		}
	}

	return FReply::Handled();
}

FReply SIoStoreDependencyViewer::OnLoadCloudBuildClicked()
{
	if (IsOperationInProgress()) return FReply::Handled();

	IDesktopPlatform* DesktopPlatform = FDesktopPlatformModule::Get();
	if (!DesktopPlatform)
	{
		return FReply::Handled();
	}

	TArray<FString> OutFiles;
	const bool bOpened = DesktopPlatform->OpenFileDialog(
		FSlateApplication::Get().FindBestParentWindowHandleForDialogs(nullptr),
		TEXT("Select download.ini from a previously downloaded cloud build"),
		TEXT(""),
		TEXT(""),
		TEXT("Configuration Files (*.ini)|*.ini"),
		EFileDialogFlags::None,
		OutFiles
	);

	if (bOpened && OutFiles.Num() > 0)
	{
		IoStoreConfig::FCloudBuildConfig Config;
		if (IoStoreConfig::ParseDownloadIni(OutFiles[0], Config))
		{
			BeginLoadCloudBuild(Config);
		}
	}

	return FReply::Handled();
}

// ============================================================================
// Async API — thin wrappers that set up the progress dialog + delegate to loader
// ============================================================================

bool SIoStoreDependencyViewer::LoadFromDirectory(const FString& DirectoryPath)
{
	return BeginLoadFromDirectory(DirectoryPath);
}

bool SIoStoreDependencyViewer::BeginLoadFromDirectory(const FString& DirectoryPath)
{
	if (IsOperationInProgress() || !Loader.IsValid())
	{
		return false;
	}

	// Pre-validate before destroying current state. The loader will run the same check
	// internally, but by then we'd have already cleared the user's loaded data — a typo or
	// stale InitialPath would silently wipe a successfully-loaded build with no recovery.
	if (!FPaths::DirectoryExists(DirectoryPath))
	{
		UE_LOGF(LogIoStoreDependencyViewer, Error, "Directory does not exist: %ls", *DirectoryPath);
		if (StatusText.IsValid())
		{
			StatusText->SetText(FText::FromString(FString::Printf(TEXT("Directory does not exist: %s"), *DirectoryPath)));
		}
		return false;
	}

	// Clear UI/data state before loading (mirrors BeginLoadCloudBuild). Caller is responsible
	// for the cancel-vs-commit decision; once we're here, the user committed to a load.
	ClearAllData();

	// Create progress dialog (kept alive as member, not stack-local)
	ActiveProgressDialog = MakeShared<FContainerLoadingProgress>(1);

	if (!Loader->BeginLoadFromDirectory(DirectoryPath))
	{
		ActiveProgressDialog.Reset();
		return false;
	}

	StartProgressPolling();
	return true;
}

bool SIoStoreDependencyViewer::BeginLoadCloudBuild(const IoStoreConfig::FCloudBuildConfig& Config)
{
	if (IsOperationInProgress() || !Loader.IsValid())
	{
		return false;
	}

	// Pre-validate before destroying current state. The loader will also re-check
	// internally (looking for .utoc files); we duplicate the directory-existence check
	// here so a bad config doesn't wipe a successfully-loaded build before failing.
	if (Config.DownloadDirectory.IsEmpty() || !FPaths::DirectoryExists(Config.DownloadDirectory))
	{
		UE_LOGF(LogIoStoreDependencyViewer, Error, "Cloud build download directory does not exist: %ls", *Config.DownloadDirectory);
		if (StatusText.IsValid())
		{
			StatusText->SetText(FText::FromString(FString::Printf(TEXT("Download directory does not exist: %s"), *Config.DownloadDirectory)));
		}
		return false;
	}

	// Clear UI/data state before loading
	ClearAllData();

	UE_LOGF(LogIoStoreDependencyViewer, Display, "Loading cloud build: %ls/%ls/%ls from %ls",
		*Config.Namespace, *Config.BucketId, *Config.BuildId, *Config.DownloadDirectory);

	// Create progress dialog
	ActiveProgressDialog = MakeShared<FContainerLoadingProgress>(1);

	if (!Loader->BeginLoadCloudBuild(Config))
	{
		ActiveProgressDialog.Reset();
		if (StatusText.IsValid())
		{
			StatusText->SetText(LOCTEXT("LoadFailed", "Failed to load IoStore containers"));
		}
		return false;
	}

	StartProgressPolling();
	return true;
}

bool SIoStoreDependencyViewer::BeginExportAssetsToJson(const FString& OutputPath)
{
	if (IsOperationInProgress() || !Loader.IsValid())
	{
		return false;
	}

	PendingExportPath = OutputPath;
	if (StatusText.IsValid())
	{
		StatusText->SetText(FText::FromString(FString::Printf(TEXT("Exporting assets to %s..."), *OutputPath)));
	}

	if (!Loader->BeginExportAssetsToJson(OutputPath))
	{
		PendingExportPath.Empty();
		return false;
	}

	StartProgressPolling();
	return true;
}

bool SIoStoreDependencyViewer::BeginExportDepsToJson(const FString& OutputPath, const FString& RootPackage, int32 Depth)
{
	if (IsOperationInProgress() || !Loader.IsValid())
	{
		return false;
	}

	PendingExportPath = OutputPath;
	if (StatusText.IsValid())
	{
		StatusText->SetText(FText::FromString(FString::Printf(TEXT("Exporting dependencies to %s..."), *OutputPath)));
	}

	if (!Loader->BeginExportDepsToJson(OutputPath, RootPackage, Depth))
	{
		PendingExportPath.Empty();
		return false;
	}

	StartProgressPolling();
	return true;
}

void SIoStoreDependencyViewer::AddPumpConsumer(FPumpConsumer Consumer)
{
	PumpConsumers.Add(MoveTemp(Consumer));
}

void SIoStoreDependencyViewer::EnsurePumpRunning()
{
	if (bPumpRunning)
	{
		return;
	}

	// The fastest rate any consumer needs: load progress wants ~30 Hz, and polling a finished
	// slot costs a lock and a null check.
	constexpr float PumpIntervalSeconds = 0.033f;
	bPumpRunning = true;
	RegisterActiveTimer(PumpIntervalSeconds,
		FWidgetActiveTimerDelegate::CreateSP(this, &SIoStoreDependencyViewer::PumpTick));
}

EActiveTimerReturnType SIoStoreDependencyViewer::PumpTick(double /*InCurrentTime*/, float /*InDeltaTime*/)
{
	// Every consumer runs every tick: one going idle must not stop the others from being polled.
	bool bAnyBusy = false;
	for (const FPumpConsumer& Consumer : PumpConsumers)
	{
		bAnyBusy |= Consumer();
	}

	if (bAnyBusy)
	{
		return EActiveTimerReturnType::Continue;
	}

	bPumpRunning = false;
	return EActiveTimerReturnType::Stop;
}

void SIoStoreDependencyViewer::StartProgressPolling()
{
	EnsurePumpRunning();
}

// ============================================================================
// ClearAllData
// ============================================================================

void SIoStoreDependencyViewer::ClearAllData()
{
	// Reset UI-owned state
	FilteredAssets.Empty();
	CurrentHardDependencies.Empty();
	CurrentSoftDependencies.Empty();
	CurrentReferencers.Empty();
	CurrentSelectedAsset.Reset();
	CurrentSearchText.Empty();
	PartialLoadBannerText.Empty();

	NavigationHistory.Empty();
	NavigationHistoryIndex = -1;

	// Drop loader data + release file handles
	if (Loader.IsValid())
	{
		Loader->ClearData();
	}

	// Refresh widgets
	if (AssetListView.IsValid())
	{
		AssetListView->RequestListRefresh();
	}
	if (HardDependenciesListView.IsValid())
	{
		HardDependenciesListView->RequestListRefresh();
	}
	if (SoftDependenciesListView.IsValid())
	{
		SoftDependenciesListView->RequestListRefresh();
	}
	if (ReferencersListView.IsValid())
	{
		ReferencersListView->RequestListRefresh();
	}
	if (SearchBox.IsValid())
	{
		SearchBox->SetText(FText::GetEmpty());
	}
	if (GraphPanel.IsValid())
	{
		GraphPanel->RebuildGraph(nullptr, 0);
		GraphPanel->SetAssetGraph(nullptr);
	}
	if (SearchSummaryPanel.IsValid())
	{
		SearchSummaryPanel->Reset();
	}
}

// ============================================================================
// UI update functions
// ============================================================================

bool SIoStoreDependencyViewer::MatchesSearchText(const TSharedPtr<FIoStoreAssetInfo>& Asset, bool bSearchTextIsHex) const
{
	if (!Asset.IsValid())
	{
		return false;
	}

	if (Asset->FileName.Contains(CurrentSearchText)
		|| Asset->ContainerName.Contains(CurrentSearchText))
	{
		return true;
	}

	if (bSearchTextIsHex
		&& (LexToString(Asset->ChunkId).Contains(CurrentSearchText)
			|| (Asset->PackageId.IsValid() && LexToString(Asset->PackageId).Contains(CurrentSearchText))))
	{
		return true;
	}

	if (!Asset->PackageName.IsEmpty() && Asset->PackageName.Contains(CurrentSearchText))
	{
		return true;
	}

	if (bSearchIncludeTags)
	{
		for (const FString& AssetTag : Asset->Tags)
		{
			if (AssetTag.Contains(CurrentSearchText))
			{
				return true;
			}
		}
	}

	return false;
}

void SIoStoreDependencyViewer::UpdateAssetList()
{
	FilteredAssets.Empty();

	if (!Loader.IsValid())
	{
		if (AssetListView.IsValid())
		{
			AssetListView->RequestListRefresh();
		}
		// Emptying the list is itself a filter change, so the highlight has to follow it out of
		// this branch too -- otherwise the guarantee below holds on every path but this one.
		RefreshFilterHighlight();
		return;
	}

	// ChunkId / PackageId search compares against their hex stringification, which would
	// heap-allocate per asset (millions of FStrings per keystroke on large builds). Skip those
	// two branches when the query can't possibly match a hex string. Decided once per call.
	const bool bSearchTextIsHex = [this]()
	{
		for (TCHAR C : CurrentSearchText)
		{
			if (!FChar::IsHexDigit(C))
			{
				return false;
			}
		}
		return true;
	}();

	const bool bMatchAll = CurrentSearchText.IsEmpty();
	const TSharedRef<const IAssetGraph> Graph = Loader->ActiveGraph();

	// Only when every asset is kept, because only then is the count the answer. Reserving it
	// unconditionally would allocate the whole graph on each keystroke of a search that matches a
	// handful of assets -- ~39 MB per keystroke on a 4.9M-asset build, immediately thrown away.
	// A filtered pass grows from empty instead, which is what it did before this became a visitor.
	if (bMatchAll)
	{
		FilteredAssets.Reserve(Graph->GetAssetCount());
	}
	Graph->ForEachAsset([this, bMatchAll, bSearchTextIsHex](const TSharedPtr<FIoStoreAssetInfo>& Asset)
	{
		if (bMatchAll || MatchesSearchText(Asset, bSearchTextIsHex))
		{
			FilteredAssets.Add(Asset);
		}
	});

	if (AssetListView.IsValid())
	{
		AssetListView->RequestListRefresh();
	}

	// Kick off (or restart) the debounced size/extension rollup over the new
	// FilteredAssets. The panel owns its own scheduling; this is fire-and-forget.
	if (SearchSummaryPanel.IsValid())
	{
		SearchSummaryPanel->RequestRecompute(FilteredAssets);
	}

	RefreshFilterHighlight();
}

void SIoStoreDependencyViewer::RefreshFilterHighlight()
{
	if (GraphPanel.IsValid() && CurrentGraphViewMode == EGraphViewMode::AllAssets)
	{
		GraphPanel->HighlightAssets(FilteredAssets, !CurrentSearchText.IsEmpty());
	}
}

void SIoStoreDependencyViewer::UpdateAssetInfoPanel(TSharedPtr<FIoStoreAssetInfo> AssetInfo)
{
	if (!AssetInfo.IsValid())
	{
		AssetInfoText->SetText(LOCTEXT("NoAssetSelectedDetails", "Select an asset to view details"));
		CurrentHardDependencies.Empty();
		CurrentSoftDependencies.Empty();
		CurrentReferencers.Empty();

		if (HardDependenciesListView.IsValid())
		{
			HardDependenciesListView->RequestListRefresh();
		}
		if (SoftDependenciesListView.IsValid())
		{
			SoftDependenciesListView->RequestListRefresh();
		}
		if (ReferencersListView.IsValid())
		{
			ReferencersListView->RequestListRefresh();
		}
		return;
	}

	// Get referencers count
	int32 ReferencersCount = 0;
	if (AssetInfo->PackageId.IsValid() && Loader.IsValid())
	{
		ReferencersCount = Loader->ActiveGraph()->GetReferencersFor(AssetInfo->PackageId).Num();
	}

	// "Exclusive" = this asset alone; "Inclusive" = this asset + every asset
	// reachable through hard deps (unique). Pre-computed by FIoStoreLoader::
	// ComputeInclusiveSizes after load — see IoStoreLoader.h for the definition.
	FString InfoString = FString::Printf(
		TEXT("File: %s\n")
		TEXT("Container: %s\n")
		TEXT("Package ID: %s\n")
		TEXT("Chunk ID: %s\n")
		TEXT("Exclusive Size: %llu bytes (%.2f MB)\n")
		TEXT("Exclusive Compressed: %llu bytes (%.2f MB)\n")
		TEXT("Inclusive Size: %llu bytes (%.2f MB)\n")
		TEXT("Inclusive Compressed: %llu bytes (%.2f MB)\n")
		TEXT("Compression: %s\n")
		TEXT("Partition: %d\n")
		TEXT("Hard Dependencies: %d\n")
		TEXT("Soft Dependencies: %d\n")
		TEXT("Referencers: %d"),
		*ResolveDisplayName(AssetInfo),
		*AssetInfo->ContainerName,
		AssetInfo->PackageId.IsValid() ? *LexToString(AssetInfo->PackageId) : TEXT("N/A"),
		*LexToString(AssetInfo->ChunkId),
		AssetInfo->Size,
		AssetInfo->Size / (1024.0 * 1024.0),
		AssetInfo->CompressedSize,
		AssetInfo->CompressedSize / (1024.0 * 1024.0),
		AssetInfo->InclusiveSize,
		AssetInfo->InclusiveSize / (1024.0 * 1024.0),
		AssetInfo->InclusiveCompressedSize,
		AssetInfo->InclusiveCompressedSize / (1024.0 * 1024.0),
		AssetInfo->bIsCompressed ? TEXT("Yes") : TEXT("No"),
		AssetInfo->PartitionIndex,
		AssetInfo->HardDependencies.Num(),
		AssetInfo->SoftDependencies.Num(),
		ReferencersCount
	);

	if (AssetInfo->Tags.Num() > 0)
	{
		InfoString += FString::Printf(TEXT("\nTags (%d): %s"),
			AssetInfo->Tags.Num(),
			*FString::Join(AssetInfo->Tags, TEXT(", ")));
	}

	AssetInfoText->SetText(FText::FromString(InfoString));

	CurrentHardDependencies.Empty();
	for (const FAssetDependency& Dep : AssetInfo->HardDependencies)
	{
		CurrentHardDependencies.Add(MakeShared<FAssetDependency>(Dep));
	}

	CurrentSoftDependencies.Empty();
	for (const FAssetDependency& Dep : AssetInfo->SoftDependencies)
	{
		CurrentSoftDependencies.Add(MakeShared<FAssetDependency>(Dep));
	}

	CurrentReferencers.Empty();
	if (AssetInfo->PackageId.IsValid() && Loader.IsValid())
	{
		for (const FAssetDependency& Ref : Loader->ActiveGraph()->GetReferencersFor(AssetInfo->PackageId))
		{
			CurrentReferencers.Add(MakeShared<FAssetDependency>(Ref));
		}
	}

	if (HardDependenciesListView.IsValid())
	{
		HardDependenciesListView->RequestListRefresh();
	}
	if (SoftDependenciesListView.IsValid())
	{
		SoftDependenciesListView->RequestListRefresh();
	}
	if (ReferencersListView.IsValid())
	{
		ReferencersListView->RequestListRefresh();
	}
}

void SIoStoreDependencyViewer::BuildDependencyGraphForAllAssets()
{
	if (!GraphPanel.IsValid())
	{
		return;
	}

	// Every loaded asset, not FilteredAssets: this view answers "where does this sit in the whole
	// build", which a filtered graph cannot. The filter becomes a highlight instead, so narrowing
	// the list on the left still points at the right nodes on the right.
	TArray<TSharedPtr<FIoStoreAssetInfo>> EveryAsset;
	if (Loader.IsValid())
	{
		const TSharedRef<const IAssetGraph> Graph = Loader->ActiveGraph();
		Graph->ForEachAsset([&EveryAsset](const TSharedPtr<FIoStoreAssetInfo>& Asset)
		{
			EveryAsset.Add(Asset);
		});
	}
	GraphPanel->RebuildGraphAllAssets(EveryAsset, CurrentSelectedAsset);
	// After the rebuild, not before: the highlight resolves against the panel's new node set.
	RefreshFilterHighlight();
}

void SIoStoreDependencyViewer::BuildDependencyGraph(TSharedPtr<FIoStoreAssetInfo> RootAsset)
{
	++GraphBuildCount;

	if (!GraphPanel.IsValid() || !Loader.IsValid())
	{
		return;
	}

	// Rebound each time: a reload publishes a new view, and the panel should be looking at the
	// one that matches what the rest of the widget is showing. Whatever it held stays alive
	// until it drops it.
	GraphPanel->SetAssetGraph(Loader->ActiveGraph());
	GraphPanel->SetContainerVariantPreference(ContainerVariantPreference);

	switch (CurrentGraphViewMode)
	{
	case EGraphViewMode::SelectedAssetDependencies:
		if (RootAsset.IsValid())
		{
			GraphPanel->RebuildGraph(RootAsset, CurrentTreeDepth, CurrentReferencerDepth);
		}
		break;

	case EGraphViewMode::AllAssets:
		// Always rebuilds. Callers that only moved the selection take the fast path themselves,
		// via GraphPanel->SelectBuiltAsset -- putting it here instead swallowed the rebuild that a
		// container-variant change needs, because that routes through this function too.
		BuildDependencyGraphForAllAssets();
		break;

	case EGraphViewMode::ContainerDependencies:
		GraphPanel->RebuildGraphContainers();
		break;
	}
}

// ============================================================================
// File menu
// ============================================================================

void SIoStoreDependencyViewer::MakeFileMenu(FMenuBuilder& MenuBuilder)
{
	// Load section
	MenuBuilder.BeginSection("Load", LOCTEXT("LoadSection", "Load"));
	MenuBuilder.AddMenuEntry(
		LOCTEXT("LoadDirectory", "Load Directory..."),
		LOCTEXT("LoadDirectoryTooltip", "Load IoStore containers from a cooked build directory"),
		FSlateIcon(),
		FUIAction(FExecuteAction::CreateLambda([this]() { OnLoadDirectoryClicked(); })));

	MenuBuilder.AddMenuEntry(
		LOCTEXT("CloudDownload", "Cloud Download..."),
		LOCTEXT("CloudDownloadTooltip", "Download builds from cloud storage"),
		FSlateIcon(),
		FUIAction(FExecuteAction::CreateLambda([this]() { OnCloudDownloadClicked(); })));

	MenuBuilder.AddMenuEntry(
		LOCTEXT("LoadCloudBuild", "Load Cloud Build..."),
		LOCTEXT("LoadCloudBuildTooltip", "Load a previously downloaded cloud build from download.ini"),
		FSlateIcon(),
		FUIAction(FExecuteAction::CreateLambda([this]() { OnLoadCloudBuildClicked(); })));
	MenuBuilder.EndSection();

	// View section
	MenuBuilder.BeginSection("View", LOCTEXT("ViewSection", "View"));
	MenuBuilder.AddMenuEntry(
		LOCTEXT("Refresh", "Refresh"),
		LOCTEXT("RefreshTooltip", "Refresh the asset list from currently-loaded data"),
		FSlateIcon(),
		FUIAction(FExecuteAction::CreateLambda([this]() { OnRefreshClicked(); })));

	MenuBuilder.AddMenuEntry(
		LOCTEXT("Clear", "Clear All Data"),
		LOCTEXT("ClearTooltip", "Discard the currently-loaded build and free its file handles"),
		FSlateIcon(),
		FUIAction(FExecuteAction::CreateLambda([this]() { OnClearClicked(); })));

	MenuBuilder.AddMenuEntry(
		LOCTEXT("ShowLog", "Show Log..."),
		LOCTEXT("ShowLogTooltip", "Open a window showing this session's engine log (useful for diagnosing failed downloads)"),
		FSlateIcon(),
		FUIAction(FExecuteAction::CreateLambda([this]()
		{
			SLogWindow::ShowWindow(FSlateApplication::Get().FindWidgetWindow(AsShared()));
		})));
	MenuBuilder.EndSection();

	// Export section
	MenuBuilder.BeginSection("Export", LOCTEXT("ExportSection", "Export"));
	MenuBuilder.AddMenuEntry(
		LOCTEXT("ExportAssetsJson", "Export Assets to JSON..."),
		LOCTEXT("ExportAssetsJsonTooltip", "Export all loaded assets and their metadata to a JSON file"),
		FSlateIcon(),
		FUIAction(FExecuteAction::CreateSP(this, &SIoStoreDependencyViewer::OnExportAssetsJsonClicked)));

	MenuBuilder.AddMenuEntry(
		LOCTEXT("ExportDepsJson", "Export All Dependencies to JSON..."),
		LOCTEXT("ExportDepsJsonTooltip", "Export full dependency table for all loaded assets"),
		FSlateIcon(),
		FUIAction(FExecuteAction::CreateSP(this, &SIoStoreDependencyViewer::OnExportDepsJsonClicked)));

	MenuBuilder.AddMenuEntry(
		LOCTEXT("ExportDepsSubgraphJson", "Export Dependency Subgraph to JSON..."),
		LOCTEXT("ExportDepsSubgraphJsonTooltip", "Export dependency tree from selected asset at current graph depth"),
		FSlateIcon(),
		FUIAction(FExecuteAction::CreateSP(this, &SIoStoreDependencyViewer::OnExportDepsSubgraphJsonClicked)));
	MenuBuilder.EndSection();
}

void SIoStoreDependencyViewer::OnExportAssetsJsonClicked()
{
	if (IsOperationInProgress()) return;
	if (!Loader.IsValid()) return;

	const int32 AssetCount = Loader->ActiveGraph()->GetAssetCount();

	if (AssetCount == 0)
	{
		FMessageDialog::Open(EAppMsgType::Ok,
			LOCTEXT("NoAssetsForExport", "No assets loaded. Load a directory or cloud build first."));
		return;
	}

	IDesktopPlatform* DesktopPlatform = FDesktopPlatformModule::Get();
	if (!DesktopPlatform)
		return;

	TArray<FString> OutFiles;
	if (DesktopPlatform->SaveFileDialog(
		FSlateApplication::Get().FindBestParentWindowHandleForDialogs(nullptr),
		TEXT("Export Assets to JSON"),
		TEXT(""),
		TEXT("assets.json"),
		TEXT("JSON Files (*.json)|*.json"),
		EFileDialogFlags::None,
		OutFiles) && OutFiles.Num() > 0)
	{
		BeginExportAssetsToJson(OutFiles[0]);
	}
}

void SIoStoreDependencyViewer::OnExportDepsJsonClicked()
{
	if (IsOperationInProgress()) return;
	if (!Loader.IsValid()) return;

	const int32 AssetCount = Loader->ActiveGraph()->GetAssetCount();

	if (AssetCount == 0)
	{
		FMessageDialog::Open(EAppMsgType::Ok,
			LOCTEXT("NoAssetsForDepsExport", "No assets loaded. Load a directory or cloud build first."));
		return;
	}

	IDesktopPlatform* DesktopPlatform = FDesktopPlatformModule::Get();
	if (!DesktopPlatform)
		return;

	TArray<FString> OutFiles;
	if (DesktopPlatform->SaveFileDialog(
		FSlateApplication::Get().FindBestParentWindowHandleForDialogs(nullptr),
		TEXT("Export Dependencies to JSON"),
		TEXT(""),
		TEXT("dependencies.json"),
		TEXT("JSON Files (*.json)|*.json"),
		EFileDialogFlags::None,
		OutFiles) && OutFiles.Num() > 0)
	{
		BeginExportDepsToJson(OutFiles[0]);
	}
}

void SIoStoreDependencyViewer::OnExportDepsSubgraphJsonClicked()
{
	if (IsOperationInProgress()) return;
	if (!Loader.IsValid()) return;

	const int32 AssetCount = Loader->ActiveGraph()->GetAssetCount();

	if (AssetCount == 0)
	{
		FMessageDialog::Open(EAppMsgType::Ok,
			LOCTEXT("NoAssetsForSubgraphExport", "No assets loaded. Load a directory or cloud build first."));
		return;
	}

	if (!CurrentSelectedAsset.IsValid())
	{
		FMessageDialog::Open(EAppMsgType::Ok,
			LOCTEXT("SubgraphExportNoAsset", "No asset selected. Select an asset first to use as the subgraph root."));
		return;
	}

	IDesktopPlatform* DesktopPlatform = FDesktopPlatformModule::Get();
	if (!DesktopPlatform)
		return;

	TArray<FString> OutFiles;
	if (DesktopPlatform->SaveFileDialog(
		FSlateApplication::Get().FindBestParentWindowHandleForDialogs(nullptr),
		TEXT("Export Dependency Subgraph to JSON"),
		TEXT(""),
		TEXT("subgraph.json"),
		TEXT("JSON Files (*.json)|*.json"),
		EFileDialogFlags::None,
		OutFiles) && OutFiles.Num() > 0)
	{
		FString RootPackage = CurrentSelectedAsset->PackageName;
		int32 Depth = CurrentTreeDepth;

		BeginExportDepsToJson(OutFiles[0], RootPackage, Depth);
	}
}

// ============================================================================
// Context menus
// ============================================================================

TSharedPtr<SWidget> SIoStoreDependencyViewer::OnReferencersContextMenuOpening()
{
	FMenuBuilder MenuBuilder(true, nullptr);

	MenuBuilder.AddMenuEntry(
		LOCTEXT("CopyReferencers", "Copy"),
		LOCTEXT("CopyReferencersTooltip", "Copy referencers to clipboard"),
		FSlateIcon(),
		FUIAction(FExecuteAction::CreateSP(this, &SIoStoreDependencyViewer::CopyReferencersToClipboard))
	);

	return MenuBuilder.MakeWidget();
}

TSharedPtr<SWidget> SIoStoreDependencyViewer::OnHardDepsContextMenuOpening()
{
	FMenuBuilder MenuBuilder(true, nullptr);

	MenuBuilder.AddMenuEntry(
		LOCTEXT("CopyHardDeps", "Copy"),
		LOCTEXT("CopyHardDepsTooltip", "Copy hard dependencies to clipboard"),
		FSlateIcon(),
		FUIAction(FExecuteAction::CreateSP(this, &SIoStoreDependencyViewer::CopyHardDepsToClipboard))
	);

	return MenuBuilder.MakeWidget();
}

TSharedPtr<SWidget> SIoStoreDependencyViewer::OnSoftDepsContextMenuOpening()
{
	FMenuBuilder MenuBuilder(true, nullptr);

	MenuBuilder.AddMenuEntry(
		LOCTEXT("CopySoftDeps", "Copy"),
		LOCTEXT("CopySoftDepsTooltip", "Copy soft dependencies to clipboard"),
		FSlateIcon(),
		FUIAction(FExecuteAction::CreateSP(this, &SIoStoreDependencyViewer::CopySoftDepsToClipboard))
	);

	return MenuBuilder.MakeWidget();
}

void SIoStoreDependencyViewer::CopyReferencersToClipboard()
{
	FString TextToCopy;
	for (const TSharedPtr<FAssetDependency>& Dep : CurrentReferencers)
	{
		if (Dep.IsValid())
		{
			TextToCopy += FString::Printf(TEXT("%s (%s)%s\n"),
				*Dep->PackageName,
				Dep->bIsSoftReference ? TEXT("Soft") : TEXT("Hard"),
				TEXT(""));
		}
	}

	if (!TextToCopy.IsEmpty())
	{
		FPlatformApplicationMisc::ClipboardCopy(*TextToCopy);
	}
}

void SIoStoreDependencyViewer::CopyHardDepsToClipboard()
{
	FString TextToCopy;
	for (const TSharedPtr<FAssetDependency>& Dep : CurrentHardDependencies)
	{
		if (Dep.IsValid())
		{
			TextToCopy += FString::Printf(TEXT("%s\n"), *Dep->PackageName);
		}
	}

	if (!TextToCopy.IsEmpty())
	{
		FPlatformApplicationMisc::ClipboardCopy(*TextToCopy);
	}
}

void SIoStoreDependencyViewer::CopySoftDepsToClipboard()
{
	FString TextToCopy;
	for (const TSharedPtr<FAssetDependency>& Dep : CurrentSoftDependencies)
	{
		if (Dep.IsValid())
		{
			TextToCopy += FString::Printf(TEXT("%s\n"), *Dep->PackageName);
		}
	}

	if (!TextToCopy.IsEmpty())
	{
		FPlatformApplicationMisc::ClipboardCopy(*TextToCopy);
	}
}

// ============================================================================
// Asset list row / selection
// ============================================================================

TSharedRef<SWidget> SIoStoreDependencyViewer::OnGenerateContainerLayoutWidget(TSharedPtr<FString> InOption)
{
	return SNew(STextBlock).Text(FText::FromString(InOption.IsValid() ? *InOption : FString()));
}

void SIoStoreDependencyViewer::OnContainerLayoutChanged(TSharedPtr<FString> NewValue, ESelectInfo::Type)
{
	if (NewValue.IsValid())
	{
		SetContainerLayoutByName(*NewValue);
	}
}

EVisibility SIoStoreDependencyViewer::GetDepthControlsVisibility() const
{
	// Depth bounds the walk out from one asset; the other views do not walk from anything.
	return CurrentGraphViewMode == EGraphViewMode::SelectedAssetDependencies
		? EVisibility::Visible
		: EVisibility::Collapsed;
}

EVisibility SIoStoreDependencyViewer::GetContainerOnlyControlsVisibility() const
{
	// Edge ranking is derived per container pair in the container graph; the all-assets graph
	// draws every edge, so the control has nothing to act on there and showing it would promise
	// something the view does not do.
	return CurrentGraphViewMode == EGraphViewMode::ContainerDependencies
		? EVisibility::Visible
		: EVisibility::Collapsed;
}

EVisibility SIoStoreDependencyViewer::GetPartialLoadBannerVisibility() const
{
	return PartialLoadBannerText.IsEmpty() ? EVisibility::Collapsed : EVisibility::Visible;
}

FText SIoStoreDependencyViewer::GetPartialLoadBannerText() const
{
	return FText::FromString(PartialLoadBannerText);
}

EVisibility SIoStoreDependencyViewer::GetContainerControlsVisibility() const
{
	// All Assets lays out through the same clustered and layered code as the container view, so
	// it needs the layout controls. Without them the view was stuck on whichever layout the
	// container view was left in, with a coupling threshold tuned for paks.
	return (CurrentGraphViewMode == EGraphViewMode::ContainerDependencies
		|| CurrentGraphViewMode == EGraphViewMode::AllAssets)
		? EVisibility::Visible
		: EVisibility::Collapsed;
}

bool SIoStoreDependencyViewer::SetContainerLayoutByName(const FString& LayoutName)
{
	if (!GraphPanel.IsValid())
	{
		return false;
	}
	if (LayoutName.Equals(TEXT("Clustered"), ESearchCase::IgnoreCase))
	{
		GraphPanel->SetContainerLayout(SDependencyGraphPanel::EContainerLayout::Clustered);
		return true;
	}
	if (LayoutName.Equals(TEXT("Layered"), ESearchCase::IgnoreCase))
	{
		GraphPanel->SetContainerLayout(SDependencyGraphPanel::EContainerLayout::Layered);
		return true;
	}
	return false;
}

FText SIoStoreDependencyViewer::GetCurrentContainerLayoutText() const
{
	if (GraphPanel.IsValid()
		&& GraphPanel->GetContainerLayout() == SDependencyGraphPanel::EContainerLayout::Layered)
	{
		return LOCTEXT("LayoutLayered", "Layered");
	}
	return LOCTEXT("LayoutClustered", "Clustered");
}

void SIoStoreDependencyViewer::SetClusterThreshold(int32 InThreshold)
{
	if (GraphPanel.IsValid())
	{
		GraphPanel->SetClusterCouplingThreshold(InThreshold);
	}
}

int32 SIoStoreDependencyViewer::GetClusterThreshold() const
{
	return GraphPanel.IsValid()
		? static_cast<int32>(GraphPanel->GetClusterCouplingThreshold()) : 0;
}

void SIoStoreDependencyViewer::OnClusterThresholdCommitted(int32 InThreshold, ETextCommit::Type)
{
	SetClusterThreshold(InThreshold);
}

void SIoStoreDependencyViewer::SetClusterThresholdFromSlider(int32 InThreshold)
{
	SetClusterThreshold(InThreshold);
}

void SIoStoreDependencyViewer::OnMaxContainerEdgesCommitted(int32 InMax, ETextCommit::Type)
{
	SetMaxContainerEdges(InMax);
}

void SIoStoreDependencyViewer::SetMaxContainerEdgesFromSlider(int32 InMax)
{
	SetMaxContainerEdges(InMax);
}

void SIoStoreDependencyViewer::SetMaxContainerEdges(int32 InMax)
{
	if (GraphPanel.IsValid())
	{
		GraphPanel->SetMaxVisibleEdges(InMax);
	}
}

int32 SIoStoreDependencyViewer::GetMaxContainerEdges() const
{
	return GraphPanel.IsValid() ? GraphPanel->GetMaxVisibleEdges() : 0;
}

bool SIoStoreDependencyViewer::ToggleContainerCluster(const FString& Label)
{
	return GraphPanel.IsValid() && GraphPanel->ToggleCluster(Label);
}

FString SIoStoreDependencyViewer::ResolveDisplayName(const TSharedPtr<FIoStoreAssetInfo>& AssetInfo) const
{
	if (!Loader.IsValid())
	{
		return AssetInfo.IsValid() ? AssetInfo->FileName : FString();
	}
	return IoStoreViewer::GetDisplayFileName(AssetInfo, &Loader->ActiveGraph().Get());
}



TSharedRef<ITableRow> SIoStoreDependencyViewer::OnGenerateRowForAssetList(TSharedPtr<FIoStoreAssetInfo> AssetInfo, const TSharedRef<STableViewBase>& OwnerTable)
{
	FString Subtitle = FString::Printf(
		TEXT("%s | %.2f MB excl | %.2f MB incl"),
		*AssetInfo->ContainerName,
		AssetInfo->Size / (1024.0 * 1024.0),
		AssetInfo->InclusiveSize / (1024.0 * 1024.0));
	if (AssetInfo->Tags.Num() > 0)
	{
		Subtitle += FString::Printf(TEXT(" | %d tag%s"),
			AssetInfo->Tags.Num(),
			AssetInfo->Tags.Num() == 1 ? TEXT("") : TEXT("s"));
	}

	return SNew(STableRow<TSharedPtr<FIoStoreAssetInfo>>, OwnerTable)
		[
			SNew(SVerticalBox)
			+ SVerticalBox::Slot()
			.AutoHeight()
			[
				SNew(STextBlock)
				.Text(FText::FromString(AssetInfo->FileName))
				.Font(FAppStyle::GetFontStyle("NormalFont"))
			]
			+ SVerticalBox::Slot()
			.AutoHeight()
			[
				SNew(STextBlock)
				.Text(FText::FromString(Subtitle))
				.Font(FAppStyle::GetFontStyle("SmallFont"))
				.ColorAndOpacity(IoStoreViewer::GetContainerVariantColor(AssetInfo))
			]
		];
}

void SIoStoreDependencyViewer::OnAssetListSelectionChanged(TSharedPtr<FIoStoreAssetInfo> AssetInfo, ESelectInfo::Type SelectInfo)
{
	CurrentSelectedAsset = AssetInfo;

	if (AssetInfo.IsValid() && SelectInfo != ESelectInfo::Direct && !bIsNavigating)
	{
		if (NavigationHistoryIndex >= 0 && NavigationHistoryIndex < NavigationHistory.Num() - 1)
		{
			NavigationHistory.RemoveAt(NavigationHistoryIndex + 1, NavigationHistory.Num() - NavigationHistoryIndex - 1);
		}

		NavigationHistory.Add(AssetInfo);
		NavigationHistoryIndex = NavigationHistory.Num() - 1;

		if (NavigationHistory.Num() > 50)
		{
			NavigationHistory.RemoveAt(0);
			NavigationHistoryIndex--;
		}
	}

	if (AssetInfo.IsValid())
	{
		UpdateAssetInfoPanel(AssetInfo);
		// The all-assets graph does not depend on which asset is selected, so move the selection
		// inside it rather than rebuilding millions of nodes per click. Falls through to a build
		// when there is no such graph yet, including on the first switch into the mode.
		if (!(CurrentGraphViewMode == EGraphViewMode::AllAssets
			&& GraphPanel.IsValid()
			&& GraphPanel->SelectBuiltAsset(AssetInfo)))
		{
			BuildDependencyGraph(AssetInfo);
		}
		StatusText->SetText(FText::FromString(FString::Printf(TEXT("Selected: %s"),
			*ResolveDisplayName(AssetInfo))));
	}
	else
	{
		UpdateAssetInfoPanel(nullptr);
		// Only the per-asset view is built around the selection. Clearing the graph in the other
		// modes threw away a whole-build or container graph that a deselect does not invalidate,
		// left a blank panel, and made the next click pay for a full rebuild.
		if (GraphPanel.IsValid() && CurrentGraphViewMode == EGraphViewMode::SelectedAssetDependencies)
		{
			GraphPanel->RebuildGraph(nullptr, 0);
		}
		else if (GraphPanel.IsValid())
		{
			GraphPanel->ClearSelectionInGraph();
		}
	}
}

TSharedRef<ITableRow> SIoStoreDependencyViewer::OnGenerateRowForDependencyList(TSharedPtr<FAssetDependency> Dependency, const TSharedRef<STableViewBase>& OwnerTable)
{
	if (!Dependency.IsValid())
	{
		return SNew(STableRow<TSharedPtr<FAssetDependency>>, OwnerTable)
			[
				SNew(STextBlock).Text(LOCTEXT("InvalidDep", "Invalid Dependency"))
			];
	}

	TSharedPtr<FIoStoreAssetInfo> DepAsset = Loader.IsValid() ? Loader->ActiveGraph()->FindAssetByPackageId(Dependency->PackageId, ContainerVariantPreference) : nullptr;
	FString DisplayName = DepAsset.IsValid()
		? ResolveDisplayName(DepAsset)
		: Dependency->PackageName;

	// Append "  [excl MB | incl MB]" so users can compare dep weights inline
	// without selecting each one. Skipped when the dep is unresolved (no entry
	// in PackageIdToAsset — e.g. dep points outside the loaded build).
	if (DepAsset.IsValid())
	{
		DisplayName += FString::Printf(
			TEXT("  [%.2f MB | %.2f MB incl]"),
			DepAsset->Size / (1024.0 * 1024.0),
			DepAsset->InclusiveSize / (1024.0 * 1024.0));
	}

	FString TooltipText = DepAsset.IsValid()
		? FString::Printf(
			TEXT("Package ID: %s\nExclusive: %llu bytes\nInclusive: %llu bytes (hard-dep rollup)"),
			*Dependency->PackageName, DepAsset->Size, DepAsset->InclusiveSize)
		: FString::Printf(TEXT("Package ID: %s"), *Dependency->PackageName);

	return SNew(STableRow<TSharedPtr<FAssetDependency>>, OwnerTable)
		[
			SNew(STextBlock)
			.Text(FText::FromString(DisplayName))
			.ToolTipText(FText::FromString(TooltipText))
			.ColorAndOpacity(IoStoreViewer::GetContainerVariantColor(DepAsset))
		];
}

void SIoStoreDependencyViewer::OnDependencyListSelectionChanged(TSharedPtr<FAssetDependency> Dependency, ESelectInfo::Type SelectInfo)
{
	if (!Dependency.IsValid())
	{
		return;
	}

	TSharedPtr<FIoStoreAssetInfo> DepAsset = Loader.IsValid() ? Loader->ActiveGraph()->FindAssetByPackageId(Dependency->PackageId, ContainerVariantPreference) : nullptr;
	if (DepAsset.IsValid() && AssetListView.IsValid())
	{
		if (!CurrentSearchText.IsEmpty() && SearchBox.IsValid())
		{
			CurrentSearchText.Empty();
			SearchBox->SetText(FText::GetEmpty());
			UpdateAssetList();
		}

		AssetListView->SetSelection(DepAsset);
		AssetListView->RequestScrollIntoView(DepAsset);
	}
}

// ============================================================================
// Depth / graph controls
// ============================================================================

void SIoStoreDependencyViewer::OnDepthChanged(int32 NewDepth)
{
	CurrentTreeDepth = NewDepth;
	// Only the per-asset graph is built to a depth. These fire once per step of a spinner drag,
	// so rebuilding the all-assets graph here would be a whole-build rebuild per step, to no
	// visible effect.
	if (CurrentSelectedAsset.IsValid() && CurrentGraphViewMode == EGraphViewMode::SelectedAssetDependencies)
	{
		BuildDependencyGraph(CurrentSelectedAsset);
	}
}

void SIoStoreDependencyViewer::OnReferencerDepthChanged(int32 NewDepth)
{
	CurrentReferencerDepth = NewDepth;
	if (CurrentSelectedAsset.IsValid() && CurrentGraphViewMode == EGraphViewMode::SelectedAssetDependencies)
	{
		BuildDependencyGraph(CurrentSelectedAsset);
	}
}

bool SIoStoreDependencyViewer::IsFocusSelectedEnabled() const
{
	// Container nodes carry no asset, so focusing would silently do nothing there.
	return CurrentSelectedAsset.IsValid()
		&& GraphPanel.IsValid()
		&& CurrentGraphViewMode != EGraphViewMode::ContainerDependencies;
}

FReply SIoStoreDependencyViewer::OnFocusSelectedClicked()
{
	if (GraphPanel.IsValid())
	{
		GraphPanel->FocusOnAsset(CurrentSelectedAsset);
	}
	return FReply::Handled();
}

FReply SIoStoreDependencyViewer::OnZoomToFitClicked()
{
	if (GraphPanel.IsValid())
	{
		GraphPanel->ZoomToFit();
	}
	return FReply::Handled();
}

void SIoStoreDependencyViewer::OnGraphSearchTextChanged(const FText& InText)
{
	if (GraphPanel.IsValid())
	{
		GraphPanel->OnGraphSearchTextChanged(InText);
	}
}

void SIoStoreDependencyViewer::OnGraphViewModeChanged(TSharedPtr<FString> NewMode, ESelectInfo::Type SelectInfo)
{
	if (!NewMode.IsValid())
	{
		return;
	}

	if (*NewMode == TEXT("Selected Asset Dependencies"))
	{
		CurrentGraphViewMode = EGraphViewMode::SelectedAssetDependencies;
	}
	else if (*NewMode == TEXT("All Assets"))
	{
		CurrentGraphViewMode = EGraphViewMode::AllAssets;
	}
	else if (*NewMode == TEXT("Container Dependencies"))
	{
		CurrentGraphViewMode = EGraphViewMode::ContainerDependencies;
	}

	if (CurrentGraphViewMode == EGraphViewMode::SelectedAssetDependencies && CurrentSelectedAsset.IsValid())
	{
		BuildDependencyGraph(CurrentSelectedAsset);
	}
	else if (CurrentGraphViewMode == EGraphViewMode::AllAssets)
	{
		BuildDependencyGraph(nullptr);
	}
	else if (CurrentGraphViewMode == EGraphViewMode::ContainerDependencies)
	{
		BuildDependencyGraph(nullptr);
	}
}

TSharedRef<SWidget> SIoStoreDependencyViewer::OnGenerateGraphViewModeWidget(TSharedPtr<FString> InItem)
{
	return SNew(STextBlock).Text(FText::FromString(*InItem));
}

FText SIoStoreDependencyViewer::GetCurrentGraphViewModeText() const
{
	switch (CurrentGraphViewMode)
	{
	case EGraphViewMode::SelectedAssetDependencies:
		return FText::FromString(TEXT("Selected Asset Dependencies"));
	case EGraphViewMode::AllAssets:
		return FText::FromString(TEXT("All Assets"));
	case EGraphViewMode::ContainerDependencies:
		return FText::FromString(TEXT("Container Dependencies"));
	default:
		return FText::FromString(TEXT("Selected Asset Dependencies"));
	}
}

void SIoStoreDependencyViewer::OnContainerVariantChanged(TSharedPtr<FString> NewVariant, ESelectInfo::Type SelectInfo)
{
	if (!NewVariant.IsValid())
	{
		return;
	}

	ContainerVariantPreference = (*NewVariant == TEXT(".uondemandtoc"))
		? EContainerVariantPreference::OnDemandToc
		: EContainerVariantPreference::Utoc;

	if (GraphPanel.IsValid())
	{
		GraphPanel->SetContainerVariantPreference(ContainerVariantPreference);
	}

	// What needs rebuilding is a decision, not a side effect -- it lives in ViewerPresentation so
	// -TestViewModelUnit can cover every (selection, mode) pair. The modes that draw without a
	// selection still resolve edges through the preference, which is what the old inline version
	// got wrong.
	switch (IoStoreViewer::DecideVariantRefresh(CurrentSelectedAsset.IsValid(), CurrentGraphViewMode))
	{
	case IoStoreViewer::EVariantRefresh::SelectedAsset:
		UpdateAssetInfoPanel(CurrentSelectedAsset);
		BuildDependencyGraph(CurrentSelectedAsset);
		break;

	case IoStoreViewer::EVariantRefresh::WholeGraph:
		BuildDependencyGraph(nullptr);
		break;

	case IoStoreViewer::EVariantRefresh::None:
		break;
	}
}

TSharedRef<SWidget> SIoStoreDependencyViewer::OnGenerateContainerVariantWidget(TSharedPtr<FString> InItem)
{
	return SNew(STextBlock).Text(FText::FromString(*InItem));
}

FText SIoStoreDependencyViewer::GetCurrentContainerVariantText() const
{
	return FText::FromString(ContainerVariantPreference == EContainerVariantPreference::OnDemandToc
		? TEXT(".uondemandtoc")
		: TEXT(".utoc"));
}

// ============================================================================
// Search
// ============================================================================

void SIoStoreDependencyViewer::OnSearchTextChanged(const FText& InText)
{
	CurrentSearchText = InText.ToString();

	// Cancel any in-flight worker — its delivery will be discarded by the
	// epoch check, but flipping the flag lets the worker bail at its next
	// stride check rather than running to completion uselessly.
	if (SearchCancelFlag.IsValid())
	{
		SearchCancelFlag->store(true, std::memory_order_relaxed);
		SearchCancelFlag.Reset();
	}
	++SearchRequestEpoch;

	// Trailing-edge debounce: each keystroke pushes the fire time out so the
	// sweep waits for a quiet window. The actual sweep runs on a worker (see
	// LaunchAsyncSearchFilter) so the game thread stays responsive even when
	// the user types right through what would otherwise be a freeze.
	constexpr float SearchDebounceSeconds = 0.250f;
	SearchDebounceFireTime = FSlateApplication::Get().GetCurrentTime() + SearchDebounceSeconds;
	bSearchLaunchPending = true;
	EnsurePumpRunning();
}

bool SIoStoreDependencyViewer::TickSearchDebounce()
{
	const double Now = FSlateApplication::Get().GetCurrentTime();

	// Pick up any result the worker has stashed since the last tick.
	DrainSearchPendingResult();

	// Clear completed-but-undrained task handles too — a worker may have been
	// cancelled mid-flight and exited without writing a result. Without this
	// the handle stays valid+completed and blocks the next launch.
	if (!SearchFilter.IsBusy())
	{
		SearchFilter.ResetTask();
		SearchCancelFlag.Reset();
	}

	// Launch the worker once per keystroke-then-pause cycle. bSearchLaunchPending
	// is the single arm/disarm flag: OnSearchTextChanged arms, the launch below
	// disarms. Draining a result no longer re-arms — without this the tick
	// would relaunch forever once the quiet window elapsed.
	if (bSearchLaunchPending && Now >= SearchDebounceFireTime && !SearchFilter.IsBusy())
	{
		LaunchAsyncSearchFilter();
		bSearchLaunchPending = false;
	}

	// Stay registered while there's work to do: a worker in flight or a launch
	// still pending. Otherwise stand down until the next keystroke re-arms.
	return SearchFilter.IsBusy() || bSearchLaunchPending;
}

void SIoStoreDependencyViewer::LaunchAsyncSearchFilter()
{
	if (!Loader.IsValid())
	{
		return;
	}

	// Pointer-only snapshot: the sweep below runs on a worker, so it needs an array of its
	// own rather than a borrowed one. Copying pointers is cheap next to the sweep itself.
	const TSharedRef<const IAssetGraph> SearchGraph = Loader->ActiveGraph();
	TArray<TSharedPtr<FIoStoreAssetInfo>> Snapshot;
	Snapshot.Reserve(SearchGraph->GetAssetCount());
	SearchGraph->ForEachAsset([&Snapshot](const TSharedPtr<FIoStoreAssetInfo>& Asset) { Snapshot.Add(Asset); });

	auto CancelFlag = MakeShared<std::atomic<bool>>(false);
	SearchCancelFlag = CancelFlag;
	const uint64 Epoch = SearchRequestEpoch;
	const FString SearchText = CurrentSearchText;
	const bool bIncludeTags = bSearchIncludeTags;
	TWeakPtr<SIoStoreDependencyViewer> WeakSelf = SharedThis(this);

	SearchFilter.SetTask(UE::Tasks::Launch(TEXT("AssetSearchFilter"),
		[Snapshot = MoveTemp(Snapshot), CancelFlag, Epoch, SearchText, bIncludeTags, WeakSelf]() mutable
	{
		if (CancelFlag->load(std::memory_order_relaxed))
		{
			return;
		}

		TArray<TSharedPtr<FIoStoreAssetInfo>> Filtered;

		if (SearchText.IsEmpty())
		{
			Filtered = Snapshot;
		}
		else
		{
			// Same heuristics as the original UpdateAssetList sweep — skip the
			// hex-stringification branches when the query can't possibly match
			// a hex string (avoids per-asset FString allocations).
			const bool bSearchTextIsHex = [&]()
			{
				for (TCHAR C : SearchText)
				{
					if (!FChar::IsHexDigit(C))
					{
						return false;
					}
				}
				return true;
			}();

			constexpr int32 CancelCheckStride = 1 << 16;
			const int32 Num = Snapshot.Num();
			Filtered.Reserve(Num / 8);
			for (int32 i = 0; i < Num; ++i)
			{
				if ((i & (CancelCheckStride - 1)) == 0)
				{
					if (CancelFlag->load(std::memory_order_relaxed))
					{
						return;
					}
				}
				const TSharedPtr<FIoStoreAssetInfo>& Asset = Snapshot[i];
				if (!Asset.IsValid())
				{
					continue;
				}
				bool bMatches = false;
				if (Asset->FileName.Contains(SearchText))
				{
					bMatches = true;
				}
				else if (Asset->ContainerName.Contains(SearchText))
				{
					bMatches = true;
				}
				else if (bSearchTextIsHex && LexToString(Asset->ChunkId).Contains(SearchText))
				{
					bMatches = true;
				}
				else if (bSearchTextIsHex && Asset->PackageId.IsValid() && LexToString(Asset->PackageId).Contains(SearchText))
				{
					bMatches = true;
				}
				else if (!Asset->PackageName.IsEmpty() && Asset->PackageName.Contains(SearchText))
				{
					bMatches = true;
				}
				else if (bIncludeTags)
				{
					for (const FString& AssetTag : Asset->Tags)
					{
						if (AssetTag.Contains(SearchText))
						{
							bMatches = true;
							break;
						}
					}
				}
				if (bMatches)
				{
					Filtered.Add(Asset);
				}
			}
		}

		if (CancelFlag->load(std::memory_order_relaxed))
		{
			return;
		}

		// Stash result for the game-thread tick to pick up. Standalone Slate
		// apps don't pump GameThread task queues, so we poll our own slot.
		if (TSharedPtr<SIoStoreDependencyViewer> Self = WeakSelf.Pin())
		{
			auto Result = MakeShared<FSearchFilterResult>();
			Result->Filtered = MoveTemp(Filtered);
			Result->Epoch = Epoch;
			Self->SearchFilter.Publish(Result);
		}
	}));
}

void SIoStoreDependencyViewer::ExportContainerAssets(FString Container,
	EContainerJustificationDirection Direction)
{
	if (!Loader.IsValid())
	{
		return;
	}

	// Checked before the dialog as well as inside the start, so a busy export says so immediately
	// instead of after the user has picked a file.
	if (ContainerExport.IsInFlight())
	{
		if (StatusText.IsValid())
		{
			StatusText->SetText(LOCTEXT("ExportBusy", "An asset export is already running."));
		}
		return;
	}

	IDesktopPlatform* DesktopPlatform = FDesktopPlatformModule::Get();
	if (!DesktopPlatform)
	{
		return;
	}

	const bool bOutgoing = Direction == EContainerJustificationDirection::Outgoing;
	const FString DefaultName = FString::Printf(TEXT("%s-%s-assets.json"),
		*ContainerIdentity(Container), bOutgoing ? TEXT("outgoing") : TEXT("incoming"));

	TArray<FString> SelectedFiles;
	if (!DesktopPlatform->SaveFileDialog(
			FSlateApplication::Get().FindBestParentWindowHandleForDialogs(nullptr),
			TEXT("Export container assets"),
			FPaths::ProjectDir(),
			DefaultName,
			TEXT("JSON files (*.json)|*.json|All files (*.*)|*.*"),
			EFileDialogFlags::None,
			SelectedFiles)
		|| SelectedFiles.Num() == 0)
	{
		return;
	}

	StartContainerAssetExport(Container, Direction, SelectedFiles[0]);
}

bool SIoStoreDependencyViewer::StartContainerAssetExport(const FString& Container,
	EContainerJustificationDirection Direction, const FString& OutputPath)
{
	if (!Loader.IsValid())
	{
		return false;
	}

	// One at a time, and that includes the loader's own exports: two writers can be pointed at the
	// same output path. Collecting the incoming side of a widely shared container also walks the
	// whole asset graph, so a second request is refused rather than queued behind it.
	if (IsOperationInProgress())
	{
		if (StatusText.IsValid())
		{
			StatusText->SetText(LOCTEXT("ExportBusy", "An asset export is already running."));
		}
		return false;
	}

	const bool bOutgoing = Direction == EContainerJustificationDirection::Outgoing;
	if (StatusText.IsValid())
	{
		StatusText->SetText(FText::Format(
			LOCTEXT("ExportRunning", "Exporting {0} assets for {1}..."),
			FText::FromString(bOutgoing ? TEXT("outgoing") : TEXT("incoming")),
			FText::FromString(ContainerIdentity(Container))));
	}

	TWeakPtr<SIoStoreDependencyViewer> WeakSelf = SharedThis(this);
	TSharedPtr<FIoStoreLoader> LoaderRef = Loader;

	EnsurePumpRunning();

	ContainerExport.SetTask(UE::Tasks::Launch(TEXT("ExportContainerAssets"),
		[WeakSelf, LoaderRef, OutputPath, Container, Direction]()
	{
		const bool bSucceeded =
			LoaderRef->ExportContainerAssetsToJsonSync(OutputPath, Container, Direction);

		if (TSharedPtr<SIoStoreDependencyViewer> Self = WeakSelf.Pin())
		{
			TSharedPtr<FContainerExportResult> Result = MakeShared<FContainerExportResult>();
			Result->Container = ContainerIdentity(Container);
			Result->OutputPath = OutputPath;
			Result->bSucceeded = bSucceeded;
			Self->ContainerExport.Publish(MoveTemp(Result));
		}
	}));

	return true;
}

TOptional<bool> SIoStoreDependencyViewer::ConsumeLastContainerExportResult()
{
	TOptional<bool> Result = LastContainerExportSucceeded;
	LastContainerExportSucceeded.Reset();
	return Result;
}

void SIoStoreDependencyViewer::DrainContainerExportResult()
{
	TSharedPtr<FContainerExportResult> Picked = ContainerExport.Drain();
	if (!Picked.IsValid())
	{
		return;
	}

	// Not ResetTask here: the next export may already be running under the same slot, and clearing
	// the handle would report it idle.
	LastContainerExportSucceeded = Picked->bSucceeded;

	if (StatusText.IsValid())
	{
		StatusText->SetText(Picked->bSucceeded
			? FText::Format(LOCTEXT("ExportDone", "Exported {0} to {1}"),
				FText::FromString(Picked->Container), FText::FromString(Picked->OutputPath))
			// The loader logs why; the common cause is a direction with no references at all.
			: FText::Format(LOCTEXT("ExportFailed", "Export of {0} failed -- see the log"),
				FText::FromString(Picked->Container)));
	}
}


void SIoStoreDependencyViewer::DrainSearchPendingResult()
{
	TSharedPtr<FSearchFilterResult> Picked = SearchFilter.Drain();
	if (!Picked.IsValid())
	{
		return;
	}

	// Mark the task done — even if epoch is stale, the worker has exited.
	SearchFilter.ResetTask();
	SearchCancelFlag.Reset();

	// Discard superseded results — newer keystrokes have already kicked.
	if (Picked->Epoch != SearchRequestEpoch)
	{
		return;
	}

	FilteredAssets = MoveTemp(Picked->Filtered);
	// The All Assets graph draws the whole build, so a filter change moves the highlight rather
	// than the node set: repaint it here instead of waiting for some later rebuild. This path
	// assigns FilteredAssets directly rather than through UpdateAssetList, so it repaints itself.
	RefreshFilterHighlight();
	ApplyFilteredResultDisplay();
}

void SIoStoreDependencyViewer::ApplyFilteredResultDisplay()
{
	if (AssetListView.IsValid())
	{
		AssetListView->RequestListRefresh();
	}

	const int32 TotalAssets = Loader.IsValid() ? Loader->ActiveGraph()->GetAssetCount() : 0;

	if (StatusText.IsValid())
	{
		if (FilteredAssets.Num() < TotalAssets)
		{
			StatusText->SetText(FText::FromString(FString::Printf(TEXT("Filtered: %d / %d assets"), FilteredAssets.Num(), TotalAssets)));
		}
		else
		{
			StatusText->SetText(FText::FromString(FString::Printf(TEXT("%d assets loaded"), TotalAssets)));
		}
	}

	if (SearchSummaryPanel.IsValid())
	{
		SearchSummaryPanel->RequestRecompute(FilteredAssets);
	}
}

void SIoStoreDependencyViewer::OnSearchModeChanged(int32 NewMode)
{
	SearchMode = NewMode;
	UpdateAssetList();
}

// ============================================================================
// Navigation
// ============================================================================

FReply SIoStoreDependencyViewer::OnNavigateBackClicked()
{
	if (CanNavigateBack())
	{
		NavigationHistoryIndex--;
		TSharedPtr<FIoStoreAssetInfo> Asset = NavigationHistory[NavigationHistoryIndex];
		NavigateToAsset(Asset, false);
	}
	return FReply::Handled();
}

FReply SIoStoreDependencyViewer::OnNavigateForwardClicked()
{
	if (CanNavigateForward())
	{
		NavigationHistoryIndex++;
		TSharedPtr<FIoStoreAssetInfo> Asset = NavigationHistory[NavigationHistoryIndex];
		NavigateToAsset(Asset, false);
	}
	return FReply::Handled();
}

bool SIoStoreDependencyViewer::CanNavigateBack() const
{
	return NavigationHistoryIndex > 0;
}

bool SIoStoreDependencyViewer::CanNavigateForward() const
{
	return NavigationHistoryIndex >= 0 && NavigationHistoryIndex < NavigationHistory.Num() - 1;
}

void SIoStoreDependencyViewer::NavigateToAsset(TSharedPtr<FIoStoreAssetInfo> Asset, bool bAddToHistory)
{
	if (!Asset.IsValid())
	{
		return;
	}

	if (bAddToHistory && !bIsNavigating)
	{
		if (NavigationHistoryIndex >= 0 && NavigationHistoryIndex < NavigationHistory.Num() - 1)
		{
			NavigationHistory.RemoveAt(NavigationHistoryIndex + 1, NavigationHistory.Num() - NavigationHistoryIndex - 1);
		}

		NavigationHistory.Add(Asset);
		NavigationHistoryIndex = NavigationHistory.Num() - 1;

		if (NavigationHistory.Num() > 50)
		{
			NavigationHistory.RemoveAt(0);
			NavigationHistoryIndex--;
		}
	}

	bIsNavigating = !bAddToHistory;
	AssetListView->SetSelection(Asset, ESelectInfo::Direct);
	AssetListView->RequestScrollIntoView(Asset);
	bIsNavigating = false;
}

// ============================================================================
// Async progress polling
// ============================================================================

void SIoStoreDependencyViewer::PollAsyncOperation()
{
	if (!Loader.IsValid())
		return;

	const ELoaderState StateBefore = Loader->GetState();
	FIoStoreLoader::FProgressSnapshot Snapshot = Loader->PollProgress();

	// Push the snapshot into the progress dialog (if shown)
	if (ActiveProgressDialog.IsValid())
	{
		if (!Snapshot.ProgressText.IsEmpty())
		{
			ActiveProgressDialog->SetProgressText(Snapshot.ProgressText);
		}
		for (const auto& E : Snapshot.NewErrors)
		{
			ActiveProgressDialog->AddError(E.Key, E.Value);
		}
		for (const auto& W : Snapshot.NewWarnings)
		{
			ActiveProgressDialog->AddWarning(W.Key, W.Value);
		}
		for (const auto& S : Snapshot.NewStatusMessages)
		{
			ActiveProgressDialog->AddStatusMessage(S);
		}
		ActiveProgressDialog->Refresh();
	}

	if (Snapshot.bComplete)
	{
		// Loader has transitioned to Idle inside PollProgress(). Finalize based on what it was doing.
		if (StateBefore == ELoaderState::Loading)
		{
			FinalizeAsyncLoad();
		}
		else if (StateBefore == ELoaderState::Exporting)
		{
			FinalizeAsyncExport();
		}
	}
}

void SIoStoreDependencyViewer::FinalizeAsyncLoad()
{
	if (!Loader.IsValid())
	{
		return;
	}

	const int32 AssetCount = Loader->ActiveGraph()->GetAssetCount();
	FString BuildSource = Loader->GetLoadedBuildSource();

	// The asset count cannot tell a whole build from part of one; the load stats can.
	const FContainerLoadStats LoadStats = Loader->GetContainerLoadStats();
	PartialLoadBannerText = IoStoreViewer::DescribePartialLoad(LoadStats);
	const bool bPartial = !PartialLoadBannerText.IsEmpty();
	if (bPartial)
	{
		UE_LOGF(LogIoStoreDependencyViewer, Warning, "Partial-load banner shown: %ls", *PartialLoadBannerText.Replace(TEXT("\n"), TEXT(" | ")));
	}

	// Update asset list on main thread (safe — Slate widget access)
	UpdateAssetList();

	// Failed of Attempted means nothing for a load that stopped before its summary.
	const FString PartialSummary = LoadStats.bFinished
		? FString::Printf(TEXT("%d of %d containers failed"), LoadStats.Failed, LoadStats.Attempted)
		: FString(TEXT("the container load did not finish"));

	if (ActiveProgressDialog.IsValid())
	{
		// Not every failure reaches the dialog's error list (an on-demand TOC rejected as a
		// whole is only counted), so point at the banner and the log instead.
		ActiveProgressDialog->SetProgressText(bPartial
			? FString::Printf(TEXT("PARTIAL: loaded %d assets, but %s. See the banner and the log."),
				AssetCount, *PartialSummary)
			: FString::Printf(TEXT("Complete! Loaded %d total assets."), AssetCount));
		ActiveProgressDialog->SetFinished();

		// In automation/script mode, auto-close the dialog so the next step can proceed.
		// Otherwise the dialog stays visible for the user to review errors/warnings and click OK.
		if (bAutoCloseProgressDialogs)
		{
			if (TSharedPtr<SWindow> Window = ActiveProgressDialog->GetWindow())
			{
				Window->RequestDestroyWindow();
			}
			ActiveProgressDialog.Reset();
		}
	}

	UE_LOGF(LogIoStoreDependencyViewer, Display, "Async loading complete: %d total assets/chunks", AssetCount);

	if (StatusText.IsValid())
	{
		if (AssetCount > 0)
		{
			StatusText->SetText(FText::FromString(bPartial
				? FString::Printf(TEXT("PARTIAL: %s (%d assets; %s)"),
					*BuildSource, AssetCount, *PartialSummary)
				: FString::Printf(TEXT("Loaded: %s (%d assets)"), *BuildSource, AssetCount)));
		}
		else
		{
			StatusText->SetText(LOCTEXT("LoadFailed", "Failed to load IoStore containers"));
		}
	}
}

void SIoStoreDependencyViewer::FinalizeAsyncExport()
{
	UE_LOGF(LogIoStoreDependencyViewer, Display, "Export complete: %ls", *PendingExportPath);
	if (StatusText.IsValid())
	{
		StatusText->SetText(FText::FromString(
			FString::Printf(TEXT("Export complete: %s"), *PendingExportPath)));
	}
	PendingExportPath.Empty();
}

// ============================================================================
// SelectAsset (script helper)
// ============================================================================

void SIoStoreDependencyViewer::SelectAsset(const FString& AssetName)
{
	if (!SearchBox.IsValid())
		return;

	// Script-driven selection: callers (FIoStoreScriptRunner) expect
	// FilteredAssets to be populated by the time this returns. Don't route
	// through OnSearchTextChanged — that's the user-typing path and only
	// schedules a 250ms-debounced async sweep, so the selection below would
	// see a stale list. Run the filter synchronously instead.
	if (SearchCancelFlag.IsValid())
	{
		SearchCancelFlag->store(true, std::memory_order_relaxed);
		SearchCancelFlag.Reset();
	}
	++SearchRequestEpoch;
	bSearchLaunchPending = false;

	SearchBox->SetText(FText::FromString(AssetName));
	CurrentSearchText = AssetName;
	UpdateAssetList();
	ApplyFilteredResultDisplay();

	if (FilteredAssets.Num() > 0 && AssetListView.IsValid())
	{
		AssetListView->SetSelection(FilteredAssets[0], ESelectInfo::Direct);
		AssetListView->RequestScrollIntoView(FilteredAssets[0]);
	}
}

bool SIoStoreDependencyViewer::SetGraphViewModeByName(const FString& ModeName)
{
	// Routed through the combo's own handler rather than assigning CurrentGraphViewMode, so a
	// script exercises the same rebuild path a user's click does.
	if (ModeName != TEXT("Selected Asset Dependencies")
		&& ModeName != TEXT("All Assets")
		&& ModeName != TEXT("Container Dependencies"))
	{
		return false;
	}

	OnGraphViewModeChanged(MakeShared<FString>(ModeName), ESelectInfo::Direct);
	return true;
}

bool SIoStoreDependencyViewer::SetContainerVariantByName(const FString& VariantName)
{
	// Validated explicitly: OnContainerVariantChanged treats anything that is not
	// ".uondemandtoc" as ".utoc", so an unknown name would silently select a variant instead of
	// reporting the typo.
	if (VariantName != TEXT(".utoc") && VariantName != TEXT(".uondemandtoc"))
	{
		return false;
	}

	OnContainerVariantChanged(MakeShared<FString>(VariantName), ESelectInfo::Direct);
	return true;
}

void SIoStoreDependencyViewer::ClearAssetSelection()
{
	if (AssetListView.IsValid())
	{
		// Fires OnSelectionChanged, which is what clears CurrentSelectedAsset and the panels.
		AssetListView->ClearSelection();
	}
	CurrentSelectedAsset.Reset();
}

bool SIoStoreDependencyViewer::ExportViewStateToJson(const FString& OutputPath) const
{
	TSharedRef<FJsonObject> Root = MakeShared<FJsonObject>();

	Root->SetStringField(TEXT("viewMode"), GetCurrentGraphViewModeText().ToString());
	Root->SetStringField(TEXT("containerVariant"), GetCurrentContainerVariantText().ToString());
	Root->SetBoolField(TEXT("hasSelection"), CurrentSelectedAsset.IsValid());
	Root->SetStringField(TEXT("selectedAsset"),
		CurrentSelectedAsset.IsValid() ? ResolveDisplayName(CurrentSelectedAsset) : FString());
	Root->SetNumberField(TEXT("graphNodeCount"), GraphPanel.IsValid() ? GraphPanel->GetNodeCount() : 0);
	// Distinct from graphBuildCount, which counts calls into the build dispatch whether or not a
	// graph was constructed. This one only moves when the all-assets graph is actually rebuilt.
	Root->SetNumberField(TEXT("graphRebuildCount"), GraphPanel.IsValid() ? GraphPanel->GetGraphRebuildCount() : 0);
	Root->SetNumberField(TEXT("highlightedNodeCount"), GraphPanel.IsValid() ? GraphPanel->GetHighlightedNodeCount() : 0);
	Root->SetNumberField(TEXT("graphBuildCount"), GraphBuildCount);
	Root->SetNumberField(TEXT("filteredAssetCount"), FilteredAssets.Num());
	// The banner's text, empty while it is hidden.
	Root->SetStringField(TEXT("partialLoadBanner"), PartialLoadBannerText);

	FString Json;
	TSharedRef<TJsonWriter<>> Writer = TJsonWriterFactory<>::Create(&Json);
	if (!FJsonSerializer::Serialize(Root, Writer))
	{
		return false;
	}
	return FFileHelper::SaveStringToFile(Json, *OutputPath);
}

void SIoStoreDependencyViewer::SetGraphDepth(int32 NewDepth)
{
	OnDepthChanged(FMath::Max(0, NewDepth));
}

void SIoStoreDependencyViewer::SetReferencerDepth(int32 NewDepth)
{
	OnReferencerDepthChanged(FMath::Max(0, NewDepth));
}

void SIoStoreDependencyViewer::SetMatchTags(bool bEnabled)
{
	// Drive the checkbox rather than bSearchIncludeTags directly, so the box's visible state and
	// the filter stay in step and the same refresh runs.
	if (SearchIncludeTagsCheckBox.IsValid())
	{
		SearchIncludeTagsCheckBox->SetIsChecked(bEnabled ? ECheckBoxState::Checked : ECheckBoxState::Unchecked);
	}
	bSearchIncludeTags = bEnabled;
	UpdateAssetList();
}

void SIoStoreDependencyViewer::SetAssetSearch(const FString& Text)
{
	// The asset-list filter, not the graph regex -- SetGraphSearch drives the other box. Set the
	// box so the filter runs the debounced async path a user typing would, which means callers
	// have to let it settle before reading the result.
	if (SearchBox.IsValid())
	{
		SearchBox->SetText(FText::FromString(Text));
		return;
	}
	OnSearchTextChanged(FText::FromString(Text));
}

void SIoStoreDependencyViewer::SetGraphSearch(const FString& Pattern)
{
	// Set the box as well as the filter: SetText fires OnTextChanged, so the filter still
	// runs through the same path a user typing would, and the box shows what is applied.
	if (GraphSearchBox.IsValid())
	{
		GraphSearchBox->SetText(FText::FromString(Pattern));
		return;
	}
	OnGraphSearchTextChanged(FText::FromString(Pattern));
}

void SIoStoreDependencyViewer::ZoomGraphToFit()
{
	OnZoomToFitClicked();
}

bool SIoStoreDependencyViewer::CaptureScreenshot(const FString& OutputPath)
{
	if (!FSlateApplication::IsInitialized())
	{
		UE_LOGF(LogIoStoreDependencyViewer, Error, "Screenshot: Slate is not initialised.");
		return false;
	}

	TSharedPtr<SWindow> Window = FSlateApplication::Get().FindWidgetWindow(AsShared());
	if (!Window.IsValid() || !Window->GetNativeWindow().IsValid())
	{
		UE_LOGF(LogIoStoreDependencyViewer, Error, "Screenshot: the viewer has no native window.");
		return false;
	}

	// Draw first: a script reaches here in the same tick as the state it just set, and a capture
	// of the previous frame is worse than none -- it looks like the change did nothing.
	FSlateApplication::Get().Tick();

	// Not FSlateApplication::TakeScreenshot: that goes through FSlateRenderer::
	// PrepareToTakeScreenshot, which is an empty virtual on the base class and is not overridden
	// by StandaloneRenderer (the renderer this program uses), so it always returns no pixels.
	// Capturing the OS window is the only route available here.
#if PLATFORM_WINDOWS
	TArray<FColor> Pixels;
	int32 Width = 0;
	int32 Height = 0;
	{
		HWND WindowHandle = static_cast<HWND>(Window->GetNativeWindow()->GetOSWindowHandle());
		if (WindowHandle == nullptr)
		{
			UE_LOGF(LogIoStoreDependencyViewer, Error, "Screenshot: null window handle.");
			return false;
		}

		RECT Rect;
		if (!GetClientRect(WindowHandle, &Rect) || Rect.right <= Rect.left || Rect.bottom <= Rect.top)
		{
			UE_LOGF(LogIoStoreDependencyViewer, Error, "Screenshot: the window has no client area.");
			return false;
		}

		Width = Rect.right - Rect.left;
		Height = Rect.bottom - Rect.top;

		HDC WindowDC = GetDC(WindowHandle);
		HDC MemoryDC = CreateCompatibleDC(WindowDC);
		HBITMAP Bitmap = CreateCompatibleBitmap(WindowDC, Width, Height);
		HGDIOBJ Previous = SelectObject(MemoryDC, Bitmap);

		// PW_RENDERFULLCONTENT (0x2): the window is GPU-composited, so a plain BitBlt of the
		// screen can come back blank or pick up whatever is in front of it.
		const bool bPrinted = PrintWindow(WindowHandle, MemoryDC, 0x2) != 0;

		BITMAPINFO Info = {};
		Info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
		Info.bmiHeader.biWidth = Width;
		Info.bmiHeader.biHeight = -Height;  // negative: top-down rows, matching FColor order
		Info.bmiHeader.biPlanes = 1;
		Info.bmiHeader.biBitCount = 32;
		Info.bmiHeader.biCompression = BI_RGB;

		// Deselect before reading: GetDIBits documents that the bitmap must not be selected into
		// a device context when it is called. Reading it while still selected happened to work,
		// but it is not a contract the API offers.
		SelectObject(MemoryDC, Previous);

		Pixels.SetNumUninitialized(Width * Height);
		const bool bCopied = bPrinted
			&& GetDIBits(MemoryDC, Bitmap, 0, Height, Pixels.GetData(), &Info, DIB_RGB_COLORS) != 0;

		DeleteObject(Bitmap);
		DeleteDC(MemoryDC);
		ReleaseDC(WindowHandle, WindowDC);

		if (!bCopied)
		{
			UE_LOGF(LogIoStoreDependencyViewer, Error, "Screenshot: could not copy the window pixels.");
			return false;
		}
	}

	// GDI leaves alpha at 0, which would write a fully transparent PNG.
	for (FColor& Pixel : Pixels)
	{
		Pixel.A = 255;
	}

	IImageWrapperModule& ImageWrapperModule = FModuleManager::LoadModuleChecked<IImageWrapperModule>(TEXT("ImageWrapper"));
	TSharedPtr<IImageWrapper> PngWrapper = ImageWrapperModule.CreateImageWrapper(EImageFormat::PNG);
	if (!PngWrapper.IsValid()
		|| !PngWrapper->SetRaw(Pixels.GetData(), Pixels.Num() * sizeof(FColor), Width, Height, ERGBFormat::BGRA, 8))
	{
		UE_LOGF(LogIoStoreDependencyViewer, Error, "Screenshot: could not encode the captured pixels.");
		return false;
	}

	const TArray64<uint8>& Png = PngWrapper->GetCompressed();
	if (Png.Num() == 0 || !FFileHelper::SaveArrayToFile(Png, *OutputPath))
	{
		UE_LOGF(LogIoStoreDependencyViewer, Error, "Screenshot: could not write %ls", *OutputPath);
		return false;
	}

	UE_LOGF(LogIoStoreDependencyViewer, Display, "Screenshot: wrote %dx%d to %ls", Width, Height, *OutputPath);
	return true;
#else
	// Deliberately not silently succeeding: a script asserting on a screenshot should fail here
	// rather than carry on against a file that was never written.
	UE_LOGF(LogIoStoreDependencyViewer, Error,
		"Screenshot: only implemented for Windows (StandaloneRenderer provides no Slate capture path).");
	return false;
#endif
}

#undef LOCTEXT_NAMESPACE
