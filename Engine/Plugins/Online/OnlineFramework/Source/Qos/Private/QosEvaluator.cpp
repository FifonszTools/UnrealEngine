// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "QosEvaluator.h"
#include "TimerManager.h"
#include "QosModule.h"
#include "QosStats.h"
#include "Algo/AllOf.h"
#include "Engine/World.h"
#include "Icmp.h"
#include "SocketSubsystem.h"
#include "SocketTypes.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(QosEvaluator)

UQosEvaluator::UQosEvaluator(const FObjectInitializer& ObjectInitializer)
	: Super(ObjectInitializer)
	, ParentWorld(nullptr)
	, StartTimestamp(0.0)
	, bInProgress(false)
	, bCancelOperation(false)
	, AnalyticsProvider(nullptr)
	, QosStats(nullptr)
{
}

void UQosEvaluator::SetWorld(UWorld* InWorld)
{
	ParentWorld = InWorld;
}

void UQosEvaluator::SetAnalyticsProvider(TSharedPtr<IAnalyticsProvider> InAnalyticsProvider)
{
	AnalyticsProvider = InAnalyticsProvider;
}

void UQosEvaluator::Cancel()
{
	bCancelOperation = true;
}

void UQosEvaluator::FindDatacenters(const FQosParams& InParams, const TArray<FQosRegionInfo>& InRegions, const TArray<FQosDatacenterInfo>& InDatacenters, const FOnQosSearchComplete& InCompletionDelegate)
{
	if (!IsActive())
	{
		bInProgress = true;
		StartTimestamp = FPlatformTime::Seconds();

		StartAnalytics();

		Datacenters.Empty(InDatacenters.Num());
		for (const FQosRegionInfo& Region : InRegions)
		{
			if (Region.IsPingable())
			{
				int32 NumDatacenters = 0;
				for (const FQosDatacenterInfo& Datacenter : InDatacenters)
				{
					if (Datacenter.RegionId == Region.RegionId)
					{
						if (Datacenter.IsPingable())
						{
							Datacenters.Emplace(Datacenter, Region.IsUsable());
							NumDatacenters++;
						}
						else
						{
							UE_LOGF(LogQos, Verbose, "Skipping datacenter [%ls]", *Datacenter.Id);
						}
					}
				}

				if (NumDatacenters == 0)
				{
					UE_LOGF(LogQos, Warning, "Region [%ls] has no usable datacenters", *Region.RegionId);
				}
			}
			else
			{
				UE_LOGF(LogQos, Verbose, "Skipping region [%ls]", *Region.RegionId);
			}
		}

		// Ping list of known servers defined by config
		PingRegionServers(InParams, InCompletionDelegate);
	}
	else
	{
		UE_LOGF(LogQos, Log, "Qos evaluation already in progress, ignoring");
		// Just trigger delegate now (Finalize resets state vars)
		GetWorldTimerManager().SetTimerForNextTick(FTimerDelegate::CreateLambda([InCompletionDelegate]() {
			InCompletionDelegate.ExecuteIfBound(EQosCompletionResult::Failure, TArray<FDatacenterQosInstance>(), nullptr, nullptr);
		}));
	}
}

void UQosEvaluator::CalculatePingAverages(int32 TimeToDiscount)
{
	UE_LOGF(LogQos, Verbose, "ping average detail per datacenter:");
	for (FDatacenterQosInstance& Datacenter : Datacenters)
	{
		int32 NumResults = 0;
		int32 NumUnreachable = 0;
		for (int32 PingIdx = 0; PingIdx < Datacenter.PingResults.Num(); PingIdx++)
		{
			if (Datacenter.PingResults[PingIdx] != UNREACHABLE_PING)
			{
				NumResults++;
			}
			else
			{
				NumUnreachable++;
			}
		}

		// Rank the datacenter by its faster address family.
		TOptional<int32> FastestAvgPing;
		for (FQosFamilyPingStats* FamilyStats : { &Datacenter.IPv4Stats, &Datacenter.IPv6Stats })
		{
			FamilyStats->AvgPingMs = FamilyStats->NumResponses > 0 ? FamilyStats->TotalPingMs / FamilyStats->NumResponses : UNREACHABLE_PING;
			if (FamilyStats->NumResponses > 0 && Datacenter.IsFamilyViable(*FamilyStats))
			{
				FastestAvgPing = FMath::Min(FastestAvgPing.Get(FamilyStats->AvgPingMs), FamilyStats->AvgPingMs);
			}
		}
		const int32 RawAvgPing = FastestAvgPing.Get(UNREACHABLE_PING);

		Datacenter.AvgPingMs = RawAvgPing;
		if (RawAvgPing != UNREACHABLE_PING)
		{
			Datacenter.AvgPingMs = FMath::Max<int32>(RawAvgPing - TimeToDiscount, 1);
		}

		UE_LOGF(LogQos, Verbose, "\t%ls (%ls): %d/%d queries succeeded, average ping: %dms (adj: %dms); IPv4 %d min %dms avg %dms, IPv6 %d min %dms avg %dms",
			*Datacenter.Definition.Id, *Datacenter.Definition.RegionId, NumResults, NumResults + NumUnreachable, Datacenter.AvgPingMs, RawAvgPing,
			Datacenter.IPv4Stats.NumResponses, Datacenter.IPv4Stats.MinPingMs, Datacenter.IPv4Stats.AvgPingMs,
			Datacenter.IPv6Stats.NumResponses, Datacenter.IPv6Stats.MinPingMs, Datacenter.IPv6Stats.AvgPingMs);

		if (QosStats.IsValid())
		{
			QosStats->RecordRegionInfo(Datacenter, NumResults);
		}
	}
}

