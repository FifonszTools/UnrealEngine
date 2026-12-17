// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "CoreMinimal.h"
#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "HAL/FileManager.h"
#include "HAL/PlatformProcess.h"
#include "HAL/PlatformTime.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "ElectraHTTPStream.h"
#include "ElectraHTTPStreamBuffer.h"
#include "Utilities/HttpRangeHeader.h"
#include "HTTP/HTTPManager.h"
#include "HTTP/HTTPResponseCache.h"
#include "Player/AdaptiveStreamingPlayerResourceRequest.h"
#include "StreamDataBuffer.h"
#include <atomic>

namespace ElectraHTTPManagerTests
{
	using namespace Electra;

	constexpr EAutomationTestFlags TestFlags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

	/** Result of one request run through the Electra HTTP manager. */
	struct FManagerResult
	{
		bool bCompleted = false;
		bool bBufferErrored = false;
		HTTP::FConnectionInfo ConnectionInfo;
		TArray<uint8> Data;
	};

	/** Runs a single request through the shared Electra HTTP manager and waits up to 3 seconds for completion. */
	FManagerResult RunManagerRequest(const FString& InURL, const FString& InRange = FString())
	{
		FManagerResult Result;
		TSharedPtrTS<IElectraHttpManager> Manager = IElectraHttpManager::Create();
		if (!Manager.IsValid())
		{
			return Result;
		}
		TSharedPtrTS<FWaitableBuffer> ReceiveBuffer = MakeSharedTS<FWaitableBuffer>();
		ReceiveBuffer->Reserve(4096);
		TSharedPtrTS<IElectraHttpManager::FProgressListener> Listener = MakeSharedTS<IElectraHttpManager::FProgressListener>();
		TSharedPtr<std::atomic<bool>, ESPMode::ThreadSafe> bDone = MakeShared<std::atomic<bool>, ESPMode::ThreadSafe>(false);
		Listener->CompletionDelegate.BindLambda([bDone](const IElectraHttpManager::FRequest*)
		{
			*bDone = true;
		});

		TSharedPtrTS<IElectraHttpManager::FRequest> Request = MakeSharedTS<IElectraHttpManager::FRequest>();
		Request->Parameters.URL = InURL;
		if (InRange.Len())
		{
			Request->Parameters.Range.Set(InRange);
		}
		Request->ReceiveBuffer = ReceiveBuffer;
		Request->ProgressListener = Listener;
		Manager->AddRequest(Request, false);

		const double EndTime = FPlatformTime::Seconds() + 3.0;
		while(!*bDone && FPlatformTime::Seconds() < EndTime)
		{
			FPlatformProcess::Sleep(0.005f);
		}
		Result.bCompleted = *bDone;
		Manager->RemoveRequest(Request, false);
		Listener->Clear();

		Result.ConnectionInfo = Request->ConnectionInfo;
		Result.bBufferErrored = ReceiveBuffer->HasErrored();
		ReceiveBuffer->Lock();
		const int64 NumAvail = ReceiveBuffer->Num();
		if (NumAvail > 0)
		{
			Result.Data.Append(ReceiveBuffer->GetLinearReadData(), (int32)NumAvail);
		}
		ReceiveBuffer->Unlock();
		return Result;
	}

	FString BytesToString(const TArray<uint8>& InBytes)
	{
		FString Out;
		for(uint8 Byte : InBytes)
		{
			Out.AppendChar((TCHAR)Byte);
		}
		return Out;
	}

	/** Minimal response object used to place entries into the response cache. */
	class FTestResponse : public IElectraHTTPStreamResponse
	{
	public:
		FTestResponse(const FString& InURL, int32 InFirstByteValue, int32 InNumBytes, const FString& InStatusLine)
			: URL(InURL), StatusLine(InStatusLine)
		{
			TArray<uint8> Bytes;
			for(int32 i=0; i<InNumBytes; ++i)
			{
				Bytes.Add((uint8)((InFirstByteValue + i) & 255));
			}
			Buffer.AddData(Bytes);
			Buffer.SetEOS();
			Headers.Emplace(FMediaHTTPHeader(TEXT("Content-Type"), TEXT("video/mp4")));
		}
		EStatus GetStatus() override { return EStatus::Completed; }
		EState GetState() override { return EState::Finished; }
		FString GetErrorMessage() override { return FString(); }
		int32 GetHTTPResponseCode() override { return StatusLine.Contains(TEXT("206")) ? 206 : 200; }
		int64 GetNumResponseBytesReceived() override { return Buffer.GetNumTotalBytesAdded(); }
		int64 GetNumRequestBytesSent() override { return 0; }
		FString GetEffectiveURL() override { return URL; }
		void GetAllHeaders(TArray<FMediaHTTPHeader>& OutHeaders) override { OutHeaders = Headers; }
		FString GetHTTPStatusLine() override { return StatusLine; }
		FString GetContentLengthHeader() override { return FString(); }
		FString GetContentRangeHeader() override { return FString(); }
		FString GetAcceptRangesHeader() override { return FString(); }
		FString GetTransferEncodingHeader() override { return FString(); }
		FString GetContentTypeHeader() override { return TEXT("video/mp4"); }
		IElectraHTTPStreamBuffer& GetResponseData() override { return Buffer; }
		double GetTimeElapsed() override { return 0.0; }
		double GetTimeSinceLastDataArrived() override { return 0.0; }
		double GetTimeUntilNameResolved() override { return 0.0; }
		double GetTimeUntilConnected() override { return 0.0; }
		double GetTimeUntilRequestSent() override { return 0.0; }
		double GetTimeUntilHeadersAvailable() override { return 0.0; }
		double GetTimeUntilFirstByte() override { return 0.0; }
		double GetTimeUntilFinished() override { return 0.0; }
		int32 GetTimingTraces(TArray<FTimingTrace>* OutTraces, int32 InNumToRemove) override { return 0; }
		void SetEnableTimingTraces() override {}
	private:
		FString URL;
		FString StatusLine;
		TArray<FMediaHTTPHeader> Headers;
		FElectraHTTPStreamBuffer Buffer;
	};

