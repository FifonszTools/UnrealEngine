// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "Containers/VersePath.h"
#include "NessBind.h"
#include "NessBindCpp.h"
#include "NessBuild.h"
#include "NessLoadMember.h"
#include "NessSave.h"
#include "NessSaveMember.h"
#include "NessSpecify.h"
#include "Nodes/VerseCodeModelBlockClause.h"
#include "Nodes/VerseCodeModelClass.h"
#include "Nodes/VerseCodeModelField.h"
#include "Nodes/VerseCodeModelFunction.h"
#include "Nodes/VerseCodeModelValue.h"
#include "Nodes/VerseCodeModelVerseModule.h"
#include "Templates/SharedPointer.h"
#include "UObject/NameTypes.h"
#include "VerseCodeModelNessReflection.h"
#include "VerseCodeModelNessWorkarounds.h"

namespace UE::VerseCodeModel::Serialization::Private
{

namespace ModulePathSerializedNames
{
inline constexpr ANSICHAR Spelling[] = "Spelling";
}

struct FModulePathBinding : Ness::ICustomBinding
{
	using Type = FVerseCodeModelModulePath;

	const Ness::FMemberId MemberIds[1];

	const Ness::TMemberSerializer<FString> Spelling;

	template <class Ids>
	explicit FModulePathBinding(Ness::TCustomSpecifier<Ids, 1>& Spec)
		: MemberIds{ Ids::IndexMember(ModulePathSerializedNames::Spelling) }
		, Spelling(Spec, { MemberIds[0] })
	{
		Spec.SetMembers(Spelling.SpecMember());
	}

	void Save(Ness::FMemberBuilder& Dst, const FVerseCodeModelModulePath& Src, const FVerseCodeModelModulePath* Default, const Ness::FSaveContext& Ctx) const;

	void Load(FVerseCodeModelModulePath& Dst, Ness::FStructLoadView Src, Ness::ECustomLoadMethod Method) const;

	static bool Diff(const FVerseCodeModelModulePath& A, const FVerseCodeModelModulePath& B, const Ness::FBindContext& Ctx) { return !(A == B); }
};

namespace AccessSpecifierSerializedNames
{
inline constexpr ANSICHAR Level[] = "Level";
inline constexpr ANSICHAR Scopes[] = "Scopes";
}

struct FAccessSpecifierBinding : Ness::ICustomBinding
{
	using Type = FVerseCodeModelAccessSpecifier;

	const Ness::FMemberId MemberIds[2];
	const TEnumMemberSerializer<EVerseCodeModelAccess> Level;
	const Ness::TMemberSerializer<TArray<FVerseCodeModelModulePath>> Scopes;

	template <class Ids>
	explicit FAccessSpecifierBinding(Ness::TCustomSpecifier<Ids, 2>& Spec)
		: MemberIds{ Ids::IndexMember(AccessSpecifierSerializedNames::Level), Ids::IndexMember(AccessSpecifierSerializedNames::Scopes) }
		, Level(Spec, { MemberIds[0] })
		, Scopes(Spec, { MemberIds[1] })
	{
		Spec.SetMembers(Level.SpecMember(), Scopes.SpecMember());
	}

	void Save(Ness::FMemberBuilder& Dst, const FVerseCodeModelAccessSpecifier& Src, const FVerseCodeModelAccessSpecifier* Default, const Ness::FSaveContext& Ctx) const;

	void Load(FVerseCodeModelAccessSpecifier& Dst, Ness::FStructLoadView Src, Ness::ECustomLoadMethod Method) const;

	static bool Diff(const FVerseCodeModelAccessSpecifier& A, const FVerseCodeModelAccessSpecifier& B, const Ness::FBindContext& Ctx) { return !(A == B); }
};

namespace AccessSerializedNames
{
inline constexpr ANSICHAR Specifier[] = "Specifier";
inline constexpr ANSICHAR SourceSpecifier[] = "SourceSpecifier";
inline constexpr ANSICHAR bExplicit[] = "bExplicit";
inline constexpr ANSICHAR bSourceExplicit[] = "bSourceExplicit";
}

struct FAccessBinding : Ness::ICustomBinding
{
	using Type = FVerseCodeModelAccess;

	const Ness::FMemberId MemberIds[4];
	const Ness::TMemberSerializer<FVerseCodeModelAccessSpecifier> Specifier;
	const Ness::TMemberSerializer<FVerseCodeModelAccessSpecifier> SourceSpecifier;
	const Ness::TMemberSerializer<bool> bExplicit;
	const Ness::TMemberSerializer<bool> bSourceExplicit;

	template <class Ids>
	explicit FAccessBinding(Ness::TCustomSpecifier<Ids, 4>& Spec)
		: MemberIds{
			Ids::IndexMember(AccessSerializedNames::Specifier),
			Ids::IndexMember(AccessSerializedNames::SourceSpecifier),
			Ids::IndexMember(AccessSerializedNames::bExplicit),
			Ids::IndexMember(AccessSerializedNames::bSourceExplicit) }
		, Specifier(Spec, { MemberIds[0] })
		, SourceSpecifier(Spec, { MemberIds[1] })
		, bExplicit(Spec, { MemberIds[2] })
		, bSourceExplicit(Spec, { MemberIds[3] })
	{
		Spec.SetMembers(Specifier.SpecMember(), SourceSpecifier.SpecMember(), bExplicit.SpecMember(), bSourceExplicit.SpecMember());
	}

	void Save(Ness::FMemberBuilder& Dst, const FVerseCodeModelAccess& Src, const FVerseCodeModelAccess* Default, const Ness::FSaveContext& Ctx) const;

	void Load(FVerseCodeModelAccess& Dst, Ness::FStructLoadView Src, Ness::ECustomLoadMethod Method) const;

	bool Diff(const FVerseCodeModelAccess& A, const FVerseCodeModelAccess& B, const Ness::FBindContext& Ctx) const;
};

namespace EffectSetSerializedNames
{
inline constexpr ANSICHAR Effects[] = "Effects";
}

struct FEffectSetBinding : Ness::ICustomBinding
{
	using Type = FVerseCodeModelEffectSet;

	const Ness::FMemberId MemberIds[1];

	const Ness::TMemberSerializer<TArray<EVerseCodeModelEffect>> Effects;

	template <class Ids>
	explicit FEffectSetBinding(Ness::TCustomSpecifier<Ids, 1>& Spec)
		: MemberIds{ Ids::IndexMember(EffectSetSerializedNames::Effects) }
		, Effects(Spec, { MemberIds[0] })
	{
		Spec.SetMembers(Effects.SpecMember());
	}

	void Save(Ness::FMemberBuilder& Dst, const FVerseCodeModelEffectSet& Src, const FVerseCodeModelEffectSet* Default, const Ness::FSaveContext& Ctx) const;

