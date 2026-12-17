// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Compiler/BuiltInQueries.h"
#include "Compiler/DeclarationQueries.h"
#include "Compiler/DefinitionTypeQueries.h"

#include "QueryEngine/OffsetPtr.h"
#include "QueryEngine/QueryRegistry.h"

#include "Misc/AssertionMacros.h"
#include "Templates/Function.h"
#include "Templates/UnrealTemplate.h"

#include <initializer_list>
#include <limits>

// 1 - initial version
// 2 - an entry of a type alias has the type it names
// 3 - an entry of an access level has the level it sets
// 4 - `string` and `type` have their type, its parts as values
// 5 - makes the table itself, each type alias with the handle of its type
// 6 - has every name the legacy compiler defines, each with the legacy compiler's kind of definition and how many it has; `available` is in /Verse.org/Native
// 7 - the kind is one of every kind of definition the legacy compiler has
// 8 - makes a handle for each definition and outputs those with their names; there is no BuiltInDefinitionQuery
// 9 - a definition has who can access it; a class has its superclass and where it may be used
// 10 - the table names the handles of the access level classes; a definition does not say it sets a level
// 11 - a class has its data members, each a definition with its type
// 12 - a definition has its attribute classes as handles, which of a class are where it may be used; `Inf` and `NaN` have their type
// 13 - a type alias has its alias type, not the type it names; the table has the named effect sets
// 14 - a name of functions has each function, a definition of its own with its signature, parameters and type variables; the table has the table of the effect classes
// 15 - `deprecated.Message` has the alias type of `string`; `Inf`, `NaN` and a data member of a class have their negative type; an attribute says whether it is a specifier
// 16 - an entry has the FDefinition handles a lookup of its name finds: the definition's, or that of each function of the name
// 17 - the table names the handles of `available` and the two `expose_to_web_data_sync_service` classes
// 18 - the table names the handles of the classes the specifier facts are told by: `abstract`, `final`, `unique` and others
// 19 - the table names the alias type of `string`
// 20 - the table names the handles of `deprecated`, `experimental` and the type aliases `true` and `false`
// 21 - the table names the handles of `attribscope_name`, `attribscope_attribute`, `getter_attribute` and `setter_attribute`
// 22 - the table names the handle of `localizes`, with the handles of 21
// 23 - the table names the handle of `override`
// 24 - the table names the handles of every `attribscope_` class in one struct, and those of `native_callable` and of `varies`
// 25 - the table names the handle of `predicts_extern`
// 26 - the table names the handle of `intrinsic`
// 27 - the table names the handle of `attribute`
// 28 - the table has the table of the effect classes of a package uploaded before 31.00
// 29 - the table names the classes of `final_super` and `final_super_base`
// 30 - the table names the class of `castable`
// 31 - a class has the definition a use of each of its data members means
// 32 - the table names the classes of `persistent` and `module_scoped_var_weak_map_key`
// 33 - has `remover_attribute`, which the table names, `remover` and `RemoveWeakMapKey`; `RemoveKey` may be called where `predicts` is
static constexpr uint32 GBuiltInTableQueryVersion = 33;

// What BuiltInTableQuery makes a handle for: the first part of the handle's key
enum class EBuiltInHandle : uint8
{
	// Then the module path and the name
	Definition,

	// Then the parts of the function's FBuiltInFunctionKey
	Function,

	// The FDefinition a lookup finds: of a definition of a module, or of one function of a name.
	// Then the module path, the name, whether it is a function, and the function's place among those of the name
	LookupDefinition,

	// A parameter or a type variable of a function.
	// Then the parts of the function's FBuiltInFunctionKey, Data or TypeVariable, and the name
	FunctionMember,
};

// One function of a name
struct FBuiltInFunctionKey
{
	uLang::CUTF8String ModulePath;
	uLang::CUTF8String Name;

	// Its place among the functions of the name, in the legacy compiler's order
	int32 Index = 0;
};

FBuiltInModule MakeBuiltInModule()
{
	return FBuiltInModule{"/Verse.org/Verse", "/Verse.org/Native"};
}

static void RegisterBuiltInQueries(IQuerySession& Session)
{
	Session.RegisterQuery(&BuiltInTableQuery, "BuiltInTableQuery")
		.AddVersion(GBuiltInTableQueryVersion)
		.AddData(MakeBuiltInModule())
		.AddData(MakeEffectSets());
}
static const FQueryRegistrar GBuiltInQueriesRegistrar(&RegisterBuiltInQueries);

const char* ToString(EDefinitionKind Kind)
{
	switch (Kind)
	{
	case EDefinitionKind::Class: return "class";
	case EDefinitionKind::Data: return "data";
	case EDefinitionKind::Enumeration: return "enumeration";
	case EDefinitionKind::Enumerator: return "enumerator";
	case EDefinitionKind::Function: return "function";
	case EDefinitionKind::Module: return "module";
	case EDefinitionKind::ModuleAlias: return "module alias";
	case EDefinitionKind::TypeAlias: return "type alias";
	case EDefinitionKind::TypeVariable: return "type variable";
	case EDefinitionKind::Union: return "union";
	case EDefinitionKind::UnionVariant: return "union variant";
	}
	return "";
}

const char* ToString(EAccessLevel Level)
{
	switch (Level)
	{
	case EAccessLevel::Public: return "public";
	case EAccessLevel::Internal: return "internal";
	case EAccessLevel::Protected: return "protected";
	case EAccessLevel::Private: return "private";
	case EAccessLevel::Scoped: return "scoped";
	case EAccessLevel::EpicInternal: return "epic_internal";
	}
	return "";
}

