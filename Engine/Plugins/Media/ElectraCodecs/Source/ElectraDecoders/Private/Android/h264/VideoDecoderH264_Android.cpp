// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "h264/VideoDecoderH264_Android.h"
#include "DecoderErrors_Android.h"
#include "ElectraDecodersUtils.h"
#include "Utils/MPEG/ElectraUtilsMPEGVideo.h"
#include "Utils/MPEG/ElectraBitstreamProcessor_H264.h"
#include "Utils/ElectraCodecFormatUtils.h"

#include "IElectraDecoderFeaturesAndOptions.h"
#include "IElectraDecoderOutputVideo.h"

#include "ElectraDecodersPlatformResources.h"

#include "ElectraDecodersModule.h"
#include "Misc/ScopeExit.h"

#include <atomic>
/*********************************************************************************************************************/

#include "common_video/VideoDecoderCommon_JavaWrapper_Android.h"
#include "AndroidCpuYuvOutput.h"
#include "Utils/MPEG/ElectraUtilsMPEGVideo_H264.h"

/*********************************************************************************************************************/

#include "HAL/IConsoleManager.h"
namespace PlatformElectraDecodersAndroid
{
extern TAutoConsoleVariable<bool> CVarElectraDecoderAndroidRebasePTS;
}

/*********************************************************************************************************************/
#define ENABLE_DETAILED_LOG 0
#if ENABLE_DETAILED_LOG
#define DETAILLOG UE_LOGF
#else
#define DETAILLOG(CategoryName, Verbosity, Format, ...) while(0){}
#endif

#define DESTROY_DECODER_WHEN_FLUSHING 1

/*********************************************************************************************************************/

class FElectraVideoDecoderH264_Android;


class FElectraVideoDecoderOutputH264_Android : public IElectraDecoderVideoOutput
{
public:
	virtual ~FElectraVideoDecoderOutputH264_Android()
	{ }

	FTimespan GetPTS() const override
	{ return PTS; }
	uint64 GetUserValue() const override
	{ return UserValue; }

	EOutputType GetOutputType() const override
	{ return EOutputType::Output; }
	int32 GetWidth() const override
	{ return Width - Crop.Left - Crop.Right; }
	int32 GetHeight() const override
	{ return Height - Crop.Top - Crop.Bottom; }
	int32 GetDecodedWidth() const override
	{ return Width; }
	int32 GetDecodedHeight() const override
	{ return Height; }
	FElectraVideoDecoderOutputCropValues GetCropValues() const override
	{ return Crop; }
	int32 GetAspectRatioW() const override
	{ return AspectW; }
	int32 GetAspectRatioH() const override
	{ return AspectH; }
	int32 GetFrameRateNumerator() const override
	{ return FrameRateN; }
	int32 GetFrameRateDenominator() const override
	{ return FrameRateD; }
	int32 GetNumberOfBits() const override
	{ return NumBits; }
	void GetExtraValues(TMap<FString, FVariant>& OutExtraValues) const override
	{ OutExtraValues = ExtraValues; }
	void* GetPlatformOutputHandle(EElectraDecoderPlatformOutputHandleType InTypeOfHandle) const override
	{
		return InTypeOfHandle == EElectraDecoderPlatformOutputHandleType::CpuYuvOutput && CpuYuvOutput ? const_cast<TSharedPtr<IElectraCpuYuvOutput, ESPMode::ThreadSafe>*>(&CpuYuvOutput) : nullptr;
	}
	IElectraDecoderVideoOutput::EImageCopyResult CopyPlatformImage(IElectraDecoderVideoOutputCopyResources* InCopyResources) const override
	{ return IElectraDecoderVideoOutput::EImageCopyResult::NotSupported; }

public:
	TSharedPtr<IElectraCpuYuvOutput, ESPMode::ThreadSafe> CpuYuvOutput;
	FTimespan PTS;
	uint64 UserValue = 0;

	FElectraVideoDecoderOutputCropValues Crop;
	int32 Width = 0;
	int32 Height = 0;
	int32 Pitch = 0;
	int32 NumBits = 0;
	int32 AspectW = 1;
	int32 AspectH = 1;
	int32 FrameRateN = 0;
	int32 FrameRateD = 0;
	int32 PixelFormat = 0;
	TMap<FString, FVariant> ExtraValues;
};



class FElectraVideoDecoderH264_Android : public IElectraVideoDecoderH264_Android
{
public:
	FElectraVideoDecoderH264_Android(const Electra::FCodecTypeFormat& InCodecFormat, const TMap<FString, FVariant>& InAdditionalOptions);
	virtual ~FElectraVideoDecoderH264_Android();

	IElectraDecoder::EType GetType() const override
	{ return IElectraDecoder::EType::Video; }

	void GetFeatures(TMap<FString, FVariant>& OutFeatures) const override;

	FError GetError() const override;

	void Close() override;
	IElectraDecoder::ECSDCompatibility IsCompatibleWith(const TMap<FString, FVariant>& CSDAndAdditionalOptions) override;
	bool ResetToCleanStart() override;

	EDecoderError DecodeAccessUnit(const FInputAccessUnit& InInputAccessUnit, const TMap<FString, FVariant>& InAdditionalOptions) override;
	EDecoderError SendEndOfData() override;
	EDecoderError Flush() override;
	EOutputStatus HaveOutput() override;
	TSharedPtr<IElectraDecoderOutput, ESPMode::ThreadSafe> GetOutput() override;

	TSharedPtr<IElectraDecoderBitstreamProcessor, ESPMode::ThreadSafe> CreateBitstreamProcessor() override
	{
		TMap<FString, FVariant> DecoderFeatures;
		GetFeatures(DecoderFeatures);
		return FElectraDecoderBitstreamProcessorH264::Create(DecoderFeatures, InitialCodecFormat, InitialCreationOptions);
	}

	void Suspend() override;
	void Resume() override;

private:
	class FSurfaceRequestCallback : public FElectraDecodersPlatformResources::IDecoderResourceInstance::ISurfaceRequestCallback
	{
	public:
		virtual ~FSurfaceRequestCallback()
		{
			if (Surface)
			{
				AndroidJavaEnv::GetJavaEnv()->DeleteGlobalRef(Surface);
			}
		}
		bool HasCompleted() const
		{ return bIsSet; }
		ESurfaceType GetType() const
		{ return SurfaceType; }
		// The caller takes ownership of this global reference.
		jobject TakeSurface()
		{
			jobject Result = Surface;
			Surface = nullptr;
			return Result;
		}
	private:
		void OnNewSurface(ESurfaceType InSurfaceType, jobject InSurface) override
		{
			SurfaceType = InSurfaceType;
			Surface = InSurface;
			FPlatformMisc::MemoryBarrier();
			bIsSet = true;
		}
		ESurfaceType SurfaceType = ESurfaceType::Error;
		jobject Surface = nullptr;
		volatile bool bIsSet = false;
	};

