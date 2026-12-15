// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "SolarisRuntime.h"
#include "AutoRTFM.h"
#include "ISolarisModule.h"
#include "ISolarisRuntime.h"
#include "IVerseNativeModule.h"
#include "SolarisCompiledPackageRegistry.h"
#include "SolarisCVars.h"
#include "SolarisUtilLibrary.h"
#include "VerseVM/VVMPackageName.h"
#include "VerseVM/VVMNames.h"
#include "VerseVM/VVMVerseNativeTypeDesc.h"
#include "VerseVM/VVMVerseClass.h"
#include "VerseVM/VVMVerseEnum.h"
#include "VerseVM/VVMVerseStruct.h"
#include "VerseContentScope.h"
#include "VerseDigest.h"
#include "VerseDebugData.h"
#include "VerseIterationScope.h"
#include "Blueprint/BlueprintSupport.h"
#include "Containers/VersePath.h"
#include "Misc/App.h"
#include "Misc/CoreDelegates.h"
#include "Misc/PackageName.h"
#include "Misc/Paths.h"
#include "Serialization/PropertyLocalizationDataGathering.h"
#include "ULangUEUtils.h"
#include "UObject/IClassReinstancer.h"
#include "UObject/UObjectHash.h"
#include "UObject/UObjectIterator.h"
#include "UObject/Package.h"
#include "UObject/MetaData.h"
#include "VerseVM/VVMExecutionBlock.h"
#include "VerseVM/VVMInstantiationContext.h"
#include "Verse/VersePathRegistry.h"

#include "Modules/ModuleManager.h"
#include "AssetRegistry/AssetData.h"
#include "AssetRegistry/IAssetRegistry.h"
#include "AssetRegistry/AssetRegistryModule.h"

#include "uLang/Common/Text/FilePathUtils.h"
#include "uLang/SourceProject/VerseVersion.h"


#include "VerseVM/VVMGlobalProgram.h"

DEFINE_LOG_CATEGORY_STATIC(LogSolarisRuntime, Log, All);

/* FSolarisRuntime
 *****************************************************************************/

TCHAR const* const FSolarisRuntime::DigestName = TEXT("$Digest");
TCHAR const* const FSolarisRuntime::DebugDataName = TEXT("$DebugData");

FSolarisRuntime::FSolarisRuntime()
{
	OnContentPathDismountedHandle = FPackageName::OnContentPathDismounted().AddRaw(this, &FSolarisRuntime::OnContentPathDismounted);
}

FSolarisRuntime::~FSolarisRuntime()
{
	// Remove our listeners
	if (OnContentPathDismountedHandle.IsValid())
	{
		FPackageName::OnContentPathDismounted().Remove(OnContentPathDismountedHandle);
	}
}

UPackage* FSolarisRuntime::CreateUClassPackage(const TCHAR* UClassPackagePath)
{
	return CreateNewUClassPackage(UClassPackagePath);
}

UPackage* FSolarisRuntime::CreateNewUClassPackage(const TCHAR* UClassPackagePath)
{
	// NOTE: (yiliang.siew) `CreatePackage` is poorly-named and actually does the equivalent of `FindOrCreatePackage`.
	UPackage* Package = CreatePackage(UClassPackagePath);

	// @TODO: SOL-997, this flag will need to be cleared for cooked assets
	Package->SetPackageFlags(PKG_InMemoryOnly);

	// @TODO: SOL-1175, this works around a crash when cooking any game on any platform.  During cooking, the Event Driven Loader (EDL)
	// records when UObjects are requested for load (ENotifyRegistrationPhase::NRP_Added), when they're started (ENotifyRegistrationPhase::NRP_Started),
	// and then when they're finished.  Using this information, it tries to order loading for maximum efficiency.  UClasses are special, because they have
	// an associated CDO with them.  For Blueprint classes, the CDO is always ahead of its associated class in the linker table, meaning it is loaded first (NRP_Added),
	// and then the UClass is loaded (NRP_Added).  When loading the UClass, it calls CreateDefaultObject(), which then attempts to serialize the CDO manually (NRP_Started).
	//
	// For Verse classes currently, we generate these classes and their CDOs at runtime.  So, the UClass gets created, and then it runs CreateDefaultObject().  Unlike the
	// Blueprint case, the CDO hasn't been loaded because the class didn't exist on disk.  So, when UClass::CreateDefaultObject() tries to note the loading for EDL (with NRP_Started),
	// the EDL code asserts because the NRP_Started event for the CDO happened before NRP_Added.  Native classes get around this in their binding code, where a struct helper manually
	// fires the EDL events for NRP_Added for both the Class and the CDO.  Since Verse classes are not necessarily native, but are generated at runtime like native classes, we
	// bypass the event behaviour with this package flag.
	//
	// This probably has ramifications for cooked games, and should be revisited when Verse supports cooked projects.  In the meantime, this is a surgical fix to prevent crashes
	// and allow runtime classes to exist.  Note that EDL is strictly contained in CoreUObject, because nothing should ever mess with it.  UClasses are the exception in UObjects,
	// but since they exist in CoreUObject unlike Verse class, we decided not to expose the EDL notifications publicly.  The intent is that you should never have to mess with it.
	// NOTE:
	// We're also going to mark the `UPackage`s that we generate during Verse compilation with this flag and have that
	// flag carry over to the serialized cooked data (so that re-loading the already-cooked data still sees that this
	// bit is set). In the cooker, we're going to check for the presence of this flag, and if so, treat it as as a new
	// escape hatch from this check - it's been/was generated during Verse compilation during the cook, so treat it as
	// if the package is going to be available as cooked data for the current platform that the current plugin reading
	// it is using.
	//
	// This will work for both UEFN and the Unreal cases (and even in the future, when Multi-Product-Builds are
	// implemented that make cooking multiple plugins in a single DLC more accessible for licensees), because when
	// licensees want to cook a DLC with multiple plugins that contain Verse in them that have dependencies between each
	// other, the cooker will still treat them as needing to be included in the final cook output.
	Package->SetPackageFlags(PKG_RuntimeGenerated);
	// NOTE: (yiliang.siew) We are unconditionally setting all generated Verse packages to be externally referencable, since
	// what enforces accessibility here is the separate validator.
	Package->ClearPackageFlags(PKG_NotExternallyReferenceable);

	return Package;
}

UPackage* FSolarisRuntime::FindOrCreateMetadataPackage(const TCHAR* VersePackageName, const TCHAR* MetadataName)
{
	FString PackagePath = FString(Verse::Names::GetUPackagePath<TCHAR>(VersePackageName));
	UPackage* Package = FindPackage(nullptr, *PackagePath);
	if (Package == nullptr)
	{
		Package = ISolarisModule::Get().GetRuntime()->CreateUClassPackage(*PackagePath);
	}
	return Package;
}

