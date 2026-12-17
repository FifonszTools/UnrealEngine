// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Compiler/Ast/Attributable.h"
#include "Compiler/EffectSet.h"
#include "Compiler/Legacy/SourceProject/UploadedAtFNVersion.h"
#include "Compiler/TypeQueries.h"
#include "NessCtti.h"
#include "QueryEngine/OffsetPtr.h"
#include "QueryEngine/QueryContext.h"

#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "HAL/Platform.h"
#include "Misc/Optional.h"

#include "uLang/Common/Text/UTF8String.h"
#include "uLang/Common/Text/UTF8StringBuilder.h"

// What kind a definition is, as CDefinition::EKind of the legacy compiler, in its order.
// A built-in definition is a Class, Data, Function or TypeAlias. An attribute class and an access level are both a class there:
// which class one is, its entry says.
enum class EDefinitionKind : uint8
{
	Class,
	Data,
	Enumeration,
	Enumerator,
	Function,
	Module,
	ModuleAlias,
	TypeAlias,
	TypeVariable,
	Union,
	UnionVariant,
};
NESS_REFLECT_ENUM(, EDefinitionKind, Class, Data, Enumeration, Enumerator, Function, Module, ModuleAlias, TypeAlias, TypeVariable, Union, UnionVariant);

// As DefinitionKindAsCString of the legacy compiler: "class", "type alias", "union variant"
const char* ToString(EDefinitionKind Kind);

// Who can access a definition, as SAccessLevel::EKind of the legacy compiler
enum class EAccessLevel : uint8
{
	Public,
	Internal,
	Protected,
	Private,
	Scoped,
	EpicInternal,
};
NESS_REFLECT_ENUM(, EAccessLevel, Public, Internal, Protected, Private, Scoped, EpicInternal);

// As SAccessLevel::KindAsCString: "public", "epic_internal"
const char* ToString(EAccessLevel Level);

// As EExtensionFieldAccessorKind of the legacy compiler, in its order
enum class EExtensionFieldAccessorKind : uint8
{
	Function,
	ExtensionDataMember,
	ExtensionMethod,
};
NESS_REFLECT_ENUM(, EExtensionFieldAccessorKind, Function, ExtensionDataMember, ExtensionMethod);

struct FBuiltInDefinition;
struct FDefinition;

// One `Name := Value` of an attribute that is an archetype of its class
struct FBuiltInAttributeArgument
{
	static constexpr bool bUsesPackedSerializer = true;

	FOffsetString Name;
	int64 Value = 0;
};
NESS_REFLECT_STRUCT(, FBuiltInAttributeArgument, void, Name, Value);

// Ness finds a type's reflection in the type's namespace
namespace VerseInc
{
NESS_REFLECT_ENUM(VerseInc::SAttribute, EType, Attribute, Specifier);
}

// As SAttribute of the legacy compiler, whose expression is the attribute class or an archetype of it
struct FBuiltInAttribute
{
	static constexpr bool bUsesPackedSerializer = true;

	TQueryHandle<FBuiltInDefinition> Class;

	// As _Type
	VerseInc::SAttribute::EType Type = VerseInc::SAttribute::EType::Specifier;

	// Of an archetype, as `available{MinUploadedAtFNVersion := 4200}`. None if the attribute is the class itself.
	TOffsetArray<FBuiltInAttributeArgument> Arguments;
};
NESS_REFLECT_STRUCT(, FBuiltInAttribute, void, Class, Type, Arguments);

// As SSignature of the legacy compiler
struct FBuiltInSignature
{
	static constexpr bool bUsesPackedSerializer = true;

	TQueryHandle<FFunctionType> FunctionType;

	// The data definitions of the function that are its parameters, in order
	TOffsetArray<TQueryHandle<FBuiltInDefinition>> Params;
};
NESS_REFLECT_STRUCT(, FBuiltInSignature, void, FunctionType, Params);

// What the legacy compiler itself defines, which no source file declares: what one name of a module is,
// one function of a name of functions, a data member of a class, or a parameter of a function
struct FBuiltInDefinition
{
	static constexpr bool bUsesPackedSerializer = true;

	// Verse path of the module it is in, as "/Verse.org/Verse", or of the class a data member is in, as "/Verse.org/Verse/deprecated",
	// or of the function a parameter is of
	FOffsetString ModulePath;

	FOffsetString Name;

	EDefinitionKind Kind = EDefinitionKind::Class;

