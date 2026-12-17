// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "CoreMinimal.h"
#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "ErrorDetail.h"
#include "ElectraCDM.h"
#include "ElectraCDMClient.h"
#include "HTTP/HTTPManager.h"
#include "Player/PlayerSessionServices.h"
#include "Player/PlayerLicenseKey.h"
#include "Player/AdaptiveStreamingPlayerResourceRequest.h"
#include "Player/DRM/DRMManager.h"

namespace UE::ElectraPlayerRuntimeTests::DRMManager
{
	/** CDM client that asks for a license key and records what the DRM manager hands back to it. */
	class FDRMTestClient : public ElectraCDM::IMediaCDMClient
	{
	public:
		FString LicenseURL;
		TArray<uint8> KeyRequestData;
		uint32 RequestFlags = 0;

		int32 NumResponses = 0;
		void* ResponseEventId = nullptr;
		int32 ResponseHttpCode = 0;
		TArray<uint8> ResponseData;

		void RegisterEventListener(TWeakPtr<ElectraCDM::IMediaCDMEventListener, ESPMode::ThreadSafe> InEventListener) override {}
		void UnregisterEventListener(TWeakPtr<ElectraCDM::IMediaCDMEventListener, ESPMode::ThreadSafe> InEventListener) override {}
		ElectraCDM::ECDMState GetState() override { return ElectraCDM::ECDMState::WaitingForKey; }
		FString GetLastErrorMessage() override { return FString(); }
		void PrepareLicenses() override {}
		void SetLicenseServerURL(const FString& InLicenseServerURL) override { LicenseURL = InLicenseServerURL; }
		void GetLicenseKeyURL(FString& OutLicenseURL) override { OutLicenseURL = LicenseURL; }
		void GetLicenseKeyRequestData(TArray<uint8>& OutKeyRequestData, FString& OutHttpMethod, TArray<FString>& OutHttpHeaders, uint32& OutFlags) override
		{
			OutKeyRequestData = KeyRequestData;
			OutFlags = RequestFlags;
		}
		ElectraCDM::ECDMError SetLicenseKeyResponseData(void* InEventId, int32 HttpResponseCode, const TArray<uint8>& InKeyResponseData) override
		{
			++NumResponses;
			ResponseEventId = InEventId;
			ResponseHttpCode = HttpResponseCode;
			ResponseData = InKeyResponseData;
			return ElectraCDM::ECDMError::Success;
		}
		ElectraCDM::ECDMError CreateDecrypter(TSharedPtr<ElectraCDM::IMediaCDMDecrypter, ESPMode::ThreadSafe>& OutDecrypter, const FString& InMimeType) override
		{
			return ElectraCDM::ECDMError::NotSupported;
		}
	};

	/** Application resource provider that keeps every static resource request so the test can answer it. */
	class FDRMTestResourceProvider : public Electra::IAdaptiveStreamingPlayerResourceProvider
	{
	public:
		TArray<TSharedPtr<Electra::IAdaptiveStreamingPlayerResourceRequest, ESPMode::ThreadSafe>> Requests;

		void ProvideStaticPlaybackDataForURL(TSharedPtr<Electra::IAdaptiveStreamingPlayerResourceRequest, ESPMode::ThreadSafe> InOutRequest) override
		{
			Requests.Emplace(InOutRequest);
		}
	};

	/** Session services that record errors and player messages. Only the static resource provider is present; there is no HTTP manager. */
	class FDRMTestSession : public Electra::IPlayerSessionServices
	{
	public:
		TSharedPtr<FDRMTestResourceProvider, ESPMode::ThreadSafe> Provider;
		TArray<Electra::FErrorDetail> Errors;
		TArray<Electra::TSharedPtrTS<Electra::IPlayerMessage>> Messages;
		Electra::FParamDictTS Options;
		Electra::FParamDictTS MediaInfo;