bool FSolarisRuntime::IsFullyLinked() const
{
#if WITH_VERSE_COMPILER && WITH_VERSE_BPVM
	// Note: Is called from the closed
	if (UObjectGenerator.IsValid())
	{
		if (!UObjectGenerator->IsFullyLinked())
		{
			return false;
		}
		UObjectGenerator.Reset();
	}
#endif

	// Currently, only the compiler adds instances for reinstancing.
	return ReinstancingQueue.IsEmpty();
}

#if WITH_VERSE_COMPILER
bool FSolarisRuntime::TryLink(TArray<FSolDiagnostic>& OutDiagnostics, bool bRequireCompleteLink)
{	
	AutoRTFM::UnreachableIfClosed("#jira SOL-8415");

#if WITH_VERSE_BPVM
	// Guard against recursive link attempts (likely to happen as a result of a ForceLinking() call, which can load modules).
	if (!bIsLinking)
	{
		if (!UObjectGenerator.IsValid() || UObjectGenerator->Link(OutDiagnostics, Verse::FUObjectGenerator::ELinkMode::Try))
		{
			UE_LOGF(LogSolarisRuntime, Log, "Script linking completed successfully.");
		}
		else if (bRequireCompleteLink)
		{
			GetLinkStatus(OutDiagnostics);
		}

		// Reinstancing runs Verse, and so do its listeners. A build releases its execution block for the pass.
		const verse::FScopedAllowExecutionForBuild AllowExecutionForBuild;

		// We batch up reinstancing tasks, as it's more optimal to run them all together.
		ProcessReinstancingQueue();
	}
#else
	// We batch up reinstancing tasks, as it's more optimal to run them all together.
	ProcessReinstancingQueue();
#endif

	return IsFullyLinked();
}
#endif // WITH_VERSE_COMPILER

#if WITH_VERSE_COMPILER
void FSolarisRuntime::GetLinkStatus(TArray<FSolDiagnostic>& OutDiagnostics)
{
	AutoRTFM::UnreachableIfClosed("#jira SOL-8415");

#if WITH_VERSE_BPVM
	if (UObjectGenerator.IsValid())
	{
		UObjectGenerator->GetLinkStatus(OutDiagnostics);
	}
#endif
}
#endif // WITH_VERSE_COMPILER

#if WITH_VERSE_COMPILER
bool FSolarisRuntime::ForceLinking(TArray<FSolDiagnostic>& OutDiagnostics)
{
	AutoRTFM::UnreachableIfClosed("#jira SOL-8415");

#if WITH_VERSE_BPVM
	if (ensureAlways(!bIsLinking))
	{
		TGuardValue<bool> IsLinkingGuard(bIsLinking, true);
		int32_t ErrorCount = 0;

		{
			int32 ErrorIndex = OutDiagnostics.Num();
			if (UObjectGenerator.IsValid() && !UObjectGenerator->Link(OutDiagnostics, Verse::FUObjectGenerator::ELinkMode::Force))
			{
				++ErrorCount;
				for (; ErrorIndex < OutDiagnostics.Num(); ++ErrorIndex)
				{
					UE_LOGF(LogSolarisRuntime, Error, "%ls", *OutDiagnostics[ErrorIndex].ToString());
				}
			}
		}

		ProcessReinstancingQueue();

		if (ErrorCount > 0)
		{
			UE_LOGF(LogSolarisRuntime, Error, "Force linking completed with %d error(s).", ErrorCount);
		}
		else
		{
			UE_LOGF(LogSolarisRuntime, Log, "Force linking completed successfully.");
		}

		return (ErrorCount == 0);
	}
	else
	{
		UE_LOGF(LogSolarisRuntime, Warning, "Attempting to force-link when we're already in the process of doing that.");
		return IsFullyLinked();
	}
#else
	ProcessReinstancingQueue();
	return IsFullyLinked();
#endif
}
#endif // WITH_VERSE_COMPILER

#if WITH_VERSE_COMPILER
void FSolarisRuntime::DeleteAllLinkTasks()
{
#if WITH_VERSE_BPVM
	UObjectGenerator.Reset();
#endif
}
#endif // WITH_VERSE_COMPILER

UObject* FSolarisRuntime::GetInstantiationOuter() const
{
	return verse::GetInstantiationOuter();
}

EObjectFlags FSolarisRuntime::GetInstantiationFlags() const
{
	return verse::GetInstantiationFlags();
}

void FSolarisRuntime::ReleasePackage(TConstArrayView<FName> VersePackageNames)
{
	if (VersePackageNames.IsEmpty())
	{
		return;
	}

	for (const FName VersePackageName : VersePackageNames)
	{
		UE_LOGF(LogSolarisRuntime, Verbose, "Releasing Verse package %ls.", *WriteToString<32>(VersePackageName));

#if WITH_VERSE_BPVM
		if (DebugDatabase)
		{
			// The VersePackageName of content packages is simply the name of the mount point
			DebugDatabase->ReleasePackage(VersePackageName);
		}

		if (CompiledPackageRegistry)
		{
			CompiledPackageRegistry->ReleasePackage(VersePackageName);
		}
#else
		if (Verse::GlobalProgram)
		{
			TUtf8StringBuilder<128> VersePackageNameUtf8;
			VersePackageName.AppendString(VersePackageNameUtf8);
			Verse::GlobalProgram->RemovePackage(Verse::FRunningContext(Verse::FRunningContextPromise{}), VersePackageNameUtf8);
		}
#endif
	}

#if WITH_EDITORONLY_DATA
	// Packages compiled from source have transient payloads that never unregister their paths, so a process that compiles
	// unregisters them on release. Cooked processes leave unregistering to the loaded UVersePathRegistryPayload instead.
	// The packages leave in one batch, so none is left referring to another's freed paths.
	TArray<FName, TInlineAllocator<4>> PackagePaths;
	for (const FName VersePackageName : VersePackageNames)
	{
		TUtf8StringBuilder<256> VersePackageNameUtf8;
		VersePackageName.AppendString(VersePackageNameUtf8);
		PackagePaths.Emplace(Verse::Names::GetUPackagePath(VersePackageNameUtf8.ToView()));
	}
	UE::VersePathRegistry::FVersePathRegistry::Get().UnregisterPackagePaths(PackagePaths);
#endif
}

#if WITH_EDITORONLY_DATA
#if WITH_VERSE_BPVM
void FSolarisRuntime::GatherAllModuleScopedInstances(TArray<FModuleScopedInstance>& OutInstances, UClass* SubTypeOf, FName VersePackageNameToFilterBy) const
{
	if (CompiledPackageRegistry)
	{
		CompiledPackageRegistry->GatherAllModuleScopedInstances(OutInstances, SubTypeOf, VersePackageNameToFilterBy);
	}
}

void FSolarisRuntime::GatherAllEditableClasses(TArray<UVerseClass*>& OutClasses, UClass* SubTypeOf /*=nullptr*/, FName VersePackageNameToFilterBy /*=NAME_None*/) const
{
	if (CompiledPackageRegistry)
	{
		CompiledPackageRegistry->GatherAllEditableClasses(OutClasses, SubTypeOf, VersePackageNameToFilterBy);
	}
}
#endif // WITH_VERSE_BPVM

