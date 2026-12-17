// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "ConfigServiceClient.h"

#include "Dom/JsonObject.h"
#include "GenericPlatform/GenericPlatformHttp.h"
#include "HAL/Event.h"
#include "HAL/FileManager.h"
#include "HAL/PlatformProcess.h"
#include "HAL/PlatformTime.h"
#include "HttpModule.h"
#include "Interfaces/IHttpRequest.h"
#include "Interfaces/IHttpResponse.h"
#include "Logging/SubmitToolLog.h"
#include "Misc/ConfigCacheIni.h"
#include "Misc/FileHelper.h"
#include "Misc/Guid.h"
#include "Misc/Paths.h"
#include "Misc/SecureHash.h"
#include "Misc/StringOutputDevice.h"
#include "SubmitToolCoreUtils.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "Serialization/JsonWriter.h"
#include <atomic>

namespace ConfigServiceClientPrivate
{
	constexpr int32 MaxCacheEntries = 10;
	constexpr int32 MaxStreamHints = 20;
	constexpr double MinSecondsForCorrectedRequest = 0.25;
	// Lets a shadow answer arrive on a start with no print or sync to overlap, without holding a start whose service is down.
	constexpr double ShadowWaitSeconds = 0.5;
	constexpr double SessionDirMaxAgeDays = 1.0;
	const TCHAR* const StreamHintsFile = TEXT("StreamHints.json");
	const TCHAR* const SessionFolder = TEXT("Session");
	const TCHAR* const BannerPrefix = TEXT("; ==== layer=");

	FString BytesToString(TConstArrayView<uint8> InBytes)
	{
		const FUTF8ToTCHAR Converted(reinterpret_cast<const UTF8CHAR*>(InBytes.GetData()), InBytes.Num());
		return FString::ConstructFromPtrSize(Converted.Get(), Converted.Length());
	}

	TArray<uint8> StringToBytes(const FString& InText)
	{
		const FTCHARToUTF8 Converted(*InText, InText.Len());
		return TArray<uint8>(reinterpret_cast<const uint8*>(Converted.Get()), Converted.Length());
	}

	bool IsChannel(const FString& InValue)
	{
		return InValue.Equals(TEXT("devqa"), ESearchCase::IgnoreCase) || InValue.Equals(TEXT("preview"), ESearchCase::IgnoreCase) || InValue.Equals(TEXT("live"), ESearchCase::IgnoreCase);
	}

	bool LoadJson(const FString& InPath, TSharedPtr<FJsonObject>& OutObject)
	{
		FString Text;
		if (!FFileHelper::LoadFileToString(Text, *InPath))
		{
			return false;
		}
		TSharedRef<TJsonReader<>> Reader = TJsonReaderFactory<>::Create(Text);
		return FJsonSerializer::Deserialize(Reader, OutObject) && OutObject.IsValid();
	}

	FString JsonToString(const TSharedRef<FJsonObject>& InObject)
	{
		FString Text;
		TSharedRef<TJsonWriter<>> Writer = TJsonWriterFactory<>::Create(&Text);
		FJsonSerializer::Serialize(InObject, Writer);
		return Text;
	}

	FString FailureToString(EHttpFailureReason InReason)
	{
		switch (InReason)
		{
		case EHttpFailureReason::ConnectionError:
			return TEXT("connect");
		case EHttpFailureReason::Cancelled:
			return TEXT("cancelled");
		case EHttpFailureReason::TimedOut:
			return TEXT("timeout");
		case EHttpFailureReason::ResponseTooLarge:
			return TEXT("too-large");
		default:
			return TEXT("other");
		}
	}
}

struct FConfigServiceClient::FRequestState
{
	FEventRef Done{ EEventMode::ManualReset };
	FCriticalSection Lock;
	FConfigServiceResponse Response;
	std::atomic<bool> bComplete = false;
	FString Stream;
	TOptional<FConfigServiceCacheEntry> Cached;
	TSharedPtr<IHttpRequest> Request;
};

FConfigServiceClient::FConfigServiceClient(const FConfigServiceParameters& InParameters, const FConfigServiceEnvironment& InEnvironment)
	: Parameters(InParameters)
	, Environment(InEnvironment)
	, Rollout(InParameters.Rollout)
	, StreamRollout(FMath::Min(InParameters.StreamRollout, InParameters.Rollout))
{
	if (!Parameters.Url.IsEmpty() && !Parameters.Mode.Equals(TEXT("Resolved"), ESearchCase::IgnoreCase))
	{
		UE_LOGF(LogSubmitToolDebug, Warning, "Config service: Mode=%ls is not supported by this version, the service is off.", *Parameters.Mode);
		Rollout = EConfigServiceRollout::Off;
		StreamRollout = EConfigServiceRollout::Off;
	}
	if (!Parameters.Url.IsEmpty() && !Parameters.Url.Contains(TEXT("://"), ESearchCase::CaseSensitive))
	{
		// An unquoted Url in an ini ends at "//".
		UE_LOGF(LogSubmitToolDebug, Warning, "Config service: Url '%ls' is not a full URL (quote it in the ini), the service is off.", *Parameters.Url);
		Parameters.Url.Reset();
	}
	if (Parameters.Url.IsEmpty())
	{
		Rollout = EConfigServiceRollout::Off;
		StreamRollout = EConfigServiceRollout::Off;
	}
	Outcome.Rollout = Rollout;
	Outcome.StreamRollout = StreamRollout;
	Outcome.Provider = GetProviderWireValue();
	Outcome.Platform = GetPlatformWireValue();
	Outcome.StreamHintSource = TEXT("none");
	Outcome.Status = TEXT("disabled");
	if (IsEnabled())
	{
		Channel = ResolveChannel();
		Outcome.Channel = Channel;
	}
}

FConfigServiceParameters FConfigServiceClient::ReadStartupParameters(const FConfigFile& InBase, TConstArrayView<FString> InOverlayFiles)
{
	FConfigFile Merged = InBase;
	for (const FString& File : InOverlayFiles)
	{
		if (!File.IsEmpty() && IFileManager::Get().FileExists(*File))
		{
			Merged.Combine(File);
		}
	}

	FConfigServiceParameters Output;
	if (const FConfigSection* Section = Merged.FindSection(TEXT("SubmitTool.ConfigService")))
	{
		FStringOutputDevice Errors;
		FConfigServiceParameters Parsed;
		FConfigServiceParameters::StaticStruct()->ImportText(*FSubmitToolCoreUtils::SectionToText(*Section), &Parsed, nullptr, 0, &Errors, FConfigServiceParameters::StaticStruct()->GetName());
		if (Errors.IsEmpty())
		{
			Output = MoveTemp(Parsed);
		}
		else
		{
			// The full load reports the same section as a session error; here it only keeps the service off.
			UE_LOGF(LogSubmitToolDebug, Warning, "Config service: could not read [SubmitTool.ConfigService], the service is off: %ls", *Errors);
		}
	}
	return Output;
}

FConfigServiceClient::~FConfigServiceClient()
{
	CancelRequest(FirstRequest);
	CancelRequest(CorrectedRequest);
	if (!SessionDir.IsEmpty())
	{
		IFileManager::Get().DeleteDirectory(*SessionDir, false, true);
	}
}

bool FConfigServiceClient::IsEnabled() const
{
	return Rollout != EConfigServiceRollout::Off;
}

FTimespan FConfigServiceClient::GetStartupWait(double InStartSeconds, double InNowSeconds) const
{
	if (!IsEnabled())
	{
		return FTimespan::Zero();
	}
	const bool bPrimary = Rollout == EConfigServiceRollout::Primary || StreamRollout == EConfigServiceRollout::Primary;
	const double Budget = bPrimary ? Parameters.TimeoutSeconds : FMath::Min<double>(ConfigServiceClientPrivate::ShadowWaitSeconds, Parameters.TimeoutSeconds);
	return FTimespan::FromSeconds(FMath::Max(InStartSeconds + Budget - InNowSeconds, 0.0));
}

