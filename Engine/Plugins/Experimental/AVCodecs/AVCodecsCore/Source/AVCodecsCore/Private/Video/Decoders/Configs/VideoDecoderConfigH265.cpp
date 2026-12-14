// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Video/Decoders/Configs/VideoDecoderConfigH265.h"

#include "AVUtility.h"
#include "Video/CodecUtils/CodecUtilsH265.h"

REGISTER_TYPEID(FVideoDecoderConfigH265);

namespace
{
	// FindNALUs points Data past the 2 byte NAL header but Size includes it, so reading Size bytes from Data overruns the NALU by the header size.
	int32 GetNaluPayloadSize(const UE::AVCodecCore::H265::FNaluH265& Nalu)
	{
		constexpr uint64 NaluHeaderSize = 2;
		return Nalu.Size > NaluHeaderSize ? static_cast<int32>(FMath::Min<uint64>(Nalu.Size - NaluHeaderSize, MAX_int32)) : 0;
	}
} // namespace

FAVResult FVideoDecoderConfigH265::Parse(FVideoPacket const& Packet, TArray<UE::AVCodecCore::H265::Slice_t>& OutSlices)
{
	using namespace UE::AVCodecCore::H265;

	TArray<FNaluH265> FoundNalus;

	FAVResult Result;
	Result = FindNALUs(Packet, FoundNalus);

	if (Result.IsNotSuccess())
	{
		return Result;
	}

	for (auto& NaluInfo : FoundNalus)
	{
		Result = EAVResult::Success;

		const int32		PayloadSize = GetNaluPayloadSize(NaluInfo);
		TArray64<uint8> RBSP;
		RBSP.AddUninitialized(PayloadSize);

		int32 RBSPsize = EBSPtoRBSP(RBSP.GetData(), NaluInfo.Data, PayloadSize);
		FBitstreamReader BitStream(RBSP.GetData(), RBSPsize);

		switch (NaluInfo.Type)
		{
			case ENaluType::TRAIL_N:
			case ENaluType::TRAIL_R:
			case ENaluType::TSA_N:
			case ENaluType::TSA_R:
			case ENaluType::STSA_N:
			case ENaluType::STSA_R:
			case ENaluType::RADL_N:
			case ENaluType::RADL_R:
			case ENaluType::RASL_N:
			case ENaluType::RASL_R:
				OutSlices.AddUninitialized();
				Result = ParseSliceHeader(BitStream, NaluInfo, VPS, SPS, PPS, OutSlices.Last());
				break;
			case ENaluType::RSV_VCL_N10:
				checkNoEntry(); // Reserved
				break;
			case ENaluType::RSV_VCL_R11:
				checkNoEntry(); // Reserved
				break;
			case ENaluType::RSV_VCL_N12:
				checkNoEntry(); // Reserved
				break;
			case ENaluType::RSV_VCL_R13:
				checkNoEntry(); // Reserved
				break;
			case ENaluType::RSV_VCL_N14:
				checkNoEntry(); // Reserved
				break;
			case ENaluType::RSV_VCL_R15:
				checkNoEntry(); // Reserved
				break;
			case ENaluType::IDR_W_RADL:
			case ENaluType::IDR_N_LP:
				UE_LOGF(LogTemp, Verbose, "H256 Parsing: Received IDR");
			case ENaluType::BLA_W_LP:
			case ENaluType::BLA_W_RADL:
			case ENaluType::BLA_N_LP:
			case ENaluType::CRA_NUT:
				OutSlices.AddUninitialized();
				Result = ParseSliceHeader(BitStream, NaluInfo, VPS, SPS, PPS, OutSlices.Last());
				break;
			case ENaluType::RSV_IRAP_VCL22:
				checkNoEntry(); // Reserved or Unspecified
				break;
			case ENaluType::RSV_IRAP_VCL23:
				checkNoEntry(); // Reserved or Unspecified
				break;
			case ENaluType::RSV_VCL24:
				checkNoEntry(); // Reserved or Unspecified
				break;
			case ENaluType::RSV_VCL25:
				checkNoEntry(); // Reserved or Unspecified
				break;
			case ENaluType::RSV_VCL26:
				checkNoEntry(); // Reserved or Unspecified
				break;
			case ENaluType::RSV_VCL27:
				checkNoEntry(); // Reserved or Unspecified
				break;
			case ENaluType::RSV_VCL28:
				checkNoEntry(); // Reserved or Unspecified
				break;
			case ENaluType::RSV_VCL29:
				checkNoEntry(); // Reserved or Unspecified
				break;
			case ENaluType::RSV_VCL30:
				checkNoEntry(); // Reserved or Unspecified
				break;
			case ENaluType::RSV_VCL31:
				checkNoEntry(); // Reserved
				break;
			case ENaluType::VPS_NUT:
				Result = ParseVPS(BitStream, NaluInfo, VPS);
				break;
			case ENaluType::SPS_NUT:
				Result = ParseSPS(BitStream, NaluInfo, VPS, SPS);
				break;
			case ENaluType::PPS_NUT:
				Result = ParsePPS(BitStream, NaluInfo, VPS, SPS, PPS);
			case ENaluType::AUD_NUT:
				break;
			case ENaluType::EOS_NUT:
				break;
			case ENaluType::EOB_NUT:
				break;
			case ENaluType::FD_NUT:
				break;
			case ENaluType::PREFIX_SEI_NUT:
			case ENaluType::SUFFIX_SEI_NUT:
				SEI.AddUninitialized();
				Result = ParseSEI(BitStream, NaluInfo, SEI.Last());
				break;
			case ENaluType::RSV_NVCL41:
				checkNoEntry(); // Reserved or Unspecified
				break;
			case ENaluType::RSV_NVCL42:
				checkNoEntry(); // Reserved or Unspecified
				break;
			case ENaluType::RSV_NVCL43:
				checkNoEntry(); // Reserved or Unspecified
				break;
			case ENaluType::RSV_NVCL44:
				checkNoEntry(); // Reserved or Unspecified
				break;
			case ENaluType::RSV_NVCL45:
				checkNoEntry(); // Reserved or Unspecified
				break;
			case ENaluType::RSV_NVCL46:
				checkNoEntry(); // Reserved or Unspecified
				break;
			case ENaluType::RSV_NVCL47:
				checkNoEntry(); // Reserved or Unspecified
				break;
			case ENaluType::UNSPECIFIED:
				checkNoEntry(); // Reserved or Unspecified
				break;
			default:
				checkNoEntry(); // Reserved or Unspecified
				break;
		}

		if (Result.IsNotSuccess())
		{
			return Result;
		}
	}

	return Result;
}

