// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "CoreMinimal.h"
#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS && defined(ELECTRA_DECODERS_ENABLE_DX)

#include "DX/AudioDecoderAAC_DX.h"
#include "DX/DecoderErrors_DX.h"
#include "IElectraDecoder.h"
#include "IElectraDecoderOutputAudio.h"
#include COMPILED_PLATFORM_HEADER(PlatformHeaders_Audio_DX.h)

/*
	Contract tests for the Media Foundation AAC decoder wrapper (IElectraAudioDecoderAAC_DX).
	The fixtures are hand-made raw AAC-LC access units (ISO/IEC 14496-3) that code digital silence:
	one SCE (mono) or one CPE without common window (stereo), each channel with max_sfb = 0 and no
	tools, followed by the END element. The Microsoft AAC decoder transform is a software decoder,
	no GPU or display is used. The platform module only starts Media Foundation when a real RHI is
	present, so the tests start (and stop) Media Foundation themselves.
*/
namespace ElectraAacDecoderDXTests
{
	constexpr EAutomationTestFlags TestFlags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

	// AudioSpecificConfig: AAC-LC, 48000 Hz, channel configuration 1.
	const uint8 AscLcMono48k[] = { 0x11, 0x88 };
	// AudioSpecificConfig: AAC-LC, 44100 Hz, channel configuration 2.
	const uint8 AscLcStereo44k[] = { 0x12, 0x10 };
	// AudioSpecificConfig: AAC Main (object type 1), 44100 Hz, stereo. Not supported by the Media Foundation AAC decoder.
	const uint8 AscMainStereo44k[] = { 0x0a, 0x10 };
	// raw_data_block: SCE(global_gain 140, max_sfb 0), END.
	const uint8 SilentMonoFrame[] = { 0x01, 0x18, 0x00, 0x07 };
	// raw_data_block: CPE(common_window 0, two ICS with global_gain 140, max_sfb 0), END.
	const uint8 SilentStereoFrame[] = { 0x20, 0x8c, 0x00, 0x02, 0x30, 0x00, 0x0e };

	constexpr int64 FrameTicks48k = (1024LL * ETimespan::TicksPerSecond) / 48000;
	constexpr int64 FrameTicks44k = (1024LL * ETimespan::TicksPerSecond) / 44100;

	/** Starts COM and Media Foundation for the scope (both are reference counted by the OS). */
	struct FScopedMediaFoundation
	{
		FScopedMediaFoundation()
		{
			bCOM = FPlatformMisc::CoInitialize();
			bMF = SUCCEEDED(MFStartup(MF_VERSION, MFSTARTUP_LITE));
		}
		~FScopedMediaFoundation()
		{
			if (bMF)
			{
				MFShutdown();
			}
			if (bCOM)
			{
				FPlatformMisc::CoUninitialize();
			}
		}
		bool bCOM = false;
		bool bMF = false;
	};

	struct FDecodedFrame
	{
		FTimespan PTS;
		uint64 UserValue = 0;
		int32 NumChannels = 0;
		int32 SampleRate = 0;
		int32 NumFrames = 0;
		float MaxAbsSample = 0.0f;
		TArray<IElectraDecoderAudioOutput::EChannelPosition> Positions;
		bool bFormatOk = false;
	};

	TMap<FString, FVariant> MakeCsdOptions(const uint8* InCsd, int32 InSize)
	{
		TMap<FString, FVariant> Options;
		Options.Add(TEXT("csd"), FVariant(TArray<uint8>(InCsd, InSize)));
		return Options;
	}

	TSharedPtr<IElectraDecoder, ESPMode::ThreadSafe> CreateDecoder(const uint8* InCsd, int32 InSize)
	{
		Electra::FCodecTypeFormat Format;
		Format.Type = Electra::FCodecTypeFormat::EType::Audio;
		if (InCsd)
		{
			Format.CSD = TArray<uint8>(InCsd, InSize);
		}
		return IElectraAudioDecoderAAC_DX::Create(Format, TMap<FString, FVariant>());
	}

	IElectraDecoder::FInputAccessUnit MakeAccessUnit(const uint8* InData, int32 InSize, int64 InPTSTicks, int64 InDurationTicks, uint64 InUserValue)
	{
		IElectraDecoder::FInputAccessUnit AU;
		AU.Data = InData;
		AU.DataSize = InSize;
		AU.PTS = FTimespan(InPTSTicks);
		AU.DTS = AU.PTS;
		AU.Duration = FTimespan(InDurationTicks);
		AU.UserValue = InUserValue;
		AU.Flags = EElectraDecoderFlags::IsSyncSample;
		return AU;
	}

