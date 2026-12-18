// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Shapes/VerseCodeModelShapes.h"

#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "Internationalization/Internationalization.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "Serialization/JsonWriter.h"

#define LOCTEXT_NAMESPACE "VerseCodeModelShapes"

namespace UE::VerseCodeModel::ShapesPrivate
{

static const TCHAR* ConstraintKeys[] = {TEXT("refers_to"), TEXT("subtype_of"), TEXT("spells"), TEXT("same"), TEXT("native")};

static TOptional<EVerseCodeModelNodeKind> ParseKind(const FString& Text)
{
	for (int32 Index = 0; Index < static_cast<int32>(EVerseCodeModelNodeKind::Count); ++Index)
	{
		const EVerseCodeModelNodeKind Kind = static_cast<EVerseCodeModelNodeKind>(Index);
		if (Text.Equals(LexToString(Kind), ESearchCase::IgnoreCase))
		{
			return Kind;
		}
	}
	return TOptional<EVerseCodeModelNodeKind>();
}

static const TCHAR* LexFallback(EVerseShapeFallback Fallback)
{
	switch (Fallback)
	{
	case EVerseShapeFallback::Accept:
		return TEXT("accept");
	case EVerseShapeFallback::Reject:
		return TEXT("reject");
	default:
		return TEXT("name");
	}
}

/** Strings from a JSON value that is a string or an array of strings. */
static bool ReadStrings(const TSharedPtr<FJsonValue>& Value, TArray<FString>& Out)
{
	if (!Value.IsValid())
	{
		return true;
	}
	FString Single;
	if (Value->TryGetString(Single))
	{
		Out.Add(Single);
		return true;
	}
	const TArray<TSharedPtr<FJsonValue>>* Array = nullptr;
	if (!Value->TryGetArray(Array))
	{
		return false;
	}
	for (const TSharedPtr<FJsonValue>& Item : *Array)
	{
		if (!Item.IsValid() || !Item->TryGetString(Single))
		{
			return false;
		}
		Out.Add(Single);
	}
	return true;
}

static bool ReadConstraint(const FJsonObject& Object, FVerseShapeConstraint& Out, FText& OutError)
{
	int32 Found = 0;
	for (int32 Index = 0; Index < UE_ARRAY_COUNT(ConstraintKeys); ++Index)
	{
		FString Argument;
		if (Object.TryGetStringField(ConstraintKeys[Index], Argument))
		{
			Out.Kind = static_cast<EVerseShapeConstraintKind>(Index);
			Out.Argument = Argument;
			++Found;
		}
	}
	if (Found != 1)
	{
		OutError = LOCTEXT("ConstraintOneKey", "A constraint has exactly one of refers_to, subtype_of, spells, same, native.");
		return false;
	}

	FString Fallback;
	if (Object.TryGetStringField(TEXT("fallback"), Fallback))
	{
		if (Fallback == TEXT("accept"))
		{
			Out.Fallback = EVerseShapeFallback::Accept;
		}
		else if (Fallback == TEXT("reject"))
		{
			Out.Fallback = EVerseShapeFallback::Reject;
		}
		else if (Fallback == TEXT("name"))
		{
			Out.Fallback = EVerseShapeFallback::ByName;
		}
		else
		{
			OutError = FText::Format(LOCTEXT("BadFallback", "Fallback '{0}' is not name, accept or reject."), FText::FromString(Fallback));
			return false;
		}
	}
	return true;
}

static bool ReadHole(const FJsonObject& Object, FVerseShapeHole& Hole, FText& OutError)
{
	TArray<FString> Kinds;
	if (!ReadStrings(Object.TryGetField(TEXT("kind")), Kinds))
	{
		OutError = FText::Format(LOCTEXT("BadKindList", "The kind of ${0} is a kind name or a list of them."), FText::FromName(Hole.Name));
		return false;
	}
	for (const FString& KindText : Kinds)
	{
		const TOptional<EVerseCodeModelNodeKind> Kind = ParseKind(KindText);
		if (!Kind.IsSet() || !IsExprKind(*Kind))
		{
			OutError = FText::Format(LOCTEXT("BadKind", "'{0}' is not an expression kind (Identifier, Invocation, Block, If, ...)."), FText::FromString(KindText));
			return false;
		}
		// A cast reads as a call, so a hole asked to take one takes the call.
		Hole.Kinds.AddUnique(*Kind == EVerseCodeModelNodeKind::Cast ? EVerseCodeModelNodeKind::Invocation : *Kind);
	}

	FString Native;
	if (Object.TryGetStringField(TEXT("native"), Native))
	{
		FVerseShapeConstraint& Constraint = Hole.Constraints.AddDefaulted_GetRef();
		Constraint.Kind = EVerseShapeConstraintKind::Native;
		Constraint.Argument = Native;
		if (Hole.Choices.IsNone())
		{
			Hole.Choices = FName(Native);
		}
	}

	TArray<TSharedPtr<FJsonValue>> ConstraintValues;
	const TSharedPtr<FJsonObject>* Single = nullptr;
	if (Object.TryGetObjectField(TEXT("constraint"), Single))
	{
		ConstraintValues.Add(MakeShared<FJsonValueObject>(*Single));
	}
	const TArray<TSharedPtr<FJsonValue>>* List = nullptr;
	if (Object.TryGetArrayField(TEXT("constraints"), List))
	{
		ConstraintValues.Append(*List);
	}
	for (const TSharedPtr<FJsonValue>& Value : ConstraintValues)
	{
		const TSharedPtr<FJsonObject>* ConstraintObject = nullptr;
		if (!Value.IsValid() || !Value->TryGetObject(ConstraintObject) || !ReadConstraint(**ConstraintObject, Hole.Constraints.AddDefaulted_GetRef(), OutError))
		{
			if (OutError.IsEmpty())
			{
				OutError = LOCTEXT("ConstraintNotObject", "A constraint is an object.");
			}
			return false;
		}
	}

	FString Choices;
	if (Object.TryGetStringField(TEXT("choices"), Choices))
	{
		Hole.Choices = FName(Choices);
	}
	return true;
}

static TSharedRef<FJsonObject> WriteHole(const FVerseShapeHole& Hole)
{
	TSharedRef<FJsonObject> Object = MakeShared<FJsonObject>();
	if (!Hole.Kinds.IsEmpty())
	{
		TArray<TSharedPtr<FJsonValue>> Kinds;
		for (const EVerseCodeModelNodeKind Kind : Hole.Kinds)
		{
			Kinds.Add(MakeShared<FJsonValueString>(LexToString(Kind)));
		}
		Object->SetArrayField(TEXT("kind"), Kinds);
	}

	TArray<TSharedPtr<FJsonValue>> Constraints;
	for (const FVerseShapeConstraint& Constraint : Hole.Constraints)
	{
		TSharedRef<FJsonObject> ConstraintObject = MakeShared<FJsonObject>();
		ConstraintObject->SetStringField(ConstraintKeys[static_cast<int32>(Constraint.Kind)], Constraint.Argument);
		ConstraintObject->SetStringField(TEXT("fallback"), LexFallback(Constraint.Fallback));
		Constraints.Add(MakeShared<FJsonValueObject>(ConstraintObject));
	}
	if (!Constraints.IsEmpty())
	{
		Object->SetArrayField(TEXT("constraints"), Constraints);
	}
	if (!Hole.Choices.IsNone())
	{
		Object->SetStringField(TEXT("choices"), Hole.Choices.ToString());
	}
	return Object;
}

static bool CheckHoleNamed(const FVerseShape& Shape, const FString& Name, const TCHAR* Where, FText& OutError)
{
	if (Shape.FindHole(FName(Name)) == nullptr)
	{
		OutError = FText::Format(LOCTEXT("UnknownHole", "\"{0}\" names ${1}, which no pattern of '{2}' has."), FText::FromString(Where), FText::FromString(Name), FText::FromName(Shape.Name));
		return false;
	}
	return true;
}

static bool ReadPatterns(const FJsonObject& Object, FVerseShape& Shape, FText& OutError)
{
	TArray<FString> Patterns;
	FString First;
	if (Object.TryGetStringField(TEXT("pattern"), First))
	{
		Patterns.Add(First);
	}
	if (!ReadStrings(Object.TryGetField(TEXT("alternatives")), Patterns) || Patterns.IsEmpty())
	{
		OutError = LOCTEXT("NoPattern", "A shape needs a \"pattern\" or \"alternatives\" (a list of pattern strings).");
		return false;
	}
	for (const FString& Pattern : Patterns)
	{
		FVerseShapePattern& Compiled = Shape.Alternatives.AddDefaulted_GetRef();
		const bool bCompiled = FVerseShapes::IsMemberShape(Shape)
			? FVerseShapes::CompileMemberPattern(Pattern, Compiled, Shape.Holes, OutError)
			: FVerseShapes::CompilePattern(Pattern, Compiled, Shape.Holes, OutError);
		if (!bCompiled)
		{
			return false;
		}
	}
	return true;
}

static bool ReadHoles(const FJsonObject& Object, FVerseShape& Shape, FText& OutError)
{
	const TSharedPtr<FJsonObject>* Holes = nullptr;
	if (!Object.TryGetObjectField(TEXT("holes"), Holes))
	{
		return true;
	}
	for (const auto& Entry : (*Holes)->Values)
	{
		const FString HoleName(*Entry.Key);
		const TSharedPtr<FJsonObject>* HoleObject = nullptr;
		if (!CheckHoleNamed(Shape, HoleName, TEXT("holes"), OutError))
		{
			return false;
		}
		if (!Entry.Value.IsValid() || !Entry.Value->TryGetObject(HoleObject))
		{
			OutError = FText::Format(LOCTEXT("HoleNotObject", "\"holes\".{0} is an object."), FText::FromString(HoleName));
			return false;
		}
		FVerseShapeHole* Hole = Shape.Holes.FindByPredicate([&HoleName](const FVerseShapeHole& Candidate) { return Candidate.Name == FName(HoleName); });
		if (!ReadHole(**HoleObject, *Hole, OutError))
		{
			return false;
		}
	}
	return true;
}

static bool ReadDefaultsKeyHooks(const FJsonObject& Object, FVerseShape& Shape, FText& OutError)
{
	const TSharedPtr<FJsonObject>* Defaults = nullptr;
	if (Object.TryGetObjectField(TEXT("defaults"), Defaults))
	{
		for (const auto& Entry : (*Defaults)->Values)
		{
			const FString HoleName(*Entry.Key);
			FString Text;
			if (!CheckHoleNamed(Shape, HoleName, TEXT("defaults"), OutError))
			{
				return false;
			}
			if (!Entry.Value.IsValid() || !Entry.Value->TryGetString(Text))
			{
				OutError = FText::Format(LOCTEXT("DefaultNotString", "\"defaults\".{0} is a string."), FText::FromString(HoleName));
				return false;
			}
			Shape.Defaults.Add(FName(HoleName), Text);
		}
	}

	TArray<FString> Key;
	TArray<FString> Hooks;
	if (!ReadStrings(Object.TryGetField(TEXT("key")), Key) || !ReadStrings(Object.TryGetField(TEXT("hooks")), Hooks))
	{
		OutError = LOCTEXT("KeyHooksNotStrings", "\"key\" and \"hooks\" are lists of strings.");
		return false;
	}
	for (const FString& Hole : Key)
	{
		if (!CheckHoleNamed(Shape, Hole, TEXT("key"), OutError))
		{
			return false;
		}
		Shape.Key.Add(FName(Hole));
	}
	for (const FString& Hook : Hooks)
	{
		Shape.Hooks.Add(FName(Hook));
	}
	return true;
}

} // namespace UE::VerseCodeModel::ShapesPrivate

