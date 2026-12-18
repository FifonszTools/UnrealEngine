// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "EditApi/NiagaraEditApiCompilation.h"

#include "Algo/AnyOf.h"
#include "AssetCompilingManager.h"
#include "EditApi/NiagaraEditApiUtilities.h"
#include "Editor.h"
#include "Engine/World.h"
#include "HAL/PlatformProcess.h"
#include "HAL/PlatformTime.h"
#include "Misc/App.h"
#include "Misc/ScopeExit.h"
#include "NiagaraCompileReadiness.h"
#include "NiagaraComponent.h"
#include "NiagaraEmitter.h"
#include "NiagaraEmitterHandle.h"
#include "NiagaraExternalSystemEditorUtilities.h"
#include "NiagaraGraph.h"
#include "NiagaraMeshRendererProperties.h"
#include "NiagaraNodeEmitter.h"
#include "NiagaraNodeFunctionCall.h"
#include "NiagaraNodeParameterMapSet.h"
#include "NiagaraRibbonRendererProperties.h"
#include "NiagaraScript.h"
#include "NiagaraScriptSource.h"
#include "NiagaraShared.h"
#include "NiagaraSimCache.h"
#include "NiagaraSpriteRendererProperties.h"
#include "NiagaraSystem.h"
#include "PreviewScene.h"
#include "RenderingThread.h"
#include "Shader.h"
#include "ShaderCompilerCore.h"
#include "Subsystems/EditorAssetSubsystem.h"
#include "UObject/Package.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(NiagaraEditApiCompilation)

ENiagaraEditApiScriptUsage UE::Niagara::EditApi::ToApiUsage(ENiagaraScriptUsage Usage)
{
	switch (Usage)
	{
	case ENiagaraScriptUsage::SystemSpawnScript:				return ENiagaraEditApiScriptUsage::SystemSpawn;
	case ENiagaraScriptUsage::SystemUpdateScript:				return ENiagaraEditApiScriptUsage::SystemUpdate;
	case ENiagaraScriptUsage::EmitterSpawnScript:				return ENiagaraEditApiScriptUsage::EmitterSpawn;
	case ENiagaraScriptUsage::EmitterUpdateScript:				return ENiagaraEditApiScriptUsage::EmitterUpdate;
	case ENiagaraScriptUsage::ParticleSpawnScript:				return ENiagaraEditApiScriptUsage::ParticleSpawn;
	case ENiagaraScriptUsage::ParticleSpawnScriptInterpolated:	return ENiagaraEditApiScriptUsage::ParticleSpawn;
	case ENiagaraScriptUsage::ParticleUpdateScript:				return ENiagaraEditApiScriptUsage::ParticleUpdate;
	case ENiagaraScriptUsage::ParticleEventScript:				return ENiagaraEditApiScriptUsage::ParticleEvent;
	case ENiagaraScriptUsage::ParticleSimulationStageScript:	return ENiagaraEditApiScriptUsage::SimulationStage;
	case ENiagaraScriptUsage::ParticleGPUComputeScript:			return ENiagaraEditApiScriptUsage::GpuCompute;
	default:													return ENiagaraEditApiScriptUsage::None;
	}
}

bool UE::Niagara::EditApi::ToStackUsage(ENiagaraEditApiScriptUsage Usage, ENiagaraScriptUsage& OutUsage)
{
	switch (Usage)
	{
	case ENiagaraEditApiScriptUsage::SystemSpawn:		OutUsage = ENiagaraScriptUsage::SystemSpawnScript; return true;
	case ENiagaraEditApiScriptUsage::SystemUpdate:		OutUsage = ENiagaraScriptUsage::SystemUpdateScript; return true;
	case ENiagaraEditApiScriptUsage::EmitterSpawn:		OutUsage = ENiagaraScriptUsage::EmitterSpawnScript; return true;
	case ENiagaraEditApiScriptUsage::EmitterUpdate:		OutUsage = ENiagaraScriptUsage::EmitterUpdateScript; return true;
	case ENiagaraEditApiScriptUsage::ParticleSpawn:		OutUsage = ENiagaraScriptUsage::ParticleSpawnScript; return true;
	case ENiagaraEditApiScriptUsage::ParticleUpdate:	OutUsage = ENiagaraScriptUsage::ParticleUpdateScript; return true;
	case ENiagaraEditApiScriptUsage::ParticleEvent:		OutUsage = ENiagaraScriptUsage::ParticleEventScript; return true;
	case ENiagaraEditApiScriptUsage::SimulationStage:	OutUsage = ENiagaraScriptUsage::ParticleSimulationStageScript; return true;
	default:											return false;
	}
}

TArray<ENiagaraEditApiScriptUsage> UE::Niagara::EditApi::GetModuleUsages(int32 ModuleUsageBitmask)
{
	TArray<ENiagaraEditApiScriptUsage> Usages;
	for (int64 Value = 0; Value < StaticEnum<ENiagaraEditApiScriptUsage>()->GetMaxEnumValue(); ++Value)
	{
		ENiagaraScriptUsage StackUsage;
		const ENiagaraEditApiScriptUsage Usage = static_cast<ENiagaraEditApiScriptUsage>(Value);
		if (ToStackUsage(Usage, StackUsage) && UNiagaraScript::IsSupportedUsageContextForBitmask(ModuleUsageBitmask, StackUsage))
		{
			Usages.Add(Usage);
		}
	}
	return Usages;
}

#if WITH_DEV_AUTOMATION_TESTS
namespace UE::Niagara::EditApi::Private
{
	bool GForceRenderingBringUpForTest = false;
}
#endif

namespace NiagaraEditApiCompilationPrivate
{
	using UE::Niagara::CompileReadiness::EScriptState;
	using UE::Niagara::CompileReadiness::FCompiledScript;
	using UE::Niagara::EditApi::FormatId;
	using UE::Niagara::EditApi::RaiseError;
	using UE::Niagara::EditApi::ToApiUsage;

	/** A debug sim cache keeps every attribute of every frame, so long runs are refused rather than exhausting memory. */
	constexpr int32 MaxSimulatedFrames = 3600;
	constexpr float ValidateFramesPerSecond = 30.0f;

	ENiagaraEditApiCompileStatus ToApiStatus(EScriptState State)
	{
		switch (State)
		{
		case EScriptState::Stale:	return ENiagaraEditApiCompileStatus::Stale;
		case EScriptState::Failed:	return ENiagaraEditApiCompileStatus::Failed;
		default:					return ENiagaraEditApiCompileStatus::UpToDate;
		}
	}

	const FNiagaraEmitterHandle* FindHandleById(const UNiagaraSystem& System, const FGuid& EmitterHandleId)
	{
		return System.GetEmitterHandles().FindByPredicate([&EmitterHandleId](const FNiagaraEmitterHandle& Handle) { return Handle.GetId() == EmitterHandleId; });
	}

	const FNiagaraEmitterHandle* FindHandleByName(const UNiagaraSystem& System, FName EmitterName)
	{
		return System.GetEmitterHandles().FindByPredicate([EmitterName](const FNiagaraEmitterHandle& Handle) { return Handle.GetName() == EmitterName; });
	}

	/** The invalid handle for the system's own scripts. */
	FNiagaraEmitterHandle GetHandleById(const UNiagaraSystem& System, const FGuid& EmitterHandleId)
	{
		const FNiagaraEmitterHandle* Handle = EmitterHandleId.IsValid() ? FindHandleById(System, EmitterHandleId) : nullptr;
		return Handle ? *Handle : FNiagaraEmitterHandle::InvalidHandle;
	}

	ENiagaraEditApiCompileStatus GetSystemStatus(const UNiagaraSystem& System, const TArray<FCompiledScript>& CompiledScripts, TArray<FNiagaraEditApiScriptCompileState>* OutScripts)
	{
		bool bAnyStale = false;
		bool bAnyFailed = false;
		for (const FCompiledScript& CompiledScript : CompiledScripts)
		{
			const EScriptState State = UE::Niagara::CompileReadiness::GetScriptState(*CompiledScript.Script);
			bAnyStale |= State == EScriptState::Stale;
			bAnyFailed |= State == EScriptState::Failed;
			if (OutScripts)
			{
				FNiagaraEditApiScriptCompileState& ScriptState = OutScripts->AddDefaulted_GetRef();
				ScriptState.EmitterHandle = GetHandleById(System, CompiledScript.EmitterHandleId);
				ScriptState.Usage = ToApiUsage(CompiledScript.Script->GetUsage());
				ScriptState.UsageId = CompiledScript.Script->GetUsageId();
				ScriptState.Status = ToApiStatus(State);
			}
		}
		if (UE::Niagara::CompileReadiness::IsCompiling(System))
		{
			return ENiagaraEditApiCompileStatus::Compiling;
		}
		return bAnyStale ? ENiagaraEditApiCompileStatus::Stale : bAnyFailed ? ENiagaraEditApiCompileStatus::Failed : ENiagaraEditApiCompileStatus::UpToDate;
	}

