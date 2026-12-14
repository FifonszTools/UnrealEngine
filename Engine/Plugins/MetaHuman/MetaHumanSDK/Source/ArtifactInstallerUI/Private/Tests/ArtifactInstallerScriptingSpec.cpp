// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#if WITH_DEV_AUTOMATION_TESTS

#include "ArtifactInstaller.h"
#include "ArtifactInstallerScriptingTypes.h"
#include "ArtifactInstallerSubsystem.h"
#include "ArtifactManifest.h"
#include "AsyncFunctionResult/AsyncFunctionResultFutureHandler.h"
#include "Blueprint/ScriptExceptionCapture.h"
#include "Editor.h"
#include "Misc/AutomationTest.h"
#include "Misc/Guid.h"
#include "ToolsetCore/ToolsetProvider.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"

BEGIN_DEFINE_SPEC(FArtifactInstallerScriptingSpec, "ArtifactInstaller.Scripting", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
END_DEFINE_SPEC(FArtifactInstallerScriptingSpec)

void FArtifactInstallerScriptingSpec::Define()
{
	It(TEXT("exposes the PATT toolset surface on UArtifactInstallerSubsystem"), [this]()
	{
		const UClass* SubsystemClass = UArtifactInstallerSubsystem::StaticClass();
		TestTrue(TEXT("Subsystem implements UToolsetProvider"), SubsystemClass->ImplementsInterface(UToolsetProvider::StaticClass()));

		const IToolsetProvider* Provider = Cast<IToolsetProvider>(SubsystemClass->GetDefaultObject());
		if (TestNotNull(TEXT("CDO implements IToolsetProvider"), Provider))
		{
			TestTrue(TEXT("UsesInstanceDispatch is true"), Provider->UsesInstanceDispatch());
			UArtifactInstallerSubsystem* LiveSubsystem = GEditor ? GEditor->GetEditorSubsystem<UArtifactInstallerSubsystem>() : nullptr;
			if (LiveSubsystem)
			{
				TestEqual(TEXT("ResolveToolDispatchTarget returns the live editor subsystem"),
					Provider->ResolveToolDispatchTarget(), static_cast<UObject*>(LiveSubsystem));
			}
		}

		struct FExpectedTool
		{
			const TCHAR* Name;
			const TCHAR* AccessMode;
		};
		const FExpectedTool ExpectedTools[] = {
			{ TEXT("ListArtifactManifests"), TEXT("Read") },
			{ TEXT("InstallArtifactsAsync"), TEXT("Write") },
		};
		for (const FExpectedTool& Expected : ExpectedTools)
		{
			const UFunction* Function = SubsystemClass->FindFunctionByName(Expected.Name);
			if (!TestNotNull(FString::Printf(TEXT("%s exists"), Expected.Name), Function))
			{
				continue;
			}
			TestFalse(FString::Printf(TEXT("%s is not BlueprintCallable"), Expected.Name), Function->HasAnyFunctionFlags(FUNC_BlueprintCallable));
			TestFalse(FString::Printf(TEXT("%s is non-static"), Expected.Name), Function->HasAnyFunctionFlags(FUNC_Static));
#if WITH_EDITORONLY_DATA
			TestTrue(FString::Printf(TEXT("%s is PythonCallable"), Expected.Name), Function->HasMetaData(TEXT("PythonCallable")));
			TestTrue(FString::Printf(TEXT("%s is AICallable"), Expected.Name), Function->HasMetaData(TEXT("AICallable")));
			TestEqual(FString::Printf(TEXT("%s has expected AIAccessMode"), Expected.Name),
				Function->GetMetaData(TEXT("AIAccessMode")), FString(Expected.AccessMode));
#endif
		}

		const UClass* ResultClass = UArtifactInstallAsyncResult::StaticClass();
		TestNotNull(TEXT("UArtifactInstallAsyncResult has Value property"), ResultClass->FindPropertyByName(TEXT("Value")));
		TestNotNull(TEXT("UArtifactInstallAsyncResult has Cancel"), ResultClass->FindFunctionByName(TEXT("Cancel")));
		TestNotNull(TEXT("UArtifactInstallAsyncResult has GetProgress"), ResultClass->FindFunctionByName(TEXT("GetProgress")));
	});

	It(TEXT("raises InvalidArgument on ListArtifactManifests when MaxResults is negative"), [this]()
	{
		UArtifactInstallerSubsystem* Subsystem = GEditor ? GEditor->GetEditorSubsystem<UArtifactInstallerSubsystem>() : nullptr;
		if (!TestNotNull(TEXT("Live UArtifactInstallerSubsystem"), Subsystem)) { return; }

		AddExpectedMessagePlain(TEXT("[InvalidArgument:MaxResults]"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);

		FScopedScriptExceptionCapture Capture;
		FArtifactManifestListResult Result;
		FScopedScriptExceptionCapture::CallWithinScriptContext([&]()
		{
			Result = Subsystem->ListArtifactManifests(TEXT(""), -1);
		});

		TestFalse(TEXT("Captured a script exception"), Capture.GetCapturedMessage().IsEmpty());
		TestTrue(TEXT("Exception carries [InvalidArgument:MaxResults]"),
			Capture.GetCapturedMessage().Contains(TEXT("[InvalidArgument:MaxResults]")));
		TestTrue(TEXT("Manifests remain empty on error"), Result.Manifests.IsEmpty());
		TestEqual(TEXT("TotalCount remains 0 on error"), Result.TotalCount, 0);
	});

	It(TEXT("counts manifests when MaxResults is 0 and respects PluginName filter"), [this]()
	{
		UArtifactInstallerSubsystem* Subsystem = GEditor ? GEditor->GetEditorSubsystem<UArtifactInstallerSubsystem>() : nullptr;
		if (!TestNotNull(TEXT("Live UArtifactInstallerSubsystem"), Subsystem)) { return; }

		const FArtifactManifestListResult ZeroCap = Subsystem->ListArtifactManifests(TEXT(""), 0);
		TestTrue(TEXT("Zero cap returns no manifest entries"), ZeroCap.Manifests.IsEmpty());
		TestEqual(TEXT("Zero cap sets bTruncated when manifests exist"), ZeroCap.bTruncated, ZeroCap.TotalCount > 0);

		const FArtifactManifestListResult MissingPlugin = Subsystem->ListArtifactManifests(TEXT("NonExistentPlugin_") + FGuid::NewGuid().ToString(EGuidFormats::Digits), 50);
		TestEqual(TEXT("Unknown plugin yields 0 matches"), MissingPlugin.TotalCount, 0);
		TestTrue(TEXT("Unknown plugin returns empty list"), MissingPlugin.Manifests.IsEmpty());
		TestFalse(TEXT("Unknown plugin is not truncated"), MissingPlugin.bTruncated);
	});

	It(TEXT("rejects invalid arguments on InstallArtifactsAsync"), [this]()
	{
		UArtifactInstallerSubsystem* Subsystem = GEditor ? GEditor->GetEditorSubsystem<UArtifactInstallerSubsystem>() : nullptr;
		if (!TestNotNull(TEXT("Live UArtifactInstallerSubsystem"), Subsystem)) { return; }

		const UArtifactInstallAsyncResult* EmptyResult = Subsystem->InstallArtifactsAsync(TEXT("   "));
		TestTrue(TEXT("Empty install manifest completes with error"),
			EmptyResult && EmptyResult->bIsComplete && EmptyResult->Error.Contains(TEXT("[InvalidArgument:ManifestPath]")));

		const UArtifactInstallAsyncResult* MalformedResult = Subsystem->InstallArtifactsAsync(TEXT("/Game//Malformed.Malformed"));
		TestTrue(TEXT("Malformed install manifest completes with [InvalidArgument:ManifestPath]"),
			MalformedResult && MalformedResult->bIsComplete && MalformedResult->Error.Contains(TEXT("[InvalidArgument:ManifestPath]")));
	});

	It(TEXT("fails with InstallFailed for a missing or invalid manifest"), [this]()
	{
		UArtifactInstallerSubsystem* Subsystem = GEditor ? GEditor->GetEditorSubsystem<UArtifactInstallerSubsystem>() : nullptr;
		if (!TestNotNull(TEXT("Live UArtifactInstallerSubsystem"), Subsystem)) { return; }
		if (!TestFalse(TEXT("No other install is active"), FArtifactInstaller::Get().HasActiveRequest())) { return; }

		const FString Id = FGuid::NewGuid().ToString(EGuidFormats::Digits);
		UPackage* Package = CreatePackage(*FString::Printf(TEXT("/Game/ArtifactInstallerScriptingTest_%s"), *Id));
		Package->SetFlags(RF_Transient);
		const TStrongObjectPtr<UArtifactManifest> EmptyManifest(NewObject<UArtifactManifest>(Package, TEXT("EmptyManifest"), RF_Transient));

		const UArtifactInstallAsyncResult* InstallResult = Subsystem->InstallArtifactsAsync(EmptyManifest->GetPathName());
		TestTrue(TEXT("Invalid manifest install settles with [InstallFailed]"),
			InstallResult && InstallResult->bIsComplete && InstallResult->Error.Contains(TEXT("[InstallFailed]")));
		TestFalse(TEXT("No active request left after failed install"), FArtifactInstaller::Get().HasActiveRequest());
	});

	It(TEXT("settles with [Canceled] when an active request is canceled externally via the toast or installer"), [this]()
	{
		UArtifactInstallerSubsystem* Subsystem = GEditor ? GEditor->GetEditorSubsystem<UArtifactInstallerSubsystem>() : nullptr;
		if (!TestNotNull(TEXT("Live UArtifactInstallerSubsystem"), Subsystem)) { return; }
		FArtifactInstaller& Installer = FArtifactInstaller::Get();
		if (!TestFalse(TEXT("No other install is active"), Installer.HasActiveRequest())) { return; }

		const FString Id = FGuid::NewGuid().ToString(EGuidFormats::Digits);
		UPackage* Package = CreatePackage(*FString::Printf(TEXT("/Game/ArtifactInstallerScriptingCancel_%s"), *Id));
		Package->SetFlags(RF_Transient);
		const TStrongObjectPtr<UArtifactManifest> Manifest(NewObject<UArtifactManifest>(Package, TEXT("Manifest"), RF_Transient));
		FArtifactManifestEntry& File = Manifest->Entries.AddDefaulted_GetRef();
		File.ItemId = TEXT("scripting-cancel-test-") + Id;
		File.Version = TEXT("1.0.0");
		File.DestinationPath = FString::Printf(TEXT("/Game/ArtifactInstallerScriptingCancel_%s.bin"), *Id);

		// Cancel externally (matching the editor toast's Cancel button) before any network query starts.
		bool bCanceledInstall = false;
		const FDelegateHandle InstallHandle = Installer.OnRequestStatusChanged().AddLambda(
			[&bCanceledInstall](const TSharedRef<FArtifactInstallRequest>& InRequest, const FArtifactInstallStatus& InStatus)
			{
				if (InStatus.State == EArtifactInstallState::Checking && !InStatus.FilesToDownload.IsEmpty() && !bCanceledInstall)
				{
					bCanceledInstall = true;
					InRequest->Cancel();
				}
			});

		const UArtifactInstallAsyncResult* InstallResult = Subsystem->InstallArtifactsAsync(Manifest->GetPathName());
		Installer.OnRequestStatusChanged().Remove(InstallHandle);

		TestTrue(TEXT("External cancel ran on active install request"), bCanceledInstall);
		TestTrue(TEXT("Externally canceled install settles with [Canceled]"),
			InstallResult && InstallResult->bIsComplete && InstallResult->Error.Contains(TEXT("[Canceled]")));
		TestFalse(TEXT("No active request left after external install cancel"), Installer.HasActiveRequest());
	});

	It(TEXT("preserves [TimedOut] error and releases the installer lock before signaling completion"), [this]()
	{
		UArtifactInstallerSubsystem* Subsystem = GEditor ? GEditor->GetEditorSubsystem<UArtifactInstallerSubsystem>() : nullptr;
		if (!TestNotNull(TEXT("Live UArtifactInstallerSubsystem"), Subsystem)) { return; }
		FArtifactInstaller& Installer = FArtifactInstaller::Get();
		if (!TestFalse(TEXT("No other install is active"), Installer.HasActiveRequest())) { return; }

		const FString Id = FGuid::NewGuid().ToString(EGuidFormats::Digits);
		UPackage* Package = CreatePackage(*FString::Printf(TEXT("/Game/ArtifactInstallerScriptingTimeout_%s"), *Id));
		Package->SetFlags(RF_Transient);
		const TStrongObjectPtr<UArtifactManifest> Manifest(NewObject<UArtifactManifest>(Package, TEXT("Manifest"), RF_Transient));
		FArtifactManifestEntry& File = Manifest->Entries.AddDefaulted_GetRef();
		File.ItemId = TEXT("scripting-timeout-test-") + Id;
		File.Version = TEXT("1.0.0");
		File.DestinationPath = FString::Printf(TEXT("/Game/ArtifactInstallerScriptingTimeout_%s.bin"), *Id);

		// Verify that CancelActiveOperation releases FArtifactInstaller's active-request lock before
		// signaling completion on the async result.
		bool bTriggeredCancel = false;
		bool bFutureCompleted = false;
		bool bActiveDuringCompletion = true;
		TStrongObjectPtr<UAsyncFunctionResultFutureHandler> FutureHandler;
		const FDelegateHandle Handle = Installer.OnRequestStatusChanged().AddLambda(
			[Subsystem, &Installer, &bTriggeredCancel, &bFutureCompleted, &bActiveDuringCompletion, &FutureHandler](const TSharedRef<FArtifactInstallRequest>& InRequest, const FArtifactInstallStatus& InStatus)
			{
				if (InStatus.State == EArtifactInstallState::Checking && !InStatus.FilesToDownload.IsEmpty() && !bTriggeredCancel)
				{
					bTriggeredCancel = true;
					if (UArtifactInstallAsyncResult* LiveResult = Subsystem->PendingResult.Get())
					{
						FutureHandler = UAsyncFunctionResultFutureHandler::Create(LiveResult);
						FutureHandler->GetValueAsJson().Next([&Installer, &bFutureCompleted, &bActiveDuringCompletion](const TValueOrError<TSharedPtr<FJsonValue>, FString>&)
						{
							bFutureCompleted = true;
							bActiveDuringCompletion = Installer.HasActiveRequest();
						});
					}
					Subsystem->CancelActiveOperation(TEXT("[TimedOut] Simulated timeout."));
				}
			});

		const UArtifactInstallAsyncResult* InstallResult = Subsystem->InstallArtifactsAsync(Manifest->GetPathName());
		Installer.OnRequestStatusChanged().Remove(Handle);

		TestTrue(TEXT("Simulated timeout ran on active request"), bTriggeredCancel);
		TestTrue(TEXT("Completion callback fired synchronously"), bFutureCompleted);
		TestFalse(TEXT("Installer lock is already released when completion is signaled"), bActiveDuringCompletion);
		TestTrue(TEXT("Timed-out install preserves [TimedOut] error"),
			InstallResult && InstallResult->bIsComplete && InstallResult->Error == TEXT("[TimedOut] Simulated timeout."));
		TestFalse(TEXT("No active request left after timeout"), Installer.HasActiveRequest());
	});
}

#endif // WITH_DEV_AUTOMATION_TESTS
