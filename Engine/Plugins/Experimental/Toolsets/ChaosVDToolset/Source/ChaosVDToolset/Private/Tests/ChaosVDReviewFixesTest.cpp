// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "ChaosVDRecording.h"
#include "ChaosVDToolsetShared.h"
#include "DataWrappers/ChaosVDCollisionDataWrappers.h"
#include "DataWrappers/ChaosVDParticleDataWrapper.h"
#include "DataWrappers/ChaosVDProbeValues.h"
#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "Series/ChaosVDSeriesQueries.h"
#include "Series/ChaosVDSeriesSources.h"
#include "Tests/ChaosVDTestRecordingBuilder.h"

namespace UE::ChaosVDToolset::Tests::ReviewFixes
{
	constexpr int32 Solver = 1;
	constexpr int32 Particle = 5;

	Series::FWalkRequest ParticleRequest(int32 SolverId = Solver)
	{
		Series::FWalkRequest Request;
		Request.SolverId = SolverId;
		Request.ParticleIndex = Particle;
		return Request;
	}

	TArray<TSharedPtr<FJsonValue>> ArrayField(const TSharedRef<FJsonObject>& Object, const FString& Name)
	{
		const TArray<TSharedPtr<FJsonValue>>* Values = nullptr;
		return Object->TryGetArrayField(Name, Values) ? *Values : TArray<TSharedPtr<FJsonValue>>();
	}

