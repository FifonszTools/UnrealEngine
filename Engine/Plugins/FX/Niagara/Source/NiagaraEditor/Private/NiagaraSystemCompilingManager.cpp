// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "NiagaraSystemCompilingManager.h"

#include "DataDrivenShaderPlatformInfo.h"
#include "Interfaces/ITargetPlatformManagerModule.h"
#include "NiagaraCompilationTasks.h"
#include "NiagaraCompilationTypes.h"
#include "NiagaraEditorModule.h"
#include "NiagaraNodeEmitter.h"
#include "NiagaraScriptSource.h"
#include "NiagaraShaderType.h"
#include "ViewModels/NiagaraSystemViewModel.h"
#include "Misc/ScopeRWLock.h"
#include "Misc/PackageAccessTracking.h"
#include "ProfilingDebugging/CookStats.h"
#include "ShaderCompiler.h"
#include "UObject/UObjectIterator.h"
#include "UObject/UObjectThreadContext.h"

#define LOCTEXT_NAMESPACE "NiagaraCompilationManager"

static int GNiagaraCompilationMaxActiveTaskCount = 48;
static FAutoConsoleVariableRef CVarNiagaraCompilationMaxActiveTaskCount(
	TEXT("fx.Niagara.Compilation.MaxActiveTaskCount"),
	GNiagaraCompilationMaxActiveTaskCount,
	TEXT("The maximum number of active Niagara system compilations that can be going concurrantly."),
	ECVF_Default
);

static float GNiagaraCompilationStalledTaskWarningTime = 10.0f * 60.0f;
static FAutoConsoleVariableRef CVarNiagaraCompilationStalledTaskWarningTime(
	TEXT("fx.Niagara.Compilation.StalledTaskWarningTime"),
	GNiagaraCompilationStalledTaskWarningTime,
	TEXT("The length of time a task is being processed before warnings are generated."),
	ECVF_Default
);

static float GNiagaraCompilationTypeChangeWaitLimit = 5.0f * 60.0f;
static FAutoConsoleVariableRef CVarNiagaraCompilationTypeChangeWaitLimit(
	TEXT("fx.Niagara.Compilation.TypeChangeWaitLimit"),
	GNiagaraCompilationTypeChangeWaitLimit,
	TEXT("Seconds a Niagara type change (undo, reload, plugin unmount) waits for compiles still using the old type before it\n")
	TEXT("goes ahead with a warning. 0 or less waits without limit."),
	ECVF_Default
);

static int GNiagaraCompilationRIParamMode = -1;
static FAutoConsoleVariableRef CVarNiagaraCompilationRIParamMode(
	TEXT("fx.Niagara.Compilation.RIParamMode"),
	GNiagaraCompilationRIParamMode,
	TEXT("How the rapid iteration parameters of a system are prepared for compilation.\n")
	TEXT(" -1: chosen per system based on whether it is open in an editor (default)\n")
	TEXT("  0: on the game thread, before the compilation is queued\n")
	TEXT("  1: from the digested graphs, waited on before the compilation is queued\n")
	TEXT("  2: from the digested graphs, as part of the compilation task graph"),
	ECVF_Default
);

#if ENABLE_COOK_STATS
namespace NiagaraSystemCookStats
{
	FCookStats::FDDCResourceUsageStats UsageStats;
	static FCookStatsManager::FAutoRegisterCallback RegisterCookStats([](FCookStatsManager::AddStatFuncRef AddStat)
	{
		UsageStats.LogStats(AddStat, TEXT("NiagaraSystem.Usage"), TEXT(""));
	});
}
#endif

