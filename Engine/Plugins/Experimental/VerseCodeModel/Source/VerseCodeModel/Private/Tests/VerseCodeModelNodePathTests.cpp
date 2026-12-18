// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "Misc/Optional.h"
#include "Nodes/VerseCodeModelClass.h"
#include "Nodes/VerseCodeModelExpression.h"
#include "Nodes/VerseCodeModelField.h"
#include "Nodes/VerseCodeModelFunction.h"
#include "Nodes/VerseCodeModelNode.h"
#include "Nodes/VerseCodeModelScope.h"
#include "Nodes/VerseCodeModelValue.h"
#include "Nodes/VerseCodeModelVerseModule.h"
#include "Templates/SharedPointer.h"
#include "Types/VerseCodeModelPath.h"
#include "VerseCodeModel.h"
#include "VerseCodeModelInternal.h"
#include "VerseCodeModelTestScope.h"

// Named rather than anonymous, and not shared with the sibling test files: a unity build merges these
// translation units, so a helper named the same in two of them is a redefinition.
namespace VerseCodeModelNodePathTestsPrivate
{

/** The node Path names, found from its root as a client holding only the model would. */
const FVerseCodeModelNode* ResolveNodePath(const FVerseCodeModel& CodeModel, const FVerseCodeModelNodePath& Path)
{
	const TSharedPtr<FVerseCodeModelNode> Root = CodeModel.FindDefinition(Path.RootVersePath).Pin();
	return Root.IsValid() ? Root->FindDescendant(Path) : nullptr;
}

using FTestScope = UE::VerseCodeModel::Tests::FVerseCodeModelTestScope;

/** One expected step, spelled as the test reads it: the slot or member name, the index, and the owning type's class name. */
struct FExpectedStep
{
	FString Slot;

	int32 Index = INDEX_NONE;

	/** Empty for a slot or an array element, which no class declares. */
	FString OwnerClassName;

	bool bImplied = false;
};

/**
 * Checks a node's path against the class it should root at and the steps down to it.
 *
 * @return False when the node has no path at all, so a caller can stop rather than read into it.
 */
bool TestPath(
	FAutomationTestBase& Test,
	const FTestScope& Scope,
	const FString& What,
	const FVerseCodeModelNode& Node,
	const FString& RootClassName,
	const TArray<FExpectedStep>& Steps,
	const FString& ExpectedString)
{
	const TOptional<FVerseCodeModelNodePath> Path = Node.GetNodePath();
	if (!Test.TestTrue(*FString::Printf(TEXT("%s has a path"), *What), Path.IsSet()))
	{
		return false;
	}

	Test.TestEqual(*FString::Printf(TEXT("%s: root"), *What),
		Path->RootVersePath.ToString(), FTestScope::MakeTestVersePath(RootClassName).ToString());
	Test.TestEqual(*FString::Printf(TEXT("%s: string"), *What), Path->ToString(), ExpectedString);

	if (!Test.TestEqual(*FString::Printf(TEXT("%s: step count"), *What), Path->Steps.Num(), Steps.Num()))
	{
		return true;
	}

	for (int32 Index = 0; Index < Steps.Num(); ++Index)
	{
		Test.TestEqual(*FString::Printf(TEXT("%s: step %d slot"), *What, Index), Path->Steps[Index].Slot.ToString(), Steps[Index].Slot.IsEmpty() ? FString(TEXT("None")) : Steps[Index].Slot);
		Test.TestEqual(*FString::Printf(TEXT("%s: step %d index"), *What, Index), Path->Steps[Index].Index, Steps[Index].Index);
		Test.TestEqual(*FString::Printf(TEXT("%s: step %d implied"), *What, Index), Path->Steps[Index].bImplied, Steps[Index].bImplied);

		const FString ExpectedOwner = Steps[Index].OwnerClassName.IsEmpty()
			? FString()
			: FTestScope::MakeTestVersePath(Steps[Index].OwnerClassName).ToString();
		Test.TestEqual(*FString::Printf(TEXT("%s: step %d owner"), *What, Index),
			Path->Steps[Index].OwnerTypeVersePath.ToString(), ExpectedOwner);
	}

	const FVerseCodeModel& CodeModel = Scope.GetCodeModel();
	Test.TestTrue(*FString::Printf(TEXT("%s: FindDescendant resolves the path to the node"), *What), ResolveNodePath(CodeModel, *Path) == &Node);

	// The string leaves implied steps out, so it names the node and whatever holds it through them alike: FindDescendant
	// answers with the outermost of those.
	const FVerseCodeModelNode* Named = &Node;
	for (int32 Index = Path->Steps.Num() - 1; Index >= 0 && Path->Steps[Index].bImplied && Named != nullptr; --Index)
	{
		Named = Named->GetParentNode();
	}

	const TOptional<FVerseCodeModelNodePath> Parsed = FVerseCodeModelNodePath::Parse(Path->RootVersePath, Path->ToString());
	if (Test.TestTrue(*FString::Printf(TEXT("%s: the string parses"), *What), Parsed.IsSet()))
	{
		Test.TestTrue(*FString::Printf(TEXT("%s: FindDescendant resolves the parsed string to the node it names"), *What), ResolveNodePath(CodeModel, *Parsed) == Named);
	}

	return true;
}

void TestNoPath(FAutomationTestBase& Test, const FString& What, const FVerseCodeModelNode& Node)
{
	Test.TestFalse(*FString::Printf(TEXT("%s has no path"), *What), Node.GetNodePath().IsSet());
}

const TCHAR* SubjectSnippet = TEXT(R"(
	path_part<public> := class<concrete>:
	    Count<public>:int = 2
	    Scale<public>:float = 0.5

	path_slot<public> := class<concrete>:
	    Value<public>:float = 1.0

	path_subject<public> := class:
	    Part<public>:path_part = path_part{}
	    Counts<public>:[]int = array{1, 2}
	    Slot<public>:path_slot = path_slot{}
	    Pick<public>(X:int):int = X
	    Pick<public>(X:float):float = X
	    Twice<public>(X:int):int = X * 2
)");

} // namespace VerseCodeModelNodePathTestsPrivate