bool FSolarisRuntime::HasRedirects(FName VersePackageName)
{
	AutoRTFM::UnreachableIfClosed();
	EnsureCompiledPackageRegistryExists();

	return CompiledPackageRegistry->HasRedirects(VersePackageName);
}

void FSolarisRuntime::AddRedirects(FName VersePackageName, const TArray<FCoreRedirect>& Redirects)
{
	AutoRTFM::UnreachableIfClosed();
	EnsureCompiledPackageRegistryExists();
	return CompiledPackageRegistry->AddRedirects(VersePackageName, Redirects);
}
#endif // WITH_EDITORONLY_DATA

void FSolarisRuntime::AddCompiledUPackage(UPackage* Package)
{
	AutoRTFM::UnreachableIfClosed();
	EnsureCompiledPackageRegistryExists();
	CompiledPackageRegistry->AddCompiledUPackage(Package);
}

void FSolarisRuntime::SetGeneratedTypes(FName VersePackageName, const TArray<TObjectPtr<UObject>>& Types, const TArray<FCoreRedirect>& Redirects)
{
	AutoRTFM::UnreachableIfClosed();
	EnsureCompiledPackageRegistryExists();
	CompiledPackageRegistry->SetGeneratedTypes(VersePackageName, Types, Redirects);
}

#if WITH_VERSE_COMPILER
void FSolarisRuntime::GatherAllGeneratedTypesForPackage(FName VersePackageName, TArray<UObject*>& OutGeneratedTypes) const
{
	if (CompiledPackageRegistry)
	{
		CompiledPackageRegistry->GatherAllGeneratedTypesForPackage(VersePackageName, OutGeneratedTypes);
	}
}

UObject* FSolarisRuntime::GetDebugDataForPackage(FName VersePackageName) const
{
	if (DebugDatabase)
	{
		return DebugDatabase->GetDebugDataForPackage(VersePackageName);
	}
	return nullptr;
}
#endif // WITH_VERSE_COMPILER

void FSolarisRuntime::AddEmptyPackage(FName VersePackageName)
{
	AutoRTFM::UnreachableIfClosed();
	EnsureCompiledPackageRegistryExists();
	CompiledPackageRegistry->AddEmptyPackage(VersePackageName);
}

void FSolarisRuntime::AddDigest(FName VersePackageName, const uLang::CUTF8String& DigestCode, const TCHAR* PackageProjectName, uint32 VerseVersion, const TArray<FName>& DigestDependencyPackageNames)
{
	AutoRTFM::UnreachableIfClosed();
	EnsureCompiledPackageRegistryExists();
	CompiledPackageRegistry->AddDigest(VersePackageName, DigestCode, PackageProjectName, VerseVersion, DigestDependencyPackageNames);
}

void FSolarisRuntime::AddDigestNotes(FName VersePackageName, const uLang::CUTF8String& DigestNotes)
{
	AutoRTFM::UnreachableIfClosed();
	EnsureCompiledPackageRegistryExists();
	CompiledPackageRegistry->AddDigestNotes(VersePackageName, DigestNotes);
}

#if WITH_VERSE_BPVM
void FSolarisRuntime::AddManifest(FName VersePackageName, const uLang::CUTF8String& Manifest, const TSet<uLang::CUTF8String>& InDependencies, const TSet<FSoftObjectPath>& InClassImports)
{
	AutoRTFM::UnreachableIfClosed();
	EnsureCompiledPackageRegistryExists();
	CompiledPackageRegistry->AddManifest(VersePackageName, Manifest, InDependencies, InClassImports);
}
#endif

const uLang::CUTF8String* FSolarisRuntime::GetDigestNotes(FName VersePackageName) const
{
	return CompiledPackageRegistry ? CompiledPackageRegistry->GetDigestNotes(VersePackageName) : nullptr;
}

const uLang::FSolFingerprint& FSolarisRuntime::GetLastBuildFingerprint(FName VersePackageName, const uLang::SBuildParams& BuildParams)
{
	AutoRTFM::UnreachableIfClosed();
	EnsureCompiledPackageRegistryExists();
	return CompiledPackageRegistry->GetLastBuildFingerprint(VersePackageName, BuildParams);
}

void FSolarisRuntime::SetLastBuildFingerprint(FName VersePackageName, const uLang::FSolFingerprint& Fingerprint, const uLang::SBuildParams& BuildParams)
{
	AutoRTFM::UnreachableIfClosed();
	EnsureCompiledPackageRegistryExists();
	CompiledPackageRegistry->SetLastBuildFingerprint(VersePackageName, Fingerprint, BuildParams);
}

void FSolarisRuntime::SetLastBuildPackageFingerprint(FName VersePackageName, const uLang::FSolFingerprint& Fingerprint)
{
	AutoRTFM::UnreachableIfClosed();
	EnsureCompiledPackageRegistryExists();
	CompiledPackageRegistry->SetLastBuildPackageFingerprint(VersePackageName, Fingerprint);
}

void FSolarisRuntime::ReleaseAllCompiledPackages()
{
	AutoRTFM::UnreachableIfClosed();
	EnsureCompiledPackageRegistryExists();
	CompiledPackageRegistry->Empty();
}

void FSolarisRuntime::CommitStagedAssetUsage()
{
	AutoRTFM::UnreachableIfClosed();
	EnsureCompiledPackageRegistryExists();
	CompiledPackageRegistry->CommitStagedAssetUsage();
}

void FSolarisRuntime::DiscardStagedAssetUsage()
{
	AutoRTFM::UnreachableIfClosed();
	EnsureCompiledPackageRegistryExists();
	CompiledPackageRegistry->DiscardStagedAssetUsage();
}

FCompiledPackageRegistry& FSolarisRuntime::GetCompiledPackageRegistry()
{
	AutoRTFM::UnreachableIfClosed();
	EnsureCompiledPackageRegistryExists();
	return *CompiledPackageRegistry;
}

bool FSolarisRuntime::IsAssetPackageReachableFrom(const UE::VersePackage::FPackageSet& Roots, const FName AssetPackageName)
{
	AutoRTFM::UnreachableIfClosed();
	EnsureCompiledPackageRegistryExists();
	return CompiledPackageRegistry->IsAssetPackageReachableFrom(Roots, AssetPackageName);
}

void FSolarisRuntime::ForEachSoftObjectPathReachableFrom(const UE::VersePackage::FPackageSet& Roots, TFunctionRef<void(const FSoftObjectPath&)> Visitor)
{
	AutoRTFM::UnreachableIfClosed();
	EnsureCompiledPackageRegistryExists();
	CompiledPackageRegistry->ForEachSoftObjectPathReachableFrom(Roots, Visitor);
}

bool FSolarisRuntime::GetPackagePreloadDependencies(const FName VersePackageName, TSet<FPrimaryAssetId>& OutPreloadDependencies)
{
	AutoRTFM::UnreachableIfClosed();
	EnsureCompiledPackageRegistryExists();
	return CompiledPackageRegistry->GetPackagePreloadDependencies(VersePackageName, OutPreloadDependencies);
}

