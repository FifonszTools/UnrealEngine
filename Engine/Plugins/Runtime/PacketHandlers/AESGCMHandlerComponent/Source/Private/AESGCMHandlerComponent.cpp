// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "AESGCMHandlerComponent.h"
#include "HAL/ConsoleManager.h"
#include "HAL/PlatformTime.h"
#include "PlatformCryptoTypes.h"

#include <atomic>

IMPLEMENT_MODULE( FAESGCMHandlerComponentModule, AESGCMHandlerComponent )

const int32 FAESGCMHandlerComponent::KeySizeInBytes;
const int32 FAESGCMHandlerComponent::BlockSizeInBytes;
const int32 FAESGCMHandlerComponent::IVSizeInBytes;
const int32 FAESGCMHandlerComponent::AuthTagSizeInBytes;

namespace UE::AESGCMHandlerComponent::Private
{
	constexpr int32 MinCompactCounterBits = 10;
	constexpr int32 MaxCompactCounterBits = 24;

	static TAutoConsoleVariable<bool> CVarCompactHeader(TEXT("net.AESGCM.CompactHeader"), false,
		TEXT("If true, packets use the compact layout: a 1-bit encryption flag instead of a byte, and only the low bits of the IV counter ")
		TEXT("once the remote side can know the full IV. Both sides of a connection must use the same value. Read-only after startup."),
		ECVF_ReadOnly);

	static TAutoConsoleVariable<int32> CVarCompactCounterBits(TEXT("net.AESGCM.CompactCounterBits"), 11,
		TEXT("Number of IV counter bits in compact packets (10 to 24). The receiver tolerates loss and reordering of up to 1.5 * 2^bits packets. ")
		TEXT("Both sides of a connection must use the same value. Read-only after startup."),
		ECVF_ReadOnly);

	static TAutoConsoleVariable<int32> CVarAuthTagBytes(TEXT("net.AESGCM.AuthTagBytes"), FAESGCMHandlerComponent::AuthTagSizeInBytes,
		TEXT("Number of auth tag bytes sent with each encrypted packet: 16 (default), 12 or 8 (NIST SP 800-38D). ")
		TEXT("Both sides of a connection must use the same value. Read-only after startup."),
		ECVF_ReadOnly);

	// Initial packet count and duration after a new key during which every packet carries the full IV
	constexpr uint64 InitialFullIVPackets = 32;
	constexpr double InitialFullIVSeconds = 5.0;

	// The counter is stored in IV bytes [1,9]
	uint64 ReadCounter(const TStaticArray<uint8, FAESGCMHandlerComponent::IVSizeInBytes>& IV)
	{
		return INTEL_ORDER64(FPlatformMemory::ReadUnaligned<uint64>(IV.GetData() + 1));
	}

	void WriteCounter(TStaticArray<uint8, FAESGCMHandlerComponent::IVSizeInBytes>& IV, uint64 Counter)
	{
		FPlatformMemory::WriteUnaligned(IV.GetData() + 1, INTEL_ORDER64(Counter));
	}

	bool HasSameBase(const TStaticArray<uint8, FAESGCMHandlerComponent::IVSizeInBytes>& A, const TStaticArray<uint8, FAESGCMHandlerComponent::IVSizeInBytes>& B)
	{
		return A[0] == B[0] && FMemory::Memcmp(A.GetData() + 9, B.GetData() + 9, FAESGCMHandlerComponent::IVSizeInBytes - 9) == 0;
	}
}

TSharedPtr<HandlerComponent> FAESGCMHandlerComponentModule::CreateComponentInstance(FString& Options)
{
	return MakeShared<FAESGCMHandlerComponent>();
}


FAESGCMHandlerComponent::FAESGCMHandlerComponent()
	: FEncryptionComponent(FName(TEXT("AESGCMHandlerComponent")))
{
	EncryptionContext = IPlatformCrypto::Get().CreateContext();

	using namespace UE::AESGCMHandlerComponent::Private;
	if (CVarCompactHeader.GetValueOnAnyThread())
	{
		CompactCounterBits = FMath::Clamp(CVarCompactCounterBits.GetValueOnAnyThread(), MinCompactCounterBits, MaxCompactCounterBits);
		static std::atomic<bool> bLoggedCompactLayout{ false };
		if (!bLoggedCompactLayout.exchange(true, std::memory_order_relaxed))
		{
			UE_LOGF(PacketHandlerLog, Log, "AESGCMHandlerComponent: compact packet layout enabled (CompactCounterBits=%d).", CompactCounterBits);
		}
		else
		{
			UE_LOGF(PacketHandlerLog, Verbose, "AESGCMHandlerComponent: compact packet layout enabled (CompactCounterBits=%d).", CompactCounterBits);
		}
	}

	const int32 TagBytes = CVarAuthTagBytes.GetValueOnAnyThread();
	if (TagBytes == 8 || TagBytes == 12)
	{
		AuthTagBytes = TagBytes;
		static std::atomic<bool> bLoggedShortTag{ false };
		if (!bLoggedShortTag.exchange(true, std::memory_order_relaxed))
		{
			UE_LOGF(PacketHandlerLog, Log, "AESGCMHandlerComponent: truncated auth tags enabled (AuthTagBytes=%d).", AuthTagBytes);
		}
	}
	else if (TagBytes != AuthTagSizeInBytes)
	{
		UE_LOGF(PacketHandlerLog, Warning, "net.AESGCM.AuthTagBytes must be 16, 12 or 8, using 16 instead of %d.", TagBytes);
	}
}