// -----------------------------------------------------------------------------------------------------
// A class, a field, its value, an archetype's member, an array's element and a function each answer with the
// path down to them, the string form names the same node, and FindDescendant walks both back.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelNodePathOfExtractedNodesTest, "System.VerseCodeModel.NodePath.ExtractedNodes", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelNodePathOfExtractedNodesTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelNodePathTestsPrivate;

	const FTestScope Scope(SubjectSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Subject = Scope.FindSubjectClass(*this, TEXT("path_subject"));
	if (!Subject.IsValid())
	{
		return false;
	}

	TestPath(*this, Scope, TEXT("The class"), *Subject, TEXT("path_subject"), {}, TEXT(""));

	const TSharedPtr<const FVerseCodeModelField> PartField = Subject->GetField(TEXT("Part")).Pin();
	const TSharedPtr<const FVerseCodeModelArchetypeValue> Part =
		PartField.IsValid() ? CastNode<FVerseCodeModelArchetypeValue>(PartField->GetValue().Pin()) : nullptr;
	if (!TestNotNull(TEXT("Part is an archetype"), Part.Get()))
	{
		return false;
	}

	TestPath(*this, Scope, TEXT("Part"), *PartField, TEXT("path_subject"), { { TEXT("Part"), INDEX_NONE, TEXT("path_subject") } }, TEXT("Part"));
	TestPath(*this, Scope, TEXT("Part's value"), *Part, TEXT("path_subject"),
		{ { TEXT("Part"), INDEX_NONE, TEXT("path_subject") }, { TEXT("Value"), INDEX_NONE, FString(), true } }, TEXT("Part"));

	if (const TSharedPtr<const FVerseCodeModelValue> Count = Part->GetElementValueByName(TEXT("Count")).Pin())
	{
		TestPath(*this, Scope, TEXT("Part.Count"), *Count, TEXT("path_subject"),
			{ { TEXT("Part"), INDEX_NONE, TEXT("path_subject") }, { TEXT("Value"), INDEX_NONE, FString(), true }, { TEXT("Count"), INDEX_NONE, TEXT("path_part") } },
			TEXT("Part.Count"));
	}

	const TSharedPtr<FVerseCodeModelField> CountsField = Subject->GetMutableField(TEXT("Counts")).Pin();
	const TSharedPtr<FVerseCodeModelArrayValue> Counts =
		CountsField.IsValid() ? CastNode<FVerseCodeModelArrayValue>(CountsField->GetMutableValue().Pin()) : nullptr;
	if (!TestNotNull(TEXT("Counts is an array"), Counts.Get()))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelValue> First = Counts->GetMutableElementValue(0).Pin();
	const TSharedPtr<FVerseCodeModelValue> Second = Counts->GetMutableElementValue(1).Pin();
	if (!TestNotNull(TEXT("Counts[0]"), First.Get()) || !TestNotNull(TEXT("Counts[1]"), Second.Get()))
	{
		return false;
	}

	TestPath(*this, Scope, TEXT("Counts[1]"), *Second, TEXT("path_subject"),
		{ { TEXT("Counts"), INDEX_NONE, TEXT("path_subject") }, { TEXT("Value"), INDEX_NONE, FString(), true }, { FString(), 1 } },
		TEXT("Counts.1"));

	if (const TSharedPtr<FVerseCodeModelValue> Added = Counts->AddElement().Pin())
	{
		TestPath(*this, Scope, TEXT("An added element"), *Added, TEXT("path_subject"),
			{ { TEXT("Counts"), INDEX_NONE, TEXT("path_subject") }, { TEXT("Value"), INDEX_NONE, FString(), true }, { FString(), 2 } },
			TEXT("Counts.2"));
	}

	// Positional on purpose: the element that was second is now first, and the one taken out is nowhere.
	TestTrue(TEXT("Removes the first element"), Counts->RemoveElementAt(0).bOk);
	TestPath(*this, Scope, TEXT("Counts[1] after the removal"), *Second, TEXT("path_subject"),
		{ { TEXT("Counts"), INDEX_NONE, TEXT("path_subject") }, { TEXT("Value"), INDEX_NONE, FString(), true }, { FString(), 0 } },
		TEXT("Counts.0"));
	TestNoPath(*this, TEXT("The removed element"), *First);

	// A member spelled like the implied slot is its own step: "Slot.Value" names the float, not the archetype holding it.
	const TSharedPtr<const FVerseCodeModelField> SlotField = Subject->GetField(TEXT("Slot")).Pin();
	const TSharedPtr<const FVerseCodeModelArchetypeValue> SlotValue = SlotField.IsValid() ? CastNode<FVerseCodeModelArchetypeValue>(SlotField->GetValue().Pin()) : nullptr;
	const TSharedPtr<const FVerseCodeModelValue> ValueMember = SlotValue.IsValid() ? SlotValue->GetElementValueByName(TEXT("Value")).Pin() : nullptr;
	if (TestNotNull(TEXT("Slot.Value is a member"), ValueMember.Get()))
	{
		TestPath(*this, Scope, TEXT("Slot.Value"), *ValueMember, TEXT("path_subject"),
			{ { TEXT("Slot"), INDEX_NONE, TEXT("path_subject") }, { TEXT("Value"), INDEX_NONE, FString(), true }, { TEXT("Value"), INDEX_NONE, TEXT("path_slot") } },
			TEXT("Slot.Value"));
		const TOptional<FVerseCodeModelNodePath> Parsed = FVerseCodeModelNodePath::Parse(FTestScope::MakeTestVersePath(TEXT("path_subject")), TEXT("Slot.Value"));
		TestTrue(TEXT("The dotted string reaches the member, not the implied slot"), Parsed.IsSet() && ResolveNodePath(Scope.GetCodeModel(), *Parsed) == ValueMember.Get());
		const TOptional<FVerseCodeModelNodePath> Archetype = FVerseCodeModelNodePath::Parse(FTestScope::MakeTestVersePath(TEXT("path_subject")), TEXT("Slot"));
		TestTrue(TEXT("The field's own string names the field"), Archetype.IsSet() && ResolveNodePath(Scope.GetCodeModel(), *Archetype) == SlotField.Get());
	}

	// Overloads share a path; the signature in the step is what tells them apart, and only then does the string carry it.
	const TSharedPtr<const FVerseCodeModelFunction> PickFloat = Subject->GetFunction(TEXT("Pick"), TEXT("(:float)")).Pin();
	if (TestNotNull(TEXT("Pick(:float) is declared"), PickFloat.Get()))
	{
		const TOptional<FVerseCodeModelNodePath> Path = PickFloat->GetNodePath();
		if (TestTrue(TEXT("Pick(:float) has a path"), Path.IsSet()) && TestEqual(TEXT("Pick(:float): one step"), Path->Steps.Num(), 1))
		{
			TestEqual(TEXT("Pick(:float): signature"), Path->Steps[0].Signature, FString(TEXT("(:float)")));
			TestEqual(TEXT("Pick(:float): string"), Path->ToString(), FString(TEXT("Pick(:float)")));
			TestTrue(TEXT("Pick(:float): resolves"), ResolveNodePath(Scope.GetCodeModel(), *Path) == PickFloat.Get());
			const TOptional<FVerseCodeModelNodePath> Parsed = FVerseCodeModelNodePath::Parse(Path->RootVersePath, Path->ToString());
			TestTrue(TEXT("Pick(:float): the string parses back to the overload"), Parsed.IsSet() && ResolveNodePath(Scope.GetCodeModel(), *Parsed) == PickFloat.Get());
		}
	}

	const TSharedPtr<const FVerseCodeModelFunction> Twice = Subject->GetFunction(TEXT("Twice")).Pin();
	if (TestNotNull(TEXT("Twice is declared"), Twice.Get()))
	{
		TestPath(*this, Scope, TEXT("Twice"), *Twice, TEXT("path_subject"), { { TEXT("Twice"), INDEX_NONE, TEXT("path_subject") } }, TEXT("Twice"));

		const TSharedPtr<const FVerseCodeModelBlockExpr> Body = Twice->GetBody().Pin();
		if (TestNotNull(TEXT("Twice has a body tree"), Body.Get()))
		{
			TestPath(*this, Scope, TEXT("Twice's body"), *Body, TEXT("path_subject"),
				{ { TEXT("Twice"), INDEX_NONE, TEXT("path_subject") }, { TEXT("Body"), INDEX_NONE, FString(), true } }, TEXT("Twice"));
			if (TestEqual(TEXT("Twice's body has one statement"), Body->GetStatements().Num(), 1))
			{
				TestPath(*this, Scope, TEXT("Twice's expression"), *Body->GetStatements()[0].Pin(), TEXT("path_subject"),
					{ { TEXT("Twice"), INDEX_NONE, TEXT("path_subject") }, { TEXT("Body"), INDEX_NONE, FString(), true }, { FString(), 0 } }, TEXT("Twice.0"));
			}
		}
	}

	return true;
}

