// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "HAL/FileManager.h"
#include "HAL/IConsoleManager.h"
#include "HAL/LowLevelMemTracker.h"
#include "Misc/ConfigCacheIni.h"
#include "Misc/CString.h"
#include "Misc/Paths.h"
#include "Misc/ScopeExit.h"
#include "OodleNetworkArchives.h"
#include "OodleNetworkHandlerComponent.h"
#include "PacketHandler.h"

namespace UE::Oodle::Private::HandlerComponentTests
{
	static constexpr EAutomationTestFlags TestFlags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext |
														EAutomationTestFlags::ServerContext | EAutomationTestFlags::EngineFilter;

	static const TCHAR* const ConfigSection = TEXT("OodleNetworkHandlerComponent");

	/**
	 * Temporarily configures [OodleNetworkHandlerComponent] keys in GEngineIni until destroyed.
	 * Enables compression on both ends using EnableMode, clears any configured dictionaries, and resets overriding CVars.
	 */
	class FScopedOodleConfig
	{
	public:
		explicit FScopedOodleConfig(const TCHAR* EnableMode)
			: FScopedOodleConfig(EnableMode, EnableMode)
		{
		}

		FScopedOodleConfig(const TCHAR* ServerEnableMode, const TCHAR* ClientEnableMode)
			: bSectionExisted(GConfig->DoesSectionExist(ConfigSection, GEngineIni))
		{
			SetCVar(TEXT("net.OodleServerEnableMode"), TEXT(""));
			SetCVar(TEXT("net.OodleClientEnableMode"), TEXT(""));
			SetCVar(TEXT("net.OodleMinSizeForCompression"), TEXT("0"));

			SetValues(TEXT("bEnableOodle"), { TEXT("True") });
			SetValues(TEXT("ServerEnableMode"), { ServerEnableMode });
			SetValues(TEXT("ClientEnableMode"), { ClientEnableMode });
			SetValues(TEXT("bUseDictionaryIfPresent"), { TEXT("False") });
			SetValues(TEXT("ServerDictionary"), {});
			SetValues(TEXT("ClientDictionary"), {});
			SetValues(TEXT("DictionaryPairs"), {});
			SetValues(TEXT("ServerDictionaryPair"), {});
		}

		/** Configures ProjectRelativePath as the default dictionary for both server and client directions */
		void SetDictionary(const FString& ProjectRelativePath)
		{
			GConfig->SetString(ConfigSection, TEXT("ServerDictionary"), *ProjectRelativePath, GEngineIni);
			GConfig->SetString(ConfigSection, TEXT("ClientDictionary"), *ProjectRelativePath, GEngineIni);
		}

		~FScopedOodleConfig()
		{
			for (const TPair<IConsoleVariable*, FString>& CurCVar : SavedCVars)
			{
				CurCVar.Key->Unset(ECVF_SetByCode);

				if (CurCVar.Key->GetString() != CurCVar.Value)
				{
					CurCVar.Key->Set(*CurCVar.Value, ECVF_SetByCode);
				}
			}

			if (bSectionExisted)
			{
				for (const FSavedKey& CurKey : SavedKeys)
				{
					if (CurKey.OldValues.Num() > 0)
					{
						GConfig->SetArray(ConfigSection, *CurKey.Name, CurKey.OldValues, GEngineIni);
					}
					else
					{
						GConfig->RemoveKey(ConfigSection, *CurKey.Name, GEngineIni);
					}
				}
			}
			else
			{
				GConfig->RemoveSectionFromBranch(ConfigSection, *GEngineIni);
			}
		}

	private:
		struct FSavedKey
		{
			FString Name;
			TArray<FString> OldValues;
		};

		void SetValues(const TCHAR* Key, const TArray<FString>& Values)
		{
			FSavedKey& NewKey = SavedKeys.AddDefaulted_GetRef();

			NewKey.Name = Key;
			GConfig->GetArray(ConfigSection, Key, NewKey.OldValues, GEngineIni);

			if (Values.Num() > 0)
			{
				GConfig->SetArray(ConfigSection, Key, Values, GEngineIni);
			}
			else
			{
				GConfig->RemoveKey(ConfigSection, Key, GEngineIni);
			}
		}

		void SetCVar(const TCHAR* Name, const TCHAR* Value)
		{
			if (IConsoleVariable* CVar = IConsoleManager::Get().FindConsoleVariable(Name))
			{
				SavedCVars.Add(CVar, CVar->GetString());
				CVar->Set(Value, ECVF_SetByCode);
			}
		}

		TArray<FSavedKey> SavedKeys;
		TMap<IConsoleVariable*, FString> SavedCVars;
		bool bSectionExisted = false;
	};

	/**
	 * Test wrapper around a PacketHandler containing only an OodleNetworkHandlerComponent.
	 * Delivers InitialConnectionCompression before component initialization, matching how handshake notices arrive on a server connection.
	 * When bDeliversNotices is true, marks the handler to deliver connection notices just like UNetConnection does.
	 */
	struct FTestEndpoint
	{
		PacketHandler Handler;
		TSharedPtr<OodleNetworkHandlerComponent> Component;

