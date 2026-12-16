// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "CoreMinimal.h"
#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "ElectraHTTPStream.h"
#include "ParameterDictionary.h"
#include "HAL/PlatformProcess.h"
#include "HAL/PlatformTime.h"
#include "HAL/Runnable.h"
#include "HAL/RunnableThread.h"
#include "HttpManager.h"
#include "HttpModule.h"
#include "IPAddress.h"
#include "Misc/ScopeLock.h"
#include "Sockets.h"
#include "SocketSubsystem.h"
#include <atomic>

namespace ElectraHTTPStreamTests
{
	constexpr EAutomationTestFlags TestFlags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

	/** What the fake server sends back for one request. */
	struct FFakeReply
	{
		FString Head;					// Status line and headers, without the empty line that ends them.
		FString Body;					// Body bytes (ASCII).
		int32 NumBodyBytesToSend = -1;	// -1 sends the whole body.
		float StallSeconds = 0.0f;		// Time to hold the connection open after sending.
	};

	/**
	 * Minimal HTTP/1.1 server on 127.0.0.1 for tests. Handles one connection at a time and always closes the
	 * connection after the reply. The route function maps the request line and headers to a reply.
	 */
	class FFakeHttpServer : public FRunnable
	{
	public:
		using FRoute = TFunction<FFakeReply(const FString& /*Method*/, const FString& /*Path*/)>;

		explicit FFakeHttpServer(FRoute InRoute) : Route(MoveTemp(InRoute)) {}
		virtual ~FFakeHttpServer() { StopServer(); }

		bool Start()
		{
			ISocketSubsystem* SocketSubsystem = ISocketSubsystem::Get(PLATFORM_SOCKETSUBSYSTEM);
			if (!SocketSubsystem)
			{
				return false;
			}
			ListenSocket = SocketSubsystem->CreateSocket(NAME_Stream, TEXT("ElectraFakeHttpServer"), FNetworkProtocolTypes::IPv4);
			if (!ListenSocket)
			{
				return false;
			}
			TSharedRef<FInternetAddr> Addr = SocketSubsystem->CreateInternetAddr(FNetworkProtocolTypes::IPv4);
			bool bIsValid = false;
			Addr->SetIp(TEXT("127.0.0.1"), bIsValid);
			Addr->SetPort(0);
			if (!bIsValid || !ListenSocket->Bind(*Addr) || !ListenSocket->Listen(8))
			{
				return false;
			}
			ListenSocket->SetNonBlocking(true);
			Port = ListenSocket->GetPortNo();
			Thread = FRunnableThread::Create(this, TEXT("ElectraFakeHttpServer"), 64 * 1024);
			return Thread != nullptr && Port > 0;
		}

		void StopServer()
		{
			bStop = true;
			if (Thread)
			{
				Thread->WaitForCompletion();
				delete Thread;
				Thread = nullptr;
			}
			if (ListenSocket)
			{
				ListenSocket->Close();
				ISocketSubsystem::Get(PLATFORM_SOCKETSUBSYSTEM)->DestroySocket(ListenSocket);
				ListenSocket = nullptr;
			}
		}

		FString URL(const FString& InPath) const
		{
			return FString::Printf(TEXT("http://127.0.0.1:%d%s"), Port, *InPath);
		}

		/** Returns all request heads received so far, oldest first. */
		TArray<FString> GetRequests() const
		{
			FScopeLock Lock(&RequestsLock);
			return Requests;
		}

		uint32 Run() override
		{
			while(!bStop)
			{
				bool bPending = false;
				if (ListenSocket->HasPendingConnection(bPending) && bPending)
				{
					if (FSocket* Connection = ListenSocket->Accept(TEXT("ElectraFakeHttpConnection")))
					{
						HandleConnection(Connection);
						Connection->Close();
						ISocketSubsystem::Get(PLATFORM_SOCKETSUBSYSTEM)->DestroySocket(Connection);
					}
				}
				else
				{
					FPlatformProcess::Sleep(0.002f);
				}
			}
			return 0;
		}

