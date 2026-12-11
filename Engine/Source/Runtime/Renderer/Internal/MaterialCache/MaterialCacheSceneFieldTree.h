// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Map.h"
#include "WorldSizeDefines.h"
#include "Math/Box.h"
#include "Math/GenericOctree.h"
#include "Misc/Guid.h"
#include "Templates/SharedPointer.h"

struct FMaterialCacheFieldData;

struct FMaterialCacheSceneFieldElement
{
	TSharedPtr<const FMaterialCacheFieldData> Field;
	FGuid Guid;
	FBoxSphereBounds Bounds = FBoxSphereBounds(ForceInit);
};

class FMaterialCacheSceneFieldOctree;

struct FMaterialCacheSceneFieldOctreeSemantics
{
	enum { MaxElementsPerLeaf = 16 };
	enum { MinInclusiveElementsPerNode = 7 };
	enum { MaxNodeDepth = 12 };

	typedef TInlineAllocator<MaxElementsPerLeaf> ElementAllocator;
	typedef FMaterialCacheSceneFieldOctree FOctree;

	FORCEINLINE static FBoxCenterAndExtent GetBoundingBox(const FMaterialCacheSceneFieldElement& Element)
	{
		return FBoxCenterAndExtent(Element.Bounds);
	}

	FORCEINLINE static bool AreElementsEqual(const FMaterialCacheSceneFieldElement& A, const FMaterialCacheSceneFieldElement& B)
	{
		return A.Guid == B.Guid;
	}

	static void SetElementId(FOctree& Octree, const FMaterialCacheSceneFieldElement& Element, FOctreeElementId2 Id);
};

class FMaterialCacheSceneFieldOctree : public TOctree2<FMaterialCacheSceneFieldElement, FMaterialCacheSceneFieldOctreeSemantics>
{
public:
	FMaterialCacheSceneFieldOctree() : TOctree2(FVector::ZeroVector, HALF_WORLD_MAX)
	{
	}

	TMap<FGuid, FOctreeElementId2> ElementIds;
};

class FMaterialCacheSceneFieldTree
{
public:
	void Register(const TSharedPtr<const FMaterialCacheFieldData>& Field);
	void Unregister(const TSharedPtr<const FMaterialCacheFieldData>& Field);
	TSharedPtr<const FMaterialCacheFieldData> FindBestField(const FBoxSphereBounds& Bounds) const;
	
	SIZE_T GetAllocatedSize() const
	{
		return Octree.GetSizeBytes() + Octree.ElementIds.GetAllocatedSize();
	}

private:
	FMaterialCacheSceneFieldOctree Octree;
};
