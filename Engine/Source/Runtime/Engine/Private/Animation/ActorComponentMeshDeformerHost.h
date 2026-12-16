// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Animation/MeshDeformerHost.h"

namespace UE::MeshDeformer::Private
{
	// Deformer host for actor components: binding candidates are the components of the owning actor.
	class FActorComponentMeshDeformerHost : public IMeshDeformerHost
	{
	public:
		virtual void ForEachBindingCandidate(UObject* InHost, TFunctionRef<EIteration(UObject*)> InFunction) const override;
		virtual void MarkRenderDynamicDataDirty(UObject* InHost) const override;
		virtual bool GetWorldTransform(const UObject* InObject, FTransform& OutTransform) const override;
		virtual bool HasMeshDeformer(const UObject* InHost, int32 LODIndex) const override;

		// Stateless, so every actor component shares this instance.
		static FActorComponentMeshDeformerHost& Get();
	};
}
