// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Compiler/GlitchQueries.h"

#include "Compiler/AccessLevelQueries.h"
#include "Compiler/Ast/Expression.h"
#include "Compiler/AttributeValidationQueries.h"
#include "Compiler/BlockClauseQueries.h"
#include "Compiler/ClassValidationQueries.h"
#include "Compiler/CompatConstraintQueries.h"
#include "Compiler/CompatConstraintValidationQueries.h"
#include "Compiler/DataDefinitionQueries.h"
#include "Compiler/DataDefinitionValidationQueries.h"
#include "Compiler/DeclarationQueries.h"
#include "Compiler/DefinitionConflictQueries.h"
#include "Compiler/DefinitionNameQueries.h"
#include "Compiler/DependencyValidationQueries.h"
#include "Compiler/FunctionBodyQueries.h"
#include "Compiler/FunctionDefinitionValidationQueries.h"
#include "Compiler/FunctionSignatureQueries.h"
#include "Compiler/ModuleQueries.h"
#include "Compiler/OverrideLinkQueries.h"
#include "Compiler/OverrideValidationQueries.h"
#include "Compiler/ParameterDefaultQueries.h"
#include "Compiler/PersistableValidationQueries.h"
#include "Compiler/ScopeQueries.h"
#include "Compiler/SpecifierQueries.h"
#include "Compiler/TypeDeclarationQueries.h"
#include "Compiler/TypeExpressionQueries.h"
#include "Compiler/TypeMacroDefaultQueries.h"
#include "Compiler/TypePositionValueQueries.h"
#include "Compiler/TypeScopeQueries.h"
#include "Compiler/UnionQueries.h"
#include "Compiler/UseValidationQueries.h"
#include "Compiler/UsingOperandQueries.h"
#include "Compiler/UsingQueries.h"
#include "QueryEngine/QueryRegistry.h"

#include "Templates/UnrealTemplate.h"

#include "uLang/Common/Text/TextRange.h"
#include "Compiler/Legacy/Syntax/VstNode.h"

// 1 - initial version
// 2 - reads what desugaring reported from each member
// 3 - takes the scope of the snippet
// 4 - has the glitches of the members of the bodies of `module{..}` definitions
// 5 - takes the project, which the value of a data definition is analyzed in
// 6 - has the glitches of the values of the data members of classes, structs and interfaces
// 7 - a glitch reported with no message has the diagnostic's own text
// 8 - has the glitches of the bodies of functions and methods
// 9 - has the glitches of the value domain and the type of each data definition and of the signature of each function
// 10 - has the glitches of each type alias and of the type expression of its value
// 11 - has the glitches of the specifiers of each class, struct and interface
// 12 - has the glitches of the override links of the members of each class, struct and interface
// 13 - has the glitches of each `using`, module alias and `module{..}` definition
// 14 - has the glitches of the name of each definition and of the definitions it conflicts with
// 15 - has the glitches of the super types of each class and interface
// 16 - has the glitches of the members of each class, struct and interface across its super types
// 17 - has the glitches of the attributes of each definition
// 18 - has the glitches of the dependencies of each definition
// 19 - has the glitches of each member of a snippet, of the body of a `module{..}` and of a class that is no definition
// 20 - has the glitches of each definition against what it overrides
// 21 - has the glitch of each class and interface that inherits from itself
// 22 - has the glitches of each persistable class and struct
// 23 - has the glitches of each data definition that its type and its value do not report
// 24 - has the glitches of the access level of each definition and module, of who can write each `var`, of each scoped level
//      and of each `scoped{..}` among the attributes of a definition
// 25 - has the glitches of each class and interface against its super types
// 26 - has the glitches of the form of the left side of each member of a class, and of the qualifier of each definition's name
// 27 - has the glitches of each function against the specifiers it has: its body, its return type, its effects and where it is
// 30 - has the glitches of the parts of the checks of a definition's attributes that are made where another part is not, and
//      of the attributes of each `using`
// 32 - the glitches of the level of a module are not asked where its first explicit definition is not known
// 33 - has the glitches of the checks of each use of a name in a definition and in a `using`
// 34 - has the glitches of the arguments of an attribute, of a definition and of a `using`
// 35 - has the uses the analysis of each member tracked
// 36 - has the glitches of the value domain and the types of each variant of a union
// 37 - has the glitches of the specifiers and of the checks of each union
// 38 - has the glitches of each value written where data, a function or a type alias expects a type
// 39 - has the glitches of the default of each parameter of a function
// 40 - has the glitches of each `block{..}` that is a member of a module, snippet, class, struct or interface
// 41 - has the checks of values in type positions, of parameter defaults and of block clauses that are not made
// 42 - has the check of values in the value domain of each variant of a union
// 43 - has the name check of a declaration that is no definition
// 44 - has what the definitions under the compat constraint roots report of a definition they constrain
// 45 - has the check of values in type positions of each class, struct and interface, for its super types
// 46 - has what TypeMembersQuery reports of the members of each enum
// 47 - has a check that is not made for each function whose body is not analyzed
// 48 - lists a check of the compat constraints of a definition that is not made
// 49 - lists the super types of a class that are not analyzed
// 50 - lists the name, qualifier, conflict and dependency checks of a definition that are not made
// 51 - lists each validation of a function, of data, of a `using`, of a class, of a union, of an override and of the
// uses of a definition that has a part that is not made
// 52 - has the glitches of the default of each parameter of the function of a `type{..}` in the type of data, a function, a
//      type alias and a class
// 53 - lists the value of data that is not analyzed
// 54 - has the glitches of the operand of a `using` that is analyzed as an expression
static constexpr uint32 GSnippetGlitchesQueryVersion = 54;

