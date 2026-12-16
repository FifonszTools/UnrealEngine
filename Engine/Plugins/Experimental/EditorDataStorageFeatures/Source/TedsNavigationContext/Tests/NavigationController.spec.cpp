// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Algo/Transform.h"
#include "Containers/Ticker.h"
#include "DataStorage/Features.h"
#include "DataStorage/MapKey.h"
#include "HAL/IConsoleManager.h"
#include "Elements/Interfaces/TypedElementDataStorageInterface.h"
#include "Misc/Guid.h"
#include "Templates/UniquePtr.h"
#include "TedsNavigationContextColumns.h"
#include "TedsNavigationContextController.h"
#include "TedsTypeInfo/Public/Elements/Columns/TedsTypeInfoColumns.h"

namespace UE::Editor::DataStorage::NavigationContext::Tests
{
	BEGIN_DEFINE_SPEC(FNavigationControllerSpec,
		"Editor.DataStorage.NavigationContext.NavigationController",
		EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

		/** Rows with a path column stand in for whatever the editor is actually navigating to. */
		const FName TargetTableName = TEXT("TestTable_NavigationControllerTargets");

		ICoreProvider* DataStorage = nullptr;
		TUniquePtr<FNavigationController> Controller;
		RowHandle ContextRow = InvalidRowHandle;
		TableHandle TargetTable = InvalidTableHandle;

		TArray<RowHandle> TargetRows;

		/** Navigation contexts made by a test on top of ContextRow. */
		TArray<RowHandle> ExtraContextRows;

		/** Gives ContextRow a config column and lets the test fill it in. */
		void SetConfig(TFunctionRef<void(FNavigationContextConfigColumn&)> Configure)
		{
			FNavigationContextConfigColumn Config;
			Configure(Config);
			DataStorage->AddColumn(ContextRow, MoveTemp(Config));
		}

		/** Scope rows made by a test to parent ContextRow under, removed after the test. */
		TArray<RowHandle> ScopeRows;

		/**
		 * Puts a new scope row above ContextRow (or above the scope row added before it) holding a config column the test
		 * fills in, so each call adds a scope one step further from the context.
		 */
		void SetParentScopeConfig(TFunctionRef<void(FNavigationContextConfigColumn&)> Configure)
		{
			const RowHandle Child = ScopeRows.IsEmpty() ? ContextRow : ScopeRows.Last();
			const RowHandle ScopeRow = DataStorage->AddScopeRow(TEXT("NavigationControllerSpec"));
			ScopeRows.Add(ScopeRow);
			DataStorage->SetParentScope(Child, ScopeRow);

			FNavigationContextConfigColumn Config;
			Configure(Config);
			DataStorage->SetScopeData(ScopeRow, MoveTemp(Config));
		}

		/** Adds another navigation context, removed after the test. */
		RowHandle AddContext()
		{
			const RowHandle Row = DataStorage->AddRow(DataStorage->FindTable(NavigationContextTableName));
			ExtraContextRows.Add(Row);
			return Row;
		}

		/** Frames a latent test waits for deferred work to land before giving up. */
		static constexpr int32 MaxFramesToWait = 10;

		/** Ticker used by latent tests to wait on deferred work. Removed after each test in case it didn't finish. */
		FTSTicker::FDelegateHandle PendingTicker;

		/**
		 * Targets are mapped by path across the whole editor, so every test works in its own
		 * path space to keep one test's targets from being handed to the next one.
		 */
		FGuid RunId;

		static constexpr const TCHAR* DefaultScopeBehaviorCVarName = TEXT("TEDS.NavigationContext.DefaultScopeBehavior");
		static constexpr const TCHAR* InternalScopeBehaviorCVarName = TEXT("TEDS.NavigationContext.InternalScopeBehavior");
		static constexpr const TCHAR* ExternalScopeBehaviorCVarName = TEXT("TEDS.NavigationContext.ExternalScopeBehavior");
		static constexpr const TCHAR* BreadcrumbScopeBehaviorCVarName = TEXT("TEDS.NavigationContext.BreadcrumbScopeBehavior");

		/** The values the scope behavior console variables take. */
		static constexpr int32 CVarUnset = 0;
		static constexpr int32 CVarAppend = 1;
		static constexpr int32 CVarReplace = 2;

		/** The scope behavior console variables' values before the test pinned them, restored afterwards. */
		TMap<FString, int32> SavedScopeBehaviorCVars;

		/** Set with console priority so it wins over whatever the editor session has set. */
		static void SetCVar(const TCHAR* Name, int32 Value)
		{
			if (IConsoleVariable* CVar = IConsoleManager::Get().FindConsoleVariable(Name))
			{
				CVar->Set(Value, ECVF_SetByConsole);
			}
		}

		static void SetDefaultScopeBehavior(int32 Value)
		{
			SetCVar(DefaultScopeBehaviorCVarName, Value);
		}

		/** Records the console variable's value for restoring after the test, then pins it. */
		void PinCVar(const TCHAR* Name, int32 Value)
		{
			if (IConsoleVariable* CVar = IConsoleManager::Get().FindConsoleVariable(Name))
			{
				SavedScopeBehaviorCVars.Add(Name, CVar->GetInt());
				CVar->Set(Value, ECVF_SetByConsole);
			}
		}


		FString MakePath(const TCHAR* Name) const
		{
			return FString::Printf(TEXT("/NavigationControllerSpec/%s/%s"), *RunId.ToString(EGuidFormats::Digits), Name);
		}

		RowHandle AddTargetRowForPath(const FString& Path)
		{
			const RowHandle Row = DataStorage->AddRow(TargetTable, [this, &Path](RowHandle Row)
			{
				DataStorage->AddColumn(Row, FDataStorageTypeInfoObjectPathColumn
				{
					.ObjectPath = Path
				});
			});
			TargetRows.Add(Row);
			return Row;
		}

		/** Creates a navigable target row at this test's path for Name. */
		RowHandle AddTarget(const TCHAR* Name)
		{
			return AddTargetRowForPath(MakePath(Name));
		}

		/** Creates a target row with an empty object path, which nothing maps on its own. */
		RowHandle AddUnmappedTarget()
		{
			const RowHandle Row = DataStorage->AddRow(TargetTable);
			TargetRows.Add(Row);
			return Row;
		}

		/** The target row mapped to this test's path for Name, or InvalidRowHandle if there isn't one. */
		RowHandle TargetOf(const TCHAR* Name) const
		{
			return DataStorage->LookupMappedRow(NavigationTargetMappingDomain, FMapKeyView(MakePath(Name)));
		}

		TArray<RowHandle> GetTargets(RowHandle ViewScopeRow) const
		{
			TArray<RowHandle> Result;
			if (const FNavigationViewScopeColumn* Scope = DataStorage->GetColumn<FNavigationViewScopeColumn>(ViewScopeRow))
			{
				Algo::Transform(Scope->Targets, Result, [](const FTedsRowHandle& Handle) { return Handle; });
			}
			return Result;
		}

		RowHandle GetCurrentTarget(RowHandle ViewScopeRow) const
		{
			const FNavigationViewScopeColumn* Scope = DataStorage->GetColumn<FNavigationViewScopeColumn>(ViewScopeRow);
			return Scope ? Scope->CurrentTarget : InvalidRowHandle;
		}

		int32 GetHistoryLength() const
		{
			const FNavigationHistoryColumn* History = Controller->GetHistory();
			return History ? History->HistoryLength : INDEX_NONE;
		}

		void TestTargets(const TCHAR* What, RowHandle ViewScopeRow, TConstArrayView<RowHandle> Expected)
		{
			const TArray<RowHandle> Actual = GetTargets(ViewScopeRow);
			if (TestEqual(*FString::Printf(TEXT("%s: number of targets"), What), Actual.Num(), Expected.Num()))
			{
				for (int32 Index = 0; Index < Expected.Num(); ++Index)
				{
					TestEqual(*FString::Printf(TEXT("%s: target %i"), What, Index), Actual[Index], Expected[Index]);
				}
			}
		}

		static FNavigationSubScopeItem Range(int32 Start, int32 End)
		{
			return FNavigationSubScopeItem{ .Start = Start, .End = End };
		}

		void TestSubScopes(const TCHAR* What, RowHandle ViewScopeRow, TConstArrayView<FNavigationSubScopeItem> Expected)
		{
			const FNavigationSubScopeColumn* SubScopes = DataStorage->GetColumn<FNavigationSubScopeColumn>(ViewScopeRow);
			if (Expected.IsEmpty())
			{
				TestNull(*FString::Printf(TEXT("%s: sub-scope column"), What), SubScopes);
			}
			else if (TestNotNull(*FString::Printf(TEXT("%s: sub-scope column"), What), SubScopes)
				&& TestEqual(*FString::Printf(TEXT("%s: number of sub-scopes"), What), SubScopes->Items.Num(), Expected.Num()))
			{
				for (int32 Index = 0; Index < Expected.Num(); ++Index)
				{
					TestEqual(*FString::Printf(TEXT("%s: start of sub-scope %i"), What, Index), SubScopes->Items[Index].Start, Expected[Index].Start);
					TestEqual(*FString::Printf(TEXT("%s: end of sub-scope %i"), What, Index), SubScopes->Items[Index].End, Expected[Index].End);
				}
			}
		}

		/** Navigates through four new targets, leaving the last one current. Returns them in order. */
		TArray<RowHandle> NavigateToFourTargets()
		{
			TArray<RowHandle> Result;
			for (const TCHAR* Name : { TEXT("A"), TEXT("B"), TEXT("C"), TEXT("D") })
			{
				Result.Add(AddTarget(Name));
				Controller->NavigateTo({ .TargetRow = Result.Last() });
			}
			return Result;
		}

		/** Navigates through a new target for each name, leaving the last one current. Returns them in order. */
		TArray<RowHandle> NavigateThrough(TConstArrayView<const TCHAR*> Names)
		{
			TArray<RowHandle> Result;
			for (const TCHAR* Name : Names)
			{
				Result.Add(AddTarget(Name));
				Controller->NavigateTo({ .TargetRow = Result.Last() });
			}
			return Result;
		}

	END_DEFINE_SPEC(FNavigationControllerSpec)

	void FNavigationControllerSpec::Define()
	{
		BeforeEach([this]
		{
			RunId = FGuid::NewGuid();

			// Tests assume the shipping default unless they say otherwise: keep the scope, and select or add targets within it.
			// Pinned so whatever the editor session has set can't change the results.
			PinCVar(DefaultScopeBehaviorCVarName, CVarAppend);
			PinCVar(InternalScopeBehaviorCVarName, CVarUnset);
			PinCVar(ExternalScopeBehaviorCVarName, CVarUnset);
			PinCVar(BreadcrumbScopeBehaviorCVarName, CVarUnset);

			DataStorage = GetMutableDataStorageFeature<ICoreProvider>(StorageFeatureName);
			if (!TestNotNull(TEXT("Editor data storage"), DataStorage))
			{
				return;
			}

			TargetTable = DataStorage->FindTable(TargetTableName);
			if (TargetTable == InvalidTableHandle)
			{
				TargetTable = DataStorage->RegisterTable({ FDataStorageTypeInfoObjectPathColumn::StaticStruct() }, TargetTableName);
			}

			const TableHandle ContextTable = DataStorage->FindTable(NavigationContextTableName);
			if (!TestNotEqual(TEXT("Navigation history table is registered"), ContextTable, InvalidTableHandle))
			{
				return;
			}

			ContextRow = DataStorage->AddRow(ContextTable);
			Controller = MakeUnique<FNavigationController>(DataStorage, ContextRow);
		});

		AfterEach([this]
		{
			if (PendingTicker.IsValid())
			{
				FTSTicker::RemoveTicker(PendingTicker);
				PendingTicker.Reset();
			}

			Controller.Reset();

			for (const TPair<FString, int32>& Saved : SavedScopeBehaviorCVars)
			{
				SetCVar(*Saved.Key, Saved.Value);
			}
			SavedScopeBehaviorCVars.Reset();

			if (DataStorage)
			{
				// Removing the history row takes the view scopes and view relationships it owns with it.
				if (DataStorage->IsRowAvailable(ContextRow))
				{
					DataStorage->RemoveRow(ContextRow);
				}

				for (RowHandle Row : ExtraContextRows)
				{
					if (DataStorage->IsRowAvailable(Row))
					{
						DataStorage->RemoveRow(Row);
					}
				}

				for (RowHandle Row : TargetRows)
				{
					DataStorage->RemoveRow(Row);
				}

				// Closest to the context first, so each is gone before the scope above it.
				for (RowHandle Row : ScopeRows)
				{
					if (DataStorage->IsRowAvailable(Row))
					{
						DataStorage->RemoveScopeRow(Row);
					}
				}
			}

			TargetRows.Reset();
			ExtraContextRows.Reset();
			ScopeRows.Reset();
			ContextRow = InvalidRowHandle;
			TargetTable = InvalidTableHandle;
			DataStorage = nullptr;
		});

		Describe("A controller on a fresh history row", [this]
		{
			It("Finds the history column on its row", [this]
			{
				const FNavigationHistoryColumn* History = Controller->GetHistory();
				if (TestNotNull(TEXT("History column"), History))
				{
					TestEqual(TEXT("Current view scope"), History->Current, InvalidRowHandle);
					TestEqual(TEXT("History length"), History->HistoryLength, 0);
				}
			});

			It("Has no current view scope", [this]
			{
				TestEqual(TEXT("Current view scope row"), Controller->GetCurrentViewScopeRow(), InvalidRowHandle);
				TestNull(TEXT("Current view scope"), Controller->GetCurrentViewScope());
			});

			It("Cannot move through the history", [this]
			{
				TestFalse(TEXT("Can go back"), Controller->CanGoBack());
				TestFalse(TEXT("Can go forward"), Controller->CanGoForward());
				TestEqual(TEXT("Go back"), Controller->GoBack(), InvalidRowHandle);
				TestEqual(TEXT("Go forward"), Controller->GoForward(), InvalidRowHandle);
				TestEqual(TEXT("History length"), GetHistoryLength(), 0);
			});
		});

		Describe("NavigateTo", [this]
		{
			It("Creates a view scope holding the target row itself", [this]
			{
				const RowHandle Target = AddTarget(TEXT("A"));

				const RowHandle ViewScope = Controller->NavigateTo({ .TargetRow = Target });

				TestNotEqual(TEXT("Returned view scope"), ViewScope, InvalidRowHandle);
				TestEqual(TEXT("Current view scope row"), Controller->GetCurrentViewScopeRow(), ViewScope);
				TestNotNull(TEXT("Current view scope"), Controller->GetCurrentViewScope());
				TestEqual(TEXT("History length"), GetHistoryLength(), 1);

				TestTargets(TEXT("View scope"), ViewScope, { Target });
				TestEqual(TEXT("Current target"), GetCurrentTarget(ViewScope), Target);
			});

			It("Resolves a target row from a path when no target row is given", [this]
			{
				const RowHandle Target = AddTarget(TEXT("A"));

				const RowHandle ViewScope = Controller->NavigateTo({ .TargetPath = MakePath(TEXT("A")) });

				TestNotEqual(TEXT("Returned view scope"), ViewScope, InvalidRowHandle);
				TestTargets(TEXT("View scope"), ViewScope, { Target });
				TestTrue(TEXT("Target row is still available"), DataStorage->IsRowAvailable(Target));
			});

			It("Does nothing when the requested target is already current", [this]
			{
				const RowHandle Target = AddTarget(TEXT("A"));
				const RowHandle ViewScope = Controller->NavigateTo({ .TargetRow = Target });

				TestEqual(TEXT("Repeated navigation"), Controller->NavigateTo({ .TargetRow = Target }), ViewScope);
				TestEqual(TEXT("Current view scope row"), Controller->GetCurrentViewScopeRow(), ViewScope);
				TestEqual(TEXT("History length"), GetHistoryLength(), 1);
			});

			It("Appends the new target to the right of the current one", [this]
			{
				const RowHandle A = AddTarget(TEXT("A"));
				const RowHandle B = AddTarget(TEXT("B"));

				Controller->NavigateTo({ .TargetRow = A });
				const RowHandle ViewScope = Controller->NavigateTo({ .TargetRow = B });

				TestTargets(TEXT("View scope"), ViewScope, { A, B });
				TestEqual(TEXT("Current target"), GetCurrentTarget(ViewScope), B);
				TestEqual(TEXT("History length"), GetHistoryLength(), 2);
			});

			It("Inserts the new target to the left of the current one", [this]
			{
				const RowHandle A = AddTarget(TEXT("A"));
				const RowHandle B = AddTarget(TEXT("B"));

				Controller->NavigateTo({ .TargetRow = A });
				const RowHandle ViewScope = Controller->NavigateTo({
					.TargetRow = B,
					.Direction = EViewDirection::Left
				});

				TestTargets(TEXT("View scope"), ViewScope, { B, A });
				TestEqual(TEXT("Current target"), GetCurrentTarget(ViewScope), B);
			});

			It("Drops the targets to the right of the current one when branching", [this]
			{
				const RowHandle A = AddTarget(TEXT("A"));
				const RowHandle D = AddTarget(TEXT("D"));

				Controller->NavigateTo({ .TargetRow = A });
				Controller->NavigateTo({ .TargetRow = AddTarget(TEXT("B")) });
				Controller->NavigateTo({ .TargetRow = AddTarget(TEXT("C")) });

				// Re-select A within the scope, then navigate somewhere new from there.
				Controller->NavigateTo({ .TargetRow = A });
				const RowHandle ViewScope = Controller->NavigateTo({ .TargetRow = D });

				TestTargets(TEXT("View scope"), ViewScope, { A, D });
				TestEqual(TEXT("Current target"), GetCurrentTarget(ViewScope), D);
			});

			It("Re-selecting a target in the scope keeps the target list intact", [this]
			{
				const RowHandle A = AddTarget(TEXT("A"));
				const RowHandle B = AddTarget(TEXT("B"));

				Controller->NavigateTo({ .TargetRow = A });
				Controller->NavigateTo({ .TargetRow = B });

				const RowHandle ViewScope = Controller->NavigateTo({ .TargetRow = A });

				TestTargets(TEXT("View scope"), ViewScope, { A, B });
				TestEqual(TEXT("Current target"), GetCurrentTarget(ViewScope), A);
				TestEqual(TEXT("History length"), GetHistoryLength(), 3);
			});

			It("Branches from RelativeTo when it is part of the current scope", [this]
			{
				const RowHandle A = AddTarget(TEXT("A"));
				const RowHandle D = AddTarget(TEXT("D"));

				Controller->NavigateTo({ .TargetRow = A });
				Controller->NavigateTo({ .TargetRow = AddTarget(TEXT("B")) });
				Controller->NavigateTo({ .TargetRow = AddTarget(TEXT("C")) });

				const RowHandle ViewScope = Controller->NavigateTo({
					.TargetRow = D,
					.RelativeTo = A
				});

				TestTargets(TEXT("View scope"), ViewScope, { A, D });
				TestEqual(TEXT("Current target"), GetCurrentTarget(ViewScope), D);
			});

			It("Falls back to the current target when RelativeTo is not part of the current scope", [this]
			{
				const RowHandle A = AddTarget(TEXT("A"));
				const RowHandle B = AddTarget(TEXT("B"));
				const RowHandle C = AddTarget(TEXT("C"));

				Controller->NavigateTo({ .TargetRow = A });
				Controller->NavigateTo({ .TargetRow = B });

				// A target that exists but was never added to this scope.
				const RowHandle Stranger = AddTarget(TEXT("Stranger"));

				const RowHandle ViewScope = Controller->NavigateTo({
					.TargetRow = C,
					.RelativeTo = Stranger
				});

				TestTargets(TEXT("View scope"), ViewScope, { A, B, C });
			});

			It("Chains each new view scope onto the one it was navigated from", [this]
			{
				const RowHandle First = Controller->NavigateTo({ .TargetRow = AddTarget(TEXT("A")) });
				const RowHandle Second = Controller->NavigateTo({ .TargetRow = AddTarget(TEXT("B")) });

				const FNavigationHistoryLinkColumn* FirstLink = DataStorage->GetColumn<FNavigationHistoryLinkColumn>(First);
				const FNavigationHistoryLinkColumn* SecondLink = DataStorage->GetColumn<FNavigationHistoryLinkColumn>(Second);

				if (TestNotNull(TEXT("First link column"), FirstLink) && TestNotNull(TEXT("Second link column"), SecondLink))
				{
					TestEqual(TEXT("First has no previous"), FirstLink->Previous, InvalidRowHandle);
					TestEqual(TEXT("First points at second"), FirstLink->Next, Second);
					TestEqual(TEXT("Second points back at first"), SecondLink->Previous, First);
					TestEqual(TEXT("Second has no next"), SecondLink->Next, InvalidRowHandle);
				}
			});

			It("Broadcasts a change on the history row", [this]
			{
				const RowHandle Target = AddTarget(TEXT("A"));

				int32 BroadcastCount = 0;
				RowHandle BroadcastRow = InvalidRowHandle;

				FDelegateHandle DelegateHandle;
				if (FOnNavigationRowChangedColumn* ChangedColumn = DataStorage->GetColumn<FOnNavigationRowChangedColumn>(ContextRow))
				{
					DelegateHandle = ChangedColumn->OnRowChanged->AddLambda([&BroadcastCount, &BroadcastRow](RowHandle Row)
					{
						++BroadcastCount;
						BroadcastRow = Row;
					});
				}

				Controller->NavigateTo({ .TargetRow = Target });
				TestEqual(TEXT("Broadcast count"), BroadcastCount, 1);
				TestEqual(TEXT("Broadcast row"), BroadcastRow, ContextRow);

				// Navigating to where the controller already is doesn't count as a change.
				Controller->NavigateTo({ .TargetRow = Target });
				TestEqual(TEXT("Broadcast count after a no-op navigation"), BroadcastCount, 1);

				if (FOnNavigationRowChangedColumn* ChangedColumn = DataStorage->GetColumn<FOnNavigationRowChangedColumn>(ContextRow))
				{
					ChangedColumn->OnRowChanged->Remove(DelegateHandle);
				}
			});

			It("Reports an error when no target is given", [this]
			{
				AddExpectedErrorPlain(TEXT("Pushed an invalid target row into a navigation controller"),
					EAutomationExpectedErrorFlags::Contains, 1);

				TestEqual(TEXT("Returned view scope"), Controller->NavigateTo(), InvalidRowHandle);
				TestEqual(TEXT("Current view scope row"), Controller->GetCurrentViewScopeRow(), InvalidRowHandle);
				TestEqual(TEXT("History length"), GetHistoryLength(), 0);
			});

			It("Reports an error when the target path cannot be resolved", [this]
			{
				AddExpectedErrorPlain(TEXT("Could not get a target row from"),
					EAutomationExpectedErrorFlags::Contains, 1);

				TestEqual(TEXT("Returned view scope"),
					Controller->NavigateTo({ .TargetPath = MakePath(TEXT("NothingLivesHere")) }), InvalidRowHandle);
				TestEqual(TEXT("History length"), GetHistoryLength(), 0);
			});
		});

		Describe("Scope behavior", [this]
		{
			It("Appends when every console variable is unset", [this]
			{
				SetDefaultScopeBehavior(CVarUnset);
				TestTrue(TEXT("Default"), GetDefaultScopeBehavior() == EScopeBehavior::Append);
				TestTrue(TEXT("Internal"), GetInternalScopeBehavior() == EScopeBehavior::Append);
				TestTrue(TEXT("External"), GetExternalScopeBehavior() == EScopeBehavior::Append);
				TestFalse(TEXT("Breadcrumb is set"), GetBreadcrumbScopeBehavior().IsSet());

				const RowHandle A = AddTarget(TEXT("A"));
				const RowHandle B = AddTarget(TEXT("B"));
				Controller->NavigateTo({ .TargetRow = A });
				TestTargets(TEXT("View scope"), Controller->NavigateTo({ .TargetRow = B }), { A, B });
			});

			It("Falls back to the default for the internal and external behaviors", [this]
			{
				TestTrue(TEXT("Internal follows Append"), GetInternalScopeBehavior() == EScopeBehavior::Append);
				TestTrue(TEXT("External follows Append"), GetExternalScopeBehavior() == EScopeBehavior::Append);

				SetDefaultScopeBehavior(CVarReplace);
				TestTrue(TEXT("Internal follows Replace"), GetInternalScopeBehavior() == EScopeBehavior::Replace);
				TestTrue(TEXT("External follows Replace"), GetExternalScopeBehavior() == EScopeBehavior::Replace);
			});

			It("Prefers the internal and external behaviors over the default", [this]
			{
				SetDefaultScopeBehavior(CVarReplace);
				SetCVar(InternalScopeBehaviorCVarName, CVarAppend);
				SetCVar(ExternalScopeBehaviorCVarName, CVarAppend);

				TestTrue(TEXT("Internal"), GetInternalScopeBehavior() == EScopeBehavior::Append);
				TestTrue(TEXT("External"), GetExternalScopeBehavior() == EScopeBehavior::Append);
			});

			It("Replaces the scope with just the target when asked to", [this]
			{
				const RowHandle A = AddTarget(TEXT("A"));
				const RowHandle B = AddTarget(TEXT("B"));
				const RowHandle C = AddTarget(TEXT("C"));

				Controller->NavigateTo({ .TargetRow = A });
				const RowHandle Previous = Controller->NavigateTo({ .TargetRow = B });
				const RowHandle ViewScope = Controller->NavigateTo({
					.TargetRow = C,
					.ScopeBehavior = EScopeBehavior::Replace
				});

				TestTargets(TEXT("View scope"), ViewScope, { C });
				TestEqual(TEXT("Current target"), GetCurrentTarget(ViewScope), C);
				TestEqual(TEXT("History length"), GetHistoryLength(), 3);

				// The replaced scope is still in the history.
				TestEqual(TEXT("Go back"), Controller->GoBack(), Previous);
				TestTargets(TEXT("Previous view scope"), Previous, { A, B });
			});

			It("Ignores RelativeTo and Direction when replacing", [this]
			{
				const RowHandle A = AddTarget(TEXT("A"));
				const RowHandle B = AddTarget(TEXT("B"));

				Controller->NavigateTo({ .TargetRow = A });
				const RowHandle ViewScope = Controller->NavigateTo({
					.TargetRow = B,
					.RelativeTo = A,
					.Direction = EViewDirection::Left,
					.ScopeBehavior = EScopeBehavior::Replace
				});

				TestTargets(TEXT("View scope"), ViewScope, { B });
			});

			It("Uses the internal behavior for a target already in the scope", [this]
			{
				const RowHandle A = AddTarget(TEXT("A"));
				const RowHandle B = AddTarget(TEXT("B"));
				SetCVar(InternalScopeBehaviorCVarName, CVarReplace);

				Controller->NavigateTo({ .TargetRow = A });
				Controller->NavigateTo({ .TargetRow = B });
				const RowHandle ViewScope = Controller->NavigateTo({ .TargetRow = A });

				TestTargets(TEXT("View scope"), ViewScope, { A });
				TestEqual(TEXT("Current target"), GetCurrentTarget(ViewScope), A);
			});

			It("Uses the external behavior for a target outside the scope", [this]
			{
				const RowHandle A = AddTarget(TEXT("A"));
				const RowHandle B = AddTarget(TEXT("B"));
				const RowHandle C = AddTarget(TEXT("C"));
				SetCVar(ExternalScopeBehaviorCVarName, CVarReplace);

				Controller->NavigateTo({ .TargetRow = A });
				TestTargets(TEXT("External"), Controller->NavigateTo({ .TargetRow = B }), { B });

				// Internal still appends, so a target that is now in the scope is just selected.
				Controller->NavigateTo({ .TargetRow = C, .ScopeBehavior = EScopeBehavior::Append });
				TestTargets(TEXT("Internal"), Controller->NavigateTo({ .TargetRow = B }), { B, C });
			});

			It("Takes console variable changes on the very next navigation", [this]
			{
				const RowHandle A = AddTarget(TEXT("A"));
				const RowHandle B = AddTarget(TEXT("B"));
				const RowHandle C = AddTarget(TEXT("C"));

				Controller->NavigateTo({ .TargetRow = A });
				TestTargets(TEXT("Before the change"), Controller->NavigateTo({ .TargetRow = B }), { A, B });

				SetDefaultScopeBehavior(CVarReplace);
				TestTargets(TEXT("After the change"), Controller->NavigateTo({ .TargetRow = C }), { C });
			});

			It("Collapses the scope when replacing with the current target", [this]
			{
				const RowHandle A = AddTarget(TEXT("A"));
				const RowHandle B = AddTarget(TEXT("B"));

				Controller->NavigateTo({ .TargetRow = A });
				const RowHandle Previous = Controller->NavigateTo({ .TargetRow = B });
				const RowHandle ViewScope = Controller->NavigateTo({
					.TargetRow = B,
					.ScopeBehavior = EScopeBehavior::Replace
				});

				TestNotEqual(TEXT("A new view scope"), ViewScope, Previous);
				TestTargets(TEXT("View scope"), ViewScope, { B });

				// Once collapsed, replacing again changes nothing.
				TestEqual(TEXT("Repeated replace"), Controller->NavigateTo({
					.TargetRow = B,
					.ScopeBehavior = EScopeBehavior::Replace
				}), ViewScope);
			});

			It("Drops the sub-scopes when replacing", [this]
			{
				const TArray<RowHandle> Targets = NavigateToFourTargets();
				Controller->NavigateTo({
					.TargetRow = Targets[1],
					.RelativeTo = Targets[0],
					.SubScopeMode = ESubScopeMode::Set
				});

				const RowHandle Outside = Controller->NavigateTo({
					.TargetRow = AddTarget(TEXT("E")),
					.ScopeBehavior = EScopeBehavior::Replace
				});
				TestSubScopes(TEXT("Replaced with an outside target"), Outside, {});

				Controller->GoBack();
				const RowHandle Inside = Controller->NavigateTo({
					.TargetRow = Targets[0],
					.ScopeBehavior = EScopeBehavior::Replace
				});
				TestSubScopes(TEXT("Replaced with a target from the sub-scope"), Inside, {});
			});

			It("Prefers the navigation's behavior over the console variables", [this]
			{
				const RowHandle A = AddTarget(TEXT("A"));
				const RowHandle B = AddTarget(TEXT("B"));
				const RowHandle C = AddTarget(TEXT("C"));
				SetCVar(InternalScopeBehaviorCVarName, CVarReplace);
				SetCVar(ExternalScopeBehaviorCVarName, CVarReplace);

				Controller->NavigateTo({ .TargetRow = A });
				TestTargets(TEXT("External"), Controller->NavigateTo({
					.TargetRow = B,
					.ScopeBehavior = EScopeBehavior::Append
				}), { A, B });

				Controller->NavigateTo({ .TargetRow = C, .ScopeBehavior = EScopeBehavior::Append });
				TestTargets(TEXT("Internal"), Controller->NavigateTo({
					.TargetRow = A,
					.ScopeBehavior = EScopeBehavior::Append
				}), { A, B, C });
			});

			It("Reads the breadcrumb behavior from its own console variable", [this]
			{
				SetCVar(BreadcrumbScopeBehaviorCVarName, CVarReplace);
				const TOptional<EScopeBehavior> Breadcrumb = GetBreadcrumbScopeBehavior();
				TestTrue(TEXT("Breadcrumb behavior is Replace"), Breadcrumb.IsSet() && Breadcrumb.GetValue() == EScopeBehavior::Replace);
				TestTrue(TEXT("Internal is unaffected"), GetInternalScopeBehavior() == EScopeBehavior::Append);
				TestTrue(TEXT("External is unaffected"), GetExternalScopeBehavior() == EScopeBehavior::Append);

				SetCVar(BreadcrumbScopeBehaviorCVarName, CVarUnset);
				TestFalse(TEXT("Breadcrumb behavior is set after unsetting"), GetBreadcrumbScopeBehavior().IsSet());
			});

			It("Warns about and ignores an unknown console variable value", [this]
			{
				AddExpectedMessagePlain(TEXT("Unknown TEDS.NavigationContext.ExternalScopeBehavior"),
					ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
				SetCVar(ExternalScopeBehaviorCVarName, 7);

				TestTrue(TEXT("External falls back to the default"), GetExternalScopeBehavior() == EScopeBehavior::Append);
			});
		});

		Describe("Context configuration", [this]
		{
			It("Uses the context's internal and external behaviors over the console variables", [this]
			{
				const RowHandle A = AddTarget(TEXT("A"));
				const RowHandle B = AddTarget(TEXT("B"));
				const RowHandle C = AddTarget(TEXT("C"));
				SetCVar(InternalScopeBehaviorCVarName, CVarAppend);
				SetCVar(ExternalScopeBehaviorCVarName, CVarAppend);
				SetConfig([](FNavigationContextConfigColumn& Config)
				{
					Config.InternalScopeBehavior = EScopeBehavior::Replace;
					Config.ExternalScopeBehavior = EScopeBehavior::Replace;
				});

				Controller->NavigateTo({ .TargetRow = A });
				TestTargets(TEXT("External"), Controller->NavigateTo({ .TargetRow = B }), { B });

				Controller->NavigateTo({ .TargetRow = C, .ScopeBehavior = EScopeBehavior::Append });
				TestTargets(TEXT("Internal"), Controller->NavigateTo({ .TargetRow = B }), { B });
			});

			It("Uses the context's default over the console variables", [this]
			{
				const RowHandle A = AddTarget(TEXT("A"));
				const RowHandle B = AddTarget(TEXT("B"));
				SetCVar(ExternalScopeBehaviorCVarName, CVarAppend);
				SetConfig([](FNavigationContextConfigColumn& Config)
				{
					Config.DefaultScopeBehavior = EScopeBehavior::Replace;
				});

				Controller->NavigateTo({ .TargetRow = A });
				TestTargets(TEXT("View scope"), Controller->NavigateTo({ .TargetRow = B }), { B });
			});

			It("Prefers the context's specific behavior over its default", [this]
			{
				const RowHandle A = AddTarget(TEXT("A"));
				const RowHandle B = AddTarget(TEXT("B"));
				SetConfig([](FNavigationContextConfigColumn& Config)
				{
					Config.DefaultScopeBehavior = EScopeBehavior::Replace;
					Config.ExternalScopeBehavior = EScopeBehavior::Append;
				});

				Controller->NavigateTo({ .TargetRow = A });
				TestTargets(TEXT("View scope"), Controller->NavigateTo({ .TargetRow = B }), { A, B });
			});

			It("Falls back to the console variables for anything left unset", [this]
			{
				const RowHandle A = AddTarget(TEXT("A"));
				const RowHandle B = AddTarget(TEXT("B"));
				SetCVar(ExternalScopeBehaviorCVarName, CVarReplace);
				SetConfig([](FNavigationContextConfigColumn& Config)
				{
					Config.InternalScopeBehavior = EScopeBehavior::Append;
				});

				Controller->NavigateTo({ .TargetRow = A });
				TestTargets(TEXT("View scope"), Controller->NavigateTo({ .TargetRow = B }), { B });
			});

			It("Prefers the navigation's behavior over the context's", [this]
			{
				const RowHandle A = AddTarget(TEXT("A"));
				const RowHandle B = AddTarget(TEXT("B"));
				SetConfig([](FNavigationContextConfigColumn& Config)
				{
					Config.DefaultScopeBehavior = EScopeBehavior::Replace;
					Config.ExternalScopeBehavior = EScopeBehavior::Replace;
				});

				Controller->NavigateTo({ .TargetRow = A });
				TestTargets(TEXT("View scope"), Controller->NavigateTo({
					.TargetRow = B,
					.ScopeBehavior = EScopeBehavior::Append
				}), { A, B });
			});

			It("Resolves the breadcrumb behavior from the context, then the console variable", [this]
			{
				TestFalse(TEXT("Unset everywhere"), Controller->ResolveBreadcrumbScopeBehavior().IsSet());

				SetCVar(BreadcrumbScopeBehaviorCVarName, CVarAppend);
				const TOptional<EScopeBehavior> FromCVar = Controller->ResolveBreadcrumbScopeBehavior();
				TestTrue(TEXT("From the console variable"), FromCVar.IsSet() && FromCVar.GetValue() == EScopeBehavior::Append);

				SetConfig([](FNavigationContextConfigColumn& Config)
				{
					Config.BreadcrumbScopeBehavior = EScopeBehavior::Replace;
				});
				const TOptional<EScopeBehavior> FromContext = Controller->ResolveBreadcrumbScopeBehavior();
				TestTrue(TEXT("From the context"), FromContext.IsSet() && FromContext.GetValue() == EScopeBehavior::Replace);
			});
		});

		Describe("Context configuration through scopes", [this]
		{
			It("Uses a parent scope's config when the context has none", [this]
			{
				const RowHandle A = AddTarget(TEXT("A"));
				const RowHandle B = AddTarget(TEXT("B"));
				SetCVar(ExternalScopeBehaviorCVarName, CVarAppend);
				SetParentScopeConfig([](FNavigationContextConfigColumn& Config)
				{
					Config.ExternalScopeBehavior = EScopeBehavior::Replace;
				});

				Controller->NavigateTo({ .TargetRow = A });
				TestTargets(TEXT("View scope"), Controller->NavigateTo({ .TargetRow = B }), { B });
			});

			It("Prefers the context's own config over a parent scope's", [this]
			{
				const RowHandle A = AddTarget(TEXT("A"));
				const RowHandle B = AddTarget(TEXT("B"));
				SetParentScopeConfig([](FNavigationContextConfigColumn& Config)
				{
					Config.ExternalScopeBehavior = EScopeBehavior::Replace;
				});
				SetConfig([](FNavigationContextConfigColumn& Config)
				{
					Config.ExternalScopeBehavior = EScopeBehavior::Append;
				});

				Controller->NavigateTo({ .TargetRow = A });
				TestTargets(TEXT("View scope"), Controller->NavigateTo({ .TargetRow = B }), { A, B });
			});

			It("Looks past a closer config that leaves the setting unset", [this]
			{
				const RowHandle A = AddTarget(TEXT("A"));
				const RowHandle B = AddTarget(TEXT("B"));
				SetCVar(ExternalScopeBehaviorCVarName, CVarAppend);
				SetParentScopeConfig([](FNavigationContextConfigColumn& Config)
				{
					Config.ExternalScopeBehavior = EScopeBehavior::Replace;
				});
				SetConfig([](FNavigationContextConfigColumn& Config)
				{
					Config.InternalScopeBehavior = EScopeBehavior::Append;
				});

				Controller->NavigateTo({ .TargetRow = A });
				TestTargets(TEXT("View scope"), Controller->NavigateTo({ .TargetRow = B }), { B });
			});

			It("Lets a closer default win over a further specific behavior", [this]
			{
				const RowHandle A = AddTarget(TEXT("A"));
				const RowHandle B = AddTarget(TEXT("B"));
				SetParentScopeConfig([](FNavigationContextConfigColumn& Config)
				{
					Config.ExternalScopeBehavior = EScopeBehavior::Replace;
				});
				SetConfig([](FNavigationContextConfigColumn& Config)
				{
					Config.DefaultScopeBehavior = EScopeBehavior::Append;
				});

				Controller->NavigateTo({ .TargetRow = A });
				TestTargets(TEXT("View scope"), Controller->NavigateTo({ .TargetRow = B }), { A, B });
			});

			It("Resolves the breadcrumb behavior from the closest scope that sets it", [this]
			{
				SetParentScopeConfig([](FNavigationContextConfigColumn& Config)
				{
					Config.BreadcrumbScopeBehavior = EScopeBehavior::Replace;
				});
				SetParentScopeConfig([](FNavigationContextConfigColumn& Config)
				{
					Config.BreadcrumbScopeBehavior = EScopeBehavior::Append;
				});
				const TOptional<EScopeBehavior> FromParent = Controller->ResolveBreadcrumbScopeBehavior();
				TestTrue(TEXT("From the nearer parent"), FromParent.IsSet() && FromParent.GetValue() == EScopeBehavior::Replace);

				SetConfig([](FNavigationContextConfigColumn& Config)
				{
					Config.DefaultScopeBehavior = EScopeBehavior::Append;
				});
				const TOptional<EScopeBehavior> PastContext = Controller->ResolveBreadcrumbScopeBehavior();
				TestTrue(TEXT("Past a context config that doesn't set it"), PastContext.IsSet() && PastContext.GetValue() == EScopeBehavior::Replace);
			});
		});

		Describe("Sub-scopes", [this]
		{
			It("Has none until one is set", [this]
			{
				const TArray<RowHandle> Targets = NavigateToFourTargets();
				const RowHandle ViewScope = Controller->NavigateTo({ .TargetRow = Targets[1] });
				TestSubScopes(TEXT("Re-selected scope"), ViewScope, {});
			});

			It("Sets a sub-scope from the target and RelativeTo", [this]
			{
				const TArray<RowHandle> Targets = NavigateToFourTargets();
				const RowHandle ViewScope = Controller->NavigateTo({
					.TargetRow = Targets[1],
					.RelativeTo = Targets[0],
					.SubScopeMode = ESubScopeMode::Set
				});

				TestSubScopes(TEXT("View scope"), ViewScope, { Range(0, 1) });
				TestTargets(TEXT("View scope"), ViewScope, Targets);
			});

			It("Does nothing when setting the sub-scope that is already set", [this]
			{
				const TArray<RowHandle> Targets = NavigateToFourTargets();
				const FNavigateArgs Args = {
					.TargetRow = Targets[1],
					.RelativeTo = Targets[0],
					.SubScopeMode = ESubScopeMode::Set
				};
				const RowHandle ViewScope = Controller->NavigateTo(Args);
				const int32 HistoryLength = GetHistoryLength();

				TestEqual(TEXT("Repeated navigation"), Controller->NavigateTo(Args), ViewScope);
				TestEqual(TEXT("History length"), GetHistoryLength(), HistoryLength);
			});

			It("Keeps every sub-scope that a new one doesn't intersect", [this]
			{
				const TArray<RowHandle> Targets = NavigateToFourTargets();
				Controller->NavigateTo({ .TargetRow = Targets[0], .SubScopeMode = ESubScopeMode::Set });
				const RowHandle ViewScope = Controller->NavigateTo({ .TargetRow = Targets[3], .SubScopeMode = ESubScopeMode::Set });

				TestSubScopes(TEXT("View scope"), ViewScope, { Range(0, 0), Range(3, 3) });
			});

			It("Replaces the sub-scopes that a new one intersects", [this]
			{
				const TArray<RowHandle> Targets = NavigateToFourTargets();
				Controller->NavigateTo({ .TargetRow = Targets[0], .SubScopeMode = ESubScopeMode::Set });
				Controller->NavigateTo({ .TargetRow = Targets[3], .SubScopeMode = ESubScopeMode::Set });
				const RowHandle ViewScope = Controller->NavigateTo({
					.TargetRow = Targets[2],
					.RelativeTo = Targets[3],
					.SubScopeMode = ESubScopeMode::Set
				});

				TestSubScopes(TEXT("View scope"), ViewScope, { Range(0, 0), Range(2, 3) });
			});

			It("Keeps a sub-scope when leaving it", [this]
			{
				const TArray<RowHandle> Targets = NavigateToFourTargets();
				Controller->NavigateTo({ .TargetRow = Targets[1], .RelativeTo = Targets[0], .SubScopeMode = ESubScopeMode::Set });
				const RowHandle ViewScope = Controller->NavigateTo({ .TargetRow = Targets[3] });

				TestEqual(TEXT("Current target"), GetCurrentTarget(ViewScope), Targets[3]);
				TestSubScopes(TEXT("View scope"), ViewScope, { Range(0, 1) });
			});

			It("Keeps a sub-scope when branching away from it", [this]
			{
				const TArray<RowHandle> Targets = NavigateToFourTargets();
				Controller->NavigateTo({ .TargetRow = Targets[0], .SubScopeMode = ESubScopeMode::Set });
				Controller->NavigateTo({ .TargetRow = Targets[3] });
				const RowHandle ViewScope = Controller->NavigateTo({ .TargetRow = AddTarget(TEXT("X")) });

				TestTargets(TEXT("View scope"), ViewScope, { Targets[0], Targets[1], Targets[2], Targets[3], GetCurrentTarget(ViewScope) });
				TestSubScopes(TEXT("View scope"), ViewScope, { Range(0, 0) });
			});

			It("Extends a sub-scope to a target branched from inside it", [this]
			{
				const TArray<RowHandle> Targets = NavigateToFourTargets();
				Controller->NavigateTo({ .TargetRow = Targets[1], .RelativeTo = Targets[0], .SubScopeMode = ESubScopeMode::Set });
				const RowHandle ViewScope = Controller->NavigateTo({
					.TargetRow = AddTarget(TEXT("X")),
					.RelativeTo = Targets[1]
				});

				TestTargets(TEXT("View scope"), ViewScope, { Targets[0], Targets[1], GetCurrentTarget(ViewScope) });
				TestSubScopes(TEXT("View scope"), ViewScope, { Range(0, 2) });
			});

			It("Extends only the sub-scope the target is branched from", [this]
			{
				const TArray<RowHandle> Targets = NavigateToFourTargets();
				Controller->NavigateTo({ .TargetRow = Targets[3], .SubScopeMode = ESubScopeMode::Set });
				Controller->NavigateTo({ .TargetRow = Targets[0], .SubScopeMode = ESubScopeMode::Set });
				const RowHandle ViewScope = Controller->NavigateTo({
					.TargetRow = AddTarget(TEXT("X")),
					.RelativeTo = Targets[0],
					.Direction = EViewDirection::Left
				});

				TestTargets(TEXT("View scope"), ViewScope, { GetCurrentTarget(ViewScope), Targets[0], Targets[1], Targets[2], Targets[3] });
				TestSubScopes(TEXT("View scope"), ViewScope, { Range(0, 1), Range(4, 4) });
			});

			It("Clips a sub-scope to where the targets are truncated", [this]
			{
				const TArray<RowHandle> Targets = NavigateToFourTargets();
				Controller->NavigateTo({ .TargetRow = Targets[1], .RelativeTo = Targets[3], .SubScopeMode = ESubScopeMode::Set });
				const RowHandle ViewScope = Controller->NavigateTo({ .TargetRow = AddTarget(TEXT("X")) });

				TestTargets(TEXT("View scope"), ViewScope, { Targets[0], Targets[1], GetCurrentTarget(ViewScope) });
				TestSubScopes(TEXT("View scope"), ViewScope, { Range(1, 1) });
			});

			It("Drops a sub-scope when all of its targets are truncated", [this]
			{
				const TArray<RowHandle> Targets = NavigateToFourTargets();
				Controller->NavigateTo({ .TargetRow = Targets[3], .SubScopeMode = ESubScopeMode::Set });
				Controller->NavigateTo({ .TargetRow = Targets[2] });
				const RowHandle ViewScope = Controller->NavigateTo({ .TargetRow = AddTarget(TEXT("X")) });

				TestTargets(TEXT("View scope"), ViewScope, { Targets[0], Targets[1], Targets[2], GetCurrentTarget(ViewScope) });
				TestSubScopes(TEXT("View scope"), ViewScope, {});
			});

			It("Grows a sub-scope when a target is inserted inside it", [this]
			{
				const TArray<RowHandle> Targets = NavigateToFourTargets();
				Controller->NavigateTo({ .TargetRow = Targets[0], .RelativeTo = Targets[3], .SubScopeMode = ESubScopeMode::Set });
				Controller->NavigateTo({ .TargetRow = Targets[2] });
				const RowHandle ViewScope = Controller->NavigateTo({
					.TargetRow = AddTarget(TEXT("X")),
					.Direction = EViewDirection::Left
				});

				TestTargets(TEXT("View scope"), ViewScope, { Targets[0], Targets[1], GetCurrentTarget(ViewScope), Targets[2], Targets[3] });
				TestSubScopes(TEXT("View scope"), ViewScope, { Range(0, 4) });
			});

			It("Shifts a sub-scope when a target is inserted before it", [this]
			{
				const TArray<RowHandle> Targets = NavigateToFourTargets();
				Controller->NavigateTo({ .TargetRow = Targets[2], .RelativeTo = Targets[1], .SubScopeMode = ESubScopeMode::Set });
				Controller->NavigateTo({ .TargetRow = Targets[1] });
				const RowHandle ViewScope = Controller->NavigateTo({
					.TargetRow = AddTarget(TEXT("X")),
					.Direction = EViewDirection::Left
				});

				TestTargets(TEXT("View scope"), ViewScope, { Targets[0], GetCurrentTarget(ViewScope), Targets[1], Targets[2], Targets[3] });
				TestSubScopes(TEXT("View scope"), ViewScope, { Range(2, 3) });
			});

			It("Extends a sub-scope to a target inserted before it from inside it", [this]
			{
				const TArray<RowHandle> Targets = NavigateToFourTargets();
				Controller->NavigateTo({ .TargetRow = Targets[2], .RelativeTo = Targets[1], .SubScopeMode = ESubScopeMode::Set });
				Controller->NavigateTo({ .TargetRow = Targets[1] });
				const RowHandle ViewScope = Controller->NavigateTo({
					.TargetRow = AddTarget(TEXT("X")),
					.RelativeTo = Targets[1],
					.Direction = EViewDirection::Left
				});

				TestTargets(TEXT("View scope"), ViewScope, { Targets[0], GetCurrentTarget(ViewScope), Targets[1], Targets[2], Targets[3] });
				TestSubScopes(TEXT("View scope"), ViewScope, { Range(1, 3) });
			});

			It("Creates a sub-scope from the current target when extending without one", [this]
			{
				const TArray<RowHandle> Targets = NavigateToFourTargets();
				const RowHandle ViewScope = Controller->NavigateTo({ .TargetRow = Targets[1], .SubScopeMode = ESubScopeMode::SetOrExtend });

				TestSubScopes(TEXT("View scope"), ViewScope, { Range(1, 3) });
			});

			It("Extends the sub-scope of the current target, merging those it overlaps", [this]
			{
				const TArray<RowHandle> Targets = NavigateToFourTargets();
				Controller->NavigateTo({ .TargetRow = Targets[0], .SubScopeMode = ESubScopeMode::Set });
				Controller->NavigateTo({ .TargetRow = Targets[3], .SubScopeMode = ESubScopeMode::Set });

				// Adjacent sub-scopes stay apart.
				RowHandle ViewScope = Controller->NavigateTo({ .TargetRow = Targets[1], .SubScopeMode = ESubScopeMode::SetOrExtend });
				TestSubScopes(TEXT("Adjacent"), ViewScope, { Range(0, 0), Range(1, 3) });

				// Overlapping sub-scopes merge.
				ViewScope = Controller->NavigateTo({ .TargetRow = Targets[0], .SubScopeMode = ESubScopeMode::SetOrExtend });
				TestSubScopes(TEXT("Overlapping"), ViewScope, { Range(0, 3) });
			});

			It("Merges the sub-scopes that extending from RelativeTo overlaps", [this]
			{
				const TArray<RowHandle> Targets = NavigateToFourTargets();
				Controller->NavigateTo({ .TargetRow = Targets[0], .RelativeTo = Targets[1], .SubScopeMode = ESubScopeMode::Set });
				Controller->NavigateTo({ .TargetRow = Targets[3], .SubScopeMode = ESubScopeMode::Set });

				// Extending {0,1} to include 3 overlaps {3,3}.
				const RowHandle ViewScope = Controller->NavigateTo({
					.TargetRow = Targets[3],
					.RelativeTo = Targets[1]
				});

				TestSubScopes(TEXT("View scope"), ViewScope, { Range(0, 3) });
			});

			It("Extends from RelativeTo instead of the current target when extending", [this]
			{
				const TArray<RowHandle> Targets = NavigateToFourTargets();
				Controller->NavigateTo({ .TargetRow = Targets[0], .SubScopeMode = ESubScopeMode::Set });
				// Move the current target out of the sub-scope.
				Controller->NavigateTo({ .TargetRow = Targets[3] });
				const RowHandle ViewScope = Controller->NavigateTo({
					.TargetRow = Targets[2],
					.RelativeTo = Targets[0],
					.SubScopeMode = ESubScopeMode::SetOrExtend
				});

				TestSubScopes(TEXT("View scope"), ViewScope, { Range(0, 2) });
			});

			It("Shifts every sub-scope when a target is inserted before them", [this]
			{
				const TArray<RowHandle> Targets = NavigateToFourTargets();
				Controller->NavigateTo({ .TargetRow = Targets[1], .RelativeTo = Targets[0], .SubScopeMode = ESubScopeMode::Set });
				Controller->NavigateTo({ .TargetRow = Targets[3], .RelativeTo = Targets[2], .SubScopeMode = ESubScopeMode::Set });
				const RowHandle ViewScope = Controller->NavigateTo({
					.TargetRow = AddTarget(TEXT("X")),
					.RelativeTo = Targets[0],
					.Direction = EViewDirection::Left
				});

				// X is placed before A, which extends the first sub-scope.
				TestSubScopes(TEXT("View scope"), ViewScope, { Range(0, 2), Range(3, 4) });
			});

			It("Clears only the sub-scope containing the target", [this]
			{
				const TArray<RowHandle> Targets = NavigateToFourTargets();
				Controller->NavigateTo({ .TargetRow = Targets[0], .SubScopeMode = ESubScopeMode::Set });
				Controller->NavigateTo({ .TargetRow = Targets[3], .SubScopeMode = ESubScopeMode::Set });
				const RowHandle ViewScope = Controller->NavigateTo({ .TargetRow = Targets[0], .SubScopeMode = ESubScopeMode::Clear });

				TestSubScopes(TEXT("View scope"), ViewScope, { Range(3, 3) });
			});

			It("Clears nothing when the target is not in a sub-scope", [this]
			{
				const TArray<RowHandle> Targets = NavigateToFourTargets();
				Controller->NavigateTo({ .TargetRow = Targets[0], .SubScopeMode = ESubScopeMode::Set });
				Controller->NavigateTo({ .TargetRow = Targets[3], .SubScopeMode = ESubScopeMode::Set });
				const RowHandle ViewScope = Controller->NavigateTo({ .TargetRow = Targets[2], .SubScopeMode = ESubScopeMode::Clear });

				TestSubScopes(TEXT("View scope"), ViewScope, { Range(0, 0), Range(3, 3) });
			});

			It("Clears the last sub-scope", [this]
			{
				const TArray<RowHandle> Targets = NavigateToFourTargets();
				Controller->NavigateTo({ .TargetRow = Targets[1], .RelativeTo = Targets[0], .SubScopeMode = ESubScopeMode::Set });
				const RowHandle ViewScope = Controller->NavigateTo({ .TargetRow = Targets[1], .SubScopeMode = ESubScopeMode::Clear });

				TestSubScopes(TEXT("View scope"), ViewScope, {});
			});

			It("Keeps each history item's own sub-scopes", [this]
			{
				const TArray<RowHandle> Targets = NavigateToFourTargets();
				const RowHandle WithSubScope = Controller->NavigateTo({
					.TargetRow = Targets[1],
					.RelativeTo = Targets[0],
					.SubScopeMode = ESubScopeMode::Set
				});
				const RowHandle Cleared = Controller->NavigateTo({ .TargetRow = Targets[1], .SubScopeMode = ESubScopeMode::Clear });

				TestSubScopes(TEXT("Cleared"), Cleared, {});

				TestEqual(TEXT("Go back"), Controller->GoBack(), WithSubScope);
				TestSubScopes(TEXT("Went back"), WithSubScope, { Range(0, 1) });

				TestEqual(TEXT("Go forward"), Controller->GoForward(), Cleared);
				TestSubScopes(TEXT("Went forward"), Cleared, {});
			});
		});

		Describe("Closing targets", [this]
		{
			It("Removes a target that isn't current, keeping the current one", [this]
			{
				const TArray<RowHandle> Targets = NavigateToFourTargets();
				const RelationTypeHandle ViewedBy = DataStorage->FindRelationType(ViewedByRelationName);
				GetViewRelationshipRowForTarget(DataStorage, ContextRow, Targets[1]);

				const RowHandle ViewScope = Controller->CloseTarget(Targets[1]);

				TestTargets(TEXT("View scope"), ViewScope, { Targets[0], Targets[2], Targets[3] });
				TestEqual(TEXT("Current target"), GetCurrentTarget(ViewScope), Targets[3]);
				TestEqual(TEXT("History length"), GetHistoryLength(), 5);
				TestFalse(TEXT("Still viewed"), DataStorage->HasRelation(ViewedBy, Targets[1], ContextRow));
			});

			It("Moves to the target on the left when closing the current one", [this]
			{
				const TArray<RowHandle> Targets = NavigateToFourTargets();
				Controller->NavigateTo({ .TargetRow = Targets[2] });

				const RowHandle ViewScope = Controller->CloseTarget(Targets[2]);

				TestTargets(TEXT("View scope"), ViewScope, { Targets[0], Targets[1], Targets[3] });
				TestEqual(TEXT("Current target"), GetCurrentTarget(ViewScope), Targets[1]);
			});

			It("Moves to the next target when closing the current first one", [this]
			{
				const TArray<RowHandle> Targets = NavigateToFourTargets();
				Controller->NavigateTo({ .TargetRow = Targets[0] });

				const RowHandle ViewScope = Controller->CloseTarget(Targets[0]);

				TestEqual(TEXT("Current target"), GetCurrentTarget(ViewScope), Targets[1]);
			});

			It("Leaves an empty scope when closing the last target, which navigation replaces", [this]
			{
				const RowHandle A = AddTarget(TEXT("A"));
				const RowHandle B = AddTarget(TEXT("B"));
				Controller->NavigateTo({ .TargetRow = A });

				const RowHandle Empty = Controller->CloseTarget(A);
				TestTargets(TEXT("Empty scope"), Empty, {});
				TestEqual(TEXT("Current target"), GetCurrentTarget(Empty), InvalidRowHandle);

				TestTargets(TEXT("After navigating"), Controller->NavigateTo({ .TargetRow = B }), { B });
			});

			It("Can be undone by going back", [this]
			{
				const TArray<RowHandle> Targets = NavigateToFourTargets();
				const RowHandle Before = Controller->GetCurrentViewScopeRow();

				Controller->CloseTarget(Targets[1]);

				TestEqual(TEXT("Go back"), Controller->GoBack(), Before);
				TestTargets(TEXT("Restored scope"), Before, Targets);
			});

			It("Shifts the sub-scopes past the closed target", [this]
			{
				const TArray<RowHandle> Targets = NavigateToFourTargets();
				Controller->NavigateTo({
					.TargetRow = Targets[2],
					.RelativeTo = Targets[1],
					.SubScopeMode = ESubScopeMode::Set
				});

				TestSubScopes(TEXT("Closing before it"), Controller->CloseTarget(Targets[0]), { Range(0, 1) });
				TestSubScopes(TEXT("Closing inside it"), Controller->CloseTarget(Targets[1]), { Range(0, 0) });
			});

			It("Only drops the relation of a target that isn't in the scope", [this]
			{
				const TArray<RowHandle> Targets = NavigateToFourTargets();
				const RowHandle Outside = AddTarget(TEXT("Outside"));
				const RelationTypeHandle ViewedBy = DataStorage->FindRelationType(ViewedByRelationName);
				GetViewRelationshipRowForTarget(DataStorage, ContextRow, Outside);
				const RowHandle Before = Controller->GetCurrentViewScopeRow();

				TestEqual(TEXT("View scope"), Controller->CloseTarget(Outside), Before);
				TestEqual(TEXT("History length"), GetHistoryLength(), 4);
				TestFalse(TEXT("Still viewed"), DataStorage->HasRelation(ViewedBy, Outside, ContextRow));
			});
		});

		Describe("Swapping a target in place", [this]
		{
			It("Replaces only the target it is relative to", [this]
			{
				const TArray<RowHandle> Targets = NavigateThrough({ TEXT("A"), TEXT("A/B"), TEXT("A/B/C") });
				const RowHandle XYZ = AddTarget(TEXT("X/Y/Z"));

				const RowHandle ViewScope = Controller->NavigateTo({
					.TargetPath = MakePath(TEXT("X/Y/Z")),
					.RelativeTo = Targets[2],
					.Direction = EViewDirection::InPlace
				});

				TestTargets(TEXT("View scope"), ViewScope, { Targets[0], Targets[1], XYZ });
				TestEqual(TEXT("Current target"), GetCurrentTarget(ViewScope), XYZ);
				TestEqual(TEXT("History length"), GetHistoryLength(), 4);
			});

			It("Keeps the targets after the swapped one", [this]
			{
				const TArray<RowHandle> Targets = NavigateToFourTargets();
				const RowHandle N = AddTarget(TEXT("N"));

				const RowHandle ViewScope = Controller->NavigateTo({
					.TargetRow = N,
					.RelativeTo = Targets[1],
					.Direction = EViewDirection::InPlace
				});

				TestTargets(TEXT("View scope"), ViewScope, { Targets[0], N, Targets[2], Targets[3] });
				TestEqual(TEXT("Current target"), GetCurrentTarget(ViewScope), N);
			});

			It("Keeps the scope even when the scope behavior replaces it", [this]
			{
				const TArray<RowHandle> Targets = NavigateToFourTargets();
				const RowHandle N = AddTarget(TEXT("N"));

				const RowHandle ViewScope = Controller->NavigateTo({
					.TargetRow = N,
					.RelativeTo = Targets[1],
					.Direction = EViewDirection::InPlace,
					.ScopeBehavior = EScopeBehavior::Replace
				});

				TestTargets(TEXT("View scope"), ViewScope, { Targets[0], N, Targets[2], Targets[3] });
			});

			It("Keeps the sub-scopes where they are", [this]
			{
				const TArray<RowHandle> Targets = NavigateToFourTargets();
				Controller->NavigateTo({
					.TargetRow = Targets[2],
					.RelativeTo = Targets[1],
					.SubScopeMode = ESubScopeMode::Set
				});
				const RowHandle N = AddTarget(TEXT("N"));

				const RowHandle ViewScope = Controller->NavigateTo({
					.TargetRow = N,
					.RelativeTo = Targets[2],
					.Direction = EViewDirection::InPlace
				});

				TestTargets(TEXT("View scope"), ViewScope, { Targets[0], Targets[1], N, Targets[3] });
				TestSubScopes(TEXT("View scope"), ViewScope, { Range(1, 2) });
			});

			It("Selects a target that is already in the scope", [this]
			{
				const TArray<RowHandle> Targets = NavigateToFourTargets();
				Controller->NavigateTo({ .TargetRow = Targets[0] });

				const RowHandle ViewScope = Controller->NavigateTo({
					.TargetPath = MakePath(TEXT("D")),
					.RelativeTo = Targets[1],
					.Direction = EViewDirection::InPlace
				});

				TestTargets(TEXT("View scope"), ViewScope, Targets);
				TestEqual(TEXT("Current target"), GetCurrentTarget(ViewScope), Targets[3]);
			});

			It("Refuses to take the place of a target that isn't in the scope", [this]
			{
				AddExpectedErrorPlain(TEXT("Could not navigate in place"), EAutomationExpectedErrorFlags::Contains, 2);

				const TArray<RowHandle> Targets = NavigateToFourTargets();
				const RowHandle Outside = AddTarget(TEXT("Outside"));
				const RowHandle N = AddTarget(TEXT("N"));
				const RowHandle Before = Controller->GetCurrentViewScopeRow();

				TestEqual(TEXT("Relative to a target outside the scope"), Controller->NavigateTo({
					.TargetRow = N,
					.RelativeTo = Outside,
					.Direction = EViewDirection::InPlace
				}), InvalidRowHandle);
				TestEqual(TEXT("Relative to nothing"), Controller->NavigateTo({
					.TargetRow = N,
					.Direction = EViewDirection::InPlace
				}), InvalidRowHandle);
				TestEqual(TEXT("Current view scope row"), Controller->GetCurrentViewScopeRow(), Before);
				TestTargets(TEXT("View scope"), Before, Targets);
				TestEqual(TEXT("History length"), GetHistoryLength(), 4);
			});

			It("Reports an error and changes nothing when the path cannot be resolved", [this]
			{
				AddExpectedErrorPlain(TEXT("Could not get a target row from"), EAutomationExpectedErrorFlags::Contains, 1);

				const TArray<RowHandle> Targets = NavigateThrough({ TEXT("A"), TEXT("A/B") });
				const RowHandle Before = Controller->GetCurrentViewScopeRow();

				const RowHandle ViewScope = Controller->NavigateTo({
					.TargetPath = MakePath(TEXT("NothingLivesHere")),
					.RelativeTo = Targets[1],
					.Direction = EViewDirection::InPlace
				});

				TestEqual(TEXT("Returned view scope"), ViewScope, InvalidRowHandle);
				TestEqual(TEXT("Current view scope row"), Controller->GetCurrentViewScopeRow(), Before);
				TestTargets(TEXT("View scope"), Before, Targets);
				TestEqual(TEXT("History length"), GetHistoryLength(), 2);
			});
		});

		Describe("Observed targets", [this]
		{
			It("Lists a target once for each accepted context viewing it", [this]
			{
				const RowHandle A = AddTarget(TEXT("A"));
				const RowHandle B = AddTarget(TEXT("B"));
				const RowHandle Other = AddContext();

				GetViewRelationshipRowForTarget(DataStorage, ContextRow, A);
				GetViewRelationshipRowForTarget(DataStorage, ContextRow, B);
				GetViewRelationshipRowForTarget(DataStorage, Other, B);

				const TArray<FObservedTarget> Observed = FindObservedTargets(DataStorage,
					[this, Other](RowHandle Context) { return Context == ContextRow || Context == Other; },
					[](RowHandle) { return true; });

				auto Contains = [&Observed](RowHandle Target, RowHandle Context)
				{
					return Observed.ContainsByPredicate([Target, Context](const FObservedTarget& Entry)
					{
						return Entry.Target == Target && Entry.Context == Context;
					});
				};

				TestEqual(TEXT("Number of entries"), Observed.Num(), 3);
				TestTrue(TEXT("A viewed by the context"), Contains(A, ContextRow));
				TestTrue(TEXT("B viewed by the context"), Contains(B, ContextRow));
				TestTrue(TEXT("B viewed by the other context"), Contains(B, Other));
			});

			It("Skips contexts the context filter rejects", [this]
			{
				const RowHandle A = AddTarget(TEXT("A"));
				const RowHandle Rejected = AddContext();
				GetViewRelationshipRowForTarget(DataStorage, Rejected, A);

				const TArray<FObservedTarget> Observed = FindObservedTargets(DataStorage,
					[Rejected](RowHandle Context) { return Context != Rejected; },
					[](RowHandle) { return true; });

				TestFalse(TEXT("Includes the rejected context's target"), Observed.ContainsByPredicate(
					[A](const FObservedTarget& Entry) { return Entry.Target == A; }));
			});

			It("Skips targets the target filter rejects", [this]
			{
				const RowHandle A = AddTarget(TEXT("A"));
				const RowHandle B = AddTarget(TEXT("B"));
				GetViewRelationshipRowForTarget(DataStorage, ContextRow, A);
				GetViewRelationshipRowForTarget(DataStorage, ContextRow, B);

				const TArray<FObservedTarget> Observed = FindObservedTargets(DataStorage,
					[this](RowHandle Context) { return Context == ContextRow; },
					[B](RowHandle Target) { return Target != B; });

				if (TestEqual(TEXT("Number of entries"), Observed.Num(), 1))
				{
					TestEqual(TEXT("Target"), Observed[0].Target, A);
				}
			});

			It("Doesn't count targets that are only in the history", [this]
			{
				Controller->NavigateTo({ .TargetRow = AddTarget(TEXT("A")) });

				const TArray<FObservedTarget> Observed = FindObservedTargets(DataStorage,
					[this](RowHandle Context) { return Context == ContextRow; },
					[](RowHandle) { return true; });

				TestTrue(TEXT("No observed targets"), Observed.IsEmpty());
			});

			It("Drops a target once its relation is gone", [this]
			{
				const RowHandle A = AddTarget(TEXT("A"));
				GetViewRelationshipRowForTarget(DataStorage, ContextRow, A);
				DataStorage->DestroyRelation(DataStorage->FindRelationType(ViewedByRelationName), A, ContextRow);

				const TArray<FObservedTarget> Observed = FindObservedTargets(DataStorage,
					[this](RowHandle Context) { return Context == ContextRow; },
					[](RowHandle) { return true; });

				TestTrue(TEXT("No observed targets"), Observed.IsEmpty());
			});
		});

		Describe("Target incorporation", [this]
		{
			It("Maps an incorporated target by its path and records the path on it", [this]
			{
				const RowHandle Target = AddUnmappedTarget();

				IncorporateTarget(DataStorage, Target, GetPathInfo(MakePath(TEXT("Incorporated"))));

				TestEqual(TEXT("Mapped target"), TargetOf(TEXT("Incorporated")), Target);

				const FNavigationPathColumn* Path = DataStorage->GetColumn<FNavigationPathColumn>(Target);
				if (TestNotNull(TEXT("Path column"), Path))
				{
					TestEqual(TEXT("Full path"), Path->FullPath, MakePath(TEXT("Incorporated")));
					TestEqual(TEXT("Number of path segments"), Path->PathSegments.Num(), 3);
					TestEqual(TEXT("Last path segment"), Path->PathSegments.Last(), FString(TEXT("Incorporated")));
				}
			});

			It("Navigates to an incorporated target by its path", [this]
			{
				const RowHandle Target = AddUnmappedTarget();
				IncorporateTarget(DataStorage, Target, GetPathInfo(MakePath(TEXT("Incorporated"))));

				const RowHandle ViewScope = Controller->NavigateTo({ .TargetPath = MakePath(TEXT("Incorporated")) });

				TestTargets(TEXT("View scope"), ViewScope, { Target });
			});

			It("Drops the mapping and path of a target", [this]
			{
				const RowHandle Target = AddUnmappedTarget();
				IncorporateTarget(DataStorage, Target, GetPathInfo(MakePath(TEXT("Incorporated"))));

				DropTarget(DataStorage, Target);

				TestEqual(TEXT("Mapped target"), TargetOf(TEXT("Incorporated")), InvalidRowHandle);
				TestNull(TEXT("Path column"), DataStorage->GetColumn<FNavigationPathColumn>(Target));
				TestTrue(TEXT("Target row is still available"), DataStorage->IsRowAvailable(Target));
			});

			It("Leaves another row's mapping alone when dropping a target", [this]
			{
				const RowHandle Target = AddTarget(TEXT("A"));
				const RowHandle Other = AddUnmappedTarget();
				DataStorage->AddColumn(Other, FNavigationPathColumn{ .FullPath = MakePath(TEXT("A")) });

				DropTarget(DataStorage, Other);

				TestEqual(TEXT("Mapped target"), TargetOf(TEXT("A")), Target);
			});
		});

		Describe("View relationships", [this]
		{
			It("Relates the context row directly to the target it views", [this]
			{
				const RowHandle Target = AddTarget(TEXT("A"));
				Controller->NavigateTo({ .TargetRow = Target });

				const RowHandle RelationRow = GetViewRelationshipRowForTarget(DataStorage, ContextRow, Target);
				TestTrue(TEXT("Relation row is available"), DataStorage->IsRowAvailable(RelationRow));

				const RelationTypeHandle RelationHandle = DataStorage->FindRelationType(ViewedByRelationName);
				if (TestTrue(TEXT("Viewed-by relation is registered"), DataStorage->IsValidRelationType(RelationHandle)))
				{
					TestEqual(TEXT("Relation between target and context"), DataStorage->FindRelation(RelationHandle, Target, ContextRow), RelationRow);
					TestEqual(TEXT("Context viewing the target"), DataStorage->GetRelationObject(RelationHandle, Target), ContextRow);
				}
			});

			It("Reuses the existing relationship for a target", [this]
			{
				const RowHandle Target = AddTarget(TEXT("A"));
				Controller->NavigateTo({ .TargetRow = Target });

				const RowHandle First = GetViewRelationshipRowForTarget(DataStorage, ContextRow, Target);
				const RowHandle Second = GetViewRelationshipRowForTarget(DataStorage, ContextRow, Target);

				TestEqual(TEXT("Relation row"), Second, First);
			});

			It("Keeps a separate relationship for each target", [this]
			{
				const RowHandle A = AddTarget(TEXT("A"));
				const RowHandle B = AddTarget(TEXT("B"));
				Controller->NavigateTo({ .TargetRow = A });
				Controller->NavigateTo({ .TargetRow = B });

				const RowHandle RelationA = GetViewRelationshipRowForTarget(DataStorage, ContextRow, A);
				const RowHandle RelationB = GetViewRelationshipRowForTarget(DataStorage, ContextRow, B);

				TestTrue(TEXT("Relation for A is available"), DataStorage->IsRowAvailable(RelationA));
				TestTrue(TEXT("Relation for B is available"), DataStorage->IsRowAvailable(RelationB));
				TestNotEqual(TEXT("Relation rows"), RelationA, RelationB);
			});

			LatentIt("Removes the relationship along with the context row, leaving the target", [this](const FDoneDelegate& Done)
			{
				const RowHandle Target = AddTarget(TEXT("A"));
				Controller->NavigateTo({ .TargetRow = Target });

				const RowHandle RelationRow = GetViewRelationshipRowForTarget(DataStorage, ContextRow, Target);
				const RelationTypeHandle RelationHandle = DataStorage->FindRelationType(ViewedByRelationName);

				Controller.Reset();
				DataStorage->RemoveRow(ContextRow);

				// The relation is dropped right away, but its row is destroyed through Mass's deferred commands.
				TestFalse(TEXT("Relation between target and context"), DataStorage->HasRelation(RelationHandle, Target, ContextRow));

				PendingTicker = FTSTicker::GetCoreTicker().AddTicker(TEXT("NavigationControllerSpec"), 0.0f,
					[this, Done, RelationRow, Target, FramesLeft = MaxFramesToWait](float) mutable
					{
						if (DataStorage->IsRowAvailable(RelationRow) && --FramesLeft > 0)
						{
							return true;
						}

						TestFalse(TEXT("Relation row is available"), DataStorage->IsRowAvailable(RelationRow));
						TestTrue(TEXT("Target row is still available"), DataStorage->IsRowAvailable(Target));

						PendingTicker.Reset();
						Done.Execute();
						return false;
					});
			});
		});

		Describe("Moving through the history", [this]
		{
			It("Can go back but not forward after navigating twice", [this]
			{
				Controller->NavigateTo({ .TargetRow = AddTarget(TEXT("A")) });
				Controller->NavigateTo({ .TargetRow = AddTarget(TEXT("B")) });

				TestTrue(TEXT("Can go back"), Controller->CanGoBack());
				TestFalse(TEXT("Can go forward"), Controller->CanGoForward());
			});

			It("Goes back to the previous view scope", [this]
			{
				const RowHandle A = AddTarget(TEXT("A"));
				const RowHandle First = Controller->NavigateTo({ .TargetRow = A });
				const RowHandle Second = Controller->NavigateTo({ .TargetRow = AddTarget(TEXT("B")) });

				TestEqual(TEXT("Go back"), Controller->GoBack(), First);
				TestEqual(TEXT("Current view scope row"), Controller->GetCurrentViewScopeRow(), First);
				TestEqual(TEXT("Current target"), GetCurrentTarget(First), A);
				TestFalse(TEXT("Can go back"), Controller->CanGoBack());
				TestTrue(TEXT("Can go forward"), Controller->CanGoForward());
				TestTrue(TEXT("Forward view scope is still available"), DataStorage->IsRowAvailable(Second));
			});

			It("Goes forward again to the newer view scope", [this]
			{
				Controller->NavigateTo({ .TargetRow = AddTarget(TEXT("A")) });
				const RowHandle Second = Controller->NavigateTo({ .TargetRow = AddTarget(TEXT("B")) });
				Controller->GoBack();

				TestEqual(TEXT("Go forward"), Controller->GoForward(), Second);
				TestEqual(TEXT("Current view scope row"), Controller->GetCurrentViewScopeRow(), Second);
				TestTrue(TEXT("Can go back"), Controller->CanGoBack());
				TestFalse(TEXT("Can go forward"), Controller->CanGoForward());
			});

			It("Walks the whole chain in both directions", [this]
			{
				const RowHandle First = Controller->NavigateTo({ .TargetRow = AddTarget(TEXT("A")) });
				const RowHandle Second = Controller->NavigateTo({ .TargetRow = AddTarget(TEXT("B")) });
				const RowHandle Third = Controller->NavigateTo({ .TargetRow = AddTarget(TEXT("C")) });

				TestEqual(TEXT("Back to the second"), Controller->GoBack(), Second);
				TestEqual(TEXT("Back to the first"), Controller->GoBack(), First);
				TestEqual(TEXT("Forward to the second"), Controller->GoForward(), Second);
				TestEqual(TEXT("Forward to the third"), Controller->GoForward(), Third);
			});

			It("Stays put at either end of the history", [this]
			{
				const RowHandle First = Controller->NavigateTo({ .TargetRow = AddTarget(TEXT("A")) });

				TestEqual(TEXT("Go back"), Controller->GoBack(), InvalidRowHandle);
				TestEqual(TEXT("Go forward"), Controller->GoForward(), InvalidRowHandle);
				TestEqual(TEXT("Current view scope row"), Controller->GetCurrentViewScopeRow(), First);
				TestEqual(TEXT("History length"), GetHistoryLength(), 1);
			});

			It("Moves HistoryLength along with the current view scope", [this]
			{
				Controller->NavigateTo({ .TargetRow = AddTarget(TEXT("A")) });
				TestEqual(TEXT("After one navigation"), GetHistoryLength(), 1);

				Controller->NavigateTo({ .TargetRow = AddTarget(TEXT("B")) });
				TestEqual(TEXT("After two navigations"), GetHistoryLength(), 2);

				Controller->GoBack();
				TestEqual(TEXT("After going back"), GetHistoryLength(), 1);

				Controller->GoForward();
				TestEqual(TEXT("After going forward"), GetHistoryLength(), 2);
			});

			It("Broadcasts a change on the history row", [this]
			{
				Controller->NavigateTo({ .TargetRow = AddTarget(TEXT("A")) });
				Controller->NavigateTo({ .TargetRow = AddTarget(TEXT("B")) });

				int32 BroadcastCount = 0;
				FDelegateHandle DelegateHandle;
				if (FOnNavigationRowChangedColumn* ChangedColumn = DataStorage->GetColumn<FOnNavigationRowChangedColumn>(ContextRow))
				{
					DelegateHandle = ChangedColumn->OnRowChanged->AddLambda([&BroadcastCount](RowHandle) { ++BroadcastCount; });
				}

				Controller->GoBack();
				TestEqual(TEXT("Broadcast count after going back"), BroadcastCount, 1);

				Controller->GoForward();
				TestEqual(TEXT("Broadcast count after going forward"), BroadcastCount, 2);

				// Running off the end of the history isn't a change.
				Controller->GoForward();
				TestEqual(TEXT("Broadcast count after a no-op"), BroadcastCount, 2);

				if (FOnNavigationRowChangedColumn* ChangedColumn = DataStorage->GetColumn<FOnNavigationRowChangedColumn>(ContextRow))
				{
					ChangedColumn->OnRowChanged->Remove(DelegateHandle);
				}
			});

			It("Truncates the forward history when navigating from an earlier view scope", [this]
			{
				const RowHandle First = Controller->NavigateTo({ .TargetRow = AddTarget(TEXT("A")) });
				const RowHandle Second = Controller->NavigateTo({ .TargetRow = AddTarget(TEXT("B")) });
				Controller->GoBack();

				const RowHandle Third = Controller->NavigateTo({ .TargetRow = AddTarget(TEXT("C")) });

				TestFalse(TEXT("Truncated view scope is available"), DataStorage->IsRowAvailable(Second));
				TestEqual(TEXT("Current view scope row"), Controller->GetCurrentViewScopeRow(), Third);
				TestTrue(TEXT("Can go back"), Controller->CanGoBack());
				TestFalse(TEXT("Can go forward"), Controller->CanGoForward());
				TestEqual(TEXT("History length"), GetHistoryLength(), 2);
				TestEqual(TEXT("Go back"), Controller->GoBack(), First);
			});

			It("Truncates every view scope ahead of the current one", [this]
			{
				Controller->NavigateTo({ .TargetRow = AddTarget(TEXT("A")) });
				const RowHandle Second = Controller->NavigateTo({ .TargetRow = AddTarget(TEXT("B")) });
				const RowHandle Third = Controller->NavigateTo({ .TargetRow = AddTarget(TEXT("C")) });

				Controller->GoBack();
				Controller->GoBack();
				Controller->NavigateTo({ .TargetRow = AddTarget(TEXT("D")) });

				TestFalse(TEXT("Second view scope is available"), DataStorage->IsRowAvailable(Second));
				TestFalse(TEXT("Third view scope is available"), DataStorage->IsRowAvailable(Third));
				TestFalse(TEXT("Can go forward"), Controller->CanGoForward());
			});
		});

		Describe("A controller that cannot reach its state", [this]
		{
			It("Does nothing without data storage", [this]
			{
				AddExpectedErrorPlain(TEXT("Navigation Controller has no data storage!"),
					EAutomationExpectedErrorFlags::Contains, 3);

				FNavigationController Detached(nullptr, InvalidRowHandle);

				TestNull(TEXT("History column"), Detached.GetHistory());
				TestEqual(TEXT("Current view scope row"), Detached.GetCurrentViewScopeRow(), InvalidRowHandle);
				TestFalse(TEXT("Can go back"), Detached.CanGoBack());
				TestFalse(TEXT("Can go forward"), Detached.CanGoForward());
				TestEqual(TEXT("Navigate to"), Detached.NavigateTo({ .TargetRow = { 1 } }), InvalidRowHandle);
				TestEqual(TEXT("Go back"), Detached.GoBack(), InvalidRowHandle);
				TestEqual(TEXT("Go forward"), Detached.GoForward(), InvalidRowHandle);
			});

			It("Does nothing when its row has no history column", [this]
			{
				AddExpectedErrorPlain(TEXT("No history column found!"),
					EAutomationExpectedErrorFlags::Contains, 1);

				const RowHandle Target = AddTarget(TEXT("A"));
				FNavigationController Misplaced(DataStorage, Target);

				TestNull(TEXT("History column"), Misplaced.GetHistory());
				TestEqual(TEXT("Current view scope row"), Misplaced.GetCurrentViewScopeRow(), InvalidRowHandle);
				TestFalse(TEXT("Can go back"), Misplaced.CanGoBack());
				TestEqual(TEXT("Navigate to"), Misplaced.NavigateTo({ .TargetRow = Target }), InvalidRowHandle);
				TestEqual(TEXT("Go back"), Misplaced.GoBack(), InvalidRowHandle);
				TestEqual(TEXT("Go forward"), Misplaced.GoForward(), InvalidRowHandle);
			});
		});
	}
} // namespace UE::Editor::DataStorage::NavigationContext::Tests

#endif // WITH_AUTOMATION_TESTS
