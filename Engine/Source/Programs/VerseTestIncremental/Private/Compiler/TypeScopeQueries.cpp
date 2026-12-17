// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Compiler/TypeScopeQueries.h"

#include "Compiler/AccessLevelQueries.h"
#include "Compiler/Ast/Expression.h"
#include "Compiler/AvailableQueries.h"
#include "Compiler/BuiltInQueries.h"
#include "Compiler/DefinitionTypeQueries.h"
#include "Compiler/FunctionSignatureQueries.h"
#include "Compiler/GlitchQueries.h"
#include "Compiler/Legacy/Diagnostics/Glitch.h"
#include "Compiler/Legacy/SourceProject/UploadedAtFNVersion.h"
#include "Compiler/TypeDeclarationQueries.h"
#include "Compiler/UnionQueries.h"
#include "QueryEngine/QueryRegistry.h"

#include "Algo/BinarySearch.h"
#include "Algo/StableSort.h"
#include "Math/UnrealMathUtility.h"
#include "Misc/AssertionMacros.h"
#include "Templates/UnrealTemplate.h"

// LSA: Legacy/SemanticAnalyzer/LegacySemanticAnalyzer.cpp

// 1 - initial version
// 2 - reports a member of the body of a class, struct or interface that is no definition
// 3 - reports a type, a `module{..}` and an `import` in the body of a class, struct or interface
// 4 - reports an extension field
// 5 - has what DefinitionQuery reports of the form of the left side of each member, and reports a `generator(..)` call that
//     is a type and whose left side cannot be defined
// 6 - the variants of a union
// 7 - the variants of a parametric union, the body of a function with no return type
// 8 - reports a `using` in the body of a class, struct or interface
// 9 - a member of an enum that is no identifier is reported
static constexpr uint32 GTypeMembersQueryVersion = 9;

// 1 - initial version
static constexpr uint32 GTypeMemberQueryVersion = 1;

// 1 - initial version
// 2 - outputs the upload version from which a user package has each super type, as its `@available` says
// 3 - an expression that is analyzed and is no type is reported and is no super type; one whose type has the unknown type
//     in it is none either. What the analysis of the expressions reports is the glitch list of the output.
// 4 - reports a struct that has super types, a super type that is no class or interface, a second super class and an
//     interface that is written twice
// 5 - a built-in class has the super class the built-in table says, and a class of the source one that is a built-in class;
//     a super type that is a name the legacy compiler takes before any lookup, as `scoped`, is not handled, and so is the
//     built-in `scoped` by any other name
// 6 - the definition of a scoped access level has the built-in `scoped` as its super class, and is reported as the super
//     type of a class or an interface
// 7 - reports an instance of a parametric interface that is written twice through one alias
// 8 - a class or an interface with no super type but itself is reported and has no super types
// 9 - so is one that names itself and other super types, and it says that what is inherited through it is not handled
// 10 - a class or an interface that names itself and other super types is reported and is not handled; the calls of a
//      function with no type variable are one class, and an instance that is written twice through a call with no
//      argument is not handled
// 11 - two instances that are calls with no argument of two functions, each with a call with arguments as its body, are
//      two classes
static constexpr uint32 GSuperTypesQueryVersion = 11;

// 1 - initial version
// 2 - takes the upload version the walk is made for, and goes through the super types available at it
// 3 - two classes that have the name are an override also where whether one inherits from the other is not handled
// 4 - whether one of two classes that have the name inherits from the other is read from InheritanceClosureQuery; a name
//     that a class has which the walk comes to after a class that inherits from itself is not handled
static constexpr uint32 GClassDefinitionsQueryVersion = 4;

// 1 - initial version
// 2 - not handled of a class that inherits through a class that named itself and other super types
// 3 - which is a class whose super types are not handled
static constexpr uint32 GInheritanceClosureQueryVersion = 3;

static void RegisterTypeScopeQueries(IQuerySession& Session)
{
	Session.RegisterQuery(&ClassDefinitionsQuery, "ClassDefinitionsQuery")
		.AddVersion(GClassDefinitionsQueryVersion);

	FQueryRegistration& TypeMembers = Session.RegisterQuery(&TypeMembersQuery, "TypeMembersQuery")
		.AddVersion(GTypeMembersQueryVersion);
	AddTypeDeclarationWords(TypeMembers);
	AddDeclarationWords(TypeMembers);

	Session.RegisterQuery(&TypeMemberQuery, "TypeMemberQuery")
		.AddVersion(GTypeMemberQueryVersion);

	FQueryRegistration& SuperTypes = Session.RegisterQuery(&SuperTypesQuery, "SuperTypesQuery")
		.AddVersion(GSuperTypesQueryVersion);
	// With the access levels (AddAccessLevelAnalysis) and the words of `@available` (AddAvailableWords)
	AddTypeExpressionAnalysis(SuperTypes);

	AddTypeDeclarationWords(Session.RegisterQuery(&InheritanceClosureQuery, "InheritanceClosureQuery")
		.AddVersion(GInheritanceClosureQueryVersion));
}
static const FQueryRegistrar GTypeScopeQueriesRegistrar(&RegisterTypeScopeQueries);