void FConfigServiceClient::Start()
{
	if (!IsEnabled() || FirstRequest.IsValid())
	{
		return;
	}

	Outcome.Status = TEXT("pending");

	// The stream only changes the stream and platform layers, so without stage S the request stays stream independent.
	FString HintSource = TEXT("none");
	if (StreamRollout != EConfigServiceRollout::Off)
	{
		HintStream = PickStreamHint(HintSource);
	}
	Outcome.StreamHintSource = HintSource;
	FirstRequest = SendRequest(HintStream, Parameters.TimeoutSeconds);
}

void FConfigServiceClient::SetVerifiedStream(UE::Tasks::TTask<FString> InStream)
{
	if (StreamRollout != EConfigServiceRollout::Off)
	{
		VerifiedStreamTask = MoveTemp(InStream);
	}
}

void FConfigServiceClient::WaitForResult(const FTimespan& InRemaining)
{
	if (!IsEnabled())
	{
		Outcome.Status = TEXT("disabled");
		return;
	}
	Start();

	const double Deadline = FPlatformTime::Seconds() + FMath::Max(InRemaining.GetTotalSeconds(), 0.0);
	bool bVerificationDone = !VerifiedStreamTask.IsSet();
	// The verified stream only decides the stream layer, and only a Primary stream stage loads it.
	const bool bWaitForVerification = StreamRollout == EConfigServiceRollout::Primary;
	for (;;)
	{
		const double Now = FPlatformTime::Seconds();
		if (!bVerificationDone && VerifiedStreamTask->IsCompleted())
		{
			bVerificationDone = true;
			VerifiedStream = VerifiedStreamTask->GetResult();
			bVerifiedKnown = !VerifiedStream.IsEmpty();
			if (bVerifiedKnown && !VerifiedStream.Equals(HintStream, ESearchCase::IgnoreCase) && Deadline - Now >= ConfigServiceClientPrivate::MinSecondsForCorrectedRequest)
			{
				CorrectedRequest = SendRequest(VerifiedStream, static_cast<float>(Deadline - Now));
			}
		}

		const bool bRequestsDone = IsRequestDone(FirstRequest) && (!CorrectedRequest.IsValid() || IsRequestDone(CorrectedRequest));
		if ((bRequestsDone && (bVerificationDone || !bWaitForVerification)) || Now >= Deadline)
		{
			break;
		}

		// Short slices so the verification task is polled while a request is outstanding.
		const uint32 SliceMs = static_cast<uint32>(FMath::Clamp((Deadline - Now) * 1000.0, 1.0, 10.0));
		const TSharedPtr<FRequestState>& Outstanding = (CorrectedRequest.IsValid() && !IsRequestDone(CorrectedRequest)) ? CorrectedRequest : FirstRequest;
		if (!IsRequestDone(Outstanding))
		{
			Outstanding->Done->Wait(SliceMs);
		}
		else
		{
			FPlatformProcess::Sleep(SliceMs / 1000.0f);
		}
	}

	CancelRequest(FirstRequest);
	CancelRequest(CorrectedRequest);
	ResolveDocuments();
	WriteSessionLayers();
	if (bVerifiedKnown)
	{
		WriteStreamHint(VerifiedStream);
	}
}

void FConfigServiceClient::ApplyPrintKillSwitch(const FConfigFile& InPrinted)
{
	const FConfigSection* Section = InPrinted.FindSection(TEXT("SubmitTool.ConfigService"));
	if (Section == nullptr)
	{
		return;
	}

	auto Lower = [this, Section](const TCHAR* InKey, EConfigServiceRollout& InOutRollout)
	{
		const FConfigValue* Value = Section->Find(InKey);
		if (Value == nullptr)
		{
			return;
		}
		const int64 Printed = StaticEnum<EConfigServiceRollout>()->GetValueByNameString(Value->GetValue());
		if (Printed == INDEX_NONE)
		{
			UE_LOGF(LogSubmitToolDebug, Warning, "Config service: ignoring printed %ls=%ls.", InKey, *Value->GetValue());
			return;
		}
		if (Printed < static_cast<int64>(InOutRollout))
		{
			UE_LOGF(LogSubmitToolDebug, Log, "Config service: the printed overlay lowers %ls from %ls to %ls.", InKey, *RolloutToString(InOutRollout), *RolloutToString(static_cast<EConfigServiceRollout>(Printed)));
			InOutRollout = static_cast<EConfigServiceRollout>(Printed);
		}
	};
	Lower(TEXT("Rollout"), Rollout);
	Lower(TEXT("StreamRollout"), StreamRollout);
	StreamRollout = FMath::Min(StreamRollout, Rollout);
	Outcome.Rollout = Rollout;
	Outcome.StreamRollout = StreamRollout;
}

void FConfigServiceClient::InsertLayers(TArray<FConfigLayer>& InOutHierarchy) const
{
	auto FindLayer = [&InOutHierarchy](const TCHAR* InName)
	{
		return InOutHierarchy.IndexOfByPredicate([InName](const FConfigLayer& Layer) { return FCString::Strcmp(Layer.EditorName, InName) == 0; });
	};

	if (Rollout == EConfigServiceRollout::Primary && bHasProviderLayer && !ProviderLayerPath.IsEmpty())
	{
		const int32 Anchor = FindLayer(TEXT("PlatformDynamic"));
		if (Anchor == INDEX_NONE)
		{
			UE_LOGF(LogSubmitToolDebug, Warning, "Config service: no PlatformDynamic layer, the provider layer is not loaded.");
		}
		else
		{
			InOutHierarchy.Insert(FConfigLayer{ TEXT("DynamicProvider"), *ProviderLayerPath, EConfigLayerFlags::NoExpand }, Anchor + 1);
		}
	}

	if (StreamRollout == EConfigServiceRollout::Primary && bHasStreamLayer && !StreamLayerPath.IsEmpty())
	{
		const int32 Anchor = FindLayer(TEXT("User"));
		if (Anchor == INDEX_NONE)
		{
			UE_LOGF(LogSubmitToolDebug, Warning, "Config service: no User layer, the stream layer is not loaded.");
		}
		else
		{
			InOutHierarchy.Insert(FConfigLayer{ TEXT("DynamicStream"), *StreamLayerPath, EConfigLayerFlags::NoExpand }, Anchor);
		}
	}
}

void FConfigServiceClient::ApplyProjectLayerExcludes(TArray<FConfigLayer>& InOutHierarchy) const
{
	// The excluded project files are what the stream layer replaces, so they only go when it is loaded.
	if (StreamRollout != EConfigServiceRollout::Primary || !bHasStreamLayer)
	{
		return;
	}
	for (const FString& Name : Parameters.ProjectConfigLayerExcludes)
	{
		if (Name.IsEmpty())
		{
			continue;
		}
		const FString PlatformName = Name + TEXT("Platform");
		InOutHierarchy.RemoveAll([&Name, &PlatformName](const FConfigLayer& Layer)
		{
			// Project layers are named after the project's full directory path.
			const FString LayerName = FPaths::GetCleanFilename(Layer.EditorName);
			return Name.Equals(LayerName, ESearchCase::IgnoreCase) || PlatformName.Equals(LayerName, ESearchCase::IgnoreCase);
		});
	}
}

bool FConfigServiceClient::ShouldWritePrint() const
{
	if (Rollout != EConfigServiceRollout::Primary)
	{
		return true;
	}
	if (!bHasProviderLayer)
	{
		return Parameters.bFallbackToPrint;
	}
	// The platform print is only replaced by the stream layer, which carries the platform layers.
	if (StreamRollout != EConfigServiceRollout::Primary)
	{
		return true;
	}
	return !bHasStreamLayer && Parameters.bFallbackToPrint;
}