	bool HasFailedScriptWithoutHlsl(const TArray<FCompiledScript>& CompiledScripts)
	{
		return CompiledScripts.ContainsByPredicate([](const FCompiledScript& CompiledScript)
		{
			const FNiagaraVMExecutableData& ExecutableData = CompiledScript.Script->GetVMExecutableData();
			return UE::Niagara::CompileReadiness::GetScriptState(*CompiledScript.Script) == EScriptState::Failed && ExecutableData.LastHlslTranslation.IsEmpty() && ExecutableData.LastHlslTranslationGPU.IsEmpty();
		});
	}

	UEdGraphNode* FindNode(const UNiagaraGraph& Graph, const FGuid& NodeGuid)
	{
		for (UEdGraphNode* Node : Graph.Nodes)
		{
			if (Node != nullptr && Node->NodeGuid == NodeGuid)
			{
				return Node;
			}
		}
		return nullptr;
	}

	bool IsModule(const UNiagaraNodeFunctionCall& FunctionCall)
	{
		return FunctionCall.FunctionScript != nullptr && FunctionCall.FunctionScript->GetUsage() == ENiagaraScriptUsage::Module;
	}

	/** A dynamic input's value flows through the module's override node into the module, so the first module downstream is the one it sets. */
	UNiagaraNodeFunctionCall* FindModuleFedBy(UNiagaraNodeFunctionCall& DynamicInput, FName& OutOverridePinName)
	{
		TArray<UEdGraphNode*> Pending;
		TSet<UEdGraphNode*> Visited;
		Pending.Add(&DynamicInput);
		while (!Pending.IsEmpty())
		{
			UEdGraphNode* Node = Pending.Pop();
			if (Visited.Contains(Node))
			{
				continue;
			}
			Visited.Add(Node);
			UNiagaraNodeFunctionCall* FunctionCall = Cast<UNiagaraNodeFunctionCall>(Node);
			if (FunctionCall != nullptr && FunctionCall != &DynamicInput && IsModule(*FunctionCall))
			{
				return FunctionCall;
			}
			for (UEdGraphPin* Pin : Node->Pins)
			{
				if (Pin == nullptr || Pin->Direction != EGPD_Output)
				{
					continue;
				}
				for (UEdGraphPin* LinkedPin : Pin->LinkedTo)
				{
					if (LinkedPin != nullptr && LinkedPin->GetOwningNode() != nullptr)
					{
						if (OutOverridePinName.IsNone() && LinkedPin->GetOwningNode()->IsA<UNiagaraNodeParameterMapSet>())
						{
							OutOverridePinName = LinkedPin->PinName;
						}
						Pending.Add(LinkedPin->GetOwningNode());
					}
				}
			}
		}
		return nullptr;
	}

	/** Walks the event's call stack, outermost first, from the compiled script's graph into emitter and function graphs. */
	void LocateCompileEvent(const UNiagaraSystem& System, const FCompiledScript& CompiledScript, const FNiagaraCompileEvent& Event, FNiagaraEditApiDiagnosticLocation& OutLocation)
	{
		OutLocation.EmitterHandle = GetHandleById(System, CompiledScript.EmitterHandleId);
		OutLocation.ScriptUsage = ToApiUsage(CompiledScript.Script->GetUsage());
		OutLocation.NodeGuid = Event.NodeGuid;

		TArray<FGuid> CallGuids = Event.StackGuids;
		if (Event.NodeGuid.IsValid() && (CallGuids.IsEmpty() || CallGuids.Last() != Event.NodeGuid))
		{
			CallGuids.Add(Event.NodeGuid);
		}

		const UNiagaraScriptSource* ScriptSource = Cast<UNiagaraScriptSource>(CompiledScript.Script->GetLatestSource());
		const UNiagaraGraph* Graph = ScriptSource ? ScriptSource->NodeGraph.Get() : nullptr;
		bool bFoundStackCall = false;
		for (const FGuid& CallGuid : CallGuids)
		{
			UEdGraphNode* Node = Graph ? FindNode(*Graph, CallGuid) : nullptr;
			if (UNiagaraNodeEmitter* EmitterNode = Cast<UNiagaraNodeEmitter>(Node))
			{
				OutLocation.EmitterHandle = GetHandleById(System, EmitterNode->GetEmitterHandleId());
				Graph = EmitterNode->GetCalledGraph();
			}
			else if (UNiagaraNodeFunctionCall* FunctionCall = Cast<UNiagaraNodeFunctionCall>(Node))
			{
				if (!bFoundStackCall)
				{
					bFoundStackCall = true;
					FName OverridePinName;
					UNiagaraNodeFunctionCall* Module = IsModule(*FunctionCall) ? FunctionCall : FindModuleFedBy(*FunctionCall, OverridePinName);
					if (Module != nullptr)
					{
						OutLocation.ModuleName = Module->GetFunctionName();
						OutLocation.ModuleScript = Module->FunctionScript;
						// Override pins are named <module>.<input>.
						const FString ModulePrefix = OutLocation.ModuleName + TEXT(".");
						const FString OverridePin = OverridePinName.ToString();
						if (OverridePin.StartsWith(ModulePrefix))
						{
							OutLocation.InputName = FName(*OverridePin.RightChop(ModulePrefix.Len()));
						}
					}
					if (Module != FunctionCall)
					{
						OutLocation.FunctionPath.Add(FunctionCall->NodeGuid);
					}
				}
				else
				{
					OutLocation.FunctionPath.Add(FunctionCall->NodeGuid);
				}
				const UNiagaraScriptSource* FunctionSource = FunctionCall->GetFunctionScriptSource();
				Graph = FunctionSource ? FunctionSource->NodeGraph.Get() : nullptr;
			}
			else
			{
				break;
			}
		}
	}

	/** The generated HLSL line the shader compiler reported, or INDEX_NONE; the translator's own events carry nodes instead. */
	int32 ParseHlslLine(const FString& Message)
	{
		static const FString GeneratedFile = TEXT("NiagaraEmitterInstance.ush(");
		const int32 FileIndex = Message.Find(GeneratedFile);
		if (FileIndex == INDEX_NONE)
		{
			return INDEX_NONE;
		}
		int32 Line = 0;
		for (int32 Index = FileIndex + GeneratedFile.Len(); Index < Message.Len() && FChar::IsDigit(Message[Index]); ++Index)
		{
			Line = Line * 10 + (Message[Index] - TEXT('0'));
		}
		return Line > 0 ? Line : INDEX_NONE;
	}

	/** The name of the generated function whose body holds LineIndex, with OutDefinitionIndex its signature line. */
	FString FindEnclosingHlslFunction(const TArray<FString>& Lines, int32 LineIndex, int32& OutDefinitionIndex)
	{
		for (int32 Index = FMath::Min(LineIndex, Lines.Num() - 1); Index >= 0; --Index)
		{
			const FString& Line = Lines[Index];
			const int32 OpenIndex = Line.Find(TEXT("("));
			if (Line.StartsWith(TEXT("void ")) && OpenIndex != INDEX_NONE && Line.Left(OpenIndex).EndsWith(TEXT("_Func")))
			{
				OutDefinitionIndex = Index;
				return Line.Mid(5, OpenIndex - 5).TrimStartAndEnd();
			}
		}
		OutDefinitionIndex = INDEX_NONE;
		return FString();
	}

	struct FHlslModule
	{
		FString ModuleName;
		UNiagaraScript* ModuleScript = nullptr;
		/** Null for the system's own modules. */
		const FNiagaraEmitterHandle* EmitterHandle = nullptr;
	};

	/** The translator names a module's function after the module, and inside system scripts after its emitter too. */
	void AddHlslModules(const UNiagaraGraph* Graph, const FNiagaraEmitterHandle* Handle, TMap<FString, FHlslModule>& OutModules)
	{
		if (Graph == nullptr)
		{
			return;
		}
		for (UEdGraphNode* Node : Graph->Nodes)
		{
			const UNiagaraNodeFunctionCall* FunctionCall = Cast<UNiagaraNodeFunctionCall>(Node);
			if (FunctionCall == nullptr || !IsModule(*FunctionCall))
			{
				continue;
			}
			const FHlslModule Module{ FunctionCall->GetFunctionName(), FunctionCall->FunctionScript, Handle };
			OutModules.Add(Module.ModuleName + TEXT("_Func"), Module);
			if (Handle != nullptr)
			{
				OutModules.Add(FString::Printf(TEXT("%s_%s_Func"), *Module.ModuleName, *Handle->GetUniqueInstanceName()), Module);
			}
		}
	}

