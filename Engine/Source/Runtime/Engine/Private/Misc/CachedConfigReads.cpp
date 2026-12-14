// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/CachedConfigReads.h"

#include "CoreGlobals.h"
#include "Misc/ConfigCacheIni.h"

#if UE_WITH_CONFIG_TRACKING

#include "Algo/Sort.h"
#include "Algo/Unique.h"
#include "Async/Mutex.h"
#include "Async/UniqueLock.h"
#include "Containers/Set.h"
#include "HAL/PlatformTLS.h"
#include "Misc/PackageAccessTracking.h"

class ITargetPlatform;

namespace UE::ConfigAccessTracking
{

void FRecordedConfigReads::Replay() const
{
	for (const FConfigAccessData& Read : Reads)
	{
		ReportConfigValueRead(Read);
	}
}

FConfigReadRecorder::FConfigReadRecorder(FRecordedConfigReads& InRecording)
	: Recording(InRecording)
{
	const uint32 RecordingThreadId = FPlatformTLS::GetCurrentThreadId();
	CallbackId = AddConfigValueReadCallback(
		[this, RecordingThreadId](const FConfigAccessData& AccessData, const FConfigFile* ConfigFile)
		{
			if (FPlatformTLS::GetCurrentThreadId() == RecordingThreadId)
			{
				Recording.Reads.Add(AccessData);
			}
		});
}

FConfigReadRecorder::~FConfigReadRecorder()
{
	RemoveConfigValueReadCallback(CallbackId);
	Algo::Sort(Recording.Reads);
	Recording.Reads.SetNum(Algo::Unique(Recording.Reads));
}

namespace
{
	/**
	 * Only the cook commandlet's config tracker uses the recorded reads; the editor's tracker is subscribed only until
	 * it is disabled during editor startup. Automation tests exercise the recording in the editor.
	 */
	bool IsConfigReadRecorderEnabled()
	{
		static const bool bIsCookCommandlet = IsRunningCookCommandlet();
		return bIsCookCommandlet || GIsAutomationTesting;
	}
}

bool IsConfigReadTrackingActive()
{
	return IsConfigReadRecorderEnabled() && Private::ConfigValueReadCallbackQuantity.load(std::memory_order_relaxed) > 0;
}

namespace
{
	struct FProvidedKey
	{
		FName PackageName;
		const ITargetPlatform* TargetPlatform;
		FName CacheKey;

		bool operator==(const FProvidedKey& Other) const
		{
			return PackageName == Other.PackageName && TargetPlatform == Other.TargetPlatform && CacheKey == Other.CacheKey;
		}
		friend uint32 GetTypeHash(const FProvidedKey& Key)
		{
			return HashCombineFast(HashCombineFast(GetTypeHash(Key.PackageName), GetTypeHash(Key.TargetPlatform)),
				GetTypeHash(Key.CacheKey));
		}
	};

	// The config tracker never drops records, so ProvidedKeys is not reset; if that changes, reset it at GC like the unversioned schema replay.
	UE::FMutex ProvidedKeysLock;
	TSet<FProvidedKey> ProvidedKeys;

#if UE_WITH_PACKAGE_ACCESS_TRACKING
	/** The current thread's package build scope, or null when config reads are not recorded as package dependencies. */
	const PackageAccessTracking_Private::FTrackedData* GetBuildScopeForCachedConfigReads()
	{
		if (!IsConfigReadTrackingActive())
		{
			return nullptr;
		}
		const PackageAccessTracking_Private::FTrackedData* AccumulatedScopeData =
			PackageAccessTracking_Private::FPackageAccessRefScope::GetCurrentThreadAccumulatedData();
		if (!AccumulatedScopeData || AccumulatedScopeData->BuildOpName.IsNone() || AccumulatedScopeData->PackageName.IsNone())
		{
			return nullptr;
		}
		return AccumulatedScopeData;
	}

	/**
	 * The key this thread last found or added in ProvidedKeys. ProvidedKeys only grows, so a match means the key is
	 * already provided; consecutive calls usually come from the same package and skip the lock.
	 */
	thread_local FProvidedKey LastProvidedKeyOnThread{ NAME_None, nullptr, NAME_None };

