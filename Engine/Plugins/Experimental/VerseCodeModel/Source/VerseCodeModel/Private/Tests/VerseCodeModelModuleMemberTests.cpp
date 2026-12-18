// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Api/VerseCodeModelDebug.h"
#include "Api/VerseCodeModelSource.h"
#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "Containers/VersePath.h"
#include "Nodes/VerseCodeModelClass.h"
#include "Nodes/VerseCodeModelField.h"
#include "Nodes/VerseCodeModelFunction.h"
#include "Nodes/VerseCodeModelValue.h"
#include "Nodes/VerseCodeModelVerseModule.h"
#include "Templates/SharedPointer.h"
#include "Types/VerseCodeModelPath.h"
#include "VerseCodeModel.h"
#include "VerseCodeModelTestScope.h"

namespace VerseCodeModelModuleMemberTestsPrivate
{
using FTestScope = UE::VerseCodeModel::Tests::FVerseCodeModelTestScope;

/** The names of a scope's own members, in the order it lists them. */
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
	return Names;
}
}

// -----------------------------------------------------------------------------------------------------
// A module's own constants and functions are read as a class's members are, when the module is found, without extracting its
// classes; an enumeration, a class and a submodule are not members. They are found by path and by a walk.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelModuleMemberReadTest, "System.VerseCodeModel.ModuleMember.Read", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelModuleMemberReadTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelModuleMemberTestsPrivate;

	const FTestScope Scope(TEXT(R"(
		mmr_module<public> := module:
		    mmr_limit<public>:int = 5
		    mmr_label<internal>:string = "five"
		    mmr_scaled<public>(X:int):int = X * mmr_limit
		    mmr_kind<public> := enum:
		        First
		        Second
		    mmr_class<public> := class:
		        Count<public>:int = 1
		    mmr_inner<public> := module:
		        mmr_flag<public>:logic = true
	)"));
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
	const UE::Core::FVersePath ModulePath = FTestScope::MakeTestVersePath(TEXT("mmr_module"));
	const UE::Core::FVersePath LimitPath = FTestScope::MakeTestVersePath(TEXT("mmr_module/mmr_limit"));
	const UE::Core::FVersePath ScaledPath = FTestScope::MakeTestVersePath(TEXT("mmr_module/mmr_scaled"));

	const FVerseCodeModelMemoryReport BeforeRead = CodeModel.Debug().GetMemoryReport();
	const TSharedPtr<FVerseCodeModelVerseModule> Module = CodeModel.FindModule(ModulePath).Pin();
	if (!TestNotNull(TEXT("The module"), Module.Get()))
	{
		return false;
	}

	const FVerseCodeModelMemoryReport AfterRead = CodeModel.Debug().GetMemoryReport();
	TestTrue(TEXT("The module's own members, the source's data then its function"), GetMemberNames(*Module) == TArray<FString>({ TEXT("mmr_limit"), TEXT("mmr_label"), TEXT("mmr_scaled") }));
	TestEqual(TEXT("The two fields are read when the module is found"), AfterRead.InstanceFieldNum - BeforeRead.InstanceFieldNum, 2);
	TestEqual(TEXT("Reading them extracted no class"), AfterRead.ExtractedSinceModelChangeNum, BeforeRead.ExtractedSinceModelChangeNum);

	const TSharedPtr<FVerseCodeModelField> Limit = Module->GetMutableField(TEXT("mmr_limit")).Pin();
	const TSharedPtr<const FVerseCodeModelIntValue> LimitValue = Limit.IsValid() ? CastNode<FVerseCodeModelIntValue>(Limit->GetValue().Pin()) : nullptr;
	if (TestNotNull(TEXT("mmr_limit holds an int"), LimitValue.Get()))
	{
		TestEqual(TEXT("As the source says"), LimitValue->GetValue(), static_cast<int64>(5));
		TestEqual(TEXT("Its path"), Limit->GetVersePath(), LimitPath);
		TestEqual(TEXT("Its source path is the same"), Limit->GetSourceVersePath(), LimitPath);
		TestEqual(TEXT("A constant"), Limit->GetStorage(), EVerseCodeModelFieldStorage::Value);
		TestEqual(TEXT("Public, as stated"), Limit->GetAccess().GetLevel(), EVerseCodeModelAccess::Public);
		TestTrue(TEXT("Declared"), Limit->GetOrigin() == EVerseCodeModelMemberOrigin::Declared);
		TestTrue(TEXT("Its scope is the module"), Limit->GetOwningScope() == Module.Get());
		TestNull(TEXT("It has no class"), Limit->GetOwningClass());
		TestTrue(TEXT("Its model is the module's"), Limit->GetCodeModel() == &CodeModel);
		TestFalse(TEXT("Nothing is edited"), Limit->IsModified());
		TestFalse(TEXT("It knows its file"), Limit->GetCodeModel()->Source().GetSourceFilePath(Limit->GetVersePath()).IsEmpty());
	}

	const TSharedPtr<const FVerseCodeModelField> Label = Module->GetField(TEXT("mmr_label")).Pin();
	TestTrue(TEXT("mmr_label is internal"), Label.IsValid() && Label->GetAccess().GetLevel() == EVerseCodeModelAccess::Internal);
	const TSharedPtr<const FVerseCodeModelStringValue> LabelValue = Label.IsValid() ? CastNode<FVerseCodeModelStringValue>(Label->GetValue().Pin()) : nullptr;
	TestTrue(TEXT("And holds its string"), LabelValue.IsValid() && LabelValue->GetValue() == TEXT("five"));

	const TSharedPtr<const FVerseCodeModelFunction> Scaled = Module->GetFunction(TEXT("mmr_scaled")).Pin();
	if (TestNotNull(TEXT("mmr_scaled"), Scaled.Get()))
	{
		TestEqual(TEXT("Its parameters"), Scaled->GetParametersText(), FString(TEXT("(X:int)")));
		TestEqual(TEXT("Its return type"), Scaled->GetReturnTypeText(), FString(TEXT("int")));
		TestTrue(TEXT("Its body"), Scaled->GetBodyText().Contains(TEXT("mmr_limit")));
		TestTrue(TEXT("Its parameter's type is read in the module"), Scaled->GetParameters().Num() == 1 && Scaled->GetParameters()[0].Type == FVerseCodeModelType::Int());
		TestTrue(TEXT("Its body tree is read"), Scaled->GetBody().IsValid());
		TestTrue(TEXT("Its scope is the module"), Scaled->GetOwningScope() == Module.Get());
		TestEqual(TEXT("In the same file as the constant"), Scaled->GetCodeModel()->Source().GetSourceFilePath(Scaled->GetVersePath()), Limit.IsValid() ? Limit->GetCodeModel()->Source().GetSourceFilePath(Limit->GetVersePath()) : FString());
	}

	// Found by path, as a class's members are.
	TestTrue(TEXT("FindField"), CodeModel.FindField(LimitPath).Pin() == Limit);
	TestTrue(TEXT("FindFunction"), CodeModel.FindFunction(ScaledPath).Pin() == Scaled);
	TestTrue(TEXT("FindDefinition of a constant"), CodeModel.FindDefinition(LimitPath).Pin().Get() == Limit.Get());
	TestTrue(TEXT("FindDefinition of a function"), CodeModel.FindDefinition(ScaledPath).Pin().Get() == Scaled.Get());
	TestNull(TEXT("An enumeration is no member"), CodeModel.FindField(FTestScope::MakeTestVersePath(TEXT("mmr_module/mmr_kind"))).Pin().Get());

	// A member's path roots at its module, and leads back to it.
	if (Limit.IsValid())
	{
		const TOptional<FVerseCodeModelNodePath> NodePath = Limit->GetNodePath();
		if (TestTrue(TEXT("A member has a node path"), NodePath.IsSet()))
		{
			TestEqual(TEXT("Rooted at the module"), NodePath->RootVersePath, ModulePath);
			TestEqual(TEXT("One step, its name"), NodePath->ToString(), FString(TEXT("mmr_limit")));
			TestTrue(TEXT("Which leads back to it"), Module->FindDescendant(*NodePath) == Limit.Get());
		}
	}

	// The inline submodule has members of its own, which are not the outer module's.
	const TSharedPtr<FVerseCodeModelVerseModule> Inner = CodeModel.FindModule(FTestScope::MakeTestVersePath(TEXT("mmr_module/mmr_inner"))).Pin();
	TestTrue(TEXT("The submodule's own member"), Inner.IsValid() && GetMemberNames(*Inner) == TArray<FString>({ TEXT("mmr_flag") }));

	// A walk reaches the submodules, then the classes, then the members.
	TArray<FString> Visited;
	Module->Visit([&Visited, &Module](const FVerseCodeModelNode& Node)
	{
		if (&Node == Module.Get())
		{
			return EVerseCodeModelVisit::Continue;
		}
		if (const FVerseCodeModelScope* Child = CastNode<FVerseCodeModelScope>(&Node))
		{
			Visited.Add(GetVersePathLeaf(Child->GetVersePath()));
		}
		else if (const FVerseCodeModelMember* Member = CastNode<FVerseCodeModelMember>(&Node))
		{
			Visited.Add(Member->GetName().ToString());
		}
		return EVerseCodeModelVisit::SkipChildren;
	});
	TestTrue(TEXT("Submodule, class, then members"), Visited == TArray<FString>({ TEXT("mmr_inner"), TEXT("mmr_class"), TEXT("mmr_limit"), TEXT("mmr_label"), TEXT("mmr_scaled") }));

	// Exported as a class's member is, for copy and paste.
	if (Limit.IsValid())
	{
		TestTrue(TEXT("The constant's declaration"), Limit->ExportVerseText().Get(FString()).Contains(TEXT("mmr_limit<public>:int = 5")));
	}
	if (Scaled.IsValid())
	{
		TestTrue(TEXT("The function's declaration"), Scaled->ExportVerseText().Get(FString()).Contains(TEXT("mmr_scaled<public>(X:int):int")));
	}

	// A build reads the members again into the same nodes, the module being held.
	if (TestTrue(TEXT("Rebuilt"), Scope.Recompile()))
	{
		TestTrue(TEXT("The same module node"), CodeModel.FindModule(ModulePath).Pin() == Module);
		TestTrue(TEXT("The same field node"), Module->GetMutableField(TEXT("mmr_limit")).Pin() == Limit);
		TestTrue(TEXT("Still the module's"), Limit.IsValid() && Limit->GetOwningScope() == Module.Get());
		TestFalse(TEXT("Nothing left modified"), Module->IsModified());
	}

	return true;
}

