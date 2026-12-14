// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "GlobalShaderMapCompiling.h"

#include "DataDrivenShaderPlatformInfo.h"
#include "GlobalShader.h"
#include "HAL/FileManager.h"
#include "HAL/IConsoleManager.h"
#include "Interfaces/IShaderFormat.h"
#include "Interfaces/ITargetPlatform.h"
#include "Misc/ConfigCacheIni.h"
#include "Misc/Paths.h"
#include "ProfilingDebugging/CookStats.h"
#include "RenderUtils.h"
#include "ShaderCompileJobManager.h"
#include "ShaderCompiler/ShaderCompilerInternal.h"
#include "ShaderCore.h"
#include "ShaderFormatRegistry.h"
#include "GlobalBeginCompileShader.h"
#include "RHI.h"
#include "Logging/StructuredLog.h"
#include "Misc/FileHelper.h"
#include "Misc/MessageDialog.h"
#include "Misc/ScopedSlowTask.h"
#include "ProfilingDebugging/LoadTimeTracker.h"
#include "RenderingThread.h"
#include "ShaderCodeLibrary.h"
#include "ShaderLibrary/IShaderLibraryCookHost.h"
#include "ShaderSerialization.h"
#include "Serialization/ArchiveSavePackageDataBuffer.h"
#include "Serialization/MemoryWriter.h"
#include "Serialization/NameAsStringProxyArchive.h"
#include "ShaderCacheSandbox.h"
#include "ShaderDiagnostics.h"
#include "ShaderGenerationUtil.h"
#if WITH_EDITOR
#include "DerivedDataCache.h"
#include "DerivedDataRequestOwner.h"
#endif

#define LOCTEXT_NAMESPACE "ShaderCompiler"

static TAutoConsoleVariable<bool> CVarAreShaderErrorsFatal(
	TEXT("r.AreShaderErrorsFatal"),
	true,
	TEXT("When enabled, when a the default material or global shaders fail to compile it will issue a Fatal error.  Otherwise just an Error.\n")
	TEXT("Default: true"),
	ECVF_RenderThreadSafe);

static TAutoConsoleVariable<bool> CVarShaderCompilerDumpDDCKeys(
	TEXT("r.ShaderCompiler.DumpDDCKeys"),
	false,
	TEXT("if != 0, DDC keys for each shadermap will be dumped into project's Saved directory (ShaderDDCKeys subdirectory)"),
	ECVF_Default
);

bool AreShaderErrorsFatal()
{
	return CVarAreShaderErrorsFatal.GetValueOnAnyThread();
}

/** Storage for the global shadar map(s) that have been replaced by new one(s), which aren't yet compiled.
 * 
 *	Sometimes a mesh drawing command references a pointer to global SM's memory. To nix these MDCs when we're replacing a global SM, we would just recreate the render state for all the components, but
 *	we may need to access a global shader during such an update, creating a catch 22. So deleting the global SM and updating components is deferred until the new one is compiled. 
 */
FGlobalShaderMap* GGlobalShaderMap_DeferredDeleteCopy[SP_NumPlatforms] = {nullptr};

#if ENABLE_COOK_STATS
namespace GlobalShaderCookStats
{
	FCookStats::FDDCResourceUsageStats UsageStats;
	int32 ShadersCompiled = 0;

	static FCookStatsManager::FAutoRegisterCallback RegisterCookStats([](FCookStatsManager::AddStatFuncRef AddStat)
		{
			UsageStats.LogStats(AddStat, TEXT("GlobalShader.Usage"), TEXT(""));
			AddStat(TEXT("GlobalShader.Misc"), FCookStatsManager::CreateKeyValueArray(
				TEXT("ShadersCompiled"), ShadersCompiled
			));
		});
}
#endif

const FGuid& GetGlobalShaderMapDDCGuid()
{
	static FGuid GlobalShaderMapDDCGuid = FDevSystemGuids::GetSystemGuid(FDevSystemGuids::Get().GLOBALSHADERMAP_DERIVEDDATA_VER);
	return GlobalShaderMapDDCGuid;
}

bool ShouldDumpShaderDDCKeys()
{
	return CVarShaderCompilerDumpDDCKeys.GetValueOnAnyThread();
}

void DumpShaderDDCKeyToFile(const EShaderPlatform InPlatform, bool bWithEditor, const FString& FileName, const FString& DDCKey)
{
	// deprecated version
	const FString SubDirectory = bWithEditor ? TEXT("Editor") : TEXT("Game");
	const FString TempPath = FPaths::ProjectSavedDir() / TEXT("ShaderDDCKeys") / SubDirectory / LexToString(InPlatform);
	IFileManager::Get().MakeDirectory(*TempPath, true);

	const FString TempFile = TempPath / FileName;

	TUniquePtr<FArchive> DumpAr(IFileManager::Get().CreateFileWriter(*TempFile));
	// serializing the string via << produces a non-textual file because it saves string's length, too
	DumpAr->Serialize(const_cast<TCHAR*>(*DDCKey), DDCKey.Len() * sizeof(TCHAR));
}

void DumpShaderDDCKeyToFile(const EShaderPlatform InPlatform, bool bEditorOnly, const TCHAR* DebugGroupName, const FString& DDCKey)
{
	const FString FileName = FString::Printf(TEXT("DDCKey-%s.txt"), bEditorOnly ? TEXT("Editor") : TEXT("Game"));

	const FString TempPath = GShaderCompileJobManager->GetAbsoluteShaderDebugInfoDirectory() / FGenericDataDrivenShaderPlatformInfo::GetName(InPlatform).ToString() / DebugGroupName;
	IFileManager::Get().MakeDirectory(*TempPath, true);

	const FString TempFile = TempPath / FileName;

	FFileHelper::SaveStringToFile(DDCKey, *TempFile);
}

int32 GCreateShadersOnLoad = 0;
static FAutoConsoleVariableRef CVarCreateShadersOnLoad(
	TEXT("r.CreateShadersOnLoad"),
	GCreateShadersOnLoad,
	TEXT("Whether to create shaders on load, which can reduce hitching, but use more memory.  Otherwise they will be created as needed."));

bool CreateShadersOnLoad()
{
	return GCreateShadersOnLoad != 0;
}

#if WITH_EDITOR

static void PrepareGlobalShaderCompileJob(EShaderPlatform Platform,
	EShaderPermutationFlags PermutationFlags,
	const FShaderPipelineType* ShaderPipeline,
	FShaderCompileJob* NewJob)
{
	const FShaderCompileJobKey& Key = NewJob->Key;
	const FGlobalShaderType* ShaderType = Key.ShaderType->AsGlobalShaderType();

	FShaderCompilerEnvironment& ShaderEnvironment = NewJob->Input.Environment;

	UE_LOGF(LogShaders, Verbose, "	%ls (permutation %d)", ShaderType->GetName(), Key.PermutationId);
	COOK_STAT(GlobalShaderCookStats::ShadersCompiled++);

	// Allow the shader type to modify the compile environment.
	ShaderType->SetupCompileEnvironment(Platform, Key.PermutationId, PermutationFlags, ShaderEnvironment);

	static FString GlobalName("Global");

	NewJob->bErrorsAreLikelyToBeCode = true;
	NewJob->bIsGlobalShader = true;
	NewJob->bIsDefaultMaterial = false;

	// Compile the shader environment passed in with the shader type's source code.
	::GlobalBeginCompileShader(
		GlobalName,
		nullptr,
		ShaderType,
		ShaderPipeline,
		Key.PermutationId,
		ShaderType->GetShaderFilename(),
		ShaderType->GetFunctionName(),
		FShaderTarget(ShaderType->GetFrequency(), Platform),
		NewJob->Input
	);
}