	struct FInitialMaxValues
	{
		int32 Width = 0;
		int32 Height = 0;
		uint32 Profile = 0;
		uint32 Level = 0;
		bool IsSet() const
		{
			return Width && Height && Profile && Level;
		}
	};

	struct FDecoderInput
	{
		FInputAccessUnit AccessUnit;
		TMap<FString, FVariant> AdditionalOptions;
		TSharedPtr<ElectraDecodersUtil::MPEG::H264::FSequenceParameterSet, ESPMode::ThreadSafe> SPS;
		int64 DecoderPTS = -1;
	};

	enum class EDecodeState
	{
		Decoding,
		SendingEOS,
		Draining,
		DrainingOutputs,
		Drained,
		CreatingDecoder
	};

	bool PostError(int32 ApiReturnValue, FString Message, int32 Code);

	TSharedPtr<ElectraDecodersUtil::MPEG::H264::FAVCDecoderConfigurationRecord, ESPMode::ThreadSafe> GetDCRFromOptions(const TMap<FString, FVariant>& InOptions);
	TSharedPtr<ElectraDecodersUtil::MPEG::H264::FSequenceParameterSet, ESPMode::ThreadSafe> GetSPSFromOptions(const TMap<FString, FVariant>& InOptions);

	bool InternalDecoderCreate();
	bool InternalHandleDecoderCreate();
	bool InternalFinishDecoderCreate();
	void InternalDecoderDestroy();
	bool IsDraining() const;
	bool CheckOutputError();
	EOutputStatus FinishDrain();

	enum class EConvertResult
	{
		Success,
		Failure,
		GotEOS
	};
	EConvertResult ConvertDecoderOutput(const IElectraVideoDecoderCommonAndroidJava::FOutputBufferInfo& InInfo);

	IElectraDecoder::FError LastError;
	FInitialMaxValues InitialMaxValues;
	Electra::FCodecTypeFormat InitialCodecFormat;
	TMap<FString, FVariant> InitialCreationOptions;

	FElectraDecodersPlatformResources::IDecoderResourceInstance* ResourceInstance = nullptr;

	TSharedPtr<ElectraDecodersUtil::MPEG::H264::FAVCDecoderConfigurationRecord, ESPMode::ThreadSafe> ConfigRecord;
	TSharedPtr<ElectraDecodersUtil::MPEG::H264::FSequenceParameterSet, ESPMode::ThreadSafe> CurrentSPS;
	TSharedPtr<FElectraVideoDecoderOutputH264_Android, ESPMode::ThreadSafe> CurrentOutput;
	TArray<TSharedPtr<FDecoderInput>> InDecoderInput;

	TSharedPtr<IElectraVideoDecoderCommonAndroidJava, ESPMode::ThreadSafe> DecoderInstance;
	IElectraVideoDecoderCommonAndroidJava::FDecoderInformation DecoderInfo;
	EDecodeState DecodeState = EDecodeState::Decoding;
	TOptional<int64> DecoderPTSOffset;
	int64 LastPushedPresentationTime = -1;
	bool bCpuYuvOutput = false;
	const TSharedRef<FElectraCpuYuvGeneration, ESPMode::ThreadSafe> CpuYuvGeneration = MakeShared<FElectraCpuYuvGeneration, ESPMode::ThreadSafe>();
	uint64 CpuYuvGenerationValue = 0;
	bool bNewDecoderRequired = false;
	volatile uint32 DecoderCreatedAtResumeCount = 0;
	std::atomic<uint32> CurrentResumeCount;
	bool bTriggerReplay = false;

	TSharedPtr<FSurfaceRequestCallback, ESPMode::ThreadSafe> CurrentSurfaceRequest;
	uint32 NativeDecoderID = 0;

	static std::atomic<uint32> NextNativeDecoderID;
};
std::atomic<uint32>  FElectraVideoDecoderH264_Android::NextNativeDecoderID { 0 };


void IElectraVideoDecoderH264_Android::GetConfigurationOptions(TMap<FString, FVariant>& OutOptions)
{
	OutOptions.Emplace(IElectraDecoderFeature::MinimumNumberOfOutputFrames, FVariant((int32)8));
	OutOptions.Emplace(IElectraDecoderFeature::IsAdaptive, FVariant(false));
	OutOptions.Emplace(IElectraDecoderFeature::NeedReplayDataOnDecoderLoss, FVariant(true));
	OutOptions.Emplace(IElectraDecoderFeature::MustBeSuspendedInBackground, FVariant(true));
	OutOptions.Emplace(IElectraDecoderFeature::SupportsDroppingOutput, FVariant(true));
}

TSharedPtr<IElectraDecoder, ESPMode::ThreadSafe> IElectraVideoDecoderH264_Android::Create(const Electra::FCodecTypeFormat& InCodecFormat, const TMap<FString, FVariant>& InAdditionalOptions)
{
	TSharedPtr<FElectraVideoDecoderH264_Android, ESPMode::ThreadSafe> New = MakeShared<FElectraVideoDecoderH264_Android>(InCodecFormat, InAdditionalOptions);
	return New;
}


FElectraVideoDecoderH264_Android::FElectraVideoDecoderH264_Android(const Electra::FCodecTypeFormat& InCodecFormat, const TMap<FString, FVariant>& InAdditionalOptions)
	: InitialCodecFormat(InCodecFormat)
	, InitialCreationOptions(InAdditionalOptions)
{
	ResourceInstance = FElectraDecodersPlatformResources::CreateResourceInstance(ElectraDecodersUtil::GetVariantValueSafeI64(InitialCreationOptions, FElectraDecodersPlatformResources::OptionKeyOutputTexturePoolID().ToString(), 0));

	NativeDecoderID = ++NextNativeDecoderID;
	DecoderCreatedAtResumeCount = 0;
	CurrentResumeCount = 0;

	// Get the maximum values if provided.
	InitialMaxValues.Width = (int32) Align(ElectraDecodersUtil::GetVariantValueSafeI64(InitialCreationOptions, TEXT("max_width"), 0), 16);
	InitialMaxValues.Height = (int32) Align(ElectraDecodersUtil::GetVariantValueSafeI64(InitialCreationOptions, TEXT("max_height"), 0), 16);
	const FVariant* Var = InitialCreationOptions.Find(TEXT("max_codecprofile"));
	if (Var && Var->GetType() == EVariantTypes::String)
	{
		Electra::FCodecTypeFormat ctf;
		ctf.RFC6381 = Var->GetValue<FString>();
		if (FElectraCodecFormatUtilsModularFeature::SetupCodecTypeFormat(ctf))
		{
			const Electra::FCodecTypeFormat::FVideo& vid = ctf.Properties.Get<Electra::FCodecTypeFormat::FVideo>();
			InitialMaxValues.Profile = vid.Profile.Profile;
			InitialMaxValues.Level = vid.Profile.Level;
		}
	}
}


