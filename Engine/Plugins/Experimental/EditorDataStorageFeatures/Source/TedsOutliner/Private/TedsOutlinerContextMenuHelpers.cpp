// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "TedsOutlinerContextMenuHelpers.h"

#include "Algo/AllOf.h"
#include "ToolMenus.h"
#include "Editor.h"
#include "EditorActorFolders.h"
#include "LevelEditor.h"
#include "Modules/ModuleManager.h"
#include "SceneOutlinerFwd.h"
#include "SSceneOutliner.h"
#include "Selection.h"
#include "TedsOutlinerFolderHelpers.h"
#include "TedsOutlinerHelpers.h"
#include "TedsOutlinerItem.h"
#include "TedsOutlinerMode.h"
#include "TedsOutlinerModule.h"
#include "TedsQueryNode.h"
#include "TedsRowFilterNode.h"
#include "TedsRowMergeNode.h"
#include "TedsRowQueryResultsNode.h"
#include "TedsRowSortNode.h"
#include "UnrealEdGlobals.h"
#include "ActorFolders/ActorFolderColumns.h"
#include "Context/TedsPickerContextUtil.h"
#include "Editor/UnrealEdEngine.h"
#include "Elements/Columns/TypedElementCompatibilityColumns.h"
#include "Elements/Columns/TypedElementFolderColumns.h"
#include "Elements/Columns/TypedElementLabelColumns.h"
#include "Elements/Columns/TypedElementUIColumns.h"
#include "Elements/Interfaces/TypedElementDataStorageCompatibilityInterface.h"
#include "Elements/Interfaces/TypedElementDataStorageInterface.h"
#include "Columns/TedsOutlinerColumns.h"
#include "Elements/Framework/TypedElementMetaData.h"
#include "Factories/TedsEditorHierarchyFactory.h"
#include "Widgets/OutlinerLabelWidget.h"
#include "Widgets/SEverythingPicker.h"
#include "Framework/Application/SlateApplication.h"
#include "ScopedTransaction.h"
#include "ActorDesc/TedsActorDescColumns.h"
#include "Columns/TedsActorWorldPartitionColumns.h"
#include "HAL/PlatformApplicationMisc.h"
#include "TedsActorTableNames.h"
#include "TedsRowArrayNode.h"
#include "ActorFolders/TedsActorFolderUtils.h"
#include "ActorFolders/TypedElements/ActorFolderTypedElementSupport.h"
#include "DragAndDrop/DropOperationSystem.h"
#include "DragAndDrop/Widgets/WidgetDropHandler.h"
#include "Misc/ScopeExit.h"
#include "TedsOperationInput.h"
#include "WorldPartition/WorldPartition.h"
#include "WorldPartition/WorldPartitionActorDescInstance.h"
#include "WorldPartition/ActorDescContainerInstance.h"

#define LOCTEXT_NAMESPACE "TedsOutlinerContextMenuHelpers"

namespace UE::Editor::Outliner::Helpers
{
	using namespace UE::Editor::DataStorage;

	namespace Private
	{
		static RowHandle GetRow(const FSceneOutlinerTreeItemPtr& Item)
		{
			if (Item.IsValid())
			{
				if (const FTedsOutlinerTreeItem* TedsItem = Item->CastTo<FTedsOutlinerTreeItem>())
				{
					return TedsItem->GetRowHandle();
				}
			}
			return InvalidRowHandle;
		}

		struct FTedsSelection
		{
			explicit FTedsSelection(const TArray<FSceneOutlinerTreeItemPtr>& InItems)
				: Items(InItems)
			{
			}

			int32 Num() const
			{
				return Items.Num();
			}

			// Raw item access for loops that don't need TEDS filtering (e.g. root-object computation).
			const TArray<FSceneOutlinerTreeItemPtr>& GetItems() const
			{
				return Items;
			}

			int32 Count(TFunctionRef<bool(RowHandle)> Predicate) const
			{
				int32 NumMatching = 0;
				for (const FSceneOutlinerTreeItemPtr& Item : Items)
				{
					if (const RowHandle Row = GetRow(Item); Row != InvalidRowHandle && Predicate(Row))
					{
						++NumMatching;
					}
				}
				return NumMatching;
			}

			void ForEach(TFunctionRef<bool(RowHandle)> Predicate, TFunctionRef<void(RowHandle, const FSceneOutlinerTreeItemPtr&)> Func) const
			{
				for (const FSceneOutlinerTreeItemPtr& Item : Items)
				{
					if (const RowHandle Row = GetRow(Item); Row != InvalidRowHandle && Predicate(Row))
					{
						Func(Row, Item);
					}
				}
			}

		private:
			const TArray<FSceneOutlinerTreeItemPtr>& Items;
		};

		// Adds a "Select" submenu with Immediate Children / All Descendants actions
		static void AddSelectSubMenu(FToolMenuSection& Section, TArray<FSceneOutlinerTreeItemPtr> Items, TWeakPtr<SSceneOutliner> WeakOutliner,
			bool bKeepRootSelected)
		{
			const bool bAnyItemHasChildren = Items.ContainsByPredicate([](const FSceneOutlinerTreeItemPtr& Item)
				{
					return Item.IsValid() && !Item->GetChildren().IsEmpty();
				});
			if (bAnyItemHasChildren)
			{
				Section.AddSubMenu(
					"SelectSubMenu",
					LOCTEXT("SelectSubmenu", "Select"),
					LOCTEXT("SelectSubmenu_Tooltip", "Select the contents of the current selection"),
					FNewToolMenuDelegate::CreateLambda([Items, WeakOutliner, bKeepRootSelected](UToolMenu* InSubMenu)
						{
							FToolMenuSection& SubSection = InSubMenu->AddSection("Section");
							// Select Immediate Children
							SubSection.AddMenuEntry(
							"AddChildrenToSelection",
								LOCTEXT("AddChildrenToSelection", "Immediate Children"),
								LOCTEXT("AddChildrenToSelection_ToolTip", "Select all immediate children of the current selection"),
								FSlateIcon(FAppStyle::GetAppStyleSetName(), TEXT("LevelEditor.SelectImmediateChildren")),
								FExecuteAction::CreateLambda([Items, WeakOutliner, bKeepRootSelected]()
									{
										if (ICoreProvider* Storage = GetMutableDataStorageFeature<ICoreProvider>(StorageFeatureName))
										{
											if (TSharedPtr<SSceneOutliner> OutlinerPinned = WeakOutliner.Pin())
											{
												Helpers::SelectDescendants(*Storage, *OutlinerPinned, Items,
													/*bSelectImmediateChildrenOnly*/ true, bKeepRootSelected);
											}
										}
									}));

							// Select All Descendants
							SubSection.AddMenuEntry(
								"AddDescendantsToSelection",
								LOCTEXT("AddDescendantsToSelection", "All Descendants"),
								LOCTEXT("AddDescendantsToSelection_ToolTip", "Select all descendants of the current selection"),
								FSlateIcon(FAppStyle::GetAppStyleSetName(), TEXT("LevelEditor.SelectAllDescendants")),
								FExecuteAction::CreateLambda([Items, WeakOutliner, bKeepRootSelected]()
									{
										if (ICoreProvider* Storage = GetMutableDataStorageFeature<ICoreProvider>(StorageFeatureName))
										{
											if (TSharedPtr<SSceneOutliner> OutlinerPinned = WeakOutliner.Pin())
											{
												Helpers::SelectDescendants(*Storage, *OutlinerPinned, Items,
													/*bSelectImmediateChildrenOnly*/ false, bKeepRootSelected);
											}
										}
									}));
						}));
			}
		}