void FGlobalShaderTypeCompiler::BeginCompileShader(const FGlobalShaderType* ShaderType, int32 PermutationId, EShaderPlatform Platform, EShaderPermutationFlags PermutationFlags, TArray<FShaderCommonCompileJobPtr>& NewJobs)
{
	// Global shaders are always high priority (often need to block on completion)
	FShaderCompileJob* NewJob = GShaderCompileJobManager->PrepareShaderCompileJob(GlobalShaderMapId, FShaderCompileJobKey(ShaderType, Platform, nullptr, PermutationId), EShaderCompileJobPriority::High);
	if (NewJob)
	{
		PrepareGlobalShaderCompileJob(Platform, PermutationFlags, nullptr, NewJob);
		NewJobs.Add(FShaderCommonCompileJobPtr(NewJob));
	}
}

void FGlobalShaderTypeCompiler::BeginCompileShaderPipeline(EShaderPlatform Platform, EShaderPermutationFlags PermutationFlags, const FShaderPipelineType* ShaderPipeline, TArray<FShaderCommonCompileJobPtr>& NewJobs)
{
	check(ShaderPipeline);
	UE_LOGF(LogShaders, Verbose, "	Pipeline: %ls", ShaderPipeline->GetName());

	// Add all the jobs as individual first, then add the dependencies into a pipeline job
	FShaderPipelineCompileJob* NewPipelineJob = GShaderCompileJobManager->PreparePipelineCompileJob(GlobalShaderMapId, FShaderPipelineCompileJobKey(ShaderPipeline, Platform, nullptr, kUniqueShaderPermutationId), EShaderCompileJobPriority::High);
	if (NewPipelineJob)
	{
		for (FShaderCompileJob* StageJob : NewPipelineJob->StageJobs)
		{
			PrepareGlobalShaderCompileJob(Platform, PermutationFlags, ShaderPipeline, StageJob);
		}
		NewJobs.Add(FShaderCommonCompileJobPtr(NewPipelineJob));
	}
}

FShader* FGlobalShaderTypeCompiler::FinishCompileShader(const FGlobalShaderType* ShaderType, const FShaderCompileJob& CurrentJob, const FShaderPipelineType* ShaderPipelineType)
{
	FShader* Shader = nullptr;
	if (CurrentJob.bSucceeded)
	{
		EShaderPlatform Platform = CurrentJob.Input.Target.GetPlatform();
		FGlobalShaderMapSection* Section = GGlobalShaderMap[Platform]->FindOrAddSection(ShaderType);

		Section->GetResourceCode()->AddShaderCompilerOutput(CurrentJob.Output, CurrentJob.Key, CurrentJob.Input.GenerateDebugInfo(), CurrentJob.Input.GetPipelineUsage());

		if (ShaderPipelineType && !ShaderPipelineType->ShouldOptimizeUnusedOutputs(CurrentJob.Input.Target.GetPlatform()))
		{
			// If sharing shaders in this pipeline, remove it from the type/id so it uses the one in the shared shadermap list
			ShaderPipelineType = nullptr;
		}

		// Create the global shader map hash
		uint64 GlobalShaderMapHash;
		{
			FStringView GlobalShaderString = TEXTVIEW("GlobalShaderMap");
			GlobalShaderMapHash = FXxHash64::HashBuffer(GlobalShaderString.GetData(), GlobalShaderString.NumBytes()).Hash;
		}

		Shader = ShaderType->ConstructCompiled(FGlobalShaderType::CompiledShaderInitializerType(ShaderType, nullptr, CurrentJob.Key.PermutationId, CurrentJob.Output, GlobalShaderMapHash, ShaderPipelineType, nullptr));
		CurrentJob.Output.ParameterMap.VerifyBindingsAreComplete(ShaderType->GetName(), CurrentJob.Output.Target, CurrentJob.Key.VFType);
	}

	return Shader;
}

FUtf8String GetGlobalShaderMapKeyString(const FGlobalShaderMapId& ShaderMapId, EShaderPlatform Platform, TArray<FShaderTypeDependency> const& Dependencies)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(GetGlobalShaderMapKeyString);
	FName Format = LegacyShaderPlatformToShaderFormat(Platform);

	TUtf8StringBuilder<1024> Builder;
	Builder << UTF8TEXTVIEW("GSM_");
	GetGlobalShaderMapDDCGuid().AppendString(Builder, EGuidFormats::Digits);
	Builder << '_';
	Builder << Format;
	Builder << '_';
	Builder << int32(UE::ShaderFormats::GetVersion(Format));
	Builder << '_';
	ShaderMapAppendKeyString(Platform, Builder);
	ShaderMapId.AppendKeyString(Builder, Dependencies);

	const EShaderPermutationFlags PermutationFlags = ShaderMapId.GetShaderPermutationFlags();

	// Construct a hash of all the environment modifications applied for each shader type & permutation
	FMemoryHasherBlake3 Hasher;
	for (const FShaderTypeDependency& ShaderTypeDep : Dependencies)
	{
		const FGlobalShaderType* GlobalShaderType = FindShaderTypeByName(ShaderTypeDep.ShaderTypeName)->AsGlobalShaderType();
		for (int32 PermutationId = 0; PermutationId < GlobalShaderType->GetPermutationCount(); PermutationId++)
		{
			if (GlobalShaderType->ShouldCompilePermutation(Platform, PermutationId, PermutationFlags))
			{
				FShaderCompilerEnvironment Env(Hasher);
				GlobalShaderType->SetupCompileEnvironment(Platform, PermutationId, PermutationFlags, Env);
				Env.SerializeEverythingButFiles(Hasher);
			}
		}
	}

	// * 2 for hex representation of hash; + 6 for tag/underscores
	TStringBuilder<sizeof(TCHAR) * (sizeof(FBlake3Hash::ByteArray) * 2 + 6)> EnvHashString;
	EnvHashString << "_EMH_" << Hasher.Finalize() << "_";
	check(EnvHashString.GetAllocatedSize() == 0);
	Builder << EnvHashString.ToView();

	return FUtf8String(Builder);
}

/** Creates a string key for the derived data cache entry for the global shader map. */
UE::DerivedData::FCacheKey GetGlobalShaderMapKey(const FGlobalShaderMapId& ShaderMapId, EShaderPlatform Platform, const ITargetPlatform* TargetPlatform, TArray<FShaderTypeDependency> const& Dependencies)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(GetGlobalShaderMapKey);

	const FUtf8String DataKey = GetGlobalShaderMapKeyString(ShaderMapId, Platform, Dependencies);
	static const UE::DerivedData::FCacheBucket Bucket = UE::Shaders::Internal::MakeCacheBucket(UTF8TEXTVIEW("GlobalShaderMap"), TEXTVIEW("GlobalShader"));
	return {Bucket, FIoHash::HashBuffer(MakeMemoryView(DataKey))};
}

UE::FSharedString GetGlobalShaderMapName(const FGlobalShaderMapId& ShaderMapId, EShaderPlatform Platform, const FString& Key)
{
	return UE::FSharedString(WriteToString<256>(TEXTVIEW("GlobalShaderMap ["), LegacyShaderPlatformToShaderFormat(Platform), TEXTVIEW(", "), Key, TEXTVIEW("]")));
}

void CompileGlobalShaderMapForRemote(
	const TArray<const FShaderType*>& OutdatedShaderTypes, 
	const TArray<const FShaderPipelineType*>& OutdatedShaderPipelineTypes, 
	const EShaderPlatform ShaderPlatform, 
	const ITargetPlatform* TargetPlatform,
	const ITargetPlatform* GlobalShaderMapTargetPlatform,
	TArray<uint8>* OutArray,
	const FShaderCompilerFlags& InExtraCompilerFlags)
{
	UE_LOGF(LogShaders, Display, "Recompiling global shaders.");

	// Kick off global shader recompiles
	BeginRecompileGlobalShaders(OutdatedShaderTypes, OutdatedShaderPipelineTypes, ShaderPlatform, GlobalShaderMapTargetPlatform, InExtraCompilerFlags);

	// Block on global shaders
	FinishRecompileGlobalShaders();

	if (OutArray != nullptr)
	{
		// Write the shader compilation info to memory, converting FName to strings
		TOptional<FArchiveSavePackageDataBuffer> ArchiveSavePackageData;
		FMemoryWriter MemWriter(*OutArray, true);
		FNameAsStringProxyArchive Ar(MemWriter);

		if (TargetPlatform != nullptr)
		{
			ArchiveSavePackageData.Emplace(TargetPlatform);
			Ar.SetSavePackageData(&ArchiveSavePackageData.GetValue());
		}

		// save out the global shader map to the byte array
		SaveGlobalShadersForRemoteRecompile(Ar, ShaderPlatform);
	}
}