namespace NiagaraSystemCompilingManagerImpl
{

FNiagaraShaderType* GetNiagaraShaderType()
{
	FNiagaraShaderType* FoundShaderType = nullptr;
	for (TLinkedList<FShaderType*>::TIterator ShaderTypeIt(FShaderType::GetTypeList()); ShaderTypeIt; ShaderTypeIt.Next())
	{
		if (FNiagaraShaderType* ShaderType = ShaderTypeIt->GetNiagaraShaderType())
		{
			if (ensure(FoundShaderType == nullptr))
			{
				FoundShaderType = ShaderType;
			}
		}
	}

	return FoundShaderType;
}

FNiagaraShaderMapId BuildShaderMapId(FNiagaraShaderType* ShaderType, const ITargetPlatform* TargetPlatform, EShaderPlatform ShaderPlatform, ERHIFeatureLevel::Type FeatureLevel, const FNiagaraVMExecutableDataId& BaseScriptId)
{
	FNiagaraShaderMapId ShaderMapId;
	ShaderMapId.FeatureLevel = FeatureLevel;
	ShaderMapId.ShaderPlatformName = FDataDrivenShaderPlatformInfo::GetName(ShaderPlatform);
	ShaderMapId.bUsesRapidIterationParams = BaseScriptId.bUsesRapidIterationParams;
	ShaderMapId.BaseCompileHash = BaseScriptId.BaseScriptCompileHash;
	ShaderMapId.CompilerVersionID = BaseScriptId.CompilerVersionID;

	ShaderMapId.ReferencedCompileHashes.Reserve(BaseScriptId.ReferencedCompileHashes.Num());
	for (const FNiagaraCompileHash& Hash : BaseScriptId.ReferencedCompileHashes)
	{
		ShaderMapId.ReferencedCompileHashes.Add(Hash);
	}

	ShaderMapId.AdditionalDefines.Empty(BaseScriptId.AdditionalDefines.Num());
	for (const FString& Define : BaseScriptId.AdditionalDefines)
	{
		ShaderMapId.AdditionalDefines.Emplace(Define);
	}

	const TArray<FString> AdditionalVariableStrings = BaseScriptId.GetAdditionalVariableStrings();
	ShaderMapId.AdditionalVariables.Empty(AdditionalVariableStrings.Num());
	for (const FString& Variable : AdditionalVariableStrings)
	{
		ShaderMapId.AdditionalVariables.Emplace(Variable);
	}

	ShaderMapId.ShaderTypeDependencies.Emplace(ShaderType, ShaderPlatform);

	if (TargetPlatform)
	{
		ShaderMapId.LayoutParams.InitializeForPlatform(TargetPlatform->IniPlatformName(), TargetPlatform->HasEditorOnlyData());
	}
	else
	{
		ShaderMapId.LayoutParams.InitializeForCurrent();
	}

	return ShaderMapId;
}

void EnsureGlobalsInitialized(const FNiagaraSystemCompilationTask& CompilationTask)
{
	// in order to work around the fact that the target platform API is not thread safe we need to make sure that the target platform and the
	// various shader formats it handles has been initialized
	GetTargetPlatformManagerRef().ShaderFormatVersion(NiagaraCompilation::VMFormatHLSLcc);
	GetTargetPlatformManagerRef().ShaderFormatVersion(NiagaraCompilation::VMFormatDXC);

	// additionally, make sure that some shader compiler internals are also initialized appropriately
	GShaderCompilingManager->GetAbsoluteShaderDebugInfoDirectory();
}

void SyncEmitterEnabledState(UNiagaraSystem* System)
{
	if (!System)
	{
		return;
	}

	// use the system scripts to find the appropriate emitter nodes to synchronize
	TArray<UNiagaraNodeEmitter*> EmitterNodes;

	constexpr int32 ExpectedNodesPerEmitter = 2; // spawn + update script
	EmitterNodes.Reserve(ExpectedNodesPerEmitter * System->GetEmitterHandles().Num());

	for (UNiagaraScript* SystemScript : { System->GetSystemSpawnScript(), System->GetSystemUpdateScript() })
	{
		FVersionedNiagaraScriptData* ScriptData = SystemScript ? SystemScript->GetLatestScriptData() : nullptr;
		if (UNiagaraScriptSource* ScriptSource = Cast<UNiagaraScriptSource>(ScriptData ? ScriptData->GetSource() : nullptr))
		{
			if (ScriptSource->NodeGraph)
			{
				TArray<UNiagaraNodeEmitter*> GraphEmitterNodes;
				ScriptSource->NodeGraph->GetNodesOfClass(GraphEmitterNodes);

				for (UNiagaraNodeEmitter* GraphEmitterNode : GraphEmitterNodes)
				{
					if (GraphEmitterNode)
					{
						EmitterNodes.AddUnique(GraphEmitterNode);
					}
				}
			}
		}
	}

	for (UNiagaraNodeEmitter* EmitterNode : EmitterNodes)
	{
		EmitterNode->SyncEnabledState();
	}
}

ENiagaraCompileRIParamMode GetRIParamMode(UNiagaraSystem* System)
{
	if (GNiagaraCompilationRIParamMode >= 0)
	{
		return static_cast<ENiagaraCompileRIParamMode>(FMath::Min(GNiagaraCompilationRIParamMode, static_cast<int>(ENiagaraCompileRIParamMode::WorkerThread_Asynchronous)));
	}

	// If we are open for edit then we must run on the game thread to avoid racing with changes that could be made while the compilation is in flight
	if (FNiagaraSystemViewModel::HasViewModelForObject(System))
	{
		return ENiagaraCompileRIParamMode::GameThread;
	}

	// When the parameters are kept rather than baked into the scripts they have to be applied back to the parameter stores, which
	// can only be done on the game thread, so we can build them concurrently but not defer them into the compilation task graph.
	return System->ShouldUseRapidIterationParameters() ? ENiagaraCompileRIParamMode::WorkerThread_Synchronous : ENiagaraCompileRIParamMode::WorkerThread_Asynchronous;
}

} // namespace NiagaraSystemCompilingManagerImpl

FNiagaraSystemCompilingManager& FNiagaraSystemCompilingManager::Get()
{
	static FNiagaraSystemCompilingManager Singleton;
	return Singleton;
}

FName FNiagaraSystemCompilingManager::GetAssetTypeName() const
{
	return TEXT("UE-NiagaraSystem");
}

FTextFormat FNiagaraSystemCompilingManager::GetAssetNameFormat() const
{
	return LOCTEXT("NiagaraSystemAssetFormat", "{0}|plural(one=Niagara System,other=Niagara Systems)");
}

TArrayView<FName> FNiagaraSystemCompilingManager::GetDependentTypeNames() const
{
	static FName DependentTypeNames[] =
	{
		FShaderCompilingManager::GetStaticAssetTypeName(),
	};

	return TArrayView<FName>(DependentTypeNames);
}