bool FVerseShapes::FromJson(const FString& Json, FVerseShape& OutShape, FText& OutError)
{
	using namespace UE::VerseCodeModel::ShapesPrivate;

	OutShape = FVerseShape();
	TSharedPtr<FJsonObject> Object;
	if (!FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Json), Object) || !Object.IsValid())
	{
		OutError = LOCTEXT("NotJson", "The shape is not a JSON object.");
		return false;
	}

	FString Name;
	Object->TryGetStringField(TEXT("shape"), Name);
	Object->TryGetStringField(TEXT("within"), OutShape.Within);
	OutShape.Name = FName(Name);
	if (Name.IsEmpty() || OutShape.Within.IsEmpty())
	{
		OutError = LOCTEXT("ShapeNeedsNameAndWithinJson", "A shape needs \"shape\" (its name) and \"within\" (the block it reads).");
		return false;
	}

	FString Insert;
	if (Object->TryGetStringField(TEXT("insert"), Insert) && !Insert.IsEmpty())
	{
		OutShape.Insert = FName(Insert);
	}

	return ReadPatterns(*Object, OutShape, OutError)
		&& ReadHoles(*Object, OutShape, OutError)
		&& ReadDefaultsKeyHooks(*Object, OutShape, OutError)
		&& Validate(OutShape, OutError);
}

