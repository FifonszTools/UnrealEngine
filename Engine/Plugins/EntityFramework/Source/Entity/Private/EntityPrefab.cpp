// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "EntityPrefab.h"
#include "AssetRegistry/AssetData.h"
#include "Entity.h"
#include "Misc/StringOutputDevice.h"
#if WITH_EDITOR
#include "AssetRegistry/ARFilter.h"
#include "AssetRegistry/IAssetRegistry.h"
#include "Containers/Deque.h"
#include "Cooker/CookDependency.h"
#include "Cooker/CookEvents.h"
#include "DataStorage/Features.h"
#include "DataStorage/Handles.h"
#include "Editor.h"
#include "Editor/Transactor.h"
#include "Elements/Interfaces/TypedElementDataStorageInterface.h"
#include "Engine/AssetManager.h"
#include "Entity.h"
#include "Kismet2/KismetEditorUtilities.h"
#include "Misc/ITransactionObjectAnnotation.h"
#include "Misc/PackagePath.h"
#include "Misc/PackageSegment.h"
#include "Misc/StringOutputDevice.h"
#include "SimulationEntity.h"
#include "TedsVersePathAccess.h"
#include "TedsVersePathClassRow.h"
#include "TedsVersePathRegistry.h"
#include "ThumbnailRendering/ThumbnailManager.h"
#include "UObject/AssetRegistryTagsContext.h"
#include "UObject/ObjectSaveContext.h"
#include "UObject/Package.h"
#include "UObject/PropertyStateTracking.h"
#include "UObject/SoftObjectPath.h"
#include "UObject/UObjectGlobals.h"
#include "UObject/UObjectHash.h"
#endif // WITH_EDITOR

#include UE_INLINE_GENERATED_CPP_BY_NAME(EntityPrefab)

namespace EntityPrefabMetaData
{
	const FLazyName Name_EntityPrefabMetaDataAssetRegistryTag = "EntityPrefabMetaData";
	const FLazyName Name_SimulationPrefabAssetRegistryTag = "SimulationPrefab";
}

bool FEntityPrefabMetaData::TryReadFromAssetData(const FAssetData& AssetData, FEntityPrefabMetaData& OutMetaData)
{
	FString TagValue;
	if (!AssetData.GetTagValue(EntityPrefabMetaData::Name_EntityPrefabMetaDataAssetRegistryTag.Resolve(), TagValue))
	{
		return false;
	}

	FStringOutputDevice ErrorPipe;
	if (!StaticStruct()->ImportText(*TagValue, &OutMetaData, nullptr, PPF_None, &ErrorPipe, StaticStruct()->GetName()))
	{
		UE_LOGF(LogEntity, Warning, "Could not parse the EntityPrefabMetaData tag of '%ls': %ls", *AssetData.GetObjectPathString(), *ErrorPipe);
		return false;
	}
	return true;
}

TOptional<bool> UEntityPrefab::IsPublicCookRoot(const FVerseAccessSpecifier& InReadAccess)
{
	const TOptional<EVerseAccessLevel> Access = InReadAccess.GetAccess();
	if (!Access.IsSet())
	{
		return {};
	}
	switch (Access.GetValue())
	{
	case EVerseAccessLevel::Public:
		return true;
	case EVerseAccessLevel::Internal:
	case EVerseAccessLevel::Protected:
	case EVerseAccessLevel::Private:
		return false;
	case EVerseAccessLevel::Scoped:
	case EVerseAccessLevel::EpicInternal:
	default:
		return {};
	}
}

#if WITH_EDITOR