		namespace Folder
		{

			static void AddHierarchySection(
				UToolMenu* InMenu,
				const FTedsSelection& Selection,
				ICoreProvider& Storage,
				TWeakPtr<SSceneOutliner> WeakOutliner,
				TWeakObjectPtr<UWorld> World)
			{
				FToolMenuSection& Section = InMenu->FindOrAddSection("Section");
				Section.Label = LOCTEXT("HierarchySectionName", "Hierarchy");

				auto IsFolderRow = [&Storage](RowHandle Row)
					{
						return Storage.HasColumns<FFolderTag>(Row);
					};

				const int32 NumFolders = Selection.Count(IsFolderRow);
				const bool bSingleFolderSelected = (Selection.Num() == 1) && (NumFolders == 1);
				const bool bAllAreFolders = (Selection.Num() > 0) && (NumFolders == Selection.Num());

				if (bSingleFolderSelected)
				{
					FSceneOutlinerTreeItemPtr SelectedFolder;
					Selection.ForEach(IsFolderRow, [&SelectedFolder](RowHandle, const FSceneOutlinerTreeItemPtr& Item)
						{
							SelectedFolder = Item;
						});

					const FSlateIcon NewFolderIcon(FAppStyle::GetAppStyleSetName(), "SceneOutliner.NewFolderIcon");

					// Create Sub Folder
					if (Storage.HasColumns<FFolderCompatibilityColumn>(GetRow(SelectedFolder)))
					{
						Section.AddMenuEntry(
							"CreateSubFolder",
							LOCTEXT("CreateSubFolder", "Create Sub Folder"),
							FText(),
							NewFolderIcon,
							FUIAction(FExecuteAction::CreateLambda([SelectedFolder, WeakOutliner, World]()
								{
									ICoreProvider* Storage = GetMutableDataStorageFeature<ICoreProvider>(StorageFeatureName);
									if (!Storage)
									{
										return;
									}

									if (!World.IsValid())
									{
										return;
									}

									if (const TSharedPtr<SSceneOutliner> OutlinerPinned = WeakOutliner.Pin())
									{
										Helpers::CreateFolder(*Storage, *OutlinerPinned, *World, SelectedFolder);
									}
								})));
					}

					// Duplicate Hierarchy
					Section.AddMenuEntry(
						"DuplicateFolderHierarchy",
						LOCTEXT("DuplicateFolderHierarchy", "Duplicate Hierarchy"),
						FText(),
						FSlateIcon(),
						FUIAction(
							FExecuteAction::CreateLambda([SelectedFolder, WeakOutliner, World]()
								{
									ICoreProvider* Storage = GetMutableDataStorageFeature<ICoreProvider>(StorageFeatureName);
									if (!Storage || !GEditor || !GUnrealEd)
									{
										return;
									}

									if (!World.IsValid())
									{
										return;
									}

									if (const TSharedPtr<SSceneOutliner> OutlinerPinned = WeakOutliner.Pin())
									{
										const FScopedTransaction Transaction(NSLOCTEXT("UnrealEd", "DuplicateFoldersHierarchy", "Duplicate Folders Hierarchy"));

										GEditor->SelectNone(/*bNoteSelectionChange*/ false, /*bDeselectBSPSurfs*/ true);
										Helpers::SelectDescendants(*Storage, *OutlinerPinned, { SelectedFolder }, 
											/*bSelectImmediateChildrenOnly*/ false, /*bKeepRootSelected*/ true);

										GUnrealEd->Exec(World.Get(), TEXT("DUPLICATE"));
										
										// Need to refresh the Outliner selection since the new folder rows don't apply selection on add like
										// actors (so a hierarchy of only empty folders will be unselected)
										OutlinerPinned->RefreshSelection();
									}
								}),
							FCanExecuteAction::CreateLambda([SelectedFolder]()
								{
									return GEditor != nullptr && GUnrealEd != nullptr && SelectedFolder != nullptr;
								})));
				}

				if (bAllAreFolders)
				{
					TArray<FSceneOutlinerTreeItemPtr> SelectedFolderItems;
					Selection.ForEach(IsFolderRow, [&SelectedFolderItems](RowHandle, const FSceneOutlinerTreeItemPtr& Item)
						{
							SelectedFolderItems.Add(Item);
						});

					AddSelectSubMenu(Section, SelectedFolderItems, WeakOutliner, /*bKeepRootSelected*/ false);
				}
			}

			// Offers the folders in the trees the selection is in, with the rows that hold them and the tree roots, since those hold items outside any folder
			static void GatherMoveToCandidates(const ICoreProvider& Storage, TConstArrayView<FSceneOutlinerTreeItemPtr> SelectedItems, FRowHandleArray& OutCandidates)
			{
				TSet<FSceneOutlinerTreeItemPtr> Roots;
				for (const FSceneOutlinerTreeItemPtr& Item : SelectedItems)
				{
					FSceneOutlinerTreeItemPtr Root = Item;
					while (Root.IsValid() && Root->GetParent().IsValid())
					{
						Root = Root->GetParent();
					}
					if (Root.IsValid())
					{
						Roots.Add(Root);
					}
				}

				TArray<FSceneOutlinerTreeItemPtr> Pending = Roots.Array();
				for (const FSceneOutlinerTreeItemPtr& Root : Pending)
				{
					OutCandidates.Add(GetRow(Root));
				}
				while (!Pending.IsEmpty())
				{
					const FSceneOutlinerTreeItemPtr Item = Pending.Pop(EAllowShrinking::No);
					bool bHoldsFolder = false;
					for (const TWeakPtr<ISceneOutlinerTreeItem>& Child : Item->GetChildren())
					{
						if (FSceneOutlinerTreeItemPtr ChildPinned = Child.Pin())
						{
							if (const RowHandle ChildRow = GetRow(ChildPinned); ChildRow != InvalidRowHandle && Storage.HasColumns<FFolderTag>(ChildRow))
							{
								OutCandidates.Add(ChildRow);
								bHoldsFolder = true;
							}
							Pending.Add(MoveTemp(ChildPinned));
						}
					}
					if (bHoldsFolder)
					{
						OutCandidates.Add(GetRow(Item));
					}
				}
			}

