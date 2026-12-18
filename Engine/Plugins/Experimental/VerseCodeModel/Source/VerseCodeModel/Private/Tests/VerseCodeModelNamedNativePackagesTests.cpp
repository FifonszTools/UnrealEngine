// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Api/VerseCodeModelQuery.h"
#include "Compiler/VerseCodeModelBuildInputs.h"
#include "Compiler/VerseCodeModelNamedNativePackages.h"
#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "Containers/VersePath.h"
#include "Nodes/VerseCodeModelClass.h"
#include "Nodes/VerseCodeModelField.h"
#include "Types/VerseCodeModelPath.h"
#include "VerseCodeModel.h"
#include "VerseCodeModelTestScope.h"

// Named rather than anonymous, and not shared with the sibling test files: a unity build merges these
// translation units, so a helper named the same in two of them is a redefinition.
namespace VerseCodeModelNamedNativePackagesTestsPrivate
{

using namespace UE::VerseCodeModel::Tests;

const TCHAR* const MeshSnippet = TEXT(R"(
	using { /Verse.org/SceneGraph }

	named_native_mesh<public> := class(mesh_component):
	    Count<public>:int = 1
)");

const TCHAR* const MeshComponentPath = TEXT("/Verse.org/SceneGraph/mesh_component");

FString JoinSupertypes(const FVerseCodeModel& CodeModel, const UE::Core::FVersePath& ClassPath)
{
	TArray<UE::Core::FVersePath> Supertypes;
	CodeModel.Query().GatherSupertypes(ClassPath, Supertypes);
	Supertypes.Sort(FVersePathLess());

	FString Joined;
	for (const UE::Core::FVersePath& Supertype : Supertypes)
	{
		Joined += Supertype.ToString() + TEXT("\n");
	}
	return Joined;
}

FString JoinFieldNames(const FVerseCodeModelClass& Class)
{
	TArray<FString> Names;
	for (const TSharedRef<const FVerseCodeModelField>& Field : Class.GetFields(EVerseCodeModelFieldFilter::All))
	{
		Names.Add(Field->GetName().ToString());
	}
	Names.Sort();
	return FString::Join(Names, TEXT("\n"));
}

} // namespace VerseCodeModelNamedNativePackagesTestsPrivate

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelNamedNativePackagesGatherTest, "System.VerseCodeModel.Compiler.NamedNativePackages.GatherVersePaths", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelNamedNativePackagesGatherTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Private;

	const TCHAR* const Text = TEXT(R"(
	using { /Verse.org/Simulation }
	using {/someone@example.com/a_project}
	using { /Verse.org/Simulation }

	# Also read from a comment: /Fortnite.com/Devices
	gather_subject := class((/Verse.org/SceneGraph:)component):
	    Half:float = 1.0/2.0
	    Ratio:float = Width / Height
	    Third:float = Width/Height
	    Agent:?(/Verse.org/(/Verse.org/Simulation:)agent) = false
)");

	TArray<FString> VersePaths = { TEXT("/Already/gathered") };
	GatherNamedVersePaths(Text, VersePaths);

	TestEqual(TEXT("Every path the text spells is gathered once, after those already there, and no division is one"),
		FString::Join(VersePaths, TEXT(" ")),
		FString(TEXT("/Already/gathered /Verse.org/Simulation /someone@example.com/a_project /Fortnite.com/Devices /Verse.org/SceneGraph /Verse.org")));

	TArray<FString> NoVersePaths;
	GatherNamedVersePaths(TEXT("plain := class:\n    Value:int = 6 / 2\n"), NoVersePaths);
	TestEqual(TEXT("Text that spells no path gathers none"), NoVersePaths.Num(), 0);

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelNamedNativePackagesNamedTest, "System.VerseCodeModel.Compiler.NamedNativePackages.PackageNamed", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelNamedNativePackagesNamedTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Private;

	const TCHAR* const Package = TEXT("/Verse.org/SceneGraph");

	TestTrue(TEXT("Named by its own root"), IsNativePackageNamed(Package, { FString(TEXT("/Verse.org/SceneGraph")) }));
	TestTrue(TEXT("Named by its root written with a closing slash"), IsNativePackageNamed(Package, { FString(TEXT("/Verse.org/SceneGraph/")) }));
	TestTrue(TEXT("Named by a definition under its root"), IsNativePackageNamed(Package, { FString(TEXT("/Verse.org/SceneGraph/mesh_component")) }));
	TestTrue(TEXT("Named by a module that holds its root"), IsNativePackageNamed(Package, { FString(TEXT("/Verse.org")) }));
	TestTrue(TEXT("Named when any one of the paths names it"),
		IsNativePackageNamed(Package, { FString(TEXT("/Verse.org/Simulation")), FString(TEXT("/Verse.org/SceneGraph/entity")) }));

	TestFalse(TEXT("Not named by a module beside its root"), IsNativePackageNamed(Package, { FString(TEXT("/Verse.org/Simulation")) }));
	TestFalse(TEXT("Not named by a module whose name only starts as its root does"), IsNativePackageNamed(Package, { FString(TEXT("/Verse.org/SceneGraphTools")) }));
	TestFalse(TEXT("Not named by a root that only starts as the named module does"), IsNativePackageNamed(TEXT("/Verse.org/SceneGraphTools"), { FString(TEXT("/Verse.org/SceneGraph")) }));
	TestFalse(TEXT("Not named by its root in another case"), IsNativePackageNamed(Package, { FString(TEXT("/verse.org/scenegraph")) }));
	TestFalse(TEXT("Not named when no path is"), IsNativePackageNamed(Package, TArray<FString>()));

	TestTrue(TEXT("A package with no root path is named by any path"), IsNativePackageNamed(TEXT(""), { FString(TEXT("/Verse.org/Simulation")) }));

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelNamedNativePackagesPlainTest, "System.VerseCodeModel.Compiler.NamedNativePackages.SnippetNamingNothing", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelNamedNativePackagesPlainTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelNamedNativePackagesTestsPrivate;

	const FVerseCodeModelTestScope Scope(
		TEXT("named_native_plain<public> := class:\n    Value<public>:int = 1\n"),
		TArray<FString>(),
		EVerseCodeModelTestRoot::User,
		EVerseCodeModelPackageMode::NamedNativePackagesWithSnippets);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Class = Scope.FindSubjectClass(*this, TEXT("named_native_plain"));
	if (!Class.IsValid())
	{
		return false;
	}

	TestTrue(TEXT("The class is read with its field"), Class->GetField(TEXT("Value")).IsValid());
	TestTrue(TEXT("A native class the snippet does not name is not in its program"),
		Scope.GetCodeModel().Query().GetVersePathKind(MakeVersePath(MeshComponentPath)) == EVersePathKind::Unknown);
	TestTrue(TEXT("A build of the unchanged snippet compiles"), Scope.Recompile());

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelNamedNativePackagesImplicitTest, "System.VerseCodeModel.Compiler.NamedNativePackages.ImplicitNameNamedByCaller", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelNamedNativePackagesImplicitTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelNamedNativePackagesTestsPrivate;

	// `message` is in scope with no using, so the snippet spells no path for it: the scope states the path instead.
	const FVerseCodeModelTestScope Scope(
		TEXT("named_native_implicit<public> := class:\n    Title<localizes><public>:message = \"Hello\"\n"),
		TArray<FString>(),
		EVerseCodeModelTestRoot::User,
		EVerseCodeModelPackageMode::NamedNativePackagesWithSnippets,
		{ FString(TEXT("/Verse.org/Verse/message")) });
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Class = Scope.FindSubjectClass(*this, TEXT("named_native_implicit"));
	if (!Class.IsValid())
	{
		return false;
	}

	TestTrue(TEXT("The field of the implicitly reached type is read"), Class->GetField(TEXT("Title")).IsValid());

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelNamedNativePackagesSnippetTest,"System.VerseCodeModel.Compiler.NamedNativePackages.NamedBySnippet", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelNamedNativePackagesSnippetTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelNamedNativePackagesTestsPrivate;

	const FVerseCodeModelTestScope Named(MeshSnippet, TArray<FString>(), EVerseCodeModelTestRoot::User, EVerseCodeModelPackageMode::NamedNativePackagesWithSnippets);
	const FVerseCodeModelTestScope Full(MeshSnippet, TArray<FString>(), EVerseCodeModelTestRoot::User, EVerseCodeModelPackageMode::NativePackagesWithSnippets);
	if (!Named.ReportCompiled(*this) || !Full.ReportCompiled(*this))
	{
		return false;
	}

	const UE::Core::FVersePath ClassPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("named_native_mesh"));
	const TSharedPtr<FVerseCodeModelClass> NamedClass = Named.FindSubjectClass(*this, TEXT("named_native_mesh"));
	const TSharedPtr<FVerseCodeModelClass> FullClass = Full.FindSubjectClass(*this, TEXT("named_native_mesh"));
	if (!NamedClass.IsValid() || !FullClass.IsValid())
	{
		return false;
	}

	TestTrue(TEXT("The native supertype the snippet names is declared"),
		Named.GetCodeModel().Query().GetVersePathKind(MakeVersePath(MeshComponentPath)) == EVersePathKind::Class);
	TestTrue(TEXT("Its members are inherited"), NamedClass->GetField(TEXT("Mesh")).IsValid());

	// The same class as over every native package: what the mode leaves out is nothing this snippet reaches.
	TestEqual(TEXT("The supertypes are those of a compile over every native package"),
		JoinSupertypes(Named.GetCodeModel(), ClassPath), JoinSupertypes(Full.GetCodeModel(), ClassPath));
	TestEqual(TEXT("So are the fields, inherited ones included"), JoinFieldNames(*NamedClass), JoinFieldNames(*FullClass));

	FString NamedSource;
	FString FullSource;
	if (Named.RegenerateSource(*this, TEXT("named_native_mesh"), NamedSource) && Full.RegenerateSource(*this, TEXT("named_native_mesh"), FullSource))
	{
		TestEqual(TEXT("So is the regenerated source"), NamedSource, FullSource);
		TestTrue(TEXT("The regenerated source compiles over the packages it names"), Named.RecompileWithTexts(NamedSource));
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelNamedNativePackagesStatedTest, "System.VerseCodeModel.Compiler.NamedNativePackages.NamedByCaller", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelNamedNativePackagesStatedTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelNamedNativePackagesTestsPrivate;

	// The snippet spells no native path: the supertype added below is reached only because the scope states it.
	const FVerseCodeModelTestScope Scope(
		TEXT("named_native_stated<public> := class:\n    Count<public>:int = 1\n"),
		TArray<FString>(),
		EVerseCodeModelTestRoot::User,
		EVerseCodeModelPackageMode::NamedNativePackagesWithSnippets,
		{ FString(MeshComponentPath) });
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Class = Scope.FindSubjectClass(*this, TEXT("named_native_stated"));
	if (!Class.IsValid())
	{
		return false;
	}

	if (!TestTrue(TEXT("The stated native class is added as a supertype"), Class->AddSupertype(MakeVersePath(MeshComponentPath)).bOk))
	{
		return false;
	}
	TestTrue(TEXT("Its members are inherited"), Class->GetField(TEXT("Mesh")).IsValid());

	FString Source;
	if (Scope.RegenerateSource(*this, TEXT("named_native_stated"), Source))
	{
		TestTrue(TEXT("The declaration names the supertype"), StripWhitespace(Source).Contains(TEXT("named_native_stated<public>:=class(mesh_component):")));

		if (TestTrue(TEXT("The regenerated source compiles"), Scope.RecompileWithTexts(Source)))
		{
			TestTrue(TEXT("The handle survives the build"),
				Scope.GetCodeModel().FindClass(FVerseCodeModelTestScope::MakeTestVersePath(TEXT("named_native_stated"))).Pin() == Class);
			TestFalse(TEXT("Nothing is left to write"), Class->IsModified());
		}
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelTestScopeLeftOutPackageHintTest, "System.VerseCodeModel.TestScope.LeftOutPackageHint", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelTestScopeLeftOutPackageHintTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelNamedNativePackagesTestsPrivate;

	// None of these scopes is reported with ReportCompiled, which would fail this test: they are meant not to build.
	const TCHAR* const ImplicitNameText = TEXT("hint_implicit<public> := class:\n    Title<localizes><public>:message = \"Hello\"\n");
	const TCHAR* const AsyncText = TEXT("hint_async<public> := class:\n    Wait<public>()<suspends>:void = {}\n");
	const TCHAR* const UnknownNameText = TEXT("hint_unknown<public> := class:\n    Value<public>:int = NoSuchDefinition\n");
	const TCHAR* const MismatchText = TEXT("hint_mismatch<public> := class:\n    Value<public>:int = \"not an int\"\n");

	{
		// `message` is in scope with no using over every native package, and not found once its package is left out.
		const FVerseCodeModelTestScope Scope(ImplicitNameText);
		TestFalse(TEXT("A snippet that reaches a native type without spelling its path does not build over the packages it names"), Scope.IsValid());
		TestTrue(TEXT("The scope says how to state the path"), Scope.GetLeftOutPackageHint().Contains(TEXT("MakeWithNativePaths"), ESearchCase::CaseSensitive));
	}

	{
		const FVerseCodeModelTestScope Scope(AsyncText);
		TestFalse(TEXT("Nor does one with an async function, whose task class is left out"), Scope.IsValid());
		TestTrue(TEXT("The scope says so there too"), !Scope.GetLeftOutPackageHint().IsEmpty());
	}

	{
		const FVerseCodeModelTestScope Scope = FVerseCodeModelTestScope::MakeWithNativePaths(ImplicitNameText, { TEXT("/Verse.org/Verse") });
		TestTrue(TEXT("With the path stated the snippet builds"), Scope.IsValid());
		TestTrue(TEXT("And the scope has nothing to say"), Scope.GetLeftOutPackageHint().IsEmpty());
	}

	{
		const FVerseCodeModelTestScope Scope(MismatchText);
		TestFalse(TEXT("A snippet with an error that is not a missing definition does not build"), Scope.IsValid());
		TestTrue(TEXT("And the scope does not blame a left out package"), Scope.GetLeftOutPackageHint().IsEmpty());
	}

	{
		const FVerseCodeModelTestScope Scope(UnknownNameText, TArray<FString>(), EVerseCodeModelTestRoot::User, EVerseCodeModelPackageMode::NativePackagesWithSnippets);
		TestFalse(TEXT("A snippet that names nothing declared does not build over every native package"), Scope.IsValid());
		TestTrue(TEXT("And the scope does not blame a left out package, as none is"), Scope.GetLeftOutPackageHint().IsEmpty());
	}

	return true;
}

#endif // WITH_AUTOMATION_TESTS
