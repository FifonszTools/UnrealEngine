// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "ElectraSessionTestSupport.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "HAL/PlatformProcess.h"
#include "HAL/PlatformTime.h"
#include "HAL/RunnableThread.h"
#include "IMediaAudioSample.h"
#include "IMediaSamples.h"
#include "IMediaTracks.h"
#include "IPAddress.h"
#include "Misc/ScopeLock.h"
#include "Sockets.h"
#include "SocketSubsystem.h"

namespace ElectraSessionTests
{
	// ---------------------------------------------------------------------------------------------
	// Loopback server
	// ---------------------------------------------------------------------------------------------

	/** Thread that serves one accepted connection. */
	class FLoopbackServer::FConnection : public FRunnable
	{
	public:
		FConnection(FLoopbackServer* InOwner, FSocket* InSocket) : Owner(InOwner), Socket(InSocket) {}
		virtual uint32 Run() override
		{
			Owner->HandleConnection(Socket);
			bFinished = true;
			return 0;
		}
		FLoopbackServer* Owner = nullptr;
		FSocket* Socket = nullptr;
		FRunnableThread* Thread = nullptr;
		std::atomic<bool> bFinished { false };
	};

	FLoopbackServer::~FLoopbackServer()
	{
		StopServer();
	}

	bool FLoopbackServer::Start()
	{
		ISocketSubsystem* SocketSubsystem = ISocketSubsystem::Get(PLATFORM_SOCKETSUBSYSTEM);
		if (!SocketSubsystem)
		{
			return false;
		}
		ListenSocket = SocketSubsystem->CreateSocket(NAME_Stream, TEXT("ElectraSessionTestServer"), FNetworkProtocolTypes::IPv4);
		if (!ListenSocket)
		{
			return false;
		}
		TSharedRef<FInternetAddr> Addr = SocketSubsystem->CreateInternetAddr(FNetworkProtocolTypes::IPv4);
		bool bIsValid = false;
		Addr->SetIp(TEXT("127.0.0.1"), bIsValid);
		Addr->SetPort(0);
		if (!bIsValid || !ListenSocket->Bind(*Addr) || !ListenSocket->Listen(32))
		{
			return false;
		}
		ListenSocket->SetNonBlocking(true);
		Port = ListenSocket->GetPortNo();
		AcceptThread = FRunnableThread::Create(this, TEXT("ElectraSessionTestServer"), 64 * 1024);
		return AcceptThread != nullptr && Port > 0;
	}

	void FLoopbackServer::StopServer()
	{
		bStopRequested = true;
		if (AcceptThread)
		{
			AcceptThread->WaitForCompletion();
			delete AcceptThread;
			AcceptThread = nullptr;
		}
		// The accept thread has ended, so no new connections can be added.
		for(FConnection* Connection : Connections)
		{
			Connection->Thread->WaitForCompletion();
			delete Connection->Thread;
			delete Connection;
		}
		Connections.Empty();
		if (ListenSocket)
		{
			ListenSocket->Close();
			ISocketSubsystem::Get(PLATFORM_SOCKETSUBSYSTEM)->DestroySocket(ListenSocket);
			ListenSocket = nullptr;
		}
	}

	FString FLoopbackServer::URL(const FString& InPath) const
	{
		return FString::Printf(TEXT("http://127.0.0.1:%d%s"), Port, *InPath);
	}

	void FLoopbackServer::SetRoute(const FString& InPath, const FRoute& InRoute)
	{
		FScopeLock ScopeLock(&Lock);
		Routes.Add(InPath, InRoute);
	}

	void FLoopbackServer::SetRoute(const FString& InPath, const FString& InContentType, const TArray<uint8>& InBody, double InDelaySeconds)
	{
		FRoute Route;
		Route.ContentType = InContentType;
		Route.Body = InBody;
		Route.DelaySeconds = InDelaySeconds;
		SetRoute(InPath, Route);
	}

	void FLoopbackServer::SetRoute(const FString& InPath, const FString& InContentType, const FString& InText, double InDelaySeconds)
	{
		FTCHARToUTF8 Utf8(*InText);
		TArray<uint8> Body((const uint8*)Utf8.Get(), Utf8.Length());
		SetRoute(InPath, InContentType, Body, InDelaySeconds);
	}

