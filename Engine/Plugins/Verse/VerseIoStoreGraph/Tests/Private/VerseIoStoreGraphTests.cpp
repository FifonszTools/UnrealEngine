// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "TestHarness.h"

#include "Hash/xxhash.h"
#include "Memory/MemoryView.h"
#include "Misc/StringBuilder.h"
#include "Serialization/CompactBinary.h"
#include "Serialization/CompactBinaryWriter.h"
#include "Templates/Function.h"
#include "VerseClassReferenceAttachment.h"
#include "VerseDefinitionPackageId.h"
#include "VerseIoGraph.h"

namespace UE::Verse::IoStore
{
namespace
{

FUtf8String CanonicalKey(FStringView VPackageName, FStringView DecoratedName)
{
	return FReferenceId(VPackageName, DecoratedName).ToString();
}

/** UE's default string equality (and so ==) is case-insensitive, which would hide a wrongly folded scope path. */
bool EqualsExactly(FUtf8StringView Actual, FUtf8StringView Expected)
{
	return Actual.Equals(Expected, ESearchCase::CaseSensitive);
}

/**
 * Deliberately not sharing any code with FReferenceId (comparing the real implementation against itself) so the
 * test catches changes that will break inter-module references.
 */
FUtf8String ReferenceCanonicalForm(FStringView VPackageName, FStringView DecoratedName)
{
	TStringBuilder<256> Expected;
	for (const TCHAR Char : VPackageName)
	{
		Expected << TChar<TCHAR>::ToLower(Char);
	}
	Expected << TEXT(':');
	Expected << DecoratedName;

	// Converted in one piece, so there is no window boundary to split a code point at.
	TUtf8StringBuilder<256> Utf8;
	Utf8 << Expected.ToView();
	return FUtf8String(Utf8.ToView());
}

uint64 Id(FStringView VPackageName, FStringView DecoratedName)
{
	return FReferenceId(VPackageName, DecoratedName).CalculateReferenceOnlyPackageId().Value();
}

/** Longer than one folding window, so the golden hashes cover the streaming path and not just a short case. */
FString LongScopePath()
{
	TStringBuilder<256> ScopePath;
	for (int32 Index = 0; Index < 10; ++Index)
	{
		ScopePath << TEXTVIEW("MyModule.NestedScope.");
	}
	ScopePath << TEXTVIEW("Foo");
	return FString(ScopePath.ToView());
}

// U+1F600, which UTF-16 encodes as a surrogate pair: the shape a window boundary must not split.
constexpr TCHAR HighSurrogate = static_cast<TCHAR>(0xD83D);
constexpr TCHAR LowSurrogate = static_cast<TCHAR>(0xDE00);

} // namespace
} // namespace UE::Verse::IoStore