	TMap<FString, FHlslModule> GatherHlslModules(const UNiagaraSystem& System)
	{
		TMap<FString, FHlslModule> Modules;
		const UNiagaraScriptSource* SystemSource = System.GetSystemSpawnScript() ? Cast<UNiagaraScriptSource>(System.GetSystemSpawnScript()->GetLatestSource()) : nullptr;
		AddHlslModules(SystemSource ? SystemSource->NodeGraph : nullptr, nullptr, Modules);
		for (const FNiagaraEmitterHandle& Handle : System.GetEmitterHandles())
		{
			const FVersionedNiagaraEmitterData* EmitterData = Handle.GetEmitterData();
			const UNiagaraScriptSource* EmitterSource = EmitterData && Handle.GetIsEnabled() ? Cast<UNiagaraScriptSource>(EmitterData->GraphSource) : nullptr;
			AddHlslModules(EmitterSource ? EmitterSource->NodeGraph : nullptr, &Handle, Modules);
		}
		return Modules;
	}

	bool IsHlslDeclaration(const FString& Line)
	{
		return Line.StartsWith(TEXT("void ")) && Line.TrimEnd().EndsWith(TEXT(";"));
	}

	/** The emitter whose generated function this is: the translator prefixes them with the emitter's unique name. */
	const FNiagaraEmitterHandle* FindHandleForHlslFunction(const UNiagaraSystem& System, const FString& FunctionName)
	{
		return System.GetEmitterHandles().FindByPredicate([&FunctionName](const FNiagaraEmitterHandle& Handle) { return FunctionName.StartsWith(Handle.GetUniqueInstanceName() + TEXT("_")); });
	}

	/** A dynamic input or expression is called where the module runs and its result written straight into the module input it sets. */
	bool LocateInputAssignment(const UNiagaraSystem& System, const TArray<FString>& Lines, int32 CallIndex, const FString& FunctionName, const TMap<FString, FHlslModule>& Modules, FNiagaraEditApiDiagnosticLocation& OutLocation)
	{
		int32 CallerDefinitionIndex = INDEX_NONE;
		const FString CallerName = FindEnclosingHlslFunction(Lines, CallIndex, CallerDefinitionIndex);
		const FNiagaraEmitterHandle* Handle = FindHandleForHlslFunction(System, CallerName);
		for (int32 Index = CallIndex; Index < FMath::Min(CallIndex + 8, Lines.Num()); ++Index)
		{
			const FString Line = Lines[Index].TrimStartAndEnd();
			FString Target;
			FString Value;
			if (!Line.StartsWith(TEXT("Context.Map")) || !Line.Split(TEXT(" = "), &Target, &Value) || !Value.Contains(FunctionName))
			{
				continue;
			}
			// Context.Map<Stage>.<Module>.<Input>
			TArray<FString> Parts;
			Target.ParseIntoArray(Parts, TEXT("."));
			if (Parts.Num() < 4)
			{
				return false;
			}
			const FString ModuleKey = Handle ? FString::Printf(TEXT("%s_%s_Func"), *Parts[2], *Handle->GetUniqueInstanceName()) : Parts[2] + TEXT("_Func");
			const FHlslModule* Module = Modules.Find(ModuleKey);
			if (Module == nullptr)
			{
				return false;
			}
			OutLocation.ModuleName = Module->ModuleName;
			OutLocation.ModuleScript = Module->ModuleScript;
			OutLocation.InputName = FName(*FString::Join(TArrayView<const FString>(Parts).RightChop(3), TEXT(".")));
			if (Module->EmitterHandle != nullptr)
			{
				OutLocation.EmitterHandle = *Module->EmitterHandle;
			}
			return true;
		}
		return false;
	}

	/** Follows callers up from the function holding the line to the stack module that runs it. */
	void LocateHlslLine(const UNiagaraSystem& System, const UNiagaraScript& Script, int32 HlslLine, FNiagaraEditApiDiagnosticLocation& OutLocation)
	{
		const FNiagaraVMExecutableData& ExecutableData = Script.GetVMExecutableData();
		const FString& Hlsl = Script.GetUsage() == ENiagaraScriptUsage::ParticleGPUComputeScript && !ExecutableData.LastHlslTranslationGPU.IsEmpty() ? ExecutableData.LastHlslTranslationGPU : ExecutableData.LastHlslTranslation;
		TArray<FString> Lines;
		Hlsl.ParseIntoArrayLines(Lines, false);
		if (HlslLine > Lines.Num())
		{
			return;
		}
		const TMap<FString, FHlslModule> Modules = GatherHlslModules(System);
		TSet<FString> Visited;
		int32 DefinitionIndex = INDEX_NONE;
		FString FunctionName = FindEnclosingHlslFunction(Lines, HlslLine - 1, DefinitionIndex);
		while (!FunctionName.IsEmpty() && !Visited.Contains(FunctionName))
		{
			if (const FHlslModule* Module = Modules.Find(FunctionName))
			{
				OutLocation.ModuleName = Module->ModuleName;
				OutLocation.ModuleScript = Module->ModuleScript;
				if (Module->EmitterHandle != nullptr)
				{
					OutLocation.EmitterHandle = *Module->EmitterHandle;
				}
				return;
			}
			Visited.Add(FunctionName);
			const FString Call = FunctionName + TEXT("(");
			int32 CallerIndex = INDEX_NONE;
			for (int32 Index = 0; Index < Lines.Num() && CallerIndex == INDEX_NONE; ++Index)
			{
				CallerIndex = Index != DefinitionIndex && !IsHlslDeclaration(Lines[Index]) && Lines[Index].Contains(Call) ? Index : INDEX_NONE;
			}
			if (CallerIndex != INDEX_NONE && LocateInputAssignment(System, Lines, CallerIndex, FunctionName, Modules, OutLocation))
			{
				return;
			}
			FunctionName = CallerIndex == INDEX_NONE ? FString() : FindEnclosingHlslFunction(Lines, CallerIndex, DefinitionIndex);
		}
	}

	ENiagaraCompileEventSeverity ToApiSeverity(ENiagaraExt_StackIssueSeverity Severity)
	{
		switch (Severity)
		{
		case ENiagaraExt_StackIssueSeverity::Error:		return ENiagaraCompileEventSeverity::Error;
		case ENiagaraExt_StackIssueSeverity::Warning:	return ENiagaraCompileEventSeverity::Warning;
		default:										return ENiagaraCompileEventSeverity::Display;
		}
	}

	/** System spawn and update both inline each emitter's scripts, so the same event can arrive twice. */
	bool IsDuplicate(const TArray<FNiagaraEditApiDiagnostic>& Diagnostics, const FNiagaraEditApiDiagnostic& Candidate)
	{
		return Diagnostics.ContainsByPredicate([&Candidate](const FNiagaraEditApiDiagnostic& Existing)
		{
			return Existing.Severity == Candidate.Severity && Existing.Message == Candidate.Message && Existing.Location.EmitterHandle.GetId() == Candidate.Location.EmitterHandle.GetId()
				&& Existing.Location.NodeGuid == Candidate.Location.NodeGuid && Existing.Location.ModuleName == Candidate.Location.ModuleName && Existing.Location.InputName == Candidate.Location.InputName
				&& Existing.Location.FunctionPath == Candidate.Location.FunctionPath && Existing.bFromDependency == Candidate.bFromDependency;
		});
	}