namespace EntityPrefabInternal
{
	// Pulls the prefab's current TEDS access specifiers and scoped grant set into the
	// prefab's ReadAccess / ConstructAccess UPROPERTYs so the values persist into the
	// saved asset (and feed downstream digest reflection).
	// Both UPROPERTYs update together or neither does, so we never persist Read without
	// Construct (or vice versa) if the row is only partially populated.
	static void CaptureTedsAccessSpecifiers(UEntityPrefab* Prefab)
	{
		using namespace UE::Editor::DataStorage;

		if (Prefab == nullptr || Prefab->GeneratedClass == nullptr)
		{
			return;
		}

		ICoreProvider* Storage = GetMutableDataStorageFeature<ICoreProvider>(StorageFeatureName);
		if (Storage == nullptr)
		{
			return;
		}

		const RowHandle PrefabRow = ResolveClassVersePathRow(*Storage, *Prefab->GeneratedClass.Get()).GetValueOr(FTedsRowHandle{});
		if (PrefabRow == InvalidRowHandle)
		{
			return;
		}

		if (!IsVersePathAccessAuthored(*Storage, PrefabRow).GetValueOr(false))
		{
			// Neither axis was authored; nothing the user set to persist.
			return;
		}

		// Only levels the row actually holds are persisted, never the fallback.
		const TOptional<EVerseAccessLevel> ReadAccess =
			FindVersePathAccess(*Storage, PrefabRow, EVersePathAccessSetting::Read).GetValueOr(TOptional<EVerseAccessLevel>());
		const TOptional<EVerseAccessLevel> ConstructAccess =
			FindVersePathAccess(*Storage, PrefabRow, EVersePathAccessSetting::Construct).GetValueOr(TOptional<EVerseAccessLevel>());
		if (!ReadAccess.IsSet() || !ConstructAccess.IsSet())
		{
			return;
		}

		Prefab->SetReadAccess(
			GetVersePathAccessSpecifier(*Storage, PrefabRow, EVersePathAccessSetting::Read).GetValueOr(FVerseAccessSpecifier()));
		Prefab->SetConstructAccess(
			GetVersePathAccessSpecifier(*Storage, PrefabRow, EVersePathAccessSetting::Construct).GetValueOr(FVerseAccessSpecifier()));
	}

	bool IsObjectConcrete(UObject& RootObject, TSet<UObject*>& VisitedObjects)
	{
		bool bIsConcrete = true;

		RootObject.GetClass()->Visit(&RootObject, [&RootObject, &bIsConcrete, &VisitedObjects](const FPropertyVisitorContext& Context)->EPropertyVisitorControlFlow
			{
				const FPropertyVisitorPath& Path = Context.Path;
				const FPropertyVisitorData& Data = Context.Data;

				const FPropertyVisitorInfo& Top = Path.Top();
				const FProperty* Property = Top.Property;
				const int32 Index = Top.Index;

				// Skip if property isn't valid
				if (!Property)
				{
					return EPropertyVisitorControlFlow::StepOver;
				}

				// Skip private/protected native properties - Note for entities this includes the Entities and Components arrays
				const bool bIsNativePrivateOrProtected = (Property->GetPropertyFlags() & (CPF_NativeAccessSpecifierPrivate | CPF_NativeAccessSpecifierProtected)) != 0;
				if (bIsNativePrivateOrProtected)
				{
					const FName PropertyName_OwnedEntities(TEXT("OwnedEntities"));
					const FName PropertyName_Components(TEXT("Components"));

					// Special case for the Entities and Components properties because otherwise we can't recurse
					const FName PropertyName = Property->GetFName();
					if (PropertyName != PropertyName_OwnedEntities && PropertyName != PropertyName_Components)
					{
						return EPropertyVisitorControlFlow::StepOver;
					}
				}

				// Ensure we don't end up looping back on ourselves
				if (const FObjectPropertyBase* ObjectProperty = CastField<FObjectPropertyBase>(Property))
				{
					if (UObject* PropertyObject = ObjectProperty->GetObjectPropertyValue(Data.PropertyData))
					{
						bool bWasAlreadyInSet = false;
						VisitedObjects.Add(PropertyObject, &bWasAlreadyInSet);

						if (bWasAlreadyInSet)
						{
							return EPropertyVisitorControlFlow::StepOver;
						}

						if (!PropertyObject->IsIn(&RootObject))
						{
							return EPropertyVisitorControlFlow::StepOver;
						}
					}
				}

				// Skip if parent type is invalid
				const UStruct* ParentType = Path.Top().ParentStructType;
				if (!Data.ParentStructData)
				{
					return EPropertyVisitorControlFlow::StepOver;
				}

				// Seems like ParentType can be null for array entries? We need ParentType to be able to check FInitializedPropertyValueState
				if (!ParentType && Top.Index != -1)
				{
					return EPropertyVisitorControlFlow::StepInto;
				}

				// We need ParentType to be able to construct FInitializedPropertyValueState
				if (!ParentType)
				{
					return EPropertyVisitorControlFlow::StepInto;
				}

				// If any property is unset then consider prefab to not be concrete
				const bool bIsSet = UE::FInitializedPropertyValueState(ParentType, Data.ParentStructData).IsSet(Property);
				bIsConcrete &= bIsSet;

				// If concrete then keep going
				if (bIsConcrete)
				{
					// Do not step into optional properties, because then we'll step into an object without a valid ParentType and we won't be able to check if it's set
					// We've already confirmed whether or not the optional property is set at this point anyway, so we don't solve anything by recursing further
					if (const FOptionalProperty* OptionalProperty = CastField<FOptionalProperty>(Property))
					{
						return EPropertyVisitorControlFlow::StepOut;
					}

					return EPropertyVisitorControlFlow::StepInto;
				}

				// Otherwise, we've proven that the prefab is not concrete and don't need to go any further
				return EPropertyVisitorControlFlow::Stop;
			});

		return bIsConcrete;
	}

