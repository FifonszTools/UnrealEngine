// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "VerseCodeModelSerialization.h"

#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Containers/StringConv.h"
#include "Containers/UnrealString.h"
#include "Containers/Utf8String.h"
#include "CoreGlobals.h"
#include "Logging/LogMacros.h"
#include "Memory/MemoryView.h"
#include "Misc/AssertionMacros.h"
#include "Modules/ModuleInterface.h"
#include "Modules/ModuleManager.h"
#include "NessBind.h"
#include "NessBindUECore.h"
#include "NessBuild.h"
#include "NessBuildSchema.h"
#include "NessLoad.h"
#include "NessMount.h"
#include "NessRead.h"
#include "NessSave.h"
#include "NessWrite.h"
#include "Nodes/VerseCodeModelBlockClause.h"
#include "Nodes/VerseCodeModelClass.h"
#include "Nodes/VerseCodeModelField.h"
#include "Nodes/VerseCodeModelFunction.h"
#include "Nodes/VerseCodeModelValue.h"
#include "Nodes/VerseCodeModelVerseModule.h"
#include "Templates/TypeHash.h"
#include "Templates/UniquePtr.h"
#include "Templates/UnrealTemplate.h"
#include "VerseCodeModelLog.h"
#include "VerseCodeModelNessBindings.h"
#include "VerseCodeModelNessModelBindings.h"
#include "VerseCodeModelNessRuntime.h"

FVerseCodeModelSavedClass FVerseCodeModelSavedClass::FromBytes(const FMemoryView InBytes)
{
	return UE::VerseCodeModel::Serialization::Private::FAccess::FromBytes(InBytes);
}

bool FVerseCodeModelSavedScope::operator==(const FVerseCodeModelSavedScope& Other) const
{
	return UE::VerseCodeModel::Serialization::Private::FAccess::AreSame(*this, Other);
}

const TArray64<uint8>& FVerseCodeModelSavedScope::GetBytes() const
{
	return Bytes;
}

const UE::Core::FVersePath& FVerseCodeModelSavedScope::GetVersePath() const
{
	return VersePath;
}

namespace UE::VerseCodeModel::Serialization
{

namespace Private
{

bool FAccess::AreSame(const FVerseCodeModelSavedScope& A, const FVerseCodeModelSavedScope& B)
{
	return A.VersePath == B.VersePath && A.Bytes == B.Bytes;
}

namespace Framing
{
	inline constexpr uint32 Magic = 0x504D4356; // "VCMP"

	// Changed when Save writes its sections otherwise.
	// Trap: change it too when what is saved of a model object changes, as a binding saving one member more or less.
	// GetSavedFormatVersion follows only the sizes of some of the objects, so bytes saved before would still load.
	// Trap: a GUID made anew for each change, never a number counted up. The bytes are kept in caches every branch
	// reads, and two branches that count up reach the same number for forms that differ.
	inline constexpr FGuid Version(0x7E1D53A4, 0x2C8F4B16, 0x9A60D7E3, 0x51B8C02F);

	// Every section starts at a multiple of this from the start of the bytes: Ness reads schemas and members in place.
	inline constexpr int64 SectionAlignment = 16;

	static void WritePadding(TArray64<uint8>& Out)
	{
		Out.AddZeroed(Align(Out.Num(), SectionAlignment) - Out.Num());
	}

	template <typename IntType>
	static void WriteInt(TArray64<uint8>& Out, const IntType Value)
	{
		Out.Append(reinterpret_cast<const uint8*>(&Value), sizeof(IntType));
	}

	static void WriteGuid(TArray64<uint8>& Out, const FGuid& Guid)
	{
		WriteInt(Out, Guid.A);
		WriteInt(Out, Guid.B);
		WriteInt(Out, Guid.C);
		WriteInt(Out, Guid.D);
	}

