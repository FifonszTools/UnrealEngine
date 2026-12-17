// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "CoreTypes.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "Crypto/StreamCryptoAES128.h"
#include "ElectraCDM.h"
#include "ElectraCDMClient.h"
#include "ElectraCDMError.h"
#include "ElectraEncryptedSampleInfo.h"
#include "Misc/AutomationTest.h"

namespace UE::ElectraCDMSessionTests
{
	using namespace ElectraCDM;

	// NIST SP 800-38A F.2.1 (CBC) and F.5.1 (CTR) key and vectors.
	const char* const NistKeyHex = "2b7e151628aed2a6abf7158809cf4f3c";
	const char* const NistCbcIVHex = "000102030405060708090a0b0c0d0e0f";
	const char* const NistPlain1 = "6bc1bee22e409f96e93d7e117393172a";
	const char* const NistPlain2 = "ae2d8a571e03ac9c9eb76fac45af8e51";
	const char* const NistCbcCipher1 = "7649abac8119b246cee98e9b12e9197d";
	const char* const NistCbcCipher2 = "5086cb9b507219ee95db113a917678b2";
	// NIST plaintext (2 blocks) in AES-CTR with the 8 byte IV 0011223344556677 and a zero block counter (made with OpenSSL).
	const char* const CtrIV8Hex = "0011223344556677";
	const char* const CtrIV8CipherHex = "5678ead8840bbfd10b88988b6947a80072fdc0bfeab86d60360240f5ecb1b3f0";
	// HLS AES-128 segments (PKCS#7 padded CBC, NIST key) with the IV taken from media sequence numbers 5 and 6 (made with OpenSSL).
	const char* const HlsSegment5CipherHex = "12f839667a8f43d6ec22e253402a58dd72c0e99e267748665d54dcb6759887cf";
	const char* const HlsSegment6CipherHex = "280fe58654e4d64d5337149cb1e0af26";

	const TCHAR* const KidA = TEXT("00112233-4455-6677-8899-aabbccddeeff");
	const TCHAR* const KidABase64Url = TEXT("ABEiM0RVZneImaq7zN3u_w");
	const char* const KidAHex = "00112233445566778899aabbccddeeff";
	const TCHAR* const KidB = TEXT("ffffffffffffffffffffffffffffffff");
	const TCHAR* const KidBBase64Url = TEXT("_____________________w");
	const char* const KidBHex = "ffffffffffffffffffffffffffffffff";
	const TCHAR* const NistKeyBase64Url = TEXT("K34VFiiu0qar9xWICc9PPA");
	// A second key: 000102030405060708090a0b0c0d0e0f.
	const TCHAR* const SecondKeyBase64Url = TEXT("AAECAwQFBgcICQoLDA0ODw");
	const TCHAR* const ClearKeyScheme = TEXT("urn:uuid:e2719d58-a985-b3c9-781a-b030af78d30e");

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

	FString License(std::initializer_list<TPair<const TCHAR*, const TCHAR*>> Keys)
	{
		TArray<FString> Entries;
		for (const TPair<const TCHAR*, const TCHAR*>& Key : Keys)
		{
			Entries.Add(FString::Printf(TEXT("{\"kty\":\"oct\",\"kid\":\"%s\",\"k\":\"%s\"}"), Key.Key, Key.Value));
		}
		return FString::Printf(TEXT("{\"keys\":[%s],\"type\":\"temporary\"}"), *FString::Join(Entries, TEXT(",")));
	}

	IMediaCDM::FCDMCandidate ClearKeyCandidate(const TCHAR* CommonScheme, std::initializer_list<const TCHAR*> Kids)
	{
		IMediaCDM::FCDMCandidate Candidate;
		Candidate.SchemeId = ClearKeyScheme;
		Candidate.Value = TEXT("ClearKey1.0");
		Candidate.CommonScheme = CommonScheme;
		for (const TCHAR* Kid : Kids)
		{
			Candidate.DefaultKIDs.Add(Kid);
		}
		return Candidate;
	}

	/** A player session with one CDM client; keys and session are released at the end. */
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

