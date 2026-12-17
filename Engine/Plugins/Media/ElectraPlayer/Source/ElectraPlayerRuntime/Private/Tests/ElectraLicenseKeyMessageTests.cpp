// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "CoreMinimal.h"
#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "ErrorDetail.h"
#include "PlayerFacility.h"
#include "HTTP/HTTPManager.h"
#include "Player/PlayerSessionServices.h"
#include "Player/PlayerLicenseKey.h"
#include "Player/Manifest.h"
#include "Decoder/DecoderBase.h"

/**
 * The DRM manager creates a license key message when a license request finishes and posts it to the player.
 * The header promises that the message keeps its own copy of the connection info taken at that moment, because
 * the request (and its retry info) keeps changing after the message was posted.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraLicenseKeyMessageConnectionInfoSnapshot, "Media.Electra.Contract.LicenseKeyMessage.ConnectionInfoIsCopiedAtCreation",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FElectraLicenseKeyMessageConnectionInfoSnapshot::RunTest(const FString& Parameters)
{
	using namespace Electra;

	HTTP::FConnectionInfo Source;
	Source.EffectiveURL = TEXT("https://127.0.0.1/license/first");
	Source.ContentType = TEXT("application/octet-stream");
	Source.NumberOfRedirections = 2;
	Source.StatusInfo.HTTPStatus = 403;
	Source.StatusInfo.ErrorDetail.SetError(UEMEDIA_ERROR_READ_ERROR).SetMessage(TEXT("Forbidden"));

	TSharedPtrTS<IPlayerMessage> Message = FLicenseKeyMessage::Create(FLicenseKeyMessage::EReason::LicenseKeyDownload, FErrorDetail(), &Source);
	if (!Message.IsValid())
	{
		AddError(TEXT("The test setup failed: no message"));
		return false;
	}
	const FLicenseKeyMessage* LicenseMessage = static_cast<const FLicenseKeyMessage*>(Message.Get());

	// The request goes on (retry or a new attempt) and changes its connection info after the message was posted.
	Source.EffectiveURL = TEXT("https://127.0.0.1/license/second");
	Source.ContentType = TEXT("text/plain");
	Source.NumberOfRedirections = 5;
	Source.StatusInfo.HTTPStatus = 200;
	Source.StatusInfo.ErrorDetail.Clear();

	const HTTP::FConnectionInfo& Kept = LicenseMessage->GetConnectionInfo();
	TestNotEqual(TEXT("The message holds its own connection info, not a reference to the request's"), &Kept, static_cast<const HTTP::FConnectionInfo*>(&Source));
	TestEqual(TEXT("Effective URL is the one at creation time"), Kept.EffectiveURL, FString(TEXT("https://127.0.0.1/license/first")));
	TestEqual(TEXT("Content type is the one at creation time"), Kept.ContentType, FString(TEXT("application/octet-stream")));
	TestEqual(TEXT("Redirection count is the one at creation time"), Kept.NumberOfRedirections, 2);
	TestEqual(TEXT("HTTP status is the one at creation time"), Kept.StatusInfo.HTTPStatus, 403);
	TestTrue(TEXT("Status error detail is the one at creation time"), Kept.StatusInfo.ErrorDetail.IsError());
	TestEqual(TEXT("Status error message is the one at creation time"), Kept.StatusInfo.ErrorDetail.GetMessage(), FString(TEXT("Forbidden")));

	// The DRM manager passes a null connection info when the request has none; the message then holds an empty one.
	TSharedPtrTS<IPlayerMessage> NoInfoMessage = FLicenseKeyMessage::Create(FLicenseKeyMessage::EReason::LicenseKeyDownload, FErrorDetail(), nullptr);
	if (!NoInfoMessage.IsValid())
	{
		AddError(TEXT("The test setup failed: no message without connection info"));
		return false;
	}
	const HTTP::FConnectionInfo& Empty = static_cast<const FLicenseKeyMessage*>(NoInfoMessage.Get())->GetConnectionInfo();
	TestTrue(TEXT("No connection info gives an empty effective URL"), Empty.EffectiveURL.IsEmpty());
	TestEqual(TEXT("No connection info gives HTTP status 0"), Empty.StatusInfo.HTTPStatus, 0);
	TestFalse(TEXT("No connection info gives no status error"), Empty.StatusInfo.ErrorDetail.IsError());

	// When the CDM rejects the key data, the DRM manager posts a message with reason LicenseKeyData and an error. The player
	// reports success, the failure reason and the posted error from GetResult(), so the message must keep the reason and the result.
	TestTrue(TEXT("The download message keeps reason LicenseKeyDownload"), LicenseMessage->GetReason() == FLicenseKeyMessage::EReason::LicenseKeyDownload);
	TestFalse(TEXT("The download message keeps a result without error"), LicenseMessage->GetResult().IsError());
	FErrorDetail KeyDataError;
	KeyDataError.SetError(UEMEDIA_ERROR_FORMAT_ERROR).SetMessage(TEXT("Invalid license key"));
	TSharedPtrTS<IPlayerMessage> KeyDataMessage = FLicenseKeyMessage::Create(FLicenseKeyMessage::EReason::LicenseKeyData, KeyDataError, &Source);
	if (!KeyDataMessage.IsValid())
	{
		AddError(TEXT("The test setup failed: no key data message"));
		return false;
	}
	const FLicenseKeyMessage* KeyDataLicenseMessage = static_cast<const FLicenseKeyMessage*>(KeyDataMessage.Get());
	TestTrue(TEXT("The key data message keeps reason LicenseKeyData"), KeyDataLicenseMessage->GetReason() == FLicenseKeyMessage::EReason::LicenseKeyData);
	TestTrue(TEXT("The key data message keeps the error"), KeyDataLicenseMessage->GetResult().IsError());
	TestEqual(TEXT("The key data message keeps the error message"), KeyDataLicenseMessage->GetResult().GetMessage(), FString(TEXT("Invalid license key")));
	return true;
}

/**
 * The player dispatches posted messages by comparing GetType() with each message class's Type(). The license key message
 * must report its own type through the base interface, and that type must differ from the other message types the player
 * checks, or the player would handle it as the wrong message.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraLicenseKeyMessageType, "Media.Electra.Contract.LicenseKeyMessage.TypeSelectsTheLicenseKeyHandler",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FElectraLicenseKeyMessageType::RunTest(const FString& Parameters)
{
	using namespace Electra;

	TSharedPtrTS<IPlayerMessage> Message = FLicenseKeyMessage::Create(FLicenseKeyMessage::EReason::LicenseKeyDownload, FErrorDetail(), nullptr);
	if (!Message.IsValid())
	{
		AddError(TEXT("The test setup failed: no message"));
		return false;
	}
	const FString& Type = Message->GetType();
	TestEqual(TEXT("GetType through the base interface equals FLicenseKeyMessage::Type"), Type, FLicenseKeyMessage::Type());
	TestNotEqual(TEXT("License key type differs from the playlist metadata update type"), Type, FPlaylistMetadataUpdateMessage::Type());
	TestNotEqual(TEXT("License key type differs from the decoder message type"), Type, FDecoderMessage::Type());
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