FElectraVideoDecoderH264_Android::~FElectraVideoDecoderH264_Android()
{
	// Close() must have been called already!
	check(LastError.Code == ERRCODE_INTERNAL_ALREADY_CLOSED);
	// We do it nonetheless...
	Close();

	FElectraDecodersPlatformResources::ReleaseResourceInstance(ResourceInstance);
}


TSharedPtr<ElectraDecodersUtil::MPEG::H264::FAVCDecoderConfigurationRecord, ESPMode::ThreadSafe> FElectraVideoDecoderH264_Android::GetDCRFromOptions(const TMap<FString, FVariant>& InOptions)
{
	TArray<uint8> SidebandData = ElectraDecodersUtil::GetVariantValueUInt8Array(InOptions, TEXT("dcr"));
	if (SidebandData.Num())
	{
		TSharedPtr<ElectraDecodersUtil::MPEG::H264::FAVCDecoderConfigurationRecord, ESPMode::ThreadSafe> NewConfigRecord;
		NewConfigRecord = MakeShared<ElectraDecodersUtil::MPEG::H264::FAVCDecoderConfigurationRecord, ESPMode::ThreadSafe>();
		if (NewConfigRecord->Parse(SidebandData))
		{
			return NewConfigRecord;
		}
		else
		{
			LastError.Code = ERRCODE_INTERNAL_FAILED_TO_PARSE_CSD;
			LastError.Message = TEXT("Failed to parse codec specific data");
		}
	}
	return nullptr;
}

TSharedPtr<ElectraDecodersUtil::MPEG::H264::FSequenceParameterSet, ESPMode::ThreadSafe> FElectraVideoDecoderH264_Android::GetSPSFromOptions(const TMap<FString, FVariant>& InOptions)
{
	TArray<uint8> SidebandData = ElectraDecodersUtil::GetVariantValueUInt8Array(InOptions, TEXT("csd"));
	if (SidebandData.Num())
	{
		TArray<ElectraDecodersUtil::MPEG::H264::FNaluInfo> NALUs;
		ElectraDecodersUtil::MPEG::H264::ParseBitstreamForNALUs(NALUs, SidebandData.GetData(), SidebandData.Num());
		for(int32 i=0; i<NALUs.Num(); ++i)
		{
			if (NALUs[i].Type == 7)
			{
				TSharedPtr<ElectraDecodersUtil::MPEG::H264::FSequenceParameterSet, ESPMode::ThreadSafe> NewSPS = MakeShared<ElectraDecodersUtil::MPEG::H264::FSequenceParameterSet, ESPMode::ThreadSafe>();
				if (ElectraDecodersUtil::MPEG::H264::ParseSequenceParameterSet(*NewSPS, ElectraDecodersUtil::AdvancePointer(SidebandData.GetData(), NALUs[i].Offset + NALUs[i].UnitLength), NALUs[i].Size))
				{
					return NewSPS;
				}
				else
				{
					break;
				}
			}
		}
		LastError.Code = ERRCODE_INTERNAL_FAILED_TO_PARSE_CSD;
		LastError.Message = TEXT("Failed to parse codec specific data");
	}
	return nullptr;
}


void FElectraVideoDecoderH264_Android::GetFeatures(TMap<FString, FVariant>& OutFeatures) const
{
	GetConfigurationOptions(OutFeatures);
	OutFeatures.Emplace(IElectraDecoderFeature::MustBeSuspendedInBackground, FVariant(true));
}


IElectraDecoder::FError FElectraVideoDecoderH264_Android::GetError() const
{
	return LastError;
}


void FElectraVideoDecoderH264_Android::Close()
{
	// The destructor calls Close() again; a second reset would invalidate drained CPU YUV samples.
	if (LastError.Code == ERRCODE_INTERNAL_ALREADY_CLOSED)
	{
		return;
	}
	ResetToCleanStart();
	// Set the error state that all subsequent calls will fail.
	PostError(0, TEXT("Already closed"), ERRCODE_INTERNAL_ALREADY_CLOSED);
}


IElectraDecoder::ECSDCompatibility FElectraVideoDecoderH264_Android::IsCompatibleWith(const TMap<FString, FVariant>& CSDAndAdditionalOptions)
{
	// When we have no decoder yet then we are compatible because we will be creating a decoder when needed.
	if (!DecoderInstance.IsValid())
	{
		return IElectraDecoder::ECSDCompatibility::Compatible;
	}

	TSharedPtr<ElectraDecodersUtil::MPEG::H264::FSequenceParameterSet, ESPMode::ThreadSafe> NewSPS = GetSPSFromOptions(CSDAndAdditionalOptions);
	if (!NewSPS.IsValid())
	{
		UE_LOGF(LogElectraDecoders, Warning, "No CSD provided to IsCompatibleWith(), returning to drain and reset.");
		return IElectraDecoder::ECSDCompatibility::DrainAndReset;
	}

	return DecoderInfo.bIsAdaptive ? IElectraDecoder::ECSDCompatibility::Compatible : IElectraDecoder::ECSDCompatibility::DrainAndReset;
}

bool FElectraVideoDecoderH264_Android::ResetToCleanStart()
{
	DETAILLOG(LogElectraDecoders, Log, "VideoDecoderH264::ResetToCleanStart()");
	// CSD changes call ResetToCleanStart after draining. Preserve uploaded samples awaiting presentation.
	if (DecodeState != EDecodeState::Drained)
	{
		++CpuYuvGeneration->Value;
	}
	InternalDecoderDestroy();

	ConfigRecord.Reset();
	CurrentSPS.Reset();
	CurrentOutput.Reset();
	InDecoderInput.Empty();
	DecodeState = EDecodeState::Decoding;
	DecoderPTSOffset.Reset();
	LastPushedPresentationTime = -1;

	return !LastError.IsSet();
}