			static void AddMoveToSection(
				UToolMenu* InMenu,
				const FTedsSelection& Selection,
				ICoreProvider& Storage,
				TWeakPtr<SSceneOutliner> WeakOutliner,
				TWeakObjectPtr<UWorld> World)
			{
				FRowHandleArray SelectedRows;
				Selection.ForEach([](RowHandle) { return true; }, [&SelectedRows](RowHandle Row, const FSceneOutlinerTreeItemPtr&)
					{
						SelectedRows.Add(Row);
					});
				if (SelectedRows.IsEmpty())
				{
					return;
				}

				auto GatherCandidates = [SelectedItems = Selection.GetItems(), World](FRowHandleArray& OutCandidates)
					{
						const ICoreProvider* Storage = GetDataStorageFeature<ICoreProvider>(StorageFeatureName);
						const ICompatibilityProvider* StorageCompat = GetDataStorageFeature<ICompatibilityProvider>(CompatibilityFeatureName);
						if (!Storage || !StorageCompat)
						{
							return;
						}
						if (World.IsValid())
						{
							OutCandidates.Add(StorageCompat->FindRowWithCompatibleObject(World.Get()));
						}
						GatherMoveToCandidates(*Storage, SelectedItems, OutCandidates);
					};

				// Creating an actor folder for the selection only applies when everything selected can go in one
				const bool bAllActorFolderItems = Selection.Count([&Storage](RowHandle Row)
					{
						return Storage.HasColumns<FFolderCompatibilityColumn>(Row) || Storage.IsDerivedFromTable(Row, ActorCompatibility::StandardActorTableName);
					}) == Selection.Num();
				TFunction<void(UToolMenu&)> AddEntriesAbovePicker;
				if (bAllActorFolderItems)
				{
					AddEntriesAbovePicker = [WeakOutliner, SelectedItems = Selection.GetItems(), World](UToolMenu& SubMenu)
						{
							FToolMenuSection& NewSection = SubMenu.AddSection("CreateNew");
							NewSection.AddMenuEntry(
								"CreateNew",
								LOCTEXT("CreateNew", "Create New Folder"),
								LOCTEXT("CreateNew_ToolTip", "Move to a new folder"),
								FSlateIcon(FAppStyle::GetAppStyleSetName(), "SceneOutliner.NewFolderIcon"),
								FUIAction(FExecuteAction::CreateLambda([WeakOutliner, SelectedItems, World]()
									{
										ICoreProvider* Storage = GetMutableDataStorageFeature<ICoreProvider>(StorageFeatureName);
										const TSharedPtr<SSceneOutliner> OutlinerPinned = WeakOutliner.Pin();
										if (Storage && World.IsValid() && OutlinerPinned)
										{
											Helpers::CreateFolderForSelection(*Storage, *OutlinerPinned, *World, SelectedItems);
										}
									})));
						};
				}

				FToolMenuSection& MainSection = InMenu->FindOrAddSection(
					"MainSection",
					LOCTEXT("OutlinerSectionName", "Outliner"),
					FToolMenuInsert(NAME_None, EToolMenuInsertType::Last));
				Helpers::AddMoveToSubMenu(MainSection, SelectedRows.GetRows(), MoveTemp(GatherCandidates), MoveTemp(AddEntriesAbovePicker), "MoveActorsTo");
			}

			// The candidates every selected row can be dropped on, leaving out those where nothing would change
			static FRowHandleArray FindMoveTargets(ICoreProvider& Storage, FRowHandleArrayView SelectedRows, FRowHandleArrayView CandidateRows)
			{
				FRowHandleArray Targets;
				UDropOperationSystem* DropSystem = Storage.FindFactory<UDropOperationSystem>();
				if (!DropSystem)
				{
					return Targets;
				}

				TSet<RowHandle> Visited;
				for (const RowHandle Candidate : CandidateRows)
				{
					bool bAlreadyVisited = false;
					Visited.Add(Candidate, &bAlreadyVisited);
					FRowHandleArray InputRows;
					if (bAlreadyVisited || !Storage.IsRowAvailable(Candidate)
						|| !DropSystem->CreateInputRows(InputRows, SelectedRows, Candidate, /*bAddDescription*/ false))
					{
						continue;
					}

					const bool bAllDroppable = DropSystem->Test(InputRows.GetRows()) == InputRows.Num();
					const bool bChangesNothing = Algo::AllOf(InputRows.GetRows(),
						[&Storage](RowHandle InputRow) { return Storage.HasColumns<Operations::FNoChangeTag>(InputRow); });
					if (bAllDroppable && !bChangesNothing)
					{
						Targets.Add(Candidate);
					}
					DropSystem->RemoveInputRows(InputRows.GetRows());
				}
				return Targets;
			}

			static void MoveRowsTo(ICoreProvider& Storage, FRowHandleArrayView SelectedRows, RowHandle Target)
			{
				UDropOperationSystem* DropSystem = Storage.FindFactory<UDropOperationSystem>();
				FRowHandleArray InputRows;
				if (DropSystem && DropSystem->CreateInputRows(InputRows, SelectedRows, Target, /*bAddDescription*/ true))
				{
					ON_SCOPE_EXIT{ DropSystem->RemoveInputRows(InputRows.GetRows()); };
					{
						const FScopedTransaction Transaction(LOCTEXT("MoveOutlinerItems", "Move Outliner Items"));
						DropSystem->Apply(InputRows.GetRows());
					}
					FWidgetDropHandler::ShowErrorNotifications(Storage, InputRows.GetRows());
				}
			}

