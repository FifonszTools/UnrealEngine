// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "SourceControlViewportStatusRequests.h"
#include "SourceControlViewportUtils.h"
#include "DataStorage/Features.h"
#include "Editor.h"
#include "Elements/Columns/TypedElementCompatibilityColumns.h"
#include "Elements/Columns/TypedElementHandleColumn.h"
#include "Elements/Columns/TypedElementPackageColumns.h"
#include "Elements/Columns/TypedElementVisibilityColumns.h"
#include "Elements/Framework/TypedElementQueryBuilder.h"
#include "Elements/Framework/TypedElementRegistry.h"
#include "Elements/Interfaces/TypedElementDataStorageInterface.h"
#include "Elements/Interfaces/TypedElementWorldInterface.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformTime.h"
#include "ISourceControlModule.h"
#include "ISourceControlProvider.h"
#include "LevelEditorViewport.h"
#include "Modules/ModuleManager.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"
#include "SceneView.h"
#include "SourceControlFileStatusMonitor.h"
#include "SourceControlOperations.h"
#include "UObject/Package.h"

static TAutoConsoleVariable<float> CVarSourceControlViewportStatusRequestDistance(
	TEXT("SourceControl.ViewportStatus.RequestDistance"),
	0.0f,
	TEXT("Distance from the viewport camera up to which the revision control status of actors in view is requested. 0 disables the requests."),
	ECVF_Default);

static TAutoConsoleVariable<float> CVarSourceControlViewportStatusRequestInterval(
	TEXT("SourceControl.ViewportStatus.RequestInterval"),
	0.5f,
	TEXT("Minimum time in seconds between two requests for the revision control status of actors in view while the viewport camera moves."),
	ECVF_Default);

FSourceControlViewportStatusRequests::FSourceControlViewportStatusRequests()
{
}

FSourceControlViewportStatusRequests::~FSourceControlViewportStatusRequests()
{
	if (ISourceControlModule* SourceControlModule = FModuleManager::GetModulePtr<ISourceControlModule>("SourceControl"))
	{
		SourceControlModule->UnregisterProviderChanged(ProviderChangedHandle);
	}
	ProviderChangedHandle.Reset();

	using namespace UE::Editor::DataStorage;
	if (ObjectsQuery != InvalidQueryHandle)
	{
		if (ICoreProvider* DataStorage = GetMutableDataStorageFeature<ICoreProvider>(StorageFeatureName))
		{
			DataStorage->UnregisterQuery(ObjectsQuery);
		}
	}

	FTSTicker::RemoveTicker(TickHandle);
	TickHandle.Reset();
}

void FSourceControlViewportStatusRequests::Init()
{
	TickHandle = FTSTicker::GetCoreTicker().AddTicker(
		FTickerDelegate::CreateRaw(this, &FSourceControlViewportStatusRequests::Tick)
	);

	// States of the previous provider are gone, so everything in view has to be requested again.
	ProviderChangedHandle = ISourceControlModule::Get().RegisterProviderChanged(
		FSourceControlProviderChanged::FDelegate::CreateSPLambda(AsShared(),
			[this](ISourceControlProvider& OldProvider, ISourceControlProvider& NewProvider)
			{
				PendingFiles.Reset();
				CameraStates.Reset();
			})
	);
}

void FSourceControlViewportStatusRequests::SetEnabled(bool bInEnabled)
{
	bEnabled = bInEnabled;
}