	bool MarkCachedConfigReadsProvided(const PackageAccessTracking_Private::FTrackedData& ScopeData, FName CacheKey)
	{
		// The config tracker keeps records for the whole cook and filters them by the requesting target platform, so one
		// delivery per package and platform is enough.
		const FProvidedKey Key{ ScopeData.PackageName, ScopeData.TargetPlatform, CacheKey };
		if (Key == LastProvidedKeyOnThread)
		{
			return false;
		}
		bool bAlreadyProvided = false;
		{
			UE::TUniqueLock Lock(ProvidedKeysLock);
			ProvidedKeys.Add(Key, &bAlreadyProvided);
		}
		LastProvidedKeyOnThread = Key;
		return !bAlreadyProvided;
	}
#endif
}

bool ShouldProvideCachedConfigReads(FStringView CacheKey)
{
#if UE_WITH_PACKAGE_ACCESS_TRACKING
	const PackageAccessTracking_Private::FTrackedData* ScopeData = GetBuildScopeForCachedConfigReads();
	return ScopeData && MarkCachedConfigReadsProvided(*ScopeData, FName(CacheKey));
#else
	return false;
#endif
}

bool ShouldProvideCachedConfigReadsByName(FName CacheKey)
{
#if UE_WITH_PACKAGE_ACCESS_TRACKING
	const PackageAccessTracking_Private::FTrackedData* ScopeData = GetBuildScopeForCachedConfigReads();
	return ScopeData && MarkCachedConfigReadsProvided(*ScopeData, CacheKey);
#else
	return false;
#endif
}

void ProvideCachedConfigValueRead(FName CacheKey, const TCHAR* Section, const TCHAR* Key, const FString& Filename)
{
	if (GConfig && ShouldProvideCachedConfigReadsByName(CacheKey))
	{
		// The read reports the value to the config read callbacks, which attribute it to the current package.
		FString Unused;
		GConfig->GetString(Section, Key, Unused, Filename);
	}
}

} // namespace UE::ConfigAccessTracking

#if WITH_DEV_AUTOMATION_TESTS

#include "DeviceProfiles/DeviceProfile.h"
#include "DeviceProfiles/DeviceProfileManager.h"
#include "HAL/FileManager.h"
#include "HAL/PlatformProperties.h"
#include "Misc/AutomationTest.h"
#include "Misc/FileHelper.h"
#include "Misc/Guid.h"
#include "Misc/Paths.h"
#include "Misc/ScopeExit.h"

namespace UE::ConfigAccessTracking::CachedConfigReadsTest
{

/** Collects the config reads reported on the constructing thread. */
class FTrackedReadsCapture
{
public:
	UE_NONCOPYABLE(FTrackedReadsCapture);

	FTrackedReadsCapture()
	{
		const uint32 CaptureThreadId = FPlatformTLS::GetCurrentThreadId();
		CallbackId = AddConfigValueReadCallback(
			[this, CaptureThreadId](const FConfigAccessData& AccessData, const FConfigFile* ConfigFile)
			{
				if (FPlatformTLS::GetCurrentThreadId() == CaptureThreadId)
				{
					Reads.Add(AccessData);
				}
			});
	}

	~FTrackedReadsCapture()
	{
		RemoveConfigValueReadCallback(CallbackId);
	}