// -----------------------------------------------------------------------------------------------------
// Values no class reaches have no path: prototypes, copies, and a value a field has let go of.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelNodePathOfUnattachedValuesTest, "System.VerseCodeModel.NodePath.UnattachedValues", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelNodePathOfUnattachedValuesTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelNodePathTestsPrivate;

	const FTestScope Scope(SubjectSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Subject = Scope.FindSubjectClass(*this, TEXT("path_subject"));
	if (!Subject.IsValid())
	{
		return false;
	}

	TestNoPath(*this, TEXT("A value made by hand"), *FVerseCodeModelValue::Make<FVerseCodeModelIntValue>(3));

	const TSharedPtr<FVerseCodeModelValue> Prototype =
		Scope.GetCodeModel().MakeValueForClass(FTestScope::MakeTestVersePath(TEXT("path_part")));
	if (TestNotNull(TEXT("Archetype prototype"), Prototype.Get()))
	{
		TestNoPath(*this, TEXT("An archetype made for a class"), *Prototype);

		const FVerseCodeModelArchetypeValue* Archetype = CastNode<FVerseCodeModelArchetypeValue>(Prototype.Get());
		const TSharedPtr<const FVerseCodeModelValue> Count = Archetype != nullptr ? Archetype->GetElementValueByName(TEXT("Count")).Pin() : nullptr;
		if (TestNotNull(TEXT("The prototype has a Count member"), Count.Get()))
		{
			TestNoPath(*this, TEXT("A member of an unattached archetype"), *Count);
		}
	}

	const TSharedPtr<FVerseCodeModelField> PartField = Subject->GetMutableField(TEXT("Part")).Pin();
	const TSharedPtr<FVerseCodeModelValue> Part = PartField.IsValid() ? PartField->GetMutableValue().Pin() : nullptr;
	if (!TestNotNull(TEXT("Part value"), Part.Get()))
	{
		return false;
	}

	TestNoPath(*this, TEXT("A copy of a field's value"), *FVerseCodeModelDefaultValue(Part.ToSharedRef()).MakeInstance());

	// Retyping hands the field a new value; the one it held is still alive here but belongs to nothing.
	if (TestTrue(TEXT("Retypes Part to an int"), PartField->ChangeType(FVerseCodeModelValue::Make<FVerseCodeModelIntValue>(0))))
	{
		TestNoPath(*this, TEXT("The value Part let go of"), *Part);

		if (const TSharedPtr<const FVerseCodeModelValue> NewValue = PartField->GetValue().Pin())
		{
			TestPath(*this, Scope, TEXT("Part's new value"), *NewValue, TEXT("path_subject"),
				{ { TEXT("Part"), INDEX_NONE, TEXT("path_subject") }, { TEXT("Value"), INDEX_NONE, FString(), true } }, TEXT("Part"));
		}
	}

	// A field taken out of its class keeps its value, which no longer has a class to be addressed from.
	const TWeakPtr<const FVerseCodeModelField> AddedField =
		Subject->AddField(TEXT("Added"), FVerseCodeModelValue::Make<FVerseCodeModelLogicValue>(true)).Node;
	const TSharedPtr<const FVerseCodeModelField> PinnedAdded = AddedField.Pin();
	if (TestNotNull(TEXT("Added field"), PinnedAdded.Get()))
	{
		const TSharedPtr<const FVerseCodeModelValue> AddedValue = PinnedAdded->GetValue().Pin();
		TestPath(*this, Scope, TEXT("Added"), *AddedValue, TEXT("path_subject"),
			{ { TEXT("Added"), INDEX_NONE, TEXT("path_subject") }, { TEXT("Value"), INDEX_NONE, FString(), true } }, TEXT("Added"));

		TestTrue(TEXT("Removes the added field"), Subject->RemoveField(TEXT("Added")).bOk);
		TestNoPath(*this, TEXT("The removed field's value"), *AddedValue);
		TestNoPath(*this, TEXT("The removed field"), *PinnedAdded);
	}

	return true;
}