void FAESGCMHandlerComponent::SetEncryptionData(const FEncryptionData& EncryptionData)
{
	Decryptor.Reset(nullptr);
	Encryptor.Reset(nullptr);
	TagEncryptor.Reset(nullptr);

	if (EncryptionData.Key.Num() != KeySizeInBytes)
	{
		UE_LOGF(PacketHandlerLog, Log, "FAESGCMHandlerComponent::SetEncryptionData. NewKey is not %d bytes long, ignoring.", KeySizeInBytes);
		return;
	}

	// Generate random bytes used for encryption packets, make sure first IV byte is non-zero value
	do
	{
		EPlatformCryptoResult RandResult = EncryptionContext->CreateRandomBytes(OutIV);
		if (RandResult == EPlatformCryptoResult::Failure)
		{
			UE_LOGF(PacketHandlerLog, Log, "FAESGCMHandlerComponent::SetEncryptionData: failed to generate IV.");
			return;
		}
	}
	while (OutIV[0] == 0);

	OutPacketCount = 0;
	KeySetTimeSeconds = FPlatformTime::Seconds();
	InCounter = 0;
	bHasInIV = false;
	
	// Dummy IV and AuthTag values, Decrytor/Encryptor will be reset with actual values before each use
	uint8 DummyIV[IVSizeInBytes] = { 0 };
	uint8 DummyAuth[AuthTagSizeInBytes] = { 0 };
	Decryptor = EncryptionContext->CreateDecryptor_AES_256_GCM(EncryptionData.Key, DummyIV, DummyAuth);
	Encryptor = EncryptionContext->CreateEncryptor_AES_256_GCM(EncryptionData.Key, DummyIV);
	if (AuthTagBytes < AuthTagSizeInBytes && Decryptor.IsValid())
	{
		// Probe once per tag size whether the platform decryptor verifies truncated GCM tags natively in a single pass.
		// Caching avoids per-connection backend warnings on platforms (Xbox BCrypt, Switch) that use the 2-pass fallback.
		static std::atomic<int32> NativeTagSupport[2]{ 0, 0 }; // [0] = 8 B, [1] = 12 B; 0 = untested, 1 = native, -1 = fallback
		const int32 Slot = AuthTagBytes == 8 ? 0 : 1;
		int32 Support = NativeTagSupport[Slot].load(std::memory_order_relaxed);
		if (Support == 0)
		{
			Support = Decryptor->SetAuthTag(TArrayView<const uint8>(DummyAuth, AuthTagBytes)) == EPlatformCryptoResult::Success ? 1 : -1;
			int32 Expected = 0;
			if (NativeTagSupport[Slot].compare_exchange_strong(Expected, Support, std::memory_order_relaxed))
			{
				UE_LOGF(PacketHandlerLog, Log, "AESGCMHandlerComponent: %d-byte GCM auth tags using %ls verification.",
					AuthTagBytes, Support > 0 ? TEXT("native single-pass") : TEXT("2-pass encryptor fallback"));
			}
		}

		if (Support < 0)
		{
			TagEncryptor = EncryptionContext->CreateEncryptor_AES_256_GCM(EncryptionData.Key, DummyIV);
			if (!TagEncryptor.IsValid())
			{
				UE_LOGF(PacketHandlerLog, Warning, "AESGCMHandlerComponent: failed to create fallback TagEncryptor for %d-byte auth tags.", AuthTagBytes);
			}
		}
	}
}

void FAESGCMHandlerComponent::EnableEncryption()
{
	bEncryptionEnabled = true;
}

void FAESGCMHandlerComponent::DisableEncryption()
{
	bEncryptionEnabled = false;
	bHasReceivedEncryptedPacket = false;
}

bool FAESGCMHandlerComponent::IsEncryptionEnabled() const
{
	return bEncryptionEnabled;
}

void FAESGCMHandlerComponent::Initialize()
{
	SetActive(true);
	SetState(UE::Handler::Component::State::Initialized);
	Initialized();
}

