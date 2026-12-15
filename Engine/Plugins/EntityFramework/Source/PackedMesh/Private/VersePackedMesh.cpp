// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "VersePackedMesh.h"

#include "Engine/AssetManager.h"
#include "PackedMesh.h"
#include "PackedMeshLog.h"
#include "Misc/CString.h"
#include "Misc/OutputDevice.h"
#include "Misc/Parse.h"
#include "Serialization/Archive.h"
#include "Serialization/ArchiveUObjectFromStructuredArchive.h"
#include "UObject/ObjectPtr.h"
#include "UObject/Package.h"
#include "UObject/SoftObjectPath.h"
#include "UObject/UObjectGlobals.h"
#include "Assets.packed_mesh.gen.ipp"

namespace verse
{
	PACKED_MESH_IMPL()

	packed_mesh::packed_mesh()
	{
		// Unlike mesh, there is no sensible default packed mesh; producers always set a path.
		InitializeDefaultAssetPath(FString());
	}

	UClass* packed_mesh::GetAssetStaticClass() const
	{
		return UPackedMesh::StaticClass();
	}

	void packed_mesh::SetInlinedPackedMesh(UPackedMesh* InPackedMesh)
	{
		checkf(InPackedMesh == nullptr, TEXT("packed_mesh::SetInlinedPackedMesh: inlined packed meshes are not supported ('%s'); store UPackedMesh in its own UPackage and use SetAssetPath"), *GetPathName());
		InlinedPackedMesh = InPackedMesh;
		// SetAssetPath only runs when there's a path to drop, since it dirty-marks the path and runs PostSetAssetPath even
		// when the path is unchanged.
		if (!GetSoftObjectPath().IsNull())
		{
			SetAssetPath(FString());
		}
		// The cached object may be missing or stale (SetAssetPath only drops one the wrapper no longer resolves to, and doesn't
		// run without a path), and the inlined packed mesh is known, so cache it now.
		Object = InPackedMesh;
	}

	TSharedPtr<FStreamableHandle> packed_mesh::AsyncLoad(FStreamableDelegate DelegateToCall)
	{
		if (InlinedPackedMesh != nullptr)
		{
			UE_LOGF(LogPackedMesh, Error, "packed_mesh::AsyncLoad: inlined packed meshes are no longer supported ('%ls'); clearing inlined reference.", *GetPathName());
			ensureMsgf(false, TEXT("packed_mesh::AsyncLoad: inlined packed meshes are no longer supported ('%s')"), *GetPathName());
			InlinedPackedMesh = nullptr;
		}
		WarnIfArchetypeHoldsInlinedPackedMesh();
		return Super::AsyncLoad(MoveTemp(DelegateToCall));
	}

	void packed_mesh::WarnIfArchetypeHoldsInlinedPackedMesh()
	{
		if (bWarnedOfArchetypeInlinedPackedMesh || InlinedPackedMesh != nullptr)
		{
			return;
		}

		const packed_mesh* ArchetypeWrapper = Cast<packed_mesh>(GetArchetype());
		if (ArchetypeWrapper != nullptr && ArchetypeWrapper != this && ArchetypeWrapper->InlinedPackedMesh != nullptr)
		{
			bWarnedOfArchetypeInlinedPackedMesh = true;
			UE_LOGF(LogPackedMesh, Warning, "'%ls': its archetype holds an inlined packed mesh, which an instance created from an archetype does not carry; the wrapper has no packed mesh to load", *GetPathName());
		}
	}

	IMPLEMENT_FSTRUCTUREDARCHIVE_SERIALIZER(packed_mesh)