bool FSolarisRuntime::GetVerseClassAssetDependencies(const UClass* VerseClass, TSet<FName>& OutAssetPackages)
{
	AutoRTFM::UnreachableIfClosed();
	EnsureCompiledPackageRegistryExists();
	return CompiledPackageRegistry->GetVerseClassAssetDependencies(VerseClass, OutAssetPackages);
}

bool FSolarisRuntime::GetVerseClassesReferencingAsset(const FName AssetPackageName, TArray<TPair<FName, uLang::CUTF8String>>& OutVerseClasses)
{
	AutoRTFM::UnreachableIfClosed();
	EnsureCompiledPackageRegistryExists();
	return CompiledPackageRegistry->GetVerseClassesReferencingAsset(AssetPackageName, OutVerseClasses);
}

TSharedPtr<const UE::VersePackage::IAssetUsageGraph> FSolarisRuntime::GetPackageAssetUsage(const FName VersePackageName)
{
	EnsureCompiledPackageRegistryExists();
	return CompiledPackageRegistry->GetPackageAssetUsage(VersePackageName);
}

void FSolarisRuntime::GetAllCompiledPackageNames(TArray<FName>& OutPackageNames)
{
	AutoRTFM::UnreachableIfClosed();
	EnsureCompiledPackageRegistryExists();
	CompiledPackageRegistry->GetAllCompiledPackageNames(OutPackageNames);
}

bool FSolarisRuntime::GetPackagePluginDependencies(const FName VersePackageName, TArray<FName>& OutPluginDependencies)
{
	AutoRTFM::UnreachableIfClosed();
	EnsureCompiledPackageRegistryExists();
	return CompiledPackageRegistry->GetPackageDependencies(VersePackageName, OutPluginDependencies);
}

bool FSolarisRuntime::SetPackagePluginDependencies(const FName VersePackageName, const TArray<FName>& PluginDependencies)
{
	AutoRTFM::UnreachableIfClosed();
	EnsureCompiledPackageRegistryExists();
	return CompiledPackageRegistry->SetPackageDependencies(VersePackageName, PluginDependencies);
}

bool FSolarisRuntime::GetPackageUsedVniPackages(const FName VersePackageName, TArray<FName>& OutVniPackageNames)
{
	AutoRTFM::UnreachableIfClosed();
	EnsureCompiledPackageRegistryExists();
	return CompiledPackageRegistry->GetPackageUsedVniPackages(VersePackageName, OutVniPackageNames);
}

bool FSolarisRuntime::SetPackageUsedVniPackages(const FName VersePackageName, const TArray<FName>& VniPackageNames)
{
	AutoRTFM::UnreachableIfClosed();
	EnsureCompiledPackageRegistryExists();
	return CompiledPackageRegistry->SetPackageUsedVniPackages(VersePackageName, VniPackageNames);
}

bool FSolarisRuntime::GetPackageExportedMetadata(const FName VersePackageName, uLang::TArray<uLang::SExportedMetadata>& OutEntries)
{
	AutoRTFM::UnreachableIfClosed();
	EnsureCompiledPackageRegistryExists();
	return CompiledPackageRegistry->GetPackageExportedMetadata(VersePackageName, OutEntries);
}

bool FSolarisRuntime::SetPackageExportedMetadata(const FName VersePackageName, const uLang::TArray<uLang::SExportedMetadata>& Entries)
{
	AutoRTFM::UnreachableIfClosed();
	EnsureCompiledPackageRegistryExists();
	return CompiledPackageRegistry->SetPackageExportedMetadata(VersePackageName, Entries);
}

uLang::TArray<uLang::SExportedMetadata> FSolarisRuntime::GetAllExportedMetadata()
{
	AutoRTFM::UnreachableIfClosed();
	EnsureCompiledPackageRegistryExists();
	return CompiledPackageRegistry->GetAllExportedMetadata();
}

int32 FSolarisRuntime::ClearAllPackagesExportedMetadata()
{
	AutoRTFM::UnreachableIfClosed();
	EnsureCompiledPackageRegistryExists();
	return CompiledPackageRegistry->ClearAllPackagesExportedMetadata();
}

#if WITH_VERSE_COMPILER
bool FSolarisRuntime::GetPackageBuildDiagnostics(const FName VersePackageName, TArray<FSolDiagnostic>& OutDiagnostics)
{
	AutoRTFM::UnreachableIfClosed();
	EnsureCompiledPackageRegistryExists();
	return CompiledPackageRegistry->GetPackageBuildDiagnostics(VersePackageName, OutDiagnostics);
}

bool FSolarisRuntime::SetPackageBuildDiagnostics(const FName VersePackageName, const TArray<FSolDiagnostic>& Diagnostics)
{
	AutoRTFM::UnreachableIfClosed();
	EnsureCompiledPackageRegistryExists();
	return CompiledPackageRegistry->SetPackageBuildDiagnostics(VersePackageName, Diagnostics);
}

bool FSolarisRuntime::GetPackageBuildStatistics(const FName VersePackageName, uLang::SBuildStatistics& OutStatistics)
{
	AutoRTFM::UnreachableIfClosed();
	EnsureCompiledPackageRegistryExists();
	return CompiledPackageRegistry->GetPackageBuildStatistics(VersePackageName, OutStatistics);
}

bool FSolarisRuntime::SetPackageBuildStatistics(const FName VersePackageName, const uLang::SBuildStatistics& Statistics)
{
	AutoRTFM::UnreachableIfClosed();
	EnsureCompiledPackageRegistryExists();
	return CompiledPackageRegistry->SetPackageBuildStatistics(VersePackageName, Statistics);
}

bool FSolarisRuntime::GetPackageLocalizationInfo(const FName VersePackageName, uLang::TArray<uLang::FSolLocalizationInfo>& OutLocalizationInfo, uLang::TArray<uLang::FSolLocalizationInfo>& OutStringInfo)
{
	AutoRTFM::UnreachableIfClosed();
	EnsureCompiledPackageRegistryExists();
	return CompiledPackageRegistry->GetPackageLocalizationInfo(VersePackageName, OutLocalizationInfo, OutStringInfo);
}

bool FSolarisRuntime::SetPackageLocalizationInfo(const FName VersePackageName, uLang::TArray<uLang::FSolLocalizationInfo>&& LocalizationInfo, uLang::TArray<uLang::FSolLocalizationInfo>&& StringInfo)
{
	AutoRTFM::UnreachableIfClosed();
	EnsureCompiledPackageRegistryExists();
	return CompiledPackageRegistry->SetPackageLocalizationInfo(VersePackageName, MoveTemp(LocalizationInfo), MoveTemp(StringInfo));
}

namespace UE::VersePackage
{
	class FPackageStateSnapshot
	{
	public:
		TMap<FName, uLang::FSolFingerprint> PackageFingerprints;
	};
}