void FAESGCMHandlerComponent::InitFaultRecovery(UE::Net::FNetConnectionFaultRecoveryBase* InFaultRecovery)
{
	AESGCMFaultHandler.InitFaultRecovery(InFaultRecovery);
}

bool FAESGCMHandlerComponent::IsValid() const
{
	return true;
}


// Incoming & Outgoing packets will always operate on byte level. No bit-aligned stuff is supported here for efficiency reasons.

// Encrypted packed layout: 
// [iv:12] [auth:16] [ciphertext:N]
// where low byte of first IV byte is non-zero value

// Unencrypted packed layout:
// [0] [plaintext:N]
// where first byte is 0 to signal unencrypted packet

// Any further packet handler is expected to encode their bit-length explicitly if they operate on non-byte aligned packet sizes
// In typical use case there will be OodleNetworkHandler that is byte aligned and it encodes uncompressed length

// Compact layout (net.AESGCM.CompactHeader), bit aligned:
// [1] [0] [iv:12] [auth:16] [ciphertext:N]    full IV, sent during the initial packet/time window with a key and then every 2^(bits-2) packets
// [1] [1] [counter:bits] [auth:16] [ciphertext:N]    low bits of the IV counter, the rest comes from the peer's locked full IV
// [0] [plaintext:N]
// The IVs are the same as in the default layout, only fewer of their bytes are sent.

uint64 FAESGCMHandlerComponent::IncrementOutCounter()
{
	// This place does not need completely new random value every time, just a unique value for each packet.
	// Incrementing IV bytes as 64-bit integer with wrap-around is enough for this use case.
	// Byte [0] stays unchanged, as the default layout uses it as the non-zero indication that the packet is encrypted.
	using namespace UE::AESGCMHandlerComponent::Private;
	const uint64 Counter = ReadCounter(OutIV) + 1;
	WriteCounter(OutIV, Counter);
	return Counter;
}

void FAESGCMHandlerComponent::Incoming(FIncomingPacketRef PacketRef)
{
	using namespace UE::Net;

	DECLARE_SCOPE_CYCLE_COUNTER(TEXT("PacketHandler AESGCM Decrypt"), STAT_PacketHandler_AESGCM_Decrypt, STATGROUP_Net);

	FBitReader& Packet = PacketRef.Packet;
	FInPacketTraits& Traits = PacketRef.Traits;

	int64 PacketBytes = Packet.GetNumBytes();

	// Handle this packet
	if (IsValid() && PacketBytes > 0)
	{
		if (CompactCounterBits > 0)
		{
			IncomingCompact(PacketRef);
			return;
		}

		uint8* PacketData = Packet.GetData();

		// If first byte is nonzero, then payload is encrypted
		if (PacketData[0] != 0)
		{
			// If the key hasn't been set yet, we can't decrypt, so ignore this packet. We don't set an error in this case because it may just be an out-of-order packet.
			if (!Decryptor.IsValid())
			{
				UE_LOGF(PacketHandlerLog, Log, "FAESGCMHandlerComponent::Incoming: received encrypted packet before key was set, ignoring.");
				Packet.SetData(nullptr, 0);
				return;
			}

			// First 12 bytes is IV
			TArrayView<uint8> IV { PacketData, IVSizeInBytes };
			if (PacketBytes >= IV.Num())
			{
				PacketData += IV.Num();
				PacketBytes -= IV.Num();
			}
			else
			{
				UE_LOGF(PacketHandlerLog, Log, "FAESGCMHandlerComponent::Incoming: missing IV");

				Packet.SetError();
				AddToChainResultPtr(Traits.ExtendedError, EAESGCMNetResult::AESMissingIV);

				return;
			}

			// Then there are AuthTagBytes bytes of AuthTag
			TArrayView<uint8> AuthTag { PacketData, AuthTagBytes };
			if (PacketBytes >= AuthTag.Num())
			{
				PacketData += AuthTag.Num();
				PacketBytes -= AuthTag.Num();
			}
			else
			{
				UE_LOGF(PacketHandlerLog, Log, "FAESGCMHandlerComponent::Incoming: missing auth tag");

				Packet.SetError();
				AddToChainResultPtr(Traits.ExtendedError, EAESGCMNetResult::AESMissingAuthTag);

				return;
			}

			if (PacketBytes == 0)
			{
				UE_LOGF(PacketHandlerLog, Log, "FAESGCMHandlerComponent::Incoming: missing ciphertext");

				Packet.SetError();
				AddToChainResultPtr(Traits.ExtendedError, EAESGCMNetResult::AESMissingPayload);

				return;
			}

			// Rest of bytes is ciphertext
			TArrayView<uint8> CipherText { PacketData, static_cast<int32>(PacketBytes) };

			UE_LOGF(PacketHandlerLog, VeryVerbose, "AESGCM packet handler received %d bytes before decryption.", CipherText.Num());
			uint8 PlainText[MAX_PACKET_SIZE];

			// Decrypt payload and verify AuthTag
			EPlatformCryptoResult DecryptResult = DecryptAndVerify(PlainText, CipherText, IV, AuthTag);
			if (DecryptResult == EPlatformCryptoResult::Failure)
			{
				UE_LOGF(PacketHandlerLog, Log, "FAESGCMHandlerComponent::Incoming: failed to decrypt packet.");

				Packet.SetError();
				AddToChainResultPtr(Traits.ExtendedError, EAESGCMNetResult::AESDecryptionFailed);

				return;
			}

			if (bEncryptionEnabled)
			{
				bHasReceivedEncryptedPacket = true;
			}

			Packet.SetData(PlainText, CipherText.Num() * 8);
		}
		else
		{
			// Once encryption is enabled and an authenticated encrypted packet has been received, reject unencrypted packets.
			if (bEncryptionEnabled && bHasReceivedEncryptedPacket)
			{
				UE_LOGF(PacketHandlerLog, Verbose, "FAESGCMHandlerComponent::Incoming: received unencrypted packet after encryption was enabled.");

				Packet.SetError();
				AddToChainResultPtr(Traits.ExtendedError, EAESGCMNetResult::AESDecryptionFailed);

				return;
			}

			// Skip first zero byte, rest of bytes contains unencrypted data
			Packet.Skip(8);
		}
	}
}

