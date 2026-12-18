// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/ArrayView.h"
#include "Containers/Map.h"
#include "Containers/Set.h"
#include "Cooker/CookArtifact.h"
#include "Misc/Optional.h"
#include "UObject/ICookInfo.h"
#include "UObject/NameTypes.h"
#include "UObject/ObjectKey.h"
#include "VerseClassReferenceId.h"

#if WITH_EDITOR

class UVerseClass;

namespace UE::Verse::IoStore
{
using namespace UE::Cook;

/**
 * Records, per cooked package, which Verse classes it references, as an inline oplog attachment, which can later be
 * reified into a reference-only IO Store dependency.
 *
 * A reference to a class is recorded as FVerseClassReferenceIds: the class's node, plus its member functions that the
 * node does not link, since which of them the package calls is not worked out.
 *
 * Only other projects' classes are recorded.  The project's own Verse classes are always installed because a root GFP
 * always installs all non-private Verse node's dependencies from that project.  This is technically an optimization
 * that assumes certain implementation details.
 *
 * Registered by FGraphWriter, for the same cooks as the graph itself.
 */
class FVerseClassReferenceCookArtifact final : public ICookArtifact
{
public:
	/** The cooker unregisters the artifact before the ICookInfo that registered it goes away. */
	explicit FVerseClassReferenceCookArtifact(ICookInfo& InCookInfo);

	//~ Begin UE::Cook::ICookArtifact interface
	virtual FString GetArtifactName() const override;
	virtual bool RegisterOnCookWorker() const override { return true; }
	virtual void AppendPackageMetadata(Artifact::FAppendPackageMetaDataContext& Context) override;
	virtual void UpdateOplogPackages(Artifact::FUpdateOplogPackagesContext& Context) override;
	//~ End UE::Cook::ICookArtifact interface

private:
	/** Fills VerseModulePackageNames on first use. */
	void EnsureVerseModulePackageNamesBuilt();

	/** Whether Class is defined by a project other than the one being cooked and is not cooked in the base game. */
	bool IsProjectClass(const UVerseClass& Class, const ITargetPlatform* TargetPlatform);

	/** Adds to ReferenceIdsByClass those of Classes that it does not hold yet, all in one GetVerseClassReferenceIds. */
	void CacheReferenceIds(TConstArrayView<const UVerseClass*> Classes);

	/** Never null. */
	ICookInfo* CookInfo = nullptr;

	/** The UPackage names of all compiled Verse packages. */
	TSet<FName> VerseModulePackageNames;
	bool bVerseModulePackageNamesBuilt = false;

	/**
	 * What GetVerseClassReferenceIds gave for each class seen so far.  Kept because finding classes' members walks
	 * every node of their Verse package.
	 */
	TMap<FObjectKey, TOptional<FVerseClassReferenceIds>> ReferenceIdsByClass;

	/** So that a cook that cannot store attachments logs the error once rather than once per package. */
	bool bReportedAttachmentsNotStored = false;

	/** So that a platform without a usable base-game AssetRegistry logs the error once rather than once per class. */
	TSet<const ITargetPlatform*> PlatformsReportedWithoutBaseGameRegistry;

	/** Logged at the end of the cook, so that a cook that recorded nothing says so. Package saves, i.e. per platform. */
	int32 NumSavesExamined = 0;
	int32 NumSavesWithReferences = 0;
	int32 NumClassReferencesRecorded = 0;
	int32 NumMemberReferencesRecorded = 0;
};

} // namespace UE::Verse::IoStore

#endif // WITH_EDITOR
