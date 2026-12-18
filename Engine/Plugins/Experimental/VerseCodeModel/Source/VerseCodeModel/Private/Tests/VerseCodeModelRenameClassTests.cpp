// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Containers/UnrealString.h"
#include "Nodes/VerseCodeModelClass.h"
#include "Nodes/VerseCodeModelExpression.h"
#include "Nodes/VerseCodeModelField.h"
#include "Nodes/VerseCodeModelFunction.h"
#include "Nodes/VerseCodeModelValue.h"
#include "Types/VerseCodeModelPath.h"
#include "UObject/NameTypes.h"
#include "VerseCodeModel.h"
#include "VerseCodeModelTestScope.h"

namespace UE::VerseCodeModel::Tests
{

/** The class renamed, a subclass, a class naming it every way a declaration can, and one that does not. */
static const TCHAR* RenameClassSnippet = TEXT(R"(
	rename_cls_helper<public>():int = 1

	rename_cls_old<public> := class:
	    Count<public>:int = 1
	    Make<public>():rename_cls_old = rename_cls_old{Count := 2}

	rename_cls_child<public> := class(rename_cls_old):
	    Count<override>:int = 3

	rename_cls_holder<public> := class:
	    Single<public>:rename_cls_old = rename_cls_old{}
	    Many<public>:[]rename_cls_old = array{}
	    Build<public>(Seed:rename_cls_old):rename_cls_old =
	        Local:rename_cls_old = rename_cls_old{Count := Seed.Count}
	        Local

	rename_cls_unrelated<public> := class:
	    Value<public>:int = 1
)");

/** In a file of its own, so that nothing loads it before the rename does. */
static const TCHAR* RenameClassFarSnippet = TEXT(R"(
	rename_cls_far<public> := class:
	    Target<public>:rename_cls_old = rename_cls_old{}
)");

/** Two modules declaring a class of the same name, each with a class naming its own. */
static const TCHAR* RenameClassTwoModulesSnippet = TEXT(R"(
	rename_cls_a<public> := module:
	    rename_cls_old<public> := class:
	        Count<public>:int = 1

	    rename_cls_a_holder<public> := class:
	        Single<public>:rename_cls_old = rename_cls_old{}

	rename_cls_b<public> := module:
	    rename_cls_old<public> := class:
	        Count<public>:int = 1

	    rename_cls_b_holder<public> := class:
	        Single<public>:rename_cls_old = rename_cls_old{}
	        Build<public>(Seed:rename_cls_old):rename_cls_old = rename_cls_old{Count := Seed.Count}
)");

static UE::Core::FVersePath ChildPath(const UE::Core::FVersePath& Parent, const TCHAR* Name)
{
	return MakeChildVersePath(Parent, Name);
}

static const FVerseCodeModelType* FieldType(const FVerseCodeModelClass& Class, const TCHAR* FieldName)
{
	const TSharedPtr<const FVerseCodeModelField> Field = Class.GetField(FieldName).Pin();
	return Field.IsValid() ? &Field->GetType() : nullptr;
}

} // namespace UE::VerseCodeModel::Tests