TOptional<uint8> FVideoDecoderConfigH265::ParseQP(FVideoPacket const& Packet)
{
	using namespace UE::AVCodecCore::H265;

	TArray<FNaluH265> FoundNalus;
	if (FindNALUs(Packet, FoundNalus).IsNotSuccess())
	{
		return {};
	}

	// A slice segment header sits at the front of its NALU, so only a prefix needs converting to RBSP.
	// Sized to cover a header using weighted prediction and a full set of reference list modifications.
	constexpr int32 MaxHeaderBytes = 1024;
	uint8			RBSP[MaxHeaderBytes];

	for (const FNaluH265& NaluInfo : FoundNalus)
	{
		// Types 0-9 and 16-21 carry a slice segment header. Reserved ranges are skipped, not asserted on, since this runs against network data.
		const uint8 NaluType = static_cast<uint8>(NaluInfo.Type);
		const bool	bIsSlice = NaluType <= static_cast<uint8>(ENaluType::RASL_R)
			 || (NaluType >= static_cast<uint8>(ENaluType::BLA_W_LP) && NaluType <= static_cast<uint8>(ENaluType::CRA_NUT));

		const bool bIsParameterSet = NaluInfo.Type == ENaluType::VPS_NUT
			|| NaluInfo.Type == ENaluType::SPS_NUT
			|| NaluInfo.Type == ENaluType::PPS_NUT;

		if (!bIsSlice && !bIsParameterSet)
		{
			continue;
		}

		const int32 BytesToConvert = FMath::Min(GetNaluPayloadSize(NaluInfo), MaxHeaderBytes);
		const int32 RBSPSize = EBSPtoRBSP(RBSP, NaluInfo.Data, BytesToConvert);

		FBitstreamReader BitStream(RBSP, RBSPSize);

		if (NaluInfo.Type == ENaluType::VPS_NUT)
		{
			ParseVPS(BitStream, NaluInfo, VPS);
			continue;
		}

		if (NaluInfo.Type == ENaluType::SPS_NUT)
		{
			ParseSPS(BitStream, NaluInfo, VPS, SPS);
			continue;
		}

		if (NaluInfo.Type == ENaluType::PPS_NUT)
		{
			ParsePPS(BitStream, NaluInfo, VPS, SPS, PPS);
			continue;
		}

		Slice_t Slice;
		if (ParseSliceHeader(BitStream, NaluInfo, VPS, SPS, PPS, Slice).IsNotSuccess())
		{
			return {};
		}

		// An overrun means the header did not fit in what we converted, or the stream is malformed. Either way the QP read off it is meaningless.
		if (BitStream.HasOverrun() || (BytesToConvert < static_cast<int32>(NaluInfo.Size) && BitStream.NumBytesRemaining() == 0))
		{
			return {};
		}

		// GetLastSliceQP indexes PPS directly and asserts on a set not yet received, which happens when joining mid-stream.
		if (!PPS.Contains(Slice.slice_pic_parameter_set_id))
		{
			return {};
		}

		// A picture split into several slice segments codes a QP for each, but one sample per frame is enough and stopping here skips the rest.
		TArray<Slice_t> Slices;
		Slices.Add(MoveTemp(Slice));

		const TOptional<int> QP = GetLastSliceQP(Slices);

		return QP.IsSet() ? TOptional<uint8>(static_cast<uint8>(QP.GetValue())) : TOptional<uint8>();
	}

	return {};
}

TOptional<int> FVideoDecoderConfigH265::GetLastSliceQP(TArray<UE::AVCodecCore::H265::Slice_t>& Slices)
{
	using namespace UE::AVCodecCore::H265;

	Slice_t& LastSlice = Slices.Last();
	PPS_t& LastSlicePPS = PPS[LastSlice.slice_pic_parameter_set_id];

	const int QP = 26 + LastSlicePPS.init_qp_minus26 + LastSlice.slice_qp_delta;
	if(QP < 0 || QP > 51)
	{
		FAVResult::Log(EAVResult::Warning, FString::Printf(TEXT("QP of %d was outside of range 0 to 51 inclusive. Defaulting to 0"), QP), TEXT("H265"));
		return TOptional<int>();
	}
	return QP;
}