const FConfigServiceOutcome& FConfigServiceClient::GetOutcome() const
{
	return Outcome;
}

void FConfigServiceClient::SetPhaseMs(int32 InPhaseMs)
{
	Outcome.PhaseMs = InPhaseMs;
}

void FConfigServiceClient::LogOutcome() const
{
	const FString Line = FString::Printf(TEXT("Config service: rollout=G:%s,S:%s source=%s status=%s channel=%s provider=%s platform=%s stream=%s hint=%s verified=%s resolved=%s reason=%s generation=%s etag=%s layers=%s lastgood_age_h=%s phase_ms=%s requests=%d mismatches=%s"),
		*RolloutToString(Rollout).ToLower(), *RolloutToString(StreamRollout).ToLower(), *SourceToString(Outcome.Source), *Outcome.Status,
		Outcome.Channel.IsEmpty() ? TEXT("-") : *Outcome.Channel, *Outcome.Provider, *Outcome.Platform,
		Outcome.Stream.IsEmpty() ? TEXT("-") : *Outcome.Stream, *Outcome.StreamHintSource, Outcome.bStreamVerified ? TEXT("yes") : TEXT("no"),
		Outcome.ResolvedStream.IsEmpty() ? TEXT("-") : *Outcome.ResolvedStream, Outcome.StreamReason.IsEmpty() ? TEXT("-") : *Outcome.StreamReason,
		Outcome.Generation.IsEmpty() ? TEXT("-") : *Outcome.Generation, Outcome.ETag8.IsEmpty() ? TEXT("-") : *Outcome.ETag8,
		Outcome.Layers.IsEmpty() ? TEXT("-") : *Outcome.Layers,
		Outcome.LastGoodAgeHours < 0.0 ? TEXT("-") : *FString::Printf(TEXT("%.1f"), Outcome.LastGoodAgeHours),
		Outcome.PhaseMs < 0 ? TEXT("-") : *LexToString(Outcome.PhaseMs), Outcome.RequestCount,
		Outcome.MismatchCount < 0 ? TEXT("-") : *LexToString(Outcome.MismatchCount));

	const bool bHintWrong = bVerifiedKnown && !VerifiedStream.Equals(HintStream, ESearchCase::IgnoreCase);
	const bool bDegraded = IsEnabled() && (Outcome.Source == EConfigServiceSource::LastGood || Outcome.Source == EConfigServiceSource::None || bHintWrong);
	if (bDegraded)
	{
		UE_LOGF(LogSubmitToolDebug, Warning, "%ls", *Line);
	}
	else
	{
		UE_LOGF(LogSubmitToolDebug, Log, "%ls", *Line);
	}
}

FConfigFile FConfigServiceClient::ParsePrintedOverlay(const TMap<FString, FSharedBuffer>& InPrinted, const TMap<FString, FString>& InTargetByDepotPath, TConstArrayView<FString> InLayerFiles) const
{
	auto Normalize = [](const FString& InPath)
	{
		FString Path = FPaths::ConvertRelativePathToFull(InPath);
		FPaths::NormalizeFilename(Path);
		FPaths::RemoveDuplicateSlashes(Path);
		return Path;
	};

	FConfigFile Overlay;
	for (const FString& LayerFile : InLayerFiles)
	{
		const FString Wanted = Normalize(LayerFile);
		for (const TPair<FString, FString>& Target : InTargetByDepotPath)
		{
			const FSharedBuffer* Buffer = InPrinted.Find(Target.Key);
			if (Buffer == nullptr || !Normalize(Target.Value).Equals(Wanted, ESearchCase::IgnoreCase))
			{
				continue;
			}
			FString Text;
			FFileHelper::BufferToString(Text, static_cast<const uint8*>(Buffer->GetData()), static_cast<int32>(Buffer->GetSize()));
			Overlay.CombineFromBuffer(Text, LayerFile);
		}
	}
	return Overlay;
}

int32 FConfigServiceClient::CompareShadow(const FConfigFile* InPrintedOverlay, const FConfigFile* InLoaded)
{
	TArray<FString> Keys;
	int32 Mismatches = INDEX_NONE;
	if (Rollout == EConfigServiceRollout::Shadow && bHasProviderLayer)
	{
		if (InPrintedOverlay == nullptr)
		{
			UE_LOGF(LogSubmitToolDebug, Log, "Config service shadow: nothing was printed to compare the provider layers with.");
		}
		else
		{
			FConfigFile Candidate;
			Candidate.CombineFromBuffer(ProviderLayerText, TEXT("ConfigService/Provider"));
			Mismatches = CountMismatches(Candidate, *InPrintedOverlay, true, Keys);
		}
	}
	// Seeded from the workspace files it replaces and loaded just below User, so its keys should already hold these values.
	if (StreamRollout == EConfigServiceRollout::Shadow && bHasStreamLayer && InLoaded != nullptr)
	{
		FConfigFile Candidate;
		Candidate.CombineFromBuffer(StreamLayerText, TEXT("ConfigService/Stream"));
		Mismatches = FMath::Max(Mismatches, 0) + CountMismatches(Candidate, *InLoaded, false, Keys);
	}

	Outcome.MismatchCount = Mismatches;
	if (Mismatches >= 0)
	{
		constexpr int32 MaxLoggedKeys = 20;
		UE_LOGF(LogSubmitToolDebug, Log, "Config service shadow: %d mismatch(es)%ls%ls", Mismatches, Keys.IsEmpty() ? TEXT("") : TEXT(": "),
			*FString::Join(TArrayView<const FString>(Keys).Left(MaxLoggedKeys), TEXT(", ")));
	}
	return Mismatches;
}

int32 FConfigServiceClient::CountMismatches(const FConfigFile& InCandidate, const FConfigFile& InReference, bool bInBothWays, TArray<FString>& OutKeys) const
{
	auto Values = [](const FConfigFile& InFile, const FString& InSection, FName InKey)
	{
		TArray<FString> Out;
		if (const FConfigSection* Section = InFile.FindSection(InSection))
		{
			TArray<FConfigValue> Found;
			Section->MultiFind(InKey, Found, true);
			for (const FConfigValue& Value : Found)
			{
				Out.Add(Value.GetValue());
			}
		}
		return Out;
	};
	auto SameValues = [](const TArray<FString>& InA, const TArray<FString>& InB)
	{
		if (InA.Num() != InB.Num())
		{
			return false;
		}
		for (int32 Index = 0; Index < InA.Num(); ++Index)
		{
			if (!InA[Index].Equals(InB[Index], ESearchCase::CaseSensitive))
			{
				return false;
			}
		}
		return true;
	};

	TSet<FString> Seen;
	int32 Count = 0;
	auto Compare = [&](const FConfigFile& InFrom, const FConfigFile& InOther)
	{
		for (const TPair<FString, FConfigSection>& Section : InFrom)
		{
			TSet<FName> SectionKeys;
			for (const TPair<FName, FConfigValue>& Item : Section.Value)
			{
				SectionKeys.Add(Item.Key);
			}
			for (const FName& Key : SectionKeys)
			{
				const FString Name = Section.Key + TEXT(":") + Key.ToString();
				if (Seen.Contains(Name))
				{
					continue;
				}
				Seen.Add(Name);
				if (!SameValues(Values(InFrom, Section.Key, Key), Values(InOther, Section.Key, Key)))
				{
					++Count;
					OutKeys.Add(Name);
				}
			}
		}
	};
	Compare(InCandidate, InReference);
	if (bInBothWays)
	{
		Compare(InReference, InCandidate);
	}
	return Count;
}

EConfigServiceRollout FConfigServiceClient::GetRollout() const
{
	return Rollout;
}

