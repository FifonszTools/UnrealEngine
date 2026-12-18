// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "Interfaces/IPluginManager.h"
#include "Misc/Guid.h"
#include "Misc/Optional.h"
#include "Nodes/VerseCodeModelBlockClause.h"
#include "Nodes/VerseCodeModelClass.h"
#include "Nodes/VerseCodeModelField.h"
#include "Nodes/VerseCodeModelFunction.h"
#include "Nodes/VerseCodeModelNode.h"
#include "Nodes/VerseCodeModelValue.h"
#include "PluginDescriptor.h"
#include "Templates/Function.h"
#include "Templates/SharedPointer.h"
#include "Types/VerseCodeModelAccess.h"
#include "Types/VerseCodeModelPath.h"
#include "Types/VerseCodeModelType.h"
#include "VerseCodeModel.h"
#include "VerseCodeModelSerialization.h"
#include "VerseCodeModelSubsystem.h"
#include "VerseCodeModelTestScope.h"

namespace UE::VerseCodeModel::Serialization::Tests
{

/**
 * A writable module of the project's Verse content, the kind of module AddClass adds model-only classes into: the root
 * module of the first project plugin, by name, that can contain Verse. Empty when there is none.
 */
static FString ContentModulePath()
{
	FString HostName;
	FString VersePath;
	for (const TSharedRef<IPlugin>& Plugin : IPluginManager::Get().GetEnabledPluginsWithContent())
	{
		const FPluginDescriptor& Descriptor = Plugin->GetDescriptor();
		if (Plugin->GetLoadedFrom() == EPluginLoadedFrom::Project && Descriptor.bCanContainVerse && !Descriptor.VersePath.IsEmpty()
			&& (HostName.IsEmpty() || Plugin->GetName() < HostName))
		{
			HostName = Plugin->GetName();
			VersePath = Descriptor.VersePath;
		}
	}
	VersePath.RemoveFromEnd(TEXT("/"));
	return VersePath;
}

/**
 * A class path no earlier run has used: added classes stay in the editor's code model for the whole session, and
 * nothing drops one.
 */
static UE::Core::FVersePath MakeUniqueClassPath(const TCHAR* Prefix)
{
	return MakeChildVersePath(
		MakeVersePath(ContentModulePath()),
		FString::Printf(TEXT("%s_%s"), Prefix, *FGuid::NewGuid().ToString(EGuidFormats::Digits).ToLower()));
}

/** Adds a model-only class at a fresh path, with any failure already reported. */
static TSharedPtr<FVerseCodeModelClass> AddUniqueClass(FAutomationTestBase& Test, const TCHAR* Prefix)
{
	UVerseCodeModelSubsystem* CodeModelSubsystem = UVerseCodeModelSubsystem::Get();
	const UE::Core::FVersePath ClassPath = MakeUniqueClassPath(Prefix);
	if (!Test.TestNotNull(TEXT("Code model"), CodeModelSubsystem)
		|| !Test.TestTrue(*FString::Printf(TEXT("Adds '%s' to the project's Verse content"), *ClassPath), CodeModelSubsystem->GetMutableCodeModel().AddClass(ClassPath).IsValid()))
	{
		return nullptr;
	}

	const TSharedPtr<FVerseCodeModelClass> Class = CodeModelSubsystem->GetCodeModel().FindClass(ClassPath).Pin();
	Test.TestNotNull(TEXT("The added class resolves"), Class.Get());
	return Class;
}

/** A class with members to inherit, so that overrides have something to override. */
static TSharedPtr<FVerseCodeModelClass> AddBaseClass(FAutomationTestBase& Test)
{
	const TSharedPtr<FVerseCodeModelClass> Base = AddUniqueClass(Test, TEXT("vcm_ser_base"));
	if (!Base.IsValid()
		|| !Test.TestTrue(TEXT("Adds Size to the base"), Base->AddField(TEXT("Size"), FVerseCodeModelValue::Make<FVerseCodeModelFloatValue>(1.0)).IsValid())
		|| !Test.TestTrue(TEXT("Adds Label to the base"), Base->AddField(TEXT("Label"), FVerseCodeModelValue::Make<FVerseCodeModelStringValue>(FString(TEXT("base")))).IsValid()))
	{
		return nullptr;
	}
	return Base;
}

/**
 * A class holding a field of every value kind, inheriting Base when there is one, with any failure already reported.
 *
 * Built from the public API only, so every field is one this class adds; the array's starting elements still count
 * as its source elements.
 */
static TSharedPtr<FVerseCodeModelClass> AddSubjectClass(FAutomationTestBase& Test, const TSharedPtr<FVerseCodeModelClass>& Base)
{
	const TSharedPtr<FVerseCodeModelClass> Subject = AddUniqueClass(Test, TEXT("vcm_ser_subject"));
	if (!Subject.IsValid())
	{
		return nullptr;
	}

	if (Base.IsValid() && !Test.TestTrue(TEXT("Inherits the base"), Subject->AddSupertype(Base->GetVersePath()).bOk))
	{
		return nullptr;
	}

	const TSharedPtr<FVerseCodeModelValue> Origin = UVerseCodeModelSubsystem::Get()->GetCodeModel().MakeValueForClass(MakeVersePath(TEXT("/Verse.org/Colors/color")));
	if (!Test.TestNotNull(TEXT("A color archetype"), Origin.Get()))
	{
		return nullptr;
	}

	const TArray<TSharedRef<FVerseCodeModelValue>> CountElements = {
		FVerseCodeModelValue::Make<FVerseCodeModelIntValue>(int64(1)),
		FVerseCodeModelValue::Make<FVerseCodeModelIntValue>(int64(2)),
		FVerseCodeModelValue::Make<FVerseCodeModelIntValue>(int64(3)) };
	const TSharedRef<FVerseCodeModelValue> Counts = FVerseCodeModelValue::Make<FVerseCodeModelArrayValue>(
		CountElements,
		FVerseCodeModelDefaultValue(FVerseCodeModelValue::Make<FVerseCodeModelIntValue>(int64(0))));

	const TSharedRef<FVerseCodeModelValue> Maybe = FVerseCodeModelValue::Make<FVerseCodeModelOptionValue>(
		FVerseCodeModelValue::Make<FVerseCodeModelIntValue>(int64(4)).ToSharedPtr(),
		FVerseCodeModelDefaultValue(FVerseCodeModelValue::Make<FVerseCodeModelIntValue>(int64(0))));

	const TSharedRef<FVerseCodeModelValue> Pair = FVerseCodeModelValue::Make<FVerseCodeModelTupleValue>(TArray<TSharedRef<FVerseCodeModelValue>>{
		FVerseCodeModelValue::Make<FVerseCodeModelIntValue>(int64(1)),
		FVerseCodeModelValue::Make<FVerseCodeModelStringValue>(FString(TEXT("one"))) });

	const TSharedRef<FVerseCodeModelTupleValue> ScoreEntry = FVerseCodeModelValue::Make<FVerseCodeModelTupleValue>(TArray<TSharedRef<FVerseCodeModelValue>>{
		FVerseCodeModelValue::Make<FVerseCodeModelIntValue>(int64(1)),
		FVerseCodeModelValue::Make<FVerseCodeModelIntValue>(int64(10)) });
	const TSharedRef<FVerseCodeModelTupleValue> DefaultScoreEntry = FVerseCodeModelValue::Make<FVerseCodeModelTupleValue>(TArray<TSharedRef<FVerseCodeModelValue>>{
		FVerseCodeModelValue::Make<FVerseCodeModelIntValue>(int64(0)),
		FVerseCodeModelValue::Make<FVerseCodeModelIntValue>(int64(0)) });
	const TSharedRef<FVerseCodeModelValue> Scores = FVerseCodeModelValue::Make<FVerseCodeModelMapValue>(
		TArray<TSharedRef<FVerseCodeModelTupleValue>>{ ScoreEntry }, FVerseCodeModelDefaultValue(DefaultScoreEntry));

	const bool bAddedFields =
		Subject->AddField(TEXT("Flag"), FVerseCodeModelValue::Make<FVerseCodeModelLogicValue>(false)).IsValid()
		&& Subject->AddField(TEXT("Count"), FVerseCodeModelValue::Make<FVerseCodeModelIntValue>(int64(1))).IsValid()
		&& Subject->AddField(TEXT("Ratio"), FVerseCodeModelValue::Make<FVerseCodeModelFloatValue>(0.5)).IsValid()
		&& Subject->AddField(TEXT("Fraction"), FVerseCodeModelValue::Make<FVerseCodeModelRationalValue>(FVerseCodeModelRational{ 2, 1 })).IsValid()
		&& Subject->AddField(TEXT("Word"), FVerseCodeModelValue::Make<FVerseCodeModelStringValue>(FString(TEXT("a")))).IsValid()
		&& Subject->AddField(TEXT("Letter"), FVerseCodeModelValue::Make<FVerseCodeModelChar8Value>(static_cast<uint8>('a'))).IsValid()
		&& Subject->AddField(TEXT("Glyph"), FVerseCodeModelValue::Make<FVerseCodeModelChar32Value>(static_cast<uint32>(0x1F600))).IsValid()
		&& Subject->AddField(TEXT("M"), FVerseCodeModelValue::Make<FVerseCodeModelAssetValue>(MakeVersePath(TEXT("/Verse.org/Assets/mesh")), FString(TEXT("/Game/Meshes/Cube.Cube")))).IsValid()
		&& Subject->AddField(TEXT("Counts"), Counts).IsValid()
		&& Subject->AddField(TEXT("Maybe"), Maybe).IsValid()
		&& Subject->AddField(TEXT("Pair"), Pair).IsValid()
		&& Subject->AddField(TEXT("Scores"), Scores).IsValid()
		&& Subject->AddField(TEXT("Origin"), Origin.ToSharedRef()).IsValid();
	if (!Test.TestTrue(TEXT("Adds a field of every value kind"), bAddedFields))
	{
		return nullptr;
	}
	return Subject;
}

/** Where the model says a value sits, as text, so that a path lost by a load reads as a difference. */
static FString DescribeAddress(const FVerseCodeModelValue& Value)
{
	const TOptional<FVerseCodeModelNodePath> Path = Value.GetNodePath();
	if (!Path.IsSet())
	{
		return FString();
	}
	return FString::Printf(TEXT("%s %s %d"), *Path->RootVersePath.ToString(), *Path->ToString(), Path->Steps.Num());
}

/** The address of each field's value, in the order of the fields. */
static TArray<FString> CaptureAddresses(const FVerseCodeModelClass& Class)
{
	TArray<FString> Addresses;
	for (const TSharedRef<const FVerseCodeModelField>& Field : Class.GetFields())
	{
		Addresses.Add(DescribeAddress(*Field->GetValue().Pin()));
	}
	return Addresses;
}

static bool RegenerateClassSourceText(FAutomationTestBase& Test, const FVerseCodeModelClass& Class, FString& OutSourceText)
{
	return Test.TestTrue(TEXT("The class's source builds"), UVerseCodeModelSubsystem::Get()->GetCodeModel().Source().RegenerateClassSourceText(Class.GetVersePath(), OutSourceText));
}

/**
 * Saves the class, edits it, loads the save back, and asserts the class reads as it did before the edit: the same
 * source, the same modified state, and each field's value at the address it had.
 * Trap: the load makes every member anew, so a member the caller held before it is no longer one of Class.
 */
static bool TestLoadUndoesEdit(FAutomationTestBase& Test, FVerseCodeModelClass& Class, TFunctionRef<bool(FVerseCodeModelClass&)> Edit)
{
	FString SourceBefore;
	if (!RegenerateClassSourceText(Test, Class, SourceBefore))
	{
		return false;
	}

	const bool bWasModified = Class.IsModified();
	const TArray<FString> AddressesBefore = CaptureAddresses(Class);

	const FVerseCodeModelSavedClass Saved = Save(Class);

	if (!Test.TestTrue(TEXT("The edit applies"), Edit(Class))
		|| !Test.TestTrue(TEXT("The save loads"), Load(Saved, Class)))
	{
		return false;
	}

	FString SourceAfter;
	if (!RegenerateClassSourceText(Test, Class, SourceAfter))
	{
		return false;
	}

	Test.TestEqual(TEXT("The source reads as it did before the edit"), SourceAfter, SourceBefore);
	Test.TestEqual(TEXT("Modified as it was before the edit"), Class.IsModified(), bWasModified);

	Test.TestTrue(TEXT("Each field's value has the address it had"), CaptureAddresses(Class) == AddressesBefore);
	return true;
}

} // namespace UE::VerseCodeModel::Serialization::Tests

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelSerializationLiteralsTest, "System.VerseCodeModel.Serialization.Literals", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelSerializationLiteralsTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Serialization::Tests;

	const TSharedPtr<FVerseCodeModelClass> Class = AddSubjectClass(*this, AddBaseClass(*this));
	if (!Class.IsValid())
	{
		return false;
	}

	return TestLoadUndoesEdit(*this, *Class, [](FVerseCodeModelClass& Subject)
	{
		const TSharedPtr<FVerseCodeModelLogicValue> Flag = ResolveMutableValueAs<FVerseCodeModelLogicValue>(Subject.GetMutableField(TEXT("Flag")));
		const TSharedPtr<FVerseCodeModelIntValue> Count = ResolveMutableValueAs<FVerseCodeModelIntValue>(Subject.GetMutableField(TEXT("Count")));
		const TSharedPtr<FVerseCodeModelFloatValue> Ratio = ResolveMutableValueAs<FVerseCodeModelFloatValue>(Subject.GetMutableField(TEXT("Ratio")));
		const TSharedPtr<FVerseCodeModelRationalValue> Fraction = ResolveMutableValueAs<FVerseCodeModelRationalValue>(Subject.GetMutableField(TEXT("Fraction")));
		const TSharedPtr<FVerseCodeModelStringValue> Word = ResolveMutableValueAs<FVerseCodeModelStringValue>(Subject.GetMutableField(TEXT("Word")));
		const TSharedPtr<FVerseCodeModelChar8Value> Letter = ResolveMutableValueAs<FVerseCodeModelChar8Value>(Subject.GetMutableField(TEXT("Letter")));
		const TSharedPtr<FVerseCodeModelChar32Value> Glyph = ResolveMutableValueAs<FVerseCodeModelChar32Value>(Subject.GetMutableField(TEXT("Glyph")));
		if (!Flag || !Count || !Ratio || !Fraction || !Word || !Letter || !Glyph)
		{
			return false;
		}

		Flag->SetValue(true);
		Count->SetValue(5);
		Ratio->SetValue(2.5);
		Fraction->SetValue({ 3, 4 });
		Word->SetValue(TEXT("b"));
		Letter->SetValue(0x0A);
		Glyph->SetValue(0xE9);
		return true;
	});
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelSerializationAssetTest, "System.VerseCodeModel.Serialization.Asset", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelSerializationAssetTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Serialization::Tests;

	const TSharedPtr<FVerseCodeModelClass> Class = AddSubjectClass(*this, AddBaseClass(*this));
	if (!Class.IsValid())
	{
		return false;
	}

	return TestLoadUndoesEdit(*this, *Class, [](FVerseCodeModelClass& Subject)
	{
		const TSharedPtr<FVerseCodeModelAssetValue> Mesh = ResolveMutableValueAs<FVerseCodeModelAssetValue>(Subject.GetMutableField(TEXT("M")));
		if (!Mesh)
		{
			return false;
		}

		Mesh->SetObjectPath(TEXT("/Game/Meshes/Sphere.Sphere"));
		return true;
	});
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelSerializationFieldMembersTest, "System.VerseCodeModel.Serialization.FieldMembers", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelSerializationFieldMembersTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Serialization::Tests;

	const TSharedPtr<FVerseCodeModelClass> Class = AddSubjectClass(*this, AddBaseClass(*this));
	if (!Class.IsValid())
	{
		return false;
	}

	return TestLoadUndoesEdit(*this, *Class, [](FVerseCodeModelClass& Subject)
	{
		const TSharedPtr<FVerseCodeModelField> Word = Subject.GetMutableField(TEXT("Word")).Pin();
		return Word.IsValid()
			&& Word->SetAccess(EVerseCodeModelAccess::Protected)
			&& Subject.RenameField(TEXT("Count"), TEXT("Total"));
	});
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelSerializationAddedFieldTest, "System.VerseCodeModel.Serialization.AddedField", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelSerializationAddedFieldTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Serialization::Tests;

	const TSharedPtr<FVerseCodeModelClass> Class = AddSubjectClass(*this, AddBaseClass(*this));
	if (!Class.IsValid())
	{
		return false;
	}

	return TestLoadUndoesEdit(*this, *Class, [](FVerseCodeModelClass& Subject)
	{
		return Subject.AddField(TEXT("Extra"), FVerseCodeModelValue::Make<FVerseCodeModelIntValue>(int64(3))).IsValid();
	});
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelSerializationAddedFieldMembersTest, "System.VerseCodeModel.Serialization.AddedFieldMembers", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelSerializationAddedFieldMembersTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Serialization::Tests;

	const TSharedPtr<FVerseCodeModelClass> Class = AddSubjectClass(*this, AddBaseClass(*this));
	if (!Class.IsValid())
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelField> Extra =
		Class->AddField(TEXT("Extra"), FVerseCodeModelValue::Make<FVerseCodeModelIntValue>(int64(3))).Pin();
	if (!TestTrue(TEXT("Adds the field"), Extra.IsValid())
		|| !TestTrue(TEXT("Makes it var"), Extra->SetStorage(EVerseCodeModelFieldStorage::Var))
		|| !TestTrue(TEXT("Marks it editable"), Extra->AddAttribute(MakeVersePath(TEXT("/Verse.org/Simulation/editable"))).bOk))
	{
		return false;
	}

	return TestLoadUndoesEdit(*this, *Class, [&Extra](FVerseCodeModelClass&)
	{
		return Extra->SetStorage(EVerseCodeModelFieldStorage::Value)
			&& Extra->AddAttribute(MakeVersePath(TEXT("/Verse.org/Simulation/category")), FString(TEXT("Stats"))).bOk;
	});
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelSerializationKeptFieldStorageTest, "System.VerseCodeModel.Serialization.KeptFieldStorage", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelSerializationKeptFieldStorageTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Serialization::Tests;

	const TSharedPtr<FVerseCodeModelClass> Class = AddSubjectClass(*this, AddBaseClass(*this));
	if (!Class.IsValid())
	{
		return false;
	}

	return TestLoadUndoesEdit(*this, *Class, [](FVerseCodeModelClass& Subject)
	{
		const TSharedPtr<FVerseCodeModelField> Word = Subject.GetMutableField(TEXT("Word")).Pin();
		return Word.IsValid() && Word->SetStorage(EVerseCodeModelFieldStorage::Var);
	});
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelSerializationRemovedFieldTest, "System.VerseCodeModel.Serialization.RemovedField", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelSerializationRemovedFieldTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Serialization::Tests;

	const TSharedPtr<FVerseCodeModelClass> Class = AddSubjectClass(*this, AddBaseClass(*this));
	if (!Class.IsValid())
	{
		return false;
	}

	return TestLoadUndoesEdit(*this, *Class, [](FVerseCodeModelClass& Subject)
	{
		return Subject.RemoveField(TEXT("Word")).bOk;
	});
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelSerializationChangeTypeTest, "System.VerseCodeModel.Serialization.ChangeType", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelSerializationChangeTypeTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Serialization::Tests;

	const TSharedPtr<FVerseCodeModelClass> Class = AddSubjectClass(*this, AddBaseClass(*this));
	if (!Class.IsValid())
	{
		return false;
	}

	return TestLoadUndoesEdit(*this, *Class, [](FVerseCodeModelClass& Subject)
	{
		const TSharedPtr<FVerseCodeModelField> Count = Subject.GetMutableField(TEXT("Count")).Pin();
		return Count.IsValid() && Count->ChangeType(FVerseCodeModelValue::Make<FVerseCodeModelStringValue>(FString(TEXT("x"))));
	});
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelSerializationOverrideRequestTest, "System.VerseCodeModel.Serialization.OverrideRequest", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelSerializationOverrideRequestTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Serialization::Tests;

	const TSharedPtr<FVerseCodeModelClass> Class = AddSubjectClass(*this, AddBaseClass(*this));
	if (!Class.IsValid())
	{
		return false;
	}

	return TestLoadUndoesEdit(*this, *Class, [](FVerseCodeModelClass& Subject)
	{
		return Subject.RequestFieldOverride(TEXT("Size")).IsValid();
	});
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelSerializationOverrideClearTest, "System.VerseCodeModel.Serialization.OverrideClear", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelSerializationOverrideClearTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Serialization::Tests;

	const TSharedPtr<FVerseCodeModelClass> Class = AddSubjectClass(*this, AddBaseClass(*this));
	if (!Class.IsValid() || !TestTrue(TEXT("Requests an override of Label"), Class->RequestFieldOverride(TEXT("Label")).IsValid()))
	{
		return false;
	}

	return TestLoadUndoesEdit(*this, *Class, [](FVerseCodeModelClass& Subject)
	{
		return Subject.ClearFieldOverride(TEXT("Label")).IsValid();
	});
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelSerializationSupertypeAddTest, "System.VerseCodeModel.Serialization.SupertypeAdd", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelSerializationSupertypeAddTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Serialization::Tests;

	const TSharedPtr<FVerseCodeModelClass> Base = AddBaseClass(*this);
	const TSharedPtr<FVerseCodeModelClass> Class = Base.IsValid() ? AddSubjectClass(*this, nullptr) : nullptr;
	if (!Class.IsValid())
	{
		return false;
	}

	return TestLoadUndoesEdit(*this, *Class, [&Base](FVerseCodeModelClass& Subject)
	{
		return Subject.AddSupertype(Base->GetVersePath()).bOk;
	});
}