	private:
		void HandleConnection(FSocket* InConnection)
		{
			// Read the request head (the tests send no request body).
			TArray<uint8> Received;
			const double ReadEnd = FPlatformTime::Seconds() + 2.0;
			FString Head;
			while(!bStop && FPlatformTime::Seconds() < ReadEnd)
			{
				uint8 Chunk[1024];
				int32 NumRead = 0;
				if (InConnection->Wait(ESocketWaitConditions::WaitForRead, FTimespan::FromMilliseconds(20)) && InConnection->Recv(Chunk, sizeof(Chunk), NumRead) && NumRead > 0)
				{
					Received.Append(Chunk, NumRead);
					FString Text;
					for(uint8 Byte : Received)
					{
						Text.AppendChar((TCHAR)Byte);
					}
					int32 EndPos = Text.Find(TEXT("\r\n\r\n"));
					if (EndPos != INDEX_NONE)
					{
						Head = Text.Left(EndPos);
						break;
					}
				}
			}
			if (Head.IsEmpty())
			{
				return;
			}
			{
				FScopeLock Lock(&RequestsLock);
				Requests.Add(Head);
			}
			FString RequestLine, Rest;
			Head.Split(TEXT("\r\n"), &RequestLine, &Rest);
			TArray<FString> Parts;
			RequestLine.ParseIntoArray(Parts, TEXT(" "));
			FFakeReply Reply = Route(Parts.Num() > 0 ? Parts[0] : FString(), Parts.Num() > 1 ? Parts[1] : FString());

			FString Out = Reply.Head + TEXT("\r\nConnection: close\r\n\r\n");
			Out.Append(Reply.NumBodyBytesToSend >= 0 ? Reply.Body.Left(Reply.NumBodyBytesToSend) : Reply.Body);
			TArray<uint8> Bytes;
			for(TCHAR Char : Out)
			{
				Bytes.Add((uint8)Char);
			}
			int32 Offset = 0;
			while(Offset < Bytes.Num() && !bStop)
			{
				int32 NumSent = 0;
				if (!InConnection->Send(Bytes.GetData() + Offset, Bytes.Num() - Offset, NumSent))
				{
					break;
				}
				Offset += NumSent;
			}
			const double StallEnd = FPlatformTime::Seconds() + Reply.StallSeconds;
			while(!bStop && FPlatformTime::Seconds() < StallEnd)
			{
				FPlatformProcess::Sleep(0.005f);
			}
		}

		FRoute Route;
		FSocket* ListenSocket = nullptr;
		FRunnableThread* Thread = nullptr;
		int32 Port = 0;
		std::atomic<bool> bStop { false };
		mutable FCriticalSection RequestsLock;
		TArray<FString> Requests;
	};

	FFakeReply Reply(const FString& InHead, const FString& InBody = FString())
	{
		FFakeReply R;
		R.Head = InHead;
		R.Body = InBody;
		return R;
	}

	/** Notification state of one request, shared with the worker thread callback. */
	struct FNotifications
	{
		std::atomic<int32> NumHeaders { 0 };
		std::atomic<int64> NumBytesRead { 0 };
		std::atomic<int32> NumCompleted { 0 };
		std::atomic<int64> CompletedParam { -1 };
	};

	struct FRun
	{
		TSharedPtr<IElectraHTTPStream, ESPMode::ThreadSafe> Stream;
		IElectraHTTPStreamRequestPtr Request;
		TSharedPtr<FNotifications, ESPMode::ThreadSafe> Notes = MakeShared<FNotifications, ESPMode::ThreadSafe>();

		bool Create()
		{
			Stream = IElectraHTTPStream::Create(Electra::FParamDict());
			if (!Stream.IsValid())
			{
				return false;
			}
			Request = Stream->CreateRequest();
			TSharedPtr<FNotifications, ESPMode::ThreadSafe> N = Notes;
			Request->NotificationDelegate().BindLambda([N](IElectraHTTPStreamRequestPtr, EElectraHTTPStreamNotificationReason InReason, int64 InParam)
			{
				switch(InReason)
				{
					case EElectraHTTPStreamNotificationReason::ReceivedHeaders: ++N->NumHeaders; break;
					case EElectraHTTPStreamNotificationReason::ReadData: N->NumBytesRead += InParam; break;
					case EElectraHTTPStreamNotificationReason::Completed: N->CompletedParam = InParam; ++N->NumCompleted; break;
					default: break;
				}
			});
			return Request.IsValid();
		}

