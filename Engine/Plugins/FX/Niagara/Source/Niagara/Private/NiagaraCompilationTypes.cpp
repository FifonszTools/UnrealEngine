// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "NiagaraCompilationTypes.h"

#include "Misc/CoreMisc.h"
#include "Modules/ModuleManager.h"
#include "NiagaraAsyncCompile.h"
#include "NiagaraModule.h"
#include "NiagaraScriptSourceBase.h"
#include "NiagaraSettings.h"
#include "NiagaraSystem.h"
#include "HAL/FileManager.h"
#include "ShaderCompilerCore.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(NiagaraCompilationTypes)

#define LOCTEXT_NAMESPACE "NiagaraSystem"

#if WITH_EDITORONLY_DATA

static bool GNiagaraCompileDumpTimings = false;
static FAutoConsoleVariableRef CVarNiagaraCompileDumpTimings(
	TEXT("fx.Niagara.CompileDumpTimings"),
	GNiagaraCompileDumpTimings,
	TEXT("If enabled a file containing compile metrics for the different compiled scripts will be dumped to the log folder"),
	ECVF_ReadOnly
);

static int32 GNiagaraUseVVMDXC = 0;
static FAutoConsoleVariableRef CVarNiagaraUseVVMDXC(
	TEXT("fx.Niagara.Compiler.UseVVMDXC"),
	GNiagaraUseVVMDXC,
	TEXT("Override VectorVM compiler path:\n")
	TEXT("  0 = use project setting (NiagaraSettings.bUseVVMDXC, default)\n")
	TEXT("  1 = force VVM_DXC (DXC / SPIR-V)\n")
	TEXT("  -1 = force VVM_1_0 (HLSLcc)\n"),
	ECVF_Default
);

const FName NiagaraCompilation::VMFormatHLSLcc = TEXT("VVM_1_0");
const FName NiagaraCompilation::VMFormatDXC    = TEXT("VVM_DXC");

bool NiagaraCompilation::UseVVMDXCPath()
{
	// Explicit CVar override: 1 = DXC, -1 = HLSLcc, 0 = use project setting
	if (GNiagaraUseVVMDXC != 0)
	{
		return GNiagaraUseVVMDXC > 0;
	}
	if (const UNiagaraSettings* Settings = GetDefault<UNiagaraSettings>())
	{
		return Settings->bUseVVMDXC;
	}
	return true;
}

FName NiagaraCompilation::GetVMShaderFormatName()
{
	return UseVVMDXCPath() ? VMFormatDXC : VMFormatHLSLcc;
}


class FNiagaraActiveCompilationAsyncTask : public FNiagaraActiveCompilation
{
public:
	virtual void AddReferencedObjects(FReferenceCollector& Collector) override
	{
	}
	virtual FString GetReferencerName() const override
	{
		return TEXT("FNiagaraActiveCompilationAsyncTask");
	}

	virtual bool Launch(const FNiagaraCompilationOptions& Options) override
	{
		TaskStartTime = FPlatformTime::Seconds();
		bForced = Options.bForced;
		TargetPlatform = Options.TargetPlatform;

		INiagaraModule& NiagaraModule = FModuleManager::GetModuleChecked<INiagaraModule>("Niagara");

		CompileRequestHandle = NiagaraModule.RequestCompileSystem(Options.System, bForced, Options.TargetPlatform);

		return CompileRequestHandle != INDEX_NONE;
	}

	virtual void Abort() override
	{
		INiagaraModule& NiagaraModule = FModuleManager::Get().LoadModuleChecked<INiagaraModule>(TEXT("Niagara"));
		NiagaraModule.AbortSystemCompile(CompileRequestHandle);

		bShouldApply = false;
	}

