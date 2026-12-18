// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "CoreMinimal.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "ComponentSources/OptimusSkinnedMeshComponentSource.h"
#include "Components/ComponentInterfaces.h"
#include "Components/MeshComponent.h"
#include "Components/SkeletalMeshComponent.h"
#include "Components/SkinnedMeshComponent.h"
#include "Components/StaticMeshComponent.h"
#include "ComputeFramework/ComputeGraph.h"
#include "ComputeWorkerInterface.h"
#include "DataInterfaces/OptimusDataInterfaceAdvancedSkeleton.h"
#include "DataInterfaces/OptimusDataInterfaceSkinnedMeshRead.h"
#include "DataInterfaces/OptimusDataInterfaceSkinWeightsAsVertexMask.h"
#include "OptimusSkinnedMeshTrackingExtension.h"
#include "Engine/SkeletalMesh.h"
#include "Engine/World.h"
#include "Misc/App.h"
#include "Misc/AutomationTest.h"
#include "OptimusHelpers.h"
#include "OptimusHostInterfaces.h"
#include "Misc/ScopeExit.h"
#include "Misc/TextBuffer.h"
#include "OptimusComputeGraph.h"
#include "OptimusDeformer.h"
#include "RenderGraphBuilder.h"
#include "RenderGraphUtils.h"
#include "RenderingThread.h"
#include "Rendering/SkeletalMeshLODRenderData.h"
#include "Rendering/SkeletalMeshRenderData.h"
#include "RHIGPUReadback.h"
#include "SceneInterface.h"
#include "SkeletalMeshDeformerHelpers.h"
#include "SkeletalRenderPublic.h"
#include "StateStream/StateStreamGameInterface.h"
#include "Tests/AutomationCommon.h"
#include "Tests/OptimusComponentSourceTestTypes.h"
#include "UObject/Package.h"
#include "UObject/UnrealType.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FOptimusSkinnedMeshComponentSourceRenderLodTest, "System.Plugins.DeformerGraph.ComponentSource.SkinnedMeshUsesRenderLOD",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FOptimusSkinnedMeshComponentSourceRenderLodTest::RunTest(const FString& Parameters)
{
	if (!FApp::CanEverRender())
	{
		AddInfo(TEXT("Skipped: this process doesn't render."));
		return true;
	}

	USkeletalMesh* SkeletalMesh = LoadObject<USkeletalMesh>(nullptr, TEXT("/Engine/EngineMeshes/SkeletalCube.SkeletalCube"));
	if (!TestNotNull(TEXT("The engine skeletal cube loads"), SkeletalMesh))
	{
		return false;
	}

	FTestWorldWrapper WorldWrapper;
	if (!WorldWrapper.CreateTestWorld(EWorldType::Editor))
	{
		AddError(TEXT("Failed to create the test world."));
		return false;
	}

	UWorld* World = WorldWrapper.GetTestWorld();
	USkeletalMeshComponent* Component = NewObject<USkeletalMeshComponent>(World, NAME_None, RF_Transient);
	Component->SetSkeletalMeshAsset(SkeletalMesh);

	// Without a mesh object there is no render LOD, so the deformer keeps the predicted LOD instead of reporting LOD 0.
	const UOptimusSkinnedMeshComponentSource* ComponentSource = GetDefault<UOptimusSkinnedMeshComponentSource>();
	const int32 UnregisteredPredictedLOD = 2;
	Component->SetPredictedLODLevel(UnregisteredPredictedLOD);
	TestEqual(TEXT("An unregistered component deforms its predicted LOD"), ComponentSource->GetLodIndex(Component), UnregisteredPredictedLOD);

	Component->RegisterComponentWithWorld(World);
	ON_SCOPE_EXIT
	{
		Component->UnregisterComponent();
	};

	if (!TestNotNull(TEXT("The registered component has a mesh object"), Component->MeshObject))
	{
		return false;
	}

	// A predicted LOD past the mesh LODs is clamped to the last one when it is sent to the mesh object.
	const int32 NumLODs = SkeletalMesh->GetLODNum();
	Component->SetPredictedLODLevel(NumLODs);
	const int32 RenderLOD = Component->GetRenderLODIndex();
	TestEqual(TEXT("The render LOD is clamped to the last LOD"), RenderLOD, NumLODs - 1);
	TestEqual(TEXT("The deformer uses the render LOD"), ComponentSource->GetLodIndex(Component), RenderLOD);

	const FName VertexDomain = UOptimusSkinnedMeshComponentSource::Domains::Vertex;
	const Optimus::Expression::FParseResult VertexDomainParseResult = Optimus::ParseExecutionDomainExpression(VertexDomain.ToString(), ComponentSource);
	int32 EvaluatedLodIndex = INDEX_NONE;
	TArray<int32> EvaluatedCounts;
	if (!TestTrue(TEXT("The vertex domain evaluates"), Optimus::EvaluateExecutionDomainExpressionParseResult(VertexDomainParseResult, ComponentSource, Component, EvaluatedLodIndex, EvaluatedCounts)))
	{
		return false;
	}

	TArray<int32> RenderLODCounts;
	ComponentSource->GetComponentElementCountsForExecutionDomain(VertexDomain, Component, RenderLOD, RenderLODCounts);
	TestEqual(TEXT("The evaluation reports the render LOD"), EvaluatedLodIndex, RenderLOD);
	TestTrue(TEXT("The evaluated counts are the reported LOD's counts"), EvaluatedCounts == RenderLODCounts);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FOptimusSkinWeightsAsVertexMaskMissingProfileTest, "System.Plugins.DeformerGraph.SkinWeightsAsVertexMask.LODWithoutProfileUsesSkinWeights",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FOptimusSkinWeightsAsVertexMaskMissingProfileTest::RunTest(const FString& Parameters)
{
	if (!FApp::CanEverRender())
	{
		AddInfo(TEXT("Skipped: this process doesn't render."));
		return true;
	}

	USkeletalMesh* SkeletalMesh = LoadObject<USkeletalMesh>(nullptr, TEXT("/Engine/EngineMeshes/SkeletalCube.SkeletalCube"));
	if (!TestNotNull(TEXT("The engine skeletal cube loads"), SkeletalMesh))
	{
		return false;
	}

	FTestWorldWrapper WorldWrapper;
	if (!WorldWrapper.CreateTestWorld(EWorldType::Editor))
	{
		AddError(TEXT("Failed to create the test world."));
		return false;
	}

	UWorld* World = WorldWrapper.GetTestWorld();
	USkeletalMeshComponent* Component = NewObject<USkeletalMeshComponent>(World, NAME_None, RF_Transient);
	Component->SetSkeletalMeshAsset(SkeletalMesh);
	Component->RegisterComponentWithWorld(World);
	ON_SCOPE_EXIT
	{
		Component->UnregisterComponent();
	};

	if (!TestNotNull(TEXT("The registered component has a mesh object"), Component->MeshObject))
	{
		return false;
	}

	const FName MissingProfile(TEXT("ProfileTheCubeDoesNotHave"));
	const int32 RenderLOD = Component->GetRenderLODIndex();
	const FSkeletalMeshLODRenderData& RenderLODData = Component->MeshObject->GetSkeletalMeshRenderData().LODRenderData[RenderLOD];
	if (!TestFalse(TEXT("The render LOD doesn't contain the profile"), RenderLODData.SkinWeightProfilesData.ContainsProfile(MissingProfile)))
	{
		return false;
	}

	UOptimusSkinWeightsAsVertexMaskDataProvider* Provider = NewObject<UOptimusSkinWeightsAsVertexMaskDataProvider>(GetTransientPackage(), NAME_None, RF_Transient);
	Provider->SkeletalMesh = Component;
	Provider->SkinWeightProfile = MissingProfile;

	TUniquePtr<FOptimusSkinWeightsAsVertexMaskDataProviderProxy> Proxy(static_cast<FOptimusSkinWeightsAsVertexMaskDataProviderProxy*>(Provider->GetRenderProxy()));
	TestNotNull(TEXT("The mask binds the component's scene"), Proxy->SceneInterface);
	TestEqual(TEXT("The mask has a bone selection for every LOD"), Proxy->BoneIsSelectedPerSectionPerLod.Num(), SkeletalMesh->GetLODNum());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FOptimusAdvancedSkeletonMissingProfileTest, "System.Plugins.DeformerGraph.AdvancedSkeleton.LODWithoutProfileUsesSkinWeights",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FOptimusAdvancedSkeletonMissingProfileTest::RunTest(const FString& Parameters)
{
	if (!FApp::CanEverRender())
	{
		AddInfo(TEXT("Skipped: this process doesn't render."));
		return true;
	}

	USkeletalMesh* SkeletalMesh = LoadObject<USkeletalMesh>(nullptr, TEXT("/Engine/EngineMeshes/SkeletalCube.SkeletalCube"));
	if (!TestNotNull(TEXT("The engine skeletal cube loads"), SkeletalMesh))
	{
		return false;
	}

	FTestWorldWrapper WorldWrapper;
	if (!WorldWrapper.CreateTestWorld(EWorldType::Editor))
	{
		AddError(TEXT("Failed to create the test world."));
		return false;
	}

	UWorld* World = WorldWrapper.GetTestWorld();
	USkeletalMeshComponent* Component = NewObject<USkeletalMeshComponent>(World, NAME_None, RF_Transient);
	Component->SetSkeletalMeshAsset(SkeletalMesh);
	Component->RegisterComponentWithWorld(World);
	ON_SCOPE_EXIT
	{
		Component->UnregisterComponent();
	};

	if (!TestNotNull(TEXT("The registered component has a mesh object"), Component->MeshObject))
	{
		return false;
	}

	const FName MissingProfile(TEXT("ProfileTheCubeDoesNotHave"));
	const int32 RenderLOD = Component->GetRenderLODIndex();
	const FSkeletalMeshLODRenderData& RenderLODData = Component->MeshObject->GetSkeletalMeshRenderData().LODRenderData[RenderLOD];
	if (!TestFalse(TEXT("The render LOD doesn't contain the profile"), RenderLODData.SkinWeightProfilesData.ContainsProfile(MissingProfile)))
	{
		return false;
	}

	UOptimusAdvancedSkeletonDataInterface* DataInterface = NewObject<UOptimusAdvancedSkeletonDataInterface>(GetTransientPackage(), NAME_None, RF_Transient);
	DataInterface->SkinWeightProfile = MissingProfile;
	DataInterface->bEnableLayeredSkinning = false;

	UOptimusAdvancedSkeletonDataProvider* Provider = NewObject<UOptimusAdvancedSkeletonDataProvider>(GetTransientPackage(), NAME_None, RF_Transient);
	Provider->Init(DataInterface, Component);

	TUniquePtr<FOptimusAdvancedSkeletonDataProviderProxy> Proxy(static_cast<FOptimusAdvancedSkeletonDataProviderProxy*>(Provider->GetRenderProxy()));
	TestNotNull(TEXT("The skeleton binds the component's scene"), Proxy->SceneInterface);
	TestEqual(TEXT("The skeleton keeps the requested profile"), Proxy->SkinWeightProfile, MissingProfile);

	bool bHasFallbackWeights = false;
	FSkeletalMeshObject* MeshObject = Component->MeshObject;
	ENQUEUE_RENDER_COMMAND(OptimusMissingProfileWeights)([MeshObject, RenderLOD, &RenderLODData, MissingProfile, &bHasFallbackWeights](FRHICommandListImmediate&)
	{
		bHasFallbackWeights = Optimus::GetSkinWeightBufferInfo(*MeshObject, RenderLOD, RenderLODData, MissingProfile).InputWeightStreamSRV.IsValid();
	});
	FlushRenderingCommands();
	TestTrue(TEXT("The missing profile binds the LOD's regular skin weights"), bHasFallbackWeights);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FOptimusSkinnedMeshReadOnlyGraphTest, "System.Plugins.DeformerGraph.SkinnedMeshRead.ReadOnlyGraphKeepsVertexFactoryAccess",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FOptimusSkinnedMeshReadOnlyGraphTest::RunTest(const FString& Parameters)
{
	if (!FApp::CanEverRender())
	{
		AddInfo(TEXT("Skipped: this process doesn't render."));
		return true;
	}

	USkeletalMesh* SkeletalMesh = LoadObject<USkeletalMesh>(nullptr, TEXT("/Engine/EngineMeshes/SkeletalCube.SkeletalCube"));
	if (!TestNotNull(TEXT("The engine skeletal cube loads"), SkeletalMesh))
	{
		return false;
	}

	FTestWorldWrapper WorldWrapper;
	if (!WorldWrapper.CreateTestWorld(EWorldType::Editor))
	{
		AddError(TEXT("Failed to create the test world."));
		return false;
	}

	UWorld* World = WorldWrapper.GetTestWorld();
	USkeletalMeshComponent* Component = NewObject<USkeletalMeshComponent>(World, NAME_None, RF_Transient);
	Component->SetSkeletalMeshAsset(SkeletalMesh);
	Component->RegisterComponentWithWorld(World);
	ON_SCOPE_EXIT
	{
		Component->UnregisterComponent();
	};

	if (!TestNotNull(TEXT("The registered component has a mesh object"), Component->MeshObject))
	{
		return false;
	}

	if (!TestFalse(TEXT("The mesh is skinned on the GPU, so it has deformed buffers"), Component->MeshObject->IsCPUSkinned()))
	{
		return false;
	}

	World->SendAllEndOfFrameUpdates();
	FlushRenderingCommands();

	FSceneInterface* Scene = Component->GetScene();
	const uint64 ReadEveryInput = MAX_uint64;
	const bool bIsPrimaryComponent = true;
	FOptimusSkinnedMeshReadDataProviderProxy ReadProxy(Component->GetSkinnedMeshComponentInterface(), ReadEveryInput, bIsPrimaryComponent, NAME_None, FOptimusGraphInvocation());
	FSkeletalMeshObject* MeshObject = Component->MeshObject;
	bool bHasDeformedPositions = false;

	// A writer graph allocates the deformed positions; the next graph only reads them. RDG validation fails that graph
	// if the reader requests a different external access than the one the buffers are registered with.
	ENQUEUE_SCENE_UPDATE(OptimusSkinnedMeshReadOnlyGraph, Scene)([Scene, MeshObject, &ReadProxy, &bHasDeformedPositions](FRHICommandListImmediate& RHICmdList)
	{
		Scene->UpdateAllPrimitiveSceneInfos(RHICmdList);
		const int32 LodIndex = MeshObject->GetLOD();

		{
			FRDGBuilder GraphBuilder(RHICmdList);
			FRDGExternalAccessQueue ExternalAccessQueue;
			FSkeletalMeshDeformerHelpers::AllocateVertexFactoryPositionBuffer(GraphBuilder, ExternalAccessQueue, MeshObject, LodIndex, TEXT("OptimusTest.DeformedPosition"));
			ExternalAccessQueue.Submit(GraphBuilder);
			GraphBuilder.Execute();
		}

		FRDGBuilder GraphBuilder(RHICmdList);
		FRDGExternalAccessQueue ExternalAccessQueue;
		bHasDeformedPositions = FSkeletalMeshDeformerHelpers::GetAllocatedPositionBuffer(GraphBuilder, MeshObject, LodIndex) != nullptr;
		const FComputeDataProviderRenderProxy::FAllocationData AllocationData{1, ExternalAccessQueue};
		ReadProxy.AllocateResources(GraphBuilder, AllocationData);
		ReadProxy.PostAllocateResources(GraphBuilder, AllocationData);
		ExternalAccessQueue.Submit(GraphBuilder);
		GraphBuilder.Execute();
	});
	FlushRenderingCommands();

	TestTrue(TEXT("The read-only graph has deformed positions to read"), bHasDeformedPositions);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FOptimusSkinnedMeshComponentSourceObjectApiTest, "System.Plugins.DeformerGraph.ComponentSource.ObjectApiMatchesComponentApi",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FOptimusSkinnedMeshComponentSourceObjectApiTest::RunTest(const FString& Parameters)
{
	if (!FApp::CanEverRender())
	{
		AddInfo(TEXT("Skipped: this process doesn't render."));
		return true;
	}

	USkeletalMesh* SkeletalMesh = LoadObject<USkeletalMesh>(nullptr, TEXT("/Engine/EngineMeshes/SkeletalCube.SkeletalCube"));
	if (!TestNotNull(TEXT("The engine skeletal cube loads"), SkeletalMesh))
	{
		return false;
	}

	FTestWorldWrapper WorldWrapper;
	if (!WorldWrapper.CreateTestWorld(EWorldType::Editor))
	{
		AddError(TEXT("Failed to create the test world."));
		return false;
	}

	UWorld* World = WorldWrapper.GetTestWorld();
	USkeletalMeshComponent* Component = NewObject<USkeletalMeshComponent>(World, NAME_None, RF_Transient);
	Component->SetSkeletalMeshAsset(SkeletalMesh);
	UStaticMeshComponent* OtherComponent = NewObject<UStaticMeshComponent>(World, NAME_None, RF_Transient);

	const UOptimusSkinnedMeshComponentSource* ComponentSource = GetDefault<UOptimusSkinnedMeshComponentSource>();
	TestTrue(TEXT("A skeletal mesh component is a compatible binding object"), ComponentSource->IsCompatibleBindingObject(Component));
	TestFalse(TEXT("A component of another class stays incompatible"), ComponentSource->IsCompatibleBindingObject(OtherComponent));
	TestFalse(TEXT("A null object is not compatible"), ComponentSource->IsCompatibleBindingObject(nullptr));

	const int32 UnregisteredPredictedLOD = 1;
	Component->SetPredictedLODLevel(UnregisteredPredictedLOD);
	TestEqual(TEXT("The actor interface has no render LOD before registration"), Component->GetSkinnedMeshComponentInterface()->GetRenderLODIndex(), Component->GetRenderLODIndex());
	TestEqual(TEXT("Unregistered: the object LOD is the predicted LOD"), ComponentSource->GetLodIndexForObject(Component), UnregisteredPredictedLOD);
	TestEqual(TEXT("Unregistered: the object LOD equals the component LOD"), ComponentSource->GetLodIndexForObject(Component), ComponentSource->GetLodIndex(Component));

	Component->RegisterComponentWithWorld(World);
	ON_SCOPE_EXIT
	{
		Component->UnregisterComponent();
	};

	if (!TestNotNull(TEXT("The registered component has a mesh object"), Component->MeshObject))
	{
		return false;
	}

	Component->SetPredictedLODLevel(SkeletalMesh->GetLODNum());
	const int32 RenderLOD = Component->GetRenderLODIndex();
	TestEqual(TEXT("The actor interface reports the component render LOD"), Component->GetSkinnedMeshComponentInterface()->GetRenderLODIndex(), RenderLOD);
	TestEqual(TEXT("The object LOD is the render LOD"), ComponentSource->GetLodIndexForObject(Component), RenderLOD);

	const int32 NumSections = Component->MeshObject->GetSkeletalMeshRenderData().LODRenderData[RenderLOD].RenderSections.Num();
	TestEqual(TEXT("Object invocations are the render LOD sections"), static_cast<int32>(ComponentSource->GetDefaultNumInvocationsForObject(Component, RenderLOD)), NumSections);
	TestEqual(TEXT("Object and component invocations match"), ComponentSource->GetDefaultNumInvocationsForObject(Component, RenderLOD), ComponentSource->GetDefaultNumInvocations(Component, RenderLOD));

	for (const FName Domain : ComponentSource->GetExecutionDomains())
	{
		TArray<int32> ObjectCounts;
		TArray<int32> ComponentCounts;
		TestTrue(*FString::Printf(TEXT("Object counts for %s"), *Domain.ToString()), ComponentSource->GetElementCountsForExecutionDomainForObject(Domain, Component, RenderLOD, ObjectCounts));
		ComponentSource->GetComponentElementCountsForExecutionDomain(Domain, Component, RenderLOD, ComponentCounts);
		TestEqual(*FString::Printf(TEXT("One count per section for %s"), *Domain.ToString()), ObjectCounts.Num(), NumSections);
		TestTrue(*FString::Printf(TEXT("Object and component counts match for %s"), *Domain.ToString()), ObjectCounts == ComponentCounts);
	}

	// Skin weight profile requests ask the deformer host which LODs run a deformer.
	const IMeshDeformerHost* DeformerHost = Optimus::GetMeshDeformerHost(Component);
	if (!TestNotNull(TEXT("A skeletal mesh component has a mesh deformer host"), DeformerHost))
	{
		return false;
	}
	auto CheckHasMeshDeformer = [this, Component, SkeletalMesh, DeformerHost](const TCHAR* InCase)
	{
		for (int32 LODIndex = 0; LODIndex < SkeletalMesh->GetLODNum(); ++LODIndex)
		{
			TestEqual(*FString::Printf(TEXT("%s: the actor host reports whether LOD %d runs a mesh deformer"), InCase, LODIndex),
				DeformerHost->HasMeshDeformer(Component, LODIndex), Component->HasMeshDeformer(LODIndex));
		}
	};
	CheckHasMeshDeformer(TEXT("No deformer"));
	TestFalse(TEXT("No deformer runs at LOD 0"), DeformerHost->HasMeshDeformer(Component, 0));
	Component->SetMeshDeformer(NewObject<UOptimusDeformer>(GetTransientPackage(), NAME_None, RF_Transient));
	CheckHasMeshDeformer(TEXT("With a deformer"));
	TestTrue(TEXT("The deformer runs at LOD 0"), DeformerHost->HasMeshDeformer(Component, 0));
	Component->SetMeshDeformer(nullptr);

	// Anim attribute providers read the attributes of the pose through the interface.
	TestTrue(TEXT("The actor interface reports the component's anim attributes"),
		Component->GetSkinnedMeshComponentInterface()->GetCustomAttributes() == &Component->GetCustomAttributes());

	// The advanced skeleton provider reads the pose and the rendered weights through the interface.
	const ISkinnedMeshComponent* SkinnedMeshInterface = Component->GetSkinnedMeshComponentInterface();
	TArray<FTransform> ScratchTransforms;
	const TConstArrayView<FTransform> PoseTransforms = SkinnedMeshInterface->GetPoseComponentSpaceTransforms(SkeletalMesh->GetRefSkeleton(), ScratchTransforms);
	TestTrue(TEXT("The actor interface reports the component space transforms without copying them"),
		PoseTransforms.GetData() == Component->GetComponentSpaceTransforms().GetData()
		&& PoseTransforms.Num() == Component->GetComponentSpaceTransforms().Num()
		&& ScratchTransforms.IsEmpty());
	TestTrue(TEXT("The actor interface reports the rendered skin weights"), SkinnedMeshInterface->GetSkinWeightBuffer(0) == Component->GetSkinWeightBuffer(0));
	return true;
}

namespace UE::OptimusCore::Private::Tests
{
	// A skinned mesh host that is not an actor component: no asset and no mesh object, only LODs.
	class FTestSkinnedMeshHost : public ISkinnedMeshComponent
	{
	public:
#if WITH_EDITOR
		virtual void PostAssetCompilation() override
		{
		}

		virtual void PostSkeletalHierarchyChange() override
		{
		}
#endif
		virtual USkinnedAsset* GetSkinnedAsset() const override
		{
			return nullptr;
		}

		virtual FSkeletalMeshObject* GetMeshObject() const override
		{
			return nullptr;
		}

		virtual int32 GetPredictedLODLevel() const override
		{
			return PredictedLOD;
		}

		virtual int32 GetRenderLODIndex() const override
		{
			return RenderLOD;
		}

		virtual IPrimitiveComponent* GetPrimitiveComponentInterface() override
		{
			return nullptr;
		}

		int32 PredictedLOD = 0;
		int32 RenderLOD = INDEX_NONE;
	};
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FOptimusNonComponentBindingObjectTest, "System.Plugins.DeformerGraph.ComponentSource.NonComponentObjectUsesInterface",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FOptimusNonComponentBindingObjectTest::RunTest(const FString& Parameters)
{
	using namespace UE::OptimusCore::Private::Tests;

	UTextBuffer* Host = NewObject<UTextBuffer>(GetTransientPackage(), NAME_None, RF_Transient);
	const UOptimusSkinnedMeshComponentSource* ComponentSource = GetDefault<UOptimusSkinnedMeshComponentSource>();

	// A deformer with one skeletal mesh binding, and a compute graph inside it as the deformer compiles them.
	UOptimusDeformer* Deformer = NewObject<UOptimusDeformer>(GetTransientPackage(), NAME_None, RF_Transient | RF_Transactional);
	if (!TestNotNull(TEXT("The deformer gets a primary binding"), Deformer->AddComponentBinding(nullptr)))
	{
		return false;
	}
	UOptimusComputeGraph* ComputeGraph = NewObject<UOptimusComputeGraph>(Deformer, NAME_None, RF_Transient);

	TestFalse(TEXT("Without an interface the object is not compatible"), ComponentSource->IsCompatibleBindingObject(Host));
	TestFalse(TEXT("Without an interface the graph rejects the object"), ComputeGraph->IsBindingObjectCompatible(0, *Host));
	TestEqual(TEXT("Without an interface the object LOD is 0"), ComponentSource->GetLodIndexForObject(Host), 0);

	FTestSkinnedMeshHost SkinnedHost;
	SkinnedHost.PredictedLOD = 2;
	const FComponentInterfaceImplementerHandle Handle = ISkinnedMeshComponent::AddImplementer({UTextBuffer::StaticClass(), [&SkinnedHost](UObject*) -> ISkinnedMeshComponent*
	{
		return &SkinnedHost;
	}});
	ON_SCOPE_EXIT
	{
		ISkinnedMeshComponent::RemoveImplementer(Handle);
	};

	TestTrue(TEXT("With an interface the object is compatible"), ComponentSource->IsCompatibleBindingObject(Host));
	TestTrue(TEXT("With an interface the graph accepts the object through the binding's source"), ComputeGraph->IsBindingObjectCompatible(0, *Host));
	TestEqual(TEXT("Without a render LOD the object LOD is the predicted LOD"), ComponentSource->GetLodIndexForObject(Host), 2);
	SkinnedHost.RenderLOD = 1;
	TestEqual(TEXT("The object LOD is the render LOD"), ComponentSource->GetLodIndexForObject(Host), 1);

	TArray<int32> Counts;
	TestFalse(TEXT("Without a mesh object there are no element counts"), ComponentSource->GetElementCountsForExecutionDomainForObject(UOptimusSkinnedMeshComponentSource::Domains::Vertex, Host, 1, Counts));
	TestEqual(TEXT("Without a mesh object there are no invocations"), ComponentSource->GetDefaultNumInvocationsForObject(Host, 1), 0u);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FOptimusStaleGraphBindingTest, "System.Plugins.DeformerGraph.ComponentSource.StaleGraphBindingIgnoresLiveSource",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FOptimusStaleGraphBindingTest::RunTest(const FString& Parameters)
{
	using namespace UE::OptimusCore::Private::Tests;

	UTextBuffer* Host = NewObject<UTextBuffer>(GetTransientPackage(), NAME_None, RF_Transient);
	UOptimusDeformer* Deformer = NewObject<UOptimusDeformer>(GetTransientPackage(), NAME_None, RF_Transient | RF_Transactional);
	if (!TestNotNull(TEXT("The deformer gets a primary binding"), Deformer->AddComponentBinding(nullptr)))
	{
		return false;
	}
	UOptimusComputeGraph* ComputeGraph = NewObject<UOptimusComputeGraph>(Deformer, NAME_None, RF_Transient);
	const FArrayProperty* BindingsProperty = FindFProperty<FArrayProperty>(UComputeGraph::StaticClass(), TEXT("Bindings"));
	if (!TestNotNull(TEXT("The graph has a Bindings property"), BindingsProperty))
	{
		return false;
	}
	TArray<TObjectPtr<UClass>>& CompiledBindings = *BindingsProperty->ContainerPtrToValuePtr<TArray<TObjectPtr<UClass>>>(ComputeGraph);

	FTestSkinnedMeshHost SkinnedHost;
	const FComponentInterfaceImplementerHandle Handle = ISkinnedMeshComponent::AddImplementer({UTextBuffer::StaticClass(), [&SkinnedHost](UObject*) -> ISkinnedMeshComponent*
	{
		return &SkinnedHost;
	}});
	ON_SCOPE_EXIT
	{
		ISkinnedMeshComponent::RemoveImplementer(Handle);
	};

	CompiledBindings = {USkinnedMeshComponent::StaticClass()};
	TestTrue(TEXT("A graph compiled for the class of the live source asks that source"), ComputeGraph->IsBindingObjectCompatible(0, *Host));
	CompiledBindings = {UMeshComponent::StaticClass()};
	TestTrue(TEXT("A legacy graph compiled for UMeshComponent asks the live source"), ComputeGraph->IsBindingObjectCompatible(0, *Host));

	// As if the binding this graph was compiled with was removed and a binding of another class took its index.
	CompiledBindings = {UStaticMeshComponent::StaticClass()};
	TestFalse(TEXT("A graph compiled for another class does not trust the live source"), ComputeGraph->IsBindingObjectCompatible(0, *Host));
	return true;
}

namespace
{
	struct FDeformerOutputSnapshot
	{
		FRHIBuffer* PositionRHI = nullptr;
		FRHIBuffer* TangentRHI = nullptr;
		FRHIBuffer* ColorRHI = nullptr;
		uint32 PositionValue = 0;
		uint16 TangentValue = 0;
		uint32 ColorValue = 0;
		bool bHasSourceCopyUsage = false;
		bool bReadbacksReady = false;
	};
}

static FDeformerOutputSnapshot AllocateAndReadBackDeformerOutputs(FSceneInterface* Scene, FSkeletalMeshObject* MeshObject, uint32 PositionPattern, uint16 TangentPattern, uint32 ColorPattern, bool bWritePatterns, bool bClobberPooledPositionBuffer)
{
	FDeformerOutputSnapshot Result;

	ENQUEUE_SCENE_UPDATE(OptimusDeformerOutputReadback, Scene)([Scene, MeshObject, PositionPattern, TangentPattern, ColorPattern, bWritePatterns, bClobberPooledPositionBuffer, &Result](FRHICommandListImmediate& RHICmdList)
	{
		Scene->UpdateAllPrimitiveSceneInfos(RHICmdList);
		const int32 LodIndex = MeshObject->GetLOD();
		FRDGBufferDesc PositionDesc;

		{
			FRDGBuilder GraphBuilder(RHICmdList);
			FRDGExternalAccessQueue ExternalAccessQueue;
			FRDGBuffer* PositionBuffer = FSkeletalMeshDeformerHelpers::AllocateVertexFactoryPositionBuffer(GraphBuilder, ExternalAccessQueue, MeshObject, LodIndex, TEXT("OptimusTest.Position"));
			FRDGBuffer* TangentBuffer = FSkeletalMeshDeformerHelpers::AllocateVertexFactoryTangentBuffer(GraphBuilder, ExternalAccessQueue, MeshObject, LodIndex, TEXT("OptimusTest.Tangent"));
			FRDGBuffer* ColorBuffer = FSkeletalMeshDeformerHelpers::AllocateVertexFactoryColorBuffer(GraphBuilder, ExternalAccessQueue, MeshObject, LodIndex, TEXT("OptimusTest.Color"));

			if (PositionBuffer && TangentBuffer && ColorBuffer)
			{
				PositionDesc = PositionBuffer->Desc;
				Result.bHasSourceCopyUsage =
					EnumHasAnyFlags(PositionBuffer->Desc.Usage, EBufferUsageFlags::SourceCopy) &&
					EnumHasAnyFlags(TangentBuffer->Desc.Usage, EBufferUsageFlags::SourceCopy) &&
					EnumHasAnyFlags(ColorBuffer->Desc.Usage, EBufferUsageFlags::SourceCopy);

				if (bWritePatterns)
				{
					AddClearUAVPass(GraphBuilder, GraphBuilder.CreateUAV(PositionBuffer, PF_R32_UINT), PositionPattern);
					AddClearUAVPass(GraphBuilder, GraphBuilder.CreateUAV(TangentBuffer, PF_R16G16B16A16_UINT), uint32(TangentPattern));
					AddClearUAVPass(GraphBuilder, GraphBuilder.CreateUAV(ColorBuffer, PF_R32_UINT), ColorPattern);
				}
			}

			ExternalAccessQueue.Submit(GraphBuilder);
			GraphBuilder.Execute();
		}

		if (bClobberPooledPositionBuffer && PositionDesc.GetSize() > 0)
		{
			FRDGBuilder GraphBuilder(RHICmdList);
			FRDGBuffer* Scratch = GraphBuilder.CreateBuffer(PositionDesc, TEXT("OptimusTest.PooledPositionScratch"));
			TRefCountPtr<FRDGPooledBuffer> PooledScratch = GraphBuilder.ConvertToExternalBuffer(Scratch);
			AddClearUAVPass(GraphBuilder, GraphBuilder.CreateUAV(Scratch, PF_R32_UINT), 0xdeadbeefu);
			GraphBuilder.Execute();
		}

		FRHIGPUBufferReadback PositionReadback(TEXT("OptimusTest.PositionReadback"));
		FRHIGPUBufferReadback TangentReadback(TEXT("OptimusTest.TangentReadback"));
		FRHIGPUBufferReadback ColorReadback(TEXT("OptimusTest.ColorReadback"));
		uint32 PositionSize = 0;
		uint32 TangentSize = 0;
		uint32 ColorSize = 0;

		{
			FRDGBuilder GraphBuilder(RHICmdList);
			FRDGBuffer* PositionBuffer = FSkeletalMeshDeformerHelpers::GetAllocatedPositionBuffer(GraphBuilder, MeshObject, LodIndex);
			FRDGBuffer* TangentBuffer = FSkeletalMeshDeformerHelpers::GetAllocatedTangentBuffer(GraphBuilder, MeshObject, LodIndex);
			FRDGBuffer* ColorBuffer = FSkeletalMeshDeformerHelpers::GetAllocatedColorBuffer(GraphBuilder, MeshObject, LodIndex);

			if (PositionBuffer && TangentBuffer && ColorBuffer)
			{
				Result.PositionRHI = PositionBuffer->GetRHIUnchecked();
				Result.TangentRHI = TangentBuffer->GetRHIUnchecked();
				Result.ColorRHI = ColorBuffer->GetRHIUnchecked();

				PositionSize = PositionBuffer->Desc.GetSize();
				TangentSize = TangentBuffer->Desc.GetSize();
				ColorSize = ColorBuffer->Desc.GetSize();

				AddEnqueueCopyPass(GraphBuilder, &PositionReadback, PositionBuffer, PositionSize);
				AddEnqueueCopyPass(GraphBuilder, &TangentReadback, TangentBuffer, TangentSize);
				AddEnqueueCopyPass(GraphBuilder, &ColorReadback, ColorBuffer, ColorSize);
			}

			GraphBuilder.Execute();
		}

		RHICmdList.SubmitAndBlockUntilGPUIdle();

		const bool bHasReadbackCopies = PositionSize >= sizeof(uint32) && TangentSize >= sizeof(uint16) && ColorSize >= sizeof(uint32);
		if (!bHasReadbackCopies)
		{
			return;
		}

		// Some RHIs mark a readback fence complete only when it is polled, so an idle GPU doesn't make the readback ready by itself.
		PositionReadback.Wait(RHICmdList, FRHIGPUMask::All());
		TangentReadback.Wait(RHICmdList, FRHIGPUMask::All());
		ColorReadback.Wait(RHICmdList, FRHIGPUMask::All());

		Result.bReadbacksReady = PositionReadback.IsReady() && TangentReadback.IsReady() && ColorReadback.IsReady();

		if (!Result.bReadbacksReady)
		{
			return;
		}

		if (const void* Data = PositionReadback.Lock(sizeof(uint32)))
		{
			FMemory::Memcpy(&Result.PositionValue, Data, sizeof(uint32));
		}

		PositionReadback.Unlock();

		if (const void* Data = TangentReadback.Lock(sizeof(uint16)))
		{
			FMemory::Memcpy(&Result.TangentValue, Data, sizeof(uint16));
		}

		TangentReadback.Unlock();

		if (const void* Data = ColorReadback.Lock(sizeof(uint32)))
		{
			FMemory::Memcpy(&Result.ColorValue, Data, sizeof(uint32));
		}

		ColorReadback.Unlock();
	});
	FlushRenderingCommands();

	return Result;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FOptimusSkinnedMeshOutputReadbackTest, "System.Plugins.DeformerGraph.SkinnedMeshWrite.OutputBuffersSupportReadbackCopy",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FOptimusSkinnedMeshOutputReadbackTest::RunTest(const FString& Parameters)
{
	if (!FApp::CanEverRender())
	{
		AddInfo(TEXT("Skipped: this process doesn't render."));
		return true;
	}

	USkeletalMesh* SkeletalMesh = LoadObject<USkeletalMesh>(nullptr, TEXT("/Engine/EngineMeshes/SkeletalCube.SkeletalCube"));
	if (!TestNotNull(TEXT("The engine skeletal cube loads"), SkeletalMesh))
	{
		return false;
	}

	FTestWorldWrapper WorldWrapper;
	if (!WorldWrapper.CreateTestWorld(EWorldType::Editor))
	{
		AddError(TEXT("Failed to create the test world."));
		return false;
	}

	UWorld* World = WorldWrapper.GetTestWorld();
	const uint64 SavedFrameCounter = GFrameCounter;
	TGuardValue<uint64> FrameCounterGuard(GFrameCounter, GFrameCounter);
	USkeletalMeshComponent* Component = NewObject<USkeletalMeshComponent>(World, NAME_None, RF_Transient);
	Component->SetSkeletalMeshAsset(SkeletalMesh);
	Component->RegisterComponentWithWorld(World);
	ON_SCOPE_EXIT
	{
		Component->UnregisterComponent();
		ENQUEUE_RENDER_COMMAND(RestoreFrameCounterRT)([SavedFrameCounter](FRHICommandListImmediate&)
		{
			GFrameCounterRenderThread = SavedFrameCounter;
		});
		FlushRenderingCommands();
	};

	if (!TestNotNull(TEXT("The registered component has a mesh object"), Component->MeshObject))
	{
		return false;
	}

	if (!TestFalse(TEXT("The mesh is skinned on the GPU, so it has deformed buffers"), Component->MeshObject->IsCPUSkinned()))
	{
		return false;
	}

	auto AdvanceComponentFrame = [World, Component]()
	{
		++GFrameCounter;
		ENQUEUE_RENDER_COMMAND(SyncFrameCounterRT)([CurrentFrameCounter = GFrameCounter](FRHICommandListImmediate&)
		{
			GFrameCounterRenderThread = CurrentFrameCounter;
		});
		Component->ForceMotionVector();
		World->SendAllEndOfFrameUpdates();
		FlushRenderingCommands();
	};

	AdvanceComponentFrame();

	FSceneInterface* Scene = Component->GetScene();
	FSkeletalMeshObject* MeshObject = Component->MeshObject;

	const uint32 PositionPattern = 0x3f800000u;
	const uint16 TangentPattern = 0x1234u;
	const uint32 ColorPattern = 0x11223344u;
	const bool bWritePatterns = true;
	const bool bNoWritePatterns = false;
	const bool bClobberPool = true;
	const bool bNoClobberPool = false;

	const FDeformerOutputSnapshot Frame0 = AllocateAndReadBackDeformerOutputs(Scene, MeshObject, PositionPattern, TangentPattern, ColorPattern, bWritePatterns, bNoClobberPool);
	TestTrue(TEXT("Position, tangent and color buffers carry SourceCopy usage"), Frame0.bHasSourceCopyUsage);
	TestTrue(TEXT("Position, tangent and color buffers copy to CPU readbacks"), Frame0.bReadbacksReady);
	TestEqual(TEXT("Position readback returns the written pattern"), Frame0.PositionValue, PositionPattern);
	TestEqual(TEXT("Tangent readback returns the written pattern"), Frame0.TangentValue, TangentPattern);
	TestEqual(TEXT("Color readback returns the written pattern"), Frame0.ColorValue, ColorPattern);

	const uint32 SameFramePositionPattern = 0x3fc00000u;
	const FDeformerOutputSnapshot Frame0Repeat = AllocateAndReadBackDeformerOutputs(Scene, MeshObject, SameFramePositionPattern, TangentPattern, ColorPattern, bWritePatterns, bNoClobberPool);
	TestTrue(TEXT("Same-frame buffers copy to CPU readbacks"), Frame0Repeat.bReadbacksReady);
	TestEqual(TEXT("Same-frame allocation reuses the position buffer"), Frame0Repeat.PositionRHI, Frame0.PositionRHI);
	TestEqual(TEXT("Same-frame rewrite reads back the updated position pattern"), Frame0Repeat.PositionValue, SameFramePositionPattern);

	const uint32 Frame1PositionPattern = 0x40000000u;
	const uint16 Frame1TangentPattern = 0x2345u;
	const uint32 Frame1ColorPattern = 0x22334455u;
	AdvanceComponentFrame();
	const FDeformerOutputSnapshot Frame1 = AllocateAndReadBackDeformerOutputs(Scene, MeshObject, Frame1PositionPattern, Frame1TangentPattern, Frame1ColorPattern, bWritePatterns, bClobberPool);
	TestTrue(TEXT("Second frame buffers carry SourceCopy usage"), Frame1.bHasSourceCopyUsage);
	TestTrue(TEXT("Second frame buffers copy to CPU readbacks"), Frame1.bReadbacksReady);
	TestEqual(TEXT("Second frame position readback returns the written pattern"), Frame1.PositionValue, Frame1PositionPattern);
	TestEqual(TEXT("Second frame tangent readback returns the written pattern"), Frame1.TangentValue, Frame1TangentPattern);
	TestEqual(TEXT("Second frame color readback returns the written pattern"), Frame1.ColorValue, Frame1ColorPattern);
	TestTrue(TEXT("Second frame allocates a second position buffer for ping-pong"), Frame1.PositionRHI != nullptr && Frame1.PositionRHI != Frame0.PositionRHI);
	TestEqual(TEXT("Tangent buffer is reused across frames"), Frame1.TangentRHI, Frame0.TangentRHI);
	TestEqual(TEXT("Color buffer is reused across frames"), Frame1.ColorRHI, Frame0.ColorRHI);

	AdvanceComponentFrame();
	const FDeformerOutputSnapshot Frame2 = AllocateAndReadBackDeformerOutputs(Scene, MeshObject, 0u, 0u, 0u, bNoWritePatterns, bNoClobberPool);
	TestTrue(TEXT("Third frame buffers copy to CPU readbacks"), Frame2.bReadbacksReady);
	TestEqual(TEXT("Third frame reuses the first frame's position buffer"), Frame2.PositionRHI, Frame0.PositionRHI);
	TestEqual(TEXT("Third frame position buffer keeps Frame0's data across ping-pong"), Frame2.PositionValue, SameFramePositionPattern);
	TestEqual(TEXT("Third frame keeps reusing the tangent buffer"), Frame2.TangentRHI, Frame0.TangentRHI);
	TestEqual(TEXT("Third frame keeps reusing the color buffer"), Frame2.ColorRHI, Frame0.ColorRHI);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FOptimusSkinnedMeshReadAfterWriteFlipTest, "System.Plugins.DeformerGraph.SkinnedMeshRead.ReaderSeesCurrentFrameBufferAfterWriterFlip",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FOptimusSkinnedMeshReadAfterWriteFlipTest::RunTest(const FString& Parameters)
{
	if (!FApp::CanEverRender())
	{
		AddInfo(TEXT("Skipped: this process doesn't render."));
		return true;
	}

	USkeletalMesh* SkeletalMesh = LoadObject<USkeletalMesh>(nullptr, TEXT("/Engine/EngineMeshes/SkeletalCube.SkeletalCube"));
	if (!TestNotNull(TEXT("The engine skeletal cube loads"), SkeletalMesh))
	{
		return false;
	}

	FTestWorldWrapper WorldWrapper;
	if (!WorldWrapper.CreateTestWorld(EWorldType::Editor))
	{
		AddError(TEXT("Failed to create the test world."));
		return false;
	}

	UWorld* World = WorldWrapper.GetTestWorld();
	const uint64 SavedFrameCounter = GFrameCounter;
	TGuardValue<uint64> FrameCounterGuard(GFrameCounter, GFrameCounter);
	USkeletalMeshComponent* Component = NewObject<USkeletalMeshComponent>(World, NAME_None, RF_Transient);
	Component->SetSkeletalMeshAsset(SkeletalMesh);
	// A mesh object only gets the vertex factory that MarkDeformed binds the position buffer to when its owner runs a deformer.
	Component->SetMeshDeformer(NewObject<UOptimusTestPositionDeformer>(GetTransientPackage(), NAME_None, RF_Transient));
	Component->RegisterComponentWithWorld(World);
	ON_SCOPE_EXIT
	{
		Component->UnregisterComponent();
		ENQUEUE_RENDER_COMMAND(RestoreFrameCounterRT)([SavedFrameCounter](FRHICommandListImmediate&)
		{
			GFrameCounterRenderThread = SavedFrameCounter;
		});
		FlushRenderingCommands();
	};

	if (!TestNotNull(TEXT("The registered component has a mesh object"), Component->MeshObject)
		|| !TestFalse(TEXT("The mesh is skinned on the GPU"), Component->MeshObject->IsCPUSkinned()))
	{
		return false;
	}

	World->SendAllEndOfFrameUpdates();
	FlushRenderingCommands();

	FSceneInterface* Scene = Component->GetScene();
	FSkeletalMeshObject* MeshObject = Component->MeshObject;
	const FPrimitiveComponentId ComponentId = Component->GetPrimitiveSceneId();
	ISkinnedMeshComponent* SkinnedMeshInterface = Component->GetSkinnedMeshComponentInterface();
	const UComputeGraph* DummyGraph = NewObject<UComputeGraph>(GetTransientPackage(), NAME_None, RF_Transient);

	struct FFrameResult
	{
		FRHIBuffer* ReaderRHI = nullptr;
		FRHIBuffer* WriterRHI = nullptr;
		uint32 ReadableOutputBuffers = 0;
	};

	auto AdvanceComponentFrame = [World, Component]()
	{
		++GFrameCounter;
		ENQUEUE_RENDER_COMMAND(SyncFrameCounterRT)([CurrentFrameCounter = GFrameCounter](FRHICommandListImmediate&)
		{
			GFrameCounterRenderThread = CurrentFrameCounter;
		});
		Component->ForceMotionVector();
		World->SendAllEndOfFrameUpdates();
		FlushRenderingCommands();
	};

	// Runs AllocateResources with Read before Write, then PostAllocateResources, MarkDeformed and GatherDispatchData,
	// matching FComputeGraphTaskWorker::SubmitWork for a reader allocated before a writer.
	auto RunFrame = [Scene, MeshObject, ComponentId, SkinnedMeshInterface, DummyGraph](uint32 InvocationSerial) -> FFrameResult
	{
		FFrameResult Result;
		const FOptimusGraphInvocation Invocation{ .Graph = DummyGraph, .Serial = InvocationSerial };
		FOptimusSkinnedMeshReadDataProviderProxy ReadProxy(SkinnedMeshInterface, MAX_uint64, true, ComputeTaskExecutionGroup::EndOfFrameUpdate, Invocation);

		ENQUEUE_SCENE_UPDATE(OptimusReadAfterWriteFlip, Scene)([Scene, MeshObject, ComponentId, Invocation, &ReadProxy, &Result](FRHICommandListImmediate& RHICmdList)
		{
			Scene->UpdateAllPrimitiveSceneInfos(RHICmdList);
			const int32 LodIndex = MeshObject->GetLOD();

			FRDGBuilder GraphBuilder(RHICmdList);
			FRDGExternalAccessQueue ExternalAccessQueue;
			const FComputeDataProviderRenderProxy::FAllocationData AllocationData{ 2, ExternalAccessQueue };

			ReadProxy.AllocateResources(GraphBuilder, AllocationData);
			FRDGBuffer* WriterBuffer = FSkeletalMeshDeformerHelpers::AllocateVertexFactoryPositionBuffer(
				GraphBuilder, ExternalAccessQueue, MeshObject, LodIndex, TEXT("OptimusTest.ReadAfterWriteFlip"));
			if (WriterBuffer)
			{
				AddClearUAVPass(GraphBuilder, GraphBuilder.CreateUAV(WriterBuffer, PF_R32_UINT), 0u);
				Result.WriterRHI = WriterBuffer->GetRHIUnchecked();
			}

			ReadProxy.PostAllocateResources(GraphBuilder, AllocationData);

			FOptimusSkinnedMeshTrackingExtension::MarkDeformed(
				GraphBuilder, Scene, ComponentId, MeshObject, EMeshDeformerOutputBuffer::SkinnedMeshPosition,
				ComputeTaskExecutionGroup::EndOfFrameUpdate, Invocation);

			FSkinnedMeshReadDataInterfaceParameters DispatchParams{};
			const FComputeDataProviderRenderProxy::FDispatchData DispatchData
			{
				.GraphKernelIndex = 1,
				.NumInvocations = 1,
				.bUnifiedDispatch = true,
				.ParameterStructSize = sizeof(FSkinnedMeshReadDataInterfaceParameters),
				.ParameterBufferOffset = 0,
				.ParameterBufferStride = sizeof(FSkinnedMeshReadDataInterfaceParameters),
				.ParameterBuffer = reinterpret_cast<uint8*>(&DispatchParams),
			};
			ReadProxy.GatherDispatchData(DispatchData);

			Result.ReadableOutputBuffers = DispatchParams.ReadableOutputBuffers;
			if (DispatchParams.PositionBufferSRV)
			{
				Result.ReaderRHI = DispatchParams.PositionBufferSRV->Desc.Buffer->GetRHIUnchecked();
			}

			ExternalAccessQueue.Submit(GraphBuilder);
			GraphBuilder.Execute();
		});
		FlushRenderingCommands();
		return Result;
	};

	const uint32 PositionFlag = static_cast<uint32>(EMeshDeformerOutputBuffer::SkinnedMeshPosition);

	AdvanceComponentFrame();
	const FFrameResult Frame0 = RunFrame(1);
	TestNotNull(TEXT("Frame 0 writer allocates a position buffer"), Frame0.WriterRHI);
	TestTrue(TEXT("Frame 0 dispatch marks deformed positions readable"), (Frame0.ReadableOutputBuffers & PositionFlag) != 0);
	TestEqual(TEXT("Frame 0 reader dispatches with the buffer the writer just created"), Frame0.ReaderRHI, Frame0.WriterRHI);

	AdvanceComponentFrame();
	const FFrameResult Frame1 = RunFrame(2);
	TestTrue(TEXT("Frame 1 flips to a second position buffer for motion vectors"), Frame1.WriterRHI != nullptr && Frame1.WriterRHI != Frame0.WriterRHI);
	TestTrue(TEXT("Frame 1 dispatch marks deformed positions readable"), (Frame1.ReadableOutputBuffers & PositionFlag) != 0);
	TestEqual(TEXT("Frame 1 reader dispatches with the flipped buffer the writer writes this frame"), Frame1.ReaderRHI, Frame1.WriterRHI);

	AdvanceComponentFrame();
	const FFrameResult Frame2 = RunFrame(3);
	TestEqual(TEXT("Frame 2 flips back to frame 0's position buffer"), Frame2.WriterRHI, Frame0.WriterRHI);
	TestTrue(TEXT("Frame 2 dispatch marks deformed positions readable"), (Frame2.ReadableOutputBuffers & PositionFlag) != 0);
	TestEqual(TEXT("Frame 2 reader dispatches with the flipped buffer the writer writes this frame"), Frame2.ReaderRHI, Frame2.WriterRHI);
	return true;
}

// Two Control Rig "Add Deformer" nodes that use the same deformer asset give two deformer instances on one mesh.
// Both run the asset's compute graphs, so their invocations share the graph and differ only by serial.
// The second instance must read the positions the first one wrote; otherwise it reads the static (bind pose) positions.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FOptimusSkinnedMeshReadSameGraphSecondInstanceTest, "System.Plugins.DeformerGraph.SkinnedMeshRead.SecondInstanceOfSameGraphReadsFirstInstanceOutput",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FOptimusSkinnedMeshReadSameGraphSecondInstanceTest::RunTest(const FString& Parameters)
{
	if (!FApp::CanEverRender())
	{
		AddInfo(TEXT("Skipped: this process doesn't render."));
		return true;
	}

	USkeletalMesh* SkeletalMesh = LoadObject<USkeletalMesh>(nullptr, TEXT("/Engine/EngineMeshes/SkeletalCube.SkeletalCube"));
	if (!TestNotNull(TEXT("The engine skeletal cube loads"), SkeletalMesh))
	{
		return false;
	}

	FTestWorldWrapper WorldWrapper;
	if (!WorldWrapper.CreateTestWorld(EWorldType::Editor))
	{
		AddError(TEXT("Failed to create the test world."));
		return false;
	}

	UWorld* World = WorldWrapper.GetTestWorld();
	const uint64 SavedFrameCounter = GFrameCounter;
	TGuardValue<uint64> FrameCounterGuard(GFrameCounter, GFrameCounter);
	USkeletalMeshComponent* Component = NewObject<USkeletalMeshComponent>(World, NAME_None, RF_Transient);
	Component->SetSkeletalMeshAsset(SkeletalMesh);
	Component->SetMeshDeformer(NewObject<UOptimusTestPositionDeformer>(GetTransientPackage(), NAME_None, RF_Transient));
	Component->RegisterComponentWithWorld(World);
	ON_SCOPE_EXIT
	{
		Component->UnregisterComponent();
		ENQUEUE_RENDER_COMMAND(RestoreFrameCounterRT)([SavedFrameCounter](FRHICommandListImmediate&)
		{
			GFrameCounterRenderThread = SavedFrameCounter;
		});
		FlushRenderingCommands();
	};

	if (!TestNotNull(TEXT("The registered component has a mesh object"), Component->MeshObject)
		|| !TestFalse(TEXT("The mesh is skinned on the GPU"), Component->MeshObject->IsCPUSkinned()))
	{
		return false;
	}

	World->SendAllEndOfFrameUpdates();
	FlushRenderingCommands();

	FSceneInterface* Scene = Component->GetScene();
	FSkeletalMeshObject* MeshObject = Component->MeshObject;
	const FPrimitiveComponentId ComponentId = Component->GetPrimitiveSceneId();
	ISkinnedMeshComponent* SkinnedMeshInterface = Component->GetSkinnedMeshComponentInterface();
	const UComputeGraph* SharedGraph = NewObject<UComputeGraph>(GetTransientPackage(), NAME_None, RF_Transient);
	const UComputeGraph* OtherGraph = NewObject<UComputeGraph>(GetTransientPackage(), NAME_None, RF_Transient);
	const UOptimusDeformerInstance* FirstInstance = NewObject<UOptimusDeformerInstance>(GetTransientPackage(), NAME_None, RF_Transient);
	const UOptimusDeformerInstance* SecondInstance = NewObject<UOptimusDeformerInstance>(GetTransientPackage(), NAME_None, RF_Transient);

	struct FFrameResult
	{
		bool bReadsWriterBuffer = false;
		uint32 ReadableOutputBuffers = 0;
	};

	auto AdvanceComponentFrame = [World, Component]()
	{
		++GFrameCounter;
		ENQUEUE_RENDER_COMMAND(SyncFrameCounterRT)([CurrentFrameCounter = GFrameCounter](FRHICommandListImmediate&)
		{
			GFrameCounterRenderThread = CurrentFrameCounter;
		});
		Component->ForceMotionVector();
		World->SendAllEndOfFrameUpdates();
		FlushRenderingCommands();
	};

	// The first instance writes the positions, then the second instance's skinned mesh read gathers its dispatch data,
	// in the order FComputeGraphTaskWorker::SubmitWork runs them for two graphs sorted one after the other.
	// ReaderKernelOutputs are the buffers that the kernel the read is gathered for writes itself.
	auto RunFrame = [Scene, MeshObject, ComponentId, SkinnedMeshInterface](
		FOptimusGraphInvocation Writer, FOptimusGraphInvocation Reader, EMeshDeformerOutputBuffer ReaderKernelOutputs = EMeshDeformerOutputBuffer::None) -> FFrameResult
	{
		FFrameResult Result;
		FOptimusSkinnedMeshReadDataProviderProxy ReadProxy(SkinnedMeshInterface, MAX_uint64, true, ComputeTaskExecutionGroup::EndOfFrameUpdate, Reader);

		ENQUEUE_SCENE_UPDATE(OptimusSameGraphSecondInstance, Scene)([Scene, MeshObject, ComponentId, Writer, ReaderKernelOutputs, &ReadProxy, &Result](FRHICommandListImmediate& RHICmdList)
		{
			Scene->UpdateAllPrimitiveSceneInfos(RHICmdList);
			const int32 LodIndex = MeshObject->GetLOD();

			FRDGBuilder GraphBuilder(RHICmdList);
			FRDGExternalAccessQueue ExternalAccessQueue;
			const FComputeDataProviderRenderProxy::FAllocationData AllocationData{ 2, ExternalAccessQueue };

			FRDGBuffer* WriterBuffer = FSkeletalMeshDeformerHelpers::AllocateVertexFactoryPositionBuffer(
				GraphBuilder, ExternalAccessQueue, MeshObject, LodIndex, TEXT("OptimusTest.SameGraphSecondInstance"));
			if (WriterBuffer)
			{
				AddClearUAVPass(GraphBuilder, GraphBuilder.CreateUAV(WriterBuffer, PF_R32_UINT), 0u);
			}
			FOptimusSkinnedMeshTrackingExtension::MarkDeformed(
				GraphBuilder, Scene, ComponentId, MeshObject, EMeshDeformerOutputBuffer::SkinnedMeshPosition,
				ComputeTaskExecutionGroup::EndOfFrameUpdate, Writer);

			ReadProxy.AllocateResources(GraphBuilder, AllocationData);
			ReadProxy.PostAllocateResources(GraphBuilder, AllocationData);

			FSkinnedMeshReadDataInterfaceParameters DispatchParams{};
			const FComputeDataProviderRenderProxy::FDispatchData DispatchData
			{
				.GraphKernelIndex = 0,
				.NumInvocations = 1,
				.bUnifiedDispatch = true,
				.ParameterStructSize = sizeof(FSkinnedMeshReadDataInterfaceParameters),
				.ParameterBufferOffset = 0,
				.ParameterBufferStride = sizeof(FSkinnedMeshReadDataInterfaceParameters),
				.ParameterBuffer = reinterpret_cast<uint8*>(&DispatchParams),
			};
			FOptimusSkinnedMeshTrackingExtension::BeginKernelWrite(Scene, ComponentId, ReaderKernelOutputs);
			ReadProxy.GatherDispatchData(DispatchData);
			FOptimusSkinnedMeshTrackingExtension::EndKernelWrite(Scene, ComponentId);

			Result.ReadableOutputBuffers = DispatchParams.ReadableOutputBuffers;
			if (DispatchParams.PositionBufferSRV)
			{
				// A snapshot is only allocated when the graph executes, so the RDG buffers are compared and not their RHI buffers.
				Result.bReadsWriterBuffer = DispatchParams.PositionBufferSRV->Desc.Buffer == WriterBuffer;
			}

			ExternalAccessQueue.Submit(GraphBuilder);
			GraphBuilder.Execute();
		});
		FlushRenderingCommands();
		return Result;
	};

	const uint32 PositionFlag = static_cast<uint32>(EMeshDeformerOutputBuffer::SkinnedMeshPosition);

	// Control: a different graph after the writer reads its positions.
	AdvanceComponentFrame();
	const FFrameResult OtherGraphFrame = RunFrame({ .Graph = SharedGraph, .Serial = 1, .Instance = FirstInstance }, { .Graph = OtherGraph, .Serial = 2, .Instance = SecondInstance });
	TestTrue(TEXT("Another graph reads the positions the first instance wrote"), (OtherGraphFrame.ReadableOutputBuffers & PositionFlag) != 0);
	TestTrue(TEXT("Another graph binds the buffer the first instance wrote"), OtherGraphFrame.bReadsWriterBuffer);

	// Control: the same graph with the same serial, as two instances had while their per-instance serials were in step (before CL 61482958).
	AdvanceComponentFrame();
	const FFrameResult SameSerialFrame = RunFrame({ .Graph = SharedGraph, .Serial = 3, .Instance = FirstInstance }, { .Graph = SharedGraph, .Serial = 3, .Instance = FirstInstance });
	TestTrue(TEXT("The same graph with the same serial reads the positions"), (SameSerialFrame.ReadableOutputBuffers & PositionFlag) != 0);

	// Control: the same instance dispatching the graph again must not read its own earlier output.
	AdvanceComponentFrame();
	const FFrameResult RepeatFrame = RunFrame({ .Graph = SharedGraph, .Serial = 4, .Instance = FirstInstance }, { .Graph = SharedGraph, .Serial = 5, .Instance = FirstInstance });
	TestTrue(TEXT("A repeated dispatch of the same instance doesn't read its own earlier output"), (RepeatFrame.ReadableOutputBuffers & PositionFlag) == 0);

	// Repro: the second instance of the same graph, with the next serial that UOptimusDeformerInstance::EnqueueWork gives it.
	AdvanceComponentFrame();
	const FFrameResult SecondInstanceFrame = RunFrame({ .Graph = SharedGraph, .Serial = 6, .Instance = FirstInstance }, { .Graph = SharedGraph, .Serial = 7, .Instance = SecondInstance });
	TestTrue(TEXT("The second instance of the same graph reads the positions the first instance wrote"), (SecondInstanceFrame.ReadableOutputBuffers & PositionFlag) != 0);
	TestTrue(TEXT("The second instance of the same graph binds the buffer the first instance wrote"), SecondInstanceFrame.bReadsWriterBuffer);

	// A lattice deformer stacked on another one reads and writes the positions in one kernel.
	// The read must still see the first instance's positions, but from a copy: the kernel has the buffer itself as UAV.
	AdvanceComponentFrame();
	const FFrameResult InPlaceFrame = RunFrame(
		{ .Graph = SharedGraph, .Serial = 8, .Instance = FirstInstance }, { .Graph = SharedGraph, .Serial = 9, .Instance = SecondInstance },
		EMeshDeformerOutputBuffer::SkinnedMeshPosition);
	TestTrue(TEXT("A kernel that also writes the positions reads the positions the first instance wrote"), (InPlaceFrame.ReadableOutputBuffers & PositionFlag) != 0);
	TestFalse(TEXT("A kernel that also writes the positions doesn't bind the buffer it writes"), InPlaceFrame.bReadsWriterBuffer);

	// The copy is only for the buffers the kernel writes.
	AdvanceComponentFrame();
	const FFrameResult OtherBufferFrame = RunFrame(
		{ .Graph = SharedGraph, .Serial = 10, .Instance = FirstInstance }, { .Graph = SharedGraph, .Serial = 11, .Instance = SecondInstance },
		EMeshDeformerOutputBuffer::SkinnedMeshTangents);
	TestTrue(TEXT("A kernel that writes only the tangents binds the position buffer the first instance wrote"), OtherBufferFrame.bReadsWriterBuffer);
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