	static void WriteText(TArray64<uint8>& Out, const FString& Text)
	{
		const FTCHARToUTF8 Utf8(*Text);
		WriteInt(Out, static_cast<uint32>(Utf8.Length()));
		Out.Append(reinterpret_cast<const uint8*>(Utf8.Get()), Utf8.Length());
	}

	static void WriteSection(TArray64<uint8>& Out, const TArray64<uint8>& Section)
	{
		WriteInt(Out, static_cast<uint64>(Section.Num()));
		WritePadding(Out);
		Out.Append(Section);
	}

	/** Reads what the writers above wrote. Every read is refused past the end, after which the reader stays failed. */
	struct FReader
	{
		explicit FReader(const FMemoryView InBytes)
			: Bytes(InBytes)
		{
		}

		template <typename IntType>
		IntType ReadInt()
		{
			IntType Value = 0;
			if (Require(sizeof(IntType)))
			{
				FMemory::Memcpy(&Value, static_cast<const uint8*>(Bytes.GetData()) + Offset, sizeof(IntType));
				Offset += sizeof(IntType);
			}
			return Value;
		}

		FGuid ReadGuid()
		{
			const uint32 A = ReadInt<uint32>();
			const uint32 B = ReadInt<uint32>();
			const uint32 C = ReadInt<uint32>();
			const uint32 D = ReadInt<uint32>();
			return FGuid(A, B, C, D);
		}

		FString ReadText()
		{
			const uint32 Length = ReadInt<uint32>();
			if (!Require(Length))
			{
				return FString();
			}
			const FUTF8ToTCHAR Text(reinterpret_cast<const ANSICHAR*>(Bytes.GetData()) + Offset, static_cast<int32>(Length));
			Offset += Length;
			return FString::ConstructFromPtrSize(Text.Get(), Text.Length());
		}

		FMemoryView ReadBytes(const uint64 Size)
		{
			if (!Require(Size))
			{
				return FMemoryView();
			}
			const FMemoryView View = Bytes.Mid(Offset, Size);
			Offset += Size;
			return View;
		}

		FMemoryView ReadSection()
		{
			const uint64 Size = ReadInt<uint64>();
			Offset = Align(Offset, static_cast<uint64>(SectionAlignment));
			return ReadBytes(Size);
		}

		bool IsOk() const { return !bFailed; }

	private:
		bool Require(const uint64 Size)
		{
			bFailed = bFailed || Offset > Bytes.GetSize() || Size > Bytes.GetSize() - Offset;
			return !bFailed;
		}

		FMemoryView Bytes;

		uint64 Offset = 0;

