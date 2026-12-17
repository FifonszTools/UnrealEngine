// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "CoreMinimal.h"
#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "MP4Utilities.h"
#include "MP4BoxBase.h"
#include "MP4Boxes.h"
#include "MP4Track.h"

/*
	Tests for the ISO/IEC 14496-12 box parsing that the Electra player uses for mp4 files and fragmented
	mp4 segments (MP4Utilities and MP4Boxes modules). All box bytes are built in code with a small big-endian writer.
*/

namespace ElectraMP4BoxTests
{
	using namespace MP4Utilities;
	using namespace MP4Boxes;


	/** Small big-endian byte writer used to build box payloads. */
	struct FWriter
	{
		TArray<uint8> Bytes;

		FWriter& U8(uint8 In)
		{
			Bytes.Add(In);
			return *this;
		}
		FWriter& U16(uint16 In)
		{
			return U8((uint8)(In >> 8)).U8((uint8)In);
		}
		FWriter& U32(uint32 In)
		{
			return U16((uint16)(In >> 16)).U16((uint16)In);
		}
		FWriter& U64(uint64 In)
		{
			return U32((uint32)(In >> 32)).U32((uint32)In);
		}
		FWriter& I32(int32 In)
		{
			return U32((uint32)In);
		}
		FWriter& FourCC(const char* In)
		{
			return U8(In[0]).U8(In[1]).U8(In[2]).U8(In[3]);
		}
		FWriter& VersionFlags(uint8 InVersion, uint32 InFlags)
		{
			return U32((uint32(InVersion) << 24) | (InFlags & 0x00ffffffU));
		}
		FWriter& Zeros(int32 InNum)
		{
			Bytes.AddZeroed(InNum);
			return *this;
		}
		FWriter& Append(const TArray<uint8>& In)
		{
			Bytes.Append(In);
			return *this;
		}
	};

	/** Builds a box with a regular 32 bit size field. */
	static TArray<uint8> Box(const char* InType, const TArray<uint8>& InPayload)
	{
		FWriter w;
		w.U32((uint32)(8 + InPayload.Num())).FourCC(InType).Append(InPayload);
		return w.Bytes;
	}

	/** Builds a full box (version and flags in front of the payload). */
	static TArray<uint8> FullBox(const char* InType, uint8 InVersion, uint32 InFlags, const TArray<uint8>& InPayload)
	{
		FWriter w;
		w.VersionFlags(InVersion, InFlags).Append(InPayload);
		return Box(InType, w.Bytes);
	}

	static TArray<uint8> Concat(std::initializer_list<TArray<uint8>> InParts)
	{
		TArray<uint8> Out;
		for(const TArray<uint8>& Part : InParts)
		{
			Out.Append(Part);
		}
		return Out;
	}

	/** Parses a complete box (including all children) from a buffer that starts with the box header. */
	static TSharedPtr<FMP4BoxBase, ESPMode::ThreadSafe> ParseTree(const TArray<uint8>& InBytes)
	{
		TSharedPtr<FMP4BoxData, ESPMode::ThreadSafe> Root = CreateBoxDataFromBuffer(InBytes, 0);
		if (!Root.IsValid())
		{
			return nullptr;
		}
		FMP4BoxTreeParser Parser;
		if (!Parser.ParseBoxTree(Root))
		{
			return nullptr;
		}
		return Parser.GetBoxTree();
	}

	template<typename T>
	static TSharedPtr<T, ESPMode::ThreadSafe> ParseLeaf(FAutomationTestBase& InTest, const TArray<uint8>& InBytes, const char* InType)
	{
		TSharedPtr<FMP4BoxBase, ESPMode::ThreadSafe> Tree = ParseTree(InBytes);
		if (!InTest.TestTrue(FString::Printf(TEXT("`%hs` box parses"), InType), Tree.IsValid()))
		{
			return nullptr;
		}
		return StaticCastSharedPtr<T>(Tree);
	}

	static int32 FindFourCC(const TArray<uint8>& InBytes, const char* InType)
	{
		for(int32 i=4; i+4<=InBytes.Num(); ++i)
		{
			if (InBytes[i] == (uint8)InType[0] && InBytes[i+1] == (uint8)InType[1] && InBytes[i+2] == (uint8)InType[2] && InBytes[i+3] == (uint8)InType[3])
			{
				return i - 4;
			}
		}
		return -1;
	}

	static TArray<uint8> FtypBox()
	{
		FWriter w;
		w.FourCC("isom").U32(0).FourCC("iso6");
		return Box("ftyp", w.Bytes);
	}

	static TArray<uint8> MvhdV0(uint32 InTimescale, uint32 InDuration)
	{
		FWriter w;
		w.U32(0).U32(0).U32(InTimescale).U32(InDuration).Zeros(80);
		return FullBox("mvhd", 0, 0, w.Bytes);
	}

	static TArray<uint8> TkhdV0(uint32 InTrackID, uint32 InDuration, uint32 InWidth16_16, uint32 InHeight16_16)
	{
		FWriter w;
		w.U32(0).U32(0).U32(InTrackID).U32(0).U32(InDuration).Zeros(8).U16(0).U16(0).U16(0).U16(0);
		const int32 Matrix[9] { 0x00010000, 0, 0, 0, 0x00010000, 0, 0, 0, 0x40000000 };
		for(int32 m : Matrix)
		{
			w.I32(m);
		}
		w.U32(InWidth16_16).U32(InHeight16_16);
		return FullBox("tkhd", 0, 3, w.Bytes);
	}

	static TArray<uint8> MdhdV0(uint32 InTimescale, uint32 InDuration, uint16 InLanguage)
	{
		FWriter w;
		w.U32(0).U32(0).U32(InTimescale).U32(InDuration).U16(InLanguage).U16(0);
		return FullBox("mdhd", 0, 0, w.Bytes);
	}

	static TArray<uint8> MdhdV1(uint32 InTimescale, uint64 InDuration, uint16 InLanguage)
	{
		FWriter w;
		w.U64(0).U64(0).U32(InTimescale).U64(InDuration).U16(InLanguage).U16(0);
		return FullBox("mdhd", 1, 0, w.Bytes);
	}

	static TArray<uint8> HdlrVide()
	{
		FWriter w;
		w.U32(0).FourCC("vide").U32(0).U32(0).U32(0).U8('V').U8('i').U8('d').U8(0);
		return FullBox("hdlr", 0, 0, w.Bytes);
	}

	struct FCount
	{
		uint32 Count;
		int32 Value;
	};

	static TArray<uint8> Stts(std::initializer_list<FCount> InEntries)
	{
		FWriter w;
		w.U32((uint32)InEntries.size());
		for(const FCount& e : InEntries)
		{
			w.U32(e.Count).U32((uint32)e.Value);
		}
		return FullBox("stts", 0, 0, w.Bytes);
	}

	static TArray<uint8> CttsV1(std::initializer_list<FCount> InEntries)
	{
		FWriter w;
		w.U32((uint32)InEntries.size());
		for(const FCount& e : InEntries)
		{
			w.U32(e.Count).I32(e.Value);
		}
		return FullBox("ctts", 1, 0, w.Bytes);
	}

	struct FStscEntry
	{
		uint32 FirstChunk;
		uint32 SamplesPerChunk;
		uint32 SampleDescriptionIndex;
	};

	static TArray<uint8> Stsc(std::initializer_list<FStscEntry> InEntries)
	{
		FWriter w;
		w.U32((uint32)InEntries.size());
		for(const FStscEntry& e : InEntries)
		{
			w.U32(e.FirstChunk).U32(e.SamplesPerChunk).U32(e.SampleDescriptionIndex);
		}
		return FullBox("stsc", 0, 0, w.Bytes);
	}

	static TArray<uint8> StszPerSample(std::initializer_list<uint32> InSizes)
	{
		FWriter w;
		w.U32(0).U32((uint32)InSizes.size());
		for(uint32 s : InSizes)
		{
			w.U32(s);
		}
		return FullBox("stsz", 0, 0, w.Bytes);
	}

	static TArray<uint8> Stco(std::initializer_list<uint32> InOffsets)
	{
		FWriter w;
		w.U32((uint32)InOffsets.size());
		for(uint32 o : InOffsets)
		{
			w.U32(o);
		}
		return FullBox("stco", 0, 0, w.Bytes);
	}

	static TArray<uint8> StssFirstOnly()
	{
		FWriter w;
		w.U32(1).U32(1);
		return FullBox("stss", 0, 0, w.Bytes);
	}

