// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Compiler/TypeQueries.h"

#include "Compiler/AccessLevelQueries.h"
#include "Compiler/Ast/Expression.h"
#include "Compiler/BuiltInQueries.h"
#include "Compiler/ConcreteQueries.h"
#include "Compiler/DeclarationQueries.h"
#include "Compiler/DefinitionTypeQueries.h"
#include "Compiler/ScopeQueries.h"
#include "QueryEngine/QueryRegistry.h"

#include "Algo/Compare.h"
#include "Algo/StableSort.h"
#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "HAL/UnrealMemory.h"
#include "Misc/AssertionMacros.h"
#include "Misc/EnumClassFlags.h"
#include "Templates/UnrealTemplate.h"

#include "uLang/Common/Misc/MathUtils.h"
#include "uLang/Common/Text/UTF8StringBuilder.h"

#include <cmath>
#include <cstring>
#include <limits>

// LST: Legacy/Semantics/LegacySemanticTypes.cpp

// 1 - initial version
// 2 - ArrayTypeQuery outputs an FArrayType
// 3 - each query but GlobalTypeQuery outputs the struct of its kind
// 4 - every kind of type the legacy compiler has, with every part that is its identity
// 5 - the bounds of a float type are checked to be as GetFloatTypeBound gives them
// 6 - negative zero and zero are one bound of a float type
// 7 - the class of a parametric type has its name in its definition
// 8 - the definition of a type has no module
// 9 - the slot type, a flow type that can still change, by name
// 10 - a union is of UnionTypeQuery: a parametric union has its name, its polarity and what its type variables are
static constexpr uint32 GTypeQueryVersion = 10;

ETypePolarity FlipPolarity(ETypePolarity Polarity)
{
	return Polarity == ETypePolarity::Negative ? ETypePolarity::Positive : ETypePolarity::Negative;
}

static void RegisterTypeQueries(IQuerySession& Session)
{
	Session.RegisterQuery(&GlobalTypeQuery, "GlobalTypeQuery")
		.AddVersion(GTypeQueryVersion);

	Session.RegisterQuery(&IntTypeQuery, "IntTypeQuery")
		.AddVersion(GTypeQueryVersion);

	Session.RegisterQuery(&FloatTypeQuery, "FloatTypeQuery")
		.AddVersion(GTypeQueryVersion);

	Session.RegisterQuery(&TypeTypeQuery, "TypeTypeQuery")
		.AddVersion(GTypeQueryVersion);

	Session.RegisterQuery(&ArrayTypeQuery, "ArrayTypeQuery")
		.AddVersion(GTypeQueryVersion);

	Session.RegisterQuery(&GeneratorTypeQuery, "GeneratorTypeQuery")
		.AddVersion(GTypeQueryVersion);

	Session.RegisterQuery(&MapTypeQuery, "MapTypeQuery")
		.AddVersion(GTypeQueryVersion);

	Session.RegisterQuery(&PointerTypeQuery, "PointerTypeQuery")
		.AddVersion(GTypeQueryVersion);

	Session.RegisterQuery(&ReferenceTypeQuery, "ReferenceTypeQuery")
		.AddVersion(GTypeQueryVersion);

	Session.RegisterQuery(&OptionTypeQuery, "OptionTypeQuery")
		.AddVersion(GTypeQueryVersion);

	Session.RegisterQuery(&TupleTypeQuery, "TupleTypeQuery")
		.AddVersion(GTypeQueryVersion);

	Session.RegisterQuery(&NamedTypeQuery, "NamedTypeQuery")
		.AddVersion(GTypeQueryVersion);

	Session.RegisterQuery(&FunctionTypeQuery, "FunctionTypeQuery")
		.AddVersion(GTypeQueryVersion);

	Session.RegisterQuery(&ClassTypeQuery, "ClassTypeQuery")
		.AddVersion(GTypeQueryVersion);

	Session.RegisterQuery(&UnionTypeQuery, "UnionTypeQuery")
		.AddVersion(GTypeQueryVersion);

	Session.RegisterQuery(&DefinitionTypeQuery, "DefinitionTypeQuery")
		.AddVersion(GTypeQueryVersion);

	Session.RegisterQuery(&AliasTypeQuery, "AliasTypeQuery")
		.AddVersion(GTypeQueryVersion);

	Session.RegisterQuery(&SlotTypeQuery, "SlotTypeQuery")
		.AddVersion(GTypeQueryVersion);
}
static const FQueryRegistrar GTypeQueriesRegistrar(&RegisterTypeQueries);

// As CGlobalType::AsCodeRecursive of the legacy compiler. Null if the kind alone does not say the type.
static const char* GetGlobalTypeName(ETypeKind Kind)
{
	// Not a switch: it would have to name every kind
	if (Kind == ETypeKind::Unknown) { return "$unknown"; }
	if (Kind == ETypeKind::False) { return "false"; }
	if (Kind == ETypeKind::True) { return "true"; }
	if (Kind == ETypeKind::Void) { return "void"; }
	if (Kind == ETypeKind::Any) { return "any"; }
	if (Kind == ETypeKind::Comparable) { return "comparable"; }
	if (Kind == ETypeKind::Logic) { return "logic"; }
	if (Kind == ETypeKind::Rational) { return "rational"; }
	if (Kind == ETypeKind::Char8) { return "char"; }
	if (Kind == ETypeKind::Char32) { return "char32"; }
	if (Kind == ETypeKind::Path) { return "path"; }
	if (Kind == ETypeKind::Range) { return "$range"; }
	if (Kind == ETypeKind::Persistable) { return "persistable"; }
	if (Kind == ETypeKind::Object) { return "object"; }
	return nullptr;
}

// As TypeKindAsCString of the legacy compiler
static const char* GetTypeKindName(ETypeKind Kind)
{
	switch (Kind)
	{
	case ETypeKind::Unknown: return "Unknown";
	case ETypeKind::False: return "False";
	case ETypeKind::True: return "True";
	case ETypeKind::Void: return "Void";
	case ETypeKind::Any: return "Any";
	case ETypeKind::Comparable: return "Comparable";
	case ETypeKind::Logic: return "Logic";
	case ETypeKind::Int: return "Int";
	case ETypeKind::Rational: return "Rational";
	case ETypeKind::Float: return "Float";
	case ETypeKind::Char8: return "Char8";
	case ETypeKind::Char32: return "Char32";
	case ETypeKind::Path: return "Path";
	case ETypeKind::Range: return "Range";
	case ETypeKind::TypeType: return "Type";
	case ETypeKind::Class: return "Class";
	case ETypeKind::Module: return "Module";
	case ETypeKind::Enumeration: return "Enumeration";
	case ETypeKind::Array: return "Array";
	case ETypeKind::Generator: return "Generator";
	case ETypeKind::Map: return "Map";
	case ETypeKind::Pointer: return "Pointer";
	case ETypeKind::Reference: return "Reference";
	case ETypeKind::Option: return "Option";
	case ETypeKind::Tuple: return "Tuple";
	case ETypeKind::Function: return "Function";
	case ETypeKind::Variable: return "Variable";
	case ETypeKind::Named: return "Named";
	case ETypeKind::Persistable: return "Persistable";
	case ETypeKind::Union: return "Union";
	case ETypeKind::Object: return "Object";
	case ETypeKind::Alias: return "Alias";
	case ETypeKind::Slot: return "Slot";
	}
	return "";
}

void GlobalTypeQuery(IQueryContext& Context, TOutputHandle<FType> OutHandle, ETypeKind Kind)
{
	check(GetGlobalTypeName(Kind) != nullptr);

	FType Type;
	Type.Kind = Kind;
	OutHandle.Finalize(MoveTemp(Type));
}

void IntTypeQuery(IQueryContext& Context, TOutputHandle<FIntType> OutHandle, FIntBound Min, FIntBound Max)
{
	check(Min.bFinite || Min.Value == 0);
	check(Max.bFinite || Max.Value == 0);

	FIntType Type;
	Type.Min = Min;
	Type.Max = Max;
	OutHandle.Finalize(MoveTemp(Type));
}

double GetFloatTypeBound(double Value)
{
	if (std::isnan(Value))
	{
		return std::numeric_limits<double>::quiet_NaN();
	}
	// Negative zero is zero
	return uLang::CMath::Extensionalize(Value);
}

// Whether the two are the same bits
static bool IsSameFloat(double A, double B)
{
	return FMemory::Memcmp(&A, &B, sizeof(double)) == 0;
}

void FloatTypeQuery(IQueryContext& Context, TOutputHandle<FFloatType> OutHandle, double Min, double Max)
{
	check(IsSameFloat(Min, GetFloatTypeBound(Min)));
	check(IsSameFloat(Max, GetFloatTypeBound(Max)));

	FFloatType Type;
	Type.Min = Min;
	Type.Max = Max;
	OutHandle.Finalize(MoveTemp(Type));
}