static inline FShader* ProcessCompiledJob(FShaderCompileJob* SingleJob, const FShaderPipelineType* Pipeline, TArray<EShaderPlatform>& ShaderPlatformsProcessed, TArray<const FShaderPipelineType*>& OutSharedPipelines)
{
	const FGlobalShaderType* GlobalShaderType = SingleJob->Key.ShaderType->GetGlobalShaderType();
	check(GlobalShaderType);
	FShader* Shader = FGlobalShaderTypeCompiler::FinishCompileShader(GlobalShaderType, *SingleJob, Pipeline);
	if (Shader)
	{
		// Add the new global shader instance to the global shader map if it's a shared shader
		EShaderPlatform Platform = (EShaderPlatform)SingleJob->Input.Target.Platform;
		if (!Pipeline || !Pipeline->ShouldOptimizeUnusedOutputs(Platform))
		{
			Shader = GGlobalShaderMap[Platform]->FindOrAddShader(GlobalShaderType, SingleJob->Key.PermutationId, Shader);
			// Add this shared pipeline to the list
			if (!Pipeline)
			{
				auto* JobSharedPipelines = SingleJob->SharingPipelines.Find(nullptr);
				if (JobSharedPipelines)
				{
					for (auto* SharedPipeline : *JobSharedPipelines)
					{
						OutSharedPipelines.AddUnique(SharedPipeline);
					}
				}
			}
		}
		ShaderPlatformsProcessed.AddUnique(Platform);
	}

	return Shader;
};

/** Saves the platform's shader map to the DDC. It is assumed that the caller will check IsComplete() first before calling the function. */
static void SaveGlobalShaderMapToDerivedDataCache(EShaderPlatform Platform)
{
	// We've finally built the global shader map, so we can count the miss as we put it in the DDC.
	COOK_STAT(auto Timer = GlobalShaderCookStats::UsageStats.TimeSyncWork());

	const ITargetPlatform* TargetPlatform = GGlobalShaderTargetPlatform[Platform];
	FShaderCacheSaveContext Ctx(LegacyShaderPlatformToShaderFormat(Platform));
	FGlobalShaderMapId ShaderMapId(Platform, TargetPlatform);
	// caller should prevent incomplete shadermaps to be saved
	FGlobalShaderMap* GlobalSM = GetGlobalShaderMap(Platform);
	for (auto const& ShaderFilenameDependencies : ShaderMapId.GetShaderFilenameToDependeciesMap())
	{
		FGlobalShaderMapSection* Section = GlobalSM->FindSection(ShaderFilenameDependencies.Key);
		if (Section)
		{
			Section->FinalizeContent();

			// reuse serialize context, internal allocations will be kept so this minimizes heap alloc churn
			Ctx.Reset();

			Section->Serialize(Ctx);
			COOK_STAT(Timer.AddMiss(Ctx.GetSerializedSize()));

			using namespace UE::DerivedData;
			UE::FSharedString Name = GetGlobalShaderMapName(ShaderMapId, Platform, ShaderFilenameDependencies.Key);
			FCacheKey Key = GetGlobalShaderMapKey(ShaderMapId, Platform, TargetPlatform, ShaderFilenameDependencies.Value);

			FRequestOwner AsyncOwner(EPriority::Normal);
			FRequestBarrier AsyncBarrier(AsyncOwner);
			GetCache().Put({ { Name, Ctx.BuildCacheRecord(Key), UE::Shaders::Internal::ApplyCachePolicy(ECachePolicy::Default | ECachePolicy::SkipData) } }, AsyncOwner);
			AsyncOwner.KeepAlive();
		}
	}
}

void ProcessCompiledGlobalShaders(const TArray<FShaderCommonCompileJobPtr>& CompilationResults)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(ProcessCompiledGlobalShaders);

	UE_LOGF(LogShaders, Verbose, "Compiled %u global shaders", CompilationResults.Num());

	FShaderDiagnosticInfo ShaderDiagInfo(CompilationResults);



	const int32 UniqueErrorCount = ShaderDiagInfo.UniqueErrors.Num();
	if (UniqueErrorCount)
	{
		// Report unique errors for global shaders.
		FString AllUniqueErrors = FString::Join(ShaderDiagInfo.UniqueErrors, TEXT("\n"));

		const TCHAR* RetryMsg = TEXT("\nEnable 'r.ShaderDevelopmentMode' in ConsoleVariables.ini for retries.");
		if (AreShaderErrorsFatal())
		{
			UE_LOGFMT_NSLOC(LogShaders, Fatal, "Shaders", "GlobalShadersCompilationFailed", "{NumErrors} errors encountered compiling global shaders for platform {Platform}:\n{Errors}{RetryMsg}",
				("NumErrors", UniqueErrorCount),
				("Platform", ShaderDiagInfo.TargetShaderPlatformString),
				("RetryMsg", IsRunningCommandlet() ? TEXT("") : RetryMsg),
				("Errors", AllUniqueErrors)
			);
		}
		else
		{
			UE_LOGFMT_NSLOC(LogShaders, Error, "Shaders", "GlobalShadersCompilationFailed", "{NumErrors} errors encountered compiling global shaders for platform {Platform}:\n{Errors}{RetryMsg}",
				("NumErrors", UniqueErrorCount),
				("Platform", ShaderDiagInfo.TargetShaderPlatformString),
				("RetryMsg", IsRunningCommandlet() ? TEXT("") : RetryMsg),
				("Errors", AllUniqueErrors)
			);
		}
	}

	for (const FString& WarningString : ShaderDiagInfo.UniqueWarnings)
	{
		if (ShouldShowShaderWarnings())
		{
			UE_LOGFMT_NSLOC(LogShaders, Warning, "Shaders", "GlobalShaderCompileWarning", "{WarningMessage}", ("WarningMessage", WarningString));
		}
		else
		{
			UE_LOGFMT_NSLOC(LogShaders, Display, "Shaders", "GlobalShaderCompileWarning", "{WarningMessage}", ("WarningMessage", WarningString));
		}
	}

	TArray<EShaderPlatform> ShaderPlatformsProcessed;
	TArray<const FShaderPipelineType*> SharedPipelines;

	for (int32 ResultIndex = 0; ResultIndex < CompilationResults.Num(); ResultIndex++)
	{
		const FShaderCommonCompileJob& CurrentJob = *CompilationResults[ResultIndex];
		FShaderCompileJob* SingleJob = nullptr;
		if ((SingleJob = (FShaderCompileJob*)CurrentJob.GetSingleShaderJob()) != nullptr)
		{
			ProcessCompiledJob(SingleJob, nullptr, ShaderPlatformsProcessed, SharedPipelines);
		}
		else
		{
			const auto* PipelineJob = CurrentJob.GetShaderPipelineJob();
			check(PipelineJob);

			FShaderPipeline* ShaderPipeline = new FShaderPipeline(PipelineJob->Key.ShaderPipeline);
			bool bAllStagesCompiled = true;
			for (int32 Index = 0; Index < PipelineJob->StageJobs.Num(); ++Index)
			{
				SingleJob = PipelineJob->StageJobs[Index]->GetSingleShaderJob();
				FShader* Shader = ProcessCompiledJob(SingleJob, PipelineJob->Key.ShaderPipeline, ShaderPlatformsProcessed, SharedPipelines);
				if (!Shader)
				{
					// A stage which produced no shader leaves the pipeline unusable, so drop it rather than adding a null stage.
					// Reachable when errors aren't fatal (r.AreShaderErrorsFatal) or when the compile step was skipped entirely
					// (r.ShaderCompiler.PreprocessOnly), in which case there are no errors to report above at all.
					bAllStagesCompiled = false;
					break;
				}
				ShaderPipeline->AddShader(Shader, SingleJob->Key.PermutationId);
			}

			if (!bAllStagesCompiled)
			{
				delete ShaderPipeline;
				continue;
			}

			ShaderPipeline->Validate(PipelineJob->Key.ShaderPipeline);

			EShaderPlatform Platform = (EShaderPlatform)PipelineJob->StageJobs[0]->GetSingleShaderJob()->Input.Target.Platform;
			check(ShaderPipeline && !GGlobalShaderMap[Platform]->HasShaderPipeline(PipelineJob->Key.ShaderPipeline));
			GGlobalShaderMap[Platform]->FindOrAddShaderPipeline(PipelineJob->Key.ShaderPipeline, ShaderPipeline);
		}
	}

	for (int32 PlatformIndex = 0; PlatformIndex < ShaderPlatformsProcessed.Num(); PlatformIndex++)
	{
		EShaderPlatform Platform = ShaderPlatformsProcessed[PlatformIndex];
		FGlobalShaderMap* GlobalShaderMap = GGlobalShaderMap[Platform];
		const ITargetPlatform* TargetPlatform = GGlobalShaderTargetPlatform[Platform];

		// Process the shader pipelines that share shaders
		FPlatformTypeLayoutParameters LayoutParams;
		LayoutParams.InitializeForPlatform(TargetPlatform);
		const EShaderPermutationFlags PermutationFlags = GetShaderPermutationFlags(LayoutParams);

		for (const FShaderPipelineType* ShaderPipelineType : SharedPipelines)
		{
			check(ShaderPipelineType->IsGlobalTypePipeline());
			if (!GlobalShaderMap->HasShaderPipeline(ShaderPipelineType))
			{
				auto& StageTypes = ShaderPipelineType->GetStages();

				FShaderPipeline* ShaderPipeline = new FShaderPipeline(ShaderPipelineType);
				for (int32 Index = 0; Index < StageTypes.Num(); ++Index)
				{
					FGlobalShaderType* GlobalShaderType = ((FShaderType*)(StageTypes[Index]))->GetGlobalShaderType();
					if (GlobalShaderType->ShouldCompilePermutation(Platform, kUniqueShaderPermutationId, PermutationFlags))
					{
						TShaderRef<FShader> Shader = GlobalShaderMap->GetShader(GlobalShaderType, kUniqueShaderPermutationId);
						check(Shader.IsValid());
						ShaderPipeline->AddShader(Shader.GetShader(), kUniqueShaderPermutationId);
					}
					else
					{
						break;
					}
				}
				ShaderPipeline->Validate(ShaderPipelineType);
				GlobalShaderMap->FindOrAddShaderPipeline(ShaderPipelineType, ShaderPipeline);
			}
		}

		// at this point the new global sm is populated and we can delete the deferred copy, if any
		delete GGlobalShaderMap_DeferredDeleteCopy[ShaderPlatformsProcessed[PlatformIndex]];	// even if it was nullptr, deleting null is Okay
		GGlobalShaderMap_DeferredDeleteCopy[ShaderPlatformsProcessed[PlatformIndex]] = nullptr;

		// Save the global shader map for any platforms that were recompiled, but only if it is complete (it can be also a subject to ODSC, perhaps unnecessarily, as we cannot use a partial global SM)
		FGlobalShaderMapId ShaderMapId(Platform, TargetPlatform);
		if (GlobalShaderMap->IsComplete(TargetPlatform))
		{
			SaveGlobalShaderMapToDerivedDataCache(ShaderPlatformsProcessed[PlatformIndex]);

			if (!GRHISupportsMultithreadedShaderCreation && Platform == GMaxRHIShaderPlatform)
			{
				ENQUEUE_RENDER_COMMAND(CreateRecursiveShaders)([](FRHICommandListImmediate&)
				{
					CreateRecursiveShaders();
				});
			}
		}
	}
}