// The global type aliases, the attribute classes with the access levels among them, the data definitions, and the functions and operators
void BuiltInTableQuery(IQueryContext& Context, TOutputHandle<FBuiltInTable> OutHandle)
{
	const uLang::CUTF8String VersePath = Context.GetQueryData<FBuiltInModule>()->Path;
	const uLang::CUTF8String NativePath = Context.GetQueryData<FBuiltInModule>()->NativePath;

	TArray<FBuiltInDefinition> Definitions;

	// The handle of a definition of a module, made when it is first asked for: a definition can have one before it is filled in.
	// `attribscope_attribclass` has its own.
	struct FMadeHandle
	{
		uLang::CUTF8String ModulePath;
		uLang::CUTF8String Name;
		TOutputHandle<FBuiltInDefinition> Handle;
	};
	TArray<FMadeHandle> MadeHandles;
	const auto GetHandle = [&Context, &MadeHandles](const uLang::CUTF8String& ModulePath, const uLang::CUTF8String& Name) -> TOutputHandle<FBuiltInDefinition>
	{
		if (const FMadeHandle* Made = MadeHandles.FindByPredicate([&ModulePath, &Name](const FMadeHandle& Listed) { return Listed.ModulePath == ModulePath && Listed.Name == Name; }))
		{
			return Made->Handle;
		}
		const TOutputHandle<FBuiltInDefinition> Handle = Context.CreateHandle<FBuiltInDefinition>(EBuiltInHandle::Definition, ModulePath, Name);
		MadeHandles.Add(FMadeHandle{ModulePath, Name, Handle});
		return Handle;
	};

	const auto Add = [&Definitions](const uLang::CUTF8String& ModulePath, const char* Name, EDefinitionKind Kind, int32 NumDefinitions = 1) -> FBuiltInDefinition&
	{
		FBuiltInDefinition& Definition = Definitions.AddDefaulted_GetRef();
		Definition.ModulePath = ModulePath;
		Definition.Name = Name;
		Definition.Kind = Kind;
		Definition.NumDefinitions = NumDefinitions;
		return Definition;
	};

	const auto OfKind = [&Context](ETypeKind Kind) -> TQueryHandle<FType>
	{
		return Context.Execute(GlobalTypeQuery, Kind);
	};
	// Gives the alias type, as CTypeAlias::GetType
	const auto AddTypeAlias = [&Context, &Add, &GetHandle, &VersePath](const char* Name, const TQueryHandle<FType>& Type) -> TQueryHandle<FType>
	{
		FTypeDefinition Alias;
		Alias.BuiltIn = GetHandle(VersePath, Name);
		const TQueryHandle<FType> AliasType = Context.Execute(AliasTypeQuery, MoveTemp(Alias), Type);
		Add(VersePath, Name, EDefinitionKind::TypeAlias).AliasType = AliasType;
		return AliasType;
	};

	AddTypeAlias("false", OfKind(ETypeKind::False));
	AddTypeAlias("true", OfKind(ETypeKind::True));
	AddTypeAlias("void", OfKind(ETypeKind::Void));
	AddTypeAlias("any", OfKind(ETypeKind::Any));
	AddTypeAlias("comparable", OfKind(ETypeKind::Comparable));
	AddTypeAlias("logic", OfKind(ETypeKind::Logic));
	AddTypeAlias("rational", OfKind(ETypeKind::Rational));
	AddTypeAlias("char", OfKind(ETypeKind::Char8));
	AddTypeAlias("char32", OfKind(ETypeKind::Char32));

	// No bounds
	const TQueryHandle<FType> IntType = Context.Execute(IntTypeQuery, FIntBound{}, FIntBound{});
	AddTypeAlias("int", IntType);

	// Negative infinity to NaN, as _floatType of the legacy compiler
	const TQueryHandle<FType> FloatType = Context.Execute(FloatTypeQuery, -std::numeric_limits<double>::infinity(), GetFloatTypeBound(std::numeric_limits<double>::quiet_NaN()));
	AddTypeAlias("float", FloatType);

	const TQueryHandle<FType> StringAliasType = AddTypeAlias("string", Context.Execute(ArrayTypeQuery, OfKind(ETypeKind::Char8)));
	const TQueryHandle<FType> TypeType = Context.Execute(TypeTypeQuery, OfKind(ETypeKind::False), OfKind(ETypeKind::Any), Verse::ETypeConstraintFlags::None);
	AddTypeAlias("type", TypeType);

	// The class every other built-in class has as its superclass
	const TQueryHandle<FBuiltInDefinition> AttributeClass = GetHandle(VersePath, "attribute");

	// Where an attribute class may be used, as CSemanticProgram::_attributeScopeFunction of the legacy compiler
	const TQueryHandle<FBuiltInDefinition> ScopeAttribute = GetHandle(VersePath, "attribscope_attribute");
	const TQueryHandle<FBuiltInDefinition> ScopeSpecifier = GetHandle(VersePath, "attribscope_specifier");
	const TQueryHandle<FBuiltInDefinition> ScopeModule = GetHandle(VersePath, "attribscope_module");
	const TQueryHandle<FBuiltInDefinition> ScopeClass = GetHandle(VersePath, "attribscope_class");
	const TQueryHandle<FBuiltInDefinition> ScopeStruct = GetHandle(VersePath, "attribscope_struct");
	const TQueryHandle<FBuiltInDefinition> ScopeData = GetHandle(VersePath, "attribscope_data");
	const TQueryHandle<FBuiltInDefinition> ScopeFunction = GetHandle(VersePath, "attribscope_function");
	const TQueryHandle<FBuiltInDefinition> ScopeEnum = GetHandle(VersePath, "attribscope_enum");
	const TQueryHandle<FBuiltInDefinition> ScopeUnion = GetHandle(VersePath, "attribscope_union");
	const TQueryHandle<FBuiltInDefinition> ScopeEnumerator = GetHandle(VersePath, "attribscope_enumerator");
	const TQueryHandle<FBuiltInDefinition> ScopeAttributeClass = GetHandle(VersePath, "attribscope_attribclass");
	const TQueryHandle<FBuiltInDefinition> ScopeInterface = GetHandle(VersePath, "attribscope_interface");
	const TQueryHandle<FBuiltInDefinition> ScopeIdentifier = GetHandle(VersePath, "attribscope_identifier");
	const TQueryHandle<FBuiltInDefinition> ScopeExpression = GetHandle(VersePath, "attribscope_expression");
	const TQueryHandle<FBuiltInDefinition> ScopeClassMacro = GetHandle(VersePath, "attribscope_classmacro");
	const TQueryHandle<FBuiltInDefinition> ScopeStructMacro = GetHandle(VersePath, "attribscope_structmacro");
	const TQueryHandle<FBuiltInDefinition> ScopeInterfaceMacro = GetHandle(VersePath, "attribscope_interfacemacro");
	const TQueryHandle<FBuiltInDefinition> ScopeEnumMacro = GetHandle(VersePath, "attribscope_enummacro");
	const TQueryHandle<FBuiltInDefinition> ScopeVar = GetHandle(VersePath, "attribscope_var");
	const TQueryHandle<FBuiltInDefinition> ScopeName = GetHandle(VersePath, "attribscope_name");
	const TQueryHandle<FBuiltInDefinition> ScopeEffect = GetHandle(VersePath, "attribscope_effect");
	const TQueryHandle<FBuiltInDefinition> ScopeTypeDefinition = GetHandle(VersePath, "attribscope_typedefinition");
	const TQueryHandle<FBuiltInDefinition> ScopeScopedDefinition = GetHandle(VersePath, "attribscope_scopeddefinition");
	const TQueryHandle<FBuiltInDefinition> ScopeSuperType = GetHandle(VersePath, "attribscope_supertype");

	// A class as CreateAttributeClass of PopulateCoreAPI makes it, with the AddAttributeClass calls that follow it, in their order:
	// who can access the class, and the attribute classes it has. A copy, which `semacompare` checks.
	const auto AddClass = [&Add, &AttributeClass](const uLang::CUTF8String& ModulePath, const char* Name, EAccessLevel DefinitionAccess, std::initializer_list<TQueryHandle<FBuiltInDefinition>> Attributes) -> FBuiltInDefinition&
	{
		FBuiltInDefinition& Definition = Add(ModulePath, Name, EDefinitionKind::Class);
		Definition.DefinitionAccess = DefinitionAccess;
		Definition.Super = AttributeClass;
		for (const TQueryHandle<FBuiltInDefinition>& Attribute : Attributes)
		{
			Definition.Attributes.Add(FBuiltInAttribute{Attribute, VerseInc::SAttribute::EType::Specifier});
		}
		return Definition;
	};
	AddClass(VersePath, "attribute", EAccessLevel::EpicInternal, {}).Super = TQueryHandle<FBuiltInDefinition>();

	// As CreateDataDefinition on a class of PopulateCoreAPI, each of which is given a default value and its type as _NegativeType too
	const auto AddMember = [&Context](FBuiltInDefinition& Class, const char* Name, const TQueryHandle<FType>& Type)
	{
		FBuiltInDefinition Member;
		Member.ModulePath = uLang::CUTF8String("%s/%s", Class.ModulePath.AsCString(), Class.Name.AsCString());
		Member.Name = Name;
		Member.Kind = EDefinitionKind::Data;
		Member.Type = Type;
		Member.NegativeType = Type;
		Member.bHasDefault = true;

		const TOutputHandle<FBuiltInDefinition> Handle = Context.CreateHandle<FBuiltInDefinition>(EBuiltInHandle::Definition, Member.ModulePath, Member.Name);
		Handle.Finalize(MoveTemp(Member));
		Class.Members.Add(Handle);

		const TOutputHandle<FDefinition> UseHandle = Context.CreateHandle<FDefinition>(EBuiltInHandle::LookupDefinition, Member.ModulePath, Member.Name, false, 0);
		FDefinition Use;
		Use.BuiltIn = Handle;
		UseHandle.Finalize(MoveTemp(Use));
		Class.MemberDefinitions.Add(UseHandle);
	};

	// As MakeAccessLevelAttributeClass, with the scopes of AddStandardAccessLevelAttributes
	const auto AddAccessLevel = [&](const char* Name, EAccessLevel DefinitionAccess)
	{
		AddClass(VersePath, Name, DefinitionAccess,
			{ScopeModule, ScopeClass, ScopeStruct, ScopeFunction, ScopeData, ScopeEnum, ScopeEnumerator, ScopeUnion, ScopeAttributeClass, ScopeInterface, ScopeName, ScopeTypeDefinition, ScopeClassMacro, ScopeStructMacro, ScopeInterfaceMacro, ScopeEnumMacro, ScopeVar, ScopeSpecifier, ScopeScopedDefinition});
	};
	AddAccessLevel("public", EAccessLevel::Public);
	AddAccessLevel("protected", EAccessLevel::Public);
	AddAccessLevel("private", EAccessLevel::Public);
	AddAccessLevel("internal", EAccessLevel::Public);
	AddAccessLevel("scoped", EAccessLevel::Public);
	AddAccessLevel("epic_internal", EAccessLevel::EpicInternal);

	AddClass(VersePath, "abstract", EAccessLevel::Public, {ScopeClassMacro, ScopeClass, ScopeSpecifier});
	AddClass(VersePath, "allocates", EAccessLevel::Public, {ScopeFunction, ScopeClass, ScopeInterface, ScopeStruct, ScopeAttributeClass, ScopeEffect, ScopeSpecifier});
	AddClass(VersePath, "attribscope_attribclass", EAccessLevel::EpicInternal, {ScopeAttributeClass, ScopeAttribute});
	AddClass(VersePath, "attribscope_attribute", EAccessLevel::EpicInternal, {ScopeAttributeClass, ScopeAttribute});
	AddClass(VersePath, "attribscope_class", EAccessLevel::EpicInternal, {ScopeAttributeClass, ScopeAttribute});
	AddClass(VersePath, "attribscope_classmacro", EAccessLevel::EpicInternal, {ScopeAttributeClass, ScopeAttribute});
	AddClass(VersePath, "attribscope_data", EAccessLevel::EpicInternal, {ScopeAttributeClass, ScopeAttribute});
	AddClass(VersePath, "attribscope_effect", EAccessLevel::EpicInternal, {ScopeAttributeClass, ScopeAttribute});
	AddClass(VersePath, "attribscope_enum", EAccessLevel::EpicInternal, {ScopeAttributeClass, ScopeAttribute});
	AddClass(VersePath, "attribscope_enumerator", EAccessLevel::EpicInternal, {ScopeAttributeClass, ScopeAttribute});
	AddClass(VersePath, "attribscope_enummacro", EAccessLevel::EpicInternal, {ScopeAttributeClass, ScopeAttribute});
	AddClass(VersePath, "attribscope_expression", EAccessLevel::EpicInternal, {ScopeAttributeClass, ScopeAttribute});
	AddClass(VersePath, "attribscope_function", EAccessLevel::EpicInternal, {ScopeAttributeClass, ScopeAttribute});
	AddClass(VersePath, "attribscope_identifier", EAccessLevel::EpicInternal, {ScopeAttributeClass, ScopeAttribute});
	AddClass(VersePath, "attribscope_interface", EAccessLevel::EpicInternal, {ScopeAttributeClass, ScopeAttribute});
	AddClass(VersePath, "attribscope_interfacemacro", EAccessLevel::EpicInternal, {ScopeAttributeClass, ScopeAttribute});
	AddClass(VersePath, "attribscope_module", EAccessLevel::EpicInternal, {ScopeAttributeClass, ScopeAttribute});
	AddClass(VersePath, "attribscope_name", EAccessLevel::EpicInternal, {ScopeAttributeClass, ScopeAttribute});
	AddClass(VersePath, "attribscope_scopeddefinition", EAccessLevel::EpicInternal, {ScopeAttributeClass, ScopeAttribute});
	AddClass(VersePath, "attribscope_specifier", EAccessLevel::EpicInternal, {ScopeAttributeClass, ScopeAttribute});
	AddClass(VersePath, "attribscope_struct", EAccessLevel::EpicInternal, {ScopeAttributeClass, ScopeAttribute});
	AddClass(VersePath, "attribscope_structmacro", EAccessLevel::EpicInternal, {ScopeAttributeClass, ScopeAttribute});
	AddClass(VersePath, "attribscope_supertype", EAccessLevel::EpicInternal, {ScopeAttributeClass, ScopeAttribute});
	AddClass(VersePath, "attribscope_typedefinition", EAccessLevel::EpicInternal, {ScopeAttributeClass, ScopeAttribute});
	AddClass(VersePath, "attribscope_union", EAccessLevel::EpicInternal, {});
	AddClass(VersePath, "attribscope_var", EAccessLevel::EpicInternal, {});
	AddClass(VersePath, "castable", EAccessLevel::Public, {ScopeClass, ScopeClassMacro, ScopeInterface, ScopeInterfaceMacro});
	AddClass(VersePath, "closed", EAccessLevel::Public, {ScopeFunction, ScopeEnum, ScopeEnumMacro, ScopeEffect, ScopeSpecifier, ScopeUnion});
	AddClass(VersePath, "computes", EAccessLevel::Public, {ScopeFunction, ScopeClass, ScopeInterface, ScopeStruct, ScopeAttributeClass, ScopeEffect, ScopeSpecifier, ScopeUnion});
	AddClass(VersePath, "concrete", EAccessLevel::Public, {ScopeClass, ScopeClassMacro, ScopeStruct, ScopeStructMacro, ScopeSpecifier});
	AddClass(VersePath, "constructor", EAccessLevel::Public, {ScopeFunction, ScopeName, ScopeIdentifier, ScopeSpecifier});
	AddClass(VersePath, "converges", EAccessLevel::Public, {ScopeFunction, ScopeClass, ScopeInterface, ScopeStruct, ScopeAttributeClass, ScopeEffect, ScopeSpecifier, ScopeUnion});
	AddClass(VersePath, "customattribhandler", EAccessLevel::EpicInternal, {ScopeAttributeClass, ScopeAttribute});
	AddClass(VersePath, "decides", EAccessLevel::Public, {ScopeFunction, ScopeClass, ScopeInterface, ScopeStruct, ScopeAttributeClass, ScopeEffect, ScopeSpecifier});
	FBuiltInDefinition& Deprecated = AddClass(VersePath, "deprecated", EAccessLevel::EpicInternal, {ScopeClass, ScopeStruct, ScopeData, ScopeFunction, ScopeEnum, ScopeEnumerator, ScopeInterface, ScopeAttribute, ScopeTypeDefinition, ScopeModule});
	AddMember(Deprecated, "Message", StringAliasType);
	AddMember(Deprecated, "DiscontinuedAtFNVersion", IntType);
	AddClass(VersePath, "experimental", EAccessLevel::EpicInternal, {ScopeClass, ScopeStruct, ScopeData, ScopeFunction, ScopeEnum, ScopeEnumerator, ScopeInterface, ScopeTypeDefinition, ScopeAttribute, ScopeModule});
	AddClass(VersePath, "expose_to_web_data_sync_service_reads", EAccessLevel::EpicInternal, {ScopeData, ScopeAttribute});
	AddClass(VersePath, "expose_to_web_data_sync_service_writes", EAccessLevel::EpicInternal, {ScopeData, ScopeAttribute});
	AddClass(VersePath, "final", EAccessLevel::Public, {ScopeFunction, ScopeData, ScopeClass, ScopeClassMacro, ScopeName, ScopeSpecifier, ScopeUnion});
	AddClass(VersePath, "final_super", EAccessLevel::Public, {ScopeClass, ScopeClassMacro});
	AddClass(VersePath, "final_super_base", EAccessLevel::EpicInternal, {ScopeClass, ScopeClassMacro, ScopeInterface, ScopeInterfaceMacro});
	AddClass(VersePath, "getter_attribute", EAccessLevel::EpicInternal, {ScopeData, ScopeName, ScopeSpecifier});
	AddClass(VersePath, "ignore_unreachable", EAccessLevel::EpicInternal, {ScopeExpression, ScopeAttribute});
	AddClass(VersePath, "intrinsic", EAccessLevel::Private, {ScopeFunction, ScopeSpecifier});
	AddClass(VersePath, "localizes", EAccessLevel::Public, {ScopeName, ScopeData, ScopeSpecifier, ScopeFunction});
	AddClass(VersePath, "module_scoped_var_weak_map_key", EAccessLevel::EpicInternal, {ScopeClass, ScopeClassMacro, ScopeSpecifier});
	AddClass(VersePath, "native", EAccessLevel::EpicInternal, {ScopeClass, ScopeStruct, ScopeFunction, ScopeData, ScopeEnum, ScopeEnumerator, ScopeAttributeClass, ScopeInterface, ScopeName, ScopeTypeDefinition, ScopeSpecifier});
	AddClass(VersePath, "native_callable", EAccessLevel::EpicInternal, {ScopeFunction, ScopeName, ScopeSpecifier});
	AddClass(VersePath, "open", EAccessLevel::Public, {ScopeEnum, ScopeEnumMacro, ScopeUnion});
	AddClass(VersePath, "override", EAccessLevel::Public, {ScopeFunction, ScopeData, ScopeName, ScopeSpecifier});
	AddClass(VersePath, "persistable", EAccessLevel::Public, {ScopeClass, ScopeClassMacro, ScopeStruct, ScopeStructMacro, ScopeEnum, ScopeEnumMacro, ScopeSpecifier, ScopeUnion});
	AddClass(VersePath, "persistent", EAccessLevel::EpicInternal, {ScopeClass, ScopeClassMacro, ScopeStruct, ScopeStructMacro, ScopeSpecifier});
	AddClass(VersePath, "predicts", EAccessLevel::Public, {ScopeFunction, ScopeClass, ScopeInterface, ScopeStruct, ScopeAttributeClass, ScopeEffect, ScopeSpecifier, ScopeData, ScopeName, ScopeSpecifier});
	AddClass(VersePath, "predicts_compatible", EAccessLevel::EpicInternal, {ScopeClass});
	AddClass(VersePath, "predicts_extern", EAccessLevel::EpicInternal, {ScopeData});
	AddClass(VersePath, "reads", EAccessLevel::Public, {ScopeFunction, ScopeClass, ScopeInterface, ScopeStruct, ScopeAttributeClass, ScopeEffect, ScopeSpecifier});
	AddClass(VersePath, "remover_attribute", EAccessLevel::EpicInternal, {ScopeData, ScopeName, ScopeSpecifier});
	AddClass(VersePath, "rtfm_always_open", EAccessLevel::EpicInternal, {ScopeFunction});
	AddClass(VersePath, "setter_attribute", EAccessLevel::EpicInternal, {ScopeData, ScopeName, ScopeSpecifier});
	AddClass(VersePath, "suspends", EAccessLevel::Public, {ScopeFunction, ScopeClass, ScopeInterface, ScopeStruct, ScopeAttributeClass, ScopeEffect, ScopeSpecifier});
	AddClass(VersePath, "transacts", EAccessLevel::Public, {ScopeFunction, ScopeClass, ScopeInterface, ScopeStruct, ScopeAttributeClass, ScopeEffect, ScopeSpecifier});
	AddClass(VersePath, "uht_comparable", EAccessLevel::EpicInternal, {ScopeStruct, ScopeStructMacro});
	AddClass(VersePath, "unique", EAccessLevel::Public, {ScopeClass, ScopeClassMacro, ScopeInterface, ScopeInterfaceMacro, ScopeSpecifier});
	AddClass(VersePath, "varies", EAccessLevel::Public, {ScopeFunction, ScopeClass, ScopeInterface, ScopeStruct, ScopeAttributeClass, ScopeEffect, ScopeSpecifier});
	AddClass(VersePath, "vm_no_effect_token", EAccessLevel::EpicInternal, {ScopeFunction});
	AddClass(VersePath, "writes", EAccessLevel::Public, {ScopeFunction, ScopeClass, ScopeInterface, ScopeStruct, ScopeAttributeClass, ScopeEffect, ScopeSpecifier});
	FBuiltInDefinition& Available = AddClass(NativePath, "available", EAccessLevel::EpicInternal, {ScopeClass, ScopeStruct, ScopeData, ScopeFunction, ScopeEnum, ScopeEnumerator, ScopeInterface, ScopeAttribute, ScopeTypeDefinition, ScopeSuperType, ScopeModule});
	AddMember(Available, "MinUploadedAtFNVersion", IntType);

	FBuiltInTable Table;
	Table.EffectSets = *Context.GetQueryData<FEffectSets>();

	const TQueryHandle<FBuiltInDefinition> ReadsClass = GetHandle(VersePath, "reads");
	const TQueryHandle<FBuiltInDefinition> WritesClass = GetHandle(VersePath, "writes");
	const TQueryHandle<FBuiltInDefinition> AllocatesClass = GetHandle(VersePath, "allocates");
	const TQueryHandle<FBuiltInDefinition> TransactsClass = GetHandle(VersePath, "transacts");
	const TQueryHandle<FBuiltInDefinition> ComputesClass = GetHandle(VersePath, "computes");
	const TQueryHandle<FBuiltInDefinition> ConvergesClass = GetHandle(VersePath, "converges");
	const TQueryHandle<FBuiltInDefinition> SuspendsClass = GetHandle(VersePath, "suspends");
	const TQueryHandle<FBuiltInDefinition> DecidesClass = GetHandle(VersePath, "decides");
	const TQueryHandle<FBuiltInDefinition> PredictsClass = GetHandle(VersePath, "predicts");
	const TQueryHandle<FBuiltInDefinition> VariesClassDeprecated = GetHandle(VersePath, "varies");
	Table.PredictsClass = PredictsClass;

	// As PopulateEffectDescriptorTable
	{
		const auto AddEffectDescriptor = [&Table](const TQueryHandle<FBuiltInDefinition>& Class, const FEffectSet& EffectSet, const FEffectSet& RescindFromDefault,
			std::initializer_list<TQueryHandle<FBuiltInDefinition>> MutualExclusions, bool bAllowInDecomposition = true)
		{
			FEffectDescriptor& Descriptor = Table.EffectDescriptorTables.Latest.AddDefaulted_GetRef();
			Descriptor.Class = Class;
			Descriptor.EffectSet = EffectSet;
			Descriptor.RescindFromDefault = RescindFromDefault;
			Descriptor.MutualExclusions.Append(MutualExclusions);
			Descriptor.bAllowInDecomposition = bAllowInDecomposition;
		};

		const FEffectSets& EffectSets = Table.EffectSets;
		const FEffectSet Heap = FEffectSet(EVerseEffect::Reads) | FEffectSet(EVerseEffect::Writes) | FEffectSet(EVerseEffect::Allocates) | FEffectSet(EVerseEffect::NoRollback);
		const FEffectSet DivergesAndHeap = FEffectSet(EVerseEffect::Diverges) | Heap;

		AddEffectDescriptor(ReadsClass, EffectSets.Reads, Heap, {TransactsClass});
		AddEffectDescriptor(WritesClass, EffectSets.Writes, Heap, {TransactsClass});
		AddEffectDescriptor(AllocatesClass, EffectSets.Allocates, Heap, {TransactsClass, VariesClassDeprecated});
		AddEffectDescriptor(TransactsClass, EffectSets.Transacts, Heap, {ReadsClass, WritesClass, AllocatesClass, VariesClassDeprecated, ComputesClass, ConvergesClass});
		AddEffectDescriptor(ComputesClass, EffectSets.Computes, DivergesAndHeap, {TransactsClass, VariesClassDeprecated, ConvergesClass});
		AddEffectDescriptor(ConvergesClass, EffectSets.Converges, DivergesAndHeap, {TransactsClass, VariesClassDeprecated, ComputesClass});
		AddEffectDescriptor(SuspendsClass, EffectSets.Suspends, FEffectSet(EVerseEffect::Suspends), {});
		AddEffectDescriptor(DecidesClass, EffectSets.Decides, FEffectSet(EVerseEffect::Decides), {});
		AddEffectDescriptor(PredictsClass, FEffectSet(), FEffectSet(EVerseEffect::Dictates), {});
		AddEffectDescriptor(VariesClassDeprecated, EffectSets.VariesDeprecated, Heap, {TransactsClass, AllocatesClass, ComputesClass, ConvergesClass}, false);

		// The table of a package uploaded before `decides` stopped implying `computes`
		Table.EffectDescriptorTables.Pre3100 = Table.EffectDescriptorTables.Latest;
		for (FEffectDescriptor& Descriptor : Table.EffectDescriptorTables.Pre3100)
		{
			if (Descriptor.Class == DecidesClass)
			{
				Descriptor.EffectSet |= EffectSets.Computes;
			}
		}

		for (const FEffectDescriptor& Descriptor : Table.EffectDescriptorTables.Latest)
		{
			if (Descriptor.bAllowInDecomposition)
			{
				Table.OrderedEffectDecompositionData.Add(FEffectDecompositionMapping{Descriptor.EffectSet, Descriptor.Class});
			}
		}

		// The classes of the most effects first, so that the effects of `transacts` print as that. Then by name.
		const auto GetName = [&MadeHandles](const TQueryHandle<FBuiltInDefinition>& Class) -> const uLang::CUTF8String&
		{
			return MadeHandles.FindByPredicate([&Class](const FMadeHandle& Made) { return Made.Handle == Class; })->Name;
		};
		Table.OrderedEffectDecompositionData.StableSort([&GetName](const FEffectDecompositionMapping& A, const FEffectDecompositionMapping& B)
		{
			if (A.Effects.Num() == B.Effects.Num())
			{
				return GetName(A.Class) < GetName(B.Class);
			}
			return A.Effects.Num() > B.Effects.Num();
		});

		// As ValidateEffectDescriptorTable
		for (const FEffectDescriptor& Descriptor : Table.EffectDescriptorTables.Latest)
		{
			for (const TQueryHandle<FBuiltInDefinition>& Excluded : Descriptor.MutualExclusions)
			{
				const FEffectDescriptor* ExcludedDescriptor = Table.EffectDescriptorTables.Latest.FindByPredicate([&Excluded](const FEffectDescriptor& Listed) { return Listed.Class == Excluded; });
				checkf(ExcludedDescriptor != nullptr && ExcludedDescriptor->MutualExclusions.Contains(Descriptor.Class), TEXT("%hs and %hs do not exclude each other"), GetName(Descriptor.Class).AsCString(), GetName(Excluded).AsCString());
			}
		}
	}

	// As _InfDefinition and _NaNDefinition: the type is the float type of the one value
	const TQueryHandle<FBuiltInDefinition> IntrinsicClass = GetHandle(VersePath, "intrinsic");
	const auto AddFloat = [&Context, &Add, &VersePath, &IntrinsicClass](const char* Name, double Value)
	{
		FBuiltInDefinition& Definition = Add(VersePath, Name, EDefinitionKind::Data);
		Definition.Type = Context.Execute(FloatTypeQuery, GetFloatTypeBound(Value), GetFloatTypeBound(Value));
		Definition.NegativeType = Definition.Type;
		Definition.Attributes.Add(FBuiltInAttribute{IntrinsicClass, VerseInc::SAttribute::EType::Specifier});
	};
	AddFloat("Inf", std::numeric_limits<double>::infinity());
	AddFloat("NaN", std::numeric_limits<double>::quiet_NaN());

	// What follows is a copy of the functions and operators of PopulateCoreAPI, in its order, which `semacompare` checks.

	const auto ToEffectSet = [&Table](std::initializer_list<TQueryHandle<FBuiltInDefinition>> EffectClasses)
	{
		return ConvertEffectClassesToEffectSet(Table, MakeArrayView(EffectClasses), Table.EffectSets.FunctionDefault).GetValue();
	};
	const FEffectSet ConvergesEffectSet = ToEffectSet({ConvergesClass, PredictsClass});
	const FEffectSet ConvergesDecidesEffectSet = ToEffectSet({ConvergesClass, DecidesClass, PredictsClass});
	const FEffectSet ConvergesReadsDecidesPredictsEffectSet = ToEffectSet({ConvergesClass, ReadsClass, DecidesClass, PredictsClass});
	const FEffectSet ConvergesReadsDecidesEffectSet = ToEffectSet({ConvergesClass, ReadsClass, DecidesClass});
	const FEffectSet ComputesEffectSet = ToEffectSet({ComputesClass});
	const FEffectSet TransactsPredictsEffectSet = ToEffectSet({TransactsClass, PredictsClass});
	const FEffectSet TransactsDecidesPredictsEffectSet = ToEffectSet({TransactsClass, DecidesClass, PredictsClass});

	const TQueryHandle<FType> FalseType = OfKind(ETypeKind::False);
	const TQueryHandle<FType> VoidType = OfKind(ETypeKind::Void);
	const TQueryHandle<FType> AnyType = OfKind(ETypeKind::Any);
	const TQueryHandle<FType> ComparableType = OfKind(ETypeKind::Comparable);
	const TQueryHandle<FType> PersistableType = OfKind(ETypeKind::Persistable);
	const TQueryHandle<FType> LogicType = OfKind(ETypeKind::Logic);
	const TQueryHandle<FType> RationalType = OfKind(ETypeKind::Rational);
	const TQueryHandle<FType> Char8Type = OfKind(ETypeKind::Char8);
	const TQueryHandle<FType> Char32Type = OfKind(ETypeKind::Char32);
	const TQueryHandle<FType> EmptyTupleType = Context.Execute(TupleTypeQuery, FTypeList(), 0);

	// As the functions of CSemanticProgram of these names
	const auto GetOrCreateTypeType = [&Context](const TQueryHandle<FType>& NegativeType, const TQueryHandle<FType>& PositiveType, Verse::ETypeConstraintFlags Constraints = Verse::ETypeConstraintFlags::None) -> TQueryHandle<FType>
	{
		return Context.Execute(TypeTypeQuery, NegativeType, PositiveType, Constraints);
	};
	const auto GetOrCreateArrayType = [&Context](const TQueryHandle<FType>& ElementType) -> TQueryHandle<FType>
	{
		return Context.Execute(ArrayTypeQuery, ElementType);
	};
	const auto GetOrCreateMapType = [&Context](const TQueryHandle<FType>& KeyType, const TQueryHandle<FType>& ValueType) -> TQueryHandle<FType>
	{
		return Context.Execute(MapTypeQuery, KeyType, ValueType, false);
	};
	const auto GetOrCreateWeakMapType = [&Context](const TQueryHandle<FType>& KeyType, const TQueryHandle<FType>& ValueType) -> TQueryHandle<FType>
	{
		return Context.Execute(MapTypeQuery, KeyType, ValueType, true);
	};
	const auto GetOrCreateReferenceType = [&Context](const TQueryHandle<FType>& NegativeValueType, const TQueryHandle<FType>& PositiveValueType) -> TQueryHandle<FType>
	{
		return Context.Execute(ReferenceTypeQuery, NegativeValueType, PositiveValueType);
	};
	const auto GetOrCreateOptionType = [&Context](const TQueryHandle<FType>& ValueType) -> TQueryHandle<FType>
	{
		return Context.Execute(OptionTypeQuery, ValueType);
	};
	const auto GetOrCreateTupleType = [&Context](std::initializer_list<TQueryHandle<FType>> Elements) -> TQueryHandle<FType>
	{
		FTypeList List;
		List.Types.Append(Elements);
		const int32 FirstNamedIndex = List.Types.Num();
		return Context.Execute(TupleTypeQuery, MoveTemp(List), FirstNamedIndex);
	};
	const auto GetOrCreateFunctionType = [&Context](const TQueryHandle<FType>& ParamsType, const TQueryHandle<FType>& ReturnType, const FEffectSet& Effects, bool bClosed = false,
		std::initializer_list<TQueryHandle<FTypeVariableType>> TypeVariables = {}, bool bImplicitlySpecialized = false) -> TQueryHandle<FFunctionType>
	{
		FTypeVariableList List;
		List.Variables.Append(TypeVariables);
		return Context.Execute(FunctionTypeQuery, ParamsType, ReturnType, Effects, MoveTemp(List), bImplicitlySpecialized, bClosed);
	};

	const TQueryHandle<FType> ComparableSubtypeType = GetOrCreateTypeType(FalseType, ComparableType);

	// Each function is a definition of its own, which is filled in as PopulateCoreAPI does and finalized after the last one.
	// A function is known here by its place in this array.
	struct FMadeFunction
	{
		FBuiltInFunctionKey Key;
		FBuiltInDefinition Definition;
		TOutputHandle<FBuiltInDefinition> Handle;
	};
	TArray<FMadeFunction> Functions;

	// As CScope::CreateFunction on the built-in part of the Verse module
	const auto AddFunction = [&Context, &Functions, &VersePath](const char* Name) -> int32
	{
		int32 IndexInName = 0;
		for (const FMadeFunction& Other : Functions)
		{
			IndexInName += Other.Key.Name == Name ? 1 : 0;
		}

		FMadeFunction& Function = Functions.AddDefaulted_GetRef();
		Function.Key = FBuiltInFunctionKey{VersePath, Name, IndexInName};
		Function.Definition.ModulePath = VersePath;
		Function.Definition.Name = Name;
		Function.Definition.Kind = EDefinitionKind::Function;
		Function.Handle = Context.CreateHandle<FBuiltInDefinition>(EBuiltInHandle::Function, Function.Key.ModulePath, Function.Key.Name, Function.Key.Index);
		return Functions.Num() - 1;
	};
	const auto SetAccessLevel = [&Functions](int32 Function, EAccessLevel Level)
	{
		Functions[Function].Definition.DefinitionAccess = Level;
	};
	const auto AddAttributeClass = [&Functions](int32 Function, const TQueryHandle<FBuiltInDefinition>& Class)
	{
		Functions[Function].Definition.Attributes.Add(FBuiltInAttribute{Class, VerseInc::SAttribute::EType::Specifier});
	};
	const auto SetExtensionFieldAccessorKind = [&Functions](int32 Function, EExtensionFieldAccessorKind Kind)
	{
		Functions[Function].Definition.ExtensionFieldAccessorKind = Kind;
	};

	// As AddAvailableAttribute: `available{MinUploadedAtFNVersion := Version}`
	const TQueryHandle<FBuiltInDefinition> AvailableClass = GetHandle(NativePath, "available");
	const auto AddAvailableAttribute = [&Functions, &AvailableClass](int32 Function, int64 Version)
	{
		FBuiltInAttribute& Attribute = Functions[Function].Definition.Attributes.AddDefaulted_GetRef();
		Attribute.Class = AvailableClass;
		Attribute.Type = VerseInc::SAttribute::EType::Attribute;
		Attribute.Arguments.Add(FBuiltInAttributeArgument{"MinUploadedAtFNVersion", Version});
	};

	// As CScope::CreateTypeVariable on the function
	const auto CreateTypeVariable = [&Context, &Functions](int32 Function, const char* Name, const TQueryHandle<FType>& NegativeType, const TQueryHandle<FType>& PositiveType) -> TQueryHandle<FTypeVariableType>
	{
		FTypeVariableType Variable;
		Variable.Name = Name;
		Variable.NegativeType = NegativeType;
		Variable.PositiveType = PositiveType;

		const FBuiltInFunctionKey& Key = Functions[Function].Key;
		const TOutputHandle<FTypeVariableType> Handle = Context.CreateHandle<FTypeVariableType>(EBuiltInHandle::FunctionMember, Key.ModulePath, Key.Name, Key.Index, EDefinitionKind::TypeVariable, Name);
		Handle.Finalize(MoveTemp(Variable));
		return Handle;
	};

	// As CScope::CreateDataDefinition on the function: a parameter of it
	const auto CreateDataDefinition = [&Context, &Functions](int32 Function, const char* Name, const TQueryHandle<FType>& Type,
		const TQueryHandle<FType>& NegativeType = TQueryHandle<FType>(), const TQueryHandle<FTypeVariableType>& ImplicitParam = TQueryHandle<FTypeVariableType>()) -> TQueryHandle<FBuiltInDefinition>
	{
		const FBuiltInFunctionKey& Key = Functions[Function].Key;

		FBuiltInDefinition Param;
		Param.ModulePath = uLang::CUTF8String("%s/%s", Key.ModulePath.AsCString(), Key.Name.AsCString());
		Param.Name = Name;
		Param.Kind = EDefinitionKind::Data;
		Param.Type = Type;
		Param.NegativeType = NegativeType;
		Param.ImplicitParam = ImplicitParam;

		const TOutputHandle<FBuiltInDefinition> Handle = Context.CreateHandle<FBuiltInDefinition>(EBuiltInHandle::FunctionMember, Key.ModulePath, Key.Name, Key.Index, EDefinitionKind::Data, Name);
		Handle.Finalize(MoveTemp(Param));
		return Handle;
	};

	// As CSemanticProgram::CreateExplicitTypeParam. TypeConstraints are those of Type.
	struct FExplicitTypeParam
	{
		TQueryHandle<FBuiltInDefinition> DataDefinition;

		// Of DataDefinition
		TQueryHandle<FType> Type;

		TQueryHandle<FTypeVariableType> TypeVariable;
		TQueryHandle<FTypeVariableType> NegativeTypeVariable;
	};
	const auto CreateExplicitTypeParam = [&](int32 Function, const char* DataName, const char* TypeName, const char* NegativeTypeName, const TQueryHandle<FType>& Type, Verse::ETypeConstraintFlags TypeConstraints) -> FExplicitTypeParam
	{
		// Each variable names the other, so both have a handle before either is filled in
		const FBuiltInFunctionKey& Key = Functions[Function].Key;
		const TOutputHandle<FTypeVariableType> TypeVariableOutput = Context.CreateHandle<FTypeVariableType>(EBuiltInHandle::FunctionMember, Key.ModulePath, Key.Name, Key.Index, EDefinitionKind::TypeVariable, TypeName);
		const TOutputHandle<FTypeVariableType> NegativeTypeVariableOutput = Context.CreateHandle<FTypeVariableType>(EBuiltInHandle::FunctionMember, Key.ModulePath, Key.Name, Key.Index, EDefinitionKind::TypeVariable, NegativeTypeName);
		const TQueryHandle<FTypeVariableType> TypeVariable = TypeVariableOutput;
		const TQueryHandle<FTypeVariableType> NegativeTypeVariable = NegativeTypeVariableOutput;

		FTypeVariableType Variable;
		Variable.Name = TypeName;
		Variable.NegativeType = Type;
		Variable.PositiveType = Type;
		Variable.ExplicitParamVariable = TypeVariable;
		Variable.NegativeTypeVariable = NegativeTypeVariable;
		TypeVariableOutput.Finalize(MoveTemp(Variable));

		const TQueryHandle<FType> NegativeTypeVariableType = GetOrCreateTypeType(FalseType, TypeVariable);
		FTypeVariableType NegativeVariable;
		NegativeVariable.Name = NegativeTypeName;
		NegativeVariable.NegativeType = NegativeTypeVariableType;
		NegativeVariable.PositiveType = NegativeTypeVariableType;
		NegativeVariable.ExplicitParamVariable = TypeVariable;
		NegativeTypeVariableOutput.Finalize(MoveTemp(NegativeVariable));

		const TQueryHandle<FType> DataDefinitionType = GetOrCreateTypeType(NegativeTypeVariable, NegativeTypeVariable, TypeConstraints);
		return FExplicitTypeParam{CreateDataDefinition(Function, DataName, DataDefinitionType, DataDefinitionType, TypeVariable), DataDefinitionType, TypeVariable, NegativeTypeVariable};
	};

	// Sets _Signature, and _NegativeType, which every built-in function has the same type as
	const auto SetSignature = [&Functions](int32 Function, const TQueryHandle<FFunctionType>& FunctionType, std::initializer_list<TQueryHandle<FBuiltInDefinition>> Params)
	{
		FBuiltInDefinition& Definition = Functions[Function].Definition;
		Definition.NegativeType = FunctionType;
		Definition.Signature.FunctionType = FunctionType;
		Definition.Signature.Params.Append(Params);
	};

	// The lambdas of PopulateCoreAPI of these names

	struct FTypedName
	{
		const char* Name;
		TQueryHandle<FType> Type;
	};
	const auto CreateFunction = [&](const char* FunctionName, std::initializer_list<FTypedName> Params, const TQueryHandle<FType>& ReturnType, const FEffectSet& Effects) -> int32
	{
		const int32 NewFunction = AddFunction(FunctionName);

		FTypeList ParamTypes;
		for (const FTypedName& Param : Params)
		{
			ParamTypes.Types.Add(Param.Type);
		}
		const TQueryHandle<FFunctionType> FunctionType = GetOrCreateFunctionType(GetOrCreateParamType(Context, MoveTemp(ParamTypes)), ReturnType, Effects);

		FBuiltInDefinition& Definition = Functions[NewFunction].Definition;
		for (const FTypedName& Param : Params)
		{
			Definition.Signature.Params.Add(CreateDataDefinition(NewFunction, Param.Name, Param.Type));
		}
		Definition.NegativeType = FunctionType;
		Definition.Signature.FunctionType = FunctionType;
		SetAccessLevel(NewFunction, EAccessLevel::Public);
		return NewFunction;
	};
	const auto CreateIntrinsicFunction = [&](const char* FunctionName, std::initializer_list<FTypedName> Params, const TQueryHandle<FType>& ReturnType, const FEffectSet& Effects) -> int32
	{
		const int32 NewFunction = CreateFunction(FunctionName, Params, ReturnType, Effects);
		AddAttributeClass(NewFunction, IntrinsicClass);
		return NewFunction;
	};

	// `FunctionName`(Lhs:t, Rhs:comparable where t:subtype(comparable)):t
	const auto ComparableOp = [&](const char* FunctionName) -> int32
	{
		const int32 NewFunction = AddFunction(FunctionName);
		const TQueryHandle<FTypeVariableType> Type = CreateTypeVariable(NewFunction, "t", GetOrCreateTypeType(FalseType, ComparableType), GetOrCreateTypeType(FalseType, ComparableType));
		const TQueryHandle<FFunctionType> FunctionType = GetOrCreateFunctionType(
			GetOrCreateTupleType({Type, ComparableType}),
			Type,
			ConvergesDecidesEffectSet,
			/*bClosed*/ false,
			{Type});
		SetSignature(NewFunction, FunctionType, {
			CreateDataDefinition(NewFunction, "Lhs", Type),
			CreateDataDefinition(NewFunction, "Rhs", ComparableType)});
		SetAccessLevel(NewFunction, EAccessLevel::Public);
		AddAttributeClass(NewFunction, IntrinsicClass);
		return NewFunction;
	};
	const auto AddUnaryOp = [&](const TQueryHandle<FType>& OpType, const char* FunctionName, bool bFallible = false) -> int32
	{
		return CreateIntrinsicFunction(FunctionName, {{"Value", OpType}}, OpType, bFallible ? ConvergesDecidesEffectSet : ConvergesEffectSet);
	};
	const auto AddBinaryOp = [&](const TQueryHandle<FType>& OpType, const char* FunctionName, bool bFallible = false) -> int32
	{
		return CreateIntrinsicFunction(FunctionName, {{"Lhs", OpType}, {"Rhs", OpType}}, OpType, bFallible ? ConvergesDecidesEffectSet : ConvergesEffectSet);
	};
	const auto AddAsymmetricBinaryOp = [&](const TQueryHandle<FType>& LeftType, const TQueryHandle<FType>& RightType, const TQueryHandle<FType>& ResultType, const char* FunctionName, bool bFallible = false) -> int32
	{
		return CreateIntrinsicFunction(FunctionName, {{"Lhs", LeftType}, {"Rhs", RightType}}, ResultType, bFallible ? ConvergesDecidesEffectSet : ConvergesEffectSet);
	};
	const auto AddAssignOp = [&](const TQueryHandle<FType>& OpType, const char* FunctionName, bool bFallible = false) -> int32
	{
		const TQueryHandle<FType> ReferenceType = GetOrCreateReferenceType(OpType, OpType);
		return CreateIntrinsicFunction(FunctionName, {{"Lhs", ReferenceType}, {"Rhs", OpType}}, OpType, bFallible ? TransactsDecidesPredictsEffectSet : TransactsPredictsEffectSet);
	};
	const auto AddIntDivide = [&]() -> int32
	{
		return CreateIntrinsicFunction("operator'/'", {{"Lhs", IntType}, {"Rhs", IntType}}, RationalType, ConvergesDecidesEffectSet);
	};
	const auto AddRationalOp = [&](const char* FunctionName) -> int32
	{
		return CreateIntrinsicFunction(FunctionName, {{"Value", RationalType}}, IntType, ConvergesEffectSet);
	};

	// Each the first function of its name: FindComparableEqualOp and FindComparableNotEqualOp find it by that
	ComparableOp("operator'='");
	ComparableOp("operator'<>'");

	AddUnaryOp(IntType, "prefix'-'");
	AddBinaryOp(IntType, "operator'+'");
	AddBinaryOp(IntType, "operator'-'");
	AddBinaryOp(IntType, "operator'*'");
	AddIntDivide();
	AddAssignOp(IntType, "operator'+='");
	AddAssignOp(IntType, "operator'-='");
	AddAssignOp(IntType, "operator'*='");
	AddUnaryOp(IntType, "Abs");
	const int32 IntBitAnd = AddBinaryOp(IntType, "BitAnd");
	const int32 IntBitOr = AddBinaryOp(IntType, "BitOr");
	const int32 IntBitXor = AddBinaryOp(IntType, "BitXor");
	const int32 IntBitNot = AddUnaryOp(IntType, "BitNot");
	const int32 IntBitShiftLeft = AddBinaryOp(IntType, "BitShiftLeft", true);
	const int32 IntBitShiftRight = AddBinaryOp(IntType, "BitShiftRight", true);

	const int64 BitwiseAvailableVersion = 4200;
	AddAvailableAttribute(IntBitAnd, BitwiseAvailableVersion);
	AddAvailableAttribute(IntBitOr, BitwiseAvailableVersion);
	AddAvailableAttribute(IntBitXor, BitwiseAvailableVersion);
	AddAvailableAttribute(IntBitNot, BitwiseAvailableVersion);

	const int64 BitShiftAvailableVersion = 4400;
	AddAvailableAttribute(IntBitShiftLeft, BitShiftAvailableVersion);
	AddAvailableAttribute(IntBitShiftRight, BitShiftAvailableVersion);

	AddBinaryOp(IntType, "operator'>'", true);
	AddBinaryOp(IntType, "operator'>='", true);
	AddBinaryOp(IntType, "operator'<'", true);
	AddBinaryOp(IntType, "operator'<='", true);

	const int32 MakeRationalFromInt = CreateIntrinsicFunction("MakeRationalFromInt", {{"Value", IntType}}, RationalType, ConvergesEffectSet);
	SetAccessLevel(MakeRationalFromInt, EAccessLevel::EpicInternal);
	AddRationalOp("Ceil");
	AddRationalOp("Floor");

	AddUnaryOp(FloatType, "prefix'-'");
	AddBinaryOp(FloatType, "operator'+'");
	AddBinaryOp(FloatType, "operator'-'");
	AddBinaryOp(FloatType, "operator'*'");
	AddBinaryOp(FloatType, "operator'/'");
	AddAssignOp(FloatType, "operator'+='");
	AddAssignOp(FloatType, "operator'-='");
	AddAssignOp(FloatType, "operator'*='");
	AddAssignOp(FloatType, "operator'/='");
	AddUnaryOp(FloatType, "Abs");

	AddAsymmetricBinaryOp(IntType, FloatType, FloatType, "operator'*'");
	AddAsymmetricBinaryOp(FloatType, IntType, FloatType, "operator'*'");

	AddBinaryOp(FloatType, "operator'>'", true);
	AddBinaryOp(FloatType, "operator'>='", true);
	AddBinaryOp(FloatType, "operator'<'", true);
	AddBinaryOp(FloatType, "operator'<='", true);

	// (X:float).ToBits()<converges>:int and (Bits:int).BitsToFloat()<converges><decides>:float
	// An extension method's parameters are its receiver and the call's argument tuple, here empty.
	{
		const int32 FloatToBits = CreateIntrinsicFunction("operator'.ToBits'", {{"X", FloatType}, {"Args", EmptyTupleType}}, IntType, ConvergesEffectSet);
		SetExtensionFieldAccessorKind(FloatToBits, EExtensionFieldAccessorKind::ExtensionMethod);
		const int32 IntBitsToFloat = CreateIntrinsicFunction("operator'.BitsToFloat'", {{"Bits", IntType}, {"Args", EmptyTupleType}}, FloatType, ConvergesDecidesEffectSet);
		SetExtensionFieldAccessorKind(IntBitsToFloat, EExtensionFieldAccessorKind::ExtensionMethod);

		const int64 FloatBitsAvailableVersion = 4400;
		AddAvailableAttribute(FloatToBits, FloatBitsAvailableVersion);
		AddAvailableAttribute(IntBitsToFloat, FloatBitsAvailableVersion);
	}

	AddUnaryOp(LogicType, "operator'?'", true);

	// Array generics

	{
		const int32 ArrayAddOp = AddFunction("operator'+'");
		const TQueryHandle<FTypeVariableType> ElementType = CreateTypeVariable(ArrayAddOp, "t", TypeType, TypeType);
		const TQueryHandle<FType> ArrayType = GetOrCreateArrayType(ElementType);
		const TQueryHandle<FFunctionType> FunctionType = GetOrCreateFunctionType(
			GetOrCreateTupleType({ArrayType, ArrayType}),
			ArrayType,
			ConvergesEffectSet,
			/*bClosed*/ false,
			{ElementType},
			true);
		SetSignature(ArrayAddOp, FunctionType, {
			CreateDataDefinition(ArrayAddOp, "Lhs", ArrayType),
			CreateDataDefinition(ArrayAddOp, "Rhs", ArrayType)});
		SetAccessLevel(ArrayAddOp, EAccessLevel::Public);
		AddAttributeClass(ArrayAddOp, IntrinsicClass);
	}

	{
		const int32 ArrayAddAssignOp = AddFunction("operator'+='");
		const TQueryHandle<FTypeVariableType> ElementType = CreateTypeVariable(ArrayAddAssignOp, "t", TypeType, TypeType);
		const TQueryHandle<FType> ArrayType = GetOrCreateArrayType(ElementType);
		const TQueryHandle<FType> ArrayReferenceType = GetOrCreateReferenceType(ArrayType, ArrayType);
		const TQueryHandle<FFunctionType> FunctionType = GetOrCreateFunctionType(
			GetOrCreateTupleType({ArrayReferenceType, ArrayType}),
			ArrayType,
			TransactsPredictsEffectSet,
			/*bClosed*/ false,
			{ElementType},
			true);
		SetSignature(ArrayAddAssignOp, FunctionType, {
			CreateDataDefinition(ArrayAddAssignOp, "Lhs", ArrayReferenceType),
			CreateDataDefinition(ArrayAddAssignOp, "Rhs", ArrayType)});
		SetAccessLevel(ArrayAddAssignOp, EAccessLevel::Public);
		AddAttributeClass(ArrayAddAssignOp, IntrinsicClass);
	}

	{
		const int32 ArrayLength = CreateIntrinsicFunction("operator'array.Length'", {}, IntType, ConvergesEffectSet);
		SetExtensionFieldAccessorKind(ArrayLength, EExtensionFieldAccessorKind::ExtensionDataMember);
	}

	{
		const int32 ArrayCallOp = AddFunction("operator'()'");
		const TQueryHandle<FTypeVariableType> ElementType = CreateTypeVariable(ArrayCallOp, "t", TypeType, TypeType);
		const TQueryHandle<FType> ArrayType = GetOrCreateArrayType(ElementType);
		const TQueryHandle<FFunctionType> FunctionType = GetOrCreateFunctionType(
			GetOrCreateTupleType({ArrayType, IntType}),
			ElementType,
			ConvergesDecidesEffectSet,
			/*bClosed*/ false,
			{ElementType},
			true);
		SetSignature(ArrayCallOp, FunctionType, {
			CreateDataDefinition(ArrayCallOp, "Array", ArrayType),
			CreateDataDefinition(ArrayCallOp, "Index", IntType)});
		SetAccessLevel(ArrayCallOp, EAccessLevel::Public);
		AddAttributeClass(ArrayCallOp, IntrinsicClass);
	}

	int32 ArrayRefCallOp0 = INDEX_NONE;
	{
		// tuple(ref([]t, []u), int) -> ref(t, u)
		ArrayRefCallOp0 = AddFunction("operator'()'");
		const TQueryHandle<FTypeVariableType> ElementNegativeType = CreateTypeVariable(ArrayRefCallOp0, "t", TypeType, TypeType);
		const TQueryHandle<FTypeVariableType> ElementPositiveType = CreateTypeVariable(ArrayRefCallOp0, "u", TypeType, TypeType);
		const TQueryHandle<FType> ArrayNegativeType = GetOrCreateArrayType(ElementNegativeType);
		const TQueryHandle<FType> ArrayPositiveType = GetOrCreateArrayType(ElementPositiveType);
		const TQueryHandle<FType> ArrayReferenceType = GetOrCreateReferenceType(ArrayNegativeType, ArrayPositiveType);
		const TQueryHandle<FFunctionType> FunctionType = GetOrCreateFunctionType(
			GetOrCreateTupleType({ArrayReferenceType, IntType}),
			GetOrCreateReferenceType(ElementNegativeType, ElementPositiveType),
			ConvergesReadsDecidesPredictsEffectSet,
			/*bClosed*/ false,
			{ElementNegativeType, ElementPositiveType},
			true);
		SetSignature(ArrayRefCallOp0, FunctionType, {
			CreateDataDefinition(ArrayRefCallOp0, "Array", ArrayReferenceType),
			CreateDataDefinition(ArrayRefCallOp0, "Index", IntType)});
		SetAccessLevel(ArrayRefCallOp0, EAccessLevel::Public);
		AddAttributeClass(ArrayRefCallOp0, IntrinsicClass);
	}

	// Only with the Verse VM there (WITH_VERSE_VM)
	{
		// tuple(ref(false, []u), int) -> ref(false, u)
		const int32 ArrayRefCallOp1 = AddFunction("operator'()'");
		const TQueryHandle<FTypeVariableType> ElementPositiveType = CreateTypeVariable(ArrayRefCallOp1, "u", TypeType, TypeType);
		const TQueryHandle<FType> ArrayPositiveType = GetOrCreateArrayType(ElementPositiveType);
		const TQueryHandle<FType> ArrayReferenceType = GetOrCreateReferenceType(FalseType, ArrayPositiveType);
		const TQueryHandle<FFunctionType> FunctionType = GetOrCreateFunctionType(
			GetOrCreateTupleType({ArrayReferenceType, IntType}),
			GetOrCreateReferenceType(FalseType, ElementPositiveType),
			ConvergesReadsDecidesPredictsEffectSet,
			/*bClosed*/ false,
			{ElementPositiveType},
			true);
		SetSignature(ArrayRefCallOp1, FunctionType, {
			CreateDataDefinition(ArrayRefCallOp1, "Array", ArrayReferenceType),
			CreateDataDefinition(ArrayRefCallOp1, "Index", IntType)});
		SetAccessLevel(ArrayRefCallOp1, EAccessLevel::Public);
		AddAttributeClass(ArrayRefCallOp1, IntrinsicClass);
		Functions[ArrayRefCallOp1].Definition.LowerIdenticalFunctions.Add(Functions[ArrayRefCallOp0].Handle);
	}

	// Map generics

	int32 MapRefCallOp = INDEX_NONE;
	{
		// tuple(ref([t]u, [t]v), t) -> ref(u, v)
		MapRefCallOp = AddFunction("operator'()'");
		const TQueryHandle<FTypeVariableType> KeyType = CreateTypeVariable(MapRefCallOp, "t", ComparableSubtypeType, ComparableSubtypeType);
		const TQueryHandle<FTypeVariableType> ValueNegativeType = CreateTypeVariable(MapRefCallOp, "u", TypeType, TypeType);
		const TQueryHandle<FTypeVariableType> ValuePositiveType = CreateTypeVariable(MapRefCallOp, "v", TypeType, TypeType);
		const TQueryHandle<FType> MapNegativeType = GetOrCreateMapType(KeyType, ValueNegativeType);
		const TQueryHandle<FType> MapPositiveType = GetOrCreateMapType(KeyType, ValuePositiveType);
		const TQueryHandle<FType> MapReferenceType = GetOrCreateReferenceType(MapNegativeType, MapPositiveType);
		const TQueryHandle<FFunctionType> FunctionType = GetOrCreateFunctionType(
			GetOrCreateTupleType({MapReferenceType, KeyType}),
			GetOrCreateReferenceType(ValueNegativeType, ValuePositiveType),
			ConvergesReadsDecidesPredictsEffectSet,
			/*bClosed*/ false,
			{KeyType, ValueNegativeType, ValuePositiveType},
			true);
		SetSignature(MapRefCallOp, FunctionType, {
			CreateDataDefinition(MapRefCallOp, "Map", MapReferenceType),
			CreateDataDefinition(MapRefCallOp, "Key", KeyType)});
		SetAccessLevel(MapRefCallOp, EAccessLevel::Public);
		AddAttributeClass(MapRefCallOp, IntrinsicClass);
	}

	{
		// tuple(ref([t]u, [t]v), t) -> void
		const int32 MapRemoveKey = AddFunction("RemoveKey");
		const TQueryHandle<FTypeVariableType> KeyType = CreateTypeVariable(MapRemoveKey, "t", ComparableSubtypeType, ComparableSubtypeType);
		const TQueryHandle<FTypeVariableType> ValueNegativeType = CreateTypeVariable(MapRemoveKey, "u", TypeType, TypeType);
		const TQueryHandle<FTypeVariableType> ValuePositiveType = CreateTypeVariable(MapRemoveKey, "v", TypeType, TypeType);
		const TQueryHandle<FType> MapNegativeType = GetOrCreateMapType(KeyType, ValueNegativeType);
		const TQueryHandle<FType> MapPositiveType = GetOrCreateMapType(KeyType, ValuePositiveType);
		const TQueryHandle<FType> MapReferenceType = GetOrCreateReferenceType(MapNegativeType, MapPositiveType);
		const TQueryHandle<FFunctionType> FunctionType = GetOrCreateFunctionType(
			GetOrCreateTupleType({MapReferenceType, KeyType}),
			VoidType,
			TransactsPredictsEffectSet,
			/*bClosed*/ false,
			{KeyType, ValueNegativeType, ValuePositiveType},
			true);
		SetSignature(MapRemoveKey, FunctionType, {
			CreateDataDefinition(MapRemoveKey, "Map", MapReferenceType),
			CreateDataDefinition(MapRemoveKey, "Key", KeyType)});
		SetAccessLevel(MapRemoveKey, EAccessLevel::EpicInternal);
		AddAttributeClass(MapRemoveKey, IntrinsicClass);
	}

	{
		const int32 MapLength = CreateIntrinsicFunction("operator'map.Length'", {}, IntType, ConvergesEffectSet);
		SetExtensionFieldAccessorKind(MapLength, EExtensionFieldAccessorKind::ExtensionDataMember);
	}

	{
		const int32 MapConcatenateMaps = AddFunction("ConcatenateMaps");
		const TQueryHandle<FTypeVariableType> KeyType = CreateTypeVariable(MapConcatenateMaps, "t", ComparableSubtypeType, ComparableSubtypeType);
		const TQueryHandle<FTypeVariableType> ValueType = CreateTypeVariable(MapConcatenateMaps, "u", TypeType, TypeType);
		const TQueryHandle<FType> MapType = GetOrCreateMapType(KeyType, ValueType);
		const TQueryHandle<FFunctionType> FunctionType = GetOrCreateFunctionType(
			GetOrCreateTupleType({MapType, MapType}),
			MapType,
			ConvergesEffectSet,
			/*bClosed*/ false,
			{KeyType, ValueType},
			true);
		SetSignature(MapConcatenateMaps, FunctionType, {
			CreateDataDefinition(MapConcatenateMaps, "Lhs", MapType),
			CreateDataDefinition(MapConcatenateMaps, "Rhs", MapType)});
		SetAccessLevel(MapConcatenateMaps, EAccessLevel::Public);
		AddAttributeClass(MapConcatenateMaps, IntrinsicClass);
	}

	// Weak map generics

	{
		const int32 WeakMapCallOp = AddFunction("operator'()'");
		const TQueryHandle<FTypeVariableType> KeyType = CreateTypeVariable(WeakMapCallOp, "t", ComparableSubtypeType, ComparableSubtypeType);
		const TQueryHandle<FTypeVariableType> ValueType = CreateTypeVariable(WeakMapCallOp, "u", TypeType, TypeType);
		const TQueryHandle<FType> MapType = GetOrCreateWeakMapType(KeyType, ValueType);
		const TQueryHandle<FFunctionType> FunctionType = GetOrCreateFunctionType(
			GetOrCreateTupleType({MapType, KeyType}),
			ValueType,
			ConvergesDecidesEffectSet,
			/*bClosed*/ false,
			{KeyType, ValueType},
			true);
		SetSignature(WeakMapCallOp, FunctionType, {
			CreateDataDefinition(WeakMapCallOp, "Map", MapType),
			CreateDataDefinition(WeakMapCallOp, "Key", KeyType)});
		SetAccessLevel(WeakMapCallOp, EAccessLevel::Public);
		AddAttributeClass(WeakMapCallOp, IntrinsicClass);
	}

	int32 WeakMapRefCallOp0 = INDEX_NONE;
	{
		// tuple(ref(weak_map(t, u), weak_map(t, v)), t) -> ref(u, v)
		WeakMapRefCallOp0 = AddFunction("operator'()'");
		const TQueryHandle<FTypeVariableType> KeyType = CreateTypeVariable(WeakMapRefCallOp0, "t", ComparableSubtypeType, ComparableSubtypeType);
		const TQueryHandle<FTypeVariableType> ValueNegativeType = CreateTypeVariable(WeakMapRefCallOp0, "u", TypeType, TypeType);
		const TQueryHandle<FTypeVariableType> ValuePositiveType = CreateTypeVariable(WeakMapRefCallOp0, "v", TypeType, TypeType);
		const TQueryHandle<FType> WeakMapNegativeType = GetOrCreateWeakMapType(KeyType, ValueNegativeType);
		const TQueryHandle<FType> WeakMapPositiveType = GetOrCreateWeakMapType(KeyType, ValuePositiveType);
		const TQueryHandle<FType> WeakMapReferenceType = GetOrCreateReferenceType(WeakMapNegativeType, WeakMapPositiveType);
		const TQueryHandle<FFunctionType> FunctionType = GetOrCreateFunctionType(
			GetOrCreateTupleType({WeakMapReferenceType, KeyType}),
			GetOrCreateReferenceType(ValueNegativeType, ValuePositiveType),
			ConvergesReadsDecidesPredictsEffectSet,
			/*bClosed*/ false,
			{KeyType, ValueNegativeType, ValuePositiveType},
			true);
		SetSignature(WeakMapRefCallOp0, FunctionType, {
			CreateDataDefinition(WeakMapRefCallOp0, "Map", WeakMapReferenceType),
			CreateDataDefinition(WeakMapRefCallOp0, "Key", KeyType)});
		SetAccessLevel(WeakMapRefCallOp0, EAccessLevel::Public);
		AddAttributeClass(WeakMapRefCallOp0, IntrinsicClass);
	}

	{
		// tuple(ref(weak_map(t, u), weak_map(t, v)), t) -> void
		const int32 WeakMapRemoveKey = AddFunction("RemoveWeakMapKey");
		const TQueryHandle<FTypeVariableType> KeyType = CreateTypeVariable(WeakMapRemoveKey, "t", ComparableSubtypeType, ComparableSubtypeType);
		const TQueryHandle<FTypeVariableType> ValueNegativeType = CreateTypeVariable(WeakMapRemoveKey, "u", TypeType, TypeType);
		const TQueryHandle<FTypeVariableType> ValuePositiveType = CreateTypeVariable(WeakMapRemoveKey, "v", TypeType, TypeType);
		const TQueryHandle<FType> WeakMapNegativeType = GetOrCreateWeakMapType(KeyType, ValueNegativeType);
		const TQueryHandle<FType> WeakMapPositiveType = GetOrCreateWeakMapType(KeyType, ValuePositiveType);
		const TQueryHandle<FType> WeakMapReferenceType = GetOrCreateReferenceType(WeakMapNegativeType, WeakMapPositiveType);
		const TQueryHandle<FFunctionType> FunctionType = GetOrCreateFunctionType(
			GetOrCreateTupleType({WeakMapReferenceType, KeyType}),
			VoidType,
			TransactsPredictsEffectSet,
			/*bClosed*/ false,
			{KeyType, ValueNegativeType, ValuePositiveType},
			true);
		SetSignature(WeakMapRemoveKey, FunctionType, {
			CreateDataDefinition(WeakMapRemoveKey, "Map", WeakMapReferenceType),
			CreateDataDefinition(WeakMapRemoveKey, "Key", KeyType)});
		SetAccessLevel(WeakMapRemoveKey, EAccessLevel::EpicInternal);
		AddAttributeClass(WeakMapRemoveKey, IntrinsicClass);
	}

	// Only with the Verse VM there (WITH_VERSE_VM)
	{
		// tuple(ref(false, weak_map(comparable, v)), comparable) -> ref(false, v)
		const int32 WeakMapRefCallOp1 = AddFunction("operator'()'");
		const TQueryHandle<FTypeVariableType> ValuePositiveType = CreateTypeVariable(WeakMapRefCallOp1, "v", TypeType, TypeType);
		const TQueryHandle<FType> WeakMapPositiveType = GetOrCreateWeakMapType(ComparableType, ValuePositiveType);
		const TQueryHandle<FType> WeakMapReferenceType = GetOrCreateReferenceType(FalseType, WeakMapPositiveType);
		const TQueryHandle<FFunctionType> FunctionType = GetOrCreateFunctionType(
			GetOrCreateTupleType({WeakMapReferenceType, ComparableType}),
			GetOrCreateReferenceType(FalseType, ValuePositiveType),
			ConvergesReadsDecidesPredictsEffectSet,
			/*bClosed*/ false,
			{ValuePositiveType},
			true);
		SetSignature(WeakMapRefCallOp1, FunctionType, {
			CreateDataDefinition(WeakMapRefCallOp1, "Map", WeakMapReferenceType),
			CreateDataDefinition(WeakMapRefCallOp1, "Key", ComparableType)});
		SetAccessLevel(WeakMapRefCallOp1, EAccessLevel::Public);
		AddAttributeClass(WeakMapRefCallOp1, IntrinsicClass);
		Functions[WeakMapRefCallOp1].Definition.LowerIdenticalFunctions.Add(Functions[MapRefCallOp].Handle);
		Functions[WeakMapRefCallOp1].Definition.LowerIdenticalFunctions.Add(Functions[WeakMapRefCallOp0].Handle);
	}

	{
		// weak_map(t:subtype(comparable), u:type) := intrinsic{}
		const int32 WeakMapOp = AddFunction("weak_map");
		const FExplicitTypeParam Key = CreateExplicitTypeParam(WeakMapOp, "KeyType", "t", "u", ComparableSubtypeType, Verse::ETypeConstraintFlags::None);
		const FExplicitTypeParam Value = CreateExplicitTypeParam(WeakMapOp, "ValueType", "v", "w", TypeType, Verse::ETypeConstraintFlags::None);
		const TQueryHandle<FType> MapType = GetOrCreateWeakMapType(Key.TypeVariable, Value.TypeVariable);
		const TQueryHandle<FType> NegativeMapType = MapType;
		const TQueryHandle<FFunctionType> FunctionType = GetOrCreateFunctionType(
			GetOrCreateTupleType({Key.Type, Value.Type}),
			GetOrCreateTypeType(NegativeMapType, MapType),
			ConvergesEffectSet,
			/*bClosed*/ false,
			{Key.TypeVariable, Key.NegativeTypeVariable, Value.TypeVariable, Value.NegativeTypeVariable},
			true);
		SetSignature(WeakMapOp, FunctionType, {Key.DataDefinition, Value.DataDefinition});
		SetAccessLevel(WeakMapOp, EAccessLevel::Public);
		AddAttributeClass(WeakMapOp, IntrinsicClass);
	}

	// Option generics

	{
		const int32 OptionQueryOp = AddFunction("operator'?'");
		const TQueryHandle<FTypeVariableType> ValueType = CreateTypeVariable(OptionQueryOp, "t", TypeType, TypeType);
		const TQueryHandle<FType> OptionType = GetOrCreateOptionType(ValueType);
		const TQueryHandle<FFunctionType> FunctionType = GetOrCreateFunctionType(
			OptionType,
			ValueType,
			ConvergesDecidesEffectSet,
			/*bClosed*/ false,
			{ValueType},
			true);
		SetSignature(OptionQueryOp, FunctionType, {CreateDataDefinition(OptionQueryOp, "Value", OptionType)});
		SetAccessLevel(OptionQueryOp, EAccessLevel::Public);
		AddAttributeClass(OptionQueryOp, IntrinsicClass);
	}

	{
		const TQueryHandle<FType> PersistableSubtypeType = GetOrCreateTypeType(FalseType, PersistableType);
		const int32 FitsInPlayerMap = AddFunction("FitsInPlayerMap");
		const TQueryHandle<FTypeVariableType> ValType = CreateTypeVariable(FitsInPlayerMap, "t", PersistableSubtypeType, PersistableSubtypeType);
		const TQueryHandle<FFunctionType> FunctionType = GetOrCreateFunctionType(
			ValType,
			ValType,
			ConvergesReadsDecidesEffectSet,
			/*bClosed*/ false,
			{ValType},
			true);
		SetSignature(FitsInPlayerMap, FunctionType, {CreateDataDefinition(FitsInPlayerMap, "Value", ValType)});
		SetAccessLevel(FitsInPlayerMap, EAccessLevel::Public);
		AddAttributeClass(FitsInPlayerMap, IntrinsicClass);
	}

	// The extension methods that convert a character
	{
		const int32 ToCodeUnitFromChar = CreateIntrinsicFunction("operator'.ToCodeUnit'", {{"Byte", Char8Type}, {"Args", EmptyTupleType}}, IntType, ConvergesEffectSet);
		const int32 ToCodePointFromChar32 = CreateIntrinsicFunction("operator'.ToCodePoint'", {{"Character", Char32Type}, {"Args", EmptyTupleType}}, IntType, ConvergesEffectSet);
		const int32 ToAsciiChar32FromChar = CreateIntrinsicFunction("operator'.ToAsciiChar32'", {{"Byte", Char8Type}, {"Args", EmptyTupleType}}, Char32Type, ConvergesDecidesEffectSet);
		const int32 ToCharsFromChar32 = CreateIntrinsicFunction("operator'.ToChars'", {{"Character", Char32Type}, {"Args", EmptyTupleType}}, GetOrCreateArrayType(Char8Type), ConvergesEffectSet);
		const int32 ToCharFromInt = CreateIntrinsicFunction("operator'.ToChar'", {{"Value", IntType}, {"Args", EmptyTupleType}}, Char8Type, ConvergesDecidesEffectSet);
		const int32 ToChar32FromInt = CreateIntrinsicFunction("operator'.ToChar32'", {{"CodePoint", IntType}, {"Args", EmptyTupleType}}, Char32Type, ConvergesDecidesEffectSet);

		const int64 CharConversionAvailableVersion = 4500;
		for (const int32 Conversion : {ToCodeUnitFromChar, ToCodePointFromChar32, ToAsciiChar32FromChar, ToCharsFromChar32, ToCharFromInt, ToChar32FromInt})
		{
			SetExtensionFieldAccessorKind(Conversion, EExtensionFieldAccessorKind::ExtensionMethod);
			AddAvailableAttribute(Conversion, CharConversionAvailableVersion);
		}
	}

	// getter/setter and remover (for use in attributes)
	{
		const auto GetClassType = [&Context, &GetHandle, &VersePath](const char* Name) -> TQueryHandle<FType>
		{
			FTypeDefinition Class;
			Class.BuiltIn = GetHandle(VersePath, Name);
			return Context.Execute(ClassTypeQuery, MoveTemp(Class), false, FTypeVariableSubstitutionList());
		};

		const int32 Getter = CreateFunction("getter", {{"_", AnyType}}, GetClassType("getter_attribute"), ComputesEffectSet);
		SetAccessLevel(Getter, EAccessLevel::EpicInternal);

		const int32 Setter = CreateFunction("setter", {{"_", AnyType}}, GetClassType("setter_attribute"), ComputesEffectSet);
		SetAccessLevel(Setter, EAccessLevel::EpicInternal);

		const int32 Remover = CreateFunction("remover", {{"_", AnyType}}, GetClassType("remover_attribute"), ComputesEffectSet);
		SetAccessLevel(Remover, EAccessLevel::EpicInternal);
	}

	{
		// UnsafeCast(X:any, t:type):t = intrinsic{}
		const int32 UnsafeCast = AddFunction("UnsafeCast");
		const FExplicitTypeParam Explicit = CreateExplicitTypeParam(UnsafeCast, "T", "t", "u", TypeType, Verse::ETypeConstraintFlags::None);
		const TQueryHandle<FFunctionType> FunctionType = GetOrCreateFunctionType(
			GetOrCreateTupleType({AnyType, Explicit.Type}),
			Explicit.TypeVariable,
			ConvergesEffectSet,
			/*bClosed*/ false,
			{Explicit.TypeVariable, Explicit.NegativeTypeVariable});
		SetSignature(UnsafeCast, FunctionType, {
			CreateDataDefinition(UnsafeCast, "Value", AnyType),
			Explicit.DataDefinition});
		SetAccessLevel(UnsafeCast, EAccessLevel::EpicInternal);
		AddAttributeClass(UnsafeCast, IntrinsicClass);
	}

	{
		// InitializerSelf(t:type):t = intrinsic{}
		const int32 InitializerSelf = AddFunction("InitializerSelf");
		const FExplicitTypeParam Explicit = CreateExplicitTypeParam(InitializerSelf, "T", "t", "u", TypeType, Verse::ETypeConstraintFlags::None);
		const TQueryHandle<FFunctionType> FunctionType = GetOrCreateFunctionType(
			Explicit.Type,
			Explicit.TypeVariable,
			ConvergesEffectSet,
			/*bClosed*/ false,
			{Explicit.TypeVariable, Explicit.NegativeTypeVariable});
		SetSignature(InitializerSelf, FunctionType, {Explicit.DataDefinition});
		SetAccessLevel(InitializerSelf, EAccessLevel::EpicInternal);
		AddAttributeClass(InitializerSelf, IntrinsicClass);
	}

	// The name of each function has all of the name
	for (const FMadeFunction& Function : Functions)
	{
		FBuiltInDefinition* NameDefinition = Definitions.FindByPredicate([&Function](const FBuiltInDefinition& Listed) { return Listed.ModulePath == Function.Key.ModulePath && Listed.Name == Function.Key.Name; });
		if (NameDefinition == nullptr)
		{
			NameDefinition = &Add(Function.Key.ModulePath, Function.Key.Name.AsCString(), EDefinitionKind::Function, 0);
		}
		++NameDefinition->NumDefinitions;
		NameDefinition->Functions.Add(Function.Handle);
	}
	for (FMadeFunction& Function : Functions)
	{
		Function.Definition.NumDefinitions = Definitions.FindByPredicate([&Function](const FBuiltInDefinition& Listed) { return Listed.ModulePath == Function.Key.ModulePath && Listed.Name == Function.Key.Name; })->NumDefinitions;
		Function.Handle.Finalize(MoveTemp(Function.Definition));
	}

	Definitions.Sort([](const FBuiltInDefinition& A, const FBuiltInDefinition& B)
	{
		return A.ModulePath != B.ModulePath ? A.ModulePath < B.ModulePath : A.Name < B.Name;
	});

	// A definition's handle is keyed by its module and name
	for (int32 Index = 1; Index < Definitions.Num(); ++Index)
	{
		const FBuiltInDefinition& Previous = Definitions[Index - 1];
		const FBuiltInDefinition& Definition = Definitions[Index];
		checkf(Previous.ModulePath != Definition.ModulePath || Previous.Name != Definition.Name, TEXT("The built-in table has %hs twice"), GetQualifiedName(Definition).AsCString());
	}

	// The definition a lookup finds, which says which built-in definition it is
	const auto MakeLookupDefinition = [&Context](const FOffsetString& ModulePath, const FOffsetString& Name, bool bFunction, int32 Index, const TQueryHandle<FBuiltInDefinition>& BuiltIn) -> TQueryHandle<FDefinition>
	{
		const TOutputHandle<FDefinition> Handle = Context.CreateHandle<FDefinition>(EBuiltInHandle::LookupDefinition, ModulePath, Name, bFunction, Index);
		FDefinition Definition;
		Definition.BuiltIn = BuiltIn;
		Handle.Finalize(MoveTemp(Definition));
		return Handle;
	};

	for (FBuiltInDefinition& Definition : Definitions)
	{
		FBuiltInEntry& Entry = Table.Entries.AddDefaulted_GetRef();
		Entry.ModulePath = Definition.ModulePath;
		Entry.Name = Definition.Name;

		const TOutputHandle<FBuiltInDefinition> Handle = GetHandle(Definition.ModulePath, Definition.Name);
		if (Definition.Kind == EDefinitionKind::Function)
		{
			// The name is no definition of the legacy compiler: each function of it is one
			for (int32 Index = 0; Index < Definition.Functions.Num(); ++Index)
			{
				Entry.LookupDefinitions.Add(MakeLookupDefinition(Definition.ModulePath, Definition.Name, true, Index, Definition.Functions[Index]));
			}
		}
		else
		{
			Entry.LookupDefinitions.Add(MakeLookupDefinition(Definition.ModulePath, Definition.Name, false, 0, Handle));
		}
		Handle.Finalize(MoveTemp(Definition));
		Entry.Definition = Handle;
	}
	checkf(MadeHandles.Num() == Table.Entries.Num(), TEXT("The built-in table made a handle for a definition it does not have"));

	const auto FindDefinition = [&Table](const uLang::CUTF8String& ModulePath, const char* Name)
	{
		const FBuiltInEntry* Entry = Table.Entries.FindByPredicate([&ModulePath, Name](const FBuiltInEntry& Listed) { return Listed.ModulePath == ModulePath && Listed.Name == Name; });
		checkf(Entry, TEXT("The built-in table has no %hs"), Name);
		return Entry->Definition;
	};
	Table.PublicClass = FindDefinition(VersePath, "public");
	Table.ProtectedClass = FindDefinition(VersePath, "protected");
	Table.PrivateClass = FindDefinition(VersePath, "private");
	Table.InternalClass = FindDefinition(VersePath, "internal");
	Table.ScopedClass = FindDefinition(VersePath, "scoped");
	Table.EpicInternalClass = FindDefinition(VersePath, "epic_internal");
	Table.AvailableClass = FindDefinition(NativePath, "available");
	Table.ExposeToWebDataSyncServiceReadsClass = FindDefinition(VersePath, "expose_to_web_data_sync_service_reads");
	Table.ExposeToWebDataSyncServiceWritesClass = FindDefinition(VersePath, "expose_to_web_data_sync_service_writes");
	Table.AbstractClass = FindDefinition(VersePath, "abstract");
	Table.ClosedClass = FindDefinition(VersePath, "closed");
	Table.ConcreteClass = FindDefinition(VersePath, "concrete");
	Table.ConstructorClass = FindDefinition(VersePath, "constructor");
	Table.FinalClass = FindDefinition(VersePath, "final");
	Table.NativeClass = FindDefinition(VersePath, "native");
	Table.OpenClass = FindDefinition(VersePath, "open");
	Table.PersistableClass = FindDefinition(VersePath, "persistable");
	Table.PredictsCompatibleClass = FindDefinition(VersePath, "predicts_compatible");
	Table.UniqueClass = FindDefinition(VersePath, "unique");
	Table.OverrideClass = FindDefinition(VersePath, "override");
	Table.DeprecatedClass = FindDefinition(VersePath, "deprecated");
	Table.ExperimentalClass = FindDefinition(VersePath, "experimental");
	Table.AttributeClasses.AttributeClass = FindDefinition(VersePath, "attribute");
	Table.AttributeClasses.GetterClass = FindDefinition(VersePath, "getter_attribute");
	Table.AttributeClasses.SetterClass = FindDefinition(VersePath, "setter_attribute");
	Table.AttributeClasses.RemoverClass = FindDefinition(VersePath, "remover_attribute");
	Table.AttributeClasses.PredictsExternClass = FindDefinition(VersePath, "predicts_extern");
	Table.AttributeClasses.IntrinsicClass = FindDefinition(VersePath, "intrinsic");
	Table.AttributeClasses.NativeCallClass = FindDefinition(VersePath, "native_callable");
	Table.AttributeClasses.VariesClassDeprecated = FindDefinition(VersePath, "varies");
	Table.AttributeClasses.FinalSuperClass = FindDefinition(VersePath, "final_super");
	Table.AttributeClasses.FinalSuperBaseClass = FindDefinition(VersePath, "final_super_base");
	Table.AttributeClasses.CastableClass = FindDefinition(VersePath, "castable");
	Table.AttributeClasses.PersistentClass = FindDefinition(VersePath, "persistent");
	Table.AttributeClasses.ModuleScopedVarWeakMapKeyClass = FindDefinition(VersePath, "module_scoped_var_weak_map_key");
	FBuiltInAttributeScopes& Scopes = Table.AttributeClasses.Scopes;
	Scopes.Name = FindDefinition(VersePath, "attribscope_name");
	Scopes.Attribute = FindDefinition(VersePath, "attribscope_attribute");
	Scopes.Specifier = FindDefinition(VersePath, "attribscope_specifier");
	Scopes.Module = FindDefinition(VersePath, "attribscope_module");
	Scopes.Class = FindDefinition(VersePath, "attribscope_class");
	Scopes.Struct = FindDefinition(VersePath, "attribscope_struct");
	Scopes.Data = FindDefinition(VersePath, "attribscope_data");
	Scopes.Function = FindDefinition(VersePath, "attribscope_function");
	Scopes.Enum = FindDefinition(VersePath, "attribscope_enum");
	Scopes.Union = FindDefinition(VersePath, "attribscope_union");
	Scopes.Enumerator = FindDefinition(VersePath, "attribscope_enumerator");
	Scopes.AttributeClass = FindDefinition(VersePath, "attribscope_attribclass");
	Scopes.Interface = FindDefinition(VersePath, "attribscope_interface");
	Scopes.Identifier = FindDefinition(VersePath, "attribscope_identifier");
	Scopes.Expression = FindDefinition(VersePath, "attribscope_expression");
	Scopes.ClassMacro = FindDefinition(VersePath, "attribscope_classmacro");
	Scopes.StructMacro = FindDefinition(VersePath, "attribscope_structmacro");
	Scopes.InterfaceMacro = FindDefinition(VersePath, "attribscope_interfacemacro");
	Scopes.EnumMacro = FindDefinition(VersePath, "attribscope_enummacro");
	Scopes.Var = FindDefinition(VersePath, "attribscope_var");
	Scopes.Effect = FindDefinition(VersePath, "attribscope_effect");
	Scopes.TypeDefinition = FindDefinition(VersePath, "attribscope_typedefinition");
	Scopes.ScopedDefinition = FindDefinition(VersePath, "attribscope_scopeddefinition");
	Scopes.SuperType = FindDefinition(VersePath, "attribscope_supertype");
	Table.LocalizesClass = FindDefinition(VersePath, "localizes");
	Table.TrueAlias = FindDefinition(VersePath, "true");
	Table.FalseAlias = FindDefinition(VersePath, "false");
	Table.StringAliasType = StringAliasType;

	OutHandle.Finalize(MoveTemp(Table));
}

