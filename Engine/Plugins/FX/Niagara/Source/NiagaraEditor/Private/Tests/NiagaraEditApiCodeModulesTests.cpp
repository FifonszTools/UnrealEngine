// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "Algo/AllOf.h"
#include "AssetOperations/NiagaraHandleConversions.h"
#include "Blueprint/ScriptExceptionCapture.h"
#include "EditApi/NiagaraEditApiCodeModules.h"
#include "EditApi/NiagaraEditApiCompilation.h"
#include "EditApi/NiagaraEditApiLightweight.h"
#include "EditApi/NiagaraEditApiLiterals.h"
#include "EditApi/NiagaraEditApiSimulationStages.h"
#include "EditApi/NiagaraEditApiStacks.h"
#include "EditApi/NiagaraEditApiSubsystem.h"
#include "Editor.h"
#include "Editor/TransBuffer.h"
#include "Logging/LogScopedVerbosityOverride.h"
#include "Misc/App.h"
#include "NiagaraDataInterfaceCurve.h"
#include "NiagaraDataInterfaceGrid2DCollection.h"
#include "NiagaraEditorTestUtilities.h"
#include "NiagaraEditorUtilities.h"
#include "NiagaraEmitter.h"
#include "NiagaraEmitterHandle.h"
#include "NiagaraNodeFunctionCall.h"
#include "NiagaraNodeOutput.h"
#include "NiagaraScript.h"
#include "NiagaraScriptFactoryNew.h"
#include "NiagaraScriptMergeManager.h"
#include "NiagaraSimulationStageBase.h"
#include "NiagaraSystem.h"
#include "ScopedTransaction.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"
#include "ViewModels/Stack/NiagaraStackGraphUtilities.h"

namespace NiagaraEditApiCodeModulesTestsPrivate
{

/** The areas as Python reaches them, unreal.get_editor_subsystem(unreal.NiagaraEditApiSubsystem). */
UNiagaraEditApiSubsystem* Api()
{
	return GEditor->GetEditorSubsystem<UNiagaraEditApiSubsystem>();
}

/** Adds Module through stacks.add_module to the stack EmitterHandle, Usage and UsageId name; a stack the system lacks is refused by add_module. */
void AddToStack(UNiagaraSystem* System, const FNiagaraEmitterHandle& EmitterHandle, ENiagaraEditApiScriptUsage Usage, FGuid UsageId, UNiagaraScript* Module, int32 Index = -1, bool bShouldTransact = true)
{
	// A combination that names no stack gives an invalid handle, which the call refuses.
	const TMap<ENiagaraEditApiScriptUsage, ENiagaraScriptUsage> NativeUsages =
	{
		{ ENiagaraEditApiScriptUsage::SystemSpawn, ENiagaraScriptUsage::SystemSpawnScript },
		{ ENiagaraEditApiScriptUsage::SystemUpdate, ENiagaraScriptUsage::SystemUpdateScript },
		{ ENiagaraEditApiScriptUsage::EmitterSpawn, ENiagaraScriptUsage::EmitterSpawnScript },
		{ ENiagaraEditApiScriptUsage::EmitterUpdate, ENiagaraScriptUsage::EmitterUpdateScript },
		{ ENiagaraEditApiScriptUsage::ParticleSpawn, ENiagaraScriptUsage::ParticleSpawnScript },
		{ ENiagaraEditApiScriptUsage::ParticleUpdate, ENiagaraScriptUsage::ParticleUpdateScript },
		{ ENiagaraEditApiScriptUsage::ParticleEvent, ENiagaraScriptUsage::ParticleEventScript },
		{ ENiagaraEditApiScriptUsage::SimulationStage, ENiagaraScriptUsage::ParticleSimulationStageScript },
	};
	const ENiagaraScriptUsage* NativeUsage = NativeUsages.Find(Usage);
	const FNiagaraStackHandle Stack = NativeUsage != nullptr ? UE::Niagara::AssetOperations::Private::MakeStackHandle(EmitterHandle, *NativeUsage, UsageId) : FNiagaraStackHandle();
	Api()->Stacks->AddModule(System, Stack, Module, Index, FNiagaraApiScriptVersionId(), bShouldTransact);
}

FNiagaraApiCodeModuleParameter Parameter(const FNiagaraTypeDefinition& Type, const TCHAR* Name, FName CodeName = NAME_None)
{
	FNiagaraApiCodeModuleParameter Result;
	Result.Variable = FNiagaraApiVariableDescriptor::FromVariable(FNiagaraVariableBase(Type, Name));
	Result.CodeName = CodeName;
	return Result;
}

/** Sets every particle's sprite size to a Module input, after whatever the emitter sets it to, so the largest drawn size is the input. */
FNiagaraApiCodeModuleDefinition MakeSizeDefinition(float Size)
{
	FNiagaraApiCodeModuleDefinition Definition;
	FNiagaraApiCodeModuleParameter& SizeInput = Definition.Inputs.Add_GetRef(Parameter(FNiagaraTypeDefinition::GetFloatDef(), TEXT("Module.Size")));
	SizeInput.Default = Api()->Literals->MakeFloat(Size);
	Definition.Outputs.Add(Parameter(FNiagaraTypeDefinition::GetVec2Def(), TEXT("Particles.SpriteSize")));
	Definition.Code = TEXT("SpriteSize = float2(Size, Size);");
	return Definition;
}

}