	/** Takes the pending output of the decoder and records its properties and samples. */
	bool TakeOutput(IElectraDecoder& InDecoder, TArray<FDecodedFrame>& OutFrames)
	{
		TSharedPtr<IElectraDecoderOutput, ESPMode::ThreadSafe> Out = InDecoder.GetOutput();
		if (!Out.IsValid() || Out->GetType() != IElectraDecoderOutput::EType::Audio)
		{
			return false;
		}
		const IElectraDecoderAudioOutput* Audio = static_cast<const IElectraDecoderAudioOutput*>(Out.Get());
		FDecodedFrame& Frame = OutFrames.AddDefaulted_GetRef();
		Frame.PTS = Audio->GetPTS();
		Frame.UserValue = Audio->GetUserValue();
		Frame.NumChannels = Audio->GetNumChannels();
		Frame.SampleRate = Audio->GetSampleRate();
		Frame.NumFrames = Audio->GetNumFrames();
		for(int32 Ch=0; Ch<Frame.NumChannels; ++Ch)
		{
			Frame.Positions.Add(Audio->GetChannelPosition(Ch));
		}
		Frame.bFormatOk = Audio->IsInterleaved()
			&& Audio->GetSampleFormat() == IElectraDecoderAudioOutput::ESampleFormat::Float
			&& Audio->GetBytesPerSample() == sizeof(float)
			&& Audio->GetBytesPerFrame() == (int32)sizeof(float) * Frame.NumChannels
			&& Audio->GetChannelPosition(-1) == IElectraDecoderAudioOutput::EChannelPosition::Invalid
			&& Audio->GetChannelPosition(Frame.NumChannels) == IElectraDecoderAudioOutput::EChannelPosition::Invalid
			&& Audio->GetData(Frame.NumChannels) == nullptr
			&& Audio->GetData(-1) == nullptr
			&& Audio->GetData(0) != nullptr;
		const float* Samples = static_cast<const float*>(Audio->GetData(0));
		if (Samples)
		{
			for(int32 i=0, iMax=Frame.NumChannels*Frame.NumFrames; i<iMax; ++i)
			{
				Frame.MaxAbsSample = FMath::Max(Frame.MaxAbsSample, FMath::Abs(Samples[i]));
			}
		}
		return true;
	}

	/** Retrieves all output that is available right now. Returns the status that ended the loop. */
	IElectraDecoder::EOutputStatus CollectOutput(IElectraDecoder& InDecoder, TArray<FDecodedFrame>& OutFrames)
	{
		for(int32 Guard=0; Guard<64; ++Guard)
		{
			IElectraDecoder::EOutputStatus Status = InDecoder.HaveOutput();
			if (Status != IElectraDecoder::EOutputStatus::Available || !TakeOutput(InDecoder, OutFrames))
			{
				return Status;
			}
		}
		return IElectraDecoder::EOutputStatus::Error;
	}

	/** Sends one access unit, retrieving pending output when the decoder asks for it. */
	IElectraDecoder::EDecoderError Feed(IElectraDecoder& InDecoder, const IElectraDecoder::FInputAccessUnit& InAU, const TMap<FString, FVariant>& InOptions, TArray<FDecodedFrame>& OutFrames)
	{
		IElectraDecoder::EDecoderError Result = IElectraDecoder::EDecoderError::Error;
		for(int32 Guard=0; Guard<8; ++Guard)
		{
			Result = InDecoder.DecodeAccessUnit(InAU, InOptions);
			if (Result != IElectraDecoder::EDecoderError::NoBuffer)
			{
				break;
			}
			CollectOutput(InDecoder, OutFrames);
		}
		return Result;
	}

