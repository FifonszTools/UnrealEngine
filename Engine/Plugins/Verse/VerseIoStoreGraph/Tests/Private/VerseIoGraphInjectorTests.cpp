// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "TestHarness.h"

#include "Algo/Unique.h"
#include "Containers/Map.h"
#include "IoStoreMiddleware.h"
#include "Misc/StringBuilder.h"
#include "Serialization/CompactBinary.h"
#include "Serialization/CompactBinaryWriter.h"
#include "VerseDefinitionPackageId.h"
#include "VerseIoGraph.h"
#include "VerseIoGraphInjector.h"

namespace UE::Verse::IoStore
{
namespace
{

/**
 * One container, held as plain maps: the real packages with their soft references as the build left them before
 * middleware, the reference-only packages middleware adds, and the graph op the cook stored.
 */
class FFakeReferenceEditor final : public IIoStoreReferenceEditor
{
public:
	TMap<FPackageId, TArray<FPackageId>> RealPackages;
	TMap<FPackageId, TArray<FPackageId>> RefOnlyPackages;
	FCbObject GraphOp;

private:
	/**
	 * A package's soft references, real or reference-only; null if it is in neither. Const-ness follows This.  Defined
	 * before its callers because they need its deduced return type.
	 */
	template <typename SelfType>
	static auto* Find(SelfType& This, FPackageId PackageId)
	{
		auto* Real = This.RealPackages.Find(PackageId);
		return Real ? Real : This.RefOnlyPackages.Find(PackageId);
	}

public:
	virtual FIoContainerId GetContainerId() const override
	{
		return FIoContainerId();
	}

	virtual FName GetContainerName() const override
	{
		return FName(TEXT("FakeContainer"));
	}

	virtual void EnumerateOplogAttachments(
		FUtf8StringView AttachmentKey,
		TFunctionRef<bool(FPackageId PackageId, const FCbObject& Attachment)> Visitor) const override
	{
	}

	virtual const FCbObject& GetOplogAttachment(FPackageId PackageId, FUtf8StringView AttachmentKey) const override
	{
		return NullObject;
	}

	virtual const FCbObject& GetOplogOp(FUtf8StringView OpKey) const override
	{
		const bool bIsGraphKey = OpKey == WriteToUtf8String<256>(FGraph::GetOplogKey(DlcName)).ToView();
		return bIsGraphKey ? GraphOp : NullObject;
	}

	virtual const FString& GetCookedDirectory() const override
	{
		return CookedDirectory;
	}

	virtual const FString& GetDlcName() const override
	{
		return DlcName;
	}

	virtual void AddReferenceOnlyPackage(FPackageId PackageId, TConstArrayView<FPackageId> SoftReferences) override
	{
		RefOnlyPackages.FindOrAdd(PackageId).Append(SoftReferences);
	}

	virtual void ReserveReferenceOnlyPackages(int32 NumToAdd) override
	{
	}

	virtual void AddSoftReferences(FPackageId PackageId, TConstArrayView<FPackageId> SoftReferences) override
	{
		if (TArray<FPackageId>* Target = Find(*this, PackageId))
		{
			Target->Append(SoftReferences);
		}
	}

	virtual TOptional<TConstArrayView<FPackageId>> GetSoftReferences(FPackageId PackageId) const override
	{
		if (const TArray<FPackageId>* SoftReferences = Find(*this, PackageId))
		{
			return TConstArrayView<FPackageId>(*SoftReferences);
		}
		return {};
	}

	virtual bool IsCookedPackage(FPackageId PackageId) const override
	{
		// The fake build has just this one container.
		return RealPackages.Contains(PackageId);
	}

	virtual void RemoveSoftReferences(FPackageId PackageId, TConstArrayView<FPackageId> SoftReferences) override
	{
		if (TArray<FPackageId>* Target = Find(*this, PackageId))
		{
			Target->RemoveAll([SoftReferences](FPackageId Ref) { return SoftReferences.Contains(Ref); });
		}
	}

private:
	inline static const FCbObject NullObject;
	FString CookedDirectory;
	FString DlcName = TEXT("MyLibrary");
};

/** The real editor sorts and deduplicates after middleware runs, so compare that way too. */
TArray<FPackageId> Canonical(TArray<FPackageId> Ids)
{
	Ids.Sort();
	Ids.SetNum(Algo::Unique(Ids));
	return Ids;
}

FCbObject SaveGraph(const FGraph& Graph)
{
	FCbWriter Writer;
	Graph.Save(Writer);
	return Writer.Save().AsObject();
}

FPackageId PackageId(const TCHAR* Name)
{
	return FPackageId::FromName(FName(Name));
}

} // namespace
} // namespace UE::Verse::IoStore