// -----------------------------------------------------------------------------------------------------
// Renaming a class moves it and its members, respells every class that names it, held or loaded for
// the purpose, keeps the compiled path for the writer, and writes the new name everywhere.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelRenameClassTest, "System.VerseCodeModel.Class.RenameClass", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelRenameClassTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;

	const FVerseCodeModelTestScope Scope(RenameClassSnippet, { RenameClassFarSnippet });
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
	const UE::Core::FVersePath OldPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("rename_cls_old"));
	const UE::Core::FVersePath NewPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("rename_cls_new"));

	// The holder is held before the rename; the child and the far class only by the rename itself.
	const TSharedPtr<FVerseCodeModelClass> Old = Scope.FindSubjectClass(*this, TEXT("rename_cls_old"));
	const TSharedPtr<FVerseCodeModelClass> Holder = Scope.FindSubjectClass(*this, TEXT("rename_cls_holder"));
	if (!Old.IsValid() || !Holder.IsValid())
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelField> Count = Old->GetMutableField(TEXT("Count")).Pin();
	TestEqual(TEXT("The rename answers the new path"), CodeModel.RenameClass(OldPath, TEXT("rename_cls_new")), NewPath);

	TestTrue(TEXT("The instance is found at the new path"), CodeModel.FindClass(NewPath).Pin() == Old);
	TestTrue(TEXT("And still at the path it was built under"), CodeModel.FindClass(OldPath).Pin() == Old);
	TestEqual(TEXT("The class's path"), Old->GetVersePath(), NewPath);
	TestEqual(TEXT("The class's source path"), Old->GetSourceVersePath(), OldPath);
	TestTrue(TEXT("The class is modified"), Old->IsModified());
	if (TestNotNull(TEXT("Count"), Count.Get()))
	{
		TestEqual(TEXT("The member's path follows"), Count->GetVersePath(), ChildPath(NewPath, TEXT("Count")));
		TestEqual(TEXT("The member's source path stays"), Count->GetSourceVersePath(), ChildPath(OldPath, TEXT("Count")));
		TestTrue(TEXT("The member is found at its new path"), CodeModel.FindField(Count->GetVersePath()).Pin() == Count);
	}

	TestTrue(TEXT("The new path is a class to the query"), CodeModel.Query().GetVersePathKind(NewPath) == EVersePathKind::Class);
	TArray<UE::Core::FVersePath> AllClasses;
	CodeModel.Query().GatherAllClassVersePaths(AllClasses);
	TestTrue(TEXT("The class is listed under its new path"), AllClasses.Contains(NewPath));
	TestFalse(TEXT("And no longer under the old one"), AllClasses.Contains(OldPath));
	TestFalse(TEXT("The program alone does not have the new path yet"), CodeModel.Program().HasVersePath(NewPath));

	if (const TSharedPtr<FVerseCodeModelClass> Child = Scope.FindSubjectClass(*this, TEXT("rename_cls_child")))
	{
		TestTrue(TEXT("The child's supertype follows"), Child->GetSupertypes().Num() == 1 && Child->GetSupertypes()[0].GetVersePath() == NewPath);
		TestTrue(TEXT("The child is a subtype of the new path"), Child->IsSubtypeOf(NewPath));
		TArray<UE::Core::FVersePath> Supertypes;
		CodeModel.Query().GatherSupertypes(Child->GetVersePath(), Supertypes);
		TestTrue(TEXT("And to the query"), Supertypes.Contains(NewPath));
		TestTrue(TEXT("The child is modified"), Child->IsModified());
		if (const TSharedPtr<const FVerseCodeModelField> Override = Child->GetField(TEXT("Count")).Pin())
		{
			TestEqual(TEXT("The override points at the moved member"), Override->GetOverriddenVersePath(), ChildPath(NewPath, TEXT("Count")));
		}

		TArray<UE::Core::FVersePath> Implementors;
		CodeModel.Query().GatherImplementors(NewPath, Implementors);
		TestTrue(TEXT("The child implements the new path"), Implementors.Contains(Child->GetVersePath()));
	}

	if (const FVerseCodeModelType* Single = FieldType(*Holder, TEXT("Single")))
	{
		TestEqual(TEXT("A declared type follows"), Single->GetVersePath(), NewPath);
	}
	if (const FVerseCodeModelType* Many = FieldType(*Holder, TEXT("Many")))
	{
		TestTrue(TEXT("Under a former too"), Many->GetKind() == EVerseCodeModelTypeKind::Array && Many->GetVersePath() == NewPath);
	}
	if (const TSharedPtr<const FVerseCodeModelField> Single = Holder->GetField(TEXT("Single")).Pin())
	{
		const TSharedPtr<const FVerseCodeModelArchetypeValue> Archetype = CastNode<FVerseCodeModelArchetypeValue>(Single->GetValue().Pin());
		if (TestNotNull(TEXT("Single holds an archetype"), Archetype.Get()))
		{
			TestEqual(TEXT("The archetype's class follows"), Archetype->GetTypeVersePath(), NewPath);
			TestFalse(TEXT("Without counting as an edit of the value"), Archetype->IsModified());
		}
	}
	if (const TSharedPtr<const FVerseCodeModelFunction> Build = Holder->GetFunction(TEXT("Build")).Pin())
	{
		TestTrue(TEXT("A parameter type follows"), Build->GetParameters().Num() == 1 && Build->GetParameters()[0].Type.GetVersePath() == NewPath);
		TestEqual(TEXT("The return type text follows"), Build->GetReturnTypeText(), FString(TEXT("rename_cls_new")));
		TestTrue(TEXT("The body text follows"), StripWhitespace(Build->GetBodyText()).Contains(TEXT("rename_cls_new{Count:=Seed.Count}")) && !Build->GetBodyText().Contains(TEXT("rename_cls_old")));
		if (const TSharedPtr<const FVerseCodeModelBlockExpr> Body = Build->GetBody().Pin())
		{
			const TArray<const FVerseCodeModelArchetypeExpr*> Archetypes = Body->FindAll<FVerseCodeModelArchetypeExpr>();
			TestTrue(TEXT("The body's archetype keeps its type resolved, under the new path"), Archetypes.Num() == 1 && Archetypes[0]->GetTypeVersePath() == NewPath && Archetypes[0]->GetTypeText() == TEXT("rename_cls_new"));
			const TArray<const FVerseCodeModelDefinitionExpr*> Definitions = Body->FindAll<FVerseCodeModelDefinitionExpr>();
			TestTrue(TEXT("The local's declared type follows"), Definitions.Num() == 1 && Definitions[0]->GetDeclaredTypeText() == TEXT("rename_cls_new"));
			TestFalse(TEXT("The body is not an edit"), Body->IsModified());
		}
	}
	TestTrue(TEXT("The holder is modified"), Holder->IsModified());

	const TSharedPtr<FVerseCodeModelClass> Far = Scope.FindSubjectClass(*this, TEXT("rename_cls_far"));
	if (Far.IsValid())
	{
		TestTrue(TEXT("The far class, loaded by the rename, is modified"), Far->IsModified());
		if (const FVerseCodeModelType* Target = FieldType(*Far, TEXT("Target")))
		{
			TestEqual(TEXT("And respelled"), Target->GetVersePath(), NewPath);
		}
	}

	if (const TSharedPtr<FVerseCodeModelClass> Unrelated = Scope.FindSubjectClass(*this, TEXT("rename_cls_unrelated")))
	{
		TestFalse(TEXT("A class that never named it is untouched"), Unrelated->IsModified());
	}


	TArray<UE::Core::FVersePath> Saved;
	CodeModel.Query().GatherSavedWith(NewPath, Saved);
	TestTrue(TEXT("The classes respelled are saved with the renamed one"),
		Saved.Contains(FVerseCodeModelTestScope::MakeTestVersePath(TEXT("rename_cls_child")))
		&& Saved.Contains(Holder->GetVersePath())
		&& Saved.Contains(FVerseCodeModelTestScope::MakeTestVersePath(TEXT("rename_cls_far"))));

	FString Source;
	FString FarSource;
	if (Scope.RegenerateSource(*this, TEXT("rename_cls_new"), Source) && Scope.RegenerateSource(*this, TEXT("rename_cls_far"), FarSource))
	{
		const FString Stripped = StripWhitespace(Source);
		TestTrue(TEXT("The declaration is renamed"), Stripped.Contains(TEXT("rename_cls_new<public>:=class:")));
		TestTrue(TEXT("Its own reference is respelled"), Stripped.Contains(TEXT("Make<public>():rename_cls_new=rename_cls_new{Count:=2}")));
		TestTrue(TEXT("The super list is respelled"), Stripped.Contains(TEXT("rename_cls_child<public>:=class(rename_cls_new):")));
		TestTrue(TEXT("A declared type and its archetype are respelled"), Stripped.Contains(TEXT("Single<public>:rename_cls_new=rename_cls_new{}")));
		TestTrue(TEXT("A type under a former is respelled"), Stripped.Contains(TEXT("Many<public>:[]rename_cls_new=array{}")));
		TestTrue(TEXT("A signature is respelled"), Stripped.Contains(TEXT("Build<public>(Seed:rename_cls_new):rename_cls_new=")));
		TestTrue(TEXT("A body is respelled"), Stripped.Contains(TEXT("Local:rename_cls_new=rename_cls_new{Count:=Seed.Count}")));
		TestFalse(TEXT("Nothing spells the old name"), Stripped.Contains(TEXT("rename_cls_old")));
		TestTrue(TEXT("The helper is left alone"), Stripped.Contains(TEXT("rename_cls_helper<public>():int=1")));
		TestTrue(TEXT("The far file is respelled"), StripWhitespace(FarSource).Contains(TEXT("Target<public>:rename_cls_new=rename_cls_new{}")));

		// The build that sees the save: the handles stay, the new path is the compiled one, nothing is left to write.
		if (TestTrue(TEXT("The regenerated sources compile"), Scope.RecompileWithTexts(Source, { FarSource })))
		{
			TestTrue(TEXT("The instance survives the build at its new path"), CodeModel.FindClass(NewPath).Pin() == Old);
			TestFalse(TEXT("The old path is gone"), CodeModel.FindClass(OldPath).IsValid());
			TestEqual(TEXT("The new path is the source path now"), Old->GetSourceVersePath(), NewPath);
			TestFalse(TEXT("The class is no longer modified"), Old->IsModified());
			TestFalse(TEXT("Nor the holder"), Holder->IsModified());
			TestFalse(TEXT("Nor the far class"), !Far.IsValid() || Far->IsModified());
			if (Count.IsValid())
			{
				TestEqual(TEXT("The member handle survives, under the new path"), Count->GetSourceVersePath(), ChildPath(NewPath, TEXT("Count")));
			}
		}
	}

	return true;
}

