// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "UbaHordeAgentManager.h"
#include "UbaHordeDemandUtils.h"
#include "HAL/Event.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformTime.h"
#include "Misc/ConfigCacheIni.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Misc/ScopeExit.h"
#include "Storage/StorageClient.h"
#include "Storage/Clients/BundleStorageClient.h"
#include "Storage/Clients/MemoryStorageClient.h"
#include "Storage/Clients/FileStorageClient.h"
#include "Storage/Nodes/ChunkNode.h"
#include "Storage/Nodes/DirectoryNode.h"
#include "Storage/BlobWriter.h"
#include "UbaBase.h"
#include "UbaHordeAgent.h"
#include "UbaDefaultConstants.h"
#include <atomic>
#include <filesystem>
#include <fstream>

#if WITH_SSL
THIRD_PARTY_INCLUDES_START
#include <openssl/rand.h>
THIRD_PARTY_INCLUDES_END
#endif

namespace UbaCoordinatorHordeModule
{
	// Creates the key UBA expects for -crypto= and AddClient: 16 random bytes as 32 hex characters
	static bool CreateUbaCryptoKey(FString& OutKey)
	{
	#if WITH_SSL
		uint8 Bytes[16];
		if (RAND_bytes(Bytes, sizeof(Bytes)) != 1)
		{
			return false;
		}
		OutKey = BytesToHexLower(Bytes, sizeof(Bytes));
		FMemory::Memzero(Bytes, sizeof(Bytes));
		return true;
	#else
		return false;
	#endif
	}

	static bool bHordeForwardAgentLogs = false;
	static FAutoConsoleVariableRef CVarUbaControllerHordeForwardAgentLogs(
		TEXT("r.UbaHorde.ForwardAgentLogs"),
		bHordeForwardAgentLogs,
		TEXT("Enables or disables logging of stdout on agent side to show in controller log."));

#if PLATFORM_MAC
	constexpr uint32 EstimatedCoreCountPerInstance = 16;
#else
	constexpr uint32 EstimatedCoreCountPerInstance = 32;
#endif
}

FUbaHordeAgentManager::FUbaHordeAgentManager(const FString& InWorkingDir, const FString& InBinariesPath)
	:	WorkingDir(InWorkingDir)
	,	BinariesPath(InBinariesPath)
	,	HordeMetaClient(MakeUnique<FUbaHordeMetaClient>())
	,	LastRequestFailTime(0)
	,	TargetCoreCount(0)
	,	EstimatedCoreCount(0)
	,   ActiveCoreCount(0)
	,	AgentsActive(0)
	,	AgentsRequesting(0)
	,	AgentsInProgress(0)
	,	bAskForAgents(true)
	,	bStopping(false)
	,	SessionId(FGuid::NewGuid().ToString(EGuidFormats::DigitsWithHyphensLower))
	,	QueuedCoreCount(0)
	,	ConnectedCoreCount(0)
{
}

FUbaHordeAgentManager::~FUbaHordeAgentManager()
{
	Stop();

	TArray<TUniquePtr<FHordeAgentWrapper>> AgentsToJoin;
	{
		FScopeLock AgentsScopeLock(&AgentsLock);
		AgentsToJoin = MoveTemp(Agents);
	}

	for (TUniquePtr<FHordeAgentWrapper>& Wrapper : AgentsToJoin)
	{
		Wrapper->Thread.Join();
		FGenericPlatformProcess::ReturnSynchEventToPool(Wrapper->ShouldExit);
	}

	if (LoginThread.IsJoinable())
	{
		LoginThread.Join();
	}

	// Agent callbacks can update the status while their threads are shutting down.
	// Publish the terminal state after every agent has exited so the trace does not
	// retain a stale "Running" or "Retrying" message after the build has finished.
	UpdateStatus(TEXT("Stopped"));
}

void FUbaHordeAgentManager::Stop()
{
	// bStopping must be set before ShouldExit is triggered below (under AgentsLock) so
	// SetTargetCoreCount never mistakes a still-running agent for a finished one.
	bStopping = true;
	bAskForAgents = false;

	// Before the final zero, so no helper starts after it
	{
		FScopeLock AgentsScopeLock(&AgentsLock);
		for (TUniquePtr<FHordeAgentWrapper>& Wrapper : Agents)
		{
			Wrapper->ShouldExit->Trigger();
		}
	}

	// Complete HTTP futures after publishing the exit signal so request threads that
	// observe ShouldExit can unwind even if cancellation runs completion delegates.
	// Allocation only, so the final zero below can still be sent.
	HordeMetaClient->CancelAllocationRequests();

	// Cancel each live agent so any in-progress Poll / ReadResponse / BeginCommunication
	// returns immediately. Without this, agent threads can sit in Poll draining incoming
	// messages while the destructor's sequential join waits on the slowest one.
	{
		FScopeLock AgentsScopeLock(&AgentsLock);
		for (TUniquePtr<FHordeAgentWrapper>& Wrapper : Agents)
		{
			FScopeLock Lock(&Wrapper->AgentLock);
			if (Wrapper->Agent)
			{
				Wrapper->Agent->Cancel();
			}
		}
	}

	// Before CancelRequests, which would cancel the zero
	ReportFinalDemand();

	HordeMetaClient->CancelRequests();
}

