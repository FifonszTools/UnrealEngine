// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "OnDemandHostGroupRegistry.h"

#include "Algo/Sort.h"
#include "Async/UniqueLock.h"
#include "IO/HttpIoDispatcher.h"
#include "IO/IoStoreOnDemand.h"
#include "IO/IoStoreOnDemandInternals.h"
#include "Logging/LogMacros.h"
#include "Misc/ScopeRWLock.h"
#include "Misc/StringBuilder.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"
#include "String/Find.h"

#if !UE_BUILD_SHIPPING
#include "Internationalization/Regex.h"
#include "Misc/CommandLine.h"
#include "Misc/ConfigCacheIni.h"
#include "Misc/Parse.h"
#endif // !UE_BUILD_SHIPPING

#if WITH_IOSTORE_ONDEMAND_TESTS
#include "Algo/Find.h"
#include "Async/ParallelFor.h"
#include "Logging/LogScopedVerbosityOverride.h"
#include "TestHarness.h"
#include "TestMacros/Assertions.h"
#endif // WITH_IOSTORE_ONDEMAND_TESTS

namespace UE::IoStore
{

namespace HostGroupUrls
{

static constexpr FAnsiStringView SchemeDelimiter = "://";

TIoStatusOr<TArray<FAnsiString>> Normalize(TConstArrayView<FAnsiString> Urls, TFunctionRef<bool(FAnsiStringView Url)> ShouldSkipUrl)
{
	if (Urls.IsEmpty())
	{
		return FIoStatus(EIoErrorCode::InvalidParameter, TEXT("No URLs specified"));
	}

	TArray<FAnsiString> Normalized;
	Normalized.Reserve(Urls.Num());

	for (int32 Index = 0; Index < Urls.Num(); ++Index)
	{
		const FAnsiStringView Url = FAnsiStringView(Urls[Index]).TrimStartAndEnd();
		if (Url.IsEmpty())
		{
			return FIoStatus(EIoErrorCode::InvalidParameter, TEXT("Empty URL"));
		}

		FAnsiString NormalizedUrl;
		int32 HostStart = INDEX_NONE;
		if (const int32 SchemeEnd = UE::String::FindFirst(Url, SchemeDelimiter); SchemeEnd == INDEX_NONE)
		{
			NormalizedUrl = "https://";
			HostStart = NormalizedUrl.Len();
			NormalizedUrl.Append(Url.GetData(), Url.Len());
		}
		else if (Url.StartsWith("http://", ESearchCase::IgnoreCase) || Url.StartsWith("https://", ESearchCase::IgnoreCase))
		{
			/** The HTTP client only parses a lowercase scheme */
			NormalizedUrl = FAnsiString(Url.Left(SchemeEnd)).ToLower();
			NormalizedUrl.Append(Url.RightChop(SchemeEnd));
			HostStart = SchemeEnd + SchemeDelimiter.Len();
		}
		else
		{
			return FIoStatus(EIoErrorCode::InvalidParameter, FString(TEXT("Unsupported URL scheme in '")) + FString(Url) + TEXT("'"));
		}

		/** A url without a host registers but every request to it fails */
		FAnsiStringView Host = FAnsiStringView(NormalizedUrl).RightChop(HostStart);
		int32 PathStart = INDEX_NONE;
		if (Host.FindChar('/', PathStart))
		{
			Host.LeftInline(PathStart);
		}

		if (Host.IsEmpty() || Host.StartsWith(':'))
		{
			return FIoStatus(EIoErrorCode::InvalidParameter, FString(TEXT("No host in URL '")) + FString(Url) + TEXT("'"));
		}

		if (NormalizedUrl.EndsWith("/"))
		{
			NormalizedUrl.LeftChopInline(1);
		}

		if (ShouldSkipUrl(NormalizedUrl))
		{
			if (!Normalized.IsEmpty() || Urls.Num() - Index > 1)
			{
				UE_LOGF(LogIas, Log, "Skipping development CDN '%s' when creating host group", *NormalizedUrl);
				continue;
			}

			UE_LOGF(LogIas, Warning, "Cannot skip development CDN '%s' as it is the last possible url to create the host group", *NormalizedUrl);
		}

		Normalized.Emplace(MoveTemp(NormalizedUrl));
	}

	return Normalized;
}

FAnsiString MakeKey(TConstArrayView<FAnsiString> NormalizedUrls)
{
	TArray<FAnsiString> Hosts;
	Hosts.Reserve(NormalizedUrls.Num());

	for (const FAnsiString& Url : NormalizedUrls)
	{
		FAnsiStringView Scheme;
		FAnsiStringView Host = Url;
		if (const int32 SchemeEnd = UE::String::FindFirst(Host, SchemeDelimiter); SchemeEnd != INDEX_NONE)
		{
			Scheme = Host.Left(SchemeEnd);
			Host.RightChopInline(SchemeEnd + SchemeDelimiter.Len());
		}

		int32 PathStart = INDEX_NONE;
		if (Host.FindChar('/', PathStart))
		{
			Host.LeftInline(PathStart);
		}

		// The http client connects to scheme, host and port only, so the default ports and the path do not matter
		if (Scheme.Equals("https", ESearchCase::IgnoreCase) && Host.EndsWith(":443"))
		{
			Host.LeftChopInline(4);
		}
		else if (Scheme.Equals("http", ESearchCase::IgnoreCase) && Host.EndsWith(":80"))
		{
			Host.LeftChopInline(3);
		}

		TAnsiStringBuilder<256> HostKey;
		HostKey << Scheme << SchemeDelimiter << Host;
		Hosts.Emplace(FAnsiString(HostKey.ToView()).ToLower());
	}

	Algo::Sort(Hosts);

	TAnsiStringBuilder<512> Key;
	for (int32 Index = 0; Index < Hosts.Num(); ++Index)
	{
		if (Index > 0 && Hosts[Index] == Hosts[Index - 1])
		{
			continue;
		}

		if (Key.Len() > 0)
		{
			Key << '\n';
		}

		Key << Hosts[Index];
	}

	return FAnsiString(Key.ToView());
}

} // namespace HostGroupUrls

#if !UE_BUILD_SHIPPING

static bool ShouldSkipDevelopmentCdn(FAnsiStringView Url)
{
	struct FDevelopmentCdnCheck
	{
		FDevelopmentCdnCheck()
		{
			if (FParse::Param(FCommandLine::Get(), TEXT("Iax.EnableDevCDNs")) || GConfig == nullptr)
			{
				return;
			}

			FString ConfigRegex;
			GConfig->GetString(TEXT("Ias"), TEXT("DevelopmentCDNPattern"), ConfigRegex, GEngineIni);

			if (!ConfigRegex.IsEmpty())
			{
				Pattern = MakeUnique<FRegexPattern>(MoveTemp(ConfigRegex));
			}
		}

		bool IsDevelopmentCdn(FAnsiStringView Url) const
		{
			if (Pattern == nullptr)
			{
				return false;
			}

			FRegexMatcher Regex = FRegexMatcher(*Pattern, FString(Url));
			return Regex.FindNext();
		}

	private:
		TUniquePtr<FRegexPattern> Pattern;
	};

	static FDevelopmentCdnCheck DevelopmentCdnCheck;
	return DevelopmentCdnCheck.IsDevelopmentCdn(Url);
}

#else

static bool ShouldSkipDevelopmentCdn(FAnsiStringView Url)
{
	return false;
}

#endif // !UE_BUILD_SHIPPING

static FString JoinUrls(TConstArrayView<FAnsiString> Urls)
{
	TStringBuilder<512> Joined;
	for (const FAnsiString& Url : Urls)
	{
		if (Joined.Len() > 0)
		{
			Joined << TEXT(", ");
		}

		Joined << FString(Url);
	}

	return FString(Joined.ToView());
}

const FName FOnDemandHostGroupRegistry::DefaultHostGroupName = FName("Default");

FOnDemandHostGroupRegistry& FOnDemandHostGroupRegistry::Get()
{
	/** Never destroyed, the HTTP dispatcher thread can still use it during shutdown */
	static FOnDemandHostGroupRegistry* Instance = new FOnDemandHostGroupRegistry();
	return *Instance;
}

FIoStatus FOnDemandHostGroupRegistry::Register(FName Name, TConstArrayView<FAnsiString> Urls, FAnsiStringView TestPath)
{
	if (Name.IsNone())
	{
		return FIoStatus(EIoErrorCode::InvalidParameter, TEXT("Host group name cannot be empty"));
	}

	TIoStatusOr<TArray<FAnsiString>> NormalizeResult = HostGroupUrls::Normalize(Urls, ShouldSkipDevelopmentCdn);
	if (!NormalizeResult.IsOk())
	{
		return NormalizeResult.Status();
	}

	TArray<FAnsiString> NormalizedUrls = NormalizeResult.ConsumeValueOrDie();
	FAnsiString UrlKey = HostGroupUrls::MakeKey(NormalizedUrls);

	enum class ERegistration : uint8
	{
		ExistingName = 0,
		SharedUrls,
		NewHostGroup,
	};

	ERegistration Registration = ERegistration::ExistingName;
	FSharedOnDemandHostGroup HostGroup;
	{
		FWriteScopeLock Lock(Mutex);

		if (const FSharedOnDemandHostGroup* Existing = HostGroups.Find(Name))
		{
			HostGroup = *Existing;
		}
		else
		{
			for (const TPair<FName, FSharedOnDemandHostGroup>& Other : HostGroups)
			{
				if (Other.Value->GetUrlKey() == UrlKey)
				{
					HostGroup = Other.Value;
					break;
				}
			}

			if (HostGroup.IsValid())
			{
				Registration = ERegistration::SharedUrls;
			}
			else
			{
				Registration = ERegistration::NewHostGroup;
				HostGroup = MakeShared<FOnDemandHostGroup, ESPMode::ThreadSafe>(Name, MoveTemp(NormalizedUrls), FAnsiString(UrlKey));
			}

			HostGroups.Add(Name, HostGroup);
		}

		/** A test path for ignored urls could fail against the urls that were kept and prevent reconnection */
		if (Registration != ERegistration::ExistingName || HostGroup->GetUrlKey() == UrlKey)
		{
			HostGroup->TrySetTestPath(TestPath);
		}
	}

	switch (Registration)
	{
	case ERegistration::ExistingName:
		UE_CLOGF(HostGroup->GetUrlKey() != UrlKey, LogHttpIoDispatcher, Warning,
			"Host group '%ls' is already registered with different urls, keeping [%ls] and ignoring [%ls]",
			*Name.ToString(), *JoinUrls(HostGroup->GetUrls()), *JoinUrls(Urls));
		break;

	case ERegistration::SharedUrls:
		UE_LOGF(LogHttpIoDispatcher, Log, "Registered host group '%ls', using the urls of host group '%ls'",
			*Name.ToString(), *HostGroup->GetDebugName().ToString());
		break;

	case ERegistration::NewHostGroup:
		UE_LOGF(LogHttpIoDispatcher, Log, "Registered new host group '%ls'", *Name.ToString());
		for (const FAnsiString& Url : HostGroup->GetUrls())
		{
			UE_LOGF(LogHttpIoDispatcher, Log, "\t* %s", *Url);
		}
		break;
	}

	if (Registration != ERegistration::ExistingName)
	{
		HostGroupRegistered.Broadcast(Name);
	}

	return FIoStatus::Ok;
}

FIoStatus FOnDemandHostGroupRegistry::Register(const FOnDemandRegisterHostGroupArgs& Args)
{
	TArray<FAnsiString> Urls;
	Urls.Reserve(Args.Urls.Num());
	for (const FString& Url : Args.Urls)
	{
		Urls.Emplace(Url);
	}

	const FAnsiString TestPath(Args.TestPath);
	const FIoStatus Status = Register(Args.HostGroupName, Urls, TestPath);
	UE_CLOGF(!Status.IsOk(), LogIas, Warning, "Failed to register host group '%ls', reason '%ls'",
		*Args.HostGroupName.ToString(), *Status.ToString());

	return Status;
}

bool FOnDemandHostGroupRegistry::TryApplyTestPath(FName Name, FAnsiStringView TestPath)
{
	FReadScopeLock Lock(Mutex);

	const FSharedOnDemandHostGroup* HostGroup = HostGroups.Find(Name);
	if (HostGroup == nullptr)
	{
		return false;
	}

	(*HostGroup)->TrySetTestPath(TestPath);
	return true;
}

FSharedOnDemandHostGroup FOnDemandHostGroupRegistry::Find(FName Name) const
{
	FReadScopeLock Lock(Mutex);

	const FSharedOnDemandHostGroup* HostGroup = HostGroups.Find(Name);
	return HostGroup != nullptr ? *HostGroup : FSharedOnDemandHostGroup();
}

bool FOnDemandHostGroupRegistry::IsRegistered(FName Name) const
{
	FReadScopeLock Lock(Mutex);
	return HostGroups.Contains(Name);
}

bool FOnDemandHostGroupRegistry::IsConnected(FName Name) const
{
	FReadScopeLock Lock(Mutex);

	const FSharedOnDemandHostGroup* HostGroup = HostGroups.Find(Name);
	return HostGroup != nullptr && (*HostGroup)->IsConnected();
}

void FOnDemandHostGroupRegistry::ForEachHostGroup(TFunctionRef<void(TConstArrayView<FName> Names, const FOnDemandHostGroup& HostGroup)> Callback) const
{
	TArray<TPair<FSharedOnDemandHostGroup, TArray<FName>>> HostGroupNames;
	{
		FReadScopeLock Lock(Mutex);

		for (const TPair<FName, FSharedOnDemandHostGroup>& Entry : HostGroups)
		{
			TPair<FSharedOnDemandHostGroup, TArray<FName>>* Existing = HostGroupNames.FindByPredicate(
				[&Entry](const TPair<FSharedOnDemandHostGroup, TArray<FName>>& HostGroupName)
				{
					return HostGroupName.Key == Entry.Value;
				});

			if (Existing != nullptr)
			{
				Existing->Value.Add(Entry.Key);
			}
			else
			{
				HostGroupNames.Emplace(Entry.Value, TArray<FName>{ Entry.Key });
			}
		}
	}

	for (const TPair<FSharedOnDemandHostGroup, TArray<FName>>& HostGroupName : HostGroupNames)
	{
		Callback(HostGroupName.Value, *HostGroupName.Key);
	}
}

int32 FOnDemandHostGroupRegistry::GetNumHostGroups() const
{
	return GetHostGroups().Num();
}

int32 FOnDemandHostGroupRegistry::GetNumDisconnectedHostGroups() const
{
	int32 NumDisconnected = 0;
	for (const FSharedOnDemandHostGroup& HostGroup : GetHostGroups())
	{
		NumDisconnected += HostGroup->IsConnected() ? 0 : 1;
	}

	return NumDisconnected;
}

bool FOnDemandHostGroupRegistry::ResolveInitialConnection(FHostGroupConnectionTest ConnectionTest, const std::atomic_bool& bCancel, int32& OutNumReconnected)
{
	OutNumReconnected = 0;

	const TArray<FSharedOnDemandHostGroup> AllHostGroups = GetHostGroups();
	if (AllHostGroups.IsEmpty())
	{
		return false;
	}

	for (const FSharedOnDemandHostGroup& HostGroup : AllHostGroups)
	{
		const bool bHasTestPath = !HostGroup->GetTestPath().IsEmpty();

		FOnDemandHostGroupConnectionError Error;
		const FOnDemandHostGroup::EReconnectionResult Result = HostGroup->AttemptReconnection(true, ConnectionTest, &Error);
		if (Result == FOnDemandHostGroup::EReconnectionResult::Reconnected)
		{
			++OutNumReconnected;
		}

		if (bCancel.load(std::memory_order_relaxed))
		{
			continue;
		}

		FOnDemandHostGroupConnectionResult ConnectionResult{ .HostGroupName = HostGroup->GetDebugName() };
		if (Result == FOnDemandHostGroup::EReconnectionResult::FailedToConnect)
		{
			ConnectionResult.State = EOnDemandHostGroupConnectionState::Failed;
			ConnectionResult.Error = Error;
		}
		else
		{
			ConnectionResult.State = bHasTestPath ? EOnDemandHostGroupConnectionState::Connected : EOnDemandHostGroupConnectionState::Untested;
		}

		ReportConnectionResult(MoveTemp(ConnectionResult));
	}

	return true;
}

int32 FOnDemandHostGroupRegistry::Tick(FHostGroupConnectionTest ConnectionTest)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(FOnDemandHostGroupRegistry::Tick);

