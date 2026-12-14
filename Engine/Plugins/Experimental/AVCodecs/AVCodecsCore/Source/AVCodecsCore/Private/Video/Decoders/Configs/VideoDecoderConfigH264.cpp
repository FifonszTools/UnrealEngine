// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Video/Decoders/Configs/VideoDecoderConfigH264.h"

#include "AVUtility.h"

REGISTER_TYPEID(FVideoDecoderConfigH264);

namespace
{
	// FindNALUs points Data past the 1 byte NAL header but Size includes it, so reading Size bytes from Data overruns the NALU by the header size.
	int32 GetNaluPayloadSize(const UE::AVCodecCore::H264::FNaluH264& Nalu)
	{
		constexpr uint64 NaluHeaderSize = 1;
		return Nalu.Size > NaluHeaderSize ? static_cast<int32>(FMath::Min<uint64>(Nalu.Size - NaluHeaderSize, MAX_int32)) : 0;
	}
} // namespace

FAVResult FVideoDecoderConfigH264::Parse(FVideoPacket const& Packet, TArray<UE::AVCodecCore::H264::Slice_t>& OutSlices)
{
	using namespace UE::AVCodecCore::H264;

	TArray<FNaluH264> FoundNalus;

	FAVResult Result;
	Result = FindNALUs(Packet, FoundNalus);

	if (Result.IsNotSuccess())
	{
		return Result;
	}

	for (auto& NaluInfo : FoundNalus)
	{		
		Result = EAVResult::Success;
		
		// NALUs are is usually an EBSP so we need to strip out the emulation prevention 3 byte making them RBSP
		const int32		PayloadSize = GetNaluPayloadSize(NaluInfo);
		TArray64<uint8> RBSP;
		RBSP.AddUninitialized(PayloadSize);

		int32 RBSPsize = EBSPtoRBSP(RBSP.GetData(), NaluInfo.Data, PayloadSize);
		FBitstreamReader BitStream(RBSP.GetData(), RBSPsize);

		switch (NaluInfo.Type)
		{
			case ENaluType::Unspecified:
			default:
				Result = FAVResult(EAVResult::Error, TEXT("Unexpected ENaluType::Unspecified"), TEXT("H264"));
				break;
			case ENaluType::SliceOfNonIdrPicture:
				OutSlices.AddUninitialized();
				Result = ParseSliceHeader(BitStream, NaluInfo, SPS, PPS, OutSlices.Last());
				break;
			case ENaluType::SliceDataPartitionA:
				OutSlices.AddUninitialized();
				Result = ParseSliceHeader(BitStream, NaluInfo, SPS, PPS, OutSlices.Last());
				break;
			case ENaluType::SliceDataPartitionB:
				OutSlices.AddUninitialized();
				Result = ParseSliceHeader(BitStream, NaluInfo, SPS, PPS, OutSlices.Last());
				break;
			case ENaluType::SliceDataPartitionC:
				OutSlices.AddUninitialized();
				Result = ParseSliceHeader(BitStream, NaluInfo, SPS, PPS, OutSlices.Last());
				break;
			case ENaluType::SliceIdrPicture:
				OutSlices.AddUninitialized();
				Result = ParseSliceHeader(BitStream, NaluInfo, SPS, PPS, OutSlices.Last());
				break;
			case ENaluType::SupplementalEnhancementInformation:
				SEI.AddUninitialized();
				Result = ParseSEI(BitStream, NaluInfo, SEI.Last());
				break;
			case ENaluType::SequenceParameterSet:
				Result = ParseSPS(BitStream, NaluInfo, SPS);
				break;
			case ENaluType::PictureParameterSet:
				Result = ParsePPS(BitStream, NaluInfo, SPS, PPS);
				break;
			case ENaluType::AccessUnitDelimiter:
				break;
			case ENaluType::EndOfSequence:
				break;
			case ENaluType::EndOfStream:
				break;
			case ENaluType::FillerData:
				break;
			case ENaluType::SequenceParameterSetExtension:
				break;
			case ENaluType::PrefixNalUnit:
				break;
			case ENaluType::SubsetSequenceParameterSet:
				break;
			case ENaluType::Reserved16:
				Result = FAVResult(EAVResult::Error, TEXT("Unexpected ENaluType::Reserved16"), TEXT("H264"));
				break;
			case ENaluType::Reserved17:
				Result = FAVResult(EAVResult::Error, TEXT("Unexpected ENaluType::Reserved17"), TEXT("H264"));
				break;
			case ENaluType::Reserved18:
				Result = FAVResult(EAVResult::Error, TEXT("Unexpected ENaluType::Reserved18"), TEXT("H264"));
				break;
			case ENaluType::SliceOfAnAuxiliaryCoded:
				break;
			case ENaluType::SliceExtension:
				break;
			case ENaluType::SliceExtensionForDepthView:
				break;
			case ENaluType::Reserved22:
				Result = FAVResult(EAVResult::Error, TEXT("Unexpected ENaluType::Reserved22"), TEXT("H264"));
				break;
			case ENaluType::Reserved23:
				Result = FAVResult(EAVResult::Error, TEXT("Unexpected ENaluType::Reserved23"), TEXT("H264"));
				break;
			case ENaluType::Unspecified24:
				Result = FAVResult(EAVResult::Error, TEXT("Unexpected ENaluType::Unspecified24"), TEXT("H264"));
				break;
			case ENaluType::Unspecified25:
				Result = FAVResult(EAVResult::Error, TEXT("Unexpected ENaluType::Unspecified25"), TEXT("H264"));
				break;
			case ENaluType::Unspecified26:
				Result = FAVResult(EAVResult::Error, TEXT("Unexpected ENaluType::Unspecified26"), TEXT("H264"));
				break;
			case ENaluType::Unspecified27:
				Result = FAVResult(EAVResult::Error, TEXT("Unexpected ENaluType::Unspecified27"), TEXT("H264"));
				break;
			case ENaluType::Unspecified28:
				Result = FAVResult(EAVResult::Error, TEXT("Unexpected ENaluType::Unspecified28"), TEXT("H264"));
				break;
			case ENaluType::Unspecified29:
				Result = FAVResult(EAVResult::Error, TEXT("Unexpected ENaluType::Unspecified29"), TEXT("H264"));
				break;
			case ENaluType::Unspecified30:
				Result = FAVResult(EAVResult::Error, TEXT("Unexpected ENaluType::Unspecified30"), TEXT("H264"));
				break;
			case ENaluType::Unspecified31:
				Result = FAVResult(EAVResult::Error, TEXT("Unexpected ENaluType::Unspecified31"), TEXT("H264"));
				break;
		}

		if (Result.IsNotSuccess())
		{
			return Result;
		}
	}

	return Result;
}

