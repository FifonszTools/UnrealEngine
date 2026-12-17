// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "CoreMinimal.h"
#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "Decoder/SubtitleDecoder.h"
#include "ErrorDetail.h"
#include "IElectraSubtitleSample.h"
#include "MediaSamples.h"
#include "ParameterDictionary.h"
#include "Player/PlayerSessionServices.h"
#include "PlayerTime.h"
#include "StreamAccessUnitBuffer.h"
#include "StreamTypes.h"

namespace UE::ElectraPlayerRuntimeTests::SubtitleDecoderWrapper
{
	using namespace Electra;

	/** Session services that only record posted errors. Every other service is absent. */
	class FSubtitleTestSession : public IPlayerSessionServices
	{
	public:
		int32 NumErrors = 0;
		FString LastError;
		FParamDictTS Options;
		FParamDictTS MediaInfo;

		void PostError(const FErrorDetail& Error) override
		{
			++NumErrors;
			LastError = Error.GetMessage();
		}
		void PostLog(Facility::EFacility FromFacility, IInfoLog::ELevel /*InLevel*/, const FString& Message) override {}
		void SendMessageToPlayer(TSharedPtrTS<IPlayerMessage> PlayerMessage) override {}
		void GetExternalGuid(FGuid& OutExternalGuid) override { OutExternalGuid.Invalidate(); }
		ISynchronizedUTCTime* GetSynchronizedUTCTime() override { return nullptr; }
		TSharedPtr<IAdaptiveStreamingPlayerResourceProvider, ESPMode::ThreadSafe> GetStaticResourceProvider() override { return nullptr; }
		TSharedPtrTS<IElectraHttpManager> GetHTTPManager() override { return nullptr; }
		TSharedPtrTS<IAdaptiveStreamSelector> GetStreamSelector() override { return nullptr; }
		IPlayerABRLiveControl* GetPlayerARBControl() override { return nullptr; }
		IPlayerStreamFilter* GetStreamFilter() override { return nullptr; }
		TOptional<FCodecSelectionPriorities> GetCodecSelectionPriorities() override { return TOptional<FCodecSelectionPriorities>(); }
		TSharedPtrTS<IPlayerEntityCache> GetEntityCache() override { return nullptr; }
		TSharedPtrTS<IHTTPResponseCache> GetHTTPResponseCache() override { return nullptr; }
		TSharedPtrTS<IPlaylistReader> GetManifestReader() override { return nullptr; }
		TSharedPtrTS<FContentSteeringHandler> GetContentSteeringHandler() override { return nullptr; }
		TSharedPtrTS<FCMCDHandler> GetCMCDHandler() override { return nullptr; }
		IAdaptiveStreamingPlayerAEMSHandler* GetAEMSEventHandler() override { return nullptr; }
		FParamDictTS& GetMediaInfoDictionary() override { return MediaInfo; }
		FParamDictTS& GetMutableOptions() override { return Options; }
		bool HaveOptionValue(const FName& InOption) override { return false; }
		const FVariantValue GetOptionValue(const FName& InOption) override { return FVariantValue(); }
		TSharedPtrTS<FDRMManager> GetDRMManager() override { return nullptr; }
		void SetPlaybackEnd(const FTimeValue& InEndAtTime, EPlayEndReason InEndingReason, TSharedPtrTS<IPlayEndReason> InCustomManifestObject) override {}
		ECustomPropertyResult ValidateMainPlaylistCustomProperty(const FString& InProtocol, const FString& InPlaylistURL, const TArray<FMediaHTTPHeader>& InPlaylistFetchResponseHeaders, const FPlaylistProperty& InProperty) override { return ECustomPropertyResult::Default; }
		FPlayingFormatType GetCurrentlyPlayingCodecTypeFormat(EStreamType InForStreamType) override { return FPlayingFormatType(); }
		bool GetSelectedStreamAttributes(bool& bOutIsEnabled, FStreamSelectionAttributes& OutAttributes, EStreamType InForStreamType) override { bOutIsEnabled = false; return false; }
	};