// Removing the supertype also drops the override it leaves with nothing to override.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelSerializationSupertypeRemoveTest, "System.VerseCodeModel.Serialization.SupertypeRemove", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelSerializationSupertypeRemoveTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Serialization::Tests;

	const TSharedPtr<FVerseCodeModelClass> Base = AddBaseClass(*this);
	const TSharedPtr<FVerseCodeModelClass> Class = Base.IsValid() ? AddSubjectClass(*this, Base) : nullptr;
	if (!Class.IsValid() || !TestTrue(TEXT("Requests an override of Label"), Class->RequestFieldOverride(TEXT("Label")).IsValid()))
	{
		return false;
	}

	return TestLoadUndoesEdit(*this, *Class, [&Base](FVerseCodeModelClass& Subject)
	{
		return Subject.RemoveSupertype(Base->GetVersePath()).bOk;
	});
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelSerializationArrayElementsTest, "System.VerseCodeModel.Serialization.ArrayElements", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelSerializationArrayElementsTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Serialization::Tests;

	const TSharedPtr<FVerseCodeModelClass> Class = AddSubjectClass(*this, AddBaseClass(*this));
	const TSharedPtr<FVerseCodeModelArrayValue> Counts =
		Class.IsValid() ? ResolveMutableValueAs<FVerseCodeModelArrayValue>(Class->GetMutableField(TEXT("Counts"))) : nullptr;
	if (!TestNotNull(TEXT("Counts is an array"), Counts.Get()))
	{
		return false;
	}

	const FString SecondElementAddress = DescribeAddress(*Counts->GetElementValue(1).Pin());

	if (!TestLoadUndoesEdit(*this, *Class, [&Counts](FVerseCodeModelClass&)
		{
			return Counts->AddElement().IsValid() && Counts->RemoveElementAt(0);
		}))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelArrayValue> Loaded = ResolveMutableValueAs<FVerseCodeModelArrayValue>(Class->GetMutableField(TEXT("Counts")));
	if (!TestNotNull(TEXT("Counts is an array again"), Loaded.Get()) || !TestEqual(TEXT("The element count is back"), Loaded->GetElementNum(), 3))
	{
		return false;
	}

	TestEqual(TEXT("The second element has the address it had"), DescribeAddress(*Loaded->GetElementValue(1).Pin()), SecondElementAddress);
	TestFalse(TEXT("The array reads as unmodified"), Loaded->IsModified());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelSerializationOptionTest, "System.VerseCodeModel.Serialization.Option", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelSerializationOptionTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Serialization::Tests;

	const TSharedPtr<FVerseCodeModelClass> Class = AddSubjectClass(*this, AddBaseClass(*this));
	const TSharedPtr<FVerseCodeModelOptionValue> Maybe =
		Class.IsValid() ? ResolveMutableValueAs<FVerseCodeModelOptionValue>(Class->GetMutableField(TEXT("Maybe"))) : nullptr;
	if (!TestNotNull(TEXT("Maybe is an option"), Maybe.Get()))
	{
		return false;
	}

	const FString HeldAddress = DescribeAddress(*Maybe->GetHeldValue().Pin());

	// Unset, then set again, so that the option holds a value the save did not see.
	if (!TestLoadUndoesEdit(*this, *Class, [&Maybe](FVerseCodeModelClass&)
		{
			return Maybe->Unset().bOk && Maybe->Set().IsValid();
		}))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelOptionValue> Loaded = ResolveMutableValueAs<FVerseCodeModelOptionValue>(Class->GetMutableField(TEXT("Maybe")));
	const TSharedPtr<const FVerseCodeModelValue> Held = Loaded.IsValid() ? Loaded->GetHeldValue().Pin() : nullptr;
	const FVerseCodeModelIntValue* HeldInt = CastNode<FVerseCodeModelIntValue>(Held.Get());
	if (!TestNotNull(TEXT("The option is set again, holding an int"), HeldInt))
	{
		return false;
	}

	TestEqual(TEXT("At the address it had"), DescribeAddress(*Held), HeldAddress);
	TestTrue(TEXT("The held value is its parent's child"), Held->GetParentNode() == Loaded.Get());
	TestEqual(TEXT("With the value it had"), HeldInt->GetValue(), int64(4));
	TestFalse(TEXT("The option reads as unmodified"), Loaded->IsModified());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelSerializationTupleTest, "System.VerseCodeModel.Serialization.Tuple", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelSerializationTupleTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Serialization::Tests;

	const TSharedPtr<FVerseCodeModelClass> Class = AddSubjectClass(*this, AddBaseClass(*this));
	const TSharedPtr<FVerseCodeModelTupleValue> Pair =
		Class.IsValid() ? ResolveMutableValueAs<FVerseCodeModelTupleValue>(Class->GetMutableField(TEXT("Pair"))) : nullptr;
	if (!TestNotNull(TEXT("Pair is a tuple"), Pair.Get()))
	{
		return false;
	}

	if (!TestLoadUndoesEdit(*this, *Class, [&Pair](FVerseCodeModelClass&)
		{
			return Pair->TrySetElementValue<FVerseCodeModelIntValue>(0, 5).bOk && Pair->TrySetElementValue<FVerseCodeModelStringValue>(1, TEXT("five")).bOk;
		}))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelTupleValue> Loaded = ResolveMutableValueAs<FVerseCodeModelTupleValue>(Class->GetMutableField(TEXT("Pair")));
	const TSharedPtr<const FVerseCodeModelValue> Second = Loaded.IsValid() ? Loaded->GetElementValue(1).Pin() : nullptr;
	const FVerseCodeModelStringValue* SecondString = CastNode<FVerseCodeModelStringValue>(Second.Get());
	if (!TestNotNull(TEXT("Pair is a tuple again, its second element a string"), SecondString))
	{
		return false;
	}

	TestTrue(TEXT("Held by the tuple"), Second->GetParentNode() == Loaded.Get());
	TestEqual(TEXT("With the value it had"), SecondString->GetValue(), FString(TEXT("one")));
	TestFalse(TEXT("The tuple reads as unmodified"), Loaded->IsModified());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelSerializationMapTest, "System.VerseCodeModel.Serialization.Map", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelSerializationMapTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Serialization::Tests;

	const TSharedPtr<FVerseCodeModelClass> Class = AddSubjectClass(*this, AddBaseClass(*this));
	const TSharedPtr<FVerseCodeModelMapValue> Scores =
		Class.IsValid() ? ResolveMutableValueAs<FVerseCodeModelMapValue>(Class->GetMutableField(TEXT("Scores"))) : nullptr;
	if (!TestNotNull(TEXT("Scores is a map"), Scores.Get()))
	{
		return false;
	}

	if (!TestLoadUndoesEdit(*this, *Class, [&Scores](FVerseCodeModelClass&)
		{
			return Scores->AddEntry().IsValid() && Scores->MoveEntry(1, 0).bOk && Scores->RemoveEntryAt(1).bOk;
		}))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelMapValue> Loaded = ResolveMutableValueAs<FVerseCodeModelMapValue>(Class->GetMutableField(TEXT("Scores")));
	if (!TestNotNull(TEXT("Scores is a map again"), Loaded.Get()) || !TestEqual(TEXT("One entry again"), Loaded->GetElementNum(), 1))
	{
		return false;
	}

	const TSharedPtr<const FVerseCodeModelValue> Entry = Loaded->GetElementValue(0).Pin();
	TestTrue(TEXT("Held by the map"), Entry.IsValid() && Entry->GetParentNode() == Loaded.Get());
	TestFalse(TEXT("The map reads as unmodified"), Loaded->IsModified());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelSerializationArchetypeTest, "System.VerseCodeModel.Serialization.Archetype", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelSerializationArchetypeTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Serialization::Tests;

	const TSharedPtr<FVerseCodeModelClass> Class = AddSubjectClass(*this, AddBaseClass(*this));
	const TSharedPtr<FVerseCodeModelArchetypeValue> Origin =
		Class.IsValid() ? ResolveMutableValueAs<FVerseCodeModelArchetypeValue>(Class->GetMutableField(TEXT("Origin"))) : nullptr;
	if (!TestNotNull(TEXT("Origin is an archetype"), Origin.Get()))
	{
		return false;
	}

	const FString RedAddress = DescribeAddress(*Origin->GetElementValueByName(TEXT("R")).Pin());

	if (!TestLoadUndoesEdit(*this, *Class, [&Origin](FVerseCodeModelClass&)
		{
			return Origin->TrySetElementValueByName<FVerseCodeModelFloatValue>(TEXT("R"), 0.25).bOk;
		}))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelArchetypeValue> Loaded = ResolveMutableValueAs<FVerseCodeModelArchetypeValue>(Class->GetMutableField(TEXT("Origin")));
	const TSharedPtr<const FVerseCodeModelValue> Red = Loaded.IsValid() ? Loaded->GetElementValueByName(TEXT("R")).Pin() : nullptr;
	if (TestNotNull(TEXT("Origin is an archetype again, with R"), Red.Get()))
	{
		TestEqual(TEXT("R has the address it had"), DescribeAddress(*Red), RedAddress);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelSerializationArchetypeTypeArgumentsTest, "System.VerseCodeModel.Serialization.ArchetypeTypeArguments", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelSerializationArchetypeTypeArgumentsTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Serialization::Tests;

	// Choice: color takes no type argument, and no parametric class is in every project's content. Only what the
	// archetype holds is saved and loaded here, which nothing compares with the class.
	const UE::Core::FVersePath ColorPath = MakeVersePath(TEXT("/Verse.org/Colors/color"));
	const auto MakeColorOf = [&ColorPath](FVerseCodeModelType TypeArgument)
	{
		return FVerseCodeModelValue::Make<FVerseCodeModelArchetypeValue>(
			ColorPath, TArray<FVerseCodeModelType>{ MoveTemp(TypeArgument) }, TArray<TPair<FName, TSharedRef<FVerseCodeModelValue>>>(), FVerseCodeModelType(), true);
	};
	const FVerseCodeModelType IntColor = FVerseCodeModelType::Named(ColorPath, { FVerseCodeModelType::Int() });

	const TSharedPtr<FVerseCodeModelClass> Class = AddUniqueClass(*this, TEXT("vcm_ser_typeargs"));
	if (!Class.IsValid() || !TestTrue(TEXT("Adds a field holding an archetype with a type argument"), Class->AddField(TEXT("Held"), MakeColorOf(FVerseCodeModelType::Int())).IsValid()))
	{
		return false;
	}

	if (!TestLoadUndoesEdit(*this, *Class, [&MakeColorOf](FVerseCodeModelClass& Subject)
		{
			const TSharedPtr<FVerseCodeModelField> Held = Subject.GetMutableField(TEXT("Held")).Pin();
			return Held.IsValid() && Held->ChangeType(MakeColorOf(FVerseCodeModelType::ArrayOf(FVerseCodeModelType::Float())));
		}))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelArchetypeValue> Held = ResolveMutableValueAs<FVerseCodeModelArchetypeValue>(Class->GetMutableField(TEXT("Held")));
	if (TestNotNull(TEXT("Held is an archetype again"), Held.Get()))
	{
		TestTrue(TEXT("Instantiating its class with the type argument it had"), Held->GetInstantiatedType() == IntColor);
		TestTrue(TEXT("Declared as it was"), Held->GetDeclaredType() == IntColor);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelSerializationArchetypeMemberWrittenTest, "System.VerseCodeModel.Serialization.ArchetypeMemberWritten", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelSerializationArchetypeMemberWrittenTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Serialization;
	using namespace UE::VerseCodeModel::Serialization::Tests;
	using FTestScope = UE::VerseCodeModel::Tests::FVerseCodeModelTestScope;

	// Compiled rather than built from the public API as the other subjects are: only a build reads which members an
	// archetype's text writes.
	const FTestScope Scope(TEXT(R"(
		vcm_ser_written_base<public> := class:
		    Label<public>:string = "base"

		vcm_ser_written_part<public> := class(vcm_ser_written_base):
		    Flag<public>:logic = false
		    Count<public>:int = 1

		vcm_ser_written_subject<public> := class:
		    Held<public>:vcm_ser_written_part = vcm_ser_written_part{Flag := false, Label := "mine"}
	)"));
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Class = Scope.FindSubjectClass(*this, TEXT("vcm_ser_written_subject"));
	TSharedPtr<FVerseCodeModelArchetypeValue> Held =
		Class.IsValid() ? ResolveMutableValueAs<FVerseCodeModelArchetypeValue>(Class->GetMutableField(TEXT("Held"))) : nullptr;
	if (!TestNotNull(TEXT("Held is an archetype"), Held.Get()))
	{
		return false;
	}

	const TSharedPtr<const FVerseCodeModelValue> Flag = Held->GetElementValueByName(TEXT("Flag")).Pin();
	const TSharedPtr<const FVerseCodeModelValue> Label = Held->GetElementValueByName(TEXT("Label")).Pin();
	const FVerseCodeModelSavedClass SavedAsRead = Save(*Class);

	if (!TestTrue(TEXT("Leaves out Flag and Label"), Held->RemoveMemberInitializer(TEXT("Flag")).bOk && Held->RemoveMemberInitializer(TEXT("Label")).bOk))
	{
		return false;
	}

	TestTrue(TEXT("Leaving the members out modifies the class"), Class->IsModified());
	const TSharedPtr<const FVerseCodeModelValue> FlagLeftOut = Held->GetElementValueByName(TEXT("Flag")).Pin();
	const FVerseCodeModelSavedClass SavedLeftOut = Save(*Class);

	if (!TestTrue(TEXT("The save taken before loads"), Load(SavedAsRead, *Class)))
	{
		return false;
	}

	Held = ResolveMutableValueAs<FVerseCodeModelArchetypeValue>(Class->GetMutableField(TEXT("Held")));
	if (!TestNotNull(TEXT("Undone, Held is an archetype"), Held.Get()))
	{
		return false;
	}

	TestFalse(TEXT("Undone, the class is not modified"), Class->IsModified());
	TestTrue(TEXT("Undone, Flag and Label are written again"), Held->IsMemberWritten(TEXT("Flag")) && Held->IsMemberWritten(TEXT("Label")));
	TestFalse(TEXT("Undone, Count is still left out"), Held->IsMemberWritten(TEXT("Count")));
	const TSharedPtr<const FVerseCodeModelValue> FlagUndone = Held->GetElementValueByName(TEXT("Flag")).Pin();
	const TSharedPtr<const FVerseCodeModelValue> LabelUndone = Held->GetElementValueByName(TEXT("Label")).Pin();
	TestTrue(TEXT("Undone, the members hold the values they held"),
		Flag.IsValid() && Label.IsValid() && FlagUndone.IsValid() && LabelUndone.IsValid() && FlagUndone->Equals(*Flag) && LabelUndone->Equals(*Label));

	if (!TestTrue(TEXT("The save taken after loads"), Load(SavedLeftOut, *Class)))
	{
		return false;
	}

	Held = ResolveMutableValueAs<FVerseCodeModelArchetypeValue>(Class->GetMutableField(TEXT("Held")));
	if (!TestNotNull(TEXT("Redone, Held is an archetype"), Held.Get()))
	{
		return false;
	}

	TestTrue(TEXT("Redone, the class is modified"), Class->IsModified());
	TestFalse(TEXT("Redone, Flag is left out, though it holds the value the source writes"), Held->IsMemberWritten(TEXT("Flag")));
	TestFalse(TEXT("Redone, Label is left out"), Held->IsMemberWritten(TEXT("Label")));
	const TSharedPtr<const FVerseCodeModelValue> FlagRedone = Held->GetElementValueByName(TEXT("Flag")).Pin();
	TestTrue(TEXT("Redone, Flag holds the value it held when left out"), FlagLeftOut.IsValid() && FlagRedone.IsValid() && FlagRedone->Equals(*FlagLeftOut));

	FString SourceText;
	if (Scope.RegenerateSource(*this, TEXT("vcm_ser_written_subject"), SourceText))
	{
		TestTrue(TEXT("Redone, a save takes both arguments out"), SourceText.Replace(TEXT(" "), TEXT("")).Contains(TEXT("vcm_ser_written_part{}")));
	}

	TestTrue(TEXT("Sets Flag after the load"), Held->TrySetElementValueByName<FVerseCodeModelLogicValue>(TEXT("Flag"), true).bOk);
	TestTrue(TEXT("A member set after the load is written again, so what it holds once left out was restored with it"), Held->IsMemberWritten(TEXT("Flag")));
	TestTrue(TEXT("Leaves Flag out again"), Held->RemoveMemberInitializer(TEXT("Flag")).bOk);
	TestFalse(TEXT("Flag is left out again"), Held->IsMemberWritten(TEXT("Flag")));
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelSerializationOriginalTest, "System.VerseCodeModel.Serialization.OriginalRestored", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelSerializationOriginalTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Serialization;
	using namespace UE::VerseCodeModel::Serialization::Tests;

	const TSharedPtr<FVerseCodeModelClass> Class = AddSubjectClass(*this, AddBaseClass(*this));
	TSharedPtr<FVerseCodeModelIntValue> Count =
		Class.IsValid() ? ResolveMutableValueAs<FVerseCodeModelIntValue>(Class->GetMutableField(TEXT("Count"))) : nullptr;
	if (!TestNotNull(TEXT("Count is an int"), Count.Get())
		|| !TestFalse(TEXT("An unedited value has no original yet"), Count->GetOriginal().IsValid()))
	{
		return false;
	}

	const FVerseCodeModelSavedClass Saved = Save(*Class);
	Count->SetValue(5);
	TestTrue(TEXT("The edit records an original"), Count->GetOriginal().IsValid());

	Count = TestTrue(TEXT("The save loads"), Load(Saved, *Class)) ? ResolveMutableValueAs<FVerseCodeModelIntValue>(Class->GetMutableField(TEXT("Count"))) : nullptr;
	if (!TestNotNull(TEXT("Count is an int again"), Count.Get()))
	{
		return false;
	}

	TestFalse(TEXT("The original is gone again"), Count->GetOriginal().IsValid());
	TestEqual(TEXT("The value is back"), Count->GetValue(), int64(1));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelSerializationSameStateSameBytesTest, "System.VerseCodeModel.Serialization.SameStateSameBytes", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelSerializationSameStateSameBytesTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Serialization;
	using namespace UE::VerseCodeModel::Serialization::Tests;

	const TSharedPtr<FVerseCodeModelClass> Class = AddSubjectClass(*this, AddBaseClass(*this));
	const TSharedPtr<FVerseCodeModelIntValue> Count =
		Class.IsValid() ? ResolveMutableValueAs<FVerseCodeModelIntValue>(Class->GetMutableField(TEXT("Count"))) : nullptr;
	if (!TestNotNull(TEXT("Count is an int"), Count.Get()))
	{
		return false;
	}

	const FVerseCodeModelSavedClass First = Save(*Class);
	const FVerseCodeModelSavedClass Second = Save(*Class);
	TestTrue(TEXT("Two saves of one state compare equal"), First == Second);

	Count->SetValue(5);
	TestFalse(TEXT("A save after an edit differs"), Save(*Class) == First);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelSerializationOtherClassTest, "System.VerseCodeModel.Serialization.LoadRejectsOtherClass", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelSerializationOtherClassTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Serialization;
	using namespace UE::VerseCodeModel::Serialization::Tests;

	const TSharedPtr<FVerseCodeModelClass> Class = AddSubjectClass(*this, AddBaseClass(*this));
	const TSharedPtr<FVerseCodeModelClass> Other = AddBaseClass(*this);
	if (!Class.IsValid() || !Other.IsValid())
	{
		return false;
	}

	FString OtherSourceBefore;
	if (!RegenerateClassSourceText(*this, *Other, OtherSourceBefore))
	{
		return false;
	}

	const FVerseCodeModelSavedClass Saved = Save(*Class);
	TestFalse(TEXT("Another class refuses the save"), Load(Saved, *Other));

	FString OtherSourceAfter;
	if (!RegenerateClassSourceText(*this, *Other, OtherSourceAfter))
	{
		return false;
	}

	TestEqual(TEXT("The other class is untouched"), OtherSourceAfter, OtherSourceBefore);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelSerializationFunctionsTest, "System.VerseCodeModel.Serialization.Functions", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelSerializationFunctionsTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Serialization;
	using namespace UE::VerseCodeModel::Serialization::Tests;

	FVerseCodeModel& CodeModel = UVerseCodeModelSubsystem::Get()->GetMutableCodeModel();
	const TSharedPtr<FVerseCodeModelClass> Class = AddSubjectClass(*this, nullptr);
	if (!Class.IsValid())
	{
		return false;
	}

	if (!TestTrue(TEXT("Adds a function"), Class->ImportFunctionVerseText(TEXT("Helper<public>(X:int):int = X + 1")).IsValid()))
	{
		return false;
	}

	// Looked up before each use: a load makes the function anew.
	const auto FindHelper = [](FVerseCodeModelClass& In)
	{
		return In.GetMutableFunction(TEXT("Helper")).Pin();
	};

	TestTrue(TEXT("A rename loads back"), TestLoadUndoesEdit(*this, *Class, [](FVerseCodeModelClass& Edited)
		{
			return Edited.RenameFunction(TEXT("Helper"), TEXT("Helped")).bOk;
		}));
	if (!TestNotNull(TEXT("The function is under its name again"), FindHelper(*Class).Get()))
	{
		return false;
	}

	TestTrue(TEXT("An access change loads back"), TestLoadUndoesEdit(*this, *Class, [&FindHelper](FVerseCodeModelClass& Edited)
		{
			const TSharedPtr<FVerseCodeModelFunction> Edit = FindHelper(Edited);
			return Edit.IsValid() && Edit->SetAccess(EVerseCodeModelAccess::Internal);
		}));
	TSharedPtr<FVerseCodeModelFunction> Helper = FindHelper(*Class);
	if (!TestNotNull(TEXT("Helper, after the access change loads back"), Helper.Get()))
	{
		return false;
	}
	TestEqual(TEXT("Public again"), Helper->GetAccess().GetLevel(), EVerseCodeModelAccess::Public);

	TestTrue(TEXT("A replaced declaration loads back"), TestLoadUndoesEdit(*this, *Class, [&FindHelper](FVerseCodeModelClass& Edited)
		{
			const TSharedPtr<FVerseCodeModelFunction> Edit = FindHelper(Edited);
			return Edit.IsValid() && Edit->SetDeclarationText(TEXT("Helper<public>(X:int):int = X + 2"));
		}));
	Helper = FindHelper(*Class);
	if (!TestNotNull(TEXT("Helper, after the declaration loads back"), Helper.Get()))
	{
		return false;
	}
	TestTrue(TEXT("The old body again"), Helper->GetDeclarationText().Replace(TEXT(" "), TEXT("")).Contains(TEXT("X+1")));

	TestTrue(TEXT("A parameter and body edit loads back"), TestLoadUndoesEdit(*this, *Class, [&FindHelper](FVerseCodeModelClass& Edited)
		{
			const TSharedPtr<FVerseCodeModelFunction> Edit = FindHelper(Edited);
			return Edit.IsValid() && Edit->AddParameter(TEXT("Y:float")) && Edit->SetBodyText(TEXT("Z := X * 2\nZ"));
		}));
	Helper = FindHelper(*Class);
	if (!TestNotNull(TEXT("Helper, after the parameter and body load back"), Helper.Get()))
	{
		return false;
	}
	TestEqual(TEXT("One parameter again"), Helper->GetParameters().Num(), 1);
	TestEqual(TEXT("Named X"), Helper->GetParameters().Num() == 1 ? Helper->GetParameters()[0].Name : FString(), FString(TEXT("X")));
	TestEqual(TEXT("Its body again"), Helper->GetBodyText().Replace(TEXT(" "), TEXT("")), FString(TEXT("X+1")));

	TestTrue(TEXT("An added function loads away"), TestLoadUndoesEdit(*this, *Class, [&CodeModel](FVerseCodeModelClass& Edited)
		{
			return Edited.ImportFunctionVerseText(TEXT("Extra():int = 2")).IsValid();
		}));
	TestEqual(TEXT("One function again"), Class->GetFunctions().Num(), 1);

	TestTrue(TEXT("A removal loads back"), TestLoadUndoesEdit(*this, *Class, [](FVerseCodeModelClass& Edited)
		{
			return Edited.RemoveFunction(TEXT("Helper")).bOk;
		}));
	Helper = FindHelper(*Class);
	if (TestNotNull(TEXT("Helper is back"), Helper.Get()))
	{
		TestEqual(TEXT("With its declaration"), Helper->GetParametersText(), FString(TEXT("(X:int)")));
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelSerializationMemberSpecifiersTest, "System.VerseCodeModel.Serialization.MemberSpecifiers", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelSerializationMemberSpecifiersTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Serialization::Tests;

	const TSharedPtr<FVerseCodeModelClass> Class = AddSubjectClass(*this, nullptr);
	if (!Class.IsValid() || !TestTrue(TEXT("Adds a function"), Class->ImportFunctionVerseText(TEXT("Helper<public>(X:int):int = X + 1")).IsValid()))
	{
		return false;
	}

	// Looked up before each use: a load makes the members anew.
	const auto FindWord = [](FVerseCodeModelClass& In)
	{
		return In.GetMutableField(TEXT("Word")).Pin();
	};
	const auto FindHelper = [](FVerseCodeModelClass& In)
	{
		return In.GetMutableFunction(TEXT("Helper")).Pin();
	};
	const auto AreFinal = [&FindWord, &FindHelper](FVerseCodeModelClass& In, const bool bWordFinal, const bool bHelperFinal)
	{
		const TSharedPtr<FVerseCodeModelField> Word = FindWord(In);
		const TSharedPtr<FVerseCodeModelFunction> Helper = FindHelper(In);
		return Word.IsValid() && Helper.IsValid() && Word->IsFinal() == bWordFinal && Helper->IsFinal() == bHelperFinal;
	};
	if (!TestTrue(TEXT("Word and Helper, neither final"), AreFinal(*Class, false, false)))
	{
		return false;
	}

	TestTrue(TEXT("A field made final loads back"), TestLoadUndoesEdit(*this, *Class, [&FindWord](FVerseCodeModelClass& Edited)
		{
			const TSharedPtr<FVerseCodeModelField> Word = FindWord(Edited);
			return Word.IsValid() && Word->AddSpecifier(EVerseCodeModelMemberSpecifier::Final).bOk;
		}));
	TestTrue(TEXT("The field is not final again"), AreFinal(*Class, false, false));

	TestTrue(TEXT("A function made final loads back"), TestLoadUndoesEdit(*this, *Class, [&FindHelper](FVerseCodeModelClass& Edited)
		{
			const TSharedPtr<FVerseCodeModelFunction> Helper = FindHelper(Edited);
			return Helper.IsValid() && Helper->AddSpecifier(EVerseCodeModelMemberSpecifier::Final).bOk;
		}));
	TestTrue(TEXT("The function is not final again"), AreFinal(*Class, false, false));

	const TSharedPtr<FVerseCodeModelField> Word = FindWord(*Class);
	const TSharedPtr<FVerseCodeModelFunction> Helper = FindHelper(*Class);
	TestTrue(TEXT("Made final"), Word.IsValid() && Helper.IsValid()
		&& Word->AddSpecifier(EVerseCodeModelMemberSpecifier::Final).bOk && Helper->AddSpecifier(EVerseCodeModelMemberSpecifier::Final).bOk);
	TestTrue(TEXT("Taking final off loads back"), TestLoadUndoesEdit(*this, *Class, [&FindWord, &FindHelper](FVerseCodeModelClass& Edited)
		{
			const TSharedPtr<FVerseCodeModelField> EditedWord = FindWord(Edited);
			const TSharedPtr<FVerseCodeModelFunction> EditedHelper = FindHelper(Edited);
			return EditedWord.IsValid() && EditedHelper.IsValid()
				&& EditedWord->RemoveSpecifier(EVerseCodeModelMemberSpecifier::Final).bOk && EditedHelper->RemoveSpecifier(EVerseCodeModelMemberSpecifier::Final).bOk;
		}));
	TestTrue(TEXT("Final again"), AreFinal(*Class, true, true));

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelSerializationBlockClausesTest, "System.VerseCodeModel.Serialization.BlockClauses", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelSerializationBlockClausesTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Serialization;
	using namespace UE::VerseCodeModel::Serialization::Tests;

	FVerseCodeModel& CodeModel = UVerseCodeModelSubsystem::Get()->GetMutableCodeModel();
	const TSharedPtr<FVerseCodeModelClass> Class = AddUniqueClass(*this, TEXT("vcm_ser_blocks"));
	if (!Class.IsValid())
	{
		return false;
	}

	const TCHAR* TwoBlocks = TEXT(
		"src<public> := class:\n"
		"    var A<public>:int = 0\n"
		"    block:\n"
		"        set A = 1\n"
		"    block:\n"
		"        set A = A + 1\n");
	const int32 NumFieldsBefore = Class->GetMutableFields().Num();
	if (!TestTrue(TEXT("A field and two block clauses are imported"), Class->ImportMembersVerseText(TwoBlocks).bOk)
		|| !TestEqual(TEXT("The class has one more field"), Class->GetMutableFields().Num(), NumFieldsBefore + 1)
		|| !TestEqual(TEXT("The class has two block clauses"), Class->GetBlockClauses().Num(), 2))
	{
		return false;
	}

	const FVerseCodeModelSavedClass Saved = Save(*Class);
	TestTrue(TEXT("Two saves of one state compare equal"), Save(*Class) == Saved);

	TestTrue(TEXT("Imported block clauses load away"), TestLoadUndoesEdit(*this, *Class, [&CodeModel](FVerseCodeModelClass& Edited)
		{
			Edited.ImportMembersVerseText(TEXT("more<public> := class:\n    var B<public>:int = 0\n    block:\n        set B = 5\n"));
			return Edited.GetBlockClauses().Num() == 3;
		}));

	const TArray<TSharedRef<const FVerseCodeModelBlockClause>> Loaded = Class->GetBlockClauses();
	if (TestEqual(TEXT("Two block clauses again"), Loaded.Num(), 2))
	{
		TestTrue(TEXT("Each held by the class"), Loaded[0]->GetParentNode() == Class.Get() && Loaded[1]->GetParentNode() == Class.Get());
		TestEqual(TEXT("The first body as it was"), Loaded[0]->GetBodyText().Replace(TEXT(" "), TEXT("")), FString(TEXT("setA=1")));
		TestEqual(TEXT("The second body as it was"), Loaded[1]->GetBodyText().Replace(TEXT(" "), TEXT("")), FString(TEXT("setA=A+1")));
		TestTrue(TEXT("Still the next save's to write"), Loaded[0]->GetWriteIntent() == EVerseCodeModelWriteIntent::Insert);
		TestTrue(TEXT("A loaded block clause reads its body as a tree again"), Loaded[1]->GetBody().IsValid());
	}

	TestTrue(TEXT("The state loaded back saves to the same bytes"), Save(*Class) == Saved);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelSerializationClassEffectsTest, "System.VerseCodeModel.Serialization.ClassEffects", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelSerializationClassEffectsTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Serialization;
	using namespace UE::VerseCodeModel::Serialization::Tests;

	const TSharedPtr<FVerseCodeModelClass> Class = AddUniqueClass(*this, TEXT("vcm_ser_effects"));
	if (!Class.IsValid() || !TestTrue(TEXT("Sets two effects"), Class->SetEffects(FVerseCodeModelEffectSet({ EVerseCodeModelEffect::Reads, EVerseCodeModelEffect::Writes })).bOk))
	{
		return false;
	}

	const FVerseCodeModelSavedClass Saved = Save(*Class);
	TestTrue(TEXT("Two saves of one state compare equal"), Save(*Class) == Saved);

	TestTrue(TEXT("Effects set after the save load back"), TestLoadUndoesEdit(*this, *Class, [](FVerseCodeModelClass& Edited)
		{
			return Edited.SetEffects(FVerseCodeModelEffectSet({ EVerseCodeModelEffect::Transacts })).bOk;
		}));
	TestTrue(TEXT("The two effects again"), Class->GetEffects() == FVerseCodeModelEffectSet({ EVerseCodeModelEffect::Writes, EVerseCodeModelEffect::Reads }));
	TestTrue(TEXT("The state loaded back saves to the same bytes"), Save(*Class) == Saved);

	TestTrue(TEXT("Sets other effects"), Class->SetEffects(FVerseCodeModelEffectSet({ EVerseCodeModelEffect::Transacts })).bOk);
	TestFalse(TEXT("A save after the effects changed differs"), Save(*Class) == Saved);

	if (!TestTrue(TEXT("Adds <predicts>"), Class->AddEffect(EVerseCodeModelEffect::Predicts).bOk))
	{
		return false;
	}

	const FVerseCodeModelSavedClass SavedWithPredicts = Save(*Class);
	TestTrue(TEXT("Effects taken off one at a time after the save load back"), TestLoadUndoesEdit(*this, *Class, [](FVerseCodeModelClass& Edited)
		{
			return Edited.RemoveEffect(EVerseCodeModelEffect::Predicts).bOk && Edited.RemoveEffect(EVerseCodeModelEffect::Transacts).bOk;
		}));
	TestTrue(TEXT("<transacts><predicts> again"), Class->GetEffects() == FVerseCodeModelEffectSet({ EVerseCodeModelEffect::Transacts, EVerseCodeModelEffect::Predicts }));
	TestTrue(TEXT("The state loaded back saves to the same bytes"), Save(*Class) == SavedWithPredicts);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelSerializationScopedAccessTest, "System.VerseCodeModel.Serialization.ScopedAccess", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelSerializationScopedAccessTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Serialization;
	using namespace UE::VerseCodeModel::Serialization::Tests;

	const TSharedPtr<FVerseCodeModelClass> Class = AddSubjectClass(*this, nullptr);
	if (!Class.IsValid())
	{
		return false;
	}

	if (!TestTrue(TEXT("Adds a scoped field"), Class->ImportFieldVerseText(TEXT("Secret<scoped{/vcm_tests}>:int = 7")).IsValid()))
	{
		return false;
	}

	TestTrue(TEXT("A removal loads back"), TestLoadUndoesEdit(*this, *Class, [](FVerseCodeModelClass& Edited)
		{
			return Edited.RemoveField(TEXT("Secret")).bOk;
		}));
	const TSharedPtr<const FVerseCodeModelField> Secret = Class->GetField(TEXT("Secret")).Pin();
	if (TestNotNull(TEXT("Secret is back"), Secret.Get()))
	{
		TestEqual(TEXT("With its module list"), Secret->GetAccess().ToText(), FString(TEXT("scoped{/vcm_tests}")));
	}

	return true;
}

namespace UE::VerseCodeModel::Serialization::Tests
{

static bool BuildDeclarationText(FAutomationTestBase& Test, const FVerseCodeModelClass& Class, FString& OutText)
{
	return Test.TestTrue(TEXT("The class's declaration builds"), UVerseCodeModelSubsystem::Get()->GetCodeModel().Text().BuildClassDeclarationText(Class.GetVersePath(), OutText));
}

/**
 * Takes Class out of the model and generates an empty class at its path, as a process that never held the class has
 * it before it loads what another saved. Null, with the failure reported, when the model refuses either.
 */
static TSharedPtr<FVerseCodeModelClass> ReplaceWithEmptyGeneratedClass(FAutomationTestBase& Test, const UE::Core::FVersePath& VersePath)
{
	FVerseCodeModel& CodeModel = UVerseCodeModelSubsystem::Get()->GetMutableCodeModel();
	if (!Test.TestTrue(TEXT("The class is forgotten"), CodeModel.RemoveClass(VersePath).bOk))
	{
		return nullptr;
	}

	const TSharedPtr<FVerseCodeModelClass> Empty = CodeModel.AddGeneratedClass(VersePath).Pin();
	if (!Test.TestNotNull(TEXT("An empty class is generated at the path"), Empty.Get())
		|| !Test.TestEqual(TEXT("It declares no field"), Empty->GetFields(EVerseCodeModelFieldFilter::Own).Num(), 0))
	{
		return nullptr;
	}
	return Empty;
}

} // namespace UE::VerseCodeModel::Serialization::Tests

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelSerializationBytesRoundTripTest, "System.VerseCodeModel.Serialization.Bytes.LoadsIntoAnEmptyClass", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelSerializationBytesRoundTripTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Serialization;
	using namespace UE::VerseCodeModel::Serialization::Tests;

	FVerseCodeModel& CodeModel = UVerseCodeModelSubsystem::Get()->GetMutableCodeModel();
	const TSharedPtr<FVerseCodeModelClass> Base = AddBaseClass(*this);
	const TSharedPtr<FVerseCodeModelClass> Subject = Base.IsValid() ? AddSubjectClass(*this, Base) : nullptr;
	if (!Subject.IsValid())
	{
		return false;
	}

	// Beyond a field of every value kind: an override, a value edited so that it keeps an original, a member with
	// attributes and a scoped access, a function and a block clause.
	const TSharedPtr<FVerseCodeModelField> Count = Subject->GetMutableField(TEXT("Count")).Pin();
	FVerseCodeModelIntValue* CountValue = Count.IsValid() ? CastNode<FVerseCodeModelIntValue>(Count->GetMutableValue().Pin().Get()) : nullptr;
	const bool bShaped = TestTrue(TEXT("Requests an override of Label"), Subject->RequestFieldOverride(TEXT("Label")).IsValid())
		&& TestNotNull(TEXT("Count is an int"), CountValue)
		&& TestTrue(TEXT("Edits Count"), CountValue->SetValue(int64(9)).bOk)
		&& TestTrue(TEXT("Makes Count a var"), Count->SetStorage(EVerseCodeModelFieldStorage::Var))
		&& TestTrue(TEXT("Marks Count editable"), Count->AddAttribute(MakeVersePath(TEXT("/Verse.org/Simulation/editable"))).bOk)
		&& TestTrue(TEXT("Imports a scoped field"), Subject->ImportFieldVerseText(TEXT("Secret<scoped{/vcm_tests}>:int = 7")).IsValid())
		&& TestTrue(TEXT("Imports a function"), Subject->ImportFunctionVerseText(TEXT("Helper(X:int):int = X + 1")).IsValid())
		&& TestTrue(TEXT("Imports a field and a block clause"), Subject->ImportMembersVerseText(TEXT("src<public> := class:\n    var A<public>:int = 0\n    block:\n        set A = 1\n")).bOk);
	if (!bShaped)
	{
		return false;
	}

	const UE::Core::FVersePath VersePath = Subject->GetVersePath();
	const int32 FieldNum = Subject->GetFields(EVerseCodeModelFieldFilter::Own).Num();
	FString TextBefore;
	if (!BuildDeclarationText(*this, *Subject, TextBefore))
	{
		return false;
	}

	const TArray64<uint8> Saved = Save(*Subject).GetBytes();
	TestTrue(TEXT("Two saves of one state are the same bytes"), Save(*Subject).GetBytes() == Saved);
	const FVerseCodeModelSavedClass InProcessFirst = Save(*Subject);
	const FVerseCodeModelSavedClass InProcessSecond = Save(*Subject);
	TestTrue(TEXT("The in-process save is still taken"), InProcessFirst == InProcessSecond);

	const FVerseCodeModelField* FieldBefore = Count.Get();
	const TSharedPtr<FVerseCodeModelClass> Empty = ReplaceWithEmptyGeneratedClass(*this, VersePath);
	if (!Empty.IsValid() || !TestTrue(TEXT("The save loads into the empty class"), Load(FVerseCodeModelSavedClass::FromBytes(MakeMemoryView(Saved)), *Empty)))
	{
		return false;
	}

	TestTrue(TEXT("The loaded class saves to the bytes it was loaded from"), Save(*Empty).GetBytes() == Saved);
	TestEqual(TEXT("It declares the fields saved"), Empty->GetFields(EVerseCodeModelFieldFilter::Own).Num(), FieldNum);
	FString TextAfter;
	if (BuildDeclarationText(*this, *Empty, TextAfter))
	{
		TestEqual(TEXT("Its declaration reads as the saved class's did"), TextAfter, TextBefore);
	}

	const TSharedPtr<FVerseCodeModelField> LoadedCount = Empty->GetMutableField(TEXT("Count")).Pin();
	if (TestNotNull(TEXT("Count is declared again"), LoadedCount.Get()))
	{
		TestTrue(TEXT("By a field made anew"), LoadedCount.Get() != FieldBefore);
		TestTrue(TEXT("Held by the class"), LoadedCount->GetParentNode() == Empty.Get());
		const TSharedPtr<FVerseCodeModelValue> LoadedValue = LoadedCount->GetMutableValue().Pin();
		FVerseCodeModelIntValue* LoadedInt = CastNode<FVerseCodeModelIntValue>(LoadedValue.Get());
		if (TestNotNull(TEXT("With an int value"), LoadedInt))
		{
			TestEqual(TEXT("Holding what was saved"), LoadedInt->GetValue(), int64(9));
			TestTrue(TEXT("Held by its field"), LoadedValue->GetParentNode() == LoadedCount.Get());
			TestTrue(TEXT("With the original it was edited from"), LoadedValue->GetOriginal().IsValid());
			TestTrue(TEXT("The loaded value can be edited"), LoadedInt->SetValue(int64(10)).bOk);
			TestFalse(TEXT("A save after an edit differs"), Save(*Empty).GetBytes() == Saved);
		}
	}
	TestEqual(TEXT("The function is declared again"), Empty->GetFunctions().Num(), 1);
	TestEqual(TEXT("The block clause is declared again"), Empty->GetBlockClauses().Num(), 1);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelSerializationBytesRefusalTest, "System.VerseCodeModel.Serialization.Bytes.RefusesWhatItDidNotSave", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelSerializationBytesRefusalTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Serialization;
	using namespace UE::VerseCodeModel::Serialization::Tests;

	const TSharedPtr<FVerseCodeModelClass> Subject = AddSubjectClass(*this, nullptr);
	const TSharedPtr<FVerseCodeModelClass> Other = AddUniqueClass(*this, TEXT("vcm_ser_bytes_other"));
	if (!Subject.IsValid() || !Other.IsValid())
	{
		return false;
	}

	const TArray64<uint8> Saved = Save(*Subject).GetBytes();
	FString TextBefore;
	if (!BuildDeclarationText(*this, *Other, TextBefore))
	{
		return false;
	}

	// The messages are Log: a refusal is the caller's to report.
	TestFalse(TEXT("A class at another path refuses the save"), Load(FVerseCodeModelSavedClass::FromBytes(MakeMemoryView(Saved)), *Other));
	TestFalse(TEXT("No bytes are refused"), Load(FVerseCodeModelSavedClass::FromBytes(FMemoryView()), *Subject));

	TArray64<uint8> OtherVersion = Saved;
	OtherVersion[4] ^= 0xFF;
	TestFalse(TEXT("A save of another version is refused"), Load(FVerseCodeModelSavedClass::FromBytes(MakeMemoryView(OtherVersion)), *Subject));

	TArray64<uint8> Truncated = Saved;
	Truncated.SetNum(Saved.Num() / 2);
	TestFalse(TEXT("A save cut short is refused"), Load(FVerseCodeModelSavedClass::FromBytes(MakeMemoryView(Truncated)), *Subject));

	FString TextAfter;
	if (BuildDeclarationText(*this, *Other, TextAfter))
	{
		TestEqual(TEXT("The other class is untouched"), TextAfter, TextBefore);
	}
	TestTrue(TEXT("The class that was saved is untouched by the refusals"), Save(*Subject).GetBytes() == Saved);
	return true;
}

/** What only a generated class states, epic_internal on the class, its constructor, a field, a var and a function, is saved and loaded as any level is. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelSerializationGeneratedEpicInternalTest, "System.VerseCodeModel.Serialization.GeneratedEpicInternal", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelSerializationGeneratedEpicInternalTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Serialization;
	using namespace UE::VerseCodeModel::Serialization::Tests;

	FVerseCodeModel& CodeModel = UVerseCodeModelSubsystem::Get()->GetMutableCodeModel();
	const UE::Core::FVersePath VersePath = MakeUniqueClassPath(TEXT("vcm_ser_generated_ei"));
	const TSharedPtr<FVerseCodeModelClass> Class = CodeModel.AddGeneratedClass(VersePath).Pin();
	if (!TestNotNull(TEXT("Generated"), Class.Get()))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelField> Asset = Class->AddField(FName("Asset"), FVerseCodeModelValue::Make<FVerseCodeModelIntValue>(3)).Pin();
	const TSharedPtr<FVerseCodeModelFunction> Helper = Class->ImportFunctionVerseText(TEXT("Helper():int = 1")).Pin();
	const bool bShaped = TestNotNull(TEXT("A field"), Asset.Get())
		&& TestNotNull(TEXT("A function"), Helper.Get())
		&& TestTrue(TEXT("The class takes epic_internal"), Class->SetAccess(EVerseCodeModelAccess::EpicInternal).bOk)
		&& TestTrue(TEXT("The constructor takes epic_internal"), Class->SetConstructorAccess(EVerseCodeModelAccess::EpicInternal).bOk)
		&& TestTrue(TEXT("The field takes epic_internal"), Asset->SetAccess(EVerseCodeModelAccess::EpicInternal))
		&& TestTrue(TEXT("The field is made a var"), Asset->SetStorage(EVerseCodeModelFieldStorage::Var))
		&& TestTrue(TEXT("Its var takes epic_internal"), Asset->SetVarAccess(EVerseCodeModelAccess::EpicInternal))
		&& TestTrue(TEXT("The function takes epic_internal"), Helper->SetAccess(EVerseCodeModelAccess::EpicInternal));
	FString TextBefore;
	if (!bShaped || !BuildDeclarationText(*this, *Class, TextBefore))
	{
		CodeModel.RemoveClass(VersePath);
		return false;
	}

	const FVerseCodeModelSavedClass Saved = Save(*Class);
	const TArray64<uint8> SavedBytes = Saved.GetBytes();
	TestTrue(TEXT("Two saves of one state are the same bytes"), Save(*Class).GetBytes() == SavedBytes);

	const bool bEdited = TestTrue(TEXT("The class takes public"), Class->SetAccess(EVerseCodeModelAccess::Public).bOk)
		&& TestTrue(TEXT("The constructor level is cleared"), Class->ClearConstructorAccess().bOk)
		&& TestTrue(TEXT("The field takes public"), Asset->SetAccess(EVerseCodeModelAccess::Public))
		&& TestTrue(TEXT("The var level is cleared"), Asset->ClearVarAccess())
		&& TestTrue(TEXT("The function takes public"), Helper->SetAccess(EVerseCodeModelAccess::Public));
	if (bEdited && TestTrue(TEXT("The save loads over the edits"), Load(Saved, *Class)))
	{
		TestEqual(TEXT("The class is epic_internal again"), Class->GetAccess().GetLevel(), EVerseCodeModelAccess::EpicInternal);
		TestEqual(TEXT("With its constructor"), Class->GetConstructorAccess().GetLevel(), EVerseCodeModelAccess::EpicInternal);
		const TSharedPtr<const FVerseCodeModelField> UndoneAsset = Class->GetField(TEXT("Asset")).Pin();
		if (TestNotNull(TEXT("The field is declared still"), UndoneAsset.Get()))
		{
			TestEqual(TEXT("The field is epic_internal again"), UndoneAsset->GetAccess().GetLevel(), EVerseCodeModelAccess::EpicInternal);
			TestTrue(TEXT("With its var"), UndoneAsset->GetVarAccess().IsExplicit() && UndoneAsset->GetVarAccess().GetLevel() == EVerseCodeModelAccess::EpicInternal);
		}
		const TSharedPtr<const FVerseCodeModelFunction> LoadedHelper = Class->GetFunction(TEXT("Helper")).Pin();
		TestTrue(TEXT("The function is epic_internal again"), LoadedHelper.IsValid() && LoadedHelper->GetAccess().GetLevel() == EVerseCodeModelAccess::EpicInternal);
		TestTrue(TEXT("The loaded class saves to the bytes it was loaded from"), Save(*Class).GetBytes() == SavedBytes);
		FString TextAfter;
		if (BuildDeclarationText(*this, *Class, TextAfter))
		{
			TestEqual(TEXT("Its declaration reads as it did when saved"), TextAfter, TextBefore);
		}
	}

	// As another process has it: bytes into a class generated empty.
	const TSharedPtr<FVerseCodeModelClass> Empty = ReplaceWithEmptyGeneratedClass(*this, VersePath);
	if (Empty.IsValid() && TestTrue(TEXT("The bytes load into an empty generated class"), Load(FVerseCodeModelSavedClass::FromBytes(MakeMemoryView(SavedBytes)), *Empty)))
	{
		TestTrue(TEXT("Still generated"), Empty->GetAuthorship() == EVerseCodeModelClassAuthorship::Generated);
		TestEqual(TEXT("The class is epic_internal"), Empty->GetAccess().GetLevel(), EVerseCodeModelAccess::EpicInternal);
		const TSharedPtr<FVerseCodeModelField> LoadedAsset = Empty->GetMutableField(TEXT("Asset")).Pin();
		if (TestNotNull(TEXT("The field is declared again"), LoadedAsset.Get()))
		{
			TestEqual(TEXT("As epic_internal"), LoadedAsset->GetAccess().GetLevel(), EVerseCodeModelAccess::EpicInternal);
			TestTrue(TEXT("Which its generator may still replace"), LoadedAsset->IsAccessEditable());
		}
		TestTrue(TEXT("It saves to the bytes it was loaded from"), Save(*Empty).GetBytes() == SavedBytes);
		FString TextLoaded;
		if (BuildDeclarationText(*this, *Empty, TextLoaded))
		{
			TestEqual(TEXT("Its declaration reads as the saved class's did"), TextLoaded, TextBefore);
			TestTrue(TEXT("Spelling the level"), TextLoaded.Contains(TEXT("<epic_internal>")));
		}
	}

	CodeModel.RemoveClass(VersePath);
	return true;
}

#endif // WITH_AUTOMATION_TESTS
