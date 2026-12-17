// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "CoreMinimal.h"
#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "HAL/IConsoleManager.h"
#include "HAL/PlatformProperties.h"
#include "Misc/CoreDelegates.h"
#include "Misc/DataDrivenPlatformInfoRegistry.h"
#include "ElectraHTTPStream.h"
#include "ElectraHTTPStreamBuffer.h"
#include "IElectraPlayerDataCache.h"
#include "Utilities/HttpRangeHeader.h"
#include "Utilities/HashFunctions.h"
#include "ErrorDetail.h"
#include "PlayerRuntimeGlobal.h"
#include "Player/PlayerSessionServices.h"
#include "HTTP/HTTPManager.h"
#include "HTTP/HTTPResponseCache.h"
#include "Player/AdaptiveStreamingPlayerResourceRequest.h"

namespace Electra
{
	namespace Global
	{
		// Runtime globals defined in PlayerRuntimeGlobal.cpp; the tests save and restore them.
		extern int32 NotifyOnMask;
		extern bool bPlatformDecodersMustSuspendFromINI;
	}
}

namespace ElectraRuntimeUtilityTests
{
	using namespace Electra;

	constexpr EAutomationTestFlags TestFlags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

	/** Uses the default error helper macro the way parsers do. */
	struct FErrorHelperUser
	{
		ELECTRA_IMPL_DEFAULT_ERROR_METHODS(Player);
	};

	/** A finished HTTP response holding bytes whose values equal their document offset modulo 256. */
	class FRtuTestResponse : public IElectraHTTPStreamResponse
	{
	public:
		FRtuTestResponse(const FString& InURL, int64 InFirstOffset, int32 InNumBytes, const TArray<FMediaHTTPHeader>& InHeaders, int32 InCode = 200, const FString& InStatusLine = TEXT("HTTP/1.1 200 OK"))
			: URL(InURL), StatusLine(InStatusLine), Headers(InHeaders), Code(InCode)
		{
			TArray<uint8> Bytes;
			Bytes.SetNumUninitialized(InNumBytes);
			for(int32 i = 0; i < InNumBytes; ++i)
			{
				Bytes[i] = (uint8)((InFirstOffset + i) & 255);
			}
			Buffer.AddData(Bytes);
			Buffer.SetEOS();
		}
		EStatus GetStatus() override { return EStatus::Completed; }
		EState GetState() override { return EState::Finished; }
		FString GetErrorMessage() override { return FString(); }
		int32 GetHTTPResponseCode() override { return Code; }
		int64 GetNumResponseBytesReceived() override { return Buffer.GetNumTotalBytesAdded(); }
		int64 GetNumRequestBytesSent() override { return 0; }
		FString GetEffectiveURL() override { return URL; }
		void GetAllHeaders(TArray<FMediaHTTPHeader>& OutHeaders) override { OutHeaders = Headers; }
		FString GetHTTPStatusLine() override { return StatusLine; }
		FString GetContentLengthHeader() override { return FindHeader(TEXT("Content-Length")); }
		FString GetContentRangeHeader() override { return FindHeader(TEXT("Content-Range")); }
		FString GetAcceptRangesHeader() override { return FindHeader(TEXT("Accept-Ranges")); }
		FString GetTransferEncodingHeader() override { return FString(); }
		FString GetContentTypeHeader() override { return FindHeader(TEXT("Content-Type")); }
		IElectraHTTPStreamBuffer& GetResponseData() override { return Buffer; }
		double GetTimeElapsed() override { return 1.5; }
		double GetTimeSinceLastDataArrived() override { return 0.0; }
		double GetTimeUntilNameResolved() override { return 0.25; }
		double GetTimeUntilConnected() override { return 0.5; }
		double GetTimeUntilRequestSent() override { return 0.0; }
		double GetTimeUntilHeadersAvailable() override { return 0.0; }
		double GetTimeUntilFirstByte() override { return 0.75; }
		double GetTimeUntilFinished() override { return 1.0; }
		int32 GetTimingTraces(TArray<FTimingTrace>* OutTraces, int32 InNumToRemove) override { return 0; }
		void SetEnableTimingTraces() override {}
	private:
		FString FindHeader(const TCHAR* InName) const
		{
			for(const FMediaHTTPHeader& Hdr : Headers)
			{
				if (Hdr.Header.Equals(InName, ESearchCase::IgnoreCase))
				{
					return Hdr.Value;
				}
			}
			return FString();
		}
		FString URL;
		FString StatusLine;
		TArray<FMediaHTTPHeader> Headers;
		int32 Code = 200;
		FElectraHTTPStreamBuffer Buffer;
	};

	TArray<FMediaHTTPHeader> RtuDefaultHeaders()
	{
		TArray<FMediaHTTPHeader> Headers;
		Headers.Emplace(FMediaHTTPHeader(TEXT("Content-Type"), TEXT("video/mp4")));
		Headers.Emplace(FMediaHTTPHeader(TEXT("Date"), TEXT("Mon, 14 Dec 2026 10:00:00 GMT")));
		Headers.Emplace(FMediaHTTPHeader(TEXT("Content-Length"), TEXT("999")));
		Headers.Emplace(FMediaHTTPHeader(TEXT("Content-Range"), TEXT("bytes 0-998/999")));
		Headers.Emplace(FMediaHTTPHeader(TEXT("X-Edge"), TEXT("node7")));
		return Headers;
	}

	/** Cache item for bytes [InStart, InEnd] of a document of InDocSize bytes. */
	TSharedPtrTS<IHTTPResponseCache::FCacheItem> RtuMakeItem(const FString& InURL, int64 InStart, int64 InEnd, int64 InDocSize, EStreamType InStreamType = EStreamType::Unsupported, int32 InQuality = 0, int32 InMaxQuality = 0)
	{
		TSharedPtrTS<IHTTPResponseCache::FCacheItem> Item = MakeSharedTS<IHTTPResponseCache::FCacheItem>();
		Item->RequestedURL = InURL;
		Item->EffectiveURL = InURL;
		Item->Range.SetStart(InStart);
		Item->Range.SetEndIncluding(InEnd);
		Item->Range.DocumentSize = InDocSize;
		Item->Quality.StreamType = InStreamType;
		Item->Quality.QualityIndex = InQuality;
		Item->Quality.MaxQualityIndex = InMaxQuality;
		Item->Response = MakeShared<FRtuTestResponse, ESPMode::ThreadSafe>(InURL, InStart, (int32)(InEnd - InStart + 1), RtuDefaultHeaders());
		return Item;
	}

	IHTTPResponseCache::EScatterResult RtuLookup(const TSharedPtrTS<IHTTPResponseCache>& InCache, const FString& InURL, int64 InStart, int64 InEnd, TSharedPtrTS<IHTTPResponseCache::FCacheItem>& OutItem, const IHTTPResponseCache::FQualityInfo& InQuality = IHTTPResponseCache::FQualityInfo())
	{
		ElectraHTTPStream::FHttpRange Range;
		Range.SetStart(InStart);
		Range.SetEndIncluding(InEnd);
		return InCache->GetScatteredCacheEntity(OutItem, InURL, Range, InQuality);
	}

	/** Reads the remaining bytes of a response buffer without consuming them. */
	TArray<uint8> RtuPeek(IElectraHTTPStreamResponsePtr InResponse)
	{
		TArray<uint8> Out;
		if (InResponse.IsValid())
		{
			const uint8* Data = nullptr;
			int64 Num = 0;
			InResponse->GetResponseData().LockBuffer(Data, Num);
			if (Data && Num > 0)
			{
				Out.Append(Data, (int32)Num);
			}
			InResponse->GetResponseData().UnlockBuffer(0);
		}
		return Out;
	}

	bool RtuBytesAreOffsets(const TArray<uint8>& InBytes, int64 InFirstOffset)
	{
		for(int32 i = 0; i < InBytes.Num(); ++i)
		{
			if (InBytes[i] != (uint8)((InFirstOffset + i) & 255))
			{
				return false;
			}
		}
		return true;
	}

	bool RtuHasHeader(const TArray<FMediaHTTPHeader>& InHeaders, const TCHAR* InName)
	{
		return InHeaders.ContainsByPredicate([InName](const FMediaHTTPHeader& H) { return H.Header.Equals(InName, ESearchCase::IgnoreCase); });
	}

	/** In-memory external data cache that answers synchronously and records what it was given. */
	class FRtuExternalCache : public IElectraPlayerDataCache
	{
	public:
		struct FEntry
		{
			FItemInfo Info;
			FCacheDataPtr Data;
		};
		TArray<FEntry> Entries;
		TArray<FItemInfo> Queries;