			static void AddActorEditorContextSection(
				UToolMenu* InMenu,
				const FTedsSelection& Selection,
				ICoreProvider& Storage,
				TWeakPtr<SSceneOutliner> WeakOutliner,
				TWeakObjectPtr<UWorld> World)
			{
				// The current folder is an actor folder, so it means nothing unless an actor, an actor folder or the world is selected
				const bool bAnyActorItem = Selection.Count([&Storage](RowHandle Row)
					{
						return Storage.HasColumns<FFolderCompatibilityColumn>(Row) || Storage.IsDerivedFromTable(Row, ActorCompatibility::StandardActorTableName)
							|| Storage.IsInTable(Row, "Editor_World");
					}) > 0;
				if (!bAnyActorItem)
				{
					return;
				}

				FToolMenuSection& EditorContextSection = InMenu->FindOrAddSection(
					"ActorEditorContextSection",
					LOCTEXT("ActorEditorContextSectionName", "Actor Editor Context"),
					FToolMenuInsert(NAME_None, EToolMenuInsertType::Last));

				auto IsFolderRow = [&Storage](RowHandle Row)
					{
						return Storage.HasColumns<FFolderCompatibilityColumn>(Row);
					};

				const bool bSingleFolderSelected = (Selection.Num() == 1) && (Selection.Count(IsFolderRow) == 1);
				if (bSingleFolderSelected)
				{
					RowHandle SingleFolderRow = InvalidRowHandle;
					Selection.ForEach(IsFolderRow, [&SingleFolderRow](RowHandle Row, const FSceneOutlinerTreeItemPtr&)
						{
							SingleFolderRow = Row;
						});

					EditorContextSection.AddMenuEntry(
						"MakeCurrentFolder",
						LOCTEXT("MakeCurrentFolder", "Make Current Folder"),
						FText(),
						FSlateIcon(),
						FUIAction(
							FExecuteAction::CreateLambda([SingleFolderRow, World]()
								{
									if (!World.IsValid())
									{
										return;
									}

									ICoreProvider* Storage = GetMutableDataStorageFeature<ICoreProvider>(StorageFeatureName);
									if (!Storage)
									{
										return;
									}
									const FFolderCompatibilityColumn* FolderColumn = Storage->GetColumn<FFolderCompatibilityColumn>(SingleFolderRow);
									if (!FolderColumn)
									{
										return;
									}

									const FScopedTransaction Transaction(NSLOCTEXT("UnrealEd", "MakeCurrentActorFolder", "Make Current Actor Folder"));
									FActorFolders::Get().SetActorEditorContextFolder(*World, FolderColumn->Folder);
								}),
							FCanExecuteAction::CreateLambda([SingleFolderRow, World]()
								{
									if (!World.IsValid())
									{
										return false;
									}

									ICoreProvider* Storage = GetMutableDataStorageFeature<ICoreProvider>(StorageFeatureName);
									if (!Storage)
									{
										return false;
									}
									const FFolderCompatibilityColumn* FolderColumn = Storage->GetColumn<FFolderCompatibilityColumn>(SingleFolderRow);
									if (!FolderColumn)
									{
										return false;
									}

									return FActorFolders::Get().GetActorEditorContextFolder(*World) != FolderColumn->Folder;
								})));
				}

				EditorContextSection.AddMenuEntry(
					"ClearCurrentFolder",
					LOCTEXT("ClearCurrentFolder", "Clear Current Folder"),
					FText(),
					FSlateIcon(),
					FUIAction(
						FExecuteAction::CreateLambda([WeakOutliner, World]()
							{
								if (!World.IsValid())
								{
									return;
								}
								ICoreProvider* Storage = GetMutableDataStorageFeature<ICoreProvider>(StorageFeatureName);
								if (!Storage)
								{
									return;
								}
								if (TSharedPtr<SSceneOutliner> Outliner = WeakOutliner.Pin())
								{
									const FScopedTransaction Transaction(NSLOCTEXT("UnrealEd", "ClearCurrentActorFolder", "Clear Current Actor Folder"));
									FActorFolders::Get().SetActorEditorContextFolder(*World, FFolder::GetWorldRootFolder(World.Get()));
								}
							}),
						FCanExecuteAction::CreateLambda([World]()
							{
								if (!World.IsValid())
								{
									return false;
								}
								ICoreProvider* Storage = GetMutableDataStorageFeature<ICoreProvider>(StorageFeatureName);
								if (!Storage)
								{
									return false;
								}

								return !FActorFolders::Get().GetActorEditorContextFolder(*World).IsNone();
							})));
			}
		} // namespace Folder

		namespace ActorDesc
		{
			static const FWorldPartitionActorDescInstance* ResolveActorDescInstance(RowHandle Row)
			{
				using namespace UE::Editor::DataStorage;

				ICoreProvider* Storage = GetMutableDataStorageFeature<ICoreProvider>(StorageFeatureName);
				if (!Storage)
				{
					return nullptr;
				}
				if (const FWorldPartitionHandleColumn* HandleColumn = Storage->GetColumn<FWorldPartitionHandleColumn>(Row))
				{
					return *HandleColumn->Handle;
				}
				return nullptr;
			}

			static void FocusActorBoundsForRow(RowHandle Row)
			{
				if (const FWorldPartitionActorDescInstance* DescInstance = ResolveActorDescInstance(Row))
				{
					const FBox EditorBounds = DescInstance->GetEditorBounds();
					if (EditorBounds.IsValid && GEditor)
					{
						GEditor->MoveViewportCamerasToBox(EditorBounds, /*bActiveViewportOnly=*/ true, 0.5f);
					}
				}
			}

			static void CopyActorFilePathToClipboardForRow(RowHandle Row)
			{
				if (const FWorldPartitionActorDescInstance* DescInstance = ResolveActorDescInstance(Row))
				{
					FString PackageFilename;
					if (FPackageName::TryConvertLongPackageNameToFilename(
						DescInstance->GetActorPackage().ToString(),
						PackageFilename,
						FPackageName::GetAssetPackageExtension()))
					{
						FString Result = FPaths::ConvertRelativePathToFull(PackageFilename);
						FPaths::MakePlatformFilename(Result);
						FPlatformApplicationMisc::ClipboardCopy(*Result);
					}
				}
			}

			// Per-row pin info.
			// populated for rows that carry FWorldPartitionPinnedColumn (i.e. rows that support pinning).
			struct FRowPinInfo
			{
				UWorldPartition* WorldPartition = nullptr;
				FGuid Guid;
				bool bIsPinned = false;
			};