	bool IsGeneratedClassConcrete(const UEntityPrefab& Prefab)
	{
		if (Prefab.GeneratedClass)
		{
			if (verse::entity* EntityCDO = Cast<verse::entity>(Prefab.GeneratedClass->GetDefaultObject()))
			{
				TSet<UObject*> VisitedObjects{ EntityCDO };
				return IsObjectConcrete(*EntityCDO, VisitedObjects);
			}
		}
		return false;
	}

	// Reads the concrete flag the prefab's package header was saved with, which is what the asset registry
	// reports for the prefab while it is not loaded. A header without the tag reads as not concrete, exactly as
	// the registry reports it. Unset when there is no header to read.
	TOptional<bool> ReadIsConcreteFromPackageHeader(const UEntityPrefab& Prefab)
	{
		const UPackage* Package = Prefab.GetPackage();
		IAssetRegistry* AssetRegistry = IAssetRegistry::Get();
		if (!Package || Package->GetLoadedPath().IsEmpty() || !AssetRegistry)
		{
			return NullOpt;
		}

		// The registry's on-disk entry is the scanned header, so only an unscanned package needs the file read
		FAssetData AssetData = AssetRegistry->GetAssetByObjectPath(FSoftObjectPath(&Prefab), /*bIncludeOnlyOnDiskAssets*/ true);
		if (!AssetData.IsValid())
		{
			IAssetRegistry::FLoadPackageRegistryData Header;
			AssetRegistry->LoadPackageRegistryData(Package->GetLoadedPath().GetLocalFullPath(EPackageSegment::Header), Header);
			if (const FAssetData* Found = Header.Data.FindByPredicate([&Prefab](const FAssetData& Data) { return Data.AssetName == Prefab.GetFName(); }))
			{
				AssetData = *Found;
			}
		}
		if (!AssetData.IsValid())
		{
			UE_LOGF(LogEntity, Warning, "No package header entry found for prefab '%ls' to read its concrete flag from", *Prefab.GetPathName());
			return NullOpt;
		}

		FEntityPrefabMetaData MetaData;
		return FEntityPrefabMetaData::TryReadFromAssetData(AssetData, MetaData) && MetaData.bIsConcrete;
	}

	static bool bDetectStrayPackageObjectsOnLoad = true;
	static FAutoConsoleVariableRef CVarDetectStrayPackageObjectsOnLoad(
		TEXT("EntityPrefab.DetectStrayPackageObjectsOnLoad"),
		bDetectStrayPackageObjectsOnLoad,
		TEXT("Whether a loading entity prefab looks for other prefabs and generated classes embedded in its package and warns about them."));

	static bool bRemoveStrayPackageObjectsOnSave = true;
	static FAutoConsoleVariableRef CVarRemoveStrayPackageObjectsOnSave(
		TEXT("EntityPrefab.RemoveStrayPackageObjectsOnSave"),
		bRemoveStrayPackageObjectsOnSave,
		TEXT("Whether saving an entity prefab moves other prefabs and generated classes embedded in its package out of it, so the file no longer carries them."));

