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
const FUtf8StringView FieldNodes = UTF8TEXTVIEW("nodes");
const FUtf8StringView FieldPaths = UTF8TEXTVIEW("paths");
const FUtf8StringView FieldId = UTF8TEXTVIEW("id");
const FUtf8StringView FieldPath = UTF8TEXTVIEW("path");
const FUtf8StringView FieldAssetPackages = UTF8TEXTVIEW("assetpackages");
const FUtf8StringView FieldDefs = UTF8TEXTVIEW("defs");
const FUtf8StringView FieldAbsent = UTF8TEXTVIEW("absent");

void WriteNameArray(FCbWriter& Writer, FUtf8StringView Name, const TArray<FName>& Values)
{
	if (Values.IsEmpty())
	{
		return;
	}
	Writer.BeginArray(Name);
	for (const FName& Value : Values)
	{
		Writer.AddString(WriteToUtf8String<256>(Value).ToView());
	}
	Writer.EndArray();
}

void WritePackageIdArray(FCbWriter& Writer, FUtf8StringView Name, const TArray<FPackageId>& Values)
{
	if (Values.IsEmpty())
	{
		return;
	}
	Writer.BeginArray(Name);
	for (const FPackageId Value : Values)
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

bool ReadNameArray(FCbFieldView Field, TArray<FName>& OutValues, FString& OutError)
{
	if (!Field)
	{
		return true;
	}
	if (!Field.IsArray())
	{
		OutError = TEXT("Expected an array.");
		return false;
	}
	for (FCbFieldView Element : Field)
	{
		if (!Element.IsString())
		{
			OutError = TEXT("Expected an array of strings.");
			return false;
		}
		const TStringBuilder<256> Value(InPlace, Element.AsString());
		if (Value.Len() == 0 || Value.Len() >= NAME_SIZE)
		{
			OutError = FString::Printf(TEXT("Expected an array of package names between 1 and %d characters long."),
				NAME_SIZE - 1);
			return false;
		}
		OutValues.Emplace(FName(Value.ToView()));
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

	if (!Nodes.IsEmpty())
	{
		// Byte-stability is a property of the format rather than a rule every producer has to remember: neither the
		// compiler's package order nor its node order is a promise.
		TArray<const FGraphNode*> SortedNodes;
		SortedNodes.Reserve(Nodes.Num());
		for (const FGraphNode& Node : Nodes)
		{
			SortedNodes.Add(&Node);
		}
		SortedNodes.Sort([](const FGraphNode& A, const FGraphNode& B) { return A.Id < B.Id; });

		TArray<FName> SortedAssetPackages;
		TArray<FPackageId> SortedDefinitionIds;

		Writer.BeginArray(FieldNodes);
		for (const FGraphNode* Node : SortedNodes)
		{
			SortedAssetPackages = Node->AssetPackages;
			SortedAssetPackages.Sort(FNameLexicalLess());
			SortedDefinitionIds = Node->Dependencies;
			SortedDefinitionIds.Sort();

			Writer.BeginObject();
			Writer.AddInteger(FieldId, Node->Id.Value());
			WriteNameArray(Writer, FieldAssetPackages, SortedAssetPackages);
			WritePackageIdArray(Writer, FieldDefs, SortedDefinitionIds);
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
	if (FCbFieldView AbsentField = Object[FieldAbsent])
	{
		OutError = FString::Printf(TEXT("No Verse reference graph was stored: %s"),
			*WriteToString<256>(AbsentField.AsString()));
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

	if (FCbFieldView NodesField = Object[FieldNodes])
	{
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

			FCbFieldView IdField = NodeObject[FieldId];
			if (!IdField.IsInteger())
			{
				OutError = TEXT("Manifest node has no integer 'id' field.");
				return false;
			}
			const uint64 IdValue = IdField.AsUInt64();
			if (IdValue == 0)
			{
				OutError = TEXT("Manifest node has the invalid package ID 0.");
				return false;
			}

			FGraphNode& Node = Graph.Nodes.AddDefaulted_GetRef();
			Node.Id = FPackageId::FromValue(IdValue);

			FString FieldError;
			if (!ReadNameArray(NodeObject[FieldAssetPackages], Node.AssetPackages, FieldError))
			{
				OutError = FString::Printf(TEXT("Manifest node 0x%016llX has a malformed 'assetpackages' field: %s"),
					IdValue, *FieldError);
				return false;
			}
			if (!ReadPackageIdArray(NodeObject[FieldDefs], Node.Dependencies, FieldError))
			{
				OutError = FString::Printf(TEXT("Manifest node 0x%016llX has a malformed 'defs' field: %s"),
					IdValue, *FieldError);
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