			// Resolve pin info for a row that supports pinning. Presence of FWorldPartitionPinnedColumn is the signal.
			static bool ResolveRowPinInfo(ICoreProvider& Storage, RowHandle Row, FRowPinInfo& Out)
			{
				const FWorldPartitionPinnedColumn* PinnedColumn = Storage.GetColumn<FWorldPartitionPinnedColumn>(Row);
				if (!PinnedColumn)
				{
					return false;
				}

				const FGuidColumn* GuidColumn = Storage.GetColumn<FGuidColumn>(Row);
				const FTypedElementWorldColumn* WorldColumn = Storage.GetColumn<FTypedElementWorldColumn>(Row);
				if (!GuidColumn || !WorldColumn)
				{
					return false;
				}
				UWorldPartition* WorldPartition = WorldColumn->World.IsValid() ? WorldColumn->World->GetWorldPartition() : nullptr;
				if (!WorldPartition)
				{
					return false;
				}

				Out.WorldPartition = WorldPartition;
				Out.Guid = GuidColumn->Guid;
				Out.bIsPinned = PinnedColumn->bIsPinned;
				return true;
			}

			// Mirrors FActorFolderTreeItem::CanChangeChildrenPinnedState: folder row in a partitioned, non-game world whose root is the persistent level.
			static bool IsPartitionedFolderRow(ICoreProvider& Storage, RowHandle Row, UWorld* World)
			{
				if (!World || World->IsGameWorld() || !World->IsPartitionedWorld())
				{
					return false;
				}
				const FFolderCompatibilityColumn* FolderColumn = Storage.GetColumn<FFolderCompatibilityColumn>(Row);
				if (!FolderColumn)
				{
					return false;
				}
				return FFolder::IsRootObjectPersistentLevel(FolderColumn->Folder.GetRootObject());
			}

			// Visit a root row plus every descendant via the EditorObjectHierarchy.
			static void GatherForceLoadGuids(
				RowHandle RootRow,
				ICoreProvider& Storage,
				FHierarchyHandle Hierarchy,
				TMap<UWorldPartition*, TSet<FGuid>>& OutSeen)
			{
				if (RootRow == InvalidRowHandle || !Storage.IsValidHierarchyHandle(Hierarchy))
				{
					return;
				}

				Storage.WalkDepthFirst(Hierarchy, RootRow,
					[&Storage, &OutSeen]
					(const ICoreProvider&, RowHandle, RowHandle TargetRow)
					{
						FRowPinInfo Info;
						if (!ResolveRowPinInfo(Storage, TargetRow, Info))
						{
							return;
						}
						OutSeen.FindOrAdd(Info.WorldPartition).Add(Info.Guid);
					},
					ICoreProvider::ETraversalOrder::PreOrder);
			}

			struct FForceLoadSelectionInfo
			{
				TMap<UWorldPartition*, TArray<FGuid>> GuidsByPartition;
				int32 NumSelectedItems = 0;
				int32 NumSelectedFolders = 0;
				int32 NumPinnedTopLevel = 0;  // top-level Actor/ActorDesc rows already pinned
				bool bAnyPinnable = false;    // any top-level row that is pin-capable
			};

			static FForceLoadSelectionInfo ClassifyForceLoadSelection(
				const TArray<FSceneOutlinerTreeItemPtr>& InItems,
				ICoreProvider& Storage,
				UWorld* World)
			{
				FForceLoadSelectionInfo Info;
				Info.NumSelectedItems = InItems.Num();

				// Top-level pass: counters mirror FActorBrowsingMode::FillDefaultContextBaseMenu's Context lookup.
				for (const FSceneOutlinerTreeItemPtr& Item : InItems)
				{
					if (!Item.IsValid())
					{
						continue;
					}
					const FTedsOutlinerTreeItem* TedsItem = Item->CastTo<FTedsOutlinerTreeItem>();
					if (!TedsItem)
					{
						continue;
					}
					const RowHandle Row = TedsItem->GetRowHandle();

					FRowPinInfo PinInfo;
					if (ResolveRowPinInfo(Storage, Row, PinInfo))
					{
						Info.bAnyPinnable = true;
						if (PinInfo.bIsPinned)
						{
							++Info.NumPinnedTopLevel;
						}
					}
					else if (Storage.HasColumns<FFolderCompatibilityColumn>(Row))
					{
						++Info.NumSelectedFolders;
						if (IsPartitionedFolderRow(Storage, Row, World))
						{
							Info.bAnyPinnable = true;
						}
					}
				}

				// Walk the TEDS EditorObjectHierarchy from each top-level row to collect descendants.
				TMap<UWorldPartition*, TSet<FGuid>> Seen;
				const FHierarchyHandle Hierarchy = Storage.FindHierarchyByName(UTedsEditorHierarchyFactory::EditorObjectHierarchyName);
				for (const FSceneOutlinerTreeItemPtr& Item : InItems)
				{
					if (!Item.IsValid())
					{
						continue;
					}
					const FTedsOutlinerTreeItem* TedsItem = Item->CastTo<FTedsOutlinerTreeItem>();
					if (!TedsItem)
					{
						continue;
					}
					GatherForceLoadGuids(TedsItem->GetRowHandle(), Storage, Hierarchy, Seen);
				}

				for (TPair<UWorldPartition*, TSet<FGuid>>& Pair : Seen)
				{
					Info.GuidsByPartition.Add(Pair.Key, Pair.Value.Array());
				}

				return Info;
			}
		} // namespace ActorDesc
	} // namespace Private

	static void FillFolderContextMenuSection(
		UToolMenu* InMenu,
		const Private::FTedsSelection& Selection,
		ICoreProvider& Storage,
		TWeakPtr<SSceneOutliner> WeakOutliner,
		TWeakObjectPtr<UWorld> World)
	{
		if (Selection.Num() == 0)
		{
			FToolMenuSection& Section = InMenu->FindOrAddSection("Section");
			Section.Label = LOCTEXT("HierarchySectionName", "Hierarchy");

			const FSlateIcon NewFolderIcon(FAppStyle::GetAppStyleSetName(), "SceneOutliner.NewFolderIcon");
			Section.AddMenuEntry(
				"CreateFolder",
				LOCTEXT("CreateFolder", "Create Folder"),
				LOCTEXT("CreateFolderTooltip", "Create Folder"),
				NewFolderIcon,
				FUIAction(FExecuteAction::CreateLambda([WeakOutliner, World]()
				{
					ICoreProvider* Storage = GetMutableDataStorageFeature<ICoreProvider>(StorageFeatureName);
					if (!Storage)
					{
						return;
					}
					if (!World.IsValid())
					{
						return;
					}
					if (const TSharedPtr<SSceneOutliner> OutlinerPinned = WeakOutliner.Pin())
					{
						Helpers::CreateFolder(*Storage, *OutlinerPinned, *World);
					}
				})));
			return;
		}

		Private::Folder::AddHierarchySection(InMenu, Selection, Storage, WeakOutliner, World);
		Private::Folder::AddMoveToSection(InMenu, Selection, Storage, WeakOutliner, World);
		Private::Folder::AddActorEditorContextSection(InMenu, Selection, Storage, WeakOutliner, World);
	}
	
