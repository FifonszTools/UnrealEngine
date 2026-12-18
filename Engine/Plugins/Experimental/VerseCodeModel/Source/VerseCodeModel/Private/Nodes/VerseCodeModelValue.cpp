// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Nodes/VerseCodeModelValue.h"

#include "Algo/AllOf.h"
#include "CoreGlobals.h"
#include "Import/VerseCodeModelImport.h"
#include "Math/NumericLimits.h"
#include "Math/UnrealMathUtility.h"
#include "Misc/AssertionMacros.h"
#include "Misc/CString.h"
#include "Misc/StringBuilder.h"
#include "Nodes/VerseCodeModelBuilder.h"
#include "Nodes/VerseCodeModelClass.h"
#include "Nodes/VerseCodeModelExpression.h"
#include "Nodes/VerseCodeModelField.h"
#include "Types/VerseCodeModelPath.h"
#include "VerseCodeModel.h"
#include "VerseCodeModelInternal.h"
#include "VerseCodeModelLog.h"
#include "VerseCodeModelRefusal.h"
#include "VerseRuntimeValue.h"
#include "Write/VerseCodeModelWrite.h"

#define LOCTEXT_NAMESPACE "VerseCodeModelValue"

namespace UE::VerseCodeModel::Private
{

static bool ToRuntimeValue(const FVerseCodeModelValue& Value, FVerseRuntimeValue& OutRuntimeValue)
{
	OutRuntimeValue.Status = EVerseRuntimeValueStatus::Value;
	if (const FVerseCodeModelLogicValue* Logic = CastNode<FVerseCodeModelLogicValue>(&Value))
	{
		OutRuntimeValue.Value.Set<bool>(Logic->GetValue());
		return true;
	}

	if (const FVerseCodeModelIntValue* Int = CastNode<FVerseCodeModelIntValue>(&Value))
	{
		OutRuntimeValue.Value.Set<int64>(Int->GetValue());
		return true;
	}

	if (const FVerseCodeModelFloatValue* Float = CastNode<FVerseCodeModelFloatValue>(&Value))
	{
		OutRuntimeValue.Value.Set<double>(Float->GetValue());
		return true;
	}

	if (const FVerseCodeModelStringValue* String = CastNode<FVerseCodeModelStringValue>(&Value))
	{
		OutRuntimeValue.Value.Set<FString>(String->GetValue());
		return true;
	}

	if (const FVerseCodeModelRationalValue* Rational = CastNode<FVerseCodeModelRationalValue>(&Value))
	{
		OutRuntimeValue.Value.Set<FVerseRuntimeRational>(FVerseRuntimeRational{ Rational->GetValue().Numerator, Rational->GetValue().Denominator });
		return true;
	}

	return false;
}

TOptional<FVerseRuntimeMemberPath> ToRuntimeMemberPath(const FVerseCodeModelValue& Value)
{
	// Up through the values that hold this one, to the field. Each archetype step is a member the runtime can name; an
	// array element is reached by position, which it cannot.
	TArray<FVerseRuntimeMemberStep> Steps;
	const FVerseCodeModelNode* Node = &Value;
	const FVerseCodeModelNode* Parent = Node->GetParentNode();
	while (const FVerseCodeModelValue* Holder = CastNode<FVerseCodeModelValue>(Parent))
	{
		const TOptional<FVerseCodeModelNodeStep> Step = Holder->GetStepTo(*Node);
		if (!Step.IsSet() || Step->IsIndex() || !Step->OwnerTypeVersePath.IsValid())
		{
			return TOptional<FVerseRuntimeMemberPath>();
		}

		Steps.Insert({ Step->Slot, Step->OwnerTypeVersePath }, 0);
		Node = Parent;
		Parent = Node->GetParentNode();
	}

	// The field's declaring path, not its current name: a rename is the model's until a build, while the runtime
	// still holds the member under the name the source declares.
	const FVerseCodeModelField* Field = CastNode<FVerseCodeModelField>(Parent);
	const FVerseCodeModelClass* Owner = Field != nullptr ? Field->GetOwningClass() : nullptr;
	if (Owner == nullptr)
	{
		return TOptional<FVerseRuntimeMemberPath>();
	}

	// Trap: a field also holds the arguments of its attributes, which are no part of what the running program holds for
	// the member. Only the field's own value, its implied child, is addressed there.
	const TOptional<FVerseCodeModelNodeStep> FieldStep = Field->GetStepTo(*Node);
	if (!FieldStep.IsSet() || !FieldStep->bImplied)
	{
		return TOptional<FVerseRuntimeMemberPath>();
	}

	// An added field or a requested override is in no running program until its save and build, and a write
	// addressed by name could land on the inherited member instead.
	if (UE::VerseCodeModel::FModelBuilder::GetMemberWriteIntent(*Field) == EVerseCodeModelWriteIntent::Insert)
	{
		return TOptional<FVerseRuntimeMemberPath>();
	}

	// Nor is anything of a class read from an adopted file, whose text no build has compiled: a field may be only the
	// text's, or be retyped there, and a write by name would land on the build's member.
	const FVerseCodeModel* CodeModel = Owner->GetCodeModel();
	if (CodeModel != nullptr && CodeModel->Source().IsFileAdopted(UE::VerseCodeModel::FModelBuilder::GetClassSourceFilePath(*Owner)))
	{
		return TOptional<FVerseRuntimeMemberPath>();
	}

	FVerseRuntimeMemberPath MemberPath;
	MemberPath.TypeVersePath = Owner->GetVersePath();
	MemberPath.MemberVersePath = Field->GetSourceVersePath();
	MemberPath.Steps = MoveTemp(Steps);
	return MemberPath;
}

/** Writes Source to the runtime member that Target sits at. Does nothing when no class reaches Target. */
static void WriteRuntimeValue(const FVerseCodeModelValue& Target, const FVerseCodeModelValue& Source)
{
	const TOptional<FVerseRuntimeMemberPath> MemberPath = ToRuntimeMemberPath(Target);
	if (!MemberPath.IsSet())
	{
		return;
	}

	FVerseRuntimeValue RuntimeValue;
	if (!ToRuntimeValue(Source, RuntimeValue))
	{
		return;
	}

	UE::VerseCodeModelVM::SetRuntimeValue(*MemberPath, RuntimeValue);
}

void RevertRuntimeWrites(const FVerseCodeModelValue& Value)
{
	// Only a value that differs from its original still has an edit in the runtime: one edited back has already
	// written its original there, and writing it again would only dirty every inheriting instance's package.
	const TSharedPtr<const FVerseCodeModelValue>& Original = Value.GetOriginal();
	if (Original.IsValid() && !Value.Equals(*Original))
	{
		WriteRuntimeValue(Value, *Original);
	}

	if (const FVerseCodeModelCompositeValue* Composite = CastNode<FVerseCodeModelCompositeValue>(&Value))
	{
		for (int32 Index = 0; Index < Composite->GetElementNum(); ++Index)
		{
			if (const TSharedPtr<const FVerseCodeModelValue> Element = Composite->GetElementValue(Index).Pin())
			{
				RevertRuntimeWrites(*Element);
			}
		}
	}
}

FVerseCodeModelResult CanDeclareValue(const FVerseCodeModelValue& Value, const FString& DisplayName)
{
	const FVerseCodeModelType& Type = Value.GetDeclaredType();
	if (!Type.IsSupported())
	{
		return FVerseCodeModelResult::Refused(FText::Format(LOCTEXT("TypeNotWritable", "'{0}' cannot be declared as '{1}', which the model cannot write."), FText::FromString(DisplayName), FText::FromString(Type.ToDisplayText())));
	}

	if (const FVerseCodeModelArchetypeValue* Archetype = CastNode<FVerseCodeModelArchetypeValue>(&Value))
	{
		if (!Archetype->GetTypeVersePath().IsValid())
		{
			return FVerseCodeModelResult::Refused(FText::Format(LOCTEXT("ArchetypeNamesNoClass", "'{0}' holds an archetype that names no class to instantiate."), FText::FromString(DisplayName)));
		}

		if (!Archetype->CanInstantiate())
		{
			return FVerseCodeModelResult::Refused(FText::Format(LOCTEXT("ArchetypeNotInstantiable", "'{0}' cannot be declared: '{1}' cannot be instantiated."), FText::FromString(DisplayName), Archetype->GetTypeVersePath().AsText()));
		}

		return FVerseCodeModelResult::Ok();
	}

	if (const FVerseCodeModelAssetValue* Asset = CastNode<FVerseCodeModelAssetValue>(&Value))
	{
		if (!Asset->GetTypeVersePath().IsValid())
		{
			return FVerseCodeModelResult::Refused(FText::Format(LOCTEXT("AssetNamesNoType", "'{0}' holds an asset that names no asset type."), FText::FromString(DisplayName)));
		}

		return FVerseCodeModelResult::Ok();
	}

	if (const FVerseCodeModelArrayValue* Array = CastNode<FVerseCodeModelArrayValue>(&Value))
	{
		if (!Array->CanInstantiate())
		{
			return FVerseCodeModelResult::Refused(FText::Format(LOCTEXT("ArrayElementNotWritable", "'{0}' cannot be declared: an element of it cannot be written to Verse source."), FText::FromString(DisplayName)));
		}

		return FVerseCodeModelResult::Ok();
	}

	if (const FVerseCodeModelOptionValue* Option = CastNode<FVerseCodeModelOptionValue>(&Value))
	{
		if (!Option->CanInstantiate())
		{
			return FVerseCodeModelResult::Refused(FText::Format(LOCTEXT("OptionValueNotWritable", "'{0}' cannot be declared: the value its option holds cannot be written to Verse source."), FText::FromString(DisplayName)));
		}

		return FVerseCodeModelResult::Ok();
	}

	if (const FVerseCodeModelMapValue* Map = CastNode<FVerseCodeModelMapValue>(&Value))
	{
		if (!Map->CanInstantiate())
		{
			return FVerseCodeModelResult::Refused(FText::Format(LOCTEXT("MapEntryNotWritable", "'{0}' cannot be declared: a key or a value of it cannot be written to Verse source."), FText::FromString(DisplayName)));
		}

		return FVerseCodeModelResult::Ok();
	}

	if (const FVerseCodeModelTupleValue* Tuple = CastNode<FVerseCodeModelTupleValue>(&Value))
	{
		if (!Tuple->CanInstantiate())
		{
			return FVerseCodeModelResult::Refused(FText::Format(LOCTEXT("TupleNotWritable", "'{0}' cannot be declared: a tuple of one element, or an element of it, cannot be written to Verse source."), FText::FromString(DisplayName)));
		}

		return FVerseCodeModelResult::Ok();
	}

	if (const FVerseCodeModelReferenceValue* Reference = CastNode<FVerseCodeModelReferenceValue>(&Value))
	{
		if (!Reference->GetReferencedVersePath().IsValid())
		{
			return FVerseCodeModelResult::Refused(FText::Format(LOCTEXT("ReferenceNamesNothing", "'{0}' names nothing to declare it with."), FText::FromString(DisplayName)));
		}

		return FVerseCodeModelResult::Ok();
	}

	if (Value.IsA<FVerseCodeModelUnsupportedValue>())
	{
		return FVerseCodeModelResult::Refused(FText::Format(LOCTEXT("KindNotDeclarable", "'{0}' cannot be declared: only logic, int, float, string, array and class members can be declared."), FText::FromString(DisplayName)));
	}

	if (!Value.ToVerseText().IsSet())
	{
		return FVerseCodeModelResult::Refused(FText::Format(LOCTEXT("ValueNotWritable", "'{0}' holds a value that cannot be written to Verse source."), FText::FromString(DisplayName)));
	}

	return FVerseCodeModelResult::Ok();
}

/** What CanNameDefinition and CanNameMemberDefinition share: DefinitionVersePath is a constant of DeclaredType that the scope holding Holder may read. */
static FVerseCodeModelResult CanNameDefinitionFrom(const FVerseCodeModelValue& Holder, const FVerseCodeModelType& DeclaredType, const UE::Core::FVersePath& DefinitionVersePath)
{
	const FVerseCodeModelScope* Owner = Holder.GetOwningScope();
	const FVerseCodeModel* CodeModel = Holder.GetCodeModel();
	if (Owner == nullptr || CodeModel == nullptr)
	{
		return FVerseCodeModelResult::Refused(LOCTEXT("NameUnheld", "The value is held by no class or module, so nothing tells what it may name."));
	}

	TArray<UE::Core::FVersePath> Candidates;
	CodeModel->Query().GatherConstantCandidates(DeclaredType, Owner->GetVersePath(), Candidates);
	if (!Candidates.Contains(DefinitionVersePath))
	{
		return FVerseCodeModelResult::Refused(FText::Format(LOCTEXT("NameNotCandidate", "'{0}' is no constant of type '{1}' that '{2}' may read."),
			DefinitionVersePath.AsText(), FText::FromString(DeclaredType.ToDisplayText()), Owner->GetVersePath().AsText()));
	}

	return FVerseCodeModelResult::Ok();
}

/**
 * The name of the constant at DefinitionVersePath as the scope holding Holder reaches it; null, with the reason in
 * OutResult, when no name reaches it. The caller has checked CanNameDefinitionFrom.
 */
static TSharedPtr<FVerseCodeModelExpr> MakeDefinitionNameExpr(const FVerseCodeModelValue& Holder, const UE::Core::FVersePath& DefinitionVersePath, FVerseCodeModelResult& OutResult)
{
	const FVerseCodeModelScope* Owner = Holder.GetOwningScope();
	const TOptional<FString> Spelling = Holder.GetCodeModel()->Text().SpellReference(DefinitionVersePath, Owner->GetVersePath());
	if (!Spelling.IsSet())
	{
		OutResult = FVerseCodeModelResult::Refused(FText::Format(LOCTEXT("NameUnspelled", "No name reaches '{0}' from '{1}'."), DefinitionVersePath.AsText(), Owner->GetVersePath().AsText()));
		return nullptr;
	}

	// module.name is the name read through the module, as a body spells it; only the last part names the constant.
	TArray<FString> Parts;
	Spelling->ParseIntoArray(Parts, TEXT("."));
	TSharedPtr<FVerseCodeModelExpr> Context;
	for (int32 Index = 0; Index < Parts.Num() - 1; ++Index)
	{
		Context = FVerseCodeModelExpr::Make<FVerseCodeModelIdentifierExpr>(FName(*Parts[Index]), Context);
	}
	return FVerseCodeModelExpr::Make<FVerseCodeModelIdentifierExpr>(FName(*Parts.Last()), Context, FString(), DefinitionVersePath, EVerseCodeModelReferentKind::Data);
}

static FString FormatFloatText(double Value)
{
	FString Text;
	for (int32 Precision = 15; Precision <= 17; ++Precision)
	{
		Text = FString::Printf(TEXT("%.*g"), Precision, Value);
		if (FCString::Atod(*Text) == Value)
		{
			break;
		}
	}

	return Text.Contains(TEXT(".")) || Text.Contains(TEXT("e")) ? Text : Text + TEXT(".0");
}

} // namespace UE::VerseCodeModel::Private