		void AddElementToCache(const FItemInfo& InItemInfoToCache, FCacheDataPtr InDataToCache) override
		{
			Entries.Add({ InItemInfoToCache, InDataToCache });
		}
		void GetElementFromCache(const FItemInfo& InItemToGetFromCache, FCachedDataReadCompleted InCompletionDelegate) override
		{
			Queries.Add(InItemToGetFromCache);
			for(const FEntry& Entry : Entries)
			{
				if (Entry.Info.URI.Equals(InItemToGetFromCache.URI) && Entry.Info.Range.Start == InItemToGetFromCache.Range.Start && Entry.Info.Range.EndIncluding == InItemToGetFromCache.Range.EndIncluding)
				{
					InCompletionDelegate.ExecuteIfBound(ECacheResult::Hit, Entry.Info, Entry.Data);
					return;
				}
			}
			InCompletionDelegate.ExecuteIfBound(ECacheResult::Miss, InItemToGetFromCache, nullptr);
		}
	};

	/** Counts background / foreground notifications. */
	struct FRtuBGFGCounter
	{
		int32 NumBackground = 0;
		int32 NumForeground = 0;
	};

	TSharedPtrTS<FFGBGNotificationHandlers> RtuMakeBGFGHandler(const TSharedPtr<FRtuBGFGCounter, ESPMode::ThreadSafe>& InCounter)
	{
		TSharedPtrTS<FFGBGNotificationHandlers> Handler = MakeSharedTS<FFGBGNotificationHandlers>();
		Handler->WillEnterBackground = [InCounter]() { ++InCounter->NumBackground; };
		Handler->HasEnteredForeground = [InCounter]() { ++InCounter->NumForeground; };
		return Handler;
	}
}

using namespace ElectraRuntimeUtilityTests;

/*********************************************************************************************************************/
// Hash functions.

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraRtuCrc32VectorsTest, "Media.Electra.Contract.HashFunctions.Crc32KnownVectors", ElectraRuntimeUtilityTests::TestFlags)
bool FElectraRtuCrc32VectorsTest::RunTest(const FString& Parameters)
{
	// CRC-32 (ISO-HDLC, reflected polynomial 0xEDB88320, init and final xor 0xFFFFFFFF).
	const char* Check = "123456789";
	TestEqual(TEXT("CRC-32 check value"), HashFunctions::CRC::Calc32(Check, 9), (uint32)0xCBF43926U);
	TestEqual(TEXT("CRC-32 of 'a'"), HashFunctions::CRC::Calc32("a", 1), (uint32)0xE8B7BE43U);
	const char* Fox = "The quick brown fox jumps over the lazy dog";
	TestEqual(TEXT("CRC-32 of the fox sentence"), HashFunctions::CRC::Calc32(Fox, 43), (uint32)0x414FA339U);
	TestEqual(TEXT("CRC-32 of nothing is 0"), HashFunctions::CRC::Calc32(nullptr, 0), (uint32)0);
	TestEqual(TEXT("Negative length is treated as empty"), HashFunctions::CRC::Calc32(Check, -5), (uint32)0);

	TArray<uint8> Zeros;
	Zeros.SetNumZeroed(1 << 20);
	TestEqual(TEXT("CRC-32 of 1 MiB of zeros"), HashFunctions::CRC::Calc32(Zeros.GetData(), Zeros.Num()), (uint32)0xA738EA1CU);

	// Running update over pieces equals the one-shot value.
	uint32 Running = ~0U;
	Running = HashFunctions::CRC::Update32(Running, Fox, 10);
	Running = HashFunctions::CRC::Update32(Running, Fox + 10, 0);
	Running = HashFunctions::CRC::Update32(Running, Fox + 10, 33);
	TestEqual(TEXT("CRC-32 running update"), ~Running, (uint32)0x414FA339U);

	const char* Fox2 = "The quick brown fox jumps over the lazy dot";
	TestNotEqual(TEXT("A one byte change changes the CRC-32"), HashFunctions::CRC::Calc32(Fox2, 43), (uint32)0x414FA339U);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraRtuCrc64VectorsTest, "Media.Electra.Contract.HashFunctions.Crc64KnownVectors", ElectraRuntimeUtilityTests::TestFlags)
bool FElectraRtuCrc64VectorsTest::RunTest(const FString& Parameters)
{
	// CRC-64/XZ (ECMA-182 polynomial in reflected form 0xC96C5795D7870F42, init and final xor all ones).
	const char* Check = "123456789";
	TestEqual(TEXT("CRC-64 check value"), HashFunctions::CRC::Calc64(Check, 9), (uint64)0x995DC9BBDF1939FAULL);
	TestEqual(TEXT("CRC-64 of 'a'"), HashFunctions::CRC::Calc64("a", 1), (uint64)0x330284772E652B05ULL);
	const char* Fox = "The quick brown fox jumps over the lazy dog";
	TestEqual(TEXT("CRC-64 of the fox sentence"), HashFunctions::CRC::Calc64(Fox, 43), (uint64)0x5B5EB8C2E54AA1C4ULL);
	TestEqual(TEXT("CRC-64 of nothing is 0"), HashFunctions::CRC::Calc64(nullptr, 0), (uint64)0);
	TestEqual(TEXT("Negative length is treated as empty"), HashFunctions::CRC::Calc64(Check, -1), (uint64)0);

	uint64 Running = ~0ULL;
	for(int32 i = 0; i < 43; ++i)
	{
		Running = HashFunctions::CRC::Update64(Running, Fox + i, 1);
	}
	TestEqual(TEXT("CRC-64 byte by byte update"), ~Running, (uint64)0x5B5EB8C2E54AA1C4ULL);
	TestEqual(TEXT("Update with zero bytes returns the input value"), HashFunctions::CRC::Update64(0x1234ULL, Fox, 0), (uint64)0x1234ULL);
	TestEqual(TEXT("Update32 with zero bytes returns the input value"), HashFunctions::CRC::Update32(0x5678U, Fox, 0), (uint32)0x5678U);
	return true;
}

/*********************************************************************************************************************/
// Error detail.

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraRtuErrorDetailStateTest, "Media.Electra.Contract.ErrorDetail.SetGetAndStatePredicates", ElectraRuntimeUtilityTests::TestFlags)
bool FElectraRtuErrorDetailStateTest::RunTest(const FString& Parameters)
{
	FErrorDetail Err;
	TestTrue(TEXT("Default is OK"), Err.IsOK());
	TestFalse(TEXT("Default is not set"), Err.IsSet());
	TestFalse(TEXT("Default is not an error"), Err.IsError());
	TestFalse(TEXT("Default is not aborted"), Err.WasAborted());
	TestFalse(TEXT("Default is not try-again"), Err.IsTryAgain());
	TestEqual(TEXT("Default error code"), Err.GetError(), (UEMediaError)UEMEDIA_ERROR_OK);
	TestTrue(TEXT("Default facility"), Err.GetFacility() == Facility::EFacility::Unknown);
	TestEqual(TEXT("Default code"), (int32)Err.GetCode(), 0);

	// Each field alone makes the detail "set".
	TestTrue(TEXT("A message alone makes it set"), FErrorDetail().SetMessage(TEXT("m")).IsSet());
	TestTrue(TEXT("A message alone is an error"), FErrorDetail().SetMessage(TEXT("m")).IsError());
	TestTrue(TEXT("A platform message alone makes it set"), FErrorDetail().SetPlatformMessage(TEXT("p")).IsSet());
	TestTrue(TEXT("A code alone makes it set"), FErrorDetail().SetCode(3).IsSet());
	TestTrue(TEXT("A facility alone makes it set"), FErrorDetail().SetFacility(Facility::EFacility::ABR).IsSet());
	TestFalse(TEXT("A facility alone is not OK"), FErrorDetail().SetFacility(Facility::EFacility::ABR).IsOK());

	// Chained setters return the same object.
	FErrorDetail& Same = Err.SetError(UEMEDIA_ERROR_FORMAT_ERROR).SetFacility(Facility::EFacility::HTTPReader).SetCode(65535).SetMessage(TEXT("bad box")).SetPlatformMessage(TEXT("os said no"));
	TestTrue(TEXT("Setters chain on the same object"), &Same == &Err);
	TestEqual(TEXT("Error"), Err.GetError(), (UEMediaError)UEMEDIA_ERROR_FORMAT_ERROR);
	TestTrue(TEXT("Facility"), Err.GetFacility() == Facility::EFacility::HTTPReader);
	TestEqual(TEXT("Largest code kept"), (int32)Err.GetCode(), 65535);
	TestEqual(TEXT("Message"), Err.GetMessage(), FString(TEXT("bad box")));
	TestEqual(TEXT("Platform message"), Err.GetPlatformMessage(), FString(TEXT("os said no")));
	TestTrue(TEXT("Is an error"), Err.IsError());

	// A later set overwrites, it does not append.
	Err.SetMessage(TEXT("second"));
	TestEqual(TEXT("Message is replaced"), Err.GetMessage(), FString(TEXT("second")));

	// Abort is set but not an error and not OK.
	FErrorDetail Aborted;
	Aborted.SetError(UEMEDIA_ERROR_ABORTED);
	TestTrue(TEXT("Aborted is set"), Aborted.IsSet());
	TestTrue(TEXT("Aborted is reported"), Aborted.WasAborted());
	TestFalse(TEXT("Aborted is not an error"), Aborted.IsError());
	TestFalse(TEXT("Aborted is not OK"), Aborted.IsOK());

	FErrorDetail TryAgain;
	TryAgain.SetTryAgain();
	TestTrue(TEXT("Try-again is reported"), TryAgain.IsTryAgain());
	TestEqual(TEXT("Try-again error value"), TryAgain.GetError(), (UEMediaError)UEMEDIA_ERROR_TRY_AGAIN);
	TestTrue(TEXT("Try-again counts as an error"), TryAgain.IsError());

	// Copies are independent.
	FErrorDetail Copy(Err);
	Err.Clear();
	TestTrue(TEXT("Clear makes it OK"), Err.IsOK());
	TestTrue(TEXT("Clear empties the message"), Err.GetMessage().IsEmpty() && Err.GetPlatformMessage().IsEmpty());
	TestTrue(TEXT("Clear resets the facility"), Err.GetFacility() == Facility::EFacility::Unknown);
	TestEqual(TEXT("Clear resets the code"), (int32)Err.GetCode(), 0);
	TestEqual(TEXT("A copy keeps its values"), Copy.GetMessage(), FString(TEXT("second")));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraRtuErrorDetailFormatTest, "Media.Electra.Contract.ErrorDetail.PrintableFormat", ElectraRuntimeUtilityTests::TestFlags)