	static void FillWorldContextMenuSection(
		UToolMenu* InMenu,
		const Private::FTedsSelection& Selection,
		ICoreProvider& Storage,
		TWeakPtr<SSceneOutliner> WeakOutliner,
		TWeakObjectPtr<UWorld> World)
	{
		if (Selection.Num() == 1)
		{
			const int32 NumWorlds = Selection.Count([&Storage](RowHandle Row)
			{
				return Storage.IsInTable(Row, "Editor_World");
			});
			if (NumWorlds != 1)
			{
				return;
			}
			
			FSceneOutlinerTreeItemPtr SelectedItem = Selection.GetItems()[0];
			
			FToolMenuSection& Section = InMenu->FindOrAddSection("Section");
			Section.Label = LOCTEXT("HierarchySectionName", "Hierarchy");
			
			const FSlateIcon NewFolderIcon(FAppStyle::GetAppStyleSetName(), "SceneOutliner.NewFolderIcon");
			Section.AddMenuEntry(
				"CreateFolder",
				LOCTEXT("CreateFolder", "Create Folder"),
				LOCTEXT("CreateFolderTooltip", "Create Folder"),
				NewFolderIcon,
				FUIAction(FExecuteAction::CreateLambda([WeakOutliner, World]()
				{
					ICoreProvider* Storage = GetMutableDataStorageFeature<ICoreProvider>(StorageFeatureName);
					if (!Storage)
					{
						return;
					}
					if (!World.IsValid())
					{
						return;
					}
					if (const TSharedPtr<SSceneOutliner> OutlinerPinned = WeakOutliner.Pin())
					{
						CreateFolder(*Storage, *OutlinerPinned, *World);
					}
				})));

			const FSlateIcon FindInContentBrowserIcon(FAppStyle::GetAppStyleSetName(), "SystemWideCommands.FindInContentBrowser");
			Section.AddMenuEntry(
				"BrowseToWorld", 
				LOCTEXT("BrowseToWorld", "Browse to Asset"), 
				FText(), 
				FindInContentBrowserIcon, 
				FUIAction(FExecuteAction::CreateLambda([World]()
					{
						if (const UWorld* WorldPtr = World.Get())
						{
							if (!WorldPtr->GetPackage()->HasAnyPackageFlags(PKG_PlayInEditor | PKG_NewlyCreated))
							{
								GEditor->SyncBrowserToObject(WorldPtr);
							}
						}
					})));
	
			// Open world settings menu entry
			const FSlateIcon WorldSettingsIcon(FAppStyle::GetAppStyleSetName(), "LevelEditor.WorldProperties.Tab");
			Section.AddMenuEntry(
				"OpenWorldSettings", 
				LOCTEXT("OpenWorldSettings", "World Settings"), 
				FText(), 
				WorldSettingsIcon, 
				FExecuteAction::CreateLambda([]()
					{
						const FLevelEditorModule& LevelEditorModule = FModuleManager::GetModuleChecked<FLevelEditorModule>( TEXT("LevelEditor") );
						LevelEditorModule.GetLevelEditorTabManager()->TryInvokeTab(FName("WorldSettingsTab"));
					}));

			// Cleanup Folders menu entry
			ULevel* Level = World.IsValid() ? World->PersistentLevel.Get() : nullptr;
			FSceneOutlinerMenuHelper::AddMenuEntryCleanupFolders(Section, Level);

			Private::AddSelectSubMenu(Section, { SelectedItem }, WeakOutliner, true);
		}
	}

	static void FillSourceControlContextMenuSection(
		UToolMenu* InMenu,
		const Private::FTedsSelection& Selection,
		TWeakPtr<SSceneOutliner> WeakOutliner)
	{
		if (Selection.Num() == 0)
		{
			return;
		}

		const TSharedPtr<SSceneOutliner> OutlinerPinned = WeakOutliner.Pin();
		if (!OutlinerPinned)
		{
			return;
		}

		OutlinerPinned->AddSourceControlMenuOptions(InMenu);

		// Fold the Revision Control entry into the Outliner section so it sits alongside Force Load instead of in its own unlabeled section (For parity with the actor outliner).
		if (FToolMenuSection* SccSection = InMenu->FindSection("AssetContextSourceControl"))
		{
			FToolMenuSection& MainSection = InMenu->FindOrAddSection(
				"MainSection",
				LOCTEXT("OutlinerSectionName", "Outliner"),
				FToolMenuInsert(NAME_None, EToolMenuInsertType::Last));
			for (const FToolMenuEntry& Block : SccSection->Blocks)
			{
				MainSection.AddEntry(Block);
			}
			InMenu->RemoveSection("AssetContextSourceControl");
		}
	}