// -----------------------------------------------------------------------------------------------------
// A build that did not see the rename puts the class back under its compiled path, the classes that
// named it back to what the program spells.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelRenameClassDiscardedByBuildTest, "System.VerseCodeModel.Class.RenameClassDiscardedByBuild", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelRenameClassDiscardedByBuildTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;

	const FVerseCodeModelTestScope Scope(RenameClassSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
	const UE::Core::FVersePath OldPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("rename_cls_old"));
	const UE::Core::FVersePath NewPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("rename_cls_new"));

	const TSharedPtr<FVerseCodeModelClass> Old = Scope.FindSubjectClass(*this, TEXT("rename_cls_old"));
	const TSharedPtr<FVerseCodeModelClass> Holder = Scope.FindSubjectClass(*this, TEXT("rename_cls_holder"));
	if (!Old.IsValid() || !Holder.IsValid())
	{
		return false;
	}

	TestEqual(TEXT("The rename answers the new path"), CodeModel.RenameClass(OldPath, TEXT("rename_cls_new")), NewPath);
	if (!TestTrue(TEXT("The unchanged sources compile"), Scope.Recompile()))
	{
		return false;
	}

	TestTrue(TEXT("The instance is back at its compiled path"), CodeModel.FindClass(OldPath).Pin() == Old);
	TestFalse(TEXT("The new path names nothing"), CodeModel.FindClass(NewPath).IsValid());
	TestEqual(TEXT("The class's path"), Old->GetVersePath(), OldPath);
	TestFalse(TEXT("The class is not modified"), Old->IsModified());
	TestFalse(TEXT("Nor the holder"), Holder->IsModified());
	if (const FVerseCodeModelType* Single = FieldType(*Holder, TEXT("Single")))
	{
		TestEqual(TEXT("The holder spells what the program does"), Single->GetVersePath(), OldPath);
	}

	TArray<UE::Core::FVersePath> AllClasses;
	CodeModel.Query().GatherAllClassVersePaths(AllClasses);
	TestTrue(TEXT("The class is listed under its compiled path alone"), AllClasses.Contains(OldPath) && !AllClasses.Contains(NewPath));

	return true;
}

