// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "ArtifactInstallerSubsystem.h"

#include "Algo/Sort.h"
#include "ArtifactInstaller.h"
#include "ArtifactManifest.h"
#include "AssetRegistry/AssetData.h"
#include "AssetRegistry/AssetRegistryModule.h"
#include "AssetRegistry/IAssetRegistry.h"
#include "AsyncFunctionResult/AsyncFunctionResultUtils.h"
#include "Editor.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformTime.h"
#include "Kismet/KismetSystemLibrary.h"
#include "Logging/LogMacros.h"
#include "Misc/PackageName.h"
#include "Modules/ModuleManager.h"
#include "PluginBlueprintLibrary.h"
#include "ToolsetCore/ToolsetRegistration.h"
#include "UObject/Script.h"
#include "UObject/SoftObjectPath.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(ArtifactInstallerSubsystem)

#define LOCTEXT_NAMESPACE "ArtifactInstallerSubsystem"

DEFINE_LOG_CATEGORY_STATIC(LogArtifactInstallerSubsystem, Log, All);

namespace UE::ArtifactInstaller::UI::Private
{
namespace
{
constexpr double AsyncOperationTimeoutSeconds = 30.0 * 60.0;
constexpr float CancelPollIntervalSeconds = 0.1f;

bool GEnableArtifactInstallerToolset = true;

FAutoConsoleVariableRef CVarEnableArtifactInstallerToolset(
	TEXT("ArtifactInstaller.EnableToolset"),
	GEnableArtifactInstallerToolset,
	TEXT("Registers UArtifactInstallerSubsystem as an MCP toolset. Python can still call its functions directly when disabled."),
	FConsoleVariableDelegate::CreateLambda([](IConsoleVariable* InVariable)
	{
		if (GEditor && InVariable)
		{
			if (UArtifactInstallerSubsystem* Subsystem = GEditor->GetEditorSubsystem<UArtifactInstallerSubsystem>())
			{
				Subsystem->SetToolsetEnabled(InVariable->GetBool());
			}
		}
	}),
	ECVF_Default);

FString FormatError(const TCHAR* InCode, const FString& InMessage)
{
	return FString::Printf(TEXT("[%s] %s"), InCode, *InMessage);
}

FString FormatArgumentError(const TCHAR* InArgument, const FString& InMessage)
{
	return FString::Printf(TEXT("[InvalidArgument:%s] %s"), InArgument, *InMessage);
}

void RaiseScriptErrorOrLog(const FString& InMessage)
{
	if (FFrame::GetThreadLocalTopStackFrame())
	{
		UKismetSystemLibrary::RaiseScriptError(InMessage);
	}
	else
	{
		// RaiseScriptError is silent without a script frame, which is the case when called from C++.
		UE_LOGF(LogArtifactInstallerSubsystem, Error, "%ls", *InMessage);
	}
}

void WaitForAssetRegistry(IAssetRegistry& InAssetRegistry)
{
	if (!InAssetRegistry.IsSearchAllAssets())
	{
		InAssetRegistry.SearchAllAssets(/*bSynchronousSearch=*/true);
	}
	else if (InAssetRegistry.IsGathering())
	{
		if (InAssetRegistry.IsSearchAsync())
		{
			InAssetRegistry.WaitForCompletion();
		}
		else
		{
			InAssetRegistry.SearchAllAssets(/*bSynchronousSearch=*/true);
		}
	}
}

float ComputeRequestProgress(const FArtifactInstallStatus& InStatus)
{
	switch (InStatus.State)
	{
	case EArtifactInstallState::Ready:
		return 1.0f;
	case EArtifactInstallState::Acquiring:
		if (InStatus.bSizeKnown && InStatus.TotalBytes > 0)
		{
			const double Fraction = static_cast<double>(InStatus.CompletedBytes) / static_cast<double>(InStatus.TotalBytes);
			return static_cast<float>(FMath::Clamp(Fraction, 0.0, 0.99));
		}
		return -1.0f;
	case EArtifactInstallState::Registering:
		return 0.99f;
	default:
		return -1.0f;
	}
}

bool ValidateManifestPath(const FString& InManifestPath, FString& OutTrimmedPath, FString& OutError)
{
	OutTrimmedPath = InManifestPath.TrimStartAndEnd();
	if (OutTrimmedPath.IsEmpty())
	{
		OutError = FormatArgumentError(TEXT("ManifestPath"),
			TEXT("ManifestPath must not be empty. Call ListArtifactManifests to discover available manifest paths."));
		return false;
	}
	if (!FPackageName::IsValidObjectPath(OutTrimmedPath))
	{
		OutError = FormatArgumentError(TEXT("ManifestPath"),
			FString::Printf(TEXT("ManifestPath '%s' is not a valid Unreal object path (expected format like /Plugin/Path/Asset.Asset). Call ListArtifactManifests to discover available manifest paths."), *OutTrimmedPath));
		return false;
	}
	return true;
}
}
}