	static void FillActorDescContextMenuSection(
		UToolMenu* InMenu,
		const Private::FTedsSelection& Selection,
		ICoreProvider& Storage,
		TWeakPtr<SSceneOutliner> WeakOutliner,
		TWeakObjectPtr<UWorld> World)
	{
		if (Selection.Num() == 0)
		{
			return;
		}

		const int32 NumActorDescs = Selection.Count([&Storage](RowHandle Row)
			{
				return Storage.HasColumns<FActorDescTag>(Row);
			});

		// Single-select per-instance entries: gate to one ActorDesc to mirror FActorDescTreeItem::GenerateContextMenu.
		if (Selection.Num() == 1 && NumActorDescs == 1)
		{
			FSceneOutlinerTreeItemPtr SelectedItem = Selection.GetItems()[0];

			FToolMenuSection& Section = InMenu->FindOrAddSection("Section");
			Section.AddMenuEntry(
				"FocusActorBounds",
				LOCTEXT("FocusActorBounds", "Focus Actor Bounds"),
				FText(),
				FSlateIcon(),
				FUIAction(FExecuteAction::CreateLambda([SelectedItem]()
					{
						Private::ActorDesc::FocusActorBoundsForRow(Private::GetRow(SelectedItem));
					})));

			Section.AddMenuEntry(
				"CopyActorFilePath",
				LOCTEXT("CopyActorFilePath", "Copy Actor File Path"),
				LOCTEXT("CopyActorFilePathTooltip", "Copy the file path where this actor is saved"),
				FSlateIcon(FAppStyle::GetAppStyleSetName(), "GenericCommands.Copy"),
				FUIAction(FExecuteAction::CreateLambda([SelectedItem]()
					{
						Private::ActorDesc::CopyActorFilePathToClipboardForRow(Private::GetRow(SelectedItem));
					})));
		}

		// Force Load / Release Force Load: partitioned-world only, mirrors ActorBrowsingMode.cpp:781-811.
		if (World.IsValid() && World->IsPartitionedWorld())
		{
			// Capture the top-level selection so the lambdas can re-walk children at execute/can-execute time.
			const TArray<FSceneOutlinerTreeItemPtr> SelectedItems = Selection.GetItems();

			FToolMenuSection& MainSection = InMenu->FindOrAddSection(
				"MainSection",
				LOCTEXT("OutlinerSectionName", "Outliner"),
				FToolMenuInsert(NAME_None, EToolMenuInsertType::Last));

			MainSection.AddMenuEntry(
				"ForceLoadItems",
				LOCTEXT("ForceLoad", "Force Load"),
				LOCTEXT("ForceLoadTooltip", "Keep the selected items loaded in the editor even when they don't overlap a loaded World Partition region"),
				FSlateIcon(),
				FUIAction(
					FExecuteAction::CreateLambda([SelectedItems, WeakOutliner, World]()
					{
						ICoreProvider* Storage = GetMutableDataStorageFeature<ICoreProvider>(StorageFeatureName);
						if (!Storage)
						{
							return;
						}
						const Private::ActorDesc::FForceLoadSelectionInfo Info = Private::ActorDesc::ClassifyForceLoadSelection(SelectedItems, *Storage, World.Get());
						if (!GEditor)
						{
							for (const TPair<UWorldPartition*, TArray<FGuid>>& Pair : Info.GuidsByPartition)
							{
								if (Pair.Key && Pair.Value.Num() > 0)
								{
									Pair.Key->PinActors(Pair.Value);
								}
							}
							return;
						}

						// Clear current selection, pin, then re-select every freshly
						// pinned actor as a single batched selection change so the user lands on the loaded set.
						USelection* SelectedActors = GEditor->GetSelectedActors();
						SelectedActors->BeginBatchSelectOperation();
						GEditor->SelectNone(/*bNoteSelectionChange=*/false, /*bDeselectBSPSurfs=*/true);

						for (const TPair<UWorldPartition*, TArray<FGuid>>& Pair : Info.GuidsByPartition)
						{
							if (Pair.Key && Pair.Value.Num() > 0)
							{
								Pair.Key->PinActors(Pair.Value);
							}
						}

						AActor* LastPinnedActor = nullptr;

						// Resolve every pinned guid via FWorldPartitionHandle; works for actors that
						// were already loaded as well as ones PinActors just brought in.
						for (const TPair<UWorldPartition*, TArray<FGuid>>& Pair : Info.GuidsByPartition)
						{
							if (!Pair.Key)
							{
								continue;
							}
							for (const FGuid& Guid : Pair.Value)
							{
								FWorldPartitionHandle Handle(Pair.Key, Guid);
								if (!Handle.IsValid())
								{
									continue;
								}
								if (AActor* Actor = Handle->GetActor())
								{
									GEditor->SelectActor(Actor, /*bInSelected=*/true, /*bNotify=*/false);
									LastPinnedActor = Actor;
								}
							}
						}

						SelectedActors->EndBatchSelectOperation(/*bNotify=*/true);

						// Scroll into view the last Actor pinned
						if (LastPinnedActor)
						{
							if (TSharedPtr<SSceneOutliner> Outliner = WeakOutliner.Pin())
							{
								ICompatibilityProvider* CompatibilityProvider = GetMutableDataStorageFeature<ICompatibilityProvider>(CompatibilityFeatureName);
								if (!CompatibilityProvider)
								{
									return;
								}

								const RowHandle LastPinnedRow = CompatibilityProvider->FindRowWithCompatibleObject(LastPinnedActor);
								const RowHandle OutlinerRow = Storage->LookupMappedRow(MappingDomain, FMapKey(Outliner->GetOutlinerIdentifier()));

								if (const FTedsOutlinerPendingItemActionsColumn* Column = Storage->GetColumn<FTedsOutlinerPendingItemActionsColumn>(OutlinerRow))
								{
									if (Column->OnRegisterPendingItemActions && LastPinnedRow != InvalidRowHandle)
									{
										Column->OnRegisterPendingItemActions->Broadcast(LastPinnedRow, SceneOutliner::ENewItemAction::ScrollIntoView);
									}
								}
							}
						}
					}),
					FCanExecuteAction::CreateLambda([SelectedItems, World]()
					{
						ICoreProvider* Storage = GetMutableDataStorageFeature<ICoreProvider>(StorageFeatureName);
						if (!Storage)
						{
							return false;
						}
						const Private::ActorDesc::FForceLoadSelectionInfo Info = Private::ActorDesc::ClassifyForceLoadSelection(
							SelectedItems, *Storage, World.Get());
						if (!Info.bAnyPinnable)
						{
							return false;
						}
						// Enable when not every selected item is already pinned, or any folder is selected.
						return Info.NumPinnedTopLevel != Info.NumSelectedItems || Info.NumSelectedFolders > 0;
					})));

			MainSection.AddMenuEntry(
				"ReleaseForceLoadItems",
				LOCTEXT("ReleaseForceLoad", "Release Force Load"),
				LOCTEXT("ReleaseForceLoadTooltip", "Allow the World Partition system to load and unload the selected items automatically"),
				FSlateIcon(),
				FUIAction(
					FExecuteAction::CreateLambda([SelectedItems, World]()
					{
						ICoreProvider* Storage = GetMutableDataStorageFeature<ICoreProvider>(StorageFeatureName);
						if (!Storage)
						{
							return;
						}
						const Private::ActorDesc::FForceLoadSelectionInfo Info = Private::ActorDesc::ClassifyForceLoadSelection(
							SelectedItems, *Storage, World.Get());
						for (const TPair<UWorldPartition*, TArray<FGuid>>& Pair : Info.GuidsByPartition)
						{
							if (Pair.Key && Pair.Value.Num() > 0)
							{
								Pair.Key->UnpinActors(Pair.Value);
							}
						}
					}),
					FCanExecuteAction::CreateLambda([SelectedItems, World]()
					{
						ICoreProvider* Storage = GetMutableDataStorageFeature<ICoreProvider>(StorageFeatureName);
						if (!Storage)
						{
							return false;
						}
						const Private::ActorDesc::FForceLoadSelectionInfo Info = Private::ActorDesc::ClassifyForceLoadSelection(
							SelectedItems, *Storage, World.Get());
						if (!Info.bAnyPinnable)
						{
							return false;
						}
						// Enable when at least one selected item is pinned, or any folder is selected.
						return Info.NumPinnedTopLevel > 0 || Info.NumSelectedFolders > 0;
					})));
		}
	}
	