		explicit FTestEndpoint(UE::Handler::Mode InMode, UE::Handler::EConnectionCompression InitialConnectionCompression = UE::Handler::EConnectionCompression::None,
								bool bDeliversNotices = false)
			: Component(MakeShared<OodleNetworkHandlerComponent>())
		{
			TSharedPtr<HandlerComponent> BaseComponent = Component;

			Handler.Initialize(InMode, MAX_PACKET_SIZE * 8, true);
			Handler.AddHandler(BaseComponent, true);
			Handler.NotifyConnectionCompression(InitialConnectionCompression);

			if (bDeliversNotices)
			{
				Handler.SetDeliversConnectionNotices();
			}

			Handler.InitializeComponents();
		}

		bool HoldsDictionary() const
		{
			return Component->ServerDictionary.IsValid() || Component->ClientDictionary.IsValid();
		}
	};

	/** Sends a zero-filled packet and returns whether OodleNetwork compressed it; sets bOutAgrees if byte 0 and packet traits match */
	static bool SendIsCompressed(FTestEndpoint& Sender, bool bAllowCompression, bool& bOutAgrees, int32& OutSentBits)
	{
		TArray<uint8> Payload;
		FOutPacketTraits Traits;

		Payload.SetNumZeroed(300);

		Traits.bAllowCompression = bAllowCompression;

		const ProcessedPacket Processed = Sender.Handler.Outgoing(Payload.GetData(), Payload.Num() * 8, Traits);
		const bool bLengthHeader = !Processed.bError && Processed.Data != nullptr && Processed.Data[0] != 0;

		bOutAgrees = !Processed.bError && bLengthHeader == Traits.bIsCompressed;
		OutSentBits = Processed.CountBits;

		return bLengthHeader;
	}

	/** Sends Payload through Sender and returns the resulting wire bytes, including the termination bit */
	static TArray<uint8> Send(FTestEndpoint& Sender, const TArray<uint8>& Payload, int32& OutSentBits, bool bAllowCompression = false)
	{
		TArray<uint8> SendBuffer = Payload;
		FOutPacketTraits Traits;

		Traits.bAllowCompression = bAllowCompression;

		const ProcessedPacket Sent = Sender.Handler.Outgoing(SendBuffer.GetData(), SendBuffer.Num() * 8, Traits);

		OutSentBits = Sent.bError ? 0 : Sent.CountBits;

		return Sent.bError || Sent.Data == nullptr ? TArray<uint8>() : TArray<uint8>(Sent.Data, FMath::DivideAndRoundUp(Sent.CountBits, 8));
	}

	/** Trains and writes a small dictionary on zero-filled packets so tests do not depend on project dictionary files */
	static bool WriteTestDictionary(const FString& Path)
	{
		constexpr int32 HashTableSize = 17;
		constexpr int32 NumTrainingPackets = 8;
		TArray<uint8> Window;
		TArray<uint8> TrainingPacket;
		const void* TrainingPackets[NumTrainingPackets];
		OO_S32 TrainingPacketSizes[NumTrainingPackets];

		Window.SetNumUninitialized(64 * 1024);

		for (int32 ByteIdx=0; ByteIdx<Window.Num(); ByteIdx++)
		{
			Window[ByteIdx] = static_cast<uint8>(ByteIdx % 7);
		}

		TrainingPacket.SetNumZeroed(300);

		for (int32 PacketIdx=0; PacketIdx<NumTrainingPackets; PacketIdx++)
		{
			TrainingPackets[PacketIdx] = TrainingPacket.GetData();
			TrainingPacketSizes[PacketIdx] = TrainingPacket.Num();
		}

		TArray<uint8> Shared;
		TArray<uint8> State;
		TArray<uint8> CompactState;

		Shared.SetNumZeroed(static_cast<int32>(OodleNetwork1_Shared_Size(HashTableSize)));
		State.SetNumZeroed(static_cast<int32>(OodleNetwork1UDP_State_Size()));
		CompactState.SetNumZeroed(static_cast<int32>(OodleNetwork1UDP_StateCompacted_MaxSize()));

		OodleNetwork1_Shared_SetWindow(reinterpret_cast<OodleNetwork1_Shared*>(Shared.GetData()), HashTableSize, Window.GetData(), Window.Num());
		OodleNetwork1UDP_Train(reinterpret_cast<OodleNetwork1UDP_State*>(State.GetData()), reinterpret_cast<OodleNetwork1_Shared*>(Shared.GetData()),
								TrainingPackets, TrainingPacketSizes, NumTrainingPackets);

		uint32 CompactStateBytes = static_cast<uint32>(OodleNetwork1UDP_State_Compact(reinterpret_cast<OodleNetwork1UDP_StateCompacted*>(CompactState.GetData()),
																						reinterpret_cast<OodleNetwork1UDP_State*>(State.GetData())));
		uint32 WindowBytes = static_cast<uint32>(Window.Num());
		uint8* WindowData = Window.GetData();
		uint8* CompactStateData = CompactState.GetData();
		TUniquePtr<FArchive> FileWriter(IFileManager::Get().CreateFileWriter(*Path));

		if (!FileWriter.IsValid())
		{
			return false;
		}

		bool bWritten = false;

		{
			FOodleNetworkDictionaryArchive DictionaryArchive(*FileWriter);

			DictionaryArchive.SetDictionaryHeaderValues(HashTableSize, OODLE2NET_VERSION_MAJOR);
			DictionaryArchive.SerializeHeader();
			DictionaryArchive.SerializeDictionaryAndState(WindowData, WindowBytes, CompactStateData, CompactStateBytes);

			bWritten = !DictionaryArchive.IsError();
		}

		return FileWriter->Close() && bWritten;
	}