	virtual bool ValidateConsistentResults(const FNiagaraQueryCompilationOptions& Options) const override
	{
		const UNiagaraScript* SystemSpawnScript = Options.System->GetSystemSpawnScript();
		const UNiagaraScript* SystemUpdateScript = Options.System->GetSystemUpdateScript();

		// for now the only thing we're concerned about is if we've got results for SystemSpawn and SystemUpdate scripts
		// then we need to make sure that they agree in terms of the dataset attributes
		const FNiagaraScriptAsyncCompileData* SpawnScriptRequest = CompileResults.CompileResultMap.Find(SystemSpawnScript);
		const FNiagaraScriptAsyncCompileData* UpdateScriptRequest = CompileResults.CompileResultMap.Find(SystemUpdateScript);

		const bool SpawnScriptValid = SpawnScriptRequest
			&& SpawnScriptRequest->ExeData.IsValid()
			&& SpawnScriptRequest->ExeData->LastCompileStatus != ENiagaraScriptCompileStatus::NCS_Error;

		const bool UpdateScriptValid = UpdateScriptRequest
			&& UpdateScriptRequest->ExeData.IsValid()
			&& UpdateScriptRequest->ExeData->LastCompileStatus != ENiagaraScriptCompileStatus::NCS_Error;

		if (SpawnScriptValid && UpdateScriptValid)
		{
			if (SpawnScriptRequest->ExeData->Attributes != UpdateScriptRequest->ExeData->Attributes)
			{
				// if we had requested a full rebuild, then we've got a case where the generated scripts are not compatible.  This indicates
				// a significant issue where we're allowing graphs to generate invalid collections of scripts.  One known example is using
				// the Script.Context static switch that isn't fully processed in all scripts, leading to attributes differing between the
				// SystemSpawnScript and the SystemUpdateScript
				if (bForced)
				{
					FString MissingAttributes;
					FString AdditionalAttributes;

					for (const auto& SpawnAttrib : SpawnScriptRequest->ExeData->Attributes)
					{
						if (!UpdateScriptRequest->ExeData->Attributes.Contains(SpawnAttrib))
						{
							MissingAttributes.Appendf(TEXT("%s%s"), MissingAttributes.Len() ? TEXT(", ") : TEXT(""), *SpawnAttrib.GetName().ToString());
						}
					}

					for (const auto& UpdateAttrib : UpdateScriptRequest->ExeData->Attributes)
					{
						if (!SpawnScriptRequest->ExeData->Attributes.Contains(UpdateAttrib))
						{
							AdditionalAttributes.Appendf(TEXT("%s%s"), AdditionalAttributes.Len() ? TEXT(", ") : TEXT(""), *UpdateAttrib.GetName().ToString());
						}
					}

					FNiagaraCompileEvent AttributeMismatchEvent(
						ENiagaraCompileEventSeverity::Error,
						FText::Format(LOCTEXT("SystemScriptAttributeMismatchError", "System Spawn/Update scripts have attributes which don't match!\n\tMissing update attributes: {0}\n\tAdditional update attributes: {1}"),
							FText::FromString(MissingAttributes),
							FText::FromString(AdditionalAttributes))
						.ToString());

					SpawnScriptRequest->ExeData->LastCompileStatus = ENiagaraScriptCompileStatus::NCS_Error;
					SpawnScriptRequest->ExeData->LastCompileEvents.Add(AttributeMismatchEvent);
				}
				else
				{
					UE_LOGF(LogNiagara, Log, "Failed to generate consistent results for System spawn and update scripts for system %ls.", *Options.System->GetFullName());
				}

				return false;
			}
		}

		return true;
	}

	virtual bool QueryCompileComplete(const FNiagaraQueryCompilationOptions& Options) override
	{
		if (CompileRequestHandle == INDEX_NONE)
		{
			return true;
		}

		check(IsInGameThread());
		INiagaraModule& NiagaraModule = FModuleManager::Get().LoadModuleChecked<INiagaraModule>(TEXT("Niagara"));

		constexpr bool bPeek = false;
		if (NiagaraModule.PollSystemCompile(CompileRequestHandle, CompileResults, Options.bWait, bPeek))
		{
			CompileRequestHandle = INDEX_NONE;
			return true;
		}
		return false;
	}