	void AddCompileDiagnostics(const UNiagaraSystem& System, const TArray<FCompiledScript>& CompiledScripts, TArray<FNiagaraEditApiDiagnostic>& OutDiagnostics)
	{
		for (const FCompiledScript& CompiledScript : CompiledScripts)
		{
			const FNiagaraVMExecutableData& ExecutableData = CompiledScript.Script->GetVMExecutableData();
			bool bHasErrorEvent = false;
			for (const FNiagaraCompileEvent& Event : ExecutableData.LastCompileEvents)
			{
				if (Event.Severity == ENiagaraCompileEventSeverity::Log)
				{
					continue;
				}
				FNiagaraEditApiDiagnostic Diagnostic;
				Diagnostic.Severity = Event.Severity;
				Diagnostic.Kind = ENiagaraEditApiDiagnosticKind::Compile;
				Diagnostic.Message = Event.Message;
				Diagnostic.ShortDescription = Event.ShortDescription;
				Diagnostic.bFromDependency = Event.Source == ENiagaraCompileEventSource::ScriptDependency;
				LocateCompileEvent(System, CompiledScript, Event, Diagnostic.Location);
				Diagnostic.HlslLine = ParseHlslLine(Event.Message);
				if (Diagnostic.HlslLine != INDEX_NONE && Diagnostic.Location.ModuleName.IsEmpty())
				{
					LocateHlslLine(System, *CompiledScript.Script, Diagnostic.HlslLine, Diagnostic.Location);
				}
				bHasErrorEvent |= Diagnostic.Severity == ENiagaraCompileEventSeverity::Error;
				if (!IsDuplicate(OutDiagnostics, Diagnostic))
				{
					OutDiagnostics.Add(MoveTemp(Diagnostic));
				}
			}

			// A compile that fails before translating has an error message but no events.
			if (!bHasErrorEvent && ExecutableData.LastCompileStatus == ENiagaraScriptCompileStatus::NCS_Error && !ExecutableData.ErrorMsg.IsEmpty())
			{
				FNiagaraEditApiDiagnostic Diagnostic;
				Diagnostic.Severity = ENiagaraCompileEventSeverity::Error;
				Diagnostic.Kind = ENiagaraEditApiDiagnosticKind::Compile;
				Diagnostic.Message = ExecutableData.ErrorMsg;
				Diagnostic.Location.EmitterHandle = GetHandleById(System, CompiledScript.EmitterHandleId);
				Diagnostic.Location.ScriptUsage = ToApiUsage(CompiledScript.Script->GetUsage());
				Diagnostic.HlslLine = ParseHlslLine(ExecutableData.ErrorMsg);
				if (Diagnostic.HlslLine != INDEX_NONE)
				{
					LocateHlslLine(System, *CompiledScript.Script, Diagnostic.HlslLine, Diagnostic.Location);
				}
				if (!IsDuplicate(OutDiagnostics, Diagnostic))
				{
					OutDiagnostics.Add(MoveTemp(Diagnostic));
				}
			}

			// GPU shader compiler messages stay on the shader script instead of becoming compile events; the engine marks errors "err0r".
			const FNiagaraShaderScript* ShaderScript = CompiledScript.Script->GetUsage() == ENiagaraScriptUsage::ParticleGPUComputeScript ? CompiledScript.Script->GetRenderThreadScript() : nullptr;
			if (ShaderScript != nullptr && ShaderScript->IsCompilationFinished())
			{
				for (const FString& ShaderMessage : ShaderScript->GetCompileErrors())
				{
					FNiagaraEditApiDiagnostic Diagnostic;
					Diagnostic.Severity = ShaderMessage.Contains(TEXT("err0r")) ? ENiagaraCompileEventSeverity::Error : ENiagaraCompileEventSeverity::Warning;
					Diagnostic.Kind = ENiagaraEditApiDiagnosticKind::Compile;
					Diagnostic.Message = ShaderMessage;
					Diagnostic.Location.EmitterHandle = GetHandleById(System, CompiledScript.EmitterHandleId);
					Diagnostic.Location.ScriptUsage = ENiagaraEditApiScriptUsage::GpuCompute;
					if (!IsDuplicate(OutDiagnostics, Diagnostic))
					{
						OutDiagnostics.Add(MoveTemp(Diagnostic));
					}
				}
			}
		}
	}

	void AddStackDiagnostics(UNiagaraSystem& System, TArray<FNiagaraEditApiDiagnostic>& OutDiagnostics)
	{
		FNiagaraExternalEditContext Context(&System);
		FNiagaraExt_StackIssues Issues;
		UNiagaraExternalEditUtilities::GetStackIssues(&System, Issues, Context);
		const int32 NumCompileDiagnostics = OutDiagnostics.Num();
		for (const FNiagaraExt_StackIssue& Issue : Issues.Issues)
		{
			if (Issue.bIsDismissed || Issue.Severity == ENiagaraExt_StackIssueSeverity::None)
			{
				continue;
			}
			const FString& Message = Issue.LongDescription.IsEmpty() ? Issue.ShortDescription : Issue.LongDescription;
			// The stack repeats compile errors on the entries that raised them.
			bool bRepeatsCompileDiagnostic = false;
			for (int32 Index = 0; Index < NumCompileDiagnostics && !bRepeatsCompileDiagnostic; ++Index)
			{
				bRepeatsCompileDiagnostic = !OutDiagnostics[Index].Message.IsEmpty() && Message.Contains(OutDiagnostics[Index].Message);
			}
			if (bRepeatsCompileDiagnostic)
			{
				continue;
			}

			FNiagaraEditApiDiagnostic& Diagnostic = OutDiagnostics.AddDefaulted_GetRef();
			Diagnostic.Severity = ToApiSeverity(Issue.Severity);
			Diagnostic.Kind = ENiagaraEditApiDiagnosticKind::Stack;
			Diagnostic.Message = Message;
			Diagnostic.ShortDescription = Issue.ShortDescription;
			const FNiagaraEmitterHandle* Handle = Issue.Location.EmitterName.IsNone() ? nullptr : FindHandleByName(System, Issue.Location.EmitterName);
			Diagnostic.Location.EmitterHandle = Handle ? *Handle : FNiagaraEmitterHandle::InvalidHandle;
			const int64 Usage = Issue.Location.ScriptName.IsNone() ? INDEX_NONE : StaticEnum<ENiagaraScriptUsage>()->GetValueByName(Issue.Location.ScriptName);
			Diagnostic.Location.ScriptUsage = Usage == INDEX_NONE ? ENiagaraEditApiScriptUsage::None : ToApiUsage(static_cast<ENiagaraScriptUsage>(Usage));
			Diagnostic.Location.ModuleName = Issue.Location.ModuleName.IsNone() ? FString() : Issue.Location.ModuleName.ToString();
			Diagnostic.Location.InputName = Issue.Location.InputNameStack.IsEmpty() ? NAME_None : Issue.Location.InputNameStack.Last();
			Diagnostic.Location.RendererIndex = Issue.Location.RendererIndex;
			for (const FNiagaraExt_StackIssueFix& Fix : Issue.Fixes)
			{
				Diagnostic.Fixes.Add(Fix.Description);
			}
		}
	}

	FString DescribeLocation(const FNiagaraEditApiDiagnosticLocation& Location)
	{
		TArray<FString> Parts;
		Parts.Add(Location.EmitterHandle.GetId().IsValid() ? Location.EmitterHandle.GetName().ToString() : FString(TEXT("System")));
		if (!Location.ModuleName.IsEmpty())
		{
			Parts.Add(Location.ModuleName);
		}
		if (!Location.InputName.IsNone())
		{
			Parts.Add(Location.InputName.ToString());
		}
		if (Location.RendererIndex != INDEX_NONE)
		{
			Parts.Add(FString::Printf(TEXT("renderer %d"), Location.RendererIndex));
		}
		return FString::Join(Parts, TEXT(" / "));
	}

	FName FindCacheAttribute(const TSet<FName>& CacheAttributes, FName AttributeName)
	{
		if (CacheAttributes.Contains(AttributeName))
		{
			return AttributeName;
		}
		FString Name = AttributeName.ToString();
		const FName Alternative = Name.RemoveFromStart(TEXT("Particles.")) ? FName(*Name) : FName(*(TEXT("Particles.") + Name));
		return CacheAttributes.Contains(Alternative) ? Alternative : NAME_None;
	}

	/** A binding property by name, for renderers outside this module that name their bindings as the core renderers do. */
	const FNiagaraVariableAttributeBinding* FindNamedBinding(const UNiagaraRendererProperties& Renderer, FName PropertyName)
	{
		const FStructProperty* Property = FindFProperty<FStructProperty>(Renderer.GetClass(), PropertyName);
		return Property != nullptr && Property->Struct == FNiagaraVariableAttributeBinding::StaticStruct() ? Property->ContainerPtrToValuePtr<FNiagaraVariableAttributeBinding>(&Renderer) : nullptr;
	}

	/** The particle attribute a renderer scales what it draws by, or null when it reads none. */
	const FNiagaraVariableAttributeBinding* GetSizeBinding(const UNiagaraRendererProperties& Renderer)
	{
		const FNiagaraVariableAttributeBinding* Binding = nullptr;
		if (const UNiagaraSpriteRendererProperties* SpriteRenderer = Cast<UNiagaraSpriteRendererProperties>(&Renderer))
		{
			Binding = &SpriteRenderer->SpriteSizeBinding;
		}
		else if (const UNiagaraMeshRendererProperties* MeshRenderer = Cast<UNiagaraMeshRendererProperties>(&Renderer))
		{
			Binding = &MeshRenderer->ScaleBinding;
		}
		else if (const UNiagaraRibbonRendererProperties* RibbonRenderer = Cast<UNiagaraRibbonRendererProperties>(&Renderer))
		{
			Binding = &RibbonRenderer->RibbonWidthBinding;
		}
		else
		{
			Binding = FindNamedBinding(Renderer, GET_MEMBER_NAME_CHECKED(UNiagaraSpriteRendererProperties, SpriteSizeBinding));
			Binding = Binding != nullptr ? Binding : FindNamedBinding(Renderer, GET_MEMBER_NAME_CHECKED(UNiagaraRibbonRendererProperties, RibbonWidthBinding));
		}
		return Binding != nullptr && Binding->IsParticleBinding() ? Binding : nullptr;
	}