void FUbaHordeAgentManager::SetTargetCoreCount(uint32 Count)
{
	// Reap finished agent threads first, even when no longer asking for agents, so dead
	// wrappers neither accumulate nor count against HordeMaxWorkers below.
	// Before Stop(), ShouldExit is only triggered by the agent thread itself as its last action.
	{
		FScopeLock AgentsScopeLock(&AgentsLock);
		if (bStopping)
		{
			return;
		}
		for (auto Iterator = Agents.CreateIterator(); Iterator; ++Iterator)
		{
			TUniquePtr<FHordeAgentWrapper>& Agent = *Iterator;
			if (Agent->ShouldExit->Wait(0))
			{
				Agent->Thread.Join();
				FGenericPlatformProcess::ReturnSynchEventToPool(Agent->ShouldExit);
				Iterator.RemoveCurrentSwap();
			}
		}
	}

	if (!bAskForAgents)
	{
		return;
	}
	const FUbaHordeConfig& Config = FUbaHordeConfig::Get();
	TargetCoreCount = FMath::Min((uint32)Config.HordeMaxCores, Count);
	// Reports never log in, so log in again here once Horde rejects the token
	const double Now = FPlatformTime::Seconds();
	if (HordeMetaClient->IsLoginExpired() && Now >= NextLoginSeconds && !bLoginThreadRunning.Exchange(true))
	{
		NextLoginSeconds = Now + LoginRetrySeconds; // A login can be interactive, so not retried at once
		if (LoginThread.IsJoinable())
		{
			LoginThread.Join(); // Already finished
		}
		LoginThread = FThread(TEXT("HordeLogin"), [this]()
			{
				HordeMetaClient->RefreshExpiredHttpClient();
				bLoginThreadRunning = false;
			});
	}
	ReportDemand();

	while (EstimatedCoreCount < TargetCoreCount && GetAgentCount() < Config.HordeMaxWorkers)
	{
		if (!bAskForAgents)
		{
			return;
		}

		//UE_LOGF(LogUbaHorde, Display, "Requested new agent. Estimated core count: %u, Target core count: %u", EstimatedCoreCount.Load(), TargetCoreCount.Load());
		RequestAgent();
	}

	UpdateStatus(nullptr);
}

void FUbaHordeAgentManager::SetDemandWeights(float ReadyWeight, float RemainingWeight, float QueueThreshold, uint32 HostMaxCoreCount)
{
	FScopeLock Lock(&DemandLock);
	bHasDemandWeights = true;
	DemandReadyWeight = ReadyWeight;
	DemandRemainingWeight = RemainingWeight;
	DemandQueueThreshold = QueueThreshold;
	DemandHostMaxCores = HostMaxCoreCount;
}

uba::DemandReport FUbaHordeAgentManager::GetDemandReport()
{
	uba::DemandInputs In;
	In.connectedCores = ConnectedCoreCount.Load();
	In.startedCores = ActiveCoreCount.Load();
	In.assignedCores = QueuedCoreCount.Load();
	In.hasWeights = bHasDemandWeights;
	In.readyWeight = DemandReadyWeight;
	In.remainingWeight = DemandRemainingWeight;
	In.queueThreshold = DemandQueueThreshold;
	In.targetCoreCount = TargetCoreCount.Load();
	In.maxCores = (uint32)FUbaHordeConfig::Get().HordeMaxCores;
	if (DemandHostMaxCores && DemandHostMaxCores < In.maxCores)
	{
		In.maxCores = DemandHostMaxCores;
	}
	// Assigned or started helpers, as UnrealBuildTool counts them
	In.atWorkerLimit = int32(AgentsInProgress.Load() + AgentsActive.Load()) >= FUbaHordeConfig::Get().HordeMaxWorkers;
	return uba::MakeDemandReport(In);
}

bool FUbaHordeAgentManager::SendDemandNoLock(const uba::DemandReport& Report)
{
	const FString Body = UbaHordeDemand::BuildResourceNeedsBody(SessionId, FUbaHordeConfig::Get().GetHordePool(), Report, ++DemandSequence);
	// Not under BundleRefPathsLock: an agent thread can hold it for a helper's lifetime
	TSharedPtr<FUbaHordeMetaClient::HordeResourceNeedsPromise> Promise = HordeMetaClient->DeclareResourceNeeds(*DemandClusterId, Body, DemandInFlightRequest);
	if (!Promise)
	{
		return false;
	}
	DemandInFlight = Promise->GetFuture();
	Log(ELogVerbosity::Verbose, TEXT("Reporting demand: %u cores needed, %u active, %u queued, %lld remaining"), Report.needed, Report.active, Report.queued, Report.remaining);
	return true;
}

void FUbaHordeAgentManager::ReportDemand()
{
	FScopeLock Lock(&DemandLock);
	const double Now = FPlatformTime::Seconds();
	if (DemandInFlight.IsValid() && !DemandInFlight.IsReady() && Demand.GiveUpIfOverdue(Now, DemandReportTimeoutSeconds))
	{
		if (DemandInFlightRequest)
		{
			DemandInFlightRequest->CancelRequest();
		}
		DemandInFlight = {};
		DemandInFlightRequest.Reset();
	}
	if (DemandInFlight.IsValid() && DemandInFlight.IsReady())
	{
		Demand.Complete(DemandInFlight.Get());
		DemandInFlight = {};
		DemandInFlightRequest.Reset();
	}
	if (DemandClusterId.IsEmpty() || HordeMetaClient->IsResourceNeedsUnsupported())
	{
		return;
	}
	const uba::DemandReport Report = GetDemandReport();
	if (Demand.BeginReport(Report, Now, FMath::Max(1, FUbaHordeConfig::Get().HordeDemandPeriod)) && !SendDemandNoLock(Report))
	{
		Demand.NotSent();
	}
}