void TypeTypeQuery(IQueryContext& Context, TOutputHandle<FTypeType> OutHandle, TLazyQueryHandle<FType> NegativeType, TLazyQueryHandle<FType> PositiveType, Verse::ETypeConstraintFlags Constraints)
{
	FTypeType Type;
	Type.NegativeType = NegativeType;
	Type.PositiveType = PositiveType;
	Type.Constraints = Constraints;

	OutHandle.Finalize(MoveTemp(Type));
}

void ArrayTypeQuery(IQueryContext& Context, TOutputHandle<FArrayType> OutHandle, TLazyQueryHandle<FType> InnerType)
{
	FArrayType Type;
	Type.InnerType = InnerType;

	OutHandle.Finalize(MoveTemp(Type));
}

void GeneratorTypeQuery(IQueryContext& Context, TOutputHandle<FGeneratorType> OutHandle, TLazyQueryHandle<FType> InnerType)
{
	FGeneratorType Type;
	Type.InnerType = InnerType;

	OutHandle.Finalize(MoveTemp(Type));
}

void MapTypeQuery(IQueryContext& Context, TOutputHandle<FMapType> OutHandle, TLazyQueryHandle<FType> KeyType, TLazyQueryHandle<FType> ValueType, bool bWeak)
{
	FMapType Type;
	Type.KeyType = KeyType;
	Type.ValueType = ValueType;
	Type.bWeak = bWeak;

	OutHandle.Finalize(MoveTemp(Type));
}

void PointerTypeQuery(IQueryContext& Context, TOutputHandle<FPointerType> OutHandle, TLazyQueryHandle<FType> NegativeValueType, TLazyQueryHandle<FType> PositiveValueType)
{
	FPointerType Type;
	Type.NegativeValueType = NegativeValueType;
	Type.PositiveValueType = PositiveValueType;

	OutHandle.Finalize(MoveTemp(Type));
}

void ReferenceTypeQuery(IQueryContext& Context, TOutputHandle<FReferenceType> OutHandle, TLazyQueryHandle<FType> NegativeValueType, TLazyQueryHandle<FType> PositiveValueType)
{
	FReferenceType Type;
	Type.NegativeValueType = NegativeValueType;
	Type.PositiveValueType = PositiveValueType;

	OutHandle.Finalize(MoveTemp(Type));
}

void OptionTypeQuery(IQueryContext& Context, TOutputHandle<FOptionType> OutHandle, TLazyQueryHandle<FType> ValueType)
{
	FOptionType Type;
	Type.ValueType = ValueType;

	OutHandle.Finalize(MoveTemp(Type));
}

void TupleTypeQuery(IQueryContext& Context, TOutputHandle<FTupleType> OutHandle, FTypeList Elements, int32 FirstNamedIndex)
{
	check(FirstNamedIndex >= 0 && FirstNamedIndex <= Elements.Types.Num());

	FTupleType Type;
	Type.Elements = MoveTemp(Elements.Types);
	Type.FirstNamedIndex = FirstNamedIndex;

	OutHandle.Finalize(MoveTemp(Type));
}

void NamedTypeQuery(IQueryContext& Context, TOutputHandle<FNamedType> OutHandle, uLang::CUTF8String Name, TLazyQueryHandle<FType> ValueType, bool bHasValue)
{
	FNamedType Type;
	Type.Name = MoveTemp(Name);
	Type.ValueType = ValueType;
	Type.bHasValue = bHasValue;

	OutHandle.Finalize(MoveTemp(Type));
}

void FunctionTypeQuery(IQueryContext& Context, TOutputHandle<FFunctionType> OutHandle, TLazyQueryHandle<FType> ParamsType, TLazyQueryHandle<FType> ReturnType, FEffectSet Effects,
	FTypeVariableList TypeVariables, bool bImplicitlySpecialized, bool bClosed)
{
	FFunctionType Type;
	Type.ParamsType = ParamsType;
	Type.ReturnType = ReturnType;
	Type.Effects = Effects;
	Type.TypeVariables = MoveTemp(TypeVariables.Variables);
	Type.bImplicitlySpecialized = bImplicitlySpecialized;
	Type.bClosed = bClosed;

	OutHandle.Finalize(MoveTemp(Type));
}

TQueryHandle<FType> GetOrCreateParamType(IQueryContext& Context, FTypeList ParamTypes)
{
	const int32 NumParams = ParamTypes.Types.Num();
	return GetOrCreateParamType(Context, MoveTemp(ParamTypes), NumParams);
}

TQueryHandle<FType> GetOrCreateParamType(IQueryContext& Context, FTypeList ParamTypes, int32 FirstNamedIndex)
{
	if (ParamTypes.Types.Num() == 1)
	{
		return ParamTypes.Types[0];
	}
	return Context.Execute(TupleTypeQuery, MoveTemp(ParamTypes), FirstNamedIndex);
}

void ClassTypeQuery(IQueryContext& Context, TOutputHandle<FClassType> OutHandle, FTypeDefinition Definition, bool bNegative, FTypeVariableSubstitutionList TypeVariableSubstitutions)
{
	FClassType Type;
	Type.Definition = MoveTemp(Definition);
	Type.bNegative = bNegative;
	Type.TypeVariableSubstitutions = MoveTemp(TypeVariableSubstitutions.Substitutions);

	OutHandle.Finalize(MoveTemp(Type));
}

void UnionTypeQuery(IQueryContext& Context, TOutputHandle<FUnionType> OutHandle, FTypeDefinition Definition, bool bNegative, FTypeVariableSubstitutionList TypeVariableSubstitutions)
{
	FUnionType Type;
	Type.Definition = MoveTemp(Definition);
	Type.bNegative = bNegative;
	Type.TypeVariableSubstitutions = MoveTemp(TypeVariableSubstitutions.Substitutions);

	OutHandle.Finalize(MoveTemp(Type));
}

void DefinitionTypeQuery(IQueryContext& Context, TOutputHandle<FDefinitionType> OutHandle, ETypeKind Kind, FTypeDefinition Definition)
{
	check(Kind == ETypeKind::Module || Kind == ETypeKind::Enumeration);

	FDefinitionType Type;
	Type.Kind = Kind;
	Type.Definition = MoveTemp(Definition);

	OutHandle.Finalize(MoveTemp(Type));
}

TQueryHandle<FType> GetModuleType(IQueryContext& Context, const TQueryHandle<FDefinition>& ModuleDefinition)
{
	FTypeDefinition TypeDefinition;
	TypeDefinition.Declaration = ModuleDefinition;
	return Context.Execute(DefinitionTypeQuery, ETypeKind::Module, TypeDefinition);
}

void AliasTypeQuery(IQueryContext& Context, TOutputHandle<FAliasType> OutHandle, FTypeDefinition Definition, TLazyQueryHandle<FType> AliasedType)
{
	FAliasType Type;
	Type.Definition = MoveTemp(Definition);
	Type.AliasedType = AliasedType;

	OutHandle.Finalize(MoveTemp(Type));
}

void SlotTypeQuery(IQueryContext& Context, TOutputHandle<FSlotType> OutHandle, SAstNodeRef Owner, int32 Index, bool bNegative)
{
	FSlotType Type;
	Type.Owner = MoveTemp(Owner);
	Type.Index = Index;
	Type.bNegative = bNegative;

	OutHandle.Finalize(MoveTemp(Type));
}

TQueryHandle<FType> GetNormalType(const TQueryHandle<FType>& Type)
{
	TQueryHandle<FType> Normal = Type;
	while (const FAliasType* Alias = Normal.Get()->As<FAliasType>())
	{
		Normal = Alias->AliasedType;
	}

	// The normal type of a slot type is its child's (CFlowType::GetNormalType), which only the table of its analysis has
	checkf(Normal.Get()->Kind != ETypeKind::Slot, TEXT("The normal type of a flow type is read with the table of its analysis"));
	return Normal;
}

// As SemanticTypeUtils::IsUnknownType (LegacySemanticTypes.cpp:5018-5084), of the types an analyzed node has
bool IsUnknownType(const TQueryHandle<FType>& Type)
{
	if (Type.IsNullOrEmpty())
	{
		return true;
	}
	const FType& NormalType = *GetNormalType(Type).Get();
	if (const FTupleType* TupleType = NormalType.As<FTupleType>())
	{
		return TupleType->Elements.ContainsByPredicate([](const TQueryHandle<FType>& Element) { return IsUnknownType(Element); });
	}
	if (const FPointerType* PointerType = NormalType.As<FPointerType>())
	{
		return IsUnknownType(PointerType->NegativeValueType) || IsUnknownType(PointerType->PositiveValueType);
	}
	if (const FReferenceType* ReferenceType = NormalType.As<FReferenceType>())
	{
		return IsUnknownType(ReferenceType->NegativeValueType) || IsUnknownType(ReferenceType->PositiveValueType);
	}
	if (const FArrayType* ArrayType = NormalType.As<FArrayType>())
	{
		return IsUnknownType(ArrayType->InnerType);
	}
	if (const FMapType* MapType = NormalType.As<FMapType>())
	{
		return IsUnknownType(MapType->KeyType) || IsUnknownType(MapType->ValueType);
	}
	if (const FOptionType* OptionType = NormalType.As<FOptionType>())
	{
		return IsUnknownType(OptionType->ValueType);
	}
	if (const FFunctionType* FunctionType = NormalType.As<FFunctionType>())
	{
		return IsUnknownType(FunctionType->ParamsType) || IsUnknownType(FunctionType->ReturnType);
	}
	return NormalType.Kind == ETypeKind::Unknown;
}

