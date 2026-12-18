// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "Nodes/VerseCodeModelBlockClause.h"
#include "Nodes/VerseCodeModelClass.h"
#include "Nodes/VerseCodeModelExpression.h"
#include "Nodes/VerseCodeModelField.h"
#include "Nodes/VerseCodeModelFunction.h"
#include "Nodes/VerseCodeModelValue.h"
#include "Templates/SharedPointer.h"
#include "VerseCodeModel.h"
#include "VerseCodeModelTestScope.h"

namespace UE::VerseCodeModel::Tests::RenameUses
{
	/**
	 * Members used in their own class, in a subclass, and in another class through an instance and an archetype. Two
	 * classes declare a member of the same name, which no rename of the first may touch.
	 */
	static const TCHAR* FixtureText = TEXT(
		"ru_base<public> := class:\n"
		"    var Count<public>:int = 0\n"
		"    Limit<public>:int = 10\n"
		"    Bump<public>():void=\n"
		"        set Count = Count + 1  # bump\n"
		"    Twice<public>():int=\n"
		"        Count * 2\n"
		"    block:\n"
		"        set Count = Limit\n"
		"\n"
		"ru_child<public> := class(ru_base):\n"
		"    Report<public>():int=\n"
		"        Bump()\n"
		"        Count + Limit\n"
		"    block:\n"
		"        set Count = Count + 5\n"
		"\n"
		"ru_other<public> := class:\n"
		"    var Count<public>:int = 7\n"
		"    Holder<public>:ru_base = ru_base{}\n"
		"    Read<public>():int=\n"
		"        Holder.Bump()\n"
		"        Holder.Count + Count\n"
		"    Make<public>():ru_base=\n"
		"        ru_base{Count := Count}\n"
		"\n"
		"ru_unrelated<public> := class:\n"
		"    Count<public>:int = 1\n"
		"    Bump<public>():int=\n"
		"        Count\n");

	static FString Body(const FVerseCodeModelClass& Class, const TCHAR* FunctionName)
	{
		const TSharedPtr<const FVerseCodeModelFunction> Function = Class.GetFunction(FunctionName).Pin();
		return Function.IsValid() ? StripWhitespace(Function->GetBodyText()) : FString(TEXT("<no function>"));
	}

	static FString Block(const FVerseCodeModelClass& Class, int32 Index)
	{
		const TArray<TSharedRef<const FVerseCodeModelBlockClause>> BlockClauses = Class.GetBlockClauses();
		return BlockClauses.IsValidIndex(Index) ? StripWhitespace(BlockClauses[Index]->GetBodyText()) : FString(TEXT("<no block clause>"));
	}

	struct FClasses
	{
		TSharedPtr<FVerseCodeModelClass> Base;
		TSharedPtr<FVerseCodeModelClass> Child;
		TSharedPtr<FVerseCodeModelClass> Other;
		TSharedPtr<FVerseCodeModelClass> Unrelated;

		bool IsValid() const { return Base.IsValid() && Child.IsValid() && Other.IsValid() && Unrelated.IsValid(); }
	};

	static FClasses FindClasses(FAutomationTestBase& Test, const FVerseCodeModelTestScope& Scope)
	{
		FClasses Classes;
		Classes.Base = Scope.FindSubjectClass(Test, TEXT("ru_base"));
		Classes.Child = Scope.FindSubjectClass(Test, TEXT("ru_child"));
		Classes.Other = Scope.FindSubjectClass(Test, TEXT("ru_other"));
		Classes.Unrelated = Scope.FindSubjectClass(Test, TEXT("ru_unrelated"));
		return Classes;
	}
}