	/** Drains the decoder. Returns true when the decoder reported the end of data. */
	bool Drain(IElectraDecoder& InDecoder, TArray<FDecodedFrame>& OutFrames)
	{
		if (InDecoder.SendEndOfData() != IElectraDecoder::EDecoderError::None)
		{
			return false;
		}
		return CollectOutput(InDecoder, OutFrames) == IElectraDecoder::EOutputStatus::EndOfData;
	}
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraAacDecoderMFDecodeSilentMonoTest, "Media.ElectraCodecs.Contract.AacDecoderMF.DecodeSilentMonoToFloat", ElectraAacDecoderDXTests::TestFlags)
bool FElectraAacDecoderMFDecodeSilentMonoTest::RunTest(const FString& Parameters)
{
	using namespace ElectraAacDecoderDXTests;
	FScopedMediaFoundation MF;
	if (!TestTrue(TEXT("Media Foundation starts"), MF.bMF))
	{
		return false;
	}
	TSharedPtr<IElectraDecoder, ESPMode::ThreadSafe> Decoder = CreateDecoder(AscLcMono48k, sizeof(AscLcMono48k));
	if (!Decoder.IsValid())
	{
		AddError(TEXT("The test setup failed: no decoder"));
		return false;
	}

	constexpr int32 NumInputs = 6;
	TArray<FDecodedFrame> Frames;
	for(int32 i=0; i<NumInputs; ++i)
	{
		const IElectraDecoder::EDecoderError Result = Feed(*Decoder, MakeAccessUnit(SilentMonoFrame, sizeof(SilentMonoFrame), i * FrameTicks48k, FrameTicks48k, 1000 + i), TMap<FString, FVariant>(), Frames);
		TestEqual(FString::Printf(TEXT("Access unit %d is accepted"), i), (int32)Result, (int32)IElectraDecoder::EDecoderError::None);
		CollectOutput(*Decoder, Frames);
	}
	TestTrue(TEXT("Draining ends with EndOfData"), Drain(*Decoder, Frames));
	TestEqual(TEXT("One output per access unit"), Frames.Num(), NumInputs);
	for(int32 i=0; i<Frames.Num(); ++i)
	{
		const FDecodedFrame& F = Frames[i];
		TestEqual(FString::Printf(TEXT("Output %d sample rate"), i), F.SampleRate, 48000);
		TestEqual(FString::Printf(TEXT("Output %d has one AAC frame of samples"), i), F.NumFrames, 1024);
		TestTrue(FString::Printf(TEXT("Output %d has at least one channel"), i), F.NumChannels >= 1);
		TestTrue(FString::Printf(TEXT("Output %d is interleaved float with bounded accessors"), i), F.bFormatOk);
		TestTrue(FString::Printf(TEXT("Output %d is silent"), i), F.MaxAbsSample < 1.0e-3f);
		TestEqual(FString::Printf(TEXT("Output %d carries the PTS of its access unit"), i), F.PTS.GetTicks(), i * FrameTicks48k);
		TestEqual(FString::Printf(TEXT("Output %d carries the user value of its access unit"), i), F.UserValue, (uint64)(1000 + i));
		for(int32 Ch=0; Ch<F.Positions.Num(); ++Ch)
		{
			TestTrue(FString::Printf(TEXT("Output %d channel %d has a speaker position"), i, Ch), F.Positions[Ch] != IElectraDecoderAudioOutput::EChannelPosition::Invalid && F.Positions[Ch] != IElectraDecoderAudioOutput::EChannelPosition::Disabled);
		}
	}

	// After the end of data was delivered the decoder takes new input again.
	TestEqual(TEXT("After draining the decoder needs input"), (int32)Decoder->HaveOutput(), (int32)IElectraDecoder::EOutputStatus::NeedInput);
	TArray<FDecodedFrame> MoreFrames;
	TestEqual(TEXT("Input after draining is accepted"), (int32)Feed(*Decoder, MakeAccessUnit(SilentMonoFrame, sizeof(SilentMonoFrame), 0, FrameTicks48k, 1), TMap<FString, FVariant>(), MoreFrames), (int32)IElectraDecoder::EDecoderError::None);

	// After Close() every decoding and output method fails (IElectraDecoder::Close() contract).
	Decoder->Close();
	TestEqual(TEXT("Close sets the closed error code"), Decoder->GetError().GetCode(), (int32)ERRCODE_INTERNAL_ALREADY_CLOSED);
	TestEqual(TEXT("Decode after Close fails"), (int32)Decoder->DecodeAccessUnit(MakeAccessUnit(SilentMonoFrame, sizeof(SilentMonoFrame), 0, FrameTicks48k, 1), TMap<FString, FVariant>()), (int32)IElectraDecoder::EDecoderError::Error);
	TestEqual(TEXT("HaveOutput after Close fails"), (int32)Decoder->HaveOutput(), (int32)IElectraDecoder::EOutputStatus::Error);
	TestEqual(TEXT("SendEndOfData after Close fails"), (int32)Decoder->SendEndOfData(), (int32)IElectraDecoder::EDecoderError::Error);
	TestEqual(TEXT("Flush after Close fails"), (int32)Decoder->Flush(), (int32)IElectraDecoder::EDecoderError::Error);
	TestFalse(TEXT("ResetToCleanStart after Close fails"), Decoder->ResetToCleanStart());
	Decoder.Reset();
	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraAacDecoderMFCsdValidationTest, "Media.ElectraCodecs.Contract.AacDecoderMF.CsdRequiredAndValidated", ElectraAacDecoderDXTests::TestFlags)