void FAESGCMHandlerComponent::Outgoing(FBitWriter& Packet, FOutPacketTraits& Traits)
{
	DECLARE_SCOPE_CYCLE_COUNTER(TEXT("PacketHandler AESGCM Encrypt"), STAT_PacketHandler_AESGCM_Encrypt, STATGROUP_Net);

	// Handle this packet
	if (IsValid() && Packet.GetNumBytes() > 0)
	{
		if (CompactCounterBits > 0)
		{
			OutgoingCompact(Packet);
		}
		else if (bEncryptionEnabled)
		{
			UE_LOGF(PacketHandlerLog, VeryVerbose, "AESGCM packet handler sending %lld bits before encryption.", Packet.GetNumBits());

			TStaticArray<uint8, AuthTagSizeInBytes> AuthTag;
			TArrayView<uint8> Payload { Packet.GetData(), static_cast<int32>(Packet.GetNumBytes()) };

			IncrementOutCounter();

			TArrayView<uint8> PlainText = { Packet.GetData(), static_cast<int32>(Packet.GetNumBytes()) };
			uint8 CipherText[MAX_PACKET_SIZE];

			// Encrypt payload & write AuthTag
			EPlatformCryptoResult EncryptResult = Encrypt(CipherText, PlainText, OutIV, AuthTag);
			if (EncryptResult == EPlatformCryptoResult::Failure)
			{
				UE_LOGF(PacketHandlerLog, Log, "FAESGCMHandlerComponent::Outgoing: failed to encrypt packet.");
				Packet.SetError();
				return;
			}

			// Make sure there is enough space allocated for outgoing packet memory
			int64 NewPacketByteCount = IVSizeInBytes + AuthTagBytes + PlainText.Num();
			if (NewPacketByteCount * 8 > Packet.GetMaxBits())
			{
				// Allocate max MAX_PACKET_SIZE bytes, just like PacketHandler does, so packet memory can be reused later
				check(NewPacketByteCount <= MAX_PACKET_SIZE);
				Packet = FBitWriter(MAX_PACKET_SIZE * 8);
			}

			uint8* NewPacketData = Packet.GetData();

			// Copy the IV, AuthTag and encrypted payload to new packet
			FPlatformMemory::Memcpy(NewPacketData, OutIV.GetData(), OutIV.Num());
			NewPacketData += OutIV.Num();

			// A shorter auth tag is the leading bytes of the full one (NIST SP 800-38D)
			FPlatformMemory::Memcpy(NewPacketData, AuthTag.GetData(), AuthTagBytes);
			NewPacketData += AuthTagBytes;

			FPlatformMemory::Memcpy(NewPacketData, CipherText, PlainText.Num());

			// Set how many valid bits there are in the new packet
			Packet.SetNumBits(NewPacketByteCount * 8);

			UE_LOGF(PacketHandlerLog, VeryVerbose, "  AESGCM packet handler sending %" INT64_FMT " bytes after encryption.", Packet.GetNumBytes());
		}
		else
		{
			// Make sure packet has space available for extra 8 bits
			if (Packet.AllowAppend(8))
			{
				// Reserve one byte in packet data in the beginning
				uint8* PacketData = Packet.GetData();
				FPlatformMemory::Memmove(PacketData + 1, PacketData, Packet.GetNumBytes());

				// First byte 0 means that packet contains unencrypted payload
				PacketData[0] = 0;

				// Include first 8 bits in new packet data
				Packet.SetNumBits(8 + Packet.GetNumBits());
			}
			else
			{
				Packet.SetOverflowed(Packet.GetNumBits());
			}
		}
	}
}