	/** Creates a cache item for bytes [InStart, InEnd] of a document of InDocSize bytes. Byte values equal their offset modulo 256. */
	TSharedPtrTS<IHTTPResponseCache::FCacheItem> MakeCacheItem(const FString& InURL, int64 InStart, int64 InEnd, int64 InDocSize, const FString& InEffectiveURL = FString())
	{
		TSharedPtrTS<IHTTPResponseCache::FCacheItem> Item = MakeSharedTS<IHTTPResponseCache::FCacheItem>();
		Item->RequestedURL = InURL;
		Item->EffectiveURL = InEffectiveURL.Len() ? InEffectiveURL : InURL;
		Item->Range.SetStart(InStart);
		Item->Range.SetEndIncluding(InEnd);
		Item->Range.DocumentSize = InDocSize;
		Item->Response = MakeShared<FTestResponse, ESPMode::ThreadSafe>(Item->EffectiveURL, (int32)InStart, (int32)(InEnd - InStart + 1), TEXT("HTTP/1.1 200 OK"));
		return Item;
	}

	ElectraHTTPStream::FHttpRange MakeRange(int64 InStart, int64 InEnd)
	{
		ElectraHTTPStream::FHttpRange Range;
		Range.SetStart(InStart);
		Range.SetEndIncluding(InEnd);
		return Range;
	}

	IHTTPResponseCache::EScatterResult Lookup(const TSharedPtrTS<IHTTPResponseCache>& InCache, const FString& InURL, int64 InStart, int64 InEnd, TSharedPtrTS<IHTTPResponseCache::FCacheItem>& OutItem)
	{
		return InCache->GetScatteredCacheEntity(OutItem, InURL, MakeRange(InStart, InEnd), IHTTPResponseCache::FQualityInfo());
	}

	/** Copies the readable bytes of a cached response. */
	TArray<uint8> ReadAll(IElectraHTTPStreamResponsePtr InResponse)
	{
		TArray<uint8> Out;
		if (InResponse.IsValid())
		{
			const uint8* Data = nullptr;
			int64 Num = 0;
			InResponse->GetResponseData().LockBuffer(Data, Num);
			Out.Append(Data, (int32)Num);
			InResponse->GetResponseData().UnlockBuffer(0);
		}
		return Out;
	}

	bool BytesAreOffsets(const TArray<uint8>& InBytes, int64 InFirstOffset)
	{
		for(int32 i=0; i<InBytes.Num(); ++i)
		{
			if (InBytes[i] != (uint8)((InFirstOffset + i) & 255))
			{
				return false;
			}
		}
		return true;
	}
}

using namespace ElectraHTTPManagerTests;

/*********************************************************************************************************************/
// HTTP range header helpers (ElectraHTTPStream public utility, used by the HTTP manager and the response cache).

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraHTTPStreamRangeStringTest, "Media.Electra.Contract.HTTPStream.RangeRequestString", ElectraHTTPManagerTests::TestFlags)
bool FElectraHTTPStreamRangeStringTest::RunTest(const FString& Parameters)
{
	ElectraHTTPStream::FHttpRange Range;
	TestFalse(TEXT("A new range is not set"), Range.IsSet());
	TestTrue(TEXT("A new range means the whole document"), Range.IsEverything());
	TestEqual(TEXT("Unset range string"), Range.GetString(true), FString(TEXT("bytes=0-")));

	Range.Set(TEXT("100-199"));
	TestEqual(TEXT("Closed range start"), Range.GetStart(), (int64)100);
	TestEqual(TEXT("Closed range end"), Range.GetEndIncluding(), (int64)199);
	TestEqual(TEXT("Closed range size includes both ends"), Range.GetNumberOfBytes(), (int64)100);
	TestFalse(TEXT("Closed range is not open ended"), Range.IsOpenEnded());
	TestEqual(TEXT("Closed range string"), Range.GetString(true), FString(TEXT("bytes=100-199")));

	Range.Reset();
	Range.Set(TEXT("4096-"));
	TestTrue(TEXT("Start-only range is open ended"), Range.IsOpenEnded());
	TestEqual(TEXT("Open range has no byte count"), Range.GetNumberOfBytes(), (int64)-1);
	TestEqual(TEXT("Open range string"), Range.GetString(), FString(TEXT("4096-")));
	TestFalse(TEXT("Open range from 4096 is not everything"), Range.IsEverything());

	Range.Reset();
	Range.Set(TEXT("0-"));
	TestTrue(TEXT("Range 0- is the whole document"), Range.IsEverything());

	// Values beyond 32 bits must survive the round trip (large media files).
	Range.Reset();
	Range.Set(TEXT("5000000000-5000000099"));
	TestEqual(TEXT("64-bit range size"), Range.GetNumberOfBytes(), (int64)100);
	TestEqual(TEXT("64-bit range string"), Range.GetString(true), FString(TEXT("bytes=5000000000-5000000099")));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraHTTPStreamContentRangeParseTest, "Media.Electra.Contract.HTTPStream.ContentRangeParse", ElectraHTTPManagerTests::TestFlags)