TSharedRef<const UE::VersePackage::FPackageStateSnapshot> FSolarisRuntime::CreatePackageStateSnapshot() const
{
	TSharedRef<UE::VersePackage::FPackageStateSnapshot> Snapshot = MakeShared<UE::VersePackage::FPackageStateSnapshot>();
	if (CompiledPackageRegistry)
	{
		Snapshot->PackageFingerprints = CompiledPackageRegistry->GetLastBuildPackageFingerprints();
	}
	return Snapshot;
}

bool FSolarisRuntime::GetPackagesChangedSince(const UE::VersePackage::FPackageStateSnapshot& Snapshot, TArray<FName>& OutPackageNames) const
{
	OutPackageNames.Reset();

#if WITH_VERSE_VM
	const int32 UseFingerprintsValue = false;
#else
	const int32 UseFingerprintsValue = Verse::CVarUseIncrementalBuildFingerprints.GetValueOnAnyThread();
#endif
	if (!UseFingerprintsValue)
	{
		return false;
	}

	const TMap<FName, uLang::FSolFingerprint> PackageFingerprints = CompiledPackageRegistry ? CompiledPackageRegistry->GetLastBuildPackageFingerprints() : TMap<FName, uLang::FSolFingerprint>();

	for (const TPair<FName, uLang::FSolFingerprint>& Pair : PackageFingerprints)
	{
		const uLang::FSolFingerprint* SnapshotFingerprint = Snapshot.PackageFingerprints.Find(Pair.Key);
		if (!SnapshotFingerprint || *SnapshotFingerprint != Pair.Value)
		{
			OutPackageNames.Add(Pair.Key);
		}
	}
	for (const TPair<FName, uLang::FSolFingerprint>& Pair : Snapshot.PackageFingerprints)
	{
		if (!PackageFingerprints.Contains(Pair.Key))
		{
			OutPackageNames.Add(Pair.Key);
		}
	}
	return true;
}

#endif // WITH_VERSE_COMPILER

bool FSolarisRuntime::GetPackagePersistentWeakMaps(const FName VersePackageName, TArray<FName>& OutWeakMaps, TArray<FName>& OutExternalWriteWeakMaps)
{
	AutoRTFM::UnreachableIfClosed();
	EnsureCompiledPackageRegistryExists();
	return CompiledPackageRegistry->GetPackagePersistentWeakMaps(VersePackageName, OutWeakMaps, OutExternalWriteWeakMaps);
}

bool FSolarisRuntime::SetPackagePersistentWeakMaps(const FName VersePackageName, const TArray<FName>& WeakMaps, const TArray<FName>& ExternalWriteWeakMaps)
{
	AutoRTFM::UnreachableIfClosed();
	EnsureCompiledPackageRegistryExists();
	return CompiledPackageRegistry->SetPackagePersistentWeakMaps(VersePackageName, WeakMaps, ExternalWriteWeakMaps);
}

bool FSolarisRuntime::TryGetManifest(FName VersePackageName, uLang::CUTF8String& OutManifest, TSet<uLang::CUTF8String>* OutDependencyPackages, TSet<FSoftObjectPath>* OutClassImports)
{
#if WITH_VERSE_BPVM
	const uLang::CUTF8String* Manifest = CompiledPackageRegistry ? CompiledPackageRegistry->GetManifest(VersePackageName, OutDependencyPackages, OutClassImports) : nullptr;
	if (!Manifest)
	{
		return false;
	}

	OutManifest = *Manifest;
	return true;
#else
	AutoRTFM::UnreachableIfClosed();
	const Verse::VPackage* Package = Verse::GlobalProgram ? Verse::GlobalProgram->LookupPackageByFName(VersePackageName) : nullptr;
	const Verse::FAssetManifest* AssetManifest = Package ? Package->AssetManifest.GetPtrOrNull() : nullptr;
	if (!AssetManifest || AssetManifest->Code.IsEmpty())
	{
		return false;
	}

	if (OutDependencyPackages)
	{
		OutDependencyPackages->Empty(AssetManifest->DependencyPackages.Num());
		for (const FUtf8String& DependencyPackage : AssetManifest->DependencyPackages)
		{
			OutDependencyPackages->Add(FULangConversionUtils::FUtf8StringToULangStr(DependencyPackage));
		}
	}

	if (OutClassImports)
	{
		*OutClassImports = TSet<FSoftObjectPath>(AssetManifest->ClassImports);
	}

	OutManifest = FULangConversionUtils::FUtf8StringToULangStr(AssetManifest->Code);
	return true;
#endif
}

void FSolarisRuntime::ResetDigests(FName VersePackageName)
{
	AutoRTFM::UnreachableIfClosed();
	EnsureCompiledPackageRegistryExists();
	CompiledPackageRegistry->ResetDigests(VersePackageName);
}

void FSolarisRuntime::ResetManifest(FName VersePackageName)
{
	AutoRTFM::UnreachableIfClosed();
#if WITH_VERSE_BPVM
	EnsureCompiledPackageRegistryExists();
	CompiledPackageRegistry->ResetManifest(VersePackageName);
#else
	if (Verse::GlobalProgram)
	{
		if (Verse::VPackage* Package = Verse::GlobalProgram->LookupPackageByFName(VersePackageName))
		{
			Package->AssetManifest.Reset();
		}
	}
#endif
}

#if WITH_VERSE_COMPILER

TOptional<FVersionedDigestCode> FSolarisRuntime::GetDigestCodeForPackage(FName VersePackageName) const
{
#if WITH_VERSE_BPVM
	if (UVerseDigest* DigestObject = CompiledPackageRegistry ? CompiledPackageRegistry->FindDigestObject(VersePackageName) : nullptr)
	{
		if (DigestObject->DigestCode.IsEmpty())
		{
			UE_LOGF(LogSolarisRuntime, Warning, "Verse digest `%ls` for package `%ls` had an empty digest payload.", *DigestObject->GetPathName(), *VersePackageName.ToString());
			return {};
		}

		return FVersionedDigestCode{DigestObject->ProjectName, DigestObject->DigestCode, DigestObject->VerseVersion, DigestObject->DigestDependencyPackageNames };
	}
#else
	AutoRTFM::UnreachableIfClosed();
	if (Verse::GlobalProgram)
	{
		Verse::VPackage* Package = Verse::GlobalProgram->LookupPackageByFName(VersePackageName);
		if (Package)
		{
			const TOptional<Verse::FVersionedDigest>& Digest = Package->Digest;
			if (Digest.IsSet())
			{
				const Verse::VArray* DigestCode = Digest->Code.Get();
				check(DigestCode);
				// TODO: Pick project name based on package (UEFN project name for UEFN user packages)
				return FVersionedDigestCode{
					FApp::GetProjectName(),
					TArray<uint8>(DigestCode->GetData<uint8>(), DigestCode->ByteLength()),
					Digest->EffectiveVerseVersion,
					Digest->DependencyPackageNames};
			}
		}
	}
#endif
	return {};
}