void FAESGCMHandlerComponent::IncomingCompact(FIncomingPacketRef PacketRef)
{
	using namespace UE::Net;
	using namespace UE::AESGCMHandlerComponent::Private;

	FBitReader& Packet = PacketRef.Packet;
	FInPacketTraits& Traits = PacketRef.Traits;

	if (Packet.GetBitsLeft() < 1)
	{
		return;
	}

	if (Packet.ReadBit() == 0)
	{
		// Once encryption is enabled and an authenticated encrypted packet has been received, reject unencrypted packets.
		if (bEncryptionEnabled && bHasReceivedEncryptedPacket)
		{
			UE_LOGF(PacketHandlerLog, Verbose, "FAESGCMHandlerComponent::Incoming: received unencrypted packet after encryption was enabled.");

			Packet.SetError();
			AddToChainResultPtr(Traits.ExtendedError, EAESGCMNetResult::AESDecryptionFailed);
		}

		// Rest of bits contains unencrypted data
		return;
	}

	// If the key hasn't been set yet, we can't decrypt, so ignore this packet. We don't set an error in this case because it may just be an out-of-order packet.
	if (!Decryptor.IsValid())
	{
		UE_LOGF(PacketHandlerLog, Log, "FAESGCMHandlerComponent::Incoming: received encrypted packet before key was set, ignoring.");
		Packet.SetData(nullptr, 0);
		return;
	}

	if (Packet.GetBitsLeft() < 1)
	{
		UE_LOGF(PacketHandlerLog, Log, "FAESGCMHandlerComponent::Incoming: missing IV");

		Packet.SetError();
		AddToChainResultPtr(Traits.ExtendedError, EAESGCMNetResult::AESMissingIV);

		return;
	}

	const bool bCompactIV = Packet.ReadBit() != 0;
	TStaticArray<uint8, IVSizeInBytes> IV;
	uint64 Counter = 0;

	if (bCompactIV)
	{
		// Without a full IV for this key, treat the packet like a lost one. The sender repeats the full IV.
		if (!bHasInIV)
		{
			UE_LOGF(PacketHandlerLog, Verbose, "FAESGCMHandlerComponent::Incoming: received compact IV before a full IV, ignoring.");
			Packet.SetData(nullptr, 0);
			return;
		}

		if (Packet.GetBitsLeft() < CompactCounterBits)
		{
			UE_LOGF(PacketHandlerLog, Log, "FAESGCMHandlerComponent::Incoming: missing IV");

			Packet.SetError();
			AddToChainResultPtr(Traits.ExtendedError, EAESGCMNetResult::AESMissingIV);

			return;
		}

		uint64 LowBits = 0;
		Packet.SerializeBits(&LowBits, CompactCounterBits);
		LowBits = INTEL_ORDER64(LowBits);

		// Choose the counter with these low bits that is closest to the newest authenticated one
		const uint64 Window = uint64(1) << CompactCounterBits;
		const uint64 Expected = InCounter + 1;
		const uint64 Delta = (LowBits - Expected) & (Window - 1);
		Counter = Delta < Window / 2 ? Expected + Delta : Expected + Delta - Window;

		IV = InIV;
		WriteCounter(IV, Counter);
	}
	else
	{
		if (Packet.GetBitsLeft() < 8 * IVSizeInBytes)
		{
			UE_LOGF(PacketHandlerLog, Log, "FAESGCMHandlerComponent::Incoming: missing IV");

			Packet.SetError();
			AddToChainResultPtr(Traits.ExtendedError, EAESGCMNetResult::AESMissingIV);

			return;
		}

		Packet.Serialize(IV.GetData(), IVSizeInBytes);
		Counter = ReadCounter(IV);
	}

	if (Packet.IsError())
	{
		UE_LOGF(PacketHandlerLog, Log, "FAESGCMHandlerComponent::Incoming: missing IV");

		Packet.SetError();
		AddToChainResultPtr(Traits.ExtendedError, EAESGCMNetResult::AESMissingIV);

		return;
	}

	if (!bCompactIV)
	{
		// Reject reflected packets carrying our own outgoing IV base, and keep the peer's first authenticated base until SetEncryptionData runs again.
		if (HasSameBase(IV, OutIV) || (bHasInIV && !HasSameBase(IV, InIV)))
		{
			UE_LOGF(PacketHandlerLog, Verbose, "FAESGCMHandlerComponent::Incoming: rejected full IV with unexpected base.");
			Packet.SetError();
			AddToChainResultPtr(Traits.ExtendedError, EAESGCMNetResult::AESDecryptionFailed);
			return;
		}
	}

	const int64 BitsLeft = Packet.GetBitsLeft();
	if (BitsLeft < 8 * AuthTagBytes)
	{
		UE_LOGF(PacketHandlerLog, Log, "FAESGCMHandlerComponent::Incoming: missing auth tag");

		Packet.SetError();
		AddToChainResultPtr(Traits.ExtendedError, EAESGCMNetResult::AESMissingAuthTag);

		return;
	}

	// The ciphertext is whole bytes, and the packet handler removed the termination bit
	const int64 CipherTextBits = BitsLeft - 8 * AuthTagBytes;
	if (CipherTextBits == 0 || CipherTextBits % 8 != 0 || CipherTextBits > 8 * MAX_PACKET_SIZE)
	{
		UE_LOGF(PacketHandlerLog, Log, "FAESGCMHandlerComponent::Incoming: missing ciphertext");

		Packet.SetError();
		AddToChainResultPtr(Traits.ExtendedError, EAESGCMNetResult::AESMissingPayload);

		return;
	}

	TStaticArray<uint8, AuthTagSizeInBytes> AuthTagStorage;
	Packet.Serialize(AuthTagStorage.GetData(), AuthTagBytes);
	const TArrayView<const uint8> AuthTag(AuthTagStorage.GetData(), AuthTagBytes);

	const int32 CipherTextBytes = static_cast<int32>(CipherTextBits / 8);
	uint8 CipherTextData[MAX_PACKET_SIZE];
	Packet.Serialize(CipherTextData, CipherTextBytes);
	const TArrayView<const uint8> CipherText(CipherTextData, CipherTextBytes);

	UE_LOGF(PacketHandlerLog, VeryVerbose, "AESGCM packet handler received %d bytes before decryption.", CipherTextBytes);
	uint8 PlainText[MAX_PACKET_SIZE];

	EPlatformCryptoResult DecryptResult = DecryptAndVerify(PlainText, CipherText, IV, AuthTag);

	// After a gap of more than half a window, the counter is in a neighboring window
	if (DecryptResult == EPlatformCryptoResult::Failure && bCompactIV)
	{
		const uint64 Window = uint64(1) << CompactCounterBits;
		for (const uint64 Candidate : { Counter + Window, Counter - Window })
		{
			WriteCounter(IV, Candidate);
			DecryptResult = DecryptAndVerify(PlainText, CipherText, IV, AuthTag);
			if (DecryptResult == EPlatformCryptoResult::Success)
			{
				Counter = Candidate;
				break;
			}
		}
	}

	if (DecryptResult == EPlatformCryptoResult::Failure)
	{
		UE_LOGF(PacketHandlerLog, Log, "FAESGCMHandlerComponent::Incoming: failed to decrypt packet.");

		Packet.SetError();
		AddToChainResultPtr(Traits.ExtendedError, EAESGCMNetResult::AESDecryptionFailed);

		return;
	}

	// Only authenticated IVs update the state, so forged packets cannot move it.
	// The peer's IV base is locked on the first authenticated full IV until SetEncryptionData runs again.
	if (!bHasInIV || static_cast<int64>(Counter - InCounter) > 0)
	{
		InIV = IV;
		InCounter = Counter;
		bHasInIV = true;
	}

	if (bEncryptionEnabled)
	{
		bHasReceivedEncryptedPacket = true;
	}

	Packet.SetData(PlainText, CipherText.Num() * 8);
}