bool FElectraHTTPStreamContentRangeParseTest::RunTest(const FString& Parameters)
{
	ElectraHTTPStream::FHttpRange Range;
	TestTrue(TEXT("Plain value parses"), Range.ParseFromContentRangeResponse(TEXT("bytes 26151-157222/7594984")));
	TestEqual(TEXT("Start"), Range.GetStart(), (int64)26151);
	TestEqual(TEXT("End"), Range.GetEndIncluding(), (int64)157222);
	TestEqual(TEXT("Document size"), Range.GetDocumentSize(), (int64)7594984);

	TestTrue(TEXT("Full header line parses"), Range.ParseFromContentRangeResponse(TEXT("Content-Range: bytes 0-99/*")));
	TestEqual(TEXT("Unknown size is -1"), Range.GetDocumentSize(), (int64)-1);
	TestEqual(TEXT("Byte count from header"), Range.GetNumberOfBytes(), (int64)100);

	TestFalse(TEXT("Unsatisfied range form is rejected"), Range.ParseFromContentRangeResponse(TEXT("bytes */7594984")));
	TestFalse(TEXT("Garbage is rejected"), Range.ParseFromContentRangeResponse(TEXT("bytes abc-def/ghi")));
	TestFalse(TEXT("Empty value is rejected"), Range.ParseFromContentRangeResponse(FString()));
	TestFalse(TEXT("Rejected parse leaves the range unset"), Range.IsSet());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraHTTPStreamBufferReadWhileWritingTest, "Media.Electra.Contract.HTTPStream.BufferReadWhileWriting", ElectraHTTPManagerTests::TestFlags)
bool FElectraHTTPStreamBufferReadWhileWritingTest::RunTest(const FString& Parameters)
{
	FElectraHTTPStreamBuffer Buffer;
	TestEqual(TEXT("Length from header is unknown at first"), Buffer.GetLengthFromResponseHeader(), (int64)-1);
	Buffer.SetLengthFromResponseHeader(10);
	TArray<uint8> First = { 0, 1, 2, 3, 4, 5 };
	Buffer.AddData(First);
	TestEqual(TEXT("Available after first add"), Buffer.GetNumBytesAvailableForRead(), (int64)6);

	const uint8* Data = nullptr;
	int64 Num = 0;
	Buffer.LockBuffer(Data, Num);
	TestEqual(TEXT("Lock reports all unread bytes"), Num, (int64)6);
	TestTrue(TEXT("First byte"), Data && Data[0] == 0);
	Buffer.UnlockBuffer(4);
	TestEqual(TEXT("Handed out after partial read"), Buffer.GetNumTotalBytesHandedOut(), (int64)4);
	TestEqual(TEXT("Available after partial read"), Buffer.GetNumBytesAvailableForRead(), (int64)2);

	// More data arrives while the reader is part way through.
	const uint8 Second[] = { 6, 7, 8, 9 };
	Buffer.AddData(TConstArrayView<const uint8>(Second, 4));
	TestFalse(TEXT("Not all consumed before EOS"), Buffer.HasAllDataBeenConsumed());
	Buffer.LockBuffer(Data, Num);
	TestEqual(TEXT("Unread bytes span both adds"), Num, (int64)6);
	TestTrue(TEXT("Next byte continues after the consumed part"), Data && Data[0] == 4 && Data[5] == 9);
	Buffer.UnlockBuffer(6);
	TestFalse(TEXT("All read but EOS not set yet"), Buffer.HasAllDataBeenConsumed());
	Buffer.SetEOS();
	TestTrue(TEXT("All consumed after EOS"), Buffer.HasAllDataBeenConsumed());
	TestEqual(TEXT("Total added"), Buffer.GetNumTotalBytesAdded(), (int64)10);

	// A cachable buffer can be read again from the start.
	TestTrue(TEXT("Rewind works on a cachable buffer"), Buffer.RewindToBeginning());
	TestEqual(TEXT("Rewind restores all bytes"), Buffer.GetNumBytesAvailableForRead(), (int64)10);
	TestEqual(TEXT("Rewind resets the hand-out count"), Buffer.GetNumTotalBytesHandedOut(), (int64)0);

	// Copying a sub range from another buffer.
	FElectraHTTPStreamBuffer Copy;
	Copy.AddData(Buffer, 3, 4);
	Copy.LockBuffer(Data, Num);
	TestEqual(TEXT("Sub range copy size"), Num, (int64)4);
	TestTrue(TEXT("Sub range copy content"), Data && Data[0] == 3 && Data[3] == 6);
	Copy.UnlockBuffer(0);

	Buffer.SetIsCachable(false);
	TestFalse(TEXT("Rewind is refused on a non-cachable buffer"), Buffer.RewindToBeginning());
	return true;
}

