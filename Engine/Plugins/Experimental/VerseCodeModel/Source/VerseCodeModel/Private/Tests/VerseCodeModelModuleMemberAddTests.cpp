// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Api/VerseCodeModelQuery.h"
#include "Api/VerseCodeModelSource.h"
#include "Containers/Array.h"
#include "Containers/Map.h"
#include "Containers/UnrealString.h"
#include "Containers/VersePath.h"
#include "Misc/Paths.h"
#include "Nodes/VerseCodeModelField.h"
#include "Nodes/VerseCodeModelFunction.h"
#include "Nodes/VerseCodeModelValue.h"
#include "Nodes/VerseCodeModelVerseModule.h"
#include "Templates/SharedPointer.h"
#include "Types/VerseCodeModelPath.h"
#include "Types/VerseCodeModelType.h"
#include "VerseCodeModel.h"
#include "VerseCodeModelTestScope.h"

namespace VerseCodeModelModuleMemberAddTestsPrivate
{
using FTestScope = UE::VerseCodeModel::Tests::FVerseCodeModelTestScope;

TArray<FString> GetMemberNames(const FVerseCodeModelScope& Scope)
{
	TArray<FString> Names;
	for (const TSharedRef<const FVerseCodeModelField>& Field : Scope.GetFields())
	{
		Names.Add(Field->GetName().ToString());
	}
	for (const TSharedRef<const FVerseCodeModelFunction>& Function : Scope.GetFunctions())
	{
		Names.Add(Function->GetName().ToString());
	}
	Names.Sort();
	return Names;
}
}