void SaveGlobalShadersForRemoteRecompile(FArchive& Ar, EShaderPlatform ShaderPlatform)
{
	FGlobalShaderMap* GlobalShaderMap = GetGlobalShaderMap(ShaderPlatform);
	uint8 bIsValid = GlobalShaderMap != nullptr;
	Ar << bIsValid;

	if (GlobalShaderMap)
	{
		GlobalShaderMap->SaveToGlobalArchive(Ar);
	}
}

#endif // WITH_EDITOR

#if WITH_EDITORONLY_DATA
namespace ShaderCompilerUtil
{
	FOnGlobalShadersCompilation GOnGlobalShdersCompilationDelegate;
}

FOnGlobalShadersCompilation& GetOnGlobalShaderCompilation()
{
	return ShaderCompilerUtil::GOnGlobalShdersCompilationDelegate;
}
#endif // WITH_EDITORONLY_DATA

/**
* Makes sure all global shaders are loaded and/or compiled for the passed in platform.
* Note: if compilation is needed, this only kicks off the compile.
*
* @param	Platform	Platform to verify global shaders for
*/
void VerifyGlobalShaders(EShaderPlatform Platform, const ITargetPlatform* TargetPlatform, bool bLoadedFromCacheFile, const TArray<const FShaderType*>* OutdatedShaderTypes, const TArray<const FShaderPipelineType*>* OutdatedShaderPipelineTypes, const FShaderCompilerFlags& InExtraCompilerFlags)
{
	SCOPED_LOADTIMER(VerifyGlobalShaders);

	check(IsInGameThread());
	check(!FPlatformProperties::IsServerOnly());
	check(GGlobalShaderMap[Platform]);

	UE_LOGF(LogShaders, Verbose, "Verifying Global Shaders for %ls (%ls)", *LegacyShaderPlatformToShaderFormat(Platform).ToString(), *ShaderCompiler::GetTargetPlatformName(TargetPlatform));

	// Ensure that the global shader map contains all global shader types.
	FGlobalShaderMap* GlobalShaderMap = GetGlobalShaderMap(Platform);
	const bool bEmptyMap = GlobalShaderMap->IsEmpty();
	if (bEmptyMap)
	{
		UE_LOGF(LogShaders, Log, "	Empty global shader map, recompiling all global shaders");
	}

	FPlatformTypeLayoutParameters LayoutParams;
	LayoutParams.InitializeForPlatform(TargetPlatform);
	EShaderPermutationFlags PermutationFlags = GetShaderPermutationFlags(LayoutParams);

	// if the target is the current platform, then we are not cooking for another platform, in which case we want to use
	// the loaded permutation flags that are in the shader map (or the current platform's permutation if it wasn't loaded, 
	// see the FShaderMapBase constructor)
	if (bLoadedFromCacheFile)
	{
		PermutationFlags = GlobalShaderMap->GetFirstSection()->GetPermutationFlags();
	}

	bool bErrorOnMissing = bLoadedFromCacheFile;
	if (FPlatformProperties::RequiresCookedData())
	{
		// We require all shaders to exist on cooked platforms because we can't compile them.
		bErrorOnMissing = true;
	}

	if (bErrorOnMissing && !OutdatedShaderTypes && !OutdatedShaderPipelineTypes)
	{
		VerifyCookedGlobalShaders(Platform, PermutationFlags);
		return;
	}

#if WITH_EDITOR
	// All jobs, single & pipeline
	TArray<FShaderCommonCompileJobPtr> GlobalShaderJobs;

	// Add the single jobs first
	TMap<TShaderTypePermutation<const FShaderType>, FShaderCompileJob*> SharedShaderJobs;
#endif // WITH_EDITOR

	for (TLinkedList<FShaderType*>::TIterator ShaderTypeIt(FShaderType::GetTypeList()); ShaderTypeIt; ShaderTypeIt.Next())
	{
		FGlobalShaderType* GlobalShaderType = ShaderTypeIt->GetGlobalShaderType();
		if (!GlobalShaderType)
		{
			continue;
		}

		const bool bOutdated = OutdatedShaderTypes && OutdatedShaderTypes->Contains(GlobalShaderType);

		int32 PermutationCountToCompile = 0;
		GlobalShaderType->ForEachCompiledPermutation(Platform, PermutationFlags, [&](int32 PermutationId)
		{
				TShaderRef<FShader> GlobalShader = GlobalShaderMap->GetShader(GlobalShaderType, PermutationId);
				if (bOutdated || !GlobalShader.IsValid())
				{
					if (bErrorOnMissing)
					{
                        if (IsMetalPlatform(GMaxRHIShaderPlatform))
                        {
                            check(IsInGameThread());
                            FMessageDialog::Open(EAppMsgType::Ok, LOCTEXT("NoGlobalShader_Error", "Missing shader permutation. Please make sure cooking was successful and refer to Engine log for details."));
                        }
                            UE_LOGF(LogShaders, Fatal, "Missing global shader %ls's permutation %i, Please make sure cooking was successful.",
                                GlobalShaderType->GetName(), PermutationId);
                    }
					else
					{
#if WITH_EDITOR
						if (OutdatedShaderTypes)
						{
							// Remove old shader, if it exists
							GlobalShaderMap->RemoveShaderTypePermutation(GlobalShaderType, PermutationId);
						}

						// Compile this global shader type.
						FGlobalShaderTypeCompiler::BeginCompileShader(GlobalShaderType, PermutationId, Platform, PermutationFlags, GlobalShaderJobs);
						//TShaderTypePermutation<const FShaderType> ShaderTypePermutation(GlobalShaderType, PermutationId);
						//check(!SharedShaderJobs.Find(ShaderTypePermutation));
						//SharedShaderJobs.Add(ShaderTypePermutation, Job);
						PermutationCountToCompile++;
#endif // WITH_EDITOR
					}
				}
			return true;
		});

		int32 PermutationCountLimit = 832;	// Nanite culling as of today (2022-01-11) can go up to 832 permutations
		if (Substrate::IsSubstrateEnabled())
		{
			PermutationCountLimit = 1368;	// FDeferredLightPS as of 2025-08-08
		}
		ensureMsgf(
			PermutationCountToCompile <= PermutationCountLimit,
			TEXT("Global shader %s has %i permutations: probably more than it needs."),
			GlobalShaderType->GetName(), PermutationCountToCompile);

		if (!bEmptyMap && PermutationCountToCompile > 0)
		{
			UE_LOGF(LogShaders, Log, "	%ls (%i out of %i)",
				GlobalShaderType->GetName(), PermutationCountToCompile, GlobalShaderType->GetPermutationCount());
		}
	}

	// Now the pipeline jobs; if it's a shareable pipeline, do not add duplicate jobs
	for (TLinkedList<FShaderPipelineType*>::TIterator ShaderPipelineIt(FShaderPipelineType::GetTypeList()); ShaderPipelineIt; ShaderPipelineIt.Next())
	{
		const FShaderPipelineType* Pipeline = *ShaderPipelineIt;
		if (Pipeline->IsGlobalTypePipeline())
		{
			if (FGlobalShaderType::ShouldCompilePipeline(Pipeline, Platform, PermutationFlags)
				&& (!GlobalShaderMap->HasShaderPipeline(Pipeline) || (OutdatedShaderPipelineTypes && OutdatedShaderPipelineTypes->Contains(Pipeline))))
			{
				if (OutdatedShaderPipelineTypes)
				{
					// Remove old pipeline
					GlobalShaderMap->RemoveShaderPipelineType(Pipeline);
				}

				if (bErrorOnMissing)
				{
					UE_LOGF(LogShaders, Fatal, "Missing global shader pipeline %ls, Please make sure cooking was successful.", Pipeline->GetName());
				}
				else
				{
#if WITH_EDITOR
					if (!bEmptyMap)
					{
						UE_LOGF(LogShaders, Log, "	%ls", Pipeline->GetName());
					}

					if (Pipeline->ShouldOptimizeUnusedOutputs(Platform))
					{
						// Make a pipeline job with all the stages
						FGlobalShaderTypeCompiler::BeginCompileShaderPipeline(Platform, PermutationFlags, Pipeline, GlobalShaderJobs);
					}
					else
					{
						// If sharing shaders amongst pipelines, add this pipeline as a dependency of an existing individual job
						for (const FShaderType* ShaderType : Pipeline->GetStages())
						{
							TShaderTypePermutation<const FShaderType> ShaderTypePermutation(ShaderType, kUniqueShaderPermutationId);

							FShaderCompileJob** Job = SharedShaderJobs.Find(ShaderTypePermutation);
							checkf(Job, TEXT("Couldn't find existing shared job for global shader %s on pipeline %s!"), ShaderType->GetName(), Pipeline->GetName());
							auto* SingleJob = (*Job)->GetSingleShaderJob();
							check(SingleJob);
							auto& SharedPipelinesInJob = SingleJob->SharingPipelines.FindOrAdd(nullptr);
							check(!SharedPipelinesInJob.Contains(Pipeline));
							SharedPipelinesInJob.Add(Pipeline);
						}
					}
#endif // WITH_EDITOR
				}
			}
		}
	}

#if WITH_EDITOR
	if (GlobalShaderJobs.Num() > 0)
	{
		if (InExtraCompilerFlags.GetData() != 0)
		{
			for (FShaderCommonCompileJobPtr& Job : GlobalShaderJobs)
			{
				Job->ForEachSingleShaderJob(
					[InExtraCompilerFlags](FShaderCompileJob& SingleJob) -> void
					{
						SingleJob.Input.Environment.CompilerFlags.Append(InExtraCompilerFlags);
					}
				);
			}
		}

		GetOnGlobalShaderCompilation().Broadcast();
		GShaderCompileJobManager->SubmitJobs(GlobalShaderJobs, "Globals");

		const bool bAllowAsynchronousGlobalShaderCompiling =
			// OpenGL requires that global shader maps are compiled before attaching
			// primitives to the scene as it must be able to find FNULLPS.
			// TODO_OPENGL: Allow shaders to be compiled asynchronously.
			// Metal also needs this when using RHI thread because it uses TOneColorVS very early in RHIPostInit()
			!IsOpenGLPlatform(GMaxRHIShaderPlatform) && !IsVulkanPlatform(GMaxRHIShaderPlatform) &&
			!IsMetalPlatform(GMaxRHIShaderPlatform) &&
			FDataDrivenShaderPlatformInfo::GetSupportsAsyncPipelineCompilation(GMaxRHIShaderPlatform) &&
			GShaderCompileJobManager->AllowAsynchronousShaderCompiling();

		if (!bAllowAsynchronousGlobalShaderCompiling)
		{
			TArray<int32> ShaderMapIds;
			ShaderMapIds.Add(GlobalShaderMapId);

			GShaderCompileJobManager->FinishCompilation(TEXT("Global"), ShaderMapIds);
		}
	}
#endif // WITH_EDITOR
}