/*********************************************************************************************************************/
// HTTP manager with local (data: and file://) URLs. These do not need a network connection.

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraHTTPManagerDataUrlBase64Test, "Media.Electra.Contract.HTTPManager.DataUrlBase64", ElectraHTTPManagerTests::TestFlags)
bool FElectraHTTPManagerDataUrlBase64Test::RunTest(const FString& Parameters)
{
	FManagerResult Result = RunManagerRequest(TEXT("data:text/plain;base64,SGVsbG8gRWxlY3RyYQ=="));
	TestTrue(TEXT("Request completed"), Result.bCompleted);
	TestEqual(TEXT("Status"), Result.ConnectionInfo.StatusInfo.HTTPStatus, 200);
	TestEqual(TEXT("Error code"), Result.ConnectionInfo.StatusInfo.ErrorCode, 0);
	TestEqual(TEXT("Content length"), Result.ConnectionInfo.ContentLength, (int64)13);
	TestEqual(TEXT("Decoded body"), BytesToString(Result.Data), FString(TEXT("Hello Electra")));
	TestEqual(TEXT("Mime type"), Result.ConnectionInfo.ContentType, FString(TEXT("text/plain")));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraHTTPManagerDataUrlBase64SlashTest, "Media.Electra.Contract.HTTPManager.DataUrlBase64WithSlash", ElectraHTTPManagerTests::TestFlags)
bool FElectraHTTPManagerDataUrlBase64SlashTest::RunTest(const FString& Parameters)
{
	// RFC 4648 base64 uses '/' and '+'. Bytes 0xFF 0xFF 0xFE 0xFB encode to "//7+".
	FManagerResult Result = RunManagerRequest(TEXT("data:application/octet-stream;base64,AAH//7+A"));
	TestTrue(TEXT("Request completed"), Result.bCompleted);
	TestEqual(TEXT("Error code"), Result.ConnectionInfo.StatusInfo.ErrorCode, 0);
	const TArray<uint8> Expected = { 0x00, 0x01, 0xFF, 0xFF, 0xBF, 0x80 };
	TestEqual(TEXT("Decoded size"), Result.Data.Num(), Expected.Num());
	TestTrue(TEXT("Decoded bytes"), Result.Data == Expected);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraHTTPManagerDataUrlPercentTest, "Media.Electra.Contract.HTTPManager.DataUrlPercentEncoded", ElectraHTTPManagerTests::TestFlags)
bool FElectraHTTPManagerDataUrlPercentTest::RunTest(const FString& Parameters)
{
	FManagerResult Result = RunManagerRequest(TEXT("data:,A%20B%2C%25"));
	TestTrue(TEXT("Request completed"), Result.bCompleted);
	TestEqual(TEXT("Status"), Result.ConnectionInfo.StatusInfo.HTTPStatus, 200);
	TestEqual(TEXT("Percent-decoded body"), BytesToString(Result.Data), FString(TEXT("A B,%")));
	TestEqual(TEXT("Default mime type"), Result.ConnectionInfo.ContentType, FString(TEXT("text/plain;charset=US-ASCII")));
	TestTrue(TEXT("A data URL has no effective URL"), Result.ConnectionInfo.EffectiveURL.IsEmpty());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraHTTPManagerDataUrlBase64PayloadTest, "Media.Electra.Contract.HTTPManager.DataUrlPayloadNamedBase64", ElectraHTTPManagerTests::TestFlags)
bool FElectraHTTPManagerDataUrlBase64PayloadTest::RunTest(const FString& Parameters)
{
	// RFC 2397 section 3: ";base64" is only an encoding marker when it ends the media type before the comma.
	// A plain text payload that happens to read "base64" must be returned as is.
	FManagerResult Result = RunManagerRequest(TEXT("data:text/plain,base64"));
	TestTrue(TEXT("Request completed"), Result.bCompleted);
	TestEqual(TEXT("Payload is not base64 decoded"), BytesToString(Result.Data), FString(TEXT("base64")));
	TestEqual(TEXT("Mime type"), Result.ConnectionInfo.ContentType, FString(TEXT("text/plain")));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraHTTPManagerDataUrlRangeTest, "Media.Electra.Contract.HTTPManager.DataUrlRange", ElectraHTTPManagerTests::TestFlags)