	void Load(FVerseCodeModelEffectSet& Dst, Ness::FStructLoadView Src, Ness::ECustomLoadMethod Method) const;

	static bool Diff(const FVerseCodeModelEffectSet& A, const FVerseCodeModelEffectSet& B, const Ness::FBindContext& Ctx) { return !(A == B); }
};

namespace ClassSerializedNames
{
inline constexpr ANSICHAR VersePath[] = "VersePath";
inline constexpr ANSICHAR Fields[] = "Fields";
inline constexpr ANSICHAR SourceFieldNum[] = "SourceFieldNum";
inline constexpr ANSICHAR Supertypes[] = "Supertypes";
inline constexpr ANSICHAR ClassKind[] = "ClassKind";
inline constexpr ANSICHAR Specifiers[] = "Specifiers";
inline constexpr ANSICHAR SourceSpecifiers[] = "SourceSpecifiers";
inline constexpr ANSICHAR WriteIntent[] = "WriteIntent";
inline constexpr ANSICHAR Functions[] = "Functions";
inline constexpr ANSICHAR SourceFunctionNum[] = "SourceFunctionNum";
inline constexpr ANSICHAR Access[] = "Access";
inline constexpr ANSICHAR ConstructorAccess[] = "ConstructorAccess";
inline constexpr ANSICHAR Authorship[] = "Authorship";
inline constexpr ANSICHAR Attributes[] = "Attributes";
inline constexpr ANSICHAR SourceAttributes[] = "SourceAttributes";
inline constexpr ANSICHAR SourceVersePath[] = "SourceVersePath";
inline constexpr ANSICHAR RenamedReferences[] = "RenamedReferences";
inline constexpr ANSICHAR BlockClauses[] = "BlockClauses";
inline constexpr ANSICHAR SourceBlockClauseNum[] = "SourceBlockClauseNum";
inline constexpr ANSICHAR Effects[] = "Effects";
inline constexpr ANSICHAR SourceEffects[] = "SourceEffects";
}

struct FClassBinding : Ness::ICustomBinding
{
	using Type = FVerseCodeModelClass;

	const Ness::FMemberId MemberIds[21];
	const Ness::TMemberSerializer<UE::Core::FVersePath> VersePath;
	const Ness::TMemberSerializer<TArray<TSharedRef<FVerseCodeModelField>>> Fields;
	const Ness::TMemberSerializer<int32> SourceFieldNum;
	const Ness::TMemberSerializer<TArray<FVerseCodeModelSupertype>> Supertypes;
	const TEnumMemberSerializer<EVerseCodeModelClassKind> ClassKind;
	const Ness::TMemberSerializer<TArray<EVerseCodeModelClassSpecifier>> Specifiers;
	const Ness::TMemberSerializer<TArray<EVerseCodeModelClassSpecifier>> SourceSpecifiers;
	const TEnumMemberSerializer<EVerseCodeModelWriteIntent> WriteIntent;
	const Ness::TMemberSerializer<TArray<TSharedRef<FVerseCodeModelFunction>>> Functions;
	const Ness::TMemberSerializer<int32> SourceFunctionNum;
	const Ness::TMemberSerializer<FVerseCodeModelAccess> Access;
	const Ness::TMemberSerializer<FVerseCodeModelAccess> ConstructorAccess;
	const TEnumMemberSerializer<EVerseCodeModelClassAuthorship> Authorship;
	const Ness::TMemberSerializer<TArray<FVerseCodeModelAttribute>> Attributes;
	const Ness::TMemberSerializer<TArray<FVerseCodeModelAttribute>> SourceAttributes;
	const Ness::TMemberSerializer<UE::Core::FVersePath> SourceVersePath;
	const Ness::TMemberSerializer<TArray<UE::Core::FVersePath>> RenamedReferences;
	const Ness::TMemberSerializer<TArray<TSharedRef<FVerseCodeModelBlockClause>>> BlockClauses;
	const Ness::TMemberSerializer<int32> SourceBlockClauseNum;
	const Ness::TMemberSerializer<FVerseCodeModelEffectSet> Effects;
	const Ness::TMemberSerializer<FVerseCodeModelEffectSet> SourceEffects;

	template <class Ids>
	explicit FClassBinding(Ness::TCustomSpecifier<Ids, 21>& Spec)
		: MemberIds{
			Ids::IndexMember(ClassSerializedNames::VersePath),
			Ids::IndexMember(ClassSerializedNames::Fields),
			Ids::IndexMember(ClassSerializedNames::SourceFieldNum),
			Ids::IndexMember(ClassSerializedNames::Supertypes),
			Ids::IndexMember(ClassSerializedNames::ClassKind),
			Ids::IndexMember(ClassSerializedNames::Specifiers),
			Ids::IndexMember(ClassSerializedNames::SourceSpecifiers),
			Ids::IndexMember(ClassSerializedNames::WriteIntent),
			Ids::IndexMember(ClassSerializedNames::Functions),
			Ids::IndexMember(ClassSerializedNames::SourceFunctionNum),
			Ids::IndexMember(ClassSerializedNames::Access),
			Ids::IndexMember(ClassSerializedNames::ConstructorAccess),
			Ids::IndexMember(ClassSerializedNames::Authorship),
			Ids::IndexMember(ClassSerializedNames::Attributes),
			Ids::IndexMember(ClassSerializedNames::SourceAttributes),
			Ids::IndexMember(ClassSerializedNames::SourceVersePath),
			Ids::IndexMember(ClassSerializedNames::RenamedReferences),
			Ids::IndexMember(ClassSerializedNames::BlockClauses),
			Ids::IndexMember(ClassSerializedNames::SourceBlockClauseNum),
			Ids::IndexMember(ClassSerializedNames::Effects),
			Ids::IndexMember(ClassSerializedNames::SourceEffects) }
		, VersePath(Spec, { MemberIds[0] })
		, Fields(Spec, { MemberIds[1] })
		, SourceFieldNum(Spec, { MemberIds[2] })
		, Supertypes(Spec, { MemberIds[3] })
		, ClassKind(Spec, { MemberIds[4] })
		, Specifiers(Spec, { MemberIds[5] })
		, SourceSpecifiers(Spec, { MemberIds[6] })
		, WriteIntent(Spec, { MemberIds[7] })
		, Functions(Spec, { MemberIds[8] })
		, SourceFunctionNum(Spec, { MemberIds[9] })
		, Access(Spec, { MemberIds[10] })
		, ConstructorAccess(Spec, { MemberIds[11] })
		, Authorship(Spec, { MemberIds[12] })
		, Attributes(Spec, { MemberIds[13] })
		, SourceAttributes(Spec, { MemberIds[14] })
		, SourceVersePath(Spec, { MemberIds[15] })
		, RenamedReferences(Spec, { MemberIds[16] })
		, BlockClauses(Spec, { MemberIds[17] })
		, SourceBlockClauseNum(Spec, { MemberIds[18] })
		, Effects(Spec, { MemberIds[19] })
		, SourceEffects(Spec, { MemberIds[20] })
	{
		Spec.SetMembers(VersePath.SpecMember(), Fields.SpecMember(), SourceFieldNum.SpecMember(),
			Supertypes.SpecMember(), ClassKind.SpecMember(), Specifiers.SpecMember(), SourceSpecifiers.SpecMember(), WriteIntent.SpecMember(),
			Functions.SpecMember(), SourceFunctionNum.SpecMember(), Access.SpecMember(),
			ConstructorAccess.SpecMember(), Authorship.SpecMember(), Attributes.SpecMember(), SourceAttributes.SpecMember(),
			SourceVersePath.SpecMember(), RenamedReferences.SpecMember(), BlockClauses.SpecMember(), SourceBlockClauseNum.SpecMember(),
			Effects.SpecMember(), SourceEffects.SpecMember());
	}

