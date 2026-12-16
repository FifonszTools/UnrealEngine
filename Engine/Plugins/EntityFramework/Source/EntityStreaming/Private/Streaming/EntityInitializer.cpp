// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Streaming/EntityInitializer.h"
#include "Streaming/EntityStreamingCellInstance.h"
#include "Engine/NetConnection.h"
#include "Engine/World.h"
#include "GameFramework/PlayerController.h"
#include "UObject/LinkerInstancingContext.h"

IEntityInitializer::IEntityInitializer(const FParams& InParams)
	: Params(InParams)
{
	check(Params.World);
	if ((Params.World->GetNetMode() == NM_Client) && (Params.Mode == EMode::Uninitialize))
	{
		UpdateServerVisibility();
	}
}

IEntityInitializer::~IEntityInitializer()
{
	check(Params.World);
	if ((Params.World->GetNetMode() == NM_Client) && (Params.Mode == EMode::Initialize))
	{
		UpdateServerVisibility();
	}
}

void IEntityInitializer::UpdateServerVisibility()
{
	check(Params.World);
	check(Params.World->GetNetMode() == NM_Client);	

	FName CellPackageFName = Params.InitializeCell->PackageName;

#if !WITH_EDITOR
	if (const FLinkerInstancingContext* InstancingContext = Params.InitializeCell->StreamingContext->GetInstancingContext())
	{
		CellPackageFName = InstancingContext->RemapPackage(Params.InitializeCell->PackageName);
	}
#endif // !WITH_EDITOR

	for (FConstPlayerControllerIterator ControllerIt = Params.World->GetPlayerControllerIterator(); ControllerIt; ++ControllerIt)
	{
		if (APlayerController* PlayerActor = ControllerIt->Get())
		{
			if (UNetConnection* NetConnection = PlayerActor->GetNetConnection(); NetConnection && NetConnection->GetUChildConnection() != nullptr)
			{
				continue;
			}

			const FName RemappedPackageName = PlayerActor->NetworkRemapPath(CellPackageFName, false);
			PlayerActor->ServerUpdateContainerVisibility(RemappedPackageName, Params.Mode == EMode::Initialize);
		}
	}
}