IElectraDecoder::EDecoderError FElectraVideoDecoderH264_Android::DecodeAccessUnit(const FInputAccessUnit& InInputAccessUnit, const TMap<FString, FVariant>& InAdditionalOptions)
{
	CheckOutputError();
	// If already in error do nothing!
	if (LastError.IsSet())
	{
		return IElectraDecoder::EDecoderError::Error;
	}

	// Can not feed new input until draining has finished.
	if (IsDraining())
	{
		return IElectraDecoder::EDecoderError::EndOfData;
	}

	// CSD only buffer is not handled at the moment.
	check((InInputAccessUnit.Flags & EElectraDecoderFlags::InitCSDOnly) == EElectraDecoderFlags::None);

	// If this is discardable and won't be output we do not need to handle it at all.
	if ((InInputAccessUnit.Flags & (EElectraDecoderFlags::DoNotOutput | EElectraDecoderFlags::IsDiscardable)) == (EElectraDecoderFlags::DoNotOutput | EElectraDecoderFlags::IsDiscardable))
	{
		return IElectraDecoder::EDecoderError::None;
	}

	// Still creating the decoder?
	if (DecodeState == EDecodeState::CreatingDecoder)
	{
		if (!InternalHandleDecoderCreate())
		{
			return IElectraDecoder::EDecoderError::Error;
		}
		else if (DecodeState == EDecodeState::CreatingDecoder)
		{
			return IElectraDecoder::EDecoderError::NoBuffer;
		}
	}

	// Need a valid CSD to create a decoder.
	if (!ConfigRecord.IsValid())
	{
		ConfigRecord = GetDCRFromOptions(InAdditionalOptions);
		if (!ConfigRecord.IsValid())
		{
			return IElectraDecoder::EDecoderError::Error;
		}
	}

	// Resuming after suspending will re-create a decoder by replaying previous data.
	// This may not be necessary on all devices, but is a safe catch-all.
	if (DecoderCreatedAtResumeCount != CurrentResumeCount)
	{
		bTriggerReplay = true;
		CurrentOutput.Reset();
		InDecoderInput.Empty();
		DecoderPTSOffset.Reset();
		LastPushedPresentationTime = -1;
		bNewDecoderRequired = true;
	}

	// Create decoder transform if necessary.
	if (bNewDecoderRequired)
	{
		DETAILLOG(LogElectraDecoders, Log, "VideoDecoderH264::DecodeAccessUnit() - require new decoder, destroying...");
		InternalDecoderDestroy();
	}
	if (!DecoderInstance.IsValid())
	{
		InternalDecoderCreate();
		return InternalHandleDecoderCreate() ? IElectraDecoder::EDecoderError::NoBuffer : IElectraDecoder::EDecoderError::Error;
	}

	if (bTriggerReplay)
	{
		bTriggerReplay = false;
		return IElectraDecoder::EDecoderError::LostDecoder;
	}

	// Decode the data if given.
	if (InInputAccessUnit.Data && InInputAccessUnit.DataSize)
	{
		int32 InputBufferIndex = DecoderInstance->DequeueInputBuffer(0);
		if (InputBufferIndex >= 0)
		{
			// The decoder could have issues when the PTS is large as is common in a Live stream.
			// We rebase it to work around this issue.
			int64 PTSTicks = InInputAccessUnit.PTS.GetTicks();
			if (!DecoderPTSOffset.IsSet())
			{
				DecoderPTSOffset = PlatformElectraDecodersAndroid::CVarElectraDecoderAndroidRebasePTS.GetValueOnAnyThread() ? PTSTicks : 0;
				DETAILLOG(LogElectraDecoders, Log, "VideoDecoderH264::DecodeAccessUnit() - Rebase PTS offset %lld", (long long int)DecoderPTSOffset.GetValue());
			}
			PTSTicks -= DecoderPTSOffset.GetValue();
			// Also the decoder internally truncates nanoseconds to microseconds which it then
			// sticks onto the decoded output, so we cannot use the PTS as a "user value".
			// We truncate the value ourselves to account for this.
			PTSTicks /= 10;		// Convert from HNS to microseconds

			int32 Result = 0;
			// If this is a sync sample we prepend the CSD. While this is not necessary on a running stream we need to have the CSD
			// on the first frame and it is easier to prepend it to all IDR frames when seeking etc.
			if ((InInputAccessUnit.Flags & EElectraDecoderFlags::IsSyncSample) != EElectraDecoderFlags::None)
			{
				CurrentSPS = GetSPSFromOptions(InAdditionalOptions);
				if (!CurrentSPS.IsValid())
				{
					PostError(Result, TEXT("Failed to parse video SPS"), ERRCODE_INTERNAL_FAILED_TO_DECODE_INPUT);
					return IElectraDecoder::EDecoderError::Error;
				}

				TArray<uint8> CSD = ElectraDecodersUtil::GetVariantValueUInt8Array(InAdditionalOptions, TEXT("csd"));
				Result = DecoderInstance->QueueInputBuffer(InputBufferIndex, CSD.GetData(), CSD.Num(), InInputAccessUnit.Data, InInputAccessUnit.DataSize, PTSTicks);
			}
			else
			{
				Result = DecoderInstance->QueueInputBuffer(InputBufferIndex, nullptr, 0, InInputAccessUnit.Data, InInputAccessUnit.DataSize, PTSTicks);
			}
			DETAILLOG(LogElectraDecoders, Log, "VideoDecoderH264::DecodeAccessUnit() - queue input %lld (%lld), 0x%x", (long long int)PTSTicks, (long long int)InInputAccessUnit.PTS.GetTicks(), InInputAccessUnit.Flags);
			if (Result == 0)
			{
				LastPushedPresentationTime = PTSTicks;

				// Add to the list of inputs passed to the decoder.
				TSharedPtr<FDecoderInput> In(new FDecoderInput);
				In->AdditionalOptions = InAdditionalOptions;
				In->AccessUnit = InInputAccessUnit;
				In->SPS = CurrentSPS;
				In->DecoderPTS = PTSTicks;

				// Zero the input pointer and size in the copy. That data is not owned by us and it's best not to have any
				// values here that would lead us to think that we do.
				In->AccessUnit.Data = nullptr;
				In->AccessUnit.DataSize = 0;
				InDecoderInput.Emplace(MoveTemp(In));
				InDecoderInput.Sort([](const TSharedPtr<FDecoderInput>& e1, const TSharedPtr<FDecoderInput>& e2)
				{
					return e1->AccessUnit.PTS < e2->AccessUnit.PTS;
				});

				return IElectraDecoder::EDecoderError::None;
			}
			else
			{
				PostError(Result, TEXT("Failed to decode video decoder input"), ERRCODE_INTERNAL_FAILED_TO_DECODE_INPUT);
				return IElectraDecoder::EDecoderError::Error;
			}
		}
		else if (InputBufferIndex == -1)
		{
			// No available input buffer. Try later.
			return IElectraDecoder::EDecoderError::NoBuffer;
		}
		else
		{
			PostError(InputBufferIndex, TEXT("Failed to get a decoder input buffer"), ERRCODE_INTERNAL_DID_NOT_GET_INPUT_BUFFER);
			return IElectraDecoder::EDecoderError::Error;
		}
	}
	return IElectraDecoder::EDecoderError::None;
}