void FAESGCMHandlerComponent::OutgoingCompact(FBitWriter& Packet)
{
	using namespace UE::AESGCMHandlerComponent::Private;

	// Reuse memory from previous OutgoingCompact call via move semantics (FBitWriter has a self-referencing ActiveFPLB pointer so bitwise Swap is unsafe)
	FBitWriter NewPacket = MoveTemp(CompactPacket);
	const int64 MaxBits = GetReservedPacketBits() + Packet.GetNumBytes() * 8;
	if (NewPacket.GetMaxBits() < MaxBits)
	{
		// Allocate max MAX_PACKET_SIZE bytes, just like PacketHandler does, so packet memory can be reused later
		NewPacket = FBitWriter(FMath::Max<int64>(MaxBits, MAX_PACKET_SIZE * 8));
	}
	else
	{
		NewPacket.Reset();
	}

	if (bEncryptionEnabled)
	{
		UE_LOGF(PacketHandlerLog, VeryVerbose, "AESGCM packet handler sending %lld bits before encryption.", Packet.GetNumBits());

		const uint64 Counter = IncrementOutCounter();
		++OutPacketCount;

		// The remote side needs a full IV before it can read compact ones. Sending it during the initial packet/time window
		// covers peers that install the key late, and repeating every quarter window speeds recovery after extreme loss.
		const uint64 FullIVInterval = uint64(1) << (CompactCounterBits - 2);
		const bool bInInitialWindow = OutPacketCount <= InitialFullIVPackets || (FPlatformTime::Seconds() - KeySetTimeSeconds) < InitialFullIVSeconds;
		const bool bSendFullIV = bInInitialWindow || (OutPacketCount % FullIVInterval) == 0;

		TStaticArray<uint8, AuthTagSizeInBytes> AuthTag;
		const TArrayView<const uint8> PlainText = { Packet.GetData(), static_cast<int32>(Packet.GetNumBytes()) };
		if (PlainText.Num() > MAX_PACKET_SIZE)
		{
			UE_LOGF(PacketHandlerLog, Log, "FAESGCMHandlerComponent::Outgoing: plaintext exceeds MAX_PACKET_SIZE (%d > %d).", PlainText.Num(), MAX_PACKET_SIZE);
			CompactPacket = MoveTemp(NewPacket);
			Packet.SetOverflowed(Packet.GetNumBits());
			return;
		}
		uint8 CipherText[MAX_PACKET_SIZE];

		if (Encrypt(CipherText, PlainText, OutIV, AuthTag) == EPlatformCryptoResult::Failure)
		{
			UE_LOGF(PacketHandlerLog, Log, "FAESGCMHandlerComponent::Outgoing: failed to encrypt packet.");
			CompactPacket = MoveTemp(NewPacket);
			Packet.SetError();
			return;
		}

		NewPacket.WriteBit(1);
		NewPacket.WriteBit(bSendFullIV ? 0 : 1);

		if (bSendFullIV)
		{
			NewPacket.Serialize(OutIV.GetData(), IVSizeInBytes);
		}
		else
		{
			uint64 LowBits = INTEL_ORDER64(Counter & ((uint64(1) << CompactCounterBits) - 1));
			NewPacket.SerializeBits(&LowBits, CompactCounterBits);
		}

		NewPacket.Serialize(AuthTag.GetData(), AuthTagBytes);
		NewPacket.Serialize(CipherText, PlainText.Num());
	}
	else
	{
		NewPacket.WriteBit(0);
		NewPacket.SerializeBits(Packet.GetData(), Packet.GetNumBits());
	}

	if (NewPacket.IsError())
	{
		CompactPacket = MoveTemp(NewPacket);
		Packet.SetOverflowed(Packet.GetNumBits());
		return;
	}

	// Remember bit writer memory of old packet via move assignment, so it can be reused next time
	CompactPacket = MoveTemp(Packet);
	Packet = MoveTemp(NewPacket);

	UE_LOGF(PacketHandlerLog, VeryVerbose, "  AESGCM packet handler sending %" INT64_FMT " bits after encryption.", Packet.GetNumBits());
}