TOptional<FString> FVerseCodeModelValue::ToVerseText() const
{
	return TOptional<FString>();
}

FVerseCodeModelResult FVerseCodeModelValue::ImportVerseText(const FString& Text)
{
	check(IsInGameThread());

	UE::VerseCodeModel::Private::FRefusalReasons Reasons;
	if (!UE::VerseCodeModel::FImporter::ImportValueText(Text, *this, Reasons))
	{
		return FVerseCodeModelResult::Refused(Reasons.GetReason(LOCTEXT("ValueTextNotImported", "The text spells no value.")));
	}

	return FVerseCodeModelResult::Ok();
}

FVerseCodeModelResult FVerseCodeModelValue::CanImportVerseText(const FString& Text) const
{
	UE::VerseCodeModel::Private::FRefusalReasons Reasons;
	if (!UE::VerseCodeModel::FImporter::CanImportValueText(Text, *this, Reasons))
	{
		return FVerseCodeModelResult::Refused(Reasons.GetReason(FText::Format(LOCTEXT("ValueTextDoesNotFit", "The text does not spell a value for a '{0}'."), FText::FromString(GetDeclaredType().ToDisplayText()))));
	}

	return FVerseCodeModelResult::Ok();
}

TOptional<FString> FVerseCodeModelValue::ExportVerseText() const
{
	FString Text = UE::VerseCodeModel::FWriter::ExportValueText(*this);
	return Text.IsEmpty() ? TOptional<FString>() : TOptional<FString>(MoveTemp(Text));
}

bool FVerseCodeModelValue::IsModified() const
{
	return Original.IsValid() && !Equals(*Original);
}

bool FVerseCodeModelValue::IsEdited() const
{
	return IsModified();
}

const TSharedPtr<const FVerseCodeModelValue>& FVerseCodeModelValue::GetOriginal() const
{
	return Original;
}

const FVerseCodeModelType& FVerseCodeModelValue::GetDeclaredType() const
{
	return DeclaredType;
}

FVerseCodeModelResult FVerseCodeModelValue::Edit(TFunctionRef<void()> Apply, TFunctionRef<void()> Revert)
{
	const bool bFirstChange = !Original.IsValid();
	if (bFirstChange)
	{
		Original = FVerseCodeModelDefaultValue::MakeCopy(*this);
	}

	Apply();

	// A literal only holds a scalar, so a value inside a body has the literal as its direct parent.
	const FVerseCodeModelLiteralExpr* Literal = CastNode<FVerseCodeModelLiteralExpr>(GetParentNode());
	if (Literal == nullptr)
	{
		WriteToRuntime();
		return FVerseCodeModelResult::Ok();
	}
	if (Literal->HandleValueEdited())
	{
		return FVerseCodeModelResult::Ok();
	}

	Revert();
	if (bFirstChange)
	{
		Original.Reset();
	}
	return FVerseCodeModelResult::Refused(LOCTEXT("HolderRefusedEdit", "The function that holds the value refused the change: LogVerseCodeModel has the reason."));
}

void FVerseCodeModelValue::WriteToRuntime() const
{
	UE::VerseCodeModel::Private::WriteRuntimeValue(*this, *this);
}

FString FVerseCodeModelLogicValue::ToDisplayString() const
{
	return Value ? TEXT("true") : TEXT("false");
}

TOptional<FString> FVerseCodeModelLogicValue::ToVerseText() const
{
	return FString(Value ? TEXT("true") : TEXT("false"));
}

FString FVerseCodeModelIntValue::ToDisplayString() const
{
	return FString::Printf(TEXT("%lld"), Value);
}

TOptional<FString> FVerseCodeModelIntValue::ToVerseText() const
{
	return FString::Printf(TEXT("%lld"), Value);
}

FString FVerseCodeModelFloatValue::ToDisplayString() const
{
	return FString::SanitizeFloat(Value);
}

TOptional<FString> FVerseCodeModelFloatValue::ToVerseText() const
{
	if (!FMath::IsFinite(Value))
	{
		return TOptional<FString>();
	}

	return UE::VerseCodeModel::Private::FormatFloatText(Value);
}

TOptional<FVerseCodeModelRational> FVerseCodeModelRational::GetNormalized() const
{
	if (Denominator == 0)
	{
		return TOptional<FVerseCodeModelRational>();
	}

	// As magnitudes, which hold the lowest int64 where its negation does not.
	const auto GetMagnitude = [](int64 Signed) { return Signed < 0 ? 0 - static_cast<uint64>(Signed) : static_cast<uint64>(Signed); };
	uint64 NumeratorMagnitude = GetMagnitude(Numerator);
	uint64 DenominatorMagnitude = GetMagnitude(Denominator);

	uint64 Divisor = NumeratorMagnitude;
	uint64 Remainder = DenominatorMagnitude;
	while (Remainder != 0)
	{
		const uint64 Next = Divisor % Remainder;
		Divisor = Remainder;
		Remainder = Next;
	}

	NumeratorMagnitude /= Divisor;
	DenominatorMagnitude /= Divisor;

	const bool bIsNegative = NumeratorMagnitude != 0 && (Numerator < 0) != (Denominator < 0);
	const uint64 MaxMagnitude = static_cast<uint64>(MAX_int64);
	if (DenominatorMagnitude > MaxMagnitude || NumeratorMagnitude > (bIsNegative ? MaxMagnitude + 1 : MaxMagnitude))
	{
		return TOptional<FVerseCodeModelRational>();
	}

	FVerseCodeModelRational Normalized;
	Normalized.Numerator = static_cast<int64>(bIsNegative ? 0 - NumeratorMagnitude : NumeratorMagnitude);
	Normalized.Denominator = static_cast<int64>(DenominatorMagnitude);
	return Normalized;
}

FVerseCodeModelRationalValue::FVerseCodeModelRationalValue(FPrivateToken Token, FVerseCodeModelRational InValue, FVerseCodeModelType InDeclaredType)
	: TVerseCodeModelLiteralValue(Token, InValue.GetNormalized().Get(InValue), MoveTemp(InDeclaredType))
{
}

FVerseCodeModelResult FVerseCodeModelRationalValue::SetValue(FVerseCodeModelRational InValue)
{
	const TOptional<FVerseCodeModelRational> Normalized = InValue.GetNormalized();
	if (!Normalized.IsSet())
	{
		return FVerseCodeModelResult::Refused(FText::Format(
			LOCTEXT("NotAFraction", "{0}/{1} is not a fraction a rational can hold: the denominator is zero, or its lowest terms do not fit."),
			FText::AsNumber(InValue.Numerator, &FNumberFormattingOptions::DefaultNoGrouping()),
			FText::AsNumber(InValue.Denominator, &FNumberFormattingOptions::DefaultNoGrouping())));
	}

	return TVerseCodeModelLiteralValue::SetValue(*Normalized);
}

FString FVerseCodeModelRationalValue::ToDisplayString() const
{
	return Value.IsInteger()
		? FString::Printf(TEXT("%lld"), Value.Numerator)
		: FString::Printf(TEXT("%lld/%lld"), Value.Numerator, Value.Denominator);
}

TOptional<FString> FVerseCodeModelRationalValue::ToVerseText() const
{
	if (Value.IsInteger())
	{
		return FString::Printf(TEXT("%lld"), Value.Numerator);
	}

	// Held as given, not normalized: no fraction to spell.
	if (Value.Denominator <= 0)
	{
		return TOptional<FString>();
	}

	return FString::Printf(TEXT("%lld/%lld or 0"), Value.Numerator, Value.Denominator);
}