	int32 NumReconnected = 0;
	for (const FSharedOnDemandHostGroup& HostGroup : GetHostGroups())
	{
		if (HostGroup->AttemptReconnection(false, ConnectionTest) == FOnDemandHostGroup::EReconnectionResult::Reconnected)
		{
			++NumReconnected;
		}
	}

	return NumReconnected;
}

void FOnDemandHostGroupRegistry::DisconnectAll()
{
	for (const FSharedOnDemandHostGroup& HostGroup : GetHostGroups())
	{
		HostGroup->Disconnect();
	}
}

void FOnDemandHostGroupRegistry::SetConnectionResultHandler(FOnDemandHostGroupConnectionResultHandler Handler)
{
	TUniqueLock Lock(ConnectionResultMutex);
	ConnectionResultHandler = MoveTemp(Handler);

	if (ConnectionResultHandler)
	{
		for (const FOnDemandHostGroupConnectionResult& Result : PendingConnectionResults)
		{
			ConnectionResultHandler(Result);
		}

		PendingConnectionResults.Empty();
	}
}

void FOnDemandHostGroupRegistry::ReportConnectionResult(FOnDemandHostGroupConnectionResult Result)
{
	if (Result.State == EOnDemandHostGroupConnectionState::Failed)
	{
		UE_LOGF(LogIas, Warning, "[%ls] Failed the initial connection check on every url, error '%ls', error code %d, HTTP status %d",
			*Result.HostGroupName.ToString(), LexToString(Result.Error.Type), Result.Error.ErrorCode, Result.Error.HttpStatusCode);
	}

	TUniqueLock Lock(ConnectionResultMutex);
	if (ConnectionResultHandler)
	{
		ConnectionResultHandler(Result);
	}
	else
	{
		PendingConnectionResults.Add(MoveTemp(Result));
	}
}

