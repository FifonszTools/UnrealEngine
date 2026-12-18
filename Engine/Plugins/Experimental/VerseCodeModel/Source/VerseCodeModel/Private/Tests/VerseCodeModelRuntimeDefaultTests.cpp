// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Containers/UnrealString.h"
#include "Nodes/VerseCodeModelClass.h"
#include "Nodes/VerseCodeModelField.h"
#include "Nodes/VerseCodeModelValue.h"
#include "Templates/SharedPointer.h"
#include "Types/VerseCodeModelPath.h"
#include "VerseCodeModel.h"
#include "VerseCodeModelTestScope.h"
#include "VerseRuntimeValue.h"

namespace VerseCodeModelRuntimeDefaultTestsPrivate
{

const TCHAR* TransformSnippet = TEXT(R"(
	using {/Verse.org}
	using {/Verse.org/Native}
	using {/Verse.org/SceneGraph}
	using {/Verse.org/Simulation}
	using {/Verse.org/SpatialMath}

	test_transform_component<public> := class<final_super>(component):
	    var MyTransform:transform = transform {}
)");

void AddValueTree(FAutomationTestBase& Test, const FString& Label, const FVerseCodeModelValue& Value, int32 Depth)
{
	Test.AddInfo(FString::Printf(TEXT("%s%s : %s = %s"),
		*FString::ChrN(Depth * 2, TEXT(' ')), *Label, *Value.GetDeclaredType().ToDisplayText(), *Value.ToDisplayString()));

	if (const FVerseCodeModelCompositeValue* Composite = CastNode<FVerseCodeModelCompositeValue>(&Value))
	{
		for (int32 Index = 0; Index < Composite->GetElementNum(); ++Index)
		{
			if (const TSharedPtr<const FVerseCodeModelValue> Element = Composite->GetElementValue(Index).Pin())
			{
				AddValueTree(Test, Composite->GetElementName(Index).ToString(), *Element, Depth + 1);
			}
		}
	}
}

} // namespace VerseCodeModelRuntimeDefaultTestsPrivate

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelTransformScaleDefaultTest, "System.VerseCodeModel.RuntimeDefault.TransformScale", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelTransformScaleDefaultTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;
	using namespace VerseCodeModelRuntimeDefaultTestsPrivate;

	const FVerseCodeModelTestScope Scope(TransformSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
	const TSharedPtr<FVerseCodeModelClass> Class =
		CodeModel.FindClass(FVerseCodeModelTestScope::MakeTestVersePath(TEXT("test_transform_component"))).Pin();
	if (!TestNotNull(TEXT("Class resolves"), Class.Get()))
	{
		return false;
	}

	const TSharedPtr<const FVerseCodeModelField> Field = Class->GetField(TEXT("MyTransform")).Pin();
	if (!TestNotNull(TEXT("MyTransform is present"), Field.Get()))
	{
		return false;
	}

	const TSharedPtr<const FVerseCodeModelArchetypeValue> Transform =
		CastNode<FVerseCodeModelArchetypeValue>(Field->GetValue().Pin());
	if (!TestNotNull(TEXT("MyTransform reads as an archetype"), Transform.Get()))
	{
		return false;
	}

	// Which transform the snippet bound to, and what the compiler holds as Scale's default: `external {}`
	// sends extraction to the runtime value provider, anything else is evaluated from source.
	const UE::Core::FVersePath ScaleVersePath = MakeChildVersePath(Transform->GetTypeVersePath(), TEXT("Scale"));
	AddInfo(FString::Printf(TEXT("transform resolves to '%s'"), *Transform->GetTypeVersePath()));
	AddInfo(FString::Printf(TEXT("AST of '%s':\n%s"), *ScaleVersePath, *CodeModel.Debug().PrintAst(ScaleVersePath)));

	AddValueTree(*this, TEXT("MyTransform"), *Transform, 0);

	const TSharedPtr<const FVerseCodeModelArchetypeValue> Scale =
		CastNode<FVerseCodeModelArchetypeValue>(Transform->GetElementValueByName(TEXT("Scale")).Pin());
	if (!TestNotNull(TEXT("Scale reads as an archetype"), Scale.Get()))
	{
		return false;
	}

	for (int32 Index = 0; Index < Scale->GetElementNum(); ++Index)
	{
		const FString ComponentName = Scale->GetElementName(Index).ToString();
		const TSharedPtr<const FVerseCodeModelFloatValue> Component =
			CastNode<FVerseCodeModelFloatValue>(Scale->GetElementValue(Index).Pin());
		if (TestNotNull(*FString::Printf(TEXT("Scale.%s reads as a float"), *ComponentName), Component.Get()))
		{
			TestEqual(*FString::Printf(TEXT("Scale.%s is the declared default"), *ComponentName), Component->GetValue(), 1.0);
		}
	}

	return true;
}

