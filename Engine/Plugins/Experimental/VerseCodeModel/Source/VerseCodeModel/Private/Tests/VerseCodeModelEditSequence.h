// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

// Defines WITH_AUTOMATION_TESTS, so it has to come before the guard rather than inside it.
#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Containers/Array.h"
#include "Containers/Map.h"
#include "Containers/Set.h"
#include "Containers/UnrealString.h"
#include "Containers/VersePath.h"
#include "Nodes/VerseCodeModelClass.h"
#include "Nodes/VerseCodeModelField.h"
#include "Nodes/VerseCodeModelFunction.h"
#include "Templates/Function.h"
#include "Templates/SharedPointer.h"
#include "VerseCodeModelTestScope.h"

class FVerseCodeModel;

namespace UE::VerseCodeModel::Tests
{

/** What one run of an edit sequence checks as the edits are made, and what it does once they all are. */
enum class EVerseCodeModelEditSequenceRun : uint8
{
	/**
	 * After every step, what a save would write is built apart and the model is compared with that build. The edits
	 * are then saved and built in the model itself.
	 */
	CheckEveryStep,

	/**
	 * Nothing is opened but what the script opens, so that an edit reaches the other classes through their source. The
	 * edits end in a failed build, which keeps them, then in a build of the sources as they were, which does not.
	 */
	FailedBuild,

	/**
	 * As FailedBuild opens. The edits end in a build that finds nothing to compile, as Solaris reports one when the
	 * sources are as it last built them: a build all the same, which puts back whatever was not saved.
	 */
	BuildWithoutSave,

	/** As FailedBuild opens: the edits are discarded, made a second time, then saved and built. */
	DiscardAndRedo
};

/** The text of every file of a scope, as a save of the model's edits would write them. */
struct FVerseCodeModelEditSequenceTexts
{
	FString Main;

	TArray<FString> Others;

	FString ToString() const;
};

/** A scenario as it reads before any edit: captured by its first run, for the runs that end back there. */
struct FVerseCodeModelEditSequenceBaseline
{
	bool bCaptured = false;

	TArray<UE::Core::FVersePath> ClassPaths;

	TMap<UE::Core::FVersePath, FString> Descriptions;

	/** The classes and their members, which the queries are asked about. */
	TArray<UE::Core::FVersePath> QueryPaths;

	FString Queries;

	/** The paths among QueryPaths that the program declares. */
	TSet<UE::Core::FVersePath> ProgramPaths;

	FVerseCodeModelEditSequenceTexts Texts;
};

/**
 * A series of edits made one after the other on one model and only held, never saved until the series is over, with
 * the model checked along the way: see EVerseCodeModelEditSequenceRun for what each run checks.
 *
 * The check that carries the most is the build made apart: the text a save would write is compiled by a second scope,
 * and every class, member, value and body the model holds, and every query it answers, has to read as that build's
 * does. What the model says between an edit and the next build is then what the build would say, at every step.
 *
 * A script keeps the program valid after every step: a step that leaves Verse that does not compile fails the run.
 */
class FVerseCodeModelEditSequence
{
public:
	using FScript = TFunctionRef<void(FVerseCodeModelEditSequence&)>;

	/**
	 * Runs Script once per kind of run, each on a scope of its own over the same texts.
	 *
	 * @param OtherFileTexts	Further files of the package. A class added to a file of its own is saved into one more file,
	 *							which the run adds.
	 */
	static void RunAll(FAutomationTestBase& Test, const FString& SnippetText, const TArray<FString>& OtherFileTexts, FScript Script);

	/**
	 * Runs Script once, every step checked, for a script that cannot be run the other ways: one that saves and builds
	 * between its edits, which leaves nothing to go back to.
	 */
	static void RunCheckingEveryStep(FAutomationTestBase& Test, const FString& SnippetText, const TArray<FString>& OtherFileTexts, FScript Script);

	/**
	 * Runs Script once, every step checked, for a series the model is known not to get right yet: what fails is
	 * reported as one warning that starts with "Known gap" and names Gap, so a green run still shows it. Nothing is
	 * reported once the model gets the series right, and the test is from then on a test of it.
	 *
	 * @param EndingRun	A second run to make, for a gap that only the way that run ends shows.
	 */
	static void RunKnownGap(FAutomationTestBase& Test, const TCHAR* Gap, const FString& SnippetText, const TArray<FString>& OtherFileTexts, FScript Script,
		EVerseCodeModelEditSequenceRun EndingRun = EVerseCodeModelEditSequenceRun::CheckEveryStep);

	/** @param InKnownGapFailure	Where the first failure goes in place of the test's errors, for RunKnownGap; null to report every failure as an error. */
	FVerseCodeModelEditSequence(FAutomationTestBase& InTest, const FVerseCodeModelTestScope& InScope, const TArray<FString>& InOtherFileTexts,
		EVerseCodeModelEditSequenceRun InRun, FVerseCodeModelEditSequenceBaseline& InBaseline, FString* InKnownGapFailure = nullptr);

	UE_NONCOPYABLE(FVerseCodeModelEditSequence)

	FVerseCodeModel& Model() const;

	static UE::Core::FVersePath Path(const TCHAR* RelativePath);

	/** The class, opened if it was not; null, with the failure reported, when there is none, and once the run has failed. */
	TSharedPtr<FVerseCodeModelClass> Class(const TCHAR* ClassName);

	TSharedPtr<FVerseCodeModelField> Field(const TCHAR* ClassName, const TCHAR* FieldName);