bool FElectraHTTPManagerDataUrlRangeTest::RunTest(const FString& Parameters)
{
	FManagerResult Result = RunManagerRequest(TEXT("data:,0123456789"), TEXT("2-5"));
	TestTrue(TEXT("Request completed"), Result.bCompleted);
	TestEqual(TEXT("Status for a range"), Result.ConnectionInfo.StatusInfo.HTTPStatus, 206);
	TestEqual(TEXT("Ranged body"), BytesToString(Result.Data), FString(TEXT("2345")));
	TestEqual(TEXT("Content length of the range"), Result.ConnectionInfo.ContentLength, (int64)4);
	TestTrue(TEXT("Content-Range describes the range"), Result.ConnectionInfo.ContentRangeHeader.Contains(TEXT("bytes 2-5/10")));

	// An end past the data is clamped to the last byte.
	FManagerResult Clamped = RunManagerRequest(TEXT("data:,0123456789"), TEXT("8-50"));
	TestEqual(TEXT("Clamped status"), Clamped.ConnectionInfo.StatusInfo.HTTPStatus, 206);
	TestEqual(TEXT("Clamped body"), BytesToString(Clamped.Data), FString(TEXT("89")));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraHTTPManagerFileUrlTest, "Media.Electra.Contract.HTTPManager.FileUrlFullAndRange", ElectraHTTPManagerTests::TestFlags)
bool FElectraHTTPManagerFileUrlTest::RunTest(const FString& Parameters)
{
	const FString Dir = FPaths::ConvertRelativePathToFull(FPaths::AutomationTransientDir() / TEXT("ElectraHTTPManager"));
	const FString File = Dir / TEXT("segment.bin");
	TArray<uint8> Content;
	for(int32 i=0; i<300; ++i)
	{
		Content.Add((uint8)i);
	}
	if (!TestTrue(TEXT("Fixture written"), FFileHelper::SaveArrayToFile(Content, *File)))
	{
		return false;
	}
	const FString URL = FString(TEXT("file://")) + File;

	FManagerResult Full = RunManagerRequest(URL);
	TestTrue(TEXT("Full request completed"), Full.bCompleted);
	TestEqual(TEXT("Full status"), Full.ConnectionInfo.StatusInfo.HTTPStatus, 200);
	TestEqual(TEXT("Full content length"), Full.ConnectionInfo.ContentLength, (int64)300);
	TestTrue(TEXT("Full body matches"), Full.Data == Content);
	TestEqual(TEXT("Effective URL is the request URL"), Full.ConnectionInfo.EffectiveURL, URL);
	TestEqual(TEXT("Bytes read"), Full.ConnectionInfo.BytesReadSoFar, (int64)300);

	FManagerResult Ranged = RunManagerRequest(URL, TEXT("256-"));
	TestEqual(TEXT("Open range status"), Ranged.ConnectionInfo.StatusInfo.HTTPStatus, 206);
	TestEqual(TEXT("Open range size"), Ranged.Data.Num(), 44);
	TestTrue(TEXT("Open range content"), Ranged.Data.Num() == 44 && Ranged.Data[0] == 0 && Ranged.Data[43] == 43);
	TestTrue(TEXT("Open range Content-Range"), Ranged.ConnectionInfo.ContentRangeHeader.Contains(TEXT("bytes 256-299/300")));

	IFileManager::Get().DeleteDirectory(*Dir, false, true);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraHTTPManagerFileMissingTest, "Media.Electra.Contract.HTTPManager.FileUrlMissingIsError", ElectraHTTPManagerTests::TestFlags)
bool FElectraHTTPManagerFileMissingTest::RunTest(const FString& Parameters)
{
	const FString File = FPaths::ConvertRelativePathToFull(FPaths::AutomationTransientDir() / TEXT("ElectraHTTPManager/does_not_exist.bin"));
	FManagerResult Result = RunManagerRequest(FString(TEXT("file://")) + File);
	TestTrue(TEXT("Request completed"), Result.bCompleted);
	TestEqual(TEXT("Status is 404"), Result.ConnectionInfo.StatusInfo.HTTPStatus, 404);
	TestEqual(TEXT("Error code is HTTP returned error"), Result.ConnectionInfo.StatusInfo.ErrorCode, (int32)HTTP::EStatusErrorCode::ERRCODE_HTTP_RETURNED_ERROR);
	TestTrue(TEXT("Receive buffer is flagged as errored"), Result.bBufferErrored);
	TestTrue(TEXT("Error detail is an error, like an HTTP 404"), Result.ConnectionInfo.StatusInfo.ErrorDetail.IsError());
	TestEqual(TEXT("No data"), Result.Data.Num(), 0);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraHTTPManagerRangeBeyondEndTest, "Media.Electra.Contract.HTTPManager.LocalRangeBeyondEndIsError", ElectraHTTPManagerTests::TestFlags)