// -----------------------------------------------------------------------------------------------------
// Renaming a field respells its uses in the bodies and block clauses of its class, of a subclass that inherits it and
// of a class that reads it through an instance, and nothing that only shares its name.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelRenameUsesFieldTest, "System.VerseCodeModel.RenameUses.Field", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelRenameUsesFieldTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;

	const FVerseCodeModelTestScope Scope(RenameUses::FixtureText);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();

	// Only the class is held: the classes that use the field are found by the rename, through their source.
	const TSharedPtr<FVerseCodeModelClass> Base = Scope.FindSubjectClass(*this, TEXT("ru_base"));
	if (!Base.IsValid() || !TestTrue(TEXT("The field is renamed"), Base->RenameField(TEXT("Count"), TEXT("Total")).bOk))
	{
		return false;
	}

	const RenameUses::FClasses Classes = RenameUses::FindClasses(*this, Scope);
	if (!Classes.IsValid())
	{
		return false;
	}

	TestEqual(TEXT("A function of the class spells the new name, its comment kept"), RenameUses::Body(*Base, TEXT("Bump")), FString(TEXT("setTotal=Total+1#bump")));
	TestEqual(TEXT("Another function of the class spells the new name"), RenameUses::Body(*Base, TEXT("Twice")), FString(TEXT("Total*2")));
	TestEqual(TEXT("The class's block clause spells the new name"), RenameUses::Block(*Base, 0), FString(TEXT("setTotal=Limit")));
	TestEqual(TEXT("A function of a subclass spells the new name for the field it inherits"), RenameUses::Body(*Classes.Child, TEXT("Report")), FString(TEXT("Bump()Total+Limit")));
	TestEqual(TEXT("A block clause of the subclass spells the new name"), RenameUses::Block(*Classes.Child, 0), FString(TEXT("setTotal=Total+5")));
	TestEqual(TEXT("A use through an instance is respelled, and the class's own field of the same name is not"), RenameUses::Body(*Classes.Other, TEXT("Read")), FString(TEXT("Holder.Bump()Holder.Total+Count")));
	TestEqual(TEXT("An archetype in a body sets the member under its new name, from the other class's own field"), RenameUses::Body(*Classes.Other, TEXT("Make")), FString(TEXT("ru_base{Total:=Count}")));
	TestEqual(TEXT("A class that only declares the same name is left alone"), RenameUses::Body(*Classes.Unrelated, TEXT("Bump")), FString(TEXT("Count")));

	TestTrue(TEXT("The classes whose bodies were respelled are modified"), Base->IsModified() && Classes.Child->IsModified() && Classes.Other->IsModified());
	TestFalse(TEXT("The class that only shares the name is not"), Classes.Unrelated->IsModified());

	const TSharedPtr<const FVerseCodeModelFunction> Bump = Base->GetFunction(TEXT("Bump")).Pin();
	const TSharedPtr<const FVerseCodeModelBlockExpr> BumpBody = Bump.IsValid() ? Bump->GetBody().Pin() : nullptr;
	if (TestNotNull(TEXT("The respelled function still has its body tree"), BumpBody.Get()))
	{
		const TArray<const FVerseCodeModelIdentifierExpr*> Uses = BumpBody->FindAll<FVerseCodeModelIdentifierExpr>([](const FVerseCodeModelIdentifierExpr& Identifier) { return Identifier.GetName() == TEXT("Total"); });
		TestTrue(TEXT("The tree's names follow, still resolved, to the field's new path"), Uses.Num() == 2 && Uses[0]->GetReferentVersePath() == FVerseCodeModelTestScope::MakeTestVersePath(TEXT("ru_base/Total")));
		TestFalse(TEXT("The respelling is not an edit of the body"), BumpBody->IsModified());
		TestEqual(TEXT("The tree writes what the body text reads"), StripWhitespace(BumpBody->ToVerseText()), FString(TEXT("setTotal=Total+1#bump")));
	}
	const TSharedPtr<const FVerseCodeModelFunction> Read = Classes.Other->GetFunction(TEXT("Read")).Pin();
	const TSharedPtr<const FVerseCodeModelBlockExpr> ReadBody = Read.IsValid() ? Read->GetBody().Pin() : nullptr;
	if (TestNotNull(TEXT("The other class's function has its body tree"), ReadBody.Get()))
	{
		TestEqual(TEXT("Its tree writes the use through the instance respelled and its own field as it was"), StripWhitespace(ReadBody->ToVerseText()), FString(TEXT("Holder.Bump()Holder.Total+Count")));
		const TArray<const FVerseCodeModelIdentifierExpr*> Own = ReadBody->FindAll<FVerseCodeModelIdentifierExpr>([](const FVerseCodeModelIdentifierExpr& Identifier) { return Identifier.GetName() == TEXT("Count"); });
		TestTrue(TEXT("The other class's own field keeps its name and referent in the tree"), Own.Num() == 1 && Own[0]->GetReferentVersePath() == FVerseCodeModelTestScope::MakeTestVersePath(TEXT("ru_other/Count")));
	}
	TestTrue(TEXT("A respelled function is still kept by the save"), Bump.IsValid() && !Bump->IsModified());

	TArray<UE::Core::FVersePath> Saved;
	CodeModel.Query().GatherSavedWith(Base->GetVersePath(), Saved);
	TestTrue(TEXT("The classes respelled are saved with the class of the renamed field"), Saved.Contains(Classes.Child->GetVersePath()) && Saved.Contains(Classes.Other->GetVersePath()));

	FString Regenerated;
	if (!Scope.RegenerateSource(*this, TEXT("ru_base"), Regenerated))
	{
		return false;
	}

	AddInfo(FString::Printf(TEXT("Field renamed:\n%s"), *Regenerated));
	const FString Stripped = StripWhitespace(Regenerated);
	TestTrue(TEXT("The file renames the declaration"), Stripped.Contains(TEXT("varTotal<public>:int=0")));
	TestTrue(TEXT("The file respells the uses in the class"), Stripped.Contains(TEXT("setTotal=Total+1#bump")) && Stripped.Contains(TEXT("Total*2")) && Stripped.Contains(TEXT("block:setTotal=Limit")));
	TestTrue(TEXT("The file respells the uses in the subclass"), Stripped.Contains(TEXT("Total+Limit")) && Stripped.Contains(TEXT("block:setTotal=Total+5")));
	TestTrue(TEXT("The file respells the uses through an instance and in an archetype, and leaves the other class's own field"), Stripped.Contains(TEXT("Holder.Total+Count")) && Stripped.Contains(TEXT("ru_base{Total:=Count}")) && Stripped.Contains(TEXT("varCount<public>:int=7")));
	TestTrue(TEXT("The file leaves the unrelated class as it was"), Stripped.Contains(TEXT("ru_unrelated<public>:=class:Count<public>:int=1Bump<public>():int=Count")));

	if (!TestTrue(TEXT("The regenerated file compiles"), Scope.RecompileWithTexts(Regenerated)))
	{
		return false;
	}

	TestTrue(TEXT("The same class nodes are back after the build"), Scope.FindSubjectClass(*this, TEXT("ru_base")) == Base && Scope.FindSubjectClass(*this, TEXT("ru_child")) == Classes.Child);
	TestTrue(TEXT("The same function node is back"), Base->GetFunction(TEXT("Bump")).Pin() == Bump);
	TestFalse(TEXT("Nothing is left modified"), Base->IsModified() || Classes.Child->IsModified() || Classes.Other->IsModified() || Classes.Unrelated->IsModified());
	TestEqual(TEXT("The build reads back the respelled body"), RenameUses::Body(*Classes.Child, TEXT("Report")), FString(TEXT("Bump()Total+Limit")));
	return !HasAnyErrors();
}