	TArray<FString> FLoopbackServer::GetRequestedPaths() const
	{
		FScopeLock ScopeLock(&Lock);
		return RequestedPaths;
	}

	int32 FLoopbackServer::CountRequests(const FString& InPathSubstring) const
	{
		FScopeLock ScopeLock(&Lock);
		int32 Count = 0;
		for(const FString& Path : RequestedPaths)
		{
			Count += Path.Contains(InPathSubstring) ? 1 : 0;
		}
		return Count;
	}

	uint32 FLoopbackServer::Run()
	{
		while(!bStopRequested)
		{
			bool bPending = false;
			if (ListenSocket->HasPendingConnection(bPending) && bPending)
			{
				if (FSocket* Accepted = ListenSocket->Accept(TEXT("ElectraSessionTestConnection")))
				{
					FConnection* Connection = new FConnection(this, Accepted);
					Connection->Thread = FRunnableThread::Create(Connection, TEXT("ElectraSessionTestConnection"), 64 * 1024);
					if (Connection->Thread)
					{
						FScopeLock ScopeLock(&Lock);
						Connections.Add(Connection);
					}
					else
					{
						Accepted->Close();
						ISocketSubsystem::Get(PLATFORM_SOCKETSUBSYSTEM)->DestroySocket(Accepted);
						delete Connection;
					}
				}
			}
			else
			{
				FPlatformProcess::Sleep(0.001f);
			}
		}
		return 0;
	}

