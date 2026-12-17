// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Compiler/SpecifierQueries.h"

#include "Compiler/Ast/Expression.h"
#include "Compiler/ExpressionAnalysis.h"
#include "Compiler/FunctionSignatureQueries.h"
#include "Compiler/Legacy/SourceProject/UploadedAtFNVersion.h"
#include "Compiler/ScopeQueries.h"
#include "Compiler/TypeDeclarationQueries.h"
#include "Compiler/TypeExpressionQueries.h"
#include "Compiler/TypeScopeQueries.h"
#include "QueryEngine/QueryRegistry.h"

#include "Containers/Array.h"
#include "Templates/UnrealTemplate.h"

#include "uLang/Common/Text/UTF8String.h"

// LSA: Legacy/SemanticAnalyzer/LegacySemanticAnalyzer.cpp

// 1 - initial version
// 2 - the walks of the classes a class inherits from are those of the legacy compiler's functions
// 3 - a data member with no value does not keep a class from being concrete where one with a value overrides it
//     (OverrideLinksQuery)
// 4 - has no concrete and marked concrete: they are ClassConcreteQuery's, and this query reads no override link
// 5 - castable of the class of a function whose signature is not handled is not handled
// 6 - reports effect specifiers that are redundant or may not be used together
// 7 - unique is read from InheritanceClosureQuery: not handled of a class that inherits from itself or from such a class
//     unless the class has `unique`
// 8 - reports what GetAccessLevelFromAttributes of the legacy compiler reports of the attributes of the macro's name
// 9 - reports the effects a class, struct or interface may not have: `predicts`, `converges` and more than `transacts`
// 10 - a built-in class is a class, with the constructor and no specifier; unique of a class of the source below one is
//      handled; an attribute of the macro whose class is a class of the source that is no subclass of `scoped` is no level
//      of the constructor
// 11 - a class of the source below `attribute` is not castable
// 12 - the effects of the constructor are handled of a package uploaded at any version
// 13 - no flag for effects of the constructor that are not handled
// 14 - an attribute that is a call of a function that returns another class is not the class asked for
// 15 - the class of a function with no type variable is castable by its super class chain: it is not parametric
// 16 - the definition of a scoped access level is a class, with the constructor and no specifier
static constexpr uint32 GClassSpecifiersQueryVersion = 16;

// 1 - initial version
static constexpr uint32 GEnumSpecifiersQueryVersion = 1;

static void RegisterSpecifierQueries(IQuerySession& Session)
{
	FQueryRegistration& ClassSpecifiers = Session.RegisterQuery(&ClassSpecifiersQuery, "ClassSpecifiersQuery")
		.AddVersion(GClassSpecifiersQueryVersion);
	AddTypeExpressionAnalysis(ClassSpecifiers);

	AddTypeDeclarationWords(Session.RegisterQuery(&EnumSpecifiersQuery, "EnumSpecifiersQuery")
		.AddVersion(GEnumSpecifiersQueryVersion));
}
static const FQueryRegistrar GSpecifierQueriesRegistrar(&RegisterSpecifierQueries);

void RequireEffects(FGlitchList& Glitches, const FBuiltInTable& Table, const FScope& Scope, const VerseInc::CExpressionBase& Node, const FEffectSet& RequiredEffects,
	const FEffectSet& AllowedEffects, const char* RequiredEffectSourceString, const char* AllowedEffectSourceString, VerseLegacy::EDiagnostic Diagnostic)
{
	// TryEmitNiceDecidesErrorMessage reports nothing where no construct forbids `decides` (DecidesIsNotForbidden), as with a
	// set of effects that is no context
	if (VerseLegacy::VerseFN::UploadedAtFNVersion::EnforceEffects(GetUploadedAtFNVersion(Scope)))
	{
		ReportMissingEffects(Glitches, Table, Node, RequiredEffects, AllowedEffects, RequiredEffectSourceString, AllowedEffectSourceString, Diagnostic);
	}
}

