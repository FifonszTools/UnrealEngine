// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Containers/StringFwd.h"
#include "IO/PackageId.h"
#include "UObject/NameTypes.h"

#define UE_API VERSEIOSTOREGRAPH_API

class FCbObject;

namespace UE::Verse::IoStore
{

/**
 * The inline oplog attachment that records, per cooked package, the reference graph nodes that stand for the package's
 * references to Verse classes of other projects (FVerseClassReferenceIds).
 *
 * FVerseClassReferenceCookArtifact writes it during the cook, and FGraphInjector reads it during the container build.
 * Nothing in between looks inside it.
 *
 * The key and the schema are both defined here because neither end can detect the other drifting: a wrong key gives an
 * attachment nobody reads, and a wrong schema gives one that reads as empty. Both look like a cook that found no Verse
 * class references, which is also the normal result for most projects.
 */

/** The attachment key as the oplog stores it. Lower-case, because the FName takes its display case from this literal. */
UE_API FUtf8StringView GetVerseClassReferenceAttachmentKey();

/** The same key as an FName, for ICookArtifact's FAppendPackageMetaDataContext::SetAttachment. */
UE_API FName GetVerseClassReferenceAttachmentKeyName();

/**
 * Encodes the IDs of the nodes that stand for a package's Verse class references, sorted and without duplicates, so that
 * two cooks that found the same classes in a different order write identical bytes.
 */
UE_API FCbObject EncodeVerseClassReferenceAttachment(TConstArrayView<FPackageId> NodeIds);

/**
 * Decodes an attachment written by EncodeVerseClassReferenceAttachment into OutNodeIds, sorted and without duplicates.
 *
 * Returns false for a null object, which is what a package with no attachment gives, and for a malformed one.
 * OutNodeIds is emptied either way.
 */
UE_API bool DecodeVerseClassReferenceAttachment(const FCbObject& Attachment, TArray<FPackageId>& OutNodeIds);

} // namespace UE::Verse::IoStore

#undef UE_API