	void FLoopbackServer::HandleConnection(FSocket* InSocket)
	{
		// Read the request head. Requests from the player carry no body.
		TArray<uint8> Received;
		FString Head;
		const double ReadEnd = FPlatformTime::Seconds() + 3.0;
		while(!bStopRequested && FPlatformTime::Seconds() < ReadEnd)
		{
			uint8 Chunk[2048];
			int32 NumRead = 0;
			if (InSocket->Wait(ESocketWaitConditions::WaitForRead, FTimespan::FromMilliseconds(10)) && InSocket->Recv(Chunk, sizeof(Chunk), NumRead) && NumRead > 0)
			{
				Received.Append(Chunk, NumRead);
				const FString Text = FString::ConstructFromPtrSize((const ANSICHAR*)Received.GetData(), Received.Num());
				const int32 EndPos = Text.Find(TEXT("\r\n\r\n"));
				if (EndPos != INDEX_NONE)
				{
					Head = Text.Left(EndPos);
					break;
				}
			}
		}

		if (!Head.IsEmpty())
		{
			TArray<FString> Lines;
			Head.ParseIntoArray(Lines, TEXT("\r\n"));
			TArray<FString> Parts;
			Lines[0].ParseIntoArray(Parts, TEXT(" "));
			const FString Method = Parts.Num() > 0 ? Parts[0] : FString();
			FString Path = Parts.Num() > 1 ? Parts[1] : FString();
			int32 QueryPos = INDEX_NONE;
			if (Path.FindChar(TEXT('?'), QueryPos))
			{
				Path.LeftInline(QueryPos);
			}
			int64 RangeStart = -1;
			int64 RangeEnd = -1;
			for(int32 i=1; i<Lines.Num(); ++i)
			{
				if (Lines[i].StartsWith(TEXT("Range:"), ESearchCase::IgnoreCase))
				{
					FString Spec = Lines[i].Mid(6).TrimStartAndEnd();
					if (Spec.RemoveFromStart(TEXT("bytes="), ESearchCase::IgnoreCase))
					{
						FString First, Last;
						if (Spec.Split(TEXT("-"), &First, &Last))
						{
							RangeStart = First.IsEmpty() ? -1 : FCString::Atoi64(*First);
							RangeEnd = Last.IsEmpty() ? -1 : FCString::Atoi64(*Last);
						}
					}
				}
			}

			FRoute Route;
			bool bFound = false;
			{
				FScopeLock ScopeLock(&Lock);
				RequestedPaths.Add(Method == TEXT("HEAD") ? FString(TEXT("HEAD ")) + Path : Path);
				if (const FRoute* Found = Routes.Find(Path))
				{
					Route = *Found;
					bFound = true;
				}
			}

			const double DelayEnd = FPlatformTime::Seconds() + (bFound ? Route.DelaySeconds : 0.0);
			while(!bStopRequested && FPlatformTime::Seconds() < DelayEnd)
			{
				FPlatformProcess::Sleep(0.002f);
			}

			FString ResponseHead;
			int64 BodyStart = 0;
			int64 BodyLength = 0;
			if (!bFound)
			{
				ResponseHead = TEXT("HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\n");
			}
			else if (Route.Status != 200)
			{
				ResponseHead = FString::Printf(TEXT("HTTP/1.1 %d Error\r\nContent-Length: 0\r\n"), Route.Status);
			}
			else
			{
				const int64 Size = Route.Body.Num();
				if (RangeStart >= 0)
				{
					const int64 Last = (RangeEnd < 0 || RangeEnd >= Size) ? Size - 1 : RangeEnd;
					if (RangeStart >= Size || Last < RangeStart)
					{
						ResponseHead = FString::Printf(TEXT("HTTP/1.1 416 Range Not Satisfiable\r\nContent-Range: bytes */%lld\r\nContent-Length: 0\r\n"), Size);
					}
					else
					{
						BodyStart = RangeStart;
						BodyLength = Last - RangeStart + 1;
						ResponseHead = FString::Printf(TEXT("HTTP/1.1 206 Partial Content\r\nContent-Type: %s\r\nContent-Range: bytes %lld-%lld/%lld\r\nContent-Length: %lld\r\nAccept-Ranges: bytes\r\n"), *Route.ContentType, RangeStart, Last, Size, BodyLength);
					}
				}
				else
				{
					BodyLength = Size;
					ResponseHead = FString::Printf(TEXT("HTTP/1.1 200 OK\r\nContent-Type: %s\r\nContent-Length: %lld\r\nAccept-Ranges: bytes\r\n"), *Route.ContentType, Size);
				}
			}
			ResponseHead += TEXT("Connection: close\r\n\r\n");
			if (Method == TEXT("HEAD"))
			{
				BodyLength = 0;
			}

			TArray<uint8> Bytes;
			FTCHARToUTF8 HeadUtf8(*ResponseHead);
			Bytes.Append((const uint8*)HeadUtf8.Get(), HeadUtf8.Length());
			if (BodyLength > 0)
			{
				Bytes.Append(Route.Body.GetData() + BodyStart, (int32)BodyLength);
			}
			int32 Offset = 0;
			const double SendEnd = FPlatformTime::Seconds() + 5.0;
			while(Offset < Bytes.Num() && !bStopRequested && FPlatformTime::Seconds() < SendEnd)
			{
				int32 NumSent = 0;
				if (!InSocket->Send(Bytes.GetData() + Offset, Bytes.Num() - Offset, NumSent))
				{
					if (InSocket->GetConnectionState() != SCS_Connected)
					{
						break;
					}
					FPlatformProcess::Sleep(0.001f);
					continue;
				}
				Offset += NumSent;
			}
			// Give the client a moment to read the response before the close.
			const double LingerEnd = FPlatformTime::Seconds() + 0.05;
			while(!bStopRequested && FPlatformTime::Seconds() < LingerEnd)
			{
				uint8 Discard[256];
				int32 NumRead = 0;
				if (!InSocket->Wait(ESocketWaitConditions::WaitForRead, FTimespan::FromMilliseconds(5)))
				{
					continue;
				}
				if (!InSocket->Recv(Discard, sizeof(Discard), NumRead) || NumRead == 0)
				{
					break;
				}
			}
		}
		InSocket->Close();
		ISocketSubsystem::Get(PLATFORM_SOCKETSUBSYSTEM)->DestroySocket(InSocket);
	}

	// ---------------------------------------------------------------------------------------------
	// Content
	// ---------------------------------------------------------------------------------------------

	namespace Content
	{
		/** Writes big-endian ISO BMFF boxes. */
		class FBoxWriter
		{
		public:
			TArray<uint8> Data;