	/** A sprite with one zero dimension draws nothing, whereas a mesh flattened on one axis still draws. */
	bool DoesAnyZeroSizeHide(const UNiagaraRendererProperties& Renderer)
	{
		return Renderer.IsA<UNiagaraSpriteRendererProperties>() || (!Renderer.IsA<UNiagaraMeshRendererProperties>() && !Renderer.IsA<UNiagaraRibbonRendererProperties>() && FindNamedBinding(Renderer, GET_MEMBER_NAME_CHECKED(UNiagaraSpriteRendererProperties, SpriteSizeBinding)) != nullptr);
	}

	const FNiagaraVariableAttributeBinding* GetPositionBinding(const UNiagaraRendererProperties& Renderer)
	{
		if (const UNiagaraSpriteRendererProperties* SpriteRenderer = Cast<UNiagaraSpriteRendererProperties>(&Renderer))
		{
			return &SpriteRenderer->PositionBinding;
		}
		if (const UNiagaraMeshRendererProperties* MeshRenderer = Cast<UNiagaraMeshRendererProperties>(&Renderer))
		{
			return &MeshRenderer->PositionBinding;
		}
		if (const UNiagaraRibbonRendererProperties* RibbonRenderer = Cast<UNiagaraRibbonRendererProperties>(&Renderer))
		{
			return &RibbonRenderer->PositionBinding;
		}
		return FindNamedBinding(Renderer, GET_MEMBER_NAME_CHECKED(UNiagaraSpriteRendererProperties, PositionBinding));
	}

	struct FSizeAttribute
	{
		FName Name;
		/** The particle's drawn size is its smallest component rather than its largest. */
		bool bAnyZeroHides = false;
	};

	/** Reads every component of an attribute for one frame; returns false when nothing was read. */
	bool ReadAttributeValues(const UNiagaraSimCache& SimCache, FName AttributeName, FName EmitterName, int32 FrameIndex, TArray<float>& OutValues)
	{
		TArray<float> Floats;
		TArray<FFloat16> Halfs;
		TArray<int32> Ints;
		SimCache.ReadAttribute(Floats, Halfs, Ints, AttributeName, EmitterName, FrameIndex);
		OutValues = MoveTemp(Floats);
		for (const FFloat16 Half : Halfs)
		{
			OutValues.Add(Half.GetFloat());
		}
		return !OutValues.IsEmpty();
	}

	void SampleEmitter(const UNiagaraSimCache& SimCache, const FNiagaraEmitterHandle& Handle, FNiagaraEditApiEmitterSample& OutSample)
	{
		OutSample.EmitterHandle = Handle;
		const FVersionedNiagaraEmitterData* EmitterData = Handle.GetEmitterData();
		OutSample.SimTarget = Handle.GetEmitterMode() == ENiagaraEmitterMode::Standard && EmitterData != nullptr ? EmitterData->SimTarget : ENiagaraSimTarget::CPUSim;

		int32 EmitterIndex = SimCache.GetEmitterIndex(Handle.GetName());
		if (EmitterIndex == INDEX_NONE)
		{
			EmitterIndex = SimCache.GetEmitterIndex(FName(*Handle.GetUniqueInstanceName()));
		}
		const FName CacheEmitterName = SimCache.GetEmitterName(EmitterIndex);

		TSet<FName> CacheAttributes;
		if (EmitterIndex != INDEX_NONE)
		{
			SimCache.ForEachEmitterAttribute(EmitterIndex, [&CacheAttributes](const FNiagaraSimCacheVariable& Variable)
			{
				CacheAttributes.Add(Variable.Variable.GetName());
				return true;
			});
		}

		// A renderer reading a size the emitter never writes draws at its own default size, so only written sizes can show zero.
		TArray<FSizeAttribute> SizeAttributes;
		TArray<FName> PositionAttributes;
		bool bEveryRendererReadsWrittenSize = true;
		Handle.ForEachEnabledRendererWithIndex([&SizeAttributes, &PositionAttributes, &bEveryRendererReadsWrittenSize, &CacheAttributes](const UNiagaraRendererProperties* Renderer, int32 RendererIndex)
		{
			if (Renderer == nullptr)
			{
				return;
			}
			const FNiagaraVariableAttributeBinding* PositionBinding = GetPositionBinding(*Renderer);
			const FName PositionAttribute = PositionBinding != nullptr && PositionBinding->IsParticleBinding() ? FindCacheAttribute(CacheAttributes, PositionBinding->GetDataSetBindableVariable().GetName()) : FName();
			if (!PositionAttribute.IsNone())
			{
				PositionAttributes.AddUnique(PositionAttribute);
			}
			const FNiagaraVariableAttributeBinding* SizeBinding = GetSizeBinding(*Renderer);
			if (SizeBinding == nullptr)
			{
				return;
			}
			const FName CacheAttribute = FindCacheAttribute(CacheAttributes, SizeBinding->GetDataSetBindableVariable().GetName());
			if (CacheAttribute.IsNone())
			{
				bEveryRendererReadsWrittenSize = false;
			}
			else
			{
				const bool bAnyZeroHides = DoesAnyZeroSizeHide(*Renderer);
				if (!SizeAttributes.ContainsByPredicate([CacheAttribute, bAnyZeroHides](const FSizeAttribute& Size) { return Size.Name == CacheAttribute && Size.bAnyZeroHides == bAnyZeroHides; }))
				{
					SizeAttributes.Add({ CacheAttribute, bAnyZeroHides });
				}
			}
		});
		OutSample.bWritesSize = bEveryRendererReadsWrittenSize && !SizeAttributes.IsEmpty();
		if (PositionAttributes.IsEmpty())
		{
			const FName PositionAttribute = FindCacheAttribute(CacheAttributes, FName(TEXT("Position")));
			if (!PositionAttribute.IsNone())
			{
				PositionAttributes.Add(PositionAttribute);
			}
		}

		TArray<float> Values;
		for (int32 FrameIndex = 0; FrameIndex < SimCache.GetNumFrames(); ++FrameIndex)
		{
			const int32 Count = EmitterIndex != INDEX_NONE ? SimCache.GetEmitterNumInstances(EmitterIndex, FrameIndex) : 0;
			OutSample.ParticleCounts.Add(Count);
			OutSample.PeakCount = FMath::Max(OutSample.PeakCount, Count);
			if (Count <= 0)
			{
				continue;
			}
			for (const FName PositionAttribute : PositionAttributes)
			{
				if (ReadAttributeValues(SimCache, PositionAttribute, CacheEmitterName, FrameIndex, Values))
				{
					OutSample.bHasNonFiniteValues |= Values.ContainsByPredicate([](float Value) { return !FMath::IsFinite(Value); });
				}
			}
			for (const FSizeAttribute& SizeAttribute : SizeAttributes)
			{
				// Components are stored one after another, each holding every particle.
				if (!ReadAttributeValues(SimCache, SizeAttribute.Name, CacheEmitterName, FrameIndex, Values) || Values.Num() % Count != 0)
				{
					continue;
				}
				const int32 NumComponents = Values.Num() / Count;
				for (int32 ParticleIndex = 0; ParticleIndex < Count; ++ParticleIndex)
				{
					float DrawnSize = SizeAttribute.bAnyZeroHides ? TNumericLimits<float>::Max() : 0.0f;
					for (int32 ComponentIndex = 0; ComponentIndex < NumComponents; ++ComponentIndex)
					{
						const float Value = Values[ComponentIndex * Count + ParticleIndex];
						if (!FMath::IsFinite(Value))
						{
							OutSample.bHasNonFiniteValues = true;
							continue;
						}
						DrawnSize = SizeAttribute.bAnyZeroHides ? FMath::Min(DrawnSize, FMath::Abs(Value)) : FMath::Max(DrawnSize, FMath::Abs(Value));
					}
					if (DrawnSize < TNumericLimits<float>::Max())
					{
						OutSample.MaxDrawnSize = FMath::Max(OutSample.MaxDrawnSize, DrawnSize);
					}
				}
			}
		}
		OutSample.FinalCount = OutSample.ParticleCounts.IsEmpty() ? 0 : OutSample.ParticleCounts.Last();
	}

