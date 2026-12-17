// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "CoreMinimal.h"
#include "Containers/Array.h"
#include "Misc/AutomationTest.h"
#include "Utils/Google/ElectraUtilsVPxVideo.h"

#if WITH_DEV_AUTOMATION_TESTS

/*
	VP9 frame header tests. The frame headers are built bit by bit in the test from the
	VP9 Bitstream & Decoding Process Specification v0.6 (section 6.2 uncompressed_header, 6.2.2 color_config,
	7.2.2 color config semantics).
	No decoder is created and no media is decoded.
*/
namespace ElectraVPxHeaderTests
{
	constexpr EAutomationTestFlags TestFlags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

	/** Writes bits MSB first, the order the VP9 uncompressed header uses. */
	class FVPxHeaderBitWriter
	{
	public:
		void Put(uint32 InValue, int32 InNumBits)
		{
			for (int32 Bit = InNumBits - 1; Bit >= 0; --Bit)
			{
				if ((NumBits & 7) == 0)
				{
					Bytes.Add(0);
				}
				if ((InValue >> Bit) & 1U)
				{
					Bytes.Last() |= (uint8)(0x80U >> (NumBits & 7));
				}
				++NumBits;
			}
		}
		const TArray<uint8>& Get() const
		{
			return Bytes;
		}
	private:
		TArray<uint8> Bytes;
		int32 NumBits = 0;
	};

	struct FVP9KeyFrameFields
	{
		uint32 Profile = 0;
		uint32 TenOrTwelveBit = 0;
		uint32 ColorSpace = 2;
		uint32 ColorRange = 0;
		uint32 SubsamplingX = 1;
		uint32 SubsamplingY = 1;
		uint32 Width = 1920;
		uint32 Height = 1080;
		uint32 RenderWidth = 0;		// 0 = same as the frame size
		uint32 RenderHeight = 0;
	};

