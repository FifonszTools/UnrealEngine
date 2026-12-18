// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "PacketCompressionLZ4.h"

#include "Algo/Find.h"
#include "Async/Mutex.h"
#include "Async/UniqueLock.h"
#include "Containers/Array.h"
#include "Containers/LockFreeList.h"
#include "Containers/Map.h"
#include "Containers/UnrealString.h"
#include "EngineLogs.h"
#include "HAL/FileManager.h"
#include "HAL/IConsoleManager.h"
#include "HAL/LowLevelMemStats.h"
#include "HAL/UnrealMemory.h"
#include "Math/UnrealMathUtility.h"
#include "Misc/Char.h"
#include "Misc/ConfigCacheIni.h"
#include "Misc/Crc.h"
#include "Misc/CString.h"
#include "Misc/Paths.h"
#include "Net/PacketCompression.h"
#include "Net/PacketCompressionCodec.h"
#include "PacketCompressionHistory.h"
#include "Templates/SharedPointer.h"
#include "Templates/UniquePtr.h"
#include "UObject/CoreNet.h"

#include <atomic>

#include "Compression/LZ4Dictionary.h"
#include "Compression/lz4.h"
#include "Compression/lz4hc.h"

DECLARE_LLM_MEMORY_STAT(TEXT("PacketCompressionLZ4"), STAT_PacketCompressionLZ4LLM, STATGROUP_LLMFULL);
LLM_DEFINE_TAG(PacketCompressionLZ4, NAME_None, TEXT("Networking"), GET_STATFNAME(STAT_PacketCompressionLZ4LLM), NAME_None);

namespace UE::Net::LZ4PacketCodec::Private
{
	static int32 DictionaryDefaultHCLevel = 4;
	static FAutoConsoleVariableRef CVarDictionaryDefaultHCLevel(
		TEXT("net.PacketCompression.Dictionary.DefaultHCLevel"),
		DictionaryDefaultHCLevel,
		TEXT("The LZ4 HC level (3 to 12) of LZ4HCDict profiles which set no HCLevel. Higher levels compress slightly better and cost noticeably more server CPU. ")
		TEXT("Read when an encoder is created."));

	static const TCHAR* const ProfileConfigSection = TEXT("LZ4PacketCompression");

	static const TCHAR* const ProfileNamePrefix = TEXT("LZ4.");

	static constexpr int32 LZ4Acceleration = 1;

	static constexpr int32 MaxDictionaryBytes = MaxWindowBytes;

	/** Codec names in enum order for the Profiles configuration. */
	static const TCHAR* const KindNames[] = { TEXT("LZ4"), TEXT("LZ4Dict"), TEXT("LZ4HCDict"), TEXT("LZ4HCHist"), TEXT("LZ4Hist") };

	static constexpr ELZ4CodecKind BuiltInKinds[] = { ELZ4CodecKind::LZ4, ELZ4CodecKind::LZ4HCHist, ELZ4CodecKind::LZ4Hist };

	static const TCHAR* GetKindName(ELZ4CodecKind Kind)
	{
		return KindNames[static_cast<uint8>(Kind)];
	}

	/** Immutable dictionary bytes shared by connections using one profile and direction. */
	struct FLZ4Dictionary
	{
		explicit FLZ4Dictionary(TArray<uint8>&& InContent)
			: Content(MoveTemp(InContent))
		{
		}

		UE_NONCOPYABLE(FLZ4Dictionary);

		/** Up to the last 64 KB of the file. */
		TArray<uint8> Content;
	};

	/** Read-only dictionary index shared by encoders for one profile and direction. */
	struct FLZ4DictionaryIndex
	{
		FLZ4DictionaryIndex(FLZ4DictionaryPtr InDictionary, ELZ4CodecKind Kind)
			: Dictionary(MoveTemp(InDictionary))
		{
			const char* Content = reinterpret_cast<const char*>(Dictionary->Content.GetData());

			if (Kind == ELZ4CodecKind::LZ4HCDict)
			{
				HCStream = MakeUnique<LZ4_streamHC_t>();
				LZ4_initStreamHC(HCStream.Get(), sizeof(LZ4_streamHC_t));
				LZ4_loadDictHC(HCStream.Get(), Content, Dictionary->Content.Num());
			}
			else
			{
				FastStream = MakeUnique<LZ4_stream_t>();
				LZ4_initStream(FastStream.Get(), sizeof(LZ4_stream_t));
				LZ4_loadDict(FastStream.Get(), Content, Dictionary->Content.Num());
			}
		}

		UE_NONCOPYABLE(FLZ4DictionaryIndex);

		/** Keeps the bytes referenced by the index alive. */
		FLZ4DictionaryPtr Dictionary;

		TUniquePtr<LZ4_stream_t> FastStream;

		TUniquePtr<LZ4_streamHC_t> HCStream;
	};

	/** Pooled working memory for one packet. */
	struct FCodecState
	{
		FCodecState()
		{
			LZ4_initStream(&Stream, sizeof(Stream));
		}

		/** Allocates HC working memory on first use. */
		LZ4_streamHC_t& GetHCStream()
		{
			if (!HCStream.IsValid())
			{
				LLM_SCOPE_BYTAG(PacketCompressionLZ4);

				HCStream = MakeUnique<LZ4_streamHC_t>();
				LZ4_initStreamHC(HCStream.Get(), sizeof(LZ4_streamHC_t));
			}

			return *HCStream;
		}

		LZ4_stream_t Stream;

		TUniquePtr<LZ4_streamHC_t> HCStream;

		TArray<uint8> Scratch;
	};

	static void DeleteCodecState(FCodecState* State)
	{
		TUniquePtr<FCodecState> OwnedState(State);
	}

	/**
	 * Shared profiles, dictionary cache and pool of codec states. Encoders keep these resources alive after unregistration.
	 * Releasing the cache leaves each active encoder and decoder with its own dictionary reference.
	 */
	class FCodecResources : public TSharedFromThis<FCodecResources, ESPMode::ThreadSafe>
	{
	public:
		FCodecResources() = default;

		~FCodecResources()
		{
			DrainCodecStatePool();
		}

		UE_NONCOPYABLE(FCodecResources);

		/** Borrows a state with at least ScratchBytes of scratch space. Safe on any thread. */
		FCodecState* TakeCodecState(int32 ScratchBytes)
		{
			FCodecState* State = CodecStatePool.Pop();

			if (State == nullptr)
			{
				LLM_SCOPE_BYTAG(PacketCompressionLZ4);

				State = MakeUnique<FCodecState>().Release();
				bMayHoldResources.store(true, std::memory_order_relaxed);
			}

			if (State->Scratch.Num() < ScratchBytes)
			{
				LLM_SCOPE_BYTAG(PacketCompressionLZ4);

				State->Scratch.SetNumUninitialized(ScratchBytes);
			}

			return State;
		}

