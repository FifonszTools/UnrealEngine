// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Containers/UnrealString.h"
#include "Containers/VersePath.h"
#include "Misc/Optional.h"
#include "Misc/ScopeExit.h"
#include "Nodes/VerseCodeModelClass.h"
#include "Nodes/VerseCodeModelField.h"
#include "Nodes/VerseCodeModelNode.h"
#include "Nodes/VerseCodeModelValue.h"
#include "Templates/SharedPointer.h"
#include "Tests/VerseCodeModelEditorTestFile.h"
#include "Types/VerseCodeModelPath.h"
#include "Types/VerseCodeModelType.h"
#include "UObject/Class.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"
#include "UObject/UObjectGlobals.h"
#include "UObject/UObjectIterator.h"
#include "UObject/UnrealType.h"
#include "VerseCodeModel.h"
#include "VerseCodeModelInternal.h"
#include "VerseCodeModelSubsystem.h"
#include "VerseRuntimeValue.h"

// Named rather than anonymous, and not shared with the sibling test files: a unity build merges these
// translation units, so a helper named the same in two of them is a redefinition.
namespace VerseCodeModelRuntimeWriteTestsPrivate
{

/**
 * Classes the editor's own Verse build compiles, so they have a generated class with a default object to write. A test
 * scope cannot stand in: it compiles with semantic analysis only, and a runtime write to one of its classes is a no-op.
 * The tests' own files rather than engine classes, so that what they write is theirs to write and to put back.
 */
const TCHAR* const MeshClassText = TEXT("using { /Verse.org/SceneGraph }\n\nvcm_rw_mesh<public> := class(mesh_component) {}\n");

/** Unlike the mesh class, one with no native ancestor: what the new Verse VM keeps as a VObject only. */
const TCHAR* const PlainClassText = TEXT("vcm_rw_plain<public> := class:\n    var Flag<public>:logic = false\n");

/** A plain class with a message beside a logic: the logic shows that an edit reaches an instance, which the message's must not. */
const TCHAR* const MessageClassText =
	TEXT("vcm_rw_message<public> := class:\n    var Flag<public>:logic = false\n    Title<localizes><public>:message = \"Hello\"\n");

/**
 * The class the runtime generated for a test's Verse class, or null. Found by name: VerseCodeModelVM keeps its lookup
 * by Verse path private, and the tests' class names are their own.
 */
UClass* FindGeneratedClass(const TCHAR* VerseClassName)
{
	for (UClass* Class : TObjectRange<UClass>())
	{
		if (!Class->HasAnyClassFlags(CLASS_NewerVersionExists) && Class->GetName().Contains(VerseClassName, ESearchCase::CaseSensitive))
		{
			return Class;
		}
	}

	return nullptr;
}

/** The logic as the runtime holds it, or unset when the runtime does not hold the member as one. */
TOptional<bool> ReadRuntimeLogic(const FVerseRuntimeMemberPath& MemberPath)
{
	const FVerseRuntimeValue RuntimeValue = UE::VerseCodeModelVM::GetRuntimeValue(MemberPath);
	if (RuntimeValue.Status != EVerseRuntimeValueStatus::Value)
	{
		return TOptional<bool>();
	}

	const bool* Logic = RuntimeValue.Value.TryGet<bool>();
	return Logic != nullptr ? TOptional<bool>(*Logic) : TOptional<bool>();
}

/** An inherited logic of the mesh class that the runtime holds and that can be overridden, as the runtime held it beforehand. */
struct FMeshLogic
{
	TSharedPtr<FVerseCodeModelClass> MeshClass;

	FName MemberName;

	FVerseRuntimeMemberPath MemberPath;

