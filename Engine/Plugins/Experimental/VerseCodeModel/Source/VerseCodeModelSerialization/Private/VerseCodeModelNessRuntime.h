// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Containers/Map.h"
#include "Containers/StringView.h"
#include "Memory/MemoryView.h"
#include "NessBind.h"
#include "NessBindCpp.h"
#include "NessBindUECore.h"
#include "NessDeclare.h"
#include "NessIndex.h"
#include "NessLoad.h"
#include "NessTypes.h"
#include "Templates/SharedPointer.h"
#include "Templates/Tuple.h"
#include "Types/VerseCodeModelType.h"
#include "UObject/NameTypes.h"

class FVerseCodeModelBlockClause;
class FVerseCodeModelClass;
class FVerseCodeModelField;
class FVerseCodeModelFunction;
class FVerseCodeModelScope;
class FVerseCodeModelValue;

namespace UE::VerseCodeModel::Serialization::Private
{

/**
 * What a save under way gathers beside the members. Every id is the object's rank among those of its kind in the
 * order the save meets them, so two classes in the same state save the same bytes.
 */
struct FSaveState
{
	TMap<const FVerseCodeModelField*, int32> FieldIds;

	TMap<const FVerseCodeModelFunction*, int32> FunctionIds;

	TMap<const FVerseCodeModelBlockClause*, int32> BlockClauseIds;

	TMap<const FVerseCodeModelValue*, int32> ValueIds;

	TMap<const FVerseCodeModelValue*, int32> ConstValueIds;

	/** By id. Each is saved after the class, as it is met. */
	TArray<TSharedRef<const FVerseCodeModelValue>> ConstValues;
};

/**
 * A value a load makes, between the read of its declared type and the binding of its class making it
 * of the members that class saved.
 */
struct FValueConstruction
{
	FVerseCodeModelType DeclaredType;

	TSharedPtr<FVerseCodeModelValue> Made;
};

/**
 * The objects a load makes, by the id each was saved with: one is made the first time its id is read, of what was
 * saved for an object of its kind to be constructed with.
 */
struct FLoadState
{
	struct FConstValue
	{
		Ness::FStructSchemaId SchemaId;

		FMemoryView Members;

		TSharedPtr<const FVerseCodeModelValue> Value;

		bool bLoading = false;
	};

	/** The class or the module the save is loaded into, which every member made here is a member of. */
	const FVerseCodeModelScope* Owner = nullptr;

	TMap<int32, TSharedRef<FVerseCodeModelField>> Fields;

	TMap<int32, TSharedRef<FVerseCodeModelFunction>> Functions;

	TMap<int32, TSharedRef<FVerseCodeModelBlockClause>> BlockClauses;

	TMap<int32, TSharedRef<FVerseCodeModelValue>> Values;

	TArray<FConstValue> ConstValues;

	/** The value being made, while the binding of its class reads what it is constructed with. */
	FValueConstruction* ValueConstruction = nullptr;

	const Ness::FLoadBatch* Plans = nullptr;
};

struct FRuntimeGlobals
{
	Ness::TIdIndexer<Ness::UE::FSensitiveName> Names;
	Ness::FDebugIds Debug{ Names };
	Ness::FEnumDeclarations Enums{ Debug };
	Ness::FPredeclarations Predeclarations;
	Ness::FSchemaBindings Schemas{ Debug, Predeclarations };
	Ness::FCustomBindingsBottom Customs{ Debug, Predeclarations };

	FSaveState* Saving = nullptr;

	FLoadState* Loading = nullptr;
};

FRuntimeGlobals& GetRuntime();

struct FRuntimeIds
{
	static Ness::FNameId IndexName(FAnsiStringView Name) { return GetRuntime().Names.MakeName(FName(Name)); }
	static Ness::FMemberId IndexMember(FAnsiStringView Name) { return GetRuntime().Names.NameMember(FName(Name)); }
	static Ness::FMemberId IndexNumeral(uint16 Numeral) { return GetRuntime().Names.IndexMemberNumeral(Numeral); }
	static Ness::FNumeralSequence IndexNumerals(uint32 Num) { return GetRuntime().Names.IndexMemberNumerals(Num); }
	static Ness::FConcreteTypenameId IndexTypename(FAnsiStringView Name) { return GetRuntime().Names.NameType(FName(Name)); }
	static Ness::FConcreteTypenameId IndexDecimal(uint64 Parameter) { return GetRuntime().Names.IndexTypenameDecimal(Parameter); }
	static Ness::FFlatScopeId IndexScope(FAnsiStringView Name) { return GetRuntime().Names.NameScope(FName(Name)); }
	static Ness::FEnumId IndexEnum(Ness::FType Type) { return GetRuntime().Names.IndexEnum(Type); }
	static Ness::FStructId IndexStruct(Ness::FType Type) { return GetRuntime().Names.IndexStruct(Type); }
	static Ness::FFlatScopeId IndexNamespace(FAnsiStringView Name) { return IndexScope(Name); }
	static Ness::FIdIndexerBase& GetIndexer() { return GetRuntime().Names; }

	template <class Typename>
	static Ness::FScopeId GetOuterScope() { return Ness::NoId; }
};

struct FRuntime
{
	using Ids = FRuntimeIds;

	template <class T>
	using CustomBindings = Ness::TCustomBind<T>;

	static Ness::FEnumDeclarations& GetEnums() { return GetRuntime().Enums; }
	static Ness::FPredeclarations& GetPredeclarations() { return GetRuntime().Predeclarations; }
	static Ness::FSchemaBindings& GetSchemas() { return GetRuntime().Schemas; }
	static Ness::FCustomBindings& GetCustoms() { return GetRuntime().Customs; }
};

} // namespace UE::VerseCodeModel::Serialization::Private