		bool bFailed = false;
	};
}

FVerseCodeModelSavedClass FAccess::FromBytes(const FMemoryView Bytes)
{
	FVerseCodeModelSavedClass Saved;
	// Copied so that the sections are aligned as they were written, wherever the bytes came from.
	Saved.Bytes.Append(static_cast<const uint8*>(Bytes.GetData()), static_cast<int64>(Bytes.GetSize()));

	// The path is left unset for bytes that are no save of this version, which Load then refuses.
	Framing::FReader Reader(MakeMemoryView(Saved.Bytes));
	if (Reader.ReadInt<uint32>() == Framing::Magic && Reader.ReadGuid() == GetSavedFormatVersion() && Reader.IsOk())
	{
		FString VersePathText = Reader.ReadText();
		if (Reader.IsOk() && !VersePathText.IsEmpty())
		{
			UE::Core::FVersePath::TryMake(Saved.VersePath, MoveTemp(VersePathText));
		}
	}
	return Saved;
}

template <typename SavedType, typename NodeType>
SavedType FAccess::SaveNode(const NodeType& Node)
{
	check(IsInGameThread());

	FRuntimeGlobals& Runtime = GetRuntime();
	const Ness::FSplitStructId NodeId = Ness::GetStructId<FRuntimeIds, NodeType>();
	const Ness::FSplitStructId ValueRefId = Ness::GetStructId<FRuntimeIds, TSharedRef<FVerseCodeModelValue>>();
	Ness::FScratchAllocator Scratch;
	const Ness::FSaveContext SaveContext{ Ness::FBindContext{{Runtime.Schemas, Runtime.Customs}, Ness::GNoDynamicIds}, Scratch };

	SavedType Saved;
	Saved.VersePath = Node.GetVersePath();
	FSaveState State;
	Ness::FBuiltStruct* BuiltNode = nullptr;
	TArray<Ness::FBuiltStruct*> BuiltConstValues;
	{
		TGuardValue<FSaveState*> Saving(Runtime.Saving, &State);
		BuiltNode = Ness::SaveStruct(&Node, NodeId.BindId, SaveContext);
		// Each is saved as any value is, its own state after its id; saving one may meet more of them.
		for (int32 Index = 0; Index < State.ConstValues.Num(); ++Index)
		{
			const TSharedRef<FVerseCodeModelValue> Value = ConstCastSharedRef<FVerseCodeModelValue>(State.ConstValues[Index]);
			BuiltConstValues.Add(Ness::SaveStruct(&Value, ValueRefId.BindId, SaveContext));
		}
	}

	const Ness::FBindDeclarations Declarations(Runtime.Enums, {Runtime.Schemas, Runtime.Customs});
	Ness::FSchemasBuilder SchemasBuilder(Runtime.Names, Declarations, Scratch, Ness::ESchemaFormat::StableNames);
	SchemasBuilder.NoteStructAndMembers(NodeId.DeclId, *BuiltNode);
	for (const Ness::FBuiltStruct* BuiltConstValue : BuiltConstValues)
	{
		SchemasBuilder.NoteStructAndMembers(ValueRefId.DeclId, *BuiltConstValue);
	}
	const Ness::FBuiltSchemas Schemas = SchemasBuilder.Build();
	const Ness::FWriter Writer(Runtime.Names, Declarations, Schemas, Ness::ESchemaFormat::StableNames);

	TArray64<uint8>& Out = Saved.Bytes;
	Framing::WriteInt(Out, Framing::Magic);
	Framing::WriteGuid(Out, GetSavedFormatVersion());
	Framing::WriteText(Out, Node.GetVersePath().ToString());

	// The names the schemas are written with, by the ids the schemas give them.
	const TConstArrayView<Ness::FNameId> UsedNames = Writer.GetUsedNames();
	Framing::WriteInt(Out, static_cast<uint32>(UsedNames.Num()));
	for (const Ness::FNameId UsedName : UsedNames)
	{
		Framing::WriteText(Out, Runtime.Names.ResolveName(UsedName).ToName().ToString());
	}

	TArray64<uint8> Section;
	Writer.WriteSchemas(Section);
	Framing::WriteSection(Out, Section);

	Section.Reset();
	const Ness::FStructSchemaId NodeSchemaId = Writer.WriteMembers(Section, NodeId.DeclId, *BuiltNode);
	Framing::WriteInt(Out, NodeSchemaId.Idx);
	Framing::WriteSection(Out, Section);

	Framing::WriteInt(Out, static_cast<uint32>(BuiltConstValues.Num()));
	for (const Ness::FBuiltStruct* BuiltConstValue : BuiltConstValues)
	{
		Section.Reset();
		const Ness::FStructSchemaId ConstSchemaId = Writer.WriteMembers(Section, ValueRefId.DeclId, *BuiltConstValue);
		Framing::WriteInt(Out, ConstSchemaId.Idx);
		Framing::WriteSection(Out, Section);
	}
	return Saved;
}

template <typename SavedType, typename NodeType>
bool FAccess::LoadNode(const SavedType& Saved, NodeType& Node)
{
	check(IsInGameThread());

	Framing::FReader Reader(MakeMemoryView(Saved.Bytes));
	if (Reader.ReadInt<uint32>() != Framing::Magic || Reader.ReadGuid() != GetSavedFormatVersion() || !Reader.IsOk())
	{
		UE_LOGF(LogVerseCodeModel, Log, "What '%ls' is given to load is no save of this version.", *Node.GetVersePath());
		return false;
	}

	(void)Reader.ReadText();
	if (!Reader.IsOk() || Saved.VersePath != Node.GetVersePath())
	{
		UE_LOGF(LogVerseCodeModel, Log, "The save is of '%ls', so '%ls' cannot load it.", *Saved.VersePath, *Node.GetVersePath());
		return false;
	}

	TArray<Ness::UE::FSensitiveName> Names;
	const uint32 NameNum = Reader.ReadInt<uint32>();
	for (uint32 Index = 0; Index < NameNum && Reader.IsOk(); ++Index)
	{
		Names.Emplace(FName(*Reader.ReadText()));
	}

	const FMemoryView SchemasView = Reader.ReadSection();
	const Ness::FStructSchemaId NodeSchemaId{ Reader.ReadInt<uint32>() };
	const FMemoryView NodeMembers = Reader.ReadSection();

	FLoadState State;
	State.Owner = &Node;
	const uint32 ConstValueNum = Reader.ReadInt<uint32>();
	for (uint32 Index = 0; Index < ConstValueNum && Reader.IsOk(); ++Index)
	{
		FLoadState::FConstValue& ConstValue = State.ConstValues.AddDefaulted_GetRef();
		ConstValue.SchemaId = Ness::FStructSchemaId{ Reader.ReadInt<uint32>() };
		ConstValue.Members = Reader.ReadSection();
	}

	const Ness::FSchemaBatch* SavedSchemas = Reader.IsOk() ? Ness::ValidateSchemas(SchemasView) : nullptr;
	if (SavedSchemas == nullptr)
	{
		UE_LOGF(LogVerseCodeModel, Warning, "The save does not read as one, so '%ls' cannot load it.", *Node.GetVersePath());
		return false;
	}

	FRuntimeGlobals& Runtime = GetRuntime();
	const Ness::FIdTranslator RuntimeIds(Runtime.Names, MakeConstArrayView(Names), *SavedSchemas);
	Ness::FSchemaBatch* TranslatedSchemas = Ness::CreateTranslatedSchemas(*SavedSchemas, RuntimeIds.Translation);
	const Ness::FSchemaBatchId Batch = Ness::MountReadSchemas(TranslatedSchemas);
	{
		const Ness::FLoadBatchPtr Plans = Ness::CreateLoadPlans(Batch, {Runtime.Schemas, Runtime.Customs},
			RuntimeIds.Translation.GetStructIds(static_cast<int32>(Ness::NumStructSchemas(Batch))), Ness::ESchemaFormat::StableNames);
		State.Plans = Plans.Get();
		TGuardValue<FLoadState*> Loading(Runtime.Loading, &State);
		Ness::LoadStruct(&Node, Ness::FByteReader(NodeMembers), NodeSchemaId, *Plans);
	}
	Ness::UnmountReadSchemas(Batch);
	Ness::DestroyTranslatedSchemas(TranslatedSchemas);
	return true;
}

FVerseCodeModelSavedClass FAccess::Save(const FVerseCodeModelClass& Class)
{
	return SaveNode<FVerseCodeModelSavedClass, FVerseCodeModelClass>(Class);
}

bool FAccess::Load(const FVerseCodeModelSavedClass& Saved, FVerseCodeModelClass& Class)
{
	return LoadNode(Saved, Class);
}

FVerseCodeModelSavedModule FAccess::Save(const FVerseCodeModelVerseModule& Module)
{
	return SaveNode<FVerseCodeModelSavedModule, FVerseCodeModelVerseModule>(Module);
}

bool FAccess::Load(const FVerseCodeModelSavedModule& Saved, FVerseCodeModelVerseModule& Module)
{
	return LoadNode(Saved, Module);
}

/** Every type a saved class or module can reach, bound for as long as the module is loaded. */
struct FBindings
{
	Ness::TScopedEnumDeclaration<EVerseCodeModelClassKind, Ness::EEnumMode::Flat, FRuntime> ClassKind;
	Ness::TScopedEnumDeclaration<EVerseCodeModelClassSpecifier, Ness::EEnumMode::Flat, FRuntime> ClassSpecifier;
	Ness::TScopedEnumDeclaration<EVerseCodeModelEffect, Ness::EEnumMode::Flat, FRuntime> Effect;
	Ness::TScopedEnumDeclaration<EVerseCodeModelClassAuthorship, Ness::EEnumMode::Flat, FRuntime> ClassAuthorship;
	Ness::TScopedEnumDeclaration<EVerseCodeModelMemberOrigin, Ness::EEnumMode::Flat, FRuntime> MemberOrigin;
	Ness::TScopedEnumDeclaration<EVerseCodeModelMemberSpecifier, Ness::EEnumMode::Flat, FRuntime> MemberSpecifier;
	Ness::TScopedEnumDeclaration<EVerseCodeModelAccess, Ness::EEnumMode::Flat, FRuntime> AccessLevel;
	Ness::TScopedEnumDeclaration<EVerseCodeModelWriteIntent, Ness::EEnumMode::Flat, FRuntime> WriteIntent;
	Ness::TScopedEnumDeclaration<EVerseCodeModelFieldStorage, Ness::EEnumMode::Flat, FRuntime> FieldStorage;
	Ness::TScopedEnumDeclaration<EVerseCodeModelFieldInitializer, Ness::EEnumMode::Flat, FRuntime> FieldInitializer;
	Ness::TScopedEnumDeclaration<EVerseCodeModelFunctionImplementation, Ness::EEnumMode::Flat, FRuntime> FunctionImplementation;
	Ness::TScopedEnumDeclaration<EVerseCodeModelTypeKind, Ness::EEnumMode::Flat, FRuntime> TypeKind;
	Ness::TScopedEnumDeclaration<EVerseCodeModelTypeFormer, Ness::EEnumMode::Flat, FRuntime> TypeFormer;
	Ness::TScopedEnumDeclaration<EVerseCodeModelSubtypeConstraint, Ness::EEnumMode::Flat, FRuntime> SubtypeConstraint;