void FSolarisRuntime::LoadCookedVersePackagesForHotReload()
{
	TArray<int32> LoadRequestIds;
	LoadRequestIds.Reserve(CookedVersePackagesForHotReload.Num());
	for (const FName UPackageName : CookedVersePackagesForHotReload)
	{
		// A package which 'IsCompiled' is already registered and does not need to be loaded again
		// The known case for this is sequential Verse Hot Reloads which keep packages mounted between them
		const FName VersePackageName = Verse::FPackageName::GetVersePackageNameFromUPackagePath(UPackageName);
		if (IsCompiled(VersePackageName) != Verse::EVersePackageCompiled::None)
		{
			continue;
		}

		FLoadPackageAsyncDelegate OnPackageLoaded;
#if WITH_VERSE_BPVM
		// BPVM registers each loaded package with the compiled package registry. VerseVM needs no callback as cooked
		// VPackages register themselves with the global program while they load.
		OnPackageLoaded = FLoadPackageAsyncDelegate::CreateLambda(
			[WeakThis = AsWeak()] AUTORTFM_OPEN (const FName& LoadedPackageName, UPackage* LoadedPackage, EAsyncLoadingResult::Type Result)
			{
				if (Result != EAsyncLoadingResult::Succeeded)
				{
					return;
				}

				TSharedPtr<FSolarisRuntime> SharedThis = WeakThis.Pin();
				if (!ensure(LoadedPackage && SharedThis.IsValid()))
				{
					return;
				}

				SharedThis->EnsureCompiledPackageRegistryExists();
				SharedThis->CompiledPackageRegistry->AddCompiledUPackage(LoadedPackage);
			}
		);
#endif
		LoadRequestIds.Add(LoadPackageAsync(UPackageName.ToString(), MoveTemp(OnPackageLoaded)));
	}

	// An empty request list makes `FlushAsyncLoading` flush every in-flight load rather than nothing and every
	// package being already registered is a common outcome of the skip above
	if (!LoadRequestIds.IsEmpty())
	{
		FlushAsyncLoading(LoadRequestIds);
	}
}

#if WITH_VERSE_VM
bool FSolarisRuntime::TryGetAssetManifestForPackage(FName VersePackageName, Verse::FAssetManifest& OutAssetManifest) const
{
	AutoRTFM::UnreachableIfClosed();
	const Verse::VPackage* Package = Verse::GlobalProgram ? Verse::GlobalProgram->LookupPackageByFName(VersePackageName) : nullptr;
	if (!Package || !Package->AssetManifest.IsSet())
	{
		return false;
	}

	OutAssetManifest = Package->AssetManifest.GetValue();
	return true;
}

TOptional<Verse::FImportAsDependencies> FSolarisRuntime::GetImportAsDependenciesForPackage(FName VersePackageName) const
{
	AutoRTFM::UnreachableIfClosed();
	const Verse::VPackage* Package = Verse::GlobalProgram ? Verse::GlobalProgram->LookupPackageByFName(VersePackageName) : nullptr;
	return Package ? Package->ImportAsDependencies : TOptional<Verse::FImportAsDependencies>{};
}
#endif

// TODO: Are there meaningful differences between WITH_EDITORONLY_DATA and WITH_EDITOR definitions here?
#if WITH_EDITORONLY_DATA

void FSolarisRuntime::AddActiveDeadClass(UVerseClass* MissingClass)
{
	TWeakObjectPtr<UVerseClass>& ActiveDeadClass = ActiveDeadClasses.FindOrAdd(MissingClass->PreviousPathName);
	ActiveDeadClass = MissingClass;
}

void FSolarisRuntime::ClearActiveDeadClasses()
{
	ActiveDeadClasses.Empty();
}

UVerseClass* FSolarisRuntime::FindActiveDeadClass(const FString& PathName)
{
	TWeakObjectPtr<UVerseClass>* ActiveDeadClass = ActiveDeadClasses.Find(PathName);
	if (ActiveDeadClass)
	{
		return ActiveDeadClass->Get();
	}
	return nullptr;
}

// The localization processor regsiters by UClass type so we need to replace those mappings when we recompile the Verse code.
void FSolarisRuntime::UpdateEditorClassReferences(const TMap<UClass*, UClass*>& OldClassToNewClass)
{
	// Replace any references to verse classes in the localization code
	auto& LocCallbackMap = FPropertyLocalizationDataGatherer::GetTypeSpecificLocalizationDataObjectGatheringCallbacks();
	for (auto& OldToNewClassPair : OldClassToNewClass)
	{
		FPropertyLocalizationDataGatherer::FLocalizationDataObjectGatheringCallback Callback;
		if (LocCallbackMap.RemoveAndCopyValue(OldToNewClassPair.Key, Callback))
		{
			LocCallbackMap.Add(OldToNewClassPair.Value, Callback);
		}
	}
}

#endif // WITH_EDITORONLY_DATA

#endif // WITH_VERSE_COMPILER

Verse::EVersePackageCompiled FSolarisRuntime::IsCompiled(FName VersePackageName) const
{
#if WITH_VERSE_BPVM
	return CompiledPackageRegistry ? CompiledPackageRegistry->IsCompiled(VersePackageName) : Verse::EVersePackageCompiled::None;
#else
	AutoRTFM::UnreachableIfClosed();
	return Verse::GlobalProgram && Verse::GlobalProgram->LookupPackageByFName(VersePackageName) ? Verse::EVersePackageCompiled::Compiled : Verse::EVersePackageCompiled::None;
#endif
}

int32 FSolarisRuntime::GetNumGeneratedTypesForPackage(FName VersePackageName) const
{
#if WITH_VERSE_BPVM
	return CompiledPackageRegistry ? CompiledPackageRegistry->GetNumGeneratedTypesForPackage(VersePackageName) : 0;
#else
	AutoRTFM::UnreachableIfClosed();
	if (Verse::GlobalProgram)
	{
		Verse::VPackage* Package = Verse::GlobalProgram->LookupPackageByFName(VersePackageName);
		if (Package)
		{
			return Package->NumDefinitions();
		}
	}

	return 0;
#endif
}

#if WITH_VERSE_COMPILER && WITH_VERSE_BPVM
void FSolarisRuntime::SetObjectGenerator(TSharedRef<Verse::FUObjectGenerator> Generator, TArray<FSolDiagnostic>& OutDiagnostics)
{
	AutoRTFM::UnreachableIfClosed("#jira SOL-8415");

	if (IsFullyLinked())
	{
		UObjectGenerator = Generator.ToSharedPtr();
	}
	else
	{
		UObjectGenerator->GetLinkStatus(OutDiagnostics);
	}
}
#endif // WITH_VERSE_COMPILER

void FSolarisRuntime::SetProgramRevision(const uint32_t InProgramRevision)
{
	ProgramRevision = InProgramRevision;
}

void FSolarisRuntime::EnqueueReinstancingTask(UClass* OldClass, UVerseClass* NewClass)
{
	ensure(!NewClass->HasAnyClassFlags(CLASS_NewerVersionExists));
	ReinstancingQueue.Add(OldClass, NewClass);
}