TQueryHandle<FDefinition> FindLookupDefinition(const FBuiltInTable& Table, const TQueryHandle<FBuiltInDefinition>& Class)
{
	const FBuiltInEntry* Entry = Table.Entries.FindByPredicate([&Class](const FBuiltInEntry& Listed) { return Listed.Definition == Class; });
	checkf(Entry != nullptr && Entry->LookupDefinitions.Num() == 1, TEXT("The built-in table has no such class"));
	return Entry->LookupDefinitions[0];
}

TQueryHandle<FDefinition> FindMemberClass(const FBuiltInTable& Table, const FBuiltInDefinition& Member)
{
	if (Member.Kind != EDefinitionKind::Data)
	{
		return TQueryHandle<FDefinition>();
	}
	for (const FBuiltInEntry& Entry : Table.Entries)
	{
		const FBuiltInDefinition& Class = *Entry.Definition.Get();
		if (Class.Kind == EDefinitionKind::Class && Class.Members.ContainsByPredicate([&Member](const TQueryHandle<FBuiltInDefinition>& Listed) { return Listed.Get() == &Member; }))
		{
			return Entry.LookupDefinitions[0];
		}
	}
	return TQueryHandle<FDefinition>();
}

// What a lookup gives of the first function the table has of Name
static TQueryHandle<FDefinition> FindFirstFunction(const FBuiltInTable& Table, const char* Name)
{
	const FBuiltInEntry* Entry = Table.Entries.FindByPredicate([Name](const FBuiltInEntry& Listed) { return Listed.Name == Name; });
	checkf(Entry != nullptr && !Entry->LookupDefinitions.IsEmpty(), TEXT("The built-in table has no %hs"), Name);
	return Entry->LookupDefinitions[0];
}

