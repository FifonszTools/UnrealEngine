// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

// Defines WITH_AUTOMATION_TESTS, so it has to come before the guard rather than inside it.
#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Compiler/VerseCodeModelBuildInputs.h"
#include "Containers/ArrayView.h"
#include "Containers/Map.h"
#include "Containers/UnrealString.h"
#include "Containers/VersePath.h"
#include "CoreTypes.h"
#include "Internationalization/Text.h"
#include "Templates/SharedPointer.h"
#include "Templates/UniquePtr.h"

class FVerseCodeModel;
class FVerseCodeModelClass;
class FVerseCodeModelCompiler;

namespace UE::VerseCodeModel::Tests
{

/** Where a scope's package is rooted, which decides what uLang lets its code do. */
enum class EVerseCodeModelTestRoot : uint8
{
	/** `/vcm_tests`: a module of the user's, where most edits are made. */
	User,
	/** `/UnrealEngine.com/vcm_tests`: under a prefix uLang counts as Epic's, which only Epic code may subclass `attribute` from. */
	Epic
};

/**
 * Builds a Verse snippet and gives it a code model of its own, apart from the editor's.
 *
 * Unless told otherwise the snippet compiles over only the native packages its files name
 * (EVerseCodeModelPackageMode::NamedNativePackagesWithSnippets), which for a snippet that names none is no native
 * package at all. A test that reaches a native definition without any file spelling its Verse path, as `message`, an
 * async function's task class or a supertype it adds, states the path: see MakeWithNativePaths.
 */
class VERSECODEMODEL_API FVerseCodeModelTestScope
{
public:
	explicit FVerseCodeModelTestScope(const FString& InSnippetText);

	FVerseCodeModelTestScope(const FString& InSnippetText, EVerseCodeModelTestRoot InRoot);

	/**
	 * @param InOtherFileTexts	Further files of the same package, one snippet each, for what depends on which classes
	 *							share a file. Recompile keeps them as given.
	 * @param InPackageMode		ReuseEditorDigests for a snippet that reads what only source declares, as the default of a
	 *							member of a native class, which a digest leaves out: each compile then reflects the project's assets.
	 *							NativePackagesWithSnippets for a scope over every native package.
	 * @param InNativeVersePaths	With NamedNativePackagesWithSnippets, Verse paths of native definitions the test reaches
	 *							without any file spelling them: see FVerseCodeModelBuildInputs::NativeVersePaths.
	 */
	FVerseCodeModelTestScope(
		const FString& InSnippetText,
		const TArray<FString>& InOtherFileTexts,
		EVerseCodeModelTestRoot InRoot = EVerseCodeModelTestRoot::User,
		EVerseCodeModelPackageMode InPackageMode = EVerseCodeModelPackageMode::NamedNativePackagesWithSnippets,
		const TArray<FString>& InNativeVersePaths = TArray<FString>());

	/**
	 * A scope over the snippet whose program also holds the native packages InNativeVersePaths name, as
	 * { TEXT("/Verse.org/Verse") } for a snippet that uses `message` or `Print` with no using.
	 */
	static FVerseCodeModelTestScope MakeWithNativePaths(const FString& InSnippetText, const TArray<FString>& InNativeVersePaths);

	~FVerseCodeModelTestScope();

	bool IsValid() const { return bBuilt; }

	/**
	 * Fails the test when the snippet did not build, with the snippet's text, what the compiler said and
	 * GetLeftOutPackageHint in the report.
	 */
	bool ReportCompiled(FAutomationTestBase& Test) const;

	/**
	 * What to tell the test's author when the scope's last compile failed with an error that reads as a definition not
	 * found while the scope compiles over only the native packages its files name: that a native package may be left
	 * out, and how to state it. Empty when the last compile did not fail that way. Logged after each such compile.
	 */
	FString GetLeftOutPackageHint() const;

	/** The scope's code model, over the snippet's program. Only once the snippet built: see ReportCompiled. */
	const FVerseCodeModel& GetCodeModel() const;

	/** GetCodeModel, for what edits the model or subscribes to its events. */
	FVerseCodeModel& GetMutableCodeModel() const;

	/** The named test class, with any failure already reported. */
	TSharedPtr<FVerseCodeModelClass> FindSubjectClass(FAutomationTestBase& Test, const FString& ClassName) const;

	/** The named test class's regenerated source, with any failure already reported. */
	bool RegenerateSource(FAutomationTestBase& Test, const FString& ClassName, FString& OutSourceText) const;

	/**
	 * Compiles the snippet again as the scope was given it, replacing the program the model reads: a build of unchanged
	 * sources, or of fixed ones after RecompileBroken. False, with the diagnostics logged, when it did not compile.
	 */
	bool Recompile() const;

	/**
	 * Compiles the given texts in place of the scope's, the snippet and then each other file in the order the scope was
	 * given them: a build of what a save wrote, so every pending class rename counts as saved. False, with the
	 * diagnostics logged, when they did not compile, and with an error when the compiler does not take a file.
	 */
	bool RecompileWithTexts(const FString& InSnippetText, const TArray<FString>& InOtherFileTexts = TArray<FString>()) const;

	/**
	 * Compiles the given text in place of the snippet's and each file of FileTexts, keyed by its path, as the model's
	 * source API names files: a build of what a save wrote where the save wrote it, so a file under a folder is in the
	 * module the folder stands for, and every pending class rename counts as saved. False, with the diagnostics logged,
	 * when they did not compile, and with an error when the compiler does not take a file.
	 */
	bool RecompileWithFiles(const FString& InSnippetText, const TMap<FString, FString>& FileTexts) const;

	/**
	 * RecompileWithFiles over the file of each named class, regenerated: for classes declared outside the snippet,
	 * which an added class is. False, with an error, when one has no file or does not regenerate.
	 */
	bool RecompileWithClassFiles(const FString& InSnippetText, TConstArrayView<UE::Core::FVersePath> ClassVersePaths) const;

	/**
	 * Compiles the snippet with a declaration that does not type-check added after it, so the compile fails while the
	 * failed program still declares everything the snippet does. False, with a test error, when it compiled anyway.
	 */
	bool RecompileBroken(FAutomationTestBase& Test) const;

	/**
	 * Reports a build that found nothing to compile and left the program as it was, as Solaris does when the sources
	 * match its last successful build. Simulated: a local compile compiles its inputs every time, so none reports this.
	 */
	void SimulateEmptyBuild() const;

	/** @param RelativePath Under the root, as "a_class" or "a_module/a_class/AField". */
	static UE::Core::FVersePath MakeTestVersePath(const FString& RelativePath, EVerseCodeModelTestRoot InRoot = EVerseCodeModelTestRoot::User);

private:
	/** A local compiler over the snippet, kept to compile it again. */
	TSharedPtr<FVerseCodeModelCompiler> Compiler;

	TUniquePtr<FVerseCodeModel> CodeModel;

	FString SnippetText;

	EVerseCodeModelTestRoot Root = EVerseCodeModelTestRoot::User;

	EVerseCodeModelPackageMode PackageMode = EVerseCodeModelPackageMode::NamedNativePackagesWithSnippets;

	bool bBuilt = false;
};

FString StripWhitespace(const FString& Text);

/** The number of fields ImportMembersVerseText added to Class for Text; INDEX_NONE when it was refused. */
int32 ImportMembersCountingFields(FVerseCodeModelClass& Class, const FString& Text);

} // namespace UE::VerseCodeModel::Tests

#endif // WITH_AUTOMATION_TESTS