bool FElectraRtuErrorDetailFormatTest::RunTest(const FString& Parameters)
{
	FErrorDetail Err;
	TestEqual(TEXT("Empty detail"), Err.GetPrintable(), FString(TEXT("error=0 in Unknown: code 0, \"\"")));

	Err.SetError(UEMEDIA_ERROR_FORMAT_ERROR).SetFacility(Facility::EFacility::Player).SetCode(42).SetMessage(TEXT("bad box"));
	TestEqual(TEXT("Without platform message"), Err.GetPrintable(), FString(TEXT("error=8 in Player: code 42, \"bad box\"")));

	Err.SetPlatformMessage(TEXT("0x80004005"));
	TestEqual(TEXT("With platform message"), Err.GetPrintable(), FString(TEXT("error=8 in Player: code 42, \"bad box\"; platform message \"0x80004005\"")));

	FErrorDetail Big;
	Big.SetError(UEMEDIA_ERROR_OOM).SetFacility(Facility::EFacility::Utility).SetCode(65535);
	TestEqual(TEXT("Large values"), Big.GetPrintable(), FString(TEXT("error=-2147483648 in Utility: code 65535, \"\"")));

	FErrorDetail Last;
	Last.SetFacility(Facility::EFacility::LastEntry);
	TestTrue(TEXT("Facility without a name prints as ???"), Last.GetPrintable().Contains(TEXT(" in ???:")));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraRtuErrorDetailHelperTest, "Media.Electra.Contract.ErrorDetail.DefaultCreateErrorHelper", ElectraRuntimeUtilityTests::TestFlags)
bool FElectraRtuErrorDetailHelperTest::RunTest(const FString& Parameters)
{
	const FErrorDetail Err = FErrorHelperUser::CreateError(TEXT("missing moov"), 7);
	TestEqual(TEXT("Default error is a format error"), Err.GetError(), (UEMediaError)UEMEDIA_ERROR_FORMAT_ERROR);
	TestTrue(TEXT("Facility from the macro"), Err.GetFacility() == Facility::EFacility::Player);
	TestEqual(TEXT("Code"), (int32)Err.GetCode(), 7);
	TestEqual(TEXT("Message"), Err.GetMessage(), FString(TEXT("missing moov")));
	TestTrue(TEXT("Is an error"), Err.IsError());

	const FErrorDetail Explicit = FErrorHelperUser::CreateError(TEXT("x"), 1, UEMEDIA_ERROR_READ_ERROR);
	TestEqual(TEXT("Explicit error value is kept"), Explicit.GetError(), (UEMediaError)UEMEDIA_ERROR_READ_ERROR);

	const FErrorDetail OkMapped = FErrorHelperUser::CreateError(TEXT("x"), 1, UEMEDIA_ERROR_OK);
	TestEqual(TEXT("OK is turned into the generic detail error"), OkMapped.GetError(), (UEMediaError)UEMEDIA_ERROR_DETAIL);
	TestTrue(TEXT("An error created with OK is still an error"), OkMapped.IsError());
	return true;
}

/*********************************************************************************************************************/
// Runtime globals.

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraRtuGlobalsPlatformTest, "Media.Electra.Contract.RuntimeGlobals.PlatformIdentityAndAnalytics", ElectraRuntimeUtilityTests::TestFlags)
bool FElectraRtuGlobalsPlatformTest::RunTest(const FString& Parameters)
{
	TestEqual(TEXT("Platform name is the ini platform name"), Electra::GetPlatformName(), FString(FPlatformProperties::IniPlatformName()));
	TestTrue(TEXT("Platform GUID is valid"), Electra::GetPlatformGuid().IsValid());
	const FDataDrivenPlatformInfo& Info = FDataDrivenPlatformInfoRegistry::GetPlatformInfo(FString(FPlatformProperties::IniPlatformName()));
	if (Info.GlobalIdentifier.IsValid())
	{
		TestEqual(TEXT("Platform GUID matches the data driven platform info"), Electra::GetPlatformGuid(), Info.GlobalIdentifier);
	}
	TestFalse(TEXT("An unknown analytics event is not enabled"), Electra::IsAnalyticsEventEnabled(TEXT("NoSuchElectraEvent_9d1")));
	TestFalse(TEXT("An empty analytics event name is not enabled"), Electra::IsAnalyticsEventEnabled(FString()));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraRtuGlobalsSuspendListTest, "Media.Electra.Contract.RuntimeGlobals.BackgroundSuspendPlatformList", ElectraRuntimeUtilityTests::TestFlags)
