// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Animation/MeshDeformerHost.h"
#include "Components/ComponentInterfaces.h"

class UObject;

namespace Optimus
{
	// Data providers resolve these every time they build a render proxy instead of caching them:
	// a host such as a Scene Graph entity replaces its implementation object on asset change while the binding object stays the same.
	// For an actor component the registry returns the component's own GetPrimitiveComponentInterface() / GetSkinnedMeshComponentInterface(),
	// so actor hosts see the same interfaces as before.

	inline IPrimitiveComponent* GetPrimitive(UObject* InBindingObject)
	{
		return InBindingObject ? TComponentInterfaceProvider<IPrimitiveComponent>::Provides(InBindingObject) : nullptr;
	}

	inline ISkinnedMeshComponent* GetSkinnedMesh(UObject* InBindingObject)
	{
		return InBindingObject ? TComponentInterfaceProvider<ISkinnedMeshComponent>::Provides(InBindingObject) : nullptr;
	}

	// The IMeshDeformerHost the component interface registry resolves for InObject, or null when it has none (or InObject is null).
	inline IMeshDeformerHost* GetMeshDeformerHost(UObject* InObject)
	{
		return InObject ? TComponentInterfaceProvider<IMeshDeformerHost>::Provides(InObject) : nullptr;
	}
}
