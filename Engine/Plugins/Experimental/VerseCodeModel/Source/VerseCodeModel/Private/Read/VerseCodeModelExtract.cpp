// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Read/VerseCodeModelExtract.h"

#include "Compiler/VerseCodeModelProgramReader.h"
#include "Read/VerseCodeModelExtractBody.h"

#include "Containers/ArrayView.h"
#include "Containers/Map.h"
#include "Containers/Set.h"
#include "Math/NumericLimits.h"
#include "Misc/Optional.h"
#include "Misc/Paths.h"
#include "Misc/ScopeExit.h"
#include "Nodes/VerseCodeModelBuilder.h"
#include "Nodes/VerseCodeModelField.h"
#include "Nodes/VerseCodeModelFunction.h"
#include "Nodes/VerseCodeModelValue.h"
#include "Types/VerseCodeModelClassHeader.h"
#include "Types/VerseCodeModelPath.h"
#include "UObject/NameTypes.h"
#include "VerseCodeModelInternal.h"
#include "VerseCodeModelLog.h"
#include "VerseCodeModelRefusal.h"
#include "VerseRuntimeValue.h"

#include "uLang/Semantics/AccessLevel.h"
#include "uLang/Semantics/Attributable.h"
#include "uLang/Semantics/DataDefinition.h"
#include "uLang/Semantics/Definition.h"
#include "uLang/Semantics/Effects.h"
#include "uLang/Semantics/Expression.h"
#include "uLang/Semantics/SemanticClass.h"
#include "uLang/Semantics/SemanticEnumeration.h"
#include "uLang/Semantics/SemanticFunction.h"
#include "uLang/Semantics/SemanticProgram.h"
#include "uLang/Semantics/SemanticScope.h"
#include "uLang/Semantics/SemanticTypes.h"
#include "uLang/Semantics/TypeAlias.h"
#include "uLang/Semantics/TypeVariable.h"
#include "uLang/Syntax/VstNode.h"

namespace UE::VerseCodeModel
{

static const uLang::CTypeBase* GetValueType(const uLang::CDataDefinition& Field)
{
	const uLang::CTypeBase* FieldType = Field.GetType();
	if (FieldType == nullptr)
	{
		return nullptr;
	}

	if (const uLang::CPointerType* PointerType = FieldType->GetNormalType().AsNullable<uLang::CPointerType>())
	{
		return PointerType->PositiveValueType();
	}

	return FieldType;
}

static const uLang::CTypeBase* GetElementType(const uLang::CTypeBase* ArrayType)
{
	const uLang::CArrayType* Array = ArrayType != nullptr
		? ArrayType->GetNormalType().AsNullable<uLang::CArrayType>()
		: nullptr;
	return Array != nullptr ? Array->GetElementType() : nullptr;
}

static const uLang::CTypeBase* GetOptionValueType(const uLang::CTypeBase* OptionType)
{
	const uLang::COptionType* Option = OptionType != nullptr
		? OptionType->GetNormalType().AsNullable<uLang::COptionType>()
		: nullptr;
	return Option != nullptr ? Option->GetValueType() : nullptr;
}

/** A tuple type the model has a form for: one whose elements are all positional, as a data member's always are. */
static const uLang::CTupleType* GetTupleType(const uLang::CTypeBase* Type)
{
	const uLang::CTupleType* Tuple = Type != nullptr ? Type->GetNormalType().AsNullable<uLang::CTupleType>() : nullptr;
	return Tuple != nullptr && Tuple->NumNonNamedElements() == Tuple->Num() ? Tuple : nullptr;
}

/** A map type the model has a form for: not a weak_map, which is a type of its own in Verse and spelled as a call. */
static const uLang::CMapType* GetMapType(const uLang::CTypeBase* Type)
{
	const uLang::CMapType* Map = Type != nullptr ? Type->GetNormalType().AsNullable<uLang::CMapType>() : nullptr;
	return Map != nullptr && !Map->IsWeak() ? Map : nullptr;
}

/**
 * The type of types that `subtype(t)` spells, the one the model has a form for: bounded below by false and above by the
 * class t, with or without the compiler's constraints (`castable_subtype(t)`, `concrete_subtype(t)`, both), which the
 * model keeps as the subtype's (GetSubtypeConstraint). Null for `type` alone, `supertype(t)` and `type(a, b)`.
 * GetTypeKind and ExtractType both decide from it, so that a field holds a reference exactly when its type is a subtype.
 */
static const uLang::CTypeType* GetSubtypeBound(const uLang::CTypeType& TypeType)
{
	const bool bIsBoundedBelowByFalse = TypeType.NegativeType() != nullptr && TypeType.NegativeType()->GetNormalType().GetKind() == uLang::ETypeKind::False;
	const bool bIsBoundedAboveByClass = TypeType.PositiveType() != nullptr && TypeType.PositiveType()->GetNormalType().GetKind() == uLang::ETypeKind::Class;
	return bIsBoundedBelowByFalse && bIsBoundedAboveByClass ? &TypeType : nullptr;
}

static EVerseCodeModelSubtypeConstraint GetSubtypeConstraint(const uLang::CTypeType& Bound)
{
	const bool bCastable = uLang::Enum_HasAnyFlags(Bound.Constraints(), uLang::ETypeConstraintFlags::Castable);
	const bool bConcrete = uLang::Enum_HasAnyFlags(Bound.Constraints(), uLang::ETypeConstraintFlags::Concrete);
	return bCastable && bConcrete ? EVerseCodeModelSubtypeConstraint::CastableConcrete
		: bCastable ? EVerseCodeModelSubtypeConstraint::Castable
		: bConcrete ? EVerseCodeModelSubtypeConstraint::Concrete
		: EVerseCodeModelSubtypeConstraint::None;
}

static const uLang::CClass* GetTypeClass(const uLang::CTypeBase* Type)
{
	return Type != nullptr ? Type->GetNormalType().AsNullable<uLang::CClass>() : nullptr;
}

static UE::Core::FVersePath GetTypeVersePath(const uLang::CTypeBase* Type)
{
	const uLang::CClass* Class = GetTypeClass(Type);
	return Class != nullptr ? Private::GetClassVersePath(*Class) : UE::Core::FVersePath();
}

/** Whether Class is /Verse.org/Assets/asset or derives from it: a class whose values MakeAsset makes, never an archetype. */
static bool IsAssetClass(const uLang::CClass& Class)
{
	static const UE::Core::FVersePath AssetVersePath = Private::MakeVersePath(TEXT("/Verse.org/Assets/asset"));
	for (const uLang::CClass* Current = &Class; Current != nullptr; Current = Current->_Superclass)
	{
		if (Private::GetClassVersePath(*Current) == AssetVersePath)
		{
			return true;
		}
	}
	return false;
}

static EVerseCodeModelNodeKind GetTypeKind(const uLang::CTypeBase* Type)
{
	if (Type == nullptr)
	{
		return EVerseCodeModelNodeKind::Unsupported;
	}

	switch (Type->GetNormalType().GetKind())
	{
	case uLang::ETypeKind::Logic:
		return EVerseCodeModelNodeKind::Logic;

	case uLang::ETypeKind::Int:
		return EVerseCodeModelNodeKind::Int;

	case uLang::ETypeKind::Float:
		return EVerseCodeModelNodeKind::Float;

	case uLang::ETypeKind::Rational:
		return EVerseCodeModelNodeKind::Rational;

	case uLang::ETypeKind::Char8:
		return EVerseCodeModelNodeKind::Char8;

	case uLang::ETypeKind::Char32:
		return EVerseCodeModelNodeKind::Char32;

	case uLang::ETypeKind::Class:
		return EVerseCodeModelNodeKind::Archetype;

	// Held by name: an enumerator.
	case uLang::ETypeKind::Enumeration:
		return EVerseCodeModelNodeKind::Reference;

	// Held by name: a class, where the declaration is `subtype(t)`, constrained or not; as ExtractType decides, no other
	// spelling of a type of types has a value here.
	case uLang::ETypeKind::Type:
		return GetSubtypeBound(Type->GetNormalType().AsChecked<uLang::CTypeType>()) != nullptr
			? EVerseCodeModelNodeKind::Reference
			: EVerseCodeModelNodeKind::Unsupported;

	case uLang::ETypeKind::Array:
	{
		const uLang::CTypeBase* ElementType = GetElementType(Type);
		if (ElementType != nullptr && ElementType->GetNormalType().GetKind() == uLang::ETypeKind::Char8)
		{
			return EVerseCodeModelNodeKind::String;
		}

		return GetTypeKind(ElementType) == EVerseCodeModelNodeKind::Unsupported
			? EVerseCodeModelNodeKind::Unsupported
			: EVerseCodeModelNodeKind::Array;
	}

	// A map is a value when both its key and its value are; which keys are comparable is the compiler's to check.
	case uLang::ETypeKind::Map:
	{
		const uLang::CMapType* Map = GetMapType(Type);
		return Map != nullptr
			&& GetTypeKind(Map->GetKeyType()) != EVerseCodeModelNodeKind::Unsupported
			&& GetTypeKind(Map->GetValueType()) != EVerseCodeModelNodeKind::Unsupported
			? EVerseCodeModelNodeKind::Map
			: EVerseCodeModelNodeKind::Unsupported;
	}

	// A tuple of one element has no value: nothing spells one, as `(x)` is x.
	case uLang::ETypeKind::Tuple:
	{
		const uLang::CTupleType* Tuple = GetTupleType(Type);
		if (Tuple == nullptr || Tuple->Num() == 1)
		{
			return EVerseCodeModelNodeKind::Unsupported;
		}

		for (const uLang::CTypeBase* ElementType : Tuple->GetElements())
		{
			if (GetTypeKind(ElementType) == EVerseCodeModelNodeKind::Unsupported)
			{
				return EVerseCodeModelNodeKind::Unsupported;
			}
		}

		return EVerseCodeModelNodeKind::Tuple;
	}

	// As an array: an option of what the model has no value for is not a value of its own either.
	case uLang::ETypeKind::Option:
		return GetTypeKind(GetOptionValueType(Type)) == EVerseCodeModelNodeKind::Unsupported
			? EVerseCodeModelNodeKind::Unsupported
			: EVerseCodeModelNodeKind::Option;

	default:
		return EVerseCodeModelNodeKind::Unsupported;
	}
}

struct FDefaultExpansion
{
	TArray<const uLang::CDataDefinition*> Members;

	TArray<const uLang::CClass*> Classes;

	/** The `external{}` members being built, outermost first: what a nested one is asked of the runtime as part of. */
	TArray<const uLang::CDataDefinition*> RuntimePath;

	/**
	 * Building an attribute's arguments, which the compiler evaluates: a class built there needs a constructor no more
	 * effectful than <computes>, and a member default a digest spells `external{}` has no runtime object to be read from.
	 */
	bool bInAttribute = false;
};

/** As the compiler checks a value built in an attribute's arguments, which allow only compile-time effects. */
static bool CanConstructInAttribute(const uLang::CClass& Class)
{
	constexpr uLang::SEffectSet AttributeEffects = uLang::EffectSets::Computes | uLang::EffectSets::Dictates;
	return AttributeEffects.HasAll(Class._ConstructorEffects);
}

static TSharedRef<FVerseCodeModelValue> MakeNotConstructibleInAttributeValue(const uLang::CClass& Class, const FVerseCodeModelType& DeclaredType)
{
	return FVerseCodeModelValue::Make<FVerseCodeModelUnsupportedValue>(
		FString::Printf(TEXT("%s cannot be built in an attribute"), *Private::ToFString(Class.AsNameCString())), DeclaredType);
}

/** How an archetype's text stands on one member: listed only for a member it writes or has to. */
struct FArchetypeMemberText
{
	FName Name;

	/** The class declares no default for the member. */
	bool bRequired = false;

	/** The text writes the member. */
	bool bInSource = false;