IElectraDecoder::EDecoderError FElectraVideoDecoderH264_Android::SendEndOfData()
{
	DETAILLOG(LogElectraDecoders, Log, "VideoDecoderH264::SendEndOfData()");
	// If already in error do nothing!
	if (LastError.IsSet())
	{
		return IElectraDecoder::EDecoderError::Error;
	}

	// Already draining?
	if (IsDraining())
	{
		DETAILLOG(LogElectraDecoders, Log, "VideoDecoderH264::SendEndOfData() - already sent");
		return IElectraDecoder::EDecoderError::EndOfData;
	}
	// A completed drain has nothing left to flush.
	if (DecodeState == EDecodeState::Drained)
	{
		return IElectraDecoder::EDecoderError::None;
	}
	// If there is a transform send an end-of-stream and drain message.
	if (DecoderInstance.IsValid())
	{
		DecodeState = EDecodeState::SendingEOS;
	}
	return IElectraDecoder::EDecoderError::None;
}


IElectraDecoder::EDecoderError FElectraVideoDecoderH264_Android::Flush()
{
	++CpuYuvGeneration->Value; // A seek cancels old samples even if the decoder had already drained.
	DETAILLOG(LogElectraDecoders, Log, "VideoDecoderH264::Flush()");
	// If already in error do nothing!
	if (LastError.IsSet())
	{
		return IElectraDecoder::EDecoderError::Error;
	}

#ifdef DESTROY_DECODER_WHEN_FLUSHING
	ResetToCleanStart();

#else
	if (DecoderInstance.IsValid())
	{
		DecoderInstance->Flush();
	}
	CurrentOutput.Reset();
	InDecoderInput.Empty();
	DecoderPTSOffset.Reset();
	LastPushedPresentationTime = -1;
	DecodeState = EDecodeState::Decoding;
#endif
	return IElectraDecoder::EDecoderError::None;
}


IElectraDecoder::EOutputStatus FElectraVideoDecoderH264_Android::HaveOutput()
{
	CheckOutputError();
	// If already in error do nothing!
	if (LastError.IsSet())
	{
		return IElectraDecoder::EOutputStatus::Error;
	}

	if (CurrentOutput.IsValid())
	{
		DETAILLOG(LogElectraDecoders, Log, "VideoDecoderH264::HaveOutput() -> Have");
		return IElectraDecoder::EOutputStatus::Available;
	}

	if (DecodeState == EDecodeState::DrainingOutputs)
	{
		return FinishDrain();
	}

	if (bNewDecoderRequired || !DecoderInstance.IsValid())
	{
		DETAILLOG(LogElectraDecoders, Log, "VideoDecoderH264::HaveOutput() no / need new decoder");
		return IElectraDecoder::EOutputStatus::NeedInput;
	}

	// Are we to drain the decoder?
	// We need an available input buffer to do this so we put it here where pulling output is sure to free
	// up an input buffer eventually.
	if (DecodeState == EDecodeState::SendingEOS)
	{
		int32 Result = -1;
		int32 InputBufferIndex = DecoderInstance->DequeueInputBuffer(0);
		DETAILLOG(LogElectraDecoders, Log, "VideoDecoderH264::HaveOutput() Sending EOS");
		if (InputBufferIndex >= 0)
		{
			Result = DecoderInstance->QueueEOSInputBuffer(InputBufferIndex, LastPushedPresentationTime);
			if (Result == 0)
			{
				DecodeState = EDecodeState::Draining;
			}
			else
			{
				PostError(Result, TEXT("Failed to submit decoder EOS input buffer"), ERRCODE_INTERNAL_FAILED_TO_HANDLE_OUTPUT);
				return IElectraDecoder::EOutputStatus::Error;
			}
		}
		else if (InputBufferIndex == -1)
		{
			// No available input buffer. Try later.
		}
		else
		{
			PostError(InputBufferIndex, TEXT("Failed to get a decoder input buffer for EOS"), ERRCODE_INTERNAL_FAILED_TO_HANDLE_OUTPUT);
			return IElectraDecoder::EOutputStatus::Error;
		}
	}

	// Check if there is available output from the decoder.
	while(1)
	{
		IElectraVideoDecoderCommonAndroidJava::FOutputBufferInfo OutputBufferInfo;
		int32 Result = DecoderInstance->DequeueOutputBuffer(OutputBufferInfo, 0);
		if (Result != 0)
		{
			PostError(Result, TEXT("Failed to get decoder output buffer"), ERRCODE_INTERNAL_DID_NOT_GET_OUTPUT_BUFFER);
			return IElectraDecoder::EOutputStatus::Error;
		}

		// Valid output buffer?
		if (OutputBufferInfo.BufferIndex >= 0)
		{
			// Is this a pure EOS buffer with no decoded data?
			if (OutputBufferInfo.bIsEOS && OutputBufferInfo.Size == 0)
			{
				DETAILLOG(LogElectraDecoders, Log, "VideoDecoderH264::HaveOutput() got EOS, %d still in?", InDecoderInput.Num());
				// We have to release that buffer even if it's empty.
				Result = DecoderInstance->ReleaseOutputBuffer(OutputBufferInfo.BufferIndex, OutputBufferInfo.ValidCount, false, -1);

				if (bCpuYuvOutput && Result != 0)
				{
					PostError(Result, TEXT("CPU YUV: failed to release empty EOS output"), ERRCODE_INTERNAL_FAILED_TO_HANDLE_OUTPUT);
					return EOutputStatus::Error;
				}
				// Did we ask for an EOS?
				if (IsDraining())
				{
					DecodeState = EDecodeState::DrainingOutputs;
					return FinishDrain();
				}
				// On some Android versions there could be such empty buffers without us having requested an EOS.
				else
				{
					DETAILLOG(LogElectraDecoders, Log, "  -> UNEXPECTED, continuing!");
					continue;
				}
			}
			// If a configuration buffer is returned to us we ignore it. This serves no purpose.
			if (OutputBufferInfo.bIsConfig)
			{
				Result = DecoderInstance->ReleaseOutputBuffer(OutputBufferInfo.BufferIndex, OutputBufferInfo.ValidCount, false, -1);
				if (bCpuYuvOutput && Result != 0)
				{
					PostError(Result, TEXT("CPU YUV: failed to release configuration output"), ERRCODE_INTERNAL_FAILED_TO_HANDLE_OUTPUT);
					return EOutputStatus::Error;
				}
				continue;
			}

			EConvertResult CnvRes = ConvertDecoderOutput(OutputBufferInfo);
			if (LastError.IsSet())
			{
				return EOutputStatus::Error;
			}
			if (CnvRes == EConvertResult::Success)
			{
				// Was there the EOS flag set and did we request it?
				if (OutputBufferInfo.bIsEOS && IsDraining())
				{
					DecodeState = EDecodeState::DrainingOutputs;
					if (bCpuYuvOutput)
					{
						// Publish a nonempty final frame before reporting EOS. Keep the codec alive until copies finish.
						return CurrentOutput ? EOutputStatus::Available : FinishDrain();
					}
					// This should not happen. But assuming that it does then return EOS instead.
					CurrentOutput.Reset();
					return FinishDrain();
				}
				if (bCpuYuvOutput && !CurrentOutput)
				{
					continue;
				}
				return IElectraDecoder::EOutputStatus::Available;
			}
			else
			{
				return IElectraDecoder::EOutputStatus::Error;
			}
		}
		else if (OutputBufferInfo.BufferIndex == IElectraVideoDecoderCommonAndroidJava::FOutputBufferInfo::EBufferIndexValues::MediaCodec_INFO_TRY_AGAIN_LATER)
		{
			if (IsDraining())
			{
				DETAILLOG(LogElectraDecoders, Log, "VideoDecoderH264::HaveOutput() - DRAINING - TRY AGAIN LATER!?!");
				return IElectraDecoder::EOutputStatus::TryAgainLater;
			}
			DETAILLOG(LogElectraDecoders, Log, "VideoDecoderH264::HaveOutput() - TRY AGAIN LATER!?!");
			return IElectraDecoder::EOutputStatus::NeedInput;
		}
		else if (OutputBufferInfo.BufferIndex == IElectraVideoDecoderCommonAndroidJava::FOutputBufferInfo::EBufferIndexValues::MediaCodec_INFO_OUTPUT_FORMAT_CHANGED)
		{
			// Not needed.
		}
		else if (OutputBufferInfo.BufferIndex == IElectraVideoDecoderCommonAndroidJava::FOutputBufferInfo::EBufferIndexValues::MediaCodec_INFO_OUTPUT_BUFFERS_CHANGED)
		{
			// No-op as this is the Result of a deprecated API we are not using.
		}
		else
		{
			PostError(Result, TEXT("Unhandled output buffer index value"), ERRCODE_INTERNAL_UNEXPECTED_PROBLEM);
			return IElectraDecoder::EOutputStatus::Error;
		}
	}
	check(!"should never get here!");
	return IElectraDecoder::EOutputStatus::Error;
}