			void U8(uint32 InValue) { Data.Add((uint8)(InValue & 0xffU)); }
			void U16(uint32 InValue) { U8(InValue >> 8); U8(InValue); }
			void U24(uint32 InValue) { U8(InValue >> 16); U8(InValue >> 8); U8(InValue); }
			void U32(uint32 InValue) { U16(InValue >> 16); U16(InValue); }
			void U64(uint64 InValue) { U32((uint32)(InValue >> 32)); U32((uint32)(InValue & 0xffffffffULL)); }
			void Zeros(int32 InNum) { Data.AddZeroed(InNum); }
			void Type(const char* InFourCC) { for(int32 i=0; i<4; ++i) { U8((uint8)InFourCC[i]); } }
			void Append(const TArray<uint8>& InBytes) { Data.Append(InBytes); }
			void Begin(const char* InFourCC)
			{
				Stack.Push(Data.Num());
				U32(0);
				Type(InFourCC);
			}
			void BeginFull(const char* InFourCC, uint32 InVersion, uint32 InFlags)
			{
				Begin(InFourCC);
				U8(InVersion);
				U24(InFlags);
			}
			void End()
			{
				const int32 Start = Stack.Pop();
				Patch32(Start, (uint32)(Data.Num() - Start));
			}
			void Patch32(int32 InPos, uint32 InValue)
			{
				Data[InPos + 0] = (uint8)(InValue >> 24);
				Data[InPos + 1] = (uint8)((InValue >> 16) & 0xffU);
				Data[InPos + 2] = (uint8)((InValue >> 8) & 0xffU);
				Data[InPos + 3] = (uint8)(InValue & 0xffU);
			}
			void Matrix()
			{
				U32(0x00010000); U32(0); U32(0);
				U32(0); U32(0x00010000); U32(0);
				U32(0); U32(0); U32(0x40000000);
			}
		private:
			TArray<int32> Stack;
		};

		double SegmentSeconds()
		{
			return (double)(FramesPerSegment * SamplesPerFrame) / (double)SampleRate;
		}

		TArray<uint8> MakeMP3Frames(int32 InNumFrames)
		{
			// MPEG-1 Layer III, no CRC, 128 kbit/s, 48 kHz, no padding, mono. All side info and main data are zero,
			// which decodes to silence.
			TArray<uint8> Out;
			Out.AddZeroed(InNumFrames * FrameBytes);
			for(int32 i=0; i<InNumFrames; ++i)
			{
				uint8* Frame = Out.GetData() + i * FrameBytes;
				Frame[0] = 0xff;
				Frame[1] = 0xfb;
				Frame[2] = 0x94;
				Frame[3] = 0xc0;
			}
			return Out;
		}

		static void WriteMP4ASampleEntry(FBoxWriter& W)
		{
			W.Begin("mp4a");
				W.Zeros(6);
				W.U16(1);				// data_reference_index
				W.Zeros(8);
				W.U16(1);				// channelcount
				W.U16(16);				// samplesize
				W.U16(0);
				W.U16(0);
				W.U32((uint32)SampleRate << 16);
				W.BeginFull("esds", 0, 0);
					// ES_Descriptor
					W.U8(0x03); W.U8(3 + 15 + 3);
					W.U16(1);			// ES_ID
					W.U8(0);			// flags
					// DecoderConfigDescriptor, object type 0x6B (ISO/IEC 11172-3 audio), no decoder specific info
					W.U8(0x04); W.U8(13);
					W.U8(0x6b);
					W.U8((0x05 << 2) | 1);
					W.U24(0);
					W.U32(128000);
					W.U32(128000);
					// SLConfigDescriptor
					W.U8(0x06); W.U8(1); W.U8(0x02);
				W.End();
			W.End();
		}

		static uint32 PackLanguage(const char* InLanguage3)
		{
			return (((uint32)(InLanguage3[0] - 0x60) & 31U) << 10) | (((uint32)(InLanguage3[1] - 0x60) & 31U) << 5) | ((uint32)(InLanguage3[2] - 0x60) & 31U);
		}

