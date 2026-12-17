// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "CoreMinimal.h"
#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "HAL/FileManager.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "HTTP/HTTPManager.h"
#include "HTTP/HTTPResponseCache.h"
#include "Utilities/UtilsMP4.h"

namespace ElectraUtilsMP4Tests
{
	using namespace Electra;

	constexpr EAutomationTestFlags TestFlags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

	using FBoxInfo = UtilsMP4::FMP4RootBoxLocator::FBoxInfo;

	constexpr uint32 Atom(char A, char B, char C, char D)
	{
		return ((uint32)(uint8)A << 24) | ((uint32)(uint8)B << 16) | ((uint32)(uint8)C << 8) | (uint32)(uint8)D;
	}

	void AppendU32(TArray<uint8>& Out, uint32 InValue)
	{
		Out.Add((uint8)(InValue >> 24));
		Out.Add((uint8)(InValue >> 16));
		Out.Add((uint8)(InValue >> 8));
		Out.Add((uint8)InValue);
	}

	void AppendU64(TArray<uint8>& Out, uint64 InValue)
	{
		AppendU32(Out, (uint32)(InValue >> 32));
		AppendU32(Out, (uint32)(InValue & 0xffffffffULL));
	}

	/** Appends a box header with the given 32 bit size and type, then InPayloadSize payload bytes with the value InFill. */
	void AppendBox(TArray<uint8>& Out, uint32 InSize, uint32 InType, int32 InPayloadSize, uint8 InFill)
	{
		AppendU32(Out, InSize);
		AppendU32(Out, InType);
		for(int32 i=0; i<InPayloadSize; ++i)
		{
			Out.Add(InFill);
		}
	}

	/** Appends a 16 byte 'ftyp' box. */
	void AppendFtyp(TArray<uint8>& Out)
	{
		AppendU32(Out, 16);
		AppendU32(Out, Atom('f','t','y','p'));
		AppendU32(Out, Atom('i','s','o','m'));
		AppendU32(Out, 0);
	}

	/** Writes the bytes to a file in the automation transient folder and deletes it when it goes out of scope. */
	struct FScopedFixtureFile
	{
		FString File;
		FString URL;
		bool bWritten = false;

		FScopedFixtureFile(const TCHAR* InName, const TArray<uint8>& InBytes)
		{
			File = FPaths::ConvertRelativePathToFull(FPaths::AutomationTransientDir() / TEXT("ElectraUtilsMP4") / InName);
			bWritten = FFileHelper::SaveArrayToFile(InBytes, *File);
			URL = FString(TEXT("file://")) + File;
		}
		~FScopedFixtureFile()
		{
			IFileManager::Get().Delete(*File, false, true, true);
		}
	};

	/** Result of one LocateRootBoxes call. */
	struct FLocateResult
	{
		bool bSuccess = false;
		bool bDownloadFailed = false;
		int64 FileSize = -1;
		FString ErrorMessage;
		HTTP::FConnectionInfo ConnectionInfo;
		TArray<FBoxInfo> Boxes;
	};

	FLocateResult Locate(const FString& InURL, const TArray<uint32>& InFirstBoxes, const TArray<uint32>& InStopAfterBoxes, const TArray<uint32>& InReadDataOfBoxes)
	{
		FLocateResult Result;
		TSharedPtrTS<IElectraHttpManager> Manager = IElectraHttpManager::Create();
		if (!Manager.IsValid())
		{
			return Result;
		}
		TArray<HTTP::FHTTPHeader> Headers;
		HTTP::FHTTPHeader Header;
		Header.Header = TEXT("X-Electra-Test");
		Header.Value = TEXT("1");
		Headers.Emplace(MoveTemp(Header));

		UtilsMP4::FMP4RootBoxLocator Locator;
		Result.bSuccess = Locator.LocateRootBoxes(Result.Boxes, Manager, InURL, Headers, InFirstBoxes, InStopAfterBoxes, InReadDataOfBoxes,
			UtilsMP4::FMP4RootBoxLocator::FCancellationCheckDelegate::CreateLambda([]() { return false; }));
		Result.bDownloadFailed = Locator.DidDownloadFail();
		Result.FileSize = Locator.GetFileSize();
		Result.ErrorMessage = Locator.GetErrorMessage();
		Result.ConnectionInfo = Locator.GetConnectionInfo();
		return Result;
	}