	// How many definitions the name has: `operator'+'` is three functions
	int32 NumDefinitions = 1;

	// Of the name of functions: each function, in the legacy compiler's order. Each is a definition of its own.
	TOffsetArray<TQueryHandle<FBuiltInDefinition>> Functions;

	// Of a type alias: its alias type (FAliasType), which has the type it names. Null if the definition is none.
	TQueryHandle<FType> AliasType;

	// Who can access the definition itself: `native` is epic_internal.
	// Of the name of functions it is not set: each function has its own.
	EAccessLevel DefinitionAccess = EAccessLevel::Public;

	// Of a class: its superclass, null if it has none. Every one but `attribute` has `attribute`.
	TQueryHandle<FBuiltInDefinition> Super;

	// The attributes it has, in the legacy compiler's order (AddAttributeClass): `Inf` has `intrinsic`.
	// Those of a class say where it may be used, as `attribscope_function`. `predicts` has one twice, as it does there.
	TOffsetArray<FBuiltInAttribute> Attributes;

	// Of a class: its data members, in the legacy compiler's order. Each is a definition of its own, which is in no module.
	TOffsetArray<TQueryHandle<FBuiltInDefinition>> Members;

	// Of a class: the definition a use of each of Members means
	TOffsetArray<TQueryHandle<FDefinition>> MemberDefinitions;

	// Of data: its type. Of a data member of a class: that it has a default value.
	// TODO: the value; who can access a member or a parameter, which is not set
	TQueryHandle<FType> Type;
	bool bHasDefault = false;

	// As _NegativeType. Of a function: the type of its signature. Of `Inf`, `NaN` and a data member of a class: its type.
	// Of a parameter: null, but of an explicit type parameter its type.
	TQueryHandle<FType> NegativeType;

	// Of an explicit type parameter (`t:type`): the type variable that uses of it are (_ImplicitParam)
	TQueryHandle<FTypeVariableType> ImplicitParam;

	// Of a function
	FBuiltInSignature Signature;

	// Of a function: as _ExtensionFieldAccessorKind
	EExtensionFieldAccessorKind ExtensionFieldAccessorKind = EExtensionFieldAccessorKind::Function;

	// Of a function: as _LowerIdenticalFunctions, the functions that take its place in a set of overloads that has both
	TOffsetArray<TQueryHandle<FBuiltInDefinition>> LowerIdenticalFunctions;
};
NESS_REFLECT_STRUCT(, FBuiltInDefinition, void, ModulePath, Name, Kind, NumDefinitions, Functions, AliasType, DefinitionAccess, Super, Attributes, Members, MemberDefinitions, Type, bHasDefault,
	NegativeType, ImplicitParam, Signature, ExtensionFieldAccessorKind, LowerIdenticalFunctions);

// One definition of the table
struct FBuiltInEntry
{
	static constexpr bool bUsesPackedSerializer = true;

	FOffsetString ModulePath;
	FOffsetString Name;

	// Its identity is its module and name. It changes only when that one definition does.
	TQueryHandle<FBuiltInDefinition> Definition;

	// What a lookup of the name finds, as the name map of the legacy compiler has it: the definition, or of a name of functions
	// each function, in its order. Each is a handle of the table, of the module and name, and of a function its place.
	TOffsetArray<TQueryHandle<FDefinition>> LookupDefinitions;
};
NESS_REFLECT_STRUCT(, FBuiltInEntry, void, ModulePath, Name, Definition, LookupDefinitions);

// As SEffectDescriptor of the legacy compiler, with the effect class that is its key there
struct FEffectDescriptor
{
	static constexpr bool bUsesPackedSerializer = true;

	TQueryHandle<FBuiltInDefinition> Class;

	// What the class adds
	FEffectSet EffectSet;

	// What the class takes from the default before that
	FEffectSet RescindFromDefault;

	// The effect classes it may not be used with
	TOffsetArray<TQueryHandle<FBuiltInDefinition>> MutualExclusions;

	// If not, no set of effects prints as this class: `varies`
	bool bAllowInDecomposition = true;
};
NESS_REFLECT_STRUCT(, FEffectDescriptor, void, Class, EffectSet, RescindFromDefault, MutualExclusions, bAllowInDecomposition);

// The tables of the effect classes, in a struct of their own as NESS_REFLECT_STRUCT takes 32 members
struct FEffectDescriptorTables
{
	static constexpr bool bUsesPackedSerializer = true;