	TArray<FConfigAccessData> TakeSortedReads()
	{
		Algo::Sort(Reads);
		Reads.SetNum(Algo::Unique(Reads));
		return MoveTemp(Reads);
	}

private:
	TArray<FConfigAccessData> Reads;
	FConfigValueReadCallbackId CallbackId;
};

bool ContainsLoadType(TConstArrayView<FConfigAccessData> Reads, ELoadType LoadType)
{
	return Reads.ContainsByPredicate([LoadType](const FConfigAccessData& Read) { return Read.LoadType == LoadType; });
}

} // namespace UE::ConfigAccessTracking::CachedConfigReadsTest

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCachedConfigReadsReplayLoadTypesTest,
	"System.Core.Cooker.CachedConfigReads.ReplayLoadTypes",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCachedConfigReadsReplayLoadTypesTest::RunTest(const FString& Parameters)
{
	using namespace UE::ConfigAccessTracking;
	using namespace UE::ConfigAccessTracking::CachedConfigReadsTest;

	const FString Unique = FGuid::NewGuid().ToString();
	const FString SectionName = TEXT("CachedConfigReadsTest");
	const FString TempIniPath = FPaths::ConvertRelativePathToFull(
		FPaths::ProjectIntermediateDir() / FString::Printf(TEXT("CachedConfigReadsTest_%s.ini"), *Unique));
	if (!TestTrue(TEXT("Writes the temporary ini"),
		FFileHelper::SaveStringToFile(FString::Printf(TEXT("[%s]\nValue=%s\n"), *SectionName, *Unique), *TempIniPath)))
	{
		return false;
	}
	ON_SCOPE_EXIT
	{
		IFileManager::Get().Delete(*TempIniPath);
	};

	FRecordedConfigReads Recording;
	TArray<FConfigAccessData> RecordedReads;
	{
		FTrackedReadsCapture Capture;
		FConfigReadRecorder Recorder(Recording);

		TArray<FString> Paths;
		GConfig->GetArray(TEXT("Core.System"), TEXT("Paths"), Paths, GEngineIni);
		{
			// Destroyed before the replay, like the platform config files device profiles load locally.
			FConfigFile LocalFile;
			FConfigCacheIni::LoadLocalIniFile(LocalFile, *TempIniPath, false /* bIsBaseIniName */);
			FString Value;
			TestTrue(TEXT("Reads the temporary ini"), LocalFile.GetString(*SectionName, TEXT("Value"), Value) && Value == Unique);
		}
		{
			FConfigFile ExternalFile;
			FConfigCacheIni::LoadExternalIniFile(ExternalFile, *TempIniPath, *FPaths::EngineConfigDir(), *FPaths::SourceConfigDir(),
				false /* bIsBaseIniName */);
			FString Value;
			TestTrue(TEXT("Reads the temporary ini as an external file"), ExternalFile.GetString(*SectionName, TEXT("Value"), Value) && Value == Unique);
		}
		{
			FConfigFile LocalHierarchy;
			FConfigCacheIni::LoadLocalIniFile(LocalHierarchy, TEXT("Engine"), true /* bIsBaseIniName */);
			TArray<FString> LocalPaths;
			LocalHierarchy.GetArray(TEXT("Core.System"), TEXT("Paths"), LocalPaths);
		}
		RecordedReads = Capture.TakeSortedReads();
	}
	TestTrue(TEXT("Records a config system read"), ContainsLoadType(RecordedReads, ELoadType::ConfigSystem));
	TestTrue(TEXT("Records a local single file read"), ContainsLoadType(RecordedReads, ELoadType::LocalSingleIniFile));
	TestTrue(TEXT("Records an external single file read"), ContainsLoadType(RecordedReads, ELoadType::ExternalSingleIniFile));
	TestTrue(TEXT("Records a local hierarchy read"), ContainsLoadType(RecordedReads, ELoadType::LocalIniFile));

	{
		FTrackedReadsCapture Capture;
		Recording.Replay();
		TestTrue(TEXT("The replay reports exactly the reads of the recording, including reads of files no longer in memory"),
			Capture.TakeSortedReads() == RecordedReads);
	}
	{
		FTrackedReadsCapture Capture;
		{
			FIgnoreScope IgnoreScope;
			Recording.Replay();
		}
		TestTrue(TEXT("A replay inside an FIgnoreScope reports nothing"), Capture.TakeSortedReads().IsEmpty());
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCachedConfigReadsDeviceProfileReplayTest,
	"System.Core.Cooker.CachedConfigReads.DeviceProfileReplay",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCachedConfigReadsDeviceProfileReplayTest::RunTest(const FString& Parameters)
{
	using namespace UE::ConfigAccessTracking;
	using namespace UE::ConfigAccessTracking::CachedConfigReadsTest;

	// The reads FPerQualityLevelProperty::GetSupportedQualityLevels caches: the cvars of every profile of one platform.
	const FString PlatformName(ANSI_TO_TCHAR(FPlatformProperties::IniPlatformName()));
	TArray<UDeviceProfile*> PlatformProfiles;
	for (UDeviceProfile* Profile : UDeviceProfileManager::Get().Profiles)
	{
		if (Profile && Profile->DeviceType == PlatformName)
		{
			PlatformProfiles.Add(Profile);
		}
	}
	if (!TestFalse(TEXT("Has device profiles"), PlatformProfiles.IsEmpty()))
	{
		return false;
	}

	FRecordedConfigReads Recording;
	TArray<FConfigAccessData> RecordedReads;
	{
		FTrackedReadsCapture Capture;
		FConfigReadRecorder Recorder(Recording);
		for (UDeviceProfile* Profile : PlatformProfiles)
		{
			UDeviceProfileManager::GetAllReferencedDeviceProfileCVars(Profile);
		}
		RecordedReads = Capture.TakeSortedReads();
	}
	TestFalse(TEXT("Records device profile reads"), RecordedReads.IsEmpty());

	FTrackedReadsCapture Capture;
	Recording.Replay();
	TestTrue(TEXT("The replay reports exactly the reads of the recording"), Capture.TakeSortedReads() == RecordedReads);
	return true;
}

#if UE_WITH_PACKAGE_ACCESS_TRACKING

#include "Cooker/CookDependency.h"
#include "Misc/PackageAccessTrackingOps.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCachedConfigReadsDisabledTrackingScopeTest,
	"System.Core.Cooker.CachedConfigReads.DisabledTrackingScope",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCachedConfigReadsDisabledTrackingScopeTest::RunTest(const FString& Parameters)
{
	using namespace UE::ConfigAccessTracking;
	using namespace PackageAccessTracking_Private;

	// Any config read callback makes config reads tracked.
	FRecordedConfigReads UnusedRecording;
	FConfigReadRecorder TrackingActive(UnusedRecording);

	const FString Unique = FGuid::NewGuid().ToString();
	const FName PackageName(*(TEXT("/Temp/CachedConfigReadsTest_") + Unique));
	const FName NestedPackageName(*(TEXT("/Temp/CachedConfigReadsTestNested_") + Unique));
	const FName CacheKey(*(TEXT("CachedConfigReadsTest:") + Unique));

	FPackageAccessRefScope SaveScope(PackageName, PackageAccessTrackingOps::NAME_Save);
	{
		UE_COOK_DISABLE_PACKAGE_ACCESS_TRACKING_SCOPED();
		const FTrackedData* Disabled = FPackageAccessRefScope::GetCurrentThreadAccumulatedData();
		TestTrue(TEXT("A disabled scope has no BuildOpName, so no tracker records"), Disabled && Disabled->BuildOpName.IsNone());
		TestTrue(TEXT("A disabled scope keeps the package name"), Disabled && Disabled->PackageName == PackageName);
		TestFalse(TEXT("A disabled scope does not provide cached config reads"), ShouldProvideCachedConfigReadsByName(CacheKey));
		{
			FPackageAccessRefScope NonBuildScope(NestedPackageName, PackageAccessTrackingOps::NAME_CreateDefaultObject);
			TestFalse(TEXT("A nested scope without a build op records nothing"), ShouldProvideCachedConfigReadsByName(CacheKey));
		}
		{
			FPackageAccessRefScope BuildScope(NestedPackageName, PackageAccessTrackingOps::NAME_CookerBuildObject);
			const FTrackedData* Nested = FPackageAccessRefScope::GetCurrentThreadAccumulatedData();
			TestTrue(TEXT("A nested scope with a build op records"), Nested && Nested->BuildOpName == PackageAccessTrackingOps::NAME_CookerBuildObject);
			TestTrue(TEXT("A nested scope with a build op provides cached config reads"), ShouldProvideCachedConfigReadsByName(CacheKey));
		}
	}
	const FTrackedData* Restored = FPackageAccessRefScope::GetCurrentThreadAccumulatedData();
	TestTrue(TEXT("Leaving the disabled scope restores the BuildOpName"), Restored && Restored->BuildOpName == PackageAccessTrackingOps::NAME_Save);
	TestTrue(TEXT("The disabled scope did not mark the read as provided"), ShouldProvideCachedConfigReadsByName(CacheKey));
	TestFalse(TEXT("A read is provided once per package"), ShouldProvideCachedConfigReadsByName(CacheKey));
	return true;
}

#endif // UE_WITH_PACKAGE_ACCESS_TRACKING

#endif // WITH_DEV_AUTOMATION_TESTS

#endif // UE_WITH_CONFIG_TRACKING
