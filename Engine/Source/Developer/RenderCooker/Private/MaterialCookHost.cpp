// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Materials/IMaterialCookHost.h"

#if WITH_EDITOR

#include "Algo/Sort.h"
#include "Async/SharedLock.h"
#include "Async/UniqueLock.h"
#include "BuildSettings.h"
#include "Cooker/CookDependency.h"
#include "Cooker/CookEvents.h"
#include "HAL/FileManager.h"
#include "Interfaces/ITargetPlatform.h"
#include "MaterialCachedData.h"
#include "MaterialDomain.h"
#include "Materials/IMaterialBuildHost.h"
#include "Materials/Material.h"
#include "Materials/MaterialFunctionInterface.h"
#include "Materials/MaterialInstance.h"
#include "Materials/MaterialInterfaceCookData.h"
#include "Materials/MaterialParameterCollection.h"
#include "Materials/MaterialShaderMapBuild.h"
#include "MaterialShared.h"
#include "Misc/App.h"
#include "Misc/OutputDeviceArchiveWrapper.h"
#include "Misc/PackageAccessTracking.h"
#include "Misc/Paths.h"
#include "Misc/ScopeExit.h"
#include "ProfilingDebugging/LoadTimeTracker.h"
#include "RenderAssetsLogs.h"
#include "ShaderCodeLibrary.h"
#include "ShaderCompileJobManager.h"
#include "String/ParseTokens.h"
#include "UObject/EditorObjectVersion.h"
#include "UObject/Package.h"
#include "UObject/ReleaseObjectVersion.h"

namespace UE::Materials::Private
{

struct FMaterialCookAccess
{
	static void CacheResourceShadersForCooking(UMaterial& Material, EShaderPlatform ShaderPlatform, TArray<FMaterialResourceForCooking>& OutCachedMaterialResources, const ITargetPlatform* TargetPlatform, bool bBlocking)
	{
		IMaterialBuildHost& BuildHost = GetMaterialBuildHost();
		const bool bAddedResourceCacheOwner = BuildHost.AsyncCache_EnterResourceCacheScope(Material);
		ON_SCOPE_EXIT { BuildHost.AsyncCache_LeaveResourceCacheScope(Material, bAddedResourceCacheOwner); };
		BuildHost.AsyncCache_PrepareForResourceCache(Material, false);

		// Only new resources need to have CacheShaders() called on them, whereas OutCachedMaterialResources
		// may already contain resources for another shader platform
		TArray<FMaterialResource*> NewResourcesToCache;
		Material.GetNewResources(ShaderPlatform, NewResourcesToCache);

		// The editor needs to block if the caching call comes from cook on the fly, where the polling mechanisms are not active.
		// This is important so that the jobs finish and the CacheShadersCompletion() callback is triggered via FinishCacheShaders()!
		if (bBlocking)
		{
			Material.CacheShadersForResources(ShaderPlatform, NewResourcesToCache, EMaterialShaderPrecompileMode::Background, TargetPlatform);
		}
		else
		{
			// For cooking, we can call the begin function and it will be completed as part of the polling mechanism.
			Material.BeginCacheShadersForResources(ShaderPlatform, NewResourcesToCache, EMaterialShaderPrecompileMode::Background, TargetPlatform);
		}

		OutCachedMaterialResources.Reserve(OutCachedMaterialResources.Num() + NewResourcesToCache.Num());
		for (FMaterialResource* Resource : NewResourcesToCache)
		{
			OutCachedMaterialResources.Add({ Resource, ShaderPlatform });
		}
	}
};

struct FMaterialInstanceCookAccess
{
	static void BeginCacheForCookedPlatformData(UMaterialInstance& Instance, const ITargetPlatform* TargetPlatform)
	{
		LLM_SCOPE(ELLMTag::Materials);
		FMaterialInterfaceCookData& CookData = Instance.GetPartial<FMaterialInterfaceCookData>();
		if (!CookData.CachedMaterialResourcesForCooking.Contains(TargetPlatform))
		{
			{
				UE::TUniqueLock Lock(CookData.CachedMaterialResourcesForCookingMutex);
				CookData.CachedMaterialResourcesForCooking.Add(TargetPlatform);
			}

			TArray<FName> DesiredShaderFormats;
			TargetPlatform->GetAllTargetedShaderFormats(DesiredShaderFormats);

			GetCmdLineFilterShaderFormats(DesiredShaderFormats);

			TArray<FMaterialResourceForCooking> NewResources;
			for (int32 FormatIndex = 0; FormatIndex < DesiredShaderFormats.Num(); FormatIndex++)
			{
				const EShaderPlatform TargetShaderPlatform = ShaderFormatToLegacyShaderPlatform(DesiredShaderFormats[FormatIndex]);

				Instance.CacheResourceShadersForCooking(TargetShaderPlatform, NewResources,
					EMaterialShaderPrecompileMode::Background, TargetPlatform);
			}

			if (!NewResources.IsEmpty())
			{
				UE::TUniqueLock Lock(CookData.CachedMaterialResourcesForCookingMutex);
				CookData.CachedMaterialResourcesForCooking.FindOrAdd(TargetPlatform).Append(MoveTemp(NewResources));
			}
		}
	}