BEGIN_DEFINE_SPEC(FNiagaraEditApiCodeModulesSpec, "Niagara.Editor.EditApi.CodeModules", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	TStrongObjectPtr<UNiagaraEmitter> BaseEmitter;
	TStrongObjectPtr<UNiagaraSystem> System;
	TStrongObjectPtr<UTransactor> OriginalTransactor;
	TStrongObjectPtr<UTransBuffer> Transactions;
	FGuid EmitterId;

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

	UNiagaraScript* CreateSizeModule(float Size)
	{
		UNiagaraScript* Module = nullptr;
		TestNotRaised(TEXT("Creating the size module"), [this, &Module, Size]() { Module = NiagaraEditApiCodeModulesTestsPrivate::Api()->CodeModules->CreateScratchModule(System.Get(), TEXT("SetSize"), NiagaraEditApiCodeModulesTestsPrivate::MakeSizeDefinition(Size)); });
		return Module;
	}

	TArray<UNiagaraNodeFunctionCall*> UpdateModules() const
	{
		TArray<UNiagaraNodeFunctionCall*> Modules;
		UNiagaraScript* UpdateScript = FNiagaraEditorUtilities::GetScriptFromSystem(*System, EmitterId, ENiagaraScriptUsage::ParticleUpdateScript, FGuid());
		if (UNiagaraNodeOutput* OutputNode = UpdateScript != nullptr ? FNiagaraEditorUtilities::GetScriptOutputNode(*UpdateScript) : nullptr)
		{
			FNiagaraStackGraphUtilities::GetOrderedModuleNodes(*OutputNode, Modules);
		}
		return Modules;
	}

	/**
	 * Compiles, then simulates and tests the largest sprite size drawn is in [Min, Max]. A preview world only runs Niagara with an RHI, so
	 * -nullrhi runs test the compile only.
	 */
	void TestDrawnSize(const TCHAR* What, float Min, float Max)
	{
		const FNiagaraEditApiCompileState State = NiagaraEditApiCodeModulesTestsPrivate::Api()->Compilation->Compile(System.Get(), false, 120.0f);
		if (!TestEqual(FString::Printf(TEXT("%s: the system compiles"), What), State.Status, ENiagaraEditApiCompileStatus::UpToDate))
		{
			for (const FNiagaraEditApiDiagnostic& Diagnostic : NiagaraEditApiCodeModulesTestsPrivate::Api()->Compilation->GetDiagnostics(System.Get()))
			{
				AddInfo(Diagnostic.Message);
			}
			return;
		}
		if (!FApp::CanEverRender())
		{
			AddInfo(FString::Printf(TEXT("%s: not simulated, as the editor cannot render."), What));
			return;
		}
		const FNiagaraEditApiSimulationSample Sample = NiagaraEditApiCodeModulesTestsPrivate::Api()->Compilation->Simulate(System.Get(), 0.5f);
		const float Size = Sample.Emitters.Num() > 0 && Sample.Emitters[0].PeakCount > 0 ? Sample.Emitters[0].MaxDrawnSize : -1.0f;
		TestTrue(FString::Printf(TEXT("%s: drawn size %f is in [%f, %f]"), What, Size, Min, Max), Size >= Min && Size <= Max);
	}
END_DEFINE_SPEC(FNiagaraEditApiCodeModulesSpec)

void FNiagaraEditApiCodeModulesSpec::Define()
{
	using namespace NiagaraEditApiCodeModulesTestsPrivate;

	BeforeEach([this]()
	{
		// Keep editor undo callbacks while isolating history from existing editor transactions.
		OriginalTransactor.Reset(GEditor->Trans.Get());
		Transactions.Reset(CastChecked<UTransBuffer>(GEditor->CreateTrans()));
		GEditor->Trans = Transactions.Get();

		// The fountain spawns and draws sprites, so the module's effect can be measured.
		UNiagaraEmitter* Template = LoadObject<UNiagaraEmitter>(nullptr, TEXT("/Niagara/DefaultAssets/Templates/Emitters/Fountain.Fountain"));
		BaseEmitter.Reset(Template != nullptr ? CastChecked<UNiagaraEmitter>(StaticDuplicateObject(Template, GetTransientPackage(), NAME_None, RF_Transient | RF_Transactional)) : FNiagaraEditorTestUtilities::CreateEmptyTestEmitter());
		BaseEmitter->GetLatestEmitterData()->CalculateBoundsMode = ENiagaraEmitterCalculateBoundMode::Fixed;
		System.Reset(FNiagaraEditorTestUtilities::CreateTestSystemForEmitter(BaseEmitter.Get()));
		EmitterId = System->GetEmitterHandles()[0].GetId();
		Transactions->Reset(NSLOCTEXT("NiagaraEditApiCodeModulesTests", "FixtureReady", "Code module edit API fixture ready"));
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

	It("Creates a scratch module that the system lists and reads back as its definition, in one undo step", [this]()
	{
		FNiagaraApiCodeModuleDefinition Definition = MakeSizeDefinition(37.0f);
		Definition.Inputs.Add(Parameter(FNiagaraTypeDefinition::GetFloatDef(), TEXT("Particles.NormalizedAge"), TEXT("Age")));
		Definition.Code = TEXT("SpriteSize = float2(Size, Size) * (1.0 - Age * 0.0);");

		UNiagaraScript* Module = nullptr;
		TestNotRaised(TEXT("Creating"), [this, &Module, &Definition]() { Module = Api()->CodeModules->CreateScratchModule(System.Get(), TEXT("SetSize"), Definition); });
		if (!TestNotNull(TEXT("The module is created"), Module))
		{
			return;
		}
		TestEqual(TEXT("It is one undo step"), Transactions->GetQueueLength(), 1);
		TestEqual(TEXT("It is named as asked"), Module->GetFName(), FName(TEXT("SetSize")));
		TestTrue(TEXT("The system lists it"), Api()->CodeModules->GetScratchModules(System.Get()).Contains(Module));
		TestTrue(TEXT("It is the system's scratch pad"), Module->GetOuter() == System.Get() && !Module->IsAsset());

		const FNiagaraApiCodeModuleDefinition ReadBack = Api()->CodeModules->GetCodeModule(Module);
		if (TestEqual(TEXT("Both inputs read back"), ReadBack.Inputs.Num(), 2) && TestEqual(TEXT("The output reads back"), ReadBack.Outputs.Num(), 1))
		{
			TestEqual(TEXT("An omitted code name is the name's last segment"), ReadBack.Inputs[0].CodeName, FName(TEXT("Size")));
			TestEqual(TEXT("A given code name is kept"), ReadBack.Inputs[1].CodeName, FName(TEXT("Age")));
			TestEqual(TEXT("The Module input's default reads back"), Api()->Literals->GetFloat(ReadBack.Inputs[0].Default), 37.0f);
			TestTrue(TEXT("A read has no default"), ReadBack.Inputs[1].Default.Type.ClassStructOrEnum == nullptr);
			TestEqual(TEXT("The output keeps its parameter"), ReadBack.Outputs[0].Variable.Name, FName(TEXT("Particles.SpriteSize")));
		}
		TestEqual(TEXT("The code reads back"), ReadBack.Code, Definition.Code);
		TestTrue(TEXT("The default usages are particle spawn and update"), ReadBack.Usages == TArray<ENiagaraEditApiScriptUsage>({ ENiagaraEditApiScriptUsage::ParticleSpawn, ENiagaraEditApiScriptUsage::ParticleUpdate }));

		TestTrue(TEXT("Undo removes it"), GEditor->UndoTransaction());
		TestFalse(TEXT("The system no longer lists it"), Api()->CodeModules->GetScratchModules(System.Get()).Contains(Module));
	});

	It("Adds the module to a stack, where the system compiles and runs its code", [this]()
	{
		UNiagaraScript* Module = CreateSizeModule(500.0f);
		const int32 NumModules = UpdateModules().Num();
		const int32 QueueLength = Transactions->GetQueueLength();
		TestNotRaised(TEXT("Appending to particle update"), [this, Module]() { AddToStack(System.Get(), System->GetEmitterHandles()[0], ENiagaraEditApiScriptUsage::ParticleUpdate, FGuid(), Module); });
		const TArray<UNiagaraNodeFunctionCall*> Modules = UpdateModules();
		if (!TestEqual(TEXT("The stack has one more module"), Modules.Num(), NumModules + 1))
		{
			return;
		}
		TestTrue(TEXT("It is last and calls the scratch module"), Modules.Last()->FunctionScript == Module);
		TestEqual(TEXT("It is one undo step"), Transactions->GetQueueLength(), QueueLength + 1);
		TestDrawnSize(TEXT("Every particle is drawn at the module's size"), 500.0f, 500.0f);

		TestNotRaised(TEXT("Inserting at the top of particle spawn"), [this, Module]() { AddToStack(System.Get(), System->GetEmitterHandles()[0], ENiagaraEditApiScriptUsage::ParticleSpawn, FGuid(), Module, 0); });
		UNiagaraScript* SpawnScript = FNiagaraEditorUtilities::GetScriptFromSystem(*System, EmitterId, ENiagaraScriptUsage::ParticleSpawnScript, FGuid());
		TArray<UNiagaraNodeFunctionCall*> SpawnModules;
		FNiagaraStackGraphUtilities::GetOrderedModuleNodes(*FNiagaraEditorUtilities::GetScriptOutputNode(*SpawnScript), SpawnModules);
		TestTrue(TEXT("It is first in particle spawn"), SpawnModules.Num() > 0 && SpawnModules[0]->FunctionScript == Module);

		TestTrue(TEXT("Undo removes it from spawn"), GEditor->UndoTransaction());
		TestTrue(TEXT("Undo removes it from update"), GEditor->UndoTransaction());
		TestEqual(TEXT("The update stack is as it was"), UpdateModules().Num(), NumModules);
	});

	It("Setting a definition replaces the module that stacks call, and can be undone", [this]()
	{
		UNiagaraScript* Module = CreateSizeModule(500.0f);
		AddToStack(System.Get(), System->GetEmitterHandles()[0], ENiagaraEditApiScriptUsage::ParticleUpdate, FGuid(), Module);
		TestDrawnSize(TEXT("It first draws at 500"), 500.0f, 500.0f);

		// A renamed input with a new default, so the calling module has to follow the new signature.
		FNiagaraApiCodeModuleDefinition Replacement;
		FNiagaraApiCodeModuleParameter& Width = Replacement.Inputs.Add_GetRef(Parameter(FNiagaraTypeDefinition::GetFloatDef(), TEXT("Module.Width")));
		Width.Default = Api()->Literals->MakeFloat(300.0f);
		Replacement.Outputs.Add(Parameter(FNiagaraTypeDefinition::GetVec2Def(), TEXT("Particles.SpriteSize")));
		Replacement.Code = TEXT("SpriteSize = float2(Width, Width) * 3.0;");
		const int32 QueueLength = Transactions->GetQueueLength();
		TestNotRaised(TEXT("Setting the definition"), [this, Module, &Replacement]() { Api()->CodeModules->SetCodeModule(Module, Replacement); });
		TestEqual(TEXT("It is one undo step"), Transactions->GetQueueLength(), QueueLength + 1);
		TestEqual(TEXT("The script is kept"), UpdateModules().Last()->FunctionScript.Get(), Module);
		TestEqual(TEXT("The definition reads back"), Api()->CodeModules->GetCodeModule(Module).Code, Replacement.Code);
		TestDrawnSize(TEXT("The stack runs the new code"), 900.0f, 900.0f);

		// An input kept with no default given is reset rather than keeping the one it had.
		FNiagaraApiCodeModuleDefinition NoDefault = Replacement;
		NoDefault.Inputs[0].Default = FNiagaraApiLiteral();
		TestNotRaised(TEXT("Setting it again without a default"), [this, Module, &NoDefault]() { Api()->CodeModules->SetCodeModule(Module, NoDefault); });
		TestEqual(TEXT("The kept input's default is zero"), Api()->Literals->GetFloat(Api()->CodeModules->GetCodeModule(Module).Inputs[0].Default), 0.0f);
		TestTrue(TEXT("Undo restores the default"), GEditor->UndoTransaction());

		TestTrue(TEXT("Undo restores the old definition"), GEditor->UndoTransaction());
		TestEqual(TEXT("The old code reads back"), Api()->CodeModules->GetCodeModule(Module).Code, MakeSizeDefinition(500.0f).Code);
		TestDrawnSize(TEXT("The stack runs the old code again"), 500.0f, 500.0f);
	});

	It("A changed default reaches the modules in stacks still at the old one, and keeps values changed there", [this]()
	{
		UNiagaraScript* Module = CreateSizeModule(500.0f);
		AddToStack(System.Get(), System->GetEmitterHandles()[0], ENiagaraEditApiScriptUsage::ParticleUpdate, FGuid(), Module);
		AddToStack(System.Get(), System->GetEmitterHandles()[0], ENiagaraEditApiScriptUsage::ParticleUpdate, FGuid(), Module);
		TestDrawnSize(TEXT("Both draw at 500"), 500.0f, 500.0f);
		const TArray<UNiagaraNodeFunctionCall*> Modules = UpdateModules();
		UNiagaraScript* UpdateScript = FNiagaraEditorUtilities::GetScriptFromSystem(*System, EmitterId, ENiagaraScriptUsage::ParticleUpdateScript, FGuid());
		if (!TestTrue(TEXT("Both are in the stack"), Modules.Num() >= 2 && Modules.Last(1)->FunctionScript == Module && Modules.Last()->FunctionScript == Module) || !TestNotNull(TEXT("The update script"), UpdateScript))
		{
			return;
		}
		// The stack keeps each module's value in the scripts compiling it; changing it there is what editing the input in the stack does.
		const FString UniqueEmitterName = System->GetEmitterHandles()[0].GetInstance().Emitter->GetUniqueEmitterName();
		auto PlacedValue = [UniqueEmitterName](const UNiagaraNodeFunctionCall* Caller)
		{
			const FNiagaraParameterHandle Handle = FNiagaraParameterHandle::CreateAliasedModuleParameterHandle(FNiagaraParameterHandle(TEXT("Module.Size")), Caller);
			return FNiagaraStackGraphUtilities::CreateRapidIterationParameter(UniqueEmitterName, ENiagaraScriptUsage::ParticleUpdateScript, Handle.GetParameterHandleString(), FNiagaraTypeDefinition::GetFloatDef());
		};
		auto GetPlaced = [UpdateScript](const FNiagaraVariable& Value)
		{
			const uint8* Data = UpdateScript->RapidIterationParameters.GetParameterData(Value);
			return Data != nullptr ? *reinterpret_cast<const float*>(Data) : -1.0f;
		};
		const FNiagaraVariable Untouched = PlacedValue(Modules.Last(1));
		const FNiagaraVariable Changed = PlacedValue(Modules.Last());
		// Held as the stack holds them, which a compile served from the cache does not do for new modules.
		const float DefaultSize = 500.0f;
		const float ChangedSize = 123.0f;
		UpdateScript->RapidIterationParameters.SetParameterData(reinterpret_cast<const uint8*>(&DefaultSize), Untouched, true);
		UpdateScript->RapidIterationParameters.SetParameterData(reinterpret_cast<const uint8*>(&ChangedSize), Changed, true);

		TestNotRaised(TEXT("Changing the default"), [this, Module]() { Api()->CodeModules->SetCodeModule(Module, MakeSizeDefinition(200.0f)); });
		TestEqual(TEXT("The module still at the old default takes the new one"), GetPlaced(Untouched), 200.0f);
		TestEqual(TEXT("The module changed in the stack keeps its value"), GetPlaced(Changed), ChangedSize);

		TestTrue(TEXT("Undo"), GEditor->UndoTransaction());
		TestEqual(TEXT("Undo restores the old default in the stack"), GetPlaced(Untouched), 500.0f);
	});

	It("Refuses a definition that would not work, changing nothing", [this]()
	{
		UNiagaraScript* Module = CreateSizeModule(500.0f);
		const int32 QueueLength = Transactions->GetQueueLength();
		const FString Code = Api()->CodeModules->GetCodeModule(Module).Code;
		auto Set = [this, Module](const FNiagaraApiCodeModuleDefinition& Definition) { return [this, Module, Definition]() { Api()->CodeModules->SetCodeModule(Module, Definition); }; };

		FNiagaraApiCodeModuleDefinition BadCode = MakeSizeDefinition(1.0f);
		BadCode.Code = TEXT("SpriteSize = float2(Size, Missing);");
		TestRaised(TEXT("Code that does not compile"), Set(BadCode), TEXT("Unknown identifier 'Missing'"));

		FNiagaraApiCodeModuleDefinition SameCodeName = MakeSizeDefinition(1.0f);
		SameCodeName.Inputs.Add(Parameter(FNiagaraTypeDefinition::GetFloatDef(), TEXT("Particles.Size")));
		TestRaised(TEXT("Two parameters with one code name"), Set(SameCodeName), TEXT("give one of them a code_name"));

		FNiagaraApiCodeModuleDefinition BadCodeName = MakeSizeDefinition(1.0f);
		BadCodeName.Inputs[0].CodeName = TEXT("Not A Name");
		TestRaised(TEXT("A code name that is not an identifier"), Set(BadCodeName), TEXT("is not an identifier"));

		FNiagaraApiCodeModuleDefinition KeywordCodeName = MakeSizeDefinition(1.0f);
		KeywordCodeName.Inputs[0].CodeName = TEXT("Output");
		TestRaised(TEXT("A code name the shader code reserves"), Set(KeywordCodeName), TEXT("is a reserved word in the generated shader code"));

		FNiagaraApiCodeModuleDefinition DoubleUnderscore = MakeSizeDefinition(1.0f);
		DoubleUnderscore.Inputs[0].CodeName = TEXT("Size__Scale");
		TestRaised(TEXT("A code name with two underscores in a row"), Set(DoubleUnderscore), TEXT("two underscores in a row"));

		FNiagaraApiCodeModuleDefinition ReadDefault = MakeSizeDefinition(1.0f);
		FNiagaraApiCodeModuleParameter& Age = ReadDefault.Inputs.Add_GetRef(Parameter(FNiagaraTypeDefinition::GetFloatDef(), TEXT("Particles.NormalizedAge")));
		Age.Default = Api()->Literals->MakeFloat(1.0f);
		TestRaised(TEXT("A default on an input read from the particles"), Set(ReadDefault), TEXT("only inputs in the Module namespace take"));

		FNiagaraApiCodeModuleDefinition WrongDefault = MakeSizeDefinition(1.0f);
		WrongDefault.Inputs[0].Default = Api()->Literals->MakeInt(1);
		TestRaised(TEXT("A default of another type"), Set(WrongDefault), TEXT("literals.make_float"));

		FNiagaraApiCodeModuleDefinition InterfaceOutput = MakeSizeDefinition(1.0f);
		InterfaceOutput.Outputs.Add(Parameter(FNiagaraTypeDefinition(UNiagaraDataInterfaceCurve::StaticClass()), TEXT("Particles.Curve")));
		TestRaised(TEXT("A data interface output"), Set(InterfaceOutput), TEXT("and bool values of one to four components."));

		FNiagaraApiCodeModuleDefinition IdOutput = MakeSizeDefinition(1.0f);
		IdOutput.Outputs.Add(Parameter(FNiagaraTypeDefinition::GetIDDef(), TEXT("Particles.RibbonID")));
		TestRaised(TEXT("An ID output says how the stack makes one"), Set(IdOutput), TEXT("MakeNiagaraIDFromInt"));

		FNiagaraApiCodeModuleDefinition ReadOnlyOutput = MakeSizeDefinition(1.0f);
		ReadOnlyOutput.Outputs[0].Variable.Name = TEXT("User.SpriteSize");
		TestRaised(TEXT("An output a module cannot write"), Set(ReadOnlyOutput), TEXT("namespace a module cannot write"));
		ReadOnlyOutput.Outputs[0].Variable.Name = TEXT("Indices.SpriteSize");
		TestRaised(TEXT("An external constant"), Set(ReadOnlyOutput), TEXT("namespace a module cannot write"));

		FNiagaraApiCodeModuleDefinition EngineManaged = MakeSizeDefinition(1.0f);
		EngineManaged.Outputs.Add(Parameter(FNiagaraTypeDefinition::GetIntDef(), TEXT("Particles.UniqueID"), TEXT("OutId")));
		EngineManaged.Code = TEXT("SpriteSize = float2(Size, Size); OutId = 1;");
		TestRaised(TEXT("An attribute the engine manages"), Set(EngineManaged), TEXT("the engine manages"));

		FNiagaraApiCodeModuleDefinition AliveOutput = MakeSizeDefinition(1.0f);
		AliveOutput.Outputs.Add(Parameter(FNiagaraTypeDefinition::GetBoolDef(), TEXT("DataInstance.Alive"), TEXT("OutAlive")));
		AliveOutput.Code = TEXT("SpriteSize = float2(Size, Size); OutAlive = false;");
		TestRaised(TEXT("The alive flag"), Set(AliveOutput), TEXT("namespace a module cannot write"));

		FNiagaraApiCodeModuleDefinition WrongStack = MakeSizeDefinition(1.0f);
		WrongStack.Usages = { ENiagaraEditApiScriptUsage::ParticleUpdate, ENiagaraEditApiScriptUsage::SystemUpdate };
		TestRaised(TEXT("A particle output from a module listing a system stack"), Set(WrongStack), TEXT("cannot be written in a"));

		FNiagaraApiCodeModuleDefinition NoStack = MakeSizeDefinition(1.0f);
		NoStack.Usages = { ENiagaraEditApiScriptUsage::GpuCompute };
		TestRaised(TEXT("A usage that is not a stack"), Set(NoStack), TEXT("is not a stack a module can be added to"));

		// Validation reports what setting would refuse, all of it at once, without a module.
		TestTrue(TEXT("A valid definition validates"), Api()->CodeModules->ValidateCodeModule(MakeSizeDefinition(1.0f)).IsEmpty());
		const TArray<FString> CodeProblems = Api()->CodeModules->ValidateCodeModule(BadCode);
		TestTrue(TEXT("Validation reports code that does not compile"), CodeProblems.Num() == 1 && CodeProblems[0].Contains(TEXT("Line 1, column")) && CodeProblems[0].Contains(TEXT("Unknown identifier 'Missing'")));
		FNiagaraApiCodeModuleDefinition TwoProblems = BadCodeName;
		TwoProblems.Outputs[0].Variable.Name = TEXT("User.SpriteSize");
		TestEqual(TEXT("Validation reports every problem"), Api()->CodeModules->ValidateCodeModule(TwoProblems).Num(), 2);
		TestTrue(TEXT("Validation reports a default of another type"), Api()->CodeModules->ValidateCodeModule(WrongDefault).Num() == 1);

		TestEqual(TEXT("No refusal records an undo step"), Transactions->GetQueueLength(), QueueLength);
		TestEqual(TEXT("No refusal changes the module"), Api()->CodeModules->GetCodeModule(Module).Code, Code);

		TestRaised(TEXT("A scratch pad name already taken"), [this]() { Api()->CodeModules->CreateScratchModule(System.Get(), TEXT("SetSize"), MakeSizeDefinition(1.0f)); }, TEXT("set_code_module replaces"));
		TestRaised(TEXT("A scratch pad name that is not an identifier"), [this]() { Api()->CodeModules->CreateScratchModule(System.Get(), TEXT("Set Size"), MakeSizeDefinition(1.0f)); }, TEXT("cannot name a scratch pad"));
		const FName SpawnScriptName = System->GetSystemSpawnScript()->GetFName();
		TestRaised(TEXT("The name of the system's own script"), [this, SpawnScriptName]() { Api()->CodeModules->CreateScratchModule(System.Get(), SpawnScriptName, MakeSizeDefinition(1.0f)); }, TEXT("choose another"));
		TestRaised(TEXT("Creating with code that does not compile"), [this, &BadCode]() { Api()->CodeModules->CreateScratchModule(System.Get(), TEXT("Broken"), BadCode); }, TEXT("Unknown identifier 'Missing'"));
		TestEqual(TEXT("A refused create adds nothing"), Api()->CodeModules->GetScratchModules(System.Get()).Num(), 1);
		TestEqual(TEXT("Nor records an undo step"), Transactions->GetQueueLength(), QueueLength);
	});

	It("Adding a module refuses stacks it cannot be placed in", [this]()
	{
		UNiagaraScript* Module = CreateSizeModule(500.0f);
		const int32 NumModules = UpdateModules().Num();
		TestRaised(TEXT("A stack the module does not list"), [this, Module]() { AddToStack(System.Get(), System->GetEmitterHandles()[0], ENiagaraEditApiScriptUsage::EmitterUpdate, FGuid(), Module); }, TEXT("cannot be added to the"));
		TestRaised(TEXT("An index past the end"), [this, Module, NumModules]() { AddToStack(System.Get(), System->GetEmitterHandles()[0], ENiagaraEditApiScriptUsage::ParticleUpdate, FGuid(), Module, NumModules + 1); }, TEXT("is outside the stack"));
		TestRaised(TEXT("A system usage with an emitter"), [this, Module]() { AddToStack(System.Get(), System->GetEmitterHandles()[0], ENiagaraEditApiScriptUsage::SystemUpdate, FGuid(), Module); }, TEXT("names no stack"));
		TestRaised(TEXT("An emitter usage without one"), [this, Module]() { AddToStack(System.Get(), FNiagaraEmitterHandle(), ENiagaraEditApiScriptUsage::ParticleUpdate, FGuid(), Module); }, TEXT("names no stack"));
		TestRaised(TEXT("A usage that is not a stack"), [this, Module]() { AddToStack(System.Get(), System->GetEmitterHandles()[0], ENiagaraEditApiScriptUsage::GpuCompute, FGuid(), Module); }, TEXT("names no stack"));
		TestRaised(TEXT("An emitter the system does not have"), [this, Module]() { AddToStack(System.Get(), FNiagaraEmitterHandle(System->GetEmitterHandles()[0].GetInstance()), ENiagaraEditApiScriptUsage::ParticleUpdate, FGuid(), Module); }, TEXT("does not have the emitter the stack handle names"));

		FNiagaraApiCodeModuleDefinition StageDefinition = MakeSizeDefinition(1.0f);
		StageDefinition.Usages = { ENiagaraEditApiScriptUsage::SimulationStage };
		UNiagaraScript* StageModule = Api()->CodeModules->CreateScratchModule(System.Get(), TEXT("StageSize"), StageDefinition);
		TestRaised(TEXT("A simulation stage the emitter does not have"), [this, StageModule]() { AddToStack(System.Get(), System->GetEmitterHandles()[0], ENiagaraEditApiScriptUsage::SimulationStage, FGuid::NewGuid(), StageModule); }, TEXT("read its stacks again"));

		const FNiagaraEmitterHandle LightweightHandle = Api()->Lightweight->AddLightweightEmitter(System.Get());
		TestRaised(TEXT("A lightweight emitter"), [this, Module, LightweightHandle]() { AddToStack(System.Get(), LightweightHandle, ENiagaraEditApiScriptUsage::ParticleUpdate, FGuid(), Module); }, TEXT("is lightweight"));

		TStrongObjectPtr<UNiagaraSystem> OtherSystem(FNiagaraEditorTestUtilities::CreateTestSystemForEmitter(BaseEmitter.Get()));
		TestRaised(TEXT("Another system's scratch pad"), [this, &OtherSystem, Module]() { AddToStack(OtherSystem.Get(), OtherSystem->GetEmitterHandles()[0], ENiagaraEditApiScriptUsage::ParticleUpdate, FGuid(), Module); }, TEXT("make it a scratch pad of this system"));
		OtherSystem->KillAllActiveCompilations();
		TestEqual(TEXT("Nothing was added"), UpdateModules().Num(), NumModules);
	});

	It("A simulation stage takes Emitter outputs only of the data interface it iterates over, when adding the module and when setting it", [this]()
	{
		// Simulation stages run on GPU emitters only.
		System->GetEmitterHandles()[0].GetEmitterData()->SimTarget = ENiagaraSimTarget::GPUComputeSim;
		UNiagaraSimulationStageGeneric* Stage = Cast<UNiagaraSimulationStageGeneric>(Api()->SimulationStages->AddSimulationStage(System.Get(), System->GetEmitterHandles()[0], UNiagaraSimulationStageGeneric::StaticClass()));
		if (!TestNotNull(TEXT("The stage is added"), Stage))
		{
			return;
		}
		const FGuid StageId = Stage->Script->GetUsageId();

		FNiagaraApiCodeModuleDefinition Definition;
		Definition.Outputs.Add(Parameter(FNiagaraTypeDefinition::GetFloatDef(), TEXT("Emitter.Grid.Density")));
		Definition.Code = TEXT("Density = 1.0;");
		Definition.Usages = { ENiagaraEditApiScriptUsage::SimulationStage };
		UNiagaraScript* Module = nullptr;
		TestNotRaised(TEXT("Creating the module"), [this, &Module, &Definition]() { Module = Api()->CodeModules->CreateScratchModule(System.Get(), TEXT("WriteDensity"), Definition); });
		if (!TestNotNull(TEXT("The module"), Module))
		{
			return;
		}
		auto Add = [this, Module, StageId]() { AddToStack(System.Get(), System->GetEmitterHandles()[0], ENiagaraEditApiScriptUsage::SimulationStage, StageId, Module); };
		const int32 QueueLength = Transactions->GetQueueLength();
		TestRaised(TEXT("A stage iterating over particles"), Add, TEXT("does not iterate over a data interface"));
		Stage->IterationSource = ENiagaraIterationSource::DataInterface;
		Stage->DataInterface.BoundVariable = FNiagaraVariable(FNiagaraTypeDefinition(UNiagaraDataInterfaceGrid2DCollection::StaticClass()), TEXT("Emitter.Other"));
		TestRaised(TEXT("A stage iterating over another data interface"), Add, TEXT("which iterates over Emitter.Other"));
		TestEqual(TEXT("Neither refusal records an undo step"), Transactions->GetQueueLength(), QueueLength);

		Stage->DataInterface.BoundVariable.SetName(TEXT("Emitter.Grid"));
		TestNotRaised(TEXT("A stage iterating over the data interface it writes"), Add);
		TArray<UNiagaraNodeFunctionCall*> Callers;
		FNiagaraEditorUtilities::GetReferencingFunctionCallNodes(Module, Callers);
		TestEqual(TEXT("The stage calls the module"), Callers.Num(), 1);

		// Placed there, the module cannot be set to write a value the stage would drop.
		FNiagaraApiCodeModuleDefinition OtherInterface = Definition;
		OtherInterface.Outputs[0].Variable.Name = TEXT("Emitter.Other.Density");
		TestRaised(TEXT("Setting it to write another data interface's value"), [this, Module, &OtherInterface]() { Api()->CodeModules->SetCodeModule(Module, OtherInterface); }, TEXT("which iterates over Emitter.Grid"));
		TestEqual(TEXT("The refused set changes nothing"), Api()->CodeModules->GetCodeModule(Module).Outputs[0].Variable.Name, FName(TEXT("Emitter.Grid.Density")));
		FNiagaraApiCodeModuleDefinition StackContext = Definition;
		StackContext.Outputs[0].Variable.Name = TEXT("StackContext.Density");
		TestNotRaised(TEXT("Setting it to write the stack context"), [this, Module, &StackContext]() { Api()->CodeModules->SetCodeModule(Module, StackContext); });
	});

	It("Removing a scratch module removes the modules calling it from the stacks, in one undo step", [this]()
	{
		UNiagaraScript* Module = CreateSizeModule(500.0f);
		const int32 NumModules = UpdateModules().Num();
		AddToStack(System.Get(), System->GetEmitterHandles()[0], ENiagaraEditApiScriptUsage::ParticleUpdate, FGuid(), Module);
		const int32 QueueLength = Transactions->GetQueueLength();
		TestNotRaised(TEXT("Removing"), [this, Module]() { Api()->CodeModules->RemoveScratchModule(System.Get(), Module); });
		TestFalse(TEXT("The system no longer lists it"), Api()->CodeModules->GetScratchModules(System.Get()).Contains(Module));
		TestEqual(TEXT("The module calling it is removed from the stack"), UpdateModules().Num(), NumModules);
		TestEqual(TEXT("It is one undo step"), Transactions->GetQueueLength(), QueueLength + 1);
		TestEqual(TEXT("The system still compiles"), Api()->Compilation->Compile(System.Get(), false, 120.0f).Status, ENiagaraEditApiCompileStatus::UpToDate);
		TestRaised(TEXT("Removing it again"), [this, Module]() { Api()->CodeModules->RemoveScratchModule(System.Get(), Module); }, TEXT("is not one of the scratch pads"));

		TestTrue(TEXT("Undo restores it"), GEditor->UndoTransaction());
		TestTrue(TEXT("The system lists it again"), Api()->CodeModules->GetScratchModules(System.Get()).Contains(Module));
		TestTrue(TEXT("And the stack calls it again"), UpdateModules().Num() == NumModules + 1 && UpdateModules().Last()->FunctionScript == Module);

		// Its name is free again once it is removed, though the removed script keeps it for undo.
		TestNotRaised(TEXT("Removing it once more"), [this, Module]() { Api()->CodeModules->RemoveScratchModule(System.Get(), Module); });
		UNiagaraScript* Recreated = nullptr;
		TestNotRaised(TEXT("Reusing its name"), [this, &Recreated]() { Recreated = Api()->CodeModules->CreateScratchModule(System.Get(), TEXT("SetSize"), MakeSizeDefinition(1.0f)); });
		TestTrue(TEXT("The new module has the name"), Recreated != nullptr && Recreated->GetFName() == FName(TEXT("SetSize")));
	});

	It("Data interface inputs are called from the code, and a module asset is set the same way", [this]()
	{
		FNiagaraApiCodeModuleDefinition Definition;
		Definition.Inputs.Add(Parameter(FNiagaraTypeDefinition(UNiagaraDataInterfaceCurve::StaticClass()), TEXT("Module.Curve")));
		Definition.Inputs.Add(Parameter(FNiagaraTypeDefinition::GetFloatDef(), TEXT("Particles.NormalizedAge"), TEXT("Age")));
		Definition.Outputs.Add(Parameter(FNiagaraTypeDefinition::GetVec2Def(), TEXT("Particles.SpriteSize")));
		Definition.Code = TEXT("SpriteSize = float2(1.0, 1.0) * (Curve.SampleCurve(Age) + 600.0);");

		// A module asset in a package of its own, as the content browser makes one.
		UPackage* Package = CreatePackage(*FString::Printf(TEXT("/Temp/NiagaraCodeModuleTest_%s"), *FGuid::NewGuid().ToString()));
		TStrongObjectPtr<UNiagaraScript> Asset(NewObject<UNiagaraScript>(Package, TEXT("CurveSize"), RF_Public | RF_Standalone | RF_Transactional));
		Asset->Usage = ENiagaraScriptUsage::Module;
		UNiagaraScriptFactoryNew::InitializeScript(Asset.Get());
		TestTrue(TEXT("The script is an asset"), Asset->IsAsset());
		TestRaised(TEXT("A module this area did not generate"), [this, &Asset]() { Api()->CodeModules->GetCodeModule(Asset.Get()); }, TEXT("is not a code module"));

		TestNotRaised(TEXT("Setting the asset's definition"), [this, &Asset, &Definition]() { Api()->CodeModules->SetCodeModule(Asset.Get(), Definition); });
		TestTrue(TEXT("It is still an asset"), Asset->IsAsset());
		TestEqual(TEXT("The definition reads back"), Api()->CodeModules->GetCodeModule(Asset.Get()).Code, Definition.Code);
		TestNotRaised(TEXT("Adding the asset to a stack"), [this, &Asset]() { AddToStack(System.Get(), System->GetEmitterHandles()[0], ENiagaraEditApiScriptUsage::ParticleUpdate, FGuid(), Asset.Get()); });
		TestDrawnSize(TEXT("The curve's value is added to the size"), 600.0f, 601.0f);

		// An emitter asset's stack, with no system, holds the asset's default as its own value, and follows a new one.
		TestNotRaised(TEXT("Setting the size definition"), [this, &Asset]() { Api()->CodeModules->SetCodeModule(Asset.Get(), MakeSizeDefinition(500.0f)); });
		UNiagaraScript* EmitterUpdate = BaseEmitter->GetLatestEmitterData()->UpdateScriptProps.Script;
		UNiagaraNodeOutput* EmitterOutput = EmitterUpdate != nullptr ? FNiagaraEditorUtilities::GetScriptOutputNode(*EmitterUpdate) : nullptr;
		UNiagaraNodeFunctionCall* EmitterCaller = EmitterOutput != nullptr ? FNiagaraStackGraphUtilities::AddScriptModuleToStack(Asset.Get(), *EmitterOutput, INDEX_NONE, FString(), FGuid()) : nullptr;
		if (TestNotNull(TEXT("The asset is in the emitter asset's stack"), EmitterCaller))
		{
			const FNiagaraParameterHandle Handle = FNiagaraParameterHandle::CreateAliasedModuleParameterHandle(FNiagaraParameterHandle(TEXT("Module.Size")), EmitterCaller);
			const FNiagaraVariable Value = FNiagaraStackGraphUtilities::CreateRapidIterationParameter(BaseEmitter->GetUniqueEmitterName(), ENiagaraScriptUsage::ParticleUpdateScript, Handle.GetParameterHandleString(), FNiagaraTypeDefinition::GetFloatDef());
			const float DefaultSize = 500.0f;
			EmitterUpdate->RapidIterationParameters.SetParameterData(reinterpret_cast<const uint8*>(&DefaultSize), Value, true);
			TestNotRaised(TEXT("Changing the default"), [this, &Asset]() { Api()->CodeModules->SetCodeModule(Asset.Get(), MakeSizeDefinition(200.0f)); });
			const uint8* Data = EmitterUpdate->RapidIterationParameters.GetParameterData(Value);
			TestEqual(TEXT("The emitter asset's value takes the new default"), Data != nullptr ? *reinterpret_cast<const float*>(Data) : -1.0f, 200.0f);
		}

		Asset->ClearFlags(RF_Public | RF_Standalone);
		Asset->MarkAsGarbage();
	});

	It("Lists the global functions code can call, with what they do", [this]()
	{
		const TArray<FNiagaraApiCodeFunction> Functions = Api()->CodeModules->GetGlobalFunctions();
		const FNiagaraApiCodeFunction* Lerp = Functions.FindByPredicate([](const FNiagaraApiCodeFunction& Function) { return Function.Signature == TEXT("floatN lerp(floatN A, floatN B, floatN Alpha)"); });
		const FNiagaraApiCodeFunction* ExecIndex = Functions.FindByPredicate([](const FNiagaraApiCodeFunction& Function) { return Function.Signature == TEXT("int ExecIndex()"); });
		TestTrue(TEXT("lerp is listed and reads data"), Lerp != nullptr && !Lerp->bChangesData);
		TestTrue(TEXT("ExecIndex is listed with what it returns"), ExecIndex != nullptr && ExecIndex->Description.Contains(TEXT("index")));
		TestTrue(TEXT("Every global function has a description and can be called"), Algo::AllOf(Functions, [](const FNiagaraApiCodeFunction& Function) { return !Function.Description.IsEmpty() && Function.UnsupportedReason.IsEmpty(); }));
	});

	It("Describes how code imports and calls a function script, and why it cannot import one", [this]()
	{
		const UNiagaraScript* Rotate = LoadObject<UNiagaraScript>(nullptr, TEXT("/Niagara/Functions/Rotation/MultiplyVectorWithQuaternion.MultiplyVectorWithQuaternion"));
		FString Lines;
		TestNotRaised(TEXT("Describing MultiplyVectorWithQuaternion"), [&Lines, Rotate]() { Lines = Api()->CodeModules->DescribeFunctionScript(Rotate); });
		TestTrue(TEXT("It starts with the import line"), Lines.StartsWith(TEXT("import Niagara.Functions.Rotation.MultiplyVectorWithQuaternion;\n// MultiplyVectorWithQuaternion(float3 ")));
		TestTrue(TEXT("And ends with a call returning its output"), Lines.Contains(TEXT(" = MultiplyVectorWithQuaternion(")));
		TestRaised(TEXT("A null script"), []() { Api()->CodeModules->DescribeFunctionScript(nullptr); }, TEXT("Script is null."));
		UNiagaraScript* Transient = NewObject<UNiagaraScript>(GetTransientPackage());
		TestRaised(TEXT("A script no import line can name"), [Transient]() { Api()->CodeModules->DescribeFunctionScript(Transient); }, TEXT("cannot be imported"));
	});

	It("Lists the functions code can call on a data interface input, and why it cannot call the others", [this]()
	{
		const TArray<FNiagaraApiCodeFunction> CurveFunctions = Api()->CodeModules->GetDataInterfaceFunctions(FNiagaraApiTypeDescriptor::FromTypeDefinition(FNiagaraTypeDefinition(UNiagaraDataInterfaceCurve::StaticClass())));
		const FNiagaraApiCodeFunction* Sample = CurveFunctions.FindByPredicate([](const FNiagaraApiCodeFunction& Function) { return Function.Signature == TEXT("SampleCurve(float X, out float Value)"); });
		if (TestNotNull(TEXT("The curve lists SampleCurve as code calls it"), Sample))
		{
			TestTrue(TEXT("Code can call it"), Sample->UnsupportedReason.IsEmpty());
			TestFalse(TEXT("It reads data"), Sample->bChangesData);
		}

		// Grid functions naming an attribute take a specifier, which code has no syntax for.
		const UClass* GridClass = FindObject<UClass>(nullptr, TEXT("/Script/Niagara.NiagaraDataInterfaceGrid2DCollection"));
		const TArray<FNiagaraApiCodeFunction> GridFunctions = GridClass != nullptr ? Api()->CodeModules->GetDataInterfaceFunctions(FNiagaraApiTypeDescriptor::FromTypeDefinition(FNiagaraTypeDefinition(const_cast<UClass*>(GridClass)))) : TArray<FNiagaraApiCodeFunction>();
		const FNiagaraApiCodeFunction* SetFloat = GridFunctions.FindByPredicate([](const FNiagaraApiCodeFunction& Function) { return Function.Signature.StartsWith(TEXT("SetFloatValue(")); });
		if (TestNotNull(TEXT("The grid lists SetFloatValue"), SetFloat))
		{
			TestTrue(TEXT("Saying why code cannot call it"), SetFloat->UnsupportedReason.Contains(TEXT("Attribute specifier")));
			TestTrue(TEXT("It changes data"), SetFloat->bChangesData);
		}

		// The camera names a function CPU/GPU. The slash breaks words as a space does, so code calls it without one.
		const UClass* CameraClass = FindObject<UClass>(nullptr, TEXT("/Script/Niagara.NiagaraDataInterfaceCamera"));
		const TArray<FNiagaraApiCodeFunction> CameraFunctions = CameraClass != nullptr ? Api()->CodeModules->GetDataInterfaceFunctions(FNiagaraApiTypeDescriptor::FromTypeDefinition(FNiagaraTypeDefinition(const_cast<UClass*>(CameraClass)))) : TArray<FNiagaraApiCodeFunction>();
		const FNiagaraApiCodeFunction* CpuGpu = CameraFunctions.FindByPredicate([](const FNiagaraApiCodeFunction& Function) { return Function.Signature.StartsWith(TEXT("GetCameraPropertiesCPUGPU(")); });
		TestTrue(TEXT("A function named with a slash is listed under the name code calls it by"), CpuGpu != nullptr && CpuGpu->UnsupportedReason.IsEmpty());

		const UClass* ArrayBaseClass = FindObject<UClass>(nullptr, TEXT("/Script/Niagara.NiagaraDataInterfaceArray"));
		if (TestNotNull(TEXT("The array base class"), ArrayBaseClass))
		{
			TestRaised(TEXT("An abstract data interface type"), [this, ArrayBaseClass]() { Api()->CodeModules->GetDataInterfaceFunctions(FNiagaraApiTypeDescriptor::FromTypeDefinition(FNiagaraTypeDefinition(const_cast<UClass*>(ArrayBaseClass)))); }, TEXT("is abstract"));
		}
		TestRaised(TEXT("A type that is not a data interface"), [this]() { Api()->CodeModules->GetDataInterfaceFunctions(FNiagaraApiTypeDescriptor::FromTypeDefinition(FNiagaraTypeDefinition::GetFloatDef())); }, TEXT("is not a data interface type"));
	});

	It("The areas are Python callable only, and every write can join a caller's transaction", [this]()
	{
		static const FName NAME_PythonCallable(TEXT("PythonCallable"));
		static const FName NAME_ShouldTransact(TEXT("bShouldTransact"));
		auto CheckArea = [this](UClass* Area, int32 ExpectedFunctions)
		{
			int32 NumFunctions = 0;
			for (TFieldIterator<UFunction> FunctionIt(Area, EFieldIteratorFlags::ExcludeSuper); FunctionIt; ++FunctionIt)
			{
				const UFunction* Function = *FunctionIt;
				++NumFunctions;
				TestTrue(FString::Printf(TEXT("%s is PythonCallable"), *Function->GetName()), Function->HasMetaData(NAME_PythonCallable));
				TestFalse(FString::Printf(TEXT("%s is not BlueprintCallable"), *Function->GetName()), Function->HasAnyFunctionFlags(FUNC_BlueprintCallable));
				if (!Function->HasAnyFunctionFlags(FUNC_Const))
				{
					TestNotNull(FString::Printf(TEXT("%s takes bShouldTransact"), *Function->GetName()), Function->FindPropertyByName(NAME_ShouldTransact));
				}
			}
			TestEqual(FString::Printf(TEXT("%s's calls"), *Area->GetName()), NumFunctions, ExpectedFunctions);
		};
		CheckArea(UNiagaraEditApiCodeModules::StaticClass(), 9);
		CheckArea(UNiagaraEditApiStacks::StaticClass(), 18);
#if WITH_METADATA
		for (const UScriptStruct* Struct : { FNiagaraApiCodeModuleParameter::StaticStruct(), FNiagaraApiCodeModuleDefinition::StaticStruct(), FNiagaraApiCodeFunction::StaticStruct(), FNiagaraStackHandle::StaticStruct(), FNiagaraApiModuleData::StaticStruct(), FNiagaraApiDynamicInputData::StaticStruct(), FNiagaraScriptCallHandle::StaticStruct(), FNiagaraModuleHandle::StaticStruct(), FNiagaraDynamicInputHandle::StaticStruct(), FNiagaraApiInputData::StaticStruct(), FNiagaraScriptCallInputHandle::StaticStruct(), FNiagaraScriptCallInputValue::StaticStruct(), FNiagaraApiScriptVersionId::StaticStruct(), FNiagaraApiScriptVersion::StaticStruct() })
		{
			TestTrue(FString::Printf(TEXT("%s is a Python type"), *Struct->GetName()), Struct->HasMetaData(TEXT("PythonType")));
		}
#endif

		// As a Python script's calls do, inside the transaction the editor runs every script in.
		{
			const FScopedTransaction CallerTransaction(NSLOCTEXT("NiagaraEditApiCodeModulesTests", "CallerTransaction", "Caller's transaction"));
			UNiagaraScript* Module = nullptr;
			TestNotRaised(TEXT("Creating without a transaction"), [this, &Module]() { Module = Api()->CodeModules->CreateScratchModule(System.Get(), TEXT("SetSize"), MakeSizeDefinition(1.0f), false); });
			TestNotRaised(TEXT("Adding without a transaction"), [this, Module]() { AddToStack(System.Get(), System->GetEmitterHandles()[0], ENiagaraEditApiScriptUsage::ParticleUpdate, FGuid(), Module, -1, false); });
			TestNotRaised(TEXT("Setting without a transaction"), [this, Module]() { Api()->CodeModules->SetCodeModule(Module, MakeSizeDefinition(2.0f), false); });
			TestNotRaised(TEXT("Removing without a transaction"), [this, Module]() { Api()->CodeModules->RemoveScratchModule(System.Get(), Module, false); });
		}
		if (TestEqual(TEXT("All of it is the caller's one undo step"), Transactions->GetQueueLength(), 1))
		{
			TestEqual(TEXT("Which is the caller's"), Transactions->GetTransaction(0)->GetTitle().ToString(), FString(TEXT("Caller's transaction")));
		}
	});
}

#endif // WITH_DEV_AUTOMATION_TESTS
