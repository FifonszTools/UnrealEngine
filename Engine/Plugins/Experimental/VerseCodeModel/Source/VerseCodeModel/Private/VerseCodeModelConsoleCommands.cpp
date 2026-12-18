// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "HAL/IConsoleManager.h"
#include "Nodes/VerseCodeModelClass.h"
#include "Nodes/VerseCodeModelField.h"
#include "Nodes/VerseCodeModelValue.h"
#include "Templates/SharedPointer.h"
#include "Templates/UnrealTemplate.h"
#include "Types/VerseCodeModelPath.h"
#include "UObject/NameTypes.h"
#include "VerseCodeModel.h"
#include "VerseCodeModelLog.h"
#include "VerseCodeModelSubsystem.h"

namespace UE::VerseCodeModel::Private
{

static TAutoConsoleVariable<bool> CVarEnableCacheEvictionOnVerseRebuild(
	TEXT("vce.CodeModel.EnableCacheEvictionOnVerseRebuild"),
	true,
	TEXT("After a Verse build, drop the cached class instances nothing else holds a shared reference to and that carry ")
	TEXT("no unsaved work, before refreshing the rest. Turn off to keep every instance across builds, if eviction is ")
	TEXT("suspected of a problem: a client holding only a weak pointer sees its instance expire."));

bool IsCacheEvictionOnVerseRebuildEnabled()
{
	return CVarEnableCacheEvictionOnVerseRebuild.GetValueOnGameThread();
}

static TAutoConsoleVariable<int32> CVarRegenerateBySplicing(
	TEXT("vce.CodeModel.RegenerateBySplicing"),
	2,
	TEXT("How a file's edits are written into its own text, to see whether a written file is wrong because of it.\n")
	TEXT(" 0: print the whole file from its syntax tree, which reformats it.\n")
	TEXT(" 1: replace only what each edit changes and leave the rest as it is, but write a function whose body was ")
	TEXT("edited whole, as it is printed.\n")
	TEXT(" 2: as 1, and write such a function by what it differs from its source by (default)."));

bool IsRegenerateBySplicingEnabled()
{
	return CVarRegenerateBySplicing.GetValueOnGameThread() >= 1;
}

bool IsSpliceDifferencesEnabled()
{
	return CVarRegenerateBySplicing.GetValueOnGameThread() >= 2;
}

static TSharedPtr<FVerseCodeModelValue> ResolveValuePath(FVerseCodeModelClass& Class, const FString& Path)
{
	TArray<FString> Segments;
	Path.ParseIntoArray(Segments, TEXT("."), true);
	if (Segments.IsEmpty())
	{
		return nullptr;
	}

	const FName FieldName(*Segments[0]);
	TSharedPtr<FVerseCodeModelValue> Value;
	for (const TSharedRef<FVerseCodeModelField>& Field : Class.GetMutableFields())
	{
		if (Field->GetName().IsEqual(FieldName, ENameCase::CaseSensitive))
		{
			Value = Field->GetMutableValue().Pin();
			break;
		}
	}

	for (int32 Index = 1; Index < Segments.Num(); ++Index)
	{
		const TSharedPtr<FVerseCodeModelCompositeValue> Composite = CastNode<FVerseCodeModelCompositeValue>(Value);
		if (!Composite.IsValid())
		{
			return nullptr;
		}

		Value = Composite->GetMutableElementValueByName(FName(*Segments[Index])).Pin();
	}

	return Value;
}

static bool TryParseText(const FString& Text, bool& OutValue)
{
	if (Text != TEXT("true") && Text != TEXT("false"))
	{
		return false;
	}

	OutValue = Text == TEXT("true");
	return true;
}

static bool TryParseText(const FString& Text, int64& OutValue)
{
	return LexTryParseString(OutValue, *Text);
}

static bool TryParseText(const FString& Text, double& OutValue)
{
	return LexTryParseString(OutValue, *Text);
}

static bool TryParseText(const FString& Text, FString& OutValue)
{
	OutValue = Text;
	return true;
}

template <typename TValueClass>
static bool TrySetValueAs(FVerseCodeModelValue& Value, const FString& Text)
{
	TValueClass* Typed = CastNode<TValueClass>(&Value);
	if (Typed == nullptr)
	{
		return false;
	}

	typename TValueClass::FValueType Parsed{};
	if (!TryParseText(Text, Parsed))
	{
		return false;
	}

	Typed->SetValue(MoveTemp(Parsed));
	return true;
}

template <typename TValueClass>
static bool TrySetElementAs(FVerseCodeModelCompositeValue& Composite, FName Leaf, const FString& Text)
{
	typename TValueClass::FValueType Parsed{};
	return TryParseText(Text, Parsed)
		&& Composite.TrySetElementValueByName<TValueClass>(Leaf, MoveTemp(Parsed));
}

static bool TrySetValueFromText(FVerseCodeModelValue& Value, const FString& Text)
{
	if (TrySetValueAs<FVerseCodeModelLogicValue>(Value, Text))
	{
		return true;
	}

	if (TrySetValueAs<FVerseCodeModelIntValue>(Value, Text))
	{
		return true;
	}

	if (TrySetValueAs<FVerseCodeModelFloatValue>(Value, Text))
	{
		return true;
	}

	if (TrySetValueAs<FVerseCodeModelStringValue>(Value, Text))
	{
		return true;
	}

	return false;
}

static bool TrySetElementValueFromText(FVerseCodeModelCompositeValue& Composite, FName Leaf, const FString& Text)
{
	if (TrySetElementAs<FVerseCodeModelLogicValue>(Composite, Leaf, Text))
	{
		return true;
	}

	if (TrySetElementAs<FVerseCodeModelIntValue>(Composite, Leaf, Text))
	{
		return true;
	}

	if (TrySetElementAs<FVerseCodeModelFloatValue>(Composite, Leaf, Text))
	{
		return true;
	}

	if (TrySetElementAs<FVerseCodeModelStringValue>(Composite, Leaf, Text))
	{
		return true;
	}

	return false;
}

static TSharedRef<FVerseCodeModelValue> MakeValueFromText(const FString& Text)
{
	// Probed in the order the setter uses, with a string as the fallback that always parses - so a float
	// member has to be spelled with a point.
	bool bLogic = false;
	if (TryParseText(Text, bLogic))
	{
		return FVerseCodeModelValue::Make<FVerseCodeModelLogicValue>(bLogic);
	}

	int64 Int = 0;
	if (TryParseText(Text, Int))
	{
		return FVerseCodeModelValue::Make<FVerseCodeModelIntValue>(Int);
	}

	double Float = 0.0;
	if (TryParseText(Text, Float))
	{
		return FVerseCodeModelValue::Make<FVerseCodeModelFloatValue>(Float);
	}

	return FVerseCodeModelValue::Make<FVerseCodeModelStringValue>(Text);
}

static void NotifyEdited(const FVerseCodeModelClass& Class)
{
	UVerseCodeModelSubsystem::Get()->GetMutableCodeModel().Event().NotifyModelEdited(Class.GetVersePath());
}

static void LogFields(const FVerseCodeModelClass& Class)
{
	for (const TSharedRef<const FVerseCodeModelField>& Field : Class.GetFields(EVerseCodeModelFieldFilter::All))
	{
		const TSharedPtr<const FVerseCodeModelValue> Value = Field->GetValue().Pin();
		UE_LOGF(LogVerseCodeModel, Display, "  %ls = %ls   %ls",
			*Field->GetName().ToString(),
			Value.IsValid() ? *Value->ToDisplayString() : TEXT("<unresolved>"),
			Field->IsModified() ? TEXT("[modified]") : TEXT(""));
	}
}

static TSharedPtr<FVerseCodeModelClass> FindClassForCommand(const TArray<FString>& Args, int32 ExpectedArgNum, const TCHAR* Usage)
{
	if (Args.Num() != ExpectedArgNum)
	{
		UE_LOGF(LogVerseCodeModel, Error, "Usage: %ls", Usage);
		return nullptr;
	}

	UVerseCodeModelSubsystem* CodeModelSubsystem = UVerseCodeModelSubsystem::Get();
	if (CodeModelSubsystem == nullptr)
	{
		UE_LOGF(LogVerseCodeModel, Error, "No VerseCodeModel subsystem - no editor?");
		return nullptr;
	}

	const FVerseCodeModel& CodeModel = CodeModelSubsystem->GetCodeModel();

	const TSharedPtr<FVerseCodeModelClass> Class = CodeModel.FindClass(MakeVersePath(Args[0])).Pin();
	if (!Class.IsValid())
	{
		UE_LOGF(LogVerseCodeModel, Error, "No class at Verse path '%ls'.", *Args[0]);
	}

	return Class;
}

static void AddFieldCommand(const TArray<FString>& Args)
{
	const TSharedPtr<FVerseCodeModelClass> Class = FindClassForCommand(
		Args, 3, TEXT("vce.CodeModel.AddField /Domain/Module/class_name FieldName Value"));
	if (!Class.IsValid())
	{
		return;
	}

	if (!Class->AddField(FName(*Args[1]), MakeValueFromText(Args[2])).IsValid())
	{
		UE_LOGF(LogVerseCodeModel, Error, "Cannot add '%ls' to '%ls'.", *Args[1], *Args[0]);
		return;
	}

	NotifyEdited(*Class);
	LogFields(*Class);
}

static void RemoveFieldCommand(const TArray<FString>& Args)
{
	const TSharedPtr<FVerseCodeModelClass> Class = FindClassForCommand(
		Args, 2, TEXT("vce.CodeModel.RemoveField /Domain/Module/class_name FieldName"));
	if (!Class.IsValid())
	{
		return;
	}

	if (!Class->RemoveField(FName(*Args[1])))
	{
		UE_LOGF(LogVerseCodeModel, Error, "Cannot remove '%ls' from '%ls'.", *Args[1], *Args[0]);
		return;
	}

	NotifyEdited(*Class);
	LogFields(*Class);
}

static void RenameFieldCommand(const TArray<FString>& Args)
{
	const TSharedPtr<FVerseCodeModelClass> Class = FindClassForCommand(
		Args, 3, TEXT("vce.CodeModel.RenameField /Domain/Module/class_name FieldName NewFieldName"));
	if (!Class.IsValid())
	{
		return;
	}

	if (!Class->RenameField(FName(*Args[1]), FName(*Args[2])))
	{
		UE_LOGF(LogVerseCodeModel, Error, "Cannot rename '%ls' of '%ls'.", *Args[1], *Args[0]);
		return;
	}

	NotifyEdited(*Class);
	LogFields(*Class);
}

static void ChangeFieldTypeCommand(const TArray<FString>& Args)
{
	const TSharedPtr<FVerseCodeModelClass> Class = FindClassForCommand(
		Args, 3, TEXT("vce.CodeModel.ChangeFieldType /Domain/Module/class_name FieldName Value"));
	if (!Class.IsValid())
	{
		return;
	}

	const TSharedPtr<FVerseCodeModelField> Field = Class->GetMutableField(FName(*Args[1])).Pin();
	if (!Field.IsValid())
	{
		UE_LOGF(LogVerseCodeModel, Error, "'%ls' does not declare '%ls'.", *Args[0], *Args[1]);
		return;
	}

	if (!Field->ChangeType(MakeValueFromText(Args[2])))
	{
		UE_LOGF(LogVerseCodeModel, Error, "Cannot retype '%ls' of '%ls'.", *Args[1], *Args[0]);
		return;
	}

	NotifyEdited(*Class);
	LogFields(*Class);
}

static void FieldsCommand(const TArray<FString>& Args)
{
	if (Args.IsEmpty())
	{
		UE_LOGF(LogVerseCodeModel, Error,
			"Usage: vce.CodeModel.Fields /Domain/Module/class_name [Field[.Argument...] NewValue]");
		return;
	}

	UVerseCodeModelSubsystem* CodeModelSubsystem = UVerseCodeModelSubsystem::Get();
	if (CodeModelSubsystem == nullptr)
	{
		UE_LOGF(LogVerseCodeModel, Error, "No VerseCodeModel subsystem - no editor?");
		return;
	}

	const FVerseCodeModel& CodeModel = CodeModelSubsystem->GetCodeModel();

	const TSharedPtr<FVerseCodeModelClass> Class = CodeModel.FindClass(MakeVersePath(Args[0])).Pin();
	if (!Class.IsValid())
	{
		UE_LOGF(LogVerseCodeModel, Error, "No class at Verse path '%ls'.", *Args[0]);
		return;
	}

	if (Args.Num() == 3)
	{
		FString ParentPath = Args[1];
		FString LeafName;
		const bool bHasParent = Args[1].Split(TEXT("."), &ParentPath, &LeafName, ESearchCase::CaseSensitive, ESearchDir::FromEnd);

		const TSharedPtr<FVerseCodeModelValue> Target =
			ResolveValuePath(*Class, bHasParent ? ParentPath : Args[1]);
		if (!Target.IsValid())
		{
			UE_LOGF(LogVerseCodeModel, Error, "'%ls' has nothing at '%ls'.", *Args[0], *Args[1]);
			return;
		}

		FVerseCodeModelCompositeValue* Composite =
			CastNode<FVerseCodeModelCompositeValue>(Target.Get());

		const bool bSet = bHasParent
			? Composite != nullptr && TrySetElementValueFromText(*Composite, FName(*LeafName), Args[2])
			: TrySetValueFromText(*Target, Args[2]);
		if (!bSet)
		{
			UE_LOGF(LogVerseCodeModel, Error, "Cannot set '%ls' to '%ls'.", *Args[1], *Args[2]);
			return;
		}

		NotifyEdited(*Class);
	}

	LogFields(*Class);
}

static void PreviewSourceCommand(const TArray<FString>& Args)
{
	if (Args.IsEmpty())
	{
		UE_LOGF(LogVerseCodeModel, Error, "Usage: vce.CodeModel.PreviewSource /Domain/Module/class_name");
		return;
	}

	UVerseCodeModelSubsystem* CodeModelSubsystem = UVerseCodeModelSubsystem::Get();
	if (CodeModelSubsystem == nullptr)
	{
		UE_LOGF(LogVerseCodeModel, Error, "No VerseCodeModel subsystem - no editor?");
		return;
	}

	const FVerseCodeModel& CodeModel = CodeModelSubsystem->GetCodeModel();

	FString SourceText;
	if (!CodeModel.Source().RegenerateClassSourceText(MakeVersePath(Args[0]), SourceText))
	{
		UE_LOGF(LogVerseCodeModel, Error, "Cannot regenerate '%ls'.", *Args[0]);
		return;
	}

	UE_LOGF(LogVerseCodeModel, Display, "Regenerated source for '%ls':\n%ls", *Args[0], *SourceText);
}

static void PrintVstCommand(const TArray<FString>& Args)
{
	if (Args.IsEmpty())
	{
		UE_LOGF(LogVerseCodeModel, Error, "Usage: vce.CodeModel.PrintVst /Domain/Module/definition_path");
		return;
	}

	UVerseCodeModelSubsystem* CodeModelSubsystem = UVerseCodeModelSubsystem::Get();
	if (CodeModelSubsystem == nullptr)
	{
		UE_LOGF(LogVerseCodeModel, Error, "No VerseCodeModel subsystem - no editor?");
		return;
	}

	const FVerseCodeModel& CodeModel = CodeModelSubsystem->GetCodeModel();

	const FString Text = CodeModel.Debug().PrintVst(MakeVersePath(Args[0]));
	if (Text.IsEmpty())
	{
		UE_LOGF(LogVerseCodeModel, Error, "No syntax tree for '%ls'.", *Args[0]);
		return;
	}

	UE_LOGF(LogVerseCodeModel, Display, "Syntax tree for '%ls':\n%ls", *Args[0], *Text);
}

static void AddClassCommand(const TArray<FString>& Args)
{
	if (Args.IsEmpty())
	{
		UE_LOGF(LogVerseCodeModel, Error, "Usage: vce.CodeModel.AddClass /Domain/Module/class_name");
		return;
	}

	UVerseCodeModelSubsystem* CodeModelSubsystem = UVerseCodeModelSubsystem::Get();
	if (CodeModelSubsystem == nullptr)
	{
		UE_LOGF(LogVerseCodeModel, Error, "No VerseCodeModel subsystem - no editor?");
		return;
	}

	FVerseCodeModel& CodeModel = CodeModelSubsystem->GetMutableCodeModel();

	if (!CodeModel.AddClass(MakeVersePath(Args[0])).IsValid())
	{
		UE_LOGF(LogVerseCodeModel, Error, "Cannot add a class at '%ls'.", *Args[0]);
		return;
	}

	UE_LOGF(LogVerseCodeModel, Display, "Added '%ls'.", *Args[0]);
}

static void SaveCommand(const TArray<FString>& Args)
{
	if (Args.IsEmpty())
	{
		UE_LOGF(LogVerseCodeModel, Error, "Usage: vce.CodeModel.Save /Domain/Module/class_name");
		return;
	}

	UVerseCodeModelSubsystem* CodeModelSubsystem = UVerseCodeModelSubsystem::Get();
	if (CodeModelSubsystem == nullptr)
	{
		UE_LOGF(LogVerseCodeModel, Error, "No VerseCodeModel subsystem - no editor?");
		return;
	}

	const FVerseCodeModel& CodeModel = CodeModelSubsystem->GetCodeModel();

	if (!CodeModel.Save(MakeVersePath(Args[0])))
	{
		UE_LOGF(LogVerseCodeModel, Error, "Could not save '%ls'.", *Args[0]);
		return;
	}

	UE_LOGF(LogVerseCodeModel, Display, "Saved '%ls' and requested a Verse build.", *Args[0]);
}

static void ClassInstancesCommand(const TArray<FString>& Args)
{
	UVerseCodeModelSubsystem* CodeModelSubsystem = UVerseCodeModelSubsystem::Get();
	if (CodeModelSubsystem == nullptr)
	{
		UE_LOGF(LogVerseCodeModel, Error, "No VerseCodeModel subsystem - no editor?");
		return;
	}

	const FVerseCodeModel& CodeModel = CodeModelSubsystem->GetCodeModel();

	CodeModel.Debug().LogClassInstances();
}

static FAutoConsoleCommand SaveConsoleCommand(
	TEXT("vce.CodeModel.Save"),
	TEXT("vce.CodeModel.Save /Domain/Module/class_name - regenerate the class's source file from the syntax ")
	TEXT("tree with pending value edits applied, overwrite it on disk, and request a Verse build. Rewrites the ")
	TEXT("whole file, so formatting may change."),
	FConsoleCommandWithArgsDelegate::CreateStatic(&SaveCommand));

static FAutoConsoleCommand PreviewSourceConsoleCommand(
	TEXT("vce.CodeModel.PreviewSource"),
	TEXT("vce.CodeModel.PreviewSource /Domain/Module/class_name - regenerate the class's source file from the ")
	TEXT("syntax tree with any pending value edits applied, and log it. Writes nothing."),
	FConsoleCommandWithArgsDelegate::CreateStatic(&PreviewSourceCommand));

static FAutoConsoleCommand PrintVstConsoleCommand(
	TEXT("vce.CodeModel.PrintVst"),
	TEXT("vce.CodeModel.PrintVst /Domain/Module/definition_path - log the syntax tree under a definition as ")
	TEXT("node types, source positions, leaf text and clause forms. Accepts a field path as well as a class, so a single initializer ")
	TEXT("can be inspected on its own."),
	FConsoleCommandWithArgsDelegate::CreateStatic(&PrintVstCommand));

static FAutoConsoleCommand AddClassConsoleCommand(
	TEXT("vce.CodeModel.AddClass"),
	TEXT("vce.CodeModel.AddClass /Domain/Module/class_name - declare a new empty <public> class in a file of ")
	TEXT("its own, class_name.verse, in the module's folder. In memory only until vce.CodeModel.Save."),
	FConsoleCommandWithArgsDelegate::CreateStatic(&AddClassCommand));

static FAutoConsoleCommand AddFieldConsoleCommand(
	TEXT("vce.CodeModel.AddField"),
	TEXT("vce.CodeModel.AddField /Domain/Module/class_name FieldName Value - declare a new <public> member ")
	TEXT("holding Value at the end of the class body. The value's spelling picks the type: true/false give ")
	TEXT("a logic member, 5 an int, 5.0 a float, anything else a string. In memory only until ")
	TEXT("vce.CodeModel.Save."),
	FConsoleCommandWithArgsDelegate::CreateStatic(&AddFieldCommand));

static FAutoConsoleCommand RemoveFieldConsoleCommand(
	TEXT("vce.CodeModel.RemoveField"),
	TEXT("vce.CodeModel.RemoveField /Domain/Module/class_name FieldName - drop a member, removing its ")
	TEXT("declaration from the class body. In memory only until vce.CodeModel.Save."),
	FConsoleCommandWithArgsDelegate::CreateStatic(&RemoveFieldCommand));

static FAutoConsoleCommand RenameFieldConsoleCommand(
	TEXT("vce.CodeModel.RenameField"),
	TEXT("vce.CodeModel.RenameField /Domain/Module/class_name FieldName NewFieldName - rename a member, ")
	TEXT("rewriting the name in its declaration. Nothing that refers to it by its old name is updated. In ")
	TEXT("memory only until vce.CodeModel.Save."),
	FConsoleCommandWithArgsDelegate::CreateStatic(&RenameFieldCommand));

static FAutoConsoleCommand ChangeFieldTypeConsoleCommand(
	TEXT("vce.CodeModel.ChangeFieldType"),
	TEXT("vce.CodeModel.ChangeFieldType /Domain/Module/class_name FieldName Value - give a member the type of ")
	TEXT("Value and that value, rewriting both halves of its declaration. The value's spelling picks the type, ")
	TEXT("as in vce.CodeModel.AddField. A member that already has the type is left as it is; use ")
	TEXT("vce.CodeModel.Fields to set its value. In memory only until vce.CodeModel.Save."),
	FConsoleCommandWithArgsDelegate::CreateStatic(&ChangeFieldTypeCommand));

static void DiscardEditsCommand(const TArray<FString>& Args)
{
	UVerseCodeModelSubsystem* CodeModelSubsystem = UVerseCodeModelSubsystem::Get();
	if (CodeModelSubsystem == nullptr)
	{
		UE_LOGF(LogVerseCodeModel, Error, "No VerseCodeModel subsystem - no editor?");
		return;
	}

	CodeModelSubsystem->GetMutableCodeModel().DiscardEdits();
}

static FAutoConsoleCommand DiscardEditsConsoleCommand(
	TEXT("vce.CodeModel.DiscardEdits"),
	TEXT("vce.CodeModel.DiscardEdits - drop every unsaved edit the code model holds and put each open class back as the last build compiled it. Files already saved stay as they are."),
	FConsoleCommandWithArgsDelegate::CreateStatic(&DiscardEditsCommand));

static FAutoConsoleCommand ClassInstancesConsoleCommand(
	TEXT("vce.CodeModel.ClassInstances"),
	TEXT("vce.CodeModel.ClassInstances - report every class instance the code model holds: its edit flags (added ")
	TEXT("alone or beside, removed, modified), how many hold it, whether the compiled program ")
	TEXT("still declares it, and its source file. Writes nothing."),
	FConsoleCommandWithArgsDelegate::CreateStatic(&ClassInstancesCommand));

static FAutoConsoleCommand FieldsConsoleCommand(
	TEXT("vce.CodeModel.Fields"),
	TEXT("vce.CodeModel.Fields /Domain/Module/class_name [Field[.Argument...] NewValue] - report each field's ")
	TEXT("value and modified state, optionally writing a scalar first (dotted paths reach into archetype ")
	TEXT("arguments, as in Tint.R, and can give a value to a member the source leaves unset). In memory only; ")
	TEXT("the next Verse build discards the edit."),
	FConsoleCommandWithArgsDelegate::CreateStatic(&FieldsCommand));

} // namespace UE::VerseCodeModel::Private
