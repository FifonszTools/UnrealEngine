// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Containers/UnrealString.h"
#include "Containers/VersePath.h"
#include "Misc/Optional.h"
#include "Nodes/VerseCodeModelAttribute.h"
#include "Nodes/VerseCodeModelClass.h"
#include "Nodes/VerseCodeModelExpression.h"
#include "Nodes/VerseCodeModelFunction.h"
#include "Nodes/VerseCodeModelNode.h"
#include "Nodes/VerseCodeModelValue.h"
#include "Shapes/VerseCodeModelShapes.h"
#include "Templates/SharedPointer.h"
#include "Types/VerseCodeModelPath.h"
#include "VerseCodeModel.h"
#include "VerseCodeModelTestScope.h"

/**
 * An expression in an argument of a function's attribute is under the function and not in its body: a shape whose
 * Within names it has no container, since a container is held through the body that owns it.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseShapeAttributeArgumentContainerTest, "System.VerseCodeModel.ShapeAttributeArgument.IsNoContainer", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseShapeAttributeArgumentContainerTest::RunTest(const FString& Parameters)
{
	using UE::VerseCodeModel::Tests::EVerseCodeModelTestRoot;
	using UE::VerseCodeModel::Tests::FVerseCodeModelTestScope;

	const UE::Core::FVersePath NotedPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("saa_noted"), EVerseCodeModelTestRoot::Epic);

	const FVerseCodeModelTestScope Scope(TEXT(R"VCM(
		saa_limit<public>:int = 3

		@attribscope_function
		saa_noted<public> := class<computes>(attribute):
		    Level<public>:int = 0

		saa_subject<public> := class:
		    var Seen<public>:int = 0

		    @saa_noted{Level := saa_limit}
		    Run<public>()<transacts>:void =
		        set Seen += 1
	)VCM"), EVerseCodeModelTestRoot::Epic);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Class = Scope.FindSubjectClass(*this, TEXT("saa_subject"));
	const TSharedPtr<FVerseCodeModelFunction> Run = Class.IsValid() ? Class->GetMutableFunction(TEXT("Run")).Pin() : nullptr;
	if (!TestNotNull(TEXT("Run"), Run.Get()))
	{
		return false;
	}

	TestTrue(TEXT("Run has a body, which a container is held through"), Run->GetBody().IsValid());
	AddInfo(FString::Printf(TEXT("Run carries %d attribute(s)"), Run->GetAttributes().Num()));

	// Read off the attribute itself: an existing function hands out no arguments to edit.
	const FVerseCodeModelAttribute* const Held = Run->GetAttributes().FindByPredicate(
		[&NotedPath](const FVerseCodeModelAttribute& Attribute)
		{
			return Attribute.ClassVersePath == NotedPath;
		});
	const TSharedPtr<FVerseCodeModelArchetypeValue> Arguments = Held != nullptr ? CastNode<FVerseCodeModelArchetypeValue>(Held->Value) : nullptr;
	const TSharedPtr<const FVerseCodeModelValue> Level = Arguments.IsValid() ? Arguments->GetElementValueByName(TEXT("Level")).Pin() : nullptr;
	const FVerseCodeModelExpressionValue* LevelExpression = CastNode<FVerseCodeModelExpressionValue>(Level.Get());
	AddInfo(FString::Printf(TEXT("Level is held as %s '%s'"), Level.IsValid() ? LexToString(Level->GetNodeKind()) : TEXT("missing"), Level.IsValid() ? *Level->ToDisplayString() : TEXT("")));
	if (!TestNotNull(TEXT("The function's attribute has its arguments"), Arguments.Get()) || !TestNotNull(TEXT("Level is held as an expression"), LevelExpression))
	{
		return false;
	}

	const TSharedPtr<const FVerseCodeModelExpr> Expression = LevelExpression->GetExpression().Pin();
	const TOptional<FVerseCodeModelNodePath> ValuePath = LevelExpression->GetNodePath();
	const TOptional<FVerseCodeModelNodePath> ExpressionPath = Expression.IsValid() ? Expression->GetNodePath() : TOptional<FVerseCodeModelNodePath>();
	AddInfo(FString::Printf(TEXT("Paths: the argument '%s', its expression '%s'"),
		ValuePath.IsSet() ? *ValuePath->ToString() : TEXT("none"), ExpressionPath.IsSet() ? *ExpressionPath->ToString() : TEXT("none")));
	if (!TestTrue(TEXT("The argument has a path"), ValuePath.IsSet()))
	{
		return false;
	}

	// Both spellings: the argument's own path, and its expression's when that differs, since a path may stop at either.
	TArray<FString> Withins;
	Withins.Add(ValuePath->ToString());
	if (ExpressionPath.IsSet())
	{
		Withins.AddUnique(ExpressionPath->ToString());
	}

	for (const FString& Within : Withins)
	{
		const FString Json = FString::Printf(TEXT(R"VCM({ "shape": "test_attribute_argument", "within": "%s", "pattern": "Note($Text)", "key": ["Text"] })VCM"), *Within);
		FVerseShape Shape;
		FText Error;
		if (!TestTrue(FString::Printf(TEXT("The shape within %s reads (%s)"), *Within, *Error.ToString()), FVerseShapes::FromJson(Json, Shape, Error)))
		{
			continue;
		}

		const TOptional<FVerseCodeModelNodePath> ContainerPath = FVerseShapes::GetContainerPath(*Class, Shape);
		const FVerseCodeModelNode* Resolved = ContainerPath.IsSet() ? Class->FindDescendant(*ContainerPath) : nullptr;
		const TSharedPtr<const FVerseCodeModelExpr> Container = FVerseShapes::FindContainer(*Class, Shape);
		AddInfo(FString::Printf(TEXT("Within '%s': resolves to %s, container %s"), *Within,
			Resolved != nullptr ? LexToString(Resolved->GetNodeKind()) : TEXT("nothing"),
			Container.IsValid() ? LexToString(Container->GetNodeKind()) : TEXT("none")));
		TestFalse(FString::Printf(TEXT("Within %s, an attribute argument is no container"), *Within), Container.IsValid());
	}

	return true;
}

#endif // WITH_AUTOMATION_TESTS