		bool Create(FAutomationTestBase& Test, const TArray<IMediaCDM::FCDMCandidate>& Candidates)
		{
			Client.Reset();
			if (!Test.TestTrue(TEXT("Client created"), IMediaCDM::Get().CreateDRMClient(Client, Session, Candidates) == ECDMError::Success && Client.IsValid()))
			{
				return false;
			}
			Client->PrepareLicenses();
			return true;
		}

		TSharedPtr<IMediaCDMDecrypter, ESPMode::ThreadSafe> Decrypter(FAutomationTestBase& Test, const TCHAR* MimeType)
		{
			TSharedPtr<IMediaCDMDecrypter, ESPMode::ThreadSafe> Out;
			Test.TestTrue(TEXT("Decrypter created"), Client->CreateDecrypter(Out, MimeType) == ECDMError::Success && Out.IsValid());
			return Out;
		}
	};

	FMediaCDMSampleInfo SampleInfo(const char* KidHex, const char* Scheme, const TArray<uint8>& IV)
	{
		FMediaCDMSampleInfo Info;
		Info.DefaultKID = Hex(KidHex);
		Info.Scheme4CC = FourCC(Scheme);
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

	TArray<uint8> Filler(int32 Num, uint8 First)
	{
		TArray<uint8> Out;
		for (int32 Index = 0; Index < Num; ++Index)
		{
			Out.Add(uint8(First + Index));
		}
		return Out;
	}
}

