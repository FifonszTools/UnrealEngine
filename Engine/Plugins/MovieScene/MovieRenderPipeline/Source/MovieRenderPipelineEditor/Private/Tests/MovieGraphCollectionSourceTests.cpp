// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Graph/MovieGraphCollectionSource.h"
#include "Graph/MovieGraphRenderLayerSubsystem.h"

#include "Editor.h"
#include "Engine/StaticMeshActor.h"
#include "Features/IModularFeatures.h"
#include "MaterialDomain.h"
#include "Materials/Material.h"
#include "Misc/AutomationTest.h"
#include "Misc/Guid.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace UE::MovieGraph::CollectionSource::Tests
{
	constexpr EAutomationTestFlags TestFlags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

	/** Each source numbers its own matches from zero, so accidental routing across sources is observable. */
	class FTestSource final : public IMovieGraphCollectionSource
	{
	public:
		FTestSource(const FString& InName, TArray<FString>& InEvents)
			: Name(InName), Events(InEvents)
		{
			IModularFeatures::Get().RegisterModularFeature(GetModularFeatureName(), this);
		}

		virtual ~FTestSource() override
		{
			IModularFeatures::Get().UnregisterModularFeature(GetModularFeatureName(), this);
		}

		virtual TUniquePtr<IMovieGraphCollectionSourceEvaluation> CreateEvaluation(const UWorld* World) const override
		{
			return MakeUnique<FEvaluation>(*this);
		}

		TArray<FString> Names;
		mutable TSet<FMovieGraphCollectionMatchId> Applied;
		bool bReturnUndo = true;

	private:
		class FEvaluation final : public IMovieGraphCollectionSourceEvaluation
		{
		public:
			explicit FEvaluation(const FTestSource& InSource) : Source(InSource) {}

			virtual void EvaluateQuery(const UMovieGraphConditionGroupQueryBase& Query, TSet<FMovieGraphCollectionMatchId>& OutMatches) override
			{
				if (const UMovieGraphConditionGroupQuery_ActorName* NameQuery = Cast<UMovieGraphConditionGroupQuery_ActorName>(&Query))
				{
					for (FMovieGraphCollectionMatchId Id = 0; Id < Source.Names.Num(); ++Id)
					{
						if (Source.Names[Id].MatchesWildcard(NameQuery->WildcardSearch))
						{
							OutMatches.Add(Id);
						}
					}
				}
			}

#if WITH_EDITOR
			virtual void VisitEditorMatches(const TSet<FMovieGraphCollectionMatchId>& Matches, FMovieGraphCollectionEditorMatchVisitor Visitor) const override
			{
				for (FMovieGraphCollectionMatchId Id : Matches)
				{
					Visitor({Source.Names[Id], nullptr, {}});
				}
			}
#endif

			virtual TUniqueFunction<void()> ApplyModifier(const UMovieGraphCollectionModifier& Modifier, const TSet<FMovieGraphCollectionMatchId>& Matches) override
			{
				Source.Applied = Matches;
				Source.Events.Add(Source.Name);
				if (!Source.bReturnUndo)
				{
					return nullptr;
				}
				return [&Events = Source.Events, Name = Source.Name]() { Events.Add(TEXT("Undo ") + Name); };
			}

		private:
			const FTestSource& Source;
		};

		FString Name;
		TArray<FString>& Events;
	};

	/** The actor path also evaluates these queries against the editor world, so a unique suffix keeps them from matching its actors. */
	FString UniqueName(const TCHAR* Name, const FString& Suffix)
	{
		return FString(Name) + Suffix;
	}

	UMovieGraphConditionGroupQuery_ActorName* AddName(UMovieGraphConditionGroup* Group, const FString& Pattern)
	{
		UMovieGraphConditionGroupQuery_ActorName* Query = CastChecked<UMovieGraphConditionGroupQuery_ActorName>(Group->AddQuery(UMovieGraphConditionGroupQuery_ActorName::StaticClass()));
		Query->WildcardSearch = Pattern;
		return Query;
	}

	UMovieGraphCollection* MakeCollection(const FString& Pattern)
	{
		UMovieGraphCollection* Collection = NewObject<UMovieGraphCollection>();
		AddName(Collection->AddConditionGroup(), Pattern);
		return Collection;
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMovieGraphCollectionSourceOperationsTest, "VirtualProduction.MovieGraph.CollectionSource.QueryAndGroupOperations",
	UE::MovieGraph::CollectionSource::Tests::TestFlags)
bool FMovieGraphCollectionSourceOperationsTest::RunTest(const FString& Parameters)
{
	using namespace UE::MovieGraph::CollectionSource::Tests;
	UWorld* World = GEditor->GetEditorWorldContext().World();
	TArray<FString> Events;
	FTestSource Source(TEXT("Source"), Events);
	const FString Suffix = FGuid::NewGuid().ToString();
	Source.Names = { UniqueName(TEXT("VehicleBody"), Suffix), UniqueName(TEXT("VehicleLight"), Suffix), UniqueName(TEXT("PropLight"), Suffix), UniqueName(TEXT("Other"), Suffix) };

	UMovieGraphCollection* Collection = MakeCollection(UniqueName(TEXT("Vehicle*"), Suffix));
	UMovieGraphConditionGroupQuery_ActorName* Lights = AddName(Collection->GetConditionGroups()[0], UniqueName(TEXT("*Light"), Suffix));
	UMovieGraphRenderPropertyModifier* Modifier = NewObject<UMovieGraphRenderPropertyModifier>();
	Modifier->SetCollections({ Collection });
	auto CheckMatches = [this, World, Modifier, &Source](const TCHAR* Description, TSet<FMovieGraphCollectionMatchId> Expected)
	{
		Source.Applied.Reset();
		Modifier->ApplyModifier(World);
		TestTrue(Description, Source.Applied.Num() == Expected.Num() && Source.Applied.Difference(Expected).IsEmpty());
		Modifier->UndoModifier();
	};

	CheckMatches(TEXT("Union"), {0, 1, 2});
	Lights->SetOperationType(EMovieGraphConditionGroupQueryOpType::And);
	CheckMatches(TEXT("Intersection"), {1});
	Lights->SetOperationType(EMovieGraphConditionGroupQueryOpType::Subtract);
	CheckMatches(TEXT("Subtraction"), {0});
	Lights->SetEnabled(false);
	CheckMatches(TEXT("Disabled subtraction"), {0, 1});

	UMovieGraphConditionGroup* Group = Collection->AddConditionGroup();
	AddName(Group, UniqueName(TEXT("*Light"), Suffix));
	Group->SetOperationType(EMovieGraphConditionGroupOpType::And);
	CheckMatches(TEXT("Group intersection"), {1});
	Group->SetOperationType(EMovieGraphConditionGroupOpType::Subtract);
	CheckMatches(TEXT("Group subtraction"), {0});
	Group->SetOperationType(EMovieGraphConditionGroupOpType::Add);
	CheckMatches(TEXT("Group union"), {0, 1, 2});
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMovieGraphCollectionSourceRoutingTest, "VirtualProduction.MovieGraph.CollectionSource.SourceRoutingAndUndo",
	UE::MovieGraph::CollectionSource::Tests::TestFlags)
bool FMovieGraphCollectionSourceRoutingTest::RunTest(const FString& Parameters)
{
	using namespace UE::MovieGraph::CollectionSource::Tests;
	UWorld* World = GEditor->GetEditorWorldContext().World();
	TArray<FString> Events;
	FTestSource First(TEXT("First"), Events);
	FTestSource Second(TEXT("Second"), Events);
	const FString Suffix = FGuid::NewGuid().ToString();
	First.Names = {UniqueName(TEXT("Mine"), Suffix), UniqueName(TEXT("Other"), Suffix)};
	Second.Names = {UniqueName(TEXT("Other"), Suffix), UniqueName(TEXT("Mine"), Suffix)};

	UMovieGraphRenderPropertyModifier* Modifier = NewObject<UMovieGraphRenderPropertyModifier>();
	Modifier->SetCollections({MakeCollection(UniqueName(TEXT("Mine"), Suffix)), MakeCollection(UniqueName(TEXT("Mi*"), Suffix))});
	Modifier->ApplyModifier(World);
	TestTrue(TEXT("First source receives only its own match, once"), First.Applied.Num() == 1 && First.Applied.Contains(0));
	TestTrue(TEXT("Second source receives only its own match, once"), Second.Applied.Num() == 1 && Second.Applied.Contains(1));
	if (!TestEqual(TEXT("Both sources applied"), Events.Num(), 2))
	{
		return false;
	}
	const TArray<FString> Expected = {Events[0], Events[1], TEXT("Undo ") + Events[1], TEXT("Undo ") + Events[0]};
	Modifier->UndoModifier();
	Modifier->UndoModifier();
	TestTrue(TEXT("Undo runs once per source in reverse apply order"), Events == Expected);

	Second.bReturnUndo = false;
	Events.Reset();
	Modifier->ApplyModifier(World);
	Events.Reset();
	Modifier->UndoModifier();
	TestTrue(TEXT("Only the source that changed state is undone"), Events == TArray<FString>{TEXT("Undo First")});

	Events.Reset();
	UMovieGraphMaterialModifier* Material = NewObject<UMovieGraphMaterialModifier>();
	Material->SetCollections({MakeCollection(UniqueName(TEXT("Mine"), Suffix))});
	Material->ApplyModifier(World);
	TestTrue(TEXT("Missing material skips all sources"), Events.IsEmpty());
	Material->SetMaterial(TSoftObjectPtr<UMaterialInterface>(UMaterial::GetDefaultMaterial(MD_Surface)));
	Material->ApplyModifier(World);
	TestEqual(TEXT("Material uses the same source dispatch"), Events.Num(), 2);
	Material->UndoModifier();
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
