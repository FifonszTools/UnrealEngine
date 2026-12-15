// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Engine/StaticMesh.h"
#include "Engine/StaticMeshSourceData.h"

#include "StaticMeshEditorData.generated.h"

class UAssetImportData;
class UThumbnailInfo;

#if WITH_EDITORONLY_DATA

/**
 * The editor-only data of a static mesh: the source models it is built from, and where it was imported from and how its
 * thumbnail is drawn. Keeping them in an Engine partial keeps their types (FStaticMeshSourceModel, UAssetImportData,
 * UThumbnailInfo) out of UStaticMesh's own declaration.
 *
 * The members are read and written through UStaticMesh's accessors, which wait for the async build to release the source models.
 * They are tagged properties of UStaticMesh, so saved meshes load them by name. Partial properties come after the class's own properties
 * in its property list, so [CookedPropertyOrder] in FortniteGame's DefaultEngine.ini keeps their unversioned order in saves that keep
 * editor data.
 *
 * Serialize writes the bulk data of the source models. UStaticMesh::Serialize forwards to it through UE::CoreUObject::Partials::Serialize
 * after the extension's data, lighting guid and sockets that UStaticMesh::SerializeAssetMembers writes. Partials serialize in order of their
 * names, so this must stay the only partial of UStaticMesh that declares Serialize: another one would move the bytes.
 * Editor.Meshes.StaticMesh.EngineDataSerialize pins the bytes, so it fails when these move or another partial writes into the stream.
 *
 * CreateDefaultSubobjects creates the bulk data of the hi-res source model as the "HiResMeshDescription" default subobject of the mesh,
 * which saved meshes bind their export to by that name. DeclareConstructClasses declares its class for UStaticMesh.
 */
UPARTIAL(UStaticMesh)
struct FStaticMeshEditorData
{
	GENERATED_BODY()

	void CreateDefaultSubobjects(const FObjectInitializer& ObjectInitializer);
	static void DeclareConstructClasses(TArray<FTopLevelAssetPath>& OutConstructClasses, const UClass* SpecificSubclass);
	void Serialize(FArchive& Ar);

	/** Importing data and options used for this mesh */
	UPROPERTY(EditAnywhere, Instanced, Category=ImportSettings)
	TObjectPtr<UAssetImportData> AssetImportData;

	/** Information for thumbnail rendering */
	UPROPERTY(VisibleAnywhere, Instanced, AdvancedDisplay, Category=StaticMesh)
	TObjectPtr<UThumbnailInfo> ThumbnailInfo;

private:
	friend class UStaticMesh;

	/** Imported raw mesh bulk data. */
	UPROPERTY(Setter = None, Getter = None)
	TArray<FStaticMeshSourceModel> SourceModels;

	/** Optional hi-res source data */
	UPROPERTY(Setter = None, Getter = None)
	FStaticMeshSourceModel HiResSourceModel;
};

#endif // WITH_EDITORONLY_DATA