TQueryHandle<FDefinition> FindComparableEqualOp(const FBuiltInTable& Table)
{
	return FindFirstFunction(Table, "operator'='");
}

TQueryHandle<FDefinition> FindComparableNotEqualOp(const FBuiltInTable& Table)
{
	return FindFirstFunction(Table, "operator'<>'");
}

TQueryHandle<FDefinition> FindIgnoreUnreachableClass(const FBuiltInTable& Table)
{
	const FBuiltInEntry* Entry = Table.Entries.FindByPredicate([](const FBuiltInEntry& Listed) { return Listed.Name == "ignore_unreachable"; });
	checkf(Entry != nullptr && Entry->LookupDefinitions.Num() == 1, TEXT("The built-in table has no ignore_unreachable"));
	return Entry->LookupDefinitions[0];
}

bool FindAccessLevel(const FBuiltInTable& Table, const TQueryHandle<FBuiltInDefinition>& Definition, EAccessLevel& OutLevel)
{
	const TPair<const TQueryHandle<FBuiltInDefinition>&, EAccessLevel> Classes[] = {
		{Table.PublicClass, EAccessLevel::Public},
		{Table.ProtectedClass, EAccessLevel::Protected},
		{Table.PrivateClass, EAccessLevel::Private},
		{Table.InternalClass, EAccessLevel::Internal},
		{Table.ScopedClass, EAccessLevel::Scoped},
		{Table.EpicInternalClass, EAccessLevel::EpicInternal},
	};
	for (const TPair<const TQueryHandle<FBuiltInDefinition>&, EAccessLevel>& Class : Classes)
	{
		if (Class.Key == Definition)
		{
			OutLevel = Class.Value;
			return true;
		}
	}
	return false;
}