int32 FNiagaraSystemCompilingManager::GetNumRemainingAssets() const
{
	int32 RemainingAssetCount = 0;

	{
		// note that we don't worry about including RequestsAwaitingRetrieval because
		// those tasks do not reflect significant remaining work for the compilation manager.
		// Additionally, it can cause deadlocks in some scenarios as calling code could wait
		// for the remaining assets to get to 0 before advancing to polling for results.
		FReadScopeLock Read(QueueLock);
		RemainingAssetCount = QueuedPriorityRequests.Num() + QueuedRequests.Num() + ActiveTasks.Num();
	}

	return RemainingAssetCount;
}

void FNiagaraSystemCompilingManager::FinishCompilationForObjects(TArrayView<UObject* const> InObjects)
{
	if (InObjects.Num() == 0)
	{
		return;
	}
	for (UObject* Iter : InObjects)
	{
		if (UNiagaraSystem* Asset = Cast<UNiagaraSystem>(Iter))
		{
			Asset->WaitForCompilationComplete_SkipPendingOnDemand(true);
		}
	}
}

void FNiagaraSystemCompilingManager::FinishAllCompilation()
{
	TArray<UObject*> SystemsToFinish;
	for (TObjectIterator<UNiagaraSystem> SystemIterator; SystemIterator; ++SystemIterator)
	{
		UNiagaraSystem* Asset = *SystemIterator;
		if (Asset->HasOutstandingCompilationRequests(true))
		{
			SystemsToFinish.Add(Asset);
		}
	}
	FinishCompilationForObjects(SystemsToFinish);
}

void FNiagaraSystemCompilingManager::Shutdown()
{
	AbortAllSystemCompiles();
}

void FNiagaraSystemCompilingManager::CheckStalledTask(double CurrentTime, FNiagaraSystemCompilationTask* Task) const
{
	const double ElapsedTime = CurrentTime - Task->LaunchStartTime;

	if (ElapsedTime > GNiagaraCompilationStalledTaskWarningTime)
	{
		bool bWarn = true;

		if (!Task->bStalled)
		{
			Task->LastStallWarningTime = CurrentTime;
			Task->bStalled = true;

		}
		else
		{
			const double TimeSinceLastWarning = CurrentTime - Task->LastStallWarningTime;
			if (TimeSinceLastWarning < GNiagaraCompilationStalledTaskWarningTime)
			{
				bWarn = false;
			}
		}

		if (bWarn)
		{
			UE_LOGF(LogNiagaraEditor, Log, "NiagaraSystemCompilingManager - compilation task [%ls] stalled for %f seconds.  Status - %ls",
				*Task->GetDescription(), (float)ElapsedTime, *Task->GetStatusString());

			Task->LastStallWarningTime = CurrentTime;
		}
	}
}

void FNiagaraSystemCompilingManager::ProcessGameThreadFunctions()
{
	TArray<FGameThreadFunction> PendingFunctions;

	{
		FWriteScopeLock Write(GameThreadFunctionLock);
		PendingFunctions = MoveTemp(GameThreadFunctions);
	}

	for (FGameThreadFunction& PendingFunction : PendingFunctions)
	{
		PendingFunction();
	}
}

void FNiagaraSystemCompilingManager::ProcessAsyncTasks(bool bLimitExecutionTime)
{
	{
		COOK_STAT(auto Timer = NiagaraSystemCookStats::UsageStats.TimeSyncWork(); Timer.TrackCyclesOnly(););

		ProcessGameThreadFunctions();

		{
			double CurrentTime = FPlatformTime::Seconds();

			FReadScopeLock ReadScope(QueueLock);
			for (FNiagaraCompilationTaskHandle TaskHandle : ActiveTasks)
			{
				FTaskPtr TaskPtr = SystemRequestMap.FindRef(TaskHandle);
				if (TaskPtr.IsValid())
				{
					CheckStalledTask(CurrentTime, TaskPtr.Get());
					TaskPtr->Tick();
				}
			}
		}

		{
			FWriteScopeLock WriteScope(QueueLock);

			// find the list of tasks that we can remove
			for (TArray<FNiagaraCompilationTaskHandle>::TIterator ActiveTaskIt(ActiveTasks); ActiveTaskIt; ++ActiveTaskIt)
			{
				const FNiagaraCompilationTaskHandle ActiveTask = *ActiveTaskIt;
				FTaskPtr TaskPtr = SystemRequestMap.FindRef(ActiveTask);

				if (!TaskPtr.IsValid() || TaskPtr->AreResultsPending() || TaskPtr->CanRemove())
				{
					RequestsAwaitingRetrieval.Add(ActiveTask);
					ActiveTaskIt.RemoveCurrent();
				}
			}

			// go through the entries that are awaiting retrieval and clean up any that have been retrieved
			TArray<FNiagaraCompilationTaskHandle> TasksToRemove;
			for (TArray<FNiagaraCompilationTaskHandle>::TIterator TaskIt(RequestsAwaitingRetrieval); TaskIt; ++TaskIt)
			{
				if (FTaskPtr* TaskPtrHandle = SystemRequestMap.Find(*TaskIt))
				{
					const bool bHandleValid = TaskPtrHandle->IsValid();

					// Skip if there are other references to this task.  This avoids the potential problem of the task being
					// finally destroyed when a worker thread is complete, and so the destruction would happen on the worker thread which
					// could be overlapping with GC
					const bool bHandleUnique = TaskPtrHandle->IsUnique();

					const bool bReadyForRemoval = bHandleValid && bHandleUnique && (*TaskPtrHandle)->CanRemove();

					if (!bHandleValid || bReadyForRemoval)
					{
						TasksToRemove.Add(*TaskIt);
						TaskIt.RemoveCurrentSwap();
					}
				}
				else
				{
					TaskIt.RemoveCurrentSwap();
				}
			}

			// remove tasks that can be erased
			for (FNiagaraCompilationTaskHandle TaskToRemove : TasksToRemove)
			{
				ensure(!QueuedRequests.Contains(TaskToRemove));
				ensure(!QueuedPriorityRequests.Contains(TaskToRemove));
				SystemRequestMap.Remove(TaskToRemove);
			}
		}
	}

	// queue up as many tasks as we can
	while (ConditionalLaunchTask())
	{
		// just keep launching tasks until we run out of room
	}
}

