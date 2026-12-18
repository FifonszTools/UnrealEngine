// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "IoStoreMiddleware.h"

#include "Algo/BinarySearch.h"
#include "Algo/Unique.h"
#include "Features/IModularFeatures.h"
#include "IO/IoStore.h"
#include "IoStoreUtilitiesCore.h"
#include "Misc/CommandLine.h"
#include "Misc/Parse.h"

namespace UE::IoStore::Private
{

namespace 
{

class FIoStoreReferenceEditor final : public IIoStoreReferenceEditor
{
public:
	FIoStoreReferenceEditor(const FIoStoreArguments& InArguments, const FPackageIdMap& InAllCookedPackages, FContainerTargetSpec& InContainerTarget)
		: Arguments(InArguments)
		, AllCookedPackages(InAllCookedPackages)
		, ContainerTarget(InContainerTarget)
	{
	}

	virtual FIoContainerId GetContainerId() const override
	{
		return ContainerTarget.ContainerId;
	}

	virtual FName GetContainerName() const override
	{
		return ContainerTarget.Name;
	}

	virtual const FString& GetCookedDirectory() const override
	{
		return Arguments.CookedDir;
	}

	virtual const FString& GetDlcName() const override
	{
		return Arguments.DLCName;
	}

	virtual void EnumerateOplogAttachments(
		FUtf8StringView AttachmentKey,
		TFunctionRef<bool(FPackageId PackageId, const FCbObject& Attachment)> Visitor) const override
	{
		if (Arguments.PackageStore == nullptr)
		{
			return;
		}
		const TMap<FPackageId, FCbObject>* Attachments = Arguments.PackageStore->FindOplogAttachments(AttachmentKey);
		if (Attachments == nullptr || Attachments->IsEmpty())
		{
			return;
		}
		// The store holds attachments for the whole oplog, so walk this container's packages and look each one up.
		for (const FCookedPackage* Package : ContainerTarget.Packages)
		{
			if (const FCbObject* Attachment = Attachments->Find(Package->GlobalPackageId))
			{
				if (!Visitor(Package->GlobalPackageId, *Attachment))
				{
					return;
				}
			}
		}
	}

	virtual const FCbObject& GetOplogAttachment(FPackageId PackageId, FUtf8StringView AttachmentKey) const override
	{
		if (Arguments.PackageStore != nullptr)
		{
			if (const TMap<FPackageId, FCbObject>* Attachments = Arguments.PackageStore->FindOplogAttachments(AttachmentKey))
			{
				if (const FCbObject* Attachment = Attachments->Find(PackageId))
				{
					return *Attachment;
				}
			}
		}

		static const FCbObject NullCb;
		return NullCb;
	}

	virtual const FCbObject& GetOplogOp(FUtf8StringView OpKey) const override
	{
		if (Arguments.PackageStore != nullptr)
		{
			if (const FCbObject* Op = Arguments.PackageStore->FindOplogOp(OpKey))
			{
				return *Op;
			}
		}

		static const FCbObject NullCb;
		return NullCb;
	}

	virtual void AddReferenceOnlyPackage(FPackageId PackageId, TConstArrayView<FPackageId> SoftReferences) override
	{
		if (const FCookedPackage* Colliding = AllCookedPackages.FindRef(PackageId))
		{
			UE_LOGF(LogIoStore, Fatal,
				"Reference-only package ID 0x%llX for container '%ls' collides with cooked package \"%ls\".",
				PackageId.Value(), *ContainerTarget.Name.ToString(), *Colliding->PackageName.ToString());
			return;
		}

		if (const int32* ExistingIndex = NewRefOnlyPackageIndexById.Find(PackageId))
		{
			ContainerTarget.RefOnlyPackages[*ExistingIndex].SoftPackageReferences.Append(SoftReferences);
			return;
		}

		const int32 NewIndex = ContainerTarget.RefOnlyPackages.Num();
		FRefOnlyPackage& Package = ContainerTarget.RefOnlyPackages.AddDefaulted_GetRef();
		Package.Id = PackageId;
		Package.SoftPackageReferences.Append(SoftReferences);

		NewRefOnlyPackageIndexById.Add(PackageId, NewIndex);
	}