		/** Returns a state to the pool or deletes it if no users remain. Safe on any thread. */
		void ReturnCodecState(FCodecState* State)
		{
			if (NumUsers.load(std::memory_order_acquire) == 0)
			{
				DeleteCodecState(State);

				return;
			}

			CodecStatePool.Push(State);

			// The last user may have drained the pool between the first count check and the push.
			if (NumUsers.load(std::memory_order_acquire) == 0)
			{
				DrainCodecStatePool();
			}
		}

		/** Keeps pooled states and cached dictionaries available for another connection. */
		void AddUser()
		{
			UE::TUniqueLock Lock(Mutex);

			NumUsers.fetch_add(1, std::memory_order_acq_rel);
		}

		/** Releases one connection and clears unused resources when the last one leaves. */
		void RemoveUser()
		{
			{
				UE::TUniqueLock Lock(Mutex);

				if (!ensureMsgf(NumUsers.load(std::memory_order_relaxed) > 0, TEXT("More packet compression users removed than added.")))
				{
					return;
				}

				NumUsers.fetch_sub(1, std::memory_order_acq_rel);
			}

			ReleaseIfUnused();
		}

		/** Releases cached dictionaries and pooled states when no users remain. */
		void ReleaseIfUnused()
		{
			TMap<FPacketCompressionCodecId, FProfileDictionaries> FreedDictionaries;

			if (bMayHoldResources.load(std::memory_order_relaxed))
			{
				UE::TUniqueLock Lock(Mutex);

				if (NumUsers.load(std::memory_order_relaxed) > 0)
				{
					return;
				}

				FreedDictionaries = MoveTemp(Dictionaries);
				bMayHoldResources.store(false, std::memory_order_relaxed);
			}
			else if (NumUsers.load(std::memory_order_acquire) > 0)
			{
				return;
			}

			// A concurrent return can repopulate the pool after the flag is cleared.
			DrainCodecStatePool();
		}

		/** Stores the profile under its codec ID. */
		void AddProfile(FCodecProfilePtr Profile)
		{
			LLM_SCOPE_BYTAG(PacketCompressionLZ4);
			UE::TUniqueLock Lock(Mutex);

			Profiles.Add(Profile->Codec, MoveTemp(Profile));
		}

		/** Removes a profile and its cached dictionaries and indexes. */
		void RemoveProfile(FPacketCompressionCodecId Codec)
		{
			FCodecProfilePtr RemovedProfile;
			FProfileDictionaries RemovedDictionaries;
			UE::TUniqueLock Lock(Mutex);

			Profiles.RemoveAndCopyValue(Codec, RemovedProfile);
			Dictionaries.RemoveAndCopyValue(Codec, RemovedDictionaries);
		}

		/** Clears all profiles and cached dictionaries and returns the codec IDs to unregister. */
		TArray<FPacketCompressionCodecId> RemoveAllProfiles()
		{
			TArray<FPacketCompressionCodecId> Codecs;
			TMap<FPacketCompressionCodecId, FCodecProfilePtr> RemovedProfiles;
			TMap<FPacketCompressionCodecId, FProfileDictionaries> RemovedDictionaries;
			UE::TUniqueLock Lock(Mutex);

			Profiles.GetKeys(Codecs);
			RemovedProfiles = MoveTemp(Profiles);
			RemovedDictionaries = MoveTemp(Dictionaries);

			return Codecs;
		}

		/** Looks up a registered profile on the game thread. Returns null for an unknown codec. */
		FCodecProfilePtr FindProfile(FPacketCompressionCodecId Codec)
		{
			UE::TUniqueLock Lock(Mutex);

			return Profiles.FindRef(Codec);
		}

		/** Gets or loads the dictionary for one direction on the game thread. Failed loads return null and can be retried. */
		FLZ4DictionaryPtr GetDictionary(const FCodecProfile& Profile, EPacketCompressionDirection Direction)
		{
			const uint8 DirectionIndex = static_cast<uint8>(Direction);

			{
				UE::TUniqueLock Lock(Mutex);

				if (const FProfileDictionaries* Held = Dictionaries.Find(Profile.Codec); Held != nullptr && Held->Directions[DirectionIndex].IsValid())
				{
					return Held->Directions[DirectionIndex];
				}
			}

			TArray<uint8> Bytes = ReadDictionaryBytes(Profile, Direction);

			if (Bytes.Num() == 0)
			{
				return nullptr;
			}

			LLM_SCOPE_BYTAG(PacketCompressionLZ4);
			FLZ4DictionaryPtr LoadedDictionary = MakeShared<FLZ4Dictionary, ESPMode::ThreadSafe>(MoveTemp(Bytes));
			UE::TUniqueLock Lock(Mutex);
			FLZ4DictionaryPtr& HeldDictionary = Dictionaries.FindOrAdd(Profile.Codec).Directions[DirectionIndex];

			if (!HeldDictionary.IsValid())
			{
				HeldDictionary = MoveTemp(LoadedDictionary);
				bMayHoldResources.store(true, std::memory_order_relaxed);
			}

			return HeldDictionary;
		}