bool UQosEvaluator::AreAllRegionsComplete()
{
	for (FDatacenterQosInstance& Region : Datacenters)
	{
		if (Region.Definition.bEnabled && Region.Result == EQosDatacenterResult::Invalid)
		{
			return false;
		}
	}

	return true;
}

void UQosEvaluator::OnEchoManyCompleted(FIcmpEchoManyCompleteResult FinalResult, const FOnQosSearchComplete& InQosSearchCompleteDelegate)
{
	UE_LOGF(LogQos, Log, "UQosEvaluator OnEchoManyCompleted; result status=%d", int(FinalResult.Status));

	// Copy our aggregated ping results to the appropriate datacenter result sets

	for (const FIcmpEchoManyResult& EchoManyResult : FinalResult.AllResults)
	{
		const FIcmpEchoResult& Result = EchoManyResult.EchoResult;
		const FIcmpTarget& Target = EchoManyResult.Target;

		// Find datacenter that matches the original request's target address for this result.
		FDatacenterQosInstance* const FoundDatacenter = FindDatacenterByAddress(
			Datacenters, Target.Address, Target.Port);

		if (FoundDatacenter)
		{
			FDatacenterQosInstance& Region = *FoundDatacenter;

			UE_LOGF(LogQos, VeryVerbose, "Ping Complete %ls %ls: %d",
				*Region.Definition.ToDebugString(), *Result.ResolvedAddress, static_cast<int32>(Result.Time * 1000.0f));

			FQosFamilyPingStats& FamilyStats = Target.ProtocolType == FNetworkProtocolTypes::IPv6 ? Region.IPv6Stats : Region.IPv4Stats;

			int32 PingInMs = UNREACHABLE_PING;
			const bool bSuccess = (Result.Status == EIcmpResponseStatus::Success);
			if (bSuccess)
			{
				PingInMs = static_cast<int32>(Result.Time * 1000.0f);

				++FamilyStats.NumResponses;
				FamilyStats.TotalPingMs += PingInMs;
				FamilyStats.MinPingMs = FMath::Min(FamilyStats.MinPingMs, PingInMs);
				int32& AddressMinPingMs = FamilyStats.MinPingMsByAddress.FindOrAdd(Result.ResolvedAddress, UNREACHABLE_PING);
				AddressMinPingMs = FMath::Min(AddressMinPingMs, PingInMs);
			}

			if (QosStats.IsValid())
			{
				const FString& DatacenterId = Region.Definition.Id;

				UE_LOGF(LogQos, VeryVerbose, "Record Qos attempt; ping=%d ms", PingInMs);
				QosStats->RecordQosAttempt(DatacenterId, Result.ResolvedAddress, PingInMs, bSuccess);
			}

			if (bSuccess)
			{
				++Region.NumResponses;
			}
			++FamilyStats.NumPings;
			Region.PingResults.Add(PingInMs);

			UE_LOGF(LogQos, VeryVerbose, "Got %d ping results (%d reachable) for datacenter (%ls, %ls)",
						 Region.PingResults.Num(), Region.NumResponses, *Region.Definition.Id, *Region.Definition.RegionId);
		}
		else
		{
			UE_LOGF(LogQos, Verbose, "could not find matching datacenter for result (%ls) from %ls:%d!", LexToString(Result.Status), *Target.Address, Target.Port);
		}
	}

	if (FinalResult.Status == EIcmpEchoManyStatus::Success)
	{
		for (FDatacenterQosInstance& Datacenter : Datacenters)
		{
			if (Datacenter.Definition.IsPingable() && Datacenter.Result == EQosDatacenterResult::Invalid)
			{
				Datacenter.LastCheckTimestamp = FPlatformTime::Seconds();
				const bool bAllAnswered = Datacenter.IPv4Stats.HasAnsweredAll() || Datacenter.IPv6Stats.HasAnsweredAll();
				Datacenter.Result = bAllAnswered ? EQosDatacenterResult::Success : EQosDatacenterResult::Incomplete;
			}
		}
	}

	EQosCompletionResult CompletionResult = EQosCompletionResult::Invalid;

	switch (FinalResult.Status)
	{
	case EIcmpEchoManyStatus::Success:
	{
		UE_LOGF(LogQos, Verbose, "Qos complete in %0.2f s  (all regions: %ls)",
			FPlatformTime::Seconds() - StartTimestamp, AreAllRegionsComplete() ? TEXT("yes") : TEXT("no"));

		CompletionResult = EQosCompletionResult::Success;
		CalculatePingAverages();
		FString SelectedSubRegion;
		FString SelectedRegion;
		InQosSearchCompleteDelegate.ExecuteIfBound(CompletionResult, Datacenters, &SelectedRegion, &SelectedSubRegion);

		if (QosStats.IsValid())
		{
			QosStats->SetChosenRegion(MoveTemp(SelectedRegion));
			QosStats->SetChosenSubRegion(MoveTemp(SelectedSubRegion));
		}
		EndAnalytics(CompletionResult);
	}
	break;

	case EIcmpEchoManyStatus::Failure:
	{
		UE_LOGF(LogQos, Verbose, "Qos failed after in %0.2f s", FPlatformTime::Seconds() - StartTimestamp);

		CompletionResult = EQosCompletionResult::Failure;
		EndAnalytics(CompletionResult);
		InQosSearchCompleteDelegate.ExecuteIfBound(CompletionResult, Datacenters, nullptr, nullptr);
	}
	break;

	case EIcmpEchoManyStatus::Canceled:
	{
		UE_LOGF(LogQos, Verbose, "Qos canceled after %0.2f s", FPlatformTime::Seconds() - StartTimestamp);

		CompletionResult = EQosCompletionResult::Canceled;
		EndAnalytics(CompletionResult);
		InQosSearchCompleteDelegate.ExecuteIfBound(CompletionResult, Datacenters, nullptr, nullptr);
	}
	break;

	default:
		break;
	};

	UE_LOGF(LogQos, Verbose, "UQosEvaluator OnEchoManyCompleted; Qos result=%d", int(CompletionResult));
}

