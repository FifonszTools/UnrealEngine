// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "Misc/Guid.h"
#include "Nodes/VerseCodeModelClass.h"
#include "Templates/SharedPointer.h"
#include "Types/VerseCodeModelEffect.h"
#include "VerseCodeModel.h"
#include "VerseCodeModelTestScope.h"

namespace UE::VerseCodeModel::Tests::ClassEffect
{
	static const TCHAR* FixtureText = TEXT(
		"ce_plain<public> := class:\n"
		"    Value<public>:int = 1\n"
		"\n"
		"ce_transacts<public> := class<transacts>:\n"
		"    Value<public>:int = 1\n"
		"\n"
		"ce_several<public> := class<reads><writes><allocates>:\n"
		"    var Count<public>:int = 0\n"
		"\n"
		"ce_computes<public> := class<abstract><computes>:\n"
		"    Value<public>:int = 1\n");

	/** A second file for a scope, which a build then replaces with the file of a class added to one of its own. */
	static const TCHAR* FillerFileText = TEXT(
		"ce_filler<public> := class:\n"
		"    Unused<public>:int = 0\n");

	using E = EVerseCodeModelEffect;
}

// -----------------------------------------------------------------------------------------------------
// A class's effects are read from the program, apart from its other specifiers, and an untouched class regenerates
// unchanged.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelClassEffectReadTest, "System.VerseCodeModel.ClassEffect.Read", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelClassEffectReadTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;
	using ClassEffect::E;

	FVerseCodeModelEffectSet Unordered;
	Unordered.Add(E::Writes);
	Unordered.Add(E::Reads);
	Unordered.Add(E::Writes);
	Unordered.Add(E::Count);
	TestTrue(TEXT("Two sets of the same effects are equal whatever order they were added in"), Unordered == FVerseCodeModelEffectSet({ E::Reads, E::Writes }));
	TestEqual(TEXT("A set lists each effect once, in enumerator order"), Unordered.ToArray(), TArray<E>({ E::Reads, E::Writes }));
	TestEqual(TEXT("A set spells its specifiers as source does"), Unordered.ToText(), FString(TEXT("<reads><writes>")));
	TestTrue(TEXT("A set says which effects it has"), Unordered.Has(E::Reads) && !Unordered.Has(E::Transacts));
	Unordered.Remove(E::Reads);
	TestTrue(TEXT("An effect is taken out of a set"), Unordered == FVerseCodeModelEffectSet({ E::Writes }) && !Unordered.IsEmpty());
	TestTrue(TEXT("A set built from an array equals one built from a list"), FVerseCodeModelEffectSet(TArray<E>({ E::Allocates, E::Computes })) == FVerseCodeModelEffectSet({ E::Computes, E::Allocates }));
	TestTrue(TEXT("An empty set is empty and spells nothing"), FVerseCodeModelEffectSet().IsEmpty() && FVerseCodeModelEffectSet().ToText().IsEmpty());
	TestEqual(TEXT("An effect spells the word the source writes"), FString(LexToString(E::Allocates)), FString(TEXT("allocates")));

	const FVerseCodeModelTestScope Scope(ClassEffect::FixtureText);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Plain = Scope.FindSubjectClass(*this, TEXT("ce_plain"));
	const TSharedPtr<FVerseCodeModelClass> Transacts = Scope.FindSubjectClass(*this, TEXT("ce_transacts"));
	const TSharedPtr<FVerseCodeModelClass> Several = Scope.FindSubjectClass(*this, TEXT("ce_several"));
	const TSharedPtr<FVerseCodeModelClass> Computes = Scope.FindSubjectClass(*this, TEXT("ce_computes"));
	if (!Plain.IsValid() || !Transacts.IsValid() || !Several.IsValid() || !Computes.IsValid())
	{
		return false;
	}

	TestTrue(TEXT("A class that states no effect has none"), Plain->GetEffects().IsEmpty());
	TestTrue(TEXT("class<transacts> states Transacts alone, not what the compiler expands it to"), Transacts->GetEffects() == FVerseCodeModelEffectSet({ E::Transacts }));
	TestTrue(TEXT("class<reads><writes><allocates> states the three"), Several->GetEffects() == FVerseCodeModelEffectSet({ E::Reads, E::Writes, E::Allocates }));
	TestTrue(TEXT("class<abstract><computes> states Computes as its effect"), Computes->GetEffects() == FVerseCodeModelEffectSet({ E::Computes }));
	TestEqual(TEXT("And abstract as its only other specifier"), Computes->GetSpecifiers(), TArray<EVerseCodeModelClassSpecifier>({ EVerseCodeModelClassSpecifier::Abstract }));
	TestTrue(TEXT("An effect is not listed among the class specifiers"), Transacts->GetSpecifiers().IsEmpty());
	TestFalse(TEXT("A class nobody edited is not modified"), Plain->IsModified() || Transacts->IsModified() || Several->IsModified() || Computes->IsModified());

	FString First;
	if (!Scope.RegenerateSource(*this, TEXT("ce_transacts"), First))
	{
		return false;
	}

	const FString Stripped = StripWhitespace(First);
	TestTrue(TEXT("An untouched file keeps every effect as written"),
		Stripped.Contains(TEXT("ce_plain<public>:=class:"))
		&& Stripped.Contains(TEXT("ce_transacts<public>:=class<transacts>:"))
		&& Stripped.Contains(TEXT("ce_several<public>:=class<reads><writes><allocates>:"))
		&& Stripped.Contains(TEXT("ce_computes<public>:=class<abstract><computes>:")));

	if (!TestTrue(TEXT("The regenerated file compiles"), Scope.RecompileWithTexts(First)))
	{
		return false;
	}

	TestTrue(TEXT("The same class node is back after the build, with the same effects"), Scope.FindSubjectClass(*this, TEXT("ce_several")) == Several && Several->GetEffects() == FVerseCodeModelEffectSet({ E::Reads, E::Writes, E::Allocates }));
	FString Second;
	TestTrue(TEXT("A second regeneration changes nothing"), Scope.RegenerateSource(*this, TEXT("ce_transacts"), Second) && Second == First);
	return !HasAnyErrors();
}