void FSolarisRuntime::ProcessReinstancingQueue()
{
	// Covers what the engine does for it: ReparentHierarchies, ReinstanceBatch, ReplaceInstances and each class's handlers.
	VERSE_ITERATION_SCOPE(SolarisRuntime_ProcessReinstancingQueue);
	// Move ReinstancingQueue into a local so that once ReparentHierarchies broadcasts
	// FCoreUObjectDelegates::OnObjectsReplaced, FVniTypeRegistration::IsSafeToExecute returns true.
	// This does mean that IsFullyLinked will return true before reinstancing completes, but
	// Scene Graph relies on running Verse code at the end of reinstancing in that delegate.
	TMap<UClass*, UClass*> LocalReinstancingQueue = MoveTemp(ReinstancingQueue);

#if WITH_EDITORONLY_DATA
	if(LocalReinstancingQueue.Num() == 0)
	{
		return;
	}

	if(Reinstancer)
	{
		Reinstancer->DoReinstance(LocalReinstancingQueue);
		Reinstancer.Reset();
	}
	else
	{
		FBlueprintSupport::ReparentHierarchies(LocalReinstancingQueue);
	}

#if WITH_VERSE_COMPILER
	UpdateEditorClassReferences(LocalReinstancingQueue);
#endif

#endif // WITH_EDITORONLY_DATA
}

void FSolarisRuntime::OnContentPathDismounted(const FString& RootPath, const FString& RelativeContentPath)
{
	FName MountPointName(RootPath.StartsWith(TEXT("/")) ? RootPath.Mid(1, RootPath.Len() - 2) : RootPath);

	// Package release cannot be undone if the dismount transaction aborts.
	UE_AUTORTFM_ONCOMMIT(this, MountPointName)
	{
		ReleasePackage({ MountPointName });
	};
}

void FSolarisRuntime::EnsureCompiledPackageRegistryExists()
{
	if (!CompiledPackageRegistry)
	{
		// Deferred instantiation, since a FSolarisRuntime may be created too early in engine 
		// initialization, and FGCObjects cannot be created before the UObject system is propped up
		CompiledPackageRegistry.Reset(new FCompiledPackageRegistry());
	}
}

void FSolarisRuntime::AllowDebugging(bool bAllow)
{
	// Legacy API for diagnostic debug-data generation; enabling remains sticky.
	if (bAllow)
	{
		bDebuggingAllowed = true;
	}
}

void FSolarisRuntime::DebugDataLoaded(FName VersePackageName, UVerseDebugData* DebugData)
{
	GetOrCreateDebugDatabase()->SetOrAddPackage(VersePackageName, DebugData);
}

void FSolarisRuntime::CacheManifestFromDigest(FName VersePackageName, const UVerseDigest* Digest)
{
	EnsureCompiledPackageRegistryExists();
	CompiledPackageRegistry->CacheManifestFromDigest(VersePackageName, Digest);
}

#if WITH_VERSE_COMPILER

// Normal VNI loading (IVerseNativeModule::GetAllVniPackages -> FSolarisModule::JitVniPackages) only ever
// loads packages whose FVniPackageDesc is registered and compiled... so VHR must filter against that same list.
static const TSet<FName>& GetLoadableVniModuleNames()
{
	static const TSet<FName> ModuleNames = []
	{
		TSet<FName> Result;
		for (const FVniPackageDesc* PackageDesc : IVerseNativeModule::Get().GetAllVniPackages())
		{
			Result.Add(FName(PackageDesc->Name.CppModuleName));
		}
		return Result;
	}();
	return ModuleNames;
}

void FSolarisRuntime::GatherCookedVersePackagesForHotReload(TSet<FName>* InExcludeVersePackages /*= nullptr*/)
{
	// Reset the existing set to prevent accumulating packages each time this function is called
	CookedVersePackagesForHotReload.Empty();

#if WITH_VERSE_VM
	// Cooked VerseVM digests and asset metadata are serialized in VPackages, not separate registry assets.

	// Framework packages compiled from source at startup would be replaced by loading their cooked packages
	// so only user packages are gathered if `bFrameworkCompiledFromSource` is true
	const bool bFrameworkCompiledFromSource = Verse::CVarForceCompileFramework.GetValueOnAnyThread();
	FVerseProjectContainer MountedVersePackages;
	ISolarisModule::Get().GetVersePackages(MountedVersePackages, [bFrameworkCompiledFromSource](const FVersePackageContainer& Package)
	{
		const EVersePackageScope Scope = Package.Settings.VerseScope;
		const bool bIsUserPackage = Scope == EVersePackageScope::PublicUser || Scope == EVersePackageScope::InternalUser;
		return Package.PackageType == EVersePackageType::Content && (bIsUserPackage || !bFrameworkCompiledFromSource);
	});

	// A content package and its assets package are checked against the exclude set separately. Hot reload excludes
	// a content package it recompiles but not its assets package as the recompile needs the asset manifest and
	// `@import_as` dependencies serialized in that cooked package's VPackage
	const auto AddCookedPackage = [this, InExcludeVersePackages](const FStringView VersePackageName, const FString& UPackagePath)
	{
		const bool bIsExcluded = InExcludeVersePackages && InExcludeVersePackages->Contains(FName(VersePackageName));
		if (!bIsExcluded && FPackageName::DoesPackageExist(UPackagePath))
		{
			CookedVersePackagesForHotReload.Add(FName(*UPackagePath));
		}
	};

	for (const FVersePackageContainer& Package : MountedVersePackages.Packages)
	{
		const FStringView MountPointName(Package.Name);
		AddCookedPackage(MountPointName, FString(Verse::Names::GetUPackagePathForContent(MountPointName)));
		AddCookedPackage(Verse::Names::GetVersePackageNameForAssets(MountPointName), FString(Verse::Names::GetUPackagePathForAssets(MountPointName)));
	}
#else
	IAssetRegistry& AssetRegistry = IAssetRegistry::GetChecked();
	ensureMsgf(
		!AssetRegistry.IsGathering(), TEXT("Attempted to iterate over the cooked data while the asset registry was still in the middle of iterating over plugin manifests! This could result in inaccurate results and indicates a race condition."));
	TArray<FAssetData> DigestAssets;

	const TSet<FName>& LoadableVniModuleNames = GetLoadableVniModuleNames();

	// Setup Verse generated type filter
	FARFilter ARFilter;
	ARFilter.bRecursivePaths = true;
	ARFilter.ClassPaths.Add(UVerseClass::StaticClass()->GetClassPathName());
	ARFilter.ClassPaths.Add(UVerseEnum::StaticClass()->GetClassPathName());
	ARFilter.ClassPaths.Add(UVerseStruct::StaticClass()->GetClassPathName());
	ARFilter.ClassPaths.Add(UVerseDebugData::StaticClass()->GetClassPathName());
	ARFilter.bIncludeOnlyOnDiskAssets = true;

	// First gather all digests and then gather classes for all digest packages
	AssetRegistry.GetAssetsByClass(UVerseDigest::StaticClass()->GetClassPathName(), DigestAssets);
	for (const FAssetData& AssetData : DigestAssets)
	{
		EVersePackageType PackageType;
		FName VersePackageName = Verse::FPackageName::GetVersePackageNameFromUPackagePath(AssetData.PackageName, &PackageType);
		// A UPackage path which maps to no Verse package leaves `PackageType` unwritten and would have its contents
		// registered under a shared `NAME_None` entry, merging unrelated packages into a single release unit
		if (VersePackageName == NAME_None)
		{
			continue;
		}

		if (InExcludeVersePackages && InExcludeVersePackages->Contains(VersePackageName))
		{
			continue;
		}

		FName SearchPath;
		if (PackageType == EVersePackageType::VNI)
		{
			if (!LoadableVniModuleNames.Contains(Verse::FPackageName::GetCppModuleName(*WriteToString<128>(VersePackageName))))
			{
				UE_LOGF(LogSolarisRuntime, Warning, "Skipping cooked VNI package `%ls` for hot reload: its native module is not part of this binary.", *AssetData.PackageName.ToString());
				continue;
			}
			SearchPath = AssetData.PackagePath;
		}
		else
		{
			SearchPath = *WriteToString<32>(TEXT("/"), VersePackageName);
		}

		// Track the UPackage holding the digest
		CookedVersePackagesForHotReload.Add(AssetData.PackageName);

		// Update Verse generated type filter package path for this package
		ARFilter.PackagePaths.Reset();
		ARFilter.PackagePaths.Add(SearchPath);

		// Gather all Verse generated type assets in this package
		TArray<FAssetData> GeneratedTypeAssets;
		AssetRegistry.GetAssets(ARFilter, GeneratedTypeAssets);
		// A content package searches its whole mount point, which also covers the `_Verse/VNI` and `_Verse/Assets`
		// sub-paths so an asset here can belong to a Verse package other than the one being iterated
		for (const FAssetData& ClassAssetData : GeneratedTypeAssets)
		{
			EVersePackageType GeneratedTypePackageType;
			const FName GeneratedTypeVersePackageName = Verse::FPackageName::GetVersePackageNameFromUPackagePath(ClassAssetData.PackageName, &GeneratedTypePackageType);
			if (GeneratedTypeVersePackageName == NAME_None)
			{
				continue;
			}

			if (InExcludeVersePackages && InExcludeVersePackages->Contains(GeneratedTypeVersePackageName))
			{
				continue;
			}

			if (GeneratedTypePackageType == EVersePackageType::VNI && !LoadableVniModuleNames.Contains(Verse::FPackageName::GetCppModuleName(*WriteToString<128>(GeneratedTypeVersePackageName))))
			{
				UE_LOGF(LogSolarisRuntime, Warning, "Skipping cooked VNI package `%ls` for hot reload: its native module is not part of this binary.", *ClassAssetData.PackageName.ToString());
				continue;
			}

			CookedVersePackagesForHotReload.Add(ClassAssetData.PackageName);
		}
	}
#endif // WITH_VERSE_VM
}