	/**
	 * Writes a test dictionary under the project's automation transient directory and outputs its project-relative path for config use.
	 * The relative path is empty when the transient directory has none, such as on another drive.
	 */
	static bool WriteProjectTestDictionary(const TCHAR* FileName, FString& OutFullPath, FString& OutProjectRelativePath)
	{
		OutFullPath = FPaths::ConvertRelativePathToFull(FPaths::Combine(FPaths::AutomationTransientDir(), FileName));
		OutProjectRelativePath = OutFullPath;

		if (!FPaths::MakePathRelativeTo(OutProjectRelativePath, *FPaths::ConvertRelativePathToFull(FPaths::ProjectDir())))
		{
			OutProjectRelativePath.Reset();
		}

		return WriteTestDictionary(OutFullPath);
	}

	/**
	 * Whether config can name the file at ProjectRelativePath: resolved against the project directory, the path stays inside it and opens.
	 * Platforms which keep saved files outside the project directory cannot do this, and a dictionary which config names but cannot open is a fatal error.
	 */
	static bool IsFoundThroughProjectDir(const FString& ProjectRelativePath)
	{
		if (ProjectRelativePath.IsEmpty())
		{
			return false;
		}

		FString ResolvedPath = FPaths::Combine(*FPaths::ProjectDir(), *ProjectRelativePath);

		FPaths::CollapseRelativeDirectories(ResolvedPath);
		FPaths::NormalizeDirectoryName(ResolvedPath);

		if (!ResolvedPath.StartsWith(FPaths::ProjectDir()))
		{
			return false;
		}

		const TUniquePtr<FArchive> Reader(IFileManager::Get().CreateFileReader(*ResolvedPath));

		return Reader.IsValid();
	}

	inline const TCHAR* const SkippedOutsideProjectDirText = TEXT("Skipped: this platform keeps saved files outside the project directory, so config cannot name a test dictionary.");

	/** Feeds Wire into Receiver and returns whether the decoded payload matches Payload */
	static bool ReceivesPayload(FTestEndpoint& Receiver, TArray<uint8> Wire, const TArray<uint8>& Payload)
	{
		const ProcessedPacket Received = Receiver.Handler.Incoming(Wire.GetData(), Wire.Num());

		return !Received.bError && Received.Data != nullptr && Received.CountBits == Payload.Num() * 8 &&
				FMemory::Memcmp(Received.Data, Payload.GetData(), Payload.Num()) == 0;
	}
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FOodleNetworkAllowCompressionTest, "System.Engine.Net.OodleNetwork.AllowCompressionTrait",
									UE::Oodle::Private::HandlerComponentTests::TestFlags)

bool FOodleNetworkAllowCompressionTest::RunTest(const FString& Parameters)
{
	using namespace UE::Oodle::Private::HandlerComponentTests;

	const FString DictionaryPath = FPaths::ConvertRelativePathToFull(FPaths::Combine(FPaths::AutomationTransientDir(), TEXT("OodleNetworkTestDictionary.udic")));

	ON_SCOPE_EXIT
	{
		IFileManager::Get().Delete(*DictionaryPath);
	};

	if (!TestTrue(TEXT("The test dictionary is written"), WriteTestDictionary(DictionaryPath)))
	{
		return false;
	}

	FScopedOodleConfig Config(TEXT("AlwaysEnabled"));

	AddExpectedMessagePlain(TEXT("Failed to load Oodle dictionaries."), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);

	FTestEndpoint Server(UE::Handler::Mode::Server);

	Server.Component->InitializeDictionary(DictionaryPath, Server.Component->ServerDictionary);
	Server.Component->InitializeDictionary(DictionaryPath, Server.Component->ClientDictionary);
	Server.Component->bInitializedDictionaries = Server.Component->ServerDictionary.IsValid() && Server.Component->ClientDictionary.IsValid();

	if (!TestTrue(TEXT("The dictionaries load"), Server.Component->bInitializedDictionaries && Server.Component->IsCompressionActive()))
	{
		return false;
	}

	bool bAllowedAgrees = false;
	bool bDisallowedAgrees = false;
	int32 AllowedBits = 0;
	int32 DisallowedBits = 0;
	const bool bAllowedCompressed = SendIsCompressed(Server, true, bAllowedAgrees, AllowedBits);
	const bool bDisallowedCompressed = SendIsCompressed(Server, false, bDisallowedAgrees, DisallowedBits);

	TestTrue(FString::Printf(TEXT("With bAllowCompression, 300 zero bytes are compressed (%d bits sent)"), AllowedBits), bAllowedCompressed);
	TestTrue(TEXT("With bAllowCompression, the traits agree with the packet"), bAllowedAgrees);
	TestFalse(FString::Printf(TEXT("Without bAllowCompression, the same packet is sent raw (%d bits sent)"), DisallowedBits), bDisallowedCompressed);
	TestTrue(TEXT("Without bAllowCompression, the traits agree with the packet"), bDisallowedAgrees);
	TestEqual(TEXT("Without bAllowCompression, the packet gets only the zero byte and the termination bit"), DisallowedBits, 300 * 8 + 8 + 1);

	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FOodleNetworkLLMTaggedTest, "System.Engine.Net.OodleNetwork.LLMTagged", UE::Oodle::Private::HandlerComponentTests::TestFlags)