FString FVerseCodeModelStringValue::ToDisplayString() const
{
	return FString::Printf(TEXT("\"%s\""), *Value);
}

TOptional<FString> FVerseCodeModelStringValue::ToVerseText() const
{
	return Value;
}

FString FVerseCodeModelChar8Value::ToDisplayString() const
{
	return ToVerseText().GetValue();
}

TOptional<FString> FVerseCodeModelChar8Value::ToVerseText() const
{
	// Printed by the compiler's own char literal, so that the text and the node the writer builds spell the same.
	return UE::VerseCodeModel::Private::ToFString(UE::VerseCodeModel::Private::MakeChar8LiteralNode(Value, Verse::NullWhence())->ToString());
}

FVerseCodeModelResult FVerseCodeModelChar32Value::SetValue(uint32 InCodePoint)
{
	if (!IsUnicodeScalar(InCodePoint))
	{
		return FVerseCodeModelResult::Refused(FText::Format(LOCTEXT("NotUnicodeScalar", "0x{0} is not a Unicode scalar value, which a char32 holds."), FText::FromString(FString::Printf(TEXT("%X"), InCodePoint))));
	}

	return TVerseCodeModelLiteralValue::SetValue(InCodePoint);
}

FString FVerseCodeModelChar32Value::ToDisplayString() const
{
	return ToVerseText().Get(FString::Printf(TEXT("<not a scalar value: 0x%X>"), Value));
}

TOptional<FString> FVerseCodeModelChar32Value::ToVerseText() const
{
	if (!IsUnicodeScalar(Value))
	{
		return TOptional<FString>();
	}

	return UE::VerseCodeModel::Private::ToFString(UE::VerseCodeModel::Private::MakeChar32LiteralNode(Value, Verse::NullWhence())->ToString());
}

void FVerseCodeModelCompositeValue::GetChildNodes(TArray<const FVerseCodeModelNode*>& OutChildren) const
{
	for (int32 Index = 0; Index < GetElementNum(); ++Index)
	{
		if (const TSharedPtr<const FVerseCodeModelValue> Element = GetElementValue(Index).Pin())
		{
			OutChildren.Add(Element.Get());
		}
	}
}

bool FVerseCodeModelCompositeValue::IsAnyElementModified() const
{
	for (int32 Index = 0; Index < GetElementNum(); ++Index)
	{
		const TSharedPtr<const FVerseCodeModelValue> Element = GetElementValue(Index).Pin();
		if (Element.IsValid() && Element->IsModified())
		{
			return true;
		}
	}

	return false;
}

bool FVerseCodeModelCompositeValue::IsAnyElementEdited() const
{
	for (int32 Index = 0; Index < GetElementNum(); ++Index)
	{
		const TSharedPtr<const FVerseCodeModelValue> Element = GetElementValue(Index).Pin();
		if (Element.IsValid() && Element->IsEdited())
		{
			return true;
		}
	}

	return false;
}

FVerseCodeModelArchetypeValue::FVerseCodeModelArchetypeValue(
	FPrivateToken Token,
	UE::Core::FVersePath InTypeVersePath,
	TArray<TPair<FName, TSharedRef<FVerseCodeModelValue>>> InMembers,
	bool bInCanInstantiate)
	: FVerseCodeModelArchetypeValue(Token, MoveTemp(InTypeVersePath), TArray<FVerseCodeModelType>(), MoveTemp(InMembers), FVerseCodeModelType(), bInCanInstantiate)
{
}

FVerseCodeModelArchetypeValue::FVerseCodeModelArchetypeValue(
	FPrivateToken,
	UE::Core::FVersePath InTypeVersePath,
	TArray<FVerseCodeModelType> InTypeArguments,
	TArray<TPair<FName, TSharedRef<FVerseCodeModelValue>>> InMembers,
	FVerseCodeModelType InDeclaredType,
	bool bInCanInstantiate)
	: FVerseCodeModelCompositeValue(InDeclaredType.IsValid() ? MoveTemp(InDeclaredType) : FVerseCodeModelType::Named(InTypeVersePath, InTypeArguments))
	, InstantiatedType(FVerseCodeModelType::Named(MoveTemp(InTypeVersePath), MoveTemp(InTypeArguments)))
	, bCanInstantiate(bInCanInstantiate)
{
	Children.Reserve(InMembers.Num());
	for (TPair<FName, TSharedRef<FVerseCodeModelValue>>& Member : InMembers)
	{
		const FChild& Child = Children.Add_GetRef({Member.Key, Member.Key, MoveTemp(Member.Value)});
		Hold(*Child.Value);
	}
}

FVerseCodeModelArchetypeValue::FVerseCodeModelArchetypeValue(FLoadedToken, FVerseCodeModelType InInstantiatedType, TArray<FChild> InChildren, bool bInCanInstantiate, FVerseCodeModelType InDeclaredType)
	: FVerseCodeModelCompositeValue(MoveTemp(InDeclaredType))
	, InstantiatedType(MoveTemp(InInstantiatedType))
	, bCanInstantiate(bInCanInstantiate)
	, Children(MoveTemp(InChildren))
{
	for (const FChild& Child : Children)
	{
		Hold(*Child.Value);
	}
}

FVerseCodeModelArchetypeValue::~FVerseCodeModelArchetypeValue()
{
	for (const FChild& Child : Children)
	{
		Release(*Child.Value);
	}
}

const UE::Core::FVersePath& FVerseCodeModelArchetypeValue::GetTypeVersePath() const
{
	return InstantiatedType.GetVersePath();
}

int32 FVerseCodeModelArchetypeValue::GetElementNum() const
{
	return Children.Num();
}

TWeakPtr<const FVerseCodeModelValue> FVerseCodeModelArchetypeValue::GetElementValue(int32 Index) const
{
	return Children.IsValidIndex(Index) ? TWeakPtr<const FVerseCodeModelValue>(Children[Index].Value) : nullptr;
}

TWeakPtr<FVerseCodeModelValue> FVerseCodeModelArchetypeValue::GetMutableElementValue(int32 Index)
{
	return Children.IsValidIndex(Index) ? TWeakPtr<FVerseCodeModelValue>(Children[Index].Value) : nullptr;
}

FName FVerseCodeModelArchetypeValue::GetElementName(int32 Index) const
{
	return Children.IsValidIndex(Index) ? Children[Index].Name : NAME_None;
}

int32 FVerseCodeModelArchetypeValue::GetElementIndex(FName Name) const
{
	return Children.IndexOfByPredicate(
		[Name](const FChild& Candidate)
		{
			return Candidate.Name.IsEqual(Name, ENameCase::CaseSensitive);
		});
}

TOptional<FVerseCodeModelNodeStep> FVerseCodeModelArchetypeValue::GetStepTo(const FVerseCodeModelNode& Child) const
{
	const FChild* Held = Children.FindByPredicate(
		[&Child](const FChild& Candidate)
		{
			return &Candidate.Value.Get() == &Child;
		});
	if (Held == nullptr)
	{
		return TOptional<FVerseCodeModelNodeStep>();
	}

	FVerseCodeModelNodeStep Step;
	Step.Slot = Held->Name;
	Step.OwnerTypeVersePath = GetTypeVersePath();
	return Step;
}

FString FVerseCodeModelArchetypeValue::ToDisplayString() const
{
	FString Text = GetTypeName() + TEXT("{");

	for (int32 Index = 0; Index < Children.Num(); ++Index)
	{
		if (Index > 0)
		{
			Text += TEXT(", ");
		}

		Text += Children[Index].Name.ToString();
		Text += TEXT(" := ");
		Text += Children[Index].Value->ToDisplayString();
	}

	return Text + TEXT("}");
}

bool FVerseCodeModelArchetypeValue::Equals(const FVerseCodeModelValue& Other) const
{
	const FVerseCodeModelArchetypeValue* OtherArchetype = CastNode<FVerseCodeModelArchetypeValue>(&Other);
	if (OtherArchetype == nullptr
		|| OtherArchetype->InstantiatedType != InstantiatedType
		|| OtherArchetype->Children.Num() != Children.Num())
	{
		return false;
	}

	for (int32 Index = 0; Index < Children.Num(); ++Index)
	{
		if (!OtherArchetype->Children[Index].Name.IsEqual(Children[Index].Name, ENameCase::CaseSensitive)
			|| !OtherArchetype->Children[Index].Value->Equals(*Children[Index].Value))
		{
			return false;
		}
	}

	return true;
}

bool FVerseCodeModelArchetypeValue::RenameMember(FName Name, FName NewName)
{
	const int32 Index = GetElementIndex(Name);
	if (Index == INDEX_NONE)
	{
		return false;
	}

	Children[Index].Name = NewName;
	return true;
}

TWeakPtr<FVerseCodeModelValue> FVerseCodeModelArchetypeValue::AddMemberInitializer(FName Name)
{
	const int32 Index = GetElementIndex(Name);
	const FVerseCodeModelUnknownDefaultValue* UnknownDefault =
		Index != INDEX_NONE ? CastNode<FVerseCodeModelUnknownDefaultValue>(&Children[Index].Value.Get()) : nullptr;
	if (UnknownDefault == nullptr)
	{
		UE_LOGF(LogVerseCodeModel, Log, "'%ls' is not a member '%ls' leaves unwritten.", *Name.ToString(), *GetTypeVersePath());
		return nullptr;
	}

	const TSharedRef<FVerseCodeModelValue> Initializer = UnknownDefault->TypeDefault.MakeInstance();

	// Compared with the member as the source has it, unwritten, so the value is an edit even while it holds the type's
	// default: the declaration's own may differ, and only writing the member says which is meant.
	SetOriginal(*Initializer, Children[Index].Value);

	Release(*Children[Index].Value);
	Children[Index].Value = Initializer;
	Hold(*Initializer);
	return Initializer;
}

bool FVerseCodeModelArchetypeValue::HoldsOmitted(const FChild& Child) const
{
	// An unknown default equals only another: a value is never taken for the default nobody knows.
	return Child.Omitted.IsValid() && Child.Value->Equals(*Child.Omitted);
}

bool FVerseCodeModelArchetypeValue::IsLeftOut(const FChild& Child) const
{
	return Child.bInSource && Child.bLeftOut && HoldsOmitted(Child);
}

bool FVerseCodeModelArchetypeValue::IsArgumentTakenOut(const FChild& Child) const
{
	return Child.bInSource && HoldsOmitted(Child) && (Child.bLeftOut || Child.Value->IsModified());
}

bool FVerseCodeModelArchetypeValue::IsMemberWritten(FName Name) const
{
	const int32 Index = GetElementIndex(Name);
	if (Index == INDEX_NONE)
	{
		return false;
	}

	const FChild& Child = Children[Index];
	if (Child.Value->IsA<FVerseCodeModelUnknownDefaultValue>())
	{
		return false;
	}

	if (Child.bRequired)
	{
		return true;
	}

	return Child.bInSource ? !IsArgumentTakenOut(Child) : Child.Value->IsEdited();
}

void FVerseCodeModelArchetypeValue::ReplaceChildValue(FChild& Child, TSharedRef<FVerseCodeModelValue> NewValue)
{
	// While the outgoing value still has an address to take its runtime edits back through.
	UE::VerseCodeModel::Private::RevertRuntimeWrites(*Child.Value);
	Release(*Child.Value);
	Child.Value = MoveTemp(NewValue);
	Hold(*Child.Value);
}