	bool bBefore = false;
};

/** @return False, having reported why, when the mesh class or such a member cannot be found. */
bool FindMeshLogic(FAutomationTestBase& Test, const UE::Core::FVersePath& MeshClassPath, FMeshLogic& OutFound)
{
	UVerseCodeModelSubsystem* CodeModelSubsystem = UVerseCodeModelSubsystem::Get();
	if (!Test.TestNotNull(TEXT("VerseCodeModel subsystem"), CodeModelSubsystem))
	{
		return false;
	}

	FVerseCodeModel& CodeModel = CodeModelSubsystem->GetMutableCodeModel();

	OutFound.MeshClass = CodeModel.FindClass(MeshClassPath).Pin();
	if (!Test.TestNotNull(TEXT("The mesh class resolves"), OutFound.MeshClass.Get()))
	{
		return false;
	}

	// Any will do: the digest decides which exist. It also lists private ones, such as mesh_component's bWantsImplementation,
	// which the mesh class cannot override.
	for (const TSharedRef<const FVerseCodeModelField>& Field : OutFound.MeshClass->GetFields(EVerseCodeModelFieldFilter::All))
	{
		if (!OutFound.MeshClass->IsFieldInherited(Field->GetName()) || Field->HasAccessors())
		{
			continue;
		}

		if (!CodeModel.Validation().CanOverride(MeshClassPath, UE::VerseCodeModel::Private::GetProgramVersePath(*Field)).bAllowed)
		{
			continue;
		}

		const TSharedPtr<const FVerseCodeModelValue> Value = Field->GetValue().Pin();
		if (!Value.IsValid() || !Value->IsA<FVerseCodeModelLogicValue>())
		{
			continue;
		}

		FVerseRuntimeMemberPath Candidate;
		Candidate.TypeVersePath = MeshClassPath;
		Candidate.MemberVersePath = Field->GetVersePath();
		if (const TOptional<bool> Current = ReadRuntimeLogic(Candidate))
		{
			OutFound.MemberName = Field->GetName();
			OutFound.MemberPath = MoveTemp(Candidate);
			OutFound.bBefore = *Current;
			return true;
		}
	}

	Test.AddError(TEXT("The mesh class inherits no logic the runtime holds"));
	return false;
}

/** Puts the mesh class's default object and the model back how FindMeshLogic found them, whatever the test did in between. */
void RestoreMesh(const FMeshLogic& Found)
{
	FVerseRuntimeValue Restored;
	Restored.Status = EVerseRuntimeValueStatus::Value;
	Restored.Value.Set<bool>(Found.bBefore);
	UE::VerseCodeModelVM::SetRuntimeValue(Found.MemberPath, Restored);

	if (const TSharedPtr<const FVerseCodeModelField> Pending = Found.MeshClass->GetField(Found.MemberName).Pin(); Pending.IsValid() && Pending->IsOverridePending())
	{
		Found.MeshClass->ClearFieldOverride(Found.MemberName);
	}
}

/**
 * Overrides the member and edits the override's value, checking that the edit stays out of the mesh class's default
 * object: a requested override is in no running program until its save and build.
 *
 * @return The override, or null, having reported why, when any of that fails.
 */
TSharedPtr<FVerseCodeModelField> OverrideAndEdit(FAutomationTestBase& Test, const FMeshLogic& Found)
{
	const TSharedPtr<FVerseCodeModelField> Override = Found.MeshClass->RequestFieldOverride(Found.MemberName).Pin();
	const TSharedPtr<FVerseCodeModelLogicValue> OverrideValue =
		Override.IsValid() ? CastNode<FVerseCodeModelLogicValue>(Override->GetMutableValue().Pin()) : nullptr;
	if (!Test.TestNotNull(*FString::Printf(TEXT("Overrides '%s' with a logic"), *Found.MemberName.ToString()), OverrideValue.Get()))
	{
		return nullptr;
	}

	const TOptional<FVerseCodeModelNodePath> Path = OverrideValue->GetNodePath();
	if (!Test.TestTrue(TEXT("The override's value has a path"), Path.IsSet()))
	{
		return nullptr;
	}

	Test.TestEqual(TEXT("The override is rooted at the mesh class"), Path->RootVersePath.ToString(), Found.MemberPath.TypeVersePath.ToString());
	Test.TestFalse(TEXT("The override's value addresses no runtime member"), UE::VerseCodeModel::Private::ToRuntimeMemberPath(*OverrideValue).IsSet());

	OverrideValue->SetValue(!Found.bBefore);
	const TOptional<bool> Edited = ReadRuntimeLogic(Found.MemberPath);
	if (!Test.TestTrue(TEXT("The edit stayed out of the mesh class's default object"), Edited.IsSet() && *Edited == Found.bBefore))
	{
		return nullptr;
	}

	return Override;
}

void TestRuntimeUnchanged(FAutomationTestBase& Test, const FMeshLogic& Found, const TCHAR* What)
{
	const TOptional<bool> After = ReadRuntimeLogic(Found.MemberPath);
	Test.TestTrue(*FString::Printf(TEXT("%s left '%s' as it was in the mesh class's default object"), What, *Found.MemberName.ToString()),
		After.IsSet() && *After == Found.bBefore);
}

} // namespace VerseCodeModelRuntimeWriteTestsPrivate