bool FOodleNetworkLLMTaggedTest::RunTest(const FString& Parameters)
{
#if ENABLE_LOW_LEVEL_MEM_TRACKER
	using namespace UE::Oodle::Private::HandlerComponentTests;

	if (!FLowLevelMemTracker::IsEnabled())
	{
		AddInfo(TEXT("Skipped: LLM is not enabled. Run with -llm to check the PacketCompressionOodle tag."));

		return true;
	}

	const FString DictionaryPath = FPaths::ConvertRelativePathToFull(FPaths::Combine(FPaths::AutomationTransientDir(), TEXT("OodleNetworkLLMTestDictionary.udic")));

	ON_SCOPE_EXIT
	{
		IFileManager::Get().Delete(*DictionaryPath);
	};

	if (!TestTrue(TEXT("The test dictionary is written"), WriteTestDictionary(DictionaryPath)))
	{
		return false;
	}

	auto GetTaggedBytes = []()
		{
			FLowLevelMemTracker::Get().Tick();

			return FLowLevelMemTracker::Get().GetTagAmountForTracker(ELLMTracker::Default, FName("PacketCompressionOodle"), ELLMTagSet::None);
		};

	FScopedOodleConfig Config(TEXT("AlwaysEnabled"));

	AddExpectedMessagePlain(TEXT("Failed to load Oodle dictionaries."), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);

	FTestEndpoint Server(UE::Handler::Mode::Server);

	// Warm up the shared dictionary map first; it retains its allocated capacity even after the last dictionary is freed
	Server.Component->InitializeDictionary(DictionaryPath, Server.Component->ServerDictionary);
	Server.Component->FreeDictionary(Server.Component->ServerDictionary);

	const int64 StartBytes = GetTaggedBytes();

	Server.Component->InitializeDictionary(DictionaryPath, Server.Component->ServerDictionary);
	Server.Component->InitializeDictionary(DictionaryPath, Server.Component->ClientDictionary);

	if (!TestTrue(TEXT("The dictionary loads, and both directions share it"), Server.Component->ServerDictionary.IsValid() &&
					Server.Component->ServerDictionary == Server.Component->ClientDictionary))
	{
		return false;
	}

	const FOodleNetworkDictionary& Dictionary = *Server.Component->ServerDictionary;
	const int64 ExpectedBytes = static_cast<int64>(Dictionary.DictionarySize) + Dictionary.SharedDictionarySize + Dictionary.CompressorStateSize;
	const int64 HeldBytes = GetTaggedBytes() - StartBytes;

	Server.Component->FreeDictionary(Server.Component->ClientDictionary);
	Server.Component->FreeDictionary(Server.Component->ServerDictionary);

	const int64 EndBytes = GetTaggedBytes();

	AddInfo(FString::Printf(TEXT("PacketCompressionOodle LLM tag: %lld bytes at the start, %lld more with the dictionary loaded (%lld in its data, shared dictionary and compressor state), %lld after release."),
							StartBytes, HeldBytes, ExpectedBytes, EndBytes));
	TestTrue(FString::Printf(TEXT("The PacketCompressionOodle tag holds at least the dictionary data, shared dictionary and compressor state (%lld of %lld)"), HeldBytes,
				ExpectedBytes), HeldBytes >= ExpectedBytes);
	TestEqual(TEXT("Once the last handler frees the dictionary, the PacketCompressionOodle tag returns to its start value"), EndBytes, StartBytes);
#else
	AddInfo(TEXT("Skipped: LLM is compiled out of this build."));
#endif

	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FOodleNetworkConnectionCompressionTest, "System.Engine.Net.OodleNetwork.ConnectionCompression",
									UE::Oodle::Private::HandlerComponentTests::TestFlags)