bool FElectraRtuGlobalsSuspendListTest::RunTest(const FString& Parameters)
{
	IConsoleVariable* ListVar = IConsoleManager::Get().FindConsoleVariable(TEXT("ElectraPlayer.BackgroundSuspendedPlatforms"));
	IConsoleVariable* ForceVar = IConsoleManager::Get().FindConsoleVariable(TEXT("ElectraPlayer.bBackgroundSuspendPlatform"));
	IConsoleVariable* NeverVar = IConsoleManager::Get().FindConsoleVariable(TEXT("ElectraPlayer.bBackgroundNotSuspendPlatform"));
	if (!TestNotNull(TEXT("Platform list variable exists"), ListVar) || !TestNotNull(TEXT("Force variable exists"), ForceVar) || !TestNotNull(TEXT("Never variable exists"), NeverVar))
	{
		return false;
	}
	const FString SavedList = ListVar->GetString();
	const bool bSavedForce = ForceVar->GetBool();
	const bool bSavedNever = NeverVar->GetBool();
	const int32 SavedMask = Global::NotifyOnMask;
	const bool bSavedIni = Global::bPlatformDecodersMustSuspendFromINI;

	Global::bPlatformDecodersMustSuspendFromINI = false;
	ForceVar->Set(false, ECVF_SetByCode);
	NeverVar->Set(false, ECVF_SetByCode);
	const FString Name = Electra::GetPlatformName();

	ListVar->Set(TEXT(""), ECVF_SetByCode);
	TestFalse(TEXT("Empty list: no suspend"), Electra::MustSuspendDecodersInBackground(false));
	TestTrue(TEXT("Decoder preference always suspends"), Electra::MustSuspendDecodersInBackground(true));

	ListVar->Set(TEXT("NoSuchPlatformA,NoSuchPlatformB"), ECVF_SetByCode);
	TestFalse(TEXT("Other platforms: no suspend"), Electra::MustSuspendDecodersInBackground(false));

	ListVar->Set(*(TEXT("NoSuchPlatformA,") + Name.ToLower()), ECVF_SetByCode);
	TestTrue(TEXT("This platform, any case: suspend"), Electra::MustSuspendDecodersInBackground(false));

	ListVar->Set(TEXT(""), ECVF_SetByCode);
	ListVar->Set(TEXT("*"), ECVF_SetByCode);
	TestTrue(TEXT("Wildcard: suspend"), Electra::MustSuspendDecodersInBackground(false));

	ListVar->Set(*FString::Printf(TEXT("NoSuchPlatformA=1,%s=2"), *Name), ECVF_SetByCode);
	TestTrue(TEXT("Platform with mode: suspend"), Electra::MustSuspendDecodersInBackground(false));
	TestEqual(TEXT("Mode value sets the notification mask"), Global::NotifyOnMask, 2);

	ListVar->Set(*FString::Printf(TEXT("%s=9"), *Name), ECVF_SetByCode);
	TestEqual(TEXT("Out of range mode keeps the current mask"), Global::NotifyOnMask, 2);
	ListVar->Set(TEXT("*=3"), ECVF_SetByCode);
	TestEqual(TEXT("Wildcard with mode sets the mask"), Global::NotifyOnMask, 3);

	const FGuid Guid = Electra::GetPlatformGuid();
	FDataDrivenPlatformInfo const& Info = FDataDrivenPlatformInfoRegistry::GetPlatformInfo(Name);
	if (Info.GlobalIdentifier.IsValid())
	{
		ListVar->Set(TEXT(""), ECVF_SetByCode);
		ListVar->Set(*FString::Printf(TEXT("%s=1"), *Guid.ToString(EGuidFormats::DigitsWithHyphens)), ECVF_SetByCode);
		TestTrue(TEXT("Platform GUID: suspend"), Electra::MustSuspendDecodersInBackground(false));
		TestEqual(TEXT("Platform GUID with mode sets the mask"), Global::NotifyOnMask, 1);
	}
	ListVar->Set(*FGuid(1, 2, 3, 4).ToString(EGuidFormats::DigitsWithHyphens), ECVF_SetByCode);
	TestFalse(TEXT("Another GUID: no suspend"), Electra::MustSuspendDecodersInBackground(false));

	ListVar->Set(TEXT(""), ECVF_SetByCode);
	ForceVar->Set(true, ECVF_SetByCode);
	TestTrue(TEXT("Force variable: suspend"), Electra::MustSuspendDecodersInBackground(false));
	NeverVar->Set(true, ECVF_SetByCode);
	TestFalse(TEXT("Never variable wins over force"), Electra::MustSuspendDecodersInBackground(false));
	TestFalse(TEXT("Never variable wins over decoder preference"), Electra::MustSuspendDecodersInBackground(true));

	// Restore.
	NeverVar->Set(bSavedNever, ECVF_SetByCode);
	ForceVar->Set(bSavedForce, ECVF_SetByCode);
	ListVar->Set(*SavedList, ECVF_SetByCode);
	Global::NotifyOnMask = SavedMask;
	Global::bPlatformDecodersMustSuspendFromINI = bSavedIni;
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraRtuGlobalsSuspendModeTextTest, "Media.Electra.Contract.RuntimeGlobals.NonNumericSuspendModeKeepsDefault", ElectraRuntimeUtilityTests::TestFlags)
bool FElectraRtuGlobalsSuspendModeTextTest::RunTest(const FString& Parameters)
{
	IConsoleVariable* ListVar = IConsoleManager::Get().FindConsoleVariable(TEXT("ElectraPlayer.BackgroundSuspendedPlatforms"));
	if (!TestNotNull(TEXT("Platform list variable exists"), ListVar))
	{
		return false;
	}
	const FString SavedList = ListVar->GetString();
	const int32 SavedMask = Global::NotifyOnMask;
	const FString Name = Electra::GetPlatformName();

	// Start from a known mask, then give a mode that is not a number: the mask in effect must be kept.
	ListVar->Set(*FString::Printf(TEXT("%s=2"), *Name), ECVF_SetByCode);
	TestEqual(TEXT("Numeric mode sets the mask"), Global::NotifyOnMask, 2);
	ListVar->Set(*FString::Printf(TEXT("%s=background"), *Name), ECVF_SetByCode);
	TestEqual(TEXT("Non-numeric mode keeps the current mask"), Global::NotifyOnMask, 2);
	ListVar->Set(*FString::Printf(TEXT("%s="), *Name), ECVF_SetByCode);
	TestEqual(TEXT("Empty mode keeps the current mask"), Global::NotifyOnMask, 2);

	ListVar->Set(*SavedList, ECVF_SetByCode);
	Global::NotifyOnMask = SavedMask;
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraRtuGlobalsBGFGTest, "Media.Electra.Contract.RuntimeGlobals.BackgroundForegroundHandlers", ElectraRuntimeUtilityTests::TestFlags)
bool FElectraRtuGlobalsBGFGTest::RunTest(const FString& Parameters)
{
	const int32 SavedMask = Global::NotifyOnMask;
	TSharedPtr<FRtuBGFGCounter, ESPMode::ThreadSafe> CountBoth = MakeShared<FRtuBGFGCounter, ESPMode::ThreadSafe>();
	TSharedPtr<FRtuBGFGCounter, ESPMode::ThreadSafe> CountBg = MakeShared<FRtuBGFGCounter, ESPMode::ThreadSafe>();
	TSharedPtr<FRtuBGFGCounter, ESPMode::ThreadSafe> CountGone = MakeShared<FRtuBGFGCounter, ESPMode::ThreadSafe>();
	TSharedPtrTS<FFGBGNotificationHandlers> Both = RtuMakeBGFGHandler(CountBoth);
	TSharedPtrTS<FFGBGNotificationHandlers> BgOnly = RtuMakeBGFGHandler(CountBg);
	TSharedPtrTS<FFGBGNotificationHandlers> Gone = RtuMakeBGFGHandler(CountGone);

	// The mask in effect when a handler is added decides which events it gets.
	Global::NotifyOnMask = 3;
	TestFalse(TEXT("Not in background when added"), Electra::AddBGFGNotificationHandler(Both));
	Electra::AddBGFGNotificationHandler(Gone);
	Global::NotifyOnMask = 1;
	TestFalse(TEXT("Not in background when added (background only)"), Electra::AddBGFGNotificationHandler(BgOnly));
	// A handler that was released is skipped.
	Gone.Reset();

	FCoreDelegates::ApplicationWillDeactivateDelegate.Broadcast();
	TestEqual(TEXT("Deactivate reaches the handler that asked for it"), CountBoth->NumBackground, 1);
	TestEqual(TEXT("Deactivate does not reach a background-only handler"), CountBg->NumBackground, 0);
	TestEqual(TEXT("Released handler is not called"), CountGone->NumBackground, 0);
	Global::NotifyOnMask = 2;
	TSharedPtr<FRtuBGFGCounter, ESPMode::ThreadSafe> CountLate = MakeShared<FRtuBGFGCounter, ESPMode::ThreadSafe>();
	TSharedPtrTS<FFGBGNotificationHandlers> Late = RtuMakeBGFGHandler(CountLate);
	TestTrue(TEXT("Adding while deactivated reports the suspended state"), Electra::AddBGFGNotificationHandler(Late));
	Global::NotifyOnMask = 1;
	Electra::RemoveBGFGNotificationHandler(Late);
	FCoreDelegates::ApplicationHasReactivatedDelegate.Broadcast();
	TestEqual(TEXT("Reactivate reaches the handler"), CountBoth->NumForeground, 1);
	TestEqual(TEXT("Reactivate does not reach a background-only handler"), CountBg->NumForeground, 0);
	TestEqual(TEXT("A removed handler is not called"), CountLate->NumForeground, 0);

	FCoreDelegates::ApplicationWillEnterBackgroundDelegate.Broadcast();
	TestEqual(TEXT("Background reaches both handlers (1)"), CountBoth->NumBackground, 2);
	TestEqual(TEXT("Background reaches both handlers (2)"), CountBg->NumBackground, 1);
	TSharedPtr<FRtuBGFGCounter, ESPMode::ThreadSafe> CountLate2 = MakeShared<FRtuBGFGCounter, ESPMode::ThreadSafe>();
	TSharedPtrTS<FFGBGNotificationHandlers> Late2 = RtuMakeBGFGHandler(CountLate2);
	TestTrue(TEXT("Adding while in background reports the suspended state"), Electra::AddBGFGNotificationHandler(Late2));
	Electra::RemoveBGFGNotificationHandler(Late2);
	FCoreDelegates::ApplicationHasEnteredForegroundDelegate.Broadcast();
	TestEqual(TEXT("Foreground reaches both handlers (1)"), CountBoth->NumForeground, 2);
	TestEqual(TEXT("Foreground reaches both handlers (2)"), CountBg->NumForeground, 1);
	TestFalse(TEXT("Back in foreground when added"), Electra::AddBGFGNotificationHandler(Late2));

	// Remove takes out every registration of the handler.
	Electra::AddBGFGNotificationHandler(Both);
	Electra::RemoveBGFGNotificationHandler(Both);
	Electra::RemoveBGFGNotificationHandler(BgOnly);
	Electra::RemoveBGFGNotificationHandler(Late2);
	FCoreDelegates::ApplicationWillEnterBackgroundDelegate.Broadcast();
	FCoreDelegates::ApplicationHasEnteredForegroundDelegate.Broadcast();
	TestEqual(TEXT("Removed handlers get nothing (1)"), CountBoth->NumBackground, 2);
	TestEqual(TEXT("Removed handlers get nothing (2)"), CountBg->NumBackground, 1);
	TestEqual(TEXT("Removed handlers get nothing (3)"), CountLate2->NumBackground, 0);

	// Expired weak entries of the released handler stay harmless; remove them by identity of a null pointer.
	Electra::RemoveBGFGNotificationHandler(nullptr);
	Global::NotifyOnMask = SavedMask;
	return true;
}

