// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "StaticMeshEngineData.h"

#include "AI/Navigation/NavCollisionBase.h"
#include "Engine/CollisionProfile.h"
#include "PhysicsEngine/BodySetup.h"
#include "RenderAssetsLogs.h"
#include "Serialization/Archive.h"
#include "StripDataFlags.h"
#include "UObject/DebugSerializationFlags.h"
#include "UObject/EditorObjectVersion.h"
#include "UObject/FrameworkObjectVersion.h"
#include "UObject/ObjectVersion.h"
#include "UObject/Package.h"
#include "UObject/RenderingObjectVersion.h"
#include "UObject/UE5MainStreamObjectVersion.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(StaticMeshEngineData)

void FStaticMeshEngineData::Serialize(FArchive& Ar)
{
	UStaticMesh& Mesh = GetOwner();
#if WITH_EDITORONLY_DATA
	// The owner reads or writes its strip flags before it forwards here. Taking them tells the owner that this ran. Only UStaticMesh::Serialize
	// may call this: without the flags the editor-only part of the stream can't be read or written, and skipping it would corrupt the stream.
	check(Mesh.SerializeStripFlags);
	const FStripDataFlags& StripFlags = *Mesh.SerializeStripFlags;
	Mesh.SerializeStripFlags = nullptr;
#endif

	UBodySetup* LocalBodySetup = Mesh.GetBodySetup();
	Ar << LocalBodySetup;
	Mesh.SetBodySetup(LocalBodySetup);

	if (Ar.UEVer() >= VER_UE4_STATIC_MESH_STORE_NAV_COLLISION)
	{
		UNavCollisionBase* LocalNavCollision = Mesh.GetNavCollision();
		Ar << LocalNavCollision;
		Mesh.SetNavCollision(LocalNavCollision);

#if WITH_EDITOR
		if ((Mesh.GetBodySetup() != nullptr) &&
			Mesh.bHasNavigationData &&
			(Mesh.GetNavCollision() == nullptr))
		{
			if (Ar.IsPersistent() && Ar.IsLoading() && (Ar.GetDebugSerializationFlags() & DSF_EnableCookerWarnings))
			{
				UE_LOGF(LogStaticMesh, Warning, "Serialized NavCollision but it was null (%ls) NavCollision will be created dynamicaly at cook time.  Please resave package %ls.", *Mesh.GetName(), *Mesh.GetOutermost()->GetPathName());
			}
		}
#endif
	}
#if WITH_EDITOR
	else if (Mesh.bHasNavigationData && Mesh.GetBodySetup() && (Ar.GetDebugSerializationFlags() & DSF_EnableCookerWarnings))
	{
		UE_LOGF(LogStaticMesh, Warning, "This StaticMeshes (%ls) NavCollision will be created dynamicaly at cook time.  Please resave %ls.", *Mesh.GetName(), *Mesh.GetOutermost()->GetPathName())
	}
#endif

	if(Ar.IsLoading() && Ar.CustomVer(FFrameworkObjectVersion::GUID) < FFrameworkObjectVersion::UseBodySetupCollisionProfile && Mesh.GetBodySetup())
	{
		Mesh.GetBodySetup()->DefaultInstance.SetCollisionProfileName(UCollisionProfile::BlockAll_ProfileName);
	}

#if WITH_EDITORONLY_DATA
	if( !StripFlags.IsEditorDataStripped() && Ar.IsLoading() )
	{
		if ( Ar.UEVer() < VER_UE4_DEPRECATED_STATIC_MESH_THUMBNAIL_PROPERTIES_REMOVED )
		{
			FRotator DummyThumbnailAngle;
			float DummyThumbnailDistance;
			Ar << DummyThumbnailAngle;
			Ar << DummyThumbnailDistance;
		}

		if (Ar.CustomVer(FRenderingObjectVersion::GUID) < FRenderingObjectVersion::DeprecatedHighResSourceMesh)
		{
			FString Deprecated_HighResSourceMeshName;
			uint32 Deprecated_HighResSourceMeshCRC;

			Ar << Deprecated_HighResSourceMeshName;
			Ar << Deprecated_HighResSourceMeshCRC;
		}
	}
#endif // #if WITH_EDITORONLY_DATA

	if( Ar.IsCountingMemory() )
	{
		// Include collision as part of memory used
		if (Mesh.GetBodySetup())
		{
			Mesh.GetBodySetup()->Serialize( Ar );
		}

		if ( Mesh.GetNavCollision() )
		{
			Mesh.GetNavCollision()->Serialize( Ar );
		}

		//TODO: Count these members when calculating memory used
		//Ar << ReleaseResourcesFence;
	}

	FGuid LocalLightingGuid = Mesh.GetLightingGuid();
	Ar << LocalLightingGuid;
	Mesh.SetLightingGuid(LocalLightingGuid);
	Ar << Mesh.Sockets;

#if WITH_EDITOR
	if (!StripFlags.IsEditorDataStripped())
	{
		const bool bIsSavingPackage = Ar.GetSavePackageData() != nullptr && !Ar.IsCooking();
		for (int32 i = 0; i < Mesh.GetNumSourceModels(); ++i)
		{
			FStaticMeshSourceModel& SrcModel = Mesh.GetSourceModel(i);

			// A null or garbage bulk data object is not exported, so the mesh would be saved without its mesh description and fail to
			// build when it is next loaded. Catch it here, in the session that produced the bad state.
			ensureMsgf(!bIsSavingPackage || IsValid(SrcModel.StaticMeshDescriptionBulkData),
				TEXT("Saving %s with invalid mesh description bulk data for LOD %d"), *Mesh.GetPathName(), i);

			SrcModel.SerializeBulkData(Ar, &Mesh);

			// Automatically detect assets saved before CL 16135278 which changed F16 to RTNE
			//	set them to bUseBackwardsCompatibleF16TruncUVs
			if ( Ar.IsLoading() && Ar.CustomVer(FUE5MainStreamObjectVersion::GUID) < FUE5MainStreamObjectVersion::DirLightsAreAtmosphereLightsByDefault)
			{
				SrcModel.BuildSettings.bUseBackwardsCompatibleF16TruncUVs = true;
			}
		}

		if (Ar.CustomVer(FEditorObjectVersion::GUID) < FEditorObjectVersion::UPropertryForMeshSection)
		{
			Mesh.GetSectionInfoMap().Serialize(Ar);
		}

		// Need to set a flag rather than do conversion in place as RenderData is not
		// created until postload and it is needed for bounding information
		Mesh.SetRequiresLODDistanceConversion(Ar.UEVer() < VER_UE4_STATIC_MESH_SCREEN_SIZE_LODS);
		Mesh.SetRequiresLODScreenSizeConversion(Ar.CustomVer(FFrameworkObjectVersion::GUID) < FFrameworkObjectVersion::LODsUseResolutionIndependentScreenSize);
	}
#endif // #if WITH_EDITOR
}
