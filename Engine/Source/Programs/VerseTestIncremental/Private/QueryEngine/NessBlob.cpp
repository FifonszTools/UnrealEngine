// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "QueryEngine/NessBlob.h"

#include "QueryEngine/QueryHash.h"

#include "Containers/Map.h"
#include "Containers/Set.h"
#include "Misc/AssertionMacros.h"
#include "Misc/StringBuilder.h"
#include "NessBuild.h"
#include "NessBuildSchema.h"
#include "NessDeclare.h"
#include "NessDeepMemberType.h"
#include "NessLoad.h"
#include "NessLoadMember.h"
#include "NessMount.h"
#include "NessRead.h"
#include "NessSave.h"
#include "NessSpecify.h"
#include "NessVisitDeclaration.h"
#include "NessWrite.h"
#include "Templates/UniquePtr.h"
#include "Templates/UnrealTemplate.h"

#include "uLang/Common/Text/UTF8String.h"

FNessGlobals& GetNessGlobals()
{
	static FNessGlobals Globals;
	return Globals;
}

// Registrations link themselves here during static init, so this must not need dynamic initialization.
static constinit Ness::FStaticRegistrations GNessStaticRegistrations;

Ness::FStaticRegistrations& FNessRuntime::GetStaticRegistrations()
{
	return GNessStaticRegistrations;
}

void BindRegisteredNessTypes()
{
	Ness::DrainAndBind(GNessStaticRegistrations);
}

// FQueryHash: one member, a range of its bytes.
struct FQueryHashNessBinding : Ness::ICustomBinding
{
	using Type = FQueryHash;
	const Ness::FMemberId MemberIds[1];

	static constexpr uint64 NumBytes = sizeof(FQueryHash::ByteArray);

	template <class Ids>
	FQueryHashNessBinding(Ness::TCustomSpecifier<Ids, 1>& Spec)
		: MemberIds{Ids::IndexMember("Bytes")}
	{
		Spec.Members[0] = Ness::FMemberSpec(Ness::ESizeType::U8, Ness::FMemberSpec(Ness::SpecU8));
	}

	void Save(Ness::FMemberBuilder& Dst, const FQueryHash& Src, const FQueryHash* Default, const Ness::FSaveContext& Context) const
	{
		const uint8* Bytes = Src.GetBytes();
		Dst.AddRange(MemberIds[0], Ness::BuildLeafRange(Context.Scratch, Ness::ESizeType::U8, Bytes, NumBytes));
	}

	void Load(FQueryHash& Dst, Ness::FStructLoadView Src, Ness::ECustomLoadMethod Method) const
	{
		const Ness::FLeafRangeLoadView Bytes = Ness::FMemberLoader(Src).GrabRange().AsLeaves();
		check(Bytes.Num() == NumBytes);

		int32 Index = 0;
		for (const uint8 Byte : Bytes.As<uint8>())
		{
			Dst.GetBytes()[Index++] = Byte;
		}
	}

	static bool Diff(const FQueryHash& A, const FQueryHash& B, const Ness::FBindContext&) { return A != B; }
};

// uLang::CUTF8String: one member, a range of the UTF-8 code units, with no terminator.
struct FULangStringNessBinding : Ness::ICustomBinding
{
	using Type = uLang::CUTF8String;
	const Ness::FMemberId MemberIds[1];

	template <class Ids>
	FULangStringNessBinding(Ness::TCustomSpecifier<Ids, 1>& Spec)
		: MemberIds{Ids::IndexMember("Text")}
	{
		Spec.Members[0] = Ness::FMemberSpec(Ness::ESizeType::S32, Ness::FMemberSpec(Ness::SpecUtf8));
	}

	void Save(Ness::FMemberBuilder& Dst, const uLang::CUTF8String& Src, const uLang::CUTF8String* Default, const Ness::FSaveContext& Context) const
	{
		const UTF8CHAR* Text = reinterpret_cast<const UTF8CHAR*>(Src.AsCString());
		Dst.AddRange(MemberIds[0], Ness::BuildLeafRange(Context.Scratch, Ness::ESizeType::S32, Text, static_cast<uint64>(Src.ByteLen())));
	}

	void Load(uLang::CUTF8String& Dst, Ness::FStructLoadView Src, Ness::ECustomLoadMethod Method) const
	{
		const auto Text = Ness::FMemberLoader(Src).GrabRange().AsLeaves().As<UTF8CHAR>();
		Dst = uLang::CUTF8String(uLang::CUTF8StringView(reinterpret_cast<const char*>(Text.begin()), static_cast<size_t>(Text.Num())));
	}

