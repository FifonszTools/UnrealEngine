// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "Containers/VersePath.h"
#include "Memory/MemoryView.h"
#include "NessBind.h"
#include "NessBindCpp.h"
#include "NessBuild.h"
#include "NessLoadMember.h"
#include "NessSave.h"
#include "NessSaveMember.h"
#include "NessSpecify.h"
#include "Nodes/VerseCodeModelValue.h"
#include "Templates/SharedPointer.h"
#include "UObject/NameTypes.h"
#include "VerseCodeModelNessReflection.h"
#include "VerseCodeModelSerialization.h"

namespace UE::VerseCodeModel::Serialization::Private
{

struct FAccess
{
	static FVerseCodeModelSavedClass Save(const FVerseCodeModelClass& Class);

	static bool Load(const FVerseCodeModelSavedClass& Saved, FVerseCodeModelClass& Class);

	static FVerseCodeModelSavedModule Save(const FVerseCodeModelVerseModule& Module);

	static bool Load(const FVerseCodeModelSavedModule& Saved, FVerseCodeModelVerseModule& Module);

	/** Save for a class or a module: SavedType is the saved form of NodeType. */
	template <typename SavedType, typename NodeType>
	static SavedType SaveNode(const NodeType& Node);

	/** Load for a class or a module. */
	template <typename SavedType, typename NodeType>
	static bool LoadNode(const SavedType& Saved, NodeType& Node);

	static FVerseCodeModelSavedClass FromBytes(FMemoryView Bytes);

	static bool AreSame(const FVerseCodeModelSavedScope& A, const FVerseCodeModelSavedScope& B);

	static int32 AddField(const TSharedRef<FVerseCodeModelField>& Field);

	static int32 AddFunction(const TSharedRef<FVerseCodeModelFunction>& Function);

	static int32 AddBlockClause(const TSharedRef<FVerseCodeModelBlockClause>& BlockClause);

	static int32 AddValue(const TSharedRef<FVerseCodeModelValue>& Value);

	static int32 AddConstValue(const TSharedRef<const FVerseCodeModelValue>& Value);

	/**
	 * The field with this id, made the first time the id is read, of the name, path and value it was saved with, as a
	 * field of the class or the module being loaded.
	 */
	static TSharedRef<FVerseCodeModelField> FindField(int32 Id, FName Name, UE::Core::FVersePath VersePath, const TSharedRef<FVerseCodeModelValue>& Value);

	/** FindField for a function, made of its name and path. */
	static TSharedRef<FVerseCodeModelFunction> FindFunction(int32 Id, FName Name, UE::Core::FVersePath VersePath);

	/** FindField for a block clause, made of its body text and its rank in the source. */
	static TSharedRef<FVerseCodeModelBlockClause> FindBlockClause(int32 Id, FString BodyText, int32 SourceIndex);

	/** The value with this id, which FValueMembers::Load made already. */
	static TSharedRef<FVerseCodeModelValue> FindValue(int32 Id);

	static TSharedRef<const FVerseCodeModelValue> FindConstValue(int32 Id);
};

template <typename ObjectType>
void ConstructOrAssign(ObjectType& Dst, ObjectType Src, Ness::ECustomLoadMethod Method)
{
	if (Method == Ness::ECustomLoadMethod::Construct)
	{
		::new ((void*)&Dst) ObjectType(MoveTemp(Src));
	}
	else
	{
		Dst = MoveTemp(Src);
	}
}

namespace NameSerializedNames
{
inline constexpr ANSICHAR Text[] = "Text";
}

struct FNameBinding : Ness::ICustomBinding
{
	using Type = FName;

	const Ness::FMemberId MemberIds[1];

	const Ness::TMemberSerializer<FString> Text;

	template <class Ids>
	explicit FNameBinding(Ness::TCustomSpecifier<Ids, 1>& Spec)
		: MemberIds{ Ids::IndexMember(NameSerializedNames::Text) }
		, Text(Spec, { MemberIds[0] })
	{
		Spec.SetMembers(Text.SpecMember());
	}

	void Save(Ness::FMemberBuilder& Dst, const FName& Src, const FName* Default, const Ness::FSaveContext& Ctx) const;

	void Load(FName& Dst, Ness::FStructLoadView Src, Ness::ECustomLoadMethod Method) const;