EConfigServiceRollout FConfigServiceClient::GetStreamRollout() const
{
	return StreamRollout;
}

const FString& FConfigServiceClient::GetProviderLayerText() const
{
	return ProviderLayerText;
}

const FString& FConfigServiceClient::GetStreamLayerText() const
{
	return StreamLayerText;
}

bool FConfigServiceClient::HasProviderLayer() const
{
	return bHasProviderLayer;
}

bool FConfigServiceClient::HasStreamLayer() const
{
	return bHasStreamLayer;
}

const FString& FConfigServiceClient::GetSessionDir() const
{
	return SessionDir;
}

FString FConfigServiceClient::ChannelFromDeployId(const FString& InDeployId) const
{
	TArray<FString> Tokens;
	InDeployId.TrimStartAndEnd().ParseIntoArray(Tokens, TEXT("-"));
	if (Tokens.ContainsByPredicate([](const FString& Token) { return Token.Equals(TEXT("devqa"), ESearchCase::IgnoreCase); }))
	{
		return TEXT("devqa");
	}
	if (Tokens.ContainsByPredicate([](const FString& Token) { return Token.Equals(TEXT("preview"), ESearchCase::IgnoreCase); }))
	{
		return TEXT("preview");
	}
	return TEXT("live");
}

FString FConfigServiceClient::ResolveChannel() const
{
	for (const FString* Override : { &Environment.ChannelOverride, &Parameters.ChannelOverride })
	{
		if (Override->IsEmpty())
		{
			continue;
		}
		if (ConfigServiceClientPrivate::IsChannel(*Override))
		{
			return Override->ToLower();
		}
		UE_LOGF(LogSubmitToolDebug, Warning, "Config service: ignoring unknown channel '%ls'.", **Override);
	}
	return ChannelFromDeployId(ReadDeployId());
}

FString FConfigServiceClient::GetProviderWireValue() const
{
	switch (Environment.Provider)
	{
	case ESubmitToolProvider::Lore:
		return TEXT("lore");
	case ESubmitToolProvider::Perforce:
		return TEXT("p4");
	default:
		UE_LOGF(LogSubmitToolDebug, Warning, "Config service: unknown provider %d, requesting the Perforce config.", static_cast<int32>(Environment.Provider));
		return TEXT("p4");
	}
}

FString FConfigServiceClient::GetPlatformWireValue() const
{
#if PLATFORM_WINDOWS
	return TEXT("windows");
#elif PLATFORM_MAC
	return TEXT("mac");
#elif PLATFORM_LINUX
	return TEXT("linux");
#else
	static_assert(false);
#endif
}

FString FConfigServiceClient::BuildRequestUrl(const FString& InChannel, const FString& InStream) const
{
	FString Base = Parameters.Url;
	while (Base.EndsWith(TEXT("/")))
	{
		Base.LeftChopInline(1);
	}
	FString Url = FString::Printf(TEXT("%s/%s?provider=%s&platform=%s"), *Base, *InChannel, *GetProviderWireValue(), *GetPlatformWireValue());
	if (!InStream.IsEmpty())
	{
		Url += TEXT("&stream=") + FGenericPlatformHttp::UrlEncode(InStream);
	}
	return Url;
}

bool FConfigServiceClient::ValidateResponse(const FConfigServiceResponse& InResponse, const FConfigServiceCacheEntry* InCached, FString& OutReason) const
{
	if (!InResponse.bConnected)
	{
		OutReason = InResponse.bTimedOut ? TEXT("timeout") : (InResponse.FailureReason.IsEmpty() ? TEXT("connect") : InResponse.FailureReason);
		return false;
	}
	// The HTTP stack always follows redirects, so one is only visible afterwards.
	if (!InResponse.EffectiveUrl.IsEmpty() && !InResponse.EffectiveUrl.Equals(InResponse.RequestUrl, ESearchCase::CaseSensitive))
	{
		OutReason = TEXT("redirect");
		return false;
	}

	const FString ETag = GetHeader(InResponse, TEXT("ETag"));
	if (InResponse.Code == 304)
	{
		if (InCached == nullptr || ETag.IsEmpty() || !InCached->ETag.Equals(ETag, ESearchCase::CaseSensitive))
		{
			OutReason = TEXT("not-modified-without-entry");
			return false;
		}
		return true;
	}
	if (InResponse.Code != 200)
	{
		OutReason = FString::Printf(TEXT("status:%d"), InResponse.Code);
		return false;
	}
	if (!InResponse.ContentType.StartsWith(TEXT("text/plain"), ESearchCase::IgnoreCase))
	{
		OutReason = TEXT("content-type");
		return false;
	}
	if (ETag.Len() < 2 || !ETag.StartsWith(TEXT("\""), ESearchCase::CaseSensitive) || !ETag.EndsWith(TEXT("\""), ESearchCase::CaseSensitive))
	{
		OutReason = TEXT("etag");
		return false;
	}
	FString Contract = GetHeader(InResponse, TEXT("X-Config-Contract")).TrimStartAndEnd();
	FString Major;
	if (!Contract.Split(TEXT("."), &Major, nullptr))
	{
		Major = Contract;
	}
	if (!Major.Equals(TEXT("1"), ESearchCase::CaseSensitive))
	{
		OutReason = TEXT("contract");
		return false;
	}
	if (InResponse.Body.Num() > Parameters.MaxResponseBytes)
	{
		OutReason = TEXT("too-large");
		return false;
	}
	if (!IsValidUtf8(InResponse.Body))
	{
		OutReason = TEXT("encoding");
		return false;
	}

	const FString Body = ConfigServiceClientPrivate::BytesToString(InResponse.Body);
	const FString Trimmed = Body.TrimStart();
	if (Trimmed.StartsWith(TEXT("<"), ESearchCase::CaseSensitive))
	{
		OutReason = TEXT("markup");
		return false;
	}
	if (!IsIniShaped(Body, OutReason))
	{
		return false;
	}
	FString ProviderText;
	FString StreamText;
	if (!SplitLayers(Body, ProviderText, StreamText))
	{
		OutReason = TEXT("layers");
		return false;
	}
	return true;
}

bool FConfigServiceClient::SplitLayers(const FString& InBody, FString& OutProvider, FString& OutStream) const
{
	OutProvider.Reset();
	OutStream.Reset();

	TArray<FString> Lines;
	InBody.ParseIntoArrayLines(Lines, false);
	FString* Target = nullptr;
	const int32 PrefixLen = FCString::Strlen(ConfigServiceClientPrivate::BannerPrefix);
	for (const FString& Line : Lines)
	{
		const FString Trimmed = Line.TrimStart();
		if (Trimmed.StartsWith(ConfigServiceClientPrivate::BannerPrefix, ESearchCase::CaseSensitive))
		{
			int32 End = PrefixLen;
			while (End < Trimmed.Len() && FChar::IsAlpha(Trimmed[End]))
			{
				++End;
			}
			const FString Layer = Trimmed.Mid(PrefixLen, End - PrefixLen);
			if (Layer.Equals(TEXT("global"), ESearchCase::CaseSensitive) || Layer.Equals(TEXT("provider"), ESearchCase::CaseSensitive))
			{
				Target = &OutProvider;
			}
			else if (Layer.Equals(TEXT("stream"), ESearchCase::CaseSensitive) || Layer.Equals(TEXT("platform"), ESearchCase::CaseSensitive))
			{
				Target = &OutStream;
			}
			else
			{
				return false;
			}
		}
		else if (Target == nullptr)
		{
			if (!Trimmed.IsEmpty() && Trimmed[0] != TEXT(';') && Trimmed[0] != TEXT('#'))
			{
				return false;
			}
			continue;
		}
		Target->Append(Line);
		Target->Append(TEXT("\n"));
	}
	return true;
}

