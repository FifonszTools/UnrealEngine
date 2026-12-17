// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreMinimal.h"
#include "CommandLine/SubmitToolProviderSelector.h"
#include "Memory/SharedBuffer.h"
#include "Misc/ConfigTypes.h"
#include "Parameters/SubmitToolParameters.h"
#include "Tasks/Task.h"

class FConfigFile;

// Everything the client reads from the process, passed in so tests can supply it.
struct FConfigServiceEnvironment
{
	FString RootDir;
	// Last-good cache, stream hints and session slot files.
	FString CacheDir;
	FString DeployIdFile;
	FString Version;
	// Perforce client, matched against the UGS state file of RootDir.
	FString ClientName;
	// -config-stream and -config-channel.
	FString StreamOverride;
	FString ChannelOverride;
	ESubmitToolProvider Provider = ESubmitToolProvider::Perforce;
	// Clock for cache and hint ages; MinValue means now.
	FDateTime StartUtc = FDateTime::MinValue();
};

struct FConfigServiceResponse
{
	int32 Code = 0;
	bool bConnected = false;
	bool bTimedOut = false;
	FString FailureReason;
	FString RequestUrl;
	FString EffectiveUrl;
	FString ContentType;
	TMap<FString, FString> Headers;
	TArray<uint8> Body;
};

struct FConfigServiceCacheEntry
{
	FString Url;
	FString Channel;
	FString Provider;
	FString Platform;
	FString Stream;
	FString ETag;
	FString Generation;
	FString Layers;
	FString Contract;
	FString ResolvedStream;
	FString StreamReason;
	FDateTime FetchedUtc;
	TArray<uint8> Body;
};

class FConfigServiceClient
{
public:
	FConfigServiceClient(const FConfigServiceParameters& InParameters, const FConfigServiceEnvironment& InEnvironment);
	~FConfigServiceClient();

	// [SubmitTool.ConfigService] from InBase with each existing overlay file combined on top, in order.
	static FConfigServiceParameters ReadStartupParameters(const FConfigFile& InBase, TConstArrayView<FString> InOverlayFiles);
	static FString RolloutToString(EConfigServiceRollout InRollout);
	static FString SourceToString(EConfigServiceSource InSource);

	bool IsEnabled() const;
	// What is left from InStartSeconds of TimeoutSeconds when a stage is Primary, else of a short shadow slice.
	FTimespan GetStartupWait(double InStartSeconds, double InNowSeconds) const;
	// Sends the first request without blocking.
	void Start();
	void SetVerifiedStream(UE::Tasks::TTask<FString> InStream);
	// The single wait point; may send one corrected request for the verified stream.
	void WaitForResult(const FTimespan& InRemaining);
	// Lets the printed overlay lower, never raise, this run's rollout.
	void ApplyPrintKillSwitch(const FConfigFile& InPrinted);
	// The inserted layers point at paths owned by this client.
	void InsertLayers(TArray<FConfigLayer>& InOutHierarchy) const;
	void ApplyProjectLayerExcludes(TArray<FConfigLayer>& InOutHierarchy) const;
	bool ShouldWritePrint() const;
	const FConfigServiceOutcome& GetOutcome() const;
	// Startup time up to the loaded config, measured by the caller in every mode.
	void SetPhaseMs(int32 InPhaseMs);
	void LogOutcome() const;

	// The printed files whose local target is one of InLayerFiles, combined in InLayerFiles order.
	FConfigFile ParsePrintedOverlay(const TMap<FString, FSharedBuffer>& InPrinted, const TMap<FString, FString>& InTargetByDepotPath, TConstArrayView<FString> InLayerFiles) const;
	// Shadow stages only: the provider layers against the printed overlay, the stream layers against the loaded
	// config. Sets and returns the outcome's mismatch count, -1 when nothing was compared.
	int32 CompareShadow(const FConfigFile* InPrintedOverlay, const FConfigFile* InLoaded);
	// Keys of InCandidate whose values differ in InReference, plus the reverse when bInBothWays.
	int32 CountMismatches(const FConfigFile& InCandidate, const FConfigFile& InReference, bool bInBothWays, TArray<FString>& OutKeys) const;