	/** What a written member holds once left out; null for a required one. */
	TSharedPtr<const FVerseCodeModelValue> Omitted;
};

static TArray<TPair<FName, TSharedRef<FVerseCodeModelValue>>> MakeArchetypeChildren(
	const uLang::CSemanticProgram& Program,
	const uLang::CClass& Class,
	const TArray<Private::FAstArchetypeArgument>& AstArguments,
	FDefaultExpansion& Expansion,
	TArray<FArchetypeMemberText>& OutMemberTexts);

static void SetArchetypeMemberTexts(FVerseCodeModelArchetypeValue& Archetype, TArray<FArchetypeMemberText>& MemberTexts)
{
	for (FArchetypeMemberText& MemberText : MemberTexts)
	{
		if (MemberText.bRequired)
		{
			FModelBuilder::SetArchetypeMemberRequired(Archetype, MemberText.Name);
		}
		if (MemberText.bInSource)
		{
			FModelBuilder::SetArchetypeMemberInSource(Archetype, MemberText.Name, MoveTemp(MemberText.Omitted));
		}
	}
}

static bool CanInstantiateSemanticClass(const uLang::CClass& Class);

static TSharedPtr<FVerseCodeModelValue> MakeRuntimeDefaultValue(
	TConstArrayView<const uLang::CDataDefinition*> RuntimePath,
	EVerseCodeModelNodeKind Kind,
	const FVerseCodeModelType& DeclaredType);

/**
 * Whether an alias is one of the language's own, defined in /Verse.org/Verse: `int`, `string` (an alias of `[]char`),
 * `any`. Those are read by what they stand for, not by name, so `string` is String and `any` is unsupported text; a
 * user's alias is read by name.
 */
static bool IsBuiltInAlias(const uLang::CTypeAlias& Alias)
{
	static const UE::Core::FVersePath BuiltInModulePath = MakeVersePath(TEXT("/Verse.org/Verse"));
	return GetVersePathParent(Private::GetVersePath(Alias)) == BuiltInModulePath;
}

static FVerseCodeModelType ExtractType(const uLang::CTypeBase* Type);

/**
 * The type arguments a parametric class was given, in parameter order: logic for `input_action(logic)`. The generic
 * itself gives its own type variables.
 */
static TArray<FVerseCodeModelType> ExtractTypeArguments(const uLang::CClass& Class)
{
	const bool bIsPositive = Class.IsPositiveType();
	const uLang::TArray<uLang::STypeVariableSubstitution>& Substitutions = bIsPositive ? Class._TypeVariableSubstitutions : Class._Negative->_TypeVariableSubstitutions;

	TArray<FVerseCodeModelType> TypeArguments;
	for (const uLang::STypeVariableSubstitution& Substitution : Substitutions)
	{
		// Trap: an explicit parameter `t:type` is two type variables, and only the one with a negative twin is the parameter
		// the source names; CClass::AsCodeRecursive skips the other the same way.
		if (Substitution._TypeVariable == nullptr || Substitution._TypeVariable->_ExplicitParam == nullptr || Substitution._TypeVariable->_NegativeTypeVariable == nullptr)
		{
			continue;
		}

		const uLang::CTypeBase* ArgumentType = bIsPositive ? Substitution._PositiveType : Substitution._NegativeType;
		FVerseCodeModelType TypeArgument = ExtractType(ArgumentType);
		TypeArguments.Add(TypeArgument.IsValid() ? MoveTemp(TypeArgument) : FVerseCodeModelType::Unsupported(TEXT("unknown type")));
	}

	return TypeArguments;
}

/**
 * The declared type a compiler type spells.
 *
 * Read before normalizing, which is what keeps a user's alias as the name the declaration wrote rather than what it
 * stands for; the language's own aliases fall through to their kind, so `string` is String and not an alias of
 * `[]char`. Anything the model has no form for keeps the compiler's spelling as text.
 */
static FVerseCodeModelType ExtractType(const uLang::CTypeBase* Type)
{
	if (Type == nullptr)
	{
		return FVerseCodeModelType();
	}

	if (const uLang::CAliasType* AliasType = Type->AsAliasType())
	{
		if (!IsBuiltInAlias(AliasType->GetDefinition()))
		{
			return FVerseCodeModelType::Named(Private::GetVersePath(AliasType->GetDefinition()));
		}
	}

	const uLang::CNormalType& NormalType = Type->GetNormalType();
	switch (NormalType.GetKind())
	{
	case uLang::ETypeKind::Logic:
		return FVerseCodeModelType::Logic();

	case uLang::ETypeKind::Int:
		return FVerseCodeModelType::Int();

	case uLang::ETypeKind::Float:
		return FVerseCodeModelType::Float();

	case uLang::ETypeKind::Rational:
		return FVerseCodeModelType::Rational();

	case uLang::ETypeKind::Char8:
		return FVerseCodeModelType::Char8();

	case uLang::ETypeKind::Char32:
		return FVerseCodeModelType::Char32();

	case uLang::ETypeKind::Class:
	{
		const uLang::CClass& Class = NormalType.AsChecked<uLang::CClass>();
		return FVerseCodeModelType::Named(Private::GetClassVersePath(Class), ExtractTypeArguments(Class));
	}

	case uLang::ETypeKind::Enumeration:
	{
		const uLang::CDefinition* Definition = NormalType.AsNominalType() != nullptr ? NormalType.AsNominalType()->Definition() : nullptr;
		return Definition != nullptr ? FVerseCodeModelType::Named(Private::GetVersePath(*Definition)) : FVerseCodeModelType::Unsupported(Private::ToFString(Type->AsCode()));
	}

	case uLang::ETypeKind::Array:
	{
		const uLang::CTypeBase* ElementType = NormalType.AsChecked<uLang::CArrayType>().GetElementType();
		if (ElementType != nullptr && ElementType->GetNormalType().GetKind() == uLang::ETypeKind::Char8)
		{
			return FVerseCodeModelType::String();
		}

		return FVerseCodeModelType::ArrayOf(ExtractType(ElementType));
	}

	case uLang::ETypeKind::Map:
		if (const uLang::CMapType* Map = GetMapType(Type))
		{
			FVerseCodeModelType KeyType = ExtractType(Map->GetKeyType());
			FVerseCodeModelType ValueType = ExtractType(Map->GetValueType());
			return FVerseCodeModelType::Map(
				KeyType.IsValid() ? MoveTemp(KeyType) : FVerseCodeModelType::Unsupported(TEXT("unknown type")),
				ValueType.IsValid() ? MoveTemp(ValueType) : FVerseCodeModelType::Unsupported(TEXT("unknown type")));
		}
		return FVerseCodeModelType::Unsupported(Private::ToFString(Type->AsCode()));

	case uLang::ETypeKind::Tuple:
		if (const uLang::CTupleType* Tuple = GetTupleType(Type))
		{
			TArray<FVerseCodeModelType> ElementTypes;
			for (const uLang::CTypeBase* ElementType : Tuple->GetElements())
			{
				FVerseCodeModelType Element = ExtractType(ElementType);
				ElementTypes.Add(Element.IsValid() ? MoveTemp(Element) : FVerseCodeModelType::Unsupported(TEXT("unknown type")));
			}
			return FVerseCodeModelType::Tuple(MoveTemp(ElementTypes));
		}
		return FVerseCodeModelType::Unsupported(Private::ToFString(Type->AsCode()));

	case uLang::ETypeKind::Option:
		return FVerseCodeModelType::OptionOf(ExtractType(NormalType.AsChecked<uLang::COptionType>().GetValueType()));

	case uLang::ETypeKind::Type:
		if (const uLang::CTypeType* Bound = GetSubtypeBound(NormalType.AsChecked<uLang::CTypeType>()))
		{
			return FVerseCodeModelType::SubtypeOf(ExtractType(Bound->PositiveType()), GetSubtypeConstraint(*Bound));
		}

		return FVerseCodeModelType::Unsupported(Private::ToFString(Type->AsCode()));

	default:
		return FVerseCodeModelType::Unsupported(Private::ToFString(Type->AsCode()));
	}
}

/** A map entry as the model holds it: a tuple of the key and the value, declared as the pair of their types. */
static TSharedRef<FVerseCodeModelTupleValue> MakeMapEntry(const uLang::CMapType& Map, TSharedRef<FVerseCodeModelValue> Key, TSharedRef<FVerseCodeModelValue> Value)
{
	FVerseCodeModelType PairType = FVerseCodeModelType::Tuple({ ExtractType(Map.GetKeyType()), ExtractType(Map.GetValueType()) });
	return FVerseCodeModelValue::Make<FVerseCodeModelTupleValue>(TArray<TSharedRef<FVerseCodeModelValue>>{ MoveTemp(Key), MoveTemp(Value) }, MoveTemp(PairType));
}

static TSharedRef<FVerseCodeModelValue> MakeDefaultValueForType(
	const uLang::CSemanticProgram& Program,
	const uLang::CTypeBase* Type,
	FDefaultExpansion& Expansion);

static TSharedRef<FVerseCodeModelTupleValue> MakeDefaultMapEntry(const uLang::CSemanticProgram& Program, const uLang::CMapType& Map, FDefaultExpansion& Expansion)
{
	return MakeMapEntry(Map, MakeDefaultValueForType(Program, Map.GetKeyType(), Expansion), MakeDefaultValueForType(Program, Map.GetValueType(), Expansion));
}

static TSharedRef<FVerseCodeModelValue> MakeDefaultValueForType(
	const uLang::CSemanticProgram& Program,
	const uLang::CTypeBase* Type,
	FDefaultExpansion& Expansion)
{	const FVerseCodeModelType DeclaredType = ExtractType(Type);

	switch (GetTypeKind(Type))
	{
	case EVerseCodeModelNodeKind::Logic:
		return FVerseCodeModelValue::Make<FVerseCodeModelLogicValue>(false, DeclaredType);

	case EVerseCodeModelNodeKind::Int:
		return FVerseCodeModelValue::Make<FVerseCodeModelIntValue>(0, DeclaredType);

	case EVerseCodeModelNodeKind::Float:
		return FVerseCodeModelValue::Make<FVerseCodeModelFloatValue>(0.0, DeclaredType);

	case EVerseCodeModelNodeKind::Rational:
		return FVerseCodeModelValue::Make<FVerseCodeModelRationalValue>(FVerseCodeModelRational(), DeclaredType);

	case EVerseCodeModelNodeKind::String:
		return FVerseCodeModelValue::Make<FVerseCodeModelStringValue>(FString(), DeclaredType);

	case EVerseCodeModelNodeKind::Char8:
		return FVerseCodeModelValue::Make<FVerseCodeModelChar8Value>(static_cast<uint8>(0), DeclaredType);

	case EVerseCodeModelNodeKind::Char32:
		return FVerseCodeModelValue::Make<FVerseCodeModelChar32Value>(static_cast<uint32>(0), DeclaredType);

	case EVerseCodeModelNodeKind::Archetype:
	{
		const uLang::CClass* Class = GetTypeClass(Type);
		// What an empty option or an added element of an asset class starts from: an asset with no path yet, for a
		// MakeAsset call to fill. An archetype of the class would spell `mesh{}`, which no source compiles.
		if (Class != nullptr && IsAssetClass(*Class))
		{
			return FVerseCodeModelValue::Make<FVerseCodeModelAssetValue>(Private::GetClassVersePath(*Class), FString(), DeclaredType);
		}

		if (Class != nullptr && Expansion.bInAttribute && !CanConstructInAttribute(*Class))
		{
			return MakeNotConstructibleInAttributeValue(*Class, DeclaredType);
		}

		if (Class == nullptr || Expansion.Classes.Contains(Class))
		{
			return FVerseCodeModelValue::Make<FVerseCodeModelArchetypeValue>(
				GetTypeVersePath(Type), Class != nullptr ? ExtractTypeArguments(*Class) : TArray<FVerseCodeModelType>(),
				TArray<TPair<FName, TSharedRef<FVerseCodeModelValue>>>(), DeclaredType,
				Class != nullptr && CanInstantiateSemanticClass(*Class));
		}

		Expansion.Classes.Push(Class);
		TArray<FArchetypeMemberText> MemberTexts;
		TArray<TPair<FName, TSharedRef<FVerseCodeModelValue>>> Children = MakeArchetypeChildren(Program, *Class, {}, Expansion, MemberTexts);
		Expansion.Classes.Pop();

		const TSharedRef<FVerseCodeModelArchetypeValue> Archetype = FVerseCodeModelValue::Make<FVerseCodeModelArchetypeValue>(
			Private::GetClassVersePath(*Class), ExtractTypeArguments(*Class), MoveTemp(Children), DeclaredType,
			CanInstantiateSemanticClass(*Class));
		SetArchetypeMemberTexts(*Archetype, MemberTexts);
		return Archetype;
	}

	case EVerseCodeModelNodeKind::Array:
		return FVerseCodeModelValue::Make<FVerseCodeModelArrayValue>(
			TArray<TSharedRef<FVerseCodeModelValue>>(),
			FVerseCodeModelDefaultValue(MakeDefaultValueForType(Program, GetElementType(Type), Expansion)),
			DeclaredType);

	case EVerseCodeModelNodeKind::Map:
		return FVerseCodeModelValue::Make<FVerseCodeModelMapValue>(
			TArray<TSharedRef<FVerseCodeModelTupleValue>>(),
			FVerseCodeModelDefaultValue(MakeDefaultMapEntry(Program, *GetMapType(Type), Expansion)),
			DeclaredType);

	case EVerseCodeModelNodeKind::Tuple:
	{		TArray<TSharedRef<FVerseCodeModelValue>> Elements;
		for (const uLang::CTypeBase* ElementType : GetTupleType(Type)->GetElements())
		{
			Elements.Add(MakeDefaultValueForType(Program, ElementType, Expansion));
		}
		return FVerseCodeModelValue::Make<FVerseCodeModelTupleValue>(MoveTemp(Elements), DeclaredType);
	}

	case EVerseCodeModelNodeKind::Option:
		return FVerseCodeModelValue::Make<FVerseCodeModelOptionValue>(
			TSharedPtr<FVerseCodeModelValue>(),
			FVerseCodeModelDefaultValue(MakeDefaultValueForType(Program, GetOptionValueType(Type), Expansion)),
			DeclaredType);

	// Nothing names itself, so the default is a reference to nothing: what an added array element starts as,
	// until something is picked for it.
	case EVerseCodeModelNodeKind::Reference:
		return FVerseCodeModelValue::Make<FVerseCodeModelReferenceValue>(UE::Core::FVersePath(), DeclaredType);

	default:
		return FVerseCodeModelValue::Make<FVerseCodeModelUnsupportedValue>(
			Type != nullptr ? Private::ToFString(Type->AsCode()) : TEXT("unknown type"),
			DeclaredType.IsValid() ? DeclaredType : FVerseCodeModelType::Unsupported(TEXT("unknown type")));
	}
}

static TSharedPtr<FVerseCodeModelValue> MakeExternalDefaultValue(
	const uLang::CSemanticProgram& Program,
	EVerseCodeModelNodeKind Kind,
	const uLang::CTypeBase* DeclaredType,
	FDefaultExpansion& Expansion)
{
	switch (Kind)
	{
	case EVerseCodeModelNodeKind::Logic:
	case EVerseCodeModelNodeKind::Int:
	case EVerseCodeModelNodeKind::Float:
	case EVerseCodeModelNodeKind::Rational:
	case EVerseCodeModelNodeKind::String:
	case EVerseCodeModelNodeKind::Char8:
	case EVerseCodeModelNodeKind::Char32:
	case EVerseCodeModelNodeKind::Archetype:
	case EVerseCodeModelNodeKind::Array:
	case EVerseCodeModelNodeKind::Option:
	case EVerseCodeModelNodeKind::Tuple:
	case EVerseCodeModelNodeKind::Map:
		return MakeDefaultValueForType(Program, DeclaredType, Expansion);
	default:
		return nullptr;
	}
}

/**
 * The fraction a rational's initializer spells with integer literals: `3`, `-3`, and `2/3 or X`, the form that makes a
 * division, which may fail, an initializer. Unset for anything else, a zero denominator included.
 *
 * What follows `or` is not read: with literal operands and a denominator that is not zero, the division cannot fail.
 */
static TOptional<FVerseCodeModelRational> ReadFraction(const uLang::CExpressionBase& Expression)
{
	const uLang::CExpressionBase& Authored = Private::GetAuthoredValueExpression(Expression);
	switch (Authored.GetNodeType())
	{
	case uLang::EAstNodeType::Literal_Number:
	{
		const uLang::CExprNumber& Number = static_cast<const uLang::CExprNumber&>(Authored);
		if (Number.IsFloat())
		{
			return TOptional<FVerseCodeModelRational>();
		}

		return FVerseCodeModelRational{ static_cast<int64>(Number.GetIntValue()), 1 };
	}

	case uLang::EAstNodeType::Invoke_UnaryArithmetic:
	{
		const TOptional<FVerseCodeModelRational> Operand = ReadFraction(*static_cast<const uLang::CExprUnaryArithmetic&>(Authored).Operand());
		if (!Operand.IsSet() || Operand->Numerator == MIN_int64)
		{
			return TOptional<FVerseCodeModelRational>();
		}

		return FVerseCodeModelRational{ -Operand->Numerator, Operand->Denominator };
	}

	case uLang::EAstNodeType::Invoke_BinaryArithmetic:
	{
		const uLang::CExprBinaryArithmetic& Arithmetic = static_cast<const uLang::CExprBinaryArithmetic&>(Authored);
		const uLang::CExpressionBase& Argument = Private::GetAuthoredValueExpression(*Arithmetic.GetArgument());
		if (Arithmetic.Op() != uLang::CExprBinaryArithmetic::EOp::Div || Argument.GetNodeType() != uLang::EAstNodeType::Invoke_MakeTuple)
		{
			return TOptional<FVerseCodeModelRational>();
		}

		const uLang::CExprMakeTuple& Operands = static_cast<const uLang::CExprMakeTuple&>(Argument);
		if (Operands.SubExprNum() != 2)
		{
			return TOptional<FVerseCodeModelRational>();
		}

		const TOptional<FVerseCodeModelRational> Numerator = ReadFraction(*Operands.GetSubExprs()[0]);
		const TOptional<FVerseCodeModelRational> Denominator = ReadFraction(*Operands.GetSubExprs()[1]);
		if (!Numerator.IsSet() || !Denominator.IsSet() || Numerator->Denominator != 1 || Denominator->Denominator != 1 || Denominator->Numerator == 0)
		{
			return TOptional<FVerseCodeModelRational>();
		}

		return FVerseCodeModelRational{ Numerator->Numerator, Denominator->Numerator };
	}

	case uLang::EAstNodeType::Invoke_ShortCircuitOr:
	{
		const uLang::TSPtr<uLang::CExpressionBase>& Lhs = static_cast<const uLang::CExprShortCircuitOr&>(Authored).Lhs();
		return Lhs.IsValid() ? ReadFraction(*Lhs) : TOptional<FVerseCodeModelRational>();
	}

	default:
		return TOptional<FVerseCodeModelRational>();
	}
}

static const uLang::CExpressionBase* GetFieldValueExpression(const uLang::CDataDefinition& Field)
{
	const uLang::CExprDefinition* FieldAst = Field.GetAstNode();
	return FieldAst != nullptr ? FieldAst->Value().Get() : nullptr;
}

static TSharedRef<FVerseCodeModelValue> MakeValueFromExpression(
	const uLang::CSemanticProgram& Program,
	const uLang::CExpressionBase* Expression,
	const uLang::CTypeBase* DeclaredType,
	FDefaultExpansion& Expansion);

/** Whether an attribute class declares Member: such a class has no object in the running program to read a default from. */
static bool IsAttributeClassMember(const uLang::CSemanticProgram& Program, const uLang::CDataDefinition& Member)
{
	const uLang::CClass* Owner = Member._EnclosingScope.AsClass();
	return Owner != nullptr && Program._attributeClass != nullptr && Owner->IsSubtypeOf(*Program._attributeClass);
}

static TSharedRef<FVerseCodeModelValue> MakeUnauthoredMemberValue(
	const uLang::CSemanticProgram& Program,
	const uLang::CDataDefinition& Member,
	FDefaultExpansion& Expansion)
{
	const uLang::CTypeBase* DeclaredType = GetValueType(Member);
	const EVerseCodeModelNodeKind DeclaredKind = GetTypeKind(DeclaredType);

	bool bIsExternal = false;
	const uLang::CExpressionBase* DefaultExpression = GetFieldValueExpression(Member);
	if (DefaultExpression != nullptr && !Expansion.Members.Contains(&Member))
	{
		Expansion.Members.Push(&Member);
		TSharedRef<FVerseCodeModelValue> Default = MakeValueFromExpression(Program, DefaultExpression, DeclaredType, Expansion);
		Expansion.Members.Pop();

		// An initializer held as an expression is what the class declares as much as a literal is: never a type default
		// the class does not declare in its place.
		if (Default->GetNodeKind() == DeclaredKind || Default->IsA<FVerseCodeModelExpressionValue>())
		{
			return Default;
		}

		bIsExternal = Private::GetAuthoredValueExpression(*DefaultExpression).GetNodeType() == uLang::EAstNodeType::External;
	}

	// A program that parses a digest in place of the source, as the native packages' program does before the editor's first
	// compile, holds `external{}` for the default, and an attribute class has no object in the running program to read it
	// from: an unknown default, rather than a type default the source may not declare. The attribute class's own field reads
	// the same, so an archetype made from the class starts as one a build reads. Scalars only so far: a struct or an
	// array is still unsupported there.
	if (bIsExternal && (Expansion.bInAttribute || IsAttributeClassMember(Program, Member)))
	{
		const FVerseCodeModelType Declared = ExtractType(DeclaredType);
		const bool bIsScalar = DeclaredKind == EVerseCodeModelNodeKind::Logic
			|| DeclaredKind == EVerseCodeModelNodeKind::Int
			|| DeclaredKind == EVerseCodeModelNodeKind::Float
			|| DeclaredKind == EVerseCodeModelNodeKind::Rational
			|| DeclaredKind == EVerseCodeModelNodeKind::String
			|| DeclaredKind == EVerseCodeModelNodeKind::Char8
			|| DeclaredKind == EVerseCodeModelNodeKind::Char32;
		if (bIsScalar && Declared.IsValid())
		{
			return FVerseCodeModelValue::Make<FVerseCodeModelUnknownDefaultValue>(
				FVerseCodeModelDefaultValue(MakeDefaultValueForType(Program, DeclaredType, Expansion)), Declared);
		}

		return FVerseCodeModelValue::Make<FVerseCodeModelUnsupportedValue>(
			TEXT("external"), Declared.IsValid() ? Declared : FVerseCodeModelType::Unsupported(TEXT("external")));
	}

	// A digest spells every initialized member `external{}`, so the runtime is the only place its value is still
	// recorded. The member stays on the runtime path while its type default is built below, so that the members
	// of a composite ask as part of it: transform's Scale is (1,1,1) where a lone vector3 is zero.
	if (bIsExternal)
	{
		Expansion.RuntimePath.Push(&Member);
	}
	ON_SCOPE_EXIT
	{
		if (bIsExternal)
		{
			Expansion.RuntimePath.Pop();
		}
	};

	if (bIsExternal)
	{
		if (const TSharedPtr<FVerseCodeModelValue> RuntimeDefault =
				MakeRuntimeDefaultValue(Expansion.RuntimePath, DeclaredKind, ExtractType(DeclaredType)))
		{
			return RuntimeDefault.ToSharedRef();
		}
	}

	const TSharedPtr<FVerseCodeModelValue> ExternalDefault =
		MakeExternalDefaultValue(Program, DeclaredKind, DeclaredType, Expansion);
	if (ExternalDefault.IsValid())
	{
		return ExternalDefault.ToSharedRef();
	}

	const FVerseCodeModelType Declared = ExtractType(DeclaredType);

	return FVerseCodeModelValue::Make<FVerseCodeModelUnsupportedValue>(
		Declared.IsValid() ? Declared.ToDisplayText() : TEXT("unset member"),
		Declared.IsValid() ? Declared : FVerseCodeModelType::Unsupported(TEXT("unset member")));
}

/**
 * An authored initializer the catalog has no value for, held as the expression it spells; an unsupported value named
 * after the compiler's node only when the syntax gives the tree no text to hold.
 */
static TSharedRef<FVerseCodeModelValue> MakeExpressionValue(
	const uLang::CSemanticProgram& Program,
	const uLang::CExpressionBase& Authored,
	const FVerseCodeModelType& Declared)
{
	TSharedRef<FVerseCodeModelExpr> Expression = FBodyExtractor::ExtractExpression(Program, Authored);
	if (Expression->ToVerseText().IsEmpty())
	{
		return FVerseCodeModelValue::Make<FVerseCodeModelUnsupportedValue>(
			Private::ToFString(uLang::GetAstNodeTypeInfo(Authored.GetNodeType())._CppClassName), Declared);
	}

	return FVerseCodeModelValue::Make<FVerseCodeModelExpressionValue>(MoveTemp(Expression), Declared);
}

static TSharedRef<FVerseCodeModelValue> MakeValueFromExpression(
	const uLang::CSemanticProgram& Program,
	const uLang::CExpressionBase* Expression,
	const uLang::CTypeBase* DeclaredType,
	FDefaultExpansion& Expansion)
{
	FVerseCodeModelType Declared = ExtractType(DeclaredType);
	if (!Declared.IsValid())
	{
		Declared = FVerseCodeModelType::Unsupported(TEXT("unknown type"));
	}

	if (Expression == nullptr)
	{
		return FVerseCodeModelValue::Make<FVerseCodeModelUnsupportedValue>(
			TEXT("argument with no value"), Declared);
	}

	const uLang::CExpressionBase& Authored = Private::GetAuthoredValueExpression(*Expression);

	// Read before the switch: a rational's initializer is an integer literal or a division inside an `or`, neither a
	// rational to the compiler until the IR. Asked of the compiler's type, which sees through an alias.
	if (GetTypeKind(DeclaredType) == EVerseCodeModelNodeKind::Rational)
	{
		if (const TOptional<FVerseCodeModelRational> Fraction = ReadFraction(Authored))
		{
			return FVerseCodeModelValue::Make<FVerseCodeModelRationalValue>(*Fraction, Declared);
		}

		if (Authored.GetNodeType() != uLang::EAstNodeType::External)
		{
			UE_LOGF(LogVerseCodeModel, Log, "A rational's initializer is no fraction of integer literals (AST node type %d), so it is not read as a rational.",
				static_cast<int32>(Authored.GetNodeType()));
		}
	}

	switch (Authored.GetNodeType())
	{
	case uLang::EAstNodeType::Invoke_ArchetypeInstantiation:
	{
		const uLang::CExprArchetypeInstantiation& Instantiation =
			static_cast<const uLang::CExprArchetypeInstantiation&>(Authored);

		TArray<Private::FAstArchetypeArgument> AstArguments;
		Private::GetArchetypeArguments(Instantiation, AstArguments);

		const uLang::CClass* ArchetypeClass = Instantiation.GetClassOrInterface(Program);
		if (ArchetypeClass != nullptr && Expansion.bInAttribute && !CanConstructInAttribute(*ArchetypeClass))
		{
			return MakeNotConstructibleInAttributeValue(*ArchetypeClass, Declared);
		}

		TArray<FArchetypeMemberText> MemberTexts;
		const TSharedRef<FVerseCodeModelArchetypeValue> Archetype = FVerseCodeModelValue::Make<FVerseCodeModelArchetypeValue>(
			ArchetypeClass != nullptr ? Private::GetClassVersePath(*ArchetypeClass) : UE::Core::FVersePath(),
			ArchetypeClass != nullptr ? ExtractTypeArguments(*ArchetypeClass) : TArray<FVerseCodeModelType>(),
			ArchetypeClass != nullptr
				? MakeArchetypeChildren(Program, *ArchetypeClass, AstArguments, Expansion, MemberTexts)
				: TArray<TPair<FName, TSharedRef<FVerseCodeModelValue>>>(),
			Declared,
			ArchetypeClass != nullptr && CanInstantiateSemanticClass(*ArchetypeClass));
		SetArchetypeMemberTexts(*Archetype, MemberTexts);
		return Archetype;
	}

	case uLang::EAstNodeType::Invoke_MakeArray:
	{
		const uLang::CExprMakeArray& MakeArray = static_cast<const uLang::CExprMakeArray&>(Authored);

		const uLang::CTypeBase* ElementType = GetElementType(DeclaredType);
		if (ElementType == nullptr)
		{
			ElementType = GetElementType(MakeArray.GetArrayType(Program));
		}

		// An array of elements the model has no value for is itself not a value here, but it is still declared as
		// the array: the stand-in keeps the field's type, not the element's.
		TSharedRef<FVerseCodeModelValue> DefaultElement = MakeDefaultValueForType(Program, ElementType, Expansion);
		if (DefaultElement->IsA<FVerseCodeModelUnsupportedValue>())
		{
			return MakeExpressionValue(Program, Authored, Declared);
		}

		TArray<TSharedRef<FVerseCodeModelValue>> Elements;
		Elements.Reserve(MakeArray.SubExprNum());
		for (const uLang::TSRef<uLang::CExpressionBase>& Element : MakeArray.GetSubExprs())
		{
			Elements.Emplace(MakeValueFromExpression(Program, Element.Get(), ElementType, Expansion));
		}

		return FVerseCodeModelValue::Make<FVerseCodeModelArrayValue>(
			MoveTemp(Elements), FVerseCodeModelDefaultValue(MoveTemp(DefaultElement)), Declared);
	}

	// `false` for an option is a CExprMakeOption with no operand; `option{x}` has x as its operand.
	case uLang::EAstNodeType::Invoke_MakeOption:
	{
		const uLang::CExprMakeOption& MakeOption = static_cast<const uLang::CExprMakeOption&>(Authored);

		const uLang::CTypeBase* ValueType = GetOptionValueType(DeclaredType);
		if (ValueType == nullptr)
		{
			ValueType = GetOptionValueType(MakeOption.GetOptionType(Program));
		}

		TSharedRef<FVerseCodeModelValue> DefaultValue = MakeDefaultValueForType(Program, ValueType, Expansion);
		if (DefaultValue->IsA<FVerseCodeModelUnsupportedValue>())
		{
			return MakeExpressionValue(Program, Authored, Declared);
		}

		const uLang::TSPtr<uLang::CExpressionBase>& Operand = MakeOption.Operand();
		TSharedPtr<FVerseCodeModelValue> Held = Operand.IsValid()
			? MakeValueFromExpression(Program, Operand.Get(), ValueType, Expansion).ToSharedPtr()
			: TSharedPtr<FVerseCodeModelValue>();

		return FVerseCodeModelValue::Make<FVerseCodeModelOptionValue>(
			MoveTemp(Held), FVerseCodeModelDefaultValue(MoveTemp(DefaultValue)), Declared);
	}

	// Each entry `k => v` is a CExprFunctionLiteral whose domain is the key and whose range is the value.
	case uLang::EAstNodeType::Invoke_MakeMap:
	{
		const uLang::CExprMakeMap& MakeMap = static_cast<const uLang::CExprMakeMap&>(Authored);
		const uLang::CMapType* MapType = GetMapType(DeclaredType);
		if (MapType == nullptr)
		{
			MapType = GetMapType(MakeMap.GetMapType(Program));
		}

		if (MapType == nullptr || GetTypeKind(MapType) != EVerseCodeModelNodeKind::Map)
		{
			break;
		}

		TArray<TSharedRef<FVerseCodeModelTupleValue>> Entries;
		Entries.Reserve(MakeMap.SubExprNum());
		for (const uLang::TSRef<uLang::CExpressionBase>& Entry : MakeMap.GetSubExprs())
		{
			if (Entry->GetNodeType() != uLang::EAstNodeType::Literal_Function)
			{
				return MakeExpressionValue(Program, Authored, Declared);
			}

			const uLang::CExprFunctionLiteral& Pair = static_cast<const uLang::CExprFunctionLiteral&>(*Entry);
			Entries.Add(MakeMapEntry(
				*MapType,
				MakeValueFromExpression(Program, Pair.Domain().Get(), MapType->GetKeyType(), Expansion),
				MakeValueFromExpression(Program, Pair.Range().Get(), MapType->GetValueType(), Expansion)));
		}

		return FVerseCodeModelValue::Make<FVerseCodeModelMapValue>(
			MoveTemp(Entries), FVerseCodeModelDefaultValue(MakeDefaultMapEntry(Program, *MapType, Expansion)), Declared);
	}

	case uLang::EAstNodeType::Invoke_MakeTuple:	{
		const uLang::CExprMakeTuple& MakeTuple = static_cast<const uLang::CExprMakeTuple&>(Authored);
		const uLang::CTupleType* TupleType = GetTupleType(DeclaredType);
		if (TupleType == nullptr)
		{
			TupleType = GetTupleType(MakeTuple.GetTupleType(Program));
		}

		if (TupleType == nullptr || TupleType->Num() != MakeTuple.SubExprNum() || GetTypeKind(TupleType) != EVerseCodeModelNodeKind::Tuple)
		{
			break;
		}

		TArray<TSharedRef<FVerseCodeModelValue>> Elements;
		Elements.Reserve(MakeTuple.SubExprNum());
		for (int32 Index = 0; Index < MakeTuple.SubExprNum(); ++Index)
		{
			Elements.Add(MakeValueFromExpression(Program, MakeTuple.GetSubExprs()[Index].Get(), (*TupleType)[Index], Expansion));
		}

		return FVerseCodeModelValue::Make<FVerseCodeModelTupleValue>(MoveTemp(Elements), Declared);
	}

	case uLang::EAstNodeType::External:
		return FVerseCodeModelValue::Make<FVerseCodeModelUnsupportedValue>(TEXT("external"), Declared);

	case uLang::EAstNodeType::Literal_Logic:
		return FVerseCodeModelValue::Make<FVerseCodeModelLogicValue>(
			static_cast<const uLang::CExprLogic&>(Authored)._Value, Declared);

	case uLang::EAstNodeType::Literal_Number:
	{
		const uLang::CExprNumber& Number = static_cast<const uLang::CExprNumber&>(Authored);
		if (Number.IsFloat())
		{
			return FVerseCodeModelValue::Make<FVerseCodeModelFloatValue>(Number.GetFloatValue(), Declared);
		}

		return FVerseCodeModelValue::Make<FVerseCodeModelIntValue>(Number.GetIntValue(), Declared);
	}

	case uLang::EAstNodeType::Literal_Char:
	{
		const uLang::CExprChar& Char = static_cast<const uLang::CExprChar&>(Authored);
		switch (Char._Type)
		{
		case uLang::CExprChar::EType::UTF8CodeUnit:
			return FVerseCodeModelValue::Make<FVerseCodeModelChar8Value>(static_cast<uint8>(Char._CodePoint), Declared);
		case uLang::CExprChar::EType::UnicodeCodePoint:
			return FVerseCodeModelValue::Make<FVerseCodeModelChar32Value>(static_cast<uint32>(Char._CodePoint), Declared);
		}
		break;
	}

	case uLang::EAstNodeType::Literal_String:
		return FVerseCodeModelValue::Make<FVerseCodeModelStringValue>(
			Private::ToFString(static_cast<const uLang::CExprString&>(Authored)._String), Declared);

	case uLang::EAstNodeType::Literal_Enum:
		if (const uLang::CEnumerator* Enumerator = static_cast<const uLang::CExprEnumLiteral&>(Authored)._Enumerator)
		{
			return FVerseCodeModelValue::Make<FVerseCodeModelReferenceValue>(Private::GetVersePath(*Enumerator), Declared);
		}
		break;

	// A class named where the declaration has no reference for it - `type`, `supertype(t)` - is no reference
	// either, so that the declared type and the value never disagree on whether a class is held by name: it is held as
	// the expression it spells.
	case uLang::EAstNodeType::Identifier_Class:
		if (DeclaredType != nullptr && GetTypeKind(DeclaredType) != EVerseCodeModelNodeKind::Reference)
		{
			break;
		}

		if (const uLang::CClass* NamedClass = static_cast<const uLang::CExprIdentifierClass&>(Authored).GetClass(Program))
		{
			return FVerseCodeModelValue::Make<FVerseCodeModelReferenceValue>(Private::GetClassVersePath(*NamedClass), Declared);
		}
		break;

	case uLang::EAstNodeType::Invoke_Invocation:
		// Before any other call: a message is held as the text its source spells, not as the call the compiler makes of it.
		if (const uLang::CExprString* MessageText = Private::GetMessageLiteralText(Authored))
		{
			return FVerseCodeModelValue::Make<FVerseCodeModelStringValue>(Private::ToFString(MessageText->_String), Declared);
		}

		if (const uLang::CExprMakeTuple* Arguments = Private::GetMakeAssetArguments(Authored))
		{
			const uLang::CClass* AssetClass =
				static_cast<const uLang::CExprIdentifierClass&>(*Arguments->GetSubExprs()[0]).GetClass(Program);
			if (AssetClass != nullptr && AssetClass->Definition() != nullptr)
			{
				return FVerseCodeModelValue::Make<FVerseCodeModelAssetValue>(
					Private::GetVersePath(*AssetClass->Definition()),
					Private::ToFString(static_cast<const uLang::CExprString&>(*Arguments->GetSubExprs()[1])._String),
					Declared);
			}
		}
		break;

	default:
		break;
	}

	return MakeExpressionValue(Program, Authored, Declared);
}

static TArray<TPair<FName, TSharedRef<FVerseCodeModelValue>>> MakeArchetypeChildren(
	const uLang::CSemanticProgram& Program,
	const uLang::CClass& Class,
	const TArray<Private::FAstArchetypeArgument>& AstArguments,
	FDefaultExpansion& Expansion,
	TArray<FArchetypeMemberText>& OutMemberTexts)
{
	TArray<TPair<FName, TSharedRef<FVerseCodeModelValue>>> Children;
	for (const uLang::TSRef<uLang::CDefinition>& Definition : Class.GetDefinitions())
	{
		const uLang::CDataDefinition* Member = Definition->AsNullable<uLang::CDataDefinition>();
		if (Member == nullptr)
		{
			continue;
		}

		const FName MemberName(*Private::ToFString(Member->AsNameCString()));

		const Private::FAstArchetypeArgument* AstArgument = AstArguments.FindByPredicate(
			[MemberName](const Private::FAstArchetypeArgument& Candidate)
			{
				return Candidate.Name.IsEqual(MemberName, ENameCase::CaseSensitive);
			});

		if (AstArgument != nullptr)
		{
			Children.Emplace(MemberName, MakeValueFromExpression(Program, AstArgument->Value, GetValueType(*Member), Expansion));
		}
		else
		{
			Children.Emplace(MemberName, MakeUnauthoredMemberValue(Program, *Member, Expansion));
		}

		const bool bRequired = !FExtractor::HasDeclaredDefault(*Member);
		if (AstArgument != nullptr || bRequired)
		{
			OutMemberTexts.Add({ MemberName, bRequired, AstArgument != nullptr,
				AstArgument != nullptr && !bRequired ? MakeUnauthoredMemberValue(Program, *Member, Expansion).ToSharedPtr() : TSharedPtr<FVerseCodeModelValue>() });
		}
	}

	// Then what the supertypes declare, nearest first, so an archetype can set an inherited member: `derived{BaseMember := 1}`.
	// One the archetype does not write is an unknown default, which the writer leaves out, rather than the default the class
	// declares: printed, that would read as the archetype's own opinion.
	TArray<const uLang::CClass*> Supertypes;
	if (Class._Superclass != nullptr)
	{
		Supertypes.Add(Class._Superclass);
	}
	for (const uLang::CClass* SuperInterface : Class._SuperInterfaces)
	{
		Supertypes.Add(SuperInterface);
	}
	for (int32 SupertypeIndex = 0; SupertypeIndex < Supertypes.Num(); ++SupertypeIndex)
	{
		const uLang::CClass* Supertype = Supertypes[SupertypeIndex];
		if (Supertype->_Superclass != nullptr && !Supertypes.Contains(Supertype->_Superclass))
		{
			Supertypes.Add(Supertype->_Superclass);
		}
		for (const uLang::CClass* SuperInterface : Supertype->_SuperInterfaces)
		{
			if (!Supertypes.Contains(SuperInterface))
			{
				Supertypes.Add(SuperInterface);
			}
		}

		for (const uLang::TSRef<uLang::CDefinition>& Definition : Supertype->GetDefinitions())
		{
			const uLang::CDataDefinition* Member = Definition->AsNullable<uLang::CDataDefinition>();
			if (Member == nullptr)
			{
				continue;
			}

			// A subtype's override of the member is the one already listed. A private or protected member is one no archetype
			// written outside the class can set.
			const FName MemberName(*Private::ToFString(Member->AsNameCString()));
			const uLang::SAccessLevel::EKind AccessKind = Member->DerivedAccessLevel()._Kind;
			if (AccessKind == uLang::SAccessLevel::EKind::Private || AccessKind == uLang::SAccessLevel::EKind::Protected)
			{
				continue;
			}
			if (Children.ContainsByPredicate([MemberName](const TPair<FName, TSharedRef<FVerseCodeModelValue>>& Child) { return Child.Key.IsEqual(MemberName, ENameCase::CaseSensitive); }))
			{
				continue;
			}

			const Private::FAstArchetypeArgument* AstArgument = AstArguments.FindByPredicate(
				[MemberName](const Private::FAstArchetypeArgument& Candidate)
				{
					return Candidate.Name.IsEqual(MemberName, ENameCase::CaseSensitive);
				});

			const auto MakeUnwritten = [&Program, Member, &Expansion]
			{
				return FVerseCodeModelValue::Make<FVerseCodeModelUnknownDefaultValue>(
					FVerseCodeModelDefaultValue(MakeUnauthoredMemberValue(Program, *Member, Expansion)), ExtractType(GetValueType(*Member)));
			};

			if (AstArgument != nullptr)
			{
				Children.Emplace(MemberName, MakeValueFromExpression(Program, AstArgument->Value, GetValueType(*Member), Expansion));
			}
			else
			{
				Children.Emplace(MemberName, MakeUnwritten());
			}

			const bool bRequired = !FExtractor::HasDeclaredDefault(*Member);
			if (AstArgument != nullptr || bRequired)
			{
				OutMemberTexts.Add({ MemberName, bRequired, AstArgument != nullptr,
					AstArgument != nullptr && !bRequired ? MakeUnwritten().ToSharedPtr() : TSharedPtr<FVerseCodeModelValue>() });
			}
		}
	}

	return Children;
}

static TSharedRef<FVerseCodeModelValue> MakeFieldValue(
	const uLang::CSemanticProgram& Program,
	const uLang::CDataDefinition& Field,
	const uLang::CExpressionBase* Expression)
{
	FDefaultExpansion Expansion;

	if (Expression == nullptr
		|| Private::GetAuthoredValueExpression(*Expression).GetNodeType() == uLang::EAstNodeType::External)
	{
		return MakeUnauthoredMemberValue(Program, Field, Expansion);
	}

	return MakeValueFromExpression(Program, Expression, GetValueType(Field), Expansion);
}

static FString GetClassSourceFile(const uLang::CClass& Class)
{
	const uLang::CExprClassDefinition* ClassAst = Class.GetAstNode();
	const Verse::Vst::Node* ClassVst = ClassAst != nullptr ? ClassAst->GetMappedVstNode() : nullptr;
	if (ClassVst == nullptr)
	{
		return FString();
	}

	return FPaths::ConvertRelativePathToFull(Private::ToFString(ClassVst->GetSnippetPath()));
}

// A digest drops <getter> and <setter> and spells the field like any other native one, so for a class
// compiled from a digest only the runtime still knows.
static bool HasAccessors(const uLang::CDataDefinition& Field)
{
	return Field._OptionalAccessors || UE::VerseCodeModelVM::HasAccessors(Private::GetVersePath(Field));
}

/** The runtime's spelling of a member path: the root member's declaring type and path, then each nested member by name under its own type. */
static FVerseRuntimeMemberPath MakeRuntimeMemberPath(TConstArrayView<const uLang::CDataDefinition*> RuntimePath)
{
	FVerseRuntimeMemberPath MemberPath;

	if (const uLang::CClass* DeclaringType = RuntimePath[0]->_EnclosingScope.AsClass())
	{
		MemberPath.TypeVersePath = Private::GetClassVersePath(*DeclaringType);
	}

	MemberPath.MemberVersePath = Private::GetVersePath(*RuntimePath[0]);

	for (int32 Index = 1; Index < RuntimePath.Num(); ++Index)
	{
		const uLang::CClass* OwnerType = RuntimePath[Index]->_EnclosingScope.AsClass();
		MemberPath.Steps.Add({
			FName(*Private::ToFString(RuntimePath[Index]->AsNameCString())),
			OwnerType != nullptr ? Private::GetClassVersePath(*OwnerType) : UE::Core::FVersePath() });
	}

	return MemberPath;
}

static TSharedPtr<FVerseCodeModelValue> MakeRuntimeDefaultValue(
	TConstArrayView<const uLang::CDataDefinition*> RuntimePath,
	EVerseCodeModelNodeKind Kind,
	const FVerseCodeModelType& DeclaredType)
{
	const FVerseCodeModelType UnsupportedType = DeclaredType.IsValid() ? DeclaredType : FVerseCodeModelType::Unsupported(TEXT("unknown type"));

	// Settled here, where the declaration is in hand, rather than left to the runtime: its value is only reachable
	// through the getter, which is not safe to call on a default object, and under the Verse VM there is no property
	// to read either - the runtime would answer NoRuntime and the member would fall back to an invented default.
	if (HasAccessors(*RuntimePath[0]))
	{
		return FVerseCodeModelValue::Make<FVerseCodeModelUnsupportedValue>(Private::GetReservedSymbolText(uLang::EReservedSymbol::Native), UnsupportedType);
	}

	const FVerseRuntimeValue RuntimeValue = UE::VerseCodeModelVM::GetRuntimeValue(MakeRuntimeMemberPath(RuntimePath));
	switch (RuntimeValue.Status)
	{
	case EVerseRuntimeValueStatus::Unreadable:
		return FVerseCodeModelValue::Make<FVerseCodeModelUnsupportedValue>(Private::GetReservedSymbolText(uLang::EReservedSymbol::Native), UnsupportedType);

	case EVerseRuntimeValueStatus::Value:
		break;

	default:
		return nullptr;
	}

	switch (Kind)
	{
	case EVerseCodeModelNodeKind::Logic:
		if (const bool* Logic = RuntimeValue.Value.TryGet<bool>())
		{
			return FVerseCodeModelValue::Make<FVerseCodeModelLogicValue>(*Logic, DeclaredType);
		}
		break;

	case EVerseCodeModelNodeKind::Int:
		if (const int64* Int = RuntimeValue.Value.TryGet<int64>())
		{
			return FVerseCodeModelValue::Make<FVerseCodeModelIntValue>(*Int, DeclaredType);
		}
		break;

	case EVerseCodeModelNodeKind::Float:
		if (const double* Float = RuntimeValue.Value.TryGet<double>())
		{
			return FVerseCodeModelValue::Make<FVerseCodeModelFloatValue>(*Float, DeclaredType);
		}
		break;

	case EVerseCodeModelNodeKind::String:
		if (const FString* String = RuntimeValue.Value.TryGet<FString>())
		{
			return FVerseCodeModelValue::Make<FVerseCodeModelStringValue>(*String, DeclaredType);
		}
		break;

	case EVerseCodeModelNodeKind::Rational:
		if (const FVerseRuntimeRational* Rational = RuntimeValue.Value.TryGet<FVerseRuntimeRational>())
		{
			return FVerseCodeModelValue::Make<FVerseCodeModelRationalValue>(FVerseCodeModelRational{ Rational->Numerator, Rational->Denominator }, DeclaredType);
		}
		break;

	default:
		break;
	}

	return nullptr;
}

static EVerseCodeModelAccess ToMemberAccess(uLang::SAccessLevel::EKind Kind)
{
	switch (Kind)
	{
	case uLang::SAccessLevel::EKind::Public:
		return EVerseCodeModelAccess::Public;
	case uLang::SAccessLevel::EKind::Protected:
		return EVerseCodeModelAccess::Protected;
	case uLang::SAccessLevel::EKind::Private:
		return EVerseCodeModelAccess::Private;
	case uLang::SAccessLevel::EKind::Scoped:
		return EVerseCodeModelAccess::Scoped;
	case uLang::SAccessLevel::EKind::EpicInternal:
		return EVerseCodeModelAccess::EpicInternal;
	case uLang::SAccessLevel::EKind::Internal:
		return EVerseCodeModelAccess::Internal;
	default:
		UE_LOGF(LogVerseCodeModel, Warning, "Unknown Verse access level %d, read as internal.", static_cast<int32>(Kind));
		return EVerseCodeModelAccess::Internal;
	}
}

/** The level with the modules a scoped one names, spelled as the compiler spells them, resolved or not. Internal where the compiler's scoped level names none it can spell. */
static FVerseCodeModelAccessSpecifier ExtractAccessSpecifier(const uLang::SAccessLevel& AccessLevel)
{
	TArray<FVerseCodeModelModulePath> Scopes;
	for (const uLang::CScope* Scope : AccessLevel._Scopes)
	{
		const TOptional<FVerseCodeModelModulePath> ModulePath = Scope != nullptr
			? FVerseCodeModelModulePath::Make(Private::ToFString(Scope->GetScopePath('/', uLang::CScope::EPathMode::PrefixSeparator)))
			: TOptional<FVerseCodeModelModulePath>();
		if (ModulePath.IsSet())
		{
			Scopes.Add(ModulePath.GetValue());
		}
	}
	for (const uLang::CUTF8String& Path : AccessLevel._UnresolvedScopePaths)
	{
		const TOptional<FVerseCodeModelModulePath> ModulePath = FVerseCodeModelModulePath::Make(Private::ToFString(Path));
		if (ModulePath.IsSet())
		{
			Scopes.Add(ModulePath.GetValue());
		}
	}

	const EVerseCodeModelAccess Level = ToMemberAccess(AccessLevel._Kind);
	if (Level != EVerseCodeModelAccess::Scoped)
	{
		return FVerseCodeModelAccessSpecifier(Level);
	}

	if (Scopes.IsEmpty())
	{
		UE_LOGF(LogVerseCodeModel, Warning, "A scoped Verse access level names no module the model can spell; read as internal.");
		return FVerseCodeModelAccessSpecifier();
	}

	return FVerseCodeModelAccessSpecifier(MoveTemp(Scopes));
}

static void ApplyClassAccess(FVerseCodeModelClass& OutClass, const uLang::CClass& Class)
{
	const uLang::CDefinition& Definition = *Class.Definition();
	FModelBuilder::GetMutableAccess(OutClass).Reset(ExtractAccessSpecifier(Definition.DerivedAccessLevel()), Definition.SelfAccessLevel().IsSet());

	// Whether the macro states the level is on the generalized class, which carries it for every instantiation.
	FModelBuilder::GetMutableConstructorAccess(OutClass).Reset(ExtractAccessSpecifier(Class.DerivedConstructorAccessLevel()), Class._Generalized->_ConstructorAccessLevel.IsSet());
}

static TArray<EVerseCodeModelMemberSpecifier> ExtractMemberSpecifiers(const uLang::CSemanticProgram& Program, const uLang::CDefinition& Definition)
{
	TArray<EVerseCodeModelMemberSpecifier> Specifiers;
	if (Definition.HasAttributeClass(Program._finalClass, Program))
	{
		Specifiers.Add(EVerseCodeModelMemberSpecifier::Final);
	}
	return Specifiers;
}

static void ApplyMemberAccess(FVerseCodeModelMember& OutMember, const uLang::CDefinition& Definition)
{
	FModelBuilder::GetMutableAccess(OutMember).Reset(ExtractAccessSpecifier(Definition.DerivedAccessLevel()), Definition.SelfAccessLevel().IsSet());
}

/** The constructor `@name(...)` calls; null for the other forms. */
static const uLang::CFunction* GetAttributeConstructor(const uLang::CExpressionBase& AttributeExpression)
{
	if (AttributeExpression.GetNodeType() != uLang::EAstNodeType::Invoke_Invocation)
	{
		return nullptr;
	}

	const uLang::TSPtr<uLang::CExpressionBase>& Callee = static_cast<const uLang::CExprInvocation&>(AttributeExpression).GetCallee();
	return Callee.IsValid() && Callee->GetNodeType() == uLang::EAstNodeType::Identifier_Function
		? &static_cast<const uLang::CExprIdentifierFunction&>(*Callee)._Function
		: nullptr;
}

/**
 * The arguments of a class's attribute, as FVerseCodeModelAttribute::Value holds them: an archetype of the attribute
 * class for `@name{...}`; for `@name(...)` the constructor's parameter, or a tuple of them for a constructor of several;
 * null for a bare `@name`.
 */
static TSharedPtr<FVerseCodeModelValue> ExtractAttributeValue(
	const uLang::CSemanticProgram& Program,
	const uLang::SAttribute& Attribute,
	const uLang::CClass& AttributeClass)
{
	FDefaultExpansion Expansion;
	Expansion.bInAttribute = true;

	const uLang::CExpressionBase& Expression = *Attribute._Expression;
	if (Expression.GetNodeType() == uLang::EAstNodeType::Invoke_ArchetypeInstantiation)
	{
		return MakeValueFromExpression(Program, &Expression, &AttributeClass, Expansion);
	}

	if (Expression.GetNodeType() != uLang::EAstNodeType::Invoke_Invocation)
	{
		return nullptr;
	}

	const uLang::CExpressionBase& Argument = *static_cast<const uLang::CExprInvocation&>(Expression).GetArgument();
	const uLang::CFunction* Constructor = GetAttributeConstructor(Expression);
	const int32 ParamNum = Constructor != nullptr ? Constructor->_Signature.NumParams() : 0;
	const bool bIsTuple = Private::GetAuthoredValueExpression(Argument).GetNodeType() == uLang::EAstNodeType::Invoke_MakeTuple;
	if (ParamNum == 1 && !bIsTuple)
	{
		return MakeValueFromExpression(Program, &Argument, Constructor->_Signature.GetParamType(0), Expansion);
	}

	// Several parameters take their arguments as a tuple, one element per parameter in order, so the tuple is declared as
	// the parameters are and an edit to one element is patched into that argument alone.
	const uLang::CTupleType* ParamsType = ParamNum > 1 && bIsTuple ? GetTupleType(Constructor->_Signature.GetParamsType()) : nullptr;
	if (ParamsType != nullptr && ParamsType->Num() == ParamNum)
	{
		TSharedRef<FVerseCodeModelValue> Arguments = MakeValueFromExpression(Program, &Argument, ParamsType, Expansion);
		if (Arguments->GetNodeKind() == EVerseCodeModelNodeKind::Tuple)
		{
			return Arguments;
		}
	}

	return FVerseCodeModelValue::Make<FVerseCodeModelUnsupportedValue>(
		TEXT("attribute arguments"), FVerseCodeModelType::Unsupported(TEXT("attribute arguments")));
}

/** An `@attribute` as the model holds it; unset for a specifier, and for one whose class does not resolve. */
static TOptional<FVerseCodeModelAttribute> ExtractAttribute(const uLang::CSemanticProgram& Program, const uLang::SAttribute& Attribute)
{
	if (Attribute._Type != uLang::SAttribute::EType::Attribute)
	{
		return TOptional<FVerseCodeModelAttribute>();
	}

	const uLang::CClass* AttributeClass = Private::GetExpressionClass(*Attribute._Expression, Program);
	if (AttributeClass == nullptr || AttributeClass->Definition() == nullptr)
	{
		return TOptional<FVerseCodeModelAttribute>();
	}

	const uLang::CFunction* Constructor = GetAttributeConstructor(*Attribute._Expression);
	UE::Core::FVersePath AttributeVersePath;
	if (Constructor != nullptr)
	{
		AttributeVersePath = Private::GetVersePath(*Constructor);
	}
	else
	{
		// A parametric class, `@editable_slider(float){}`, is defined inside the function taking its type parameters,
		// which gives its definition no path of its own: it is named by the class's path, as its other uses are.
		AttributeVersePath = AttributeClass->IsParametric() ? Private::GetClassVersePath(*AttributeClass) : Private::GetVersePath(*AttributeClass->Definition());
	}

	if (!AttributeVersePath.IsValid())
	{
		return TOptional<FVerseCodeModelAttribute>();
	}

	FVerseCodeModelAttribute Result;
	Result.VersePath = MoveTemp(AttributeVersePath);
	Result.ClassVersePath = Private::GetClassVersePath(*AttributeClass);
	if (const uLang::TOptional<uLang::CUTF8String> TextValue = Attribute.GetTextValue(); TextValue.IsSet())
	{
		Result.Argument = Private::ToFString(*TextValue);
	}

	return Result;
}

/** What the model holds of the argument of an `@name(...)`. */
enum class EAttributeCallArgument : uint8
{
	/** Its text only, in FVerseCodeModelAttribute::Argument: what a member's holds. */
	Text,
	/** A value too, to edit in place: what a class's holds. */
	Value
};

/**
 * Every form, `@name{...}` included, whose arguments are held as a value: an attribute is added and taken out whole, and
 * arguments it holds are patched in place, so a form the model cannot spell still lists.
 */
static TArray<FVerseCodeModelAttribute> ExtractAttributes(
	const uLang::CSemanticProgram& Program,
	const uLang::CDefinition& Definition,
	EAttributeCallArgument CallArgument)
{
	TArray<FVerseCodeModelAttribute> Attributes;
	for (const uLang::SAttribute& Attribute : Definition.GetPrototypeDefinition()->GetAttributes()._Attributes)
	{
		if (TOptional<FVerseCodeModelAttribute> Extracted = ExtractAttribute(Program, Attribute); Extracted.IsSet())
		{
			const bool bIsBraced = Attribute._Expression->GetNodeType() == uLang::EAstNodeType::Invoke_ArchetypeInstantiation;
			if (bIsBraced || CallArgument == EAttributeCallArgument::Value)
			{
				Extracted->Value = ExtractAttributeValue(Program, Attribute, *Private::GetExpressionClass(*Attribute._Expression, Program));
			}
			Attributes.Add(MoveTemp(*Extracted));
		}
	}

	return Attributes;
}

static TArray<FVerseCodeModelAttribute> ExtractClassAttributes(const uLang::CSemanticProgram& Program, const uLang::CClass& Class)
{
	const uLang::CDefinition* Definition = Class.Definition();
	return Definition != nullptr ? ExtractAttributes(Program, *Definition, EAttributeCallArgument::Value) : TArray<FVerseCodeModelAttribute>();
}

static void ApplyFieldAttributes(
	FVerseCodeModelField& OutField,
	const uLang::CSemanticProgram& Program,
	const uLang::CDataDefinition& Field)
{
	FModelBuilder::SetMemberAttributes(OutField, ExtractAttributes(Program, Field, EAttributeCallArgument::Text));
}


/**
 * The field the build declared at FieldVersePath, on its own path first, which is the compiled one after a save,
 * then on its source path, which a rename not saved yet leaves the compiled declaration at. Swapping two names in
 * memory, or adding a member under the name a rename freed, and then building without saving hands the compiled
 * declaration to the other node, which is accepted.
 */
static TSharedPtr<FVerseCodeModelField> FindPreviousField(
	const TMap<UE::Core::FVersePath, TSharedRef<FVerseCodeModelField>>& Previous,
	const UE::Core::FVersePath& FieldVersePath)
{
	if (const TSharedRef<FVerseCodeModelField>* Existing = Previous.Find(FieldVersePath))
	{
		return *Existing;
	}

	for (const TPair<UE::Core::FVersePath, TSharedRef<FVerseCodeModelField>>& Pair : Previous)
	{
		if (Pair.Value->GetSourceVersePath() == FieldVersePath)
		{
			return Pair.Value;
		}
	}

	return nullptr;
}

void FExtractor::ExtractFields(
	const uLang::CSemanticProgram& Program,
	const uLang::CClass& Class,
	FVerseCodeModelClass& Owner)
{
	TArray<TSharedRef<FVerseCodeModelField>>& InOutFields = FModelBuilder::GetMutableFields(Owner);

	// Keyed by the declaring path, which is unique where the name is not: one class can hold two members
	// of the same name, inherited from two supers that know nothing of each other.
	TMap<UE::Core::FVersePath, TSharedRef<FVerseCodeModelField>> Previous;
	Previous.Reserve(InOutFields.Num());
	for (const TSharedRef<FVerseCodeModelField>& Field : InOutFields)
	{
		Previous.Add(Field->GetVersePath(), Field);
	}

	InOutFields.Reset();

	// The class itself, then every class and interface it transitively inherits - uLang walks the
	// superclass chain and the super-interface edges for us, and collapses to the class alone when the
	// inheritance is cyclic. Ordered most-derived first, so keeping the first declaration of a member is
	// what makes an <override> win over the one it replaces.
	const uLang::CClass::SInheritanceClosure& Closure = Class.GetOrComputeInheritanceClosure();

	// Keyed by the declaration an override chain bottoms out at, not by name. Two declarations of one
	// chain are one member and collapse into one row; two unrelated supers can declare the same name with
	// no <override> between them, which is legal and is two members. uLang's own archetype member index
	// dedupes the same way, by override identity rather than by name.
	TMap<const uLang::CDataDefinition*, TSharedRef<FVerseCodeModelField>> Emitted;

	for (const uLang::CClass::SClassAtVersion& AncestorClassAtVersion : Closure._OriginalAndInherited)
	{
		const uLang::CClass* Ancestor = AncestorClassAtVersion._Class;
		if (Ancestor == nullptr)
		{
			continue;
		}

		const bool bIsInherited = Ancestor != &Class;

		for (const uLang::TSRef<uLang::CDefinition>& Definition : Ancestor->GetDefinitions())
		{
			const uLang::CDataDefinition* Field = Definition->AsNullable<uLang::CDataDefinition>();
			if (Field == nullptr)
			{
				continue;
			}

			if (!Field->IsAccessibleFrom(Class))
			{
				continue;
			}

			// Itself when it overrides nothing, so this is the member's identity either way.
			const uLang::CDataDefinition* MemberIdentity = &Field->GetBaseOverriddenDefinition();

			if (const TSharedRef<FVerseCodeModelField>* Shadowing = Emitted.Find(MemberIdentity))
			{
				// The declaration already emitted shadows this one, which is what <override> spells in
				// source. Only promotes a declaration of this class's own: if an ancestor's won, this
				// class still merely inherits, whatever the ancestors do among themselves.
				if ((*Shadowing)->GetOrigin() == EVerseCodeModelMemberOrigin::Declared)
				{
					FModelBuilder::SetMemberOrigin(**Shadowing, EVerseCodeModelMemberOrigin::Override);

					// Kept now, while the shadowed declaration is in hand. Nothing later can identify it
					// as cheaply: the closure is ordered most-derived first, so this is the nearest one,
					// and it may have come through a super-interface that no superclass walk would reach.
					FModelBuilder::SetFieldOverridden(
						**Shadowing,
						Private::GetVersePath(*Field),
						MakeFieldValue(Program, *Field, GetFieldValueExpression(*Field)));
				}

				continue;
			}

			if (bIsInherited)
			{
				continue;
			}

			const TSharedRef<FVerseCodeModelField> Member = ReadOwnField(Program, *Field, Owner, Previous);
			InOutFields.Emplace(Member);
			Emitted.Add(MemberIdentity, Member);
		}
	}

	// Whatever the build no longer declares has left the class, whoever still holds it.
	for (const TPair<UE::Core::FVersePath, TSharedRef<FVerseCodeModelField>>& Dropped : Previous)
	{
		FModelBuilder::SetMemberOwner(*Dropped.Value, nullptr);
	}
}

TSharedRef<FVerseCodeModelField> FExtractor::ReadOwnField(
	const uLang::CSemanticProgram& Program,
	const uLang::CDataDefinition& Field,
	FVerseCodeModelScope& Owner,
	TMap<UE::Core::FVersePath, TSharedRef<FVerseCodeModelField>>& Previous)
{
	const FName FieldName(*Private::ToFString(Field.AsNameCString()));
	UE::Core::FVersePath FieldVersePath = Private::GetVersePath(Field);
	TSharedRef<FVerseCodeModelValue> Value = MakeFieldValue(Program, Field, GetFieldValueExpression(Field));

	// Matched on the declaring path rather than the name, which two members of one class can share.
	// Taken out as it is matched, so that a field handed out before the build survives exactly one
	// definition rather than being aliased into the list by a second of the same name.
	TSharedPtr<FVerseCodeModelField> Member = FindPreviousField(Previous, FieldVersePath);
	if (Member.IsValid())
	{
		Previous.Remove(Member->GetVersePath());
		FModelBuilder::ResetField(*Member, FieldName, MoveTemp(FieldVersePath), MoveTemp(Value));
	}
	else
	{
		Member = FModelBuilder::MakeField(FieldName, MoveTemp(FieldVersePath), MoveTemp(Value));
	}

	FModelBuilder::SetMemberOrigin(*Member, EVerseCodeModelMemberOrigin::Declared);
	FModelBuilder::SetFieldStorage(*Member, Field.IsVar() ? EVerseCodeModelFieldStorage::Var : EVerseCodeModelFieldStorage::Value);
	if (Field.IsVar())
	{
		FModelBuilder::GetMutableVarAccess(*Member).Reset(ExtractAccessSpecifier(Field.DerivedVarAccessLevel()), Field.SelfVarAccessLevel().IsSet());
	}
	else
	{
		FModelBuilder::GetMutableVarAccess(*Member).Reset(EVerseCodeModelAccess::Public, false);
	}
	FModelBuilder::SetFieldHasAccessors(*Member, HasAccessors(Field));
	FModelBuilder::SetMemberSpecifiers(*Member, ExtractMemberSpecifiers(Program, *Field.GetPrototypeDefinition()));
	FModelBuilder::SetFieldInitializer(*Member, FExtractor::HasDeclaredDefault(Field) ? EVerseCodeModelFieldInitializer::Declared : EVerseCodeModelFieldInitializer::Missing);
	ApplyMemberAccess(*Member, Field);
	ApplyFieldAttributes(*Member, Program, Field);
	FModelBuilder::SetMemberOwner(*Member, &Owner);
	return Member.ToSharedRef();
}

void FExtractor::ExtractFunctions(
	const FVerseCodeModelProgramReader& Reader,
	const uLang::CSemanticProgram& Program,
	const uLang::CClass& Class,
	FVerseCodeModelClass& Owner)
{
	TArray<TSharedRef<FVerseCodeModelFunction>>& InOutFunctions = FModelBuilder::GetMutableFunctions(Owner);

	TArray<TSharedRef<FVerseCodeModelFunction>> Previous = MoveTemp(InOutFunctions);
	InOutFunctions.Reset();

	// The same walk as ExtractFields: most-derived first, so the first declaration of a member wins and
	// marks itself an override of whatever it shadows further up.
	const uLang::CClass::SInheritanceClosure& Closure = Class.GetOrComputeInheritanceClosure();

	TMap<const uLang::CFunction*, TSharedRef<FVerseCodeModelFunction>> Emitted;

	for (const uLang::CClass::SClassAtVersion& AncestorClassAtVersion : Closure._OriginalAndInherited)
	{
		const uLang::CClass* Ancestor = AncestorClassAtVersion._Class;
		if (Ancestor == nullptr)
		{
			continue;
		}

		const bool bIsInherited = Ancestor != &Class;

		TArray<const uLang::CFunction*> Modeled;
		Private::CollectModeledFunctions(*Ancestor, Modeled);

		for (const uLang::CFunction* Function : Modeled)
		{
			if (!Function->IsAccessibleFrom(Class))
			{
				continue;
			}

			const uLang::CFunction* MemberIdentity = &Function->GetBaseOverriddenDefinition();

			if (const TSharedRef<FVerseCodeModelFunction>* Shadowing = Emitted.Find(MemberIdentity))
			{
				if ((*Shadowing)->GetOrigin() == EVerseCodeModelMemberOrigin::Declared)
				{
					FModelBuilder::SetMemberOrigin(**Shadowing, EVerseCodeModelMemberOrigin::Override);
					FModelBuilder::SetMemberOverridden(**Shadowing, Private::GetVersePath(*Function));
				}

				continue;
			}

			if (bIsInherited)
			{
				continue;
			}

			const TSharedRef<FVerseCodeModelFunction> Member = ReadOwnFunction(Reader, Program, *Function, Owner, Previous);
			InOutFunctions.Emplace(Member);
			Emitted.Add(MemberIdentity, Member);
		}
	}

	for (const TSharedRef<FVerseCodeModelFunction>& Dropped : Previous)
	{
		FModelBuilder::SetMemberOwner(*Dropped, nullptr);
	}
}

TSharedRef<FVerseCodeModelFunction> FExtractor::ReadOwnFunction(
	const FVerseCodeModelProgramReader& Reader,
	const uLang::CSemanticProgram& Program,
	const uLang::CFunction& Function,
	FVerseCodeModelScope& Owner,
	TArray<TSharedRef<FVerseCodeModelFunction>>& Previous)
{
	const FName FunctionName(*Private::ToFString(Function.AsNameCString()));
	UE::Core::FVersePath FunctionVersePath = Private::GetVersePath(Function);
	FString Signature = Private::GetFunctionSignature(Function);

	// By signature first, on the current path then the source path as FindPreviousField does for fields; only
	// then a function whose signature the model does not know yet or is rewriting, in the same order. The
	// signature-blind match comes last so a rewritten overload cannot take a renamed sibling's declaration.
	const auto FindPreviousFunction = [&Previous, &FunctionVersePath, &Signature](bool bBySourcePath, bool bBySignature)
	{
		return Previous.IndexOfByPredicate(
			[&FunctionVersePath, &Signature, bBySourcePath, bBySignature](const TSharedRef<FVerseCodeModelFunction>& Candidate)
			{
				if ((bBySourcePath ? Candidate->GetSourceVersePath() : Candidate->GetVersePath()) != FunctionVersePath)
				{
					return false;
				}

				return bBySignature
					? Candidate->GetSignature() == Signature
					: Candidate->GetSignature().IsEmpty() || FModelBuilder::GetMemberWriteIntent(*Candidate) == EVerseCodeModelWriteIntent::Rewrite;
			});
	};

	int32 PreviousIndex = INDEX_NONE;
	for (const TPair<bool, bool> Pass : { TPair<bool, bool>(false, true), TPair<bool, bool>(true, true), TPair<bool, bool>(false, false), TPair<bool, bool>(true, false) })
	{
		PreviousIndex = FindPreviousFunction(/*bBySourcePath*/ Pass.Key, /*bBySignature*/ Pass.Value);
		if (PreviousIndex != INDEX_NONE)
		{
			break;
		}
	}

	TSharedPtr<FVerseCodeModelFunction> Member;
	if (PreviousIndex != INDEX_NONE)
	{
		Member = Previous[PreviousIndex];
		Previous.RemoveAt(PreviousIndex);
		FModelBuilder::ResetFunction(*Member, FunctionName, MoveTemp(FunctionVersePath));
	}
	else
	{
		Member = FModelBuilder::MakeFunction(FunctionName, MoveTemp(FunctionVersePath));
	}

	FModelBuilder::SetFunctionSignature(*Member, MoveTemp(Signature));
	FModelBuilder::SetMemberOrigin(*Member, EVerseCodeModelMemberOrigin::Declared);
	ApplyMemberAccess(*Member, Function);
	FModelBuilder::SetMemberAttributes(*Member, ExtractAttributes(Program, Function, EAttributeCallArgument::Text));
	FModelBuilder::SetFunctionDeclaration(*Member, *Function.GetAstNode()->GetMappedVstNode(), Function.IsNative());
	FModelBuilder::SetFunctionBody(*Member, FBodyExtractor::ExtractBody(Program, Function));
	FModelBuilder::SetMemberSpecifiers(*Member, ExtractMemberSpecifiers(Program, *Function.GetPrototypeDefinition()));
	FModelBuilder::SetMemberOwner(*Member, &Owner);
	// Through the reader with the owner in hand: the class being extracted is not one FindClass knows yet.
	FModelBuilder::ResolveFunctionParameterTypes(*Member, [&Reader, &Owner](const FString& TypeText)
	{
		Private::FRefusalReasons Reasons;
		TOptional<FVerseCodeModelType> Type = Reader.ParseType(TypeText, Owner, Reasons);
		Reasons.Log();
		return Type;
	});
	return Member.ToSharedRef();
}

void FExtractor::ExtractBlockClauses(const uLang::CSemanticProgram& Program, const uLang::CClass& Class, FVerseCodeModelClass& Owner)
{
	TArray<TSharedRef<FVerseCodeModelBlockClause>>& InOutBlockClauses = FModelBuilder::GetMutableBlockClauses(Owner);

	TArray<TSharedRef<FVerseCodeModelBlockClause>> Previous = MoveTemp(InOutBlockClauses);
	InOutBlockClauses.Reset();

	TArray<const uLang::CExprCodeBlock*> SourceBlockClauses;
	Private::CollectBlockClauses(Class, SourceBlockClauses);

	// By position, which is all the identity a block clause has: the node the model held as its Nth is the build's Nth.
	for (int32 Index = 0; Index < SourceBlockClauses.Num(); ++Index)
	{
		FString BodyText = Private::GetBlockClauseBodyText(*SourceBlockClauses[Index]->GetMappedVstNode());

		TSharedPtr<FVerseCodeModelBlockClause> BlockClause;
		if (Previous.IsValidIndex(Index))
		{
			BlockClause = Previous[Index];
			FModelBuilder::ResetBlockClause(*BlockClause, MoveTemp(BodyText), Index);
		}
		else
		{
			BlockClause = FModelBuilder::MakeBlockClause(MoveTemp(BodyText), Index);
		}

		FModelBuilder::SetBlockClauseOwner(*BlockClause, &Owner);
		FModelBuilder::SetBlockClauseBody(*BlockClause, FBodyExtractor::ExtractBlockClauseBody(Program, *SourceBlockClauses[Index]));
		InOutBlockClauses.Emplace(BlockClause.ToSharedRef());
	}

	for (int32 Index = SourceBlockClauses.Num(); Index < Previous.Num(); ++Index)
	{
		FModelBuilder::SetBlockClauseOwner(*Previous[Index], nullptr);
	}
}

/**
 * The supers the class's own declaration names, superclass first, which is the order Verse writes them.
 */
static TArray<FVerseCodeModelType> ExtractSupertypes(const uLang::CClass& Class)
{
	TArray<FVerseCodeModelType> Supertypes;

	if (Class._Superclass != nullptr)
	{
		UE::Core::FVersePath SuperVersePath = Private::GetClassVersePath(*Class._Superclass);
		if (SuperVersePath.IsValid())
		{
			Supertypes.Add(FVerseCodeModelType::Named(MoveTemp(SuperVersePath), ExtractTypeArguments(*Class._Superclass)));
		}
	}

	for (const uLang::CClass* SuperInterface : Class._SuperInterfaces)
	{
		if (SuperInterface == nullptr)
		{
			continue;
		}

		UE::Core::FVersePath InterfaceVersePath = Private::GetClassVersePath(*SuperInterface);
		if (InterfaceVersePath.IsValid())
		{
			Supertypes.Add(FVerseCodeModelType::Named(MoveTemp(InterfaceVersePath), ExtractTypeArguments(*SuperInterface)));
		}
	}

	return Supertypes;
}

TSharedPtr<FVerseCodeModelClass> FExtractor::ExtractClass(const FVerseCodeModelProgramReader& Reader, FVerseCodeModel& CodeModel, const UE::Core::FVersePath& VersePath)
{
	const uLang::CClass* Class = Reader.ResolveClass(VersePath);
	const uLang::CSemanticProgram* Program = Reader.GetSemanticProgram();
	if (Class == nullptr || Program == nullptr)
	{
		return nullptr;
	}

	TSharedRef<FVerseCodeModelClass> Result = FModelBuilder::MakeClass(CodeModel, VersePath);

	FModelBuilder::SetClassSourceVersePath(*Result, VersePath);
	FModelBuilder::SetClassKind(*Result, Private::ToClassKind(*Class));
	FModelBuilder::SetClassSpecifiers(*Result, Private::ExtractClassSpecifiers(*Program, *Class));
	FModelBuilder::SetClassEffects(*Result, Private::ExtractClassEffects(*Program, *Class));
	ApplyClassAccess(*Result, *Class);
	FModelBuilder::SetClassSupertypes(*Result, ExtractSupertypes(*Class));
	FModelBuilder::SetClassAttributes(*Result, ExtractClassAttributes(*Program, *Class));
	ExtractFields(*Program, *Class, *Result);
	FModelBuilder::MarkFieldsExtracted(*Result);
	ExtractFunctions(Reader, *Program, *Class, *Result);
	FModelBuilder::MarkFunctionsExtracted(*Result);
	ExtractBlockClauses(*Program, *Class, *Result);
	FModelBuilder::MarkBlockClausesExtracted(*Result);

	return Result;
}

bool FExtractor::ExtractClassHeader(const FVerseCodeModelProgramReader& Reader, const UE::Core::FVersePath& VersePath, FVerseCodeModelClassHeader& OutHeader)
{
	const uLang::CClass* Class = Reader.ResolveClass(VersePath);
	const uLang::CSemanticProgram* Program = Reader.GetSemanticProgram();
	if (Class == nullptr || Program == nullptr)
	{
		return false;
	}

	OutHeader.VersePath = VersePath;
	OutHeader.Kind = Private::ToClassKind(*Class);
	OutHeader.Access = ExtractAccessSpecifier(Class->Definition()->DerivedAccessLevel());
	OutHeader.Specifiers = Private::ExtractClassSpecifiers(*Program, *Class);
	OutHeader.Supertypes.Reset();
	Reader.GatherDirectSupertypes(VersePath, OutHeader.Supertypes);
	// A generated class is always held, so one read from the program is the source's.
	OutHeader.Authorship = EVerseCodeModelClassAuthorship::Authored;
	return true;
}

bool FExtractor::RefreshClass(const FVerseCodeModelProgramReader& Reader, FVerseCodeModelClass& Class)
{
	const uLang::CClass* Resolved = Reader.ResolveClass(Class.GetVersePath());
	const uLang::CSemanticProgram* Program = Reader.GetSemanticProgram();
	if (Resolved == nullptr || Program == nullptr)
	{
		return false;
	}

	FModelBuilder::SetClassKind(Class, Private::ToClassKind(*Resolved));
	FModelBuilder::SetClassSpecifiers(Class, Private::ExtractClassSpecifiers(*Program, *Resolved));
	FModelBuilder::SetClassEffects(Class, Private::ExtractClassEffects(*Program, *Resolved));
	ApplyClassAccess(Class, *Resolved);

	// Re-read rather than merged: a build that has seen a supertype added here now reports it as the
	// source's, and one that has not puts the list back to what the file says.
	FModelBuilder::SetClassSupertypes(Class, ExtractSupertypes(*Resolved));
	FModelBuilder::SetClassAttributes(Class, ExtractClassAttributes(*Program, *Resolved));
	ExtractFields(*Program, *Resolved, Class);
	FModelBuilder::MarkFieldsExtracted(Class);
	ExtractFunctions(Reader, *Program, *Resolved, Class);
	FModelBuilder::MarkFunctionsExtracted(Class);
	ExtractBlockClauses(*Program, *Resolved, Class);
	FModelBuilder::MarkBlockClausesExtracted(Class);
	// A built class is a declared class, however it got into its file: an add is done, a removal the build did not see
	// is put back, as an unsaved supertype is.
	FModelBuilder::SetClassWriteIntent(Class, EVerseCodeModelWriteIntent::Keep);
	// A build that resolved the class here has seen its rename, and spells every rename it saw.
	FModelBuilder::SetClassSourceVersePath(Class, Class.GetVersePath());
	FModelBuilder::ClearRenamedReferences(Class);

	return true;
}

/** The file a definition's syntax tree was parsed from; empty for one with no tree. */
static FString GetDefinitionSourceFile(const uLang::CDefinition& Definition)
{
	const uLang::CExpressionBase* Ast = Definition.GetAstNode();
	const Verse::Vst::Node* Vst = Ast != nullptr ? Ast->GetMappedVstNode() : nullptr;
	return Vst != nullptr ? FPaths::ConvertRelativePathToFull(Private::ToFString(Vst->GetSnippetPath())) : FString();
}

bool FExtractor::ExtractModuleMembers(const FVerseCodeModelProgramReader& Reader, FVerseCodeModelVerseModule& Module)
{
	const uLang::CDefinition* Definition = Reader.ResolveDefinition(Module.GetVersePath());
	const uLang::CModule* Resolved = Definition != nullptr ? Definition->AsNullable<uLang::CModule>() : nullptr;
	const uLang::CSemanticProgram* Program = Reader.GetSemanticProgram();
	if (Resolved == nullptr || Program == nullptr)
	{
		return false;
	}

	// Every part of the module, in every file, stores its definitions in the module itself: a part and a file are
	// scopes for lookup only. What is not data or a function (a class, a submodule, an enumeration, a type alias) is
	// not a member.
	TArray<TSharedRef<FVerseCodeModelField>>& InOutFields = FModelBuilder::GetMutableFields(Module);
	TMap<UE::Core::FVersePath, TSharedRef<FVerseCodeModelField>> PreviousFields;
	for (const TSharedRef<FVerseCodeModelField>& Field : InOutFields)
	{
		PreviousFields.Add(Field->GetVersePath(), Field);
	}
	InOutFields.Reset();

	for (const uLang::TSRef<uLang::CDefinition>& Member : Resolved->GetDefinitions())
	{
		const uLang::CDataDefinition* Data = Member->AsNullable<uLang::CDataDefinition>();
		if (Data == nullptr || Data->GetPrototypeDefinition() != Data)
		{
			continue;
		}

		const TSharedRef<FVerseCodeModelField> Field = ReadOwnField(*Program, *Data, Module, PreviousFields);
		InOutFields.Emplace(Field);
	}

	for (const TPair<UE::Core::FVersePath, TSharedRef<FVerseCodeModelField>>& Dropped : PreviousFields)
	{
		FModelBuilder::SetMemberOwner(*Dropped.Value, nullptr);
	}
	FModelBuilder::MarkFieldsExtracted(Module);

	TArray<TSharedRef<FVerseCodeModelFunction>>& InOutFunctions = FModelBuilder::GetMutableFunctions(Module);
	TArray<TSharedRef<FVerseCodeModelFunction>> PreviousFunctions = MoveTemp(InOutFunctions);
	InOutFunctions.Reset();

	TArray<const uLang::CFunction*> Modeled;
	Private::CollectModeledFunctions(*Resolved, Modeled);
	for (const uLang::CFunction* Function : Modeled)
	{
		const TSharedRef<FVerseCodeModelFunction> Member = ReadOwnFunction(Reader, *Program, *Function, Module, PreviousFunctions);
		InOutFunctions.Emplace(Member);
	}

	for (const TSharedRef<FVerseCodeModelFunction>& Dropped : PreviousFunctions)
	{
		FModelBuilder::SetMemberOwner(*Dropped, nullptr);
	}
	FModelBuilder::MarkFunctionsExtracted(Module);

	return true;
}

FString FExtractor::ExtractClassSourceFilePath(const FVerseCodeModelProgramReader& Reader, const UE::Core::FVersePath& VersePath)
{
	const uLang::CClass* Class = Reader.ResolveClass(VersePath);
	return Class != nullptr ? GetClassSourceFile(*Class) : FString();
}

FString FExtractor::ExtractModuleMemberSourceFilePath(const FVerseCodeModelProgramReader& Reader, const FVerseCodeModelMember& Member)
{
	const UE::Core::FVersePath SourceVersePath = Member.GetSourceVersePath();
	const uLang::CDefinition* Definition = Reader.ResolveDefinition(SourceVersePath);

	if (const FVerseCodeModelFunction* Function = CastNode<FVerseCodeModelFunction>(&Member))
	{
		// ResolveFunction walks every function of the module to tell overloads apart. The definition the path alone
		// resolves to is tried first, so that asking for each function of a module in turn stays linear.
		const uLang::CFunction* Resolved = Definition != nullptr ? Definition->AsNullable<uLang::CFunction>() : nullptr;
		if (Resolved == nullptr || Private::GetFunctionSignature(*Resolved) != Function->GetSignature())
		{
			Resolved = Reader.ResolveFunction(SourceVersePath, Function->GetSignature());
		}
		return Resolved != nullptr ? GetDefinitionSourceFile(*Resolved) : FString();
	}

	return Definition != nullptr ? GetDefinitionSourceFile(*Definition) : FString();
}

void FExtractor::GatherModuleRemovedMemberSourceFilePaths(const FVerseCodeModelProgramReader& Reader, const FVerseCodeModelVerseModule& Module, TArray<FString>& OutFilePaths)
{
	const uLang::CDefinition* ModuleDefinition = Reader.ResolveDefinition(Module.GetVersePath());
	const uLang::CModule* SourceModule = ModuleDefinition != nullptr ? ModuleDefinition->AsNullable<uLang::CModule>() : nullptr;
	if (SourceModule == nullptr)
	{
		return;
	}

	// Trap: this has to call removed exactly what the writer's CollectRemovedModuleMemberDeclarations takes out of a
	// file, or a save misses a file or rewrites one for nothing.
	TSet<FName> RetainedFieldNames;
	for (const TSharedRef<const FVerseCodeModelField>& Field : Module.GetFields())
	{
		if (FModelBuilder::IsFieldDeclarationKept(*Field))
		{
			RetainedFieldNames.Add(FModelBuilder::GetMemberSourceName(*Field));
		}
	}

	TSet<TPair<FName, FString>> RetainedFunctions;
	for (const TSharedRef<const FVerseCodeModelFunction>& Function : Module.GetFunctions())
	{
		const EVerseCodeModelWriteIntent Intent = FModelBuilder::GetMemberWriteIntent(*Function);
		if (Intent == EVerseCodeModelWriteIntent::Keep || Intent == EVerseCodeModelWriteIntent::Rewrite)
		{
			RetainedFunctions.Add(TPair<FName, FString>(FModelBuilder::GetMemberSourceName(*Function), Function->GetSignature()));
		}
	}

	const auto AddFileOf = [&OutFilePaths](const uLang::CDefinition& Definition)
	{
		FString FilePath = GetDefinitionSourceFile(Definition);
		if (!FilePath.IsEmpty())
		{
			OutFilePaths.AddUnique(MoveTemp(FilePath));
		}
	};

	for (const uLang::TSRef<uLang::CDefinition>& Definition : SourceModule->GetDefinitions())
	{
		const uLang::CDataDefinition* SourceField = Definition->AsNullable<uLang::CDataDefinition>();
		if (SourceField != nullptr && !RetainedFieldNames.Contains(FName(*Private::ToFString(SourceField->AsNameCString()))))
		{
			AddFileOf(*SourceField);
		}
	}

	TArray<const uLang::CFunction*> ModeledFunctions;
	Private::CollectModeledFunctions(*SourceModule, ModeledFunctions);
	for (const uLang::CFunction* SourceFunction : ModeledFunctions)
	{
		const FName FunctionName(*Private::ToFString(SourceFunction->AsNameCString()));
		if (!RetainedFunctions.Contains(TPair<FName, FString>(FunctionName, Private::GetFunctionSignature(*SourceFunction))))
		{
			AddFileOf(*SourceFunction);
		}
	}
}

TSharedRef<FVerseCodeModelValue> FExtractor::MakeMemberDefaultValue(
	const uLang::CSemanticProgram& Program,
	const uLang::CDataDefinition& Member)
{
	FDefaultExpansion Expansion;
	return MakeUnauthoredMemberValue(Program, Member, Expansion);
}

FVerseCodeModelType FExtractor::ExtractDeclaredType(const uLang::CDataDefinition& Data)
{
	return ExtractType(GetValueType(Data));
}

bool FExtractor::HasDeclaredDefault(const uLang::CDataDefinition& Member)
{
	return GetFieldValueExpression(Member) != nullptr;
}

TArray<FVerseCodeModelType> FExtractor::ExtractTypeParameters(const FVerseCodeModelProgramReader& Reader, const UE::Core::FVersePath& ClassVersePath)
{
	const uLang::CClass* Class = Reader.ResolveClass(ClassVersePath);
	return Class != nullptr ? ExtractTypeArguments(*Class) : TArray<FVerseCodeModelType>();
}

bool FExtractor::CanInstantiateClass(
	const FVerseCodeModelProgramReader& Reader,
	const UE::Core::FVersePath& ClassVersePath)
{
	const uLang::CClass* Class = Reader.ResolveClass(ClassVersePath);
	return Class != nullptr && CanInstantiateSemanticClass(*Class);
}

static bool CanInstantiateSemanticClass(const uLang::CClass& Class)
{
	if (Private::ToClassKind(Class) == EVerseCodeModelClassKind::Interface || Class.IsAbstract())
	{
		return false;
	}

	// Read off the declarations, so no value is built: this answers for every class in the program when a
	// type list is filtered.
	const uLang::CClass::SInheritanceClosure& Closure = Class.GetOrComputeInheritanceClosure();
	for (const uLang::CClass::SClassAtVersion& AncestorClassAtVersion : Closure._OriginalAndInherited)
	{
		const uLang::CClass* Ancestor = AncestorClassAtVersion._Class;
		if (Ancestor == nullptr)
		{
			continue;
		}

		const bool bIsInherited = Ancestor != &Class;

		for (const uLang::TSRef<uLang::CDefinition>& Definition : Ancestor->GetDefinitions())
		{
			const uLang::CDataDefinition* Member = Definition->AsNullable<uLang::CDataDefinition>();
			if (Member == nullptr || FExtractor::HasDeclaredDefault(*Member))
			{
				continue;
			}

			// An archetype's members are the class's own definitions, so an ancestor's unset member is not
			// in the value and no argument can be written for it. One of this class's own is supplied from
			// the value - as long as this model has a value for its type at all; a reference has no default
			// to invent, as nothing names itself.
			const EVerseCodeModelNodeKind MemberKind = GetTypeKind(GetValueType(*Member));
			if (bIsInherited
				|| MemberKind == EVerseCodeModelNodeKind::Unsupported
				|| MemberKind == EVerseCodeModelNodeKind::Reference)
			{
				return false;
			}
		}
	}

	return true;
}

} // namespace UE::VerseCodeModel