	virtual void Apply(const FNiagaraQueryCompilationOptions& Options) override
	{
		// we need to do this apply in multiple passes.  Because the script's VMCompilationId has dependencies
		// on the rapid iteration parameters of all the related scripts then we need to be sure to update the
		// RI parameters with the data that we've collected before we actually try to set the results.
		// Some additional caveats with this path:
		// -our digested graph will not include disabled modules which means that their inputs, which could
		//	resolve to rapid iteration parameters, and so we'll be missing those in our list.  We can't remove
		//	parameters just because things are disabled because the editor will forget the settings.
		constexpr bool bAllowParameterRemoval = false;

		auto GetValidTargetScript = [](UNiagaraScript* Script) -> UNiagaraScript*
		{
			return ::IsValid(Script) ? Script : nullptr;
		};

		// Compared before the rapid iteration parameters below move the id.
		// A script edited after the request keeps its requested id, so it stays out of sync and recompiles, instead of taking the live id and reading as up to date without the edit.
		TSet<const UNiagaraScript*> ScriptsEditedDuringCompile;
		for (FNiagaraSystemAsyncCompileResults::FCompileResultMap::TConstIterator ResultIt(CompileResults.CompileResultMap); ResultIt; ++ResultIt)
		{
			if (const UNiagaraScript* TargetScript = GetValidTargetScript(ResultIt->Key))
			{
				FNiagaraVMExecutableDataId CurrentCompileId;
				TargetScript->ComputeVMCompilationId(CurrentCompileId, FGuid(), TargetPlatform);
				if (CurrentCompileId != ResultIt->Value.SourceCompileId)
				{
					ScriptsEditedDuringCompile.Add(TargetScript);
				}
			}
		}

		for (FNiagaraSystemAsyncCompileResults::FCompileResultMap::TConstIterator ResultIt(CompileResults.CompileResultMap); ResultIt; ++ResultIt)
		{
			const FNiagaraScriptAsyncCompileData& ScriptCompileData = ResultIt->Value;

			if (UNiagaraScript* TargetScript = GetValidTargetScript(ResultIt->Key))
			{
				TargetScript->ApplyRapidIterationParameters(ScriptCompileData.RapidIterationParameters, bAllowParameterRemoval);
			}
		}

		// Now that the above code says they are all complete, go ahead and resolve them all at once.
		for (FNiagaraSystemAsyncCompileResults::FCompileResultMap::TConstIterator ResultIt(CompileResults.CompileResultMap);
			ResultIt;
			++ResultIt)
		{
			if (UNiagaraScript* TargetScript = GetValidTargetScript(ResultIt->Key))
			{
				const FNiagaraScriptAsyncCompileData& ScriptCompileData = ResultIt->Value;

				if (ScriptCompileData.ExeData.IsValid())
				{
					FNiagaraVMExecutableDataId UpdatedCompileId = ScriptCompileData.SourceCompileId;
					if (!ScriptsEditedDuringCompile.Contains(TargetScript))
					{
						// because our compilation process includes the generation of rapid iteration parameters and static
						// variables we need to generate the ExecutableDataId
						// if we dirtied any RI parameters then we need to regenerate our CompilationId
						TargetScript->ComputeVMCompilationId(UpdatedCompileId, FGuid(), nullptr);
					}

					TMap<FName, UNiagaraDataInterface*> ObjectNameMap;

					// The original implementation would generate DI references from the compilation data (unless things were pulled from
					// the DDC).  We will always pull the data from the target scripts so that we can avoid any weird caching issues with
					// our digested graphs, but it also should ensure more consistent behavior (the compilation should only depend on the
					// aspects of DI that impact compilation, other changes that could have been made by the user shouldn't be erased
					// when the compilation results are applied.
					if (const UNiagaraScriptSourceBase* ScriptSource = TargetScript->GetLatestSource())
					{
						ObjectNameMap = ScriptSource->ComputeObjectNameMap(Options.System, TargetScript->GetUsage(), TargetScript->GetUsageId(), ScriptCompileData.UniqueEmitterName);
					}

					constexpr bool bApplyRapidIterationParameters = false;
					TargetScript->SetVMCompilationResults(
						UpdatedCompileId,
						*ScriptCompileData.ExeData,
						ScriptCompileData.UniqueEmitterName,
						ObjectNameMap,
						bApplyRapidIterationParameters);

					if (!ScriptCompileData.CompiledShaders.IsEmpty())
					{
						for (const FNiagaraCompiledShaderInfo& ShaderMapInfo : ScriptCompileData.CompiledShaders)
						{
							TargetScript->SetComputeCompilationResults(
								ShaderMapInfo.TargetPlatform,
								ShaderMapInfo.ShaderPlatform,
								ShaderMapInfo.FeatureLevel,
								ScriptCompileData.ExeData->ShaderScriptParametersMetadata,
								ShaderMapInfo.CompiledShader,
								ShaderMapInfo.CompilationErrors);
						}
					}
				}
			}
		}

		// Synchronize the variables that we actually encountered during precompile so that we can expose them to the end user.
		// Cooks keep the saved store so that the cooked output does not depend on whether the compile came from the cache.
		if (!IsRunningCookCommandlet())
		{
			FNiagaraUserRedirectionParameterStore& ExposedParameters = Options.System->GetExposedParameters();

			for (const FNiagaraVariable& ExposedVariable : CompileResults.ExposedVariables)
			{
				if (!ExposedParameters.FindParameterOffset(ExposedVariable))
				{
					ExposedParameters.AddParameter(ExposedVariable, true, false);
				}
			}
		}
	}

	virtual void ReportResults(const FNiagaraQueryCompilationOptions& Options) const override
	{
		const float ElapsedWallTime = (float)(FPlatformTime::Seconds() - TaskStartTime);

		UE_LOGF(LogNiagara, Log, "Compiling System %ls took %f sec (time since issued).",
			*Options.System->GetFullName(), ElapsedWallTime);

		if (Options.bGenerateTimingsFile)
		{
			FNiagaraSystemCompileMetrics SystemMetrics;
			SystemMetrics.SystemCompileWallTime = ElapsedWallTime;
			SystemMetrics.ScriptMetrics.Reserve(CompileResults.CompileResultMap.Num());

			for (FNiagaraSystemAsyncCompileResults::FCompileResultMap::TConstIterator ResultIt(CompileResults.CompileResultMap);
				ResultIt;
				++ResultIt)
			{
				SystemMetrics.ScriptMetrics.Add(ResultIt.Key(), ResultIt.Value().CompileMetrics);
			}

			WriteTimingsEntry(TEXT("AsyncTask Compilation"), Options, SystemMetrics);
		}
	}