	/** OutError is set when nothing could be recorded, which would otherwise read as no particles. */
	FNiagaraEditApiSimulationSample RunSimulation(UNiagaraSystem& System, float Seconds, float FramesPerSecond, FString& OutError)
	{
		FNiagaraEditApiSimulationSample Sample;
		Sample.Seconds = Seconds;
		Sample.FramesPerSecond = FramesPerSecond;
		const int32 NumFrames = FMath::Max(1, FMath::RoundToInt(Seconds * FramesPerSecond));
		const float DeltaSeconds = 1.0f / FramesPerSecond;
		if (!FApp::CanEverRender())
		{
			OutError = FString::Printf(TEXT("'%s' cannot be simulated because this editor runs without rendering (-nullrhi), and a preview world only runs Niagara with an RHI."), *System.GetPathName());
			return Sample;
		}
		// Such a system never starts, so waiting for its first frame would only time out.
		if (!Algo::AnyOf(System.GetEmitterHandles(), [](const FNiagaraEmitterHandle& Handle) { return Handle.GetIsEnabled(); }))
		{
			OutError = FString::Printf(TEXT("'%s' has no enabled emitters, so there is nothing to simulate; add an emitter or enable one."), *System.GetPathName());
			return Sample;
		}

		const FPreviewScene::ConstructionValues SceneValues;
		FPreviewScene PreviewScene(SceneValues);
		UNiagaraComponent* Component = NewObject<UNiagaraComponent>(GetTransientPackage(), NAME_None, RF_Transient);
		Component->SetAllowScalability(false);
		Component->SetForceSolo(true);
		Component->SetAsset(&System);
		PreviewScene.AddComponent(Component, FTransform::Identity);
		// Activating before the component has a world fails its readiness check.
		Component->Activate(true);

		// Lightweight emitters only report particles through the debug data.
		FNiagaraSimCacheCreateParameters CreateParameters = FNiagaraSimCacheCreateParameters::CreateForDebugging();
		CreateParameters.bAllowDataInterfaceCaching = false;

		// Activation waits for render state precaching even though nothing renders here, so the component ticks until its first frame records.
		UNiagaraSimCache* SimCache = NewObject<UNiagaraSimCache>(GetTransientPackage(), NAME_None, RF_Transient);
		const double StartDeadline = FPlatformTime::Seconds() + 30.0;
		bool bWriting = false;
		while (!bWriting && FPlatformTime::Seconds() < StartDeadline)
		{
			Component->TickComponent(DeltaSeconds, ELevelTick::LEVELTICK_All, nullptr);
			// A failed write forgets the system, so writing begins again.
			bWriting = SimCache->BeginWrite(CreateParameters, Component) && SimCache->WriteFrame(Component);
			if (!bWriting)
			{
				FPlatformProcess::Sleep(0.005f);
			}
		}

		// Once running, each frame advances the instance directly; the world clock is moved by hand so Engine.Time advances too.
		UWorld* World = PreviewScene.GetWorld();
		int32 NumRecorded = bWriting ? 1 : 0;
		bool bCompleted = false;
		while (bWriting && NumRecorded < NumFrames)
		{
			World->TimeSeconds += DeltaSeconds;
			World->RealTimeSeconds += DeltaSeconds;
			World->DeltaTimeSeconds = DeltaSeconds;
			World->DeltaRealTimeSeconds = DeltaSeconds;
			Component->AdvanceSimulation(1, DeltaSeconds);
			// A finished one-shot has nothing left to record and its remaining frames hold no particles; writing it would invalidate the cache.
			if (Component->IsComplete())
			{
				bCompleted = true;
				break;
			}
			if (!SimCache->WriteFrame(Component))
			{
				break;
			}
			++NumRecorded;
		}
		if (bWriting)
		{
			SimCache->EndWrite();
		}

		if (NumRecorded == 0)
		{
			OutError = FString::Printf(TEXT("'%s' did not start in a preview world within 30 s, so its particles could not be counted."), *System.GetPathName());
		}
		else if ((NumRecorded < NumFrames && !bCompleted) || SimCache->GetNumFrames() != NumRecorded)
		{
			OutError = FString::Printf(TEXT("The simulation of '%s' recorded %d of %d frames, so its particles could not be counted."), *System.GetPathName(), NumRecorded, NumFrames);
		}
		else
		{
			for (const FNiagaraEmitterHandle& Handle : System.GetEmitterHandles())
			{
				if (Handle.GetIsEnabled())
				{
					FNiagaraEditApiEmitterSample& EmitterSample = Sample.Emitters.AddDefaulted_GetRef();
					SampleEmitter(*SimCache, Handle, EmitterSample);
					EmitterSample.ParticleCounts.SetNumZeroed(NumFrames);
					EmitterSample.FinalCount = EmitterSample.ParticleCounts.Last();
				}
			}
		}

		PreviewScene.RemoveComponent(Component);
		Component->DestroyComponent();
		return Sample;
	}

	/** Problems with how the emitter's renderers would draw, found without rendering. */
	/** A material bound to a user parameter comes from that parameter's value, falling back to the renderer's own. */
	bool HasMaterial(const UNiagaraSystem& System, const UMaterialInterface* Material, const FNiagaraUserParameterBinding& MaterialBinding)
	{
		if (!MaterialBinding.Parameter.GetName().IsNone() && System.GetExposedParameters().GetUObject(MaterialBinding.Parameter) != nullptr)
		{
			return true;
		}
		return Material != nullptr;
	}

	void CheckRenderers(const UNiagaraSystem& System, const FNiagaraEmitterHandle& Handle, TArray<FString>& OutProblems)
	{
		int32 NumEnabledRenderers = 0;
		const FVersionedNiagaraEmitter Instance = Handle.GetInstance();
		const bool bStandard = Handle.GetEmitterMode() == ENiagaraEmitterMode::Standard && Instance.Emitter != nullptr;
		Handle.ForEachEnabledRendererWithIndex([&System, &NumEnabledRenderers, &OutProblems, &Instance, bStandard](const UNiagaraRendererProperties* Renderer, int32 RendererIndex)
		{
			if (Renderer == nullptr)
			{
				return;
			}
			++NumEnabledRenderers;
			const FString RendererName = FString::Printf(TEXT("Renderer %d (%s)"), RendererIndex, *Renderer->GetClass()->GetDisplayNameText().ToString());
			const FString NoMaterial = FString::Printf(TEXT("%s has no material, so it draws the engine's default material."), *RendererName);
			if (const UNiagaraMeshRendererProperties* MeshRenderer = Cast<UNiagaraMeshRendererProperties>(Renderer))
			{
				if (!MeshRenderer->Meshes.ContainsByPredicate([](const FNiagaraMeshRendererMeshProperties& Mesh) { return Mesh.HasValidRenderableMesh(); }))
				{
					OutProblems.Add(FString::Printf(TEXT("%s has no mesh, so it draws nothing."), *RendererName));
				}
			}
			else if (const UNiagaraSpriteRendererProperties* SpriteRenderer = Cast<UNiagaraSpriteRendererProperties>(Renderer))
			{
				if (!HasMaterial(System, SpriteRenderer->Material, SpriteRenderer->MaterialUserParamBinding))
				{
					OutProblems.Add(NoMaterial);
				}
			}
			else if (const UNiagaraRibbonRendererProperties* RibbonRenderer = Cast<UNiagaraRibbonRendererProperties>(Renderer))
			{
				if (!HasMaterial(System, RibbonRenderer->Material, RibbonRenderer->MaterialUserParamBinding))
				{
					OutProblems.Add(NoMaterial);
				}
			}

			// A binding cached before the attribute existed stays unbound until the renderer refreshes, and then draws nothing.
			// Only position and size decide whether anything draws; optional bindings such as previous values stay unbound by design.
			if (bStandard)
			{
				for (const FNiagaraVariableAttributeBinding* Binding : { GetPositionBinding(*Renderer), GetSizeBinding(*Renderer) })
				{
					if (Binding == nullptr || !Binding->IsParticleBinding() || Binding->DoesBindingExistOnSource())
					{
						continue;
					}
					const FNiagaraVariableBase Attribute = Binding->GetDataSetBindableVariable();
					FNiagaraTypeDefinition BoundType;
					if (!Attribute.GetName().IsNone() && Instance.Emitter->CanObtainParticleAttribute(Attribute, Instance.Version, BoundType))
					{
						OutProblems.Add(FString::Printf(TEXT("%s does not read %s although the emitter writes it; its bindings are out of date."), *RendererName, *Attribute.GetName().ToString()));
					}
				}
			}
		});
		if (NumEnabledRenderers == 0)
		{
			OutProblems.Add(TEXT("It has no enabled renderer, so nothing draws."));
		}
	}

	FString DescribeSeconds(float Seconds)
	{
		return FString::Printf(TEXT("%g s"), Seconds);
	}

