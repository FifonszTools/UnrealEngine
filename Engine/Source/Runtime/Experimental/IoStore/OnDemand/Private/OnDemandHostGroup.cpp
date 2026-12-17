// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "OnDemandHostGroup.h"

#include "Async/UniqueLock.h"
#include "HAL/IConsoleManager.h"
#include "IO/IoStoreOnDemand.h"
#include "IO/IoStoreOnDemandInternals.h"
#include "Logging/LogMacros.h"
#include "Math/UnrealMathUtility.h"

#if WITH_IOSTORE_ONDEMAND_TESTS
#include "Logging/LogScopedVerbosityOverride.h"
#include "TestHarness.h"
#include "TestMacros/Assertions.h"
#endif // WITH_IOSTORE_ONDEMAND_TESTS

namespace UE::IoStore
{

int32 GIasHttpErrorSampleCount = 8;
static FAutoConsoleVariableRef CVar_IasHttpErrorSampleCount(
	TEXT("ias.HttpErrorSampleCount"),
	GIasHttpErrorSampleCount,
	TEXT("Number of samples for computing the moving average of failed HTTP requests")
);

float GIasHttpErrorHighWater = 0.5f;
static FAutoConsoleVariableRef CVar_IasHttpErrorHighWater(
	TEXT("ias.HttpErrorHighWater"),
	GIasHttpErrorHighWater,
	TEXT("High water mark when HTTP streaming will be disabled")
);

FOnDemandHostGroup::FErrorWindow::FErrorWindow()
{
	Init(GIasHttpErrorSampleCount);
}

void FOnDemandHostGroup::FErrorWindow::Reset()
{
	Init(Bits.Num());
}

void FOnDemandHostGroup::FErrorWindow::Add(bool bFailed)
{
	if (!Bits.IsEmpty())
	{
		const uint32 Index = Counter++ & Mask;
		Bits[Index] = bFailed;
	}
}

float FOnDemandHostGroup::FErrorWindow::GetFailureRate() const
{
	if (Bits.IsEmpty())
	{
		return 0.0f;
	}

	return float(Bits.CountSetBits()) / float(Bits.Num());
}

void FOnDemandHostGroup::FErrorWindow::Init(uint32 Count)
{
	if (Count > 0)
	{
		Count = FMath::RoundUpToPowerOfTwo(Count);
		Bits.Init(false, Count);
		Counter = 0;
		Mask = Count - 1;
	}
}

FOnDemandHostGroup::FOnDemandHostGroup(FName InDebugName, TArray<FAnsiString>&& InUrls, FAnsiString&& InUrlKey)
	: Urls(MoveTemp(InUrls))
	, UrlKey(MoveTemp(InUrlKey))
	, DebugName(InDebugName)
{
	check(!Urls.IsEmpty());
}

FAnsiStringView FOnDemandHostGroup::GetUrl(int32 Index) const
{
	return Urls.IsValidIndex(Index) ? FAnsiStringView(Urls[Index]) : FAnsiStringView();
}

FAnsiStringView FOnDemandHostGroup::CycleHost(int32& InOutIndex) const
{
	InOutIndex = (InOutIndex + 1) % Urls.Num();
	return Urls[InOutIndex];
}

FAnsiString FOnDemandHostGroup::GetTestPath() const
{
	TUniqueLock Lock(Mutex);
	return TestPath;
}

void FOnDemandHostGroup::TrySetTestPath(FAnsiStringView InTestPath)
{
	TUniqueLock Lock(Mutex);
	if (TestPath.IsEmpty())
	{
		TestPath = InTestPath;
	}
}

void FOnDemandHostGroup::Connect(int32 HostIndex)
{
	check(Urls.IsValidIndex(HostIndex));

	TUniqueLock Lock(Mutex);
	ErrorWindow.Reset();
	PrimaryIndex.store(HostIndex, std::memory_order_relaxed);
}

bool FOnDemandHostGroup::Disconnect()
{
	TUniqueLock Lock(Mutex);
	ErrorWindow.Reset();

	// Without a test path there is no way to reconnect, so the group stays connected
	if (TestPath.IsEmpty())
	{
		return false;
	}

	PrimaryIndex.store(INDEX_NONE, std::memory_order_relaxed);
	return true;
}

FOnDemandHostGroup::EReconnectionResult FOnDemandHostGroup::AttemptReconnection(bool bForce, FHostGroupConnectionTest ConnectionTest, FOnDemandHostGroupConnectionError* OutError)
{
	if (bForce)
	{
		PrimaryIndex.store(INDEX_NONE, std::memory_order_relaxed);
	}

	const FAnsiString CurrentTestPath = GetTestPath();
	const int32 CurrentIndex = GetPrimaryIndex();

	if (CurrentIndex == INDEX_NONE)
	{
		if (CurrentTestPath.IsEmpty())
		{
			Connect(0);
			return EReconnectionResult::Reconnected;
		}

		UE_LOGF(LogIas, Log, "[%ls] Trying to reconnect to any available endpoint...", *DebugName.ToString());

		FOnDemandHostGroupConnectionError Error;
		if (const int32 Index = ConnectionTest(Urls, CurrentTestPath, Error); Index != INDEX_NONE)
		{
			Connect(Index);
			UE_LOGF(LogIas, Log, "[%ls] Successfully reconnected to '%s'", *DebugName.ToString(), *Urls[Index]);
			return EReconnectionResult::Reconnected;
		}

		if (OutError != nullptr)
		{
			*OutError = Error;
		}

		return EReconnectionResult::FailedToConnect;
	}

	if (CurrentIndex != 0)
	{
		UE_LOGF(LogIas, Log, "[%ls] Trying to reconnect to primary endpoint...", *DebugName.ToString());
		FOnDemandHostGroupConnectionError Error;
		if (const int32 Index = ConnectionTest(TConstArrayView<FAnsiString>(Urls).Left(1), CurrentTestPath, Error); Index != INDEX_NONE)
		{
			PrimaryIndex.store(Index, std::memory_order_relaxed);
			UE_LOGF(LogIas, Log, "[%ls] Reconnected to primary host '%s'", *DebugName.ToString(), *Urls[Index]);
		}
		else
		{
			UE_LOGF(LogIas, Log, "[%ls] Failed to reconnect to primary host, connection remains '%s'", *DebugName.ToString(), *Urls[CurrentIndex]);
		}
	}

	return EReconnectionResult::AlreadyConnected;
}

void FOnDemandHostGroup::OnSuccessfulResponse()
{
	TUniqueLock Lock(Mutex);
	ErrorWindow.Add(false);
}

bool FOnDemandHostGroup::OnFailedResponse()
{
	float FailureRate = 0.0f;
	{
		TUniqueLock Lock(Mutex);
		ErrorWindow.Add(true);
		FailureRate = ErrorWindow.GetFailureRate();
	}

	UE_LOGF(LogIas, Verbose, "[%ls] %.2f%% the last %d HTTP requests failed", *DebugName.ToString(), FailureRate * 100.0f, GIasHttpErrorSampleCount);

	if (FailureRate > GIasHttpErrorHighWater && IsConnected() && Disconnect())
	{
		UE_LOGF(LogIas, Warning, "[%ls] Host group disabled due to high water mark of %.2f of the last %d requests reached",
			*DebugName.ToString(), GIasHttpErrorHighWater * 100.0f, GIasHttpErrorSampleCount);

		return true;
	}

	return false;
}

#if WITH_IOSTORE_ONDEMAND_TESTS

namespace HostGroupTests
{

static FSharedOnDemandHostGroup MakeTestGroup(TArray<FAnsiString>&& Urls)
{
	return MakeShared<FOnDemandHostGroup, ESPMode::ThreadSafe>(FName("Test"), MoveTemp(Urls), FAnsiString());
}

} // namespace HostGroupTests

TEST_CASE("IoStore::OnDemand::HostGroup::Group", "[IoStoreOnDemand][HostGroup]")
{
	using namespace HostGroupTests;

	SECTION("StartsConnectedOnFirstUrl")
	{
		FSharedOnDemandHostGroup HostGroup = MakeTestGroup({ "http://a", "http://b" });
		CHECK(HostGroup->IsConnected());
		CHECK(HostGroup->GetPrimaryIndex() == 0);
		CHECK(HostGroup->GetUrl(0) == "http://a");
		CHECK(HostGroup->GetUrl(2).IsEmpty());
		CHECK(HostGroup->GetUrl(INDEX_NONE).IsEmpty());
	}

	SECTION("CycleHost")
	{
		FSharedOnDemandHostGroup HostGroup = MakeTestGroup({ "http://a", "http://b", "http://c" });
		int32 Index = 0;
		CHECK(HostGroup->CycleHost(Index) == "http://b");
		CHECK(Index == 1);
		CHECK(HostGroup->CycleHost(Index) == "http://c");
		CHECK(HostGroup->CycleHost(Index) == "http://a");
		CHECK(Index == 0);
	}

	SECTION("TestPathFirstWins")
	{
		FSharedOnDemandHostGroup HostGroup = MakeTestGroup({ "http://a" });
		HostGroup->TrySetTestPath("");
		CHECK(HostGroup->GetTestPath().IsEmpty());
		HostGroup->TrySetTestPath("first");
		HostGroup->TrySetTestPath("second");
		CHECK(HostGroup->GetTestPath() == "first");
	}

	SECTION("NoTestPathNeverDisconnects")
	{
		FSharedOnDemandHostGroup HostGroup = MakeTestGroup({ "http://a" });
		CHECK(HostGroup->Disconnect() == false);
		CHECK(HostGroup->IsConnected());

		for (int32 Index = 0; Index < 64; ++Index)
		{
			CHECK(HostGroup->OnFailedResponse() == false);
		}
		CHECK(HostGroup->IsConnected());
	}

	SECTION("DisconnectsAboveHighWaterMark")
	{
		FSharedOnDemandHostGroup HostGroup = MakeTestGroup({ "http://a" });
		HostGroup->TrySetTestPath("test");

		const int32 SampleCount = int32(FMath::RoundUpToPowerOfTwo(GIasHttpErrorSampleCount));
		const int32 FailuresToDisconnect = FMath::FloorToInt32(float(SampleCount) * GIasHttpErrorHighWater) + 1;

		for (int32 Index = 0; Index < SampleCount; ++Index)
		{
			HostGroup->OnSuccessfulResponse();
		}

		for (int32 Index = 0; Index < FailuresToDisconnect - 1; ++Index)
		{
			CHECK(HostGroup->OnFailedResponse() == false);
		}

		LOG_SCOPE_VERBOSITY_OVERRIDE(LogIas, ELogVerbosity::Error);
		CHECK(HostGroup->OnFailedResponse());
		CHECK(HostGroup->IsConnected() == false);

		// Already disconnected, further failures do not report another disconnect
		CHECK(HostGroup->OnFailedResponse() == false);
	}

	SECTION("ConnectResetsErrorWindow")
	{
		FSharedOnDemandHostGroup HostGroup = MakeTestGroup({ "http://a", "http://b" });
		HostGroup->TrySetTestPath("test");

		for (int32 Index = 0; Index < GIasHttpErrorSampleCount / 2; ++Index)
		{
			HostGroup->OnFailedResponse();
		}

		HostGroup->Connect(1);
		CHECK(HostGroup->GetPrimaryIndex() == 1);
		CHECK(HostGroup->OnFailedResponse() == false);
		CHECK(HostGroup->IsConnected());
	}

	SECTION("ReconnectWithoutTestPathUsesFirstUrl")
	{
		FSharedOnDemandHostGroup HostGroup = MakeTestGroup({ "http://a", "http://b" });
		int32 NumTests = 0;
		auto ConnectionTest = [&NumTests](TConstArrayView<FAnsiString>, FAnsiStringView, FOnDemandHostGroupConnectionError&) -> int32
		{
			++NumTests;
			return INDEX_NONE;
		};

		CHECK(HostGroup->AttemptReconnection(true, ConnectionTest) == FOnDemandHostGroup::EReconnectionResult::Reconnected);
		CHECK(HostGroup->GetPrimaryIndex() == 0);
		CHECK(NumTests == 0);
	}

	SECTION("ReconnectToFallback")
	{
		FSharedOnDemandHostGroup HostGroup = MakeTestGroup({ "http://a", "http://b" });
		HostGroup->TrySetTestPath("test");

		int32 NumUrlsTested = 0;
		auto FallbackOnly = [&NumUrlsTested](TConstArrayView<FAnsiString> Urls, FAnsiStringView TestPath, FOnDemandHostGroupConnectionError&) -> int32
		{
			CHECK(TestPath == "test");
			NumUrlsTested = Urls.Num();
			return Urls.Num() > 1 ? 1 : INDEX_NONE;
		};

		CHECK(HostGroup->AttemptReconnection(true, FallbackOnly) == FOnDemandHostGroup::EReconnectionResult::Reconnected);
		CHECK(HostGroup->GetPrimaryIndex() == 1);
		CHECK(NumUrlsTested == 2);

		// Connected on a fallback, only the first url is tested and the fallback is kept when it fails
		CHECK(HostGroup->AttemptReconnection(false, FallbackOnly) == FOnDemandHostGroup::EReconnectionResult::AlreadyConnected);
		CHECK(HostGroup->GetPrimaryIndex() == 1);
		CHECK(NumUrlsTested == 1);

		auto AllUp = [](TConstArrayView<FAnsiString> Urls, FAnsiStringView TestPath, FOnDemandHostGroupConnectionError&) -> int32
		{
			return 0;
		};

		CHECK(HostGroup->AttemptReconnection(false, AllUp) == FOnDemandHostGroup::EReconnectionResult::AlreadyConnected);
		CHECK(HostGroup->GetPrimaryIndex() == 0);
	}

	SECTION("ReconnectFails")
	{
		FSharedOnDemandHostGroup HostGroup = MakeTestGroup({ "http://a" });
		HostGroup->TrySetTestPath("test");

		auto AllDown = [](TConstArrayView<FAnsiString> Urls, FAnsiStringView TestPath, FOnDemandHostGroupConnectionError& OutError) -> int32
		{
			OutError.Type = EOnDemandHostGroupConnectionErrorType::Http;
			OutError.HttpStatusCode = 403;
			return INDEX_NONE;
		};

		FOnDemandHostGroupConnectionError Error;
		CHECK(HostGroup->AttemptReconnection(true, AllDown, &Error) == FOnDemandHostGroup::EReconnectionResult::FailedToConnect);
		CHECK(HostGroup->IsConnected() == false);
		CHECK(Error.Type == EOnDemandHostGroupConnectionErrorType::Http);
		CHECK(Error.HttpStatusCode == 403);
	}

	SECTION("ConnectedOnFirstUrlIsNotTested")
	{
		FSharedOnDemandHostGroup HostGroup = MakeTestGroup({ "http://a", "http://b" });
		HostGroup->TrySetTestPath("test");

		int32 NumTests = 0;
		auto ConnectionTest = [&NumTests](TConstArrayView<FAnsiString>, FAnsiStringView, FOnDemandHostGroupConnectionError&) -> int32
		{
			++NumTests;
			return 0;
		};

		CHECK(HostGroup->AttemptReconnection(false, ConnectionTest) == FOnDemandHostGroup::EReconnectionResult::AlreadyConnected);
		CHECK(NumTests == 0);
	}
}

#endif // WITH_IOSTORE_ONDEMAND_TESTS

} // namespace UE::IoStore