void TypeMembersQuery(IQueryContext& Context, TOutputHandle<FTypeMembers> OutHandle, TQueryHandle<FDefinition> Type)
{
	const FDefinition& Declaration = *Type.Get();
	FTypeMembers Result;
	FGlitchList Glitches;

	EClassDefinitionKind ClassKind = EClassDefinitionKind::Class;
	if (const VerseInc::CExprMacroCall* ClassMacro = GetClassMacroCall(Context, Declaration, ClassKind))
	{
		const TLazyQueryHandle<FScope> Scope(Context.Execute(ScopeQuery, MakeClassScopeKey(Type)));
		const uint32 UploadedAtFNVersion = GetUploadedAtFNVersion(*Declaration.Scope.Get());

		// As AnalyzeMemberDefinitions with the class as the scope (LSA:6270): each member in the order written, by the choice
		// AnalyzeDefinition makes of it (LSA:21067-21174)
		TArray<TQueryHandle<FDefinition>> Definitions;
		for (const uLang::TSRef<VerseInc::CExpressionBase>& MemberAst : ClassMacro->Clauses()[ClassMacro->Clauses().Num() - 1].Exprs())
		{
			if (MemberAst->GetNodeType() == VerseInc::EAstNodeType::Definition)
			{
				Definitions.Add(Context.ExecuteAndDemand(DefinitionQuery, MakeAstNodeRef(Declaration.Node, *MemberAst), Scope, EDefinitionSite::ClassMember));
			}
		}
		int32 DefinitionIndex = 0;
		for (const uLang::TSRef<VerseInc::CExpressionBase>& MemberAst : ClassMacro->Clauses()[ClassMacro->Clauses().Num() - 1].Exprs())
		{
			// What is no definition is reported, and is no member
			ReportMemberThatIsNoDefinition(Context, *MemberAst, Glitches);
			if (MemberAst->GetNodeType() != VerseInc::EAstNodeType::Definition)
			{
				ReportUsingInClass(Context, *MemberAst, Glitches);
				continue;
			}

			const TQueryHandle<FDefinition> Definition = Definitions[DefinitionIndex++];
			const FDefinition& Member = *Definition.Get();

			// As TryAnalyzeDefinitionLhs and what AnalyzeDefinition makes of it: the form of the left side
			if (const FGlitchList* MemberGlitches = Definition.GetMetadataHandle<FGlitchList>().Get())
			{
				Glitches.Glitches.Append(MemberGlitches->Glitches);
			}
			const VerseInc::CExprDefinition& MemberDefinition = static_cast<const VerseInc::CExprDefinition&>(*MemberAst);
			// A type, a `module{..}` and an `import` in a class are errors and no definitions, and so is a left side that
			// cannot be defined
			bool bMember = false;
			bool bNotHandled = false;
			if (Member.Kind == EDeclarationKind::Function)
			{
				// As CreateFunction of AnalyzeFunctionDefinition (LSA:9737)
				bMember = true;
			}
			else if (Member.Kind == EDeclarationKind::Data)
			{
				// As CreateDataDefinition of AnalyzeDataDefinition (LSA:21447), which makes none of an extension field (LSA:21434)
				bMember = GetDataMemberName(Member) != nullptr;
				if (!bMember)
				{
					ReportGlitch(Glitches, *GetDefinedName(static_cast<const VerseInc::CExprDefinition&>(*MemberAst)), VerseLegacy::EDiagnostic::ErrSemantic_Unimplemented,
						"Data member extension fields are not yet implemented.");
				}
			}
			else if (Member.Kind == EDeclarationKind::TypeIfGenerators)
			{
				// A `generator` call is a type where the package's upload version has generators (LSA:21128), and a type in a
				// class is no definition
				// TODO: before that version it is a data definition, whose kind no query states
				bMember = bNotHandled = !VerseLegacy::VerseFN::UploadedAtFNVersion::EnableGenerators(UploadedAtFNVersion);
			}
			else if (Member.Kind == EDeclarationKind::Import)
			{
				// As AnalyzeImport (LSA:22795-22800), of a left side that can be defined
				ReportGlitch(Glitches, *MemberAst, VerseLegacy::EDiagnostic::ErrSemantic_Unimplemented, "`import` may currently only occur in module scope.");
			}
			else if (Member.Kind == EDeclarationKind::TypeUnlessDefined)
			{
				// TODO: a `castable_subtype` family call is a type, and no definition, unless a definition of that name is found
				// from the class, and then data (the IsBuiltIn test of AnalyzeDefinition, LSA:21117-21121). That lookup reads
				// what the class has of the name, which is this list. Waits for the kinds and types of the members of a class.
				bMember = bNotHandled = true;
			}
			if (!bMember && (Member.Kind == EDeclarationKind::TypeDefinition || Member.Kind == EDeclarationKind::Module || Member.Kind == EDeclarationKind::TypeIfGenerators))
			{
				// As AnalyzeTypeDefinition (LSA:22613-22641): for now, only allow type definitions at module scope
				// TODO: the checks of the name, which are asked of a definition of the scope alone (RequireNonReservedSymbol,
				// LSA:22633)
				if (IsTypeDefinitionLhsDefineable(Member, MemberDefinition))
				{
					ReportGlitch(Glitches, *MemberAst, VerseLegacy::EDiagnostic::ErrSemantic_Unimplemented, "Type definitions are not yet implemented outside of a module scope.");
				}
				else
				{
					// A `generator(..)` call, which DefinitionQuery does not know to be a type (LSA:22617-22623)
					ReportGlitch(Glitches, *MemberDefinition.Element(), VerseLegacy::EDiagnostic::ErrSemantic_LhsNotDefineable);
				}
			}
			if (bMember)
			{
				Result.Members.Add(FTypeMember{Member.Name, Definition, bNotHandled});
			}
		}
	}
	else if (const VerseInc::CExprMacroCall* EnumMacro = GetEnumMacroCall(Context, Declaration))
	{
		const TLazyQueryHandle<FScope> Scope(Context.Execute(ScopeQuery, MakeEnumerationScopeKey(Type)));

		// As AnalyzeMacroCall_Enum (LSA:6866-6925): an enumerator of each member that is an identifier. Any other member
		// is reported, and is not analyzed.
		// TODO: the checks of a reserved name
		for (const uLang::TSRef<VerseInc::CExpressionBase>& MemberAst : EnumMacro->Clauses()[0].Exprs())
		{
			if (MemberAst->GetNodeType() == VerseInc::EAstNodeType::Identifier_Unresolved)
			{
				const uLang::CUTF8String Name(static_cast<const VerseInc::CExprIdentifierUnresolved&>(*MemberAst)._Symbol.GetText());
				Result.Members.Add(FTypeMember{Name, Context.Execute(DefinitionQuery, MakeAstNodeRef(Declaration.Node, *MemberAst), Scope, EDefinitionSite::Enumerator), false});
			}
			else
			{
				ReportGlitch(Glitches, *MemberAst, VerseLegacy::EDiagnostic::ErrSemantic_ExpectedIdentifier);
			}
		}
	}
	else if (const VerseInc::CExprMacroCall* UnionMacro = GetUnionMacroCall(Context, Declaration))
	{
		AddUnionVariants(Context, Type, *UnionMacro, Result.Members);
	}

	FinalizeWithGlitches(OutHandle, MoveTemp(Result), MoveTemp(Glitches));
}

// Whether Node is a definition or has one under it
static bool HoldsDefinition(const VerseInc::CAstNode& Node)
{
	if (Node.GetNodeType() == VerseInc::EAstNodeType::Definition)
	{
		return true;
	}

	bool bHolds = false;
	Node.VisitChildrenLambda([&bHolds](const VerseInc::SAstVisitor&, const VerseInc::CAstNode& Child)
	{
		bHolds = bHolds || HoldsDefinition(Child);
	});
	return bHolds;
}