	/** Access unit memory from the general heap. */
	class FWrapHeapAUMemory : public IAccessUnitMemoryProvider
	{
	public:
		void* AUAllocate(EDataType Type, SIZE_T Size, SIZE_T Alignment) override
		{
			return FMemory::Malloc(Size, static_cast<uint32>(Alignment));
		}
		void AUDeallocate(EDataType Type, void* Address) override
		{
			FMemory::Free(Address);
		}
	};

	TArray<uint8> WrapUtf8(const FString& Text)
	{
		FTCHARToUTF8 Converted(*Text);
		return TArray<uint8>(reinterpret_cast<const uint8*>(Converted.Get()), Converted.Length());
	}

	/** Builds an ISO/IEC 14496-12 box: 32 bit size, 4 character type, payload. */
	TArray<uint8> WrapBox(const char* Type, const TArray<uint8>& Payload)
	{
		TArray<uint8> Out;
		const uint32 Size = uint32(8 + Payload.Num());
		Out.Add(uint8((Size >> 24) & 0xff));
		Out.Add(uint8((Size >> 16) & 0xff));
		Out.Add(uint8((Size >> 8) & 0xff));
		Out.Add(uint8(Size & 0xff));
		Out.Append(reinterpret_cast<const uint8*>(Type), 4);
		Out.Append(Payload);
		return Out;
	}

	/** A WVTTSampleEntry body (ISO/IEC 14496-30): 6 reserved bytes, data_reference_index, then the vttC box. */
	TArray<uint8> WrapWVTTSampleEntry()
	{
		TArray<uint8> Out;
		Out.AddZeroed(6);
		Out.Add(0);
		Out.Add(1);
		Out.Append(WrapBox("vttC", WrapUtf8(TEXT("WEBVTT"))));
		return Out;
	}

	/** One VTTCueBox holding only a payload. */
	TArray<uint8> WrapWVTTCue(const TCHAR* Text)
	{
		return WrapBox("vttc", WrapBox("payl", WrapUtf8(Text)));
	}

	struct FWrapAUOptions
	{
		const TCHAR* RFC6381 = TEXT("wvtt");
		const TCHAR* MimeType = TEXT("");
		const TCHAR* SourceID = TEXT("p0.as0");
		TArray<uint8> DCR = WrapWVTTSampleEntry();
		bool bWithCodecData = true;
		bool bSideloaded = false;
		bool bTrackChange = false;
		bool bDummy = false;
		bool bWithPresentationTimeOffset = false;
	};

	/** Owns one access unit and releases it when the test step is done. */
	struct FWrapScopedAU
	{
		FAccessUnit* AU = nullptr;
		~FWrapScopedAU()
		{
			FAccessUnit::Release(AU);
		}
	};

	/** Fills an access unit as the stream reader does for a subtitle track. */
	void WrapMakeAU(FWrapScopedAU& Out, FWrapHeapAUMemory& Memory, const FWrapAUOptions& InOptions, const TArray<uint8>& Payload, double InPTS, double InDuration)
	{
		FAccessUnit* AU = FAccessUnit::Create(&Memory);
		AU->ESType = EStreamType::Subtitle;
		if (InOptions.bWithCodecData)
		{
			TSharedPtrTS<FAccessUnit::FCodecData> CodecData = MakeSharedTS<FAccessUnit::FCodecData>();
			CodecData->CodecTypeFormat.Type = FCodecTypeFormat::EType::Subtitle;
			CodecData->CodecTypeFormat.RFC6381 = InOptions.RFC6381;
			CodecData->CodecTypeFormat.MimeType = InOptions.MimeType;
			CodecData->CodecTypeFormat.DCR = InOptions.DCR;
			if (InOptions.bWithPresentationTimeOffset)
			{
				CodecData->Extras.Set(StreamCodecInformationOptions::PresentationTimeOffset, FVariantValue(FTimeValue().SetToZero()));
			}
			AU->AUCodecData = CodecData;
		}
		if (InOptions.SourceID)
		{
			TSharedPtrTS<FBufferSourceInfo> SourceInfo = MakeSharedTS<FBufferSourceInfo>();
			SourceInfo->PeriodAdaptationSetID = InOptions.SourceID;
			AU->BufferSourceInfo = SourceInfo;
		}
		if (Payload.Num())
		{
			void* Buffer = AU->AllocatePayloadBuffer(Payload.Num());
			FMemory::Memcpy(Buffer, Payload.GetData(), Payload.Num());
			AU->AdoptNewPayloadBuffer(Buffer, Payload.Num());
		}
		AU->PTS.SetFromSeconds(InPTS);
		AU->DTS = AU->PTS;
		if (InDuration < 0.0)
		{
			AU->Duration.SetToPositiveInfinity();
		}
		else
		{
			AU->Duration.SetFromSeconds(InDuration);
		}
		AU->bIsSideloaded = InOptions.bSideloaded;
		AU->bTrackChangeDiscontinuity = InOptions.bTrackChange;
		AU->bIsDummyData = InOptions.bDummy;
		Out.AU = AU;
	}

