// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "Misc/Paths.h"
#include "Types/VerseCodeModelPath.h"
#include "VerseCodeModelTools.h"
#include "VerseCodeModelToolsetEditorTestFile.h"
#include "VerseCodeModelToolsetTestUtilities.h"
#include "VerseCodeModelToolsetTypes.h"

namespace UE::VerseCodeModel::Toolset::ClassTests
{

using namespace UE::VerseCodeModel::Toolset::TestUtilities;

/**
 * Attribute classes, which only code under an Epic root may declare, and classes to edit: one carrying an attribute with
 * arguments and overriding a member of its base, an interface, and classes to remove and rename.
 */
const TCHAR* ClassSnippet = TEXT(R"(
	@attribscope_class
	vc_marker<public> := class<computes>(attribute) {}

	@attribscope_class
	vc_noted<public> := class<computes>(attribute):
	    Note<public>:string = ""
	    Level<public>:int = 0

	@attribscope_data
	vc_data_only<public> := class<computes>(attribute) {}

	vc_base<public> := class:
	    Size<public>:int = 1

	@vc_noted{Note := "hello"}
	vc_subject<public> := class(vc_base):
	    Size<override>:int = 2

	vc_contract<public> := interface {}

	vc_spare<public> := class {}

	vc_gone<public> := class {}
)");

const FVerseCodeModelAttributeInfo* FindAttribute(const FVerseCodeModelClassInfo& Info, const FString& AttributeClassVersePath)
{
	return Info.AttributeInfos.FindByPredicate([&AttributeClassVersePath](const FVerseCodeModelAttributeInfo& Attribute) { return Attribute.ClassVersePath == AttributeClassVersePath; });
}

/** The class edits that need no attribute, under the user root, whose classes state no effects of their own. */
const TCHAR* ChecksSnippet = TEXT(R"(
	vk_base<public> := class:
	    Size<public>:int = 1

	vk_subject<public> := class(vk_base):
	    Size<override>:int = 2

	vk_contract<public> := interface {}

	vk_spare<public> := class {}

	vk_plain<public> := class {}
)");

} // namespace UE::VerseCodeModel::Toolset::ClassTests

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelToolsetClassAttributesTest, "System.VerseCodeModelToolset.ClassAttributes", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelToolsetClassAttributesTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Toolset::ClassTests;

	IgnoreCapturedScriptErrors(*this);
	const FToolsetTestScope Scope(ClassSnippet, UE::VerseCodeModel::Tests::EVerseCodeModelTestRoot::Epic);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const FString Subject = Scope.Path(TEXT("vc_subject"));
	const FString Base = Scope.Path(TEXT("vc_base"));
	const FString Marker = Scope.Path(TEXT("vc_marker"));
	const FString Noted = Scope.Path(TEXT("vc_noted"));
	const FString DataOnly = Scope.Path(TEXT("vc_data_only"));

	const FString Errors = CaptureRaisedErrors([this, &Subject, &Base, &Marker, &Noted]()
	{
		// Read: the attribute with its arguments.
		const FVerseCodeModelClassInfo Before = UVerseCodeModelTools::GetClassInfo(Subject);
		const FVerseCodeModelAttributeInfo* NotedInfo = FindAttribute(Before, Noted);
		if (TestNotNull(TEXT("The attribute is listed with its class"), NotedInfo))
		{
			TestEqual(TEXT("Named by its class"), NotedInfo->VersePath, Noted);
			TestFalse(TEXT("Not the string-argument form"), NotedInfo->bHasArgument);
			TestTrue(*FString::Printf(TEXT("With its arguments: %s"), *NotedInfo->ArgumentsText), RemoveWhitespace(NotedInfo->ArgumentsText).Contains(TEXT("Note:=\"hello\"")));
		}

		// Checks, then the edits they answer for.
		TestTrue(TEXT("A class attribute may be added"), UVerseCodeModelTools::CanAddClassAttribute(Subject, Marker).bAllowed);
		UVerseCodeModelTools::AddClassAttribute(Subject, Marker);
		const FVerseCodeModelClassInfo Marked = UVerseCodeModelTools::GetClassInfo(Subject);
		TestTrue(TEXT("A bare attribute is added, with no arguments"), FindAttribute(Marked, Marker) != nullptr && FindAttribute(Marked, Marker)->ArgumentsText.IsEmpty());
		TestFalse(TEXT("Not twice"), UVerseCodeModelTools::CanAddClassAttribute(Subject, Marker).bAllowed);

		UVerseCodeModelTools::SetClassAttributeValue(Subject, Noted, TEXT("Note"), TEXT("\"bye\""));
		UVerseCodeModelTools::SetClassAttributeValue(Subject, Noted, TEXT("Level"), TEXT("3"));
		const FVerseCodeModelAttributeInfo* Edited = FindAttribute(UVerseCodeModelTools::GetClassInfo(Subject), Noted);
		TestTrue(TEXT("The arguments are edited in place"), Edited != nullptr && RemoveWhitespace(Edited->ArgumentsText).Contains(TEXT("Note:=\"bye\"")) && RemoveWhitespace(Edited->ArgumentsText).Contains(TEXT("Level:=3")));

		TestTrue(TEXT("An attribute with arguments may be added"), UVerseCodeModelTools::CanAddClassAttribute(Base, Noted, TEXT("vc_noted{Level := 5}")).bAllowed);
		UVerseCodeModelTools::AddClassAttribute(Base, Noted, TEXT("vc_noted{Level := 5}"));
		const FVerseCodeModelAttributeInfo* Added = FindAttribute(UVerseCodeModelTools::GetClassInfo(Base), Noted);
		TestTrue(TEXT("It is added with them"), Added != nullptr && RemoveWhitespace(Added->ArgumentsText).Contains(TEXT("Level:=5")));

		UVerseCodeModelTools::RemoveClassAttribute(Subject, Marker);
		TestTrue(TEXT("An attribute is taken off"), FindAttribute(UVerseCodeModelTools::GetClassInfo(Subject), Marker) == nullptr);
	});
	TestEqual(TEXT("Nothing was raised"), Errors, FString());

	FString Source;
	if (Scope.RegenerateAndRecompile(*this, TEXT("vc_subject"), Source))
	{
		const FString Stripped = RemoveWhitespace(Source);
		TestTrue(TEXT("The edited arguments are written"), Stripped.Contains(TEXT("Note:=\"bye\"")) && Stripped.Contains(TEXT("Level:=3")));
		TestTrue(TEXT("The added one too"), Stripped.Contains(TEXT("Level:=5")));
		TestFalse(TEXT("And not the one taken off"), Stripped.Contains(TEXT("@vc_marker")));
	}

	// Refusals: each with its reason, the class left as it was.
	const FVerseCodeModelCheckResult DataOnClass = UVerseCodeModelTools::CanAddClassAttribute(Subject, DataOnly);
	TestTrue(*FString::Printf(TEXT("An attribute for data members is refused on a class: %s"), *DataOnClass.Reason), !DataOnClass.bAllowed && !DataOnClass.Reason.IsEmpty());
	const FVerseCodeModelCheckResult BadArguments = UVerseCodeModelTools::CanAddClassAttribute(Scope.Path(TEXT("vc_spare")), Noted, TEXT("not an archetype"));
	TestTrue(TEXT("Arguments that are not an archetype are refused"), !BadArguments.bAllowed && BadArguments.Reason.Contains(TEXT("is not an archetype")));
	const FString Refusals = CaptureRaisedErrors([&Scope, &Subject, &DataOnly, &Marker]()
	{
		UVerseCodeModelTools::AddClassAttribute(Subject, DataOnly);
		UVerseCodeModelTools::RemoveClassAttribute(Scope.Path(TEXT("vc_spare")), Marker);
		UVerseCodeModelTools::SetClassAttributeValue(Subject, Scope.Path(TEXT("vc_noted")), TEXT("Missing"), TEXT("1"));
		UVerseCodeModelTools::CanAddClassAttribute(Subject, Scope.Path(TEXT("vc_nowhere")));
	});
	TestTrue(TEXT("Adding a refused attribute raises"), Refusals.Contains(TEXT("Cannot add the attribute")));
	TestTrue(TEXT("Removing one the class does not have raises"), Refusals.Contains(TEXT("Cannot remove the attribute")));
	TestTrue(TEXT("A value the arguments do not have raises"), Refusals.Contains(TEXT("has no value at 'Missing'")));
	TestTrue(TEXT("A check raises for an attribute path that names nothing"), Refusals.Contains(TEXT("vc_nowhere")));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelToolsetClassChecksTest, "System.VerseCodeModelToolset.ClassChecks", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelToolsetClassChecksTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Toolset::ClassTests;

	IgnoreCapturedScriptErrors(*this);
	const FToolsetTestScope Scope(ChecksSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const FString Subject = Scope.Path(TEXT("vk_subject"));
	const FString Contract = Scope.Path(TEXT("vk_contract"));
	const FString Spare = Scope.Path(TEXT("vk_spare"));
	const FString Plain = Scope.Path(TEXT("vk_plain"));
	const FString Base = Scope.Path(TEXT("vk_base"));
	const TArray<FString> Module = { TEXT("/vcm_tests") };

	const FString Errors = CaptureRaisedErrors([this, &Subject, &Contract, &Spare, &Plain, &Base, &Module]()
	{
		// Access, keyword and scoped.
		TestTrue(TEXT("public may be set"), UVerseCodeModelTools::CanSetClassAccess(Subject, EVerseCodeModelAccess::Public).bAllowed);
		const FVerseCodeModelCheckResult Private = UVerseCodeModelTools::CanSetClassAccess(Subject, EVerseCodeModelAccess::Private);
		TestTrue(*FString::Printf(TEXT("private may not, on a class: %s"), *Private.Reason), !Private.bAllowed && !Private.Reason.IsEmpty());
		TestTrue(TEXT("scoped is asked with its modules"), UVerseCodeModelTools::CanSetClassAccess(Subject, EVerseCodeModelAccess::Scoped).Reason.Contains(TEXT("CanSetClassScopedAccess")));
		TestTrue(TEXT("A scoped level with its module may be set"), UVerseCodeModelTools::CanSetClassScopedAccess(Subject, Module).bAllowed);
		TestFalse(TEXT("Not with no module"), UVerseCodeModelTools::CanSetClassScopedAccess(Subject, {}).bAllowed);
		UVerseCodeModelTools::SetClassScopedAccess(Subject, Module);
		const FVerseCodeModelClassInfo Scoped = UVerseCodeModelTools::GetClassInfo(Subject);
		TestTrue(TEXT("The class is scoped to the module"), Scoped.Access == EVerseCodeModelAccess::Scoped && Scoped.AccessScopes == Module && Scoped.AccessInfo.Scopes == Module);

		// Constructor access.
		TestTrue(TEXT("A constructor access may be stated"), UVerseCodeModelTools::CanSetClassConstructorAccess(Subject, EVerseCodeModelAccess::Internal).bAllowed);
		TestFalse(TEXT("Not on an interface"), UVerseCodeModelTools::CanSetClassConstructorAccess(Contract, EVerseCodeModelAccess::Internal).bAllowed);
		TestTrue(TEXT("A scoped constructor access may be stated"), UVerseCodeModelTools::CanSetClassConstructorScopedAccess(Subject, Module).bAllowed);
		TestFalse(TEXT("Not on an interface either"), UVerseCodeModelTools::CanSetClassConstructorScopedAccess(Contract, Module).bAllowed);
		UVerseCodeModelTools::SetClassConstructorScopedAccess(Subject, Module);
		const FVerseCodeModelClassInfo Constructed = UVerseCodeModelTools::GetClassInfo(Subject);
		TestTrue(TEXT("The constructor access reads with its modules"), Constructed.bIsConstructorAccessExplicit && Constructed.ConstructorAccess == EVerseCodeModelAccess::Scoped
			&& Constructed.ConstructorAccessInfo.Scopes == Module && Constructed.ConstructorAccessInfo.bIsExplicit);

		// Specifiers.
		TestTrue(TEXT("abstract may be added to a class"), UVerseCodeModelTools::CanAddClassSpecifier(Spare, EVerseCodeModelClassSpecifier::Abstract).bAllowed);
		TestFalse(TEXT("Not to an interface"), UVerseCodeModelTools::CanAddClassSpecifier(Contract, EVerseCodeModelClassSpecifier::Abstract).bAllowed);
		UVerseCodeModelTools::AddClassSpecifier(Spare, EVerseCodeModelClassSpecifier::Abstract);
		TestTrue(TEXT("The specifier is added"), UVerseCodeModelTools::GetClassInfo(Spare).Specifiers.Contains(EVerseCodeModelClassSpecifier::Abstract));
		UVerseCodeModelTools::RemoveClassSpecifier(Spare, EVerseCodeModelClassSpecifier::Abstract);
		TestFalse(TEXT("And taken off"), UVerseCodeModelTools::GetClassInfo(Spare).Specifiers.Contains(EVerseCodeModelClassSpecifier::Abstract));

		// Effects.
		TestTrue(TEXT("transacts may be set"), UVerseCodeModelTools::CanSetClassEffects(Spare, { EVerseCodeModelEffect::Transacts }).bAllowed);
		TestFalse(TEXT("decides may not"), UVerseCodeModelTools::CanSetClassEffects(Spare, { EVerseCodeModelEffect::Decides }).bAllowed);
		TestTrue(TEXT("reads may be added"), UVerseCodeModelTools::CanAddClassEffect(Spare, EVerseCodeModelEffect::Reads).bAllowed);
		TestFalse(TEXT("suspends may not"), UVerseCodeModelTools::CanAddClassEffect(Spare, EVerseCodeModelEffect::Suspends).bAllowed);
		UVerseCodeModelTools::AddClassEffect(Spare, EVerseCodeModelEffect::Reads);
		TestTrue(TEXT("An effect stated may be taken off"), UVerseCodeModelTools::CanRemoveClassEffect(Spare, EVerseCodeModelEffect::Reads).bAllowed);
		const FVerseCodeModelCheckResult NotStated = UVerseCodeModelTools::CanRemoveClassEffect(Spare, EVerseCodeModelEffect::Writes);
		TestTrue(TEXT("One not stated may not, with the reason"), !NotStated.bAllowed && NotStated.Reason.Contains(TEXT("writes")));

		// Supertypes.
		const FVerseCodeModelCheckResult ClassOfClass = UVerseCodeModelTools::CanAddSupertype(Plain, Base);
		TestTrue(*FString::Printf(TEXT("A class may take a class as supertype: %s"), *ClassOfClass.Reason), ClassOfClass.bAllowed);
		const FVerseCodeModelCheckResult InterfaceOfClass = UVerseCodeModelTools::CanAddSupertype(Contract, Base);
		TestTrue(*FString::Printf(TEXT("An interface may not take a class: %s"), *InterfaceOfClass.Reason), !InterfaceOfClass.bAllowed && !InterfaceOfClass.Reason.IsEmpty());
		UVerseCodeModelTools::AddSupertype(Plain, Contract);
		TestTrue(TEXT("A supertype is added"), UVerseCodeModelTools::GetClassInfo(Plain).Supertypes.Contains(Contract));
		UVerseCodeModelTools::RemoveSupertype(Plain, Contract);
		TestFalse(TEXT("And taken off"), UVerseCodeModelTools::GetClassInfo(Plain).Supertypes.Contains(Contract));
	});
	TestEqual(TEXT("No check raised for a refusal"), Errors, FString());

	FString Source;
	if (Scope.RegenerateAndRecompile(*this, TEXT("vk_subject"), Source))
	{
		TestTrue(TEXT("The scoped levels are written"), RemoveWhitespace(Source).Contains(TEXT("vk_subject<scoped{/vcm_tests}>:=class<scoped{/vcm_tests}>")));
	}

	TestTrue(TEXT("A check raises for a supertype that names nothing"),
		CaptureRaisedErrors([&Spare, &Scope]() { UVerseCodeModelTools::CanAddSupertype(Spare, Scope.Path(TEXT("vk_nowhere"))); }).Contains(TEXT("Nothing is declared at Verse path")));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelToolsetClassLifecycleTest, "System.VerseCodeModelToolset.ClassLifecycle", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelToolsetClassLifecycleTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Toolset::ClassTests;

	IgnoreCapturedScriptErrors(*this);
	const FToolsetTestScope Scope(ClassSnippet, UE::VerseCodeModel::Tests::EVerseCodeModelTestRoot::Epic);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const FString Subject = Scope.Path(TEXT("vc_subject"));
	const FString Spare = Scope.Path(TEXT("vc_spare"));
	const FString Gone = Scope.Path(TEXT("vc_gone"));
	const FString Added = Scope.Path(TEXT("vc_added"));

	const FString Errors = CaptureRaisedErrors([this, &Scope, &Subject, &Spare, &Gone, &Added]()
	{
		// A rename leaves the compiled path behind until a save and a build.
		const FString Renamed = UVerseCodeModelTools::RenameClass(Spare, TEXT("vc_renamed"));
		const FVerseCodeModelClassInfo RenamedInfo = UVerseCodeModelTools::GetClassInfo(Renamed);
		TestEqual(TEXT("At its new path"), RenamedInfo.VersePath, Scope.Path(TEXT("vc_renamed")));
		TestEqual(TEXT("Compiled under its old one"), RenamedInfo.SourceVersePath, Spare);
		TestTrue(TEXT("A class the build has, not added"), !RenamedInfo.bIsDeclarationAdded && !RenamedInfo.bIsDeclarationRemoved);

		// A class added and not built yet.
		UVerseCodeModelTools::AddClass(Added);
		const FVerseCodeModelClassInfo AddedInfo = UVerseCodeModelTools::GetClassInfo(Added);
		TestTrue(TEXT("Added, with no compiled path"), AddedInfo.bIsDeclarationAdded && AddedInfo.SourceVersePath.IsEmpty());

		// Removed, then put back.
		UVerseCodeModelTools::RemoveClass(Gone);
		TestTrue(TEXT("A removed class is gone to the reads"), UVerseCodeModelTools::GetVersePathKind(Gone) == EVersePathKind::Unknown);
		UVerseCodeModelTools::RestoreRemovedClass(Gone);
		const FVerseCodeModelClassInfo Restored = UVerseCodeModelTools::GetClassInfo(Gone);
		TestTrue(TEXT("Restored, it is a class again, not on its way out"), Restored.VersePath == Gone && !Restored.bIsDeclarationRemoved);

		// The overrides of a member renamed elsewhere.
		const FString Size = Scope.Path(TEXT("vc_base/Size"));
		TestTrue(TEXT("A class overriding nothing of it renames nothing"), UVerseCodeModelTools::RenameOverridesOf(Gone, Size, TEXT("Size"), TEXT("Width")).IsEmpty());
		TestEqual(TEXT("The subclass's override is renamed"), UVerseCodeModelTools::RenameOverridesOf(Subject, Size, TEXT("Size"), TEXT("Width")), TArray<FString>({ Scope.Path(TEXT("vc_subject/Width")) }));
		const TArray<FVerseCodeModelFieldInfo> Fields = UVerseCodeModelTools::GetFields(Subject);
		TestTrue(TEXT("The override reads under its new name"), Fields.ContainsByPredicate([](const FVerseCodeModelFieldInfo& Field) { return Field.Name == TEXT("Width") && Field.Origin == EVerseCodeModelMemberOrigin::Override; }));
	});
	TestEqual(TEXT("Nothing was raised"), Errors, FString());

	const FString Refusals = CaptureRaisedErrors([&Scope, &Subject]()
	{
		UVerseCodeModelTools::RestoreRemovedClass(Subject);
		UVerseCodeModelTools::RenameOverridesOf(Subject, Scope.Path(TEXT("vc_base/Missing")), TEXT("Missing"), TEXT("Other"));
		UVerseCodeModelTools::AuthorClass(Subject);
	});
	TestTrue(TEXT("Restoring a class that is not removed is refused"), Refusals.Contains(TEXT("Cannot restore class")));
	TestTrue(TEXT("A member that does not exist raises"), Refusals.Contains(TEXT("No field or function at Verse path")));
	TestTrue(TEXT("A class of the source is already the user's"), Refusals.Contains(TEXT("is already the user's class")));
	return true;
}