	static bool Diff(FName A, FName B, const Ness::FBindContext& Ctx) { return !A.IsEqual(B, ENameCase::CaseSensitive); }
};

namespace VersePathSerializedNames
{
inline constexpr ANSICHAR Text[] = "Text";
}

struct FVersePathBinding : Ness::ICustomBinding
{
	using Type = UE::Core::FVersePath;

	const Ness::FMemberId MemberIds[1];

	const Ness::TMemberSerializer<FString> Text;

	template <class Ids>
	explicit FVersePathBinding(Ness::TCustomSpecifier<Ids, 1>& Spec)
		: MemberIds{ Ids::IndexMember(VersePathSerializedNames::Text) }
		, Text(Spec, { MemberIds[0] })
	{
		Spec.SetMembers(Text.SpecMember());
	}

	void Save(Ness::FMemberBuilder& Dst, const UE::Core::FVersePath& Src, const UE::Core::FVersePath* Default, const Ness::FSaveContext& Ctx) const;

	void Load(UE::Core::FVersePath& Dst, Ness::FStructLoadView Src, Ness::ECustomLoadMethod Method) const;

	static bool Diff(const UE::Core::FVersePath& A, const UE::Core::FVersePath& B, const Ness::FBindContext& Ctx) { return A != B; }
};

namespace FieldRefSerializedNames
{
inline constexpr ANSICHAR Id[] = "Id";
inline constexpr ANSICHAR Name[] = "Name";
inline constexpr ANSICHAR VersePath[] = "VersePath";
inline constexpr ANSICHAR Value[] = "Value";
inline constexpr ANSICHAR Contents[] = "Contents";
}

/**
 * A field by its id in the table, then what a field is constructed with (its name, its path and its value), then
 * everything else it holds.
 */
struct FFieldRefBinding : Ness::ICustomBinding
{
	using Type = TSharedRef<FVerseCodeModelField>;

	const Ness::FMemberId MemberIds[5];

	const Ness::TMemberSerializer<FName> Name;

	const Ness::TMemberSerializer<UE::Core::FVersePath> VersePath;

	const Ness::TMemberSerializer<TSharedRef<FVerseCodeModelValue>> Value;

	const Ness::FSplitStructId FieldId;

	template <class Ids>
	explicit FFieldRefBinding(Ness::TCustomSpecifier<Ids, 5>& Spec)
		: MemberIds{
			Ids::IndexMember(FieldRefSerializedNames::Id),
			Ids::IndexMember(FieldRefSerializedNames::Name),
			Ids::IndexMember(FieldRefSerializedNames::VersePath),
			Ids::IndexMember(FieldRefSerializedNames::Value),
			Ids::IndexMember(FieldRefSerializedNames::Contents) }
		, Name(Spec, { MemberIds[1] })
		, VersePath(Spec, { MemberIds[2] })
		, Value(Spec, { MemberIds[3] })
		, FieldId(Ness::GetStructId<Ids, FVerseCodeModelField>())
	{
		Spec.SetMembers(Ness::SpecS32, Name.SpecMember(), VersePath.SpecMember(), Value.SpecMember(), FieldId.DeclId);
	}

	void Save(
		Ness::FMemberBuilder& Dst,
		const TSharedRef<FVerseCodeModelField>& Src,
		const TSharedRef<FVerseCodeModelField>* Default,
		const Ness::FSaveContext& Ctx) const;

	void Load(TSharedRef<FVerseCodeModelField>& Dst, Ness::FStructLoadView Src, Ness::ECustomLoadMethod Method) const;

	// Two refs to one object always hold the same state.
	static bool Diff(
		const TSharedRef<FVerseCodeModelField>& A,
		const TSharedRef<FVerseCodeModelField>& B,
		const Ness::FBindContext& Ctx)
	{
		return &A.Get() != &B.Get();
	}
};

namespace FunctionRefSerializedNames
{
inline constexpr ANSICHAR Id[] = "Id";
inline constexpr ANSICHAR Name[] = "Name";
inline constexpr ANSICHAR VersePath[] = "VersePath";
inline constexpr ANSICHAR Contents[] = "Contents";
}

/**
 * A function by its id in the table, then what a function is constructed with (its name and its path), then
 * everything else it holds.
 */
struct FFunctionRefBinding : Ness::ICustomBinding
{
	using Type = TSharedRef<FVerseCodeModelFunction>;