TArray<FSharedOnDemandHostGroup> FOnDemandHostGroupRegistry::GetHostGroups() const
{
	TArray<FSharedOnDemandHostGroup> UniqueHostGroups;

	FReadScopeLock Lock(Mutex);
	UniqueHostGroups.Reserve(HostGroups.Num());
	for (const TPair<FName, FSharedOnDemandHostGroup>& Entry : HostGroups)
	{
		UniqueHostGroups.AddUnique(Entry.Value);
	}

	return UniqueHostGroups;
}

#if WITH_IOSTORE_ONDEMAND_TESTS

TEST_CASE("IoStore::OnDemand::HostGroup::Urls", "[IoStoreOnDemand][HostGroup]")
{
	auto NeverSkip = [](FAnsiStringView) -> bool
	{
		return false;
	};

	SECTION("Normalize")
	{
		TIoStatusOr<TArray<FAnsiString>> Result = HostGroupUrls::Normalize({ " cdn.example.com/ ", "http://other.example.com", "HTTPS://Upper.example.com" }, NeverSkip);
		REQUIRE(Result.IsOk());

		const TArray<FAnsiString> Urls = Result.ConsumeValueOrDie();
		REQUIRE(Urls.Num() == 3);
		CHECK(Urls[0] == "https://cdn.example.com");
		CHECK(Urls[1] == "http://other.example.com");
		CHECK(Urls[2] == "https://Upper.example.com");
	}

	SECTION("Invalid")
	{
		CHECK(HostGroupUrls::Normalize({}, NeverSkip).Status().GetErrorCode() == EIoErrorCode::InvalidParameter);
		CHECK(HostGroupUrls::Normalize({ "  " }, NeverSkip).Status().GetErrorCode() == EIoErrorCode::InvalidParameter);
		CHECK(HostGroupUrls::Normalize({ "ftp://cdn.example.com" }, NeverSkip).Status().GetErrorCode() == EIoErrorCode::InvalidParameter);
		CHECK(HostGroupUrls::Normalize({ "https://a.example.com", "ftp://b.example.com" }, NeverSkip).IsOk() == false);
	}

	SECTION("NoHost")
	{
		CHECK(HostGroupUrls::Normalize({ "/chunks" }, NeverSkip).Status().GetErrorCode() == EIoErrorCode::InvalidParameter);
		CHECK(HostGroupUrls::Normalize({ "https://" }, NeverSkip).Status().GetErrorCode() == EIoErrorCode::InvalidParameter);
		CHECK(HostGroupUrls::Normalize({ "https:///chunks" }, NeverSkip).Status().GetErrorCode() == EIoErrorCode::InvalidParameter);
		CHECK(HostGroupUrls::Normalize({ "http://:8080/chunks" }, NeverSkip).Status().GetErrorCode() == EIoErrorCode::InvalidParameter);
		CHECK(HostGroupUrls::Normalize({ "https://a.example.com", "/chunks" }, NeverSkip).IsOk() == false);

		TIoStatusOr<TArray<FAnsiString>> WithPort = HostGroupUrls::Normalize({ "localhost:8080/chunks" }, NeverSkip);
		REQUIRE(WithPort.IsOk());
		CHECK(WithPort.ValueOrDie() == TArray<FAnsiString>{ "https://localhost:8080/chunks" });
	}

	SECTION("SkipUrls")
	{
		auto SkipDev = [](FAnsiStringView Url) -> bool
		{
			return UE::String::FindFirst(Url, "dev") != INDEX_NONE;
		};

		TIoStatusOr<TArray<FAnsiString>> DevFirst = HostGroupUrls::Normalize({ "https://dev.example.com", "https://live.example.com" }, SkipDev);
		REQUIRE(DevFirst.IsOk());
		CHECK(DevFirst.ValueOrDie() == TArray<FAnsiString>{ "https://live.example.com" });

		TIoStatusOr<TArray<FAnsiString>> DevLast = HostGroupUrls::Normalize({ "https://live.example.com", "https://dev.example.com" }, SkipDev);
		REQUIRE(DevLast.IsOk());
		CHECK(DevLast.ValueOrDie() == TArray<FAnsiString>{ "https://live.example.com" });

		// The last url is kept rather than leaving the group empty
		LOG_SCOPE_VERBOSITY_OVERRIDE(LogIas, ELogVerbosity::Error);
		TIoStatusOr<TArray<FAnsiString>> AllDev = HostGroupUrls::Normalize({ "https://dev1.example.com", "https://dev2.example.com" }, SkipDev);
		REQUIRE(AllDev.IsOk());
		CHECK(AllDev.ValueOrDie() == TArray<FAnsiString>{ "https://dev2.example.com" });
	}

	SECTION("Key")
	{
		const FAnsiString Key = HostGroupUrls::MakeKey({ "https://a.example.com", "https://b.example.com" });
		CHECK(Key == HostGroupUrls::MakeKey({ "https://b.example.com", "https://a.example.com" }));
		CHECK(Key == HostGroupUrls::MakeKey({ "HTTPS://A.example.com", "https://b.example.com:443" }));
		CHECK(Key == HostGroupUrls::MakeKey({ "https://a.example.com/path", "https://b.example.com", "https://a.example.com" }));
		CHECK(Key != HostGroupUrls::MakeKey({ "https://a.example.com" }));
		CHECK(Key != HostGroupUrls::MakeKey({ "http://a.example.com", "http://b.example.com" }));
		CHECK(HostGroupUrls::MakeKey({ "http://a.example.com:80" }) == HostGroupUrls::MakeKey({ "http://a.example.com" }));
		CHECK(HostGroupUrls::MakeKey({ "http://a.example.com:8080" }) != HostGroupUrls::MakeKey({ "http://a.example.com" }));
	}
}