// -----------------------------------------------------------------------------------------------------
// Renaming a function respells its calls, one overload's and not another's.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelRenameUsesFunctionTest, "System.VerseCodeModel.RenameUses.Function", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelRenameUsesFunctionTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;

	const FVerseCodeModelTestScope Scope(RenameUses::FixtureText, { TEXT(
		"ru_picker<public> := class:\n"
		"    Pick<public>(N:int)<transacts>:int=\n"
		"        N\n"
		"    Pick<public>(F:float)<transacts>:float=\n"
		"        F\n"
		"    Both<public>()<transacts>:int=\n"
		"        Pick(1.5)\n"
		"        Pick(2)\n"
		"    block:\n"
		"        Pick(3)\n") });
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const RenameUses::FClasses Classes = RenameUses::FindClasses(*this, Scope);
	if (!Classes.IsValid() || !TestTrue(TEXT("The function is renamed"), Classes.Base->RenameFunction(TEXT("Bump"), TEXT("Increment")).bOk))
	{
		return false;
	}

	TestEqual(TEXT("A call in a subclass spells the new name"), RenameUses::Body(*Classes.Child, TEXT("Report")), FString(TEXT("Increment()Count+Limit")));
	TestEqual(TEXT("A call through an instance spells the new name"), RenameUses::Body(*Classes.Other, TEXT("Read")), FString(TEXT("Holder.Increment()Holder.Count+Count")));
	TestTrue(TEXT("A class with a function of the same name is left alone"), Classes.Unrelated->GetFunction(TEXT("Bump")).IsValid() && !Classes.Unrelated->IsModified());

	const TSharedPtr<FVerseCodeModelClass> Picker = Scope.FindSubjectClass(*this, TEXT("ru_picker"));
	const TSharedPtr<FVerseCodeModelFunction> PickInt = Picker.IsValid() ? Picker->GetMutableFunction(TEXT("Pick"), TEXT("(:int)")).Pin() : nullptr;
	if (!TestNotNull(TEXT("The int overload"), PickInt.Get()) || !TestTrue(TEXT("One overload is renamed"), Picker->RenameFunction(*PickInt, TEXT("PickInt")).bOk))
	{
		return false;
	}

	TestEqual(TEXT("Only the calls of the renamed overload are respelled"), RenameUses::Body(*Picker, TEXT("Both")), FString(TEXT("Pick(1.5)PickInt(2)")));
	TestEqual(TEXT("In a block clause too"), RenameUses::Block(*Picker, 0), FString(TEXT("PickInt(3)")));

	FString Regenerated;
	FString PickerSource;
	if (!Scope.RegenerateSource(*this, TEXT("ru_base"), Regenerated) || !Scope.RegenerateSource(*this, TEXT("ru_picker"), PickerSource))
	{
		return false;
	}

	const FString Stripped = StripWhitespace(Regenerated);
	TestTrue(TEXT("The file renames the function and respells its calls"), Stripped.Contains(TEXT("Increment<public>():void=")) && Stripped.Contains(TEXT("Increment()Count+Limit")) && Stripped.Contains(TEXT("Holder.Increment()")));
	TestTrue(TEXT("The file leaves the unrelated function"), Stripped.Contains(TEXT("ru_unrelated<public>:=class:Count<public>:int=1Bump<public>():int=Count")));
	TestTrue(TEXT("The other file respells the one overload's calls"), StripWhitespace(PickerSource).Contains(TEXT("Pick(1.5)PickInt(2)block:PickInt(3)")));

	if (!TestTrue(TEXT("The regenerated files compile"), Scope.RecompileWithTexts(Regenerated, { PickerSource })))
	{
		return false;
	}

	TestFalse(TEXT("Nothing is left modified"), Classes.Base->IsModified() || Classes.Child->IsModified() || Classes.Other->IsModified() || Picker->IsModified());
	return !HasAnyErrors();
}