void UArtifactInstallAsyncResult::Cancel()
{
	check(IsInGameThread());
	if (bIsComplete)
	{
		return;
	}
	TFunction<void()> Handler = MoveTemp(CancelHandler);
	CancelHandler = nullptr;
	if (Handler)
	{
		Handler();
	}
}

float UArtifactInstallAsyncResult::GetProgress() const
{
	return Progress.load(std::memory_order_relaxed);
}

bool UArtifactInstallAsyncResult::SetValue(FArtifactInstallResult&& InValue)
{
	return MaybeBroadcastSuccessfulCompletion(MoveTemp(InValue), Value);
}

void UArtifactInstallAsyncResult::SetCancelHandler(TFunction<void()> InCancelHandler)
{
	CancelHandler = MoveTemp(InCancelHandler);
}

void UArtifactInstallAsyncResult::ClearCancelHandler()
{
	CancelHandler = nullptr;
}

void UArtifactInstallAsyncResult::SetProgress(float InFraction)
{
	Progress.store(InFraction < 0.0f ? -1.0f : FMath::Clamp(InFraction, 0.0f, 1.0f), std::memory_order_relaxed);
}

UArtifactInstallerSubsystem::UArtifactInstallerSubsystem() = default;
UArtifactInstallerSubsystem::~UArtifactInstallerSubsystem() = default;

void UArtifactInstallerSubsystem::Initialize(FSubsystemCollectionBase& InCollection)
{
	Super::Initialize(InCollection);
	bDeinitializing = false;
	SetToolsetEnabled(UE::ArtifactInstaller::UI::Private::GEnableArtifactInstallerToolset);
}

void UArtifactInstallerSubsystem::Deinitialize()
{
	bDeinitializing = true;
	CancelActiveOperation(UE::ArtifactInstaller::UI::Private::FormatError(
		TEXT("Canceled"), TEXT("The editor is shutting down.")));
	SetToolsetEnabled(false);
	Super::Deinitialize();
}

UObject* UArtifactInstallerSubsystem::ResolveToolDispatchTarget() const
{
	return GEditor ? GEditor->GetEditorSubsystem<UArtifactInstallerSubsystem>() : nullptr;
}

void UArtifactInstallerSubsystem::SetToolsetEnabled(bool bInEnabled)
{
	if (bInEnabled && !bDeinitializing)
	{
		if (!ToolsetRegistration)
		{
			ToolsetRegistration = MakeUnique<UE::Toolset::FToolsetRegistration>(StaticClass());
		}
	}
	else
	{
		ToolsetRegistration.Reset();
	}
}