	TSharedPtr<FVerseCodeModelFunction> Function(const TCHAR* ClassName, const TCHAR* FunctionName);

	/** The field's value as a TValueClass; null, with the failure reported, when it is of another kind. */
	template <typename TValueClass>
	TSharedPtr<TValueClass> Value(const TCHAR* ClassName, const TCHAR* FieldName)
	{
		const TSharedPtr<FVerseCodeModelField> Holder = Field(ClassName, FieldName);
		const TSharedPtr<TValueClass> Found = ResolveMutableValueAs<TValueClass>(Holder);
		if (Holder.IsValid() && !Found.IsValid())
		{
			Fail(FString::Printf(TEXT("'%s' of '%s' does not hold the kind of value the script expects."), FieldName, ClassName));
		}

		return Found;
	}

	/**
	 * Makes one edit, or a few that only make sense together, then checks the model as the run does. Skipped once the
	 * run has failed.
	 *
	 * @param What	The edit, as a sentence that should be true: reported when Edit answers false.
	 */
	void Step(const TCHAR* What, TFunctionRef<bool()> Edit);

	/** Something the script expects of the model between two steps. Not checked once the run has failed. */
	void Check(const TCHAR* What, bool bValue);

	/** Fails unless every class, query and file text reads as before the first edit, with no class modified. */
	void CheckBackToStart();

	/** Saves the edits and builds the model on what was written: every class is the same node, reads as it did and is left unmodified. */
	void SaveAndBuild();

	/** The check a CheckEveryStep run makes after every step. */
	void CheckAgainstBuildOfSave();

	bool HasFailed() const { return bFailed; }

private:
	/** A class as it was at one point, kept to compare with what it is later. */
	struct FHeldClass
	{
		TSharedPtr<FVerseCodeModelClass> Class;

		/** The path the last build compiled it under: where a build that has not seen its edits finds it again. */
		UE::Core::FVersePath SourceVersePath;

		FString Description;

		bool bModified = false;
	};

	/** One run on a scope of its own. False when the run failed. */
	static bool RunOne(FAutomationTestBase& Test, const FString& SnippetText, const TArray<FString>& OtherFileTexts, FScript Script,
		EVerseCodeModelEditSequenceRun Run, FVerseCodeModelEditSequenceBaseline& Baseline, FString* KnownGapFailure = nullptr);

	void Begin();

	void End(FScript Script);

	void EndInFailedBuild();

	void EndInBuildWithoutSave();

	void EndInDiscardAndRedo(FScript Script);

	FString Context() const;

	/** Fails the run for Message, said of the step the run is at. */
	void Fail(const FString& Message);

	/** Fails the run unless the two descriptions read alike. */
	bool Same(const FString& What, const FString& Expected, const FString& Actual);

	/** The members of the class that have something for a save to write, for a failure that says the class should have none. */
	static FString DescribeModifiedMembers(const FVerseCodeModelClass& Class);

	/** The scenario's classes as the model lists them, generated ones apart: no file declares those. */
	TArray<UE::Core::FVersePath> GatherClassPaths(const FVerseCodeModel& CodeModel) const;

	/** Adds the class's path and its members' to the paths the queries are asked about. */
	void NotePaths(const FVerseCodeModelClass& Class);

	FString DescribeQueries(const FVerseCodeModel& CodeModel, const TArray<UE::Core::FVersePath>& VersePaths, const TArray<UE::Core::FVersePath>& ClassPaths) const;

	TArray<UE::Core::FVersePath> GetNotedPaths() const;

	bool RegenerateFiles(FVerseCodeModelEditSequenceTexts& OutTexts);

	/** The classes the model holds now, by path. With bOpen, every class is opened first; without, only what is held already is taken. */
	TMap<UE::Core::FVersePath, FHeldClass> SnapshotClasses(bool bOpen);

	/** Fails unless every class of Before is the same node and reads as it did. */
	void CheckSameAsSnapshot(const TCHAR* After, const TMap<UE::Core::FVersePath, FHeldClass>& Before);

	/** Fails unless every class of Before that a build has seen is found again, as the same node, at the path it was built under. */
	void CheckNodesSurvived(const TCHAR* After, const TMap<UE::Core::FVersePath, FHeldClass>& Before);

	/**
	 * Fails unless the classes of the baseline read as they did then, unmodified.
	 * @param bAddedClassesStay	As after a build of unchanged sources, which keeps the classes added and not saved: those
	 *							may be there too. Without it, nothing else is, and the queries and the file texts are the baseline's.
	 */
	void CheckBackToBaseline(const TCHAR* After, bool bAddedClassesStay);

	void CheckProgramView();

	FAutomationTestBase& Test;

	const FVerseCodeModelTestScope& Scope;

	TArray<FString> OtherFileTexts;

	EVerseCodeModelEditSequenceRun Run;

	FVerseCodeModelEditSequenceBaseline& Baseline;

	FString* KnownGapFailure = nullptr;

	UE::Core::FVersePath RootVersePath;

	/** Every class and member path seen so far: a path an edit left behind is asked about as much as one it made. */
	TSet<UE::Core::FVersePath> NotedPaths;

	FString CurrentStep;

	int32 StepNum = 0;

	/** Whether the program is still the one the baseline was read from: false once the model was built on a save. */
	bool bProgramIsBaseline = true;

	bool bFailed = false;
};

} // namespace UE::VerseCodeModel::Tests

#endif // WITH_AUTOMATION_TESTS