// A generated class made the user's, on the editor's own program, whose module has a folder for its file.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelToolsetAuthorClassTest, "System.VerseCodeModelToolset.AuthorClass", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelToolsetAuthorClassTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Toolset::ClassTests;
	using UE::VerseCodeModel::Toolset::Tests::FToolsetEditorTestFile;

	IgnoreCapturedScriptErrors(*this);
	const FToolsetEditorTestFile Host(TEXT("vcm_toolset_author_host"), TEXT("vcm_toolset_author_host<public> := class {}\n"));
	if (!Host.ReportCompiled(*this))
	{
		return false;
	}

	const FString ClassPath = MakeChildVersePath(Host.GetModulePath(), TEXT("vcm_toolset_authored")).ToString();
	const FString FilePath = FPaths::Combine(FPaths::GetPath(Host.GetFilePath()), TEXT("vcm_toolset_authored.verse"));
	const FString Errors = CaptureRaisedErrors([this, &ClassPath, &FilePath]()
	{
		UVerseCodeModelTools::AddGeneratedClass(ClassPath);
		TestTrue(TEXT("Generated first"), UVerseCodeModelTools::GetClassInfo(ClassPath).Authorship == EVerseCodeModelClassAuthorship::Generated);
		UVerseCodeModelTools::AuthorClass(ClassPath);
		const FVerseCodeModelClassInfo Authored = UVerseCodeModelTools::GetClassInfo(ClassPath);
		TestTrue(TEXT("The user's now"), Authored.Authorship == EVerseCodeModelClassAuthorship::Authored);
		TestTrue(TEXT("With the file it is to be saved to"), FPaths::IsSamePath(Authored.SourceFilePath, FilePath));
		TestTrue(TEXT("A save would write it"), Authored.bIsSourceEditable && Authored.bIsDeclarationAdded);
	});
	TestEqual(TEXT("Nothing was raised"), Errors, FString());

	const FString Twice = CaptureRaisedErrors([&ClassPath]() { UVerseCodeModelTools::AuthorClass(ClassPath); });
	TestTrue(TEXT("Not authored twice"), Twice.Contains(TEXT("is already the user's class")));

	// Forgotten, as an added class is, so no later build sees it.
	CaptureRaisedErrors([&ClassPath]() { UVerseCodeModelTools::RemoveClass(ClassPath); });
	return true;
}

#endif // WITH_AUTOMATION_TESTS