FNiagaraCompilationTaskHandle FNiagaraSystemCompilingManager::AddSystem(UNiagaraSystem* System, FCompileOptions CompileOptions)
{
	check(IsInGameThread());

	struct FCompilableScriptInfo
	{
		FCompilableScriptInfo(UNiagaraScript* InScript, bool bForced, int32 InEmitterIndex, bool InGpuEmitter, const ITargetPlatform* InTargetPlatform, bool& bHasCompilation)
			: Script(InScript)
			, EmitterIndex(InEmitterIndex)
		{
			const bool bIsValidScriptTarget = Script
				&& Script->IsCompilable();
			// when we successfully get rid of the CPU side scripts (particle spawn/update) for GPU emitters we can reinstate this check
			//	&& InGpuEmitter == Script->IsGPUScript();

			if (!bIsValidScriptTarget)
			{
				return;
			}

			Script->ComputeVMCompilationId(CompileId, FGuid(), InTargetPlatform);
			bRequiresCompilation = !CompileId.IsValid() || CompileId != Script->GetVMExecutableDataCompilationId();

			bHasCompilation = bHasCompilation || bRequiresCompilation;
		}

		void UpdateComputeShaders(bool InGpuEmitter, FNiagaraShaderType* ShaderType, const ITargetPlatform* TargetPlatform, TConstArrayView<FPlatformFeatureLevelPair> FeatureLevels, bool& bHasCompilation)
		{
			// check if the GPU shaders need compilation
			if (UNiagaraScript::AreGpuScriptsCompiledBySystem() && InGpuEmitter && Script->IsGPUScript())
			{
				ShaderRequests.Reserve(FeatureLevels.Num());

				for (const FPlatformFeatureLevelPair& PlatformFeatureLevel : FeatureLevels)
				{
					const bool bScriptIsMissingOrDirty = true;

					const FNiagaraShaderMapId ShaderMapId = NiagaraSystemCompilingManagerImpl::BuildShaderMapId(
						ShaderType,
						TargetPlatform,
						PlatformFeatureLevel.Key,
						PlatformFeatureLevel.Value,
						CompileId);

					if (bRequiresCompilation || !Script->IsShaderMapCached(TargetPlatform, ShaderMapId))
					{
						if (Script->ShouldCompile(PlatformFeatureLevel.Key))
						{
							FNiagaraSystemCompilationTask::FShaderCompileRequest& Request = ShaderRequests.AddDefaulted_GetRef();
							Request.ShaderMapId = ShaderMapId;
							Request.ShaderPlatform = PlatformFeatureLevel.Key;
						}
					}
				}

				// for GPU scripts we only need to worry about compilation if we actually have some shaders that are required.  So we
				// override bRequiresCompilation based on that so platforms that exclude all shaders will not generate a compile request
				bRequiresCompilation = !ShaderRequests.IsEmpty();
			}

			bHasCompilation = bHasCompilation || bRequiresCompilation;
		}

		FNiagaraVMExecutableDataId CompileId;
		TArray<FNiagaraSystemCompilationTask::FShaderCompileRequest> ShaderRequests;
		UNiagaraScript* Script;
		int32 EmitterIndex = INDEX_NONE;
		bool bRequiresCompilation = false;
	};

	// before we evaluate the system and it's scripts we need to do a quick validation check on the NiagaraEmitterNodes.  This is done in the original
	// compilation mode during PrecompileDuplicate, and while not strictly part of the compilation mode we need to be sure to correct any emitters that
	// are incorrectly disabled.  There's likely a bug somewhere else that is resulting in some nodes sometimes getting stuck in the disabled mode, but
	// this is the best way we have to clean that up for now.
	NiagaraSystemCompilingManagerImpl::SyncEmitterEnabledState(System);

	TArray<FPlatformFeatureLevelPair> FeatureLevels;
	FindOrAddFeatureLevels(CompileOptions, FeatureLevels);

	// Hosts that skip FEngineLoop::PreInit (Fuel without rendering) never commit shader types
	if (!NiagaraShaderType)
	{
		ensure(!FShaderTypeRegistration::AreShaderTypesInitialized());
		UE_LOGF(LogNiagaraEditor, Log, "Skipping compile of Niagara system %ls: shader types aren't initialized in this process yet; it will compile once rendering is available.", *System->GetPathName());
		return INDEX_NONE;
	}

	TArray<UNiagaraScript*> AllScripts;
	TArray<FCompilableScriptInfo> ScriptsToCompile;
	bool bHasScriptToCompile = false;

	// ensure that all necessary graphs have been digested
	for (UNiagaraScript* SystemScript : { System->GetSystemSpawnScript(), System->GetSystemUpdateScript() })
	{
		AllScripts.Add(SystemScript);
		ScriptsToCompile.Emplace(SystemScript, CompileOptions.bForced, INDEX_NONE /*EmitterIndex*/, false /*InGpuEmitter*/, CompileOptions.TargetPlatform, bHasScriptToCompile);
	}

	const TArray<FNiagaraEmitterHandle>& EmitterHandles = System->GetEmitterHandles();
	const int32 EmitterCount = EmitterHandles.Num();
	for (int32 EmitterIt = 0; EmitterIt < EmitterCount; ++EmitterIt)
	{
		const FNiagaraEmitterHandle& Handle = EmitterHandles[EmitterIt];
		if (!Handle.GetIsEnabled())
		{
			continue;
		}

		if (CompileOptions.TargetPlatform)
		{
			if (const UNiagaraEmitter* Emitter = Handle.GetInstance().Emitter)
			{
				if (!Emitter->NeedsLoadForTargetPlatform(CompileOptions.TargetPlatform))
				{
					continue;
				}
			}
		}

		if (const FVersionedNiagaraEmitterData* EmitterData = Handle.GetEmitterData())
		{
			constexpr bool bCompilableOnly = false; // we want to include emitter scripts for parameter store processing
			constexpr bool bEnabledOnly = true; // skip disabled stages

			TArray<UNiagaraScript*> EmitterScripts;
			EmitterData->GetScripts(EmitterScripts, bCompilableOnly, bEnabledOnly);

			const bool bGpuEmitter = EmitterData->SimTarget == ENiagaraSimTarget::GPUComputeSim;
			for (UNiagaraScript* EmitterScript : EmitterScripts)
			{
				AllScripts.Add(EmitterScript);
				FCompilableScriptInfo& ScriptToCompile = ScriptsToCompile.Emplace_GetRef(EmitterScript, CompileOptions.bForced, EmitterIt, bGpuEmitter, CompileOptions.TargetPlatform, bHasScriptToCompile);
				ScriptToCompile.UpdateComputeShaders(bGpuEmitter, NiagaraShaderType, CompileOptions.TargetPlatform, FeatureLevels, bHasScriptToCompile);
			}
		}
	}

	if (!bHasScriptToCompile)
	{
		return INDEX_NONE;
	}

	FNiagaraCompilationTaskHandle RequestHandle = NextTaskHandle++;

	{
		COOK_STAT(auto Timer = NiagaraSystemCookStats::UsageStats.TimeSyncWork(); Timer.TrackCyclesOnly(););


		// do we really need to care about wrapping?
		if (RequestHandle == INDEX_NONE)
		{
			RequestHandle = NextTaskHandle++;
		}

		FTaskPtr CompilationTask;

		{
			FWriteScopeLock WriteLock(QueueLock);

			QueuedRequests.Add(RequestHandle);
			CompilationTask = SystemRequestMap.Add(
				RequestHandle,
				MakeShared<FNiagaraSystemCompilationTask, ESPMode::ThreadSafe>(RequestHandle, System, CompileOptions.RIParamMode));
		}

		CompilationTask->PrepareStartTime = FPlatformTime::Seconds();

		// we're going to have to compile something so let's digest all the collections and build our compilation task
		{
			// Only the resolved collections are inputs; UNiagaraScript and UNiagaraSystem declare them in OnCookEvent.
			UE_COOK_DISABLE_PACKAGE_ACCESS_TRACKING_SCOPED();
			CompilationTask->DigestParameterCollections(CompileOptions.ParameterCollections);
		}
		CompilationTask->DigestShaderInfo(CompileOptions.TargetPlatform, NiagaraShaderType); // must precede DigestSystemInfo so TargetPlatform is set for emitter platform filtering
		CompilationTask->DigestSystemInfo();

		CompilationTask->bForced = CompileOptions.bForced;

		for (const FCompilableScriptInfo& ScriptToCompile : ScriptsToCompile)
		{
			CompilationTask->AddScript(ScriptToCompile.EmitterIndex, ScriptToCompile.Script, ScriptToCompile.CompileId, ScriptToCompile.bRequiresCompilation, ScriptToCompile.ShaderRequests);
		}

		// the parameters have to be applied to the scripts on the game thread, and we want them in place at the same point in the
		// sequence as the game thread mode puts them, so this is done here rather than as part of the task graph in BeginTasks
		if (CompilationTask->RIParamMode == ENiagaraCompileRIParamMode::WorkerThread_Synchronous)
		{
			CompilationTask->BuildAndApplyRapidIterationParameters();
		}
		CompilationTask->CaptureSourceCompileIds();

		NiagaraSystemCompilingManagerImpl::EnsureGlobalsInitialized(*CompilationTask);

		CompilationTask->QueueStartTime = FPlatformTime::Seconds();
	}

	ConditionalLaunchTask();

	return RequestHandle;
}