		/** Gets or builds the encoder index on the game thread. Returns null if the dictionary cannot be loaded. */
		FLZ4DictionaryIndexPtr GetDictionaryIndex(const FCodecProfile& Profile, EPacketCompressionDirection Direction)
		{
			const uint8 DirectionIndex = static_cast<uint8>(Direction);

			{
				UE::TUniqueLock Lock(Mutex);

				if (const FProfileDictionaries* Held = Dictionaries.Find(Profile.Codec); Held != nullptr && Held->EncoderIndexes[DirectionIndex].IsValid())
				{
					return Held->EncoderIndexes[DirectionIndex];
				}
			}

			FLZ4DictionaryPtr Dictionary = GetDictionary(Profile, Direction);

			if (!Dictionary.IsValid())
			{
				return nullptr;
			}

			LLM_SCOPE_BYTAG(PacketCompressionLZ4);
			FLZ4DictionaryIndexPtr MadeIndex = MakeShared<FLZ4DictionaryIndex, ESPMode::ThreadSafe>(MoveTemp(Dictionary), Profile.Kind);
			UE::TUniqueLock Lock(Mutex);
			FLZ4DictionaryIndexPtr& HeldIndex = Dictionaries.FindOrAdd(Profile.Codec).EncoderIndexes[DirectionIndex];

			if (!HeldIndex.IsValid())
			{
				HeldIndex = MoveTemp(MadeIndex);
				bMayHoldResources.store(true, std::memory_order_relaxed);
			}

			return HeldIndex;
		}

#if WITH_DEV_AUTOMATION_TESTS
		/** Samples the pool and cache separately for tests. */
		FResourcesForTests GetForTests()
		{
			LLM_SCOPE_BYTAG(PacketCompressionLZ4);
			FResourcesForTests Resources;
			TArray<FCodecState*> PooledStates;

			CodecStatePool.PopAll(PooledStates);

			for (FCodecState* State : PooledStates)
			{
				CodecStatePool.Push(State);
			}

			UE::TUniqueLock Lock(Mutex);

			Resources.NumUsers = NumUsers.load(std::memory_order_relaxed);
			Resources.NumPooledCodecStates = PooledStates.Num();
			Profiles.GetKeys(Resources.Profiles);

			for (const TPair<FPacketCompressionCodecId, FProfileDictionaries>& Held : Dictionaries)
			{
				for (EPacketCompressionDirection Direction : { EPacketCompressionDirection::ServerToClient, EPacketCompressionDirection::ClientToServer })
				{
					if (Held.Value.Directions[static_cast<uint8>(Direction)].IsValid())
					{
						Resources.HeldDictionaries.Emplace(Held.Key, Direction);
					}

					if (Held.Value.EncoderIndexes[static_cast<uint8>(Direction)].IsValid())
					{
						Resources.HeldEncoderIndexes.Emplace(Held.Key, Direction);
					}
				}
			}

			return Resources;
		}
#endif

	private:
		/** Cached dictionary bytes and encoder indexes for both directions of one profile. */
		struct FProfileDictionaries
		{
			FLZ4DictionaryPtr Directions[2];
			FLZ4DictionaryIndexPtr EncoderIndexes[2];
		};

		static TArray<uint8> ReadDictionaryBytes(const FCodecProfile& Profile, EPacketCompressionDirection Direction)
		{
			LLM_SCOPE_BYTAG(PacketCompressionLZ4);

			const uint8 DirectionIndex = static_cast<uint8>(Direction);

#if WITH_DEV_AUTOMATION_TESTS
			if (const TOptional<TArray<uint8>>& Content = Profile.DictionaryContentForTests[DirectionIndex]; Content.IsSet())
			{
				return TArray<uint8>(TConstArrayView<uint8>(Content.GetValue()).Right(MaxDictionaryBytes));
			}
#endif

			TArray<uint8> Bytes;

			if (Profile.DictionaryPaths[DirectionIndex].IsEmpty())
			{
				return Bytes;
			}

			const FString Path = GetDictionaryFilePath(Profile.DictionaryPaths[DirectionIndex]);
			TUniquePtr<FArchive> Reader(IFileManager::Get().CreateFileReader(*Path, FILEREAD_Silent));
			const int64 FileBytes = Reader.IsValid() ? Reader->TotalSize() : 0;

			if (FileBytes > 0)
			{
				Bytes.SetNumUninitialized(static_cast<int32>(FMath::Min<int64>(FileBytes, MaxDictionaryBytes)));
				Reader->Seek(FileBytes - Bytes.Num());
				Reader->Serialize(Bytes.GetData(), Bytes.Num());
			}

			if (FileBytes <= 0 || !Reader->Close())
			{
				PacketCompression::Private::LogErrorOnce(FString::Printf(TEXT("Could not load the %s dictionary of packet compression profile %s from '%s'. Connections cannot use the profile in that direction."),
									LexToString(Direction), *Profile.Name, *Path));

				return TArray<uint8>();
			}

			UE_LOGF(LogNet, Log, "Packet compression profile %ls, %ls dictionary: the last %d of %lld bytes of '%ls', CRC32 0x%08X", *Profile.Name, LexToString(Direction),
					Bytes.Num(), FileBytes, *Path, FCrc::MemCrc32(Bytes.GetData(), Bytes.Num()));

			return Bytes;
		}

		void DrainCodecStatePool()
		{
			CodecStatePool.PopAllAndApply([](FCodecState* State)
				{
					DeleteCodecState(State);
				});
		}

		/** Protects the profile and dictionary maps and serializes changes to the user count. */
		UE::FMutex Mutex;

		TMap<FPacketCompressionCodecId, FCodecProfilePtr> Profiles;

		TMap<FPacketCompressionCodecId, FProfileDictionaries> Dictionaries;

		std::atomic<int32> NumUsers{0};

		/** Allows releases to skip the mutex when no new resources have been allocated. */
		std::atomic<bool> bMayHoldResources{false};

		TLockFreePointerListUnordered<FCodecState, PLATFORM_CACHE_LINE_SIZE> CodecStatePool;
	};

	/** Non-owning pointer for registration callbacks that take no context. Only the game thread changes it. */
	static FCodecResources* RegisteredResources = nullptr;

	bool IsValidFrameByte(uint8 FrameByte, bool bHistoryCodec)
	{
		switch (GetFrameKind(FrameByte))
		{
		case EFrameKind::Raw:
			return (FrameByte & ~(FrameKindMask | (bHistoryCodec ? FrameNoStoreFlag : 0))) == 0;

		case EFrameKind::Block:
			return (FrameByte & ~(FrameKindMask | (bHistoryCodec ? FrameNoStoreFlag : FramePaddingMask))) == 0;

		case EFrameKind::History:
			return bHistoryCodec;

		default:
			return false;
		}
	}

	int32 CompressBlock(FScopedCodecState& CodecState, ELZ4Encoder Encoder, int32 HCLevel, const FLZ4CompressDictionary& Dictionary, TConstArrayView<uint8> Packet,
						TArrayView<uint8> Dest)
	{
		FCodecState& State = *CodecState.GetState();
		const char* Source = reinterpret_cast<const char*>(Packet.GetData());
		char* Destination = reinterpret_cast<char*>(Dest.GetData());

		if (Encoder == ELZ4Encoder::HC)
		{
			LZ4_streamHC_t& Stream = State.GetHCStream();

			LZ4_resetStreamHC_fast(&Stream, HCLevel);
			UE::Compression::LZ4::AttachHCDictionary(&Stream, Dictionary.HCStream);

			const int32 CompressedBytes = LZ4_compress_HC_continue(&Stream, Source, Destination, Packet.Num(), Dest.Num());

			// The pooled stream can outlive the dictionary index.
			UE::Compression::LZ4::AttachHCDictionary(&Stream, nullptr);

			return CompressedBytes;
		}

		if (Dictionary.FastBytes.Num() > 0)
		{
			LZ4_loadDict(&State.Stream, reinterpret_cast<const char*>(Dictionary.FastBytes.GetData()), Dictionary.FastBytes.Num());

			return LZ4_compress_fast_continue(&State.Stream, Source, Destination, Packet.Num(), Dest.Num(), LZ4Acceleration);
		}

		// A pooled stream may still contain another connection's packet.
		LZ4_resetStream_fast(&State.Stream);
		UE::Compression::LZ4::AttachDictionary(&State.Stream, Dictionary.FastStream);

		const int32 CompressedBytes = LZ4_compress_fast_continue(&State.Stream, Source, Destination, Packet.Num(), Dest.Num(), LZ4Acceleration);

		UE::Compression::LZ4::AttachDictionary(&State.Stream, nullptr);

		return CompressedBytes;
	}