// -----------------------------------------------------------------------------------------------------
// A class's effects are set through the model, written, compiled and read back.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelClassEffectSetTest, "System.VerseCodeModel.ClassEffect.Set", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelClassEffectSetTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;
	using ClassEffect::E;

	const FVerseCodeModelTestScope Scope(ClassEffect::FixtureText);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
	const TSharedPtr<FVerseCodeModelClass> Plain = Scope.FindSubjectClass(*this, TEXT("ce_plain"));
	const TSharedPtr<FVerseCodeModelClass> Transacts = Scope.FindSubjectClass(*this, TEXT("ce_transacts"));
	const TSharedPtr<FVerseCodeModelClass> Several = Scope.FindSubjectClass(*this, TEXT("ce_several"));
	const TSharedPtr<FVerseCodeModelClass> Computes = Scope.FindSubjectClass(*this, TEXT("ce_computes"));
	if (!Plain.IsValid() || !Transacts.IsValid() || !Several.IsValid() || !Computes.IsValid())
	{
		return false;
	}

	const FVerseCodeModelEffectSet ReadsWritesAllocates({ E::Reads, E::Writes, E::Allocates });
	const auto Edit = [&]()
	{
		TestTrue(TEXT("The effects a class already states are taken"), Transacts->SetEffects(FVerseCodeModelEffectSet({ E::Transacts })).bOk);
		TestFalse(TEXT("And are not an edit"), Transacts->IsModified());
		TestTrue(TEXT("A class that states none takes <transacts>"), Plain->CanSetEffects(FVerseCodeModelEffectSet({ E::Transacts })).bOk && Plain->SetEffects(FVerseCodeModelEffectSet({ E::Transacts })).bOk);
		TestTrue(TEXT("<transacts> is replaced by three effects"), Transacts->SetEffects(ReadsWritesAllocates).bOk);
		TestTrue(TEXT("One of three effects is dropped"), Several->SetEffects(FVerseCodeModelEffectSet({ E::Reads, E::Writes, E::Allocates })).bOk && Several->SetEffects(FVerseCodeModelEffectSet({ E::Writes, E::Allocates })).bOk);
		TestTrue(TEXT("The effect beside another specifier is taken off"), Computes->SetEffects(FVerseCodeModelEffectSet()).bOk);
	};

	Edit();
	TestTrue(TEXT("The classes state the effects set"),
		Plain->GetEffects() == FVerseCodeModelEffectSet({ E::Transacts })
		&& Transacts->GetEffects() == ReadsWritesAllocates
		&& Several->GetEffects() == FVerseCodeModelEffectSet({ E::Writes, E::Allocates })
		&& Computes->GetEffects().IsEmpty());
	TestTrue(TEXT("Each edited class is modified"), Plain->IsModified() && Transacts->IsModified() && Several->IsModified() && Computes->IsModified());
	TestEqual(TEXT("Setting effects leaves the other specifiers alone"), Computes->GetSpecifiers(), TArray<EVerseCodeModelClassSpecifier>({ EVerseCodeModelClassSpecifier::Abstract }));

	if (!TestTrue(TEXT("The unchanged source builds again"), Scope.Recompile()))
	{
		return false;
	}
	TestTrue(TEXT("A build without a save puts the effects back"),
		Plain->GetEffects().IsEmpty() && Transacts->GetEffects() == FVerseCodeModelEffectSet({ E::Transacts }) && Computes->GetEffects() == FVerseCodeModelEffectSet({ E::Computes }) && !Plain->IsModified() && !Transacts->IsModified());

	Edit();
	if (!Scope.RecompileBroken(*this))
	{
		return false;
	}
	TestTrue(TEXT("A failed build keeps the effects set"), Plain->GetEffects() == FVerseCodeModelEffectSet({ E::Transacts }) && Transacts->GetEffects() == ReadsWritesAllocates && Plain->IsModified());
	if (!TestTrue(TEXT("The source builds again"), Scope.Recompile()))
	{
		return false;
	}

	Edit();
	FString Regenerated;
	if (!Scope.RegenerateSource(*this, TEXT("ce_plain"), Regenerated))
	{
		return false;
	}

	AddInfo(FString::Printf(TEXT("Effects set:\n%s"), *Regenerated));
	const FString Stripped = StripWhitespace(Regenerated);
	TestTrue(TEXT("The file states <transacts> on the class that stated none"), Stripped.Contains(TEXT("ce_plain<public>:=class<transacts>:")));
	TestTrue(TEXT("The file states the three effects in place of <transacts>"), Stripped.Contains(TEXT("ce_transacts<public>:=class<reads><writes><allocates>:")));
	TestTrue(TEXT("The file drops the one effect taken off"), Stripped.Contains(TEXT("ce_several<public>:=class<writes><allocates>:")));
	TestTrue(TEXT("The file keeps the other specifier and drops the effect"), Stripped.Contains(TEXT("ce_computes<public>:=class<abstract>:")));

	if (!TestTrue(TEXT("The regenerated file compiles"), Scope.RecompileWithTexts(Regenerated)))
	{
		return false;
	}

	TestTrue(TEXT("The same class nodes are back after the build"), CodeModel.FindClass(Plain->GetVersePath()).Pin() == Plain && CodeModel.FindClass(Transacts->GetVersePath()).Pin() == Transacts);
	TestTrue(TEXT("The build reads back the effects set"),
		Plain->GetEffects() == FVerseCodeModelEffectSet({ E::Transacts })
		&& Transacts->GetEffects() == ReadsWritesAllocates
		&& Several->GetEffects() == FVerseCodeModelEffectSet({ E::Writes, E::Allocates })
		&& Computes->GetEffects().IsEmpty());
	TestFalse(TEXT("Nothing is left modified"), Plain->IsModified() || Transacts->IsModified() || Several->IsModified() || Computes->IsModified());

	const UE::Core::FVersePath RenamedPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("ce_renamed"));
	TestEqual(TEXT("The class is renamed"), CodeModel.RenameClass(Computes->GetVersePath(), TEXT("ce_renamed")), RenamedPath);
	TestTrue(TEXT("A renamed class takes an effect"), Computes->SetEffects(FVerseCodeModelEffectSet({ E::Computes })).bOk);
	FString Renamed;
	if (Scope.RegenerateSource(*this, TEXT("ce_renamed"), Renamed))
	{
		TestTrue(TEXT("The file states the effect on the renamed class"), StripWhitespace(Renamed).Contains(TEXT("ce_renamed<public>:=class<abstract><computes>:")));
		if (TestTrue(TEXT("The file of the renamed class compiles"), Scope.RecompileWithTexts(Renamed)))
		{
			TestTrue(TEXT("The renamed class reads back its effect, unmodified"), Computes->GetEffects() == FVerseCodeModelEffectSet({ E::Computes }) && !Computes->IsModified());
		}
	}

	return !HasAnyErrors();
}

