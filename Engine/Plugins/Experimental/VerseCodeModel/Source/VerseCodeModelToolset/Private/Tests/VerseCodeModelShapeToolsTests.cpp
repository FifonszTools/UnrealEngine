// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Blueprint/ScriptExceptionCapture.h"
#include "Containers/Map.h"
#include "Containers/UnrealString.h"
#include "Shapes/VerseCodeModelShapes.h"
#include "Templates/Function.h"
#include "Templates/SharedPointer.h"
#include "VerseCodeModelTestScope.h"
#include "VerseCodeModelTools.h"
#include "VerseCodeModelToolsetTypes.h"
#include "VerseCodeModelToolsTarget.h"
#include "VerseCodeModelTransactionContext.h"
#include "VerseCodeModelTransactionSubsystem.h"

namespace UE::VerseCodeModel::Toolset::ShapeToolsTests
{

using UE::VerseCodeModel::Tests::FVerseCodeModelTestScope;

/** The errors the tools raise during Call; RaiseScriptError reports only inside a script frame. */
static FString CaptureRaisedErrors(TFunction<void()>&& Call)
{
	FScopedScriptExceptionCapture Capture;
	FScopedScriptExceptionCapture::CallWithinScriptContext(MoveTemp(Call));
	return Capture.GetCapturedMessage();
}

constexpr const TCHAR* Snippet = TEXT(R"VCM(
	tls_event<public> := class:

	tls_kill<public> := class(tls_event):
	    Count<public>:int = 0

	tls_base<public> := class<abstract>:
	    Make_tls_a<public>()<transacts>:tls_a = tls_a{}
	    Make_tls_b<public>()<transacts>:tls_b = tls_b{}
	    OnEvent<public>(Event:tls_event)<transacts>:tls_base = Make_tls_a()

	tls_a<public> := class(tls_base):
	    OnEvent<override>(Event:tls_event)<transacts>:tls_base =
	        if (E := tls_kill[Event], E.Count > 3):
	            return Make_tls_b()
	        (super:)OnEvent(Event)

	tls_b<public> := class(tls_base):
)VCM");

} // namespace UE::VerseCodeModel::Toolset::ShapeToolsTests

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelShapeToolsTest, "System.VerseCodeModelToolset.Shapes", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelShapeToolsTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Toolset::ShapeToolsTests;

	AddExpectedMessagePlain(TEXT("ScriptExceptionCaptureScope"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, -1);
	const FVerseCodeModelTestScope Scope(Snippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}
	const TSharedRef<FVerseCodeModelTransactionContext> Transactions = FVerseCodeModelTransactionContext::Create(Scope.GetMutableCodeModel(), *UVerseCodeModelTransactionSubsystem::Get());
	const FScopedVerseCodeModelToolsTarget ToolsTarget(Transactions);

	const FString ClassPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("tls_a")).ToString();
	const FString Json = FString::Printf(TEXT(R"VCM({ "shape": "tls_handler", "within": "OnEvent", "insert": "before-last",
		"pattern": "if ($E := $EventType[Event], $$$Guards):\n    return $Factory()",
		"holes": { "Factory": { "kind": "Identifier", "constraint": { "subtype_of": "%s" }, "choices": "Functions" } },
		"defaults": { "E": "E" }, "key": ["EventType", "Factory"] })VCM"), *FVerseCodeModelTestScope::MakeTestVersePath(TEXT("tls_base")).ToString());

	FString Name;
	TestEqual(TEXT("DefineShape raises nothing"), CaptureRaisedErrors([&Json, &Name]() { Name = UVerseCodeModelTools::DefineShape(Json); }), FString());
	TestEqual(TEXT("DefineShape gives the name"), Name, FString(TEXT("tls_handler")));
	TestTrue(TEXT("The shape is listed"), UVerseCodeModelTools::ListShapes().Contains(TEXT("tls_handler")));
	TestTrue(TEXT("Its JSON names its pattern"), UVerseCodeModelTools::GetShapeJson(TEXT("tls_handler")).Contains(TEXT("$$$Guards")));
	TestTrue(TEXT("The built-in hooks are listed"), UVerseCodeModelTools::ListShapeNatives().ContainsByPredicate([](const FString& Entry) { return Entry.StartsWith(TEXT("hook OverrideOnCreate")); }));

	TArray<FVerseCodeModelShapeRow> Rows = UVerseCodeModelTools::ReadShape(ClassPath, TEXT("tls_handler"));
	if (!TestEqual(TEXT("A row and the deferral"), Rows.Num(), 2))
	{
		return false;
	}
	TestFalse(TEXT("The handler is a row"), Rows[0].bOpaque);
	TestEqual(TEXT("with its factory"), Rows[0].Values.FindRef(TEXT("Factory")), FString(TEXT("Make_tls_b")));
	TestTrue(TEXT("The deferral is opaque"), Rows[1].bOpaque);

	TArray<FVerseCodeModelShapeChoice> Choices = UVerseCodeModelTools::GetShapeHoleChoices(ClassPath, TEXT("tls_handler"), TEXT("Factory"));
	TestEqual(TEXT("Two factories to choose from"), Choices.Num(), 2);

	FVerseCodeModelShapeEditInfo Set = UVerseCodeModelTools::SetShapeHole(ClassPath, TEXT("tls_handler"), 0, TEXT("Factory"), TEXT("Make_tls_a"));
	TestEqual(TEXT("Set reports the row's new key"), Set.RowKey, FString(TEXT("tls_kill|Make_tls_a")));

	TMap<FString, FString> Values;
	Values.Add(TEXT("EventType"), TEXT("tls_kill"));
	Values.Add(TEXT("Factory"), TEXT("Make_tls_b"));
	const FVerseCodeModelShapeEditInfo Added = UVerseCodeModelTools::AddShapeRow(ClassPath, TEXT("tls_handler"), Values);
	TestEqual(TEXT("Added before the deferral"), Added.RowIndex, 1);
	const FVerseCodeModelShapeEditInfo Moved = UVerseCodeModelTools::MoveShapeRow(ClassPath, TEXT("tls_handler"), 1, 0);
	TestEqual(TEXT("Moved to the top"), UVerseCodeModelTools::FindShapeRow(ClassPath, TEXT("tls_handler"), TEXT("tls_kill|Make_tls_b")), 0);
	TestEqual(TEXT("Move remap"), Moved.IndexRemap, TArray<int32>({1, 0, 2}));
	UVerseCodeModelTools::RemoveShapeRow(ClassPath, TEXT("tls_handler"), 1);
	TestTrue(TEXT("The function text holds the moved row and the deferral"),
		FVerseShapes::NormalizeText(UVerseCodeModelTools::GetFunctionText(ClassPath, TEXT("OnEvent"))).EndsWith(TEXT("if(E:=tls_kill[Event]):returnMake_tls_b()(super:)OnEvent(Event)")));

	const FString Opaque = CaptureRaisedErrors([&ClassPath]() { UVerseCodeModelTools::RemoveShapeRow(ClassPath, TEXT("tls_handler"), 1); });
	TestTrue(FString::Printf(TEXT("An opaque row raises with the model's reason (%s)"), *Opaque), Opaque.Contains(TEXT("Cannot remove row")) && Opaque.Contains(TEXT("not a tls_handler")));
	const FString Unknown = CaptureRaisedErrors([&ClassPath]() { UVerseCodeModelTools::ReadShape(ClassPath, TEXT("no_such_shape")); });
	TestTrue(TEXT("An unknown shape raises"), Unknown.Contains(TEXT("No shape is named")));
	const FString BadJson = CaptureRaisedErrors([]() { UVerseCodeModelTools::DefineShape(TEXT("{\"shape\":\"x\",\"within\":\"F\",\"pattern\":\"$$$X\"}")); });
	TestTrue(TEXT("A shape that does not read raises with why"), BadJson.Contains(TEXT("does not read")));
	return true;
}

#endif // WITH_AUTOMATION_TESTS