// -----------------------------------------------------------------------------------------------------
// What a rename refuses, and the one taken name it allows: the class's own compiled name, which undoes
// the rename.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelRenameClassRefusedTest, "System.VerseCodeModel.Class.RenameClassRefused", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelRenameClassRefusedTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;

	const FVerseCodeModelTestScope Scope(RenameClassSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
	const UE::Core::FVersePath OldPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("rename_cls_old"));
	const UE::Core::FVersePath NewPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("rename_cls_new"));

	const TSharedPtr<FVerseCodeModelClass> Old = Scope.FindSubjectClass(*this, TEXT("rename_cls_old"));
	const TSharedPtr<FVerseCodeModelClass> Holder = Scope.FindSubjectClass(*this, TEXT("rename_cls_holder"));
	const TSharedPtr<FVerseCodeModelClass> Unrelated = Scope.FindSubjectClass(*this, TEXT("rename_cls_unrelated"));
	if (!Old.IsValid() || !Holder.IsValid() || !Unrelated.IsValid())
	{
		return false;
	}

	TestFalse(TEXT("Not an identifier"), CodeModel.RenameClass(OldPath, TEXT("9bad")).IsValid());
	TestFalse(TEXT("A class's name"), CodeModel.RenameClass(OldPath, TEXT("rename_cls_unrelated")).IsValid());
	TestFalse(TEXT("A function's name"), CodeModel.RenameClass(OldPath, TEXT("rename_cls_helper")).IsValid());
	TestFalse(TEXT("No class at the path"), CodeModel.RenameClass(FVerseCodeModelTestScope::MakeTestVersePath(TEXT("rename_cls_none")), TEXT("rename_cls_new")).IsValid());
	TestEqual(TEXT("The same name is nothing to do"), CodeModel.RenameClass(OldPath, TEXT("rename_cls_old")), OldPath);
	TestFalse(TEXT("And no edit"), Old->IsModified());

	TestEqual(TEXT("The rename answers the new path"), CodeModel.RenameClass(OldPath, TEXT("rename_cls_new")), NewPath);
	TestFalse(TEXT("The path taken is refused"), CodeModel.RenameClass(Unrelated->GetVersePath(), TEXT("rename_cls_new")).IsValid());

	const UE::Core::FVersePath UnrelatedPath = Unrelated->GetVersePath();
	TestEqual(TEXT("The freed name may be taken"), CodeModel.RenameClass(UnrelatedPath, TEXT("rename_cls_old")), OldPath);
	TestTrue(TEXT("The path names the class now at it"), CodeModel.FindClass(OldPath).Pin() == Unrelated);
	TestTrue(TEXT("The renamed class is still at its new path"), CodeModel.FindClass(NewPath).Pin() == Old);
	TestFalse(TEXT("The compiled name cannot be taken back while another class has it"), CodeModel.RenameClass(NewPath, TEXT("rename_cls_old")).IsValid());
	TestEqual(TEXT("The other class may go back"), CodeModel.RenameClass(OldPath, TEXT("rename_cls_unrelated")), UnrelatedPath);
	TestFalse(TEXT("And is unmodified again"), Unrelated->IsModified());

	const UE::Core::FVersePath NewerPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("rename_cls_newer"));
	TestEqual(TEXT("A second rename"), CodeModel.RenameClass(NewPath, TEXT("rename_cls_newer")), NewerPath);
	TestEqual(TEXT("Keeps the compiled path as the source"), Old->GetSourceVersePath(), OldPath);
	TestFalse(TEXT("The path in between names nothing"), CodeModel.FindClass(NewPath).IsValid());
	if (const FVerseCodeModelType* Single = FieldType(*Holder, TEXT("Single")))
	{
		TestEqual(TEXT("The holder follows the second rename"), Single->GetVersePath(), NewerPath);
	}

	FString Source;
	if (Scope.RegenerateSource(*this, TEXT("rename_cls_newer"), Source))
	{
		const FString Stripped = StripWhitespace(Source);
		TestTrue(TEXT("The last name is written"), Stripped.Contains(TEXT("rename_cls_newer<public>:=class:")) && Stripped.Contains(TEXT("Single<public>:rename_cls_newer=rename_cls_newer{}")));
		TestFalse(TEXT("Neither earlier name is"), Stripped.Contains(TEXT("rename_cls_old")) || Stripped.Contains(TEXT("rename_cls_new<")) || Stripped.Contains(TEXT("rename_cls_new=")));
	}

	TestEqual(TEXT("The compiled name may be taken back"), CodeModel.RenameClass(NewerPath, TEXT("rename_cls_old")), OldPath);
	TestFalse(TEXT("Which leaves the class unmodified"), Old->IsModified());
	TestFalse(TEXT("And the holder"), Holder->IsModified());
	TestTrue(TEXT("Found at its compiled path"), CodeModel.FindClass(OldPath).Pin() == Old);

	return true;
}

