// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Api/VerseCodeModelQuery.h"
#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "Containers/VersePath.h"
#include "Interfaces/IPluginManager.h"
#include "Misc/Guid.h"
#include "Misc/Optional.h"
#include "Nodes/VerseCodeModelAttribute.h"
#include "Nodes/VerseCodeModelClass.h"
#include "Nodes/VerseCodeModelField.h"
#include "Nodes/VerseCodeModelNode.h"
#include "Nodes/VerseCodeModelValue.h"
#include "PluginDescriptor.h"
#include "Templates/SharedPointer.h"
#include "Types/VerseCodeModelPath.h"
#include "VerseCodeModel.h"
#include "VerseCodeModelSerialization.h"
#include "VerseCodeModelSubsystem.h"

namespace UE::VerseCodeModel::Serialization::AttributeTests
{

/** A class path in the first project plugin, by name, that can contain Verse, which no earlier run has used. Invalid when there is no such plugin. */
static UE::Core::FVersePath MakeUniqueContentClassPath()
{
	FString HostName;
	FString ModulePath;
	for (const TSharedRef<IPlugin>& Plugin : IPluginManager::Get().GetEnabledPluginsWithContent())
	{
		const FPluginDescriptor& Descriptor = Plugin->GetDescriptor();
		if (Plugin->GetLoadedFrom() == EPluginLoadedFrom::Project && Descriptor.bCanContainVerse && !Descriptor.VersePath.IsEmpty()
			&& (HostName.IsEmpty() || Plugin->GetName() < HostName))
		{
			HostName = Plugin->GetName();
			ModulePath = Descriptor.VersePath;
		}
	}
	ModulePath.RemoveFromEnd(TEXT("/"));
	if (ModulePath.IsEmpty())
	{
		return UE::Core::FVersePath();
	}

	return MakeChildVersePath(MakeVersePath(ModulePath), FString::Printf(TEXT("vcm_ser_attribute_%s"), *FGuid::NewGuid().ToString(EGuidFormats::Digits).ToLower()));
}

static FString DescribeArguments(const FVerseCodeModelValue* Arguments, const FVerseCodeModelClass& ExpectedOwner)
{
	if (Arguments == nullptr)
	{
		return FString(TEXT("no arguments"));
	}

	FString Parents;
	for (const FVerseCodeModelNode* Parent = Arguments->GetParentNode(); Parent != nullptr; Parent = Parent->GetParentNode())
	{
		Parents += FString::Printf(TEXT("%s%s%s"), Parents.IsEmpty() ? TEXT("") : TEXT(" < "), LexToString(Parent->GetNodeKind()), Parent == &ExpectedOwner ? TEXT(" (the loaded class)") : TEXT(""));
	}

	const TOptional<FVerseCodeModelNodePath> Path = Arguments->GetNodePath();
	return FString::Printf(TEXT("owning class %s, path '%s', parents [%s]"),
		Arguments->GetOwningClass() == &ExpectedOwner ? TEXT("the loaded class") : Arguments->GetOwningClass() != nullptr ? TEXT("another class") : TEXT("none"),
		Path.IsSet() ? *Path->ToString() : TEXT("none"), *Parents);
}

static FString DescribeElements(const FVerseCodeModelCompositeValue& Arguments)
{
	FString Elements;
	for (int32 Index = 0; Index < Arguments.GetElementNum(); ++Index)
	{
		const TSharedPtr<const FVerseCodeModelValue> Element = Arguments.GetElementValue(Index).Pin();
		Elements += FString::Printf(TEXT("%s%s:%s"), Elements.IsEmpty() ? TEXT("") : TEXT(", "), *Arguments.GetElementName(Index).ToString(),
			Element.IsValid() ? LexToString(Element->GetNodeKind()) : TEXT("none"));
	}
	return Elements;
}

/**
 * Changes the first logic, int or string argument to a value it did not have, giving an argument the archetype does not
 * write an initializer first. Returns its name, NAME_None when no argument took a change.
 */
static FName EditFirstLiteralArgument(FVerseCodeModelCompositeValue& Arguments)
{
	FVerseCodeModelArchetypeValue* const Archetype = CastNode<FVerseCodeModelArchetypeValue>(&Arguments);
	for (int32 Index = 0; Index < Arguments.GetElementNum(); ++Index)
	{
		TSharedPtr<FVerseCodeModelValue> Element = Arguments.GetMutableElementValue(Index).Pin();
		if (Archetype != nullptr && CastNode<FVerseCodeModelUnknownDefaultValue>(Element.Get()) != nullptr)
		{
			Element = Archetype->AddMemberInitializer(Arguments.GetElementName(Index)).Pin();
		}

		bool bEdited = false;
		if (FVerseCodeModelLogicValue* Logic = CastNode<FVerseCodeModelLogicValue>(Element.Get()))
		{
			bEdited = Logic->SetValue(!Logic->GetValue()).bOk;
		}
		else if (FVerseCodeModelIntValue* Int = CastNode<FVerseCodeModelIntValue>(Element.Get()))
		{
			bEdited = Int->SetValue(Int->GetValue() + 7).bOk;
		}
		else if (FVerseCodeModelStringValue* String = CastNode<FVerseCodeModelStringValue>(Element.Get()))
		{
			bEdited = String->SetValue(String->GetValue() + TEXT("round trip")).bOk;
		}

		if (bEdited)
		{
			return Arguments.GetElementName(Index);
		}
	}
	return NAME_None;
}

} // namespace UE::VerseCodeModel::Serialization::AttributeTests

