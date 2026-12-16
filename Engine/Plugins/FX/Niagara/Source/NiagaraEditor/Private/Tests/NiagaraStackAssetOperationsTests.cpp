// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#include "AssetOperations/NiagaraGraphAssetOperations.h"
#if WITH_DEV_AUTOMATION_TESTS

#include "AssetOperations/NiagaraHandleConversions.h"
#include "AssetOperations/NiagaraParameterBindingAssetOperations.h"
#include "AssetOperations/NiagaraScratchPadAssetOperations.h"
#include "AssetOperations/NiagaraSimulationStageAssetOperations.h"
#include "AssetOperations/NiagaraStackAssetOperations.h"
#include "AssetOperations/NiagaraStackAssetOperationsInternal.h"
#include "AssetOperations/NiagaraSystemAssetOperations.h"
#include "EdGraph/EdGraph.h"
#include "EdGraphSchema_Niagara.h"
#include "Editor.h"
#include "Editor/Transactor.h"
#include "INiagaraEditorTypeUtilities.h"
#include "MaterialDomain.h"
#include "Materials/Material.h"
#include "Materials/MaterialInterface.h"
#include "Misc/ScopeExit.h"
#include "NiagaraAssetOperationsTestUtilities.h"
#include "NiagaraConstants.h"
#include "NiagaraDataInterfaceColorCurve.h"
#include "NiagaraDataInterfaceCurve.h"
#include "NiagaraDataInterfaceGrid2DCollection.h"
#include "NiagaraDataInterfaceGrid2DCollectionReader.h"
#include "NiagaraEditorModule.h"
#include "NiagaraEditorTestUtilities.h"
#include "NiagaraEditorUtilities.h"
#include "NiagaraEmitter.h"
#include "NiagaraEmitterHandle.h"
#include "NiagaraGraph.h"
#include "NiagaraNodeAssignment.h"
#include "NiagaraNodeCustomHlsl.h"
#include "NiagaraNodeInput.h"
#include "NiagaraNodeOutput.h"
#include "NiagaraNodeParameterMapGet.h"
#include "NiagaraNodeParameterMapSet.h"
#include "NiagaraParameterDefinitions.h"
#include "NiagaraParameterMapHistory.h"
#include "NiagaraScratchPadContainer.h"
#include "NiagaraScript.h"
#include "NiagaraScriptMergeManager.h"
#include "NiagaraScriptRuntimeData.h"
#include "NiagaraScriptSource.h"
#include "NiagaraScriptVariable.h"
#include "NiagaraSimulationStageBase.h"
#include "NiagaraSpriteRendererProperties.h"
#include "NiagaraSystem.h"
#include "NiagaraSystemEditorData.h"
#include "NiagaraVariant.h"
#include "ScopedTransaction.h"
#include "StructUtils/StructView.h"
#include "Toolkits/SystemToolkitModes/NiagaraSystemToolkitModeBase.h"
#include "UObject/StrongObjectPtr.h"
#include "UpgradeNiagaraScriptResults.h"
#include "ViewModels/NiagaraCurveSelectionViewModel.h"
#include "ViewModels/NiagaraEmitterHandleViewModel.h"
#include "ViewModels/NiagaraParameterPanelViewModel.h"
#include "ViewModels/NiagaraScratchPadScriptViewModel.h"
#include "ViewModels/NiagaraScratchPadViewModel.h"
#include "ViewModels/NiagaraSystemViewModel.h"
#include "ViewModels/Stack/NiagaraParameterHandle.h"
#include "ViewModels/Stack/NiagaraStackFunctionInput.h"
#include "ViewModels/Stack/NiagaraStackGraphUtilities.h"
#include "ViewModels/Stack/NiagaraStackModuleItem.h"
#include "ViewModels/Stack/NiagaraStackScriptItemGroup.h"
#include "ViewModels/Stack/NiagaraStackViewModel.h"


BEGIN_DEFINE_SPEC(FNiagaraModuleAssetOperationsSpec, "Niagara.Editor.AssetOperations.Modules",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	TStrongObjectPtr<UNiagaraEmitter> BaseEmitter;
	TStrongObjectPtr<UNiagaraSystem> System;
	TSharedPtr<FNiagaraSystemViewModel> Model;
	UNiagaraGraph* Graph = nullptr;
	UNiagaraNodeOutput* Output = nullptr;
	UNiagaraNodeAssignment* Module = nullptr;
	/** Made while Module is in its stack, as a removed module's node gives no handle. */
	FNiagaraModuleHandle ModuleHandle;
	UNiagaraNodeAssignment* PreviousModule = nullptr;
	UNiagaraNodeAssignment* NextModule = nullptr;
	FGuid InheritedModuleId;
	FGuid EmitterId;
	FDelegateHandle EnabledDelegateHandle;
	FDelegateHandle RemovedDelegateHandle;
	int32 GlobalEnabledNotifications = 0;
	int32 GlobalRemovalNotifications = 0;
	bool bNotificationInsideTransaction = false;
	TArray<UObject*> RemovedModuleDataInterfaces;
	UNiagaraSpriteRendererProperties* Sprite = nullptr;
	UNiagaraNodeOutput* UpdateOutput = nullptr;
	FNiagaraVariable RemovalColor;

	const FNiagaraEmitterHandle& GetEmitterHandle() const { return System->GetEmitterHandles()[0]; }
	void CreateModel(bool bReadOnly = false, bool bProcessingOnly = false);
	UNiagaraStackModuleItem* FindModuleItem(FGuid Id, bool bSystemStack = false);
	TArray<FGuid> GetModuleOrder();
END_DEFINE_SPEC(FNiagaraModuleAssetOperationsSpec)

void FNiagaraModuleAssetOperationsSpec::CreateModel(bool bReadOnly, bool bProcessingOnly)
{
	const FGuid ModuleId = Module->NodeGuid;
	const FGuid PreviousId = PreviousModule->NodeGuid;
	const FGuid NextId = NextModule->NodeGuid;
	FNiagaraSystemViewModelOptions Options;
	Options.bCanAutoCompile = false;
	Options.bCanSimulate = false;
	Options.bCompileForEdit = false;
	Options.MessageLogGuid = FGuid::NewGuid();
	Options.bIsReadOnly = bReadOnly;
	Options.bIsForDataProcessingOnly = bProcessingOnly;
	Model = MakeShared<FNiagaraSystemViewModel>();
	Model->Initialize(*System, Options);
	Graph = CastChecked<UNiagaraScriptSource>(System->GetEmitterHandles()[0].GetEmitterData()->GraphSource)->NodeGraph;
	Output = Graph->FindOutputNode(ENiagaraScriptUsage::EmitterSpawnScript);
	Module = CastChecked<UNiagaraNodeAssignment>(&FindModuleItem(ModuleId)->GetModuleNode());
	ModuleHandle = NiagaraAssetOperationsTests::ModuleOf(*System, *Module);
	PreviousModule = CastChecked<UNiagaraNodeAssignment>(&FindModuleItem(PreviousId)->GetModuleNode());
	NextModule = CastChecked<UNiagaraNodeAssignment>(&FindModuleItem(NextId)->GetModuleNode());
}

UNiagaraStackModuleItem* FNiagaraModuleAssetOperationsSpec::FindModuleItem(FGuid Id, bool bSystemStack)
{
	UNiagaraStackViewModel* Stack = bSystemStack ? Model->GetSystemStackViewModel()
		: Model->GetEmitterHandleViewModelById(EmitterId)->GetEmitterStackViewModel();
	TArray<UNiagaraStackModuleItem*> Items;
	Stack->GetRootEntry()->GetUnfilteredChildrenOfType(Items, true);
	for (UNiagaraStackModuleItem* Item : Items)
	{
		if (Item->GetModuleNode().NodeGuid == Id)
		{
			return Item;
		}
	}
	AddError(TEXT("Expected module was not found in the stack"));
	return nullptr;
}

TArray<FGuid> FNiagaraModuleAssetOperationsSpec::GetModuleOrder()
{
	TArray<UNiagaraNodeFunctionCall*> Modules;
	FNiagaraStackGraphUtilities::GetOrderedModuleNodes(*Output, Modules);
	TArray<FGuid> Result;
	for (UNiagaraNodeFunctionCall* Node : Modules)
	{
		Result.Add(Node->NodeGuid);
	}
	return Result;
}

void FNiagaraModuleAssetOperationsSpec::Define()
{
	using namespace UE::Niagara::AssetOperations;
	using namespace NiagaraAssetOperationsTests;

	BeforeEach([this]()
	{
		// These tests require a disposable editor session because they clear its undo history.
		GEditor->Trans->Reset(NSLOCTEXT("NiagaraModuleAssetOperationsTests", "Setup", "Module asset operations test setup"));
		BaseEmitter.Reset(FNiagaraEditorTestUtilities::CreateEmptyTestEmitter());
		UNiagaraGraph* BaseGraph = CastChecked<UNiagaraScriptSource>(BaseEmitter->GetLatestEmitterData()->GraphSource)->NodeGraph;
		UNiagaraNodeOutput* BaseOutput = BaseGraph->FindOutputNode(ENiagaraScriptUsage::EmitterSpawnScript);
		InheritedModuleId = AddAssignment(*BaseOutput, "Emitter.InheritedValue")->NodeGuid;
		System.Reset(FNiagaraEditorTestUtilities::CreateTestSystemForEmitter(BaseEmitter.Get()));
		const FNiagaraEmitterHandle& EmitterHandle = System->GetEmitterHandles()[0];
		EmitterId = EmitterHandle.GetId();
		Graph = CastChecked<UNiagaraScriptSource>(EmitterHandle.GetEmitterData()->GraphSource)->NodeGraph;
		Output = Graph->FindOutputNode(ENiagaraScriptUsage::EmitterSpawnScript);
		PreviousModule = AddAssignment(*Output, "Emitter.BeforeValue");
		Module = AddAssignment(*Output, "Emitter.ModuleValue");
		ModuleHandle = ModuleOf(*System, *Module);
		NextModule = AddAssignment(*Output, "Emitter.AfterValue");
		GlobalEnabledNotifications = 0;
		GlobalRemovalNotifications = 0;
		bNotificationInsideTransaction = false;
		EnabledDelegateHandle = OnModuleEnabledChanged().AddLambda([this](UNiagaraSystem& OwningSystem, const FNiagaraModuleHandle& ChangedModule)
		{
			++GlobalEnabledNotifications;
			TestTrue(TEXT("The enabled change identifies its system"), &OwningSystem == System.Get());
			bNotificationInsideTransaction = GEditor->IsTransactionActive();
		});
		RemovedDelegateHandle = OnModuleRemoved().AddLambda(
			[this](UNiagaraSystem& OwningSystem, const FNiagaraModuleHandle& RemovedModule, const TArray<UObject*>& RemovedObjects)
		{
			++GlobalRemovalNotifications;
			bNotificationInsideTransaction = GEditor->IsTransactionActive();
			TestTrue(TEXT("Removal identifies its system"), &OwningSystem == System.Get());
			TestTrue(TEXT("Removal identifies its module"), ModuleHandle.IsValid() && RemovedModule == ModuleHandle);
			RemovedModuleDataInterfaces = RemovedObjects;
		});
	});

	AfterEach([this]()
	{
		OnModuleEnabledChanged().Remove(EnabledDelegateHandle);
		OnModuleRemoved().Remove(RemovedDelegateHandle);
		RemovedModuleDataInterfaces.Reset();
		if (Model)
		{
			Model->Cleanup();
			Model.Reset();
		}
		System->KillAllActiveCompilations();
		// The shared merge cache must not retain keys for transient fixture emitters after teardown.
		FNiagaraScriptMergeManager::Get()->ClearMergeAdapterCache();
		System.Reset();
		BaseEmitter.Reset();
		GEditor->Trans->Reset(NSLOCTEXT("NiagaraModuleAssetOperationsTests", "Teardown", "Module asset operations test teardown"));
	});

	It("Native enable affects the whole module group and remains undoable", [this]()
	{
		UNiagaraNodeInput* Input = AddCurveInput(*Module, "Curve");
		UNiagaraNodeParameterMapSet* Overrides = FNiagaraStackGraphUtilities::GetStackFunctionOverrideNode(*Module);
		SetModuleEnabled(*System, ModuleOf(*System, *Module), false);
		for (UNiagaraNode* Node : TArray<UNiagaraNode*>{Module, Overrides, Input})
		{
			TestEqual(TEXT("Every module node is disabled"), Node->GetDesiredEnabledState(), ENodeEnabledState::Disabled);
		}
		TestEqual(TEXT("Neighbor remains enabled"), NextModule->GetDesiredEnabledState(), ENodeEnabledState::Enabled);
		TestEqual(TEXT("Native enable broadcasts once"), GlobalEnabledNotifications, 1);
		TestTrue(TEXT("Enable broadcasts within its transaction"), bNotificationInsideTransaction);
		TestTrue(TEXT("Undo enable succeeds"), GEditor->UndoTransaction());
		for (UNiagaraNode* Node : TArray<UNiagaraNode*>{Module, Overrides, Input})
		{
			TestEqual(TEXT("Undo restores every module node"), Node->GetDesiredEnabledState(), ENodeEnabledState::Enabled);
		}
		TestTrue(TEXT("Redo enable succeeds"), GEditor->RedoTransaction());
		TestEqual(TEXT("Redo disables the input"), Input->GetDesiredEnabledState(), ENodeEnabledState::Disabled);

		int32 RecompileNotifications = 0;
		const FDelegateHandle Handle = UE::Niagara::AssetOperations::OnGraphChanged().AddLambda([this, &RecompileNotifications](const UNiagaraGraph& ChangedGraph, const FEdGraphEditAction& InAction)
		{
			if (&ChangedGraph == Graph && (InAction.Action & GRAPHACTION_GenericNeedsRecompile) != 0)
			{
				++RecompileNotifications;
			}
		});
		SetModuleEnabled(*System, ModuleOf(*System, *Module), false);
		UE::Niagara::AssetOperations::OnGraphChanged().Remove(Handle);
		TestEqual(TEXT("Same-value enable still notifies"), RecompileNotifications, 1);
		TestEqual(TEXT("Repeated setter also publishes its operation"), GlobalEnabledNotifications, 2);
		SetModuleEnabled(*System, ModuleOf(*System, *Module), true);
		for (UNiagaraNode* Node : TArray<UNiagaraNode*>{Module, Overrides, Input})
		{
			TestEqual(TEXT("Native enable restores every module node"), Node->GetDesiredEnabledState(), ENodeEnabledState::Enabled);
		}
	});

	It("Native removal preserves neighbors and restores graph and rapid iteration state through undo redo", [this]()
	{
		UNiagaraNodeInput* ParameterInput = AddCurveInput(*Module, "ParameterCurve");
		UNiagaraNodeInput* AttributeInput = AddCurveInput(*Module, "AttributeCurve");
		AttributeInput->Usage = ENiagaraInputNodeUsage::Attribute;
		UNiagaraNodeInput* UnrelatedInput = AddCurveInput(*PreviousModule, "UnrelatedCurve");
		const TArray<FGuid> InitialOrder = GetModuleOrder();
		TArray<FGuid> RemovedOrder = InitialOrder;
		RemovedOrder.Remove(Module->NodeGuid);
		const FVersionedNiagaraEmitter Emitter = System->GetEmitterHandles()[0].GetInstance();
		UNiagaraScript* Script = Emitter.GetEmitterData()->EmitterSpawnScriptProps.Script;
		const FNiagaraVariable RapidParameter = FNiagaraStackGraphUtilities::CreateRapidIterationParameter(
			Emitter.Emitter->GetUniqueEmitterName(), Script->GetUsage(),
			FName(*(Module->GetFunctionName() + TEXT(".ModuleValue"))), FNiagaraTypeDefinition::GetFloatDef());
		Script->RapidIterationParameters.SetParameterValue<float>(17.5f, RapidParameter, true);
		FNiagaraStackGraphUtilities::CleanUpStaleRapidIterationParameters(*Script, Emitter);
		TestTrue(TEXT("Rapid parameter belongs to the existing module"), Script->RapidIterationParameters.IndexOf(RapidParameter) != INDEX_NONE);

		TestTrue(TEXT("Native removal succeeds"), RemoveModule(*System, ModuleOf(*System, *Module)));
		TestTrue(TEXT("Stack reconnects its neighbors"), GetModuleOrder() == RemovedOrder);
		TestFalse(TEXT("Module is removed from the graph"), Graph->Nodes.Contains(Module));
		TestFalse(TEXT("Parameter input is removed"), Graph->Nodes.Contains(ParameterInput));
		TestFalse(TEXT("Attribute input is removed"), Graph->Nodes.Contains(AttributeInput));
		TestTrue(TEXT("Unrelated input is preserved"), Graph->Nodes.Contains(UnrelatedInput));
		TestTrue(TEXT("Only parameter DIs are reported"), RemovedModuleDataInterfaces == TArray<UObject*>{ParameterInput->GetDataInterface()});
		FNiagaraStackGraphUtilities::CleanUpStaleRapidIterationParameters(*Script, Emitter);
		TestEqual(TEXT("Stale rapid parameter is cleaned up"), Script->RapidIterationParameters.IndexOf(RapidParameter), INDEX_NONE);
		TestEqual(TEXT("Native removal broadcasts once"), GlobalRemovalNotifications, 1);
		TestTrue(TEXT("Removal broadcasts within its transaction"), bNotificationInsideTransaction);

		TestTrue(TEXT("Undo removal succeeds"), GEditor->UndoTransaction());
		TestTrue(TEXT("Undo restores stack order"), GetModuleOrder() == InitialOrder);
		TestTrue(TEXT("Undo restores the input node"), Graph->Nodes.Contains(ParameterInput));
		TestEqual(TEXT("Undo restores owning-script rapid iteration value"),
			Script->RapidIterationParameters.GetParameterValue<float>(RapidParameter), 17.5f);
		TestTrue(TEXT("Redo removal succeeds"), GEditor->RedoTransaction());
		TestTrue(TEXT("Redo restores the remaining stack"), GetModuleOrder() == RemovedOrder);
		TestEqual(TEXT("Redo restores cleaned script state"), Script->RapidIterationParameters.IndexOf(RapidParameter), INDEX_NONE);
	});

	for (bool bShouldTransact : {true, false})
	{
		It(bShouldTransact ? "Native operations join an outer transaction" : "Opted out native operations record in an outer transaction",
			[this, bShouldTransact]()
		{
			const TArray<FGuid> InitialOrder = GetModuleOrder();
			{
				const FScopedTransaction Outer(NSLOCTEXT("NiagaraModuleAssetOperationsTests", "GroupedEdits", "Edit modules"));
				SetModuleEnabled(*System, ModuleOf(*System, *PreviousModule), false, bShouldTransact);
				TestTrue(TEXT("Grouped removal succeeds"), RemoveModule(*System, ModuleOf(*System, *Module), bShouldTransact));
			}
			TestTrue(TEXT("Undo grouped edits succeeds"), GEditor->UndoTransaction());
			TestTrue(TEXT("Undo restores module order"), GetModuleOrder() == InitialOrder);
			TestEqual(TEXT("Undo restores enabled state"), PreviousModule->GetDesiredEnabledState(), ENodeEnabledState::Enabled);
			TestTrue(TEXT("Redo grouped edits succeeds"), GEditor->RedoTransaction());
			TestFalse(TEXT("Redo removes module"), Graph->Nodes.Contains(Module));
			TestEqual(TEXT("Redo restores disabled state"), PreviousModule->GetDesiredEnabledState(), ENodeEnabledState::Disabled);
		});
	}

	It("Processing views track system handles across undo and redo", [this]()
	{
		CreateModel(false, true);
		TFunction<bool()> HandlesAreLive = [this]()
		{
			const TArray<FNiagaraEmitterHandle>& Handles = System->GetEmitterHandles();
			for (const TSharedRef<FNiagaraEmitterHandleViewModel>& HandleViewModel : Model->GetEmitterHandleViewModels())
			{
				const FNiagaraEmitterHandle* Handle = HandleViewModel->GetEmitterHandle();
				if (!Handles.ContainsByPredicate([Handle](const FNiagaraEmitterHandle& LiveHandle) { return &LiveHandle == Handle; }))
				{
					return false;
				}
			}
			return Model->GetEmitterHandleViewModels().Num() == Handles.Num();
		};
		{
			// Same shape as the external edit utilities' module removal; undo reallocates the system's handle array.
			const FScopedTransaction Outer(NSLOCTEXT("NiagaraModuleAssetOperationsTests", "SystemRemoval", "Remove module with system"));
			System->Modify();
			TestTrue(TEXT("Removal inside a system transaction succeeds"), RemoveModule(*System, ModuleOf(*System, *Module), false));
		}
		TestTrue(TEXT("Undo system removal succeeds"), GEditor->UndoTransaction());
		TestTrue(TEXT("Undo leaves handle views on the live handles"), HandlesAreLive());
		TestTrue(TEXT("Redo system removal succeeds"), GEditor->RedoTransaction());
		TestTrue(TEXT("Redo leaves handle views on the live handles"), HandlesAreLive());
		Model->GetCurveSelectionViewModel()->Refresh();
		Model->Tick(0.0f);
	});
	for (bool bProcessingOnly : {false, true})
	{
		It(bProcessingOnly ? "Processing views retain non inherited eligibility" : "Normal views retain inherited local and system eligibility",
			[this, bProcessingOnly]()
		{
			UNiagaraGraph* SystemGraph = CastChecked<UNiagaraScriptSource>(System->GetSystemSpawnScript()->GetLatestSource())->NodeGraph;
			UNiagaraNodeOutput* SystemOutput = SystemGraph->FindOutputNode(ENiagaraScriptUsage::SystemSpawnScript);
			UNiagaraNodeAssignment* SystemModule = AddAssignment(*SystemOutput, "System.ModuleValue");
			CreateModel(false, bProcessingOnly);
			UNiagaraStackModuleItem* Inherited = FindModuleItem(InheritedModuleId);
			UNiagaraStackModuleItem* Local = FindModuleItem(Module->NodeGuid);
			UNiagaraStackModuleItem* SystemItem = FindModuleItem(SystemModule->NodeGuid, true);
			if (!Inherited || !Local || !SystemItem)
			{
				return;
			}
			const FVersionedNiagaraEmitter Parent(BaseEmitter.Get(), BaseEmitter->GetExposedVersion().VersionGuid);
			const FVersionedNiagaraEmitter Context = bProcessingOnly ? FVersionedNiagaraEmitter() : Parent;
			TestFalse(TEXT("Native parent context identifies inherited module"), CanMoveAndDeleteModule(*System, ModuleOf(*System, Inherited->GetModuleNode()), Parent));
			TestEqual(TEXT("Caller selects the expected inherited eligibility"), Inherited->CanMoveAndDelete(), bProcessingOnly);
			TestEqual(TEXT("Native predicate agrees with selected context"),
				CanMoveAndDeleteModule(*System, ModuleOf(*System, Inherited->GetModuleNode()), Context), Inherited->CanMoveAndDelete());
			TestEqual(TEXT("Cached eligibility is stable"), Inherited->CanMoveAndDelete(), bProcessingOnly);
			TestTrue(TEXT("Locally added module is eligible"), Local->CanMoveAndDelete());
			TestTrue(TEXT("Native local eligibility agrees"), CanMoveAndDeleteModule(*System, ModuleOf(*System, *Module), Context));
			TestTrue(TEXT("System module is eligible"), SystemItem->CanMoveAndDelete());
			TestTrue(TEXT("Native system eligibility agrees"), CanMoveAndDeleteModule(*System, ModuleOf(*System, *SystemModule), FVersionedNiagaraEmitter()));
			FText Message;
			TestEqual(TEXT("Inherited delete gate follows view policy"), Inherited->TestCanDeleteWithMessage(Message), bProcessingOnly);
		});
	}

	for (bool bReadOnly : {false, true})
	{
		It(bReadOnly ? "Read only stack callers reject mutations" : "Stack callers preserve enable refresh removal notifications and undo",
			[this, bReadOnly]()
		{
			AddCurveInput(*Module, "Curve");
			CreateModel(bReadOnly);
			UNiagaraStackModuleItem* Item = FindModuleItem(Module->NodeGuid);
			if (!Item)
			{
				return;
			}
			int32 EnableRefreshes = 0;
			int32 RemovalNotifications = 0;
			bool bCurveSelectionRefreshed = false;
			const FDelegateHandle EnableHandle = Item->OnRequestFullRefreshDeferred().AddLambda([&EnableRefreshes]() { ++EnableRefreshes; });
			const FDelegateHandle RemoveHandle = Item->OnModifiedGroupItems().AddLambda([&RemovalNotifications]() { ++RemovalNotifications; });
			UNiagaraCurveSelectionViewModel* Curves = Model->GetCurveSelectionViewModel();
			const FDelegateHandle CurveHandle = Curves->OnRefreshed().AddLambda([&bCurveSelectionRefreshed]() { bCurveSelectionRefreshed = true; });
			Item->SetIsEnabled(false);
			TestEqual(TEXT("Enabled cache respects read only policy"), Item->GetIsEnabled(), bReadOnly);
			TestEqual(TEXT("Enable refresh respects read only policy"), EnableRefreshes, bReadOnly ? 0 : 1);
			FText Message;
			TestEqual(TEXT("Delete UI eligibility respects read only policy"), Item->TestCanDeleteWithMessage(Message), !bReadOnly);
			bCurveSelectionRefreshed = false;
			{
				const FScopedTransaction Outer(Item->GetDeleteTransactionText());
				Item->Delete();
			}
			Item->OnRequestFullRefreshDeferred().Remove(EnableHandle);
			Item->OnModifiedGroupItems().Remove(RemoveHandle);
			Curves->OnRefreshed().Remove(CurveHandle);
			TestEqual(TEXT("Deletion respects read only policy"), Graph->Nodes.Contains(Module), bReadOnly);
			TestEqual(TEXT("Removal broadcasts once when allowed"), RemovalNotifications, bReadOnly ? 0 : 1);
			TestEqual(TEXT("DI removal refreshes curve selection before returning"), bCurveSelectionRefreshed, !bReadOnly);
			if (!bReadOnly)
			{
				TestTrue(TEXT("Undo caller removal succeeds"), GEditor->UndoTransaction());
				TestTrue(TEXT("Undo restores caller module"), Graph->Nodes.Contains(Module));
				TestTrue(TEXT("Undo caller enable succeeds"), GEditor->UndoTransaction());
				TestEqual(TEXT("Undo restores enabled state"), Module->GetDesiredEnabledState(), ENodeEnabledState::Enabled);
			}
		});
	}

	It("Native enable updates open read only views and ignores unrelated or finalized items", [this]()
	{
		CreateModel(true);
		UNiagaraStackModuleItem* Item = FindModuleItem(Module->NodeGuid);
		UNiagaraStackModuleItem* Neighbor = FindModuleItem(NextModule->NodeGuid);
		int32 Refreshes = 0;
		int32 NeighborRefreshes = 0;
		const FDelegateHandle ItemHandle = Item->OnRequestFullRefreshDeferred().AddLambda([&Refreshes]() { ++Refreshes; });
		const FDelegateHandle NeighborHandle = Neighbor->OnRequestFullRefreshDeferred().AddLambda([&NeighborRefreshes]() { ++NeighborRefreshes; });

		SetModuleEnabled(*System, ModuleOf(*System, *Module), false);
		TestFalse(TEXT("Direct native edit updates the read only view cache"), Item->GetIsEnabled());
		TestEqual(TEXT("Matching view requests one refresh"), Refreshes, 1);
		TestEqual(TEXT("Unrelated module requests no refresh"), NeighborRefreshes, 0);
		TestTrue(TEXT("Unrelated module remains enabled"), Neighbor->GetIsEnabled());

		Item->OnRequestFullRefreshDeferred().Remove(ItemHandle);
		Neighbor->OnRequestFullRefreshDeferred().Remove(NeighborHandle);
		const FGuid ModuleId = Module->NodeGuid;
		TestTrue(TEXT("Undo native enable succeeds with views attached"), GEditor->UndoTransaction());
		Model->GetEmitterHandleViewModelById(EmitterId)->GetEmitterStackViewModel()->Tick();
		TestTrue(TEXT("Undo refreshes the visible enabled state"), FindModuleItem(ModuleId)->GetIsEnabled());
		TestTrue(TEXT("Redo native enable succeeds with views attached"), GEditor->RedoTransaction());
		Model->GetEmitterHandleViewModelById(EmitterId)->GetEmitterStackViewModel()->Tick();
		Item = FindModuleItem(ModuleId);
		TestFalse(TEXT("Redo refreshes the visible disabled state"), Item->GetIsEnabled());

		TStrongObjectPtr<UNiagaraStackModuleItem> RetainedItem(Item);
		Model->Cleanup();
		Model.Reset();
		TestTrue(TEXT("Owner cleanup finalizes the retained item"), Item->IsFinalized());
		TestFalse(TEXT("Finalized item unbinds removal"), OnModuleRemoved().IsBoundToObject(Item));
		Refreshes = 0;
		const FDelegateHandle FinalizedHandle = Item->OnRequestFullRefreshDeferred().AddLambda([&Refreshes]() { ++Refreshes; });
		const int32 NotificationsBefore = GlobalEnabledNotifications;
		SetModuleEnabled(*System, ModuleOf(*System, Item->GetModuleNode()), true);
		TestEqual(TEXT("The enable ran"), GlobalEnabledNotifications, NotificationsBefore + 1);
		TestEqual(TEXT("Finalized item receives no operation callback"), Refreshes, 0);
		Item->OnRequestFullRefreshDeferred().Remove(FinalizedHandle);
	});

	It("Native enable leaves the views of a copy of the system alone", [this]()
	{
		CreateModel();
		// A copy keeps the emitter and node ids its handles are made of, so only the system tells its modules from the original's.
		const TStrongObjectPtr<UNiagaraSystem> Copy(DuplicateObject<UNiagaraSystem>(System.Get(), GetTransientPackage()));
		FNiagaraSystemViewModelOptions Options;
		Options.bCanAutoCompile = false;
		Options.bCanSimulate = false;
		Options.bCompileForEdit = false;
		Options.MessageLogGuid = FGuid::NewGuid();
		const TSharedRef<FNiagaraSystemViewModel> CopyModel = MakeShared<FNiagaraSystemViewModel>();
		CopyModel->Initialize(*Copy, Options);
		ON_SCOPE_EXIT
		{
			Copy->KillAllActiveCompilations();
			CopyModel->Cleanup();
		};

		TArray<UNiagaraStackModuleItem*> CopyItems;
		for (const TSharedRef<FNiagaraEmitterHandleViewModel>& HandleViewModel : CopyModel->GetEmitterHandleViewModels())
		{
			HandleViewModel->GetEmitterStackViewModel()->GetRootEntry()->GetUnfilteredChildrenOfType(CopyItems, true);
		}

		UNiagaraStackModuleItem* const* CopyItem = CopyItems.FindByPredicate([this](const UNiagaraStackModuleItem* Candidate) { return Candidate->GetModuleNode().NodeGuid == Module->NodeGuid; });
		if (!TestNotNull(TEXT("The copy shows the module"), CopyItem))
		{
			return;
		}

		TestTrue(TEXT("The copy's module has the handle of the original's"), ModuleOf(*Copy, (*CopyItem)->GetModuleNode()) == ModuleHandle);
		UNiagaraStackModuleItem* Item = FindModuleItem(Module->NodeGuid);
		int32 Refreshes = 0;
		int32 CopyRefreshes = 0;
		const FDelegateHandle ItemHandle = Item->OnRequestFullRefreshDeferred().AddLambda([&Refreshes]() { ++Refreshes; });
		const FDelegateHandle CopyHandle = (*CopyItem)->OnRequestFullRefreshDeferred().AddLambda([&CopyRefreshes]() { ++CopyRefreshes; });
		SetModuleEnabled(*System, ModuleHandle, false);
		TestEqual(TEXT("The original's view requests one refresh"), Refreshes, 1);
		TestEqual(TEXT("The copy's view requests none"), CopyRefreshes, 0);
		TestTrue(TEXT("The copy's module stays enabled"), (*CopyItem)->GetIsEnabled());
		Item->OnRequestFullRefreshDeferred().Remove(ItemHandle);
		(*CopyItem)->OnRequestFullRefreshDeferred().Remove(CopyHandle);
	});

	It("Native removal updates open views once and defers the stack rebuild", [this]()
	{
		AddCurveInput(*Module, "Curve");
		CreateModel();
		const FGuid ModuleId = Module->NodeGuid;
		UNiagaraStackModuleItem* Item = FindModuleItem(ModuleId);
		UNiagaraStackModuleItem* Neighbor = FindModuleItem(NextModule->NodeGuid);
		int32 ItemNotifications = 0;
		int32 NeighborNotifications = 0;
		int32 CurveRefreshes = 0;
		const FDelegateHandle ItemHandle = Item->OnModifiedGroupItems().AddLambda([&ItemNotifications]() { ++ItemNotifications; });
		const FDelegateHandle NeighborHandle = Neighbor->OnModifiedGroupItems().AddLambda([&NeighborNotifications]() { ++NeighborNotifications; });
		UNiagaraCurveSelectionViewModel* Curves = Model->GetCurveSelectionViewModel();
		const FDelegateHandle CurveHandle = Curves->OnRefreshed().AddLambda([&CurveRefreshes]() { ++CurveRefreshes; });

		TestTrue(TEXT("Native removal with live views succeeds"), RemoveModule(*System, ModuleOf(*System, *Module)));
		TestEqual(TEXT("Matching item forwards removal once"), ItemNotifications, 1);
		TestEqual(TEXT("Unrelated item does not forward removal"), NeighborNotifications, 0);
		TestEqual(TEXT("Module removal refreshes curves before returning"), CurveRefreshes, 1);
		TestFalse(TEXT("Item remains live until deferred refresh"), Item->IsFinalized());
		Item->OnModifiedGroupItems().Remove(ItemHandle);
		Neighbor->OnModifiedGroupItems().Remove(NeighborHandle);
		Model->Tick(0.0f);
		TestEqual(TEXT("System handles removed curves once despite multiple stack items"), CurveRefreshes, 1);
		Curves->OnRefreshed().Remove(CurveHandle);

		UNiagaraStackViewModel* Stack = Model->GetEmitterHandleViewModelById(EmitterId)->GetEmitterStackViewModel();
		Stack->Tick();
		TestTrue(TEXT("Deferred refresh finalizes the removed item"), Item->IsFinalized());
		TArray<UNiagaraStackModuleItem*> Items;
		Stack->GetRootEntry()->GetUnfilteredChildrenOfType(Items, true);
		TestFalse(TEXT("Removed module is absent from the visible stack"), Items.ContainsByPredicate(
			[ModuleId](UNiagaraStackModuleItem* Entry) { return Entry->GetModuleNode().NodeGuid == ModuleId; }));

		TestTrue(TEXT("Undo removal with live views succeeds"), GEditor->UndoTransaction());
		Model->GetEmitterHandleViewModelById(EmitterId)->GetEmitterStackViewModel()->Tick();
		TestNotNull(TEXT("Undo restores the visible module"), FindModuleItem(ModuleId));
		TestTrue(TEXT("Redo removal with live views succeeds"), GEditor->RedoTransaction());
		Stack = Model->GetEmitterHandleViewModelById(EmitterId)->GetEmitterStackViewModel();
		Stack->Tick();
		Items.Reset();
		Stack->GetRootEntry()->GetUnfilteredChildrenOfType(Items, true);
		TestFalse(TEXT("Redo removes the visible module"), Items.ContainsByPredicate(
			[ModuleId](UNiagaraStackModuleItem* Entry) { return Entry->GetModuleNode().NodeGuid == ModuleId; }));
	});


	It("Unrelated and cleaned system views do not handle removed data interfaces", [this]()
	{
		AddCurveInput(*Module, "Curve");
		CreateModel();
		TStrongObjectPtr<UNiagaraSystem> OtherSystem(FNiagaraEditorTestUtilities::CreateTestSystemForEmitter(BaseEmitter.Get()));
		TSharedRef<FNiagaraSystemViewModel> OtherModel = MakeShared<FNiagaraSystemViewModel>();
		FNiagaraSystemViewModelOptions Options;
		Options.bCanAutoCompile = false;
		Options.bCanSimulate = false;
		Options.bCompileForEdit = false;
		OtherModel->Initialize(*OtherSystem, Options);
		int32 OtherCurveRefreshes = 0;
		UNiagaraCurveSelectionViewModel* OtherCurves = OtherModel->GetCurveSelectionViewModel();
		const FDelegateHandle OtherHandle = OtherCurves->OnRefreshed().AddLambda([&OtherCurveRefreshes]() { ++OtherCurveRefreshes; });

		Model->Cleanup();
		TestTrue(TEXT("Removal succeeds after matching view cleanup"), RemoveModule(*System, ModuleOf(*System, *Module)));
		TestEqual(TEXT("Other asset's view ignores removal"), OtherCurveRefreshes, 0);
		OtherCurves->OnRefreshed().Remove(OtherHandle);
		OtherModel->Cleanup();
		OtherSystem->KillAllActiveCompilations();
		Model.Reset();
	});

	It("Disabled owners retain the delete UI gate", [this]()
	{
		System->GetEmitterHandles()[0].SetIsEnabled(false, *System, false);
		CreateModel();
		UNiagaraStackModuleItem* Item = FindModuleItem(Module->NodeGuid);
		if (!Item)
		{
			return;
		}
		FText Message;
		TestFalse(TEXT("Disabled owner cannot delete from UI"), Item->TestCanDeleteWithMessage(Message));
		TestEqual(TEXT("Disabled owner message is preserved"), Message.ToString(),
			NSLOCTEXT("NiagaraStackModuleItem", "CantDeleteOwnerDisabledToolTip",
				"This module can not be deleted because its owner is disabled.").ToString());
		TestTrue(TEXT("Owner gate does not change native inheritance eligibility"), Item->CanMoveAndDelete());
	});

	Describe("Removing a Set Parameters module", [this]()
	{
		BeforeEach([this]()
		{
			// These remove modules other than the fixture's, which its removal check expects.
			OnModuleRemoved().Remove(RemovedDelegateHandle);
			RemovalColor = FNiagaraVariable(FNiagaraTypeDefinition::GetColorDef(), FName("Particles.RemovalColor"));
			const FVersionedNiagaraEmitter Instance = System->GetEmitterHandles()[0].GetInstance();
			Sprite = NewObject<UNiagaraSpriteRendererProperties>(Instance.Emitter, NAME_None, RF_Transactional);
			Instance.Emitter->AddRenderer(Sprite, Instance.Version);
			UpdateOutput = Graph->FindOutputNode(ENiagaraScriptUsage::ParticleUpdateScript);
		});

		It("Clears a renderer binding to a parameter only it wrote, with no editor open, in one undo step", [this]()
		{
			UNiagaraNodeAssignment* Write = FNiagaraStackGraphUtilities::AddParameterModuleToStack({ RemovalColor }, *UpdateOutput, INDEX_NONE, { FString() });
			if (!TestNotNull(TEXT("The Set Parameters module is added"), Write) || !TestTrue(TEXT("The sprite binds the colour"), SetParameterBinding(*Sprite, Sprite->ColorBinding, RemovalColor, false)))
			{
				return;
			}
			GEditor->Trans->Reset(NSLOCTEXT("NiagaraModuleAssetOperationsTests", "Bound", "Colour bound"));
			FNiagaraEditorTestUtilities::TScopedDelegateCounter Cleared(OnParameterUsersRemoved());
			TestTrue(TEXT("Removal succeeds"), RemoveModule(*System, ModuleOf(*System, *Write)));
			TestTrue(TEXT("The binding is reset"), IsParameterBindingAtDefault(*Sprite, Sprite->ColorBinding));
			TestEqual(TEXT("The cleanup is announced once, inside the transaction"), Cleared.CountInsideTransaction, 1);
			TestEqual(TEXT("It is one undo step"), GEditor->Trans->GetQueueLength(), 1);
			TestTrue(TEXT("Undo"), GEditor->UndoTransaction());
			TestTrue(TEXT("Undo brings the module back"), Graph->Nodes.Contains(Write));
			TestEqual(TEXT("Undo restores the binding"), Sprite->ColorBinding.GetParamMapBindableVariable().GetName(), RemovalColor.GetName());
			TestTrue(TEXT("Redo"), GEditor->RedoTransaction());
			TestTrue(TEXT("Redo resets the binding again"), IsParameterBindingAtDefault(*Sprite, Sprite->ColorBinding));
		});

		It("Keeps the binding while another module still writes the parameter", [this]()
		{
			UNiagaraNodeAssignment* Write = FNiagaraStackGraphUtilities::AddParameterModuleToStack({ RemovalColor }, *UpdateOutput, INDEX_NONE, { FString() });
			TestNotNull(TEXT("A second module writes the colour"), FNiagaraStackGraphUtilities::AddParameterModuleToStack({ RemovalColor }, *UpdateOutput, INDEX_NONE, { FString() }));
			if (!TestNotNull(TEXT("The Set Parameters module is added"), Write) || !TestTrue(TEXT("The sprite binds the colour"), SetParameterBinding(*Sprite, Sprite->ColorBinding, RemovalColor, false)))
			{
				return;
			}
			FNiagaraEditorTestUtilities::TScopedDelegateCounter Cleared(OnParameterUsersRemoved());
			TestTrue(TEXT("Removal succeeds"), RemoveModule(*System, ModuleOf(*System, *Write)));
			TestEqual(TEXT("The binding is kept"), Sprite->ColorBinding.GetParamMapBindableVariable().GetName(), RemovalColor.GetName());
			TestEqual(TEXT("Nothing is announced"), Cleared.Count, 0);
		});

		It("Clears a stack context target in the namespace of the simulation stage it runs in", [this]()
		{
			UNiagaraSimulationStageBase* Stage = AddSimulationStage(System->GetEmitterHandles()[0].GetInstance(), UNiagaraSimulationStageGeneric::StaticClass(), INDEX_NONE, false);
			UNiagaraNodeOutput* StageOutput = Stage != nullptr ? Graph->FindOutputNode(ENiagaraScriptUsage::ParticleSimulationStageScript, Stage->Script->GetUsageId()) : nullptr;
			if (!TestNotNull(TEXT("The stage has a stack"), StageOutput))
			{
				return;
			}
			const FNiagaraVariable StackContextColor(RemovalColor.GetType(), FName("StackContext.RemovalColor"));
			UNiagaraNodeAssignment* Write = FNiagaraStackGraphUtilities::AddParameterModuleToStack({ StackContextColor }, *StageOutput, INDEX_NONE, { FString() });
			if (!TestNotNull(TEXT("The stage writes the colour"), Write) || !TestTrue(TEXT("The sprite binds the particle colour"), SetParameterBinding(*Sprite, Sprite->ColorBinding, RemovalColor, false)))
			{
				return;
			}
			TestTrue(TEXT("Removal succeeds"), RemoveModule(*System, ModuleOf(*System, *Write)));
			TestTrue(TEXT("The particle binding is reset"), IsParameterBindingAtDefault(*Sprite, Sprite->ColorBinding));
		});

		It("Records the system when it removes an exposed User parameter, and opens no transaction when there is nothing to clear", [this]()
		{
			const FNiagaraVariable UserValue(FNiagaraTypeDefinition::GetFloatDef(), FName("User.RemovalValue"));
			AddUserParameter(*System, UserValue, false);
			GEditor->Trans->Reset(NSLOCTEXT("NiagaraModuleAssetOperationsTests", "UserAdded", "User parameter added"));
			RemoveUnreferencedParameterUsers(*System, FNiagaraEmitterHandle(), { FNiagaraVariable(FNiagaraTypeDefinition::GetFloatDef(), FName("Module.NotAParameterUser")) });
			TestEqual(TEXT("Nothing to clear records nothing"), GEditor->Trans->GetQueueLength(), 0);
			RemoveUnreferencedParameterUsers(*System, FNiagaraEmitterHandle(), { UserValue });
			TestEqual(TEXT("The exposed parameter is removed"), System->GetExposedParameters().IndexOf(UserValue), INDEX_NONE);
			TestEqual(TEXT("It is one undo step"), GEditor->Trans->GetQueueLength(), 1);
			TestTrue(TEXT("Undo"), GEditor->UndoTransaction());
			TestTrue(TEXT("Undo restores the exposed parameter"), System->GetExposedParameters().IndexOf(UserValue) != INDEX_NONE);
		});

		It("Runs once with an editor open, refreshing its views from the native notification only", [this]()
		{
			UNiagaraNodeAssignment* Write = FNiagaraStackGraphUtilities::AddParameterModuleToStack({ RemovalColor }, *UpdateOutput, INDEX_NONE, { FString() });
			if (!TestNotNull(TEXT("The Set Parameters module is added"), Write) || !TestTrue(TEXT("The sprite binds the colour"), SetParameterBinding(*Sprite, Sprite->ColorBinding, RemovalColor, false)))
			{
				return;
			}
			CreateModel();
			TSharedRef<FNiagaraSystemToolkitParameterPanelViewModel> Panel = MakeShared<FNiagaraSystemToolkitParameterPanelViewModel>(Model.ToSharedRef());
			Panel->Init({});
			ON_SCOPE_EXIT
			{
				Panel->Cleanup();
			};
			TestTrue(TEXT("The panel listens to the native notification"), OnParameterUsersRemoved().IsBoundToObject(&Panel.Get()));
			FNiagaraEditorTestUtilities::TScopedDelegateCounter Cleared(OnParameterUsersRemoved());
			FNiagaraEditorTestUtilities::TScopedDelegateCounter Relayed(Model->OnParameterRemovedExternally());
			TestTrue(TEXT("Removal succeeds"), RemoveModule(*System, ModuleOf(*System, *Write)));
			TestTrue(TEXT("The binding is reset"), IsParameterBindingAtDefault(*Sprite, Sprite->ColorBinding));
			TestEqual(TEXT("The cleanup runs once"), Cleared.Count, 1);
			TestEqual(TEXT("The view model no longer relays the targets to the panel"), Relayed.Count, 0);
		});

		It("Deleting one Set Parameters entry in the stack clears what read it", [this]()
		{
			const FNiagaraVariable KeptValue(FNiagaraTypeDefinition::GetFloatDef(), FName("Particles.KeptValue"));
			UNiagaraNodeAssignment* Write = FNiagaraStackGraphUtilities::AddParameterModuleToStack({ RemovalColor, KeptValue }, *UpdateOutput, INDEX_NONE, { FString(), TEXT("0.0") });
			if (!TestNotNull(TEXT("The Set Parameters module is added"), Write) || !TestTrue(TEXT("The sprite binds the colour"), SetParameterBinding(*Sprite, Sprite->ColorBinding, RemovalColor, false)))
			{
				return;
			}
			CreateModel();
			UNiagaraStackModuleItem* Item = FindModuleItem(Write->NodeGuid);
			TArray<UNiagaraStackFunctionInput*> Inputs;
			if (Item != nullptr)
			{
				Item->GetUnfilteredChildrenOfType(Inputs, true);
			}
			UNiagaraStackFunctionInput** ColorInput = Inputs.FindByPredicate([this](const UNiagaraStackFunctionInput* Input) { return Input->GetInputParameterHandle().GetName() == RemovalColor.GetName(); });
			if (!TestNotNull(TEXT("The stack lists the colour entry"), ColorInput))
			{
				return;
			}
			FNiagaraEditorTestUtilities::TScopedDelegateCounter Relayed(Model->OnParameterRemovedExternally());
			(*ColorInput)->DeleteInput();
			TestTrue(TEXT("The binding is reset"), IsParameterBindingAtDefault(*Sprite, Sprite->ColorBinding));
			TestTrue(TEXT("The other entry stays"), Write->GetAssignmentTargets().Contains(KeptValue));
			TestEqual(TEXT("The cleanup's own notification refreshes the views"), Relayed.Count, 0);
		});

		It("Deleting an entry another module still writes keeps the binding and still refreshes the parameter panel", [this]()
		{
			const FNiagaraVariable KeptValue(FNiagaraTypeDefinition::GetFloatDef(), FName("Particles.KeptValue"));
			UNiagaraNodeAssignment* Write = FNiagaraStackGraphUtilities::AddParameterModuleToStack({ RemovalColor, KeptValue }, *UpdateOutput, INDEX_NONE, { FString(), TEXT("0.0") });
			TestNotNull(TEXT("A second module writes the colour"), FNiagaraStackGraphUtilities::AddParameterModuleToStack({ RemovalColor }, *UpdateOutput, INDEX_NONE, { FString() }));
			if (!TestNotNull(TEXT("The Set Parameters module is added"), Write) || !TestTrue(TEXT("The sprite binds the colour"), SetParameterBinding(*Sprite, Sprite->ColorBinding, RemovalColor, false)))
			{
				return;
			}
			CreateModel();
			UNiagaraStackModuleItem* Item = FindModuleItem(Write->NodeGuid);
			TArray<UNiagaraStackFunctionInput*> Inputs;
			if (Item != nullptr)
			{
				Item->GetUnfilteredChildrenOfType(Inputs, true);
			}
			UNiagaraStackFunctionInput** ColorInput = Inputs.FindByPredicate([this](const UNiagaraStackFunctionInput* Input) { return Input->GetInputParameterHandle().GetName() == RemovalColor.GetName(); });
			if (!TestNotNull(TEXT("The stack lists the colour entry"), ColorInput))
			{
				return;
			}
			FNiagaraEditorTestUtilities::TScopedDelegateCounter Cleared(OnParameterUsersRemoved());
			FNiagaraEditorTestUtilities::TScopedDelegateCounter Relayed(Model->OnParameterRemovedExternally());
			(*ColorInput)->DeleteInput();
			TestEqual(TEXT("The binding is kept"), Sprite->ColorBinding.GetParamMapBindableVariable().GetName(), RemovalColor.GetName());
			TestEqual(TEXT("Nothing is cleared"), Cleared.Count, 0);
			TestEqual(TEXT("The relay asks the parameter panel to refresh"), Relayed.Count, 1);
		});

		It("Runs once with two editors open on the system, each refreshing its own views", [this]()
		{
			UNiagaraNodeAssignment* Write = FNiagaraStackGraphUtilities::AddParameterModuleToStack({ RemovalColor }, *UpdateOutput, INDEX_NONE, { FString() });
			if (!TestNotNull(TEXT("The Set Parameters module is added"), Write) || !TestTrue(TEXT("The sprite binds the colour"), SetParameterBinding(*Sprite, Sprite->ColorBinding, RemovalColor, false)))
			{
				return;
			}
			AddCurveInput(*Write, "Curve");
			CreateModel();
			TSharedRef<FNiagaraSystemViewModel> SecondModel = MakeShared<FNiagaraSystemViewModel>();
			FNiagaraSystemViewModelOptions Options;
			Options.bCanAutoCompile = false;
			Options.bCanSimulate = false;
			Options.bCompileForEdit = false;
			Options.MessageLogGuid = FGuid::NewGuid();
			SecondModel->Initialize(*System, Options);
			int32 FirstCurveRefreshes = 0;
			int32 SecondCurveRefreshes = 0;
			UNiagaraCurveSelectionViewModel* FirstCurves = Model->GetCurveSelectionViewModel();
			UNiagaraCurveSelectionViewModel* SecondCurves = SecondModel->GetCurveSelectionViewModel();
			const FDelegateHandle FirstHandle = FirstCurves->OnRefreshed().AddLambda([&FirstCurveRefreshes]() { ++FirstCurveRefreshes; });
			const FDelegateHandle SecondHandle = SecondCurves->OnRefreshed().AddLambda([&SecondCurveRefreshes]() { ++SecondCurveRefreshes; });
			ON_SCOPE_EXIT
			{
				FirstCurves->OnRefreshed().Remove(FirstHandle);
				SecondCurves->OnRefreshed().Remove(SecondHandle);
				SecondModel->Cleanup();
			};
			FNiagaraEditorTestUtilities::TScopedDelegateCounter Cleared(OnParameterUsersRemoved());
			FNiagaraEditorTestUtilities::TScopedDelegateCounter FirstRelayed(Model->OnParameterRemovedExternally());
			FNiagaraEditorTestUtilities::TScopedDelegateCounter SecondRelayed(SecondModel->OnParameterRemovedExternally());
			TestTrue(TEXT("Removal succeeds"), RemoveModule(*System, ModuleOf(*System, *Write)));
			TestTrue(TEXT("The binding is reset"), IsParameterBindingAtDefault(*Sprite, Sprite->ColorBinding));
			TestEqual(TEXT("The cleanup runs once, not once per editor"), Cleared.Count, 1);
			TestEqual(TEXT("Neither editor relays the targets"), FirstRelayed.Count + SecondRelayed.Count, 0);
			TestEqual(TEXT("The first editor refreshes its curves once"), FirstCurveRefreshes, 1);
			TestEqual(TEXT("The second editor refreshes its curves once"), SecondCurveRefreshes, 1);
		});

		It("Refreshes every emitter's stack for cleared User or System parameters, and only the named emitter's for its own", [this]()
		{
			const FGuid OtherId = AddEmitter(*System, *BaseEmitter, BaseEmitter->GetExposedVersion().VersionGuid, true, false);
			if (!TestTrue(TEXT("A second emitter is added"), OtherId.IsValid()))
			{
				return;
			}
			CreateModel();
			UNiagaraStackViewModel* Named = Model->GetEmitterHandleViewModelById(EmitterId)->GetEmitterStackViewModel();
			UNiagaraStackViewModel* Other = Model->GetEmitterHandleViewModelById(OtherId)->GetEmitterStackViewModel();
			// A refresh restarts the stack's search, which completes on the same tick when there is no search text.
			Named->Tick();
			Other->Tick();
			int32 NamedRefreshes = 0;
			int32 OtherRefreshes = 0;
			const FDelegateHandle NamedHandle = Named->OnSearchCompleted().AddLambda([&NamedRefreshes](const FNiagaraStackSearchConfig&) { ++NamedRefreshes; });
			const FDelegateHandle OtherHandle = Other->OnSearchCompleted().AddLambda([&OtherRefreshes](const FNiagaraStackSearchConfig&) { ++OtherRefreshes; });
			ON_SCOPE_EXIT
			{
				Named->OnSearchCompleted().Remove(NamedHandle);
				Other->OnSearchCompleted().Remove(OtherHandle);
			};
			OnParameterUsersRemoved().Broadcast(*System, GetEmitterHandle(), { RemovalColor });
			Named->Tick();
			Other->Tick();
			TestEqual(TEXT("A particle parameter refreshes the named emitter's stack"), NamedRefreshes, 1);
			TestEqual(TEXT("A particle parameter leaves the other emitter's stack alone"), OtherRefreshes, 0);
			OnParameterUsersRemoved().Broadcast(*System, GetEmitterHandle(), { FNiagaraVariable(FNiagaraTypeDefinition::GetFloatDef(), FName("User.RemovalValue")) });
			Named->Tick();
			Other->Tick();
			TestEqual(TEXT("A User parameter refreshes the named emitter's stack"), NamedRefreshes, 2);
			TestEqual(TEXT("A User parameter refreshes the other emitter's stack too"), OtherRefreshes, 1);
		});
	});

	It("Removing a module with a data interface refreshes the system's compiled data without an editor", [this]()
	{
		AddCurveInput(*Module, "Curve");
		System->RequestCompile(true);
		System->WaitForCompilationComplete(true, false);
		const TSharedPtr<const FNiagaraScriptRuntimeData> Before = System->GetScriptRuntimeData(FGuid(), ENiagaraScriptUsage::SystemSpawnScript, FGuid());
		if (!TestTrue(TEXT("The system has runtime data"), Before.IsValid()))
		{
			return;
		}
		TestTrue(TEXT("Removal succeeds"), RemoveModule(*System, ModuleOf(*System, *Module)));
		const TSharedPtr<const FNiagaraScriptRuntimeData> After = System->GetScriptRuntimeData(FGuid(), ENiagaraScriptUsage::SystemSpawnScript, FGuid());
		TestTrue(TEXT("The runtime data is rebuilt"), After.IsValid() && After != Before);
	});

	Describe("AddModule", [this]()
	{
		// A module script the system owns as a scratch pad, which particle update and simulation stage stacks can call.
		auto CreateOwnedModule = [this]()
		{
			UNiagaraScript* Script = FNiagaraEditorTestUtilities::CreateTestModuleScript({});
			Script->Rename(nullptr, System.Get(), REN_DontCreateRedirectors);
			Script->ClearFlags(RF_Transient);
			Script->GetLatestScriptData()->ModuleUsageBitmask = (1 << static_cast<int32>(ENiagaraScriptUsage::ParticleUpdateScript)) | (1 << static_cast<int32>(ENiagaraScriptUsage::ParticleSimulationStageScript));
			System->ScratchPadScripts.Add(Script);
			GEditor->Trans->Reset(NSLOCTEXT("NiagaraModuleAssetOperationsTests", "AddSetup", "Add module test setup"));
			return Script;
		};
		auto UpdateModules = [this]()
		{
			TArray<UNiagaraNodeFunctionCall*> Modules;
			FNiagaraStackGraphUtilities::GetOrderedModuleNodes(*Graph->FindOutputNode(ENiagaraScriptUsage::ParticleUpdateScript), Modules);
			return Modules;
		};

		It("Inserts a module script at an index and requests a compile, in a transaction undo and redo replay", [this, CreateOwnedModule, UpdateModules]()
		{
			UNiagaraScript* Script = CreateOwnedModule();
			const int32 NumModules = UpdateModules().Num();
			System->KillAllActiveCompilations();
			UNiagaraNodeFunctionCall* First = NodeOf(*System, AddModule(*System, StackOf(GetEmitterHandle(), ENiagaraScriptUsage::ParticleUpdateScript, FGuid()), *Script, 0));
			TestTrue(TEXT("Inserting at 0 puts it first"), First != nullptr && UpdateModules().Num() == NumModules + 1 && UpdateModules()[0] == First);
			TestTrue(TEXT("And requests a compile"), System->HasOutstandingCompilationRequests());
			UNiagaraNodeFunctionCall* Last = NodeOf(*System, AddModule(*System, StackOf(GetEmitterHandle(), ENiagaraScriptUsage::ParticleUpdateScript, FGuid()), *Script, INDEX_NONE));
			TestTrue(TEXT("INDEX_NONE appends it"), Last != nullptr && UpdateModules().Last() == Last);
			TestTrue(TEXT("Each calls the script"), First != nullptr && Last != nullptr && First->FunctionScript == Script && Last->FunctionScript == Script);
			TestEqual(TEXT("Each add is a transaction"), GEditor->Trans->GetQueueLength(), 2);

			TestTrue(TEXT("Undo the append"), GEditor->UndoTransaction());
			TestTrue(TEXT("Undo the insert"), GEditor->UndoTransaction());
			TestEqual(TEXT("Undo leaves the stack as it was"), UpdateModules().Num(), NumModules);
			TestTrue(TEXT("Redo the insert"), GEditor->RedoTransaction());
			TestTrue(TEXT("Redo puts it first again"), UpdateModules().Num() == NumModules + 1 && UpdateModules()[0]->FunctionScript == Script);
		});

		It("Refuses before writing what CanAddModule refuses, saying why", [this, CreateOwnedModule, UpdateModules]()
		{
			// Built before CreateOwnedModule resets the history, as building it records transactions of its own.
			UNiagaraScript* Unowned = FNiagaraEditorTestUtilities::CreateTestModuleScript({});
			UNiagaraScript* Script = CreateOwnedModule();
			const int32 NumModules = UpdateModules().Num();
			auto TestRefused = [this, &UpdateModules, NumModules](const TCHAR* What, const FNiagaraEmitterHandle& InEmitterHandle, ENiagaraScriptUsage Usage, FGuid UsageId, UNiagaraScript& InScript, int32 Index)
			{
				FText Reason;
				TestFalse(FString::Printf(TEXT("%s: CanAddModule refuses"), What), CanAddModule(*System, StackOf(InEmitterHandle, Usage, UsageId), InScript, Index, Reason));
				TestFalse(FString::Printf(TEXT("%s: says why"), What), Reason.IsEmpty());
				TestNull(FString::Printf(TEXT("%s: AddModule refuses"), What), NodeOf(*System, AddModule(*System, StackOf(InEmitterHandle, Usage, UsageId), InScript, Index)));
				TestEqual(FString::Printf(TEXT("%s: adds nothing"), What), UpdateModules().Num(), NumModules);
				TestEqual(FString::Printf(TEXT("%s: records no transaction"), What), GEditor->Trans->GetQueueLength(), 0);
			};
			TestRefused(TEXT("An index past the end"), GetEmitterHandle(), ENiagaraScriptUsage::ParticleUpdateScript, FGuid(), *Script, NumModules + 1);
			TestRefused(TEXT("A negative index other than INDEX_NONE"), GetEmitterHandle(), ENiagaraScriptUsage::ParticleUpdateScript, FGuid(), *Script, -2);
			TestRefused(TEXT("A stack the module does not support"), GetEmitterHandle(), ENiagaraScriptUsage::EmitterSpawnScript, FGuid(), *Script, INDEX_NONE);
			TestRefused(TEXT("A system stack with an emitter"), GetEmitterHandle(), ENiagaraScriptUsage::SystemSpawnScript, FGuid(), *Script, INDEX_NONE);
			TestRefused(TEXT("An emitter stack without one"), FNiagaraEmitterHandle(), ENiagaraScriptUsage::ParticleUpdateScript, FGuid(), *Script, INDEX_NONE);
			TestRefused(TEXT("A simulation stage the emitter does not have"), GetEmitterHandle(), ENiagaraScriptUsage::ParticleSimulationStageScript, FGuid::NewGuid(), *Script, INDEX_NONE);
			TestRefused(TEXT("A script that is not a module"), GetEmitterHandle(), ENiagaraScriptUsage::ParticleUpdateScript, FGuid(), *System->GetSystemSpawnScript(), INDEX_NONE);
			TestRefused(TEXT("A module neither an asset nor the system's scratch pad"), GetEmitterHandle(), ENiagaraScriptUsage::ParticleUpdateScript, FGuid(), *Unowned, INDEX_NONE);
		});

		It("Calls the version asked for, and refuses a version the script lacks", [this, UpdateModules]()
		{
			UNiagaraScript* ShapeLocation = LoadObject<UNiagaraScript>(nullptr, TEXT("/Niagara/Modules/Spawn/Location/V2/ShapeLocation.ShapeLocation"));
			const TArray<FNiagaraAssetVersion> Versions = ShapeLocation != nullptr ? ShapeLocation->GetAllAvailableVersions() : TArray<FNiagaraAssetVersion>();
			const FNiagaraAssetVersion* Other = Versions.FindByPredicate([ShapeLocation](const FNiagaraAssetVersion& Version) { return Version.VersionGuid != ShapeLocation->GetExposedVersion().VersionGuid; });
			if (ShapeLocation == nullptr || Other == nullptr)
			{
				AddError(TEXT("Shape Location has a version besides the exposed one"));
				return;
			}
			GEditor->Trans->Reset(NSLOCTEXT("NiagaraModuleAssetOperationsTests", "VersionSetup", "Version test setup"));
			FAddModuleOptions Options;
			Options.Version = Other->VersionGuid;
			UNiagaraNodeFunctionCall* AddedModule = NodeOf(*System, AddModule(*System, StackOf(GetEmitterHandle(), ENiagaraScriptUsage::ParticleSpawnScript, FGuid()), *ShapeLocation, INDEX_NONE, Options));
			TestTrue(TEXT("It calls the version asked for"), AddedModule != nullptr && AddedModule->SelectedScriptVersion == Other->VersionGuid);
			UNiagaraNodeFunctionCall* Exposed = NodeOf(*System, AddModule(*System, StackOf(GetEmitterHandle(), ENiagaraScriptUsage::ParticleSpawnScript, FGuid()), *ShapeLocation, INDEX_NONE));
			TestTrue(TEXT("No version calls the exposed one"), Exposed != nullptr && Exposed->SelectedScriptVersion == ShapeLocation->GetExposedVersion().VersionGuid);

			FText Reason;
			TestFalse(TEXT("A version the script lacks is refused"), CanAddModule(*System, StackOf(GetEmitterHandle(), ENiagaraScriptUsage::ParticleSpawnScript, FGuid()), *ShapeLocation, INDEX_NONE, Reason, FGuid::NewGuid()));
			TestTrue(TEXT("Saying so"), Reason.ToString().Contains(TEXT("has no version")));
			Options.Version = FGuid::NewGuid();
			const int32 QueueLength = GEditor->Trans->GetQueueLength();
			TestNull(TEXT("And not added"), NodeOf(*System, AddModule(*System, StackOf(GetEmitterHandle(), ENiagaraScriptUsage::ParticleSpawnScript, FGuid()), *ShapeLocation, INDEX_NONE, Options)));
			TestEqual(TEXT("Recording nothing"), GEditor->Trans->GetQueueLength(), QueueLength);
		});

		It("Names the call and gives it the node id asked for, refusing an id the graph has", [this, CreateOwnedModule]()
		{
			UNiagaraScript* Script = CreateOwnedModule();
			FAddModuleOptions Options;
			Options.CallName = TEXT("Recreated");
			Options.NodeId = FGuid::NewGuid();
			UNiagaraNodeFunctionCall* Added = NodeOf(*System, AddModule(*System, StackOf(GetEmitterHandle(), ENiagaraScriptUsage::ParticleUpdateScript, FGuid()), *Script, INDEX_NONE, Options));
			if (!TestNotNull(TEXT("The module is added"), Added))
			{
				return;
			}
			TestEqual(TEXT("With the name asked for"), Added->GetFunctionName(), FString(TEXT("Recreated")));
			TestEqual(TEXT("And the node id"), Added->NodeGuid, Options.NodeId);

			FText Reason;
			TestFalse(TEXT("The same id again is refused"), CanAddModule(*System, StackOf(GetEmitterHandle(), ENiagaraScriptUsage::ParticleUpdateScript, FGuid()), *Script, INDEX_NONE, Reason, FGuid(), Options.NodeId));
			TestTrue(TEXT("Saying so"), Reason.ToString().Contains(TEXT("already used")));
			TestFalse(TEXT("A name with a '.' is refused"), CanAddModule(*System, StackOf(GetEmitterHandle(), ENiagaraScriptUsage::ParticleUpdateScript, FGuid()), *Script, INDEX_NONE, Reason, FGuid(), FGuid(), TEXT("Re.created")));
			TestTrue(TEXT("Saying why"), Reason.ToString().Contains(TEXT("'.'")));
			TestNull(TEXT("And not added"), NodeOf(*System, AddModule(*System, StackOf(GetEmitterHandle(), ENiagaraScriptUsage::ParticleUpdateScript, FGuid()), *Script, INDEX_NONE, Options)));

			FAddSetParametersModuleOptions SetOptions;
			SetOptions.CallName = TEXT("SetMass");
			SetOptions.NodeId = FGuid::NewGuid();
			FSetParametersEntry Mass;
			Mass.Target = FNiagaraVariableBase(FNiagaraTypeDefinition::GetFloatDef(), TEXT("Particles.Mass"));
			UNiagaraNodeAssignment* SetModule = Cast<UNiagaraNodeAssignment>(NodeOf(*System, AddSetParametersModule(*System, StackOf(GetEmitterHandle(), ENiagaraScriptUsage::ParticleUpdateScript, FGuid()), { Mass }, INDEX_NONE, SetOptions)));
			TestTrue(TEXT("A Set Parameters module takes them too"), SetModule != nullptr && SetModule->GetFunctionName() == TEXT("SetMass") && SetModule->NodeGuid == SetOptions.NodeId);
			SetOptions.NodeId = Options.NodeId;
			TestFalse(TEXT("And refuses a taken id"), CanAddSetParametersModule(*System, StackOf(GetEmitterHandle(), ENiagaraScriptUsage::ParticleUpdateScript, FGuid()), { Mass }, INDEX_NONE, Reason, SetOptions.NodeId));
		});

		It("Refuses a version for a script without versions", [this, CreateOwnedModule]()
		{
			UNiagaraScript* Script = CreateOwnedModule();
			if (!TestFalse(TEXT("The test module has no versions"), Script->IsVersioningEnabled()))
			{
				return;
			}
			FText Reason;
			TestFalse(TEXT("A version is refused"), CanAddModule(*System, StackOf(GetEmitterHandle(), ENiagaraScriptUsage::ParticleUpdateScript, FGuid()), *Script, INDEX_NONE, Reason, FGuid::NewGuid()));
			TestTrue(TEXT("Saying it takes none"), Reason.ToString().Contains(TEXT("is not versioned")));
			TestTrue(TEXT("No version is accepted"), CanAddModule(*System, StackOf(GetEmitterHandle(), ENiagaraScriptUsage::ParticleUpdateScript, FGuid()), *Script, INDEX_NONE, Reason));
		});

		It("Takes the target emitter's own scratch pads, not another emitter's", [this, UpdateModules]()
		{
			UNiagaraScript* Source = LoadObject<UNiagaraScript>(nullptr, TEXT("/Niagara/Modules/Update/Color/ScaleColor.ScaleColor"));
			const FVersionedNiagaraEmitterData* EmitterData = System->GetEmitterHandles()[0].GetEmitterData();
			UNiagaraScratchPadContainer* Container = EmitterData != nullptr ? EmitterData->ScratchPads.Get() : nullptr;
			if (!TestNotNull(TEXT("The emitter has a scratch pad container"), Container) || !TestNotNull(TEXT("Scale Color loads"), Source))
			{
				return;
			}
			UNiagaraScript* EmitterScratchPad = UE::Niagara::AssetOperations::AddScratchPad(*Container, Container->Scripts, *Source, FName("EmitterScratchPad"), true, false);
			const int32 NumModules = UpdateModules().Num();
			UNiagaraNodeFunctionCall* AddedModule = EmitterScratchPad != nullptr ? NodeOf(*System, AddModule(*System, StackOf(GetEmitterHandle(), ENiagaraScriptUsage::ParticleUpdateScript, FGuid()), *EmitterScratchPad, INDEX_NONE)) : nullptr;
			TestTrue(TEXT("The emitter's own scratch pad is added"), AddedModule != nullptr && UpdateModules().Num() == NumModules + 1 && AddedModule->FunctionScript == EmitterScratchPad);

			TStrongObjectPtr<UNiagaraSystem> OtherSystem(FNiagaraEditorTestUtilities::CreateTestSystemForEmitter(BaseEmitter.Get()));
			FText Reason;
			TestFalse(TEXT("Another emitter's scratch pad is refused"), EmitterScratchPad != nullptr && CanAddModule(*OtherSystem, StackOf(OtherSystem->GetEmitterHandles()[0], ENiagaraScriptUsage::ParticleUpdateScript, FGuid()), *EmitterScratchPad, INDEX_NONE, Reason));
			OtherSystem->KillAllActiveCompilations();
		});

		It("Takes a scratch pad a former parent left the emitter, but not one its parent still owns", [this, UpdateModules]()
		{
			UNiagaraScript* Source = LoadObject<UNiagaraScript>(nullptr, TEXT("/Niagara/Modules/Update/Color/ScaleColor.ScaleColor"));
			FVersionedNiagaraEmitterData* EmitterData = System->GetEmitterHandles()[0].GetEmitterData();
			UNiagaraScratchPadContainer* Container = EmitterData != nullptr ? EmitterData->ParentScratchPads.Get() : nullptr;
			if (!TestNotNull(TEXT("The emitter has a parent scratch pad container"), Container) || !TestNotNull(TEXT("Scale Color loads"), Source))
			{
				return;
			}
			UNiagaraScript* ParentScratchPad = UE::Niagara::AssetOperations::AddScratchPad(*Container, Container->Scripts, *Source, FName("ParentScratchPad"), true, false);
			if (!TestNotNull(TEXT("The parent scratch pad is made"), ParentScratchPad) || !TestNotNull(TEXT("The fixture's emitter has a parent"), EmitterData->GetParent().Emitter.Get()))
			{
				return;
			}
			// A merge with the parent replaces these copies, so a local call would be left calling a discarded one.
			FText Reason;
			TestFalse(TEXT("With a parent, it is refused"), CanAddModule(*System, StackOf(GetEmitterHandle(), ENiagaraScriptUsage::ParticleUpdateScript, FGuid()), *ParentScratchPad, INDEX_NONE, Reason));

			EmitterData->RemoveParent();
			const int32 NumModules = UpdateModules().Num();
			UNiagaraNodeFunctionCall* AddedModule = NodeOf(*System, AddModule(*System, StackOf(GetEmitterHandle(), ENiagaraScriptUsage::ParticleUpdateScript, FGuid()), *ParentScratchPad, INDEX_NONE));
			TestTrue(TEXT("Without a parent, the emitter's parent scratch pad is added"), AddedModule != nullptr && UpdateModules().Num() == NumModules + 1 && AddedModule->FunctionScript == ParentScratchPad);
		});

		It("Notifies once inside its transaction, and only the open stack it added to refreshes", [this, CreateOwnedModule]()
		{
			CreateModel();
			UNiagaraScript* Script = CreateOwnedModule();
			TArray<UNiagaraStackScriptItemGroup*> Groups;
			Model->GetEmitterHandleViewModelById(EmitterId)->GetEmitterStackViewModel()->GetRootEntry()->GetUnfilteredChildrenOfType(Groups, true);
			UNiagaraStackScriptItemGroup* const* UpdateGroup = Groups.FindByPredicate([](const UNiagaraStackScriptItemGroup* Group) { return Group->GetScriptUsage() == ENiagaraScriptUsage::ParticleUpdateScript; });
			UNiagaraStackScriptItemGroup* const* SpawnGroup = Groups.FindByPredicate([](const UNiagaraStackScriptItemGroup* Group) { return Group->GetScriptUsage() == ENiagaraScriptUsage::ParticleSpawnScript; });
			if (UpdateGroup == nullptr || SpawnGroup == nullptr)
			{
				AddError(TEXT("The open editor shows the particle spawn and update stacks"));
				return;
			}
			UNiagaraStackScriptItemGroup* Update = *UpdateGroup;
			UNiagaraStackScriptItemGroup* Spawn = *SpawnGroup;
			FNiagaraEditorTestUtilities::TScopedDelegateCounter Added(OnModuleAdded());
			FNiagaraEditorTestUtilities::TScopedDelegateCounter SpawnRestructures(Spawn->OnStructureChanged());

			UNiagaraNodeFunctionCall* ModuleNode = NodeOf(*System, AddModule(*System, StackOf(GetEmitterHandle(), ENiagaraScriptUsage::ParticleUpdateScript, FGuid()), *Script, INDEX_NONE));
			TestNotNull(TEXT("The add succeeds"), ModuleNode);
			TestEqual(TEXT("Adding notifies once"), Added.Count, 1);
			TestEqual(TEXT("Inside its transaction"), Added.CountInsideTransaction, 1);
			TestTrue(TEXT("For the system and the module"), Added.LastArguments.IsSet() && Added.LastArguments->Get<0>() == System.Get() && ModuleNode != nullptr && Added.LastArguments->Get<1>() == ModuleOf(*System, *ModuleNode));
			TArray<UNiagaraStackModuleItem*> UpdateItems;
			Update->GetUnfilteredChildrenOfType(UpdateItems);
			TestTrue(TEXT("The open update stack lists it when the add returns"), UpdateItems.ContainsByPredicate([ModuleNode](const UNiagaraStackModuleItem* Item) { return &Item->GetModuleNode() == ModuleNode; }));
			TestEqual(TEXT("The spawn stack, in the same graph, is not rebuilt"), SpawnRestructures.Count, 0);

			TestNull(TEXT("A refused add"), NodeOf(*System, AddModule(*System, StackOf(GetEmitterHandle(), ENiagaraScriptUsage::EmitterSpawnScript, FGuid()), *Script, INDEX_NONE)));
			TestEqual(TEXT("Notifies nothing"), Added.Count, 1);

			Model->Cleanup();
			Model.Reset();
			TestFalse(TEXT("A closed editor's stacks unbind"), OnModuleAdded().IsBoundToObject(Update));
		});

		It("Moves the module to the nearest place its dependencies allow when asked, and not otherwise", [this, CreateOwnedModule, UpdateModules]()
		{
			// The fix-up reads the stack's modules from the open editor's view of the system, as the add menu always has one.
			CreateModel();
			UNiagaraScript* Provider = CreateOwnedModule();
			Provider->GetLatestScriptData()->ProvidedDependencies.Add(TEXT("TestDependency"));
			UNiagaraScript* Dependent = CreateOwnedModule();
			FNiagaraModuleDependency Dependency;
			Dependency.Id = TEXT("TestDependency");
			Dependency.Type = ENiagaraModuleDependencyType::PostDependency;
			Dependent->GetLatestScriptData()->RequiredDependencies.Add(Dependency);
			UNiagaraNodeFunctionCall* Provided = NodeOf(*System, AddModule(*System, StackOf(GetEmitterHandle(), ENiagaraScriptUsage::ParticleUpdateScript, FGuid()), *Provider, INDEX_NONE));

			FAddModuleOptions Fixup;
			Fixup.bFixupIndexForDependencies = true;
			UNiagaraNodeFunctionCall* Moved = NodeOf(*System, AddModule(*System, StackOf(GetEmitterHandle(), ENiagaraScriptUsage::ParticleUpdateScript, FGuid()), *Dependent, INDEX_NONE, Fixup));
			const TArray<UNiagaraNodeFunctionCall*> Modules = UpdateModules();
			TestTrue(TEXT("Appended, it runs just before the module its dependency must follow"), Provided != nullptr && Moved != nullptr && Modules.IndexOfByKey(Moved) == Modules.IndexOfByKey(Provided) - 1);
			UNiagaraNodeFunctionCall* Kept = NodeOf(*System, AddModule(*System, StackOf(GetEmitterHandle(), ENiagaraScriptUsage::ParticleUpdateScript, FGuid()), *Dependent, INDEX_NONE));
			TestTrue(TEXT("Without the option, it stays where asked"), Kept != nullptr && UpdateModules().Last() == Kept);
		});

		It("Requests no compile when told not to, for an editor that compiles on its own setting", [this, CreateOwnedModule]()
		{
			UNiagaraScript* Script = CreateOwnedModule();
			System->KillAllActiveCompilations();
			FAddModuleOptions Options;
			Options.bRequestCompile = false;
			TestNotNull(TEXT("The add succeeds"), NodeOf(*System, AddModule(*System, StackOf(GetEmitterHandle(), ENiagaraScriptUsage::ParticleUpdateScript, FGuid()), *Script, INDEX_NONE, Options)));
			TestFalse(TEXT("No compile is requested"), System->HasOutstandingCompilationRequests());
		});

		It("The stack's add menu adds through the native operation, refreshing its stack once and leaving the compile to Auto Compile", [this, CreateOwnedModule, UpdateModules]()
		{
			UNiagaraScript* Script = CreateOwnedModule();
			CreateModel();
			TArray<UNiagaraStackScriptItemGroup*> Groups;
			Model->GetEmitterHandleViewModelById(EmitterId)->GetEmitterStackViewModel()->GetRootEntry()->GetUnfilteredChildrenOfType(Groups, true);
			UNiagaraStackScriptItemGroup* const* UpdateGroup = Groups.FindByPredicate([](const UNiagaraStackScriptItemGroup* Group) { return Group->GetScriptUsage() == ENiagaraScriptUsage::ParticleUpdateScript; });
			if (UpdateGroup == nullptr || (*UpdateGroup)->GetAddUtilities() == nullptr)
			{
				AddError(TEXT("The open editor shows the particle update stack with its add menu"));
				return;
			}
			UNiagaraStackScriptItemGroup* Update = *UpdateGroup;
			TArray<TSharedRef<INiagaraStackItemGroupAddAction>> Actions;
			Update->GetAddUtilities()->GenerateAddActions(Actions);
			const FString ScratchPadName = FNiagaraEditorUtilities::FormatScriptName(Script->GetFName(), true).ToString();
			const TSharedRef<INiagaraStackItemGroupAddAction>* Action = Actions.FindByPredicate([&ScratchPadName](const TSharedRef<INiagaraStackItemGroupAddAction>& Candidate) { return Candidate->GetDisplayName().ToString() == ScratchPadName; });
			if (!TestNotNull(TEXT("The menu offers the system's scratch pad"), Action))
			{
				return;
			}

			const int32 NumModules = UpdateModules().Num();
			System->KillAllActiveCompilations();
			FNiagaraEditorTestUtilities::TScopedDelegateCounter Added(OnModuleAdded());
			FNiagaraEditorTestUtilities::TScopedDelegateCounter Restructures(Update->OnStructureChanged());
			Update->GetAddUtilities()->ExecuteAddAction(*Action, INDEX_NONE);
			TestTrue(TEXT("The menu adds the module"), UpdateModules().Num() == NumModules + 1 && UpdateModules().Last()->FunctionScript == Script);
			TestEqual(TEXT("Through the native operation, which notifies once"), Added.Count, 1);
			TestEqual(TEXT("The update stack rebuilds once, not again when the menu's add returns"), Restructures.Count, 1);
			TArray<UNiagaraStackModuleItem*> UpdateItems;
			Update->GetUnfilteredChildrenOfType(UpdateItems);
			TestEqual(TEXT("And lists it once"), UpdateItems.FilterByPredicate([Script](const UNiagaraStackModuleItem* Item) { return Item->GetModuleNode().FunctionScript == Script; }).Num(), 1);
			TestFalse(TEXT("With Auto Compile off, nothing requests a compile"), System->HasOutstandingCompilationRequests());
		});

		It("The stack's add menu adds a module asset through the native operation, fixing up its place only when appending", [this, UpdateModules]()
		{
			UNiagaraScript* Drag = LoadObject<UNiagaraScript>(nullptr, TEXT("/Niagara/Modules/Update/Forces/Drag.Drag"));
			UNiagaraScript* Solver = LoadObject<UNiagaraScript>(nullptr, TEXT("/Niagara/Modules/Solvers/SolveForcesAndVelocity.SolveForcesAndVelocity"));
			if (!TestNotNull(TEXT("Drag loads"), Drag) || !TestNotNull(TEXT("The solver loads"), Solver))
			{
				return;
			}
			const bool bDragRunsBeforeSolver = Drag->GetLatestScriptData()->RequiredDependencies.ContainsByPredicate([](const FNiagaraModuleDependency& Dependency) { return Dependency.Id == FName(TEXT("SolveForcesAndVelocity")) && Dependency.Type == ENiagaraModuleDependencyType::PostDependency; });
			UNiagaraNodeFunctionCall* SolverNode = NodeOf(*System, AddModule(*System, StackOf(GetEmitterHandle(), ENiagaraScriptUsage::ParticleUpdateScript, FGuid()), *Solver, INDEX_NONE));
			if (!TestTrue(TEXT("Drag must run before the solver"), bDragRunsBeforeSolver) || !TestNotNull(TEXT("The solver is added"), SolverNode))
			{
				return;
			}
			CreateModel();
			TArray<UNiagaraStackScriptItemGroup*> Groups;
			Model->GetEmitterHandleViewModelById(EmitterId)->GetEmitterStackViewModel()->GetRootEntry()->GetUnfilteredChildrenOfType(Groups, true);
			UNiagaraStackScriptItemGroup* const* UpdateGroup = Groups.FindByPredicate([](const UNiagaraStackScriptItemGroup* Group) { return Group->GetScriptUsage() == ENiagaraScriptUsage::ParticleUpdateScript; });
			if (UpdateGroup == nullptr || (*UpdateGroup)->GetAddUtilities() == nullptr)
			{
				AddError(TEXT("The open editor shows the particle update stack with its add menu"));
				return;
			}
			UNiagaraStackScriptItemGroup* Update = *UpdateGroup;
			TArray<TSharedRef<INiagaraStackItemGroupAddAction>> Actions;
			Update->GetAddUtilities()->GenerateAddActions(Actions);
			const FString DragPath = Drag->GetPathName();
			const TSharedRef<INiagaraStackItemGroupAddAction>* Action = Actions.FindByPredicate([&DragPath](const TSharedRef<INiagaraStackItemGroupAddAction>& Candidate) { return Candidate->GetDescription().ToString().Contains(DragPath); });
			if (!TestNotNull(TEXT("The menu offers Drag"), Action))
			{
				return;
			}

			FNiagaraEditorTestUtilities::TScopedDelegateCounter Restructures(Update->OnStructureChanged());
			Update->GetAddUtilities()->ExecuteAddAction(*Action, INDEX_NONE);
			TArray<UNiagaraNodeFunctionCall*> Modules = UpdateModules();
			const int32 AppendedIndex = Modules.IndexOfByPredicate([Drag](const UNiagaraNodeFunctionCall* Node) { return Node->FunctionScript == Drag; });
			TestEqual(TEXT("Appended, it lands just before the solver"), AppendedIndex, Modules.IndexOfByKey(SolverNode) - 1);
			TestEqual(TEXT("The update stack rebuilds once"), Restructures.Count, 1);

			const int32 AfterSolver = Modules.IndexOfByKey(SolverNode) + 1;
			Update->GetAddUtilities()->ExecuteAddAction(*Action, AfterSolver);
			Modules = UpdateModules();
			TestTrue(TEXT("At an index the user chose, it stays there"), Modules.IsValidIndex(AfterSolver) && Modules[AfterSolver]->FunctionScript == Drag);
		});

		It("The stack's add menu makes a new scratch pad module, places it natively and opens it for renaming, in one undo step", [this, UpdateModules]()
		{
			CreateModel();
			TArray<UNiagaraStackScriptItemGroup*> Groups;
			Model->GetEmitterHandleViewModelById(EmitterId)->GetEmitterStackViewModel()->GetRootEntry()->GetUnfilteredChildrenOfType(Groups, true);
			UNiagaraStackScriptItemGroup* const* UpdateGroup = Groups.FindByPredicate([](const UNiagaraStackScriptItemGroup* Group) { return Group->GetScriptUsage() == ENiagaraScriptUsage::ParticleUpdateScript; });
			if (UpdateGroup == nullptr || (*UpdateGroup)->GetAddUtilities() == nullptr)
			{
				AddError(TEXT("The open editor shows the particle update stack with its add menu"));
				return;
			}
			UNiagaraStackScriptItemGroup* Update = *UpdateGroup;
			TArray<TSharedRef<INiagaraStackItemGroupAddAction>> Actions;
			Update->GetAddUtilities()->GenerateAddActions(Actions);
			const TSharedRef<INiagaraStackItemGroupAddAction>* Action = Actions.FindByPredicate([](const TSharedRef<INiagaraStackItemGroupAddAction>& Candidate) { return Candidate->GetDisplayName().ToString() == TEXT("New Scratch Pad Module"); });
			if (!TestNotNull(TEXT("The menu offers a new scratch pad module of the system"), Action))
			{
				return;
			}

			const int32 NumModules = UpdateModules().Num();
			const int32 NumScratchPads = System->ScratchPadScripts.Num();
			const int32 QueueLength = GEditor->Trans->GetQueueLength();
			FNiagaraEditorTestUtilities::TScopedDelegateCounter Added(OnModuleAdded());
			FNiagaraEditorTestUtilities::TScopedDelegateCounter Restructures(Update->OnStructureChanged());
			TArray<FName> FocusedTabs;
			const FDelegateHandle FocusHandle = Model->OnRequestFocusTab().AddLambda([&FocusedTabs](FName TabName, bool) { FocusedTabs.Add(TabName); });
			Update->GetAddUtilities()->ExecuteAddAction(*Action, INDEX_NONE);
			Model->OnRequestFocusTab().Remove(FocusHandle);

			UNiagaraScript* ScratchPad = System->ScratchPadScripts.Num() == NumScratchPads + 1 ? System->ScratchPadScripts.Last().Get() : nullptr;
			if (!TestNotNull(TEXT("The menu makes a scratch pad of the system"), ScratchPad))
			{
				return;
			}
			TestTrue(TEXT("And places a call to it"), UpdateModules().Num() == NumModules + 1 && UpdateModules().Last()->FunctionScript == ScratchPad);
			TestEqual(TEXT("Through the native operation, which notifies once"), Added.Count, 1);
			TestEqual(TEXT("The update stack rebuilds once"), Restructures.Count, 1);
			const TSharedPtr<FNiagaraScratchPadScriptViewModel> Active = Model->GetScriptScratchPadViewModel()->GetActiveScriptViewModel();
			TestTrue(TEXT("The new scratch pad is open, waiting for its name"), Active.IsValid() && Active->GetOriginalScript() == ScratchPad && Active->GetIsPendingRename());
			TestTrue(TEXT("In the scratch pad tab"), FocusedTabs == TArray<FName>({ FNiagaraSystemToolkitModeBase::ScratchPadScriptsTabID }));
			TestEqual(TEXT("Making and placing it is one undo step"), GEditor->Trans->GetQueueLength(), QueueLength + 1);

			TestTrue(TEXT("Undo"), GEditor->UndoTransaction());
			TestTrue(TEXT("Undo removes both the call and the scratch pad"), UpdateModules().Num() == NumModules && System->ScratchPadScripts.Num() == NumScratchPads);
			TestTrue(TEXT("Redo"), GEditor->RedoTransaction());
			TestTrue(TEXT("Redo brings both back"), UpdateModules().Num() == NumModules + 1 && System->ScratchPadScripts.Num() == NumScratchPads + 1);

			// Undo and redo rebuilt the stack, so the group is looked up again.
			Groups.Reset();
			Model->GetEmitterHandleViewModelById(EmitterId)->GetEmitterStackViewModel()->GetRootEntry()->GetUnfilteredChildrenOfType(Groups, true);
			UpdateGroup = Groups.FindByPredicate([](const UNiagaraStackScriptItemGroup* Group) { return Group->GetScriptUsage() == ENiagaraScriptUsage::ParticleUpdateScript; });
			if (UpdateGroup == nullptr || (*UpdateGroup)->GetAddUtilities() == nullptr)
			{
				AddError(TEXT("The open editor still shows the particle update stack with its add menu"));
				return;
			}
			Update = *UpdateGroup;
			Actions.Reset();
			Update->GetAddUtilities()->GenerateAddActions(Actions);
			const TSharedRef<INiagaraStackItemGroupAddAction>* LocalAction = Actions.FindByPredicate([](const TSharedRef<INiagaraStackItemGroupAddAction>& Candidate) { return Candidate->GetDisplayName().ToString() == TEXT("New Emitter Local Scratch Pad Module"); });
			if (!TestNotNull(TEXT("An emitter's stack also offers a new scratch pad module of the emitter's own"), LocalAction))
			{
				return;
			}
			Update->GetAddUtilities()->ExecuteAddAction(*LocalAction, INDEX_NONE);
			const UNiagaraScript* LocalScratchPad = UpdateModules().Num() == NumModules + 2 ? ToRawPtr(UpdateModules().Last()->FunctionScript) : nullptr;
			TestTrue(TEXT("Which the emitter owns rather than the system"), LocalScratchPad != nullptr && LocalScratchPad->GetTypedOuter<UNiagaraEmitter>() != nullptr && System->ScratchPadScripts.Num() == NumScratchPads + 1);
		});

		for (bool bShouldTransact : {true, false})
		{
			It(bShouldTransact ? "Joins an outer transaction" : "Opted out records in an outer transaction", [this, bShouldTransact, CreateOwnedModule, UpdateModules]()
			{
				UNiagaraScript* Script = CreateOwnedModule();
				const int32 NumModules = UpdateModules().Num();
				FNiagaraEditorTestUtilities::TScopedDelegateCounter Added(OnModuleAdded());
				{
					const FScopedTransaction Outer(NSLOCTEXT("NiagaraModuleAssetOperationsTests", "GroupedAdds", "Add modules"));
					TestNotNull(TEXT("The first add succeeds"), NodeOf(*System, AddModule(*System, StackOf(GetEmitterHandle(), ENiagaraScriptUsage::ParticleUpdateScript, FGuid()), *Script, INDEX_NONE, FAddModuleOptions(), bShouldTransact)));
					TestNotNull(TEXT("The second add succeeds"), NodeOf(*System, AddModule(*System, StackOf(GetEmitterHandle(), ENiagaraScriptUsage::ParticleUpdateScript, FGuid()), *Script, INDEX_NONE, FAddModuleOptions(), bShouldTransact)));
				}
				TestEqual(TEXT("Both are the outer transaction"), GEditor->Trans->GetQueueLength(), 1);
				TestEqual(TEXT("Each add notifies, inside it"), Added.CountInsideTransaction, 2);
				TestTrue(TEXT("Undo"), GEditor->UndoTransaction());
				TestEqual(TEXT("Undo removes both"), UpdateModules().Num(), NumModules);
				TestTrue(TEXT("Redo"), GEditor->RedoTransaction());
				TestEqual(TEXT("Redo adds both"), UpdateModules().Num(), NumModules + 2);
			});
		}
	});

	Describe("AddSetParametersModule", [this]()
	{
		BeforeEach([this]()
		{
			GEditor->Trans->Reset(NSLOCTEXT("NiagaraModuleAssetOperationsTests", "SetParametersSetup", "Set Parameters test setup"));
		});

		auto UpdateModules = [this]()
		{
			TArray<UNiagaraNodeFunctionCall*> Modules;
			FNiagaraStackGraphUtilities::GetOrderedModuleNodes(*Graph->FindOutputNode(ENiagaraScriptUsage::ParticleUpdateScript), Modules);
			return Modules;
		};
		auto MakeEntry = [](const FNiagaraTypeDefinition& Type, FName Name)
		{
			FSetParametersEntry Entry;
			Entry.Target = FNiagaraVariableBase(Type, Name);
			return Entry;
		};

		It("Adds a module writing its entries at an index and requests a compile, in a transaction undo and redo replay", [this, UpdateModules, MakeEntry]()
		{
			const FLinearColor Red(1.0f, 0.0f, 0.0f, 1.0f);
			TArray<FSetParametersEntry> Entries = { MakeEntry(FNiagaraTypeDefinition::GetColorDef(), "Particles.Color"), MakeEntry(FNiagaraTypeDefinition::GetFloatDef(), "Particles.Mass") };
			Entries[0].Value = FNiagaraVariant(&Red, sizeof(Red));
			FString RedDefault;
			GetDefault<UEdGraphSchema_Niagara>()->TryGetPinDefaultValueFromNiagaraVariant(Entries[0].Target, Entries[0].Value, RedDefault);
			const int32 NumModules = UpdateModules().Num();
			System->KillAllActiveCompilations();

			UNiagaraNodeAssignment* Last = Cast<UNiagaraNodeAssignment>(NodeOf(*System, AddSetParametersModule(*System, StackOf(GetEmitterHandle(), ENiagaraScriptUsage::ParticleUpdateScript, FGuid()), Entries, INDEX_NONE)));
			if (!TestNotNull(TEXT("The add succeeds"), Last))
			{
				return;
			}
			TestTrue(TEXT("INDEX_NONE appends it"), UpdateModules().Num() == NumModules + 1 && UpdateModules().Last() == Last);
			TestTrue(TEXT("And requests a compile"), System->HasOutstandingCompilationRequests());
			if (TestEqual(TEXT("It writes each entry"), Last->NumTargets(), 2))
			{
				TestTrue(TEXT("In the order given"), Last->GetAssignmentTarget(0) == FNiagaraVariable(FNiagaraTypeDefinition::GetColorDef(), "Particles.Color") && Last->GetAssignmentTarget(1) == FNiagaraVariable(FNiagaraTypeDefinition::GetFloatDef(), "Particles.Mass"));
				TestTrue(TEXT("Holding the value given"), !RedDefault.IsEmpty() && Last->GetAssignmentDefaults()[0] == RedDefault);
				TestEqual(TEXT("And for no value the default the add menu gives the target"), Last->GetAssignmentDefaults()[1], FNiagaraConstants::GetAttributeDefaultValue(Entries[1].Target));
			}
			UNiagaraNodeAssignment* First = Cast<UNiagaraNodeAssignment>(NodeOf(*System, AddSetParametersModule(*System, StackOf(GetEmitterHandle(), ENiagaraScriptUsage::ParticleUpdateScript, FGuid()), { MakeEntry(FNiagaraTypeDefinition::GetFloatDef(), "Particles.SetParametersFirst") }, 0)));
			TestTrue(TEXT("Inserting at 0 puts it first"), First != nullptr && UpdateModules().Num() == NumModules + 2 && UpdateModules()[0] == First);
			TestEqual(TEXT("Each add is a transaction"), GEditor->Trans->GetQueueLength(), 2);

			TestTrue(TEXT("Undo the insert"), GEditor->UndoTransaction());
			TestTrue(TEXT("Undo the append"), GEditor->UndoTransaction());
			TestEqual(TEXT("Undo leaves the stack as it was"), UpdateModules().Num(), NumModules);
			TestTrue(TEXT("Redo the append"), GEditor->RedoTransaction());
			const UNiagaraNodeAssignment* Redone = UpdateModules().Num() == NumModules + 1 ? Cast<UNiagaraNodeAssignment>(UpdateModules().Last()) : nullptr;
			TestTrue(TEXT("Redo brings it back with its entries"), Redone != nullptr && Redone->NumTargets() == 2 && Redone->GetAssignmentDefaults()[0] == RedDefault);
		});

		It("Adds an empty module for no entries, as the add menu makes one to fill in", [this, UpdateModules]()
		{
			const int32 NumModules = UpdateModules().Num();
			UNiagaraNodeAssignment* Empty = Cast<UNiagaraNodeAssignment>(NodeOf(*System, AddSetParametersModule(*System, StackOf(GetEmitterHandle(), ENiagaraScriptUsage::ParticleUpdateScript, FGuid()), {}, INDEX_NONE)));
			TestTrue(TEXT("The module is added, writing nothing"), Empty != nullptr && Empty->NumTargets() == 0 && UpdateModules().Num() == NumModules + 1);
		});

		It("Refuses before writing what CanAddSetParametersModule refuses, saying why", [this, UpdateModules, MakeEntry]()
		{
			const int32 NumModules = UpdateModules().Num();
			FNiagaraEditorTestUtilities::TScopedDelegateCounter Added(OnModuleAdded());
			auto TestRefused = [this, &UpdateModules, &Added, NumModules](const TCHAR* What, const FNiagaraEmitterHandle& InEmitterHandle, ENiagaraScriptUsage Usage, FGuid UsageId, TConstArrayView<FSetParametersEntry> Entries, int32 Index, const TCHAR* Needle)
			{
				FText Reason;
				TestFalse(FString::Printf(TEXT("%s: CanAddSetParametersModule refuses"), What), CanAddSetParametersModule(*System, StackOf(InEmitterHandle, Usage, UsageId), Entries, Index, Reason));
				TestTrue(FString::Printf(TEXT("%s: says why, mentioning '%s': %s"), What, Needle, *Reason.ToString()), Reason.ToString().Contains(Needle));
				TestNull(FString::Printf(TEXT("%s: AddSetParametersModule refuses"), What), Cast<UNiagaraNodeAssignment>(NodeOf(*System, AddSetParametersModule(*System, StackOf(InEmitterHandle, Usage, UsageId), Entries, Index))));
				TestEqual(FString::Printf(TEXT("%s: adds nothing"), What), UpdateModules().Num(), NumModules);
				TestEqual(FString::Printf(TEXT("%s: records no transaction"), What), GEditor->Trans->GetQueueLength(), 0);
				TestEqual(FString::Printf(TEXT("%s: notifies nothing"), What), Added.Count, 0);
			};
			const TArray<FSetParametersEntry> Mass = { MakeEntry(FNiagaraTypeDefinition::GetFloatDef(), "Particles.Mass") };
			TestRefused(TEXT("An index past the end"), GetEmitterHandle(), ENiagaraScriptUsage::ParticleUpdateScript, FGuid(), Mass, NumModules + 1, TEXT("is outside the stack"));
			TestRefused(TEXT("A negative index other than INDEX_NONE"), GetEmitterHandle(), ENiagaraScriptUsage::ParticleUpdateScript, FGuid(), Mass, -2, TEXT("is outside the stack"));
			TestRefused(TEXT("A system stack with an emitter"), GetEmitterHandle(), ENiagaraScriptUsage::SystemSpawnScript, FGuid(), Mass, INDEX_NONE, TEXT("names no stack"));
			TestRefused(TEXT("An emitter stack without one"), FNiagaraEmitterHandle(), ENiagaraScriptUsage::ParticleUpdateScript, FGuid(), Mass, INDEX_NONE, TEXT("names no stack"));
			TestRefused(TEXT("A simulation stage the emitter does not have"), GetEmitterHandle(), ENiagaraScriptUsage::ParticleSimulationStageScript, FGuid::NewGuid(), Mass, INDEX_NONE, TEXT("has no"));
			TestRefused(TEXT("A target without a namespace"), GetEmitterHandle(), ENiagaraScriptUsage::ParticleUpdateScript, FGuid(), { MakeEntry(FNiagaraTypeDefinition::GetFloatDef(), "Mass") }, INDEX_NONE, TEXT("with its namespace"));
			TestRefused(TEXT("A target without a type"), GetEmitterHandle(), ENiagaraScriptUsage::ParticleUpdateScript, FGuid(), { MakeEntry(FNiagaraTypeDefinition(), "Particles.Mass") }, INDEX_NONE, TEXT("needs a concrete type"));
			TestRefused(TEXT("A target written twice"), GetEmitterHandle(), ENiagaraScriptUsage::ParticleUpdateScript, FGuid(), { Mass[0], Mass[0] }, INDEX_NONE, TEXT("more than once"));

			const float One = 1.0f;
			FSetParametersEntry FloatForColor = MakeEntry(FNiagaraTypeDefinition::GetColorDef(), "Particles.Color");
			FloatForColor.Value = FNiagaraVariant(&One, sizeof(One));
			TestRefused(TEXT("A value of another type"), GetEmitterHandle(), ENiagaraScriptUsage::ParticleUpdateScript, FGuid(), { FloatForColor }, INDEX_NONE, TEXT("the parameter's type"));
			FSetParametersEntry ObjectValue = MakeEntry(FNiagaraTypeDefinition(UObject::StaticClass()), "Emitter.SetParametersObject");
			ObjectValue.Value = FNiagaraVariant(TObjectPtr<UObject>(System.Get()));
			TestRefused(TEXT("An object value"), GetEmitterHandle(), ENiagaraScriptUsage::ParticleUpdateScript, FGuid(), { ObjectValue }, INDEX_NONE, TEXT("object value"));
			TestRefused(TEXT("A target with an empty namespace"), GetEmitterHandle(), ENiagaraScriptUsage::ParticleUpdateScript, FGuid(), { MakeEntry(FNiagaraTypeDefinition::GetFloatDef(), "Particles..Mass") }, INDEX_NONE, TEXT("with its namespace"));
			const int32 Undeclared = 12345;
			FSetParametersEntry UndeclaredEnum = MakeEntry(FNiagaraTypeDefinition(StaticEnum<ENiagaraExecutionState>()), "Emitter.SetParametersEnum");
			UndeclaredEnum.Value = FNiagaraVariant(&Undeclared, sizeof(Undeclared));
			TestRefused(TEXT("An enum value the enum does not declare"), GetEmitterHandle(), ENiagaraScriptUsage::ParticleUpdateScript, FGuid(), { UndeclaredEnum }, INDEX_NONE, TEXT("declares"));
			FSetParametersEntry UnparsedText = MakeEntry(FNiagaraTypeDefinition::GetIDDef(), "Particles.SetParametersId");
			UnparsedText.DefaultText = TEXT("not an id");
			TestRefused(TEXT("Default text the type cannot parse"), GetEmitterHandle(), ENiagaraScriptUsage::ParticleUpdateScript, FGuid(), { UnparsedText }, INDEX_NONE, TEXT("pin default"));
			FSetParametersEntry TextAndValue = MakeEntry(FNiagaraTypeDefinition::GetFloatDef(), "Particles.Mass");
			TextAndValue.DefaultText = TEXT("0");
			TextAndValue.Value = FNiagaraVariant(&One, sizeof(One));
			TestRefused(TEXT("Default text with a value as well"), GetEmitterHandle(), ENiagaraScriptUsage::ParticleUpdateScript, FGuid(), { TextAndValue }, INDEX_NONE, TEXT("either one"));
		});

		It("Keeps default text as written", [this, MakeEntry]()
		{
			FSetParametersEntry Float = MakeEntry(FNiagaraTypeDefinition::GetFloatDef(), "Particles.SetParametersFloatText");
			Float.DefaultText = TEXT("0");
			FSetParametersEntry Id = MakeEntry(FNiagaraTypeDefinition::GetIDDef(), "Particles.SetParametersIdText");
			Id.DefaultText = TEXT("0");
			FSetParametersEntry Vector = MakeEntry(FNiagaraTypeDefinition::GetVec3Def(), "Particles.SetParametersVectorText");
			Vector.DefaultText = TEXT("0.12345,1.0,2");
			FSetParametersEntry Lifetime = MakeEntry(FNiagaraTypeDefinition::GetFloatDef(), "Particles.Lifetime");
			Lifetime.DefaultText = FString();
			UNiagaraNodeAssignment* Added = Cast<UNiagaraNodeAssignment>(NodeOf(*System, AddSetParametersModule(*System, StackOf(GetEmitterHandle(), ENiagaraScriptUsage::ParticleUpdateScript, FGuid()), { Float, Id, Vector, Lifetime }, INDEX_NONE)));
			if (TestNotNull(TEXT("The module is added"), Added) && TestEqual(TEXT("With the four targets"), Added->NumTargets(), 4))
			{
				TestEqual(TEXT("The float's text"), Added->GetAssignmentDefaults()[0], FString(TEXT("0")));
				TestEqual(TEXT("The ID's text"), Added->GetAssignmentDefaults()[1], FString(TEXT("0")));
				TestEqual(TEXT("The vector's text, past the formatter's three decimals"), Added->GetAssignmentDefaults()[2], FString(TEXT("0.12345,1.0,2")));
				TestEqual(TEXT("Empty text, not the attribute's default"), Added->GetAssignmentDefaults()[3], FString());
			}
		});

		It("Takes a value for a static target", [this, MakeEntry]()
		{
			const FNiagaraBool True(true);
			FSetParametersEntry Entry = MakeEntry(FNiagaraTypeDefinition::GetBoolDef().ToStaticDef(), "Emitter.SetParametersStatic");
			Entry.Value = FNiagaraVariant(&True, sizeof(True));
			FText Reason;
			TestTrue(FString::Printf(TEXT("The value is accepted: %s"), *Reason.ToString()), CanAddSetParametersModule(*System, StackOf(GetEmitterHandle(), ENiagaraScriptUsage::EmitterUpdateScript, FGuid()), { Entry }, INDEX_NONE, Reason));
			UNiagaraNodeAssignment* Added = Cast<UNiagaraNodeAssignment>(NodeOf(*System, AddSetParametersModule(*System, StackOf(GetEmitterHandle(), ENiagaraScriptUsage::EmitterUpdateScript, FGuid()), { Entry }, INDEX_NONE)));
			TestTrue(TEXT("And held by the module"), Added != nullptr && Added->NumTargets() == 1 && Added->GetAssignmentDefaults()[0] == TEXT("true"));
		});

		It("Copies a data interface value into the module's input", [this, MakeEntry]()
		{
			UNiagaraDataInterfaceCurve* Source = NewObject<UNiagaraDataInterfaceCurve>(GetTransientPackage());
			Source->Curve.AddKey(0.0f, 5.0f);
			FSetParametersEntry Entry = MakeEntry(FNiagaraTypeDefinition(UNiagaraDataInterfaceCurve::StaticClass()), "Emitter.SetParametersCurve");
			Entry.Value = FNiagaraVariant(Source);
			UNiagaraNodeAssignment* Added = Cast<UNiagaraNodeAssignment>(NodeOf(*System, AddSetParametersModule(*System, StackOf(GetEmitterHandle(), ENiagaraScriptUsage::EmitterUpdateScript, FGuid()), { Entry }, INDEX_NONE)));
			if (!TestNotNull(TEXT("The add succeeds"), Added))
			{
				return;
			}
			TArray<UNiagaraNodeInput*> Inputs;
			Graph->GetNodesOfClass<UNiagaraNodeInput>(Inputs);
			const TArray<UNiagaraNodeInput*> Curves = Inputs.FilterByPredicate([](const UNiagaraNodeInput* Input) { return Cast<UNiagaraDataInterfaceCurve>(Input->GetDataInterface()) != nullptr; });
			if (TestEqual(TEXT("The module has one curve input"), Curves.Num(), 1))
			{
				const UNiagaraDataInterfaceCurve* Copy = CastChecked<UNiagaraDataInterfaceCurve>(Curves[0]->GetDataInterface());
				TestTrue(TEXT("A copy of the value, owned by the graph"), Copy != Source && Copy->Curve == Source->Curve && Copy->IsIn(Graph));
			}
			TestTrue(TEXT("Undo"), GEditor->UndoTransaction());
			Inputs.Reset();
			Graph->GetNodesOfClass<UNiagaraNodeInput>(Inputs);
			TestFalse(TEXT("Undo removes the input with the module"), Inputs.ContainsByPredicate([](const UNiagaraNodeInput* Input) { return Cast<UNiagaraDataInterfaceCurve>(Input->GetDataInterface()) != nullptr; }));
		});

		It("Notifies once inside its transaction, and requests no compile when told not to", [this, MakeEntry]()
		{
			System->KillAllActiveCompilations();
			FNiagaraEditorTestUtilities::TScopedDelegateCounter Added(OnModuleAdded());
			FAddSetParametersModuleOptions Options;
			Options.bRequestCompile = false;
			UNiagaraNodeAssignment* ModuleNode = Cast<UNiagaraNodeAssignment>(NodeOf(*System, AddSetParametersModule(*System, StackOf(GetEmitterHandle(), ENiagaraScriptUsage::ParticleUpdateScript, FGuid()), { MakeEntry(FNiagaraTypeDefinition::GetFloatDef(), "Particles.Mass") }, INDEX_NONE, Options)));
			TestNotNull(TEXT("The add succeeds"), ModuleNode);
			TestEqual(TEXT("Adding notifies once"), Added.Count, 1);
			TestEqual(TEXT("Inside its transaction"), Added.CountInsideTransaction, 1);
			TestTrue(TEXT("For the system and the module"), Added.LastArguments.IsSet() && Added.LastArguments->Get<0>() == System.Get() && ModuleNode != nullptr && Added.LastArguments->Get<1>() == ModuleOf(*System, *ModuleNode));
			TestFalse(TEXT("No compile is requested"), System->HasOutstandingCompilationRequests());
		});

		It("The stack's add menu adds Set Parameters through the native operation, refreshing its stack once and leaving the compile to Auto Compile", [this, UpdateModules]()
		{
			CreateModel();
			TArray<UNiagaraStackScriptItemGroup*> Groups;
			Model->GetEmitterHandleViewModelById(EmitterId)->GetEmitterStackViewModel()->GetRootEntry()->GetUnfilteredChildrenOfType(Groups, true);
			UNiagaraStackScriptItemGroup* const* UpdateGroup = Groups.FindByPredicate([](const UNiagaraStackScriptItemGroup* Group) { return Group->GetScriptUsage() == ENiagaraScriptUsage::ParticleUpdateScript; });
			if (UpdateGroup == nullptr || (*UpdateGroup)->GetAddUtilities() == nullptr)
			{
				AddError(TEXT("The open editor shows the particle update stack with its add menu"));
				return;
			}
			UNiagaraStackScriptItemGroup* Update = *UpdateGroup;
			TArray<TSharedRef<INiagaraStackItemGroupAddAction>> Actions;
			Update->GetAddUtilities()->GenerateAddActions(Actions);
			const TSharedRef<INiagaraStackItemGroupAddAction>* EmptyAction = Actions.FindByPredicate([](const TSharedRef<INiagaraStackItemGroupAddAction>& Candidate) { return Candidate->GetDisplayName().ToString() == TEXT("Set new or existing parameter directly"); });
			if (!TestNotNull(TEXT("The menu offers an empty Set Parameters module"), EmptyAction))
			{
				return;
			}

			const int32 NumModules = UpdateModules().Num();
			const int32 QueueLength = GEditor->Trans->GetQueueLength();
			System->KillAllActiveCompilations();
			FNiagaraEditorTestUtilities::TScopedDelegateCounter Added(OnModuleAdded());
			FNiagaraEditorTestUtilities::TScopedDelegateCounter Restructures(Update->OnStructureChanged());
			Update->GetAddUtilities()->ExecuteAddAction(*EmptyAction, INDEX_NONE);
			const UNiagaraNodeAssignment* Empty = UpdateModules().Num() == NumModules + 1 ? Cast<UNiagaraNodeAssignment>(UpdateModules().Last()) : nullptr;
			TestTrue(TEXT("The menu adds a Set Parameters module to fill in"), Empty != nullptr && Empty->NumTargets() == 0);
			TestEqual(TEXT("Through the native operation, which notifies once"), Added.Count, 1);
			TestEqual(TEXT("The update stack rebuilds once, not again when the menu's add returns"), Restructures.Count, 1);
			TestEqual(TEXT("In one undo step"), GEditor->Trans->GetQueueLength(), QueueLength + 1);
			TestFalse(TEXT("With Auto Compile off, nothing requests a compile"), System->HasOutstandingCompilationRequests());

			Update->GetAddUtilities()->ExecuteAddAction(*EmptyAction, 0);
			TestTrue(TEXT("At an index the user chose, it lands there"), UpdateModules().Num() == NumModules + 2 && UpdateModules()[0] != Empty && UpdateModules()[0]->IsA<UNiagaraNodeAssignment>());
			TestEqual(TEXT("Also through the native operation"), Added.Count, 2);
		});

		for (bool bShouldTransact : {true, false})
		{
			It(bShouldTransact ? "Joins an outer transaction" : "Opted out records in an outer transaction", [this, bShouldTransact, UpdateModules, MakeEntry]()
			{
				const int32 NumModules = UpdateModules().Num();
				FNiagaraEditorTestUtilities::TScopedDelegateCounter Added(OnModuleAdded());
				{
					const FScopedTransaction Outer(NSLOCTEXT("NiagaraModuleAssetOperationsTests", "GroupedSetParameters", "Add Set Parameters modules"));
					TestNotNull(TEXT("The first add succeeds"), Cast<UNiagaraNodeAssignment>(NodeOf(*System, AddSetParametersModule(*System, StackOf(GetEmitterHandle(), ENiagaraScriptUsage::ParticleUpdateScript, FGuid()), { MakeEntry(FNiagaraTypeDefinition::GetFloatDef(), "Particles.Mass") }, INDEX_NONE, FAddSetParametersModuleOptions(), bShouldTransact))));
					TestNotNull(TEXT("The second add succeeds"), Cast<UNiagaraNodeAssignment>(NodeOf(*System, AddSetParametersModule(*System, StackOf(GetEmitterHandle(), ENiagaraScriptUsage::ParticleUpdateScript, FGuid()), { MakeEntry(FNiagaraTypeDefinition::GetColorDef(), "Particles.Color") }, INDEX_NONE, FAddSetParametersModuleOptions(), bShouldTransact))));
				}
				TestEqual(TEXT("Both are the outer transaction"), GEditor->Trans->GetQueueLength(), 1);
				TestEqual(TEXT("Each add notifies, inside it"), Added.CountInsideTransaction, 2);
				TestTrue(TEXT("Undo"), GEditor->UndoTransaction());
				TestEqual(TEXT("Undo removes both"), UpdateModules().Num(), NumModules);
				TestTrue(TEXT("Redo"), GEditor->RedoTransaction());
				TestEqual(TEXT("Redo adds both"), UpdateModules().Num(), NumModules + 2);
			});
		}
	});

	Describe("MoveModule", [this]()
	{
		// The order a move to Index gives: the module taken out, then put in at Index, INDEX_NONE meaning last.
		auto OrderAfterMove = [](TArray<FGuid> Order, FGuid Moved, int32 Index)
		{
			Order.Remove(Moved);
			Order.Insert(Moved, Index == INDEX_NONE ? Order.Num() : Index);
			return Order;
		};

		BeforeEach([this]()
		{
			GEditor->Trans->Reset(NSLOCTEXT("NiagaraModuleAssetOperationsTests", "MoveFixture", "Move module fixture"));
		});

		It("Puts the module at the index in execution order, shifting the modules between, in one undo step", [this, OrderAfterMove]()
		{
			const TArray<FGuid> Before = GetModuleOrder();
			const int32 SourceIndex = Before.IndexOfByKey(Module->NodeGuid);
			if (!TestTrue(TEXT("The module has modules before and after it"), SourceIndex > 0 && SourceIndex < Before.Num() - 1))
			{
				return;
			}

			for (const int32 Index : { 0, SourceIndex - 1, SourceIndex + 1, Before.Num() - 1, int32(INDEX_NONE) })
			{
				GEditor->Trans->Reset(NSLOCTEXT("NiagaraModuleAssetOperationsTests", "MoveSetup", "Move module test setup"));
				FNiagaraEditorTestUtilities::TScopedDelegateCounter Moved(OnModuleMoved());
				TestTrue(FString::Printf(TEXT("Moving to %d succeeds"), Index), MoveModule(*System, ModuleHandle, Index));
				TestTrue(FString::Printf(TEXT("Moving to %d puts it there"), Index), GetModuleOrder() == OrderAfterMove(Before, Module->NodeGuid, Index));
				TestTrue(FString::Printf(TEXT("Moving to %d keeps the handle"), Index), NodeOf(*System, ModuleHandle) == Module);
				TestEqual(FString::Printf(TEXT("Moving to %d notifies once, inside the transaction"), Index), Moved.CountInsideTransaction, 1);
				TestEqual(FString::Printf(TEXT("Moving to %d is one undo step"), Index), GEditor->Trans->GetQueueLength(), 1);
				TestTrue(TEXT("Undo"), GEditor->UndoTransaction());
				TestTrue(FString::Printf(TEXT("Undoing the move to %d restores the order"), Index), GetModuleOrder() == Before);
			}

			TestTrue(TEXT("Redo"), GEditor->RedoTransaction());
			TestTrue(TEXT("Redo moves it again"), GetModuleOrder() == OrderAfterMove(Before, Module->NodeGuid, INDEX_NONE));
		});

		It("Keeps the module's input values and marks its graph for recompile", [this]()
		{
			const TArray<FNiagaraScriptCallInputHandle> Inputs = GetInputs(*System, ModuleHandle);
			const FNiagaraFloat Value(7.0f);
			if (Inputs.IsEmpty() || !TestTrue(TEXT("The module's input is set"), SetLocalInputValue(*System, Inputs[0], FConstStructView::Make(Value), false)))
			{
				AddError(TEXT("The module has an input to set"));
				return;
			}

			const FGuid ChangeIdBefore = Graph->GetChangeID();
			TestTrue(TEXT("Moving to the front succeeds"), MoveModule(*System, ModuleHandle, 0));
			TestTrue(TEXT("It lists the same inputs"), GetInputs(*System, ModuleHandle) == Inputs);
			const TOptional<FNiagaraScriptCallInputValue> Read = GetInputValue(*System, Inputs[0]);
			TestTrue(TEXT("The input keeps its value"), Read.IsSet() && Read->Mode == ENiagaraScriptCallInputValueMode::Local && Read->LocalValue.Get<FNiagaraFloat>().Value == Value.Value);
			TestNotEqual(TEXT("The graph needs a recompile"), Graph->GetChangeID(), ChangeIdBefore);
		});

		It("Moving a module to where it is records nothing", [this]()
		{
			const TArray<FGuid> Before = GetModuleOrder();
			const int32 SourceIndex = Before.IndexOfByKey(Module->NodeGuid);
			FNiagaraEditorTestUtilities::TScopedDelegateCounter Moved(OnModuleMoved());
			TestTrue(TEXT("Moving to its own index succeeds"), MoveModule(*System, ModuleHandle, SourceIndex));
			TestTrue(TEXT("The order is unchanged"), GetModuleOrder() == Before);
			TestEqual(TEXT("Nothing is notified"), Moved.Count, 0);
			TestEqual(TEXT("Nothing is recorded"), GEditor->Trans->GetQueueLength(), 0);
		});

		It("Refuses an index outside the stack and a module the system does not have, changing nothing", [this]()
		{
			const TArray<FGuid> Before = GetModuleOrder();
			FNiagaraEditorTestUtilities::TScopedDelegateCounter Moved(OnModuleMoved());
			TestFalse(TEXT("An index past the last module is refused"), MoveModule(*System, ModuleHandle, Before.Num()));
			TestFalse(TEXT("A negative index other than INDEX_NONE is refused"), MoveModule(*System, ModuleHandle, -2));
			TestFalse(TEXT("An invalid handle is refused"), MoveModule(*System, FNiagaraModuleHandle(), 0));
			TestTrue(TEXT("The order is unchanged"), GetModuleOrder() == Before);
			TestEqual(TEXT("Nothing is recorded"), GEditor->Trans->GetQueueLength(), 0);
			TestTrue(TEXT("The module is removed"), RemoveModule(*System, ModuleHandle, false));
			TestFalse(TEXT("A removed module is refused"), MoveModule(*System, ModuleHandle, 0));
			TestEqual(TEXT("Nothing is notified"), Moved.Count, 0);
		});

		for (bool bShouldTransact : {true, false})
		{
			It(bShouldTransact ? "Joins an outer transaction" : "Opted out records in an outer transaction", [this, bShouldTransact]()
			{
				const TArray<FGuid> Before = GetModuleOrder();
				{
					const FScopedTransaction Outer(NSLOCTEXT("NiagaraModuleAssetOperationsTests", "GroupedMoves", "Move modules"));
					TestTrue(TEXT("The first move succeeds"), MoveModule(*System, ModuleHandle, 0, bShouldTransact));
					TestTrue(TEXT("The second move succeeds"), MoveModule(*System, ModuleHandle, INDEX_NONE, bShouldTransact));
				}
				TestEqual(TEXT("Both are the outer transaction"), GEditor->Trans->GetQueueLength(), 1);
				TestTrue(TEXT("Undo"), GEditor->UndoTransaction());
				TestTrue(TEXT("Undo restores the order"), GetModuleOrder() == Before);
			});
		}

		It("An open stack shows the move at once", [this]()
		{
			CreateModel();
			TArray<UNiagaraStackScriptItemGroup*> Groups;
			Model->GetEmitterHandleViewModelById(EmitterId)->GetEmitterStackViewModel()->GetRootEntry()->GetUnfilteredChildrenOfType(Groups, true);
			UNiagaraStackScriptItemGroup* const* SpawnGroup = Groups.FindByPredicate([](const UNiagaraStackScriptItemGroup* Group)
			{
				return Group->GetScriptUsage() == ENiagaraScriptUsage::EmitterSpawnScript;
			});

			UNiagaraStackScriptItemGroup* const* UpdateGroup = Groups.FindByPredicate([](const UNiagaraStackScriptItemGroup* Group)
			{
				return Group->GetScriptUsage() == ENiagaraScriptUsage::EmitterUpdateScript;
			});

			if (!TestNotNull(TEXT("The open editor shows the emitter spawn stack"), SpawnGroup) || !TestNotNull(TEXT("The open editor shows the emitter update stack"), UpdateGroup))
			{
				return;
			}

			UNiagaraStackScriptItemGroup* Spawn = *SpawnGroup;
			FNiagaraEditorTestUtilities::TScopedDelegateCounter Restructures(Spawn->OnStructureChanged());
			FNiagaraEditorTestUtilities::TScopedDelegateCounter UpdateRestructures((*UpdateGroup)->OnStructureChanged());
			TestTrue(TEXT("Moving to the front succeeds"), MoveModule(*System, ModuleHandle, 0));
			TestEqual(TEXT("The stack rebuilds once"), Restructures.Count, 1);
			TestEqual(TEXT("The emitter update stack, in the same graph, is not rebuilt"), UpdateRestructures.Count, 0);
			TArray<UNiagaraStackModuleItem*> Items;
			Spawn->GetUnfilteredChildrenOfType(Items);
			TArray<FGuid> Shown;
			for (const UNiagaraStackModuleItem* Item : Items)
			{
				Shown.Add(Item->GetModuleNode().NodeGuid);
			}

			TestTrue(TEXT("It lists the modules in their new order"), Shown == GetModuleOrder());
		});
	});
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FNiagaraStackHandleValuesTest, "Niagara.Editor.AssetOperations.Stacks.RefusesMismatchedStackValues", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FNiagaraStackHandleValuesTest::RunTest(const FString& Parameters)
{
	using namespace UE::Niagara::AssetOperations;

	FGuid EmitterHandleId;
	const TStrongObjectPtr<UNiagaraSystem> System(FNiagaraEditorTestUtilities::CreateTestSystemWithEmitter(EmitterHandleId));
	const FNiagaraEmitterHandle* Emitter = System.IsValid() ? System->GetEmitterHandles().FindByPredicate([&EmitterHandleId](const FNiagaraEmitterHandle& Candidate)
	{
		return Candidate.GetId() == EmitterHandleId;
	}) : nullptr;
	if (Emitter == nullptr)
	{
		AddError(TEXT("The test system has an emitter"));
		return false;
	}

	TestFalse(TEXT("A default handle is invalid"), FNiagaraStackHandle().IsValid());
	TestFalse(TEXT("A system usage with an emitter is refused"), Private::MakeStackHandle(*Emitter, ENiagaraScriptUsage::SystemUpdateScript, FGuid()).IsValid());
	TestFalse(TEXT("An emitter usage without an emitter is refused"), Private::MakeStackHandle(FNiagaraEmitterHandle(), ENiagaraScriptUsage::ParticleUpdateScript, FGuid()).IsValid());
	TestFalse(TEXT("An id for a usage that has none is refused"), Private::MakeStackHandle(*Emitter, ENiagaraScriptUsage::ParticleUpdateScript, FGuid::NewGuid()).IsValid());
	TestFalse(TEXT("An event handler without an id is refused"), Private::MakeStackHandle(*Emitter, ENiagaraScriptUsage::ParticleEventScript, FGuid()).IsValid());
	TestFalse(TEXT("A usage that has no stack is refused"), Private::MakeStackHandle(*Emitter, ENiagaraScriptUsage::Module, FGuid()).IsValid());

	const FNiagaraStackHandle ParticleUpdate = Private::MakeStackHandle(*Emitter, ENiagaraScriptUsage::ParticleUpdateScript, FGuid());
	TestTrue(TEXT("Fitting values give the handle the factory gives"), ParticleUpdate.IsValid() && ParticleUpdate == FNiagaraStackHandle::ParticleUpdate(*Emitter));
	TestFalse(TEXT("A factory refuses an emitter that has no id"), FNiagaraStackHandle::ParticleUpdate(FNiagaraEmitterHandle()).IsValid());
	TestFalse(TEXT("A factory refuses an event handler that has no id"), FNiagaraStackHandle::EventHandler(*Emitter, FGuid()).IsValid());
	TestFalse(TEXT("A factory refuses a simulation stage that has no id"), FNiagaraStackHandle::SimulationStage(*Emitter, FGuid()).IsValid());
	TestTrue(TEXT("Interpolated spawning names the Particle Spawn stack"), Private::MakeStackHandle(*Emitter, ENiagaraScriptUsage::ParticleSpawnScriptInterpolated, FGuid()) == FNiagaraStackHandle::ParticleSpawn(*Emitter));
	TestTrue(TEXT("The system's own stacks need no emitter"), Private::MakeStackHandle(FNiagaraEmitterHandle(), ENiagaraScriptUsage::SystemSpawnScript, FGuid()) == FNiagaraStackHandle::SystemSpawn());
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FNiagaraStackListingTest, "Niagara.Editor.AssetOperations.Stacks.ListsStacksAndTheirModules", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FNiagaraStackListingTest::RunTest(const FString& Parameters)
{
	using namespace UE::Niagara::AssetOperations;

	FGuid EmitterHandleId;
	const TStrongObjectPtr<UNiagaraSystem> System(FNiagaraEditorTestUtilities::CreateTestSystemWithEmitter(EmitterHandleId));
	const FNiagaraEmitterHandle* Emitter = System.IsValid() ? System->GetEmitterHandles().FindByPredicate([&EmitterHandleId](const FNiagaraEmitterHandle& Candidate)
	{
		return Candidate.GetId() == EmitterHandleId;
	}) : nullptr;
	UNiagaraNodeOutput* Output = Emitter != nullptr ? FNiagaraEditorTestUtilities::FindTestOutputNode(*System, EmitterHandleId, ENiagaraScriptUsage::ParticleUpdateScript) : nullptr;
	if (Emitter == nullptr || Output == nullptr)
	{
		AddError(TEXT("The test system has an emitter with a particle update stack"));
		return false;
	}

	const TArray<FNiagaraStackHandle> SystemStacks = GetSystemStacks(*System);
	TestTrue(TEXT("A system has its spawn stack, then its update stack"), SystemStacks.Num() == 2 && SystemStacks[0] == FNiagaraStackHandle::SystemSpawn() && SystemStacks[1] == FNiagaraStackHandle::SystemUpdate());

	const TArray<FNiagaraStackHandle> EmitterStacks = GetEmitterStacks(*System, *Emitter);
	const TArray<FNiagaraStackHandle> FixedStacks = { FNiagaraStackHandle::EmitterSpawn(*Emitter), FNiagaraStackHandle::EmitterUpdate(*Emitter), FNiagaraStackHandle::ParticleSpawn(*Emitter), FNiagaraStackHandle::ParticleUpdate(*Emitter) };
	TestTrue(TEXT("An emitter's four fixed stacks come first, in execution order"), EmitterStacks.Num() >= 4 && TArray<FNiagaraStackHandle>(EmitterStacks.GetData(), 4) == FixedStacks);
	FGuid OtherEmitterHandleId;
	const TStrongObjectPtr<UNiagaraSystem> OtherSystem(FNiagaraEditorTestUtilities::CreateTestSystemWithEmitter(OtherEmitterHandleId));
	if (!OtherSystem.IsValid() || OtherSystem->GetEmitterHandles().IsEmpty())
	{
		AddError(TEXT("A second test system has an emitter"));
		return false;
	}
	TestTrue(TEXT("Another system's emitter has no stacks in this one"), GetEmitterStacks(*System, OtherSystem->GetEmitterHandles()[0]).IsEmpty());
	const FNiagaraStackHandle OtherParticleUpdate = FNiagaraStackHandle::ParticleUpdate(OtherSystem->GetEmitterHandles()[0]);
	FText OtherReason;
	TestTrue(TEXT("A stack of another system's emitter is a valid handle"), OtherParticleUpdate.IsValid());
	TestTrue(TEXT("It lists no modules in this system"), GetModules(*System, OtherParticleUpdate).IsEmpty());
	TestFalse(TEXT("It takes no Set Parameters module in this system"), CanAddSetParametersModule(*System, OtherParticleUpdate, TConstArrayView<FSetParametersEntry>(), INDEX_NONE, OtherReason));
	TestTrue(TEXT("The refusal names the missing emitter"), OtherReason.ToString().Contains(TEXT("does not have the emitter")));

	FSetParametersEntry Mass;
	Mass.Target = FNiagaraVariableBase(FNiagaraTypeDefinition::GetFloatDef(), "Particles.Mass");
	FSetParametersEntry Color;
	Color.Target = FNiagaraVariableBase(FNiagaraTypeDefinition::GetColorDef(), "Particles.Color");
	const FNiagaraStackHandle ParticleUpdate = FNiagaraStackHandle::ParticleUpdate(*Emitter);
	const FNiagaraModuleHandle Last = AddSetParametersModule(*System, ParticleUpdate, { Mass }, INDEX_NONE);
	const FNiagaraModuleHandle First = AddSetParametersModule(*System, ParticleUpdate, { Color }, 0);

	TArray<UNiagaraNodeFunctionCall*> ModuleNodes;
	FNiagaraStackGraphUtilities::GetOrderedModuleNodes(*Output, ModuleNodes);
	const TArray<FNiagaraModuleHandle> Modules = GetModules(*System, ParticleUpdate);
	TestTrue(TEXT("The added modules are listed where they were placed"), Modules.Num() >= 2 && First.IsValid() && Last.IsValid() && Modules[0] == First && Modules.Last() == Last);
	TestEqual(TEXT("Every module of the stack is listed"), Modules.Num(), ModuleNodes.Num());
	for (int32 Index = 0; Index < FMath::Min(Modules.Num(), ModuleNodes.Num()); ++Index)
	{
		TestTrue(TEXT("Modules are listed in execution order"), Private::FindScriptCall(*System, Modules[Index]) == ModuleNodes[Index]);
		TestTrue(TEXT("A listed call is a module"), GetScriptCallKind(*System, Modules[Index]) == ENiagaraScriptCallKind::Module);
	}

	System->GetEmitterHandle(0).SetName(TEXT("RenamedEmitter"), *System);
	TestTrue(TEXT("The handle names the same stack after its emitter is renamed"), GetModules(*System, ParticleUpdate) == Modules);

	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FNiagaraInvalidHandleTest, "Niagara.Editor.AssetOperations.Stacks.RefusesInvalidHandles", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FNiagaraInvalidHandleTest::RunTest(const FString& Parameters)
{
	using namespace UE::Niagara::AssetOperations;

	FGuid EmitterHandleId;
	const TStrongObjectPtr<UNiagaraSystem> System(FNiagaraEditorTestUtilities::CreateTestSystemWithEmitter(EmitterHandleId));
	if (!System.IsValid())
	{
		AddError(TEXT("The test system is created"));
		return false;
	}

	FText Reason;
	TestTrue(TEXT("An invalid stack handle lists no modules"), GetModules(*System, FNiagaraStackHandle()).IsEmpty());
	TestFalse(TEXT("An invalid stack handle takes no Set Parameters module"), CanAddSetParametersModule(*System, FNiagaraStackHandle(), TConstArrayView<FSetParametersEntry>(), INDEX_NONE, Reason));
	TestFalse(TEXT("The refusal says why"), Reason.IsEmpty());
	TestFalse(TEXT("An invalid module handle is not removed"), RemoveModule(*System, FNiagaraModuleHandle()));
	FSetParametersEntry Mass;
	Mass.Target = FNiagaraVariableBase(FNiagaraTypeDefinition::GetFloatDef(), "Particles.Mass");
	TestFalse(TEXT("An invalid module handle takes no entry"), CanAddSetParametersEntry(*System, FNiagaraModuleHandle(), Mass, Reason));
	TestFalse(TEXT("An invalid module handle gives up no entry"), CanRemoveSetParametersEntry(*System, FNiagaraModuleHandle(), Mass.Target, Reason));
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FNiagaraRemovedModuleHandleTest, "Niagara.Editor.AssetOperations.Stacks.RefusesHandleOfRemovedModule", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FNiagaraRemovedModuleHandleTest::RunTest(const FString& Parameters)
{
	using namespace UE::Niagara::AssetOperations;

	FGuid EmitterHandleId;
	const TStrongObjectPtr<UNiagaraSystem> System(FNiagaraEditorTestUtilities::CreateTestSystemWithEmitter(EmitterHandleId));
	if (!System.IsValid() || System->GetEmitterHandles().IsEmpty())
	{
		AddError(TEXT("The test system has an emitter"));
		return false;
	}

	FSetParametersEntry Mass;
	Mass.Target = FNiagaraVariableBase(FNiagaraTypeDefinition::GetFloatDef(), "Particles.Mass");
	FSetParametersEntry Color;
	Color.Target = FNiagaraVariableBase(FNiagaraTypeDefinition::GetColorDef(), "Particles.Color");
	const FNiagaraModuleHandle Module = AddSetParametersModule(*System, FNiagaraStackHandle::ParticleUpdate(System->GetEmitterHandles()[0]), { Mass }, INDEX_NONE, FAddSetParametersModuleOptions(), false);
	if (!TestTrue(TEXT("A placed module's handle is valid"), Module.IsValid()))
	{
		return false;
	}

	FText Reason;
	TestTrue(TEXT("The placed module takes another entry"), CanAddSetParametersEntry(*System, Module, Color, Reason));
	TestTrue(TEXT("The module is removed"), RemoveModule(*System, Module));
	TestNull(TEXT("The system no longer has the removed module"), Private::FindScriptCall(*System, Module));
	TestFalse(TEXT("A removed module is not removed again"), RemoveModule(*System, Module, false));
	TestFalse(TEXT("A removed module takes no entry"), CanAddSetParametersEntry(*System, Module, Color, Reason));
	TestTrue(TEXT("Undo succeeds"), GEditor->UndoTransaction());
	TestNotNull(TEXT("Undo has the handle name the module again"), Private::FindScriptCall(*System, Module));
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FNiagaraMergedModuleHandleTest, "Niagara.Editor.AssetOperations.Stacks.KeepsHandleAcrossParentMerge", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FNiagaraMergedModuleHandleTest::RunTest(const FString& Parameters)
{
	using namespace UE::Niagara::AssetOperations;

	const TStrongObjectPtr<UNiagaraEmitter> Parent(FNiagaraEditorTestUtilities::CreateEmptyTestEmitter());
	Parent->bIsInheritable = true;
	const TStrongObjectPtr<UNiagaraSystem> System(FNiagaraEditorTestUtilities::CreateTestSystemForEmitter(Parent.Get()));
	ON_SCOPE_EXIT
	{
		System->KillAllActiveCompilations();
		FNiagaraScriptMergeManager::Get()->ClearMergeAdapterCache();
	};
	const FVersionedNiagaraEmitter Child = System->GetEmitterHandle(0).GetInstance();
	if (!TestTrue(TEXT("The system's emitter inherits from the parent"), Child.GetEmitterData() != nullptr && Child.GetEmitterData()->GetParent().Emitter == Parent.Get()))
	{
		return false;
	}

	FSetParametersEntry Mass;
	Mass.Target = FNiagaraVariableBase(FNiagaraTypeDefinition::GetFloatDef(), "Particles.Mass");
	FAddSetParametersModuleOptions Options;
	Options.bRequestCompile = false;
	const FNiagaraModuleHandle Module = AddSetParametersModule(*System, FNiagaraStackHandle::ParticleUpdate(System->GetEmitterHandle(0)), { Mass }, INDEX_NONE, Options, false);
	const UNiagaraNodeFunctionCall* NodeBeforeMerge = Private::FindScriptCall(*System, Module);
	if (!TestNotNull(TEXT("The child has its own module"), NodeBeforeMerge))
	{
		return false;
	}

	const TArray<FNiagaraScriptCallInputHandle> InputsBeforeMerge = GetInputs(*System, Module);
	if (!TestFalse(TEXT("The module lists its input"), InputsBeforeMerge.IsEmpty()))
	{
		return false;
	}

	// A change in the parent, so the merge has something to bring in and replaces the child's graph.
	UNiagaraGraph* ParentGraph = CastChecked<UNiagaraScriptSource>(Parent->GetLatestEmitterData()->GraphSource)->NodeGraph;
	const FNiagaraVariable ParentTarget(FNiagaraTypeDefinition::GetFloatDef(), FName("Particles.MergedFromParent"));
	FNiagaraStackGraphUtilities::AddParameterModuleToStack({ ParentTarget }, *ParentGraph->FindOutputNode(ENiagaraScriptUsage::ParticleSpawnScript), INDEX_NONE, { TEXT("1.0") });
	const UNiagaraScriptSourceBase* SourceBeforeMerge = Child.GetEmitterData()->GraphSource;
	Child.Emitter->MergeChangesFromParent();
	if (!TestTrue(TEXT("The merge replaces the child's graph"), Child.GetEmitterData()->GraphSource != SourceBeforeMerge))
	{
		return false;
	}

	const UNiagaraNodeFunctionCall* NodeAfterMerge = Private::FindScriptCall(*System, Module);
	TestTrue(TEXT("The handle names the module the merge made in place of the old one"), NodeAfterMerge != nullptr && NodeAfterMerge != NodeBeforeMerge && NodeAfterMerge->GetGraph() == CastChecked<UNiagaraScriptSource>(Child.GetEmitterData()->GraphSource)->NodeGraph);
	TestTrue(TEXT("The handle still names a module"), GetScriptCallKind(*System, Module) == ENiagaraScriptCallKind::Module);
	TestTrue(TEXT("The module is listed under the same handle"), GetModules(*System, Module.GetStack()).Contains(Module));
	const FNiagaraFloat Value(3.0f);
	TestTrue(TEXT("An input handle read before the merge still sets the input"), SetLocalInputValue(*System, InputsBeforeMerge[0], FConstStructView::Make(Value), false));
	TestTrue(TEXT("The merged module lists the input under the same handle"), GetInputs(*System, Module).Contains(InputsBeforeMerge[0]));
	TestTrue(TEXT("The handle removes the merged module"), RemoveModule(*System, Module, false));
	TestNull(TEXT("The removed module is gone"), Private::FindScriptCall(*System, Module));
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FNiagaraMovedModuleHandleTest, "Niagara.Editor.AssetOperations.Stacks.KeepsHandleOnReorderButNotAcrossStacks", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FNiagaraMovedModuleHandleTest::RunTest(const FString& Parameters)
{
	using namespace UE::Niagara::AssetOperations;

	FGuid EmitterHandleId;
	const TStrongObjectPtr<UNiagaraSystem> System(FNiagaraEditorTestUtilities::CreateTestSystemWithEmitter(EmitterHandleId));
	UNiagaraScript* UpdateScript = System.IsValid() ? FNiagaraEditorUtilities::GetScriptFromSystem(*System, EmitterHandleId, ENiagaraScriptUsage::ParticleUpdateScript, FGuid()) : nullptr;
	if (!TestNotNull(TEXT("The test system's emitter has a particle update script"), UpdateScript))
	{
		return false;
	}

	const FNiagaraStackHandle ParticleUpdate = FNiagaraStackHandle::ParticleUpdate(System->GetEmitterHandles()[0]);
	const FNiagaraStackHandle ParticleSpawn = FNiagaraStackHandle::ParticleSpawn(System->GetEmitterHandles()[0]);
	FSetParametersEntry Mass;
	Mass.Target = FNiagaraVariableBase(FNiagaraTypeDefinition::GetFloatDef(), "Particles.Mass");
	FAddSetParametersModuleOptions Options;
	Options.bRequestCompile = false;
	FSetParametersEntry Color;
	Color.Target = FNiagaraVariableBase(FNiagaraTypeDefinition::GetColorDef(), "Particles.Color");
	const FNiagaraModuleHandle Other = AddSetParametersModule(*System, ParticleUpdate, { Color }, 0, Options, false);
	const FNiagaraModuleHandle Module = AddSetParametersModule(*System, ParticleUpdate, { Mass }, INDEX_NONE, Options, false);
	UNiagaraNodeFunctionCall* Node = Private::FindScriptCall(*System, Module);
	if (!TestNotNull(TEXT("The module is placed"), Node))
	{
		return false;
	}

	UNiagaraNodeFunctionCall* Reordered = nullptr;
	FNiagaraStackGraphUtilities::MoveModule(*UpdateScript, *Node, *System, EmitterHandleId, ENiagaraScriptUsage::ParticleUpdateScript, FGuid(), 0, false, Reordered);
	if (!TestNotNull(TEXT("The module moves ahead of the other one"), Reordered))
	{
		return false;
	}

	const TArray<FNiagaraModuleHandle> UpdateModules = GetModules(*System, ParticleUpdate);
	TestTrue(TEXT("The other module keeps its handle too"), Other.IsValid() && UpdateModules.Contains(Other));
	TestTrue(TEXT("A module moved within its stack keeps its handle"), Private::FindScriptCall(*System, Module) == Reordered && !UpdateModules.IsEmpty() && UpdateModules[0] == Module);

	UNiagaraNodeFunctionCall* Moved = nullptr;
	FNiagaraStackGraphUtilities::MoveModule(*UpdateScript, *Reordered, *System, EmitterHandleId, ENiagaraScriptUsage::ParticleSpawnScript, FGuid(), INDEX_NONE, false, Moved);
	if (!TestNotNull(TEXT("The module moves to particle spawn"), Moved))
	{
		return false;
	}

	TestNull(TEXT("The stack the handle names no longer has the module"), Private::FindScriptCall(*System, Module));
	TestFalse(TEXT("The handle no longer removes the module"), RemoveModule(*System, Module, false));
	const FNiagaraModuleHandle MovedModule = Private::MakeModuleHandle(*System, *Moved);
	TestTrue(TEXT("The moved module has a handle of its new stack"), MovedModule.IsValid() && MovedModule.GetStack() == ParticleSpawn && !(MovedModule == Module));
	TestTrue(TEXT("Its new stack lists it under that handle"), GetModules(*System, ParticleSpawn).Contains(MovedModule));
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FNiagaraSharedNodeIdHandleTest, "Niagara.Editor.AssetOperations.Stacks.TellsEmittersWithSharedNodeIdsApart", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FNiagaraSharedNodeIdHandleTest::RunTest(const FString& Parameters)
{
	using namespace UE::Niagara::AssetOperations;

	FGuid EmitterHandleId;
	const TStrongObjectPtr<UNiagaraSystem> System(FNiagaraEditorTestUtilities::CreateTestSystemWithEmitter(EmitterHandleId));
	if (!System.IsValid() || System->GetEmitterHandles().IsEmpty())
	{
		AddError(TEXT("The test system has an emitter"));
		return false;
	}

	const FNiagaraEmitterHandle First = System->GetEmitterHandles()[0];
	const FNiagaraEmitterHandle Twin = System->DuplicateEmitterHandle(First, FName("Twin"));
	FSetParametersEntry Mass;
	Mass.Target = FNiagaraVariableBase(FNiagaraTypeDefinition::GetFloatDef(), "Particles.Mass");
	FAddSetParametersModuleOptions Options;
	Options.bRequestCompile = false;
	Options.NodeId = FGuid::NewGuid();
	const FNiagaraModuleHandle FirstModule = AddSetParametersModule(*System, FNiagaraStackHandle::ParticleUpdate(First), { Mass }, INDEX_NONE, Options, false);
	const FNiagaraModuleHandle TwinModule = AddSetParametersModule(*System, FNiagaraStackHandle::ParticleUpdate(Twin), { Mass }, INDEX_NONE, Options, false);
	const UNiagaraNodeFunctionCall* FirstNode = Private::FindScriptCall(*System, FirstModule);
	const UNiagaraNodeFunctionCall* TwinNode = Private::FindScriptCall(*System, TwinModule);
	if (!TestTrue(TEXT("Both emitters take a module with the same node id"), FirstNode != nullptr && TwinNode != nullptr && FirstNode->NodeGuid == Options.NodeId && TwinNode->NodeGuid == Options.NodeId))
	{
		return false;
	}

	TestTrue(TEXT("Each handle names its own emitter's module"), FirstNode != TwinNode && !(FirstModule == TwinModule));
	TestTrue(TEXT("Removing one emitter's module succeeds"), RemoveModule(*System, FirstModule, false));
	TestNull(TEXT("The removed module is gone"), Private::FindScriptCall(*System, FirstModule));
	TestTrue(TEXT("The other emitter's module is untouched"), Private::FindScriptCall(*System, TwinModule) == TwinNode);

	FGuid OtherEmitterHandleId;
	const TStrongObjectPtr<UNiagaraSystem> OtherSystem(FNiagaraEditorTestUtilities::CreateTestSystemWithEmitter(OtherEmitterHandleId));
	TestNull(TEXT("A system without the handle's emitter does not have the module"), Private::FindScriptCall(*OtherSystem, TwinModule));
	TestFalse(TEXT("And removes nothing for it"), RemoveModule(*OtherSystem, TwinModule, false));
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FNiagaraMalformedStackHandleTest, "Niagara.Editor.AssetOperations.Stacks.RejectsHandleWhoseFieldsDoNotFitItsUsage", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FNiagaraMalformedStackHandleTest::RunTest(const FString& Parameters)
{
	using namespace UE::Niagara::AssetOperations;

	// The factories cannot make these; a script assembles them from the handle's fields.
	const auto MakeFromFields = [](const FGuid& EmitterId, ENiagaraScriptUsage Usage, const FGuid& UsageId)
	{
		const UScriptStruct* Struct = FNiagaraStackHandle::StaticStruct();
		FNiagaraStackHandle Handle;
		*Struct->FindPropertyByName(FName("EmitterId"))->ContainerPtrToValuePtr<FGuid>(&Handle) = EmitterId;
		*Struct->FindPropertyByName(FName("Usage"))->ContainerPtrToValuePtr<ENiagaraScriptUsage>(&Handle) = Usage;
		*Struct->FindPropertyByName(FName("UsageId"))->ContainerPtrToValuePtr<FGuid>(&Handle) = UsageId;
		return Handle;
	};

	const FGuid EmitterId = FGuid::NewGuid();
	const FGuid UsageId = FGuid::NewGuid();
	TestTrue(TEXT("Fields that fit a system stack make the factory's handle"), MakeFromFields(FGuid(), ENiagaraScriptUsage::SystemUpdateScript, FGuid()) == FNiagaraStackHandle::SystemUpdate() && FNiagaraStackHandle::SystemUpdate().IsValid());
	TestTrue(TEXT("Fields that fit a particle stack are valid"), MakeFromFields(EmitterId, ENiagaraScriptUsage::ParticleUpdateScript, FGuid()).IsValid());
	TestTrue(TEXT("Fields that fit a simulation stage are valid"), MakeFromFields(EmitterId, ENiagaraScriptUsage::ParticleSimulationStageScript, UsageId).IsValid());
	TestFalse(TEXT("A system stack with a usage id is invalid"), MakeFromFields(FGuid(), ENiagaraScriptUsage::SystemUpdateScript, UsageId).IsValid());
	TestFalse(TEXT("A system stack with an emitter is invalid"), MakeFromFields(EmitterId, ENiagaraScriptUsage::SystemSpawnScript, FGuid()).IsValid());
	TestFalse(TEXT("A particle stack with a usage id is invalid"), MakeFromFields(EmitterId, ENiagaraScriptUsage::ParticleUpdateScript, UsageId).IsValid());
	TestFalse(TEXT("A particle stack without an emitter is invalid"), MakeFromFields(FGuid(), ENiagaraScriptUsage::ParticleSpawnScript, FGuid()).IsValid());
	TestFalse(TEXT("An event handler without an id is invalid"), MakeFromFields(EmitterId, ENiagaraScriptUsage::ParticleEventScript, FGuid()).IsValid());
	TestFalse(TEXT("A usage no stack has is invalid"), MakeFromFields(EmitterId, ENiagaraScriptUsage::Function, FGuid()).IsValid());

	FGuid EmitterHandleId;
	const TStrongObjectPtr<UNiagaraSystem> System(FNiagaraEditorTestUtilities::CreateTestSystemWithEmitter(EmitterHandleId));
	TestTrue(TEXT("The system lists the modules of its update stack"), GetModules(*System, FNiagaraStackHandle::SystemUpdate()).Num() > 0);
	TestEqual(TEXT("And none for the same stack with a usage id"), GetModules(*System, MakeFromFields(FGuid(), ENiagaraScriptUsage::SystemUpdateScript, UsageId)).Num(), 0);
	return !HasAnyErrors();
}

namespace NiagaraStackAssetOperationsTestsPrivate
{
	using namespace UE::Niagara::AssetOperations;

	/** The handle the call lists for Input. */
	FNiagaraScriptCallInputHandle FindInputOf(UNiagaraSystem& System, UNiagaraNodeFunctionCall& FunctionCall, const FNiagaraVariableBase& Input)
	{
		const TArray<FNiagaraScriptCallInputHandle> Inputs = GetInputs(System, Private::MakeScriptCallHandle(System, FunctionCall));
		const FNiagaraScriptCallInputHandle* Found = Inputs.FindByPredicate([&Input](const FNiagaraScriptCallInputHandle& Candidate)
		{
			return Candidate.GetVariable() == Input;
		});
		// An invalid handle is refused by every operation, so a refusal test would pass without testing its refusal.
		ensureAlwaysMsgf(Found != nullptr, TEXT("'%s' does not list the input '%s'"), *FunctionCall.GetFunctionName(), *Input.GetName().ToString());
		return Found != nullptr ? *Found : FNiagaraScriptCallInputHandle();
	}

	/** The dynamic input the input's value names; invalid when it holds no Dynamic value. */
	FNiagaraDynamicInputHandle ReadDynamicInput(const UNiagaraSystem& System, const FNiagaraScriptCallInputHandle& Input)
	{
		const TOptional<FNiagaraScriptCallInputValue> Value = GetInputValue(System, Input);
		return Value.IsSet() ? Value->DynamicInput : FNiagaraDynamicInputHandle();
	}

	struct FFixture
	{
		FFixture(FAutomationTestBase& InTest, const FNiagaraTypeDefinition& InType)
			: Test(InTest)
			, Type(InType)
			, Source(FNiagaraEditorTestUtilities::CreateEmptyTestEmitter())
			, System(FNiagaraEditorTestUtilities::CreateTestSystemForEmitter(Source.Get()))
		{
			// These tests require a disposable editor session because they clear its undo history.
			GEditor->Trans->Reset(NSLOCTEXT("NiagaraStackAssetOperationsTests", "Setup", "Stack asset operations test setup"));
		}

		~FFixture()
		{
			System->KillAllActiveCompilations();
			if (Model.IsValid())
			{
				Model->Cleanup();
			}

			GEditor->Trans->Reset(NSLOCTEXT("NiagaraStackAssetOperationsTests", "Teardown", "Stack asset operations test teardown"));
			FNiagaraScriptMergeManager::Get()->ClearMergeAdapterCache();
		}

		bool Initialize(UNiagaraScript* Script = nullptr)
		{
			Script = Script != nullptr ? Script : System->GetSystemSpawnScript();
			UNiagaraGraph* Graph = CastChecked<UNiagaraScriptSource>(Script->GetLatestSource())->NodeGraph;
			UNiagaraNodeOutput* Output = Graph->FindOutputNode(Script->GetUsage());
			if (!Test.TestNotNull(TEXT("Stack output exists"), Output))
			{
				return false;
			}

			const FName TargetName = UNiagaraScript::IsParticleScript(Script->GetUsage()) ? FName("Particles.InputResult") : FName("System.InputResult");
			const FNiagaraVariable Target(Type, TargetName);
			// A pin default on a type that cannot hold one, such as a matrix or an object, is reported as a warning.
			const TSharedPtr<INiagaraEditorTypeUtilities, ESPMode::ThreadSafe> TypeUtilities = FNiagaraEditorModule::Get().GetTypeUtilities(Type);
			const FString Default = TypeUtilities.IsValid() && TypeUtilities->CanHandlePinDefaults() ? FString(TEXT("0.0")) : FString();
			Function = FNiagaraStackGraphUtilities::AddParameterModuleToStack({ Target }, *Output, INDEX_NONE, { Default });
			if (!Test.TestNotNull(TEXT("Input assignment authoring succeeds"), Function))
			{
				return false;
			}

			const FNiagaraParameterHandle Input = FNiagaraParameterHandle::CreateModuleParameterHandle(Target.GetName());
			const FNiagaraParameterHandle Aliased = FNiagaraParameterHandle::CreateAliasedModuleParameterHandle(Input, Function);
			UEdGraphPin& Pin = FNiagaraStackGraphUtilities::GetOrCreateStackFunctionInputOverridePin(*Function, Aliased, Type, FGuid(), FGuid());
			// A User parameter the system declares, so a compile has a source for the linked read.
			const FNiagaraVariable Read(Type, FName("User.InputSource"));
			System->GetExposedParameters().AddParameter(Read, true, true);
			FNiagaraStackGraphUtilities::SetLinkedParameterValueForFunctionInput(Pin, Read, { Read });
			Override = FEdGraphPinReference(&Pin);
			return true;
		}

		void InitializeModel()
		{
			FNiagaraSystemViewModelOptions Options;
			Options.bCanAutoCompile = false;
			Options.bCanSimulate = false;
			Options.bCompileForEdit = false;
			Options.MessageLogGuid = FGuid::NewGuid();
			Model = MakeShared<FNiagaraSystemViewModel>();
			Model->Initialize(*System, Options);
		}

		UNiagaraStackFunctionInput* FindStackInput()
		{
			Model->Tick(0.0f);
			TArray<UNiagaraStackModuleItem*> Modules;
			Model->GetSystemStackViewModel()->GetRootEntry()->GetUnfilteredChildrenOfType(Modules, true);
			for (const TSharedRef<FNiagaraEmitterHandleViewModel>& Handle : Model->GetEmitterHandleViewModels())
			{
				Handle->GetEmitterStackViewModel()->GetRootEntry()->GetUnfilteredChildrenOfType(Modules, true);
			}

			for (UNiagaraStackModuleItem* Module : Modules)
			{
				if (Module->GetModuleNode().NodeGuid == Function->NodeGuid)
				{
					TArray<UNiagaraStackFunctionInput*> Inputs;
					Module->GetUnfilteredChildrenOfType(Inputs, true);
					for (UNiagaraStackFunctionInput* Input : Inputs)
					{
						if (Input->GetInputParameterHandle().GetParameterHandleString() == GetInput().GetName())
						{
							return Input;
						}
					}
				}
			}

			return nullptr;
		}

		FNiagaraVariableBase GetInput() const
		{
			return FNiagaraVariableBase(Type, FNiagaraParameterHandle::CreateModuleParameterHandle(Function->GetAssignmentTargets()[0].GetName()).GetParameterHandleString());
		}

		FAutomationTestBase& Test;
		FNiagaraTypeDefinition Type;
		TStrongObjectPtr<UNiagaraEmitter> Source;
		TStrongObjectPtr<UNiagaraSystem> System;
		UNiagaraNodeAssignment* Function = nullptr;
		FEdGraphPinReference Override;
		TSharedPtr<FNiagaraSystemViewModel> Model;
	};

	bool TestLocalStorage(FAutomationTestBase& Test, const FNiagaraTypeDefinition& Type, FConstStructView Value, bool bUseDefaultBinding = false)
	{
		FFixture Fixture(Test, Type);
		if (!Fixture.Initialize())
		{
			return false;
		}

		if (bUseDefaultBinding)
		{
			UNiagaraScriptVariable* Variable = Fixture.Function->GetFunctionScriptSource()->NodeGraph->AddParameter(Fixture.GetInput());
			Variable->DefaultMode = ENiagaraDefaultMode::Binding;
			Variable->DefaultBinding.SetName(FName("System.InputFallback"));
		}

		UNiagaraNodeOutput* Output = Fixture.Function->GetNiagaraGraph()->FindOutputNode(ENiagaraScriptUsage::SystemSpawnScript);
		Output->NodePosX = 13579;
		Test.TestTrue(TEXT("Native input write succeeds"), SetLocalInputValue(*Fixture.System, FindInputOf(*Fixture.System, *Fixture.Function, Fixture.GetInput()), Value));
		Test.TestNotEqual(TEXT("Replacing a linked input updates graph layout"), Output->NodePosX, 13579);
		Test.TestTrue(TEXT("Native input write is undoable"), GEditor->UndoTransaction());
		Test.TestEqual(TEXT("Undo restores the input's graph layout"), Output->NodePosX, 13579);
		UEdGraphPin* Restored = Fixture.Override.Get();
		Test.TestTrue(TEXT("Undo restores the linked input"), Restored != nullptr && Restored->LinkedTo.Num() == 1);
		Test.TestTrue(TEXT("Native input write is redoable"), GEditor->RedoTransaction());
		Test.TestNotEqual(TEXT("Redo restores the updated graph layout"), Output->NodePosX, 13579);
		Fixture.InitializeModel();
		UNiagaraStackFunctionInput* Input = Fixture.FindStackInput();
		if (!Test.TestNotNull(TEXT("Native edit is visible through the stack"), Input))
		{
			return false;
		}

		Test.TestTrue(TEXT("Native edit produces a local input"), Input->GetValueMode() == UNiagaraStackFunctionInput::EValueMode::Local);
		Test.TestTrue(TEXT("Native edit preserves the supplied value"), FNiagaraEditorUtilities::DataMatches(FConstStructView(Input->GetLocalValueStruct()), Value));
		return !Test.HasAnyErrors();
	}

	/** Edits Scale Color's curve in a child emitter through its stack, resets it to the parent, and checks what the stack shows. */
	void TestStackCurveResetToBase(FAutomationTestBase& Test, bool bParentOverridesCurve)
	{
		FNiagaraEditorTestUtilities::FScopedTestTransactionBuffer Transactions;
		UNiagaraScript* ScaleColor = LoadObject<UNiagaraScript>(nullptr, TEXT("/Niagara/Modules/Update/Color/ScaleColor.ScaleColor"));
		if (!Test.TestNotNull(TEXT("The Scale Color module loads"), ScaleColor))
		{
			return;
		}
		TStrongObjectPtr<UNiagaraEmitter> Parent(FNiagaraEditorTestUtilities::CreateEmptyTestEmitter());
		Parent->bIsInheritable = true;
		UNiagaraGraph* ParentGraph = CastChecked<UNiagaraScriptSource>(Parent->GetLatestEmitterData()->GraphSource)->NodeGraph;
		UNiagaraNodeFunctionCall* ParentModule = FNiagaraStackGraphUtilities::AddScriptModuleToStack(ScaleColor, *ParentGraph->FindOutputNode(ENiagaraScriptUsage::ParticleUpdateScript));
		if (!Test.TestNotNull(TEXT("The parent has the module"), ParentModule))
		{
			return;
		}
		const FNiagaraParameterHandle CurveHandle = FNiagaraParameterHandle::CreateModuleParameterHandle(FName("Linear Color Curve"));
		// The curve input only shows in the module's curve mode, the last of its scale modes.
		UEdGraphPin* const* ScaleMode = ParentModule->Pins.FindByPredicate([](const UEdGraphPin* Pin) { return Pin->Direction == EGPD_Input && Pin->PinName == FName("Scale Mode"); });
		if (!Test.TestNotNull(TEXT("The module has a scale mode"), ScaleMode))
		{
			return;
		}
		(*ScaleMode)->DefaultValue = TEXT("2");
		ParentGraph->NotifyGraphChanged();
		const UNiagaraDataInterface* ParentValue = nullptr;
		if (bParentOverridesCurve)
		{
			UEdGraphPin& Pin = FNiagaraStackGraphUtilities::GetOrCreateStackFunctionInputOverridePin(*ParentModule, FNiagaraParameterHandle::CreateAliasedModuleParameterHandle(CurveHandle, ParentModule),
				FNiagaraTypeDefinition(UNiagaraDataInterfaceColorCurve::StaticClass()), FGuid(), FGuid());
			UNiagaraDataInterface* DataInterface = nullptr;
			FNiagaraStackGraphUtilities::SetDataInterfaceValueForFunctionInput(Pin, UNiagaraDataInterfaceColorCurve::StaticClass(), CurveHandle.GetParameterHandleString().ToString(), DataInterface);
			UNiagaraDataInterfaceColorCurve* ParentCurve = CastChecked<UNiagaraDataInterfaceColorCurve>(DataInterface);
			ParentCurve->RedCurve.Reset();
			ParentCurve->RedCurve.AddKey(0.0f, 0.25f);
			ParentCurve->RedCurve.AddKey(1.0f, 0.75f);
			ParentCurve->UpdateLUT();
			ParentValue = ParentCurve;
		}
		else
		{
			TArray<UNiagaraNodeInput*> ModuleInputs;
			CastChecked<UNiagaraScriptSource>(ScaleColor->GetLatestSource())->NodeGraph->GetNodesOfClass(ModuleInputs);
			// The module's one color curve is the default its curve input reads.
			UNiagaraNodeInput* const* DefaultInput = ModuleInputs.FindByPredicate([](const UNiagaraNodeInput* Node) { return Cast<UNiagaraDataInterfaceColorCurve>(Node->GetDataInterface()) != nullptr; });
			ParentValue = DefaultInput != nullptr ? (*DefaultInput)->GetDataInterface() : nullptr;
		}
		if (!Test.TestNotNull(TEXT("The parent's curve is known"), ParentValue))
		{
			return;
		}

		TStrongObjectPtr<UNiagaraSystem> System(FNiagaraEditorTestUtilities::CreateTestSystemForEmitter(Parent.Get()));
		FNiagaraSystemViewModelOptions Options;
		Options.bCanAutoCompile = false;
		Options.bCanSimulate = false;
		Options.bCompileForEdit = false;
		Options.MessageLogGuid = FGuid::NewGuid();
		TSharedRef<FNiagaraSystemViewModel> Model = MakeShared<FNiagaraSystemViewModel>();
		Model->Initialize(*System, Options);
		ON_SCOPE_EXIT
		{
			Model->Cleanup();
			System->KillAllActiveCompilations();
			FNiagaraScriptMergeManager::Get()->ClearMergeAdapterCache();
		};
		const FGuid ModuleId = ParentModule->NodeGuid;
		const auto FindStackCurve = [&Model, ModuleId, &CurveHandle]() -> UNiagaraStackFunctionInput*
		{
			Model->Tick(0.0f);
			TArray<UNiagaraStackModuleItem*> Modules;
			for (const TSharedRef<FNiagaraEmitterHandleViewModel>& Handle : Model->GetEmitterHandleViewModels())
			{
				Handle->GetEmitterStackViewModel()->GetRootEntry()->GetUnfilteredChildrenOfType(Modules, true);
			}
			for (UNiagaraStackModuleItem* Module : Modules)
			{
				if (Module->GetModuleNode().NodeGuid == ModuleId)
				{
					TArray<UNiagaraStackFunctionInput*> Inputs;
					Module->GetUnfilteredChildrenOfType(Inputs, true);
					for (UNiagaraStackFunctionInput* Input : Inputs)
					{
						if (Input->GetInputParameterHandle() == CurveHandle)
						{
							return Input;
						}
					}
				}
			}
			return nullptr;
		};

		UNiagaraStackFunctionInput* Input = FindStackCurve();
		if (!Test.TestNotNull(TEXT("The child's stack shows the curve"), Input) || !Test.TestNotNull(TEXT("The child's curve has a value"), Input->GetDataValueObject()))
		{
			return;
		}
		Test.TestTrue(TEXT("The child shows the parent's curve"), Input->GetDataValueObject()->Equals(ParentValue));

		UNiagaraDataInterfaceColorCurve* Shown = CastChecked<UNiagaraDataInterfaceColorCurve>(Input->GetDataValueObject());
		Shown->Modify();
		Shown->RedCurve.Reset();
		Shown->RedCurve.AddKey(0.0f, 9.0f);
		Shown->UpdateLUT();
		Shown->OnChanged().Broadcast();
		Model->NotifyDataObjectChanged({ Shown }, ENiagaraDataObjectChange::Changed);

		Input = FindStackCurve();
		if (!Test.TestNotNull(TEXT("The edited curve is in the stack"), Input) || !Test.TestTrue(TEXT("The edited curve can reset to the parent"), Input->CanResetToBase()))
		{
			return;
		}
		Input->ResetToBase();
		Input = FindStackCurve();
		if (Test.TestNotNull(TEXT("The reset curve is in the stack"), Input) && Test.TestNotNull(TEXT("The reset curve has a value"), Input->GetDataValueObject()))
		{
			Test.TestTrue(TEXT("The stack shows the parent's curve"), Input->GetDataValueObject()->Equals(ParentValue));
			Test.TestFalse(TEXT("A curve reset to the parent cannot reset again"), Input->CanResetToBase());
		}
	}

	UNiagaraScript* LoadUniformRangedFloat()
	{
		return LoadObject<UNiagaraScript>(nullptr, TEXT("/Niagara/DynamicInputs/UniformRange/UniformRangedFloat.UniformRangedFloat"));
	}

	/** The override pin of Input on FunctionCall, emptied of whatever supplied it. */
	UEdGraphPin& ClearInputOverride(UNiagaraNodeFunctionCall& FunctionCall, const FNiagaraVariableBase& Input)
	{
		const FNiagaraParameterHandle Aliased = FNiagaraParameterHandle::CreateAliasedModuleParameterHandle(FNiagaraParameterHandle(Input.GetName()), &FunctionCall);
		UEdGraphPin& Pin = FNiagaraStackGraphUtilities::GetOrCreateStackFunctionInputOverridePin(FunctionCall, Aliased, Input.GetType(), FGuid(), FGuid());
		if (Pin.LinkedTo.Num() > 0)
		{
			FNiagaraStackGraphUtilities::RemoveNodesForStackFunctionInputOverridePin(Pin);
		}

		return Pin;
	}

	UNiagaraNodeFunctionCall* SetDynamicInput(UNiagaraNodeFunctionCall& FunctionCall, const FNiagaraVariableBase& Input, UNiagaraScript* Script)
	{
		UNiagaraNodeFunctionCall* DynamicInput = nullptr;
		FNiagaraStackGraphUtilities::SetDynamicInputForFunctionInput(ClearInputOverride(FunctionCall, Input), Script, DynamicInput);
		return DynamicInput;
	}
}

// The tests below sit inside the namespace rather than behind a file-scope using-directive: that directive would also carry
// the namespace's own using of UE::Niagara::AssetOperations into every later file of the unity blob.
namespace NiagaraStackAssetOperationsTestsPrivate
{

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FNiagaraInputRapidIterationTest, "Niagara.Editor.AssetOperations.Stacks.Inputs.StoresRapidIterationValue", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FNiagaraInputRapidIterationTest::RunTest(const FString& Parameters)
{
	const FNiagaraFloat Value(13.0f);
	return TestLocalStorage(*this, FNiagaraTypeDefinition::GetFloatDef(), FConstStructView::Make(Value));
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FNiagaraInputValueOnlyLayoutTest, "Niagara.Editor.AssetOperations.Stacks.Inputs.PreservesLayoutOnValueEdit", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FNiagaraInputValueOnlyLayoutTest::RunTest(const FString& Parameters)
{
	FFixture Fixture(*this, FNiagaraTypeDefinition::GetFloatDef());
	if (!Fixture.Initialize())
	{
		return false;
	}

	const FNiagaraFloat InitialValue(13.0f);
	TestTrue(TEXT("Initial local value is set"), SetLocalInputValue(*Fixture.System, FindInputOf(*Fixture.System, *Fixture.Function, Fixture.GetInput()), FConstStructView::Make(InitialValue)));
	UNiagaraNodeOutput* Output = Fixture.Function->GetNiagaraGraph()->FindOutputNode(ENiagaraScriptUsage::SystemSpawnScript);
	Output->NodePosX = 13579;
	const FNiagaraFloat EditedValue(27.0f);
	TestTrue(TEXT("Local value update succeeds"), SetLocalInputValue(*Fixture.System, FindInputOf(*Fixture.System, *Fixture.Function, Fixture.GetInput()), FConstStructView::Make(EditedValue)));
	TestEqual(TEXT("Value-only update preserves graph layout"), Output->NodePosX, 13579);
	TestTrue(TEXT("Value-only update is undoable"), GEditor->UndoTransaction());
	TestEqual(TEXT("Undo preserves the custom graph layout"), Output->NodePosX, 13579);
	Fixture.InitializeModel();
	UNiagaraStackFunctionInput* Input = Fixture.FindStackInput();
	if (!TestNotNull(TEXT("Local input is visible through the stack"), Input))
	{
		return false;
	}

	if (TestTrue(TEXT("Undo leaves the input local"), Input->GetValueMode() == UNiagaraStackFunctionInput::EValueMode::Local))
	{
		TestEqual(TEXT("Undo restores the previous local value"), Input->GetLocalValueStruct().Get<FNiagaraFloat>().Value, InitialValue.Value);
	}

	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FNiagaraInputMatrixTest, "Niagara.Editor.AssetOperations.Stacks.Inputs.StoresMatrixValue", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FNiagaraInputMatrixTest::RunTest(const FString& Parameters)
{
	FMatrix44f Value = FMatrix44f::Identity;
	Value.M[2][3] = 17.0f;
	FNiagaraVariable LocalValue(FNiagaraTypeDefinition::GetMatrix4Def(), NAME_None);
	LocalValue.SetValue(Value);
	return TestLocalStorage(*this, LocalValue.GetType(), FConstStructView(LocalValue.GetType().GetScriptStruct(), LocalValue.GetData()));
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FNiagaraInputPinDefaultTest, "Niagara.Editor.AssetOperations.Stacks.Inputs.StoresPinDefaultOverBoundDefault", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FNiagaraInputPinDefaultTest::RunTest(const FString& Parameters)
{
	const FNiagaraInt32 Value(7);
	return TestLocalStorage(*this, FNiagaraTypeDefinition::GetIntDef(), FConstStructView::Make(Value), true);
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FNiagaraInputEmitterOwnerTest, "Niagara.Editor.AssetOperations.Stacks.Inputs.ResolvesEmitterOwner", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FNiagaraInputEmitterOwnerTest::RunTest(const FString& Parameters)
{
	FFixture Fixture(*this, FNiagaraTypeDefinition::GetFloatDef());
	UNiagaraScript* Script = Fixture.System->GetEmitterHandles()[0].GetEmitterData()->UpdateScriptProps.Script;
	if (!Fixture.Initialize(Script))
	{
		return false;
	}

	const FNiagaraFloat Value(19.0f);
	TestTrue(TEXT("Input write resolves its emitter instance and system"), SetLocalInputValue(*Fixture.System, FindInputOf(*Fixture.System, *Fixture.Function, Fixture.GetInput()), FConstStructView::Make(Value)));
	Fixture.InitializeModel();
	UNiagaraStackFunctionInput* Input = Fixture.FindStackInput();
	if (TestNotNull(TEXT("Emitter stack exposes the edited input"), Input))
	{
		TestTrue(TEXT("Emitter input is local"), Input->GetValueMode() == UNiagaraStackFunctionInput::EValueMode::Local);
		TestTrue(TEXT("Emitter input retains the native value"), FNiagaraEditorUtilities::DataMatches(FConstStructView(Input->GetLocalValueStruct()), FConstStructView::Make(Value)));
	}

	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FNiagaraInputStandaloneEmitterTest, "Niagara.Editor.AssetOperations.Stacks.Inputs.WritesToEditedEmitterVersion", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FNiagaraInputStandaloneEmitterTest::RunTest(const FString& Parameters)
{
	FFixture Fixture(*this, FNiagaraTypeDefinition::GetFloatDef());
	Fixture.Source->EnableVersioning();
	const FGuid OriginalVersion = Fixture.Source->GetExposedVersion().VersionGuid;
	const FGuid EditedVersion = Fixture.Source->AddNewVersion(2, 0);
	UNiagaraScript* Script = Fixture.Source->GetEmitterData(EditedVersion)->UpdateScriptProps.Script;
	if (!Fixture.Initialize(Script))
	{
		return false;
	}

	const FNiagaraFloat Value(23.0f);
	TestNull(TEXT("Standalone emitter node has no system owner"), Fixture.Function->GetTypedOuter<UNiagaraSystem>());
	int32 Broadcasts = 0;
	const FDelegateHandle Handle = OnInputValueChanged().AddLambda([&Broadcasts](UNiagaraSystem& ChangedSystem, const FNiagaraScriptCallInputHandle& Changed) { ++Broadcasts; });
	ON_SCOPE_EXIT
	{
		OnInputValueChanged().Remove(Handle);
	};
	TestTrue(TEXT("Input write resolves the standalone emitter version"), Private::SetLocalInputValue(*Fixture.Function, Fixture.GetInput(), FConstStructView::Make(Value), true, nullptr));
	TestEqual(TEXT("A write no handle reaches broadcasts nothing"), Broadcasts, 0);
	const FNiagaraParameterHandle Aliased = FNiagaraParameterHandle::CreateAliasedModuleParameterHandle(FNiagaraParameterHandle(Fixture.GetInput().GetName()), Fixture.Function);
	const FNiagaraVariable RapidParameter = FNiagaraStackGraphUtilities::CreateRapidIterationParameter(Fixture.Source->GetUniqueEmitterName(), Script->GetUsage(), Aliased.GetParameterHandleString(), Fixture.Type);
	TestEqual(TEXT("Edited emitter version stores the value"), Script->RapidIterationParameters.GetParameterValue<FNiagaraFloat>(RapidParameter).Value, Value.Value);
	TestEqual(TEXT("Exposed emitter version is unchanged"), Fixture.Source->GetExposedVersion().VersionGuid, OriginalVersion);
	TestEqual(TEXT("Other emitter version receives no input override"), Fixture.Source->GetEmitterData(OriginalVersion)->UpdateScriptProps.Script->RapidIterationParameters.IndexOf(RapidParameter), INDEX_NONE);
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FNiagaraInputReferencedEmitterTest, "Niagara.Editor.AssetOperations.Stacks.Inputs.Changed.BroadcastsForEmitterTheSystemOnlyRefersTo", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FNiagaraInputReferencedEmitterTest::RunTest(const FString& Parameters)
{
	FFixture Fixture(*this, FNiagaraTypeDefinition::GetFloatDef());
	// The system a merge views an emitter through refers to it without owning it.
	const TStrongObjectPtr<UNiagaraEmitter> Referenced(FNiagaraEditorTestUtilities::CreateEmptyTestEmitter());
	FNiagaraEmitterHandle ReferencedHandle(*Referenced, Referenced->GetExposedVersion().VersionGuid);
	Fixture.System->AddEmitterHandleDirect(ReferencedHandle);
	if (!Fixture.Initialize(Referenced->GetLatestEmitterData()->UpdateScriptProps.Script))
	{
		return false;
	}

	TestNull(TEXT("The emitter's node has no system above it"), Fixture.Function->GetTypedOuter<UNiagaraSystem>());
	TestTrue(TEXT("The system gives the call a handle"), Private::MakeScriptCallHandle(*Fixture.System, *Fixture.Function).IsValid());
	const FNiagaraVariableBase Input = Fixture.GetInput();
	int32 Broadcasts = 0;
	const FDelegateHandle Handle = OnInputValueChanged().AddLambda([this, &Fixture, &Broadcasts](UNiagaraSystem& ChangedSystem, const FNiagaraScriptCallInputHandle& Changed)
	{
		++Broadcasts;
		TestTrue(TEXT("The broadcast names the system the handle was looked up in"), &ChangedSystem == Fixture.System.Get());
	});
	ON_SCOPE_EXIT
	{
		OnInputValueChanged().Remove(Handle);
	};

	const FNiagaraFloat Value(29.0f);
	TestTrue(TEXT("Local value is set"), SetLocalInputValue(*Fixture.System, FindInputOf(*Fixture.System, *Fixture.Function, Input), FConstStructView::Make(Value)));
	TestEqual(TEXT("Setting a local value broadcasts once"), Broadcasts, 1);
	TestTrue(TEXT("Reset succeeds"), ResetInput(*Fixture.System, FindInputOf(*Fixture.System, *Fixture.Function, Input)));
	TestEqual(TEXT("Resetting broadcasts once"), Broadcasts, 2);
	return !HasAnyErrors();
}

	FGuid SubscribeInputDefinition(INiagaraParameterDefinitionsSubscriber& Subscriber, const FNiagaraVariableBase& Input)
	{
		UNiagaraParameterDefinitions* Definitions = NewObject<UNiagaraParameterDefinitions>(GetTransientPackage());
		const FNiagaraVariable Target(Input.GetType(), FNiagaraParameterHandle(Input.GetName()).GetName());
		Definitions->AddParameter(Target);
		Subscriber.SubscribeToParameterDefinitions(Definitions);
		return Definitions->GetScriptVariable(Target)->Metadata.GetVariableGuid();
	}

	FNiagaraVariable GetRapidParameter(UNiagaraNodeFunctionCall& Function, const FNiagaraVariableBase& Input, UNiagaraScript& Script)
	{
		const FVersionedNiagaraEmitter Emitter = Function.GetNiagaraGraph()->GetOwningEmitter();
		const FNiagaraParameterHandle Aliased = FNiagaraParameterHandle::CreateAliasedModuleParameterHandle(FNiagaraParameterHandle(Input.GetName()), &Function);
		return FNiagaraStackGraphUtilities::CreateRapidIterationParameter(Emitter.Emitter ? Emitter.Emitter->GetUniqueEmitterName() : FString(), Script.GetUsage(), Aliased.GetParameterHandleString(), Input.GetType());
	}

	/** System is the one that has the call, null for a call in an emitter outside a system, which no handle reaches. */
	bool TestNativeInputGuid(FAutomationTestBase& Test, UNiagaraSystem* System, UNiagaraNodeFunctionCall& Function, const FNiagaraVariableBase& Input, UNiagaraScript& Script, const TOptional<FGuid>& ExpectedGuid)
	{
		const FNiagaraFloat Value(13.0f);
		const bool bWritten = System != nullptr
			? SetLocalInputValue(*System, FindInputOf(*System, Function, Input), FConstStructView::Make(Value))
			: Private::SetLocalInputValue(Function, Input, FConstStructView::Make(Value), true, nullptr);
		if (!Test.TestTrue(TEXT("Native input write succeeds without a view model"), bWritten))
		{
			return false;
		}

		const FNiagaraVariable RapidParameter = GetRapidParameter(Function, Input, Script);
		const FGuid* StoredGuid = Script.RapidIterationParameters.ParameterGuidMapping.Find(RapidParameter);
		Test.TestEqual(TEXT("Rapid iteration stores the supplied value"), Script.RapidIterationParameters.GetParameterValue<FNiagaraFloat>(RapidParameter).Value, Value.Value);
		if (ExpectedGuid.IsSet())
		{
			if (Test.TestNotNull(TEXT("Native write records metadata identity"), StoredGuid))
			{
				Test.TestEqual(TEXT("Native write uses the input's metadata GUID"), *StoredGuid, ExpectedGuid.GetValue());
			}
		}
		else
		{
			Test.TestNull(TEXT("An assignment without metadata has no GUID mapping"), StoredGuid);
		}

		return !Test.HasAnyErrors();
	}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FNiagaraInputFunctionMetadataGuidTest, "Niagara.Editor.AssetOperations.Stacks.Inputs.Metadata.UsesFunctionMetadata", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FNiagaraInputFunctionMetadataGuidTest::RunTest(const FString& Parameters)
{
	FFixture Fixture(*this, FNiagaraTypeDefinition::GetFloatDef());
	if (!Fixture.Initialize())
	{
		return false;
	}

	const FNiagaraVariableBase Input = Fixture.GetInput();
	UNiagaraScriptVariable* Variable = Fixture.Function->GetFunctionScriptSource()->NodeGraph->AddParameter(Input);
	Variable->Metadata.CreateNewGuid();
	UNiagaraNodeOutput* Output = Fixture.Function->GetNiagaraGraph()->FindOutputNode(ENiagaraScriptUsage::SystemSpawnScript);
	UNiagaraNodeFunctionCall* Function = FNiagaraStackGraphUtilities::AddScriptModuleToStack(Fixture.Function->FunctionScript, *Output);
	return TestNativeInputGuid(*this, Fixture.System.Get(), *Function, Input, *Fixture.System->GetSystemSpawnScript(), Variable->Metadata.GetVariableGuid());
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FNiagaraInputAssignmentDefinitionGuidTest, "Niagara.Editor.AssetOperations.Stacks.Inputs.Metadata.UsesSystemDefinition", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FNiagaraInputAssignmentDefinitionGuidTest::RunTest(const FString& Parameters)
{
	FFixture Fixture(*this, FNiagaraTypeDefinition::GetFloatDef());
	UNiagaraScript* Script = Fixture.System->GetEmitterHandles()[0].GetEmitterData()->UpdateScriptProps.Script;
	if (!Fixture.Initialize(Script))
	{
		return false;
	}

	const FGuid ExpectedGuid = SubscribeInputDefinition(*Fixture.System, Fixture.GetInput());
	SubscribeInputDefinition(*Fixture.System->GetEmitterHandles()[0].GetInstance().Emitter, Fixture.GetInput());
	Fixture.Function->GetFunctionScriptSource()->NodeGraph->AddParameter(Fixture.GetInput())->Metadata.CreateNewGuid();
	TestNativeInputGuid(*this, Fixture.System.Get(), *Fixture.Function, Fixture.GetInput(), *Script, ExpectedGuid);
	Fixture.InitializeModel();
	if (TestNotNull(TEXT("The edited input is visible through the stack"), Fixture.FindStackInput()))
	{
		TestEqual(TEXT("Stack refresh preserves the native metadata identity"), Script->RapidIterationParameters.ParameterGuidMapping.FindRef(GetRapidParameter(*Fixture.Function, Fixture.GetInput(), *Script)), ExpectedGuid);
	}

	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FNiagaraInputStandaloneDefinitionGuidTest, "Niagara.Editor.AssetOperations.Stacks.Inputs.Metadata.UsesStandaloneEmitterDefinition", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FNiagaraInputStandaloneDefinitionGuidTest::RunTest(const FString& Parameters)
{
	FFixture Fixture(*this, FNiagaraTypeDefinition::GetFloatDef());
	UNiagaraScript* Script = Fixture.Source->GetLatestEmitterData()->UpdateScriptProps.Script;
	if (!Fixture.Initialize(Script))
	{
		return false;
	}

	const FGuid ExpectedGuid = SubscribeInputDefinition(*Fixture.Source, Fixture.GetInput());
	return TestNativeInputGuid(*this, nullptr, *Fixture.Function, Fixture.GetInput(), *Script, ExpectedGuid);
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FNiagaraInputPlaceholderDefinitionGuidTest, "Niagara.Editor.AssetOperations.Stacks.Inputs.Metadata.UsesPlaceholderEmitterDefinition", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FNiagaraInputPlaceholderDefinitionGuidTest::RunTest(const FString& Parameters)
{
	FFixture Fixture(*this, FNiagaraTypeDefinition::GetFloatDef());
	UNiagaraScript* Script = Fixture.System->GetEmitterHandles()[0].GetEmitterData()->UpdateScriptProps.Script;
	if (!Fixture.Initialize(Script))
	{
		return false;
	}

	CastChecked<UNiagaraSystemEditorData>(Fixture.System->GetEditorData())->SetOwningSystemIsPlaceholder(true, *Fixture.System);
	SubscribeInputDefinition(*Fixture.System, Fixture.GetInput());
	const FGuid ExpectedGuid = SubscribeInputDefinition(*Fixture.System->GetEmitterHandles()[0].GetInstance().Emitter, Fixture.GetInput());
	return TestNativeInputGuid(*this, Fixture.System.Get(), *Fixture.Function, Fixture.GetInput(), *Script, ExpectedGuid);
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FNiagaraInputConstantMetadataGuidTest, "Niagara.Editor.AssetOperations.Stacks.Inputs.Metadata.PrefersConstantMetadata", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FNiagaraInputConstantMetadataGuidTest::RunTest(const FString& Parameters)
{
	FFixture Fixture(*this, FNiagaraTypeDefinition::GetFloatDef());
	const FNiagaraVariableBase Target(Fixture.Type, FName("Particles.Lifetime"));
	const FNiagaraVariableMetaData* MetaData = FNiagaraConstants::GetConstantMetaData(Target);
	if (!TestNotNull(TEXT("Particle lifetime has constant metadata"), MetaData))
	{
		return false;
	}

	UNiagaraScript* Script = Fixture.System->GetEmitterHandles()[0].GetEmitterData()->UpdateScriptProps.Script;
	UNiagaraGraph* Graph = CastChecked<UNiagaraScriptSource>(Script->GetLatestSource())->NodeGraph;
	Fixture.Function = NiagaraAssetOperationsTests::AddAssignment(*Graph->FindOutputNode(Script->GetUsage()), Target.GetName());
	SubscribeInputDefinition(*Fixture.System, Fixture.GetInput());
	return TestNativeInputGuid(*this, Fixture.System.Get(), *Fixture.Function, Fixture.GetInput(), *Script, MetaData->GetVariableGuid());
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FNiagaraInputTypedDefinitionGuidTest, "Niagara.Editor.AssetOperations.Stacks.Inputs.Metadata.UsesDefinitionOfInputType", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FNiagaraInputTypedDefinitionGuidTest::RunTest(const FString& Parameters)
{
	FFixture Fixture(*this, FNiagaraTypeDefinition::GetFloatDef());
	if (!Fixture.Initialize())
	{
		return false;
	}

	SubscribeInputDefinition(*Fixture.System, FNiagaraVariableBase(FNiagaraTypeDefinition::GetIntDef(), Fixture.GetInput().GetName()));
	const FGuid ExpectedGuid = SubscribeInputDefinition(*Fixture.System, Fixture.GetInput());
	return TestNativeInputGuid(*this, Fixture.System.Get(), *Fixture.Function, Fixture.GetInput(), *Fixture.System->GetSystemSpawnScript(), ExpectedGuid);
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FNiagaraInputUnsubscribedMetadataGuidTest, "Niagara.Editor.AssetOperations.Stacks.Inputs.Metadata.OmitsUnsubscribedDefinition", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FNiagaraInputUnsubscribedMetadataGuidTest::RunTest(const FString& Parameters)
{
	FFixture Fixture(*this, FNiagaraTypeDefinition::GetFloatDef());
	if (!Fixture.Initialize())
	{
		return false;
	}

	Fixture.Function->GetFunctionScriptSource()->NodeGraph->AddParameter(Fixture.GetInput())->Metadata.CreateNewGuid();
	return TestNativeInputGuid(*this, Fixture.System.Get(), *Fixture.Function, Fixture.GetInput(), *Fixture.System->GetSystemSpawnScript(), TOptional<FGuid>());
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FNiagaraInputMissingOwnerTest, "Niagara.Editor.AssetOperations.Stacks.Inputs.RejectsMissingOwner", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FNiagaraInputMissingOwnerTest::RunTest(const FString& Parameters)
{
	FFixture Fixture(*this, FNiagaraTypeDefinition::GetFloatDef());
	if (!Fixture.Initialize())
	{
		return false;
	}

	// A copy of the stack's graph outside any system or emitter keeps the called script and the stack output, so the owner is all it lacks.
	TStrongObjectPtr<UNiagaraGraph> Graph(DuplicateObject<UNiagaraGraph>(Fixture.Function->GetNiagaraGraph(), GetTransientPackage()));
	UNiagaraNodeFunctionCall* Function = nullptr;
	for (UEdGraphNode* Node : Graph->Nodes)
	{
		UNiagaraNodeFunctionCall* Candidate = Cast<UNiagaraNodeFunctionCall>(Node);
		if (Candidate != nullptr && Candidate->GetFunctionName() == Fixture.Function->GetFunctionName())
		{
			Function = Candidate;
		}
	}

	if (!TestNotNull(TEXT("The copied graph has the input's function call"), Function))
	{
		return false;
	}

	TestNotNull(TEXT("The copy keeps its called script"), Function->GetCalledGraph());
	TestNotNull(TEXT("The copy keeps its stack output"), FNiagaraStackGraphUtilities::GetEmitterOutputNodeForStackNode(*Function));
	TestNull(TEXT("The copy has no system above it"), Function->GetTypedOuter<UNiagaraSystem>());
	const int32 NodeCount = Graph->Nodes.Num();
	const FNiagaraFloat Value(5.0f);
	const FNiagaraScriptCallHandle OwnerlessCall = Private::MakeScriptCallHandle(*Fixture.System, *Function);
	TestFalse(TEXT("A call without an asset owner gets no handle"), OwnerlessCall.IsValid());
	TestFalse(TEXT("A node without an asset owner is rejected"), SetLocalInputValue(*Fixture.System, Private::MakeInputHandle(OwnerlessCall, Fixture.GetInput()), FConstStructView::Make(Value)));
	TestFalse(TEXT("The node itself is rejected too"), Private::SetLocalInputValue(*Function, Fixture.GetInput(), FConstStructView::Make(Value), true, nullptr));
	TestEqual(TEXT("Missing owner preserves the graph"), Graph->Nodes.Num(), NodeCount);
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FNiagaraInputUndeclaredTest, "Niagara.Editor.AssetOperations.Stacks.Inputs.RejectsUndeclaredInput", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FNiagaraInputUndeclaredTest::RunTest(const FString& Parameters)
{
	FFixture Fixture(*this, FNiagaraTypeDefinition::GetFloatDef());
	if (!Fixture.Initialize())
	{
		return false;
	}

	UNiagaraScript* Script = Fixture.System->GetSystemSpawnScript();
	const FNiagaraFloat FloatValue(5.0f);
	const FNiagaraVariableBase UnknownInput(Fixture.Type, FName("Module.NotAnInput"));
	TestFalse(TEXT("An input the called script does not have is rejected"), SetLocalInputValue(*Fixture.System, Private::MakeInputHandle(Private::MakeScriptCallHandle(*Fixture.System, *Fixture.Function), UnknownInput), FConstStructView::Make(FloatValue)));
	const FNiagaraParameterHandle UnknownAliased = FNiagaraParameterHandle::CreateAliasedModuleParameterHandle(FNiagaraParameterHandle(UnknownInput.GetName()), Fixture.Function);
	TestNull(TEXT("The unknown input gets no override"), FNiagaraStackGraphUtilities::GetStackFunctionInputOverridePin(*Fixture.Function, UnknownAliased));
	TestEqual(TEXT("The unknown input gets no rapid iteration parameter"), Script->RapidIterationParameters.IndexOf(GetRapidParameter(*Fixture.Function, UnknownInput, *Script)), static_cast<int32>(INDEX_NONE));

	const FNiagaraVariableBase WrongTypeInput(FNiagaraTypeDefinition::GetIntDef(), Fixture.GetInput().GetName());
	const FNiagaraInt32 IntValue(5);
	TestFalse(TEXT("An input named correctly but given another type is rejected"), SetLocalInputValue(*Fixture.System, Private::MakeInputHandle(Private::MakeScriptCallHandle(*Fixture.System, *Fixture.Function), WrongTypeInput), FConstStructView::Make(IntValue)));
	TestEqual(TEXT("The mistyped input gets no rapid iteration parameter"), Script->RapidIterationParameters.IndexOf(GetRapidParameter(*Fixture.Function, WrongTypeInput, *Script)), static_cast<int32>(INDEX_NONE));
	UEdGraphPin* Override = Fixture.Override.Get();
	TestTrue(TEXT("The refusals preserve the linked input"), Override != nullptr && Override->LinkedTo.Num() == 1);
	TestTrue(TEXT("The declared input is still accepted"), SetLocalInputValue(*Fixture.System, FindInputOf(*Fixture.System, *Fixture.Function, Fixture.GetInput()), FConstStructView::Make(FloatValue)));
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FNiagaraInputLocalValueRemovalTest, "Niagara.Editor.AssetOperations.Stacks.Inputs.ReplacesDynamicInput", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FNiagaraInputLocalValueRemovalTest::RunTest(const FString& Parameters)
{
	FFixture Fixture(*this, FNiagaraTypeDefinition::GetFloatDef());
	if (!Fixture.Initialize())
	{
		return false;
	}

	Fixture.InitializeModel();
	TSharedPtr<FNiagaraScratchPadScriptViewModel> DynamicScript = Fixture.Model->GetScriptScratchPadViewModel()->CreateNewScript(ENiagaraScriptUsage::DynamicInput, ENiagaraScriptUsage::SystemSpawnScript, Fixture.Type);
	if (!TestTrue(TEXT("Dynamic script authoring succeeds"), DynamicScript.IsValid()))
	{
		return false;
	}

	UEdGraphPin* Override = Fixture.Override.Get();
	FNiagaraStackGraphUtilities::RemoveNodesForStackFunctionInputOverridePin(*Override);
	UNiagaraNodeFunctionCall* DynamicNode = nullptr;
	FNiagaraStackGraphUtilities::SetDynamicInputForFunctionInput(*Override, DynamicScript->GetOriginalScript(), DynamicNode);
	if (!TestNotNull(TEXT("Input is supplied by a dynamic function"), DynamicNode))
	{
		return false;
	}

	const FNiagaraDynamicInputHandle DynamicCall = NiagaraAssetOperationsTests::DynamicInputOf(*Fixture.System, *DynamicNode);
	TestTrue(TEXT("A dynamic input's handle says it is one"), GetScriptCallKind(*Fixture.System, DynamicCall) == ENiagaraScriptCallKind::DynamicInput);
	TestTrue(TEXT("The call it supplies is a module"), GetScriptCallKind(*Fixture.System, NiagaraAssetOperationsTests::ModuleOf(*Fixture.System, *Fixture.Function)) == ENiagaraScriptCallKind::Module);
	TestFalse(TEXT("A handle of no call has no kind"), GetScriptCallKind(*Fixture.System, FNiagaraScriptCallHandle()).IsSet());
	TestFalse(TEXT("A dynamic input gets no module handle"), NiagaraAssetOperationsTests::ModuleOf(*Fixture.System, *DynamicNode).IsValid());
	TestFalse(TEXT("A module gets no dynamic input handle"), NiagaraAssetOperationsTests::DynamicInputOf(*Fixture.System, *Fixture.Function).IsValid());
	TestTrue(TEXT("Both name the call its kind-neutral handle names"), DynamicCall == Private::MakeScriptCallHandle(*Fixture.System, *DynamicNode) && NiagaraAssetOperationsTests::ModuleOf(*Fixture.System, *Fixture.Function) == Private::MakeScriptCallHandle(*Fixture.System, *Fixture.Function));

	// A dynamic script can retain an override after the corresponding input is removed from its source.
	const FNiagaraParameterHandle CurveInput(FName("Module.LegacyCurve"));
	const FNiagaraParameterHandle CurveAlias = FNiagaraParameterHandle::CreateAliasedModuleParameterHandle(CurveInput, DynamicNode);
	UEdGraphPin& CurveOverride = FNiagaraStackGraphUtilities::GetOrCreateStackFunctionInputOverridePin(*DynamicNode, CurveAlias, FNiagaraTypeDefinition(UNiagaraDataInterfaceCurve::StaticClass()), FGuid(), FGuid());
	UNiagaraDataInterface* Curve = nullptr;
	FNiagaraStackGraphUtilities::SetDataInterfaceValueForFunctionInput(CurveOverride, UNiagaraDataInterfaceCurve::StaticClass(), TEXT("LegacyCurve"), Curve);
	const FGuid DynamicNodeId = DynamicNode->NodeGuid;
	const FNiagaraParameterHandle Input = FNiagaraParameterHandle::CreateModuleParameterHandle(Fixture.Function->GetAssignmentTargets()[0].GetName());
	Fixture.System->RequestCompile(false);
	Fixture.System->WaitForCompilationComplete(false, false);
	const TSharedPtr<const FNiagaraScriptRuntimeData> RuntimeBefore = Fixture.System->GetScriptRuntimeData(nullptr, *Fixture.System->GetSystemSpawnScript());
	if (!TestTrue(TEXT("Compiled runtime data is available"), RuntimeBefore.IsValid()))
	{
		return false;
	}

	int32 CurveRefreshes = 0;
	const FDelegateHandle CurveHandle = Fixture.Model->GetCurveSelectionViewModel()->OnRefreshed().AddLambda([&CurveRefreshes]()
	{
		++CurveRefreshes;
	});
	ON_SCOPE_EXIT
	{
		Fixture.Model->GetCurveSelectionViewModel()->OnRefreshed().Remove(CurveHandle);
	};
	const FNiagaraInt32 WrongType(3);
	TestFalse(TEXT("A mismatched value is rejected by the operation"), SetLocalInputValue(*Fixture.System, FindInputOf(*Fixture.System, *Fixture.Function, FNiagaraVariableBase(Fixture.Type, Input.GetParameterHandleString())), FConstStructView::Make(WrongType)));
	TestTrue(TEXT("Rejected input edits preserve runtime data"), Fixture.System->GetScriptRuntimeData(nullptr, *Fixture.System->GetSystemSpawnScript()) == RuntimeBefore);
	TestTrue(TEXT("Rejected input edits preserve the dynamic input"), Override->LinkedTo.Num() == 1 && Override->LinkedTo[0]->GetOwningNode()->NodeGuid == DynamicNodeId);
	TestTrue(TEXT("Rejected input edits preserve nested interfaces"), CurveOverride.LinkedTo.Num() == 1 && CastChecked<UNiagaraNodeInput>(CurveOverride.LinkedTo[0]->GetOwningNode())->GetDataInterface() == Curve);
	const FNiagaraFloat Value(13.0f);
	UNiagaraNodeOutput* Output = Fixture.Function->GetNiagaraGraph()->FindOutputNode(ENiagaraScriptUsage::SystemSpawnScript);
	Output->NodePosX = 13579;
	TestTrue(TEXT("Native local edit replaces the dynamic input"), SetLocalInputValue(*Fixture.System, FindInputOf(*Fixture.System, *Fixture.Function, FNiagaraVariableBase(Fixture.Type, Input.GetParameterHandleString())), FConstStructView::Make(Value)));
	TestEqual(TEXT("Native edit refreshes curves synchronously"), CurveRefreshes, 1);
	TestNotEqual(TEXT("Native local edit updates graph layout"), Output->NodePosX, 13579);
	TestFalse(TEXT("Dynamic input is removed from the graph"), Fixture.Function->GetNiagaraGraph()->Nodes.ContainsByPredicate([DynamicNodeId](const UEdGraphNode* Node)
	{
		return Node->NodeGuid == DynamicNodeId;
	}));
	const TSharedPtr<const FNiagaraScriptRuntimeData> RuntimeAfter = Fixture.System->GetScriptRuntimeData(nullptr, *Fixture.System->GetSystemSpawnScript());
	TestTrue(TEXT("DI removal invalidates runtime data synchronously"), RuntimeAfter.IsValid() && RuntimeAfter != RuntimeBefore);
	TestTrue(TEXT("The system no longer has the replaced dynamic input's call"), NiagaraAssetOperationsTests::NodeOf(*Fixture.System, DynamicCall) == nullptr && !GetScriptCallKind(*Fixture.System, DynamicCall).IsSet());
	TestTrue(TEXT("The complete edit is undoable"), GEditor->UndoTransaction());
	TestTrue(TEXT("Undo has the handle name the dynamic input again"), NiagaraAssetOperationsTests::NodeOf(*Fixture.System, DynamicCall) == DynamicNode && GetScriptCallKind(*Fixture.System, DynamicCall) == ENiagaraScriptCallKind::DynamicInput);
	TestEqual(TEXT("Undo restores graph layout with the native input"), Output->NodePosX, 13579);
	UEdGraphPin* Restored = Fixture.Override.Get();
	TestTrue(TEXT("Undo restores the dynamic input link"), Restored != nullptr && Restored->LinkedTo.Num() == 1 && Restored->LinkedTo[0]->GetOwningNode()->NodeGuid == DynamicNodeId);
	UNiagaraStackFunctionInput* StackInput = Fixture.FindStackInput();

	if (!TestNotNull(TEXT("Restored dynamic input is visible in the stack"), StackInput))
	{
		return false;
	}

	TStrongObjectPtr<UNiagaraStackFunctionInput> RetainedInput(StackInput);
	CurveRefreshes = 0;
	Output->NodePosX = 13579;
	StackInput->SetLocalValue(FConstStructView::Make(Value));
	TestNotEqual(TEXT("Stack edit updates graph layout"), Output->NodePosX, 13579);
	TestEqual(TEXT("Stack edit refreshes curves synchronously"), CurveRefreshes, 1);
	if (TestTrue(TEXT("Stack edit commits a local value"), StackInput->GetValueMode() == UNiagaraStackFunctionInput::EValueMode::Local))
	{
		TestEqual(TEXT("Stack edit retains the requested value"), StackInput->GetLocalValueStruct().Get<FNiagaraFloat>().Value, Value.Value);
	}

	TestTrue(TEXT("Stack replacement is undoable"), GEditor->UndoTransaction());
	TestEqual(TEXT("Undo restores graph layout with the stack input"), Output->NodePosX, 13579);
	Restored = Fixture.Override.Get();
	TestTrue(TEXT("Undo restores the stack's dynamic input link"), Restored != nullptr && Restored->LinkedTo.Num() == 1 && Restored->LinkedTo[0]->GetOwningNode()->NodeGuid == DynamicNodeId);
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FNiagaraInputDynamicInputWalkTest, "Niagara.Editor.AssetOperations.Stacks.Inputs.WalksNestedDynamicInputsBothWays", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FNiagaraInputDynamicInputWalkTest::RunTest(const FString& Parameters)
{
	FFixture Fixture(*this, FNiagaraTypeDefinition::GetFloatDef());
	UNiagaraScript* Script = LoadUniformRangedFloat();
	if (!Fixture.Initialize() || !TestNotNull(TEXT("The dynamic input script loads"), Script))
	{
		return false;
	}

	UNiagaraSystem& System = *Fixture.System;
	const FNiagaraScriptCallInputHandle Input = FindInputOf(System, *Fixture.Function, Fixture.GetInput());
	TestFalse(TEXT("A linked input has no dynamic input"), ReadDynamicInput(System, Input).IsValid());

	UNiagaraNodeFunctionCall* Outer = SetDynamicInput(*Fixture.Function, Fixture.GetInput(), Script);
	if (!TestNotNull(TEXT("The input is supplied by a dynamic input"), Outer))
	{
		return false;
	}

	const FNiagaraDynamicInputHandle OuterCall = ReadDynamicInput(System, Input);
	TestTrue(TEXT("The input names the dynamic input that supplies it"), OuterCall.IsValid() && OuterCall == Private::MakeScriptCallHandle(System, *Outer));
	TestTrue(TEXT("The dynamic input names the input it supplies"), GetDynamicInputTarget(System, OuterCall) == Input);
	TestTrue(TEXT("The dynamic input shares its module's stack"), OuterCall.GetStack() == Input.GetScriptCall().GetStack());

	const FNiagaraVariableBase Minimum(FNiagaraTypeDefinition::GetFloatDef(), FName("Module.Minimum"));
	TestTrue(TEXT("The dynamic input lists its script's inputs"), GetInputs(System, OuterCall).ContainsByPredicate([&Minimum](const FNiagaraScriptCallInputHandle& Candidate)
	{
		return Candidate.GetVariable() == Minimum;
	}));

	UNiagaraNodeFunctionCall* Inner = SetDynamicInput(*Outer, Minimum, Script);
	if (!TestNotNull(TEXT("The dynamic input's input is supplied by another"), Inner))
	{
		return false;
	}

	const FNiagaraScriptCallInputHandle OuterMinimum = FindInputOf(System, *Outer, Minimum);
	const FNiagaraDynamicInputHandle InnerCall = ReadDynamicInput(System, OuterMinimum);
	TestTrue(TEXT("The nested input names the inner dynamic input"), InnerCall.IsValid() && InnerCall == Private::MakeScriptCallHandle(System, *Inner));
	TestTrue(TEXT("The inner dynamic input names the outer one's input"), GetDynamicInputTarget(System, InnerCall) == OuterMinimum);
	TestTrue(TEXT("The outer one's input belongs to the outer call"), OuterMinimum.GetScriptCall() == OuterCall);
	TestTrue(TEXT("The inner dynamic input is one"), GetScriptCallKind(System, InnerCall) == ENiagaraScriptCallKind::DynamicInput);

	const FNiagaraScriptCallInputHandle InnerSupplies = GetDynamicInputTarget(System, InnerCall);
	const FNiagaraDynamicInputHandle UpOne = AsDynamicInput(System, InnerSupplies.GetScriptCall());
	const FNiagaraScriptCallInputHandle OuterSupplies = GetDynamicInputTarget(System, UpOne);
	TestTrue(TEXT("Walking up from the inner dynamic input reaches the outer one"), UpOne.IsValid() && UpOne == OuterCall);
	TestTrue(TEXT("And then the module's input and the module"), OuterSupplies == Input && AsModule(System, OuterSupplies.GetScriptCall()) == NiagaraAssetOperationsTests::ModuleOf(System, *Fixture.Function));
	TestFalse(TEXT("A dynamic input is no module"), AsModule(System, InnerSupplies.GetScriptCall()).IsValid());
	TestFalse(TEXT("A module is no dynamic input"), AsDynamicInput(System, Input.GetScriptCall()).IsValid());
	TestFalse(TEXT("A handle of no call is neither"), AsModule(System, FNiagaraScriptCallHandle()).IsValid() || AsDynamicInput(System, FNiagaraScriptCallHandle()).IsValid());
	TestTrue(TEXT("The call of a dynamic input's input is a dynamic input"), GetScriptCallKind(System, InnerSupplies.GetScriptCall()) == ENiagaraScriptCallKind::DynamicInput);
	TestTrue(TEXT("The call of a module's input is a module"), GetScriptCallKind(System, OuterSupplies.GetScriptCall()) == ENiagaraScriptCallKind::Module);

	const TOptional<FNiagaraScriptCallInputValue> Value = GetInputValue(System, OuterMinimum);
	TestTrue(TEXT("The nested input reads as a dynamic input"), Value.IsSet() && Value->Mode == ENiagaraScriptCallInputValueMode::Dynamic);
	TestFalse(TEXT("A handle of no call supplies no input"), GetDynamicInputTarget(System, FNiagaraDynamicInputHandle()).IsValid());
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FNiagaraInputNestedDynamicInputEditTest, "Niagara.Editor.AssetOperations.Stacks.Inputs.SetsAndResetsInputOfNestedDynamicInput", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FNiagaraInputNestedDynamicInputEditTest::RunTest(const FString& Parameters)
{
	FFixture Fixture(*this, FNiagaraTypeDefinition::GetFloatDef());
	UNiagaraScript* Script = LoadUniformRangedFloat();
	if (!Fixture.Initialize() || !TestNotNull(TEXT("The dynamic input script loads"), Script))
	{
		return false;
	}

	UNiagaraSystem& System = *Fixture.System;
	const FNiagaraVariableBase Minimum(FNiagaraTypeDefinition::GetFloatDef(), FName("Module.Minimum"));
	const FNiagaraVariableBase Maximum(FNiagaraTypeDefinition::GetFloatDef(), FName("Module.Maximum"));
	UNiagaraNodeFunctionCall* Outer = SetDynamicInput(*Fixture.Function, Fixture.GetInput(), Script);
	UNiagaraNodeFunctionCall* Inner = Outer != nullptr ? SetDynamicInput(*Outer, Minimum, Script) : nullptr;
	if (!TestNotNull(TEXT("The nested dynamic input is set"), Inner))
	{
		return false;
	}

	GEditor->Trans->Reset(NSLOCTEXT("NiagaraStackAssetOperationsTests", "Authored", "Nested dynamic input authored"));
	const FNiagaraScriptCallInputHandle InnerMaximum = FindInputOf(System, *Inner, Maximum);
	TestFalse(TEXT("The script default cannot be reset"), CanResetInput(System, InnerMaximum));

	const FNiagaraFloat Value(7.0f);
	TestTrue(TEXT("The nested input takes a local value"), SetLocalInputValue(System, InnerMaximum, FConstStructView::Make(Value)));
	TOptional<FNiagaraScriptCallInputValue> Read = GetInputValue(System, InnerMaximum);
	if (TestTrue(TEXT("The nested input reads as local"), Read.IsSet() && Read->Mode == ENiagaraScriptCallInputValueMode::Local))
	{
		TestEqual(TEXT("The nested input reads the value set"), Read->LocalValue.Get<FNiagaraFloat>().Value, Value.Value);
	}

	TestTrue(TEXT("The set value can be reset"), CanResetInput(System, InnerMaximum));
	TestTrue(TEXT("The nested input resets"), ResetInput(System, InnerMaximum));
	TestFalse(TEXT("The reset input has nothing more to reset"), CanResetInput(System, InnerMaximum));
	TestTrue(TEXT("The reset is undoable"), GEditor->UndoTransaction());
	Read = GetInputValue(System, InnerMaximum);
	TestTrue(TEXT("Undo restores the set value"), Read.IsSet() && Read->Mode == ENiagaraScriptCallInputValueMode::Local && Read->LocalValue.Get<FNiagaraFloat>().Value == Value.Value);
	TestTrue(TEXT("The set is undoable"), GEditor->UndoTransaction());
	TestFalse(TEXT("Undo restores the script default"), CanResetInput(System, InnerMaximum));
	const FNiagaraDynamicInputHandle StillInner = ReadDynamicInput(System, FindInputOf(System, *Outer, Minimum));
	TestTrue(TEXT("The outer input still holds the inner dynamic input"), StillInner.IsValid() && StillInner == Private::MakeScriptCallHandle(System, *Inner));
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FNiagaraInputSiblingDynamicInputTargetTest, "Niagara.Editor.AssetOperations.Stacks.Inputs.NamesTargetOfDynamicInputUnderSecondSibling", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FNiagaraInputSiblingDynamicInputTargetTest::RunTest(const FString& Parameters)
{
	FFixture Fixture(*this, FNiagaraTypeDefinition::GetFloatDef());
	UNiagaraScript* Script = LoadUniformRangedFloat();
	if (!Fixture.Initialize() || !TestNotNull(TEXT("The dynamic input script loads"), Script))
	{
		return false;
	}

	UNiagaraSystem& System = *Fixture.System;
	const FNiagaraVariableBase Minimum(FNiagaraTypeDefinition::GetFloatDef(), FName("Module.Minimum"));
	const FNiagaraVariableBase Maximum(FNiagaraTypeDefinition::GetFloatDef(), FName("Module.Maximum"));
	UNiagaraNodeFunctionCall* Outer = SetDynamicInput(*Fixture.Function, Fixture.GetInput(), Script);
	UNiagaraNodeFunctionCall* First = Outer != nullptr ? SetDynamicInput(*Outer, Minimum, Script) : nullptr;
	UNiagaraNodeFunctionCall* Second = Outer != nullptr ? SetDynamicInput(*Outer, Maximum, Script) : nullptr;
	if (!TestNotNull(TEXT("The outer dynamic input's Minimum is supplied by a dynamic input"), First) || !TestNotNull(TEXT("The outer dynamic input's Maximum is supplied by a dynamic input"), Second) || First == nullptr || Second == nullptr)
	{
		return false;
	}

	const FNiagaraFloat Value(3.0f);
	TestTrue(TEXT("The first sibling's input takes a local value"), SetLocalInputValue(System, FindInputOf(System, *First, Maximum), FConstStructView::Make(Value)));
	UNiagaraNodeFunctionCall* Nested = SetDynamicInput(*Second, Minimum, Script);
	if (!TestNotNull(TEXT("The second sibling's input is supplied by a nested dynamic input"), Nested))
	{
		return false;
	}

	UNiagaraNodeParameterMapSet* SharedOverrideNode = FNiagaraStackGraphUtilities::GetStackFunctionOverrideNode(*First);
	TestTrue(TEXT("The siblings share one override node"), SharedOverrideNode != nullptr && SharedOverrideNode == FNiagaraStackGraphUtilities::GetStackFunctionOverrideNode(*Second));
	const FNiagaraScriptCallInputHandle SecondMinimum = FindInputOf(System, *Second, Minimum);
	TestTrue(TEXT("The nested dynamic input names the second sibling's input"), GetDynamicInputTarget(System, NiagaraAssetOperationsTests::DynamicInputOf(System, *Nested)) == SecondMinimum);
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FNiagaraInputExpressionReadTest, "Niagara.Editor.AssetOperations.Stacks.Inputs.ReadsExpressionTextOfExpressionInput", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FNiagaraInputExpressionReadTest::RunTest(const FString& Parameters)
{
	FFixture Fixture(*this, FNiagaraTypeDefinition::GetFloatDef());
	if (!Fixture.Initialize())
	{
		return false;
	}

	UNiagaraSystem& System = *Fixture.System;
	const FString Hlsl(TEXT("Engine.DeltaTime * 2.0"));
	UNiagaraNodeCustomHlsl* ExpressionNode = nullptr;
	FNiagaraStackGraphUtilities::SetCustomExpressionForFunctionInput(ClearInputOverride(*Fixture.Function, Fixture.GetInput()), Hlsl, ExpressionNode);
	if (!TestNotNull(TEXT("The input is supplied by an expression"), ExpressionNode))
	{
		return false;
	}

	const FNiagaraScriptCallInputHandle Input = FindInputOf(System, *Fixture.Function, Fixture.GetInput());
	const TOptional<FNiagaraScriptCallInputValue> Value = GetInputValue(System, Input);
	if (TestTrue(TEXT("The input reads as an expression"), Value.IsSet() && Value->Mode == ENiagaraScriptCallInputValueMode::Expression))
	{
		TestEqual(TEXT("The expression reads its HLSL"), Value->Expression, Hlsl);
	}

	TestFalse(TEXT("An expression is not a dynamic input"), ReadDynamicInput(System, Input).IsValid());
	TestFalse(TEXT("An expression is not a script call"), GetScriptCallKind(System, Private::MakeScriptCallHandle(System, *ExpressionNode)).IsSet());
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FNiagaraInputLocalValueStorageRefusalTest, "Niagara.Editor.AssetOperations.Stacks.Inputs.RejectsUnstorableValue", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FNiagaraInputLocalValueStorageRefusalTest::RunTest(const FString& Parameters)
{
	FFixture Fixture(*this, FNiagaraTypeDefinition::GetMatrix4Def());
	if (!Fixture.Initialize())
	{
		return false;
	}

	UNiagaraNodeAssignment* Function = Fixture.Function;
	const FNiagaraVariableBase Input(Fixture.Type, FNiagaraParameterHandle::CreateModuleParameterHandle(Function->GetAssignmentTargets()[0].GetName()).GetParameterHandleString());
	UNiagaraGraph* FunctionGraph = Function->GetFunctionScriptSource()->NodeGraph;
	UNiagaraScriptVariable* Variable = FunctionGraph->AddParameter(Input);
	Variable->DefaultMode = ENiagaraDefaultMode::Binding;
	Variable->DefaultBinding.SetName(FName("System.MatrixFallback"));
	const FMatrix44f Matrix = FMatrix44f::Identity;
	FNiagaraVariable LocalValue(Fixture.Type, NAME_None);
	LocalValue.SetValue(Matrix);
	const FConstStructView Value(Fixture.Type.GetScriptStruct(), LocalValue.GetData());
	TestFalse(TEXT("Unsupported local storage is rejected by the operation"), SetLocalInputValue(*Fixture.System, FindInputOf(*Fixture.System, *Function, Input), Value));
	UEdGraphPin* Override = Fixture.Override.Get();
	TestTrue(TEXT("Storage refusal preserves the linked input"), Override != nullptr && Override->LinkedTo.Num() == 1);
	return !HasAnyErrors();
}

	/** A system whose one emitter calls Scale Color in particle update, and its curve input. */
	struct FColorCurveFixture
	{
		explicit FColorCurveFixture(FAutomationTestBase& InTest)
			: Test(InTest)
			, Emitter(FNiagaraEditorTestUtilities::CreateEmptyTestEmitter())
			, System(FNiagaraEditorTestUtilities::CreateTestSystemForEmitter(Emitter.Get()))
		{
			// These tests require a disposable editor session because they clear its undo history.
			GEditor->Trans->Reset(NSLOCTEXT("NiagaraStackAssetOperationsTests", "CurveSetup", "Color curve test setup"));
		}

		~FColorCurveFixture()
		{
			System->KillAllActiveCompilations();
			if (Model.IsValid())
			{
				Model->Cleanup();
			}

			GEditor->Trans->Reset(NSLOCTEXT("NiagaraStackAssetOperationsTests", "CurveTeardown", "Color curve test teardown"));
			FNiagaraScriptMergeManager::Get()->ClearMergeAdapterCache();
		}

		bool Initialize()
		{
			UNiagaraScript* ScaleColor = LoadObject<UNiagaraScript>(nullptr, TEXT("/Niagara/Modules/Update/Color/ScaleColor.ScaleColor"));
			if (!Test.TestNotNull(TEXT("The Scale Color module loads"), ScaleColor))
			{
				return false;
			}

			FAddModuleOptions Options;
			Options.bRequestCompile = false;
			Module = AddModule(*System, NiagaraAssetOperationsTests::StackOf(System->GetEmitterHandles()[0], ENiagaraScriptUsage::ParticleUpdateScript, FGuid()), *ScaleColor, INDEX_NONE, Options);
			Curve = Private::MakeInputHandle(Module, FNiagaraVariableBase(FNiagaraTypeDefinition(UNiagaraDataInterfaceColorCurve::StaticClass()), TEXT("Module.Linear Color Curve")));
			return Test.TestTrue(TEXT("The module is added with its curve input"), Module.IsValid() && GetInputValue(*System, Curve).IsSet());
		}

		const UNiagaraDataInterface* ReadCurve() const
		{
			const TOptional<FNiagaraScriptCallInputValue> Value = GetInputValue(*System, Curve);
			return Value.IsSet() && Value->Mode == ENiagaraScriptCallInputValueMode::DataInterface ? Value->DataInterface : nullptr;
		}

		/** The curve as the stack shows it, which in curve mode is the only mode that lists it. */
		UNiagaraStackFunctionInput* FindStackCurve()
		{
			if (!Model.IsValid())
			{
				for (const FNiagaraScriptCallInputHandle& Input : GetInputs(*System, Module))
				{
					if (FNiagaraParameterHandle(Input.GetName()).GetName() == FName("Scale Mode"))
					{
						SetLocalInputValue(*System, Input, FConstStructView::Make(FNiagaraInt32{ 2 }));
					}
				}

				FNiagaraSystemViewModelOptions Options;
				Options.bCanAutoCompile = false;
				Options.bCanSimulate = false;
				Options.bCompileForEdit = false;
				Options.MessageLogGuid = FGuid::NewGuid();
				Model = MakeShared<FNiagaraSystemViewModel>();
				Model->Initialize(*System, Options);
			}

			Model->Tick(0.0f);
			TArray<UNiagaraStackModuleItem*> Modules;
			for (const TSharedRef<FNiagaraEmitterHandleViewModel>& Handle : Model->GetEmitterHandleViewModels())
			{
				Handle->GetEmitterStackViewModel()->GetRootEntry()->GetUnfilteredChildrenOfType(Modules, true);
			}

			for (UNiagaraStackModuleItem* StackModule : Modules)
			{
				if (StackModule->GetModuleNode().NodeGuid == Private::FHandleAccess::GetNodeId(Module))
				{
					TArray<UNiagaraStackFunctionInput*> Inputs;
					StackModule->GetUnfilteredChildrenOfType(Inputs, true);
					for (UNiagaraStackFunctionInput* Input : Inputs)
					{
						if (Input->GetInputParameterHandle().GetParameterHandleString() == Curve.GetName())
						{
							return Input;
						}
					}
				}
			}

			return nullptr;
		}

		static UNiagaraDataInterfaceColorCurve* MakeCurve(float Red)
		{
			UNiagaraDataInterfaceColorCurve* Result = NewObject<UNiagaraDataInterfaceColorCurve>(GetTransientPackage());
			Result->RedCurve.Reset();
			Result->RedCurve.AddKey(0.0f, Red);
			Result->UpdateLUT();
			return Result;
		}

		FAutomationTestBase& Test;
		TStrongObjectPtr<UNiagaraEmitter> Emitter;
		TStrongObjectPtr<UNiagaraSystem> System;
		FNiagaraModuleHandle Module;
		FNiagaraScriptCallInputHandle Curve;
		TSharedPtr<FNiagaraSystemViewModel> Model;
	};

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FNiagaraInputDataInterfaceCopyTest, "Niagara.Editor.AssetOperations.Stacks.Inputs.DataInterface.CopiesSourceIntoKeptOverride", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FNiagaraInputDataInterfaceCopyTest::RunTest(const FString& Parameters)
{
	FColorCurveFixture Fixture(*this);
	if (!Fixture.Initialize())
	{
		return false;
	}

	GEditor->Trans->Reset(NSLOCTEXT("NiagaraStackAssetOperationsTests", "CurveAdded", "Color curve module added"));
	UNiagaraDataInterfaceColorCurve* Source = FColorCurveFixture::MakeCurve(0.25f);
	TestTrue(TEXT("A copy of the source becomes the input's value"), SetDataInterfaceInputValue(*Fixture.System, Fixture.Curve, *Source));
	const UNiagaraDataInterface* Override = Fixture.ReadCurve();
	if (!TestNotNull(TEXT("The input holds a data interface"), Override))
	{
		return false;
	}

	TestTrue(TEXT("It holds a copy, not the source"), Override != Source && Override->Equals(Source));
	Source->RedCurve.AddKey(1.0f, 0.75f);
	Source->UpdateLUT();
	TestFalse(TEXT("Editing the source afterwards leaves the input as set"), Override->Equals(Source));
	TestTrue(TEXT("Setting the edited source"), SetDataInterfaceInputValue(*Fixture.System, Fixture.Curve, *Source));
	TestTrue(TEXT("The override is kept and copied into"), Fixture.ReadCurve() == Override && Override->Equals(Source));
	TestEqual(TEXT("Each set is one undo step"), GEditor->Trans->GetQueueLength(), 2);
	TestTrue(TEXT("Undo"), GEditor->UndoTransaction());
	TestTrue(TEXT("Undo restores the kept override's earlier values"), Fixture.ReadCurve() == Override && Override->Equals(FColorCurveFixture::MakeCurve(0.25f)));

	const int32 QueueLength = GEditor->Trans->GetQueueLength();
	TestFalse(TEXT("A data interface of another class is refused"), SetDataInterfaceInputValue(*Fixture.System, Fixture.Curve, *NewObject<UNiagaraDataInterfaceCurve>(GetTransientPackage())));
	TestEqual(TEXT("A refusal is no undo step"), GEditor->Trans->GetQueueLength(), QueueLength);
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FNiagaraInputDataInterfaceStackTest, "Niagara.Editor.AssetOperations.Stacks.Inputs.DataInterface.ShowsWriteInOpenStack", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FNiagaraInputDataInterfaceStackTest::RunTest(const FString& Parameters)
{
	FColorCurveFixture Fixture(*this);
	if (!Fixture.Initialize() || !TestTrue(TEXT("The curve gets an override to keep"), SetDataInterfaceInputValue(*Fixture.System, Fixture.Curve, *FColorCurveFixture::MakeCurve(0.25f))))
	{
		return false;
	}

	UNiagaraStackFunctionInput* Input = Fixture.FindStackCurve();
	if (!TestNotNull(TEXT("The stack shows the curve"), Input) || !TestNotNull(TEXT("The stack's curve has a value"), Input->GetDataValueObject()))
	{
		return false;
	}

	const UNiagaraDataInterfaceColorCurve* Source = FColorCurveFixture::MakeCurve(0.5f);
	TestTrue(TEXT("Writing the kept override"), SetDataInterfaceInputValue(*Fixture.System, Fixture.Curve, *Source));
	Input = Fixture.FindStackCurve();
	if (TestNotNull(TEXT("The stack still shows the curve"), Input) && TestNotNull(TEXT("The stack's curve has a value"), Input->GetDataValueObject()))
	{
		TestTrue(TEXT("The stack shows the written values"), Input->GetDataValueObject()->Equals(Source));
	}

	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FNiagaraInputDataInterfaceStackUndoTest, "Niagara.Editor.AssetOperations.Stacks.Inputs.DataInterface.UndoRestoresOpenStackValue", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FNiagaraInputDataInterfaceStackUndoTest::RunTest(const FString& Parameters)
{
	FColorCurveFixture Fixture(*this);
	const TStrongObjectPtr<UNiagaraDataInterfaceColorCurve> First(FColorCurveFixture::MakeCurve(0.25f));
	if (!Fixture.Initialize() || !TestTrue(TEXT("The curve gets an override to keep"), SetDataInterfaceInputValue(*Fixture.System, Fixture.Curve, *First)))
	{
		return false;
	}

	UNiagaraStackFunctionInput* Input = Fixture.FindStackCurve();
	if (!TestNotNull(TEXT("The stack shows the curve"), Input) || !TestNotNull(TEXT("The stack's curve has a value"), Input->GetDataValueObject()))
	{
		return false;
	}

	GEditor->Trans->Reset(NSLOCTEXT("NiagaraStackAssetOperationsTests", "CurveShown", "Color curve shown in the stack"));
	const TStrongObjectPtr<UNiagaraDataInterfaceColorCurve> Second(FColorCurveFixture::MakeCurve(0.5f));
	TestTrue(TEXT("Writing other values"), SetDataInterfaceInputValue(*Fixture.System, Fixture.Curve, *Second));
	TestTrue(TEXT("Undo"), GEditor->UndoTransaction());

	// The open stack syncs what it shows back into the input, so it must show the restored values too.
	Input = Fixture.FindStackCurve();
	TestTrue(TEXT("Undo restores the input's values"), Fixture.ReadCurve() != nullptr && Fixture.ReadCurve()->Equals(First.Get()));
	if (TestNotNull(TEXT("The stack still shows the curve"), Input) && TestNotNull(TEXT("The stack's curve has a value"), Input->GetDataValueObject()))
	{
		TestTrue(TEXT("And the stack shows them"), Input->GetDataValueObject()->Equals(First.Get()));
	}

	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FNiagaraInputExpressionWriteTest, "Niagara.Editor.AssetOperations.Stacks.Inputs.Expression.ReplacesValueAndDropsRapidIterationValue", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FNiagaraInputExpressionWriteTest::RunTest(const FString& Parameters)
{
	FFixture Fixture(*this, FNiagaraTypeDefinition::GetFloatDef());
	if (!Fixture.Initialize())
	{
		return false;
	}

	const FNiagaraVariableBase Input = Fixture.GetInput();
	UNiagaraScript* Script = Fixture.System->GetSystemSpawnScript();
	const FNiagaraVariable RapidParameter = GetRapidParameter(*Fixture.Function, Input, *Script);
	const FNiagaraFloat Value(13.0f);
	TestTrue(TEXT("A constant is stored"), SetLocalInputValue(*Fixture.System, FindInputOf(*Fixture.System, *Fixture.Function, Input), FConstStructView::Make(Value)));
	TestNotEqual(TEXT("As a rapid iteration value"), Script->RapidIterationParameters.IndexOf(RapidParameter), static_cast<int32>(INDEX_NONE));

	const FString Hlsl(TEXT("Engine.DeltaTime * 2.0"));
	TestTrue(TEXT("Setting an expression"), SetExpressionInputValue(*Fixture.System, FindInputOf(*Fixture.System, *Fixture.Function, Input), Hlsl));
	const TOptional<FNiagaraScriptCallInputValue> Read = GetInputValue(*Fixture.System, FindInputOf(*Fixture.System, *Fixture.Function, Input));
	TestTrue(TEXT("The input holds the expression"), Read.IsSet() && Read->Mode == ENiagaraScriptCallInputValueMode::Expression && Read->Expression == Hlsl);
	TestEqual(TEXT("The rapid iteration value it no longer reads is dropped"), Script->RapidIterationParameters.IndexOf(RapidParameter), static_cast<int32>(INDEX_NONE));

	TestTrue(TEXT("Undo"), GEditor->UndoTransaction());
	const TOptional<FNiagaraScriptCallInputValue> Restored = GetInputValue(*Fixture.System, FindInputOf(*Fixture.System, *Fixture.Function, Input));
	TestTrue(TEXT("Undo restores the constant"), Restored.IsSet() && Restored->Mode == ENiagaraScriptCallInputValueMode::Local);
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FNiagaraInputDynamicInputWriteTest, "Niagara.Editor.AssetOperations.Stacks.Inputs.DynamicInput.PlacesCallAndRefusesUnfitScripts", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FNiagaraInputDynamicInputWriteTest::RunTest(const FString& Parameters)
{
	FFixture Fixture(*this, FNiagaraTypeDefinition::GetFloatDef());
	UNiagaraScript* Ranged = LoadUniformRangedFloat();
	UNiagaraScript* RangedVector = LoadObject<UNiagaraScript>(nullptr, TEXT("/Niagara/DynamicInputs/UniformRange/UniformRangedVector.UniformRangedVector"));
	UNiagaraScript* ScaleColor = LoadObject<UNiagaraScript>(nullptr, TEXT("/Niagara/Modules/Update/Color/ScaleColor.ScaleColor"));
	if (Ranged == nullptr || RangedVector == nullptr || ScaleColor == nullptr)
	{
		AddError(TEXT("The scripts load"));
		return false;
	}

	if (!Fixture.Initialize())
	{
		return false;
	}

	const FNiagaraScriptCallInputHandle Input = FindInputOf(*Fixture.System, *Fixture.Function, Fixture.GetInput());
	FText Reason;
	TestFalse(TEXT("A module script is refused"), CanSetDynamicInputValue(*Fixture.System, Input, *ScaleColor, Reason));
	TestTrue(TEXT("Saying it is not a dynamic input"), Reason.ToString().Contains(TEXT("not a dynamic input")));
	TestFalse(TEXT("A dynamic input returning a vector is refused for a float"), CanSetDynamicInputValue(*Fixture.System, Input, *RangedVector, Reason));
	TestTrue(TEXT("Saying what it returns"), Reason.ToString().Contains(TEXT("returns")));
	TestFalse(TEXT("A refused script is not placed"), SetDynamicInputValue(*Fixture.System, Input, *RangedVector).IsValid());

	const FNiagaraDynamicInputHandle Placed = SetDynamicInputValue(*Fixture.System, Input, *Ranged);
	const TOptional<FNiagaraScriptCallInputValue> Read = GetInputValue(*Fixture.System, Input);
	TestTrue(TEXT("The input's value names the placed call"), Placed.IsValid() && Read.IsSet() && Read->Mode == ENiagaraScriptCallInputValueMode::Dynamic && Read->DynamicInput == Placed);
	TestFalse(TEXT("The call's inputs are listed"), GetInputs(*Fixture.System, Placed).IsEmpty());
	TestTrue(TEXT("The call supplies the input"), GetDynamicInputTarget(*Fixture.System, Placed) == Input);

	TestTrue(TEXT("Undo"), GEditor->UndoTransaction());
	const TOptional<FNiagaraScriptCallInputValue> Restored = GetInputValue(*Fixture.System, Input);
	TestTrue(TEXT("Undo restores the link"), Restored.IsSet() && Restored->Mode == ENiagaraScriptCallInputValueMode::Linked);
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FNiagaraInputDynamicInputPositionTest, "Niagara.Editor.AssetOperations.Stacks.Inputs.DynamicInput.PlacesPositionOnVectorInput", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FNiagaraInputDynamicInputPositionTest::RunTest(const FString& Parameters)
{
	FFixture Fixture(*this, FNiagaraTypeDefinition::GetVec3Def());
	UNiagaraScript* SimulationPosition = LoadObject<UNiagaraScript>(nullptr, TEXT("/Niagara/DynamicInputs/Helpers/SimulationPosition.SimulationPosition"));
	if (!TestNotNull(TEXT("The script loads"), SimulationPosition) || !Fixture.Initialize())
	{
		return false;
	}

	const FNiagaraScriptCallInputHandle Input = FindInputOf(*Fixture.System, *Fixture.Function, Fixture.GetInput());
	FText Reason;
	TestTrue(FString::Printf(TEXT("A dynamic input returning a position fits a vector, as the graph connects them (%s)"), *Reason.ToString()), CanSetDynamicInputValue(*Fixture.System, Input, *SimulationPosition, Reason));
	const FNiagaraDynamicInputHandle Placed = SetDynamicInputValue(*Fixture.System, Input, *SimulationPosition);
	const TOptional<FNiagaraScriptCallInputValue> Read = GetInputValue(*Fixture.System, Input);
	TestTrue(TEXT("The input's value names the placed call"), Placed.IsValid() && Read.IsSet() && Read->Mode == ENiagaraScriptCallInputValueMode::Dynamic && Read->DynamicInput == Placed);
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FNiagaraInputDynamicInputIdentityTest, "Niagara.Editor.AssetOperations.Stacks.Inputs.DynamicInput.NamesCallAndTakesNodeId", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FNiagaraInputDynamicInputIdentityTest::RunTest(const FString& Parameters)
{
	FFixture Fixture(*this, FNiagaraTypeDefinition::GetFloatDef());
	UNiagaraScript* Ranged = LoadUniformRangedFloat();
	if (Ranged == nullptr)
	{
		AddError(TEXT("The script loads"));
		return false;
	}

	if (!Fixture.Initialize())
	{
		return false;
	}

	const FNiagaraScriptCallInputHandle Input = FindInputOf(*Fixture.System, *Fixture.Function, Fixture.GetInput());
	FSetDynamicInputOptions Options;
	Options.CallName = TEXT("RandomSize");
	Options.NodeId = FGuid::NewGuid();
	const FNiagaraDynamicInputHandle Placed = SetDynamicInputValue(*Fixture.System, Input, *Ranged, Options);
	const UNiagaraNodeFunctionCall* Node = NiagaraAssetOperationsTests::NodeOf(*Fixture.System, Placed);
	if (!TestNotNull(TEXT("The call is placed"), Node))
	{
		return false;
	}
	TestEqual(TEXT("With the name asked for, which does not derive from the script's"), Node->GetFunctionName(), FString(TEXT("RandomSize")));
	TestEqual(TEXT("And the node id"), Node->NodeGuid, Options.NodeId);
	TestFalse(TEXT("Its inputs are listed under that id"), GetInputs(*Fixture.System, Placed).IsEmpty());

	FText Reason;
	TestFalse(TEXT("An id the graph has is refused"), CanSetDynamicInputValue(*Fixture.System, Input, *Ranged, Reason, FGuid(), Options.NodeId));
	TestTrue(TEXT("Saying so"), Reason.ToString().Contains(TEXT("already used")));
	const int32 QueueLength = GEditor->Trans->GetQueueLength();
	TestFalse(TEXT("And not placed"), SetDynamicInputValue(*Fixture.System, Input, *Ranged, Options).IsValid());
	TestEqual(TEXT("Recording nothing"), GEditor->Trans->GetQueueLength(), QueueLength);

	TestFalse(TEXT("A name with a '.', which would split its inputs' namespace, is refused"), CanSetDynamicInputValue(*Fixture.System, Input, *Ranged, Reason, FGuid(), FGuid(), TEXT("Random.Size")));
	Options.NodeId.Invalidate();
	Options.CallName = TEXT("Random.Size");
	TestFalse(TEXT("And not placed"), SetDynamicInputValue(*Fixture.System, Input, *Ranged, Options).IsValid());
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FNiagaraInputLinkWriteTest, "Niagara.Editor.AssetOperations.Stacks.Inputs.Link.LinksListedParameterAsStackLists", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FNiagaraInputLinkWriteTest::RunTest(const FString& Parameters)
{
	FFixture Fixture(*this, FNiagaraTypeDefinition::GetFloatDef());
	if (!Fixture.Initialize())
	{
		return false;
	}

	const FNiagaraScriptCallInputHandle Input = FindInputOf(*Fixture.System, *Fixture.Function, Fixture.GetInput());
	const TArray<FNiagaraVariableBase> Linkable = GetLinkableParameters(*Fixture.System, Input);
	const FNiagaraVariableBase DeltaTime(FNiagaraTypeDefinition::GetFloatDef(), TEXT("Engine.DeltaTime"));
	TestTrue(TEXT("It lists an engine constant"), Linkable.Contains(DeltaTime));
	TestTrue(TEXT("It lists a user parameter"), Linkable.Contains(FNiagaraVariableBase(FNiagaraTypeDefinition::GetFloatDef(), TEXT("User.InputSource"))));

	Fixture.InitializeModel();
	UNiagaraStackFunctionInput* StackInput = Fixture.FindStackInput();
	if (TestNotNull(TEXT("The stack shows the input"), StackInput))
	{
		TSet<UNiagaraStackFunctionInput::FNiagaraAvailableParameterInfo> Available;
		UNiagaraStackFunctionInput::FGetAvailableParameterArgs Args;
		Args.bIncludeConversionScripts = false;
		StackInput->GetAvailableParameters(Available, Args);
		TestEqual(TEXT("It lists as many as the stack's link menu"), Linkable.Num(), Available.Num());
		for (const UNiagaraStackFunctionInput::FNiagaraAvailableParameterInfo& Info : Available)
		{
			TestTrue(*FString::Printf(TEXT("It lists %s as the stack's link menu does"), *Info.Variable.GetName().ToString()), Linkable.Contains(Info.Variable));
		}
	}

	TestFalse(TEXT("A parameter of a type the input cannot take is refused"), SetLinkedInputValue(*Fixture.System, Input, FNiagaraVariableBase(FNiagaraTypeDefinition::GetVec3Def(), TEXT("System.SomeVector"))));
	const FNiagaraVariableBase Unlisted(FNiagaraTypeDefinition::GetFloatDef(), TEXT("System.NothingWritesThis"));
	TestTrue(TEXT("Linking a parameter it does not list, as a drop on the stack input does"), SetLinkedInputValue(*Fixture.System, Input, Unlisted));
	const TOptional<FNiagaraScriptCallInputValue> ReadUnlisted = GetInputValue(*Fixture.System, Input);
	TestTrue(TEXT("The input reads the unlisted parameter"), ReadUnlisted.IsSet() && ReadUnlisted->Mode == ENiagaraScriptCallInputValueMode::Linked && ReadUnlisted->LinkedParameter == Unlisted);
	TestTrue(TEXT("Linking a listed parameter"), SetLinkedInputValue(*Fixture.System, Input, DeltaTime));
	const TOptional<FNiagaraScriptCallInputValue> Read = GetInputValue(*Fixture.System, Input);
	TestTrue(TEXT("The input reads it"), Read.IsSet() && Read->Mode == ENiagaraScriptCallInputValueMode::Linked && Read->LinkedParameter == DeltaTime);
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FNiagaraInputLinkedUserParameterRemovedTest, "Niagara.Editor.AssetOperations.Stacks.Inputs.Link.RemovedUserParameterLeavesItsValue", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FNiagaraInputLinkedUserParameterRemovedTest::RunTest(const FString& Parameters)
{
	FFixture Fixture(*this, FNiagaraTypeDefinition::GetFloatDef());
	if (!Fixture.Initialize())
	{
		return false;
	}

	const FNiagaraVariable UserParameter(FNiagaraTypeDefinition::GetFloatDef(), FName("User.InputSource"));
	const float Value = 6.25f;
	Fixture.System->GetExposedParameters().SetParameterValue(Value, UserParameter);
	const FNiagaraScriptCallInputHandle Input = FindInputOf(*Fixture.System, *Fixture.Function, Fixture.GetInput());
	const TOptional<FNiagaraScriptCallInputValue> Before = GetInputValue(*Fixture.System, Input);
	TestTrue(TEXT("The input reads the User parameter"), Before.IsSet() && Before->Mode == ENiagaraScriptCallInputValueMode::Linked && Before->LinkedParameter == UserParameter);

	const int32 QueueLength = GEditor->Trans->GetQueueLength();
	TestTrue(TEXT("Remove succeeds"), RemoveUserParameter(*Fixture.System, UserParameter));
	const TOptional<FNiagaraScriptCallInputValue> After = GetInputValue(*Fixture.System, Input);
	const FNiagaraFloat* Local = After.IsSet() && After->Mode == ENiagaraScriptCallInputValueMode::Local ? After->LocalValue.GetPtr<FNiagaraFloat>() : nullptr;
	if (TestNotNull(TEXT("The input holds a local value"), Local))
	{
		TestEqual(TEXT("It is the parameter's value"), Local->Value, Value);
	}
	TestEqual(TEXT("Remove is one undo step"), GEditor->Trans->GetQueueLength(), QueueLength + 1);

	TestTrue(TEXT("Undo"), GEditor->UndoTransaction());
	const TOptional<FNiagaraScriptCallInputValue> Restored = GetInputValue(*Fixture.System, Input);
	TestTrue(TEXT("Undo restores the link"), Restored.IsSet() && Restored->Mode == ENiagaraScriptCallInputValueMode::Linked && Restored->LinkedParameter == UserParameter);
	TestTrue(TEXT("Undo restores the parameter"), Fixture.System->GetExposedParameters().IndexOf(UserParameter) != INDEX_NONE);
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FNiagaraInputDefaultLinkTest, "Niagara.Editor.AssetOperations.Stacks.Inputs.Link.RemovesOverrideForDefaultLink", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FNiagaraInputDefaultLinkTest::RunTest(const FString& Parameters)
{
	FFixture Fixture(*this, FNiagaraTypeDefinition::GetFloatDef());
	if (!Fixture.Initialize())
	{
		return false;
	}

	UNiagaraScriptVariable* Variable = Fixture.Function->GetFunctionScriptSource()->NodeGraph->AddParameter(Fixture.GetInput());
	Variable->DefaultMode = ENiagaraDefaultMode::Binding;
	Variable->DefaultBinding.SetName(FName("System.InputFallback"));
	const FNiagaraVariableBase Fallback(FNiagaraTypeDefinition::GetFloatDef(), FName("System.InputFallback"));
	const FNiagaraScriptCallInputHandle Input = FindInputOf(*Fixture.System, *Fixture.Function, Fixture.GetInput());
	TestFalse(TEXT("Nothing writes the default link"), GetLinkableParameters(*Fixture.System, Input).Contains(Fallback));
	TestTrue(TEXT("Linking the default link"), SetLinkedInputValue(*Fixture.System, Input, Fallback));
	const FNiagaraParameterHandle Aliased = FNiagaraParameterHandle::CreateAliasedModuleParameterHandle(FNiagaraParameterHandle(Fixture.GetInput().GetName()), Fixture.Function);
	TestNull(TEXT("Removes the override"), FNiagaraStackGraphUtilities::GetStackFunctionInputOverridePin(*Fixture.Function, Aliased));
	TestFalse(TEXT("Leaves the input at its default"), CanResetInput(*Fixture.System, Input));
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FNiagaraInputDefaultLinkChainTest, "Niagara.Editor.AssetOperations.Stacks.Inputs.Link.StackResetsWhenPickingChainedDefault", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FNiagaraInputDefaultLinkChainTest::RunTest(const FString& Parameters)
{
	const FNiagaraVariable Chained(FNiagaraTypeDefinition::GetFloatDef(), TEXT("Module.Chained"));
	const FNiagaraVariableBase DeltaTime(FNiagaraTypeDefinition::GetFloatDef(), TEXT("Engine.DeltaTime"));
	UNiagaraScript* Script = FNiagaraEditorTestUtilities::CreateTestModuleScript({ Chained });
	UNiagaraGraph* ScriptGraph = CastChecked<UNiagaraScriptSource>(Script->GetLatestSource())->NodeGraph;
	TArray<UNiagaraNodeParameterMapGet*> Reads;
	ScriptGraph->GetNodesOfClass(Reads);
	auto IsChainedOutput = [](const UEdGraphPin* Pin)
	{
		return Pin->Direction == EGPD_Output && Pin->PinName == TEXT("Module.Chained");
	};

	UEdGraphPin* const* FoundPin = Reads.Num() == 1 ? Reads[0]->Pins.FindByPredicate(IsChainedOutput) : nullptr;
	UEdGraphPin* ChainedPin = FoundPin != nullptr ? *FoundPin : nullptr;
	if (!TestNotNull(TEXT("The module reads its input"), ChainedPin))
	{
		return false;
	}

	// The input's default reads a particle attribute, falling back to the delta time, so a system stack, which has no particles, defaults to the second.
	const UEdGraphSchema_Niagara* Schema = GetDefault<UEdGraphSchema_Niagara>();
	auto CreateRead = [ScriptGraph]()
	{
		FGraphNodeCreator<UNiagaraNodeParameterMapGet> Creator(*ScriptGraph);
		UNiagaraNodeParameterMapGet* Read = Creator.CreateNode();
		Creator.Finalize();
		return Read;
	};

	// The schema links no two pins of one node, so each step of the chain reads from its own node.
	UNiagaraNodeParameterMapGet* FirstRead = CreateRead();
	UNiagaraNodeParameterMapGet* SecondRead = CreateRead();
	const FNiagaraVariable ChainFirst(FNiagaraTypeDefinition::GetFloatDef(), TEXT("Particles.ChainFirst"));
	UEdGraphPin* FirstPin = FirstRead->RequestNewTypedPin(EGPD_Output, ChainFirst.GetType(), ChainFirst.GetName());
	UEdGraphPin* SecondPin = SecondRead->RequestNewTypedPin(EGPD_Output, FNiagaraTypeDefinition::GetFloatDef(), DeltaTime.GetName());
	// A default pin takes a link only when its parameter's default mode is Custom.
	ScriptGraph->AddParameter(Chained)->DefaultMode = ENiagaraDefaultMode::Custom;
	ScriptGraph->AddParameter(ChainFirst)->DefaultMode = ENiagaraDefaultMode::Custom;
	Reads[0]->SynchronizeDefaultPins();
	FirstRead->SynchronizeDefaultPins();
	if (!TestTrue(TEXT("The chain links up"), FirstPin != nullptr && SecondPin != nullptr && Schema->TryCreateConnection(Reads[0]->GetDefaultPin(ChainedPin), FirstPin) && Schema->TryCreateConnection(FirstRead->GetDefaultPin(FirstPin), SecondPin)))
	{
		return false;
	}

	ScriptGraph->NotifyGraphChanged();
	const TStrongObjectPtr<UNiagaraEmitter> Emitter(FNiagaraEditorTestUtilities::CreateEmptyTestEmitter());
	const TStrongObjectPtr<UNiagaraSystem> System(FNiagaraEditorTestUtilities::CreateTestSystemForEmitter(Emitter.Get()));
	TSharedPtr<FNiagaraSystemViewModel> Model;
	GEditor->Trans->Reset(NSLOCTEXT("NiagaraStackAssetOperationsTests", "ChainSystemCreated", "Chain system created"));
	ON_SCOPE_EXIT
	{
		if (Model.IsValid())
		{
			Model->Cleanup();
		}

		System->KillAllActiveCompilations();
		FNiagaraScriptMergeManager::Get()->ClearMergeAdapterCache();
		GEditor->Trans->Reset(NSLOCTEXT("NiagaraStackAssetOperationsTests", "ChainSystemDone", "Chain system test done"));
	};

	Script->Rename(nullptr, System.Get(), REN_DontCreateRedirectors);
	Script->ClearFlags(RF_Transient);
	Script->GetLatestScriptData()->ModuleUsageBitmask = 1 << static_cast<int32>(ENiagaraScriptUsage::SystemSpawnScript);
	System->ScratchPadScripts.Add(Script);
	const FNiagaraVariable Source(FNiagaraTypeDefinition::GetFloatDef(), TEXT("User.ChainSource"));
	System->GetExposedParameters().AddParameter(Source, true, true);
	FAddModuleOptions Options;
	Options.bRequestCompile = false;
	const FNiagaraModuleHandle Module = AddModule(*System, FNiagaraStackHandle::SystemSpawn(), *Script, INDEX_NONE, Options);
	const FNiagaraScriptCallInputHandle Input = Private::MakeInputHandle(Module, Chained);
	if (!TestTrue(TEXT("The module is added"), Module.IsValid()) || !TestTrue(TEXT("Its input reads another parameter"), SetLinkedInputValue(*System, Input, Source)))
	{
		return false;
	}

	FNiagaraSystemViewModelOptions ModelOptions;
	ModelOptions.bCanAutoCompile = false;
	ModelOptions.bCanSimulate = false;
	ModelOptions.bCompileForEdit = false;
	ModelOptions.MessageLogGuid = FGuid::NewGuid();
	Model = MakeShared<FNiagaraSystemViewModel>();
	Model->Initialize(*System, ModelOptions);
	TArray<UNiagaraStackFunctionInput*> StackInputs;
	Model->GetSystemStackViewModel()->GetRootEntry()->GetUnfilteredChildrenOfType(StackInputs, true);
	UNiagaraStackFunctionInput* const* StackInput = StackInputs.FindByPredicate([](const UNiagaraStackFunctionInput* Candidate)
	{
		return Candidate->GetInputParameterHandle().GetName() == FName("Chained");
	});

	if (!TestNotNull(TEXT("The stack shows the input"), StackInput))
	{
		return false;
	}

	TestFalse(TEXT("The first parameter of the chain is not linkable here"), GetLinkableParameters(*System, Input).Contains(FNiagaraVariableBase(FNiagaraTypeDefinition::GetFloatDef(), TEXT("Particles.ChainFirst"))));
	(*StackInput)->SetLinkedParameterValue(DeltaTime);
	UNiagaraNodeFunctionCall* Call = Private::FindScriptCall(*System, Module);
	const FNiagaraParameterHandle Aliased = FNiagaraParameterHandle::CreateAliasedModuleParameterHandle(FNiagaraParameterHandle(Chained.GetName()), Call);
	TestTrue(TEXT("Picking the default the stack resolved removes the override"), Call != nullptr && FNiagaraStackGraphUtilities::GetStackFunctionInputOverridePin(*Call, Aliased) == nullptr);
	TestFalse(TEXT("Leaving the input at its default"), CanResetInput(*System, Input));
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FNiagaraInputDataInterfaceSubclassTest, "Niagara.Editor.AssetOperations.Stacks.Inputs.DataInterface.RefusesSubclassOfInputClass", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FNiagaraInputDataInterfaceSubclassTest::RunTest(const FString& Parameters)
{
	FFixture Fixture(*this, FNiagaraTypeDefinition(UNiagaraDataInterfaceGrid2DCollection::StaticClass()));
	if (!Fixture.Initialize())
	{
		return false;
	}

	const FNiagaraScriptCallInputHandle Input = FindInputOf(*Fixture.System, *Fixture.Function, Fixture.GetInput());
	const int32 QueueLength = GEditor->Trans->GetQueueLength();
	TestFalse(TEXT("A subclass of the input's class is refused"), SetDataInterfaceInputValue(*Fixture.System, Input, *NewObject<UNiagaraDataInterfaceGrid2DCollectionReader>(GetTransientPackage())));
	TestEqual(TEXT("A refusal is no undo step"), GEditor->Trans->GetQueueLength(), QueueLength);
	const TOptional<FNiagaraScriptCallInputValue> Read = GetInputValue(*Fixture.System, Input);
	TestTrue(TEXT("The input keeps its link"), Read.IsSet() && Read->Mode == ENiagaraScriptCallInputValueMode::Linked);
	TestTrue(TEXT("The input's own class is taken"), SetDataInterfaceInputValue(*Fixture.System, Input, *NewObject<UNiagaraDataInterfaceGrid2DCollection>(GetTransientPackage())));
	const TOptional<FNiagaraScriptCallInputValue> Written = GetInputValue(*Fixture.System, Input);
	TestTrue(TEXT("Holding a data interface of exactly that class"), Written.IsSet() && Written->Mode == ENiagaraScriptCallInputValueMode::DataInterface && Written->DataInterface != nullptr && Written->DataInterface->GetClass() == UNiagaraDataInterfaceGrid2DCollection::StaticClass());
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FNiagaraInputResetLinkedOverrideTest, "Niagara.Editor.AssetOperations.Stacks.Inputs.Reset.RemovesLinkedOverride", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FNiagaraInputResetLinkedOverrideTest::RunTest(const FString& Parameters)
{
	FFixture Fixture(*this, FNiagaraTypeDefinition::GetFloatDef());
	if (!Fixture.Initialize())
	{
		return false;
	}

	const FNiagaraVariableBase Input = Fixture.GetInput();
	UNiagaraScript* Script = Fixture.System->GetSystemSpawnScript();
	const FNiagaraVariable RapidParameter = GetRapidParameter(*Fixture.Function, Input, *Script);
	TestTrue(TEXT("A linked input with a local default can reset"), CanResetInput(*Fixture.System, FindInputOf(*Fixture.System, *Fixture.Function, Input)));
	TestTrue(TEXT("Reset succeeds"), ResetInput(*Fixture.System, FindInputOf(*Fixture.System, *Fixture.Function, Input)));
	const FNiagaraParameterHandle Aliased = FNiagaraParameterHandle::CreateAliasedModuleParameterHandle(FNiagaraParameterHandle(Input.GetName()), Fixture.Function);
	TestNull(TEXT("Reset removes the linked override"), FNiagaraStackGraphUtilities::GetStackFunctionInputOverridePin(*Fixture.Function, Aliased));
	TestNotEqual(TEXT("Reset stores a rapid iteration parameter"), Script->RapidIterationParameters.IndexOf(RapidParameter), static_cast<int32>(INDEX_NONE));
	TestEqual(TEXT("Reset stores the script default"), Script->RapidIterationParameters.GetParameterValue<FNiagaraFloat>(RapidParameter).Value, 0.0f);
	TestFalse(TEXT("An input at its default cannot reset"), CanResetInput(*Fixture.System, FindInputOf(*Fixture.System, *Fixture.Function, Input)));
	TestFalse(TEXT("Resetting an input at its default changes nothing"), ResetInput(*Fixture.System, FindInputOf(*Fixture.System, *Fixture.Function, Input)));
	TestTrue(TEXT("Reset is undoable"), GEditor->UndoTransaction());
	UEdGraphPin* Restored = Fixture.Override.Get();
	TestTrue(TEXT("Undo restores the linked input"), Restored != nullptr && Restored->LinkedTo.Num() == 1);
	TestTrue(TEXT("The restored input can reset again"), CanResetInput(*Fixture.System, FindInputOf(*Fixture.System, *Fixture.Function, Input)));
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FNiagaraInputResetLocalValueTest, "Niagara.Editor.AssetOperations.Stacks.Inputs.Reset.RestoresLocalDefault", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FNiagaraInputResetLocalValueTest::RunTest(const FString& Parameters)
{
	FFixture Fixture(*this, FNiagaraTypeDefinition::GetFloatDef());
	if (!Fixture.Initialize())
	{
		return false;
	}

	const FNiagaraVariableBase Input = Fixture.GetInput();
	UNiagaraScript* Script = Fixture.System->GetSystemSpawnScript();
	const FNiagaraVariable RapidParameter = GetRapidParameter(*Fixture.Function, Input, *Script);
	const FNiagaraFloat Value(13.0f);
	TestTrue(TEXT("Local value is set"), SetLocalInputValue(*Fixture.System, FindInputOf(*Fixture.System, *Fixture.Function, Input), FConstStructView::Make(Value)));
	TestTrue(TEXT("An edited local input can reset"), CanResetInput(*Fixture.System, FindInputOf(*Fixture.System, *Fixture.Function, Input)));
	TestTrue(TEXT("Reset succeeds"), ResetInput(*Fixture.System, FindInputOf(*Fixture.System, *Fixture.Function, Input)));
	TestNotEqual(TEXT("Reset keeps the rapid iteration parameter"), Script->RapidIterationParameters.IndexOf(RapidParameter), static_cast<int32>(INDEX_NONE));
	TestEqual(TEXT("Reset stores the script default"), Script->RapidIterationParameters.GetParameterValue<FNiagaraFloat>(RapidParameter).Value, 0.0f);
	TestFalse(TEXT("The reset input cannot reset"), CanResetInput(*Fixture.System, FindInputOf(*Fixture.System, *Fixture.Function, Input)));
	Fixture.InitializeModel();
	UNiagaraStackFunctionInput* StackInput = Fixture.FindStackInput();
	if (TestNotNull(TEXT("Reset input is visible through the stack"), StackInput))
	{
		TestFalse(TEXT("The stack agrees the input is at its default"), StackInput->CanReset());
	}

	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FNiagaraInputResetBindingDefaultTest, "Niagara.Editor.AssetOperations.Stacks.Inputs.Reset.RestoresBoundDefault", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FNiagaraInputResetBindingDefaultTest::RunTest(const FString& Parameters)
{
	FFixture Fixture(*this, FNiagaraTypeDefinition::GetIntDef());
	if (!Fixture.Initialize())
	{
		return false;
	}

	const FNiagaraVariableBase Input = Fixture.GetInput();
	UNiagaraScriptVariable* Variable = Fixture.Function->GetFunctionScriptSource()->NodeGraph->AddParameter(Input);
	Variable->DefaultMode = ENiagaraDefaultMode::Binding;
	Variable->DefaultBinding.SetName(FName("System.InputFallback"));
	const FNiagaraInt32 Value(7);
	TestTrue(TEXT("Local value is set over the bound default"), SetLocalInputValue(*Fixture.System, FindInputOf(*Fixture.System, *Fixture.Function, Input), FConstStructView::Make(Value)));
	const FNiagaraParameterHandle Aliased = FNiagaraParameterHandle::CreateAliasedModuleParameterHandle(FNiagaraParameterHandle(Input.GetName()), Fixture.Function);
	TestNotNull(TEXT("The local value is held by an override"), FNiagaraStackGraphUtilities::GetStackFunctionInputOverridePin(*Fixture.Function, Aliased));
	TestTrue(TEXT("A local value over a bound default can reset"), CanResetInput(*Fixture.System, FindInputOf(*Fixture.System, *Fixture.Function, Input)));
	TestTrue(TEXT("Reset succeeds"), ResetInput(*Fixture.System, FindInputOf(*Fixture.System, *Fixture.Function, Input)));
	TestNull(TEXT("Reset removes the override so the binding applies"), FNiagaraStackGraphUtilities::GetStackFunctionInputOverridePin(*Fixture.Function, Aliased));
	TestFalse(TEXT("The reset input cannot reset"), CanResetInput(*Fixture.System, FindInputOf(*Fixture.System, *Fixture.Function, Input)));
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FNiagaraInputValueChangedBroadcastTest, "Niagara.Editor.AssetOperations.Stacks.Inputs.Changed.BroadcastsOncePerChange", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FNiagaraInputValueChangedBroadcastTest::RunTest(const FString& Parameters)
{
	FFixture Fixture(*this, FNiagaraTypeDefinition::GetFloatDef());
	if (!Fixture.Initialize())
	{
		return false;
	}

	const FNiagaraVariableBase Input = Fixture.GetInput();
	int32 Broadcasts = 0;
	const FDelegateHandle Handle = OnInputValueChanged().AddLambda([this, &Fixture, &Input, &Broadcasts](UNiagaraSystem& ChangedSystem, const FNiagaraScriptCallInputHandle& Changed)
	{
		++Broadcasts;
		TestTrue(TEXT("The broadcast names the system, the call and the input"), &ChangedSystem == Fixture.System.Get() && Changed == FindInputOf(*Fixture.System, *Fixture.Function, Input));
	});
	ON_SCOPE_EXIT
	{
		OnInputValueChanged().Remove(Handle);
	};

	const FNiagaraFloat Value(13.0f);
	TestTrue(TEXT("Local value is set"), SetLocalInputValue(*Fixture.System, FindInputOf(*Fixture.System, *Fixture.Function, Input), FConstStructView::Make(Value)));
	TestEqual(TEXT("Setting a local value broadcasts once"), Broadcasts, 1);
	TestTrue(TEXT("Reset succeeds"), ResetInput(*Fixture.System, FindInputOf(*Fixture.System, *Fixture.Function, Input)));
	TestEqual(TEXT("Resetting broadcasts once"), Broadcasts, 2);
	TestFalse(TEXT("An input at its default does not reset"), ResetInput(*Fixture.System, FindInputOf(*Fixture.System, *Fixture.Function, Input)));
	const FNiagaraVariableBase Undeclared(FNiagaraTypeDefinition::GetFloatDef(), FName("Module.NotAnInput"));
	TestFalse(TEXT("An undeclared input is refused"), SetLocalInputValue(*Fixture.System, Private::MakeInputHandle(Private::MakeScriptCallHandle(*Fixture.System, *Fixture.Function), Undeclared), FConstStructView::Make(Value)));
	TestEqual(TEXT("A refused change does not broadcast"), Broadcasts, 2);
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FNiagaraInputValueRapidIterationTest, "Niagara.Editor.AssetOperations.Stacks.Inputs.Value.ReadsLinkThenRapidIterationValue", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FNiagaraInputValueRapidIterationTest::RunTest(const FString& Parameters)
{
	FFixture Fixture(*this, FNiagaraTypeDefinition::GetFloatDef());
	if (!Fixture.Initialize())
	{
		return false;
	}

	const FNiagaraScriptCallInputHandle Input = FindInputOf(*Fixture.System, *Fixture.Function, Fixture.GetInput());
	const TOptional<FNiagaraScriptCallInputValue> Linked = GetInputValue(*Fixture.System, Input);
	if (TestTrue(TEXT("An input reading a parameter has a value"), Linked.IsSet()))
	{
		TestTrue(TEXT("It is linked"), Linked->Mode == ENiagaraScriptCallInputValueMode::Linked);
		TestEqual(TEXT("It names the parameter it reads"), Linked->LinkedParameter.GetName(), FName("User.InputSource"));
	}

	const FNiagaraFloat Value(13.0f);
	TestTrue(TEXT("Local value is set"), SetLocalInputValue(*Fixture.System, Input, FConstStructView::Make(Value)));
	const TOptional<FNiagaraScriptCallInputValue> Local = GetInputValue(*Fixture.System, Input);
	if (TestTrue(TEXT("A rapid iteration input reads as local"), Local.IsSet() && Local->Mode == ENiagaraScriptCallInputValueMode::Local))
	{
		TestEqual(TEXT("It reads the value that was set"), Local->LocalValue.Get<FNiagaraFloat>().Value, Value.Value);
	}

	Fixture.InitializeModel();
	const FNiagaraFloat Edited(17.0f);
	TestTrue(TEXT("Local value is set with a view open"), SetLocalInputValue(*Fixture.System, Input, FConstStructView::Make(Edited)));
	const TOptional<FNiagaraScriptCallInputValue> Reread = GetInputValue(*Fixture.System, Input);
	UNiagaraStackFunctionInput* StackInput = Fixture.FindStackInput();
	if (TestTrue(TEXT("An input edited with a view open reads as local"), Reread.IsSet() && Reread->Mode == ENiagaraScriptCallInputValueMode::Local) && TestNotNull(TEXT("The input is visible through the stack"), StackInput) && TestTrue(TEXT("The stack shows a local value"), StackInput->GetValueMode() == UNiagaraStackFunctionInput::EValueMode::Local))
	{
		TestEqual(TEXT("It reads the edited value"), Reread->LocalValue.Get<FNiagaraFloat>().Value, Edited.Value);
		TestEqual(TEXT("The stack shows the value the operation reads"), StackInput->GetLocalValueStruct().Get<FNiagaraFloat>().Value, Reread->LocalValue.Get<FNiagaraFloat>().Value);
	}

	TestTrue(TEXT("Reset succeeds"), ResetInput(*Fixture.System, Input));
	const TOptional<FNiagaraScriptCallInputValue> Default = GetInputValue(*Fixture.System, Input);
	if (TestTrue(TEXT("A reset input reads as local"), Default.IsSet() && Default->Mode == ENiagaraScriptCallInputValueMode::Local))
	{
		TestEqual(TEXT("It reads the script default"), Default->LocalValue.Get<FNiagaraFloat>().Value, 0.0f);
	}

	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FNiagaraInputValueOverrideTest, "Niagara.Editor.AssetOperations.Stacks.Inputs.Value.ReadsOverrideOverBoundDefault", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FNiagaraInputValueOverrideTest::RunTest(const FString& Parameters)
{
	FFixture Fixture(*this, FNiagaraTypeDefinition::GetIntDef());
	if (!Fixture.Initialize())
	{
		return false;
	}

	UNiagaraScriptVariable* Variable = Fixture.Function->GetFunctionScriptSource()->NodeGraph->AddParameter(Fixture.GetInput());
	Variable->DefaultMode = ENiagaraDefaultMode::Binding;
	Variable->DefaultBinding.SetName(FName("System.InputFallback"));
	const FNiagaraScriptCallInputHandle Input = FindInputOf(*Fixture.System, *Fixture.Function, Fixture.GetInput());
	const FNiagaraInt32 Value(7);
	TestTrue(TEXT("Local value is set over the bound default"), SetLocalInputValue(*Fixture.System, Input, FConstStructView::Make(Value)));
	const TOptional<FNiagaraScriptCallInputValue> Local = GetInputValue(*Fixture.System, Input);
	if (TestTrue(TEXT("An override holding a value reads as local"), Local.IsSet() && Local->Mode == ENiagaraScriptCallInputValueMode::Local))
	{
		TestEqual(TEXT("It reads the value that was set"), Local->LocalValue.Get<FNiagaraInt32>().Value, Value.Value);
	}

	Fixture.InitializeModel();
	UNiagaraStackFunctionInput* StackInput = Fixture.FindStackInput();
	if (TestNotNull(TEXT("The input is visible through the stack"), StackInput) && TestTrue(TEXT("The stack shows a local value"), StackInput->GetValueMode() == UNiagaraStackFunctionInput::EValueMode::Local))
	{
		TestEqual(TEXT("The stack shows the value the operation reads"), StackInput->GetLocalValueStruct().Get<FNiagaraInt32>().Value, Value.Value);
	}

	// An override left behind when its input changed type holds bytes of the old type.
	UEdGraphPin* OverridePin = FNiagaraStackGraphUtilities::GetStackFunctionInputOverridePin(*Fixture.Function, FNiagaraParameterHandle::CreateAliasedModuleParameterHandle(FNiagaraParameterHandle(Fixture.GetInput().GetName()), Fixture.Function));
	if (TestNotNull(TEXT("The local value is held by an override"), OverridePin))
	{
		const FEdGraphPinType IntPinType = OverridePin->PinType;
		OverridePin->PinType = UEdGraphSchema_Niagara::TypeDefinitionToPinType(FNiagaraTypeDefinition::GetVec3Def());
		const TOptional<FNiagaraScriptCallInputValue> Mismatched = GetInputValue(*Fixture.System, Input);
		TestTrue(TEXT("An override of another type than its input reads as unsupported"), Mismatched.IsSet() && Mismatched->Mode == ENiagaraScriptCallInputValueMode::Unsupported && !Mismatched->LocalValue.IsValid());
		TestTrue(TEXT("An unsupported override can reset"), CanResetInput(*Fixture.System, Input));
		OverridePin->PinType = UEdGraphSchema_Niagara::TypeDefinitionToPinType(FNiagaraTypeDefinition::GetFloatDef());
		const TOptional<FNiagaraScriptCallInputValue> SameSize = GetInputValue(*Fixture.System, Input);
		TestTrue(TEXT("An override of another type with the same size reads as unsupported too"), SameSize.IsSet() && SameSize->Mode == ENiagaraScriptCallInputValueMode::Unsupported && !SameSize->LocalValue.IsValid());
		OverridePin->PinType = IntPinType;
	}

	TestTrue(TEXT("Reset succeeds"), ResetInput(*Fixture.System, Input));
	const TOptional<FNiagaraScriptCallInputValue> Default = GetInputValue(*Fixture.System, Input);
	if (TestTrue(TEXT("A reset input reads its bound default as a link"), Default.IsSet() && Default->Mode == ENiagaraScriptCallInputValueMode::Linked))
	{
		TestEqual(TEXT("It names the parameter the default binds"), Default->LinkedParameter.GetName(), FName("System.InputFallback"));
	}

	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FNiagaraInputValueUnsupportedTest, "Niagara.Editor.AssetOperations.Stacks.Inputs.Value.ResetsUnsupportedOverrideOnlyOverUnsupportedDefault", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FNiagaraInputValueUnsupportedTest::RunTest(const FString& Parameters)
{
	FFixture Fixture(*this, FNiagaraTypeDefinition::GetFloatDef());
	if (!Fixture.Initialize())
	{
		return false;
	}

	const FNiagaraScriptCallInputHandle Input = FindInputOf(*Fixture.System, *Fixture.Function, Fixture.GetInput());
	TestTrue(TEXT("The linked override is removed"), ResetInput(*Fixture.System, Input));
	UEdGraphPin* DefaultPin = Fixture.Function->FindParameterMapDefaultValuePin(Input.GetName(), ENiagaraScriptUsage::SystemSpawnScript, FCompileConstantResolver(Fixture.System.Get(), ENiagaraScriptUsage::SystemSpawnScript));
	if (!TestNotNull(TEXT("The called script declares a default"), DefaultPin))
	{
		return false;
	}

	// A default wired to a node that reads no parameter is computed by the script, with no value to report.
	FGraphNodeCreator<UNiagaraNodeInput> Creator(*DefaultPin->GetOwningNode()->GetGraph());
	UNiagaraNodeInput* Source = Creator.CreateNode();
	Source->Input = FNiagaraVariable(FNiagaraTypeDefinition::GetFloatDef(), FName("Computed"));
	Source->Usage = ENiagaraInputNodeUsage::Parameter;
	Creator.Finalize();
	Source->GetOutputPin(0)->MakeLinkTo(DefaultPin);

	const TOptional<FNiagaraScriptCallInputValue> Default = GetInputValue(*Fixture.System, Input);
	TestTrue(TEXT("A computed default reads as unsupported"), Default.IsSet() && Default->Mode == ENiagaraScriptCallInputValueMode::Unsupported && !Default->LocalValue.IsValid());
	TestFalse(TEXT("An input at an unsupported default cannot reset"), CanResetInput(*Fixture.System, Input));

	TestTrue(TEXT("A local value is set over it"), SetLocalInputValue(*Fixture.System, Input, FConstStructView::Make(FNiagaraFloat(13.0f))));
	const TOptional<FNiagaraScriptCallInputValue> Local = GetInputValue(*Fixture.System, Input);
	TestTrue(TEXT("The value set reads as local"), Local.IsSet() && Local->Mode == ENiagaraScriptCallInputValueMode::Local);
	UEdGraphPin* OverridePin = FNiagaraStackGraphUtilities::GetStackFunctionInputOverridePin(*Fixture.Function, FNiagaraParameterHandle::CreateAliasedModuleParameterHandle(FNiagaraParameterHandle(Input.GetName()), Fixture.Function));
	if (!TestNotNull(TEXT("The local value is held by an override"), OverridePin))
	{
		return false;
	}

	OverridePin->PinType = UEdGraphSchema_Niagara::TypeDefinitionToPinType(FNiagaraTypeDefinition::GetVec3Def());
	const TOptional<FNiagaraScriptCallInputValue> Stale = GetInputValue(*Fixture.System, Input);
	TestTrue(TEXT("An override of another type reads as unsupported, as the default does"), Stale.IsSet() && Stale->Mode == ENiagaraScriptCallInputValueMode::Unsupported);
	TestTrue(TEXT("The unsupported override can still reset"), CanResetInput(*Fixture.System, Input));
	TestTrue(TEXT("Resetting removes it"), ResetInput(*Fixture.System, Input));
	TestNull(TEXT("No override is left"), FNiagaraStackGraphUtilities::GetStackFunctionInputOverridePin(*Fixture.Function, FNiagaraParameterHandle::CreateAliasedModuleParameterHandle(FNiagaraParameterHandle(Input.GetName()), Fixture.Function)));
	TestFalse(TEXT("Back at the unsupported default, nothing resets"), CanResetInput(*Fixture.System, Input));
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FNiagaraInputValueRetypedOverrideTest, "Niagara.Editor.AssetOperations.Stacks.Inputs.Value.ReplacesOverrideOfAnotherType", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FNiagaraInputValueRetypedOverrideTest::RunTest(const FString& Parameters)
{
	// A bool is held by an override pin, not a rapid iteration parameter.
	FFixture Fixture(*this, FNiagaraTypeDefinition::GetBoolDef());
	if (!Fixture.Initialize())
	{
		return false;
	}

	const FNiagaraScriptCallInputHandle Input = FindInputOf(*Fixture.System, *Fixture.Function, Fixture.GetInput());
	const FNiagaraParameterHandle Aliased = FNiagaraParameterHandle::CreateAliasedModuleParameterHandle(FNiagaraParameterHandle(Input.GetName()), Fixture.Function);
	const FEdGraphPinType IntPinType = UEdGraphSchema_Niagara::TypeDefinitionToPinType(FNiagaraTypeDefinition::GetIntDef());
	TestTrue(TEXT("A local value is set"), SetLocalInputValue(*Fixture.System, Input, FConstStructView::Make(FNiagaraBool(true))));
	UEdGraphPin* OverridePin = FNiagaraStackGraphUtilities::GetStackFunctionInputOverridePin(*Fixture.Function, Aliased);
	if (!TestNotNull(TEXT("The local value is held by an override"), OverridePin))
	{
		return false;
	}

	OverridePin->PinType = IntPinType;
	TestTrue(TEXT("An override of another type can reset"), CanResetInput(*Fixture.System, Input));
	TestTrue(TEXT("Reset succeeds"), ResetInput(*Fixture.System, Input));
	const TOptional<FNiagaraScriptCallInputValue> Reset = GetInputValue(*Fixture.System, Input);
	TestTrue(TEXT("The reset input reads its local default"), Reset.IsSet() && Reset->Mode == ENiagaraScriptCallInputValueMode::Local);
	TestFalse(TEXT("The reset input cannot reset again"), CanResetInput(*Fixture.System, Input));

	OverridePin = FNiagaraStackGraphUtilities::GetStackFunctionInputOverridePin(*Fixture.Function, Aliased);
	if (TestNotNull(TEXT("The reset value is held by an override"), OverridePin))
	{
		OverridePin->PinType = IntPinType;
	}

	TestTrue(TEXT("A local value is set over an override of another type"), SetLocalInputValue(*Fixture.System, Input, FConstStructView::Make(FNiagaraBool(true))));
	const TOptional<FNiagaraScriptCallInputValue> Local = GetInputValue(*Fixture.System, Input);
	if (TestTrue(TEXT("The value set reads as local"), Local.IsSet() && Local->Mode == ENiagaraScriptCallInputValueMode::Local))
	{
		TestTrue(TEXT("It reads the value that was set"), Local->LocalValue.Get<FNiagaraBool>().GetValue());
	}

	OverridePin = FNiagaraStackGraphUtilities::GetStackFunctionInputOverridePin(*Fixture.Function, Aliased);
	TestTrue(TEXT("The override has the input's type"), OverridePin != nullptr && UEdGraphSchema_Niagara::PinToTypeDefinition(OverridePin) == FNiagaraTypeDefinition::GetBoolDef());
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FNiagaraInputValueRetypedDefaultTest, "Niagara.Editor.AssetOperations.Stacks.Inputs.Value.ReadsDefaultOfAnotherTypeAsUnsupported", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FNiagaraInputValueRetypedDefaultTest::RunTest(const FString& Parameters)
{
	FFixture Fixture(*this, FNiagaraTypeDefinition::GetFloatDef());
	if (!Fixture.Initialize())
	{
		return false;
	}

	const FNiagaraScriptCallInputHandle Input = FindInputOf(*Fixture.System, *Fixture.Function, Fixture.GetInput());
	TestTrue(TEXT("The linked override is removed"), ResetInput(*Fixture.System, Input));
	UEdGraphPin* DefaultPin = Fixture.Function->FindParameterMapDefaultValuePin(Input.GetName(), ENiagaraScriptUsage::SystemSpawnScript, FCompileConstantResolver(Fixture.System.Get(), ENiagaraScriptUsage::SystemSpawnScript));
	if (!TestNotNull(TEXT("The called script declares a default"), DefaultPin))
	{
		return false;
	}

	// An int has a float's size, so only the type tells its bytes apart.
	DefaultPin->PinType = UEdGraphSchema_Niagara::TypeDefinitionToPinType(FNiagaraTypeDefinition::GetIntDef());
	const TOptional<FNiagaraScriptCallInputValue> Default = GetInputValue(*Fixture.System, Input);
	TestTrue(TEXT("A default of another type reads as unsupported"), Default.IsSet() && Default->Mode == ENiagaraScriptCallInputValueMode::Unsupported && !Default->LocalValue.IsValid());
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FNiagaraInputValueObjectTest, "Niagara.Editor.AssetOperations.Stacks.Inputs.Value.ReadsAssignedObject", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FNiagaraInputValueObjectTest::RunTest(const FString& Parameters)
{
	FFixture Fixture(*this, FNiagaraTypeDefinition(UMaterialInterface::StaticClass()));
	if (!Fixture.Initialize())
	{
		return false;
	}

	const FNiagaraScriptCallInputHandle Input = FindInputOf(*Fixture.System, *Fixture.Function, Fixture.GetInput());
	UMaterialInterface* Material = UMaterial::GetDefaultMaterial(MD_Surface);
	TestTrue(TEXT("An object is assigned"), SetObjectInputValue(*Fixture.System, Input, Material));
	const TOptional<FNiagaraScriptCallInputValue> Assigned = GetInputValue(*Fixture.System, Input);
	TestTrue(TEXT("An object input reads the object it was assigned"), Assigned.IsSet() && Assigned->Mode == ENiagaraScriptCallInputValueMode::Object && Assigned->Object == Material);
	TestTrue(TEXT("The object is cleared"), SetObjectInputValue(*Fixture.System, Input, nullptr));
	const TOptional<FNiagaraScriptCallInputValue> Cleared = GetInputValue(*Fixture.System, Input);
	TestTrue(TEXT("A cleared object input reads no object"), Cleared.IsSet() && Cleared->Mode == ENiagaraScriptCallInputValueMode::Object && Cleared->Object == nullptr);
	return !HasAnyErrors();
}

	/** A system whose emitter calls the Scale Color module in its particle update script, placed without its inputs' defaults applied. */
	struct FScaleColorFixture
	{
		explicit FScaleColorFixture(FAutomationTestBase& Test)
		{
			UNiagaraScript* ScaleColor = LoadObject<UNiagaraScript>(nullptr, TEXT("/Niagara/Modules/Update/Color/ScaleColor.ScaleColor"));
			if (!Test.TestNotNull(TEXT("The Scale Color module loads"), ScaleColor))
			{
				return;
			}

			Emitter.Reset(FNiagaraEditorTestUtilities::CreateEmptyTestEmitter());
			UNiagaraGraph* EmitterGraph = CastChecked<UNiagaraScriptSource>(Emitter->GetLatestEmitterData()->GraphSource)->NodeGraph;
			const UNiagaraNodeFunctionCall* AddedModule = FNiagaraStackGraphUtilities::AddScriptModuleToStack(ScaleColor, *EmitterGraph->FindOutputNode(ENiagaraScriptUsage::ParticleUpdateScript));
			if (!Test.TestNotNull(TEXT("The emitter has the module"), AddedModule))
			{
				return;
			}

			System.Reset(FNiagaraEditorTestUtilities::CreateTestSystemForEmitter(Emitter.Get()));
			TArray<UNiagaraNodeFunctionCall*> Calls;
			CastChecked<UNiagaraScriptSource>(System->GetEmitterHandle(0).GetEmitterData()->GraphSource)->NodeGraph->GetNodesOfClass(Calls);
			UNiagaraNodeFunctionCall* const* FoundModule = Calls.FindByPredicate([AddedModule](const UNiagaraNodeFunctionCall* Call)
			{
				return Call->NodeGuid == AddedModule->NodeGuid;
			});
			if (Test.TestNotNull(TEXT("The system's emitter has the module"), FoundModule))
			{
				Module = *FoundModule;
			}
		}

		~FScaleColorFixture()
		{
			if (System.IsValid())
			{
				System->KillAllActiveCompilations();
				FNiagaraScriptMergeManager::Get()->ClearMergeAdapterCache();
			}
		}

		/** The handle the module lists for the input of that name, invalid when it lists none. */
		FNiagaraScriptCallInputHandle FindInput(FName Name) const
		{
			const TArray<FNiagaraScriptCallInputHandle> Inputs = GetInputs(*System, Private::MakeScriptCallHandle(*System, *Module));
			const FNiagaraScriptCallInputHandle* Found = Inputs.FindByPredicate([Name](const FNiagaraScriptCallInputHandle& Candidate)
			{
				return Candidate.GetName() == Name;
			});
			return Found != nullptr ? *Found : FNiagaraScriptCallInputHandle();
		}

		UNiagaraScript* GetParticleUpdateScript() const
		{
			return System->GetEmitterHandle(0).GetEmitterData()->UpdateScriptProps.Script;
		}

		FNiagaraEditorTestUtilities::FScopedTestTransactionBuffer Transactions;
		TStrongObjectPtr<UNiagaraEmitter> Emitter;
		TStrongObjectPtr<UNiagaraSystem> System;
		UNiagaraNodeFunctionCall* Module = nullptr;
	};

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FNiagaraInputValueStaticSwitchTest, "Niagara.Editor.AssetOperations.Stacks.Inputs.Value.SetsAndReadsStaticSwitch", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FNiagaraInputValueStaticSwitchTest::RunTest(const FString& Parameters)
{
	FScaleColorFixture Fixture(*this);
	if (Fixture.Module == nullptr)
	{
		return false;
	}

	UNiagaraSystem* System = Fixture.System.Get();
	const FNiagaraScriptCallInputHandle ScaleMode = Fixture.FindInput(FName("Scale Mode"));
	if (!TestTrue(TEXT("The module lists its scale mode switch as an input"), ScaleMode.IsValid()))
	{
		return false;
	}

	const TOptional<FNiagaraScriptCallInputValue> Initial = GetInputValue(*System, ScaleMode);
	if (!TestTrue(TEXT("A static switch reads as local"), Initial.IsSet() && Initial->Mode == ENiagaraScriptCallInputValueMode::Local))
	{
		return false;
	}

	TestFalse(TEXT("A switch at its default cannot reset"), CanResetInput(*System, ScaleMode));
	const int32 DefaultMode = Initial->LocalValue.Get<FNiagaraInt32>().Value;
	// The curve mode, or another of its scale modes when the curve mode is the default.
	const FNiagaraInt32 Changed(DefaultMode == 2 ? 1 : 2);
	TestTrue(TEXT("The switch is set"), SetLocalInputValue(*System, ScaleMode, FConstStructView::Make(Changed)));
	const TOptional<FNiagaraScriptCallInputValue> Switched = GetInputValue(*System, ScaleMode);
	if (TestTrue(TEXT("The set switch reads as local"), Switched.IsSet() && Switched->Mode == ENiagaraScriptCallInputValueMode::Local))
	{
		TestEqual(TEXT("The switch reads the mode that was set"), Switched->LocalValue.Get<FNiagaraInt32>().Value, Changed.Value);
	}

	TestTrue(TEXT("A changed switch can reset"), CanResetInput(*System, ScaleMode));
	TestTrue(TEXT("The switch resets"), ResetInput(*System, ScaleMode));
	const TOptional<FNiagaraScriptCallInputValue> Reset = GetInputValue(*System, ScaleMode);
	if (TestTrue(TEXT("The reset switch reads as local"), Reset.IsSet() && Reset->Mode == ENiagaraScriptCallInputValueMode::Local))
	{
		TestEqual(TEXT("The reset switch reads its default mode"), Reset->LocalValue.Get<FNiagaraInt32>().Value, DefaultMode);
	}

	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FNiagaraInputValueCulledInputTest, "Niagara.Editor.AssetOperations.Stacks.Inputs.Value.ReadsAndSetsInputCulledBySwitch", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FNiagaraInputValueCulledInputTest::RunTest(const FString& Parameters)
{
	FScaleColorFixture Fixture(*this);
	if (Fixture.Module == nullptr)
	{
		return false;
	}

	UNiagaraSystem* System = Fixture.System.Get();
	UNiagaraNodeFunctionCall& Module = *Fixture.Module;
	const FNiagaraScriptCallInputHandle ScaleMode = Fixture.FindInput(FName("Scale Mode"));
	const FNiagaraScriptCallInputHandle ScaleAlpha = Fixture.FindInput(FName("Module.Scale Alpha"));
	const FNiagaraScriptCallInputHandle ScaleRGBA = Fixture.FindInput(FName("Module.Scale RGBA"));
	if (!TestTrue(TEXT("The module lists its scale mode switch"), ScaleMode.IsValid()) || !TestTrue(TEXT("The module lists its alpha scale"), ScaleAlpha.IsValid()) || !TestTrue(TEXT("The module lists its RGBA scale"), ScaleRGBA.IsValid()))
	{
		return false;
	}

	const auto FindDefaultPin = [System, &Module](const FNiagaraScriptCallInputHandle& Input, bool bIncludeBranchesCulledBySwitch)
	{
		const FCompileConstantResolver ConstantResolver(System->GetEmitterHandle(0).GetInstance(), ENiagaraScriptUsage::ParticleUpdateScript);
		return Module.FindParameterMapDefaultValuePin(Input.GetName(), ENiagaraScriptUsage::ParticleUpdateScript, ConstantResolver, bIncludeBranchesCulledBySwitch);
	};

	const TOptional<FNiagaraScriptCallInputValue> ModeValue = GetInputValue(*System, ScaleMode);
	const TOptional<FNiagaraScriptCallInputValue> Shown = GetInputValue(*System, ScaleAlpha);
	if (!TestTrue(TEXT("The switch reads as local"), ModeValue.IsSet() && ModeValue->Mode == ENiagaraScriptCallInputValueMode::Local))
	{
		return false;
	}

	if (!TestNotNull(TEXT("The default scale mode reads the alpha scale"), FindDefaultPin(ScaleAlpha, false)))
	{
		return false;
	}

	if (!TestTrue(TEXT("The shown alpha scale reads as local"), Shown.IsSet() && Shown->Mode == ENiagaraScriptCallInputValueMode::Local))
	{
		return false;
	}

	TestNull(TEXT("No branch the default scale mode selects reads the RGBA scale"), FindDefaultPin(ScaleRGBA, false));
	const TOptional<FNiagaraScriptCallInputValue> NeverShown = GetInputValue(*System, ScaleRGBA);
	TestTrue(TEXT("An input culled since the module was placed reads its default"), NeverShown.IsSet() && NeverShown->Mode == ENiagaraScriptCallInputValueMode::Local);
	TestFalse(TEXT("An input culled since the module was placed cannot reset"), CanResetInput(*System, ScaleRGBA));

	const FNiagaraInt32 ShowingMode = ModeValue->LocalValue.Get<FNiagaraInt32>();
	const float DefaultAlpha = Shown->LocalValue.Get<FNiagaraFloat>().Value;
	// RGBA Together, which reads neither the RGB nor the alpha scale.
	const FNiagaraInt32 CullingMode(1);
	if (!TestTrue(TEXT("The switch is set to cull the alpha scale"), SetLocalInputValue(*System, ScaleMode, FConstStructView::Make(CullingMode))))
	{
		return false;
	}

	if (!TestNull(TEXT("No selected branch reads the culled alpha scale"), FindDefaultPin(ScaleAlpha, false)) || !TestNotNull(TEXT("A culled branch gives the culled alpha scale its default"), FindDefaultPin(ScaleAlpha, true)))
	{
		return false;
	}

	const TOptional<FNiagaraScriptCallInputValue> Culled = GetInputValue(*System, ScaleAlpha);
	if (TestTrue(TEXT("The culled alpha scale reads as local"), Culled.IsSet() && Culled->Mode == ENiagaraScriptCallInputValueMode::Local))
	{
		TestEqual(TEXT("The culled alpha scale reads its default"), Culled->LocalValue.Get<FNiagaraFloat>().Value, DefaultAlpha);
	}

	TestFalse(TEXT("A culled input at its default cannot reset"), CanResetInput(*System, ScaleAlpha));
	const FNiagaraFloat Changed(DefaultAlpha + 0.5f);
	TestTrue(TEXT("The culled alpha scale is set"), SetLocalInputValue(*System, ScaleAlpha, FConstStructView::Make(Changed)));
	const FNiagaraParameterHandle AliasedHandle = FNiagaraParameterHandle::CreateAliasedModuleParameterHandle(FNiagaraParameterHandle(ScaleAlpha.GetName()), &Module);
	TestNull(TEXT("The culled alpha scale is stored without an override"), FNiagaraStackGraphUtilities::GetStackFunctionInputOverridePin(Module, AliasedHandle));
	const TOptional<FNiagaraScriptCallInputValue> SetCulled = GetInputValue(*System, ScaleAlpha);
	if (TestTrue(TEXT("The set culled alpha scale reads as local"), SetCulled.IsSet() && SetCulled->Mode == ENiagaraScriptCallInputValueMode::Local))
	{
		TestEqual(TEXT("The culled alpha scale reads the value that was set"), SetCulled->LocalValue.Get<FNiagaraFloat>().Value, Changed.Value);
	}

	TestTrue(TEXT("A changed culled input can reset"), CanResetInput(*System, ScaleAlpha));
	TestTrue(TEXT("The switch is set to show the alpha scale"), SetLocalInputValue(*System, ScaleMode, FConstStructView::Make(ShowingMode)));
	const TOptional<FNiagaraScriptCallInputValue> ShownAgain = GetInputValue(*System, ScaleAlpha);
	if (TestTrue(TEXT("The shown alpha scale still reads as local"), ShownAgain.IsSet() && ShownAgain->Mode == ENiagaraScriptCallInputValueMode::Local))
	{
		TestEqual(TEXT("The value set while culled is kept when shown"), ShownAgain->LocalValue.Get<FNiagaraFloat>().Value, Changed.Value);
	}

	TestTrue(TEXT("The switch culls the alpha scale again"), SetLocalInputValue(*System, ScaleMode, FConstStructView::Make(CullingMode)));
	TestTrue(TEXT("The culled alpha scale resets"), ResetInput(*System, ScaleAlpha));
	const TOptional<FNiagaraScriptCallInputValue> Reset = GetInputValue(*System, ScaleAlpha);
	if (TestTrue(TEXT("The reset culled alpha scale reads as local"), Reset.IsSet() && Reset->Mode == ENiagaraScriptCallInputValueMode::Local))
	{
		TestEqual(TEXT("The reset culled alpha scale reads its default"), Reset->LocalValue.Get<FNiagaraFloat>().Value, DefaultAlpha);
	}

	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FNiagaraInputApplyDefaultsCulledInputTest, "Niagara.Editor.AssetOperations.Stacks.Inputs.ApplyDefaults.SkipsInputCulledBySwitch", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FNiagaraInputApplyDefaultsCulledInputTest::RunTest(const FString& Parameters)
{
	FScaleColorFixture Fixture(*this);
	if (Fixture.Module == nullptr)
	{
		return false;
	}

	UNiagaraNodeFunctionCall& Module = *Fixture.Module;
	UNiagaraScript* Script = Fixture.GetParticleUpdateScript();
	const FNiagaraScriptCallInputHandle ScaleAlpha = Fixture.FindInput(FName("Module.Scale Alpha"));
	const FNiagaraScriptCallInputHandle ScaleRGBA = Fixture.FindInput(FName("Module.Scale RGBA"));
	if (!TestNotNull(TEXT("The emitter has a particle update script"), Script) || !TestTrue(TEXT("The module lists its alpha scale"), ScaleAlpha.IsValid()) || !TestTrue(TEXT("The module lists its RGBA scale"), ScaleRGBA.IsValid()))
	{
		return false;
	}

	const FNiagaraVariable ShownParameter = GetRapidParameter(Module, ScaleAlpha.GetVariable(), *Script);
	const FNiagaraVariable CulledParameter = GetRapidParameter(Module, ScaleRGBA.GetVariable(), *Script);
	// A value an earlier call of the same name left behind is what applying a default replaces.
	TArray<uint8> StaleValue;
	StaleValue.Init(0x3F, CulledParameter.GetSizeInBytes());
	Script->RapidIterationParameters.SetParameterData(StaleValue.GetData(), ShownParameter, true);
	Script->RapidIterationParameters.SetParameterData(StaleValue.GetData(), CulledParameter, true);
	const auto HoldsStaleValue = [Script, &StaleValue](const FNiagaraVariable& Parameter)
	{
		const uint8* Data = Script->RapidIterationParameters.GetParameterData(Parameter);
		return Data != nullptr && FMemory::Memcmp(Data, StaleValue.GetData(), Parameter.GetSizeInBytes()) == 0;
	};

	Private::ApplyInputDefaults(Module);
	TestFalse(TEXT("The input the default scale mode reads is given its default"), HoldsStaleValue(ShownParameter));
	TestTrue(TEXT("The input the default scale mode culls is left as placed"), HoldsStaleValue(CulledParameter));

	const bool bIncludeInputsCulledBySwitch = true;
	Private::ApplyInputDefaults(Module, bIncludeInputsCulledBySwitch);
	TestFalse(TEXT("The culled input is given its default when asked for"), HoldsStaleValue(CulledParameter));
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FNiagaraInputValueRefusalTest, "Niagara.Editor.AssetOperations.Stacks.Inputs.Value.RejectsInputTheSystemLacks", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FNiagaraInputValueRefusalTest::RunTest(const FString& Parameters)
{
	FFixture Fixture(*this, FNiagaraTypeDefinition::GetFloatDef());
	if (!Fixture.Initialize())
	{
		return false;
	}

	const FNiagaraScriptCallHandle ScriptCall = Private::MakeScriptCallHandle(*Fixture.System, *Fixture.Function);
	const FNiagaraScriptCallInputHandle Input = FindInputOf(*Fixture.System, *Fixture.Function, Fixture.GetInput());
	TestTrue(TEXT("The declared input has a value"), GetInputValue(*Fixture.System, Input).IsSet());
	TestFalse(TEXT("A handle of no input has no value"), GetInputValue(*Fixture.System, FNiagaraScriptCallInputHandle()).IsSet());
	const FNiagaraVariableBase Undeclared(FNiagaraTypeDefinition::GetFloatDef(), FName("Module.NotAnInput"));
	TestFalse(TEXT("An input the called script does not have has no value"), GetInputValue(*Fixture.System, Private::MakeInputHandle(ScriptCall, Undeclared)).IsSet());
	const FNiagaraVariableBase WrongType(FNiagaraTypeDefinition::GetIntDef(), Fixture.GetInput().GetName());
	TestFalse(TEXT("An input named correctly but given another type has no value"), GetInputValue(*Fixture.System, Private::MakeInputHandle(ScriptCall, WrongType)).IsSet());
	const TStrongObjectPtr<UNiagaraSystem> Other(FNiagaraEditorTestUtilities::CreateTestSystemForEmitter(Fixture.Source.Get()));
	TestFalse(TEXT("A system without the call has no value for its input"), GetInputValue(*Other, Input).IsSet());
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FNiagaraInputObjectValueTest, "Niagara.Editor.AssetOperations.Stacks.Inputs.Object.AssignsObject", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FNiagaraInputObjectValueTest::RunTest(const FString& Parameters)
{
	FFixture Fixture(*this, FNiagaraTypeDefinition(UMaterialInterface::StaticClass()));
	if (!Fixture.Initialize())
	{
		return false;
	}

	const FNiagaraVariableBase Input = Fixture.GetInput();
	int32 Broadcasts = 0;
	const FDelegateHandle Handle = OnInputValueChanged().AddLambda([&Broadcasts](UNiagaraSystem& ChangedSystem, const FNiagaraScriptCallInputHandle& Changed)
	{
		++Broadcasts;
	});
	ON_SCOPE_EXIT
	{
		OnInputValueChanged().Remove(Handle);
	};

	const auto FindObjectNode = [&Fixture, &Input]() -> const UNiagaraNodeInput*
	{
		const FNiagaraParameterHandle Aliased = FNiagaraParameterHandle::CreateAliasedModuleParameterHandle(FNiagaraParameterHandle(Input.GetName()), Fixture.Function);
		const UEdGraphPin* OverridePin = FNiagaraStackGraphUtilities::GetStackFunctionInputOverridePin(*Fixture.Function, Aliased);
		return OverridePin != nullptr && OverridePin->LinkedTo.Num() == 1 ? Cast<UNiagaraNodeInput>(OverridePin->LinkedTo[0]->GetOwningNode()) : nullptr;
	};

	UMaterialInterface* Material = UMaterial::GetDefaultMaterial(MD_Surface);
	TestFalse(TEXT("An object of another class is refused"), SetObjectInputValue(*Fixture.System, FindInputOf(*Fixture.System, *Fixture.Function, Input), Fixture.System.Get()));
	TestEqual(TEXT("A refused assignment does not broadcast"), Broadcasts, 0);
	TestTrue(TEXT("An object of the input's class is assigned"), SetObjectInputValue(*Fixture.System, FindInputOf(*Fixture.System, *Fixture.Function, Input), Material));
	TestEqual(TEXT("Assigning broadcasts once"), Broadcasts, 1);
	const UNiagaraNodeInput* ObjectNode = FindObjectNode();
	if (ObjectNode == nullptr)
	{
		AddError(TEXT("The linked input is replaced by an object override"));
		return false;
	}

	TestTrue(TEXT("The override holds the assigned object"), ObjectNode->GetObjectAsset().Get() == Material);

	TestTrue(TEXT("The object is cleared"), SetObjectInputValue(*Fixture.System, FindInputOf(*Fixture.System, *Fixture.Function, Input), nullptr));
	TestTrue(TEXT("Assigning again keeps the override's node"), FindObjectNode() == ObjectNode && ObjectNode->GetObjectAsset().Get() == nullptr);
	TestTrue(TEXT("Clearing is undoable"), GEditor->UndoTransaction());
	TestTrue(TEXT("Undo restores the object"), FindObjectNode() == ObjectNode && ObjectNode->GetObjectAsset().Get() == Material);
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FNiagaraInputObjectCompiledDataTest, "Niagara.Editor.AssetOperations.Stacks.Inputs.Object.UpdatesCompiledScripts", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FNiagaraInputObjectCompiledDataTest::RunTest(const FString& Parameters)
{
	FFixture Fixture(*this, FNiagaraTypeDefinition(UMaterialInterface::StaticClass()));
	if (!Fixture.Initialize())
	{
		return false;
	}

	const FNiagaraVariableBase Input = Fixture.GetInput();
	TestTrue(TEXT("The input starts with an empty object override"), SetObjectInputValue(*Fixture.System, FindInputOf(*Fixture.System, *Fixture.Function, Input), nullptr));
	Fixture.System->RequestCompile(false);
	Fixture.System->WaitForCompilationComplete(false, false);

	const FNiagaraParameterHandle Aliased = FNiagaraParameterHandle::CreateAliasedModuleParameterHandle(FNiagaraParameterHandle(Input.GetName()), Fixture.Function);
	const UEdGraphPin* OverridePin = FNiagaraStackGraphUtilities::GetStackFunctionInputOverridePin(*Fixture.Function, Aliased);
	const UNiagaraNodeInput* ObjectNode = OverridePin != nullptr && OverridePin->LinkedTo.Num() == 1 ? Cast<UNiagaraNodeInput>(OverridePin->LinkedTo[0]->GetOwningNode()) : nullptr;
	if (!TestNotNull(TEXT("The input has an object override"), ObjectNode))
	{
		return false;
	}

	const UNiagaraScript* Script = Fixture.System->GetSystemSpawnScript();
	const FName ReadName = ObjectNode->Input.GetName();
	const auto FindCompiledObject = [Script, ReadName]() -> const FNiagaraScriptUObjectCompileInfo*
	{
		return Script->GetCachedDefaultUObjects().FindByPredicate([ReadName](const FNiagaraScriptUObjectCompileInfo& Info) { return Info.Variable.GetName() == ReadName; });
	};
	if (!TestNotNull(TEXT("The compiled script reads the object input"), FindCompiledObject()))
	{
		return false;
	}

	UMaterialInterface* Material = UMaterial::GetDefaultMaterial(MD_Surface);
	const TSharedPtr<const FNiagaraScriptRuntimeData> RuntimeBefore = Fixture.System->GetScriptRuntimeData(nullptr, *Script);
	const auto CountReinitializations = [&Fixture](TFunctionRef<void()> Edit)
	{
		const uint32 RevisionBefore = Fixture.System->GetInstanceRevision();
		Edit();
		return Fixture.System->GetInstanceRevision() - RevisionBefore;
	};
	const uint32 AssignRevisions = CountReinitializations([this, &Fixture, &Input, Material]() { TestTrue(TEXT("An object is assigned without a view"), SetObjectInputValue(*Fixture.System, FindInputOf(*Fixture.System, *Fixture.Function, Input), Material)); });
	TestTrue(TEXT("Assigning without a view advances the instance revision"), AssignRevisions > 0);
	TestTrue(TEXT("The compiled script takes the object without a recompile"), FindCompiledObject()->Object == Material);
	TestTrue(TEXT("The runtime data is rebuilt for the object"), Fixture.System->GetScriptRuntimeData(nullptr, *Script) != RuntimeBefore);
	const uint32 ResetRevisions = CountReinitializations([this, &Fixture, &Input]() { TestTrue(TEXT("The input resets without a view"), ResetInput(*Fixture.System, FindInputOf(*Fixture.System, *Fixture.Function, Input))); });
	TestTrue(TEXT("Resetting without a view advances the instance revision"), ResetRevisions > 0);
	TestTrue(TEXT("The compiled script takes the default back"), FindCompiledObject()->Object == nullptr);

	Fixture.InitializeModel();
	UNiagaraStackFunctionInput* StackInput = Fixture.FindStackInput();
	if (!TestNotNull(TEXT("The view shows the input"), StackInput))
	{
		return false;
	}
	StackInput->SetObjectAssetValue(Material);
	TestTrue(TEXT("Assigning through the stack reaches the compiled script"), FindCompiledObject()->Object == Material);
	StackInput->Reset();
	TestTrue(TEXT("Resetting through the stack reaches the compiled script"), FindCompiledObject()->Object == nullptr);

	const TSharedPtr<FNiagaraSystemViewModel> FirstModel = Fixture.Model;
	ON_SCOPE_EXIT
	{
		FirstModel->Cleanup();
	};
	Fixture.InitializeModel();
	TestEqual(TEXT("Assigning with two views open advances the instance revision as often as without one"), CountReinitializations([&Fixture, &Input, Material]() { SetObjectInputValue(*Fixture.System, FindInputOf(*Fixture.System, *Fixture.Function, Input), Material); }), AssignRevisions);
	TestEqual(TEXT("Resetting with two views open advances the instance revision as often as without one"), CountReinitializations([&Fixture, &Input]() { ResetInput(*Fixture.System, FindInputOf(*Fixture.System, *Fixture.Function, Input)); }), ResetRevisions);
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FNiagaraInputResetToBaseTest, "Niagara.Editor.AssetOperations.Stacks.Inputs.ResetToBase", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FNiagaraInputResetToBaseTest::RunTest(const FString& Parameters)
{
	FNiagaraEditorTestUtilities::FScopedTestTransactionBuffer Transactions;
	TStrongObjectPtr<UNiagaraEmitter> Parent(FNiagaraEditorTestUtilities::CreateEmptyTestEmitter());
	Parent->bIsInheritable = true;
	UNiagaraGraph* ParentGraph = CastChecked<UNiagaraScriptSource>(Parent->GetLatestEmitterData()->GraphSource)->NodeGraph;
	const FNiagaraVariable Target(FNiagaraTypeDefinition::GetFloatDef(), FName("Particles.ResetToBase"));
	UNiagaraNodeAssignment* ParentModule = FNiagaraStackGraphUtilities::AddParameterModuleToStack({ Target }, *ParentGraph->FindOutputNode(ENiagaraScriptUsage::ParticleSpawnScript), INDEX_NONE, { TEXT("1.0") });
	if (!TestNotNull(TEXT("The parent has the module"), ParentModule))
	{
		return false;
	}

	TStrongObjectPtr<UNiagaraSystem> System(FNiagaraEditorTestUtilities::CreateTestSystemForEmitter(Parent.Get()));
	ON_SCOPE_EXIT
	{
		System->KillAllActiveCompilations();
		FNiagaraScriptMergeManager::Get()->ClearMergeAdapterCache();
	};
	const FVersionedNiagaraEmitter Child = System->GetEmitterHandle(0).GetInstance();
	if (!TestTrue(TEXT("The system's emitter inherits from the parent"), Child.GetEmitterData() != nullptr && Child.GetEmitterData()->GetParent().Emitter == Parent.Get()))
	{
		return false;
	}
	UNiagaraGraph* ChildGraph = CastChecked<UNiagaraScriptSource>(Child.GetEmitterData()->GraphSource)->NodeGraph;
	TArray<UNiagaraNodeAssignment*> ChildModules;
	ChildGraph->GetNodesOfClass(ChildModules);
	UNiagaraNodeAssignment* const* ChildModule = ChildModules.FindByPredicate([ParentModule](const UNiagaraNodeAssignment* Module) { return Module->NodeGuid == ParentModule->NodeGuid; });
	if (!TestNotNull(TEXT("The child has the inherited module"), ChildModule))
	{
		return false;
	}

	const FNiagaraVariableBase Input(Target.GetType(), FNiagaraParameterHandle::CreateModuleParameterHandle(Target.GetName()).GetParameterHandleString());
	int32 Broadcasts = 0;
	const FDelegateHandle Handle = OnInputValueChanged().AddLambda([&Broadcasts](UNiagaraSystem&, const FNiagaraScriptCallInputHandle&) { ++Broadcasts; });
	ON_SCOPE_EXIT
	{
		OnInputValueChanged().Remove(Handle);
	};

	Transactions.Reset();
	TestFalse(TEXT("An input matching the parent cannot reset to it"), CanResetInputToBase(*System, FindInputOf(*System, **ChildModule, Input)));
	TestFalse(TEXT("An input matching the parent is not reset"), ResetInputToBase(*System, FindInputOf(*System, **ChildModule, Input)));
	TestFalse(TEXT("The parent's own module has no parent to reset to"), Private::CanResetInputToBase(*ParentModule, Input));
	TestEqual(TEXT("Refusals do not broadcast"), Broadcasts, 0);
	TestEqual(TEXT("Refusals leave no undo entry"), Transactions.GetQueueLength(), 0);

	const FNiagaraFloat Changed(5.0f);
	TestTrue(TEXT("The child's input is changed"), SetLocalInputValue(*System, FindInputOf(*System, **ChildModule, Input), FConstStructView::Make(Changed)));
	Transactions.Reset();
	Broadcasts = 0;
	TestTrue(TEXT("A changed input can reset to the parent"), CanResetInputToBase(*System, FindInputOf(*System, **ChildModule, Input)));
	TestTrue(TEXT("The input resets to the parent"), ResetInputToBase(*System, FindInputOf(*System, **ChildModule, Input)));
	TestFalse(TEXT("The reset input matches the parent"), CanResetInputToBase(*System, FindInputOf(*System, **ChildModule, Input)));
	TestEqual(TEXT("The reset broadcasts once"), Broadcasts, 1);
	TestEqual(TEXT("The reset is one undo entry"), Transactions.GetQueueLength(), 1);
	TestTrue(TEXT("Undo succeeds"), Transactions.Undo());
	TestTrue(TEXT("Undo restores the child's change"), CanResetInputToBase(*System, FindInputOf(*System, **ChildModule, Input)));
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FNiagaraCurveInputResetToBaseTest, "Niagara.Editor.AssetOperations.Stacks.Inputs.ResetCurveToBase", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FNiagaraCurveInputResetToBaseTest::RunTest(const FString& Parameters)
{
	FNiagaraEditorTestUtilities::FScopedTestTransactionBuffer Transactions;
	TStrongObjectPtr<UNiagaraEmitter> Parent(FNiagaraEditorTestUtilities::CreateEmptyTestEmitter());
	Parent->bIsInheritable = true;
	UNiagaraGraph* ParentGraph = CastChecked<UNiagaraScriptSource>(Parent->GetLatestEmitterData()->GraphSource)->NodeGraph;
	UNiagaraNodeAssignment* ParentModule = NiagaraAssetOperationsTests::AddAssignment(*ParentGraph->FindOutputNode(ENiagaraScriptUsage::ParticleSpawnScript), FName("Particles.CurveHost"));
	if (!TestNotNull(TEXT("The parent has the module"), ParentModule))
	{
		return false;
	}
	UNiagaraDataInterfaceCurve* ParentCurve = CastChecked<UNiagaraDataInterfaceCurve>(NiagaraAssetOperationsTests::AddCurveInput(*ParentModule, "Curve")->GetDataInterface());
	ParentCurve->Curve.Reset();
	ParentCurve->Curve.AddKey(0.0f, 2.0f);
	ParentCurve->Curve.AddKey(1.0f, 3.0f);
	ParentCurve->UpdateLUT();

	TStrongObjectPtr<UNiagaraSystem> System(FNiagaraEditorTestUtilities::CreateTestSystemForEmitter(Parent.Get()));
	ON_SCOPE_EXIT
	{
		System->KillAllActiveCompilations();
		FNiagaraScriptMergeManager::Get()->ClearMergeAdapterCache();
	};
	const FVersionedNiagaraEmitter Child = System->GetEmitterHandle(0).GetInstance();
	UNiagaraGraph* ChildGraph = CastChecked<UNiagaraScriptSource>(Child.GetEmitterData()->GraphSource)->NodeGraph;
	TArray<UNiagaraNodeAssignment*> ChildModules;
	ChildGraph->GetNodesOfClass(ChildModules);
	UNiagaraNodeAssignment* const* ChildModule = ChildModules.FindByPredicate([ParentModule](const UNiagaraNodeAssignment* Module) { return Module->NodeGuid == ParentModule->NodeGuid; });
	if (!TestNotNull(TEXT("The child has the inherited module"), ChildModule))
	{
		return false;
	}
	const auto FindChildCurve = [ChildModule]() -> UNiagaraDataInterfaceCurve*
	{
		const UEdGraphPin* Override = FNiagaraStackGraphUtilities::GetStackFunctionInputOverridePin(**ChildModule, FNiagaraParameterHandle::CreateAliasedModuleParameterHandle(FNiagaraParameterHandle::CreateModuleParameterHandle("Curve"), *ChildModule));
		const UNiagaraNodeInput* InputNode = Override != nullptr && Override->LinkedTo.Num() == 1 ? Cast<UNiagaraNodeInput>(Override->LinkedTo[0]->GetOwningNode()) : nullptr;
		return InputNode != nullptr ? Cast<UNiagaraDataInterfaceCurve>(InputNode->GetDataInterface()) : nullptr;
	};
	UNiagaraDataInterfaceCurve* ChildCurve = FindChildCurve();
	if (!TestNotNull(TEXT("The child has the inherited curve"), ChildCurve))
	{
		return false;
	}
	TestTrue(TEXT("The child's curve starts as the parent's"), ChildCurve->Equals(ParentCurve));

	ChildCurve->Modify();
	ChildCurve->Curve.Reset();
	ChildCurve->Curve.AddKey(0.0f, 7.0f);
	ChildCurve->UpdateLUT();
	ChildGraph->NotifyGraphChanged();
	const FNiagaraVariableBase Input(FNiagaraTypeDefinition(UNiagaraDataInterfaceCurve::StaticClass()), FNiagaraParameterHandle::CreateModuleParameterHandle("Curve").GetParameterHandleString());
	// The curve is an override the test adds to an assignment, which declares no such input, so the call does not list it.
	const FNiagaraScriptCallInputHandle CurveInput = Private::MakeInputHandle(Private::MakeScriptCallHandle(*System, **ChildModule), Input);
	TestTrue(TEXT("A changed curve can reset to the parent"), CanResetInputToBase(*System, CurveInput));
	TestTrue(TEXT("The curve resets to the parent"), ResetInputToBase(*System, CurveInput));
	ChildCurve = FindChildCurve();
	if (TestNotNull(TEXT("The reset child has a curve"), ChildCurve))
	{
		TestEqual(TEXT("The reset curve has the parent's keys"), ChildCurve->Curve.GetNumKeys(), 2);
		TestTrue(TEXT("The reset curve matches the parent's"), ChildCurve->Equals(ParentCurve));
	}
	TestFalse(TEXT("A curve reset to the parent cannot reset again"), CanResetInputToBase(*System, CurveInput));
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FNiagaraStackCurveResetToOverriddenBaseTest, "Niagara.Editor.AssetOperations.Stacks.Inputs.Stack.ResetCurveToParentOverride", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FNiagaraStackCurveResetToOverriddenBaseTest::RunTest(const FString& Parameters)
{
	TestStackCurveResetToBase(*this, true);
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FNiagaraStackCurveResetToDefaultBaseTest, "Niagara.Editor.AssetOperations.Stacks.Inputs.Stack.ResetCurveToParentDefault", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FNiagaraStackCurveResetToDefaultBaseTest::RunTest(const FString& Parameters)
{
	TestStackCurveResetToBase(*this, false);
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FNiagaraInputObjectResetStateTest, "Niagara.Editor.AssetOperations.Stacks.Inputs.Object.RefreshesResetStateOnEveryEntry", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FNiagaraInputObjectResetStateTest::RunTest(const FString& Parameters)
{
	FFixture Fixture(*this, FNiagaraTypeDefinition(UMaterialInterface::StaticClass()));
	if (!Fixture.Initialize())
	{
		return false;
	}

	const FNiagaraVariableBase Input = Fixture.GetInput();
	TestTrue(TEXT("The input starts with an empty object override"), SetObjectInputValue(*Fixture.System, FindInputOf(*Fixture.System, *Fixture.Function, Input), nullptr));

	// Two views of one system each hold an entry for the input.
	Fixture.InitializeModel();
	UNiagaraStackFunctionInput* First = Fixture.FindStackInput();
	const TSharedPtr<FNiagaraSystemViewModel> FirstModel = Fixture.Model;
	ON_SCOPE_EXIT
	{
		FirstModel->Cleanup();
	};
	Fixture.InitializeModel();
	UNiagaraStackFunctionInput* Second = Fixture.FindStackInput();
	if (!TestNotNull(TEXT("The first view shows the input"), First) || !TestNotNull(TEXT("The second view shows the input"), Second) || !TestTrue(TEXT("The views hold separate entries"), First != Second))
	{
		return false;
	}

	TestFalse(TEXT("An empty object input cannot reset in the first view"), First->CanReset());
	TestFalse(TEXT("An empty object input cannot reset in the second view"), Second->CanReset());
	First->SetObjectAssetValue(UMaterial::GetDefaultMaterial(MD_Surface));
	TestTrue(TEXT("Assigning an asset lets the editing entry reset"), First->CanReset());
	TestTrue(TEXT("The other entry sees the assignment without a refresh"), Second->CanReset());
	Second->Reset();
	TestFalse(TEXT("Resetting through the other entry clears the editing entry's reset state"), First->CanReset());
	TestFalse(TEXT("The reset entry cannot reset again"), Second->CanReset());
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FNiagaraInputObjectValueTypeTest, "Niagara.Editor.AssetOperations.Stacks.Inputs.Object.RejectsNonObjectInput", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FNiagaraInputObjectValueTypeTest::RunTest(const FString& Parameters)
{
	FFixture Fixture(*this, FNiagaraTypeDefinition::GetFloatDef());
	if (!Fixture.Initialize())
	{
		return false;
	}

	const FNiagaraVariableBase Input = Fixture.GetInput();
	TestFalse(TEXT("A float input takes no object"), SetObjectInputValue(*Fixture.System, FindInputOf(*Fixture.System, *Fixture.Function, Input), UMaterial::GetDefaultMaterial(MD_Surface)));
	TestTrue(TEXT("The linked input is left as it was"), Fixture.Override.Get() != nullptr && Fixture.Override.Get()->LinkedTo.Num() == 1);
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FNiagaraInputApplyDefaultsStaleValueTest, "Niagara.Editor.AssetOperations.Stacks.Inputs.ApplyDefaults.ReplacesStaleRapidIterationValue", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FNiagaraInputApplyDefaultsStaleValueTest::RunTest(const FString& Parameters)
{
	FFixture Fixture(*this, FNiagaraTypeDefinition::GetFloatDef());
	UNiagaraScript* Script = Fixture.System->GetSystemSpawnScript();
	const FString CallName(TEXT("StaleValueModule"));
	const FNiagaraVariable Target(Fixture.Type, FName("System.StaleValueResult"));
	const FString AliasedInputName = FString::Printf(TEXT("%s.%s"), *CallName, *Target.GetName().ToString());
	const FNiagaraVariable StaleParameter = FNiagaraStackGraphUtilities::CreateRapidIterationParameter(FString(), Script->GetUsage(), *AliasedInputName, Fixture.Type);
	Script->RapidIterationParameters.SetParameterValue<FNiagaraFloat>(FNiagaraFloat(99.0f), StaleParameter, true);

	const FNiagaraFloat EntryValue(5.0f);
	FSetParametersEntry Entry;
	Entry.Target = Target;
	Entry.Value = FNiagaraVariant(&EntryValue, sizeof(EntryValue));
	FAddSetParametersModuleOptions Options;
	Options.CallName = CallName;
	Options.bRequestCompile = false;
	UNiagaraNodeAssignment* Module = Cast<UNiagaraNodeAssignment>(NiagaraAssetOperationsTests::NodeOf(*Fixture.System, AddSetParametersModule(*Fixture.System, NiagaraAssetOperationsTests::StackOf(FNiagaraEmitterHandle(), Script->GetUsage(), Script->GetUsageId()), MakeArrayView(&Entry, 1), INDEX_NONE, Options)));
	if (!TestNotNull(TEXT("Set Parameters module is added without a view model"), Module))
	{
		return false;
	}

	const FNiagaraVariableBase Input(Fixture.Type, FNiagaraParameterHandle::CreateModuleParameterHandle(Target.GetName()).GetParameterHandleString());
	TestEqual(TEXT("The stale value was stored under the new call's input"), GetRapidParameter(*Module, Input, *Script).GetName(), StaleParameter.GetName());
	TestEqual(TEXT("Adding the module replaces the stale value with the entry's"), Script->RapidIterationParameters.GetParameterValue<FNiagaraFloat>(StaleParameter).Value, EntryValue.Value);
	TestFalse(TEXT("The new module's input is at its default"), CanResetInput(*Fixture.System, FindInputOf(*Fixture.System, *Module, Input)));
	return !HasAnyErrors();
}

BEGIN_DEFINE_SPEC(FNiagaraStackInputRemovalSpec, "Niagara.Editor.AssetOperations.Stacks.InputRemoval", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	TUniquePtr<NiagaraStackAssetOperationsTestsPrivate::FFixture> Fixture;
END_DEFINE_SPEC(FNiagaraStackInputRemovalSpec)

void FNiagaraStackInputRemovalSpec::Define()
{
	using namespace NiagaraAssetOperationsTests;

	BeforeEach([this]()
	{
		Fixture = MakeUnique<NiagaraStackAssetOperationsTestsPrivate::FFixture>(*this, FNiagaraTypeDefinition::GetFloatDef());
		UNiagaraGraph* Graph = CastChecked<UNiagaraScriptSource>(Fixture->System->GetEmitterHandles()[0].GetEmitterData()->GraphSource)->NodeGraph;
		Fixture->Function = AddAssignment(*Graph->FindOutputNode(ENiagaraScriptUsage::EmitterSpawnScript), "Emitter.ModuleValue");
	});

	AfterEach([this]()
	{
		Fixture.Reset();
	});

	for (bool bSystemGraph : { false, true })
	{
		for (bool bWithView : { false, true })
		{
			const FString Name = FString::Printf(TEXT("%s input removal invalidates runtime data synchronously %s"), bSystemGraph ? TEXT("System") : TEXT("Emitter"), bWithView ? TEXT("with a view open") : TEXT("without a view"));
			It(Name, [this, bSystemGraph, bWithView]()
			{
				if (bWithView)
				{
					Fixture->InitializeModel();
				}
				UNiagaraGraph* EditedGraph = bSystemGraph ? CastChecked<UNiagaraScriptSource>(Fixture->System->GetSystemSpawnScript()->GetLatestSource())->NodeGraph.Get() : Fixture->Function->GetNiagaraGraph();
				UNiagaraNodeFunctionCall* EditedModule = bSystemGraph ? AddAssignment(*EditedGraph->FindOutputNode(ENiagaraScriptUsage::SystemSpawnScript), "System.GraphRemoval") : Fixture->Function;
				UNiagaraNodeInput* Curve = AddCurveInput(*EditedModule, "Curve");
				UEdGraphPin* Override = FNiagaraStackGraphUtilities::GetStackFunctionInputOverridePin(*EditedModule, FNiagaraParameterHandle::CreateAliasedModuleParameterHandle(FNiagaraParameterHandle::CreateModuleParameterHandle("Curve"), EditedModule));
				if (!TestNotNull(TEXT("Input override exists"), Override))
				{
					return;
				}

				Fixture->System->RequestCompile(false);
				Fixture->System->WaitForCompilationComplete(false, false);
				const TSharedPtr<const FNiagaraScriptRuntimeData> RuntimeBefore = Fixture->System->GetScriptRuntimeData(nullptr, *Fixture->System->GetSystemSpawnScript());
				if (!TestTrue(TEXT("Compiled runtime data is available"), RuntimeBefore.IsValid()))
				{
					return;
				}

				{
					const FScopedTransaction Transaction(NSLOCTEXT("NiagaraStackAssetOperationsTests", "RemoveCurveNode", "Remove curve input"));
					FNiagaraStackGraphUtilities::RemoveNodesForStackFunctionInputOverridePin(*Override);
				}

				TestFalse(TEXT("DI node is removed"), EditedGraph->Nodes.Contains(Curve));
				const TSharedPtr<const FNiagaraScriptRuntimeData> RuntimeAfter = Fixture->System->GetScriptRuntimeData(nullptr, *Fixture->System->GetSystemSpawnScript());
				TestTrue(TEXT("Input removal invalidates DI runtime data synchronously"), RuntimeAfter.IsValid() && RuntimeAfter != RuntimeBefore);
			});
		}
	}

	It("Removing a data interface input advances the instance revision as often with two views open as without one", [this]()
	{
		const auto CountRemovalReinitializations = [this](FName InputName)
		{
			AddCurveInput(*Fixture->Function, InputName);
			UEdGraphPin* Override = FNiagaraStackGraphUtilities::GetStackFunctionInputOverridePin(*Fixture->Function, FNiagaraParameterHandle::CreateAliasedModuleParameterHandle(FNiagaraParameterHandle::CreateModuleParameterHandle(InputName), Fixture->Function));
			if (!TestNotNull(TEXT("Input override exists"), Override))
			{
				return 0u;
			}
			const uint32 RevisionBefore = Fixture->System->GetInstanceRevision();
			FNiagaraStackGraphUtilities::RemoveNodesForStackFunctionInputOverridePin(*Override);
			return Fixture->System->GetInstanceRevision() - RevisionBefore;
		};
		const uint32 WithoutView = CountRemovalReinitializations("FirstCurve");
		TestTrue(TEXT("Removal without a view advances the instance revision"), WithoutView > 0);

		Fixture->InitializeModel();
		const TSharedPtr<FNiagaraSystemViewModel> FirstModel = Fixture->Model;
		ON_SCOPE_EXIT
		{
			FirstModel->Cleanup();
		};
		Fixture->InitializeModel();
		TestEqual(TEXT("Removal with two views open advances the instance revision as often"), CountRemovalReinitializations("SecondCurve"), WithoutView);
	});

	It("Recursive input removal completes once after all nested nodes are removed", [this]()
	{
		Fixture->InitializeModel();
		TSharedPtr<FNiagaraScratchPadScriptViewModel> DynamicScript = Fixture->Model->GetScriptScratchPadViewModel()->CreateNewScript(ENiagaraScriptUsage::DynamicInput, ENiagaraScriptUsage::EmitterSpawnScript, FNiagaraTypeDefinition::GetFloatDef());
		if (!TestTrue(TEXT("Dynamic script authoring succeeds"), DynamicScript.IsValid()))
		{
			return;
		}

		const FNiagaraParameterHandle Input = FNiagaraParameterHandle::CreateModuleParameterHandle(Fixture->Function->GetAssignmentTargets()[0].GetName());
		const FNiagaraParameterHandle AliasedInput = FNiagaraParameterHandle::CreateAliasedModuleParameterHandle(Input, Fixture->Function);
		UEdGraphPin& Override = FNiagaraStackGraphUtilities::GetOrCreateStackFunctionInputOverridePin(*Fixture->Function, AliasedInput, FNiagaraTypeDefinition::GetFloatDef(), FGuid(), FGuid());
		UNiagaraNodeFunctionCall* DynamicNode = nullptr;
		FNiagaraStackGraphUtilities::SetDynamicInputForFunctionInput(Override, DynamicScript->GetOriginalScript(), DynamicNode);
		if (!TestNotNull(TEXT("Dynamic input authoring succeeds"), DynamicNode))
		{
			return;
		}

		// Retained overrides can outlive their inputs in the source script.
		UNiagaraNodeInput* FirstCurve = AddCurveInput(*DynamicNode, "FirstCurve");
		UNiagaraNodeInput* SecondCurve = AddCurveInput(*DynamicNode, "SecondCurve");
		int32 Completions = 0;
		const FDelegateHandle CompletionHandle = UE::Niagara::AssetOperations::OnDataInterfacesRemoved().AddLambda([this, DynamicNode, FirstCurve, SecondCurve, &Completions](const UNiagaraGraph& ChangedGraph, const TArray<UNiagaraDataInterface*>& RemovedDataInterfaces)
		{
			if (&ChangedGraph != Fixture->Function->GetNiagaraGraph())
			{
				return;
			}

			++Completions;
			TestTrue(TEXT("Notification contains exactly both nested DIs"), RemovedDataInterfaces.Num() == 2 && RemovedDataInterfaces.Contains(FirstCurve->GetDataInterface()) && RemovedDataInterfaces.Contains(SecondCurve->GetDataInterface()));
			TestFalse(TEXT("Completion runs after the dynamic input leaves the graph"), Fixture->Function->GetNiagaraGraph()->Nodes.Contains(DynamicNode));
			TestFalse(TEXT("Completion runs after the first DI leaves the graph"), Fixture->Function->GetNiagaraGraph()->Nodes.Contains(FirstCurve));
			TestFalse(TEXT("Completion runs after the second DI leaves the graph"), Fixture->Function->GetNiagaraGraph()->Nodes.Contains(SecondCurve));
		});
		ON_SCOPE_EXIT
		{
			UE::Niagara::AssetOperations::OnDataInterfacesRemoved().Remove(CompletionHandle);
		};
		{
			const FScopedTransaction Transaction(NSLOCTEXT("NiagaraStackAssetOperationsTests", "RemoveNestedInput", "Remove dynamic input"));
			FNiagaraStackGraphUtilities::RemoveNodesForStackFunctionInputOverridePin(Override);
			TestEqual(TEXT("Recursive input removal completes once before returning"), Completions, 1);
		}

		TestTrue(TEXT("Recursive removal is undoable"), GEditor->UndoTransaction());
		TestTrue(TEXT("Undo restores the dynamic input and nested DIs"), Fixture->Function->GetNiagaraGraph()->Nodes.Contains(DynamicNode) && Fixture->Function->GetNiagaraGraph()->Nodes.Contains(FirstCurve) && Fixture->Function->GetNiagaraGraph()->Nodes.Contains(SecondCurve));
	});

	It("Script updates notify when removing obsolete input overrides", [this]()
	{
		Fixture->InitializeModel();
		if (!TestNotNull(TEXT("Assignment has a function script"), Fixture->Function->FunctionScript.Get()))
		{
			return;
		}

		// An override can remain after its input has been removed from the script.
		UNiagaraNodeInput* Curve = AddCurveInput(*Fixture->Function, "ObsoleteCurve");
		int32 Notifications = 0;
		const FDelegateHandle RemovalHandle = UE::Niagara::AssetOperations::OnDataInterfacesRemoved().AddLambda([this, Curve, &Notifications](const UNiagaraGraph& ChangedGraph, const TArray<UNiagaraDataInterface*>& RemovedDataInterfaces)
		{
			TestTrue(TEXT("Script update identifies its graph"), &ChangedGraph == Fixture->Function->GetNiagaraGraph());
			TestTrue(TEXT("Script update reports the removed DI"), RemovedDataInterfaces == TArray<UNiagaraDataInterface*>{Curve->GetDataInterface()});
			TestFalse(TEXT("Notification follows node removal"), Fixture->Function->GetNiagaraGraph()->Nodes.Contains(Curve));
			++Notifications;
		});
		ON_SCOPE_EXIT
		{
			UE::Niagara::AssetOperations::OnDataInterfacesRemoved().Remove(RemovalHandle);
		};
		{
			const FScopedTransaction Transaction(NSLOCTEXT("NiagaraStackAssetOperationsTests", "UpdateInputOverrides", "Update input overrides"));
			FNiagaraScriptVersionUpgradeContext UpgradeContext;
			UpgradeContext.ConstantResolver = FCompileConstantResolver(Fixture->System->GetEmitterHandles()[0].GetInstance(), ENiagaraScriptUsage::EmitterSpawnScript);
			Fixture->Function->UpdateOverridePins(UpgradeContext);
		}

		TestEqual(TEXT("Script update publishes once for its obsolete override"), Notifications, 1);
		TestTrue(TEXT("Script update remains undoable"), GEditor->UndoTransaction());
		TestTrue(TEXT("Undo restores the removed curve"), Fixture->Function->GetNiagaraGraph()->Nodes.Contains(Curve));
	});

	It("Input removal publishes without a view model and ignores unrelated or cleaned views", [this]()
	{
		UNiagaraNodeInput* Curve = AddCurveInput(*Fixture->Function, "Curve");
		UEdGraphPin* Override = FNiagaraStackGraphUtilities::GetStackFunctionInputOverridePin(*Fixture->Function, FNiagaraParameterHandle::CreateAliasedModuleParameterHandle(FNiagaraParameterHandle::CreateModuleParameterHandle("Curve"), Fixture->Function));
		if (!TestNotNull(TEXT("Input override exists"), Override))
		{
			return;
		}

		TStrongObjectPtr<UNiagaraSystem> OtherSystem(FNiagaraEditorTestUtilities::CreateTestSystemForEmitter(Fixture->Source.Get()));
		FNiagaraSystemViewModelOptions Options;
		Options.bCanAutoCompile = false;
		Options.bCanSimulate = false;
		Options.MessageLogGuid = FGuid::NewGuid();
		TSharedRef<FNiagaraSystemViewModel> OtherModel = MakeShared<FNiagaraSystemViewModel>();
		OtherModel->Initialize(*OtherSystem, Options);
		int32 OtherRefreshes = 0;
		const FDelegateHandle OtherHandle = OtherModel->GetCurveSelectionViewModel()->OnRefreshed().AddLambda([&OtherRefreshes]()
		{
			++OtherRefreshes;
		});
		int32 Notifications = 0;
		const FDelegateHandle RemovalHandle = UE::Niagara::AssetOperations::OnDataInterfacesRemoved().AddLambda([this, Curve, &Notifications](const UNiagaraGraph& ChangedGraph, const TArray<UNiagaraDataInterface*>& RemovedDataInterfaces)
		{
			TestTrue(TEXT("Notification identifies the edited graph"), &ChangedGraph == Fixture->Function->GetNiagaraGraph());
			++Notifications;
			TestTrue(TEXT("Notification reports the removed DI"), RemovedDataInterfaces == TArray<UNiagaraDataInterface*>{Curve->GetDataInterface()});
		});
		ON_SCOPE_EXIT
		{
			UE::Niagara::AssetOperations::OnDataInterfacesRemoved().Remove(RemovalHandle);
			OtherModel->GetCurveSelectionViewModel()->OnRefreshed().Remove(OtherHandle);
			OtherModel->Cleanup();
		};

		FNiagaraStackGraphUtilities::RemoveNodesForStackFunctionInputOverridePin(*Override);
		TestEqual(TEXT("Native input removal publishes without an owning view model"), Notifications, 1);
		TestEqual(TEXT("Unrelated view ignores input removal"), OtherRefreshes, 0);
		TestFalse(TEXT("Input node is removed"), Fixture->Function->GetNiagaraGraph()->Nodes.Contains(Curve));
		Fixture->InitializeModel();
		TestTrue(TEXT("Matching view subscribes"), UE::Niagara::AssetOperations::OnDataInterfacesRemoved().IsBoundToObject(Fixture->Model.Get()));
		int32 MatchingRefreshes = 0;
		const FDelegateHandle MatchingHandle = Fixture->Model->GetCurveSelectionViewModel()->OnRefreshed().AddLambda([&MatchingRefreshes]()
		{
			++MatchingRefreshes;
		});
		FNiagaraStackGraphUtilities::RemoveNodesForStackFunctionInputOverridePin(*Override);
		TestEqual(TEXT("Empty removal does not refresh the matching view"), MatchingRefreshes, 0);
		const FNiagaraVariableBase LinkedCurve(FNiagaraTypeDefinition(UNiagaraDataInterfaceCurve::StaticClass()), "User.LinkedCurve");
		FNiagaraStackGraphUtilities::SetLinkedParameterValueForFunctionInput(*Override, LinkedCurve, {LinkedCurve});
		TestEqual(TEXT("Linked parameter creates a value node"), Override->LinkedTo.Num(), 1);
		FNiagaraStackGraphUtilities::RemoveNodesForStackFunctionInputOverridePin(*Override);
		TestTrue(TEXT("Non-DI value node is removed"), Override->LinkedTo.IsEmpty());
		TestEqual(TEXT("Non-DI removal does not refresh the matching view"), MatchingRefreshes, 0);
		Fixture->Model->GetCurveSelectionViewModel()->OnRefreshed().Remove(MatchingHandle);
		Fixture->Model->Cleanup();
		TestFalse(TEXT("Cleaned view unsubscribes"), UE::Niagara::AssetOperations::OnDataInterfacesRemoved().IsBoundToObject(Fixture->Model.Get()));
		FNiagaraStackGraphUtilities::RemoveNodesForStackFunctionInputOverridePin(*Override);
		TestEqual(TEXT("Empty and non-DI removals publish no DI events"), Notifications, 1);
		TestEqual(TEXT("Unrelated view remains unchanged"), OtherRefreshes, 0);
	});
}
}

#endif