		/** Writes a moov box. With InNumFrames > 0 the sample tables describe one chunk at InChunkOffset (patched later). */
		static int32 WriteMoov(FBoxWriter& W, const char* InLanguage3, int32 InNumFrames)
		{
			const uint32 MediaDuration = (uint32)(InNumFrames * SamplesPerFrame);
			const uint32 MovieDuration = (uint32)(((uint64)MediaDuration * 1000U) / (uint64)SampleRate);
			int32 ChunkOffsetPos = -1;
			W.Begin("moov");
				W.BeginFull("mvhd", 0, 0);
					W.U32(0); W.U32(0);
					W.U32(1000);
					W.U32(MovieDuration);
					W.U32(0x00010000);
					W.U16(0x0100);
					W.Zeros(10);
					W.Matrix();
					W.Zeros(24);
					W.U32(2);
				W.End();
				W.Begin("trak");
					W.BeginFull("tkhd", 0, 7);
						W.U32(0); W.U32(0);
						W.U32(1);
						W.U32(0);
						W.U32(MovieDuration);
						W.Zeros(8);
						W.U16(0); W.U16(1);
						W.U16(0x0100); W.U16(0);
						W.Matrix();
						W.U32(0); W.U32(0);
					W.End();
					W.Begin("mdia");
						W.BeginFull("mdhd", 0, 0);
							W.U32(0); W.U32(0);
							W.U32((uint32)SampleRate);
							W.U32(MediaDuration);
							W.U16(PackLanguage(InLanguage3));
							W.U16(0);
						W.End();
						W.BeginFull("hdlr", 0, 0);
							W.U32(0);
							W.Type("soun");
							W.Zeros(12);
							W.Type("Soun"); W.U8(0);
						W.End();
						W.Begin("minf");
							W.BeginFull("smhd", 0, 0);
								W.U32(0);
							W.End();
							W.Begin("dinf");
								W.BeginFull("dref", 0, 0);
									W.U32(1);
									W.BeginFull("url ", 0, 1);
									W.End();
								W.End();
							W.End();
							W.Begin("stbl");
								W.BeginFull("stsd", 0, 0);
									W.U32(1);
									WriteMP4ASampleEntry(W);
								W.End();
								W.BeginFull("stts", 0, 0);
									if (InNumFrames > 0)
									{
										W.U32(1); W.U32((uint32)InNumFrames); W.U32((uint32)SamplesPerFrame);
									}
									else
									{
										W.U32(0);
									}
								W.End();
								W.BeginFull("stsc", 0, 0);
									if (InNumFrames > 0)
									{
										W.U32(1); W.U32(1); W.U32((uint32)InNumFrames); W.U32(1);
									}
									else
									{
										W.U32(0);
									}
								W.End();
								W.BeginFull("stsz", 0, 0);
									W.U32(InNumFrames > 0 ? (uint32)FrameBytes : 0U);
									W.U32((uint32)InNumFrames);
								W.End();
								W.BeginFull("stco", 0, 0);
									if (InNumFrames > 0)
									{
										W.U32(1);
										ChunkOffsetPos = W.Data.Num();
										W.U32(0);
									}
									else
									{
										W.U32(0);
									}
								W.End();
							W.End();
						W.End();
					W.End();
				W.End();
				if (InNumFrames == 0)
				{
					W.Begin("mvex");
						W.BeginFull("trex", 0, 0);
							W.U32(1); W.U32(1); W.U32((uint32)SamplesPerFrame); W.U32(0); W.U32(0);
						W.End();
					W.End();
				}
			W.End();
			return ChunkOffsetPos;
		}

		TArray<uint8> MakeInitSegment(const char* InLanguage3)
		{
			FBoxWriter W;
			W.Begin("ftyp");
				W.Type("iso6"); W.U32(0); W.Type("iso6"); W.Type("mp41"); W.Type("dash");
			W.End();
			WriteMoov(W, InLanguage3, 0);
			return MoveTemp(W.Data);
		}