	static bool IsCachedCookedPlatformDataLoaded(UMaterialInstance& Instance, const ITargetPlatform* TargetPlatform)
	{
		LLM_SCOPE(ELLMTag::Materials);

		if (UE_LOG_ACTIVE(LogMaterial, VeryVerbose))
		{
			TStringBuilder<2048> CookStateInfo;
			Instance.AppendCompileStateDebugInfo(CookStateInfo);
			UE_LOGF(LogMaterial, VeryVerbose, "MaterialInstance [%ls] Cook State:", *Instance.GetName());

			UE::String::ParseTokens(CookStateInfo.ToView(), TEXT('\n'),
				[](FStringView Line)
				{
					UE_LOGF(LogMaterial, VeryVerbose, "%.*ls", Line.Len(), Line.GetData());
				}, UE::String::EParseTokensOptions::SkipEmpty);
		}

		const TArray<FMaterialResourceForCooking>* CachedMaterialResourcesForPlatform = Instance.GetPartial<FMaterialInterfaceCookData>().CachedMaterialResourcesForCooking.Find(TargetPlatform);
		if (CachedMaterialResourcesForPlatform != NULL)
		{
			for (const FMaterialResourceForCooking& MaterialResource : *CachedMaterialResourcesForPlatform)
			{
				if (MaterialResource.Resource->IsCompilationFinished() == false)
				{
					return false;
				}
			}

			return true;
		}
		return false;
	}

	static void ClearCachedCookedPlatformData(UMaterialInstance& Instance, const ITargetPlatform* TargetPlatform)
	{
		FMaterialInterfaceCookData& CookData = Instance.GetPartial<FMaterialInterfaceCookData>();
		TArray<TRefCountPtr<FMaterialResource>> MaterialsToDelete;
		{
			TArray<FMaterialResourceForCooking> CachedMaterialResourcesForPlatform;
			{
				UE::TUniqueLock Lock(CookData.CachedMaterialResourcesForCookingMutex);
				CookData.CachedMaterialResourcesForCooking.RemoveAndCopyValue(TargetPlatform, CachedMaterialResourcesForPlatform);
			}
			MaterialsToDelete.Reserve(CachedMaterialResourcesForPlatform.Num());
			for (FMaterialResourceForCooking& MaterialToDelete : CachedMaterialResourcesForPlatform)
			{
				MaterialsToDelete.Add(MoveTemp(MaterialToDelete.Resource));
			}
		}
		FMaterial::DeferredDeleteArray(MaterialsToDelete);
	}

	static void ClearAllCachedCookedPlatformData(UMaterialInstance& Instance)
	{
		FMaterialInterfaceCookData& CookData = Instance.GetPartial<FMaterialInterfaceCookData>();
		TMap<const ITargetPlatform*, TArray<FMaterialResourceForCooking>> ResourcesToClear;
		{
			UE::TUniqueLock Lock(CookData.CachedMaterialResourcesForCookingMutex);
			ResourcesToClear = MoveTemp(CookData.CachedMaterialResourcesForCooking);
			CookData.CachedMaterialResourcesForCooking.Empty();
		}

		TArray<TRefCountPtr<FMaterialResource>> MaterialsToDelete;
		for (TPair<const ITargetPlatform*, TArray<FMaterialResourceForCooking>>& It : ResourcesToClear)
		{
			MaterialsToDelete.Reserve(MaterialsToDelete.Num() + It.Value.Num());
			for (FMaterialResourceForCooking& MaterialToDelete : It.Value)
			{
				MaterialsToDelete.Add(MoveTemp(MaterialToDelete.Resource));
			}
		}
		FMaterial::DeferredDeleteArray(MaterialsToDelete);
	}