// -----------------------------------------------------------------------------------------------------
// A module spread over two files holds the members of both, each knowing the file that declares it.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelModuleMemberFilesTest, "System.VerseCodeModel.ModuleMember.Files", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelModuleMemberFilesTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelModuleMemberTestsPrivate;

	const FTestScope Scope(
		TEXT("mmf_one<public>:int = 1\n"),
		{ TEXT("mmf_two<public>:int = 2\nmmf_three<public>():int = 3\n") });
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const FVerseCodeModel& CodeModel = Scope.GetCodeModel();
	const UE::Core::FVersePath PackagePath = GetVersePathParent(FTestScope::MakeTestVersePath(TEXT("mmf_one")));
	const TSharedPtr<FVerseCodeModelVerseModule> Package = CodeModel.FindModule(PackagePath).Pin();
	if (!TestNotNull(TEXT("The package"), Package.Get()))
	{
		return false;
	}

	const TArray<FString> Names = GetMemberNames(*Package);
	TestTrue(TEXT("The members of both files"), Names.Num() == 3 && Names.Contains(TEXT("mmf_one")) && Names.Contains(TEXT("mmf_two")) && Names.Contains(TEXT("mmf_three")));

	const TSharedPtr<const FVerseCodeModelField> One = Package->GetField(TEXT("mmf_one")).Pin();
	const TSharedPtr<const FVerseCodeModelField> Two = Package->GetField(TEXT("mmf_two")).Pin();
	const TSharedPtr<const FVerseCodeModelFunction> Three = Package->GetFunction(TEXT("mmf_three")).Pin();
	if (TestTrue(TEXT("All three found"), One.IsValid() && Two.IsValid() && Three.IsValid()))
	{
		TestFalse(TEXT("The first knows its file"), One->GetCodeModel()->Source().GetSourceFilePath(One->GetVersePath()).IsEmpty());
		TestNotEqual(TEXT("Which is not the second's"), One->GetCodeModel()->Source().GetSourceFilePath(One->GetVersePath()), Two->GetCodeModel()->Source().GetSourceFilePath(Two->GetVersePath()));
		TestEqual(TEXT("The second file holds the function too"), Three->GetCodeModel()->Source().GetSourceFilePath(Three->GetVersePath()), Two->GetCodeModel()->Source().GetSourceFilePath(Two->GetVersePath()));
	}

	return true;
}