bool HasMemberDefinitionInValue(const FDefinition& DataMember)
{
	// A built-in class has no scope
	const TQueryHandle<FScope>& Scope = DataMember.Scope;
	if (Scope.Identity.IsZero() || Scope.Get()->Package.Identity.IsZero()
		|| VerseLegacy::VerseFN::UploadedAtFNVersion::ScopeDefinitionsToDefaultInitializers(GetUploadedAtFNVersion(*Scope.Get())))
	{
		return false;
	}

	const VerseInc::CExprDefinition& Node = static_cast<const VerseInc::CExprDefinition&>(*DataMember.Node.Get());
	return Node.Value().IsValid() && HoldsDefinition(*Node.Value());
}

void TypeMemberQuery(IQueryContext& Context, TOutputHandle<FTypeMembers> OutHandle, TQueryHandle<FDefinition> Type, uLang::CUTF8String Name)
{
	FTypeMembers Result;
	for (const FTypeMember& Member : Context.Execute(TypeMembersQuery, Type).Get()->Members)
	{
		if (Member.Name == Name)
		{
			Result.Members.Add(Member);
		}
	}
	OutHandle.Finalize(MoveTemp(Result));
}

bool GetSuperTypeScope(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FDefinition>& Class, FFunctionState& OutFunction, FTypeExpressionScope& OutScope)
{
	const FDefinition& Declaration = *Class.Get();
	EClassDefinitionKind ClassKind = EClassDefinitionKind::Class;
	if (GetClassMacroCall(Context, Declaration, ClassKind) == nullptr || ClassKind == EClassDefinitionKind::Struct)
	{
		return false;
	}

	// As the guard of the super types task: _Context._Scope is Class->GetParentScope() (LSA:6199)
	OutScope = FTypeExpressionScope{Context.Execute(ScopeQuery, MakeClassScopeKey(Class)).Get()->Parent, Declaration.Node};
	OutScope.bSuperType = true;
	if (Declaration.Kind == EDeclarationKind::Function)
	{
		// The scope is the function's, whose type variables the super types may name
		if (!MakeParametricTypeState(Context, Project, Class, OutFunction))
		{
			// TODO: the class of a function whose signature is not handled, as one that is used in its own super types: an
			// instance made while the class's super types are analyzed has those it has then (Instantiate, LSA:23532-23538;
			// ErrSemantic_IncompatibleArgument): parametric classes
			return false;
		}
		check(OutFunction.Scope == OutScope.Scope);
		OutScope = OutScope.MakeFunctionScope(OutFunction);
	}
	return true;
}

// The super class the built-in table says BuiltIn has, a class as CreateAttributeClass of PopulateCoreAPI makes it: none of
// `attribute`, and `attribute` of every other
static FSuperType MakeBuiltInSuperClass(IQueryContext& Context, const FBuiltInTable& Table, const FBuiltInDefinition& BuiltIn)
{
	FSuperType SuperClass;
	if (!BuiltIn.Super.Identity.IsZero())
	{
		SuperClass.Definition = FindLookupDefinition(Table, BuiltIn.Super);
		SuperClass.NegativeType = Context.Execute(ClassTypeQuery, FTypeDefinition{{}, BuiltIn.Super, {}}, true, FTypeVariableSubstitutionList());
		SuperClass.PositiveType = Context.Execute(ClassTypeQuery, FTypeDefinition{{}, BuiltIn.Super, {}}, false, FTypeVariableSubstitutionList());
	}
	return SuperClass;
}

void AnalyzeSuperTypeExpression(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const FTypeExpressionScope& Scope, const VerseInc::CExpressionBase& SuperTypeAst,
	FTypeExpression& SuperType)
{
	// An identifier of a built-in class, which AnalyzeTypeExpression says no type of and has as the definition the name
	// means: as the Class case of AnalyzeIdentifier where the result is used as a type (LSA:13777-13781), the type type of
	// the class
	// TODO: the type identifier of TypeExpressionQueries.cpp (AnalyzeTypeIdentifier) is the one place for a built-in class
	// as a type, with what is no type of data or of an element (ValidateNonAttributeType): this case then goes away
	AnalyzeTypeExpression(Context, Project, Scope, SuperTypeAst, SuperType);
	if (SuperType.Kind != ETypeExpressionKind::NotHandled || SuperType.Definition.IsNullOrEmpty() || SuperTypeAst.GetNodeType() != VerseInc::EAstNodeType::Identifier_Unresolved)
	{
		return;
	}
	const VerseInc::CExprIdentifierUnresolved& Identifier = static_cast<const VerseInc::CExprIdentifierUnresolved&>(SuperTypeAst);
	if (Identifier.HasAttributes() || IsNameTakenBeforeLookup(Context, Identifier))
	{
		// TODO: attributes on the identifier are an error (MaybeAppendAttributesNotAllowedError). A name AnalyzeIdentifier
		// takes before any lookup, as `scoped`, a built-in macro that is not called: ErrSemantic_Unimplemented and no super
		// type (LSA:14698-14735), whatever the name is found to mean.
		return;
	}

	const FDefinition& Definition = *SuperType.Definition.Get();
	if (!IsBuiltIn(Definition) || Definition.BuiltIn.Get()->Kind != EDefinitionKind::Class)
	{
		// TODO: a type alias of a built-in class, which DeclaredTypeQuery says no type of
		return;
	}
	SuperType.Kind = ETypeExpressionKind::IsType;
	SuperType.NegativeType = Context.Execute(ClassTypeQuery, FTypeDefinition{{}, Definition.BuiltIn, {}}, true, FTypeVariableSubstitutionList());
	SuperType.PositiveType = Context.Execute(ClassTypeQuery, FTypeDefinition{{}, Definition.BuiltIn, {}}, false, FTypeVariableSubstitutionList());
}