	Ness::TScopedStructBinding<FName, FRuntime, FNameBinding> Name;
	Ness::TScopedStructBinding<UE::Core::FVersePath, FRuntime, FVersePathBinding> VersePath;
	Ness::TScopedStructBinding<FVerseCodeModelModulePath, FRuntime, FModulePathBinding> ModulePath;
	Ness::TScopedStructBinding<FVerseCodeModelAccessSpecifier, FRuntime, FAccessSpecifierBinding> AccessSpecifier;
	Ness::TScopedStructBinding<FVerseCodeModelEffectSet, FRuntime, FEffectSetBinding> EffectSet;
	Ness::TScopedStructBinding<FVerseCodeModelType, FRuntime, FTypeBinding> Type;
	Ness::TScopedStructBinding<TSharedRef<FVerseCodeModelField>, FRuntime, FFieldRefBinding> FieldRef;
	Ness::TScopedStructBinding<TSharedRef<FVerseCodeModelFunction>, FRuntime, FFunctionRefBinding> FunctionRef;
	Ness::TScopedStructBinding<TSharedRef<FVerseCodeModelBlockClause>, FRuntime, FBlockClauseRefBinding> BlockClauseRef;
	Ness::TScopedStructBinding<TSharedRef<FVerseCodeModelValue>, FRuntime, FValueRefBinding> ValueRef;
	Ness::TScopedStructBinding<TSharedPtr<FVerseCodeModelValue>, FRuntime, FValuePtrBinding> ValuePtr;
	Ness::TScopedStructBinding<TSharedRef<const FVerseCodeModelValue>, FRuntime, FConstValueRefBinding> ConstValueRef;
	Ness::TScopedStructBinding<TSharedPtr<const FVerseCodeModelValue>, FRuntime, FConstValuePtrBinding> ConstValuePtr;
	Ness::TScopedStructBinding<FVerseCodeModelArchetypeValue::FChild, FRuntime, FArchetypeValueChildBinding> ArchetypeChild;
	Ness::TScopedStructBinding<FVerseCodeModelArrayValue::FElement, FRuntime, FArrayValueElementBinding> ArrayElement;
	Ness::TScopedStructBinding<FVerseCodeModelMapValue::FEntry, FRuntime, FMapValueEntryBinding> MapEntry;