bool FOodleNetworkConnectionCompressionTest::RunTest(const FString& Parameters)
{
	using namespace UE::Oodle::Private::HandlerComponentTests;
	using UE::Handler::EConnectionCompression;

	FScopedOodleConfig Config(TEXT("WhenCompressedPacketReceived"));
	FTestEndpoint Server(UE::Handler::Mode::Server);
	FTestEndpoint Client(UE::Handler::Mode::Client);
	TArray<uint8> Payload;
	int32 SentBits = 0;

	Payload.Init(0x5A, 300);

	TestEqual(TEXT("OodleNetwork reserves 16 bits"), Server.Component->GetReservedPacketBits(), 16);

	const TArray<uint8> MarkedWire = Send(Server, Payload, SentBits);

	TestEqual(TEXT("A raw packet gets the OodleNetwork marker byte and the termination bit"), SentBits, 300 * 8 + 8 + 1);
	TestTrue(TEXT("The marker byte is 0"), MarkedWire.Num() > 0 && MarkedWire[0] == 0);
	TestTrue(TEXT("The other end removes the marker byte"), ReceivesPayload(Client, MarkedWire, Payload));

	Server.Handler.NotifyConnectionCompression(EConnectionCompression::Outgoing);
	Client.Handler.NotifyConnectionCompression(EConnectionCompression::Incoming);

	TestEqual(TEXT("A direction the connection compresses reserves no OodleNetwork bits"), Server.Component->GetReservedPacketBits(), 0);
	TestEqual(TEXT("The reserved bits follow the outgoing direction only"), Client.Component->GetReservedPacketBits(), 16);

	const TArray<uint8> UnmarkedWire = Send(Server, Payload, SentBits);

	TestEqual(TEXT("A packet of a direction the connection compresses gets only the termination bit"), SentBits, 300 * 8 + 1);
	TestTrue(TEXT("The packet is unchanged"), UnmarkedWire.Num() >= Payload.Num() && FMemory::Memcmp(UnmarkedWire.GetData(), Payload.GetData(), Payload.Num()) == 0);
	TestTrue(TEXT("The other end delivers it unchanged"), ReceivesPayload(Client, UnmarkedWire, Payload));

	const TArray<uint8> ClientWire = Send(Client, Payload, SentBits);

	TestEqual(TEXT("The other direction keeps the marker byte"), SentBits, 300 * 8 + 8 + 1);
	TestTrue(TEXT("The other direction still arrives intact"), ReceivesPayload(Server, ClientWire, Payload));

	Server.Handler.NotifyConnectionCompression(EConnectionCompression::None);

	TestEqual(TEXT("Clearing the notice restores the reserved bits"), Server.Component->GetReservedPacketBits(), 16);

	Server.Handler.NotifyConnectionCompression(EConnectionCompression::Outgoing | EConnectionCompression::Incoming);
	Client.Handler.NotifyConnectionCompression(EConnectionCompression::Outgoing | EConnectionCompression::Incoming);

	TestTrue(TEXT("With both directions left to the connection (e.g. None/None, a compressing codec/None), neither end reserves OodleNetwork bits"),
				Server.Component->GetReservedPacketBits() == 0 && Client.Component->GetReservedPacketBits() == 0);

	const TArray<uint8> ServerBypassWire = Send(Server, Payload, SentBits);

	TestEqual(TEXT("With both directions left to the connection, a server packet gets only the termination bit"), SentBits, 300 * 8 + 1);
	TestTrue(TEXT("The client delivers it unchanged"), ReceivesPayload(Client, ServerBypassWire, Payload));

	const TArray<uint8> ClientBypassWire = Send(Client, Payload, SentBits);

	TestEqual(TEXT("With both directions left to the connection, a client packet gets only the termination bit"), SentBits, 300 * 8 + 1);
	TestTrue(TEXT("The server delivers it unchanged"), ReceivesPayload(Server, ClientBypassWire, Payload));

	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FOodleNetworkDictionaryUseTest, "System.Engine.Net.OodleNetwork.DictionaryLoadedOnlyWhenUsed",
									UE::Oodle::Private::HandlerComponentTests::TestFlags)