// -----------------------------------------------------------------------------------------------------
// An inherited field roots at the class that declares it; its override, at the class that asked for one. The
// member step names the declaring class either way, which is what tells two inherited members of one name apart.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelNodePathOfOverrideTest, "System.VerseCodeModel.NodePath.Override", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelNodePathOfOverrideTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelNodePathTestsPrivate;

	const FTestScope Scope(TEXT(R"(
		path_point<public> := class<concrete>:
		    X<public>:int = 0

		path_base<public> := class<concrete>:
		    Origin<public>:path_point = path_point{ X := 1 }

		path_derived<public> := class(path_base):
		    Extra<public>:int = 0
	)"));

	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Derived = Scope.FindSubjectClass(*this, TEXT("path_derived"));
	if (!Derived.IsValid())
	{
		return false;
	}

	const TSharedPtr<const FVerseCodeModelField> Inherited = Derived->GetField(TEXT("Origin")).Pin();
	const TSharedPtr<const FVerseCodeModelValue> InheritedValue = Inherited.IsValid() ? Inherited->GetValue().Pin() : nullptr;
	if (!TestNotNull(TEXT("Inherited Origin"), InheritedValue.Get()))
	{
		return false;
	}

	TestPath(*this, Scope, TEXT("Inherited Origin"), *InheritedValue, TEXT("path_base"),
		{ { TEXT("Origin"), INDEX_NONE, TEXT("path_base") }, { TEXT("Value"), INDEX_NONE, FString(), true } }, TEXT("Origin"));

	// Read through the derived class, the inherited member is found by the same string.
	const FVerseCodeModel& CodeModel = Scope.GetCodeModel();
	const TOptional<FVerseCodeModelNodePath> ThroughDerived = FVerseCodeModelNodePath::Parse(FTestScope::MakeTestVersePath(TEXT("path_derived")), TEXT("Origin.X"));
	if (TestTrue(TEXT("Origin.X parses"), ThroughDerived.IsSet()))
	{
		const FVerseCodeModelNode* X = ResolveNodePath(CodeModel, *ThroughDerived);
		TestTrue(TEXT("Origin.X resolves through the derived class to the base's value"),
			X != nullptr && X->GetNodeKind() == EVerseCodeModelNodeKind::Int && X->GetOwningClass() != nullptr && X->GetOwningClass()->GetVersePath() == FTestScope::MakeTestVersePath(TEXT("path_base")));
	}

	if (!TestTrue(TEXT("Overrides Origin"), Derived->RequestFieldOverride(TEXT("Origin")).IsValid()))
	{
		return false;
	}

	const TSharedPtr<const FVerseCodeModelField> Override = Derived->GetField(TEXT("Origin")).Pin();
	const TSharedPtr<const FVerseCodeModelArchetypeValue> OverrideValue =
		Override.IsValid() ? CastNode<FVerseCodeModelArchetypeValue>(Override->GetValue().Pin()) : nullptr;
	if (!TestNotNull(TEXT("Override Origin"), OverrideValue.Get()))
	{
		return false;
	}

	// The override is path_derived's own declaration, as the compiler names it once the override is built.
	TestPath(*this, Scope, TEXT("Override Origin"), *OverrideValue, TEXT("path_derived"),
		{ { TEXT("Origin"), INDEX_NONE, TEXT("path_derived") }, { TEXT("Value"), INDEX_NONE, FString(), true } }, TEXT("Origin"));

	if (const TSharedPtr<const FVerseCodeModelValue> X = OverrideValue->GetElementValueByName(TEXT("X")).Pin())
	{
		TestPath(*this, Scope, TEXT("Override Origin.X"), *X, TEXT("path_derived"),
			{ { TEXT("Origin"), INDEX_NONE, TEXT("path_derived") }, { TEXT("Value"), INDEX_NONE, FString(), true }, { TEXT("X"), INDEX_NONE, TEXT("path_point") } },
			TEXT("Origin.X"));
	}

	// The base's own value was copied, not taken: it still answers from the base.
	TestPath(*this, Scope, TEXT("Inherited Origin after the override"), *InheritedValue, TEXT("path_base"),
		{ { TEXT("Origin"), INDEX_NONE, TEXT("path_base") }, { TEXT("Value"), INDEX_NONE, FString(), true } }, TEXT("Origin"));

	if (TestTrue(TEXT("Drops the pending override"), Derived->ClearFieldOverride(TEXT("Origin")).IsValid()))
	{
		TestNoPath(*this, TEXT("The dropped override's value"), *OverrideValue);
	}

	return true;
}

// -----------------------------------------------------------------------------------------------------
// The dotted string: what parses, what does not, and that a signature's own dots stay inside it.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelNodePathParseTest, "System.VerseCodeModel.NodePath.Parse", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelNodePathParseTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelNodePathTestsPrivate;

	const UE::Core::FVersePath Root = FTestScope::MakeTestVersePath(TEXT("path_subject"));

	const TOptional<FVerseCodeModelNodePath> Simple = FVerseCodeModelNodePath::Parse(Root, TEXT("OnReceive.1.Then.0"));
	if (TestTrue(TEXT("A dotted path parses"), Simple.IsSet()) && TestEqual(TEXT("Four steps"), Simple->Steps.Num(), 4))
	{
		TestEqual(TEXT("A word is a slot"), Simple->Steps[0].Slot.ToString(), FString(TEXT("OnReceive")));
		TestEqual(TEXT("A number is a position"), Simple->Steps[1].Index, 1);
		TestFalse(TEXT("A position has no slot"), Simple->Steps[1].Slot != NAME_None);
		TestEqual(TEXT("Then is a slot"), Simple->Steps[2].Slot.ToString(), FString(TEXT("Then")));
		TestEqual(TEXT("The string comes back"), Simple->ToString(), FString(TEXT("OnReceive.1.Then.0")));
	}

	const TOptional<FVerseCodeModelNodePath> Signed = FVerseCodeModelNodePath::Parse(Root, TEXT("Pick(:(/Verse.org/Simulation:)agent).Body"));
	if (TestTrue(TEXT("A signature with dots parses"), Signed.IsSet()) && TestEqual(TEXT("Two steps"), Signed->Steps.Num(), 2))
	{
		TestEqual(TEXT("The name"), Signed->Steps[0].Slot.ToString(), FString(TEXT("Pick")));
		TestEqual(TEXT("The signature, dots included"), Signed->Steps[0].Signature, FString(TEXT("(:(/Verse.org/Simulation:)agent)")));
		TestEqual(TEXT("The slot after it"), Signed->Steps[1].Slot.ToString(), FString(TEXT("Body")));
	}

	TestFalse(TEXT("An empty step is refused"), FVerseCodeModelNodePath::Parse(Root, TEXT("A..B")).IsSet());
	TestFalse(TEXT("A non-canonical index is refused"), FVerseCodeModelNodePath::Parse(Root, TEXT("Counts.01")).IsSet());
	TestFalse(TEXT("An unbalanced signature is refused"), FVerseCodeModelNodePath::Parse(Root, TEXT("Pick(:int")).IsSet());
	TestFalse(TEXT("An empty root is refused"), FVerseCodeModelNodePath::Parse(UE::Core::FVersePath(), TEXT("A")).IsSet());

	const TOptional<FVerseCodeModelNodePath> Empty = FVerseCodeModelNodePath::Parse(Root, TEXT(""));
	TestTrue(TEXT("An empty string names the root itself"), Empty.IsSet() && Empty->Steps.IsEmpty());

	return true;
}


