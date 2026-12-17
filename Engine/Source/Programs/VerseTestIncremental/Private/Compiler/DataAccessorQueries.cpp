// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Compiler/DataAccessorQueries.h"

#include "Compiler/AccessLevelQueries.h"
#include "Compiler/AnalyzedExpression.h"
#include "Compiler/Ast/Expression.h"
#include "Compiler/AttributeArgumentQueries.h"
#include "Compiler/BuildQueries.h"
#include "Compiler/BuiltInQueries.h"
#include "Compiler/DataDefinitionQueries.h"
#include "Compiler/DeclarationQueries.h"
#include "Compiler/DefinitionTypeQueries.h"
#include "Compiler/EffectSet.h"
#include "Compiler/ExpressionAnalysis.h"
#include "Compiler/FunctionSignatureQueries.h"
#include "Compiler/GlitchQueries.h"
#include "Compiler/IdentifierQueries.h"
#include "Compiler/ModuleQueries.h"
#include "Compiler/OverrideLinkQueries.h"
#include "Compiler/ScopeQueries.h"
#include "Compiler/SpecifierQueries.h"
#include "Compiler/TypeDeclarationQueries.h"
#include "Compiler/TypeQueries.h"
#include "Compiler/TypeRelations.h"
#include "Compiler/TypeScopeQueries.h"
#include "QueryEngine/OffsetPtr.h"
#include "QueryEngine/QueryRegistry.h"

#include "Containers/Array.h"
#include "Misc/AssertionMacros.h"
#include "Templates/UnrealTemplate.h"

#include "uLang/Common/Containers/Map.h"
#include "uLang/Common/Text/UTF8String.h"
#include "uLang/Common/Text/UTF8StringBuilder.h"
#include "Compiler/Legacy/Diagnostics/Glitch.h"
#include "Compiler/Legacy/Parser/ReservedSymbols.h"

// LSA: Legacy/SemanticAnalyzer/LegacySemanticAnalyzer.cpp

// 1 - initial version
// 2 - the accessors a level of the type requires, which the legacy compiler marks as accessors of a class `var`
// 3 - a getter and a setter of different levels no longer share one error
// 4 - `remover(..)`, which a `var` with a map in its type requires; an accessor names a function whose first parameter is
//     `:accessor`, with one overload for a level and none for a level the type does not have; an overload with no
//     parameter is passed over; a weak map supports no accessors
static constexpr uint32 GDataAccessorsQueryVersion = 4;

// 1 - initial version
static constexpr uint32 GProjectAccessorVarsQueryVersion = 1;

// 1 - initial version
static constexpr uint32 GAccessorOfClassVarQueryVersion = 1;

struct FDataAccessorWords
{
	static constexpr bool bUsesPackedSerializer = true;

	// `external`, `type`
	FOffsetString ExternalMacro;
	FOffsetString TypeMacro;

	FMacroWords MacroWords;

	// The enumeration that is the first parameter of an accessor: its module and its name
	FOffsetString AccessorModulePath;
	FOffsetString AccessorName;
};
NESS_REFLECT_STRUCT(, FDataAccessorWords, void, ExternalMacro, TypeMacro, MacroWords, AccessorModulePath, AccessorName);

static FDataAccessorWords MakeDataAccessorWords()
{
	FDataAccessorWords Words;
	Words.ExternalMacro = uLang::CUTF8String(VerseLegacy::GetReservedSymbol(VerseLegacy::EReservedSymbol::External));
	Words.TypeMacro = uLang::CUTF8String(VerseLegacy::GetReservedSymbol(VerseLegacy::EReservedSymbol::Type));
	Words.MacroWords = MakeMacroWords();
	Words.AccessorModulePath = "/Verse.org/Verse";
	Words.AccessorName = "accessor";
	return Words;
}

static void RegisterDataAccessorQueries(IQuerySession& Session)
{
	// For the relations of the types and their code
	FQueryRegistration& Registration = Session.RegisterQuery(&DataAccessorsQuery, "DataAccessorsQuery")
		.AddVersion(GDataAccessorsQueryVersion);
	AddExpressionAnalysis(Registration);

	Registration.AddData(MakeDataAccessorWords());

	AddTypeDeclarationWords(Session.RegisterQuery(&ProjectAccessorVarsQuery, "ProjectAccessorVarsQuery")
		.AddVersion(GProjectAccessorVarsQueryVersion));

	Session.RegisterQuery(&AccessorOfClassVarQuery, "AccessorOfClassVarQuery")
		.AddVersion(GAccessorOfClassVarQueryVersion);
}
static const FQueryRegistrar GDataAccessorQueriesRegistrar(&RegisterDataAccessorQueries);

namespace
{
// As SClassVarAccessorFunctions
struct FAccessorFunctions
{
	uLang::TMap<int, TQueryHandle<FDefinition>> Getters;
	uLang::TMap<int, TQueryHandle<FDefinition>> Setters;
	uLang::TMap<int, TQueryHandle<FDefinition>> Removers;
	TQueryHandle<FDefinition> GetterName;
	TQueryHandle<FDefinition> SetterName;
	TQueryHandle<FDefinition> RemoverName;

	bool IsValid() const { return Getters.Num() > 0 && Setters.Num() > 0; }
};

// As FFieldNode of AnalyzeAccessorFunctions: the nodes are rows of one array, Parent a row or -1
struct FAccessorFieldNode
{
	int32 Parent = -1;
	int32 Depth = 0;
	TQueryHandle<FType> InputType;
	TQueryHandle<FType> NegativeOutputType;
	TQueryHandle<FType> PositiveOutputType;
};

// As EAccessorKind of AnalyzeAccessorFunctions
enum class EAccessorKind : uint8
{
	Getter,
	Setter,
	Remover,
};

// As FAccessorErrorKey of AnalyzeAccessorFunctions, which the order of the reported definitions comes from
struct FAccessorErrorKey
{
	int RequiredPos;
	EAccessorKind Kind;

	operator const void*() const
	{
		return reinterpret_cast<const void*>(uintptr_t(RequiredPos) * 3 + static_cast<uintptr_t>(Kind) + 1);
	}
};

// As FAccessorError of AnalyzeAccessorFunctions
struct FAccessorError
{
	bool bWrong = false;
	int Arity = 0;
	TArray<uLang::CUTF8String> Messages;
};

struct FDataAccessorAnalysis
{
	IQueryContext& Context;
	const TQueryHandle<FDesugaredProject>& Project;
	const TQueryHandle<FDefinition>& Definition;
	const FDefinition& Declaration;
	const VerseInc::CExprDefinition& DefinitionNode;
	const VerseInc::CExprIdentifierUnresolved& Name;
	const FBuiltInTable& Table;