// As AddSuperType of the legacy compiler (LSA:5892-5946). False if not handled.
// OutDefinition: the class it adds as a super type, null if it adds none.
static bool AddSuperType(IQueryContext& Context, EClassDefinitionKind ClassKind, const FTypeExpression& SuperType, const VerseInc::CExpressionBase& SuperTypeAst, FSuperTypes& Result,
	FGlitchList& Glitches, TQueryHandle<FDefinition>& OutDefinition)
{
	// The ValidateNonAttributeType of both types, unless the class is authored by Epic, is of ClassSuperTypesValidationQuery,
	// for each expression: whether a super type is an attribute class reads the super types of that class

	const TQueryHandle<FType> NegativeType = GetNormalType(SuperType.NegativeType);
	const TQueryHandle<FType> PositiveType = GetNormalType(SuperType.PositiveType);
	const FClassType* NegativeClass = NegativeType.Get()->As<FClassType>();
	const FClassType* PositiveClass = PositiveType.Get()->As<FClassType>();

	// As NegativeClass == PositiveClass->_Negative
	const bool bSuperClass = PositiveClass != nullptr && NegativeClass != nullptr
		&& NegativeType == TQueryHandle<FType>(Context.Execute(ClassTypeQuery, PositiveClass->Definition, !PositiveClass->bNegative, FTypeVariableSubstitutionList{PositiveClass->TypeVariableSubstitutions}));

	EClassDefinitionKind SuperKind = EClassDefinitionKind::Class;
	TQueryHandle<FDefinition> SuperDefinition;
	bool bScopedAccessSpecifier = false;
	if (bSuperClass)
	{
		if (!PositiveClass->Definition.BuiltIn.Identity.IsZero())
		{
			// A built-in class is a class (CreateAttributeClass), with the definition a lookup gives of it
			if (PositiveClass->Definition.BuiltIn.Get()->Members.Num() > 0)
			{
				// TODO: a built-in class with data members, `deprecated` and `available` (PopulateCoreAPI), which are
				// definitions of no FDefinition and so in no TypeMembersQuery: with the members of built-in classes
				return false;
			}
			if (PositiveClass->Definition.BuiltIn == Context.Execute(BuiltInTableQuery).Get()->ScopedClass)
			{
				// TODO: `scoped` by a name that is looked up, as `V.scoped` of `V := import(/Verse.org/Verse)`: the class is
				// a scoped access level to IsScopedAccessSpecifier (LegacySemanticTypes.cpp:5107-5113), which is the
				// diagnostic of the task below and what the level of a definition with it as an attribute reads
				return false;
			}
			SuperDefinition = FindLookupDefinition(*Context.Execute(BuiltInTableQuery).Get(), PositiveClass->Definition.BuiltIn);
		}
		else if (PositiveClass->Definition.Declaration.IsNullOrEmpty())
		{
			return false;
		}
		else if (GetScopedMacroCall(Context, *PositiveClass->Definition.Declaration.Get()) != nullptr)
		{
			// The definition of a scoped access level is a class (IsScopedAccessSpecifier, LegacySemanticTypes.cpp:5107-5113)
			bScopedAccessSpecifier = true;
			SuperDefinition = PositiveClass->Definition.Declaration;
		}
		else if (GetClassMacroCall(Context, *PositiveClass->Definition.Declaration.Get(), SuperKind) == nullptr)
		{
			return false;
		}
		else
		{
			SuperDefinition = PositiveClass->Definition.Declaration;
		}
	}

	const bool bCanInheritFromClass = ClassKind == EClassDefinitionKind::Class;
	if (bSuperClass && SuperKind == EClassDefinitionKind::Interface)
	{
		// One written twice is added twice
		Result.SuperInterfaces.Add(FSuperType{SuperDefinition, NegativeType, PositiveType});
		OutDefinition = SuperDefinition;
	}
	else if (bSuperClass && SuperKind == EClassDefinitionKind::Class && bCanInheritFromClass)
	{
		if (bScopedAccessSpecifier)
		{
			// A scoped access level is a class no class derives from, and is the super class all the same
			ReportGlitch(Glitches, SuperTypeAst, VerseLegacy::EDiagnostic::ErrSemantic_ExpectedInterfaceOrClass);
		}

		// The last one written is the super class
		if (!Result.SuperClass.Definition.Identity.IsZero())
		{
			ReportGlitch(Glitches, SuperTypeAst, VerseLegacy::EDiagnostic::ErrSemantic_MultipleSuperClasses);
		}
		Result.SuperClass = FSuperType{SuperDefinition, NegativeType, PositiveType};
		OutDefinition = SuperDefinition;
	}
	else
	{
		// It is no super type
		ReportGlitch(Glitches, SuperTypeAst, bCanInheritFromClass ? VerseLegacy::EDiagnostic::ErrSemantic_ExpectedInterfaceOrClass : VerseLegacy::EDiagnostic::ErrSemantic_ExpectedInterface);
	}

	return true;
}

// Expression is a call whose argument is the empty tuple, `q()`
static bool IsCallWithNoArgument(const VerseInc::CExpressionBase& Expression)
{
	if (Expression.GetNodeType() != VerseInc::EAstNodeType::Invoke_Invocation)
	{
		return false;
	}
	const VerseInc::CExpressionBase* Argument = static_cast<const VerseInc::CExprInvocation&>(Expression).GetArgument().Get();
	return Argument != nullptr && Argument->GetNodeType() == VerseInc::EAstNodeType::Invoke_MakeTuple
		&& static_cast<const VerseInc::CExprMakeTuple&>(*Argument).GetSubExprs().IsEmpty();
}