		TArray<uint8> MakeMediaSegment(int32 InSegmentIndex)
		{
			FBoxWriter W;
			W.Begin("moof");
				W.BeginFull("mfhd", 0, 0);
					W.U32((uint32)(InSegmentIndex + 1));
				W.End();
				W.Begin("traf");
					W.BeginFull("tfhd", 0, 0x020000);
						W.U32(1);
					W.End();
					W.BeginFull("tfdt", 1, 0);
						W.U64((uint64)InSegmentIndex * (uint64)(FramesPerSegment * SamplesPerFrame));
					W.End();
					W.BeginFull("trun", 0, 0x000301);
						W.U32((uint32)FramesPerSegment);
						const int32 DataOffsetPos = W.Data.Num();
						W.U32(0);
						for(int32 i=0; i<FramesPerSegment; ++i)
						{
							W.U32((uint32)SamplesPerFrame);
							W.U32((uint32)FrameBytes);
						}
				W.End();
				W.End();
			W.End();
			// The data offset is relative to the start of the moof and points past the mdat header.
			W.Patch32(DataOffsetPos, (uint32)(W.Data.Num() + 8));
			W.Begin("mdat");
				W.Append(MakeMP3Frames(FramesPerSegment));
			W.End();
			return MoveTemp(W.Data);
		}

		TArray<uint8> MakeProgressiveMP4(int32 InNumFrames)
		{
			FBoxWriter W;
			W.Begin("ftyp");
				W.Type("isom"); W.U32(0x200); W.Type("isom"); W.Type("mp41");
			W.End();
			const int32 ChunkOffsetPos = WriteMoov(W, "und", InNumFrames);
			W.Patch32(ChunkOffsetPos, (uint32)(W.Data.Num() + 8));
			W.Begin("mdat");
				W.Append(MakeMP3Frames(InNumFrames));
			W.End();
			return MoveTemp(W.Data);
		}

		TArray<uint8> MakeFtypOnly()
		{
			FBoxWriter W;
			W.Begin("ftyp");
				W.Type("isom"); W.U32(0x200); W.Type("isom"); W.Type("mp41");
			W.End();
			W.Begin("free");
				W.Zeros(64);
			W.End();
			return MoveTemp(W.Data);
		}

		FString MakeHLSMediaPlaylist(int32 InNumSegments, const FString& InPrefix)
		{
			FString Out = TEXT("#EXTM3U\n#EXT-X-VERSION:7\n#EXT-X-TARGETDURATION:2\n#EXT-X-PLAYLIST-TYPE:VOD\n#EXT-X-MEDIA-SEQUENCE:0\n");
			Out += FString::Printf(TEXT("#EXT-X-MAP:URI=\"%sinit.mp4\"\n"), *InPrefix);
			for(int32 i=0; i<InNumSegments; ++i)
			{
				Out += FString::Printf(TEXT("#EXTINF:%.3f,\n%sseg%d.m4s\n"), SegmentSeconds(), *InPrefix, i + 1);
			}
			Out += TEXT("#EXT-X-ENDLIST\n");
			return Out;
		}

		FString MakeDASHManifest(int32 InNumSegments, const TArray<FString>& InLanguages)
		{
			const double Duration = SegmentSeconds() * InNumSegments;
			FString Out = FString::Printf(TEXT("<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n")
				TEXT("<MPD xmlns=\"urn:mpeg:dash:schema:mpd:2011\" profiles=\"urn:mpeg:dash:profile:isoff-live:2011\" type=\"static\" mediaPresentationDuration=\"PT%.3fS\" minBufferTime=\"PT1S\">\n")
				TEXT(" <Period id=\"p0\" start=\"PT0S\">\n"), Duration);
			for(int32 i=0; i<InLanguages.Num(); ++i)
			{
				const FString& Lang = InLanguages[i];
				Out += FString::Printf(TEXT("  <AdaptationSet id=\"%d\" contentType=\"audio\" mimeType=\"audio/mp4\" codecs=\"mp4a.6B\" lang=\"%s\" segmentAlignment=\"true\">\n")
					TEXT("   <Role schemeIdUri=\"urn:mpeg:dash:role:2011\" value=\"%s\"/>\n")
					TEXT("   <Representation id=\"%s\" bandwidth=\"128000\" audioSamplingRate=\"48000\">\n")
					TEXT("    <AudioChannelConfiguration schemeIdUri=\"urn:mpeg:dash:23003:3:audio_channel_configuration:2011\" value=\"1\"/>\n")
					TEXT("    <SegmentTemplate timescale=\"48000\" duration=\"%d\" startNumber=\"1\" initialization=\"%s/init.mp4\" media=\"%s/seg$Number$.m4s\"/>\n")
					TEXT("   </Representation>\n")
					TEXT("  </AdaptationSet>\n"),
					i + 1, *Lang, i == 0 ? TEXT("main") : TEXT("alternate"), *Lang, FramesPerSegment * SamplesPerFrame, *Lang, *Lang);
			}
			Out += TEXT(" </Period>\n</MPD>\n");
			return Out;
		}