void FUbaHordeAgentManager::ReportFinalDemand()
{
	if (bFinalDemandReported.Exchange(true))
	{
		return; // The destructor calls Stop() again
	}
	if (HordeMetaClient->IsResourceNeedsUnsupported())
	{
		return;
	}
	// One budget, half of it for the report in flight, so Stop() never blocks long and the zero still has time
	const double Start = FPlatformTime::Seconds();
	const double InFlightDeadline = Start + FinalDemandBudgetSeconds / 2;
	const double Deadline = Start + FinalDemandBudgetSeconds;
	const auto RemainingUntil = [](double Until) { return FTimespan::FromSeconds(FMath::Max(0.0, Until - FPlatformTime::Seconds())); };
	const auto WithLock = [this](const auto& Func) { FScopeLock Lock(&DemandLock); Func(); };
	const auto Wait = [&](TFuture<bool>& Future, double Until) { return Future.IsValid() && Future.WaitFor(RemainingUntil(Until)) && Future.Get(); };

	const bool bZeroed = uba::FinishDemand(Demand, FPlatformTime::Seconds(), WithLock,
		[&]()
		{
			TFuture<bool> InFlight;
			FHttpRequestPtr Request;
			WithLock([&]() { InFlight = MoveTemp(DemandInFlight); Request = MoveTemp(DemandInFlightRequest); });
			if (InFlight.IsValid() && !InFlight.WaitFor(RemainingUntil(InFlightDeadline)) && Request)
			{
				Request->CancelRequest(); // Horde ignores it if it lands after the zero
			}
			return InFlight.IsValid() && InFlight.IsReady() && InFlight.Get();
		},
		[&]()
		{
			TFuture<bool> Zero;
			bool bSent = false;
			WithLock([&]() { bSent = !DemandClusterId.IsEmpty() && SendDemandNoLock(uba::DemandReport{ 0, 0, 0, 0 }); Zero = MoveTemp(DemandInFlight); });
			return bSent && Wait(Zero, Deadline);
		});
	if (!bZeroed)
	{
		Log(ELogVerbosity::Warning, TEXT("This session's final zero demand was not accepted or not sent; Horde expires it within 2 minutes"));
	}
}

void FUbaHordeAgentManager::SetAddClientCallback(FAddClientCallback* Callback, void* UserData)
{
	AddClientCallback = Callback;
	AddClientUserData = UserData;
}

void FUbaHordeAgentManager::SetIsAgentConnectedCallback(FIsAgentConnectedCallback* Callback, void* UserData)
{
	IsAgentConnectedCallback = Callback;
	IsAgentConnectedUserData = UserData;
}

void FUbaHordeAgentManager::SetUpdateStatusCallback(FUpdateStatusCallback* Callback, void* UserData)
{
	UpdateStatusCallback = Callback;
	UpdateStatusUserData = UserData;
}

void FUbaHordeAgentManager::SetLogCallback(FLogCallback* Callback, void* UserData)
{
	LogCallback = Callback;
	LogUserData = UserData;
}

int32 FUbaHordeAgentManager::GetAgentCount() const
{
	FScopeLock AgentsScopeLock(&AgentsLock);
	return Agents.Num();
}

uint32 FUbaHordeAgentManager::GetActiveCoreCount() const
{
	return ActiveCoreCount;
}

bool FUbaHordeAgentManager::RequestCacheServer(FString& OutCacheEndpoint, FString& OutCacheSessionKey, bool& bOutWriteAccess)
{
	FScopeLock ScopeLock(&BundleRefPathsLock);
	if (!bHttpClientInitialized)
	{
		if (!HordeMetaClient->RefreshHttpClient())
		{
			Log(ELogVerbosity::Warning, TEXT("Failed to create HttpClient for cache server request"));
			return false;
		}
		bHttpClientInitialized = true;
	}
	ScopeLock.Unlock();

	const FUbaHordeConfig& Config = FUbaHordeConfig::Get();

	// Resolve cluster ID if set to auto
	FHordeClusterInfo ClusterInfo;
	if (Config.HordeCluster == FUbaHordeConfig::ClusterAuto)
	{
		const FString HordeRequestJsonBody = FUbaHordeMetaClient::BuildHordeRequestJsonBody(
			Config.HordeConnectionMode == EUbaHordeConnectionMode::Direct ? Config.GetHordePool() : TEXT(""),
			Config.HordeConnectionMode,
			Config.HordeEncryption,
			*Config.HordeCondition,
			false, // not exclusive for cache lookup
			Config.bHordeAllowWine
		);
		TSharedPtr<FUbaHordeMetaClient::HordeClusterPromise> ClusterPromise = HordeMetaClient->RequestClusterId(HordeRequestJsonBody);
		if (!ClusterPromise)
		{
			Log(ELogVerbosity::Warning, TEXT("Failed to resolve Horde cluster ID for cache server request"));
			return false;
		}
		TFuture<TTuple<FHttpResponsePtr, FHordeClusterInfo>> ClusterFuture = ClusterPromise->GetFuture();
		ClusterFuture.Wait();
		ClusterInfo = ClusterFuture.Get().Value;
		if (ClusterInfo.ClusterId.IsEmpty())
		{
			ClusterInfo.ClusterId = TEXT("default");
		}
	}
	else
	{
		ClusterInfo.ClusterId = Config.HordeCluster;
	}

	TSharedPtr<FUbaHordeMetaClient::HordeCacheServerPromise> Promise = HordeMetaClient->RequestCacheServer(*ClusterInfo.ClusterId);
	if (!Promise)
	{
		Log(ELogVerbosity::Warning, TEXT("Failed to request Horde cache server from cluster: %ls"), *ClusterInfo.ClusterId);
		return false;
	}

	TFuture<TTuple<FHttpResponsePtr, FHordeCacheServerInfo>> Future = Promise->GetFuture();
	Future.Wait();
	FHordeCacheServerInfo CacheInfo = Future.Get().Value;

	if (CacheInfo.CacheEndpoint.IsEmpty())
	{
		Log(ELogVerbosity::Display, TEXT("No cache server available from Horde cluster: %ls"), *ClusterInfo.ClusterId);
		return false;
	}

	OutCacheEndpoint = CacheInfo.CacheEndpoint;
	OutCacheSessionKey = CacheInfo.CacheSessionKey;
	bOutWriteAccess = CacheInfo.bWriteAccess;
	return true;
}