// -----------------------------------------------------------------------------------------------------
// Two classes swap names through a temporary one, with no build between: each is found at the path it
// has now, the writer respells by what each name resolved to, and the regenerated file compiles.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelRenameClassSwapTest, "System.VerseCodeModel.Class.RenameClassSwap", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelRenameClassSwapTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;

	const FVerseCodeModelTestScope Scope(RenameClassSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
	const UE::Core::FVersePath OldPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("rename_cls_old"));
	const UE::Core::FVersePath UnrelatedPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("rename_cls_unrelated"));
	const UE::Core::FVersePath TempPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("rename_cls_temp"));

	const TSharedPtr<FVerseCodeModelClass> Old = Scope.FindSubjectClass(*this, TEXT("rename_cls_old"));
	const TSharedPtr<FVerseCodeModelClass> Unrelated = Scope.FindSubjectClass(*this, TEXT("rename_cls_unrelated"));
	const TSharedPtr<FVerseCodeModelClass> Holder = Scope.FindSubjectClass(*this, TEXT("rename_cls_holder"));
	if (!Old.IsValid() || !Unrelated.IsValid() || !Holder.IsValid())
	{
		return false;
	}

	TestEqual(TEXT("First to a temporary name"), CodeModel.RenameClass(OldPath, TEXT("rename_cls_temp")), TempPath);
	TestEqual(TEXT("The other takes the freed name"), CodeModel.RenameClass(UnrelatedPath, TEXT("rename_cls_old")), OldPath);
	TestEqual(TEXT("The first takes the name the other left"), CodeModel.RenameClass(TempPath, TEXT("rename_cls_unrelated")), UnrelatedPath);

	TestTrue(TEXT("Each path names the class now at it"), CodeModel.FindClass(OldPath).Pin() == Unrelated && CodeModel.FindClass(UnrelatedPath).Pin() == Old);
	TestFalse(TEXT("The temporary name is gone"), CodeModel.FindClass(TempPath).IsValid());
	TestTrue(TEXT("Each keeps its compiled path"), Old->GetSourceVersePath() == OldPath && Unrelated->GetSourceVersePath() == UnrelatedPath);
	TestTrue(TEXT("The new path is a class to the query"), CodeModel.Query().GetVersePathKind(UnrelatedPath) == EVersePathKind::Class);
	if (const FVerseCodeModelType* Single = FieldType(*Holder, TEXT("Single")))
	{
		TestEqual(TEXT("The holder follows the class, not the name"), Single->GetVersePath(), UnrelatedPath);
	}

	TArray<UE::Core::FVersePath> AllClasses;
	CodeModel.Query().GatherAllClassVersePaths(AllClasses);
	TestTrue(TEXT("Both names are listed once"), AllClasses.Contains(OldPath) && AllClasses.Contains(UnrelatedPath) && !AllClasses.Contains(TempPath));
	TestEqual(TEXT("And nothing twice"), AllClasses.Num(), TSet<UE::Core::FVersePath>(AllClasses).Num());

	FString Source;
	if (Scope.RegenerateSource(*this, TEXT("rename_cls_old"), Source))
	{
		const FString Stripped = StripWhitespace(Source);
		TestTrue(TEXT("The first class is declared under the other's name, with its own members"), Stripped.Contains(TEXT("rename_cls_unrelated<public>:=class:Count<public>:int=1")));
		TestTrue(TEXT("The other under the first's"), Stripped.Contains(TEXT("rename_cls_old<public>:=class:Value<public>:int=1")));
		TestTrue(TEXT("Each reference follows the class it resolved to"), Stripped.Contains(TEXT("Single<public>:rename_cls_unrelated=rename_cls_unrelated{}")) && Stripped.Contains(TEXT("rename_cls_child<public>:=class(rename_cls_unrelated):")));

		if (TestTrue(TEXT("The regenerated source compiles"), Scope.RecompileWithTexts(Source)))
		{
			TestTrue(TEXT("The handles survive under their new paths"), CodeModel.FindClass(OldPath).Pin() == Unrelated && CodeModel.FindClass(UnrelatedPath).Pin() == Old);
			TestTrue(TEXT("Which are the compiled paths now"), Old->GetSourceVersePath() == UnrelatedPath && Unrelated->GetSourceVersePath() == OldPath);
			TestFalse(TEXT("Nothing is left to write"), Old->IsModified() || Unrelated->IsModified() || Holder->IsModified());
			TestNotNull(TEXT("The first class still has its member"), Old->GetField(TEXT("Count")).Pin().Get());
		}
	}

	return true;
}