	static void AppendCompileStateDebugInfo(const UMaterialInstance& Instance, FStringBuilderBase& OutDebugInfo)
	{
		if (Instance.bHasStaticPermutationResource)
		{
			bool bAnyResources = false;
			const FMaterialInterfaceCookData& CookData = Instance.GetPartial<FMaterialInterfaceCookData>();
			if (!CookData.CachedMaterialResourcesForCooking.IsEmpty())
			{
				for (auto Iter = CookData.CachedMaterialResourcesForCooking.CreateConstIterator(); Iter; ++Iter)
				{
					for (const FMaterialResourceForCooking& CookResource : Iter.Value())
					{
						OutDebugInfo << "Resource for platform " << LexToString(CookResource.Platform) << ", IsCachingShaders=" << (CookResource.Resource->IsCachingShaders() ? "true" : "false") << "\n";
						bAnyResources = true;
						CookResource.Resource->AppendCompileStateDebugInfo(OutDebugInfo);
					}
				}
			}

			if (!bAnyResources)
			{
				OutDebugInfo << "No resources created\n";
			}
		}
		else
		{
			check(Instance.Parent);
			Instance.Parent->AppendCompileStateDebugInfo(OutDebugInfo);
		}
	}

	static void OnCookEvent(UMaterialInstance& Instance, UE::Cook::ECookEvent CookEvent, UE::Cook::FCookEventContext& CookContext)
	{
		if (CookEvent == UE::Cook::ECookEvent::PlatformCookDependencies && CookContext.IsCooking())
		{
			const ITargetPlatform* TargetPlatform = CookContext.GetTargetPlatform();
			check(TargetPlatform);
			TArray<FMaterialResourceForCooking>* Resources = Instance.GetPartial<FMaterialInterfaceCookData>().CachedMaterialResourcesForCooking.Find(TargetPlatform);
			UE::MaterialInterface::Private::RecordMaterialDependenciesForCook(CookContext,
				Resources ? *Resources : TArray<FMaterialResourceForCooking>());

			UMaterialInterface* EffectiveParent = Instance.Parent ? Instance.Parent.Get() : UMaterial::GetDefaultMaterial(MD_Surface);
			if (EffectiveParent && EffectiveParent->GetPackage() != Instance.GetPackage())
			{
				CookContext.AddLoadBuildDependency(UE::Cook::FCookDependency::TransitiveBuild(
					EffectiveParent->GetPackage()->GetFName()));
			}

			const FName OwnPackageName = Instance.GetPackage()->GetFName();
			for (const FScalarParameterValue& ScalarParam : Instance.ScalarParameterValues)
			{
				if (ScalarParam.AtlasData.bIsUsedAsAtlasPosition)
				{
					const FName AtlasPackageName = ScalarParam.AtlasData.Atlas.ToSoftObjectPath().GetLongPackageFName();
					const FName CurvePackageName = ScalarParam.AtlasData.Curve.ToSoftObjectPath().GetLongPackageFName();
					for (const FName PackageName : { AtlasPackageName, CurvePackageName })
					{
						if (!PackageName.IsNone() && PackageName != OwnPackageName)
						{
							CookContext.AddLoadBuildDependency(UE::Cook::FCookDependency::Package(PackageName));
						}
					}
				}
			}

			if (Instance.bHasStaticPermutationResource)
			{
				UE_COOK_DISABLE_PACKAGE_ACCESS_TRACKING_SCOPED();
				TArray<FName, TInlineAllocator<16>> DependencyPackages;
				auto AddPackageOf = [&OwnPackageName, &DependencyPackages](const UObject* Object)
				{
					if (Object)
					{
						const FName PackageName = Object->GetPackage()->GetFName();
						if (PackageName != OwnPackageName)
						{
							DependencyPackages.AddUnique(PackageName);
						}
					}
				};

				TSet<const UMaterialInterface*, DefaultKeyFuncs<const UMaterialInterface*>, TInlineSetAllocator<8>> VisitedAncestors;
				for (const UMaterialInterface* Ancestor = EffectiveParent; Ancestor;)
				{
					bool bAlreadyVisited = false;
					VisitedAncestors.Add(Ancestor, &bAlreadyVisited);
					if (bAlreadyVisited)
					{
						break;
					}
					AddPackageOf(Ancestor);
					const UMaterialInstance* AncestorInstance = Cast<UMaterialInstance>(Ancestor);
					Ancestor = AncestorInstance ? AncestorInstance->Parent.Get() : nullptr;
				}

				const FMaterialCachedExpressionData& ExpressionData = Instance.GetCachedExpressionData();
				for (const FMaterialFunctionInfo& Info : ExpressionData.FunctionInfos)
				{
					AddPackageOf(Info.Function);
				}
				for (const FMaterialParameterCollectionInfo& Info : ExpressionData.ParameterCollectionInfos)
				{
					AddPackageOf(Info.ParameterCollection);
				}

				for (FName DependencyPackage : DependencyPackages)
				{
					CookContext.AddLoadBuildDependency(UE::Cook::FCookDependency::Package(DependencyPackage));
				}
			}
		}
	}