	FGlitchList Glitches;
	bool bNotHandled = false;

	// The functions CheckAccessors marks with _bIsAccessorOfSomeClassVar
	TArray<TQueryHandle<FDefinition>> ClassVarAccessors;

	// As CTypeBase::CanBeCustomAccessorDataType. False where not handled too.
	bool CanBeCustomAccessorDataType(const TQueryHandle<FType>& Type)
	{
		const FType& TypeData = *Type.Get();
		switch (TypeData.Kind)
		{
		case ETypeKind::Logic:
		case ETypeKind::Rational:
		case ETypeKind::Char8:
		case ETypeKind::Char32:
		case ETypeKind::Int:
		case ETypeKind::Float:
		case ETypeKind::Enumeration:
		case ETypeKind::Union:
			return true;

		case ETypeKind::Class:
		{
			const FClassType& Class = *TypeData.As<FClassType>();
			if (!Class.Definition.ClassName.IsEmpty() || Class.TypeVariableSubstitutions.Num() > 0)
			{
				// TODO: an instance of a parametric class, which is none of an interface (CInstantiatedClass)
				bNotHandled = true;
				return false;
			}
			return true;
		}

		case ETypeKind::Option:
			return CanBeCustomAccessorDataType(GetNormalType(TypeData.As<FOptionType>()->ValueType));
		case ETypeKind::Array:
			return CanBeCustomAccessorDataType(TypeData.As<FArrayType>()->InnerType);
		case ETypeKind::Map:
		{
			// The arguments of `weak_map(..)` are flow types, which CFlowType::CanBeCustomAccessorDataType refuses
			const FMapType& Map = *TypeData.As<FMapType>();
			return !Map.bWeak && CanBeCustomAccessorDataType(Map.ValueType);
		}
		case ETypeKind::Alias:
			return CanBeCustomAccessorDataType(TypeData.As<FAliasType>()->AliasedType);

		case ETypeKind::Unknown:
		case ETypeKind::False:
		case ETypeKind::True:
		case ETypeKind::Void:
		case ETypeKind::Any:
		case ETypeKind::Comparable:
		case ETypeKind::Path:
		case ETypeKind::Range:
		case ETypeKind::TypeType:
		case ETypeKind::Module:
		case ETypeKind::Generator:
		case ETypeKind::Pointer:
		case ETypeKind::Reference:
		case ETypeKind::Tuple:
		case ETypeKind::Function:
		case ETypeKind::Variable:
		case ETypeKind::Named:
		case ETypeKind::Persistable:
		case ETypeKind::Object:
			return false;

		case ETypeKind::Slot:
		default:
			bNotHandled = true;
			return false;
		}
	}

	// The code of Type. Empty where not handled.
	uLang::CUTF8String GetCode(const TQueryHandle<FType>& Type)
	{
		if (IsCodeNotHandled(Context, Type))
		{
			bNotHandled = true;
			return uLang::CUTF8String();
		}
		return AsCode(Context, *Type.Get());
	}

	// As FindDefinitionByVersePath<CEnumeration>("/Verse.org/Verse/accessor"). Null if there is none.
	TQueryHandle<FDefinition> FindAccessorEnumeration()
	{
		const FDataAccessorWords& Words = *Context.GetQueryData<FDataAccessorWords>();
		const FModuleMember& Member = *Context.Execute(ModuleMemberQuery, Context.Execute(ModulePartsQuery, Project, VerseLegacy::EPackageRole::Source, Words.AccessorModulePath), Words.AccessorName).Get();
		EDefinitionKind Kind = EDefinitionKind::Data;
		if (Member.bNotHandled || Member.Declarations.Num() > 1 || (Member.Declarations.Num() == 1 && !GetDefinitionKind(Context, *Member.Declarations[0].Get(), Kind)))
		{
			bNotHandled = true;
			return TQueryHandle<FDefinition>();
		}
		return Member.Declarations.Num() == 1 && Kind == EDefinitionKind::Enumeration ? Member.Declarations[0] : TQueryHandle<FDefinition>();
	}

	// The number of parameters of Function, a function an accessor attribute names. False where not handled.
	bool GetNumParams(const TQueryHandle<FDefinition>& Function, const FFunctionSignature*& OutSignature)
	{
		if (IsBuiltIn(*Function.Get()))
		{
			// TODO: a built-in function
			bNotHandled = true;
			return false;
		}
		OutSignature = Context.Execute(FunctionSignatureQuery, Project, Function).Get();
		if (OutSignature->Kind != EFunctionSignatureKind::HasSignature)
		{
			// TODO: a function whose signature is not handled
			bNotHandled = true;
			return false;
		}
		return true;
	}