TSharedPtr<IElectraDecoderOutput, ESPMode::ThreadSafe> FElectraVideoDecoderH264_Android::GetOutput()
{
	TSharedPtr<IElectraDecoderOutput, ESPMode::ThreadSafe> Out = CurrentOutput;
	CurrentOutput.Reset();
	return Out;
}


void FElectraVideoDecoderH264_Android::Suspend()
{
	DETAILLOG(LogElectraDecoders, Log, "VideoDecoderH264::Suspend()");
}


void FElectraVideoDecoderH264_Android::Resume()
{
	DETAILLOG(LogElectraDecoders, Log, "VideoDecoderH264::Resume()");
	++CpuYuvGeneration->Value;
	// Increment the resume counter to re-create the decoder.
	++CurrentResumeCount;
}


bool FElectraVideoDecoderH264_Android::CheckOutputError()
{
	if (!LastError.IsSet() && bCpuYuvOutput && DecoderInstance)
	{
		FString Error = DecoderInstance->GetOutputError();
		if (!Error.IsEmpty())
		{
			return PostError(0, MoveTemp(Error), ERRCODE_INTERNAL_FAILED_TO_CONVERT_OUTPUT_SAMPLE);
		}
	}
	return !LastError.IsSet();
}

IElectraDecoder::EOutputStatus FElectraVideoDecoderH264_Android::FinishDrain()
{
	if (!CheckOutputError())
	{
		return EOutputStatus::Error;
	}
	if (bCpuYuvOutput && DecoderInstance && DecoderInstance->HasPendingOutputBuffers())
	{
		return EOutputStatus::TryAgainLater;
	}
	// A final copy may have failed while checking pending work.
	if (!CheckOutputError())
	{
		return EOutputStatus::Error;
	}
	DecodeState = EDecodeState::Drained;
	InDecoderInput.Empty();
	// MediaCodec needs a flush or replacement before accepting input after EOS.
	bNewDecoderRequired = true;
	return EOutputStatus::EndOfData;
}

bool FElectraVideoDecoderH264_Android::PostError(int32 ApiReturnValue, FString Message, int32 Code)
{
	// Once per decoder instance; the player reports the error itself and stops feeding this decoder.
	// Close() posts ALREADY_CLOSED on every healthy decoder, which is not a failure.
	if (bCpuYuvOutput && !LastError.IsSet() && Code != ERRCODE_INTERNAL_ALREADY_CLOSED)
	{
		UE_LOGF(LogElectraDecoders, Error, "CPU YUV decoder failed: %ls", *Message);
	}
	LastError.Code = Code;
	LastError.SdkCode = ApiReturnValue;
	LastError.Message = MoveTemp(Message);
	return false;
}


bool FElectraVideoDecoderH264_Android::InternalDecoderCreate()
{
	bNewDecoderRequired = false;

	CurrentSurfaceRequest.Reset();

	DecodeState = EDecodeState::CreatingDecoder;
	return true;
}


bool FElectraVideoDecoderH264_Android::InternalHandleDecoderCreate()
{
	if (CurrentSurfaceRequest.IsValid())
	{
		// Request complete?
		if (!CurrentSurfaceRequest->HasCompleted())
		{
			// Not yet. Wait until it has.
			return true;
		}
		switch(CurrentSurfaceRequest->GetType())
		{
			//case FSurfaceRequestCallback::ESurfaceType::Error:
			default:
			{
				return PostError(0, TEXT("Failed to create decoder. Failed to obtain a surface to decode onto."), ERRCODE_INTERNAL_COULD_NOT_CREATE_DECODER);
			}
			case FSurfaceRequestCallback::ESurfaceType::NoSurface:
			{
				bCpuYuvOutput = true;
				return InternalFinishDecoderCreate();
			}
			case FSurfaceRequestCallback::ESurfaceType::Surface:
			{
				bCpuYuvOutput = false;
				return InternalFinishDecoderCreate();
			}
		}
	}
	else
	{
		// Create a request to get a surface and request one.
		CurrentSurfaceRequest = MakeShared<FSurfaceRequestCallback, ESPMode::ThreadSafe>();
		ResourceInstance->RequestSurface(CurrentSurfaceRequest);
	}
	return true;
}