FArtifactManifestListResult UArtifactInstallerSubsystem::ListArtifactManifests(const FString& PluginName, int32 MaxResults) const
{
	using namespace UE::ArtifactInstaller::UI::Private;

	FArtifactManifestListResult Result;
	if (MaxResults < 0)
	{
		RaiseScriptErrorOrLog(FormatArgumentError(TEXT("MaxResults"),
			FString::Printf(TEXT("MaxResults must be 0 or greater (got %d)."), MaxResults)));
		return Result;
	}

	IAssetRegistry& AssetRegistry = FModuleManager::LoadModuleChecked<FAssetRegistryModule>(TEXT("AssetRegistry")).Get();
	WaitForAssetRegistry(AssetRegistry);

	FARFilter Filter;
	Filter.ClassPaths.Add(UArtifactManifest::StaticClass()->GetClassPathName());
	Filter.bRecursiveClasses = true;

	TArray<FAssetData> Assets;
	AssetRegistry.GetAssets(Filter, Assets);

	const FString PluginFilter = PluginName.TrimStartAndEnd();
	TArray<FArtifactManifestInfo> Matches;
	Matches.Reserve(Assets.Num());

	for (const FAssetData& AssetData : Assets)
	{
		const FSoftObjectPath ObjectPath = AssetData.GetSoftObjectPath();
		FString OwningPlugin;
		UPluginBlueprintLibrary::GetPluginNameForObjectPath(ObjectPath, OwningPlugin);

		if (!PluginFilter.IsEmpty() && !OwningPlugin.Equals(PluginFilter, ESearchCase::IgnoreCase))
		{
			continue;
		}

		FArtifactManifestInfo& Info = Matches.AddDefaulted_GetRef();
		Info.ManifestPath = ObjectPath.ToString();
		Info.PluginName = MoveTemp(OwningPlugin);
	}

	Algo::Sort(Matches, [](const FArtifactManifestInfo& InA, const FArtifactManifestInfo& InB)
	{
		return InA.ManifestPath < InB.ManifestPath;
	});

	Result.TotalCount = Matches.Num();
	const int32 ReturnCount = FMath::Min(Matches.Num(), MaxResults);
	Result.bTruncated = Result.TotalCount > ReturnCount;
	Result.Manifests.Reserve(ReturnCount);

	FArtifactInstaller& Installer = FArtifactInstaller::Get();
	for (int32 Index = 0; Index < ReturnCount; ++Index)
	{
		FArtifactManifestInfo& Info = Result.Manifests.Add_GetRef(MoveTemp(Matches[Index]));
		FArtifactInstallOptions Options;
		Options.ManifestPath = Info.ManifestPath;
		Options.DisplayName = LOCTEXT("ListDisplayName", "manifest artifacts");
		FText LocalError;
		Info.bInstalled = Installer.CheckLocalFiles(Options, LocalError);
	}

	return Result;
}

