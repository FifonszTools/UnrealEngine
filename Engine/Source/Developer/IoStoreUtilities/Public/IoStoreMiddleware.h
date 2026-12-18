// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Containers/StringFwd.h"
#include "Containers/UnrealString.h"
#include "Containers/Utf8String.h"
#include "Features/IModularFeature.h"
#include "IO/IoContainerId.h"
#include "IO/PackageId.h"
#include "Misc/Optional.h"
#include "Serialization/CompactBinary.h"
#include "Templates/Function.h"
#include "Templates/UniquePtr.h"
#include "UObject/NameTypes.h"

/**
 * Interface through which a container's reference graphs can be manipulated.
 *
 * Only valid for the duration of the PostprocessGraph() call it was passed to.
 */
class IIoStoreReferenceEditor
{
public:
	virtual ~IIoStoreReferenceEditor() = default;

	/** Identity of the container being built. */
	virtual FIoContainerId GetContainerId() const = 0;
	virtual FName GetContainerName() const = 0;

	/**
	 * Calls Visitor for each package in this container whose op carries the inline oplog field AttachmentKey, in
	 * ascending package ID order, until it returns false.  Reference-only packages have no op and are never visited.
	 * Only provides keys a middleware declared in GetRequiredOplogAttachmentKeys.
	 */
	virtual void EnumerateOplogAttachments(
		FUtf8StringView AttachmentKey,
		TFunctionRef<bool(FPackageId PackageId, const FCbObject& Attachment)> Visitor) const = 0;

	/**
	 * The inline oplog field AttachmentKey carried by this package's op, or a null object if it carries none.  Accepts
	 * any package in the oplog, not only this container's.  Only provides keys a middleware declared in
	 * GetRequiredOplogAttachmentKeys.
	 */
	virtual const FCbObject& GetOplogAttachment(FPackageId PackageId, FUtf8StringView AttachmentKey) const = 0;

	/**
	 * The payload a cook artifact stored as the non-package op OpKey (ICookArtifact::StoreDataInOplog), or a null
	 * object if the oplog has no such op.  Only a Zen cook has an oplog to store one in.  Only provides keys a
	 * middleware declared in GetRequiredOplogOpKeys.
	 */
	virtual const FCbObject& GetOplogOp(FUtf8StringView OpKey) const = 0;

	/** Cooked-artifact root (FIoStoreArguments::CookedDir). */
	virtual const FString& GetCookedDirectory() const = 0;

	/** DLC identity when building a DLC container, empty otherwise (FIoStoreArguments::DLCName). */
	virtual const FString& GetDlcName() const = 0;

	/**
	 * Adds a package entry that contains only soft references, no exports.
	 *
	 * If the same ID is used more than once, the references are merged.
	 */
	virtual void AddReferenceOnlyPackage(FPackageId PackageId, TConstArrayView<FPackageId> SoftReferences) = 0;

	/**
	 * Grows storage so that NumToAdd more reference-only packages can be added without reallocating.  Relative to
	 * what this container already holds, including packages added by earlier middleware.
	 */
	virtual void ReserveReferenceOnlyPackages(int32 NumToAdd) = 0;

	/** Adds soft references to a package that is already present in this container. No-op if it is not. */
	virtual void AddSoftReferences(FPackageId PackageId, TConstArrayView<FPackageId> SoftReferences) = 0;

	/**
	 * The soft references a package in this container will be written with: what the cook recorded, as changed by
	 * middleware so far.  Unset if the package is not in this container, real or reference-only; set but empty if it
	 * is here and has none.
	 *
	 * Additions are appended as-is and only sorted and deduplicated once every middleware has run, so while
	 * middleware is running the list is in no particular order and may contain duplicates.
	 */
	virtual TOptional<TConstArrayView<FPackageId>> GetSoftReferences(FPackageId PackageId) const = 0;

	/**
	 * Whether this build cooked a package with this ID, into this container or any other.  False for a reference-only
	 * package, and for a package only another build holds, such as the base game's during a DLC build.
	 */
	virtual bool IsCookedPackage(FPackageId PackageId) const = 0;

	/**
	 * Removes soft references from a package that is already present in this container.  References it does not carry
	 * are ignored; no-op if it is not here.
	 */
	virtual void RemoveSoftReferences(FPackageId PackageId, TConstArrayView<FPackageId> SoftReferences) = 0;
};

/**
 * Lets a system outside IoStoreUtilities postprocess the container headers of one "build" (CreateIoStoreContainerFiles
 * call).
 *
 * Created by an IIoStoreMiddlewareFactory before the build reads the oplog, and destroyed after the build's last
 * container, so it may keep state across its PostprocessGraph calls and treat its destructor as the end of the build.
 * 
 * `UnrealPak -Batch` runs builds in parallel, in which case multiple instances of each implementation may exist.
 */
class IIoStoreMiddleware
{
public:
	virtual ~IIoStoreMiddleware() = default;

	/**
	 * Declares the inline oplog fields this middleware wants retained for later lookup through
	 * IIoStoreReferenceEditor::EnumerateOplogAttachments.  Adds to OutKeys rather than assigning; several middlewares
	 * are asked in turn.
	 */
	virtual void GetRequiredOplogAttachmentKeys(TArray<FUtf8String>& OutKeys) const {}

	/**
	 * Declares the non-package oplog ops this middleware wants fetched for later lookup through
	 * IIoStoreReferenceEditor::GetOplogOp.  DlcName is as IIoStoreReferenceEditor::GetDlcName will report it, for ops a
	 * DLC cook keys by its name.  Adds to OutKeys rather than assigning; several middlewares are asked in turn.
	 */
	virtual void GetRequiredOplogOpKeys(FStringView DlcName, TArray<FUtf8String>& OutKeys) const {}

	/**
	 * Called once per container target of the build, after target files are assigned and the disk layout is decided,
	 * and before the container header is built.
	 */
	virtual void PostprocessGraph(IIoStoreReferenceEditor& Editor) = 0;
};

/**
 * Modular feature that lets a system outside IoStoreUtilities postprocess container headers, by creating an
 * IIoStoreMiddleware for each container build.
 */
class IIoStoreMiddlewareFactory : public IModularFeature
{
public:
	static FName GetModularFeatureName()
	{
		return FName(TEXT("IoStoreMiddlewareFactory"));
	}

	virtual ~IIoStoreMiddlewareFactory() = default;

	/**
	 * Creates the middleware for one container build.  Never returns null.  May be called from several threads at once,
	 * because `UnrealPak -Batch` runs builds in parallel.
	 */
	virtual TUniquePtr<IIoStoreMiddleware> CreateMiddleware() const = 0;
};

/** An IIoStoreMiddlewareFactory for a default-constructible middleware. */
template <typename MiddlewareType>
class TTrivialIoStoreMiddlewareFactory final : public IIoStoreMiddlewareFactory
{
public:
	virtual TUniquePtr<IIoStoreMiddleware> CreateMiddleware() const override
	{
		return MakeUnique<MiddlewareType>();
	}
};