/*********************************************************************************************************************/
// HTTP response cache (round 2 of tests: wrapped responses, open ranges, eviction order, external cache).

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraRtuCacheWrappedResponseTest, "Media.Electra.Contract.ResponseCache2.FullHitWrapsResponseWithOwnReadPosition", ElectraRuntimeUtilityTests::TestFlags)
bool FElectraRtuCacheWrappedResponseTest::RunTest(const FString& Parameters)
{
	TSharedPtrTS<IHTTPResponseCache> Cache = IHTTPResponseCache::Create(1 << 20, 16, nullptr);
	const FString URL(TEXT("https://cdn.example/init.mp4"));
	Cache->CacheEntity(RtuMakeItem(URL, 0, 99, 100));

	TSharedPtrTS<IHTTPResponseCache::FCacheItem> A, B;
	TestEqual(TEXT("First full hit"), RtuLookup(Cache, URL, 0, 99, A), IHTTPResponseCache::EScatterResult::FullHit);
	TestEqual(TEXT("Second full hit"), RtuLookup(Cache, URL, 0, 99, B), IHTTPResponseCache::EScatterResult::FullHit);
	if (!TestTrue(TEXT("Responses present"), A.IsValid() && A->Response.IsValid() && B.IsValid() && B->Response.IsValid()))
	{
		return false;
	}
	IElectraHTTPStreamResponsePtr RA = A->Response;
	IElectraHTTPStreamBuffer& BufA = RA->GetResponseData();
	TestEqual(TEXT("All bytes readable"), BufA.GetNumBytesAvailableForRead(), (int64)100);
	TestTrue(TEXT("Wrapped buffer reports EOS"), BufA.GetEOS());
	TestFalse(TEXT("Wrapped buffer is not cachable again"), BufA.IsCachable());
	TestEqual(TEXT("Total bytes come from the original"), BufA.GetNumTotalBytesAdded(), (int64)100);

	const uint8* Data = nullptr;
	int64 Num = 0;
	BufA.LockBuffer(Data, Num);
	TestEqual(TEXT("Lock gives all bytes"), Num, (int64)100);
	TestTrue(TEXT("First byte value"), Data != nullptr && Num >= 100 && Data[0] == 0 && Data[99] == 99);
	BufA.UnlockBuffer(40);
	TestEqual(TEXT("Consumed bytes are handed out"), BufA.GetNumTotalBytesHandedOut(), (int64)40);
	TestEqual(TEXT("Remaining bytes"), BufA.GetNumBytesAvailableForRead(), (int64)60);
	TestFalse(TEXT("Not all consumed"), BufA.HasAllDataBeenConsumed());
	BufA.LockBuffer(Data, Num);
	TestTrue(TEXT("Read continues at the consumed position"), Num == 60 && Data[0] == 40);
	BufA.UnlockBuffer(60);
	TestTrue(TEXT("All consumed"), BufA.HasAllDataBeenConsumed());

	// Writes to the wrapper are ignored.
	TArray<uint8> Extra;
	Extra.SetNumZeroed(10);
	BufA.AddData(Extra);
	BufA.SetEOS();
	BufA.ClearEOS();
	BufA.SetIsCachable(true);
	TestEqual(TEXT("Writes do not change the size"), BufA.GetNumTotalBytesAdded(), (int64)100);
	TestTrue(TEXT("EOS stays set"), BufA.GetEOS());

	// The second response has its own read position.
	TArray<uint8> BytesB = RtuPeek(B->Response);
	TestEqual(TEXT("Second response unaffected by reads of the first"), BytesB.Num(), 100);
	TestTrue(TEXT("Second response content"), RtuBytesAreOffsets(BytesB, 0));

	TestTrue(TEXT("Rewind succeeds"), BufA.RewindToBeginning());
	TestEqual(TEXT("Rewind restores all bytes"), BufA.GetNumBytesAvailableForRead(), (int64)100);
	TestEqual(TEXT("Rewind resets handed out count"), BufA.GetNumTotalBytesHandedOut(), (int64)0);

	// Response metadata is forwarded, the Date header is dropped.
	TArray<FMediaHTTPHeader> Headers;
	RA->GetAllHeaders(Headers);
	TestFalse(TEXT("Date header dropped"), RtuHasHeader(Headers, TEXT("Date")));
	TestTrue(TEXT("Other headers kept"), RtuHasHeader(Headers, TEXT("X-Edge")) && RtuHasHeader(Headers, TEXT("Content-Type")));
	TestEqual(TEXT("Status code forwarded"), RA->GetHTTPResponseCode(), 200);
	TestEqual(TEXT("Status line forwarded"), RA->GetHTTPStatusLine(), FString(TEXT("HTTP/1.1 200 OK")));
	TestEqual(TEXT("Effective URL forwarded"), RA->GetEffectiveURL(), URL);
	TestEqual(TEXT("Content type forwarded"), RA->GetContentTypeHeader(), FString(TEXT("video/mp4")));
	TestEqual(TEXT("Content length forwarded"), RA->GetContentLengthHeader(), FString(TEXT("999")));
	TestTrue(TEXT("State forwarded"), RA->GetStatus() == IElectraHTTPStreamResponse::EStatus::Completed && RA->GetState() == IElectraHTTPStreamResponse::EState::Finished);
	TestEqual(TEXT("Bytes received forwarded"), RA->GetNumResponseBytesReceived(), (int64)100);
	TestEqual(TEXT("Time to first byte forwarded"), RA->GetTimeUntilFirstByte(), 0.75);
	TestEqual(TEXT("Time until connected forwarded"), RA->GetTimeUntilConnected(), 0.5);
	TestEqual(TEXT("Total time forwarded"), RA->GetTimeElapsed(), 1.5);
	TestEqual(TEXT("No timing traces from the cache"), RA->GetTimingTraces(nullptr, 0), 0);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraRtuCacheSynthHeadersTest, "Media.Electra.Contract.ResponseCache2.SynthesizedResponseHeaders", ElectraRuntimeUtilityTests::TestFlags)