	static void SaveShaderStableKeysInner(UMaterialInstance& Instance, const ITargetPlatform* TP, const FStableShaderKeyAndValue& InSaveKeyVal)
	{
		if (Instance.bHasStaticPermutationResource)
		{
			FStableShaderKeyAndValue SaveKeyVal(InSaveKeyVal);
			// Child material instances call this while saving their own package, possibly on a save thread
			const FMaterialInterfaceCookData& CookData = Instance.GetPartial<FMaterialInterfaceCookData>();
			UE::TSharedLock Lock(CookData.CachedMaterialResourcesForCookingMutex);
			const TArray<FMaterialResourceForCooking>* MatRes = CookData.CachedMaterialResourcesForCooking.Find(TP);
			if (MatRes)
			{
				for (const FMaterialResourceForCooking& Mat : *MatRes)
				{
					if (Mat.Resource)
					{
						Mat.Resource->SaveShaderStableKeys(SaveKeyVal);
					}
				}
			}
		}
		else if (Instance.Parent)
		{
			Instance.Parent->SaveShaderStableKeysInner(TP, InSaveKeyVal);
		}
	}
};

static struct FMaterialCookHost final : IMaterialCookHost
{
	FMaterialCookHost()
	{
		SetMaterialCookHost(this);
	}

	virtual void IncrementMaterialCookStat() override
	{
		if (GShaderCompilerStats)
		{
			GShaderCompilerStats->IncrementMaterialCook();
		}
	}

	virtual void HashMaterialStaticClassDependenciesForCook(FAppendToClassSchemaContext& Context) override
	{
		UE::MaterialInterface::Private::HashMaterialStaticClassDependenciesForCook(Context);
	}

	virtual void GetCookedCacheMaterialResources(const UMaterialInterface& Material, TArray<const FMaterialResource*, TInlineAllocator<4>>& OutResources) override
	{
		const FMaterialInterfaceCookData& CookData = Material.GetPartial<FMaterialInterfaceCookData>();
		UE::TSharedLock Lock(CookData.CachedMaterialResourcesForCookingMutex);
		for (const TPair<const ITargetPlatform*, TArray<FMaterialResourceForCooking>>& It : CookData.CachedMaterialResourcesForCooking)
		{
			for (const FMaterialResourceForCooking& ResourceForCooking : It.Value)
			{
				if (ResourceForCooking.Resource)
				{
					OutResources.Add(ResourceForCooking.Resource.GetReference());
				}
			}
		}
	}

