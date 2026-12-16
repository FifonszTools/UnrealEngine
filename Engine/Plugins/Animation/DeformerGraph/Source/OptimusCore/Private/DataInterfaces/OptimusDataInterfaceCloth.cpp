// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "OptimusDataInterfaceCloth.h"

#include "Components/SkeletalMeshComponent.h"
#include "ComputeFramework/ComputeKernelPermutationVector.h"
#include "ComputeFramework/ShaderParamTypeDefinition.h"
#include "GPUSkinVertexFactory.h"
#include "ShaderParameterMetadataBuilder.h"
#include "OptimusDataDomain.h"
#include "OptimusHostInterfaces.h"
#include "Rendering/SkeletalMeshLODRenderData.h"
#include "Rendering/SkeletalMeshRenderData.h"
#include "SceneInterface.h"
#include "ShaderCompilerCore.h"
#include "SkeletalMeshDeformerHelpers.h"
#include "SkeletalRenderPublic.h"
#include "SkinningSceneExtensionInterface.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(OptimusDataInterfaceCloth)

FString UOptimusClothDataInterface::GetDisplayName() const
{
	return TEXT("Cloth");
}

TArray<FOptimusCDIPinDefinition> UOptimusClothDataInterface::GetPinDefinitions() const
{
	TArray<FOptimusCDIPinDefinition> Defs;
	Defs.Add({ "ClothToLocal", "ReadClothToLocal" });
	Defs.Add({ "ClothWeight", "ReadClothWeight", Optimus::DomainName::Vertex, "ReadNumVertices" });
	Defs.Add({ "ClothPosition", "ReadClothPosition", Optimus::DomainName::Vertex, "ReadNumVertices" });
	Defs.Add({ "ClothTangentX", "ReadClothTangentX", Optimus::DomainName::Vertex, "ReadNumVertices" });
	Defs.Add({ "ClothTangentZ", "ReadClothTangentZ", Optimus::DomainName::Vertex, "ReadNumVertices" });
	return Defs;
}


TSubclassOf<UActorComponent> UOptimusClothDataInterface::GetRequiredComponentClass() const
{
	return USkinnedMeshComponent::StaticClass();
}


void UOptimusClothDataInterface::GetSupportedInputs(TArray<FShaderFunctionDefinition>& OutFunctions) const
{
	OutFunctions.AddDefaulted_GetRef()
		.SetName(TEXT("ReadNumVertices"))
		.AddReturnType(EShaderFundamentalType::Uint);

	OutFunctions.AddDefaulted_GetRef()
		.SetName(TEXT("ReadClothToLocal"))
		.AddReturnType(EShaderFundamentalType::Float, 4, 4);

	OutFunctions.AddDefaulted_GetRef()
		.SetName(TEXT("ReadClothWeight"))
		.AddReturnType(EShaderFundamentalType::Float)
		.AddParam(EShaderFundamentalType::Uint);

	OutFunctions.AddDefaulted_GetRef()
		.SetName(TEXT("ReadClothPosition"))
		.AddReturnType(EShaderFundamentalType::Float, 3)
		.AddParam(EShaderFundamentalType::Uint);

	OutFunctions.AddDefaulted_GetRef()
		.SetName(TEXT("ReadClothTangentX"))
		.AddReturnType(EShaderFundamentalType::Float, 3)
		.AddParam(EShaderFundamentalType::Uint);

	OutFunctions.AddDefaulted_GetRef()
		.SetName(TEXT("ReadClothTangentZ"))
		.AddReturnType(EShaderFundamentalType::Float, 3)
		.AddParam(EShaderFundamentalType::Uint);
}

BEGIN_SHADER_PARAMETER_STRUCT(FClothDataInterfaceParameters, )
	SHADER_PARAMETER(uint32, NumVertices)
	SHADER_PARAMETER(uint32, BaseVertexIndex)
	SHADER_PARAMETER(uint32, InputStreamStart)
	SHADER_PARAMETER(uint32, NumInfluencesPerVertex)
	SHADER_PARAMETER(uint32, ClothPoseOffset)
	SHADER_PARAMETER(float, ClothBlendWeight)
	SHADER_PARAMETER(FVector3f, MeshScale)
	SHADER_PARAMETER(FMatrix44f, ClothToLocal)
	SHADER_PARAMETER_SRV(Buffer<float4>, ClothBuffer)
	SHADER_PARAMETER_SRV(Buffer<float2>, ClothPositionsAndNormalsBuffer)