bool FElectraRtuCacheSynthHeadersTest::RunTest(const FString& Parameters)
{
	TSharedPtrTS<IHTTPResponseCache> Cache = IHTTPResponseCache::Create(1 << 20, 16, nullptr);
	const FString URL(TEXT("https://cdn.example/video.mp4"));
	Cache->CacheEntity(RtuMakeItem(URL, 0, 299, 300));

	TSharedPtrTS<IHTTPResponseCache::FCacheItem> Out;
	TestEqual(TEXT("Sub range is a partial hit with data"), RtuLookup(Cache, URL, 10, 59, Out), IHTTPResponseCache::EScatterResult::PartialHit);
	if (!TestTrue(TEXT("Response synthesized"), Out.IsValid() && Out->Response.IsValid()))
	{
		return false;
	}
	IElectraHTTPStreamResponsePtr R = Out->Response;
	TArray<FMediaHTTPHeader> Headers;
	R->GetAllHeaders(Headers);
	TestFalse(TEXT("Date dropped"), RtuHasHeader(Headers, TEXT("Date")));
	TestTrue(TEXT("Custom header kept"), RtuHasHeader(Headers, TEXT("X-Edge")));
	int32 NumLength = 0;
	int32 NumRange = 0;
	for(const FMediaHTTPHeader& H : Headers)
	{
		NumLength += H.Header.Equals(TEXT("Content-Length"), ESearchCase::IgnoreCase) ? 1 : 0;
		NumRange += H.Header.Equals(TEXT("Content-Range"), ESearchCase::IgnoreCase) ? 1 : 0;
	}
	TestEqual(TEXT("Exactly one Content-Length (the original one is replaced)"), NumLength, 1);
	TestEqual(TEXT("Exactly one Content-Range (the original one is replaced)"), NumRange, 1);
	TestEqual(TEXT("New Content-Length"), R->GetContentLengthHeader(), FString(TEXT("50")));
	TestEqual(TEXT("New Content-Range"), R->GetContentRangeHeader(), FString(TEXT("bytes 10-59/300")));
	TestEqual(TEXT("Content type kept"), R->GetContentTypeHeader(), FString(TEXT("video/mp4")));
	TestTrue(TEXT("No Accept-Ranges or Transfer-Encoding invented"), R->GetAcceptRangesHeader().IsEmpty() && R->GetTransferEncodingHeader().IsEmpty());
	TestEqual(TEXT("Status line turned into 206"), R->GetHTTPStatusLine(), FString(TEXT("HTTP/1.1 206 OK")));
	TestEqual(TEXT("Status code 206"), R->GetHTTPResponseCode(), 206);
	TestEqual(TEXT("Effective URL"), R->GetEffectiveURL(), URL);
	TestTrue(TEXT("Finished"), R->GetStatus() == IElectraHTTPStreamResponse::EStatus::Completed && R->GetState() == IElectraHTTPStreamResponse::EState::Finished);
	TestTrue(TEXT("No error message"), R->GetErrorMessage().IsEmpty());
	TestEqual(TEXT("Received byte count"), R->GetNumResponseBytesReceived(), (int64)50);
	TestEqual(TEXT("No request bytes"), R->GetNumRequestBytesSent(), (int64)0);
	TestEqual(TEXT("Synthesized timing is zero"), R->GetTimeUntilFirstByte() + R->GetTimeElapsed() + R->GetTimeUntilConnected() + R->GetTimeUntilFinished(), 0.0);
	TestEqual(TEXT("Length from header"), R->GetResponseData().GetLengthFromResponseHeader(), (int64)50);
	TestFalse(TEXT("Synthesized buffer is not cachable"), R->GetResponseData().IsCachable());
	TestTrue(TEXT("Content"), RtuBytesAreOffsets(RtuPeek(R), 10));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraRtuCacheOpenRangeTest, "Media.Electra.Contract.ResponseCache2.OpenEndedAndUnsetRanges", ElectraRuntimeUtilityTests::TestFlags)
bool FElectraRtuCacheOpenRangeTest::RunTest(const FString& Parameters)
{
	TSharedPtrTS<IHTTPResponseCache> Cache = IHTTPResponseCache::Create(1 << 20, 16, nullptr);
	const FString Full(TEXT("https://cdn.example/full.mp4"));
	const FString Head(TEXT("https://cdn.example/head.mp4"));
	Cache->CacheEntity(RtuMakeItem(Full, 0, 299, 300));
	Cache->CacheEntity(RtuMakeItem(Head, 0, 299, 500));

	TSharedPtrTS<IHTTPResponseCache::FCacheItem> Out;
	// "bytes=100-" on a fully cached document.
	TestEqual(TEXT("Open ended range is served"), RtuLookup(Cache, Full, 100, -1, Out), IHTTPResponseCache::EScatterResult::PartialHit);
	if (TestTrue(TEXT("Open ended response"), Out.IsValid() && Out->Response.IsValid()))
	{
		TestEqual(TEXT("Open ended range runs to the document end"), Out->Range.GetEndIncluding(), (int64)299);
		TestEqual(TEXT("Open ended Content-Range"), Out->Response->GetContentRangeHeader(), FString(TEXT("bytes 100-299/300")));
		TestEqual(TEXT("Open ended size"), RtuPeek(Out->Response).Num(), 200);
	}

	// No range at all on a fully cached document is an exact hit.
	ElectraHTTPStream::FHttpRange NoRange;
	TestEqual(TEXT("Whole document request is a full hit"), Cache->GetScatteredCacheEntity(Out, Full, NoRange, IHTTPResponseCache::FQualityInfo()), IHTTPResponseCache::EScatterResult::FullHit);

	// No range on a document of which only the head is cached: 200 response with the cached bytes.
	TestEqual(TEXT("Whole document with only the head cached is partial"), Cache->GetScatteredCacheEntity(Out, Head, NoRange, IHTTPResponseCache::FQualityInfo()), IHTTPResponseCache::EScatterResult::PartialHit);
	if (TestTrue(TEXT("Head response"), Out.IsValid() && Out->Response.IsValid()))
	{
		TestEqual(TEXT("No range requested: status stays 200"), Out->Response->GetHTTPResponseCode(), 200);
		TestTrue(TEXT("No range requested: no Content-Range"), Out->Response->GetContentRangeHeader().IsEmpty());
		TestEqual(TEXT("Status line unchanged"), Out->Response->GetHTTPStatusLine(), FString(TEXT("HTTP/1.1 200 OK")));
		TestEqual(TEXT("Cached head size"), Out->Response->GetContentLengthHeader(), FString(TEXT("300")));
		TestEqual(TEXT("Served range ends at the cached end"), Out->Range.GetEndIncluding(), (int64)299);
	}
	// The uncached rest is a miss.
	TestEqual(TEXT("Tail of the document is a miss"), RtuLookup(Cache, Head, 300, -1, Out), IHTTPResponseCache::EScatterResult::Miss);
	TestTrue(TEXT("Miss keeps the requested range"), Out.IsValid() && Out->Range.GetStart() == 300 && !Out->Response.IsValid());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraRtuCacheEvictionOrderTest, "Media.Electra.Contract.ResponseCache2.EvictionOrderBySizeAndUse", ElectraRuntimeUtilityTests::TestFlags)
bool FElectraRtuCacheEvictionOrderTest::RunTest(const FString& Parameters)
{
	TSharedPtrTS<IHTTPResponseCache> Cache = IHTTPResponseCache::Create(100, 10, nullptr);
	TSharedPtrTS<IHTTPResponseCache::FCacheItem> Out;
	Cache->CacheEntity(RtuMakeItem(TEXT("https://e/a"), 0, 29, 30));
	Cache->CacheEntity(RtuMakeItem(TEXT("https://e/b"), 0, 29, 30));
	Cache->CacheEntity(RtuMakeItem(TEXT("https://e/c"), 0, 29, 30));
	// A sub range read of a makes it the most recently used entry.
	TestEqual(TEXT("Sub range of a"), RtuLookup(Cache, TEXT("https://e/a"), 5, 9, Out), IHTTPResponseCache::EScatterResult::PartialHit);
	// d needs 50 bytes: two entries must go, the least recently used first (b, then c).
	Cache->CacheEntity(RtuMakeItem(TEXT("https://e/d"), 0, 49, 50));
	TestEqual(TEXT("a kept (recently used)"), RtuLookup(Cache, TEXT("https://e/a"), 0, 29, Out), IHTTPResponseCache::EScatterResult::FullHit);
	TestEqual(TEXT("b evicted"), RtuLookup(Cache, TEXT("https://e/b"), 0, 29, Out), IHTTPResponseCache::EScatterResult::Miss);
	TestEqual(TEXT("c evicted"), RtuLookup(Cache, TEXT("https://e/c"), 0, 29, Out), IHTTPResponseCache::EScatterResult::Miss);
	TestEqual(TEXT("d stored"), RtuLookup(Cache, TEXT("https://e/d"), 0, 49, Out), IHTTPResponseCache::EScatterResult::FullHit);

	// An entry of exactly the free size fits without eviction.
	Cache->CacheEntity(RtuMakeItem(TEXT("https://e/f"), 0, 19, 20));
	TestEqual(TEXT("Exact fit stored"), RtuLookup(Cache, TEXT("https://e/f"), 0, 19, Out), IHTTPResponseCache::EScatterResult::FullHit);
	TestEqual(TEXT("Exact fit did not evict a"), RtuLookup(Cache, TEXT("https://e/a"), 0, 29, Out), IHTTPResponseCache::EScatterResult::FullHit);
	TestEqual(TEXT("Exact fit did not evict d"), RtuLookup(Cache, TEXT("https://e/d"), 0, 49, Out), IHTTPResponseCache::EScatterResult::FullHit);

	// Joined blocks touched by a read all become recently used.
	TSharedPtrTS<IHTTPResponseCache> Joined = IHTTPResponseCache::Create(1 << 20, 3, nullptr);
	Joined->CacheEntity(RtuMakeItem(TEXT("https://e/m"), 0, 9, 30));
	Joined->CacheEntity(RtuMakeItem(TEXT("https://e/m"), 10, 19, 30));
	Joined->CacheEntity(RtuMakeItem(TEXT("https://e/other"), 0, 9, 10));
	TestEqual(TEXT("Read across two joined blocks"), RtuLookup(Joined, TEXT("https://e/m"), 5, 14, Out), IHTTPResponseCache::EScatterResult::PartialHit);
	TestEqual(TEXT("Joined read size"), RtuPeek(Out->Response).Num(), 10);
	Joined->CacheEntity(RtuMakeItem(TEXT("https://e/new"), 0, 9, 10));
	TestEqual(TEXT("Untouched entry evicted"), RtuLookup(Joined, TEXT("https://e/other"), 0, 9, Out), IHTTPResponseCache::EScatterResult::Miss);
	TestEqual(TEXT("Touched block 1 kept"), RtuLookup(Joined, TEXT("https://e/m"), 0, 9, Out), IHTTPResponseCache::EScatterResult::FullHit);
	TestEqual(TEXT("Touched block 2 kept"), RtuLookup(Joined, TEXT("https://e/m"), 10, 19, Out), IHTTPResponseCache::EScatterResult::FullHit);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraRtuCacheOversizeTest, "Media.Electra.Contract.ResponseCache2.OversizedEntryKeepsExistingEntries", ElectraRuntimeUtilityTests::TestFlags)
