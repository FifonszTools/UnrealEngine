// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "Misc/FileHelper.h"
#include "Types/VerseCodeModelAccess.h"
#include "Types/VerseCodeModelPath.h"
#include "VerseCodeModelTools.h"
#include "VerseCodeModelToolsetEditorTestFile.h"
#include "VerseCodeModelToolsetTestUtilities.h"
#include "VerseCodeModelToolsetTypes.h"

namespace UE::VerseCodeModel::Toolset::ModuleTests
{

using namespace UE::VerseCodeModel::Toolset::TestUtilities;

/** Inline modules, one inside the other, with classes at each level. */
const TCHAR* ModuleSnippet = TEXT(R"(
	vm_outer<public> := module:
	    vm_inner<public> := module:
	        vm_deep<public> := class {}

	    vm_base<public> := class {}

	    vm_derived<public> := class(vm_base) {}

	    vm_other<public> := class {}
)");

} // namespace UE::VerseCodeModel::Toolset::ModuleTests

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelToolsetModulesTest, "System.VerseCodeModelToolset.Modules", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelToolsetModulesTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Toolset::ModuleTests;

	IgnoreCapturedScriptErrors(*this);

	// A module with source in the project: one the editor's own program builds from a file on disk, read before a scope
	// points the tools at a model of its own.
	{
		const UE::VerseCodeModel::Toolset::Tests::FToolsetEditorTestFile Host(TEXT("vcm_toolset_module_host"), TEXT("vcm_toolset_module_host<public> := class {}\n"));
		if (!Host.ReportCompiled(*this))
		{
			return false;
		}

		FVerseCodeModelModuleInfo HostModule;
		TestEqual(TEXT("The host's module reads"), CaptureRaisedErrors([&HostModule, &Host]() { HostModule = UVerseCodeModelTools::GetModuleInfo(Host.GetModulePath().ToString()); }), FString());
		TestTrue(TEXT("A module the project's files declare into is editable"), HostModule.bIsEditable);
		TestTrue(TEXT("And lists the file's class"), HostModule.Classes.Contains(MakeChildVersePath(Host.GetModulePath(), TEXT("vcm_toolset_module_host")).ToString()));
	}
	const FToolsetTestScope Scope(ModuleSnippet, UE::VerseCodeModel::Tests::EVerseCodeModelTestRoot::User, { TEXT("/Verse.org/Verse") });
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const FString Outer = Scope.Path(TEXT("vm_outer"));
	const FString Inner = Scope.Path(TEXT("vm_outer/vm_inner"));
	const FString Base = Scope.Path(TEXT("vm_outer/vm_base"));
	const FString Derived = Scope.Path(TEXT("vm_outer/vm_derived"));
	const FString Other = Scope.Path(TEXT("vm_outer/vm_other"));

	const FString Errors = CaptureRaisedErrors([this, &Scope, &Outer, &Inner, &Base, &Derived, &Other]()
	{
		const FVerseCodeModelModuleInfo OuterInfo = UVerseCodeModelTools::GetModuleInfo(Outer);
		TestEqual(TEXT("The module found by its path"), OuterInfo.VersePath, Outer);
		TestEqual(TEXT("Its submodule"), OuterInfo.Submodules, TArray<FString>({ Inner }));
		TestTrue(TEXT("The classes it declares itself"), OuterInfo.Classes.Num() == 3 && OuterInfo.Classes.Contains(Base) && OuterInfo.Classes.Contains(Derived) && OuterInfo.Classes.Contains(Other));
		TestFalse(TEXT("A local compile's snippet lives in memory, so its module is not editable"), OuterInfo.bIsEditable);
		TestFalse(TEXT("A module carries no edit of its own"), OuterInfo.bIsModified);

		const FVerseCodeModelModuleInfo InnerInfo = UVerseCodeModelTools::GetModuleInfo(Inner);
		TestEqual(TEXT("A submodule's own class, not its parent's"), InnerInfo.Classes, TArray<FString>({ Scope.Path(TEXT("vm_outer/vm_inner/vm_deep")) }));
		TestTrue(TEXT("And no submodule"), InnerInfo.Submodules.IsEmpty());

		const FVerseCodeModelModuleInfo Native = UVerseCodeModelTools::GetModuleInfo(TEXT("/Verse.org/Verse"));
		TestFalse(TEXT("A module a dependency declares is not editable"), Native.bIsEditable);

		const TArray<FString> FromBase = UVerseCodeModelTools::GetModuleClassesDerivedFrom(Outer, Base);
		TestTrue(TEXT("The class itself and the one deriving from it"), FromBase.Num() == 2 && FromBase.Contains(Base) && FromBase.Contains(Derived));
		UVerseCodeModelTools::AddSupertype(Other, Base);
		TestTrue(TEXT("A supertype added this session is followed"), UVerseCodeModelTools::GetModuleClassesDerivedFrom(Outer, Base).Contains(Other));
		TestTrue(TEXT("A submodule's classes are not the module's"), UVerseCodeModelTools::GetModuleClassesDerivedFrom(Outer, Scope.Path(TEXT("vm_outer/vm_inner/vm_deep"))).IsEmpty());
	});
	TestEqual(TEXT("Nothing was raised"), Errors, FString());

	const FString Missing = CaptureRaisedErrors([&Scope, &Base]()
	{
		UVerseCodeModelTools::GetModuleInfo(Scope.Path(TEXT("vm_nowhere")));
		UVerseCodeModelTools::GetModuleClassesDerivedFrom(Base, Base);
	});
	TestTrue(TEXT("A path that names no module raises, a class's included"), Missing.Contains(TEXT("vm_nowhere")) && Missing.Contains(TEXT("No module at Verse path '") + Base));
	return true;
}

