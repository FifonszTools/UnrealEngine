// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Components/ComponentInterfaces.h"
#include "Math/MathFwd.h"
#include "Misc/Iteration.h"
#include "Templates/Function.h"

/**
 * Describes an object that can host a mesh deformer,
 * beyond what IPrimitiveComponent and ISkinnedMeshComponent already answer (scene, transform, mesh object, LOD).
 * A host is any UObject that the component interface registry resolves, so hosts do not have to be actor components.
 * Resolve it with TComponentInterfaceProvider<IMeshDeformerHost>::Provides(HostObject).
 */
class IMeshDeformerHost : public TComponentInterfaceBase<IMeshDeformerHost>
{
public:
	/**
	 * Calls InFunction for each object that may satisfy a non-primary deformer binding of InHost, until it returns Break.
	 * One implementation can serve every host of a class, which is why the host is passed in.
	 */
	virtual void ForEachBindingCandidate(UObject* InHost, TFunctionRef<EIteration(UObject*)> InFunction) const = 0;

	/**
	 * Tells InHost that a deformer changed the data it renders with this frame, so the host sends its dynamic render data again.
	 * Not pure so existing hosts compile. The default does nothing, for hosts that send their dynamic data every frame.
	 */
	virtual void MarkRenderDynamicDataDirty(UObject* InHost) const
	{
	}

	/**
	 * Gets the world transform of InObject when IPrimitiveComponent does not describe it (a scene component that is not a primitive),
	 * so deformers can read the transform of any bound object. Not pure so existing hosts compile. The default reports no transform.
	 * It is resolved on the bound object, so a class that can be bound without IPrimitiveComponent must register an IMeshDeformerHost too.
	 */
	virtual bool GetWorldTransform(const UObject* InObject, FTransform& OutTransform) const
	{
		return false;
	}

	/**
	 * Whether InHost runs a mesh deformer at this LOD, so deformer data can be prepared only for those LODs.
	 * Not pure so existing hosts compile. The default answers true, which prepares the data for every LOD.
	 */
	virtual bool HasMeshDeformer(const UObject* InHost, int32 LODIndex) const
	{
		return true;
	}
};