bool FElectraRtuCacheOversizeTest::RunTest(const FString& Parameters)
{
	TSharedPtrTS<IHTTPResponseCache> Cache = IHTTPResponseCache::Create(100, 16, nullptr);
	TSharedPtrTS<IHTTPResponseCache::FCacheItem> Out;
	Cache->CacheEntity(RtuMakeItem(TEXT("https://o/1"), 0, 39, 40));
	Cache->CacheEntity(RtuMakeItem(TEXT("https://o/2"), 0, 39, 40));
	// A response that can never fit is not stored, and storing it must not throw out what is there.
	Cache->CacheEntity(RtuMakeItem(TEXT("https://o/big"), 0, 149, 150));
	TestEqual(TEXT("Oversized entry not stored"), RtuLookup(Cache, TEXT("https://o/big"), 0, 149, Out), IHTTPResponseCache::EScatterResult::Miss);
	TestEqual(TEXT("Entry 1 survives an oversized insert"), RtuLookup(Cache, TEXT("https://o/1"), 0, 39, Out), IHTTPResponseCache::EScatterResult::FullHit);
	TestEqual(TEXT("Entry 2 survives an oversized insert"), RtuLookup(Cache, TEXT("https://o/2"), 0, 39, Out), IHTTPResponseCache::EScatterResult::FullHit);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraRtuCacheExternalStoreTest, "Media.Electra.Contract.ResponseCache2.ExternalCacheReceivesItemInfo", ElectraRuntimeUtilityTests::TestFlags)
bool FElectraRtuCacheExternalStoreTest::RunTest(const FString& Parameters)
{
	TSharedPtr<FRtuExternalCache, ESPMode::ThreadSafe> External = MakeShared<FRtuExternalCache, ESPMode::ThreadSafe>();
	// Size limits do not apply when an external cache is used.
	TSharedPtrTS<IHTTPResponseCache> Cache = IHTTPResponseCache::Create(0, 0, External);

	Cache->CacheEntity(RtuMakeItem(TEXT("https://x/full.mp4"), 0, 99, 100, EStreamType::Video, 2, 5));
	Cache->CacheEntity(RtuMakeItem(TEXT("https://x/part.mp4"), 100, 199, 1000, EStreamType::Audio, 1, 3));
	Cache->CacheEntity(RtuMakeItem(TEXT("https://x/sub.vtt"), 0, 9, -1, EStreamType::Subtitle));
	TSharedPtrTS<IHTTPResponseCache::FCacheItem> NoUrl = RtuMakeItem(TEXT("https://x/none"), 0, 9, 10);
	NoUrl->EffectiveURL.Empty();
	Cache->CacheEntity(NoUrl);
	Cache->CacheEntity(nullptr);

	if (!TestEqual(TEXT("Three items handed to the external cache"), External->Entries.Num(), 3))
	{
		return false;
	}
	const IElectraPlayerDataCache::FItemInfo& FullInfo = External->Entries[0].Info;
	TestEqual(TEXT("URI is the requested URL"), FullInfo.URI, FString(TEXT("https://x/full.mp4")));
	TestTrue(TEXT("Video stream type"), FullInfo.StreamType == IElectraPlayerDataCache::FItemInfo::EStreamType::Video);
	TestEqual(TEXT("Quality index"), FullInfo.QualityIndex, 2);
	TestEqual(TEXT("Max quality index"), FullInfo.MaxQualityIndex, 5);
	TestTrue(TEXT("Whole document: no start/end, total size set"), FullInfo.Range.Start == -1 && FullInfo.Range.EndIncluding == -1 && FullInfo.Range.TotalSize == 100);
	TestTrue(TEXT("Data copied"), External->Entries[0].Data.IsValid() && External->Entries[0].Data->Num() == 100 && RtuBytesAreOffsets(*External->Entries[0].Data, 0));

	const IElectraPlayerDataCache::FItemInfo& PartInfo = External->Entries[1].Info;
	TestTrue(TEXT("Audio stream type"), PartInfo.StreamType == IElectraPlayerDataCache::FItemInfo::EStreamType::Audio);
	TestTrue(TEXT("Partial document: start, end and total size"), PartInfo.Range.Start == 100 && PartInfo.Range.EndIncluding == 199 && PartInfo.Range.TotalSize == 1000);
	TestTrue(TEXT("Partial data copied"), External->Entries[1].Data.IsValid() && External->Entries[1].Data->Num() == 100 && RtuBytesAreOffsets(*External->Entries[1].Data, 100));
	TestTrue(TEXT("Other stream types map to Other"), External->Entries[2].Info.StreamType == IElectraPlayerDataCache::FItemInfo::EStreamType::Other);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraRtuCacheExternalLookupTest, "Media.Electra.Contract.ResponseCache2.ExternalCacheLookupBuildsResponse", ElectraRuntimeUtilityTests::TestFlags)