bool FConfigServiceClient::IsIniShaped(const FString& InBody, FString& OutReason) const
{
	// The engine parser skips lines it does not understand, so it cannot tell config from an error page.
	TArray<FString> Lines;
	InBody.ParseIntoArrayLines(Lines, false);
	bool bInSection = false;
	bool bContinuation = false;
	for (const FString& Line : Lines)
	{
		const FString Trimmed = Line.TrimStartAndEnd();
		if (bContinuation)
		{
			bContinuation = Trimmed.EndsWith(TEXT("\\"), ESearchCase::CaseSensitive);
			continue;
		}
		if (Trimmed.IsEmpty() || Trimmed[0] == TEXT(';') || Trimmed[0] == TEXT('#'))
		{
			continue;
		}
		if (Trimmed[0] == TEXT('['))
		{
			if (Trimmed.Len() < 3 || !Trimmed.EndsWith(TEXT("]"), ESearchCase::CaseSensitive))
			{
				OutReason = TEXT("ini-section");
				return false;
			}
			bInSection = true;
			continue;
		}
		if (!bInSection)
		{
			OutReason = TEXT("ini-before-section");
			return false;
		}
		int32 Equals = INDEX_NONE;
		if (!Trimmed.FindChar(TEXT('='), Equals))
		{
			OutReason = TEXT("ini-line");
			return false;
		}
		FString Key = Trimmed.Left(Equals).TrimEnd();
		if (!Key.IsEmpty() && (Key[0] == TEXT('+') || Key[0] == TEXT('-') || Key[0] == TEXT('.') || Key[0] == TEXT('!')))
		{
			Key.RightChopInline(1);
		}
		if (Key.TrimStartAndEnd().IsEmpty())
		{
			OutReason = TEXT("ini-line");
			return false;
		}
		bContinuation = Trimmed.EndsWith(TEXT("\\"), ESearchCase::CaseSensitive);
	}
	return true;
}

bool FConfigServiceClient::IsValidUtf8(TConstArrayView<uint8> InBytes) const
{
	int32 Index = 0;
	while (Index < InBytes.Num())
	{
		const uint8 Lead = InBytes[Index];
		if (Lead == 0)
		{
			return false;
		}
		int32 Extra = 0;
		uint32 CodePoint = 0;
		if (Lead < 0x80)
		{
			++Index;
			continue;
		}
		else if ((Lead & 0xE0) == 0xC0)
		{
			Extra = 1;
			CodePoint = Lead & 0x1F;
		}
		else if ((Lead & 0xF0) == 0xE0)
		{
			Extra = 2;
			CodePoint = Lead & 0x0F;
		}
		else if ((Lead & 0xF8) == 0xF0)
		{
			Extra = 3;
			CodePoint = Lead & 0x07;
		}
		else
		{
			return false;
		}
		if (Index + Extra >= InBytes.Num())
		{
			return false;
		}
		for (int32 Offset = 1; Offset <= Extra; ++Offset)
		{
			const uint8 Next = InBytes[Index + Offset];
			if ((Next & 0xC0) != 0x80)
			{
				return false;
			}
			CodePoint = (CodePoint << 6) | (Next & 0x3F);
		}
		static constexpr uint32 MinForLength[] = { 0, 0x80, 0x800, 0x10000 };
		if (CodePoint < MinForLength[Extra] || CodePoint > 0x10FFFF || (CodePoint >= 0xD800 && CodePoint <= 0xDFFF))
		{
			return false;
		}
		Index += Extra + 1;
	}
	return true;
}

FString FConfigServiceClient::PickStreamHint(FString& OutSource) const
{
	if (!Environment.StreamOverride.IsEmpty())
	{
		OutSource = TEXT("override");
		return Environment.StreamOverride;
	}
	FString Stream;
	if (ReadStreamHint(Stream))
	{
		OutSource = TEXT("hint");
		return Stream;
	}
	if (Environment.Provider == ESubmitToolProvider::Perforce)
	{
		Stream = ReadUgsStream();
		if (!Stream.IsEmpty())
		{
			OutSource = TEXT("ugs");
			return Stream;
		}
	}
	OutSource = TEXT("none");
	return FString();
}

FString FConfigServiceClient::ReadUgsStream() const
{
	if (Environment.RootDir.IsEmpty() || Environment.ClientName.IsEmpty())
	{
		return FString();
	}
	TSharedPtr<FJsonObject> State;
	if (!ConfigServiceClientPrivate::LoadJson(FPaths::Combine(Environment.RootDir, TEXT(".ugs"), TEXT("state.json")), State))
	{
		return FString();
	}
	FString ClientName;
	FString StreamName;
	// UGS writes the state of whichever client last synced this root.
	if (State->TryGetStringField(TEXT("ClientName"), ClientName) && ClientName.Equals(Environment.ClientName, ESearchCase::IgnoreCase)
		&& State->TryGetStringField(TEXT("StreamName"), StreamName))
	{
		return StreamName;
	}
	return FString();
}

FString FConfigServiceClient::GetCacheKey(const FString& InStream) const
{
	const FString Tuple = FString::Join(TArray<FString>{ Parameters.Url, Channel, GetProviderWireValue(), GetPlatformWireValue(), InStream }, TEXT("|"));
	const TArray<uint8> Bytes = ConfigServiceClientPrivate::StringToBytes(Tuple);
	return FSHA1::HashBuffer(Bytes.GetData(), Bytes.Num()).ToString().Left(16).ToLower();
}

bool FConfigServiceClient::ReadCacheEntry(const FString& InStream, bool bInCheckAge, FConfigServiceCacheEntry& OutEntry) const
{
	const FString Key = GetCacheKey(InStream);
	TSharedPtr<FJsonObject> Meta;
	if (!ConfigServiceClientPrivate::LoadJson(FPaths::Combine(Environment.CacheDir, Key + TEXT(".json")), Meta))
	{
		return false;
	}

	FConfigServiceCacheEntry Entry;
	FString Fetched;
	Meta->TryGetStringField(TEXT("url"), Entry.Url);
	Meta->TryGetStringField(TEXT("channel"), Entry.Channel);
	Meta->TryGetStringField(TEXT("provider"), Entry.Provider);
	Meta->TryGetStringField(TEXT("platform"), Entry.Platform);
	Meta->TryGetStringField(TEXT("stream"), Entry.Stream);
	Meta->TryGetStringField(TEXT("etag"), Entry.ETag);
	Meta->TryGetStringField(TEXT("generation"), Entry.Generation);
	Meta->TryGetStringField(TEXT("layers"), Entry.Layers);
	Meta->TryGetStringField(TEXT("contract"), Entry.Contract);
	Meta->TryGetStringField(TEXT("resolved_stream"), Entry.ResolvedStream);
	Meta->TryGetStringField(TEXT("stream_reason"), Entry.StreamReason);
	Meta->TryGetStringField(TEXT("fetched_utc"), Fetched);

	const bool bSameTuple = Entry.Url.Equals(Parameters.Url, ESearchCase::CaseSensitive) && Entry.Channel.Equals(Channel, ESearchCase::CaseSensitive)
		&& Entry.Provider.Equals(GetProviderWireValue(), ESearchCase::CaseSensitive) && Entry.Platform.Equals(GetPlatformWireValue(), ESearchCase::CaseSensitive)
		&& Entry.Stream.Equals(InStream, ESearchCase::CaseSensitive);
	if (!bSameTuple || Entry.ETag.IsEmpty() || !FDateTime::ParseIso8601(*Fetched, Entry.FetchedUtc))
	{
		return false;
	}
	if (bInCheckAge && (GetNow() - Entry.FetchedUtc).GetTotalDays() > Parameters.LastGoodMaxAgeDays)
	{
		return false;
	}
	if (!FFileHelper::LoadFileToArray(Entry.Body, *FPaths::Combine(Environment.CacheDir, Key + TEXT(".ini")), FILEREAD_Silent))
	{
		return false;
	}
	// Another process can replace the body and the metadata in between, so the pair is checked.
	FString BodyHash;
	Meta->TryGetStringField(TEXT("body_sha1"), BodyHash);
	if (!BodyHash.Equals(FSHA1::HashBuffer(Entry.Body.GetData(), Entry.Body.Num()).ToString(), ESearchCase::IgnoreCase))
	{
		return false;
	}
	OutEntry = MoveTemp(Entry);
	return true;
}