	// As SaveAccessor of FindAccessorFunctions (LSA:10861-10928), of the analyzed attribute Tree
	bool SaveAccessor(const FAnalyzedExpression& Tree, uLang::TMap<int, TQueryHandle<FDefinition>>& Accessors, TQueryHandle<FDefinition>& OutName)
	{
		const int32 Argument = Tree.Root != -1 && IsInvocationNode(Tree.Nodes[Tree.Root].GetNodeType()) ? Tree.GetInvocation(Tree.Root).Argument : -1;
		const VerseInc::EAstNodeType ArgumentType = Argument == -1 ? VerseInc::EAstNodeType::Error_ : Tree.Nodes[Argument].GetNodeType();
		if (ArgumentType != VerseInc::EAstNodeType::Identifier_Function && ArgumentType != VerseInc::EAstNodeType::Identifier_OverloadedFunction)
		{
			return false;
		}
		const bool bOverloaded = ArgumentType == VerseInc::EAstNodeType::Identifier_OverloadedFunction;
		const VerseInc::CExpressionBase* Source = Tree.GetSource(Argument);
		if (Source == nullptr || Source->GetNodeType() != VerseInc::EAstNodeType::Identifier_Unresolved)
		{
			bNotHandled = true;
			return false;
		}
		const int32 IdentifierContext = bOverloaded ? Tree.GetOverloadedFunction(Argument).Context : Tree.GetIdentifier(Argument).Context;
		if (IdentifierContext != -1 || static_cast<const VerseInc::CExprIdentifierUnresolved&>(*Source).Qualifier())
		{
			ReportGlitch(Glitches, *Source, VerseLegacy::EDiagnostic::ErrSemantic_CustomClassVarAccessorNonBareIdentifier,
				"Accessors must contain bare function identifiers. Contexts or qualifiers are not allowed (ie 'Getter<A.func>' or 'Getter<(A:)func>').");
			return false;
		}

		// accessors take the 'EAccessor' enum as their first parameter
		const TQueryHandle<FDefinition> AccessorEnumeration = FindAccessorEnumeration();
		if (bNotHandled)
		{
			return false;
		}
		const auto IsAccessorFunction = [&AccessorEnumeration](const FFunctionSignature& Signature)
		{
			if (Signature.Params.Num() == 0 || AccessorEnumeration.Identity.IsZero())
			{
				return false;
			}
			const FType& ParamType = *Signature.Params[0].PositiveType.Get();
			return ParamType.Kind == ETypeKind::Enumeration && static_cast<const FDefinitionType&>(ParamType).Definition.Declaration == AccessorEnumeration;
		};

		const FFunctionSignature* Signature = nullptr;
		if (!bOverloaded)
		{
			const TQueryHandle<FDefinition>& Function = Tree.GetIdentifier(Argument).Definition;
			if (!GetNumParams(Function, Signature))
			{
				return false;
			}
			if (!IsAccessorFunction(*Signature))
			{
				ReportGlitch(Glitches, *Source, VerseLegacy::EDiagnostic::ErrSemantic_CustomClassVarAccessorTypeMismatch,
					uLang::CUTF8String("The first parameter of accessor `%s` must be `:accessor`.", uLang::CUTF8String(GetFunctionName(*Function.Get())).AsCString()));
				return false;
			}
			Accessors.Insert(Signature->Params.Num(), Function);
			OutName = Function;
			return true;
		}

		const TConstArrayView<TQueryHandle<FDefinition>> Overloads = Tree.GetFunctionOverloads(Argument);
		bool bHasSameArityOverloads = false;
		for (const TQueryHandle<FDefinition>& Overload : Overloads)
		{
			if (!GetNumParams(Overload, Signature))
			{
				return false;
			}

			// ignore any overloads which don't start with the 'EAccessor' enum
			if (IsAccessorFunction(*Signature))
			{
				// accessors are found by parameter count, so a second overload with the same count could never be called
				const int NumParams = Signature->Params.Num();
				if (Accessors.Find(NumParams))
				{
					ReportGlitch(Glitches, *Overload.Get()->Node.Get(), VerseLegacy::EDiagnostic::ErrSemantic_CustomClassVarAccessorTypeMismatch,
						uLang::CUTF8String("Accessor `%s` has more than one overload for the same level (%d parameters); each level can only have one accessor overload.",
							uLang::CUTF8String(GetFunctionName(*Overload.Get())).AsCString(), NumParams));
					bHasSameArityOverloads = true;
					continue;
				}
				Accessors.Insert(NumParams, Overload);
			}
		}
		if (bHasSameArityOverloads)
		{
			return false;
		}
		OutName = Overloads[0];
		return true;
	}

	// As FindAccessorFunctions (LSA:10843-10992)
	bool FindAccessorFunctions(FAccessorFunctions& Result)
	{
		const TQueryHandle<FScope> AttributeScope = GetAttributeScope(Context, Declaration.Scope);
		int32 NumGetterAttrs = 0;
		int32 NumSetterAttrs = 0;
		int32 NumRemoverAttrs = 0;
		for (const VerseInc::SAttribute& Attribute : Name._Attributes)
		{
			if (Attribute._Expression->GetNodeType() != VerseInc::EAstNodeType::Invoke_Invocation)
			{
				continue;
			}

			// As TryGetFunctionReturnTypeClass of the callee: the attribute as it is analyzed where its uses are checked
			const TQueryHandle<FAttributeArguments> Arguments = Context.Execute(AttributeArgumentsQuery, Project, AttributeScope, MakeAstNodeRef(Declaration.Node, *Attribute._Expression), Definition);
			const FAttributeArguments& Analyzed = *Arguments.Get();
			if (Analyzed.Kind != EAttributeArgumentsKind::Analyzed)
			{
				// TODO: a call AttributeArgumentsQuery does not handle
				bNotHandled = true;
				return false;
			}
			const FClassType* AttrClass = Analyzed.Type.IsNullOrEmpty() ? nullptr : GetNormalType(Analyzed.Type).Get()->As<FClassType>();
			const bool bGetter = AttrClass != nullptr && AttrClass->Definition.BuiltIn == Table.AttributeClasses.GetterClass && !AttrClass->Definition.BuiltIn.IsNullOrEmpty();
			const bool bSetter = AttrClass != nullptr && AttrClass->Definition.BuiltIn == Table.AttributeClasses.SetterClass && !AttrClass->Definition.BuiltIn.IsNullOrEmpty();
			const bool bRemover = AttrClass != nullptr && AttrClass->Definition.BuiltIn == Table.AttributeClasses.RemoverClass && !AttrClass->Definition.BuiltIn.IsNullOrEmpty();
			if (!bGetter && !bSetter && !bRemover)
			{
				continue;
			}

			if (bGetter)
			{
				++NumGetterAttrs;
				if (!SaveAccessor(Analyzed.Expression, Result.Getters, Result.GetterName))
				{
					return false;
				}
			}
			if (bSetter)
			{
				++NumSetterAttrs;
				if (!SaveAccessor(Analyzed.Expression, Result.Setters, Result.SetterName))
				{
					return false;
				}
			}
			if (bRemover)
			{
				++NumRemoverAttrs;
				if (!SaveAccessor(Analyzed.Expression, Result.Removers, Result.RemoverName))
				{
					return false;
				}
			}
		}

		if (!((NumGetterAttrs == 0 || NumGetterAttrs == 1) && NumGetterAttrs == NumSetterAttrs))
		{
			ReportGlitch(Glitches, DefinitionNode, VerseLegacy::EDiagnostic::ErrSemantic_InvalidAttribute, "<getter(...)> and <setter(...)> may appear at most once.");
			return false;
		}

		if (NumRemoverAttrs > 1)
		{
			ReportGlitch(Glitches, DefinitionNode, VerseLegacy::EDiagnostic::ErrSemantic_InvalidAttribute, "<remover(...)> may appear at most once.");
			return false;
		}

		if (NumRemoverAttrs == 1 && NumGetterAttrs == 0)
		{
			ReportGlitch(Glitches, DefinitionNode, VerseLegacy::EDiagnostic::ErrSemantic_InvalidAttribute,
				"<remover(...)> requires <getter(...)> and <setter(...)>, and is only allowed on fields whose type is (or contains) a map.");
			return false;
		}

		if (Result.IsValid())
		{
			switch (IsNative(Table, *Context.Execute(DefinitionAttributesQuery, Project, Definition).Get()))
			{
			case ESpecifier::Yes:
				ReportGlitch(Glitches, DefinitionNode, VerseLegacy::EDiagnostic::ErrSemantic_InvalidAttribute,
					"Data definitions that use <getter(...)> and <setter(...)> cannot also be <native> (it has no effect).");
				return false;
			case ESpecifier::NotHandled:
				bNotHandled = true;
				return false;
			case ESpecifier::No:
			default:
				break;
			}
		}

		return Result.IsValid();
	}