// As CSemanticProgram::GetEffectDescriptorTableForVersion
static TConstArrayView<FEffectDescriptor> GetEffectDescriptorTableForVersion(const FBuiltInTable& Table, uint32 UploadedAtFNVersion)
{
	if (!VerseLegacy::VerseFN::UploadedAtFNVersion::DecidesEffectNoLongerImpliesComputes(UploadedAtFNVersion))
	{
		return Table.EffectDescriptorTables.Pre3100;
	}
	return Table.EffectDescriptorTables.Latest;
}

// As CSemanticProgram::FindEffectDescriptorChecked
static const FEffectDescriptor& FindEffectDescriptorChecked(TConstArrayView<FEffectDescriptor> EffectDescriptorTable, const TQueryHandle<FBuiltInDefinition>& EffectClass)
{
	const FEffectDescriptor* Descriptor = EffectDescriptorTable.FindByPredicate([&EffectClass](const FEffectDescriptor& Listed) { return Listed.Class == EffectClass; });
	checkf(Descriptor != nullptr, TEXT("A definition that is no effect class is used as one"));
	return *Descriptor;
}

TOptional<FEffectSet> ConvertEffectClassesToEffectSet(const FBuiltInTable& Table, TConstArrayView<TQueryHandle<FBuiltInDefinition>> EffectClasses, const FEffectSet& DefaultEffectSet,
	FConvertEffectClassesError* OutError, uint32 UploadedAtFNVersion)
{
	const TConstArrayView<FEffectDescriptor> EffectDescriptorTable = GetEffectDescriptorTableForVersion(Table, UploadedAtFNVersion);

	// Check that all these effect classes can coexist
	bool bFoundError = false;
	for (int32 I = 0; I < EffectClasses.Num(); ++I)
	{
		const FEffectDescriptor& OuterDescriptor = FindEffectDescriptorChecked(EffectDescriptorTable, EffectClasses[I]);
		for (int32 J = I + 1; J < EffectClasses.Num(); ++J)
		{
			if (OuterDescriptor.MutualExclusions.Contains(EffectClasses[J]))
			{
				if (OutError != nullptr && !bFoundError)
				{
					OutError->First = EffectClasses[I];
					OutError->Second = EffectClasses[J];
				}
				bFoundError = true;
			}
		}
	}

	FEffectSet Result = DefaultEffectSet;
	FEffectSet AddedEffects;
	for (const TQueryHandle<FBuiltInDefinition>& EffectClass : EffectClasses)
	{
		const FEffectDescriptor& Descriptor = FindEffectDescriptorChecked(EffectDescriptorTable, EffectClass);
		Result &= ~Descriptor.RescindFromDefault;
		AddedEffects |= Descriptor.EffectSet;
	}

	if (EffectClasses.Contains(Table.PredictsClass))
	{
		Result &= ~Table.EffectSets.Dictates;
		AddedEffects &= ~Table.EffectSets.Dictates;
	}

	Result |= AddedEffects;

	if (bFoundError && OutError != nullptr)
	{
		OutError->ResultSet = Result;
	}
	return bFoundError ? TOptional<FEffectSet>() : TOptional<FEffectSet>(Result);
}

