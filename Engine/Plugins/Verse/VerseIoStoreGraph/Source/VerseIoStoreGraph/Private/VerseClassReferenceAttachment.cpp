// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "VerseClassReferenceAttachment.h"

#include "Algo/Unique.h"
#include "Containers/StringView.h"
#include "Serialization/CompactBinary.h"
#include "Serialization/CompactBinaryWriter.h"

namespace UE::Verse::IoStore
{

namespace
{
constexpr FUtf8StringView ClassReferenceAttachmentKey = UTF8TEXTVIEW("verse.classrefs");
constexpr FUtf8StringView NodesFieldName = UTF8TEXTVIEW("nodes");
} // namespace

FUtf8StringView GetVerseClassReferenceAttachmentKey()
{
	return ClassReferenceAttachmentKey;
}

FName GetVerseClassReferenceAttachmentKeyName()
{
	static const FName Key(ClassReferenceAttachmentKey);
	return Key;
}

FCbObject EncodeVerseClassReferenceAttachment(TConstArrayView<FPackageId> NodeIds)
{
	TArray<FPackageId> Sorted(NodeIds);
	Sorted.Sort();
	Sorted.SetNum(Algo::Unique(Sorted), EAllowShrinking::No);

	FCbWriter Writer;
	Writer.BeginObject();
	Writer.BeginArray(NodesFieldName);
	for (const FPackageId NodeId : Sorted)
	{
		Writer << NodeId.Value();
	}
	Writer.EndArray();
	Writer.EndObject();

	return Writer.Save().AsObject();
}

bool DecodeVerseClassReferenceAttachment(const FCbObject& Attachment, TArray<FPackageId>& OutNodeIds)
{
	OutNodeIds.Reset();

	// A null object gives a field that is not an array, too.
	FCbFieldView NodesField = Attachment[NodesFieldName];
	if (!NodesField.IsArray())
	{
		return false;
	}

	const FCbArrayView Nodes = NodesField.AsArrayView();
	OutNodeIds.Reserve(IntCastChecked<int32>(Nodes.Num()));
	for (FCbFieldView NodeField : Nodes)
	{
		const uint64 NodeIdValue = NodeField.AsUInt64();
		if (NodeField.HasError() || NodeIdValue == 0)
		{
			// FReferenceId::CalculateReferenceOnlyPackageId never produces 0, so either means the field is corrupt or
			// truncated.  The whole attachment is rejected rather than the entry skipped, so the caller can report the
			// lost edges.
			OutNodeIds.Reset();
			return false;
		}
		OutNodeIds.Add(FPackageId::FromValue(NodeIdValue));
	}

	// Not left to the writer: callers rely on the list being sorted.
	OutNodeIds.Sort();
	OutNodeIds.SetNum(Algo::Unique(OutNodeIds), EAllowShrinking::No);
	return true;
}

} // namespace UE::Verse::IoStore