// -----------------------------------------------------------------------------------------------------
// A swap that no build saw goes back whole: the program still declares both compiled paths, and each
// handle refreshes from its own class rather than from the one that took its name.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelRenameClassSwapDiscardedByBuildTest, "System.VerseCodeModel.Class.RenameClassSwapDiscardedByBuild", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelRenameClassSwapDiscardedByBuildTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;

	const FVerseCodeModelTestScope Scope(RenameClassSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
	const UE::Core::FVersePath OldPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("rename_cls_old"));
	const UE::Core::FVersePath UnrelatedPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("rename_cls_unrelated"));

	const TSharedPtr<FVerseCodeModelClass> Old = Scope.FindSubjectClass(*this, TEXT("rename_cls_old"));
	const TSharedPtr<FVerseCodeModelClass> Unrelated = Scope.FindSubjectClass(*this, TEXT("rename_cls_unrelated"));
	if (!Old.IsValid() || !Unrelated.IsValid())
	{
		return false;
	}

	TestTrue(TEXT("The swap goes through"),
		CodeModel.RenameClass(OldPath, TEXT("rename_cls_temp")).IsValid()
		&& CodeModel.RenameClass(UnrelatedPath, TEXT("rename_cls_old")).IsValid()
		&& CodeModel.RenameClass(FVerseCodeModelTestScope::MakeTestVersePath(TEXT("rename_cls_temp")), TEXT("rename_cls_unrelated")).IsValid());
	if (!TestTrue(TEXT("The unchanged sources compile"), Scope.Recompile()))
	{
		return false;
	}

	TestTrue(TEXT("Each handle is back at its compiled path"), CodeModel.FindClass(OldPath).Pin() == Old && CodeModel.FindClass(UnrelatedPath).Pin() == Unrelated);
	TestTrue(TEXT("With its own members"), Old->GetField(TEXT("Count")).Pin().IsValid() && Unrelated->GetField(TEXT("Value")).Pin().IsValid());
	TestFalse(TEXT("And nothing to write"), Old->IsModified() || Unrelated->IsModified());

	return true;
}

// -----------------------------------------------------------------------------------------------------
// A member rename after a class rename: both are written, and the member's source path stays under
// the class's compiled path.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelRenameClassThenMemberTest, "System.VerseCodeModel.Class.RenameClassThenMember", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelRenameClassThenMemberTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;

	const FVerseCodeModelTestScope Scope(RenameClassSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
	const UE::Core::FVersePath OldPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("rename_cls_old"));
	const UE::Core::FVersePath NewPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("rename_cls_new"));

	const TSharedPtr<FVerseCodeModelClass> Old = Scope.FindSubjectClass(*this, TEXT("rename_cls_old"));
	if (!Old.IsValid())
	{
		return false;
	}

	TestEqual(TEXT("The rename answers the new path"), CodeModel.RenameClass(OldPath, TEXT("rename_cls_new")), NewPath);
	TestTrue(TEXT("The member renames"), Old->RenameField(TEXT("Count"), TEXT("Total")).bOk);

	const TSharedPtr<const FVerseCodeModelField> Total = Old->GetField(TEXT("Total")).Pin();
	if (TestNotNull(TEXT("Total"), Total.Get()))
	{
		TestEqual(TEXT("The member's path"), Total->GetVersePath(), ChildPath(NewPath, TEXT("Total")));
		TestEqual(TEXT("The member's source path"), Total->GetSourceVersePath(), ChildPath(OldPath, TEXT("Count")));
	}

	if (const TSharedPtr<FVerseCodeModelClass> Child = Scope.FindSubjectClass(*this, TEXT("rename_cls_child")))
	{
		TestNotNull(TEXT("The child's override follows the member"), Child->GetField(TEXT("Total")).Pin().Get());
	}

	FString Source;
	if (Scope.RegenerateSource(*this, TEXT("rename_cls_new"), Source))
	{
		const FString Stripped = StripWhitespace(Source);
		TestTrue(TEXT("Both renames are written"), Stripped.Contains(TEXT("rename_cls_new<public>:=class:")) && Stripped.Contains(TEXT("Total<public>:int=1")) && Stripped.Contains(TEXT("Total<override>:int=3")));
		TestFalse(TEXT("The old class name is gone"), Stripped.Contains(TEXT("rename_cls_old")));
	}

	return true;
}

