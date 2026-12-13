// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Materials/MaterialShaderCompileJobManager.h"

#if WITH_EDITOR

#include "Cooker/CookDependency.h"
#include "GlobalShader.h"
#include "GlobalShaderMapCompiling.h"
#include "HAL/IConsoleManager.h"
#include "Logging/StructuredLog.h"
#include "MaterialShaderMapBuildPrivate.h"
#include "MaterialShared.h"
#include "Materials/MaterialShaderMapBuild.h"
#include "Misc/CoreMisc.h"
#include "Misc/PackageAccessTracking.h"
#include "Misc/PackageAccessTrackingOps.h"
#include "RenderingThread.h"
#include "ShaderCompiler/ShaderCompilerInternal.h"
#include "ShaderDiagnostics.h"

static TAutoConsoleVariable<bool> CVarMaterialShaderCompileLogErrorOnFailure(
	TEXT("r.MaterialShaderCompileLogErrorOnFailure"),
	false,
	TEXT("When enabled, when shader compile jobs for a material or material instance fail it will issue an Error instead of a Warning.\n")
	TEXT("Default: false"),
	ECVF_RenderThreadSafe);

static bool ShouldMaterialShaderCompileLogErrorOnFailure()
{
	return CVarMaterialShaderCompileLogErrorOnFailure.GetValueOnAnyThread();
}

static bool CheckSingleJob(const FShaderCompileJob& SingleJob, TArray<FString>& OutErrors)
{
	if (SingleJob.bSucceeded)
	{
		checkf(SingleJob.Output.ShaderCode.GetShaderCodeSize() > 0, TEXT("Abnormal shader code size for a successful job: %d bytes"), SingleJob.Output.ShaderCode.GetShaderCodeSize());
	}

	bool bSucceeded = SingleJob.bSucceeded;

	if (SingleJob.Key.ShaderType)
	{
		// Allow the shader validation to fail the compile if it sees any parameters bound that aren't supported.
		const bool bValidationResult = SingleJob.Key.ShaderType->ValidateCompiledResult(
			(EShaderPlatform)SingleJob.Input.Target.Platform,
			SingleJob.Output.ParameterMap,
			OutErrors);
		bSucceeded = bValidationResult && bSucceeded;
	}

	if (SingleJob.Key.VFType)
	{
		const int32 OriginalNumErrors = OutErrors.Num();

		// Allow the vertex factory to fail the compile if it sees any parameters bound that aren't supported
		SingleJob.Key.VFType->ValidateCompiledResult((EShaderPlatform)SingleJob.Input.Target.Platform, SingleJob.Output.ParameterMap, OutErrors);

		if (OutErrors.Num() > OriginalNumErrors)
		{
			bSucceeded = false;
		}
	}

	return bSucceeded;
};

FMaterialShaderCompileJobManager::~FMaterialShaderCompileJobManager()
{
	StopThreads();
}