	int32 DecompressBlock(TConstArrayView<uint8> Block, TArrayView<uint8> Dest, TConstArrayView<uint8> Dictionary)
	{
		const char* Source = reinterpret_cast<const char*>(Block.GetData());
		char* Destination = reinterpret_cast<char*>(Dest.GetData());

		if (Dictionary.Num() > 0)
		{
			return LZ4_decompress_safe_usingDict(Source, Destination, Block.Num(), Dest.Num(), reinterpret_cast<const char*>(Dictionary.GetData()), Dictionary.Num());
		}

		return LZ4_decompress_safe(Source, Destination, Block.Num(), Dest.Num());
	}

	int32 FramePacket(TConstArrayView<uint8> Packet, int32 PacketBits, int32 MaxFramedBits, TArrayView<uint8> Output, TConstArrayView<uint8> CompressedHeader,
						uint8 RawFrameByte, TFunctionRef<int32(TArrayView<uint8>)> Compress)
	{
		const int32 RawFramedBits = FrameBits + PacketBits;
		const int32 HeaderBytes = CompressedHeader.Num();

		if (Output.Num() >= HeaderBytes + LZ4_COMPRESSBOUND(Packet.Num()))
		{
			const int32 CompressedBytes = Compress(Output.RightChop(HeaderBytes));
			const int32 CompressedFramedBits = (HeaderBytes + CompressedBytes) * 8;

			if (CompressedBytes > 0 && CompressedFramedBits < RawFramedBits && CompressedFramedBits <= MaxFramedBits)
			{
				FMemory::Memcpy(Output.GetData(), CompressedHeader.GetData(), HeaderBytes);

				return CompressedFramedBits;
			}
		}

		if (RawFramedBits > MaxFramedBits || Packet.Num() + 1 > Output.Num())
		{
			return 0;
		}

		Output[0] = RawFrameByte;
		FMemory::Memcpy(Output.GetData() + 1, Packet.GetData(), Packet.Num());

		return RawFramedBits;
	}

	static int32 CompressPacket(FScopedCodecState& CodecState, const FBlockCodecSettings& Settings, TConstArrayView<uint8> Packet, TArrayView<uint8> Dest)
	{
		const FLZ4DictionaryIndex* Dictionary = Settings.EncoderIndex.Get();
		FLZ4CompressDictionary CompressDictionary;

		if (Settings.Kind == ELZ4CodecKind::LZ4HCDict)
		{
			if (Dictionary == nullptr || !Dictionary->HCStream.IsValid())
			{
				return 0;
			}

			CompressDictionary.HCStream = Dictionary->HCStream.Get();

			return CompressBlock(CodecState, ELZ4Encoder::HC, Settings.HCLevel, CompressDictionary, Packet, Dest);
		}

		if (Settings.Kind == ELZ4CodecKind::LZ4Dict)
		{
			if (Dictionary == nullptr || !Dictionary->FastStream.IsValid())
			{
				return 0;
			}

			CompressDictionary.FastStream = Dictionary->FastStream.Get();
		}

		return CompressBlock(CodecState, ELZ4Encoder::Fast, 0, CompressDictionary, Packet, Dest);
	}

	static int32 DecompressPacket(const FBlockCodecSettings& Settings, TConstArrayView<uint8> Payload, TArrayView<uint8> Dest)
	{
		TConstArrayView<uint8> Dictionary;

		if (UsesDictionary(Settings.Kind))
		{
			if (!Settings.Dictionary.IsValid())
			{
				return 0;
			}

			Dictionary = Settings.Dictionary->Content;
		}

		return DecompressBlock(Payload, Dest, Dictionary);
	}

	static bool DecodePacketInto(const FBlockCodecSettings& Settings, TConstArrayView<uint8> Packet, int32 PacketBits, TArrayView<uint8> Scratch, TConstArrayView<uint8>& OutPacket,
									int32& OutPacketBits, bool& bOutCompressed)
	{
		bOutCompressed = false;

		if (IsHistoryKind(Settings.Kind) || PacketBits < FrameBits || Packet.Num() <= 0 || !IsValidFrameByte(Packet[0], false))
		{
			return false;
		}

		if (GetFrameKind(Packet[0]) != EFrameKind::Raw && (PacketBits % 8) != 0)
		{
			return false;
		}

		if (GetFrameKind(Packet[0]) == EFrameKind::Raw)
		{
			OutPacket = Packet.RightChop(1);
			OutPacketBits = PacketBits - FrameBits;

			return true;
		}

		if (Packet.Num() < 2)
		{
			return false;
		}

		const int32 DecodedBytes = DecompressPacket(Settings, Packet.RightChop(1), Scratch);

		if (DecodedBytes <= 0)
		{
			return false;
		}

		OutPacket = Scratch.Left(DecodedBytes);
		OutPacketBits = (DecodedBytes * 8) - ((Packet[0] & FramePaddingMask) >> FramePaddingShift);
		bOutCompressed = true;

		return true;
	}

	enum class EProfileField : uint8
	{
		Name,
		Codec,
		ServerToClientDictionary,
		ClientToServerDictionary,
		HCLevel,
		SenderBufferBytes,
		LZ4Index,
		LZ4WindowBytes,
		MaxPendingBytes,
		MaxPendingPackets,
	};

	static constexpr uint8 KindBit(ELZ4CodecKind Kind)
	{
		return static_cast<uint8>(1u << static_cast<uint8>(Kind));
	}

	static constexpr uint8 AllKinds = 0x1F;
	static constexpr uint8 DictionaryKinds = KindBit(ELZ4CodecKind::LZ4Dict) | KindBit(ELZ4CodecKind::LZ4HCDict);
	static constexpr uint8 HistoryKinds = KindBit(ELZ4CodecKind::LZ4HCHist) | KindBit(ELZ4CodecKind::LZ4Hist);

	/** Maps a configuration key to a profile field and the codec kinds that accept it. */
	struct FProfileFieldInfo
	{
		const TCHAR* Name;
		EProfileField Field;

		/** Bit mask of codec kinds that accept this field. */
		uint8 Kinds;
	};