	/** Lines about one emitter start with its name. */
	FString DescribeEmitterLine(const FNiagaraEmitterHandle& Handle, const FString& Line)
	{
		return FString::Printf(TEXT("%s: %s"), *Handle.GetName().ToString(), *Line);
	}

	bool EnsureRenderingForCompile(const UNiagaraSystem& System, FString& OutError)
	{
		if (FShaderTypeRegistration::AreShaderTypesInitialized()
#if WITH_DEV_AUTOMATION_TESTS
			&& !UE::Niagara::EditApi::Private::GForceRenderingBringUpForTest
#endif
		)
		{
			return true;
		}
		FString BringUpReason;
		const FCoreRenderDelegates::ERenderingBringUpResult BringUpResult = FCoreRenderDelegates::TryEnsureRendering(&BringUpReason);
		if (BringUpResult == FCoreRenderDelegates::ERenderingBringUpResult::NotSupported)
		{
			return true;
		}
		if (BringUpResult == FCoreRenderDelegates::ERenderingBringUpResult::Succeeded)
		{
			if (FShaderTypeRegistration::AreShaderTypesInitialized())
			{
				return true;
			}
			OutError = FString::Printf(TEXT("Cannot compile Niagara system '%s': the host's on-demand rendering bring-up reported success, but shader types are still unavailable."), *System.GetPathName());
			return false;
		}
		OutError = FString::Printf(TEXT("Cannot compile Niagara system '%s': %s."), *System.GetPathName(), *BringUpReason);
		return false;
	}
}

FNiagaraEditApiCompileState UNiagaraEditApiCompilation::GetCompileState(const UNiagaraSystem* System) const
{
	using namespace NiagaraEditApiCompilationPrivate;
	if (System == nullptr)
	{
		return RaiseError<FNiagaraEditApiCompileState>(TEXT("System is null."));
	}
	FNiagaraEditApiCompileState State;
	const TArray<FCompiledScript> CompiledScripts = UE::Niagara::CompileReadiness::GetCompiledScripts(*System);
	State.Status = GetSystemStatus(*System, CompiledScripts, &State.Scripts);
	AddCompileDiagnostics(*System, CompiledScripts, State.Diagnostics);
	return State;
}

FNiagaraEditApiCompileState UNiagaraEditApiCompilation::Compile(UNiagaraSystem* System, bool bForce, float TimeoutSeconds) const
{
	using namespace NiagaraEditApiCompilationPrivate;
	if (System == nullptr)
	{
		return RaiseError<FNiagaraEditApiCompileState>(TEXT("System is null."));
	}
	if (!(TimeoutSeconds >= 0.0f))
	{
		return RaiseError<FNiagaraEditApiCompileState>(FString::Printf(TEXT("TimeoutSeconds must be zero or more; got %g."), TimeoutSeconds));
	}
	FString BringUpError;
	if (!EnsureRenderingForCompile(*System, BringUpError))
	{
		return RaiseError<FNiagaraEditApiCompileState>(BringUpError);
	}

	const double Deadline = FPlatformTime::Seconds() + TimeoutSeconds;
	bool bRequestForced = bForce;
	bool bTranslated = bForce;
	// One further compile covers an edit made while a compile ran, and one more a failure that needs translating again.
	for (int32 Attempt = 0; Attempt < 3; ++Attempt)
	{
		const TArray<FCompiledScript> CompiledScripts = UE::Niagara::CompileReadiness::GetCompiledScripts(*System);
		const ENiagaraEditApiCompileStatus Status = GetSystemStatus(*System, CompiledScripts, nullptr);
		// The cache keeps no generated HLSL, so a failure restored from it can't place its shader errors until it is translated again.
		if (Status == ENiagaraEditApiCompileStatus::Failed && !bTranslated && HasFailedScriptWithoutHlsl(CompiledScripts))
		{
			bRequestForced = true;
			bTranslated = true;
		}
		if (bRequestForced || Status == ENiagaraEditApiCompileStatus::Stale)
		{
			System->RequestCompile(bRequestForced);
			bRequestForced = false;
		}
		else if (Status != ENiagaraEditApiCompileStatus::Compiling)
		{
			break;
		}

		// Ticking the compiling managers runs the game thread work Niagara compiles and GPU shaders wait on.
		while (UE::Niagara::CompileReadiness::IsCompiling(*System))
		{
			FAssetCompilingManager::Get().ProcessAsyncTasks(true);
			System->PollForCompilationComplete(true);
			if (!UE::Niagara::CompileReadiness::IsCompiling(*System))
			{
				break;
			}
			if (FPlatformTime::Seconds() >= Deadline)
			{
				return GetCompileState(System);
			}
			FPlatformProcess::Sleep(0.005f);
		}
	}

	return GetCompileState(System);
}

FNiagaraEditApiCompileState UNiagaraEditApiCompilation::Save(UNiagaraSystem* System, float TimeoutSeconds) const
{
	using namespace NiagaraEditApiCompilationPrivate;
	if (System == nullptr)
	{
		return RaiseError<FNiagaraEditApiCompileState>(TEXT("System is null."));
	}
	// Checked here as well, since a compile that raised returns a default state, which reads as up to date.
	if (!(TimeoutSeconds >= 0.0f))
	{
		return RaiseError<FNiagaraEditApiCompileState>(FString::Printf(TEXT("TimeoutSeconds must be zero or more; got %g."), TimeoutSeconds));
	}
	// Without shader compiling, readiness falls back to each script's last compile, which says nothing about the current source.
	if (!AllowShaderCompiling())
	{
		return RaiseError<FNiagaraEditApiCompileState>(FString::Printf(TEXT("'%s' cannot be compiled in this editor, which does not compile shaders, so save cannot confirm it is up to date; use unreal.EditorAssetLibrary.save_loaded_asset to save it as it is."), *System->GetPathName()));
	}
	UEditorAssetSubsystem* AssetSubsystem = GEditor ? GEditor->GetEditorSubsystem<UEditorAssetSubsystem>() : nullptr;
	if (AssetSubsystem == nullptr)
	{
		return RaiseError<FNiagaraEditApiCompileState>(TEXT("Saving needs the editor's asset subsystem, which is not running."));
	}
	// Checked here rather than only in Compile: RaiseError does not unwind C++, so a failed Compile would return a default UpToDate state and Save would write an uncompiled asset. Compile's check is a no-op once rendering is up.
	FString BringUpError;
	if (!EnsureRenderingForCompile(*System, BringUpError))
	{
		return RaiseError<FNiagaraEditApiCompileState>(BringUpError);
	}
	// Saving runs the deferred load fixups, which can change the scripts, so they run before the compile is checked.
	System->EnsureFullyLoaded();
	// As the system editor's save does, compile and save without compile-for-edit, then compile for edit again.
	const bool bCompileForEdit = System->GetCompileForEdit();
	if (bCompileForEdit)
	{
		System->SetCompileForEdit(false);
	}
	ON_SCOPE_EXIT
	{
		if (bCompileForEdit)
		{
			System->SetCompileForEdit(true);
			System->RequestCompile(false);
		}
	};
	const FNiagaraEditApiCompileState State = Compile(System, false, TimeoutSeconds);
	if (State.Status != ENiagaraEditApiCompileStatus::UpToDate)
	{
		return State;
	}
	// The editor's own save path, without a prompt; UNiagaraSystem::PreSave finds no compile left to wait for.
	if (!AssetSubsystem->SaveLoadedAsset(System, false))
	{
		return RaiseError<FNiagaraEditApiCompileState>(FString::Printf(TEXT("'%s' compiled but could not be saved: it has to be an asset registered in a package, whose file can be checked out and written. The log says which."), *System->GetPathName()));
	}
	// Saving checks the compiled data against the scripts and drops what no longer matches, so the state is read again.
	return GetCompileState(System);
}

TArray<FNiagaraEditApiDiagnostic> UNiagaraEditApiCompilation::GetDiagnostics(UNiagaraSystem* System) const
{
	using namespace NiagaraEditApiCompilationPrivate;
	if (System == nullptr)
	{
		return RaiseError<TArray<FNiagaraEditApiDiagnostic>>(TEXT("System is null."));
	}
	TArray<FNiagaraEditApiDiagnostic> Diagnostics;
	AddCompileDiagnostics(*System, UE::Niagara::CompileReadiness::GetCompiledScripts(*System), Diagnostics);
	// The stack's checks read compiled data a running compile is about to replace.
	if (!UE::Niagara::CompileReadiness::IsCompiling(*System))
	{
		AddStackDiagnostics(*System, Diagnostics);
	}
	return Diagnostics;
}