TEST_CASE_NAMED(
	FVerseDefinitionPackageIdTest,
	"Verse::IoStore::DefinitionPackageId",
	"[VerseIoStoreGraph]")
{
	using namespace UE::Verse::IoStore;

	SECTION("CanonicalKeyShape")
	{
		// The package half is folded, the Verse scope path is not. Compared case-sensitively, because == would
		// accept either answer - see EqualsExactly.
		CHECK(EqualsExactly(CanonicalKey(TEXTVIEW("MyLibrary"), TEXTVIEW("MyModule.Foo")),
			UTF8TEXTVIEW("mylibrary:MyModule.Foo")));
		// Digits, punctuation and the separator itself are untouched.
		CHECK(EqualsExactly(CanonicalKey(TEXTVIEW("A_1"), TEXTVIEW("B.C-2")), UTF8TEXTVIEW("a_1:B.C-2")));

		// Only ASCII is folded, so U+00C9 (LATIN CAPITAL LETTER E WITH ACUTE) passes through untouched, as its UTF-8
		// encoding, and cannot vary with locale or with a future revision of the Unicode case tables.
		constexpr TCHAR NonAsciiChars[] = { TEXT('A'), static_cast<TCHAR>(0x00C9), TEXT('\0') };
		constexpr UTF8CHAR ExpectedChars[] = { static_cast<UTF8CHAR>('a'), static_cast<UTF8CHAR>(0xC3),
			static_cast<UTF8CHAR>(0x89), static_cast<UTF8CHAR>(':'), static_cast<UTF8CHAR>('B'),
			static_cast<UTF8CHAR>(0) };
		CHECK(EqualsExactly(CanonicalKey(FStringView(NonAsciiChars, 2), TEXTVIEW("B")), FUtf8StringView(ExpectedChars, 5)));
	}

	SECTION("CaseFoldingIsAsymmetric")
	{
		// The package name reaches the producer as an FName.
		CHECK(Id(TEXTVIEW("MyLibrary"), TEXTVIEW("MyModule.Foo"))
			== Id(TEXTVIEW("MYLIBRARY"), TEXTVIEW("MyModule.Foo")));

		// Verse identifiers are case-sensitive.
		CHECK(Id(TEXTVIEW("MyLibrary"), TEXTVIEW("MyModule.Foo"))
			!= Id(TEXTVIEW("MyLibrary"), TEXTVIEW("MyModule.foo")));
	}

	SECTION("GoldenHashes")
	{
		// These pin the wire format.  A change here is not a test failure to be fixed by updating the numbers: it means
		// every already-published Library now derives different IDs than the cook that reads it, so the edges silently
		// stop joining up.  Only update these alongside a manifest version bump and a plan for the containers already
		// in the wild.
		auto CheckGolden = [](FStringView Package, FStringView ScopePath, uint64 Expected)
		{
			const uint64 Actual = Id(Package, ScopePath);
			CHECK_MESSAGE(
				FString::Printf(TEXT("Golden hash changed for '%s': expected 0x%016llX, got 0x%016llX"),
					*WriteToString<256>(CanonicalKey(Package, ScopePath)), Expected, Actual),
				Actual == Expected);
		};

		CheckGolden(TEXTVIEW("MyLibrary"), TEXTVIEW("MyModule.Foo"), 0xB09F103F1CB86225ull);
		CheckGolden(TEXTVIEW("MyLibrary"), TEXTVIEW("MyModule.Bar"), 0xADB4837780A2B9F1ull);
		CheckGolden(TEXTVIEW("mylibrary"), TEXTVIEW("mymodule.foo"), 0x3DCFABC0A6D4AE46ull);
		CheckGolden(TEXTVIEW(""), TEXTVIEW(""), 0xA4209686811DE3CCull);
		CheckGolden(TEXTVIEW("MyLibrary"), LongScopePath(), 0x8D31FAA758B2ADA1ull);
	}

	SECTION("CanonicalFormIsWhatGetsHashed")
	{
		const FReferenceId Path(TEXTVIEW("MyLibrary"), TEXTVIEW("MyModule.Foo"));
		const FUtf8String Preimage = Path.ToString();
		const uint64 Rehashed = FXxHash64::HashBuffer(MakeMemoryView(*Preimage, Preimage.Len())).Hash;
		CHECK(Rehashed == Path.CalculateReferenceOnlyPackageId().Value());
	}

	SECTION("MatchesReferenceImplementationAtEveryLength")
	{
		// The path is emitted through a fixed-size window that each consumer converts on its own, so a path whose length
		// straddles a window boundary - worst of all with a surrogate pair across it - is the shape that would break it.
		// Sweeping across two windows covers the boundary wherever it falls without hard-coding the window size.
		for (int32 Length = 0; Length < 160; ++Length)
		{
			TStringBuilder<256> PackageName;
			for (int32 Index = 0; Index < Length; ++Index)
			{
				// Mixed case so folding is exercised at every offset, not just in the first window.
				PackageName << static_cast<TCHAR>(Index % 2 ? 'A' + Index % 26 : 'a' + Index % 26);
			}
			// Lands at every offset as Length varies, including either side of each boundary.
			PackageName << HighSurrogate << LowSurrogate << TEXT('Z');

			// Long enough to outrun the window on its own, so both halves cross a boundary as Length varies.
			TStringBuilder<64> ScopePath;
			ScopePath << TEXTVIEW("MyModule.") << static_cast<TCHAR>(0x00C9) << HighSurrogate << LowSurrogate
				<< TEXTVIEW(".NestedScope.DeeplyNested.Foo");

			const FReferenceId Path(PackageName.ToView(), ScopePath.ToView());
			const FUtf8String Expected = ReferenceCanonicalForm(PackageName.ToView(), ScopePath.ToView());

			CHECK_MESSAGE(
				FString::Printf(TEXT("Canonical form diverged from the reference at package name length %d"), Length),
				EqualsExactly(Path.ToString(), Expected));

			// UE_LOG's %s goes through the TCHAR overload, so a diagnostic must name the same string the manifest carries.
			CHECK_MESSAGE(
				FString::Printf(TEXT("TCHAR form diverged from the reference at package name length %d"), Length),
				FString(WriteToString<256>(Path).ToView()).Equals(FString(Expected), ESearchCase::CaseSensitive));

			CHECK_MESSAGE(
				FString::Printf(TEXT("Streamed hash diverged from the reference at package name length %d"), Length),
				Path.CalculateReferenceOnlyPackageId().Value()
					== FXxHash64::HashBuffer(MakeMemoryView(*Expected, Expected.Len())).Hash);
		}
	}

	SECTION("AppendingDoesNotDisturbExistingBufferContents")
	{
		// AppendTo folds only what it writes. Appending into a builder that already holds upper-case text used to be
		// the case that could fold the caller's bytes too, back when folding was an in-place pass.
		TUtf8StringBuilder<256> Out;
		Out << UTF8TEXTVIEW("KEEP-ME:");
		FReferenceId(TEXTVIEW("MyLibrary"), TEXTVIEW("MyModule.Foo")).AppendTo(Out);
		CHECK(EqualsExactly(Out.ToView(), UTF8TEXTVIEW("KEEP-ME:mylibrary:MyModule.Foo")));
	}

	SECTION("TcharAndUtf8BuildersAgree")
	{
		// UE_LOG's %s goes through the TCHAR overload, so a diagnostic must name the same string the manifest carries
		// rather than a differently-converted one.  (Non-ASCII is covered by MatchesReferenceImplementationAtEveryLength.)
		const FReferenceId Path(TEXTVIEW("MyLibrary"), TEXTVIEW("MyModule.Foo"));
		CHECK(FString(WriteToString<256>(Path).ToView())
			.Equals(FString(Path.ToString()), ESearchCase::CaseSensitive));
	}
}