	void Save(Ness::FMemberBuilder& Dst, const FVerseCodeModelClass& Src, const FVerseCodeModelClass* Default, const Ness::FSaveContext& Ctx) const;

	void Load(FVerseCodeModelClass& Dst, Ness::FStructLoadView Src, Ness::ECustomLoadMethod Method) const;

	bool Diff(const FVerseCodeModelClass& A, const FVerseCodeModelClass& B, const Ness::FBindContext& Ctx) const;
};

namespace ModuleSerializedNames
{
inline constexpr ANSICHAR VersePath[] = "VersePath";
inline constexpr ANSICHAR Fields[] = "Fields";
inline constexpr ANSICHAR SourceFieldNum[] = "SourceFieldNum";
inline constexpr ANSICHAR Functions[] = "Functions";
inline constexpr ANSICHAR SourceFunctionNum[] = "SourceFunctionNum";
inline constexpr ANSICHAR WriteIntent[] = "WriteIntent";
}

struct FModuleBinding : Ness::ICustomBinding
{
	using Type = FVerseCodeModelVerseModule;

	const Ness::FMemberId MemberIds[6];
	const Ness::TMemberSerializer<UE::Core::FVersePath> VersePath;
	const Ness::TMemberSerializer<TArray<TSharedRef<FVerseCodeModelField>>> Fields;
	const Ness::TMemberSerializer<int32> SourceFieldNum;
	const Ness::TMemberSerializer<TArray<TSharedRef<FVerseCodeModelFunction>>> Functions;
	const Ness::TMemberSerializer<int32> SourceFunctionNum;
	const TEnumMemberSerializer<EVerseCodeModelWriteIntent> WriteIntent;

	template <class Ids>
	explicit FModuleBinding(Ness::TCustomSpecifier<Ids, 6>& Spec)
		: MemberIds{
			Ids::IndexMember(ModuleSerializedNames::VersePath),
			Ids::IndexMember(ModuleSerializedNames::Fields),
			Ids::IndexMember(ModuleSerializedNames::SourceFieldNum),
			Ids::IndexMember(ModuleSerializedNames::Functions),
			Ids::IndexMember(ModuleSerializedNames::SourceFunctionNum),
			Ids::IndexMember(ModuleSerializedNames::WriteIntent) }
		, VersePath(Spec, { MemberIds[0] })
		, Fields(Spec, { MemberIds[1] })
		, SourceFieldNum(Spec, { MemberIds[2] })
		, Functions(Spec, { MemberIds[3] })
		, SourceFunctionNum(Spec, { MemberIds[4] })
		, WriteIntent(Spec, { MemberIds[5] })
	{
		Spec.SetMembers(VersePath.SpecMember(), Fields.SpecMember(), SourceFieldNum.SpecMember(), Functions.SpecMember(),
			SourceFunctionNum.SpecMember(), WriteIntent.SpecMember());
	}

	void Save(Ness::FMemberBuilder& Dst, const FVerseCodeModelVerseModule& Src, const FVerseCodeModelVerseModule* Default, const Ness::FSaveContext& Ctx) const;

	void Load(FVerseCodeModelVerseModule& Dst, Ness::FStructLoadView Src, Ness::ECustomLoadMethod Method) const;

	bool Diff(const FVerseCodeModelVerseModule& A, const FVerseCodeModelVerseModule& B, const Ness::FBindContext& Ctx) const;
};

namespace FieldSerializedNames
{
inline constexpr ANSICHAR SourceName[] = "SourceName";
inline constexpr ANSICHAR WriteIntent[] = "WriteIntent";
inline constexpr ANSICHAR Origin[] = "Origin";
inline constexpr ANSICHAR Storage[] = "Storage";
inline constexpr ANSICHAR SourceStorage[] = "SourceStorage";
inline constexpr ANSICHAR Initializer[] = "Initializer";
inline constexpr ANSICHAR Attributes[] = "Attributes";
inline constexpr ANSICHAR bHasAccessors[] = "bHasAccessors";
inline constexpr ANSICHAR Access[] = "Access";
inline constexpr ANSICHAR OverriddenVersePath[] = "OverriddenVersePath";
inline constexpr ANSICHAR OverriddenValue[] = "OverriddenValue";
inline constexpr ANSICHAR SourceAttributes[] = "SourceAttributes";
inline constexpr ANSICHAR VarAccess[] = "VarAccess";
inline constexpr ANSICHAR Specifiers[] = "Specifiers";
inline constexpr ANSICHAR SourceSpecifiers[] = "SourceSpecifiers";
inline constexpr ANSICHAR SourceInitializer[] = "SourceInitializer";
}

/**
 * Everything a field holds but what it is constructed with: its name, its path and its value are saved by
 * FFieldRefBinding, before this.
 */
struct FFieldBinding : Ness::ICustomBinding
{
	using Type = FVerseCodeModelField;

	const Ness::FMemberId MemberIds[16];
	const Ness::TMemberSerializer<FName> SourceName;
	const TEnumMemberSerializer<EVerseCodeModelWriteIntent> WriteIntent;
	const TEnumMemberSerializer<EVerseCodeModelMemberOrigin> Origin;
	const TEnumMemberSerializer<EVerseCodeModelFieldStorage> Storage;
	const TEnumMemberSerializer<EVerseCodeModelFieldStorage> SourceStorage;
	const TEnumMemberSerializer<EVerseCodeModelFieldInitializer> Initializer;
	const Ness::TMemberSerializer<TArray<FVerseCodeModelAttribute>> Attributes;
	const Ness::TMemberSerializer<bool> bHasAccessors;
	const Ness::TMemberSerializer<FVerseCodeModelAccess> Access;
	const Ness::TMemberSerializer<UE::Core::FVersePath> OverriddenVersePath;
	const Ness::TMemberSerializer<TSharedPtr<FVerseCodeModelValue>> OverriddenValue;
	const Ness::TMemberSerializer<TArray<FVerseCodeModelAttribute>> SourceAttributes;
	const Ness::TMemberSerializer<FVerseCodeModelAccess> VarAccess;
	const Ness::TMemberSerializer<TArray<EVerseCodeModelMemberSpecifier>> Specifiers;
	const Ness::TMemberSerializer<TArray<EVerseCodeModelMemberSpecifier>> SourceSpecifiers;
	const TEnumMemberSerializer<EVerseCodeModelFieldInitializer> SourceInitializer;