void FSolarisRuntime::ResetDebugDatabase()
{
	DebugDatabase.Reset();
}

bool FSolarisRuntime::HasDebugDatabase() const
{
	return DebugDatabase.IsValid();
}

#endif // WITH_VERSE_COMPILER

void FSolarisRuntime::ReleaseDebugData(FName VersePackageName)
{
	if (DebugDatabase)
	{
		DebugDatabase->ReleasePackage(VersePackageName);
	}
}

bool FSolarisRuntime::IsDebuggingAllowed() const
{
	return bDebuggingAllowed;
}

TSharedRef<FSolarisDebugDatabase> FSolarisRuntime::GetOrCreateDebugDatabase()
{
	if (!DebugDatabase)
	{
		DebugDatabase = MakeShared<FSolarisDebugDatabase>([this](FName VersePackageName)
			{
				UPackage* DebugDataPackage = FindOrCreateMetadataPackage(*VersePackageName.ToString(), DebugDataName);
				UVerseDebugData* DebugData = NewObject<UVerseDebugData>(DebugDataPackage, UVerseDebugData::StaticClass(), DebugDataName, RF_Public);
				DebugData->DebugData = MakeShared<FSolarisPackageDebugData>();
				return DebugData;
			});
	}

	return DebugDatabase.ToSharedRef();
}

#if WITH_VERSE_BPVM
bool FSolarisRuntime::GetDebugCallstack(
	Verse::FAddDiagnosticEntry&& AddDiagnosticEntry,
	FSolarisMapPathToClient&& MapPathToClient,
	const Verse::ECallstackOptions Options,
	const FFrame* StackFrame)
{
	if (!StackFrame)
	{
#if DO_BLUEPRINT_GUARD
		if (const FBlueprintContextTracker* BlueprintExceptionTracker = FBlueprintContextTracker::TryGet())
		{
			if (BlueprintExceptionTracker->GetCurrentScriptStack().Num() > 0)
			{
				StackFrame = BlueprintExceptionTracker->GetCurrentScriptStack().Last();
			}
		}
#endif
		if (!StackFrame)
		{
			return false;
		}
	}

	if (!DebugDatabase)
	{
		UE_LOGF(LogSolarisRuntime, Verbose, "A Verse callstack could not be generated because no debug database was available.");
		return false;
	}

	return DebugDatabase->GetDebugCallstack(StackFrame, MoveTemp(MapPathToClient), Options, MoveTemp(AddDiagnosticEntry));
}
#endif

#if WITH_EDITORONLY_DATA
void FSolarisRuntime::StoreIdentities(const uLang::TSRef<uLang::CSemanticProgram>& SemanticResult)
{
	if(!Verse::CVarFastReinstanceUnchangedClasses->GetBool())
	{
		return;
	}

	TArray<UClass*> Classes;
	for (const uLang::CAstCompilationUnit* CompilationUnit : SemanticResult->GetIrProject()->OrderedCompilationUnits())
	{
		if(CompilationUnit->GetRole() == uLang::EPackageRole::External)
		{
			continue;
		}

		for (const uLang::CAstPackage* AstPackage : CompilationUnit->Packages())
		{
			FUtf8StringView PackageName = FULangConversionUtils::ULangStrToFUtf8StringView(AstPackage->_Name);
			FString PackagePath = FString(Verse::Names::GetUPackagePath(PackageName));

			UPackage* Package = FindPackage(nullptr, *PackagePath);
			if (!Package)
			{
				continue;
			}

			ForEachObjectWithOuter(
				Package,
				[&Classes](UObject* Obj)
				{
					if(UClass* Class = Cast<UClass>(Obj))
					{
						Classes.Add(Class);
					}
				},
				EGetObjectsFlags::IncludeNestedObjects,
				RF_NewerVersionExists,
				EInternalObjectFlags::Garbage);
		}
	}

	// reinstance the classes - we create clones of the classes to own existing instances
	Reinstancer = UE::Private::CreateClassReinstancer(Classes);
	check(Reinstancer);
}
#endif