	virtual bool BlocksGarbageCollection() const override
	{
		return false;
	}

	FNiagaraCompilationTaskHandle CompileRequestHandle;
	FNiagaraSystemAsyncCompileResults CompileResults;
	const ITargetPlatform* TargetPlatform = nullptr;
};

#endif // WITH_EDITORONLY_DATA

TUniquePtr<FNiagaraActiveCompilation> FNiagaraActiveCompilation::CreateCompilation()
{
#if WITH_EDITORONLY_DATA
	const ENiagaraCompilationMode CompilationMode = GetDefault<UNiagaraSettings>()->CompilationMode;

	if (CompilationMode == ENiagaraCompilationMode::AsyncTasks)
	{
		return MakeUnique<FNiagaraActiveCompilationAsyncTask>();
	}

	return MakeUnique<FNiagaraActiveCompilationDefault>();
#else // WITH_EDITORONLY_DATA
	return nullptr;
#endif
}

void FNiagaraActiveCompilation::WriteTimingsEntry(const TCHAR* TimingsSource, const FNiagaraQueryCompilationOptions& Options, const FNiagaraSystemCompileMetrics& SystemMetrics) const
{
#if WITH_EDITORONLY_DATA && ALLOW_DEBUG_FILES
	static bool HasWrittenFile = false;
	static FCriticalSection TimingLock;
	static FString TimingFile;

	FScopeLock Lock(&TimingLock);

	uint32 WriteFlags = FILEWRITE_Append;
	if (!HasWrittenFile)
	{
		WriteFlags = FILEWRITE_None;
		HasWrittenFile = true;
		TimingFile = FPaths::ProjectSavedDir() / TEXT("Logs") / TEXT("NiagaraTimings_") + FDateTime::Now().ToString() + TEXT(".log");
	}

	TUniquePtr<FArchive> FileArchive(IFileManager::Get().CreateDebugFileWriter(*TimingFile, WriteFlags));

	const int32 ScriptCount = SystemMetrics.ScriptMetrics.Num();
	TArray<TObjectKey<UNiagaraScript>> SortedScripts;
	SystemMetrics.ScriptMetrics.GenerateKeyArray(SortedScripts);

	SortedScripts.Sort([](const TObjectKey<UNiagaraScript>& LhsScriptKey, const TObjectKey<UNiagaraScript>& RhsScriptKey) -> bool
	{
		return GetNameSafe(LhsScriptKey.ResolveObjectPtr()) < GetNameSafe(RhsScriptKey.ResolveObjectPtr());
	});

	FileArchive->Logf(TEXT("============================================================================"));
	FileArchive->Logf(TEXT("==  Compiling %s using %s"), *Options.System->GetFullName(), TimingsSource);
	FileArchive->Logf(TEXT("============================================================================"));
	FileArchive->Logf(TEXT("== Task count: %d -> %fs for full task"), SortedScripts.Num(), SystemMetrics.SystemCompileWallTime);

	if (!SortedScripts.IsEmpty())
	{
		FileArchive->Logf(TEXT("Script, Task Wall Time, DDC Fetch, Translate, Compile (Wall Time), Compile (Preprocess), Compile (Worker), Byte Code Optimize"));
		for (const TObjectKey<UNiagaraScript> ScriptKey : SortedScripts)
		{
			const FNiagaraScriptCompileMetrics& ScriptMetric = SystemMetrics.ScriptMetrics.FindRef(ScriptKey);

			FileArchive->Logf(TEXT("%s, %f, %f, %f, %f, %f, %f, %f"),
				*GetPathNameSafe(ScriptKey.ResolveObjectPtr()),
				ScriptMetric.TaskWallTime,
				ScriptMetric.DDCFetchTime,
				ScriptMetric.TranslateTime,
				ScriptMetric.CompilerWallTime,
				ScriptMetric.CompilerPreprocessTime,
				ScriptMetric.CompilerWorkerTime,
				ScriptMetric.ByteCodeOptimizeTime);
		}
	}
#endif // WITH_EDITORONLY_DATA
}

FNiagaraQueryCompilationOptions::FNiagaraQueryCompilationOptions()
#if WITH_EDITORONLY_DATA && ALLOW_DEBUG_FILES
	: bGenerateTimingsFile(GNiagaraCompileDumpTimings)
#else
	: bGenerateTimingsFile(false)
#endif
{

}

#undef LOCTEXT_NAMESPACE // NiagaraSystem
