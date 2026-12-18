// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "VerseIoGraph.h"

#include "Containers/Set.h"
#include "VerseDefinitionPackageId.h"
#include "HAL/FileManager.h"
#include "Misc/StringBuilder.h"
#include "Serialization/CompactBinary.h"
#include "Serialization/CompactBinarySerialization.h"
#include "Serialization/CompactBinaryWriter.h"

namespace UE::Verse::IoStore
{

namespace
{

const FUtf8StringView FieldVersion = UTF8TEXTVIEW("version");
const FUtf8StringView FieldPackages = UTF8TEXTVIEW("packages");
const FUtf8StringView FieldNodes = UTF8TEXTVIEW("nodes");
const FUtf8StringView FieldPaths = UTF8TEXTVIEW("paths");
const FUtf8StringView FieldId = UTF8TEXTVIEW("id");
const FUtf8StringView FieldPath = UTF8TEXTVIEW("path");
const FUtf8StringView FieldAssets = UTF8TEXTVIEW("assets");
const FUtf8StringView FieldDefs = UTF8TEXTVIEW("defs");
const FUtf8StringView FieldAbsent = UTF8TEXTVIEW("absent");

/** Writes Values in ascending order, so the bytes do not depend on the order the producer added them in. */
void WriteSortedPackageIdArray(
	FCbWriter& Writer,
	FUtf8StringView Name,
	TConstArrayView<FPackageId> Values,
	TArray<FPackageId>& Scratch)
{
	if (Values.IsEmpty())
	{
		return;
	}
	Scratch.Reset();
	Scratch.Append(Values);
	Scratch.Sort();

	Writer.BeginArray(Name);
	for (const FPackageId Value : Scratch)
	{
		Writer.AddInteger(Value.Value());
	}
	Writer.EndArray();
}

bool ReadPackageIdArray(FCbFieldView Field, TArray<FPackageId>& OutValues, FString& OutError)
{
	if (!Field)
	{
		return true; // Absent means empty; only a present-but-wrong-typed field is an error.
	}
	if (!Field.IsArray())
	{
		OutError = TEXT("Expected an array.");
		return false;
	}
	for (FCbFieldView Element : Field)
	{
		if (!Element.IsInteger())
		{
			OutError = TEXT("Expected an array of integers.");
			return false;
		}
		// Zero is FPackageId's invalid value, so it can never be a real edge. Rejecting it here means a
		// truncated or partly-written manifest fails at the reader rather than injecting an edge to nothing.
		const uint64 Value = Element.AsUInt64();
		if (Value == 0)
		{
			OutError = TEXT("Expected an array of non-zero package IDs.");
			return false;
		}
		OutValues.Add(FPackageId::FromValue(Value));
	}
	return true;
}

/** Reads Object's 'id' field, which must be a package ID other than FPackageId's invalid value, 0. */
bool ReadId(const FCbObjectView& Object, const TCHAR* What, FPackageId& OutId, FString& OutError)
{
	FCbFieldView IdField = Object[FieldId];
	if (!IdField.IsInteger())
	{
		OutError = FString::Printf(TEXT("Manifest %s has no integer 'id' field."), What);
		return false;
	}
	const uint64 Value = IdField.AsUInt64();
	if (Value == 0)
	{
		OutError = FString::Printf(TEXT("Manifest %s has the invalid package ID 0."), What);
		return false;
	}
	OutId = FPackageId::FromValue(Value);
	return true;
}

bool ReadNodes(FCbFieldView NodesField, TArray<FGraphNode>& OutNodes, FString& OutError)
{
	if (!NodesField)
	{
		return true;
	}
	if (!NodesField.IsArray())
	{
		OutError = TEXT("Manifest field 'nodes' is not an array.");
		return false;
	}

	for (FCbFieldView NodeField : NodesField)
	{
		const FCbObjectView NodeObject = NodeField.AsObjectView();
		if (NodeField.HasError())
		{
			OutError = TEXT("Manifest field 'nodes' contains a non-object element.");
			return false;
		}

		FGraphNode& Node = OutNodes.AddDefaulted_GetRef();
		if (!ReadId(NodeObject, TEXT("node"), Node.Id, OutError))
		{
			return false;
		}

		FString FieldError;
		if (!ReadPackageIdArray(NodeObject[FieldAssets], Node.AssetPackages, FieldError))
		{
			OutError = FString::Printf(TEXT("Manifest node 0x%016llX has a malformed 'assets' field: %s"),
				Node.Id.Value(), *FieldError);
			return false;
		}
		if (!ReadPackageIdArray(NodeObject[FieldDefs], Node.Dependencies, FieldError))
		{
			OutError = FString::Printf(TEXT("Manifest node 0x%016llX has a malformed 'defs' field: %s"),
				Node.Id.Value(), *FieldError);
			return false;
		}
	}
	return true;
}

} // namespace

const FUtf8String& FGraph::DescribeId(FPackageId Id) const
{
	if (const FUtf8String* Path = DebugPaths.Find(Id))
	{
		return *Path;
	}
	// Not a failure: the paths table is optional, and an edge may point at a definition owned by a different,
	// separately published module, which this graph has no name for.
	static const FUtf8String Unnamed;
	return Unnamed;
}

bool FGraph::AddDefinition(const FReferenceId& Path, FPackageId& OutId, FString& OutError)
{
	const FPackageId Id = Path.CalculateReferenceOnlyPackageId();

	// The one place the canonical form is materialised, because DebugPaths stores it. Everything else works from the
	// ID, so this allocation is per distinct definition rather than per edge.
	TUtf8StringBuilder<256> Canonical;
	Path.AppendTo(Canonical);

	if (const FUtf8String* Existing = DebugPaths.Find(Id))
	{
		// Case-sensitively: UE's default string equality is Stricmp, which would treat a genuine hash collision
		// between two paths differing only in case as the same definition and skip the report below.
		if (!FUtf8StringView(*Existing).Equals(Canonical.ToView(), ESearchCase::CaseSensitive))
		{
			OutError = FString::Printf(TEXT("Verse definitions '%s' and '%s' hash to the same package ID 0x%016llX."),
				*WriteToString<256>(*Existing), *WriteToString<256>(Canonical.ToView()), Id.Value());
			return false;
		}
	}
	else
	{
		DebugPaths.Add(Id, FUtf8String(Canonical.ToView()));
	}

	OutId = Id;
	return true;
}

void FGraph::Save(FCbWriter& Writer) const
{
	Writer.BeginObject();
	Writer.AddInteger(FieldVersion, CurrentVersion);

	if (!Packages.IsEmpty())
	{
		// Byte-stability is a property of the format rather than a rule every producer has to remember: neither the
		// compiler's package order nor its node order is a promise.
		TArray<const FGraphPackage*> SortedPackages;
		SortedPackages.Reserve(Packages.Num());
		for (const FGraphPackage& Package : Packages)
		{
			SortedPackages.Add(&Package);
		}
		SortedPackages.Sort([](const FGraphPackage& A, const FGraphPackage& B) { return A.CookedPackageId < B.CookedPackageId; });

		TArray<const FGraphNode*> SortedNodes;
		TArray<FPackageId> Scratch;

		Writer.BeginArray(FieldPackages);
		for (const FGraphPackage* Package : SortedPackages)
		{
			Writer.BeginObject();
			Writer.AddInteger(FieldId, Package->CookedPackageId.Value());

			SortedNodes.Reset();
			for (const FGraphNode& Node : Package->Nodes)
			{
				SortedNodes.Add(&Node);
			}
			SortedNodes.Sort([](const FGraphNode& A, const FGraphNode& B) { return A.Id < B.Id; });

			Writer.BeginArray(FieldNodes);
			for (const FGraphNode* Node : SortedNodes)
			{
				Writer.BeginObject();
				Writer.AddInteger(FieldId, Node->Id.Value());
				WriteSortedPackageIdArray(Writer, FieldAssets, Node->AssetPackages, Scratch);
				WriteSortedPackageIdArray(Writer, FieldDefs, Node->Dependencies, Scratch);
				Writer.EndObject();
			}
			Writer.EndArray();

			Writer.EndObject();
		}
		Writer.EndArray();
	}

	if (!DebugPaths.IsEmpty())
	{
		// Sorted by ID so the file is byte-stable across runs; TMap iteration order is not.
		TArray<FPackageId> SortedIds;
		DebugPaths.GenerateKeyArray(SortedIds);
		SortedIds.Sort();

		Writer.BeginArray(FieldPaths);
		for (const FPackageId Id : SortedIds)
		{
			Writer.BeginObject();
			Writer.AddInteger(FieldId, Id.Value());
			Writer.AddString(FieldPath, DebugPaths[Id]);
			Writer.EndObject();
		}
		Writer.EndArray();
	}

	Writer.EndObject();
}

bool FGraph::Load(const FCbObjectView& Object, FGraph& OutGraph, FString& OutError)
{
	// Parsed into a local and moved out only on success: a reused OutGraph is replaced rather than appended to (which
	// would silently duplicate every node), and a failed parse leaves it as it was rather than half-filled.
	FGraph Graph;

	// Checked first: a tombstone has no version, and its reason is more useful than "no 'version' field".
	FString AbsentReason;
	if (IsAbsent(Object, AbsentReason))
	{
		OutError = FString::Printf(TEXT("No Verse reference graph was stored: %s"), *AbsentReason);
		return false;
	}

	FCbFieldView VersionField = Object[FieldVersion];
	if (!VersionField)
	{
		OutError = TEXT("Manifest has no 'version' field.");
		return false;
	}

	// Reject rather than read a subset. Compact binary would happily let us ignore fields a newer producer added, and
	// the failure mode of doing so here is a container that is missing edges but looks correct.
	const int32 Version = VersionField.AsInt32(MIN_int32);
	if (Version != CurrentVersion)
	{
		OutError = FString::Printf(
			TEXT("Manifest version %d is not supported (this build understands version %d)."),
			Version, CurrentVersion);
		return false;
	}

	if (FCbFieldView PackagesField = Object[FieldPackages])
	{
		if (!PackagesField.IsArray())
		{
			OutError = TEXT("Manifest field 'packages' is not an array.");
			return false;
		}

		for (FCbFieldView PackageField : PackagesField)
		{
			const FCbObjectView PackageObject = PackageField.AsObjectView();
			if (PackageField.HasError())
			{
				OutError = TEXT("Manifest field 'packages' contains a non-object element.");
				return false;
			}

			FGraphPackage& Package = Graph.Packages.AddDefaulted_GetRef();
			if (!ReadId(PackageObject, TEXT("package"), Package.CookedPackageId, OutError)
				|| !ReadNodes(PackageObject[FieldNodes], Package.Nodes, OutError))
			{
				return false;
			}
		}
	}

	// Diagnostics only, and deliberately optional: a manifest with the table stripped is valid and must load,
	// producing log messages that name IDs in hex instead of naming definitions.
	if (FCbFieldView PathsField = Object[FieldPaths])
	{
		if (!PathsField.IsArray())
		{
			OutError = TEXT("Manifest field 'paths' is not an array.");
			return false;
		}
		for (FCbFieldView PathEntryField : PathsField)
		{
			const FCbObjectView PathObject = PathEntryField.AsObjectView();
			if (PathEntryField.HasError())
			{
				OutError = TEXT("Manifest field 'paths' contains a non-object element.");
				return false;
			}

			FCbFieldView IdField = PathObject[FieldId];
			FCbFieldView PathField = PathObject[FieldPath];
			if (!IdField.IsInteger() || !PathField.IsString())
			{
				OutError = TEXT("Manifest 'paths' entry needs an integer 'id' and a string 'path'.");
				return false;
			}

			const uint64 IdValue = IdField.AsUInt64();
			if (IdValue == 0)
			{
				OutError = TEXT("Manifest 'paths' entry has the invalid package ID 0.");
				return false;
			}
			Graph.DebugPaths.Add(FPackageId::FromValue(IdValue), FUtf8String(PathField.AsString()));
		}
	}

	OutGraph = MoveTemp(Graph);
	return true;
}

void FGraph::SaveAbsent(FCbWriter& Writer, FStringView Reason)
{
	Writer.BeginObject();
	Writer.AddString(FieldAbsent, Reason);
	Writer.EndObject();
}

bool FGraph::IsAbsent(const FCbObjectView& Object, FString& OutReason)
{
	FCbFieldView AbsentField = Object[FieldAbsent];
	if (!AbsentField)
	{
		return false;
	}
	OutReason = FString(WriteToString<256>(AbsentField.AsString()).ToView());
	return true;
}

bool FGraph::SaveToFile(const FString& FilePath, FString& OutError) const
{
	FCbWriter Writer;
	Save(Writer);

	TUniquePtr<FArchive> Ar(IFileManager::Get().CreateFileWriter(*FilePath));
	if (!Ar)
	{
		OutError = FString::Printf(TEXT("Failed to open '%s' for writing."), *FilePath);
		return false;
	}

	SaveCompactBinary(*Ar, Writer.Save());
	Ar->Close();

	if (Ar->IsError())
	{
		OutError = FString::Printf(TEXT("Failed to write '%s'."), *FilePath);
		return false;
	}
	return true;
}

bool FGraph::LoadFromFile(const FString& FilePath, FGraph& OutGraph, FString& OutError)
{
	TUniquePtr<FArchive> Ar(IFileManager::Get().CreateFileReader(*FilePath));
	if (!Ar)
	{
		OutError = FString::Printf(TEXT("Failed to open '%s' for reading."), *FilePath);
		return false;
	}

	FCbField Field = LoadCompactBinary(*Ar);
	Ar->Close();

	const FCbObjectView Object = Field.AsObjectView();
	if (Field.HasError())
	{
		OutError = FString::Printf(TEXT("'%s' is not a compact binary object."), *FilePath);
		return false;
	}

	FString ParseError;
	if (!Load(Object, OutGraph, ParseError))
	{
		OutError = FString::Printf(TEXT("'%s': %s"), *FilePath, *ParseError);
		return false;
	}
	return true;
}

FName FGraph::GetOplogKey(FStringView DlcName)
{
	// Must not start with '/', which the oplog reserves for packages.
	if (DlcName.IsEmpty())
	{
		return FName(TEXT("Verse.ReferenceGraph"));
	}
	return FName(WriteToString<256>(TEXT("Verse.ReferenceGraph."), DlcName).ToView());
}

} // namespace UE::Verse::IoStore