namespace HostGroupTests
{

static TArray<FAnsiString> GetUrls(const FSharedOnDemandHostGroup& HostGroup)
{
	return HostGroup.IsValid() ? TArray<FAnsiString>(HostGroup->GetUrls()) : TArray<FAnsiString>();
}

static void RequireRegister(FOnDemandHostGroupRegistry& Registry, FName Name, TConstArrayView<FAnsiString> Urls, FAnsiStringView TestPath)
{
	REQUIRE(Registry.Register(Name, Urls, TestPath).IsOk());
}

} // namespace HostGroupTests

TEST_CASE("IoStore::OnDemand::HostGroup::Registry", "[IoStoreOnDemand][HostGroup]")
{
	using namespace HostGroupTests;

	const FName Alice("Alice");
	const FName Bob("Bob");
	const TArray<FAnsiString> AliceUrls = { "https://a.example.com", "https://b.example.com" };
	const TArray<FAnsiString> BobUrls = { "https://b.example.com/", "https://a.example.com" };
	const TArray<FAnsiString> OtherUrls = { "https://c.example.com" };

	FOnDemandHostGroupRegistry Registry;

	TArray<FName> Broadcasts;
	Registry.OnHostGroupRegistered().AddLambda([&Broadcasts](const FName& Name)
	{
		Broadcasts.Add(Name);
	});

	SECTION("Register")
	{
		RequireRegister(Registry, Alice, AliceUrls, "test");
		CHECK(Registry.IsRegistered(Alice));
		CHECK(Broadcasts == TArray<FName>{ Alice });

		FSharedOnDemandHostGroup HostGroup = Registry.Find(Alice);
		REQUIRE(HostGroup.IsValid());
		CHECK(GetUrls(HostGroup) == AliceUrls);
		CHECK(HostGroup->GetTestPath() == "test");

		RequireRegister(Registry, Alice, AliceUrls, "ignored");
		CHECK(Registry.Find(Alice) == HostGroup);
		CHECK(HostGroup->GetTestPath() == "test");
		CHECK(Broadcasts.Num() == 1);
		CHECK(Registry.GetNumHostGroups() == 1);
	}

	SECTION("InvalidRegistration")
	{
		CHECK(Registry.Register(NAME_None, AliceUrls, "").IsOk() == false);
		CHECK(Registry.Register(Alice, TConstArrayView<FAnsiString>(), "").IsOk() == false);
		CHECK(Registry.Register(Alice, TArray<FAnsiString>{ "/chunks" }, "").IsOk() == false);
		CHECK(Registry.IsRegistered(Alice) == false);
		CHECK(Broadcasts.IsEmpty());
	}

	SECTION("ExistingNameInvalidUrls")
	{
		RequireRegister(Registry, Alice, AliceUrls, "");
		FSharedOnDemandHostGroup HostGroup = Registry.Find(Alice);

		/** The urls are validated before the name is looked up */
		CHECK(Registry.Register(Alice, TConstArrayView<FAnsiString>(), "test").IsOk() == false);
		CHECK(Registry.Register(Alice, TArray<FAnsiString>{ "" }, "test").IsOk() == false);
		CHECK(Registry.Register(Alice, TArray<FAnsiString>{ "ftp://a.example.com" }, "test").IsOk() == false);

		CHECK(Registry.Find(Alice) == HostGroup);
		CHECK(GetUrls(HostGroup) == AliceUrls);
		CHECK(HostGroup->GetTestPath().IsEmpty());
		CHECK(Broadcasts.Num() == 1);
	}

	SECTION("NamesShareUrls")
	{
		RequireRegister(Registry, Alice, AliceUrls, "");
		RequireRegister(Registry, Bob, BobUrls, "bob");

		FSharedOnDemandHostGroup HostGroup = Registry.Find(Alice);
		CHECK(Registry.Find(Bob) == HostGroup);
		CHECK(GetUrls(HostGroup) == AliceUrls);
		CHECK(HostGroup->GetTestPath() == "bob");
		CHECK(Registry.GetNumHostGroups() == 1);
		CHECK(Broadcasts == TArray<FName>{ Alice, Bob });

		int32 NumCallbacks = 0;
		TArray<FName> CallbackNames;
		Registry.ForEachHostGroup([&NumCallbacks, &CallbackNames](TConstArrayView<FName> Names, const FOnDemandHostGroup&)
		{
			++NumCallbacks;
			CallbackNames.Append(Names);
		});
		CHECK(NumCallbacks == 1);
		CHECK(CallbackNames.Num() == 2);
		CHECK(CallbackNames.Contains(Alice));
		CHECK(CallbackNames.Contains(Bob));
	}

	SECTION("DifferentUrlsKeepFirst")
	{
		RequireRegister(Registry, Alice, AliceUrls, "");

		LOG_SCOPE_VERBOSITY_OVERRIDE(LogHttpIoDispatcher, ELogVerbosity::Error);
		RequireRegister(Registry, Alice, OtherUrls, "other");
		CHECK(GetUrls(Registry.Find(Alice)) == AliceUrls);
		CHECK(Registry.Find(Alice)->GetTestPath().IsEmpty());
		CHECK(Registry.GetNumHostGroups() == 1);

		RequireRegister(Registry, Alice, AliceUrls, "test");
		CHECK(Registry.Find(Alice)->GetTestPath() == "test");
	}

	SECTION("TryApplyTestPath")
	{
		CHECK(Registry.TryApplyTestPath(Alice, "test") == false);

		RequireRegister(Registry, Alice, AliceUrls, "");
		CHECK(Registry.TryApplyTestPath(Alice, "test"));
		CHECK(Registry.Find(Alice)->GetTestPath() == "test");

		// The first test path wins
		CHECK(Registry.TryApplyTestPath(Alice, "other"));
		CHECK(Registry.Find(Alice)->GetTestPath() == "test");
		CHECK(Broadcasts.Num() == 1);
	}

	SECTION("ConcurrentRegister")
	{
		constexpr int32 NumTasks = 64;
		std::atomic<int32> NumFailures{ 0 };

		// Half of the tasks register "Even" with different urls, which warns on every attempt
		LOG_SCOPE_VERBOSITY_OVERRIDE(LogHttpIoDispatcher, ELogVerbosity::Error);
		ParallelFor(NumTasks, [&Registry, &AliceUrls, &OtherUrls, &NumFailures](int32 TaskIndex)
		{
			const FName Name = TaskIndex % 2 == 0 ? FName("Even") : FName("Odd", TaskIndex);
			for (int32 Iteration = 0; Iteration < 16; ++Iteration)
			{
				if (!Registry.Register(Name, TaskIndex % 3 == 0 ? AliceUrls : OtherUrls, "").IsOk())
				{
					NumFailures.fetch_add(1);
					continue;
				}

				if (!Registry.TryApplyTestPath(Name, ""))
				{
					NumFailures.fetch_add(1);
				}
			}
		});

		CHECK(NumFailures.load() == 0);
		CHECK(Registry.IsRegistered(FName("Even")));
		CHECK(Registry.GetNumHostGroups() == 2);
	}

	SECTION("Reconnection")
	{
		int32 NumReconnected = 0;
		const std::atomic_bool bCancel = false;
		auto AllUp = [](TConstArrayView<FAnsiString>, FAnsiStringView, FOnDemandHostGroupConnectionError&) -> int32
		{
			return 0;
		};

		CHECK(Registry.ResolveInitialConnection(AllUp, bCancel, NumReconnected) == false);

		RequireRegister(Registry, Alice, AliceUrls, "test");
		RequireRegister(Registry, Bob, OtherUrls, "");

		CHECK(Registry.ResolveInitialConnection(AllUp, bCancel, NumReconnected));
		CHECK(NumReconnected == 2);
		CHECK(Registry.GetNumDisconnectedHostGroups() == 0);
		CHECK(Registry.IsConnected(Alice));
		CHECK(Registry.IsConnected(Bob));
		CHECK(Registry.IsConnected(FName("Unregistered")) == false);

		// Only the group with a test path can disconnect
		Registry.DisconnectAll();
		CHECK(Registry.GetNumDisconnectedHostGroups() == 1);
		CHECK(Registry.IsConnected(Alice) == false);
		CHECK(Registry.IsConnected(Bob));
		CHECK(Registry.Tick(AllUp) == 1);
		CHECK(Registry.GetNumDisconnectedHostGroups() == 0);
	}

	SECTION("InitialConnectionResults")
	{
		const FName Carol("Carol");
		const TArray<FAnsiString> CarolUrls = { "https://d.example.com" };

		/** Alice's urls fail, Bob's connect and Carol has no test path */
		RequireRegister(Registry, Alice, AliceUrls, "test");
		RequireRegister(Registry, Bob, OtherUrls, "test");
		RequireRegister(Registry, Carol, CarolUrls, "");

		auto AliceDown = [](TConstArrayView<FAnsiString> Urls, FAnsiStringView, FOnDemandHostGroupConnectionError& OutError) -> int32
		{
			if (Urls[0] == "https://a.example.com")
			{
				OutError.Type = EOnDemandHostGroupConnectionErrorType::Timeout;
				return INDEX_NONE;
			}

			return 0;
		};

		auto FindResult = [](TConstArrayView<FOnDemandHostGroupConnectionResult> Results, FName Name) -> const FOnDemandHostGroupConnectionResult*
		{
			return Algo::FindBy(Results, Name, &FOnDemandHostGroupConnectionResult::HostGroupName);
		};

		/** No handler is bound yet, so the results are kept until one is */
		std::atomic_bool bCancel = false;
		int32 NumReconnected = 0;
		CHECK(Registry.ResolveInitialConnection(AliceDown, bCancel, NumReconnected));
		CHECK(NumReconnected == 2);
		CHECK(Registry.IsConnected(Alice) == false);
		CHECK(Registry.IsConnected(Bob));
		CHECK(Registry.IsConnected(Carol));

		TArray<FOnDemandHostGroupConnectionResult> Results;
		Registry.SetConnectionResultHandler([&Results](const FOnDemandHostGroupConnectionResult& Result)
		{
			Results.Add(Result);
		});

		REQUIRE(Results.Num() == 3);

		const FOnDemandHostGroupConnectionResult* AliceResult = FindResult(Results, Alice);
		REQUIRE(AliceResult != nullptr);
		CHECK(AliceResult->State == EOnDemandHostGroupConnectionState::Failed);
		CHECK(AliceResult->Error.Type == EOnDemandHostGroupConnectionErrorType::Timeout);
		CHECK(AliceResult->Error.ErrorCode == -1);
		CHECK(AliceResult->Error.HttpStatusCode == 0);

		const FOnDemandHostGroupConnectionResult* BobResult = FindResult(Results, Bob);
		REQUIRE(BobResult != nullptr);
		CHECK(BobResult->State == EOnDemandHostGroupConnectionState::Connected);
		CHECK(BobResult->Error.Type == EOnDemandHostGroupConnectionErrorType::None);

		const FOnDemandHostGroupConnectionResult* CarolResult = FindResult(Results, Carol);
		REQUIRE(CarolResult != nullptr);
		CHECK(CarolResult->State == EOnDemandHostGroupConnectionState::Untested);
		CHECK(CarolResult->Error.Type == EOnDemandHostGroupConnectionErrorType::None);

		/** With a handler bound, the results are passed on as they happen */
		Results.Reset();
		CHECK(Registry.ResolveInitialConnection(AliceDown, bCancel, NumReconnected));
		CHECK(Results.Num() == 3);

		/** Later reconnection attempts report nothing */
		Results.Reset();
		CHECK(Registry.Tick(AliceDown) == 0);
		CHECK(Results.IsEmpty());

		/** A cancelled check reports nothing, because its tests did not try every url */
		bCancel = true;
		CHECK(Registry.ResolveInitialConnection(AliceDown, bCancel, NumReconnected));
		CHECK(Results.IsEmpty());
	}
}

#endif // WITH_IOSTORE_ONDEMAND_TESTS

} // namespace UE::IoStore