	static bool Diff(const uLang::CUTF8String& A, const uLang::CUTF8String& B, const Ness::FBindContext&) { return A != B; }
};
NESS_BLOB_BIND_CUSTOM_STRUCT(FQueryHashNessBinding);
NESS_BLOB_BIND_CUSTOM_STRUCT(FULangStringNessBinding);

FString GetNessTypeNameUntyped(Ness::FDeclId Id)
{
	return GetNessGlobals().Debug.Print(Ness::FStructId(Id));
}

// The schemas a type is saved with: its struct and every struct and enum it reaches through its members, each with
// every declared member or enumerator. They do not depend on the value saved, so a blob does not carry them.
struct FNessTypeSchemas
{
	explicit FNessTypeSchemas(FNessGlobals& Globals)
		: Declarations(Globals.Enums, {Globals.Schemas, Globals.Customs})
	{
	}

	const Ness::FBindDeclarations Declarations;
	Ness::FBuiltSchemas Schemas; // The type's struct is first
	TArray<TUniquePtr<Ness::FDeepMemberType>> Members; // What Schemas points at
	TArray<uint16> Versions; // Declared version of each struct in Schemas

	// See HashNessSchema
	FQueryHash Hash;

	// Writes the members of a value
	TUniquePtr<Ness::FWriter> Writer;

	// The schemas as the writer saves them, read back as a blob that carried them would be. Mounted for the life
	// of the process.
	TArray64<uint8> SavedSchemas;
	TUniquePtr<Ness::FIdTranslator> Translator;
	const Ness::FSchemaBatch* TranslatedSchemas = nullptr;
	Ness::FSchemaBatchId Batch;
	Ness::FLoadBatchPtr Plans;
};

static constexpr Ness::FStructSchemaId GNessRootSchemaId{0};

struct FNessTypeSchemasBuilder
{
	const FNessGlobals& Globals;
	FNessTypeSchemas& Out;
	TSet<Ness::FStructId> Structs; // By declaration id
	TSet<Ness::FEnumId> Enums;

	void AddStruct(Ness::FStructId Id)
	{
		const Ness::FStructDeclaration* Declaration = Out.Declarations.Find(Id);
		checkf(Declaration != nullptr, TEXT("Struct '%s' is not declared."), *Globals.Debug.Print(Id));

		const Ness::FStructId DeclId(Declaration->Id);
		bool bSeen = false;
		Structs.Add(DeclId, &bSeen);
		if (bSeen)
		{
			return;
		}
		checkf(!Declaration->Super, TEXT("Struct '%s' has a super, which is not supported."), *Globals.Debug.Print(DeclId));

		// Added before its members, so that a struct comes before the structs it reaches.
		const int32 Index = Out.Schemas.Structs.Num();
		const bool bDense = Declaration->Occupancy == Ness::EMemberPresence::RequireAll;
		Out.Schemas.Structs.Add(Ness::FBuiltStructSchema{Globals.Names.Resolve(DeclId), DeclId, Ness::ToOptionalStruct(Declaration->Super), bDense});
		Out.Versions.Add(Declaration->Version);

		TArray<Ness::FMemberId> MemberNames;
		TArray<const Ness::FDeepMemberType*> MemberDeepTypes;
		Ness::FDeclarationVisitor Members(*Declaration);
		for (const Ness::FMemberId Name : Declaration->GetMemberOrder())
		{
			const Ness::FDeepMemberType& Member = *Out.Members.Add_GetRef(MakeUnique<Ness::FDeepMemberType>(Members.GrabMember()));
			MemberNames.Add(Name);
			MemberDeepTypes.Add(&Member);

			// A dynamic struct member has no id
			if (Member.InnermostId)
			{
				if (Member.GetInnermostType().IsStruct())
				{
					AddStruct(Member.InnermostId.Get().AsStructBindId());
				}
				else
				{
					AddEnum(Member.InnermostId.Get().AsEnum());
				}
			}
		}

		Out.Schemas.Structs[Index].MemberNames = MoveTemp(MemberNames);
		Out.Schemas.Structs[Index].MemberDeepTypes = MoveTemp(MemberDeepTypes);
	}

	void AddEnum(Ness::FEnumId Id)
	{
		const Ness::FEnumDeclaration* Declaration = Out.Declarations.Find(Id);
		checkf(Declaration != nullptr, TEXT("Enum '%s' is not declared."), *Globals.Debug.Print(Id));

		bool bSeen = false;
		Enums.Add(Id, &bSeen);
		if (bSeen)
		{
			return;
		}

		Ness::FBuiltEnumSchema& Schema = Out.Schemas.Enums.Add_GetRef(Ness::FBuiltEnumSchema{Declaration->Type, Id});
		Schema.Mode = Declaration->Mode;
		Schema.Width = Declaration->Width;
		for (const Ness::FEnumerator Enumerator : Declaration->GetEnumerators())
		{
			Schema.Names.Add(Enumerator.Name);
			Schema.Constants.Add(Enumerator.Constant);
		}
	}
};