	template <class Ids>
	explicit FFieldBinding(Ness::TCustomSpecifier<Ids, 16>& Spec)
		: MemberIds{
			Ids::IndexMember(FieldSerializedNames::SourceName),
			Ids::IndexMember(FieldSerializedNames::WriteIntent),
			Ids::IndexMember(FieldSerializedNames::Origin),
			Ids::IndexMember(FieldSerializedNames::Storage),
			Ids::IndexMember(FieldSerializedNames::SourceStorage),
			Ids::IndexMember(FieldSerializedNames::Initializer),
			Ids::IndexMember(FieldSerializedNames::Attributes),
			Ids::IndexMember(FieldSerializedNames::bHasAccessors),
			Ids::IndexMember(FieldSerializedNames::Access),
			Ids::IndexMember(FieldSerializedNames::OverriddenVersePath),
			Ids::IndexMember(FieldSerializedNames::OverriddenValue),
			Ids::IndexMember(FieldSerializedNames::SourceAttributes),
			Ids::IndexMember(FieldSerializedNames::VarAccess),
			Ids::IndexMember(FieldSerializedNames::Specifiers),
			Ids::IndexMember(FieldSerializedNames::SourceSpecifiers),
			Ids::IndexMember(FieldSerializedNames::SourceInitializer) }
		, SourceName(Spec, { MemberIds[0] })
		, WriteIntent(Spec, { MemberIds[1] })
		, Origin(Spec, { MemberIds[2] })
		, Storage(Spec, { MemberIds[3] })
		, SourceStorage(Spec, { MemberIds[4] })
		, Initializer(Spec, { MemberIds[5] })
		, Attributes(Spec, { MemberIds[6] })
		, bHasAccessors(Spec, { MemberIds[7] })
		, Access(Spec, { MemberIds[8] })
		, OverriddenVersePath(Spec, { MemberIds[9] })
		, OverriddenValue(Spec, { MemberIds[10] })
		, SourceAttributes(Spec, { MemberIds[11] })
		, VarAccess(Spec, { MemberIds[12] })
		, Specifiers(Spec, { MemberIds[13] })
		, SourceSpecifiers(Spec, { MemberIds[14] })
		, SourceInitializer(Spec, { MemberIds[15] })
	{
		Spec.SetMembers(SourceName.SpecMember(),
			WriteIntent.SpecMember(), Origin.SpecMember(), Storage.SpecMember(), SourceStorage.SpecMember(), Initializer.SpecMember(),
			Attributes.SpecMember(), bHasAccessors.SpecMember(), Access.SpecMember(), OverriddenVersePath.SpecMember(),
			OverriddenValue.SpecMember(), SourceAttributes.SpecMember(), VarAccess.SpecMember(), Specifiers.SpecMember(), SourceSpecifiers.SpecMember(),
			SourceInitializer.SpecMember());
	}

	void Save(Ness::FMemberBuilder& Dst, const FVerseCodeModelField& Src, const FVerseCodeModelField* Default, const Ness::FSaveContext& Ctx) const;

	void Load(FVerseCodeModelField& Dst, Ness::FStructLoadView Src, Ness::ECustomLoadMethod Method) const;

	bool Diff(const FVerseCodeModelField& A, const FVerseCodeModelField& B, const Ness::FBindContext& Ctx) const;
};

namespace FunctionSerializedNames
{
inline constexpr ANSICHAR SourceName[] = "SourceName";
inline constexpr ANSICHAR WriteIntent[] = "WriteIntent";
inline constexpr ANSICHAR Origin[] = "Origin";
inline constexpr ANSICHAR Access[] = "Access";
inline constexpr ANSICHAR Attributes[] = "Attributes";
inline constexpr ANSICHAR DeclarationText[] = "DeclarationText";
inline constexpr ANSICHAR Parsed[] = "Parsed";
inline constexpr ANSICHAR Implementation[] = "Implementation";
inline constexpr ANSICHAR OverriddenVersePath[] = "OverriddenVersePath";
inline constexpr ANSICHAR Specifiers[] = "Specifiers";
inline constexpr ANSICHAR Signature[] = "Signature";
inline constexpr ANSICHAR SourceAttributes[] = "SourceAttributes";
inline constexpr ANSICHAR SourceSpecifiers[] = "SourceSpecifiers";
}

/** Everything a function holds but what it is constructed with: its name and its path are saved by FFunctionRefBinding, before this. */
struct FFunctionBinding : Ness::ICustomBinding
{
	using Type = FVerseCodeModelFunction;

	const Ness::FMemberId MemberIds[13];
	const Ness::TMemberSerializer<FName> SourceName;
	const TEnumMemberSerializer<EVerseCodeModelWriteIntent> WriteIntent;
	const TEnumMemberSerializer<EVerseCodeModelMemberOrigin> Origin;
	const Ness::TMemberSerializer<FVerseCodeModelAccess> Access;
	const Ness::TMemberSerializer<TArray<FVerseCodeModelAttribute>> Attributes;
	const Ness::TMemberSerializer<FString> DeclarationText;
	const Ness::TMemberSerializer<FVerseCodeModelParsedDeclaration> Parsed;
	const TEnumMemberSerializer<EVerseCodeModelFunctionImplementation> Implementation;
	const Ness::TMemberSerializer<UE::Core::FVersePath> OverriddenVersePath;
	const Ness::TMemberSerializer<TArray<EVerseCodeModelMemberSpecifier>> Specifiers;
	const Ness::TMemberSerializer<FString> Signature;
	const Ness::TMemberSerializer<TArray<FVerseCodeModelAttribute>> SourceAttributes;
	const Ness::TMemberSerializer<TArray<EVerseCodeModelMemberSpecifier>> SourceSpecifiers;