bool FConfigServiceClient::WriteCacheEntry(const FConfigServiceCacheEntry& InEntry) const
{
	const FString Key = GetCacheKey(InEntry.Stream);
	TSharedRef<FJsonObject> Meta = MakeShared<FJsonObject>();
	Meta->SetStringField(TEXT("url"), InEntry.Url);
	Meta->SetStringField(TEXT("channel"), InEntry.Channel);
	Meta->SetStringField(TEXT("provider"), InEntry.Provider);
	Meta->SetStringField(TEXT("platform"), InEntry.Platform);
	Meta->SetStringField(TEXT("stream"), InEntry.Stream);
	Meta->SetStringField(TEXT("etag"), InEntry.ETag);
	Meta->SetStringField(TEXT("generation"), InEntry.Generation);
	Meta->SetStringField(TEXT("layers"), InEntry.Layers);
	Meta->SetStringField(TEXT("contract"), InEntry.Contract);
	Meta->SetStringField(TEXT("resolved_stream"), InEntry.ResolvedStream);
	Meta->SetStringField(TEXT("stream_reason"), InEntry.StreamReason);
	Meta->SetStringField(TEXT("fetched_utc"), InEntry.FetchedUtc.ToIso8601());
	Meta->SetStringField(TEXT("body_sha1"), FSHA1::HashBuffer(InEntry.Body.GetData(), InEntry.Body.Num()).ToString());

	// Body first: readers start from the metadata.
	const bool bWritten = WriteFileAtomic(FPaths::Combine(Environment.CacheDir, Key + TEXT(".ini")), InEntry.Body)
		&& WriteFileAtomic(FPaths::Combine(Environment.CacheDir, Key + TEXT(".json")), ConfigServiceClientPrivate::StringToBytes(ConfigServiceClientPrivate::JsonToString(Meta)));
	PruneCache();
	return bWritten;
}

void FConfigServiceClient::PruneCache() const
{
	TArray<FString> Files;
	IFileManager::Get().FindFiles(Files, *FPaths::Combine(Environment.CacheDir, TEXT("*.json")), true, false);
	Files.Remove(ConfigServiceClientPrivate::StreamHintsFile);

	TArray<TPair<FDateTime, FString>> Entries;
	for (const FString& File : Files)
	{
		TSharedPtr<FJsonObject> Meta;
		FString Fetched;
		FDateTime FetchedUtc = FDateTime::MinValue();
		if (ConfigServiceClientPrivate::LoadJson(FPaths::Combine(Environment.CacheDir, File), Meta) && Meta->TryGetStringField(TEXT("fetched_utc"), Fetched))
		{
			FDateTime::ParseIso8601(*Fetched, FetchedUtc);
		}
		Entries.Emplace(FetchedUtc, FPaths::GetBaseFilename(File));
	}
	if (Entries.Num() <= ConfigServiceClientPrivate::MaxCacheEntries)
	{
		return;
	}
	Entries.Sort([](const TPair<FDateTime, FString>& A, const TPair<FDateTime, FString>& B) { return A.Key != B.Key ? A.Key > B.Key : A.Value < B.Value; });
	for (int32 Index = ConfigServiceClientPrivate::MaxCacheEntries; Index < Entries.Num(); ++Index)
	{
		IFileManager::Get().Delete(*FPaths::Combine(Environment.CacheDir, Entries[Index].Value + TEXT(".json")), false, true, true);
		IFileManager::Get().Delete(*FPaths::Combine(Environment.CacheDir, Entries[Index].Value + TEXT(".ini")), false, true, true);
	}
}

bool FConfigServiceClient::ReadStreamHint(FString& OutStream) const
{
	const FString RootKey = GetHintRootKey();
	TSharedPtr<FJsonObject> Hints;
	if (RootKey.IsEmpty() || !ConfigServiceClientPrivate::LoadJson(FPaths::Combine(Environment.CacheDir, ConfigServiceClientPrivate::StreamHintsFile), Hints))
	{
		return false;
	}
	const TSharedPtr<FJsonObject>* Hint = nullptr;
	FString Provider;
	FString Stream;
	FString Verified;
	FDateTime VerifiedUtc;
	if (!Hints->TryGetObjectField(RootKey, Hint) || !(*Hint)->TryGetStringField(TEXT("provider"), Provider) || !(*Hint)->TryGetStringField(TEXT("stream"), Stream)
		|| !(*Hint)->TryGetStringField(TEXT("verified_utc"), Verified) || !FDateTime::ParseIso8601(*Verified, VerifiedUtc))
	{
		return false;
	}
	if (!Provider.Equals(GetProviderWireValue(), ESearchCase::CaseSensitive) || Stream.IsEmpty() || (GetNow() - VerifiedUtc).GetTotalDays() > Parameters.StreamHintMaxAgeDays)
	{
		return false;
	}
	OutStream = Stream;
	return true;
}

void FConfigServiceClient::WriteStreamHint(const FString& InStream) const
{
	const FString RootKey = GetHintRootKey();
	if (RootKey.IsEmpty() || InStream.IsEmpty())
	{
		return;
	}
	const FString Path = FPaths::Combine(Environment.CacheDir, ConfigServiceClientPrivate::StreamHintsFile);
	TSharedPtr<FJsonObject> Hints;
	if (!ConfigServiceClientPrivate::LoadJson(Path, Hints))
	{
		Hints = MakeShared<FJsonObject>();
	}

	TSharedRef<FJsonObject> Hint = MakeShared<FJsonObject>();
	Hint->SetStringField(TEXT("provider"), GetProviderWireValue());
	Hint->SetStringField(TEXT("stream"), InStream);
	Hint->SetStringField(TEXT("verified_utc"), GetNow().ToIso8601());
	Hints->SetObjectField(RootKey, Hint);

	if (Hints->Values.Num() > ConfigServiceClientPrivate::MaxStreamHints)
	{
		TArray<TPair<FDateTime, FString>> Roots;
		for (const auto& Pair : Hints->Values)
		{
			FDateTime VerifiedUtc = FDateTime::MinValue();
			const TSharedPtr<FJsonObject>* Object = nullptr;
			FString Verified;
			if (Pair.Value.IsValid() && Pair.Value->TryGetObject(Object) && (*Object)->TryGetStringField(TEXT("verified_utc"), Verified))
			{
				FDateTime::ParseIso8601(*Verified, VerifiedUtc);
			}
			Roots.Emplace(VerifiedUtc, FString(*Pair.Key));
		}
		Roots.Sort([](const TPair<FDateTime, FString>& A, const TPair<FDateTime, FString>& B) { return A.Key != B.Key ? A.Key > B.Key : A.Value < B.Value; });
		for (int32 Index = ConfigServiceClientPrivate::MaxStreamHints; Index < Roots.Num(); ++Index)
		{
			Hints->RemoveField(Roots[Index].Value);
		}
	}
	WriteFileAtomic(Path, ConfigServiceClientPrivate::StringToBytes(ConfigServiceClientPrivate::JsonToString(Hints.ToSharedRef())));
}