uLang::CUTF8String GetQualifiedName(const FTypeDefinition& Definition)
{
	if (!Definition.Declaration.IsNullOrEmpty())
	{
		const FDefinition& Declaration = *Definition.Declaration.Get();
		if (Declaration.Kind == EDeclarationKind::Function)
		{
			// The class of a parametric type is a definition in the function: "(/Path/c:)c(t)"
			check(!Definition.ClassName.IsEmpty());
			return uLang::CUTF8String("(%s/%s:)%s", GetScopePath(Declaration.Scope).AsCString(), Declaration.Name.AsCString(), Definition.ClassName.AsCString());
		}
		return GetQualifiedName(Declaration);
	}
	return GetQualifiedName(*Definition.BuiltIn.Get());
}

// The name alone, as CDefinition::AsNameStringView
static uLang::CUTF8String GetName(const FTypeDefinition& Definition)
{
	if (!Definition.ClassName.IsEmpty())
	{
		return Definition.ClassName;
	}
	if (!Definition.Declaration.IsNullOrEmpty())
	{
		const FDefinition& Declaration = *Definition.Declaration.Get();
		if (IsModule(Declaration))
		{
			// A module is named by its path alone
			const uLang::CUTF8String& Path = Declaration.Module.Get()->Path;
			const char* LastSlash = std::strrchr(Path.AsCString(), '/');
			check(LastSlash != nullptr);
			return uLang::CUTF8String(LastSlash + 1);
		}
		return Declaration.Name;
	}
	return Definition.BuiltIn.Get()->Name;
}

// As ETypeSyntaxPrecedence of the legacy compiler
enum class ETypeSyntaxPrecedence : uint8
{
	Min = 0,
	List = 0,
	Definition = 1,
	Comparison = 2,
	To = 3,
	Call = 4,
};

static uLang::CUTF8String AsCodeRecursive(IQueryContext& Context, const FType& Type, ETypeSyntaxPrecedence OuterPrecedence, bool bLinkable, ETypeStringFlag Flag);

static uLang::CUTF8String AsCodeRecursive(IQueryContext& Context, const TQueryHandle<FType>& Type, ETypeSyntaxPrecedence OuterPrecedence, bool bLinkable, ETypeStringFlag Flag)
{
	return AsCodeRecursive(Context, *Type.Get(), OuterPrecedence, bLinkable, Flag);
}

// As CIntType::AsCodeRecursive of the legacy compiler
static uLang::CUTF8String IntAsCode(const FIntType& Type)
{
	const FIntBound& Min = Type.Min;
	const FIntBound& Max = Type.Max;

	if (!Min.bFinite && !Max.bFinite)
	{
		return "int";
	}
	if (Min.bFinite && Max.bFinite && Min.Value > Max.Value)
	{
		return "false";
	}
	if (Min.bFinite && Max.bFinite && Min.Value == Max.Value)
	{
		return uLang::CUTF8String("type{%lld}", static_cast<long long>(Min.Value));
	}

	uLang::CUTF8StringBuilder Code;
	Code.Append("type{_X:int where ");
	if (Min.bFinite)
	{
		Code.AppendFormat("%lld <= _X", static_cast<long long>(Min.Value));
	}
	if (Max.bFinite)
	{
		Code.Append(Min.bFinite ? ", " : "");
		Code.AppendFormat("_X <= %lld", static_cast<long long>(Max.Value));
	}
	Code.Append("}");
	return Code.MoveToString();
}

// As CFloatType::AsCodeRecursive of the legacy compiler
static uLang::CUTF8String FloatAsCode(const FFloatType& Type)
{
	const double Min = Type.Min;
	const double Max = Type.Max;

	if (Min == -std::numeric_limits<double>::infinity() && std::isnan(Max))
	{
		return "float";
	}

	uLang::CUTF8StringBuilder Code;
	const auto AppendFloat = [&Code](double Value)
	{
		if (Value == std::numeric_limits<double>::infinity())
		{
			Code.Append("Inf");
		}
		else if (Value == -std::numeric_limits<double>::infinity())
		{
			Code.Append("-Inf");
		}
		else if (std::isnan(Value))
		{
			Code.Append("NaN");
		}
		else
		{
			int Exponent = 0;
			(void)std::frexp(Value, &Exponent);
			Code.AppendFormat(std::abs(Exponent) > 5 ? "%e" : "%f", Value);
		}
	};

	if (Min == Max || std::isnan(Max))
	{
		Code.Append("type{");
		AppendFloat(Min);
		Code.Append("}");
		return Code.MoveToString();
	}

	Code.Append("type{_X:float where ");
	AppendFloat(Min);
	Code.Append(" <= _X, _X <= ");
	AppendFloat(Max);
	Code.Append("}");
	return Code.MoveToString();
}

// As GetConstraintTypeAsCString of the legacy compiler
const char* GetConstraintTypeName(Verse::ETypeConstraintFlags Constraints, bool bSubtype)
{
	if (EnumHasAnyFlags(Constraints, Verse::ETypeConstraintFlags::Castable))
	{
		if (EnumHasAnyFlags(Constraints, Verse::ETypeConstraintFlags::Concrete))
		{
			return bSubtype ? "castable_concrete_subtype" : "castable_concrete_type";
		}
		return bSubtype ? "castable_subtype" : "castable_type";
	}
	if (EnumHasAnyFlags(Constraints, Verse::ETypeConstraintFlags::Concrete))
	{
		return bSubtype ? "concrete_subtype" : "concrete_type";
	}
	return bSubtype ? "subtype" : "type";
}

// As SemanticTypeUtils::PositiveTypeConstraints of the legacy compiler
Verse::ETypeConstraintFlags PositiveTypeConstraints(const FType& NormalType)
{
	// The constraints of a slot type are its slot's
	check(NormalType.Kind != ETypeKind::Slot);

	if (NormalType.Kind == ETypeKind::False || NormalType.Kind == ETypeKind::Unknown)
	{
		return Verse::ETypeConstraintFlags::All;
	}
	if (const FTypeVariableType* TypeVariable = NormalType.As<FTypeVariableType>())
	{
		// As FixTypeVariable: the negative variable of an explicit type parameter is the same type as the parameter's variable
		if (!TypeVariable->ExplicitParamVariable.IsNullOrEmpty())
		{
			TypeVariable = TypeVariable->ExplicitParamVariable.Get();
		}
		const FTypeType* Bound = GetNormalType(TypeVariable->PositiveType).Get()->As<FTypeType>();
		return Bound != nullptr ? Bound->Constraints : Verse::ETypeConstraintFlags::All;
	}

	// What a class is castable and concrete by is GetClassTypeConstraints
	check(NormalType.Kind != ETypeKind::Class);

	return Verse::ETypeConstraintFlags::None;
}

// As SemanticTypeUtils::TypeLiteralConstraints of the legacy compiler, with no scope. False if not handled.
static bool GetTypeLiteralConstraints(IQueryContext& Context, const FType& NormalType, Verse::ETypeConstraintFlags& OutConstraints)
{
	OutConstraints = Verse::ETypeConstraintFlags::None;
	if (NormalType.Kind == ETypeKind::False)
	{
		return true;
	}
	if (const FTypeVariableType* TypeVariable = NormalType.As<FTypeVariableType>(); TypeVariable != nullptr && TypeVariable->ExplicitParamVariable.IsNullOrEmpty())
	{
		return true;
	}
	if (const FClassType* Class = NormalType.As<FClassType>())
	{
		// Of the project the class is a definition of
		const TQueryHandle<FDefinition>& Definition = Class->Definition.Declaration;
		return !Definition.IsNullOrEmpty() && GetClassTypeConstraints(Context, GetProject(Definition.Get()->Scope), *Class, OutConstraints);
	}
	OutConstraints = PositiveTypeConstraints(NormalType);
	return true;
}

// Transform and its helpers, as those of the legacy compiler. F gives the new type of a part, or null if it stays as it is.
// Each gives the type made anew from its parts, or null if no part changes.

struct FInvariantType
{
	TQueryHandle<FType> NegativeType;
	TQueryHandle<FType> PositiveType;
};

