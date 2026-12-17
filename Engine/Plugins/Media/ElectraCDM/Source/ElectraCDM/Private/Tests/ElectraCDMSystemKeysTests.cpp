// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "CoreTypes.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "Crypto/StreamCryptoAES128.h"
#include "ElectraCDM.h"
#include "ElectraCDMClient.h"
#include "ElectraCDMError.h"
#include "ElectraCDMUtils.h"
#include "ElectraEncryptedSampleInfo.h"
#include "Misc/AutomationTest.h"
#include "Templates/SharedPointer.h"

namespace UE::ElectraCDMSystemKeysTests
{
	using namespace ElectraCDM;

	// NIST SP 800-38A key, F.2.1 (CBC) and F.5.1 (CTR) vectors.
	const char* const NistKeyHex = "2b7e151628aed2a6abf7158809cf4f3c";
	const char* const NistPlainHex = "6bc1bee22e409f96e93d7e117393172aae2d8a571e03ac9c9eb76fac45af8e5130c81c46a35ce411e5fbc1191a0a52eff69f2445df4f9b17ad2b417be66c3710";
	const char* const NistCbcIVHex = "000102030405060708090a0b0c0d0e0f";
	const char* const NistCbcCipherHex = "7649abac8119b246cee98e9b12e9197d5086cb9b507219ee95db113a917678b273bed6b8e3c1743b7116e69e222295163ff1caa1681fac09120eca307586e1a7";
	const char* const NistCtrCounterHex = "f0f1f2f3f4f5f6f7f8f9fafbfcfdfeff";
	const char* const NistCtrCipherHex = "874d6191b620e3261bef6864990db6ce9806f66b7970fdff8617187bb9fffdff5ae4df3edbd5d35e5b4f09020db03eab1e031dda2fbe03d1792170a0f3009cee";
	// The first two NIST plaintext blocks in AES-CTR with the 8 byte IV 0011223344556677 (made with OpenSSL).
	const char* const CtrIV8Hex = "0011223344556677";
	const char* const CtrIV8CipherHex = "5678ead8840bbfd10b88988b6947a80072fdc0bfeab86d60360240f5ecb1b3f0";
	// HLS AES-128 segment (PKCS#7 padded CBC, NIST key, IV = media sequence number 5) holding "Segment five payload".
	const char* const HlsSegment5CipherHex = "12f839667a8f43d6ec22e253402a58dd72c0e99e267748665d54dcb6759887cf";

	const TCHAR* const KidA = TEXT("00112233-4455-6677-8899-aabbccddeeff");
	const TCHAR* const KidABase64Url = TEXT("ABEiM0RVZneImaq7zN3u_w");
	const char* const KidAHex = "00112233445566778899aabbccddeeff";
	const TCHAR* const KidB = TEXT("ffffffffffffffffffffffffffffffff");
	const TCHAR* const KidBBase64Url = TEXT("_____________________w");
	const char* const KidBHex = "ffffffffffffffffffffffffffffffff";
	const TCHAR* const NistKeyBase64Url = TEXT("K34VFiiu0qar9xWICc9PPA");
	const TCHAR* const ClearKeyDashScheme = TEXT("urn:uuid:e2719d58-a985-b3c9-781a-b030af78d30e");

	uint32 FourCC(const char* Code)
	{
		return (uint32(uint8(Code[0])) << 24) | (uint32(uint8(Code[1])) << 16) | (uint32(uint8(Code[2])) << 8) | uint32(uint8(Code[3]));
	}

	TArray<uint8> Hex(const char* Text)
	{
		TArray<uint8> Bytes;
		IStreamDecrypterAES128::ConvHexStringToBin(Bytes, Text);
		return Bytes;
	}

	TArray<uint8> Slice(const TArray<uint8>& In, int32 Offset, int32 Num)
	{
		return TArray<uint8>(In.GetData() + Offset, Num);
	}

	TArray<uint8> Utf8(const FString& Text)
	{
		FTCHARToUTF8 Converted(*Text);
		return TArray<uint8>(reinterpret_cast<const uint8*>(Converted.Get()), Converted.Length());
	}

	FString FromUtf8(const TArray<uint8>& Bytes, int32 Num)
	{
		FUTF8ToTCHAR Converted(reinterpret_cast<const ANSICHAR*>(Bytes.GetData()), Num);
		return FString::ConstructFromPtrSize(Converted.Get(), Converted.Length());
	}

	FString OneKeyLicense(const TCHAR* Kid, const TCHAR* Key)
	{
		return FString::Printf(TEXT("{\"keys\":[{\"kty\":\"oct\",\"kid\":\"%s\",\"k\":\"%s\"}],\"type\":\"temporary\"}"), Kid, Key);
	}

	IMediaCDM::FCDMCandidate Candidate(const TCHAR* SchemeId, const TCHAR* Value, const TCHAR* CommonScheme, const TCHAR* AdditionalElements, std::initializer_list<const TCHAR*> Kids)
	{
		IMediaCDM::FCDMCandidate Out;
		Out.SchemeId = SchemeId;
		Out.Value = Value;
		Out.CommonScheme = CommonScheme;
		Out.AdditionalElements = AdditionalElements;
		for (const TCHAR* Kid : Kids)
		{
			Out.DefaultKIDs.Add(Kid);
		}
		return Out;
	}

	IMediaCDM::FCDMCandidate ClearKey(const TCHAR* CommonScheme, std::initializer_list<const TCHAR*> Kids, const TCHAR* AdditionalElements = TEXT(""))
	{
		return Candidate(ClearKeyDashScheme, TEXT("ClearKey1.0"), CommonScheme, AdditionalElements, Kids);
	}

	IMediaCDM::FCDMCandidate HLSKey(const TCHAR* Method, const TCHAR* CommonScheme, std::initializer_list<const TCHAR*> Kids, const TCHAR* AdditionalElements = TEXT("{\"URI\":\"http://127.0.0.1/key.bin\"}"))
	{
		return Candidate(Method, TEXT("identity"), CommonScheme, AdditionalElements, Kids);
	}

	/** One player session; the client is dropped and the session keys and id are released at the end. */
	struct FSession
	{
		IMediaCDM::IPlayerSession* Session = nullptr;
		TSharedPtr<IMediaCDMClient, ESPMode::ThreadSafe> Client;

		FSession()
		{
			Session = IMediaCDM::Get().CreatePlayerSessionID();
		}
		~FSession()
		{
			Client.Reset();
			IMediaCDM::Get().ReleasePlayerSessionKeys(Session);
			IMediaCDM::Get().ReleasePlayerSessionID(Session);
		}
		bool Create(FAutomationTestBase& Test, const TArray<IMediaCDM::FCDMCandidate>& Candidates, bool bPrepare = true)
		{
			Client.Reset();
			if (!Test.TestTrue(TEXT("Client created"), IMediaCDM::Get().CreateDRMClient(Client, Session, Candidates) == ECDMError::Success && Client.IsValid()))
			{
				return false;
			}
			if (bPrepare)
			{
				Client->PrepareLicenses();
			}
			return true;
		}
		TSharedPtr<IMediaCDMDecrypter, ESPMode::ThreadSafe> Decrypter(FAutomationTestBase& Test, const TCHAR* MimeType)
		{
			TSharedPtr<IMediaCDMDecrypter, ESPMode::ThreadSafe> Out;
			Test.TestTrue(TEXT("Decrypter created"), Client->CreateDecrypter(Out, MimeType) == ECDMError::Success && Out.IsValid());
			return Out;
		}
		FString URL()
		{
			FString Out;
			Client->GetLicenseKeyURL(Out);
			return Out;
		}
	};

	FMediaCDMSampleInfo SampleInfo(const char* KidHex, uint32 Scheme4CC, const TArray<uint8>& IV)
	{
		FMediaCDMSampleInfo Info;
		Info.DefaultKID = Hex(KidHex);
		Info.Scheme4CC = Scheme4CC;
		Info.IV = IV;
		return Info;
	}

	FMediaCDMSampleInfo::FSubSample SubSample(uint16 Clear, uint32 Encrypted)
	{
		FMediaCDMSampleInfo::FSubSample Sub;
		Sub.NumClearBytes = Clear;
		Sub.NumEncryptedBytes = Encrypted;
		return Sub;
	}