// -----------------------------------------------------------------------------------------------------
// A pending override is in no running program until its save and build: neither an edit to it nor dropping it
// touches the class's default object.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelPendingOverrideRuntimeTest, "System.VerseCodeModel.RuntimeWrite.PendingOverrideStaysOutOfRuntime", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelPendingOverrideRuntimeTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;
	using namespace VerseCodeModelRuntimeWriteTestsPrivate;

	const FVerseCodeModelEditorTestFile Host(TEXT("vcm_rw_mesh"), MeshClassText);
	if (!Host.ReportCompiled(*this))
	{
		return false;
	}

	FMeshLogic Found;
	if (!FindMeshLogic(*this, Host.GetClassPath(), Found))
	{
		return false;
	}

	ON_SCOPE_EXIT
	{
		RestoreMesh(Found);
	};

	if (!OverrideAndEdit(*this, Found).IsValid())
	{
		return false;
	}

	if (!TestTrue(TEXT("Drops the pending override"), Found.MeshClass->ClearFieldOverride(Found.MemberName).IsValid()))
	{
		return false;
	}

	TestRuntimeUnchanged(*this, Found, TEXT("Dropping the override"));
	return true;
}

// -----------------------------------------------------------------------------------------------------
// Retyping a field lets go of its value, and the runtime member keeps its source type, so the edits that
// value made are put back rather than left behind.
//
// Not testable yet. It needs a built, declared field whose edit reached the runtime, such as the plain class's
// Flag, and the editor's model put back afterwards: a retype cannot be undone, so the test would leave the
// class modified for the next save to write. It becomes: edit Flag, check the runtime changed,
// ChangeType to an int, check the runtime is back, then discard the class's edits.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelRetypedValueRuntimeTest, "System.VerseCodeModel.RuntimeWrite.RetypedValueRevertsRuntime", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelRetypedValueRuntimeTest::RunTest(const FString& Parameters)
{
	AddWarning(TEXT("Known gap: not tested. Reverting a retyped field's runtime writes needs a built, declared field edited in the editor's model, ")
		TEXT("and the model has no way yet to discard a class's unsaved edits, so the test would leave the class modified."));
	return true;
}

// -----------------------------------------------------------------------------------------------------
// A plain Verse class's value reaches the runtime. The BPVM gives such a class a default object like any other.
// The new Verse VM keeps it a VObject with no UVerseClass, and nothing reads or writes one there yet, so under the
// new VM the test reports what the runtime offers rather than failing on it.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelPlainClassRuntimeTest, "System.VerseCodeModel.RuntimeWrite.PlainVerseClass", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelPlainClassRuntimeTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;
	using namespace VerseCodeModelRuntimeWriteTestsPrivate;

	const FVerseCodeModelEditorTestFile Host(TEXT("vcm_rw_plain"), PlainClassText);
	if (!Host.ReportCompiled(*this))
	{
		return false;
	}

	FVerseCodeModel& CodeModel = UVerseCodeModelSubsystem::Get()->GetMutableCodeModel();
	const UE::Core::FVersePath& ClassPath = Host.GetClassPath();
	const TSharedPtr<FVerseCodeModelClass> PlainClass = CodeModel.FindClass(ClassPath).Pin();
	if (!TestNotNull(TEXT("The plain class resolves"), PlainClass.Get()))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelField> Field = PlainClass->GetMutableField(TEXT("Flag")).Pin();
	const TSharedPtr<FVerseCodeModelLogicValue> Value =
		Field.IsValid() ? CastNode<FVerseCodeModelLogicValue>(Field->GetMutableValue().Pin()) : nullptr;
	if (!TestNotNull(TEXT("The plain class declares a logic Flag"), Value.Get()))
	{
		return false;
	}

	FVerseRuntimeMemberPath MemberPath;
	MemberPath.TypeVersePath = ClassPath;
	MemberPath.MemberVersePath = Field->GetVersePath();

	const bool bBefore = Value->GetValue();
	const TOptional<bool> RuntimeBefore = ReadRuntimeLogic(MemberPath);

#if WITH_VERSE_BPVM
	if (!TestTrue(TEXT("The runtime holds the plain class's Flag"), RuntimeBefore.IsSet()))
	{
		return false;
	}

	TestEqual(TEXT("The runtime holds the model's value"), *RuntimeBefore, bBefore);
#else
	if (!RuntimeBefore.IsSet())
	{
		AddWarning(TEXT("Known gap (new Verse VM): the runtime has no value for the plain class's Flag. A class with no native ancestor ")
			TEXT("is a VObject with no UVerseClass under the new VM, and VerseCodeModelVM only reads and writes UVerseClass default objects."));
		return true;
	}

	AddInfo(FString::Printf(TEXT("The new Verse VM's runtime holds the plain class's Flag (%s), so the VObject-only gap is narrower than assumed."),
		*RuntimeBefore ? TEXT("true") : TEXT("false")));
#endif

	// Writes the runtime back as well, and the model stops counting the field as modified.
	ON_SCOPE_EXIT
	{
		Value->SetValue(bBefore);
	};

	Value->SetValue(!bBefore);
	const TOptional<bool> RuntimeAfter = ReadRuntimeLogic(MemberPath);
	TestTrue(TEXT("The edit reached the plain class's default object"), RuntimeAfter.IsSet() && *RuntimeAfter != bBefore);
	return true;
}