bool FElectraAacDecoderMFCsdValidationTest::RunTest(const FString& Parameters)
{
	using namespace ElectraAacDecoderDXTests;
	FScopedMediaFoundation MF;
	if (!TestTrue(TEXT("Media Foundation starts"), MF.bMF))
	{
		return false;
	}
	TArray<FDecodedFrame> Frames;
	{
		// Without any CSD the decoder can not be configured.
		TSharedPtr<IElectraDecoder, ESPMode::ThreadSafe> Decoder = CreateDecoder(nullptr, 0);
		TestEqual(TEXT("Access unit without CSD is rejected"), (int32)Decoder->DecodeAccessUnit(MakeAccessUnit(SilentMonoFrame, sizeof(SilentMonoFrame), 0, FrameTicks48k, 0), TMap<FString, FVariant>()), (int32)IElectraDecoder::EDecoderError::Error);
		TestEqual(TEXT("No output without CSD"), (int32)Decoder->HaveOutput(), (int32)IElectraDecoder::EOutputStatus::NeedInput);
		Decoder->Close();
	}
	{
		// A configuration the Media Foundation AAC decoder does not support (AAC Main) fails decoder creation
		// with the platform result code, and puts the decoder into the error state.
		TSharedPtr<IElectraDecoder, ESPMode::ThreadSafe> Decoder = CreateDecoder(nullptr, 0);
		TestEqual(TEXT("Access unit with unsupported CSD is rejected"), (int32)Decoder->DecodeAccessUnit(MakeAccessUnit(SilentStereoFrame, sizeof(SilentStereoFrame), 0, FrameTicks44k, 0), MakeCsdOptions(AscMainStereo44k, sizeof(AscMainStereo44k))), (int32)IElectraDecoder::EDecoderError::Error);
		const IElectraDecoder::FError Error = Decoder->GetError();
		TestEqual(TEXT("Error code tells the decoder could not be created"), Error.GetCode(), (int32)ERRCODE_INTERNAL_FAILED_TO_CREATE_DECODER);
		TestNotEqual(TEXT("Error carries the failing HRESULT"), Error.GetSdkCode(), (uint32)0);
		TestFalse(TEXT("Error message is set"), Error.GetMessage().IsEmpty());
		TestEqual(TEXT("Decoder stays in error with a valid CSD"), (int32)Feed(*Decoder, MakeAccessUnit(SilentStereoFrame, sizeof(SilentStereoFrame), 0, FrameTicks44k, 0), MakeCsdOptions(AscLcStereo44k, sizeof(AscLcStereo44k)), Frames), (int32)IElectraDecoder::EDecoderError::Error);
		TestEqual(TEXT("HaveOutput reports the error"), (int32)Decoder->HaveOutput(), (int32)IElectraDecoder::EOutputStatus::Error);
		TestEqual(TEXT("SendEndOfData reports the error"), (int32)Decoder->SendEndOfData(), (int32)IElectraDecoder::EDecoderError::Error);
		TestFalse(TEXT("ResetToCleanStart fails while in error"), Decoder->ResetToCleanStart());
		Decoder->Close();
	}
	TestEqual(TEXT("No output was produced"), Frames.Num(), 0);
	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraAacDecoderMFPendingOutputTest, "Media.ElectraCodecs.Contract.AacDecoderMF.PendingOutputAndDrainState", ElectraAacDecoderDXTests::TestFlags)