	const Ness::FMemberId MemberIds[4];

	const Ness::TMemberSerializer<FName> Name;

	const Ness::TMemberSerializer<UE::Core::FVersePath> VersePath;

	const Ness::FSplitStructId FunctionId;

	template <class Ids>
	explicit FFunctionRefBinding(Ness::TCustomSpecifier<Ids, 4>& Spec)
		: MemberIds{
			Ids::IndexMember(FunctionRefSerializedNames::Id),
			Ids::IndexMember(FunctionRefSerializedNames::Name),
			Ids::IndexMember(FunctionRefSerializedNames::VersePath),
			Ids::IndexMember(FunctionRefSerializedNames::Contents) }
		, Name(Spec, { MemberIds[1] })
		, VersePath(Spec, { MemberIds[2] })
		, FunctionId(Ness::GetStructId<Ids, FVerseCodeModelFunction>())
	{
		Spec.SetMembers(Ness::SpecS32, Name.SpecMember(), VersePath.SpecMember(), FunctionId.DeclId);
	}

	void Save(
		Ness::FMemberBuilder& Dst,
		const TSharedRef<FVerseCodeModelFunction>& Src,
		const TSharedRef<FVerseCodeModelFunction>* Default,
		const Ness::FSaveContext& Ctx) const;

	void Load(TSharedRef<FVerseCodeModelFunction>& Dst, Ness::FStructLoadView Src, Ness::ECustomLoadMethod Method) const;

	static bool Diff(
		const TSharedRef<FVerseCodeModelFunction>& A,
		const TSharedRef<FVerseCodeModelFunction>& B,
		const Ness::FBindContext& Ctx)
	{
		return &A.Get() != &B.Get();
	}
};

namespace BlockClauseRefSerializedNames
{
inline constexpr ANSICHAR Id[] = "Id";
inline constexpr ANSICHAR BodyText[] = "BodyText";
inline constexpr ANSICHAR SourceIndex[] = "SourceIndex";
inline constexpr ANSICHAR Contents[] = "Contents";
}

/**
 * A block clause by its id in the table, then what a block clause is constructed with (its body text and its rank in
 * the source), then everything else it holds.
 */
struct FBlockClauseRefBinding : Ness::ICustomBinding
{
	using Type = TSharedRef<FVerseCodeModelBlockClause>;

	const Ness::FMemberId MemberIds[4];

	const Ness::TMemberSerializer<FString> BodyText;

	const Ness::TMemberSerializer<int32> SourceIndex;

	const Ness::FSplitStructId BlockClauseId;

	template <class Ids>
	explicit FBlockClauseRefBinding(Ness::TCustomSpecifier<Ids, 4>& Spec)
		: MemberIds{
			Ids::IndexMember(BlockClauseRefSerializedNames::Id),
			Ids::IndexMember(BlockClauseRefSerializedNames::BodyText),
			Ids::IndexMember(BlockClauseRefSerializedNames::SourceIndex),
			Ids::IndexMember(BlockClauseRefSerializedNames::Contents) }
		, BodyText(Spec, { MemberIds[1] })
		, SourceIndex(Spec, { MemberIds[2] })
		, BlockClauseId(Ness::GetStructId<Ids, FVerseCodeModelBlockClause>())
	{
		Spec.SetMembers(Ness::SpecS32, BodyText.SpecMember(), SourceIndex.SpecMember(), BlockClauseId.DeclId);
	}

	void Save(
		Ness::FMemberBuilder& Dst,
		const TSharedRef<FVerseCodeModelBlockClause>& Src,
		const TSharedRef<FVerseCodeModelBlockClause>* Default,
		const Ness::FSaveContext& Ctx) const;

	void Load(TSharedRef<FVerseCodeModelBlockClause>& Dst, Ness::FStructLoadView Src, Ness::ECustomLoadMethod Method) const;