void VerifyGlobalShaders(EShaderPlatform Platform, bool bLoadedFromCacheFile, const TArray<const FShaderType*>* OutdatedShaderTypes, const TArray<const FShaderPipelineType*>* OutdatedShaderPipelineTypes)
{
	VerifyGlobalShaders(Platform, nullptr, bLoadedFromCacheFile, OutdatedShaderTypes, OutdatedShaderPipelineTypes);
}

const ITargetPlatform* GGlobalShaderTargetPlatform[SP_NumPlatforms] = { nullptr };

/** Whether GGlobalShaderMap holds the empty map created while the process could not render, to be replaced once it can. */
static bool GGlobalShaderMapIsPlaceholder[SP_NumPlatforms] = { false };
void (*GLoadGlobalShaderMapHook)(EShaderPlatform Platform) = nullptr;

FString GetGlobalShaderCacheFilename(EShaderPlatform Platform)
{
	return FString("Engine") / TEXT("GlobalShaderCache-") + FDataDrivenShaderPlatformInfo::GetName(Platform).ToString() + TEXT(".bin");
}

void VerifyCookedGlobalShaders(EShaderPlatform Platform, EShaderPermutationFlags PermutationFlags)
{
	FGlobalShaderMap* GlobalShaderMap = GetGlobalShaderMap(Platform);

	for (TLinkedList<FShaderType*>::TIterator ShaderTypeIt(FShaderType::GetTypeList()); ShaderTypeIt; ShaderTypeIt.Next())
	{
		FGlobalShaderType* GlobalShaderType = ShaderTypeIt->GetGlobalShaderType();
		if (!GlobalShaderType)
		{
			continue;
		}

		GlobalShaderType->ForEachCompiledPermutation(Platform, PermutationFlags, [&](int32 PermutationId)
		{
			if (!GlobalShaderMap->GetShader(GlobalShaderType, PermutationId).IsValid())
			{
				if (IsMetalPlatform(GMaxRHIShaderPlatform))
				{
					check(IsInGameThread());
					FMessageDialog::Open(EAppMsgType::Ok, NSLOCTEXT("ShaderCompiler", "NoGlobalShader_Error", "Missing shader permutation. Please make sure cooking was successful and refer to Engine log for details."));
				}
				UE_LOGF(LogShaders, Fatal, "Missing global shader %ls's permutation %i, Please make sure cooking was successful.",
					GlobalShaderType->GetName(), PermutationId);
			}
			return true;
		});
	}

	for (TLinkedList<FShaderPipelineType*>::TIterator ShaderPipelineIt(FShaderPipelineType::GetTypeList()); ShaderPipelineIt; ShaderPipelineIt.Next())
	{
		const FShaderPipelineType* Pipeline = *ShaderPipelineIt;
		if (Pipeline->IsGlobalTypePipeline()
			&& FGlobalShaderType::ShouldCompilePipeline(Pipeline, Platform, PermutationFlags)
			&& !GlobalShaderMap->HasShaderPipeline(Pipeline))
		{
			UE_LOGF(LogShaders, Fatal, "Missing global shader pipeline %ls, Please make sure cooking was successful.", Pipeline->GetName());
		}
	}
}

