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

namespace UE::ElectraCDMTests
{
	using namespace ElectraCDM;

	// NIST SP 800-38A F.5.1 (CTR) and F.2.1 (CBC) key / vectors.
	const char* const KeyHex = "2b7e151628aed2a6abf7158809cf4f3c";
	const char* const CounterHex = "f0f1f2f3f4f5f6f7f8f9fafbfcfdfeff";
	const char* const PlainHex = "6bc1bee22e409f96e93d7e117393172aae2d8a571e03ac9c9eb76fac45af8e51";
	const char* const CtrCipherHex = "874d6191b620e3261bef6864990db6ce9806f66b7970fdff8617187bb9fffdff";
	const char* const CbcIVHex = "000102030405060708090a0b0c0d0e0f";
	const char* const CbcCipherHex = "7649abac8119b246cee98e9b12e9197d";
	const TCHAR* const KeyIdUuid = TEXT("00112233-4455-6677-8899-aabbccddeeff");
	const TCHAR* const KeyIdBase64Url = TEXT("ABEiM0RVZneImaq7zN3u_w");
	const TCHAR* const KeyBase64Url = TEXT("K34VFiiu0qar9xWICc9PPA");
	constexpr uint32 SchemeCenc = 0x63656e63;

	TArray<uint8> FromHex(const char* Hex)
	{
		TArray<uint8> Bytes;
		IStreamDecrypterAES128::ConvHexStringToBin(Bytes, Hex);
		return Bytes;
	}

	TArray<uint8> ToUtf8(const FString& Text)
	{
		FTCHARToUTF8 Converted(*Text);
		return TArray<uint8>(reinterpret_cast<const uint8*>(Converted.Get()), Converted.Length());
	}

	/** ClearKey client for the NIST key; nullptr if any step fails (reported on the test). */
	struct FClearKeySession
	{
		IMediaCDM::IPlayerSession* Session = nullptr;
		TSharedPtr<IMediaCDMClient, ESPMode::ThreadSafe> Client;

		~FClearKeySession()
		{
			Client.Reset();
			if (Session != nullptr)
			{
				IMediaCDM::Get().ReleasePlayerSessionKeys(Session);
				IMediaCDM::Get().ReleasePlayerSessionID(Session);
			}
		}

		bool Create(FAutomationTestBase& Test)
		{
			Session = IMediaCDM::Get().CreatePlayerSessionID();
			IMediaCDM::FCDMCandidate Candidate;
			Candidate.SchemeId = TEXT("urn:uuid:e2719d58-a985-b3c9-781a-b030af78d30e");
			Candidate.Value = TEXT("ClearKey1.0");
			Candidate.CommonScheme = TEXT("cenc");
			Candidate.DefaultKIDs.Add(KeyIdUuid);
			if (!Test.TestTrue(TEXT("ClearKey client created"), IMediaCDM::Get().CreateDRMClient(Client, Session, { Candidate }) == ECDMError::Success && Client.IsValid()))
			{
				return false;
			}
			Client->PrepareLicenses();
			return Test.TestTrue(TEXT("Client waits for key"), Client->GetState() == ECDMState::WaitingForKey);
		}
	};
}

BEGIN_DEFINE_SPEC(FElectraCDMContractSpec, "Media.Electra.Contract.CDM", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
END_DEFINE_SPEC(FElectraCDMContractSpec)

void FElectraCDMContractSpec::Define()
{
	using namespace UE::ElectraCDMTests;

	It(TEXT("ClearKeyCencDecryptsSubsamplesInPlace"), [this]()
	{
		FClearKeySession Key;
		if (!Key.Create(*this))
		{
			return;
		}
		const FString License = FString::Printf(TEXT("{\"keys\":[{\"kty\":\"oct\",\"kid\":\"%s\",\"k\":\"%s\"}],\"type\":\"temporary\"}"), KeyIdBase64Url, KeyBase64Url);
		if (!TestTrue(TEXT("License accepted"), Key.Client->SetLicenseKeyResponseData(nullptr, 200, ToUtf8(License)) == ECDMError::Success))
		{
			return;
		}
		TSharedPtr<IMediaCDMDecrypter, ESPMode::ThreadSafe> Decrypter;
		if (!TestTrue(TEXT("Decrypter created"), Key.Client->CreateDecrypter(Decrypter, TEXT("video/mp4")) == ECDMError::Success && Decrypter.IsValid()))
		{
			return;
		}
		TestTrue(TEXT("Decrypter ready"), Decrypter->GetState() == ECDMState::Ready);

		// Two subsamples whose encrypted parts continue one CTR keystream: [2 clear][10 enc][3 clear][22 enc].
		const TArray<uint8> Cipher = FromHex(CtrCipherHex);
		const TArray<uint8> Plain = FromHex(PlainHex);
		const uint8 Clear[5] = { 0xa0, 0xa1, 0xa2, 0xa3, 0xa4 };
		TArray<uint8> Sample;
		Sample.Append(Clear, 2);
		Sample.Append(Cipher.GetData(), 10);
		Sample.Append(Clear + 2, 3);
		Sample.Append(Cipher.GetData() + 10, 22);

		FMediaCDMSampleInfo Info;
		IStreamDecrypterAES128::ConvHexStringToBin(Info.DefaultKID, "00112233445566778899aabbccddeeff");
		Info.IV = FromHex(CounterHex);
		Info.Scheme4CC = SchemeCenc;
		FMediaCDMSampleInfo::FSubSample First;
		First.NumClearBytes = 2;
		First.NumEncryptedBytes = 10;
		FMediaCDMSampleInfo::FSubSample Second;
		Second.NumClearBytes = 3;
		Second.NumEncryptedBytes = 22;
		Info.SubSamples = { First, Second };

		if (TestTrue(TEXT("Decrypt"), Decrypter->DecryptInPlace(Sample.GetData(), Sample.Num(), Info) == ECDMError::Success))
		{
			TArray<uint8> Expected;
			Expected.Append(Clear, 2);
			Expected.Append(Plain.GetData(), 10);
			Expected.Append(Clear + 2, 3);
			Expected.Append(Plain.GetData() + 10, 22);
			TestTrue(TEXT("Clear bytes untouched and encrypted bytes match NIST plaintext"), Sample == Expected);
		}

		FMediaCDMSampleInfo WrongKey = Info;
		WrongKey.DefaultKID[0] ^= 0xff;
		TArray<uint8> Untouched = Sample;
		TestFalse(TEXT("Unknown key id does not report success"), Decrypter->DecryptInPlace(Untouched.GetData(), Untouched.Num(), WrongKey) == ECDMError::Success);
	});

	// Fails on current code (excluded in the test project): a JSON body without "keys" (for example a license server error object) is accepted as a success with zero keys.
	It(TEXT("LicenseWithoutKeysIsRejected"), [this]()
	{
		FClearKeySession Key;
		if (!Key.Create(*this))
		{
			return;
		}
		TestFalse(TEXT("License without keys is not a success"), Key.Client->SetLicenseKeyResponseData(nullptr, 200, ToUtf8(TEXT("{\"error\":\"denied\"}"))) == ECDMError::Success);
		TestFalse(TEXT("Client is not Ready without keys"), Key.Client->GetState() == ECDMState::Ready);
	});
}

#endif // WITH_DEV_AUTOMATION_TESTS