	// A generated class whose blueprint is gone would collide with the class the owner compiles to
	static bool IsForeignPrefabObject(const UObject* Object, FName OwnerName, const UBlueprint* Owner)
	{
		auto IsOwner = [OwnerName, Owner](const UBlueprint* Blueprint)
		{
			return Blueprint == Owner || Blueprint->GetFName() == OwnerName;
		};
		if (const UEntityPrefab* Prefab = Cast<UEntityPrefab>(Object))
		{
			return !IsOwner(Prefab);
		}
		if (const UBlueprintGeneratedClass* GeneratedClass = Cast<UBlueprintGeneratedClass>(Object))
		{
			// A class whose blueprint is gone counts even if that blueprint was not a prefab: a prefab package is not meant to carry other blueprint classes
			const UBlueprint* GeneratedBy = Cast<UBlueprint>(GeneratedClass->ClassGeneratedBy);
			if (GeneratedBy == nullptr)
			{
				// A cooked class never has a blueprint, so a missing one does not mean it was deleted.
				return !GeneratedClass->bCooked;
			}
			return GeneratedBy->IsA<UEntityPrefab>() && !IsOwner(GeneratedBy);
		}
		return false;
	}

	static const TCHAR* GetStrayPackageObjectRepairHint()
	{
		return bRemoveStrayPackageObjectsOnSave
			? TEXT("Save this prefab to remove it from the file.")
			: TEXT("Use the fix action on this error in the project validation window to remove it.");
	}

	static void WarnAboutStrayPackageObjects(const UEntityPrefab& Prefab)
	{
		if (!bDetectStrayPackageObjectsOnLoad)
		{
			return;
		}

		for (const UObject* StrayObject : Prefab.FindStrayPackageObjects())
		{
			UE_LOGF(LogEntity, Warning, "Prefab '%ls' package contains stray object '%ls' of class '%ls', which can break cooking and loading of the project. %ls",
				*Prefab.GetPathName(), *StrayObject->GetName(), *StrayObject->GetClass()->GetName(), GetStrayPackageObjectRepairHint());
		}
	}

	static FName GetPackageOnDiskName(const UPackage* Package)
	{
		if (!Package)
		{
			return NAME_None;
		}
		return !Package->GetLoadedPath().IsEmpty()
			? Package->GetLoadedPath().GetPackageFName()
			: Package->GetFName();
	}

	static void CollectExternalChildEntityPackages(const verse::entity* CDOEntity, FName PrefabPackageName, TSet<FName>& OutExternalChildPackages)
	{
		ForEachObjectWithOuter(CDOEntity,
			[&OutExternalChildPackages, PrefabPackageName](UObject* Object)
			{
				if (const verse::entity* OwnedEntity = Cast<verse::entity>(Object))
				{
					if (const UPackage* ExternalPackage = OwnedEntity->GetExternalPackage())
					{
						const FName ExternalPackageName = GetPackageOnDiskName(ExternalPackage);
						if (!ExternalPackageName.IsNone() && ExternalPackageName != PrefabPackageName)
						{
							OutExternalChildPackages.Add(ExternalPackageName);
						}
					}
				}
				return true;
			}, EGetObjectsFlags::IncludeNestedObjects, RF_MirroredGarbage);
	}
}

void UEntityPrefab::GetAssetRegistryTags(FAssetRegistryTagsContext Context) const
{
	Super::GetAssetRegistryTags(Context);

	Context.AddTag(GetPrefabMetaDataTag());

	// Read from the asset registry by UAssetManager so a cook can decide whether to take the prefab without loading it
	if (const TOptional<bool> bIsPublicCookRoot = IsPublicCookRoot(ReadAccess))
	{
		Context.AddTag(FAssetRegistryTag(UAssetManager::GetPublicCookRootAssetTagName(), bIsPublicCookRoot.GetValue() ? TEXT("True") : TEXT("False"), FAssetRegistryTag::TT_Hidden));
	}

	if (const UClass* Class = GeneratedClass.Get())
	{
		if (Cast<verse::simulation_entity>(Class->GetDefaultObject()))
		{
			FAssetRegistryTag Tag;
			Tag.Name = EntityPrefabMetaData::Name_SimulationPrefabAssetRegistryTag;
			Tag.Value = "True";
			Context.AddTag(MoveTemp(Tag));
		}
	}
}

bool UEntityPrefab::IsPackageMainAsset(FName AssetName, FName PackageName)
{
	return AssetName == FPackageName::GetShortFName(PackageName);
}