TEST_CASE_NAMED(
	FGraphTest,
	"Verse::IoStore::ReferenceGraphManifest",
	"[VerseIoStoreGraph]")
{
	using namespace UE::Verse::IoStore;

	const FReferenceId FooPath(TEXTVIEW("MyLibrary"), TEXTVIEW("MyModule.Foo"));
	const FReferenceId BarPath(TEXTVIEW("MyLibrary"), TEXTVIEW("MyModule.Bar"));
	const FPackageId FooId = FooPath.CalculateReferenceOnlyPackageId();
	const FPackageId BarId = BarPath.CalculateReferenceOnlyPackageId();
	const FPackageId CookedPackageId = FPackageId::FromName(FName(TEXT("/MyLibrary/_Verse")));
	const FPackageId SomeAssetId = FPackageId::FromName(FName(TEXT("/Game/SomeAsset")));

	auto MakeManifest = [&]
	{
		FGraph Manifest;

		FGraphPackage& Package = Manifest.Packages.AddDefaulted_GetRef();
		Package.CookedPackageId = CookedPackageId;

		FGraphNode& Foo = Package.Nodes.AddDefaulted_GetRef();
		Foo.Id = FooId;
		Foo.AssetPackages.Add(SomeAssetId);
		Foo.Dependencies.Add(BarId);

		FGraphNode& Bar = Package.Nodes.AddDefaulted_GetRef();
		Bar.Id = BarId;

		Manifest.DebugPaths.Add(FooId, FooPath.ToString());
		Manifest.DebugPaths.Add(BarId, BarPath.ToString());

		return Manifest;
	};

	// Save writes nodes in ID order, not build order, so a read-back graph is searched rather than indexed.
	auto FindNode = [](const FGraph& Graph, FPackageId Id) -> const FGraphNode*
	{
		for (const FGraphPackage& Package : Graph.Packages)
		{
			if (const FGraphNode* Node = Package.Nodes.FindByPredicate([Id](const FGraphNode& Node) { return Node.Id == Id; }))
			{
				return Node;
			}
		}
		return nullptr;
	};

	auto SaveToField = [](const FGraph& Graph) -> FCbField
	{
		FCbWriter Writer;
		Graph.Save(Writer);
		return Writer.Save();
	};

	// Writes a one-package manifest, letting each test corrupt just the part it is about.
	auto WriteOnePackage = [](TFunctionRef<void(FCbWriter&)> WritePackageBody)
	{
		FCbWriter Writer;
		Writer.BeginObject();
		Writer.AddInteger(UTF8TEXTVIEW("version"), FGraph::CurrentVersion);
		Writer.BeginArray(UTF8TEXTVIEW("packages"));
		Writer.BeginObject();
		WritePackageBody(Writer);
		Writer.EndObject();
		Writer.EndArray();
		Writer.EndObject();
		return Writer.Save();
	};

	// Writes a one-node manifest, letting each test corrupt just the part it is about.
	auto WriteOneNode = [&WriteOnePackage, CookedPackageId](TFunctionRef<void(FCbWriter&)> WriteNodeBody)
	{
		return WriteOnePackage([CookedPackageId, WriteNodeBody](FCbWriter& Writer)
		{
			Writer.AddInteger(UTF8TEXTVIEW("id"), CookedPackageId.Value());
			Writer.BeginArray(UTF8TEXTVIEW("nodes"));
			Writer.BeginObject();
			WriteNodeBody(Writer);
			Writer.EndObject();
			Writer.EndArray();
		});
	};

	SECTION("RoundTrip")
	{
		const FGraph Written = MakeManifest();

		FCbWriter Writer;
		Written.Save(Writer);
		FCbField Field = Writer.Save();

		FGraph Read;
		FString Error;
		REQUIRE(FGraph::Load(Field.AsObjectView(), Read, Error));

		REQUIRE(Read.Packages.Num() == 1);
		CHECK(Read.Packages[0].CookedPackageId == CookedPackageId);
		REQUIRE(Read.NumNodes() == 2);
		const FGraphNode* Foo = FindNode(Read, FooId);
		const FGraphNode* Bar = FindNode(Read, BarId);
		REQUIRE(Foo != nullptr);
		REQUIRE(Bar != nullptr);
		CHECK(Foo->AssetPackages == TArray<FPackageId>{ SomeAssetId });
		CHECK(Foo->Dependencies == TArray<FPackageId>{ BarId });
		CHECK(Bar->AssetPackages.IsEmpty());
		CHECK(Bar->Dependencies.IsEmpty());

		REQUIRE(Read.DebugPaths.Num() == 2);
		CHECK(EqualsExactly(Read.DebugPaths.FindRef(FooId), UTF8TEXTVIEW("mylibrary:MyModule.Foo")));
		CHECK(EqualsExactly(Read.DebugPaths.FindRef(BarId), UTF8TEXTVIEW("mylibrary:MyModule.Bar")));
	}

	SECTION("DescribeIdNamesKnownIdsAndIsEmptyOtherwise")
	{
		const FGraph Manifest = MakeManifest();

		CHECK(Manifest.DescribeId(FooId).Equals(FUtf8String(UTF8TEXTVIEW("mylibrary:MyModule.Foo")), ESearchCase::CaseSensitive));
		// An edge into a separately published module is not in this manifest's paths table, and that is normal.
		const FPackageId Unknown =
			FReferenceId(TEXTVIEW("OtherLibrary"), TEXTVIEW("M.Baz")).CalculateReferenceOnlyPackageId();
		CHECK(Manifest.DescribeId(Unknown).IsEmpty());
	}

	SECTION("PathsTableIsOptional")
	{
		// The graph is what matters; the paths table only makes diagnostics readable. A manifest with it stripped
		// must load and behave identically, which is what lets a future interning system replace it outright.
		FGraph Written = MakeManifest();
		Written.DebugPaths.Empty();

		FCbWriter Writer;
		Written.Save(Writer);
		FCbField Field = Writer.Save();

		FGraph Read;
		FString Error;
		REQUIRE(FGraph::Load(Field.AsObjectView(), Read, Error));

		REQUIRE(Read.NumNodes() == 2);
		const FGraphNode* Foo = FindNode(Read, FooId);
		REQUIRE(Foo != nullptr);
		CHECK(Foo->Dependencies == TArray<FPackageId>{ BarId });
		CHECK(Read.DebugPaths.IsEmpty());
		CHECK(Read.DescribeId(FooId).IsEmpty());
	}

	SECTION("SaveIsIndependentOfBuildOrder")
	{
		// The producer adds nodes and edges in whatever order the compiler hands them over, which is not a promise.
		// Two builds of the same content must still produce the same bytes.
		const FPackageId AssetA = FPackageId::FromName(FName(TEXT("/Game/AssetA")));
		const FPackageId AssetB = FPackageId::FromName(FName(TEXT("/Game/AssetB")));
		const FPackageId AssetsCookedPackageId = FPackageId::FromName(FName(TEXT("/MyLibrary/_Verse/Assets")));

		FGraph Forward;
		{
			FGraphPackage& Package = Forward.Packages.AddDefaulted_GetRef();
			Package.CookedPackageId = CookedPackageId;
			FGraphNode& Foo = Package.Nodes.AddDefaulted_GetRef();
			Foo.Id = FooId;
			Foo.AssetPackages = { AssetA, AssetB };
			Foo.Dependencies = { BarId, FooId };
			Package.Nodes.AddDefaulted_GetRef().Id = BarId;
			Forward.Packages.AddDefaulted_GetRef().CookedPackageId = AssetsCookedPackageId;
		}

		FGraph Reversed;
		{
			Reversed.Packages.AddDefaulted_GetRef().CookedPackageId = AssetsCookedPackageId;
			FGraphPackage& Package = Reversed.Packages.AddDefaulted_GetRef();
			Package.CookedPackageId = CookedPackageId;
			Package.Nodes.AddDefaulted_GetRef().Id = BarId;
			FGraphNode& Foo = Package.Nodes.AddDefaulted_GetRef();
			Foo.Id = FooId;
			Foo.AssetPackages = { AssetB, AssetA };
			Foo.Dependencies = { FooId, BarId };
		}

		CHECK(SaveToField(Forward).GetHash() == SaveToField(Reversed).GetHash());
	}

	SECTION("LoadReplacesExistingContents")
	{
		// Loading into a graph that already held these nodes used to append, silently duplicating every node.
		FCbField Field = SaveToField(MakeManifest());

		FGraph Read;
		FString Error;
		REQUIRE(FGraph::Load(Field.AsObjectView(), Read, Error));
		Read.DebugPaths.Add(FPackageId::FromValue(42), FUtf8String(UTF8TEXTVIEW("stale:Entry")));

		REQUIRE(FGraph::Load(Field.AsObjectView(), Read, Error));
		CHECK(Read.NumNodes() == 2);
		CHECK(Read.DebugPaths.Num() == 2);
		CHECK(Read.DescribeId(FPackageId::FromValue(42)).IsEmpty());
	}

	SECTION("FailedLoadLeavesTheGraphUnchanged")
	{
		FCbField Field = WriteOnePackage([CookedPackageId, BarId](FCbWriter& Writer)
		{
			Writer.AddInteger(UTF8TEXTVIEW("id"), CookedPackageId.Value());
			Writer.BeginArray(UTF8TEXTVIEW("nodes"));
			Writer.BeginObject();
			Writer.AddInteger(UTF8TEXTVIEW("id"), BarId.Value());
			Writer.EndObject();
			Writer.BeginObject();
			Writer.AddInteger(UTF8TEXTVIEW("id"), uint64(0)); // Rejected only after the first node has been parsed.
			Writer.EndObject();
			Writer.EndArray();
		});

		FGraph Graph = MakeManifest();
		FString Error;
		CHECK(!FGraph::Load(Field.AsObjectView(), Graph, Error));
		CHECK(Graph.NumNodes() == 2);
		CHECK(FindNode(Graph, FooId) != nullptr);
		CHECK(Graph.DebugPaths.Num() == 2);
	}

	SECTION("AddDefinitionRecordsTheCanonicalPathOnce")
	{
		FGraph Graph;
		FPackageId Id;
		FString Error;

		REQUIRE(Graph.AddDefinition(FooPath, Id, Error));
		CHECK(Id == FooId);
		CHECK(Graph.DescribeId(FooId).Equals(FooPath.ToString(), ESearchCase::CaseSensitive));

		// Every edge to a definition interns it again; that must neither fail nor grow the table.
		FPackageId Again;
		REQUIRE(Graph.AddDefinition(FooPath, Again, Error));
		CHECK(Again == FooId);
		CHECK(Graph.DebugPaths.Num() == 1);
	}

	SECTION("AddDefinitionAcceptsPackageNameCaseVariants")
	{
		// Package names fold, so two spellings of one package are one definition, not a collision.
		FGraph Graph;
		FPackageId First;
		FPackageId Second;
		FString Error;

		REQUIRE(Graph.AddDefinition(FooPath, First, Error));
		REQUIRE(Graph.AddDefinition(FReferenceId(TEXTVIEW("MYLIBRARY"), TEXTVIEW("MyModule.Foo")), Second, Error));
		CHECK(First == Second);
		CHECK(Graph.DebugPaths.Num() == 1);
	}

	SECTION("AddDefinitionRejectsAHashCollision")
	{
		// A real XXH3 collision cannot be constructed on demand, so plant a different path at Foo's ID: that is
		// exactly the state a collision would leave the table in.
		FGraph Graph;
		Graph.DebugPaths.Add(FooId, BarPath.ToString());

		FPackageId Id;
		FString Error;
		CHECK(!Graph.AddDefinition(FooPath, Id, Error));
		CHECK(!Error.IsEmpty());
		CHECK(Graph.DescribeId(FooId).Equals(BarPath.ToString(), ESearchCase::CaseSensitive));
	}

	SECTION("EmptyRoundTrip")
	{
		FCbWriter Writer;
		FGraph().Save(Writer);
		FCbField Field = Writer.Save();

		FGraph Read;
		FString Error;
		CHECK(FGraph::Load(Field.AsObjectView(), Read, Error));
		CHECK(Read.IsEmpty());
	}

	SECTION("TombstoneIsNotAGraph")
	{
		// Written in place of a graph to hide one an earlier incremental cook stored. Unlike an empty graph, which
		// loads (above), it must fail - carrying its reason - and leave the graph untouched.
		FCbWriter Writer;
		FGraph::SaveAbsent(Writer, TEXT("built nothing"));
		FCbField Field = Writer.Save();

		FGraph Graph = MakeManifest();
		FString Error;
		CHECK(!FGraph::Load(Field.AsObjectView(), Graph, Error));
		CHECK(Error.Contains(TEXT("built nothing")));
		CHECK(Graph.NumNodes() == 2);

		// The container build tells the two apart: a tombstone is the producer deliberately storing nothing, not lost
		// edges.
		FString Reason;
		CHECK(FGraph::IsAbsent(Field.AsObjectView(), Reason));
		CHECK(Reason.Equals(TEXT("built nothing"), ESearchCase::CaseSensitive));
		CHECK(!FGraph::IsAbsent(SaveToField(MakeManifest()).AsObjectView(), Reason));
	}

	SECTION("UnknownVersionIsRejected")
	{
		FCbWriter Writer;
		Writer.BeginObject();
		Writer.AddInteger(UTF8TEXTVIEW("version"), FGraph::CurrentVersion + 1);
		Writer.EndObject();
		FCbField Field = Writer.Save();

		FGraph Read;
		FString Error;
		CHECK(!FGraph::Load(Field.AsObjectView(), Read, Error));
		CHECK(!Error.IsEmpty());
	}

	SECTION("MissingVersionIsRejected")
	{
		FCbWriter Writer;
		Writer.BeginObject();
		Writer.BeginArray(UTF8TEXTVIEW("packages"));
		Writer.EndArray();
		Writer.EndObject();
		FCbField Field = Writer.Save();

		FGraph Read;
		FString Error;
		CHECK(!FGraph::Load(Field.AsObjectView(), Read, Error));
	}

	SECTION("UnknownFieldsWithinAKnownVersionAreSkipped")
	{
		FCbWriter Writer;
		Writer.BeginObject();
		Writer.AddInteger(UTF8TEXTVIEW("version"), FGraph::CurrentVersion);
		Writer.AddString(UTF8TEXTVIEW("somethingnewer"), UTF8TEXTVIEW("ignore me"));
		Writer.BeginArray(UTF8TEXTVIEW("packages"));
		Writer.BeginObject();
		Writer.AddInteger(UTF8TEXTVIEW("id"), CookedPackageId.Value());
		Writer.AddInteger(UTF8TEXTVIEW("alsonewer"), 7);
		Writer.BeginArray(UTF8TEXTVIEW("nodes"));
		Writer.BeginObject();
		Writer.AddInteger(UTF8TEXTVIEW("id"), FooId.Value());
		Writer.AddInteger(UTF8TEXTVIEW("newesttoo"), 8);
		Writer.EndObject();
		Writer.EndArray();
		Writer.EndObject();
		Writer.EndArray();
		Writer.EndObject();
		FCbField Field = Writer.Save();

		FGraph Read;
		FString Error;
		REQUIRE(FGraph::Load(Field.AsObjectView(), Read, Error));
		REQUIRE(Read.Packages.Num() == 1);
		REQUIRE(Read.Packages[0].Nodes.Num() == 1);
		CHECK(Read.Packages[0].Nodes[0].Id == FooId);
	}

	SECTION("PackageWithoutAValidIdIsRejected")
	{
		// The container build places a package's nodes, and removes soft references, by this ID; without one there is
		// nowhere to put them.
		FGraph Read;
		FString Error;
		CHECK(!FGraph::Load(WriteOnePackage([](FCbWriter&) {}).AsObjectView(), Read, Error));
		CHECK(!FGraph::Load(WriteOnePackage([](FCbWriter& Writer)
		{
			Writer.AddInteger(UTF8TEXTVIEW("id"), uint64(0));
		}).AsObjectView(), Read, Error));
	}

	SECTION("MalformedFieldIsRejected")
	{
		FCbField Field = WriteOneNode([FooId](FCbWriter& Writer)
		{
			Writer.AddInteger(UTF8TEXTVIEW("id"), FooId.Value());
			Writer.AddInteger(UTF8TEXTVIEW("assets"), 3); // Should be an array of integers.
		});

		FGraph Read;
		FString Error;
		CHECK(!FGraph::Load(Field.AsObjectView(), Read, Error));
	}

	SECTION("NodeWithoutAnIdIsRejected")
	{
		FCbField Field = WriteOneNode([](FCbWriter& Writer)
		{
			Writer.AddString(UTF8TEXTVIEW("path"), UTF8TEXTVIEW("mylibrary:mymodule.foo"));
		});

		FGraph Read;
		FString Error;
		CHECK(!FGraph::Load(Field.AsObjectView(), Read, Error));
	}

	SECTION("ZeroIdIsRejected")
	{
		// 0 is FPackageId's invalid value, so it can only come from a truncated or corrupt file. Accepting it
		// would inject a reference-only package that no container can ever resolve.
		FCbField NodeField = WriteOneNode([](FCbWriter& Writer)
		{
			Writer.AddInteger(UTF8TEXTVIEW("id"), uint64(0));
		});

		FGraph ReadNode;
		FString NodeError;
		CHECK(!FGraph::Load(NodeField.AsObjectView(), ReadNode, NodeError));

		FCbField EdgeField = WriteOneNode([FooId](FCbWriter& Writer)
		{
			Writer.AddInteger(UTF8TEXTVIEW("id"), FooId.Value());
			Writer.BeginArray(UTF8TEXTVIEW("defs"));
			Writer.AddInteger(uint64(0));
			Writer.EndArray();
		});

		FGraph ReadEdge;
		FString EdgeError;
		CHECK(!FGraph::Load(EdgeField.AsObjectView(), ReadEdge, EdgeError));
	}

	SECTION("MalformedPathsEntryIsRejected")
	{
		FCbWriter Writer;
		Writer.BeginObject();
		Writer.AddInteger(UTF8TEXTVIEW("version"), FGraph::CurrentVersion);
		Writer.BeginArray(UTF8TEXTVIEW("paths"));
		Writer.BeginObject();
		Writer.AddInteger(UTF8TEXTVIEW("id"), FooId.Value());
		// Missing the 'path' string.
		Writer.EndObject();
		Writer.EndArray();
		Writer.EndObject();
		FCbField Field = Writer.Save();

		FGraph Read;
		FString Error;
		CHECK(!FGraph::Load(Field.AsObjectView(), Read, Error));
	}

	SECTION("OplogKeyDependsOnDlcName")
	{
		// Compared as strings, case-sensitively: FName equality ignores case, and the key reaches the oplog as text.
		CHECK(FGraph::GetOplogKey(FStringView()).ToString().Equals(TEXT("Verse.ReferenceGraph"), ESearchCase::CaseSensitive));
		CHECK(FGraph::GetOplogKey(TEXT("MyGfp")).ToString().Equals(TEXT("Verse.ReferenceGraph.MyGfp"), ESearchCase::CaseSensitive));
		CHECK(!FGraph::GetOplogKey(TEXT("MyGfp")).ToString().StartsWith(TEXT("/")));
	}
}