// The editor compiles SpatialMath from its digest, where every member is `external {}` and only the runtime
// knows the defaults; a test scope compiles it from source instead. So this asks the runtime directly, by the paths
// extraction would hand it, which is the part of the editor's path a test scope cannot reach.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelNativeStructMemberPathTest, "System.VerseCodeModel.RuntimeDefault.NativeStructMemberPath", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelNativeStructMemberPathTest::RunTest(const FString& Parameters)
{
	FVerseRuntimeMemberPath NestedPath;
	NestedPath.TypeVersePath = MakeVersePath(TEXT("/Verse.org/SpatialMath/transform"));
	NestedPath.MemberVersePath = MakeVersePath(TEXT("/Verse.org/SpatialMath/transform/Scale"));
	NestedPath.Steps.Add({ TEXT("Forward"), MakeVersePath(TEXT("/Verse.org/SpatialMath/vector3")) });

	const FVerseRuntimeValue NestedDefault = UE::VerseCodeModelVM::GetRuntimeValue(NestedPath);
	AddInfo(FString::Printf(TEXT("[transform.Scale, vector3.Forward]: status %d, variant index %d"),
		static_cast<int32>(NestedDefault.Status), static_cast<int32>(NestedDefault.Value.GetIndex())));
	if (TestEqual(TEXT("transform.Scale.Forward has a runtime value"),
			static_cast<int32>(NestedDefault.Status), static_cast<int32>(EVerseRuntimeValueStatus::Value)))
	{
		const double* Value = NestedDefault.Value.TryGet<double>();
		if (TestNotNull(TEXT("transform.Scale.Forward is a float"), Value))
		{
			TestEqual(TEXT("transform.Scale.Forward is the C++ default"), *Value, 1.0);
		}
	}

	FVerseRuntimeMemberPath LonePath;
	LonePath.TypeVersePath = MakeVersePath(TEXT("/Verse.org/SpatialMath/vector3"));
	LonePath.MemberVersePath = MakeVersePath(TEXT("/Verse.org/SpatialMath/vector3/Forward"));

	const FVerseRuntimeValue LoneDefault = UE::VerseCodeModelVM::GetRuntimeValue(LonePath);
	AddInfo(FString::Printf(TEXT("[vector3.Forward]: status %d, variant index %d"),
		static_cast<int32>(LoneDefault.Status), static_cast<int32>(LoneDefault.Value.GetIndex())));
	if (TestEqual(TEXT("vector3.Forward has a runtime value"),
			static_cast<int32>(LoneDefault.Status), static_cast<int32>(EVerseRuntimeValueStatus::Value)))
	{
		const double* Value = LoneDefault.Value.TryGet<double>();
		if (TestNotNull(TEXT("vector3.Forward is a float"), Value))
		{
			TestEqual(TEXT("A lone vector3 defaults to zero"), *Value, 0.0);
		}
	}

	return true;
}

#endif // WITH_AUTOMATION_TESTS