	virtual void SerializeInlineShaderMapsForCook(UMaterialInterface& Material, FArchive& Ar, TArray<FMaterialResource>& OutLoadedResources) override
	{
		LLM_SCOPE(ELLMTag::Shaders);
		SCOPED_LOADTIMER(SerializeInlineShaderMaps);

		Ar.UsingCustomVersion(FEditorObjectVersion::GUID);
		Ar.UsingCustomVersion(FReleaseObjectVersion::GUID);

		if (Ar.IsSaving())
		{
			FMaterialInterfaceCookData& CookData = Material.GetPartial<FMaterialInterfaceCookData>();
			UE::TSharedLock CookingResourcesLock(CookData.CachedMaterialResourcesForCookingMutex);

			int32 NumResourcesToSave = 0;
			const TArray<FMaterialResourceForCooking>* MaterialResourcesToSavePtr = nullptr;
			if (Ar.IsCooking() && Ar.IsPersistent() && !Ar.IsObjectReferenceCollector() && !Ar.ShouldSkipBulkData())
			{
				MaterialResourcesToSavePtr = CookData.CachedMaterialResourcesForCooking.Find(Ar.CookingTarget());
				check(MaterialResourcesToSavePtr != nullptr || Ar.GetLinker() == nullptr);
				if (MaterialResourcesToSavePtr != nullptr)
				{
					NumResourcesToSave = MaterialResourcesToSavePtr->Num();
				}
			}

			Ar << NumResourcesToSave;

			if (MaterialResourcesToSavePtr && NumResourcesToSave > 0)
			{
				FMaterialResourceMemoryWriter ResourceAr(Ar);
				for (const FMaterialResourceForCooking& ResourceForCooking : *MaterialResourcesToSavePtr)
				{
					FMaterialResource& Resource = *ResourceForCooking.Resource;
					FMaterialResourceWriteScope Scope(&ResourceAr, Resource);
					Resource.SerializeInlineShaderMap(ResourceAr);
				}
			}
		}
		else if (Ar.IsLoading())
		{
			int32 NumLoadedResources = 0;
			Ar << NumLoadedResources;

			if (NumLoadedResources > 0)
			{
				ERHIFeatureLevel::Type FeatureLevel = ERHIFeatureLevel::Num;
				EMaterialQualityLevel::Type QualityLevel = EMaterialQualityLevel::Num;
				OutLoadedResources.Empty(NumLoadedResources);
				FMaterialResourceProxyReader ResourceAr(Ar, FeatureLevel, QualityLevel);
				for (int32 ResourceIndex = 0; ResourceIndex < NumLoadedResources; ++ResourceIndex)
				{
					FMaterialResource& LoadedResource = OutLoadedResources[OutLoadedResources.AddDefaulted()];
					LoadedResource.SerializeInlineShaderMap(ResourceAr, NAME_None);
				}
			}
		}
	}

	virtual void AddCookedMaterialResourceReferences(UMaterial& Material, FReferenceCollector& Collector) override
	{
		for (TPair<const ITargetPlatform*, TArray<FMaterialResourceForCooking>>& It : Material.GetPartial<FMaterialInterfaceCookData>().CachedMaterialResourcesForCooking)
		{
			for (FMaterialResourceForCooking& CurrentResource : It.Value)
			{
				if (CurrentResource.Resource)
				{
					CurrentResource.Resource->AddReferencedObjects(Collector);
				}
			}
		}

	}

	virtual void DumpCookedMaterialResourcesDebugInfo(const UMaterialInterface& Material, FOutputDevice& OutputDevice) override
	{
		for (const TPair<const ITargetPlatform*, TArray<FMaterialResourceForCooking>>& It : Material.GetPartial<FMaterialInterfaceCookData>().CachedMaterialResourcesForCooking)
		{
			for (const FMaterialResourceForCooking& ResourceForCooking : It.Value)
			{
				ResourceForCooking.Resource->DumpDebugInfo(OutputDevice);
			}
		}
	}