TArray<UObject*> UEntityPrefab::FindStrayPackageObjects() const
{
	TArray<UObject*> StrayObjects;

	const UPackage* Package = GetPackage();
	if (Package == nullptr || Package == GetTransientPackage() || GeneratedClass == nullptr)
	{
		return StrayObjects;
	}

	// Only the prefab the package is named after owns it: an embedded prefab would otherwise see the owner's class as stray
	if (!IsPackageMainAsset(GetFName(), Package->GetFName()))
	{
		return StrayObjects;
	}

	TArray<UObject*> PackageObjects;
	GetObjectsWithPackage(Package, PackageObjects, EGetObjectsFlags::IncludeNestedObjects, RF_Transient, EInternalObjectFlags::Garbage);
	for (UObject* Object : PackageObjects)
	{
		if (EntityPrefabInternal::IsForeignPrefabObject(Object, GetFName(), this))
		{
			StrayObjects.Add(Object);
		}
	}
	return StrayObjects;
}

TArray<FString> UEntityPrefab::FindOtherPrefabObjectsInPackage(FName PackageName, FName AssetName, const UBlueprint* InPrefab)
{
	TArray<FString> OtherObjectNames;
	// Script packages cannot hold a prefab, but they hold the default objects of UEntityPrefab and of the generated class types
	if (PackageName.IsNone() || FPackageName::IsScriptPackage(WriteToString<FName::StringBufferSize>(PackageName)))
	{
		return OtherObjectNames;
	}

	// A package deleted this session can outlive its file when something still references its objects
	if (const UPackage* Package = FindObjectFast<UPackage>(nullptr, PackageName))
	{
		TArray<UObject*> PackageObjects;
		GetObjectsWithPackage(Package, PackageObjects, EGetObjectsFlags::IncludeNestedObjects, RF_Transient, EInternalObjectFlags::Garbage);
		for (const UObject* Object : PackageObjects)
		{
			// The prefab already under the requested name is replaced in place by a reimport or an overwrite
			if (EntityPrefabInternal::IsForeignPrefabObject(Object, AssetName, InPrefab))
			{
				OtherObjectNames.AddUnique(Object->GetName());
			}
		}
	}

	// A file copied or renamed outside the editor keeps the asset it was copied from, under the old name
	if (IAssetRegistry* AssetRegistry = IAssetRegistry::Get())
	{
		TArray<FAssetData> Assets;
		AssetRegistry->GetAssetsByPackageName(PackageName, Assets, /*bIncludeOnlyOnDiskAssets*/ true);
		for (const FAssetData& Asset : Assets)
		{
			const bool bOwnsPackage = Asset.AssetName == AssetName || (InPrefab != nullptr && Asset.GetSoftObjectPath() == FSoftObjectPath(InPrefab));
			if (Asset.IsInstanceOf(UEntityPrefab::StaticClass()) && !bOwnsPackage)
			{
				OtherObjectNames.AddUnique(Asset.AssetName.ToString());
			}
		}
	}
	return OtherObjectNames;
}

int32 UEntityPrefab::RemoveStrayPackageObjects()
{
	TArray<UObject*> StrayObjects = FindStrayPackageObjects();

	// A class default object sits beside its class in the package rather than inside it
	TArray<UObject*> StrayDefaultObjects;
	for (const UObject* StrayObject : StrayObjects)
	{
		if (const UClass* StrayClass = Cast<UClass>(StrayObject))
		{
			if (UObject* DefaultObject = StrayClass->GetDefaultObject(/*bCreateIfNeeded*/ false))
			{
				StrayDefaultObjects.AddUnique(DefaultObject);
			}
		}
	}
	StrayObjects.Append(StrayDefaultObjects);

	UPackage* Package = GetPackage();
	UPackage* TransientPackage = GetTransientPackage();
	if (!StrayObjects.IsEmpty())
	{
		// The file keeps the strays until a save goes through, so a dirty-only Save All must not skip the package if this one fails
		Package->MarkPackageDirty();
	}
	// Renaming a blueprint or a class takes its generated classes or default object along, so the names are reported before any move
	for (const UObject* StrayObject : StrayObjects)
	{
		UE_LOGF(LogEntity, Warning, "Prefab '%ls' package: stray object '%ls' of class '%ls' is left out of the save. It stays loaded for this session but is no longer written to the file.",
			*GetPathName(), *StrayObject->GetName(), *StrayObject->GetClass()->GetName());
	}

	for (UObject* StrayObject : StrayObjects)
	{
		if (StrayObject->GetOuter() == Package)
		{
			// The transient package already holds same-named leftovers of the stray's own compiles: a REINST_ class keeps its Default__ object's name
			const FName NewName = MakeUniqueObjectName(TransientPackage, StrayObject->GetClass(), *FString::Printf(TEXT("STRAY_%s"), *StrayObject->GetName()));
			StrayObject->Rename(*NewName.ToString(), TransientPackage, REN_DontCreateRedirectors | REN_NonTransactional | REN_DoNotDirty);
		}
		if (StrayObject->IsIn(TransientPackage))
		{
			StrayObject->ClearFlags(RF_Public | RF_Standalone);
			StrayObject->SetFlags(RF_Transient);
		}
	}
	return StrayObjects.Num();
}