		void AddSegments(FLoopbackServer& InServer, const FString& InPrefix, int32 InNumSegments, const char* InLanguage3)
		{
			InServer.SetRoute(InPrefix + TEXT("init.mp4"), TEXT("video/mp4"), MakeInitSegment(InLanguage3));
			for(int32 i=0; i<InNumSegments; ++i)
			{
				InServer.SetRoute(InPrefix + FString::Printf(TEXT("seg%d.m4s"), i + 1), TEXT("video/iso.segment"), MakeMediaSegment(i));
			}
		}
	}

	// ---------------------------------------------------------------------------------------------
	// Options
	// ---------------------------------------------------------------------------------------------

	static const FName SafeMediaOptionsName(TEXT("GetSafeMediaOptions"));

	FTestMediaOptions::FTestMediaOptions()
	{
		SafeOptions = MakeShared<FElectraSafeMediaOptionInterface, ESPMode::ThreadSafe>(this);
	}

	FTestMediaOptions::~FTestMediaOptions()
	{
		SafeOptions->ClearOwner();
	}

	bool FTestMediaOptions::GetMediaOption(const FName& Key, bool DefaultValue) const
	{
		const bool* Value = BoolOptions.Find(Key);
		return Value ? *Value : DefaultValue;
	}

	FString FTestMediaOptions::GetMediaOption(const FName& Key, const FString& DefaultValue) const
	{
		const FString* Value = StringOptions.Find(Key);
		return Value ? *Value : DefaultValue;
	}

	TSharedPtr<IMediaOptions::FDataContainer, ESPMode::ThreadSafe> FTestMediaOptions::GetMediaOption(const FName& Key, const TSharedPtr<FDataContainer, ESPMode::ThreadSafe>& DefaultValue) const
	{
		if (Key == SafeMediaOptionsName)
		{
			return SafeOptions;
		}
		return DefaultValue;
	}

	bool FTestMediaOptions::HasMediaOption(const FName& Key) const
	{
		return Key == SafeMediaOptionsName || BoolOptions.Contains(Key) || StringOptions.Contains(Key);
	}

	// ---------------------------------------------------------------------------------------------
	// Session
	// ---------------------------------------------------------------------------------------------

	class FSession::FReleaseNotification : public IMediaPlayer::IAsyncResourceReleaseNotification
	{
	public:
		virtual void Signal(uint32 ResourceFlags) override
		{
			++NumSignals;
		}
		std::atomic<int32> NumSignals { 0 };
	};

	FSession::FSession()
	{
		Player = FElectraPlayerRuntimeFactory::CreatePlayer(*this, SendAnalyticMetricsDelegate, SendAnalyticMetricsPerMinuteDelegate, ReportVideoStreamingErrorDelegate, ReportSubtitlesMetricsDelegate);
		ReleaseNotification = MakeShared<FReleaseNotification, ESPMode::ThreadSafe>();
		if (Player.IsValid())
		{
			Player->SetGuid(FGuid::NewGuid());
			Player->SetAsyncResourceReleaseNotification(ReleaseNotification.ToSharedRef());
			Player->SetNumberOfAudioOutputChannels(2);
		}
	}

	FSession::~FSession()
	{
		if (Player.IsValid())
		{
			CloseAndWait(3.0);
			Player.Reset();
		}
	}