static void RegisterGlitchQueries(IQuerySession& Session)
{
	FQueryRegistration& SnippetGlitches = Session.RegisterQuery(&SnippetGlitchesQuery, "SnippetGlitchesQuery")
		.AddVersion(GSnippetGlitchesQueryVersion);
	AddTypeDeclarationWords(SnippetGlitches);
	AddAccessLevelAnalysis(SnippetGlitches);
}
static const FQueryRegistrar GGlitchQueriesRegistrar(&RegisterGlitchQueries);

void ReportGlitch(FGlitchList& List, const VerseInc::CExpressionBase& Node, VerseLegacy::EDiagnostic Id, uLang::CUTF8String Message)
{
	FGlitch& Glitch = List.Glitches.AddDefaulted_GetRef();
	Glitch.Id = static_cast<uint16>(Id);
	Glitch.Message = MoveTemp(Message);
	Glitch.Node = Node.GetMappedVstNode();
}

void Append(FGlitchList& List, const FGlitchList& Other)
{
	List.Glitches.Append(Other.Glitches);
	List.Uses.Append(Other.Uses);
}

void RemoveDeprecatedUses(FGlitchList& List, int32 First)
{
	for (int32 Index = List.Uses.Num() - 1; Index >= First; --Index)
	{
		if (List.Uses[Index].Kind != ETrackedUse::Experimental)
		{
			List.Uses.RemoveAt(Index);
		}
	}
}

bool HasError(const FGlitchList& List)
{
	return List.Glitches.ContainsByPredicate([](const FGlitch& Glitch)
	{
		return VerseLegacy::GetDiagnosticInfo(static_cast<VerseLegacy::EDiagnostic>(Glitch.Id)).Severity == VerseLegacy::EDiagnosticSeverity::Error;
	});
}

// The glitch with the place of its node in the text, as SGlitchLocus of the legacy compiler. Opens the node's Vst.
static FGlitchRecord LocateGlitch(const FGlitch& Glitch)
{
	FGlitchRecord Record;
	Record.Id = Glitch.Id;
	// As SGlitchResult with no message
	Record.Message = Glitch.Message.IsEmpty() ? uLang::CUTF8String(VerseLegacy::GetDiagnosticInfo(static_cast<VerseLegacy::EDiagnostic>(Glitch.Id)).Description) : uLang::CUTF8String(Glitch.Message);
	if (const VerseLegacy::Verse::Vst::Node* VstNode = Glitch.Node.Get())
	{
		const uLang::STextRange Range = VstNode->Whence();
		Record.SnippetPath = VstNode->GetSnippetPath();
		Record.BeginRow = Range.BeginRow();
		Record.BeginColumn = Range.BeginColumn();
		Record.EndRow = Range.EndRow();
		Record.EndColumn = Range.EndColumn();
	}
	return Record;
}