void SuperTypesQuery(IQueryContext& Context, TOutputHandle<FSuperTypes> OutHandle, TQueryHandle<FDesugaredProject> Project, TQueryHandle<FDefinition> Class)
{
	const FDefinition& Declaration = *Class.Get();
	if (IsBuiltIn(Declaration) && Declaration.BuiltIn.Get()->Kind == EDefinitionKind::Class)
	{
		FSuperTypes BuiltInResult;
		BuiltInResult.Kind = ESuperTypesKind::Analyzed;
		BuiltInResult.SuperClass = MakeBuiltInSuperClass(Context, *Context.Execute(BuiltInTableQuery).Get(), *Declaration.BuiltIn.Get());
		OutHandle.Finalize(MoveTemp(BuiltInResult));
		return;
	}

	if (GetScopedMacroCall(Context, Declaration) != nullptr)
	{
		// As CScopedAccessLevelDefinition, a class whose super class is the built-in `scoped` (LegacyScopedAccessLevelType.cpp:16-28)
		const TQueryHandle<FBuiltInDefinition>& ScopedClass = Context.Execute(BuiltInTableQuery).Get()->ScopedClass;
		FSuperTypes ScopedResult;
		ScopedResult.Kind = ESuperTypesKind::Analyzed;
		ScopedResult.SuperClass.Definition = FindLookupDefinition(*Context.Execute(BuiltInTableQuery).Get(), ScopedClass);
		ScopedResult.SuperClass.NegativeType = Context.Execute(ClassTypeQuery, FTypeDefinition{{}, ScopedClass, {}}, true, FTypeVariableSubstitutionList());
		ScopedResult.SuperClass.PositiveType = Context.Execute(ClassTypeQuery, FTypeDefinition{{}, ScopedClass, {}}, false, FTypeVariableSubstitutionList());
		OutHandle.Finalize(MoveTemp(ScopedResult));
		return;
	}

	EClassDefinitionKind ClassKind = EClassDefinitionKind::Class;
	const VerseInc::CExprMacroCall* MacroCall = GetClassMacroCall(Context, Declaration, ClassKind);
	if (MacroCall == nullptr || ClassKind == EClassDefinitionKind::Struct)
	{
		// The super types of a struct are never analyzed (LSA:6237)
		FGlitchList StructGlitches;
		if (MacroCall != nullptr && MacroCall->Clauses().Num() > 1 && MacroCall->Clauses()[0].Exprs().Num() > 0)
		{
			// As the struct branch of AnalyzeClass (LSA:6714-6722): on the first one written
			ReportGlitch(StructGlitches, *MacroCall->Clauses()[0].Exprs()[0], VerseLegacy::EDiagnostic::ErrSemantic_StructSuperType);
		}
		FinalizeWithGlitches(OutHandle, FSuperTypes(), MoveTemp(StructGlitches));
		return;
	}

	FSuperTypes Result;
	Result.Kind = ESuperTypesKind::Analyzed;
	if (MacroCall->Clauses().Num() == 1)
	{
		OutHandle.Finalize(MoveTemp(Result));
		return;
	}

	FFunctionState Function;
	FTypeExpressionScope Scope;
	if (!GetSuperTypeScope(Context, Project, Class, Function, Scope))
	{
		Result.Kind = ESuperTypesKind::NotHandled;
		OutHandle.Finalize(MoveTemp(Result));
		return;
	}

	FGlitchList Glitches;
	Scope.Glitches = &Glitches;

	// As _SuperTypeAvailableAtVersions: of each class that an expression with a version adds, the least of them
	struct FAvailableSuperType
	{
		TQueryHandle<FDefinition> Definition;
		uint64 Version = 0;
	};
	TArray<FAvailableSuperType, TInlineAllocator<4>> AvailableSuperTypes;

	// Of each super interface, the alias its expression names where the alias is of a call of a parametric type, through
	// aliases of the alias: null if the expression is the call. To the legacy compiler each call makes another class
	// (CreateInstantiatedClass), and the uses of one alias name one class.
	TArray<TQueryHandle<FDefinition>, TInlineAllocator<4>> InstanceAliases;

	// Of each super interface: the expression, or what that alias is of, is a call with no argument. The function it calls
	// has no type variable, and the call is what the function returns, made once (SemanticTypeUtils::Instantiate,
	// LegacySemanticTypes.cpp:1094-1097).
	TArray<bool, TInlineAllocator<4>> InstanceThroughCallWithNoArgument;

	// Of each super interface whose expression is a call with no argument: the function it calls, where the body of the
	// function is a call with arguments. That call makes the class, once, and it is what each call of the function is.
	TArray<TQueryHandle<FDefinition>, TInlineAllocator<4>> InstanceFunctions;

	// As the super types task of AnalyzeClass (LSA:6198-6263): each in the order written
	for (const uLang::TSRef<VerseInc::CExpressionBase>& SuperTypeAst : MacroCall->Clauses()[0].Exprs())
	{

		// TODO: the attributes of the expression, which are analyzed from the same scope (LSA:6243-6250)
		FTypeExpression SuperType;
		TQueryHandle<FDefinition> Definition;
		AnalyzeSuperTypeExpression(Context, Project, Scope, *SuperTypeAst, SuperType);
		if (SuperType.Kind == ETypeExpressionKind::NotType)
		{
			// As GetTypeTypes (LSA:6258-6259): what is no type is reported, and is no super type
			ReportExpectedType(Glitches, *SuperTypeAst, SuperType);
			continue;
		}
		if (SuperType.Kind == ETypeExpressionKind::IsType && (IsUnknownType(SuperType.NegativeType) || IsUnknownType(SuperType.PositiveType)))
		{
			// An error, which was reported where it was made: no super type (ETypeTypesTag::Error)
			continue;
		}
		if (SuperType.Kind != ETypeExpressionKind::IsType || !AddSuperType(Context, ClassKind, SuperType, *SuperTypeAst, Result, Glitches, Definition))
		{
			// TODO: an expression that is not handled
			Result = FSuperTypes();
			Result.Kind = ESuperTypesKind::NotHandled;
			AvailableSuperTypes.Reset();
			Glitches = FGlitchList();
			break;
		}

		while (InstanceAliases.Num() < Result.SuperInterfaces.Num())
		{
			TQueryHandle<FDefinition> InstanceAlias;
			for (const FAliasType* AliasType = SuperType.PositiveType.Get()->As<FAliasType>(); AliasType != nullptr; AliasType = AliasType->AliasedType.Get()->As<FAliasType>())
			{
				InstanceAlias = AliasType->Definition.Declaration;
			}
			InstanceAliases.Add(InstanceAlias);

			const VerseInc::CExpressionBase* Written = InstanceAlias.Identity.IsZero() ? SuperTypeAst.Get() : GetAliasedExpression(Context, *InstanceAlias.Get());
			InstanceThroughCallWithNoArgument.Add(Written == nullptr || IsCallWithNoArgument(*Written));

			TQueryHandle<FDefinition> InstanceFunction;
			if (InstanceAlias.Identity.IsZero() && IsCallWithNoArgument(*SuperTypeAst))
			{
				FTypeExpressionScope CallScope = Scope;
				CallScope.Glitches = nullptr;
				const FParametricTypeCall Call = GetParametricTypeCall(Context, Project, CallScope, static_cast<const VerseInc::CExprInvocation&>(*SuperTypeAst));
				const VerseInc::CExpressionBase* Body = Call.bParametricType && !Call.Function.Identity.IsZero() ? GetReturnTypeBody(Context, *Call.Function.Get()) : nullptr;
				if (Body != nullptr && Body->GetNodeType() == VerseInc::EAstNodeType::Invoke_Invocation && !IsCallWithNoArgument(*Body))
				{
					InstanceFunction = Call.Function;
				}
			}
			InstanceFunctions.Add(InstanceFunction);
		}

		// As SetSuperTypeAvailableAtVersion (LSA:6226-6240, LegacySemanticClass.cpp:249-259)
		const FAvailableVersion Version = GetSuperTypeAvailableVersion(Context, *SuperTypeAst);
		if (!Definition.Identity.IsZero() && Version.bHasVersion)
		{
			FAvailableSuperType* Available = AvailableSuperTypes.FindByPredicate([&Definition](const FAvailableSuperType& Candidate) { return Candidate.Definition == Definition; });
			if (Available == nullptr)
			{
				AvailableSuperTypes.Add(FAvailableSuperType{Definition, Version.Version});
			}
			else
			{
				Available->Version = FMath::Min(Available->Version, Version.Version);
			}
		}
	}

	// As GetSuperTypeAvailableAtVersion: by the class, so of one written twice both have the version
	const auto SetAvailableAtVersion = [&AvailableSuperTypes](FSuperType& SuperType)
	{
		const FAvailableSuperType* Available = AvailableSuperTypes.FindByPredicate([&SuperType](const FAvailableSuperType& Candidate) { return Candidate.Definition == SuperType.Definition; });
		SuperType.AvailableAtVersion = Available != nullptr ? Available->Version : 0;
	};
	SetAvailableAtVersion(Result.SuperClass);
	for (FSuperType& SuperInterface : Result.SuperInterfaces)
	{
		SetAvailableAtVersion(SuperInterface);
	}

	// As the Deferred_ValidateCycles task of AnalyzeClass (LSA:6325-6344): an interface that is written twice, once for each
	// time after the first
	// The expression is a call with arguments, which makes a class that is no other super interface
	const auto IsCallWritten = [&InstanceAliases, &InstanceThroughCallWithNoArgument](int32 Index)
	{
		return InstanceAliases[Index].Identity.IsZero() && !InstanceThroughCallWithNoArgument[Index];
	};
	bool bWrittenTwiceNotHandled = false;
	for (int32 Index = 1; Index < Result.SuperInterfaces.Num() && !bWrittenTwiceNotHandled; ++Index)
	{
		const TQueryHandle<FDefinition>& SuperInterface = Result.SuperInterfaces[Index].Definition;
		const bool bInstance = SuperInterface.Get()->Kind == EDeclarationKind::Function;
		bool bWrittenTwice = false;
		for (int32 Earlier = 0; Earlier < Index && !bWrittenTwice && !bWrittenTwiceNotHandled; ++Earlier)
		{
			if (Result.SuperInterfaces[Earlier].Definition != SuperInterface)
			{
				continue;
			}
			bool bEachCallAnotherClass = bInstance;
			if (bInstance)
			{
				// The class of a function with no type variable is one class, as the function is not instantiated
				// (SemanticTypeUtils::Instantiate, LegacySemanticTypes.cpp:1094-1097)
				const FFunctionSignature& Signature = *Context.Execute(FunctionSignatureQuery, Project, SuperInterface).Get();
				if (Signature.Kind != EFunctionSignatureKind::HasSignature)
				{
					// TODO: a parametric type whose signature is not handled (FunctionSignatureQuery)
					bWrittenTwiceNotHandled = true;
					continue;
				}
				bEachCallAnotherClass = !Signature.PositiveType.Get()->TypeVariables.IsEmpty();
			}

			// Two instances of one parametric interface are one class where both are uses of one alias
			bWrittenTwice = !bEachCallAnotherClass || (!InstanceAliases[Index].Identity.IsZero() && InstanceAliases[Earlier] == InstanceAliases[Index]);
			const bool bTwoFunctions = !InstanceFunctions[Index].Identity.IsZero() && !InstanceFunctions[Earlier].Identity.IsZero()
				&& InstanceFunctions[Index] != InstanceFunctions[Earlier];
			if (!bWrittenTwice && !IsCallWritten(Index) && !IsCallWritten(Earlier) && !bTwoFunctions
				&& (InstanceThroughCallWithNoArgument[Index] || InstanceThroughCallWithNoArgument[Earlier]))
			{
				// TODO: an instance that a function with no type variable returns, which is one class by any call of the
				// function: two calls of one function, a function whose body is no call with arguments, and an alias of
				// a call with no argument
				bWrittenTwiceNotHandled = true;
			}
		}
		if (!bWrittenTwice || bWrittenTwiceNotHandled)
		{
			continue;
		}

		uLang::CUTF8String ClassName;
		uLang::CUTF8String InterfaceName = SuperInterface.Get()->Name;
		if (GetClassName(Context, Project, Class, ClassName) && (!bInstance || GetClassName(Context, Project, SuperInterface, InterfaceName)))
		{
			ReportGlitch(Glitches, *MacroCall, VerseLegacy::EDiagnostic::ErrSemantic_RedundantInterfaceInheritance,
				uLang::CUTF8String("%s `%s` redundantly inherits from interface `%s`.", ClassKind == EClassDefinitionKind::Interface ? "interface" : "class", ClassName.AsCString(),
					InterfaceName.AsCString()));
		}
	}

	// As the Deferred_ValidateCycles task of AnalyzeClass (LSA:6351-6362) of a class that names itself: it inherits from
	// itself whichever class the legacy compiler validates first, and has no super types after
	const auto IsItself = [&Class](const FSuperType& SuperType) { return SuperType.Definition == Class; };
	const auto IsAnother = [&Class](const FSuperType& SuperType) { return !SuperType.Definition.Identity.IsZero() && SuperType.Definition != Class; };
	if (!bWrittenTwiceNotHandled && Declaration.Kind != EDeclarationKind::Function && (IsItself(Result.SuperClass) || Result.SuperInterfaces.ContainsByPredicate(IsItself)))
	{
		ReportGlitch(Glitches, *MacroCall, VerseLegacy::EDiagnostic::ErrSemantic_InterfaceOrClassInheritsFromItself,
			uLang::CUTF8String("%s `%s` inherits from itself.", ClassKind == EClassDefinitionKind::Interface ? "interface" : "class", Declaration.Name.AsCString()));
		if (IsAnother(Result.SuperClass) || Result.SuperInterfaces.ContainsByPredicate(IsAnother))
		{
			// TODO: the super types of a class that names itself and another super type. The legacy compiler drops them
			// all here, and a closure it made before, of this class or of one that inherits from it, keeps them
			// (LegacySemanticClass.cpp:122): what the class has and what is inherited through it is by the order of its work.
			Result.Kind = ESuperTypesKind::NotHandled;
		}
		Result.SuperClass = FSuperType();
		Result.SuperInterfaces.Empty();
	}
	if (bWrittenTwiceNotHandled)
	{
		Result = FSuperTypes();
		Result.Kind = ESuperTypesKind::NotHandled;
		Glitches = FGlitchList();
	}

	// Any other class that inherits from itself keeps the super types written. The legacy compiler drops those of the class
	// of a ring that it validates first, which is its order of work: InheritanceClosureQuery says which classes inherit from
	// themselves, and their readers answer not handled.
	FinalizeWithGlitches(OutHandle, MoveTemp(Result), MoveTemp(Glitches));
}