FNiagaraCompilationTaskHandle FNiagaraSystemCompilingManager::AddScript(UNiagaraScript* Script, const FGuid& ScriptVersion, FCompileOptions CompileOptions)
{
	check(IsInGameThread());

	const UNiagaraScriptSource* ScriptSource = Script ? Cast<UNiagaraScriptSource>(Script->GetSource(ScriptVersion)) : nullptr;
	if (!Script || !Script->IsCompilable() || !Script->GetScriptData(ScriptVersion) || !ScriptSource || !ScriptSource->NodeGraph)
	{
		return INDEX_NONE;
	}

	// initializes NiagaraShaderType, which the VM compiler is handed
	TArray<FPlatformFeatureLevelPair> FeatureLevels;
	FindOrAddFeatureLevels(CompileOptions, FeatureLevels);

	if (!NiagaraShaderType)
	{
		ensure(!FShaderTypeRegistration::AreShaderTypesInitialized());
		UE_LOGF(LogNiagaraEditor, Log, "Skipping compile of Niagara script %ls: shader types aren't initialized in this process yet; it will compile once rendering is available.", *Script->GetPathName());
		return INDEX_NONE;
	}

	// the caller has already decided that the script needs compiling (UNiagaraScript::RequestCompile)
	FNiagaraVMExecutableDataId CompileId;
	Script->ComputeVMCompilationId(CompileId, ScriptVersion, CompileOptions.TargetPlatform);
	constexpr bool bRequiresCompilation = true;

	FNiagaraCompilationTaskHandle RequestHandle = NextTaskHandle++;
	if (RequestHandle == INDEX_NONE)
	{
		RequestHandle = NextTaskHandle++;
	}

	{
		COOK_STAT(auto Timer = NiagaraSystemCookStats::UsageStats.TimeSyncWork(); Timer.TrackCyclesOnly(););

		FTaskPtr CompilationTask;

		{
			FWriteScopeLock WriteLock(QueueLock);

			QueuedPriorityRequests.Add(RequestHandle);
			CompilationTask = SystemRequestMap.Add(
				RequestHandle,
				MakeShared<FNiagaraSystemCompilationTask, ESPMode::ThreadSafe>(RequestHandle, Script, ScriptVersion));
		}

		CompilationTask->PrepareStartTime = FPlatformTime::Seconds();

		{
			UE_COOK_DISABLE_PACKAGE_ACCESS_TRACKING_SCOPED();
			CompilationTask->DigestParameterCollections(CompileOptions.ParameterCollections);
		}
		CompilationTask->DigestShaderInfo(CompileOptions.TargetPlatform, NiagaraShaderType);
		CompilationTask->DigestScriptInfo();

		CompilationTask->bForced = CompileOptions.bForced;
		CompilationTask->bSkipDataCacheGet = CompileOptions.bForced;

		CompilationTask->AddScript(INDEX_NONE, Script, CompileId, bRequiresCompilation, {});
		CompilationTask->CaptureSourceCompileIds();

		NiagaraSystemCompilingManagerImpl::EnsureGlobalsInitialized(*CompilationTask);

		CompilationTask->QueueStartTime = FPlatformTime::Seconds();
	}

	ConditionalLaunchTask();

	return RequestHandle;
}