// Creates a bundle blob (one of several chunks of a file) to be uploaded to Horde
// This code has been adopted from the HordeTest project.
// See 'Engine/Source/Programs/Horde/Samples/HordeTest/Main.cpp'.
static FBlobHandleWithHash CreateHordeBundleBlob(const std::filesystem::path& Path, FBlobWriter& Writer, int64& OutLength, FIoHash& OutStreamHash)
{
	OutLength = 0;

	FChunkNodeWriter ChunkWriter(Writer);

	std::ifstream Stream(Path, std::ios::binary);

	char ReadBuffer[4096];
	while (!Stream.eof())
	{
		Stream.read(ReadBuffer, sizeof(ReadBuffer));

		const int64 ReadSize = static_cast<int64>(Stream.gcount());
		if (ReadSize == 0)
		{
			break;
		}
		OutLength += ReadSize;

		ChunkWriter.Write(FMemoryView(ReadBuffer, ReadSize));
	}

	return ChunkWriter.Flush(OutStreamHash);
}

static FDirectoryEntry CreateHordeBundleDirectoryEntry(const std::filesystem::path& Path, FBlobWriter& Writer)
{
	FDirectoryNode DirectoryNode;

	int64 BlobLength = 0;
	FIoHash StreamHash;
	FBlobHandleWithHash Target = CreateHordeBundleBlob(Path, Writer, BlobLength, StreamHash);

	EFileEntryFlags Flags = EFileEntryFlags::Executable;
	FFileEntry NewEntry(Target, FUtf8String(Path.filename().string().c_str()), Flags, BlobLength, StreamHash, FSharedBufferView());

	const FUtf8String Name = NewEntry.Name;
	const int64 Length = NewEntry.Length;
	DirectoryNode.NameToFile.Add(Name, MoveTemp(NewEntry));

	FBlobHandle DirectoryHandle = DirectoryNode.Write(Writer);

	return FDirectoryEntry(DirectoryHandle, FIoHash(), FUtf8String(Path.filename().string().c_str()), Length);
}

static bool CreateHordeBundleFromFile(const std::filesystem::path& InputFilename, const std::filesystem::path& OutputFilename)
{
	check(!InputFilename.empty());

	TSharedRef<FFileStorageClient> FileStorage = MakeShared<FFileStorageClient>(OutputFilename.parent_path());
	TSharedRef<FBundleStorageClient> Storage = MakeShared<FBundleStorageClient>(FileStorage);

	TUniquePtr<FBlobWriter> Writer = Storage->CreateWriter("");
	FDirectoryEntry RootEntry = CreateHordeBundleDirectoryEntry(InputFilename, *Writer.Get());
	Writer->Flush();

	FFileStorageClient::WriteRefToFile(OutputFilename, RootEntry.Target->GetLocator());
	return true;
}

void FUbaHordeAgentManager::RequestAgent()
{
	FScopeLock AgentsScopeLock(&AgentsLock);
	if (!bAskForAgents)
	{
		return;
	}
	EstimatedCoreCount += UbaCoordinatorHordeModule::EstimatedCoreCountPerInstance;
	FHordeAgentWrapper& Wrapper = *Agents.Emplace_GetRef(MakeUnique<FHordeAgentWrapper>());
	Wrapper.AgentId = NextAgentId++;

	Wrapper.ShouldExit = FGenericPlatformProcess::GetSynchEventFromPool(true);

	Wrapper.Thread = FThread(*FString::Printf(TEXT("HordeAgent %u"), Wrapper.AgentId), [this, &Wrapper]() { ThreadAgent(Wrapper); });
}

// Helper class to manage raw and auto-released strings for UBA agent command line arguments.
class FUbaAgentArguments
{
	TArray<const char*> RawArguments;
	TArray<FAnsiString> ArgumentStrings;
public:
	FUbaAgentArguments(int32 InitialArgumentCapapcity = 16)
	{
		RawArguments.Reserve(InitialArgumentCapapcity);
	}
	void AddRaw(const char* InArgument)
	{
		RawArguments.Add(InArgument);
	}
	void Add(const FAnsiString& InArgument)
	{
		ArgumentStrings.Add(InArgument);
	}
	void Finalize()
	{
		RawArguments.Reserve(RawArguments.Num() + ArgumentStrings.Num());
		for (const FAnsiString& Argument : ArgumentStrings)
		{
			RawArguments.Add(*Argument);
		}
	}
	const TArray<const char*>& Get() const
	{
		return RawArguments;
	}
};

