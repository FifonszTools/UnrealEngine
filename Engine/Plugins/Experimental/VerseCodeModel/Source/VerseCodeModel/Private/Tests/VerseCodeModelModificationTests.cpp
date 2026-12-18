// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Api/VerseCodeModelQuery.h"
#include "Api/VerseCodeModelSource.h"
#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Containers/UnrealString.h"
#include "Containers/VersePath.h"
#include "Nodes/VerseCodeModelClass.h"
#include "Nodes/VerseCodeModelField.h"
#include "Nodes/VerseCodeModelFunction.h"
#include "Nodes/VerseCodeModelMember.h"
#include "Nodes/VerseCodeModelNode.h"
#include "Nodes/VerseCodeModelValue.h"
#include "Templates/Function.h"
#include "Templates/SharedPointer.h"
#include "Tests/VerseCodeModelTestDescription.h"
#include "Types/VerseCodeModelAccess.h"
#include "Types/VerseCodeModelPath.h"
#include "Types/VerseCodeModelType.h"
#include "VerseCodeModel.h"
#include "VerseCodeModelTestScope.h"

// Every edit the public API offers, made in memory and checked twice: before any build, against what the model and its
// queries answer, and after a save and a build of the same model, against what it reads back. What the model says
// before the build is what a user works with while nothing compiles; the build proves it was right.