	/** Builds a VP9 key frame uncompressed header (frame_marker .. render_size) plus some trailing padding. */
	TArray<uint8> MakeVP9KeyFrame(const FVP9KeyFrameFields& In)
	{
		FVPxHeaderBitWriter W;
		W.Put(2, 2);						// frame_marker
		W.Put(In.Profile & 1U, 1);			// profile_low_bit
		W.Put((In.Profile >> 1) & 1U, 1);	// profile_high_bit
		if (In.Profile == 3)
		{
			W.Put(0, 1);					// reserved_zero
		}
		W.Put(0, 1);						// show_existing_frame
		W.Put(0, 1);						// frame_type = KEY_FRAME
		W.Put(1, 1);						// show_frame
		W.Put(0, 1);						// error_resilient_mode
		W.Put(0x49, 8);						// frame_sync_code
		W.Put(0x83, 8);
		W.Put(0x42, 8);
		if (In.Profile >= 2)
		{
			W.Put(In.TenOrTwelveBit, 1);
		}
		W.Put(In.ColorSpace, 3);
		if (In.ColorSpace != 7)
		{
			W.Put(In.ColorRange, 1);
			if (In.Profile == 1 || In.Profile == 3)
			{
				W.Put(In.SubsamplingX, 1);
				W.Put(In.SubsamplingY, 1);
				W.Put(0, 1);				// reserved_zero
			}
		}
		else if (In.Profile == 1 || In.Profile == 3)
		{
			W.Put(0, 1);					// reserved_zero
		}
		W.Put(In.Width - 1, 16);			// frame_width_minus_1
		W.Put(In.Height - 1, 16);			// frame_height_minus_1
		const bool bRenderDiffers = In.RenderWidth != 0;
		W.Put(bRenderDiffers ? 1 : 0, 1);	// render_and_frame_size_different
		if (bRenderDiffers)
		{
			W.Put(In.RenderWidth - 1, 16);
			W.Put(In.RenderHeight - 1, 16);
		}
		W.Put(0, 32);						// rest of the frame header (not parsed)
		return W.Get();
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraVP9HeaderFormatTest, "Media.ElectraCodecs.Contract.VPxHeaders.VP9KeyFrameFormat", ElectraVPxHeaderTests::TestFlags)
bool FElectraVP9HeaderFormatTest::RunTest(const FString& Parameters)
{
	using namespace ElectraDecodersUtil::VPxVideo;
	using namespace ElectraVPxHeaderTests;
	using FHdr = FVP9UncompressedHeader;

	// Profile 0: always 8 bit 4:2:0, BT.709 studio swing, render size equals frame size.
	{
		FVP9KeyFrameFields K;
		const TArray<uint8> Bytes = MakeVP9KeyFrame(K);
		FHdr H;
		TestTrue(TEXT("Profile 0 key frame parses"), ParseVP9UncompressedHeader(H, Bytes.GetData(), Bytes.Num()));
		TestTrue(TEXT("Profile 0 is a key frame"), H.IsKeyframe());
		TestEqual(TEXT("Profile 0 profile"), H.GetProfile(), 0);
		TestEqual(TEXT("Profile 0 bit depth"), H.GetBitDepth(), 8);
		TestEqual(TEXT("Profile 0 color space"), (int32)H.GetColorSpace(), (int32)FHdr::CS_BT_709);
		TestEqual(TEXT("Profile 0 color range"), (int32)H.GetColorRange(), (int32)FHdr::CR_StudioSwing);
		TestEqual(TEXT("Profile 0 subsampling"), (int32)H.GetSubSampling(), (int32)FHdr::SS_YUV_420);
		TestEqual(TEXT("Profile 0 width"), H.frame_width, 1920U);
		TestEqual(TEXT("Profile 0 height"), H.frame_height, 1080U);
		TestEqual(TEXT("Profile 0 render width"), H.render_width, 1920U);
		TestEqual(TEXT("Profile 0 render height"), H.render_height, 1080U);
	}
	// Profile 2 with ten_or_twelve_bit 1: 12 bit, BT.2020 full swing, render size differs.
	{
		FVP9KeyFrameFields K;
		K.Profile = 2;
		K.TenOrTwelveBit = 1;
		K.ColorSpace = 5;
		K.ColorRange = 1;
		K.Width = 3840;
		K.Height = 2160;
		K.RenderWidth = 1920;
		K.RenderHeight = 1080;
		const TArray<uint8> Bytes = MakeVP9KeyFrame(K);
		FHdr H;
		TestTrue(TEXT("Profile 2 key frame parses"), ParseVP9UncompressedHeader(H, Bytes.GetData(), Bytes.Num()));
		TestEqual(TEXT("Profile 2 profile"), H.GetProfile(), 2);
		TestEqual(TEXT("Profile 2 twelve bit"), H.GetBitDepth(), 12);
		TestEqual(TEXT("Profile 2 color space"), (int32)H.GetColorSpace(), (int32)FHdr::CS_BT_2020);
		TestEqual(TEXT("Profile 2 color range"), (int32)H.GetColorRange(), (int32)FHdr::CR_FullSwing);
		TestEqual(TEXT("Profile 2 subsampling"), (int32)H.GetSubSampling(), (int32)FHdr::SS_YUV_420);
		TestEqual(TEXT("Profile 2 width"), H.frame_width, 3840U);
		TestEqual(TEXT("Profile 2 render width"), H.render_width, 1920U);
		TestEqual(TEXT("Profile 2 render height"), H.render_height, 1080U);
	}
	// Profile 2 with ten_or_twelve_bit 0: 10 bit.
	{
		FVP9KeyFrameFields K;
		K.Profile = 2;
		const TArray<uint8> Bytes = MakeVP9KeyFrame(K);
		FHdr H;
		TestTrue(TEXT("Profile 2 ten bit parses"), ParseVP9UncompressedHeader(H, Bytes.GetData(), Bytes.Num()));
		TestEqual(TEXT("Profile 2 ten bit"), H.GetBitDepth(), 10);
	}
	// Profile 1, 4:4:4 signalled with both subsampling bits 0.
	{
		FVP9KeyFrameFields K;
		K.Profile = 1;
		K.ColorSpace = 1;
		K.SubsamplingX = 0;
		K.SubsamplingY = 0;
		const TArray<uint8> Bytes = MakeVP9KeyFrame(K);
		FHdr H;
		TestTrue(TEXT("Profile 1 key frame parses"), ParseVP9UncompressedHeader(H, Bytes.GetData(), Bytes.Num()));
		TestEqual(TEXT("Profile 1 profile"), H.GetProfile(), 1);
		TestEqual(TEXT("Profile 1 bit depth"), H.GetBitDepth(), 8);
		TestEqual(TEXT("Profile 1 color space"), (int32)H.GetColorSpace(), (int32)FHdr::CS_BT_601);
		TestEqual(TEXT("Profile 1 subsampling"), (int32)H.GetSubSampling(), (int32)FHdr::SS_YUV_444);
	}
	// Profile 3 sRGB: implied full swing and 4:4:4, ten_or_twelve_bit 0 = 10 bit.
	{
		FVP9KeyFrameFields K;
		K.Profile = 3;
		K.ColorSpace = 7;
		const TArray<uint8> Bytes = MakeVP9KeyFrame(K);
		FHdr H;
		TestTrue(TEXT("Profile 3 RGB key frame parses"), ParseVP9UncompressedHeader(H, Bytes.GetData(), Bytes.Num()));
		TestEqual(TEXT("Profile 3 profile"), H.GetProfile(), 3);
		TestEqual(TEXT("Profile 3 bit depth"), H.GetBitDepth(), 10);
		TestEqual(TEXT("Profile 3 color space"), (int32)H.GetColorSpace(), (int32)FHdr::CS_RGB);
		TestEqual(TEXT("Profile 3 RGB is full swing"), (int32)H.GetColorRange(), (int32)FHdr::CR_FullSwing);
		TestEqual(TEXT("Profile 3 RGB is 4:4:4"), (int32)H.GetSubSampling(), (int32)FHdr::SS_YUV_444);
	}
	// A shown inter frame is not a key frame.
	{
		FVPxHeaderBitWriter W;
		W.Put(2, 2);	// frame_marker
		W.Put(0, 2);	// profile 0
		W.Put(0, 1);	// show_existing_frame
		W.Put(1, 1);	// frame_type = NON_KEY_FRAME
		W.Put(1, 1);	// show_frame
		W.Put(0, 1);	// error_resilient_mode
		W.Put(0, 32);	// reset_frame_context and the rest
		FHdr H;
		TestTrue(TEXT("Inter frame parses"), ParseVP9UncompressedHeader(H, W.Get().GetData(), W.Get().Num()));
		TestFalse(TEXT("Inter frame is not a key frame"), H.IsKeyframe());
	}
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