bool FElectraVideoDecoderH264_Android::InternalFinishDecoderCreate()
{
	if (!CurrentSurfaceRequest.IsValid())
	{
		return PostError(0, TEXT("Failed to start decoder, surface interface disappeared."), ERRCODE_INTERNAL_COULD_NOT_CREATE_DECODER);
	}

	// Parameter sets may only arrive in-band; CPU YUV output needs them up front to validate the format.
	ElectraDecodersUtil::MPEG::H264::FSequenceParameterSet SPS;
	const bool bHaveParameterSets = ConfigRecord.IsValid() && !ConfigRecord->GetSequenceParameterSets().IsEmpty() && !ConfigRecord->GetPictureParameterSets().IsEmpty()
		&& ElectraDecodersUtil::MPEG::H264::ParseSequenceParameterSet(SPS, ConfigRecord->GetSequenceParameterSets()[0]);
	if (bCpuYuvOutput && !bHaveParameterSets)
	{
		return PostError(0, TEXT("CPU YUV output requires SPS/PPS in the configuration record"), ERRCODE_INTERNAL_COULD_NOT_CREATE_DECODER);
	}
	if (bCpuYuvOutput && (SPS.chroma_format_idc != 1 || SPS.bit_depth_luma_minus8 != 0 || SPS.bit_depth_chroma_minus8 != 0 ||
		SPS.transfer_characteristics == 16 || SPS.transfer_characteristics == 18))
	{
		return PostError(0, TEXT("CPU YUV output supports only unprotected 8-bit H.264 4:2:0 SDR"), ERRCODE_INTERNAL_COULD_NOT_CREATE_DECODER);
	}

	int32 Width = InitialMaxValues.Width ? InitialMaxValues.Width : 640;
	int32 Height = InitialMaxValues.Height ? InitialMaxValues.Height : 480;
	int32 ProfileIdc = InitialMaxValues.Profile ? InitialMaxValues.Profile : 100;
	int32 LevelIdc = InitialMaxValues.Level ? InitialMaxValues.Level : 30;
	if (bHaveParameterSets && (SPS.GetWidth() > Width || SPS.GetHeight() > Height || SPS.profile_idc > ProfileIdc || SPS.level_idc > LevelIdc))
	{
		Width = SPS.GetWidth();
		Height = SPS.GetHeight();
		ProfileIdc = SPS.profile_idc;
		LevelIdc = SPS.level_idc;
	}

	DecoderInstance = IElectraVideoDecoderCommonAndroidJava::Create();
	DecoderCreatedAtResumeCount = CurrentResumeCount;
	int32 Result = DecoderInstance->CreateDecoder(EElectraAndroidVideoCodec::AVC, bCpuYuvOutput);
	if (Result)
	{
		return PostError(Result, bCpuYuvOutput ? TEXT("CPU YUV: failed to create hardware AVC decoder with flexible YUV420 output (API 29+)") : TEXT("Failed to create decoder"), ERRCODE_INTERNAL_COULD_NOT_CREATE_DECODER);
	}

	IElectraVideoDecoderCommonAndroidJava::FCreateParameters CreateParams;
	CreateParams.MaxWidth = Width;
	CreateParams.MaxHeight = Height;
	CreateParams.MaxProfile = ProfileIdc;
	CreateParams.MaxProfileLevel = LevelIdc;
	CreateParams.MaxFrameRate = 60;
	CreateParams.NativeDecoderID = NativeDecoderID;
	if (bHaveParameterSets)
	{
		CreateParams.Width = SPS.GetWidth();
		CreateParams.Height = SPS.GetHeight();
		const uint8 StartCode[] = {0, 0, 0, 1};
		CreateParams.CSD0.Append(StartCode, UE_ARRAY_COUNT(StartCode));
		CreateParams.CSD0.Append(ConfigRecord->GetSequenceParameterSets()[0]);
		CreateParams.CSD1.Append(StartCode, UE_ARRAY_COUNT(StartCode));
		CreateParams.CSD1.Append(ConfigRecord->GetPictureParameterSets()[0]);
	}
	CpuYuvGenerationValue = CpuYuvGeneration->Value.load();
	CreateParams.VideoCodecSurface = CurrentSurfaceRequest->TakeSurface();
	Result = DecoderInstance->InitializeDecoder(CreateParams);
	if (Result)
	{
		return PostError(Result, TEXT("Failed to initialize decoder"), ERRCODE_INTERNAL_COULD_NOT_CREATE_DECODER);
	}

	const IElectraVideoDecoderCommonAndroidJava::FDecoderInformation* DecInf = DecoderInstance->GetDecoderInformation();
	if (!DecInf)
	{
		return PostError(0, TEXT("Failed to initialize decoder, could not get decoder information"), ERRCODE_INTERNAL_COULD_NOT_CREATE_DECODER);
	}
	DecoderInfo = *DecInf;

	Result = DecoderInstance->Start();
	if (Result)
	{
		return PostError(Result, TEXT("Failed to start decoder"), ERRCODE_INTERNAL_COULD_NOT_CREATE_DECODER);
	}
	DecodeState = EDecodeState::Decoding;
	return true;
}

bool FElectraVideoDecoderH264_Android::IsDraining() const
{
	return DecodeState == EDecodeState::SendingEOS ||
		DecodeState == EDecodeState::Draining ||
		DecodeState == EDecodeState::DrainingOutputs;
}


void FElectraVideoDecoderH264_Android::InternalDecoderDestroy()
{
	DETAILLOG(LogElectraDecoders, Log, "VideoDecoderH264::InternalDecoderDestroy()");
	CurrentSurfaceRequest.Reset();
	if (DecoderInstance.IsValid())
	{
		DecoderInstance->Flush();
		DecoderInstance->Stop();
		DecoderInstance->ReleaseDecoder();
		DecoderInstance.Reset();
	}
}