// -----------------------------------------------------------------------------------------------------
// An effect Verse rejects on a class is refused with the reason.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelClassEffectRefusalsTest, "System.VerseCodeModel.ClassEffect.Refusals", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelClassEffectRefusalsTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;
	using ClassEffect::E;

	const FVerseCodeModelTestScope Scope(ClassEffect::FixtureText);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
	const TSharedPtr<FVerseCodeModelClass> Plain = Scope.FindSubjectClass(*this, TEXT("ce_plain"));
	if (!Plain.IsValid())
	{
		return false;
	}

	const FVerseCodeModelResult Decides = Plain->SetEffects(FVerseCodeModelEffectSet({ E::Decides }));
	TestTrue(TEXT("<decides> is refused on a class, and the reason says so"), !Decides.bOk && Decides.Reason.ToString().Contains(TEXT("<decides> is not allowed on a class")));
	const FVerseCodeModelResult Suspends = Plain->SetEffects(FVerseCodeModelEffectSet({ E::Transacts, E::Suspends }));
	TestTrue(TEXT("<suspends> is refused on a class, and the reason says so"), !Suspends.bOk && Suspends.Reason.ToString().Contains(TEXT("<suspends> is not allowed on a class")));
	const FVerseCodeModelResult Together = Plain->SetEffects(FVerseCodeModelEffectSet({ E::Transacts, E::Reads }));
	TestTrue(TEXT("<transacts> with <reads> is refused, and the reason names both"), !Together.bOk && Together.Reason.ToString().Contains(TEXT("transacts")) && Together.Reason.ToString().Contains(TEXT("reads")) && Together.Reason.ToString().Contains(TEXT("cannot be stated together")));
	TestFalse(TEXT("<transacts> with <computes> is refused"), Plain->CanSetEffects(FVerseCodeModelEffectSet({ E::Computes, E::Transacts })).bOk);
	TestTrue(TEXT("The refusals left the class as it was"), Plain->GetEffects().IsEmpty() && !Plain->IsModified());

	const FVerseCodeModelValidation& Validation = CodeModel.Validation();
	const FVerseCodeModelAccessCheck DecidesCheck = Validation.CanStateClassEffects(FVerseCodeModelEffectSet({ E::Decides }));
	TestTrue(TEXT("Validation refuses <decides> for a class, with the reason"), !DecidesCheck.bAllowed && DecidesCheck.Reason.Contains(TEXT("<decides> is not allowed on a class")));
	TestFalse(TEXT("Validation refuses <transacts> with <writes>"), Validation.CanStateClassEffects(FVerseCodeModelEffectSet({ E::Transacts, E::Writes })).bAllowed);
	TestTrue(TEXT("Validation allows each effect a class may state"),
		Validation.CanStateClassEffects(FVerseCodeModelEffectSet({ E::Computes })).bAllowed
		&& Validation.CanStateClassEffects(FVerseCodeModelEffectSet({ E::Transacts })).bAllowed
		&& Validation.CanStateClassEffects(FVerseCodeModelEffectSet({ E::Reads, E::Writes, E::Allocates })).bAllowed
		&& Validation.CanStateClassEffects(FVerseCodeModelEffectSet()).bAllowed);

	TestTrue(TEXT("The class is removed"), CodeModel.RemoveClass(Plain->GetVersePath()).bOk);
	const FVerseCodeModelResult Removed = Plain->SetEffects(FVerseCodeModelEffectSet({ E::Transacts }));
	TestTrue(TEXT("A class on its way out takes no effect, and the reason says so"), !Removed.bOk && Removed.Reason.ToString().Contains(TEXT("is being removed")));
	return !HasAnyErrors();
}