bool FNiagaraSystemCompilingManager::PollSystemCompile(FNiagaraCompilationTaskHandle TaskHandle, bool bPeek, bool bWait, FNiagaraSystemAsyncCompileResults& Results)
{
	FTaskPtr TaskPtr;

	{
		FReadScopeLock ReadLock(QueueLock);

		TaskPtr = SystemRequestMap.FindRef(TaskHandle);
	}

	if (TaskPtr.IsValid())
	{
		if (bWait)
		{
			COOK_STAT(auto Timer = NiagaraSystemCookStats::UsageStats.TimeAsyncWait(); Timer.TrackCyclesOnly(););

			TaskPtr->WaitTillCompileCompletion();
		}

		if (TaskPtr->Poll(Results))
		{
			if (!bPeek)
			{
				TaskPtr->ResultsRetrieved = true;
			}

			return true;
		}
	}

	return false;
}

void FNiagaraSystemCompilingManager::AbortSystemCompile(FNiagaraCompilationTaskHandle TaskHandle)
{
	FTaskPtr TaskPtr;

	{
		FReadScopeLock ReadLock(QueueLock);

		TaskPtr = SystemRequestMap.FindRef(TaskHandle);
	}

	if (TaskPtr.IsValid())
	{
		TaskPtr->Abort();
	}
}

void FNiagaraSystemCompilingManager::AbortAllSystemCompiles()
{
	TArray<FTaskPtr> TasksToAbort;

	{
		FReadScopeLock ReadLock(QueueLock);

		SystemRequestMap.GenerateValueArray(TasksToAbort);
	}

	for (const FTaskPtr& TaskPtr : TasksToAbort)
	{
		if (TaskPtr.IsValid())
		{
			TaskPtr->Abort();
		}
	}

	const FTimespan WaitTimeout = FTimespan::FromMilliseconds(10.0);
	for (const FTaskPtr& TaskPtr : TasksToAbort)
	{
		if (TaskPtr.IsValid())
		{
			while (!TaskPtr->WaitForWorkerTasks(WaitTimeout))
			{
				ProcessGameThreadFunctions();
			}
		}
	}
}