bool FElectraAacDecoderMFPendingOutputTest::RunTest(const FString& Parameters)
{
	using namespace ElectraAacDecoderDXTests;
	FScopedMediaFoundation MF;
	if (!TestTrue(TEXT("Media Foundation starts"), MF.bMF))
	{
		return false;
	}
	TSharedPtr<IElectraDecoder, ESPMode::ThreadSafe> Decoder = CreateDecoder(AscLcMono48k, sizeof(AscLcMono48k));
	const TMap<FString, FVariant> NoOptions;
	TArray<FDecodedFrame> Frames;

	// Feed until the decoder holds an output that was not retrieved yet.
	bool bHavePending = false;
	int32 NextAU = 0;
	for(; NextAU<4 && !bHavePending; ++NextAU)
	{
		TestEqual(TEXT("Access unit is accepted"), (int32)Decoder->DecodeAccessUnit(MakeAccessUnit(SilentMonoFrame, sizeof(SilentMonoFrame), NextAU * FrameTicks48k, FrameTicks48k, NextAU), NoOptions), (int32)IElectraDecoder::EDecoderError::None);
		bHavePending = Decoder->HaveOutput() == IElectraDecoder::EOutputStatus::Available;
	}
	if (!TestTrue(TEXT("Decoder produces output within 4 access units"), bHavePending))
	{
		Decoder->Close();
		return false;
	}
	// IElectraDecoder::DecodeAccessUnit() contract: NoBuffer while pending output has not been retrieved.
	const IElectraDecoder::FInputAccessUnit Next = MakeAccessUnit(SilentMonoFrame, sizeof(SilentMonoFrame), NextAU * FrameTicks48k, FrameTicks48k, NextAU);
	TestEqual(TEXT("Input is refused while output is pending"), (int32)Decoder->DecodeAccessUnit(Next, NoOptions), (int32)IElectraDecoder::EDecoderError::NoBuffer);
	TestTrue(TEXT("Pending output can be retrieved"), TakeOutput(*Decoder, Frames));
	TestFalse(TEXT("GetOutput hands out the output only once"), Decoder->GetOutput().IsValid());
	TestEqual(TEXT("Input is accepted after the output was retrieved"), (int32)Feed(*Decoder, Next, NoOptions, Frames), (int32)IElectraDecoder::EDecoderError::None);
	CollectOutput(*Decoder, Frames);

	// While draining no new input is taken and a second end of data is reported as such.
	TestEqual(TEXT("SendEndOfData is accepted"), (int32)Decoder->SendEndOfData(), (int32)IElectraDecoder::EDecoderError::None);
	TestEqual(TEXT("Input during draining returns EndOfData"), (int32)Decoder->DecodeAccessUnit(Next, NoOptions), (int32)IElectraDecoder::EDecoderError::EndOfData);
	TestEqual(TEXT("Second SendEndOfData returns EndOfData"), (int32)Decoder->SendEndOfData(), (int32)IElectraDecoder::EDecoderError::EndOfData);
	TestEqual(TEXT("Draining completes"), (int32)CollectOutput(*Decoder, Frames), (int32)IElectraDecoder::EOutputStatus::EndOfData);
	TestEqual(TEXT("Every access unit produced one output"), Frames.Num(), NextAU + 1);
	for(int32 i=1; i<Frames.Num(); ++i)
	{
		TestTrue(FString::Printf(TEXT("Output %d is in presentation order"), i), Frames[i].PTS > Frames[i - 1].PTS);
	}
	Decoder->Close();
	Decoder.Reset();
	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraAacDecoderMFFlushResetTest, "Media.ElectraCodecs.Contract.AacDecoderMF.FlushAndResetDropPendingOutput", ElectraAacDecoderDXTests::TestFlags)
