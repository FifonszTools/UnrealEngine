// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "IMeshReduction.h"

#include "IMeshReductionManagerModule.h"
#include "Modules/ModuleManager.h"

IMeshReduction* UE::MeshBuild::FindStaticMeshReduction()
{
	// LoadModulePtr rather than GetModulePtr: the module is loaded on first use, as LoadModuleChecked did before
	IMeshReductionManagerModule* Module = FModuleManager::LoadModulePtr<IMeshReductionManagerModule>(TEXT("MeshReductionInterface"));

	// Only a program without the module has no reduction. One that has it but fails to load it asserts, as before, rather
	// than building static meshes, and their derived data keys, as if reduction were inactive.
	checkf(Module || !FModuleManager::Get().ModuleExists(TEXT("MeshReductionInterface")), TEXT("The MeshReductionInterface module exists but failed to load."));
	return Module ? Module->GetStaticMeshReductionInterface() : nullptr;
}