// -----------------------------------------------------------------------------------------------------
// A second rename before a build, a rename back, a build without a save and a failed build.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelRenameUsesChainTest, "System.VerseCodeModel.RenameUses.ChainAndBack", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelRenameUsesChainTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;

	const FVerseCodeModelTestScope Scope(RenameUses::FixtureText);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const RenameUses::FClasses Classes = RenameUses::FindClasses(*this, Scope);
	FString Untouched;
	if (!Classes.IsValid() || !Scope.RegenerateSource(*this, TEXT("ru_base"), Untouched))
	{
		return false;
	}

	TestTrue(TEXT("The field is renamed twice"), Classes.Base->RenameField(TEXT("Count"), TEXT("Total")).bOk && Classes.Base->RenameField(TEXT("Total"), TEXT("Sum")).bOk);
	TestEqual(TEXT("A use in the class spells the last name"), RenameUses::Body(*Classes.Base, TEXT("Bump")), FString(TEXT("setSum=Sum+1#bump")));
	TestEqual(TEXT("A use in the subclass spells the last name"), RenameUses::Block(*Classes.Child, 0), FString(TEXT("setSum=Sum+5")));
	TestEqual(TEXT("A use through an instance spells the last name"), RenameUses::Body(*Classes.Other, TEXT("Read")), FString(TEXT("Holder.Bump()Holder.Sum+Count")));

	FString Renamed;
	if (Scope.RegenerateSource(*this, TEXT("ru_base"), Renamed))
	{
		const FString Stripped = StripWhitespace(Renamed);
		TestTrue(TEXT("The file spells the last name, and the first rename's nowhere"), Stripped.Contains(TEXT("setSum=Sum+1#bump")) && Stripped.Contains(TEXT("Holder.Sum+Count")) && !Stripped.Contains(TEXT("Total")));
	}

	if (!Scope.RecompileBroken(*this))
	{
		return false;
	}
	TestTrue(TEXT("A failed build keeps the rename and its respellings"), RenameUses::Body(*Classes.Base, TEXT("Twice")) == TEXT("Sum*2") && Classes.Child->IsModified());
	if (!TestTrue(TEXT("The source builds again"), Scope.Recompile()))
	{
		return false;
	}
	TestTrue(TEXT("A build without a save puts the names back everywhere"),
		RenameUses::Body(*Classes.Base, TEXT("Bump")) == TEXT("setCount=Count+1#bump") && RenameUses::Block(*Classes.Child, 0) == TEXT("setCount=Count+5") && RenameUses::Body(*Classes.Other, TEXT("Read")) == TEXT("Holder.Bump()Holder.Count+Count"));
	TestFalse(TEXT("And nothing modified"), Classes.Base->IsModified() || Classes.Child->IsModified() || Classes.Other->IsModified());

	TestTrue(TEXT("The field is renamed and renamed back"), Classes.Base->RenameField(TEXT("Count"), TEXT("Total")).bOk && Classes.Base->RenameField(TEXT("Total"), TEXT("Count")).bOk);
	TestEqual(TEXT("A use in the class spells the source's name again"), RenameUses::Body(*Classes.Base, TEXT("Bump")), FString(TEXT("setCount=Count+1#bump")));
	TestEqual(TEXT("A use through an instance spells the source's name again"), RenameUses::Body(*Classes.Other, TEXT("Read")), FString(TEXT("Holder.Bump()Holder.Count+Count")));
	TestFalse(TEXT("A rename back leaves no class modified"), Classes.Base->IsModified() || Classes.Child->IsModified() || Classes.Other->IsModified());
	FString Back;
	TestTrue(TEXT("And the file as it was"), Scope.RegenerateSource(*this, TEXT("ru_base"), Back) && Back == Untouched);
	return !HasAnyErrors();
}

