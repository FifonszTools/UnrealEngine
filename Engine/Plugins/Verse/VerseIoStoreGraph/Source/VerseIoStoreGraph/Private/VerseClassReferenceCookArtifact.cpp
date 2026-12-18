// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "VerseClassReferenceCookArtifact.h"

#if WITH_EDITOR

#include "Containers/Array.h"
#include "Engine/Level.h"
#include "GameFramework/Actor.h"
#include "Interfaces/ITargetPlatform.h"
#include "ISolarisRuntime.h"
#include "Serialization/ArchiveUObject.h"
#include "SolarisLoadCompilerModule.h"
#include "UObject/ICookInfo.h"
#include "UObject/Package.h"
#include "UObject/SoftObjectPath.h"
#include "UObject/UObjectHash.h"
#include "UObject/WeakObjectPtr.h"
#include "VerseClassReferenceAttachment.h"
#include "VerseClassReferenceId.h"
#include "VerseVM/VVMNames.h"
#include "VerseVM/VVMVerseClass.h"

DEFINE_LOG_CATEGORY_STATIC(LogVerseClassReferences, Log, All);

namespace UE::Verse::IoStore
{

using namespace ::Verse::Names;

namespace
{

/**
 * Collects the Verse classes that one object's properties reference.
 */
class FVerseClassReferenceCollector final : public FArchiveUObject
{
public:
	FVerseClassReferenceCollector(TSet<const UVerseClass*>& InOutClasses, const TSet<FName>& InVerseModulePackageNames)
		: Classes(InOutClasses)
		, VerseModulePackageNames(InVerseModulePackageNames)
	{
		ArIsObjectReferenceCollector = true;
		// Outer references are the package and the actors' level, neither of which is a Verse class.
		ArIgnoreOuterRef = true;
		FArchiveUObject::SetIsPersistent(true);
		FArchiveUObject::SetFilterEditorOnly(true);
	}

	/**
	 * Records Object if it is a Verse class, and Object's class if that is one. The second is what finds a placed
	 * device: AScriptDevice's 'Script' property holds a UVerseCreativeDevice subobject whose class is the Verse class.
	 */
	void Consider(const UObject* Object)
	{
		if (Object == nullptr)
		{
			return;
		}
		if (const UVerseClass* Class = Cast<UVerseClass>(Object))
		{
			Classes.Add(Class);
		}
		if (const UVerseClass* Class = Cast<UVerseClass>(Object->GetClass()))
		{
			Classes.Add(Class);
		}
	}

	//~ Begin FArchive interface
	virtual FArchive& operator<<(UObject*& Value) override
	{
		Consider(Value);
		return *this;
	}

	virtual FArchive& operator<<(FObjectPtr& Value) override
	{
		if (Value.IsResolved())
		{
			Consider(Value.Get());
		}
		else
		{
			ConsiderPath(FSoftObjectPath(Value.GetPathName()));
		}
		return *this;
	}

	virtual FArchive& operator<<(FWeakObjectPtr& Value) override
	{
		Consider(Value.Get(true));
		return *this;
	}

	virtual FArchive& operator<<(FSoftObjectPtr& Value) override
	{
		ConsiderPath(Value.GetUniqueID());
		return *this;
	}

	virtual FArchive& operator<<(FSoftObjectPath& Value) override
	{
		ConsiderPath(Value);
		return *this;
	}
	//~ End FArchive interface

private:
	void ConsiderPath(const FSoftObjectPath& Path)
	{
		if (Path.IsNull())
		{
			return;
		}

		// Filtered on the package name before resolving, because a level holds thousands of soft paths.
		if (!VerseModulePackageNames.Contains(Path.GetAssetPath().GetPackageName()))
		{
			return;
		}

		// ResolveObject, not TryLoad: this runs during a package save, where loading is not safe.  Every Verse module
		// package is loaded already, because the cook compiled them before saving anything.
		if (UObject* Resolved = Path.ResolveObject())
		{
			Consider(Resolved);
			return;
		}

		UE_LOGF(LogVerseClassReferences, Warning,
			"Soft reference '%ls' points into a Verse module package but did not resolve; if it names a Verse class, "
			"the edge to it is lost.",
			*Path.ToString());
	}