namespace UE::VerseCodeModel::Tests
{

/**
 * Saves the edits and builds the same model on what the save wrote, then checks that every named class is the same
 * instance, reads as it did before the build and is left unmodified, and that the queries answer as they did.
 *
 * @param ClassNames			The classes to compare. The first is one of the snippet file's, which the file is regenerated
 *								from: regenerating any class writes every class of its file.
 * @param DescribeQueries		The query answers the edits should have changed, as text; called before and after the build.
 * @param OwnFileClassNames		Classes added to a file of their own, each regenerated into that file for the build and
 *								compared as ClassNames are.
 */
static bool TestSurvivesBuild(FAutomationTestBase& Test, const FVerseCodeModelTestScope& Scope, EVerseCodeModelTestRoot Root,
	TConstArrayView<const TCHAR*> ClassNames, TFunctionRef<FString()> DescribeQueries, TConstArrayView<const TCHAR*> OwnFileClassNames = {})
{
	const FVerseCodeModel& CodeModel = Scope.GetCodeModel();

	TArray<const TCHAR*> ComparedNames(ClassNames.GetData(), ClassNames.Num());
	ComparedNames.Append(OwnFileClassNames.GetData(), OwnFileClassNames.Num());

	TArray<TSharedPtr<FVerseCodeModelClass>> Classes;
	TArray<FString> Before;
	for (const TCHAR* ClassName : ComparedNames)
	{
		const TSharedPtr<FVerseCodeModelClass> Class = CodeModel.FindClass(FVerseCodeModelTestScope::MakeTestVersePath(ClassName, Root)).Pin();
		if (!Test.TestNotNull(*FString::Printf(TEXT("'%s' resolved before the build"), ClassName), Class.Get()))
		{
			return false;
		}
		Classes.Add(Class);
		Before.Add(DescribeClass(*Class));
	}
	const FString QueriesBefore = DescribeQueries();

	FString SourceText;
	if (!Test.TestTrue(TEXT("Regenerated"), CodeModel.Source().RegenerateClassSourceText(Classes[0]->GetVersePath(), SourceText)))
	{
		return false;
	}

	TArray<UE::Core::FVersePath> OwnFileClassPaths;
	for (const TCHAR* ClassName : OwnFileClassNames)
	{
		OwnFileClassPaths.Add(FVerseCodeModelTestScope::MakeTestVersePath(ClassName, Root));
	}

	if (!Test.TestTrue(*FString::Printf(TEXT("What the save writes compiles:\n%s"), *SourceText), Scope.RecompileWithClassFiles(SourceText, OwnFileClassPaths)))
	{
		return false;
	}

	for (int32 Index = 0; Index < ComparedNames.Num(); ++Index)
	{
		const TSharedPtr<FVerseCodeModelClass> After = CodeModel.FindClass(FVerseCodeModelTestScope::MakeTestVersePath(ComparedNames[Index], Root)).Pin();
		if (!Test.TestTrue(*FString::Printf(TEXT("'%s' is the same instance after the build"), ComparedNames[Index]), After.IsValid() && After == Classes[Index]))
		{
			continue;
		}

		TestSameDescription(Test, FString::Printf(TEXT("'%s' as the build reads it"), ComparedNames[Index]), Before[Index], DescribeClass(*After));
		Test.TestFalse(*FString::Printf(TEXT("'%s' is left unmodified"), ComparedNames[Index]), After->IsModified());
	}

	TestSameDescription(Test, TEXT("The queries"), QueriesBefore, DescribeQueries());
	return true;
}

/** Attribute classes need the Epic root: uLang lets only code under an Epic prefix subclass `attribute`. */
static const TCHAR* ClassDeclarationSnippet = TEXT(R"(
	@attribscope_class
	md_marker<public> := class<computes>(attribute) {}

	@attribscope_class
	md_noted<public> := class<computes>(attribute):
	    Note<public>:string = ""
	    Level<public>:int = 0

	md_contract<public> := interface {}

	md_other_contract<public> := interface {}

	md_base<public> := class {}

	md_specified<public> := class<final> {}

	md_accessed<public> := class<concrete> {}

	md_guarded<public> := class<concrete><internal> {}

	md_unstated := class {}

	md_derived<public> := class(md_base, md_contract) {}

	md_plain<public> := class {}

	@md_marker
	md_marked<public> := class {}

	@md_noted{Note := "hello"}
	md_annotated<public> := class {}
)");


/** What the model says each path declares, and whether it has it: a member's path for its kind, a class's for its presence. */
static FString DescribePathKinds(const FVerseCodeModel& CodeModel, EVerseCodeModelTestRoot Root, TConstArrayView<const TCHAR*> RelativePaths)
{
	TArray<FString> Lines;
	for (const TCHAR* RelativePath : RelativePaths)
	{
		const UE::Core::FVersePath VersePath = FVerseCodeModelTestScope::MakeTestVersePath(RelativePath, Root);
		Lines.Add(FString::Printf(TEXT("%s kind=%d has=%d"), RelativePath, static_cast<int32>(CodeModel.Query().GetVersePathKind(VersePath)), CodeModel.Query().HasVersePath(VersePath) ? 1 : 0));
	}

	return FString::Join(Lines, TEXT("\n"));
}

/** Tests what the model says a path declares, before any build. HasVersePath answers for classes only, so a member's path is asked its kind alone. */
static void TestPathKind(FAutomationTestBase& Test, const FVerseCodeModel& CodeModel, const UE::Core::FVersePath& VersePath, EVersePathKind ExpectedKind)
{
	const EVersePathKind Kind = CodeModel.Query().GetVersePathKind(VersePath);
	Test.TestTrue(*FString::Printf(TEXT("'%s' declares kind %d before any build (the model says %d)"), *VersePath.ToString(), static_cast<int32>(ExpectedKind), static_cast<int32>(Kind)),
		Kind == ExpectedKind);
}

static const TCHAR* FieldSnippet = TEXT(R"(
	mf_base<public> := class:
	    Size<public>:float = 1.0
	    Label<public>:string = "base"

	mf_part<public> := struct:
	    Width<public>:int = 1

	mf_holder<public> := class:
	    Part<public>:mf_part = mf_part{Width := 3}

	mf_added<public> := class:
	    Existing<public>:int = 1

	mf_removed<public> := class:
	    Kept<public>:int = 1
	    Gone<public>:int = 2

	mf_renamed<public> := class:
	    Old<public>:int = 1

	mf_retyped<public> := class:
	    Count<public>:int = 1
	    NoInit<public>:int

	mf_stored<public> := class:
	    Plain<public>:int = 1
	    var Mutable<public>:int = 2

	mf_accessed<public> := class:
	    Shown<public>:int = 1
	    Implied:int = 2

	mf_override<public> := class(mf_base) {}

	mf_dropped<public> := class(mf_base):
	    Label<override>:string = "dropped"
)");

static const TCHAR* FunctionSnippet = TEXT(R"(
	mfn_base<public> := class:
	    Step<public>():int = 1
	    Label<public>():string = "base"

	mfn_renamed<public> := class:
	    Old<public>():int = 1

	mfn_removed<public> := class:
	    Kept<public>():int = 1
	    Gone<public>():int = 2

	mfn_signature<public> := class:
	    Shape<public>(X:int, Y:int):int = 0
	    Drop<public>(X:int, Y:int):int = Y
	    Ret<public>():int = 1

	mfn_text<public> := class:
	    Whole<public>(X:int):int = X
	    Body<public>(X:int):int = X

	mfn_accessed<public> := class:
	    Shown<public>():int = 1

	mfn_override<public> := class(mfn_base) {}

	mfn_dropped<public> := class(mfn_base):
	    Label<override>():string = "dropped"
)");

static const TCHAR* ValueSnippet = TEXT(R"(
	using { /Verse.org/Assets }

	mv_kind<public> := enum:
	    Red
	    Green

	mv_state<public> := class<abstract> {}

	mv_idle<public> := class(mv_state) {}

	mv_move<public> := class(mv_state) {}

	mv_tint<public> := struct:
	    R<public>:float = 0.0
	    G<public>:float = 0.0

	mv_scalars<public> := class:
	    Flag<public>:logic = false
	    Count<public>:int = 1
	    Ratio<public>:float = 1.0
	    Name<public>:string = "a"

	mv_archetype<public> := class:
	    Tint<public>:mv_tint = mv_tint{R := 1.0}

	mv_arrays<public> := class:
	    Counts<public>:[]int = array{1, 2, 3}
	    Names<public>:[]string = array{"a", "b", "c"}
	    Tints<public>:[]mv_tint = array{}

	mv_assets<public> := class:
	    M<public>:mesh = MakeAsset(mesh, "/Game/Meshes/Cube.Cube")

	mv_references<public> := class:
	    Kind<public>:mv_kind = mv_kind.Red
	    Child<public>:subtype(mv_state) = mv_idle
)");

/** The file a class added alone is saved to: the local compiler builds only the files a scope starts with. */
static const TCHAR* LifecycleOwnFile = TEXT("# Where ml_imported is saved.");

static const TCHAR* LifecycleSnippet = TEXT(R"(
	ml_base<public> := class:
	    Size<public>:int = 1

	ml_host<public> := class {}

	ml_renamed<public> := class(ml_base) {}

	ml_user<public> := class:
	    Held<public>:ml_renamed = ml_renamed{}

	ml_removed<public> := class {}

	ml_restored<public> := class {}
)");

} // namespace UE::VerseCodeModel::Tests

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelModificationClassDeclarationTest, "System.VerseCodeModel.Modification.ClassDeclaration", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelModificationClassDeclarationTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;

	constexpr EVerseCodeModelTestRoot Root = EVerseCodeModelTestRoot::Epic;
	const FVerseCodeModelTestScope Scope(ClassDeclarationSnippet, Root);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
	const auto PathOf = [](const TCHAR* Name) { return FVerseCodeModelTestScope::MakeTestVersePath(Name, EVerseCodeModelTestRoot::Epic); };

	const TSharedPtr<FVerseCodeModelClass> Specified = Scope.FindSubjectClass(*this, TEXT("md_specified"));
	const TSharedPtr<FVerseCodeModelClass> Accessed = Scope.FindSubjectClass(*this, TEXT("md_accessed"));
	const TSharedPtr<FVerseCodeModelClass> Guarded = Scope.FindSubjectClass(*this, TEXT("md_guarded"));
	const TSharedPtr<FVerseCodeModelClass> Unstated = Scope.FindSubjectClass(*this, TEXT("md_unstated"));
	const TSharedPtr<FVerseCodeModelClass> Derived = Scope.FindSubjectClass(*this, TEXT("md_derived"));
	const TSharedPtr<FVerseCodeModelClass> Plain = Scope.FindSubjectClass(*this, TEXT("md_plain"));
	const TSharedPtr<FVerseCodeModelClass> Marked = Scope.FindSubjectClass(*this, TEXT("md_marked"));
	const TSharedPtr<FVerseCodeModelClass> Annotated = Scope.FindSubjectClass(*this, TEXT("md_annotated"));
	if (!Specified.IsValid() || !Accessed.IsValid() || !Guarded.IsValid() || !Unstated.IsValid() || !Derived.IsValid() || !Plain.IsValid() || !Marked.IsValid() || !Annotated.IsValid())
	{
		return false;
	}

	// Specifiers.
	TestTrue(TEXT("unique added"), Specified->AddSpecifier(EVerseCodeModelClassSpecifier::Unique).bOk);
	TestTrue(TEXT("final removed"), Specified->RemoveSpecifier(EVerseCodeModelClassSpecifier::Final).bOk);
	TestTrue(TEXT("The specifiers read as the save writes them"),
		Specified->HasSpecifier(EVerseCodeModelClassSpecifier::Unique) && !Specified->HasSpecifier(EVerseCodeModelClassSpecifier::Final));

	// Access, of the class and of its constructor.
	TestTrue(TEXT("A stated level is changed"), Accessed->SetAccess(EVerseCodeModelAccess::Internal).bOk);
	TestTrue(TEXT("A constructor level is stated"), Accessed->SetConstructorAccess(EVerseCodeModelAccess::Internal).bOk);
	TestTrue(TEXT("A stated constructor level is cleared"), Guarded->ClearConstructorAccess().bOk);
	TestTrue(TEXT("A class stating nothing takes a level"), Unstated->SetAccess(EVerseCodeModelAccess::Public).bOk);
	TestTrue(TEXT("The new level reads at once"), Accessed->GetAccess().GetLevel() == EVerseCodeModelAccess::Internal);
	TestTrue(TEXT("And the new constructor level"), Accessed->GetConstructorAccess().GetLevel() == EVerseCodeModelAccess::Internal);
	TestFalse(TEXT("The cleared constructor level reads as implied"), Guarded->GetConstructorAccess().IsExplicit());

	// Supertypes: one taken off and another put on, and one put on a class that had none.
	TestTrue(TEXT("An interface is taken off"), Derived->RemoveSupertype(PathOf(TEXT("md_contract"))).bOk);
	TestTrue(TEXT("Another is put on"), Derived->AddSupertype(PathOf(TEXT("md_other_contract"))).bOk);
	TestTrue(TEXT("A superclass is put on a class with none"), Plain->AddSupertype(PathOf(TEXT("md_base"))).bOk);
	TestTrue(TEXT("The model reads the new superclass"), Plain->IsSubtypeOf(PathOf(TEXT("md_base"))));
	TestFalse(TEXT("And no longer the interface taken off"), Derived->IsSubtypeOf(PathOf(TEXT("md_contract"))));

	// Attributes: a bare one taken off and one with arguments put on; arguments the source writes edited, a bare one added.
	TestTrue(TEXT("A bare attribute is taken off"), Marked->RemoveAttribute(PathOf(TEXT("md_marker"))).bOk);
	if (const TSharedPtr<FVerseCodeModelValue> Arguments = CodeModel.MakeValueForClass(PathOf(TEXT("md_noted"))))
	{
		FVerseCodeModelArchetypeValue* Archetype = CastNode<FVerseCodeModelArchetypeValue>(Arguments.Get());
		TestTrue(TEXT("The new arguments are set"), Archetype != nullptr && Archetype->TrySetElementValueByName<FVerseCodeModelStringValue>(TEXT("Note"), TEXT("added")));
		TestTrue(TEXT("An attribute with arguments is put on"), Marked->AddAttribute(PathOf(TEXT("md_noted")), Arguments.ToSharedRef()).IsValid());
	}
	else
	{
		AddError(TEXT("No arguments made for md_noted"));
	}

	FVerseCodeModelArchetypeValue* Written = CastNode<FVerseCodeModelArchetypeValue>(Annotated->GetMutableAttributeValue(PathOf(TEXT("md_noted"))).Pin().Get());
	TestTrue(TEXT("A member the arguments leave unwritten is set"), Written != nullptr && Written->TrySetElementValueByName<FVerseCodeModelIntValue>(TEXT("Level"), 3));
	TestTrue(TEXT("A bare attribute is added beside it"), Annotated->AddAttribute(PathOf(TEXT("md_marker"))).bOk);

	for (const TSharedPtr<FVerseCodeModelClass>& Class : { Specified, Accessed, Guarded, Unstated, Derived, Plain, Marked, Annotated })
	{
		TestTrue(*FString::Printf(TEXT("'%s' reads as modified"), *Class->GetVersePath().ToString()), Class->IsModified());
	}

	// What a supertype edit changes in the queries, before any build.
	const auto DescribeQueries = [&CodeModel, &PathOf]()
	{
		TArray<FString> Lines;
		for (const TCHAR* Name : { TEXT("md_derived"), TEXT("md_plain") })
		{
			TArray<UE::Core::FVersePath> Supertypes;
			CodeModel.Query().GatherSupertypes(PathOf(Name), Supertypes);
			Lines.Add(FString::Printf(TEXT("supertypes of %s: %s"), Name, *JoinSortedVersePaths(Supertypes)));
		}
		for (const TCHAR* Name : { TEXT("md_base"), TEXT("md_contract"), TEXT("md_other_contract") })
		{
			TArray<UE::Core::FVersePath> Implementors;
			CodeModel.Query().GatherImplementors(PathOf(Name), Implementors);
			Lines.Add(FString::Printf(TEXT("implementors of %s: %s"), Name, *JoinSortedVersePaths(Implementors)));
		}
		return FString::Join(Lines, TEXT("\n"));
	};

	TArray<UE::Core::FVersePath> Implementors;
	CodeModel.Query().GatherImplementors(PathOf(TEXT("md_contract")), Implementors);
	TestFalse(TEXT("The interface taken off no longer lists the class, before any build"), Implementors.Contains(PathOf(TEXT("md_derived"))));
	Implementors.Reset();
	CodeModel.Query().GatherImplementors(PathOf(TEXT("md_other_contract")), Implementors);
	TestTrue(TEXT("The one put on lists it"), Implementors.Contains(PathOf(TEXT("md_derived"))));
	Implementors.Reset();
	CodeModel.Query().GatherImplementors(PathOf(TEXT("md_base")), Implementors);
	TestTrue(TEXT("The superclass put on lists its new subclass"), Implementors.Contains(PathOf(TEXT("md_plain"))));

	TestSurvivesBuild(*this, Scope, Root,
		{ TEXT("md_specified"), TEXT("md_accessed"), TEXT("md_guarded"), TEXT("md_unstated"), TEXT("md_derived"), TEXT("md_plain"), TEXT("md_marked"), TEXT("md_annotated") },
		DescribeQueries);

	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelModificationFieldsTest, "System.VerseCodeModel.Modification.Fields", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelModificationFieldsTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;
	using namespace UE::VerseCodeModel::Tests;

	constexpr EVerseCodeModelTestRoot Root = EVerseCodeModelTestRoot::User;
	const FVerseCodeModelTestScope Scope(FieldSnippet, Root);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const FVerseCodeModel& CodeModel = Scope.GetCodeModel();
	const auto PathOf = [](const TCHAR* RelativePath) { return FVerseCodeModelTestScope::MakeTestVersePath(RelativePath, EVerseCodeModelTestRoot::User); };

	const TSharedPtr<FVerseCodeModelClass> Part = Scope.FindSubjectClass(*this, TEXT("mf_part"));
	const TSharedPtr<FVerseCodeModelClass> Holder = Scope.FindSubjectClass(*this, TEXT("mf_holder"));
	const TSharedPtr<FVerseCodeModelClass> Added = Scope.FindSubjectClass(*this, TEXT("mf_added"));
	const TSharedPtr<FVerseCodeModelClass> Removed = Scope.FindSubjectClass(*this, TEXT("mf_removed"));
	const TSharedPtr<FVerseCodeModelClass> Renamed = Scope.FindSubjectClass(*this, TEXT("mf_renamed"));
	const TSharedPtr<FVerseCodeModelClass> Retyped = Scope.FindSubjectClass(*this, TEXT("mf_retyped"));
	const TSharedPtr<FVerseCodeModelClass> Stored = Scope.FindSubjectClass(*this, TEXT("mf_stored"));
	const TSharedPtr<FVerseCodeModelClass> Accessed = Scope.FindSubjectClass(*this, TEXT("mf_accessed"));
	const TSharedPtr<FVerseCodeModelClass> Override = Scope.FindSubjectClass(*this, TEXT("mf_override"));
	const TSharedPtr<FVerseCodeModelClass> Dropped = Scope.FindSubjectClass(*this, TEXT("mf_dropped"));
	if (!Part.IsValid() || !Holder.IsValid() || !Added.IsValid() || !Removed.IsValid() || !Renamed.IsValid() || !Retyped.IsValid()
		|| !Stored.IsValid() || !Accessed.IsValid() || !Override.IsValid() || !Dropped.IsValid())
	{
		return false;
	}

	// Added, then made a var and given attributes, bare and with an argument.
	if (const TSharedPtr<FVerseCodeModelField> Count = Added->AddField(TEXT("Count"), FVerseCodeModelValue::Make<FVerseCodeModelIntValue>(5)).Pin())
	{
		TestTrue(TEXT("The added field is made a var"), Count->SetStorage(EVerseCodeModelFieldStorage::Var));
		TestTrue(TEXT("A bare attribute is put on it"), Count->AddAttribute(MakeVersePath(TEXT("/Verse.org/Simulation/editable"))).bOk);
		TestTrue(TEXT("And one with an argument"), Count->AddAttribute(MakeVersePath(TEXT("/Verse.org/Simulation/category")), FString(TEXT("Stats"))).bOk);
	}
	else
	{
		AddError(TEXT("Count not added"));
	}

	TestTrue(TEXT("A field is removed"), Removed->RemoveField(TEXT("Gone")).bOk);
	TestTrue(TEXT("A field is renamed"), Renamed->RenameField(TEXT("Old"), TEXT("New")).bOk);

	// A struct's field renamed: the archetype another class writes of it follows.
	TestTrue(TEXT("A struct's field is renamed"), Part->RenameField(TEXT("Width"), TEXT("Breadth")).bOk);
	TestTrue(TEXT("The class writing an archetype of it is modified"), Holder->IsModified());

	// Retyped through its value, and through its type alone; reached through the mutable list.
	for (const TSharedRef<FVerseCodeModelField>& Field : Retyped->GetMutableFields())
	{
		if (Field->GetName() == TEXT("Count"))
		{
			TestTrue(TEXT("A field with an initializer is retyped by its value"), Field->ChangeType(FVerseCodeModelValue::Make<FVerseCodeModelFloatValue>(2.5)));
		}
		else if (Field->GetName() == TEXT("NoInit"))
		{
			TestTrue(TEXT("A field without one is retyped by its type"), Field->SetType(FVerseCodeModelType::Float()));
		}
	}

	if (const TSharedPtr<FVerseCodeModelField> Plain = Stored->GetMutableField(TEXT("Plain")).Pin())
	{
		TestTrue(TEXT("A value is made a var"), Plain->SetStorage(EVerseCodeModelFieldStorage::Var));
	}
	if (const TSharedPtr<FVerseCodeModelField> Mutable = Stored->GetMutableField(TEXT("Mutable")).Pin())
	{
		TestTrue(TEXT("A var is made a value"), Mutable->SetStorage(EVerseCodeModelFieldStorage::Value));
	}

	if (const TSharedPtr<FVerseCodeModelField> Shown = Accessed->GetMutableField(TEXT("Shown")).Pin())
	{
		TestTrue(TEXT("A stated level is changed"), Shown->SetAccess(EVerseCodeModelAccess::Internal));
	}
	if (const TSharedPtr<FVerseCodeModelField> Implied = Accessed->GetMutableField(TEXT("Implied")).Pin())
	{
		TestTrue(TEXT("A field stating none takes a level"), Implied->SetAccess(EVerseCodeModelAccess::Public));
	}

	const TSharedPtr<FVerseCodeModelFloatValue> Size = ResolveMutableValueAs<FVerseCodeModelFloatValue>(Override->RequestFieldOverride(TEXT("Size")).Node);
	TestTrue(TEXT("An inherited field is overridden with a value of its own"), Size.IsValid() && Size->SetValue(4.0));
	TestTrue(TEXT("A written override is dropped"), Dropped->ClearFieldOverride(TEXT("Label")).IsValid());

	for (const TSharedPtr<FVerseCodeModelClass>& Class : { Part, Holder, Added, Removed, Renamed, Retyped, Stored, Accessed, Override, Dropped })
	{
		TestTrue(*FString::Printf(TEXT("'%s' reads as modified"), *Class->GetVersePath().ToString()), Class->IsModified());
	}

	// What the queries should already say of the member paths the edits made and unmade.
	TestPathKind(*this, CodeModel, PathOf(TEXT("mf_added/Count")), EVersePathKind::Data);
	TestPathKind(*this, CodeModel, PathOf(TEXT("mf_removed/Gone")), EVersePathKind::Unknown);
	TestPathKind(*this, CodeModel, PathOf(TEXT("mf_renamed/Old")), EVersePathKind::Unknown);
	TestPathKind(*this, CodeModel, PathOf(TEXT("mf_renamed/New")), EVersePathKind::Data);
	TestPathKind(*this, CodeModel, PathOf(TEXT("mf_part/Width")), EVersePathKind::Unknown);
	TestPathKind(*this, CodeModel, PathOf(TEXT("mf_part/Breadth")), EVersePathKind::Data);

	const auto DescribeQueries = [&CodeModel]()
	{
		return DescribePathKinds(CodeModel, EVerseCodeModelTestRoot::User, { TEXT("mf_added/Count"), TEXT("mf_removed/Gone"), TEXT("mf_removed/Kept"),
			TEXT("mf_renamed/Old"), TEXT("mf_renamed/New"), TEXT("mf_part/Width"), TEXT("mf_part/Breadth"), TEXT("mf_override/Size"), TEXT("mf_dropped/Label") });
	};

	TestSurvivesBuild(*this, Scope, Root,
		{ TEXT("mf_part"), TEXT("mf_holder"), TEXT("mf_added"), TEXT("mf_removed"), TEXT("mf_renamed"), TEXT("mf_retyped"), TEXT("mf_stored"),
		  TEXT("mf_accessed"), TEXT("mf_override"), TEXT("mf_dropped") },
		DescribeQueries);

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelModificationFunctionsTest, "System.VerseCodeModel.Modification.Functions", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelModificationFunctionsTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;

	constexpr EVerseCodeModelTestRoot Root = EVerseCodeModelTestRoot::User;
	const FVerseCodeModelTestScope Scope(FunctionSnippet, Root);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const FVerseCodeModel& CodeModel = Scope.GetCodeModel();
	const auto PathOf = [](const TCHAR* RelativePath) { return FVerseCodeModelTestScope::MakeTestVersePath(RelativePath, EVerseCodeModelTestRoot::User); };

	const TSharedPtr<FVerseCodeModelClass> Renamed = Scope.FindSubjectClass(*this, TEXT("mfn_renamed"));
	const TSharedPtr<FVerseCodeModelClass> Removed = Scope.FindSubjectClass(*this, TEXT("mfn_removed"));
	const TSharedPtr<FVerseCodeModelClass> Signature = Scope.FindSubjectClass(*this, TEXT("mfn_signature"));
	const TSharedPtr<FVerseCodeModelClass> Text = Scope.FindSubjectClass(*this, TEXT("mfn_text"));
	const TSharedPtr<FVerseCodeModelClass> Accessed = Scope.FindSubjectClass(*this, TEXT("mfn_accessed"));
	const TSharedPtr<FVerseCodeModelClass> Override = Scope.FindSubjectClass(*this, TEXT("mfn_override"));
	const TSharedPtr<FVerseCodeModelClass> Dropped = Scope.FindSubjectClass(*this, TEXT("mfn_dropped"));
	if (!Renamed.IsValid() || !Removed.IsValid() || !Signature.IsValid() || !Text.IsValid() || !Accessed.IsValid() || !Override.IsValid() || !Dropped.IsValid())
	{
		return false;
	}

	if (const TSharedPtr<const FVerseCodeModelFunction> Old = Renamed->GetFunction(TEXT("Old")).Pin())
	{
		TestTrue(TEXT("A function is renamed, by itself"), Renamed->RenameFunction(*Old, TEXT("New")).bOk);
	}
	TestTrue(TEXT("A function is removed, by name"), Removed->RemoveFunction(TEXT("Gone")).bOk);

	// The signature edited piece by piece; the bodies do not read what changes.
	if (const TSharedPtr<FVerseCodeModelFunction> Shape = Signature->GetMutableFunction(TEXT("Shape")).Pin())
	{
		TestTrue(TEXT("A parameter is renamed"), Shape->RenameParameter(0, TEXT("A")));
		TestTrue(TEXT("A parameter is retyped"), Shape->SetParameterType(1, TEXT("float")));
		TestTrue(TEXT("A parameter is added"), Shape->AddParameter(TEXT("Z:string")));
		TestEqual(TEXT("The parameters read as edited"), Shape->GetParameters().Num(), 3);
	}
	if (const TSharedPtr<FVerseCodeModelFunction> Drop = Signature->GetMutableFunction(TEXT("Drop")).Pin())
	{
		TestTrue(TEXT("A parameter is removed"), Drop->RemoveParameter(0));
	}
	if (const TSharedPtr<FVerseCodeModelFunction> Ret = Signature->GetMutableFunction(TEXT("Ret")).Pin())
	{
		TestTrue(TEXT("The body is given a float"), Ret->SetBodyText(TEXT("2.5")));
		TestTrue(TEXT("And the return type follows"), Ret->SetReturnType(TEXT("float")));
	}

	if (const TSharedPtr<FVerseCodeModelFunction> Whole = Text->GetMutableFunction(TEXT("Whole")).Pin())
	{
		TestTrue(TEXT("A declaration is replaced whole"), Whole->SetDeclarationText(TEXT("Whole<public>(X:int):int = X * 2")));
	}
	if (const TSharedPtr<FVerseCodeModelFunction> Body = Text->GetMutableFunction(TEXT("Body")).Pin())
	{
		TestTrue(TEXT("A body is replaced"), Body->SetBodyText(TEXT("X + 1")));
	}

	if (const TSharedPtr<FVerseCodeModelFunction> Shown = Accessed->GetMutableFunction(TEXT("Shown")).Pin())
	{
		TestTrue(TEXT("A stated level is changed"), Shown->SetAccess(EVerseCodeModelAccess::Internal));
	}

	const TSharedPtr<FVerseCodeModelFunction> Step = Override->RequestFunctionOverride(TEXT("Step")).Pin();
	TestTrue(TEXT("An inherited function is overridden with a body of its own"), Step.IsValid() && Step->SetBodyText(TEXT("2")));
	if (const TSharedPtr<const FVerseCodeModelFunction> Label = Dropped->GetFunction(TEXT("Label")).Pin())
	{
		TestTrue(TEXT("A written override is dropped, by itself"), Dropped->ClearFunctionOverride(*Label).IsValid());
	}

	for (const TSharedPtr<FVerseCodeModelClass>& Class : { Renamed, Removed, Signature, Text, Accessed, Override, Dropped })
	{
		TestTrue(*FString::Printf(TEXT("'%s' reads as modified"), *Class->GetVersePath().ToString()), Class->IsModified());
	}

	TestPathKind(*this, CodeModel, PathOf(TEXT("mfn_renamed/Old")), EVersePathKind::Unknown);
	TestPathKind(*this, CodeModel, PathOf(TEXT("mfn_renamed/New")), EVersePathKind::Function);
	TestPathKind(*this, CodeModel, PathOf(TEXT("mfn_removed/Gone")), EVersePathKind::Unknown);

	const auto DescribeQueries = [&CodeModel]()
	{
		return DescribePathKinds(CodeModel, EVerseCodeModelTestRoot::User, { TEXT("mfn_renamed/Old"), TEXT("mfn_renamed/New"), TEXT("mfn_removed/Gone"),
			TEXT("mfn_removed/Kept"), TEXT("mfn_override/Step"), TEXT("mfn_dropped/Label") });
	};

	TestSurvivesBuild(*this, Scope, Root,
		{ TEXT("mfn_renamed"), TEXT("mfn_removed"), TEXT("mfn_signature"), TEXT("mfn_text"), TEXT("mfn_accessed"), TEXT("mfn_override"), TEXT("mfn_dropped") },
		DescribeQueries);

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelModificationValuesTest, "System.VerseCodeModel.Modification.Values", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelModificationValuesTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;

	constexpr EVerseCodeModelTestRoot Root = EVerseCodeModelTestRoot::User;
	const FVerseCodeModelTestScope Scope(ValueSnippet, Root);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const auto PathOf = [](const TCHAR* RelativePath) { return FVerseCodeModelTestScope::MakeTestVersePath(RelativePath, EVerseCodeModelTestRoot::User); };

	const TSharedPtr<FVerseCodeModelClass> Scalars = Scope.FindSubjectClass(*this, TEXT("mv_scalars"));
	const TSharedPtr<FVerseCodeModelClass> Archetype = Scope.FindSubjectClass(*this, TEXT("mv_archetype"));
	const TSharedPtr<FVerseCodeModelClass> Arrays = Scope.FindSubjectClass(*this, TEXT("mv_arrays"));
	const TSharedPtr<FVerseCodeModelClass> Assets = Scope.FindSubjectClass(*this, TEXT("mv_assets"));
	const TSharedPtr<FVerseCodeModelClass> References = Scope.FindSubjectClass(*this, TEXT("mv_references"));
	if (!Scalars.IsValid() || !Archetype.IsValid() || !Arrays.IsValid() || !Assets.IsValid() || !References.IsValid())
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelLogicValue> Flag = ResolveMutableValueAs<FVerseCodeModelLogicValue>(Scalars->GetMutableField(TEXT("Flag")));
	const TSharedPtr<FVerseCodeModelIntValue> Count = ResolveMutableValueAs<FVerseCodeModelIntValue>(Scalars->GetMutableField(TEXT("Count")));
	const TSharedPtr<FVerseCodeModelFloatValue> Ratio = ResolveMutableValueAs<FVerseCodeModelFloatValue>(Scalars->GetMutableField(TEXT("Ratio")));
	const TSharedPtr<FVerseCodeModelStringValue> Name = ResolveMutableValueAs<FVerseCodeModelStringValue>(Scalars->GetMutableField(TEXT("Name")));
	TestTrue(TEXT("A logic is set"), Flag.IsValid() && Flag->SetValue(true));
	TestTrue(TEXT("An int is set"), Count.IsValid() && Count->SetValue(7));
	TestTrue(TEXT("A float is set"), Ratio.IsValid() && Ratio->SetValue(2.5));
	TestTrue(TEXT("A string is set"), Name.IsValid() && Name->SetValue(TEXT("b")));

	// A member the archetype writes, by index, and one it leaves unwritten, by name.
	const TSharedPtr<FVerseCodeModelArchetypeValue> Tint = ResolveMutableValueAs<FVerseCodeModelArchetypeValue>(Archetype->GetMutableField(TEXT("Tint")));
	if (TestNotNull(TEXT("Tint is an archetype"), Tint.Get()))
	{
		TestTrue(TEXT("A written member is set by index"), Tint->TrySetElementValue<FVerseCodeModelFloatValue>(Tint->GetElementIndex(TEXT("R")), 0.25).bOk);
		TestTrue(TEXT("An unwritten member is set by name"), Tint->TrySetElementValueByName<FVerseCodeModelFloatValue>(TEXT("G"), 0.5).bOk);
	}

	const TSharedPtr<FVerseCodeModelArrayValue> Counts = ResolveMutableValueAs<FVerseCodeModelArrayValue>(Arrays->GetMutableField(TEXT("Counts")));
	if (TestNotNull(TEXT("Counts is an array"), Counts.Get()))
	{
		TestTrue(TEXT("An element is added"), Counts->AddElement().IsValid());
		TestTrue(TEXT("And set"), Counts->TrySetElementValue<FVerseCodeModelIntValue>(3, 4).bOk);
		TestTrue(TEXT("An element is removed by index"), Counts->RemoveElementAt(0).bOk);
	}

	const TSharedPtr<FVerseCodeModelArrayValue> Names = ResolveMutableValueAs<FVerseCodeModelArrayValue>(Arrays->GetMutableField(TEXT("Names")));
	TestTrue(TEXT("An element is removed by name"), Names.IsValid() && Names->RemoveElementByName(TEXT("1")));

	const TSharedPtr<FVerseCodeModelArrayValue> Tints = ResolveMutableValueAs<FVerseCodeModelArrayValue>(Arrays->GetMutableField(TEXT("Tints")));
	const TSharedPtr<FVerseCodeModelArchetypeValue> AddedTint = Tints.IsValid() ? CastNode<FVerseCodeModelArchetypeValue>(Tints->AddElement().Pin()) : nullptr;
	TestTrue(TEXT("An archetype element is added and set"), AddedTint.IsValid() && AddedTint->TrySetElementValueByName<FVerseCodeModelFloatValue>(TEXT("R"), 0.75));

	const TSharedPtr<FVerseCodeModelAssetValue> Mesh = ResolveMutableValueAs<FVerseCodeModelAssetValue>(Assets->GetMutableField(TEXT("M")));
	TestTrue(TEXT("An asset is pointed elsewhere"), Mesh.IsValid() && Mesh->SetObjectPath(TEXT("/Game/Meshes/Sphere.Sphere")));

	const TSharedPtr<FVerseCodeModelReferenceValue> Kind = ResolveMutableValueAs<FVerseCodeModelReferenceValue>(References->GetMutableField(TEXT("Kind")));
	const TSharedPtr<FVerseCodeModelReferenceValue> Child = ResolveMutableValueAs<FVerseCodeModelReferenceValue>(References->GetMutableField(TEXT("Child")));
	TestTrue(TEXT("An enumerator reference is changed"), Kind.IsValid() && Kind->SetReferencedVersePath(PathOf(TEXT("mv_kind/Green"))));
	TestTrue(TEXT("A class reference is changed"), Child.IsValid() && Child->SetReferencedVersePath(PathOf(TEXT("mv_move"))));

	for (const TSharedPtr<FVerseCodeModelClass>& Class : { Scalars, Archetype, Arrays, Assets, References })
	{
		TestTrue(*FString::Printf(TEXT("'%s' reads as modified"), *Class->GetVersePath().ToString()), Class->IsModified());
	}

	TestSurvivesBuild(*this, Scope, Root,
		{ TEXT("mv_scalars"), TEXT("mv_archetype"), TEXT("mv_arrays"), TEXT("mv_assets"), TEXT("mv_references") },
		[]() { return FString(); });

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelModificationClassLifecycleTest, "System.VerseCodeModel.Modification.ClassLifecycle", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelModificationClassLifecycleTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;

	constexpr EVerseCodeModelTestRoot Root = EVerseCodeModelTestRoot::User;
	const FVerseCodeModelTestScope Scope(LifecycleSnippet, { LifecycleOwnFile }, Root);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
	const auto PathOf = [](const TCHAR* RelativePath) { return FVerseCodeModelTestScope::MakeTestVersePath(RelativePath, EVerseCodeModelTestRoot::User); };

	const TSharedPtr<FVerseCodeModelClass> Added = CodeModel.AddClass(PathOf(TEXT("ml_added"))).Pin();
	if (TestNotNull(TEXT("A class is added, to a file of its own"), Added.Get()))
	{
		TestTrue(TEXT("It takes a superclass"), Added->AddSupertype(PathOf(TEXT("ml_base"))).bOk);
		TestTrue(TEXT("And a field"), Added->AddField(TEXT("Extra"), FVerseCodeModelValue::Make<FVerseCodeModelIntValue>(2)).IsValid());
	}

	TestTrue(TEXT("A class is imported from text, to a file of its own"),
		CodeModel.Text().ImportClassText(TEXT("src<public> := class(ml_base):\n    Note<public>:string = \"x\"\n"), PathOf(TEXT("ml_imported"))).bOk);

	const TSharedPtr<FVerseCodeModelClass> Generated = CodeModel.AddGeneratedClass(PathOf(TEXT("ml_generated"))).Pin();
	TestTrue(TEXT("A class is generated, with a field"),
		Generated.IsValid() && Generated->AddField(TEXT("Made"), FVerseCodeModelValue::Make<FVerseCodeModelIntValue>(3)).IsValid());

	TestEqual(TEXT("A class is renamed, and its users respelled"), CodeModel.RenameClass(PathOf(TEXT("ml_renamed")), TEXT("ml_renamed_new")).ToString(),
		PathOf(TEXT("ml_renamed_new")).ToString());
	TestTrue(TEXT("A class is removed"), CodeModel.RemoveClass(PathOf(TEXT("ml_removed"))).bOk);
	TestTrue(TEXT("Another is removed"), CodeModel.RemoveClass(PathOf(TEXT("ml_restored"))).bOk);
	TestTrue(TEXT("And restored"), CodeModel.RestoreRemovedClass(PathOf(TEXT("ml_restored"))).IsValid());

	TestTrue(TEXT("The added class is known before any build"), CodeModel.Query().HasVersePath(PathOf(TEXT("ml_added"))));
	TestTrue(TEXT("So is the imported one"), CodeModel.Query().HasVersePath(PathOf(TEXT("ml_imported"))));
	TestTrue(TEXT("So is the generated one"), CodeModel.Query().HasVersePath(PathOf(TEXT("ml_generated"))));
	TestTrue(TEXT("So is the new name"), CodeModel.Query().HasVersePath(PathOf(TEXT("ml_renamed_new"))));
	TestFalse(TEXT("Not the removed class"), CodeModel.Query().HasVersePath(PathOf(TEXT("ml_removed"))));
	TestTrue(TEXT("The restored class is back"), CodeModel.Query().HasVersePath(PathOf(TEXT("ml_restored"))));

	const auto DescribeQueries = [&CodeModel, &PathOf]()
	{
		TArray<UE::Core::FVersePath> AllClasses;
		CodeModel.Query().GatherAllClassVersePaths(AllClasses);
		TArray<UE::Core::FVersePath> TestClasses = AllClasses.FilterByPredicate([](const UE::Core::FVersePath& VersePath) { return VersePath.ToString().Contains(TEXT("/vcm_tests/ml_")); });

		TArray<UE::Core::FVersePath> Implementors;
		CodeModel.Query().GatherImplementors(PathOf(TEXT("ml_base")), Implementors);

		return FString::Printf(TEXT("classes: %s\nimplementors of ml_base: %s\n%s"), *JoinSortedVersePaths(TestClasses), *JoinSortedVersePaths(Implementors),
			*DescribePathKinds(CodeModel, EVerseCodeModelTestRoot::User, { TEXT("ml_added"), TEXT("ml_imported"), TEXT("ml_generated"), TEXT("ml_renamed"),
				TEXT("ml_renamed_new"), TEXT("ml_removed"), TEXT("ml_restored") }));
	};

	TestSurvivesBuild(*this, Scope, Root,
		{ TEXT("ml_host"), TEXT("ml_renamed_new"), TEXT("ml_user"), TEXT("ml_restored"), TEXT("ml_generated") },
		DescribeQueries, { TEXT("ml_added"), TEXT("ml_imported") });

	TestNull(TEXT("The removed class is gone after the build"), CodeModel.FindClass(PathOf(TEXT("ml_removed"))).Pin().Get());
	TestNull(TEXT("The old name names nothing after the build"), CodeModel.FindClass(PathOf(TEXT("ml_renamed"))).Pin().Get());

	// Edits thrown away: the model reads as the build left it.
	const TCHAR* KeptNames[] = { TEXT("ml_host"), TEXT("ml_user"), TEXT("ml_restored"), TEXT("ml_renamed_new") };
	TArray<FString> Built;
	for (const TCHAR* KeptName : KeptNames)
	{
		const TSharedPtr<FVerseCodeModelClass> Class = CodeModel.FindClass(PathOf(KeptName)).Pin();
		Built.Add(Class.IsValid() ? DescribeClass(*Class) : FString(TEXT("<none>")));
	}
	const FString BuiltQueries = DescribeQueries();

	const TSharedPtr<FVerseCodeModelClass> Host = CodeModel.FindClass(PathOf(TEXT("ml_host"))).Pin();
	TestTrue(TEXT("A field is added, to be discarded"), Host.IsValid() && Host->AddField(TEXT("Temporary"), FVerseCodeModelValue::Make<FVerseCodeModelIntValue>(1)).IsValid());
	TestTrue(TEXT("A class is added, to be discarded"), CodeModel.AddClass(PathOf(TEXT("ml_discarded"))).IsValid());
	TestTrue(TEXT("A class is removed, to be put back"), CodeModel.RemoveClass(PathOf(TEXT("ml_restored"))).bOk);
	TestTrue(TEXT("A class is renamed, to be put back"), CodeModel.RenameClass(PathOf(TEXT("ml_renamed_new")), TEXT("ml_renamed_again")).IsValid());

	if (TestTrue(TEXT("The edits are discarded"), CodeModel.DiscardEdits().bOk))
	{
		for (int32 Index = 0; Index < Built.Num(); ++Index)
		{
			const TSharedPtr<FVerseCodeModelClass> Class = CodeModel.FindClass(PathOf(KeptNames[Index])).Pin();
			TestSameDescription(*this, FString::Printf(TEXT("'%s' after discarding"), KeptNames[Index]), Built[Index], Class.IsValid() ? DescribeClass(*Class) : FString(TEXT("<none>")));
			TestFalse(*FString::Printf(TEXT("'%s' is left unmodified"), KeptNames[Index]), Class.IsValid() && Class->IsModified());
		}
		TestFalse(TEXT("The discarded class is gone"), CodeModel.Query().HasVersePath(PathOf(TEXT("ml_discarded"))));
		TestSameDescription(*this, TEXT("The queries after discarding"), BuiltQueries, DescribeQueries());
	}

	return true;
}

#endif // WITH_AUTOMATION_TESTS