END_SHADER_PARAMETER_STRUCT()

void UOptimusClothDataInterface::GetShaderParameters(TCHAR const* UID, FShaderParametersMetadataBuilder& InOutBuilder, FShaderParametersMetadataAllocations& InOutAllocations) const
{
	InOutBuilder.AddNestedStruct<FClothDataInterfaceParameters>(UID);
}

void UOptimusClothDataInterface::GetPermutations(FComputeKernelPermutationVector& OutPermutationVector) const
{
	OutPermutationVector.AddPermutation(TEXT("ENABLE_DEFORMER_CLOTH"), 2);
}

TCHAR const* UOptimusClothDataInterface::TemplateFilePath = TEXT("/Plugin/Optimus/Private/DataInterfaceCloth.ush");

TCHAR const* UOptimusClothDataInterface::GetShaderVirtualPath() const
{
	return TemplateFilePath;
}

void UOptimusClothDataInterface::GetShaderHash(FString& InOutKey) const
{
	GetShaderFileHashPlatformInvariant(TemplateFilePath).AppendString(InOutKey);
}

void UOptimusClothDataInterface::GetHLSL(FString& OutHLSL, FString const& InDataInterfaceName) const
{
	TMap<FString, FStringFormatArg> TemplateArgs =
	{
		{ TEXT("DataInterfaceName"), InDataInterfaceName },
	};

	FString TemplateFile;
	LoadShaderSourceFile(TemplateFilePath, EShaderPlatform::SP_PCD3D_SM5, &TemplateFile, nullptr);
	OutHLSL += FString::Format(*TemplateFile, TemplateArgs);
}

UComputeDataProvider* UOptimusClothDataInterface::CreateDataProvider(TObjectPtr<UObject> InBinding, uint64 InInputMask, uint64 InOutputMask) const
{
	UOptimusClothDataProvider* Provider = NewObject<UOptimusClothDataProvider>();
	Provider->SkinnedMesh = InBinding;
	return Provider;
}


FComputeDataProviderRenderProxy* UOptimusClothDataProvider::GetRenderProxy()
{
	return new FOptimusClothDataProviderProxy(SkinnedMesh.Get());
}


FOptimusClothDataProviderProxy::FOptimusClothDataProviderProxy(UObject* InBindingObject)
{
	const ISkinnedMeshComponent* SkinnedMeshComponent = Optimus::GetSkinnedMesh(InBindingObject);
	const IPrimitiveComponent* PrimitiveComponent = SkinnedMeshComponent ? SkinnedMeshComponent->GetPrimitiveComponentInterface() : nullptr;
	if (PrimitiveComponent != nullptr && PrimitiveComponent->IsRegistered())
	{
		SceneInterface = PrimitiveComponent->GetScene();
		ComponentId = PrimitiveComponent->GetPrimitiveSceneId();
		FrameNumber = SceneInterface != nullptr ? SceneInterface->GetFrameNumber() + 1 : 0; // +1 matches the logic for FrameNumberToPrepare in FSkeletalMeshObjectGPUSkin::Update()

		MeshScale = (FVector3f)PrimitiveComponent->GetTransform().GetScale3D();

		// Hosts without a cloth blend weight use the full simulation.
		// TODO: Read the blend weight the renderer uses for the cloth and remove this cast.
		if (const USkeletalMeshComponent* SkeletalMeshComponent = Cast<USkeletalMeshComponent>(InBindingObject))
		{
			ClothBlendWeight = SkeletalMeshComponent->ClothBlendWeight;
		}
	}
}

