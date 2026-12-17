// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "common_video/VideoDecoderCommon_Android.h"
#include "DecoderErrors_Android.h"
#include "ElectraDecodersUtils.h"
#include "Utils/MPEG/ElectraUtilsMPEGVideo_H264.h"
#include "Utils/MPEG/ElectraUtilsMPEGVideo_H265.h"
#include "Utils/Google/ElectraUtilsVPxVideo.h"
#include "Utils/AOMedia/ElectraUtilsAV1Video.h"
#include "Utils/MPEG/ElectraBitstreamProcessor_H264.h"
#include "Utils/MPEG/ElectraBitstreamProcessor_H265.h"
#include "Utils/Google/ElectraBitstreamProcessorVPx.h"
#include "Utils/AOMedia/ElectraBitstreamProcessor_AV1.h"
#include "Utils/ElectraBitstreamProcessorGenericVideo.h"
#include "Utils/ElectraCodecFormatUtils.h"

#include "IElectraDecoderFeaturesAndOptions.h"
#include "IElectraDecoderOutputVideo.h"

#include "ElectraDecodersPlatformResources.h"

#include "ElectraDecodersModule.h"

#include <atomic>
/*********************************************************************************************************************/

#include "common_video/VideoDecoderCommon_JavaWrapper_Android.h"
#include "AndroidCpuYuvOutput.h"
#include "common_video/VideoDecoderCapabilities_Android.h"

/*********************************************************************************************************************/

#include "HAL/IConsoleManager.h"
namespace PlatformElectraDecodersAndroid
{
	TAutoConsoleVariable<bool> CVarElectraDecoderAndroidRebasePTS(
		TEXT("ElectraDecoders.AndroidRebasePTS"),
		true,
		TEXT("Rebase PTS to zero for Android decoders.\n")
		TEXT(" true: rebase so values start at 0, false use original values"),
		ECVF_Default);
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

class FElectraVideoDecoderCommon_Android;


class FElectraVideoDecoderOutputCommon_Android : public IElectraDecoderVideoOutput
{
public:
	virtual ~FElectraVideoDecoderOutputCommon_Android()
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



class FElectraVideoDecoderCommon_Android : public IElectraVideoDecoderCommon_Android
{
public:
	FElectraVideoDecoderCommon_Android(const Electra::FCodecTypeFormat& InCodecFormat, const TMap<FString, FVariant>& InAdditionalOptions);
	virtual ~FElectraVideoDecoderCommon_Android();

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
		switch(ActiveCodec)
		{
			case EElectraAndroidVideoCodec::AVC:
			{
				return FElectraDecoderBitstreamProcessorH264::Create(DecoderFeatures, InitialCodecFormat, InitialCreationOptions);
			}
			case EElectraAndroidVideoCodec::HEVC:
			{
				return FElectraDecoderBitstreamProcessorH265::Create(DecoderFeatures, InitialCodecFormat, InitialCreationOptions);
			}
			case EElectraAndroidVideoCodec::VP8:
			case EElectraAndroidVideoCodec::VP9:
			{
				return FElectraDecoderBitstreamProcessorVPx::Create(DecoderFeatures, InitialCodecFormat, InitialCreationOptions);
			}
			case EElectraAndroidVideoCodec::AV1:
			{
				return FElectraDecoderBitstreamProcessorAV1::Create(DecoderFeatures, InitialCodecFormat, InitialCreationOptions);
			}
			default:
			{
				return FElectraDecoderBitstreamProcessorGenericVideo::Create(DecoderFeatures, InitialCodecFormat, InitialCreationOptions);
			}
		}
	}

