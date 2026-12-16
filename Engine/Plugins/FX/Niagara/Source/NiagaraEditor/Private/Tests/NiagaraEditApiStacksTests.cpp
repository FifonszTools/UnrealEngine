// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "Algo/IsSorted.h"
#include "AssetOperations/NiagaraHandleConversions.h"
#include "AssetOperations/NiagaraParameterBindingAssetOperations.h"
#include "AssetOperations/NiagaraStackAssetOperations.h"
#include "Blueprint/ScriptExceptionCapture.h"
#include "EditApi/NiagaraEditApiCodeModules.h"
#include "EditApi/NiagaraEditApiLightweight.h"
#include "EditApi/NiagaraEditApiLiterals.h"
#include "EditApi/NiagaraEditApiSimulationStages.h"
#include "EditApi/NiagaraEditApiStacks.h"
#include "EditApi/NiagaraEditApiSubsystem.h"
#include "Editor.h"
#include "Editor/TransBuffer.h"
#include "Logging/LogScopedVerbosityOverride.h"
#include "MaterialDomain.h"
#include "Materials/Material.h"
#include "Materials/MaterialInterface.h"
#include "Misc/ScopeExit.h"
#include "NiagaraAssetOperationsTestUtilities.h"
#include "NiagaraDataInterfaceColorCurve.h"
#include "NiagaraDataInterfaceCurve.h"
#include "NiagaraEditorTestUtilities.h"
#include "NiagaraEmitter.h"
#include "NiagaraEmitterHandle.h"
#include "NiagaraGraph.h"
#include "NiagaraNodeAssignment.h"
#include "NiagaraNodeCustomHlsl.h"
#include "NiagaraNodeFunctionCall.h"
#include "NiagaraNodeInput.h"
#include "NiagaraNodeOutput.h"
#include "NiagaraScript.h"
#include "NiagaraScriptMergeManager.h"
#include "NiagaraScriptSource.h"
#include "NiagaraSimulationStageBase.h"
#include "NiagaraSpriteRendererProperties.h"
#include "NiagaraSystem.h"
#include "ScopedTransaction.h"
#include "UObject/StrongObjectPtr.h"
#include "ViewModels/NiagaraEmitterHandleViewModel.h"
#include "ViewModels/NiagaraSystemViewModel.h"
#include "ViewModels/Stack/NiagaraParameterHandle.h"
#include "ViewModels/Stack/NiagaraStackGraphUtilities.h"
#include "ViewModels/Stack/NiagaraStackModuleItem.h"
#include "ViewModels/Stack/NiagaraStackScriptItemGroup.h"
#include "ViewModels/Stack/NiagaraStackViewModel.h"
#include "ViewModels/TNiagaraViewModelManager.h"

namespace NiagaraEditApiStacksTestsPrivate
{

/** The areas as Python reaches them, unreal.get_editor_subsystem(unreal.NiagaraEditApiSubsystem). */
UNiagaraEditApiSubsystem* Api()
{
	return GEditor->GetEditorSubsystem<UNiagaraEditApiSubsystem>();
}

UNiagaraEditApiStacks* Stacks()
{
	return Api()->Stacks;
}

UNiagaraEditApiLiterals* Literals()
{
	return Api()->Literals;
}

UNiagaraScript* LoadScript(const TCHAR* Path)
{
	return LoadObject<UNiagaraScript>(nullptr, Path);
}

/** Its default sprite size scale is a linked value the stack's add menu sets up, which the graph alone does not give a new call. */
const TCHAR* ScaleSpriteSizePath = TEXT("/Niagara/Modules/Update/Size/ScaleSpriteSize.ScaleSpriteSize");

/** Has several versions. */
const TCHAR* ShapeLocationPath = TEXT("/Niagara/Modules/Spawn/Location/V2/ShapeLocation.ShapeLocation");

/** Scale Mode is a static switch that selects which of its scale inputs the module uses. */
const TCHAR* ScaleColorPath = TEXT("/Niagara/Modules/Update/Color/ScaleColor.ScaleColor");

/** A float dynamic input with float Minimum and Maximum inputs, so it can supply its own inputs too. */
const TCHAR* UniformRangedFloatPath = TEXT("/Niagara/DynamicInputs/UniformRange/UniformRangedFloat.UniformRangedFloat");

/** The constant of type ValueType the input holds, a default one when it holds none, which fails the test. */
template<typename ValueType>
ValueType ReadConstant(const FNiagaraApiInputData& Input)
{
	const ValueType* Value = Input.Value.LocalValue.GetPtr<ValueType>();
	ensureAlwaysMsgf(Value != nullptr, TEXT("'%s' holds no %s constant"), *Input.Name.ToString(), *ValueType::StaticStruct()->GetName());
	return Value != nullptr ? *Value : ValueType();
}

float ReadFloat(const FNiagaraApiInputData& Input)
{
	return ReadConstant<FNiagaraFloat>(Input).Value;
}

}