bool FSourceControlViewportStatusRequests::Tick(float DeltaTime)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(FSourceControlViewportStatusRequests::Tick);

	ISourceControlModule& SourceControlModule = ISourceControlModule::Get();
	ISourceControlProvider& SourceControlProvider = SourceControlModule.GetProvider();

	const bool bAnyFeedbackEnabled =
		SourceControlViewportUtils::GetFeedbackEnabled(nullptr, ESourceControlStatus::CheckedOutByOtherUser) ||
		SourceControlViewportUtils::GetFeedbackEnabled(nullptr, ESourceControlStatus::NotAtHeadRevision) ||
		SourceControlViewportUtils::GetFeedbackEnabled(nullptr, ESourceControlStatus::CheckedOut) ||
		SourceControlViewportUtils::GetFeedbackEnabled(nullptr, ESourceControlStatus::OpenForAdd);

	if (!bEnabled || CVarSourceControlViewportStatusRequestDistance.GetValueOnGameThread() <= 0.0f || !bAnyFeedbackEnabled || GEditor == nullptr || !SourceControlModule.IsEnabled() || !SourceControlProvider.IsAvailable())
	{
		// Forget the cameras so everything in view is requested once this becomes active again.
		CameraStates.Reset();
		return true;
	}

	TArray<FLevelEditorViewportClient*, TInlineAllocator<4>> ViewportClients;
	TMap<const FLevelEditorViewportClient*, FCameraState> NewCameraStates;

	for (FLevelEditorViewportClient* ViewportClient : GEditor->GetLevelViewportClients())
	{
		if (ViewportClient == nullptr || ViewportClient->Viewport == nullptr || !ViewportClient->IsPerspective() || !ViewportClient->IsVisible())
		{
			continue;
		}

		UWorld* World = ViewportClient->GetWorld();
		if (World == nullptr || World->WorldType != EWorldType::Editor)
		{
			continue;
		}

		FCameraState CameraState;
		CameraState.World = World;
		CameraState.Location = ViewportClient->GetViewLocation();
		CameraState.Rotation = ViewportClient->GetViewRotation();
		CameraState.Size = ViewportClient->Viewport->GetSizeXY();
		CameraState.FOV = ViewportClient->ViewFOV;

		if (CameraState.Size.GetMin() <= 0)
		{
			continue;
		}

		const FCameraState* PreviousCameraState = CameraStates.Find(ViewportClient);
		if (PreviousCameraState == nullptr || !(*PreviousCameraState == CameraState))
		{
			bScanRequired = true;
		}

		NewCameraStates.Add(ViewportClient, MoveTemp(CameraState));
		ViewportClients.Add(ViewportClient);
	}

	CameraStates = MoveTemp(NewCameraStates);

	const double CurrentTime = FPlatformTime::Seconds();
	const double ScanInterval = CVarSourceControlViewportStatusRequestInterval.GetValueOnGameThread();
	if (!bScanRequired || CurrentTime - LastScanTime < ScanInterval)
	{
		return true;
	}

	bScanRequired = false;
	LastScanTime = CurrentTime;

	Scan(ViewportClients);

	return true;
}

