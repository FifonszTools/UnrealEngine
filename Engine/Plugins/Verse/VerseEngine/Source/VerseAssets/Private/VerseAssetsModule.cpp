// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "VerseAssetsModule.h"
#include "Assets/VerseAssetsReflection.h"
#include "Assets/VerseAssetReflectionDDC.h"
#include "Assets/VerseParticleReflectionUtils.h"
#include "Assets/VersePropertyReflectionCache.h"
#include "Assets/AssetTypes.h"
#include "Assets/Fonts/EngineFontFamilies.h"
#include "Engine/World.h"
#include "PropertyInterface/VerseParameterizedPropertyInterface.h"
#include "Replication/VerseAssetRootReplication.h"
#include "Replication/VersePropertyInterfaceClientRegistrySubsystem.h"

#include "IVersePredictsModule.h"

FArchive& operator<<(FArchive& Ar, FPropertyInterfaceKey& Key)
{
	auto& [id] = Key; // compile time checking that id is the only member
	Ar << id;
	return Ar;
}

namespace VerseAssetsModulePrivate
{
	// The class StartupModule registers with IMaterial. ShutdownModule unregisters this pointer instead of calling
	// verse::material::StaticClass(), which dereferences the bound class after it is torn down at engine exit.
	UClass* RegisteredMaterialClass = nullptr;
}