void ShutdownGlobalShaderMap()
{
	// handle edge case where we get a shutdown before fully initialized (the globals used below are not in a valid state)
	if (!GIsRHIInitialized)
	{
		return;
	}

	// at the point this function is called (during the shutdown process) we do not expect any outstanding work that could potentially be still referencing
	// global shaders, so the deletion is not deferred like it is during shader recompilation.
	EShaderPlatform Platform = GShaderPlatformForFeatureLevel[GMaxRHIFeatureLevel];
	if (GGlobalShaderMap[Platform] != nullptr)
	{
		GGlobalShaderMap[Platform]->ReleaseAllSections();

		delete GGlobalShaderMap[Platform];
		GGlobalShaderMap[Platform] = nullptr;
	}
}

/** Saves the global shader map as a file for the target platform. */
FString SaveGlobalShaderFile(EShaderPlatform Platform, FString SavePath, class ITargetPlatform* TargetPlatform)
{
	FGlobalShaderMap* GlobalShaderMap = GetGlobalShaderMap(Platform);

	// Wait until all global shaders are compiled
	if (GShaderCompileJobManager)
	{
		GShaderCompileJobManager->ProcessAsyncResults(false, true);
	}

	TArray64<uint8> GlobalShaderData;
	{
#if WITH_EDITOR
		TOptional<FArchiveSavePackageDataBuffer> ArchiveSavePackageData;
#endif
		FMemoryWriter64 MemoryWriter(GlobalShaderData, true);

#if WITH_EDITOR
		if (TargetPlatform != nullptr)
		{
			ArchiveSavePackageData.Emplace(TargetPlatform);
			MemoryWriter.SetSavePackageData(&ArchiveSavePackageData.GetValue());
		}
#endif // WITH_EDITOR

		GlobalShaderMap->SaveToGlobalArchive(MemoryWriter);
	}

	// make the final name
	FString FullPath = SavePath / GetGlobalShaderCacheFilename(Platform);
	if (!FFileHelper::SaveArrayToFile(GlobalShaderData, *FullPath))
	{
		UE_LOGF(LogShaders, Fatal, "Could not save global shader file to '%ls'", *FullPath);
	}

#if WITH_EDITOR
	if (UE::ShaderLibrary::GetShaderLibraryCookHost().NeedsShaderStableKeys(Platform))
	{
		GlobalShaderMap->SaveShaderStableKeys(Platform);
	}
#endif // WITH_EDITOR
	return FullPath;
}


static inline bool ShouldCacheGlobalShaderTypeName(const FGlobalShaderType* GlobalShaderType, int32 PermutationId, const TCHAR* TypeNameSubstring, EShaderPlatform Platform, EShaderPermutationFlags PermutationFlags)
{
	return GlobalShaderType
		&& (TypeNameSubstring == nullptr || (FPlatformString::Strstr(GlobalShaderType->GetName(), TypeNameSubstring) != nullptr))
		&& GlobalShaderType->ShouldCompilePermutation(Platform, PermutationId, PermutationFlags);
};


bool IsGlobalShaderMapComplete(const TCHAR* TypeNameSubstring, FGlobalShaderMap* GlobalShaderMap, EShaderPlatform Platform, FString* FailureReason)
{
	// look at any shadermap in the GlobalShaderMap for the permutation flags, as they will all be the same
	if (GlobalShaderMap)
	{
		const FGlobalShaderMapSection* FirstShaderMap = GlobalShaderMap->GetFirstSection();
		if (FirstShaderMap == nullptr)
		{
			// if we had no sections at all, we know we aren't complete
			return false;
		}
		EShaderPermutationFlags GlobalShaderPermutation = FirstShaderMap->GetPermutationFlags();

		// Check if the individual shaders are complete
		for (TLinkedList<FShaderType*>::TIterator ShaderTypeIt(FShaderType::GetTypeList()); ShaderTypeIt; ShaderTypeIt.Next())
		{
			FGlobalShaderType* GlobalShaderType = ShaderTypeIt->GetGlobalShaderType();
			int32 PermutationCount = GlobalShaderType ? GlobalShaderType->GetPermutationCount() : 1;
			for (int32 PermutationId = 0; PermutationId < PermutationCount; PermutationId++)
			{
				if (ShouldCacheGlobalShaderTypeName(GlobalShaderType, PermutationId, TypeNameSubstring, Platform, GlobalShaderPermutation))
				{
					if (!GlobalShaderMap->HasShader(GlobalShaderType, PermutationId))
					{
						if (FailureReason)
						{
							FString GlobalShaderTypeName = GlobalShaderType ? GlobalShaderType->GetFName().ToString() : FString("Unknown shader type");
							*FailureReason = FString::Printf(TEXT("Failed to find global shader \"%s\", permutation %d"), *GlobalShaderTypeName, PermutationId);
						}

						return false;
					}
				}
			}
		}

		// Then the pipelines as it may be sharing shaders
		for (TLinkedList<FShaderPipelineType*>::TIterator ShaderPipelineIt(FShaderPipelineType::GetTypeList()); ShaderPipelineIt; ShaderPipelineIt.Next())
		{
			const FShaderPipelineType* Pipeline = *ShaderPipelineIt;
			if (Pipeline->IsGlobalTypePipeline())
			{
				auto& Stages = Pipeline->GetStages();
				int32 NumStagesNeeded = 0;
				for (const FShaderType* Shader : Stages)
				{
					const FGlobalShaderType* GlobalShaderType = Shader->GetGlobalShaderType();
					if (ShouldCacheGlobalShaderTypeName(GlobalShaderType, kUniqueShaderPermutationId, TypeNameSubstring, Platform, GlobalShaderPermutation))
					{
						++NumStagesNeeded;
					}
					else
					{
						break;
					}
				}

				if (NumStagesNeeded == Stages.Num())
				{
					if (!GlobalShaderMap->HasShaderPipeline(Pipeline))
					{
						if (FailureReason)
						{
							*FailureReason = FString::Printf(TEXT("Failed to find global pipeline \"%s\""), *Pipeline->GetFName().ToString());
						}

						return false;
					}
				}
			}
		}
	}

	return true;
}