// -----------------------------------------------------------------------------------------------------
// A rename changes the field's step, so its path and string; the runtime member it writes to keeps the declaring
// path, which is what the running program still holds the member under until a build.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelNodePathOfRenamedFieldTest, "System.VerseCodeModel.NodePath.RenamedField", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelNodePathOfRenamedFieldTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelNodePathTestsPrivate;

	const FTestScope Scope(SubjectSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Subject = Scope.FindSubjectClass(*this, TEXT("path_subject"));
	if (!Subject.IsValid())
	{
		return false;
	}

	const TSharedPtr<const FVerseCodeModelField> PartField = Subject->GetField(TEXT("Part")).Pin();
	const TSharedPtr<const FVerseCodeModelArchetypeValue> Part = PartField.IsValid() ? CastNode<FVerseCodeModelArchetypeValue>(PartField->GetValue().Pin()) : nullptr;
	const TSharedPtr<const FVerseCodeModelValue> Count = Part.IsValid() ? Part->GetElementValueByName(TEXT("Count")).Pin() : nullptr;
	if (!TestNotNull(TEXT("Part.Count"), Count.Get()) || !TestTrue(TEXT("Renames Part"), Subject->RenameField(TEXT("Part"), TEXT("Piece")).bOk))
	{
		return false;
	}

	TestPath(*this, Scope, TEXT("Piece.Count"), *Count, TEXT("path_subject"),
		{ { TEXT("Piece"), INDEX_NONE, TEXT("path_subject") }, { TEXT("Value"), INDEX_NONE, FString(), true }, { TEXT("Count"), INDEX_NONE, TEXT("path_part") } },
		TEXT("Piece.Count"));

	const TOptional<FVerseRuntimeMemberPath> MemberPath = UE::VerseCodeModel::Private::ToRuntimeMemberPath(*Count);
	if (TestTrue(TEXT("The renamed field's member still reaches the runtime"), MemberPath.IsSet()))
	{
		TestEqual(TEXT("Under the class"), MemberPath->TypeVersePath.ToString(), FTestScope::MakeTestVersePath(TEXT("path_subject")).ToString());
		TestEqual(TEXT("By the field's declaring path, not its new name"), MemberPath->MemberVersePath.ToString(), FTestScope::MakeTestVersePath(TEXT("path_subject/Part")).ToString());
		TestTrue(TEXT("Then the archetype member"), MemberPath->Steps.Num() == 1 && MemberPath->Steps[0].Name == FName(TEXT("Count"))
			&& MemberPath->Steps[0].OwnerTypeVersePath == FTestScope::MakeTestVersePath(TEXT("path_part")));
	}

	const TSharedPtr<FVerseCodeModelField> CountsField = Subject->GetMutableField(TEXT("Counts")).Pin();
	const TSharedPtr<FVerseCodeModelArrayValue> Counts = CountsField.IsValid() ? CastNode<FVerseCodeModelArrayValue>(CountsField->GetMutableValue().Pin()) : nullptr;
	const TSharedPtr<const FVerseCodeModelValue> Element = Counts.IsValid() ? Counts->GetElementValue(0).Pin() : nullptr;
	if (TestNotNull(TEXT("Counts[0]"), Element.Get()))
	{
		TestFalse(TEXT("An array element has no runtime member"), UE::VerseCodeModel::Private::ToRuntimeMemberPath(*Element).IsSet());
	}

	return true;
}

// -----------------------------------------------------------------------------------------------------
// A declaration no build has seen, an added field or a requested override, has no runtime member: nothing under it
// writes to the running program until its save and build.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelNodePathOfUnbuiltDeclarationsTest, "System.VerseCodeModel.NodePath.UnbuiltDeclarations", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelNodePathOfUnbuiltDeclarationsTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelNodePathTestsPrivate;
	using UE::VerseCodeModel::Private::ToRuntimeMemberPath;

	const FTestScope Scope(TEXT(R"(
		path_unbuilt_part<public> := class<concrete>:
		    Count<public>:int = 2

		path_unbuilt_base<public> := class:
		    Part<public>:path_unbuilt_part = path_unbuilt_part{}
		    Plain<public>:int = 1

		path_unbuilt_subject<public> := class(path_unbuilt_base):
		    Own<public>:int = 3
	)"));
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Subject = Scope.FindSubjectClass(*this, TEXT("path_unbuilt_subject"));
	if (!Subject.IsValid())
	{
		return false;
	}

	const TSharedPtr<const FVerseCodeModelValue> Own = ResolveMutableValueAs<FVerseCodeModelValue>(Subject->GetMutableField(TEXT("Own")));
	if (TestNotNull(TEXT("Own"), Own.Get()))
	{
		TestTrue(TEXT("A declared field's value reaches the runtime"), ToRuntimeMemberPath(*Own).IsSet());
	}

	const TSharedPtr<const FVerseCodeModelValue> Plain = ResolveMutableValueAs<FVerseCodeModelValue>(Subject->RequestFieldOverride(TEXT("Plain")).Node);
	if (TestNotNull(TEXT("The requested override of Plain"), Plain.Get()))
	{
		TestFalse(TEXT("A requested override's value does not reach the runtime"), ToRuntimeMemberPath(*Plain).IsSet());
	}

	const TSharedPtr<FVerseCodeModelArchetypeValue> Part = ResolveMutableValueAs<FVerseCodeModelArchetypeValue>(Subject->RequestFieldOverride(TEXT("Part")).Node);
	const TSharedPtr<const FVerseCodeModelValue> Count = Part.IsValid() ? Part->GetElementValueByName(TEXT("Count")).Pin() : nullptr;
	if (TestNotNull(TEXT("Part.Count under the requested override of Part"), Count.Get()))
	{
		TestFalse(TEXT("A member nested under a requested override does not reach the runtime"), ToRuntimeMemberPath(*Count).IsSet());
	}

	const TSharedPtr<const FVerseCodeModelValue> Added = ResolveMutableValueAs<FVerseCodeModelValue>(Subject->AddField(TEXT("Added"), FVerseCodeModelValue::Make<FVerseCodeModelIntValue>(5)).Node);
	if (TestNotNull(TEXT("The added field"), Added.Get()))
	{
		TestFalse(TEXT("An added field's value does not reach the runtime"), ToRuntimeMemberPath(*Added).IsSet());
	}

	return true;
}