		/** Waits until the condition holds or the time runs out, ticking the engine HTTP manager meanwhile. */
		bool WaitFor(TFunctionRef<bool()> InCondition, double InSeconds = 3.0)
		{
			const double End = FPlatformTime::Seconds() + InSeconds;
			while(!InCondition())
			{
				if (FPlatformTime::Seconds() > End)
				{
					return false;
				}
				FHttpModule::Get().GetHttpManager().Tick(0.005f);
				FPlatformProcess::Sleep(0.005f);
			}
			return true;
		}

		bool Execute(double InSeconds = 3.0)
		{
			Stream->AddRequest(Request);
			return WaitFor([this]() { return Notes->NumCompleted > 0; }, InSeconds);
		}

		FString Body()
		{
			FString Out;
			const uint8* Data = nullptr;
			int64 Num = 0;
			IElectraHTTPStreamBuffer& Buffer = Request->GetResponse()->GetResponseData();
			Buffer.LockBuffer(Data, Num);
			for(int64 i=0; i<Num; ++i)
			{
				Out.AppendChar((TCHAR)Data[i]);
			}
			Buffer.UnlockBuffer(0);
			return Out;
		}

		void Close()
		{
			if (Stream.IsValid())
			{
				Stream->Close();
				Stream.Reset();
			}
		}
	};

	/** Returns the value of a request header in a raw request head, or an empty string. */
	FString HeaderValue(const FString& InHead, const FString& InName)
	{
		TArray<FString> Lines;
		InHead.ParseIntoArrayLines(Lines);
		for(const FString& Line : Lines)
		{
			FString Name, Value;
			if (Line.Split(TEXT(":"), &Name, &Value) && Name.TrimStartAndEnd().Equals(InName, ESearchCase::IgnoreCase))
			{
				return Value.TrimStartAndEnd();
			}
		}
		return FString();
	}

	const TCHAR* const HelloBody = TEXT("hello world");
}