UArtifactInstallAsyncResult* UArtifactInstallerSubsystem::InstallArtifactsAsync(const FString& ManifestPath)
{
	using namespace UE::ArtifactInstaller::UI::Private;

	FString TrimmedPath;
	FString ValidationError;
	if (!ValidateManifestPath(ManifestPath, TrimmedPath, ValidationError))
	{
		return UE::AsyncFunctionResult::MakeErrorResult<UArtifactInstallAsyncResult>(ValidationError);
	}

	if (bDeinitializing)
	{
		return UE::AsyncFunctionResult::MakeErrorResult<UArtifactInstallAsyncResult>(
			FormatError(TEXT("Canceled"), TEXT("The editor is shutting down.")));
	}

	if (ActiveFlowCancel || PendingResult || FArtifactInstaller::Get().HasActiveRequest())
	{
		return UE::AsyncFunctionResult::MakeErrorResult<UArtifactInstallAsyncResult>(
			FormatError(TEXT("AlreadyInProgress"), TEXT("Another artifact installation is active. Wait for it to finish or cancel it before retrying.")));
	}

	UArtifactInstallAsyncResult* Result = NewObject<UArtifactInstallAsyncResult>();
	PendingResult = Result;
	ActiveDeadlineSeconds = FPlatformTime::Seconds() + AsyncOperationTimeoutSeconds;
	ObservedRequest.Reset();
	ObservedTotalBytes = 0;
	ObservedFiles.Reset();
	bObservedDownload = false;

	const TWeakObjectPtr<UArtifactInstallerSubsystem> WeakSubsystem(this);
	const TWeakObjectPtr<UArtifactInstallAsyncResult> WeakResult(Result);

	Result->SetCancelHandler([WeakSubsystem]()
	{
		if (UArtifactInstallerSubsystem* Subsystem = WeakSubsystem.Get())
		{
			Subsystem->CancelActiveOperation(FormatError(TEXT("Canceled"), TEXT("The artifact installation was canceled. Already-installed files were kept.")));
		}
	});

	FArtifactInstaller& Installer = FArtifactInstaller::Get();
	RequestStartedHandle = Installer.OnRequestStarted().AddUObject(this, &UArtifactInstallerSubsystem::OnInstallerRequestStarted);
	StatusChangedHandle = Installer.OnRequestStatusChanged().AddUObject(this, &UArtifactInstallerSubsystem::OnInstallerStatusChanged);

	FArtifactInstallOptions InstallOptions;
	InstallOptions.ManifestPath = TrimmedPath;
	InstallOptions.DisplayName = LOCTEXT("InstallDisplayName", "manifest artifacts");

	FArtifactInstallFlowOptions FlowOptions;
	FlowOptions.DownloadReasonText = LOCTEXT("InstallDownloadReason", "Additional files are required before this feature can run.");

	bStartingFlow = true;
	FArtifactInstallFlow::FCancel CancelHandle = FArtifactInstallFlow::Start(
		MoveTemp(InstallOptions),
		FlowOptions,
		[WeakSubsystem, WeakResult](FArtifactInstallFlow::EResult InFlowResult, const FText& InError)
		{
			FArtifactInstallResult Payload;
			bool bStillOwned = false;
			if (UArtifactInstallerSubsystem* Subsystem = WeakSubsystem.Get())
			{
				if (Subsystem->PendingResult == WeakResult.Get())
				{
					bStillOwned = true;
					Payload.bAlreadyInstalled = !Subsystem->bObservedDownload;
					Payload.TotalBytes = Subsystem->bObservedDownload ? Subsystem->ObservedTotalBytes : 0;
					if (Subsystem->bObservedDownload)
					{
						Payload.InstalledFiles = MoveTemp(Subsystem->ObservedFiles);
					}
					Subsystem->ClearActiveOperation();
				}
			}

			UArtifactInstallAsyncResult* StrongResult = WeakResult.Get();
			if (!bStillOwned || !StrongResult || StrongResult->bIsComplete)
			{
				return;
			}
			StrongResult->ClearCancelHandler();

			switch (InFlowResult)
			{
			case FArtifactInstallFlow::EResult::Ready:
				StrongResult->SetProgress(1.0f);
				StrongResult->SetValue(MoveTemp(Payload));
				break;
			case FArtifactInstallFlow::EResult::Cancelled:
				StrongResult->SetError(FormatError(TEXT("Canceled"), TEXT("The artifact installation was canceled. Already-installed files were kept.")));
				break;
			case FArtifactInstallFlow::EResult::Failed:
			default:
				StrongResult->SetError(FormatError(TEXT("InstallFailed"),
					InError.IsEmpty() ? TEXT("Failed to install required artifacts.") : InError.ToString()));
				break;
			}
		});
	bStartingFlow = false;

	if (PendingResult == Result && CancelHandle)
	{
		ActiveFlowCancel = MoveTemp(CancelHandle);
		ActiveTickerHandle = FTSTicker::GetCoreTicker().AddTicker(
			FTickerDelegate::CreateUObject(this, &UArtifactInstallerSubsystem::TickActiveOperation),
			CancelPollIntervalSeconds);
	}
	else if (PendingResult == Result)
	{
		ClearActiveOperation();
	}

	return Result;
}

void UArtifactInstallerSubsystem::OnInstallerRequestStarted(const TSharedRef<FArtifactInstallRequest>& InRequest)
{
	if (bStartingFlow && !ObservedRequest.IsValid())
	{
		ObservedRequest = InRequest;
	}
}