template <typename FunctionType>
static bool TransformInvariant(TQueryHandle<FType> NegativeType, TQueryHandle<FType> PositiveType, ETypePolarity TypePolarity, FunctionType F, FInvariantType& OutType)
{
	bool bChanged = false;
	if (TQueryHandle<FType> NewNegativeType = F(NegativeType, FlipPolarity(TypePolarity)); !NewNegativeType.IsNullOrEmpty())
	{
		NegativeType = NewNegativeType;
		bChanged = true;
	}
	if (TQueryHandle<FType> NewPositiveType = F(PositiveType, TypePolarity); !NewPositiveType.IsNullOrEmpty())
	{
		PositiveType = NewPositiveType;
		bChanged = true;
	}
	OutType = FInvariantType{NegativeType, PositiveType};
	return bChanged;
}

template <typename FunctionType>
static TQueryHandle<FType> TransformTuple(IQueryContext& Context, const FTupleType& Type, ETypePolarity TypePolarity, FunctionType F)
{
	FTypeList Elements{Type.Elements};
	bool bChanged = false;
	for (TQueryHandle<FType>& Element : Elements.Types)
	{
		if (TQueryHandle<FType> NewElement = F(Element, TypePolarity); !NewElement.IsNullOrEmpty())
		{
			Element = NewElement;
			bChanged = true;
		}
	}
	if (!bChanged)
	{
		return {};
	}
	return Context.Execute(TupleTypeQuery, MoveTemp(Elements), Type.FirstNamedIndex);
}

template <typename FunctionType>
static TQueryHandle<FType> TransformFunction(IQueryContext& Context, const FFunctionType& Type, ETypePolarity TypePolarity, FunctionType F)
{
	bool bChanged = false;
	TQueryHandle<FType> ParamsType = Type.ParamsType;
	if (TQueryHandle<FType> NewParamsType = F(ParamsType, FlipPolarity(TypePolarity)); !NewParamsType.IsNullOrEmpty())
	{
		ParamsType = NewParamsType;
		bChanged = true;
	}
	TQueryHandle<FType> ReturnType = Type.ReturnType;
	if (TQueryHandle<FType> NewReturnType = F(ReturnType, TypePolarity); !NewReturnType.IsNullOrEmpty())
	{
		ReturnType = NewReturnType;
		bChanged = true;
	}
	if (!bChanged)
	{
		return {};
	}
	return Context.Execute(FunctionTypeQuery, ParamsType, ReturnType, Type.Effects, FTypeVariableList{Type.TypeVariables}, Type.bImplicitlySpecialized, Type.bClosed);
}

template <typename FunctionType>
static TQueryHandle<FType> TransformMapType(IQueryContext& Context, const FMapType& MapType, ETypePolarity TypePolarity, FunctionType F)
{
	bool bChanged = false;
	TQueryHandle<FType> KeyType = MapType.KeyType;
	if (TQueryHandle<FType> NewKeyType = F(KeyType, TypePolarity); !NewKeyType.IsNullOrEmpty())
	{
		KeyType = NewKeyType;
		bChanged = true;
	}
	TQueryHandle<FType> ValueType = MapType.ValueType;
	if (TQueryHandle<FType> NewValueType = F(ValueType, TypePolarity); !NewValueType.IsNullOrEmpty())
	{
		ValueType = NewValueType;
		bChanged = true;
	}
	if (!bChanged)
	{
		return {};
	}
	return Context.Execute(MapTypeQuery, KeyType, ValueType, MapType.bWeak);
}

PRAGMA_DISABLE_SWITCH_UNHANDLED_ENUM_CASE_WARNINGS
template <typename FunctionType>
static TQueryHandle<FType> Transform(IQueryContext& Context, const TQueryHandle<FType>& Type, ETypePolarity TypePolarity, FunctionType F)
{
	const FType& NormalType = *GetNormalType(Type).Get();
	switch (NormalType.Kind)
	{
	case ETypeKind::Array:
	{
		const TQueryHandle<FType> NewType = F(NormalType.As<FArrayType>()->InnerType, TypePolarity);
		if (NewType.IsNullOrEmpty())
		{
			return {};
		}
		return Context.Execute(ArrayTypeQuery, NewType);
	}
	case ETypeKind::Generator:
	{
		const TQueryHandle<FType> NewType = F(NormalType.As<FGeneratorType>()->InnerType, TypePolarity);
		if (NewType.IsNullOrEmpty())
		{
			return {};
		}
		return Context.Execute(GeneratorTypeQuery, NewType);
	}
	case ETypeKind::Map:
		return TransformMapType(Context, *NormalType.As<FMapType>(), TypePolarity, F);
	case ETypeKind::Pointer:
	{
		const FPointerType& PointerType = *NormalType.As<FPointerType>();
		FInvariantType Result;
		if (!TransformInvariant(PointerType.NegativeValueType, PointerType.PositiveValueType, TypePolarity, F, Result))
		{
			return {};
		}
		return Context.Execute(PointerTypeQuery, Result.NegativeType, Result.PositiveType);
	}
	case ETypeKind::Reference:
	{
		const FReferenceType& ReferenceType = *NormalType.As<FReferenceType>();
		FInvariantType Result;
		if (!TransformInvariant(ReferenceType.NegativeValueType, ReferenceType.PositiveValueType, TypePolarity, F, Result))
		{
			return {};
		}
		return Context.Execute(ReferenceTypeQuery, Result.NegativeType, Result.PositiveType);
	}
	case ETypeKind::Option:
	{
		const TQueryHandle<FType> NewValueType = F(NormalType.As<FOptionType>()->ValueType, TypePolarity);
		if (NewValueType.IsNullOrEmpty())
		{
			return {};
		}
		return Context.Execute(OptionTypeQuery, NewValueType);
	}
	case ETypeKind::TypeType:
	{
		const FTypeType& TypeType = *NormalType.As<FTypeType>();
		FInvariantType Result;
		if (!TransformInvariant(TypeType.NegativeType, TypeType.PositiveType, TypePolarity, F, Result))
		{
			return {};
		}
		return Context.Execute(TypeTypeQuery, Result.NegativeType, Result.PositiveType, TypeType.Constraints);
	}
	case ETypeKind::Tuple:
		return TransformTuple(Context, *NormalType.As<FTupleType>(), TypePolarity, F);
	case ETypeKind::Function:
		return TransformFunction(Context, *NormalType.As<FFunctionType>(), TypePolarity, F);
	case ETypeKind::Named:
	{
		const FNamedType& NamedType = *NormalType.As<FNamedType>();
		const TQueryHandle<FType> NewValueType = F(NamedType.ValueType, TypePolarity);
		if (NewValueType.IsNullOrEmpty())
		{
			return {};
		}
		return Context.Execute(NamedTypeQuery, NamedType.Name, NewValueType, NamedType.bHasValue);
	}
	default:
		return {};
	}
}
PRAGMA_RESTORE_SWITCH_UNHANDLED_ENUM_CASE_WARNINGS

TQueryHandle<FType> TransformType(IQueryContext& Context, const TQueryHandle<FType>& Type, ETypePolarity TypePolarity,
	TFunctionRef<TQueryHandle<FType>(const TQueryHandle<FType>&, ETypePolarity)> F)
{
	return Transform(Context, Type, TypePolarity, F);
}

// As AsPolarityClassImpl of the legacy compiler. Its _Negative is the class of the same definition and substitutions.
static TQueryHandle<FType> AsPolarityClassImpl(IQueryContext& Context, const FClassType& Class, ETypePolarity DesiredPolarity)
{
	if (Class.bNegative == (DesiredPolarity == ETypePolarity::Negative))
	{
		return {};
	}
	return Context.Execute(ClassTypeQuery, Class.Definition, !Class.bNegative, FTypeVariableSubstitutionList{Class.TypeVariableSubstitutions});
}

// As AsPolarityImpl of the legacy compiler (LST:1559-1592)
// TODO: the flow type branch, which swaps one of the instantiated type variables it is given and goes on with the child of
// any other. The legacy compiler passes such a list only from its IR generator, after the analysis, when a flow type here
// has ended as its child: a slot type is not asked (GetNormalType asserts).
static TQueryHandle<FType> AsPolarityImpl(IQueryContext& Context, const TQueryHandle<FType>& Type, ETypePolarity CurrentPolarity, ETypePolarity DesiredPolarity)
{
	if (const FClassType* Class = GetNormalType(Type).Get()->As<FClassType>())
	{
		return AsPolarityClassImpl(Context, *Class, DesiredPolarity);
	}
	if (const FUnionType* Union = GetNormalType(Type).Get()->As<FUnionType>())
	{
		// As AsPolarityNominalImpl of a union. A union of no function is its own negative type here.
		if (Union->Definition.Declaration.Get()->Kind != EDeclarationKind::Function || Union->bNegative == (DesiredPolarity == ETypePolarity::Negative))
		{
			return {};
		}
		return Context.Execute(UnionTypeQuery, Union->Definition, !Union->bNegative, FTypeVariableSubstitutionList{Union->TypeVariableSubstitutions});
	}
	return Transform(Context, Type, CurrentPolarity, [&Context, DesiredPolarity](const TQueryHandle<FType>& ChildType, ETypePolarity ChildPolarity)
	{
		return AsPolarityImpl(Context, ChildType, ChildPolarity, DesiredPolarity);
	});
}