void InheritanceClosureQuery(IQueryContext& Context, TOutputHandle<FInheritanceClosure> OutHandle, TQueryHandle<FDesugaredProject> Project, TQueryHandle<FDefinition> Class)
{
	FInheritanceClosure Result;

	// As GetOrComputeInheritanceClosure (LegacySemanticClass.cpp:124-181)
	TArray<FClassAtVersion, TInlineAllocator<8>> Pending;
	TOffsetArray<FClassAtVersion>& Seen = Result.OriginalAndInherited;

	const auto VisitClass = [&Context, &Project, &Pending, &Result](const TQueryHandle<FDefinition>& Visited, uint64 AvailableAtVersion)
	{
		const FSuperTypes& SuperTypes = *Context.Execute(SuperTypesQuery, Project, Visited).Get();
		if (SuperTypes.Kind == ESuperTypesKind::NotHandled)
		{
			// TODO: what a class inherits through a super type list that is not handled (SuperTypesQuery)
			Result.bNotHandled = true;
			return;
		}

		// As GetSuperTypeAvailableAtVersion of each: what SuperTypesQuery has of it
		if (!SuperTypes.SuperClass.Definition.Identity.IsZero())
		{
			Pending.Add(FClassAtVersion{SuperTypes.SuperClass.Definition, FMath::Max(SuperTypes.SuperClass.AvailableAtVersion, AvailableAtVersion)});
		}
		for (const FSuperType& SuperInterface : SuperTypes.SuperInterfaces)
		{
			Pending.Add(FClassAtVersion{SuperInterface.Definition, FMath::Max(SuperInterface.AvailableAtVersion, AvailableAtVersion)});
		}
	};

	Seen.Add(FClassAtVersion{Class, 0});
	VisitClass(Class, 0);

	while (!Pending.IsEmpty())
	{
		const FClassAtVersion Current = Pending.Pop(EAllowShrinking::No);
		if (Current.Class == Class)
		{
			Seen.SetNum(1);
			Result.bCyclic = true;
			Result.bNotHandled = false;
			break;
		}

		if (FClassAtVersion* Existing = Seen.FindByPredicate([&Current](const FClassAtVersion& In) { return In.Class == Current.Class; }))
		{
			// "If we've already seen this class at a version <= this one, we can just skip it all"
			if (Current.AvailableAtVersion >= Existing->AvailableAtVersion)
			{
				continue;
			}

			// "Update the current min version and recurse back into the class under this new version"
			Existing->AvailableAtVersion = Current.AvailableAtVersion;
		}
		else
		{
			Seen.Add(Current);
		}

		VisitClass(Current.Class, Current.AvailableAtVersion);
	}

	Algo::StableSortBy(Seen, &FClassAtVersion::AvailableAtVersion);

	// This class does not inherit from itself, so no class it inherits from asks for its closure
	for (int32 Index = 1; Index < Seen.Num(); ++Index)
	{
		if (Context.Execute(InheritanceClosureQuery, Project, Seen[Index].Class).Get()->bCyclic)
		{
			// TODO: what a class inherits through a class that inherits from itself. The legacy compiler drops the super
			// types of the class of a ring that it validates first (LSA:6359-6362), and a closure it made before keeps
			// them (LegacySemanticClass.cpp:122): the answer is by the order of its work.
			Seen.SetNum(1);
			Result.bNotHandled = true;
			break;
		}
	}

	// TODO: the class of a parametric type that inherits from an instance of itself is reported nothing of. The instance is
	// another class than this one to the legacy compiler (LegacySemanticClass.cpp:152), whose walk goes on through it and
	// whose closure has an entry for each instance. Waits for the instances on the walk.
	FGlitchList Glitches;
	if (Result.bCyclic && Class.Get()->Kind != EDeclarationKind::Function)
	{
		// As the Deferred_ValidateCycles task of AnalyzeClass (LSA:6351-6358), of each class that inherits from itself. The
		// legacy compiler reports the first class of a ring that it validates, whose super types it then drops.
		EClassDefinitionKind ClassKind = EClassDefinitionKind::Class;
		const VerseInc::CExprMacroCall* MacroCall = GetClassMacroCall(Context, *Class.Get(), ClassKind);
		check(MacroCall != nullptr);
		ReportGlitch(Glitches, *MacroCall, VerseLegacy::EDiagnostic::ErrSemantic_InterfaceOrClassInheritsFromItself,
			uLang::CUTF8String("%s `%s` inherits from itself.", ClassKind == EClassDefinitionKind::Interface ? "interface" : "class", Class.Get()->Name.AsCString()));
	}
	FinalizeWithGlitches(OutHandle, MoveTemp(Result), MoveTemp(Glitches));
}