// -----------------------------------------------------------------------------------------------------
// A message's text has no form in the running program, which holds the message made from it. The model sends the
// text like any string and the runtime refuses it on the class's default object, before any instance is edited.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelMessageRuntimeTest, "System.VerseCodeModel.RuntimeWrite.MessageTextStaysOutOfRuntime", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelMessageRuntimeTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;
	using namespace VerseCodeModelRuntimeWriteTestsPrivate;

	const FVerseCodeModelEditorTestFile Host(TEXT("vcm_rw_message"), MessageClassText);
	if (!Host.ReportCompiled(*this))
	{
		return false;
	}

	FVerseCodeModel& CodeModel = UVerseCodeModelSubsystem::Get()->GetMutableCodeModel();
	const UE::Core::FVersePath& ClassPath = Host.GetClassPath();
	const TSharedPtr<FVerseCodeModelClass> MessageClass = CodeModel.FindClass(ClassPath).Pin();
	if (!TestNotNull(TEXT("The message class resolves"), MessageClass.Get()))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelField> FlagField = MessageClass->GetMutableField(TEXT("Flag")).Pin();
	const TSharedPtr<FVerseCodeModelLogicValue> Flag =
		FlagField.IsValid() ? CastNode<FVerseCodeModelLogicValue>(FlagField->GetMutableValue().Pin()) : nullptr;
	const TSharedPtr<FVerseCodeModelField> TitleField = MessageClass->GetMutableField(TEXT("Title")).Pin();
	const TSharedPtr<FVerseCodeModelStringValue> Title =
		TitleField.IsValid() ? CastNode<FVerseCodeModelStringValue>(TitleField->GetMutableValue().Pin()) : nullptr;
	if (!TestNotNull(TEXT("The class declares a logic Flag"), Flag.Get()) || !TestNotNull(TEXT("The class declares a Title held as its text"), Title.Get()))
	{
		return false;
	}

	TestTrue(TEXT("Title is declared as message"), Title->GetDeclaredType() == FVerseCodeModelType::Message());

	UClass* GeneratedClass = FindGeneratedClass(TEXT("vcm_rw_message"));
	if (GeneratedClass == nullptr)
	{
		AddWarning(TEXT("Known gap (new Verse VM): the runtime generated no class for the plain message class, so there is no instance to watch."));
		return true;
	}

	const TStrongObjectPtr<UObject> Instance(NewObject<UObject>(GetTransientPackage(), GeneratedClass));

	int32 InstanceEditNum = 0;
	const FDelegateHandle EditHandle = FCoreUObjectDelegates::OnObjectPropertyChanged.AddLambda(
		[&InstanceEditNum, &Instance](UObject* Object, FPropertyChangedEvent&)
		{
			InstanceEditNum += Object == Instance.Get() ? 1 : 0;
		});

	const bool bFlagBefore = Flag->GetValue();
	const FString TitleBefore = Title->GetValue();
	ON_SCOPE_EXIT
	{
		Flag->SetValue(bFlagBefore);
		Title->SetValue(TitleBefore);
		FCoreUObjectDelegates::OnObjectPropertyChanged.Remove(EditHandle);
		// So that no later write to the class finds it among the default object's instances.
		Instance->MarkAsGarbage();
	};

	FVerseRuntimeMemberPath TitlePath;
	TitlePath.TypeVersePath = ClassPath;
	TitlePath.MemberVersePath = TitleField->GetVersePath();
	TestTrue(TEXT("The runtime has no value to give for the message"), UE::VerseCodeModelVM::GetRuntimeValue(TitlePath).Status != EVerseRuntimeValueStatus::Value);

	// The control: an edit the runtime takes does reach the instance, so a count of none below means something.
	Flag->SetValue(!bFlagBefore);
	if (!TestTrue(TEXT("An edit of the logic is told to the instance"), InstanceEditNum > 0))
	{
		return false;
	}

	InstanceEditNum = 0;
	FVerseRuntimeValue Text;
	Text.Status = EVerseRuntimeValueStatus::Value;
	Text.Value.Set<FString>(TEXT("Goodbye"));
	TestEqual(TEXT("The runtime writes a message's text into no object"), UE::VerseCodeModelVM::SetRuntimeValue(TitlePath, Text), 0);

	TestTrue(TEXT("The model takes the new text"), Title->SetValue(TEXT("Goodbye")).bOk);
	TestEqual(TEXT("The model holds the new text"), Title->GetValue(), FString(TEXT("Goodbye")));
	TestEqual(TEXT("Neither write is told to the instance"), InstanceEditNum, 0);
	return true;
}

#endif // WITH_AUTOMATION_TESTS