	static const FProfileFieldInfo ProfileFields[] =
	{
		{ TEXT("Name"), EProfileField::Name, AllKinds },
		{ TEXT("Codec"), EProfileField::Codec, AllKinds },
		{ TEXT("ServerToClientDictionary"), EProfileField::ServerToClientDictionary, DictionaryKinds },
		{ TEXT("ClientToServerDictionary"), EProfileField::ClientToServerDictionary, DictionaryKinds },
		{ TEXT("HCLevel"), EProfileField::HCLevel, KindBit(ELZ4CodecKind::LZ4HCDict) | KindBit(ELZ4CodecKind::LZ4HCHist) },
		{ TEXT("SenderBufferBytes"), EProfileField::SenderBufferBytes, HistoryKinds },
		{ TEXT("LZ4Index"), EProfileField::LZ4Index, KindBit(ELZ4CodecKind::LZ4Hist) },
		{ TEXT("LZ4WindowBytes"), EProfileField::LZ4WindowBytes, KindBit(ELZ4CodecKind::LZ4Hist) },
		{ TEXT("MaxPendingBytes"), EProfileField::MaxPendingBytes, HistoryKinds },
		{ TEXT("MaxPendingPackets"), EProfileField::MaxPendingPackets, HistoryKinds },
	};

	static bool SplitProfileEntry(const FString& Entry, TArray<TPair<FString, FString>>& OutFields)
	{
		const FString Body = Entry.TrimStartAndEnd();

		if (Body.Len() < 2 || Body[0] != TEXT('(') || Body[Body.Len() - 1] != TEXT(')'))
		{
			return false;
		}

		TArray<FString> Parts;

		Body.Mid(1, Body.Len() - 2).ParseIntoArray(Parts, TEXT(","), true);

		for (const FString& Part : Parts)
		{
			FString Key;
			FString Value;

			if (!Part.Split(TEXT("="), &Key, &Value))
			{
				return false;
			}

			Key.TrimStartAndEndInline();
			Value.TrimStartAndEndInline();
			Value.TrimQuotesInline();

			if (Key.IsEmpty())
			{
				return false;
			}

			OutFields.Emplace(MoveTemp(Key), MoveTemp(Value));
		}

		return OutFields.Num() > 0;
	}

	static bool TryParseWholeNumber(const FString& Value, int64& OutValue)
	{
		const int32 FirstDigit = Value.StartsWith(TEXT("-")) ? 1 : 0;

		if (Value.Len() <= FirstDigit || Value.Len() > 18)
		{
			return false;
		}

		for (int32 CharIdx = FirstDigit; CharIdx < Value.Len(); CharIdx++)
		{
			if (!FChar::IsDigit(Value[CharIdx]))
			{
				return false;
			}
		}

		OutValue = FCString::Atoi64(*Value);

		return true;
	}

	static FCodecProfilePtr MakeBuiltInProfile(ELZ4CodecKind Kind)
	{
		LLM_SCOPE_BYTAG(PacketCompressionLZ4);
		TSharedRef<FCodecProfile, ESPMode::ThreadSafe> Profile = MakeShared<FCodecProfile, ESPMode::ThreadSafe>();

		Profile->Name = GetKindName(Kind);
		Profile->Codec = FPacketCompressionCodecId(Profile->Name);
		Profile->Kind = Kind;
		Profile->bBuiltIn = true;
		Profile->MaxPendingBytes = MaxPendingBytesLimit;

		return Profile;
	}
}

namespace UE::Net::LZ4PacketCodec
{
	static_assert(PacketCompression::GetEncodeScratchBytes(MAX_PACKET_SIZE) == Private::HistoryFrameHeaderBytes + LZ4_COMPRESSBOUND(MAX_PACKET_SIZE),
					"GetEncodeScratchBytes must follow LZ4_COMPRESSBOUND and the largest frame header without VerifyHistory, which frames packets near the largest raw.");

	static_assert(UE_ARRAY_COUNT(Private::KindNames) == static_cast<int32>(ELZ4CodecKind::LZ4Hist) + 1, "One name per kind.");

	FScopedCodecState::FScopedCodecState(Private::FCodecResources& InResources, int32 InScratchBytes)
		: Resources(InResources)
		, ScratchBytes(InScratchBytes)
		, State(InResources.TakeCodecState(InScratchBytes))
	{
	}

	FScopedCodecState::~FScopedCodecState()
	{
		Resources.ReturnCodecState(State);
	}

	TArrayView<uint8> FScopedCodecState::GetScratch() const
	{
		return TArrayView<uint8>(State->Scratch).Left(ScratchBytes);
	}

	FCodecResourcesRef MakeCodecResources()
	{
		LLM_SCOPE_BYTAG(PacketCompressionLZ4);

		return MakeShared<Private::FCodecResources, ESPMode::ThreadSafe>();
	}

	FCodecResourcesRef GetCodecResources()
	{
		check(Private::RegisteredResources != nullptr);

		return Private::RegisteredResources->AsShared();
	}

	void AddPacketCompressionUser()
	{
		check(Private::RegisteredResources != nullptr);

		Private::RegisteredResources->AddUser();
	}

	void RemovePacketCompressionUser()
	{
		// A connection may close after the module has unregistered its codecs.
		if (Private::RegisteredResources != nullptr)
		{
			Private::RegisteredResources->RemoveUser();
		}
	}

