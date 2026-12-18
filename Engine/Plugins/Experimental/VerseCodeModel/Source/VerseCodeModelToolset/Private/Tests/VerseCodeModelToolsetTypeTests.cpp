// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "VerseCodeModelTools.h"
#include "VerseCodeModelToolsetTestUtilities.h"
#include "VerseCodeModelToolsetTypes.h"

namespace UE::VerseCodeModel::Toolset::TypeTests
{

using namespace UE::VerseCodeModel::Toolset::TestUtilities;

/** Types with every part a structure can have, and members of every way to state an access level. */
const TCHAR* TypesSnippet = TEXT(R"(
	tp_box<public>(t:type) := class:
	    Held<public>:?t = false

	tp_item<public> := class<castable> {}

	tp_subject<public> := class:
	    Boxes<public>:[]?tp_box(int) = array{}
	    Pair<public>:tuple(int, float) = (1, 2.0)
	    Table<public>:[int][]string = map{}
	    Kinds<public>:[]castable_subtype(tp_item) = array{}
	    Shared<scoped{/vcm_tests}>:int = 1
	    Plain:int = 2
	    Use<public>(Names:[int]string, Pick:castable_subtype(tp_item)):void = {}
	    Spread<scoped{/vcm_tests}>():void = {}
	    Local():void = {}
)");

const FVerseCodeModelFieldInfo* FindField(const TArray<FVerseCodeModelFieldInfo>& Fields, const TCHAR* Name)
{
	return Fields.FindByPredicate([Name](const FVerseCodeModelFieldInfo& Field) { return Field.Name == Name; });
}

const FVerseCodeModelFunctionInfo* FindFunction(const TArray<FVerseCodeModelFunctionInfo>& Functions, const TCHAR* Name)
{
	return Functions.FindByPredicate([Name](const FVerseCodeModelFunctionInfo& Function) { return Function.Name == Name; });
}

/** The parts of a structure as `Role:Parent:Text`, joined by `|`: what a test compares in one line. */
FString DescribeParts(const TArray<FVerseCodeModelTypeInfo>& Parts)
{
	TArray<FString> Descriptions;
	for (const FVerseCodeModelTypeInfo& Part : Parts)
	{
		Descriptions.Add(FString::Printf(TEXT("%s:%d:%s"), *StaticEnum<EVerseCodeModelTypePartRole>()->GetNameStringByValue(static_cast<int64>(Part.Role)), Part.Parent, *Part.Text));
	}
	return FString::Join(Descriptions, TEXT("|"));
}

} // namespace UE::VerseCodeModel::Toolset::TypeTests

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelToolsetTypeStructureTest, "System.VerseCodeModelToolset.TypeStructure", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelToolsetTypeStructureTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Toolset::TypeTests;

	IgnoreCapturedScriptErrors(*this);
	const FToolsetTestScope Scope(TypesSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const FString SubjectPath = Scope.Path(TEXT("tp_subject"));
	TArray<FVerseCodeModelFieldInfo> Fields;
	TArray<FVerseCodeModelFunctionInfo> Functions;
	FVerseCodeModelValueInfo PairValue;
	const FString Errors = CaptureRaisedErrors([&SubjectPath, &Fields, &Functions, &PairValue]()
	{
		Fields = UVerseCodeModelTools::GetFields(SubjectPath);
		Functions = UVerseCodeModelTools::GetFunctions(SubjectPath);
		PairValue = UVerseCodeModelTools::GetValueInfo(SubjectPath, TEXT("Pair"));
	});
	TestEqual(TEXT("Nothing was raised"), Errors, FString());

	// Formers, terminal and type arguments: `[]?tp_box(int)`.
	if (const FVerseCodeModelFieldInfo* Boxes = FindField(Fields, TEXT("Boxes")); TestNotNull(TEXT("Boxes"), Boxes))
	{
		TestEqual(TEXT("The declared type, then its type argument"), DescribeParts(Boxes->DeclaredTypeStructure), FString(TEXT("Declared:-1:[]?tp_box(int)|TypeArgument:0:int")));
		if (Boxes->DeclaredTypeStructure.Num() == 2)
		{
			const FVerseCodeModelTypeInfo& Declared = Boxes->DeclaredTypeStructure[0];
			TestTrue(TEXT("The outermost kind is the array"), Declared.Kind == EVerseCodeModelTypeKind::Array);
			TestEqual(TEXT("The formers, outermost first"), Declared.Formers, TArray<EVerseCodeModelTypeKind>({ EVerseCodeModelTypeKind::Array, EVerseCodeModelTypeKind::Option }));
			TestTrue(TEXT("The terminal is the parametric class"), Declared.TerminalKind == EVerseCodeModelTypeKind::Named);
			TestEqual(TEXT("Spelled with its argument"), Declared.TerminalText, FString(TEXT("tp_box(int)")));
			TestEqual(TEXT("Naming the parametric class"), Declared.VersePath, Scope.Path(TEXT("tp_box")));
			TestTrue(TEXT("The model has a form for all of it"), Declared.bIsSupported);
			const FVerseCodeModelTypeInfo& Argument = Boxes->DeclaredTypeStructure[1];
			TestTrue(TEXT("The argument is a plain int"), Argument.Kind == EVerseCodeModelTypeKind::Int && Argument.TerminalKind == EVerseCodeModelTypeKind::Int && Argument.Formers.IsEmpty() && Argument.VersePath.IsEmpty());
		}
	}

	// Tuple elements, read from the field and from its value.
	if (const FVerseCodeModelFieldInfo* Pair = FindField(Fields, TEXT("Pair")); TestNotNull(TEXT("Pair"), Pair))
	{
		TestEqual(TEXT("A tuple lists its elements in order"), DescribeParts(Pair->DeclaredTypeStructure), FString(TEXT("Declared:-1:tuple(int, float)|TupleElement:0:int|TupleElement:0:float")));
	}
	TestEqual(TEXT("The value info gives the same structure"), DescribeParts(PairValue.DeclaredTypeStructure), FString(TEXT("Declared:-1:tuple(int, float)|TupleElement:0:int|TupleElement:0:float")));

	// A map's key and value, each with its own parts under it: `[int][]string`.
	if (const FVerseCodeModelFieldInfo* Table = FindField(Fields, TEXT("Table")); TestNotNull(TEXT("Table"), Table))
	{
		TestEqual(TEXT("Key, then value"), DescribeParts(Table->DeclaredTypeStructure), FString(TEXT("Declared:-1:[int][]string|MapKey:0:int|MapValue:0:[]string")));
		if (Table->DeclaredTypeStructure.Num() == 3)
		{
			TestTrue(TEXT("A map is its own terminal"), Table->DeclaredTypeStructure[0].Kind == EVerseCodeModelTypeKind::Map && Table->DeclaredTypeStructure[0].Formers.IsEmpty());
			const FVerseCodeModelTypeInfo& Value = Table->DeclaredTypeStructure[2];
			TestTrue(TEXT("The value has its own former and terminal"), Value.Kind == EVerseCodeModelTypeKind::Array && Value.TerminalKind == EVerseCodeModelTypeKind::String
				&& Value.Formers == TArray<EVerseCodeModelTypeKind>({ EVerseCodeModelTypeKind::Array }));
		}
	}

	// A constrained subtype under an array.
	if (const FVerseCodeModelFieldInfo* Kinds = FindField(Fields, TEXT("Kinds")); TestNotNull(TEXT("Kinds"), Kinds) && TestEqual(TEXT("One part"), Kinds->DeclaredTypeStructure.Num(), 1))
	{
		const FVerseCodeModelTypeInfo& Declared = Kinds->DeclaredTypeStructure[0];
		TestEqual(TEXT("Array over the subtype former"), Declared.Formers, TArray<EVerseCodeModelTypeKind>({ EVerseCodeModelTypeKind::Array, EVerseCodeModelTypeKind::Subtype }));
		TestTrue(TEXT("Under its constraint"), Declared.SubtypeConstraint == EVerseCodeModelSubtypeConstraint::Castable);
		TestEqual(TEXT("Bound by the class"), Declared.VersePath, Scope.Path(TEXT("tp_item")));
	}

	// A parameter's type, as GetFunctions gives it.
	if (const FVerseCodeModelFunctionInfo* Use = FindFunction(Functions, TEXT("Use")); TestNotNull(TEXT("Use"), Use) && TestEqual(TEXT("Two parameters"), Use->Parameters.Num(), 2))
	{
		TestEqual(TEXT("A map parameter's key and value"), DescribeParts(Use->Parameters[0].TypeStructure), FString(TEXT("Declared:-1:[int]string|MapKey:0:int|MapValue:0:string")));
		TestTrue(TEXT("A subtype parameter's constraint"), Use->Parameters[1].TypeStructure.Num() == 1
			&& Use->Parameters[1].TypeStructure[0].SubtypeConstraint == EVerseCodeModelSubtypeConstraint::Castable
			&& Use->Parameters[1].TypeStructure[0].Kind == EVerseCodeModelTypeKind::Subtype);
	}

	// A type parameter the model has no form for.
	TArray<FVerseCodeModelFieldInfo> BoxFields;
	TestEqual(TEXT("The parametric class reads"), CaptureRaisedErrors([&BoxFields, &Scope]() { BoxFields = UVerseCodeModelTools::GetFields(Scope.Path(TEXT("tp_box"))); }), FString());
	if (const FVerseCodeModelFieldInfo* Held = FindField(BoxFields, TEXT("Held")); TestNotNull(TEXT("Held"), Held) && TestEqual(TEXT("One part"), Held->DeclaredTypeStructure.Num(), 1))
	{
		TestFalse(TEXT("`?t` is not supported"), Held->DeclaredTypeStructure[0].bIsSupported);
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelToolsetAccessInfoTest, "System.VerseCodeModelToolset.AccessInfo", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelToolsetAccessInfoTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Toolset::TypeTests;

	IgnoreCapturedScriptErrors(*this);
	const FToolsetTestScope Scope(TypesSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const FString SubjectPath = Scope.Path(TEXT("tp_subject"));
	const auto ReadField = [&SubjectPath](const TCHAR* Name)
	{
		const TArray<FVerseCodeModelFieldInfo> Fields = UVerseCodeModelTools::GetFields(SubjectPath);
		const FVerseCodeModelFieldInfo* Field = FindField(Fields, Name);
		return Field != nullptr ? Field->AccessInfo : FVerseCodeModelAccessInfo();
	};
	const auto ReadFunction = [&SubjectPath](const TCHAR* Name)
	{
		const TArray<FVerseCodeModelFunctionInfo> Functions = UVerseCodeModelTools::GetFunctions(SubjectPath);
		const FVerseCodeModelFunctionInfo* Function = FindFunction(Functions, Name);
		return Function != nullptr ? Function->AccessInfo : FVerseCodeModelAccessInfo();
	};

	const FString Errors = CaptureRaisedErrors([this, &SubjectPath, &ReadField, &ReadFunction]()
	{
		// As the source states it.
		const FVerseCodeModelAccessInfo Shared = ReadField(TEXT("Shared"));
		TestTrue(TEXT("A scoped field states its level"), Shared.Level == EVerseCodeModelAccess::Scoped && Shared.bIsExplicit);
		TestEqual(TEXT("With the modules it names, as spelled"), Shared.Scopes, TArray<FString>({ TEXT("/vcm_tests") }));
		TestEqual(TEXT("And as Verse paths"), Shared.ScopeVersePaths, TArray<FString>({ TEXT("/vcm_tests") }));
		TestEqual(TEXT("Spelled as a declaration writes it"), Shared.Text, FString(TEXT("scoped{/vcm_tests}")));
		TestFalse(TEXT("Nothing is changed before an edit"), Shared.bIsChanged);
		TestTrue(TEXT("The source states the same"), Shared.SourceLevel == EVerseCodeModelAccess::Scoped && Shared.bIsExplicitInSource && Shared.SourceScopes == Shared.Scopes);

		const FVerseCodeModelAccessInfo Plain = ReadField(TEXT("Plain"));
		TestTrue(TEXT("A field stating nothing is internal, implicitly"), Plain.Level == EVerseCodeModelAccess::Internal && !Plain.bIsExplicit && Plain.Scopes.IsEmpty());

		const FVerseCodeModelAccessInfo Spread = ReadFunction(TEXT("Spread"));
		TestTrue(TEXT("A scoped function states its level and modules"), Spread.Level == EVerseCodeModelAccess::Scoped && Spread.bIsExplicit && Spread.Scopes == TArray<FString>({ TEXT("/vcm_tests") }));
		const FVerseCodeModelAccessInfo Local = ReadFunction(TEXT("Local"));
		TestTrue(TEXT("A function stating nothing is internal, implicitly"), Local.Level == EVerseCodeModelAccess::Internal && !Local.bIsExplicit);

		const FVerseCodeModelClassInfo ClassInfo = UVerseCodeModelTools::GetClassInfo(SubjectPath);
		TestTrue(TEXT("The class's access info agrees with its flat fields"), ClassInfo.AccessInfo.Level == ClassInfo.Access && ClassInfo.AccessInfo.bIsExplicit == ClassInfo.bIsAccessExplicit && ClassInfo.AccessInfo.Scopes == ClassInfo.AccessScopes);

		// After edits: the level as edited, the source's as it was.
		UVerseCodeModelTools::SetFieldAccess(SubjectPath, TEXT("Shared"), EVerseCodeModelAccess::Private);
		const FVerseCodeModelAccessInfo Narrowed = ReadField(TEXT("Shared"));
		TestTrue(TEXT("The level as edited"), Narrowed.Level == EVerseCodeModelAccess::Private && Narrowed.Scopes.IsEmpty() && Narrowed.Text == TEXT("private"));
		TestTrue(TEXT("The source's level as the source states it"), Narrowed.SourceLevel == EVerseCodeModelAccess::Scoped && Narrowed.SourceScopes == TArray<FString>({ TEXT("/vcm_tests") }));
		TestTrue(TEXT("Changed"), Narrowed.bIsChanged);

		UVerseCodeModelTools::SetFunctionScopedAccess(SubjectPath, TEXT("Local"), { TEXT("/vcm_tests") });
		const FVerseCodeModelAccessInfo Scoped = ReadFunction(TEXT("Local"));
		TestTrue(TEXT("A function given modules states them"), Scoped.Level == EVerseCodeModelAccess::Scoped && Scoped.bIsExplicit && Scoped.Scopes == TArray<FString>({ TEXT("/vcm_tests") }));
		TestTrue(TEXT("Explicit now, not in the source"), !Scoped.bIsExplicitInSource && Scoped.SourceLevel == EVerseCodeModelAccess::Internal && Scoped.bIsChanged);
	});
	TestEqual(TEXT("Nothing was raised"), Errors, FString());

	FString Source;
	if (Scope.RegenerateAndRecompile(*this, TEXT("tp_subject"), Source))
	{
		const FString Stripped = RemoveWhitespace(Source);
		TestTrue(TEXT("The edited levels are written"), Stripped.Contains(TEXT("Shared<private>:int=1")) && Stripped.Contains(TEXT("Local<scoped{/vcm_tests}>():void")));
		const FVerseCodeModelAccessInfo Built = ReadField(TEXT("Shared"));
		TestTrue(TEXT("After the build the source states the edit"), Built.SourceLevel == EVerseCodeModelAccess::Private && !Built.bIsChanged);
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelToolsetCanRewriteAccessTest, "System.VerseCodeModelToolset.CanRewriteAccess", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelToolsetCanRewriteAccessTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Toolset::TestUtilities;

	IgnoreCapturedScriptErrors(*this);
	FVerseCodeModelCheckResult Public;
	FVerseCodeModelCheckResult Scoped;
	FVerseCodeModelCheckResult EpicInternal;
	const FString Errors = CaptureRaisedErrors([&Public, &Scoped, &EpicInternal]()
	{
		Public = UVerseCodeModelTools::CanRewriteAccess(EVerseCodeModelAccess::Public);
		Scoped = UVerseCodeModelTools::CanRewriteAccess(EVerseCodeModelAccess::Scoped);
		EpicInternal = UVerseCodeModelTools::CanRewriteAccess(EVerseCodeModelAccess::EpicInternal);
	});
	TestEqual(TEXT("A refusal is an answer, not an error"), Errors, FString());
	TestTrue(TEXT("A save writes public"), Public.bAllowed && !Public.bUnverified && Public.Reason.IsEmpty());
	TestTrue(TEXT("And scoped"), Scoped.bAllowed);
	TestTrue(TEXT("Not epic_internal, with the reason"), !EpicInternal.bAllowed && !EpicInternal.bUnverified && EpicInternal.Reason.Contains(TEXT("epic_internal")));
	return true;
}

#endif // WITH_AUTOMATION_TESTS