TOptional<TArray<TQueryHandle<FBuiltInDefinition>>> ConvertEffectSetToEffectClasses(const FBuiltInTable& Table, const FEffectSet& TargetSet, const FEffectSet& DefaultEffectSet)
{
	// The legacy compiler keeps each result (_CachedEffectSetToEffectClasses). Here it is found again each time.

	const auto ProducesTargetSet = [&Table, &TargetSet, &DefaultEffectSet](const TArray<TQueryHandle<FBuiltInDefinition>>& Candidate)
	{
		const TOptional<FEffectSet> CandidateSet = ConvertEffectClassesToEffectSet(Table, Candidate, DefaultEffectSet);
		return CandidateSet.IsSet() && CandidateSet.GetValue() == TargetSet;
	};

	TOptional<TArray<TQueryHandle<FBuiltInDefinition>>> Result;
	TArray<TQueryHandle<FBuiltInDefinition>> Candidates;

	// Every set of the classes: the first found of the smallest ones is the result
	TFunction<void(int32)> Search = [&](int32 I)
	{
		if (I == Table.OrderedEffectDecompositionData.Num())
		{
			if (ProducesTargetSet(Candidates) && (!Result.IsSet() || Candidates.Num() < Result.GetValue().Num()))
			{
				Result = Candidates;
			}
			return;
		}

		// Try without the class
		Search(I + 1);

		// Try with the class
		Candidates.Push(Table.OrderedEffectDecompositionData[I].Class);
		Search(I + 1);
		Candidates.Pop();
	};

	Search(0);

	if (Result.IsSet())
	{
		const auto OrderedIndexOf = [&Table](const TQueryHandle<FBuiltInDefinition>& Class)
		{
			return Table.OrderedEffectDecompositionData.IndexOfByPredicate([&Class](const FEffectDecompositionMapping& Mapping) { return Mapping.Class == Class; });
		};
		Result.GetValue().StableSort([&OrderedIndexOf](const TQueryHandle<FBuiltInDefinition>& A, const TQueryHandle<FBuiltInDefinition>& B)
		{
			return OrderedIndexOf(A) < OrderedIndexOf(B);
		});
	}

	return Result;
}

void AppendEffectAttributeCode(uLang::CUTF8StringBuilder& Code, const FBuiltInTable& Table, const FEffectSet& Effects)
{
	if (const TOptional<TArray<TQueryHandle<FBuiltInDefinition>>> EffectClasses = ConvertEffectSetToEffectClasses(Table, Effects, Table.EffectSets.FunctionDefault))
	{
		for (const TQueryHandle<FBuiltInDefinition>& EffectClass : EffectClasses.GetValue())
		{
			Code.Append("<");
			Code.Append(EffectClass.Get()->Name.ToStringView());
			Code.Append(">");
		}
	}
}

uLang::CUTF8String GetQualifiedName(const FBuiltInDefinition& Definition)
{
	return uLang::CUTF8String("(%s:)%s", Definition.ModulePath.AsCString(), Definition.Name.AsCString());
}