void FNiagaraSystemCompilingManager::WaitForAbortedCompileWorkers()
{
	TArray<FTaskPtr> AbortedTasks;

	{
		FReadScopeLock ReadLock(QueueLock);

		for (const TPair<FNiagaraCompilationTaskHandle, FTaskPtr>& Request : SystemRequestMap)
		{
			if (Request.Value.IsValid() && Request.Value->IsAborting())
			{
				AbortedTasks.Add(Request.Value);
			}
		}
	}

	const FTimespan WaitTimeout = FTimespan::FromMilliseconds(10.0);
	const double StartTime = FPlatformTime::Seconds();
	for (const FTaskPtr& TaskPtr : AbortedTasks)
	{
		while (!TaskPtr->WaitForWorkerTasks(WaitTimeout))
		{
			ProcessGameThreadFunctions();
			if (GNiagaraCompilationTypeChangeWaitLimit > 0.0f && FPlatformTime::Seconds() - StartTime >= GNiagaraCompilationTypeChangeWaitLimit)
			{
				UE_LOGF(LogNiagaraEditor, Warning, "Stopped waiting for aborted Niagara compiles after %.0f seconds (fx.Niagara.Compilation.TypeChangeWaitLimit); %ls may still be reading a type that is about to change.",
					GNiagaraCompilationTypeChangeWaitLimit, *TaskPtr->GetDescription());
				return;
			}
		}
	}
}

bool FNiagaraSystemCompilingManager::HasFinishedCompiles() const
{
	FReadScopeLock ReadLock(QueueLock);

	for (const TPair<FNiagaraCompilationTaskHandle, FTaskPtr>& Request : SystemRequestMap)
	{
		if (Request.Value.IsValid() && (Request.Value->IsAborting() || Request.Value->ResultsRetrieved))
		{
			return true;
		}
	}
	return false;
}

bool FNiagaraSystemCompilingManager::HasAnyCompiles() const
{
	FReadScopeLock ReadLock(QueueLock);
	return !SystemRequestMap.IsEmpty();
}

void FNiagaraSystemCompilingManager::RemoveFinishedCompiles()
{
	const double StartTime = FPlatformTime::Seconds();
	while (HasFinishedCompiles())
	{
		// The manager only removes a task once nothing else holds it, so this holds none between passes
		AdvanceAsyncTasks();
		if (HasFinishedCompiles())
		{
			if (GNiagaraCompilationTypeChangeWaitLimit > 0.0f && FPlatformTime::Seconds() - StartTime >= GNiagaraCompilationTypeChangeWaitLimit)
			{
				UE_LOGF(LogNiagaraEditor, Warning, "Stopped waiting for finished Niagara compiles to release their types after %.0f seconds (fx.Niagara.Compilation.TypeChangeWaitLimit); an unloading plugin may be reported as leaked.",
					GNiagaraCompilationTypeChangeWaitLimit);
				return;
			}
			FPlatformProcess::Sleep(0.001f);
		}
	}
}

void FNiagaraSystemCompilingManager::AdvanceAsyncTasks()
{
	GShaderCompilingManager->ProcessAsyncResults(true /*TimeSlice*/, false /*BlockOnGlobalShaderCompletion*/);
	ProcessAsyncTasks(true /*bLimitExecutionTime*/);
}

void FNiagaraSystemCompilingManager::QueueGameThreadFunction(FGameThreadFunction GameThreadTask)
{
	FWriteScopeLock Write(GameThreadFunctionLock);

	GameThreadFunctions.Add(GameThreadTask);
}

bool FNiagaraSystemCompilingManager::ConditionalLaunchTask()
{
	bool bHasPriorityRequest = false;
	{
		FReadScopeLock Read(QueueLock);
		bHasPriorityRequest = !QueuedPriorityRequests.IsEmpty();
	}

	if (bHasPriorityRequest)
	{
		FWriteScopeLock Write(QueueLock);

		if (!QueuedPriorityRequests.IsEmpty())
		{
			const FNiagaraCompilationTaskHandle TaskHandle = QueuedPriorityRequests[0];
			QueuedPriorityRequests.RemoveAt(0);

			if (FTaskPtr CompileTask = SystemRequestMap.FindRef(TaskHandle))
			{
				CompileTask->LaunchStartTime = FPlatformTime::Seconds();
				CompileTask->BeginTasks();
				ActiveTasks.Add(TaskHandle);
			}

			// keep the caller's launch loop going whether or not the request was still mapped
			return true;
		}
	}

	{
		FReadScopeLock Read(QueueLock);

		const int32 ActiveRequestCount = ActiveTasks.Num();
		const int32 QueuedRequestCount = QueuedRequests.Num();

		if (QueuedRequestCount == 0)
		{
			return false;
		}
		else if (ActiveRequestCount >= GNiagaraCompilationMaxActiveTaskCount)
		{
			PeakPendingTaskCount = FMath::Max(PeakPendingTaskCount, QueuedRequestCount);

			if (PeakPendingTaskCount > PeakReportedPendingTaskCount)
			{
				constexpr double MinTimeBetweenReports = 5.0;
				const double CurrentTime = FPlatformTime::Seconds();
				if (CurrentTime - LastTaskCountReportTime >= MinTimeBetweenReports)
				{
					PeakReportedPendingTaskCount = PeakPendingTaskCount;
					LastTaskCountReportTime = CurrentTime;

					UE_LOGF(LogNiagaraEditor, Display, "Wanted to launch a task, but there's already %d active tasks - keeping %d requests queued. Consider increasing fx.Niagara.Compilation.MaxActiveTaskCount which is currently %d",
						ActiveRequestCount, PeakPendingTaskCount, GNiagaraCompilationMaxActiveTaskCount);
				}
			}
			return false;
		}
	}

	{
		FWriteScopeLock Write(QueueLock);

		if (!QueuedRequests.IsEmpty() && ActiveTasks.Num() < GNiagaraCompilationMaxActiveTaskCount)
		{
			FNiagaraCompilationTaskHandle TaskHandle = QueuedRequests[0];
			QueuedRequests.RemoveAt(0);

			FTaskPtr CompileTask = SystemRequestMap.FindRef(TaskHandle);
			if (CompileTask.IsValid())
			{
				CompileTask->LaunchStartTime = FPlatformTime::Seconds();
				CompileTask->BeginTasks();
				ActiveTasks.Add(TaskHandle);

				return true;
			}
		}
	}

	return false;
}