/**
 * A class added alone is saved, removed, and loaded into a fresh class at its path while the removed one is still
 * held: the attribute arguments the load gives the fresh class stay its child nodes once the removed class is let go.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelSerializationAttributeArgumentsOwnerTest, "System.VerseCodeModel.Serialization.AttributeArgumentsKeepTheirOwner", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelSerializationAttributeArgumentsOwnerTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Serialization;
	using namespace UE::VerseCodeModel::Serialization::AttributeTests;

	UVerseCodeModelSubsystem* CodeModelSubsystem = UVerseCodeModelSubsystem::Get();
	const UE::Core::FVersePath ClassPath = MakeUniqueContentClassPath();
	const UE::Core::FVersePath EditablePath = MakeVersePath(TEXT("/Verse.org/Simulation/editable"));
	if (!TestNotNull(TEXT("Code model"), CodeModelSubsystem) || !TestTrue(TEXT("A project plugin can contain Verse"), ClassPath.IsValid()))
	{
		return false;
	}

	FVerseCodeModel& CodeModel = CodeModelSubsystem->GetMutableCodeModel();
	if (!TestTrue(TEXT("The class is added"), CodeModel.AddClass(ClassPath).IsValid()))
	{
		return false;
	}

	TSharedPtr<FVerseCodeModelClass> Removed = CodeModel.FindClass(ClassPath).Pin();
	TSharedPtr<FVerseCodeModelField> RemovedCount = Removed.IsValid() ? Removed->AddField(TEXT("Count"), FVerseCodeModelValue::Make<FVerseCodeModelIntValue>(1)).Pin() : nullptr;
	const TSharedPtr<FVerseCodeModelValue> EditableArguments = CodeModel.MakeValueForClass(EditablePath);
	if (!TestNotNull(TEXT("Count"), RemovedCount.Get()) || !TestNotNull(TEXT("Arguments for @editable"), EditableArguments.Get())
		|| !TestTrue(TEXT("Count takes @editable with arguments"), RemovedCount->AddAttribute(EditablePath, EditableArguments.ToSharedRef()).IsValid()))
	{
		CodeModel.RemoveClass(ClassPath);
		return false;
	}

	TSharedPtr<FVerseCodeModelCompositeValue> RemovedArguments = CastNode<FVerseCodeModelCompositeValue>(RemovedCount->GetMutableAttributeValue(EditablePath).Pin());
	const FName EditedArgument = RemovedArguments.IsValid() ? EditFirstLiteralArgument(*RemovedArguments) : FName();
	const TSharedPtr<const FVerseCodeModelValue> EditedValue = RemovedArguments.IsValid() ? RemovedArguments->GetElementValueByName(EditedArgument).Pin() : nullptr;
	const FString EditedText = EditedValue.IsValid() ? EditedValue->ToDisplayString() : FString();
	AddInfo(FString::Printf(TEXT("@editable's arguments: [%s]; edited: %s, now %s"), RemovedArguments.IsValid() ? *DescribeElements(*RemovedArguments) : TEXT("not a composite"),
		*EditedArgument.ToString(), *EditedText));
	TestTrue(TEXT("One of @editable's arguments is given a value it did not have"), EditedValue.IsValid());

	// The class's own attributes too, when the project has an attribute class that takes arguments and goes on a class.
	UE::Core::FVersePath ClassAttributePath;
	TArray<UE::Core::FVersePath> ClassCandidates;
	CodeModel.Query().GatherAttributeCandidates(ClassPath, ClassCandidates);
	for (const UE::Core::FVersePath& Candidate : ClassCandidates)
	{
		const TSharedPtr<FVerseCodeModelValue> Arguments = CodeModel.MakeValueForClass(Candidate);
		if (Arguments.IsValid() && Removed->AddAttribute(Candidate, Arguments.ToSharedRef()).IsValid())
		{
			ClassAttributePath = Candidate;
			break;
		}
	}
	AddInfo(FString::Printf(TEXT("Class attribute with arguments: %s (of %d candidates)"), ClassAttributePath.IsValid() ? *ClassAttributePath.ToString() : TEXT("none taken"), ClassCandidates.Num()));

	const FVerseCodeModelSavedClass Saved = Save(*Removed);
	if (!TestTrue(TEXT("The class is removed"), CodeModel.RemoveClass(ClassPath).bOk) || !TestTrue(TEXT("A fresh class is added at its path"), CodeModel.AddClass(ClassPath).IsValid()))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Loaded = CodeModel.FindClass(ClassPath).Pin();
	if (!TestNotNull(TEXT("The fresh class"), Loaded.Get()) || !TestTrue(TEXT("It is another object than the removed class"), Loaded != Removed)
		|| !TestTrue(TEXT("The save loads into it"), Load(Saved, *Loaded)))
	{
		CodeModel.RemoveClass(ClassPath);
		return false;
	}

	const TSharedPtr<FVerseCodeModelField> LoadedCount = Loaded->GetMutableField(TEXT("Count")).Pin();
	const TSharedPtr<FVerseCodeModelValue> FieldArguments = LoadedCount.IsValid() ? LoadedCount->GetMutableAttributeValue(EditablePath).Pin() : nullptr;
	const TSharedPtr<FVerseCodeModelValue> ClassArguments = ClassAttributePath.IsValid() ? Loaded->GetMutableAttributeValue(ClassAttributePath).Pin() : nullptr;
	AddInfo(FString::Printf(TEXT("Loaded: the field is %s; its arguments: %s; the class's arguments: %s"),
		LoadedCount == RemovedCount ? TEXT("the object the removed class held") : TEXT("a new object"),
		*DescribeArguments(FieldArguments.Get(), *Loaded), *DescribeArguments(ClassArguments.Get(), *Loaded)));
	if (TestNotNull(TEXT("Loaded, Count has its arguments"), FieldArguments.Get()))
	{
		TestTrue(TEXT("Loaded, the field's arguments are in the loaded class"), FieldArguments->GetOwningClass() == Loaded.Get());
		TestTrue(TEXT("Loaded, the field's arguments have a path"), FieldArguments->GetNodePath().IsSet());

		const TSharedPtr<FVerseCodeModelCompositeValue> LoadedArguments = CastNode<FVerseCodeModelCompositeValue>(FieldArguments);
		const TSharedPtr<const FVerseCodeModelValue> LoadedValue = LoadedArguments.IsValid() ? LoadedArguments->GetElementValueByName(EditedArgument).Pin() : nullptr;
		AddInfo(FString::Printf(TEXT("Loaded, %s is %s"), *EditedArgument.ToString(), LoadedValue.IsValid() ? *LoadedValue->ToDisplayString() : TEXT("not there")));
		if (EditedValue.IsValid())
		{
			TestTrue(TEXT("Loaded, the edited argument has the value it was saved with"), LoadedValue.IsValid() && LoadedValue->Equals(*EditedValue));
			TestTrue(TEXT("Loaded, the arguments equal the ones saved"), FieldArguments->Equals(*RemovedArguments));
		}
	}
	if (ClassArguments.IsValid())
	{
		TestTrue(TEXT("Loaded, the class's arguments are in the loaded class"), ClassArguments->GetOwningClass() == Loaded.Get());
		TestTrue(TEXT("Loaded, the class's arguments have a path"), ClassArguments->GetNodePath().IsSet());
	}

	TestTrue(TEXT("Loaded, Count is another object than the removed class's"), LoadedCount.IsValid() && LoadedCount != RemovedCount);
	TestTrue(TEXT("Loaded, the removed class still lists its own Count"), Removed->GetMutableField(TEXT("Count")).Pin() == RemovedCount);

	const TWeakPtr<FVerseCodeModelClass> RemovedWeak = Removed;
	RemovedArguments.Reset();
	RemovedCount.Reset();
	Removed.Reset();
	AddInfo(FString::Printf(TEXT("The removed class is let go: %s; the field's arguments: %s; the class's arguments: %s"),
		RemovedWeak.IsValid() ? TEXT("something still holds it") : TEXT("destroyed"),
		*DescribeArguments(FieldArguments.Get(), *Loaded), *DescribeArguments(ClassArguments.Get(), *Loaded)));

	// Trap: with the removed class still held by the save or the model, its destructor has not run and the checks below prove nothing.
	TestFalse(TEXT("The removed class is destroyed once the test lets it go"), RemovedWeak.IsValid());
	if (FieldArguments.IsValid())
	{
		TestTrue(TEXT("The removed class gone, the field's arguments are still in the loaded class"), FieldArguments->GetOwningClass() == Loaded.Get());
		TestTrue(TEXT("The removed class gone, the field's arguments still have a path"), FieldArguments->GetNodePath().IsSet());
	}
	if (ClassArguments.IsValid())
	{
		TestTrue(TEXT("The removed class gone, the class's arguments are still in the loaded class"), ClassArguments->GetOwningClass() == Loaded.Get());
		TestTrue(TEXT("The removed class gone, the class's arguments still have a path"), ClassArguments->GetNodePath().IsSet());
	}

	CodeModel.RemoveClass(ClassPath);
	return true;
}

#endif // WITH_AUTOMATION_TESTS