	/** Builds a `moov` box with a single video track out of the given sample table boxes. */
	static TArray<uint8> MoovWithTrack(const TArray<uint8>& InMdhd, const TArray<uint8>& InStblChildren)
	{
		TArray<uint8> Stbl = Box("stbl", InStblChildren);
		TArray<uint8> Minf = Box("minf", Stbl);
		TArray<uint8> Mdia = Box("mdia", Concat({ InMdhd, HdlrVide(), Minf }));
		TArray<uint8> Trak = Box("trak", Concat({ TkhdV0(1, 4000, 640 << 16, 360 << 16), Mdia }));
		return Box("moov", Concat({ MvhdV0(1000, 4000), Trak }));
	}

	/** Parses a `moov` box and prepares its first track. Returns the prepared track, or null with the error message set. */
	static TSharedPtr<FMP4Track, ESPMode::ThreadSafe> PrepareTrack(FAutomationTestBase& InTest, const TArray<uint8>& InMoov, TSharedPtr<FMP4BoxBase, ESPMode::ThreadSafe>& OutMoovTree, FString& OutError)
	{
		OutMoovTree = ParseTree(InMoov);
		if (!InTest.TestTrue(TEXT("`moov` box tree parses"), OutMoovTree.IsValid()))
		{
			return nullptr;
		}
		TSharedPtr<FMP4BoxTRAK, ESPMode::ThreadSafe> Trak = OutMoovTree->FindBoxRecursive<FMP4BoxTRAK>(MakeBoxAtom('t','r','a','k'));
		if (!InTest.TestTrue(TEXT("`trak` box is found"), Trak.IsValid()))
		{
			return nullptr;
		}
		TSharedPtr<FMP4Track, ESPMode::ThreadSafe> Track = FMP4Track::Create(Trak, nullptr);
		const FFractionalTime MovieDuration(4000, 1000);
		if (!Track->Prepare(MovieDuration, MovieDuration))
		{
			OutError = Track->GetLastError();
			return nullptr;
		}
		return Track;
	}
}