BEGIN_DEFINE_SPEC(FNiagaraEditApiStacksSpec, "Niagara.Editor.EditApi.Stacks", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	TStrongObjectPtr<UNiagaraEmitter> BaseEmitter;
	TStrongObjectPtr<UNiagaraSystem> System;
	TStrongObjectPtr<UTransactor> OriginalTransactor;
	TStrongObjectPtr<UTransBuffer> Transactions;
	FGuid InheritedModuleId;

	/** Script errors Call raised, which Python turns into exceptions. */
	FString CaptureScriptErrors(TFunction<void()>&& Call)
	{
		// The capture claims the error but ThrowScriptException still logs it, and these errors are expected.
		LOG_SCOPE_VERBOSITY_OVERRIDE(LogScript, ELogVerbosity::Error);
		FScopedScriptExceptionCapture Capture;
		FScopedScriptExceptionCapture::CallWithinScriptContext(MoveTemp(Call));
		return Capture.GetCapturedMessage();
	}

	void TestRaised(const TCHAR* What, TFunction<void()>&& Call, const FString& Needle)
	{
		const FString Error = CaptureScriptErrors(MoveTemp(Call));
		TestTrue(FString::Printf(TEXT("%s raises mentioning '%s': %s"), What, *Needle, *Error), !Error.IsEmpty() && Error.Contains(Needle));
	}

	void TestNotRaised(const TCHAR* What, TFunction<void()>&& Call)
	{
		const FString Error = CaptureScriptErrors(MoveTemp(Call));
		TestTrue(FString::Printf(TEXT("%s raises nothing: %s"), What, *Error), Error.IsEmpty());
	}

	const FNiagaraEmitterHandle& GetEmitterHandle() const
	{
		return System->GetEmitterHandles()[0];
	}

	FNiagaraStackHandle FindStack(ENiagaraEditApiScriptUsage Usage, FGuid UsageId = FGuid())
	{
		const bool bIsSystemUsage = Usage == ENiagaraEditApiScriptUsage::SystemSpawn || Usage == ENiagaraEditApiScriptUsage::SystemUpdate;
		const TArray<FNiagaraStackHandle> Candidates = bIsSystemUsage ? NiagaraEditApiStacksTestsPrivate::Stacks()->GetSystemStacks(System.Get()) : NiagaraEditApiStacksTestsPrivate::Stacks()->GetEmitterStacks(System.Get(), GetEmitterHandle());
		const FNiagaraStackHandle* Found = Candidates.FindByPredicate([Usage, &UsageId](const FNiagaraStackHandle& Candidate) { return UE::Niagara::EditApi::ToApiUsage(Candidate.GetUsage()) == Usage && Candidate.GetUsageId().Get(FGuid()) == UsageId; });
		TestNotNull(TEXT("The stack is listed"), Found);
		return Found != nullptr ? *Found : FNiagaraStackHandle();
	}

	TArray<UNiagaraNodeFunctionCall*> GetNodes(const FNiagaraEmitterHandle* EmitterHandle, ENiagaraScriptUsage Usage, FGuid UsageId = FGuid())
	{
		TArray<UNiagaraNodeFunctionCall*> Nodes;
		if (UNiagaraNodeOutput* Output = FNiagaraEditorTestUtilities::FindTestOutputNode(*System, EmitterHandle != nullptr ? EmitterHandle->GetId() : FGuid(), Usage, UsageId))
		{
			FNiagaraStackGraphUtilities::GetOrderedModuleNodes(*Output, Nodes);
		}
		return Nodes;
	}

	TArray<FGuid> GetNodeIds(const FNiagaraEmitterHandle* EmitterHandle, ENiagaraScriptUsage Usage, FGuid UsageId = FGuid())
	{
		TArray<FGuid> Ids;
		for (const UNiagaraNodeFunctionCall* Node : GetNodes(EmitterHandle, Usage, UsageId))
		{
			Ids.Add(Node->NodeGuid);
		}
		return Ids;
	}

	/** A module's handle beside the data read for it, as a script holds the two. */
	struct FReadModule : public FNiagaraApiModuleData
	{
		FReadModule() = default;

		FReadModule(FNiagaraApiModuleData&& InData, const FNiagaraModuleHandle& InHandle, const FGuid& InNodeId)
			: FNiagaraApiModuleData(MoveTemp(InData))
			, Handle(InHandle)
			, NodeId(InNodeId)
		{
		}

		FNiagaraModuleHandle Handle;

		/** The id of the module's node, which the tests compare with the graph's; invalid when the system does not have the module. */
		FGuid NodeId;
	};

	/** get_module_data, expected to succeed. */
	FReadModule ReadModule(const FNiagaraModuleHandle& Module)
	{
		FNiagaraApiModuleData Data;
		TestNotRaised(TEXT("Reading the module's data"), [this, &Data, &Module]()
		{
			Data = NiagaraEditApiStacksTestsPrivate::Stacks()->GetModuleData(System.Get(), Module);
		});

		const UNiagaraNodeFunctionCall* Node = UE::Niagara::AssetOperations::Private::FindScriptCall(*System, Module);
		return FReadModule(MoveTemp(Data), Module, Node != nullptr ? Node->NodeGuid : FGuid());
	}

	/** Every module get_modules lists, in its order, each with its data. */
	TArray<FReadModule> ListModules(const FNiagaraStackHandle& Stack)
	{
		TArray<FReadModule> Modules;
		for (const FNiagaraModuleHandle& Module : NiagaraEditApiStacksTestsPrivate::Stacks()->GetModules(System.Get(), Stack))
		{
			Modules.Add(ReadModule(Module));
		}

		return Modules;
	}

	/** The node ids of the modules get_modules lists, in its order. */
	TArray<FGuid> ReadModuleIds(const FNiagaraStackHandle& Stack)
	{
		TArray<FGuid> Ids;
		for (const FReadModule& Module : ListModules(Stack))
		{
			Ids.Add(Module.NodeId);
		}

		return Ids;
	}

	/** The handle get_modules lists for the module whose node has that id, invalid when it lists none. */
	FNiagaraModuleHandle FindModuleHandle(const FNiagaraStackHandle& Stack, const FGuid& NodeId)
	{
		const TArray<FReadModule> Modules = ListModules(Stack);
		const FReadModule* Found = Modules.FindByPredicate([&NodeId](const FReadModule& Module)
		{
			return Module.NodeId == NodeId;
		});
		return Found != nullptr ? Found->Handle : FNiagaraModuleHandle();
	}

	UNiagaraNodeFunctionCall* FindNode(const FGuid& NodeId, ENiagaraScriptUsage Usage)
	{
		const TArray<UNiagaraNodeFunctionCall*> Nodes = GetNodes(&GetEmitterHandle(), Usage);
		UNiagaraNodeFunctionCall* const* Found = Nodes.FindByPredicate([&NodeId](const UNiagaraNodeFunctionCall* Node)
		{
			return Node->NodeGuid == NodeId;
		});
		return Found != nullptr ? *Found : nullptr;
	}
END_DEFINE_SPEC(FNiagaraEditApiStacksSpec)

void FNiagaraEditApiStacksSpec::Define()
{
	using namespace NiagaraEditApiStacksTestsPrivate;

	BeforeEach([this]()
	{
		// Keep editor undo callbacks while isolating history from existing editor transactions.
		OriginalTransactor.Reset(GEditor->Trans.Get());
		Transactions.Reset(CastChecked<UTransBuffer>(GEditor->CreateTrans()));
		GEditor->Trans = Transactions.Get();

		UNiagaraEmitter* Template = LoadObject<UNiagaraEmitter>(nullptr, TEXT("/Niagara/DefaultAssets/Templates/Emitters/Fountain.Fountain"));
		BaseEmitter.Reset(Template != nullptr ? CastChecked<UNiagaraEmitter>(StaticDuplicateObject(Template, GetTransientPackage(), NAME_None, RF_Transient | RF_Transactional)) : FNiagaraEditorTestUtilities::CreateEmptyTestEmitter());
		// A module of the parent, so the system's emitter inherits it; only an inheritable emitter stays the copy's parent.
		BaseEmitter->bIsInheritable = true;
		// Only GPU emitters run simulation stages.
		BaseEmitter->GetLatestEmitterData()->SimTarget = ENiagaraSimTarget::GPUComputeSim;
		UNiagaraGraph* BaseGraph = CastChecked<UNiagaraScriptSource>(BaseEmitter->GetLatestEmitterData()->GraphSource)->NodeGraph;
		InheritedModuleId = FNiagaraStackGraphUtilities::AddParameterModuleToStack({ FNiagaraVariable(FNiagaraTypeDefinition::GetFloatDef(), "Emitter.InheritedValue") }, *BaseGraph->FindOutputNode(ENiagaraScriptUsage::EmitterSpawnScript), INDEX_NONE, { TEXT("0.0") })->NodeGuid;
		System.Reset(FNiagaraEditorTestUtilities::CreateTestSystemForEmitter(BaseEmitter.Get()));
		Transactions->Reset(NSLOCTEXT("NiagaraEditApiStacksTests", "FixtureReady", "Stacks edit API fixture ready"));
	});

	AfterEach([this]()
	{
		System->KillAllActiveCompilations();
		// The shared merge cache must not retain keys for transient fixture emitters after teardown.
		FNiagaraScriptMergeManager::Get()->ClearMergeAdapterCache();
		System.Reset();
		BaseEmitter.Reset();
		GEditor->Trans = OriginalTransactor.Get();
		Transactions.Reset();
		OriginalTransactor.Reset();
	});

	It("Reads the system's and an emitter's stacks with their modules in execution order", [this]()
	{
		const TArray<FNiagaraStackHandle> SystemStacks = Stacks()->GetSystemStacks(System.Get());
		if (TestEqual(TEXT("The system has two stacks"), SystemStacks.Num(), 2))
		{
			TestTrue(TEXT("System Spawn, then System Update"), SystemStacks[0] == FNiagaraStackHandle::SystemSpawn() && SystemStacks[1] == FNiagaraStackHandle::SystemUpdate());
			TestTrue(TEXT("With no emitter"), SystemStacks[1].IsSystemStack());
			TestTrue(TEXT("Its modules are the graph's, in order"), ReadModuleIds(SystemStacks[1]) == GetNodeIds(nullptr, ENiagaraScriptUsage::SystemUpdateScript));
		}

		UNiagaraSimulationStageBase* Stage = Api()->SimulationStages->AddSimulationStage(System.Get(), GetEmitterHandle(), UNiagaraSimulationStageGeneric::StaticClass());
		const TArray<FNiagaraStackHandle> EmitterStacks = Stacks()->GetEmitterStacks(System.Get(), GetEmitterHandle());
		TArray<ENiagaraEditApiScriptUsage> Usages;
		for (const FNiagaraStackHandle& Stack : EmitterStacks)
		{
			Usages.Add(UE::Niagara::EditApi::ToApiUsage(Stack.GetUsage()));
		}
		TestTrue(TEXT("Emitter, particle, then simulation stage stacks"), Usages == TArray<ENiagaraEditApiScriptUsage>({ ENiagaraEditApiScriptUsage::EmitterSpawn, ENiagaraEditApiScriptUsage::EmitterUpdate, ENiagaraEditApiScriptUsage::ParticleSpawn, ENiagaraEditApiScriptUsage::ParticleUpdate, ENiagaraEditApiScriptUsage::SimulationStage }));

		// The fountain's modules all come from its parent; this one is the emitter's own.
		UNiagaraScript* LocalScript = LoadScript(ScaleSpriteSizePath);
		if (LocalScript == nullptr || Stage == nullptr || EmitterStacks.Num() < 5)
		{
			AddError(TEXT("The fixture has Scale Sprite Size, a simulation stage and its stack"));
			return;
		}
		UNiagaraNodeFunctionCall* Local = UE::Niagara::AssetOperations::Private::FindScriptCall(*System, UE::Niagara::AssetOperations::AddModule(*System, FNiagaraStackHandle::ParticleUpdate(GetEmitterHandle()), *LocalScript, INDEX_NONE));
		const FNiagaraStackHandle Update = FindStack(ENiagaraEditApiScriptUsage::ParticleUpdate);
		TestTrue(TEXT("The stage's stack carries its usage id"), EmitterStacks.Last().GetUsageId().Get(FGuid()) == Stage->Script->GetUsageId());
		TestTrue(TEXT("The first is the emitter's Emitter Spawn stack"), EmitterStacks[0] == FNiagaraStackHandle::EmitterSpawn(GetEmitterHandle()));
		const TArray<FReadModule> Modules = ListModules(Update);
		const TArray<UNiagaraNodeFunctionCall*> Nodes = GetNodes(&GetEmitterHandle(), ENiagaraScriptUsage::ParticleUpdateScript);
		if (TestEqual(TEXT("One handle per module"), Modules.Num(), Nodes.Num()) && TestTrue(TEXT("The fountain updates particles"), Nodes.Num() > 0))
		{
			TestEqual(TEXT("The data knows its place"), Modules.Last().Index, Nodes.Num() - 1);
			TestTrue(TEXT("And its module"), Modules.Last().NodeId == Nodes.Last()->NodeGuid && Modules.Last().Script == Nodes.Last()->FunctionScript);
			TestTrue(TEXT("A module runs until disabled"), Modules.Last().bEnabled);
			TestTrue(TEXT("The emitter's own module is not inherited"), Local != nullptr && Modules.Last().NodeId == Local->NodeGuid && !Modules.Last().bInherited);
			TestTrue(TEXT("The parent's are"), Modules[0].bInherited);
			const FNiagaraModuleHandle SameModule = Local != nullptr ? UE::Niagara::AssetOperations::Private::MakeModuleHandle(*System, *Local) : FNiagaraModuleHandle();
			TestTrue(TEXT("Handles compare by value, as Python compares them"), FNiagaraModuleHandle::StaticStruct()->CompareScriptStruct(&Modules.Last().Handle, &SameModule, PPF_None));
		}

		const TArray<FReadModule> SpawnModules = ListModules(FindStack(ENiagaraEditApiScriptUsage::EmitterSpawn));
		const FReadModule* Inherited = SpawnModules.FindByPredicate([this](const FReadModule& Module) { return Module.NodeId == InheritedModuleId; });
		if (TestNotNull(TEXT("The parent's module is listed"), Inherited))
		{
			TestTrue(TEXT("It is inherited"), Inherited->bInherited);
			TestTrue(TEXT("It sets parameters, calling no script"), Inherited->Script == nullptr);
		}
	});

	It("Refuses a null system, an emitter it cannot read, and a stack that is gone", [this]()
	{
		TestRaised(TEXT("A null system"), [this]() { Stacks()->GetSystemStacks(nullptr); }, TEXT("System is null"));
		TestRaised(TEXT("Another system's emitter"), [this]() { Stacks()->GetEmitterStacks(System.Get(), FNiagaraEmitterHandle(GetEmitterHandle().GetInstance())); }, FString::Printf(TEXT("it has '%s'"), *GetEmitterHandle().GetName().ToString()));
		const FNiagaraEmitterHandle Lightweight = Api()->Lightweight->AddLightweightEmitter(System.Get());
		TestRaised(TEXT("A lightweight emitter"), [this, &Lightweight]() { Stacks()->GetEmitterStacks(System.Get(), Lightweight); }, TEXT("is lightweight"));

		UNiagaraSimulationStageBase* Stage = Api()->SimulationStages->AddSimulationStage(System.Get(), GetEmitterHandle(), UNiagaraSimulationStageGeneric::StaticClass());
		const FNiagaraStackHandle StageStack = FindStack(ENiagaraEditApiScriptUsage::SimulationStage, Stage != nullptr ? Stage->Script->GetUsageId() : FGuid());
		Api()->SimulationStages->RemoveSimulationStage(Stage);
		TestRaised(TEXT("A removed stage's stack"), [this, &StageStack]() { Stacks()->GetModules(System.Get(), StageStack); }, TEXT("read its stacks again"));
		TestRaised(TEXT("A handle that names no stack"), [this]() { Stacks()->GetModules(System.Get(), FNiagaraStackHandle()); }, TEXT("names no stack"));
	});

	It("Adds a module asset at an index, sets up its inputs as the stack's add menu does, and undoes in one step", [this]()
	{
		UNiagaraScript* Script = LoadScript(ScaleSpriteSizePath);
		if (!TestNotNull(TEXT("Scale Sprite Size loads"), Script))
		{
			return;
		}
		const FNiagaraStackHandle Update = FindStack(ENiagaraEditApiScriptUsage::ParticleUpdate);
		const int32 NumModules = ReadModuleIds(Update).Num();
		FNiagaraEditorTestUtilities::TScopedDelegateCounter Added(UE::Niagara::AssetOperations::OnModuleAdded());
		FReadModule Module;
		TestNotRaised(TEXT("Adding at the top"), [this, &Module, &Update, Script]()
		{
			Module = ReadModule(Stacks()->AddModule(System.Get(), Update, Script, 0, FNiagaraApiScriptVersionId()));
		});
		TestEqual(TEXT("It is one undo step"), Transactions->GetQueueLength(), 1);
		TestEqual(TEXT("Adding notifies once, inside the transaction"), Added.CountInsideTransaction, 1);
		TestEqual(TEXT("The module is at the index asked"), Module.Index, 0);
		TestTrue(TEXT("And calls the script's exposed version"), Module.Script == Script && Module.ScriptVersion.GetGuid() == Script->GetExposedVersion().VersionGuid);
		const TArray<FGuid> Ids = GetNodeIds(&GetEmitterHandle(), ENiagaraScriptUsage::ParticleUpdateScript);
		TestTrue(TEXT("The stack runs it first"), Ids.Num() == NumModules + 1 && Ids[0] == Module.NodeId);
		UNiagaraNodeFunctionCall* Node = FindNode(Module.NodeId, ENiagaraScriptUsage::ParticleUpdateScript);
		TestTrue(TEXT("Its inputs are set up as the add menu sets them"), Node != nullptr && FNiagaraStackGraphUtilities::GetStackFunctionOverrideNode(*Node) != nullptr);

		UNiagaraNodeFunctionCall* NativeNode = UE::Niagara::AssetOperations::Private::FindScriptCall(*System, UE::Niagara::AssetOperations::AddModule(*System, FNiagaraStackHandle::ParticleUpdate(GetEmitterHandle()), *Script, INDEX_NONE));
		TestTrue(TEXT("The native add sets up its inputs the same way"), NativeNode != nullptr && FNiagaraStackGraphUtilities::GetStackFunctionOverrideNode(*NativeNode) != nullptr);
		TestTrue(TEXT("Undo the native add"), GEditor->UndoTransaction());

		TestTrue(TEXT("Undo"), GEditor->UndoTransaction());
		TestEqual(TEXT("Undo removes the module and its inputs together"), GetNodeIds(&GetEmitterHandle(), ENiagaraScriptUsage::ParticleUpdateScript).Num(), NumModules);
		TestTrue(TEXT("Redo"), GEditor->RedoTransaction());
		UNiagaraNodeFunctionCall* Redone = FindNode(Module.NodeId, ENiagaraScriptUsage::ParticleUpdateScript);
		TestTrue(TEXT("Redo brings both back"), Redone != nullptr && FNiagaraStackGraphUtilities::GetStackFunctionOverrideNode(*Redone) != nullptr);
		TestEqual(TEXT("And get_module_data reads it"), Stacks()->GetModuleData(System.Get(), Module.Handle).Index, 0);
	});

	It("Leaves no view of the system behind when no editor is open", [this]()
	{
		const FNiagaraStackHandle Update = FindStack(ENiagaraEditApiScriptUsage::ParticleUpdate);
		TestNotRaised(TEXT("Adding"), [this, &Update]() { Stacks()->AddModule(System.Get(), Update, LoadScript(ScaleSpriteSizePath), -1, FNiagaraApiScriptVersionId()); });
		TestFalse(TEXT("No view of the system remains"), TNiagaraViewModelManager<UNiagaraSystem, FNiagaraSystemViewModel>::GetExistingViewModelForObject(System.Get()).IsValid());
	});

	It("Sets up the inputs through an open editor, whose matching stack lists the module once and unrelated stacks stay", [this]()
	{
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
		};
		TArray<UNiagaraStackScriptItemGroup*> Groups;
		Model->GetEmitterHandleViewModelById(GetEmitterHandle().GetId())->GetEmitterStackViewModel()->GetRootEntry()->GetUnfilteredChildrenOfType(Groups, true);
		UNiagaraStackScriptItemGroup* const* UpdateGroup = Groups.FindByPredicate([](const UNiagaraStackScriptItemGroup* Group) { return Group->GetScriptUsage() == ENiagaraScriptUsage::ParticleUpdateScript; });
		UNiagaraStackScriptItemGroup* const* SpawnGroup = Groups.FindByPredicate([](const UNiagaraStackScriptItemGroup* Group) { return Group->GetScriptUsage() == ENiagaraScriptUsage::ParticleSpawnScript; });
		if (UpdateGroup == nullptr || SpawnGroup == nullptr)
		{
			AddError(TEXT("The open editor shows the particle spawn and update stacks"));
			return;
		}
		UNiagaraStackScriptItemGroup* OpenUpdate = *UpdateGroup;
		FNiagaraEditorTestUtilities::TScopedDelegateCounter SpawnRestructures((*SpawnGroup)->OnStructureChanged());

		FReadModule Module;
		TestNotRaised(TEXT("Adding"), [this, &Module]() { Module = ReadModule(Stacks()->AddModule(System.Get(), FindStack(ENiagaraEditApiScriptUsage::ParticleUpdate), LoadScript(ScaleSpriteSizePath), -1, FNiagaraApiScriptVersionId())); });
		TArray<UNiagaraStackModuleItem*> Items;
		OpenUpdate->GetUnfilteredChildrenOfType(Items);
		const int32 NumListed = Items.FilterByPredicate([&Module](const UNiagaraStackModuleItem* Item) { return Item->GetModuleNode().NodeGuid == Module.NodeId; }).Num();
		TestEqual(TEXT("The open update stack lists it once when add_module returns"), NumListed, 1);
		UNiagaraNodeFunctionCall* Node = FindNode(Module.NodeId, ENiagaraScriptUsage::ParticleUpdateScript);
		TestTrue(TEXT("With its inputs set up"), Node != nullptr && FNiagaraStackGraphUtilities::GetStackFunctionOverrideNode(*Node) != nullptr);
		TestEqual(TEXT("The spawn stack, in the same graph, is not rebuilt"), SpawnRestructures.Count, 0);
		TestTrue(TEXT("The open editor's view is the one used"), TNiagaraViewModelManager<UNiagaraSystem, FNiagaraSystemViewModel>::GetExistingViewModelForObject(System.Get()) == Model.ToSharedPtr());
	});

	It("Calls the version asked for, and refuses one the script does not have", [this]()
	{
		UNiagaraScript* Script = LoadScript(ShapeLocationPath);
		const TArray<FNiagaraAssetVersion> Versions = Script != nullptr ? Script->GetAllAvailableVersions() : TArray<FNiagaraAssetVersion>();
		const FNiagaraAssetVersion* Other = Versions.FindByPredicate([Script](const FNiagaraAssetVersion& Version) { return Version.VersionGuid != Script->GetExposedVersion().VersionGuid; });
		if (!TestNotNull(TEXT("Shape Location has a version besides the exposed one"), Other))
		{
			return;
		}
		const FNiagaraStackHandle Spawn = FindStack(ENiagaraEditApiScriptUsage::ParticleSpawn);
		FReadModule Module;
		TestNotRaised(TEXT("Adding another version"), [this, &Module, &Spawn, Script, Other]() { Module = ReadModule(Stacks()->AddModule(System.Get(), Spawn, Script, -1, FNiagaraApiScriptVersionId(Other->VersionGuid))); });
		UNiagaraNodeFunctionCall* Node = FindNode(Module.NodeId, ENiagaraScriptUsage::ParticleSpawnScript);
		TestTrue(TEXT("The module calls it"), Node != nullptr && Node->SelectedScriptVersion == Other->VersionGuid && Module.ScriptVersion.GetGuid() == Other->VersionGuid);

		const int32 QueueLength = Transactions->GetQueueLength();
		const FNiagaraStackHandle Current = FindStack(ENiagaraEditApiScriptUsage::ParticleSpawn);
		const int32 NumModules = ReadModuleIds(Current).Num();
		TestRaised(TEXT("A version the script does not have"), [this, &Current, Script]() { Stacks()->AddModule(System.Get(), Current, Script, -1, FNiagaraApiScriptVersionId(FGuid::NewGuid())); }, TEXT("has no version"));
		TestEqual(TEXT("Nothing was added"), GetNodeIds(&GetEmitterHandle(), ENiagaraScriptUsage::ParticleSpawnScript).Num(), NumModules);
		TestEqual(TEXT("Nor an undo step recorded"), Transactions->GetQueueLength(), QueueLength);
	});

	It("Lists a script's versions lowest first, marking the exposed one, for add_module to call", [this]()
	{
		UNiagaraScript* Script = LoadScript(ShapeLocationPath);
		if (!TestNotNull(TEXT("Shape Location loads"), Script))
		{
			return;
		}
		const TArray<FNiagaraApiScriptVersion> Versions = Stacks()->GetScriptVersions(Script);
		TestEqual(TEXT("Every version is listed"), Versions.Num(), Script->GetAllAvailableVersions().Num());
		TestTrue(TEXT("Lowest first"), Algo::IsSorted(Versions, [](const FNiagaraApiScriptVersion& A, const FNiagaraApiScriptVersion& B) { return A.MajorVersion < B.MajorVersion || (A.MajorVersion == B.MajorVersion && A.MinorVersion < B.MinorVersion); }));
		const TArray<FNiagaraApiScriptVersion> Exposed = Versions.FilterByPredicate([](const FNiagaraApiScriptVersion& Version) { return Version.bExposed; });
		TestTrue(TEXT("Exactly the exposed version is marked"), Exposed.Num() == 1 && Exposed[0].Id.GetGuid() == Script->GetExposedVersion().VersionGuid);
		const FNiagaraApiScriptVersion* Other = Versions.FindByPredicate([](const FNiagaraApiScriptVersion& Version) { return !Version.bExposed; });
		if (!TestNotNull(TEXT("Shape Location has a version besides the exposed one"), Other))
		{
			return;
		}
		const FVersionedNiagaraScriptData* OtherData = Script->GetScriptData(Other->Id.GetGuid());
		TestTrue(TEXT("Its numbers are the script's"), OtherData != nullptr && OtherData->Version.MajorVersion == Other->MajorVersion && OtherData->Version.MinorVersion == Other->MinorVersion);
		TestTrue(TEXT("Its menu visibility is the script's"), OtherData != nullptr && OtherData->Version.bIsVisibleInVersionSelector == Other->bVisibleInVersionSelector);
		FReadModule Module;
		TestNotRaised(TEXT("Adding a listed version"), [this, &Module, Script, Other]() { Module = ReadModule(Stacks()->AddModule(System.Get(), FindStack(ENiagaraEditApiScriptUsage::ParticleSpawn), Script, -1, Other->Id)); });
		TestTrue(TEXT("The module calls it"), Module.ScriptVersion == Other->Id);

		FNiagaraApiCodeModuleDefinition Definition;
		FNiagaraApiCodeModuleParameter& Output = Definition.Outputs.AddDefaulted_GetRef();
		Output.Variable = FNiagaraApiVariableDescriptor::FromVariable(FNiagaraVariableBase(FNiagaraTypeDefinition::GetFloatDef(), TEXT("Particles.Mass")));
		Output.CodeName = TEXT("Mass");
		Definition.Code = TEXT("Mass = 1.0;");
		UNiagaraScript* Unversioned = Api()->CodeModules->CreateScratchModule(System.Get(), TEXT("Unversioned"), Definition);
		TestTrue(TEXT("A script without versions lists none"), Unversioned != nullptr && Stacks()->GetScriptVersions(Unversioned).IsEmpty());
		TestRaised(TEXT("A null script"), [this]() { Stacks()->GetScriptVersions(nullptr); }, TEXT("Script is null"));
	});

	It("Checks a simulation stage's writes against the version asked for, not the exposed one", [this]()
	{
		UNiagaraSimulationStageBase* Stage = Api()->SimulationStages->AddSimulationStage(System.Get(), GetEmitterHandle(), UNiagaraSimulationStageGeneric::StaticClass());
		FNiagaraApiCodeModuleDefinition Definition;
		FNiagaraApiCodeModuleParameter& Output = Definition.Outputs.AddDefaulted_GetRef();
		Output.Variable = FNiagaraApiVariableDescriptor::FromVariable(FNiagaraVariableBase(FNiagaraTypeDefinition::GetFloatDef(), TEXT("Emitter.Grid.Density")));
		Output.CodeName = TEXT("Density");
		Definition.Code = TEXT("Density = 1.0;");
		Definition.Usages = { ENiagaraEditApiScriptUsage::SimulationStage };
		UNiagaraScript* Module = nullptr;
		TestNotRaised(TEXT("Creating the module"), [this, &Module, &Definition]() { Module = Api()->CodeModules->CreateScratchModule(System.Get(), TEXT("VersionedWrite"), Definition); });
		if (Stage == nullptr || Module == nullptr)
		{
			AddError(TEXT("The fixture has a simulation stage and the code module"));
			return;
		}
		// The exposed version writes a grid's value, which a stage iterating over particles drops; version 2.0 writes the stack context, which any stage takes.
		Module->EnableVersioning();
		const FGuid GridVersion = Module->GetExposedVersion().VersionGuid;
		const FGuid ContextVersion = Module->AddNewVersion(2, 0);
		Module->ExposeVersion(ContextVersion);
		Definition.Outputs[0].Variable.Name = TEXT("StackContext.Density");
		TestNotRaised(TEXT("Writing the stack context in version 2.0"), [this, Module, &Definition]() { Api()->CodeModules->SetCodeModule(Module, Definition); });
		Module->ExposeVersion(GridVersion);

		const FNiagaraStackHandle StageStack = FindStack(ENiagaraEditApiScriptUsage::SimulationStage, Stage->Script->GetUsageId());
		TestRaised(TEXT("The exposed version"), [this, &StageStack, Module]() { Stacks()->AddModule(System.Get(), StageStack, Module, -1, FNiagaraApiScriptVersionId()); }, TEXT("does not iterate over a data interface"));
		FReadModule Added;
		TestNotRaised(TEXT("Version 2.0"), [this, &Added, &StageStack, Module, &ContextVersion]() { Added = ReadModule(Stacks()->AddModule(System.Get(), StageStack, Module, -1, FNiagaraApiScriptVersionId(ContextVersion))); });
		TestTrue(TEXT("Which the module calls"), Added.ScriptVersion.GetGuid() == ContextVersion);
		Module->ExposeVersion(ContextVersion);
		TestRaised(TEXT("Version 1.0 asked for while 2.0 is exposed"), [this, &StageStack, Module, &GridVersion]() { Stacks()->AddModule(System.Get(), StageStack, Module, -1, FNiagaraApiScriptVersionId(GridVersion)); }, TEXT("does not iterate over a data interface"));
	});

	It("Refuses scripts and places the stack cannot take, changing nothing", [this]()
	{
		UNiagaraScript* Script = LoadScript(ScaleSpriteSizePath);
		const FNiagaraStackHandle Update = FindStack(ENiagaraEditApiScriptUsage::ParticleUpdate);
		const int32 NumModules = ReadModuleIds(Update).Num();
		TestRaised(TEXT("A null script"), [this, &Update]() { Stacks()->AddModule(System.Get(), Update, nullptr, -1, FNiagaraApiScriptVersionId()); }, TEXT("Script is null"));
		TestRaised(TEXT("A script that is not a module"), [this, &Update]() { Stacks()->AddModule(System.Get(), Update, System->GetSystemSpawnScript(), -1, FNiagaraApiScriptVersionId()); }, TEXT("is not a module script"));
		TestRaised(TEXT("A stack the module does not support"), [this, Script]() { Stacks()->AddModule(System.Get(), FindStack(ENiagaraEditApiScriptUsage::SystemSpawn), Script, -1, FNiagaraApiScriptVersionId()); }, TEXT("cannot be added to the"));
		TestRaised(TEXT("An index past the end"), [this, &Update, Script, NumModules]() { Stacks()->AddModule(System.Get(), Update, Script, NumModules + 1, FNiagaraApiScriptVersionId()); }, TEXT("is outside the stack"));
		TestRaised(TEXT("A handle that names no stack"), [this, Script]() { Stacks()->AddModule(System.Get(), FNiagaraStackHandle(), Script, -1, FNiagaraApiScriptVersionId()); }, TEXT("names no stack"));
		TestEqual(TEXT("Nothing was added"), GetNodeIds(&GetEmitterHandle(), ENiagaraScriptUsage::ParticleUpdateScript).Num(), NumModules);
		TestEqual(TEXT("Nor an undo step recorded"), Transactions->GetQueueLength(), 0);
	});

	It("Joins an outer transaction when told not to record its own", [this]()
	{
		UNiagaraScript* Script = LoadScript(ScaleSpriteSizePath);
		const FNiagaraStackHandle Update = FindStack(ENiagaraEditApiScriptUsage::ParticleUpdate);
		const int32 NumModules = ReadModuleIds(Update).Num();
		FNiagaraEditorTestUtilities::TScopedDelegateCounter Added(UE::Niagara::AssetOperations::OnModuleAdded());
		{
			const FScopedTransaction Outer(NSLOCTEXT("NiagaraEditApiStacksTests", "Outer", "Outer edit"));
			TestNotRaised(TEXT("Adding without a transaction"), [this, &Update, Script]() { Stacks()->AddModule(System.Get(), Update, Script, -1, FNiagaraApiScriptVersionId(), false); });
		}
		TestEqual(TEXT("It is part of the outer transaction"), Transactions->GetQueueLength(), 1);
		TestEqual(TEXT("It notifies once, inside it"), Added.CountInsideTransaction, 1);
		TestTrue(TEXT("Undo"), GEditor->UndoTransaction());
		TestEqual(TEXT("Undoing the outer edit removes it"), GetNodeIds(&GetEmitterHandle(), ENiagaraScriptUsage::ParticleUpdateScript).Num(), NumModules);
	});

	It("Adds a Set Parameters module writing typed entries at an index, and undoes in one step", [this]()
	{
		const FLinearColor Red(1.0f, 0.0f, 0.0f, 1.0f);
		TArray<FNiagaraApiAssignmentEntry> Entries;
		Entries.AddDefaulted_GetRef().Target = FNiagaraApiVariableDescriptor::FromVariable(FNiagaraVariableBase(FNiagaraTypeDefinition::GetColorDef(), TEXT("Particles.Color")));
		Entries[0].Value = FNiagaraApiLiteral(FNiagaraTypeDefinition::GetColorDef(), FNiagaraVariant(&Red, sizeof(Red)));
		const float Two = 2.0f;
		Entries.AddDefaulted_GetRef().Target = FNiagaraApiVariableDescriptor::FromVariable(FNiagaraVariableBase(FNiagaraTypeDefinition::GetFloatDef(), TEXT("Particles.Mass")));
		Entries[1].Value = FNiagaraApiLiteral(FNiagaraTypeDefinition::GetFloatDef(), FNiagaraVariant(&Two, sizeof(Two)));

		const FNiagaraStackHandle Update = FindStack(ENiagaraEditApiScriptUsage::ParticleUpdate);
		const int32 NumModules = ReadModuleIds(Update).Num();
		FNiagaraEditorTestUtilities::TScopedDelegateCounter Added(UE::Niagara::AssetOperations::OnModuleAdded());
		FReadModule Module;
		TestNotRaised(TEXT("Adding at the top"), [this, &Module, &Update, &Entries]() { Module = ReadModule(Stacks()->AddSetParameters(System.Get(), Update, Entries, 0)); });
		TestEqual(TEXT("It is one undo step"), Transactions->GetQueueLength(), 1);
		TestEqual(TEXT("Adding notifies once, inside the transaction"), Added.CountInsideTransaction, 1);
		TestTrue(TEXT("The module is at the index asked, with no script"), Module.Index == 0 && Module.Script == nullptr);
		const TArray<FGuid> Ids = GetNodeIds(&GetEmitterHandle(), ENiagaraScriptUsage::ParticleUpdateScript);
		TestTrue(TEXT("The stack runs it first"), Ids.Num() == NumModules + 1 && Ids[0] == Module.NodeId);
		const UNiagaraNodeAssignment* Node = Cast<UNiagaraNodeAssignment>(FindNode(Module.NodeId, ENiagaraScriptUsage::ParticleUpdateScript));
		if (TestNotNull(TEXT("It is a Set Parameters module"), Node) && TestEqual(TEXT("Writing each entry"), Node->NumTargets(), 2))
		{
			TestTrue(TEXT("In the order given"), Node->GetAssignmentTarget(0).GetName() == FName("Particles.Color") && Node->GetAssignmentTarget(1).GetName() == FName("Particles.Mass"));
			TestTrue(TEXT("Holding the values given"), !Node->GetAssignmentDefaults()[0].IsEmpty() && FCString::Atof(*Node->GetAssignmentDefaults()[1]) == Two);
		}
		TestFalse(TEXT("No view of the system remains"), TNiagaraViewModelManager<UNiagaraSystem, FNiagaraSystemViewModel>::GetExistingViewModelForObject(System.Get()).IsValid());

		TestTrue(TEXT("Undo"), GEditor->UndoTransaction());
		TestEqual(TEXT("Undo removes the module"), GetNodeIds(&GetEmitterHandle(), ENiagaraScriptUsage::ParticleUpdateScript).Num(), NumModules);
		TestTrue(TEXT("Redo"), GEditor->RedoTransaction());
		TestEqual(TEXT("And get_module_data reads it again"), Stacks()->GetModuleData(System.Get(), Module.Handle).Index, 0);
	});

	It("Adds a Set Parameters module holding a copy of a data interface literal", [this]()
	{
		TStrongObjectPtr<UNiagaraDataInterfaceCurve> Source(NewObject<UNiagaraDataInterfaceCurve>(GetTransientPackage()));
		Source->Curve.AddKey(0.0f, 5.0f);
		const FNiagaraTypeDefinition CurveType(UNiagaraDataInterfaceCurve::StaticClass());
		TArray<FNiagaraApiAssignmentEntry> Entries;
		Entries.AddDefaulted_GetRef().Target = FNiagaraApiVariableDescriptor::FromVariable(FNiagaraVariableBase(CurveType, TEXT("Emitter.StacksCurve")));
		Entries[0].Value = FNiagaraApiLiteral(CurveType, FNiagaraVariant(Source.Get()));
		auto HasCopy = [this, &Source]()
		{
			TArray<UNiagaraNodeInput*> Inputs;
			CastChecked<UNiagaraScriptSource>(GetEmitterHandle().GetEmitterData()->GraphSource)->NodeGraph->GetNodesOfClass<UNiagaraNodeInput>(Inputs);
			return Inputs.ContainsByPredicate([&Source](const UNiagaraNodeInput* Input) { const UNiagaraDataInterfaceCurve* Copy = Cast<UNiagaraDataInterfaceCurve>(Input->GetDataInterface()); return Copy != nullptr && Copy != Source.Get() && Copy->Curve == Source->Curve; });
		};
		TestFalse(TEXT("The emitter has no such curve yet"), HasCopy());
		TestNotRaised(TEXT("Adding"), [this, &Entries]() { Stacks()->AddSetParameters(System.Get(), FindStack(ENiagaraEditApiScriptUsage::EmitterUpdate), Entries, -1); });
		TestTrue(TEXT("The module's input holds a copy of the curve, after its inputs were set up"), HasCopy());
		TestEqual(TEXT("It is one undo step"), Transactions->GetQueueLength(), 1);
		TestTrue(TEXT("Undo"), GEditor->UndoTransaction());
		TestFalse(TEXT("Undo removes the copy with the module"), HasCopy());
	});

	It("Refuses Set Parameters entries it cannot write, changing nothing", [this]()
	{
		const FNiagaraStackHandle Update = FindStack(ENiagaraEditApiScriptUsage::ParticleUpdate);
		const int32 NumModules = ReadModuleIds(Update).Num();
		const float One = 1.0f;
		FNiagaraApiAssignmentEntry Mass;
		Mass.Target = FNiagaraApiVariableDescriptor::FromVariable(FNiagaraVariableBase(FNiagaraTypeDefinition::GetFloatDef(), TEXT("Particles.Mass")));
		Mass.Value = FNiagaraApiLiteral(FNiagaraTypeDefinition::GetFloatDef(), FNiagaraVariant(&One, sizeof(One)));
		FNiagaraApiAssignmentEntry FloatForColor = Mass;
		FloatForColor.Target = FNiagaraApiVariableDescriptor::FromVariable(FNiagaraVariableBase(FNiagaraTypeDefinition::GetColorDef(), TEXT("Particles.Color")));
		FNiagaraApiAssignmentEntry NoValue = Mass;
		NoValue.Value = FNiagaraApiLiteral();
		FNiagaraApiAssignmentEntry NoNamespace = Mass;
		NoNamespace.Target.Name = TEXT("Mass");

		TestRaised(TEXT("A null system"), [this, &Update, &Mass]() { Stacks()->AddSetParameters(nullptr, Update, { Mass }, -1); }, TEXT("System is null"));
		TestRaised(TEXT("No entries"), [this, &Update]() { Stacks()->AddSetParameters(System.Get(), Update, {}, -1); }, TEXT("at least one entry"));
		TestRaised(TEXT("A value of another type"), [this, &Update, &FloatForColor]() { Stacks()->AddSetParameters(System.Get(), Update, { FloatForColor }, -1); }, TEXT("exactly the type"));
		TestRaised(TEXT("An entry without a value"), [this, &Update, &Mass, &NoValue]() { Stacks()->AddSetParameters(System.Get(), Update, { Mass, NoValue }, -1); }, TEXT("entry 1"));
		TestRaised(TEXT("A parameter written twice"), [this, &Update, &Mass]() { Stacks()->AddSetParameters(System.Get(), Update, { Mass, Mass }, -1); }, TEXT("more than once"));
		TestRaised(TEXT("A parameter without a namespace"), [this, &Update, &NoNamespace]() { Stacks()->AddSetParameters(System.Get(), Update, { NoNamespace }, -1); }, TEXT("with its namespace"));
		TestRaised(TEXT("An index past the end"), [this, &Update, &Mass, NumModules]() { Stacks()->AddSetParameters(System.Get(), Update, { Mass }, NumModules + 1); }, TEXT("is outside the stack"));
		TestEqual(TEXT("Nothing was added"), GetNodeIds(&GetEmitterHandle(), ENiagaraScriptUsage::ParticleUpdateScript).Num(), NumModules);
		TestEqual(TEXT("Nor an undo step recorded"), Transactions->GetQueueLength(), 0);

		{
			const FScopedTransaction Outer(NSLOCTEXT("NiagaraEditApiStacksTests", "OuterSetParameters", "Outer edit"));
			TestNotRaised(TEXT("Adding without a transaction"), [this, &Update, &Mass]() { Stacks()->AddSetParameters(System.Get(), Update, { Mass }, -1, false); });
		}
		TestEqual(TEXT("Told not to record its own, it joins the outer transaction"), Transactions->GetQueueLength(), 1);
	});

	It("Adds and removes Set Parameters entries, each in one undo step, and lists them on the module", [this]()
	{
		const float One = 1.0f;
		const FLinearColor Red(1.0f, 0.0f, 0.0f, 1.0f);
		FNiagaraApiAssignmentEntry Mass;
		Mass.Target = FNiagaraApiVariableDescriptor::FromVariable(FNiagaraVariableBase(FNiagaraTypeDefinition::GetFloatDef(), TEXT("Particles.Mass")));
		Mass.Value = FNiagaraApiLiteral(FNiagaraTypeDefinition::GetFloatDef(), FNiagaraVariant(&One, sizeof(One)));
		FNiagaraApiAssignmentEntry Color;
		Color.Target = FNiagaraApiVariableDescriptor::FromVariable(FNiagaraVariableBase(FNiagaraTypeDefinition::GetColorDef(), TEXT("Particles.Color")));
		Color.Value = FNiagaraApiLiteral(FNiagaraTypeDefinition::GetColorDef(), FNiagaraVariant(&Red, sizeof(Red)));
		const FNiagaraStackHandle Update = FindStack(ENiagaraEditApiScriptUsage::ParticleUpdate);
		FReadModule Module = ReadModule(Stacks()->AddSetParameters(System.Get(), Update, { Mass }, -1));
		TestTrue(TEXT("The data lists what the module writes"), Module.Targets.Num() == 1 && Module.Targets[0].Name == FName("Particles.Mass"));
		TestTrue(TEXT("A module calling a script writes no targets"), ListModules(Update)[0].Targets.IsEmpty());
		Transactions->Reset(NSLOCTEXT("NiagaraEditApiStacksTests", "EntriesReady", "Set Parameters module added"));

		FNiagaraEditorTestUtilities::TScopedDelegateCounter EntryAdded(UE::Niagara::AssetOperations::OnSetParametersEntryAdded());
		TestNotRaised(TEXT("Adding an entry"), [this, &Module, &Color]() { Stacks()->AddSetParametersEntry(System.Get(), Module.Handle, Color); });
		Module = ReadModule(Module.Handle);
		TestEqual(TEXT("It notifies open views once"), EntryAdded.Count, 1);
		TestTrue(TEXT("It is written after the others"), Module.Targets.Num() == 2 && Module.Targets[1].Name == FName("Particles.Color"));
		const UNiagaraNodeAssignment* Node = Cast<UNiagaraNodeAssignment>(FindNode(Module.NodeId, ENiagaraScriptUsage::ParticleUpdateScript));
		TestTrue(TEXT("Holding the value given"), Node != nullptr && Node->NumTargets() == 2 && !Node->GetAssignmentDefaults()[1].IsEmpty());
		TestEqual(TEXT("Adding is one undo step"), Transactions->GetQueueLength(), 1);

		TestNotRaised(TEXT("Removing an entry"), [this, &Module, &Mass]() { Stacks()->RemoveSetParametersEntry(System.Get(), Module.Handle, Mass.Target); });
		Module = ReadModule(Module.Handle);
		TestTrue(TEXT("The others stay"), Module.Targets.Num() == 1 && Module.Targets[0].Name == FName("Particles.Color"));
		TestEqual(TEXT("Removing is one undo step"), Transactions->GetQueueLength(), 2);

		TestTrue(TEXT("Undo"), GEditor->UndoTransaction());
		TestEqual(TEXT("Undo writes the removed entry again"), Stacks()->GetModuleData(System.Get(), Module.Handle).Targets.Num(), 2);
		TestTrue(TEXT("Undo"), GEditor->UndoTransaction());
		TestEqual(TEXT("And then drops the added one"), Stacks()->GetModuleData(System.Get(), Module.Handle).Targets.Num(), 1);

		TestNotRaised(TEXT("Removing the last entry"), [this, &Module, &Mass]()
		{
			Stacks()->RemoveSetParametersEntry(System.Get(), Module.Handle, Mass.Target);
		});
		Module = ReadModule(Module.Handle);
		TestTrue(TEXT("Leaves an empty module in the stack"), Module.Targets.IsEmpty() && GetNodeIds(&GetEmitterHandle(), ENiagaraScriptUsage::ParticleUpdateScript).Contains(Module.NodeId));
	});

	It("Refuses Set Parameters entries it cannot add or remove, changing nothing", [this]()
	{
		const float One = 1.0f;
		FNiagaraApiAssignmentEntry Mass;
		Mass.Target = FNiagaraApiVariableDescriptor::FromVariable(FNiagaraVariableBase(FNiagaraTypeDefinition::GetFloatDef(), TEXT("Particles.Mass")));
		Mass.Value = FNiagaraApiLiteral(FNiagaraTypeDefinition::GetFloatDef(), FNiagaraVariant(&One, sizeof(One)));
		FNiagaraApiAssignmentEntry FloatForColor = Mass;
		FloatForColor.Target = FNiagaraApiVariableDescriptor::FromVariable(FNiagaraVariableBase(FNiagaraTypeDefinition::GetColorDef(), TEXT("Particles.Color")));
		FNiagaraApiVariableDescriptor MassAsColor = Mass.Target;
		MassAsColor.Type = FloatForColor.Target.Type;
		const FNiagaraStackHandle Update = FindStack(ENiagaraEditApiScriptUsage::ParticleUpdate);
		const FNiagaraStackHandle Spawn = FindStack(ENiagaraEditApiScriptUsage::EmitterSpawn);
		const FReadModule Module = ReadModule(Stacks()->AddSetParameters(System.Get(), Update, { Mass }, -1));
		const FNiagaraModuleHandle ScriptModule = Stacks()->GetModules(System.Get(), Update)[0];
		const FNiagaraModuleHandle Inherited = FindModuleHandle(Spawn, InheritedModuleId);
		Transactions->Reset(NSLOCTEXT("NiagaraEditApiStacksTests", "RefusalsReady", "Set Parameters module added"));

		TestRaised(TEXT("A parameter it writes already"), [this, &Module, &Mass]() { Stacks()->AddSetParametersEntry(System.Get(), Module.Handle, Mass); }, TEXT("already writes"));
		TestRaised(TEXT("A value of another type"), [this, &Module, &FloatForColor]() { Stacks()->AddSetParametersEntry(System.Get(), Module.Handle, FloatForColor); }, TEXT("exactly the type"));
		TestRaised(TEXT("A module calling a script"), [this, &ScriptModule, &FloatForColor]() { Stacks()->AddSetParametersEntry(System.Get(), ScriptModule, FloatForColor); }, TEXT("calls a script"));
		TestRaised(TEXT("Adding to an inherited module"), [this, &Inherited, &Mass]() { Stacks()->AddSetParametersEntry(System.Get(), Inherited, Mass); }, TEXT("comes from the emitter's parent"));
		TestRaised(TEXT("A target it does not write"), [this, &Module, &FloatForColor]() { Stacks()->RemoveSetParametersEntry(System.Get(), Module.Handle, FloatForColor.Target); }, TEXT("does not write"));
		TestRaised(TEXT("A target of another type"), [this, &Module, &MassAsColor]() { Stacks()->RemoveSetParametersEntry(System.Get(), Module.Handle, MassAsColor); }, TEXT("writes 'Particles.Mass' as a"));
		TestRaised(TEXT("Removing from an inherited module"), [this, &Inherited]() { Stacks()->RemoveSetParametersEntry(System.Get(), Inherited, FNiagaraApiVariableDescriptor::FromVariable(FNiagaraVariableBase(FNiagaraTypeDefinition::GetFloatDef(), TEXT("Emitter.InheritedValue")))); }, TEXT("comes from the emitter's parent"));
		TestEqual(TEXT("The module still writes only its entry"), Stacks()->GetModuleData(System.Get(), Module.Handle).Targets.Num(), 1);
		TestEqual(TEXT("Nor an undo step recorded"), Transactions->GetQueueLength(), 0);
	});

	It("Enables and disables a module in one undo step", [this]()
	{
		const FNiagaraStackHandle Update = FindStack(ENiagaraEditApiScriptUsage::ParticleUpdate);
		const TArray<FReadModule> Modules = ListModules(Update);
		if (Modules.IsEmpty())
		{
			AddError(TEXT("The fixture's particle update stack has modules"));
			return;
		}
		const FNiagaraModuleHandle Module = Modules.Last().Handle;
		FNiagaraEditorTestUtilities::TScopedDelegateCounter Changed(UE::Niagara::AssetOperations::OnModuleEnabledChanged());
		TestNotRaised(TEXT("Disabling"), [this, &Module]() { Stacks()->SetModuleEnabled(System.Get(), Module, false); });
		TestTrue(TEXT("It reads back disabled"), !Stacks()->GetModuleData(System.Get(), Module).bEnabled);
		TestEqual(TEXT("It notifies once, inside the transaction"), Changed.CountInsideTransaction, 1);
		TestEqual(TEXT("It is one undo step"), Transactions->GetQueueLength(), 1);
		TestTrue(TEXT("Undo"), GEditor->UndoTransaction());
		TestTrue(TEXT("Undo enables it again"), Stacks()->GetModuleData(System.Get(), Module).bEnabled);
	});

	It("Removes a module, and refuses an inherited one or one already gone", [this]()
	{
		UNiagaraScript* LocalScript = LoadScript(ScaleSpriteSizePath);
		if (LocalScript == nullptr)
		{
			AddError(TEXT("Scale Sprite Size loads"));
			return;
		}
		UNiagaraNodeFunctionCall* Local = UE::Niagara::AssetOperations::Private::FindScriptCall(*System, UE::Niagara::AssetOperations::AddModule(*System, FNiagaraStackHandle::ParticleUpdate(GetEmitterHandle()), *LocalScript, INDEX_NONE));
		Transactions->Reset(NSLOCTEXT("NiagaraEditApiStacksTests", "LocalAdded", "Local module added"));
		const FNiagaraStackHandle Update = FindStack(ENiagaraEditApiScriptUsage::ParticleUpdate);
		const TArray<FReadModule> Modules = ListModules(Update);
		if (Modules.IsEmpty())
		{
			AddError(TEXT("The particle update stack lists the emitter's own module"));
			return;
		}
		const FNiagaraModuleHandle Module = Modules.Last().Handle;
		const FGuid NodeId = Modules.Last().NodeId;
		TestTrue(TEXT("The emitter's own module is last"), Local != nullptr && NodeId == Local->NodeGuid);
		FNiagaraEditorTestUtilities::TScopedDelegateCounter Removed(UE::Niagara::AssetOperations::OnModuleRemoved());
		TestNotRaised(TEXT("Removing"), [this, &Module]() { Stacks()->RemoveModule(System.Get(), Module); });
		TestFalse(TEXT("The stack no longer runs it"), GetNodeIds(&GetEmitterHandle(), ENiagaraScriptUsage::ParticleUpdateScript).Contains(NodeId));
		TestEqual(TEXT("It notifies once, inside the transaction"), Removed.CountInsideTransaction, 1);
		TestEqual(TEXT("It is one undo step"), Transactions->GetQueueLength(), 1);
		TestRaised(TEXT("Reading a removed module"), [this, &Module]() { Stacks()->GetModuleData(System.Get(), Module); }, TEXT("does not have the module"));
		TestRaised(TEXT("Removing it again"), [this, &Module]() { Stacks()->RemoveModule(System.Get(), Module); }, TEXT("does not have the module"));
		TestRaised(TEXT("A handle that names no module"), [this]() { Stacks()->GetModuleData(System.Get(), FNiagaraModuleHandle()); }, TEXT("names no module"));

		const FNiagaraModuleHandle Inherited = FindModuleHandle(FindStack(ENiagaraEditApiScriptUsage::EmitterSpawn), InheritedModuleId);
		TestRaised(TEXT("An inherited module"), [this, &Inherited]() { Stacks()->RemoveModule(System.Get(), Inherited); }, TEXT("comes from the emitter's parent"));
		TestTrue(TEXT("The inherited module stays"), GetNodeIds(&GetEmitterHandle(), ENiagaraScriptUsage::EmitterSpawnScript).Contains(InheritedModuleId));
		TestTrue(TEXT("Undo"), GEditor->UndoTransaction());
		TestTrue(TEXT("Undo brings the removed module back"), GetNodeIds(&GetEmitterHandle(), ENiagaraScriptUsage::ParticleUpdateScript).Contains(NodeId));
		TestNotRaised(TEXT("The handle names the module again after the undo"), [this, &Module]() { Stacks()->GetModuleData(System.Get(), Module); });
	});

	It("Moves a module within its stack in one undo step, and refuses an index outside it or an inherited module", [this]()
	{
		UNiagaraScript* LocalScript = LoadScript(ScaleSpriteSizePath);
		if (LocalScript == nullptr)
		{
			AddError(TEXT("Scale Sprite Size loads"));
			return;
		}

		const FNiagaraStackHandle Update = FindStack(ENiagaraEditApiScriptUsage::ParticleUpdate);
		const FNiagaraModuleHandle First = UE::Niagara::AssetOperations::AddModule(*System, FNiagaraStackHandle::ParticleUpdate(GetEmitterHandle()), *LocalScript, INDEX_NONE);
		const FNiagaraModuleHandle Second = UE::Niagara::AssetOperations::AddModule(*System, FNiagaraStackHandle::ParticleUpdate(GetEmitterHandle()), *LocalScript, INDEX_NONE);
		Transactions->Reset(NSLOCTEXT("NiagaraEditApiStacksTests", "LocalModulesAdded", "Local modules added"));
		const TArray<FGuid> Before = ReadModuleIds(Update);
		if (!TestTrue(TEXT("The emitter's own two modules are last"), First.IsValid() && Second.IsValid() && Before.Num() >= 2))
		{
			return;
		}

		const int32 FirstIndex = Before.Num() - 2;
		FNiagaraEditorTestUtilities::TScopedDelegateCounter Moved(UE::Niagara::AssetOperations::OnModuleMoved());
		auto MoveSecond = [this, &Second](int32 Index)
		{
			Stacks()->MoveModule(System.Get(), Second, Index);
		};

		TestNotRaised(TEXT("Moving the second ahead of the first"), [&MoveSecond, FirstIndex]()
		{
			MoveSecond(FirstIndex);
		});

		TArray<FGuid> Expected = Before;
		Expected.Swap(FirstIndex, FirstIndex + 1);
		TestTrue(TEXT("They run in the new order"), ReadModuleIds(Update) == Expected);
		TestEqual(TEXT("The handle reads its new place"), ReadModule(Second).Index, FirstIndex);
		TestEqual(TEXT("It notifies once, inside the transaction"), Moved.CountInsideTransaction, 1);
		TestEqual(TEXT("It is one undo step"), Transactions->GetQueueLength(), 1);

		TestNotRaised(TEXT("Moving it to where it is"), [&MoveSecond, FirstIndex]()
		{
			MoveSecond(FirstIndex);
		});

		TestEqual(TEXT("Records nothing"), Transactions->GetQueueLength(), 1);
		TestEqual(TEXT("Notifies nothing"), Moved.Count, 1);
		TestRaised(TEXT("An index past the last module"), [&MoveSecond, &Before]()
		{
			MoveSecond(Before.Num());
		}, TEXT("so the index is -1 for last or 0 to"));

		TestRaised(TEXT("A negative index other than -1"), [&MoveSecond]()
		{
			MoveSecond(-2);
		}, TEXT("so the index is -1 for last or 0 to"));

		const FNiagaraStackHandle EmitterSpawn = FindStack(ENiagaraEditApiScriptUsage::EmitterSpawn);
		const TArray<FGuid> EmitterSpawnBefore = ReadModuleIds(EmitterSpawn);
		const FNiagaraModuleHandle Inherited = FindModuleHandle(EmitterSpawn, InheritedModuleId);
		TestRaised(TEXT("An inherited module"), [this, &Inherited]()
		{
			Stacks()->MoveModule(System.Get(), Inherited, -1);
		}, TEXT("comes from the emitter's parent"));

		TestTrue(TEXT("Refusals keep the order"), ReadModuleIds(Update) == Expected && ReadModuleIds(EmitterSpawn) == EmitterSpawnBefore);
		TestEqual(TEXT("Refusals notify nothing"), Moved.Count, 1);

		TestTrue(TEXT("Undo"), GEditor->UndoTransaction());
		TestTrue(TEXT("Undo restores the order"), ReadModuleIds(Update) == Before);
	});
	It("Removing a Set Parameters module with no editor open clears what read its target, in the same undo step", [this]()
	{
		const FNiagaraVariable Color(FNiagaraTypeDefinition::GetColorDef(), FName("Particles.StacksRemovalColor"));
		const FVersionedNiagaraEmitter Instance = GetEmitterHandle().GetInstance();
		UNiagaraSpriteRendererProperties* Sprite = NewObject<UNiagaraSpriteRendererProperties>(Instance.Emitter, NAME_None, RF_Transactional);
		Instance.Emitter->AddRenderer(Sprite, Instance.Version);
		UNiagaraGraph* Graph = CastChecked<UNiagaraScriptSource>(GetEmitterHandle().GetEmitterData()->GraphSource)->NodeGraph;
		UNiagaraNodeAssignment* Write = FNiagaraStackGraphUtilities::AddParameterModuleToStack({ Color }, *Graph->FindOutputNode(ENiagaraScriptUsage::ParticleUpdateScript), INDEX_NONE, { FString() });
		if (!TestNotNull(TEXT("The Set Parameters module is added"), Write) || !TestTrue(TEXT("The sprite binds the colour"), UE::Niagara::AssetOperations::SetParameterBinding(*Sprite, Sprite->ColorBinding, Color, false)))
		{
			return;
		}
		Transactions->Reset(NSLOCTEXT("NiagaraEditApiStacksTests", "ColourBound", "Colour bound"));
		const FNiagaraStackHandle Update = FindStack(ENiagaraEditApiScriptUsage::ParticleUpdate);
		const FNiagaraModuleHandle Module = FindModuleHandle(Update, Write->NodeGuid);
		TestNotRaised(TEXT("Removing"), [this, &Module]() { Stacks()->RemoveModule(System.Get(), Module); });
		TestTrue(TEXT("The binding is reset"), UE::Niagara::AssetOperations::IsParameterBindingAtDefault(*Sprite, Sprite->ColorBinding));
		TestFalse(TEXT("No view of the system was needed"), TNiagaraViewModelManager<UNiagaraSystem, FNiagaraSystemViewModel>::GetExistingViewModelForObject(System.Get()).IsValid());
		TestEqual(TEXT("It is one undo step"), Transactions->GetQueueLength(), 1);
		TestTrue(TEXT("Undo"), GEditor->UndoTransaction());
		TestEqual(TEXT("Undo restores the binding"), Sprite->ColorBinding.GetParamMapBindableVariable().GetName(), Color.GetName());
	});
}