// -----------------------------------------------------------------------------------------------------
// A class printed from the model alone keeps its effects: a declaration text, an imported class, an added class,
// a generated class.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelClassEffectSkeletonTest, "System.VerseCodeModel.ClassEffect.Skeleton", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelClassEffectSkeletonTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;
	using ClassEffect::E;

	const FVerseCodeModelTestScope Scope(ClassEffect::FixtureText, { ClassEffect::FillerFileText });
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
	const TSharedPtr<FVerseCodeModelClass> Transacts = Scope.FindSubjectClass(*this, TEXT("ce_transacts"));
	const TSharedPtr<FVerseCodeModelClass> Computes = Scope.FindSubjectClass(*this, TEXT("ce_computes"));
	if (!Transacts.IsValid() || !Computes.IsValid())
	{
		return false;
	}

	FString Declaration;
	TestTrue(TEXT("A declaration text keeps the effect"), CodeModel.Text().BuildClassDeclarationText(Transacts->GetVersePath(), Declaration) && StripWhitespace(Declaration).StartsWith(TEXT("ce_transacts<public>:=class<transacts>:")));
	TestTrue(TEXT("A declaration text writes the effect after the other specifiers"), CodeModel.Text().BuildClassDeclarationText(Computes->GetVersePath(), Declaration) && StripWhitespace(Declaration).StartsWith(TEXT("ce_computes<public>:=class<abstract><computes>:")));

	const FString CopyName = TEXT("ce_copy_") + FGuid::NewGuid().ToString(EGuidFormats::Digits).ToLower();
	const UE::Core::FVersePath CopyPath = FVerseCodeModelTestScope::MakeTestVersePath(CopyName);
	if (!TestTrue(TEXT("The exported class imports at a new path"), CodeModel.Text().ImportClassText(CodeModel.Text().ExportClassText(Transacts->GetVersePath()), CopyPath).bOk))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Copy = CodeModel.FindClass(CopyPath).Pin();
	if (!TestNotNull(TEXT("The new class is open"), Copy.Get()))
	{
		return false;
	}

	TestTrue(TEXT("The imported class states the effect of the class it was copied from"), Copy->GetEffects() == FVerseCodeModelEffectSet({ E::Transacts }));
	TestFalse(TEXT("A class text stating an effect a class may not is not imported"),
		CodeModel.Text().ImportClassText(TEXT("src<public> := class<decides>:\n    Value<public>:int = 1\n"), FVerseCodeModelTestScope::MakeTestVersePath(TEXT("ce_bad_") + FGuid::NewGuid().ToString(EGuidFormats::Digits).ToLower())).bOk);

	FString CopySource;
	if (!TestTrue(TEXT("The new class's source regenerates"), CodeModel.Source().RegenerateClassSourceText(CopyPath, CopySource)))
	{
		return false;
	}
	TestTrue(TEXT("The new class's file states the effect"), StripWhitespace(CopySource).Contains(CopyName + TEXT("<public>:=class<transacts>:")));

	const FString AddedName = TEXT("ce_added_") + FGuid::NewGuid().ToString(EGuidFormats::Digits).ToLower();
	const UE::Core::FVersePath AddedPath = FVerseCodeModelTestScope::MakeTestVersePath(AddedName);
	if (!TestTrue(TEXT("A class is added"), CodeModel.AddClass(AddedPath).IsValid()))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Added = CodeModel.FindClass(AddedPath).Pin();
	TestTrue(TEXT("The added class takes effects"), Added.IsValid() && Added->SetEffects(FVerseCodeModelEffectSet({ E::Reads, E::Allocates })).bOk);

	FString AddedSource;
	if (!TestTrue(TEXT("The added class's source regenerates"), CodeModel.Source().RegenerateClassSourceText(AddedPath, AddedSource)))
	{
		return false;
	}
	TestTrue(TEXT("The added class's file states its effects"), StripWhitespace(AddedSource).Contains(AddedName + TEXT("<public>:=class<reads><allocates>")));

	FString FileText;
	if (!Scope.RegenerateSource(*this, TEXT("ce_transacts"), FileText))
	{
		return false;
	}

	if (!TestTrue(TEXT("The three files compile"), Scope.RecompileWithClassFiles(FileText, { CopyPath, AddedPath })))
	{
		return false;
	}

	TestTrue(TEXT("The imported class survives the build with its effect, unmodified"), CodeModel.FindClass(CopyPath).Pin() == Copy && Copy->GetEffects() == FVerseCodeModelEffectSet({ E::Transacts }) && !Copy->IsModified());
	TestTrue(TEXT("The added class survives the build with its effects, unmodified"), CodeModel.FindClass(AddedPath).Pin() == Added && Added->GetEffects() == FVerseCodeModelEffectSet({ E::Reads, E::Allocates }) && !Added->IsModified());

	const FString GeneratedName = TEXT("ce_generated_") + FGuid::NewGuid().ToString(EGuidFormats::Digits).ToLower();
	const UE::Core::FVersePath GeneratedPath = FVerseCodeModelTestScope::MakeTestVersePath(GeneratedName);
	if (TestTrue(TEXT("A generated class is declared"), CodeModel.AddGeneratedClass(GeneratedPath).IsValid()))
	{
		const TSharedPtr<FVerseCodeModelClass> Generated = CodeModel.FindClass(GeneratedPath).Pin();
		TestTrue(TEXT("The generated class takes an effect"), Generated.IsValid() && Generated->SetEffects(FVerseCodeModelEffectSet({ E::Computes })).bOk);
		TestTrue(TEXT("A generated class's export states its effect"), StripWhitespace(CodeModel.Text().ExportClassText(GeneratedPath)).Contains(GeneratedName + TEXT("<public>:=class<computes>")));
		FString GeneratedDeclaration;
		TestTrue(TEXT("A generated class's declaration text states its effect"), CodeModel.Text().BuildClassDeclarationText(GeneratedPath, GeneratedDeclaration) && StripWhitespace(GeneratedDeclaration).StartsWith(GeneratedName + TEXT("<public>:=class<computes>")));
	}

	return !HasAnyErrors();
}