	// As the test of the value in AnalyzeAccessorFunctions (LSA:11010-11034). False where it reports, and where not handled.
	bool CheckValue()
	{
		static constexpr const char* InitializerErrorMessage =
			"Data members with `<getter(...)>` and `<setter(...)>` must be either uninitialized or initialized with `= external{}`.";

		const VerseInc::CExpressionBase* Value = DefinitionNode.Value().Get();
		if (Value == nullptr)
		{
			return true;
		}
		if (Value->GetNodeType() != VerseInc::EAstNodeType::MacroCall)
		{
			ReportGlitch(Glitches, DefinitionNode, VerseLegacy::EDiagnostic::ErrSemantic_MissingDataMemberInitializer, InitializerErrorMessage);
			return false;
		}

		// The name is analyzed as what is called as a macro: the word of a built-in macro is taken before any lookup
		const VerseInc::CExprMacroCall& MacroCall = static_cast<const VerseInc::CExprMacroCall&>(*Value);
		const VerseInc::CExpressionBase& MacroName = *MacroCall.Name();
		const FDataAccessorWords& Words = *Context.GetQueryData<FDataAccessorWords>();
		if (MacroName.GetNodeType() == VerseInc::EAstNodeType::Identifier_Unresolved)
		{
			const VerseInc::CExprIdentifierUnresolved& Identifier = static_cast<const VerseInc::CExprIdentifierUnresolved&>(MacroName);
			const uLang::CUTF8StringView Word = Identifier._Symbol.GetText();
			if (!Identifier.Context() && !Identifier.Qualifier())
			{
				if (Word == Words.ExternalMacro.ToStringView())
				{
					return true;
				}
				if (Word == Words.TypeMacro.ToStringView()
					|| IsMacroWord(Words.MacroWords, Word, GetUploadedAtFNVersion(*Declaration.Scope.Get()), Context.Execute(BuildSettingsQuery).Get()->bEnableUnions))
				{
					ReportGlitch(Glitches, MacroCall, VerseLegacy::EDiagnostic::ErrSemantic_MissingDataMemberInitializer, InitializerErrorMessage);
					return false;
				}
			}
		}
		// TODO: a name that is no word of a built-in macro, which is analyzed as any expression here and reports as one
		bNotHandled = true;
		return false;
	}