	// As _EffectDescriptorTable: one of each effect class, in the order they are added there
	TOffsetArray<FEffectDescriptor> Latest;

	// As _EffectDescriptorTable_Pre3100: that of a package uploaded before `decides` stopped implying `computes`
	TOffsetArray<FEffectDescriptor> Pre3100;
};
NESS_REFLECT_STRUCT(, FEffectDescriptorTables, void, Latest, Pre3100);

// As SDecompositionMapping of the legacy compiler
struct FEffectDecompositionMapping
{
	static constexpr bool bUsesPackedSerializer = true;

	FEffectSet Effects;
	TQueryHandle<FBuiltInDefinition> Class;
};
NESS_REFLECT_STRUCT(, FEffectDecompositionMapping, void, Effects, Class);

// The `attribscope_` classes, which an attribute class has to say where it may be used: as _attributeScopeModule of the
// legacy compiler
struct FBuiltInAttributeScopes
{
	static constexpr bool bUsesPackedSerializer = true;

	// An attribute whose class has one goes on a name, or before a definition
	TQueryHandle<FBuiltInDefinition> Name;
	TQueryHandle<FBuiltInDefinition> Attribute;

	TQueryHandle<FBuiltInDefinition> Specifier;
	TQueryHandle<FBuiltInDefinition> Module;
	TQueryHandle<FBuiltInDefinition> Class;
	TQueryHandle<FBuiltInDefinition> Struct;
	TQueryHandle<FBuiltInDefinition> Data;
	TQueryHandle<FBuiltInDefinition> Function;
	TQueryHandle<FBuiltInDefinition> Enum;
	TQueryHandle<FBuiltInDefinition> Union;
	TQueryHandle<FBuiltInDefinition> Enumerator;
	TQueryHandle<FBuiltInDefinition> AttributeClass;
	TQueryHandle<FBuiltInDefinition> Interface;
	TQueryHandle<FBuiltInDefinition> Identifier;
	TQueryHandle<FBuiltInDefinition> Expression;
	TQueryHandle<FBuiltInDefinition> ClassMacro;
	TQueryHandle<FBuiltInDefinition> StructMacro;
	TQueryHandle<FBuiltInDefinition> InterfaceMacro;
	TQueryHandle<FBuiltInDefinition> EnumMacro;
	TQueryHandle<FBuiltInDefinition> Var;
	TQueryHandle<FBuiltInDefinition> Effect;
	TQueryHandle<FBuiltInDefinition> TypeDefinition;
	TQueryHandle<FBuiltInDefinition> ScopedDefinition;
	TQueryHandle<FBuiltInDefinition> SuperType;
};
NESS_REFLECT_STRUCT(, FBuiltInAttributeScopes, void, Name, Attribute, Specifier, Module, Class, Struct, Data, Function, Enum, Union, Enumerator, AttributeClass, Interface, Identifier, Expression,
	ClassMacro, StructMacro, InterfaceMacro, EnumMacro, Var, Effect, TypeDefinition, ScopedDefinition, SuperType);

// More of the table's attribute classes and the `attribscope_` classes, in a struct of their own as NESS_REFLECT_STRUCT
// takes 32 members
struct FBuiltInAttributeClasses
{
	static constexpr bool bUsesPackedSerializer = true;

	// As _attributeClass
	TQueryHandle<FBuiltInDefinition> AttributeClass;

	// As _getterClass, _setterClass and _removerClass
	TQueryHandle<FBuiltInDefinition> GetterClass;
	TQueryHandle<FBuiltInDefinition> SetterClass;
	TQueryHandle<FBuiltInDefinition> RemoverClass;

	// As _nativeCallClass and _variesClassDeprecated
	TQueryHandle<FBuiltInDefinition> NativeCallClass;
	TQueryHandle<FBuiltInDefinition> VariesClassDeprecated;

	// As _predictsExternClass
	TQueryHandle<FBuiltInDefinition> PredictsExternClass;

	// As _intrinsicClass
	TQueryHandle<FBuiltInDefinition> IntrinsicClass;

	// As _finalSuperClass and _finalSuperBaseClass
	TQueryHandle<FBuiltInDefinition> FinalSuperClass;
	TQueryHandle<FBuiltInDefinition> FinalSuperBaseClass;

	// As _castableClass
	TQueryHandle<FBuiltInDefinition> CastableClass;