// -----------------------------------------------------------------------------------------------------
// A class of another module spelled the same is a different class: what names it is loaded, since its
// file spells the name, but left as it is.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelRenameClassOtherModuleTest, "System.VerseCodeModel.Class.RenameClassOtherModule", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelRenameClassOtherModuleTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;

	const FVerseCodeModelTestScope Scope(RenameClassTwoModulesSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
	const UE::Core::FVersePath OldPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("rename_cls_a/rename_cls_old"));
	const UE::Core::FVersePath NewPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("rename_cls_a/rename_cls_new"));
	const UE::Core::FVersePath OtherPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("rename_cls_b/rename_cls_old"));

	TestEqual(TEXT("The rename answers the new path"), CodeModel.RenameClass(OldPath, TEXT("rename_cls_new")), NewPath);

	if (const TSharedPtr<FVerseCodeModelClass> Holder = Scope.FindSubjectClass(*this, TEXT("rename_cls_a/rename_cls_a_holder")))
	{
		TestTrue(TEXT("The holder of the renamed class follows"), Holder->IsModified());
		if (const FVerseCodeModelType* Single = FieldType(*Holder, TEXT("Single")))
		{
			TestEqual(TEXT("To the new path"), Single->GetVersePath(), NewPath);
		}
	}

	const TSharedPtr<FVerseCodeModelClass> OtherHolder = Scope.FindSubjectClass(*this, TEXT("rename_cls_b/rename_cls_b_holder"));
	if (OtherHolder.IsValid())
	{
		TestFalse(TEXT("The other module's holder is untouched"), OtherHolder->IsModified());
		if (const TSharedPtr<const FVerseCodeModelFunction> Build = OtherHolder->GetFunction(TEXT("Build")).Pin())
		{
			TestEqual(TEXT("Its texts still spell its class"), Build->GetReturnTypeText(), FString(TEXT("rename_cls_old")));
			TestTrue(TEXT("Its body too"), Build->GetBodyText().Contains(TEXT("rename_cls_old")) && !Build->GetBodyText().Contains(TEXT("rename_cls_new")));
		}
		if (const FVerseCodeModelType* Single = FieldType(*OtherHolder, TEXT("Single")))
		{
			TestEqual(TEXT("Its types still name their class"), Single->GetVersePath(), OtherPath);
		}
	}
	if (const TSharedPtr<FVerseCodeModelClass> Other = Scope.FindSubjectClass(*this, TEXT("rename_cls_b/rename_cls_old")))
	{
		TestFalse(TEXT("The other module's class is untouched"), Other->IsModified());
	}

	TArray<UE::Core::FVersePath> Saved;
	CodeModel.Query().GatherSavedWith(NewPath, Saved);
	TestFalse(TEXT("Nothing of the other module is saved with the rename"), OtherHolder.IsValid() && Saved.Contains(OtherHolder->GetVersePath()));

	FString Source;
	if (Scope.RegenerateSource(*this, TEXT("rename_cls_a/rename_cls_new"), Source))
	{
		const FString Stripped = StripWhitespace(Source);
		TestTrue(TEXT("The renamed module spells the new name"), Stripped.Contains(TEXT("rename_cls_new<public>:=class:")) && Stripped.Contains(TEXT("Single<public>:rename_cls_new=rename_cls_new{}")));
		TestTrue(TEXT("The other module keeps its own"), Stripped.Contains(TEXT("Build<public>(Seed:rename_cls_old):rename_cls_old=rename_cls_old{Count:=Seed.Count}")));
	}

	return true;
}