void FVerseAssetsModule::StartupModule()
{
	UE_LOGF(LogVerseAssets, Verbose, "VerseAssets: StartupModule");

	VerseAssetsModulePrivate::RegisteredMaterialClass = verse::material::StaticClass();
	IMaterial::RegisterImplementer(VerseAssetsModulePrivate::RegisteredMaterialClass, [](UObject* Object) -> IMaterial*
	{
		return static_cast<verse::material*>(Object);
	});

	UE::VerseAssets::Private::FVerseAssetRootReplication::RegisterFactoryExtension();

	VersePredicts().WithManagedObjectHandler(
		TEXT("VerseAssets:UVerseAssetPtr"),
		[](FVersePredictsManagedObjectHandler& Handler)
		{
			// Only a wrapper with a path is claimed, as before: an unset one sends no managed ID, so its client shell keeps the class
			// default path. That holds for any path cleared before the first claim, by a setter or a direct write alike.
			Handler.ServerClaimObject = [](UObject* Obj)
			{
				auto* AssetPtr = Cast<UVerseAssetPtr>(Obj);
				return AssetPtr && !AssetPtr->GetSoftObjectPath().IsNull();
			};

			Handler.ServerGetObjectID = [](UObject* Obj, FVersePredictsManagedObjectServer& Info)
			{
				auto* AssetPtr = Cast<UVerseAssetPtr>(Obj);
				check(AssetPtr);
				// Not expected: the depot check()ed it, and a path is set when the claim is made. If one was cleared since, the ensure
				// flags that caller and an empty ID is sent, which clears the client's path, rather than crashing the server.
				ensure(!AssetPtr->GetSoftObjectPath().IsNull());
				FString ID = AssetPtr->GetSoftObjectPath().ToString();
				Info.ManagedID << ID;
			};

			Handler.ClientSetObjectID = [](UObject* Obj, FVersePredictsManagedObjectClient& Info)
			{
				UVerseAssetPtr* AssetPtr = Cast<UVerseAssetPtr>(Obj);
				PREDICTS_DIE_UNLESS(AssetPtr, "VerseAssets predicts handler received unexpected object %s", *GetNameSafe(Obj));
				FString AssetID;
				Info.ManagedID << AssetID;
				AssetPtr->SetAssetPath(AssetID);
			};
		});

	// Without this handler, the client predicts runtime represents a replicated property
	// interface as a new unbound shell object, and predicted writes do not reach the UI. The
	// handler resolves the server object to this client's replication copy instead.
	VersePredicts().WithManagedObjectHandler(
		TEXT("VerseAssets:parameterized_property_interface"),
		[](FVersePredictsManagedObjectHandler& Handler)
		{
			// Claim authoritative property interfaces only. On a listen server, authoritative
			// objects and client copies can share one process.
			Handler.ServerClaimObject = [](UObject* Obj)
			{
				auto* PropertyInterface = Cast<verse::parameterized_property_interface>(Obj);
				return PropertyInterface && !PropertyInterface->IsClientReplicationCopy();
			};

			Handler.ServerGetObjectID = [](UObject* Obj, FVersePredictsManagedObjectServer& Info)
			{
				auto* PropertyInterface = CastChecked<verse::parameterized_property_interface>(Obj);
				FPropertyInterfaceKey AuthoritativeKey = PropertyInterface->GetOrCreateAuthoritativeKey();
				Info.ManagedID << AuthoritativeKey;
			};

			Handler.ServerGetIrisRelevancyInfo = [](UObject* Obj) -> FIrisRelevancyInfo
			{
				auto* PropertyInterface = CastChecked<verse::parameterized_property_interface>(Obj);
				return { PropertyInterface->HasAnyReplicationCopies()
					? FIrisRelevancyInfo::EStatus::AlwaysRelevant
					: FIrisRelevancyInfo::EStatus::Pending };
			};

			Handler.ClientFindObjectWithID = [](FVersePredictsManagedObjectClient& Info) -> UObject*
			{
				FPropertyInterfaceKey AuthoritativeKey;
				Info.ManagedID << AuthoritativeKey;
				if (!AuthoritativeKey.IsValid() || !Info.WorldContext)
				{
					return nullptr;
				}
				UWorld* World = Info.WorldContext->GetWorld();
				if (World == nullptr)
				{
					return nullptr;
				}
				if (UVersePropertyInterfaceClientRegistrySubsystem* Registry = World->GetSubsystem<UVersePropertyInterfaceClientRegistrySubsystem>())
				{
					// Null is expected until the property interface replicates to this client;
					// the predicts stream retries on the next tick. Caution: a property interface
					// that never replicates to this client blocks the client predicts stream
					// forever (head-of-line wait).
					return Registry->FindReplicationCopy(AuthoritativeKey);
				}
				return nullptr;
			};

			Handler.ClientIsObjectValid = [](const UObject* Obj, FVersePredictsManagedObjectClient& Info)
			{
				FPropertyInterfaceKey AuthoritativeKey;
				Info.ManagedID << AuthoritativeKey;
				if (!AuthoritativeKey.IsValid() || !Info.WorldContext)
				{
					return false;
				}
				UWorld* World = Info.WorldContext->GetWorld();
				if (World == nullptr)
				{
					return false;
				}
				// If the registry has rebound this key to a newer replication
				// copy (or dropped it), this binding is stale even while the old object is still alive.
				if (UVersePropertyInterfaceClientRegistrySubsystem* Registry = World->GetSubsystem<UVersePropertyInterfaceClientRegistrySubsystem>())
				{
					return Registry->FindReplicationCopy(AuthoritativeKey) == Obj;
				}
				return false;
			};
		});

	verse::VerseAssetsReflection::RegisterTypes();
#if WITH_VERSE_COMPILER
	verse::IPropertyReflection::OutputCache::StartTrackingReflectionPasses();
	verse::ParticleReflection::StartupParticleSystemKeyState();
#endif

	UE::VerseAssets::Fonts::RegisterEngineFontFamilies();
}

void FVerseAssetsModule::ShutdownModule()
{
	UE_LOGF(LogVerseAssets, Verbose, "VerseAssets: ShutdownModule");

	UE::VerseAssets::Private::FVerseAssetRootReplication::UnregisterFactoryExtension();

#if WITH_VERSE_COMPILER
	verse::IPropertyReflection::OutputCache::StopTrackingReflectionPasses();
	verse::ParticleReflection::ShutdownParticleSystemKeyState();
	verse::AssetReflectionDDC::Shutdown();
#endif
	verse::VerseAssetsReflection::UnregisterTypes();
	IMaterial::UnregisterImplementer(VerseAssetsModulePrivate::RegisteredMaterialClass);
	VerseAssetsModulePrivate::RegisteredMaterialClass = nullptr;
}

IMPLEMENT_MODULE(FVerseAssetsModule, VerseAssets)