	FCodecProfilePtr ParseCodecProfile(const FString& Entry)
	{
		using namespace UE::Net::LZ4PacketCodec::Private;

		auto Reject = [&Entry](const FString& Reason)
			{
				UE_LOGF(LogNet, Warning, "Ignoring [LZ4PacketCompression] Profiles entry %ls: %ls", *Reason, *Entry);

				return FCodecProfilePtr();
			};

		auto FindField = [](TConstArrayView<TPair<FString, FString>> Fields, const TCHAR* Name)
			{
				return Fields.FindByPredicate([Name](const TPair<FString, FString>& Field)
					{
						return Field.Key == Name;
					});
			};

		TArray<TPair<FString, FString>> Fields;

		if (!SplitProfileEntry(Entry, Fields))
		{
			return Reject(TEXT("which is not a list of Field=Value in parentheses"));
		}

		const TPair<FString, FString>* NameField = FindField(Fields, TEXT("Name"));
		const TPair<FString, FString>* KindField = FindField(Fields, TEXT("Codec"));

		if (NameField == nullptr || NameField->Value.IsEmpty())
		{
			return Reject(TEXT("which has no Name"));
		}

		if (!NameField->Value.StartsWith(ProfileNamePrefix, ESearchCase::CaseSensitive) || NameField->Value.Len() <= FCString::Strlen(ProfileNamePrefix))
		{
			return Reject(FString::Printf(TEXT("whose Name does not start with %s"), ProfileNamePrefix));
		}

		if (!FPacketCompressionCodecId::IsValidName(NameField->Value))
		{
			return Reject(TEXT("whose Name is not a valid codec name"));
		}

		// Mode entries cannot represent names containing whitespace or delimiters.
		for (const TCHAR NameChar : NameField->Value)
		{
			if (FChar::IsWhitespace(NameChar) || FCString::Strchr(TEXT(",()=\""), NameChar) != nullptr)
			{
				return Reject(TEXT("whose Name holds whitespace or one of , ( ) = \""));
			}
		}

		if (KindField == nullptr)
		{
			return Reject(TEXT("which has no Codec"));
		}

		int32 KindIndex = 0;

		while (KindIndex < UE_ARRAY_COUNT(KindNames) && KindField->Value != KindNames[KindIndex])
		{
			KindIndex++;
		}

		if (KindIndex == UE_ARRAY_COUNT(KindNames))
		{
			return Reject(TEXT("whose Codec is not LZ4, LZ4Dict, LZ4HCDict, LZ4HCHist or LZ4Hist"));
		}

		LLM_SCOPE_BYTAG(PacketCompressionLZ4);
		TSharedRef<FCodecProfile, ESPMode::ThreadSafe> Profile = MakeShared<FCodecProfile, ESPMode::ThreadSafe>();
		const ELZ4CodecKind Kind = static_cast<ELZ4CodecKind>(KindIndex);
		uint32 SeenFields = 0;

		Profile->Name = NameField->Value;
		Profile->Codec = FPacketCompressionCodecId(Profile->Name);
		Profile->Kind = Kind;

		for (const TPair<FString, FString>& Field : Fields)
		{
			const FProfileFieldInfo* Info = Algo::FindByPredicate(ProfileFields, [&Field](const FProfileFieldInfo& Candidate)
				{
					return Field.Key == Candidate.Name;
				});

			if (Info == nullptr || (Info->Kinds & KindBit(Kind)) == 0)
			{
				return Reject(FString::Printf(TEXT("with field %s, which a %s profile does not take"), *Field.Key, GetKindName(Kind)));
			}

			const uint32 FieldBit = 1u << static_cast<uint32>(Info->Field);

			if ((SeenFields & FieldBit) != 0)
			{
				return Reject(FString::Printf(TEXT("which lists field %s more than once"), Info->Name));
			}

			SeenFields |= FieldBit;

			if (Info->Field == EProfileField::Name || Info->Field == EProfileField::Codec)
			{
				continue;
			}

			if (Info->Field == EProfileField::ServerToClientDictionary || Info->Field == EProfileField::ClientToServerDictionary)
			{
				if (Field.Value.IsEmpty())
				{
					return Reject(FString::Printf(TEXT("whose field %s is empty"), Info->Name));
				}

				const EPacketCompressionDirection Direction = Info->Field == EProfileField::ServerToClientDictionary ? EPacketCompressionDirection::ServerToClient :
																EPacketCompressionDirection::ClientToServer;

				Profile->DictionaryPaths[static_cast<uint8>(Direction)] = Field.Value;

				continue;
			}

			if (Info->Field == EProfileField::LZ4Index)
			{
				const bool bTrue = Field.Value == TEXT("True") || Field.Value == TEXT("1");

				if (!bTrue && Field.Value != TEXT("False") && Field.Value != TEXT("0"))
				{
					return Reject(TEXT("whose field LZ4Index is not True or False"));
				}

				Profile->LZ4Index = bTrue;

				continue;
			}

			int64 Value = 0;

			if (!TryParseWholeNumber(Field.Value, Value))
			{
				return Reject(FString::Printf(TEXT("whose field %s is not a whole number"), Info->Name));
			}

			switch (Info->Field)
			{
			case EProfileField::HCLevel:
				Profile->HCLevel = static_cast<int32>(FMath::Clamp<int64>(Value, LZ4HC_CLEVEL_MIN, LZ4HC_CLEVEL_MAX));
				break;

			case EProfileField::SenderBufferBytes:
				Profile->SenderBufferBytes = static_cast<int32>(FMath::Clamp<int64>(Value, Kind == ELZ4CodecKind::LZ4HCHist ? MinHCSenderBufferBytes : MinFastSenderBufferBytes,
																						MaxSenderBufferBytes));
				break;

			case EProfileField::LZ4WindowBytes:
				Profile->LZ4WindowBytes = static_cast<int32>(FMath::Clamp<int64>(Value, 1, MaxWindowBytes));
				break;

			case EProfileField::MaxPendingBytes:
				Profile->MaxPendingBytes = static_cast<int32>(FMath::Clamp<int64>(Value, MinPendingBytes, MaxPendingBytesLimit));
				break;

			case EProfileField::MaxPendingPackets:
				Profile->MaxPendingPackets = static_cast<int32>(FMath::Clamp<int64>(Value, 1, MaxPendingPacketsLimit));
				break;

			default:
				checkNoEntry();
				break;
			}
		}

		return Profile;
	}

	FCodecProfilePtr FindCodecProfile(FPacketCompressionCodecId Codec)
	{
		return Private::RegisteredResources != nullptr ? Private::RegisteredResources->FindProfile(Codec) : nullptr;
	}

	FBlockCodecSettings MakeBlockCodecSettings(const FCodecProfile& Profile, EPacketCompressionDirection Direction, ECodecEnd End)
	{
		FBlockCodecSettings Settings;

		Settings.Kind = Profile.Kind;
		Settings.HCLevel = FMath::Clamp(Profile.HCLevel.Get(Private::DictionaryDefaultHCLevel), LZ4HC_CLEVEL_MIN, LZ4HC_CLEVEL_MAX);

		if (!UsesDictionary(Profile.Kind) || Private::RegisteredResources == nullptr)
		{
			return Settings;
		}

		if (End == ECodecEnd::Encoder)
		{
			Settings.EncoderIndex = Private::RegisteredResources->GetDictionaryIndex(Profile, Direction);
			Settings.Dictionary = Settings.EncoderIndex.IsValid() ? Settings.EncoderIndex->Dictionary : nullptr;
		}
		else
		{
			Settings.Dictionary = Private::RegisteredResources->GetDictionary(Profile, Direction);
		}

		return Settings;
	}