	template <class Ids>
	explicit FFunctionBinding(Ness::TCustomSpecifier<Ids, 13>& Spec)
		: MemberIds{
			Ids::IndexMember(FunctionSerializedNames::SourceName),
			Ids::IndexMember(FunctionSerializedNames::WriteIntent),
			Ids::IndexMember(FunctionSerializedNames::Origin),
			Ids::IndexMember(FunctionSerializedNames::Access),
			Ids::IndexMember(FunctionSerializedNames::Attributes),
			Ids::IndexMember(FunctionSerializedNames::DeclarationText),
			Ids::IndexMember(FunctionSerializedNames::Parsed),
			Ids::IndexMember(FunctionSerializedNames::Implementation),
			Ids::IndexMember(FunctionSerializedNames::OverriddenVersePath),
			Ids::IndexMember(FunctionSerializedNames::Specifiers),
			Ids::IndexMember(FunctionSerializedNames::Signature),
			Ids::IndexMember(FunctionSerializedNames::SourceAttributes),
			Ids::IndexMember(FunctionSerializedNames::SourceSpecifiers) }
		, SourceName(Spec, { MemberIds[0] })
		, WriteIntent(Spec, { MemberIds[1] })
		, Origin(Spec, { MemberIds[2] })
		, Access(Spec, { MemberIds[3] })
		, Attributes(Spec, { MemberIds[4] })
		, DeclarationText(Spec, { MemberIds[5] })
		, Parsed(Spec, { MemberIds[6] })
		, Implementation(Spec, { MemberIds[7] })
		, OverriddenVersePath(Spec, { MemberIds[8] })
		, Specifiers(Spec, { MemberIds[9] })
		, Signature(Spec, { MemberIds[10] })
		, SourceAttributes(Spec, { MemberIds[11] })
		, SourceSpecifiers(Spec, { MemberIds[12] })
	{
		Spec.SetMembers(SourceName.SpecMember(), WriteIntent.SpecMember(), Origin.SpecMember(), Access.SpecMember(), Attributes.SpecMember(), DeclarationText.SpecMember(), Parsed.SpecMember(), Implementation.SpecMember(), OverriddenVersePath.SpecMember(), Specifiers.SpecMember(), Signature.SpecMember(), SourceAttributes.SpecMember(), SourceSpecifiers.SpecMember());
	}

	void Save(Ness::FMemberBuilder& Dst, const FVerseCodeModelFunction& Src, const FVerseCodeModelFunction* Default, const Ness::FSaveContext& Ctx) const;

	void Load(FVerseCodeModelFunction& Dst, Ness::FStructLoadView Src, Ness::ECustomLoadMethod Method) const;

	bool Diff(const FVerseCodeModelFunction& A, const FVerseCodeModelFunction& B, const Ness::FBindContext& Ctx) const;
};

namespace BlockClauseSerializedNames
{
inline constexpr ANSICHAR WriteIntent[] = "WriteIntent";
}

/** Everything a block clause holds but what it is constructed with: its body text and its rank in the source are saved by FBlockClauseRefBinding, before this. */
struct FBlockClauseBinding : Ness::ICustomBinding
{
	using Type = FVerseCodeModelBlockClause;

	const Ness::FMemberId MemberIds[1];
	const TEnumMemberSerializer<EVerseCodeModelWriteIntent> WriteIntent;

	template <class Ids>
	explicit FBlockClauseBinding(Ness::TCustomSpecifier<Ids, 1>& Spec)
		: MemberIds{ Ids::IndexMember(BlockClauseSerializedNames::WriteIntent) }
		, WriteIntent(Spec, { MemberIds[0] })
	{
		Spec.SetMembers(WriteIntent.SpecMember());
	}

	void Save(Ness::FMemberBuilder& Dst, const FVerseCodeModelBlockClause& Src, const FVerseCodeModelBlockClause* Default, const Ness::FSaveContext& Ctx) const;

	void Load(FVerseCodeModelBlockClause& Dst, Ness::FStructLoadView Src, Ness::ECustomLoadMethod Method) const;

	bool Diff(const FVerseCodeModelBlockClause& A, const FVerseCodeModelBlockClause& B, const Ness::FBindContext& Ctx) const;
};

namespace TypeSerializedNames
{
inline constexpr ANSICHAR Formers[] = "Formers";
inline constexpr ANSICHAR Kind[] = "Kind";
inline constexpr ANSICHAR VersePath[] = "VersePath";
inline constexpr ANSICHAR Text[] = "Text";
inline constexpr ANSICHAR Operands[] = "Operands";
inline constexpr ANSICHAR SubtypeConstraint[] = "SubtypeConstraint";
}

struct FTypeBinding : Ness::ICustomBinding
{
	using Type = FVerseCodeModelType;

	const Ness::FMemberId MemberIds[6];
	const Ness::TMemberSerializer<TArray<EVerseCodeModelTypeFormer>> Formers;
	const TEnumMemberSerializer<EVerseCodeModelTypeKind> Kind;
	const Ness::TMemberSerializer<UE::Core::FVersePath> VersePath;
	const Ness::TMemberSerializer<FString> Text;
	const Ness::TMemberSerializer<TArray<FVerseCodeModelType>> Operands;
	const TEnumMemberSerializer<EVerseCodeModelSubtypeConstraint> SubtypeConstraint;

	template <class Ids>
	explicit FTypeBinding(Ness::TCustomSpecifier<Ids, 6>& Spec)
		: MemberIds{
			Ids::IndexMember(TypeSerializedNames::Formers),
			Ids::IndexMember(TypeSerializedNames::Kind),
			Ids::IndexMember(TypeSerializedNames::VersePath),
			Ids::IndexMember(TypeSerializedNames::Text),
			Ids::IndexMember(TypeSerializedNames::Operands),
			Ids::IndexMember(TypeSerializedNames::SubtypeConstraint) }
		, Formers(Spec, { MemberIds[0] })
		, Kind(Spec, { MemberIds[1] })
		, VersePath(Spec, { MemberIds[2] })
		, Text(Spec, { MemberIds[3] })
		, Operands(Spec, { MemberIds[4] })
		, SubtypeConstraint(Spec, { MemberIds[5] })
	{
		Spec.SetMembers(Formers.SpecMember(), Kind.SpecMember(), VersePath.SpecMember(), Text.SpecMember(), Operands.SpecMember(), SubtypeConstraint.SpecMember());
	}

	void Save(Ness::FMemberBuilder& Dst, const FVerseCodeModelType& Src, const FVerseCodeModelType* Default, const Ness::FSaveContext& Ctx) const;

	void Load(FVerseCodeModelType& Dst, Ness::FStructLoadView Src, Ness::ECustomLoadMethod Method) const;

	bool Diff(const FVerseCodeModelType& A, const FVerseCodeModelType& B, const Ness::FBindContext& Ctx) const;
};

namespace ValueBaseSerializedNames
{
inline constexpr ANSICHAR Original[] = "Original";
inline constexpr ANSICHAR DeclaredType[] = "DeclaredType";
}

/** The members FVerseCodeModelValue declares itself; each value class's binding holds the rest. */
struct FValueBaseBinding : Ness::ICustomBinding
{
	using Type = FVerseCodeModelValue;