ESpecifier HasAttributeClass(TConstArrayView<FDefinitionAttribute> Attributes, const TQueryHandle<FBuiltInDefinition>& Class)
{
	ESpecifier Result = ESpecifier::No;
	for (const FDefinitionAttribute& Attribute : Attributes)
	{
		if (IsAttributeClass(Attribute, Class))
		{
			return ESpecifier::Yes;
		}
		// A call of a function that returns another class is that class, or none where the call is an error
		const TQueryHandle<FDefinition>& ReturnClass = Attribute.CalleeReturnClass;
		if (Attribute.bNotHandled && (ReturnClass.Identity.IsZero() || (IsBuiltIn(*ReturnClass.Get()) && ReturnClass.Get()->BuiltIn == Class)))
		{
			Result = ESpecifier::NotHandled;
		}
	}
	return Result;
}

ESpecifier HasAttributeClassHack(TConstArrayView<FDefinitionAttribute> Attributes, const TQueryHandle<FBuiltInDefinition>& Class)
{
	ESpecifier Result = ESpecifier::No;
	for (const FDefinitionAttribute& Attribute : Attributes)
	{
		// As IsIdentifierHack of an analyzed name: a CExprIdentifierClass of the class. A CExprIdentifierTypeAlias is none.
		if (IsAttributeClass(Attribute, Class) && !Attribute.bAlias)
		{
			return ESpecifier::Yes;
		}
		// A call is no name of a class (IsIdentifierHack)
		if (Attribute.bNotHandled && Attribute.CalleeReturnClass.Identity.IsZero())
		{
			Result = ESpecifier::NotHandled;
		}
	}
	return Result;
}

ESpecifier HasClassAttribute(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const FBuiltInTable& Table, const TQueryHandle<FDefinition>& Class,
	const TQueryHandle<FBuiltInDefinition>& AttributeClass)
{
	const FDefinition& Definition = *Class.Get();
	if (IsBuiltIn(Definition))
	{
		return Definition.BuiltIn.Get()->Attributes.ContainsByPredicate([&AttributeClass](const FBuiltInAttribute& Attribute) { return Attribute.Class == AttributeClass; })
			? ESpecifier::Yes : ESpecifier::No;
	}
	if (IsScopedLevelDefinition(Context, Definition))
	{
		// As AddStandardAccessLevelAttributes
		return HasClassAttribute(Context, Project, Table, FindLookupDefinition(Table, Table.PublicClass), AttributeClass);
	}
	const FDefinitionAttributes& Attributes = *Context.Execute(DefinitionAttributesQuery, Project, Class).Get();
	return Attributes.bNotHandled ? ESpecifier::NotHandled : HasAttributeClass(Attributes.Attributes, AttributeClass);
}

ESpecifier IsFinal(const FBuiltInTable& Table, const FDefinitionAttributes& Attributes)
{
	// A definition of the source is its own prototype, so of every upload version
	return Attributes.bNotHandled ? ESpecifier::NotHandled : HasAttributeClass(Attributes.Attributes, Table.FinalClass);
}

ESpecifier IsNative(const FBuiltInTable& Table, const FDefinitionAttributes& Attributes)
{
	return Attributes.bNotHandled ? ESpecifier::NotHandled : HasAttributeClass(Attributes.Attributes, Table.NativeClass);
}

ESpecifier IsNativeClass(const FBuiltInTable& Table, const FDefinitionAttributes& Attributes)
{
	const ESpecifier Native = IsNative(Table, Attributes);
	return Native == ESpecifier::No ? HasAttributeClass(Attributes.MovedAttributes, Table.NativeClass) : Native;
}

ESpecifier IsConstructor(const FBuiltInTable& Table, const FDefinitionAttributes& Attributes)
{
	return Attributes.bNotHandled ? ESpecifier::NotHandled : HasAttributeClass(Attributes.Attributes, Table.ConstructorClass);
}

TConstArrayView<FDefinitionAttribute> GetEffectAttributes(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FDefinition>& Class)
{
	return Context.Execute(DefinitionAttributesQuery, Project, Class).Get()->MacroAttributes;
}