	virtual void Material_OnCookEvent(UMaterial& Material, UE::Cook::ECookEvent CookEvent, UE::Cook::FCookEventContext& CookContext) override
	{
		if (CookEvent == UE::Cook::ECookEvent::PlatformCookDependencies && CookContext.IsCooking())
		{
			const ITargetPlatform* TargetPlatform = CookContext.GetTargetPlatform();
			check(TargetPlatform);

			TArray<FMaterialResourceForCooking>* Resources = Material.GetPartial<FMaterialInterfaceCookData>().CachedMaterialResourcesForCooking.Find(TargetPlatform);
			UE::MaterialInterface::Private::RecordMaterialDependenciesForCook(CookContext,
				Resources ? *Resources : TArray<FMaterialResourceForCooking>());

			// Functions (nested ones included) and collections feed the shader map and parameter GUIDs; declare them, since
			// the recorded shader map id is not re-read at key time.
			{
				UE_COOK_DISABLE_PACKAGE_ACCESS_TRACKING_SCOPED();
				const FName PackageName = Material.GetPackage()->GetFName();
				TArray<FName, TInlineAllocator<16>> DependencyPackages;
				const FMaterialCachedExpressionData& CachedData = Material.GetCachedExpressionData();
				for (const FMaterialFunctionInfo& Info : CachedData.FunctionInfos)
				{
					if (Info.Function && Info.Function->GetPackage()->GetFName() != PackageName)
					{
						DependencyPackages.AddUnique(Info.Function->GetPackage()->GetFName());
					}
				}
				for (const FMaterialParameterCollectionInfo& Info : CachedData.ParameterCollectionInfos)
				{
					if (Info.ParameterCollection && Info.ParameterCollection->GetPackage()->GetFName() != PackageName)
					{
						DependencyPackages.AddUnique(Info.ParameterCollection->GetPackage()->GetFName());
					}
				}
				Algo::Sort(DependencyPackages, FNameLexicalLess());
				for (FName DependencyPackage : DependencyPackages)
				{
					CookContext.AddLoadBuildDependency(UE::Cook::FCookDependency::Package(DependencyPackage));
				}
			}
		}
	}

	virtual void Material_BeginCacheForCookedPlatformData(UMaterial& Material, const ITargetPlatform* TargetPlatform) override
	{
		LLM_SCOPE(ELLMTag::Materials);
		FMaterialInterfaceCookData& CookData = Material.GetPartial<FMaterialInterfaceCookData>();
		if (!CookData.CachedMaterialResourcesForCooking.Contains(TargetPlatform))
		{
			TArray<FName> DesiredShaderFormats;
			TargetPlatform->GetAllTargetedShaderFormats(DesiredShaderFormats);
			GetCmdLineFilterShaderFormats(DesiredShaderFormats);

			{
				UE::TUniqueLock Lock(CookData.CachedMaterialResourcesForCookingMutex);
				CookData.CachedMaterialResourcesForCooking.Add(TargetPlatform);
			}

			// Begin caching shaders for all the shader formats that the cooking target requires, then publish the material
			// resources being compiled into CachedMaterialResourcesForCooking in one step
			TArray<FMaterialResourceForCooking> NewResources;
			for (int32 FormatIndex = 0; FormatIndex < DesiredShaderFormats.Num(); FormatIndex++)
			{
				const EShaderPlatform LegacyShaderPlatform = ShaderFormatToLegacyShaderPlatform(DesiredShaderFormats[FormatIndex]);
				Material.CacheResourceShadersForCooking(LegacyShaderPlatform, NewResources, TargetPlatform);
			}

			UE::TUniqueLock Lock(CookData.CachedMaterialResourcesForCookingMutex);
			CookData.CachedMaterialResourcesForCooking.FindOrAdd(TargetPlatform).Append(MoveTemp(NewResources));
		}
	}

	virtual bool Material_IsCachedCookedPlatformDataLoaded(UMaterial& Material, const ITargetPlatform* TargetPlatform) override
	{
		LLM_SCOPE(ELLMTag::Materials);
		const TArray<FMaterialResourceForCooking>* CachedMaterialResourcesForPlatform = Material.GetPartial<FMaterialInterfaceCookData>().CachedMaterialResourcesForCooking.Find(TargetPlatform);

		if (UE_LOG_ACTIVE(LogMaterial, VeryVerbose))
		{
			TStringBuilder<2048> CookStateInfo;
			Material.AppendCompileStateDebugInfo(CookStateInfo);
			UE_LOGF(LogMaterial, VeryVerbose, "Material [%ls] Cook State:", *Material.GetName());

			UE::String::ParseTokens(CookStateInfo.ToView(), TEXT('\n'),
				[](FStringView Line)
				{
					UE_LOGF(LogMaterial, VeryVerbose, "%.*ls", Line.Len(), Line.GetData());
				}, UE::String::EParseTokensOptions::SkipEmpty);
		}

		// this should always succeed if BeginCacheForCookedPlatformData is called first
		if (CachedMaterialResourcesForPlatform != nullptr)
		{
			for (const FMaterialResourceForCooking& MaterialResource : *CachedMaterialResourcesForPlatform)
			{
				if (MaterialResource.Resource->IsCompilationFinished() == false)
				{
					return false;
				}
			}
			return true;
		}
		return false;
	}