void FSourceControlViewportStatusRequests::Scan(TConstArrayView<FLevelEditorViewportClient*> ViewportClients)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(FSourceControlViewportStatusRequests::Scan);

	using namespace UE::Editor::DataStorage;
	using namespace UE::Editor::DataStorage::Queries;

	ICoreProvider* DataStorage = GetMutableDataStorageFeature<ICoreProvider>(StorageFeatureName);
	UTypedElementRegistry* Registry = UTypedElementRegistry::GetInstance();
	if (DataStorage == nullptr || Registry == nullptr)
	{
		return;
	}

	ISourceControlProvider& SourceControlProvider = ISourceControlModule::Get().GetProvider();

	const double RequestDistanceSquared = FMath::Square(static_cast<double>(CVarSourceControlViewportStatusRequestDistance.GetValueOnGameThread()));

	// Mirrors the objects the overlays apply to: OFPA actors and OFPE entities.
	if (ObjectsQuery == InvalidQueryHandle)
	{
		ObjectsQuery = DataStorage->RegisterQuery(
			Select()
				.ReadOnly<FTypedElementUObjectColumn, FTypedElementWorldColumn, FTypedElementPackageReference, FTedsTypedElementColumn>()
			.Where()
				.All<FTedsPrimaryPackageObjectTag>()
			.Compile());
	}

	TSet<const UWorld*> Worlds;
	for (FLevelEditorViewportClient* ViewportClient : ViewportClients)
	{
		Worlds.Add(ViewportClient->GetWorld());
	}

	struct FCandidate
	{
		FTypedElementHandle Handle;
		RowHandle Row = InvalidRowHandle;
		RowHandle PackageRow = InvalidRowHandle;
		const UWorld* World = nullptr;
		FBox Bounds = FBox(ForceInit);
	};

	// Gather the actors and entities in the worlds of the viewports; newly created packages aren't on disk, so have no status to request.
	TArray<FCandidate> Candidates;
	DataStorage->RunQuery(ObjectsQuery, CreateDirectQueryCallbackBinding(
		[&Candidates, &Worlds](const IDirectQueryContext& Context, const FTypedElementUObjectColumn* Objects, const FTypedElementWorldColumn* ObjectWorlds,
			const FTypedElementPackageReference* PackageReferences, const FTedsTypedElementColumn* Elements)
		{
			const TConstArrayView<RowHandle> Rows = Context.GetRowHandles();
			for (uint32 Index = 0; Index < Context.GetRowCount(); ++Index)
			{
				const UWorld* World = ObjectWorlds[Index].World.Get();
				const UObject* Object = Objects[Index].Object.Get();
				if (World != nullptr && Worlds.Contains(World) && Object != nullptr && !Object->GetPackage()->HasAnyPackageFlags(PKG_NewlyCreated))
				{
					Candidates.Add({ .Handle = Elements[Index].Handle, .Row = Rows[Index], .PackageRow = PackageReferences[Index].Row, .World = World });
				}
			}
		}));

	// Determine the bounds of the visible ones once for all viewports.
	for (FCandidate& Candidate : Candidates)
	{
		const FVisibleInEditorColumn* Visibility = DataStorage->GetColumn<FVisibleInEditorColumn>(Candidate.Row);
		if (Visibility != nullptr && !Visibility->bIsVisibleInEditor)
		{
			continue;
		}

		FBoxSphereBounds Bounds;
		if (TTypedElement<ITypedElementWorldInterface> WorldElement = Registry->GetElement<ITypedElementWorldInterface>(Candidate.Handle); WorldElement && WorldElement.GetBounds(Bounds))
		{
			Candidate.Bounds = Bounds.GetBox();
		}
	}

	// Gather the packages of those near to the camera and in view of a viewport.
	TSet<RowHandle> PackageRowsInView;
	for (FLevelEditorViewportClient* ViewportClient : ViewportClients)
	{
		FSceneViewFamilyContext ViewFamily(FSceneViewFamily::ConstructionValues(ViewportClient->Viewport, ViewportClient->GetScene(), ViewportClient->EngineShowFlags));
		const FSceneView* View = ViewportClient->CalcSceneView(&ViewFamily);
		const FVector ViewOrigin = View->ViewMatrices.GetViewOrigin();
		const UWorld* World = ViewportClient->GetWorld();

		for (const FCandidate& Candidate : Candidates)
		{
			if (Candidate.World != World || !Candidate.Bounds.IsValid)
			{
				continue;
			}

			if (Candidate.Bounds.ComputeSquaredDistanceToPoint(ViewOrigin) > RequestDistanceSquared)
			{
				continue;
			}

			if (!View->ViewFrustum.IntersectBox(Candidate.Bounds.GetCenter(), Candidate.Bounds.GetExtent()))
			{
				continue;
			}

			PackageRowsInView.Add(Candidate.PackageRow);
		}
	}

	TArray<FString> FilesInView;
	for (const RowHandle PackageRow : PackageRowsInView)
	{
		if (const FTypedElementPackageFilePathOnDiskColumn* FilePath = DataStorage->GetColumn<FTypedElementPackageFilePathOnDiskColumn>(PackageRow))
		{
			FilesInView.Add(FilePath->FilePathOnDisk);
		}
	}

	if (FilesInView.IsEmpty())
	{
		return;
	}

	// Request their current state from the cache.
	TArray<FSourceControlStateRef> States;
	SourceControlProvider.GetState(FilesInView, States, EStateCacheUsage::Use);

	const int32 MaxFilesPerRequest = FMath::Max(1, ISourceControlModule::Get().GetSourceControlFileStatusMonitor().GetMaxFilePerRequestPolicy());

	// Gather all files whose state is unknown.
	TArray<FString> UnknownFiles;
	for (const FSourceControlStateRef& State : States)
	{
		if (State->IsUnknown() && !PendingFiles.Contains(State->GetFilename()))
		{
			// Cap the number of files in a single source control operation.
			if (UnknownFiles.Num() == MaxFilesPerRequest)
			{
				// The next scan requests the rest.
				bScanRequired = true;
				break;
			}
			UnknownFiles.Add(State->GetFilename());
		}
	}

	if (UnknownFiles.IsEmpty())
	{
		return;
	}

	// Request their status to be updated.
	UE_LOGF(LogSourceControl, Verbose, "Requesting the status of %d file(s) in view of the level viewports.", UnknownFiles.Num());

	PendingFiles.Append(UnknownFiles);

	SourceControlProvider.Execute(ISourceControlOperation::Create<FUpdateStatus>(), UnknownFiles, EConcurrency::Asynchronous,
		FSourceControlOperationComplete::CreateSPLambda(AsShared(),
			[this, UnknownFiles](const FSourceControlOperationRef& Operation, ECommandResult::Type Result)
			{
				for (const FString& File : UnknownFiles)
				{
					PendingFiles.Remove(File);
				}
			})
	);
}