bool FConfigServiceClient::WriteFileAtomic(const FString& InPath, TConstArrayView<uint8> InBytes) const
{
	IFileManager& FileManager = IFileManager::Get();
	FileManager.MakeDirectory(*FPaths::GetPath(InPath), true);
	// Written beside the target, then renamed over it.
	const FString TempPath = InPath + TEXT(".tmp-") + FGuid::NewGuid().ToString(EGuidFormats::Digits);
	if (!FFileHelper::SaveArrayToFile(TArrayView64<const uint8>(InBytes.GetData(), InBytes.Num()), *TempPath))
	{
		FileManager.Delete(*TempPath, false, true, true);
		return false;
	}
	if (!FileManager.Move(*InPath, *TempPath, true, true))
	{
		FileManager.Delete(*TempPath, false, true, true);
		UE_LOGF(LogSubmitToolDebug, Warning, "Config service: could not write %ls.", *InPath);
		return false;
	}
	return true;
}

TSharedRef<FConfigServiceClient::FRequestState> FConfigServiceClient::SendRequest(const FString& InStream, float InTimeoutSeconds)
{
	TSharedRef<FRequestState> State = MakeShared<FRequestState>();
	State->Stream = InStream;
	FConfigServiceCacheEntry Cached;
	// Revalidate whatever age the entry has: a 304 makes it current again.
	if (ReadCacheEntry(InStream, false, Cached))
	{
		State->Cached = MoveTemp(Cached);
	}

	const FString Url = BuildRequestUrl(Channel, InStream);
	TSharedRef<IHttpRequest> Request = FHttpModule::Get().CreateRequest();
	Request->SetURL(Url);
	Request->SetVerb(TEXT("GET"));
	Request->SetHeader(TEXT("Accept"), TEXT("text/plain"));
	Request->SetHeader(TEXT("User-Agent"), GetUserAgent());
	Request->SetHeader(TEXT("X-Request-Id"), FGuid::NewGuid().ToString(EGuidFormats::DigitsWithHyphensLower));
	if (State->Cached.IsSet())
	{
		Request->SetHeader(TEXT("If-None-Match"), State->Cached->ETag);
	}
	// Nothing ticks the game thread while startup waits on this, so completion has to come from the HTTP thread.
	Request->SetDelegateThreadPolicy(EHttpRequestDelegateThreadPolicy::CompleteOnHttpThread);
	Request->SetTimeout(FMath::Max(InTimeoutSeconds, 0.001f));

	TWeakPtr<FRequestState> WeakState = State;
	Request->OnProcessRequestComplete().BindLambda([WeakState](FHttpRequestPtr InRequest, FHttpResponsePtr InResponse, bool bInConnected)
	{
		TSharedPtr<FRequestState> PinnedState = WeakState.Pin();
		if (!PinnedState.IsValid())
		{
			return;
		}
		FConfigServiceResponse Response;
		Response.RequestUrl = InRequest.IsValid() ? InRequest->GetURL() : FString();
		Response.bConnected = bInConnected && InResponse.IsValid();
		if (InRequest.IsValid())
		{
			Response.bTimedOut = InRequest->GetFailureReason() == EHttpFailureReason::TimedOut;
			Response.FailureReason = ConfigServiceClientPrivate::FailureToString(InRequest->GetFailureReason());
			Response.EffectiveUrl = InRequest->GetEffectiveURL();
		}
		if (InResponse.IsValid())
		{
			Response.Code = InResponse->GetResponseCode();
			Response.ContentType = InResponse->GetContentType();
			for (const FString& Header : InResponse->GetAllHeaders())
			{
				FString Name;
				FString Value;
				if (Header.Split(TEXT(":"), &Name, &Value))
				{
					Response.Headers.Add(Name.TrimStartAndEnd(), Value.TrimStartAndEnd());
				}
			}
			Response.Body = InResponse->GetContent();
		}
		{
			FScopeLock Lock(&PinnedState->Lock);
			PinnedState->Response = MoveTemp(Response);
		}
		PinnedState->bComplete = true;
		PinnedState->Done->Trigger();
	});

	State->Request = Request;
	++Outcome.RequestCount;
	if (!Request->ProcessRequest())
	{
		{
			FScopeLock Lock(&State->Lock);
			State->Response.RequestUrl = Url;
			State->Response.FailureReason = TEXT("start");
		}
		State->bComplete = true;
		State->Done->Trigger();
	}
	return State;
}

bool FConfigServiceClient::IsRequestDone(const TSharedPtr<FRequestState>& InRequest) const
{
	return !InRequest.IsValid() || InRequest->bComplete;
}

void FConfigServiceClient::CancelRequest(const TSharedPtr<FRequestState>& InRequest) const
{
	if (InRequest.IsValid() && !InRequest->bComplete && InRequest->Request.IsValid())
	{
		InRequest->Request->CancelRequest();
	}
}

bool FConfigServiceClient::TryNetworkDocument(const TSharedPtr<FRequestState>& InRequest, FDocument& OutDocument, FString& OutReason) const
{
	if (!InRequest.IsValid())
	{
		return false;
	}
	if (!InRequest->bComplete)
	{
		OutReason = TEXT("timeout");
		return false;
	}
	FConfigServiceResponse Response;
	{
		FScopeLock Lock(&InRequest->Lock);
		Response = InRequest->Response;
	}
	const FConfigServiceCacheEntry* Cached = InRequest->Cached.GetPtrOrNull();
	if (!ValidateResponse(Response, Cached, OutReason))
	{
		return false;
	}

	FConfigServiceCacheEntry Entry;
	if (Response.Code == 304)
	{
		Entry = *Cached;
		OutDocument.Source = EConfigServiceSource::NotModified;
	}
	else
	{
		Entry.Url = Parameters.Url;
		Entry.Channel = Channel;
		Entry.Provider = GetProviderWireValue();
		Entry.Platform = GetPlatformWireValue();
		Entry.Stream = InRequest->Stream;
		Entry.ETag = GetHeader(Response, TEXT("ETag"));
		Entry.Contract = GetHeader(Response, TEXT("X-Config-Contract"));
		Entry.Body = MoveTemp(Response.Body);
		OutDocument.Source = EConfigServiceSource::Network;
	}
	// A 304 carries the same provenance headers; keep the cached values when one is missing.
	auto Refresh = [&Response, this](const TCHAR* InName, FString& InOutValue)
	{
		const FString Value = GetHeader(Response, InName);
		if (!Value.IsEmpty())
		{
			InOutValue = Value;
		}
	};
	Refresh(TEXT("X-Config-Generation"), Entry.Generation);
	Refresh(TEXT("X-Config-Layers"), Entry.Layers);
	Refresh(TEXT("X-Config-Stream-Resolved"), Entry.ResolvedStream);
	Refresh(TEXT("X-Config-Stream-Reason"), Entry.StreamReason);
	Entry.FetchedUtc = GetNow();
	WriteCacheEntry(Entry);

	OutDocument.Status = LexToString(Response.Code);
	OutDocument.Entry = MoveTemp(Entry);
	return true;
}

bool FConfigServiceClient::TryLastGoodDocument(const FString& InStream, FDocument& OutDocument) const
{
	if (!ReadCacheEntry(InStream, true, OutDocument.Entry))
	{
		return false;
	}
	OutDocument.Source = EConfigServiceSource::LastGood;
	return true;
}