	bool HasEntryWithField(const TArray<TSharedPtr<FJsonValue>>& Entries, const FString& Field, const FString& Value)
	{
		return Entries.ContainsByPredicate([&Field, &Value](const TSharedPtr<FJsonValue>& Entry)
		{
			const TSharedPtr<FJsonObject> Object = Entry->AsObject();
			return Object.IsValid() && Object->GetStringField(Field) == Value;
		});
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FChaosVDReviewCompareUnknownPathTest,
	"ChaosVDToolset.Series.Review.CompareUnknownPath",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FChaosVDReviewCompareUnknownPathTest::RunTest(const FString& Parameters)
{
	using namespace UE::ChaosVDToolset;
	using namespace UE::ChaosVDToolset::Tests;
	using namespace UE::ChaosVDToolset::Tests::ReviewFixes;

	FTestRecordingBuilder ServerBuilder;
	ServerBuilder.AddSolver(Solver, /* bIsServer = */ true);
	ServerBuilder.AddFrame(Solver, 10, INDEX_NONE, /* bResim = */ false, /* bKeyFrame = */ true);
	ServerBuilder.WriteParticle(Solver, Particle, FVector(0, 0, 1), FVector::ZeroVector);
	const TSharedRef<FChaosVDRecording> Server = ServerBuilder.Build();

	FTestRecordingBuilder ClientBuilder;
	ClientBuilder.AddSolver(2, /* bIsServer = */ false);
	ClientBuilder.AddFrame(2, 7, 3, /* bResim = */ false, /* bKeyFrame = */ true);
	ClientBuilder.WriteParticle(2, Particle, FVector(0, 0, 1), FVector::ZeroVector);
	const TSharedRef<FChaosVDRecording> Client = ClientBuilder.Build();

	TArray<TSharedPtr<FJsonValue>> AllRows;
	const TSharedRef<FJsonObject> Result = Series::CompareSeries(*Server, ParticleRequest(), *Client, ParticleRequest(2),
		{ TEXT("Particle.Pos.Q"), TEXT("Particle.Pos.Z") }, 0.1, 50, /* bComplete = */ true, AllRows);

	TestTrue(TEXT("A path missing on both sides is reported as unknown"), HasEntryWithField(ArrayField(Result, TEXT("UnknownPaths")), TEXT("Path"), TEXT("Particle.Pos.Q")));
	TestTrue(TEXT("Undecoded entries are returned"), Result->HasField(TEXT("Undecoded")));

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FChaosVDReviewStageTest,
	"ChaosVDToolset.Series.Review.Stage",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FChaosVDReviewStageTest::RunTest(const FString& Parameters)
{
	using namespace UE::ChaosVDToolset;
	using namespace UE::ChaosVDToolset::Tests;
	using namespace UE::ChaosVDToolset::Tests::ReviewFixes;

	FTestRecordingBuilder Builder;
	Builder.AddSolver(Solver, /* bIsServer = */ true);
	Builder.AddFrame(Solver, 0, INDEX_NONE, /* bResim = */ false, /* bKeyFrame = */ true);
	Builder.WriteParticle(Solver, Particle, FVector(0, 0, 5), FVector::ZeroVector, TEXT("Evolution Start"));
	Builder.WriteParticle(Solver, Particle, FVector(0, 0, 10), FVector::ZeroVector, TEXT("Evolution End"));
	const TSharedRef<FChaosVDRecording> Recording = Builder.Build();

	Series::FWalkRequest AtStart = ParticleRequest();
	AtStart.Stage = TEXT("Evolution Start");
	TArray<TSharedPtr<FJsonValue>> AllRows;
	const TSharedRef<FJsonObject> StartResult = Series::QuerySeries(*Recording, AtStart, { TEXT("Particle.Pos.Z") }, /* bOnlyChanges = */ false, 0.0, 50, /* bComplete = */ true, AllRows);
	const TArray<TSharedPtr<FJsonValue>> StartRows = ArrayField(StartResult, TEXT("Rows"));
	const TSharedPtr<FJsonObject>* StartValues = nullptr;
	TestTrue(TEXT("The named stage's value is returned"), StartRows.Num() == 1 && StartRows[0]->AsObject()->TryGetObjectField(TEXT("Values"), StartValues) && (*StartValues)->GetNumberField(TEXT("Particle.Pos.Z")) == 5.0);

	Series::FWalkRequest Missing = ParticleRequest();
	Missing.Stage = TEXT("Nope");
	AllRows.Reset();
	const TSharedRef<FJsonObject> MissingResult = Series::QuerySeries(*Recording, Missing, { TEXT("Particle.Pos.Z") }, /* bOnlyChanges = */ false, 0.0, 50, /* bComplete = */ true, AllRows);
	FString Error;
	TestTrue(TEXT("A stage that never exists is an error"), MissingResult->TryGetStringField(TEXT("Error"), Error));
	TestTrue(TEXT("The error lists the stages that exist"), Error.Contains(TEXT("Evolution Start")) && Error.Contains(TEXT("Evolution End")));

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FChaosVDReviewWantedSourcesTest,
	"ChaosVDToolset.Series.Review.WantedSources",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FChaosVDReviewWantedSourcesTest::RunTest(const FString& Parameters)
{
	using namespace UE::ChaosVDToolset;
	using namespace UE::ChaosVDToolset::Tests;
	using namespace UE::ChaosVDToolset::Tests::ReviewFixes;

	FChaosVDProbeValues Probe;
	Probe.Add(TEXT("Serial"), 1);

	FTestRecordingBuilder Builder;
	Builder.AddSolver(Solver, /* bIsServer = */ true);
	Builder.AddFrame(Solver, 0, INDEX_NONE, /* bResim = */ false, /* bKeyFrame = */ true);
	Builder.WriteParticle(Solver, Particle, FVector(0, 0, 5), FVector::ZeroVector);
	Builder.WriteExtraData(Solver, Particle, TEXT("BagProbe"), Probe);
	const TSharedRef<FChaosVDRecording> Recording = Builder.Build();

	Series::FWalkRequest Request = ParticleRequest();
	Request.WantedSources = { TEXT("ExtraData") };
	TArray<Series::FSourceFrame> Frames;
	TArray<Series::FUndecodedEntry> Undecoded;
	Series::WalkFrames(*Recording, Request, [&Frames](const Series::FSourceFrame& Frame) { Frames.Add(Frame); }, Undecoded);

	if (!TestEqual(TEXT("One frame"), Frames.Num(), 1))
	{
		return false;
	}
	TestFalse(TEXT("An unwanted source is not built"), Frames[0].Sources.Contains(TEXT("Particle")));
	TestTrue(TEXT("A wanted source is built"), Frames[0].Sources.Contains(TEXT("ExtraData.BagProbe.ChaosVDProbeValues")));
	TestTrue(TEXT("Frame facts are always built"), Frames[0].Sources.Contains(TEXT("Frame")));

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FChaosVDReviewResimCapTest,
	"ChaosVDToolset.Series.Review.ResimFramesCapped",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FChaosVDReviewResimCapTest::RunTest(const FString& Parameters)
{
	using namespace UE::ChaosVDToolset;
	using namespace UE::ChaosVDToolset::Tests;
	using namespace UE::ChaosVDToolset::Tests::ReviewFixes;

	FTestRecordingBuilder Builder;
	Builder.AddSolver(Solver, /* bIsServer = */ true);
	for (int32 Index = 0; Index < 60; ++Index)
	{
		Builder.AddFrame(Solver, Index, INDEX_NONE, /* bResim = */ true, /* bKeyFrame = */ Index == 0);
		Builder.WriteParticle(Solver, Particle, FVector(0, 0, Index), FVector::ZeroVector);
	}
	const TSharedRef<FChaosVDRecording> Recording = Builder.Build();

	TArray<TSharedPtr<FJsonValue>> AllRows;
	const TSharedRef<FJsonObject> Result = Series::QuerySeries(*Recording, ParticleRequest(), { TEXT("Particle.Pos.Z") }, /* bOnlyChanges = */ false, 0.0, 1, /* bComplete = */ true, AllRows);

	TestEqual(TEXT("Every resim frame is counted"), static_cast<int32>(Result->GetNumberField(TEXT("ResimFrameCount"))), 60);
	TestEqual(TEXT("The resim frame list is capped at 50"), ArrayField(Result, TEXT("ResimFrames")).Num(), 50);
	TestTrue(TEXT("A capped resim list says so"), Result->GetBoolField(TEXT("bResimFramesTruncated")));
	TestTrue(TEXT("Rows cut by MaxRows say so"), Result->GetBoolField(TEXT("bTruncated")));

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FChaosVDReviewValuesAtFrameCapTest,
	"ChaosVDToolset.Series.Review.ValuesAtFrameCapsArrays",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FChaosVDReviewValuesAtFrameCapTest::RunTest(const FString& Parameters)
{
	using namespace UE::ChaosVDToolset;
	using namespace UE::ChaosVDToolset::Tests;
	using namespace UE::ChaosVDToolset::Tests::ReviewFixes;

	FChaosVDParticleDataWrapper WithShapes;
	WithShapes.CollisionDataPerShape.SetNum(5);

	FTestRecordingBuilder Builder;
	Builder.AddSolver(Solver, /* bIsServer = */ true);
	Builder.AddFrame(Solver, 0, INDEX_NONE, /* bResim = */ false, /* bKeyFrame = */ true);
	Builder.WriteExtraData(Solver, Particle, TEXT("ArrayProbe"), WithShapes);
	const TSharedRef<FChaosVDRecording> Recording = Builder.Build();

	const TSharedRef<FJsonObject> Result = Series::DescribeData(*Recording, ParticleRequest(), /* bComplete = */ true, 0, TEXT(""));
	const TSharedPtr<FJsonObject>* Values = nullptr;
	if (!TestTrue(TEXT("ValuesAtFrame is present"), Result->TryGetObjectField(TEXT("ValuesAtFrame"), Values)))
	{
		return false;
	}

	const FString Prefix = TEXT("ExtraData.ArrayProbe.ChaosVDParticleDataWrapper.CollisionDataPerShape");
	TestTrue(TEXT("The first elements are shown"), (*Values)->HasField(Prefix + TEXT("[2].bSimCollision")));
	TestFalse(TEXT("Later elements are left out"), (*Values)->HasField(Prefix + TEXT("[3].bSimCollision")));
	TestTrue(TEXT("Left-out values are flagged"), Result->GetBoolField(TEXT("bValuesTruncated")));

	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FChaosVDReviewObjectChannelTest,
	"ChaosVDToolset.Review.ObjectChannel",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FChaosVDReviewObjectChannelTest::RunTest(const FString& Parameters)
{
	using namespace UE::ChaosVDToolset;

	FChaosVDCollisionFilterDataV2 Filter;
	Filter.CollisionChannelMask = 1ull << 3;
	Filter.SetMaskFilterAndFlags(/* InMaskFilter = */ 5, /* InFlags = */ 0x3);
	TestEqual(TEXT("The object channel is the bit set in the channel mask"), Series::GetObjectChannelIndex(Filter), 3);

	Filter.CollisionChannelMask = 0;
	TestEqual(TEXT("An empty channel mask has no object channel"), Series::GetObjectChannelIndex(Filter), INDEX_NONE);

	PRAGMA_DISABLE_DEPRECATION_WARNINGS
	constexpr uint32 LegacyChannel = 7;
	constexpr uint32 LegacyChannelOffset = 21;
	FChaosVDCollisionFilterData LegacyQuery;
	LegacyQuery.Word3 = (LegacyChannel << LegacyChannelOffset) | 0x3;
	FChaosVDCollisionFilterDataV2 Loaded;
	Loaded.LoadLegacy(LegacyQuery, FChaosVDCollisionFilterData());
	PRAGMA_ENABLE_DEPRECATION_WARNINGS
	TestEqual(TEXT("A legacy filter keeps its object channel"), Series::GetObjectChannelIndex(Loaded), static_cast<int32>(LegacyChannel));

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FChaosVDReviewMidPhaseContactsTest,
	"ChaosVDToolset.Review.MidPhaseContacts",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FChaosVDReviewMidPhaseContactsTest::RunTest(const FString& Parameters)
{
	using namespace UE::ChaosVDToolset;

	// Recorded as CVD records a traced mid-phase: under both of its particles, with its constraints inside.
	const TSharedPtr<FChaosVDParticlePairMidPhase> MidPhase = MakeShared<FChaosVDParticlePairMidPhase>();
	MidPhase->Particle0Idx = 5;
	MidPhase->Particle1Idx = 9;
	FChaosVDConstraint& Touching = MidPhase->Constraints.AddDefaulted_GetRef();
	Touching.Particle0Index = 5;
	Touching.Particle1Index = 9;
	Touching.ManifoldPoints.AddDefaulted();
	FChaosVDConstraint& NoPoints = MidPhase->Constraints.AddDefaulted_GetRef();
	NoPoints.Particle0Index = 5;
	NoPoints.Particle1Index = 9;

	FChaosVDFrameStageData Stage;
	Stage.RecordedMidPhases.Add(MidPhase);
	Stage.RecordedMidPhasesByParticleID.Add(5, { MidPhase });
	Stage.RecordedMidPhasesByParticleID.Add(9, { MidPhase });

	const TArray<const FChaosVDConstraint*> ForFirst = Inspection::CollectParticleContacts(Stage, 5);
	TestEqual(TEXT("Contacts come from the mid-phase constraints that have manifold points"), ForFirst.Num(), 1);
	TestTrue(TEXT("The contact is the touching constraint"), ForFirst.Num() == 1 && ForFirst[0] == &Touching);
	TestEqual(TEXT("The other particle of the pair sees the same contact"), Inspection::CollectParticleContacts(Stage, 9).Num(), 1);
	TestEqual(TEXT("A particle in no mid-phase has no contacts"), Inspection::CollectParticleContacts(Stage, 7).Num(), 0);

	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
