// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Types/VerseCodeModelType.h"

#include "Algo/AllOf.h"
#include "Nodes/VerseCodeModelValue.h"
#include "Types/VerseCodeModelPath.h"

const TCHAR* FVerseCodeModelType::GetSubtypeMacroName(EVerseCodeModelSubtypeConstraint Constraint)
{
	switch (Constraint)
	{
	case EVerseCodeModelSubtypeConstraint::None:
		return TEXT("subtype");
	case EVerseCodeModelSubtypeConstraint::Castable:
		return TEXT("castable_subtype");
	case EVerseCodeModelSubtypeConstraint::Concrete:
		return TEXT("concrete_subtype");
	case EVerseCodeModelSubtypeConstraint::CastableConcrete:
		return TEXT("castable_concrete_subtype");
	}

	checkf(false, TEXT("A subtype constraint with no spelling: %d."), static_cast<int32>(Constraint));
	return TEXT("subtype");
}

FVerseCodeModelType FVerseCodeModelType::Logic()
{
	FVerseCodeModelType Type;
	Type.Kind = EVerseCodeModelTypeKind::Logic;
	return Type;
}

FVerseCodeModelType FVerseCodeModelType::Int()
{
	FVerseCodeModelType Type;
	Type.Kind = EVerseCodeModelTypeKind::Int;
	return Type;
}

FVerseCodeModelType FVerseCodeModelType::Float()
{
	FVerseCodeModelType Type;
	Type.Kind = EVerseCodeModelTypeKind::Float;
	return Type;
}

FVerseCodeModelType FVerseCodeModelType::Rational()
{
	FVerseCodeModelType Type;
	Type.Kind = EVerseCodeModelTypeKind::Rational;
	return Type;
}

FVerseCodeModelType FVerseCodeModelType::String()
{
	FVerseCodeModelType Type;
	Type.Kind = EVerseCodeModelTypeKind::String;
	return Type;
}

FVerseCodeModelType FVerseCodeModelType::Named(UE::Core::FVersePath DefinitionVersePath, TArray<FVerseCodeModelType> InTypeArguments)
{
	FVerseCodeModelType Type;
	Type.Kind = EVerseCodeModelTypeKind::Named;
	Type.VersePath = MoveTemp(DefinitionVersePath);
	Type.Operands = MoveTemp(InTypeArguments);
	return Type;
}

FVerseCodeModelType FVerseCodeModelType::Message()
{
	static const FVerseCodeModelType MessageType = Named(MakeVersePath(TEXT("/Verse.org/Verse/message")));
	return MessageType;
}

FVerseCodeModelType FVerseCodeModelType::Char8()
{
	FVerseCodeModelType Type;
	Type.Kind = EVerseCodeModelTypeKind::Char8;
	return Type;
}

FVerseCodeModelType FVerseCodeModelType::Char32()
{
	FVerseCodeModelType Type;
	Type.Kind = EVerseCodeModelTypeKind::Char32;
	return Type;
}

FVerseCodeModelType FVerseCodeModelType::ArrayOf(FVerseCodeModelType ElementType)
{
	if (ElementType.Formers.IsEmpty() && ElementType.Kind == EVerseCodeModelTypeKind::Char8)
	{
		return String();
	}

	ElementType.Formers.Insert(EVerseCodeModelTypeFormer::Array, 0);
	return ElementType;
}

FVerseCodeModelType FVerseCodeModelType::OptionOf(FVerseCodeModelType ElementType)
{
	ElementType.Formers.Insert(EVerseCodeModelTypeFormer::Option, 0);
	return ElementType;
}

FVerseCodeModelType FVerseCodeModelType::Tuple(TArray<FVerseCodeModelType> ElementTypes)
{
	FVerseCodeModelType Type;
	Type.Kind = EVerseCodeModelTypeKind::Tuple;
	Type.Operands = MoveTemp(ElementTypes);
	return Type;
}

FVerseCodeModelType FVerseCodeModelType::Map(FVerseCodeModelType KeyType, FVerseCodeModelType ValueType)
{
	FVerseCodeModelType Type;
	Type.Kind = EVerseCodeModelTypeKind::Map;
	Type.Operands = { MoveTemp(KeyType), MoveTemp(ValueType) };
	return Type;
}

FVerseCodeModelType FVerseCodeModelType::GetKeyType() const
{
	return Kind == EVerseCodeModelTypeKind::Map ? Operands[0] : FVerseCodeModelType();
}

FVerseCodeModelType FVerseCodeModelType::GetValueType() const
{
	return Kind == EVerseCodeModelTypeKind::Map ? Operands[1] : FVerseCodeModelType();
}

FVerseCodeModelType FVerseCodeModelType::SubtypeOf(FVerseCodeModelType BoundType, EVerseCodeModelSubtypeConstraint Constraint)
{
	BoundType.Formers.Insert(EVerseCodeModelTypeFormer::Subtype, 0);
	BoundType.SubtypeConstraint = Constraint;
	return BoundType;
}