	int32 EncodePacket(const FBlockCodecSettings& Settings, TConstArrayView<uint8> Packet, int32 PacketBits, int32 MaxFramedBits, FScopedCodecState& CodecState,
						TArrayView<uint8> Output, bool& bOutCompressed)
	{
		using namespace UE::Net::LZ4PacketCodec::Private;

		const int32 PacketBytes = FMath::DivideAndRoundUp(PacketBits, 8);

		bOutCompressed = false;

		if (IsHistoryKind(Settings.Kind) || PacketBits <= 0 || PacketBytes > Packet.Num())
		{
			return 0;
		}

		const TConstArrayView<uint8> PacketData = Packet.Left(PacketBytes);
		const uint8 CompressedHeader[] = { static_cast<uint8>(EFrameKind::Block) };
		const int32 FramedBits = FramePacket(PacketData, PacketBits, MaxFramedBits, Output, CompressedHeader, static_cast<uint8>(EFrameKind::Raw),
												[&CodecState, &Settings, PacketData](TArrayView<uint8> Dest)
												{
													return CompressPacket(CodecState, Settings, PacketData, Dest);
												});

		bOutCompressed = FramedBits > 0 && GetFrameKind(Output[0]) == EFrameKind::Block;

		if (bOutCompressed)
		{
			Output[0] |= static_cast<uint8>(((PacketBytes * 8) - PacketBits) << FramePaddingShift);
		}

		return FramedBits;
	}

	bool DecodePacket(const FBlockCodecSettings& Settings, TConstArrayView<uint8> Packet, int32 PacketBits, FScopedCodecState& CodecState, TConstArrayView<uint8>& OutPacket,
						int32& OutPacketBits, bool& bOutCompressed)
	{
		return Private::DecodePacketInto(Settings, Packet, PacketBits, CodecState.GetScratch(), OutPacket, OutPacketBits, bOutCompressed);
	}

	/** Encodes independent LZ4 blocks with an optional static dictionary. */
	class FLZ4PacketEncoder final : public PacketCompression::IPacketEncoder
	{
	public:
		FLZ4PacketEncoder(FCodecResourcesRef InResources, FBlockCodecSettings&& InSettings)
			: Resources(MoveTemp(InResources))
			, Settings(MoveTemp(InSettings))
		{
		}

		/** Returns the frame size in bits, or zero if encoding fails. Storage flags are unused for independent blocks. */
		virtual int32 EncodeOutgoingPacket(TConstArrayView<uint8> Packet, int32 PacketBits, int32 MaxFramedBits, bool bMayStore, TArrayView<uint8> Output,
											bool& bOutCompressed, bool& bOutHistory, bool& bOutNoStore) override
		{
			FScopedCodecState CodecState(*Resources, 0);

			bOutHistory = false;
			bOutNoStore = false;

			return EncodePacket(Settings, Packet, PacketBits, MaxFramedBits, CodecState, Output, bOutCompressed);
		}

	private:
		FCodecResourcesRef Resources;
		FBlockCodecSettings Settings;
	};

	/** Decodes independent LZ4 blocks with an optional static dictionary. */
	class FLZ4PacketDecoder final : public PacketCompression::IPacketDecoder
	{
	public:
		explicit FLZ4PacketDecoder(FBlockCodecSettings&& InSettings)
			: Settings(MoveTemp(InSettings))
		{
		}

		/** Returns raw payloads in place and decompresses blocks into Scratch. */
		virtual PacketCompression::EPacketHistoryDecodeResult DecodeIncomingPacket(int32 LastPacketId, TConstArrayView<uint8> Packet, int32 PacketBits, TArrayView<uint8> Scratch,
																TConstArrayView<uint8>& OutPacket, int32& OutPacketBits, bool& bOutCompressed, bool& bOutHistory) override
		{
			bOutHistory = false;

			return Private::DecodePacketInto(Settings, Packet, PacketBits, Scratch, OutPacket, OutPacketBits, bOutCompressed) ?
					PacketCompression::EPacketHistoryDecodeResult::Ok : PacketCompression::EPacketHistoryDecodeResult::Malformed;
		}

	private:
		FBlockCodecSettings Settings;
	};

	static TUniquePtr<PacketCompression::IPacketEncoder> MakeLZ4Encoder(FPacketCompressionCodecId Codec, EPacketCompressionDirection Direction, bool bRecordStats)
	{
		FCodecResourcesRef Resources = GetCodecResources();
		const FCodecProfilePtr Profile = Resources->FindProfile(Codec);

		if (!ensureMsgf(Profile.IsValid(), TEXT("No LZ4 packet compression profile for codec %s."), *LexToString(Codec)))
		{
			return nullptr;
		}

		if (IsHistoryKind(Profile->Kind))
		{
			LLM_SCOPE_BYTAG(PacketCompressionLZ4);

			return MakeUnique<FPacketHistoryEncoder>(MoveTemp(Resources), MakeHistoryEncoderSettings(*Profile), bRecordStats);
		}

		FBlockCodecSettings Settings = MakeBlockCodecSettings(*Profile, Direction, ECodecEnd::Encoder);
		LLM_SCOPE_BYTAG(PacketCompressionLZ4);

		return MakeUnique<FLZ4PacketEncoder>(MoveTemp(Resources), MoveTemp(Settings));
	}

	static TUniquePtr<PacketCompression::IPacketDecoder> MakeLZ4Decoder(FPacketCompressionCodecId Codec, EPacketCompressionDirection Direction, bool bRecordStats)
	{
		const FCodecProfilePtr Profile = GetCodecResources()->FindProfile(Codec);

		if (!ensureMsgf(Profile.IsValid(), TEXT("No LZ4 packet compression profile for codec %s."), *LexToString(Codec)))
		{
			return nullptr;
		}

		if (IsHistoryKind(Profile->Kind))
		{
			LLM_SCOPE_BYTAG(PacketCompressionLZ4);

			return MakeUnique<FPacketHistoryDecoder>(GetHistoryDecoderBytes(*Profile, Direction), bRecordStats);
		}

		FBlockCodecSettings Settings = MakeBlockCodecSettings(*Profile, Direction, ECodecEnd::Decoder);
		LLM_SCOPE_BYTAG(PacketCompressionLZ4);

		return MakeUnique<FLZ4PacketDecoder>(MoveTemp(Settings));
	}

	/** Checks whether the codec is usable in this direction, loading its dictionary on demand. */
	static bool IsLZ4CodecUsable(FPacketCompressionCodecId Codec, EPacketCompressionDirection Direction)
	{
		const FCodecProfilePtr Profile = FindCodecProfile(Codec);

		return Profile.IsValid() && (!UsesDictionary(Profile->Kind) || Private::RegisteredResources->GetDictionary(*Profile, Direction).IsValid());
	}

	static void ReleaseLZ4ResourcesIfUnused()
	{
		if (Private::RegisteredResources != nullptr)
		{
			Private::RegisteredResources->ReleaseIfUnused();
		}
	}