	FBuiltInAttributeScopes Scopes;

	// As _persistentClass and _moduleScopedVarWeakMapKeyClass
	TQueryHandle<FBuiltInDefinition> PersistentClass;
	TQueryHandle<FBuiltInDefinition> ModuleScopedVarWeakMapKeyClass;
};
NESS_REFLECT_STRUCT(, FBuiltInAttributeClasses, void, AttributeClass, GetterClass, SetterClass, RemoverClass, NativeCallClass, VariesClassDeprecated, PredictsExternClass, IntrinsicClass,
	FinalSuperClass, FinalSuperBaseClass, CastableClass, Scopes, PersistentClass, ModuleScopedVarWeakMapKeyClass);

struct FBuiltInTable
{
	static constexpr bool bUsesPackedSerializer = true;

	// Sorted by module path, then by name
	TOffsetArray<FBuiltInEntry> Entries;

	// The classes that set who can access a definition, as CSemanticProgram::_publicClass of the legacy compiler.
	// A definition is one of them if its handle is one of these.
	TQueryHandle<FBuiltInDefinition> PublicClass;
	TQueryHandle<FBuiltInDefinition> ProtectedClass;
	TQueryHandle<FBuiltInDefinition> PrivateClass;
	TQueryHandle<FBuiltInDefinition> InternalClass;
	TQueryHandle<FBuiltInDefinition> ScopedClass;
	TQueryHandle<FBuiltInDefinition> EpicInternalClass;

	// The other classes SeparateAccessAttributes takes as access attributes, as _availableClass. None sets a level.
	TQueryHandle<FBuiltInDefinition> AvailableClass;
	TQueryHandle<FBuiltInDefinition> ExposeToWebDataSyncServiceReadsClass;
	TQueryHandle<FBuiltInDefinition> ExposeToWebDataSyncServiceWritesClass;

	// As namespace EffectSets of the legacy compiler
	FEffectSets EffectSets;

	FEffectDescriptorTables EffectDescriptorTables;

	// As _OrderedEffectDecompositionData: the classes a set of effects prints as, those of the most effects first, then by name
	TOffsetArray<FEffectDecompositionMapping> OrderedEffectDecompositionData;

	// As _predictsClass
	TQueryHandle<FBuiltInDefinition> PredictsClass;

	// The classes a specifier of a class, an enumeration, a function or a member is told by, as _abstractClass
	TQueryHandle<FBuiltInDefinition> AbstractClass;
	TQueryHandle<FBuiltInDefinition> ClosedClass;
	TQueryHandle<FBuiltInDefinition> ConcreteClass;
	TQueryHandle<FBuiltInDefinition> ConstructorClass;
	TQueryHandle<FBuiltInDefinition> FinalClass;
	TQueryHandle<FBuiltInDefinition> NativeClass;
	TQueryHandle<FBuiltInDefinition> OpenClass;
	TQueryHandle<FBuiltInDefinition> PersistableClass;
	TQueryHandle<FBuiltInDefinition> PredictsCompatibleClass;
	TQueryHandle<FBuiltInDefinition> UniqueClass;

	// As _overrideClass
	TQueryHandle<FBuiltInDefinition> OverrideClass;

	// As _deprecatedClass and _experimentalClass
	TQueryHandle<FBuiltInDefinition> DeprecatedClass;
	TQueryHandle<FBuiltInDefinition> ExperimentalClass;

	FBuiltInAttributeClasses AttributeClasses;

	// As _localizes
	TQueryHandle<FBuiltInDefinition> LocalizesClass;

	// As _trueAlias and _falseAlias: the type aliases `true` and `false`
	TQueryHandle<FBuiltInDefinition> TrueAlias;
	TQueryHandle<FBuiltInDefinition> FalseAlias;

	// As _stringAlias->GetType(): the alias type of `string`
	TQueryHandle<FType> StringAliasType;
};
NESS_REFLECT_STRUCT(, FBuiltInTable, void, Entries, PublicClass, ProtectedClass, PrivateClass, InternalClass, ScopedClass, EpicInternalClass, AvailableClass,
	ExposeToWebDataSyncServiceReadsClass, ExposeToWebDataSyncServiceWritesClass, EffectSets, EffectDescriptorTables, OrderedEffectDecompositionData, PredictsClass,
	AbstractClass, ClosedClass, ConcreteClass, ConstructorClass, FinalClass, NativeClass, OpenClass, PersistableClass, PredictsCompatibleClass,
	UniqueClass, OverrideClass, DeprecatedClass, ExperimentalClass, AttributeClasses, LocalizesClass, TrueAlias, FalseAlias, StringAliasType);