TEST_CASE_NAMED(
	FGraphInjectorTest,
	"Verse::IoStore::GraphInjector",
	"[VerseIoStoreGraph]")
{
	using namespace UE::Verse::IoStore;

	const FPackageId CookedPackageId = PackageId(TEXT("/MyLibrary/_Verse"));
	const FPackageId CookedAssetId = PackageId(TEXT("/MyLibrary/CookedAsset"));
	const FPackageId UncookedAssetId = PackageId(TEXT("/MyLibrary/UncookedAsset"));
	const FPackageId UnrelatedRefId = PackageId(TEXT("/MyLibrary/NotInTheGraph"));
	const FPackageId RedirectorId = PackageId(TEXT("/MyLibrary/OldName"));
	const FPackageId FooId = FReferenceId(TEXTVIEW("MyLibrary"), TEXTVIEW("MyModule.Foo")).CalculateReferenceOnlyPackageId();
	const FPackageId BarId = FReferenceId(TEXTVIEW("MyLibrary"), TEXTVIEW("MyModule.Bar")).CalculateReferenceOnlyPackageId();
	const FPackageId AliasId = FReferenceId(TEXTVIEW("MyLibrary"), TEXTVIEW("OldName_asset")).CalculateReferenceOnlyPackageId();

	// Foo uses both assets and calls Bar; Bar uses only the asset the cook left out; the alias names its redirector.
	FGraph Graph;
	FGraphPackage& Package = Graph.Packages.AddDefaulted_GetRef();
	Package.CookedPackageId = CookedPackageId;
	FGraphNode& Foo = Package.Nodes.AddDefaulted_GetRef();
	Foo.Id = FooId;
	Foo.AssetPackages = { CookedAssetId, UncookedAssetId };
	Foo.Dependencies = { BarId };
	FGraphNode& Bar = Package.Nodes.AddDefaulted_GetRef();
	Bar.Id = BarId;
	Bar.AssetPackages = { UncookedAssetId };
	FGraphNode& Alias = Package.Nodes.AddDefaulted_GetRef();
	Alias.Id = AliasId;
	Alias.AssetPackages = { RedirectorId };

	// What the build hands middleware: the cook left UncookedAsset out, so the reference to it was already trimmed.
	// It cooked the redirector, but its save made the Verse package reference the redirector's destination instead.
	FFakeReferenceEditor Editor;
	Editor.GraphOp = SaveGraph(Graph);
	Editor.RealPackages.Add(CookedPackageId, { CookedAssetId, UnrelatedRefId });
	Editor.RealPackages.Add(RedirectorId, {});

	{
		FGraphInjector Injector;
		Injector.PostprocessGraph(Editor);
	}

	SECTION("AssetReferencesTheCookTrimmedAreNotReintroduced")
	{
		REQUIRE(Editor.RefOnlyPackages.Contains(FooId));
		CHECK(Canonical(Editor.RefOnlyPackages[FooId]) == Canonical({ CookedAssetId, BarId }));
	}

	SECTION("NodeWhoseAssetsWereAllTrimmedIsStillInjected")
	{
		// Foo depends on Bar, so Bar must exist even with nothing left to reference.
		REQUIRE(Editor.RefOnlyPackages.Contains(BarId));
		CHECK(Editor.RefOnlyPackages[BarId].IsEmpty());
	}

	SECTION("CookedRedirectorTheCookedPackageDoesNotReferenceIsKept")
	{
		REQUIRE(Editor.RefOnlyPackages.Contains(AliasId));
		CHECK(Editor.RefOnlyPackages[AliasId] == TArray<FPackageId>{ RedirectorId });
	}

	SECTION("MovedAssetsLeaveTheCookedPackageAndOthersStay")
	{
		CHECK(Canonical(Editor.RealPackages[CookedPackageId]) == Canonical({ UnrelatedRefId }));
	}
}
