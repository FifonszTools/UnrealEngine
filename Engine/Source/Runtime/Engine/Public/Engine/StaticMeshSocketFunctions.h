// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreTypes.h"
#include "Math/Matrix.h"
#include "Math/Transform.h"

class AActor;
class UStaticMeshComponent;
class UStaticMeshSocket;

/** The functions that place a UStaticMeshSocket on a component that renders its mesh. */
struct FStaticMeshSocketFunctions
{
	/** Returns the world matrix of the socket on the component: the socket's relative transform, scale included, followed by the component's. */
	static ENGINE_API FMatrix GetSocketMatrix(const UStaticMeshSocket& Socket, const UStaticMeshComponent& MeshComp);

	/** Returns the world transform of the socket on the component: the socket's relative transform followed by the component's. */
	static ENGINE_API FTransform GetSocketTransform(const UStaticMeshSocket& Socket, const UStaticMeshComponent& MeshComp);

	/**
	 * Moves the actor to the socket on the component and attaches its root component there, snapping to the socket but
	 * keeping its own scale. Returns false, and does nothing, when the actor owns the component or has no root component.
	 */
	static ENGINE_API bool AttachActor(const UStaticMeshSocket& Socket, AActor& Actor, UStaticMeshComponent& MeshComp);
};
