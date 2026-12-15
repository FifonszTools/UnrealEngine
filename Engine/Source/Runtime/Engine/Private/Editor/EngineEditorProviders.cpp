// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Editor/IEditorWorldProvider.h"
#include "Editor/IEditorSelectionProvider.h"
#include "Editor/IEditorTransactionProvider.h"
#include "Editor/IEditorViewportProvider.h"
#include "Editor/IEditorPreviewPlatformProvider.h"
#include "Editor/IEditorAssetProvider.h"
#include "Editor/IEditorSaveProvider.h"
#include "Editor/IEditorDataLayerStateProvider.h"
#include "Editor/IEditorBlueprintCompilationProvider.h"
#include "Editor/IEditorBlueprintUtilsProvider.h"
#include "Editor/IEditorEnumUtilsProvider.h"
#include "Editor/IEditorKismetUtilsProvider.h"
#include "Editor/IEditorKismetDebugProvider.h"
#include "Editor/IEditorComponentUtilsProvider.h"
#include "Editor/IEditorObjectToolsProvider.h"
#include "Editor/IEditorLevelUtilsProvider.h"
#include "Editor/IEditorPackageToolsProvider.h"
#include "Editor/IEditorCategoryUtilsProvider.h"
#include "Editor/IEditorActorFoldersProvider.h"
#include "Editor/IEditorActorEditorContextProvider.h"
#include "Editor/IEditorAnimationEditorUtilsProvider.h"
#include "Editor/IEditorDataTableEditorUtilsProvider.h"
#include "Editor/IEditorCurveTableEditorUtilsProvider.h"
#include "Editor/IEditorDirectoriesProvider.h"
#include "Editor/IEditorConfigProvider.h"
#include "Editor/IEditorStaticLightingProvider.h"
#include "Editor/IEditorAssetFactoryProvider.h"
#include "Editor/IEditorMiscProvider.h"
#include "Editor/IEditorEngineProvider.h"
#include "Modules/ModuleManager.h"
#include "Scalability.h"

#if WITH_EDITOR

// --- Editor provider singletons (raw-pointer Set/Get globals; NOT IModularFeature) ---

namespace
{
	IEditorWorldProvider* GEditorWorldProvider = nullptr;
	IEditorSelectionProvider* GEditorSelectionProvider = nullptr;
	IEditorTransactionProvider* GEditorTransactionProvider = nullptr;
	IEditorViewportProvider* GEditorViewportProvider = nullptr;
	IEditorPreviewPlatformProvider* GEditorPreviewPlatformProvider = nullptr;
	IEditorAssetProvider* GEditorAssetProvider = nullptr;
	IEditorSaveProvider* GEditorSaveProvider = nullptr;
	IEditorDataLayerStateProvider* GEditorDataLayerStateProvider = nullptr;
	IEditorMiscProvider* GEditorMiscProvider = nullptr;
	IEditorEngineProvider* GEditorEngineProvider = nullptr;
}

namespace UE::Editor
{
	bool (*GGraphContainsSetSkeletalMeshAssetNodeFn)(UEdGraph* Graph) = nullptr;
}