	// As AnalyzeAccessorFunctions (LSA:10994-11471)
	bool AnalyzeAccessorFunctions(const FAccessorFunctions& Accessors)
	{
		if (!Declaration.bVar || Declaration.Scope.Get()->Kind != EScopeKind::Class)
		{
			ReportGlitch(Glitches, DefinitionNode, VerseLegacy::EDiagnostic::ErrSemantic_InvalidAttribute,
				"<getter(...)> and <setter(...)> attributes may only be used with class and interface `var` fields.");
			return false;
		}

		if (!CheckValue())
		{
			return false;
		}

		const FDataDefinitionType& Type = *Context.Execute(DataDefinitionTypeQuery, Project, Definition).Get();
		const FPointerType* Pointer = Type.Kind == EDataDefinitionTypeKind::HasType ? GetNormalType(Type.PositiveType).Get()->As<FPointerType>() : nullptr;
		if (Pointer == nullptr)
		{
			// TODO: a type that is not handled
			bNotHandled = true;
			return false;
		}

		if (!CanBeCustomAccessorDataType(Pointer->PositiveValueType))
		{
			if (!bNotHandled)
			{
				const uLang::CUTF8String Code = GetCode(Pointer->PositiveValueType);
				ReportGlitch(Glitches, DefinitionNode, VerseLegacy::EDiagnostic::ErrSemantic_Unimplemented,
					uLang::CUTF8String("The type `%s` does not support `<getter(...)>` and `<setter(...)>` attributes.", Code.AsCString()));
			}
			return false;
		}

		// check that no getters/setters/removers are defined somewhere other than a class/interface
		bool bError = false;
		const auto RequireInstanceMember = [this, &bError](const TQueryHandle<FDefinition>& Accessor)
		{
			// As IsInstanceMember
			const FDefinition& Function = *Accessor.Get();
			if (Function.Scope.Get()->Kind != EScopeKind::Class)
			{
				ReportGlitch(Glitches, *Function.Node.Get(), VerseLegacy::EDiagnostic::ErrSemantic_CustomClassVarAccessorNonInstanceAccessor,
					"Accessor functions must be defined on a class or interface");
				bError = true;
			}
		};
		for (const auto& [NumParams, Getter] : Accessors.Getters)
		{
			RequireInstanceMember(Getter);
		}
		for (const auto& [NumParams, Setter] : Accessors.Setters)
		{
			RequireInstanceMember(Setter);
		}
		for (const auto& [NumParams, Remover] : Accessors.Removers)
		{
			RequireInstanceMember(Remover);
		}
		if (bError)
		{
			return false;
		}

		// The longest access path of the fields of the `var`, and the tightest signature of an accessor of each of its levels
		TArray<FAccessorFieldNode> AllNodes;
		TArray<int32> RequiredAccessor;

		// Depths reached by indexing into a map, from the real field types. Widening a level to `any` (below) would hide its
		// map parent, so the remover checks must not rely on it.
		TArray<int32> MapParentDepths;
		{
			int32 InnermostAccess = -1;
			TArray<TArray<TQueryHandle<FType>>> LevelInputs;
			TArray<TArray<TQueryHandle<FType>>> LevelOutputs;
			TArray<int32> Remaining;

			const auto MakeNode = [&](int32 Parent, int32 Depth, const TQueryHandle<FType>& Input, const TQueryHandle<FType>& NegativeOutput, const TQueryHandle<FType>& PositiveOutput)
			{
				Remaining.Add(AllNodes.Num());
				AllNodes.Add(FAccessorFieldNode{Parent, Depth, Input, NegativeOutput, PositiveOutput});
				if (LevelInputs.Num() <= Depth)
				{
					LevelInputs.SetNum(Depth + 1);
					LevelOutputs.SetNum(Depth + 1);
				}
				LevelInputs[Depth].AddUnique(Input);
				LevelOutputs[Depth].AddUnique(NegativeOutput);
			};

			MakeNode(-1, 0, TQueryHandle<FType>(), Pointer->NegativeValueType, Pointer->PositiveValueType);

			const TQueryHandle<FType> IntType = Context.Execute(IntTypeQuery, FIntBound{}, FIntBound{});
			while (!Remaining.IsEmpty())
			{
				const int32 Node = Remaining.Pop();
				const int32 NewDepth = AllNodes[Node].Depth + 1;
				if (InnermostAccess == -1 || AllNodes[Node].Depth > AllNodes[InnermostAccess].Depth)
				{
					InnermostAccess = Node;
				}

				const TQueryHandle<FType> OutputType = GetNormalType(AllNodes[Node].PositiveOutputType);
				if (const FArrayType* Array = OutputType.Get()->As<FArrayType>())
				{
					MakeNode(Node, NewDepth, IntType, Array->InnerType, Array->InnerType);
				}
				else if (const FMapType* Map = OutputType.Get()->As<FMapType>())
				{
					MapParentDepths.AddUnique(NewDepth);
					MakeNode(Node, NewDepth, Map->KeyType, Map->ValueType, Map->ValueType);
				}
				else if (const FClassType* Class = OutputType.Get()->As<FClassType>())
				{
					EClassDefinitionKind ClassKind = EClassDefinitionKind::Class;
					if (Class->Definition.Declaration.IsNullOrEmpty() || !Class->Definition.ClassName.IsEmpty() || Class->TypeVariableSubstitutions.Num() > 0
						|| GetClassMacroCall(Context, *Class->Definition.Declaration.Get(), ClassKind) == nullptr)
					{
						// TODO: a built-in class, and an instance of a parametric class
						bNotHandled = true;
						return false;
					}
					if (ClassKind != EClassDefinitionKind::Struct)
					{
						continue;
					}
					for (const FTypeMember& Member : Context.Execute(TypeMembersQuery, Class->Definition.Declaration).Get()->Members)
					{
						if (Member.bNotHandled)
						{
							bNotHandled = true;
							return false;
						}
						if (Member.Definition.Get()->Kind != EDeclarationKind::Data)
						{
							continue;
						}
						const FDataDefinitionType& FieldType = *Context.Execute(DataDefinitionTypeQuery, Project, Member.Definition).Get();
						if (FieldType.Kind != EDataDefinitionTypeKind::HasType)
						{
							// TODO: a field whose type is not handled
							bNotHandled = true;
							return false;
						}
						if (CanBeCustomAccessorDataType(FieldType.PositiveType))
						{
							MakeNode(Node, NewDepth, Table.StringAliasType, FieldType.NegativeType, FieldType.PositiveType);
						}
						else if (bNotHandled)
						{
							return false;
						}
					}
				}
			}

			const TQueryHandle<FType> AnyType = Context.Execute(GlobalTypeQuery, ETypeKind::Any);
			for (int32 N = InnermostAccess; N != -1; N = AllNodes[N].Parent)
			{
				FAccessorFieldNode& Node = AllNodes[N];
				if (!Node.InputType.IsNullOrEmpty() && LevelInputs[Node.Depth].Num() > 1)
				{
					Node.InputType = AnyType;
				}
				if (LevelOutputs[Node.Depth].Num() > 1)
				{
					Node.NegativeOutputType = AnyType;
					Node.PositiveOutputType = AnyType;
				}
				RequiredAccessor.Insert(N, 0);
			}
		}

		uLang::TMap<FAccessorErrorKey, FAccessorError> AccessorErrors;

		const auto RequiresDecides = [&](int32 Idx, EAccessorKind Kind)
		{
			if (Idx == 0)
			{
				return false;
			}
			// A missing map key only fails a getter: a setter inserts and a remover does nothing
			const TQueryHandle<FType> Parent = GetNormalType(AllNodes[AllNodes[RequiredAccessor[Idx]].Parent].PositiveOutputType);
			return Parent.Get()->Kind == ETypeKind::Array || (Kind == EAccessorKind::Getter && Parent.Get()->Kind == ETypeKind::Map);
		};

		// True if any access path at this level indexes into a map
		const auto HasMapParent = [&MapParentDepths](int32 Idx)
		{
			return MapParentDepths.Contains(Idx);
		};

		// A remover may only fail if reaching its level can already fail (an earlier array or map lookup). Otherwise
		// `set X.F[K] : false` is statically non-failable, and a failing remover would escape outside a failure context.
		const auto AllowsRemoverDecides = [&RequiresDecides](int32 Idx)
		{
			for (int32 J = 1; J < Idx; ++J)
			{
				if (RequiresDecides(J, EAccessorKind::Getter))
				{
					return true;
				}
			}
			return false;
		};

		// Report a missing <remover(...)> without returning early, so the getter/setter errors for this field are still
		// reported alongside it
		const bool bMissingRemoverAttribute = Accessors.Removers.Num() == 0 && MapParentDepths.Num() > 0;
		if (bMissingRemoverAttribute)
		{
			ReportGlitch(Glitches, DefinitionNode, VerseLegacy::EDiagnostic::ErrSemantic_InvalidAttribute,
				uLang::CUTF8String("`%s` contains a map, so it needs a <remover(...)> attribute alongside <getter(...)> and <setter(...)>.", uLang::CUTF8String(Name._Symbol.GetText()).AsCString()));
		}

		FTypeRelationContext Relation{Context, Project, GetUploadedAtFNVersion(*Declaration.Scope.Get())};
		const FEffectSets& EffectSets = Table.EffectSets;
		const TQueryHandle<FType> VoidType = Context.Execute(GlobalTypeQuery, ETypeKind::Void);

		// False where not handled
		const auto CheckAccessors = [&](const uLang::TMap<int, TQueryHandle<FDefinition>>& Functions, const EAccessorKind Kind)
		{
			// both setters and removers write
			const bool bWrites = Kind != EAccessorKind::Getter;
			const bool bSetters = Kind == EAccessorKind::Setter;

			for (int32 I = 0; I < RequiredAccessor.Num(); ++I)
			{
				const int Arity = I + 1 + (bSetters ? 1 : 0);
				const auto AddError = [&AccessorErrors, I, Arity, Kind](bool bWrong, const uLang::CUTF8String& Msg)
				{
					FAccessorError& Error = AccessorErrors.FindOrInsert(FAccessorErrorKey{I, Kind})._Value;
					Error.bWrong = bWrong;
					Error.Arity = Arity;
					Error.Messages.Add(Msg);
				};

				// A level needs a remover only if its parent is a map. Level 0 (the whole value) has no parent, so it never does
				if (Kind == EAccessorKind::Remover && !HasMapParent(I))
				{
					if (Functions.Find(Arity))
					{
						AddError(true, "removers are only allowed at levels that index into a map");
					}
					continue;
				}

				const TQueryHandle<FDefinition>* Accessor = Functions.Find(Arity);
				if (Accessor == nullptr)
				{
					AddError(false, "missing definition");
					continue;
				}

				const FFunctionSignature& Signature = *Context.Execute(FunctionSignatureQuery, Project, *Accessor).Get();
				check(Signature.Kind == EFunctionSignatureKind::HasSignature);
				const FFunctionType& FunctionType = *Signature.PositiveType.Get();
				const FEffectSet Effects = FunctionType.Effects;
				const FAccessorFieldNode& Required = AllNodes[RequiredAccessor[I]];

				if (!Effects.HasAll(EffectSets.Transacts & ~EffectSets.Dictates))
				{
					AddError(true, "needs the <transacts> effect");
				}
				if (bWrites && !Effects.HasAll(EffectSets.Dictates))
				{
					AddError(true, "must not have the <predicts> effect");
				}
				if (RequiresDecides(I, Kind) && !Effects.HasAll(EffectSets.Decides))
				{
					AddError(true, "needs the <decides> effect");
				}
				if (Kind == EAccessorKind::Remover && !AllowsRemoverDecides(I) && Effects.HasAny(EffectSets.Decides))
				{
					AddError(true, "must not have the <decides> effect, since removing at this level cannot fail");
				}
				if (Effects.HasAny(EffectSets.Suspends))
				{
					AddError(true, "must not have the <suspends> effect");
				}

				// False where the relation is not handled
				const auto ConstrainTypes = [&](const TQueryHandle<FType>& Type1, const TQueryHandle<FType>& Type2, bool& bOutOk)
				{
					const ESubtype Constrained = Constrain(Relation, Type1, Type2);
					bOutOk = Constrained == ESubtype::Yes;
					return Constrained != ESubtype::NotHandled;
				};

				bool bOk = false;
				if (!ConstrainTypes(FunctionType.ReturnType, bWrites ? VoidType : Required.NegativeOutputType, bOk))
				{
					return false;
				}
				if (!bOk)
				{
					AddError(true, uLang::CUTF8String("incorrect return type `%s`; expected `%s`", GetCode(FunctionType.ReturnType).AsCString(),
						bWrites ? "void" : GetCode(Required.PositiveOutputType).AsCString()));
				}
				for (int32 J = 1; J < Signature.Params.Num() - (bSetters ? 1 : 0); ++J)
				{
					const TQueryHandle<FType>& Actual = Signature.Params[J].PositiveType;
					const TQueryHandle<FType>& Expected = AllNodes[RequiredAccessor[J]].InputType;
					if (!ConstrainTypes(Expected, Actual, bOk))
					{
						return false;
					}
					if (!bOk)
					{
						AddError(true, uLang::CUTF8String("parameter %d has incorrect type `%s`; expected `%s`", J, GetCode(Actual).AsCString(), GetCode(Expected).AsCString()));
					}
				}
				if (bSetters)
				{
					const TQueryHandle<FType>& Actual = Signature.Params.Last().PositiveType;
					const TQueryHandle<FType>& Expected = Required.PositiveOutputType;
					if (!ConstrainTypes(Expected, Actual, bOk))
					{
						return false;
					}
					if (!bOk)
					{
						AddError(true, uLang::CUTF8String("last parameter has incorrect type `%s`; expected `%s`", GetCode(Actual).AsCString(), GetCode(Expected).AsCString()));
					}
				}

				ClassVarAccessors.Add(*Accessor);
			}
			return true;
		};

		// As UserAccessorAsString. Empty where not handled.
		const auto UserAccessorAsString = [&](const TQueryHandle<FDefinition>& Function)
		{
			const FDefinition& FunctionData = *Function.Get();
			const uLang::CUTF8String& FunctionName = GetFunctionName(FunctionData);
			const FFunctionSignature& Signature = *Context.Execute(FunctionSignatureQuery, Project, Function).Get();
			const FFunctionType& FunctionType = *Signature.PositiveType.Get();

			// As CFunction::GetDecoratedName of a function that overrides none: its name, and its parameters if it has any
			const FOverrideLink* Link = Context.Execute(OverrideLinksQuery, Project, FunctionData.Scope.Get()->Type, FunctionName).Get()->Links.FindByPredicate(
				[&Function](const FOverrideLink& Other) { return Other.Member == Function; });
			if (Link == nullptr || Link->Kind != EOverrideLinkKind::None || FunctionType.TypeVariables.Num() > 0 || IsCodeNotHandled(Context, FunctionType.ParamsType))
			{
				// TODO: a function that overrides one, which has the name and the signature of the first it overrides, and one
				// with type variables (BuildTypeVariableCode)
				bNotHandled = true;
				return uLang::CUTF8String();
			}
			uLang::CUTF8StringBuilder Result;
			Result.Append(FunctionName);
			if (Signature.Params.Num() > 0)
			{
				Result.Append("(");
				Result.Append(AsParamsCode(Context, *FunctionType.ParamsType.Get()));
				Result.Append(")");
			}
			AppendEffectAttributeCode(Result, Table, FunctionType.Effects);
			Result.AppendFormat(":%s", GetCode(FunctionType.ReturnType).AsCString());
			return Result.MoveToString();
		};

		// As RequiredAccessorAsString
		const auto RequiredAccessorAsString = [&](const int32 N, const TQueryHandle<FDefinition>& Function, const EAccessorKind Kind)
		{
			uLang::CUTF8StringBuilder Result;
			Result.AppendFormat("%s(", uLang::CUTF8String(GetFunctionName(*Function.Get())).AsCString());
			for (int32 I = 0; I <= N; ++I)
			{
				const TQueryHandle<FType>& InputType = AllNodes[RequiredAccessor[I]].InputType;
				if (!InputType.IsNullOrEmpty())
				{
					Result.AppendFormat(",:%s", GetCode(InputType).AsCString());
				}
				else
				{
					Result.Append(":accessor");
				}
			}
			const char* EffectsStr = RequiresDecides(N, Kind) ? "<transacts><decides>" : "<transacts>";
			switch (Kind)
			{
			case EAccessorKind::Setter:
				Result.AppendFormat(",:%s)%s:void", GetCode(AllNodes[RequiredAccessor[N]].PositiveOutputType).AsCString(), EffectsStr);
				break;
			case EAccessorKind::Remover:
				Result.AppendFormat(")%s:void", EffectsStr);
				break;
			case EAccessorKind::Getter:
			default:
				Result.AppendFormat(")%s:%s", EffectsStr, GetCode(AllNodes[RequiredAccessor[N]].PositiveOutputType).AsCString());
				break;
			}
			return Result.MoveToString();
		};

		if (!CheckAccessors(Accessors.Getters, EAccessorKind::Getter) || !CheckAccessors(Accessors.Setters, EAccessorKind::Setter)
			|| (!bMissingRemoverAttribute && !CheckAccessors(Accessors.Removers, EAccessorKind::Remover)))
		{
			bNotHandled = true;
			return false;
		}

		// The VM finds an accessor by its parameter count, so an accessor whose count matches no level of this field would
		// be stored outside the VM's accessor table
		bool bHasUnmatchedArity = false;
		const auto CheckArities = [&](const uLang::TMap<int, TQueryHandle<FDefinition>>& UserAccessors, const EAccessorKind Kind)
		{
			// Level I takes I+1 parameters (getters, removers) or I+2 (setters, for the new value)
			const int MinArity = Kind == EAccessorKind::Setter ? 2 : 1;
			const int MaxArity = MinArity + RequiredAccessor.Num() - 1;
			for (const auto& [NumParams, Accessor] : UserAccessors)
			{
				if (NumParams < MinArity || NumParams > MaxArity)
				{
					ReportGlitch(Glitches, *Accessor.Get()->Node.Get(), VerseLegacy::EDiagnostic::ErrSemantic_CustomClassVarAccessorTypeMismatch,
						uLang::CUTF8String("Accessor `%s` has %d parameter(s), which doesn't match any level of `%s` (expected %d to %d).",
							uLang::CUTF8String(GetFunctionName(*Accessor.Get())).AsCString(), NumParams, uLang::CUTF8String(Name._Symbol.GetText()).AsCString(), MinArity, MaxArity));
					bHasUnmatchedArity = true;
				}
			}
		};
		CheckArities(Accessors.Getters, EAccessorKind::Getter);
		CheckArities(Accessors.Setters, EAccessorKind::Setter);
		CheckArities(Accessors.Removers, EAccessorKind::Remover);

		if (AccessorErrors.Num() == 0)
		{
			return !bMissingRemoverAttribute && !bHasUnmatchedArity;
		}

		uLang::CUTF8StringBuilder MissingDefinitions;
		uLang::CUTF8StringBuilder WrongDefinitions;
		for (const auto& [Key, Error] : AccessorErrors)
		{
			const TQueryHandle<FDefinition>& AccessorName = Key.Kind == EAccessorKind::Getter ? Accessors.GetterName : Key.Kind == EAccessorKind::Setter ? Accessors.SetterName : Accessors.RemoverName;
			const uLang::TMap<int, TQueryHandle<FDefinition>>& UserAccessors = Key.Kind == EAccessorKind::Getter ? Accessors.Getters : Key.Kind == EAccessorKind::Setter ? Accessors.Setters : Accessors.Removers;
			if (!Error.bWrong)
			{
				if (MissingDefinitions.IsEmpty())
				{
					MissingDefinitions.Append("Missing definitions:\n");
				}
				MissingDefinitions.AppendFormat("\t%s\n", RequiredAccessorAsString(Key.RequiredPos, AccessorName, Key.Kind).AsCString());
			}
			else
			{
				if (WrongDefinitions.IsEmpty())
				{
					WrongDefinitions.Append("Incorrect definitions:\n");
				}
				WrongDefinitions.AppendFormat("\t%s\n", UserAccessorAsString(*UserAccessors.Find(Error.Arity)).AsCString());
				for (const uLang::CUTF8String& ErrorMsg : Error.Messages)
				{
					WrongDefinitions.AppendFormat("\t\t- %s\n", ErrorMsg.AsCString());
				}
				WrongDefinitions.AppendFormat("\t\t- the signature of this accessor should be: %s\n", RequiredAccessorAsString(Key.RequiredPos, AccessorName, Key.Kind).AsCString());
			}
		}
		if (bNotHandled)
		{
			return false;
		}

		ReportGlitch(Glitches, DefinitionNode, VerseLegacy::EDiagnostic::ErrSemantic_CustomClassVarAccessorTypeMismatch,
			uLang::CUTF8String("`%s`'s accessors contain the following errors:\n%s\n%s", uLang::CUTF8String(Name._Symbol.GetText()).AsCString(), MissingDefinitions.MoveToString().AsCString(),
				WrongDefinitions.MoveToString().AsCString()));
		return false;
	}
};
} // namespace

