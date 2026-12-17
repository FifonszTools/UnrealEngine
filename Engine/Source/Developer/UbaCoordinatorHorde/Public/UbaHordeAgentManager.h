// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "Async/Future.h"
#include "Containers/AnsiString.h"
#include "Containers/Array.h"
#include "HAL/Thread.h"
#include "Templates/UniquePtr.h"
#include "UbaBase.h"
#include "UbaHordeConfig.h"
#include "UbaHordeDemand.h"

class FEvent;
class FUbaHordeAgent;
class FUbaHordeMetaClient;
namespace uba { class NetworkServer; }

class FUbaHordeAgentManager
{
public:
	UBACOORDINATORHORDE_API FUbaHordeAgentManager(const FString& InWorkingDir, const FString& BinariesPath);
	UBACOORDINATORHORDE_API ~FUbaHordeAgentManager();

	UBACOORDINATORHORDE_API void SetTargetCoreCount(uint32 Count);

	UBACOORDINATORHORDE_API void SetDemandWeights(float ReadyWeight, float RemainingWeight, float QueueThreshold, uint32 HostMaxCoreCount);

	// Stop asking for agents, cancel them without joining their threads, report zero demand, then cancel the remaining HTTP requests.
	// The destructor waits for the agent threads after the update loop has stopped.
	UBACOORDINATORHORDE_API void Stop();

	// Crypto is null for an unencrypted connection, otherwise the 32 hex character key also passed to UbaAgent as -crypto=
	using FAddClientCallback = bool(void* UserData, const uba::tchar* Ip, uint16 Port, const uba::tchar* Crypto);
	UBACOORDINATORHORDE_API void SetAddClientCallback(FAddClientCallback* Callback, void* UserData);

	// Without it, a started helper counts as connected
	using FIsAgentConnectedCallback = bool(void* UserData, const uba::tchar* AgentName);
	UBACOORDINATORHORDE_API void SetIsAgentConnectedCallback(FIsAgentConnectedCallback* Callback, void* UserData);

	using FUpdateStatusCallback = void(void* UserData, const TCHAR* Status);
	UBACOORDINATORHORDE_API void SetUpdateStatusCallback(FUpdateStatusCallback* Callback, void* UserData);

	using FLogCallback = void(void* UserData, ELogVerbosity::Type verbosity, const TCHAR* text);
	UBACOORDINATORHORDE_API void SetLogCallback(FLogCallback* Callback, void* UserData);

	// Returns the number of agents currently handled by this agent manager.
	UBACOORDINATORHORDE_API int32 GetAgentCount() const;

	// Returns the active number of cores allocated across all agents.
	UBACOORDINATORHORDE_API uint32 GetActiveCoreCount() const;

	// Requests a UBA cache server from Horde. Returns true if a cache server was assigned.
	// OutCacheEndpoint will be in "ip:port" format. OutCacheSessionKey is the AES encryption key.
	UBACOORDINATORHORDE_API bool RequestCacheServer(FString& OutCacheEndpoint, FString& OutCacheSessionKey, bool& bOutWriteAccess);

private:
	struct FHordeAgentWrapper
	{
		FThread Thread;
		FEvent* ShouldExit;
		uint32 AgentId = 0;
		FCriticalSection AgentLock;
		FUbaHordeAgent* Agent = nullptr; // raw, lifetime owned by ThreadAgent's local; protected by AgentLock
	};

	void RequestAgent();
	void ReportDemand();
	void ReportFinalDemand();
	bool SendDemandNoLock(const uba::DemandReport& Report);
	uba::DemandReport GetDemandReport();
	void ThreadAgent(FHordeAgentWrapper& Wrapper);
	void UpdateStatus(const TCHAR* Status);
	void Log(ELogVerbosity::Type Verbosity, const TCHAR* Fmt, ...);

	FString WorkingDir;
	FString BinariesPath;

	TUniquePtr<FUbaHordeMetaClient> HordeMetaClient;
	bool bHttpClientInitialized = false; // protected by BundleRefPathsLock

	// Off the update thread, since a login can wait on the user for up to about 30 s
	FThread LoginThread;
	TAtomic<bool> bLoginThreadRunning{ false };
	double NextLoginSeconds = 0; // Update thread only
	static constexpr double LoginRetrySeconds = 300.0;

	FCriticalSection BundleRefPathsLock;
	TArray<FString> BundleRefPaths;

	mutable FCriticalSection AgentsLock;
	TArray<TUniquePtr<FHordeAgentWrapper>> Agents;

	TAtomic<uint64> LastRequestFailTime;
	uint64 LastConnectFailTime = 0; // protected by BundleRefPathsLock
	TAtomic<uint32> TargetCoreCount;
	TAtomic<uint32> EstimatedCoreCount;
	TAtomic<uint32> ActiveCoreCount;
	TAtomic<uint32> AgentsActive;
	TAtomic<uint32> AgentsRequesting;
	TAtomic<uint32> AgentsInProgress;
	TAtomic<bool> bAskForAgents;
	TAtomic<bool> bStopping; // Set by Stop(). Once set, ShouldExit no longer means the agent thread has finished

	const FString SessionId;
	TAtomic<uint32> QueuedCoreCount; // Assigned agents not started yet
	TAtomic<uint32> ConnectedCoreCount; // A subset of ActiveCoreCount
	FCriticalSection DemandLock; // Protects the Demand* fields below
	FString DemandClusterId;
	bool bHasDemandWeights = false;
	float DemandReadyWeight = 0;
	float DemandRemainingWeight = 0;
	float DemandQueueThreshold = 5;
	uint32 DemandHostMaxCores = 0; // 0 if the host did not say
	uba::DemandState Demand;
	TFuture<bool> DemandInFlight;
	TSharedPtr<class IHttpRequest> DemandInFlightRequest;
	int64 DemandSequence = 0;
	FCriticalSection RequestIndicesLock;
	uba::RequestIndexPool RequestIndices; // protected by RequestIndicesLock
	static constexpr double DemandReportTimeoutSeconds = 10.0; // A report running longer is given up on
	static constexpr double FinalDemandBudgetSeconds = 10.0;
	TAtomic<bool> bFinalDemandReported{ false };
	uint32 NextAgentId = 0; // protected by AgentsLock

	FAddClientCallback* AddClientCallback = nullptr;
	void* AddClientUserData = nullptr;
	FIsAgentConnectedCallback* IsAgentConnectedCallback = nullptr;
	void* IsAgentConnectedUserData = nullptr;

	FCriticalSection UpdateStatusLock;
	FString UpdateStatusText;
	uint32 UpdateStatusTargetCoreCount = 0;
	uint32 UpdateStatusEstimatedCoreCount = 0;
	uint32 UpdateStatusAgentsInProgress = 0;
	uint32 UpdateStatusAgentsActive = 0;
	uint32 UpdateStatusAgentsRequesting = 0;
	bool UpdateHadFailTime = false;
	FUpdateStatusCallback* UpdateStatusCallback = nullptr;
	void* UpdateStatusUserData = nullptr;
	FLogCallback* LogCallback = nullptr;
	void* LogUserData = nullptr;

	FUbaHordeAgentManager(const FUbaHordeAgentManager&) = delete;
	void operator=(const FUbaHordeAgentManager&) = delete;
};