EPlatformCryptoResult FAESGCMHandlerComponent::DecryptAndVerify(TArrayView<uint8> OutPlaintext, const TArrayView<const uint8> InCiphertext, const TArrayView<const uint8> IV, const TArrayView<const uint8> AuthTag)
{
	if (!TagEncryptor.IsValid())
	{
		return Decrypt(OutPlaintext, InCiphertext, IV, AuthTag);
	}

	// Fallback for platforms whose decryptor rejects truncated tags: GCM encryption with the same IV recovers plaintext,
	// and re-encrypting that plaintext yields the full auth tag whose leading bytes match the truncated tag (NIST SP 800-38D).
	if (OutPlaintext.Num() < InCiphertext.Num() || InCiphertext.Num() > MAX_PACKET_SIZE)
	{
		return EPlatformCryptoResult::Failure;
	}

	TStaticArray<uint8, AuthTagSizeInBytes> FullAuthTag;
	if (Encrypt(OutPlaintext, InCiphertext, IV, FullAuthTag, TagEncryptor.Get()) != EPlatformCryptoResult::Success)
	{
		return EPlatformCryptoResult::Failure;
	}

	uint8 CipherTextCheck[MAX_PACKET_SIZE];
	const TArrayView<const uint8> PlainText(OutPlaintext.GetData(), InCiphertext.Num());
	if (Encrypt(CipherTextCheck, PlainText, IV, FullAuthTag, TagEncryptor.Get()) != EPlatformCryptoResult::Success)
	{
		return EPlatformCryptoResult::Failure;
	}

	// Constant-time comparison of all received tag bytes
	uint8 Difference = 0;
	for (int32 i = 0; i < AuthTag.Num(); ++i)
	{
		Difference |= FullAuthTag[i] ^ AuthTag[i];
	}

	return Difference == 0 ? EPlatformCryptoResult::Success : EPlatformCryptoResult::Failure;
}