ESpecifier IsUnique(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const FBuiltInTable& Table, const TQueryHandle<FDefinition>& Class)
{
	// The recursion of CClass::IsUnique (LegacySemanticClass.cpp:332-353) asks each class of the closure, of every version
	const FInheritanceClosure& Closure = *Context.Execute(InheritanceClosureQuery, Project, Class).Get();
	bool bNotHandled = Closure.bNotHandled || Closure.bCyclic;
	for (const FClassAtVersion& Entry : Closure.OriginalAndInherited)
	{
		// "The <unique> effect is heritable"
		const ESpecifier Own = HasAttributeClass(GetEffectAttributes(Context, Project, Entry.Class), Table.UniqueClass);
		if (Own == ESpecifier::Yes)
		{
			return ESpecifier::Yes;
		}
		bNotHandled = bNotHandled || Own == ESpecifier::NotHandled;
	}

	// TODO: what the class inherits through a super type list that is not handled (SuperTypesQuery), and what a class that
	// inherits from itself or from such a class does, which is by the order of the legacy compiler's work
	// (InheritanceClosureQuery)
	return bNotHandled ? ESpecifier::NotHandled : ESpecifier::No;
}

// Whether the super class chain of Class reaches the built-in `attribute`: the walk of CClass::IsCastable
// (LegacySemanticClass.cpp:538-553) and of CClass::IsSubtypeOf of _attributeClass
static ESpecifier HasAttributeSuperClass(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FDefinition>& Class)
{
	TArray<TQueryHandle<FDefinition>, TInlineAllocator<16>> Visited;
	for (TQueryHandle<FDefinition> Current = Class; !Current.Identity.IsZero() && !Visited.Contains(Current);)
	{
		if (IsBuiltIn(*Current.Get()))
		{
			// Every built-in class is `attribute` or has it as its super class (FBuiltInDefinition::Super)
			return ESpecifier::Yes;
		}
		const FSuperTypes& SuperTypes = *Context.Execute(SuperTypesQuery, Project, Current).Get();
		if (SuperTypes.Kind == ESuperTypesKind::NotHandled)
		{
			// TODO: a super class list that is not handled (SuperTypesQuery)
			return ESpecifier::NotHandled;
		}
		Visited.Add(Current);
		Current = SuperTypes.SuperClass.Definition;
	}
	return ESpecifier::No;
}

// As CClass::IsCastable (LegacySemanticClass.cpp:531-555), of Class of kind ClassKind: by its super class chain, and no attribute
static ESpecifier IsCastable(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FDefinition>& Class, EClassDefinitionKind ClassKind)
{
	if (ClassKind == EClassDefinitionKind::Struct)
	{
		return ESpecifier::No;
	}
	if (Class.Get()->Kind == EDeclarationKind::Function)
	{
		// IsParametric (ParametricNominalType.h:46): the class of a function that has a type variable (AnalyzeClass,
		// LSA:6222-6230). With none, as `k() := class{}`, the class is not parametric, and castable by its super class chain.
		const FFunctionSignature& Signature = *Context.Execute(FunctionSignatureQuery, Project, Class).Get();
		if (Signature.Kind != EFunctionSignatureKind::HasSignature || !Signature.bParametricTypeScope)
		{
			// TODO: the type variables of a function whose signature is not handled
			return ESpecifier::NotHandled;
		}
		if (Signature.Params.Num() > 0)
		{
			return ESpecifier::No;
		}
	}

	// No class up the super class chain is `attribute`. The inheritance of every class is initialized, so `castable` is not read.
	switch (HasAttributeSuperClass(Context, Project, Class))
	{
	case ESpecifier::Yes:
		return ESpecifier::No;
	case ESpecifier::No:
		return ESpecifier::Yes;
	case ESpecifier::NotHandled:
		break;
	}
	return ESpecifier::NotHandled;
}

// As SemanticTypeUtils::IsAttributeType (LegacySemanticTypes.cpp:5094-5105)
ESpecifier IsAttributeType(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FDefinition>& Class)
{
	// A struct and an interface have no super class, so the kind of the class is not asked. Of a parametric type it is the
	// super class of the function's class.
	return HasAttributeSuperClass(Context, Project, Class);
}