namespace UE::VerseCodeModel::Toolset::ModuleTests
{

/** A module's own constant and function beside a class, which reading the members does not need. */
const TCHAR* ModuleMemberSnippet = TEXT(R"(
	vmm_module<public> := module:
	    vmm_limit<public>:int = 5
	    vmm_twice<public>(X:int):int = X + X
	    vmm_class<public> := class:
	        Count<public>:int = 1
)");

} // namespace UE::VerseCodeModel::Toolset::ModuleTests

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelToolsetModuleMembersTest, "System.VerseCodeModelToolset.ModuleMembers", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelToolsetModuleMembersTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Toolset::ModuleTests;

	IgnoreCapturedScriptErrors(*this);

	const FToolsetTestScope Scope(ModuleMemberSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const FString Module = Scope.Path(TEXT("vmm_module"));
	const FString Limit = Scope.Path(TEXT("vmm_module/vmm_limit"));
	const FString Twice = Scope.Path(TEXT("vmm_module/vmm_twice"));

	const FString Errors = CaptureRaisedErrors([this, &Module, &Limit, &Twice]()
	{
		const FVerseCodeModelModuleInfo Info = UVerseCodeModelTools::GetModuleInfo(Module);
		TestEqual(TEXT("The module's own data member"), Info.Fields, TArray<FString>({ Limit }));
		TestEqual(TEXT("And its own function"), Info.Functions, TArray<FString>({ Twice }));
		TestFalse(TEXT("Nothing is edited"), Info.bIsModified);

		const TArray<FVerseCodeModelFieldInfo> Fields = UVerseCodeModelTools::GetFields(Module);
		if (TestEqual(TEXT("GetFields takes a module's path"), Fields.Num(), 1))
		{
			TestEqual(TEXT("Its name"), Fields[0].Name, FString(TEXT("vmm_limit")));
			TestEqual(TEXT("Its value"), Fields[0].ValueText, FString(TEXT("5")));
			TestFalse(TEXT("Nothing a module has is inherited"), Fields[0].bIsInherited);
		}

		TestEqual(TEXT("GetFieldInfo finds it by its own path"), UVerseCodeModelTools::GetFieldInfo(Limit).DeclaredTypeText, FString(TEXT("int")));
		TestTrue(TEXT("GetFieldText spells its declaration"), UVerseCodeModelTools::GetFieldText(Module, TEXT("vmm_limit")).Contains(TEXT("vmm_limit<public>:int = 5")));

		const TArray<FVerseCodeModelFunctionInfo> Functions = UVerseCodeModelTools::GetFunctions(Module);
		if (TestEqual(TEXT("GetFunctions takes a module's path"), Functions.Num(), 1))
		{
			TestEqual(TEXT("Its parameters"), Functions[0].ParametersText, FString(TEXT("(X:int)")));
		}

		TestEqual(TEXT("GetFunctionInfo finds it by its own path"), UVerseCodeModelTools::GetFunctionInfo(Twice).ReturnTypeText, FString(TEXT("int")));
		TestTrue(TEXT("GetFunctionText spells it"), UVerseCodeModelTools::GetFunctionText(Module, TEXT("vmm_twice")).Contains(TEXT("vmm_twice")));

		const FVerseCodeModelMemberNameInfo Name = UVerseCodeModelTools::GetMemberNameInfo(Module, TEXT("vmm_limit"));
		TestTrue(TEXT("The module declares the name"), Name.bIsDeclaredOwn && Name.bIsDeclared && !Name.bIsAmbiguous);
	});
	TestEqual(TEXT("Nothing was raised"), Errors, FString());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelToolsetModuleMemberEditsTest, "System.VerseCodeModelToolset.ModuleMemberEdits", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelToolsetModuleMemberEditsTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Toolset::ModuleTests;

	IgnoreCapturedScriptErrors(*this);

	// The edits on a local model, then a save of the editor's own program, which a file on disk declares.
	{
		const FToolsetTestScope Scope(ModuleMemberSnippet);
		if (!Scope.ReportCompiled(*this))
		{
			return false;
		}

		const FString Module = Scope.Path(TEXT("vmm_module"));
		const FString Errors = CaptureRaisedErrors([this, &Module]()
		{
			TestTrue(TEXT("internal is allowed"), UVerseCodeModelTools::CanSetFieldAccess(Module, TEXT("vmm_limit"), EVerseCodeModelAccess::Internal).bAllowed);
			TestFalse(TEXT("private is not, on a definition of a module"), UVerseCodeModelTools::CanSetFieldAccess(Module, TEXT("vmm_limit"), EVerseCodeModelAccess::Private).bAllowed);
			TestFalse(TEXT("A module's constant is not made a var"), UVerseCodeModelTools::CanSetFieldStorage(Module, TEXT("vmm_limit"), EVerseCodeModelFieldStorage::Var).bAllowed);
			TestFalse(TEXT("Nor is a module's function private"), UVerseCodeModelTools::CanSetFunctionAccess(Module, TEXT("vmm_twice"), EVerseCodeModelAccess::Private).bAllowed);

			UVerseCodeModelTools::SetValue(Module, TEXT("vmm_limit"), TEXT("7"));
			UVerseCodeModelTools::SetFieldAccess(Module, TEXT("vmm_limit"), EVerseCodeModelAccess::Internal);
			UVerseCodeModelTools::RenameField(Module, TEXT("vmm_limit"), TEXT("vmm_cap"));
			UVerseCodeModelTools::SetFunctionBody(Module, TEXT("vmm_twice"), TEXT("X * 3"));

			TestTrue(TEXT("The module reports its edits"), UVerseCodeModelTools::GetModuleInfo(Module).bIsModified);
			TestEqual(TEXT("The value under its new name"), UVerseCodeModelTools::GetValueText(Module, TEXT("vmm_cap")), FString(TEXT("7")));
			TestEqual(TEXT("At its new level"), UVerseCodeModelTools::GetFieldInfo(Module + TEXT("/vmm_cap")).Access, EVerseCodeModelAccess::Internal);
			TestTrue(TEXT("The new body"), UVerseCodeModelTools::GetFunctionInfo(Module + TEXT("/vmm_twice")).BodyText.Contains(TEXT("X * 3")));
			TestEqual(TEXT("A save of the module writes the module"), UVerseCodeModelTools::GetSavedWith(Module), TArray<FString>({ Module }));
		});
		TestEqual(TEXT("Nothing was raised"), Errors, FString());
	}

	const UE::VerseCodeModel::Toolset::Tests::FToolsetEditorTestFile File(TEXT("vcm_toolset_module_save"), TEXT("vcm_toolset_module_save_limit<public>:int = 3\n\nvcm_toolset_module_save<public> := class {}\n"));
	if (!File.ReportCompiled(*this))
	{
		return false;
	}

	const FString Module = File.GetModulePath().ToString();
	const FString Errors = CaptureRaisedErrors([&Module]()
	{
		UVerseCodeModelTools::SetValue(Module, TEXT("vcm_toolset_module_save_limit"), TEXT("4"));
		UVerseCodeModelTools::Save(Module);
	});
	TestEqual(TEXT("The module's edit saves"), Errors, FString());

	FString Written;
	if (TestTrue(TEXT("The file reads"), FFileHelper::LoadFileToString(Written, *File.GetFilePath())))
	{
		TestTrue(TEXT("The new value is on disk"), Written.Contains(TEXT("vcm_toolset_module_save_limit<public>:int = 4")));
	}

	UVerseCodeModelTools::DiscardEdits();
	return true;
}
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelToolsetModuleMemberAddRemoveTest, "System.VerseCodeModelToolset.ModuleMemberAddRemove", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelToolsetModuleMemberAddRemoveTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Toolset::ModuleTests;

	IgnoreCapturedScriptErrors(*this);

	const FToolsetTestScope Scope(ModuleMemberSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const FString Module = Scope.Path(TEXT("vmm_module"));
	const FString Errors = CaptureRaisedErrors([this, &Module, &Scope]()
	{
		TestTrue(TEXT("A member declaration imports into a module"), UVerseCodeModelTools::CanImportMemberText(Module, TEXT("vmm_extra<public>:int = 9")));

		TestEqual(TEXT("AddFields adds a constant"), UVerseCodeModelTools::AddFields(Module, TEXT("vmm_extra<public>:int = 9")), TArray<FString>({ TEXT("vmm_extra") }));
		TestEqual(TEXT("AddFunction adds a function"), UVerseCodeModelTools::AddFunction(Module, TEXT("vmm_thrice<public>(X:int):int = X * 3")), FString(TEXT("vmm_thrice")));
		UVerseCodeModelTools::RemoveField(Module, TEXT("vmm_limit"));
		UVerseCodeModelTools::RemoveFunction(Module, TEXT("vmm_twice"));

		const FVerseCodeModelModuleInfo Info = UVerseCodeModelTools::GetModuleInfo(Module);
		TestEqual(TEXT("The module's data members as the model has them"), Info.Fields, TArray<FString>({ Scope.Path(TEXT("vmm_module/vmm_extra")) }));
		TestEqual(TEXT("And its functions"), Info.Functions, TArray<FString>({ Scope.Path(TEXT("vmm_module/vmm_thrice")) }));
		TestTrue(TEXT("Modified"), Info.bIsModified);
	});
	TestEqual(TEXT("Nothing was raised"), Errors, FString());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelToolsetModuleAddRemoveTest, "System.VerseCodeModelToolset.ModuleAddRemove", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelToolsetModuleAddRemoveTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Toolset::ModuleTests;

	IgnoreCapturedScriptErrors(*this);

	const FToolsetTestScope Scope(ModuleSnippet, UE::VerseCodeModel::Tests::EVerseCodeModelTestRoot::User, { TEXT("/Verse.org/Verse") });
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const FString Outer = Scope.Path(TEXT("vm_outer"));
	const FString Inner = Scope.Path(TEXT("vm_outer/vm_inner"));
	const FString Added = Scope.Path(TEXT("vm_outer/vm_added"));
	const FString Errors = CaptureRaisedErrors([this, &Scope, &Outer, &Inner, &Added]()
	{
		TestTrue(TEXT("A new module may be added"), UVerseCodeModelTools::CanAddModule(Added).bAllowed);
		UVerseCodeModelTools::AddModule(Added);
		const FVerseCodeModelModuleInfo AddedInfo = UVerseCodeModelTools::GetModuleInfo(Added);
		TestTrue(TEXT("It reads, modified"), AddedInfo.bIsModified);
		TestTrue(TEXT("Its parent lists it"), UVerseCodeModelTools::GetModuleInfo(Outer).Submodules.Contains(Added));

		const FString AddedClass = Scope.Path(TEXT("vm_outer/vm_added/vm_fresh"));
		UVerseCodeModelTools::AddClass(AddedClass);
		TestTrue(TEXT("A class goes into it before any build"), UVerseCodeModelTools::GetModuleInfo(Added).Classes.Contains(AddedClass));

		const FVerseCodeModelCheckResult NotEmpty = UVerseCodeModelTools::CanRemoveModule(Inner);
		TestFalse(TEXT("A module with a class in it is not removed alone"), NotEmpty.bAllowed);
		TestTrue(*FString::Printf(TEXT("The reason names the class: %s"), *NotEmpty.Reason), NotEmpty.Reason.Contains(TEXT("vm_deep")));

		UVerseCodeModelTools::RemoveModuleCascading(Inner);
		TestFalse(TEXT("Cascading takes it out"), UVerseCodeModelTools::GetModuleInfo(Outer).Submodules.Contains(Inner));
		UVerseCodeModelTools::RestoreRemovedModule(Inner);
		TestTrue(TEXT("And it is restored"), UVerseCodeModelTools::GetModuleInfo(Outer).Submodules.Contains(Inner));

		UVerseCodeModelTools::RemoveModuleCascading(Added);
		TestFalse(TEXT("An added module goes at once, with its class"), UVerseCodeModelTools::GetModuleInfo(Outer).Submodules.Contains(Added));
	});
	TestEqual(TEXT("Nothing was raised"), Errors, FString());

	TestFalse(TEXT("A dependency's module takes no module"), UVerseCodeModelTools::CanAddModule(TEXT("/Verse.org/Verse/vm_mine")).bAllowed);
	const FString Refused = CaptureRaisedErrors([&Outer]()
	{
		UVerseCodeModelTools::RemoveModule(Outer);
	});
	TestTrue(TEXT("RemoveModule raises for a module that declares something"), Refused.Contains(TEXT("vm_outer")));

	UVerseCodeModelTools::DiscardEdits();
	return true;
}
#endif // WITH_AUTOMATION_TESTS