	virtual void Material_ClearCachedCookedPlatformData(UMaterial& Material, const ITargetPlatform* TargetPlatform) override
	{
		if (GIsBuildMachine)
		{
			// Dump debug info for the DefaultMaterial.
			TRACE_CPUPROFILER_EVENT_SCOPE(DumpDebugShaderInfoDefaultMaterial);

			if (Material.IsDefaultMaterial() && Material.MaterialDomain == EMaterialDomain::MD_Surface)
			{
				// Make the file in the automation directory so it will be uploaded as a build artifact.
				const FString Filename = FString::Printf(TEXT("%s%s-%s-%s.csv"), FApp::GetProjectName(), BuildSettings::GetBuildVersion(), *Material.GetName(), *FDateTime::Now().ToString());
				const FString FilenameFull = FPaths::Combine(*FPaths::EngineDir(), TEXT("Programs"), TEXT("AutomationTool"), TEXT("Saved"), TEXT("Logs"), Filename);

				if (FArchive* FileArchive = IFileManager::Get().CreateDebugFileWriter(*FilenameFull))
				{
					FOutputDeviceArchiveWrapper Wrapper(FileArchive);
					Material.DumpDebugInfo(Wrapper);
					FileArchive->Close();
					delete FileArchive;
				}
			}
		}

		FMaterialInterfaceCookData& CookData = Material.GetPartial<FMaterialInterfaceCookData>();
		TArray<TRefCountPtr<FMaterialResource>> MaterialsToDelete;
		{
			TArray<FMaterialResourceForCooking> CachedMaterialResourcesForPlatform;
			{
				UE::TUniqueLock Lock(CookData.CachedMaterialResourcesForCookingMutex);
				CookData.CachedMaterialResourcesForCooking.RemoveAndCopyValue(TargetPlatform, CachedMaterialResourcesForPlatform);
			}
			MaterialsToDelete.Reserve(CachedMaterialResourcesForPlatform.Num());
			for (FMaterialResourceForCooking& MaterialToDelete : CachedMaterialResourcesForPlatform)
			{
				MaterialsToDelete.Add(MoveTemp(MaterialToDelete.Resource));
			}
		}
		FMaterial::DeferredDeleteArray(MaterialsToDelete);
	}

	virtual void Material_ClearAllCachedCookedPlatformData(UMaterial& Material) override
	{
		FMaterialInterfaceCookData& CookData = Material.GetPartial<FMaterialInterfaceCookData>();
		TMap<const ITargetPlatform*, TArray<FMaterialResourceForCooking>> ResourcesToClear;
		{
			UE::TUniqueLock Lock(CookData.CachedMaterialResourcesForCookingMutex);
			ResourcesToClear = MoveTemp(CookData.CachedMaterialResourcesForCooking);
			CookData.CachedMaterialResourcesForCooking.Empty();
		}

		TArray<TRefCountPtr<FMaterialResource>> MaterialsToDelete;
		for (TPair<const ITargetPlatform*, TArray<FMaterialResourceForCooking>>& It : ResourcesToClear)
		{
			MaterialsToDelete.Reserve(MaterialsToDelete.Num() + It.Value.Num());
			for (FMaterialResourceForCooking& MaterialToDelete : It.Value)
			{
				MaterialsToDelete.Add(MoveTemp(MaterialToDelete.Resource));
			}
		}
		FMaterial::DeferredDeleteArray(MaterialsToDelete);
	}