void DataAccessorsQuery(IQueryContext& Context, TOutputHandle<FDataAccessors> OutHandle, TQueryHandle<FDesugaredProject> Project, TQueryHandle<FDefinition> Definition)
{
	const FDefinition& Declaration = *Definition.Get();
	check(IsSourceMember(Declaration) && Declaration.Kind == EDeclarationKind::Data);

	FDataAccessors Result;
	const VerseInc::CExprIdentifierUnresolved* Name = GetDataMemberName(Declaration);
	if (Name == nullptr)
	{
		// An extension field is an error and no data member (LSA:21645-21653)
		Result.Kind = EDataAccessorsKind::None;
		OutHandle.Finalize(MoveTemp(Result));
		return;
	}

	const VerseInc::CExpressionBase* Node = Declaration.Node.Get();
	check(Node != nullptr && Node->GetNodeType() == VerseInc::EAstNodeType::Definition);
	FDataAccessorAnalysis Analysis{Context, Project, Definition, Declaration, static_cast<const VerseInc::CExprDefinition&>(*Node), *Name, *Context.Execute(BuiltInTableQuery).Get()};

	// As the accessors of the task of the definition's attributes (LSA:22642-22649)
	FAccessorFunctions Accessors;
	if (!Analysis.FindAccessorFunctions(Accessors))
	{
		Result.Kind = EDataAccessorsKind::None;
	}
	else if (!Analysis.AnalyzeAccessorFunctions(Accessors))
	{
		Result.Kind = EDataAccessorsKind::Invalid;
	}
	else
	{
		Result.Kind = EDataAccessorsKind::Valid;
		for (const auto& [NumParams, Getter] : Accessors.Getters)
		{
			Result.Getters.Add(FDataAccessor{NumParams, Getter});
		}
		for (const auto& [NumParams, Setter] : Accessors.Setters)
		{
			Result.Setters.Add(FDataAccessor{NumParams, Setter});
		}
		for (const auto& [NumParams, Remover] : Accessors.Removers)
		{
			Result.Removers.Add(FDataAccessor{NumParams, Remover});
		}
	}

	if (Analysis.bNotHandled)
	{
		// Nothing is reported of a definition one part of which is not handled
		OutHandle.Finalize(FDataAccessors());
		return;
	}
	Result.ClassVarAccessors = MoveTemp(Analysis.ClassVarAccessors);
	FinalizeWithGlitches(OutHandle, MoveTemp(Result), MoveTemp(Analysis.Glitches));
}

