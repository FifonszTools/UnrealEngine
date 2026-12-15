// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Engine/StaticMeshSocketFunctions.h"

#include "Components/StaticMeshComponent.h"
#include "Engine/StaticMeshSocket.h"
#include "GameFramework/Actor.h"
#include "Math/ScaleRotationTranslationMatrix.h"

FMatrix FStaticMeshSocketFunctions::GetSocketMatrix(const UStaticMeshSocket& Socket, const UStaticMeshComponent& MeshComp)
{
	return FScaleRotationTranslationMatrix(Socket.RelativeScale, Socket.RelativeRotation, Socket.RelativeLocation) * MeshComp.GetComponentTransform().ToMatrixWithScale();
}

FTransform FStaticMeshSocketFunctions::GetSocketTransform(const UStaticMeshSocket& Socket, const UStaticMeshComponent& MeshComp)
{
	return FTransform(Socket.RelativeRotation, Socket.RelativeLocation, Socket.RelativeScale) * MeshComp.GetComponentTransform();
}

bool FStaticMeshSocketFunctions::AttachActor(const UStaticMeshSocket& Socket, AActor& Actor, UStaticMeshComponent& MeshComp)
{
	// Don't support attaching to own socket
	if (&Actor == MeshComp.GetOwner() || !Actor.GetRootComponent())
	{
		return false;
	}

	const FMatrix SocketTM = GetSocketMatrix(Socket, MeshComp);
	Actor.Modify();

	Actor.SetActorLocation(SocketTM.GetOrigin(), false);
	Actor.SetActorRotation(SocketTM.Rotator());
	Actor.GetRootComponent()->AttachToComponent(&MeshComp, FAttachmentTransformRules::SnapToTargetNotIncludingScale, Socket.SocketName);

#if WITH_EDITOR
	if (GIsEditor)
	{
		Actor.PreEditChange(nullptr);
		Actor.PostEditChange();
	}
#endif // WITH_EDITOR

	return true;
}