void UArtifactInstallerSubsystem::OnInstallerStatusChanged(const TSharedRef<FArtifactInstallRequest>& InRequest, const FArtifactInstallStatus& InStatus)
{
	if (ObservedRequest.Pin() != InRequest)
	{
		return;
	}

	if (InStatus.State == EArtifactInstallState::Acquiring || InStatus.State == EArtifactInstallState::Registering)
	{
		bObservedDownload = true;
	}

	if (InStatus.bSizeKnown)
	{
		ObservedTotalBytes = InStatus.TotalBytes;
	}

	if (!InStatus.FilesToDownload.IsEmpty() && ObservedFiles.Num() != InStatus.FilesToDownload.Num())
	{
		ObservedFiles.Reset(InStatus.FilesToDownload.Num());
		for (const FArtifactInstallFileStatus& File : InStatus.FilesToDownload)
		{
			ObservedFiles.Add(File.DestinationPath);
		}
	}

	if (PendingResult)
	{
		PendingResult->SetProgress(UE::ArtifactInstaller::UI::Private::ComputeRequestProgress(InStatus));
	}
}

void UArtifactInstallerSubsystem::ClearActiveOperation()
{
	if (ActiveTickerHandle.IsValid())
	{
		FTSTicker::GetCoreTicker().RemoveTicker(ActiveTickerHandle);
		ActiveTickerHandle.Reset();
	}

	FArtifactInstaller& Installer = FArtifactInstaller::Get();
	if (RequestStartedHandle.IsValid())
	{
		Installer.OnRequestStarted().Remove(RequestStartedHandle);
		RequestStartedHandle.Reset();
	}
	if (StatusChangedHandle.IsValid())
	{
		Installer.OnRequestStatusChanged().Remove(StatusChangedHandle);
		StatusChangedHandle.Reset();
	}

	ActiveFlowCancel = nullptr;
	ObservedRequest.Reset();
	ObservedTotalBytes = 0;
	ObservedFiles.Reset();
	bObservedDownload = false;
	bStartingFlow = false;
	PendingResult = nullptr;
	ActiveDeadlineSeconds = 0.0;
}

bool UArtifactInstallerSubsystem::TickActiveOperation(float InDeltaTime)
{
	if (!PendingResult || !ActiveFlowCancel)
	{
		ClearActiveOperation();
		return false;
	}

	if (PendingResult->bIsComplete || PendingResult->IsCanceled())
	{
		CancelActiveOperation(UE::ArtifactInstaller::UI::Private::FormatError(
			TEXT("Canceled"), TEXT("The artifact installation was canceled. Already-installed files were kept.")));
		return false;
	}

	if (ActiveDeadlineSeconds > 0.0 && FPlatformTime::Seconds() >= ActiveDeadlineSeconds)
	{
		CancelActiveOperation(UE::ArtifactInstaller::UI::Private::FormatError(
			TEXT("TimedOut"), TEXT("The artifact installation exceeded the 30-minute timeout.")));
		return false;
	}

	return true;
}

void UArtifactInstallerSubsystem::CancelActiveOperation(const FString& InError)
{
	FArtifactInstallFlow::FCancel FlowCancel = MoveTemp(ActiveFlowCancel);
	TSharedPtr<FArtifactInstallRequest> Request = ObservedRequest.Pin();
	UArtifactInstallAsyncResult* Result = PendingResult.Get();
	ClearActiveOperation();

	// Cancel the flow first so FArtifactInstaller::HasActiveRequest() is false if an OnCompleted handler retries synchronously.
	// FArtifactInstallFlow::Cancel suppresses its own completion callback. If called re-entrantly during FArtifactInstallFlow::Start
	// before ActiveFlowCancel is returned, cancel the observed request directly so the installer lock is released before SetError.
	if (FlowCancel)
	{
		FlowCancel();
	}
	else if (Request)
	{
		Request->Cancel();
	}

	if (Result)
	{
		Result->ClearCancelHandler();
		if (!Result->bIsComplete)
		{
			Result->SetError(InError);
		}
	}
}

#undef LOCTEXT_NAMESPACE