	/** The decoder under test plus the sample queue it delivers into. */
	struct FWrapDecoderRig
	{
		FWrapHeapAUMemory Memory;
		FSubtitleTestSession Session;
		TSharedPtr<FMediaSamples, ESPMode::ThreadSafe> Samples = MakeShared<FMediaSamples, ESPMode::ThreadSafe>();
		TUniquePtr<ISubtitleDecoder> Decoder;

		bool Create(FAutomationTestBase& Test, const FWrapAUOptions& InOptions)
		{
			FWrapScopedAU First;
			WrapMakeAU(First, Memory, InOptions, TArray<uint8>(), 0.0, 0.0);
			Decoder.Reset(ISubtitleDecoder::Create(First.AU));
			if (!Test.TestTrue(TEXT("Decoder is created for the access unit"), Decoder.IsValid()))
			{
				return false;
			}
			Decoder->SetPlayerSessionServices(&Session);
			Decoder->SetMediaSamples(Samples);
			Decoder->Open(FParamDict());
			return true;
		}

		void Push(const FWrapAUOptions& InOptions, const TArray<uint8>& Payload, double InPTS, double InDuration)
		{
			FWrapScopedAU AU;
			WrapMakeAU(AU, Memory, InOptions, Payload, InPTS, InDuration);
			Decoder->AUdataPushAU(AU.AU);
		}

		/** Takes every queued subtitle sample out of the queue, oldest first. */
		TArray<TSharedPtr<IMediaOverlaySample, ESPMode::ThreadSafe>> TakeAll()
		{
			TArray<TSharedPtr<IMediaOverlaySample, ESPMode::ThreadSafe>> Out;
			TRange<FTimespan> AllTime(FTimespan::MinValue(), FTimespan::MaxValue());
			TSharedPtr<IMediaOverlaySample, ESPMode::ThreadSafe> Sample;
			while (Samples->FetchSubtitle(AllTime, Sample))
			{
				Out.Add(Sample);
			}
			return Out;
		}

		~FWrapDecoderRig()
		{
			if (Decoder.IsValid())
			{
				Decoder->Stop();
				Decoder->Close();
				Decoder.Reset();
			}
		}
	};