FVerseCodeModelResult FVerseCodeModelArchetypeValue::CanNameMemberDefinition(FName Name, const UE::Core::FVersePath& DefinitionVersePath) const
{
	const int32 Index = GetElementIndex(Name);
	if (Index == INDEX_NONE)
	{
		return FVerseCodeModelResult::Refused(FText::Format(LOCTEXT("NoMemberToName", "'{0}' declares no member named '{1}'."), GetTypeVersePath().AsText(), FText::FromName(Name)));
	}

	return UE::VerseCodeModel::Private::CanNameDefinitionFrom(*this, Children[Index].Value->GetDeclaredType(), DefinitionVersePath);
}

FVerseCodeModelResult FVerseCodeModelArchetypeValue::NameMemberDefinition(FName Name, const UE::Core::FVersePath& DefinitionVersePath)
{
	const FVerseCodeModelResult Check = CanNameMemberDefinition(Name, DefinitionVersePath);
	if (!Check.bOk)
	{
		return Check;
	}

	FChild& Child = Children[GetElementIndex(Name)];
	if (FVerseCodeModelExpressionValue* Held = CastNode<FVerseCodeModelExpressionValue>(&Child.Value.Get()))
	{
		return Held->NameDefinition(DefinitionVersePath);
	}

	FVerseCodeModelResult Result = FVerseCodeModelResult::Ok();
	const TSharedPtr<FVerseCodeModelExpr> NameExpr = UE::VerseCodeModel::Private::MakeDefinitionNameExpr(*this, DefinitionVersePath, Result);
	if (!NameExpr.IsValid())
	{
		return Result;
	}

	const TSharedRef<FVerseCodeModelValue> Named = FVerseCodeModelValue::Make<FVerseCodeModelExpressionValue>(NameExpr.ToSharedRef(), Child.Value->GetDeclaredType());

	// Compared with what the member held before any edit, so the name is an edit, which a save writes.
	SetOriginal(*Named, FVerseCodeModelDefaultValue::MakeCopy(*Child.Value, true));
	ReplaceChildValue(Child, Named);
	Child.bLeftOut = false;
	return FVerseCodeModelResult::Ok();
}

FVerseCodeModelResult FVerseCodeModelArchetypeValue::RemoveMemberInitializer(FName Name)
{
	const int32 Index = GetElementIndex(Name);
	if (Index == INDEX_NONE)
	{
		return FVerseCodeModelResult::Refused(FText::Format(LOCTEXT("NoMemberToLeaveOut", "'{0}' declares no member named '{1}'."), GetTypeVersePath().AsText(), FText::FromName(Name)));
	}

	FChild& Child = Children[Index];
	if (Child.Value->IsA<FVerseCodeModelUnknownDefaultValue>())
	{
		return FVerseCodeModelResult::Ok();
	}

	if (Child.bRequired || (Child.bInSource && !Child.Omitted.IsValid()))
	{
		return FVerseCodeModelResult::Refused(FText::Format(LOCTEXT("NoDefaultToLeaveOutFor", "'{0}' has no default in '{1}', so an archetype has to write it."), FText::FromName(Name), GetTypeVersePath().AsText()));
	}

	if (!Child.bInSource)
	{
		if (Child.Value->IsEdited())
		{
			ReplaceChildValue(Child, FVerseCodeModelDefaultValue::MakeCopy(*Child.Value, true));
		}

		return FVerseCodeModelResult::Ok();
	}

	if (!IsLeftOut(Child))
	{
		const TSharedRef<FVerseCodeModelValue> LeftOut = FVerseCodeModelDefaultValue::MakeCopy(*Child.Omitted);

		// Compared with what the source writes, as the value it replaces was.
		SetOriginal(*LeftOut, FVerseCodeModelDefaultValue::MakeCopy(*Child.Value, true));
		ReplaceChildValue(Child, LeftOut);
		Child.bLeftOut = true;
	}

	return FVerseCodeModelResult::Ok();
}

bool FVerseCodeModelArchetypeValue::IsModified() const
{
	if (FVerseCodeModelValue::IsModified() || IsAnyElementModified())
	{
		return true;
	}

	return Children.ContainsByPredicate(
		[this](const FChild& Child)
		{
			return !Child.Name.IsEqual(Child.SourceName, ENameCase::CaseSensitive) || IsLeftOut(Child);
		});
}

bool FVerseCodeModelArchetypeValue::IsEdited() const
{
	return FVerseCodeModelValue::IsModified()
		|| IsAnyElementEdited()
		|| Children.ContainsByPredicate([this](const FChild& Child) { return IsLeftOut(Child); });
}

FString FVerseCodeModelArchetypeValue::GetTypeName() const
{
	return InstantiatedType.IsValid() ? InstantiatedType.ToDisplayText() : FString();
}

FVerseCodeModelArrayValue::FVerseCodeModelArrayValue(
	FPrivateToken,
	TArray<TSharedRef<FVerseCodeModelValue>> InElements,
	FVerseCodeModelDefaultValue InDefaultElement,
	FVerseCodeModelType InDeclaredType)
	: FVerseCodeModelCompositeValue(InDeclaredType.IsValid() ? MoveTemp(InDeclaredType) : FVerseCodeModelType::ArrayOf(InDefaultElement.GetValue().GetDeclaredType()))
	, DefaultElement(MoveTemp(InDefaultElement))
	, SourceElementNum(InElements.Num())
{
	Elements.Reserve(InElements.Num());
	for (int32 Index = 0; Index < InElements.Num(); ++Index)
	{
		const FElement& Element = Elements.Add_GetRef({MoveTemp(InElements[Index]), Index});
		Hold(*Element.Value);
	}
}

FVerseCodeModelArrayValue::FVerseCodeModelArrayValue(FLoadedToken, TArray<FElement> InElements, FVerseCodeModelDefaultValue InDefaultElement, int32 InSourceElementNum, FVerseCodeModelType InDeclaredType)
	: FVerseCodeModelCompositeValue(MoveTemp(InDeclaredType))
	, Elements(MoveTemp(InElements))
	, DefaultElement(MoveTemp(InDefaultElement))
	, SourceElementNum(InSourceElementNum)
{
	for (const FElement& Element : Elements)
	{
		Hold(*Element.Value);
	}
}

FVerseCodeModelArrayValue::~FVerseCodeModelArrayValue()
{
	for (const FElement& Element : Elements)
	{
		Release(*Element.Value);
	}
}

int32 FVerseCodeModelArrayValue::GetElementNum() const
{
	return Elements.Num();
}

TWeakPtr<const FVerseCodeModelValue> FVerseCodeModelArrayValue::GetElementValue(int32 Index) const
{
	return Elements.IsValidIndex(Index) ? TWeakPtr<const FVerseCodeModelValue>(Elements[Index].Value) : nullptr;
}

TWeakPtr<FVerseCodeModelValue> FVerseCodeModelArrayValue::GetMutableElementValue(int32 Index)
{
	return Elements.IsValidIndex(Index) ? TWeakPtr<FVerseCodeModelValue>(Elements[Index].Value) : nullptr;
}

FName FVerseCodeModelArrayValue::GetElementName(int32 Index) const
{
	return Elements.IsValidIndex(Index) ? FName(*FString::FromInt(Index)) : NAME_None;
}

int32 FVerseCodeModelArrayValue::GetElementIndex(FName Name) const
{
	FNameBuilder NameText(Name);

	int32 Index = INDEX_NONE;
	if (!LexTryParseString(Index, *NameText) || !Elements.IsValidIndex(Index))
	{
		return INDEX_NONE;
	}

	TStringBuilder<16> IndexText;
	IndexText << Index;

	return NameText.ToView().Equals(IndexText.ToView()) ? Index : INDEX_NONE;
}

TOptional<FVerseCodeModelNodeStep> FVerseCodeModelArrayValue::GetStepTo(const FVerseCodeModelNode& Child) const
{
	const int32 Index = Elements.IndexOfByPredicate(
		[&Child](const FElement& Candidate)
		{
			return &Candidate.Value.Get() == &Child;
		});
	if (Index == INDEX_NONE)
	{
		return TOptional<FVerseCodeModelNodeStep>();
	}

	FVerseCodeModelNodeStep Step;
	Step.Index = Index;
	return Step;
}

TVerseCodeModelNodeResult<FVerseCodeModelValue> FVerseCodeModelArrayValue::AddElement()
{
	return InsertElement(Elements.Num());
}

TVerseCodeModelNodeResult<FVerseCodeModelValue> FVerseCodeModelArrayValue::InsertElement(int32 Index)
{
	if (Index < 0 || Index > Elements.Num())
	{
		return FVerseCodeModelResult::Refused(FText::Format(LOCTEXT("NotAnElementPosition", "{0} is not an element position of an array of {1}."), Index, Elements.Num()));
	}

	// An element of a class no archetype can spell would be written from scratch and rejected by Verse,
	// so the array refuses to hold one at all.
	if (const FVerseCodeModelArchetypeValue* Archetype =
			CastNode<FVerseCodeModelArchetypeValue>(&DefaultElement.GetValue()))
	{
		if (!Archetype->CanInstantiate())
		{
			return FVerseCodeModelResult::Refused(FText::Format(LOCTEXT("ElementNotInstantiable", "'{0}' cannot be instantiated, so no element of it can be added."),
				Archetype->GetTypeVersePath().AsText()));
		}
	}

	const TSharedRef<FVerseCodeModelValue> Added = DefaultElement.MakeInstance();
	Elements.Insert({Added, INDEX_NONE}, Index);
	Hold(*Added);
	return Added;
}

FVerseCodeModelResult FVerseCodeModelArrayValue::RemoveElementAt(int32 Index)
{
	if (!Elements.IsValidIndex(Index))
	{
		return FVerseCodeModelResult::Refused(FText::Format(LOCTEXT("NoElementAt", "The array has no element {0}."), Index));
	}

	Release(*Elements[Index].Value);
	Elements.RemoveAt(Index);
	return FVerseCodeModelResult::Ok();
}

FVerseCodeModelResult FVerseCodeModelArrayValue::MoveElement(int32 FromIndex, int32 ToIndex)
{
	if (!Elements.IsValidIndex(FromIndex) || !Elements.IsValidIndex(ToIndex))
	{
		return FVerseCodeModelResult::Refused(FText::Format(LOCTEXT("NoElementToMove", "The array of {0} has no element {1} to move to {2}."), Elements.Num(), FromIndex, ToIndex));
	}

	if (FromIndex != ToIndex)
	{
		const FElement Moved = Elements[FromIndex];
		Elements.RemoveAt(FromIndex);
		Elements.Insert(Moved, ToIndex);
	}

	return FVerseCodeModelResult::Ok();
}

FVerseCodeModelResult FVerseCodeModelArrayValue::RemoveElementByName(FName Name)
{
	return RemoveElementAt(GetElementIndex(Name));
}

const FVerseCodeModelValue& FVerseCodeModelArrayValue::GetDefaultElement() const
{
	return DefaultElement.GetValue();
}