	void AddMoveToSubMenu(FToolMenuSection& Section, FRowHandleArrayView SelectedRows, TFunction<void(FRowHandleArray&)> GatherCandidates,
		TFunction<void(UToolMenu&)> AddEntriesAbovePicker, FName EntryName)
	{
		Section.AddSubMenu(
			EntryName,
			LOCTEXT("MoveActorsTo", "Move To"),
			LOCTEXT("MoveActorsTo_Tooltip", "Move selection to another folder"),
			FNewToolMenuDelegate::CreateLambda([Selected = FRowHandleArray(SelectedRows), GatherCandidates = MoveTemp(GatherCandidates),
				AddEntriesAbovePicker = MoveTemp(AddEntriesAbovePicker)](UToolMenu* InSubMenu)
				{
					using namespace UE::Editor::DataStorage::Picker;
					using namespace UE::Editor::DataStorage::QueryStack;
					using namespace UE::Editor::DataStorage::Queries;

					ICoreProvider* Storage = GetMutableDataStorageFeature<ICoreProvider>(StorageFeatureName);
					if (!Storage)
					{
						return;
					}

					if (AddEntriesAbovePicker)
					{
						AddEntriesAbovePicker(*InSubMenu);
					}

					FRowHandleArray Candidates;
					if (GatherCandidates)
					{
						GatherCandidates(Candidates);
					}
					const FRowHandleArray Targets = Private::Folder::FindMoveTargets(*Storage, Selected.GetRows(), Candidates.GetRows());
					const TSharedPtr<IRowNode> SortedNode = MakeShared<FRowSortNode>(
						*Storage, MakeShared<FRowArrayNode>(Targets), MakeShared<FOutlinerLabelWidgetSorter>());

					// Mark the label column as editable so the folder label widget renders enabled instead of greyed out.
					const TArray<TSharedPtr<FColumnMetaData>> PickerColumnMetaData = {
						MakeShared<FColumnMetaData>(FTypedElementLabelColumn::StaticStruct(), FColumnMetaData::EFlags::IsMutable)
					};

					const TSharedRef<SWidget> PickerWidget =
						SNew(SEverythingPicker)
						.MinDesiredWidth(200.f)
						.MaxDesiredHeight(400.f)
						.ShowTabLabelWhenSingle(false)
						+ SEverythingPicker::Context()
						.Label(LOCTEXT("MoveToFoldersTab", "Folders"))
						[
							SNew(SObjectReferenceContextView)
								.QueryStack(SortedNode)
								.ColumnMetaData(PickerColumnMetaData)
								.HierarchyHandle(Storage->FindHierarchyByName(UTedsEditorHierarchyFactory::EditorObjectHierarchyName))
								.SearchingEnabled(true)
								.FocusSearchBoxWhenOpened(true)
								.Columns({ FTypedElementLabelColumn::StaticStruct() })
								.OnSelectionChanged(FOnSelectionChanged::CreateLambda(
									[Selected, Targets](RowHandle Row, ESelectInfo::Type)
									{
										ICoreProvider* Storage = GetMutableDataStorageFeature<ICoreProvider>(StorageFeatureName);
										if (Storage && Targets.Contains(Row))
										{
											FSlateApplication::Get().DismissAllMenus();
											Private::Folder::MoveRowsTo(*Storage, Selected.GetRows(), Row);
										}
									}))
						];

					FToolMenuSection& PickerSection = InSubMenu->AddSection("MoveToPickerSection", LOCTEXT("ExistingFolders", "Existing:"));
					PickerSection.AddEntry(FToolMenuEntry::InitWidget("MoveToPicker", PickerWidget, FText::GetEmpty()));
				}));
	}

	void AddSelectDescendantsSubMenu(FToolMenuSection& Section, TArray<FSceneOutlinerTreeItemPtr> Items, 
		TWeakPtr<SSceneOutliner> WeakOutliner, bool bKeepRootSelected)
	{
		Private::AddSelectSubMenu(Section, MoveTemp(Items), MoveTemp(WeakOutliner), bKeepRootSelected);
	}

	void BuildTedsOutlinerContextMenu(UToolMenu* InMenu)
	{
		const UTedsOutlinerMenuContext* TedsContext = InMenu->FindContext<UTedsOutlinerMenuContext>();
		if (!TedsContext || !TedsContext->OwningSceneOutliner)
		{
			return;
		}

		ICoreProvider* Storage = GetMutableDataStorageFeature<ICoreProvider>(StorageFeatureName);
		if (!Storage)
		{
			return;
		}

		SSceneOutliner& Outliner = *TedsContext->OwningSceneOutliner;
		const TArray<FSceneOutlinerTreeItemPtr> Items = Outliner.GetTree().GetSelectedItems();
		const Private::FTedsSelection Selection(Items);
		const TWeakPtr<SSceneOutliner> WeakOutliner = StaticCastSharedRef<SSceneOutliner>(Outliner.AsShared());
		
		TWeakObjectPtr<UWorld> World;
		if (const RowHandle OutlinerRow = Storage->LookupMappedRow(MappingDomain, FMapKey(Outliner.GetOutlinerIdentifier())); 
			Storage->IsRowAvailable(OutlinerRow))
		{
			if (const FTypedElementWorldColumn* WorldColumn = Storage->GetColumn<FTypedElementWorldColumn>(OutlinerRow))
			{
				World = WorldColumn->World;
			}
		}

		FillWorldContextMenuSection(InMenu, Selection, *Storage, WeakOutliner, World);
		FillFolderContextMenuSection(InMenu, Selection, *Storage, WeakOutliner, World);
		FillActorDescContextMenuSection(InMenu, Selection, *Storage, WeakOutliner, World);
		FillSourceControlContextMenuSection(InMenu, Selection, WeakOutliner);
	}

} // namespace UE::Editor::Outliner::Helpers

#undef LOCTEXT_NAMESPACE