// -----------------------------------------------------------------------------------------------------
// A body read from text alone names the class by spelling only: the rename respells its nodes with its
// text, and leaves them unresolved.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelRenameClassUnresolvedBodyTest, "System.VerseCodeModel.Class.RenameClassUnresolvedBody", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelRenameClassUnresolvedBodyTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;

	const FVerseCodeModelTestScope Scope(RenameClassSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
	const UE::Core::FVersePath OldPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("rename_cls_old"));
	const UE::Core::FVersePath NewPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("rename_cls_new"));

	const TSharedPtr<FVerseCodeModelClass> Holder = Scope.FindSubjectClass(*this, TEXT("rename_cls_holder"));
	const TSharedPtr<FVerseCodeModelFunction> Build = Holder.IsValid() ? Holder->GetMutableFunction(TEXT("Build")).Pin() : nullptr;
	if (!TestNotNull(TEXT("Build"), Build.Get()))
	{
		return false;
	}

	if (!TestTrue(TEXT("The body is replaced from text"), Build->SetBodyText(TEXT("Kind := rename_cls_old\nMade := rename_cls_old{Count := Seed.Count}\nMade"))))
	{
		return false;
	}

	const auto CountIdentifiers = [&Build](FName Name, bool bResolved)
	{
		int32 Num = 0;
		if (const TSharedPtr<const FVerseCodeModelBlockExpr> Body = Build->GetBody().Pin())
		{
			for (const FVerseCodeModelIdentifierExpr* Identifier : Body->FindAll<FVerseCodeModelIdentifierExpr>())
			{
				Num += Identifier->GetName() == Name && Identifier->GetReferentVersePath().IsValid() == bResolved ? 1 : 0;
			}
		}
		return Num;
	};
	const auto CountArchetypes = [&Build](const TCHAR* TypeText, bool bResolved)
	{
		int32 Num = 0;
		if (const TSharedPtr<const FVerseCodeModelBlockExpr> Body = Build->GetBody().Pin())
		{
			for (const FVerseCodeModelArchetypeExpr* Archetype : Body->FindAll<FVerseCodeModelArchetypeExpr>())
			{
				Num += Archetype->GetTypeText() == TypeText && Archetype->GetTypeVersePath().IsValid() == bResolved ? 1 : 0;
			}
		}
		return Num;
	};

	TestEqual(TEXT("The new body names the class by an unresolved identifier"), CountIdentifiers(TEXT("rename_cls_old"), false), 1);
	TestEqual(TEXT("And by an unresolved archetype"), CountArchetypes(TEXT("rename_cls_old"), false), 1);

	TestEqual(TEXT("The rename answers the new path"), CodeModel.RenameClass(OldPath, TEXT("rename_cls_new")), NewPath);

	TestTrue(TEXT("The body text follows"), Build->GetBodyText().Contains(TEXT("rename_cls_new")) && !Build->GetBodyText().Contains(TEXT("rename_cls_old")));
	TestEqual(TEXT("The identifier spells the new name, still unresolved"), CountIdentifiers(TEXT("rename_cls_new"), false), 1);
	TestEqual(TEXT("No identifier spells the old name"), CountIdentifiers(TEXT("rename_cls_old"), false) + CountIdentifiers(TEXT("rename_cls_old"), true), 0);
	TestEqual(TEXT("The archetype spells the new name, still unresolved"), CountArchetypes(TEXT("rename_cls_new"), false), 1);
	TestEqual(TEXT("No archetype spells the old name"), CountArchetypes(TEXT("rename_cls_old"), false) + CountArchetypes(TEXT("rename_cls_old"), true), 0);

	return true;
}

// -----------------------------------------------------------------------------------------------------
// A parametric class renamed: its declaration, which spells the name as a function's, and every place that gives the
// class type arguments, in a supertype, a declared type, an archetype and another class's type argument.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelRenameParametricClassTest, "System.VerseCodeModel.Class.RenameParametricClass", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelRenameParametricClassTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;

	const FVerseCodeModelTestScope Scope(TEXT(R"(
		rename_par_box<public>(t:type) := class:
		    Held<public>:?t = false

		rename_par_int<public> := class<concrete>(rename_par_box(int)) {}

		rename_par_nested<public> := class<concrete>(rename_par_box(rename_par_box(int))) {}

		rename_par_holder<public> := class<concrete>:
		    Single<public>:rename_par_box(int) = rename_par_box(int){}
		    Several<public>:[]rename_par_box(int) = array{rename_par_box(int){}}
		    Make<public>():rename_par_box(int) = rename_par_box(int){}
	)"));
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
	const UE::Core::FVersePath OldPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("rename_par_box"));
	const UE::Core::FVersePath NewPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("rename_par_crate"));
	const TSharedPtr<FVerseCodeModelClass> Box = Scope.FindSubjectClass(*this, TEXT("rename_par_box"));
	const TSharedPtr<FVerseCodeModelClass> Holder = Scope.FindSubjectClass(*this, TEXT("rename_par_holder"));
	if (!Box.IsValid() || !Holder.IsValid())
	{
		return false;
	}

	TestEqual(TEXT("The rename answers the new path"), CodeModel.RenameClass(OldPath, TEXT("rename_par_crate")), NewPath);

	FString Regenerated;
	if (!Scope.RegenerateSource(*this, TEXT("rename_par_crate"), Regenerated))
	{
		return false;
	}

	AddInfo(FString::Printf(TEXT("Parametric class renamed:\n%s"), *Regenerated));
	const FString Stripped = StripWhitespace(Regenerated);
	TestTrue(TEXT("The declaration takes the new name and keeps its type parameter"), Stripped.Contains(TEXT("rename_par_crate<public>(t:type):=class:")));
	TestTrue(TEXT("A supertype spells the new name, as does its own type argument"), Stripped.Contains(TEXT("(rename_par_crate(int)){}")) && Stripped.Contains(TEXT("(rename_par_crate(rename_par_crate(int))){}")));
	TestTrue(TEXT("A declared type and an archetype spell it"), Stripped.Contains(TEXT("Single<public>:rename_par_crate(int)=rename_par_crate(int){}")));
	TestFalse(TEXT("Nothing spells the old name"), Stripped.Contains(TEXT("rename_par_box")));

	if (!TestTrue(TEXT("The regenerated file compiles"), Scope.RecompileWithTexts(Regenerated)))
	{
		return false;
	}

	TestTrue(TEXT("The same class nodes are back after the build"), Scope.FindSubjectClass(*this, TEXT("rename_par_crate")) == Box && Scope.FindSubjectClass(*this, TEXT("rename_par_holder")) == Holder);
	TestFalse(TEXT("Nothing is left modified"), Box->IsModified() || Holder->IsModified());
	return !HasAnyErrors();
}

#endif // WITH_AUTOMATION_TESTS