// Whether a specifier of Name is a call, which `getter(..)`, `setter(..)` and `remover(..)` are
static bool HasCallSpecifier(const VerseInc::CExprIdentifierUnresolved& Name)
{
	return Name._Attributes.ContainsByPredicate([](const VerseInc::SAttribute& Attribute) { return Attribute._Expression->GetNodeType() == VerseInc::EAstNodeType::Invoke_Invocation; });
}

EDataAccessorsKind GetDataAccessorsKind(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FDefinition>& Definition)
{
	const FDefinition& Declaration = *Definition.Get();
	if (!IsSourceMember(Declaration) || Declaration.Kind != EDeclarationKind::Data)
	{
		// No `var` of a class: it has no accessors
		return EDataAccessorsKind::None;
	}
	const VerseInc::CExprIdentifierUnresolved* Name = GetDataMemberName(Declaration);
	if (Name == nullptr || !HasCallSpecifier(*Name))
	{
		return EDataAccessorsKind::None;
	}
	return Context.Execute(DataAccessorsQuery, Project, Definition).Get()->Kind;
}

void ProjectAccessorVarsQuery(IQueryContext& Context, TOutputHandle<FProjectAccessorVars> OutHandle, TQueryHandle<FDesugaredProject> Project)
{
	FProjectAccessorVars Result;
	for (const TQueryHandle<FModuleMembers>& Module : GetProjectModuleMembers(Context, Project))
	{
		for (const FModuleMember& ModuleMember : Module.Get()->Members)
		{
			for (const TQueryHandle<FDefinition>& Class : ModuleMember.Declarations)
			{
				EClassDefinitionKind ClassKind = EClassDefinitionKind::Class;
				if (GetClassMacroCall(Context, *Class.Get(), ClassKind) == nullptr)
				{
					continue;
				}
				for (const FTypeMember& Member : Context.Execute(TypeMembersQuery, Class).Get()->Members)
				{
					// A member that is not handled is one whose definition is here all the same
					const VerseInc::CExprIdentifierUnresolved* Name = GetDataMemberName(*Member.Definition.Get());
					if (Name != nullptr && HasCallSpecifier(*Name))
					{
						Result.Vars.Add({ Class, Member.Definition });
					}
				}
			}
		}
	}
	OutHandle.Finalize(MoveTemp(Result));
}