// -----------------------------------------------------------------------------------------------------
// A module-scoped var, which the compiler only takes as a weak_map keyed by session or player, is read with its storage.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelModuleMemberVarTest, "System.VerseCodeModel.ModuleMember.Var", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelModuleMemberVarTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelModuleMemberTestsPrivate;

	const FTestScope Scope = FTestScope::MakeWithNativePaths(TEXT(R"(
		using { /Verse.org/Simulation }
		mmv_module<public> := module:
		    var mmv_scores<public>:weak_map(session, int) = map{}
	)"), { TEXT("/Verse.org/Simulation") });
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const FVerseCodeModel& CodeModel = Scope.GetCodeModel();
	const TSharedPtr<FVerseCodeModelField> Scores = CodeModel.FindField(FTestScope::MakeTestVersePath(TEXT("mmv_module/mmv_scores"))).Pin();
	if (TestNotNull(TEXT("The var is a member of its module"), Scores.Get()))
	{
		TestEqual(TEXT("A var"), Scores->GetStorage(), EVerseCodeModelFieldStorage::Var);
		TestTrue(TEXT("Holding a value"), Scores->GetValue().IsValid());
		AddInfo(FString::Printf(TEXT("A module var of weak_map(session, int) reads as type '%s', a %s value."), *Scores->GetType().ToDisplayText(), LexToString(Scores->GetValue().Pin()->GetNodeKind())));
	}

	return true;
}

#endif // WITH_AUTOMATION_TESTS