	FString WrapTextOf(const TSharedPtr<IMediaOverlaySample, ESPMode::ThreadSafe>& Sample)
	{
		return Sample.IsValid() ? Sample->GetText().ToString() : FString();
	}
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraSubtitleDecoderWrapperIsSupported, "Media.Electra.Contract.SubtitleDecoderWrapper.SupportIsByMimeTypeOrCodec",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FElectraSubtitleDecoderWrapperIsSupported::RunTest(const FString& Parameters)
{
	using namespace UE::ElectraPlayerRuntimeTests::SubtitleDecoderWrapper;
	using namespace Electra;
	TestFalse(TEXT("Nothing given is not supported"), ISubtitleDecoder::IsSupported(FString(), FString()));
	TestTrue(TEXT("WebVTT mime type alone is supported"), ISubtitleDecoder::IsSupported(TEXT("text/vtt"), FString()));
	TestTrue(TEXT("wvtt codec alone is supported"), ISubtitleDecoder::IsSupported(FString(), TEXT("wvtt")));
	TestTrue(TEXT("TTML profile codec alone is supported"), ISubtitleDecoder::IsSupported(FString(), TEXT("stpp.ttml.im1t")));
	TestTrue(TEXT("A known mime type is enough when the codec is unknown"), ISubtitleDecoder::IsSupported(TEXT("application/ttml+xml"), TEXT("not-a-codec")));
	TestTrue(TEXT("A known codec is enough when the mime type is unknown"), ISubtitleDecoder::IsSupported(TEXT("application/x-unknown"), TEXT("stpp")));
	TestFalse(TEXT("Unknown mime type and codec are not supported"), ISubtitleDecoder::IsSupported(TEXT("application/x-unknown"), TEXT("not-a-codec")));
	TestFalse(TEXT("Codec names are matched exactly"), ISubtitleDecoder::IsSupported(FString(), TEXT("wvt")));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraSubtitleDecoderWrapperCreate, "Media.Electra.Contract.SubtitleDecoderWrapper.CreateNeedsCodecDataWithAKnownFormat",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FElectraSubtitleDecoderWrapperCreate::RunTest(const FString& Parameters)
{
	using namespace UE::ElectraPlayerRuntimeTests::SubtitleDecoderWrapper;
	using namespace Electra;
	FWrapHeapAUMemory Memory;
	{
		FWrapAUOptions NoCodecData;
		NoCodecData.bWithCodecData = false;
		FWrapScopedAU AU;
		WrapMakeAU(AU, Memory, NoCodecData, TArray<uint8>(), 0.0, 1.0);
		TUniquePtr<ISubtitleDecoder> Decoder(ISubtitleDecoder::Create(AU.AU));
		TestFalse(TEXT("No decoder without codec data"), Decoder.IsValid());
	}
	{
		FWrapAUOptions Unknown;
		Unknown.RFC6381 = TEXT("not-a-codec");
		FWrapScopedAU AU;
		WrapMakeAU(AU, Memory, Unknown, TArray<uint8>(), 0.0, 1.0);
		TUniquePtr<ISubtitleDecoder> Decoder(ISubtitleDecoder::Create(AU.AU));
		TestFalse(TEXT("No decoder for an unknown codec"), Decoder.IsValid());
	}
	{
		// A streamed access unit does not use the mime type, only the codec.
		FWrapAUOptions StreamedMimeOnly;
		StreamedMimeOnly.RFC6381 = TEXT("not-a-codec");
		StreamedMimeOnly.MimeType = TEXT("text/vtt");
		FWrapScopedAU AU;
		WrapMakeAU(AU, Memory, StreamedMimeOnly, TArray<uint8>(), 0.0, 1.0);
		TUniquePtr<ISubtitleDecoder> Decoder(ISubtitleDecoder::Create(AU.AU));
		TestFalse(TEXT("Streamed data with an unknown codec gets no decoder even with a known mime type"), Decoder.IsValid());
	}
	{
		// Sideloaded data prefers the mime type.
		FWrapAUOptions Sideloaded;
		Sideloaded.RFC6381 = TEXT("not-a-codec");
		Sideloaded.MimeType = TEXT("text/vtt");
		Sideloaded.bSideloaded = true;
		Sideloaded.DCR.Empty();
		FWrapScopedAU AU;
		WrapMakeAU(AU, Memory, Sideloaded, TArray<uint8>(), 0.0, 1.0);
		TUniquePtr<ISubtitleDecoder> Decoder(ISubtitleDecoder::Create(AU.AU));
		TestTrue(TEXT("Sideloaded data gets a decoder from its mime type"), Decoder.IsValid());
		if (Decoder.IsValid())
		{
			Decoder->Close();
		}
	}
	{
		// Sideloaded data falls back to the codec when the mime type is unknown.
		FWrapAUOptions SideloadedCodec;
		SideloadedCodec.MimeType = TEXT("application/x-unknown");
		SideloadedCodec.bSideloaded = true;
		FWrapScopedAU AU;
		WrapMakeAU(AU, Memory, SideloadedCodec, TArray<uint8>(), 0.0, 1.0);
		TUniquePtr<ISubtitleDecoder> Decoder(ISubtitleDecoder::Create(AU.AU));
		TestTrue(TEXT("Sideloaded data with an unknown mime type gets a decoder from its codec"), Decoder.IsValid());
		if (Decoder.IsValid())
		{
			Decoder->Close();
		}
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraSubtitleDecoderWrapperStreamedCue, "Media.Electra.Contract.SubtitleDecoderWrapper.StreamedCueReachesTheSampleQueue",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FElectraSubtitleDecoderWrapperStreamedCue::RunTest(const FString& Parameters)
{
	using namespace UE::ElectraPlayerRuntimeTests::SubtitleDecoderWrapper;
	using namespace Electra;
	FWrapDecoderRig Rig;
	FWrapAUOptions Options;
	Options.bWithPresentationTimeOffset = true;
	if (!Rig.Create(*this, Options))
	{
		return false;
	}
	TestEqual(TEXT("Open posts no error for a valid sample entry"), Rig.Session.NumErrors, 0);
	TestTrue(TEXT("Streamed WebVTT has no delivery offset"), Rig.Decoder->GetStreamedDeliveryTimeOffset().IsZero());
	Rig.Decoder->Start();
	Rig.Push(Options, WrapWVTTCue(TEXT("Hello \u00e9t\u00e9")), 10.0, 2.0);
	TArray<TSharedPtr<IMediaOverlaySample, ESPMode::ThreadSafe>> Got = Rig.TakeAll();
	if (TestEqual(TEXT("One sample per cue"), Got.Num(), 1))
	{
		TestEqual(TEXT("UTF-8 text is converted"), WrapTextOf(Got[0]), FString(TEXT("Hello \u00e9t\u00e9")));
		TestEqual(TEXT("Sample type"), Got[0]->GetType(), EMediaOverlaySampleType::Subtitle);
		TestNearlyEqual(TEXT("Sample time is the access unit PTS"), Got[0]->GetTime().Time.GetTotalSeconds(), 10.0, 1.0e-6);
		TestNearlyEqual(TEXT("Sample duration is the access unit duration"), Got[0]->GetDuration().GetTotalSeconds(), 2.0, 1.0e-6);
	}
	Rig.Decoder->UpdatePlaybackPosition(FTimeValue().SetFromSeconds(11.0), FTimeValue().SetFromSeconds(11.0));
	Rig.Decoder->AUdataPushEOD();
	Rig.Decoder->AUdataClearEOD();
	Rig.Push(Options, WrapWVTTCue(TEXT("Second")), 12.0, 1.0);
	TestEqual(TEXT("Second cue is queued"), Rig.Samples->NumSubtitleSamples(), 1);
	Rig.Decoder->AUdataFlushEverything();
	TestEqual(TEXT("Flush removes queued samples"), Rig.Samples->NumSubtitleSamples(), 0);
	Rig.Decoder->Stop();
	Rig.Decoder->Close();
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraSubtitleDecoderWrapperZeroDuration, "Media.Electra.Contract.SubtitleDecoderWrapper.ZeroDurationCueGetsShortDurationEndingAtPTS",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FElectraSubtitleDecoderWrapperZeroDuration::RunTest(const FString& Parameters)
{
	using namespace UE::ElectraPlayerRuntimeTests::SubtitleDecoderWrapper;
	using namespace Electra;
	FWrapDecoderRig Rig;
	FWrapAUOptions Options;
	if (!Rig.Create(*this, Options))
	{
		return false;
	}
	Rig.Decoder->Start();
	Rig.Push(Options, WrapWVTTCue(TEXT("Clear")), 5.0, 0.0);
	TArray<TSharedPtr<IMediaOverlaySample, ESPMode::ThreadSafe>> Got = Rig.TakeAll();
	if (TestEqual(TEXT("Zero duration cue is still delivered"), Got.Num(), 1))
	{
		TestEqual(TEXT("Duration is 10 microseconds"), Got[0]->GetDuration().GetTicks(), FTimespan::FromMicroseconds(10.0).GetTicks());
		TestEqual(TEXT("Start is moved down by the same 10 microseconds"), Got[0]->GetTime().Time.GetTicks(), (FTimespan::FromSeconds(5.0) - FTimespan::FromMicroseconds(10.0)).GetTicks());
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraSubtitleDecoderWrapperBadCSD, "Media.Electra.Contract.SubtitleDecoderWrapper.InvalidCodecSetupDataPostsError",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FElectraSubtitleDecoderWrapperBadCSD::RunTest(const FString& Parameters)
{
	using namespace UE::ElectraPlayerRuntimeTests::SubtitleDecoderWrapper;
	using namespace Electra;
	FWrapDecoderRig Rig;
	FWrapAUOptions Options;
	// A sample entry without the required vttC box.
	AddExpectedError(TEXT("Bad WVTT configuration box"), EAutomationExpectedErrorFlags::Contains, 1);
	Options.DCR = TArray<uint8>({ 0, 0, 0, 0, 0, 0, 0, 1 });
	Options.DCR.Append(WrapBox("vlab", WrapUtf8(TEXT("en"))));
	if (!Rig.Create(*this, Options))
	{
		return false;
	}
	TestEqual(TEXT("Open posts one error"), Rig.Session.NumErrors, 1);
	TestTrue(TEXT("Error names the failed initialization"), Rig.Session.LastError.Contains(TEXT("failed to initialize with CSD")));
	Rig.Decoder->Start();
	Rig.Push(Options, WrapWVTTCue(TEXT("Lost")), 1.0, 1.0);
	TestEqual(TEXT("A decoder that failed to open does not deliver"), Rig.Samples->NumSubtitleSamples(), 0);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraSubtitleDecoderWrapperTrackChangeSame, "Media.Electra.Contract.SubtitleDecoderWrapper.TrackChangeWithSameConfigurationKeepsDecoding",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FElectraSubtitleDecoderWrapperTrackChangeSame::RunTest(const FString& Parameters)
{
	using namespace UE::ElectraPlayerRuntimeTests::SubtitleDecoderWrapper;
	using namespace Electra;
	FWrapDecoderRig Rig;
	FWrapAUOptions Options;
	if (!Rig.Create(*this, Options))
	{
		return false;
	}
	Rig.Decoder->Start();
	Rig.Push(Options, WrapWVTTCue(TEXT("Before")), 1.0, 1.0);
	TestEqual(TEXT("Cue before the change is queued"), Rig.Samples->NumSubtitleSamples(), 1);
	FWrapAUOptions Change = Options;
	Change.bTrackChange = true;
	Rig.Push(Change, WrapWVTTCue(TEXT("After")), 2.0, 1.0);
	TArray<TSharedPtr<IMediaOverlaySample, ESPMode::ThreadSafe>> Got = Rig.TakeAll();
	if (TestEqual(TEXT("Track change flushes old samples and the decoder keeps running"), Got.Num(), 1))
	{
		TestEqual(TEXT("Only the cue after the change is left"), WrapTextOf(Got[0]), FString(TEXT("After")));
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraSubtitleDecoderWrapperTrackChangeNew, "Media.Electra.Contract.SubtitleDecoderWrapper.TrackChangeToOtherTrackRecreatesDecoder",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FElectraSubtitleDecoderWrapperTrackChangeNew::RunTest(const FString& Parameters)
{
	using namespace UE::ElectraPlayerRuntimeTests::SubtitleDecoderWrapper;
	using namespace Electra;
	FWrapDecoderRig Rig;
	FWrapAUOptions Options;
	if (!Rig.Create(*this, Options))
	{
		return false;
	}
	Rig.Decoder->Start();
	Rig.Push(Options, WrapWVTTCue(TEXT("Old track")), 1.0, 1.0);
	// A different adaptation set with a sideloaded WebVTT document: the decoder is closed and created again from the mime type.
	FWrapAUOptions Other;
	Other.RFC6381 = TEXT("not-a-codec");
	Other.MimeType = TEXT("text/vtt");
	Other.SourceID = TEXT("p0.as1");
	Other.bSideloaded = true;
	Other.bTrackChange = true;
	Other.DCR.Empty();
	Rig.Push(Other, WrapUtf8(TEXT("WEBVTT\n\n00:00:04.000 --> 00:00:05.000\nNew track\n\n00:00:10.000 --> 00:00:11.000\nLater\n")), 0.0, -1.0);
	TestEqual(TEXT("Samples of the old track are flushed"), Rig.Samples->NumSubtitleSamples(), 0);
	TestEqual(TEXT("The new decoder opens without error"), Rig.Session.NumErrors, 0);
	Rig.Decoder->UpdatePlaybackPosition(FTimeValue().SetFromSeconds(4.5), FTimeValue().SetFromSeconds(4.5));
	TArray<TSharedPtr<IMediaOverlaySample, ESPMode::ThreadSafe>> Got = Rig.TakeAll();
	if (TestEqual(TEXT("The new decoder is started and delivers into the same queue"), Got.Num(), 1))
	{
		TestEqual(TEXT("Cue of the new track"), WrapTextOf(Got[0]), FString(TEXT("New track")));
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraSubtitleDecoderWrapperTrackChangeUnsupported, "Media.Electra.Contract.SubtitleDecoderWrapper.TrackChangeToUnknownCodecStopsDelivery",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FElectraSubtitleDecoderWrapperTrackChangeUnsupported::RunTest(const FString& Parameters)
{
	using namespace UE::ElectraPlayerRuntimeTests::SubtitleDecoderWrapper;
	using namespace Electra;
	FWrapDecoderRig Rig;
	FWrapAUOptions Options;
	if (!Rig.Create(*this, Options))
	{
		return false;
	}
	Rig.Decoder->Start();
	{
		// A track change without codec data cannot be judged and its access unit is dropped.
		FWrapAUOptions NoCodecData = Options;
		NoCodecData.bWithCodecData = false;
		NoCodecData.bTrackChange = true;
		Rig.Push(NoCodecData, WrapWVTTCue(TEXT("Dropped")), 1.0, 1.0);
		TestEqual(TEXT("Access unit of a track change without codec data is dropped"), Rig.Samples->NumSubtitleSamples(), 0);
		Rig.Decoder->Start();
		Rig.Push(Options, WrapWVTTCue(TEXT("Kept")), 2.0, 1.0);
		TestEqual(TEXT("The decoder stays usable after a dropped track change"), Rig.Samples->NumSubtitleSamples(), 1);
		Rig.TakeAll();
	}
	FWrapAUOptions Unknown = Options;
	Unknown.RFC6381 = TEXT("not-a-codec");
	Unknown.SourceID = TEXT("p0.as2");
	Unknown.bTrackChange = true;
	Rig.Push(Unknown, WrapWVTTCue(TEXT("Unknown")), 3.0, 1.0);
	TestEqual(TEXT("Access unit of an unsupported track is dropped"), Rig.Samples->NumSubtitleSamples(), 0);
	Rig.Push(Options, WrapWVTTCue(TEXT("Ignored")), 4.0, 1.0);
	TestEqual(TEXT("Without a plugin decoder nothing is delivered any more"), Rig.Samples->NumSubtitleSamples(), 0);
	// Every control call is safe without a plugin decoder.
	Rig.Decoder->Start();
	Rig.Decoder->UpdatePlaybackPosition(FTimeValue().SetFromSeconds(5.0), FTimeValue().SetFromSeconds(5.0));
	Rig.Decoder->AUdataPushEOD();
	Rig.Decoder->AUdataClearEOD();
	Rig.Decoder->AUdataFlushEverything();
	Rig.Decoder->Stop();
	TestEqual(TEXT("No error is posted for an unsupported track change"), Rig.Session.NumErrors, 0);
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
