// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Animation/MeshDeformerHost.h"
#include "Components/SceneComponent.h"
#include "Components/SkeletalMeshComponent.h"
#include "Components/TimelineComponent.h"
#include "Engine/World.h"
#include "GameFramework/Actor.h"
#include "Misc/AutomationTest.h"
#include "Misc/TextBuffer.h"
#include "Tests/AutomationCommon.h"
#include "UObject/Package.h"

#if WITH_DEV_AUTOMATION_TESTS

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMeshDeformerHostActorComponentCandidatesTest, "System.Engine.MeshDeformer.Host.ActorComponentCandidates", EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FMeshDeformerHostActorComponentCandidatesTest::RunTest(const FString& Parameters)
{
	FTestWorldWrapper WorldWrapper;
	if (!WorldWrapper.CreateTestWorld(EWorldType::Editor))
	{
		AddError(TEXT("Failed to create the test world."));
		return false;
	}

	AActor* Actor = WorldWrapper.GetTestWorld()->SpawnActor<AActor>();
	if (!TestNotNull(TEXT("The test actor spawns"), Actor))
	{
		return false;
	}
	USceneComponent* Root = NewObject<USceneComponent>(Actor, TEXT("Root"), RF_Transient);
	USkeletalMeshComponent* FirstMesh = NewObject<USkeletalMeshComponent>(Actor, TEXT("FirstMesh"), RF_Transient);
	USkeletalMeshComponent* SecondMesh = NewObject<USkeletalMeshComponent>(Actor, TEXT("SecondMesh"), RF_Transient);
	Actor->SetRootComponent(Root);

	IMeshDeformerHost* Host = TComponentInterfaceProvider<IMeshDeformerHost>::Provides(FirstMesh);
	if (!TestNotNull(TEXT("An actor component resolves a deformer host"), Host))
	{
		return false;
	}

	// The candidates must be exactly the components the owning actor reports, in the same order.
	TInlineComponentArray<UActorComponent*> ExpectedComponents;
	Actor->GetComponents(ExpectedComponents);
	TArray<UObject*> Candidates;
	Host->ForEachBindingCandidate(FirstMesh, [&Candidates](UObject* Candidate)
	{
		Candidates.Add(Candidate);
		return EIteration::Continue;
	});
	TestEqual(TEXT("One candidate per actor component"), Candidates.Num(), ExpectedComponents.Num());
	for (int32 Index = 0; Index < FMath::Min(Candidates.Num(), ExpectedComponents.Num()); ++Index)
	{
		TestTrue(FString::Printf(TEXT("Candidate %d matches the actor component order"), Index), Candidates[Index] == ExpectedComponents[Index]);
	}
	TestTrue(TEXT("The other meshes and the root are candidates"), Candidates.Contains(SecondMesh) && Candidates.Contains(Root));

	int32 NumVisited = 0;
	Host->ForEachBindingCandidate(FirstMesh, [&NumVisited](UObject*)
	{
		++NumVisited;
		return EIteration::Break;
	});
	TestEqual(TEXT("Break stops the enumeration"), NumVisited, 1);

	// A scene component that is not a primitive reports its transform through the host.
	Root->SetWorldLocation(FVector(10.0, 20.0, 30.0));
	FTransform RootTransform;
	TestTrue(TEXT("A scene component reports a world transform"), Host->GetWorldTransform(Root, RootTransform));
	TestTrue(TEXT("The reported transform is the component transform"), RootTransform.Equals(Root->GetComponentTransform()));

	// A component without a transform reports none.
	UActorComponent* PlainComponent = NewObject<UTimelineComponent>(GetTransientPackage(), NAME_None, RF_Transient);
	FTransform PlainTransform;
	TestFalse(TEXT("A component that is not a scene component reports no world transform"), Host->GetWorldTransform(PlainComponent, PlainTransform));

	// A component without an owning actor has nothing to bind against besides itself.
	USkeletalMeshComponent* OrphanMesh = NewObject<USkeletalMeshComponent>(GetTransientPackage(), NAME_None, RF_Transient);
	int32 NumOrphanCandidates = 0;
	Host->ForEachBindingCandidate(OrphanMesh, [&NumOrphanCandidates](UObject*)
	{
		++NumOrphanCandidates;
		return EIteration::Continue;
	});
	TestEqual(TEXT("A component without an actor has no candidates"), NumOrphanCandidates, 0);

	// Hosts are opt-in: an object class nobody registered resolves no deformer host.
	UTextBuffer* UnregisteredObject = NewObject<UTextBuffer>(GetTransientPackage());
	TestNull(TEXT("An unregistered class resolves no deformer host"), TComponentInterfaceProvider<IMeshDeformerHost>::Provides(UnregisteredObject));

	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