TEST_CASE_NAMED(
	FVerseClassReferenceAttachmentTest,
	"Verse::IoStore::ClassReferenceAttachment",
	"[VerseIoStoreGraph]")
{
	using namespace UE::Verse::IoStore;

	const FPackageId TokenA = FPackageId::FromValue(0x1111'1111'1111'1111ull);
	const FPackageId TokenB = FPackageId::FromValue(0x2222'2222'2222'2222ull);
	const FPackageId TokenC = FPackageId::FromValue(0xFFFF'FFFF'FFFF'FFFFull);

	SECTION("KeyIsExactlyTheAgreedString")
	{
		// The cook writes the field under this name and the container build reads it by it; a change is not a compile
		// error but an attachment nobody reads. CaseSensitive, because FUtf8StringView's == ignores case.
		CHECK(GetVerseClassReferenceAttachmentKey().Equals(UTF8TEXTVIEW("verse.classrefs"), ESearchCase::CaseSensitive));
		CHECK(GetVerseClassReferenceAttachmentKeyName() == FName(TEXT("verse.classrefs")));
	}

	SECTION("RoundTrip")
	{
		const TArray<FPackageId> Written{ TokenA, TokenB, TokenC };

		TArray<FPackageId> Read;
		REQUIRE(DecodeVerseClassReferenceAttachment(EncodeVerseClassReferenceAttachment(Written), Read));
		CHECK(Read == Written);
	}

	SECTION("EncodingIsCanonicalRegardlessOfInputOrderOrDuplicates")
	{
		const FCbObject Ascending = EncodeVerseClassReferenceAttachment(TArray<FPackageId>{ TokenA, TokenB, TokenC });
		const FCbObject Shuffled =
			EncodeVerseClassReferenceAttachment(TArray<FPackageId>{ TokenC, TokenA, TokenB, TokenA });

		CHECK(Ascending.GetHash() == Shuffled.GetHash());

		TArray<FPackageId> Read;
		REQUIRE(DecodeVerseClassReferenceAttachment(Shuffled, Read));
		CHECK(Read == TArray<FPackageId>{ TokenA, TokenB, TokenC });
	}

	SECTION("EmptyListRoundTrips")
	{
		TArray<FPackageId> Read{ TokenA };
		CHECK(DecodeVerseClassReferenceAttachment(EncodeVerseClassReferenceAttachment(TArray<FPackageId>{}), Read));
		CHECK(Read.IsEmpty());
	}

	SECTION("NullAttachmentIsRejected")
	{
		// What the container build gets for most packages.
		TArray<FPackageId> Read;
		CHECK(!DecodeVerseClassReferenceAttachment(FCbObject(), Read));
	}

	SECTION("MissingOrMistypedArrayIsRejected")
	{
		TArray<FPackageId> Read;

		FCbWriter NoArray;
		NoArray.BeginObject();
		NoArray.AddInteger(UTF8TEXTVIEW("somethingelse"), 1);
		NoArray.EndObject();
		CHECK(!DecodeVerseClassReferenceAttachment(NoArray.Save().AsObject(), Read));

		FCbWriter NotAnArray;
		NotAnArray.BeginObject();
		NotAnArray.AddInteger(UTF8TEXTVIEW("nodes"), 7);
		NotAnArray.EndObject();
		CHECK(!DecodeVerseClassReferenceAttachment(NotAnArray.Save().AsObject(), Read));
	}

	SECTION("ZeroTokenIsRejectedRatherThanSkipped")
	{
		FCbWriter Writer;
		Writer.BeginObject();
		Writer.BeginArray(UTF8TEXTVIEW("nodes"));
		Writer << TokenA.Value();
		Writer << uint64(0);
		Writer.EndArray();
		Writer.EndObject();

		TArray<FPackageId> Read{ TokenB };
		CHECK(!DecodeVerseClassReferenceAttachment(Writer.Save().AsObject(), Read));
		CHECK(Read.IsEmpty());
	}
}