bool FOodleNetworkDictionaryUseTest::RunTest(const FString& Parameters)
{
	using namespace UE::Oodle::Private::HandlerComponentTests;
	using UE::Handler::EConnectionCompression;

	constexpr EConnectionCompression BothDirections = EConnectionCompression::Outgoing | EConnectionCompression::Incoming;
	constexpr EConnectionCompression NoNotice = EConnectionCompression::None;
	FString DictionaryPath;
	FString ProjectRelativePath;

	ON_SCOPE_EXIT
	{
		IFileManager::Get().Delete(*DictionaryPath);
	};

	if (!TestTrue(TEXT("The test dictionary is written under the project directory"),
					WriteProjectTestDictionary(TEXT("OodleNetworkUseTestDictionary.udic"), DictionaryPath, ProjectRelativePath)))
	{
		return false;
	}

	if (!IsFoundThroughProjectDir(ProjectRelativePath))
	{
		AddInfo(SkippedOutsideProjectDirText);
		return true;
	}

	FScopedOodleConfig Config(TEXT("AlwaysEnabled"));

	Config.SetDictionary(ProjectRelativePath);

	bool bLLMEnabled = false;
	auto GetTaggedBytes = [&bLLMEnabled]() -> int64
		{
#if ENABLE_LOW_LEVEL_MEM_TRACKER
			if (bLLMEnabled)
			{
				FLowLevelMemTracker::Get().Tick();

				return FLowLevelMemTracker::Get().GetTagAmountForTracker(ELLMTracker::Default, FName("PacketCompressionOodle"), ELLMTagSet::None);
			}
#endif
			return 0;
		};

#if ENABLE_LOW_LEVEL_MEM_TRACKER
	bLLMEnabled = FLowLevelMemTracker::IsEnabled();
#endif

	if (!TestEqual(TEXT("No handler holds a dictionary before the test"), OodleNetworkHandlerComponent::GetNumHeldDictionariesForTests(), 0))
	{
		return false;
	}

	TArray<uint8> Payload;
	int32 SentBits = 0;

	Payload.SetNumZeroed(300);

	{
		// Warm up the shared dictionary map first; it retains its allocated capacity even after the last dictionary is freed
		FTestEndpoint WarmUp(UE::Handler::Mode::Server);

		if (!TestTrue(TEXT("A Default server connection with AlwaysEnabled loads the configured dictionary"), WarmUp.HoldsDictionary()))
		{
			return false;
		}
	}

	{
		const int32 LoadsBefore = OodleNetworkHandlerComponent::GetNumDictionaryLoadsForTests();
		FTestEndpoint PlainClient(UE::Handler::Mode::Client);
		bool bAgrees = false;
		int32 CompressedBits = 0;

		TestTrue(TEXT("A client whose owner does not deliver the connection notices loads in Initialize, as before"), PlainClient.HoldsDictionary() &&
					OodleNetworkHandlerComponent::GetNumDictionaryLoadsForTests() == LoadsBefore + 1);
		TestTrue(TEXT("It compresses its first packet"), SendIsCompressed(PlainClient, true, bAgrees, CompressedBits) && bAgrees);
	}

	const int64 StartBytes = GetTaggedBytes();
	const int32 StartLoads = OodleNetworkHandlerComponent::GetNumDictionaryLoadsForTests();
	int64 BypassHandlerBytes = 0;

	{
		FTestEndpoint BypassServer(UE::Handler::Mode::Server, BothDirections, true);
		FTestEndpoint BypassClient(UE::Handler::Mode::Client, NoNotice, true);

		TestFalse(TEXT("A client whose owner delivers the connection notices loads nothing before its handshake completes"), BypassClient.HoldsDictionary());

		BypassClient.Handler.NotifyConnectionCompression(BothDirections);
		BypassClient.Handler.NotifyDictionaryIndex(0);

		TestFalse(TEXT("A server connection which leaves both directions to the connection loads no dictionary"), BypassServer.HoldsDictionary());
		TestFalse(TEXT("Nor does its client when the handshake completes"), BypassClient.HoldsDictionary());

		TestTrue(TEXT("The bypassing connection still carries packets both ways"), ReceivesPayload(BypassClient, Send(BypassServer, Payload, SentBits, true), Payload) &&
					ReceivesPayload(BypassServer, Send(BypassClient, Payload, SentBits, true), Payload));

		TArray<uint8> LooksCompressed;

		LooksCompressed.Init(0x2A, 40);

		TestTrue(TEXT("A packet whose first byte looks like an OodleNetwork length reaches the next layer unchanged"),
					ReceivesPayload(BypassServer, Send(BypassClient, LooksCompressed, SentBits), LooksCompressed));
		TestFalse(TEXT("Carrying packets loads nothing either"), BypassServer.HoldsDictionary() || BypassClient.HoldsDictionary());
		TestTrue(TEXT("No dictionary was loaded or held for the bypassing connection"), OodleNetworkHandlerComponent::GetNumDictionaryLoadsForTests() == StartLoads &&
					OodleNetworkHandlerComponent::GetNumHeldDictionariesForTests() == 0);

		BypassHandlerBytes = GetTaggedBytes() - StartBytes;
	}

	FTestEndpoint DefaultServer(UE::Handler::Mode::Server, NoNotice, true);
	FTestEndpoint BypassServer(UE::Handler::Mode::Server, BothDirections, true);
	FTestEndpoint DefaultClient(UE::Handler::Mode::Client, NoNotice, true);
	FTestEndpoint LateClient(UE::Handler::Mode::Client, NoNotice, true);

	TestTrue(TEXT("A Default server connection loads the dictionary as it initializes, as before"), DefaultServer.HoldsDictionary());
	TestFalse(TEXT("A Default client loads nothing before its handshake completes"), DefaultClient.HoldsDictionary());

	DefaultClient.Handler.NotifyDictionaryIndex(0);

	TestTrue(TEXT("A Default client loads the dictionary when its handshake completes, sharing the server's"), DefaultClient.HoldsDictionary() &&
				DefaultClient.Component->ServerDictionary == DefaultServer.Component->ServerDictionary);

	bool bAgrees = false;
	int32 CompressedBits = 0;

	TestTrue(TEXT("The Default server compresses 300 zero bytes"), SendIsCompressed(DefaultServer, true, bAgrees, CompressedBits) && bAgrees);

	const TArray<uint8> CompressedWire = Send(DefaultServer, Payload, SentBits, true);

	TestTrue(TEXT("The Default client decompresses it"), CompressedWire.Num() > 0 && CompressedWire[0] != 0 && ReceivesPayload(DefaultClient, CompressedWire, Payload));
	TestTrue(TEXT("A client without a handshake completion loads the dictionary at its first compressed packet"),
				ReceivesPayload(LateClient, CompressedWire, Payload) && LateClient.HoldsDictionary());
	TestFalse(TEXT("The bypassing server connection beside them still holds no dictionary"), BypassServer.HoldsDictionary());
	TestTrue(FString::Printf(TEXT("The handlers which use OodleNetwork loaded the dictionary file once, and share it (%d loads, %d held)"),
				OodleNetworkHandlerComponent::GetNumDictionaryLoadsForTests() - StartLoads, OodleNetworkHandlerComponent::GetNumHeldDictionariesForTests()),
				OodleNetworkHandlerComponent::GetNumDictionaryLoadsForTests() == StartLoads + 1 && OodleNetworkHandlerComponent::GetNumHeldDictionariesForTests() == 1);

	if (bLLMEnabled)
	{
		const FOodleNetworkDictionary& Dictionary = *DefaultServer.Component->ServerDictionary;
		const int64 DictionaryBytes = static_cast<int64>(Dictionary.DictionarySize) + Dictionary.SharedDictionarySize + Dictionary.CompressorStateSize;
		const int64 DefaultBytes = GetTaggedBytes() - StartBytes;

		AddInfo(FString::Printf(TEXT("PacketCompressionOodle LLM tag: %lld bytes at the start, %lld more with a bypassing server and client, %lld more with Default handlers loaded (%lld in one dictionary)."),
								StartBytes, BypassHandlerBytes, DefaultBytes, DictionaryBytes));
		TestEqual(TEXT("Bypassing handlers leave the PacketCompressionOodle tag at its start value"), BypassHandlerBytes, int64(0));
		TestTrue(FString::Printf(TEXT("Default handlers load the dictionary once (%lld bytes for a %lld byte dictionary)"), DefaultBytes, DictionaryBytes),
					DefaultBytes >= DictionaryBytes && DefaultBytes < 2 * DictionaryBytes);
	}

	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FOodleNetworkBypassClearedTest, "System.Engine.Net.OodleNetwork.CompressesAfterBypassCleared",
									UE::Oodle::Private::HandlerComponentTests::TestFlags)

