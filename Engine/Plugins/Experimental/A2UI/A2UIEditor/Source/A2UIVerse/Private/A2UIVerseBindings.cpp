// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "A2UIVerseBindings.h"

#include "A2UIVerseLayout.h"
#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "Internationalization/Text.h"
#include "Nodes/VerseCodeModelClass.h"
#include "Shapes/VerseCodeModelShape.h"
#include "Shapes/VerseCodeModelShapes.h"
#include "Types/VerseCodeModelPath.h"
#include "VerseCodeModel.h"
#include "VerseCodeModelTransactionContext.h"
#include "Shapes/VerseShapeEdits.h"
#include "VerseValueHandle.h"

#define LOCTEXT_NAMESPACE "A2UIVerseBindings"

namespace UE::A2UI
{

namespace VerseBindingsPrivate
{

static const FString SetAction = TEXT("verse.set");
static const FString ResetAction = TEXT("verse.reset");
static const FString InsertAction = TEXT("verse.insert");
static const FString RemoveAction = TEXT("verse.remove");
static const FString MoveAction = TEXT("verse.move");
static const FString ShapeSetAction = TEXT("verse.shape.set");
static const FString ShapeAddAction = TEXT("verse.shape.add");
static const FString ShapeRemoveAction = TEXT("verse.shape.remove");
static const FString ShapeMoveAction = TEXT("verse.shape.move");

static FString MakeSlot(const FString& Base, const FString& Rest)
{
	return Rest.IsEmpty() ? Base : Base + TEXT("/") + Rest;
}

static FVerseValueHandle MakeHandle(const TSharedRef<FVerseCodeModelTransactionContext>& Transactions, const UE::Core::FVersePath& ClassVersePath, const FString& PathText)
{
	const TOptional<FVerseCodeModelNodePath> Path = FVerseCodeModelNodePath::Parse(ClassVersePath, PathText);
	return Path.IsSet() ? FVerseValueHandle(Transactions, Path.GetValue()) : FVerseValueHandle();
}

/** The value at a dotted path below Handle: a number is an element, a word a member. */
static FVerseValueHandle ResolveRelative(const FVerseValueHandle& Handle, const FString& RelativePath)
{
	TArray<FString> Steps;
	RelativePath.ParseIntoArray(Steps, TEXT("."));
	FVerseValueHandle Result = Handle;
	for (const FString& Step : Steps)
	{
		Result = Step.IsNumeric() ? Result.GetElement(FCString::Atoi(*Step)) : Result.GetChild(FName(*Step));
	}
	return Result;
}

static TSharedPtr<FJsonValue> ReadValue(const FVerseValueHandle& Handle)
{
	const TOptional<EVerseCodeModelNodeKind> Kind = Handle.GetKind();
	if (!Kind.IsSet())
	{
		return MakeShared<FJsonValueNull>();
	}

	switch (Kind.GetValue())
	{
	case EVerseCodeModelNodeKind::Logic:
	{
		bool bValue = false;
		Handle.GetValue(bValue);
		return MakeShared<FJsonValueBoolean>(bValue);
	}
	case EVerseCodeModelNodeKind::Int:
	{
		int64 Value = 0;
		Handle.GetValue(Value);
		return MakeShared<FJsonValueNumber>(static_cast<double>(Value));
	}
	case EVerseCodeModelNodeKind::Float:
	{
		double Value = 0.0;
		Handle.GetValue(Value);
		return MakeShared<FJsonValueNumber>(Value);
	}
	case EVerseCodeModelNodeKind::String:
	{
		FString Value;
		Handle.GetValue(Value);
		return MakeShared<FJsonValueString>(Value);
	}
	case EVerseCodeModelNodeKind::Reference:
	{
		UE::Core::FVersePath Value;
		Handle.GetValue(Value);
		return MakeShared<FJsonValueString>(Value.ToString());
	}
	default:
		return MakeShared<FJsonValueString>(Handle.GetDisplayString());
	}
}

/** What every bound value carries, a field, an element or an element's sub-binding alike. */
static TSharedRef<FJsonObject> MakeValueObject(const FVerseValueHandle& Handle, const FString& PathText, const FString& Error)
{
	const TSharedRef<FJsonObject> Object = MakeShared<FJsonObject>();
	const TOptional<EVerseCodeModelNodeKind> Kind = Handle.GetKind();
	Object->SetStringField(TEXT("path"), PathText);
	Object->SetBoolField(TEXT("valid"), Kind.IsSet());
	Object->SetStringField(TEXT("kind"), Kind.IsSet() ? LexToString(Kind.GetValue()) : TEXT(""));
	Object->SetField(TEXT("value"), ReadValue(Handle));
	Object->SetStringField(TEXT("display"), Handle.GetDisplayString());
	Object->SetBoolField(TEXT("editable"), Handle.IsEditable());
	Object->SetBoolField(TEXT("differsFromDefault"), Handle.DiffersFromDefault());
	Object->SetStringField(TEXT("error"), Error);
	return Object;
}

static TSharedRef<FJsonObject> BuildValue(const TSharedRef<FVerseCodeModelTransactionContext>& Transactions, const UE::Core::FVersePath& ClassVersePath, const FVerseLayoutBinding& Binding, const FVerseLayoutErrors& Errors)
{
	const FVerseValueHandle Handle = MakeHandle(Transactions, ClassVersePath, Binding.ValuePath);
	const TSharedRef<FJsonObject> Object = MakeValueObject(Handle, Binding.ValuePath, Errors.FindRef(Binding.Name));
	if (Handle.GetKind() != EVerseCodeModelNodeKind::Array)
	{
		return Object;
	}

	const int32 Count = FMath::Max(Handle.GetNumElements(), 0);
	Object->SetNumberField(TEXT("count"), Count);
	Object->SetBoolField(TEXT("canReorder"), true);
	TArray<TSharedPtr<FJsonValue>> Elements;
	for (int32 Index = 0; Index < Count; ++Index)
	{
		const FString ElementSlot = MakeSlot(Binding.Name, LexToString(Index));
		const FVerseValueHandle Element = Handle.GetElement(Index);
		const TSharedRef<FJsonObject> ElementObject = MakeValueObject(Element, FString::Printf(TEXT("%s.%d"), *Binding.ValuePath, Index), Errors.FindRef(ElementSlot));
		ElementObject->SetNumberField(TEXT("index"), Index);
		ElementObject->SetBoolField(TEXT("canMoveUp"), Index > 0);
		ElementObject->SetBoolField(TEXT("canMoveDown"), Index + 1 < Count);
		const TSharedRef<FJsonObject> Fields = MakeShared<FJsonObject>();
		for (const TPair<FString, FString>& Field : Binding.ElementFields)
		{
			const FString FieldPath = FString::Printf(TEXT("%s.%d.%s"), *Binding.ValuePath, Index, *Field.Value);
			Fields->SetObjectField(Field.Key, MakeValueObject(ResolveRelative(Element, Field.Value), FieldPath, Errors.FindRef(MakeSlot(ElementSlot, Field.Key))));
		}
		ElementObject->SetObjectField(TEXT("fields"), Fields);
		Elements.Add(MakeShared<FJsonValueObject>(ElementObject));
	}
	Object->SetArrayField(TEXT("elements"), Elements);
	return Object;
}

/** A row's identity in the data model: the shape's key, or the position of an opaque row, which has none. */
static FString MakeRowKey(const FVerseShapeRow& Row)
{
	return Row.IsOpaque() ? FString::Printf(TEXT("#%d"), Row.Index) : Row.Key;
}

static TSharedRef<FJsonObject> MakeCell(const FVerseShapeBinding* Binding, const FString& Error)
{
	const TSharedRef<FJsonObject> Cell = MakeShared<FJsonObject>();
	Cell->SetStringField(TEXT("text"), Binding != nullptr ? Binding->Text : FString());
	TArray<TSharedPtr<FJsonValue>> Items;
	if (Binding != nullptr)
	{
		for (const FString& Item : Binding->ItemTexts)
		{
			Items.Add(MakeShared<FJsonValueString>(Item));
		}
	}
	Cell->SetArrayField(TEXT("items"), Items);
	Cell->SetStringField(TEXT("error"), Error);
	return Cell;
}

static TSharedRef<FJsonObject> BuildShape(const FVerseCodeModel& CodeModel, const UE::Core::FVersePath& ClassVersePath, const FVerseLayoutFile& Layout, const FVerseLayoutBinding& Binding, const FVerseLayoutErrors& Errors)
{
	const TSharedRef<FJsonObject> Object = MakeShared<FJsonObject>();
	const TSharedPtr<const FVerseShape> Shape = Layout.FindShape(Binding.ShapeName);
	const TSharedPtr<FVerseCodeModelClass> Class = CodeModel.FindClass(ClassVersePath).Pin();
	Object->SetStringField(TEXT("shape"), Binding.ShapeName.ToString());
	Object->SetBoolField(TEXT("valid"), Shape.IsValid() && Class.IsValid());
	Object->SetStringField(TEXT("error"), Errors.FindRef(Binding.Name));
	TArray<TSharedPtr<FJsonValue>> Holes;
	const TSharedRef<FJsonObject> Choices = MakeShared<FJsonObject>();
	TArray<TSharedPtr<FJsonValue>> Rows;
	const FVerseShapeRead Read = Shape.IsValid() && Class.IsValid() ? FVerseShapes::Read(*Class, *Shape) : FVerseShapeRead();
	Object->SetBoolField(TEXT("hasContainer"), Read.bHasContainer);
	if (Shape.IsValid() && Class.IsValid())
	{
		for (const FVerseShapeHole& Hole : Shape->Holes)
		{
			Holes.Add(MakeShared<FJsonValueString>(Hole.Name.ToString()));
			if (Hole.Choices.IsNone())
			{
				continue;
			}
			TArray<TSharedPtr<FJsonValue>> Options;
			for (const FVerseShapeChoice& Choice : FVerseShapes::GetChoices(*Class, *Shape, Hole.Name))
			{
				const TSharedRef<FJsonObject> Option = MakeShared<FJsonObject>();
				Option->SetStringField(TEXT("label"), Choice.Label.IsEmpty() ? Choice.Text : Choice.Label);
				Option->SetStringField(TEXT("value"), Choice.Text);
				Options.Add(MakeShared<FJsonValueObject>(Option));
			}
			Choices->SetArrayField(Hole.Name.ToString(), Options);
		}

		for (int32 Index = 0; Index < Read.Rows.Num(); ++Index)
		{
			const FVerseShapeRow& Row = Read.Rows[Index];
			const FString RowSlot = MakeSlot(Binding.Name, FString::Printf(TEXT("rows/%d"), Row.Index));
			const TSharedRef<FJsonObject> RowObject = MakeShared<FJsonObject>();
			RowObject->SetNumberField(TEXT("index"), Row.Index);
			RowObject->SetStringField(TEXT("key"), MakeRowKey(Row));
			RowObject->SetBoolField(TEXT("opaque"), Row.IsOpaque());
			RowObject->SetStringField(TEXT("text"), Row.Text);
			RowObject->SetBoolField(TEXT("canMoveUp"), !Row.IsOpaque() && Index > 0 && !Read.Rows[Index - 1].IsOpaque());
			RowObject->SetBoolField(TEXT("canMoveDown"), !Row.IsOpaque() && Index + 1 < Read.Rows.Num() && !Read.Rows[Index + 1].IsOpaque());
			RowObject->SetBoolField(TEXT("canRemove"), !Row.IsOpaque());
			RowObject->SetStringField(TEXT("error"), Errors.FindRef(RowSlot));
			const TSharedRef<FJsonObject> Cells = MakeShared<FJsonObject>();
			for (const FVerseShapeHole& Hole : Shape->Holes)
			{
				Cells->SetObjectField(Hole.Name.ToString(), MakeCell(Row.FindBinding(Hole.Name), Errors.FindRef(MakeSlot(RowSlot, Hole.Name.ToString()))));
			}
			RowObject->SetObjectField(TEXT("cells"), Cells);
			Rows.Add(MakeShared<FJsonValueObject>(RowObject));
		}
	}
	Object->SetArrayField(TEXT("holes"), Holes);
	Object->SetObjectField(TEXT("choices"), Choices);
	Object->SetArrayField(TEXT("rows"), Rows);
	return Object;
}

/** A value action's target and the slot its refusal goes to. */
struct FValueTarget
{
	FVerseValueHandle Handle;
	FString Slot;
	FText Problem;
};

static FValueTarget ResolveValueTarget(const TSharedRef<FVerseCodeModelTransactionContext>& Transactions, const UE::Core::FVersePath& ClassVersePath, const FVerseLayoutFile* Layout, const FJsonObject& Context)
{
	FValueTarget Target;
	FString BindingName;
	FString PathText;
	if (Context.TryGetStringField(TEXT("binding"), BindingName))
	{
		const FVerseLayoutBinding* Binding = Layout != nullptr ? Layout->FindBinding(BindingName) : nullptr;
		if (Binding == nullptr || Binding->Kind != FVerseLayoutBinding::EKind::Value)
		{
			Target.Slot = BindingName;
			Target.Problem = FText::Format(LOCTEXT("NoValueBinding", "The layout has no value binding '{0}'."), FText::FromString(BindingName));
			return Target;
		}
		Target.Handle = MakeHandle(Transactions, ClassVersePath, Binding->ValuePath);
		Target.Slot = BindingName;

		int32 Index = INDEX_NONE;
		FString FieldName;
		if (Context.TryGetNumberField(TEXT("index"), Index) && Context.TryGetStringField(TEXT("field"), FieldName))
		{
			const TPair<FString, FString>* Field = Binding->ElementFields.FindByPredicate([&FieldName](const TPair<FString, FString>& Entry) { return Entry.Key == FieldName; });
			if (Field == nullptr)
			{
				Target.Problem = FText::Format(LOCTEXT("NoElementField", "The binding '{0}' has no element field '{1}'."), FText::FromString(BindingName), FText::FromString(FieldName));
				return Target;
			}
			Target.Handle = ResolveRelative(Target.Handle.GetElement(Index), Field->Value);
			Target.Slot = MakeSlot(MakeSlot(BindingName, LexToString(Index)), FieldName);
		}
		return Target;
	}

	if (Context.TryGetStringField(TEXT("path"), PathText))
	{
		Target.Handle = MakeHandle(Transactions, ClassVersePath, PathText);
		Target.Slot = PathText;
		return Target;
	}

	Target.Problem = LOCTEXT("NoValueTarget", "The action names neither a binding nor a path.");
	return Target;
}

static bool ReadNumber(const TSharedPtr<FJsonValue>& Value, double& OutNumber)
{
	FString Text;
	if (Value.IsValid() && Value->TryGetNumber(OutNumber))
	{
		return true;
	}
	return Value.IsValid() && Value->TryGetString(Text) && LexTryParseString(OutNumber, *Text.TrimStartAndEnd());
}

static bool SetFromJson(const FVerseValueHandle& Handle, const TSharedPtr<FJsonValue>& Value, FText& OutRefusal)
{
	const TOptional<EVerseCodeModelNodeKind> Kind = Handle.GetKind();
	if (!Kind.IsSet())
	{
		OutRefusal = LOCTEXT("StaleValue", "The binding names no value of the class now.");
		return false;
	}
	if (!Value.IsValid())
	{
		OutRefusal = LOCTEXT("NoValue", "The action carries no value.");
		return false;
	}

	FString Text;
	double Number = 0.0;
	bool bLogic = false;
	switch (Kind.GetValue())
	{
	case EVerseCodeModelNodeKind::Logic:
		if (!Value->TryGetBool(bLogic) && !(Value->TryGetString(Text) && LexTryParseString(bLogic, *Text)))
		{
			OutRefusal = LOCTEXT("NotLogic", "The value is not true or false.");
			return false;
		}
		return Handle.SetValue(bLogic, &OutRefusal) == EVerseHandleResult::Ok;
	case EVerseCodeModelNodeKind::Int:
		if (!ReadNumber(Value, Number))
		{
			OutRefusal = LOCTEXT("NotInt", "The value is not a number.");
			return false;
		}
		Number = FMath::RoundToDouble(Number);
		return Handle.SetValue(static_cast<int64>(Number), &OutRefusal) == EVerseHandleResult::Ok;
	case EVerseCodeModelNodeKind::Float:
		if (!ReadNumber(Value, Number))
		{
			OutRefusal = LOCTEXT("NotFloat", "The value is not a number.");
			return false;
		}
		return Handle.SetValue(Number, &OutRefusal) == EVerseHandleResult::Ok;
	case EVerseCodeModelNodeKind::String:
		Text = Value->AsString();
		return Handle.SetValue(Text, &OutRefusal) == EVerseHandleResult::Ok;
	case EVerseCodeModelNodeKind::Reference:
	{
		UE::Core::FVersePath Path;
		if (!UE::Core::FVersePath::TryMake(Path, Value->AsString()))
		{
			OutRefusal = LOCTEXT("NotPath", "The value is not a Verse path.");
			return false;
		}
		return Handle.SetValue(Path, &OutRefusal) == EVerseHandleResult::Ok;
	}
	default:
		OutRefusal = FText::Format(LOCTEXT("NotSettable", "A {0} value is not set from a layout; set its members."), FText::FromString(LexToString(Kind.GetValue())));
		return false;
	}
}

static int32 GetInt(const FJsonObject& Context, const TCHAR* Field, int32 Default)
{
	double Number = 0.0;
	return ReadNumber(Context.TryGetField(Field), Number) ? static_cast<int32>(Number) : Default;
}

static bool RunValueAction(const TSharedRef<FVerseCodeModelTransactionContext>& Transactions, const UE::Core::FVersePath& ClassVersePath, const FVerseLayoutFile* Layout, const FString& ActionName, const FJsonObject& Context, FString& OutSlot, FText& OutRefusal)
{
	const FValueTarget Target = ResolveValueTarget(Transactions, ClassVersePath, Layout, Context);
	OutSlot = Target.Slot;
	if (!Target.Problem.IsEmpty())
	{
		OutRefusal = Target.Problem;
		return false;
	}

	if (ActionName == SetAction)
	{
		return SetFromJson(Target.Handle, Context.TryGetField(TEXT("value")), OutRefusal);
	}
	if (ActionName == ResetAction)
	{
		return Target.Handle.ResetToDefault(&OutRefusal) == EVerseHandleResult::Ok;
	}
	if (ActionName == InsertAction)
	{
		return Target.Handle.InsertElement(GetInt(Context, TEXT("index"), FMath::Max(Target.Handle.GetNumElements(), 0)), &OutRefusal) == EVerseHandleResult::Ok;
	}
	if (ActionName == RemoveAction)
	{
		const int32 Index = GetInt(Context, TEXT("index"), INDEX_NONE);
		OutSlot = MakeSlot(Target.Slot, LexToString(Index));
		return Target.Handle.RemoveElement(Index, &OutRefusal) == EVerseHandleResult::Ok;
	}
	const int32 From = GetInt(Context, TEXT("from"), INDEX_NONE);
	OutSlot = MakeSlot(Target.Slot, LexToString(From));
	return Target.Handle.MoveElement(From, GetInt(Context, TEXT("to"), INDEX_NONE), &OutRefusal) == EVerseHandleResult::Ok;
}

static bool RunShapeAction(const TSharedRef<FVerseCodeModelTransactionContext>& Transactions, const UE::Core::FVersePath& ClassVersePath, const FVerseLayoutFile* Layout, const FString& ActionName, const FJsonObject& Context, FString& OutSlot, FText& OutRefusal)
{
	FString BindingName;
	FString ShapeName;
	TSharedPtr<const FVerseShape> Shape;
	if (Context.TryGetStringField(TEXT("binding"), BindingName))
	{
		const FVerseLayoutBinding* Binding = Layout != nullptr ? Layout->FindBinding(BindingName) : nullptr;
		Shape = Layout != nullptr && Binding != nullptr && Binding->Kind == FVerseLayoutBinding::EKind::Shape ? Layout->FindShape(Binding->ShapeName) : nullptr;
		OutSlot = BindingName;
	}
	else if (Context.TryGetStringField(TEXT("shape"), ShapeName))
	{
		Shape = Layout != nullptr ? Layout->FindShape(FName(*ShapeName)) : FVerseShapeLibrary::Find(FName(*ShapeName));
		OutSlot = ShapeName;
	}
	if (!Shape.IsValid())
	{
		OutRefusal = FText::Format(LOCTEXT("NoShape", "No shape is bound as '{0}'."), FText::FromString(OutSlot));
		return false;
	}

	// The row a layout names is positional: rowKey, when given, is the key it had when the surface was drawn, so an
	// edit made since (by undo, another panel, an agent) cannot send the action to whatever row took its place.
	FString RowKey;
	if (ActionName != ShapeAddAction && Context.TryGetStringField(TEXT("rowKey"), RowKey))
	{
		const int32 Row = ActionName == ShapeMoveAction ? GetInt(Context, TEXT("from"), INDEX_NONE) : GetInt(Context, TEXT("row"), GetInt(Context, TEXT("index"), INDEX_NONE));
		const TSharedPtr<FVerseCodeModelClass> Class = Transactions->GetCodeModel().FindClass(ClassVersePath).Pin();
		const FVerseShapeRead Read = Class.IsValid() ? FVerseShapes::Read(*Class, *Shape) : FVerseShapeRead();
		const FVerseShapeRow* Current = Read.Rows.FindByPredicate([Row](const FVerseShapeRow& Candidate) { return Candidate.Index == Row; });
		if (Current == nullptr || MakeRowKey(*Current) != RowKey)
		{
			OutSlot = MakeSlot(OutSlot, FString::Printf(TEXT("rows/%d"), Row));
			OutRefusal = LOCTEXT("RowMoved", "The row changed since it was drawn; nothing was edited.");
			return false;
		}
	}

	FVerseShapeEditResult Result;
	if (ActionName == ShapeAddAction)
	{
		TMap<FName, FString> Values;
		const TSharedPtr<FJsonObject>* ValueObject = nullptr;
		if (Context.TryGetObjectField(TEXT("values"), ValueObject))
		{
			for (const auto& Value : (*ValueObject)->Values)
			{
				if (Value.Value.IsValid())
				{
					Values.Add(FName(*FString(Value.Key)), Value.Value->AsString());
				}
			}
		}
		Result = FVerseShapeEdits::Create(Transactions, ClassVersePath, *Shape, GetInt(Context, TEXT("index"), INDEX_NONE), Values, LOCTEXT("AddRow", "Add Row"));
	}
	else if (ActionName == ShapeSetAction)
	{
		const int32 Row = GetInt(Context, TEXT("row"), INDEX_NONE);
		FString Hole;
		Context.TryGetStringField(TEXT("hole"), Hole);
		const TSharedPtr<FJsonValue> Value = Context.TryGetField(TEXT("value"));
		OutSlot = MakeSlot(OutSlot, FString::Printf(TEXT("rows/%d/%s"), Row, *Hole));
		Result = FVerseShapeEdits::SetHole(Transactions, ClassVersePath, *Shape, Row, FName(*Hole), Value.IsValid() ? Value->AsString() : FString(), LOCTEXT("SetHole", "Set Row Value"));
	}
	else if (ActionName == ShapeRemoveAction)
	{
		// A list's remove button adds the row as index, as it does for an array.
		const int32 Row = GetInt(Context, TEXT("row"), GetInt(Context, TEXT("index"), INDEX_NONE));
		OutSlot = MakeSlot(OutSlot, FString::Printf(TEXT("rows/%d"), Row));
		Result = FVerseShapeEdits::Remove(Transactions, ClassVersePath, *Shape, Row, LOCTEXT("RemoveRow", "Remove Row"));
	}
	else
	{
		const int32 From = GetInt(Context, TEXT("from"), INDEX_NONE);
		OutSlot = MakeSlot(OutSlot, FString::Printf(TEXT("rows/%d"), From));
		Result = FVerseShapeEdits::Move(Transactions, ClassVersePath, *Shape, From, GetInt(Context, TEXT("to"), INDEX_NONE), LOCTEXT("MoveRow", "Move Row"));
	}
	OutRefusal = Result.Refusal;
	return Result.bOk;
}

} // namespace VerseBindingsPrivate

const TArray<FString>& FVerseLayoutBindings::GetActionNames()
{
	using namespace VerseBindingsPrivate;
	static const TArray<FString> Names = { SetAction, ResetAction, InsertAction, RemoveAction, MoveAction, ShapeSetAction, ShapeAddAction, ShapeRemoveAction, ShapeMoveAction };
	return Names;
}

TSharedRef<FJsonObject> FVerseLayoutBindings::Build(const TSharedRef<FVerseCodeModelTransactionContext>& Transactions, const UE::Core::FVersePath& ClassVersePath, const FVerseLayoutFile& Layout, const FVerseLayoutErrors& Errors)
{
	using namespace VerseBindingsPrivate;

	const TSharedRef<FJsonObject> Bindings = MakeShared<FJsonObject>();
	for (const FVerseLayoutBinding& Binding : Layout.Bindings)
	{
		Bindings->SetObjectField(Binding.Name, Binding.Kind == FVerseLayoutBinding::EKind::Value
			? BuildValue(Transactions, ClassVersePath, Binding, Errors)
			: BuildShape(Transactions->GetCodeModel(), ClassVersePath, Layout, Binding, Errors));
	}
	return Bindings;
}

TSharedRef<FJsonObject> FVerseLayoutBindings::BuildShapeBinding(const FVerseCodeModel& CodeModel, const UE::Core::FVersePath& ClassVersePath, FName ShapeName)
{
	using namespace VerseBindingsPrivate;

	FVerseLayoutBinding Binding;
	Binding.Name = ShapeName.ToString();
	Binding.Kind = FVerseLayoutBinding::EKind::Shape;
	Binding.ShapeName = ShapeName;
	return BuildShape(CodeModel, ClassVersePath, FVerseLayoutFile(), Binding, FVerseLayoutErrors());
}

TArray<FString> FVerseLayoutBindings::Check(const FVerseCodeModel& CodeModel, const UE::Core::FVersePath& ClassVersePath, const FVerseLayoutFile& Layout)
{
	TArray<FString> Problems;
	const TSharedPtr<FVerseCodeModelClass> Class = CodeModel.FindClass(ClassVersePath).Pin();
	if (!Class.IsValid())
	{
		Problems.Add(FString::Printf(TEXT("the model holds no class '%s'"), *ClassVersePath.ToString()));
		return Problems;
	}

	const FString ClassName = GetVersePathLeaf(ClassVersePath);
	for (const FVerseLayoutBinding& Binding : Layout.Bindings)
	{
		if (Binding.Kind == FVerseLayoutBinding::EKind::Value)
		{
			const TOptional<FVerseCodeModelNodePath> Path = FVerseCodeModelNodePath::Parse(ClassVersePath, Binding.ValuePath);
			if (!Path.IsSet() || Class->FindDescendant(Path.GetValue()) == nullptr)
			{
				Problems.Add(FString::Printf(TEXT("binding '%s': '%s' names no value of %s"), *Binding.Name, *Binding.ValuePath, *ClassName));
			}
			continue;
		}

		const TSharedPtr<const FVerseShape> Shape = Layout.FindShape(Binding.ShapeName);
		if (!Shape.IsValid())
		{
			Problems.Add(FString::Printf(TEXT("binding '%s': no shape is named '%s'"), *Binding.Name, *Binding.ShapeName.ToString()));
		}
		else if (!FVerseShapes::GetContainerPath(*Class, *Shape).IsSet() && !FVerseShapes::FindContainerNative(*Shape).IsValid())
		{
			Problems.Add(FString::Printf(TEXT("binding '%s': the container '%s' of shape '%s' is not a path of %s"), *Binding.Name, *Shape->Within, *Binding.ShapeName.ToString(), *ClassName));
		}
	}
	return Problems;
}

FString FVerseLayoutBindings::RunAction(const TSharedRef<FVerseCodeModelTransactionContext>& Transactions, const UE::Core::FVersePath& ClassVersePath, const FVerseLayoutFile* Layout, const FString& ActionName, const FJsonObject& Context, FVerseLayoutErrors& InOutErrors)
{
	using namespace VerseBindingsPrivate;

	InOutErrors.Reset();
	FString Slot;
	FText Refusal;
	bool bOk = false;
	if (ActionName.StartsWith(TEXT("verse.shape.")))
	{
		bOk = RunShapeAction(Transactions, ClassVersePath, Layout, ActionName, Context, Slot, Refusal);
	}
	else if (GetActionNames().Contains(ActionName))
	{
		bOk = RunValueAction(Transactions, ClassVersePath, Layout, ActionName, Context, Slot, Refusal);
	}
	else
	{
		Refusal = FText::Format(LOCTEXT("UnknownAction", "'{0}' is not a stock action."), FText::FromString(ActionName));
	}

	if (bOk)
	{
		return FString();
	}
	const FString Message = Refusal.IsEmpty() ? FString(TEXT("The edit was refused.")) : Refusal.ToString();
	InOutErrors.Add(Slot, Message);
	return Message;
}

} // namespace UE::A2UI

#undef LOCTEXT_NAMESPACE