void FUbaHordeAgentManager::ThreadAgent(FHordeAgentWrapper& Wrapper)
{
	const FUbaHordeConfig& Config = FUbaHordeConfig::Get();

	FEvent& ShouldExit = *Wrapper.ShouldExit;
	TUniquePtr<FUbaHordeAgent> Agent;
	bool bSuccess = false;

	ON_SCOPE_EXIT
	{
		{
			// Clear the manager's view of the agent before destroying it, so the destructor
			// can't race with Cancel().
			FScopeLock Lock(&Wrapper.AgentLock);
			Wrapper.Agent = nullptr;
		}
		if (Agent)
		{
			Agent->CloseConnection();
		}
		ShouldExit.Trigger();
	};

	int MachineCoreCount = 0;

	// If no host is specified, we need to start the agent in listen mode
	const bool bUseListen = Config.HordeHost.IsEmpty();

	FString UbaAgentIp;
	FHordeRemoteMachineInfo::FPortInfo UbaPort, UbaProxyPort;
	FString UbaCryptoKey; // Empty when the UBA connection is not encrypted

	{
		ON_SCOPE_EXIT{ EstimatedCoreCount -= UbaCoordinatorHordeModule::EstimatedCoreCountPerInstance; };

		#if PLATFORM_WINDOWS
		const char* AppName = "UbaAgent.exe";
		#else
		const char* AppName = "UbaAgent";
		#endif

		FScopeLock ScopeLock(&BundleRefPathsLock);

		// An earlier agent may have hit a permanent failure while this one was waiting for the lock.
		// Leave its status in place instead of retrying (and possibly overwriting it with "Running").
		if (!bAskForAgents)
		{
			return;
		}

		if (BundleRefPaths.IsEmpty())
		{
			struct FBundleRec
			{
				const TCHAR* Filename;
				const TCHAR* BundleRef;
				bool Optional;
			};
			const FBundleRec BundleRecs[] =
			{
#if PLATFORM_WINDOWS
				{ TEXT("UbaAgent.exe"), TEXT("UbaAgent.Bundle.ref"), false },
				{ TEXT("UbaWine.dll.so"), TEXT("UbaWine.Bundle.ref"), true },
#elif PLATFORM_LINUX
				{ TEXT("UbaAgent"), TEXT("UbaAgent.Bundle.ref"), false },
				{ TEXT("UbaAgent.debug"), TEXT("UbaAgent.debug.Bundle.ref"), true },
				//{ TEXT("libclang_rt.tsan.so"), TEXT("Tsan.Bundle.ref") }, // for debugging
#elif PLATFORM_MAC
				{ TEXT("UbaAgent"), TEXT("UbaAgent.Bundle.ref"), false },
#endif
			};

			for (const FBundleRec& Rec : BundleRecs)
			{
				const FString FilePath = FPaths::Combine(BinariesPath, Rec.Filename);
				FString BundlePath = FPaths::Combine(WorkingDir, Rec.BundleRef);

				if (!FPaths::FileExists(*FilePath))
				{
					if (Rec.Optional)
					{
						Log(ELogVerbosity::Warning, TEXT("Failed to find optional %ls for Horde bundle"), *FilePath);
						continue;
					}
					else
					{
						Log(ELogVerbosity::Error, TEXT("Failed to create Horde bundle for: %ls"), *FilePath);
						bAskForAgents = false;
						UpdateStatus(TEXT("Failed to create bundle"));
						return;
					}
				}

				if (!CreateHordeBundleFromFile(*FilePath, *BundlePath))
				{
					Log(ELogVerbosity::Error, TEXT("Failed to create Horde bundle for: %ls"), *FilePath);
					bAskForAgents = false;
					UpdateStatus(TEXT("Failed to create bundle"));
					return;
				}
				Log(ELogVerbosity::Display, TEXT("Created Horde bundle for: %ls"), *FilePath);
				BundleRefPaths.Add(BundlePath);
			}
		}

		if (!bHttpClientInitialized)
		{
			// Failing to connect is treated as transient (login/token hiccups recover). Agents queued on
			// BundleRefPathsLock retry one at a time, no more often than every 5 seconds.
			if (LastConnectFailTime != 0)
			{
				uint64 CurrentTime = FPlatformTime::Cycles64();
				uint32 MsSinceLastFail = uint32(double(CurrentTime - LastConnectFailTime) * FPlatformTime::GetSecondsPerCycle() * 1000);
				if (MsSinceLastFail < 5000)
				{
					if (ShouldExit.Wait(5000 - MsSinceLastFail))
					{
						return;
					}
				}
			}

			UpdateStatus(TEXT("Connecting..."));
			// Initialize HTTP lazily so configuration has been read before we connect.
			if (!HordeMetaClient->RefreshHttpClient())
			{
				if (LastConnectFailTime == 0)
				{
					Log(ELogVerbosity::Warning, TEXT("Failed to create HttpClient for UbaAgent. Will keep retrying every 5 seconds"));
				}
				LastConnectFailTime = FPlatformTime::Cycles64();
				UpdateStatus(TEXT("Failed to connect. Retrying..."));
				return;
			}
			if (LastConnectFailTime != 0)
			{
				Log(ELogVerbosity::Display, TEXT("Created HttpClient for UbaAgent after earlier failure"));
				LastConnectFailTime = 0;
			}
			bHttpClientInitialized = true;
			UpdateStatus(TEXT("Running"));
		}

		if (!bAskForAgents)
		{
			return;
		}

		bool bRequestInFlight = false;
		ON_SCOPE_EXIT
		{
			if (bRequestInFlight)
			{
				--AgentsRequesting;
				UpdateStatus(nullptr);
			}
		};

		if (LastRequestFailTime == 0)
		{
			ScopeLock.Unlock();
		}
		else
		{
			// Try to reduce pressure on horde by not asking for machines more frequent than every 5 seconds if failed to retrieve last time
			uint64 CurrentTime = FPlatformTime::Cycles64();
			uint32 MsSinceLastFail = uint32(double(CurrentTime - LastRequestFailTime) * FPlatformTime::GetSecondsPerCycle() * 1000);
			if (MsSinceLastFail < 5000)
			{
				if (ShouldExit.Wait(5000 - MsSinceLastFail))
				{
					return;
				}
			}
		}

		if (ActiveCoreCount >= TargetCoreCount)
		{
			UpdateStatus(nullptr);
			return;
		}

		++AgentsRequesting;
		bRequestInFlight = true;
		UpdateStatus(nullptr);

		// Initialize horde request with connection mode preference and encryption.
		// Pool ID is superseded by cluster ID, but it still has to be provided if default cluster and direct mode is used.
		constexpr bool bExclusiveAccess = true;
		uint32 RequestIndex;
		{
			FScopeLock IndicesScopeLock(&RequestIndicesLock);
			RequestIndex = RequestIndices.Acquire();
		}
		bool bRequestServed = false;
		ON_SCOPE_EXIT
		{
			if (!bRequestServed)
			{
				FScopeLock IndicesScopeLock(&RequestIndicesLock); // Not AgentsLock: SetTargetCoreCount waits on this thread while holding it
				RequestIndices.Release(RequestIndex);
			}
		};
		const FString RequestId = FString::Printf(TEXT("%s-agent-%u"), *SessionId, RequestIndex);
		const FString HordeRequestJsonBody = HordeMetaClient->BuildHordeRequestJsonBody(
			Config.HordeConnectionMode == EUbaHordeConnectionMode::Direct ? Config.GetHordePool() : TEXT(""),
			Config.HordeConnectionMode,
			Config.HordeEncryption,
			*Config.HordeCondition,
			bExclusiveAccess,
			Config.bHordeAllowWine,
			*RequestId
		);

		// Resolve cluster ID through Horde if "_auto" was specified
		FHordeClusterInfo ClusterInfo;
		bool bClusterResolved = true;
		if (Config.HordeCluster == FUbaHordeConfig::ClusterAuto)
		{
			TSharedPtr<FUbaHordeMetaClient::HordeClusterPromise> Promise = HordeMetaClient->RequestClusterId(HordeRequestJsonBody);
			if (!Promise)
			{
				Log(ELogVerbosity::Display, TEXT("Failed to resolve Horde cluster ID with HTTP/Json request: %ls"), *HordeRequestJsonBody);
				return;
			}
			TFuture<TTuple<FHttpResponsePtr, FHordeClusterInfo>> Future = Promise->GetFuture();
			Future.Wait(); // Stop() cancels the HTTP request, completing its promise.
			if (ShouldExit.Wait(0))
			{
				return;
			}
			ClusterInfo = Future.Get().Value;
			bClusterResolved = !ClusterInfo.ClusterId.IsEmpty();
			if (!bClusterResolved)
			{
				// Demand waits for a cluster Horde actually named
				UE_LOGF(LogUbaHorde, Display, "Failed to resolve Horde cluster ID; requesting a machine from the default cluster");
				ClusterInfo.ClusterId = TEXT("default");
			}
			else
			{
				UE_LOGF(LogUbaHorde, Verbose, "Received resolved cluster ID from Horde: %ls", *ClusterInfo.ClusterId);
			}
		}
		else
		{
			// Otherwise, just adopt specified cluster identifier
			ClusterInfo.ClusterId = Config.HordeCluster;
		}

		if (bClusterResolved && !ClusterInfo.ClusterId.IsEmpty())
		{
			FScopeLock Lock(&DemandLock);
			if (DemandClusterId.IsEmpty())
			{
				DemandClusterId = ClusterInfo.ClusterId;
			}
		}

		// Request Horde machine for UBA agent
		TSharedPtr<FUbaHordeMetaClient::HordeMachinePromise> Promise = HordeMetaClient->RequestMachine(HordeRequestJsonBody, *ClusterInfo.ClusterId);
		if (!Promise)
		{
			Log(ELogVerbosity::Display, TEXT("Failed to request Horde machine from cluster: %ls"), *ClusterInfo.ClusterId);
			return;
		}
		TFuture<TTuple<FHttpResponsePtr, FHordeRemoteMachineInfo>> Future = Promise->GetFuture();
		Future.Wait();
		if (ShouldExit.Wait(0))
		{
			return;
		}
		FHordeRemoteMachineInfo MachineInfo = Future.Get().Value;
		--AgentsRequesting;
		bRequestInFlight = false;

		// If the machine couldn't be assigned, just ignore this agent slot
		if (MachineInfo.GetConnectionAddress().IsEmpty())
		{
			UE_CLOGF(!LastRequestFailTime, LogUbaHorde, Verbose, "No resources available in Horde. Will keep retrying until %u cores are used (Currently have %u)", TargetCoreCount.Load(), ActiveCoreCount.Load());
			LastRequestFailTime = FPlatformTime::Cycles64();
			UpdateStatus(nullptr);
			return;
		}

		LastRequestFailTime = 0;
		bRequestServed = true;

		++AgentsInProgress;
		QueuedCoreCount += MachineInfo.LogicalCores;
		bool bAgentInProgress = true;
		UpdateStatus(nullptr);

		ON_SCOPE_EXIT
		{
			if (bAgentInProgress)
			{
				--AgentsInProgress;
				QueuedCoreCount -= MachineInfo.LogicalCores;
				UpdateStatus(nullptr);
			}
		};

		ScopeLock.Unlock();



		if (ShouldExit.Wait(0))
		{
			return;
		}

		Agent = MakeUnique<FUbaHordeAgent>(MachineInfo, &ShouldExit);

		if (!Agent->IsValid())
		{
			return;
		}

		// Publish the agent so the manager destructor can Cancel it if shutdown happens
		// during BeginCommunication / UploadBinaries / the main Poll loop below.
		{
			FScopeLock Lock(&Wrapper.AgentLock);
			Wrapper.Agent = Agent.Get();
		}

		if (ShouldExit.Wait(0))
		{
			return;
		}

		if (!Agent->BeginCommunication())
		{
			return;
		}

		for (const FString& Bundle : BundleRefPaths)
		{
			TArray<uint8> Locator;
			if (!FFileHelper::LoadFileToArray(Locator, *Bundle))
			{
				Log(ELogVerbosity::Error, TEXT("Cannot launch Horde processes for UBA controller because bundle path could not be found: %ls"), *Bundle);
				return;
			}
			Locator.Add('\0');

			FString BundleDirectory = FPaths::GetPath(Bundle);

			if (ShouldExit.Wait(0))
			{
				return;
			}

			if (!Agent->UploadBinaries(BundleDirectory, reinterpret_cast<const char*>(Locator.GetData()), &ShouldExit))
			{
				return;
			}
		}

		// Get IP address and port for UbaAgent
		UbaAgentIp = Agent->GetMachineInfo().GetConnectionAddress();

		UbaPort = Agent->GetMachineInfo().Ports[TEXT("UbaPort")];
		UbaProxyPort = Agent->GetMachineInfo().Ports[TEXT("UbaProxyPort")];

		const uint32 UbaHostPort = uba::DefaultPort;

		// Start the UBA Agent that will connect to us, requesting for work
		FUbaAgentArguments UbaAgentArgs;

		if (bUseListen)
		{
			UbaAgentArgs.Add(FAnsiString::Printf("-Listen=%u", UbaPort.AgentPort));
			UbaAgentArgs.Add(TEXT("-ListenTimeout=10"));
		}
		else
		{
			UbaAgentArgs.Add(FAnsiString::Printf("-Host=%s:%u", TCHAR_TO_ANSI(*Config.HordeHost), UbaHostPort));
		}

		if (!Config.UbaSentryUrl.IsEmpty())
		{
			UbaAgentArgs.Add(FAnsiString::Printf("-Sentry=%s", TCHAR_TO_ANSI(*Config.UbaSentryUrl)));
		}

		UbaAgentArgs.Add(FAnsiString::Printf("-ProxyPort=%u", UbaProxyPort.AgentPort));

		// -nopoll recommended when running on remote Horde agents to make sure they exit after completion. Otherwise, it keeps running.
		UbaAgentArgs.AddRaw("-NoPoll");

		// Skip all the agent logging that would be sent over to here
		UbaAgentArgs.AddRaw("-Quiet");

		// After 15 seconds of idling agent will automatically disconnect
		UbaAgentArgs.AddRaw("-MaxIdle=15");

		UbaAgentArgs.Add(FAnsiString::Printf("-Name=Worker%u", Wrapper.AgentId));

		#if PLATFORM_MAC
		UbaAgentArgs.Add("-KillTcpHogs");
		#endif

		UbaAgentArgs.AddRaw("-Dir=%UE_HORDE_SHARED_DIR%\\Uba");
		UbaAgentArgs.AddRaw("-Eventfile=%UE_HORDE_TERMINATION_SIGNAL_FILE%");
		UbaAgentArgs.Add(FAnsiString::Printf("-Description=%s", TCHAR_TO_ANSI(*Agent->GetMachineInfo().LeaseLink)));

		UbaAgentArgs.AddRaw("-MaxCpu=%UE_HORDE_CPU_COUNT%");
		UbaAgentArgs.AddRaw("-MulCpu=%UE_HORDE_CPU_MULTIPLIER%");
		UbaAgentArgs.AddRaw("-MaxCon=8");

		if (Agent->GetMachineInfo().Encryption != EUbaHordeEncryption::None)
		{
			if (bUseListen)
			{
				// The same key goes to UbaAgent here and to AddClient once the agent listens
				if (!UbaCoordinatorHordeModule::CreateUbaCryptoKey(UbaCryptoKey))
				{
					Log(ELogVerbosity::Error, TEXT("Failed to create crypto key for UbaAgent; not starting agent on Horde machine [%ls]"), *UbaAgentIp);
					return;
				}
				UbaAgentArgs.Add(FAnsiString::Printf("-crypto=%s", TCHAR_TO_ANSI(*UbaCryptoKey)));
			}
			else
			{
				// The agent connects to the shared listener, which also takes unencrypted helpers on the LAN
				static std::atomic<bool> bWarnedHostModeCrypto = false;
				if (!bWarnedHostModeCrypto.exchange(true))
				{
					Log(ELogVerbosity::Warning, TEXT("Horde encryption is enabled, but agents connect back to host %ls: UBA traffic to Horde agents is not encrypted. Leave the UBA Horde Host setting empty to encrypt it."), *Config.HordeHost);
				}
			}
		}

		UbaAgentArgs.Finalize();

		const char* const* EnvVars = nullptr;
		int EnvVarsCount = 0;

		// If the machine does not run Windows, enable the compatibility layer Wine to run UbaAgent.exe on POSIX systems
		#if PLATFORM_WINDOWS
		const bool bRunsWindowsOS = Agent->GetMachineInfo().bRunsWindowOS;
		const bool bUseWine = !bRunsWindowsOS;
		constexpr const char* WineEnvVars[] = { "WINEDLLOVERRIDES=icuuc=n" };
		if (bUseWine)
		{
			EnvVars = WineEnvVars;
			EnvVarsCount = 1;
		}
		#else
		const bool bUseWine = false;
		#endif

		if (ShouldExit.Wait(0))
		{
			return;
		}

		Agent->Execute(AppName, UbaAgentArgs.Get().GetData(), (size_t)UbaAgentArgs.Get().Num(), nullptr, EnvVars, EnvVarsCount, bUseWine);

		// Log remote execution
		FString UbaAgentCmdArgs = ANSI_TO_TCHAR(AppName);
		for (const char* Arg : UbaAgentArgs.Get())
		{
			UbaAgentCmdArgs += TEXT(" ");
			UbaAgentCmdArgs += FCStringAnsi::Strncmp(Arg, "-crypto=", 8) == 0 ? TEXT("-crypto=<redacted>") : ANSI_TO_TCHAR(Arg);
		}
		Log(ELogVerbosity::Log, TEXT("Remote execution on Horde machine [%ls:%u]: %ls"), *UbaAgentIp, UbaPort.Port, *UbaAgentCmdArgs);

		MachineCoreCount = MachineInfo.LogicalCores;
		EstimatedCoreCount += MachineCoreCount;
		QueuedCoreCount -= MachineInfo.LogicalCores; // First, so no report counts these cores twice
		ActiveCoreCount += MachineCoreCount;
		++AgentsActive;
		--AgentsInProgress;
		bAgentInProgress = false;

		UpdateStatus(nullptr);
	}

	ON_SCOPE_EXIT{ EstimatedCoreCount -= MachineCoreCount; ActiveCoreCount -= MachineCoreCount; --AgentsActive; UpdateStatus(nullptr); };

	// Active once the host reports the helper connected; without a host to ask, once started
	bool bCountedConnected = false;
	ON_SCOPE_EXIT{ if (bCountedConnected) { ConnectedCoreCount -= MachineCoreCount; } };
	const FString AgentName = FString::Printf(TEXT("Worker%u"), Wrapper.AgentId); // As passed with -Name

	FString Response;
	bool bConnected = false;

	while (Agent->IsValid() && !ShouldExit.Wait(100))
	{
		if (!bCountedConnected && (!IsAgentConnectedCallback || IsAgentConnectedCallback(IsAgentConnectedUserData, StringCast<uba::tchar>(*AgentName).Get())))
		{
			ConnectedCoreCount += MachineCoreCount;
			bCountedConnected = true;
		}

		bool bReadResponse = (bUseListen && !bConnected);
		Agent->Poll(bReadResponse || UbaCoordinatorHordeModule::bHordeForwardAgentLogs, bReadResponse ? &Response : nullptr);

		if (!bUseListen || bConnected)
		{
			continue;
		}

		if (!Response.Contains(TEXT("Listening on")))
		{
			continue;
		}

		// Add this machine as client to the remote agent, with the key passed to it as -crypto=.
		// Use JSON field "port" when adding clients while "agentPort" is used for UbaAgent to listen to on the server side.
		const bool bAddClientSuccess = AddClientCallback(
			AddClientUserData,
			StringCast<uba::tchar>(*UbaAgentIp).Get(),
			static_cast<uint16>(UbaPort.Port),
			UbaCryptoKey.IsEmpty() ? nullptr : StringCast<uba::tchar>(*UbaCryptoKey).Get()
		);

		if (!bAddClientSuccess)
		{
			Log(ELogVerbosity::Display, TEXT("Server_AddClient(%ls:%u) failed"), *UbaAgentIp, UbaPort.Port);
			return;
		}

		bConnected = true;
	}
}