BEGIN_DEFINE_SPEC(FNiagaraEditApiStackInputsSpec, "Niagara.Editor.EditApi.Stacks.Inputs", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	TStrongObjectPtr<UNiagaraEmitter> BaseEmitter;
	TStrongObjectPtr<UNiagaraSystem> System;
	TUniquePtr<FNiagaraEditorTestUtilities::FScopedTestTransactionBuffer> Transactions;

	/** Script errors Call raised, which Python turns into exceptions. */
	FString CaptureScriptErrors(TFunction<void()>&& Call)
	{
		// The capture claims the error but ThrowScriptException still logs it, and these errors are expected.
		LOG_SCOPE_VERBOSITY_OVERRIDE(LogScript, ELogVerbosity::Error);
		FScopedScriptExceptionCapture Capture;
		FScopedScriptExceptionCapture::CallWithinScriptContext(MoveTemp(Call));
		return Capture.GetCapturedMessage();
	}

	void TestRaised(const TCHAR* What, TFunction<void()>&& Call, const FString& Needle)
	{
		const FString Error = CaptureScriptErrors(MoveTemp(Call));
		TestTrue(FString::Printf(TEXT("%s raises mentioning '%s': %s"), What, *Needle, *Error), !Error.IsEmpty() && Error.Contains(Needle));
	}

	void TestNotRaised(const TCHAR* What, TFunction<void()>&& Call)
	{
		const FString Error = CaptureScriptErrors(MoveTemp(Call));
		TestTrue(FString::Printf(TEXT("%s raises nothing: %s"), What, *Error), Error.IsEmpty());
	}

	/** An input's handle beside the data read for it, as a script holds the two. */
	struct FReadInput : public FNiagaraApiInputData
	{
		FReadInput() = default;

		FReadInput(FNiagaraApiInputData&& InData, const FNiagaraScriptCallInputHandle& InHandle)
			: FNiagaraApiInputData(MoveTemp(InData))
			, Handle(InHandle)
		{
		}

		FNiagaraScriptCallInputHandle Handle;
	};

	/** get_input_data, expected to succeed. */
	FReadInput ReadInput(const FNiagaraScriptCallInputHandle& Input)
	{
		FNiagaraApiInputData Data;
		TestNotRaised(TEXT("Reading the input's data"), [this, &Data, &Input]()
		{
			Data = NiagaraEditApiStacksTestsPrivate::Stacks()->GetInputData(System.Get(), Input);
		});

		return FReadInput(MoveTemp(Data), Input);
	}

	/** Every input the module or dynamic input lists, each with its data. */
	TArray<FReadInput> ListInputs(const FNiagaraScriptCallHandle& ScriptCall)
	{
		TArray<FReadInput> ModuleInputs;
		for (const FNiagaraScriptCallInputHandle& Input : NiagaraEditApiStacksTestsPrivate::Stacks()->GetInputs(System.Get(), ScriptCall))
		{
			ModuleInputs.Add(ReadInput(Input));
		}

		return ModuleInputs;
	}

	/** set_input_value, expected to succeed; returns the input read again. */
	FReadInput SetValue(const TCHAR* What, const FNiagaraScriptCallInputHandle& Input, const FNiagaraApiLiteral& Value, bool bShouldTransact = true)
	{
		TestNotRaised(What, [this, &Input, &Value, bShouldTransact]()
		{
			NiagaraEditApiStacksTestsPrivate::Stacks()->SetInputValue(System.Get(), Input, Value, bShouldTransact);
		});
		return ReadInput(Input);
	}

	void TestSetValueRaised(const TCHAR* What, UNiagaraSystem* InSystem, const FNiagaraScriptCallInputHandle& Input, const FNiagaraApiLiteral& Value, const FString& Needle)
	{
		TestRaised(What, [InSystem, &Input, &Value]()
		{
			NiagaraEditApiStacksTestsPrivate::Stacks()->SetInputValue(InSystem, Input, Value);
		}, Needle);
	}

	/** get_input_value, expected to succeed. */
	FNiagaraApiLiteral GetValue(const FNiagaraScriptCallInputHandle& Input)
	{
		FNiagaraApiLiteral Result;
		TestNotRaised(TEXT("Reading the value"), [this, &Result, &Input]()
		{
			Result = NiagaraEditApiStacksTestsPrivate::Stacks()->GetInputValue(System.Get(), Input);
		});
		return Result;
	}

	/** The data interface the system holds for the input, read natively, which the Edit API only ever hands out copies of. */
	const UNiagaraDataInterface* GetHeldDataInterface(const FNiagaraScriptCallInputHandle& Input) const
	{
		const TOptional<FNiagaraScriptCallInputValue> Value = UE::Niagara::AssetOperations::GetInputValue(*System, Input);
		return Value.IsSet() ? Value->DataInterface.Get() : nullptr;
	}

	/** reset_input or reset_input_to_base, expected to succeed; returns the input read again. */
	FReadInput Reset(const TCHAR* What, const FNiagaraScriptCallInputHandle& Input, bool bToBase = false)
	{
		TestNotRaised(What, [this, &Input, bToBase]()
		{
			UNiagaraEditApiStacks* Area = NiagaraEditApiStacksTestsPrivate::Stacks();
			if (bToBase)
			{
				Area->ResetInputToBase(System.Get(), Input);
			}
			else
			{
				Area->ResetInput(System.Get(), Input);
			}
		});
		return ReadInput(Input);
	}

	const FNiagaraEmitterHandle& GetEmitterHandle() const
	{
		return System->GetEmitterHandles()[0];
	}

	TOptional<FReadInput> FindInput(const FNiagaraScriptCallHandle& ScriptCall, FName Name)
	{
		const TArray<FReadInput> ModuleInputs = ListInputs(ScriptCall);
		const FReadInput* Found = ModuleInputs.FindByPredicate([Name](const FNiagaraApiInputData& Input)
		{
			return Input.Name == Name;
		});
		return Found != nullptr ? TOptional<FReadInput>(*Found) : TOptional<FReadInput>();
	}

	/** The first input of that name among the stack's modules, as a script finds one. */
	TOptional<FReadInput> FindInput(const FNiagaraStackHandle& Stack, FName Name)
	{
		for (const FNiagaraModuleHandle& Module : NiagaraEditApiStacksTestsPrivate::Stacks()->GetModules(System.Get(), Stack))
		{
			if (TOptional<FReadInput> Input = FindInput(Module, Name))
			{
				return Input;
			}
		}

		return TOptional<FReadInput>();
	}

	FNiagaraModuleHandle AddModule(const FNiagaraStackHandle& Stack, const TCHAR* ScriptPath)
	{
		return NiagaraEditApiStacksTestsPrivate::Stacks()->AddModule(System.Get(), Stack, NiagaraEditApiStacksTestsPrivate::LoadScript(ScriptPath), -1, FNiagaraApiScriptVersionId());
	}

	/** A static switch's value, whether the switch is an enum or an integer. */
	int32 GetSwitchValue(const FReadInput& Switch) const
	{
		return NiagaraEditApiStacksTestsPrivate::ReadConstant<FNiagaraInt32>(Switch).Value;
	}

	FNiagaraApiLiteral MakeSwitchValue(const FReadInput& Switch, int32 Value) const
	{
		UNiagaraEditApiLiterals* Area = NiagaraEditApiStacksTestsPrivate::Literals();
		UEnum* Enum = Cast<UEnum>(Switch.Type.ClassStructOrEnum);
		return Enum != nullptr ? Area->MakeEnum(Enum, Value) : Area->MakeInt(Value);
	}

	/** The override pin of Input, emptied of whatever supplied it; null when the system does not have its call. */
	UEdGraphPin* ClearInputOverride(const FNiagaraScriptCallInputHandle& Input)
	{
		UNiagaraNodeFunctionCall* Owner = NiagaraAssetOperationsTests::NodeOf(*System, Input.GetScriptCall());
		if (Owner == nullptr)
		{
			return nullptr;
		}

		const FNiagaraParameterHandle Aliased = FNiagaraParameterHandle::CreateAliasedModuleParameterHandle(FNiagaraParameterHandle(Input.GetName()), Owner);
		UEdGraphPin& Pin = FNiagaraStackGraphUtilities::GetOrCreateStackFunctionInputOverridePin(*Owner, Aliased, Input.GetType(), FGuid(), FGuid());
		if (Pin.LinkedTo.Num() > 0)
		{
			FNiagaraStackGraphUtilities::RemoveNodesForStackFunctionInputOverridePin(Pin);
		}

		return &Pin;
	}

	/** Has Uniform Ranged Float supply Input, authored in the graph as fixture setup, and returns its handle. */
	FNiagaraDynamicInputHandle SetDynamicInput(const FNiagaraScriptCallInputHandle& Input)
	{
		UEdGraphPin* Pin = ClearInputOverride(Input);
		UNiagaraNodeFunctionCall* DynamicInput = nullptr;
		if (Pin != nullptr)
		{
			FNiagaraStackGraphUtilities::SetDynamicInputForFunctionInput(*Pin, NiagaraEditApiStacksTestsPrivate::LoadScript(NiagaraEditApiStacksTestsPrivate::UniformRangedFloatPath), DynamicInput);
		}

		Transactions->Reset();
		return DynamicInput != nullptr ? NiagaraAssetOperationsTests::DynamicInputOf(*System, *DynamicInput) : FNiagaraDynamicInputHandle();
	}
END_DEFINE_SPEC(FNiagaraEditApiStackInputsSpec)

void FNiagaraEditApiStackInputsSpec::Define()
{
	using namespace NiagaraEditApiStacksTestsPrivate;

	BeforeEach([this]()
	{
		Transactions = MakeUnique<FNiagaraEditorTestUtilities::FScopedTestTransactionBuffer>();
		UNiagaraEmitter* Template = LoadObject<UNiagaraEmitter>(nullptr, TEXT("/Niagara/DefaultAssets/Templates/Emitters/Fountain.Fountain"));
		BaseEmitter.Reset(Template != nullptr ? CastChecked<UNiagaraEmitter>(StaticDuplicateObject(Template, GetTransientPackage(), NAME_None, RF_Transient | RF_Transactional)) : FNiagaraEditorTestUtilities::CreateEmptyTestEmitter());
		// Only an inheritable emitter stays the copy's parent, which gives the system's emitter values to reset to.
		BaseEmitter->bIsInheritable = true;
		System.Reset(FNiagaraEditorTestUtilities::CreateTestSystemForEmitter(BaseEmitter.Get()));
		Transactions->Reset();
	});

	AfterEach([this]()
	{
		System->KillAllActiveCompilations();
		// The shared merge cache must not retain keys for transient fixture emitters after teardown.
		FNiagaraScriptMergeManager::Get()->ClearMergeAdapterCache();
		System.Reset();
		BaseEmitter.Reset();
		Transactions.Reset();
	});

	It("Lists a module's inputs by name and type with the value each holds", [this]()
	{
		const FNiagaraStackHandle Update = FNiagaraStackHandle::EmitterUpdate(GetEmitterHandle());
		const TArray<FNiagaraModuleHandle> Modules = Stacks()->GetModules(System.Get(), Update);
		const FNiagaraModuleHandle* SpawnRateModule = Modules.FindByPredicate([this](const FNiagaraModuleHandle& Module)
		{
			return FindInput(Module, "SpawnRate").IsSet();
		});
		if (!TestNotNull(TEXT("The fountain has a module with a SpawnRate input"), SpawnRateModule))
		{
			return;
		}

		TestTrue(TEXT("It lists the handles the native operations list"), Stacks()->GetInputs(System.Get(), *SpawnRateModule) == UE::Niagara::AssetOperations::GetInputs(*System, *SpawnRateModule));

		const FReadInput SpawnRate = *FindInput(*SpawnRateModule, "SpawnRate");
		TestTrue(TEXT("It is a float"), SpawnRate.Type.ClassStructOrEnum == FNiagaraTypeDefinition::GetFloatDef().GetStruct());
		TestTrue(TEXT("Not a static switch"), !SpawnRate.bStaticSwitch);
		TestTrue(TEXT("Holding a constant"), SpawnRate.Value.Mode == ENiagaraScriptCallInputValueMode::Local);
		const float Listed = ReadFloat(SpawnRate);
		TestTrue(TEXT("The fountain spawns particles"), Listed > 0.0f);
		TestEqual(TEXT("get_input_value reads what get_input_data reports"), Literals()->GetFloat(GetValue(SpawnRate.Handle)), Listed);
		TestTrue(TEXT("An inherited value the emitter has not changed has nothing to reset to"), !SpawnRate.bCanResetToBase);
	});

	It("Sets a constant, reads it back, undoes in one step, and resets to the parent emitter's value", [this]()
	{
		const TOptional<FReadInput> SpawnRate = FindInput(FNiagaraStackHandle::EmitterUpdate(GetEmitterHandle()), "SpawnRate");
		if (!TestTrue(TEXT("The fountain has a SpawnRate input"), SpawnRate.IsSet()))
		{
			return;
		}

		const float Original = ReadFloat(*SpawnRate);
		const float Edited = Original + 25.0f;
		const FReadInput Set = SetValue(TEXT("Setting"), SpawnRate->Handle, Literals()->MakeFloat(Edited));
		TestEqual(TEXT("It is one undo step"), Transactions->GetQueueLength(), 1);
		TestTrue(TEXT("The input read again holds the constant"), Set.Value.Mode == ENiagaraScriptCallInputValueMode::Local && ReadFloat(Set) == Edited);
		TestTrue(TEXT("It now differs from the parent emitter's"), Set.bCanResetToBase);
		TestEqual(TEXT("A later read agrees"), Literals()->GetFloat(GetValue(SpawnRate->Handle)), Edited);

		TestTrue(TEXT("Undo"), Transactions->Undo());
		TestEqual(TEXT("Undo restores the value"), Literals()->GetFloat(GetValue(SpawnRate->Handle)), Original);
		TestTrue(TEXT("Redo"), Transactions->Redo());
		TestEqual(TEXT("Redo sets the constant again"), Literals()->GetFloat(GetValue(SpawnRate->Handle)), Edited);

		const FReadInput ResetInput = Reset(TEXT("Resetting to the parent's"), SpawnRate->Handle, true);
		TestTrue(TEXT("The parent's value is back"), !ResetInput.bCanResetToBase && ReadFloat(ResetInput) == Original);
		TestEqual(TEXT("The reset is one more undo step"), Transactions->GetQueueLength(), 2);
		Reset(TEXT("Resetting again"), SpawnRate->Handle, true);
		TestEqual(TEXT("A reset with nothing to change is no undo step"), Transactions->GetQueueLength(), 2);
	});

	It("Joins the caller's transaction when told not to record its own", [this]()
	{
		const TOptional<FReadInput> SpawnRate = FindInput(FNiagaraStackHandle::EmitterUpdate(GetEmitterHandle()), "SpawnRate");
		if (!TestTrue(TEXT("The fountain has a SpawnRate input"), SpawnRate.IsSet()))
		{
			return;
		}

		const float Original = ReadFloat(*SpawnRate);
		const float Edited = Original + 25.0f;
		{
			const FScopedTransaction Outer(NSLOCTEXT("NiagaraEditApiStackInputsTests", "Outer", "Outer edit"));
			const FReadInput Set = SetValue(TEXT("Setting without a transaction"), SpawnRate->Handle, Literals()->MakeFloat(Edited), false);
			TestEqual(TEXT("The value is set"), ReadFloat(Set), Edited);
		}

		TestEqual(TEXT("It is part of the outer transaction"), Transactions->GetQueueLength(), 1);
		TestTrue(TEXT("Undo"), Transactions->Undo());
		TestEqual(TEXT("Undoing the outer edit restores the value"), Literals()->GetFloat(GetValue(SpawnRate->Handle)), Original);
	});

	It("Sets a static switch and resets it to its script's default", [this]()
	{
		const FNiagaraModuleHandle Module = AddModule(FNiagaraStackHandle::ParticleUpdate(GetEmitterHandle()), ScaleColorPath);
		const TOptional<FReadInput> ScaleMode = FindInput(Module, "Scale Mode");
		if (!TestTrue(TEXT("Scale Color lists its Scale Mode switch"), ScaleMode.IsSet()))
		{
			return;
		}

		TestTrue(TEXT("It is a static switch holding a constant at its default"), ScaleMode->bStaticSwitch && ScaleMode->Value.Mode == ENiagaraScriptCallInputValueMode::Local && !ScaleMode->bCanReset);
		const int32 Default = GetSwitchValue(*ScaleMode);
		const int32 Other = Default == 0 ? 1 : 0;
		Transactions->Reset();
		const FReadInput Set = SetValue(TEXT("Setting the switch"), ScaleMode->Handle, MakeSwitchValue(*ScaleMode, Other));
		TestTrue(TEXT("The switch holds the other mode and can reset"), Set.bCanReset && GetSwitchValue(Set) == Other);
		TestEqual(TEXT("It is one undo step"), Transactions->GetQueueLength(), 1);

		const FReadInput ResetInput = Reset(TEXT("Resetting the switch"), ScaleMode->Handle);
		TestTrue(TEXT("The default is back"), !ResetInput.bCanReset && GetSwitchValue(ResetInput) == Default);
		TestEqual(TEXT("The reset is one more undo step"), Transactions->GetQueueLength(), 2);
		Reset(TEXT("Resetting again"), ScaleMode->Handle);
		TestEqual(TEXT("A reset with nothing to change is no undo step"), Transactions->GetQueueLength(), 2);
		Reset(TEXT("Resetting an added module's input to a parent that lacks it"), ScaleMode->Handle, true);
		TestEqual(TEXT("Changes nothing either"), Transactions->GetQueueLength(), 2);
	});

	It("Keeps listing and setting a module's inputs whichever way its static switch culls them", [this]()
	{
		const FNiagaraModuleHandle Module = AddModule(FNiagaraStackHandle::ParticleUpdate(GetEmitterHandle()), ScaleColorPath);
		const TOptional<FReadInput> ScaleMode = FindInput(Module, "Scale Mode");
		const TArray<FReadInput> Before = ListInputs(Module);
		const TArray<FReadInput> Floats = Before.FilterByPredicate([](const FNiagaraApiInputData& Input)
		{
			return !Input.bStaticSwitch && Input.Type.ClassStructOrEnum == FNiagaraTypeDefinition::GetFloatDef().GetStruct();
		});
		const TArray<FReadInput> Others = Before.FilterByPredicate([](const FNiagaraApiInputData& Input)
		{
			return !Input.bStaticSwitch && Input.Type.ClassStructOrEnum != FNiagaraTypeDefinition::GetFloatDef().GetStruct();
		});
		if (!TestTrue(TEXT("Scale Color has its switch, a float scale and a scale of another type, so the switch culls one of them"), ScaleMode.IsSet() && Floats.Num() > 0 && Others.Num() > 0))
		{
			return;
		}

		// Whichever of the scales a mode culls, setting every float under both modes sets a culled one.
		for (int32 Mode = 0; Mode < 2; ++Mode)
		{
			SetValue(TEXT("Setting the switch"), ScaleMode->Handle, MakeSwitchValue(*ScaleMode, Mode));
			TestEqual(TEXT("The same inputs are listed"), Stacks()->GetInputs(System.Get(), Module).Num(), Before.Num());
			for (const FReadInput& Float : Floats)
			{
				const float Value = 0.25f + Mode;
				const FReadInput Set = SetValue(TEXT("Setting a scale"), Float.Handle, Literals()->MakeFloat(Value));
				TestEqual(TEXT("The scale holds the value"), ReadFloat(Set), Value);
			}
		}
	});

	It("Sets the value a Set Parameters module writes to a parameter", [this]()
	{
		FNiagaraApiAssignmentEntry Mass;
		Mass.Target = FNiagaraApiVariableDescriptor::FromVariable(FNiagaraVariableBase(FNiagaraTypeDefinition::GetFloatDef(), TEXT("Particles.Mass")));
		Mass.Value = Literals()->MakeFloat(2.0f);
		const FNiagaraModuleHandle Module = Stacks()->AddSetParameters(System.Get(), FNiagaraStackHandle::ParticleUpdate(GetEmitterHandle()), { Mass }, -1);
		const TArray<FReadInput> ModuleInputs = ListInputs(Module);
		if (!TestEqual(TEXT("One input per parameter written"), ModuleInputs.Num(), 1))
		{
			return;
		}

		TestTrue(TEXT("Named as the parameter"), ModuleInputs[0].Name == FName("Particles.Mass"));
		TestEqual(TEXT("Holding the entry's value"), ReadFloat(ModuleInputs[0]), 2.0f);
		const FReadInput Set = SetValue(TEXT("Setting the entry's value"), ModuleInputs[0].Handle, Literals()->MakeFloat(3.0f));
		TestEqual(TEXT("The entry holds the new value"), ReadFloat(Set), 3.0f);
	});

	It("Assigns and clears an object input, and refuses an object of another class", [this]()
	{
		// No stock module has an object input, so a Set Parameters module writing an object parameter stands in for one.
		const FNiagaraTypeDefinition MaterialType(UMaterialInterface::StaticClass());
		UNiagaraNodeOutput* Output = FNiagaraEditorTestUtilities::FindTestOutputNode(*System, FGuid(), ENiagaraScriptUsage::SystemSpawnScript, FGuid());
		if (!TestNotNull(TEXT("The system has a System Spawn stack"), Output))
		{
			return;
		}

		FNiagaraStackGraphUtilities::AddParameterModuleToStack({ FNiagaraVariable(MaterialType, "System.InputMaterial") }, *Output, INDEX_NONE, { FString() });
		const TArray<FNiagaraModuleHandle> Modules = Stacks()->GetModules(System.Get(), FNiagaraStackHandle::SystemSpawn());
		const TOptional<FReadInput> Input = Modules.Num() > 0 ? FindInput(Modules.Last(), "System.InputMaterial") : TOptional<FReadInput>();
		if (!TestTrue(TEXT("The module lists its object input"), Input.IsSet()))
		{
			return;
		}

		Transactions->Reset();
		UMaterialInterface* Material = UMaterial::GetDefaultMaterial(MD_Surface);
		const FReadInput Assigned = SetValue(TEXT("Assigning a material"), Input->Handle, Literals()->MakeObject(Input->Type, Material));
		TestTrue(TEXT("The input holds the material"), Assigned.Value.Mode == ENiagaraScriptCallInputValueMode::Object && Assigned.Value.Object == Material);
		TestTrue(TEXT("get_input_value reads it"), Literals()->GetObject(GetValue(Input->Handle)) == Material);
		TestEqual(TEXT("It is one undo step"), Transactions->GetQueueLength(), 1);

		FNiagaraApiTypeDescriptor ObjectType;
		ObjectType.ClassStructOrEnum = UObject::StaticClass();
		TestSetValueRaised(TEXT("An object of another class"), System.Get(), Input->Handle, Literals()->MakeObject(ObjectType, System.Get()), TEXT("is a NiagaraSystem"));
		TestSetValueRaised(TEXT("A constant for an object input"), System.Get(), Input->Handle, Literals()->MakeFloat(1.0f), TEXT("takes a"));
		TestTrue(TEXT("A refused value leaves the material"), Literals()->GetObject(GetValue(Input->Handle)) == Material);
		TestEqual(TEXT("And is no undo step"), Transactions->GetQueueLength(), 1);

		const FReadInput Cleared = SetValue(TEXT("Clearing"), Input->Handle, Literals()->MakeObject(Input->Type, nullptr));
		TestTrue(TEXT("The input holds no object"), Cleared.Value.Mode == ENiagaraScriptCallInputValueMode::Object && Cleared.Value.Object == nullptr);
	});

	It("Reports a linked input by its mode and parameter, replaces the link with a constant, and resets to the link", [this]()
	{
		const FNiagaraModuleHandle Module = AddModule(FNiagaraStackHandle::ParticleUpdate(GetEmitterHandle()), ScaleSpriteSizePath);
		const TArray<FReadInput> ModuleInputs = ListInputs(Module);
		const FReadInput* Linked = ModuleInputs.FindByPredicate([](const FNiagaraApiInputData& Input)
		{
			return Input.Value.Mode == ENiagaraScriptCallInputValueMode::Linked;
		});
		if (!TestNotNull(TEXT("Scale Sprite Size has a linked input"), Linked))
		{
			return;
		}

		TestTrue(TEXT("It names the parameter it reads and holds no literal"), !Linked->LinkedParameter.Name.IsNone() && !Linked->Value.LocalValue.IsValid());
		TestRaised(TEXT("Reading a link as a value"), [this, Linked]()
		{
			Stacks()->GetInputValue(System.Get(), Linked->Handle);
		}, TEXT("holds a Linked value"));

		FNiagaraTypeDefinition Type;
		FString Error;
		if (!TestTrue(TEXT("The input's type is a Niagara type"), Linked->Type.ToTypeDefinition(Type, Error)) || !TestTrue(TEXT("Of a struct"), Type.GetScriptStruct() != nullptr))
		{
			return;
		}

		TArray<uint8> Zero;
		Zero.SetNumZeroed(Type.GetScriptStruct()->GetStructureSize());
		const FReadInput Set = SetValue(TEXT("Setting a constant over the link"), Linked->Handle, FNiagaraApiLiteral(Type, FNiagaraVariant(Zero.GetData(), Zero.Num())));
		TestTrue(TEXT("The input holds a constant that reset would change"), Set.Value.Mode == ENiagaraScriptCallInputValueMode::Local && Set.bCanReset);
		TestTrue(TEXT("get_input_value reads the constant"), GetValue(Linked->Handle).Type.ClassStructOrEnum == Type.GetScriptStruct());

		const FReadInput ResetInput = Reset(TEXT("Resetting"), Linked->Handle);
		TestTrue(TEXT("The input reads its parameter again"), ResetInput.Value.Mode == ENiagaraScriptCallInputValueMode::Linked && ResetInput.LinkedParameter.Name == Linked->LinkedParameter.Name && !ResetInput.bCanReset);
	});

	It("Refuses a null system, an empty handle, a removed module, another system's module, an undeclared input and a value of another type", [this]()
	{
		const FNiagaraStackHandle Update = FNiagaraStackHandle::ParticleUpdate(GetEmitterHandle());
		const FNiagaraModuleHandle Module = AddModule(Update, ScaleColorPath);
		const TOptional<FReadInput> ScaleMode = FindInput(Module, "Scale Mode");
		const TOptional<FReadInput> SpawnRate = FindInput(FNiagaraStackHandle::EmitterUpdate(GetEmitterHandle()), "SpawnRate");
		if (!TestTrue(TEXT("The fixture has both inputs"), ScaleMode.IsSet() && SpawnRate.IsSet()))
		{
			return;
		}

		Transactions->Reset();
		TestRaised(TEXT("A null system listing"), [&Module]()
		{
			Stacks()->GetInputs(nullptr, Module);
		}, TEXT("System is null"));
		TestRaised(TEXT("A null system reading an input's data"), [&SpawnRate]()
		{
			Stacks()->GetInputData(nullptr, SpawnRate->Handle);
		}, TEXT("System is null"));
		TestRaised(TEXT("An empty input handle reading its data"), [this]()
		{
			Stacks()->GetInputData(System.Get(), FNiagaraScriptCallInputHandle());
		}, TEXT("names no input"));
		TestRaised(TEXT("A null system reading"), [&SpawnRate]()
		{
			Stacks()->GetInputValue(nullptr, SpawnRate->Handle);
		}, TEXT("System is null"));
		TestSetValueRaised(TEXT("A null system setting"), nullptr, SpawnRate->Handle, Literals()->MakeFloat(1.0f), TEXT("System is null"));
		TestRaised(TEXT("A null system resetting"), [&SpawnRate]()
		{
			Stacks()->ResetInput(nullptr, SpawnRate->Handle);
		}, TEXT("System is null"));
		TestRaised(TEXT("A null system resetting to the parent's"), [&SpawnRate]()
		{
			Stacks()->ResetInputToBase(nullptr, SpawnRate->Handle);
		}, TEXT("System is null"));
		TestRaised(TEXT("An empty module handle"), [this]()
		{
			Stacks()->GetInputs(System.Get(), FNiagaraScriptCallHandle());
		}, TEXT("names no module"));
		TestRaised(TEXT("An empty input handle"), [this]()
		{
			Stacks()->GetInputValue(System.Get(), FNiagaraScriptCallInputHandle());
		}, TEXT("names no input"));
		TestSetValueRaised(TEXT("An integer for a float"), System.Get(), SpawnRate->Handle, Literals()->MakeInt(3), TEXT("takes a"));
		FNiagaraApiTypeDescriptor ObjectType;
		ObjectType.ClassStructOrEnum = UObject::StaticClass();
		TestSetValueRaised(TEXT("An object for a float"), System.Get(), SpawnRate->Handle, Literals()->MakeObject(ObjectType, System.Get()), TEXT("takes a"));
		TestSetValueRaised(TEXT("A literal without a value"), System.Get(), SpawnRate->Handle, FNiagaraApiLiteral(), TEXT("cannot be set"));

		const TArray<FReadInput> ModuleInputs = ListInputs(Module);
		const FReadInput* Curve = ModuleInputs.FindByPredicate([](const FReadInput& Input)
		{
			return Input.Handle.GetType().IsDataInterface();
		});
		if (TestNotNull(TEXT("Scale Color has a data interface input"), Curve))
		{
			TestTrue(TEXT("It is reported as a data interface"), Curve->Value.Mode == ENiagaraScriptCallInputValueMode::DataInterface);
			TestSetValueRaised(TEXT("A value for a data interface"), System.Get(), Curve->Handle, Literals()->MakeFloat(1.0f), TEXT("takes a data interface literal"));
		}

		const FNiagaraScriptCallInputHandle Undeclared = UE::Niagara::AssetOperations::Private::MakeInputHandle(Module, FNiagaraVariableBase(FNiagaraTypeDefinition::GetFloatDef(), TEXT("Module.No Such Input")));
		TestRaised(TEXT("Reading the data of an input the module does not declare"), [this, &Undeclared]()
		{
			Stacks()->GetInputData(System.Get(), Undeclared);
		}, TEXT("no longer declares input"));
		TestSetValueRaised(TEXT("Setting an input the module does not declare"), System.Get(), Undeclared, Literals()->MakeFloat(1.0f), TEXT("no longer declares input"));

		TStrongObjectPtr<UNiagaraEmitter> OtherEmitter(FNiagaraEditorTestUtilities::CreateEmptyTestEmitter());
		TStrongObjectPtr<UNiagaraSystem> Other(FNiagaraEditorTestUtilities::CreateTestSystemForEmitter(OtherEmitter.Get()));
		TestRaised(TEXT("A module of another system"), [&Other, &Module]()
		{
			Stacks()->GetInputs(Other.Get(), Module);
		}, TEXT("does not have the module"));
		Other->KillAllActiveCompilations();
		TestEqual(TEXT("A refused call is no undo step"), Transactions->GetQueueLength(), 0);

		Stacks()->RemoveModule(System.Get(), Module);
		TestRaised(TEXT("An input of a removed module"), [this, &ScaleMode]()
		{
			Stacks()->ResetInput(System.Get(), ScaleMode->Handle);
		}, TEXT("does not have the module"));
	});

	It("Reads the dynamic input that is an input's value from the input's data, and the input back from the dynamic input's data", [this]()
	{
		const TOptional<FReadInput> SpawnRate = FindInput(FNiagaraStackHandle::EmitterUpdate(GetEmitterHandle()), "SpawnRate");
		const FNiagaraDynamicInputHandle Outer = SpawnRate.IsSet() ? SetDynamicInput(SpawnRate->Handle) : FNiagaraDynamicInputHandle();
		if (!TestTrue(TEXT("The fountain's SpawnRate is supplied by a dynamic input"), Outer.IsValid()))
		{
			return;
		}

		const FReadInput Read = ReadInput(SpawnRate->Handle);
		TestTrue(TEXT("The input reads as a dynamic input"), Read.Value.Mode == ENiagaraScriptCallInputValueMode::Dynamic);
		TestTrue(TEXT("Its value names the dynamic input call"), Read.Value.DynamicInput == Outer);
		TestTrue(TEXT("Its data says it is an input of a module"), Read.OwnerKind == ENiagaraScriptCallKind::Module);
		FNiagaraApiDynamicInputData Data;
		TestNotRaised(TEXT("Reading the dynamic input's data"), [this, &Outer, &Data]()
		{
			Data = Stacks()->GetDynamicInputData(System.Get(), Outer);
		});
		TestTrue(TEXT("Its data names its script"), Data.Script == LoadScript(UniformRangedFloatPath));
		TestTrue(TEXT("Its data names the input whose value it is"), Data.Target == SpawnRate->Handle);
		TestEqual(TEXT("Reading is no undo step"), Transactions->GetQueueLength(), 0);
	});

	It("Lists, sets, reads back and resets the inputs of a nested dynamic input, one undo step each", [this]()
	{
		const TOptional<FReadInput> SpawnRate = FindInput(FNiagaraStackHandle::EmitterUpdate(GetEmitterHandle()), "SpawnRate");
		const FNiagaraDynamicInputHandle Outer = SpawnRate.IsSet() ? SetDynamicInput(SpawnRate->Handle) : FNiagaraDynamicInputHandle();
		const TOptional<FReadInput> Minimum = Outer.IsValid() ? FindInput(Outer, "Minimum") : TOptional<FReadInput>();
		const FNiagaraDynamicInputHandle Inner = Minimum.IsSet() ? SetDynamicInput(Minimum->Handle) : FNiagaraDynamicInputHandle();
		const TOptional<FReadInput> Maximum = Inner.IsValid() ? FindInput(Inner, "Maximum") : TOptional<FReadInput>();
		if (!TestTrue(TEXT("The dynamic input's Minimum is supplied by another, which lists its Maximum"), Maximum.IsSet()))
		{
			return;
		}

		TestTrue(TEXT("The outer Minimum reads as a dynamic input"), ReadInput(Minimum->Handle).Value.Mode == ENiagaraScriptCallInputValueMode::Dynamic);
		const FReadInput Set = SetValue(TEXT("Setting the nested Maximum"), Maximum->Handle, Literals()->MakeFloat(7.0f));
		TestTrue(TEXT("It holds the constant and can reset"), Set.Value.Mode == ENiagaraScriptCallInputValueMode::Local && ReadFloat(Set) == 7.0f && Set.bCanReset);
		TestEqual(TEXT("It is one undo step"), Transactions->GetQueueLength(), 1);

		const FReadInput ResetInput = Reset(TEXT("Resetting the nested Maximum"), Maximum->Handle);
		TestTrue(TEXT("Its script default is back"), !ResetInput.bCanReset);
		TestEqual(TEXT("The reset is one more undo step"), Transactions->GetQueueLength(), 2);
		TestTrue(TEXT("Undo"), Transactions->Undo());
		TestEqual(TEXT("Undo restores the constant"), Literals()->GetFloat(GetValue(Maximum->Handle)), 7.0f);

		TestTrue(TEXT("The outer Minimum still holds the inner dynamic input"), ReadInput(Minimum->Handle).Value.DynamicInput == Inner);
	});

	It("Walks a chain of dynamic inputs back up to its module, each input's data naming only the owner of its kind", [this]()
	{
		const TOptional<FReadInput> SpawnRate = FindInput(FNiagaraStackHandle::EmitterUpdate(GetEmitterHandle()), "SpawnRate");
		const FNiagaraDynamicInputHandle Outer = SpawnRate.IsSet() ? SetDynamicInput(SpawnRate->Handle) : FNiagaraDynamicInputHandle();
		const TOptional<FReadInput> Minimum = Outer.IsValid() ? FindInput(Outer, "Minimum") : TOptional<FReadInput>();
		const FNiagaraDynamicInputHandle Inner = Minimum.IsSet() ? SetDynamicInput(Minimum->Handle) : FNiagaraDynamicInputHandle();
		if (!TestTrue(TEXT("The dynamic input's Minimum is supplied by another"), Inner.IsValid()))
		{
			return;
		}

		FNiagaraApiInputData UpZero;
		FNiagaraApiInputData UpTwo;
		TestNotRaised(TEXT("Walking up"), [this, &Inner, &UpZero, &UpTwo]()
		{
			UpZero = Stacks()->GetInputData(System.Get(), Stacks()->GetDynamicInputData(System.Get(), Inner).Target);
			UpTwo = Stacks()->GetInputData(System.Get(), Stacks()->GetDynamicInputData(System.Get(), UpZero.OwnerDynamicInput).Target);
		});
		TestTrue(TEXT("The inner dynamic input supplies an input of the outer one"), UpZero.OwnerKind == ENiagaraScriptCallKind::DynamicInput && UpZero.OwnerDynamicInput == Outer);
		TestFalse(TEXT("An input of a dynamic input names no module"), UpZero.OwnerModule.IsValid());
		TestTrue(TEXT("Which supplies SpawnRate of a module"), UpTwo.Name == FName("SpawnRate") && UpTwo.OwnerKind == ENiagaraScriptCallKind::Module);
		TestTrue(TEXT("The module listed for the stack"), Stacks()->GetModules(System.Get(), FNiagaraStackHandle::EmitterUpdate(GetEmitterHandle())).Contains(UpTwo.OwnerModule));
		TestFalse(TEXT("An input of a module names no dynamic input"), UpTwo.OwnerDynamicInput.IsValid());
		TestEqual(TEXT("Reading is no undo step"), Transactions->GetQueueLength(), 0);
	});

	It("Reads the HLSL of an expression input", [this]()
	{
		const TOptional<FReadInput> SpawnRate = FindInput(FNiagaraStackHandle::EmitterUpdate(GetEmitterHandle()), "SpawnRate");
		UEdGraphPin* Pin = SpawnRate.IsSet() ? ClearInputOverride(SpawnRate->Handle) : nullptr;
		if (!TestNotNull(TEXT("The fountain's SpawnRate has an override pin"), Pin))
		{
			return;
		}

		const FString Hlsl(TEXT("Engine.DeltaTime * 2.0"));
		UNiagaraNodeCustomHlsl* ExpressionNode = nullptr;
		FNiagaraStackGraphUtilities::SetCustomExpressionForFunctionInput(*Pin, Hlsl, ExpressionNode);
		const FReadInput Read = ReadInput(SpawnRate->Handle);
		TestTrue(TEXT("The input reads as an expression with its HLSL"), Read.Value.Mode == ENiagaraScriptCallInputValueMode::Expression && Read.Value.Expression == Hlsl);
		TestFalse(TEXT("An expression names no dynamic input"), Read.Value.DynamicInput.IsValid());
	});

	It("Copies a data interface out, and sets an edited copy as the input's value in one undo step", [this]()
	{
		const FNiagaraModuleHandle Module = AddModule(FNiagaraStackHandle::ParticleUpdate(GetEmitterHandle()), ScaleColorPath);
		const TArray<FReadInput> ModuleInputs = ListInputs(Module);
		const FReadInput* Curve = ModuleInputs.FindByPredicate([](const FReadInput& Input)
		{
			return Input.Handle.GetType().IsDataInterface();
		});
		if (!TestNotNull(TEXT("Scale Color has a data interface input"), Curve))
		{
			return;
		}

		Transactions->Reset();
		UNiagaraDataInterfaceColorCurve* Copy = Cast<UNiagaraDataInterfaceColorCurve>(Literals()->GetDataInterface(GetValue(Curve->Handle)));
		if (!TestNotNull(TEXT("get_input_value returns the color curve"), Copy))
		{
			return;
		}

		TestTrue(TEXT("It is a copy, not the input's own"), Copy != GetHeldDataInterface(Curve->Handle));
		Copy->RedCurve.Reset();
		Copy->RedCurve.AddKey(0.0f, 0.5f);
		Copy->UpdateLUT();
		const UNiagaraDataInterface* Held = GetHeldDataInterface(Curve->Handle);
		TestTrue(TEXT("Editing the copy leaves the input as it was"), Held != nullptr && !Held->Equals(Copy));

		const FReadInput Set = SetValue(TEXT("Setting the edited copy"), Curve->Handle, Literals()->MakeDataInterface(Copy));
		const UNiagaraDataInterface* SetHeld = GetHeldDataInterface(Curve->Handle);
		TestTrue(TEXT("The input holds its own data interface with the edited values"), Set.Value.Mode == ENiagaraScriptCallInputValueMode::DataInterface && SetHeld != Copy && SetHeld != nullptr && SetHeld->Equals(Copy));
		TestEqual(TEXT("It is one undo step"), Transactions->GetQueueLength(), 1);
		TestSetValueRaised(TEXT("A float curve for a color curve"), System.Get(), Curve->Handle, Literals()->MakeDataInterface(NewObject<UNiagaraDataInterfaceCurve>(GetTransientPackage())), TEXT("takes a data interface literal"));
		TestEqual(TEXT("A refusal is no undo step"), Transactions->GetQueueLength(), 1);
	});

	It("Gives a data interface in the input's data as a new copy each read, at its script default and as an override", [this]()
	{
		const FNiagaraModuleHandle Module = AddModule(FNiagaraStackHandle::ParticleUpdate(GetEmitterHandle()), ScaleColorPath);
		const TArray<FReadInput> ModuleInputs = ListInputs(Module);
		const FReadInput* Curve = ModuleInputs.FindByPredicate([](const FReadInput& Input)
		{
			return Input.Handle.GetType().IsDataInterface();
		});
		if (!TestNotNull(TEXT("Scale Color has a data interface input"), Curve))
		{
			return;
		}

		auto TestReadsAsCopy = [this, Curve](const TCHAR* What)
		{
			const UNiagaraDataInterface* Held = GetHeldDataInterface(Curve->Handle);
			const UNiagaraDataInterface* First = ReadInput(Curve->Handle).Value.DataInterface;
			const UNiagaraDataInterface* Second = ReadInput(Curve->Handle).Value.DataInterface;
			TestTrue(FString::Printf(TEXT("%s: the data holds a transient copy equal to the held one"), What), Held != nullptr && First != nullptr && First != Held && First->GetOutermost() == GetTransientPackage() && First->Equals(Held));
			TestTrue(FString::Printf(TEXT("%s: each read copies again"), What), Second != nullptr && Second != First);
		};

		TestTrue(TEXT("The input starts at its script default"), !ReadInput(Curve->Handle).bCanReset);
		TestReadsAsCopy(TEXT("At its script default"));

		UNiagaraDataInterfaceColorCurve* Edited = Cast<UNiagaraDataInterfaceColorCurve>(const_cast<UNiagaraDataInterface*>(ReadInput(Curve->Handle).Value.DataInterface.Get()));
		if (!TestNotNull(TEXT("The data holds the color curve"), Edited))
		{
			return;
		}

		const UNiagaraDataInterface* Default = GetHeldDataInterface(Curve->Handle);
		Edited->RedCurve.Reset();
		Edited->RedCurve.AddKey(0.0f, 0.5f);
		Edited->UpdateLUT();
		TestTrue(TEXT("Editing the copy leaves the script default as it was"), Default != nullptr && !Default->Equals(Edited) && !ReadInput(Curve->Handle).bCanReset);

		SetValue(TEXT("Setting the edited copy"), Curve->Handle, Literals()->MakeDataInterface(Edited));
		TestTrue(TEXT("The input is overridden"), ReadInput(Curve->Handle).bCanReset);
		TestReadsAsCopy(TEXT("As an override"));
	});

	It("Sets an HLSL expression in place of a constant in one undo step, and refuses a static switch and a data interface", [this]()
	{
		const TOptional<FReadInput> SpawnRate = FindInput(FNiagaraStackHandle::EmitterUpdate(GetEmitterHandle()), "SpawnRate");
		const FNiagaraModuleHandle Module = AddModule(FNiagaraStackHandle::ParticleUpdate(GetEmitterHandle()), ScaleColorPath);
		const TOptional<FReadInput> ScaleMode = FindInput(Module, "Scale Mode");
		const TArray<FReadInput> ModuleInputs = ListInputs(Module);
		const FReadInput* Curve = ModuleInputs.FindByPredicate([](const FReadInput& Input)
		{
			return Input.Handle.GetType().IsDataInterface();
		});
		if (!TestTrue(TEXT("The fixture has a float, a static switch and a data interface input"), SpawnRate.IsSet() && ScaleMode.IsSet() && Curve != nullptr))
		{
			return;
		}

		Transactions->Reset();
		const FString Hlsl(TEXT("Engine.DeltaTime * 2.0"));
		TestNotRaised(TEXT("Setting the expression"), [this, &SpawnRate, &Hlsl]()
		{
			Stacks()->SetInputExpression(System.Get(), SpawnRate->Handle, Hlsl);
		});
		const FReadInput Read = ReadInput(SpawnRate->Handle);
		TestTrue(TEXT("The input reads as the expression"), Read.Value.Mode == ENiagaraScriptCallInputValueMode::Expression && Read.Value.Expression == Hlsl && Read.bCanReset);
		TestEqual(TEXT("It is one undo step"), Transactions->GetQueueLength(), 1);
		TestTrue(TEXT("Undo"), Transactions->Undo());
		TestTrue(TEXT("Undo restores the constant"), ReadInput(SpawnRate->Handle).Value.Mode == ENiagaraScriptCallInputValueMode::Local);

		TestRaised(TEXT("A static switch"), [this, &ScaleMode, &Hlsl]()
		{
			Stacks()->SetInputExpression(System.Get(), ScaleMode->Handle, Hlsl);
		}, TEXT("cannot hold an expression"));
		TestRaised(TEXT("A data interface"), [this, Curve, &Hlsl]()
		{
			Stacks()->SetInputExpression(System.Get(), Curve->Handle, Hlsl);
		}, TEXT("cannot hold an expression"));
	});

	It("Places a dynamic input and returns its handle in one undo step, and refuses a module script and one returning another type", [this]()
	{
		const TOptional<FReadInput> SpawnRate = FindInput(FNiagaraStackHandle::EmitterUpdate(GetEmitterHandle()), "SpawnRate");
		if (!TestTrue(TEXT("The fountain has a SpawnRate input"), SpawnRate.IsSet()))
		{
			return;
		}

		Transactions->Reset();
		FNiagaraDynamicInputHandle Placed;
		TestNotRaised(TEXT("Placing the dynamic input"), [this, &SpawnRate, &Placed]()
		{
			Placed = Stacks()->SetDynamicInput(System.Get(), SpawnRate->Handle, LoadScript(UniformRangedFloatPath), FNiagaraApiScriptVersionId());
		});
		const FReadInput Read = ReadInput(SpawnRate->Handle);
		TestTrue(TEXT("The input's value names the placed dynamic input"), Placed.IsValid() && Read.Value.Mode == ENiagaraScriptCallInputValueMode::Dynamic && Read.Value.DynamicInput == Placed);
		TestTrue(TEXT("Its inputs are listed"), FindInput(Placed, "Minimum").IsSet());
		TestEqual(TEXT("It is one undo step"), Transactions->GetQueueLength(), 1);

		TestRaised(TEXT("A module script"), [this, &SpawnRate]()
		{
			Stacks()->SetDynamicInput(System.Get(), SpawnRate->Handle, LoadScript(ScaleColorPath), FNiagaraApiScriptVersionId());
		}, TEXT("is not a dynamic input script"));
		TestRaised(TEXT("A vector dynamic input for a float"), [this, &SpawnRate]()
		{
			Stacks()->SetDynamicInput(System.Get(), SpawnRate->Handle, LoadScript(TEXT("/Niagara/DynamicInputs/UniformRange/UniformRangedVector.UniformRangedVector")), FNiagaraApiScriptVersionId());
		}, TEXT("returns"));
		TestEqual(TEXT("Refusals are no undo step"), Transactions->GetQueueLength(), 1);
	});

	It("Lists the parameters an input can read and links it to one in one undo step, refusing one it cannot read", [this]()
	{
		const TOptional<FReadInput> SpawnRate = FindInput(FNiagaraStackHandle::EmitterUpdate(GetEmitterHandle()), "SpawnRate");
		if (!TestTrue(TEXT("The fountain has a SpawnRate input"), SpawnRate.IsSet()))
		{
			return;
		}

		TArray<FNiagaraApiVariableDescriptor> Linkable;
		TestNotRaised(TEXT("Listing what it can read"), [this, &SpawnRate, &Linkable]()
		{
			Linkable = Stacks()->GetLinkableParameters(System.Get(), SpawnRate->Handle);
		});
		const FNiagaraApiVariableDescriptor DeltaTime = FNiagaraApiVariableDescriptor::FromVariable(FNiagaraVariableBase(FNiagaraTypeDefinition::GetFloatDef(), TEXT("Engine.DeltaTime")));
		TestTrue(TEXT("It can read the frame's delta time"), Linkable.ContainsByPredicate([&DeltaTime](const FNiagaraApiVariableDescriptor& Parameter)
		{
			return Parameter.Name == DeltaTime.Name && Parameter.Type.ClassStructOrEnum == DeltaTime.Type.ClassStructOrEnum;
		}));

		Transactions->Reset();
		TestNotRaised(TEXT("Linking it"), [this, &SpawnRate, &DeltaTime]()
		{
			Stacks()->SetInputLink(System.Get(), SpawnRate->Handle, DeltaTime);
		});
		const FReadInput Read = ReadInput(SpawnRate->Handle);
		TestTrue(TEXT("The input reads the linked parameter"), Read.Value.Mode == ENiagaraScriptCallInputValueMode::Linked && Read.LinkedParameter.Name == DeltaTime.Name);
		TestEqual(TEXT("It is one undo step"), Transactions->GetQueueLength(), 1);

		TestRaised(TEXT("A parameter of a type the input cannot take"), [this, &SpawnRate]()
		{
			Stacks()->SetInputLink(System.Get(), SpawnRate->Handle, FNiagaraApiVariableDescriptor::FromVariable(FNiagaraVariableBase(FNiagaraTypeDefinition::GetVec3Def(), TEXT("Emitter.SomeVector"))));
		}, TEXT("cannot take the parameter's type"));
		TestEqual(TEXT("A refusal is no undo step"), Transactions->GetQueueLength(), 1);

		const FNiagaraApiVariableDescriptor Unlisted = FNiagaraApiVariableDescriptor::FromVariable(FNiagaraVariableBase(FNiagaraTypeDefinition::GetFloatDef(), TEXT("Emitter.NothingWritesThis")));
		TestNotRaised(TEXT("Linking a parameter it does not list, as a drop on the stack input does"), [this, &SpawnRate, &Unlisted]()
		{
			Stacks()->SetInputLink(System.Get(), SpawnRate->Handle, Unlisted);
		});
		TestTrue(TEXT("The input reads it"), ReadInput(SpawnRate->Handle).LinkedParameter.Name == Unlisted.Name);
	});

	It("Names no dynamic input for a constant, and refuses a null system, an empty handle and the handles of a removed dynamic input and its inputs", [this]()
	{
		const TOptional<FReadInput> SpawnRate = FindInput(FNiagaraStackHandle::EmitterUpdate(GetEmitterHandle()), "SpawnRate");
		if (!TestTrue(TEXT("The fountain has a SpawnRate input"), SpawnRate.IsSet()))
		{
			return;
		}

		TestFalse(TEXT("A constant names no dynamic input"), SpawnRate->Value.DynamicInput.IsValid());
		TestRaised(TEXT("An empty handle"), [this]()
		{
			Stacks()->GetDynamicInputData(System.Get(), FNiagaraDynamicInputHandle());
		}, TEXT("names no module or dynamic input"));

		const FNiagaraDynamicInputHandle Outer = SetDynamicInput(SpawnRate->Handle);
		const TOptional<FReadInput> Minimum = Outer.IsValid() ? FindInput(Outer, "Minimum") : TOptional<FReadInput>();
		if (!TestTrue(TEXT("The dynamic input has a Minimum input"), Minimum.IsSet()))
		{
			return;
		}

		TestRaised(TEXT("A null system"), [&Outer]()
		{
			Stacks()->GetDynamicInputData(nullptr, Outer);
		}, TEXT("System is null"));
		Reset(TEXT("Resetting the input, which removes its dynamic input"), SpawnRate->Handle);
		TestRaised(TEXT("Reading the data of an input of the removed dynamic input"), [this, &Minimum]()
		{
			Stacks()->GetInputData(System.Get(), Minimum->Handle);
		}, TEXT("does not have the module or dynamic input"));
		TestRaised(TEXT("Reading the data of the removed dynamic input"), [this, &Outer]()
		{
			Stacks()->GetDynamicInputData(System.Get(), Outer);
		}, TEXT("does not have the module or dynamic input"));
		TestEqual(TEXT("Only the reset is an undo step"), Transactions->GetQueueLength(), 1);
	});
}

#endif