void FNiagaraSystemCompilingManager::FindOrAddFeatureLevels(const FCompileOptions& CompileOptions, TArray<FPlatformFeatureLevelPair>& FeatureLevels)
{
	if (NiagaraShaderType == nullptr)
	{
		NiagaraShaderType = NiagaraSystemCompilingManagerImpl::GetNiagaraShaderType();
	}

	if (NiagaraShaderType)
	{
		if (CompileOptions.TargetPlatform)
		{
			TArray<FPlatformFeatureLevelPair>* CachedFeatureLevels = PlatformFeatureLevels.Find(CompileOptions.TargetPlatform);
			if (!CachedFeatureLevels)
			{
				CachedFeatureLevels = &PlatformFeatureLevels.Add(CompileOptions.TargetPlatform);

				TArray<FName> DesiredShaderFormats;
				CompileOptions.TargetPlatform->GetAllTargetedShaderFormats(DesiredShaderFormats);
				for (const FName& ShaderFormat : DesiredShaderFormats)
				{
					const EShaderPlatform ShaderPlatform = ShaderFormatToLegacyShaderPlatform(ShaderFormat);
					ERHIFeatureLevel::Type TargetFeatureLevel = GetMaxSupportedFeatureLevel(ShaderPlatform);

					if (NiagaraShaderType->ShouldCompilePermutation(FShaderPermutationParameters(ShaderPlatform)))
					{
						CachedFeatureLevels->AddUnique(MakeTuple(ShaderPlatform, TargetFeatureLevel));
					}
				}
			}

			FeatureLevels = *CachedFeatureLevels;
		}
		else
		{
			// if no target platform has been supplied then we just use the current preview feature level
			FeatureLevels.Add(MakeTuple(CompileOptions.PreviewShaderPlatform, CompileOptions.PreviewFeatureLevel));
		}
	}
}

FNiagaraCompilationTaskHandle FNiagaraEditorModule::RequestCompileSystem(UNiagaraSystem* System, bool bForced, const ITargetPlatform* TargetPlatform)
{
	FNiagaraSystemCompilingManager::FCompileOptions CompileOptions;
	CompileOptions.bForced = bForced;
	CompileOptions.TargetPlatform = TargetPlatform;

	CompileOptions.PreviewFeatureLevel = UNiagaraScript::GetPreviewFeatureLevel();
	CompileOptions.PreviewShaderPlatform = GShaderPlatformForFeatureLevel[CompileOptions.PreviewFeatureLevel];
	CompileOptions.RIParamMode = NiagaraSystemCompilingManagerImpl::GetRIParamMode(System);

	ParameterCollectionAssetCache.RefreshCache(!FUObjectThreadContext::Get().IsRoutingPostLoad /*bAllowLoading*/);
	const TArray<TWeakObjectPtr<UNiagaraParameterCollection>>& Collections = ParameterCollectionAssetCache.Get();
	CompileOptions.ParameterCollections = ParameterCollectionAssetCache.Get();

	return FNiagaraSystemCompilingManager::Get().AddSystem(System, CompileOptions);
}

FNiagaraCompilationTaskHandle FNiagaraEditorModule::RequestCompileScript(UNiagaraScript* Script, const FGuid& ScriptVersion, bool bForced)
{
	FNiagaraSystemCompilingManager::FCompileOptions CompileOptions;
	CompileOptions.bForced = bForced;
	CompileOptions.PreviewFeatureLevel = UNiagaraScript::GetPreviewFeatureLevel();
	CompileOptions.PreviewShaderPlatform = GShaderPlatformForFeatureLevel[CompileOptions.PreviewFeatureLevel];

	ParameterCollectionAssetCache.RefreshCache(!FUObjectThreadContext::Get().IsRoutingPostLoad /*bAllowLoading*/);
	CompileOptions.ParameterCollections = ParameterCollectionAssetCache.Get();

	return FNiagaraSystemCompilingManager::Get().AddScript(Script, ScriptVersion, CompileOptions);
}

bool FNiagaraEditorModule::PollSystemCompile(FNiagaraCompilationTaskHandle TaskHandle, FNiagaraSystemAsyncCompileResults& Results, bool bWait, bool bPeek)
{
	return FNiagaraSystemCompilingManager::Get().PollSystemCompile(TaskHandle, bPeek, bWait, Results);
}

void FNiagaraEditorModule::AbortSystemCompile(FNiagaraCompilationTaskHandle TaskHandle)
{
	return FNiagaraSystemCompilingManager::Get().AbortSystemCompile(TaskHandle);
}

#undef LOCTEXT_NAMESPACE