using namespace ElectraHTTPStreamTests;

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraHTTPStreamGetTest, "Media.Electra.Contract.HTTPStream.GetBodyAndHeaders", ElectraHTTPStreamTests::TestFlags)
bool FElectraHTTPStreamGetTest::RunTest(const FString& Parameters)
{
	FFakeHttpServer Server([](const FString&, const FString&) { return Reply(TEXT("HTTP/1.1 200 OK\r\nContent-Type: video/mp4\r\nContent-Length: 11"), HelloBody); });
	if (!TestTrue(TEXT("Fake server started"), Server.Start()))
	{
		return false;
	}
	FRun Run;
	if (!TestTrue(TEXT("Stream created"), Run.Create()))
	{
		return false;
	}
	Run.Request->SetURL(Server.URL(TEXT("/seg.mp4")));
	TestTrue(TEXT("Request completed"), Run.Execute());
	IElectraHTTPStreamResponsePtr Response = Run.Request->GetResponse();
	TestFalse(TEXT("Not failed"), Run.Request->HasFailed());
	TestEqual(TEXT("Completion parameter is 0 on success"), (int64)Run.Notes->CompletedParam, (int64)0);
	TestTrue(TEXT("Headers notification sent"), Run.Notes->NumHeaders > 0);
	TestEqual(TEXT("ReadData notifications add up to the body size"), (int64)Run.Notes->NumBytesRead, (int64)11);
	TestEqual(TEXT("Status code"), Response->GetHTTPResponseCode(), 200);
	TestEqual(TEXT("Status"), (int32)Response->GetStatus(), (int32)IElectraHTTPStreamResponse::EStatus::Completed);
	TestEqual(TEXT("Body"), Run.Body(), FString(HelloBody));
	TestEqual(TEXT("Content-Type"), Response->GetContentTypeHeader(), FString(TEXT("video/mp4")));
	TestEqual(TEXT("Content-Length"), Response->GetContentLengthHeader(), FString(TEXT("11")));
	TestEqual(TEXT("Length from header"), Response->GetResponseData().GetLengthFromResponseHeader(), (int64)11);
	TestTrue(TEXT("Data has EOS"), Response->GetResponseData().HasAllDataBeenConsumed() == false && Response->GetResponseData().GetEOS());
	TestTrue(TEXT("Effective URL is the request URL"), Response->GetEffectiveURL().EndsWith(TEXT("/seg.mp4")));

	TArray<FString> Requests = Server.GetRequests();
	if (TestEqual(TEXT("One request reached the server"), Requests.Num(), 1))
	{
		TestTrue(TEXT("GET request line"), Requests[0].StartsWith(TEXT("GET /seg.mp4 HTTP/1.1")));
		const FString UserAgent = HeaderValue(Requests[0], TEXT("User-Agent"));
		TestTrue(TEXT("A default user agent is sent"), UserAgent.Contains(TEXT("/")) && !UserAgent.Contains(TEXT("libcurl")));
		TestEqual(TEXT("Compression is off by default"), HeaderValue(Requests[0], TEXT("Accept-Encoding")), FString(TEXT("identity")));
		TestTrue(TEXT("No Range header without a range"), HeaderValue(Requests[0], TEXT("Range")).IsEmpty());
	}
	Run.Close();
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraHTTPStreamRangeTest, "Media.Electra.Contract.HTTPStream.RangeRequest", ElectraHTTPStreamTests::TestFlags)
bool FElectraHTTPStreamRangeTest::RunTest(const FString& Parameters)
{
	FFakeHttpServer Server([](const FString&, const FString& Path)
	{
		if (Path == TEXT("/past"))
		{
			return Reply(TEXT("HTTP/1.1 416 Range Not Satisfiable\r\nContent-Range: bytes */11\r\nContent-Length: 0"));
		}
		return Reply(TEXT("HTTP/1.1 206 Partial Content\r\nContent-Range: bytes 2-5/11\r\nContent-Length: 4"), TEXT("llo "));
	});
	if (!TestTrue(TEXT("Fake server started"), Server.Start()))
	{
		return false;
	}
	FRun Run;
	Run.Create();
	Run.Request->SetURL(Server.URL(TEXT("/seg")));
	Run.Request->SetRange(TEXT("2-5"));
	TestTrue(TEXT("Request completed"), Run.Execute());
	TestEqual(TEXT("206 status"), Run.Request->GetResponse()->GetHTTPResponseCode(), 206);
	TestEqual(TEXT("Ranged body"), Run.Body(), FString(TEXT("llo ")));
	TestEqual(TEXT("Content-Range"), Run.Request->GetResponse()->GetContentRangeHeader(), FString(TEXT("bytes 2-5/11")));
	TArray<FString> Requests = Server.GetRequests();
	TestTrue(TEXT("Range sent with the bytes unit"), Requests.Num() > 0 && HeaderValue(Requests[0], TEXT("Range")) == TEXT("bytes=2-5"));
	Run.Close();

	// A 416 is a valid HTTP response, not a transport failure (header contract of AddRequest()).
	FRun Past;
	Past.Create();
	Past.Request->SetURL(Server.URL(TEXT("/past")));
	Past.Request->SetRange(TEXT("bytes=20-"));
	TestTrue(TEXT("416 request completed"), Past.Execute());
	TestEqual(TEXT("416 status"), Past.Request->GetResponse()->GetHTTPResponseCode(), 416);
	TestFalse(TEXT("416 is not a failure"), Past.Request->HasFailed());
	Requests = Server.GetRequests();
	TestTrue(TEXT("Existing bytes= prefix is not doubled"), Requests.Num() > 1 && HeaderValue(Requests[1], TEXT("Range")) == TEXT("bytes=20-"));
	Past.Close();
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraHTTPStreamErrorStatusTest, "Media.Electra.Contract.HTTPStream.ErrorStatusIsNotFailure", ElectraHTTPStreamTests::TestFlags)
bool FElectraHTTPStreamErrorStatusTest::RunTest(const FString& Parameters)
{
	FFakeHttpServer Server([](const FString&, const FString& Path)
	{
		if (Path == TEXT("/missing"))
		{
			return Reply(TEXT("HTTP/1.1 404 Not Found\r\nContent-Length: 9"), TEXT("not found"));
		}
		return Reply(TEXT("HTTP/1.1 503 Service Unavailable\r\nRetry-After: 1\r\nContent-Length: 0"));
	});
	if (!TestTrue(TEXT("Fake server started"), Server.Start()))
	{
		return false;
	}
	const TCHAR* Paths[] = { TEXT("/missing"), TEXT("/busy") };
	const int32 Codes[] = { 404, 503 };
	for(int32 i=0; i<2; ++i)
	{
		FRun Run;
		Run.Create();
		Run.Request->SetURL(Server.URL(Paths[i]));
		TestTrue(TEXT("Request completed"), Run.Execute());
		TestEqual(TEXT("Status code"), Run.Request->GetResponse()->GetHTTPResponseCode(), Codes[i]);
		TestFalse(TEXT("HTTP error status is not a failure"), Run.Request->HasFailed());
		TestEqual(TEXT("Completion parameter is 0"), (int64)Run.Notes->CompletedParam, (int64)0);
		Run.Close();
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraHTTPStreamRedirectTest, "Media.Electra.Contract.HTTPStream.RelativeRedirect", ElectraHTTPStreamTests::TestFlags)
bool FElectraHTTPStreamRedirectTest::RunTest(const FString& Parameters)
{
	FFakeHttpServer Server([](const FString&, const FString& Path)
	{
		if (Path == TEXT("/start/manifest.m3u8"))
		{
			return Reply(TEXT("HTTP/1.1 302 Found\r\nLocation: ../moved/manifest.m3u8\r\nContent-Length: 0"));
		}
		return Reply(TEXT("HTTP/1.1 200 OK\r\nContent-Length: 7"), TEXT("#EXTM3U"));
	});
	if (!TestTrue(TEXT("Fake server started"), Server.Start()))
	{
		return false;
	}
	FRun Run;
	Run.Create();
	Run.Request->SetURL(Server.URL(TEXT("/start/manifest.m3u8")));
	TestTrue(TEXT("Request completed"), Run.Execute());
	TestEqual(TEXT("Final status"), Run.Request->GetResponse()->GetHTTPResponseCode(), 200);
	TestEqual(TEXT("Body of the redirect target"), Run.Body(), FString(TEXT("#EXTM3U")));
	TestEqual(TEXT("Effective URL is the resolved redirect target"), Run.Request->GetResponse()->GetEffectiveURL(), Server.URL(TEXT("/moved/manifest.m3u8")));
	TestEqual(TEXT("Two requests reached the server"), Server.GetRequests().Num(), 2);
	Run.Close();
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraHTTPStreamChunkedTest, "Media.Electra.Contract.HTTPStream.ChunkedBody", ElectraHTTPStreamTests::TestFlags)
bool FElectraHTTPStreamChunkedTest::RunTest(const FString& Parameters)
{
	FFakeHttpServer Server([](const FString&, const FString&)
	{
		return Reply(TEXT("HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked"), TEXT("5\r\nhello\r\n6\r\n world\r\n0\r\n\r\n"));
	});
	if (!TestTrue(TEXT("Fake server started"), Server.Start()))
	{
		return false;
	}
	FRun Run;
	Run.Create();
	Run.Request->SetURL(Server.URL(TEXT("/live.ts")));
	TestTrue(TEXT("Request completed"), Run.Execute());
	TestFalse(TEXT("Not failed"), Run.Request->HasFailed());
	TestEqual(TEXT("Chunks are joined"), Run.Body(), FString(HelloBody));
	TestEqual(TEXT("Transfer-Encoding header"), Run.Request->GetResponse()->GetTransferEncodingHeader(), FString(TEXT("chunked")));
	TestEqual(TEXT("No length from header for chunked data"), Run.Request->GetResponse()->GetResponseData().GetLengthFromResponseHeader(), (int64)-1);
	Run.Close();
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraHTTPStreamHeadTest, "Media.Electra.Contract.HTTPStream.HeadRequest", ElectraHTTPStreamTests::TestFlags)
bool FElectraHTTPStreamHeadTest::RunTest(const FString& Parameters)
{
	FFakeHttpServer Server([](const FString&, const FString&) { return Reply(TEXT("HTTP/1.1 200 OK\r\nContent-Length: 5000\r\nAccept-Ranges: bytes")); });
	if (!TestTrue(TEXT("Fake server started"), Server.Start()))
	{
		return false;
	}
	FRun Run;
	Run.Create();
	Run.Request->SetVerb(TEXT("HEAD"));
	Run.Request->SetURL(Server.URL(TEXT("/media.mp4")));
	TestTrue(TEXT("Request completed"), Run.Execute());
	TestFalse(TEXT("Not failed"), Run.Request->HasFailed());
	TestEqual(TEXT("Status code"), Run.Request->GetResponse()->GetHTTPResponseCode(), 200);
	TestEqual(TEXT("Content-Length of the resource"), Run.Request->GetResponse()->GetContentLengthHeader(), FString(TEXT("5000")));
	TestEqual(TEXT("Accept-Ranges"), Run.Request->GetResponse()->GetAcceptRangesHeader(), FString(TEXT("bytes")));
	TestEqual(TEXT("No body for HEAD"), Run.Body().Len(), 0);
	TestEqual(TEXT("HEAD does not preset a length"), Run.Request->GetResponse()->GetResponseData().GetLengthFromResponseHeader(), (int64)-1);
	TArray<FString> Requests = Server.GetRequests();
	TestTrue(TEXT("HEAD request line"), Requests.Num() > 0 && Requests[0].StartsWith(TEXT("HEAD /media.mp4")));
	Run.Close();

	// Unsupported verbs fail before anything is sent.
	FRun Bad;
	Bad.Create();
	Bad.Request->SetVerb(TEXT("DELETE"));
	Bad.Request->SetURL(Server.URL(TEXT("/media.mp4")));
	AddExpectedError(TEXT("Unsupported verb"), EAutomationExpectedErrorFlags::Contains, 1);
	TestTrue(TEXT("Bad verb request completed"), Bad.Execute());
	TestTrue(TEXT("Bad verb fails"), Bad.Request->HasFailed());
	TestEqual(TEXT("Completion parameter is 1 on failure"), (int64)Bad.Notes->CompletedParam, (int64)1);
	TestEqual(TEXT("Nothing more reached the server"), Server.GetRequests().Num(), 1);
	Bad.Close();
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraHTTPStreamHeadersTest, "Media.Electra.Contract.HTTPStream.RequestHeaderReplaceAndAppend", ElectraHTTPStreamTests::TestFlags)
bool FElectraHTTPStreamHeadersTest::RunTest(const FString& Parameters)
{
	FFakeHttpServer Server([](const FString&, const FString&) { return Reply(TEXT("HTTP/1.1 204 No Content")); });
	if (!TestTrue(TEXT("Fake server started"), Server.Start()))
	{
		return false;
	}
	FRun Run;
	Run.Create();
	Run.Request->SetURL(Server.URL(TEXT("/beacon")));
	Run.Request->SetUserAgent(TEXT("ElectraTest/1.0"));
	// ElectraHTTPStream.h, AddHeader(): an existing header is replaced with the new value unless bAppendIfExists is true.
	Run.Request->AddHeader(TEXT("X-Replace"), TEXT("one"), false);
	Run.Request->AddHeader(TEXT("X-Replace"), TEXT("two"), false);
	Run.Request->AddHeader(TEXT("X-Append"), TEXT("a"), true);
	Run.Request->AddHeader(TEXT("X-Append"), TEXT("b"), true);
	Run.Request->AddHeader(TEXT("X-Removed"), TEXT("gone"), false);
	Run.Request->AddHeader(TEXT("X-Removed"), FString(), false);
	TestTrue(TEXT("Request completed"), Run.Execute());
	TestEqual(TEXT("204 status"), Run.Request->GetResponse()->GetHTTPResponseCode(), 204);
	TArray<FString> Requests = Server.GetRequests();
	if (TestEqual(TEXT("One request"), Requests.Num(), 1))
	{
		TestEqual(TEXT("Custom user agent"), HeaderValue(Requests[0], TEXT("User-Agent")), FString(TEXT("ElectraTest/1.0")));
		TestEqual(TEXT("Appended header"), HeaderValue(Requests[0], TEXT("X-Append")), FString(TEXT("a, b")));
		TestTrue(TEXT("Header removed by an empty value"), HeaderValue(Requests[0], TEXT("X-Removed")).IsEmpty());
		TestEqual(TEXT("Replaced header holds only the new value"), HeaderValue(Requests[0], TEXT("X-Replace")), FString(TEXT("two")));
	}
	Run.Close();
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraHTTPStreamEarlyCloseTest, "Media.Electra.Contract.HTTPStream.EarlyCloseIsFailure", ElectraHTTPStreamTests::TestFlags)
bool FElectraHTTPStreamEarlyCloseTest::RunTest(const FString& Parameters)
{
	FFakeHttpServer Server([](const FString&, const FString&)
	{
		FFakeReply R = Reply(TEXT("HTTP/1.1 200 OK\r\nContent-Length: 100"), FString::ChrN(100, TCHAR('x')));
		R.NumBodyBytesToSend = 10;
		return R;
	});
	if (!TestTrue(TEXT("Fake server started"), Server.Start()))
	{
		return false;
	}
	AddExpectedError(TEXT("Failed"), EAutomationExpectedErrorFlags::Contains, 0);
	FRun Run;
	Run.Create();
	Run.Request->SetURL(Server.URL(TEXT("/short")));
	TestTrue(TEXT("Request completed"), Run.Execute());
	TestTrue(TEXT("A body shorter than Content-Length is a failure"), Run.Request->HasFailed());
	TestEqual(TEXT("Completion parameter is 1"), (int64)Run.Notes->CompletedParam, (int64)1);
	TestEqual(TEXT("Status"), (int32)Run.Request->GetResponse()->GetStatus(), (int32)IElectraHTTPStreamResponse::EStatus::Failed);
	TestFalse(TEXT("Error message set"), Run.Request->GetErrorMessage().IsEmpty());
	TestTrue(TEXT("Received bytes are kept"), Run.Body().Len() <= 10);
	Run.Close();
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraHTTPStreamRefusedTest, "Media.Electra.Contract.HTTPStream.ConnectionRefusedIsFailure", ElectraHTTPStreamTests::TestFlags)
bool FElectraHTTPStreamRefusedTest::RunTest(const FString& Parameters)
{
	// Get a free port, then close it so that nothing listens there.
	FString URL;
	{
		FFakeHttpServer Server([](const FString&, const FString&) { return Reply(TEXT("HTTP/1.1 200 OK")); });
		if (!TestTrue(TEXT("Fake server started"), Server.Start()))
		{
			return false;
		}
		URL = Server.URL(TEXT("/nothing"));
	}
	AddExpectedError(TEXT("Fail"), EAutomationExpectedErrorFlags::Contains, 0);
	FRun Run;
	Run.Create();
	Run.Request->SetURL(URL);
	TestTrue(TEXT("Request completed"), Run.Execute());
	TestTrue(TEXT("Refused connection is a failure"), Run.Request->HasFailed());
	TestEqual(TEXT("Completion parameter is 1"), (int64)Run.Notes->CompletedParam, (int64)1);
	TestTrue(TEXT("No valid HTTP status"), Run.Request->GetResponse()->GetHTTPResponseCode() <= 0);
	Run.Close();

	// A URL that cannot be parsed fails without a network attempt.
	FRun Bad;
	Bad.Create();
	Bad.Request->SetURL(TEXT("http://[::1"));
	TestTrue(TEXT("Bad URL request completed"), Bad.Execute());
	TestTrue(TEXT("Bad URL fails"), Bad.Request->HasFailed());
	Bad.Close();
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraHTTPStreamCancelTest, "Media.Electra.Contract.HTTPStream.CancelDuringTransfer", ElectraHTTPStreamTests::TestFlags)
bool FElectraHTTPStreamCancelTest::RunTest(const FString& Parameters)
{
	FFakeHttpServer Server([](const FString&, const FString&)
	{
		FFakeReply R = Reply(TEXT("HTTP/1.1 200 OK\r\nContent-Length: 1000"), FString::ChrN(1000, TCHAR('y')));
		R.NumBodyBytesToSend = 100;
		R.StallSeconds = 3.0f;
		return R;
	});
	if (!TestTrue(TEXT("Fake server started"), Server.Start()))
	{
		return false;
	}
	FRun Run;
	Run.Create();
	Run.Request->SetURL(Server.URL(TEXT("/stall")));
	Run.Stream->AddRequest(Run.Request);
	TestTrue(TEXT("First bytes arrive"), Run.WaitFor([&Run]() { return Run.Notes->NumBytesRead > 0; }, 2.0));
	TestEqual(TEXT("Transfer is still running"), (int32)Run.Request->GetResponse()->GetStatus(), (int32)IElectraHTTPStreamResponse::EStatus::Running);
	const double CancelTime = FPlatformTime::Seconds();
	Run.Request->Cancel();
	TestTrue(TEXT("Canceled request finishes quickly"), Run.WaitFor([&Run]() { return Run.Request->GetResponse()->GetStatus() == IElectraHTTPStreamResponse::EStatus::Canceled; }, 1.0));
	TestTrue(TEXT("Cancel takes less than one second"), FPlatformTime::Seconds() - CancelTime < 1.0);
	TestEqual(TEXT("No completion notification after Cancel()"), (int32)Run.Notes->NumCompleted, 0);
	TestFalse(TEXT("Cancel is not a failure"), Run.Request->HasFailed());
	Run.Close();
	Server.StopServer();
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
