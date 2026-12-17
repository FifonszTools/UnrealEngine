// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "RecorderH264.h"

#if !UE_BUILD_SHIPPING

#include "Templates/Tuple.h"

namespace UE::RealtimeRecorder::H264
{
	namespace Private
	{
		enum class ENalUnitType : uint8
		{
			IdrSlice = 5,
			Sps = 7,
			Pps = 8,
			AccessUnitDelimiter = 9,
		};

		/** Reads Exp-Golomb coded fields from an RBSP (emulation prevention bytes already removed). */
		class FBitReader
		{
		public:
			explicit FBitReader(TConstArrayView<uint8> InData)
				: Data(InData)
			{
			}

			uint32 ReadBits(int32 Count)
			{
				uint32 Value = 0;
				for (int32 Index = 0; Index < Count; ++Index)
				{
					const int64 ByteIndex = BitPosition >> 3;
					const uint32 Bit = ByteIndex < Data.Num() ? (Data[ByteIndex] >> (7 - (BitPosition & 7))) & 1 : 0;
					Value = (Value << 1) | Bit;
					++BitPosition;
				}
				return Value;
			}

			uint32 ReadUnsignedExpGolomb()
			{
				int32 LeadingZeros = 0;
				while (ReadBits(1) == 0 && LeadingZeros < 32)
				{
					++LeadingZeros;
				}
				if (LeadingZeros >= 32)
				{
					return 0;
				}
				return (1u << LeadingZeros) - 1 + ReadBits(LeadingZeros);
			}

		private:
			TConstArrayView<uint8> Data;
			int64 BitPosition = 0;
		};

		TArray<uint8> RemoveEmulationPrevention(TConstArrayView<uint8> Nal)
		{
			TArray<uint8> Rbsp;
			Rbsp.Reserve(Nal.Num());
			int32 ZeroCount = 0;
			for (const uint8 Byte : Nal)
			{
				if (ZeroCount >= 2 && Byte == 0x03)
				{
					ZeroCount = 0;
					continue;
				}
				ZeroCount = Byte == 0 ? ZeroCount + 1 : 0;
				Rbsp.Add(Byte);
			}
			return Rbsp;
		}

		bool IsHighProfileFamily(uint8 ProfileIdc)
		{
			return ProfileIdc == 100 || ProfileIdc == 110 || ProfileIdc == 122 || ProfileIdc == 244 || ProfileIdc == 44
				|| ProfileIdc == 83 || ProfileIdc == 86 || ProfileIdc == 118 || ProfileIdc == 128 || ProfileIdc == 138
				|| ProfileIdc == 139 || ProfileIdc == 134 || ProfileIdc == 135;
		}
	}