void UQosEvaluator::StartAnalytics()
{
	if (AnalyticsProvider.IsValid())
	{
		ensure(!QosStats.IsValid());
		QosStats = MakeShareable(new FQosDatacenterStats());
		QosStats->StartQosPass();
	}
}

void UQosEvaluator::EndAnalytics(EQosCompletionResult CompletionResult)
{
	if (QosStats.IsValid())
	{
		if (CompletionResult != EQosCompletionResult::Canceled)
		{
			EDatacenterResultType ResultType = EDatacenterResultType::Failure;
			if (CompletionResult != EQosCompletionResult::Failure)
			{
				ResultType = EDatacenterResultType::Normal;
			}
			QosStats->EndQosPass(ResultType);
			QosStats->Upload(AnalyticsProvider);
		}

		QosStats = nullptr;
	}
}

UWorld* UQosEvaluator::GetWorld() const
{
	UWorld* World = ParentWorld.Get();
	check(World);
	return World;
}

FTimerManager& UQosEvaluator::GetWorldTimerManager() const
{
	return GetWorld()->GetTimerManager();
}

void UQosEvaluator::ResetDatacenterPingResults()
{
	for (FDatacenterQosInstance& Datacenter : Datacenters)
	{
		if (Datacenter.Definition.IsPingable())
		{
			Datacenter.Result = EQosDatacenterResult::Invalid;
		}
	}
}

namespace
{
	enum class EPingHostKind
	{
		DnsName,
		IPv4Address,
		IPv6Address,
	};

	/**
	 * Returns the kind of host that the text names. IPv6 addresses contain colons. IPv4 addresses contain digits and dots and no
	 * other characters. The rest are considered DNS names.
	 */
	EPingHostKind GetPingHostKind(const FString& Host)
	{
		if (Host.Contains(TEXT(":")))
		{
			return EPingHostKind::IPv6Address;
		}
		const bool bOnlyDigitsAndDots = Algo::AllOf(Host, [](const TCHAR Char) { return Char == TEXT('.') || FChar::IsDigit(Char); });
		return bOnlyDigitsAndDots ? EPingHostKind::IPv4Address : EPingHostKind::DnsName;
	}

	/** A datacenter's ping servers, grouped by address kind. */
	struct FPingServerGroups
	{
		TArray<const FQosPingServerInfo*> Names;
		TArray<const FQosPingServerInfo*> IPv4Literals;
		TArray<const FQosPingServerInfo*> IPv6Literals;
	};