// Built when a type is first saved or loaded, and kept for the life of the process.
static const FNessTypeSchemas& GetNessTypeSchemas(Ness::FSplitStructId Id)
{
	static TMap<Ness::FStructId, TUniquePtr<FNessTypeSchemas>> TypeSchemas;

	const Ness::FStructId DeclId(Id.DeclId);
	if (const TUniquePtr<FNessTypeSchemas>* Found = TypeSchemas.Find(DeclId))
	{
		return **Found;
	}

	FNessGlobals& Globals = GetNessGlobals();
	TUniquePtr<FNessTypeSchemas> New = MakeUnique<FNessTypeSchemas>(Globals);
	FNessTypeSchemasBuilder Builder{Globals, *New};
	Builder.AddStruct(Id.BindId);

	New->Writer = MakeUnique<Ness::FWriter>(Globals.Names, New->Declarations, New->Schemas, Ness::ESchemaFormat::StableNames);
	check(New->Writer->GetWriteId(DeclId) == GNessRootSchemaId);

	// What a blob of the type would have to carry to be read without this: the names, as text, and the schemas.
	// The saved schemas leave out the version a struct declares, so that is added.
	FQueryHashBuilder HashBuilder;
	const auto HashSize = [&HashBuilder](int64 Size)
	{
		HashBuilder.Update(&Size, sizeof(Size));
	};

	TArray<Ness::UE::FSensitiveName> Names;
	TUtf8StringBuilder<256> NameText;
	for (const Ness::FNameId NameId : New->Writer->GetUsedNames())
	{
		const Ness::UE::FSensitiveName Name = Globals.Names.ResolveName(NameId);
		Names.Add(Name);

		NameText.Reset();
		Name.AppendString(NameText);
		HashSize(NameText.Len());
		HashBuilder.Update(NameText.GetData(), static_cast<uint64>(NameText.Len()));
	}

	New->Writer->WriteSchemas(New->SavedSchemas);
	HashSize(New->SavedSchemas.Num());
	HashBuilder.Update(New->SavedSchemas.GetData(), static_cast<uint64>(New->SavedSchemas.Num()));
	HashBuilder.Update(New->Versions.GetData(), static_cast<uint64>(New->Versions.Num()) * sizeof(uint16));
	New->Hash = HashBuilder.Finalize();

	const Ness::FSchemaBatch* SavedSchemas = Ness::ValidateSchemas(MakeMemoryView(New->SavedSchemas));
	check(SavedSchemas != nullptr);

	// The saved schemas refer to names by index among the used names; translate them to the ids of this process
	New->Translator = MakeUnique<Ness::FIdTranslator>(Globals.Names, TConstArrayView<Ness::UE::FSensitiveName>(Names), *SavedSchemas);
	New->TranslatedSchemas = Ness::CreateTranslatedSchemas(*SavedSchemas, New->Translator->Translation);
	New->Batch = Ness::MountReadSchemas(New->TranslatedSchemas);
	New->Plans = Ness::CreateLoadPlans(New->Batch, {Globals.Schemas, Globals.Customs}, New->Translator->Translation.GetStructIds(New->Schemas.Structs.Num()), Ness::ESchemaFormat::StableNames);

	return *TypeSchemas.Add(DeclId, MoveTemp(New));
}

FQueryHash HashNessSchemaUntyped(Ness::FSplitStructId Id)
{
	return GetNessTypeSchemas(Id).Hash;
}

// A blob is the members of the struct, written against the schemas of its type.

TArray64<uint8> SaveNessBlobUntyped(const void* Struct, Ness::FSplitStructId Id)
{
	FNessGlobals& Globals = GetNessGlobals();
	Ness::FScratchAllocator Scratch;

	const Ness::FBuiltStruct* Built = Ness::SaveStruct(Struct, Id.BindId, {Ness::FBindContext{{Globals.Schemas, Globals.Customs}, Ness::GNoDynamicIds}, Scratch});

	TArray64<uint8> Out;
	const Ness::FStructSchemaId SchemaId = GetNessTypeSchemas(Id).Writer->WriteMembers(Out, Id.DeclId, *Built);
	check(SchemaId == GNessRootSchemaId);
	return Out;
}

bool LoadNessBlobUntyped(FMemoryView Blob, void* Struct, Ness::FSplitStructId Id)
{
	Ness::LoadStruct(Struct, Ness::FStructView::MakeValues(Blob), GNessRootSchemaId, *GetNessTypeSchemas(Id).Plans);
	return true;
}