bool IsGlobalShaderMapComplete(const TCHAR* TypeNameSubstring)
{
	for (int32 i = 0; i < SP_NumPlatforms; ++i)
	{
		EShaderPlatform Platform = (EShaderPlatform)i;

		FGlobalShaderMap* GlobalShaderMap = GGlobalShaderMap[Platform];

		if (!IsGlobalShaderMapComplete(TypeNameSubstring, GlobalShaderMap, Platform))
		{
			return false;
		}
	}

	return true;
}

// The part of CompileGlobalShaderMap and BeginLoadGlobalShaderMap before the map is filled: drops the map on a refresh
// and gives ODSC its chance. True if the caller is to create and fill GGlobalShaderMap[Platform].
static bool PrepareGlobalShaderMap(EShaderPlatform Platform, const ITargetPlatform* TargetPlatform, bool bRefreshShaderMap)
{
	// No global shaders needed on dedicated server or clients that use NullRHI. Note that cook commandlet needs to have them, even if it is not allowed to render otherwise.
	// A program with editor code and no Engine never renders either: nothing asks for the map at startup there, so its caller is producing shaders.
	const bool bProducesShaders = IsRunningCommandlet() || (WITH_EDITOR && !WITH_ENGINE);
	if (FPlatformProperties::IsServerOnly() || (!bProducesShaders && !FApp::CanEverRender()))
	{
		if (!GGlobalShaderMap[Platform])
		{
			GGlobalShaderMap[Platform] = new FGlobalShaderMap(Platform);
			GGlobalShaderMapIsPlaceholder[Platform] = true;
		}
		return false;
	}

	if (bRefreshShaderMap || GGlobalShaderMapIsPlaceholder[Platform] || GGlobalShaderTargetPlatform[Platform] != TargetPlatform)
	{
		// defer the deletion the current global shader map, delete the previous one if it is still valid
		delete GGlobalShaderMap_DeferredDeleteCopy[Platform];	// deleting null is Okay
		GGlobalShaderMap_DeferredDeleteCopy[Platform] = GGlobalShaderMap[Platform];
		GGlobalShaderMap[Platform] = nullptr;
		GGlobalShaderMapIsPlaceholder[Platform] = false;

		GGlobalShaderTargetPlatform[Platform] = TargetPlatform;

		// make sure we look for updated shader source files
		FlushShaderFileCache();
	}

	if (!GGlobalShaderMap[Platform] && GLoadGlobalShaderMapHook)
	{
		GLoadGlobalShaderMapHook(Platform);
	}

	return !GGlobalShaderMap[Platform];
}

// The part of CompileGlobalShaderMap and LoadGlobalShaderMapFromArchive after the map is filled.
static void FinishGlobalShaderMap(EShaderPlatform Platform, const ITargetPlatform* TargetPlatform, bool bLoadedFromCacheFile, bool bShaderMapIsBeingCompiled)
{
	// If any shaders weren't loaded, compile them now.
	VerifyGlobalShaders(Platform, TargetPlatform, bLoadedFromCacheFile);

	if (CreateShadersOnLoad() && Platform == GMaxRHIShaderPlatform)
	{
		GGlobalShaderMap[Platform]->BeginCreateAllShaders();
	}

	// While we're early in the game's startup, create certain global shaders that may be later created on random threads otherwise.
	if (!bShaderMapIsBeingCompiled && !GRHISupportsMultithreadedShaderCreation)
	{
		ENQUEUE_RENDER_COMMAND(CreateRecursiveShaders)([](FRHICommandListImmediate&)
		{
			CreateRecursiveShaders();
		});
	}
}

bool BeginLoadGlobalShaderMap(EShaderPlatform Platform, bool bRefreshShaderMap)
{
	return PrepareGlobalShaderMap(Platform, nullptr, bRefreshShaderMap);
}

void LoadGlobalShaderMapFromArchive(EShaderPlatform Platform, FArchive& Ar)
{
	LLM_SCOPE_RENDER_RESOURCE(TEXT("GlobalShaderMap"));
	DECLARE_SCOPE_CYCLE_COUNTER(TEXT("GetGlobalShaderMap"), STAT_GetGlobalShaderMap, STATGROUP_LoadTime);
	check(IsInGameThread());
	check(!GGlobalShaderMap[Platform]);

	VerifyShaderSourceFiles(Platform);
	GGlobalShaderMap[Platform] = new FGlobalShaderMap(Platform);
	GGlobalShaderMap[Platform]->LoadFromGlobalArchive(Ar);
	FinishGlobalShaderMap(Platform, nullptr, /*bLoadedFromCacheFile*/ true, /*bShaderMapIsBeingCompiled*/ false);
}