bool ValidateNonAttributeType(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FType>& Type, const VerseInc::CExpressionBase& Node,
	FGlitchList& Glitches)
{
	const FClassType* ClassType = GetNormalType(Type).Get()->As<FClassType>();
	if (ClassType == nullptr)
	{
		return true;
	}

	// A built-in class is known by the definition a lookup gives of it
	const TQueryHandle<FDefinition> Class = ClassType->Definition.Declaration.IsNullOrEmpty()
		? FindLookupDefinition(*Context.Execute(BuiltInTableQuery).Get(), ClassType->Definition.BuiltIn) : ClassType->Definition.Declaration;
	switch (IsAttributeType(Context, Project, Class))
	{
	case ESpecifier::Yes:
		break;
	case ESpecifier::No:
		return true;
	case ESpecifier::NotHandled:
	default:
		// TODO: a super class list that is not handled (SuperTypesQuery)
		return false;
	}

	// As AsNameCString of the definition of the class: of an instance of a parametric class its class's
	uLang::CUTF8String ClassName;
	if (IsBuiltIn(*Class.Get()))
	{
		ClassName = Class.Get()->BuiltIn.Get()->Name;
	}
	else if (!GetClassName(Context, Project, Class, ClassName))
	{
		return false;
	}
	ReportGlitch(Glitches, Node, VerseLegacy::EDiagnostic::ErrSemantic_Unsupported,
		uLang::CUTF8String("Attributes cannot be used as data types. Attribute types are meant to be used in attribute expressions: @%s or <%s>", ClassName.AsCString(),
			ClassName.AsCString()));
	return true;
}

void ClassSpecifiersQuery(IQueryContext& Context, TOutputHandle<FClassSpecifiers> OutHandle, TQueryHandle<FDesugaredProject> Project, TQueryHandle<FDefinition> Class)
{
	FClassSpecifiers Result;

	const FDefinition& Declaration = *Class.Get();
	const FBuiltInTable& Table = *Context.Execute(BuiltInTableQuery).Get();
	if (IsBuiltIn(Declaration) && Declaration.BuiltIn.Get()->Kind == EDefinitionKind::Class)
	{
		// As CreateAttributeClass of PopulateCoreAPI: a class with no effect attribute, whose constructor is public and has
		// the effects of `computes`. It is `attribute` or below it, so not castable.
		Result.bClass = true;
		Result.ConstructorEffects = Table.EffectSets.Computes;
		Result.ConstructorAccess.Kind = EDefinitionAccessLevelKind::HasLevel;
		Result.ConstructorAccess.Level = EAccessLevel::Public;
		OutHandle.Finalize(MoveTemp(Result));
		return;
	}

	if (GetScopedMacroCall(Context, Declaration) != nullptr)
	{
		// As CScopedAccessLevelDefinition (LegacyScopedAccessLevelType.cpp:16-28): a class with no attribute, whose
		// constructor is public and has the effects a class has with none written. It is below `attribute`, so not castable.
		Result.bClass = true;
		Result.ConstructorEffects = Table.EffectSets.ClassAndInterfaceDefault;
		Result.ConstructorAccess.Kind = EDefinitionAccessLevelKind::HasLevel;
		Result.ConstructorAccess.Level = EAccessLevel::Public;
		OutHandle.Finalize(MoveTemp(Result));
		return;
	}

	EClassDefinitionKind ClassKind = EClassDefinitionKind::Class;
	const VerseInc::CExprMacroCall* ClassMacro = IsSourceMember(Declaration) ? GetClassMacroCall(Context, Declaration, ClassKind) : nullptr;
	if (ClassMacro == nullptr)
	{
		OutHandle.Finalize(MoveTemp(Result));
		return;
	}
	Result.bClass = true;

	const FScope& Scope = *Declaration.Scope.Get();

	// As GetAndValidateClassEffectsFromAttributes (LSA:8810-8839): by the plain name of each effect, before any is analyzed
	FGlitchList Glitches;
	const VerseInc::CExpressionBase& AttributedNode = *ClassMacro->Name();
	Result.ConstructorEffects = GetEffectsFromAttributes(Scope, AttributedNode, Table, Table.EffectSets.ClassAndInterfaceDefault, &Glitches);
	const FEffectSet& Effects = Result.ConstructorEffects;
	if (ClassKind != EClassDefinitionKind::Struct && !Effects[EVerseEffect::Dictates] && !CanAccessEpicInternal(Context, Declaration.Scope))
	{
		ReportGlitch(Glitches, AttributedNode, VerseLegacy::EDiagnostic::ErrSemantic_InvalidEffectDeclaration, "The <predicts> effect is only allowed on structs.");
	}

	// Don't allow any class to have the converges effect
	if (!Effects[EVerseEffect::Diverges])
	{
		ReportGlitch(Glitches, AttributedNode, VerseLegacy::EDiagnostic::ErrSemantic_InvalidEffectDeclaration, "The 'converges' effect is only allowed on native definitions.");
	}

	// Don't allow any class to have more effects than transacts
	const char* EffectDeclarationText = ClassKind == EClassDefinitionKind::Class ? "class's effect declaration"
		: ClassKind == EClassDefinitionKind::Struct ? "struct's effect declaration"
		: "interface's effect declaration";
	RequireEffects(Glitches, Table, Scope, AttributedNode, Effects, Table.EffectSets.Transacts, EffectDeclarationText, "Verse");

	// As the GetAccessLevelFromAttributes of AnalyzeMacroCall_Class (LSA:5565-5568, 5581-5584): of the attributes of the
	// macro's name once analyzed, in the scope the class is in, reported on the macro. With no attribute it is not made.
	// The legacy compiler makes it twice where the name has an access attribute and another, and reports twice.
	const TConstArrayView<FDefinitionAttribute> EffectAttributes = GetEffectAttributes(Context, Project, Class);
	Result.ConstructorAccess = GetAttributesAccessLevel(Context, Project, EffectAttributes, Scope, ClassKind == EClassDefinitionKind::Class,
		EffectAttributes.Num() > 0 ? &Glitches : nullptr, ClassMacro);
	if (!Result.ConstructorAccess.bStated)
	{
		// As DerivedConstructorAccessLevel
		Result.ConstructorAccess.Level = EAccessLevel::Public;
	}

	Result.Abstract = HasAttributeClass(EffectAttributes, Table.AbstractClass);
	Result.Unique = IsUnique(Context, Project, Table, Class);
	Result.Final = HasAttributeClass(EffectAttributes, Table.FinalClass);

	// As CClass::IsPersistable
	Result.Persistable = ClassKind == EClassDefinitionKind::Interface ? ESpecifier::No : HasAttributeClassHack(EffectAttributes, Table.PersistableClass);

	Result.Castable = IsCastable(Context, Project, Class, ClassKind);

	FinalizeWithGlitches(OutHandle, MoveTemp(Result), MoveTemp(Glitches));
}