namespace UE::VerseCodeModel::Tests::ClassEffect
{
	static const TCHAR* RulesFixtureText = TEXT(
		"cer_predicts<public> := struct<predicts>:\n"
		"    Value<public>:int = 1\n"
		"\n"
		"cer_one<public> := class:\n"
		"    Value<public>:int = 1\n"
		"\n"
		"cer_unique<public> := class<unique>:\n"
		"    Value<public>:int = 1\n"
		"\n"
		"cer_computes<public> := class<computes>:\n"
		"    Value<public>:int = 1\n"
		"\n"
		"cer_var<public> := class:\n"
		"    var Count<public>:int = 0\n"
		"\n"
		"cer_base<public> := class:\n"
		"    Value<public>:int = 1\n"
		"\n"
		"cer_child<public> := class(cer_base):\n"
		"    Other<public>:int = 2\n"
		"\n"
		"cer_orphan<public> := class:\n"
		"    Value<public>:int = 1\n"
		"\n"
		"cer_block<public> := class:\n"
		"    var Step<public>:int = 0\n"
		"\n"
		"    block:\n"
		"        set Step = 1\n");
}

// -----------------------------------------------------------------------------------------------------
// <predicts> is read from the program, kept by every way a class is written, and taken off and put back.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelClassEffectPredictsTest, "System.VerseCodeModel.ClassEffect.Predicts", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelClassEffectPredictsTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;
	using ClassEffect::E;

	TestEqual(TEXT("Predicts spells the word the source writes"), FString(LexToString(E::Predicts)), FString(TEXT("predicts")));
	TestEqual(TEXT("A set spells <predicts> after the effects it qualifies"), FVerseCodeModelEffectSet({ E::Predicts, E::Transacts }).ToText(), FString(TEXT("<transacts><predicts>")));

	const FVerseCodeModelTestScope Scope(ClassEffect::RulesFixtureText);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
	const TSharedPtr<FVerseCodeModelClass> Predicts = Scope.FindSubjectClass(*this, TEXT("cer_predicts"));
	if (!Predicts.IsValid())
	{
		return false;
	}

	TestTrue(TEXT("struct<predicts> states Predicts"), Predicts->GetEffects() == FVerseCodeModelEffectSet({ E::Predicts }) && Predicts->HasEffect(E::Predicts) && !Predicts->HasEffect(E::Transacts));
	TestFalse(TEXT("And is not modified"), Predicts->IsModified());

	FString Declaration;
	TestTrue(TEXT("A declaration text keeps <predicts>"), CodeModel.Text().BuildClassDeclarationText(Predicts->GetVersePath(), Declaration) && StripWhitespace(Declaration).StartsWith(TEXT("cer_predicts<public>:=struct<predicts>:")));

	const UE::Core::FVersePath CopyPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("cer_copy_") + FGuid::NewGuid().ToString(EGuidFormats::Digits).ToLower());
	if (TestTrue(TEXT("The exported struct imports at a new path"), CodeModel.Text().ImportClassText(CodeModel.Text().ExportClassText(Predicts->GetVersePath()), CopyPath).bOk))
	{
		const TSharedPtr<FVerseCodeModelClass> Copy = CodeModel.FindClass(CopyPath).Pin();
		TestTrue(TEXT("The imported struct states <predicts>"), Copy.IsValid() && Copy->HasEffect(E::Predicts));
	}

	TestTrue(TEXT("<predicts> is taken off"), Predicts->CanRemoveEffect(E::Predicts).bOk && Predicts->RemoveEffect(E::Predicts).bOk && Predicts->GetEffects().IsEmpty() && Predicts->IsModified());
	FString Without;
	if (!Scope.RegenerateSource(*this, TEXT("cer_predicts"), Without))
	{
		return false;
	}
	TestTrue(TEXT("The file drops <predicts>"), StripWhitespace(Without).Contains(TEXT("cer_predicts<public>:=struct:")));

	TestTrue(TEXT("<predicts> is put back"), Predicts->CanAddEffect(E::Predicts).bOk && Predicts->AddEffect(E::Predicts).bOk && Predicts->HasEffect(E::Predicts));
	TestFalse(TEXT("Which leaves nothing to write"), Predicts->IsModified());
	FString Back;
	TestTrue(TEXT("The file states <predicts> as written"), Scope.RegenerateSource(*this, TEXT("cer_predicts"), Back) && StripWhitespace(Back).Contains(TEXT("cer_predicts<public>:=struct<predicts>:")));
	return !HasAnyErrors();
}