	FPingServerGroups GroupPingServers(const TArray<FQosPingServerInfo>& Servers)
	{
		FPingServerGroups Groups;
		for (const FQosPingServerInfo& Server : Servers)
		{
			switch (GetPingHostKind(Server.Address))
			{
			case EPingHostKind::DnsName:
				Groups.Names.Add(&Server);
				break;
			case EPingHostKind::IPv4Address:
				Groups.IPv4Literals.Add(&Server);
				break;
			case EPingHostKind::IPv6Address:
				Groups.IPv6Literals.Add(&Server);
				break;
			}
		}
		return Groups;
	}
}

TArray<FIcmpTarget>& UQosEvaluator::PopulatePingRequestList(TArray<FIcmpTarget>& OutTargets,
	const TArray<FDatacenterQosInstance>& Datacenters, int32 NumTestsPerRegion)
{
	for (const FDatacenterQosInstance& Datacenter : Datacenters)
	{
		if (Datacenter.Definition.IsPingable())
		{
			PopulatePingRequestList(OutTargets, Datacenter.Definition, NumTestsPerRegion);
		}
		else
		{
			UE_LOGF(LogQos, Verbose, "Datacenter disabled %ls", *Datacenter.Definition.ToDebugString());
		}
	}

	return OutTargets;
}

TArray<FIcmpTarget>& UQosEvaluator::PopulatePingRequestList(TArray<FIcmpTarget>& OutTargets,
	const FQosDatacenterInfo& DatacenterDefinition, int32 NumTestsPerRegion)
{
	const FPingServerGroups Groups = GroupPingServers(DatacenterDefinition.Servers);

	auto AddRoundRobin = [&OutTargets](const TArray<const FQosPingServerInfo*>& Servers, const FName Family, const int32 NumPings)
	{
		if (Servers.Num() == 0)
		{
			return;
		}
		const int32 StartIdx = FMath::RandHelper(Servers.Num());
		for (int32 PingIdx = 0; PingIdx < NumPings; ++PingIdx)
		{
			const FQosPingServerInfo& Server = *Servers[(StartIdx + PingIdx) % Servers.Num()];
			OutTargets.Add(FIcmpTarget(Server.Address, Server.Port, Family));
		}
	};

	// DNS names ping both address families.
	TArray<const FQosPingServerInfo*> NamesAndIPv4Literals = Groups.Names;
	NamesAndIPv4Literals.Append(Groups.IPv4Literals);

	AddRoundRobin(NamesAndIPv4Literals, FNetworkProtocolTypes::IPv4, NumTestsPerRegion);
	if (ISocketSubsystem::IsIPv6Enabled())
	{
		AddRoundRobin(Groups.Names, FNetworkProtocolTypes::IPv6, NumTestsPerRegion);
		AddRoundRobin(Groups.IPv6Literals, FNetworkProtocolTypes::IPv6, NumTestsPerRegion);
	}

	return OutTargets;
}

FDatacenterQosInstance *const UQosEvaluator::FindDatacenterByAddress(TArray<FDatacenterQosInstance>& Datacenters,
	const FString& ServerAddress, int32 ServerPort)
{
	// Ugly O(n^2) search to find matching datacenter.  Maybe reverse-lookup table/set would be better here.
	for (FDatacenterQosInstance& Datacenter : Datacenters)
	{
		for (const FQosPingServerInfo& Server : Datacenter.Definition.Servers)
		{
			if ((Server.Address == ServerAddress) && (Server.Port == ServerPort))
			{
				return &Datacenter;
			}
		}
	}

	return nullptr;
}

bool UQosEvaluator::PingRegionServers(const FQosParams& InParams, const FOnQosSearchComplete& InQosSearchCompleteDelegate)
{
	const int32 NumTestsPerRegion = InParams.NumTestsPerRegion;

	TArray<FIcmpTarget> Targets;
	PopulatePingRequestList(Targets, Datacenters, NumTestsPerRegion);

	if (0 == Targets.Num())
	{
		// Nothing to do if no servers provided in the list of datacenters.
		InQosSearchCompleteDelegate.ExecuteIfBound(EQosCompletionResult::Failure, Datacenters, nullptr, nullptr);
		return false;
	}

	// Clear the ping results (i.e. set results as invalid) for all datacenters that can be pinged.
	ResetDatacenterPingResults();

	auto PingCompletionCallback = FIcmpEchoManyCompleteDelegate::CreateWeakLambda(this,
		[this, InQosSearchCompleteDelegate](FIcmpEchoManyCompleteResult FinalResult)
	{
		// Process total data set from async task
		OnEchoManyCompleted(FinalResult, InQosSearchCompleteDelegate);
	});

	FUDPPing::UDPEchoMany(Targets, InParams.Timeout, PingCompletionCallback);

	return true;
}

