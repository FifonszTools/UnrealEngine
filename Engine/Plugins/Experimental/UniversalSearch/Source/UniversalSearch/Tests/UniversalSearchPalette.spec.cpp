// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Algo/Count.h"
#include "Containers/Ticker.h"
#include "DataStorage/Features.h"
#include "Elements/Columns/TypedElementLabelColumns.h"
#include "Elements/Interfaces/TypedElementDataStorageInterface.h"
#include "Framework/Application/SlateApplication.h"
#include "Framework/Commands/InputBindingManager.h"
#include "Framework/Commands/UICommandList.h"
#include "InputCoreTypes.h"
#include "Rendering/DrawElements.h"
#include "Standard/StandardOperationSystems.h"
#include "TedsOperationColumns.h"
#include "Interfaces/IMainFrameModule.h"
#include "Modules/ModuleManager.h"
#include "Toolkits/GlobalEditorCommonCommands.h"
#include "ToolMenus.h"
#include "UI/SearchPalette.h"
#include "UniversalSearchCommands.h"
#include "UniversalSearchModule.h"
#include "UniversalSearchTestProvider.h"
#include "UObject/StrongObjectPtr.h"
#include "Widgets/SWindow.h"

namespace UE::UniversalSearch::Tests
{
	using namespace UE::Editor::DataStorage;

	BEGIN_DEFINE_SPEC(FUniversalSearchPaletteSpec,
		"VEI.UniversalSearch.Palette",
		EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

		static constexpr double MaxSecondsToWait = 60.0;

		TSharedPtr<UI::SSearchPalette> Palette;
		bool bCloseRequested = false;
		bool bActionRun = false;
		FTSTicker::FDelegateHandle PendingTicker;
		TSharedPtr<SWindow> Window;
		double PaintedTime = 0.0;
		/** CheckScrolling's state across ticks. */
		int32 Downs = 0;
		int32 Frames = 0;
		float RowHeight = 0.0f;
		TStrongObjectPtr<UUniversalSearchTestProviderFactory> TestProvider;
		TArray<RowHandle> TestRows;
		/** The user's pills, which the palette keeps between openings; off during the tests so every group is searched. */
		TSet<FName> UserPillGroups;

		/** Replaces the palette with one that only finds NumRows rows of the test's own. */
		void UseTestRows(int32 NumRows)
		{
			ICoreProvider* Storage = GetMutableDataStorageFeature<ICoreProvider>(StorageFeatureName);
			if (!TestNotNull("Data storage", Storage))
			{
				return;
			}
			static const FName TableName = TEXT("UniversalSearchPaletteSpec_Rows");
			TableHandle Table = Storage->FindTable(TableName);
			if (Table == InvalidTableHandle)
			{
				Table = Storage->RegisterTable({ FTypedElementLabelColumn::StaticStruct() }, TableName);
			}
			for (int32 Index = 0; Index < NumRows; ++Index)
			{
				const RowHandle Row = Storage->AddRow(Table);
				Storage->AddColumn(Row, FTypedElementLabelColumn{ .Label = FString::Printf(TEXT("Palette test row %d"), Index) });
				TestRows.Add(Row);
			}
			TestProvider.Reset(NewObject<UUniversalSearchTestProviderFactory>());
			TestProvider->Rows = TestRows;
			const TObjectPtr<UUniversalSearchProviderFactory> Providers[] = { TestProvider.Get() };
			Palette = SNew(UI::SSearchPalette, Providers);
		}

		/** Lays out and ticks Window's widgets, which a run without rendering never paints. */
		void PaintWindow()
		{
			FSlateApplication& App = FSlateApplication::Get();
			Window->SlatePrepass(App.GetApplicationScale());
			// As FSlateApplication sizes an autosized window, such as the menu the palette opens in.
			if (Window->IsAutosized())
			{
				Window->Resize(Window->GetDesiredSizeDesktopPixels());
				Window->SlatePrepass(App.GetApplicationScale());
			}
			FSlateWindowElementList Elements(Window);
			// A steady frame time, so the list's scroll glides the same on each run.
			constexpr float FrameTime = 1.0f / 60.0f;
			PaintedTime += FrameTime;
			Window->PaintWindow(PaintedTime, FrameTime, Elements, FWidgetStyle(), true);
		}

		/** Shows NumRows results in a window Height tall, then presses Down past the last one, checking the highlight is shown whole. */
		void CheckScrolling(int32 NumRows, float Height, const FDoneDelegate& Done, bool bAutosized = false)
		{
			UseTestRows(NumRows);
			Window = SNew(SWindow)
				.ClientSize(FVector2f(700.0f, Height))
				.SizingRule(bAutosized ? ESizingRule::Autosized : ESizingRule::FixedSize)
				.CreateTitleBar(false)
				[
					Palette.ToSharedRef()
				];
			FSlateApplication::Get().AddWindow(Window.ToSharedRef());
			Search(TEXT("row"), FDoneDelegate::CreateLambda([this, Done, NumRows]()
				{
					const int32 NumResults = Palette->GetResultsForTesting().Num();
					if (!TestEqual("Results", NumResults, NumRows))
					{
						Done.Execute();
						return;
					}
					PaintWindow();
					PaintWindow();
					// Down, then up to MaxFrames for the list to settle, as its scroll can take more than one pass; once past the end, which
					// stays on the last result.
					const int32 NumDowns = NumResults;
					Downs = 0;
					Frames = 0;
					RowHeight = 0.0f;
					PendingTicker = FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateLambda(
						[this, Done, NumDowns](float)
						{
							constexpr int32 MaxFrames = 30;
							PaintWindow();
							if (Frames == 0)
							{
								Palette->HandleKeyForTesting(EKeys::Down);
								++Downs;
								++Frames;
								return true;
							}
							const RowHandle Highlighted = Palette->GetHighlightedResultForTesting();
							if (!Palette->IsResultShownForTesting(Highlighted))
							{
								if (++Frames <= MaxFrames)
								{
									return true;
								}
								AddError(FString::Printf(TEXT("Result %d of %d isn't shown whole %d frames after Down."),
									Palette->GetResultsForTesting().IndexOfByKey(Highlighted), Palette->GetResultsForTesting().Num(), MaxFrames));
								Done.Execute();
								return false;
							}
							// Rows of one height, so the palette scrolls by whole rows.
							const float Height = Palette->GetResultHeightForTesting(Highlighted);
							RowHeight = RowHeight > 0.0f ? RowHeight : Height;
							if (!FMath::IsNearlyEqual(Height, RowHeight, 0.01f))
							{
								AddError(FString::Printf(TEXT("Result %d is %.2f tall, not %.2f as the others."),
									Palette->GetResultsForTesting().IndexOfByKey(Highlighted), Height, RowHeight));
							}
							Frames = 0;
							if (Downs < NumDowns)
							{
								return true;
							}
							TestTrue("Last result highlighted", Highlighted == Palette->GetResultsForTesting().Last());
							TestFalse("Scrolled", Palette->IsResultShownForTesting(Palette->GetResultsForTesting()[0]));
							Done.Execute();
							return false;
						}));
				}));
		}

