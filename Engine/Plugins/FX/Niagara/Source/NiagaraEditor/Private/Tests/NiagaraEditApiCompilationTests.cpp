// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "AssetOperations/NiagaraRendererAssetOperations.h"
#include "AssetOperations/NiagaraSystemAssetOperations.h"
#include "AssetRegistry/AssetRegistryModule.h"
#include "Blueprint/ScriptExceptionCapture.h"
#include "EditApi/NiagaraEditApiCompilation.h"
#include "EditApi/NiagaraEditApiSubsystem.h"
#include "Editor.h"
#include "HAL/FileManager.h"
#include "Logging/LogScopedVerbosityOverride.h"
#include "Logging/LogSuppressionInterface.h"
#include "MaterialDomain.h"
#include "Materials/Material.h"
#include "Misc/App.h"
#include "Misc/ScopeExit.h"
#include "NiagaraCompiler.h"
#include "NiagaraEditorTestUtilities.h"
#include "NiagaraEmitter.h"
#include "NiagaraEmitterHandle.h"
#include "NiagaraExternalSystemEditorUtilities.h"
#include "NiagaraMeshRendererProperties.h"
#include "NiagaraNodeFunctionCall.h"
#include "NiagaraScript.h"
#include "NiagaraScriptMergeManager.h"
#include "NiagaraSpriteRendererProperties.h"
#include "NiagaraSystem.h"
#include "RenderingThread.h"
#include "ShaderCompilerCore.h"
#include "Templates/UnrealTemplate.h"
#include "UObject/ObjectSaveContext.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"
#include "ViewModels/NiagaraEmitterHandleViewModel.h"
#include "ViewModels/NiagaraSystemScriptViewModel.h"
#include "ViewModels/NiagaraSystemViewModel.h"
#include "ViewModels/Stack/NiagaraStackFunctionInput.h"
#include "ViewModels/Stack/NiagaraStackModuleItem.h"
#include "ViewModels/Stack/NiagaraStackViewModel.h"

namespace UE::Niagara::EditApi::Private
{
	extern bool GForceRenderingBringUpForTest;
}

namespace NiagaraEditApiCompilationTestsPrivate
{

/** The API as Python reaches it, unreal.get_editor_subsystem(unreal.NiagaraEditApiSubsystem).compilation. */
UNiagaraEditApiCompilation* Api()
{
	return GEditor->GetEditorSubsystem<UNiagaraEditApiSubsystem>()->Compilation;
}

const TCHAR* FountainPath = TEXT("/Niagara/DefaultAssets/Templates/Emitters/Fountain.Fountain");
const float CompileTimeoutSeconds = 300.0f;

/** A failed compile logs its errors to LogNiagara as a warning, and this module can only reach that category by name. */
FLogCategoryBase* NiagaraLogCategory()
{
	return const_cast<FLogCategoryBase*>(FLogSuppressionInterface::Get().FindCategory(FName(TEXT("LogNiagara"))));
}

/** Writes zero to every sprite size input, so the particles still spawn but draw at zero size. */
int32 ZeroSpriteSizeInputs(UNiagaraScript& Script)
{
	int32 NumZeroed = 0;
	TArray<FNiagaraVariable> Variables;
	Script.RapidIterationParameters.GetParameters(Variables);
	for (const FNiagaraVariable& Variable : Variables)
	{
		if (!Variable.GetName().ToString().Contains(TEXT("Sprite Size")) || Variable.GetType().IsDataInterface() || Variable.GetType().IsUObject())
		{
			continue;
		}
		TArray<uint8> Zeros;
		Zeros.SetNumZeroed(Variable.GetSizeInBytes());
		Script.RapidIterationParameters.SetParameterData(Zeros.GetData(), Variable, true);
		++NumZeroed;
	}
	return NumZeroed;
}

}