bool FElectraRtuCacheExternalLookupTest::RunTest(const FString& Parameters)
{
	TSharedPtr<FRtuExternalCache, ESPMode::ThreadSafe> External = MakeShared<FRtuExternalCache, ESPMode::ThreadSafe>();
	TSharedPtrTS<IHTTPResponseCache> Cache = IHTTPResponseCache::Create(1 << 20, 16, External);
	Cache->CacheEntity(RtuMakeItem(TEXT("https://x/full.mp4"), 0, 99, 100, EStreamType::Video, 2, 5));
	Cache->CacheEntity(RtuMakeItem(TEXT("https://x/part.mp4"), 100, 199, 1000, EStreamType::Audio, 1, 3));

	TSharedPtrTS<IHTTPResponseCache::FCacheItem> Out;
	IHTTPResponseCache::FQualityInfo Quality;
	Quality.StreamType = EStreamType::Video;
	Quality.QualityIndex = 2;
	Quality.MaxQualityIndex = 5;
	ElectraHTTPStream::FHttpRange NoRange;
	TestEqual(TEXT("Whole document hit"), Cache->GetScatteredCacheEntity(Out, TEXT("https://x/full.mp4"), NoRange, Quality), IHTTPResponseCache::EScatterResult::FullHit);
	if (TestTrue(TEXT("Whole document response"), Out.IsValid() && Out->Response.IsValid()))
	{
		TestEqual(TEXT("Status 200"), Out->Response->GetHTTPResponseCode(), 200);
		TestEqual(TEXT("Status line 200"), Out->Response->GetHTTPStatusLine(), FString(TEXT("HTTP/1.1 200 OK")));
		TestEqual(TEXT("Content-Length"), Out->Response->GetContentLengthHeader(), FString(TEXT("100")));
		TestTrue(TEXT("No Content-Range"), Out->Response->GetContentRangeHeader().IsEmpty());
		TestTrue(TEXT("Data"), RtuBytesAreOffsets(RtuPeek(Out->Response), 0) && RtuPeek(Out->Response).Num() == 100);
		TestTrue(TEXT("EOS"), Out->Response->GetResponseData().GetEOS());
		TestEqual(TEXT("Effective URL"), Out->Response->GetEffectiveURL(), FString(TEXT("https://x/full.mp4")));
	}
	if (TestEqual(TEXT("One query"), External->Queries.Num(), 1))
	{
		TestTrue(TEXT("Query carries the stream type"), External->Queries[0].StreamType == IElectraPlayerDataCache::FItemInfo::EStreamType::Video);
		TestTrue(TEXT("Query carries the quality"), External->Queries[0].QualityIndex == 2 && External->Queries[0].MaxQualityIndex == 5);
		TestTrue(TEXT("Query for the whole document has no range"), External->Queries[0].Range.Start == -1 && External->Queries[0].Range.EndIncluding == -1);
	}

	Quality.StreamType = EStreamType::Audio;
	TestEqual(TEXT("Partial document hit"), RtuLookup(Cache, TEXT("https://x/part.mp4"), 100, 199, Out, Quality), IHTTPResponseCache::EScatterResult::FullHit);
	if (TestTrue(TEXT("Partial document response"), Out.IsValid() && Out->Response.IsValid()))
	{
		TestEqual(TEXT("Status 206"), Out->Response->GetHTTPResponseCode(), 206);
		TestEqual(TEXT("Status line 206"), Out->Response->GetHTTPStatusLine(), FString(TEXT("HTTP/1.1 206 Partial Content")));
		TestEqual(TEXT("Content-Range"), Out->Response->GetContentRangeHeader(), FString(TEXT("bytes 100-199/1000")));
		TestEqual(TEXT("Range start"), Out->Range.GetStart(), (int64)100);
		TestEqual(TEXT("Document size"), Out->Range.GetDocumentSize(), (int64)1000);
		TestTrue(TEXT("Partial data"), RtuBytesAreOffsets(RtuPeek(Out->Response), 100));
	}

	TestEqual(TEXT("Unknown URL misses"), RtuLookup(Cache, TEXT("https://x/unknown.mp4"), 0, 9, Out), IHTTPResponseCache::EScatterResult::Miss);
	TestTrue(TEXT("Miss returns the requested range"), Out.IsValid() && !Out->Response.IsValid() && Out->Range.GetStart() == 0 && Out->Range.GetEndIncluding() == 9);
	Quality.StreamType = EStreamType::Unsupported;
	TestEqual(TEXT("Uncached sub range misses"), RtuLookup(Cache, TEXT("https://x/part.mp4"), 120, 129, Out, Quality), IHTTPResponseCache::EScatterResult::Miss);
	TestTrue(TEXT("Unknown stream type is queried as Other"), External->Queries.Last().StreamType == IElectraPlayerDataCache::FItemInfo::EStreamType::Other);

	// After Disable the external cache is no longer used.
	const int32 NumQueries = External->Queries.Num();
	Cache->Disable();
	Cache->CacheEntity(RtuMakeItem(TEXT("https://x/after.mp4"), 0, 9, 10));
	TestEqual(TEXT("Disabled: nothing handed to the external cache"), External->Entries.Num(), 2);
	TestEqual(TEXT("Disabled: lookup misses"), RtuLookup(Cache, TEXT("https://x/part.mp4"), 100, 199, Out), IHTTPResponseCache::EScatterResult::Miss);
	TestEqual(TEXT("Disabled: external cache not queried"), External->Queries.Num(), NumQueries);
	Cache->HandleEntityExpiration();
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraRtuResourceRequestBuilderTest, "Media.Electra.Contract.ResponseCache2.ResourceRequestBuilderAndSignal", ElectraRuntimeUtilityTests::TestFlags)
bool FElectraRtuResourceRequestBuilderTest::RunTest(const FString& Parameters)
{
	TSharedPtrTS<FHTTPResourceRequest> Request = MakeSharedTS<FHTTPResourceRequest>();
	TestTrue(TEXT("Static query defaults to none"), Request->GetStaticQuery() == IAdaptiveStreamingPlayerResourceRequest::EPlaybackResourceType::Empty);
	TestEqual(TEXT("No error on a new request"), Request->GetError(), 0);
	TestEqual(TEXT("Error text for no error"), Request->GetErrorString(), FString(TEXT("No error")));
	TestTrue(TEXT("Response buffer exists"), Request->GetResponseBuffer().IsValid());
	TestNotNull(TEXT("Connection info exists"), Request->GetConnectionInfo());
	TestFalse(TEXT("No user object"), Request->GetObject().IsValid());

	TArray<uint8> Post;
	Post.Add(1);
	Post.Add(2);
	TArray<FString> HeaderList;
	HeaderList.Add(TEXT("X-Token:   abc  "));
	HeaderList.Add(TEXT("X-Url: https://a/b:c"));
	Request->URL(TEXT("https://cdn.example/key.bin")).Verb(TEXT("POST")).UserAgent(TEXT("ElectraTest/1.0")).PostData(Post)
		.Range(TEXT("100-199")).Headers(HeaderList).AcceptEncoding(TEXT("gzip"))
		.ConnectionTimeout(FTimeValue().SetFromMilliseconds(1200)).NoDataTimeout(FTimeValue().SetFromMilliseconds(3400))
		.AllowStaticQuery(IAdaptiveStreamingPlayerResourceRequest::EPlaybackResourceType::LicenseKey)
		.StreamTypeAndQuality(EStreamType::Audio, 3, 7);

	TestEqual(TEXT("URL"), Request->GetURL(), FString(TEXT("https://cdn.example/key.bin")));
	TestEqual(TEXT("Connection timeout"), Request->GetConnectionTimeout().GetAsMilliseconds(), (int64)1200);
	TestEqual(TEXT("No-data timeout"), Request->GetNoDataTimeout().GetAsMilliseconds(), (int64)3400);
	TestTrue(TEXT("Static query"), Request->GetStaticQuery() == IAdaptiveStreamingPlayerResourceRequest::EPlaybackResourceType::LicenseKey);
	TSharedPtrTS<IElectraHttpManager::FRequest> Inner = Request->GetRequest();
	if (TestTrue(TEXT("Inner request"), Inner.IsValid()))
	{
		const IElectraHttpManager::FParams& P = Inner->Parameters;
		TestEqual(TEXT("Verb"), P.Verb, FString(TEXT("POST")));
		TestTrue(TEXT("User agent"), P.UserAgent.IsSet() && P.UserAgent.Value() == TEXT("ElectraTest/1.0"));
		TestTrue(TEXT("Accept encoding"), P.AcceptEncoding.IsSet() && P.AcceptEncoding.Value() == TEXT("gzip"));
		TestEqual(TEXT("Post data"), P.PostData.Num(), 2);
		TestTrue(TEXT("Range"), P.Range.GetStart() == 100 && P.Range.GetEndIncluding() == 199);
		TestTrue(TEXT("Stream type and quality"), P.StreamType == EStreamType::Audio && P.QualityIndex == 3 && P.MaxQualityIndex == 7);
		if (TestEqual(TEXT("Two headers parsed"), P.RequestHeaders.Num(), 2))
		{
			TestEqual(TEXT("Header name"), P.RequestHeaders[0].Header, FString(TEXT("X-Token")));
			TestEqual(TEXT("Header value trimmed"), P.RequestHeaders[0].Value, FString(TEXT("abc")));
			TestEqual(TEXT("Only the first colon splits"), P.RequestHeaders[1].Value, FString(TEXT("https://a/b:c")));
		}
		TArray<HTTP::FHTTPHeader> Replace;
		HTTP::FHTTPHeader H;
		H.Header = TEXT("X-Only");
		H.Value = TEXT("1");
		Replace.Add(H);
		Request->Headers(Replace);
		TestTrue(TEXT("Header array replaces the list"), Inner->Parameters.RequestHeaders.Num() == 1 && Inner->Parameters.RequestHeaders[0].Header == TEXT("X-Only"));
	}

	// The completion signal is bound through the builder and fires when the callback runs.
	TSharedPtr<FHTTPResourceRequestCompletionSignal, ESPMode::ThreadSafe> Signal = FHTTPResourceRequestCompletionSignal::Create();
	TestFalse(TEXT("Signal starts clear"), Signal->IsSignaled());
	TestFalse(TEXT("Wait with timeout fails while clear"), Signal->WaitTimeout(1000));
	Request->CompletionSignal(Signal);
	TestTrue(TEXT("Callback bound"), Request->Callback().IsBound());
	Request->Callback().ExecuteIfBound(Request);
	TestTrue(TEXT("Signal set by the callback"), Signal->IsSignaled());
	TestTrue(TEXT("Wait with timeout succeeds when set"), Signal->WaitTimeoutAndReset(1000));
	TestFalse(TEXT("Wait-and-reset clears the signal"), Signal->IsSignaled());
	Signal->Signal();
	Signal->Reset();
	TestFalse(TEXT("Reset clears the signal"), Signal->IsSignaled());
	TestFalse(TEXT("Not finished without a transfer"), Request->GetHasFinished());
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