// As SemanticTypeUtils::AsPolarity of the legacy compiler
static TQueryHandle<FType> AsPolarity(IQueryContext& Context, const TQueryHandle<FType>& Type, ETypePolarity DesiredPolarity)
{
	const TQueryHandle<FType> NewType = AsPolarityImpl(Context, Type, ETypePolarity::Positive, DesiredPolarity);
	return NewType.IsNullOrEmpty() ? Type : NewType;
}

// As SemanticTypeUtils::AsPositive of the legacy compiler
TQueryHandle<FType> AsPositive(IQueryContext& Context, const TQueryHandle<FType>& Type)
{
	return AsPolarity(Context, Type, ETypePolarity::Positive);
}

bool IsSingleType(IQueryContext& Context, const TQueryHandle<FType>& NegativeType, const TQueryHandle<FType>& PositiveType)
{
	return AsPositive(Context, NegativeType) == AsPositive(Context, PositiveType);
}

// As SemanticTypeUtils::IsTypeLiteralType of the legacy compiler
static bool IsTypeLiteralType(IQueryContext& Context, const FTypeType& TypeType)
{
	const TQueryHandle<FType> PositiveType = GetNormalType(TypeType.PositiveType);
	if (!IsSingleType(Context, GetNormalType(TypeType.NegativeType), PositiveType))
	{
		return false;
	}
	if (TypeType.Constraints == Verse::ETypeConstraintFlags::None)
	{
		// No constraints are had by any type
		return true;
	}

	// What is not handled of a class does not come here (IsCodeNotHandled)
	Verse::ETypeConstraintFlags Constraints = Verse::ETypeConstraintFlags::None;
	const bool bHandled = GetTypeLiteralConstraints(Context, *PositiveType.Get(), Constraints);
	check(bHandled);
	return EnumHasAllFlags(Constraints, TypeType.Constraints);
}

// As CTypeType::AsCodeRecursive of the legacy compiler
static uLang::CUTF8String TypeTypeAsCode(IQueryContext& Context, const FTypeType& TypeType, ETypeSyntaxPrecedence OuterPrecedence, bool bLinkable, ETypeStringFlag Flag)
{
	const FType& NegativeType = *GetNormalType(TypeType.NegativeType).Get();
	const FType& PositiveType = *GetNormalType(TypeType.PositiveType).Get();
	if (!bLinkable && IsTypeLiteralType(Context, TypeType))
	{
		return AsCodeRecursive(Context, PositiveType, OuterPrecedence, bLinkable, Flag);
	}
	if (NegativeType.Kind == ETypeKind::False)
	{
		if (PositiveType.Kind == ETypeKind::Any && TypeType.Constraints == Verse::ETypeConstraintFlags::None)
		{
			return "type";
		}
		return uLang::CUTF8String("%s(%s)", GetConstraintTypeName(TypeType.Constraints, true), AsCodeRecursive(Context, PositiveType, ETypeSyntaxPrecedence::List, bLinkable, Flag).AsCString());
	}

	// The legacy compiler asks whether the positive type itself is `any`, not what it is an alias of
	if (TypeType.PositiveType.Get()->Kind == ETypeKind::Any)
	{
		return uLang::CUTF8String("supertype(%s)", AsCodeRecursive(Context, NegativeType, ETypeSyntaxPrecedence::List, bLinkable, Flag).AsCString());
	}
	return uLang::CUTF8String("type(%s, %s)",
		AsCodeRecursive(Context, NegativeType, ETypeSyntaxPrecedence::List, bLinkable, Flag).AsCString(),
		AsCodeRecursive(Context, PositiveType, ETypeSyntaxPrecedence::List, bLinkable, Flag).AsCString());
}

// As CTypeVariable::AsCodeRecursive of the legacy compiler
// The scoped access level whose positive class Class is, null if it is none: as CScopedAccessLevelDefinition, which is a
// class of its own
static const FScopedAccessLevelDefinition* GetScopedLevelOfPositiveClass(IQueryContext& Context, const FClassType& Class)
{
	if (Class.bNegative || Class.Definition.Declaration.IsNullOrEmpty())
	{
		return nullptr;
	}
	const FDefinition& Declaration = *Class.Definition.Declaration.Get();
	if (Declaration.Kind != EDeclarationKind::TypeDefinition && Declaration.Kind != EDeclarationKind::Function)
	{
		return nullptr;
	}
	const FScopedAccessLevelDefinition& Level = *Context.Execute(ScopedAccessLevelDefinitionQuery, GetProject(Declaration.Scope), Class.Definition.Declaration).Get();
	return Level.bNotHandled || !Level.Scopes.IsEmpty() || !Level.UnresolvedScopePaths.IsEmpty() ? &Level : nullptr;
}

static uLang::CUTF8String TypeVariableAsCode(const FTypeVariableType& Variable)
{
	return Variable.ExplicitParamVariable.IsNullOrEmpty() ? Variable.Name : Variable.ExplicitParamVariable.Get()->Name;
}

// The parameters of Function as ":int,:float", as BuildParameterBlockCode and FormatParameterList of the legacy compiler
static void AppendParameterListCode(IQueryContext& Context, uLang::CUTF8StringBuilder& Code, const FFunctionType& Function, ETypeStringFlag Flag)
{
	// As GetParamTypes: the elements of a tuple, else the one type
	TArray<TQueryHandle<FType>> ParamTypes;
	if (const FTupleType* Tuple = GetNormalType(Function.ParamsType).Get()->As<FTupleType>())
	{
		ParamTypes = Tuple->Elements.ToArray();
	}
	else
	{
		ParamTypes.Add(Function.ParamsType);
	}

	const char* ParamSeparator = "";
	for (const TQueryHandle<FType>& ParamType : ParamTypes)
	{
		Code.Append(ParamSeparator);
		ParamSeparator = ",";
		Code.Append(":");
		Code.Append(AsCodeRecursive(Context, ParamType, ETypeSyntaxPrecedence::Definition, false, Flag));
	}
}

// As CFunctionType::AsCodeRecursive of the legacy compiler
static uLang::CUTF8String FunctionAsCode(IQueryContext& Context, const FFunctionType& Function, ETypeSyntaxPrecedence OuterPrecedence, bool bLinkable, ETypeStringFlag Flag)
{
	const TQueryHandle<FBuiltInTable> BuiltIns = Context.Execute(BuiltInTableQuery);

	uLang::CUTF8StringBuilder Code;
	if (Function.TypeVariables.Num() > 0 || Function.Effects != BuiltIns.Get()->EffectSets.FunctionDefault)
	{
		// As BuildParameterBlockCode
		Code.Append("type{_(");
		AppendParameterListCode(Context, Code, Function, Flag);

		// As BuildTypeVariableCode
		const char* TypeVariableSeparator = " where ";
		for (const TQueryHandle<FTypeVariableType>& TypeVariable : Function.TypeVariables)
		{
			const FTypeVariableType& Variable = *TypeVariable.Get();
			if (!Variable.ExplicitParamVariable.IsNullOrEmpty() && Variable.ExplicitParamVariable != TypeVariable)
			{
				continue;
			}
			Code.Append(TypeVariableSeparator);
			TypeVariableSeparator = ",";
			Code.Append(TypeVariableAsCode(Variable));
		}

		Code.Append(")");
		AppendEffectAttributeCode(Code, *BuiltIns.Get(), Function.Effects);
		Code.Append(":");
		Code.Append(AsCodeRecursive(Context, Function.ReturnType, ETypeSyntaxPrecedence::Definition, bLinkable, Flag));
		Code.Append("}");
	}
	else
	{
		const bool bNeedsParentheses = OuterPrecedence >= ETypeSyntaxPrecedence::To;
		Code.Append(bNeedsParentheses ? "(" : "");
		Code.Append(AsCodeRecursive(Context, Function.ParamsType, ETypeSyntaxPrecedence::To, bLinkable, Flag));
		Code.Append("->");
		Code.Append(AsCodeRecursive(Context, Function.ReturnType, ETypeSyntaxPrecedence::To, bLinkable, Flag));
		Code.Append(bNeedsParentheses ? ")" : "");
	}
	return Code.MoveToString();
}