void EnumSpecifiersQuery(IQueryContext& Context, TOutputHandle<FEnumSpecifiers> OutHandle, TQueryHandle<FDesugaredProject> Project, TQueryHandle<FDefinition> Enumeration)
{
	FEnumSpecifiers Result;

	const FDefinition& Declaration = *Enumeration.Get();
	if (!IsSourceMember(Declaration) || GetEnumMacroCall(Context, Declaration) == nullptr)
	{
		OutHandle.Finalize(MoveTemp(Result));
		return;
	}
	Result.bEnumeration = true;

	const FBuiltInTable& Table = *Context.Execute(BuiltInTableQuery).Get();
	const TConstArrayView<FDefinitionAttribute> EffectAttributes = Context.Execute(DefinitionAttributesQuery, Project, Enumeration).Get()->MacroAttributes;

	// As CEnumeration::GetOpenness
	const ESpecifier Open = HasAttributeClass(EffectAttributes, Table.OpenClass);
	const ESpecifier Closed = HasAttributeClass(EffectAttributes, Table.ClosedClass);
	if (Open == ESpecifier::NotHandled || (Open == ESpecifier::Yes && Closed == ESpecifier::NotHandled))
	{
		Result.Openness = EEnumOpenness::NotHandled;
	}
	else if (Open == ESpecifier::Yes)
	{
		// "We can't have both open and closed - that's invalid"
		Result.Openness = Closed == ESpecifier::Yes ? EEnumOpenness::Invalid : EEnumOpenness::Open;
	}

	// As CEnumeration::IsPersistable
	Result.Persistable = HasAttributeClassHack(EffectAttributes, Table.PersistableClass);

	OutHandle.Finalize(MoveTemp(Result));
}