bool FElectraAacDecoderMFFlushResetTest::RunTest(const FString& Parameters)
{
	using namespace ElectraAacDecoderDXTests;
	FScopedMediaFoundation MF;
	if (!TestTrue(TEXT("Media Foundation starts"), MF.bMF))
	{
		return false;
	}
	TSharedPtr<IElectraDecoder, ESPMode::ThreadSafe> Decoder = CreateDecoder(AscLcMono48k, sizeof(AscLcMono48k));
	const TMap<FString, FVariant> NoOptions;
	const TMap<FString, FVariant> CsdOptions = MakeCsdOptions(AscLcMono48k, sizeof(AscLcMono48k));
	TArray<FDecodedFrame> Frames;

	// Flush on a decoder that has not created its transform yet is a no-op.
	TestEqual(TEXT("Flush before first input succeeds"), (int32)Decoder->Flush(), (int32)IElectraDecoder::EDecoderError::None);

	for(int32 i=0; i<3; ++i)
	{
		Decoder->DecodeAccessUnit(MakeAccessUnit(SilentMonoFrame, sizeof(SilentMonoFrame), i * FrameTicks48k, FrameTicks48k, i), NoOptions);
	}
	TestEqual(TEXT("Output is pending before the flush"), (int32)Decoder->HaveOutput(), (int32)IElectraDecoder::EOutputStatus::Available);
	TestEqual(TEXT("Flush succeeds"), (int32)Decoder->Flush(), (int32)IElectraDecoder::EDecoderError::None);
	TestEqual(TEXT("Flush drops the pending output"), (int32)Decoder->HaveOutput(), (int32)IElectraDecoder::EOutputStatus::NeedInput);

	// New input after the flush yields output with the new timestamps only.
	const int64 RestartTicks = 10 * ETimespan::TicksPerSecond;
	TestEqual(TEXT("Input after flush is accepted"), (int32)Feed(*Decoder, MakeAccessUnit(SilentMonoFrame, sizeof(SilentMonoFrame), RestartTicks, FrameTicks48k, 77), NoOptions, Frames), (int32)IElectraDecoder::EDecoderError::None);
	TestTrue(TEXT("Draining after flush ends with EndOfData"), Drain(*Decoder, Frames));
	if (TestEqual(TEXT("One output after the flush"), Frames.Num(), 1))
	{
		TestEqual(TEXT("Output after flush has the new PTS"), Frames[0].PTS.GetTicks(), RestartTicks);
		TestEqual(TEXT("Output after flush has the new user value"), Frames[0].UserValue, (uint64)77);
	}

	// ResetToCleanStart drops pending output as well and the decoder starts over with a new CSD.
	// The decoder may hold back the first access units after a restart, so feed until output is pending.
	Frames.Reset();
	bool bPendingBeforeReset = false;
	for(int32 i=0; i<4 && !bPendingBeforeReset; ++i)
	{
		Decoder->DecodeAccessUnit(MakeAccessUnit(SilentMonoFrame, sizeof(SilentMonoFrame), i * FrameTicks48k, FrameTicks48k, i), NoOptions);
		bPendingBeforeReset = Decoder->HaveOutput() == IElectraDecoder::EOutputStatus::Available;
	}
	TestTrue(TEXT("Output is pending before the reset"), bPendingBeforeReset);
	TestTrue(TEXT("ResetToCleanStart succeeds"), Decoder->ResetToCleanStart());
	TestEqual(TEXT("Reset drops the pending output"), (int32)Decoder->HaveOutput(), (int32)IElectraDecoder::EOutputStatus::NeedInput);
	TestEqual(TEXT("Input after reset is accepted"), (int32)Feed(*Decoder, MakeAccessUnit(SilentMonoFrame, sizeof(SilentMonoFrame), 5 * FrameTicks48k, FrameTicks48k, 55), CsdOptions, Frames), (int32)IElectraDecoder::EDecoderError::None);
	TestTrue(TEXT("Draining after reset ends with EndOfData"), Drain(*Decoder, Frames));
	if (TestEqual(TEXT("One output after the reset"), Frames.Num(), 1))
	{
		TestEqual(TEXT("Output after reset has its own user value"), Frames[0].UserValue, (uint64)55);
		TestEqual(TEXT("Output after reset is mono 48 kHz"), Frames[0].SampleRate, 48000);
	}
	Decoder->Close();
	Decoder.Reset();
	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraAacDecoderMFInitCsdOnlyTest, "Media.ElectraCodecs.Contract.AacDecoderMF.InitCsdOnlyReconfigures", ElectraAacDecoderDXTests::TestFlags)