	TSet<const UVerseClass*>& Classes;
	const TSet<FName>& VerseModulePackageNames;
};

} // namespace

FVerseClassReferenceCookArtifact::FVerseClassReferenceCookArtifact(ICookInfo& InCookInfo)
	: CookInfo(&InCookInfo)
{
}

FString FVerseClassReferenceCookArtifact::GetArtifactName() const
{
	return TEXT("VerseClassReferences");
}

void FVerseClassReferenceCookArtifact::EnsureVerseModulePackageNamesBuilt()
{
	if (bVerseModulePackageNamesBuilt)
	{
		return;
	}
	bVerseModulePackageNamesBuilt = true;

	TArray<FName> VersePackageNames;
	ISolarisLoadCompilerModule::Get().GetWorkingRuntime()->GetAllCompiledPackageNames(VersePackageNames);
	for (const FName VersePackageName : VersePackageNames)
	{
		// An FString because GetUPackagePath expects a null-terminated view.
		const FString VersePackageNameString = VersePackageName.ToString();
		const TStringBuilder<DefaultNameLength> UPackagePath = GetUPackagePath(FStringView(VersePackageNameString));
		if (UPackagePath.Len() > 0)
		{
			VerseModulePackageNames.Add(FName(UPackagePath.ToView()));
		}
	}

	UE_LOGF(LogVerseClassReferences, Log,
		"Verse class references: %d Verse module package(s); every other saved package will be examined.",
		VerseModulePackageNames.Num());
}

bool FVerseClassReferenceCookArtifact::IsProjectClass(const UVerseClass& Class, const ITargetPlatform* TargetPlatform)
{
	if (Class.IsVerseModule())
	{
		return false;
	}

	const FName PackageName = Class.GetOuterUPackage()->GetFName();
	const TOptional<bool> bCookedInBaseGame = CookInfo->IsCookedInBaseGame(PackageName, TargetPlatform);
	if (!bCookedInBaseGame.IsSet())
	{
		bool bAlreadyReported = false;
		PlatformsReportedWithoutBaseGameRegistry.Add(TargetPlatform, &bAlreadyReported);
		UE_CLOGF(!bAlreadyReported, LogVerseClassReferences, Error,
			"The cook has no usable base-game AssetRegistry for platform %ls in this process, so we cannot determine "
			"which verse classes come from other projects vs from base-game.",
			*TargetPlatform->PlatformName());
		return false;
	}
	return !*bCookedInBaseGame;
}

void FVerseClassReferenceCookArtifact::CacheReferenceIds(TConstArrayView<const UVerseClass*> Classes)
{
	TArray<const UVerseClass*> NewClasses;
	for (const UVerseClass* Class : Classes)
	{
		if (!ReferenceIdsByClass.Contains(FObjectKey(Class)))
		{
			NewClasses.Add(Class);
		}
	}
	if (NewClasses.IsEmpty())
	{
		return;
	}

	TArray<TOptional<FVerseClassReferenceIds>> NewIds = GetVerseClassReferenceIds(NewClasses);
	for (int32 Index = 0; Index < NewClasses.Num(); ++Index)
	{
		UE_CLOGF(NewIds[Index] && !NewIds[Index]->bMembersKnown, LogVerseClassReferences, Warning,
			"The Verse package of class '%ls' was not compiled from source in this process, so references to the class "
			"are recorded without its member functions and an On Demand install can omit what only those use.",
			*NewClasses[Index]->GetPathName());
		ReferenceIdsByClass.Add(FObjectKey(NewClasses[Index]), MoveTemp(NewIds[Index]));
	}
}

void FVerseClassReferenceCookArtifact::AppendPackageMetadata(Artifact::FAppendPackageMetaDataContext& Context)
{
	if (Context.Package == nullptr)
	{
		return;
	}
	check(Context.TargetPlatform);

	EnsureVerseModulePackageNamesBuilt();
	if (VerseModulePackageNames.IsEmpty())
	{
		return;
	}

	const FName PackageName = Context.Package->GetFName();

	// A Verse module package's references are Verse -> Verse, which the reference graph already has from the compiler.
	if (VerseModulePackageNames.Contains(PackageName))
	{
		return;
	}
	++NumSavesExamined;

	int32 NumObjectsWalked = 0;
	TSet<const UVerseClass*> FoundVerseClasses;
	FVerseClassReferenceCollector Collector(FoundVerseClasses, VerseModulePackageNames);

	auto WalkObject = [&Collector, &NumObjectsWalked](UObject* Object)
	{
		++NumObjectsWalked;
		// The object's own class too, so that an instanced subobject of a Verse class is found when nothing references
		// the class itself.  AScriptDevice::Script is such a subobject.
		Collector.Consider(Object->GetClass());
		Object->Serialize(Collector);
	};

	TArray<ULevel*> Levels;
	ForEachObjectWithPackage(
		Context.Package,
		[&WalkObject, &Levels](UObject* Object)
		{
			if (Object->GetClass() == ULevel::StaticClass())
			{
				Levels.Add(Cast<ULevel>(Object));
			}
			WalkObject(Object);
			return true;
		},
		EGetObjectsFlags::IncludeNestedObjects,
		RF_NoFlags,
		EInternalObjectFlags::Garbage);

	// An external (one file per actor) actor is saved into its level's package but in memory belongs to its own
	// package, so ForEachObjectWithPackage does not find it; the level's Actors array does.  Its subobjects are walked
	// too, because a device's Verse class is the class of its 'Script' subobject.  Actors that do live in this package
	// are walked twice, which changes nothing since Classes is a set.
	for (ULevel* Level : Levels)
	{
		for (AActor* Actor : Level->Actors)
		{
			if (Actor == nullptr)
			{
				continue;
			}

			WalkObject(Actor);
			ForEachObjectWithOuter(
				Actor,
				[&WalkObject](UObject* Subobject) { WalkObject(Subobject); },
				EGetObjectsFlags::IncludeNestedObjects,
				RF_NoFlags,
				EInternalObjectFlags::Garbage);
		}
	}

	TArray<const UVerseClass*> OtherProjectClasses;
	for (const UVerseClass* Class : FoundVerseClasses)
	{
		if (IsProjectClass(*Class, Context.TargetPlatform))
		{
			OtherProjectClasses.Add(Class);
		}
	}
	CacheReferenceIds(OtherProjectClasses);

	TArray<FPackageId> NodeIds;
	int32 NumOtherProjectClasses = 0;
	for (const UVerseClass* Class : OtherProjectClasses)
	{
		const TOptional<FVerseClassReferenceIds>& ReferenceIds = ReferenceIdsByClass.FindChecked(FObjectKey(Class));
		if (!ReferenceIds)
		{
			continue;
		}

		++NumOtherProjectClasses;
		NodeIds.Add(ReferenceIds->ClassId);
		NodeIds.Append(ReferenceIds->UnlinkedMemberIds);
		UE_LOGF(LogVerseClassReferences, Verbose,
			"  '%ls' -> Verse class '%ls' (0x%016llX) and %d member function(s) its node does not link.",
			*PackageName.ToString(), *Class->GetPathName(), ReferenceIds->ClassId.Value(),
			ReferenceIds->UnlinkedMemberIds.Num());
	}

	// With the object count, because "walked nothing" and "walked objects that reference no other project's Verse
	// class" are different faults.
	UE_LOGF(LogVerseClassReferences, Verbose,
		"Examined '%ls' for %ls: %d object(s) walked, %d Verse class(es) referenced, %d of them other projects'.",
		*PackageName.ToString(), *Context.TargetPlatform->PlatformName(), NumObjectsWalked, FoundVerseClasses.Num(),
		NumOtherProjectClasses);

	if (NodeIds.IsEmpty())
	{
		return;
	}

	++NumSavesWithReferences;
	NumClassReferencesRecorded += NumOtherProjectClasses;
	NumMemberReferencesRecorded += NodeIds.Num() - NumOtherProjectClasses;

	// Reported here rather than at the start of the cook: a loose cook loses nothing unless some package references
	// another project's Verse class.
	if (!CookInfo->GetCookCapabilities(Context.TargetPlatform).bOplogAttachments && !bReportedAttachmentsNotStored)
	{
		bReportedAttachmentsNotStored = true;
		UE_LOGF(LogVerseClassReferences, Error,
			"Loose-file cook is no longer supported for projects that reference Verse classes.  Use Zen.");
	}

	// Inline, so that it is stored in the package's op, which FCookedPackageStore already reads in the container build.
	Context.SetAttachment(
		GetVerseClassReferenceAttachmentKeyName(),
		EncodeVerseClassReferenceAttachment(NodeIds),
		Artifact::EFieldStorage::Inline);
}

void FVerseClassReferenceCookArtifact::UpdateOplogPackages(Artifact::FUpdateOplogPackagesContext& Context)
{
	UE_LOGF(LogVerseClassReferences, Log,
		"Verse class references: %d package save(s) examined, %d referenced other projects' Verse classes, %d "
		"reference(s) to classes and %d to their member functions recorded%ls.",
		NumSavesExamined, NumSavesWithReferences, NumClassReferencesRecorded, NumMemberReferencesRecorded,
		bReportedAttachmentsNotStored ? TEXT(", not all of which were stored (see the error above)") : TEXT(""));
}

} // namespace UE::Verse::IoStore

#endif // WITH_EDITOR