// -----------------------------------------------------------------------------------------------------
// A class and an interface it implements both declaring one name: the step's owner picks the member, whichever the
// inheritance walk lists first.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelNodePathOfDuplicateInheritedNameTest, "System.VerseCodeModel.NodePath.DuplicateInheritedName", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelNodePathOfDuplicateInheritedNameTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelNodePathTestsPrivate;

	const FTestScope Scope(TEXT(R"(
		path_dup_base<public> := class<concrete>:
		    Shared<public>:int = 1

		path_dup_contract<public> := interface:
		    Shared<public>:string = "from interface"

		path_dup_both<public> := class<concrete>(path_dup_base, path_dup_contract):
		    Own<public>:logic = true
	)"));

	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	if (!Scope.FindSubjectClass(*this, TEXT("path_dup_both")).IsValid())
	{
		return false;
	}

	const FVerseCodeModel& CodeModel = Scope.GetCodeModel();
	for (const TCHAR* Owner : { TEXT("path_dup_base"), TEXT("path_dup_contract") })
	{
		FVerseCodeModelNodePath Path;
		Path.RootVersePath = FTestScope::MakeTestVersePath(TEXT("path_dup_both"));
		FVerseCodeModelNodeStep& Step = Path.Steps.AddDefaulted_GetRef();
		Step.Slot = FName(TEXT("Shared"));
		Step.OwnerTypeVersePath = FTestScope::MakeTestVersePath(Owner);

		const FVerseCodeModelField* Found = CastNode<FVerseCodeModelField>(ResolveNodePath(CodeModel, Path));
		TestTrue(*FString::Printf(TEXT("Shared owned by %s resolves to that declaration"), Owner),
			Found != nullptr && GetVersePathParent(Found->GetVersePath()) == FTestScope::MakeTestVersePath(Owner));
	}

	return true;
}

// -----------------------------------------------------------------------------------------------------
// FindDescendant finds what a path names from any node above it: the root, a field, a field's value whose own path
// holds the implied slot a dotted string leaves out, an inherited field reached through a subclass's path, and a
// module, though node paths start at the class. Nothing that is not under the node, and nothing from a detached one.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelNodePathFindDescendantTest, "System.VerseCodeModel.NodePath.FindDescendant", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelNodePathFindDescendantTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelNodePathTestsPrivate;

	const FTestScope Scope(TEXT(R"(
		fd_color<public> := class<concrete>:
		    R<public>:float = 1.0

		fd_c<public> := class:
		    Tint<public>:fd_color = fd_color{}
		    Run<public>():int = 1

		fd_d<public> := class(fd_c):
		    Extra<public>:int = 0

		fd_m<public> := module:
		    fd_k<public> := class:
		        V<public>:int = 0
	)"));
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const FVerseCodeModel& CodeModel = Scope.GetCodeModel();
	const TSharedPtr<FVerseCodeModelClass> C = Scope.FindSubjectClass(*this, TEXT("fd_c"));
	if (!C.IsValid())
	{
		return false;
	}

	const auto ParseAt = [](const TCHAR* Root, const TCHAR* Text) { return FVerseCodeModelNodePath::Parse(FTestScope::MakeTestVersePath(Root), Text); };

	const TSharedPtr<const FVerseCodeModelField> Tint = C->GetField(TEXT("Tint")).Pin();
	const TSharedPtr<const FVerseCodeModelArchetypeValue> TintValue = Tint.IsValid() ? CastNode<FVerseCodeModelArchetypeValue>(Tint->GetValue().Pin()) : nullptr;
	const TSharedPtr<const FVerseCodeModelValue> R = TintValue.IsValid() ? TintValue->GetElementValueByName(TEXT("R")).Pin() : nullptr;
	const TOptional<FVerseCodeModelNodePath> TintR = ParseAt(TEXT("fd_c"), TEXT("Tint.R"));
	if (!TestNotNull(TEXT("Tint.R"), R.Get()) || !TestTrue(TEXT("Tint.R parses"), TintR.IsSet()))
	{
		return false;
	}

	TestTrue(TEXT("From the class"), C->FindDescendant(*TintR) == R.Get());
	TestTrue(TEXT("From the field"), Tint->FindDescendant(*TintR) == R.Get());
	TestTrue(TEXT("From the field's value, whose own path holds the implied slot"), TintValue->FindDescendant(*TintR) == R.Get());
	TestTrue(TEXT("The mutable variant finds the same node"), C->FindMutableDescendant(*TintR) == R.Get());

	if (const TOptional<FVerseCodeModelNodePath> ThroughDerived = ParseAt(TEXT("fd_d"), TEXT("Tint.R")); TestTrue(TEXT("Tint.R through fd_d parses"), ThroughDerived.IsSet()))
	{
		TestTrue(TEXT("From the inherited field, by a path through the subclass"), Tint->FindDescendant(*ThroughDerived) == R.Get());

		// The inherited node's ancestors are fd_c's, so fd_d is only on the walk.
		const TSharedPtr<FVerseCodeModelClass> D = Scope.FindSubjectClass(*this, TEXT("fd_d"));
		TestTrue(TEXT("From the subclass the path starts at"), D.IsValid() && D->FindDescendant(*ThroughDerived) == R.Get());
	}

	const TSharedPtr<FVerseCodeModelVerseModule> Module = CodeModel.FindModule(FTestScope::MakeTestVersePath(TEXT("fd_m"))).Pin();
	const TSharedPtr<FVerseCodeModelClass> K = CodeModel.FindClass(FTestScope::MakeTestVersePath(TEXT("fd_m/fd_k"))).Pin();
	const TSharedPtr<const FVerseCodeModelField> V = K.IsValid() ? K->GetField(TEXT("V")).Pin() : nullptr;
	const TOptional<FVerseCodeModelNodePath> KV = ParseAt(TEXT("fd_m/fd_k"), TEXT("V"));
	if (TestNotNull(TEXT("fd_m"), Module.Get()) && TestNotNull(TEXT("fd_k.V"), V.Get()) && TestTrue(TEXT("fd_k: V parses"), KV.IsSet()))
	{
		TestTrue(TEXT("From the module, though node paths start at the class"), Module->FindDescendant(*KV) == V.Get());
	}

	if (const TOptional<FVerseCodeModelNodePath> Run = ParseAt(TEXT("fd_c"), TEXT("Run")); TestTrue(TEXT("Run parses"), Run.IsSet()))
	{
		TestNull(TEXT("Not from a field it is not under"), Tint->FindDescendant(*Run));
	}

	const TSharedRef<FVerseCodeModelIntValue> Detached = FVerseCodeModelValue::Make<FVerseCodeModelIntValue>(1);
	TestNull(TEXT("Not from a detached value"), Detached->FindDescendant(*TintR));

	if (const TOptional<FVerseCodeModelNodePath> Own = C->GetNodePath(); TestTrue(TEXT("The class has a path"), Own.IsSet()))
	{
		TestTrue(TEXT("A node finds itself"), C->FindDescendant(*Own) == C.Get());
	}

	return true;
}