BEGIN_DEFINE_SPEC(FElectraCDMSessionContractSpec, "Media.Electra.Contract.CDMSession", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
END_DEFINE_SPEC(FElectraCDMSessionContractSpec)

void FElectraCDMSessionContractSpec::Define()
{
	using namespace UE::ElectraCDMSessionTests;

	// W3C EME 9.1.3: the request is {"kids":[...],"type":...}; each kid is base64url without padding.
	It(TEXT("LicenseRequestListsEachKidOnceAsBase64Url"), [this]()
	{
		FSession S;
		// The same key id once as an upper case UUID and once as plain hex must be requested only once.
		if (!S.Create(*this, { ClearKeyCandidate(TEXT("cenc"), { TEXT("00112233-4455-6677-8899-AABBCCDDEEFF"), KidB }), ClearKeyCandidate(TEXT("cenc"), { TEXT("00112233445566778899aabbccddeeff") }) }))
		{
			return;
		}
		TArray<uint8> Body;
		FString Method;
		TArray<FString> Headers;
		uint32 Flags = 0;
		S.Client->GetLicenseKeyRequestData(Body, Method, Headers, Flags);
		TestEqual(TEXT("Request body"), FromUtf8(Body, Body.Num()), FString::Printf(TEXT("{\"kids\":[\"%s\",\"%s\"],\"type\":\"temporary\"}"), KidABase64Url, KidBBase64Url));
		TestEqual(TEXT("POST"), Method, FString(TEXT("POST")));
		TestTrue(TEXT("JSON content type header"), Headers.Contains(TEXT("Content-Type: application/json")));
	});

	It(TEXT("LicenseWithTwoKeysServesBothKids"), [this]()
	{
		FSession S;
		if (!S.Create(*this, { ClearKeyCandidate(TEXT("cenc"), { KidA, KidB }) }))
		{
			return;
		}
		if (!TestTrue(TEXT("License accepted"), S.Client->SetLicenseKeyResponseData(nullptr, 200, Utf8(License({ { KidABase64Url, NistKeyBase64Url }, { KidBBase64Url, SecondKeyBase64Url } }))) == ECDMError::Success))
		{
			return;
		}
		TestTrue(TEXT("Client ready"), S.Client->GetState() == ECDMState::Ready);
		TSharedPtr<IMediaCDMDecrypter, ESPMode::ThreadSafe> Decrypter = S.Decrypter(*this, TEXT("video/mp4"));
		if (!Decrypter.IsValid())
		{
			return;
		}
		TestFalse(TEXT("ClearKey is not a block stream decrypter"), Decrypter->IsBlockStreamDecrypter());
		// Same cipher text, two keys: kid A must use the NIST key, kid B the second key, so the results differ.
		TArray<uint8> WithA = Hex(CtrIV8CipherHex);
		TArray<uint8> WithB = Hex(CtrIV8CipherHex);
		TestTrue(TEXT("Decrypt with kid A"), Decrypter->DecryptInPlace(WithA.GetData(), WithA.Num(), SampleInfo(KidAHex, "cenc", Hex(CtrIV8Hex))) == ECDMError::Success);
		TestTrue(TEXT("Decrypt with kid B"), Decrypter->DecryptInPlace(WithB.GetData(), WithB.Num(), SampleInfo(KidBHex, "cenc", Hex(CtrIV8Hex))) == ECDMError::Success);
		TestEqual(TEXT("Kid A gives the NIST plaintext"), WithA, Hex("6bc1bee22e409f96e93d7e117393172aae2d8a571e03ac9c9eb76fac45af8e51"));
		TestNotEqual(TEXT("Kid B uses its own key"), WithB, WithA);
		// AES-128-CTR of the same cipher text and IV with the second key (computed with Python cryptography).
		TestEqual(TEXT("Kid B gives the plaintext of the second key"), WithB, Hex("e0637a49175681382dbc44535d303e6319ae608e51206f98478eb47aca86eaad"));
	});

	It(TEXT("FailedLicenseFailsDecryptersUntilGoodLicense"), [this]()
	{
		FSession S;
		if (!S.Create(*this, { ClearKeyCandidate(TEXT("cenc"), { KidA }) }))
		{
			return;
		}
		TSharedPtr<IMediaCDMDecrypter, ESPMode::ThreadSafe> Decrypter = S.Decrypter(*this, TEXT("video/mp4"));
		if (!Decrypter.IsValid())
		{
			return;
		}
		TestTrue(TEXT("Decrypter made before the license waits for the key"), Decrypter->GetState() == ECDMState::WaitingForKey);
		TArray<uint8> Data = Hex(CtrIV8CipherHex);
		TestFalse(TEXT("No decryption without a key"), Decrypter->DecryptInPlace(Data.GetData(), Data.Num(), SampleInfo(KidAHex, "cenc", Hex(CtrIV8Hex))) == ECDMError::Success);

		TestTrue(TEXT("HTTP 403 is a failure"), S.Client->SetLicenseKeyResponseData(nullptr, 403, Utf8(License({ { KidABase64Url, NistKeyBase64Url } }))) == ECDMError::Failure);
		TestTrue(TEXT("Client has an invalid key"), S.Client->GetState() == ECDMState::InvalidKey);
		TestTrue(TEXT("Decrypter has an invalid key"), Decrypter->GetState() == ECDMState::InvalidKey);
		TestTrue(TEXT("Error names the HTTP code"), S.Client->GetLastErrorMessage().Contains(TEXT("403")));

		TestTrue(TEXT("Retry with a good license"), S.Client->SetLicenseKeyResponseData(nullptr, 200, Utf8(License({ { KidABase64Url, NistKeyBase64Url } }))) == ECDMError::Success);
		TestTrue(TEXT("Decrypter made earlier becomes ready"), Decrypter->GetState() == ECDMState::Ready);
		TestTrue(TEXT("And decrypts"), Decrypter->DecryptInPlace(Data.GetData(), Data.Num(), SampleInfo(KidAHex, "cenc", Hex(CtrIV8Hex))) == ECDMError::Success);
		TestEqual(TEXT("Plaintext"), Data, Hex("6bc1bee22e409f96e93d7e117393172aae2d8a571e03ac9c9eb76fac45af8e51"));
	});

	It(TEXT("MalformedLicensesAreRejected"), [this]()
	{
		const TCHAR* const Bad[] = {
			TEXT("{\"keys\":[{\"kty\":\"oct\",\"kid\":\"ABEiM0RVZneImaq7zN3u_w\""),
			TEXT("{\"keys\":[{\"kty\":\"RSA\",\"kid\":\"ABEiM0RVZneImaq7zN3u_w\",\"k\":\"K34VFiiu0qar9xWICc9PPA\"}]}"),
			TEXT("{\"keys\":[{\"kty\":\"oct\",\"kid\":\"***not base64***\",\"k\":\"K34VFiiu0qar9xWICc9PPA\"}]}"),
		};
		for (const TCHAR* Response : Bad)
		{
			FSession S;
			if (!S.Create(*this, { ClearKeyCandidate(TEXT("cenc"), { KidA }) }))
			{
				return;
			}
			TestTrue(FString::Printf(TEXT("Rejected: %s"), Response), S.Client->SetLicenseKeyResponseData(nullptr, 200, Utf8(Response)) == ECDMError::Failure);
			TestTrue(TEXT("Client has an invalid key"), S.Client->GetState() == ECDMState::InvalidKey);
			TestFalse(TEXT("Error message is set"), S.Client->GetLastErrorMessage().IsEmpty());
		}
	});

	It(TEXT("SessionKeysAreReusedUntilReleased"), [this]()
	{
		FSession S;
		if (!S.Create(*this, { ClearKeyCandidate(TEXT("cenc"), { KidA }) }) ||
			!TestTrue(TEXT("License accepted"), S.Client->SetLicenseKeyResponseData(nullptr, 200, Utf8(License({ { KidABase64Url, NistKeyBase64Url } }))) == ECDMError::Success))
		{
			return;
		}
		// A new client in the same player session (for example after a track switch) must not ask again.
		if (!S.Create(*this, { ClearKeyCandidate(TEXT("cenc"), { KidA }) }))
		{
			return;
		}
		TestTrue(TEXT("Second client is ready without a request"), S.Client->GetState() == ECDMState::Ready);
		TSharedPtr<IMediaCDMDecrypter, ESPMode::ThreadSafe> Decrypter = S.Decrypter(*this, TEXT("audio/mp4"));
		if (Decrypter.IsValid())
		{
			TArray<uint8> Data = Hex(CtrIV8CipherHex);
			TestTrue(TEXT("Cached key decrypts"), Decrypter->DecryptInPlace(Data.GetData(), Data.Num(), SampleInfo(KidAHex, "cenc", Hex(CtrIV8Hex))) == ECDMError::Success);
			TestEqual(TEXT("Plaintext"), Data, Hex("6bc1bee22e409f96e93d7e117393172aae2d8a571e03ac9c9eb76fac45af8e51"));
		}
		// A key id the session does not have yet must still be requested.
		if (S.Create(*this, { ClearKeyCandidate(TEXT("cenc"), { KidA, KidB }) }))
		{
			TestTrue(TEXT("Client with one new kid waits"), S.Client->GetState() == ECDMState::WaitingForKey);
			TArray<uint8> Body;
			FString Method;
			TArray<FString> Headers;
			uint32 Flags = 0;
			S.Client->GetLicenseKeyRequestData(Body, Method, Headers, Flags);
			TestEqual(TEXT("Only the new kid is requested"), FromUtf8(Body, Body.Num()), FString::Printf(TEXT("{\"kids\":[\"%s\"],\"type\":\"temporary\"}"), KidBBase64Url));
		}
		IMediaCDM::Get().ReleasePlayerSessionKeys(S.Session);
		if (S.Create(*this, { ClearKeyCandidate(TEXT("cenc"), { KidA }) }))
		{
			TestTrue(TEXT("After release the key is requested again"), S.Client->GetState() == ECDMState::WaitingForKey);
		}
	});

	It(TEXT("HLSKeyUriAndRawKeyResponse"), [this]()
	{
		FSession S;
		IMediaCDM::FCDMCandidate Candidate;
		Candidate.SchemeId = TEXT("AES-128");
		Candidate.Value = TEXT("identity");
		Candidate.CommonScheme = TEXT("cbc7");
		Candidate.AdditionalElements = TEXT("{\"URI\":\"http://127.0.0.1/keys/key1.bin\"}");
		Candidate.DefaultKIDs.Add(KidA);
		if (!S.Create(*this, { Candidate }))
		{
			return;
		}
		TestTrue(TEXT("Waits for the key"), S.Client->GetState() == ECDMState::WaitingForKey);
		FString URL;
		S.Client->GetLicenseKeyURL(URL);
		TestEqual(TEXT("Key URL is the playlist URI"), URL, FString(TEXT("http://127.0.0.1/keys/key1.bin")));
		S.Client->SetLicenseServerURL(TEXT("http://127.0.0.1/override.bin"));
		S.Client->GetLicenseKeyURL(URL);
		TestEqual(TEXT("An explicit URL overrides the URI"), URL, FString(TEXT("http://127.0.0.1/override.bin")));
		TArray<uint8> Body;
		FString Method;
		TArray<FString> Headers;
		uint32 Flags = 0;
		S.Client->GetLicenseKeyRequestData(Body, Method, Headers, Flags);
		TestEqual(TEXT("Key is fetched with GET"), Method, FString(TEXT("GET")));
		TestTrue(TEXT("No request body"), Body.IsEmpty());

		TestTrue(TEXT("A 15 byte key is rejected"), S.Client->SetLicenseKeyResponseData(nullptr, 200, Hex("2b7e151628aed2a6abf7158809cf4f")) == ECDMError::Failure);
		TestTrue(TEXT("Invalid key state"), S.Client->GetState() == ECDMState::InvalidKey);
		TestTrue(TEXT("A 16 byte key is accepted"), S.Client->SetLicenseKeyResponseData(nullptr, 200, Hex(NistKeyHex)) == ECDMError::Success);
		TestTrue(TEXT("Ready"), S.Client->GetState() == ECDMState::Ready);
		TSharedPtr<IMediaCDMDecrypter, ESPMode::ThreadSafe> Decrypter = S.Decrypter(*this, TEXT("cbc7"));
		if (Decrypter.IsValid())
		{
			TestTrue(TEXT("Segment decrypter is a block stream decrypter"), Decrypter->IsBlockStreamDecrypter());
		}
	});
}

BEGIN_DEFINE_SPEC(FElectraCDMCryptoContractSpec, "Media.Electra.Contract.CDMCrypto", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	TSharedPtr<UE::ElectraCDMSessionTests::FSession> Session;
	TSharedPtr<ElectraCDM::IMediaCDMDecrypter, ESPMode::ThreadSafe> Decrypter;
	bool MakeClearKey(const TCHAR* CommonScheme)
	{
		using namespace UE::ElectraCDMSessionTests;
		Session = MakeShared<FSession>();
		if (!Session->Create(*this, { ClearKeyCandidate(CommonScheme, { KidA }) }) ||
			!TestTrue(TEXT("License accepted"), Session->Client->SetLicenseKeyResponseData(nullptr, 200, Utf8(License({ { KidABase64Url, NistKeyBase64Url } }))) == ElectraCDM::ECDMError::Success))
		{
			return false;
		}
		Decrypter = Session->Decrypter(*this, TEXT("video/mp4"));
		return Decrypter.IsValid();
	}
END_DEFINE_SPEC(FElectraCDMCryptoContractSpec)

void FElectraCDMCryptoContractSpec::Define()
{
	using namespace UE::ElectraCDMSessionTests;

	AfterEach([this]()
	{
		Decrypter.Reset();
		Session.Reset();
	});

	// ISO/IEC 23001-7 9.2: an 8 byte IV fills bytes 0 to 7 of the counter block; bytes 8 to 15 are the block counter from 0.
	It(TEXT("CencEightByteIVAndReuseAcrossSamples"), [this]()
	{
		if (!MakeClearKey(TEXT("cenc")))
		{
			return;
		}
		const TArray<uint8> Plain = Hex("6bc1bee22e409f96e93d7e117393172aae2d8a571e03ac9c9eb76fac45af8e51");
		// The same decrypter is used for consecutive samples; every sample restarts the counter from its own IV.
		for (int32 Round = 0; Round < 2; ++Round)
		{
			TArray<uint8> Data = Hex(CtrIV8CipherHex);
			TestTrue(TEXT("Decrypt whole sample"), Decrypter->DecryptInPlace(Data.GetData(), Data.Num(), SampleInfo(KidAHex, "cenc", Hex(CtrIV8Hex))) == ECDMError::Success);
			TestEqual(FString::Printf(TEXT("Plaintext of sample %d"), Round), Data, Plain);
		}
		TArray<uint8> Data = Hex(CtrIV8CipherHex);
		TestFalse(TEXT("A 12 byte IV is rejected"), Decrypter->DecryptInPlace(Data.GetData(), Data.Num(), SampleInfo(KidAHex, "cenc", Hex("001122334455667788990011"))) == ECDMError::Success);
		TestEqual(TEXT("Data untouched after a bad IV"), Data, Hex(CtrIV8CipherHex));
	});

	// ISO/IEC 23001-7 10.4: cbcs uses a 1:9 pattern (1 encrypted block, 9 clear), the CBC chain continues over the encrypted
	// blocks of a subsample, and a partial block at the end stays clear.
	It(TEXT("CbcsPatternDecryptsOnlyCryptBlocks"), [this]()
	{
		if (!MakeClearKey(TEXT("cbcs")))
		{
			return;
		}
		const TArray<uint8> Header = Filler(5, 0xa0);
		const TArray<uint8> SkipBlocks = Filler(9 * 16, 0x10);
		const TArray<uint8> Tail = Filler(5, 0xf0);
		TArray<uint8> Sample;
		Sample.Append(Header);
		Sample.Append(Hex(NistCbcCipher1));
		Sample.Append(SkipBlocks);
		Sample.Append(Hex(NistCbcCipher2));
		Sample.Append(Tail);

		FMediaCDMSampleInfo Info = SampleInfo(KidAHex, "cbcs", Hex(NistCbcIVHex));
		Info.Pattern.CryptByteBlock = 1;
		Info.Pattern.SkipByteBlock = 9;
		Info.SubSamples = { SubSample(5, 11 * 16 + 5) };
		if (!TestTrue(TEXT("Decrypt"), Decrypter->DecryptInPlace(Sample.GetData(), Sample.Num(), Info) == ECDMError::Success))
		{
			return;
		}
		TArray<uint8> Expected;
		Expected.Append(Header);
		Expected.Append(Hex(NistPlain1));
		Expected.Append(SkipBlocks);
		Expected.Append(Hex(NistPlain2));
		Expected.Append(Tail);
		TestEqual(TEXT("Clear header, skip blocks and partial tail untouched; crypt blocks chained"), Sample, Expected);
	});

	// ISO/IEC 23001-7 10.4.1: for cbcs the constant IV restarts the CBC chain at the start of every subsample.
	It(TEXT("CbcsIVRestartsForEachSubsample"), [this]()
	{
		if (!MakeClearKey(TEXT("cbcs")))
		{
			return;
		}
		TArray<uint8> Sample;
		Sample.Append(Filler(3, 0x01));
		Sample.Append(Hex(NistCbcCipher1));
		Sample.Append(Filler(2, 0x02));
		Sample.Append(Hex(NistCbcCipher1));
		FMediaCDMSampleInfo Info = SampleInfo(KidAHex, "cbcs", Hex(NistCbcIVHex));
		Info.SubSamples = { SubSample(3, 16), SubSample(2, 16) };
		if (!TestTrue(TEXT("Decrypt"), Decrypter->DecryptInPlace(Sample.GetData(), Sample.Num(), Info) == ECDMError::Success))
		{
			return;
		}
		TArray<uint8> Expected;
		Expected.Append(Filler(3, 0x01));
		Expected.Append(Hex(NistPlain1));
		Expected.Append(Filler(2, 0x02));
		Expected.Append(Hex(NistPlain1));
		TestEqual(TEXT("Both subsamples decrypt from the constant IV"), Sample, Expected);

		// A whole sample without subsamples and without pattern: full blocks decrypt, the partial tail stays clear.
		TArray<uint8> Whole = Hex("7649abac8119b246cee98e9b12e9197d5086cb9b507219ee95db113a917678b2");
		Whole.Append(Filler(7, 0x30));
		TestTrue(TEXT("Decrypt whole sample"), Decrypter->DecryptInPlace(Whole.GetData(), Whole.Num(), SampleInfo(KidAHex, "cbcs", Hex(NistCbcIVHex))) == ECDMError::Success);
		TArray<uint8> WholeExpected = Hex("6bc1bee22e409f96e93d7e117393172aae2d8a571e03ac9c9eb76fac45af8e51");
		WholeExpected.Append(Filler(7, 0x30));
		TestEqual(TEXT("Whole sample"), Whole, WholeExpected);
	});

	It(TEXT("UnknownKidAndUnknownSchemeFail"), [this]()
	{
		if (!MakeClearKey(TEXT("cenc")))
		{
			return;
		}
		TArray<uint8> Data = Hex(CtrIV8CipherHex);
		TestTrue(TEXT("Unknown kid fails the decrypt"), Decrypter->DecryptInPlace(Data.GetData(), Data.Num(), SampleInfo(KidBHex, "cenc", Hex(CtrIV8Hex))) != ECDMError::Success);
		TestTrue(TEXT("Error names the kid problem"), Decrypter->GetLastErrorMessage().Contains(TEXT("KID")));
		// With an unknown scheme in the media the scheme from the configuration (cenc) is used.
		TestTrue(TEXT("Scheme falls back to the configuration"), Decrypter->DecryptInPlace(Data.GetData(), Data.Num(), SampleInfo(KidAHex, "cens", Hex(CtrIV8Hex))) == ECDMError::Success);
		TestEqual(TEXT("Plaintext"), Data, Hex("6bc1bee22e409f96e93d7e117393172aae2d8a571e03ac9c9eb76fac45af8e51"));
	});

	// RFC 8216 5.2: without an IV attribute the IV is the media sequence number as a big-endian 16 byte value.
	// The segment decrypter is reused for consecutive segments, each with its own IV and PKCS#7 padding.
	It(TEXT("HLSSegmentsDecryptWithSequenceNumberIV"), [this]()
	{
		TArray<uint8> IV;
		IStreamDecrypterAES128::MakePaddedIVFromUInt64(IV, 0x0102030405060708ULL);
		TestEqual(TEXT("Sequence number IV is big-endian and left padded"), IV, Hex("00000000000000000102030405060708"));

		FSession S;
		IMediaCDM::FCDMCandidate Candidate;
		Candidate.SchemeId = TEXT("AES-128");
		Candidate.Value = TEXT("identity");
		Candidate.CommonScheme = TEXT("cbc7");
		Candidate.AdditionalElements = TEXT("{\"URI\":\"http://127.0.0.1/key.bin\"}");
		Candidate.DefaultKIDs.Add(KidA);
		if (!S.Create(*this, { Candidate }) || !TestTrue(TEXT("Key accepted"), S.Client->SetLicenseKeyResponseData(nullptr, 200, Hex(NistKeyHex)) == ECDMError::Success))
		{
			return;
		}
		TSharedPtr<IMediaCDMDecrypter, ESPMode::ThreadSafe> Segments = S.Decrypter(*this, TEXT("cbc7"));
		if (!Segments.IsValid())
		{
			return;
		}
		struct FSegment { uint64 Sequence; const char* Cipher; const TCHAR* Plain; };
		const FSegment List[] = { { 5, HlsSegment5CipherHex, TEXT("Segment five payload") }, { 6, HlsSegment6CipherHex, TEXT("Segment six!") } };
		for (const FSegment& Segment : List)
		{
			FMediaCDMSampleInfo Info;
			Info.DefaultKID = Hex(KidAHex);
			IStreamDecrypterAES128::MakePaddedIVFromUInt64(Info.IV, Segment.Sequence);
			IMediaCDMDecrypter::IStreamDecryptHandle* Handle = nullptr;
			const bool bStarted = Segments->BlockStreamDecryptStart(Handle, Info) == ECDMError::Success;
			if (!TestTrue(TEXT("Start segment"), bStarted && Handle != nullptr) || Handle == nullptr)
			{
				return;
			}
			TestEqual(TEXT("Block size"), Handle->BlockSize, 16);
			TArray<uint8> Data = Hex(Segment.Cipher);
			int32 NumBytes = 0;
			TestTrue(TEXT("Decrypt final data"), Segments->BlockStreamDecryptInPlace(Handle, NumBytes, Data.GetData(), Data.Num(), true) == ECDMError::Success);
			TestEqual(FString::Printf(TEXT("Segment %llu plaintext without padding"), Segment.Sequence), FromUtf8(Data, NumBytes), FString(Segment.Plain));
			Segments->BlockStreamDecryptEnd(Handle);
		}
	});
}

#endif // WITH_DEV_AUTOMATION_TESTS