// Directly-dereferenced provider globals (always non-null whenever editor code runs;
// set by self-registering statics in UnrealEdEditorProviders.cpp on UnrealEd module load).
// File-scope (NOT anonymous namespace) to match the extern ENGINE_API decl in the headers.
IEditorBlueprintCompilationProvider* GEditorBlueprintCompilationProvider = nullptr;
IEditorBlueprintUtilsProvider* GEditorBlueprintUtilsProvider = nullptr;
IEditorEnumUtilsProvider* GEditorEnumUtilsProvider = nullptr;
IEditorKismetUtilsProvider* GEditorKismetUtilsProvider = nullptr;
IEditorKismetDebugProvider* GEditorKismetDebugProvider = nullptr;
IEditorComponentUtilsProvider* GEditorComponentUtilsProvider = nullptr;
IEditorObjectToolsProvider* GEditorObjectToolsProvider = nullptr;
IEditorLevelUtilsProvider* GEditorLevelUtilsProvider = nullptr;
IEditorPackageToolsProvider* GEditorPackageToolsProvider = nullptr;
IEditorCategoryUtilsProvider* GEditorCategoryUtilsProvider = nullptr;
IEditorActorFoldersProvider* GEditorActorFoldersProvider = nullptr;
IEditorActorEditorContextProvider* GEditorActorEditorContextProvider = nullptr;
IEditorAnimationEditorUtilsProvider* GEditorAnimationEditorUtilsProvider = nullptr;
IEditorDataTableEditorUtilsProvider* GEditorDataTableEditorUtilsProvider = nullptr;
IEditorCurveTableEditorUtilsProvider* GEditorCurveTableEditorUtilsProvider = nullptr;
IEditorDirectoriesProvider* GEditorDirectoriesProvider = nullptr;
IEditorConfigProvider* GEditorConfigProvider = nullptr;
IEditorStaticLightingProvider* GEditorStaticLightingProvider = nullptr;
IEditorAssetFactoryProvider* GEditorAssetFactoryProvider = nullptr;

void SetEditorWorldProvider(IEditorWorldProvider* InProvider) { GEditorWorldProvider = InProvider; }
IEditorWorldProvider* GetEditorWorldProvider() { return GEditorWorldProvider; }

void SetEditorSelectionProvider(IEditorSelectionProvider* InProvider) { GEditorSelectionProvider = InProvider; }
IEditorSelectionProvider* GetEditorSelectionProvider() { return GEditorSelectionProvider; }

void SetEditorTransactionProvider(IEditorTransactionProvider* InProvider) { GEditorTransactionProvider = InProvider; }
IEditorTransactionProvider* GetEditorTransactionProvider() { return GEditorTransactionProvider; }

void SetEditorViewportProvider(IEditorViewportProvider* InProvider) { GEditorViewportProvider = InProvider; }
IEditorViewportProvider* GetEditorViewportProvider() { return GEditorViewportProvider; }

void SetEditorPreviewPlatformProvider(IEditorPreviewPlatformProvider* InProvider)
{
	GEditorPreviewPlatformProvider = InProvider;
	Scalability::IsPreviewPlatformActive = [] { return GEditorPreviewPlatformProvider && GEditorPreviewPlatformProvider->IsPreviewPlatformActive(); };
}
IEditorPreviewPlatformProvider* GetEditorPreviewPlatformProvider() { return GEditorPreviewPlatformProvider; }

void SetEditorAssetProvider(IEditorAssetProvider* InProvider) { GEditorAssetProvider = InProvider; }
IEditorAssetProvider* GetEditorAssetProvider() { return GEditorAssetProvider; }

void SetEditorSaveProvider(IEditorSaveProvider* InProvider) { GEditorSaveProvider = InProvider; }
IEditorSaveProvider* GetEditorSaveProvider() { return GEditorSaveProvider; }

void SetEditorDataLayerStateProvider(IEditorDataLayerStateProvider* InProvider) { GEditorDataLayerStateProvider = InProvider; }

IEditorDataLayerStateProvider* GetEditorDataLayerStateProvider()
{
	if (!GEditorDataLayerStateProvider && GIsEditor)
	{
		// Registers the provider synchronously in FDataLayerEditorModule::StartupModule; the module is not
		// guaranteed to be resident otherwise (callers used to hard-link it). Null after module shutdown.
		FModuleManager::Get().LoadModule(TEXT("DataLayerEditor"));
	}
	return GEditorDataLayerStateProvider;
}

void SetEditorMiscProvider(IEditorMiscProvider* InProvider) { GEditorMiscProvider = InProvider; }
IEditorMiscProvider* GetEditorMiscProvider() { return GEditorMiscProvider; }

void SetEditorEngineProvider(IEditorEngineProvider* InProvider) { GEditorEngineProvider = InProvider; }
IEditorEngineProvider* GetEditorEngineProvider() { return GEditorEngineProvider; }

#endif // WITH_EDITOR