bool FElectraAacDecoderMFInitCsdOnlyTest::RunTest(const FString& Parameters)
{
	using namespace ElectraAacDecoderDXTests;
	FScopedMediaFoundation MF;
	if (!TestTrue(TEXT("Media Foundation starts"), MF.bMF))
	{
		return false;
	}
	TSharedPtr<IElectraDecoder, ESPMode::ThreadSafe> Decoder = CreateDecoder(AscLcMono48k, sizeof(AscLcMono48k));
	const TMap<FString, FVariant> NoOptions;
	TArray<FDecodedFrame> MonoFrames;
	TestEqual(TEXT("Mono access unit is accepted"), (int32)Feed(*Decoder, MakeAccessUnit(SilentMonoFrame, sizeof(SilentMonoFrame), 0, FrameTicks48k, 1), NoOptions, MonoFrames), (int32)IElectraDecoder::EDecoderError::None);
	TestTrue(TEXT("Mono stream drains"), Drain(*Decoder, MonoFrames));

	// An access unit flagged InitCSDOnly without payload replaces the configuration.
	IElectraDecoder::FInputAccessUnit CsdOnly;
	CsdOnly.Flags = EElectraDecoderFlags::InitCSDOnly;
	TestEqual(TEXT("CSD-only access unit is accepted"), (int32)Decoder->DecodeAccessUnit(CsdOnly, MakeCsdOptions(AscLcStereo44k, sizeof(AscLcStereo44k))), (int32)IElectraDecoder::EDecoderError::None);
	TestEqual(TEXT("CSD-only access unit produces no output"), (int32)Decoder->HaveOutput(), (int32)IElectraDecoder::EOutputStatus::NeedInput);

	TArray<FDecodedFrame> StereoFrames;
	TestEqual(TEXT("Stereo access unit is accepted"), (int32)Feed(*Decoder, MakeAccessUnit(SilentStereoFrame, sizeof(SilentStereoFrame), 0, FrameTicks44k, 2), NoOptions, StereoFrames), (int32)IElectraDecoder::EDecoderError::None);
	TestTrue(TEXT("Stereo stream drains"), Drain(*Decoder, StereoFrames));

	if (TestEqual(TEXT("One mono output"), MonoFrames.Num(), 1))
	{
		TestEqual(TEXT("Mono output sample rate"), MonoFrames[0].SampleRate, 48000);
	}
	if (TestEqual(TEXT("One stereo output"), StereoFrames.Num(), 1))
	{
		TestEqual(TEXT("Stereo output uses the new sample rate"), StereoFrames[0].SampleRate, 44100);
		TestEqual(TEXT("Stereo output uses the new channel count"), StereoFrames[0].NumChannels, 2);
		TestEqual(TEXT("Stereo output user value"), StereoFrames[0].UserValue, (uint64)2);
	}
	Decoder->Close();
	Decoder.Reset();
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraAacDecoderMFChannelChangeTest, "Media.ElectraCodecs.Contract.AacDecoderMF.BitstreamChannelChangeRenegotiates", ElectraAacDecoderDXTests::TestFlags)
bool FElectraAacDecoderMFChannelChangeTest::RunTest(const FString& Parameters)
{
	using namespace ElectraAacDecoderDXTests;
	FScopedMediaFoundation MF;
	if (!TestTrue(TEXT("Media Foundation starts"), MF.bMF))
	{
		return false;
	}
	// The CSD says mono but the access units carry a channel pair element. The decoder transform signals a
	// stream change and the wrapper must pick the new output type instead of failing.
	TSharedPtr<IElectraDecoder, ESPMode::ThreadSafe> Decoder = CreateDecoder(AscLcMono48k, sizeof(AscLcMono48k));
	TArray<FDecodedFrame> Frames;
	for(int32 i=0; i<3; ++i)
	{
		TestEqual(FString::Printf(TEXT("Access unit %d is accepted"), i), (int32)Feed(*Decoder, MakeAccessUnit(SilentStereoFrame, sizeof(SilentStereoFrame), i * FrameTicks48k, FrameTicks48k, 300 + i), TMap<FString, FVariant>(), Frames), (int32)IElectraDecoder::EDecoderError::None);
		CollectOutput(*Decoder, Frames);
	}
	TestTrue(TEXT("Draining ends with EndOfData"), Drain(*Decoder, Frames));
	TestEqual(TEXT("One output per access unit"), Frames.Num(), 3);
	for(const FDecodedFrame& F : Frames)
	{
		TestEqual(TEXT("Output follows the bitstream channel count"), F.NumChannels, 2);
		TestEqual(TEXT("Output keeps the configured sample rate"), F.SampleRate, 48000);
		TestTrue(TEXT("Output layout is consistent"), F.bFormatOk);
	}
	Decoder->Close();
	Decoder.Reset();
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS && ELECTRA_DECODERS_ENABLE_DX