	EConfigServiceRollout GetRollout() const;
	EConfigServiceRollout GetStreamRollout() const;
	const FString& GetProviderLayerText() const;
	const FString& GetStreamLayerText() const;
	bool HasProviderLayer() const;
	bool HasStreamLayer() const;
	const FString& GetSessionDir() const;

	// Decision logic, no network.
	FString ChannelFromDeployId(const FString& InDeployId) const;
	FString ResolveChannel() const;
	FString GetProviderWireValue() const;
	FString GetPlatformWireValue() const;
	FString BuildRequestUrl(const FString& InChannel, const FString& InStream) const;
	bool ValidateResponse(const FConfigServiceResponse& InResponse, const FConfigServiceCacheEntry* InCached, FString& OutReason) const;
	bool SplitLayers(const FString& InBody, FString& OutProvider, FString& OutStream) const;
	bool IsIniShaped(const FString& InBody, FString& OutReason) const;
	bool IsValidUtf8(TConstArrayView<uint8> InBytes) const;
	FString PickStreamHint(FString& OutSource) const;
	FString ReadUgsStream() const;

	// Last-good cache and stream hints.
	FString GetCacheKey(const FString& InStream) const;
	bool ReadCacheEntry(const FString& InStream, bool bInCheckAge, FConfigServiceCacheEntry& OutEntry) const;
	bool WriteCacheEntry(const FConfigServiceCacheEntry& InEntry) const;
	void PruneCache() const;
	bool ReadStreamHint(FString& OutStream) const;
	void WriteStreamHint(const FString& InStream) const;
	bool WriteFileAtomic(const FString& InPath, TConstArrayView<uint8> InBytes) const;

private:
	struct FRequestState;

	struct FDocument
	{
		EConfigServiceSource Source = EConfigServiceSource::None;
		FString Status;
		FConfigServiceCacheEntry Entry;
	};

	TSharedRef<FRequestState> SendRequest(const FString& InStream, float InTimeoutSeconds);
	bool IsRequestDone(const TSharedPtr<FRequestState>& InRequest) const;
	void CancelRequest(const TSharedPtr<FRequestState>& InRequest) const;
	bool TryNetworkDocument(const TSharedPtr<FRequestState>& InRequest, FDocument& OutDocument, FString& OutReason) const;
	bool TryLastGoodDocument(const FString& InStream, FDocument& OutDocument) const;
	void ResolveDocuments();
	void WriteSessionLayers();
	void PruneSessionDirs() const;
	FDateTime GetNow() const;
	FString GetHintRootKey() const;
	FString GetUserAgent() const;
	FString ReadDeployId() const;
	FString GetHeader(const FConfigServiceResponse& InResponse, const TCHAR* InName) const;

	FConfigServiceParameters Parameters;
	FConfigServiceEnvironment Environment;
	EConfigServiceRollout Rollout = EConfigServiceRollout::Off;
	EConfigServiceRollout StreamRollout = EConfigServiceRollout::Off;
	FConfigServiceOutcome Outcome;

	FString Channel;
	FString HintStream;
	FString VerifiedStream;
	bool bVerifiedKnown = false;
	TOptional<UE::Tasks::TTask<FString>> VerifiedStreamTask;
	TSharedPtr<FRequestState> FirstRequest;
	TSharedPtr<FRequestState> CorrectedRequest;

	FString ProviderLayerText;
	FString StreamLayerText;
	bool bHasProviderLayer = false;
	bool bHasStreamLayer = false;

	FString SessionDir;
	FString ProviderLayerPath;
	FString StreamLayerPath;
};