void FMaterialShaderCompileJobManager::ProcessCompiledShaderMaps(
	TMap<int32, FShaderMapFinalizeResults>& CompiledShaderMaps, 
	float TimeBudget)
{
	// never process anything if not allowed, just in case
	if (!AllowShaderCompiling())
	{
		return;
	}

	TRACE_CPUPROFILER_EVENT_SCOPE(FMaterialShaderCompileJobManager::ProcessCompiledShaderMaps);
	// The shader maps finished here are not build inputs of the package in scope.
	UE_COOK_DISABLE_PACKAGE_ACCESS_TRACKING_SCOPED();

	TMap<TRefCountPtr<FMaterial>, TRefCountPtr<FMaterialShaderMap>> MaterialsToUpdate;
	TArray<TRefCountPtr<FMaterial>> MaterialsToReleaseCompilingId;

	// Process compiled shader maps in FIFO order, in case a shader map has been enqueued multiple times,
	// Which can happen if a material is edited while a background compile is going on
	for (TMap<int32, FShaderMapFinalizeResults>::TIterator ShaderMapResultIter(CompiledShaderMaps); ShaderMapResultIter; ++ShaderMapResultIter)
	{
		const uint32 CompilingId = ShaderMapResultIter.Key();

		FShaderMapFinalizeResults& CompileResults = ShaderMapResultIter.Value();
		TArray<FShaderCommonCompileJobPtr>& FinishedJobs = CompileResults.FinishedJobs;

		if (CompileResults.bSkipResultProcessing)
		{
			{
				FScopeLock Lock(&CompileQueueSection);
				for (FShaderCommonCompileJobPtr& Job : FinishedJobs)
				{
					ReleaseJob(Job);
				}
			}
			ShaderMapResultIter.RemoveCurrent();
			continue;
		}

		TRefCountPtr<FMaterialShaderMap> CompilingShaderMap = FMaterialShaderMap::FindCompilingShaderMap(CompilingId);

		if (CompilingShaderMap)
		{
			TArray<TRefCountPtr<FMaterial>>& MaterialDependencies = CompilingShaderMap->CompilingMaterialDependencies;
			FShaderDiagnosticInfo ErrorInfo(FinishedJobs);

			bool bSuccess = true;
			for (int32 JobIndex = 0; JobIndex < FinishedJobs.Num(); JobIndex++)
			{
				FShaderCommonCompileJob& CurrentJob = *FinishedJobs[JobIndex];

				if (FShaderCompileJob* SingleJob = CurrentJob.GetSingleShaderJob())
				{
					const bool bCheckSucceeded = CheckSingleJob(*SingleJob, ErrorInfo.UniqueErrors);
					bSuccess = bCheckSucceeded && bSuccess;
				}
				else if (FShaderPipelineCompileJob* PipelineJob = CurrentJob.GetShaderPipelineJob())
				{
					for (int32 Index = 0; Index < PipelineJob->StageJobs.Num(); ++Index)
					{
						const bool bCheckSucceeded = CheckSingleJob(*PipelineJob->StageJobs[Index], ErrorInfo.UniqueErrors);
						bSuccess = PipelineJob->StageJobs[Index]->bSucceeded && bCheckSucceeded && bSuccess;
					}
				}
				else
				{
					checkf(0, TEXT("FShaderCommonCompileJob::Type=%d is not a valid type for a shader compile job"), (int32)CurrentJob.Type);
				}
			}

			if (bSuccess)
			{
				int32 JobIndex = 0;
				if (FinishedJobs.Num() > 0)
				{
					UE::MaterialBuild::ProcessShaderMapCompilationResults(*CompilingShaderMap, FinishedJobs, JobIndex, TimeBudget);
					{
						FScopeLock Lock(&CompileQueueSection);
						for (int32 i = 0; i < JobIndex; ++i)
						{
							ReleaseJob(FinishedJobs[i]);
						}
					}
					FinishedJobs.RemoveAt(0, JobIndex);
				}
			}

			if (!bSuccess || FinishedJobs.Num() == 0)
			{
				ShaderMapResultIter.RemoveCurrent();
			}

			FMaterialShaderMap* ShaderMapToUseForRendering = nullptr;

			int32 NumIncompleteMaterials = 0;
			int32 MaterialIndex = 0;
			
			FMaterial* SingleMaterial = MaterialDependencies.Num() > 0 ? MaterialDependencies[0].GetReference() : nullptr;
			bool bRequiredComplete = false;

			while (MaterialIndex < MaterialDependencies.Num())
			{
				FMaterial* Material = MaterialDependencies[MaterialIndex];
				UE_COOK_STORE_LOGS_ON_PACKAGE_SCOPED(Material->GetOwnerFName());
				check(Material->GetGameThreadCompilingShaderMapId() == CompilingShaderMap->GetCompilingId());
				bRequiredComplete |= Material->IsRequiredComplete();

				//Material->RemoveOutstandingCompileId(ShaderMap->CompilingId);

				bool bReleaseCompilingId = false;

				// Only process results that still match the ID which requested a compile
				// This avoids applying shadermaps which are out of date and a newer one is in the async compiling pipeline
				if (Material->GetMaterialId() != CompilingShaderMap->GetShaderMapId().BaseMaterialId)
				{
					bReleaseCompilingId = true;
				}
				else if (bSuccess)
				{
					bool bIsComplete = CompilingShaderMap->IsComplete(Material, true) && (CompilingShaderMap->CompilingMaterialNumExternalDependencies == 0);

					// If running a cook, only process complete shader maps, as there's no rendering of partially complete shader maps to worry about.
					if (bIsComplete || IsRunningCookCommandlet() == false || bAllowForIncompleteShaderMaps)
					{
						if (Material->IsUsedForMaterialStats())
						{
							Material->SetGameThreadShaderMapForStats(CompilingShaderMap->AcquireFinalizedClone());
							Material->NotifyCompilationFinished();
						}
						else
						{
							if (ShaderMapToUseForRendering == nullptr)
							{
								// Make a clone of the compiling shader map to use for rendering
								// This will allow rendering to proceed with the clone, while async compilation continues to potentially update the compiling shader map
								double StartTime = FPlatformTime::Seconds();
								ShaderMapToUseForRendering = CompilingShaderMap->AcquireFinalizedClone();
								TimeBudget -= (FPlatformTime::Seconds() - StartTime);
							}

							MaterialsToUpdate.Add(Material, ShaderMapToUseForRendering);
						}
					}

					if (bIsComplete)
					{
						bReleaseCompilingId = true;
					}
					else
					{
						++NumIncompleteMaterials;
					}

					if (ErrorInfo.UniqueWarnings.Num() > 0)
					{
						const FName ShaderPlatformName = LegacyShaderPlatformToShaderFormat(CompilingShaderMap->GetShaderPlatform());
						if (ShouldShowShaderWarnings())
						{
							UE_LOGF(LogShaderCompilers, Warning, "Warnings while compiling Material %ls for platform %ls:",
								*Material->GetDebugName(), *ShaderPlatformName.ToString());
						}
						else
						{
							UE_LOGF(LogShaderCompilers, Display, "Diagnostic messages while compiling Material %ls for platform %ls:",
								*Material->GetDebugName(), *ShaderPlatformName.ToString());
						}

						for (const FString& UniqueWarning : ErrorInfo.UniqueWarnings)
						{
							// Use structured logs to avoid build machine string matching heuristic that will cause a cook to fail
							if (ShouldShowShaderWarnings())
							{
								UE_LOGFMT(LogShaderCompilers, Warning, "  {DiagnosticMessage}", UniqueWarning);
							}
							else
							{
								UE_LOGFMT(LogShaderCompilers, Display, "  {DiagnosticMessage}", UniqueWarning);
							}
						}
					}
				}
				else
				{
					bReleaseCompilingId = true;
					// Propagate error messages
					Material->CompileErrors = ErrorInfo.UniqueErrors;
					// Shader compiler errors have no owning expression, so pair each with a null entry as the translator does.
					Material->ErrorExpressions.Init(nullptr, Material->CompileErrors.Num());

					MaterialsToUpdate.Add(Material, nullptr);

					// When compilation is skipped no shader map can ever complete, so every material "fails" with nothing to
					// report; the material has no shaders rather than having failed to produce them. A job which genuinely
					// failed to preprocess in this mode still has diagnostics, and is still reported (and fatal) as usual.
					const bool bSkippedNotFailed = ShaderCompiler::IsPreprocessOnlyEnabled() && ErrorInfo.UniqueErrors.IsEmpty();
					if (!bSkippedNotFailed)
					{
						if (Material->IsDefaultMaterial())
						{
							FString ErrorString = FString::Printf(TEXT("Failed to compile default material %s!\n"), *Material->GetBaseMaterialPathName());

							// Log the errors unsuppressed before the fatal error, so it's always obvious from the log what the compile error was
							for (const FString& UniqueError : ErrorInfo.UniqueErrors)
							{
								ErrorString += FString::Printf(TEXT("%s\n\n"), *UniqueError);
							}

							if (AreShaderErrorsFatal())
							{
								// Assert if a default material could not be compiled, since there will be nothing for other failed materials to fall back on.
								UE_LOGF(LogShaderCompilers, Fatal, "\n%ls", *ErrorString);
							}
							else
							{
								UE_LOGF(LogShaderCompilers, Error, "\n%ls", *ErrorString);
							}
						}

						FString ErrorString = FString::Printf(TEXT("Failed to compile Material %s for platform %s, Default Material will be used in game.\n"),
							*Material->GetDebugName(), *LegacyShaderPlatformToShaderFormat(CompilingShaderMap->GetShaderPlatform()).ToString());

						for (const FString& UniqueError : ErrorInfo.UniqueErrors)
						{
							ErrorString += FString::Printf(TEXT("%s\n"), *UniqueError);
						}

						// Use structured logs to avoid build machine string matching heuristic that will cause a cook to fail
						if (ShouldMaterialShaderCompileLogErrorOnFailure())
						{
							UE_LOGFMT(LogShaderCompilers, Error, "{DiagnosticMessage}", ErrorString);
						}
						else
						{
							UE_LOGFMT(LogShaderCompilers, Warning, "{DiagnosticMessage}", ErrorString);
						}
					}
				}

				if (bReleaseCompilingId)
				{
					check(Material->GameThreadCompilingShaderMapId != 0u);
					Material->GameThreadCompilingShaderMapId = 0u;
					Material->GameThreadPendingCompilerEnvironment.SafeRelease();
					MaterialDependencies.RemoveAt(MaterialIndex);
					if (MaterialDependencies.Num() == 0 && CompilingShaderMap->CompilingMaterialNumExternalDependencies == 0)
					{
						UE::MaterialBuild::ReleaseShaderMapCompilingId(*CompilingShaderMap);
					}
					MaterialsToReleaseCompilingId.Add(Material);
				}
				else
				{
					++MaterialIndex;
				}
			}

			if (NumIncompleteMaterials == 0 && (IsMaterialMapDDCEnabled() || bRequiredComplete))
			{
				CompilingShaderMap->bCompiledSuccessfully = bSuccess;
				CompilingShaderMap->bCompilationFinalized = true;
				if (ShaderMapToUseForRendering)
				{
					// ShaderMapToUseForRendering is only initialized inside the loop over material dependencies,
					// so it's safe to assume that SingleMaterial has been set (a material is needed to construct 
					// the FMaterialShaderParameters struct which is in turn needed to build the DDC key).
					check(SingleMaterial != nullptr);
					ShaderMapToUseForRendering->bCompiledSuccessfully = true;
					ShaderMapToUseForRendering->bCompilationFinalized = true;
					if (ShaderMapToUseForRendering->bIsPersistent)
					{
						UE::MaterialBuild::SaveShaderMapToDDC(*ShaderMapToUseForRendering, FConservativeShaderParameters(SingleMaterial));
					}
				}

				UE::MaterialBuild::ReleaseShaderMapCompilingId(*CompilingShaderMap);
			}

			if (TimeBudget < 0)
			{
				break;
			}
		}
		else
		{
			if (CompilingId == GlobalShaderMapId)
			{
				ProcessCompiledGlobalShaders(FinishedJobs);
				OnGlobalShadersCompiled();
			}

			// ShaderMap was removed from compiling list or is being used by another type of shader map which is maintaining a reference
			// to the results, either way the job can be released
			{
				FScopeLock Lock(&CompileQueueSection);
				for (FShaderCommonCompileJobPtr& Job : FinishedJobs)
				{
					ReleaseJob(Job);
				}
			}
			ShaderMapResultIter.RemoveCurrent();
		}
	}

	if (MaterialsToReleaseCompilingId.Num() > 0)
	{
		ENQUEUE_RENDER_COMMAND(ReleaseCompilingShaderMapIds)([MaterialsToReleaseCompilingId = MoveTemp(MaterialsToReleaseCompilingId)](FRHICommandListImmediate& RHICmdList)
		{
			for (FMaterial* Material : MaterialsToReleaseCompilingId)
			{
				check(Material->RenderingThreadCompilingShaderMapId != 0u);
				Material->RenderingThreadCompilingShaderMapId = 0u;
				Material->RenderingThreadPendingCompilerEnvironment.SafeRelease();
			}
		});
	}

	if (MaterialsToUpdate.Num() > 0)
	{
		OnMaterialShaderMapsUpdated(MaterialsToUpdate);
	}

	UpdateNumRemainingAssets();
}

void FMaterialShaderCompileJobManager::ApplyMaterialShaderMaps(TMap<TRefCountPtr<FMaterial>, TRefCountPtr<FMaterialShaderMap>>& MaterialsToUpdate, uint64 MaterialUpdateID)
{
	FMaterial::SetShaderMapsOnMaterialResources(MaterialsToUpdate, MaterialUpdateID);

	for (const auto& It : MaterialsToUpdate)
	{
		It.Key->NotifyCompilationFinished();
	}
}

const TCHAR* FMaterialShaderCompileJobManager::GetCompilingShaderMapName(int32 ShaderMapId, bool& bOutSpecialEngineMaterial) const
{
	if (const FMaterialShaderMap* ShaderMap = FMaterialShaderMap::FindCompilingShaderMap(ShaderMapId))
	{
		for (const FMaterial* Material : ShaderMap->CompilingMaterialDependencies)
		{
			if (Material->IsSpecialEngineMaterial())
			{
				bOutSpecialEngineMaterial = true;
				break;
			}
		}
		return ShaderMap->GetFriendlyName();
	}
	return nullptr;
}

#endif // WITH_EDITOR