TConstArrayView<FClassAtVersion> GetInheritanceClosureAtVersion(const FInheritanceClosure& Closure, uint64 UploadedAtFNVersion)
{
	// "Since the closure is sorted by version, we just return the head of the array up to (and including) the specified version"
	const TConstArrayView<FClassAtVersion> Entries(Closure.OriginalAndInherited);
	return Entries.Left(Algo::UpperBoundBy(Entries, UploadedAtFNVersion, &FClassAtVersion::AvailableAtVersion));
}

namespace
{
// One walk over a class and what it inherits, as with one CVisitSet of the legacy compiler
struct FClassWalk
{
	IQueryContext& Context;
	const TQueryHandle<FDesugaredProject>& Project;
	const uLang::CUTF8String& Name;

	// As ContextVersion of CClass::FindInstanceMember: a super type of a later version is not walked
	uint64 ContextVersion;

	FClassDefinitions& Result;

	// As the classes TryMarkVisited has marked: a class is entered once, so a ring of classes ends
	TArray<TQueryHandle<FDefinition>> Visited;

	// The walk has asked for the super types of a class that inherits from itself
	bool bPastCyclicClass = false;

	bool TryMarkVisited(const TQueryHandle<FDefinition>& Class)
	{
		if (Visited.Contains(Class))
		{
			return false;
		}
		Visited.Add(Class);
		return true;
	}

	// As CLogicalScope::FindDefinitions of the class with the origin Original: what its name map has of the name
	void FindOwnDefinitions(const TQueryHandle<FDefinition>& Class)
	{
		for (const FTypeMember& Member : Context.Execute(TypeMemberQuery, Class, Name).Get()->Members)
		{
			if (Member.bNotHandled)
			{
				Result.Kind = EClassDefinitionsKind::Member;
			}
			if (bPastCyclicClass)
			{
				// TODO: the members a class inherits through a class that inherits from itself, whose super types the legacy
				// compiler drops of the class of a ring that it validates first, in the order of its work (LSA:6351-6363)
				Result.Kind = EClassDefinitionsKind::SuperType;
			}
			Result.Definitions.Add(FClassDefinition{Member.Definition, Class});
		}
	}