TOptional<uint8> FVideoDecoderConfigH264::ParseQP(FVideoPacket const& Packet)
{
	using namespace UE::AVCodecCore::H264;

	TArray<FNaluH264> FoundNalus;
	if (FindNALUs(Packet, FoundNalus).IsNotSuccess())
	{
		return {};
	}

	// A slice header sits at the front of its NALU, so only a prefix needs converting to RBSP.
	// Sized to cover a header using weighted prediction and a full set of reference list modifications.
	constexpr int32 MaxHeaderBytes = 1024;
	uint8			RBSP[MaxHeaderBytes];

	for (const FNaluH264& NaluInfo : FoundNalus)
	{
		const bool bIsSlice = NaluInfo.Type == ENaluType::SliceOfNonIdrPicture
			|| NaluInfo.Type == ENaluType::SliceIdrPicture
			|| NaluInfo.Type == ENaluType::SliceDataPartitionA;

		// Everything else, SEI and access unit delimiters included, carries nothing we need.
		if (!bIsSlice && NaluInfo.Type != ENaluType::SequenceParameterSet && NaluInfo.Type != ENaluType::PictureParameterSet)
		{
			continue;
		}

		const int32 BytesToConvert = FMath::Min(GetNaluPayloadSize(NaluInfo), MaxHeaderBytes);
		const int32 RBSPSize = EBSPtoRBSP(RBSP, NaluInfo.Data, BytesToConvert);

		FBitstreamReader BitStream(RBSP, RBSPSize);

		if (NaluInfo.Type == ENaluType::SequenceParameterSet)
		{
			ParseSPS(BitStream, NaluInfo, SPS);
			continue;
		}

		if (NaluInfo.Type == ENaluType::PictureParameterSet)
		{
			ParsePPS(BitStream, NaluInfo, SPS, PPS);
			continue;
		}

		Slice_t Slice;
		if (ParseSliceHeader(BitStream, NaluInfo, SPS, PPS, Slice).IsNotSuccess())
		{
			return {};
		}

		// An overrun means the header did not fit in what we converted, or the stream is malformed. Either way the QP read off it is meaningless.
		if (BitStream.HasOverrun() || (BytesToConvert < static_cast<int32>(NaluInfo.Size) && BitStream.NumBytesRemaining() == 0))
		{
			return {};
		}

		// GetLastSliceQP indexes PPS directly and asserts on a set not yet received, which happens when joining mid-stream.
		if (!PPS.Contains(Slice.pic_parameter_set_id))
		{
			return {};
		}

		// A picture split into several slices codes a QP for each, but one sample per frame is enough and stopping here skips the rest.
		TArray<Slice_t> Slices;
		Slices.Add(MoveTemp(Slice));

		const TOptional<int> QP = GetLastSliceQP(Slices);

		return QP.IsSet() ? TOptional<uint8>(static_cast<uint8>(QP.GetValue())) : TOptional<uint8>();
	}

	return {};
}

TOptional<int> FVideoDecoderConfigH264::GetLastSliceQP(TArray<UE::AVCodecCore::H264::Slice_t>& Slices)
{
	using namespace UE::AVCodecCore::H264;

	Slice_t& LastSlice = Slices.Last();
	PPS_t& LastSlicePPS = PPS[LastSlice.pic_parameter_set_id];

	const int QP = 26 + LastSlicePPS.pic_init_qp_minus26 + LastSlice.slice_qp_delta;
	if(QP < 0 || QP > 51)
	{
		FAVResult::Log(EAVResult::Warning, FString::Printf(TEXT("QP of %d was outside of range 0 to 51 inclusive. Defaulting to 0"), QP), TEXT("H264"));
		return TOptional<int>();
	}
	return QP;
}