	void packed_mesh::Serialize(FArchive& Ar)
	{
		Super::Serialize(Ar);

		Ar << InlinedPackedMesh;
		if (InlinedPackedMesh != nullptr)
		{
			UE_LOGF(LogPackedMesh, Error, "packed_mesh::Serialize: inlined packed meshes are no longer supported ('%ls'); clearing inlined reference. Reconvert or regenerate the owning asset.", *GetPathName());
			ensureMsgf(false, TEXT("packed_mesh::Serialize: inlined packed meshes are no longer supported ('%s')"), *GetPathName());
			InlinedPackedMesh = nullptr;
		}

		if (Ar.IsLoading())
		{
			// The base synced the cached asset before InlinedPackedMesh was read, so it's synced again against the loaded state.
			SyncAssetPath(/*bReportToSnapshotConsumers*/ false);
		}
	}

	void packed_mesh::PostLoad()
	{
		Super::PostLoad();

		if (InlinedPackedMesh != nullptr)
		{
			UE_LOGF(LogPackedMesh, Error, "packed_mesh::PostLoad: inlined packed meshes are no longer supported ('%ls'); clearing inlined reference.", *GetPathName());
			ensureMsgf(false, TEXT("packed_mesh::PostLoad: inlined packed meshes are no longer supported ('%s')"), *GetPathName());
			InlinedPackedMesh = nullptr;
		}
	}

	void packed_mesh::ExportCustomProperties(FOutputDevice& Out, uint32 Indent)
	{
		Super::ExportCustomProperties(Out, Indent);

		// A paste recreates the owning entity around both the wrapper and its packed mesh, so the reference travels relative to
		// the closest outer they share, and the import resolves it inside the pasted copy rather than in the source.
		if (InlinedPackedMesh == nullptr)
		{
			return;
		}
		int32 OuterDepth = 1;
		UObject* CommonOuter = GetOuter();
		while (CommonOuter != nullptr && !CommonOuter->IsA<UPackage>() && !InlinedPackedMesh->IsIn(CommonOuter))
		{
			CommonOuter = CommonOuter->GetOuter();
			++OuterDepth;
		}
		// Sharing nothing below the package means the packed mesh is not inlined in anything a copy of the entity carries.
		if (CommonOuter != nullptr && !CommonOuter->IsA<UPackage>())
		{
			Out.Logf(TEXT("%sCustomProperties InlinedPackedMesh OuterDepth=%d Path=%s\r\n"), FCString::Spc(Indent), OuterDepth, *InlinedPackedMesh->GetPathName(CommonOuter));
		}
	}

	void packed_mesh::ImportCustomProperties(const TCHAR* SourceText, FFeedbackContext* Warn)
	{
		Super::ImportCustomProperties(SourceText, Warn);

		if (!FParse::Command(&SourceText, TEXT("InlinedPackedMesh")))
		{
			return;
		}

		UE_LOGF(LogPackedMesh, Error, "packed_mesh::ImportCustomProperties: inlined packed meshes are no longer supported ('%ls'); ignoring legacy property.", *GetPathName());
		ensureMsgf(false, TEXT("packed_mesh::ImportCustomProperties: inlined packed meshes are no longer supported ('%s')"), *GetPathName());
	}

	void packed_mesh::AddReferencedObjects(UObject* InThis, FReferenceCollector& Collector)
	{
		Super::AddReferencedObjects(InThis, Collector);

		packed_mesh* This = static_cast<packed_mesh*>(InThis);
		Collector.AddReferencedObject(This->InlinedPackedMesh, This);
	}

	UObject* packed_mesh::Load()
	{
		if (InlinedPackedMesh != nullptr)
		{
			UE_LOGF(LogPackedMesh, Error, "packed_mesh::Load: inlined packed meshes are no longer supported ('%ls'); clearing inlined reference.", *GetPathName());
			ensureMsgf(false, TEXT("packed_mesh::Load: inlined packed meshes are no longer supported ('%s')"), *GetPathName());
			InlinedPackedMesh = nullptr;
		}

		WarnIfArchetypeHoldsInlinedPackedMesh();
		return Super::Load();
	}

	bool packed_mesh::ResolvesTo(const UObject* InObject) const
	{
		return InlinedPackedMesh != nullptr ? InObject == InlinedPackedMesh && AssetForEditor.IsNull() : Super::ResolvesTo(InObject);
	}
}