bool FOptimusClothDataProviderProxy::IsValid(FValidationData const& InValidationData) const
{
	if (InValidationData.ParameterStructSize != sizeof(FParameters))
	{
		return false;
	}

	FSkeletalMeshObject* SkeletalMeshObject = FSkeletalMeshDeformerHelpers::GetSkeletalMeshObject(SceneInterface, ComponentId);
	if (!SkeletalMeshObject)
	{
		return false;
	}
	if (SkeletalMeshObject->GetSkeletalMeshRenderData().LODRenderData[SkeletalMeshObject->GetLOD()].RenderSections.Num() != InValidationData.NumInvocations)
	{
		return false;
	}

	return true;
}

namespace OptimusClothDataInterface
{
	struct FSectionClothInputs
	{
		FSkeletalMeshDeformerHelpers::FClothBuffers Buffers;
		uint32 PoseOffset = 0;

		bool IsValid() const
		{
			return Buffers.ClothInfluenceBuffer != nullptr && Buffers.ClothSimulatedPositionAndNormalBuffer != nullptr;
		}
	};

	using FSectionClothInputArray = TArray<FSectionClothInputs, TInlineAllocator<8>>;

	/** The skinning scene extension produces the simulated poses of mesh objects with scene deformation inputs; the mesh object produces all others. */
	FSectionClothInputArray GetSectionClothInputs(FSceneInterface* Scene, const FSkeletalMeshObject* MeshObject, int32 LodIndex, int32 NumSections, uint32 FrameNumber)
	{
		ISkinningSceneExtension* SkinningSceneExtension = Scene ? Scene->GetSkinningSceneExtension() : nullptr;
		FGPUSkinSceneDeformationInputs SceneInputs;
		TArray<FGPUSkinSceneClothPose> SceneClothPoses;
		const bool bHasSceneInputs = SkinningSceneExtension && SkinningSceneExtension->GetSceneDeformationInputs(*MeshObject, SceneInputs, SceneClothPoses);

		FSectionClothInputArray SectionInputs;
		SectionInputs.SetNum(NumSections);
		for (int32 SectionIndex = 0; SectionIndex < NumSections; ++SectionIndex)
		{
			constexpr bool bPreviousFrame = false;
			FSectionClothInputs& Inputs = SectionInputs[SectionIndex];
			Inputs.Buffers = FSkeletalMeshDeformerHelpers::GetClothBuffersForReading(MeshObject, LodIndex, SectionIndex, FrameNumber, bPreviousFrame);

			if (!bHasSceneInputs || !SceneInputs.ClothPoses.IsValidIndex(SectionIndex))
			{
				continue;
			}

			const FGPUSkinSceneClothPose& ScenePose = SceneInputs.ClothPoses[SectionIndex];
			Inputs.Buffers.ClothSimulatedPositionAndNormalBuffer = ScenePose.View;
			Inputs.Buffers.ClothToLocal = ScenePose.ClothToLocal;
			Inputs.PoseOffset = ScenePose.CurrentOffset;
		}

		return SectionInputs;
	}
}

struct FClothDataInterfacePermutationIds
{
	uint32 EnableDeformerCloth = 0;

	FClothDataInterfacePermutationIds(FComputeKernelPermutationVector const& PermutationVector)
	{
		{
			static FString Name(TEXT("ENABLE_DEFORMER_CLOTH"));
			static uint32 Hash = GetTypeHash(Name);
			EnableDeformerCloth = PermutationVector.GetPermutationBits(Name, Hash, 1);
		}
	}
};