/** Whether a value held inside an array or an option can be written to Verse source. */
static bool CanWriteHeldValue(const FVerseCodeModelValue& Held)
{
	if (const FVerseCodeModelArchetypeValue* Archetype = CastNode<FVerseCodeModelArchetypeValue>(&Held))
	{
		return Archetype->CanInstantiate();
	}

	if (const FVerseCodeModelArrayValue* Array = CastNode<FVerseCodeModelArrayValue>(&Held))
	{
		return Array->CanInstantiate();
	}

	if (const FVerseCodeModelOptionValue* Option = CastNode<FVerseCodeModelOptionValue>(&Held))
	{
		return Option->CanInstantiate();
	}

	if (const FVerseCodeModelTupleValue* Tuple = CastNode<FVerseCodeModelTupleValue>(&Held))
	{
		return Tuple->CanInstantiate();
	}

	if (const FVerseCodeModelMapValue* Map = CastNode<FVerseCodeModelMapValue>(&Held))
	{
		return Map->CanInstantiate();
	}

	if (const FVerseCodeModelReferenceValue* Reference = CastNode<FVerseCodeModelReferenceValue>(&Held))
	{
		return Reference->GetReferencedVersePath().IsValid();
	}

	return Held.ToVerseText().IsSet();
}

bool FVerseCodeModelArrayValue::CanInstantiate() const
{
	return Algo::AllOf(Elements, [](const FElement& Element) { return CanWriteHeldValue(*Element.Value); });
}

FString FVerseCodeModelArrayValue::ToDisplayString() const
{
	FString Text = TEXT("array{");

	for (int32 Index = 0; Index < Elements.Num(); ++Index)
	{
		if (Index > 0)
		{
			Text += TEXT(", ");
		}

		Text += Elements[Index].Value->ToDisplayString();
	}

	return Text + TEXT("}");
}

bool FVerseCodeModelArrayValue::Equals(const FVerseCodeModelValue& Other) const
{
	const FVerseCodeModelArrayValue* OtherArray = CastNode<FVerseCodeModelArrayValue>(&Other);
	if (OtherArray == nullptr || OtherArray->Elements.Num() != Elements.Num())
	{
		return false;
	}

	for (int32 Index = 0; Index < Elements.Num(); ++Index)
	{
		if (!OtherArray->Elements[Index].Value->Equals(*Elements[Index].Value))
		{
			return false;
		}
	}

	return true;
}

bool FVerseCodeModelArrayValue::IsModified() const
{
	return FVerseCodeModelValue::IsModified() || IsAnyElementModified() || IsRearranged();
}

bool FVerseCodeModelArrayValue::IsEdited() const
{
	return FVerseCodeModelValue::IsModified() || IsAnyElementEdited() || IsRearranged();
}

bool FVerseCodeModelArrayValue::IsRearranged() const
{
	// Positional: an added, removed or moved element leaves some element away from the place the source gave it.
	if (Elements.Num() != SourceElementNum)
	{
		return true;
	}

	for (int32 Index = 0; Index < Elements.Num(); ++Index)
	{
		if (Elements[Index].SourceIndex != Index)
		{
			return true;
		}
	}

	return false;
}

FVerseCodeModelOptionValue::FVerseCodeModelOptionValue(
	FPrivateToken,
	TSharedPtr<FVerseCodeModelValue> InHeld,
	FVerseCodeModelDefaultValue InDefaultValue,
	FVerseCodeModelType InDeclaredType)
	: FVerseCodeModelCompositeValue(InDeclaredType.IsValid() ? MoveTemp(InDeclaredType) : FVerseCodeModelType::OptionOf(InDefaultValue.GetValue().GetDeclaredType()))
	, Held(MoveTemp(InHeld))
	, DefaultValue(MoveTemp(InDefaultValue))
	, bHeldSinceConstruction(Held.IsValid())
{
	if (Held.IsValid())
	{
		Hold(*Held);
	}
}

FVerseCodeModelOptionValue::FVerseCodeModelOptionValue(FLoadedToken, TSharedPtr<FVerseCodeModelValue> InHeld, FVerseCodeModelDefaultValue InDefaultValue, bool bInHeldSinceConstruction, FVerseCodeModelType InDeclaredType)
	: FVerseCodeModelCompositeValue(MoveTemp(InDeclaredType))
	, Held(MoveTemp(InHeld))
	, DefaultValue(MoveTemp(InDefaultValue))
	, bHeldSinceConstruction(bInHeldSinceConstruction)
{
	if (Held.IsValid())
	{
		Hold(*Held);
	}
}

FVerseCodeModelOptionValue::~FVerseCodeModelOptionValue()
{
	if (Held.IsValid())
	{
		Release(*Held);
	}
}

int32 FVerseCodeModelOptionValue::GetElementNum() const
{
	return Held.IsValid() ? 1 : 0;
}

TWeakPtr<const FVerseCodeModelValue> FVerseCodeModelOptionValue::GetElementValue(int32 Index) const
{
	return Index == 0 ? GetHeldValue() : nullptr;
}

TWeakPtr<FVerseCodeModelValue> FVerseCodeModelOptionValue::GetMutableElementValue(int32 Index)
{
	return Index == 0 ? GetMutableHeldValue() : nullptr;
}

FName FVerseCodeModelOptionValue::GetElementName(int32 Index) const
{
	return Index == 0 && Held.IsValid() ? UE::VerseCodeModel::Slots::Value.Resolve() : NAME_None;
}

int32 FVerseCodeModelOptionValue::GetElementIndex(FName Name) const
{
	return Held.IsValid() && Name.IsEqual(UE::VerseCodeModel::Slots::Value.Resolve(), ENameCase::CaseSensitive) ? 0 : INDEX_NONE;
}

FString FVerseCodeModelOptionValue::ToDisplayString() const
{
	return Held.IsValid()
		? FString::Printf(TEXT("option{%s}"), *Held->ToDisplayString())
		: UE::VerseCodeModel::Private::GetReservedSymbolText(uLang::EReservedSymbol::False);
}

bool FVerseCodeModelOptionValue::Equals(const FVerseCodeModelValue& Other) const
{
	const FVerseCodeModelOptionValue* OtherOption = CastNode<FVerseCodeModelOptionValue>(&Other);
	if (OtherOption == nullptr || OtherOption->Held.IsValid() != Held.IsValid())
	{
		return false;
	}

	return !Held.IsValid() || OtherOption->Held->Equals(*Held);
}

bool FVerseCodeModelOptionValue::IsModified() const
{
	return FVerseCodeModelValue::IsModified() || IsAnyElementModified();
}

bool FVerseCodeModelOptionValue::IsEdited() const
{
	return FVerseCodeModelValue::IsModified() || IsAnyElementEdited();
}

TOptional<FVerseCodeModelNodeStep> FVerseCodeModelOptionValue::GetStepTo(const FVerseCodeModelNode& Child) const
{
	if (!Held.IsValid() || &Child != Held.Get())
	{
		return TOptional<FVerseCodeModelNodeStep>();
	}

	FVerseCodeModelNodeStep Step;
	Step.Slot = UE::VerseCodeModel::Slots::Value;
	return Step;
}

bool FVerseCodeModelOptionValue::IsSet() const
{
	return Held.IsValid();
}

TWeakPtr<const FVerseCodeModelValue> FVerseCodeModelOptionValue::GetHeldValue() const
{
	return Held;
}

TWeakPtr<FVerseCodeModelValue> FVerseCodeModelOptionValue::GetMutableHeldValue()
{
	return Held;
}

TVerseCodeModelNodeResult<FVerseCodeModelValue> FVerseCodeModelOptionValue::Set()
{
	if (Held.IsValid())
	{
		return Held.ToSharedRef();
	}

	const TSharedRef<FVerseCodeModelValue> Added = DefaultValue.MakeInstance();
	const FVerseCodeModelResult Result = Edit(
		[this, &Added]
		{
			Held = Added;
			Hold(*Added);
			bHeldSinceConstruction = false;
		},
		[this, &Added]
		{
			Release(*Added);
			Held.Reset();
		});
	if (!Result)
	{
		return Result;
	}

	return Added;
}

FVerseCodeModelResult FVerseCodeModelOptionValue::Unset()
{
	if (!Held.IsValid())
	{
		return FVerseCodeModelResult::Ok();
	}

	const TSharedRef<FVerseCodeModelValue> Previous = Held.ToSharedRef();
	const bool bPreviousSinceConstruction = bHeldSinceConstruction;
	return Edit(
		[this, &Previous]
		{
			Release(*Previous);
			Held.Reset();
			bHeldSinceConstruction = false;
		},
		[this, &Previous, bPreviousSinceConstruction]
		{
			Held = Previous;
			Hold(*Previous);
			bHeldSinceConstruction = bPreviousSinceConstruction;
		});
}

const FVerseCodeModelValue& FVerseCodeModelOptionValue::GetDefaultValue() const
{
	return DefaultValue.GetValue();
}

bool FVerseCodeModelOptionValue::CanInstantiate() const
{
	return !Held.IsValid() || CanWriteHeldValue(*Held);
}

static FVerseCodeModelType MakeTupleTypeOf(const TArray<TSharedRef<FVerseCodeModelValue>>& Elements)
{
	TArray<FVerseCodeModelType> ElementTypes;
	ElementTypes.Reserve(Elements.Num());
	for (const TSharedRef<FVerseCodeModelValue>& Element : Elements)
	{
		ElementTypes.Add(Element->GetDeclaredType());
	}

	return FVerseCodeModelType::Tuple(MoveTemp(ElementTypes));
}

FVerseCodeModelTupleValue::FVerseCodeModelTupleValue(FPrivateToken, TArray<TSharedRef<FVerseCodeModelValue>> InElements, FVerseCodeModelType InDeclaredType)
	: FVerseCodeModelCompositeValue(InDeclaredType.IsValid() ? MoveTemp(InDeclaredType) : MakeTupleTypeOf(InElements))
	, Elements(MoveTemp(InElements))
{
	for (const TSharedRef<FVerseCodeModelValue>& Element : Elements)
	{
		Hold(*Element);
	}
}

FVerseCodeModelTupleValue::~FVerseCodeModelTupleValue()
{
	for (const TSharedRef<FVerseCodeModelValue>& Element : Elements)
	{
		Release(*Element);
	}
}

int32 FVerseCodeModelTupleValue::GetElementNum() const
{
	return Elements.Num();
}

TWeakPtr<const FVerseCodeModelValue> FVerseCodeModelTupleValue::GetElementValue(int32 Index) const
{
	return Elements.IsValidIndex(Index) ? TWeakPtr<const FVerseCodeModelValue>(Elements[Index]) : nullptr;
}

TWeakPtr<FVerseCodeModelValue> FVerseCodeModelTupleValue::GetMutableElementValue(int32 Index)
{
	return Elements.IsValidIndex(Index) ? TWeakPtr<FVerseCodeModelValue>(Elements[Index]) : nullptr;
}

FName FVerseCodeModelTupleValue::GetElementName(int32 Index) const
{
	return Elements.IsValidIndex(Index) ? FName(*FString::FromInt(Index)) : NAME_None;
}

int32 FVerseCodeModelTupleValue::GetElementIndex(FName Name) const
{
	FNameBuilder NameText(Name);

	int32 Index = INDEX_NONE;
	if (!LexTryParseString(Index, *NameText) || !Elements.IsValidIndex(Index))
	{
		return INDEX_NONE;
	}

	TStringBuilder<16> IndexText;
	IndexText << Index;

	return NameText.ToView().Equals(IndexText.ToView()) ? Index : INDEX_NONE;
}