bool FOodleNetworkBypassClearedTest::RunTest(const FString& Parameters)
{
	using namespace UE::Oodle::Private::HandlerComponentTests;
	using UE::Handler::EConnectionCompression;

	constexpr EConnectionCompression BothDirections = EConnectionCompression::Outgoing | EConnectionCompression::Incoming;
	FString DictionaryPath;
	FString ProjectRelativePath;

	ON_SCOPE_EXIT
	{
		IFileManager::Get().Delete(*DictionaryPath);
	};

	if (!TestTrue(TEXT("The test dictionary is written under the project directory"),
					WriteProjectTestDictionary(TEXT("OodleNetworkBypassTestDictionary.udic"), DictionaryPath, ProjectRelativePath)))
	{
		return false;
	}

	if (!IsFoundThroughProjectDir(ProjectRelativePath))
	{
		AddInfo(SkippedOutsideProjectDirText);
		return true;
	}

	struct FPairing
	{
		const TCHAR* ServerEnableMode;
		const TCHAR* ClientEnableMode;
	};

	const FPairing Pairings[] =
	{
		{ TEXT("AlwaysEnabled"), TEXT("AlwaysEnabled") },
		{ TEXT("AlwaysEnabled"), TEXT("WhenCompressedPacketReceived") },
		{ TEXT("WhenCompressedPacketReceived"), TEXT("AlwaysEnabled") },
		{ TEXT("WhenCompressedPacketReceived"), TEXT("WhenCompressedPacketReceived") },
	};

	TArray<uint8> Payload;

	Payload.SetNumZeroed(300);

	// Exchanges four packets (server to client, client to server, repeated); records 1 if compressed, 0 if raw, or INDEX_NONE on delivery failure
	auto Exchange = [&Payload](FTestEndpoint& Server, FTestEndpoint& Client)
		{
			TArray<int32> Compressed;

			for (int32 StepIdx = 0; StepIdx < 4; StepIdx++)
			{
				FTestEndpoint& Sender = (StepIdx % 2) == 0 ? Server : Client;
				FTestEndpoint& Receiver = (StepIdx % 2) == 0 ? Client : Server;
				int32 SentBits = 0;
				const TArray<uint8> Wire = Send(Sender, Payload, SentBits, true);

				Compressed.Add(ReceivesPayload(Receiver, Wire, Payload) ? int32(Wire[0] != 0) : INDEX_NONE);
			}

			return Compressed;
		};

	auto JoinSteps = [](const TArray<int32>& Steps)
		{
			return FString::JoinBy(Steps, TEXT(","), [](int32 Value)
				{
					return FString::FromInt(Value);
				});
		};

	for (const FPairing& Pairing : Pairings)
	{
		const FString Context = FString::Printf(TEXT("Server %s, client %s"), Pairing.ServerEnableMode, Pairing.ClientEnableMode);
		FScopedOodleConfig Config(Pairing.ServerEnableMode, Pairing.ClientEnableMode);

		Config.SetDictionary(ProjectRelativePath);

		TArray<int32> Expected;

		{
			FTestEndpoint Server(UE::Handler::Mode::Server, EConnectionCompression::None, true);
			FTestEndpoint Client(UE::Handler::Mode::Client, EConnectionCompression::None, true);

			Client.Handler.NotifyDictionaryIndex(0);

			Expected = Exchange(Server, Client);
		}

		FTestEndpoint Server(UE::Handler::Mode::Server, BothDirections, true);
		FTestEndpoint Client(UE::Handler::Mode::Client, EConnectionCompression::None, true);

		Client.Handler.NotifyConnectionCompression(BothDirections);
		Client.Handler.NotifyDictionaryIndex(0);
		Server.Handler.NotifyConnectionCompression(EConnectionCompression::None);
		Client.Handler.NotifyConnectionCompression(EConnectionCompression::None);

		const TArray<int32> Actual = Exchange(Server, Client);
		const bool bAnyAlwaysEnabled = FCString::Strcmp(Pairing.ServerEnableMode, TEXT("AlwaysEnabled")) == 0 ||
										FCString::Strcmp(Pairing.ClientEnableMode, TEXT("AlwaysEnabled")) == 0;

		TestFalse(Context + TEXT(": every packet arrives intact"), Expected.Contains(INDEX_NONE) || Actual.Contains(INDEX_NONE));
		TestEqual(Context + TEXT(": with an AlwaysEnabled end, both directions end compressed on a connection which never bypassed OodleNetwork"),
					Expected.Num() == 4 && Expected[2] == 1 && Expected[3] == 1, bAnyAlwaysEnabled);
		TestTrue(FString::Printf(TEXT("%s: after the bypass of both directions clears, OodleNetwork compresses as on a connection which never bypassed it (%s, expected %s)"), *Context,
					*JoinSteps(Actual), *JoinSteps(Expected)), Actual == Expected);
	}

	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FOodleNetworkBypassDictionaryIndexTest, "System.Engine.Net.OodleNetwork.BypassClearedUsesLatestDictionaryIndex",
									UE::Oodle::Private::HandlerComponentTests::TestFlags)

