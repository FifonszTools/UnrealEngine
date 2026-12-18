// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "Containers/VersePath.h"
#include "DetailsPanel/DetailsPanelNode.h"
#include "DetailsPanel/DetailsPanelTreeBuilder.h"
#include "Nodes/VerseCodeModelValue.h"
#include "Templates/SharedPointer.h"
#include "VerseCodeModel.h"
#include "VerseCodeModelTestScope.h"

// -----------------------------------------------------------------------------------------------------
// A field initialized with a call, `Tilt:rotation = MakeRotationFromYawPitchRollDegrees(45.0, 0.0, 0.0)`:
// the details panel's tree has a row under the field for each literal argument, which reads and writes
// that argument's value, and the source regenerated after an edit spells the call with the new number.
// -----------------------------------------------------------------------------------------------------

namespace DetailsPanelCallArgumentTestsPrivate
{

using UE::VerseCodeModel::Tests::FVerseCodeModelTestScope;

static const TCHAR* const CallSnippet = TEXT(R"(
	using { /UnrealEngine.com/Temporary/SpatialMath }

	dp_call_subject<public> := class:
	    Plain<public>:int = 1
	    Turn<public>:rotation = IdentityRotation()
	    Tilt<public>:rotation = MakeRotationFromYawPitchRollDegrees(45.0, 0.0, 0.0)
	    Tilts<public>:[]rotation = array{MakeRotationFromYawPitchRollDegrees(10.0, 20.0, 30.0)}
	    Spin<public>:rotation = MakeRotation(vector3{X := 0.0, Y := 0.0, Z := 1.0}, 3.0)
)");

/** The field row named Name anywhere under Node, parents before children. */
static TSharedPtr<FDetailsPanelFieldNode> FindFieldRow(const TSharedRef<FDetailsPanelNode>& Node, FName Name)
{
	if (Node->GetKind() == EDetailsPanelNodeKind::Field && StaticCastSharedRef<FDetailsPanelFieldNode>(Node)->GetName() == Name)
	{
		return StaticCastSharedRef<FDetailsPanelFieldNode>(Node);
	}

	for (const TSharedRef<FDetailsPanelNode>& Child : Node->GetChildren())
	{
		if (const TSharedPtr<FDetailsPanelFieldNode> Found = FindFieldRow(Child, Name))
		{
			return Found;
		}
	}

	return nullptr;
}

/** The float the Index-th row under Row shows; unset when that row is no call argument or holds no float. */
static TOptional<double> ReadArgument(const FDetailsPanelFieldNode& Row, int32 Index)
{
	if (!Row.GetChildren().IsValidIndex(Index) || Row.GetChildren()[Index]->GetKind() != EDetailsPanelNodeKind::Field)
	{
		return TOptional<double>();
	}

	const TSharedRef<FDetailsPanelFieldNode> Argument = StaticCastSharedRef<FDetailsPanelFieldNode>(Row.GetChildren()[Index]);
	const TSharedPtr<const FVerseCodeModelFloatValue> Float = CastNode<FVerseCodeModelFloatValue>(Argument->ResolveValue());
	return Argument->IsCallArgument() && Float.IsValid() ? TOptional<double>(Float->GetValue()) : TOptional<double>();
}

} // namespace DetailsPanelCallArgumentTestsPrivate

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FDetailsPanelCallArgumentRowsTest, "System.VerseCodeModelDebugger.DetailsPanel.CallArgumentRows", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FDetailsPanelCallArgumentRowsTest::RunTest(const FString& Parameters)
{
	using namespace DetailsPanelCallArgumentTestsPrivate;

	const FVerseCodeModelTestScope Scope = FVerseCodeModelTestScope::MakeWithNativePaths(
		CallSnippet, { TEXT("/Verse.org/Verse"), TEXT("/UnrealEngine.com/Temporary/SpatialMath") });
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const UE::Core::FVersePath ClassPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("dp_call_subject"));
	const TSharedPtr<FDetailsPanelGroupNode> Root = UE::VerseCodeModelDebugger::FDetailsPanelTreeBuilder::BuildScopeTree(Scope.GetCodeModel(), ClassPath);
	if (!TestNotNull(TEXT("The class has a details tree"), Root.Get()))
	{
		return false;
	}

	const TSharedPtr<FDetailsPanelFieldNode> Plain = FindFieldRow(Root.ToSharedRef(), TEXT("Plain"));
	const TSharedPtr<FDetailsPanelFieldNode> Turn = FindFieldRow(Root.ToSharedRef(), TEXT("Turn"));
	const TSharedPtr<FDetailsPanelFieldNode> Tilt = FindFieldRow(Root.ToSharedRef(), TEXT("Tilt"));
	const TSharedPtr<FDetailsPanelFieldNode> Tilts = FindFieldRow(Root.ToSharedRef(), TEXT("Tilts"));
	if (!TestTrue(TEXT("Every field has a row"), Plain.IsValid() && Turn.IsValid() && Tilt.IsValid() && Tilts.IsValid()))
	{
		return false;
	}

	TestTrue(TEXT("A scalar field has no row under it"), Plain->GetChildren().IsEmpty());
	TestTrue(TEXT("Nor has a call without arguments"), Turn->GetChildren().IsEmpty());

	TestEqual(TEXT("A call has a row per literal argument"), Tilt->GetChildren().Num(), 3);
	TestTrue(TEXT("The first reads the first argument"), ReadArgument(*Tilt, 0) == TOptional<double>(45.0));
	TestTrue(TEXT("The last reads the last argument"), ReadArgument(*Tilt, 2) == TOptional<double>(0.0));
	if (Tilt->GetChildren().Num() == 3)
	{
		TestTrue(TEXT("Each argument row has an identity of its own"),
			Tilt->GetChildren()[0]->GetIdentity() != Tilt->GetChildren()[1]->GetIdentity()
			&& Tilt->GetChildren()[1]->GetIdentity() != Tilt->GetChildren()[2]->GetIdentity());
	}

	// A call that is an element of an array: the element's row has the argument rows.
	const TSharedPtr<FDetailsPanelFieldNode> Element = Tilts->GetChildren().Num() == 1 && Tilts->GetChildren()[0]->GetKind() == EDetailsPanelNodeKind::Field
		? StaticCastSharedRef<FDetailsPanelFieldNode>(Tilts->GetChildren()[0]).ToSharedPtr()
		: nullptr;
	if (TestNotNull(TEXT("The array has a row for its element"), Element.Get()))
	{
		TestEqual(TEXT("A call in an array has a row per literal argument"), Element->GetChildren().Num(), 3);
		TestTrue(TEXT("Which reads that call's argument"), ReadArgument(*Element, 1) == TOptional<double>(20.0));
	}

	// An argument that is an archetype: a group, with a row per literal member under it.
	const TSharedPtr<FDetailsPanelFieldNode> Spin = FindFieldRow(Root.ToSharedRef(), TEXT("Spin"));
	if (TestNotNull(TEXT("The call with an archetype argument has a row"), Spin.Get())
		&& TestEqual(TEXT("It has a row per argument"), Spin->GetChildren().Num(), 2))
	{
		TestTrue(TEXT("The literal after the archetype reads its own value"), ReadArgument(*Spin, 1) == TOptional<double>(3.0));

		const TSharedRef<FDetailsPanelNode> AxisRow = Spin->GetChildren()[0];
		if (TestTrue(TEXT("The archetype's row is a group"), AxisRow->GetKind() == EDetailsPanelNodeKind::Group))
		{
			const FDetailsPanelGroupNode& Axis = static_cast<const FDetailsPanelGroupNode&>(*AxisRow);
			TestTrue(*FString::Printf(TEXT("Labelled with the type it instantiates: '%s'"), *Axis.GetLabel()), Axis.GetLabel().EndsWith(TEXT("vector3")));
			TestFalse(TEXT("It is no heading"), Axis.IsHeading());
			TestTrue(TEXT("Its identity is under the field's row, not the label alone"), Axis.GetIdentity().StartsWith(Spin->GetIdentity()));
			TestEqual(TEXT("It has a row per member"), Axis.GetChildren().Num(), 3);

			const TSharedPtr<FDetailsPanelFieldNode> Z = FindFieldRow(AxisRow, TEXT("Z"));
			const TSharedPtr<const FVerseCodeModelFloatValue> ZValue = Z.IsValid() ? CastNode<FVerseCodeModelFloatValue>(Z->ResolveValue()) : nullptr;
			TestTrue(TEXT("A member's row is named after the member and reads it"), ZValue.IsValid() && ZValue->GetValue() == 1.0);
		}
	}

	// An edit through the row is an edit of the call.
	if (Tilt->GetChildren().Num() == 3)
	{
		const TSharedRef<FDetailsPanelFieldNode> Yaw = StaticCastSharedRef<FDetailsPanelFieldNode>(Tilt->GetChildren()[0]);
		const TSharedPtr<FVerseCodeModelFloatValue> YawValue = CastNode<FVerseCodeModelFloatValue>(Yaw->ResolveMutableValue());
		if (TestNotNull(TEXT("The argument row gives its value to write"), YawValue.Get()))
		{
			TestTrue(TEXT("The argument is set through its row"), YawValue->SetValue(90.0).bOk);
			TestTrue(TEXT("The row reads the new value"), ReadArgument(*Tilt, 0) == TOptional<double>(90.0));
			TestTrue(TEXT("The argument row reports modified"), Yaw->IsModified());
			TestTrue(TEXT("And so does the field's row"), Tilt->IsModified());

			FString Source;
			if (Scope.RegenerateSource(*this, TEXT("dp_call_subject"), Source))
			{
				TestTrue(TEXT("The source spells the call with the new argument"),
					Source.Replace(TEXT(" "), TEXT("")).Contains(TEXT("Tilt<public>:rotation=MakeRotationFromYawPitchRollDegrees(90.0,0.0,0.0)")));
			}
		}
	}

	return true;
}

#endif // WITH_AUTOMATION_TESTS
