// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/ArrayView.h"
#include "Containers/Map.h"
#include "Containers/Set.h"
#include "Containers/Ticker.h"
#include "Containers/UnrealString.h"
#include "DataStorage/QueryHandle.h"
#include "Delegates/IDelegateInstance.h"
#include "Math/IntPoint.h"
#include "Math/Rotator.h"
#include "Math/Vector.h"
#include "Templates/SharedPointer.h"
#include "UObject/WeakObjectPtr.h"

class FLevelEditorViewportClient;
class UWorld;

// Requests the revision control status of actors and entities in view of the level viewports whose status isn't known yet,
// so the viewport can highlight them. Re-checks whenever a viewport camera changes.
class FSourceControlViewportStatusRequests : public TSharedFromThis<FSourceControlViewportStatusRequests, ESPMode::ThreadSafe>
{
public:
	FSourceControlViewportStatusRequests();
	~FSourceControlViewportStatusRequests();

public:
	void Init();
	void SetEnabled(bool bInEnabled);

private:
	// Scans the visible level viewports once a scan is required, at most every scan interval.
	bool Tick(float DeltaTime);

	// Requests the status of the actors and entities in view of the given viewports whose status isn't known yet.
	void Scan(TConstArrayView<FLevelEditorViewportClient*> ViewportClients);

private:
	struct FCameraState
	{
		/* The world shown in the viewport */
		TWeakObjectPtr<UWorld> World;

		/* The camera location */
		FVector Location = FVector::ZeroVector;

		/* The camera rotation */
		FRotator Rotation = FRotator::ZeroRotator;

		/* The viewport size in pixels */
		FIntPoint Size = FIntPoint::ZeroValue;

		/* The horizontal field of view in degrees */
		float FOV = 0.0f;

		bool operator==(const FCameraState& Other) const
		{
			return World == Other.World && Location == Other.Location && Rotation == Other.Rotation && Size == Other.Size && FOV == Other.FOV;
		}
	};

private:
	/* The ticker handle */
	FTSTicker::FDelegateHandle TickHandle;

	/* The revision control provider changed handle */
	FDelegateHandle ProviderChangedHandle;

	/* The camera of each visible level viewport as of the previous tick; only used as a key, never dereferenced */
	TMap<const FLevelEditorViewportClient*, FCameraState> CameraStates;

	/* The query for the actors and entities that own an external package */
	UE::Editor::DataStorage::QueryHandle ObjectsQuery = UE::Editor::DataStorage::InvalidQueryHandle;

	/* The files with a status request in flight */
	TSet<FString> PendingFiles;

	/* The time of the previous scan */
	double LastScanTime = 0.0;

	/* Whether a camera changed, or files in view were left out of the request, since the previous scan */
	bool bScanRequired = false;

	/* The enabled state of the status requests */
	bool bEnabled = false;
};