	const Ness::FMemberId MemberIds[2];
	const Ness::TMemberSerializer<TSharedPtr<const FVerseCodeModelValue>> Original;
	const Ness::TMemberSerializer<FVerseCodeModelType> DeclaredType;

	template <class Ids>
	explicit FValueBaseBinding(Ness::TCustomSpecifier<Ids, 2>& Spec)
		: MemberIds{ Ids::IndexMember(ValueBaseSerializedNames::Original), Ids::IndexMember(ValueBaseSerializedNames::DeclaredType) }
		, Original(Spec, { MemberIds[0] })
		, DeclaredType(Spec, { MemberIds[1] })
	{
		Spec.SetMembers(Original.SpecMember(), DeclaredType.SpecMember());
	}

	void Save(Ness::FMemberBuilder& Dst, const FVerseCodeModelValue& Src, const FVerseCodeModelValue* Default, const Ness::FSaveContext& Ctx) const;

	void Load(FVerseCodeModelValue& Dst, Ness::FStructLoadView Src, Ness::ECustomLoadMethod Method) const;

	bool Diff(const FVerseCodeModelValue& A, const FVerseCodeModelValue& B, const Ness::FBindContext& Ctx) const;
};

namespace DefaultValueSerializedNames
{
inline constexpr ANSICHAR Value[] = "Value";
}

struct FDefaultValueBinding : Ness::ICustomBinding
{
	using Type = FVerseCodeModelDefaultValue;

	const Ness::FMemberId MemberIds[1];
	const Ness::TMemberSerializer<TSharedRef<const FVerseCodeModelValue>> Value;

	template <class Ids>
	explicit FDefaultValueBinding(Ness::TCustomSpecifier<Ids, 1>& Spec)
		: MemberIds{ Ids::IndexMember(DefaultValueSerializedNames::Value) }
		, Value(Spec, { MemberIds[0] })
	{
		Spec.SetMembers(Value.SpecMember());
	}

	void Save(
		Ness::FMemberBuilder& Dst,
		const FVerseCodeModelDefaultValue& Src,
		const FVerseCodeModelDefaultValue* Default,
		const Ness::FSaveContext& Ctx) const;

	void Load(FVerseCodeModelDefaultValue& Dst, Ness::FStructLoadView Src, Ness::ECustomLoadMethod Method) const;

	bool Diff(const FVerseCodeModelDefaultValue& A, const FVerseCodeModelDefaultValue& B, const Ness::FBindContext& Ctx) const;
};

namespace LiteralValueSerializedNames
{
inline constexpr ANSICHAR Value[] = "Value";
}

/**
 * One binding shape for the literal classes, whose only own member is the Value their template base declares.
 *
 * Trap, for every value class's binding: a load with ECustomLoadMethod::Construct is not given storage for the value.
 * A value can only be made through Make, so the binding puts the one it makes in the FValueConstruction of the load under
 * way (FLoadState::ValueConstruction) and must not touch Dst.
 */
template <typename LiteralValueClass>
struct TLiteralValueBinding : Ness::ICustomBinding
{
	using Type = LiteralValueClass;

	const Ness::FMemberId MemberIds[1];
	const Ness::TMemberSerializer<typename LiteralValueClass::FValueType> Value;

	template <class Ids>
	explicit TLiteralValueBinding(Ness::TCustomSpecifier<Ids, 1>& Spec)
		: MemberIds{ Ids::IndexMember(LiteralValueSerializedNames::Value) }
		, Value(Spec, { MemberIds[0] })
	{
		Spec.SetMembers(Value.SpecMember());
	}

	void Save(Ness::FMemberBuilder& Dst, const LiteralValueClass& Src, const LiteralValueClass* Default, const Ness::FSaveContext& Ctx) const;

	void Load(LiteralValueClass& Dst, Ness::FStructLoadView Src, Ness::ECustomLoadMethod Method) const;

	bool Diff(const LiteralValueClass& A, const LiteralValueClass& B, const Ness::FBindContext& Ctx) const;
};

namespace ArchetypeValueSerializedNames
{
inline constexpr ANSICHAR InstantiatedType[] = "InstantiatedType";
inline constexpr ANSICHAR bCanInstantiate[] = "bCanInstantiate";
inline constexpr ANSICHAR Children[] = "Children";
}

struct FArchetypeValueBinding : Ness::ICustomBinding
{
	using Type = FVerseCodeModelArchetypeValue;

	const Ness::FMemberId MemberIds[3];
	const Ness::TMemberSerializer<FVerseCodeModelType> InstantiatedType;
	const Ness::TMemberSerializer<bool> bCanInstantiate;
	const Ness::TMemberSerializer<TArray<FVerseCodeModelArchetypeValue::FChild>> Children;

	template <class Ids>
	explicit FArchetypeValueBinding(Ness::TCustomSpecifier<Ids, 3>& Spec)
		: MemberIds{
			Ids::IndexMember(ArchetypeValueSerializedNames::InstantiatedType),
			Ids::IndexMember(ArchetypeValueSerializedNames::bCanInstantiate),
			Ids::IndexMember(ArchetypeValueSerializedNames::Children) }
		, InstantiatedType(Spec, { MemberIds[0] })
		, bCanInstantiate(Spec, { MemberIds[1] })
		, Children(Spec, { MemberIds[2] })
	{
		Spec.SetMembers(InstantiatedType.SpecMember(), bCanInstantiate.SpecMember(), Children.SpecMember());
	}

	void Save(
		Ness::FMemberBuilder& Dst,
		const FVerseCodeModelArchetypeValue& Src,
		const FVerseCodeModelArchetypeValue* Default,
		const Ness::FSaveContext& Ctx) const;

	void Load(FVerseCodeModelArchetypeValue& Dst, Ness::FStructLoadView Src, Ness::ECustomLoadMethod Method) const;

	bool Diff(const FVerseCodeModelArchetypeValue& A, const FVerseCodeModelArchetypeValue& B, const Ness::FBindContext& Ctx) const;
};

namespace ArrayValueSerializedNames
{
inline constexpr ANSICHAR Elements[] = "Elements";
inline constexpr ANSICHAR DefaultElement[] = "DefaultElement";
inline constexpr ANSICHAR SourceElementNum[] = "SourceElementNum";
}

struct FArrayValueBinding : Ness::ICustomBinding
{
	using Type = FVerseCodeModelArrayValue;

	const Ness::FMemberId MemberIds[3];
	const Ness::TMemberSerializer<TArray<FVerseCodeModelArrayValue::FElement>> Elements;
	const Ness::TMemberSerializer<FVerseCodeModelDefaultValue> DefaultElement;
	const Ness::TMemberSerializer<int32> SourceElementNum;