		void PostError(const Electra::FErrorDetail& Error) override { Errors.Emplace(Error); }
		void PostLog(Electra::Facility::EFacility FromFacility, Electra::IInfoLog::ELevel InLevel, const FString& Message) override {}
		void SendMessageToPlayer(Electra::TSharedPtrTS<Electra::IPlayerMessage> PlayerMessage) override { Messages.Emplace(PlayerMessage); }
		void GetExternalGuid(FGuid& OutExternalGuid) override { OutExternalGuid.Invalidate(); }
		Electra::ISynchronizedUTCTime* GetSynchronizedUTCTime() override { return nullptr; }
		TSharedPtr<Electra::IAdaptiveStreamingPlayerResourceProvider, ESPMode::ThreadSafe> GetStaticResourceProvider() override { return Provider; }
		Electra::TSharedPtrTS<Electra::IElectraHttpManager> GetHTTPManager() override { return nullptr; }
		Electra::TSharedPtrTS<Electra::IAdaptiveStreamSelector> GetStreamSelector() override { return nullptr; }
		Electra::IPlayerABRLiveControl* GetPlayerARBControl() override { return nullptr; }
		Electra::IPlayerStreamFilter* GetStreamFilter() override { return nullptr; }
		TOptional<Electra::FCodecSelectionPriorities> GetCodecSelectionPriorities() override { return TOptional<Electra::FCodecSelectionPriorities>(); }
		Electra::TSharedPtrTS<Electra::IPlayerEntityCache> GetEntityCache() override { return nullptr; }
		Electra::TSharedPtrTS<Electra::IHTTPResponseCache> GetHTTPResponseCache() override { return nullptr; }
		Electra::TSharedPtrTS<Electra::IPlaylistReader> GetManifestReader() override { return nullptr; }
		Electra::TSharedPtrTS<Electra::FContentSteeringHandler> GetContentSteeringHandler() override { return nullptr; }
		Electra::TSharedPtrTS<Electra::FCMCDHandler> GetCMCDHandler() override { return nullptr; }
		Electra::IAdaptiveStreamingPlayerAEMSHandler* GetAEMSEventHandler() override { return nullptr; }
		Electra::FParamDictTS& GetMediaInfoDictionary() override { return MediaInfo; }
		Electra::FParamDictTS& GetMutableOptions() override { return Options; }
		bool HaveOptionValue(const FName& InOption) override { return false; }
		const Electra::FVariantValue GetOptionValue(const FName& InOption) override { return Electra::FVariantValue(); }
		Electra::TSharedPtrTS<Electra::FDRMManager> GetDRMManager() override { return nullptr; }
		void SetPlaybackEnd(const Electra::FTimeValue& InEndAtTime, EPlayEndReason InEndingReason, Electra::TSharedPtrTS<IPlayEndReason> InCustomManifestObject) override {}
		ECustomPropertyResult ValidateMainPlaylistCustomProperty(const FString& InProtocol, const FString& InPlaylistURL, const TArray<Electra::FMediaHTTPHeader>& InPlaylistFetchResponseHeaders, const FPlaylistProperty& InProperty) override { return ECustomPropertyResult::Default; }
		FPlayingFormatType GetCurrentlyPlayingCodecTypeFormat(Electra::EStreamType InForStreamType) override { return FPlayingFormatType(); }
		bool GetSelectedStreamAttributes(bool& bOutIsEnabled, Electra::FStreamSelectionAttributes& OutAttributes, Electra::EStreamType InForStreamType) override { bOutIsEnabled = false; return false; }
	};
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraDRMManagerKeyRequiredLicenseReachesClientTest, "Media.Electra.Contract.DRMManager.KeyRequiredLicenseReachesClientWithEventId",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FElectraDRMManagerKeyRequiredLicenseReachesClientTest::RunTest(const FString& Parameters)
{
	using namespace Electra;
	using namespace UE::ElectraPlayerRuntimeTests::DRMManager;

	// Contract (ElectraCDMClient.h, IMediaCDMEventListener::OnCDMEvent): a KeyRequired event is a data request and the
	// application has to return the opaque event id with the reply through SetLicenseKeyResponseData().
	// A client that allows custom key storage lets the application provide the license as a static resource.
	FDRMTestSession Session;
	Session.Provider = MakeShared<FDRMTestResourceProvider, ESPMode::ThreadSafe>();
	TSharedPtrTS<FDRMManager> Manager = FDRMManager::Create(&Session);

	const FString LicenseURL(TEXT("https://license.example.com/acquire?asset=7"));
	TSharedPtr<FDRMTestClient, ESPMode::ThreadSafe> Client = MakeShared<FDRMTestClient, ESPMode::ThreadSafe>();
	Client->LicenseURL = LicenseURL;
	Client->KeyRequestData = { 0x01, 0x02, 0x03 };
	Client->RequestFlags = ElectraCDM::IMediaCDMClient::EDRMClientFlags::EDRMFlg_AllowCustomKeyStorage;

	int32 EventTag = 0;
	void* const EventId = &EventTag;
	const TArray<uint8> CustomData = { 0x42 };
	Manager->OnCDMEvent(ElectraCDM::IMediaCDMEventListener::ECDMEventType::KeyRequired, Client, EventId, CustomData);

	TestEqual(TEXT("A key request with a license URL posts no error"), Session.Errors.Num(), 0);
	if (!TestEqual(TEXT("The license is asked from the static resource provider once"), Session.Provider->Requests.Num(), 1))
	{
		Manager->Close();
		return false;
	}
	TSharedPtr<IAdaptiveStreamingPlayerResourceRequest, ESPMode::ThreadSafe> Request = Session.Provider->Requests[0];
	TestTrue(TEXT("The static request asks for a license key"), Request->GetResourceType() == IAdaptiveStreamingPlayerResourceRequest::EPlaybackResourceType::LicenseKey);
	TestEqual(TEXT("The static request carries the client's license URL"), Request->GetResourceURL(), LicenseURL);
	TestEqual(TEXT("Nothing reaches the client before the license data is ready"), Client->NumResponses, 0);

	// The application answers the request with the license bytes.
	const TArray<uint8> License = { 0xAA, 0xBB, 0xCC, 0xDD, 0x00, 0xEE };
	Request->SetPlaybackData(MakeShared<TArray<uint8>, ESPMode::ThreadSafe>(License), License.Num());
	Request->SignalDataReady();

	TestEqual(TEXT("The license reaches the client once"), Client->NumResponses, 1);
	TestTrue(TEXT("The client gets back the event id of its key request"), Client->ResponseEventId == EventId);
	TestEqual(TEXT("A static license is reported as HTTP 200"), Client->ResponseHttpCode, 200);
	TestTrue(TEXT("The client gets the license bytes unchanged"), Client->ResponseData == License);
	TestEqual(TEXT("An accepted license posts no error"), Session.Errors.Num(), 0);
	if (TestEqual(TEXT("One player message reports the license download"), Session.Messages.Num(), 1) && Session.Messages[0].IsValid())
	{
		TestEqual(TEXT("The player message is a license key message"), Session.Messages[0]->GetType(), FLicenseKeyMessage::Type());
		if (Session.Messages[0]->GetType() == FLicenseKeyMessage::Type())
		{
			const FLicenseKeyMessage* Message = static_cast<const FLicenseKeyMessage*>(Session.Messages[0].Get());
			TestTrue(TEXT("The message reason is the license download"), Message->GetReason() == FLicenseKeyMessage::EReason::LicenseKeyDownload);
			TestFalse(TEXT("The download message carries no error"), Message->GetResult().IsSet());
		}
	}

	Manager->Tick();
	Manager->Close();
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