FElectraVideoDecoderH264_Android::EConvertResult FElectraVideoDecoderH264_Android::ConvertDecoderOutput(const IElectraVideoDecoderCommonAndroidJava::FOutputBufferInfo& InInfo)
{
	DETAILLOG(LogElectraDecoders, Log, "VideoDecoderH264::ConvertDecoderOutput()");
	bool bOwnsCpuOutput = bCpuYuvOutput;
	ON_SCOPE_EXIT
	{
		if (bOwnsCpuOutput && DecoderInstance)
		{
			if (DecoderInstance->ReleaseOutputBuffer(InInfo.BufferIndex, InInfo.ValidCount, false, -1) != 0 && !LastError.IsSet())
			{
				PostError(0, TEXT("CPU YUV: failed to release discarded decoder output"), ERRCODE_INTERNAL_FAILED_TO_CONVERT_OUTPUT_SAMPLE);
			}
		}
	};
	if (!InDecoderInput.Num())
	{
		PostError(0, TEXT("There is no pending decoder input for the decoded output!"), ERRCODE_INTERNAL_FAILED_TO_CONVERT_OUTPUT_SAMPLE);
		return EConvertResult::Failure;
	}

	// Find the input corresponding to this output.
	TSharedPtr<FDecoderInput> In;
	for(int32 nInDec=0; nInDec<InDecoderInput.Num(); ++nInDec)
	{
		if (InDecoderInput[nInDec]->DecoderPTS == InInfo.PresentationTimestamp)
		{
			In = InDecoderInput[nInDec];
			InDecoderInput.RemoveAt(nInDec);
			break;
		}
	}
	if (!In.IsValid())
	{
		PostError(0, TEXT("There is no matching decoder input for the decoded output!"), ERRCODE_INTERNAL_FAILED_TO_CONVERT_OUTPUT_SAMPLE);
		return EConvertResult::Failure;
	}
	if (!In->SPS.IsValid())
	{
		PostError(0, TEXT("There is no SPS associated with the decoded output!"), ERRCODE_INTERNAL_FAILED_TO_CONVERT_OUTPUT_SAMPLE);
		return EConvertResult::Failure;
	}

	// If this is a replay frame or a frame that will not be output, we do not need to set it up and merely release the buffer immediately.
	if ((In->AccessUnit.Flags & (EElectraDecoderFlags::IsReplaySample | EElectraDecoderFlags::DoNotOutput)) != EElectraDecoderFlags::None)
	{
		DETAILLOG(LogElectraDecoders, Log, "VideoDecoderH264::ConvertDecoderOutput() - Discard output %lld (%lld), 0x%x", (long long int)In->DecoderPTS, (long long int)In->AccessUnit.PTS.GetTicks(), In->AccessUnit.Flags);
		if (!bCpuYuvOutput && DecoderInstance.IsValid())
		{
			DecoderInstance->ReleaseOutputBuffer(InInfo.BufferIndex, InInfo.ValidCount, false, -1);
		}
		return EConvertResult::Success;
	}
	DETAILLOG(LogElectraDecoders, Log, "VideoDecoderH264::ConvertDecoderOutput() - Convert output %lld (%lld), 0x%x", (long long int)In->DecoderPTS, (long long int)In->AccessUnit.PTS.GetTicks(), In->AccessUnit.Flags);

	TSharedPtr<FElectraVideoDecoderOutputH264_Android, ESPMode::ThreadSafe> NewOutput = MakeShared<FElectraVideoDecoderOutputH264_Android>();
	NewOutput->PTS = In->AccessUnit.PTS;
	NewOutput->UserValue = In->AccessUnit.UserValue;

	NewOutput->Width = In->SPS->GetWidth();
	NewOutput->Height = In->SPS->GetHeight();
	NewOutput->Pitch = NewOutput->Width;
	NewOutput->NumBits = 8 + In->SPS->bit_depth_luma_minus8;
	NewOutput->PixelFormat = 0;
	In->SPS->GetCrop(NewOutput->Crop.Left, NewOutput->Crop.Right, NewOutput->Crop.Top, NewOutput->Crop.Bottom);
	In->SPS->GetAspect(NewOutput->AspectW, NewOutput->AspectH);
	if (NewOutput->AspectW == 0 || NewOutput->AspectH == 0)
	{
		NewOutput->AspectW = 1;
		NewOutput->AspectH = 1;
	}
	if (In->SPS->timing_info_present_flag && In->SPS->vui_parameters_present_flag)
	{
		NewOutput->FrameRateN = In->SPS->time_scale;
		NewOutput->FrameRateD = In->SPS->num_units_in_tick * 2;
	}

	NewOutput->ExtraValues.Emplace(TEXT("platform"), FVariant(TEXT("android")));
	NewOutput->ExtraValues.Emplace(TEXT("codec"), FVariant(TEXT("avc")));

	if (bCpuYuvOutput)
	{
		if (NewOutput->NumBits != 8 || In->SPS->chroma_format_idc != 1 || In->SPS->bit_depth_chroma_minus8 != 0 ||
			In->SPS->transfer_characteristics == 16 || In->SPS->transfer_characteristics == 18)
		{
			PostError(0, TEXT("CPU YUV: output requires 8-bit H.264 4:2:0 SDR"), ERRCODE_INTERNAL_FAILED_TO_CONVERT_OUTPUT_SAMPLE);
			return EConvertResult::Failure;
		}
		IElectraVideoDecoderCommonAndroidJava::FOutputFormatInfo Format;
		NewOutput->CpuYuvOutput = FElectraAndroidCpuYuvOutput::Create(DecoderInstance.ToSharedRef(), InInfo, CpuYuvGeneration, CpuYuvGenerationValue, Format);
		if (!NewOutput->CpuYuvOutput)
		{
			// No error recorded means the output belongs to a decoder that is being replaced, e.g. after Resume().
			// The scope exit releases the buffer.
			FString Error = DecoderInstance->GetOutputError();
			if (Error.IsEmpty())
			{
				return EConvertResult::Success;
			}
			PostError(0, MoveTemp(Error), ERRCODE_INTERNAL_FAILED_TO_CONVERT_OUTPUT_SAMPLE);
			return EConvertResult::Failure;
		}
		bOwnsCpuOutput = false; // The lease now releases the index on copy or discard.
		NewOutput->Width = NewOutput->CpuYuvOutput->GetDim().X;
		NewOutput->Height = NewOutput->CpuYuvOutput->GetDim().Y;
		NewOutput->Pitch = NewOutput->Width;
		NewOutput->Crop = {};
		NewOutput->ExtraValues.Emplace(TEXT("android_color_standard"), FVariant(Format.ColorStandard));
		NewOutput->ExtraValues.Emplace(TEXT("android_color_range"), FVariant(Format.ColorRange));
		NewOutput->ExtraValues.Emplace(TEXT("android_color_transfer"), FVariant(Format.ColorTransfer));
		CurrentOutput = MoveTemp(NewOutput);
		return EConvertResult::Success;
	}
	CurrentOutput = MoveTemp(NewOutput);

	if (DecoderInstance.IsValid())
	{
		int32 Result = DecoderInstance->ReleaseOutputBuffer(InInfo.BufferIndex, InInfo.ValidCount, true, -1);
		if (Result)
		{
			PostError(Result, TEXT("Failed to release decoder output buffer"), ERRCODE_INTERNAL_FAILED_TO_CONVERT_OUTPUT_SAMPLE);
			return EConvertResult::Failure;
		}
	}

	return EConvertResult::Success;
}