// -----------------------------------------------------------------------------------------------------
// Uses in bodies edited since the build, and in block clauses added since, follow a rename too.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelRenameUsesEditedBodiesTest, "System.VerseCodeModel.RenameUses.EditedBodies", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelRenameUsesEditedBodiesTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;

	const FVerseCodeModelTestScope Scope(RenameUses::FixtureText);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const RenameUses::FClasses Classes = RenameUses::FindClasses(*this, Scope);
	if (!Classes.IsValid())
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelFunction> Twice = Classes.Base->GetMutableFunction(TEXT("Twice")).Pin();
	const TSharedPtr<FVerseCodeModelFunction> Report = Classes.Child->GetMutableFunction(TEXT("Report")).Pin();
	const TSharedPtr<FVerseCodeModelFunction> Bump = Classes.Base->GetMutableFunction(TEXT("Bump")).Pin();
	const TSharedPtr<FVerseCodeModelBlockExpr> BumpBody = Bump.IsValid() ? Bump->GetMutableBody().Pin() : nullptr;
	const TSharedPtr<FVerseCodeModelExpr> Statement = Bump.IsValid() ? Bump->ParseExpr(TEXT("set Count = Count + Limit")) : nullptr;
	if (!TestTrue(TEXT("A body of the class is replaced as text"), Twice.IsValid() && Twice->SetBodyText(TEXT("Count * 3")))
		|| !TestTrue(TEXT("A body of the subclass is replaced as text"), Report.IsValid() && Report->SetBodyText(TEXT("Count + 1")))
		|| !TestTrue(TEXT("A statement is inserted through the tree of a third"), BumpBody.IsValid() && Statement.IsValid() && BumpBody->InsertStatement(1, Statement.ToSharedRef()))
		|| !TestTrue(TEXT("A block clause is added to the class"), Classes.Base->AddBlockClause(TEXT("set Count = Count + 2")).IsValid())
		|| !TestTrue(TEXT("The subclass's block clause is edited"), Classes.Child->GetMutableBlockClauses()[0]->SetBodyText(TEXT("set Count = 9"))))
	{
		return false;
	}

	if (!TestTrue(TEXT("The field is renamed"), Classes.Base->RenameField(TEXT("Count"), TEXT("Total")).bOk))
	{
		return false;
	}

	TestEqual(TEXT("A body replaced as text spells the new name"), RenameUses::Body(*Classes.Base, TEXT("Twice")), FString(TEXT("Total*3")));
	TestEqual(TEXT("A body of the subclass replaced as text spells the new name"), RenameUses::Body(*Classes.Child, TEXT("Report")), FString(TEXT("Total+1")));
	TestEqual(TEXT("A body edited through its tree spells the new name in the statement it kept and in the one inserted"), RenameUses::Body(*Classes.Base, TEXT("Bump")), FString(TEXT("setTotal=Total+1setTotal=Total+Limit")));
	TestEqual(TEXT("A block clause added since the build spells the new name"), RenameUses::Block(*Classes.Base, 1), FString(TEXT("setTotal=Total+2")));
	TestEqual(TEXT("A block clause edited since the build spells the new name"), RenameUses::Block(*Classes.Child, 0), FString(TEXT("setTotal=9")));
	TestEqual(TEXT("The block clause nobody edited spells it too"), RenameUses::Block(*Classes.Base, 0), FString(TEXT("setTotal=Limit")));

	FString Regenerated;
	if (!Scope.RegenerateSource(*this, TEXT("ru_base"), Regenerated))
	{
		return false;
	}

	AddInfo(FString::Printf(TEXT("Edited bodies renamed:\n%s"), *Regenerated));
	const FString Stripped = StripWhitespace(Regenerated);
	TestTrue(TEXT("The file spells the new name in every edited body"), Stripped.Contains(TEXT("Total*3")) && Stripped.Contains(TEXT("Total+1")) && Stripped.Contains(TEXT("setTotal=Total+Limit")) && Stripped.Contains(TEXT("block:setTotal=Total+2")) && Stripped.Contains(TEXT("block:setTotal=9")));
	if (!TestTrue(TEXT("The regenerated file compiles"), Scope.RecompileWithTexts(Regenerated)))
	{
		return false;
	}

	TestFalse(TEXT("Nothing is left modified"), Classes.Base->IsModified() || Classes.Child->IsModified() || Classes.Other->IsModified());
	return !HasAnyErrors();
}

// -----------------------------------------------------------------------------------------------------
// A one-letter name, used as the last word of a body and as the last letter of a longer name.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelRenameUsesShortNameTest, "System.VerseCodeModel.RenameUses.ShortName", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelRenameUsesShortNameTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;

	const FVerseCodeModelTestScope Scope(TEXT(
		"rus_host<public> := class:\n"
		"    var A<public>:int = 0\n"
		"    var BA<public>:int = 0\n"
		"    var B<public>:int = 0\n"
		"    Last<public>():int=\n"
		"        A\n"
		"    Longer<public>():int=\n"
		"        BA\n"
		"    block:\n"
		"        set B = A\n"
		"    block:\n"
		"        set B = BA\n"));
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Host = Scope.FindSubjectClass(*this, TEXT("rus_host"));
	if (!Host.IsValid() || !TestTrue(TEXT("The one-letter field is renamed"), Host->RenameField(TEXT("A"), TEXT("Alpha")).bOk))
	{
		return false;
	}

	TestEqual(TEXT("A body that ends on the name spells the new one"), RenameUses::Body(*Host, TEXT("Last")), FString(TEXT("Alpha")));
	TestEqual(TEXT("A body that ends on a longer name ending with the letter is left alone"), RenameUses::Body(*Host, TEXT("Longer")), FString(TEXT("BA")));
	TestEqual(TEXT("A block clause that ends on the name spells the new one"), RenameUses::Block(*Host, 0), FString(TEXT("setB=Alpha")));
	TestEqual(TEXT("A block clause that ends on the longer name is left alone"), RenameUses::Block(*Host, 1), FString(TEXT("setB=BA")));

	FString Regenerated;
	if (!Scope.RegenerateSource(*this, TEXT("rus_host"), Regenerated) || !TestTrue(TEXT("The regenerated file compiles"), Scope.RecompileWithTexts(Regenerated)))
	{
		return false;
	}

	TestFalse(TEXT("Nothing is left modified"), Host->IsModified());
	return !HasAnyErrors();
}