	template <class Ids>
	explicit FArrayValueBinding(Ness::TCustomSpecifier<Ids, 3>& Spec)
		: MemberIds{
			Ids::IndexMember(ArrayValueSerializedNames::Elements),
			Ids::IndexMember(ArrayValueSerializedNames::DefaultElement),
			Ids::IndexMember(ArrayValueSerializedNames::SourceElementNum) }
		, Elements(Spec, { MemberIds[0] })
		, DefaultElement(Spec, { MemberIds[1] })
		, SourceElementNum(Spec, { MemberIds[2] })
	{
		Spec.SetMembers(Elements.SpecMember(), DefaultElement.SpecMember(), SourceElementNum.SpecMember());
	}

	void Save(
		Ness::FMemberBuilder& Dst,
		const FVerseCodeModelArrayValue& Src,
		const FVerseCodeModelArrayValue* Default,
		const Ness::FSaveContext& Ctx) const;

	void Load(FVerseCodeModelArrayValue& Dst, Ness::FStructLoadView Src, Ness::ECustomLoadMethod Method) const;

	bool Diff(const FVerseCodeModelArrayValue& A, const FVerseCodeModelArrayValue& B, const Ness::FBindContext& Ctx) const;
};

namespace OptionValueSerializedNames
{
inline constexpr ANSICHAR Held[] = "Held";
inline constexpr ANSICHAR DefaultValue[] = "DefaultValue";
inline constexpr ANSICHAR bHeldSinceConstruction[] = "bHeldSinceConstruction";
}

struct FOptionValueBinding : Ness::ICustomBinding
{
	using Type = FVerseCodeModelOptionValue;

	const Ness::FMemberId MemberIds[3];
	const Ness::TMemberSerializer<TSharedPtr<FVerseCodeModelValue>> Held;
	const Ness::TMemberSerializer<FVerseCodeModelDefaultValue> DefaultValue;
	const Ness::TMemberSerializer<bool> bHeldSinceConstruction;

	template <class Ids>
	explicit FOptionValueBinding(Ness::TCustomSpecifier<Ids, 3>& Spec)
		: MemberIds{
			Ids::IndexMember(OptionValueSerializedNames::Held),
			Ids::IndexMember(OptionValueSerializedNames::DefaultValue),
			Ids::IndexMember(OptionValueSerializedNames::bHeldSinceConstruction) }
		, Held(Spec, { MemberIds[0] })
		, DefaultValue(Spec, { MemberIds[1] })
		, bHeldSinceConstruction(Spec, { MemberIds[2] })
	{
		Spec.SetMembers(Held.SpecMember(), DefaultValue.SpecMember(), bHeldSinceConstruction.SpecMember());
	}

	void Save(
		Ness::FMemberBuilder& Dst,
		const FVerseCodeModelOptionValue& Src,
		const FVerseCodeModelOptionValue* Default,
		const Ness::FSaveContext& Ctx) const;

	void Load(FVerseCodeModelOptionValue& Dst, Ness::FStructLoadView Src, Ness::ECustomLoadMethod Method) const;

	bool Diff(const FVerseCodeModelOptionValue& A, const FVerseCodeModelOptionValue& B, const Ness::FBindContext& Ctx) const;
};

namespace MapValueSerializedNames
{
inline constexpr ANSICHAR Entries[] = "Entries";
inline constexpr ANSICHAR DefaultEntry[] = "DefaultEntry";
inline constexpr ANSICHAR SourceEntryNum[] = "SourceEntryNum";
}

struct FMapValueBinding : Ness::ICustomBinding
{
	using Type = FVerseCodeModelMapValue;

	const Ness::FMemberId MemberIds[3];
	const Ness::TMemberSerializer<TArray<FVerseCodeModelMapValue::FEntry>> Entries;
	const Ness::TMemberSerializer<FVerseCodeModelDefaultValue> DefaultEntry;
	const Ness::TMemberSerializer<int32> SourceEntryNum;

	template <class Ids>
	explicit FMapValueBinding(Ness::TCustomSpecifier<Ids, 3>& Spec)
		: MemberIds{
			Ids::IndexMember(MapValueSerializedNames::Entries),
			Ids::IndexMember(MapValueSerializedNames::DefaultEntry),
			Ids::IndexMember(MapValueSerializedNames::SourceEntryNum) }
		, Entries(Spec, { MemberIds[0] })
		, DefaultEntry(Spec, { MemberIds[1] })
		, SourceEntryNum(Spec, { MemberIds[2] })
	{
		Spec.SetMembers(Entries.SpecMember(), DefaultEntry.SpecMember(), SourceEntryNum.SpecMember());
	}

	void Save(
		Ness::FMemberBuilder& Dst,
		const FVerseCodeModelMapValue& Src,
		const FVerseCodeModelMapValue* Default,
		const Ness::FSaveContext& Ctx) const;

	void Load(FVerseCodeModelMapValue& Dst, Ness::FStructLoadView Src, Ness::ECustomLoadMethod Method) const;

	bool Diff(const FVerseCodeModelMapValue& A, const FVerseCodeModelMapValue& B, const Ness::FBindContext& Ctx) const;
};

namespace TupleValueSerializedNames
{inline constexpr ANSICHAR Elements[] = "Elements";
}

struct FTupleValueBinding : Ness::ICustomBinding
{
	using Type = FVerseCodeModelTupleValue;

	const Ness::FMemberId MemberIds[1];
	const Ness::TMemberSerializer<TArray<TSharedRef<FVerseCodeModelValue>>> Elements;

	template <class Ids>
	explicit FTupleValueBinding(Ness::TCustomSpecifier<Ids, 1>& Spec)
		: MemberIds{ Ids::IndexMember(TupleValueSerializedNames::Elements) }
		, Elements(Spec, { MemberIds[0] })
	{
		Spec.SetMembers(Elements.SpecMember());
	}

	void Save(
		Ness::FMemberBuilder& Dst,
		const FVerseCodeModelTupleValue& Src,
		const FVerseCodeModelTupleValue* Default,
		const Ness::FSaveContext& Ctx) const;

	void Load(FVerseCodeModelTupleValue& Dst, Ness::FStructLoadView Src, Ness::ECustomLoadMethod Method) const;

	bool Diff(const FVerseCodeModelTupleValue& A, const FVerseCodeModelTupleValue& B, const Ness::FBindContext& Ctx) const;
};

namespace AssetValueSerializedNames
{
inline constexpr ANSICHAR TypeVersePath[] = "TypeVersePath";
inline constexpr ANSICHAR ObjectPath[] = "ObjectPath";
}

struct FAssetValueBinding : Ness::ICustomBinding
{
	using Type = FVerseCodeModelAssetValue;

	const Ness::FMemberId MemberIds[2];
	const Ness::TMemberSerializer<UE::Core::FVersePath> TypeVersePath;
	const Ness::TMemberSerializer<FString> ObjectPath;