FVerseCodeModelType FVerseCodeModelType::Unsupported(FString InText)
{
	FVerseCodeModelType Type;
	Type.Kind = EVerseCodeModelTypeKind::Unsupported;
	Type.Text = MoveTemp(InText);
	return Type;
}

EVerseCodeModelTypeKind FVerseCodeModelType::GetKind() const
{
	if (Formers.IsEmpty())
	{
		return Kind;
	}

	switch (Formers[0])
	{
	case EVerseCodeModelTypeFormer::Array:
		return EVerseCodeModelTypeKind::Array;
	case EVerseCodeModelTypeFormer::Option:
		return EVerseCodeModelTypeKind::Option;
	default:
		return EVerseCodeModelTypeKind::Subtype;
	}
}

bool FVerseCodeModelType::IsValid() const
{
	switch (Kind)
	{
	case EVerseCodeModelTypeKind::Named:
		return VersePath.IsValid() && Algo::AllOf(Operands, &FVerseCodeModelType::IsValid);
	case EVerseCodeModelTypeKind::Tuple:
	case EVerseCodeModelTypeKind::Map:
		return Algo::AllOf(Operands, &FVerseCodeModelType::IsValid);
	case EVerseCodeModelTypeKind::Unsupported:
		return !Text.IsEmpty();
	default:
		return true;
	}
}

bool FVerseCodeModelType::IsSupported() const
{
	return IsValid() && Kind != EVerseCodeModelTypeKind::Unsupported && Algo::AllOf(Operands, &FVerseCodeModelType::IsSupported);
}

FString FVerseCodeModelType::ToDisplayText() const
{
	// Prefixes open from the outside in; a subtype closes a bracket after everything it wraps.
	FString Result;
	int32 OpenBrackets = 0;
	for (const EVerseCodeModelTypeFormer Former : Formers)
	{
		switch (Former)
		{
		case EVerseCodeModelTypeFormer::Array:
			Result += TEXT("[]");
			break;
		case EVerseCodeModelTypeFormer::Option:
			Result += TEXT("?");
			break;
		default:
			Result += GetSubtypeMacroName(SubtypeConstraint);
			Result += TEXT("(");
			++OpenBrackets;
			break;
		}
	}

	Result += GetTerminalDisplayText();
	for (int32 Index = 0; Index < OpenBrackets; ++Index)
	{
		Result += TEXT(")");
	}

	return Result;
}

FString FVerseCodeModelType::GetTerminalDisplayText() const
{
	switch (Kind)
	{
	case EVerseCodeModelTypeKind::Logic:
		return FVerseCodeModelLogicValue::StaticTypeText;
	case EVerseCodeModelTypeKind::Int:
		return FVerseCodeModelIntValue::StaticTypeText;
	case EVerseCodeModelTypeKind::Float:
		return FVerseCodeModelFloatValue::StaticTypeText;
	case EVerseCodeModelTypeKind::String:
		return FVerseCodeModelStringValue::StaticTypeText;
	case EVerseCodeModelTypeKind::Rational:
		return FVerseCodeModelRationalValue::StaticTypeText;
	case EVerseCodeModelTypeKind::Char8:
		return FVerseCodeModelChar8Value::StaticTypeText;
	case EVerseCodeModelTypeKind::Char32:
		return FVerseCodeModelChar32Value::StaticTypeText;
	case EVerseCodeModelTypeKind::Named:
	{
		FString Result = GetVersePathLeaf(VersePath);
		if (!Operands.IsEmpty())
		{
			Result += TEXT("(");
			for (int32 Index = 0; Index < Operands.Num(); ++Index)
			{
				Result += Index > 0 ? TEXT(", ") : TEXT("");
				Result += Operands[Index].ToDisplayText();
			}
			Result += TEXT(")");
		}
		return Result;
	}
	case EVerseCodeModelTypeKind::Tuple:
	{
		TArray<FString> ElementTexts;
		for (const FVerseCodeModelType& ElementType : Operands)
		{
			ElementTexts.Add(ElementType.ToDisplayText());
		}
		return FString::Printf(TEXT("tuple(%s)"), *FString::Join(ElementTexts, TEXT(", ")));
	}
	case EVerseCodeModelTypeKind::Map:
		return FString::Printf(TEXT("[%s]%s"), *Operands[0].ToDisplayText(), *Operands[1].ToDisplayText());
	default:
		return Text;
	}
}

bool FVerseCodeModelType::operator==(const FVerseCodeModelType& Other) const
{
	return Kind == Other.Kind
		&& Formers == Other.Formers
		&& SubtypeConstraint == Other.SubtypeConstraint
		&& VersePath == Other.VersePath
		&& Text == Other.Text
		&& Operands == Other.Operands;
}