// -----------------------------------------------------------------------------------------------------
// Effects are added and taken off one at a time, each step checked as a whole set is.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelClassEffectOneAtATimeTest, "System.VerseCodeModel.ClassEffect.OneAtATime", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelClassEffectOneAtATimeTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;
	using ClassEffect::E;

	const FVerseCodeModelTestScope Scope(ClassEffect::RulesFixtureText);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> One = Scope.FindSubjectClass(*this, TEXT("cer_one"));
	if (!One.IsValid())
	{
		return false;
	}

	TestFalse(TEXT("A class that states no effect has none to ask for"), One->HasEffect(E::Reads));
	TestTrue(TEXT("An effect is added"), One->CanAddEffect(E::Writes).bOk && One->AddEffect(E::Writes).bOk);
	TestTrue(TEXT("A second effect is added, and the set keeps enumerator order"), One->AddEffect(E::Reads).bOk && One->GetEffects().ToArray() == TArray<E>({ E::Reads, E::Writes }));
	TestTrue(TEXT("Adding an effect already stated changes nothing"), One->AddEffect(E::Reads).bOk && One->GetEffects() == FVerseCodeModelEffectSet({ E::Reads, E::Writes }));
	TestTrue(TEXT("The class says which effects it states"), One->HasEffect(E::Reads) && One->HasEffect(E::Writes) && !One->HasEffect(E::Allocates));

	const FVerseCodeModelResult Together = One->AddEffect(E::Transacts);
	TestTrue(TEXT("An effect that cannot join the ones stated is refused, with the reason"), !Together.bOk && !One->CanAddEffect(E::Transacts).bOk && Together.Reason.ToString().Contains(TEXT("cannot be stated together")));
	const FVerseCodeModelResult NotAnEffect = One->AddEffect(E::Count);
	TestTrue(TEXT("Count is not an effect, and the reason says so"), !NotAnEffect.bOk && NotAnEffect.Reason.ToString().Contains(TEXT("not an effect")));
	const FVerseCodeModelResult NotThere = One->RemoveEffect(E::Allocates);
	TestTrue(TEXT("An effect not stated is not taken off, and the reason names it"), !NotThere.bOk && !One->CanRemoveEffect(E::Allocates).bOk && NotThere.Reason.ToString().Contains(TEXT("has no 'allocates' effect")));
	TestTrue(TEXT("The refusals left the effects as they were"), One->GetEffects() == FVerseCodeModelEffectSet({ E::Reads, E::Writes }));

	TestTrue(TEXT("An effect is taken off"), One->CanRemoveEffect(E::Reads).bOk && One->RemoveEffect(E::Reads).bOk && One->GetEffects() == FVerseCodeModelEffectSet({ E::Writes }));
	TestTrue(TEXT("The class is modified"), One->IsModified());

	FString Regenerated;
	if (!Scope.RegenerateSource(*this, TEXT("cer_one"), Regenerated))
	{
		return false;
	}
	TestTrue(TEXT("The file states the effect left"), StripWhitespace(Regenerated).Contains(TEXT("cer_one<public>:=class<writes>:")));
	if (!TestTrue(TEXT("The regenerated file compiles"), Scope.RecompileWithTexts(Regenerated)))
	{
		return false;
	}
	TestTrue(TEXT("The build reads the effect back, unmodified"), One->GetEffects() == FVerseCodeModelEffectSet({ E::Writes }) && !One->IsModified());

	TestTrue(TEXT("The last effect is taken off"), One->RemoveEffect(E::Writes).bOk && One->GetEffects().IsEmpty() && One->IsModified());
	return !HasAnyErrors();
}