	template <class Ids>
	explicit FAssetValueBinding(Ness::TCustomSpecifier<Ids, 2>& Spec)
		: MemberIds{ Ids::IndexMember(AssetValueSerializedNames::TypeVersePath), Ids::IndexMember(AssetValueSerializedNames::ObjectPath) }
		, TypeVersePath(Spec, { MemberIds[0] })
		, ObjectPath(Spec, { MemberIds[1] })
	{
		Spec.SetMembers(TypeVersePath.SpecMember(), ObjectPath.SpecMember());
	}

	void Save(
		Ness::FMemberBuilder& Dst,
		const FVerseCodeModelAssetValue& Src,
		const FVerseCodeModelAssetValue* Default,
		const Ness::FSaveContext& Ctx) const;

	void Load(FVerseCodeModelAssetValue& Dst, Ness::FStructLoadView Src, Ness::ECustomLoadMethod Method) const;

	bool Diff(const FVerseCodeModelAssetValue& A, const FVerseCodeModelAssetValue& B, const Ness::FBindContext& Ctx) const;
};

namespace ReferenceValueSerializedNames
{
inline constexpr ANSICHAR ReferencedVersePath[] = "ReferencedVersePath";
}

struct FReferenceValueBinding : Ness::ICustomBinding
{
	using Type = FVerseCodeModelReferenceValue;

	const Ness::FMemberId MemberIds[1];
	const Ness::TMemberSerializer<UE::Core::FVersePath> ReferencedVersePath;

	template <class Ids>
	explicit FReferenceValueBinding(Ness::TCustomSpecifier<Ids, 1>& Spec)
		: MemberIds{ Ids::IndexMember(ReferenceValueSerializedNames::ReferencedVersePath) }
		, ReferencedVersePath(Spec, { MemberIds[0] })
	{
		Spec.SetMembers(ReferencedVersePath.SpecMember());
	}

	void Save(
		Ness::FMemberBuilder& Dst,
		const FVerseCodeModelReferenceValue& Src,
		const FVerseCodeModelReferenceValue* Default,
		const Ness::FSaveContext& Ctx) const;

	void Load(FVerseCodeModelReferenceValue& Dst, Ness::FStructLoadView Src, Ness::ECustomLoadMethod Method) const;

	bool Diff(const FVerseCodeModelReferenceValue& A, const FVerseCodeModelReferenceValue& B, const Ness::FBindContext& Ctx) const;
};

namespace ExpressionValueSerializedNames
{
inline constexpr ANSICHAR Text[] = "Text";
inline constexpr ANSICHAR bModified[] = "bModified";
}

/**
 * An expression value saves the text its tree spells and whether the tree was edited; a load that finds another text
 * reads the tree from it alone, as undo reads a body from its text, so no referent is resolved until the next build.
 */
struct FExpressionValueBinding : Ness::ICustomBinding
{
	using Type = FVerseCodeModelExpressionValue;

	const Ness::FMemberId MemberIds[2];
	const Ness::TMemberSerializer<FString> Text;
	const Ness::TMemberSerializer<bool> bModified;

	template <class Ids>
	explicit FExpressionValueBinding(Ness::TCustomSpecifier<Ids, 2>& Spec)
		: MemberIds{ Ids::IndexMember(ExpressionValueSerializedNames::Text), Ids::IndexMember(ExpressionValueSerializedNames::bModified) }
		, Text(Spec, { MemberIds[0] })
		, bModified(Spec, { MemberIds[1] })
	{
		Spec.SetMembers(Text.SpecMember(), bModified.SpecMember());
	}

	void Save(
		Ness::FMemberBuilder& Dst,
		const FVerseCodeModelExpressionValue& Src,
		const FVerseCodeModelExpressionValue* Default,
		const Ness::FSaveContext& Ctx) const;

	void Load(FVerseCodeModelExpressionValue& Dst, Ness::FStructLoadView Src, Ness::ECustomLoadMethod Method) const;

	bool Diff(const FVerseCodeModelExpressionValue& A, const FVerseCodeModelExpressionValue& B, const Ness::FBindContext& Ctx) const;
};

namespace UnsupportedValueSerializedNames
{
inline constexpr ANSICHAR AstNodeName[] = "AstNodeName";
}

struct FUnsupportedValueBinding : Ness::ICustomBinding
{
	using Type = FVerseCodeModelUnsupportedValue;

	const Ness::FMemberId MemberIds[1];
	const Ness::TMemberSerializer<FString> AstNodeName;

	template <class Ids>
	explicit FUnsupportedValueBinding(Ness::TCustomSpecifier<Ids, 1>& Spec)
		: MemberIds{ Ids::IndexMember(UnsupportedValueSerializedNames::AstNodeName) }
		, AstNodeName(Spec, { MemberIds[0] })
	{
		Spec.SetMembers(AstNodeName.SpecMember());
	}

	void Save(
		Ness::FMemberBuilder& Dst,
		const FVerseCodeModelUnsupportedValue& Src,
		const FVerseCodeModelUnsupportedValue* Default,
		const Ness::FSaveContext& Ctx) const;

	void Load(FVerseCodeModelUnsupportedValue& Dst, Ness::FStructLoadView Src, Ness::ECustomLoadMethod Method) const;

	bool Diff(const FVerseCodeModelUnsupportedValue& A, const FVerseCodeModelUnsupportedValue& B, const Ness::FBindContext& Ctx) const;
};

namespace UnknownDefaultValueSerializedNames
{
inline constexpr ANSICHAR TypeDefault[] = "TypeDefault";
}

struct FUnknownDefaultValueBinding : Ness::ICustomBinding
{
	using Type = FVerseCodeModelUnknownDefaultValue;

	const Ness::FMemberId MemberIds[1];
	const Ness::TMemberSerializer<FVerseCodeModelDefaultValue> TypeDefault;

	template <class Ids>
	explicit FUnknownDefaultValueBinding(Ness::TCustomSpecifier<Ids, 1>& Spec)
		: MemberIds{ Ids::IndexMember(UnknownDefaultValueSerializedNames::TypeDefault) }
		, TypeDefault(Spec, { MemberIds[0] })
	{
		Spec.SetMembers(TypeDefault.SpecMember());
	}

	void Save(
		Ness::FMemberBuilder& Dst,
		const FVerseCodeModelUnknownDefaultValue& Src,
		const FVerseCodeModelUnknownDefaultValue* Default,
		const Ness::FSaveContext& Ctx) const;

	void Load(FVerseCodeModelUnknownDefaultValue& Dst, Ness::FStructLoadView Src, Ness::ECustomLoadMethod Method) const;

	bool Diff(const FVerseCodeModelUnknownDefaultValue& A, const FVerseCodeModelUnknownDefaultValue& B, const Ness::FBindContext& Ctx) const;
};

} // namespace UE::VerseCodeModel::Serialization::Private