EPlatformCryptoResult FAESGCMHandlerComponent::Decrypt(TArrayView<uint8> OutPlaintext, const TArrayView<const uint8> InCiphertext, const TArrayView<const uint8> IV, const TArrayView<const uint8> AuthTag)
{
	EPlatformCryptoResult Result = Decryptor->Reset(IV);

	if (Result != EPlatformCryptoResult::Success)
	{
		return Result;
	}

	Result = Decryptor->SetAuthTag(AuthTag);
	if (Result != EPlatformCryptoResult::Success)
	{
		return Result;
	}

	if (OutPlaintext.Num() < InCiphertext.Num())
	{
		// not enough space in plaintext output array
		return EPlatformCryptoResult::Failure;
	}

	int32 UpdateBytesWritten = 0;
	Result = Decryptor->Update(InCiphertext, OutPlaintext, UpdateBytesWritten);
	if (Result != EPlatformCryptoResult::Success)
	{
		return Result;
	}

	int32 FinalizeBytesWritten = 0;
	Result = Decryptor->Finalize(TArrayView<uint8>(OutPlaintext.GetData() + UpdateBytesWritten, OutPlaintext.Num() - UpdateBytesWritten), FinalizeBytesWritten);
	if (Result != EPlatformCryptoResult::Success)
	{
		return Result;
	}

	if (UpdateBytesWritten + FinalizeBytesWritten != InCiphertext.Num())
	{
		// AES GCM mode always decrypts to same amount of bytes as ciphertext
		return EPlatformCryptoResult::Failure;
	}

	return EPlatformCryptoResult::Success;
}

EPlatformCryptoResult FAESGCMHandlerComponent::Encrypt(TArrayView<uint8> OutCipherText, const TArrayView<const uint8> InPlaintext, const TArrayView<const uint8> IV, TArrayView<uint8> OutAuthTag, IPlatformCryptoEncryptor* InEncryptor)
{
	IPlatformCryptoEncryptor* const UsedEncryptor = InEncryptor ? InEncryptor : Encryptor.Get();
	EPlatformCryptoResult Result = UsedEncryptor->Reset(IV);

	if (Result != EPlatformCryptoResult::Success)
	{
		return Result;
	}

	if (OutCipherText.Num() < InPlaintext.Num())
	{
		// not enough space in ciphertext output array
		return EPlatformCryptoResult::Failure;
	}

	int32 UpdateBytesWritten = 0;
	Result = UsedEncryptor->Update(InPlaintext, OutCipherText, UpdateBytesWritten);
	if (Result != EPlatformCryptoResult::Success)
	{
		return Result;
	}

	int32 FinalizeBytesWritten = 0;
	Result = UsedEncryptor->Finalize(TArrayView<uint8>(OutCipherText.GetData() + UpdateBytesWritten, OutCipherText.Num() - UpdateBytesWritten), FinalizeBytesWritten);
	if (Result != EPlatformCryptoResult::Success)
	{
		return Result;
	}

	int32 AuthTagBytesWritten = 0;
	Result = UsedEncryptor->GenerateAuthTag(OutAuthTag, AuthTagBytesWritten);
	if (Result != EPlatformCryptoResult::Success)
	{
		return Result;
	}

	if (UpdateBytesWritten + FinalizeBytesWritten != InPlaintext.Num())
	{
		// AES GCM mode always encrypts to same amount of bytes as plaintext
		return EPlatformCryptoResult::Failure;
	}

	return EPlatformCryptoResult::Success;
}

int32 FAESGCMHandlerComponent::GetReservedPacketBits() const
{
	// The compact layout is bit aligned. Its worst case is the full IV packet: padding of the plaintext up to the next whole byte,
	// two flag bits, and the IV and AuthTag.
	if (CompactCounterBits > 0)
	{
		return 7 + 2 + (IVSizeInBytes + AuthTagBytes) * 8;
	}

	// Worst case includes padding up to the next whole byte and the IV and AuthTag
	// For unencrypted packets it is padding plus an extra one byte, which is smaller
	return 7 + (IVSizeInBytes + AuthTagBytes) * 8;
}

void FAESGCMHandlerComponent::CountBytes(FArchive& Ar) const
{
	FEncryptionComponent::CountBytes(Ar);

	const SIZE_T SizeOfThis = sizeof(*this) - sizeof(FEncryptionComponent);
	Ar.CountBytes(SizeOfThis, SizeOfThis);

	CompactPacket.CountMemory(Ar);

	/*
	Note, as of now, EncryptionContext is just typedef'd, but none of the base
	types actually allocated memory directly in their classes (although there may be
	global state).
	if (FEncryptionContext const * const LocalContext = EncrpytionContext.Get())
	{
		LocalContext->CountBytes(Ar);
	}
	*/
}

bool FAESGCMHandlerComponent::SupportsParallelConnectionOutgoing() const
{
	return true;
}