	static bool Diff(
		const TSharedRef<FVerseCodeModelBlockClause>& A,
		const TSharedRef<FVerseCodeModelBlockClause>& B,
		const Ness::FBindContext& Ctx)
	{
		return &A.Get() != &B.Get();
	}
};

namespace ValueRefSerializedNames
{
inline constexpr ANSICHAR Id[] = "Id";
inline constexpr ANSICHAR Base[] = "Base";
inline constexpr ANSICHAR Contents[] = "Contents";
}

/**
 * The members a value is saved with: its id in the table, the members its base class declares, then the members
 * its own class declares, under that class's schema.
 * A value is not there to find the first time its id is read: the binding of the value's own
 * class then makes it of the members that class saved (ECustomLoadMethod::Construct, with an FValueConstruction for Dst).
 */
struct FValueMembers
{
	const Ness::FMemberId MemberIds[3];

	const Ness::FSplitStructId BaseId;

	template <class Ids>
	explicit FValueMembers(Ness::TCustomSpecifier<Ids, 3>& Spec)
		: MemberIds{
			Ids::IndexMember(ValueRefSerializedNames::Id),
			Ids::IndexMember(ValueRefSerializedNames::Base),
			Ids::IndexMember(ValueRefSerializedNames::Contents) }
		, BaseId(Ness::GetStructId<Ids, FVerseCodeModelValue>())
	{
		Spec.SetMembers(Ness::SpecS32, BaseId.DeclId, Ness::SpecDynamicStruct);
	}

	void Save(Ness::FMemberBuilder& Dst, const TSharedRef<FVerseCodeModelValue>& Value, const Ness::FSaveContext& Ctx) const;

	/** The value with this id, with its state loaded into it. */
	static TSharedRef<FVerseCodeModelValue> Load(int32 Id, Ness::FMemberLoader& Members);
};

struct FValueRefBinding : Ness::ICustomBinding, FValueMembers
{
	using Type = TSharedRef<FVerseCodeModelValue>;

	using FValueMembers::MemberIds;

	template <class Ids>
	explicit FValueRefBinding(Ness::TCustomSpecifier<Ids, 3>& Spec)
		: FValueMembers(Spec)
	{
	}

	void Save(
		Ness::FMemberBuilder& Dst,
		const TSharedRef<FVerseCodeModelValue>& Src,
		const TSharedRef<FVerseCodeModelValue>* Default,
		const Ness::FSaveContext& Ctx) const;

	void Load(TSharedRef<FVerseCodeModelValue>& Dst, Ness::FStructLoadView Src, Ness::ECustomLoadMethod Method) const;

	static bool Diff(
		const TSharedRef<FVerseCodeModelValue>& A,
		const TSharedRef<FVerseCodeModelValue>& B,
		const Ness::FBindContext& Ctx)
	{
		return &A.Get() != &B.Get();
	}

	/** The value a ValueRef was saved as, with its state loaded into it. */
	static TSharedRef<FVerseCodeModelValue> LoadValue(Ness::FStructLoadView Src);
};

/** Same as FValueRefBinding, with a null pointer saved as an id alone. */
struct FValuePtrBinding : Ness::ICustomBinding, FValueMembers
{
	using Type = TSharedPtr<FVerseCodeModelValue>;

	using FValueMembers::MemberIds;

	template <class Ids>
	explicit FValuePtrBinding(Ness::TCustomSpecifier<Ids, 3>& Spec)
		: FValueMembers(Spec)
	{
	}

	void Save(
		Ness::FMemberBuilder& Dst,
		const TSharedPtr<FVerseCodeModelValue>& Src,
		const TSharedPtr<FVerseCodeModelValue>* Default,
		const Ness::FSaveContext& Ctx) const;

	void Load(TSharedPtr<FVerseCodeModelValue>& Dst, Ness::FStructLoadView Src, Ness::ECustomLoadMethod Method) const;

	static bool Diff(
		const TSharedPtr<FVerseCodeModelValue>& A,
		const TSharedPtr<FVerseCodeModelValue>& B,
		const Ness::FBindContext& Ctx)
	{
		return A.Get() != B.Get();
	}
};

namespace ConstValueSerializedNames
{
inline constexpr ANSICHAR Id[] = "Id";
}

/** A value the model never edits in place, so its id alone puts it back. */
struct FConstValueRefBinding : Ness::ICustomBinding
{
	using Type = TSharedRef<const FVerseCodeModelValue>;

	const Ness::FMemberId MemberIds[1];

	template <class Ids>
	explicit FConstValueRefBinding(Ness::TCustomSpecifier<Ids, 1>& Spec)
		: MemberIds{ Ids::IndexMember(ConstValueSerializedNames::Id) }
	{
		Spec.SetMembers(Ness::SpecS32);
	}