void CompileGlobalShaderMap(EShaderPlatform Platform, const ITargetPlatform* TargetPlatform, bool bRefreshShaderMap)
{
	LLM_SCOPE_RENDER_RESOURCE(TEXT("GlobalShaderMap"));

	// If the global shader map hasn't been created yet, create it.
	if (PrepareGlobalShaderMap(Platform, TargetPlatform, bRefreshShaderMap))
	{
		DECLARE_SCOPE_CYCLE_COUNTER(TEXT("GetGlobalShaderMap"), STAT_GetGlobalShaderMap, STATGROUP_LoadTime);
		// GetGlobalShaderMap is called the first time during startup in the main thread.
		check(IsInGameThread());

		FScopedSlowTask SlowTask(45, LOCTEXT("CreateGlobalShaderMap", "Creating Global Shader Map..."));

		// verify that all shader source files are intact
		SlowTask.EnterProgressFrame(20, LOCTEXT("VerifyShaderSourceFiles", "Verifying Global Shader source files..."));
		VerifyShaderSourceFiles(Platform);

		GGlobalShaderMap[Platform] = new FGlobalShaderMap(Platform);

		bool bShaderMapIsBeingCompiled = false;

		// The cooked cache file is not read here: EngineRuntime's LoadGlobalShaderMap reads it and calls LoadGlobalShaderMapFromArchive.
#if WITH_EDITOR
		const bool bAllowShaderCompiling = !FPlatformProperties::RequiresCookedData() && AllowShaderCompiling();
#else
		const bool bAllowShaderCompiling = false;
#endif

#if WITH_EDITOR
		if (bAllowShaderCompiling)
		{
			PrimeGlobalShaderSourceHashCache(Platform, TargetPlatform);
			
			// Ensure we've generated AutogenShaderHeaders.ush
			FShaderCompileUtilities::GenerateBrdfHeaders(Platform);

			// If we didn't find cooked shaders, we can try loading from the DDC or compiling them if supported by the current configuration
			FGlobalShaderMapId ShaderMapId(Platform, TargetPlatform);

			// If NoShaderDDC then don't check for a material the first time we encounter it to simulate
			// a cold DDC
			static bool bNoShaderDDC =
				FParse::Param(FCommandLine::Get(), TEXT("noshaderddc")) || 
				FParse::Param(FCommandLine::Get(), TEXT("noglobalshaderddc"));

			const bool bTempNoShaderDDC = bNoShaderDDC;

			{
				using namespace UE::DerivedData;

				int32 BufferIndex = 0;
				TArray<FCacheGetRequest> Requests;

				// Submit DDC requests.
				SlowTask.EnterProgressFrame(12.5f, LOCTEXT("SubmitDDCRequests", "Submitting global shader DDC Requests..."));
				for (const auto& ShaderFilenameDependencies : ShaderMapId.GetShaderFilenameToDependeciesMap())
				{
					FCacheGetRequest& Request = Requests.AddDefaulted_GetRef();
					Request.Name = GetGlobalShaderMapName(ShaderMapId, Platform, ShaderFilenameDependencies.Key);
					Request.Key = GetGlobalShaderMapKey(ShaderMapId, Platform, TargetPlatform, ShaderFilenameDependencies.Value);
					Request.Policy = UE::Shaders::Internal::ApplyCachePolicy(ECachePolicy::Default);
					Request.UserData = uint64(BufferIndex);
					++BufferIndex;

					if (UNLIKELY(ShouldDumpShaderDDCKeys()))
					{
						const FString DataKey = FString(GetGlobalShaderMapKeyString(ShaderMapId, Platform, ShaderFilenameDependencies.Value));
						// For global shaders, we dump the key multiple times (once for each shader type) so they will live on disk alongside
						// other shader debug artifacts.
						for (const FShaderTypeDependency& ShaderTypeDependency : ShaderFilenameDependencies.Value)
						{
							const FShaderType* ShaderType = FindShaderTypeByName(ShaderTypeDependency.ShaderTypeName);
							TStringBuilder<128> GroupNameBuilder;
							GroupNameBuilder << TEXT("Global");
							FPathViews::Append(GroupNameBuilder, ShaderType->GetName());
							DumpShaderDDCKeyToFile(Platform, ShaderMapId.WithEditorOnly(), GroupNameBuilder.ToString(), DataKey);
						}
					}
				}

				int32 DDCHits = 0;
				int32 DDCMisses = 0;

				// Process finished DDC requests.
				SlowTask.EnterProgressFrame(12.5f, LOCTEXT("ProcessDDCRequests", "Processing global shader DDC requests..."));
				TArray<FShaderCacheLoadContext> GlobalShaderMapLoads;
				GlobalShaderMapLoads.Reserve(Requests.Num());
				const FName ShaderFormat = LegacyShaderPlatformToShaderFormat(Platform);
				for (int32 SlotIndex = 0; SlotIndex < Requests.Num(); ++SlotIndex)
				{
					GlobalShaderMapLoads.Emplace(ShaderFormat);
				}
				{
					COOK_STAT(auto Timer = GlobalShaderCookStats::UsageStats.TimeSyncWork());
					COOK_STAT(Timer.TrackCyclesOnly());
					const EPriority Priority = EPriority::Blocking;
					FRequestOwner BlockingOwner(Priority);
					GetCache().Get(Requests, BlockingOwner, [&GlobalShaderMapLoads, &bTempNoShaderDDC, Priority](FCacheGetResponse&& Response)
					{
						if (bTempNoShaderDDC)
						{
							return;
						}
						if (Response.Status == EStatus::Ok)
						{
							GlobalShaderMapLoads[int32(Response.UserData)].ReadFromRecord(Response.Record, Priority);
						}
					});
					{
						TRACE_CPUPROFILER_EVENT_SCOPE(WaitForDDC);
						BlockingOwner.Wait();
					}
				}

				// Wait for any in-flight symbol fetches across all slots in a single batched Wait, then
				// downgrade slots whose symbols missed to cache misses by clearing ShaderObjectData (the
				// downstream HasData check below routes those slots to the compile path).
				{
					TArray<UE::Tasks::FTask> SymbolFetches;
					for (FShaderCacheLoadContext& Slot : GlobalShaderMapLoads)
					{
						Slot.AppendSymbolFetchTasks(SymbolFetches);
					}
					if (!SymbolFetches.IsEmpty())
					{
						UE::Tasks::Wait(SymbolFetches);
						for (FShaderCacheLoadContext& Slot : GlobalShaderMapLoads)
						{
							if (!Slot.AreAllSymbolFetchesValid())
							{
								Slot.ShaderObjectData.Reset();
							}
						}
					}
				}

				BufferIndex = 0;
				for (const auto& ShaderFilenameDependencies : ShaderMapId.GetShaderFilenameToDependeciesMap())
				{
					COOK_STAT(auto Timer = GlobalShaderCookStats::UsageStats.TimeSyncWork());
					if (GlobalShaderMapLoads[BufferIndex].ShaderObjectData)
					{
						GGlobalShaderMap[Platform]->AddSection(FGlobalShaderMapSection::CreateFromCache(GlobalShaderMapLoads[BufferIndex]));
						COOK_STAT(Timer.AddHit(int64(GlobalShaderMapLoads[BufferIndex].GetSerializedSize())));
						DDCHits++;
					}
					else
					{
						// it's a miss, but we haven't built anything yet. Save the counting until we actually have it built.
						COOK_STAT(Timer.TrackCyclesOnly());
						bShaderMapIsBeingCompiled = true;
						DDCMisses++;
					}
					++BufferIndex;
				}

				GShaderCompilerStats->AddDDCHit(DDCHits);
				GShaderCompilerStats->AddDDCMiss(DDCMisses);
			}
		}
#endif // WITH_EDITOR
		
		if (!bAllowShaderCompiling)
		{
			// Failed to load cooked shaders, and no support for compiling
			// Handle this gracefully and exit.
			const FString GlobalShaderCacheFilename = FPaths::GetRelativePathToRoot() / GetGlobalShaderCacheFilename(Platform);
			const FString SandboxPath = IFileManager::Get().ConvertToAbsolutePathForExternalAppForWrite(*GlobalShaderCacheFilename);
			// This can be too early to localize in some situations.
			const FText Message = FText::Format(NSLOCTEXT("Engine", "GlobalShaderCacheFileMissing", "The global shader cache file '{0}' is missing.\n\nYour application is built to load COOKED content. No COOKED content was found; This usually means you did not cook content for this build.\nIt also may indicate missing cooked data for a shader platform(e.g., OpenGL under Windows): Make sure your platform's packaging settings include this Targeted RHI.\n\nAlternatively build and run the UNCOOKED version instead."), FText::FromString(SandboxPath));
			if (FPlatformProperties::SupportsWindowedMode())
			{
				UE_LOGF(LogShaders, Error, "%ls", *Message.ToString());
				FMessageDialog::Open(EAppMsgType::Ok, Message);
				FPlatformMisc::RequestExit(false, TEXT("CompileGlobalShaderMap"));
				return;
			}
			else
			{
				UE_LOGF(LogShaders, Fatal, "%ls", *Message.ToString());
			}
		}

		FinishGlobalShaderMap(Platform, TargetPlatform, /*bLoadedFromCacheFile*/ false, bShaderMapIsBeingCompiled);
	}
}

void CompileGlobalShaderMap(EShaderPlatform Platform, bool bRefreshShaderMap)
{
	CompileGlobalShaderMap(Platform, nullptr, bRefreshShaderMap);
}

void CompileGlobalShaderMap(ERHIFeatureLevel::Type InFeatureLevel, bool bRefreshShaderMap)
{
	EShaderPlatform Platform = GShaderPlatformForFeatureLevel[InFeatureLevel];
	CompileGlobalShaderMap(Platform, nullptr, bRefreshShaderMap);
}

void CompileGlobalShaderMap(bool bRefreshShaderMap)
{
	CompileGlobalShaderMap(GMaxRHIFeatureLevel, bRefreshShaderMap);
}

void BeginRecompileGlobalShaders(const TArray<const FShaderType*>& OutdatedShaderTypes, const TArray<const FShaderPipelineType*>& OutdatedShaderPipelineTypes, EShaderPlatform ShaderPlatform, const ITargetPlatform* TargetPlatform, const FShaderCompilerFlags& InExtraCompilerFlags)
{
#if WITH_EDITOR
	if (!FPlatformProperties::RequiresCookedData())
	{
		// Flush pending accesses to the existing global shaders.
		FlushRenderingCommands();

		// Calling CompileGlobalShaderMap will force starting the compile jobs if the map is empty (by calling VerifyGlobalShaders)
		CompileGlobalShaderMap(ShaderPlatform, TargetPlatform, false);
		FGlobalShaderMap* GlobalShaderMap = GetGlobalShaderMap(ShaderPlatform);

		// Now check if there is any work to be done wrt outdates types
		if (OutdatedShaderTypes.Num() > 0 || OutdatedShaderPipelineTypes.Num() > 0)
		{
			VerifyGlobalShaders(ShaderPlatform, TargetPlatform, false, &OutdatedShaderTypes, &OutdatedShaderPipelineTypes, InExtraCompilerFlags);
		}
	}
#endif
}

void FinishRecompileGlobalShaders()
{
	// Block until global shaders have been compiled and processed
	GShaderCompileJobManager->ProcessAsyncResults(false, true);
}

#undef LOCTEXT_NAMESPACE