// -----------------------------------------------------------------------------------------------------
// A block clause moved before the rename, and a use through an instance in a body edited through its tree, renamed twice.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelRenameUsesMovedAndEditedTest, "System.VerseCodeModel.RenameUses.MovedClauseAndEditedTree", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelRenameUsesMovedAndEditedTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;

	const FVerseCodeModelTestScope Scope(TEXT(
		"rum_holder<public> := class:\n"
		"    var Count<public>:int = 0\n"
		"    var Y<public>:int = 0\n"
		"    block:\n"
		"        set Y = 1\n"
		"    block:\n"
		"        set Y = Count\n"
		"\n"
		"rum_user<public> := class:\n"
		"    var H<public>:rum_holder = rum_holder{}\n"
		"    var X<public>:int = 0\n"
		"    Read<public>():int=\n"
		"        H.Count + 1\n"
		"    block:\n"
		"        set X = 1\n"
		"    block:\n"
		"        set X = H.Count\n"));
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Holder = Scope.FindSubjectClass(*this, TEXT("rum_holder"));
	const TSharedPtr<FVerseCodeModelClass> User = Scope.FindSubjectClass(*this, TEXT("rum_user"));
	if (!Holder.IsValid() || !User.IsValid())
	{
		return false;
	}

	// The only uses in block clauses are in clauses that change place before the rename.
	TestTrue(TEXT("The block clauses that use the field move to the front"), User->MoveBlockClause(1, 0).bOk && Holder->MoveBlockClause(1, 0).bOk);

	// A tree edit makes the function one the save writes from the model; the statement it kept still knows what it names.
	const TSharedPtr<FVerseCodeModelFunction> Read = User->GetMutableFunction(TEXT("Read")).Pin();
	const TSharedPtr<FVerseCodeModelBlockExpr> ReadBody = Read.IsValid() ? Read->GetMutableBody().Pin() : nullptr;
	const TSharedPtr<FVerseCodeModelExpr> Statement = Read.IsValid() ? Read->ParseExpr(TEXT("set X = 3")) : nullptr;
	TestTrue(TEXT("A statement is inserted through the tree"), ReadBody.IsValid() && Statement.IsValid() && ReadBody->InsertStatement(0, Statement.ToSharedRef()));

	TestTrue(TEXT("The field is renamed twice"), Holder->RenameField(TEXT("Count"), TEXT("Total")).bOk && Holder->RenameField(TEXT("Total"), TEXT("Sum")).bOk);
	TestEqual(TEXT("The moved clause of the field's class spells the last name"), RenameUses::Block(*Holder, 0), FString(TEXT("setY=Sum")));
	TestEqual(TEXT("The moved clause of the other class spells the last name"), RenameUses::Block(*User, 0), FString(TEXT("setX=H.Sum")));
	TestEqual(TEXT("The use through an instance in the edited body spells the last name"), RenameUses::Body(*User, TEXT("Read")), FString(TEXT("setX=3H.Sum+1")));

	FString Regenerated;
	if (!Scope.RegenerateSource(*this, TEXT("rum_holder"), Regenerated))
	{
		return false;
	}

	const FString Stripped = StripWhitespace(Regenerated);
	TestTrue(TEXT("The file spells the last name in the moved clauses and in the edited body"), Stripped.Contains(TEXT("block:setY=Sumblock:setY=1")) && Stripped.Contains(TEXT("setX=3H.Sum+1")) && Stripped.Contains(TEXT("block:setX=H.Sumblock:setX=1")));
	TestFalse(TEXT("And neither earlier name"), Stripped.Contains(TEXT("Count")) || Stripped.Contains(TEXT("Total")));
	if (!TestTrue(TEXT("The regenerated file compiles"), Scope.RecompileWithTexts(Regenerated)))
	{
		return false;
	}

	TestFalse(TEXT("Nothing is left modified"), Holder->IsModified() || User->IsModified());
	return !HasAnyErrors();
}

// -----------------------------------------------------------------------------------------------------
// A renamed member is respelled where the source writes it, and a value the source does not write has nothing to
// respell: a field declared with its type alone keeps it alone, whether or not its class can be instantiated, and a
// member an archetype leaves to its declaration's default is not written into it. An edit made after the rename is
// written, under the new name.
// -----------------------------------------------------------------------------------------------------