	void Save(
		Ness::FMemberBuilder& Dst,
		const TSharedRef<const FVerseCodeModelValue>& Src,
		const TSharedRef<const FVerseCodeModelValue>* Default,
		const Ness::FSaveContext& Ctx) const;

	void Load(TSharedRef<const FVerseCodeModelValue>& Dst, Ness::FStructLoadView Src, Ness::ECustomLoadMethod Method) const;

	static bool Diff(
		const TSharedRef<const FVerseCodeModelValue>& A,
		const TSharedRef<const FVerseCodeModelValue>& B,
		const Ness::FBindContext& Ctx)
	{
		return &A.Get() != &B.Get();
	}
};

struct FConstValuePtrBinding : Ness::ICustomBinding
{
	using Type = TSharedPtr<const FVerseCodeModelValue>;

	const Ness::FMemberId MemberIds[1];

	template <class Ids>
	explicit FConstValuePtrBinding(Ness::TCustomSpecifier<Ids, 1>& Spec)
		: MemberIds{ Ids::IndexMember(ConstValueSerializedNames::Id) }
	{
		Spec.SetMembers(Ness::SpecS32);
	}

	void Save(
		Ness::FMemberBuilder& Dst,
		const TSharedPtr<const FVerseCodeModelValue>& Src,
		const TSharedPtr<const FVerseCodeModelValue>* Default,
		const Ness::FSaveContext& Ctx) const;

	void Load(TSharedPtr<const FVerseCodeModelValue>& Dst, Ness::FStructLoadView Src, Ness::ECustomLoadMethod Method) const;

	static bool Diff(
		const TSharedPtr<const FVerseCodeModelValue>& A,
		const TSharedPtr<const FVerseCodeModelValue>& B,
		const Ness::FBindContext& Ctx)
	{
		return A.Get() != B.Get();
	}
};

namespace ArchetypeValueChildSerializedNames
{
inline constexpr ANSICHAR Name[] = "Name";
inline constexpr ANSICHAR SourceName[] = "SourceName";
inline constexpr ANSICHAR Value[] = "Value";
inline constexpr ANSICHAR Required[] = "Required";
inline constexpr ANSICHAR InSource[] = "InSource";
inline constexpr ANSICHAR LeftOut[] = "LeftOut";
inline constexpr ANSICHAR Omitted[] = "Omitted";
}

struct FArchetypeValueChildBinding : Ness::ICustomBinding
{
	using Type = FVerseCodeModelArchetypeValue::FChild;

	const Ness::FMemberId MemberIds[7];

	const Ness::FSplitStructId NameId;

	const Ness::FSplitStructId ValueRefId;

	const Ness::FSplitStructId ConstValuePtrId;

	template <class Ids>
	explicit FArchetypeValueChildBinding(Ness::TCustomSpecifier<Ids, 7>& Spec)
		: MemberIds{
			Ids::IndexMember(ArchetypeValueChildSerializedNames::Name),
			Ids::IndexMember(ArchetypeValueChildSerializedNames::SourceName),
			Ids::IndexMember(ArchetypeValueChildSerializedNames::Value),
			Ids::IndexMember(ArchetypeValueChildSerializedNames::Required),
			Ids::IndexMember(ArchetypeValueChildSerializedNames::InSource),
			Ids::IndexMember(ArchetypeValueChildSerializedNames::LeftOut),
			Ids::IndexMember(ArchetypeValueChildSerializedNames::Omitted) }
		, NameId(Ness::GetStructId<Ids, FName>())
		, ValueRefId(Ness::GetStructId<Ids, TSharedRef<FVerseCodeModelValue>>())
		, ConstValuePtrId(Ness::GetStructId<Ids, TSharedPtr<const FVerseCodeModelValue>>())
	{
		Spec.SetMembers(NameId.DeclId, NameId.DeclId, ValueRefId.DeclId, Ness::SpecS32, Ness::SpecS32, Ness::SpecS32, ConstValuePtrId.DeclId);
	}

	void Save(
		Ness::FMemberBuilder& Dst,
		const FVerseCodeModelArchetypeValue::FChild& Src,
		const FVerseCodeModelArchetypeValue::FChild* Default,
		const Ness::FSaveContext& Ctx) const;