bool FElectraHTTPManagerRangeBeyondEndTest::RunTest(const FString& Parameters)
{
	// A range that starts past the end must fail the same way an HTTP 416 response fails (status >= 400 is an error).
	FManagerResult Result = RunManagerRequest(TEXT("data:,0123456789"), TEXT("20-29"));
	TestTrue(TEXT("Request completed"), Result.bCompleted);
	TestEqual(TEXT("Status is 416"), Result.ConnectionInfo.StatusInfo.HTTPStatus, 416);
	TestTrue(TEXT("Content-Range gives the size"), Result.ConnectionInfo.ContentRangeHeader.Contains(TEXT("*/10")));
	TestEqual(TEXT("Error code is HTTP returned error"), Result.ConnectionInfo.StatusInfo.ErrorCode, (int32)HTTP::EStatusErrorCode::ERRCODE_HTTP_RETURNED_ERROR);
	TestTrue(TEXT("Receive buffer is flagged as errored"), Result.bBufferErrored);
	TestTrue(TEXT("Error detail is an error"), Result.ConnectionInfo.StatusInfo.ErrorDetail.IsError());
	TestEqual(TEXT("No data"), Result.Data.Num(), 0);
	return true;
}

/*********************************************************************************************************************/
// HTTP response cache.

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraResponseCacheHitMissTest, "Media.Electra.Contract.ResponseCache.ExactHitAndMiss", ElectraHTTPManagerTests::TestFlags)
bool FElectraResponseCacheHitMissTest::RunTest(const FString& Parameters)
{
	TSharedPtrTS<IHTTPResponseCache> Cache = IHTTPResponseCache::Create(1 << 20, 16, nullptr);
	const FString URL(TEXT("https://cdn.example/seg1.m4s"));
	TSharedPtrTS<IHTTPResponseCache::FCacheItem> Out;
	TestEqual(TEXT("Empty cache misses"), Lookup(Cache, URL, 0, 99, Out), IHTTPResponseCache::EScatterResult::Miss);
	TestTrue(TEXT("A miss returns the range to fetch"), Out.IsValid() && Out->Range.GetStart() == 0 && Out->Range.GetEndIncluding() == 99 && !Out->Response.IsValid());

	Cache->CacheEntity(MakeCacheItem(URL, 0, 99, 100));
	TestEqual(TEXT("Same range hits fully"), Lookup(Cache, URL, 0, 99, Out), IHTTPResponseCache::EScatterResult::FullHit);
	TArray<uint8> Bytes = ReadAll(Out->Response);
	TestEqual(TEXT("Full hit size"), Bytes.Num(), 100);
	TestTrue(TEXT("Full hit content"), BytesAreOffsets(Bytes, 0));

	TestEqual(TEXT("Other URL misses"), Lookup(Cache, TEXT("https://cdn.example/seg2.m4s"), 0, 99, Out), IHTTPResponseCache::EScatterResult::Miss);
	TestEqual(TEXT("Range after the cached block misses"), Lookup(Cache, URL, 100, 199, Out), IHTTPResponseCache::EScatterResult::Miss);

	// An entry without an effective URL is not cached.
	TSharedPtrTS<IHTTPResponseCache::FCacheItem> NoUrl = MakeCacheItem(TEXT("https://cdn.example/seg3.m4s"), 0, 9, 10);
	NoUrl->EffectiveURL.Empty();
	Cache->CacheEntity(NoUrl);
	TestEqual(TEXT("Entry without effective URL is not stored"), Lookup(Cache, TEXT("https://cdn.example/seg3.m4s"), 0, 9, Out), IHTTPResponseCache::EScatterResult::Miss);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraResponseCacheSubRangeTest, "Media.Electra.Contract.ResponseCache.SubRangeServedFromBlock", ElectraHTTPManagerTests::TestFlags)