FString FVerseCodeModelTupleValue::ToDisplayString() const
{
	TArray<FString> ElementTexts;
	ElementTexts.Reserve(Elements.Num());
	for (const TSharedRef<FVerseCodeModelValue>& Element : Elements)
	{
		ElementTexts.Add(Element->ToDisplayString());
	}

	return FString::Printf(TEXT("(%s)"), *FString::Join(ElementTexts, TEXT(", ")));
}

bool FVerseCodeModelTupleValue::Equals(const FVerseCodeModelValue& Other) const
{
	const FVerseCodeModelTupleValue* OtherTuple = CastNode<FVerseCodeModelTupleValue>(&Other);
	if (OtherTuple == nullptr || OtherTuple->Elements.Num() != Elements.Num())
	{
		return false;
	}

	for (int32 Index = 0; Index < Elements.Num(); ++Index)
	{
		if (!OtherTuple->Elements[Index]->Equals(*Elements[Index]))
		{
			return false;
		}
	}

	return true;
}

bool FVerseCodeModelTupleValue::IsModified() const
{
	return FVerseCodeModelValue::IsModified() || IsAnyElementModified();
}

bool FVerseCodeModelTupleValue::IsEdited() const
{
	return FVerseCodeModelValue::IsModified() || IsAnyElementEdited();
}

TOptional<FVerseCodeModelNodeStep> FVerseCodeModelTupleValue::GetStepTo(const FVerseCodeModelNode& Child) const
{
	const int32 Index = Elements.IndexOfByPredicate(
		[&Child](const TSharedRef<FVerseCodeModelValue>& Candidate)
		{
			return &Candidate.Get() == &Child;
		});
	if (Index == INDEX_NONE)
	{
		return TOptional<FVerseCodeModelNodeStep>();
	}

	FVerseCodeModelNodeStep Step;
	Step.Index = Index;
	return Step;
}

bool FVerseCodeModelTupleValue::CanInstantiate() const
{
	return Elements.Num() != 1
		&& Algo::AllOf(Elements, [](const TSharedRef<FVerseCodeModelValue>& Element) { return CanWriteHeldValue(*Element); });
}

static FVerseCodeModelType MakeMapTypeOf(const FVerseCodeModelValue& DefaultEntry)
{
	const TConstArrayView<FVerseCodeModelType> PairTypes = DefaultEntry.GetDeclaredType().GetElementTypes();
	return PairTypes.Num() == 2 ? FVerseCodeModelType::Map(PairTypes[0], PairTypes[1]) : FVerseCodeModelType();
}

FVerseCodeModelMapValue::FVerseCodeModelMapValue(
	FPrivateToken,
	TArray<TSharedRef<FVerseCodeModelTupleValue>> InEntries,
	FVerseCodeModelDefaultValue InDefaultEntry,
	FVerseCodeModelType InDeclaredType)
	: FVerseCodeModelCompositeValue(InDeclaredType.IsValid() ? MoveTemp(InDeclaredType) : MakeMapTypeOf(InDefaultEntry.GetValue()))
	, DefaultEntry(MoveTemp(InDefaultEntry))
	, SourceEntryNum(InEntries.Num())
{
	checkf(DefaultEntry.Holds<FVerseCodeModelTupleValue>() && DefaultEntry.GetValue().GetDeclaredType().GetElementTypes().Num() == 2, TEXT("A map's default entry is a tuple of a key and a value."));

	Entries.Reserve(InEntries.Num());
	for (int32 Index = 0; Index < InEntries.Num(); ++Index)
	{
		const FEntry& Entry = Entries.Add_GetRef({MoveTemp(InEntries[Index]), Index});
		Hold(*Entry.Pair);
	}
}

FVerseCodeModelMapValue::FVerseCodeModelMapValue(FLoadedToken, TArray<FEntry> InEntries, FVerseCodeModelDefaultValue InDefaultEntry, int32 InSourceEntryNum, FVerseCodeModelType InDeclaredType)
	: FVerseCodeModelCompositeValue(MoveTemp(InDeclaredType))
	, Entries(MoveTemp(InEntries))
	, DefaultEntry(MoveTemp(InDefaultEntry))
	, SourceEntryNum(InSourceEntryNum)
{
	for (const FEntry& Entry : Entries)
	{
		Hold(*Entry.Pair);
	}
}

FVerseCodeModelMapValue::~FVerseCodeModelMapValue()
{
	for (const FEntry& Entry : Entries)
	{
		Release(*Entry.Pair);
	}
}

int32 FVerseCodeModelMapValue::GetElementNum() const
{
	return Entries.Num();
}

TWeakPtr<const FVerseCodeModelValue> FVerseCodeModelMapValue::GetElementValue(int32 Index) const
{
	return Entries.IsValidIndex(Index) ? TWeakPtr<const FVerseCodeModelValue>(Entries[Index].Pair) : nullptr;
}

TWeakPtr<FVerseCodeModelValue> FVerseCodeModelMapValue::GetMutableElementValue(int32 Index)
{
	return Entries.IsValidIndex(Index) ? TWeakPtr<FVerseCodeModelValue>(Entries[Index].Pair) : nullptr;
}

FName FVerseCodeModelMapValue::GetElementName(int32 Index) const
{
	return Entries.IsValidIndex(Index) ? FName(*FString::FromInt(Index)) : NAME_None;
}

int32 FVerseCodeModelMapValue::GetElementIndex(FName Name) const
{
	FNameBuilder NameText(Name);

	int32 Index = INDEX_NONE;
	if (!LexTryParseString(Index, *NameText) || !Entries.IsValidIndex(Index))
	{
		return INDEX_NONE;
	}

	TStringBuilder<16> IndexText;
	IndexText << Index;

	return NameText.ToView().Equals(IndexText.ToView()) ? Index : INDEX_NONE;
}

FString FVerseCodeModelMapValue::ToDisplayString() const
{
	TArray<FString> EntryTexts;
	EntryTexts.Reserve(Entries.Num());
	for (const FEntry& Entry : Entries)
	{
		EntryTexts.Add(FString::Printf(TEXT("%s => %s"),
			*Entry.Pair->GetElementValue(0).Pin()->ToDisplayString(),
			*Entry.Pair->GetElementValue(1).Pin()->ToDisplayString()));
	}

	return FString::Printf(TEXT("map{%s}"), *FString::Join(EntryTexts, TEXT(", ")));
}

bool FVerseCodeModelMapValue::Equals(const FVerseCodeModelValue& Other) const
{
	const FVerseCodeModelMapValue* OtherMap = CastNode<FVerseCodeModelMapValue>(&Other);
	if (OtherMap == nullptr || OtherMap->Entries.Num() != Entries.Num())
	{
		return false;
	}

	for (int32 Index = 0; Index < Entries.Num(); ++Index)
	{
		if (!OtherMap->Entries[Index].Pair->Equals(*Entries[Index].Pair))
		{
			return false;
		}
	}

	return true;
}

bool FVerseCodeModelMapValue::IsModified() const
{
	return FVerseCodeModelValue::IsModified() || IsAnyElementModified() || IsRearranged();
}

bool FVerseCodeModelMapValue::IsEdited() const
{
	return FVerseCodeModelValue::IsModified() || IsAnyElementEdited() || IsRearranged();
}

bool FVerseCodeModelMapValue::IsRearranged() const
{
	// Positional, as an array: an added, removed or moved entry leaves some entry away from the place the source gave it.
	if (Entries.Num() != SourceEntryNum)
	{
		return true;
	}

	for (int32 Index = 0; Index < Entries.Num(); ++Index)
	{
		if (Entries[Index].SourceIndex != Index)
		{
			return true;
		}
	}

	return false;
}

TOptional<FVerseCodeModelNodeStep> FVerseCodeModelMapValue::GetStepTo(const FVerseCodeModelNode& Child) const
{
	const int32 Index = Entries.IndexOfByPredicate(
		[&Child](const FEntry& Candidate)
		{
			return &Candidate.Pair.Get() == &Child;
		});
	if (Index == INDEX_NONE)
	{
		return TOptional<FVerseCodeModelNodeStep>();
	}

	FVerseCodeModelNodeStep Step;
	Step.Index = Index;
	return Step;
}

TWeakPtr<const FVerseCodeModelValue> FVerseCodeModelMapValue::GetEntryKey(int32 Index) const
{
	return Entries.IsValidIndex(Index) ? Entries[Index].Pair->GetElementValue(0) : nullptr;
}

TWeakPtr<FVerseCodeModelValue> FVerseCodeModelMapValue::GetMutableEntryKey(int32 Index)
{
	return Entries.IsValidIndex(Index) ? Entries[Index].Pair->GetMutableElementValue(0) : nullptr;
}

TWeakPtr<const FVerseCodeModelValue> FVerseCodeModelMapValue::GetEntryValue(int32 Index) const
{
	return Entries.IsValidIndex(Index) ? Entries[Index].Pair->GetElementValue(1) : nullptr;
}

TWeakPtr<FVerseCodeModelValue> FVerseCodeModelMapValue::GetMutableEntryValue(int32 Index)
{
	return Entries.IsValidIndex(Index) ? Entries[Index].Pair->GetMutableElementValue(1) : nullptr;
}

TVerseCodeModelNodeResult<FVerseCodeModelTupleValue> FVerseCodeModelMapValue::AddEntry()
{
	return InsertEntry(Entries.Num());
}

TVerseCodeModelNodeResult<FVerseCodeModelTupleValue> FVerseCodeModelMapValue::InsertEntry(int32 Index)
{
	if (Index < 0 || Index > Entries.Num())
	{
		return FVerseCodeModelResult::Refused(FText::Format(LOCTEXT("NotAnEntryPosition", "{0} is not an entry position of a map of {1}."), Index, Entries.Num()));
	}

	// As an array refuses an element of a class no archetype can spell: such an entry would be written and rejected by
	// Verse. A reference to nothing yet is accepted, as an array's is, to be picked afterwards.
	const auto IsUninstantiableArchetype = [](const TWeakPtr<const FVerseCodeModelValue>& Default)
	{
		const FVerseCodeModelArchetypeValue* Archetype = CastNode<FVerseCodeModelArchetypeValue>(Default.Pin().Get());
		return Archetype != nullptr && !Archetype->CanInstantiate();
	};
	if (IsUninstantiableArchetype(GetDefaultEntry().GetElementValue(0)) || IsUninstantiableArchetype(GetDefaultEntry().GetElementValue(1)))
	{
		return FVerseCodeModelResult::Refused(LOCTEXT("EntryNotInstantiable", "The key or the value type of the map cannot be instantiated, so no entry of it can be added."));
	}

	const TSharedRef<FVerseCodeModelTupleValue> Added = StaticCastSharedRef<FVerseCodeModelTupleValue>(DefaultEntry.MakeInstance());
	Entries.Insert({Added, INDEX_NONE}, Index);
	Hold(*Added);
	return Added;
}

FVerseCodeModelResult FVerseCodeModelMapValue::RemoveEntryAt(int32 Index)
{
	if (!Entries.IsValidIndex(Index))
	{
		return FVerseCodeModelResult::Refused(FText::Format(LOCTEXT("NoEntryAt", "The map has no entry {0}."), Index));
	}

	Release(*Entries[Index].Pair);
	Entries.RemoveAt(Index);
	return FVerseCodeModelResult::Ok();
}