bool UEntityPrefab::IsConcrete() const
{
	return bIsConcreteAtLastSave.IsSet() ? bIsConcreteAtLastSave.GetValue() : EntityPrefabInternal::IsGeneratedClassConcrete(*this);
}

EBlueprintCompileOptions UEntityPrefab::GetDefaultCompileOptions() const
{
	return EBlueprintCompileOptions::IncludeCDOInReferenceReplacement | EBlueprintCompileOptions::UseDeltaSerializationDuringReinstancing | EBlueprintCompileOptions::DisableNativePropertyInitFastPath;
}

void UEntityPrefab::PostLoad()
{
	Super::PostLoad();

	EntityPrefabInternal::WarnAboutStrayPackageObjects(*this);

	if (!bIsConcreteAtLastSave.IsSet())
	{
		bIsConcreteAtLastSave = EntityPrefabInternal::ReadIsConcreteFromPackageHeader(*this);
	}
}

void UEntityPrefab::OnCookEvent(UE::Cook::ECookEvent CookEvent, UE::Cook::FCookEventContext& CookContext)
{
	Super::OnCookEvent(CookEvent, CookContext);

	if (CookEvent == UE::Cook::ECookEvent::PlatformCookDependencies && CookContext.IsCooking())
	{
		if (UPackage* PrefabPackage = GetPackage())
		{
			const FName PrefabPackageName = EntityPrefabInternal::GetPackageOnDiskName(PrefabPackage);

			// External child entities of an OFPE prefab are saved under a folder named after the prefab package.
			// Record a recursive AssetRegistryQuery on Load so adding/removing an external child entity invalidates
			// this prefab and downstream packages that transitively depend on its class (e.g. maps and streaming cells).
			FARFilter Filter;
			Filter.bRecursivePaths = true;
			Filter.bIncludeOnlyOnDiskAssets = true;
			Filter.PackagePaths.Add(PrefabPackageName);
			CookContext.AddLoadBuildDependency(UE::Cook::FCookDependency::AssetRegistryQuery(MoveTemp(Filter)));

			// Record each external child entity package on Load so editing one invalidates this prefab and its dependents.
			// During a cook save, GeneratedClassPreSaveRoot() detaches external packages before OnCookEvent() runs,
			// so collect any still-attached packages as well as those captured in CookExternalEntityPackages.
			TSet<FName> ExternalChildPackages(CookExternalEntityPackages);
			if (GeneratedClass)
			{
				if (const verse::entity* CDOEntity = Cast<verse::entity>(GeneratedClass->GetDefaultObject(/*bCreateIfNeeded*/ false)))
				{
					EntityPrefabInternal::CollectExternalChildEntityPackages(CDOEntity, PrefabPackageName, ExternalChildPackages);
				}
			}

			TArray<FName> SortedExternalChildPackages = ExternalChildPackages.Array();
			SortedExternalChildPackages.Sort(FNameLexicalLess());
			for (FName ExternalChildPackage : SortedExternalChildPackages)
			{
				CookContext.AddLoadBuildDependency(UE::Cook::FCookDependency::Package(ExternalChildPackage));
			}
		}
	}
}

