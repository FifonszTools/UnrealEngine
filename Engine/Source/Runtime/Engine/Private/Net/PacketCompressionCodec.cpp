// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Net/PacketCompressionCodec.h"

#include "Async/Mutex.h"
#include "Async/UniqueLock.h"
#include "Containers/Array.h"
#include "Containers/ContainerAllocationPolicies.h"
#include "Containers/Map.h"
#include "Containers/UnrealString.h"
#include "EngineLogs.h"
#include "Hash/xxhash.h"
#include "Misc/AssertionMacros.h"
#include "Misc/Char.h"
#include "Misc/CString.h"
#include "Net/PacketCompression.h"

namespace UE::Net::PacketCompression::Private
{
	struct FRegisteredPacketCodec
	{
		/** Name the codec was registered under, used for config lookup and logging. */
		FString Name;

		FPacketCodecRegistration Registration;
	};

	struct FPacketCodecRegistry
	{
		UE::FMutex Mutex;
		TMap<FPacketCompressionCodecId, FRegisteredPacketCodec> Codecs;
	};

	/** Constructed on first use because codecs may register during static initialization. */
	static FPacketCodecRegistry& GetPacketCodecRegistry()
	{
		static FPacketCodecRegistry Registry;

		return Registry;
	}
}

namespace UE::Net
{
	FPacketCompressionCodecId::FPacketCompressionCodecId(FStringView Name)
	{
		check(IsValidName(Name));

		TArray<uint8, TInlineAllocator<64>> LowercaseName;

		LowercaseName.Reserve(Name.Len());

		for (TCHAR Char : Name)
		{
			LowercaseName.Add(static_cast<uint8>(FChar::ToLower(Char)));
		}

		Value = static_cast<uint32>(FXxHash64::HashBuffer(LowercaseName.GetData(), LowercaseName.Num()).Hash);
	}

	FString LexToString(FPacketCompressionCodecId Codec)
	{
		using namespace UE::Net::PacketCompression::Private;

		if (Codec == FPacketCompressionCodecId::Default)
		{
			return TEXT("Default");
		}

		if (Codec == FPacketCompressionCodecId::None)
		{
			return TEXT("None");
		}

		{
			FPacketCodecRegistry& Registry = GetPacketCodecRegistry();
			UE::TUniqueLock Lock(Registry.Mutex);

			if (const FRegisteredPacketCodec* RegisteredCodec = Registry.Codecs.Find(Codec))
			{
				return RegisteredCodec->Name;
			}
		}

		return FString::Printf(TEXT("0x%08X"), Codec.GetWireValue());
	}

	bool LexTryParseString(FPacketCompressionCodecId& OutCodec, const TCHAR* Buffer)
	{
		if (FCString::Stricmp(Buffer, TEXT("Default")) == 0)
		{
			OutCodec = FPacketCompressionCodecId::Default;

			return true;
		}

		if (FCString::Stricmp(Buffer, TEXT("None")) == 0)
		{
			OutCodec = FPacketCompressionCodecId::None;

			return true;
		}

		const TOptional<FPacketCompressionCodecId> Codec = PacketCompression::FindPacketCodecByName(Buffer);

		if (Codec.IsSet())
		{
			OutCodec = Codec.GetValue();
		}

		return Codec.IsSet();
	}
}

namespace UE::Net::PacketCompression
{
	FPacketCompressionCodecId RegisterPacketCodec(FStringView Name, const FPacketCodecRegistration& Registration)
	{
		using namespace UE::Net::PacketCompression::Private;

		const FString NameString(Name);

		if (!ensureMsgf(FPacketCompressionCodecId::IsValidName(Name), TEXT("Packet compression codec '%s' cannot be registered: a codec name is ASCII, and not empty."), *NameString))
		{
			return FPacketCompressionCodecId::Default;
		}

		if (NameString.Equals(TEXT("Default"), ESearchCase::IgnoreCase) || NameString.Equals(TEXT("None"), ESearchCase::IgnoreCase))
		{
			UE_LOGF(LogNet, Error, "Packet compression codec '%ls' cannot be registered: Default and None name the built-in codecs.", *NameString);

			return FPacketCompressionCodecId::Default;
		}

		const FPacketCompressionCodecId Codec(Name);

		if (!ensureMsgf(!Registration.bFramesPackets || (Registration.MakeEncoder != nullptr && Registration.MakeDecoder != nullptr),
						TEXT("Packet compression codec %s frames packets, so it needs an encoder and a decoder."), *NameString) ||
			!ensureMsgf((Registration.AddResourceUser == nullptr) == (Registration.RemoveResourceUser == nullptr),
						TEXT("Packet compression codec %s must give both AddResourceUser and RemoveResourceUser, or neither."), *NameString) ||
			!ensureMsgf(!Codec.IsBuiltIn(), TEXT("Packet compression codec '%s' cannot be registered: its ID 0x%08X is the ID of codec %s."), *NameString,
						Codec.GetWireValue(), Codec == FPacketCompressionCodecId::Default ? TEXT("Default") : TEXT("None")))
		{
			return FPacketCompressionCodecId::Default;
		}

		FString RegisteredName;

		{
			FPacketCodecRegistry& Registry = GetPacketCodecRegistry();
			UE::TUniqueLock Lock(Registry.Mutex);

			if (const FRegisteredPacketCodec* RegisteredCodec = Registry.Codecs.Find(Codec))
			{
				RegisteredName = RegisteredCodec->Name;
			}
			else
			{
				Registry.Codecs.Add(Codec, FRegisteredPacketCodec{ NameString, Registration });

				return Codec;
			}
		}

		if (!RegisteredName.Equals(NameString, ESearchCase::IgnoreCase))
		{
			UE_LOGF(LogNet, Error, "Packet compression codec '%ls' cannot be registered: its ID 0x%08X is the ID of codec '%ls'.", *NameString, Codec.GetWireValue(), *RegisteredName);
		}
		else
		{
			UE_LOGF(LogNet, Error, "Packet compression codec '%ls' cannot be registered: codec '%ls' is registered already.", *NameString, *RegisteredName);
		}

		return FPacketCompressionCodecId::Default;
	}