// -----------------------------------------------------------------------------------------------------
// Members added to and taken out of an inline module: an added constant and an imported function go to the module's
// own file, in the folder of its name beside the file that declares it; the members taken out leave the declaring
// file. The two files compile and read back as one module.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelModuleMemberAddRemoveTest, "System.VerseCodeModel.ModuleMember.AddRemove", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelModuleMemberAddRemoveTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelModuleMemberAddTestsPrivate;
	using UE::VerseCodeModel::Tests::StripWhitespace;

	const FTestScope Scope(TEXT(R"(
		mmar_module<public> := module:
		    mmar_keep<public>:int = 1
		    mmar_drop<public>:int = 2
		    mmar_gone<public>():int = 3
		    mmar_holder<public> := class:
		        Count<public>:int = 1
	)"));
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
	const UE::Core::FVersePath ModulePath = FTestScope::MakeTestVersePath(TEXT("mmar_module"));
	const TSharedPtr<FVerseCodeModelVerseModule> Module = CodeModel.FindModule(ModulePath).Pin();
	const TSharedPtr<const FVerseCodeModelField> Keep = Module.IsValid() ? Module->GetField(TEXT("mmar_keep")).Pin() : nullptr;
	if (!TestNotNull(TEXT("mmar_keep"), Keep.Get()))
	{
		return false;
	}
	TestFalse(TEXT("A module's member cannot be final"), Keep->CanAddSpecifier(EVerseCodeModelMemberSpecifier::Final).bOk);

	// Added, and refused where the compiler would refuse.
	const TSharedPtr<FVerseCodeModelField> Added = Module->AddField(TEXT("mmar_added"), FVerseCodeModelValue::Make<FVerseCodeModelIntValue>(4)).Node.Pin();
	if (!TestNotNull(TEXT("A constant is added"), Added.Get()))
	{
		return false;
	}
	TestEqual(TEXT("A constant"), Added->GetStorage(), EVerseCodeModelFieldStorage::Value);
	const FString DeclaringFilePath = CodeModel.Source().GetSourceFilePath(Keep->GetVersePath());
	const FString OwnFilePath = CodeModel.Source().GetSourceFilePath(Added->GetVersePath());
	AddInfo(FString::Printf(TEXT("Declaring file '%s', the module's own file '%s'"), *DeclaringFilePath, *OwnFilePath));
	TestTrue(TEXT("In the module's own file, in the folder of its name"), OwnFilePath.EndsWith(TEXT("/mmar_module/mmar_module.verse")));
	TestFalse(TEXT("Which is not the file that declares the module"), FPaths::IsSamePath(OwnFilePath, DeclaringFilePath));
	TestFalse(TEXT("A name the module declares is refused"), Module->AddField(TEXT("mmar_keep"), FVerseCodeModelValue::Make<FVerseCodeModelIntValue>(5)).IsValid());
	TestTrue(TEXT("A var is not imported into a module"), !Module->ImportFieldVerseText(TEXT("var mmar_counter<public>:int = 0")).IsValid());
	TestTrue(TEXT("Nor an override"), !Module->ImportFieldVerseText(TEXT("mmar_keep<override>:int = 0")).IsValid());

	const TSharedPtr<FVerseCodeModelFunction> Imported = Module->ImportFunctionVerseText(TEXT("mmar_next<public>(X:int):int = X + mmar_keep")).Pin();
	if (TestNotNull(TEXT("A function is imported"), Imported.Get()))
	{
		TestTrue(TEXT("Into the module"), Imported->GetOwningScope() == Module.Get());
		TestTrue(TEXT("And its own file"), FPaths::IsSamePath(CodeModel.Source().GetSourceFilePath(Imported->GetVersePath()), OwnFilePath));
	}

	// Taken out.
	TestTrue(TEXT("A constant is removed"), Module->RemoveField(TEXT("mmar_drop")).bOk);
	TestTrue(TEXT("A function is removed"), Module->RemoveFunction(TEXT("mmar_gone")).bOk);

	// The model's view follows before any build.
	TestEqual(TEXT("The added constant is data"), CodeModel.Query().GetVersePathKind(FTestScope::MakeTestVersePath(TEXT("mmar_module/mmar_added"))), EVersePathKind::Data);
	TestEqual(TEXT("A removed one is nothing"), CodeModel.Query().GetVersePathKind(FTestScope::MakeTestVersePath(TEXT("mmar_module/mmar_drop"))), EVersePathKind::Unknown);
	TArray<UE::Core::FVersePath> Constants;
	CodeModel.Query().GatherConstantCandidates(FVerseCodeModelType::Int(), FTestScope::MakeTestVersePath(TEXT("mmar_module/mmar_holder")), Constants);
	TestTrue(TEXT("The added constant is a candidate"), Constants.Contains(FTestScope::MakeTestVersePath(TEXT("mmar_module/mmar_added"))));
	TestFalse(TEXT("The removed one is not"), Constants.Contains(FTestScope::MakeTestVersePath(TEXT("mmar_module/mmar_drop"))));
	TestTrue(TEXT("The module is modified"), Module->IsModified());

	TMap<FString, FString> Texts;
	if (!TestTrue(TEXT("The module's files regenerate"), CodeModel.Source().RegenerateModuleSourceTexts(ModulePath, Texts)) || !TestEqual(TEXT("The declaring file and the module's own"), Texts.Num(), 2))
	{
		return false;
	}

	FString DeclaringText;
	TMap<FString, FString> OwnFileTexts;
	for (const TPair<FString, FString>& Pair : Texts)
	{
		AddInfo(FString::Printf(TEXT("'%s' as a save writes it:\n%s"), *Pair.Key, *Pair.Value));
		if (FPaths::IsSamePath(Pair.Key, DeclaringFilePath))
		{
			DeclaringText = Pair.Value;
		}
		else
		{
			OwnFileTexts.Add(Pair.Key, Pair.Value);
		}
	}
	if (!TestEqual(TEXT("One file beside the declaring one"), OwnFileTexts.Num(), 1) || !TestTrue(TEXT("Which is the module's own"), FPaths::IsSamePath(OwnFileTexts.CreateConstIterator().Key(), OwnFilePath)))
	{
		return false;
	}

	const FString StrippedDeclaring = StripWhitespace(DeclaringText);
	TestTrue(TEXT("The kept constant stays"), StrippedDeclaring.Contains(TEXT("mmar_keep<public>:int=1")));
	TestFalse(TEXT("The removed constant is gone"), StrippedDeclaring.Contains(TEXT("mmar_drop")));
	TestFalse(TEXT("The removed function is gone"), StrippedDeclaring.Contains(TEXT("mmar_gone")));
	TestTrue(TEXT("The class is kept"), StrippedDeclaring.Contains(TEXT("mmar_holder<public>:=class:Count<public>:int=1")));
	TestFalse(TEXT("The added constant is not in the declaration"), StrippedDeclaring.Contains(TEXT("mmar_added")));
	TestFalse(TEXT("Nor the imported function"), StrippedDeclaring.Contains(TEXT("mmar_next")));

	const FString StrippedOwn = StripWhitespace(OwnFileTexts.CreateConstIterator().Value());
	TestTrue(TEXT("The added constant is written"), StrippedOwn.Contains(TEXT("mmar_added<public>:int=4")));
	TestTrue(TEXT("The imported function is written"), StrippedOwn.Contains(TEXT("mmar_next<public>(X:int):int=X+mmar_keep")));
	TestFalse(TEXT("With no module spelled around them"), StrippedOwn.Contains(TEXT(":=module")));

	if (!TestTrue(TEXT("The regenerated files compile"), Scope.RecompileWithFiles(DeclaringText, OwnFileTexts)))
	{
		return false;
	}

	const TArray<FString> MemberNames = GetMemberNames(*Module);
	AddInfo(FString::Printf(TEXT("Members after the build: %s"), *FString::Join(MemberNames, TEXT(", "))));
	TestTrue(TEXT("The members as the two files now have them"), MemberNames == TArray<FString>({ TEXT("mmar_added"), TEXT("mmar_keep"), TEXT("mmar_next") }));
	TestTrue(TEXT("The added node is the one the build read"), Module->GetMutableField(TEXT("mmar_added")).Pin() == Added);
	TestFalse(TEXT("Nothing is left to write"), Module->IsModified());
	return true;
}

#endif // WITH_AUTOMATION_TESTS