	static bool RegisterCodecProfile(const FCodecProfilePtr& Profile)
	{
		check(Private::RegisteredResources != nullptr);

		PacketCompression::FPacketCodecRegistration Registration;

		Registration.MakeEncoder = &MakeLZ4Encoder;
		Registration.MakeDecoder = &MakeLZ4Decoder;
		Registration.IsUsable = &IsLZ4CodecUsable;
		Registration.AddResourceUser = &AddPacketCompressionUser;
		Registration.RemoveResourceUser = &RemovePacketCompressionUser;
		Registration.ReleaseResourcesIfUnused = &ReleaseLZ4ResourcesIfUnused;
		Registration.ReservedBits = Private::FrameBits;
		Registration.bNeedsPacketNotices = IsHistoryKind(Profile->Kind);
		Registration.bNeedsConnectionPackets = Registration.bNeedsPacketNotices;

		if (PacketCompression::RegisterPacketCodec(Profile->Name, Registration) != Profile->Codec)
		{
			return false;
		}

		Private::RegisteredResources->AddProfile(Profile);

		return true;
	}

	void RegisterLZ4PacketCodecs(const FCodecResourcesRef& Resources)
	{
		check(Private::RegisteredResources == nullptr);

		Private::RegisteredResources = &Resources.Get();

		for (ELZ4CodecKind Kind : Private::BuiltInKinds)
		{
			RegisterCodecProfile(Private::MakeBuiltInProfile(Kind));
		}

		TArray<FString> Entries;
		TArray<FCodecProfilePtr> Profiles;

		if (GConfig != nullptr)
		{
			GConfig->GetArray(Private::ProfileConfigSection, TEXT("Profiles"), Entries, GEngineIni);
		}

		for (const FString& Entry : Entries)
		{
			FCodecProfilePtr Profile = ParseCodecProfile(Entry);

			if (!Profile.IsValid())
			{
				continue;
			}

			FCodecProfilePtr* EarlierProfile = Profiles.FindByPredicate([&Profile](const FCodecProfilePtr& Candidate)
				{
					return Candidate->Codec == Profile->Codec;
				});

			if (EarlierProfile != nullptr && !(*EarlierProfile)->Name.Equals(Profile->Name, ESearchCase::CaseSensitive))
			{
				UE_LOGF(LogNet, Warning, "Ignoring [LZ4PacketCompression] Profiles entry %ls, whose Name differs from profile %ls only in case, which gives the same codec ID.",
						*Profile->Name, *(*EarlierProfile)->Name);
			}
			else if (EarlierProfile != nullptr)
			{
				UE_LOGF(LogNet, Warning, "[LZ4PacketCompression] Profiles lists profile %ls more than once. Its last entry is used.", *Profile->Name);

				*EarlierProfile = MoveTemp(Profile);
			}
			else
			{
				Profiles.Add(MoveTemp(Profile));
			}
		}

		for (const FCodecProfilePtr& Profile : Profiles)
		{
			RegisterCodecProfile(Profile);
		}
	}

	void UnregisterLZ4PacketCodecs()
	{
		check(Private::RegisteredResources != nullptr);

		for (FPacketCompressionCodecId Codec : Private::RegisteredResources->RemoveAllProfiles())
		{
			PacketCompression::UnregisterPacketCodec(Codec);
		}

		Private::RegisteredResources = nullptr;
	}

	FString GetDictionaryFilePath(const FString& ConfiguredPath)
	{
		int32 VolumeEnd = INDEX_NONE;
		int32 FirstSlash = INDEX_NONE;
		int32 FirstBackslash = INDEX_NONE;
		const bool bHasVolume = ConfiguredPath.FindChar(TEXT(':'), VolumeEnd) && VolumeEnd > 0 &&
								(!ConfiguredPath.FindChar(TEXT('/'), FirstSlash) || FirstSlash > VolumeEnd) &&
								(!ConfiguredPath.FindChar(TEXT('\\'), FirstBackslash) || FirstBackslash > VolumeEnd);

		return bHasVolume || !FPaths::IsRelative(ConfiguredPath) ? ConfiguredPath : FPaths::Combine(FPaths::ProjectDir(), ConfiguredPath);
	}

#if WITH_DEV_AUTOMATION_TESTS
	static FPacketCompressionCodecId RegisterParsedProfileForTests(const FCodecProfilePtr& Profile)
	{
		return Profile.IsValid() && RegisterCodecProfile(Profile) ? Profile->Codec : FPacketCompressionCodecId::Default;
	}

	FPacketCompressionCodecId RegisterCodecProfileForTests(const FString& Entry)
	{
		return RegisterParsedProfileForTests(ParseCodecProfile(Entry));
	}

	FPacketCompressionCodecId RegisterCodecProfileForTests(const FString& Entry, TConstArrayView<uint8> ServerToClientDictionary, TConstArrayView<uint8> ClientToServerDictionary)
	{
		const FCodecProfilePtr ParsedProfile = ParseCodecProfile(Entry);

		if (!ParsedProfile.IsValid())
		{
			return FPacketCompressionCodecId::Default;
		}

		LLM_SCOPE_BYTAG(PacketCompressionLZ4);
		TSharedRef<FCodecProfile, ESPMode::ThreadSafe> Profile = MakeShared<FCodecProfile, ESPMode::ThreadSafe>(*ParsedProfile);

		Profile->DictionaryContentForTests[static_cast<uint8>(EPacketCompressionDirection::ServerToClient)].Emplace(ServerToClientDictionary);
		Profile->DictionaryContentForTests[static_cast<uint8>(EPacketCompressionDirection::ClientToServer)].Emplace(ClientToServerDictionary);

		return RegisterParsedProfileForTests(Profile);
	}

	void UnregisterCodecProfileForTests(FPacketCompressionCodecId Codec)
	{
		PacketCompression::UnregisterPacketCodec(Codec);
		GetCodecResources()->RemoveProfile(Codec);
	}

	FResourcesForTests GetResourcesForTests()
	{
		return GetCodecResources()->GetForTests();
	}
#endif

	FPacketCompressionCodecId LZ4()
	{
		static const FPacketCompressionCodecId Codec(Private::GetKindName(ELZ4CodecKind::LZ4));

		return Codec;
	}

	FPacketCompressionCodecId LZ4HCHistory()
	{
		static const FPacketCompressionCodecId Codec(Private::GetKindName(ELZ4CodecKind::LZ4HCHist));

		return Codec;
	}

	FPacketCompressionCodecId LZ4History()
	{
		static const FPacketCompressionCodecId Codec(Private::GetKindName(ELZ4CodecKind::LZ4Hist));

		return Codec;
	}
}