PRAGMA_DISABLE_SWITCH_UNHANDLED_ENUM_CASE_WARNINGS
static uLang::CUTF8String AsCodeRecursive(IQueryContext& Context, const FType& Type, ETypeSyntaxPrecedence OuterPrecedence, bool bLinkable, ETypeStringFlag Flag)
{
	switch (Type.Kind)
	{
	case ETypeKind::Int:
		return IntAsCode(*Type.As<FIntType>());
	case ETypeKind::Float:
		return FloatAsCode(*Type.As<FFloatType>());
	case ETypeKind::TypeType:
		return TypeTypeAsCode(Context, *Type.As<FTypeType>(), OuterPrecedence, bLinkable, Flag);
	case ETypeKind::Array:
		return uLang::CUTF8String("[]%s", AsCodeRecursive(Context, Type.As<FArrayType>()->InnerType, ETypeSyntaxPrecedence::Call, bLinkable, Flag).AsCString());
	case ETypeKind::Generator:
		return uLang::CUTF8String("generator(%s)", AsCodeRecursive(Context, Type.As<FGeneratorType>()->InnerType, ETypeSyntaxPrecedence::Call, bLinkable, Flag).AsCString());
	case ETypeKind::Map:
	{
		const FMapType& Map = *Type.As<FMapType>();
		if (Map.bWeak)
		{
			return uLang::CUTF8String("weak_map(%s, %s)",
				AsCodeRecursive(Context, Map.KeyType, ETypeSyntaxPrecedence::Min, bLinkable, Flag).AsCString(),
				AsCodeRecursive(Context, Map.ValueType, ETypeSyntaxPrecedence::Min, bLinkable, Flag).AsCString());
		}
		return uLang::CUTF8String("[%s]%s",
			AsCodeRecursive(Context, Map.KeyType, ETypeSyntaxPrecedence::Min, bLinkable, Flag).AsCString(),
			AsCodeRecursive(Context, Map.ValueType, ETypeSyntaxPrecedence::Call, bLinkable, Flag).AsCString());
	}
	case ETypeKind::Pointer:
		return uLang::CUTF8String("^%s", AsCodeRecursive(Context, Type.As<FPointerType>()->PositiveValueType, ETypeSyntaxPrecedence::Call, bLinkable, Flag).AsCString());
	case ETypeKind::Reference:
		return uLang::CUTF8String("ref %s", AsCodeRecursive(Context, Type.As<FReferenceType>()->PositiveValueType, ETypeSyntaxPrecedence::Call, bLinkable, Flag).AsCString());
	case ETypeKind::Option:
		return uLang::CUTF8String("?%s", AsCodeRecursive(Context, Type.As<FOptionType>()->ValueType, ETypeSyntaxPrecedence::Call, bLinkable, Flag).AsCString());
	case ETypeKind::Tuple:
	{
		// As CTupleType::AsCodeRecursive and AsParamsCode
		const FTupleType& Tuple = *Type.As<FTupleType>();

		uLang::CUTF8StringBuilder Code;
		Code.Append("tuple(");
		for (int32 ElementIndex = 0; ElementIndex < Tuple.Elements.Num(); ++ElementIndex)
		{
			Code.Append(ElementIndex > 0 ? "," : "");
			Code.Append(AsCodeRecursive(Context, Tuple.Elements[ElementIndex], ETypeSyntaxPrecedence::List, bLinkable, Flag));
		}
		Code.Append(")");
		return Code.MoveToString();
	}
	case ETypeKind::Named:
	{
		const FNamedType& Named = *Type.As<FNamedType>();
		const bool bNeedsParentheses = OuterPrecedence >= ETypeSyntaxPrecedence::Definition;

		uLang::CUTF8StringBuilder Code;
		Code.Append(bNeedsParentheses ? "(" : "");
		Code.Append("?");
		Code.Append(Named.Name.ToStringView());
		Code.Append(":");
		Code.Append(AsCodeRecursive(Context, Named.ValueType, ETypeSyntaxPrecedence::Definition, bLinkable, Flag));
		Code.Append(Named.bHasValue ? " = ..." : "");
		Code.Append(bNeedsParentheses ? ")" : "");
		return Code.MoveToString();
	}
	case ETypeKind::Function:
		return FunctionAsCode(Context, *Type.As<FFunctionType>(), OuterPrecedence, bLinkable, Flag);
	case ETypeKind::Variable:
		return TypeVariableAsCode(*Type.As<FTypeVariableType>());
	case ETypeKind::Class:
	{
		// As CClass::AsCodeRecursive
		const FClassType& Class = *Type.As<FClassType>();
		if (const FScopedAccessLevelDefinition* ScopedLevel = GetScopedLevelOfPositiveClass(Context, Class))
		{
			// As CScopedAccessLevelDefinition::AsCodeRecursive, of the positive class alone
			return GetScopedLevelCode(ScopedLevel->Scopes, ScopedLevel->UnresolvedScopePaths);
		}
		if (Class.Definition.Declaration.IsNullOrEmpty() || Class.Definition.Declaration.Get()->Kind != EDeclarationKind::Function)
		{
			check(Class.TypeVariableSubstitutions.Num() == 0);
			return Flag == ETypeStringFlag::Qualified ? GetQualifiedName(Class.Definition) : GetName(Class.Definition);
		}

		// The class of a parametric type: the function and what its explicit type parameters are, as "c(int)"
		uLang::CUTF8StringBuilder Builder;
		Builder.Append(Flag == ETypeStringFlag::Qualified ? GetQualifiedName(*Class.Definition.Declaration.Get()) : uLang::CUTF8String(Class.Definition.Declaration.Get()->Name));
		Builder.Append('(');
		const char* Separator = "";
		for (const FTypeVariableSubstitution& Substitution : Class.TypeVariableSubstitutions)
		{
			const FTypeVariableType& TypeVariable = *Substitution.TypeVariable.Get();
			if (TypeVariable.ExplicitParamVariable.IsNullOrEmpty() || TypeVariable.NegativeTypeVariable.IsNullOrEmpty())
			{
				continue;
			}
			Builder.Append(Separator);
			Separator = ",";
			Builder.Append(AsCodeRecursive(Context, Class.bNegative ? Substitution.NegativeType : Substitution.PositiveType, ETypeSyntaxPrecedence::List, bLinkable, Flag));
		}
		Builder.Append(')');
		return Builder.MoveToString();
	}
	case ETypeKind::Module:
	case ETypeKind::Enumeration:
	case ETypeKind::Union:
	{
		// As CNominalType::AsCodeRecursive: of an instance of a parametric union the name its definition has, "u(t)"
		const FTypeDefinition& Definition = static_cast<const FDefinitionType&>(Type).Definition;
		return Flag == ETypeStringFlag::Qualified ? GetQualifiedName(Definition) : GetName(Definition);
	}
	case ETypeKind::Alias:
		return AsCodeRecursive(Context, Type.As<FAliasType>()->AliasedType, OuterPrecedence, bLinkable, Flag);
	case ETypeKind::Slot:
		// Its code is its child's, which is not read here: see IsCodeNotHandled
		checkNoEntry();
		return "";
	default:
	{
		const char* Name = GetGlobalTypeName(Type.Kind);
		check(Name != nullptr);

		return Name;
	}
	}
}