FVerseCodeModelResult FVerseCodeModelMapValue::MoveEntry(int32 FromIndex, int32 ToIndex)
{
	if (!Entries.IsValidIndex(FromIndex) || !Entries.IsValidIndex(ToIndex))
	{
		return FVerseCodeModelResult::Refused(FText::Format(LOCTEXT("NoEntryToMove", "The map of {0} has no entry {1} to move to {2}."), Entries.Num(), FromIndex, ToIndex));
	}

	if (FromIndex != ToIndex)
	{
		const FEntry Moved = Entries[FromIndex];
		Entries.RemoveAt(FromIndex);
		Entries.Insert(Moved, ToIndex);
	}

	return FVerseCodeModelResult::Ok();
}

const FVerseCodeModelTupleValue& FVerseCodeModelMapValue::GetDefaultEntry() const
{
	return static_cast<const FVerseCodeModelTupleValue&>(DefaultEntry.GetValue());
}

bool FVerseCodeModelMapValue::CanInstantiate() const
{
	return Algo::AllOf(Entries, [](const FEntry& Entry) { return CanWriteHeldValue(*Entry.Pair); });
}

FVerseCodeModelDefaultValue::FVerseCodeModelDefaultValue(TSharedRef<const FVerseCodeModelValue> InValue)
	: Value(MoveTemp(InValue))
{
}

const FVerseCodeModelValue& FVerseCodeModelDefaultValue::GetValue() const
{
	return Value.Get();
}

TSharedRef<FVerseCodeModelValue> FVerseCodeModelDefaultValue::MakeInstance() const
{
	return MakeCopy(Value.Get());
}

TSharedRef<FVerseCodeModelValue> FVerseCodeModelDefaultValue::MakeCopy(const FVerseCodeModelValue& Prototype, bool bUnedited)
{
	// Every kind is copied below, so a new one has to be given a branch rather than falling through to
	// an unsupported value at runtime.
	static_assert(VerseCodeModelValueKindNum == 17, "A value kind was added or removed: give MakeCopy a branch for it, then update this count.");

	if (bUnedited && Prototype.Original.IsValid())
	{
		return MakeCopy(*Prototype.Original);
	}

	if (const FVerseCodeModelLogicValue* Logic = CastNode<FVerseCodeModelLogicValue>(&Prototype))
	{
		return FVerseCodeModelValue::Make<FVerseCodeModelLogicValue>(Logic->GetValue(), Prototype.DeclaredType);
	}

	if (const FVerseCodeModelIntValue* Int = CastNode<FVerseCodeModelIntValue>(&Prototype))
	{
		return FVerseCodeModelValue::Make<FVerseCodeModelIntValue>(Int->GetValue(), Prototype.DeclaredType);
	}

	if (const FVerseCodeModelFloatValue* Float = CastNode<FVerseCodeModelFloatValue>(&Prototype))
	{
		return FVerseCodeModelValue::Make<FVerseCodeModelFloatValue>(Float->GetValue(), Prototype.DeclaredType);
	}

	if (const FVerseCodeModelRationalValue* Rational = CastNode<FVerseCodeModelRationalValue>(&Prototype))
	{
		return FVerseCodeModelValue::Make<FVerseCodeModelRationalValue>(Rational->GetValue(), Prototype.DeclaredType);
	}

	if (const FVerseCodeModelStringValue* String = CastNode<FVerseCodeModelStringValue>(&Prototype))
	{
		return FVerseCodeModelValue::Make<FVerseCodeModelStringValue>(String->GetValue(), Prototype.DeclaredType);
	}

	if (const FVerseCodeModelChar8Value* Char8 = CastNode<FVerseCodeModelChar8Value>(&Prototype))
	{
		return FVerseCodeModelValue::Make<FVerseCodeModelChar8Value>(Char8->GetValue(), Prototype.DeclaredType);
	}

	if (const FVerseCodeModelChar32Value* Char32 = CastNode<FVerseCodeModelChar32Value>(&Prototype))
	{
		return FVerseCodeModelValue::Make<FVerseCodeModelChar32Value>(Char32->GetValue(), Prototype.DeclaredType);
	}

	if (const FVerseCodeModelArchetypeValue* Archetype = CastNode<FVerseCodeModelArchetypeValue>(&Prototype))
	{
		TArray<TPair<FName, TSharedRef<FVerseCodeModelValue>>> Members;
		Members.Reserve(Archetype->Children.Num());
		for (const FVerseCodeModelArchetypeValue::FChild& Child : Archetype->Children)
		{
			Members.Emplace(Child.Name, MakeCopy(*Child.Value, bUnedited));
		}

		// Carried across: a copy of a value already proven instantiable is just as writable, and losing
		// the flag would refuse every array element cloned from a prototype.
		const TSharedRef<FVerseCodeModelArchetypeValue> Copy = FVerseCodeModelValue::Make<FVerseCodeModelArchetypeValue>(
			Archetype->GetTypeVersePath(), TArray<FVerseCodeModelType>(Archetype->InstantiatedType.GetTypeArguments()),
			MoveTemp(Members), Prototype.DeclaredType, Archetype->bCanInstantiate);

		// What the text writes goes with the copy: spelled anew elsewhere, it writes the same members.
		for (int32 Index = 0; Index < Copy->Children.Num(); ++Index)
		{
			Copy->Children[Index].bRequired = Archetype->Children[Index].bRequired;
			Copy->Children[Index].bInSource = Archetype->Children[Index].bInSource;
			Copy->Children[Index].bLeftOut = !bUnedited && Archetype->Children[Index].bLeftOut;
			Copy->Children[Index].Omitted = Archetype->Children[Index].Omitted;
		}

		return Copy;
	}

	if (const FVerseCodeModelArrayValue* Array = CastNode<FVerseCodeModelArrayValue>(&Prototype))
	{
		TArray<TSharedRef<FVerseCodeModelValue>> Elements;
		Elements.Reserve(Array->Elements.Num());
		for (const FVerseCodeModelArrayValue::FElement& Element : Array->Elements)
		{
			Elements.Add(MakeCopy(*Element.Value, bUnedited));
		}

		return FVerseCodeModelValue::Make<FVerseCodeModelArrayValue>(
			MoveTemp(Elements),
			FVerseCodeModelDefaultValue(Array->DefaultElement.MakeInstance()),
			Prototype.DeclaredType);
	}

	if (const FVerseCodeModelOptionValue* Option = CastNode<FVerseCodeModelOptionValue>(&Prototype))
	{
		return FVerseCodeModelValue::Make<FVerseCodeModelOptionValue>(
			Option->Held.IsValid() ? MakeCopy(*Option->Held, bUnedited).ToSharedPtr() : TSharedPtr<FVerseCodeModelValue>(),
			FVerseCodeModelDefaultValue(Option->DefaultValue.MakeInstance()),
			Prototype.DeclaredType);
	}

	if (const FVerseCodeModelMapValue* Map = CastNode<FVerseCodeModelMapValue>(&Prototype))
	{
		TArray<TSharedRef<FVerseCodeModelTupleValue>> Entries;
		Entries.Reserve(Map->Entries.Num());
		for (const FVerseCodeModelMapValue::FEntry& Entry : Map->Entries)
		{
			Entries.Add(StaticCastSharedRef<FVerseCodeModelTupleValue>(MakeCopy(*Entry.Pair, bUnedited)));
		}

		return FVerseCodeModelValue::Make<FVerseCodeModelMapValue>(
			MoveTemp(Entries),
			FVerseCodeModelDefaultValue(Map->DefaultEntry.MakeInstance()),
			Prototype.DeclaredType);
	}

	if (const FVerseCodeModelTupleValue* Tuple = CastNode<FVerseCodeModelTupleValue>(&Prototype))
	{
		TArray<TSharedRef<FVerseCodeModelValue>> Elements;
		Elements.Reserve(Tuple->Elements.Num());
		for (const TSharedRef<FVerseCodeModelValue>& Element : Tuple->Elements)
		{
			Elements.Add(MakeCopy(*Element, bUnedited));
		}

		return FVerseCodeModelValue::Make<FVerseCodeModelTupleValue>(MoveTemp(Elements), Prototype.DeclaredType);
	}

	if (const FVerseCodeModelAssetValue* Asset = CastNode<FVerseCodeModelAssetValue>(&Prototype))
	{
		return FVerseCodeModelValue::Make<FVerseCodeModelAssetValue>(Asset->GetTypeVersePath(), Asset->GetObjectPath(), Prototype.DeclaredType);
	}

	if (const FVerseCodeModelReferenceValue* Reference = CastNode<FVerseCodeModelReferenceValue>(&Prototype))
	{
		return FVerseCodeModelValue::Make<FVerseCodeModelReferenceValue>(Reference->GetReferencedVersePath(), Prototype.DeclaredType);
	}

	// The clone writes back what the expression does now: the source's spelling while unmodified.
	if (const FVerseCodeModelExpressionValue* ExpressionValue = CastNode<FVerseCodeModelExpressionValue>(&Prototype))
	{
		return FVerseCodeModelValue::Make<FVerseCodeModelExpressionValue>(ExpressionValue->GetExpression().Pin()->Clone(), Prototype.DeclaredType);
	}

	if (const FVerseCodeModelUnknownDefaultValue* UnknownDefault = CastNode<FVerseCodeModelUnknownDefaultValue>(&Prototype))
	{
		return FVerseCodeModelValue::Make<FVerseCodeModelUnknownDefaultValue>(
			FVerseCodeModelDefaultValue(UnknownDefault->TypeDefault.MakeInstance()), Prototype.DeclaredType);
	}

	if (const FVerseCodeModelUnsupportedValue* Unsupported = CastNode<FVerseCodeModelUnsupportedValue>(&Prototype))
	{
		return FVerseCodeModelValue::Make<FVerseCodeModelUnsupportedValue>(
			Unsupported->GetAstNodeName(), Prototype.DeclaredType);
	}

	return FVerseCodeModelValue::Make<FVerseCodeModelUnsupportedValue>(TEXT("unknown value"), Prototype.DeclaredType);
}

FVerseCodeModelReferenceValue::FVerseCodeModelReferenceValue(FPrivateToken, UE::Core::FVersePath InReferencedVersePath, FVerseCodeModelType InDeclaredType)
	: FVerseCodeModelValue(MoveTemp(InDeclaredType))
	, ReferencedVersePath(MoveTemp(InReferencedVersePath))
{
}

const UE::Core::FVersePath& FVerseCodeModelReferenceValue::GetReferencedVersePath() const
{
	return ReferencedVersePath;
}

FVerseCodeModelResult FVerseCodeModelReferenceValue::SetReferencedVersePath(UE::Core::FVersePath InReferencedVersePath)
{
	if (ReferencedVersePath == InReferencedVersePath)
	{
		return FVerseCodeModelResult::Ok();
	}

	UE::Core::FVersePath Previous = ReferencedVersePath;
	return Edit(
		[this, &InReferencedVersePath] { ReferencedVersePath = MoveTemp(InReferencedVersePath); },
		[this, &Previous] { ReferencedVersePath = MoveTemp(Previous); });
}

