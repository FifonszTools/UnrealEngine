// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "DataStorage/Features.h"
#include "Deletion/DeletionOperationSystem.h"
#include "Elements/Framework/TypedElementQueryBuilder.h"
#include "Elements/Interfaces/TypedElementDataStorageInterface.h"
#include "Standard/StandardOperationSystems.h"
#include "TedsActionColumns.h"
#include "TedsActionsTestTypes.h"
#include "TedsActionSystem.h"
#include "TedsOperationColumns.h"
#include "TedsOperationInput.h"
#include "TedsStandardActions.h"
#include "UObject/UObjectGlobals.h"

#define LOCTEXT_NAMESPACE "TedsActionSystemSpec"

namespace UE::Editor::DataStorage::Actions::Tests
{
	BEGIN_DEFINE_SPEC(FTedsActionSystemSpec,
		"Editor.DataStorage.Actions.ActionSystem",
		EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

		const FName TestActionName = TEXT("TedsActionsTest_Verb");
		const FName OtherActionName = TEXT("TedsActionsTest_OtherVerb");
		const FName TargetTableName = TEXT("TestTable_TedsActionsTargets");

		ICoreProvider* Storage = nullptr;
		UActionSystem* ActionSystem = nullptr;
		/** The test action's operations go in the Select system, and other actions' in the Browse system; the test operations only accept test rows. */
		USelectOperationSystem* OperationSystem = nullptr;
		UBrowseOperationSystem* OtherSystem = nullptr;

		const FName UntargetedTableName = TEXT("TestTable_TedsActionsUntargeted");
		TableHandle TargetTable = InvalidTableHandle;
		TableHandle UntargetedTable = InvalidTableHandle;
		TArray<RowHandle> RowsToRemove;

		/** Filled in by the test operation. */
		TArray<RowHandle> AppliedSources;
		TArray<FName> AppliedOperations;
		bool bSawOption = false;
		bool bHadTransaction = false;

		RowHandle AddTarget(bool bBlocked = false)
		{
			const RowHandle Row = Storage->AddRow(TargetTable);
			if (bBlocked)
			{
				Storage->AddColumn<FTedsActionsTestBlockedTag>(Row);
			}
			RowsToRemove.Add(Row);
			return Row;
		}

		RowHandle AddUntargeted()
		{
			const RowHandle Row = Storage->AddRow(UntargetedTable);
			RowsToRemove.Add(Row);
			return Row;
		}

		/** Input rows still alive for the test verb. */
		int32 CountTestInputRows()
		{
			using namespace UE::Editor::DataStorage::Queries;
			int32 Count = 0;
			const QueryHandle Query = Storage->RegisterQuery(
				Select().ReadOnly<FOperationSourceColumn>().Where().All<FSelectOperationTag>().Compile());
			Storage->RunQuery(Query, CreateDirectQueryCallbackBinding(
				[&Count](const IDirectQueryContext& Context, const FOperationSourceColumn*)
				{
					Count += static_cast<int32>(Context.GetRowCount());
				}));
			Storage->UnregisterQuery(Query);
			return Count;
		}

		static bool Probe(const ICoreProvider& InStorage, RowHandle Input)
		{
			return InStorage.HasColumns<FTedsActionsTestTargetTag>(Operations::Utilities::GetSourceRow(InStorage, Input));
		}

		static bool TestRow(ICoreProvider& InStorage, RowHandle Input)
		{
			const bool bBlocked = InStorage.HasColumns<FTedsActionsTestBlockedTag>(Operations::Utilities::GetSourceRow(InStorage, Input));
			if (FText* Description = Operations::Utilities::GetDescriptionPtr(InStorage, Input))
			{
				*Description = bBlocked ? INVTEXT("Blocked.") : INVTEXT("Run test verb.");
			}
			return !bBlocked;
		}

		/** Registers a test operation on the system, the test action's by default, and removes it after the test. */
		RowHandle AddTestOperation(UOperationSystem* System = nullptr, FName Name = TEXT("TedsActionsTestOperation"),
			int64 Priority = UOperationSystem::DefaultPriority)
		{
			const RowHandle Row = (System ? System : OperationSystem)->AddOperation(Name,
				[this, Name](ICoreProvider& InStorage, RowHandle Input) -> TOptional<Operations::FResult>
				{
					const RowHandle Source = Operations::Utilities::GetSourceRow(InStorage, Input);
					AppliedSources.Add(Source);
					AppliedOperations.Add(Name);
					bSawOption |= InStorage.HasColumns<FTedsActionsTestOptionTag>(Input);
					bHadTransaction |= GUndo != nullptr;
					Operations::FResult Result;
					Result.Changed.Add(Source);
					return Result;
				},
				&TestRow, &Probe, Priority);
			RowsToRemove.Add(Row);
			return Row;
		}

		RowHandle RegisterTestAction(bool bTransacted = false)
		{
			return ActionSystem->RegisterAction(FActionDescription{
				.Name = TestActionName,
				.OperationSystem = USelectOperationSystem::StaticClass(),
				.Label = INVTEXT("Test Verb"),
				.bTransacted = bTransacted });
		}

		RowHandle RegisterOtherAction()
		{
			return ActionSystem->RegisterAction(FActionDescription{
				.Name = OtherActionName,
				.OperationSystem = UBrowseOperationSystem::StaticClass(),
				.Label = INVTEXT("Other Test Verb") });
		}

	END_DEFINE_SPEC(FTedsActionSystemSpec)

	void FTedsActionSystemSpec::Define()
	{
		BeforeEach([this]()
			{
				Storage = GetMutableDataStorageFeature<ICoreProvider>(StorageFeatureName);
				if (!TestNotNull(TEXT("Storage"), Storage))
				{
					return;
				}
				ActionSystem = Storage->FindFactory<UActionSystem>();
				OperationSystem = Storage->FindFactory<USelectOperationSystem>();
				OtherSystem = Storage->FindFactory<UBrowseOperationSystem>();
				TestTrueExpr(ActionSystem != nullptr);
				TestTrueExpr(OperationSystem != nullptr);
				TestTrueExpr(OtherSystem != nullptr);

				TargetTable = Storage->FindTable(TargetTableName);
				if (TargetTable == InvalidTableHandle)
				{
					TargetTable = Storage->RegisterTable<FTedsActionsTestTargetTag>(TargetTableName);
				}
				UntargetedTable = Storage->FindTable(UntargetedTableName);
				if (UntargetedTable == InvalidTableHandle)
				{
					UntargetedTable = Storage->RegisterTable<FTedsActionsTestOptionTag>(UntargetedTableName);
				}
				AppliedSources.Reset();
				AppliedOperations.Reset();
				bSawOption = false;
				bHadTransaction = false;
			});

		AfterEach([this]()
			{
				if (ActionSystem)
				{
					ActionSystem->UnregisterAction(TestActionName);
					ActionSystem->UnregisterAction(OtherActionName);
				}
				for (RowHandle Row : RowsToRemove)
				{
					if (Storage->IsRowAvailable(Row))
					{
						Storage->RemoveRow(Row);
					}
				}
				RowsToRemove.Reset();
			});

		Describe("Registration", [this]()
			{
				It("Registers the standard actions", [this]()
					{
						TestTrueExpr(ActionSystem->FindAction(Standard::Open) != InvalidRowHandle);
						TestTrueExpr(ActionSystem->FindAction(Standard::Browse) != InvalidRowHandle);
						TestTrueExpr(ActionSystem->FindAction(Standard::Focus) != InvalidRowHandle);
						TestTrueExpr(ActionSystem->FindAction(Standard::Select) != InvalidRowHandle);
						TestTrueExpr(ActionSystem->FindAction(Standard::Delete) != InvalidRowHandle);
						TestTrueExpr(Storage->HasColumns<FTransactedTag>(ActionSystem->FindAction(Standard::Delete)));
					});

				It("Returns the existing row when a name is registered twice", [this]()
					{
						const RowHandle First = RegisterTestAction();
						TestTrueExpr(First != InvalidRowHandle);
						TestEqual("Second registration", RegisterTestAction(), First);
						TestEqual("FindAction", ActionSystem->FindAction(TestActionName), First);
						TestTrueExpr(ActionSystem->GetOperationSystem(First) == OperationSystem);
					});

				It("Forgets unregistered actions", [this]()
					{
						const RowHandle Row = RegisterTestAction();
						ActionSystem->UnregisterAction(TestActionName);
						TestEqual("FindAction", ActionSystem->FindAction(TestActionName), InvalidRowHandle);
						TestFalse("Row removed", Storage->IsRowAvailable(Row));
					});
			});

		Describe("GetActions", [this]()
			{
				It("Lists an action only for rows one of its operations accepts", [this]()
					{
						const RowHandle Action = RegisterTestAction();
						AddTestOperation();
						const RowHandle Target = AddTarget();
						const RowHandle Other = AddUntargeted();

						TArray<RowHandle> Found;
						ActionSystem->GetActions(Found, FRowHandleArrayView({ Target }, FRowHandleArrayView::EFlags::None));
						TestTrueExpr(Found.Contains(Action));

						ActionSystem->GetActions(Found, FRowHandleArrayView({ Other }, FRowHandleArrayView::EFlags::None));
						TestFalseExpr(Found.Contains(Action));

						ActionSystem->GetActions(Found, FRowHandleArrayView({ Other, Target }, FRowHandleArrayView::EFlags::None));
						TestTrueExpr(Found.Contains(Action));
					});

				It("Ignores operations registered in another operation system", [this]()
					{
						const RowHandle Action = RegisterTestAction();
						AddTestOperation(OtherSystem);
						const RowHandle Target = AddTarget();

						TArray<RowHandle> Found;
						ActionSystem->GetActions(Found, FRowHandleArrayView({ Target }, FRowHandleArrayView::EFlags::None));
						TestFalseExpr(Found.Contains(Action));
					});

				It("Finds operations registered through a purpose-specific system", [this]()
					{
						UDeletionOperationSystem* Deletion = Storage->FindFactory<UDeletionOperationSystem>();
						TestTrueExpr(Deletion != nullptr);
						const RowHandle Operation = Deletion->AddOperation(TEXT("TedsActionsTestDelete"),
							[this](ICoreProvider& InStorage, RowHandle Input) -> TOptional<Operations::FResult>
							{
								AppliedSources.Add(Operations::Utilities::GetSourceRow(InStorage, Input));
								return Operations::FResult();
							},
							&TestRow, &Probe);
						RowsToRemove.Add(Operation);
						const RowHandle Target = AddTarget();

						const RowHandle Delete = ActionSystem->FindAction(Standard::Delete);
						TArray<RowHandle> Found;
						ActionSystem->GetActions(Found, FRowHandleArrayView({ Target }, FRowHandleArrayView::EFlags::None));
						TestTrueExpr(Found.Contains(Delete));

						const FReport Report = ActionSystem->Apply(Delete, FRowHandleArrayView({ Target }, FRowHandleArrayView::EFlags::None));
						TestEqual("Applied", Report.NumApplied, 1);
						TestTrueExpr(AppliedSources.Num() == 1 && AppliedSources[0] == Target);
					});
			});

		Describe("Test", [this]()
			{
				It("Reports per row whether the action can run and why", [this]()
					{
						const RowHandle Action = RegisterTestAction();
						AddTestOperation();
						const RowHandle Good = AddTarget();
						const RowHandle Blocked = AddTarget(true);

						TArray<FRowOutcome> Outcomes;
						ActionSystem->Test(Outcomes, Action, FRowHandleArrayView({ Good, Blocked }, FRowHandleArrayView::EFlags::None));
						if (TestEqual("Outcome count", Outcomes.Num(), 2))
						{
							TestEqual("First source", Outcomes[0].Source, Good);
							TestTrue("First passes", Outcomes[0].bSuccess);
							TestEqual("First description", Outcomes[0].Description.ToString(), FString(TEXT("Run test verb.")));
							TestEqual("Second source", Outcomes[1].Source, Blocked);
							TestFalse("Second fails", Outcomes[1].bSuccess);
							TestEqual("Second description", Outcomes[1].Description.ToString(), FString(TEXT("Blocked.")));
						}
						TestTrue("Test changes nothing", AppliedSources.IsEmpty());
					});
			});

		Describe("Apply", [this]()
			{
				It("Runs only on rows that pass the test and reports the changes", [this]()
					{
						const RowHandle Action = RegisterTestAction();
						AddTestOperation();
						const RowHandle Good = AddTarget();
						const RowHandle Blocked = AddTarget(true);

						const FReport Report = ActionSystem->Apply(Action, FRowHandleArrayView({ Good, Blocked }, FRowHandleArrayView::EFlags::None));
						TestEqual("Applied", Report.NumApplied, 1);
						TestTrueExpr(AppliedSources.Num() == 1 && AppliedSources[0] == Good);
						TestTrueExpr(Report.Changes.Changed.Contains(Good));
						if (TestEqual("Outcome count", Report.Rows.Num(), 2))
						{
							TestTrue("Good applied", Report.Rows[0].bSuccess);
							TestFalse("Blocked skipped", Report.Rows[1].bSuccess);
							TestEqual("Blocked description", Report.Rows[1].Description.ToString(), FString(TEXT("Blocked.")));
						}
					});

				It("Passes option tags to the operation", [this]()
					{
						const RowHandle Action = RegisterTestAction();
						AddTestOperation();
						const RowHandle Target = AddTarget();

						ActionSystem->Apply(Action, FRowHandleArrayView({ Target }, FRowHandleArrayView::EFlags::None));
						TestFalse("No option by default", bSawOption);

						const UScriptStruct* Option = FTedsActionsTestOptionTag::StaticStruct();
						ActionSystem->Apply(Action, FRowHandleArrayView({ Target }, FRowHandleArrayView::EFlags::None), { Option });
						TestTrue("Option seen", bSawOption);
					});

				It("Wraps transacted actions in a transaction", [this]()
					{
						const RowHandle Target = AddTarget();
						AddTestOperation();

						const RowHandle Plain = RegisterTestAction(false);
						ActionSystem->Apply(Plain, FRowHandleArrayView({ Target }, FRowHandleArrayView::EFlags::None));
						TestFalse("No transaction", bHadTransaction);
						ActionSystem->UnregisterAction(TestActionName);

						const RowHandle Transacted = RegisterTestAction(true);
						ActionSystem->Apply(Transacted, FRowHandleArrayView({ Target }, FRowHandleArrayView::EFlags::None));
						TestTrue("Transaction open during apply", bHadTransaction);
					});

				It("Leaves no input rows behind", [this]()
					{
						const RowHandle Action = RegisterTestAction();
						AddTestOperation();
						const RowHandle Target = AddTarget();

						TArray<RowHandle> Found;
						ActionSystem->GetActions(Found, FRowHandleArrayView({ Target }, FRowHandleArrayView::EFlags::None));
						TArray<FRowOutcome> Outcomes;
						ActionSystem->Test(Outcomes, Action, FRowHandleArrayView({ Target }, FRowHandleArrayView::EFlags::None));
						ActionSystem->Apply(Action, FRowHandleArrayView({ Target }, FRowHandleArrayView::EFlags::None));
						ActionSystem->GetDefaultAction(Target, { TestActionName });
						TArray<RowHandle> Operations;
						ActionSystem->GetOperations(Operations, Action, Target);
						TestEqual("Input rows", CountTestInputRows(), 0);
					});
			});

		Describe("GetDefaultAction", [this]()
			{
				It("Returns the first preferred action with an operation for the row", [this]()
					{
						const RowHandle Action = RegisterTestAction();
						const RowHandle Other = RegisterOtherAction();
						const RowHandle Target = AddTarget();
						const RowHandle Untargeted = AddUntargeted();

						TestEqual("No operation yet", ActionSystem->GetDefaultAction(Target, { TestActionName, OtherActionName }), InvalidRowHandle);
						AddTestOperation();
						AddTestOperation(OtherSystem);
						TestEqual("Test verb first", ActionSystem->GetDefaultAction(Target, { TestActionName, OtherActionName }), Action);
						TestEqual("Other verb first", ActionSystem->GetDefaultAction(Target, { OtherActionName, TestActionName }), Other);
						TestEqual("Not preferred", ActionSystem->GetDefaultAction(Target, { Standard::Delete }), InvalidRowHandle);
						TestEqual("Row no operation accepts", ActionSystem->GetDefaultAction(Untargeted, { TestActionName }), InvalidRowHandle);
					});
			});

		Describe("Choosing an operation", [this]()
			{
				It("Lists the operations that accept a row in the order they're tried", [this]()
					{
						const RowHandle Action = RegisterTestAction();
						const RowHandle Low = AddTestOperation(nullptr, TEXT("TedsActionsTestLow"));
						const RowHandle High = AddTestOperation(nullptr, TEXT("TedsActionsTestHigh"), UOperationSystem::DefaultPriority + 1);
						Storage->AddColumn(Low, Operations::FLabelColumn{ .Value = INVTEXT("Low Editor") });
						const RowHandle Target = AddTarget();

						TArray<RowHandle> Found;
						ActionSystem->GetOperations(Found, Action, Target);
						TestTrueExpr(Found.Num() == 2 && Found[0] == High && Found[1] == Low);
						TestEqual("Label", ActionSystem->GetOperationLabel(Low).ToString(), FString(TEXT("Low Editor")));
						TestEqual("Name without a label", ActionSystem->GetOperationLabel(High).ToString(), FString(TEXT("TedsActionsTestHigh")));

						ActionSystem->GetOperations(Found, Action, AddUntargeted());
						TestTrueExpr(Found.IsEmpty());
					});

				It("Runs only the chosen operation", [this]()
					{
						const RowHandle Action = RegisterTestAction();
						const RowHandle Low = AddTestOperation(nullptr, TEXT("TedsActionsTestLow"));
						AddTestOperation(nullptr, TEXT("TedsActionsTestHigh"), UOperationSystem::DefaultPriority + 1);
						const RowHandle Target = AddTarget();

						ActionSystem->Apply(Action, FRowHandleArrayView({ Target }, FRowHandleArrayView::EFlags::None));
						TestTrueExpr(AppliedOperations.Num() == 1 && AppliedOperations[0] == TEXT("TedsActionsTestHigh"));

						AppliedOperations.Reset();
						TArray<FRowOutcome> Outcomes;
						ActionSystem->Test(Outcomes, Action, FRowHandleArrayView({ Target }, FRowHandleArrayView::EFlags::None), Low);
						TestTrueExpr(Outcomes.Num() == 1 && Outcomes[0].bSuccess);
						const FReport Report = ActionSystem->Apply(Action, FRowHandleArrayView({ Target }, FRowHandleArrayView::EFlags::None), {}, Low);
						TestEqual("Applied", Report.NumApplied, 1);
						TestTrueExpr(AppliedOperations.Num() == 1 && AppliedOperations[0] == TEXT("TedsActionsTestLow"));
					});
			});
	}
}

#undef LOCTEXT_NAMESPACE

#endif // WITH_AUTOMATION_TESTS