	/** Records the events a CDM client sends. */
	class FEventRecorder : public IMediaCDMEventListener
	{
	public:
		virtual void OnCDMEvent(ECDMEventType InEventType, TSharedPtr<IMediaCDMClient, ESPMode::ThreadSafe> InDrmClient, void* InEventId, const TArray<uint8>& InCustomData) override
		{
			Events.Add(InEventType);
		}
		int32 Count(ECDMEventType InEventType) const
		{
			int32 Num = 0;
			for (ECDMEventType Event : Events)
			{
				Num += Event == InEventType ? 1 : 0;
			}
			return Num;
		}
		TArray<ECDMEventType> Events;
	};
}

/***************************************************************************************************************************/

BEGIN_DEFINE_SPEC(FElectraCDMSystemContractSpec, "Media.Electra.Contract.CDMSystem", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
END_DEFINE_SPEC(FElectraCDMSystemContractSpec)

void FElectraCDMSystemContractSpec::Define()
{
	using namespace UE::ElectraCDMSystemKeysTests;

	// ISO/IEC 23009-1 5.8.5.2: ContentProtection@schemeIdUri is "urn:uuid:" plus the UUID; UUIDs compare case-insensitively (RFC 4122 3).
	It(TEXT("SchemeLookupAcceptsUuidFormsAndChecksValue"), [this]()
	{
		IMediaCDM& CDM = IMediaCDM::Get();
		const TCHAR* const ClearKeyForms[] = {
			TEXT("urn:uuid:e2719d58-a985-b3c9-781a-b030af78d30e"),
			TEXT("urn:uuid:E2719D58-A985-B3C9-781A-B030AF78D30E"),
			TEXT("e2719d58a985b3c9781ab030af78d30e"),
			TEXT("urn:uuid:1077efec-c0b2-4d02-ace3-3c1e52e2fb4b"),
		};
		for (const TCHAR* Scheme : ClearKeyForms)
		{
			TestTrue(FString::Printf(TEXT("ClearKey found for %s"), Scheme), CDM.GetCDMCapabilitiesForScheme(Scheme, TEXT("ClearKey1.0"), TEXT("")).IsValid());
			TestTrue(FString::Printf(TEXT("Empty value accepted for %s"), Scheme), CDM.GetCDMCapabilitiesForScheme(Scheme, TEXT(""), TEXT("")).IsValid());
		}
		TestFalse(TEXT("Unknown ClearKey version"), CDM.GetCDMCapabilitiesForScheme(ClearKeyDashScheme, TEXT("ClearKey2.0"), TEXT("")).IsValid());
		TestFalse(TEXT("Unknown system id"), CDM.GetCDMCapabilitiesForScheme(TEXT("urn:uuid:00000000-0000-0000-0000-000000000000"), TEXT(""), TEXT("")).IsValid());
		TestFalse(TEXT("A truncated id does not match"), CDM.GetCDMCapabilitiesForScheme(TEXT("urn:uuid:e2719d58-a985-b3c9-781a"), TEXT(""), TEXT("")).IsValid());
		for (const TCHAR* Method : { TEXT("AES-128"), TEXT("SAMPLE-AES"), TEXT("SAMPLE-AES-CTR"), TEXT("sample-aes") })
		{
			TestTrue(FString::Printf(TEXT("HLS method %s with identity key format"), Method), CDM.GetCDMCapabilitiesForScheme(Method, TEXT("identity"), TEXT("")).IsValid());
		}
		TestFalse(TEXT("HLS key format other than identity"), CDM.GetCDMCapabilitiesForScheme(TEXT("SAMPLE-AES"), TEXT("com.apple.streamingkeydelivery"), TEXT("")).IsValid());
		TestFalse(TEXT("METHOD=NONE is not a CDM"), CDM.GetCDMCapabilitiesForScheme(TEXT("NONE"), TEXT(""), TEXT("")).IsValid());
	});

	It(TEXT("CapabilitiesReportCiphersAndSecureDecoder"), [this]()
	{
		TSharedPtr<IMediaCDMCapabilities, ESPMode::ThreadSafe> ClearKeyCaps = IMediaCDM::Get().GetCDMCapabilitiesForScheme(ClearKeyDashScheme, TEXT(""), TEXT(""));
		TSharedPtr<IMediaCDMCapabilities, ESPMode::ThreadSafe> HLSCaps = IMediaCDM::Get().GetCDMCapabilitiesForScheme(TEXT("AES-128"), TEXT(""), TEXT(""));
		if (!TestTrue(TEXT("Both systems registered"), ClearKeyCaps.IsValid() && HLSCaps.IsValid()))
		{
			return;
		}
		using ESupport = IMediaCDMCapabilities::ESupportResult;
		TestTrue(TEXT("ClearKey cenc"), ClearKeyCaps->SupportsCipher(TEXT("cenc")) == ESupport::Supported);
		TestTrue(TEXT("ClearKey CBCS (case-insensitive)"), ClearKeyCaps->SupportsCipher(TEXT("CBCS")) == ESupport::Supported);
		TestTrue(TEXT("ClearKey has no cbc7"), ClearKeyCaps->SupportsCipher(TEXT("cbc7")) == ESupport::NotSupported);
		TestTrue(TEXT("ClearKey has no cens"), ClearKeyCaps->SupportsCipher(TEXT("cens")) == ESupport::NotSupported);
		TestTrue(TEXT("ClearKey empty cipher"), ClearKeyCaps->SupportsCipher(TEXT("")) == ESupport::NotSupported);
		TestTrue(TEXT("HLS cbc7 (whole segment)"), HLSCaps->SupportsCipher(TEXT("cbc7")) == ESupport::Supported);
		TestTrue(TEXT("HLS cbcs (SAMPLE-AES)"), HLSCaps->SupportsCipher(TEXT("cbcs")) == ESupport::Supported);
		TestTrue(TEXT("HLS cenc (SAMPLE-AES-CTR)"), HLSCaps->SupportsCipher(TEXT("cenc")) == ESupport::Supported);
		TestTrue(TEXT("HLS cbc1"), HLSCaps->SupportsCipher(TEXT("cbc1")) == ESupport::NotSupported);
		for (const TSharedPtr<IMediaCDMCapabilities, ESPMode::ThreadSafe>& Caps : { ClearKeyCaps, HLSCaps })
		{
			TestTrue(TEXT("Any type is supported"), Caps->SupportsType(TEXT("video/mp4; codecs=\"avc1.640028\"; resolution=1920x1080")) == ESupport::Supported);
			TestTrue(TEXT("No secure decoder needed"), Caps->RequiresSecureDecoder(TEXT("video/mp4")) == ESupport::SecureDecoderNotRequired);
		}
	});

	It(TEXT("CustomJSONPrefixesPerSystem"), [this]()
	{
		FString Prefix = TEXT("x");
		FString TextName = TEXT("x");
		bool bNoNamespaces = true;
		IMediaCDM::Get().GetCDMCustomJSONPrefixes(ClearKeyDashScheme, TEXT(""), Prefix, TextName, bNoNamespaces);
		TestTrue(TEXT("ClearKey: no attribute prefix"), Prefix.IsEmpty());
		TestEqual(TEXT("ClearKey: element text property"), TextName, FString(TEXT("#text")));
		TestFalse(TEXT("ClearKey keeps namespaces (dashif:laurl and clearkey:Laurl differ)"), bNoNamespaces);
		Prefix = TextName = TEXT("x");
		bNoNamespaces = true;
		IMediaCDM::Get().GetCDMCustomJSONPrefixes(TEXT("AES-128"), TEXT("identity"), Prefix, TextName, bNoNamespaces);
		TestTrue(TEXT("HLS: no prefix and no text property"), Prefix.IsEmpty() && TextName.IsEmpty() && !bNoNamespaces);
		Prefix = TextName = TEXT("x");
		bNoNamespaces = true;
		IMediaCDM::Get().GetCDMCustomJSONPrefixes(TEXT("urn:uuid:00000000-0000-0000-0000-000000000000"), TEXT(""), Prefix, TextName, bNoNamespaces);
		TestTrue(TEXT("Unknown system: outputs are cleared"), Prefix.IsEmpty() && TextName.IsEmpty() && !bNoNamespaces);
	});

	It(TEXT("ClientCreationNeedsCandidatesOfKnownSystem"), [this]()
	{
		IMediaCDM& CDM = IMediaCDM::Get();
		FSession S;
		TSharedPtr<IMediaCDMClient, ESPMode::ThreadSafe> Client;
		TestTrue(TEXT("No candidates fails"), CDM.CreateDRMClient(Client, S.Session, {}) == ECDMError::Failure);
		TestEqual(TEXT("Error for no candidates"), CDM.GetLastErrorMessage(), FString(TEXT("No candidates passed")));
		TestFalse(TEXT("No client"), Client.IsValid());
		TestTrue(TEXT("Unknown system fails"), CDM.CreateDRMClient(Client, S.Session, { Candidate(TEXT("urn:uuid:edef8ba9-79d6-4ace-a3c8-27dcd51d21ed"), TEXT(""), TEXT("cenc"), TEXT(""), { KidA }) }) == ECDMError::Failure);
		TestEqual(TEXT("Error for unknown system"), CDM.GetLastErrorMessage(), FString(TEXT("No matching CDM system registered")));
		// The first candidate picks the system; candidates of other systems are dropped, so their kids are not requested.
		const TArray<IMediaCDM::FCDMCandidate> Mixed = { ClearKey(TEXT("cenc"), { KidA }), Candidate(TEXT("urn:uuid:edef8ba9-79d6-4ace-a3c8-27dcd51d21ed"), TEXT(""), TEXT("cenc"), TEXT(""), { KidB }) };
		if (!S.Create(*this, Mixed))
		{
			return;
		}
		TestTrue(TEXT("Last error cleared after success"), CDM.GetLastErrorMessage().IsEmpty());
		TArray<uint8> Body;
		FString Method;
		TArray<FString> Headers;
		uint32 Flags = 0;
		S.Client->GetLicenseKeyRequestData(Body, Method, Headers, Flags);
		TestEqual(TEXT("Only the ClearKey kid is requested"), FromUtf8(Body, Body.Num()), FString::Printf(TEXT("{\"kids\":[\"%s\"],\"type\":\"temporary\"}"), KidABase64Url));
		TestTrue(TEXT("No URL configured"), S.URL().IsEmpty());
	});

	// NIST SP 800-38A F.5.1: a 16 byte initial counter block; the counter increments per block and the keystream position
	// carries over between calls.
	It(TEXT("StreamCTRSixteenByteCounterAcrossCalls"), [this]()
	{
		TSharedPtr<IStreamDecrypterAES128, ESPMode::ThreadSafe> AES = IStreamDecrypterAES128::Create();
		using EResult = IStreamDecrypterAES128::EResult;
		if (!TestTrue(TEXT("CTR init"), AES->CTRInit(Hex(NistKeyHex)) == EResult::Ok) || !TestTrue(TEXT("16 byte IV"), AES->CTRSetIV(Hex(NistCtrCounterHex)) == EResult::Ok))
		{
			return;
		}
		TArray<uint8> Data = Hex(NistCtrCipherHex);
		TestTrue(TEXT("5 bytes"), AES->CTRDecryptInPlace(Data.GetData(), 5) == EResult::Ok);
		TestTrue(TEXT("27 bytes"), AES->CTRDecryptInPlace(Data.GetData() + 5, 27) == EResult::Ok);
		TestTrue(TEXT("0 bytes"), AES->CTRDecryptInPlace(Data.GetData() + 32, 0) == EResult::Ok);
		TestTrue(TEXT("32 bytes"), AES->CTRDecryptInPlace(Data.GetData() + 32, 32) == EResult::Ok);
		TestEqual(TEXT("NIST F.5.1 plaintext"), Data, Hex(NistPlainHex));
		// A new key must take effect; switching back and resetting the IV restarts the keystream.
		TArray<uint8> Other = Hex(NistCtrCipherHex);
		TestTrue(TEXT("Set other key"), AES->CTRSetKey(Hex(NistCbcIVHex)) == EResult::Ok);
		AES->CTRSetIV(Hex(NistCtrCounterHex));
		AES->CTRDecryptInPlace(Other.GetData(), Other.Num());
		TestNotEqual(TEXT("Other key gives other output"), Other, Hex(NistPlainHex));
		TestTrue(TEXT("Set NIST key again"), AES->CTRSetKey(Hex(NistKeyHex)) == EResult::Ok);
		AES->CTRSetIV(Hex(NistCtrCounterHex));
		TArray<uint8> Again = Hex(NistCtrCipherHex);
		AES->CTRDecryptInPlace(Again.GetData(), Again.Num());
		TestEqual(TEXT("Plaintext after key switch back"), Again, Hex(NistPlainHex));
		// An 8 byte IV fills the upper half of the counter block; the lower half (block counter) starts at zero.
		TArray<uint8> Short = Hex(CtrIV8CipherHex);
		TestTrue(TEXT("8 byte IV"), AES->CTRSetIV(Hex(CtrIV8Hex)) == EResult::Ok);
		AES->CTRDecryptInPlace(Short.GetData(), Short.Num());
		TestEqual(TEXT("8 byte IV plaintext"), Short, Slice(Hex(NistPlainHex), 0, 32));
	});

	// NIST SP 800-38A F.2.1 and RFC 5652 6.3 (PKCS#7 padding: always 1 to 16 bytes are added).
	It(TEXT("StreamCBCChainEncryptRoundTripAndSizes"), [this]()
	{
		using EResult = IStreamDecrypterAES128::EResult;
		TSharedPtr<IStreamDecrypterAES128, ESPMode::ThreadSafe> AES = IStreamDecrypterAES128::Create();
		const TArray<uint8> IV = Hex(NistCbcIVHex);
		if (!TestTrue(TEXT("CBC init"), AES->CBCInit(Hex(NistKeyHex), &IV) == EResult::Ok))
		{
			return;
		}
		// Decrypting block by block continues the chain.
		TArray<uint8> Data = Hex(NistCbcCipherHex);
		int32 NumOut = -1;
		TestTrue(TEXT("First 16"), AES->CBCDecryptInPlace(NumOut, Data.GetData(), 16, false) == EResult::Ok && NumOut == 16);
		TestTrue(TEXT("Next 48"), AES->CBCDecryptInPlace(NumOut, Data.GetData() + 16, 48, false) == EResult::Ok && NumOut == 48);
		TestEqual(TEXT("NIST F.2.1 plaintext"), Data, Hex(NistPlainHex));
		TestTrue(TEXT("Zero bytes is fine"), AES->CBCDecryptInPlace(NumOut, Data.GetData(), 0, true) == EResult::Ok && NumOut == 0);

		TestEqual(TEXT("Size of 0 bytes"), AES->CBCGetEncryptionDataSize(0), 16);
		TestEqual(TEXT("Size of 1 byte"), AES->CBCGetEncryptionDataSize(1), 16);
		TestEqual(TEXT("Size of 15 bytes"), AES->CBCGetEncryptionDataSize(15), 16);
		TestEqual(TEXT("Size of 16 bytes"), AES->CBCGetEncryptionDataSize(16), 32);
		TestEqual(TEXT("Size of 33 bytes"), AES->CBCGetEncryptionDataSize(33), 48);

		// Encrypt 20 bytes (one full block plus 4) and decrypt again: the padding is removed.
		const TArray<uint8> Plain = Slice(Hex(NistPlainHex), 0, 20);
		TArray<uint8> Buffer = Plain;
		Buffer.SetNumZeroed(AES->CBCGetEncryptionDataSize(Plain.Num()));
		TestTrue(TEXT("Encrypter init"), AES->CBCInit(Hex(NistKeyHex), &IV) == EResult::Ok);
		TestTrue(TEXT("Encrypt"), AES->CBCEncryptInPlace(NumOut, Buffer.GetData(), Plain.Num(), true) == EResult::Ok);
		TestEqual(TEXT("Encrypted size"), NumOut, 32);
		TestEqual(TEXT("First block matches NIST"), Slice(Buffer, 0, 16), Slice(Hex(NistCbcCipherHex), 0, 16));
		TestTrue(TEXT("Decrypter init without IV (zero IV)"), AES->CBCInit(Hex(NistKeyHex)) == EResult::Ok);
		TestTrue(TEXT("Re-init with IV"), AES->CBCInit(Hex(NistKeyHex), &IV) == EResult::Ok);
		TestTrue(TEXT("Decrypt"), AES->CBCDecryptInPlace(NumOut, Buffer.GetData(), 32, true) == EResult::Ok);
		TestEqual(TEXT("Padding removed"), NumOut, 20);
		TestEqual(TEXT("Round trip"), Slice(Buffer, 0, 20), Plain);

		// A whole block of input on the final call gets a full padding block.
		TArray<uint8> Block = Slice(Hex(NistPlainHex), 0, 16);
		Block.SetNumZeroed(32);
		AES->CBCInit(Hex(NistKeyHex), &IV);
		TestTrue(TEXT("Encrypt one block"), AES->CBCEncryptInPlace(NumOut, Block.GetData(), 16, true) == EResult::Ok && NumOut == 32);
		AES->CBCInit(Hex(NistKeyHex), &IV);
		TestTrue(TEXT("Decrypt padded block"), AES->CBCDecryptInPlace(NumOut, Block.GetData(), 32, true) == EResult::Ok && NumOut == 16);
		TestEqual(TEXT("Data intact"), Slice(Block, 0, 16), Slice(Hex(NistPlainHex), 0, 16));
	});

	It(TEXT("StreamErrorCodesAndHexConversion"), [this]()
	{
		using EResult = IStreamDecrypterAES128::EResult;
		TSharedPtr<IStreamDecrypterAES128, ESPMode::ThreadSafe> AES = IStreamDecrypterAES128::Create();
		TArray<uint8> Data = Hex(NistCbcCipherHex);
		int32 NumOut = -1;
		TestTrue(TEXT("CBC decrypt before init"), AES->CBCDecryptInPlace(NumOut, Data.GetData(), 16, false) == EResult::NotInitialized);
		TestEqual(TEXT("No output bytes"), NumOut, 0);
		TestTrue(TEXT("CBC encrypt before init"), AES->CBCEncryptInPlace(NumOut, Data.GetData(), 16, false) == EResult::NotInitialized);
		TestTrue(TEXT("CTR key before init"), AES->CTRSetKey(Hex(NistKeyHex)) == EResult::NotInitialized);
		TestTrue(TEXT("CTR IV before init"), AES->CTRSetIV(Hex(CtrIV8Hex)) == EResult::NotInitialized);
		TestTrue(TEXT("CTR decrypt before init"), AES->CTRDecryptInPlace(Data.GetData(), 16) == EResult::NotInitialized);
		TestEqual(TEXT("Data untouched"), Data, Hex(NistCbcCipherHex));

		const TArray<uint8> ShortIV = Hex(CtrIV8Hex);
		TestTrue(TEXT("CBC 15 byte key"), AES->CBCInit(Hex("2b7e151628aed2a6abf7158809cf4f")) == EResult::BadKeyLength);
		TestTrue(TEXT("CBC 8 byte IV"), AES->CBCInit(Hex(NistKeyHex), &ShortIV) == EResult::BadIVLength);
		TestTrue(TEXT("Still not initialized after a failed init"), AES->CBCDecryptInPlace(NumOut, Data.GetData(), 16, false) == EResult::NotInitialized);
		TestTrue(TEXT("CBC init"), AES->CBCInit(Hex(NistKeyHex)) == EResult::Ok);
		TestTrue(TEXT("CBC decrypt 20 bytes"), AES->CBCDecryptInPlace(NumOut, Data.GetData(), 20, false) == EResult::BadDataLength);
		TestTrue(TEXT("CBC encrypt 20 bytes not final"), AES->CBCEncryptInPlace(NumOut, Data.GetData(), 20, false) == EResult::BadDataLength);
		TestTrue(TEXT("CTR 17 byte key"), AES->CTRInit(Hex("2b7e151628aed2a6abf7158809cf4f3c00")) == EResult::BadKeyLength);
		TestTrue(TEXT("CTR init"), AES->CTRInit(Hex(NistKeyHex)) == EResult::Ok);
		TestTrue(TEXT("CTR 12 byte IV"), AES->CTRSetIV(Hex("001122334455667788990011")) == EResult::BadIVLength);
		TestTrue(TEXT("CTR 8 byte key"), AES->CTRSetKey(ShortIV) == EResult::BadKeyLength);

		TestEqual(TEXT("Text Ok"), FString(IStreamDecrypterAES128::GetResultText(EResult::Ok)), FString(TEXT("Ok")));
		TestEqual(TEXT("Text NotInitialized"), FString(IStreamDecrypterAES128::GetResultText(EResult::NotInitialized)), FString(TEXT("Not initialized")));
		TestEqual(TEXT("Text BadKeyLength"), FString(IStreamDecrypterAES128::GetResultText(EResult::BadKeyLength)), FString(TEXT("Bad key length")));
		TestEqual(TEXT("Text BadIVLength"), FString(IStreamDecrypterAES128::GetResultText(EResult::BadIVLength)), FString(TEXT("Bad IV length")));
		TestEqual(TEXT("Text BadDataLength"), FString(IStreamDecrypterAES128::GetResultText(EResult::BadDataLength)), FString(TEXT("Bad data length")));
		TestEqual(TEXT("Text InvalidArg"), FString(IStreamDecrypterAES128::GetResultText(EResult::InvalidArg)), FString(TEXT("Invalid argument")));
		TestEqual(TEXT("Text BadHexChar"), FString(IStreamDecrypterAES128::GetResultText(EResult::BadHexChar)), FString(TEXT("Invalid hex char")));
		TestEqual(TEXT("Text of an unknown code"), FString(IStreamDecrypterAES128::GetResultText(static_cast<EResult>(99))), FString(TEXT("?")));

		TArray<uint8> Bin;
		TestTrue(TEXT("Mixed case hex"), IStreamDecrypterAES128::ConvHexStringToBin(Bin, "0aFf7C") == EResult::Ok);
		TestEqual(TEXT("Mixed case hex bytes"), Bin, TArray<uint8>({ 0x0a, 0xff, 0x7c }));
		TestTrue(TEXT("Empty string"), IStreamDecrypterAES128::ConvHexStringToBin(Bin, "") == EResult::Ok && Bin.IsEmpty());
		TestTrue(TEXT("Odd length"), IStreamDecrypterAES128::ConvHexStringToBin(Bin, "abc") == EResult::BadDataLength);
		TestTrue(TEXT("Bad character"), IStreamDecrypterAES128::ConvHexStringToBin(Bin, "0g") == EResult::BadHexChar);
		TestTrue(TEXT("Null string"), IStreamDecrypterAES128::ConvHexStringToBin(Bin, nullptr) == EResult::InvalidArg);

		TArray<uint8> IV;
		IStreamDecrypterAES128::MakePaddedIVFromUInt64(IV, 0);
		TestEqual(TEXT("Sequence number 0"), IV, Hex("00000000000000000000000000000000"));
		IStreamDecrypterAES128::MakePaddedIVFromUInt64(IV, ~0ULL);
		TestEqual(TEXT("Largest sequence number"), IV, Hex("0000000000000000ffffffffffffffff"));
	});

	// RFC 4648 5 (base64url alphabet) and W3C EME 9.1.3 (kids are base64url without padding).
	It(TEXT("UtilsBase64UrlAndKidConversion"), [this]()
	{
		using namespace ElectraCDMUtils;
		TestEqual(TEXT("Url alphabet replaces + and /"), Base64UrlEncode({ 0xfb, 0xff, 0xbf }), FString(TEXT("-_-_")));
		TArray<uint8> Bin;
		TestTrue(TEXT("Decode url alphabet"), Base64UrlDecode(Bin, TEXT("-_-_")));
		TestEqual(TEXT("Decoded bytes"), Bin, TArray<uint8>({ 0xfb, 0xff, 0xbf }));
		TestTrue(TEXT("Decode unpadded 16 byte kid"), Base64UrlDecode(Bin, KidABase64Url));
		TestEqual(TEXT("Kid bytes"), Bin, Hex(KidAHex));
		TestFalse(TEXT("Invalid characters are rejected"), Base64UrlDecode(Bin, TEXT("A*B?")));

		TestEqual(TEXT("Dashes stripped"), StripDashesFromKID(KidA), FString(TEXT("00112233445566778899aabbccddeeff")));
		ConvertKIDToBin(Bin, TEXT("00112233445566778899AABBCCDDEEFF"));
		TestEqual(TEXT("Upper case kid to binary"), Bin, Hex(KidAHex));
		ConvertKIDToBin(Bin, TEXT(""));
		TestTrue(TEXT("Empty kid gives no bytes"), Bin.IsEmpty());
		TestEqual(TEXT("Kid to base64url without padding"), ConvertKIDToBase64(TEXT("00112233445566778899aabbccddeeff")), FString(KidABase64Url));
		TestEqual(TEXT("All ones kid"), ConvertKIDToBase64(KidB), FString(KidBBase64Url));

		TArray<uint8> Utf8Bytes;
		StringToArray(Utf8Bytes, FString(TEXT("Gr\u00FC\u00DFe")));
		TestEqual(TEXT("UTF-8 byte count"), Utf8Bytes.Num(), 7);
		TestEqual(TEXT("Back to text"), ArrayToString(Utf8Bytes), FString(TEXT("Gr\u00FC\u00DFe")));
		TestEqual(TEXT("Back to text from offset"), ArrayToString(Utf8Bytes, 2), FString(TEXT("\u00FC\u00DFe")));
	});
}

/***************************************************************************************************************************/

BEGIN_DEFINE_SPEC(FElectraCDMClearKeyLicenseContractSpec, "Media.Electra.Contract.CDMClearKeyLicense", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
END_DEFINE_SPEC(FElectraCDMClearKeyLicenseContractSpec)

void FElectraCDMClearKeyLicenseContractSpec::Define()
{
	using namespace UE::ElectraCDMSystemKeysTests;

	// DASH-IF IOP 4.3 / ClearKey: the license URL is in a dashif:laurl element (or the older clearkey:Laurl), given to the CDM
	// as JSON where element text is "#text".
	It(TEXT("LicenseUrlFromAdditionalElementsForms"), [this]()
	{
		struct FCase { const TCHAR* Json; const TCHAR* Expected; };
		const FCase Cases[] = {
			{ TEXT("{\"dashif:laurl\":\"http://127.0.0.1/a\"}"), TEXT("http://127.0.0.1/a") },
			{ TEXT("{\"laurl\":\"http://127.0.0.1/b\"}"), TEXT("http://127.0.0.1/b") },
			{ TEXT("{\"clearkey:Laurl\":{\"#text\":\"http://127.0.0.1/c\",\"Lic_type\":\"EME-1.0\"}}"), TEXT("http://127.0.0.1/c") },
			{ TEXT("{\"dashif:laurl\":[\"http://127.0.0.1/d\",\"http://127.0.0.1/e\"]}"), TEXT("http://127.0.0.1/d") },
			{ TEXT("{\"dashif:laurl\":[{\"#text\":\"http://127.0.0.1/f\"},{\"#text\":\"http://127.0.0.1/g\"}]}"), TEXT("http://127.0.0.1/f") },
			{ TEXT("{\"Laurl\":{\"#text\":\"http://127.0.0.1/h\"}}"), TEXT("http://127.0.0.1/h") },
			{ TEXT("{\"other\":\"http://127.0.0.1/x\"}"), TEXT("") },
		};
		for (const FCase& Case : Cases)
		{
			FSession S;
			if (!S.Create(*this, { ClearKey(TEXT("cenc"), { KidA }, Case.Json) }))
			{
				return;
			}
			TestEqual(FString::Printf(TEXT("URL from %s"), Case.Json), S.URL(), FString(Case.Expected));
			TestTrue(FString::Printf(TEXT("Client waits for the key with %s"), Case.Json), S.Client->GetState() == ECDMState::WaitingForKey);
		}
		// URLs from several candidates are collected; the first one is used and an explicit URL overrides all of them.
		FSession S;
		if (S.Create(*this, { ClearKey(TEXT("cenc"), { KidA }, TEXT("{\"dashif:laurl\":\"http://127.0.0.1/1\"}")), ClearKey(TEXT("cenc"), { KidA }, TEXT("{\"dashif:laurl\":\"http://127.0.0.1/2\"}")) }))
		{
			TestEqual(TEXT("First candidate URL"), S.URL(), FString(TEXT("http://127.0.0.1/1")));
			S.Client->SetLicenseServerURL(TEXT("http://127.0.0.1/override"));
			TestEqual(TEXT("Override wins"), S.URL(), FString(TEXT("http://127.0.0.1/override")));
		}
	});

	// ECDMState (ElectraCDMError.h) has ConfigurationError; the client sets it when the AdditionalElements JSON cannot be parsed.
	It(TEXT("UnparsableAdditionalElementsIsConfigurationError"), [this]()
	{
		FSession S;
		if (!S.Create(*this, { ClearKey(TEXT("cenc"), { KidA }, TEXT("{\"dashif:laurl\":")) }, false))
		{
			return;
		}
		TestEqual(TEXT("Error message names the configuration"), S.Client->GetLastErrorMessage(), FString(TEXT("Could not parse additional configuration element.")));
		TestTrue(TEXT("Client is in the configuration error state"), S.Client->GetState() == ECDMState::ConfigurationError);
	});

	It(TEXT("KeyRequiredEventReachesListeners"), [this]()
	{
		FSession S;
		if (!S.Create(*this, { ClearKey(TEXT("cenc"), { KidA }) }, false))
		{
			return;
		}
		TestTrue(TEXT("Idle before PrepareLicenses"), S.Client->GetState() == ECDMState::Idle);
		TSharedPtr<FEventRecorder, ESPMode::ThreadSafe> Early = MakeShared<FEventRecorder, ESPMode::ThreadSafe>();
		TSharedPtr<FEventRecorder, ESPMode::ThreadSafe> Removed = MakeShared<FEventRecorder, ESPMode::ThreadSafe>();
		S.Client->RegisterEventListener(Early);
		S.Client->RegisterEventListener(Removed);
		TestEqual(TEXT("No event while idle"), Early->Events.Num(), 0);
		S.Client->UnregisterEventListener(Removed);
		S.Client->PrepareLicenses();
		TestEqual(TEXT("KeyRequired once"), Early->Count(IMediaCDMEventListener::ECDMEventType::KeyRequired), 1);
		TestEqual(TEXT("Removed listener gets nothing"), Removed->Events.Num(), 0);
		// A listener added while the client waits gets the event right away.
		TSharedPtr<FEventRecorder, ESPMode::ThreadSafe> Late = MakeShared<FEventRecorder, ESPMode::ThreadSafe>();
		S.Client->RegisterEventListener(Late);
		TestEqual(TEXT("Late listener gets KeyRequired"), Late->Count(IMediaCDMEventListener::ECDMEventType::KeyRequired), 1);
		TestEqual(TEXT("Early listener not called again"), Early->Events.Num(), 1);
		// A destroyed listener is skipped.
		Late.Reset();
		if (!TestTrue(TEXT("License accepted"), S.Client->SetLicenseKeyResponseData(nullptr, 200, Utf8(OneKeyLicense(KidABase64Url, NistKeyBase64Url))) == ECDMError::Success))
		{
			return;
		}
		TSharedPtr<FEventRecorder, ESPMode::ThreadSafe> AfterReady = MakeShared<FEventRecorder, ESPMode::ThreadSafe>();
		S.Client->RegisterEventListener(AfterReady);
		TestEqual(TEXT("No event when ready"), AfterReady->Events.Num(), 0);
		// A second client of the same session has the key already: Ready without an event.
		if (S.Create(*this, { ClearKey(TEXT("cenc"), { KidA }) }, false))
		{
			TSharedPtr<FEventRecorder, ESPMode::ThreadSafe> Second = MakeShared<FEventRecorder, ESPMode::ThreadSafe>();
			S.Client->RegisterEventListener(Second);
			S.Client->PrepareLicenses();
			TestEqual(TEXT("Second client sends no event"), Second->Events.Num(), 0);
		}
	});

	It(TEXT("Utf8BomLicenseAndRawSixteenByteKey"), [this]()
	{
		{
			FSession S;
			if (!S.Create(*this, { ClearKey(TEXT("cenc"), { KidA }) }))
			{
				return;
			}
			TArray<uint8> Body = { 0xef, 0xbb, 0xbf };
			Body.Append(Utf8(OneKeyLicense(KidABase64Url, NistKeyBase64Url)));
			TestTrue(TEXT("License with UTF-8 byte order mark accepted"), S.Client->SetLicenseKeyResponseData(nullptr, 200, Body) == ECDMError::Success);
			TSharedPtr<IMediaCDMDecrypter, ESPMode::ThreadSafe> Decrypter = S.Decrypter(*this, TEXT("video/mp4"));
			if (Decrypter.IsValid())
			{
				TArray<uint8> Data = Hex(CtrIV8CipherHex);
				TestTrue(TEXT("Decrypt"), Decrypter->DecryptInPlace(Data.GetData(), Data.Num(), SampleInfo(KidAHex, FourCC("cenc"), Hex(CtrIV8Hex))) == ECDMError::Success);
				TestEqual(TEXT("Plaintext"), Data, Slice(Hex(NistPlainHex), 0, 32));
			}
		}
		// A response of exactly 16 bytes is taken as the raw key for every requested kid.
		FSession S;
		if (!S.Create(*this, { ClearKey(TEXT("cenc"), { KidA, KidB }) }))
		{
			return;
		}
		TestTrue(TEXT("Raw key accepted"), S.Client->SetLicenseKeyResponseData(nullptr, 200, Hex(NistKeyHex)) == ECDMError::Success);
		TestTrue(TEXT("Ready"), S.Client->GetState() == ECDMState::Ready);
		TSharedPtr<IMediaCDMDecrypter, ESPMode::ThreadSafe> Decrypter = S.Decrypter(*this, TEXT("video/mp4"));
		if (Decrypter.IsValid())
		{
			for (const char* Kid : { KidAHex, KidBHex })
			{
				TArray<uint8> Data = Hex(CtrIV8CipherHex);
				// Scheme 0 in the media: the scheme of the kid's configuration (cenc) is used.
				TestTrue(TEXT("Decrypt with raw key"), Decrypter->DecryptInPlace(Data.GetData(), Data.Num(), SampleInfo(Kid, 0, Hex(CtrIV8Hex))) == ECDMError::Success);
				TestEqual(FString::Printf(TEXT("Plaintext for kid %s"), ANSI_TO_TCHAR(Kid)), Data, Slice(Hex(NistPlainHex), 0, 32));
			}
		}
	});

	// A key that is not 16 bytes is accepted in the license but must fail cleanly when used.
	It(TEXT("ShortKeyFailsCleanlyWhenUsed"), [this]()
	{
		FSession S;
		if (!S.Create(*this, { ClearKey(TEXT("cenc"), { KidA }) }) ||
			!TestTrue(TEXT("License with 8 byte key"), S.Client->SetLicenseKeyResponseData(nullptr, 200, Utf8(OneKeyLicense(KidABase64Url, TEXT("AAECAwQFBgc")))) == ECDMError::Success))
		{
			return;
		}
		TSharedPtr<IMediaCDMDecrypter, ESPMode::ThreadSafe> Cenc = S.Decrypter(*this, TEXT("video/mp4"));
		TSharedPtr<IMediaCDMDecrypter, ESPMode::ThreadSafe> Cbcs = S.Decrypter(*this, TEXT("audio/mp4"));
		if (!Cenc.IsValid() || !Cbcs.IsValid())
		{
			return;
		}
		TArray<uint8> Data = Hex(CtrIV8CipherHex);
		TestTrue(TEXT("cenc fails"), Cenc->DecryptInPlace(Data.GetData(), Data.Num(), SampleInfo(KidAHex, FourCC("cenc"), Hex(CtrIV8Hex))) == ECDMError::Failure);
		TestEqual(TEXT("cenc error"), Cenc->GetLastErrorMessage(), FString(TEXT("Invalid key")));
		TestTrue(TEXT("cenc decrypter has an invalid key"), Cenc->GetState() == ECDMState::InvalidKey);
		TestEqual(TEXT("Data untouched"), Data, Hex(CtrIV8CipherHex));
		TestTrue(TEXT("cbcs fails"), Cbcs->DecryptInPlace(Data.GetData(), Data.Num(), SampleInfo(KidAHex, FourCC("cbcs"), Hex(NistCbcIVHex))) == ECDMError::Failure);
		TestEqual(TEXT("cbcs error"), Cbcs->GetLastErrorMessage(), FString(TEXT("Bad key or IV length")));
	});

	It(TEXT("SchemeComesFromEachKidsConfiguration"), [this]()
	{
		FSession S;
		const FString License = FString::Printf(TEXT("{\"keys\":[{\"kty\":\"oct\",\"kid\":\"%s\",\"k\":\"%s\"},{\"kty\":\"oct\",\"kid\":\"%s\",\"k\":\"%s\"}]}"), KidABase64Url, NistKeyBase64Url, KidBBase64Url, NistKeyBase64Url);
		if (!S.Create(*this, { ClearKey(TEXT("cenc"), { KidA }), ClearKey(TEXT("cbcs"), { KidB }) }) ||
			!TestTrue(TEXT("License accepted"), S.Client->SetLicenseKeyResponseData(nullptr, 200, Utf8(License)) == ECDMError::Success))
		{
			return;
		}
		TSharedPtr<IMediaCDMDecrypter, ESPMode::ThreadSafe> Decrypter = S.Decrypter(*this, TEXT("video/mp4"));
		if (!Decrypter.IsValid())
		{
			return;
		}
		TArray<uint8> Ctr = Hex(CtrIV8CipherHex);
		TestTrue(TEXT("Kid A without scheme in media"), Decrypter->DecryptInPlace(Ctr.GetData(), Ctr.Num(), SampleInfo(KidAHex, 0, Hex(CtrIV8Hex))) == ECDMError::Success);
		TestEqual(TEXT("Kid A used CTR"), Ctr, Slice(Hex(NistPlainHex), 0, 32));
		TArray<uint8> Cbc = Hex(NistCbcCipherHex);
		TestTrue(TEXT("Kid B without scheme in media"), Decrypter->DecryptInPlace(Cbc.GetData(), Cbc.Num(), SampleInfo(KidBHex, 0, Hex(NistCbcIVHex))) == ECDMError::Success);
		TestEqual(TEXT("Kid B used CBC"), Cbc, Hex(NistPlainHex));
	});

	It(TEXT("DecrypterOptionalInterfacesAndReinitialize"), [this]()
	{
		FSession S;
		if (!S.Create(*this, { ClearKey(TEXT("cenc"), { KidA }) }) ||
			!TestTrue(TEXT("License accepted"), S.Client->SetLicenseKeyResponseData(nullptr, 200, Utf8(OneKeyLicense(KidABase64Url, NistKeyBase64Url))) == ECDMError::Success))
		{
			return;
		}
		TSharedPtr<IMediaCDMDecrypter, ESPMode::ThreadSafe> Decrypter = S.Decrypter(*this, TEXT("video/mp4"));
		if (!Decrypter.IsValid())
		{
			return;
		}
		TestTrue(TEXT("PSSH not supported"), Decrypter->UpdateInitDataFromPSSH({ 0, 0, 0, 0 }) == ECDMError::NotSupported);
		TestTrue(TEXT("Multiple PSSH not supported"), Decrypter->UpdateInitDataFromMultiplePSSH({ { 0, 0 } }) == ECDMError::NotSupported);
		TestTrue(TEXT("URL update not supported"), Decrypter->UpdateFromURL(TEXT("http://127.0.0.1/"), TEXT("")) == ECDMError::NotSupported);
		IMediaCDMDecrypter::IStreamDecryptHandle* Handle = nullptr;
		TestTrue(TEXT("Block stream start"), Decrypter->BlockStreamDecryptStart(Handle, SampleInfo(KidAHex, FourCC("cenc"), Hex(CtrIV8Hex))) == ECDMError::CipherModeMismatch);
		TestEqual(TEXT("Block stream error"), Decrypter->GetLastErrorMessage(), FString(TEXT("Not a block stream decrypter")));
		int32 NumOut = 0;
		uint8 Byte = 0;
		TestTrue(TEXT("Block stream decrypt"), Decrypter->BlockStreamDecryptInPlace(nullptr, NumOut, &Byte, 1, true) == ECDMError::CipherModeMismatch);
		TestTrue(TEXT("Block stream end"), Decrypter->BlockStreamDecryptEnd(nullptr) == ECDMError::CipherModeMismatch);
		Decrypter->Reinitialize();
		TestTrue(TEXT("Ready after reinitialize"), Decrypter->GetState() == ECDMState::Ready);
		TArray<uint8> Data = Hex(CtrIV8CipherHex);
		TestTrue(TEXT("Keys survive reinitialize"), Decrypter->DecryptInPlace(Data.GetData(), Data.Num(), SampleInfo(KidAHex, FourCC("cenc"), Hex(CtrIV8Hex))) == ECDMError::Success);
		TestEqual(TEXT("Plaintext"), Data, Slice(Hex(NistPlainHex), 0, 32));
		TestTrue(TEXT("Error cleared after success"), Decrypter->GetLastErrorMessage().IsEmpty());
	});

	// ISO/IEC 23001-7 (cenc): the protected ranges of all subsamples of a sample form one continuous CTR keystream; a
	// 16 byte IV is the whole initial counter block.
	It(TEXT("CencSixteenByteIVKeystreamSpansSubsamples"), [this]()
	{
		FSession S;
		if (!S.Create(*this, { ClearKey(TEXT("cenc"), { KidA }) }) ||
			!TestTrue(TEXT("License accepted"), S.Client->SetLicenseKeyResponseData(nullptr, 200, Utf8(OneKeyLicense(KidABase64Url, NistKeyBase64Url))) == ECDMError::Success))
		{
			return;
		}
		TSharedPtr<IMediaCDMDecrypter, ESPMode::ThreadSafe> Decrypter = S.Decrypter(*this, TEXT("video/mp4"));
		if (!Decrypter.IsValid())
		{
			return;
		}
		const TArray<uint8> Cipher = Hex(NistCtrCipherHex);
		const TArray<uint8> Plain = Hex(NistPlainHex);
		const TArray<uint8> ClearA = { 1, 2, 3 };
		const TArray<uint8> ClearB = { 4, 5 };
		TArray<uint8> Sample;
		Sample.Append(ClearA);
		Sample.Append(Slice(Cipher, 0, 20));
		Sample.Append(ClearB);
		Sample.Append(Slice(Cipher, 20, 44));
		FMediaCDMSampleInfo Info = SampleInfo(KidAHex, FourCC("cenc"), Hex(NistCtrCounterHex));
		Info.SubSamples = { SubSample(3, 20), SubSample(2, 44), SubSample(0, 0) };
		if (!TestTrue(TEXT("Decrypt"), Decrypter->DecryptInPlace(Sample.GetData(), Sample.Num(), Info) == ECDMError::Success))
		{
			return;
		}
		TArray<uint8> Expected;
		Expected.Append(ClearA);
		Expected.Append(Slice(Plain, 0, 20));
		Expected.Append(ClearB);
		Expected.Append(Slice(Plain, 20, 44));
		TestEqual(TEXT("Clear bytes untouched, keystream continues across subsamples"), Sample, Expected);
	});
}

/***************************************************************************************************************************/

BEGIN_DEFINE_SPEC(FElectraCDMHLSKeysContractSpec, "Media.Electra.Contract.CDMHLSKeys", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
END_DEFINE_SPEC(FElectraCDMHLSKeysContractSpec)

void FElectraCDMHLSKeysContractSpec::Define()
{
	using namespace UE::ElectraCDMSystemKeysTests;

	// RFC 8216 5.1: for AES-128 the key file is exactly 16 octets.
	It(TEXT("RawKeyServesEveryPendingKidOtherSizesFail"), [this]()
	{
		FSession S;
		if (!S.Create(*this, { HLSKey(TEXT("AES-128"), TEXT("cbc7"), { KidA, KidB }) }))
		{
			return;
		}
		S.Client->SetLicenseKeyResponseData(nullptr, 200, Hex("2b7e151628aed2a6abf7158809cf4f3c2b7e151628aed2a6abf7158809cf4f3c"));
		TestEqual(TEXT("Size error"), S.Client->GetLastErrorMessage(), FString(TEXT("Received bad license key response.")));
		TestTrue(TEXT("HTTP 404 rejected"), S.Client->SetLicenseKeyResponseData(nullptr, 404, Hex(NistKeyHex)) == ECDMError::Failure);
		TestTrue(TEXT("Error names the HTTP code"), S.Client->GetLastErrorMessage().Contains(TEXT("404")));
		TestTrue(TEXT("Invalid key state"), S.Client->GetState() == ECDMState::InvalidKey);
		S.Client->SetLicenseKeyResponseData(nullptr, 200, Hex(NistKeyHex));
		TSharedPtr<IMediaCDMDecrypter, ESPMode::ThreadSafe> Decrypter = S.Decrypter(*this, TEXT("cbc7"));
		if (!Decrypter.IsValid())
		{
			return;
		}
		for (const char* Kid : { KidAHex, KidBHex })
		{
			FMediaCDMSampleInfo Info;
			Info.DefaultKID = Hex(Kid);
			IStreamDecrypterAES128::MakePaddedIVFromUInt64(Info.IV, 5);
			IMediaCDMDecrypter::IStreamDecryptHandle* Handle = nullptr;
			if (!TestTrue(TEXT("Start"), Decrypter->BlockStreamDecryptStart(Handle, Info) == ECDMError::Success) || Handle == nullptr)
			{
				return;
			}
			TArray<uint8> Data = Hex(HlsSegment5CipherHex);
			int32 NumOut = 0;
			TestTrue(TEXT("Decrypt"), Decrypter->BlockStreamDecryptInPlace(Handle, NumOut, Data.GetData(), Data.Num(), true) == ECDMError::Success);
			TestEqual(FString::Printf(TEXT("Segment for kid %s"), ANSI_TO_TCHAR(Kid)), FromUtf8(Data, NumOut), FString(TEXT("Segment five payload")));
			TestTrue(TEXT("End"), Decrypter->BlockStreamDecryptEnd(Handle) == ECDMError::Success);
		}
	});

	// RFC 8216 4.3.2.4: the URI attribute of EXT-X-KEY is the key URL.
	It(TEXT("KeyUrlComesFromFirstUriAttribute"), [this]()
	{
		{
			FSession S;
			if (S.Create(*this, { HLSKey(TEXT("AES-128"), TEXT("cbc7"), { KidA }, TEXT("{\"IV\":\"0x00000000000000000000000000000001\"}")) }))
			{
				TestTrue(TEXT("No URI: empty URL"), S.URL().IsEmpty());
			}
		}
		{
			FSession S;
			if (S.Create(*this, { HLSKey(TEXT("AES-128"), TEXT("cbc7"), { KidA }, TEXT("")) }))
			{
				TestTrue(TEXT("No additional elements: empty URL"), S.URL().IsEmpty());
			}
		}
		FSession S;
		if (S.Create(*this, { HLSKey(TEXT("AES-128"), TEXT("cbc7"), { KidA }, TEXT("{\"URI\":\"http://127.0.0.1/k1\"}")), HLSKey(TEXT("AES-128"), TEXT("cbc7"), { KidB }, TEXT("{\"URI\":\"http://127.0.0.1/k2\"}")) }))
		{
			TestEqual(TEXT("First URI"), S.URL(), FString(TEXT("http://127.0.0.1/k1")));
			TArray<uint8> Body;
			FString Method;
			TArray<FString> Headers;
			uint32 Flags = 0;
			S.Client->GetLicenseKeyRequestData(Body, Method, Headers, Flags);
			TestTrue(TEXT("No body and no headers"), Body.IsEmpty() && Headers.IsEmpty());
		}
	});

	// ECDMState (ElectraCDMError.h) has ConfigurationError; the client sets it when the AdditionalElements JSON cannot be parsed.
	It(TEXT("UnparsableAdditionalElementsIsConfigurationError"), [this]()
	{
		FSession S;
		if (!S.Create(*this, { HLSKey(TEXT("AES-128"), TEXT("cbc7"), { KidA }, TEXT("{\"URI\":")) }, false))
		{
			return;
		}
		TestEqual(TEXT("Error message names the configuration"), S.Client->GetLastErrorMessage(), FString(TEXT("Could not parse additional configuration element.")));
		TestTrue(TEXT("Client is in the configuration error state"), S.Client->GetState() == ECDMState::ConfigurationError);
	});

	It(TEXT("SegmentDecryptsInChunksAndRestarts"), [this]()
	{
		FSession S;
		if (!S.Create(*this, { HLSKey(TEXT("AES-128"), TEXT("cbc7"), { KidA }) }) ||
			!TestTrue(TEXT("Key accepted"), S.Client->SetLicenseKeyResponseData(nullptr, 200, Hex(NistKeyHex)) == ECDMError::Success))
		{
			return;
		}
		TSharedPtr<IMediaCDMDecrypter, ESPMode::ThreadSafe> Decrypter = S.Decrypter(*this, TEXT("cbc7"));
		if (!Decrypter.IsValid())
		{
			return;
		}
		for (int32 Round = 0; Round < 2; ++Round)
		{
			FMediaCDMSampleInfo Info;
			Info.DefaultKID = Hex(KidAHex);
			IStreamDecrypterAES128::MakePaddedIVFromUInt64(Info.IV, 5);
			IMediaCDMDecrypter::IStreamDecryptHandle* Handle = nullptr;
			if (!TestTrue(TEXT("Start"), Decrypter->BlockStreamDecryptStart(Handle, Info) == ECDMError::Success) || Handle == nullptr)
			{
				return;
			}
			TArray<uint8> Data = Hex(HlsSegment5CipherHex);
			int32 First = 0;
			int32 Second = 0;
			TestTrue(TEXT("First block, not final"), Decrypter->BlockStreamDecryptInPlace(Handle, First, Data.GetData(), 16, false) == ECDMError::Success);
			TestTrue(TEXT("Final block"), Decrypter->BlockStreamDecryptInPlace(Handle, Second, Data.GetData() + 16, 16, true) == ECDMError::Success);
			TestEqual(TEXT("All of the first block"), First, 16);
			TestEqual(TEXT("Final block without padding"), Second, 4);
			TestEqual(FString::Printf(TEXT("Plaintext in round %d"), Round), FromUtf8(Data, First + Second), FString(TEXT("Segment five payload")));
			Decrypter->BlockStreamDecryptEnd(Handle);
		}
	});

	It(TEXT("BlockStreamErrorsAreReported"), [this]()
	{
		FSession S;
		if (!S.Create(*this, { HLSKey(TEXT("AES-128"), TEXT("cbc7"), { KidA }) }) ||
			!TestTrue(TEXT("Key accepted"), S.Client->SetLicenseKeyResponseData(nullptr, 200, Hex(NistKeyHex)) == ECDMError::Success))
		{
			return;
		}
		TSharedPtr<IMediaCDMDecrypter, ESPMode::ThreadSafe> Segments = S.Decrypter(*this, TEXT("cbc7"));
		TSharedPtr<IMediaCDMDecrypter, ESPMode::ThreadSafe> Samples = S.Decrypter(*this, TEXT("video/mp4"));
		if (!Segments.IsValid() || !Samples.IsValid())
		{
			return;
		}
		TestFalse(TEXT("Sample decrypter is not a block stream decrypter"), Samples->IsBlockStreamDecrypter());
		FMediaCDMSampleInfo Info;
		Info.DefaultKID = Hex(KidAHex);
		IStreamDecrypterAES128::MakePaddedIVFromUInt64(Info.IV, 5);
		IMediaCDMDecrypter::IStreamDecryptHandle* Handle = nullptr;
		TestTrue(TEXT("Wrong decrypter type"), Samples->BlockStreamDecryptStart(Handle, Info) == ECDMError::CipherModeMismatch);
		TestTrue(TEXT("No handle"), Handle == nullptr);
		TestEqual(TEXT("Mismatch error"), Samples->GetLastErrorMessage(), FString(TEXT("Not a block stream decrypter")));
		FMediaCDMSampleInfo Unknown = Info;
		Unknown.DefaultKID = Hex(KidBHex);
		TestTrue(TEXT("Unknown kid"), Segments->BlockStreamDecryptStart(Handle, Unknown) == ECDMError::Failure);
		TestEqual(TEXT("Unknown kid error"), Segments->GetLastErrorMessage(), FString(TEXT("No valid decrypter found for KID")));
		int32 NumOut = 0;
		TArray<uint8> Data = Hex(HlsSegment5CipherHex);
		TestTrue(TEXT("Null handle"), Segments->BlockStreamDecryptInPlace(nullptr, NumOut, Data.GetData(), 16, false) == ECDMError::Failure);
		TestEqual(TEXT("Null handle error"), Segments->GetLastErrorMessage(), FString(TEXT("Invalid context passed")));
		TestTrue(TEXT("Ending a null handle is fine"), Segments->BlockStreamDecryptEnd(nullptr) == ECDMError::Success);
		if (!TestTrue(TEXT("Start"), Segments->BlockStreamDecryptStart(Handle, Info) == ECDMError::Success) || Handle == nullptr)
		{
			return;
		}
		TestTrue(TEXT("Not a multiple of 16 bytes"), Segments->BlockStreamDecryptInPlace(Handle, NumOut, Data.GetData(), 17, false) == ECDMError::Failure);
		TestTrue(TEXT("Length error"), Segments->GetLastErrorMessage().StartsWith(TEXT("Failed to decrypt")));
		TestEqual(TEXT("Data untouched"), Data, Hex(HlsSegment5CipherHex));
		Segments->BlockStreamDecryptEnd(Handle);
	});

	// RFC 8216 5.4 (SAMPLE-AES, cbcs) and SAMPLE-AES-CTR (cenc) decrypt per sample, not per segment.
	It(TEXT("SampleAesMethodsDecryptPerSample"), [this]()
	{
		{
			FSession S;
			if (!S.Create(*this, { HLSKey(TEXT("SAMPLE-AES"), TEXT("cbcs"), { KidA }) }) ||
				!TestTrue(TEXT("Key accepted"), S.Client->SetLicenseKeyResponseData(nullptr, 200, Hex(NistKeyHex)) == ECDMError::Success))
			{
				return;
			}
			TSharedPtr<IMediaCDMDecrypter, ESPMode::ThreadSafe> Decrypter = S.Decrypter(*this, TEXT("video/mp4"));
			if (Decrypter.IsValid())
			{
				TArray<uint8> Data = Hex(NistCbcCipherHex);
				TestTrue(TEXT("SAMPLE-AES decrypt with scheme from configuration"), Decrypter->DecryptInPlace(Data.GetData(), Data.Num(), SampleInfo(KidAHex, 0, Hex(NistCbcIVHex))) == ECDMError::Success);
				TestEqual(TEXT("SAMPLE-AES plaintext"), Data, Hex(NistPlainHex));
				TestTrue(TEXT("Unknown kid"), Decrypter->DecryptInPlace(Data.GetData(), Data.Num(), SampleInfo(KidBHex, 0, Hex(NistCbcIVHex))) == ECDMError::Failure);
				TestEqual(TEXT("Unknown kid error"), Decrypter->GetLastErrorMessage(), FString(TEXT("No valid decrypter found for KID")));
			}
		}
		FSession S;
		if (!S.Create(*this, { HLSKey(TEXT("SAMPLE-AES-CTR"), TEXT("cenc"), { KidA }) }) ||
			!TestTrue(TEXT("Key accepted"), S.Client->SetLicenseKeyResponseData(nullptr, 200, Hex(NistKeyHex)) == ECDMError::Success))
		{
			return;
		}
		TSharedPtr<IMediaCDMDecrypter, ESPMode::ThreadSafe> Decrypter = S.Decrypter(*this, TEXT("audio/mp4"));
		if (Decrypter.IsValid())
		{
			TArray<uint8> Data = Hex(CtrIV8CipherHex);
			TestTrue(TEXT("SAMPLE-AES-CTR decrypt"), Decrypter->DecryptInPlace(Data.GetData(), Data.Num(), SampleInfo(KidAHex, FourCC("cenc"), Hex(CtrIV8Hex))) == ECDMError::Success);
			TestEqual(TEXT("SAMPLE-AES-CTR plaintext"), Data, Slice(Hex(NistPlainHex), 0, 32));
		}
	});

	It(TEXT("SessionKeyIsReusedBySecondClient"), [this]()
	{
		FSession S;
		if (!S.Create(*this, { HLSKey(TEXT("AES-128"), TEXT("cbc7"), { KidA }) }) ||
			!TestTrue(TEXT("Key accepted"), S.Client->SetLicenseKeyResponseData(nullptr, 200, Hex(NistKeyHex)) == ECDMError::Success))
		{
			return;
		}
		if (!S.Create(*this, { HLSKey(TEXT("AES-128"), TEXT("cbc7"), { KidA }) }))
		{
			return;
		}
		TestTrue(TEXT("Second client ready without a request"), S.Client->GetState() == ECDMState::Ready);
		IMediaCDM::Get().ReleasePlayerSessionKeys(S.Session);
		if (S.Create(*this, { HLSKey(TEXT("AES-128"), TEXT("cbc7"), { KidA }) }))
		{
			TestTrue(TEXT("After release the key is fetched again"), S.Client->GetState() == ECDMState::WaitingForKey);
		}
	});
}

#endif // WITH_DEV_AUTOMATION_TESTS