// -----------------------------------------------------------------------------------------------------
// Every node in a module's or a class's tree answers with the model that made it, however deep; a detached node and
// a node its class let go of answer with none.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelNodeCodeModelTest, "System.VerseCodeModel.NodePath.CodeModel", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelNodeCodeModelTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelNodePathTestsPrivate;

	const FTestScope Scope(TEXT(R"(
		cm_color<public> := class<concrete>:
		    R<public>:float = 1.0

		cm_c<public> := class:
		    Tint<public>:cm_color = cm_color{}
		    Run<public>():int = 1

		cm_m<public> := module:
		    cm_k<public> := class:
		        V<public>:int = 0
	)"));
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
	const TSharedPtr<FVerseCodeModelClass> C = Scope.FindSubjectClass(*this, TEXT("cm_c"));
	if (!C.IsValid())
	{
		return false;
	}

	TestTrue(TEXT("A class"), C->GetCodeModel() == &CodeModel);
	TestTrue(TEXT("A class, mutable"), C->GetMutableCodeModel() == &CodeModel);

	const TSharedPtr<FVerseCodeModelField> Tint = C->GetMutableField(TEXT("Tint")).Pin();
	const TSharedPtr<FVerseCodeModelArchetypeValue> TintValue = Tint.IsValid() ? CastNode<FVerseCodeModelArchetypeValue>(Tint->GetMutableValue().Pin()) : nullptr;
	const TSharedPtr<const FVerseCodeModelValue> R = TintValue.IsValid() ? TintValue->GetElementValueByName(TEXT("R")).Pin() : nullptr;
	if (TestNotNull(TEXT("Tint.R"), R.Get()))
	{
		TestTrue(TEXT("A field"), Tint->GetCodeModel() == &CodeModel);
		TestTrue(TEXT("A field's value"), TintValue->GetCodeModel() == &CodeModel);
		TestTrue(TEXT("A field's value, mutable"), TintValue->GetMutableCodeModel() == &CodeModel);
		TestTrue(TEXT("An archetype's member"), R->GetCodeModel() == &CodeModel);
	}

	const TSharedPtr<const FVerseCodeModelFunction> Run = C->GetFunction(TEXT("Run")).Pin();
	const TSharedPtr<const FVerseCodeModelBlockExpr> Body = Run.IsValid() ? Run->GetBody().Pin() : nullptr;
	if (TestNotNull(TEXT("Run's body"), Body.Get()))
	{
		TestTrue(TEXT("A function"), Run->GetCodeModel() == &CodeModel);
		TestTrue(TEXT("A function's body"), Body->GetCodeModel() == &CodeModel);

		const TArray<TWeakPtr<const FVerseCodeModelExpr>> Statements = Body->GetStatements();
		const TSharedPtr<const FVerseCodeModelExpr> Statement = Statements.Num() > 0 ? Statements[0].Pin() : nullptr;
		if (TestNotNull(TEXT("Run's statement"), Statement.Get()))
		{
			TestTrue(TEXT("An expression in a body"), Statement->GetCodeModel() == &CodeModel);
		}
	}

	const TSharedPtr<FVerseCodeModelVerseModule> Module = CodeModel.FindModule(FTestScope::MakeTestVersePath(TEXT("cm_m"))).Pin();
	const TSharedPtr<FVerseCodeModelClass> K = CodeModel.FindClass(FTestScope::MakeTestVersePath(TEXT("cm_m/cm_k"))).Pin();
	const TSharedPtr<const FVerseCodeModelField> V = K.IsValid() ? K->GetField(TEXT("V")).Pin() : nullptr;
	if (TestNotNull(TEXT("cm_m"), Module.Get()) && TestNotNull(TEXT("cm_k.V"), V.Get()))
	{
		TestTrue(TEXT("A module"), Module->GetCodeModel() == &CodeModel);
		TestTrue(TEXT("A module, mutable"), Module->GetMutableCodeModel() == &CodeModel);
		TestTrue(TEXT("A field of a class in a module"), V->GetCodeModel() == &CodeModel);
	}

	TestNull(TEXT("A value made by hand"), FVerseCodeModelValue::Make<FVerseCodeModelIntValue>(1)->GetCodeModel());

	const TSharedPtr<const FVerseCodeModelField> Added = C->AddField(TEXT("Added"), FVerseCodeModelValue::Make<FVerseCodeModelLogicValue>(true)).Pin();
	const TSharedPtr<const FVerseCodeModelValue> AddedValue = Added.IsValid() ? Added->GetValue().Pin() : nullptr;
	if (TestNotNull(TEXT("Added's value"), AddedValue.Get()))
	{
		TestTrue(TEXT("An added field's value"), AddedValue->GetCodeModel() == &CodeModel);

		TestTrue(TEXT("Removes the added field"), C->RemoveField(TEXT("Added")).bOk);
		TestNull(TEXT("The removed field"), Added->GetCodeModel());
		TestNull(TEXT("The removed field's value"), AddedValue->GetCodeModel());
	}

	return true;
}