// The type of a class alone that has constraints prints as the class if the class satisfies them (IsTypeLiteralType):
// not handled where what the class satisfies is not. Goes into every part AsCodeRecursive prints.
bool IsCodeNotHandled(IQueryContext& Context, const TQueryHandle<FType>& Type)
{
	if (Type.IsNullOrEmpty() || Type.Get()->Kind == ETypeKind::Slot)
	{
		// The code of a slot type is its child's, which is not read here
		return true;
	}
	const FType& NormalType = *GetNormalType(Type).Get();
	switch (NormalType.Kind)
	{
	case ETypeKind::TypeType:
	{
		const FTypeType& TypeType = *NormalType.As<FTypeType>();
		const TQueryHandle<FType> NegativeType = GetNormalType(TypeType.NegativeType);
		const TQueryHandle<FType> PositiveType = GetNormalType(TypeType.PositiveType);
		if (TypeType.Constraints != Verse::ETypeConstraintFlags::None && NegativeType.Get()->Kind == ETypeKind::Class && PositiveType.Get()->Kind == ETypeKind::Class)
		{
			Verse::ETypeConstraintFlags Constraints = Verse::ETypeConstraintFlags::None;
			if (IsSingleType(Context, NegativeType, PositiveType) && !GetTypeLiteralConstraints(Context, *PositiveType.Get(), Constraints))
			{
				// TODO: what a class satisfies that is not handled (GetClassTypeConstraints)
				return true;
			}
		}
		return IsCodeNotHandled(Context, TypeType.NegativeType) || IsCodeNotHandled(Context, TypeType.PositiveType);
	}
	case ETypeKind::Array:
		return IsCodeNotHandled(Context, NormalType.As<FArrayType>()->InnerType);
	case ETypeKind::Generator:
		return IsCodeNotHandled(Context, NormalType.As<FGeneratorType>()->InnerType);
	case ETypeKind::Map:
		return IsCodeNotHandled(Context, NormalType.As<FMapType>()->KeyType) || IsCodeNotHandled(Context, NormalType.As<FMapType>()->ValueType);
	case ETypeKind::Pointer:
		return IsCodeNotHandled(Context, NormalType.As<FPointerType>()->PositiveValueType);
	case ETypeKind::Reference:
		return IsCodeNotHandled(Context, NormalType.As<FReferenceType>()->PositiveValueType);
	case ETypeKind::Option:
		return IsCodeNotHandled(Context, NormalType.As<FOptionType>()->ValueType);
	case ETypeKind::Tuple:
		return NormalType.As<FTupleType>()->Elements.ContainsByPredicate([&Context](const TQueryHandle<FType>& Element) { return IsCodeNotHandled(Context, Element); });
	case ETypeKind::Named:
		return IsCodeNotHandled(Context, NormalType.As<FNamedType>()->ValueType);
	case ETypeKind::Function:
		return IsCodeNotHandled(Context, NormalType.As<FFunctionType>()->ParamsType) || IsCodeNotHandled(Context, NormalType.As<FFunctionType>()->ReturnType);
	case ETypeKind::Class:
	{
		const FClassType& Class = *NormalType.As<FClassType>();
		if (const FScopedAccessLevelDefinition* ScopedLevel = GetScopedLevelOfPositiveClass(Context, Class))
		{
			// TODO: a scoped access level whose modules are not handled (ScopedAccessLevelDefinitionQuery)
			return ScopedLevel->bNotHandled;
		}
		return Class.TypeVariableSubstitutions.ContainsByPredicate(
			[&Context](const FTypeVariableSubstitution& Substitution) { return IsCodeNotHandled(Context, Substitution.NegativeType) || IsCodeNotHandled(Context, Substitution.PositiveType); });
	}
	default:
		return false;
	}
}

bool MentionsSlotType(const TQueryHandle<FType>& Handle)
{
	if (Handle.IsNullOrEmpty())
	{
		return false;
	}
	const FType& Type = *Handle.Get();
	switch (Type.Kind)
	{
	case ETypeKind::Slot:
		return true;
	case ETypeKind::Alias:
		// An alias is of a declared type, which has none: ReplaceFlowTypes makes no alias anew
		check(!MentionsSlotType(Type.As<FAliasType>()->AliasedType));
		return false;
	case ETypeKind::TypeType:
		return MentionsSlotType(Type.As<FTypeType>()->NegativeType) || MentionsSlotType(Type.As<FTypeType>()->PositiveType);
	case ETypeKind::Array:
		return MentionsSlotType(Type.As<FArrayType>()->InnerType);
	case ETypeKind::Generator:
		return MentionsSlotType(Type.As<FGeneratorType>()->InnerType);
	case ETypeKind::Map:
		return MentionsSlotType(Type.As<FMapType>()->KeyType) || MentionsSlotType(Type.As<FMapType>()->ValueType);
	case ETypeKind::Pointer:
		return MentionsSlotType(Type.As<FPointerType>()->NegativeValueType) || MentionsSlotType(Type.As<FPointerType>()->PositiveValueType);
	case ETypeKind::Reference:
		return MentionsSlotType(Type.As<FReferenceType>()->NegativeValueType) || MentionsSlotType(Type.As<FReferenceType>()->PositiveValueType);
	case ETypeKind::Option:
		return MentionsSlotType(Type.As<FOptionType>()->ValueType);
	case ETypeKind::Tuple:
		return Type.As<FTupleType>()->Elements.ContainsByPredicate([](const TQueryHandle<FType>& Element) { return MentionsSlotType(Element); });
	case ETypeKind::Named:
		return MentionsSlotType(Type.As<FNamedType>()->ValueType);
	case ETypeKind::Function:
		return MentionsSlotType(Type.As<FFunctionType>()->ParamsType) || MentionsSlotType(Type.As<FFunctionType>()->ReturnType);
	case ETypeKind::Class:
		return Type.As<FClassType>()->TypeVariableSubstitutions.ContainsByPredicate(
			[](const FTypeVariableSubstitution& Substitution) { return MentionsSlotType(Substitution.NegativeType) || MentionsSlotType(Substitution.PositiveType); });
	case ETypeKind::Union:
		return Type.As<FUnionType>()->TypeVariableSubstitutions.ContainsByPredicate(
			[](const FTypeVariableSubstitution& Substitution) { return MentionsSlotType(Substitution.NegativeType) || MentionsSlotType(Substitution.PositiveType); });
	default:
		// The bounds of a type variable are of the signature that made it
		return false;
	}
}

uLang::CUTF8String AsCode(IQueryContext& Context, const FType& Type, ETypeStringFlag Flag)
{
	return AsCodeRecursive(Context, Type, ETypeSyntaxPrecedence::Min, false, Flag);
}

uLang::CUTF8String AsParamsCode(IQueryContext& Context, const FType& Type, ETypeStringFlag Flag)
{
	uLang::CUTF8StringBuilder Code;
	if (const FTupleType* Tuple = Type.As<FTupleType>())
	{
		// As CTupleType::AsParamsCode
		for (int32 ElementIndex = 0; ElementIndex < Tuple->Elements.Num(); ++ElementIndex)
		{
			Code.Append(":");
			Code.Append(AsCodeRecursive(Context, Tuple->Elements[ElementIndex], ETypeSyntaxPrecedence::List, false, Flag));
			if (ElementIndex + 1 < Tuple->Elements.Num())
			{
				Code.Append(",");
			}
		}
	}
	else
	{
		Code.Append(":");
		Code.Append(AsCodeRecursive(Context, Type, ETypeSyntaxPrecedence::Min, false, Flag));
	}
	return Code.MoveToString();
}

// As CFunctionType::AsParamTypes: the elements of a tuple, or else the type alone
static TArray<TQueryHandle<FType>> AsParamTypes(const TQueryHandle<FType>& Type)
{
	if (const FTupleType* TupleType = GetNormalType(Type).Get()->As<FTupleType>())
	{
		return TupleType->Elements.ToArray();
	}
	return {Type};
}

bool FormatParameterList(IQueryContext& Context, const TQueryHandle<FType>& ParamsType, uLang::CUTF8String& OutList)
{
	uLang::CUTF8StringBuilder StringBuilder;
	bool bHandled = true;
	bool bFirst = true;
	for (const TQueryHandle<FType>& ParamType : AsParamTypes(ParamsType))
	{
		StringBuilder.Append(bFirst ? ":" : ",:");
		bFirst = false;
		if (IsCodeNotHandled(Context, ParamType))
		{
			// TODO: the code of a type with the type of a class identifier in it: with what a class satisfies in AsCode
			bHandled = false;
			StringBuilder.Append("..");
			continue;
		}

		// As CTypeBase::AsCode(ETypeSyntaxPrecedence::Definition): a named type is in parentheses
		StringBuilder.Append(AsCodeRecursive(Context, *ParamType.Get(), ETypeSyntaxPrecedence::Definition, false, ETypeStringFlag::Simple));
	}
	OutList = StringBuilder.MoveToString();
	return bHandled;
}

static void AppendFloatBound(uLang::CUTF8StringBuilder& Text, double Value)
{
	if (std::isnan(Value))
	{
		Text.Append("nan");
	}
	else if (std::isinf(Value))
	{
		Text.Append(Value > 0.0 ? "inf" : "-inf");
	}
	else
	{
		Text.AppendFormat("%.17g", Value);
	}
}