void UEntityPrefab::PreSaveRoot(FObjectPreSaveRootContext ObjectSaveContext)
{
	// GIsEditor gates execution because the TEDS state is only populated in interactive
	// editor sessions where the prefab editor has run.
	if (GIsEditor)
	{
		EntityPrefabInternal::CaptureTedsAccessSpecifiers(this);
	}

	if (!ObjectSaveContext.IsCooking() && !ObjectSaveContext.IsFromAutoSave())
	{
		FKismetEditorUtilities::CompileBlueprint(this, EBlueprintCompileOptions::SkipSave);

		// Set before the exports serialize so the file and its header tag carry the same value
		IsConcreteBeforeSave = bIsConcreteAtLastSave;
		bIsConcreteAtLastSave = EntityPrefabInternal::IsGeneratedClassConcrete(*this);

		// A package holding stray objects is invalid content, so they are not put back if this save fails
		if (EntityPrefabInternal::bRemoveStrayPackageObjectsOnSave)
		{
			RemoveStrayPackageObjects();
		}

		// Update thumbnail in content browser
		if (GetOutermost()->IsDirty())
		{
			if (UThumbnailManager* const Manager = UThumbnailManager::TryGet())
			{
				Manager->GetOnThumbnailDirtied().Broadcast(this);
			}
		}
	}
}

UObject::FAssetRegistryTag UEntityPrefab::GetPrefabMetaDataTag() const
{
	FEntityPrefabMetaData MetaData;
	MetaData.bIsConcrete = IsConcrete();
	MetaData.ReadAccess = ReadAccess;
	MetaData.ConstructAccess = ConstructAccess;

	FString Value;
	FEntityPrefabMetaData::StaticStruct()->ExportText(Value, &MetaData, &MetaData, nullptr, 0, nullptr);

	return FAssetRegistryTag(EntityPrefabMetaData::Name_EntityPrefabMetaDataAssetRegistryTag.Resolve(), MoveTemp(Value), FAssetRegistryTag::TT_Hidden);
}

void UEntityPrefab::PostSaveRoot(FObjectPostSaveRootContext ObjectSaveContext)
{
	Super::PostSaveRoot(ObjectSaveContext);

	// Same condition PreSaveRoot captured under
	if (!ObjectSaveContext.IsCooking() && !ObjectSaveContext.IsFromAutoSave() && !ObjectSaveContext.SaveSucceeded())
	{
		bIsConcreteAtLastSave = IsConcreteBeforeSave;
	}
	IsConcreteBeforeSave.Reset();
}

void UEntityPrefab::GeneratedClassPreSaveRoot(FObjectPreSaveRootContext ObjectSaveContext)
{
	CookExternalEntityPackages.Reset();
	if (verse::entity* CDOEntity = Cast<verse::entity>(GeneratedClass->GetDefaultObject()))
	{
		if (ObjectSaveContext.IsCooking())
		{
			const FName PrefabPackageName = EntityPrefabInternal::GetPackageOnDiskName(GetPackage());

			// Capture external child entity packages before PreSaveFromRoot() detaches them for cooking so OnCookEvent() can report them.
			TSet<FName> ExternalChildPackages;
			EntityPrefabInternal::CollectExternalChildEntityPackages(CDOEntity, PrefabPackageName, ExternalChildPackages);

			CookExternalEntityPackages = ExternalChildPackages.Array();
			CookExternalEntityPackages.Sort(FNameLexicalLess());
		}

		CDOEntity->PreSaveFromRoot(ObjectSaveContext);
	}
}

void UEntityPrefab::GeneratedClassPostSaveRoot(FObjectPostSaveRootContext ObjectSaveContext)
{
	CookExternalEntityPackages.Reset();
	if (verse::entity* CDOEntity = Cast<verse::entity>(GeneratedClass->GetDefaultObject()))
	{
		CDOEntity->PostSaveFromRoot(ObjectSaveContext);
	}
}

TSharedPtr<ITransactionObjectAnnotation> UEntityPrefab::FactoryTransactionAnnotation(const ETransactionAnnotationCreationMode InCreationMode) const
{
	using UE::Editor::DataStorage::FVersePathClassTransactionAccess;

	const UClass* Class = InCreationMode == ETransactionAnnotationCreationMode::DefaultInstance ? nullptr : GeneratedClass.Get();
	return FVersePathClassTransactionAccess::MakeClassAccessAnnotation(Class);
}

void UEntityPrefab::PostEditUndo(TSharedPtr<ITransactionObjectAnnotation> TransactionAnnotation)
{
	if (TransactionAnnotation.IsValid() && GeneratedClass)
	{
		UE::Editor::DataStorage::FVersePathClassTransactionAccess::RestoreClassAccessAnnotation(*GeneratedClass.Get(), *TransactionAnnotation);
	}
	Super::PostEditUndo(TransactionAnnotation);
}

#endif // WITH_EDITOR