	FAccessUnit ConvertAnnexBToSample(TConstArrayView64<uint8> AnnexB)
	{
		using namespace Private;

		FAccessUnit Result;
		Result.Sample.Reserve(static_cast<int32>(AnnexB.Num()));

		TArray<TPair<int64, int64>> NalRanges;
		// All AVCodecs H.264 encoders (NVENC, AMF, WMF, and VideoToolbox via H264CMSampleBufferToAnnexBBuffer) emit Annex B.
		// NAL boundaries: each start code is 00 00 01, optionally preceded by one more zero byte.
		int64 NalStart = INDEX_NONE;
		for (int64 Index = 0; Index + 2 < AnnexB.Num(); ++Index)
		{
			if (AnnexB[Index] == 0 && AnnexB[Index + 1] == 0 && AnnexB[Index + 2] == 1)
			{
				if (NalStart != INDEX_NONE)
				{
					int64 NalEnd = Index;
					while (NalEnd > NalStart && AnnexB[NalEnd - 1] == 0)
					{
						--NalEnd;
					}
					NalRanges.Emplace(NalStart, NalEnd);
				}
				NalStart = Index + 3;
				Index += 2;
			}
		}
		if (NalStart != INDEX_NONE && NalStart < AnnexB.Num())
		{
			NalRanges.Emplace(NalStart, AnnexB.Num());
		}

		for (const TPair<int64, int64>& Range : NalRanges)
		{
			const int64 Size = Range.Value - Range.Key;
			if (Size <= 0)
			{
				continue;
			}
			const uint8* const Nal = AnnexB.GetData() + Range.Key;
			const ENalUnitType Type = static_cast<ENalUnitType>(Nal[0] & 0x1f);
			switch (Type)
			{
			case ENalUnitType::Sps:
				Result.Sps = TArray<uint8>(Nal, static_cast<int32>(Size));
				break;
			case ENalUnitType::Pps:
				Result.Pps = TArray<uint8>(Nal, static_cast<int32>(Size));
				break;
			case ENalUnitType::AccessUnitDelimiter:
				break;
			default:
				Result.bHasIdrSlice |= Type == ENalUnitType::IdrSlice;
				Result.Sample.Add(static_cast<uint8>(Size >> 24));
				Result.Sample.Add(static_cast<uint8>(Size >> 16));
				Result.Sample.Add(static_cast<uint8>(Size >> 8));
				Result.Sample.Add(static_cast<uint8>(Size));
				Result.Sample.Append(Nal, static_cast<int32>(Size));
				break;
			}
		}
		return Result;
	}

	TArray<uint8> MakeAvcDecoderConfigurationRecord(TConstArrayView<uint8> Sps, TConstArrayView<uint8> Pps)
	{
		using namespace Private;

		if (Sps.Num() < 4 || Pps.IsEmpty())
		{
			return {};
		}

		const uint8 ProfileIdc = Sps[1];
		TArray<uint8> Record;
		Record.Add(1);			// configurationVersion
		Record.Add(ProfileIdc);	// AVCProfileIndication
		Record.Add(Sps[2]);		// profile_compatibility
		Record.Add(Sps[3]);		// AVCLevelIndication
		Record.Add(0xfc | 3);	// reserved, lengthSizeMinusOne = 3
		Record.Add(0xe0 | 1);	// reserved, numOfSequenceParameterSets = 1
		Record.Add(static_cast<uint8>(Sps.Num() >> 8));
		Record.Add(static_cast<uint8>(Sps.Num()));
		Record.Append(Sps.GetData(), Sps.Num());
		Record.Add(1);			// numOfPictureParameterSets
		Record.Add(static_cast<uint8>(Pps.Num() >> 8));
		Record.Add(static_cast<uint8>(Pps.Num()));
		Record.Append(Pps.GetData(), Pps.Num());

		if (IsHighProfileFamily(ProfileIdc))
		{
			// The High profile extension fields are required by 14496-15; they repeat what the SPS says.
			const TArray<uint8> Rbsp = RemoveEmulationPrevention(Sps.RightChop(4));
			FBitReader Reader(Rbsp);
			Reader.ReadUnsignedExpGolomb();	// seq_parameter_set_id
			const uint32 ChromaFormatIdc = Reader.ReadUnsignedExpGolomb();
			if (ChromaFormatIdc == 3)
			{
				Reader.ReadBits(1);			// separate_colour_plane_flag
			}
			const uint32 BitDepthLumaMinus8 = Reader.ReadUnsignedExpGolomb();
			const uint32 BitDepthChromaMinus8 = Reader.ReadUnsignedExpGolomb();

			Record.Add(static_cast<uint8>(0xfc | (ChromaFormatIdc & 3)));
			Record.Add(static_cast<uint8>(0xf8 | (BitDepthLumaMinus8 & 7)));
			Record.Add(static_cast<uint8>(0xf8 | (BitDepthChromaMinus8 & 7)));
			Record.Add(0);			// numOfSequenceParameterSetExt
		}
		return Record;
	}
}

#endif // !UE_BUILD_SHIPPING