void SnippetGlitchesQuery(IQueryContext& Context, TOutputHandle<FSnippetGlitches> OutHandle, TQueryHandle<FDesugaredProject> Project, TQueryHandle<FDesugaredSnippet> Snippet,
	TLazyQueryHandle<FScope> Scope)
{
	const FDesugaredSnippet* Desugared = Snippet.Get();

	FSnippetGlitches Result;
	Result.Glitches = Desugared->Glitches;
	for (const TQueryHandle<FDesugaredMember>& Member : Desugared->Members)
	{
		if (const FDesugarGlitches* Glitches = Member.GetMetadataHandle<FDesugarGlitches>().Get())
		{
			Result.Glitches.Append(Glitches->Glitches);
		}
	}

	// The data definitions, functions and type aliases: those of the modules, and the members of their classes, structs and
	// interfaces, the class of a parametric type too
	TArray<TQueryHandle<FDefinition>> Definitions;
	TArray<TQueryHandle<FDefinition>> Classes;
	TArray<TQueryHandle<FDefinition>> Unions;
	TArray<TQueryHandle<FDefinition>> Enumerations;
	TArray<TQueryHandle<FDefinition>> ModuleReferences;

	// Every definition that is no local, for the checks of a definition: those of the modules, the members of their classes,
	// structs and interfaces, the enumerators, and the parameters and type variables of the functions and methods
	// TODO: a type, a `module{..}` and an `import` in the body of a class, which TypeMembersQuery reports and does not list
	TArray<TQueryHandle<FDefinition>> Checked;
	const auto AddChecked = [&Context, &Checked](const TQueryHandle<FDefinition>& Definition)
	{
		Checked.Add(Definition);
		if (Definition.Get()->Kind == EDeclarationKind::Function)
		{
			for (const FFunctionMember& Member : Context.Execute(FunctionMembersQuery, Definition).Get()->Members)
			{
				Checked.Add(Member.Definition);
			}
		}
	};

	const TArray<TQueryHandle<FDefinition>> Declarations = GetDeclarationsWithBodies(Context, Context.Execute(SnippetDeclarationsQuery, Snippet, Scope));
	for (const TQueryHandle<FDefinition>& Declaration : Declarations)
	{
		if (Declaration.Get()->Kind == EDeclarationKind::Using || Declaration.Get()->Kind == EDeclarationKind::Import || Declaration.Get()->Kind == EDeclarationKind::Module)
		{
			ModuleReferences.Add(Declaration);
		}

		const EDeclarationKind DeclarationKind = Declaration.Get()->Kind;
		if (DeclarationKind != EDeclarationKind::NotADefinition && DeclarationKind != EDeclarationKind::NotDefinable && DeclarationKind != EDeclarationKind::Using
			&& DeclarationKind != EDeclarationKind::Block && DeclarationKind != EDeclarationKind::AssertKeep)
		{
			AddChecked(Declaration);
		}
		for (const FTypeMember& Member : Context.Execute(TypeMembersQuery, Declaration).Get()->Members)
		{
			AddChecked(Member.Definition);
		}

		if (Declaration.Get()->Kind == EDeclarationKind::Data)
		{
			Definitions.Add(Declaration);
			continue;
		}

		EDefinitionKind DefinitionKind = EDefinitionKind::Data;
		if (GetDefinitionKind(Context, *Declaration.Get(), DefinitionKind) && DefinitionKind == EDefinitionKind::TypeAlias)
		{
			Definitions.Add(Declaration);
			continue;
		}
		if (Declaration.Get()->Kind == EDeclarationKind::Function)
		{
			Definitions.Add(Declaration);
		}

		EClassDefinitionKind ClassKind = EClassDefinitionKind::Class;
		if (GetClassMacroCall(Context, *Declaration.Get(), ClassKind) != nullptr)
		{
			Classes.Add(Declaration);
		}
		else if (GetUnionMacroCall(Context, *Declaration.Get()) != nullptr)
		{
			Unions.Add(Declaration);
		}
		else if (GetEnumMacroCall(Context, *Declaration.Get()) != nullptr)
		{
			Enumerations.Add(Declaration);
		}

		// None of a definition that makes no class
		for (const FTypeMember& Member : Context.Execute(TypeMembersQuery, Declaration).Get()->Members)
		{
			const EDeclarationKind Kind = Member.Definition.Get()->Kind;
			if (!Member.bNotHandled && (Kind == EDeclarationKind::Data || Kind == EDeclarationKind::Function))
			{
				Definitions.Add(Member.Definition);
			}
		}
	}

	const auto AddGlitches = [&Result](const FGlitchList* List)
	{
		if (List != nullptr)
		{
			for (const FGlitch& Glitch : List->Glitches)
			{
				Result.Glitches.Add(LocateGlitch(Glitch));
			}
			Result.Uses.Append(List->Uses);
		}
	};

	const auto AddNotHandled = [&Result](const TQueryHandle<FDefinition>& Declaration, const char* What)
	{
		FNotHandledCheck& NotHandled = Result.NotHandled.AddDefaulted_GetRef();
		NotHandled.What = What;
		if (const VerseLegacy::Verse::Vst::Node* VstNode = Declaration.Get()->Node.Get()->GetMappedVstNode().Get())
		{
			NotHandled.Row = VstNode->Whence().BeginRow();
			NotHandled.Column = VstNode->Whence().BeginColumn();
		}
	};

	// The glitches of the parts of Check that are made, and whether it has one that is not
	const auto AddCheck = [&AddGlitches, &AddNotHandled](const TQueryHandle<FDefinitionValidation>& Check, const TQueryHandle<FDefinition>& Declaration, const char* What)
	{
		AddGlitches(Check.GetMetadataHandle<FGlitchList>().Get());
		if (Check.Get()->bNotHandled)
		{
			AddNotHandled(Declaration, What);
		}
	};
	// Those of the kind of the definition: a function, a type alias or data
	struct FDefinitionQueries
	{
		TQueryHandle<FDefinitionValidation> TypePositionValues;
		TQueryHandle<FFunctionSignature> Signature;
		TQueryHandle<FFunctionBody> Body;
		TQueryHandle<FDefinitionValidation> FunctionValidation;
		TQueryHandle<FDefinitionValidation> ParameterDefaults;
		TQueryHandle<FDeclaredType> Declared;
		TQueryHandle<FDataDefinitionType> Type;
		TQueryHandle<FDataDefinitionValue> Value;
		TQueryHandle<FDefinitionValidation> DataValidation;
		TQueryHandle<FDefinitionValidation> TypeMacroDefaults;
	};
	TArray<FDefinitionQueries> DefinitionQueries;
	DefinitionQueries.Reserve(Definitions.Num());
	for (const TQueryHandle<FDefinition>& Definition : Definitions)
	{
		FDefinitionQueries& Queries = DefinitionQueries.AddDefaulted_GetRef();
		Queries.TypePositionValues = Context.ExecuteAndDemand(TypePositionValuesQuery, Project, Definition);
		if (Definition.Get()->Kind == EDeclarationKind::Function)
		{
			Queries.Signature = Context.ExecuteAndDemand(FunctionSignatureQuery, Project, Definition);
			Queries.Body = Context.ExecuteAndDemand(FunctionBodyQuery, Project, Definition);
			Queries.FunctionValidation = Context.ExecuteAndDemand(FunctionDefinitionValidationQuery, Project, Definition);
			Queries.ParameterDefaults = Context.ExecuteAndDemand(ParameterDefaultsQuery, Project, Definition);
		}
		else if (Definition.Get()->Kind != EDeclarationKind::Data)
		{
			Queries.Declared = Context.ExecuteAndDemand(DeclaredTypeQuery, Project, Definition);
		}
		else
		{
			Queries.Type = Context.ExecuteAndDemand(DataDefinitionTypeQuery, Project, Definition);
			Queries.Value = Context.ExecuteAndDemand(DataDefinitionValueQuery, Project, Definition);
			Queries.DataValidation = Context.ExecuteAndDemand(DataDefinitionValidationQuery, Project, Definition);
		}
		Queries.TypeMacroDefaults = Context.ExecuteAndDemand(TypeMacroDefaultsQuery, Project, Definition);
	}
	for (int32 Index = 0; Index < Definitions.Num(); ++Index)
	{
		const TQueryHandle<FDefinition>& Definition = Definitions[Index];
		const FDefinitionQueries& Queries = DefinitionQueries[Index];

		AddCheck(Queries.TypePositionValues, Definition, "values in type positions");

		if (Definition.Get()->Kind == EDeclarationKind::Function)
		{
			AddGlitches(Queries.Signature.GetMetadataHandle<FGlitchList>().Get());

			// A body that is not analyzed reports nothing. The body of a parametric type is its class or union, with no tree.
			const TQueryHandle<FFunctionBody>& Body = Queries.Body;
			AddGlitches(Body.GetMetadataHandle<FGlitchList>().Get());
			EClassDefinitionKind BodyClassKind = EClassDefinitionKind::Class;
			if (Body.Get()->Kind == EFunctionBodyKind::NotHandled && GetClassMacroCall(Context, *Definition.Get(), BodyClassKind) == nullptr
				&& GetUnionMacroCall(Context, *Definition.Get()) == nullptr)
			{
				AddNotHandled(Definition, "function bodies");
			}

			// Of the checks that are made
			AddCheck(Queries.FunctionValidation, Definition, "function checks");

			AddCheck(Queries.ParameterDefaults, Definition, "parameter defaults");

			// Of the return type, and of the super types of the class of a parametric type
			AddCheck(Queries.TypeMacroDefaults, Definition, "parameter defaults");
			continue;
		}
		if (Definition.Get()->Kind != EDeclarationKind::Data)
		{
			// A type alias
			const TQueryHandle<FDeclaredType>& Declared = Queries.Declared;
			const TQueryHandle<FTypeExpression>& Aliased = Declared.Get()->Aliased;
			if (!Aliased.IsNullOrEmpty())
			{
				AddGlitches(Aliased.GetMetadataHandle<FGlitchList>().Get());
			}
			AddGlitches(Declared.GetMetadataHandle<FGlitchList>().Get());
			AddCheck(Queries.TypeMacroDefaults, Definition, "parameter defaults");
			continue;
		}

		// The value domain is analyzed by a query of its own, whose handle the definition's type has
		const TQueryHandle<FDataDefinitionType>& Type = Queries.Type;
		const TQueryHandle<FTypeExpression>& ValueDomain = Type.Get()->ValueDomain;
		if (!ValueDomain.IsNullOrEmpty())
		{
			AddGlitches(ValueDomain.GetMetadataHandle<FGlitchList>().Get());
		}
		AddGlitches(Type.GetMetadataHandle<FGlitchList>().Get());
		const TQueryHandle<FDataDefinitionValue>& Value = Queries.Value;
		AddGlitches(Value.GetMetadataHandle<FGlitchList>().Get());
		if (Value.Get()->Kind == EDataDefinitionValueKind::NotHandled && HasValue(*Definition.Get()) && GetDataMemberName(*Definition.Get()) != nullptr)
		{
			// A value that is not analyzed reports nothing. Data with no value, and an extension field, have none to analyze.
			AddNotHandled(Definition, "data values");
		}

		// Of the checks that are made
		AddCheck(Queries.DataValidation, Definition, "data checks");

		AddCheck(Queries.TypeMacroDefaults, Definition, "parameter defaults");
	}

	// No definition is constrained in a project with no compat constraint root
	const bool bCompatConstraints = Context.Execute(CompatConstraintRootModulesQuery, Project).Get()->Roots.Num() > 0;

	// A module reports the glitches of each of its parts: those on this definition
	const auto AddGlitchesOn = [&Result](const FGlitchList* List, const SVstNodeRef& Node)
	{
		if (List != nullptr)
		{
			for (const FGlitch& Glitch : List->Glitches)
			{
				if (Glitch.Node.Member == Node.Member && Glitch.Node.Id == Node.Id)
				{
					Result.Glitches.Add(LocateGlitch(Glitch));
				}
			}
		}
	};
	struct FModuleReferenceQueries
	{
		TQueryHandle<FModuleReference> Using;
		TQueryHandle<FUsingAttributeValidation> UsingAttributes;
		TQueryHandle<FDefinitionValidation> UsingUses;
		TQueryHandle<FDefinitionValidation> UsingOperand;
		// Null of an `import` that is no module alias
		TQueryHandle<FModuleReference> Alias;
		TQueryHandle<FModuleParts> Module;
	};
	TArray<FModuleReferenceQueries> ModuleReferenceQueries;
	ModuleReferenceQueries.Reserve(ModuleReferences.Num());
	for (const TQueryHandle<FDefinition>& Definition : ModuleReferences)
	{
		FModuleReferenceQueries& Queries = ModuleReferenceQueries.AddDefaulted_GetRef();
		const FDefinition& Declaration = *Definition.Get();
		if (!IsModuleOrSnippet(*Declaration.Scope.Get()))
		{
			continue;
		}

		if (Declaration.Kind == EDeclarationKind::Using)
		{
			// As UsingScopesQuery asks it
			const TQueryHandle<FScope> UsingScope = Context.Execute(ScopeQuery, MakeScopeSeenFromKey(Declaration.Scope, Declaration.Node));
			Queries.Using = Context.ExecuteAndDemand(UsingQuery, UsingScope, Declaration.Node);
			Queries.UsingAttributes = Context.ExecuteAndDemand(UsingAttributeGlitchesQuery, Project, Definition);
			Queries.UsingUses = Context.ExecuteAndDemand(UsingUseValidationQuery, Project, Definition);
			Queries.UsingOperand = Context.ExecuteAndDemand(UsingOperandQuery, Project, Definition);
		}
		else if (Declaration.Kind == EDeclarationKind::Import)
		{
			EDefinitionKind DefinitionKind = EDefinitionKind::Data;
			if (GetDefinitionKind(Context, Declaration, DefinitionKind) && DefinitionKind == EDefinitionKind::ModuleAlias)
			{
				Queries.Alias = Context.ExecuteAndDemand(ModuleAliasQuery, Definition);
			}
		}
		else if (GetTypeMacroCall(Declaration) != nullptr)
		{
			const FModuleParts& WrittenIn = *GetModule(Declaration).Get();
			Queries.Module = Context.ExecuteAndDemand(ModulePartsQuery, Project, WrittenIn.Root, GetSubmodulePath(WrittenIn.Path, Declaration.Name));
		}
	}
	for (int32 Index = 0; Index < ModuleReferences.Num(); ++Index)
	{
		const TQueryHandle<FDefinition>& Definition = ModuleReferences[Index];
		const FModuleReferenceQueries& Queries = ModuleReferenceQueries[Index];
		const FDefinition& Declaration = *Definition.Get();
		if (!IsModuleOrSnippet(*Declaration.Scope.Get()))
		{
			continue;
		}

		if (Declaration.Kind == EDeclarationKind::Using)
		{
			AddGlitches(Queries.Using.GetMetadataHandle<FGlitchList>().Get());

			// The glitches of the checks that are made
			AddGlitches(Queries.UsingAttributes.GetMetadataHandle<FGlitchList>().Get());
			AddCheck(Queries.UsingUses, Definition, "using uses");
			AddCheck(Queries.UsingOperand, Definition, "using operands");
		}
		else if (Declaration.Kind == EDeclarationKind::Import)
		{
			if (!Queries.Alias.Identity.IsZero())
			{
				AddGlitches(Queries.Alias.GetMetadataHandle<FGlitchList>().Get());
			}
		}
		else if (const VerseInc::CExprMacroCall* MacroCall = GetTypeMacroCall(Declaration))
		{
			const TQueryHandle<FModuleParts>& Module = Queries.Module;
			AddGlitchesOn(Module.GetMetadataHandle<FGlitchList>().Get(), MacroCall->GetMappedVstNode());

			// What the modules that constrain the module report of it, on the definition that is its node
			if (bCompatConstraints)
			{
				const TQueryHandle<FCompatConstraintValidation> Validation =
					Context.Execute(CompatConstraintValidationQuery, Project, Context.Execute(ModuleDefinitionQuery, Project, Module.Get()->Root, Module.Get()->Path));
				AddGlitchesOn(Validation.GetMetadataHandle<FGlitchList>().Get(), MacroCall->GetMappedVstNode());
				if (Validation.Get()->bNotHandled)
				{
					AddNotHandled(Definition, "compat constraints");
				}
			}

			// The level of a module is of the attributes of its first explicit definition. Where which one that is is not
			// known the level is not handled, and reports nothing.
			const FModulePart* NodePart = nullptr;
			if (GetModuleNodePart(*Module.Get(), NodePart) && NodePart != nullptr && NodePart->bExplicitDefinition && NodePart->Definition == Definition)
			{
				AddGlitches(Context.Execute(DefinitionAccessLevelQuery, Project, Context.Execute(ModuleDefinitionQuery, Project, Module.Get()->Root, Module.Get()->Path)).GetMetadataHandle<FGlitchList>().Get());
			}
		}
	}

	// Of the `block{..}` members: those of the modules here, those of a class with it
	TArray<TQueryHandle<FDefinition>> Blocks;
	TArray<TQueryHandle<FDefinitionValidation>> BlockClauses;
	for (const TQueryHandle<FDefinition>& Declaration : Declarations)
	{
		if (Declaration.Get()->Kind == EDeclarationKind::Block)
		{
			Blocks.Add(Declaration);
			BlockClauses.Add(Context.ExecuteAndDemand(BlockClausesQuery, Project, Declaration));
		}
	}
	for (int32 Index = 0; Index < Blocks.Num(); ++Index)
	{
		AddCheck(BlockClauses[Index], Blocks[Index], "block clauses");
	}

	struct FClassQueries
	{
		TQueryHandle<FClassSpecifiers> Specifiers;
		TQueryHandle<FDefinitionValidation> BlockClauses;
		TQueryHandle<FSuperTypes> SuperTypes;
		TQueryHandle<FDefinitionValidation> TypePositionValues;
		TQueryHandle<FDefinitionValidation> TypeMacroDefaults;
		TQueryHandle<FInheritanceClosure> InheritanceClosure;
		TQueryHandle<FTypeMembers> Members;
		TQueryHandle<FDefinitionValidation> MembersValidation;
		TQueryHandle<FDefinitionValidation> SuperTypesValidation;
		TQueryHandle<FDefinitionValidation> PersistableValidation;
	};
	TArray<FClassQueries> ClassQueries;
	ClassQueries.Reserve(Classes.Num());
	for (const TQueryHandle<FDefinition>& Class : Classes)
	{
		FClassQueries& Queries = ClassQueries.AddDefaulted_GetRef();
		Queries.Specifiers = Context.ExecuteAndDemand(ClassSpecifiersQuery, Project, Class);
		Queries.BlockClauses = Context.ExecuteAndDemand(BlockClausesQuery, Project, Class);
		Queries.SuperTypes = Context.ExecuteAndDemand(SuperTypesQuery, Project, Class);
		Queries.TypePositionValues = Context.ExecuteAndDemand(TypePositionValuesQuery, Project, Class);
		if (Class.Get()->Kind != EDeclarationKind::Function)
		{
			Queries.TypeMacroDefaults = Context.ExecuteAndDemand(TypeMacroDefaultsQuery, Project, Class);
		}
		Queries.InheritanceClosure = Context.ExecuteAndDemand(InheritanceClosureQuery, Project, Class);
		Queries.Members = Context.ExecuteAndDemand(TypeMembersQuery, Class);
		Queries.MembersValidation = Context.ExecuteAndDemand(ClassMembersValidationQuery, Project, Class);
		Queries.SuperTypesValidation = Context.ExecuteAndDemand(ClassSuperTypesValidationQuery, Project, Class);
		Queries.PersistableValidation = Context.ExecuteAndDemand(PersistableValidationQuery, Project, Class);
	}
	for (int32 Index = 0; Index < Classes.Num(); ++Index)
	{
		const TQueryHandle<FDefinition>& Class = Classes[Index];
		const FClassQueries& Queries = ClassQueries[Index];

		AddGlitches(Queries.Specifiers.GetMetadataHandle<FGlitchList>().Get());
		AddCheck(Queries.BlockClauses, Class, "block clauses");
		const TQueryHandle<FSuperTypes>& SuperTypes = Queries.SuperTypes;
		AddGlitches(SuperTypes.GetMetadataHandle<FGlitchList>().Get());
		if (SuperTypes.Get()->Kind == ESuperTypesKind::NotHandled)
		{
			AddNotHandled(Class, "super types");
		}
		AddCheck(Queries.TypePositionValues, Class, "values in type positions");
		if (Class.Get()->Kind != EDeclarationKind::Function)
		{
			// Of the super types: the class of a parametric type is asked with its function
			AddCheck(Queries.TypeMacroDefaults, Class, "parameter defaults");
		}
		AddGlitches(Queries.InheritanceClosure.GetMetadataHandle<FGlitchList>().Get());

		// Of the members of its body that are no definition of the class
		AddGlitches(Queries.Members.GetMetadataHandle<FGlitchList>().Get());

		// The override links of its members, once for each name
		TArray<uLang::CUTF8String> Names;
		for (const FTypeMember& Member : Queries.Members.Get()->Members)
		{
			if (Member.bNotHandled || Names.Contains(Member.Name))
			{
				continue;
			}
			Names.Add(Member.Name);

			const TQueryHandle<FOverrideLinks> Links = GetOverrideLinksOfName(Context, Project, Member.Definition);
			if (!Links.Identity.IsZero())
			{
				AddGlitches(Links.GetMetadataHandle<FGlitchList>().Get());
			}
		}

		// Of the parts of the check that were made: one that is not reports nothing
		AddCheck(Queries.MembersValidation, Class, "class member checks");
		AddCheck(Queries.SuperTypesValidation, Class, "class super type checks");
		AddCheck(Queries.PersistableValidation, Class, "persistable checks");
	}

	struct FUnionQueries
	{
		TQueryHandle<FUnionSpecifiers> Specifiers;
		TQueryHandle<FDefinitionValidation> Validation;
		TQueryHandle<FTypeMembers> Members;
	};
	TArray<FUnionQueries> UnionQueries;
	UnionQueries.Reserve(Unions.Num());
	for (const TQueryHandle<FDefinition>& Union : Unions)
	{
		FUnionQueries& Queries = UnionQueries.AddDefaulted_GetRef();
		Queries.Specifiers = Context.ExecuteAndDemand(UnionSpecifiersQuery, Project, Union);
		Queries.Validation = Context.ExecuteAndDemand(UnionValidationQuery, Project, Union);
		Queries.Members = Context.ExecuteAndDemand(TypeMembersQuery, Union);
	}
	for (int32 Index = 0; Index < Unions.Num(); ++Index)
	{
		const TQueryHandle<FDefinition>& Union = Unions[Index];
		const FUnionQueries& Queries = UnionQueries[Index];

		AddGlitches(Queries.Specifiers.GetMetadataHandle<FGlitchList>().Get());

		// Of the parts of the check that were made
		AddCheck(Queries.Validation, Union, "union checks");

		const TConstArrayView<FTypeMember> Members = Queries.Members.Get()->Members;
		TArray<TQueryHandle<FUnionVariantType>> VariantTypes;
		TArray<TQueryHandle<FDefinitionValidation>> VariantTypePositionValues;
		VariantTypes.Reserve(Members.Num());
		VariantTypePositionValues.Reserve(Members.Num());
		for (const FTypeMember& Member : Members)
		{
			VariantTypes.Add(Context.ExecuteAndDemand(UnionVariantTypeQuery, Project, Member.Definition));
			VariantTypePositionValues.Add(Context.ExecuteAndDemand(TypePositionValuesQuery, Project, Member.Definition));
		}
		for (int32 MemberIndex = 0; MemberIndex < Members.Num(); ++MemberIndex)
		{
			const FTypeMember& Member = Members[MemberIndex];

			// The value domain is analyzed by a query of its own, whose handle the variant's type has
			const TQueryHandle<FUnionVariantType>& Type = VariantTypes[MemberIndex];
			AddGlitches(Type.Get()->ValueDomain.GetMetadataHandle<FGlitchList>().Get());
			AddGlitches(Type.GetMetadataHandle<FGlitchList>().Get());

			AddCheck(VariantTypePositionValues[MemberIndex], Member.Definition, "values in type positions");
		}
	}

	TArray<TQueryHandle<FTypeMembers>> EnumerationMembers;
	EnumerationMembers.Reserve(Enumerations.Num());
	for (const TQueryHandle<FDefinition>& Enumeration : Enumerations)
	{
		EnumerationMembers.Add(Context.ExecuteAndDemand(TypeMembersQuery, Enumeration));
	}
	for (const TQueryHandle<FTypeMembers>& Members : EnumerationMembers)
	{
		// Of the members that are no enumerator
		AddGlitches(Members.GetMetadataHandle<FGlitchList>().Get());
	}

	// What DefinitionQuery reports of each member of the snippet and of the bodies of its `module{..}` definitions
	for (const TQueryHandle<FDefinition>& Declaration : Declarations)
	{
		AddGlitches(Declaration.GetMetadataHandle<FGlitchList>().Get());
	}

	// The name of what is no definition, which is checked of a type macro with clauses it does not take
	TArray<TQueryHandle<FDefinitionValidation>> NotDefinableNames;
	for (const TQueryHandle<FDefinition>& Declaration : Declarations)
	{
		if (Declaration.Get()->Kind == EDeclarationKind::NotDefinable)
		{
			NotDefinableNames.Add(Context.ExecuteAndDemand(DefinitionNameQuery, Project, Declaration));
		}
	}
	for (const TQueryHandle<FDefinitionValidation>& Name : NotDefinableNames)
	{
		if (!Name.Get()->bNotHandled)
		{
			AddGlitches(Name.GetMetadataHandle<FGlitchList>().Get());
		}
	}

	// A check that is not made reports nothing
	struct FCheckedQueries
	{
		TQueryHandle<FDefinitionValidation> Name;
		TQueryHandle<FDefinitionValidation> Qualifier;
		TQueryHandle<FDefinitionValidation> Conflicts;
		TQueryHandle<FAttributeValidationResult> AttributeGlitches;
		TQueryHandle<FDefinitionValidation> Dependencies;
		TQueryHandle<FDefinitionValidation> Overrides;
		TQueryHandle<FCompatConstraintValidation> CompatConstraints;
		TQueryHandle<FDefinitionValidation> Uses;
		TQueryHandle<FDefinitionAccessLevel> AccessLevel;
		TQueryHandle<FDefinitionAttributes> Attributes;
		TQueryHandle<FDefinitionAccessLevel> VarAccessLevel;
		// Null of a definition that is no scoped level
		TQueryHandle<FScopedAccessLevelDefinition> ScopedLevel;
	};
	TArray<FCheckedQueries> CheckedQueries;
	CheckedQueries.Reserve(Checked.Num());
	for (const TQueryHandle<FDefinition>& Definition : Checked)
	{
		FCheckedQueries& Queries = CheckedQueries.AddDefaulted_GetRef();
		Queries.Name = Context.ExecuteAndDemand(DefinitionNameQuery, Project, Definition);
		Queries.Qualifier = Context.ExecuteAndDemand(DefinitionQualifierQuery, Project, Definition);
		Queries.Conflicts = Context.ExecuteAndDemand(DefinitionConflictsQuery, Project, Definition);
		Queries.AttributeGlitches = Context.ExecuteAndDemand(DefinitionAttributeGlitchesQuery, Project, Definition);
		Queries.Dependencies = Context.ExecuteAndDemand(DefinitionDependenciesQuery, Project, Definition);
		Queries.Overrides = Context.ExecuteAndDemand(OverrideValidationQuery, Project, Definition);
		if (bCompatConstraints)
		{
			Queries.CompatConstraints = Context.ExecuteAndDemand(CompatConstraintValidationQuery, Project, Definition);
		}
		Queries.Uses = Context.ExecuteAndDemand(DefinitionUseValidationQuery, Project, Definition);

		const FDefinition& Declaration = *Definition.Get();
		if (!IsFunctionMember(Declaration))
		{
			Queries.AccessLevel = Context.ExecuteAndDemand(DefinitionAccessLevelQuery, Project, Definition);
			Queries.Attributes = Context.ExecuteAndDemand(DefinitionAttributesQuery, Project, Definition);
			if (Declaration.Kind == EDeclarationKind::Data && Declaration.bVar)
			{
				Queries.VarAccessLevel = Context.ExecuteAndDemand(DefinitionVarAccessLevelQuery, Project, Definition);
			}
			if (IsScopedLevelDefinition(Context, Declaration))
			{
				Queries.ScopedLevel = Context.ExecuteAndDemand(ScopedAccessLevelDefinitionQuery, Project, Definition);
			}
		}
	}
	for (int32 Index = 0; Index < Checked.Num(); ++Index)
	{
		const TQueryHandle<FDefinition>& Definition = Checked[Index];
		const FCheckedQueries& Queries = CheckedQueries[Index];

		const TQueryHandle<FDefinitionValidation>& Name = Queries.Name;
		if (!Name.Get()->bNotHandled)
		{
			AddGlitches(Name.GetMetadataHandle<FGlitchList>().Get());
		}
		else
		{
			AddNotHandled(Definition, "definition names");
		}

		const TQueryHandle<FDefinitionValidation>& Qualifier = Queries.Qualifier;
		if (!Qualifier.Get()->bNotHandled)
		{
			AddGlitches(Qualifier.GetMetadataHandle<FGlitchList>().Get());
		}
		else
		{
			AddNotHandled(Definition, "definition qualifiers");
		}

		const TQueryHandle<FDefinitionValidation>& Conflicts = Queries.Conflicts;
		if (!Conflicts.Get()->bNotHandled)
		{
			AddGlitches(Conflicts.GetMetadataHandle<FGlitchList>().Get());
		}
		else
		{
			AddNotHandled(Definition, "definition conflicts");
		}

		// The glitches of the parts of the check that are made
		AddGlitches(Queries.AttributeGlitches.GetMetadataHandle<FGlitchList>().Get());

		const TQueryHandle<FDefinitionValidation>& Dependencies = Queries.Dependencies;
		if (!Dependencies.Get()->bNotHandled)
		{
			AddGlitches(Dependencies.GetMetadataHandle<FGlitchList>().Get());
		}
		else
		{
			AddNotHandled(Definition, "definition dependencies");
		}

		// The glitches of the checks that are made
		AddCheck(Queries.Overrides, Definition, "override checks");
		if (bCompatConstraints)
		{
			const TQueryHandle<FCompatConstraintValidation>& Validation = Queries.CompatConstraints;
			AddGlitches(Validation.GetMetadataHandle<FGlitchList>().Get());
			if (Validation.Get()->bNotHandled)
			{
				AddNotHandled(Definition, "compat constraints");
			}
		}
		AddCheck(Queries.Uses, Definition, "definition uses");

		// What the access attributes of the definition report, and each `scoped{..}` among its other attributes. None of a
		// parameter or a type variable, whose attributes are never analyzed.
		const FDefinition& Declaration = *Definition.Get();
		if (!IsFunctionMember(Declaration))
		{
			AddGlitches(Queries.AccessLevel.GetMetadataHandle<FGlitchList>().Get());
			AddGlitches(Queries.Attributes.GetMetadataHandle<FGlitchList>().Get());
			if (Declaration.Kind == EDeclarationKind::Data && Declaration.bVar)
			{
				AddGlitches(Queries.VarAccessLevel.GetMetadataHandle<FGlitchList>().Get());
			}
			if (!Queries.ScopedLevel.Identity.IsZero())
			{
				AddGlitches(Queries.ScopedLevel.GetMetadataHandle<FGlitchList>().Get());
			}
		}
	}

	OutHandle.Finalize(MoveTemp(Result));
}