	// Null where the list is not handled: the walk then is not either
	const FSuperTypes* GetSuperTypes(const TQueryHandle<FDefinition>& Class)
	{
		const FSuperTypes& SuperTypes = *Context.Execute(SuperTypesQuery, Project, Class).Get();
		if (SuperTypes.Kind == ESuperTypesKind::NotHandled)
		{
			Result.Kind = EClassDefinitionsKind::SuperType;
			return nullptr;
		}
		if (Context.Execute(InheritanceClosureQuery, Project, Class).Get()->bCyclic)
		{
			// The walk goes on: a name that no class after this one has is found in none of them, whichever are dropped
			bPastCyclicClass = true;
		}
		return &SuperTypes;
	}

	// As CClass::FindInstanceMember (LegacySemanticClass.cpp:670-729). bOriginal: the origin is not Inherited.
	void FindInstanceMember(const TQueryHandle<FDefinition>& Class, bool bOriginal)
	{
		if (bOriginal)
		{
			if (!TryMarkVisited(Class))
			{
				return;
			}
			FindOwnDefinitions(Class);
		}

		// The super class chain: the definitions of each class
		TArray<const FSuperTypes*, TInlineAllocator<8>> Chain;
		const FSuperTypes* SuperTypes = GetSuperTypes(Class);
		while (SuperTypes != nullptr)
		{
			Chain.Add(SuperTypes);

			// As GetAvailableSuperclass
			const TQueryHandle<FDefinition>& SuperClass = SuperTypes->SuperClass.Definition;
			if (SuperClass.Identity.IsZero() || SuperTypes->SuperClass.AvailableAtVersion > ContextVersion || !TryMarkVisited(SuperClass))
			{
				break;
			}
			FindOwnDefinitions(SuperClass);
			SuperTypes = GetSuperTypes(SuperClass);
		}

		// The same chain again: the interfaces of each class, each with what it inherits before the next
		for (const FSuperTypes* ChainSuperTypes : Chain)
		{
			for (const FSuperType& SuperInterface : ChainSuperTypes->SuperInterfaces)
			{
				// As IsSuperTypeAvailable
				if (SuperInterface.AvailableAtVersion <= ContextVersion)
				{
					FindInstanceMember(SuperInterface.Definition, true);
				}
			}
		}
	}
};
} // namespace

ESubtype InheritsFrom(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FDefinition>& Class, const TQueryHandle<FDefinition>& SuperType)
{
	if (Class == SuperType)
	{
		return ESubtype::Yes;
	}

	const FInheritanceClosure& Closure = *Context.Execute(InheritanceClosureQuery, Project, Class).Get();
	if (Closure.bNotHandled || Closure.bCyclic)
	{
		// TODO: what the class inherits through a super type list that is not handled (SuperTypesQuery), and what a class
		// that inherits from itself or from such a class does, which is by the order of the legacy compiler's work
		// (InheritanceClosureQuery)
		return ESubtype::NotHandled;
	}
	return Closure.OriginalAndInherited.ContainsByPredicate([&SuperType](const FClassAtVersion& In) { return In.Class == SuperType; }) ? ESubtype::Yes : ESubtype::No;
}

ESubtype IsSubtypeOf(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FDefinition>& Class, const TQueryHandle<FDefinition>& SuperType)
{
	if (!(Class == SuperType) && SuperType.Get()->Kind == EDeclarationKind::Function)
	{
		// The closure has the classes themselves (LegacySemanticClass.cpp:104-110): what inherits from a parametric type
		// inherits from an instance of it, which is another class than the one its members are found in
		return ESubtype::No;
	}
	return InheritsFrom(Context, Project, Class, SuperType);
}

bool InheritsThroughInstance(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FDefinition>& Class, const TQueryHandle<FDefinition>& SuperType)
{
	for (const FClassAtVersion& Inherited : Context.Execute(InheritanceClosureQuery, Project, Class).Get()->OriginalAndInherited)
	{
		if (!(Inherited.Class == Class) && Inherited.Class.Get()->Kind == EDeclarationKind::Function && InheritsFrom(Context, Project, Inherited.Class, SuperType) != ESubtype::No)
		{
			return true;
		}
	}
	return false;
}

void ClassDefinitionsQuery(IQueryContext& Context, TOutputHandle<FClassDefinitions> OutHandle, TQueryHandle<FDesugaredProject> Project, TQueryHandle<FDefinition> Class, uLang::CUTF8String Name,
	uint64 ContextVersion)
{
	// As CClass::FindDefinitions (LegacySemanticClass.cpp:638-646) of a class the walk outwards has marked (Scope.cpp:543): its
	// own definitions, then FindInstanceMember with the origin Inherited
	FClassDefinitions Result;
	FClassWalk Walk{Context, Project, Name, ContextVersion, Result};
	Walk.Visited.Add(Class);
	Walk.FindOwnDefinitions(Class);
	Walk.FindInstanceMember(Class, false);

	// Nothing is dropped here of what a definition found before overrides (TryMarkOverriddenAndConstrainedDefinitionsVisited,
	// Def.h:164-186): the override links read this walk (OverrideLinksQuery), and a lookup drops by them (FindDefinitions). A
	// definition overrides one of a class its own class inherits from, so with the name in no two such classes nothing is.
	for (int32 Index = 0; Index < Result.Definitions.Num() && Result.Kind == EClassDefinitionsKind::Found; ++Index)
	{
		for (int32 OtherIndex = 0; OtherIndex < Index; ++OtherIndex)
		{
			const TQueryHandle<FDefinition>& Member = Result.Definitions[Index].Class;
			const TQueryHandle<FDefinition>& Other = Result.Definitions[OtherIndex].Class;
			if (!(Member == Other) && (InheritsFrom(Context, Project, Member, Other) != ESubtype::No || InheritsFrom(Context, Project, Other, Member) != ESubtype::No))
			{
				Result.Kind = EClassDefinitionsKind::Override;
				break;
			}
		}
	}

	if (Result.Kind == EClassDefinitionsKind::SuperType || Result.Kind == EClassDefinitionsKind::Member)
	{
		// The walk did not come to every class
		Result.Definitions.Empty();
	}
	OutHandle.Finalize(MoveTemp(Result));
}