	virtual void Material_SaveShaderStableKeysInner(UMaterial& Material, const ITargetPlatform* TP, const FStableShaderKeyAndValue& InSaveKeyVal) override
	{
		FStableShaderKeyAndValue SaveKeyVal(InSaveKeyVal);
		SaveKeyVal.MaterialDomain = FName(*MaterialDomainString(Material.MaterialDomain));
		// Child material instances call this while saving their own package, possibly on a save thread
		const FMaterialInterfaceCookData& CookData = Material.GetPartial<FMaterialInterfaceCookData>();
		UE::TSharedLock Lock(CookData.CachedMaterialResourcesForCookingMutex);
		const TArray<FMaterialResourceForCooking>* MatRes = CookData.CachedMaterialResourcesForCooking.Find(TP);
		if (MatRes)
		{
			for (const FMaterialResourceForCooking& Mat : *MatRes)
			{
				if (Mat.Resource)
				{
					Mat.Resource->SaveShaderStableKeys(SaveKeyVal);
				}
			}
		}
	}

	virtual void Material_AppendCompileStateDebugInfo(const UMaterial& Material, FStringBuilderBase& OutDebugInfo) override
	{
		const FMaterialInterfaceCookData& CookData = Material.GetPartial<FMaterialInterfaceCookData>();
		if (!CookData.CachedMaterialResourcesForCooking.IsEmpty())
		{
			for (auto Iter = CookData.CachedMaterialResourcesForCooking.CreateConstIterator(); Iter; ++Iter)
			{
				for (const FMaterialResourceForCooking& Resource : Iter.Value())
				{
					OutDebugInfo << "Resource for platform " << LexToString(Resource.Platform) << ", IsCachingShaders=" << (Resource.Resource->IsCachingShaders() ? "true" : "false") << "\n";
					Resource.Resource->AppendCompileStateDebugInfo(OutDebugInfo);
				}
			}
		}
		else
		{
			OutDebugInfo << "No resources created\n";
		}
	}

	virtual void Material_CacheResourceShadersForCooking(UMaterial& Material, EShaderPlatform ShaderPlatform, TArray<FMaterialResourceForCooking>& OutCachedMaterialResources, const ITargetPlatform* TargetPlatform, bool bBlocking) override
	{
		FMaterialCookAccess::CacheResourceShadersForCooking(Material, ShaderPlatform, OutCachedMaterialResources, TargetPlatform, bBlocking);
	}

	virtual void MaterialInstance_OnCookEvent(UMaterialInstance& Instance, UE::Cook::ECookEvent CookEvent, UE::Cook::FCookEventContext& CookContext) override
	{
		FMaterialInstanceCookAccess::OnCookEvent(Instance, CookEvent, CookContext);
	}

	virtual void MaterialInstance_BeginCacheForCookedPlatformData(UMaterialInstance& Instance, const ITargetPlatform* TargetPlatform) override
	{
		FMaterialInstanceCookAccess::BeginCacheForCookedPlatformData(Instance, TargetPlatform);
	}

	virtual bool MaterialInstance_IsCachedCookedPlatformDataLoaded(UMaterialInstance& Instance, const ITargetPlatform* TargetPlatform) override
	{
		return FMaterialInstanceCookAccess::IsCachedCookedPlatformDataLoaded(Instance, TargetPlatform);
	}

	virtual void MaterialInstance_ClearCachedCookedPlatformData(UMaterialInstance& Instance, const ITargetPlatform* TargetPlatform) override
	{
		FMaterialInstanceCookAccess::ClearCachedCookedPlatformData(Instance, TargetPlatform);
	}

	virtual void MaterialInstance_ClearAllCachedCookedPlatformData(UMaterialInstance& Instance) override
	{
		FMaterialInstanceCookAccess::ClearAllCachedCookedPlatformData(Instance);
	}

	virtual void MaterialInstance_SaveShaderStableKeysInner(UMaterialInstance& Instance, const ITargetPlatform* TP, const FStableShaderKeyAndValue& InSaveKeyVal) override
	{
		FMaterialInstanceCookAccess::SaveShaderStableKeysInner(Instance, TP, InSaveKeyVal);
	}

	virtual void MaterialInstance_AppendCompileStateDebugInfo(const UMaterialInstance& Instance, FStringBuilderBase& OutDebugInfo) override
	{
		FMaterialInstanceCookAccess::AppendCompileStateDebugInfo(Instance, OutDebugInfo);
	}

} GMaterialCookHostInstance;

} // namespace UE::Materials::Private

#endif // WITH_EDITOR