namespace UE::VerseCodeModel::Tests::RenameUses
{
	static const TCHAR* UnwrittenValuesText = TEXT(
		"ruv_part<public> := class:\n"
		"    Size<public>:int = 1\n"
		"\n"
		"ruv_nest<public> := class:\n"
		"    Inner<public>:ruv_part = ruv_part{}\n"
		"    Many<public>:[]ruv_part = array{ruv_part{}}\n"
		"    Maybe<public>:?ruv_part = option{ruv_part{}}\n"
		"    Pair<public>:tuple(ruv_part, int) = (ruv_part{}, 2)\n"
		"    Named<public>:[string]ruv_part = map{\"one\" => ruv_part{}}\n"
		"\n"
		"ruv_any<public> := class<abstract>:\n"
		"    Weight<public>:int\n"
		"\n"
		"ruv_state<public> := class<abstract>(ruv_any):\n"
		"    Range<public>:float = 4.0\n"
		"    Near<public>()<transacts><decides>:void=\n"
		"        Range > 1.0\n"
		"\n"
		"ruv_slot<public> := class<abstract>:\n"
		"    Parent<public>:ruv_any\n"
		"\n"
		"ruv_holder<public> := class(ruv_slot):\n"
		"    Parent<override>:ruv_state\n"
		"    Kept<public>:ruv_part\n"
		"    Made<public>:ruv_nest = ruv_nest{}\n");
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelRenameUsesUnwrittenValuesTest, "System.VerseCodeModel.RenameUses.UnwrittenValues", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelRenameUsesUnwrittenValuesTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;

	const FVerseCodeModelTestScope Scope(RenameUses::UnwrittenValuesText);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Part = Scope.FindSubjectClass(*this, TEXT("ruv_part"));
	const TSharedPtr<FVerseCodeModelClass> State = Scope.FindSubjectClass(*this, TEXT("ruv_state"));
	const TSharedPtr<FVerseCodeModelClass> Holder = Scope.FindSubjectClass(*this, TEXT("ruv_holder"));
	if (!Part.IsValid() || !State.IsValid() || !Holder.IsValid())
	{
		return false;
	}

	const TCHAR* HolderAsWritten = TEXT("ruv_holder<public>:=class(ruv_slot):Parent<override>:ruv_stateKept<public>:ruv_partMade<public>:ruv_nest=ruv_nest{}");

	// A member of a class that can be instantiated.
	if (!TestTrue(TEXT("A field of the class two values are of is renamed"), Part->RenameField(TEXT("Size"), TEXT("Extent")).bOk))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelArchetypeValue> Kept = ResolveMutableValueAs<FVerseCodeModelArchetypeValue>(Holder->GetMutableField(TEXT("Kept")));
	const TSharedPtr<FVerseCodeModelArchetypeValue> Made = ResolveMutableValueAs<FVerseCodeModelArchetypeValue>(Holder->GetMutableField(TEXT("Made")));
	if (!TestTrue(TEXT("The class holds an instance in each of the two fields"), Kept.IsValid() && Made.IsValid()))
	{
		return false;
	}

	TestTrue(TEXT("The value standing in for a declaration that writes none names the member as its class now does"), Kept->GetElementIndex(TEXT("Extent")) != INDEX_NONE);
	TestTrue(TEXT("The values spell the renamed member, at once or under an array, an option, a tuple and a map"), Kept->IsModified() && Made->IsModified());
	TestFalse(TEXT("Which is not an edit of them"), Kept->IsEdited() || Made->IsEdited());

	FString Regenerated;
	if (Scope.RegenerateSource(*this, TEXT("ruv_part"), Regenerated))
	{
		AddInfo(FString::Printf(TEXT("Member of an instantiable class renamed:\n%s"), *Regenerated));
		const FString Stripped = StripWhitespace(Regenerated);
		TestTrue(TEXT("The file renames the declaration"), Stripped.Contains(TEXT("Extent<public>:int=1")));
		TestTrue(TEXT("The class holding the values is written as it was: the declaration with a type alone takes no initializer, and the archetype no member"), Stripped.Contains(HolderAsWritten));
	}

	// A member of a class that cannot, held by a declaration that overrides with a type alone.
	if (!TestTrue(TEXT("A field of the class that cannot be instantiated is renamed"), State->RenameField(TEXT("Range"), TEXT("Reach")).bOk))
	{
		return false;
	}

	if (Scope.RegenerateSource(*this, TEXT("ruv_state"), Regenerated))
	{
		AddInfo(FString::Printf(TEXT("Member of an abstract class renamed:\n%s"), *Regenerated));
		const FString Stripped = StripWhitespace(Regenerated);
		TestTrue(TEXT("The file renames the declaration and respells its use"), Stripped.Contains(TEXT("Reach<public>:float=4.0")) && Stripped.Contains(TEXT("Reach>1.0")));
		TestTrue(TEXT("The class holding a value of it is still written as it was"), Stripped.Contains(HolderAsWritten));
	}