BEGIN_DEFINE_SPEC(FNiagaraEditApiCompilationSpec, "Niagara.Editor.EditApi.Compilation", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	TStrongObjectPtr<UNiagaraSystem> System;
	TSharedPtr<FNiagaraSystemViewModel> Model;
	FGuid HandleId;

	/** Script errors Call raised, which Python turns into exceptions. */
	FString CaptureScriptErrors(TFunction<void()>&& Call)
	{
		// The capture claims the error but ThrowScriptException still logs it, and these errors are expected.
		LOG_SCOPE_VERBOSITY_OVERRIDE(LogScript, ELogVerbosity::Error);
		FScopedScriptExceptionCapture Capture;
		FScopedScriptExceptionCapture::CallWithinScriptContext(MoveTemp(Call));
		return Capture.GetCapturedMessage();
	}

	bool CreateSystem(UNiagaraEmitter* Emitter)
	{
		if (!TestNotNull(TEXT("The template emitter loads"), Emitter) || Emitter == nullptr)
		{
			return false;
		}
		System.Reset(FNiagaraEditorTestUtilities::CreateTestSystemForEmitter(Emitter));
		HandleId = System->GetEmitterHandles()[0].GetId();
		return true;
	}

	bool CreateFountain()
	{
		return CreateSystem(FNiagaraEditorTestUtilities::LoadEmitter(NiagaraEditApiCompilationTestsPrivate::FountainPath));
	}

	FVersionedNiagaraEmitterData* EmitterData() const
	{
		return System->GetEmitterHandles()[0].GetEmitterData();
	}

	/** A preview world only runs Niagara with an RHI, so -nullrhi runs skip the simulation cases. */
	bool CanSimulate()
	{
		if (!FApp::CanEverRender())
		{
			AddInfo(TEXT("Skipped: Niagara simulates in a preview world only when the editor can render."));
			return false;
		}
		return true;
	}

	bool CompileSucceeds(const TCHAR* What)
	{
		const FNiagaraEditApiCompileState Result = NiagaraEditApiCompilationTestsPrivate::Api()->Compile(System.Get(), false, NiagaraEditApiCompilationTestsPrivate::CompileTimeoutSeconds);
		return TestEqual(FString::Printf(TEXT("%s: compile succeeds"), What), Result.Status, ENiagaraEditApiCompileStatus::UpToDate);
	}

	/** A stack edit that changes what the emitter's scripts compile from. */
	bool EditEmitterGraph()
	{
		UNiagaraStackFunctionInput* SpawnRateInput = FindStackInput(FName(TEXT("SpawnRate")), FName(TEXT("SpawnRate")));
		if (!TestNotNull(TEXT("The stack shows the SpawnRate module's rate"), SpawnRateInput) || SpawnRateInput == nullptr)
		{
			return false;
		}
		SpawnRateInput->SetCustomExpression(TEXT("12.0"));
		return true;
	}

	bool ExternalStateIsStale()
	{
		FNiagaraExternalEditContext Context(System.Get());
		FNiagaraExt_SystemCompileState State;
		UNiagaraExternalEditUtilities::GetSystemCompileState(System.Get(), State, Context);
		return State.bIsStale;
	}

	UNiagaraStackEntry& EmitterStackRoot()
	{
		if (!Model)
		{
			FNiagaraSystemViewModelOptions Options;
			Options.bCanAutoCompile = false;
			Options.bCanSimulate = false;
			Options.bCompileForEdit = false;
			Model = MakeShared<FNiagaraSystemViewModel>();
			Model->Initialize(*System, Options);
		}
		return *Model->GetEmitterHandleViewModelById(HandleId)->GetEmitterStackViewModel()->GetRootEntry();
	}

	UNiagaraStackFunctionInput* FindStackInput(FName ModuleName, FName InputName)
	{
		TArray<UNiagaraStackFunctionInput*> Inputs;
		EmitterStackRoot().GetUnfilteredChildrenOfType(Inputs, true);
		UNiagaraStackFunctionInput* const* Found = Inputs.FindByPredicate([ModuleName, InputName](const UNiagaraStackFunctionInput* Input)
		{
			return Input->GetInputFunctionCallNode().GetFunctionName() == ModuleName.ToString() && Input->GetInputParameterHandle().GetName() == InputName;
		});
		return Found ? *Found : nullptr;
	}

	const FNiagaraEditApiEmitterSample* OnlyEmitter(const FNiagaraEditApiValidationReport& Report)
	{
		return TestEqual(TEXT("The report has the one emitter"), Report.Emitters.Num(), 1) ? &Report.Emitters[0] : nullptr;
	}

	bool HasProblem(const FNiagaraEditApiValidationReport& Report, const FNiagaraEditApiEmitterSample& Emitter, const TCHAR* Needle) const
	{
		const FString Prefix = Emitter.EmitterHandle.GetName().ToString() + TEXT(": ");
		return Report.Summary.ContainsByPredicate([&Prefix, Needle](const FString& Line) { return Line.StartsWith(Prefix) && Line.Contains(Needle); });
	}

	FString JoinSummary(const FNiagaraEditApiValidationReport& Report) const
	{
		return FString::Join(Report.Summary, TEXT(" | "));
	}
END_DEFINE_SPEC(FNiagaraEditApiCompilationSpec)

void FNiagaraEditApiCompilationSpec::Define()
{
	using namespace NiagaraEditApiCompilationTestsPrivate;

	AfterEach([this]()
	{
		if (Model)
		{
			Model->Cleanup();
			Model.Reset();
		}
		if (System)
		{
			System->KillAllActiveCompilations();
		}
		// The shared merge cache must not retain keys for transient fixture emitters after teardown.
		FNiagaraScriptMergeManager::Get()->ClearMergeAdapterCache();
		System.Reset();
	});

	It("An edit leaves the system stale until it is compiled, for this API and the toolset alike", [this]()
	{
		if (!CreateFountain() || !CompileSucceeds(TEXT("A new system")))
		{
			return;
		}
		FNiagaraEditApiCompileState State = Api()->GetCompileState(System.Get());
		TestEqual(TEXT("A compiled system is up to date"), State.Status, ENiagaraEditApiCompileStatus::UpToDate);
		TestTrue(TEXT("The emitter's particle update script is listed with its handle"), State.Scripts.ContainsByPredicate([this](const FNiagaraEditApiScriptCompileState& Script) { return Script.EmitterHandle.GetId() == HandleId && Script.Usage == ENiagaraEditApiScriptUsage::ParticleUpdate; }));
		TestFalse(TEXT("The toolset reads it as current"), ExternalStateIsStale());

		if (!EditEmitterGraph())
		{
			return;
		}
		State = Api()->GetCompileState(System.Get());
		TestTrue(FString::Printf(TEXT("After an edit it is no longer up to date (%d)"), static_cast<int32>(State.Status)), State.Status == ENiagaraEditApiCompileStatus::Stale || State.Status == ENiagaraEditApiCompileStatus::Compiling);
		// SpawnRate runs in emitter update, which compiles into the system update script.
		TestTrue(TEXT("The system update script is stale"), State.Scripts.ContainsByPredicate([](const FNiagaraEditApiScriptCompileState& Script) { return Script.Usage == ENiagaraEditApiScriptUsage::SystemUpdate && Script.Status == ENiagaraEditApiCompileStatus::Stale; }));
		TestTrue(TEXT("The toolset reads it as stale too, rather than UpToDate"), ExternalStateIsStale());

		if (!CompileSucceeds(TEXT("The edited system")))
		{
			return;
		}
		TestEqual(TEXT("Compiling brings it up to date"), Api()->GetCompileState(System.Get()).Status, ENiagaraEditApiCompileStatus::UpToDate);
		TestFalse(TEXT("The toolset reads it as current again"), ExternalStateIsStale());
	});

	It("Reading diagnostics neither recompiles nor takes compile-for-edit mode from an open editor", [this]()
	{
		if (!CreateFountain())
		{
			return;
		}
		FNiagaraSystemViewModelOptions Options;
		Options.bCanAutoCompile = false;
		Options.bCanSimulate = false;
		Options.bCompileForEdit = true;
		Model = MakeShared<FNiagaraSystemViewModel>();
		Model->Initialize(*System, Options);
		if (!TestTrue(TEXT("The open editor compiles for edit"), System->GetCompileForEdit()) || !CompileSucceeds(TEXT("A system open for edit")))
		{
			return;
		}
		int32 NumCompiles = 0;
		const FDelegateHandle CompiledHandle = System->OnSystemCompiled().AddLambda([&NumCompiles](UNiagaraSystem*) { ++NumCompiles; });
		Api()->GetDiagnostics(System.Get());
		System->OnSystemCompiled().Remove(CompiledHandle);
		TestEqual(TEXT("No compile is applied"), NumCompiles, 0);
		TestTrue(TEXT("The system still compiles for edit"), System->GetCompileForEdit());
		TestFalse(TEXT("No compile is pending"), System->HasOutstandingCompilationRequests(true));
		TestEqual(TEXT("It is still up to date"), Api()->GetCompileState(System.Get()).Status, ENiagaraEditApiCompileStatus::UpToDate);
	});

	It("A view that skips its opening compile still reads each system script's status from the last compile", [this]()
	{
		if (!CreateFountain() || !CompileSucceeds(TEXT("A new system")))
		{
			return;
		}
		FNiagaraSystemViewModelOptions Options;
		Options.bCanAutoCompile = false;
		Options.bCanSimulate = false;
		Options.bCompileForEdit = false;
		Options.bSkipCompileAndResetOnInitialize = true;
		Model = MakeShared<FNiagaraSystemViewModel>();
		Model->Initialize(*System, Options);
		// The stack's compile warning and error issues for a system stage read these statuses.
		for (const UNiagaraScript* Script : { System->GetSystemSpawnScript(), System->GetSystemUpdateScript() })
		{
			const ENiagaraScriptCompileStatus Status = Model->GetSystemScriptViewModel()->GetScriptCompileStatus(Script->GetUsage(), Script->GetUsageId());
			TestEqual(FString::Printf(TEXT("%s reads its last compile's status"), *StaticEnum<ENiagaraScriptUsage>()->GetNameStringByValue(static_cast<int64>(Script->GetUsage()))), Status, Script->GetVMExecutableData().LastCompileStatus);
		}
	});

	It("A broken HLSL expression fails the compile, located at the module whose input holds it", [this]()
	{
		if (!CreateFountain() || !CompileSucceeds(TEXT("A new system")))
		{
			return;
		}
		UNiagaraStackFunctionInput* SpawnRateInput = FindStackInput(FName(TEXT("SpawnRate")), FName(TEXT("SpawnRate")));
		if (!TestNotNull(TEXT("The stack shows the SpawnRate module's rate"), SpawnRateInput) || SpawnRateInput == nullptr)
		{
			return;
		}
		SpawnRateInput->SetCustomExpression(TEXT("this_is_not_hlsl ++ ;"));
		FLogCategoryBase* NiagaraLog = NiagaraLogCategory();
		if (!TestNotNull(TEXT("LogNiagara is registered"), NiagaraLog))
		{
			return;
		}
		// The compiler's error log is expected here, and its shader error lines would read as real failures in the test output.
		LOG_SCOPE_VERBOSITY_OVERRIDE(LogNiagaraCompiler, ELogVerbosity::Fatal);
		FLogScopedVerbosityOverride QuietNiagaraLog(NiagaraLog, ELogVerbosity::Error);

		const FNiagaraEditApiCompileState Result = Api()->Compile(System.Get(), false, CompileTimeoutSeconds);
		TestEqual(TEXT("The compile fails"), Result.Status, ENiagaraEditApiCompileStatus::Failed);
		const FNiagaraEditApiDiagnostic* Error = Result.Diagnostics.FindByPredicate([](const FNiagaraEditApiDiagnostic& Diagnostic) { return Diagnostic.Severity == ENiagaraCompileEventSeverity::Error && Diagnostic.Kind == ENiagaraEditApiDiagnosticKind::Compile; });
		if (!TestNotNull(TEXT("A compile error is reported"), Error) || Error == nullptr)
		{
			return;
		}
		const FString Where = FString::Printf(TEXT("line %d, usage %d, emitter '%s', module '%s'"), Error->HlslLine, static_cast<int32>(Error->Location.ScriptUsage), *Error->Location.EmitterHandle.GetName().ToString(), *Error->Location.ModuleName);
		TestFalse(TEXT("The error carries its message"), Error->Message.IsEmpty());
		TestEqual(FString::Printf(TEXT("The error names the emitter (%s)"), *Where), Error->Location.EmitterHandle.GetId(), HandleId);
		TestEqual(FString::Printf(TEXT("The error names the module (%s)"), *Where), Error->Location.ModuleName, FString(TEXT("SpawnRate")));
		TestEqual(FString::Printf(TEXT("The error names the input holding the expression (%s)"), *Where), Error->Location.InputName, FName(TEXT("SpawnRate")));
		const FNiagaraEditApiScriptCompileState* FailedScript = Result.Scripts.FindByPredicate([Error](const FNiagaraEditApiScriptCompileState& Script) { return Script.Status == ENiagaraEditApiCompileStatus::Failed && Script.Usage == Error->Location.ScriptUsage; });
		if (TestTrue(FString::Printf(TEXT("The error gives its generated HLSL line (%d)"), Error->HlslLine), Error->HlslLine > 0) && TestNotNull(TEXT("The script holding the error failed"), FailedScript) && FailedScript != nullptr)
		{
			FString Hlsl;
			const FString HlslError = CaptureScriptErrors([this, FailedScript, &Hlsl]() { Hlsl = Api()->GetGeneratedHlsl(System.Get(), FailedScript->EmitterHandle, FailedScript->Usage, FailedScript->UsageId); });
			TestTrue(FString::Printf(TEXT("The failed script keeps its HLSL (%d chars): %s"), Hlsl.Len(), *HlslError), HlslError.IsEmpty());
			TArray<FString> Lines;
			Hlsl.ParseIntoArrayLines(Lines, false);
			const FString ErrorLine = Lines.IsValidIndex(Error->HlslLine - 1) ? Lines[Error->HlslLine - 1] : FString();
			TestTrue(FString::Printf(TEXT("That line of the failed script's HLSL holds the expression: '%s'"), *ErrorLine), ErrorLine.Contains(TEXT("this_is_not_hlsl")));
		}

		const FNiagaraEditApiValidationReport Report = Api()->Validate(System.Get());
		TestFalse(TEXT("Validate is not ok"), Report.bOk);
		TestEqual(TEXT("Validate reports the failed compile"), Report.CompileStatus, ENiagaraEditApiCompileStatus::Failed);
		TestTrue(TEXT("Nothing is simulated"), Report.Emitters.IsEmpty());
		TestTrue(FString::Printf(TEXT("The summary leads with the compile: %s"), *JoinSummary(Report)), !Report.Summary.IsEmpty() && Report.Summary[0].Contains(TEXT("Failed")));
		TestTrue(TEXT("Simulate refuses the failed system"), CaptureScriptErrors([this]() { Api()->Simulate(System.Get()); }).Contains(TEXT("Failed")));
	});

	It("Save writes the package of a system that compiles, and saves nothing while it fails", [this]()
	{
		if (!CreateFountain())
		{
			return;
		}
		// Edits record into a buffer of the test's own, not the editor's undo history.
		FNiagaraEditorTestUtilities::FScopedTestTransactionBuffer Transactions;
		// Open for editing, as in the system editor, which compiles for edit.
		FNiagaraSystemViewModelOptions Options;
		Options.bCanAutoCompile = false;
		Options.bCanSimulate = false;
		Options.bCompileForEdit = true;
		Model = MakeShared<FNiagaraSystemViewModel>();
		Model->Initialize(*System, Options);
		// An asset under /Temp, which is the project's Saved folder, so its file is outside source control. A new name each run, as an earlier
		// run's package may not be collected yet.
		const FString AssetName = FString::Printf(TEXT("NS_SaveTest_%s"), *FGuid::NewGuid().ToString(EGuidFormats::Digits));
		UPackage* Package = CreatePackage(*(TEXT("/Temp/NiagaraEditApiCompilationTests/") + AssetName));
		System->Rename(*AssetName, Package, REN_DontCreateRedirectors | REN_NonTransactional);
		// The fixture is built transient, which is never saved.
		System->ClearFlags(RF_Transient);
		ForEachObjectWithOuter(System.Get(), [](UObject* Inner) { Inner->ClearFlags(RF_Transient); }, EGetObjectsFlags::IncludeNestedObjects);
		System->SetFlags(RF_Public | RF_Standalone);
		FAssetRegistryModule::AssetCreated(System.Get());
		const FString Filename = FPackageName::LongPackageNameToFilename(Package->GetName(), FPackageName::GetAssetPackageExtension());
		ON_SCOPE_EXIT
		{
			FAssetRegistryModule::AssetDeleted(System.Get());
			System->ClearFlags(RF_Public | RF_Standalone);
			System->SetFlags(RF_Transient);
			IFileManager::Get().Delete(*Filename, false, true, true);
			IAssetRegistry::GetChecked().RemoveEmptyPackage(Package->GetFName());
		};

		TOptional<bool> bCompileForEditWhenSaved;
		const FDelegateHandle PreSaveHandle = FCoreUObjectDelegates::OnObjectPreSave.AddLambda([this, &bCompileForEditWhenSaved](UObject* Object, FObjectPreSaveContext)
		{
			if (Object == System.Get())
			{
				bCompileForEditWhenSaved = System->GetCompileForEdit();
			}
		});
		const FNiagaraEditApiCompileState Saved = Api()->Save(System.Get(), CompileTimeoutSeconds);
		FCoreUObjectDelegates::OnObjectPreSave.Remove(PreSaveHandle);
		TestEqual(TEXT("It compiles"), Saved.Status, ENiagaraEditApiCompileStatus::UpToDate);
		TestTrue(TEXT("Its file is written"), IFileManager::Get().FileExists(*Filename));
		TestFalse(TEXT("Its package is no longer dirty"), Package->IsDirty());
		TestTrue(TEXT("It is saved without compile-for-edit"), bCompileForEditWhenSaved.IsSet() && !bCompileForEditWhenSaved.GetValue());
		TestTrue(TEXT("Compile-for-edit is back on after"), System->GetCompileForEdit());

		UNiagaraStackFunctionInput* SpawnRateInput = FindStackInput(FName(TEXT("SpawnRate")), FName(TEXT("SpawnRate")));
		if (!TestNotNull(TEXT("The stack shows the SpawnRate module's rate"), SpawnRateInput) || SpawnRateInput == nullptr)
		{
			return;
		}
		SpawnRateInput->SetCustomExpression(TEXT("this_is_not_hlsl ++ ;"));
		TestTrue(TEXT("The edit dirties the package"), Package->IsDirty());
		FLogCategoryBase* NiagaraLog = NiagaraLogCategory();
		if (!TestNotNull(TEXT("LogNiagara is registered"), NiagaraLog))
		{
			return;
		}
		// The compiler's error log is expected here.
		LOG_SCOPE_VERBOSITY_OVERRIDE(LogNiagaraCompiler, ELogVerbosity::Fatal);
		FLogScopedVerbosityOverride QuietNiagaraLog(NiagaraLog, ELogVerbosity::Error);
		const FNiagaraEditApiCompileState Failed = Api()->Save(System.Get(), CompileTimeoutSeconds);
		TestEqual(TEXT("The broken system fails to compile"), Failed.Status, ENiagaraEditApiCompileStatus::Failed);
		TestTrue(TEXT("Nothing is saved, so the package stays dirty"), Package->IsDirty());
		TestTrue(TEXT("Compile-for-edit is back on after a failed compile"), System->GetCompileForEdit());
		// The compile for edit that follows fails as well, so it finishes while its errors are expected.
		System->WaitForCompilationComplete();
	});

	It("A system with no enabled emitters is reported at once rather than waiting for a first frame", [this]()
	{
		if (!CanSimulate() || !CreateFountain())
		{
			return;
		}
		System->GetEmitterHandles()[0].SetIsEnabled(false, *System, false);
		if (!CompileSucceeds(TEXT("The system with its emitter disabled")))
		{
			return;
		}
		const double Start = FPlatformTime::Seconds();
		const FNiagaraEditApiValidationReport Report = Api()->Validate(System.Get());
		// Validate still compiles and reads diagnostics first, so this only checks it does not wait out the 30 s start deadline.
		TestTrue(TEXT("Validate returns well before the start deadline"), FPlatformTime::Seconds() - Start < 20.0);
		TestFalse(TEXT("It is not ok"), Report.bOk);
		TestTrue(FString::Printf(TEXT("The summary leads with it: %s"), *JoinSummary(Report)), !Report.Summary.IsEmpty() && Report.Summary[0].Contains(TEXT("no enabled emitters")));
		const FString Refusal = CaptureScriptErrors([this]() { Api()->Simulate(System.Get()); });
		TestTrue(FString::Printf(TEXT("Simulate refuses it the same way: %s"), *Refusal), Refusal.Contains(TEXT("no enabled emitters")));
	});

	It("Without rendering, Simulate says so rather than reporting no particles", [this]()
	{
		if (FApp::CanEverRender())
		{
			AddInfo(TEXT("Skipped: this editor renders."));
			return;
		}
		if (!CreateFountain() || !CompileSucceeds(TEXT("A new system")))
		{
			return;
		}
		const FString Refusal = CaptureScriptErrors([this]() { Api()->Simulate(System.Get()); });
		TestTrue(FString::Printf(TEXT("The refusal names -nullrhi: %s"), *Refusal), Refusal.Contains(TEXT("-nullrhi")));
	});

	It("Simulate refuses a stale system and samples every frame of a compiled one", [this]()
	{
		if (!CanSimulate() || !CreateFountain() || !CompileSucceeds(TEXT("A new system")))
		{
			return;
		}
		if (!EditEmitterGraph())
		{
			return;
		}
		const FString Refusal = CaptureScriptErrors([this]() { Api()->Simulate(System.Get()); });
		TestTrue(FString::Printf(TEXT("A stale system is refused: %s"), *Refusal), Refusal.Contains(TEXT("call compile first")));

		if (!CompileSucceeds(TEXT("The edited system")))
		{
			return;
		}
		const FNiagaraEditApiSimulationSample Sample = Api()->Simulate(System.Get(), 1.0f, 30.0f);
		if (!TestEqual(TEXT("The one emitter is sampled"), Sample.Emitters.Num(), 1))
		{
			return;
		}
		const FNiagaraEditApiEmitterSample& Emitter = Sample.Emitters[0];
		if (!TestEqual(TEXT("Every frame is sampled"), Emitter.ParticleCounts.Num(), 30))
		{
			return;
		}
		TestTrue(FString::Printf(TEXT("The fountain spawns (peak %d)"), Emitter.PeakCount), Emitter.PeakCount > 0);
		TestEqual(TEXT("The final count is the last frame's"), Emitter.FinalCount, Emitter.ParticleCounts.Last());
		TestEqual(TEXT("It is a standard emitter"), Emitter.EmitterHandle.GetEmitterMode(), ENiagaraEmitterMode::Standard);
		TestEqual(TEXT("It runs on the CPU"), Emitter.SimTarget, ENiagaraSimTarget::CPUSim);
		TestTrue(TEXT("Its sprites read a size it writes"), Emitter.bWritesSize);
		TestTrue(FString::Printf(TEXT("Its sprites have a size (%f)"), Emitter.MaxDrawnSize), Emitter.MaxDrawnSize > 0.0f);
		TestFalse(TEXT("Its values are finite"), Emitter.bHasNonFiniteValues);
	});

	It("Validate passes a system that compiles, spawns and draws", [this]()
	{
		if (!CanSimulate() || !CreateFountain())
		{
			return;
		}
		const FNiagaraEditApiValidationReport Report = Api()->Validate(System.Get());
		TestTrue(FString::Printf(TEXT("The fountain is ok: %s"), *JoinSummary(Report)), Report.bOk);
		TestEqual(TEXT("Validate compiled it"), Report.CompileStatus, ENiagaraEditApiCompileStatus::UpToDate);
		TestTrue(TEXT("It spawns"), Report.bSpawnsParticles);
		if (const FNiagaraEditApiEmitterSample* Emitter = OnlyEmitter(Report))
		{
			TestFalse(FString::Printf(TEXT("The emitter has no problems: %s"), *JoinSummary(Report)), HasProblem(Report, *Emitter, TEXT("")));
		}
	});

	It("Validate fails a system that spawns nothing", [this]()
	{
		if (!CanSimulate() || !CreateFountain())
		{
			return;
		}
		// The fountain's only spawn module, switched off as an agent might leave it.
		TArray<UNiagaraStackModuleItem*> Modules;
		EmitterStackRoot().GetUnfilteredChildrenOfType(Modules, true);
		UNiagaraStackModuleItem* const* SpawnRateModule = Modules.FindByPredicate([](const UNiagaraStackModuleItem* Module) { return Module->GetModuleNode().GetFunctionName() == TEXT("SpawnRate"); });
		if (!TestNotNull(TEXT("The stack shows the SpawnRate module"), SpawnRateModule) || SpawnRateModule == nullptr)
		{
			return;
		}
		(*SpawnRateModule)->SetEnabled(false);
		// Transient fixture systems share paths across runs, and derived change ids can then reuse another run's cached compile.
		if (!TestEqual(TEXT("A forced compile succeeds"), Api()->Compile(System.Get(), true, CompileTimeoutSeconds).Status, ENiagaraEditApiCompileStatus::UpToDate))
		{
			return;
		}
		const FNiagaraEditApiValidationReport Report = Api()->Validate(System.Get());
		TestFalse(TEXT("It is not ok"), Report.bOk);
		TestFalse(FString::Printf(TEXT("It spawns nothing (peak %d)"), Report.Emitters.IsEmpty() ? -1 : Report.Emitters[0].PeakCount), Report.bSpawnsParticles);
		TestTrue(FString::Printf(TEXT("The summary leads with it: %s"), *JoinSummary(Report)), !Report.Summary.IsEmpty() && Report.Summary[0].Contains(TEXT("No emitter spawned")));
		if (const FNiagaraEditApiEmitterSample* Emitter = OnlyEmitter(Report))
		{
			TestTrue(TEXT("The emitter says it spawned nothing"), HasProblem(Report, *Emitter, TEXT("spawned no particles")));
		}
	});

	It("A compiled edit is what the simulation runs", [this]()
	{
		if (!CanSimulate() || !CreateFountain() || !CompileSucceeds(TEXT("A new system")))
		{
			return;
		}
		UNiagaraStackFunctionInput* SpawnRateInput = FindStackInput(FName(TEXT("SpawnRate")), FName(TEXT("SpawnRate")));
		if (!TestNotNull(TEXT("The stack shows the SpawnRate module's rate"), SpawnRateInput) || SpawnRateInput == nullptr)
		{
			return;
		}
		SpawnRateInput->SetCustomExpression(TEXT("0.0"));
		// Forced for the same reason as above: a cached compile from another run could otherwise stand in.
		if (!TestEqual(TEXT("A forced compile of the edit succeeds"), Api()->Compile(System.Get(), true, CompileTimeoutSeconds).Status, ENiagaraEditApiCompileStatus::UpToDate))
		{
			return;
		}
		FString Hlsl;
		const FString HlslError = CaptureScriptErrors([this, &Hlsl]() { Hlsl = Api()->GetGeneratedHlsl(System.Get(), FNiagaraEmitterHandle(), ENiagaraEditApiScriptUsage::SystemUpdate, FGuid()); });
		TestTrue(FString::Printf(TEXT("The compiled system update script holds the zero rate: %s"), *HlslError), HlslError.IsEmpty() && Hlsl.Contains(TEXT("(float)(0.0)")));
		const FNiagaraEditApiSimulationSample Sample = Api()->Simulate(System.Get(), 1.0f, 30.0f);
		TestTrue(FString::Printf(TEXT("A zero spawn rate spawns nothing (peak %d)"), Sample.Emitters.IsEmpty() ? -1 : Sample.Emitters[0].PeakCount), Sample.Emitters.Num() == 1 && Sample.Emitters[0].PeakCount == 0);
	});

	It("Validate fails particles that spawn at zero size", [this]()
	{
		if (!CanSimulate() || !CreateFountain())
		{
			return;
		}
		const int32 NumZeroed = NiagaraEditApiCompilationTestsPrivate::ZeroSpriteSizeInputs(*EmitterData()->SpawnScriptProps.Script);
		if (!TestTrue(FString::Printf(TEXT("The fountain sets a sprite size at spawn (%d inputs)"), NumZeroed), NumZeroed > 0))
		{
			return;
		}
		const FNiagaraEditApiValidationReport Report = Api()->Validate(System.Get());
		TestFalse(TEXT("It is not ok"), Report.bOk);
		TestTrue(TEXT("It still spawns"), Report.bSpawnsParticles);
		if (const FNiagaraEditApiEmitterSample* Emitter = OnlyEmitter(Report))
		{
			TestTrue(FString::Printf(TEXT("The emitter says its particles are zero-sized: %s"), *JoinSummary(Report)), HasProblem(Report, *Emitter, TEXT("zero-sized")));
		}
	});

	It("Validate fails renderers that draw nothing or the default material", [this]()
	{
		if (!CanSimulate() || !CreateFountain())
		{
			return;
		}
		UNiagaraSpriteRendererProperties* SpriteRenderer = Cast<UNiagaraSpriteRendererProperties>(EmitterData()->GetRenderers()[0]);
		if (!TestNotNull(TEXT("The fountain draws sprites"), SpriteRenderer) || SpriteRenderer == nullptr)
		{
			return;
		}
		SpriteRenderer->Material = nullptr;
		UNiagaraRendererProperties* MeshRenderer = UE::Niagara::AssetOperations::AddRenderer(System->GetEmitterHandles()[0], UNiagaraMeshRendererProperties::StaticClass(), INDEX_NONE, false);
		if (!TestNotNull(TEXT("A mesh renderer is added"), MeshRenderer) || MeshRenderer == nullptr)
		{
			return;
		}
		CastChecked<UNiagaraMeshRendererProperties>(MeshRenderer)->Meshes.Empty();

		const FNiagaraEditApiValidationReport Report = Api()->Validate(System.Get());
		TestFalse(TEXT("It is not ok"), Report.bOk);
		if (const FNiagaraEditApiEmitterSample* Emitter = OnlyEmitter(Report))
		{
			TestTrue(FString::Printf(TEXT("The sprite renderer has no material: %s"), *JoinSummary(Report)), HasProblem(Report, *Emitter, TEXT("Renderer 0 (")) && HasProblem(Report, *Emitter, TEXT("no material")));
			TestTrue(TEXT("The mesh renderer has no mesh"), HasProblem(Report, *Emitter, TEXT("no mesh")));
		}
	});

	It("Validate reads a material bound to a user parameter from that parameter", [this]()
	{
		if (!CanSimulate() || !CreateFountain())
		{
			return;
		}
		UNiagaraSpriteRendererProperties* SpriteRenderer = Cast<UNiagaraSpriteRendererProperties>(EmitterData()->GetRenderers()[0]);
		if (!TestNotNull(TEXT("The fountain draws sprites"), SpriteRenderer) || SpriteRenderer == nullptr)
		{
			return;
		}
		const FNiagaraVariable MaterialParameter(FNiagaraTypeDefinition(UMaterialInterface::StaticClass()), FName(TEXT("User.SpriteMaterial")));
		System->GetExposedParameters().AddParameter(MaterialParameter, true, true);
		SpriteRenderer->Material = nullptr;
		SpriteRenderer->MaterialUserParamBinding.Parameter = MaterialParameter;

		FNiagaraEditApiValidationReport Report = Api()->Validate(System.Get());
		if (const FNiagaraEditApiEmitterSample* Emitter = OnlyEmitter(Report))
		{
			TestTrue(FString::Printf(TEXT("An empty parameter leaves the default material: %s"), *JoinSummary(Report)), HasProblem(Report, *Emitter, TEXT("no material")));
		}
		System->GetExposedParameters().SetUObject(UMaterial::GetDefaultMaterial(MD_Surface), MaterialParameter);
		Report = Api()->Validate(System.Get());
		if (const FNiagaraEditApiEmitterSample* Emitter = OnlyEmitter(Report))
		{
			TestFalse(FString::Printf(TEXT("A parameter holding a material supplies it: %s"), *JoinSummary(Report)), HasProblem(Report, *Emitter, TEXT("no material")));
		}
	});

	It("Validate counts a lightweight emitter's particles", [this]()
	{
		if (!CanSimulate())
		{
			return;
		}
		System.Reset(FNiagaraEditorTestUtilities::CreateTestSystemForEmitter(FNiagaraEditorTestUtilities::CreateEmptyTestEmitter()));
		UE::Niagara::AssetOperations::DeleteEmitter(*System, System->GetEmitterHandles()[0], false);
		HandleId = UE::Niagara::AssetOperations::AddStatelessEmitter(*System, FName(TEXT("Lightweight")), false);
		if (!TestTrue(TEXT("A lightweight emitter is added"), HandleId.IsValid()))
		{
			return;
		}
		const FNiagaraEditApiValidationReport Report = Api()->Validate(System.Get());
		TestTrue(FString::Printf(TEXT("It spawns: %s"), *JoinSummary(Report)), Report.bSpawnsParticles);
		if (const FNiagaraEditApiEmitterSample* Emitter = OnlyEmitter(Report))
		{
			TestEqual(TEXT("It is sampled as lightweight"), Emitter->EmitterHandle.GetEmitterMode(), ENiagaraEmitterMode::Stateless);
			TestTrue(FString::Printf(TEXT("It has particles (peak %d)"), Emitter->PeakCount), Emitter->PeakCount > 0);
		}
	});

	It("Calls refuse a missing system and nonsense arguments", [this]()
	{
		TestTrue(TEXT("get_compile_state"), CaptureScriptErrors([]() { Api()->GetCompileState(nullptr); }).Contains(TEXT("System is null")));
		TestTrue(TEXT("compile"), CaptureScriptErrors([]() { Api()->Compile(nullptr); }).Contains(TEXT("System is null")));
		TestTrue(TEXT("validate"), CaptureScriptErrors([]() { Api()->Validate(nullptr); }).Contains(TEXT("System is null")));
		TestTrue(TEXT("save"), CaptureScriptErrors([]() { Api()->Save(nullptr); }).Contains(TEXT("System is null")));
		if (!CreateFountain())
		{
			return;
		}
		TestTrue(TEXT("A negative timeout"), CaptureScriptErrors([this]() { Api()->Compile(System.Get(), false, -1.0f); }).Contains(TEXT("TimeoutSeconds")));
		TestTrue(TEXT("A negative timeout to save"), CaptureScriptErrors([this]() { Api()->Save(System.Get(), -1.0f); }).Contains(TEXT("TimeoutSeconds")));
		AddExpectedError(TEXT("SaveLoadedAsset failed"), EAutomationExpectedErrorFlags::Contains, 1);
		TestTrue(TEXT("Saving a system that is not an asset"), CaptureScriptErrors([this]() { Api()->Save(System.Get(), CompileTimeoutSeconds); }).Contains(TEXT("could not be saved")));
		TestTrue(TEXT("A zero frame rate"), CaptureScriptErrors([this]() { Api()->Simulate(System.Get(), 1.0f, 0.0f); }).Contains(TEXT("FramesPerSecond")));
		TestTrue(TEXT("Too many frames to simulate"), CaptureScriptErrors([this]() { Api()->Simulate(System.Get(), 200.0f, 30.0f); }).Contains(TEXT("at most 3600 frames")));
		TestTrue(TEXT("Too long to validate"), CaptureScriptErrors([this]() { Api()->Validate(System.Get(), 200.0f); }).Contains(TEXT("at most 120")));
		TestTrue(TEXT("A script the system doesn't compile"), CaptureScriptErrors([this]() { Api()->GetGeneratedHlsl(System.Get(), System->GetEmitterHandles()[0], ENiagaraEditApiScriptUsage::ParticleEvent, FGuid::NewGuid()); }).Contains(TEXT("get_compile_state")));
	});

	It("Generated HLSL is returned for a compiled script and refused for a stale one", [this]()
	{
		if (!CreateFountain())
		{
			return;
		}
		// A result restored from the cache carries no translation; forcing translates again.
		if (!TestEqual(TEXT("A forced compile succeeds"), Api()->Compile(System.Get(), true, CompileTimeoutSeconds).Status, ENiagaraEditApiCompileStatus::UpToDate))
		{
			return;
		}
		const FString Hlsl = Api()->GetGeneratedHlsl(System.Get(), FNiagaraEmitterHandle(), ENiagaraEditApiScriptUsage::SystemUpdate, FGuid());
		TestTrue(FString::Printf(TEXT("The system update script has HLSL holding the emitter's modules (%d chars)"), Hlsl.Len()), Hlsl.Contains(TEXT("SpawnRate")));
		if (!EditEmitterGraph())
		{
			return;
		}
		TestTrue(TEXT("A stale script is refused"), CaptureScriptErrors([this]() { Api()->GetGeneratedHlsl(System.Get(), FNiagaraEmitterHandle(), ENiagaraEditApiScriptUsage::SystemUpdate, FGuid()); }).Contains(TEXT("stale")));
	});

	It("On-demand rendering bring-up failures and re-entrancy raise errors", [this]()
	{
		// In a cold Fuel boot this probe would start rendering bring-up; skip when a host callback is already bound.
		if (FCoreRenderDelegates::TryEnsureRendering() != FCoreRenderDelegates::ERenderingBringUpResult::NotSupported)
		{
			return;
		}
		ON_SCOPE_EXIT
		{
			FCoreRenderDelegates::SetRequestRenderingBringUp(FCoreRenderDelegates::FRequestRenderingBringUp());
		};
		TGuardValue<bool> ForceBringUp(UE::Niagara::EditApi::Private::GForceRenderingBringUpForTest, true);

		if (!CreateFountain())
		{
			return;
		}
		const FString AssetName = FString::Printf(TEXT("NS_BringUpTest_%s"), *FGuid::NewGuid().ToString(EGuidFormats::Digits));
		UPackage* Package = CreatePackage(*(TEXT("/Temp/NiagaraEditApiCompilationTests/") + AssetName));
		System->Rename(*AssetName, Package, REN_DontCreateRedirectors | REN_NonTransactional);
		System->ClearFlags(RF_Transient);
		ForEachObjectWithOuter(System.Get(), [](UObject* Inner) { Inner->ClearFlags(RF_Transient); }, EGetObjectsFlags::IncludeNestedObjects);
		System->SetFlags(RF_Public | RF_Standalone);
		FAssetRegistryModule::AssetCreated(System.Get());
		Package->MarkPackageDirty();
		const FString Filename = FPackageName::LongPackageNameToFilename(Package->GetName(), FPackageName::GetAssetPackageExtension());
		ON_SCOPE_EXIT
		{
			FAssetRegistryModule::AssetDeleted(System.Get());
			System->ClearFlags(RF_Public | RF_Standalone);
			System->SetFlags(RF_Transient);
			IFileManager::Get().Delete(*Filename, false, true, true);
			IAssetRegistry::GetChecked().RemoveEmptyPackage(Package->GetFName());
		};

		int32 BringUpCalls = 0;
		FCoreRenderDelegates::SetRequestRenderingBringUp(
			FCoreRenderDelegates::FRequestRenderingBringUp::CreateLambda([&BringUpCalls](FString* OutError) -> bool
			{
				++BringUpCalls;
				if (OutError != nullptr)
				{
					*OutError = TEXT("test host failure");
				}
				return false;
			}));

		TestTrue(TEXT("Compile raises bring-up failure"), CaptureScriptErrors([this]() { Api()->Compile(System.Get()); }).Contains(TEXT("test host failure")));
		if (AllowShaderCompiling())
		{
			TestTrue(TEXT("Save raises bring-up failure"), CaptureScriptErrors([this]() { Api()->Save(System.Get(), CompileTimeoutSeconds); }).Contains(TEXT("test host failure")));
			TestFalse(TEXT("Save does not write the file on bring-up failure"), IFileManager::Get().FileExists(*Filename));
			TestTrue(TEXT("Package remains dirty on bring-up failure"), Package->IsDirty());
		}

		const int32 CallsBeforeValidate = BringUpCalls;
		FNiagaraEditApiValidationReport ValidateReport;
		const FString ValidateError = CaptureScriptErrors([this, &ValidateReport]() { ValidateReport = Api()->Validate(System.Get()); });
		TestTrue(TEXT("Validate raises bring-up failure"), ValidateError.Contains(TEXT("test host failure")));
		TestEqual(TEXT("Validate stops on its own bring-up guard without calling Compile"), BringUpCalls - CallsBeforeValidate, 1);
		TestTrue(TEXT("Validate returns an empty summary on bring-up failure"), ValidateReport.Summary.IsEmpty());
		TestTrue(TEXT("Validate returns no diagnostics on bring-up failure"), ValidateReport.Diagnostics.IsEmpty());
		TestTrue(TEXT("Validate returns no simulated emitters on bring-up failure"), ValidateReport.Emitters.IsEmpty());

		FString NestedError;
		FCoreRenderDelegates::SetRequestRenderingBringUp(
			FCoreRenderDelegates::FRequestRenderingBringUp::CreateLambda([this, &NestedError](FString* OutError) -> bool
			{
				NestedError = CaptureScriptErrors([this]() { Api()->Compile(System.Get()); });
				if (OutError != nullptr)
				{
					*OutError = TEXT("outer bring-up aborted");
				}
				return false;
			}));

		CaptureScriptErrors([this]() { Api()->Compile(System.Get()); });
		TestTrue(TEXT("Re-entrant Compile reports bring-up still in progress"), NestedError.Contains(TEXT("still in progress")));
	});
}

#endif // WITH_DEV_AUTOMATION_TESTS