	void Load(FVerseCodeModelArchetypeValue::FChild& Dst, Ness::FStructLoadView Src, Ness::ECustomLoadMethod Method) const;

	static bool Diff(
		const FVerseCodeModelArchetypeValue::FChild& A,
		const FVerseCodeModelArchetypeValue::FChild& B,
		const Ness::FBindContext& Ctx)
	{
		return !A.Name.IsEqual(B.Name, ENameCase::CaseSensitive)
			|| !A.SourceName.IsEqual(B.SourceName, ENameCase::CaseSensitive)
			|| &A.Value.Get() != &B.Value.Get()
			|| A.bRequired != B.bRequired
			|| A.bInSource != B.bInSource
			|| A.bLeftOut != B.bLeftOut
			|| A.Omitted.Get() != B.Omitted.Get();
	}
};

namespace MapValueEntrySerializedNames
{
inline constexpr ANSICHAR Pair[] = "Pair";
inline constexpr ANSICHAR SourceIndex[] = "SourceIndex";
}

/** As an array's element: the entry's pair saved by reference, as every value is, and where the source wrote it. */
struct FMapValueEntryBinding : Ness::ICustomBinding
{
	using Type = FVerseCodeModelMapValue::FEntry;

	const Ness::FMemberId MemberIds[2];

	const Ness::FSplitStructId ValueRefId;

	template <class Ids>
	explicit FMapValueEntryBinding(Ness::TCustomSpecifier<Ids, 2>& Spec)
		: MemberIds{ Ids::IndexMember(MapValueEntrySerializedNames::Pair), Ids::IndexMember(MapValueEntrySerializedNames::SourceIndex) }
		, ValueRefId(Ness::GetStructId<Ids, TSharedRef<FVerseCodeModelValue>>())
	{
		Spec.SetMembers(ValueRefId.DeclId, Ness::SpecS32);
	}

	void Save(
		Ness::FMemberBuilder& Dst,
		const FVerseCodeModelMapValue::FEntry& Src,
		const FVerseCodeModelMapValue::FEntry* Default,
		const Ness::FSaveContext& Ctx) const;

	void Load(FVerseCodeModelMapValue::FEntry& Dst, Ness::FStructLoadView Src, Ness::ECustomLoadMethod Method) const;

	static bool Diff(
		const FVerseCodeModelMapValue::FEntry& A,
		const FVerseCodeModelMapValue::FEntry& B,
		const Ness::FBindContext& Ctx)
	{
		return A.SourceIndex != B.SourceIndex || &A.Pair.Get() != &B.Pair.Get();
	}
};

namespace ArrayValueElementSerializedNames
{inline constexpr ANSICHAR Value[] = "Value";
inline constexpr ANSICHAR SourceIndex[] = "SourceIndex";
}

struct FArrayValueElementBinding : Ness::ICustomBinding
{
	using Type = FVerseCodeModelArrayValue::FElement;

	const Ness::FMemberId MemberIds[2];

	const Ness::FSplitStructId ValueRefId;

	template <class Ids>
	explicit FArrayValueElementBinding(Ness::TCustomSpecifier<Ids, 2>& Spec)
		: MemberIds{ Ids::IndexMember(ArrayValueElementSerializedNames::Value), Ids::IndexMember(ArrayValueElementSerializedNames::SourceIndex) }
		, ValueRefId(Ness::GetStructId<Ids, TSharedRef<FVerseCodeModelValue>>())
	{
		Spec.SetMembers(ValueRefId.DeclId, Ness::SpecS32);
	}

	void Save(
		Ness::FMemberBuilder& Dst,
		const FVerseCodeModelArrayValue::FElement& Src,
		const FVerseCodeModelArrayValue::FElement* Default,
		const Ness::FSaveContext& Ctx) const;

	void Load(FVerseCodeModelArrayValue::FElement& Dst, Ness::FStructLoadView Src, Ness::ECustomLoadMethod Method) const;

	static bool Diff(
		const FVerseCodeModelArrayValue::FElement& A,
		const FVerseCodeModelArrayValue::FElement& B,
		const Ness::FBindContext& Ctx)
	{
		return A.SourceIndex != B.SourceIndex || &A.Value.Get() != &B.Value.Get();
	}
};

} // namespace UE::VerseCodeModel::Serialization::Private