	virtual void ReserveReferenceOnlyPackages(int32 NumToAdd) override
	{
		if (NumToAdd <= 0)
		{
			return;
		}
		// The index map grows in step with RefOnlyPackages, so reserve it too.
		ContainerTarget.RefOnlyPackages.Reserve(ContainerTarget.RefOnlyPackages.Num() + NumToAdd);
		NewRefOnlyPackageIndexById.Reserve(NewRefOnlyPackageIndexById.Num() + NumToAdd);
	}

	virtual void AddSoftReferences(FPackageId PackageId, TConstArrayView<FPackageId> SoftReferences) override
	{
		if (SoftReferences.IsEmpty())
		{
			return;
		}

		if (FCookedPackage* Package = FindPackage(PackageId))
		{
			Package->PackageStoreEntry.SoftPackageReferences.Append(SoftReferences);
			// Remember which ones were changed so that we can re-sort them after all modifications
			RealPackagesWithAddedSoftReferences.Add(Package);
			return;
		}
		if (const int32* InjectedIndex = NewRefOnlyPackageIndexById.Find(PackageId))
		{
			ContainerTarget.RefOnlyPackages[*InjectedIndex].SoftPackageReferences.Append(SoftReferences);
			return;
		}

		UE_LOGF(LogIoStore, Warning,
			"Ignoring soft references for package ID 0x%llX, which is not in container '%ls'.",
			PackageId.Value(), *ContainerTarget.Name.ToString());
	}

	virtual TOptional<TConstArrayView<FPackageId>> GetSoftReferences(FPackageId PackageId) const override
	{
		if (const TArray<FPackageId>* SoftReferences = FindSoftReferences(PackageId))
		{
			return TConstArrayView<FPackageId>(*SoftReferences);
		}
		return {};
	}

	virtual bool IsCookedPackage(FPackageId PackageId) const override
	{
		return AllCookedPackages.Contains(PackageId);
	}

	virtual void RemoveSoftReferences(FPackageId PackageId, TConstArrayView<FPackageId> SoftReferences) override
	{
		if (SoftReferences.IsEmpty())
		{
			return;
		}

		if (TArray<FPackageId>* Target = FindSoftReferences(PackageId))
		{
			// RemoveAll drops every copy, so this is correct before duplicates are removed in the destructor.
			const TSet<FPackageId> ToRemove(SoftReferences);
			Target->RemoveAll([&ToRemove](FPackageId SoftReference) { return ToRemove.Contains(SoftReference); });
			return;
		}

		UE_LOGF(LogIoStore, Warning,
			"Ignoring soft reference removal for package ID 0x%llX, which is not in container '%ls'.",
			PackageId.Value(), *ContainerTarget.Name.ToString());
	}

	/**
	 * Sorts and deduplicates every soft reference list middleware appended to, matching what
	 * FPackageStoreOptimizer::CreatePackageStoreEntry produces.  Runs once, after the last middleware has run.
	 */
	virtual ~FIoStoreReferenceEditor() override
	{
		auto SortAndUnique = [](TArray<FPackageId>& SoftReferences)
		{
			SoftReferences.Sort();
			SoftReferences.SetNum(Algo::Unique(SoftReferences), EAllowShrinking::No);
		};

		for (FCookedPackage* Package : RealPackagesWithAddedSoftReferences)
		{
			SortAndUnique(Package->PackageStoreEntry.SoftPackageReferences);
		}
		for (const TPair<FPackageId, int32>& Injected : NewRefOnlyPackageIndexById)
		{
			SortAndUnique(ContainerTarget.RefOnlyPackages[Injected.Value].SoftPackageReferences);
		}
	}

private:
	/** The real package with this ID in this container, or null. */
	FCookedPackage* FindPackage(FPackageId PackageId) const
	{
		// ContainerTarget.Packages is sorted by GlobalPackageId before injection (SortContainerPackagesById).
		const int32 PackageIndex = Algo::BinarySearchBy(ContainerTarget.Packages, PackageId,
			[](const FCookedPackage* Package)
			{
				return Package->GlobalPackageId;
			});
		return PackageIndex != INDEX_NONE ? ContainerTarget.Packages[PackageIndex] : nullptr;
	}

