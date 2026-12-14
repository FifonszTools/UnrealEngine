// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "EncryptionComponent.h"
#include "AESGCMFaultHandler.h"
#include "IPlatformCrypto.h"
#include "Containers/StaticArray.h"
#include "Serialization/BitWriter.h"

struct FBitWriter;
struct FEncryptionData;
struct FOutPacketTraits;

/*
* AES256 GCM block encryption component.
*/
class FAESGCMHandlerComponent : public FEncryptionComponent
{
	friend class FAESGCMHandlerComponentTests;
public:
	/**
	 * Default constructor that leaves the Key empty, and encryption disabled.
	 * You must set the key before enabling encryption, or before receiving encrypted
	 * packets, or those operations will fail.
	 */
	AESGCMHANDLERCOMPONENT_API FAESGCMHandlerComponent();

	// This handler uses AES256, which has 32-byte keys.
	static const int32 KeySizeInBytes = 32;

	// This handler uses AES256, which has 32-byte keys.
	static const int32 BlockSizeInBytes = 16;

	static const int32 IVSizeInBytes = 12;
	static const int32 AuthTagSizeInBytes = 16;

	// Replace the key used for encryption with NewKey if NewKey is exactly KeySizeInBytes long.
	AESGCMHANDLERCOMPONENT_API virtual void SetEncryptionData(const FEncryptionData& EncryptionData) override;

	// After calling this, future outgoing packets will be encrypted (until a call to DisableEncryption).
	AESGCMHANDLERCOMPONENT_API virtual void EnableEncryption() override;

	// After calling this, future outgoing packets will not be encrypted (until a call to DisableEncryption).
	AESGCMHANDLERCOMPONENT_API virtual void DisableEncryption() override;

	// Returns true if encryption is currently enabled.
	AESGCMHANDLERCOMPONENT_API virtual bool IsEncryptionEnabled() const override;

	// HandlerComponent interface
	AESGCMHANDLERCOMPONENT_API virtual void Initialize() override;
	AESGCMHANDLERCOMPONENT_API virtual void InitFaultRecovery(UE::Net::FNetConnectionFaultRecoveryBase* InFaultRecovery) override;
	AESGCMHANDLERCOMPONENT_API virtual bool IsValid() const override;
	AESGCMHANDLERCOMPONENT_API virtual void Incoming(FIncomingPacketRef PacketRef) override;
	AESGCMHANDLERCOMPONENT_API virtual void Outgoing(FBitWriter& Packet, FOutPacketTraits& Traits) override;
	AESGCMHANDLERCOMPONENT_API virtual int32 GetReservedPacketBits() const override;
	AESGCMHANDLERCOMPONENT_API virtual void CountBytes(FArchive& Ar) const override;

	// Whether or not this HandlerComponent supports running its Outgoing logic on multiple separate connections simultaneously.
	virtual bool SupportsParallelConnectionOutgoing() const override;

private:
	TUniquePtr<FEncryptionContext> EncryptionContext;

	TUniquePtr<IPlatformCryptoDecryptor> Decryptor;
	TUniquePtr<IPlatformCryptoEncryptor> Encryptor;

	// Fallback encryptor used to verify truncated auth tags only on platforms whose decryptor rejects AuthTagBytes < AuthTagSizeInBytes
	TUniquePtr<IPlatformCryptoEncryptor> TagEncryptor;

	// IV used for encryption
	TStaticArray<uint8, IVSizeInBytes> OutIV;

	// Last full IV received from the remote side. Compact packets only carry the low bits of its counter.
	TStaticArray<uint8, IVSizeInBytes> InIV;

	// IV counter of the newest authenticated packet from the remote side
	uint64 InCounter = 0;

	// Packets encrypted with the current key. Decides when the compact layout sends the full IV again.
	uint64 OutPacketCount = 0;

	// Platform time (seconds) when SetEncryptionData installed the current key.
	double KeySetTimeSeconds = 0.0;

	// Reused for building compact packets, to avoid an allocation per packet
	FBitWriter CompactPacket;

	// Number of IV counter bits in compact packets, or 0 when the compact layout is off (net.AESGCM.CompactHeader)
	int32 CompactCounterBits = 0;

	// Number of auth tag bytes sent with each encrypted packet (net.AESGCM.AuthTagBytes)
	int32 AuthTagBytes = AuthTagSizeInBytes;

	bool bEncryptionEnabled = false;
	bool bHasReceivedEncryptedPacket = false;
	bool bHasInIV = false;

	void IncomingCompact(FIncomingPacketRef PacketRef);
	void OutgoingCompact(FBitWriter& Packet);
	uint64 IncrementOutCounter();

	/** Fault handler for AESGCM-specific errors, that may trigger NetConnection Close */
	FAESGCMFaultHandler AESGCMFaultHandler;

	EPlatformCryptoResult Decrypt(TArrayView<uint8> OutPlainText, const TArrayView<const uint8> InCiphertext, const TArrayView<const uint8> IV, const TArrayView<const uint8> AuthTag);
	EPlatformCryptoResult Encrypt(TArrayView<uint8> OutCipherText, const TArrayView<const uint8> InPlaintext, const TArrayView<const uint8> IV, TArrayView<uint8> OutAuthTag, IPlatformCryptoEncryptor* InEncryptor = nullptr);

	// Decrypts and verifies an auth tag of AuthTagBytes bytes (native 1-pass when supported, 2-pass fallback otherwise)
	EPlatformCryptoResult DecryptAndVerify(TArrayView<uint8> OutPlainText, const TArrayView<const uint8> InCiphertext, const TArrayView<const uint8> IV, const TArrayView<const uint8> AuthTag);
};


/**
 * The public interface to this module.
 */
class FAESGCMHandlerComponentModule : public FPacketHandlerComponentModuleInterface
{
public:
	/* Creates an instance of this component */
	virtual TSharedPtr<HandlerComponent> CreateComponentInstance(FString& Options) override;
};