	TArray<uint8> BufferBytes(const TSharedPtrTS<FWaitableBuffer>& InBuffer)
	{
		TArray<uint8> Out;
		if (InBuffer.IsValid())
		{
			InBuffer->Lock();
			if (InBuffer->Num() > 0)
			{
				Out.Append(InBuffer->GetLinearReadData(), (int32)InBuffer->Num());
			}
			InBuffer->Unlock();
		}
		return Out;
	}
}

/*********************************************************************************************************************/
// FMP4RootBoxLocator: walks the top level boxes of an mp4 resource through the Electra HTTP manager.

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraMP4RootBoxLocatorAllBoxesTest, "Media.Electra.Contract.MP4.RootBoxLocator.FindsAllRootBoxesAndReadsRequestedData", ElectraUtilsMP4Tests::TestFlags)
bool FElectraMP4RootBoxLocatorAllBoxesTest::RunTest(const FString& Parameters)
{
	using namespace ElectraUtilsMP4Tests;
	// ftyp(16) + free(8) + moov(24) + mdat(5000). The mdat is larger than one 4 KiB read chunk.
	TArray<uint8> Bytes;
	AppendFtyp(Bytes);
	AppendBox(Bytes, 8, Atom('f','r','e','e'), 0, 0);
	AppendBox(Bytes, 24, Atom('m','o','o','v'), 16, 0x5a);
	AppendBox(Bytes, 5008, Atom('m','d','a','t'), 5000, 0x11);
	FScopedFixtureFile Fixture(TEXT("allboxes.mp4"), Bytes);
	if (!Fixture.bWritten)
	{
		AddError(TEXT("The fixture file could not be written"));
		return false;
	}

	FLocateResult R = Locate(Fixture.URL, { Atom('f','t','y','p') }, {}, { Atom('m','o','o','v') });
	TestTrue(TEXT("Locate succeeds"), R.bSuccess);
	TestFalse(TEXT("Download did not fail"), R.bDownloadFailed);
	TestTrue(TEXT("No error message"), R.ErrorMessage.IsEmpty());
	TestEqual(TEXT("File size comes from the Content-Range response"), R.FileSize, (int64)Bytes.Num());
	TestEqual(TEXT("Effective URL is the request URL"), R.ConnectionInfo.EffectiveURL, Fixture.URL);
	if (TestEqual(TEXT("Four root boxes"), R.Boxes.Num(), 4))
	{
		TestEqual(TEXT("Box 0 type"), R.Boxes[0].Type, Atom('f','t','y','p'));
		TestEqual(TEXT("Box 0 offset"), R.Boxes[0].Offset, (int64)0);
		TestEqual(TEXT("Box 0 size"), R.Boxes[0].Size, (int64)16);
		TestEqual(TEXT("Box 1 type"), R.Boxes[1].Type, Atom('f','r','e','e'));
		TestEqual(TEXT("Box 1 offset"), R.Boxes[1].Offset, (int64)16);
		TestEqual(TEXT("Box 2 type"), R.Boxes[2].Type, Atom('m','o','o','v'));
		TestEqual(TEXT("Box 2 offset"), R.Boxes[2].Offset, (int64)24);
		TestEqual(TEXT("Box 2 size"), R.Boxes[2].Size, (int64)24);
		TestEqual(TEXT("Box 3 type"), R.Boxes[3].Type, Atom('m','d','a','t'));
		TestEqual(TEXT("Box 3 offset"), R.Boxes[3].Offset, (int64)48);
		TestEqual(TEXT("Box 3 size"), R.Boxes[3].Size, (int64)5008);
		TestFalse(TEXT("Data of a box not asked for is not read"), R.Boxes[3].DataBuffer.IsValid());
		TArray<uint8> Moov = BufferBytes(R.Boxes[2].DataBuffer);
		TArray<uint8> Expected(Bytes.GetData() + 24, 24);
		TestTrue(TEXT("Data of the requested moov box is the whole box"), Moov == Expected);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraMP4RootBoxLocatorFirstBoxTest, "Media.Electra.Contract.MP4.RootBoxLocator.UnexpectedFirstBoxRejected", ElectraUtilsMP4Tests::TestFlags)
bool FElectraMP4RootBoxLocatorFirstBoxTest::RunTest(const FString& Parameters)
{
	using namespace ElectraUtilsMP4Tests;
	TArray<uint8> Bytes;
	AppendBox(Bytes, 24, Atom('m','o','o','v'), 16, 0);
	AppendFtyp(Bytes);
	FScopedFixtureFile Fixture(TEXT("firstbox.mp4"), Bytes);
	if (!Fixture.bWritten)
	{
		AddError(TEXT("The fixture file could not be written"));
		return false;
	}
	FLocateResult R = Locate(Fixture.URL, { Atom('f','t','y','p'), Atom('s','t','y','p') }, {}, {});
	TestFalse(TEXT("Locate fails"), R.bSuccess);
	TestFalse(TEXT("Download itself did not fail"), R.bDownloadFailed);
	TestTrue(TEXT("Error names the first box"), R.ErrorMessage.Contains(TEXT("First box is not of expected type")));
	TestEqual(TEXT("No boxes reported"), R.Boxes.Num(), 0);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraMP4RootBoxLocatorSizeZeroTest, "Media.Electra.Contract.MP4.RootBoxLocator.SizeZeroExtendsToEndOfFile", ElectraUtilsMP4Tests::TestFlags)
bool FElectraMP4RootBoxLocatorSizeZeroTest::RunTest(const FString& Parameters)
{
	using namespace ElectraUtilsMP4Tests;
	// ISO/IEC 14496-12 4.2: size 0 means the box extends to the end of the file.
	TArray<uint8> Bytes;
	AppendFtyp(Bytes);
	AppendBox(Bytes, 0, Atom('m','d','a','t'), 20, 0x44);
	FScopedFixtureFile Fixture(TEXT("sizezero.mp4"), Bytes);
	if (!Fixture.bWritten)
	{
		AddError(TEXT("The fixture file could not be written"));
		return false;
	}
	FLocateResult R = Locate(Fixture.URL, {}, {}, {});
	TestTrue(TEXT("Locate succeeds"), R.bSuccess);
	if (TestEqual(TEXT("Two boxes"), R.Boxes.Num(), 2))
	{
		TestEqual(TEXT("mdat size is the rest of the file"), R.Boxes[1].Size, (int64)28);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraMP4RootBoxLocatorLargeSizeTest, "Media.Electra.Contract.MP4.RootBoxLocator.LargeSizeIsRead", ElectraUtilsMP4Tests::TestFlags)
bool FElectraMP4RootBoxLocatorLargeSizeTest::RunTest(const FString& Parameters)
{
	using namespace ElectraUtilsMP4Tests;
	// ISO/IEC 14496-12 4.2: size 1 means a 64 bit largesize follows the type.
	TArray<uint8> Bytes;
	AppendFtyp(Bytes);
	AppendU32(Bytes, 1);
	AppendU32(Bytes, Atom('m','d','a','t'));
	AppendU64(Bytes, 40);
	for(int32 i=0; i<24; ++i)
	{
		Bytes.Add(0x55);
	}
	FScopedFixtureFile Fixture(TEXT("largesize.mp4"), Bytes);
	if (!Fixture.bWritten)
	{
		AddError(TEXT("The fixture file could not be written"));
		return false;
	}
	FLocateResult R = Locate(Fixture.URL, {}, {}, {});
	TestTrue(TEXT("Locate succeeds"), R.bSuccess);
	if (TestEqual(TEXT("Two boxes"), R.Boxes.Num(), 2))
	{
		TestEqual(TEXT("mdat size is the 64 bit value"), R.Boxes[1].Size, (int64)40);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraMP4RootBoxLocatorLargeSizeTruncatedTest, "Media.Electra.Contract.MP4.RootBoxLocator.TruncatedLargeSizeRejected", ElectraUtilsMP4Tests::TestFlags)
bool FElectraMP4RootBoxLocatorLargeSizeTruncatedTest::RunTest(const FString& Parameters)
{
	using namespace ElectraUtilsMP4Tests;
	// The file ends 4 bytes into the 64 bit size field.
	TArray<uint8> Bytes;
	AppendFtyp(Bytes);
	AppendU32(Bytes, 1);
	AppendU32(Bytes, Atom('f','r','e','e'));
	AppendU32(Bytes, 0);
	FScopedFixtureFile Fixture(TEXT("largesizetrunc.mp4"), Bytes);
	if (!Fixture.bWritten)
	{
		AddError(TEXT("The fixture file could not be written"));
		return false;
	}
	FLocateResult R = Locate(Fixture.URL, {}, {}, {});
	TestFalse(TEXT("Locate fails"), R.bSuccess);
	TestTrue(TEXT("Error names the truncated 64 bit size"), R.ErrorMessage.Contains(TEXT("64 bit size value is truncated")));
	TestEqual(TEXT("Only the ftyp box is reported"), R.Boxes.Num(), 1);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraMP4RootBoxLocatorUuidTest, "Media.Electra.Contract.MP4.RootBoxLocator.UuidBoxReportsUserType", ElectraUtilsMP4Tests::TestFlags)
bool FElectraMP4RootBoxLocatorUuidTest::RunTest(const FString& Parameters)
{
	using namespace ElectraUtilsMP4Tests;
	// ISO/IEC 14496-12 4.2: a 'uuid' box carries a 16 byte usertype after the size fields.
	TArray<uint8> Bytes;
	AppendFtyp(Bytes);
	AppendU32(Bytes, 28);
	AppendU32(Bytes, Atom('u','u','i','d'));
	for(int32 i=0; i<16; ++i)
	{
		Bytes.Add((uint8)(0xa0 + i));
	}
	AppendU32(Bytes, 0);
	FScopedFixtureFile Fixture(TEXT("uuid.mp4"), Bytes);
	if (!Fixture.bWritten)
	{
		AddError(TEXT("The fixture file could not be written"));
		return false;
	}
	FLocateResult R = Locate(Fixture.URL, {}, {}, {});
	TestTrue(TEXT("Locate succeeds"), R.bSuccess);
	if (TestEqual(TEXT("Two boxes"), R.Boxes.Num(), 2))
	{
		TestEqual(TEXT("uuid box size"), R.Boxes[1].Size, (int64)28);
		bool bSame = true;
		for(int32 i=0; i<16; ++i)
		{
			bSame = bSame && R.Boxes[1].UUID[i] == (uint8)(0xa0 + i);
		}
		TestTrue(TEXT("usertype is copied"), bSame);
		TestEqual(TEXT("Other boxes have an empty usertype"), R.Boxes[0].UUID[0], (uint8)0);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraMP4RootBoxLocatorUuidTruncatedTest, "Media.Electra.Contract.MP4.RootBoxLocator.TruncatedUuidRejected", ElectraUtilsMP4Tests::TestFlags)
bool FElectraMP4RootBoxLocatorUuidTruncatedTest::RunTest(const FString& Parameters)
{
	using namespace ElectraUtilsMP4Tests;
	// The file ends after 12 of the 16 usertype bytes.
	TArray<uint8> Bytes;
	AppendFtyp(Bytes);
	AppendU32(Bytes, 20);
	AppendU32(Bytes, Atom('u','u','i','d'));
	for(int32 i=0; i<12; ++i)
	{
		Bytes.Add(0x77);
	}
	FScopedFixtureFile Fixture(TEXT("uuidtrunc.mp4"), Bytes);
	if (!Fixture.bWritten)
	{
		AddError(TEXT("The fixture file could not be written"));
		return false;
	}
	FLocateResult R = Locate(Fixture.URL, {}, {}, {});
	TestFalse(TEXT("Locate fails"), R.bSuccess);
	TestTrue(TEXT("Error names the truncated uuid box"), R.ErrorMessage.Contains(TEXT("UUID box is truncated")));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraMP4RootBoxLocatorBoxPastEndTest, "Media.Electra.Contract.MP4.RootBoxLocator.BoxLargerThanFileRejected", ElectraUtilsMP4Tests::TestFlags)
bool FElectraMP4RootBoxLocatorBoxPastEndTest::RunTest(const FString& Parameters)
{
	using namespace ElectraUtilsMP4Tests;
	TArray<uint8> Bytes;
	AppendFtyp(Bytes);
	AppendBox(Bytes, 100, Atom('m','d','a','t'), 12, 0x66);
	FScopedFixtureFile Fixture(TEXT("pastend.mp4"), Bytes);
	if (!Fixture.bWritten)
	{
		AddError(TEXT("The fixture file could not be written"));
		return false;
	}
	FLocateResult R = Locate(Fixture.URL, {}, {}, {});
	TestFalse(TEXT("Locate fails"), R.bSuccess);
	TestTrue(TEXT("Error says the file is shorter than the boxes"), R.ErrorMessage.Contains(TEXT("File shorter than box sizes indicate")));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraMP4RootBoxLocatorTrailingBytesTest, "Media.Electra.Contract.MP4.RootBoxLocator.TrailingBytesShorterThanHeaderFail", ElectraUtilsMP4Tests::TestFlags)
bool FElectraMP4RootBoxLocatorTrailingBytesTest::RunTest(const FString& Parameters)
{
	using namespace ElectraUtilsMP4Tests;
	// 4 bytes after the last box are too few for a box header: the walk stops without success.
	TArray<uint8> Bytes;
	AppendFtyp(Bytes);
	AppendU32(Bytes, 8);
	FScopedFixtureFile Fixture(TEXT("trailing.mp4"), Bytes);
	if (!Fixture.bWritten)
	{
		AddError(TEXT("The fixture file could not be written"));
		return false;
	}
	FLocateResult R = Locate(Fixture.URL, {}, {}, {});
	TestFalse(TEXT("Locate does not succeed"), R.bSuccess);
	TestFalse(TEXT("Download did not fail"), R.bDownloadFailed);
	TestEqual(TEXT("Only the ftyp box is reported"), R.Boxes.Num(), 1);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraMP4RootBoxLocatorMissingFileTest, "Media.Electra.Contract.MP4.RootBoxLocator.MissingResourceReportsDownloadFailure", ElectraUtilsMP4Tests::TestFlags)
bool FElectraMP4RootBoxLocatorMissingFileTest::RunTest(const FString& Parameters)
{
	using namespace ElectraUtilsMP4Tests;
	const FString File = FPaths::ConvertRelativePathToFull(FPaths::AutomationTransientDir() / TEXT("ElectraUtilsMP4/does_not_exist.mp4"));
	FLocateResult R = Locate(FString(TEXT("file://")) + File, {}, {}, {});
	TestFalse(TEXT("Locate fails"), R.bSuccess);
	TestTrue(TEXT("Download failure is reported"), R.bDownloadFailed);
	TestEqual(TEXT("Status is 404"), R.ConnectionInfo.StatusInfo.HTTPStatus, 404);
	TestEqual(TEXT("File size stays unknown"), R.FileSize, (int64)-1);
	TestEqual(TEXT("No boxes"), R.Boxes.Num(), 0);
	return true;
}

/*********************************************************************************************************************/
// FMP4ChunkLoader: loads one byte range of a resource through the Electra HTTP manager.

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraMP4ChunkLoaderRangeTest, "Media.Electra.Contract.MP4.ChunkLoader.LoadsRequestedRange", ElectraUtilsMP4Tests::TestFlags)
bool FElectraMP4ChunkLoaderRangeTest::RunTest(const FString& Parameters)
{
	using namespace ElectraUtilsMP4Tests;
	TArray<uint8> Bytes;
	for(int32 i=0; i<300; ++i)
	{
		Bytes.Add((uint8)i);
	}
	FScopedFixtureFile Fixture(TEXT("chunk.bin"), Bytes);
	if (!Fixture.bWritten)
	{
		AddError(TEXT("The fixture file could not be written"));
		return false;
	}
	TSharedPtrTS<IElectraHttpManager> Manager = IElectraHttpManager::Create();
	if (!Manager.IsValid())
	{
		AddError(TEXT("The HTTP manager could not be created"));
		return false;
	}
	TSharedPtrTS<IHTTPResponseCache> Cache = IHTTPResponseCache::Create(1 << 20, 16, nullptr);
	UtilsMP4::FMP4ChunkLoader Loader;
	TSharedPtrTS<FWaitableBuffer> Buffer = Loader.LoadChunk(100, 50, Manager, Cache, Fixture.URL,
		UtilsMP4::FMP4ChunkLoader::FCancellationCheckDelegate::CreateLambda([]() { return false; }));
	TestTrue(TEXT("Chunk returned"), Buffer.IsValid());
	TestFalse(TEXT("Download did not fail"), Loader.DidDownloadFail());
	TestEqual(TEXT("File size comes from the Content-Range response"), Loader.GetFileSize(), (int64)300);
	TestEqual(TEXT("Status is 206"), Loader.GetConnectionInfo().StatusInfo.HTTPStatus, 206);
	TestTrue(TEXT("No error message"), Loader.GetErrorMessage().IsEmpty());
	TArray<uint8> Got = BufferBytes(Buffer);
	TArray<uint8> Expected(Bytes.GetData() + 100, 50);
	TestTrue(TEXT("Chunk holds bytes 100 to 149"), Got == Expected);
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