	/** Where a package in this container keeps its soft references, whether it is real or injected; null if neither. */
	TArray<FPackageId>* FindSoftReferences(FPackageId PackageId) const
	{
		if (FCookedPackage* Package = FindPackage(PackageId))
		{
			return &Package->PackageStoreEntry.SoftPackageReferences;
		}
		if (const int32* InjectedIndex = NewRefOnlyPackageIndexById.Find(PackageId))
		{
			return &ContainerTarget.RefOnlyPackages[*InjectedIndex].SoftPackageReferences;
		}
		return nullptr;
	}

	const FIoStoreArguments& Arguments;
	const FPackageIdMap& AllCookedPackages;
	FContainerTargetSpec& ContainerTarget;
	// Index into ContainerTarget.RefOnlyPackages
	TMap<FPackageId, int32> NewRefOnlyPackageIndexById;
	// Real packages whose soft references the destructor must restore to sorted and unique.
	TSet<FCookedPackage*> RealPackagesWithAddedSoftReferences;
};

} // namespace

TArray<TUniquePtr<IIoStoreMiddleware>> CreateIoStoreMiddlewares()
{
	TArray<IIoStoreMiddlewareFactory*> Factories;
	{
		IModularFeatures::FScopedLockModularFeatureList ScopedLock;
		Factories = IModularFeatures::Get().GetModularFeatureImplementations<IIoStoreMiddlewareFactory>(
			IIoStoreMiddlewareFactory::GetModularFeatureName());
	}

	TArray<TUniquePtr<IIoStoreMiddleware>> Middlewares;
	Middlewares.Reserve(Factories.Num());
	for (const IIoStoreMiddlewareFactory* Factory : Factories)
	{
		TUniquePtr<IIoStoreMiddleware>& Middleware = Middlewares.Add_GetRef(Factory->CreateMiddleware());
		checkf(Middleware.IsValid(), TEXT("An IIoStoreMiddlewareFactory returned no middleware."));
	}
	return Middlewares;
}

TArray<FUtf8String> GatherMiddlewareOplogAttachmentKeys(const FIoStoreArguments& Arguments)
{
	TArray<FUtf8String> Keys;
	for (const TUniquePtr<IIoStoreMiddleware>& Middleware : Arguments.Middlewares)
	{
		Middleware->GetRequiredOplogAttachmentKeys(Keys);
	}
	return Keys;
}

TArray<FUtf8String> GatherMiddlewareOplogOpKeys(const FIoStoreArguments& Arguments)
{
	TArray<FUtf8String> Keys;
	for (const TUniquePtr<IIoStoreMiddleware>& Middleware : Arguments.Middlewares)
	{
		Middleware->GetRequiredOplogOpKeys(Arguments.DLCName, Keys);
	}
	return Keys;
}

void PostprocessWithModularFeatures(
	const FIoStoreArguments& Arguments,
	const FPackageIdMap& PackageIdMap,
	TConstArrayView<TUniquePtr<FContainerTargetSpec>> ContainerTargets)
{
	IOSTORE_CPU_SCOPE(PostprocessWithModularFeatures);

	UE_LOGF(LogIoStore, Display, "IO Store middlewares for this build: %d", Arguments.Middlewares.Num());

	if (Arguments.Middlewares.IsEmpty())
	{
		if (FParse::Param(FCommandLine::Get(), TEXT("RequireIoStoreMiddleware")))
		{
			UE_LOGF(LogIoStore, Fatal,
				"-RequireIoStoreMiddleware was specified but no IIoStoreMiddlewareFactory is registered.");
		}
		return;
	}

	int32 NumRefOnlyPackages = 0;
	for (const TUniquePtr<FContainerTargetSpec>& ContainerTarget : ContainerTargets)
	{
		if (!ContainerTarget->IoStoreWriter)
		{
			continue;
		}

		const int32 NumBefore = ContainerTarget->RefOnlyPackages.Num();
		FIoStoreReferenceEditor Editor(Arguments, PackageIdMap, *ContainerTarget);
		for (const TUniquePtr<IIoStoreMiddleware>& Middleware : Arguments.Middlewares)
		{
			Middleware->PostprocessGraph(Editor);
		}
		NumRefOnlyPackages += ContainerTarget->RefOnlyPackages.Num() - NumBefore;
	}

	UE_LOGF(LogIoStore, Display, "Injected %d reference-only package(s).", NumRefOnlyPackages);
}

} // namespace UE::IoStore::Private
