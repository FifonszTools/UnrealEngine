// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Materials/MaterialLateRecompileQueue.h"

#if WITH_EDITOR

#include "Containers/Set.h"
#include "MaterialShared.h"
#include "Materials/MaterialInterface.h"
#include "Misc/ScopeRWLock.h"
#include "UObject/ObjectKey.h"

static FRWLock GLateShaderMaterialRecompileLock;
static TArray<FWeakObjectPtr> GLateShaderMaterialRecompileQueue;
static TSet<FObjectKey> GLateShaderMaterialsQueued;

void QueueLateShaderMaterialRecompile(const FMaterial* Material)
{
	UMaterialInterface* MaterialInterface = Material->GetMaterialInterface();
	if (!MaterialInterface)
	{
		return;
	}
	const FObjectKey MaterialKey(MaterialInterface);
	{
		FReadScopeLock ReadLock(GLateShaderMaterialRecompileLock);
		if (GLateShaderMaterialsQueued.Contains(MaterialKey))
		{
			return;
		}
	}
	FWriteScopeLock WriteLock(GLateShaderMaterialRecompileLock);
	bool bAlreadyQueued = false;
	GLateShaderMaterialsQueued.Add(MaterialKey, &bAlreadyQueued);
	if (!bAlreadyQueued)
	{
		GLateShaderMaterialRecompileQueue.Add(FWeakObjectPtr(MaterialInterface));
	}
}

void ResetLateShaderMaterialRecompiles()
{
	FWriteScopeLock WriteLock(GLateShaderMaterialRecompileLock);
	GLateShaderMaterialsQueued.Reset();
}

TArray<FWeakObjectPtr> TakeLateShaderMaterialRecompiles()
{
	TArray<FWeakObjectPtr> Queue;
	{
		FWriteScopeLock WriteLock(GLateShaderMaterialRecompileLock);
		Swap(Queue, GLateShaderMaterialRecompileQueue);
	}
	return Queue;
}

#endif // WITH_EDITOR