FString FVerseShapes::ToJson(const FVerseShape& Shape)
{
	using namespace UE::VerseCodeModel::ShapesPrivate;

	TSharedRef<FJsonObject> Object = MakeShared<FJsonObject>();
	Object->SetStringField(TEXT("shape"), Shape.Name.ToString());
	Object->SetStringField(TEXT("within"), Shape.Within);
	Object->SetStringField(TEXT("insert"), Shape.Insert.ToString());
	if (!Shape.Alternatives.IsEmpty())
	{
		Object->SetStringField(TEXT("pattern"), Shape.Alternatives[0].Text);
	}
	if (Shape.Alternatives.Num() > 1)
	{
		TArray<TSharedPtr<FJsonValue>> Alternatives;
		for (int32 Index = 1; Index < Shape.Alternatives.Num(); ++Index)
		{
			Alternatives.Add(MakeShared<FJsonValueString>(Shape.Alternatives[Index].Text));
		}
		Object->SetArrayField(TEXT("alternatives"), Alternatives);
	}

	TSharedRef<FJsonObject> Holes = MakeShared<FJsonObject>();
	for (const FVerseShapeHole& Hole : Shape.Holes)
	{
		const TSharedRef<FJsonObject> HoleObject = WriteHole(Hole);
		if (HoleObject->Values.Num() > 0)
		{
			Holes->SetObjectField(Hole.Name.ToString(), HoleObject);
		}
	}
	Object->SetObjectField(TEXT("holes"), Holes);

	TSharedRef<FJsonObject> Defaults = MakeShared<FJsonObject>();
	for (const TPair<FName, FString>& Default : Shape.Defaults)
	{
		Defaults->SetStringField(Default.Key.ToString(), Default.Value);
	}
	Object->SetObjectField(TEXT("defaults"), Defaults);

	TArray<TSharedPtr<FJsonValue>> Key;
	for (const FName Hole : Shape.Key)
	{
		Key.Add(MakeShared<FJsonValueString>(Hole.ToString()));
	}
	Object->SetArrayField(TEXT("key"), Key);

	TArray<TSharedPtr<FJsonValue>> Hooks;
	for (const FName Hook : Shape.Hooks)
	{
		Hooks.Add(MakeShared<FJsonValueString>(Hook.ToString()));
	}
	Object->SetArrayField(TEXT("hooks"), Hooks);

	FString Json;
	FJsonSerializer::Serialize(Object, TJsonWriterFactory<>::Create(&Json));
	return Json;
}

#undef LOCTEXT_NAMESPACE