// -----------------------------------------------------------------------------------------------------
// Effects the rest of the class does not fit are refused, from the effects' side and from the other edit's side.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelClassEffectRulesTest, "System.VerseCodeModel.ClassEffect.Rules", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelClassEffectRulesTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;
	using ClassEffect::E;

	const FVerseCodeModelTestScope Scope(ClassEffect::RulesFixtureText);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Unique = Scope.FindSubjectClass(*this, TEXT("cer_unique"));
	const TSharedPtr<FVerseCodeModelClass> Computes = Scope.FindSubjectClass(*this, TEXT("cer_computes"));
	const TSharedPtr<FVerseCodeModelClass> Var = Scope.FindSubjectClass(*this, TEXT("cer_var"));
	const TSharedPtr<FVerseCodeModelClass> Base = Scope.FindSubjectClass(*this, TEXT("cer_base"));
	const TSharedPtr<FVerseCodeModelClass> Child = Scope.FindSubjectClass(*this, TEXT("cer_child"));
	const TSharedPtr<FVerseCodeModelClass> Orphan = Scope.FindSubjectClass(*this, TEXT("cer_orphan"));
	const TSharedPtr<FVerseCodeModelClass> Block = Scope.FindSubjectClass(*this, TEXT("cer_block"));
	if (!Unique.IsValid() || !Computes.IsValid() || !Var.IsValid() || !Base.IsValid() || !Child.IsValid() || !Orphan.IsValid() || !Block.IsValid())
	{
		return false;
	}

	// <unique> needs the effects to allocate.
	const FVerseCodeModelResult UniqueComputes = Unique->SetEffects(FVerseCodeModelEffectSet({ E::Computes }));
	TestTrue(TEXT("A <unique> class refuses <computes>, and the reason says why"), !UniqueComputes.bOk && UniqueComputes.Reason.ToString().Contains(TEXT("<unique> class allocates")));
	TestFalse(TEXT("A <unique> class refuses <reads><writes>"), Unique->CanSetEffects(FVerseCodeModelEffectSet({ E::Reads, E::Writes })).bOk);
	TestFalse(TEXT("A <unique> class refuses <reads> one effect at a time too"), Unique->CanAddEffect(E::Reads).bOk);
	TestTrue(TEXT("A <unique> class takes <allocates>"), Unique->SetEffects(FVerseCodeModelEffectSet({ E::Allocates })).bOk);
	TestTrue(TEXT("And <computes> beside it"), Unique->CanAddEffect(E::Computes).bOk);
	TestTrue(TEXT("And its last effect off, since stating none means <transacts>"), Unique->CanRemoveEffect(E::Allocates).bOk);

	const FVerseCodeModelResult MakeUnique = Computes->AddSpecifier(EVerseCodeModelClassSpecifier::Unique);
	TestTrue(TEXT("A <computes> class refuses <unique>, and the reason says why"), !MakeUnique.bOk && MakeUnique.Reason.ToString().Contains(TEXT("cannot be <unique>")) && !Computes->HasSpecifier(EVerseCodeModelClassSpecifier::Unique));
	TestTrue(TEXT("A class that states no effect takes <unique>"), Orphan->AddSpecifier(EVerseCodeModelClassSpecifier::Unique).bOk && Orphan->RemoveSpecifier(EVerseCodeModelClassSpecifier::Unique).bOk);

	// A var field needs the effects to allocate.
	const FVerseCodeModelResult VarReads = Var->SetEffects(FVerseCodeModelEffectSet({ E::Reads, E::Writes }));
	TestTrue(TEXT("A class with a var field refuses effects that do not allocate, and the reason says why"), !VarReads.bOk && VarReads.Reason.ToString().Contains(TEXT("var field allocates")));
	TestTrue(TEXT("A class with a var field takes <allocates>"), Var->SetEffects(FVerseCodeModelEffectSet({ E::Allocates })).bOk);

	// The effects must allow all that constructing each supertype may do.
	const FVerseCodeModelResult ChildComputes = Child->SetEffects(FVerseCodeModelEffectSet({ E::Computes }));
	TestTrue(TEXT("A subclass refuses effects that allow less than its superclass's, and the reason names the superclass"), !ChildComputes.bOk && ChildComputes.Reason.ToString().Contains(TEXT("cer_base")));
	TestTrue(TEXT("A subclass takes <transacts>, which a superclass stating none means"), Child->SetEffects(FVerseCodeModelEffectSet({ E::Transacts })).bOk);
	TestTrue(TEXT("A subclass takes <computes> once its superclass states it"), Base->SetEffects(FVerseCodeModelEffectSet({ E::Computes })).bOk && Child->CanSetEffects(FVerseCodeModelEffectSet({ E::Computes })).bOk);
	TestTrue(TEXT("The superclass states no effect again"), Base->SetEffects(FVerseCodeModelEffectSet()).bOk);

	const FVerseCodeModelResult Inherit = Computes->CanAddSupertype(Base->GetVersePath());
	TestTrue(TEXT("A <computes> class refuses a superclass that states no effect, and the reason says why"), !Inherit.bOk && Inherit.Reason.ToString().Contains(TEXT("may do more than the effects of")));
	TestTrue(TEXT("A class that states no effect takes that superclass"), Orphan->CanAddSupertype(Base->GetVersePath()).bOk);

	// <predicts> and a block clause exclude each other. Whether a class may state <predicts> at all depends on where it
	// is declared, so the reason is one of two.
	const FVerseCodeModelResult BlockPredicts = Block->SetEffects(FVerseCodeModelEffectSet({ E::Predicts }));
	TestTrue(TEXT("A class with a block clause refuses <predicts>, with a reason"),
		!BlockPredicts.bOk && (BlockPredicts.Reason.ToString().Contains(TEXT("takes no block clause")) || BlockPredicts.Reason.ToString().Contains(TEXT("only allowed on a struct"))));
	TestTrue(TEXT("A class takes a block clause while it does not state <predicts>"), Orphan->CanAddBlockClause().bOk);
	if (Orphan->SetEffects(FVerseCodeModelEffectSet({ E::Predicts })).bOk)
	{
		const FVerseCodeModelResult PredictsBlock = Orphan->CanAddBlockClause();
		TestTrue(TEXT("A <predicts> class refuses a block clause, and the reason says why"), !PredictsBlock.bOk && PredictsBlock.Reason.ToString().Contains(TEXT("takes no block clause")));
		TestTrue(TEXT("<predicts> is taken off again"), Orphan->SetEffects(FVerseCodeModelEffectSet()).bOk && Orphan->CanAddBlockClause().bOk);
	}
	else
	{
		AddInfo(TEXT("The test scope may not state <predicts> on a class, so a <predicts> class refusing a block clause was not checked."));
	}

	// What the model let through is what the compiler takes.
	FString Regenerated;
	if (!Scope.RegenerateSource(*this, TEXT("cer_unique"), Regenerated))
	{
		return false;
	}
	const FString Stripped = StripWhitespace(Regenerated);
	TestTrue(TEXT("The file states the effects taken"),
		(Stripped.Contains(TEXT("cer_unique<public>:=class<unique><allocates>:")) || Stripped.Contains(TEXT("cer_unique<public>:=class<allocates><unique>:")))
		&& Stripped.Contains(TEXT("cer_var<public>:=class<allocates>:"))
		&& Stripped.Contains(TEXT("cer_child<public>:=class<transacts>(cer_base):")));
	TestTrue(TEXT("The regenerated file compiles"), Scope.RecompileWithTexts(Regenerated));
	return !HasAnyErrors();
}

#endif // WITH_AUTOMATION_TESTS