FString UNiagaraEditApiCompilation::GetGeneratedHlsl(const UNiagaraSystem* System, const FNiagaraEmitterHandle& EmitterHandle, ENiagaraEditApiScriptUsage Usage, FGuid UsageId) const
{
	using namespace NiagaraEditApiCompilationPrivate;
	if (System == nullptr)
	{
		return RaiseError<FString>(TEXT("System is null."));
	}
	// An empty handle addresses the system's own scripts.
	const FGuid EmitterHandleId = EmitterHandle.GetId();
	FString HandleError;
	if (EmitterHandleId.IsValid() && !UE::Niagara::EditApi::FindEmitterHandle(*System, EmitterHandle, HandleError))
	{
		return RaiseError<FString>(HandleError);
	}
	const TArray<FCompiledScript> CompiledScripts = UE::Niagara::CompileReadiness::GetCompiledScripts(*System);
	const FCompiledScript* Found = CompiledScripts.FindByPredicate([&EmitterHandleId, Usage, &UsageId](const FCompiledScript& Candidate)
	{
		return Candidate.EmitterHandleId == EmitterHandleId && ToApiUsage(Candidate.Script->GetUsage()) == Usage && Candidate.Script->GetUsageId() == UsageId;
	});
	const FString UsageName = StaticEnum<ENiagaraEditApiScriptUsage>()->GetNameStringByValue(static_cast<int64>(Usage));
	if (Found == nullptr)
	{
		return RaiseError<FString>(FString::Printf(TEXT("'%s' compiles no %s script with usage id %s for %s; get_compile_state lists the scripts it compiles."), *System->GetPathName(), *UsageName, *FormatId(UsageId), EmitterHandleId.IsValid() ? *FString::Printf(TEXT("emitter '%s'"), *EmitterHandle.GetName().ToString()) : TEXT("the system")));
	}
	if (UE::Niagara::CompileReadiness::GetScriptState(*Found->Script) == EScriptState::Stale)
	{
		return RaiseError<FString>(FString::Printf(TEXT("The %s script is stale, so its HLSL is from an older source; call compile first."), *UsageName));
	}
	const FNiagaraVMExecutableData& ExecutableData = Found->Script->GetVMExecutableData();
	const FString& Hlsl = Usage == ENiagaraEditApiScriptUsage::GpuCompute && !ExecutableData.LastHlslTranslationGPU.IsEmpty() ? ExecutableData.LastHlslTranslationGPU : ExecutableData.LastHlslTranslation;
	if (Hlsl.IsEmpty())
	{
		return RaiseError<FString>(FString::Printf(TEXT("The %s script's compiled result has no HLSL, as happens when it was restored from the cache; compile with force=True to translate it again."), *UsageName));
	}
	return Hlsl;
}

FNiagaraEditApiSimulationSample UNiagaraEditApiCompilation::Simulate(UNiagaraSystem* System, float Seconds, float FramesPerSecond) const
{
	using namespace NiagaraEditApiCompilationPrivate;
	if (System == nullptr)
	{
		return RaiseError<FNiagaraEditApiSimulationSample>(TEXT("System is null."));
	}
	if (!(Seconds > 0.0f) || !(FramesPerSecond > 0.0f) || Seconds * FramesPerSecond > MaxSimulatedFrames)
	{
		return RaiseError<FNiagaraEditApiSimulationSample>(FString::Printf(TEXT("Seconds and FramesPerSecond must be positive, and at most %d frames; got %g and %g."), MaxSimulatedFrames, Seconds, FramesPerSecond));
	}
	const ENiagaraEditApiCompileStatus Status = GetSystemStatus(*System, UE::Niagara::CompileReadiness::GetCompiledScripts(*System), nullptr);
	if (Status != ENiagaraEditApiCompileStatus::UpToDate)
	{
		return RaiseError<FNiagaraEditApiSimulationSample>(FString::Printf(TEXT("'%s' is %s, so it would not run its current scripts; call compile first and check it succeeded."), *System->GetPathName(), *StaticEnum<ENiagaraEditApiCompileStatus>()->GetNameStringByValue(static_cast<int64>(Status))));
	}
	FString Error;
	FNiagaraEditApiSimulationSample Sample = RunSimulation(*System, Seconds, FramesPerSecond, Error);
	if (!Error.IsEmpty())
	{
		return RaiseError<FNiagaraEditApiSimulationSample>(Error);
	}
	return Sample;
}

FNiagaraEditApiValidationReport UNiagaraEditApiCompilation::Validate(UNiagaraSystem* System, float Seconds) const
{
	using namespace NiagaraEditApiCompilationPrivate;
	if (System == nullptr)
	{
		return RaiseError<FNiagaraEditApiValidationReport>(TEXT("System is null."));
	}
	if (!(Seconds > 0.0f) || Seconds * ValidateFramesPerSecond > MaxSimulatedFrames)
	{
		return RaiseError<FNiagaraEditApiValidationReport>(FString::Printf(TEXT("Seconds must be positive and at most %g; got %g."), MaxSimulatedFrames / ValidateFramesPerSecond, Seconds));
	}
	// Checked here rather than only in Compile: RaiseError does not unwind C++, so a failed Compile would return a default UpToDate state and Validate would proceed to simulate an uncompiled system. Compile's check is a no-op once rendering is up.
	FString BringUpError;
	if (!EnsureRenderingForCompile(*System, BringUpError))
	{
		return RaiseError<FNiagaraEditApiValidationReport>(BringUpError);
	}

	FNiagaraEditApiValidationReport Report;
	Report.CompileStatus = Compile(System).Status;
	Report.Diagnostics = GetDiagnostics(System);

	TArray<FString> Warnings;
	bool bHasErrors = false;
	for (const FNiagaraEditApiDiagnostic& Diagnostic : Report.Diagnostics)
	{
		if (Diagnostic.Severity == ENiagaraCompileEventSeverity::Error)
		{
			bHasErrors = true;
			Report.Summary.Add(FString::Printf(TEXT("Error in %s: %s"), *DescribeLocation(Diagnostic.Location), *Diagnostic.Message));
		}
		else if (Diagnostic.Severity == ENiagaraCompileEventSeverity::Warning)
		{
			Warnings.Add(FString::Printf(TEXT("Warning in %s: %s"), *DescribeLocation(Diagnostic.Location), *Diagnostic.Message));
		}
	}

	if (Report.CompileStatus != ENiagaraEditApiCompileStatus::UpToDate)
	{
		Report.Summary.Insert(Report.CompileStatus == ENiagaraEditApiCompileStatus::Compiling ? FString(TEXT("The compile did not finish within its timeout, so nothing was simulated.")) : FString::Printf(TEXT("The compile left the system %s, so nothing was simulated."), *StaticEnum<ENiagaraEditApiCompileStatus>()->GetNameStringByValue(static_cast<int64>(Report.CompileStatus))), 0);
		Report.Summary.Append(Warnings);
		return Report;
	}

	FString SimulationError;
	const FNiagaraEditApiSimulationSample Sample = RunSimulation(*System, Seconds, ValidateFramesPerSecond, SimulationError);
	if (!SimulationError.IsEmpty())
	{
		Report.Summary.Insert(SimulationError, 0);
		Report.Summary.Append(Warnings);
		return Report;
	}
	bool bHasDrawProblems = false;
	TArray<FString> Notes;
	Report.Emitters = Sample.Emitters;
	for (const FNiagaraEditApiEmitterSample& EmitterSample : Sample.Emitters)
	{
		TArray<FString> DrawProblems;
		CheckRenderers(*System, EmitterSample.EmitterHandle, DrawProblems);
		if (EmitterSample.PeakCount > 0 && EmitterSample.bWritesSize && EmitterSample.MaxDrawnSize == 0.0f)
		{
			DrawProblems.Add(TEXT("It has particles but they are all zero-sized, so nothing draws."));
		}
		if (EmitterSample.bHasNonFiniteValues)
		{
			DrawProblems.Add(TEXT("A particle position or size became NaN or infinite."));
		}
		if (EmitterSample.PeakCount == 0)
		{
			Notes.Add(DescribeEmitterLine(EmitterSample.EmitterHandle, FString::Printf(TEXT("It spawned no particles in %s."), *DescribeSeconds(Seconds))));
		}
		for (const FString& Problem : DrawProblems)
		{
			bHasDrawProblems = true;
			Report.Summary.Add(DescribeEmitterLine(EmitterSample.EmitterHandle, Problem));
		}
		Report.bSpawnsParticles |= EmitterSample.PeakCount > 0;
	}
	if (!Report.bSpawnsParticles)
	{
		Report.Summary.Insert(FString::Printf(TEXT("No emitter spawned any particles in %s."), *DescribeSeconds(Seconds)), 0);
	}
	Report.bOk = !bHasErrors && Report.bSpawnsParticles && !bHasDrawProblems;
	Report.Summary.Append(Notes);
	Report.Summary.Append(Warnings);
	return Report;
}