void FOptimusClothDataProviderProxy::GatherPermutations(FPermutationData& InOutPermutationData) const
{
	FSkeletalMeshObject* SkeletalMeshObject = FSkeletalMeshDeformerHelpers::GetSkeletalMeshObject(SceneInterface, ComponentId);
	const int32 LodIndex = SkeletalMeshObject->GetLOD();
	FSkeletalMeshRenderData const& SkeletalMeshRenderData = SkeletalMeshObject->GetSkeletalMeshRenderData();
	FSkeletalMeshLODRenderData const* LodRenderData = &SkeletalMeshRenderData.LODRenderData[LodIndex];

	const OptimusClothDataInterface::FSectionClothInputArray SectionInputs = OptimusClothDataInterface::GetSectionClothInputs(SceneInterface, SkeletalMeshObject, LodIndex, InOutPermutationData.NumInvocations, FrameNumber);

	FClothDataInterfacePermutationIds PermutationIds(InOutPermutationData.PermutationVector);
	for (int32 InvocationIndex = 0; InvocationIndex < InOutPermutationData.NumInvocations; ++InvocationIndex)
	{
		const bool bValidCloth = SectionInputs[InvocationIndex].IsValid();
		InOutPermutationData.PermutationIds[InvocationIndex] |= (bValidCloth ? PermutationIds.EnableDeformerCloth : 0);
	}
}

void FOptimusClothDataProviderProxy::GatherDispatchData(FDispatchData const& InDispatchData)
{
	FSkeletalMeshObject* SkeletalMeshObject = FSkeletalMeshDeformerHelpers::GetSkeletalMeshObject(SceneInterface, ComponentId);
	const int32 LodIndex = SkeletalMeshObject->GetLOD();
	FSkeletalMeshRenderData const& SkeletalMeshRenderData = SkeletalMeshObject->GetSkeletalMeshRenderData();
	FSkeletalMeshLODRenderData const* LodRenderData = &SkeletalMeshRenderData.LODRenderData[LodIndex];

	FRHIShaderResourceView* NullSRVBinding = GWhiteVertexBufferWithSRV->ShaderResourceViewRHI.GetReference();

	const TStridedView<FParameters> ParameterArray = MakeStridedParameterView<FParameters>(InDispatchData);
	const OptimusClothDataInterface::FSectionClothInputArray SectionInputs = OptimusClothDataInterface::GetSectionClothInputs(SceneInterface, SkeletalMeshObject, LodIndex, ParameterArray.Num(), FrameNumber);

	for (int32 InvocationIndex = 0; InvocationIndex < ParameterArray.Num(); ++InvocationIndex)
	{
		FSkelMeshRenderSection const& RenderSection = LodRenderData->RenderSections[InvocationIndex];

		const uint32 NumWrapDeformerWeights = RenderSection.ClothMappingDataLODs.Num() > 0 ? RenderSection.ClothMappingDataLODs[0].Num() : 0;
		const bool bMultipleWrapDeformerInfluences = RenderSection.NumVertices < NumWrapDeformerWeights;
		const int32 NumClothInfluencesPerVertex = bMultipleWrapDeformerInfluences ? 5 : 1; // From ClothingMeshUtils.cpp. Could make this a permutation like with skin cache.

		const OptimusClothDataInterface::FSectionClothInputs& Inputs = SectionInputs[InvocationIndex];
		const FSkeletalMeshDeformerHelpers::FClothBuffers& ClothBuffers = Inputs.Buffers;
		const bool bValidCloth = Inputs.IsValid();

		FParameters& Parameters = ParameterArray[InvocationIndex];
		Parameters.NumVertices = LodRenderData->GetNumVertices();
		Parameters.BaseVertexIndex = RenderSection.BaseVertexIndex;
		Parameters.InputStreamStart = ClothBuffers.ClothInfluenceBufferOffset;
		Parameters.ClothBlendWeight = bValidCloth ? ClothBlendWeight : 0.f;
		Parameters.MeshScale = bValidCloth ? MeshScale : FVector3f::OneVector;
		Parameters.NumInfluencesPerVertex = bValidCloth ? NumClothInfluencesPerVertex : 0;
		Parameters.ClothPoseOffset = bValidCloth ? Inputs.PoseOffset : 0;
		Parameters.ClothToLocal = ClothBuffers.ClothToLocal;
		Parameters.ClothBuffer = bValidCloth ? ClothBuffers.ClothInfluenceBuffer : NullSRVBinding;
		Parameters.ClothPositionsAndNormalsBuffer = bValidCloth ? ClothBuffers.ClothSimulatedPositionAndNormalBuffer : NullSRVBinding;
	}
}