bool FElectraResponseCacheSubRangeTest::RunTest(const FString& Parameters)
{
	TSharedPtrTS<IHTTPResponseCache> Cache = IHTTPResponseCache::Create(1 << 20, 16, nullptr);
	const FString URL(TEXT("https://cdn.example/media.mp4"));
	Cache->CacheEntity(MakeCacheItem(URL, 0, 299, 300));

	TSharedPtrTS<IHTTPResponseCache::FCacheItem> Out;
	const IHTTPResponseCache::EScatterResult Result = Lookup(Cache, URL, 100, 149, Out);
	TestNotEqual(TEXT("A sub range of a cached block is not a miss"), Result, IHTTPResponseCache::EScatterResult::Miss);
	if (TestTrue(TEXT("Response synthesized"), Out.IsValid() && Out->Response.IsValid()))
	{
		TArray<uint8> Bytes = ReadAll(Out->Response);
		TestEqual(TEXT("Sub range size"), Bytes.Num(), 50);
		TestTrue(TEXT("Sub range content"), BytesAreOffsets(Bytes, 100));
		TestEqual(TEXT("Synthesized status is 206"), Out->Response->GetHTTPResponseCode(), 206);
		TestTrue(TEXT("Synthesized Content-Range"), Out->Response->GetContentRangeHeader().Contains(TEXT("100-149/300")));
		TestEqual(TEXT("Synthesized Content-Length"), Out->Response->GetContentLengthHeader(), FString(TEXT("50")));
		TestTrue(TEXT("Synthesized data has EOS"), Out->Response->GetResponseData().GetEOS());
		TestEqual(TEXT("Served range"), Out->Range.GetNumberOfBytes(), (int64)50);
	}

	// A request that extends past the cached block gets the cached part and the range that was served.
	Lookup(Cache, URL, 250, 399, Out);
	if (TestTrue(TEXT("Partial response synthesized"), Out.IsValid() && Out->Response.IsValid()))
	{
		TestEqual(TEXT("Only the cached bytes are served"), ReadAll(Out->Response).Num(), 50);
		TestEqual(TEXT("Served range end is the block end"), Out->Range.GetEndIncluding(), (int64)299);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraResponseCacheGapTest, "Media.Electra.Contract.ResponseCache.GapBeforeBlockIsFetched", ElectraHTTPManagerTests::TestFlags)
bool FElectraResponseCacheGapTest::RunTest(const FString& Parameters)
{
	TSharedPtrTS<IHTTPResponseCache> Cache = IHTTPResponseCache::Create(1 << 20, 16, nullptr);
	const FString URL(TEXT("https://cdn.example/media.mp4"));
	Cache->CacheEntity(MakeCacheItem(URL, 100, 199, 1000, TEXT("https://edge2.example/media.mp4")));

	TSharedPtrTS<IHTTPResponseCache::FCacheItem> Out;
	TestEqual(TEXT("Request starting before the block is partial"), Lookup(Cache, URL, 0, 199, Out), IHTTPResponseCache::EScatterResult::PartialHit);
	TestTrue(TEXT("No cached response for the missing head"), Out.IsValid() && !Out->Response.IsValid());
	TestEqual(TEXT("Fetch starts at the request start"), Out->Range.GetStart(), (int64)0);
	TestEqual(TEXT("Fetch ends just before the cached block"), Out->Range.GetEndIncluding(), (int64)99);
	TestEqual(TEXT("Fetch goes to the effective URL of the block"), Out->EffectiveURL, FString(TEXT("https://edge2.example/media.mp4")));

	// Lookup by effective URL finds the same block.
	TestEqual(TEXT("Lookup by effective URL"), Lookup(Cache, TEXT("https://edge2.example/media.mp4"), 100, 199, Out), IHTTPResponseCache::EScatterResult::FullHit);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraResponseCacheAdjacentTest, "Media.Electra.Contract.ResponseCache.AdjacentBlocksJoined", ElectraHTTPManagerTests::TestFlags)
bool FElectraResponseCacheAdjacentTest::RunTest(const FString& Parameters)
{
	TSharedPtrTS<IHTTPResponseCache> Cache = IHTTPResponseCache::Create(1 << 20, 16, nullptr);
	const FString URL(TEXT("https://cdn.example/media.mp4"));
	// Added out of order on purpose.
	Cache->CacheEntity(MakeCacheItem(URL, 50, 99, 200));
	Cache->CacheEntity(MakeCacheItem(URL, 0, 49, 200));
	Cache->CacheEntity(MakeCacheItem(URL, 150, 199, 200));

	TSharedPtrTS<IHTTPResponseCache::FCacheItem> Out;
	Lookup(Cache, URL, 10, 199, Out);
	if (TestTrue(TEXT("Response synthesized"), Out.IsValid() && Out->Response.IsValid()))
	{
		TArray<uint8> Bytes = ReadAll(Out->Response);
		TestEqual(TEXT("Joined adjacent blocks stop at the first gap"), Bytes.Num(), 90);
		TestTrue(TEXT("Joined content is continuous"), BytesAreOffsets(Bytes, 10));
		TestEqual(TEXT("Served range end"), Out->Range.GetEndIncluding(), (int64)99);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraResponseCacheLRUTest, "Media.Electra.Contract.ResponseCache.EvictsLeastRecentlyUsed", ElectraHTTPManagerTests::TestFlags)
bool FElectraResponseCacheLRUTest::RunTest(const FString& Parameters)
{
	TSharedPtrTS<IHTTPResponseCache> Cache = IHTTPResponseCache::Create(1 << 20, 2, nullptr);
	TSharedPtrTS<IHTTPResponseCache::FCacheItem> Out;
	Cache->CacheEntity(MakeCacheItem(TEXT("https://a/1"), 0, 9, 10));
	Cache->CacheEntity(MakeCacheItem(TEXT("https://a/2"), 0, 9, 10));
	// Use entry 1 so that entry 2 becomes the least recently used.
	TestEqual(TEXT("Entry 1 present"), Lookup(Cache, TEXT("https://a/1"), 0, 9, Out), IHTTPResponseCache::EScatterResult::FullHit);
	Cache->CacheEntity(MakeCacheItem(TEXT("https://a/3"), 0, 9, 10));
	TestEqual(TEXT("Recently used entry 1 kept"), Lookup(Cache, TEXT("https://a/1"), 0, 9, Out), IHTTPResponseCache::EScatterResult::FullHit);
	TestEqual(TEXT("Least recently used entry 2 evicted"), Lookup(Cache, TEXT("https://a/2"), 0, 9, Out), IHTTPResponseCache::EScatterResult::Miss);
	TestEqual(TEXT("New entry 3 present"), Lookup(Cache, TEXT("https://a/3"), 0, 9, Out), IHTTPResponseCache::EScatterResult::FullHit);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraResponseCacheCapacityTest, "Media.Electra.Contract.ResponseCache.ByteCapacityAndDisable", ElectraHTTPManagerTests::TestFlags)
bool FElectraResponseCacheCapacityTest::RunTest(const FString& Parameters)
{
	TSharedPtrTS<IHTTPResponseCache> Cache = IHTTPResponseCache::Create(100, 16, nullptr);
	TSharedPtrTS<IHTTPResponseCache::FCacheItem> Out;
	Cache->CacheEntity(MakeCacheItem(TEXT("https://a/1"), 0, 59, 60));
	Cache->CacheEntity(MakeCacheItem(TEXT("https://a/2"), 0, 59, 60));
	TestEqual(TEXT("Older entry evicted to make room"), Lookup(Cache, TEXT("https://a/1"), 0, 59, Out), IHTTPResponseCache::EScatterResult::Miss);
	TestEqual(TEXT("Newer entry present"), Lookup(Cache, TEXT("https://a/2"), 0, 59, Out), IHTTPResponseCache::EScatterResult::FullHit);
	Cache->CacheEntity(MakeCacheItem(TEXT("https://a/big"), 0, 199, 200));
	TestEqual(TEXT("Entry larger than the capacity is not stored"), Lookup(Cache, TEXT("https://a/big"), 0, 199, Out), IHTTPResponseCache::EScatterResult::Miss);

	Cache->CacheEntity(MakeCacheItem(TEXT("https://a/3"), 0, 9, 10));
	Cache->Disable();
	TestEqual(TEXT("Disable drops entries"), Lookup(Cache, TEXT("https://a/3"), 0, 9, Out), IHTTPResponseCache::EScatterResult::Miss);
	Cache->CacheEntity(MakeCacheItem(TEXT("https://a/4"), 0, 9, 10));
	TestEqual(TEXT("A disabled cache stores nothing"), Lookup(Cache, TEXT("https://a/4"), 0, 9, Out), IHTTPResponseCache::EScatterResult::Miss);

	TSharedPtrTS<IHTTPResponseCache> ZeroCache = IHTTPResponseCache::Create(0, 0, nullptr);
	ZeroCache->CacheEntity(MakeCacheItem(TEXT("https://a/5"), 0, 9, 10));
	TestEqual(TEXT("Zero capacity cache stores nothing"), Lookup(ZeroCache, TEXT("https://a/5"), 0, 9, Out), IHTTPResponseCache::EScatterResult::Miss);
	return true;
}

/*********************************************************************************************************************/
// Resource request parameters (timeouts and headers used for playlist, key and segment side requests).

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraResourceRequestJsonTest, "Media.Electra.Contract.SegmentRetry.ResourceRequestJsonParams", ElectraHTTPManagerTests::TestFlags)
bool FElectraResourceRequestJsonTest::RunTest(const FString& Parameters)
{
	TSharedPtrTS<FHTTPResourceRequest> Request = MakeSharedTS<FHTTPResourceRequest>();
	TestTrue(TEXT("Empty JSON is accepted"), Request->SetFromJSON(FString()));
	TestFalse(TEXT("Broken JSON is rejected"), Request->SetFromJSON(TEXT("{\"ctoms\": ")));

	TestTrue(TEXT("Valid JSON is accepted"), Request->SetFromJSON(TEXT("{\"ctoms\": 1500, \"ndtoms\": 2500, \"hdrs\": [\"X-Test: 1\"]}")));
	TestEqual(TEXT("Connection timeout from JSON"), Request->GetConnectionTimeout().GetAsMilliseconds(), (int64)1500);
	TestEqual(TEXT("No-data timeout from JSON"), Request->GetNoDataTimeout().GetAsMilliseconds(), (int64)2500);

	TSharedPtrTS<FHTTPResourceRequest> Fresh = MakeSharedTS<FHTTPResourceRequest>();
	TestFalse(TEXT("No connection timeout unless configured"), Fresh->GetConnectionTimeout().IsValid() && Fresh->GetConnectionTimeout().GetAsMilliseconds() > 0);
	TestFalse(TEXT("A new request has not finished"), Fresh->GetHasFinished());
	TestFalse(TEXT("A new request was not canceled"), Fresh->GetWasCanceled());
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