void FConfigServiceClient::ResolveDocuments()
{
	FDocument ProviderDocument;
	FDocument StreamDocument;
	bool bProvider = false;
	bool bStream = false;
	FString FirstReason;
	FString CorrectedReason;
	// A Primary stream stage loads the stream layer, so a hint source control was asked about and did not confirm is not used for it.
	const bool bHintUnconfirmed = StreamRollout == EConfigServiceRollout::Primary && VerifiedStreamTask.IsSet() && !bVerifiedKnown && !HintStream.IsEmpty();
	const bool bHintMatches = !bHintUnconfirmed && (!bVerifiedKnown || VerifiedStream.Equals(HintStream, ESearchCase::IgnoreCase));

	if (CorrectedRequest.IsValid() && TryNetworkDocument(CorrectedRequest, ProviderDocument, CorrectedReason))
	{
		StreamDocument = ProviderDocument;
		bProvider = bStream = true;
	}
	else if (bHintMatches)
	{
		if (TryNetworkDocument(FirstRequest, ProviderDocument, FirstReason) || TryLastGoodDocument(HintStream, ProviderDocument))
		{
			StreamDocument = ProviderDocument;
			bProvider = bStream = true;
		}
		else if (!HintStream.IsEmpty() && TryLastGoodDocument(FString(), ProviderDocument))
		{
			bProvider = true;
		}
	}
	else
	{
		// Global and provider layers do not depend on the stream, so the hinted answer still serves them.
		bProvider = TryNetworkDocument(FirstRequest, ProviderDocument, FirstReason) || TryLastGoodDocument(HintStream, ProviderDocument)
			|| (!HintStream.IsEmpty() && TryLastGoodDocument(FString(), ProviderDocument));
		bStream = bVerifiedKnown && TryLastGoodDocument(VerifiedStream, StreamDocument);
		if (!bStream)
		{
			UE_LOGF(LogSubmitToolDebug, Warning, "Config service: stream layer for %ls not applied this run.", bVerifiedKnown ? *VerifiedStream : *HintStream);
		}
	}

	FString Unused;
	if (bProvider)
	{
		bProvider = SplitLayers(ConfigServiceClientPrivate::BytesToString(ProviderDocument.Entry.Body), ProviderLayerText, Unused);
	}
	if (bStream)
	{
		bStream = SplitLayers(ConfigServiceClientPrivate::BytesToString(StreamDocument.Entry.Body), Unused, StreamLayerText);
	}
	bHasProviderLayer = bProvider;
	bHasStreamLayer = bStream;

	const FDocument& Applied = bStream ? StreamDocument : ProviderDocument;
	Outcome.Source = bProvider ? ProviderDocument.Source : EConfigServiceSource::None;
	const FString FailureReason = !CorrectedReason.IsEmpty() ? CorrectedReason : FirstReason;
	Outcome.Status = (bProvider && !ProviderDocument.Status.IsEmpty()) ? ProviderDocument.Status : (FailureReason.IsEmpty() ? TEXT("none") : FailureReason);
	Outcome.Reason = FailureReason;
	Outcome.Stream = (bProvider || bStream) ? Applied.Entry.Stream : FString();
	Outcome.bStreamVerified = bVerifiedKnown;
	Outcome.ResolvedStream = Applied.Entry.ResolvedStream;
	Outcome.StreamReason = Applied.Entry.StreamReason;
	Outcome.Generation = Applied.Entry.Generation;
	Outcome.ETag8 = Applied.Entry.ETag.Replace(TEXT("\""), TEXT("")).Left(8);
	Outcome.Layers = Applied.Entry.Layers;
	Outcome.LastGoodAgeHours = Applied.Source == EConfigServiceSource::LastGood ? (GetNow() - Applied.Entry.FetchedUtc).GetTotalHours() : -1.0;
}

void FConfigServiceClient::WriteSessionLayers()
{
	if (!bHasProviderLayer && !bHasStreamLayer)
	{
		return;
	}
	PruneSessionDirs();
	SessionDir = FPaths::Combine(Environment.CacheDir, ConfigServiceClientPrivate::SessionFolder,
		FString::Printf(TEXT("%u-%s"), FPlatformProcess::GetCurrentProcessId(), *FGuid::NewGuid().ToString(EGuidFormats::Digits).Left(8).ToLower()));
	// {TYPE} like the other layer paths.
	if (bHasProviderLayer && WriteFileAtomic(FPaths::Combine(SessionDir, TEXT("Provider"), TEXT("SubmitTool.ini")), ConfigServiceClientPrivate::StringToBytes(ProviderLayerText)))
	{
		ProviderLayerPath = FPaths::Combine(SessionDir, TEXT("Provider"), TEXT("{TYPE}.ini"));
	}
	if (bHasStreamLayer && WriteFileAtomic(FPaths::Combine(SessionDir, TEXT("Stream"), TEXT("SubmitTool.ini")), ConfigServiceClientPrivate::StringToBytes(StreamLayerText)))
	{
		StreamLayerPath = FPaths::Combine(SessionDir, TEXT("Stream"), TEXT("{TYPE}.ini"));
	}
	// A layer that was not written is not there to replace the printed files or the project layers.
	bHasProviderLayer = !ProviderLayerPath.IsEmpty();
	bHasStreamLayer = !StreamLayerPath.IsEmpty();
}

void FConfigServiceClient::PruneSessionDirs() const
{
	IFileManager& FileManager = IFileManager::Get();
	const FString Root = FPaths::Combine(Environment.CacheDir, ConfigServiceClientPrivate::SessionFolder);
	const FDateTime Now = FDateTime::UtcNow();
	TArray<FString> Stale;
	FileManager.IterateDirectoryStat(*Root, [&Stale, &Now](const TCHAR* InPath, const FFileStatData& InStat)
	{
		if (InStat.bIsDirectory && (Now - InStat.ModificationTime).GetTotalDays() > ConfigServiceClientPrivate::SessionDirMaxAgeDays)
		{
			Stale.Add(InPath);
		}
		return true;
	});
	for (const FString& Dir : Stale)
	{
		FileManager.DeleteDirectory(*Dir, false, true);
	}
}

FDateTime FConfigServiceClient::GetNow() const
{
	return Environment.StartUtc == FDateTime::MinValue() ? FDateTime::UtcNow() : Environment.StartUtc;
}

FString FConfigServiceClient::GetHintRootKey() const
{
	if (Environment.RootDir.IsEmpty())
	{
		return FString();
	}
	FString Root = FPaths::ConvertRelativePathToFull(Environment.RootDir);
	FPaths::NormalizeDirectoryName(Root);
	return Root.ToLower();
}

FString FConfigServiceClient::GetUserAgent() const
{
	const FString DeployId = ReadDeployId();
	return FString::Printf(TEXT("SubmitTool/%s (%s; %s; %s)"), *Environment.Version, *GetPlatformWireValue(), *GetProviderWireValue(), DeployId.IsEmpty() ? TEXT("none") : *DeployId);
}

FString FConfigServiceClient::ReadDeployId() const
{
	FString DeployId;
	if (!Environment.DeployIdFile.IsEmpty())
	{
		FFileHelper::LoadFileToString(DeployId, *Environment.DeployIdFile, FFileHelper::EHashOptions::None, FILEREAD_Silent);
	}
	return DeployId.TrimStartAndEnd();
}

FString FConfigServiceClient::GetHeader(const FConfigServiceResponse& InResponse, const TCHAR* InName) const
{
	const FString* Value = InResponse.Headers.Find(InName);
	return Value != nullptr ? *Value : FString();
}

FString FConfigServiceClient::RolloutToString(EConfigServiceRollout InRollout)
{
	switch (InRollout)
	{
	case EConfigServiceRollout::Shadow:
		return TEXT("Shadow");
	case EConfigServiceRollout::Primary:
		return TEXT("Primary");
	default:
		return TEXT("Off");
	}
}

FString FConfigServiceClient::SourceToString(EConfigServiceSource InSource)
{
	switch (InSource)
	{
	case EConfigServiceSource::Network:
		return TEXT("network");
	case EConfigServiceSource::NotModified:
		return TEXT("304");
	case EConfigServiceSource::LastGood:
		return TEXT("lastgood");
	case EConfigServiceSource::Print:
		return TEXT("print");
	default:
		return TEXT("none");
	}
}
