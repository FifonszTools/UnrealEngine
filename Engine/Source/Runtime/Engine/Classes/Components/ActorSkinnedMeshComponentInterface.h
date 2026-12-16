// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once 

#include "Components/ComponentInterfaces.h"

class FActorSkinnedMeshComponentInterface : public ISkinnedMeshComponent
{
public:
#if WITH_EDITOR
	virtual void PostAssetCompilation() override;
	virtual void PostSkeletalHierarchyChange() override;
#endif
	virtual USkinnedAsset* GetSkinnedAsset() const override;
	virtual FSkeletalMeshObject* GetMeshObject() const override;
	virtual int32 GetPredictedLODLevel() const override;
	virtual int32 GetRenderLODIndex() const override;
	virtual const UE::Anim::FMeshAttributeContainer* GetCustomAttributes() const override;
	virtual const FSkinWeightVertexBuffer* GetSkinWeightBuffer(int32 LODIndex) const override;
	virtual TConstArrayView<FTransform> GetPoseComponentSpaceTransforms(const FReferenceSkeleton& InRefSkeleton, TArray<FTransform>& OutScratchTransforms) const override;
	virtual IPrimitiveComponent* GetPrimitiveComponentInterface() override;
};