void AccessorOfClassVarQuery(IQueryContext& Context, TOutputHandle<FAccessorOfClassVar> OutHandle, TQueryHandle<FDesugaredProject> Project, TQueryHandle<FDefinition> Function)
{
	FAccessorOfClassVar Result;
	Result.Kind = EAccessorOfClassVar::No;

	const FDefinition& FunctionData = *Function.Get();
	if (IsBuiltIn(FunctionData) || FunctionData.Scope.Get()->Kind != EScopeKind::Class)
	{
		// An accessor is a member of the class of the `var` or of a class it inherits
		OutHandle.Finalize(MoveTemp(Result));
		return;
	}
	const TQueryHandle<FDefinition>& FunctionClass = FunctionData.Scope.Get()->Type;

	// Whether a `var` of Class may name a method of the function's class: one of that class or of a class that inherits from it
	const auto MayNameFunction = [&Context, &Project, &FunctionClass](const TQueryHandle<FDefinition>& Class)
	{
		if (Class == FunctionClass)
		{
			return true;
		}
		const FInheritanceClosure& Closure = *Context.Execute(InheritanceClosureQuery, Project, Class).Get();
		return Closure.bNotHandled || Closure.OriginalAndInherited.ContainsByPredicate([&FunctionClass](const FClassAtVersion& Inherited) { return Inherited.Class == FunctionClass; });
	};

	// The mark is one of the function, whichever `var` of the program names it (LSA:10863): of its class or of a subclass
	bool bNotHandled = false;
	for (const FAccessorVar& Var : Context.Execute(ProjectAccessorVarsQuery, Project).Get()->Vars)
	{
		const FDataAccessors& Accessors = *Context.Execute(DataAccessorsQuery, Project, Var.Var).Get();
		if (Accessors.Kind == EDataAccessorsKind::NotHandled)
		{
			bNotHandled = bNotHandled || MayNameFunction(Var.Class);
		}
		else if (Accessors.ClassVarAccessors.Contains(Function))
		{
			Result.Kind = EAccessorOfClassVar::Yes;
			OutHandle.Finalize(MoveTemp(Result));
			return;
		}
	}
	if (bNotHandled)
	{
		Result.Kind = EAccessorOfClassVar::NotHandled;
	}
	OutHandle.Finalize(MoveTemp(Result));
}