		/** Searches for Text and calls Done once the search finished. */
		void Search(const FString& Text, const FDoneDelegate& Done)
		{
			Palette->SetSearchTextForTesting(FText::FromString(Text));
			PendingTicker = FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateLambda(
				[this, Done, Start = FPlatformTime::Seconds()](float)
				{
					const double Elapsed = FPlatformTime::Seconds() - Start;
					if (!Palette->IsSearchingForTesting() || Elapsed > MaxSecondsToWait)
					{
						AddInfo(FString::Printf(TEXT("Search took %.2fs"), Elapsed));
						TestFalse("Search finished", Palette->IsSearchingForTesting());
						Palette->UpdateForTesting();
						Done.Execute();
						return false;
					}
					return true;
				}));
		}

	END_DEFINE_SPEC(FUniversalSearchPaletteSpec)

	void FUniversalSearchPaletteSpec::Define()
	{
		BeforeEach([this]()
			{
				bCloseRequested = false;
				bActionRun = false;
				UserPillGroups = UI::SSearchPalette::SwapPillGroupsForTesting({});
				const FUniversalSearchModule& Module = FModuleManager::GetModuleChecked<FUniversalSearchModule>(TEXT("UniversalSearch"));
				USearchProviderContainer* Container = Module.GetProvidersForTesting();
				TestNotNull("Providers", Container);
				// Without providers the palette still opens, so the tests fail rather than crash.
				Palette = SNew(UI::SSearchPalette, Container ? TConstArrayView<TObjectPtr<UUniversalSearchProviderFactory>>(Container->GetProviders())
						: TConstArrayView<TObjectPtr<UUniversalSearchProviderFactory>>())
					.OnRequestClose_Lambda([this]() { bCloseRequested = true; })
					.OnActionRun_Lambda([this]() { bActionRun = true; });
			});

		AfterEach([this]()
			{
				FTSTicker::RemoveTicker(PendingTicker);
				if (Window)
				{
					Window->RequestDestroyWindow();
					Window.Reset();
				}
				Palette.Reset();
				TestProvider.Reset();
				if (ICoreProvider* Storage = GetMutableDataStorageFeature<ICoreProvider>(StorageFeatureName))
				{
					Storage->BatchRemoveRows(TestRows);
				}
				TestRows.Reset();
				UI::SSearchPalette::SwapPillGroupsForTesting(MoveTemp(UserPillGroups));
			});

		// verse::entity is /Verse.org/SceneGraph/entity
		LatentIt("Highlights the first result and lists its actions, default first", [this](const FDoneDelegate& Done)
			{
				Search(TEXT("entity"), FDoneDelegate::CreateLambda([this, Done]()
					{
						const TConstArrayView<RowHandle> Results = Palette->GetResultsForTesting();
						if (TestTrue("Results", !Results.IsEmpty()))
						{
							TestTrue("First result highlighted", Palette->GetHighlightedResultForTesting() == Results[0]);
							const TArray<UI::ResultActions::FEntry> Actions = Palette->GetActionsForTesting();
							if (TestTrue("Actions", !Actions.IsEmpty()))
							{
								const int32 NumDefaults = Algo::CountIf(Actions, [](const UI::ResultActions::FEntry& Entry) { return Entry.bIsDefault; });
								TestTrue("At most one default", NumDefaults <= 1);
								if (NumDefaults == 1)
								{
									TestTrue("Default first", Actions[0].bIsDefault);
								}
							}
						}
						Done.Execute();
					}));
			});

		// The palette's full height shows about ten results.
		LatentIt("Scrolls the highlighted result into view", [this](const FDoneDelegate& Done)
			{
				CheckScrolling(40, 600.0f, Done);
			});

		LatentIt("Scrolls the last result into view", [this](const FDoneDelegate& Done)
			{
				CheckScrolling(12, 600.0f, Done);
			});

		LatentIt("Scrolls the last result into view in a window sized to the palette", [this](const FDoneDelegate& Done)
			{
				CheckScrolling(12, 100.0f, Done, /*bAutosized*/ true);
			});

		// A state of the sandbox's VerseContent: the Verse Class Editor and its source can both open it.
		LatentIt("Lists each way to open a Verse class with a choice", [this](const FDoneDelegate& Done)
			{
				// A second way to open anything, whatever class editors the project has. Last, after the Code Editor, so it never
				// takes over a real Open while the test runs.
				ICoreProvider* Storage = GetMutableDataStorageFeature<ICoreProvider>(StorageFeatureName);
				UOpenOperationSystem* Open = Storage ? Storage->FindFactory<UOpenOperationSystem>() : nullptr;
				if (!TestNotNull("Open operation system", Open))
				{
					Done.Execute();
					return;
				}
				const RowHandle TestEditor = Open->AddOperation(TEXT("PaletteSpecOpen"),
					[](ICoreProvider&, RowHandle) { return TOptional<Operations::FResult>(Operations::FResult{}); },
					[](ICoreProvider&, RowHandle) { return true; },
					[](const ICoreProvider&, RowHandle) { return true; },
					UOperationSystem::DefaultPriority - 3);
				Storage->AddColumn(TestEditor, Operations::FLabelColumn{ .Value = INVTEXT("Test Editor") });
				TestRows.Add(TestEditor);

				Search(TEXT("foot_type_movement"), FDoneDelegate::CreateLambda([this, Done]()
					{
						if (Palette->GetResultsForTesting().IsEmpty())
						{
							AddInfo(TEXT("The project has no foot_type_movement."));
							Done.Execute();
							return;
						}
						TArray<FString> Labels;
						TArray<FString> Defaults;
						for (const UI::ResultActions::FEntry& Entry : Palette->GetActionsForTesting())
						{
							Labels.Add(Entry.Label.BuildSourceString());
							if (Entry.bIsDefault)
							{
								Defaults.Add(Labels.Last());
							}
							TestEqual(*FString::Printf(TEXT("%s runs one operation"), *Labels.Last()),
								Entry.Operation != InvalidRowHandle, Labels.Last().StartsWith(TEXT("Open in ")));
						}
						TestTrue(*FString::Printf(TEXT("Open in Code Editor in [%s]"), *FString::Join(Labels, TEXT(", "))),
							Labels.Contains(TEXT("Open in Code Editor")));
						TestTrue("Open in Test Editor", Labels.Contains(TEXT("Open in Test Editor")));
						TestFalse("The choices replace Open", Labels.Contains(TEXT("Open")));
						if (TestEqual(*FString::Printf(TEXT("One default in [%s]"), *FString::Join(Defaults, TEXT(", "))), Defaults.Num(), 1))
						{
							TestTrue("The default is a choice", Defaults[0].StartsWith(TEXT("Open in ")));
						}
						Done.Execute();
					}));
			});

		LatentIt("Moves the highlight with Up and Down, clamped to the list", [this](const FDoneDelegate& Done)
			{
				Search(TEXT("entity"), FDoneDelegate::CreateLambda([this, Done]()
					{
						const TArray<RowHandle> Results(Palette->GetResultsForTesting());
						if (TestTrue("At least two results", Results.Num() >= 2))
						{
							TestTrue("Down handled", Palette->HandleKeyForTesting(EKeys::Down));
							TestTrue("Second highlighted", Palette->GetHighlightedResultForTesting() == Results[1]);
							Palette->HandleKeyForTesting(EKeys::Up);
							Palette->HandleKeyForTesting(EKeys::Up);
							TestTrue("Clamped to the first", Palette->GetHighlightedResultForTesting() == Results[0]);
						}
						Done.Execute();
					}));
			});

		LatentIt("Moves into the actions with Tab and back with Shift+Tab", [this](const FDoneDelegate& Done)
			{
				Search(TEXT("entity"), FDoneDelegate::CreateLambda([this, Done]()
					{
						if (TestTrue("Actions", !Palette->GetActionsForTesting().IsEmpty()))
						{
							const RowHandle Highlighted = Palette->GetHighlightedResultForTesting();
							Palette->HandleKeyForTesting(EKeys::Tab);
							TestTrue("Actions focused", Palette->AreActionsFocusedForTesting());
							Palette->HandleKeyForTesting(EKeys::Down);
							TestTrue("Result unchanged while in the actions", Palette->GetHighlightedResultForTesting() == Highlighted);
							Palette->HandleKeyForTesting(EKeys::Tab, /*bShift*/ true);
							TestFalse("Results focused", Palette->AreActionsFocusedForTesting());
						}
						Done.Execute();
					}));
			});

		LatentIt("Clears the results when the text is cleared", [this](const FDoneDelegate& Done)
			{
				Search(TEXT("entity"), FDoneDelegate::CreateLambda([this, Done]()
					{
						Palette->SetSearchTextForTesting(FText::GetEmpty());
						Palette->UpdateForTesting();
						TestTrue("No results", Palette->GetResultsForTesting().IsEmpty());
						TestTrue("No actions", Palette->GetActionsForTesting().IsEmpty());
						TestTrue("Nothing highlighted", Palette->GetHighlightedResultForTesting() == InvalidRowHandle);
						Done.Execute();
					}));
			});

		It("Closes on Escape", [this]()
			{
				TestTrue("Escape handled", Palette->HandleKeyForTesting(EKeys::Escape));
				TestTrue("Close requested", bCloseRequested);
				// The status bar field keeps its text unless an action ran.
				TestFalse("No action run", bActionRun);
				TestFalse("Other keys pass through", Palette->HandleKeyForTesting(EKeys::A));
			});

		It("Adds a Search button to the editor's title bar", [this]()
			{
				// MainFrame places the title bar after the main menu.
				UToolMenu* TitleBar = UToolMenus::Get()->FindMenu(TEXT("MainFrame.TitleBar"));
				const FToolMenuSection* Section = TitleBar ? TitleBar->FindSection(NAME_None) : nullptr;
				TestNotNull("Search button", Section ? Section->FindEntry(TEXT("UniversalSearchButton")) : nullptr);
			});

		It("Runs nothing on Enter without a result", [this]()
			{
				TestTrue("Enter handled", Palette->HandleKeyForTesting(EKeys::Enter));
				TestFalse("No action run", bActionRun);
				TestFalse("Stays open", bCloseRequested);
			});

		It("Has no default key and handles its key in the main frame's commands", [this]()
			{
				const TSharedPtr<FUICommandInfo> OpenSearch = FUniversalSearchCommands::Get().OpenSearch;
				TestFalse("No default key", OpenSearch->GetDefaultChord(EMultipleKeyBindingIndex::Primary).IsValidChord());
				TestTrue("Mapped in the main frame's commands",
					IMainFrameModule::Get().GetMainFrameCommandBindings()->IsActionMapped(OpenSearch));
			});

		// The plugin's Config/EditorSettings.ini gives these keys. A user's own bindings would win over them.
		It("Takes Ctrl+P from Open Asset through the plugin's config", [this]()
			{
				FInputChord OpenAssetKey;
				FInputChord OpenSearchKey;
				TestTrue("Open Asset bound by the plugin", FInputBindingManager::Get().GetUserDefinedChord(FGlobalEditorCommonCommands::Get().GetContextName(),
					FGlobalEditorCommonCommands::Get().SummonOpenAssetDialog->GetCommandName(), EMultipleKeyBindingIndex::Primary, OpenAssetKey));
				TestFalse("Open Asset has no primary key", OpenAssetKey.IsValidChord());
				TestTrue("Universal Search bound by the plugin", FInputBindingManager::Get().GetUserDefinedChord(FUniversalSearchCommands::Get().GetContextName(),
					FUniversalSearchCommands::Get().OpenSearch->GetCommandName(), EMultipleKeyBindingIndex::Primary, OpenSearchKey));
				// The Needs checks, as Mac swaps Control and Command when it loads a chord.
				TestTrue("Universal Search on Ctrl+P", OpenSearchKey.Key == EKeys::P && OpenSearchKey.NeedsControl()
					&& !OpenSearchKey.NeedsCommand() && !OpenSearchKey.NeedsAlt() && !OpenSearchKey.NeedsShift());
			});

		It("Gets Ctrl+P past an asset editor's commands once Open Asset gives the key up", [this]()
			{
				const TSharedPtr<FUICommandInfo> OpenAsset = FGlobalEditorCommonCommands::Get().SummonOpenAssetDialog;
				const TSharedPtr<FUICommandInfo> OpenSearch = FUniversalSearchCommands::Get().OpenSearch;
				const FInputChord OldOpenAssetKey = *OpenAsset->GetActiveChord(EMultipleKeyBindingIndex::Primary);
				const FInputChord OldOpenSearchKey = *OpenSearch->GetActiveChord(EMultipleKeyBindingIndex::Primary);

				// What a project's [ProjectDefinedChords] does at startup.
				OpenAsset->SetActiveChord(FInputChord(), EMultipleKeyBindingIndex::Primary);
				OpenSearch->SetActiveChord(FInputChord(EModifierKey::Control, EKeys::P), EMultipleKeyBindingIndex::Primary);

				const FKeyEvent CtrlP(EKeys::P, FModifierKeysState(false, false, true, false, false, false, false, false, false), 0, false, 0, 0);

				TSharedRef<FUICommandList> AssetEditorCommands = MakeShared<FUICommandList>();
				FGlobalEditorCommonCommands::MapActions(AssetEditorCommands);
				TestFalse("Passed on by the asset editor", AssetEditorCommands->ProcessCommandBindings(CtrlP));

				bool bSearchRun = false;
				const TSharedRef<FUICommandList> FallbackCommands = MakeShared<FUICommandList>();
				FallbackCommands->MapAction(OpenSearch, FExecuteAction::CreateLambda([&bSearchRun]() { bSearchRun = true; }));
				TestTrue("Handled by the search command", FallbackCommands->ProcessCommandBindings(CtrlP));
				TestTrue("Search run", bSearchRun);

				OpenAsset->SetActiveChord(OldOpenAssetKey, EMultipleKeyBindingIndex::Primary);
				OpenSearch->SetActiveChord(OldOpenSearchKey, EMultipleKeyBindingIndex::Primary);
			});
	}
}

#endif // WITH_AUTOMATION_TESTS