	Ness::TScopedStructBinding<FVerseCodeModelRational, FRuntime> Rational;
	Ness::TScopedStructBinding<FVerseCodeModelSupertype, FRuntime> Supertype;
	Ness::TScopedStructBinding<FVerseCodeModelAttribute, FRuntime> Attribute;
	Ness::TScopedStructBinding<FVerseCodeModelFunctionParameter, FRuntime> FunctionParameter;
	Ness::TScopedStructBinding<FVerseCodeModelParsedDeclaration, FRuntime> ParsedDeclaration;
	Ness::TScopedStructBinding<FVerseCodeModelAccess, FRuntime, FAccessBinding> Access;

	Ness::TScopedStructBinding<FVerseCodeModelClass, FRuntime, FClassBinding> Class;
	Ness::TScopedStructBinding<FVerseCodeModelVerseModule, FRuntime, FModuleBinding> Module;
	Ness::TScopedStructBinding<FVerseCodeModelField, FRuntime, FFieldBinding> Field;
	Ness::TScopedStructBinding<FVerseCodeModelFunction, FRuntime, FFunctionBinding> Function;
	Ness::TScopedStructBinding<FVerseCodeModelBlockClause, FRuntime, FBlockClauseBinding> BlockClause;
	Ness::TScopedStructBinding<FVerseCodeModelValue, FRuntime, FValueBaseBinding> Value;
	Ness::TScopedStructBinding<FVerseCodeModelDefaultValue, FRuntime, FDefaultValueBinding> DefaultValue;
	Ness::TScopedStructBinding<FVerseCodeModelLogicValue, FRuntime, TLiteralValueBinding<FVerseCodeModelLogicValue>> LogicValue;
	Ness::TScopedStructBinding<FVerseCodeModelIntValue, FRuntime, TLiteralValueBinding<FVerseCodeModelIntValue>> IntValue;
	Ness::TScopedStructBinding<FVerseCodeModelFloatValue, FRuntime, TLiteralValueBinding<FVerseCodeModelFloatValue>> FloatValue;
	Ness::TScopedStructBinding<FVerseCodeModelRationalValue, FRuntime, TLiteralValueBinding<FVerseCodeModelRationalValue>> RationalValue;
	Ness::TScopedStructBinding<FVerseCodeModelStringValue, FRuntime, TLiteralValueBinding<FVerseCodeModelStringValue>> StringValue;
	Ness::TScopedStructBinding<FVerseCodeModelChar8Value, FRuntime, TLiteralValueBinding<FVerseCodeModelChar8Value>> Char8Value;
	Ness::TScopedStructBinding<FVerseCodeModelChar32Value, FRuntime, TLiteralValueBinding<FVerseCodeModelChar32Value>> Char32Value;
	Ness::TScopedStructBinding<FVerseCodeModelArchetypeValue, FRuntime, FArchetypeValueBinding> ArchetypeValue;
	Ness::TScopedStructBinding<FVerseCodeModelArrayValue, FRuntime, FArrayValueBinding> ArrayValue;
	Ness::TScopedStructBinding<FVerseCodeModelOptionValue, FRuntime, FOptionValueBinding> OptionValue;
	Ness::TScopedStructBinding<FVerseCodeModelTupleValue, FRuntime, FTupleValueBinding> TupleValue;
	Ness::TScopedStructBinding<FVerseCodeModelMapValue, FRuntime, FMapValueBinding> MapValue;
	Ness::TScopedStructBinding<FVerseCodeModelAssetValue, FRuntime, FAssetValueBinding> AssetValue;
	Ness::TScopedStructBinding<FVerseCodeModelReferenceValue, FRuntime, FReferenceValueBinding> ReferenceValue;
	Ness::TScopedStructBinding<FVerseCodeModelExpressionValue, FRuntime, FExpressionValueBinding> ExpressionValue;
	Ness::TScopedStructBinding<FVerseCodeModelUnsupportedValue, FRuntime, FUnsupportedValueBinding> UnsupportedValue;
	Ness::TScopedStructBinding<FVerseCodeModelUnknownDefaultValue, FRuntime, FUnknownDefaultValueBinding> UnknownDefaultValue;
};

} // namespace Private

FVerseCodeModelSavedClass Save(const FVerseCodeModelClass& Class)
{
	return Private::FAccess::Save(Class);
}

bool Load(const FVerseCodeModelSavedClass& Saved, FVerseCodeModelClass& Class)
{
	return Private::FAccess::Load(Saved, Class);
}

FVerseCodeModelSavedModule Save(const FVerseCodeModelVerseModule& Module)
{
	return Private::FAccess::Save(Module);
}

bool Load(const FVerseCodeModelSavedModule& Saved, FVerseCodeModelVerseModule& Module)
{
	return Private::FAccess::Load(Saved, Module);
}

FGuid GetSavedFormatVersion()
{
	// A static_assert beside what is saved of each of these objects stops the build when the object changes size: that
	// is when what is saved of it may change, and when bytes saved before must no longer be loaded. The sizes are the
	// same wherever the module builds, the asserts stating one number each, so the version is the same on every platform.
	uint32 SizesHash = 0;
	for (const SIZE_T Size : { sizeof(FVerseCodeModelClass), sizeof(FVerseCodeModelField), sizeof(FVerseCodeModelFunction), sizeof(FVerseCodeModelBlockClause),
		sizeof(FVerseCodeModelValue), sizeof(FVerseCodeModelType), sizeof(FVerseCodeModelAccess), sizeof(FVerseCodeModelAttribute), sizeof(FVerseCodeModelSupertype),
		sizeof(FVerseCodeModelParsedDeclaration), sizeof(FVerseCodeModelArchetypeValue), sizeof(FVerseCodeModelArrayValue), sizeof(FVerseCodeModelOptionValue),
		sizeof(FVerseCodeModelMapValue), sizeof(FVerseCodeModelTupleValue), sizeof(FVerseCodeModelAssetValue), sizeof(FVerseCodeModelReferenceValue),
		sizeof(FVerseCodeModelExpressionValue), sizeof(FVerseCodeModelUnsupportedValue), sizeof(FVerseCodeModelUnknownDefaultValue) })
	{
		SizesHash = HashCombineFast(SizesHash, static_cast<uint32>(Size));
	}
	return FGuid::Combine(Private::Framing::Version, FGuid(SizesHash, 0, 0, 0));
}

} // namespace UE::VerseCodeModel::Serialization

class FVerseCodeModelSerializationModule final : public IModuleInterface
{
public:
	virtual void StartupModule() override
	{
		Bindings = MakeUnique<UE::VerseCodeModel::Serialization::Private::FBindings>();
	}

	virtual void ShutdownModule() override
	{
		Bindings.Reset();
	}

private:
	TUniquePtr<UE::VerseCodeModel::Serialization::Private::FBindings> Bindings;
};

IMPLEMENT_MODULE(FVerseCodeModelSerializationModule, VerseCodeModelSerialization)