void FUbaHordeAgentManager::UpdateStatus(const TCHAR* Status)
{
	if (!UpdateStatusCallback)
	{
		return;
	}

	FScopeLock Lock(&UpdateStatusLock);
	bool HasFailTime = LastRequestFailTime != 0;
	uint32 CurrentTargetCoreCount = TargetCoreCount;
	uint32 CurrentEstimatedCoreCount = EstimatedCoreCount;

	if (HasFailTime == UpdateHadFailTime && CurrentTargetCoreCount == UpdateStatusTargetCoreCount &&
		CurrentEstimatedCoreCount == UpdateStatusEstimatedCoreCount && AgentsRequesting == UpdateStatusAgentsRequesting &&
		AgentsInProgress == UpdateStatusAgentsInProgress && AgentsActive == UpdateStatusAgentsActive && (!Status || UpdateStatusText == Status))
	{
		return;
	}

	UpdateHadFailTime = HasFailTime;
	UpdateStatusTargetCoreCount = CurrentTargetCoreCount;
	UpdateStatusEstimatedCoreCount = CurrentEstimatedCoreCount;
	UpdateStatusAgentsRequesting = AgentsRequesting;
	UpdateStatusAgentsInProgress = AgentsInProgress;
	UpdateStatusAgentsActive = AgentsActive;

	TStringBuilder<256> Temp;

	if (Status)
	{
		UpdateStatusText = Status;
	}
	else
	{
		Temp.Appendf(TEXT("%s"), *UpdateStatusText);
		if (UpdateStatusAgentsActive)
		{
			uint32 Acc = ActiveCoreCount;
			Temp.Appendf(TEXT(". %u agents (%u cores)"), UpdateStatusAgentsActive, Acc);
		}

		if (UpdateStatusAgentsRequesting)
		{
			if (UpdateHadFailTime)
			{
				Temp.Appendf(TEXT(" - Retrying Horde request for %u agents..."), UpdateStatusAgentsRequesting);
			}
			else
			{
				Temp.Appendf(TEXT(" - Querying Horde for %u agents..."), UpdateStatusAgentsRequesting);
			}
		}
		else if (!AgentsInProgress && ActiveCoreCount >= UpdateStatusTargetCoreCount)
		{
			Temp.Append(TEXT(" - Satisfied."));
		}
		else if (!AgentsInProgress && GetAgentCount() >= FUbaHordeConfig::Get().HordeMaxWorkers)
		{
			Temp.Append(TEXT(" - Max worker limit reached."));
		}
		else if (!AgentsInProgress && UpdateHadFailTime)
		{
			Temp.Append(TEXT(" - No agents available. Retrying..."));
		}

		if (AgentsInProgress)
		{
			Temp.Appendf(TEXT(" (Preparing %u agents)"), (uint32)AgentsInProgress);
		}
		Status = *Temp;
	}

	UpdateStatusCallback(UpdateStatusUserData, Status);
}

void FUbaHordeAgentManager::Log(ELogVerbosity::Type Verbosity, const TCHAR* Fmt, ...)
{
	va_list Args;
	va_start(Args, Fmt);

	if (LogCallback)
	{
		TStringBuilder<256> Builder;
		Builder.AppendV(Fmt, Args);
		LogCallback(LogUserData, Verbosity, *Builder);
	}
	else
	{
		#if !NO_LOGGING
		if (!LogUbaHorde.IsSuppressed(Verbosity))
		{
			TStringBuilder<256> Builder;
			Builder.AppendV(Fmt, Args);
			UE::Logging::DynamicLog(__FILE__, __LINE__, LogUbaHorde, Verbosity, /*ProgramCounter*/ nullptr, "%ls", *Builder);
		}
		#endif
	}
	va_end(Args);
}