	void UnregisterPacketCodec(FPacketCompressionCodecId Codec)
	{
		using namespace UE::Net::PacketCompression::Private;

		FPacketCodecRegistry& Registry = GetPacketCodecRegistry();
		UE::TUniqueLock Lock(Registry.Mutex);

		Registry.Codecs.Remove(Codec);
	}

	TOptional<FPacketCodecRegistration> FindPacketCodec(FPacketCompressionCodecId Codec)
	{
		using namespace UE::Net::PacketCompression::Private;

		FPacketCodecRegistry& Registry = GetPacketCodecRegistry();
		UE::TUniqueLock Lock(Registry.Mutex);
		const FRegisteredPacketCodec* RegisteredCodec = Registry.Codecs.Find(Codec);

		return RegisteredCodec != nullptr ? TOptional<FPacketCodecRegistration>(RegisteredCodec->Registration) : TOptional<FPacketCodecRegistration>();
	}

	TOptional<FPacketCompressionCodecId> FindPacketCodecByName(FStringView Name)
	{
		using namespace UE::Net::PacketCompression::Private;

		if (!FPacketCompressionCodecId::IsValidName(Name))
		{
			return TOptional<FPacketCompressionCodecId>();
		}

		const FPacketCompressionCodecId Codec(Name);
		FPacketCodecRegistry& Registry = GetPacketCodecRegistry();
		UE::TUniqueLock Lock(Registry.Mutex);
		const FRegisteredPacketCodec* RegisteredCodec = Registry.Codecs.Find(Codec);

		// Verify the name itself matches in case a different name hashes to the same codec ID.
		return RegisteredCodec != nullptr && FStringView(RegisteredCodec->Name).Equals(Name, ESearchCase::IgnoreCase) ? TOptional<FPacketCompressionCodecId>(Codec) :
				TOptional<FPacketCompressionCodecId>();
	}

	TUniquePtr<IPacketEncoder> MakePacketEncoder(FPacketCompressionCodecId Codec, EPacketCompressionDirection Direction, bool bRecordStats)
	{
		const TOptional<FPacketCodecRegistration> Registration = FindPacketCodec(Codec);

		if (!Registration.IsSet() || !Registration->bFramesPackets)
		{
			return nullptr;
		}

		return Registration->MakeEncoder(Codec, Direction, bRecordStats);
	}

	TUniquePtr<IPacketDecoder> MakePacketDecoder(FPacketCompressionCodecId Codec, EPacketCompressionDirection Direction, bool bRecordStats)
	{
		const TOptional<FPacketCodecRegistration> Registration = FindPacketCodec(Codec);

		if (!Registration.IsSet() || !Registration->bFramesPackets)
		{
			return nullptr;
		}

		return Registration->MakeDecoder(Codec, Direction, bRecordStats);
	}

	void ReleasePacketCompressionResourcesIfUnused()
	{
		using namespace UE::Net::PacketCompression::Private;

		TArray<void (*)(), TInlineAllocator<8>> ReleaseHooks;

		{
			FPacketCodecRegistry& Registry = GetPacketCodecRegistry();
			UE::TUniqueLock Lock(Registry.Mutex);

			for (const TPair<FPacketCompressionCodecId, FRegisteredPacketCodec>& Pair : Registry.Codecs)
			{
				if (Pair.Value.Registration.ReleaseResourcesIfUnused != nullptr)
				{
					ReleaseHooks.AddUnique(Pair.Value.Registration.ReleaseResourcesIfUnused);
				}
			}
		}

		for (void (*ReleaseHook)() : ReleaseHooks)
		{
			ReleaseHook();
		}
	}

	bool IsFramingCodec(FPacketCompressionCodecId Codec)
	{
		const TOptional<FPacketCodecRegistration> Registration = FindPacketCodec(Codec);

		return Registration.IsSet() && Registration->bFramesPackets;
	}

	bool IsHistoryCodec(FPacketCompressionCodecId Codec)
	{
		const TOptional<FPacketCodecRegistration> Registration = FindPacketCodec(Codec);

		return Registration.IsSet() && Registration->bNeedsPacketNotices;
	}

	bool NeedsConnectionPackets(FPacketCompressionCodecId Codec)
	{
		const TOptional<FPacketCodecRegistration> Registration = FindPacketCodec(Codec);

		return Registration.IsSet() && Registration->bFramesPackets && (Registration->bNeedsConnectionPackets || Registration->bNeedsPacketNotices);
	}

	bool UsesPacketCompressionResources(FPacketCompressionMode Mode)
	{
		return IsFramingCodec(Mode.ServerToClient) || IsFramingCodec(Mode.ClientToServer);
	}

	bool NeedsFirstPacketHandlerComponent(FPacketCompressionMode Mode)
	{
		return NeedsConnectionPackets(Mode.ServerToClient) || NeedsConnectionPackets(Mode.ClientToServer);
	}

	int32 GetReservedBits(FPacketCompressionCodecId Codec)
	{
		const TOptional<FPacketCodecRegistration> Registration = FindPacketCodec(Codec);

		return Registration.IsSet() && Registration->bFramesPackets ? Registration->ReservedBits : 0;
	}
}
