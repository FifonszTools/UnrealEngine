// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#if WITH_LOW_LEVEL_TESTS && UE_LLT_WITH_OWN_TEST_INITIALIZATION

#include "EngineRuntimeScalability.h"
#include "CoreGlobals.h"
#include "HAL/IConsoleManager.h"
#include "Misc/ConfigCacheIni.h"
#include "Misc/OutputDeviceNull.h"
#include "Misc/OutputDeviceRedirector.h"

#include <atomic>

#include "TestHarness.h"

// The sg.Test perf index overrides exist outside Shipping only
#if !UE_BUILD_SHIPPING

namespace UE::EngineRuntime::Tests
{

// Sets the sg.Test perf index overrides for one test. After it, puts back the overrides, the quality levels and the
// saved settings section the scalability command writes, as they were before it
struct FPerfIndexOverrides
{
	FPerfIndexOverrides(float CPUPerfIndex, float GPUPerfIndex)
		: SavedLevels(Scalability::GetQualityLevels())
		, SavedCPUPerfIndex(Get(CPUName))
		, SavedGPUPerfIndex(Get(GPUName))
	{
		if (!GGameUserSettingsIni.IsEmpty())
		{
			if (const FConfigSection* Section = GConfig->GetSection(SettingsSection, false, GGameUserSettingsIni))
			{
				for (const TPair<FName, FConfigValue>& Pair : *Section)
				{
					SavedSettings.Emplace(Pair.Key.ToString(), Pair.Value.GetSavedValue());
				}
			}
		}
		Set(CPUName, CPUPerfIndex);
		Set(GPUName, GPUPerfIndex);
	}

	~FPerfIndexOverrides()
	{
		Set(CPUName, SavedCPUPerfIndex);
		Set(GPUName, SavedGPUPerfIndex);
		Scalability::SetQualityLevels(SavedLevels);
		if (!GGameUserSettingsIni.IsEmpty())
		{
			GConfig->EmptySection(SettingsSection, GGameUserSettingsIni);
			for (const TPair<FString, FString>& Setting : SavedSettings)
			{
				GConfig->SetString(SettingsSection, *Setting.Key, *Setting.Value, GGameUserSettingsIni);
			}
		}
	}

	static IConsoleVariable& Find(const TCHAR* Name)
	{
		IConsoleVariable* Variable = IConsoleManager::Get().FindConsoleVariable(Name);
		REQUIRE(Variable);
		return *Variable;
	}

	static float Get(const TCHAR* Name)
	{
		return Find(Name).GetFloat();
	}

	static void Set(const TCHAR* Name, float Value)
	{
		Find(Name).Set(Value, ECVF_SetByCode);
	}

	static constexpr const TCHAR* CPUName = TEXT("sg.Test.CPUPerfIndexOverride");
	static constexpr const TCHAR* GPUName = TEXT("sg.Test.GPUPerfIndexOverride");
	// The section Scalability::SaveState(IniName) writes
	static constexpr const TCHAR* SettingsSection = TEXT("ScalabilityGroups");

	Scalability::FQualityLevels SavedLevels;
	float SavedCPUPerfIndex;
	float SavedGPUPerfIndex;
	TArray<TPair<FString, FString>> SavedSettings;
};

// Records whether anything is logged to one category between its construction and Stop
struct FLogCategoryCapture : public FOutputDevice
{
	explicit FLogCategoryCapture(FName InCategory)
		: Category(InCategory)
	{
		GLog->AddOutputDevice(this);
		// Lines logged before the capture began (a backlog replayed to a new device, or buffered lines flushed now)
		// don't count
		GLog->Flush();
		bSeen = false;
	}

	~FLogCategoryCapture()
	{
		Stop();
	}

	// Flushes what was logged so far to this device, then detaches it
	void Stop()
	{
		if (bAttached)
		{
			GLog->Flush();
			GLog->RemoveOutputDevice(this);
			bAttached = false;
		}
	}

	virtual void Serialize(const TCHAR* Message, ELogVerbosity::Type Verbosity, const FName& InCategory) override
	{
		if (InCategory == Category)
		{
			bSeen = true;
		}
	}

	virtual bool CanBeUsedOnAnyThread() const override
	{
		return true;
	}

	FName Category;
	std::atomic<bool> bSeen = false;
	bool bAttached = true;
};

} // namespace UE::EngineRuntime::Tests

// Catches: the benchmark not running, or the test overrides lost, swapped or no longer feeding the quality levels
TEST_CASE("EngineRuntime::Scalability::The benchmark's perf indices decide the quality levels", "[EngineRuntime][Scalability]")
{
	UE::EngineRuntime::Tests::FPerfIndexOverrides Overrides(150.0f, 15.0f);

	// The levels carry only perf indices, and an index can't tell a run from no run: a stat that did not run also gives
	// a value (100 * -1 / -1). The benchmark's own log is the signal that it ran.
	UE::EngineRuntime::Tests::FLogCategoryCapture BenchmarkLog(TEXT("LogSynthBenchmark"));
	const Scalability::FQualityLevels Levels = Scalability::BenchmarkQualityLevels(1);
	BenchmarkLog.Stop();

	CHECK(BenchmarkLog.bSeen);
	CHECK(Levels.CPUBenchmarkResults == 150.0f);
	CHECK(Levels.GPUBenchmarkResults == 15.0f);
	CHECK(Levels == Scalability::ComputeQualityLevelsFromPerfIndex(150.0f, 15.0f));
	// The CPU part runs without an RHI; the GPU part only with the renderer loaded
	CHECK(!Levels.CPUBenchmarkSteps.IsEmpty());
}

// Catches: "scalability auto" no longer benchmarking, or the other tokens no longer reaching EngineCore
TEST_CASE("EngineRuntime::Scalability::The scalability command", "[EngineRuntime][Scalability]")
{
	REQUIRE(!GGameUserSettingsIni.IsEmpty());
	FOutputDeviceNull Ar;

	SECTION("auto applies the benchmarked levels")
	{
		UE::EngineRuntime::Tests::FPerfIndexOverrides Overrides(10.0f, 10.0f);
		const Scalability::FQualityLevels Expected = Scalability::ComputeQualityLevelsFromPerfIndex(10.0f, 10.0f);
		Scalability::FQualityLevels Before;
		Before.SetFromSingleQualityLevel(3);
		Scalability::SetQualityLevels(Before);
		REQUIRE(Scalability::GetQualityLevels() != Expected);

		UE::EngineRuntime::ProcessScalabilityCommand(TEXT("auto"), Ar);

		CHECK(Scalability::GetQualityLevels() == Expected);
	}

	SECTION("A quality level goes to EngineCore")
	{
		UE::EngineRuntime::Tests::FPerfIndexOverrides Overrides(0.0f, 0.0f);
		Scalability::FQualityLevels Before;
		Before.SetFromSingleQualityLevel(3);
		Scalability::SetQualityLevels(Before);
		REQUIRE(Scalability::GetQualityLevels().GetSingleQualityLevel() == 3);

		UE::EngineRuntime::ProcessScalabilityCommand(TEXT("1"), Ar);

		CHECK(Scalability::GetQualityLevels().GetSingleQualityLevel() == 1);
	}
}

#endif // !UE_BUILD_SHIPPING

#endif // WITH_LOW_LEVEL_TESTS && UE_LLT_WITH_OWN_TEST_INITIALIZATION