FString FVerseCodeModelReferenceValue::ToDisplayString() const
{
	return GetVersePathLeaf(ReferencedVersePath);
}

bool FVerseCodeModelReferenceValue::Equals(const FVerseCodeModelValue& Other) const
{
	const FVerseCodeModelReferenceValue* OtherReference = CastNode<FVerseCodeModelReferenceValue>(&Other);
	return OtherReference != nullptr && OtherReference->ReferencedVersePath == ReferencedVersePath;
}

FVerseCodeModelAssetValue::FVerseCodeModelAssetValue(FPrivateToken, UE::Core::FVersePath InTypeVersePath, FString InObjectPath, FVerseCodeModelType InDeclaredType)
	: FVerseCodeModelValue(InDeclaredType.IsValid() ? MoveTemp(InDeclaredType) : FVerseCodeModelType::Named(InTypeVersePath))
	, TypeVersePath(MoveTemp(InTypeVersePath))
	, ObjectPath(MoveTemp(InObjectPath))
{
}

const UE::Core::FVersePath& FVerseCodeModelAssetValue::GetTypeVersePath() const
{
	return TypeVersePath;
}

const FString& FVerseCodeModelAssetValue::GetObjectPath() const
{
	return ObjectPath;
}

FVerseCodeModelResult FVerseCodeModelAssetValue::SetObjectPath(FString InObjectPath)
{
	if (ObjectPath == InObjectPath)
	{
		return FVerseCodeModelResult::Ok();
	}

	FString Previous = ObjectPath;
	return Edit(
		[this, &InObjectPath] { ObjectPath = MoveTemp(InObjectPath); },
		[this, &Previous] { ObjectPath = MoveTemp(Previous); });
}

FString FVerseCodeModelAssetValue::ToDisplayString() const
{
	return FString::Printf(TEXT("MakeAsset(%s, \"%s\")"), *GetVersePathLeaf(TypeVersePath), *ObjectPath);
}

bool FVerseCodeModelAssetValue::Equals(const FVerseCodeModelValue& Other) const
{
	const FVerseCodeModelAssetValue* OtherAsset = CastNode<FVerseCodeModelAssetValue>(&Other);
	return OtherAsset != nullptr && OtherAsset->TypeVersePath == TypeVersePath && OtherAsset->ObjectPath == ObjectPath;
}

FVerseCodeModelExpressionValue::FVerseCodeModelExpressionValue(FPrivateToken, TSharedRef<FVerseCodeModelExpr> InExpression, FVerseCodeModelType InDeclaredType)
	: FVerseCodeModelValue(MoveTemp(InDeclaredType))
	, Expression(MoveTemp(InExpression))
{
	ensureMsgf(Expression->GetParentNode() == nullptr, TEXT("An expression value takes a tree of its own."));
	SetParentNode(*Expression, this);
}

FVerseCodeModelExpressionValue::~FVerseCodeModelExpressionValue()
{
	SetParentNode(*Expression, nullptr);
}

TWeakPtr<const FVerseCodeModelExpr> FVerseCodeModelExpressionValue::GetExpression() const
{
	return Expression;
}

TWeakPtr<FVerseCodeModelExpr> FVerseCodeModelExpressionValue::GetMutableExpression()
{
	return Expression;
}

FVerseCodeModelResult FVerseCodeModelExpressionValue::CheckInitializerText(const FString& Text)
{
	if (Text.TrimStartAndEnd().IsEmpty())
	{
		return FVerseCodeModelResult::Refused(LOCTEXT("InitializerEmpty", "An initializer cannot be empty."));
	}

	TArray<TSharedRef<FVerseCodeModelExpr>> Statements;
	if (!FVerseCodeModelExpr::ParseStatementsText(Text, Statements))
	{
		return FVerseCodeModelResult::Refused(FText::Format(LOCTEXT("InitializerNotParsed", "'{0}' is not Verse the parser reads."), FText::FromString(Text)));
	}

	if (Statements.Num() != 1)
	{
		return FVerseCodeModelResult::Refused(FText::Format(LOCTEXT("InitializerNotOne", "'{0}' spells {1} statements, where an initializer is one expression."), FText::FromString(Text), Statements.Num()));
	}

	const EVerseCodeModelNodeKind Kind = Statements[0]->GetNodeKind();
	if (Kind == EVerseCodeModelNodeKind::Definition
		|| Kind == EVerseCodeModelNodeKind::Assignment
		|| Kind == EVerseCodeModelNodeKind::Return
		|| Kind == EVerseCodeModelNodeKind::Loop
		|| Kind == EVerseCodeModelNodeKind::Block)
	{
		return FVerseCodeModelResult::Refused(FText::Format(LOCTEXT("InitializerNotExpression", "'{0}' is a statement ({1}), where an initializer is an expression."), FText::FromString(Text), FText::FromString(LexToString(Kind))));
	}

	return FVerseCodeModelResult::Ok();
}

FVerseCodeModelResult FVerseCodeModelExpressionValue::CanSetExpression(const FVerseCodeModelExpr& InExpression) const
{
	if (InExpression.GetParentNode() != nullptr)
	{
		return FVerseCodeModelResult::Refused(LOCTEXT("ExpressionHeld", "The expression is held by another node: take a Clone of it."));
	}

	return CheckInitializerText(InExpression.ToVerseText());
}

FVerseCodeModelResult FVerseCodeModelExpressionValue::SetExpression(TSharedRef<FVerseCodeModelExpr> InExpression)
{
	if (&InExpression.Get() == &Expression.Get())
	{
		return FVerseCodeModelResult::Ok();
	}

	const FVerseCodeModelResult Check = CanSetExpression(*InExpression);
	if (!Check.bOk)
	{
		return Check;
	}

	TSharedRef<FVerseCodeModelExpr> Previous = Expression;
	return Edit(
		[this, &InExpression] { SetParentNode(*Expression, nullptr); Expression = InExpression; SetParentNode(*Expression, this); },
		[this, &Previous] { SetParentNode(*Expression, nullptr); Expression = Previous; SetParentNode(*Expression, this); });
}

bool FVerseCodeModelExpressionValue::HandleExpressionEdited() const
{
	const FVerseCodeModelResult Check = CheckInitializerText(Expression->ToVerseText());
	if (!Check.bOk)
	{
		UE_LOGF(LogVerseCodeModel, Log, "The edit leaves no initializer: %ls", *Check.Reason.ToString());
		return false;
	}

	return true;
}

UE::Core::FVersePath FVerseCodeModelExpressionValue::GetNamedDefinitionVersePath() const
{
	const FVerseCodeModelIdentifierExpr* Identifier = CastNode<FVerseCodeModelIdentifierExpr>(&Expression.Get());
	return Identifier != nullptr && Identifier->GetReferentKind() == EVerseCodeModelReferentKind::Data
		? Identifier->GetReferentVersePath()
		: UE::Core::FVersePath();
}

FVerseCodeModelResult FVerseCodeModelExpressionValue::CanNameDefinition(const UE::Core::FVersePath& DefinitionVersePath) const
{
	return UE::VerseCodeModel::Private::CanNameDefinitionFrom(*this, GetDeclaredType(), DefinitionVersePath);
}

FVerseCodeModelResult FVerseCodeModelExpressionValue::NameDefinition(const UE::Core::FVersePath& DefinitionVersePath)
{
	const FVerseCodeModelResult Check = CanNameDefinition(DefinitionVersePath);
	if (!Check.bOk)
	{
		return Check;
	}

	FVerseCodeModelResult Result = FVerseCodeModelResult::Ok();
	const TSharedPtr<FVerseCodeModelExpr> Name = UE::VerseCodeModel::Private::MakeDefinitionNameExpr(*this, DefinitionVersePath, Result);
	if (!Name.IsValid())
	{
		return Result;
	}

	return SetExpression(Name.ToSharedRef());
}

FString FVerseCodeModelExpressionValue::ToDisplayString() const
{
	return Expression->ToVerseText();
}

TOptional<FString> FVerseCodeModelExpressionValue::ToVerseText() const
{
	return Expression->ToVerseText();
}

bool FVerseCodeModelExpressionValue::Equals(const FVerseCodeModelValue& Other) const
{
	const FVerseCodeModelExpressionValue* OtherExpression = CastNode<FVerseCodeModelExpressionValue>(&Other);
	if (OtherExpression == nullptr || !OtherExpression->Expression->ToVerseText().Equals(Expression->ToVerseText(), ESearchCase::CaseSensitive))
	{
		return false;
	}

	// Trap: one spelling can name two constants, a default spelled in its class's module and a same-named constant of
	// the module that writes the archetype. Asked only when both say what they name: an expression read with no
	// referent is compared by its text alone, or it would differ from the name of the very constant it spells.
	const UE::Core::FVersePath NamedVersePath = GetNamedDefinitionVersePath();
	const UE::Core::FVersePath OtherNamedVersePath = OtherExpression->GetNamedDefinitionVersePath();
	return !NamedVersePath.IsValid() || !OtherNamedVersePath.IsValid() || NamedVersePath == OtherNamedVersePath;
}

bool FVerseCodeModelExpressionValue::IsModified() const
{
	return FVerseCodeModelValue::IsModified() || Expression->IsModified();
}

void FVerseCodeModelExpressionValue::GetChildNodes(TArray<const FVerseCodeModelNode*>& OutChildren) const
{
	OutChildren.Add(&Expression.Get());
}

TOptional<FVerseCodeModelNodeStep> FVerseCodeModelExpressionValue::GetStepTo(const FVerseCodeModelNode& Child) const
{
	if (&Child != &Expression.Get())
	{
		return TOptional<FVerseCodeModelNodeStep>();
	}

	FVerseCodeModelNodeStep Step;
	Step.Slot = UE::VerseCodeModel::Slots::Value;
	Step.bImplied = true;
	return Step;
}

FVerseCodeModelUnsupportedValue::FVerseCodeModelUnsupportedValue(FPrivateToken, FString InAstNodeName, FVerseCodeModelType InDeclaredType)
	: FVerseCodeModelValue(MoveTemp(InDeclaredType))
	, AstNodeName(MoveTemp(InAstNodeName))
{
}

FString FVerseCodeModelUnsupportedValue::ToDisplayString() const
{
	return FString::Printf(TEXT("<not shown: %s>"), *AstNodeName);
}

bool FVerseCodeModelUnsupportedValue::Equals(const FVerseCodeModelValue& Other) const
{
	const FVerseCodeModelUnsupportedValue* OtherUnsupported = CastNode<FVerseCodeModelUnsupportedValue>(&Other);
	return OtherUnsupported != nullptr && OtherUnsupported->AstNodeName == AstNodeName;
}

FVerseCodeModelUnknownDefaultValue::FVerseCodeModelUnknownDefaultValue(FPrivateToken, FVerseCodeModelDefaultValue InTypeDefault, FVerseCodeModelType InDeclaredType)
	: FVerseCodeModelValue(MoveTemp(InDeclaredType))
	, TypeDefault(MoveTemp(InTypeDefault))
{
}

FString FVerseCodeModelUnknownDefaultValue::ToDisplayString() const
{
	return TEXT("<default>");
}

bool FVerseCodeModelUnknownDefaultValue::Equals(const FVerseCodeModelValue& Other) const
{
	return Other.IsA<FVerseCodeModelUnknownDefaultValue>();
}

#undef LOCTEXT_NAMESPACE