	void FSession::ReceiveMediaEvent(EMediaEvent InEvent)
	{
		Events.Add(InEvent);
	}

	bool FSession::Open(const FString& InURL, const FMediaPlayerOptions* InPlayerOptions)
	{
		if (!Player.IsValid())
		{
			return false;
		}
		const bool bResult = InPlayerOptions ? Player->Open(InURL, &Options, InPlayerOptions) : Player->Open(InURL, &Options);
		NumInternalPlayers += bResult ? 1 : 0;
		return bResult;
	}

	bool FSession::PumpUntil(TFunctionRef<bool()> InDone, double InTimeoutSeconds)
	{
		const double End = FPlatformTime::Seconds() + InTimeoutSeconds;
		const FTimespan Step = FTimespan::FromMilliseconds(5.0);
		while(true)
		{
			if (Player.IsValid())
			{
				Timecode += Step;
				Player->TickInput(Step, Timecode);
				if (bConsumeAudio)
				{
					TSharedPtr<IMediaAudioSample, ESPMode::ThreadSafe> Sample;
					const TRange<FTimespan> All(FTimespan::MinValue(), FTimespan::MaxValue());
					while(Player->GetSamples().FetchAudio(All, Sample))
					{
						if (Sample.IsValid())
						{
							++NumAudioSamplesFetched;
							const double SampleTime = Sample->GetTime().Time.GetTotalSeconds();
							MaxSampleTimeSeconds = FMath::Max(MaxSampleTimeSeconds, SampleTime);
							MinSampleTimeSecondsSinceClear = MinSampleTimeSecondsSinceClear < 0.0 ? SampleTime : FMath::Min(MinSampleTimeSecondsSinceClear, SampleTime);
						}
						// Releasing the sample returns it to the pool and advances the render clock.
						Sample.Reset();
					}
				}
			}
			if (InDone())
			{
				return true;
			}
			if (FPlatformTime::Seconds() >= End)
			{
				return false;
			}
			FPlatformProcess::Sleep(0.005f);
		}
	}

	bool FSession::WaitForEvent(EMediaEvent InEvent, double InTimeoutSeconds)
	{
		return PumpUntil([this, InEvent]() { return HasEvent(InEvent); }, InTimeoutSeconds);
	}

	bool FSession::WaitForAnyEvent(std::initializer_list<EMediaEvent> InEvents, double InTimeoutSeconds)
	{
		TArray<EMediaEvent> Wanted(InEvents);
		return PumpUntil([this, &Wanted]()
		{
			for(EMediaEvent Event : Wanted)
			{
				if (HasEvent(Event))
				{
					return true;
				}
			}
			return false;
		}, InTimeoutSeconds);
	}

	void FSession::Pump(double InSeconds)
	{
		PumpUntil([]() { return false; }, InSeconds);
	}

	bool FSession::CloseAndWait(double InTimeoutSeconds)
	{
		if (!Player.IsValid())
		{
			return true;
		}
		Player->Close();
		// Every successful Open() created one internal player, and each one signals once when its asynchronous release is done.
		return PumpUntil([this]()
		{
			return ReleaseNotification->NumSignals >= NumInternalPlayers && (NumInternalPlayers == 0 || HasEvent(EMediaEvent::MediaClosed));
		}, InTimeoutSeconds);
	}

	bool FSession::Seek(double InSeconds)
	{
		FMediaSeekParams Params;
		Params.NewSequenceIndex = ++SeekSequenceIndex;
		return Player->GetControls().Seek(FTimespan::FromSeconds(InSeconds), Params);
	}

	int32 FSession::CountEvents(EMediaEvent InEvent) const
	{
		int32 Count = 0;
		for(EMediaEvent Event : Events)
		{
			Count += Event == InEvent ? 1 : 0;
		}
		return Count;
	}

	int32 FSession::IndexOfEvent(EMediaEvent InEvent, int32 InStartIndex) const
	{
		for(int32 i=InStartIndex; i<Events.Num(); ++i)
		{
			if (Events[i] == InEvent)
			{
				return i;
			}
		}
		return INDEX_NONE;
	}
}

#endif