using namespace ElectraMP4BoxTests;


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraMP4BoxHeaderSizeFieldsTest, "Media.Electra.Contract.MP4.BoxHeader.SizeFields", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FElectraMP4BoxHeaderSizeFieldsTest::RunTest(const FString& Parameters)
{
	// ISO/IEC 14496-12 4.2: size 1 means a 64 bit largesize follows the type, size 0 means the box extends to the end of the file.
	{
		FWriter w;
		w.U32(1).FourCC("free").U64(16 + 4).U32(0xdeadbeef);
		FMP4AtomReader ar(w.Bytes);
		FMP4BoxInfo bi;
		TestTrue(TEXT("largesize box parses"), ar.ParseIntoBoxInfo(bi, 100));
		TestEqual(TEXT("largesize: size is the 64 bit value"), bi.Size, (int64)20);
		TestEqual(TEXT("largesize: payload starts after 16 header bytes"), bi.DataOffset, 16U);
		TestEqual(TEXT("largesize: payload size"), bi.Data.Num(), 4);
		TestEqual(TEXT("largesize: file offset is kept"), bi.Offset, (int64)100);
		TestEqual(TEXT("largesize: type"), bi.Type, MakeBoxAtom('f','r','e','e'));
	}
	{
		FWriter w;
		w.U32(0).FourCC("mdat").Zeros(10);
		FMP4AtomReader ar(w.Bytes);
		FMP4BoxInfo bi;
		TestTrue(TEXT("size 0 box parses"), ar.ParseIntoBoxInfo(bi, 0));
		TestEqual(TEXT("size 0: box extends to the end of the data"), bi.Size, (int64)18);
		TestEqual(TEXT("size 0: payload is the rest of the data"), bi.Data.Num(), 10);
	}
	{
		FWriter w;
		w.U32(8 + 16 + 4).FourCC("uuid");
		for(int32 i=0; i<16; ++i)
		{
			w.U8((uint8)(0xa0 + i));
		}
		w.U32(7);
		FMP4AtomReader ar(w.Bytes);
		FMP4BoxInfo bi;
		TestTrue(TEXT("uuid box parses"), ar.ParseIntoBoxInfo(bi, 0));
		TestEqual(TEXT("uuid: payload starts after the extended type"), bi.DataOffset, 24U);
		TestEqual(TEXT("uuid: first extended type byte"), bi.UUID[0], (uint8)0xa0);
		TestEqual(TEXT("uuid: last extended type byte"), bi.UUID[15], (uint8)0xaf);
		TestEqual(TEXT("uuid: payload size"), bi.Data.Num(), 4);
	}
	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraMP4BoxHeaderMalformedTest, "Media.Electra.Contract.MP4.BoxHeader.MalformedRejected", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FElectraMP4BoxHeaderMalformedTest::RunTest(const FString& Parameters)
{
	auto Parses = [](const TArray<uint8>& InBytes) -> bool
	{
		FMP4AtomReader ar(InBytes);
		FMP4BoxInfo bi;
		return ar.ParseIntoBoxInfo(bi, 0);
	};
	{
		FWriter w;
		w.U32(7).FourCC("free").Zeros(8);
		TestFalse(TEXT("size smaller than the 8 byte header is rejected"), Parses(w.Bytes));
	}
	{
		FWriter w;
		w.U32(1).FourCC("free").U64(12).Zeros(8);
		TestFalse(TEXT("largesize smaller than the 16 byte header is rejected"), Parses(w.Bytes));
	}
	{
		FWriter w;
		w.U32(1).FourCC("free").U64(0x8000000000000010ULL).Zeros(8);
		TestFalse(TEXT("largesize that does not fit a signed 64 bit value is rejected"), Parses(w.Bytes));
	}
	{
		FWriter w;
		w.U32(100).FourCC("moov").Zeros(10);
		TestFalse(TEXT("box larger than the available data is rejected"), Parses(w.Bytes));
	}
	{
		FWriter w;
		w.U32(16).U8('f').U8('r');
		TestFalse(TEXT("header cut inside the type is rejected"), Parses(w.Bytes));
	}
	{
		FWriter w;
		w.U32(1).FourCC("free").U32(0);
		TestFalse(TEXT("largesize cut short is rejected"), Parses(w.Bytes));
	}
	{
		FWriter w;
		w.U32(24).FourCC("uuid").Zeros(8);
		TestFalse(TEXT("uuid box without the full 16 byte extended type is rejected"), Parses(w.Bytes));
	}
	TestFalse(TEXT("empty data is rejected"), Parses(TArray<uint8>()));
	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraMP4RootBoxLocatorTest, "Media.Electra.Contract.MP4.RootBoxLocator.SizesAndSkipping", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FElectraMP4RootBoxLocatorTest::RunTest(const FString& Parameters)
{
	// Unknown root box is listed but its data is not read; well known boxes are read.
	{
		FWriter Unknown;
		Unknown.U32(12).FourCC("zzzz").U32(0x01020304);
		TArray<uint8> Moov = Box("moov", MvhdV0(1000, 1));
		TArray<uint8> File = Concat({ FtypBox(), Unknown.Bytes, Moov });
		TArray<TSharedPtr<FMP4BoxData, ESPMode::ThreadSafe>> Boxes;
		TestTrue(TEXT("locator succeeds on ftyp + unknown + moov"), FMP4BoxLocator::LocateAndReadRootBoxesFromBuffer(Boxes, File));
		if (TestEqual(TEXT("three root boxes"), Boxes.Num(), 3))
		{
			TestEqual(TEXT("first is ftyp"), Boxes[0]->Type, MakeBoxAtom('f','t','y','p'));
			TestEqual(TEXT("ftyp payload read"), Boxes[0]->Data.Num(), 12);
			TestEqual(TEXT("unknown box type is reported"), Boxes[1]->Type, MakeBoxAtom('z','z','z','z'));
			TestEqual(TEXT("unknown box offset"), Boxes[1]->Offset, (int64)20);
			TestEqual(TEXT("unknown box data is not read"), Boxes[1]->Data.Num(), 0);
			TestEqual(TEXT("moov offset"), Boxes[2]->Offset, (int64)32);
			TestEqual(TEXT("moov size"), Boxes[2]->Size, (int64)Moov.Num());
			TestEqual(TEXT("moov payload read"), Boxes[2]->Data.Num(), Moov.Num() - 8);
		}
	}
	// size 0 on the last box extends it to the end of the file.
	{
		FWriter Free;
		Free.U32(0).FourCC("free").Zeros(12);
		TArray<uint8> File = Concat({ FtypBox(), Free.Bytes });
		TArray<TSharedPtr<FMP4BoxData, ESPMode::ThreadSafe>> Boxes;
		TestTrue(TEXT("locator accepts size 0 on the last box"), FMP4BoxLocator::LocateAndReadRootBoxesFromBuffer(Boxes, File));
		if (TestEqual(TEXT("two root boxes"), Boxes.Num(), 2))
		{
			TestEqual(TEXT("size 0 box size is the rest of the file"), Boxes[1]->Size, (int64)20);
			TestEqual(TEXT("size 0 box payload"), Boxes[1]->Data.Num(), 12);
		}
	}
	// 64 bit largesize in a root box.
	{
		FWriter Free;
		Free.U32(1).FourCC("free").U64(16 + 4).U32(0);
		TArray<uint8> File = Concat({ FtypBox(), Free.Bytes, Box("moov", TArray<uint8>()) });
		TArray<TSharedPtr<FMP4BoxData, ESPMode::ThreadSafe>> Boxes;
		TestTrue(TEXT("locator accepts largesize"), FMP4BoxLocator::LocateAndReadRootBoxesFromBuffer(Boxes, File));
		if (TestEqual(TEXT("three root boxes with largesize"), Boxes.Num(), 3))
		{
			TestEqual(TEXT("largesize box size"), Boxes[1]->Size, (int64)20);
			TestEqual(TEXT("largesize box data offset"), Boxes[1]->DataOffset, 16U);
			TestEqual(TEXT("box after largesize box starts at the right offset"), Boxes[2]->Offset, (int64)40);
		}
	}
	// Malformed root boxes make the locator fail.
	{
		FWriter Bad;
		Bad.U32(4).FourCC("free").Zeros(8);
		TArray<uint8> File = Concat({ FtypBox(), Bad.Bytes });
		TArray<TSharedPtr<FMP4BoxData, ESPMode::ThreadSafe>> Boxes;
		TestFalse(TEXT("locator rejects a size smaller than the header"), FMP4BoxLocator::LocateAndReadRootBoxesFromBuffer(Boxes, File));
	}
	{
		FWriter Bad;
		Bad.U32(1).FourCC("free").U64(8).Zeros(8);
		TArray<uint8> File = Concat({ FtypBox(), Bad.Bytes });
		TArray<TSharedPtr<FMP4BoxData, ESPMode::ThreadSafe>> Boxes;
		TestFalse(TEXT("locator rejects a largesize smaller than the header"), FMP4BoxLocator::LocateAndReadRootBoxesFromBuffer(Boxes, File));
	}
	{
		FWriter Bad;
		Bad.U32(100).FourCC("moov").Zeros(10);
		TArray<uint8> File = Concat({ FtypBox(), Bad.Bytes });
		TArray<TSharedPtr<FMP4BoxData, ESPMode::ThreadSafe>> Boxes;
		TestFalse(TEXT("locator rejects a truncated box"), FMP4BoxLocator::LocateAndReadRootBoxesFromBuffer(Boxes, File));
	}
	{
		TArray<TSharedPtr<FMP4BoxData, ESPMode::ThreadSafe>> Boxes;
		TestFalse(TEXT("locator rejects empty data"), FMP4BoxLocator::LocateAndReadRootBoxesFromBuffer(Boxes, TArray<uint8>()));
	}
	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraMP4BoxTreeHierarchyTest, "Media.Electra.Contract.MP4.BoxTree.Hierarchy", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FElectraMP4BoxTreeHierarchyTest::RunTest(const FString& Parameters)
{
	TArray<uint8> Moov = MoovWithTrack(MdhdV0(1000, 4000, 0x15c7), Concat({ Stts({{1, 1000}}), Stsc({{1, 1, 1}}), StszPerSample({10}), Stco({100}) }));
	TSharedPtr<FMP4BoxBase, ESPMode::ThreadSafe> Tree = ParseTree(Moov);
	if (!TestTrue(TEXT("moov parses"), Tree.IsValid()))
	{
		return false;
	}
	TestEqual(TEXT("root is moov"), Tree->GetType(), MakeBoxAtom('m','o','o','v'));
	TestFalse(TEXT("moov is a container"), Tree->IsLeafBox());
	TestEqual(TEXT("moov has mvhd and trak"), Tree->GetChildren().Num(), 2);
	TSharedPtr<FMP4BoxBase, ESPMode::ThreadSafe> SttsBox = Tree->FindBoxRecursive<FMP4BoxBase>(MakeBoxAtom('s','t','t','s'));
	if (TestTrue(TEXT("stts found five levels down"), SttsBox.IsValid()))
	{
		TestEqual(TEXT("stts file offset is absolute"), SttsBox->GetBoxFileOffset(), (int64)FindFourCC(Moov, "stts"));
		TestTrue(TEXT("stts has trak as an ancestor"), SttsBox->FindParentBox<FMP4BoxBase>(MakeBoxAtom('t','r','a','k')).IsValid());
		TSharedPtr<FMP4BoxBase, ESPMode::ThreadSafe> Parent = SttsBox->GetParentBox();
		TestTrue(TEXT("stts parent is stbl"), Parent.IsValid() && Parent->GetType() == MakeBoxAtom('s','t','b','l'));
	}
	TestFalse(TEXT("max depth 0 does not search grandchildren"), Tree->FindBoxRecursive<FMP4BoxBase>(MakeBoxAtom('s','t','t','s'), 0).IsValid());
	TestFalse(TEXT("box that does not exist is not found"), Tree->FindBoxRecursive<FMP4BoxBase>(MakeBoxAtom('c','t','t','s')).IsValid());

	// A child that claims to be larger than its parent fails the parse.
	{
		FWriter Child;
		Child.U32(32).FourCC("free").Zeros(8);
		TArray<uint8> Bad = Box("moov", Child.Bytes);
		TestFalse(TEXT("child larger than its parent is rejected"), ParseTree(Bad).IsValid());
	}
	// Nesting deeper than any real file is rejected instead of recursing without limit.
	{
		TArray<uint8> Nested = Box("free", TArray<uint8>());
		for(int32 i=0; i<20; ++i)
		{
			Nested = Box("trak", Nested);
		}
		AddExpectedError(TEXT("exceeds permitted nesting depth"), EAutomationExpectedErrorFlags::Contains, 1);
		TestFalse(TEXT("box tree nested 20 deep is rejected"), ParseTree(Nested).IsValid());
	}
	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraMP4HeaderBoxVersionsTest, "Media.Electra.Contract.MP4.HeaderBoxes.Versions", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FElectraMP4HeaderBoxVersionsTest::RunTest(const FString& Parameters)
{
	// mvhd version 0 and 1 (ISO/IEC 14496-12 8.2.2)
	{
		TSharedPtr<FMP4BoxMVHD, ESPMode::ThreadSafe> Mvhd = ParseLeaf<FMP4BoxMVHD>(*this, MvhdV0(600, 1200), "mvhd");
		if (Mvhd.IsValid())
		{
			TestEqual(TEXT("mvhd v0 timescale"), Mvhd->GetTimescale(), 600U);
			TestEqual(TEXT("mvhd v0 duration"), Mvhd->GetDuration().GetNumerator(), (int64)1200);
			TestEqual(TEXT("mvhd v0 duration timescale"), Mvhd->GetDuration().GetDenominator(), 600U);
		}
		FWriter w;
		w.U64(0).U64(0).U32(90000).U64(0x123456789ULL).Zeros(80);
		Mvhd = ParseLeaf<FMP4BoxMVHD>(*this, FullBox("mvhd", 1, 0, w.Bytes), "mvhd");
		if (Mvhd.IsValid())
		{
			TestEqual(TEXT("mvhd v1 timescale"), Mvhd->GetTimescale(), 90000U);
			TestEqual(TEXT("mvhd v1 64 bit duration"), Mvhd->GetDuration().GetNumerator(), (int64)0x123456789LL);
		}
		Mvhd = ParseLeaf<FMP4BoxMVHD>(*this, MvhdV0(1000, 0xffffffffU), "mvhd");
		if (Mvhd.IsValid())
		{
			TestFalse(TEXT("mvhd v0 all-ones duration means unknown"), Mvhd->GetDuration().IsValid());
		}
	}
	// tkhd version 0 and 1 (8.3.2)
	{
		TSharedPtr<FMP4BoxTKHD, ESPMode::ThreadSafe> Tkhd = ParseLeaf<FMP4BoxTKHD>(*this, TkhdV0(7, 5000, (1920U << 16) | 0x8000U, 1080U << 16), "tkhd");
		if (Tkhd.IsValid())
		{
			TestEqual(TEXT("tkhd v0 track id"), Tkhd->GetTrackID(), 7U);
			TestEqual(TEXT("tkhd v0 duration"), Tkhd->GetDuration(), (int64)5000);
			TestEqual(TEXT("tkhd width integer part of 16.16"), Tkhd->GetWidth(), (uint16)1920);
			TestEqual(TEXT("tkhd raw width keeps the fraction"), Tkhd->GetWidthRaw(), (1920U << 16) | 0x8000U);
			TestEqual(TEXT("tkhd height"), Tkhd->GetHeight(), (uint16)1080);
			TestTrue(TEXT("tkhd enabled flag"), Tkhd->IsEnabled());
			TestTrue(TEXT("tkhd in-movie flag"), Tkhd->IsInMovie());
			TestFalse(TEXT("tkhd in-preview flag"), Tkhd->IsInPreview());
			TArray<int32> Matrix = Tkhd->GetMatrix();
			TestTrue(TEXT("tkhd matrix has 9 values, w = 1.0 in 2.30"), Matrix.Num() == 9 && Matrix[8] == 0x40000000);
		}
		FWriter w;
		w.U64(0).U64(0).U32(2).U32(0).U64(0x100000000ULL).Zeros(8).U16(0).U16(0).U16(0x0100).U16(0).Zeros(36).U32(0).U32(0);
		Tkhd = ParseLeaf<FMP4BoxTKHD>(*this, FullBox("tkhd", 1, 1, w.Bytes), "tkhd");
		if (Tkhd.IsValid())
		{
			TestEqual(TEXT("tkhd v1 track id"), Tkhd->GetTrackID(), 2U);
			TestEqual(TEXT("tkhd v1 64 bit duration"), Tkhd->GetDuration(), (int64)0x100000000LL);
			TestEqual(TEXT("tkhd v1 volume 8.8"), Tkhd->GetVolumeRaw(), (uint16)0x0100);
		}
	}
	// mdhd version 0 and 1 (8.4.2), language is packed ISO-639-2/T
	{
		TSharedPtr<FMP4BoxMDHD, ESPMode::ThreadSafe> Mdhd = ParseLeaf<FMP4BoxMDHD>(*this, MdhdV0(48000, 96000, 0x15c7), "mdhd");
		if (Mdhd.IsValid())
		{
			TestEqual(TEXT("mdhd v0 timescale"), Mdhd->GetTimescale(), 48000U);
			TestEqual(TEXT("mdhd v0 duration"), Mdhd->GetDuration().GetNumerator(), (int64)96000);
			TestEqual(TEXT("mdhd language eng"), Mdhd->GetLanguageCode639_2T(), FString(TEXT("eng")));
		}
		Mdhd = ParseLeaf<FMP4BoxMDHD>(*this, MdhdV1(90000, 0x200000000ULL, 0x55c4), "mdhd");
		if (Mdhd.IsValid())
		{
			TestEqual(TEXT("mdhd v1 timescale"), Mdhd->GetTimescale(), 90000U);
			TestEqual(TEXT("mdhd v1 64 bit duration"), Mdhd->GetDuration().GetNumerator(), (int64)0x200000000LL);
			TestEqual(TEXT("mdhd language und"), Mdhd->GetLanguageCode639_2T(), FString(TEXT("und")));
		}
	}
	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraMP4MdhdUnknownDurationTest, "Media.Electra.Contract.MP4.HeaderBoxes.MdhdUnknownDurationV0", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FElectraMP4MdhdUnknownDurationTest::RunTest(const FString& Parameters)
{
	// ISO/IEC 14496-12 8.4.2.3: "If the duration cannot be determined then duration is set to all 1s."
	// A version 0 box with 0xffffffff must be reported the same way as a version 1 box with all 64 bits set,
	// not as a real duration of 4294967295 ticks.
	TSharedPtr<FMP4BoxMDHD, ESPMode::ThreadSafe> MdhdV1Box = ParseLeaf<FMP4BoxMDHD>(*this, MdhdV1(1000, ~0ULL, 0x55c4), "mdhd");
	TSharedPtr<FMP4BoxMDHD, ESPMode::ThreadSafe> MdhdV0Box = ParseLeaf<FMP4BoxMDHD>(*this, MdhdV0(1000, 0xffffffffU, 0x55c4), "mdhd");
	if (MdhdV0Box.IsValid() && MdhdV1Box.IsValid())
	{
		TestEqual(TEXT("mdhd v1 unknown duration is reported as the largest value"), MdhdV1Box->GetDuration().GetNumerator(), TNumericLimits<int64>::Max());
		TestEqual(TEXT("mdhd v0 unknown duration is reported like v1"), MdhdV0Box->GetDuration().GetNumerator(), MdhdV1Box->GetDuration().GetNumerator());
	}
	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraMP4EditListTest, "Media.Electra.Contract.MP4.EditList.Versions", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FElectraMP4EditListTest::RunTest(const FString& Parameters)
{
	// ISO/IEC 14496-12 8.6.6: media_time -1 is an empty edit.
	{
		FWriter w;
		w.U32(2).U32(500).I32(-1).U16(1).U16(0).U32(3500).I32(1024).U16(1).U16(0);
		TSharedPtr<FMP4BoxELST, ESPMode::ThreadSafe> Elst = ParseLeaf<FMP4BoxELST>(*this, FullBox("elst", 0, 0, w.Bytes), "elst");
		if (Elst.IsValid() && TestEqual(TEXT("elst v0 two entries"), Elst->GetEntries().Num(), 2))
		{
			TestEqual(TEXT("elst v0 empty edit media_time is -1"), Elst->GetEntries()[0].media_time, (int64)-1);
			TestEqual(TEXT("elst v0 empty edit duration"), Elst->GetEntries()[0].edit_duration, (int64)500);
			TestEqual(TEXT("elst v0 second media_time"), Elst->GetEntries()[1].media_time, (int64)1024);
			TestEqual(TEXT("elst v0 rate integer"), Elst->GetEntries()[1].media_rate_integer, (int16)1);
			TestFalse(TEXT("elst without flag 1 does not repeat"), Elst->RepeatEdits());
		}
	}
	{
		FWriter w;
		w.U32(1).U64(0x100000000ULL).U64((uint64)-1LL).U16(1).U16(0);
		TSharedPtr<FMP4BoxELST, ESPMode::ThreadSafe> Elst = ParseLeaf<FMP4BoxELST>(*this, FullBox("elst", 1, 1, w.Bytes), "elst");
		if (Elst.IsValid() && TestEqual(TEXT("elst v1 one entry"), Elst->GetEntries().Num(), 1))
		{
			TestEqual(TEXT("elst v1 64 bit duration"), Elst->GetEntries()[0].edit_duration, (int64)0x100000000LL);
			TestEqual(TEXT("elst v1 64 bit empty edit"), Elst->GetEntries()[0].media_time, (int64)-1);
			TestTrue(TEXT("elst flag 1 repeats edits"), Elst->RepeatEdits());
		}
	}
	{
		// entry_count claims 1000 entries but only one is present.
		FWriter w;
		w.U32(1000).U32(10).I32(0).U16(1).U16(0);
		TSharedPtr<FMP4BoxELST, ESPMode::ThreadSafe> Elst = ParseLeaf<FMP4BoxELST>(*this, FullBox("elst", 0, 0, w.Bytes), "elst");
		if (Elst.IsValid())
		{
			TestEqual(TEXT("elst entry count is clamped to the data present"), Elst->GetEntries().Num(), 1);
		}
	}
	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraMP4TimeToSampleTest, "Media.Electra.Contract.MP4.SampleTable.TimeToSampleAndComposition", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FElectraMP4TimeToSampleTest::RunTest(const FString& Parameters)
{
	{
		TSharedPtr<FMP4BoxSTTS, ESPMode::ThreadSafe> SttsBox = ParseLeaf<FMP4BoxSTTS>(*this, Stts({{3, 1000}, {2, 500}}), "stts");
		if (SttsBox.IsValid())
		{
			TestEqual(TEXT("stts entries"), SttsBox->GetEntries().Num(), 2);
			TestEqual(TEXT("stts total samples"), SttsBox->GetNumTotalSamples(), 5U);
			TestEqual(TEXT("stts total duration"), SttsBox->GetTotalDuration(), (int64)4000);
			TestFalse(TEXT("two entries is not constant duration"), SttsBox->HasConstantSampleDuration());
			TestEqual(TEXT("no constant duration reports 0"), SttsBox->GetConstantSampleDuration(), (int64)0);
		}
		SttsBox = ParseLeaf<FMP4BoxSTTS>(*this, Stts({{0x80000000U, 0x7fffffff}}), "stts");
		if (SttsBox.IsValid())
		{
			TestTrue(TEXT("one entry is constant duration"), SttsBox->HasConstantSampleDuration());
			TestEqual(TEXT("total duration does not overflow 32 bits"), SttsBox->GetTotalDuration(), (int64)0x80000000LL * (int64)0x7fffffff);
		}
	}
	{
		// entry_count claims more entries than the box holds.
		FWriter w;
		w.U32(50).U32(1).U32(10).U32(2);
		TSharedPtr<FMP4BoxSTTS, ESPMode::ThreadSafe> SttsBox = ParseLeaf<FMP4BoxSTTS>(*this, FullBox("stts", 0, 0, w.Bytes), "stts");
		if (SttsBox.IsValid())
		{
			TestEqual(TEXT("truncated stts keeps only complete entries"), SttsBox->GetEntries().Num(), 1);
			TestEqual(TEXT("truncated stts total samples"), SttsBox->GetNumTotalSamples(), 1U);
		}
	}
	{
		// ISO/IEC 14496-12 8.6.1.3: version 1 uses signed composition offsets.
		TSharedPtr<FMP4BoxCTTS, ESPMode::ThreadSafe> CttsBox = ParseLeaf<FMP4BoxCTTS>(*this, CttsV1({{1, 0}, {1, 2000}, {2, -1000}}), "ctts");
		if (CttsBox.IsValid() && TestEqual(TEXT("ctts entries"), CttsBox->GetEntries().Num(), 3))
		{
			TestEqual(TEXT("ctts version"), CttsBox->GetBoxVersion(), (uint8)1);
			TestEqual(TEXT("ctts total samples"), CttsBox->GetNumTotalSamples(), 4U);
			TestEqual(TEXT("ctts positive offset"), CttsBox->GetEntries()[1].sample_offset, (int64)2000);
			TestEqual(TEXT("ctts v1 negative offset"), CttsBox->GetEntries()[2].sample_offset, (int64)-1000);
		}
	}
	{
		TSharedPtr<FMP4BoxSTSC, ESPMode::ThreadSafe> StscBox = ParseLeaf<FMP4BoxSTSC>(*this, Stsc({{1, 3, 1}, {4, 1, 2}}), "stsc");
		if (StscBox.IsValid() && TestEqual(TEXT("stsc entries"), StscBox->GetEntries().Num(), 2))
		{
			TestEqual(TEXT("stsc second first_chunk"), StscBox->GetEntries()[1].first_chunk, 4U);
			TestEqual(TEXT("stsc second samples_per_chunk"), StscBox->GetEntries()[1].samples_per_chunk, 1U);
			TestEqual(TEXT("stsc second sample_description_index"), StscBox->GetEntries()[1].sample_description_index, 2U);
		}
	}
	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraMP4SampleSizeAndOffsetTest, "Media.Electra.Contract.MP4.SampleTable.SizesAndChunkOffsets", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FElectraMP4SampleSizeAndOffsetTest::RunTest(const FString& Parameters)
{
	// ISO/IEC 14496-12 8.7.3: stsz with a constant size, with per-sample sizes, and the compact stz2 form.
	{
		FWriter w;
		w.U32(512).U32(4);
		TSharedPtr<FMP4BoxSTSZ, ESPMode::ThreadSafe> Stsz = ParseLeaf<FMP4BoxSTSZ>(*this, FullBox("stsz", 0, 0, w.Bytes), "stsz");
		if (Stsz.IsValid())
		{
			TestTrue(TEXT("constant sample size"), Stsz->HasConstantSampleSize());
			TestEqual(TEXT("constant size samples"), Stsz->GetNumberOfSamples(), 4U);
			TestEqual(TEXT("constant size of sample 3"), Stsz->GetSizeOfSample(3), 512U);
			TestEqual(TEXT("constant size out of range is 0"), Stsz->GetSizeOfSample(4), 0U);
		}
	}
	{
		TSharedPtr<FMP4BoxSTSZ, ESPMode::ThreadSafe> Stsz = ParseLeaf<FMP4BoxSTSZ>(*this, StszPerSample({100, 70000, 3}), "stsz");
		if (Stsz.IsValid())
		{
			TestFalse(TEXT("per-sample sizes"), Stsz->HasConstantSampleSize());
			TestEqual(TEXT("per-sample count"), Stsz->GetNumberOfSamples(), 3U);
			TestEqual(TEXT("per-sample size 1"), Stsz->GetSizeOfSample(1), 70000U);
			TestEqual(TEXT("per-sample out of range is 0"), Stsz->GetSizeOfSample(3), 0U);
		}
	}
	{
		// sample_count larger than the table: count is clamped.
		FWriter w;
		w.U32(0).U32(10).U32(5).U32(6);
		TSharedPtr<FMP4BoxSTSZ, ESPMode::ThreadSafe> Stsz = ParseLeaf<FMP4BoxSTSZ>(*this, FullBox("stsz", 0, 0, w.Bytes), "stsz");
		if (Stsz.IsValid())
		{
			TestEqual(TEXT("truncated stsz count is clamped"), Stsz->GetNumberOfSamples(), 2U);
		}
	}
	{
		FWriter w;
		w.U32(4).U32(3).U8(0x12).U8(0x30);
		TSharedPtr<FMP4BoxSTSZ, ESPMode::ThreadSafe> Stz2 = ParseLeaf<FMP4BoxSTSZ>(*this, FullBox("stz2", 0, 0, w.Bytes), "stz2");
		if (Stz2.IsValid())
		{
			TestEqual(TEXT("stz2 4 bit count"), Stz2->GetNumberOfSamples(), 3U);
			TestEqual(TEXT("stz2 4 bit sample 0 is the high nibble"), Stz2->GetSizeOfSample(0), 1U);
			TestEqual(TEXT("stz2 4 bit sample 1 is the low nibble"), Stz2->GetSizeOfSample(1), 2U);
			TestEqual(TEXT("stz2 4 bit sample 2"), Stz2->GetSizeOfSample(2), 3U);
		}
		FWriter w16;
		w16.U32(16).U32(2).U16(0x1234).U16(0xfffe);
		Stz2 = ParseLeaf<FMP4BoxSTSZ>(*this, FullBox("stz2", 0, 0, w16.Bytes), "stz2");
		if (Stz2.IsValid())
		{
			TestEqual(TEXT("stz2 16 bit sample 0"), Stz2->GetSizeOfSample(0), 0x1234U);
			TestEqual(TEXT("stz2 16 bit sample 1"), Stz2->GetSizeOfSample(1), 0xfffeU);
		}
		FWriter wBad;
		wBad.U32(12).U32(2).U16(0).U16(0);
		Stz2 = ParseLeaf<FMP4BoxSTSZ>(*this, FullBox("stz2", 0, 0, wBad.Bytes), "stz2");
		if (Stz2.IsValid())
		{
			TestEqual(TEXT("stz2 with an invalid field size has no samples"), Stz2->GetNumberOfSamples(), 0U);
		}
	}
	// ISO/IEC 14496-12 8.7.5: stco 32 bit and co64 64 bit chunk offsets.
	{
		TSharedPtr<FMP4BoxSTCO, ESPMode::ThreadSafe> StcoBox = ParseLeaf<FMP4BoxSTCO>(*this, Stco({48, 0xfffffff0U}), "stco");
		if (StcoBox.IsValid())
		{
			TestEqual(TEXT("stco entries"), StcoBox->GetNumberOfEntries(), 2U);
			TestEqual(TEXT("stco offset 1 is unsigned"), StcoBox->GetChunkOffset(1), (uint64)0xfffffff0U);
			TestEqual(TEXT("stco out of range is 0"), StcoBox->GetChunkOffset(2), (uint64)0);
		}
		FWriter w;
		w.U32(3).U64(0x100000000ULL).U64(0x7fffffffffffULL);
		TSharedPtr<FMP4BoxSTCO, ESPMode::ThreadSafe> Co64 = ParseLeaf<FMP4BoxSTCO>(*this, FullBox("co64", 0, 0, w.Bytes), "co64");
		if (Co64.IsValid())
		{
			TestEqual(TEXT("co64 entry count is clamped to the data present"), Co64->GetNumberOfEntries(), 2U);
			TestEqual(TEXT("co64 offset 0"), Co64->GetChunkOffset(0), (uint64)0x100000000ULL);
			TestEqual(TEXT("co64 offset 1"), Co64->GetChunkOffset(1), (uint64)0x7fffffffffffULL);
		}
	}
	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraMP4FragmentHeaderTest, "Media.Electra.Contract.MP4.Fragment.TfhdTfdt", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FElectraMP4FragmentHeaderTest::RunTest(const FString& Parameters)
{
	// ISO/IEC 14496-12 8.8.7: tfhd optional fields are present only when their flag is set, in this order.
	{
		FWriter w;
		w.U32(3).U64(0x1122334455ULL).U32(2).U32(1001).U32(4096).U32(0x01010000);
		TSharedPtr<FMP4BoxTFHD, ESPMode::ThreadSafe> Tfhd = ParseLeaf<FMP4BoxTFHD>(*this, FullBox("tfhd", 0, 0x00003b, w.Bytes), "tfhd");
		if (Tfhd.IsValid())
		{
			TestEqual(TEXT("tfhd track id"), Tfhd->GetTrackID(), 3U);
			TestTrue(TEXT("tfhd has base data offset"), Tfhd->HasBaseDataOffset());
			TestEqual(TEXT("tfhd base data offset"), Tfhd->GetBaseDataOffset(), (uint64)0x1122334455ULL);
			TestEqual(TEXT("tfhd sample description index"), Tfhd->GetSampleDescriptionIndex(), 2U);
			TestEqual(TEXT("tfhd default duration"), Tfhd->GetDefaultSampleDuration(), 1001U);
			TestEqual(TEXT("tfhd default size"), Tfhd->GetDefaultSampleSize(), 4096U);
			TestEqual(TEXT("tfhd default flags"), Tfhd->GetDefaultSampleFlags(), 0x01010000U);
			TestFalse(TEXT("tfhd not default-base-is-moof"), Tfhd->IsMoofDefaultBase());
		}
	}
	{
		FWriter w;
		w.U32(1).U32(512);
		TSharedPtr<FMP4BoxTFHD, ESPMode::ThreadSafe> Tfhd = ParseLeaf<FMP4BoxTFHD>(*this, FullBox("tfhd", 0, 0x030010, w.Bytes), "tfhd");
		if (Tfhd.IsValid())
		{
			TestFalse(TEXT("tfhd without base data offset"), Tfhd->HasBaseDataOffset());
			TestFalse(TEXT("tfhd without default duration"), Tfhd->HasDefaultSampleDuration());
			TestTrue(TEXT("tfhd with default size"), Tfhd->HasDefaultSampleSize());
			TestEqual(TEXT("tfhd default size read from the right position"), Tfhd->GetDefaultSampleSize(), 512U);
			TestTrue(TEXT("tfhd duration-is-empty"), Tfhd->IsDurationEmpty());
			TestTrue(TEXT("tfhd default-base-is-moof"), Tfhd->IsMoofDefaultBase());
		}
	}
	// 8.8.12: tfdt version 0 is 32 bit, version 1 is 64 bit.
	{
		FWriter w0;
		w0.U32(0xfffffffeU);
		TSharedPtr<FMP4BoxTFDT, ESPMode::ThreadSafe> Tfdt = ParseLeaf<FMP4BoxTFDT>(*this, FullBox("tfdt", 0, 0, w0.Bytes), "tfdt");
		if (Tfdt.IsValid())
		{
			TestEqual(TEXT("tfdt v0 is unsigned 32 bit"), Tfdt->GetBaseMediaDecodeTime(), (uint64)0xfffffffeU);
		}
		FWriter w1;
		w1.U64(0x123456789abcULL);
		Tfdt = ParseLeaf<FMP4BoxTFDT>(*this, FullBox("tfdt", 1, 0, w1.Bytes), "tfdt");
		if (Tfdt.IsValid())
		{
			TestEqual(TEXT("tfdt v1 is 64 bit"), Tfdt->GetBaseMediaDecodeTime(), (uint64)0x123456789abcULL);
		}
	}
	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraMP4TrunTest, "Media.Electra.Contract.MP4.Fragment.TrunFlags", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FElectraMP4TrunTest::RunTest(const FString& Parameters)
{
	// ISO/IEC 14496-12 8.8.8: data_offset is signed, first_sample_flags and per-sample fields depend on the flags.
	{
		FWriter w;
		w.U32(2).I32(-16).U32(0x02000000);
		w.U32(1000).U32(300).I32(-500);
		w.U32(2000).U32(200).I32(250);
		TSharedPtr<FMP4BoxTRUN, ESPMode::ThreadSafe> Trun = ParseLeaf<FMP4BoxTRUN>(*this, FullBox("trun", 1, 0x000b05, w.Bytes), "trun");
		if (Trun.IsValid())
		{
			TestEqual(TEXT("trun sample count"), Trun->GetNumberOfSamples(), 2U);
			TestTrue(TEXT("trun has data offset"), Trun->HasSampleOffset());
			TestEqual(TEXT("trun data offset is signed"), Trun->GetSampleOffset(), -16);
			TestTrue(TEXT("trun has first sample flags"), Trun->HasFirstSampleFlags());
			TestEqual(TEXT("trun first sample flags"), Trun->GetFirstSampleFlags(), 0x02000000U);
			TestTrue(TEXT("trun has durations"), Trun->HasSampleDurations());
			TestTrue(TEXT("trun has sizes"), Trun->HasSampleSizes());
			TestFalse(TEXT("trun has no per-sample flags"), Trun->HasSampleFlags());
			TestTrue(TEXT("trun has composition offsets"), Trun->HasSampleCompositionTimeOffsets());
			TestEqual(TEXT("trun total duration"), Trun->GetTotalDuration(), (int64)3000);
			TestEqual(TEXT("trun total size"), Trun->GetTotalSampleSize(), (int64)500);
			if (TestEqual(TEXT("trun two composition offsets"), Trun->GetSampleCompositionTimeOffsets().Num(), 2))
			{
				TestEqual(TEXT("trun v1 negative composition offset"), Trun->GetSampleCompositionTimeOffsets()[0], -500);
				TestEqual(TEXT("trun v1 positive composition offset"), Trun->GetSampleCompositionTimeOffsets()[1], 250);
			}
			if (TestEqual(TEXT("trun two sample sizes"), Trun->GetSampleSizes().Num(), 2))
			{
				TestEqual(TEXT("trun second size"), Trun->GetSampleSizes()[1], 200U);
			}
		}
	}
	{
		// Version 0 composition offsets are unsigned; values that do not fit a signed 32 bit value are clamped with a warning.
		FWriter w;
		w.U32(1).U32(0x80000001U);
		AddExpectedMessagePlain(TEXT("cannot be represented as a signed value"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
		TSharedPtr<FMP4BoxTRUN, ESPMode::ThreadSafe> Trun = ParseLeaf<FMP4BoxTRUN>(*this, FullBox("trun", 0, 0x000800, w.Bytes), "trun");
		if (Trun.IsValid() && TestEqual(TEXT("trun v0 one offset"), Trun->GetSampleCompositionTimeOffsets().Num(), 1))
		{
			TestEqual(TEXT("trun v0 large offset is clamped"), Trun->GetSampleCompositionTimeOffsets()[0], 0x7fffffff);
		}
	}
	{
		// sample_count claims 100 samples with per-sample flags but only 2 are present.
		FWriter w;
		w.U32(100).U32(0x00010000).U32(0x02000000);
		TSharedPtr<FMP4BoxTRUN, ESPMode::ThreadSafe> Trun = ParseLeaf<FMP4BoxTRUN>(*this, FullBox("trun", 0, 0x000400, w.Bytes), "trun");
		if (Trun.IsValid())
		{
			TestEqual(TEXT("truncated trun count is clamped"), Trun->GetNumberOfSamples(), 2U);
			TestTrue(TEXT("truncated trun keeps per-sample flags"), Trun->HasSampleFlags() && Trun->GetSampleFlags().Num() == 2);
		}
	}
	{
		// No per-sample fields: the count stays, the arrays are empty, defaults come from tfhd.
		FWriter w;
		w.U32(5);
		TSharedPtr<FMP4BoxTRUN, ESPMode::ThreadSafe> Trun = ParseLeaf<FMP4BoxTRUN>(*this, FullBox("trun", 0, 0, w.Bytes), "trun");
		if (Trun.IsValid())
		{
			TestEqual(TEXT("trun without per-sample fields keeps the count"), Trun->GetNumberOfSamples(), 5U);
			TestFalse(TEXT("trun without per-sample durations"), Trun->HasSampleDurations());
			TestFalse(TEXT("trun without data offset"), Trun->HasSampleOffset());
			TestEqual(TEXT("trun without durations has total 0"), Trun->GetTotalDuration(), (int64)0);
		}
	}
	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraMP4SidxTest, "Media.Electra.Contract.MP4.Fragment.Sidx", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FElectraMP4SidxTest::RunTest(const FString& Parameters)
{
	// ISO/IEC 14496-12 8.16.3: bit(1) reference_type, uint(31) referenced_size, uint(32) subsegment_duration,
	// bit(1) starts_with_SAP, uint(3) SAP_type, uint(28) SAP_delta_time.
	{
		FWriter w;
		w.U32(1).U32(90000).U32(180000).U32(64).U16(0).U16(2);
		w.U32(0x00001000).U32(180000).U32(0x90000000);
		w.U32(0x80000200).U32(90000).U32(0x3000000a);
		TSharedPtr<FMP4BoxSIDX, ESPMode::ThreadSafe> Sidx = ParseLeaf<FMP4BoxSIDX>(*this, FullBox("sidx", 0, 0, w.Bytes), "sidx");
		if (Sidx.IsValid())
		{
			TestEqual(TEXT("sidx reference id"), Sidx->GetReferenceID(), 1U);
			TestEqual(TEXT("sidx timescale"), Sidx->GetTimescale(), 90000U);
			TestEqual(TEXT("sidx v0 earliest presentation time"), Sidx->GetEarliestPresentationTime(), (uint64)180000);
			TestEqual(TEXT("sidx v0 first offset"), Sidx->GetFirstOffset(), (uint64)64);
			const FMP4BoxSIDX::FEntryList& Entries = Sidx->GetEntries();
			if (TestEqual(TEXT("sidx two references"), Entries.Num(), 2))
			{
				TestEqual(TEXT("sidx entry 0 is media"), (uint32)Entries[0].IsReferenceType, 0U);
				TestEqual(TEXT("sidx entry 0 size"), (uint32)Entries[0].Size, 0x1000U);
				TestEqual(TEXT("sidx entry 0 duration"), Entries[0].SubSegmentDuration, 180000U);
				TestEqual(TEXT("sidx entry 0 starts with SAP"), (uint32)Entries[0].StartsWithSAP, 1U);
				TestEqual(TEXT("sidx entry 0 SAP type"), (uint32)Entries[0].SAPType, 1U);
				TestEqual(TEXT("sidx entry 1 references a sidx"), (uint32)Entries[1].IsReferenceType, 1U);
				TestEqual(TEXT("sidx entry 1 size without the type bit"), (uint32)Entries[1].Size, 0x200U);
				TestEqual(TEXT("sidx entry 1 no SAP"), (uint32)Entries[1].StartsWithSAP, 0U);
				TestEqual(TEXT("sidx entry 1 SAP type"), (uint32)Entries[1].SAPType, 3U);
				TestEqual(TEXT("sidx entry 1 SAP delta"), (uint32)Entries[1].SAPDeltaTime, 10U);
			}
		}
	}
	{
		// Version 1 with 64 bit times and a reference_count larger than the data.
		FWriter w;
		w.U32(2).U32(1000).U64(0x1000000000ULL).U64(0x200000000ULL).U16(0).U16(9);
		w.U32(100).U32(1000).U32(0x90000000);
		TSharedPtr<FMP4BoxSIDX, ESPMode::ThreadSafe> Sidx = ParseLeaf<FMP4BoxSIDX>(*this, FullBox("sidx", 1, 0, w.Bytes), "sidx");
		if (Sidx.IsValid())
		{
			TestEqual(TEXT("sidx v1 earliest presentation time"), Sidx->GetEarliestPresentationTime(), (uint64)0x1000000000ULL);
			TestEqual(TEXT("sidx v1 first offset"), Sidx->GetFirstOffset(), (uint64)0x200000000ULL);
			TestEqual(TEXT("sidx reference count is clamped to the data present"), Sidx->GetEntries().Num(), 1);
		}
	}
	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraMP4TrackIterationTest, "Media.Electra.Contract.MP4.Track.SampleIteration", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FElectraMP4TrackIterationTest::RunTest(const FString& Parameters)
{
	// Four samples I P B B: DTS 0,1000,2000,3000; signed composition offsets 0,+2000,-1000,-1000 give PTS 0,3000,1000,2000.
	// Chunk 1 holds samples 0-2 at offset 1000, chunk 2 holds sample 3 at offset 5000. Only sample 0 is a sync sample.
	TArray<uint8> StblChildren = Concat({ Stts({{4, 1000}}), CttsV1({{1, 0}, {1, 2000}, {2, -1000}}), StssFirstOnly(),
		Stsc({{1, 3, 1}, {2, 1, 1}}), StszPerSample({100, 200, 300, 400}), Stco({1000, 5000}) });
	TSharedPtr<FMP4BoxBase, ESPMode::ThreadSafe> MoovTree;
	FString Error;
	TSharedPtr<FMP4Track, ESPMode::ThreadSafe> Track = PrepareTrack(*this, MoovWithTrack(MdhdV0(1000, 4000, 0x15c7), StblChildren), MoovTree, Error);
	if (!TestTrue(FString::Printf(TEXT("track prepares (%s)"), *Error), Track.IsValid()))
	{
		return false;
	}
	TestEqual(TEXT("track sample count"), Track->GetNumberOfSamples(), 4U);
	TestEqual(TEXT("track language from mdhd"), Track->GetCommonMetadata().LanguageCode, FString(TEXT("eng")));

	const int64 ExpectedDTS[4] { 0, 1000, 2000, 3000 };
	const int64 ExpectedPTS[4] { 0, 3000, 1000, 2000 };
	const int64 ExpectedSize[4] { 100, 200, 300, 400 };
	const int64 ExpectedOffset[4] { 1000, 1100, 1300, 5000 };
	const bool ExpectedSync[4] { true, false, false, false };

	TSharedPtr<FMP4Track::FIterator, ESPMode::ThreadSafe> It = Track->CreateIterator();
	if (!TestTrue(TEXT("iterator is created"), It.IsValid() && It->IsValid()))
	{
		return false;
	}
	TestEqual(TEXT("iterator timescale is the mdhd timescale"), It->GetTimescale(), 1000U);
	for(uint32 i=0; i<4; ++i)
	{
		TestEqual(FString::Printf(TEXT("forward sample number %u"), i), It->GetSampleNumber(), i);
		TestEqual(FString::Printf(TEXT("forward DTS of sample %u"), i), It->GetDTS().GetNumerator(), ExpectedDTS[i]);
		TestEqual(FString::Printf(TEXT("forward PTS of sample %u"), i), It->GetPTS().GetNumerator(), ExpectedPTS[i]);
		TestEqual(FString::Printf(TEXT("forward duration of sample %u"), i), It->GetDuration().GetNumerator(), (int64)1000);
		TestEqual(FString::Printf(TEXT("forward size of sample %u"), i), It->GetSampleSize(), ExpectedSize[i]);
		TestEqual(FString::Printf(TEXT("forward file offset of sample %u"), i), It->GetSampleFileOffset(), ExpectedOffset[i]);
		TestEqual(FString::Printf(TEXT("forward sync flag of sample %u"), i), It->IsSyncOrRAPSample(), ExpectedSync[i]);
		TestEqual(FString::Printf(TEXT("IsLast at sample %u"), i), It->IsLast(), i == 3);
		if (i < 3)
		{
			TestTrue(TEXT("Next succeeds before the last sample"), It->Next());
		}
	}
	TestFalse(TEXT("Next fails at the last sample"), It->Next());
	TestEqual(TEXT("failed Next does not move the iterator"), It->GetSampleNumber(), 3U);
	for(int32 i=3; i>0; --i)
	{
		TestTrue(TEXT("Prev succeeds"), It->Prev());
		TestEqual(FString::Printf(TEXT("backward DTS of sample %d"), i-1), It->GetDTS().GetNumerator(), ExpectedDTS[i-1]);
		TestEqual(FString::Printf(TEXT("backward PTS of sample %d"), i-1), It->GetPTS().GetNumerator(), ExpectedPTS[i-1]);
		TestEqual(FString::Printf(TEXT("backward file offset of sample %d"), i-1), It->GetSampleFileOffset(), ExpectedOffset[i-1]);
	}
	TestFalse(TEXT("Prev fails at the first sample"), It->Prev());

	for(uint32 i=0; i<4; ++i)
	{
		TSharedPtr<FMP4Track::FIterator, ESPMode::ThreadSafe> At = Track->CreateIterator(i);
		if (TestTrue(TEXT("random access iterator is created"), At.IsValid()))
		{
			TestEqual(FString::Printf(TEXT("random access DTS of sample %u"), i), At->GetDTS().GetNumerator(), ExpectedDTS[i]);
			TestEqual(FString::Printf(TEXT("random access file offset of sample %u"), i), At->GetSampleFileOffset(), ExpectedOffset[i]);
		}
	}
	TSharedPtr<FMP4Track::FIterator, ESPMode::ThreadSafe> Last = Track->CreateIteratorAtLastFrame();
	TestTrue(TEXT("last frame iterator is on sample 3"), Last.IsValid() && Last->GetSampleNumber() == 3);
	TSharedPtr<FMP4Track::FIterator, ESPMode::ThreadSafe> Beyond = Track->CreateIterator(99);
	TestTrue(TEXT("sample number beyond the end is clamped to the last sample"), Beyond.IsValid() && Beyond->GetSampleNumber() == 3);
	TestEqual(TEXT("first sample of the timeline"), Track->GetFirstSampleInfo().SampleNumber, 0U);
	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraMP4TrackInvalidTablesTest, "Media.Electra.Contract.MP4.Track.InvalidTablesRejected", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FElectraMP4TrackInvalidTablesTest::RunTest(const FString& Parameters)
{
	const TArray<uint8> GoodTables = Concat({ Stts({{2, 1000}}), Stsc({{1, 2, 1}}), StszPerSample({10, 20}), Stco({100}) });
	{
		TSharedPtr<FMP4BoxBase, ESPMode::ThreadSafe> Tree;
		FString Error;
		TSharedPtr<FMP4Track, ESPMode::ThreadSafe> Track = PrepareTrack(*this, MoovWithTrack(MdhdV0(0, 4000, 0x55c4), GoodTables), Tree, Error);
		TestFalse(TEXT("mdhd timescale 0 is rejected"), Track.IsValid());
		TestTrue(TEXT("timescale 0 error message"), Error.Contains(TEXT("Timescale")));
	}
	{
		TSharedPtr<FMP4BoxBase, ESPMode::ThreadSafe> Tree;
		FString Error;
		TArray<uint8> Tables = Concat({ Stts({{3, 1000}}), Stsc({{1, 2, 1}}), StszPerSample({10, 20}), Stco({100}) });
		TSharedPtr<FMP4Track, ESPMode::ThreadSafe> Track = PrepareTrack(*this, MoovWithTrack(MdhdV0(1000, 4000, 0x55c4), Tables), Tree, Error);
		TestFalse(TEXT("stts and stsz sample count mismatch is rejected"), Track.IsValid());
		TestTrue(TEXT("mismatch error message"), Error.Contains(TEXT("stts")));
	}
	{
		TSharedPtr<FMP4BoxBase, ESPMode::ThreadSafe> Tree;
		FString Error;
		TArray<uint8> Tables = Concat({ Stts({{2, 1000}}), CttsV1({{3, 0}}), Stsc({{1, 2, 1}}), StszPerSample({10, 20}), Stco({100}) });
		TSharedPtr<FMP4Track, ESPMode::ThreadSafe> Track = PrepareTrack(*this, MoovWithTrack(MdhdV0(1000, 4000, 0x55c4), Tables), Tree, Error);
		TestFalse(TEXT("ctts and stts sample count mismatch is rejected"), Track.IsValid());
		TestTrue(TEXT("ctts mismatch error message"), Error.Contains(TEXT("ctts")));
	}
	{
		TSharedPtr<FMP4BoxBase, ESPMode::ThreadSafe> Tree;
		FString Error;
		TArray<uint8> Tables = Concat({ Stts({{2, 1000}}), Stsc({{1, 2, 1}}), StszPerSample({10, 20}) });
		TSharedPtr<FMP4Track, ESPMode::ThreadSafe> Track = PrepareTrack(*this, MoovWithTrack(MdhdV0(1000, 4000, 0x55c4), Tables), Tree, Error);
		TestFalse(TEXT("missing chunk offset box is rejected"), Track.IsValid());
		TestTrue(TEXT("missing stco error message"), Error.Contains(TEXT("stco")));
	}
	{
		TSharedPtr<FMP4BoxBase, ESPMode::ThreadSafe> Tree;
		FString Error;
		TArray<uint8> Tables = Concat({ Stts({}), Stsc({}), StszPerSample({}), Stco({}) });
		TSharedPtr<FMP4Track, ESPMode::ThreadSafe> Track = PrepareTrack(*this, MoovWithTrack(MdhdV0(1000, 4000, 0x55c4), Tables), Tree, Error);
		TestFalse(TEXT("track without samples is rejected"), Track.IsValid());
		TestFalse(TEXT("empty track gives an error message"), Error.IsEmpty());
	}
	{
		TSharedPtr<FMP4BoxBase, ESPMode::ThreadSafe> Tree;
		FString Error;
		FWriter Elst;
		Elst.U32(1).U32(4000).I32(0).U16(1).U16(0);
		TArray<uint8> Moov = MoovWithTrack(MdhdV0(1000, 4000, 0x55c4), GoodTables);
		// Insert an `edts` with a repeating edit list in front of `mdia`, which needs the sizes of `trak` and `moov` fixed up.
		TArray<uint8> Edts = Box("edts", FullBox("elst", 0, 1, Elst.Bytes));
		const int32 TrakPos = FindFourCC(Moov, "trak");
		const int32 MdiaPos = FindFourCC(Moov, "mdia");
		Moov.Insert(Edts, MdiaPos);
		auto AddToSize = [&Moov](int32 InPos, int32 InDelta)
		{
			uint32 Size = (uint32(Moov[InPos]) << 24) | (uint32(Moov[InPos+1]) << 16) | (uint32(Moov[InPos+2]) << 8) | uint32(Moov[InPos+3]);
			Size += InDelta;
			Moov[InPos] = (uint8)(Size >> 24); Moov[InPos+1] = (uint8)(Size >> 16); Moov[InPos+2] = (uint8)(Size >> 8); Moov[InPos+3] = (uint8)Size;
		};
		AddToSize(0, Edts.Num());
		AddToSize(TrakPos, Edts.Num());
		TSharedPtr<FMP4Track, ESPMode::ThreadSafe> Track = PrepareTrack(*this, Moov, Tree, Error);
		TestFalse(TEXT("repeating edit list is rejected"), Track.IsValid());
		TestTrue(TEXT("repeating edit list error message"), Error.Contains(TEXT("elst")));
	}
	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraMP4TrackZeroCountSttsTest, "Media.Electra.Contract.MP4.Track.SttsZeroCountEntry", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FElectraMP4TrackZeroCountSttsTest::RunTest(const FString& Parameters)
{
	// ISO/IEC 14496-12 8.6.1.2: each stts entry covers sample_count consecutive samples. An entry with sample_count 0
	// covers no sample, so its delta must not be applied to any sample. Sequential iteration must give the same times
	// as random access (which already skips such entries).
	TArray<uint8> StblChildren = Concat({ Stts({{2, 1000}, {0, 7777}, {2, 1000}}), Stsc({{1, 4, 1}}), StszPerSample({10, 10, 10, 10}), Stco({100}) });
	TSharedPtr<FMP4BoxBase, ESPMode::ThreadSafe> MoovTree;
	FString Error;
	TSharedPtr<FMP4Track, ESPMode::ThreadSafe> Track = PrepareTrack(*this, MoovWithTrack(MdhdV0(1000, 4000, 0x55c4), StblChildren), MoovTree, Error);
	if (!TestTrue(FString::Printf(TEXT("track prepares (%s)"), *Error), Track.IsValid()))
	{
		return false;
	}
	TSharedPtr<FMP4Track::FIterator, ESPMode::ThreadSafe> It = Track->CreateIterator();
	if (!TestTrue(TEXT("iterator is created"), It.IsValid()))
	{
		return false;
	}
	for(uint32 i=0; i<4; ++i)
	{
		TSharedPtr<FMP4Track::FIterator, ESPMode::ThreadSafe> At = Track->CreateIterator(i);
		TestEqual(FString::Printf(TEXT("random access DTS of sample %u"), i), At->GetDTS().GetNumerator(), (int64)i * 1000);
		TestEqual(FString::Printf(TEXT("sequential DTS of sample %u"), i), It->GetDTS().GetNumerator(), (int64)i * 1000);
		TestEqual(FString::Printf(TEXT("sequential duration of sample %u"), i), It->GetDuration().GetNumerator(), (int64)1000);
		It->Next();
	}
	for(int32 i=2; i>=0; --i)
	{
		It->Prev();
		TestEqual(FString::Printf(TEXT("backward DTS of sample %d"), i), It->GetDTS().GetNumerator(), (int64)i * 1000);
	}
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