	void Suspend() override;
	void Resume() override;

private:
	class FSurfaceRequestCallback : public FElectraDecodersPlatformResources::IDecoderResourceInstance::ISurfaceRequestCallback
	{
	public:
		virtual ~FSurfaceRequestCallback()
		{
			// If the surface was never handed over to a decoder we have to release the
			// global reference we were given here.
			if (Surface)
			{
				AndroidJavaEnv::GetJavaEnv()->DeleteGlobalRef(Surface);
				Surface = nullptr;
			}
		}
		bool HasCompleted() const
		{ return bIsSet; }
		ESurfaceType GetType() const
		{ return SurfaceType; }
		// Hands the surface over to the caller, who takes ownership of the global reference.
		jobject TakeSurface()
		{
			jobject Sfc = Surface;
			Surface = nullptr;
			return Sfc;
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

	struct FVideoInfo
	{
		int32 Width = 0;
		int32 Height = 0;
		int32 CropLeft = 0;
		int32 CropRight = 0;
		int32 CropTop = 0;
		int32 CropBottom = 0;
		int32 NumBits = 8;
		bool bSupportsCpuYuv = false;
		int32 AspectW = 1;
		int32 AspectH = 1;
		int32 FrameRateN = 0;
		int32 FrameRateD = 0;
	};

	struct FCodecSpecificData
	{
		TArray<uint8> CSD;
		TArray<uint8> CSD0;
		TArray<uint8> CSD1;
		int32 Profile = 0;
		int32 Level = 0;
	};

	struct FDecoderInput
	{
		FInputAccessUnit AccessUnit;
		TMap<FString, FVariant> AdditionalOptions;
		FVideoInfo VideoInfo;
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

	const TCHAR* GetCodecName() const;

	bool GetVideoInfoFromOptions(const FInputAccessUnit& InInputAccessUnit, const TMap<FString, FVariant>& InOptions);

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
	EElectraAndroidVideoCodec ActiveCodec = EElectraAndroidVideoCodec::Undefined;
	Electra::FCodecTypeFormat InitialCodecFormat;
	TMap<FString, FVariant> InitialCreationOptions;

	FElectraDecodersPlatformResources::IDecoderResourceInstance* ResourceInstance = nullptr;

	TArray<TSharedPtr<FDecoderInput>> InDecoderInput;

	TSharedPtr<FElectraVideoDecoderOutputCommon_Android, ESPMode::ThreadSafe> CurrentOutput;
	FVideoInfo CurrentVideoInfo;
	FCodecSpecificData CurrentCSD;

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
std::atomic<uint32>  FElectraVideoDecoderCommon_Android::NextNativeDecoderID { 0 };


EElectraAndroidVideoCodec IElectraVideoDecoderCommon_Android::GetCodecFrom4CC(uint32 InCodec4CC)
{
	switch(InCodec4CC)
	{
		case ElectraDecodersUtil::Make4CC('a','v','c','1'):
		case ElectraDecodersUtil::Make4CC('a','v','c','3'):
		{
			return EElectraAndroidVideoCodec::AVC;
		}
		case ElectraDecodersUtil::Make4CC('h','v','c','1'):
		case ElectraDecodersUtil::Make4CC('h','e','v','1'):
		{
			return EElectraAndroidVideoCodec::HEVC;
		}
		case ElectraDecodersUtil::Make4CC('v','p','0','8'):
		{
			return EElectraAndroidVideoCodec::VP8;
		}
		case ElectraDecodersUtil::Make4CC('v','p','0','9'):
		{
			return EElectraAndroidVideoCodec::VP9;
		}
		case ElectraDecodersUtil::Make4CC('a','v','0','1'):
		{
			return EElectraAndroidVideoCodec::AV1;
		}
		default:
		{
			return EElectraAndroidVideoCodec::Undefined;
		}
	}
}


namespace PlatformElectraDecodersAndroid
{

static bool GetDeviceSupportedConfigurations(TArray<IElectraVideoDecoderCommon_Android::FSupportedConfiguration>& OutSupportedConfigurations, EElectraAndroidVideoCodec InCodec)
{
	const FElectraAndroidVideoCodecCapabilities* Caps = nullptr;
	if (!ElectraAndroidVideoCodecCapabilities::Get(Caps, InCodec) || !Caps || Caps->MaxWidth <= 0 || Caps->MaxHeight <= 0)
	{
		return false;
	}

	if (Caps->ProfileLevels.Num())
	{
		auto AddConfigurationFor = [&](int32 InProfile, int32 InLevel) -> void
		{
			OutSupportedConfigurations.Emplace(IElectraVideoDecoderCommon_Android::FSupportedConfiguration(InProfile, InLevel, Caps->MaxFrameRate, static_cast<int64>(Caps->MaxWidth) * Caps->MaxHeight));
		};
		for(int32 i=0; i<Caps->ProfileLevels.Num(); ++i)
		{
			const FElectraAndroidVideoCodecCapabilities::FProfileLevel& pl(Caps->ProfileLevels[i]);
			AddConfigurationFor(pl.Profile, pl.Level);
		}
	}
	return true;
}

} // namespace PlatformElectraDecodersAndroid


void IElectraVideoDecoderCommon_Android::PlatformGetSupportedConfigurations(TArray<FSupportedConfiguration>& OutSupportedConfigurations, uint32 InCodec4CC)
{
	OutSupportedConfigurations.Empty();
	const EElectraAndroidVideoCodec Codec = GetCodecFrom4CC(InCodec4CC);

	// What the device says it can do is what we go by, otherwise add (reasonable) default values.
	if (!PlatformElectraDecodersAndroid::GetDeviceSupportedConfigurations(OutSupportedConfigurations, Codec))
	{
		OutSupportedConfigurations.Empty();
		switch(Codec)
		{
			case EElectraAndroidVideoCodec::AVC:
			{
				OutSupportedConfigurations.Emplace(FSupportedConfiguration(-1, 52 /*level 5.2*/, 60, 4096*2160));
				break;
			}
			case EElectraAndroidVideoCodec::HEVC:
			{
				OutSupportedConfigurations.Emplace(FSupportedConfiguration(1, 156 /*level 5.2*/, 60, 4096*2160));
				OutSupportedConfigurations.Emplace(FSupportedConfiguration(2, 156 /*level 5.2*/, 60, 4096*2160));
				break;
			}
			default:
			{
				break;
			}
		}
	}
}


void IElectraVideoDecoderCommon_Android::GetConfigurationOptions(TMap<FString, FVariant>& OutOptions)
{
	OutOptions.Emplace(IElectraDecoderFeature::MinimumNumberOfOutputFrames, FVariant((int32)8));
	OutOptions.Emplace(IElectraDecoderFeature::IsAdaptive, FVariant(false));
	OutOptions.Emplace(IElectraDecoderFeature::NeedReplayDataOnDecoderLoss, FVariant(true));
	OutOptions.Emplace(IElectraDecoderFeature::MustBeSuspendedInBackground, FVariant(true));
	OutOptions.Emplace(IElectraDecoderFeature::SupportsDroppingOutput, FVariant(true));
}

TSharedPtr<IElectraDecoder, ESPMode::ThreadSafe> IElectraVideoDecoderCommon_Android::Create(const Electra::FCodecTypeFormat& InCodecFormat, const TMap<FString, FVariant>& InAdditionalOptions)
{
	TSharedPtr<FElectraVideoDecoderCommon_Android, ESPMode::ThreadSafe> New = MakeShared<FElectraVideoDecoderCommon_Android>(InCodecFormat, InAdditionalOptions);
	return New;
}


FElectraVideoDecoderCommon_Android::FElectraVideoDecoderCommon_Android(const Electra::FCodecTypeFormat& InCodecFormat, const TMap<FString, FVariant>& InAdditionalOptions)
	: InitialCodecFormat(InCodecFormat)
	, InitialCreationOptions(InAdditionalOptions)
{
	ResourceInstance = FElectraDecodersPlatformResources::CreateResourceInstance(ElectraDecodersUtil::GetVariantValueSafeI64(InitialCreationOptions, FElectraDecodersPlatformResources::OptionKeyOutputTexturePoolID().ToString(), 0));

	NativeDecoderID = ++NextNativeDecoderID;
	DecoderCreatedAtResumeCount = 0;
	CurrentResumeCount = 0;

	ActiveCodec = GetCodecFrom4CC(InitialCodecFormat.FourCC);

	// Get the maximum values if provided.
	InitialMaxValues.Width = (int32) Align(ElectraDecodersUtil::GetVariantValueSafeI64(InitialCreationOptions, TEXT("max_width"), 0), 16);
	InitialMaxValues.Height = (int32) Align(ElectraDecodersUtil::GetVariantValueSafeI64(InitialCreationOptions, TEXT("max_height"), 0), 16);
	const FVariant* Var = InitialCreationOptions.Find(TEXT("max_codecprofile"));
	if (Var && Var->GetType() == EVariantTypes::String)
	{
		Electra::FCodecTypeFormat ctf;
		ctf.RFC6381 = Var->GetValue<FString>();
		if (FElectraCodecFormatUtilsModularFeature::SetupCodecTypeFormat(ctf) && ctf.Properties.IsType<Electra::FCodecTypeFormat::FVideo>())
		{
			const Electra::FCodecTypeFormat::FVideo& vid = ctf.Properties.Get<Electra::FCodecTypeFormat::FVideo>();
			InitialMaxValues.Profile = vid.Profile.Profile;
			InitialMaxValues.Level = vid.Profile.Level;
		}
	}
}


FElectraVideoDecoderCommon_Android::~FElectraVideoDecoderCommon_Android()
{
	// Close() must have been called already!
	check(LastError.Code == ERRCODE_INTERNAL_ALREADY_CLOSED);
	// We do it nonetheless...
	Close();

	FElectraDecodersPlatformResources::ReleaseResourceInstance(ResourceInstance);
}


const TCHAR* FElectraVideoDecoderCommon_Android::GetCodecName() const
{
	switch(ActiveCodec)
	{
		case EElectraAndroidVideoCodec::AVC:
		{
			return TEXT("avc");
		}
		case EElectraAndroidVideoCodec::HEVC:
		{
			return TEXT("hevc");
		}
		case EElectraAndroidVideoCodec::VP8:
		{
			return TEXT("vp8");
		}
		case EElectraAndroidVideoCodec::VP9:
		{
			return TEXT("vp9");
		}
		case EElectraAndroidVideoCodec::AV1:
		{
			return TEXT("av1");
		}
		default:
		{
			return TEXT("n/a");
		}
	}
}


bool FElectraVideoDecoderCommon_Android::GetVideoInfoFromOptions(const FInputAccessUnit& InInputAccessUnit, const TMap<FString, FVariant>& InOptions)
{
	CurrentVideoInfo = {};
	CurrentCSD = {};

	if (ActiveCodec == EElectraAndroidVideoCodec::AVC)
	{
		TArray<uint8> SidebandData = ElectraDecodersUtil::GetVariantValueUInt8Array(InOptions, TEXT("dcr"));
		if (SidebandData.Num())
		{
			ElectraDecodersUtil::MPEG::H264::FAVCDecoderConfigurationRecord DCR;
			if (DCR.Parse(SidebandData))
			{
				CurrentCSD.Profile = DCR.GetAVCProfileIndication();
				CurrentCSD.Level = DCR.GetAVCLevelIndication();
				if (!DCR.GetSequenceParameterSets().IsEmpty() && !DCR.GetPictureParameterSets().IsEmpty())
				{
					CurrentCSD.CSD = DCR.GetCodecSpecificData();
					// MediaCodec expects csd-0 (SPS) and csd-1 (PPS) in Annex-B format, i.e. with a start code.
					// The parameter sets in the DCR are raw NAL units without one, so we have to prepend it.
					static const uint8 StartCode[4] = { 0, 0, 0, 1 };
					CurrentCSD.CSD0.Append(StartCode, UE_ARRAY_COUNT(StartCode));
					CurrentCSD.CSD0.Append(DCR.GetSequenceParameterSets()[0]);
					CurrentCSD.CSD1.Append(StartCode, UE_ARRAY_COUNT(StartCode));
					CurrentCSD.CSD1.Append(DCR.GetPictureParameterSets()[0]);
					ElectraDecodersUtil::MPEG::H264::FSequenceParameterSet SPS;
					if (ElectraDecodersUtil::MPEG::H264::ParseSequenceParameterSet(SPS, DCR.GetSequenceParameterSets()[0]))
					{
						CurrentVideoInfo.bSupportsCpuYuv = SPS.chroma_format_idc == 1 && SPS.bit_depth_luma_minus8 == 0 &&
							SPS.bit_depth_chroma_minus8 == 0 && SPS.transfer_characteristics != 16 && SPS.transfer_characteristics != 18;
						CurrentVideoInfo.Width = SPS.GetWidth();
						CurrentVideoInfo.Height = SPS.GetHeight();
						SPS.GetCrop(CurrentVideoInfo.CropLeft, CurrentVideoInfo.CropRight, CurrentVideoInfo.CropTop, CurrentVideoInfo.CropBottom);
						SPS.GetAspect(CurrentVideoInfo.AspectW, CurrentVideoInfo.AspectH);
						auto fr = SPS.GetTiming();
						CurrentVideoInfo.FrameRateN = static_cast<int32>(fr.Num);
						CurrentVideoInfo.FrameRateD = static_cast<int32>(fr.Denom);
						return true;
					}
				}
			}
		}
	}
	else if (ActiveCodec == EElectraAndroidVideoCodec::HEVC)
	{
		TArray<uint8> SidebandData = ElectraDecodersUtil::GetVariantValueUInt8Array(InOptions, TEXT("dcr"));
		if (SidebandData.Num())
		{
			ElectraDecodersUtil::MPEG::H265::FHEVCDecoderConfigurationRecord DCR;
			if (DCR.Parse(SidebandData))
			{
				CurrentCSD.Profile = DCR.GetGeneralProfileIDC();
				CurrentCSD.Level = DCR.GetGeneralLevelIDC();
				if (!DCR.GetVideoParameterSets().IsEmpty() && !DCR.GetSequenceParameterSets().IsEmpty() && !DCR.GetParsedSequenceParameterSets().IsEmpty())
				{
					CurrentCSD.CSD = DCR.GetCodecSpecificData();
					CurrentCSD.CSD0 = DCR.GetCodecSpecificData();
					const ElectraDecodersUtil::MPEG::H265::FSequenceParameterSet& SPS(DCR.GetParsedSequenceParameterSets()[0]);
					CurrentVideoInfo.Width = SPS.GetWidth();
					CurrentVideoInfo.Height = SPS.GetHeight();
					SPS.GetCrop(CurrentVideoInfo.CropLeft, CurrentVideoInfo.CropRight, CurrentVideoInfo.CropTop, CurrentVideoInfo.CropBottom);
					SPS.GetAspect(CurrentVideoInfo.AspectW, CurrentVideoInfo.AspectH);
					CurrentVideoInfo.NumBits = 8 + SPS.bit_depth_luma_minus8;
					// Main profile by idc or by compatibility flag; bit depth and chroma are checked separately.
					const bool bMainCompatible = CurrentCSD.Profile == 1 || SPS.profile_tier_level.general_profile_compatibility_flag[1] != 0;
					CurrentVideoInfo.bSupportsCpuYuv = bMainCompatible && SPS.chroma_format_idc == 1 && CurrentVideoInfo.NumBits == 8 &&
						SPS.bit_depth_chroma_minus8 == 0 && SPS.vui_parameters.transfer_characteristics != 16 && SPS.vui_parameters.transfer_characteristics != 18;
					auto fr = SPS.GetTiming();
					CurrentVideoInfo.FrameRateN = static_cast<int32>(fr.Num);
					CurrentVideoInfo.FrameRateD = static_cast<int32>(fr.Denom);
					return true;
				}
			}
		}
	}
	else if (ActiveCodec == EElectraAndroidVideoCodec::VP9)
	{
		ElectraDecodersUtil::VPxVideo::FVP9UncompressedHeader Header;
		if (ElectraDecodersUtil::VPxVideo::ParseVP9UncompressedHeader(Header, InInputAccessUnit.Data, InInputAccessUnit.DataSize))
		{
			// A show-existing frame is flagged as a sync sample (frame_type stays 0) but carries no size or color config.
			if (Header.show_existing_frame)
			{
				return true;
			}
			CurrentVideoInfo.Width = Header.frame_width;
			CurrentVideoInfo.Height = Header.frame_height;
			CurrentVideoInfo.NumBits = Header.GetBitDepth();
			CurrentCSD.Profile = Header.GetProfile();
			CurrentVideoInfo.bSupportsCpuYuv = CurrentCSD.Profile == 0 && CurrentVideoInfo.NumBits == 8 &&
				Header.GetSubSampling() == ElectraDecodersUtil::VPxVideo::FVP9UncompressedHeader::SS_YUV_420;
			return true;
		}
	}
	else if (ActiveCodec == EElectraAndroidVideoCodec::VP8)
	{
		ElectraDecodersUtil::VPxVideo::FVP8UncompressedHeader Header;
		if (ElectraDecodersUtil::VPxVideo::ParseVP8UncompressedHeader(Header, InInputAccessUnit.Data, InInputAccessUnit.DataSize))
		{
			CurrentVideoInfo.Width = Header.horizontal_size_code;
			CurrentVideoInfo.Height = Header.vertical_size_code;
			return true;
		}
	}
	else if (ActiveCodec == EElectraAndroidVideoCodec::AV1)
	{
		TArray<uint8> SidebandData = ElectraDecodersUtil::GetVariantValueUInt8Array(InOptions, TEXT("dcr"));
		if (SidebandData.Num())
		{
			ElectraDecodersUtil::AV1Video::FAV1CodecConfigurationRecord DCR;
			if (DCR.Parse(SidebandData))
			{
				CurrentVideoInfo.NumBits = DCR.GetBitDepth();
				CurrentCSD.CSD0 = DCR.GetCodecSpecificData();
				CurrentCSD.Profile = DCR.GetProfile();
				CurrentCSD.Level = DCR.GetLevel();
				return true;
			}
		}
	}
	return false;
}


void FElectraVideoDecoderCommon_Android::GetFeatures(TMap<FString, FVariant>& OutFeatures) const
{
	GetConfigurationOptions(OutFeatures);
	OutFeatures.Emplace(IElectraDecoderFeature::MustBeSuspendedInBackground, FVariant(true));
}


IElectraDecoder::FError FElectraVideoDecoderCommon_Android::GetError() const
{
	return LastError;
}


void FElectraVideoDecoderCommon_Android::Close()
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


IElectraDecoder::ECSDCompatibility FElectraVideoDecoderCommon_Android::IsCompatibleWith(const TMap<FString, FVariant>& CSDAndAdditionalOptions)
{
	// When we have no decoder yet then we are compatible because we will be creating a decoder when needed.
	if (!DecoderInstance.IsValid())
	{
		return IElectraDecoder::ECSDCompatibility::Compatible;
	}
	return DecoderInfo.bIsAdaptive ? IElectraDecoder::ECSDCompatibility::Compatible : IElectraDecoder::ECSDCompatibility::DrainAndReset;
}

bool FElectraVideoDecoderCommon_Android::ResetToCleanStart()
{
	DETAILLOG(LogElectraDecoders, Log, "VideoDecoderCommon::ResetToCleanStart()");
	// CSD changes reset after draining. Preserve uploaded samples awaiting presentation.
	if (DecodeState != EDecodeState::Drained)
	{
		++CpuYuvGeneration->Value;
	}
	InternalDecoderDestroy();

	CurrentVideoInfo = {};
	CurrentCSD = {};
	CurrentOutput.Reset();
	InDecoderInput.Empty();
	DecodeState = EDecodeState::Decoding;
	DecoderPTSOffset.Reset();
	LastPushedPresentationTime = -1;

	return !LastError.IsSet();
}


IElectraDecoder::EDecoderError FElectraVideoDecoderCommon_Android::DecodeAccessUnit(const FInputAccessUnit& InInputAccessUnit, const TMap<FString, FVariant>& InAdditionalOptions)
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

	// With every sync sample update the image info.
	const bool bIsSyncSample = (InInputAccessUnit.Flags & EElectraDecoderFlags::IsSyncSample) != EElectraDecoderFlags::None;
	if (bIsSyncSample)
	{
		if (!GetVideoInfoFromOptions(InInputAccessUnit, InAdditionalOptions))
		{
			PostError(0, TEXT("Failed to parse video decoder configuration"), ERRCODE_INTERNAL_FAILED_TO_DECODE_INPUT);
			return IElectraDecoder::EDecoderError::Error;
		}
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
		DETAILLOG(LogElectraDecoders, Log, "VideoDecoderCommon::DecodeAccessUnit() - require new decoder, destroying...");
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

	if (bCpuYuvOutput && !CurrentVideoInfo.bSupportsCpuYuv)
	{
		PostError(0, TEXT("CPU YUV: stream changed to an unsupported format"), ERRCODE_INTERNAL_FAILED_TO_DECODE_INPUT);
		return IElectraDecoder::EDecoderError::Error;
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
				DETAILLOG(LogElectraDecoders, Log, "VideoDecoderCommon::DecodeAccessUnit() - Rebase PTS offset %lld", (long long int)DecoderPTSOffset.GetValue());
			}
			PTSTicks -= DecoderPTSOffset.GetValue();
			// Also the decoder internally truncates nanoseconds to microseconds which it then
			// sticks onto the decoded output, so we cannot use the PTS as a "user value".
			// We truncate the value ourselves to account for this.
			PTSTicks /= 10;		// Convert from HNS to microseconds

			int32 Result = 0;
			// If this is a sync sample we prepend the CSD for codecs that need it.
			// While this is not necessary on a running stream we need to have the CSD on the first frame
			// and it is easier to prepend it to all IDR frames when seeking etc.
			if (bIsSyncSample && (ActiveCodec == EElectraAndroidVideoCodec::AVC || ActiveCodec == EElectraAndroidVideoCodec::HEVC))
			{
				Result = DecoderInstance->QueueInputBuffer(InputBufferIndex, CurrentCSD.CSD.GetData(), CurrentCSD.CSD.Num(), InInputAccessUnit.Data, InInputAccessUnit.DataSize, PTSTicks);
			}
			else
			{
				Result = DecoderInstance->QueueInputBuffer(InputBufferIndex, nullptr, 0, InInputAccessUnit.Data, InInputAccessUnit.DataSize, PTSTicks);
			}
			DETAILLOG(LogElectraDecoders, Log, "VideoDecoderCommon::DecodeAccessUnit() - queue input %lld (%lld), 0x%x", (long long int)PTSTicks, (long long int)InInputAccessUnit.PTS.GetTicks(), InInputAccessUnit.Flags);
			if (Result == 0)
			{
				LastPushedPresentationTime = PTSTicks;

				// Add to the list of inputs passed to the decoder.
				TSharedPtr<FDecoderInput> In(new FDecoderInput);
				In->AdditionalOptions = InAdditionalOptions;
				In->AccessUnit = InInputAccessUnit;
				In->VideoInfo = CurrentVideoInfo;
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


IElectraDecoder::EDecoderError FElectraVideoDecoderCommon_Android::SendEndOfData()
{
	DETAILLOG(LogElectraDecoders, Log, "VideoDecoderCommon::SendEndOfData()");
	// If already in error do nothing!
	if (LastError.IsSet())
	{
		return IElectraDecoder::EDecoderError::Error;
	}

	// Already draining?
	if (IsDraining())
	{
		DETAILLOG(LogElectraDecoders, Log, "VideoDecoderCommon::SendEndOfData() - already sent");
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


IElectraDecoder::EDecoderError FElectraVideoDecoderCommon_Android::Flush()
{
	++CpuYuvGeneration->Value; // A seek cancels old samples even if the decoder had already drained.
	DETAILLOG(LogElectraDecoders, Log, "VideoDecoderCommon::Flush()");
	// If already in error do nothing!
	if (LastError.IsSet())
	{
		return IElectraDecoder::EDecoderError::Error;
	}

#if DESTROY_DECODER_WHEN_FLUSHING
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


IElectraDecoder::EOutputStatus FElectraVideoDecoderCommon_Android::HaveOutput()
{
	CheckOutputError();
	// If already in error do nothing!
	if (LastError.IsSet())
	{
		return IElectraDecoder::EOutputStatus::Error;
	}

	if (CurrentOutput.IsValid())
	{
		DETAILLOG(LogElectraDecoders, Log, "VideoDecoderCommon::HaveOutput() -> Have");
		return IElectraDecoder::EOutputStatus::Available;
	}

	if (DecodeState == EDecodeState::DrainingOutputs)
	{
		return FinishDrain();
	}

	if (bNewDecoderRequired || !DecoderInstance.IsValid())
	{
		DETAILLOG(LogElectraDecoders, Log, "VideoDecoderCommon::HaveOutput() no / need new decoder");
		return IElectraDecoder::EOutputStatus::NeedInput;
	}

	// Are we to drain the decoder?
	// We need an available input buffer to do this so we put it here where pulling output is sure to free
	// up an input buffer eventually.
	if (DecodeState == EDecodeState::SendingEOS)
	{
		int32 Result = -1;
		int32 InputBufferIndex = DecoderInstance->DequeueInputBuffer(0);
		DETAILLOG(LogElectraDecoders, Log, "VideoDecoderCommon::HaveOutput() Sending EOS");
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
				DETAILLOG(LogElectraDecoders, Log, "VideoDecoderCommon::HaveOutput() got EOS, %d still in?", InDecoderInput.Num());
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
				DETAILLOG(LogElectraDecoders, Log, "VideoDecoderCommon::HaveOutput() - DRAINING - TRY AGAIN LATER!?!");
				return IElectraDecoder::EOutputStatus::TryAgainLater;
			}
			DETAILLOG(LogElectraDecoders, Log, "VideoDecoderCommon::HaveOutput() - TRY AGAIN LATER!?!");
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


TSharedPtr<IElectraDecoderOutput, ESPMode::ThreadSafe> FElectraVideoDecoderCommon_Android::GetOutput()
{
	TSharedPtr<IElectraDecoderOutput, ESPMode::ThreadSafe> Out = CurrentOutput;
	CurrentOutput.Reset();
	return Out;
}


void FElectraVideoDecoderCommon_Android::Suspend()
{
	DETAILLOG(LogElectraDecoders, Log, "VideoDecoderCommon::Suspend()");
}


void FElectraVideoDecoderCommon_Android::Resume()
{
	DETAILLOG(LogElectraDecoders, Log, "VideoDecoderCommon::Resume()");
	++CpuYuvGeneration->Value;
	// Increment the resume counter to re-create the decoder.
	++CurrentResumeCount;
}


bool FElectraVideoDecoderCommon_Android::CheckOutputError()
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

IElectraDecoder::EOutputStatus FElectraVideoDecoderCommon_Android::FinishDrain()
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

bool FElectraVideoDecoderCommon_Android::PostError(int32 ApiReturnValue, FString Message, int32 Code)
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


bool FElectraVideoDecoderCommon_Android::InternalDecoderCreate()
{
	bNewDecoderRequired = false;

	CurrentSurfaceRequest.Reset();

	DecodeState = EDecodeState::CreatingDecoder;
	return true;
}


bool FElectraVideoDecoderCommon_Android::InternalHandleDecoderCreate()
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

bool FElectraVideoDecoderCommon_Android::InternalFinishDecoderCreate()
{
	if (CurrentSurfaceRequest.IsValid())
	{
		if (bCpuYuvOutput && !CurrentVideoInfo.bSupportsCpuYuv)
		{
			return PostError(0, TEXT("CPU YUV output requires 8-bit 4:2:0 SDR H.264, HEVC Main or VP9 Profile 0"), ERRCODE_INTERNAL_COULD_NOT_CREATE_DECODER);
		}
		DecoderInstance = IElectraVideoDecoderCommonAndroidJava::Create();

		const int32 Width = InitialMaxValues.Width ? InitialMaxValues.Width : CurrentVideoInfo.Width ? CurrentVideoInfo.Width : 640;
		const int32 Height = InitialMaxValues.Height ? InitialMaxValues.Height : CurrentVideoInfo.Height ? CurrentVideoInfo.Height : 480;
		const int32 ProfileIdc = InitialMaxValues.Profile ? InitialMaxValues.Profile : CurrentCSD.Profile;
		const int32 LevelIdc = InitialMaxValues.Level ? InitialMaxValues.Level : CurrentCSD.Level;

		// Remember at which resume count we created the decoder.
		DecoderCreatedAtResumeCount = CurrentResumeCount;

		int32 Result = DecoderInstance->CreateDecoder(ActiveCodec, bCpuYuvOutput);
		if (Result)
		{
			return PostError(Result, bCpuYuvOutput ? TEXT("CPU YUV: failed to create hardware decoder with flexible YUV420 output (API 29+)") : TEXT("Failed to create decoder"), ERRCODE_INTERNAL_COULD_NOT_CREATE_DECODER);
		}

		IElectraVideoDecoderCommonAndroidJava::FCreateParameters cp;
		cp.MaxWidth = Width;
		cp.MaxHeight = Height;
		cp.MaxTier = 0; // not currently used
		cp.MaxProfile = ProfileIdc;
		cp.MaxProfileLevel = LevelIdc;
		cp.MaxFrameRate = 60;
		cp.Width = CurrentVideoInfo.Width;
		cp.Height = CurrentVideoInfo.Height;
		cp.CSD0 = CurrentCSD.CSD0;
		cp.CSD1 = CurrentCSD.CSD1;
		cp.NativeDecoderID = NativeDecoderID;
		CpuYuvGenerationValue = CpuYuvGeneration->Value.load();
		// Hand the output surface over to the decoder, which takes ownership of the global reference.
		cp.VideoCodecSurface = CurrentSurfaceRequest->TakeSurface();
		Result = DecoderInstance->InitializeDecoder(cp);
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
	else
	{
		return PostError(0, TEXT("Failed to start decoder, surface interface disappeared."), ERRCODE_INTERNAL_COULD_NOT_CREATE_DECODER);
	}
}

bool FElectraVideoDecoderCommon_Android::IsDraining() const
{
	return DecodeState == EDecodeState::SendingEOS ||
		DecodeState == EDecodeState::Draining ||
		DecodeState == EDecodeState::DrainingOutputs;
}


void FElectraVideoDecoderCommon_Android::InternalDecoderDestroy()
{
	DETAILLOG(LogElectraDecoders, Log, "VideoDecoderCommon::InternalDecoderDestroy()");
	// Release a surface that was requested but never handed over to a decoder.
	CurrentSurfaceRequest.Reset();
	if (DecoderInstance.IsValid())
	{
		DecoderInstance->Flush();
		DecoderInstance->Stop();
		DecoderInstance->ReleaseDecoder();
		DecoderInstance.Reset();
	}
}


FElectraVideoDecoderCommon_Android::EConvertResult FElectraVideoDecoderCommon_Android::ConvertDecoderOutput(const IElectraVideoDecoderCommonAndroidJava::FOutputBufferInfo& InInfo)
{
	auto ReleaseBufNoRender = [&]() -> void
	{
		if (DecoderInstance.IsValid())
		{
			const int32 Result = DecoderInstance->ReleaseOutputBuffer(InInfo.BufferIndex, InInfo.ValidCount, false, -1);
			if (bCpuYuvOutput && Result != 0 && !LastError.IsSet())
			{
				PostError(Result, TEXT("CPU YUV: failed to release discarded decoder output"), ERRCODE_INTERNAL_FAILED_TO_CONVERT_OUTPUT_SAMPLE);
			}
		}
	};
	DETAILLOG(LogElectraDecoders, Log, "VideoDecoderCommon::ConvertDecoderOutput()");
	if (!InDecoderInput.Num())
	{
		PostError(0, TEXT("There is no pending decoder input for the decoded output!"), ERRCODE_INTERNAL_FAILED_TO_CONVERT_OUTPUT_SAMPLE);
		ReleaseBufNoRender();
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
		ReleaseBufNoRender();
		return EConvertResult::Failure;
	}

	// If this is a replay frame or a frame that will not be output, we do not need to set it up and merely release the buffer immediately.
	if ((In->AccessUnit.Flags & (EElectraDecoderFlags::IsReplaySample | EElectraDecoderFlags::DoNotOutput)) != EElectraDecoderFlags::None)
	{
		DETAILLOG(LogElectraDecoders, Log, "VideoDecoderCommon::ConvertDecoderOutput() - Discard output %lld (%lld), 0x%x", (long long int)In->DecoderPTS, (long long int)In->AccessUnit.PTS.GetTicks(), In->AccessUnit.Flags);
		ReleaseBufNoRender();
		return LastError.IsSet() ? EConvertResult::Failure : EConvertResult::Success;
	}
	DETAILLOG(LogElectraDecoders, Log, "VideoDecoderCommon::ConvertDecoderOutput() - Convert output %lld (%lld), 0x%x", (long long int)In->DecoderPTS, (long long int)In->AccessUnit.PTS.GetTicks(), In->AccessUnit.Flags);

	TSharedPtr<FElectraVideoDecoderOutputCommon_Android, ESPMode::ThreadSafe> NewOutput = MakeShared<FElectraVideoDecoderOutputCommon_Android>();
	NewOutput->PTS = In->AccessUnit.PTS;
	NewOutput->UserValue = In->AccessUnit.UserValue;
	NewOutput->NumBits = In->VideoInfo.NumBits;
	NewOutput->PixelFormat = 0;

	if (In->VideoInfo.Width)
	{
		// The bitstream described the image for us.
		NewOutput->Width = In->VideoInfo.Width;
		NewOutput->Height = In->VideoInfo.Height;
		NewOutput->Pitch = NewOutput->Width;
		NewOutput->Crop.Left = In->VideoInfo.CropLeft;
		NewOutput->Crop.Right = In->VideoInfo.CropRight;
		NewOutput->Crop.Top = In->VideoInfo.CropTop;
		NewOutput->Crop.Bottom = In->VideoInfo.CropBottom;
		NewOutput->AspectW = In->VideoInfo.AspectW;
		NewOutput->AspectH = In->VideoInfo.AspectH;
		NewOutput->FrameRateN = In->VideoInfo.FrameRateN;
		NewOutput->FrameRateD = In->VideoInfo.FrameRateD;
	}
	else
	{
		// The decoder has to tell us what it produced.
		IElectraVideoDecoderCommonAndroidJava::FOutputFormatInfo Info;
		if (!DecoderInstance.IsValid() || DecoderInstance->GetOutputFormatInfo(Info, InInfo.BufferIndex) != 0)
		{
			PostError(0, TEXT("Could not get decoded buffer format info!"), ERRCODE_INTERNAL_FAILED_TO_CONVERT_OUTPUT_SAMPLE);
			ReleaseBufNoRender();
			return EConvertResult::Failure;
		}
		NewOutput->Width = Info.Width;
		NewOutput->Height = Info.Height;
		NewOutput->Pitch = Info.Stride;
		NewOutput->Crop.Left = Info.CropLeft;
		NewOutput->Crop.Right = Info.Width - Info.CropRight - 1;
		NewOutput->Crop.Top = Info.CropTop;
		NewOutput->Crop.Bottom = Info.Height - Info.CropBottom - 1;
		NewOutput->AspectW = 1;
		NewOutput->AspectH = 1;
	}

	NewOutput->ExtraValues.Emplace(TEXT("platform"), FVariant(TEXT("android")));
	NewOutput->ExtraValues.Emplace(TEXT("codec"), FVariant(GetCodecName()));

	if (bCpuYuvOutput)
	{
		if (!In->VideoInfo.bSupportsCpuYuv)
		{
			PostError(0, TEXT("CPU YUV: unsupported decoded stream format"), ERRCODE_INTERNAL_FAILED_TO_CONVERT_OUTPUT_SAMPLE);
			ReleaseBufNoRender();
			return EConvertResult::Failure;
		}
		IElectraVideoDecoderCommonAndroidJava::FOutputFormatInfo Format;
		NewOutput->CpuYuvOutput = FElectraAndroidCpuYuvOutput::Create(DecoderInstance.ToSharedRef(), InInfo, CpuYuvGeneration, CpuYuvGenerationValue, Format);
		if (!NewOutput->CpuYuvOutput)
		{
			// No error recorded means the output belongs to a decoder that is being replaced, e.g. after Resume().
			FString Error = DecoderInstance->GetOutputError();
			if (Error.IsEmpty())
			{
				ReleaseBufNoRender();
				return LastError.IsSet() ? EConvertResult::Failure : EConvertResult::Success;
			}
			PostError(0, MoveTemp(Error), ERRCODE_INTERNAL_FAILED_TO_CONVERT_OUTPUT_SAMPLE);
			ReleaseBufNoRender();
			return EConvertResult::Failure;
		}
		// The lease now releases the output index on copy or discard.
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