// -----------------------------------------------------------------------------------------------------
// A module and a class are scopes and nothing else is; every node in a scope's tree answers with the nearest one, and
// a class's parent is the module its path names.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelNodeOwningScopeTest, "System.VerseCodeModel.NodePath.OwningScope", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelNodeOwningScopeTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelNodePathTestsPrivate;

	const FTestScope Scope(TEXT(R"(
		os_color<public> := class<concrete>:
		    R<public>:float = 1.0

		os_c<public> := class:
		    Tint<public>:os_color = os_color{}
		    Run<public>():int = 1

		os_m<public> := module:
		    os_k<public> := class:
		        V<public>:int = 0
	)"));
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const FVerseCodeModel& CodeModel = Scope.GetCodeModel();
	const TSharedPtr<FVerseCodeModelClass> C = Scope.FindSubjectClass(*this, TEXT("os_c"));
	if (!C.IsValid())
	{
		return false;
	}

	TestTrue(TEXT("A class is a scope"), CastNode<FVerseCodeModelScope>(C.Get()) == C.Get());
	TestTrue(TEXT("A class is its own scope"), C->GetOwningScope() == C.Get());
	TestTrue(TEXT("A class's scope path is its Verse path"), C->GetOwningScope()->GetVersePath() == FTestScope::MakeTestVersePath(TEXT("os_c")));

	const TSharedPtr<const FVerseCodeModelField> Tint = C->GetField(TEXT("Tint")).Pin();
	const TSharedPtr<const FVerseCodeModelArchetypeValue> TintValue = Tint.IsValid() ? CastNode<FVerseCodeModelArchetypeValue>(Tint->GetValue().Pin()) : nullptr;
	const TSharedPtr<const FVerseCodeModelValue> R = TintValue.IsValid() ? TintValue->GetElementValueByName(TEXT("R")).Pin() : nullptr;
	if (TestNotNull(TEXT("Tint.R"), R.Get()))
	{
		TestNull(TEXT("A field is not a scope"), CastNode<FVerseCodeModelScope>(Tint.Get()));
		TestTrue(TEXT("A field's scope is its class"), Tint->GetOwningScope() == C.Get());
		TestTrue(TEXT("An archetype member's scope is the class of its field"), R->GetOwningScope() == C.Get());
	}

	const TSharedPtr<const FVerseCodeModelFunction> Run = C->GetFunction(TEXT("Run")).Pin();
	const TSharedPtr<const FVerseCodeModelBlockExpr> Body = Run.IsValid() ? Run->GetBody().Pin() : nullptr;
	if (TestNotNull(TEXT("Run's body"), Body.Get()))
	{
		TestNull(TEXT("A function is not a scope node"), CastNode<FVerseCodeModelScope>(Run.Get()));
		TestNull(TEXT("A body is not a scope node"), CastNode<FVerseCodeModelScope>(Body.Get()));
		TestTrue(TEXT("A function's scope is its class"), Run->GetOwningScope() == C.Get());
		TestTrue(TEXT("A body's scope is the class of its function"), Body->GetOwningScope() == C.Get());
	}

	const TSharedPtr<FVerseCodeModelVerseModule> Module = CodeModel.FindModule(FTestScope::MakeTestVersePath(TEXT("os_m"))).Pin();
	const TSharedPtr<FVerseCodeModelClass> K = CodeModel.FindClass(FTestScope::MakeTestVersePath(TEXT("os_m/os_k"))).Pin();
	const TSharedPtr<const FVerseCodeModelField> V = K.IsValid() ? K->GetField(TEXT("V")).Pin() : nullptr;
	if (TestNotNull(TEXT("os_m"), Module.Get()) && TestNotNull(TEXT("os_k.V"), V.Get()))
	{
		TestTrue(TEXT("A module is a scope"), CastNode<FVerseCodeModelScope>(Module.Get()) == Module.Get());
		TestTrue(TEXT("A module is its own scope"), Module->GetOwningScope() == Module.Get());
		TestNull(TEXT("A module has no owning class"), Module->GetOwningClass());
		TestTrue(TEXT("A module's scope path is its Verse path"), Module->GetVersePath() == FTestScope::MakeTestVersePath(TEXT("os_m")));

		TestTrue(TEXT("A class in a module is its own scope, not the module"), K->GetOwningScope() == K.Get());
		TestTrue(TEXT("A field of a class in a module has the class as scope"), V->GetOwningScope() == K.Get());
		TestTrue(TEXT("A field of a class in a module has the class as owning class"), V->GetOwningClass() == K.Get());

		const FVerseCodeModelScope* KParent = CastNode<FVerseCodeModelScope>(K->GetParentNode());
		TestTrue(TEXT("A class's parent is the module its path names"), KParent != nullptr && KParent->GetVersePath() == Module->GetVersePath());
	}

	TestNull(TEXT("A value made by hand has no scope"), FVerseCodeModelValue::Make<FVerseCodeModelIntValue>(1)->GetOwningScope());

	const TSharedPtr<const FVerseCodeModelField> Added = C->AddField(TEXT("Added"), FVerseCodeModelValue::Make<FVerseCodeModelLogicValue>(true)).Pin();
	if (TestNotNull(TEXT("Added"), Added.Get()))
	{
		TestTrue(TEXT("An added field's scope is its class"), Added->GetOwningScope() == C.Get());
		TestTrue(TEXT("Removes the added field"), C->RemoveField(TEXT("Added")).bOk);
		TestNull(TEXT("A removed field has no scope"), Added->GetOwningScope());
	}

	return true;
}

#endif // WITH_AUTOMATION_TESTS