// The FDefinition handle a lookup gives of Class, a class or a type alias of the table. Opens no handle.
TQueryHandle<FDefinition> FindLookupDefinition(const FBuiltInTable& Table, const TQueryHandle<FBuiltInDefinition>& Class);

// The class Member is a data member of, as a lookup gives the class: null if Member is no data member of a class
TQueryHandle<FDefinition> FindMemberClass(const FBuiltInTable& Table, const FBuiltInDefinition& Member);

// As _ComparableEqualOp and _ComparableNotEqualOp: the `operator'='` and the `operator'<>'` of two comparable values, each
// as a lookup gives it. Opens no handle.
TQueryHandle<FDefinition> FindComparableEqualOp(const FBuiltInTable& Table);
TQueryHandle<FDefinition> FindComparableNotEqualOp(const FBuiltInTable& Table);

// As _ignore_unreachable: the class, as a lookup gives it. Opens no handle.
TQueryHandle<FDefinition> FindIgnoreUnreachableClass(const FBuiltInTable& Table);

// The level Definition sets, if it is one of the table's access level classes. Opens no handle.
bool FindAccessLevel(const FBuiltInTable& Table, const TQueryHandle<FBuiltInDefinition>& Definition, EAccessLevel& OutLevel);

// The modules the built-in definitions are in
struct FBuiltInModule
{
	static constexpr bool bUsesPackedSerializer = true;

	// Verse path of the module all but `available` are in, which every program uses: "/Verse.org/Verse"
	FOffsetString Path;

	// Verse path of the module `available` is in: "/Verse.org/Native"
	FOffsetString NativePath;
};
NESS_REFLECT_STRUCT(, FBuiltInModule, void, Path, NativePath);

// For the registration of a query that needs to know the modules: a query reads it as its data, with GetQueryData.
FBuiltInModule MakeBuiltInModule();

// Every name the legacy compiler itself defines (CSemanticProgram::PopulateCoreAPI), each with a handle of its own and the
// FDefinition handles a lookup finds of it, and the table of the effect classes.
// The output changes only when a name of a module or a function of a name is added or taken away, or the table of the effect
// classes changes. Opens no handle.
void BuiltInTableQuery(IQueryContext& Context, TOutputHandle<FBuiltInTable> OutHandle);

// As SConvertEffectClassesToEffectSetError of the legacy compiler
struct FConvertEffectClassesError
{
	// The first two classes that may not be used together
	TQueryHandle<FBuiltInDefinition> First;
	TQueryHandle<FBuiltInDefinition> Second;

	// The set the classes make anyway
	FEffectSet ResultSet;
};

// As CSemanticProgram::ConvertEffectClassesToEffectSet of the legacy compiler: the effects of what has EffectClasses,
// and DefaultEffectSet if it has none, in a package uploaded at UploadedAtFNVersion. Not set if two of the classes may not
// be used together: OutError then says which. Opens no handle.
TOptional<FEffectSet> ConvertEffectClassesToEffectSet(const FBuiltInTable& Table, TConstArrayView<TQueryHandle<FBuiltInDefinition>> EffectClasses, const FEffectSet& DefaultEffectSet,
	FConvertEffectClassesError* OutError = nullptr, uint32 UploadedAtFNVersion = VerseLegacy::VerseFN::UploadedAtFNVersion::Latest);

// As CSemanticProgram::ConvertEffectSetToEffectClasses of the legacy compiler: the fewest effect classes that give TargetSet,
// in the order of the table's OrderedEffectDecompositionData. Not set if none do. Opens no handle.
TOptional<TArray<TQueryHandle<FBuiltInDefinition>>> ConvertEffectSetToEffectClasses(const FBuiltInTable& Table, const FEffectSet& TargetSet, const FEffectSet& DefaultEffectSet);

// As CFunctionType::BuildEffectAttributeCode of the legacy compiler: "<transacts><decides>"
void AppendEffectAttributeCode(uLang::CUTF8StringBuilder& Code, const FBuiltInTable& Table, const FEffectSet& Effects);

// As "(/Verse.org/Verse:)int". Reads the definition alone.
uLang::CUTF8String GetQualifiedName(const FBuiltInDefinition& Definition);