bool FOodleNetworkBypassDictionaryIndexTest::RunTest(const FString& Parameters)
{
	using namespace UE::Oodle::Private::HandlerComponentTests;
	using UE::Handler::EConnectionCompression;

	constexpr EConnectionCompression BothDirections = EConnectionCompression::Outgoing | EConnectionCompression::Incoming;
	FString DefaultPairPath;
	FString DefaultPairRelativePath;
	FString SecondPairPath;
	FString SecondPairRelativePath;

	ON_SCOPE_EXIT
	{
		IFileManager::Get().Delete(*DefaultPairPath);
		IFileManager::Get().Delete(*SecondPairPath);
	};

	if (!TestTrue(TEXT("The test dictionaries are written under the project directory"),
					WriteProjectTestDictionary(TEXT("OodleNetworkIndexTestDefault.udic"), DefaultPairPath, DefaultPairRelativePath) &&
					WriteProjectTestDictionary(TEXT("OodleNetworkIndexTestSecond.udic"), SecondPairPath, SecondPairRelativePath)))
	{
		return false;
	}

	if (!IsFoundThroughProjectDir(DefaultPairRelativePath) || !IsFoundThroughProjectDir(SecondPairRelativePath))
	{
		AddInfo(SkippedOutsideProjectDirText);
		return true;
	}

	FScopedOodleConfig Config(TEXT("AlwaysEnabled"));

	Config.SetDictionary(DefaultPairRelativePath);
	GConfig->SetArray(ConfigSection, TEXT("DictionaryPairs"),
						{ FString::Printf(TEXT("(Id=Second,ServerDictionary=%s,ClientDictionary=%s)"), *SecondPairRelativePath, *SecondPairRelativePath) }, GEngineIni);

	FTestEndpoint SecondPairServer(UE::Handler::Mode::Server, EConnectionCompression::None, true);

	SecondPairServer.Handler.NotifyDictionaryIndex(1);

	// Simulate a server connection initialized before handshake notices arrive, causing it to load the default dictionary pair first
	FTestEndpoint Server(UE::Handler::Mode::Server, EConnectionCompression::None, true);

	if (!TestTrue(TEXT("The server connection loads the default pair as it initializes"), Server.HoldsDictionary() &&
					Server.Component->ServerDictionary != SecondPairServer.Component->ServerDictionary))
	{
		return false;
	}

	Server.Handler.NotifyConnectionCompression(BothDirections);

	TestFalse(TEXT("Bypassing both directions frees its dictionaries"), Server.HoldsDictionary());

	Server.Handler.NotifyDictionaryIndex(1);

	TestFalse(TEXT("A dictionary index received while bypassing loads nothing"), Server.HoldsDictionary());

	Server.Handler.NotifyConnectionCompression(EConnectionCompression::None);

	TestTrue(TEXT("Clearing the bypass loads the pair of the index received while bypassing, not the pair loaded before the bypass"),
				Server.HoldsDictionary() && Server.Component->ServerDictionary == SecondPairServer.Component->ServerDictionary);

	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