	// Edits made after the rename: of the value that stands in, and of an element of an array the archetype leaves to its default.
	const TSharedPtr<FVerseCodeModelCompositeValue> Many = StaticCastSharedPtr<FVerseCodeModelCompositeValue>(Made->GetMutableElementValueByName(TEXT("Many")).Pin());
	const TSharedPtr<FVerseCodeModelCompositeValue> First = Many.IsValid() ? StaticCastSharedPtr<FVerseCodeModelCompositeValue>(Many->GetMutableElementValue(0).Pin()) : nullptr;
	if (!TestTrue(TEXT("The renamed member is set in the value that stands in"), Kept->TrySetElementValueByName<FVerseCodeModelIntValue>(TEXT("Extent"), 5).bOk)
		|| !TestTrue(TEXT("And in an element of the array"), First.IsValid() && First->TrySetElementValueByName<FVerseCodeModelIntValue>(TEXT("Extent"), 3).bOk))
	{
		return false;
	}

	TestTrue(TEXT("Both values are edited now"), Kept->IsEdited() && Made->IsEdited());
	if (!Scope.RegenerateSource(*this, TEXT("ruv_holder"), Regenerated))
	{
		return false;
	}

	AddInfo(FString::Printf(TEXT("Members set after their rename:\n%s"), *Regenerated));
	const FString Stripped = StripWhitespace(Regenerated);
	TestTrue(TEXT("The declaration takes an initializer and the archetype the array, both under the new name, and nothing else is added"),
		Stripped.Contains(TEXT("ruv_holder<public>:=class(ruv_slot):Parent<override>:ruv_stateKept<public>:ruv_part=ruv_part{Extent:=5}Made<public>:ruv_nest=ruv_nest{Many:=array{ruv_part{Extent:=3}}}")));

	if (!TestTrue(TEXT("The regenerated file compiles"), Scope.RecompileWithTexts(Regenerated)))
	{
		return false;
	}

	TestTrue(TEXT("The same class nodes are back after the build"), Scope.FindSubjectClass(*this, TEXT("ruv_holder")) == Holder && Scope.FindSubjectClass(*this, TEXT("ruv_state")) == State);
	TestFalse(TEXT("Nothing is left modified"), Part->IsModified() || State->IsModified() || Holder->IsModified());
	return !HasAnyErrors();
}

// -----------------------------------------------------------------------------------------------------
// A function exported as text after a rename spells the new names its body uses, as its body text does: in the class
// of the renamed members, in a subclass and through an instance.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelRenameUsesExportedFunctionTest, "System.VerseCodeModel.RenameUses.ExportedFunctionText", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelRenameUsesExportedFunctionTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;

	const FVerseCodeModelTestScope Scope(RenameUses::FixtureText);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
	const RenameUses::FClasses Classes = RenameUses::FindClasses(*this, Scope);
	if (!Classes.IsValid())
	{
		return false;
	}

	if (!TestTrue(TEXT("A field is renamed"), Classes.Base->RenameField(TEXT("Count"), TEXT("Total")).bOk)
		|| !TestTrue(TEXT("A function is renamed"), Classes.Base->RenameFunction(TEXT("Bump"), TEXT("Raise")).bOk))
	{
		return false;
	}

	const auto Exported = [&CodeModel](const FVerseCodeModelClass& Class, const TCHAR* FunctionName)
	{
		const TSharedPtr<const FVerseCodeModelFunction> Function = Class.GetFunction(FunctionName).Pin();
		return Function.IsValid() ? StripWhitespace(Function->ExportVerseText().Get(FString())) : FString(TEXT("<no function>"));
	};

	TestEqual(TEXT("A function of the class is exported with the field's new name"), Exported(*Classes.Base, TEXT("Twice")), FString(TEXT("Twice<public>():int=Total*2")));
	TestEqual(TEXT("The renamed function is exported under its new name, its body respelled and its comment kept"), Exported(*Classes.Base, TEXT("Raise")), FString(TEXT("Raise<public>():void=setTotal=Total+1#bump")));
	TestEqual(TEXT("A function of a subclass is exported with both new names"), Exported(*Classes.Child, TEXT("Report")), FString(TEXT("Report<public>():int=Raise()Total+Limit")));
	TestEqual(TEXT("A function using them through an instance is exported with both, and with the class's own field as it was"), Exported(*Classes.Other, TEXT("Read")), FString(TEXT("Read<public>():int=Holder.Raise()Holder.Total+Count")));
	TestEqual(TEXT("A function of a class that only shares the names is exported as it was"), Exported(*Classes.Unrelated, TEXT("Bump")), FString(TEXT("Bump<public>():int=Count")));
	TestTrue(TEXT("The exported text ends on the body text the function holds"), Exported(*Classes.Child, TEXT("Report")).EndsWith(RenameUses::Body(*Classes.Child, TEXT("Report"))));
	return !HasAnyErrors();
}

#endif // WITH_AUTOMATION_TESTS