static void AppendTypeDump(uLang::CUTF8StringBuilder& Text, const TQueryHandle<FType>& Handle, bool bSortNamedElements)
{
	if (Handle.IsNullOrEmpty())
	{
		Text.Append("null");
		return;
	}

	const auto AppendParts = [&Text, bSortNamedElements](const char* Open, const TQueryHandle<FType>& First, const TQueryHandle<FType>& Second)
	{
		Text.Append(Open);
		AppendTypeDump(Text, First, bSortNamedElements);
		Text.Append(", ");
		AppendTypeDump(Text, Second, bSortNamedElements);
	};

	const FType& Type = *Handle.Get();
	switch (Type.Kind)
	{
	case ETypeKind::Int:
	{
		const FIntType& Int = *Type.As<FIntType>();
		Text.Append("Int(");
		if (Int.Min.bFinite)
		{
			Text.AppendFormat("%lld", static_cast<long long>(Int.Min.Value));
		}
		else
		{
			Text.Append("-inf");
		}
		Text.Append("..");
		if (Int.Max.bFinite)
		{
			Text.AppendFormat("%lld", static_cast<long long>(Int.Max.Value));
		}
		else
		{
			Text.Append("inf");
		}
		Text.Append(")");
		break;
	}
	case ETypeKind::Float:
	{
		const FFloatType& Float = *Type.As<FFloatType>();
		Text.Append("Float(");
		AppendFloatBound(Text, Float.Min);
		Text.Append("..");
		AppendFloatBound(Text, Float.Max);
		Text.Append(")");
		break;
	}
	case ETypeKind::TypeType:
	{
		const FTypeType& TypeType = *Type.As<FTypeType>();
		AppendParts("Type(", TypeType.NegativeType, TypeType.PositiveType);
		Text.Append(EnumHasAnyFlags(TypeType.Constraints, Verse::ETypeConstraintFlags::Castable) ? ", castable" : "");
		Text.Append(EnumHasAnyFlags(TypeType.Constraints, Verse::ETypeConstraintFlags::Concrete) ? ", concrete" : "");
		Text.Append(")");
		break;
	}
	case ETypeKind::Array:
		Text.Append("Array(");
		AppendTypeDump(Text, Type.As<FArrayType>()->InnerType, bSortNamedElements);
		Text.Append(")");
		break;
	case ETypeKind::Generator:
		Text.Append("Generator(");
		AppendTypeDump(Text, Type.As<FGeneratorType>()->InnerType, bSortNamedElements);
		Text.Append(")");
		break;
	case ETypeKind::Option:
		Text.Append("Option(");
		AppendTypeDump(Text, Type.As<FOptionType>()->ValueType, bSortNamedElements);
		Text.Append(")");
		break;
	case ETypeKind::Map:
	{
		const FMapType& Map = *Type.As<FMapType>();
		AppendParts("Map(", Map.KeyType, Map.ValueType);
		Text.Append(Map.bWeak ? ", weak)" : ")");
		break;
	}
	case ETypeKind::Pointer:
	{
		const FPointerType& Pointer = *Type.As<FPointerType>();
		AppendParts("Pointer(", Pointer.NegativeValueType, Pointer.PositiveValueType);
		Text.Append(")");
		break;
	}
	case ETypeKind::Reference:
	{
		const FReferenceType& Reference = *Type.As<FReferenceType>();
		AppendParts("Reference(", Reference.NegativeValueType, Reference.PositiveValueType);
		Text.Append(")");
		break;
	}
	case ETypeKind::Tuple:
	{
		const FTupleType& Tuple = *Type.As<FTupleType>();
		TArray<TQueryHandle<FType>> Elements = Tuple.Elements.ToArray();
		if (bSortNamedElements)
		{
			Algo::StableSort(MakeArrayView(Elements).RightChop(Tuple.FirstNamedIndex), [](const TQueryHandle<FType>& Type1, const TQueryHandle<FType>& Type2)
			{
				return GetNormalType(Type1).Get()->As<FNamedType>()->Name < GetNormalType(Type2).Get()->As<FNamedType>()->Name;
			});
		}
		Text.Append("Tuple(");
		for (int32 Index = 0; Index < Elements.Num(); ++Index)
		{
			Text.Append(Index > 0 ? ", " : "");
			AppendTypeDump(Text, Elements[Index], bSortNamedElements);
		}
		if (Tuple.FirstNamedIndex != Tuple.Elements.Num())
		{
			Text.AppendFormat(" named from %d", Tuple.FirstNamedIndex);
		}
		Text.Append(")");
		break;
	}
	case ETypeKind::Named:
	{
		const FNamedType& Named = *Type.As<FNamedType>();
		Text.AppendFormat("Named(%s, ", Named.Name.AsCString());
		AppendTypeDump(Text, Named.ValueType, bSortNamedElements);
		Text.Append(Named.bHasValue ? ", has value)" : ")");
		break;
	}
	case ETypeKind::Function:
	{
		const FFunctionType& Function = *Type.As<FFunctionType>();
		AppendParts("Function(", Function.ParamsType, Function.ReturnType);
		Text.Append(", ");
		Text.Append(DumpEffectSet(Function.Effects));
		Text.Append(Function.bClosed ? ", closed" : "");
		if (Function.TypeVariables.Num() > 0)
		{
			const char* Separator = ", vars(";
			for (const TQueryHandle<FTypeVariableType>& TypeVariable : Function.TypeVariables)
			{
				const FTypeVariableType& Variable = *TypeVariable.Get();
				Text.Append(Separator);
				Separator = "; ";
				Text.AppendFormat("%s: ", Variable.Name.AsCString());
				AppendTypeDump(Text, Variable.NegativeType, bSortNamedElements);
				Text.Append(" .. ");
				AppendTypeDump(Text, Variable.PositiveType, bSortNamedElements);
				Text.Append(!Variable.ExplicitParamVariable.IsNullOrEmpty() ? " explicit" : "");
				if (!Variable.NegativeTypeVariable.IsNullOrEmpty())
				{
					Text.AppendFormat(" negative variable %s", Variable.NegativeTypeVariable.Get()->Name.AsCString());
				}
			}
			Text.Append(")");
		}
		Text.Append(Function.bImplicitlySpecialized ? ", implicitly specialized" : "");
		Text.Append(")");
		break;
	}
	case ETypeKind::Variable:
		Text.AppendFormat("Variable(%s)", Type.As<FTypeVariableType>()->Name.AsCString());
		break;
	case ETypeKind::Class:
	{
		const FClassType& Class = *Type.As<FClassType>();
		Text.AppendFormat("Class(%s%s", Class.bNegative ? "negative " : "", GetQualifiedName(Class.Definition).AsCString());
		if (Class.TypeVariableSubstitutions.Num() > 0)
		{
			const char* Separator = " [";
			for (const FTypeVariableSubstitution& Substitution : Class.TypeVariableSubstitutions)
			{
				// Not the second variable of an explicit type parameter: what the legacy compiler has for it depends on bodies
				const FTypeVariableType& TypeVariable = *Substitution.TypeVariable.Get();
				if (!TypeVariable.ExplicitParamVariable.IsNullOrEmpty() && TypeVariable.NegativeTypeVariable.IsNullOrEmpty())
				{
					continue;
				}
				Text.Append(Separator);
				Separator = ", ";
				Text.AppendFormat("%s := ", Substitution.TypeVariable.Get()->Name.AsCString());
				AppendTypeDump(Text, Substitution.NegativeType, bSortNamedElements);
				Text.Append(" / ");
				AppendTypeDump(Text, Substitution.PositiveType, bSortNamedElements);
			}
			Text.Append("]");
		}
		Text.Append(")");
		break;
	}
	case ETypeKind::Union:
	{
		// As a class: the polarity and what the type variables are, of a parametric union
		const FUnionType& Union = *Type.As<FUnionType>();
		Text.AppendFormat("Union(%s%s", Union.bNegative ? "negative " : "", GetQualifiedName(Union.Definition).AsCString());
		const char* Separator = " [";
		for (const FTypeVariableSubstitution& Substitution : Union.TypeVariableSubstitutions)
		{
			const FTypeVariableType& TypeVariable = *Substitution.TypeVariable.Get();
			if (!TypeVariable.ExplicitParamVariable.IsNullOrEmpty() && TypeVariable.NegativeTypeVariable.IsNullOrEmpty())
			{
				continue;
			}
			Text.Append(Separator);
			Separator = ", ";
			Text.AppendFormat("%s := ", TypeVariable.Name.AsCString());
			AppendTypeDump(Text, Substitution.NegativeType, bSortNamedElements);
			Text.Append(" / ");
			AppendTypeDump(Text, Substitution.PositiveType, bSortNamedElements);
		}
		Text.Append(Union.TypeVariableSubstitutions.Num() > 0 ? "])" : ")");
		break;
	}
	case ETypeKind::Module:
	case ETypeKind::Enumeration:
		Text.AppendFormat("%s(%s)", GetTypeKindName(Type.Kind), GetQualifiedName(static_cast<const FDefinitionType&>(Type).Definition).AsCString());
		break;
	case ETypeKind::Alias:
	{
		const FAliasType& Alias = *Type.As<FAliasType>();
		Text.AppendFormat("Alias(%s, ", GetQualifiedName(Alias.Definition).AsCString());
		AppendTypeDump(Text, Alias.AliasedType, bSortNamedElements);
		Text.Append(")");
		break;
	}
	case ETypeKind::Slot:
		// No output of a query has one
		checkNoEntry();
		break;
	default:
		check(GetGlobalTypeName(Type.Kind) != nullptr);
		Text.Append(GetTypeKindName(Type.Kind));
		break;
	}
}

PRAGMA_RESTORE_SWITCH_UNHANDLED_ENUM_CASE_WARNINGS

uLang::CUTF8String DumpType(const TQueryHandle<FType>& Type, bool bSortNamedElements)
{
	uLang::CUTF8StringBuilder Text;
	AppendTypeDump(Text, Type, bSortNamedElements);
	return Text.MoveToString();
}
