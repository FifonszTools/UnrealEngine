// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

// Mobile scalable local-light rendering: the medium/far instanced tiers (near is drawn by MobileDeferredShadingPass).

#include "MobileLightRendering.h"
#include "Algo/Partition.h"
#include "ScenePrivate.h"
#include "SceneView.h"
#include "SceneManagement.h"
#include "Lights/LightSceneProxy.h"
#include "LightRendering.h"
#include "MobileBasePassRendering.h"
#include "PostProcess/SceneRenderTargets.h"
#include "MeshPassProcessor.h"
#include "PSOPrecache.h"
#include "PSOPrecacheValidation.h"
#include "SceneTexturesConfig.h"
#include "ProfilingDebugging/RealtimeGPUProfiler.h"
#include "PipelineStateCache.h"
#include "RHIResourceUtils.h"
#include "RHIStaticStates.h"
#include "RenderUtils.h"
#include "DataDrivenShaderPlatformInfo.h"
#include "ShaderParameterStruct.h"
#include "GlobalShader.h"

#if !(UE_BUILD_SHIPPING)
static TAutoConsoleVariable<int32> CVarMobileVisualizeLightShape(
	TEXT("r.Mobile.VisualizeLightShape"),
	0,
	TEXT("Overlay each mobile deferred local/simple light bounding volume as wireframe, colored by the tier (green = near/full shader, amber = medium, blue = far).\n"),
	ECVF_RenderThreadSafe);

bool IsMobileVisualizeLightShapeEnabled()
{
	return CVarMobileVisualizeLightShape.GetValueOnRenderThread() != 0;
}
#else
bool IsMobileVisualizeLightShapeEnabled()
{
	return false;
}
#endif

static const FVector3f GMobileLightTierColorNear(0.0f, 1.0f, 0.0f);   // green
static const FVector3f GMobileLightTierColorMedium(1.0f, 0.6f, 0.0f); // amber
static const FVector3f GMobileLightTierColorFar(0.0f, 0.4f, 1.0f);    // blue

static int32 GMobileScalableLocalLights = 0;
static FAutoConsoleVariableRef CVarMobileScalableLocalLights(
	TEXT("r.Mobile.ScalableLocalLights"),
	GMobileScalableLocalLights,
	TEXT("Scale the cost of mobile deferred local lights by distance and screen size.\n")
	TEXT(" 0: off - every local light is drawn as an individual volume with the full pixel shader (default).\n")
	TEXT(" 1: on - distant simple lights are batched into instanced draws with cheaper shaders."),
	ECVF_RenderThreadSafe | ECVF_Scalability);

static float GMobileScalableLocalLightsNearDistance = 2000.0f;
static FAutoConsoleVariableRef CVarMobileScalableLocalLightsNearDistance(
	TEXT("r.Mobile.ScalableLocalLights.NearDistance"),
	GMobileScalableLocalLightsNearDistance,
	TEXT("Local lights whose center is within this distance (world units) of the camera always stay in the Near tier. 0 disables."),
	ECVF_RenderThreadSafe | ECVF_Scalability);

static float GMobileScalableLocalLightsMediumScreenRadius = 0.15f;
static FAutoConsoleVariableRef CVarMobileScalableLocalLightsMediumScreenRadius(
	TEXT("r.Mobile.ScalableLocalLights.MediumScreenRadius"),
	GMobileScalableLocalLightsMediumScreenRadius,
	TEXT("A light whose projected screen radius (LOD screen-size metric, viewport fraction) is above this stays Near regardless of distance."),
	ECVF_RenderThreadSafe | ECVF_Scalability);

static float GMobileScalableLocalLightsFarScreenRadius = 0.08f;
static FAutoConsoleVariableRef CVarMobileScalableLocalLightsFarScreenRadius(
	TEXT("r.Mobile.ScalableLocalLights.FarScreenRadius"),
	GMobileScalableLocalLightsFarScreenRadius,
	TEXT("A light whose projected screen radius (LOD screen-size metric, viewport fraction) drops below this, is demoted to the Far tier."),
	ECVF_RenderThreadSafe | ECVF_Scalability);

static float GMobileScalableLocalLightsFeatureFadeFraction = 0.25f;
static FAutoConsoleVariableRef CVarMobileScalableLocalLightsFeatureFadeFraction(
	TEXT("r.Mobile.ScalableLocalLights.FeatureFadeFraction"),
	GMobileScalableLocalLightsFeatureFadeFraction,
	TEXT("Width of the fade band above each tier threshold, as a fraction of that threshold, over which a light fades out the features the next cheaper tier lacks. ")
	TEXT("Near fades its IES profile, light function and area shape, medium fades specular. 0 disables the fade."),
	ECVF_RenderThreadSafe | ECVF_Scalability);

static float GMobileScalableLocalLightsMinPerceptibleLuminance = 0.05f;
static FAutoConsoleVariableRef CVarMobileScalableLocalLightsMinPerceptibleLuminance(
	TEXT("r.Mobile.ScalableLocalLights.MinPerceptibleLuminance"),
	GMobileScalableLocalLightsMinPerceptibleLuminance,
	TEXT("Volume-tightening perceptible-luminance floor for instanced local lights (Medium and Far). 0 disables."),
	ECVF_RenderThreadSafe | ECVF_Scalability);

static int32 GMobileScalableLocalLightsForceTier = -1;
static FAutoConsoleVariableRef CVarMobileScalableLocalLightsForceTier(
	TEXT("r.Mobile.ScalableLocalLights.ForceTier"),
	GMobileScalableLocalLightsForceTier,
	TEXT("Force a specfic tier for all lights."),
	ECVF_RenderThreadSafe | ECVF_Scalability);

// Medium point tier: subdivided octahedron (frequency 3 -> 38 verts / 72 tris), tighter than a UV sphere for the tri count.
static constexpr int32 GOctasphereFrequency = 3;

static void GenerateOctasphere(int32 Frequency, TArray<FVector4f>& OutVerts, TArray<uint16>& OutIndices)
{
	OutVerts.Reset();
	OutIndices.Reset();

	const int32 N = FMath::Max(Frequency, 1);

	static const FVector3f BaseVerts[6] =
	{
		{ 1.0f, 0.0f, 0.0f}, {-1.0f, 0.0f, 0.0f},
		{ 0.0f, 1.0f, 0.0f}, { 0.0f,-1.0f, 0.0f},
		{ 0.0f, 0.0f, 1.0f}, { 0.0f, 0.0f,-1.0f}
	};
	static const int32 BaseFaces[8][3] =
	{
		{4,0,2},{4,2,1},{4,1,3},{4,3,0},
		{5,2,0},{5,1,2},{5,3,1},{5,0,3}
	};

	// De-dup shared edge/corner verts by quantized position.
	TMap<FIntVector, int32> VertexCache;
	auto AddVertex = [&VertexCache, &OutVerts](const FVector3f& Position) -> int32
	{
		const FVector3f P = Position.GetSafeNormal();
		const FIntVector Key(FMath::RoundToInt(P.X * 100000.0f), FMath::RoundToInt(P.Y * 100000.0f), FMath::RoundToInt(P.Z * 100000.0f));
		if (const int32* Found = VertexCache.Find(Key))
		{
			return *Found;
		}
		const int32 Index = OutVerts.Add(FVector4f(P, 1.0f));
		VertexCache.Add(Key, Index);
		return Index;
	};

	for (int32 f = 0; f < 8; ++f)
	{
		const FVector3f& A = BaseVerts[BaseFaces[f][0]];
		const FVector3f& B = BaseVerts[BaseFaces[f][1]];
		const FVector3f& C = BaseVerts[BaseFaces[f][2]];

		// Barycentric grid: row i has (i+1) points; P(i,j) weights A:(N-i), B:(i-j), C:j.
		TArray<int32> Grid;
		Grid.Reserve((N + 1) * (N + 2) / 2);
		for (int32 i = 0; i <= N; ++i)
		{
			for (int32 j = 0; j <= i; ++j)
			{
				const FVector3f Position = A * (float)(N - i) + B * (float)(i - j) + C * (float)j;
				Grid.Add(AddVertex(Position));
			}
		}

		auto GridIndex = [](int32 i, int32 j) { return i * (i + 1) / 2 + j; };
		for (int32 i = 0; i < N; ++i)
		{
			for (int32 j = 0; j <= i; ++j)
			{
				OutIndices.Add((uint16)Grid[GridIndex(i, j)]);
				OutIndices.Add((uint16)Grid[GridIndex(i + 1, j)]);
				OutIndices.Add((uint16)Grid[GridIndex(i + 1, j + 1)]);
			}
			for (int32 j = 0; j < i; ++j)
			{
				OutIndices.Add((uint16)Grid[GridIndex(i, j)]);
				OutIndices.Add((uint16)Grid[GridIndex(i + 1, j + 1)]);
				OutIndices.Add((uint16)Grid[GridIndex(i, j + 1)]);
			}
		}
	}

	// Inward winding to match the stencil sphere, so the shared front-face-cull pipeline state keeps the far hull.
	for (int32 i = 0; i + 2 < OutIndices.Num(); i += 3)
	{
		const FVector3f V0(OutVerts[OutIndices[i + 0]]);
		const FVector3f V1(OutVerts[OutIndices[i + 1]]);
		const FVector3f V2(OutVerts[OutIndices[i + 2]]);
		const FVector3f FaceNormal = FVector3f::CrossProduct(V1 - V0, V2 - V0);
		if (FVector3f::DotProduct(FaceNormal, V0) > 0.0f)
		{
			Swap(OutIndices[i + 1], OutIndices[i + 2]);
		}
	}
}

// Scale so the faceted mesh contains the unit sphere (reciprocal of the inscribed radius).
static float ComputeConservativeRadiusScale(const TArray<FVector4f>& Verts, const TArray<uint16>& Indices)
{
	float MinPlaneDistance = 1.0f;
	for (int32 i = 0; i + 2 < Indices.Num(); i += 3)
	{
		const FVector3f A(Verts[Indices[i + 0]]);
		const FVector3f B(Verts[Indices[i + 1]]);
		const FVector3f C(Verts[Indices[i + 2]]);
		const FVector3f FaceNormal = FVector3f::CrossProduct(B - A, C - A).GetSafeNormal();
		MinPlaneDistance = FMath::Min(MinPlaneDistance, FMath::Abs(FVector3f::DotProduct(FaceNormal, A)));
	}
	return MinPlaneDistance > UE_SMALL_NUMBER ? (1.0f / MinPlaneDistance) : 1.0f;
}

static constexpr int32 GInstancedSpotConeNumSides = 8;
static constexpr int32 GInstancedSpotConeNumSlices = 3;

// CPU mirror of the shader's GenerateSpotConeVertex, used only to bake inward winding into the index buffer.
static FVector3f MakeSpotConeRefVertex(int32 VertexId, int32 NumSides, int32 NumSlices, float SphereRadius, float ConeAngle)
{
	const float InvCosPerSide = 1.0f / FMath::Cos(UE_PI / (float)NumSides);
	const float ZRadius = SphereRadius * FMath::Cos(ConeAngle);       // junction axial distance
	const float JunctionR = SphereRadius * FMath::Sin(ConeAngle);     // junction ring radius (unboosted)
	const int32 CapStart = NumSides * NumSlices;

	const int32 Local = (VertexId < CapStart) ? VertexId : VertexId - CapStart;
	const int32 Slice = Local / NumSides;
	const int32 Side = Local % NumSides;
	const float Angle = (float)Side * 2.0f * UE_PI / (float)NumSides;

	float X, R;
	if (VertexId < CapStart)
	{
		const float T = (float)Slice / (float)(NumSlices - 1);
		X = ZRadius * T;
		R = JunctionR * InvCosPerSide * T;
	}
	else
	{
		const float UnadjustedR = JunctionR * (float)Slice / (float)(NumSlices - 1);
		R = UnadjustedR * InvCosPerSide;
		X = FMath::Sqrt(FMath::Max(0.0f, SphereRadius * SphereRadius - UnadjustedR * UnadjustedR));
	}
	return FVector3f(X, R * FMath::Sin(Angle), R * FMath::Cos(Angle));
}

static void GenerateInstancedSpotConeIndices(int32 NumSides, int32 NumSlices, TArray<uint16>& OutIndices)
{
	OutIndices.Reset();

	auto AddGrid = [NumSides, NumSlices, &OutIndices](int32 Base)
	{
		for (int32 Slice = 0; Slice < NumSlices - 1; ++Slice)
		{
			for (int32 Side = 0; Side < NumSides; ++Side)
			{
				const uint16 I00 = (uint16)(Base + Slice * NumSides + Side);
				const uint16 I01 = (uint16)(Base + Slice * NumSides + (Side + 1) % NumSides);
				const uint16 I10 = (uint16)(Base + (Slice + 1) * NumSides + Side);
				const uint16 I11 = (uint16)(Base + (Slice + 1) * NumSides + (Side + 1) % NumSides);
				OutIndices.Add(I00); OutIndices.Add(I01); OutIndices.Add(I10);
				OutIndices.Add(I10); OutIndices.Add(I01); OutIndices.Add(I11);
			}
		}
	};
	AddGrid(0);                        // cone lateral grid
	AddGrid(NumSides * NumSlices);     // spherical-cap grid

	const int32 NumVerts = NumSides * NumSlices * 2;
	TArray<FVector3f> Ref;
	Ref.Reserve(NumVerts);
	for (int32 v = 0; v < NumVerts; ++v)
	{
		Ref.Add(MakeSpotConeRefVertex(v, NumSides, NumSlices, 1.0f, UE_PI / 4.0f));
	}
	FVector3f Centroid(0.0f, 0.0f, 0.0f);
	for (const FVector3f& V : Ref)
	{
		Centroid += V;
	}
	Centroid /= (float)Ref.Num();
	for (int32 i = 0; i + 2 < OutIndices.Num(); i += 3)
	{
		const FVector3f& V0 = Ref[OutIndices[i + 0]];
		const FVector3f& V1 = Ref[OutIndices[i + 1]];
		const FVector3f& V2 = Ref[OutIndices[i + 2]];
		const FVector3f FaceNormal = FVector3f::CrossProduct(V1 - V0, V2 - V0);
		const FVector3f FaceCenter = (V0 + V1 + V2) / 3.0f;
		if (FVector3f::DotProduct(FaceNormal, FaceCenter - Centroid) > 0.0f)
		{
			Swap(OutIndices[i + 1], OutIndices[i + 2]);
		}
	}
}

class FMobileLightRenderingResources : public FRenderResource
{
public:
	FBufferRHIRef OctasphereVertexBuffer;
	FBufferRHIRef OctasphereIndexBuffer;
	int32 OctasphereVertexCount = 0;
	int32 OctasphereIndexCount = 0;
	float OctasphereRadiusScale = 1.0f;

	FBufferRHIRef SpotConeDummyVertexBuffer;
	FBufferRHIRef SpotConeIndexBuffer;
	int32 SpotConeIndexCount = 0;

	FVertexDeclarationRHIRef InstanceVertexDeclaration;

	virtual void InitRHI(FRHICommandListBase& RHICmdList) override
	{
		{
			TArray<FVector4f> Verts;
			TArray<uint16> Indices;
			GenerateOctasphere(GOctasphereFrequency, Verts, Indices);
			OctasphereVertexCount = Verts.Num();
			OctasphereIndexCount = Indices.Num();
			OctasphereRadiusScale = ComputeConservativeRadiusScale(Verts, Indices);

			OctasphereVertexBuffer = UE::RHIResourceUtils::CreateVertexBufferFromArray(RHICmdList, TEXT("MobileLight.Octasphere"), EBufferUsageFlags::Static, MakeConstArrayView(Verts));
			OctasphereIndexBuffer = UE::RHIResourceUtils::CreateIndexBufferFromArray(RHICmdList, TEXT("MobileLight.Octasphere"), EBufferUsageFlags::Static, MakeConstArrayView(Indices));
		}

		{
			TArray<uint16> Indices;
			GenerateInstancedSpotConeIndices(GInstancedSpotConeNumSides, GInstancedSpotConeNumSlices, Indices);
			SpotConeIndexCount = Indices.Num();
			SpotConeIndexBuffer = UE::RHIResourceUtils::CreateIndexBufferFromArray(RHICmdList, TEXT("MobileLight.SpotCone"), EBufferUsageFlags::Static, MakeConstArrayView(Indices));

			TArray<FVector4f> DummyVerts;
			DummyVerts.SetNumZeroed(GInstancedSpotConeNumSides * GInstancedSpotConeNumSlices * 2);
			SpotConeDummyVertexBuffer = UE::RHIResourceUtils::CreateVertexBufferFromArray(RHICmdList, TEXT("MobileLight.SpotConeDummy"), EBufferUsageFlags::Static, MakeConstArrayView(DummyVerts));
		}

		{
			const uint16 InstanceStride = sizeof(FMobileLocalLightInstanceData);
			FVertexDeclarationElementList Elements;
			Elements.Add(FVertexElement(0, 0, VET_Float4, 0, sizeof(FVector4f), false));
			Elements.Add(FVertexElement(1, 0,  VET_Float4, 1, InstanceStride, true));
			Elements.Add(FVertexElement(1, 16, VET_Float4, 2, InstanceStride, true));
			Elements.Add(FVertexElement(1, 32, VET_Float4, 3, InstanceStride, true));
			Elements.Add(FVertexElement(1, 48, VET_Float4, 4, InstanceStride, true));
			Elements.Add(FVertexElement(1, 64, VET_Float4, 5, InstanceStride, true));
			Elements.Add(FVertexElement(1, 80, VET_Float4, 6, InstanceStride, true));
			InstanceVertexDeclaration = PipelineStateCache::GetOrCreateVertexDeclaration(Elements);
		}
	}

	virtual void ReleaseRHI() override
	{
		OctasphereVertexBuffer.SafeRelease();
		OctasphereIndexBuffer.SafeRelease();
		SpotConeDummyVertexBuffer.SafeRelease();
		SpotConeIndexBuffer.SafeRelease();
		InstanceVertexDeclaration.SafeRelease();
	}
};

static TGlobalResource<FMobileLightRenderingResources> GMobileLightRenderingResources;

static void DrawInstancedPointSphere(FRHICommandList& RHICmdList, uint32 InstanceCount)
{
	const FMobileLightRenderingResources& R = GMobileLightRenderingResources;
	RHICmdList.SetStreamSource(0, R.OctasphereVertexBuffer, 0);
	RHICmdList.DrawIndexedPrimitive(R.OctasphereIndexBuffer, 0, 0, R.OctasphereVertexCount, 0, R.OctasphereIndexCount / 3, InstanceCount);
}

// Conservative boost shared by every instanced point/cone volume (measured from the octasphere).
static float GetInstancedSphereRadiusScale()
{
	return GMobileLightRenderingResources.OctasphereRadiusScale;
}

static void DrawInstancedSpotCone(FRHICommandList& RHICmdList, uint32 InstanceCount)
{
	const FMobileLightRenderingResources& R = GMobileLightRenderingResources;
	RHICmdList.SetStreamSource(0, R.SpotConeDummyVertexBuffer, 0);
	RHICmdList.DrawIndexedPrimitive(R.SpotConeIndexBuffer, 0, 0, GInstancedSpotConeNumSides * GInstancedSpotConeNumSlices * 2, 0, R.SpotConeIndexCount / 3, InstanceCount);
}

class FMobileInstancedLocalLightVS : public FGlobalShader
{
public:
	DECLARE_GLOBAL_SHADER(FMobileInstancedLocalLightVS);
	SHADER_USE_PARAMETER_STRUCT(FMobileInstancedLocalLightVS, FGlobalShader);

	class FRadialLightTypeDim : SHADER_PERMUTATION_RANGE_INT("RADIAL_LIGHT_TYPE", LIGHT_TYPE_POINT, LIGHT_TYPE_SPOT);
	class FLightClipPlanesDim : SHADER_PERMUTATION_BOOL("USE_LIGHT_CLIP_PLANES");
	using FPermutationDomain = TShaderPermutationDomain<FRadialLightTypeDim, FLightClipPlanesDim>;

	BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
		SHADER_PARAMETER_STRUCT_REF(FViewUniformShaderParameters, View)
		SHADER_PARAMETER(float, InstancedSphereRadiusScale)
		SHADER_PARAMETER(float, ClipMeshMorphScale)
	END_SHADER_PARAMETER_STRUCT()

	static bool ShouldCompilePermutation(const FGlobalShaderPermutationParameters& Parameters)
	{
		return IsMobilePlatform(Parameters.Platform) && IsMobileDeferredShadingEnabled(Parameters.Platform);
	}

	static void ModifyCompilationEnvironment(const FGlobalShaderPermutationParameters& Parameters, FShaderCompilerEnvironment& OutEnvironment)
	{
		FGlobalShader::ModifyCompilationEnvironment(Parameters, OutEnvironment);
		OutEnvironment.SetDefine(TEXT("IS_MOBILE_DEFERREDSHADING_SUBPASS"), 1u);
		OutEnvironment.SetDefine(TEXT("ENABLE_SHADINGMODEL_SUPPORT_MOBILE_DEFERRED"), 0u);
		OutEnvironment.SetDefine(TEXT("INSTANCED_CONE_NUM_SIDES"), GInstancedSpotConeNumSides);
		OutEnvironment.SetDefine(TEXT("INSTANCED_CONE_NUM_SLICES"), GInstancedSpotConeNumSlices);

		const bool bMobileForceDepthRead = MobileUsesFullDepthPrepass(Parameters.Platform);
		OutEnvironment.SetDefine(TEXT("FORCE_DEPTH_TEXTURE_READS"), bMobileForceDepthRead ? 1u : 0u);
	}
};

IMPLEMENT_GLOBAL_SHADER(FMobileInstancedLocalLightVS, "/Engine/Private/MobileDeferredShading.usf", "MobileInstancedLocalLightVS", SF_Vertex);

class FMobileInstancedLocalLightPS : public FGlobalShader
{
public:
	DECLARE_GLOBAL_SHADER(FMobileInstancedLocalLightPS);
	SHADER_USE_PARAMETER_STRUCT(FMobileInstancedLocalLightPS, FGlobalShader);

	class FFarTier : SHADER_PERMUTATION_BOOL("INSTANCED_LIGHT_FAR");
	class FRadialLightTypeDim : SHADER_PERMUTATION_RANGE_INT("RADIAL_LIGHT_TYPE", LIGHT_TYPE_POINT, LIGHT_TYPE_SPOT);
	class FLightClipPlanesDim : SHADER_PERMUTATION_BOOL("USE_LIGHT_CLIP_PLANES");
	using FPermutationDomain = TShaderPermutationDomain<FFarTier, FRadialLightTypeDim, FLightClipPlanesDim>;

	BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
		SHADER_PARAMETER_STRUCT_REF(FViewUniformShaderParameters, View)
	END_SHADER_PARAMETER_STRUCT()

	static bool ShouldCompilePermutation(const FGlobalShaderPermutationParameters& Parameters)
	{
		return IsMobilePlatform(Parameters.Platform) && IsMobileDeferredShadingEnabled(Parameters.Platform);
	}

	static void ModifyCompilationEnvironment(const FGlobalShaderPermutationParameters& Parameters, FShaderCompilerEnvironment& OutEnvironment)
	{
		FGlobalShader::ModifyCompilationEnvironment(Parameters, OutEnvironment);
		OutEnvironment.SetDefine(TEXT("IS_MOBILE_DEFERREDSHADING_SUBPASS"), 1u);
		OutEnvironment.SetDefine(TEXT("ENABLE_SHADINGMODEL_SUPPORT_MOBILE_DEFERRED"), 0u);

		const bool bMobileForceDepthRead = MobileUsesFullDepthPrepass(Parameters.Platform);
		OutEnvironment.SetDefine(TEXT("FORCE_DEPTH_TEXTURE_READS"), bMobileForceDepthRead ? 1u : 0u);
	}
};

IMPLEMENT_GLOBAL_SHADER(FMobileInstancedLocalLightPS, "/Engine/Private/MobileDeferredShading.usf", "MobileInstancedLocalLightPS", SF_Pixel);

class FMobileVisualizeLightTierPS : public FGlobalShader
{
public:
	DECLARE_GLOBAL_SHADER(FMobileVisualizeLightTierPS);
	SHADER_USE_PARAMETER_STRUCT(FMobileVisualizeLightTierPS, FGlobalShader);

	class FInstancedInterpolants : SHADER_PERMUTATION_BOOL("VISUALIZE_INSTANCED_INTERPOLANTS");
	using FPermutationDomain = TShaderPermutationDomain<FInstancedInterpolants>;

	BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
		SHADER_PARAMETER_STRUCT_REF(FViewUniformShaderParameters, View)
		SHADER_PARAMETER(FVector3f, VisualizeTierColor)
	END_SHADER_PARAMETER_STRUCT()

	static bool ShouldCompilePermutation(const FGlobalShaderPermutationParameters& Parameters)
	{
		return IsMobilePlatform(Parameters.Platform) && IsMobileDeferredShadingEnabled(Parameters.Platform);
	}

	static void ModifyCompilationEnvironment(const FGlobalShaderPermutationParameters& Parameters, FShaderCompilerEnvironment& OutEnvironment)
	{
		FGlobalShader::ModifyCompilationEnvironment(Parameters, OutEnvironment);
		OutEnvironment.SetDefine(TEXT("IS_MOBILE_DEFERREDSHADING_SUBPASS"), 1u);
		OutEnvironment.SetDefine(TEXT("ENABLE_SHADINGMODEL_SUPPORT_MOBILE_DEFERRED"), 0u);

		const bool bMobileForceDepthRead = MobileUsesFullDepthPrepass(Parameters.Platform);
		OutEnvironment.SetDefine(TEXT("FORCE_DEPTH_TEXTURE_READS"), bMobileForceDepthRead ? 1u : 0u);
	}
};

IMPLEMENT_GLOBAL_SHADER(FMobileVisualizeLightTierPS, "/Engine/Private/MobileDeferredShading.usf", "MobileVisualizeLightTierPS", SF_Pixel);

bool IsMobileScalableLocalLightsEnabled()
{
	return GMobileScalableLocalLights != 0;
}

// Ramps to 0 over a band just above the screen radius at which the light drops to the next cheaper tier.
static float ComputeScreenRadiusFade(float ScreenRadiusSquared, float TierThreshold)
{
	const float Fraction = FMath::Clamp(GMobileScalableLocalLightsFeatureFadeFraction, 0.0f, 1.0f);
	if (Fraction <= 0.0f)
	{
		return 1.0f;
	}

	const float ThresholdSquared = FMath::Square(TierThreshold);
	const float BandSquared = FMath::Max(ThresholdSquared * Fraction * (2.0f + Fraction), UE_SMALL_NUMBER);
	return FMath::Clamp((ScreenRadiusSquared - ThresholdSquared) / BandSquared, 0.0f, 1.0f);
}

// A Near light stays Near while it is either large enough on screen or close enough to the camera, so the fade tracks whichever
// margin is the larger, and reaches 0 exactly at the boundary where the light would be demoted.
static float ComputeNearFeatureFade(float ScreenRadiusSquared, float DistanceToCenterSquared)
{
	float Fade = ComputeScreenRadiusFade(ScreenRadiusSquared, GMobileScalableLocalLightsMediumScreenRadius);

	const float Fraction = FMath::Clamp(GMobileScalableLocalLightsFeatureFadeFraction, 0.0f, 1.0f);
	if (Fraction > 0.0f && GMobileScalableLocalLightsNearDistance > 0.0f)
	{
		const float NearDistanceSquared = FMath::Square(GMobileScalableLocalLightsNearDistance);
		const float BandSquared = FMath::Max(NearDistanceSquared * Fraction * (2.0f - Fraction), UE_SMALL_NUMBER);
		Fade = FMath::Max(Fade, FMath::Clamp((NearDistanceSquared - DistanceToCenterSquared) / BandSquared, 0.0f, 1.0f));
	}

	return Fade;
}

static FMobileLocalLightClassification ClassifyMobileLocalLightByBounds(const FViewInfo& View, const FVector& BoundsCenter, float BoundsRadius)
{
	FMobileLocalLightClassification Result;

	// Keep nearby lights at full quality (and the camera outside any instanced volume) regardless of screen size.
	const float DistanceToCenterSquared = (float)(BoundsCenter - View.ViewMatrices.GetViewOrigin()).SizeSquared();
	const bool bWithinNearDistance = GMobileScalableLocalLightsNearDistance > 0.0f && DistanceToCenterSquared < FMath::Square(GMobileScalableLocalLightsNearDistance);

	const float ScreenRadiusSquared = ComputeBoundsScreenRadiusSquared(BoundsCenter, BoundsRadius, View);

	if (bWithinNearDistance || ScreenRadiusSquared >= FMath::Square(GMobileScalableLocalLightsMediumScreenRadius))
	{
		Result.Tier = EMobileLocalLightTier::Near;
		Result.FeatureFade = ComputeNearFeatureFade(ScreenRadiusSquared, DistanceToCenterSquared);
		return Result;
	}

	if (ScreenRadiusSquared <= FMath::Square(GMobileScalableLocalLightsFarScreenRadius))
	{
		Result.Tier = EMobileLocalLightTier::Far;
		return Result;
	}

	Result.Tier = EMobileLocalLightTier::Medium;
	Result.FeatureFade = ComputeScreenRadiusFade(ScreenRadiusSquared, GMobileScalableLocalLightsFarScreenRadius);
	return Result;
}

static int32 GetTierRank(EMobileLocalLightTier Tier)
{
	switch (Tier)
	{
	case EMobileLocalLightTier::Medium: return 1;
	case EMobileLocalLightTier::Far: return 2;
	default: return 0; // Near
	}
}

static EMobileLocalLightTier TierFromRank(int32 Rank)
{
	switch (Rank)
	{
	case 1: return EMobileLocalLightTier::Medium;
	case 2: return EMobileLocalLightTier::Far;
	default: return EMobileLocalLightTier::Near;
	}
}

// The tier each quality level renders at: High = full (Near), Medium, Low = cheapest (Far).
static int32 GetQualityTierRank(ELightRenderingQuality Quality)
{
	switch (Quality)
	{
	case ELightRenderingQuality::Medium: return 1;
	case ELightRenderingQuality::Low: return 2;
	default: return 0; // High
	}
}

FMobileLocalLightClassification ClassifyMobileLocalLight(const FViewInfo& View, const FSortedLightSceneInfo& SortedLight)
{
	if (SortedLight.SortKey.Fields.LightType != LightType_Point &&
		SortedLight.SortKey.Fields.LightType != LightType_Spot)
	{
		return FMobileLocalLightClassification{};
	}

	if (GMobileScalableLocalLightsForceTier >= (int32)EMobileLocalLightTier::Near &&
		GMobileScalableLocalLightsForceTier <= (int32)EMobileLocalLightTier::Far)
	{
		FMobileLocalLightClassification Result;
		Result.Tier = (EMobileLocalLightTier)GMobileScalableLocalLightsForceTier;
		Result.bShadowed = SortedLight.SortKey.Fields.bShadowed;
		return Result;
	}

	// Lighting-channel lights can't use the instanced path (it only lights the default channel), so they stay Near regardless of quality.
	if (SortedLight.SortKey.Fields.bUsesLightingChannels)
	{
		return FMobileLocalLightClassification{};
	}

	// Perspective only: the screen-size metric and the "camera is outside the volume" assumption break in ortho.
	if (!View.IsPerspectiveProjection())
	{
		return FMobileLocalLightClassification{};
	}

	// Shadowed lights stay on the per-light path (the instanced tiers have no shadow support), simplified there when quality is below High.
	// The tier is quality-only so a per-frame shadow flip does not also change the shading tier.
	if (SortedLight.SortKey.Fields.bShadowed)
	{
		FMobileLocalLightClassification Result;
		Result.bShadowed = true;
		if (SortedLight.LightSceneInfo->Proxy->GetLightRenderingQuality() != ELightRenderingQuality::High)
		{
			Result.Tier = EMobileLocalLightTier::Medium;
		}
		return Result;
	}

	const FSphere Bounds = SortedLight.LightSceneInfo->Proxy->GetBoundingSphere();

	// Distance-based simplification (a separate, orthogonal system), only when the scalable feature is enabled.
	FMobileLocalLightClassification Result;
	if (IsMobileScalableLocalLightsEnabled())
	{
		Result = ClassifyMobileLocalLightByBounds(View, Bounds.Center, (float)Bounds.W);
	}

	// The light own rendering quality selects a tier that does not vary with distance, use whichever is more simplified.
	const int32 QualityRank = GetQualityTierRank(SortedLight.LightSceneInfo->Proxy->GetLightRenderingQuality());
	if (QualityRank > GetTierRank(Result.Tier))
	{
		Result.Tier = TierFromRank(QualityRank);
		// Quality moved the light past the tier its bounds selected, so the fade computed for that tier no longer applies.
		// A light forced to Medium is by definition above the far threshold, so it keeps full specular.
		Result.FeatureFade = 1.0f;
	}

	if (Result.Tier == EMobileLocalLightTier::Near)
	{
		return Result;
	}

	// The instanced tiers assume the camera is outside the volume, a nearby simplified light may not be.
	const float InsideRadius = (float)Bounds.W * 1.05f + View.NearClippingDistance * 2.0f;
	Result.bCameraInside = ((FVector)View.ViewMatrices.GetViewOrigin() - Bounds.Center).SizeSquared() < FMath::Square(InsideRadius);

	return Result;
}

FMobileLocalLightClassification ClassifyMobileSimpleLight(const FViewInfo& View, const FVector& BoundsCenter, float BoundsRadius)
{
	// Simple lights never use the Near tier, a near-classified one becomes Medium.
	FMobileLocalLightClassification Result = ClassifyMobileLocalLightByBounds(View, BoundsCenter, BoundsRadius);
	if (Result.Tier == EMobileLocalLightTier::Near)
	{
		Result.Tier = EMobileLocalLightTier::Medium;
		// Was fading against the medium threshold, which a Medium light is already past, and it is above the far threshold
		Result.FeatureFade = 1.0f;
	}
	return Result;
}

// Packs three [0, 2] values into an exactly representable 24-bit integer.
static float PackLightClipAmount(const FVector3f& ClipAmount)
{
	const uint32 X = (uint32)FMath::RoundToInt(FMath::Clamp(ClipAmount.X, 0.0f, 2.0f) * (255.0f / 2.0f));
	const uint32 Y = (uint32)FMath::RoundToInt(FMath::Clamp(ClipAmount.Y, 0.0f, 2.0f) * (255.0f / 2.0f));
	const uint32 Z = (uint32)FMath::RoundToInt(FMath::Clamp(ClipAmount.Z, 0.0f, 2.0f) * (255.0f / 2.0f));
	const uint32 Packed = X | (Y << 8) | (Z << 16);
	return FMath::AsFloat(Packed);
}

static FMobileLocalLightInstanceData MakeLocalLightInstanceData(const FLightShaderParameters& Light, float VolumeRadiusScale, float FeatureFade)
{
	FMobileLocalLightInstanceData Out;
	Out.Data0 = FVector4f(Light.TranslatedWorldPosition, Light.InvRadius);
	Out.Data1 = FVector4f(Light.Color, Light.FalloffExponent);
	Out.Data2 = FVector4f(Light.Direction, Light.SpecularScale * FeatureFade);
	Out.Data3 = FVector4f(Light.SpotAngles.X, Light.SpotAngles.Y, Light.DiffuseScale, VolumeRadiusScale);
	Out.Data4 = FVector4f(Light.RotationQuatXYZ, 0.0f);
	Out.Data5 = FVector4f(PackLightClipAmount(Light.ClipAmountMax), PackLightClipAmount(Light.ClipAmountMin), 0.0f, 0.0f);
	return Out;
}

// Fraction of the attenuation radius beyond which contribution drops below MinLuminance, so the mesh can shrink to it.
static float ComputeLightVolumeRadiusScale(const FLightShaderParameters& Light, float ViewPreExposure, float MinLuminance)
{
	if (MinLuminance <= 0.0f)
	{
		return 1.0f; // disabled
	}

	const float PeakContribution = FMath::Max3(Light.Color.X, Light.Color.Y, Light.Color.Z) * ViewPreExposure;
	if (PeakContribution <= MinLuminance)
	{
		return 0.0f; // imperceptible even at the center
	}

	float NormalizedRadius;
	if (Light.FalloffExponent == 0.0f)
	{
		// Inverse-square with the falloff window
		const float Radius = (Light.InvRadius > 0.0f) ? (1.0f / Light.InvRadius) : 0.0f;
		const float B = Radius * FMath::Sqrt(MinLuminance / PeakContribution);
		float X = 1.0f;
		for (int32 Iter = 0; Iter < 4; ++Iter)
		{
			const float X2 = X * X;
			const float F = X2 * X2 + B * X - 1.0f;
			const float DF = 4.0f * X2 * X + B;
			X -= F / DF;
		}
		NormalizedRadius = X;
	}
	else
	{
		// Falloff exponent: solve (1 - x^2)^e = MinLuminance / Peak for x = d/R.
		const float Exponent = FMath::Max(Light.FalloffExponent, UE_SMALL_NUMBER);
		NormalizedRadius = FMath::Sqrt(FMath::Max(0.0f, 1.0f - FMath::Pow(MinLuminance / PeakContribution, 1.0f / Exponent)));
	}

	return FMath::Clamp(NormalizedRadius, 0.0f, 1.0f);
}

void AddMobileLocalLightInstance(
	EMobileLocalLightTier Tier,
	const FLightSceneInfo& LightSceneInfo,
	const FLightShaderParameters& LightParameters,
	float FeatureFade,
	float ViewPreExposure,
	bool bCameraInside,
	FMobileInstancedLightBuckets& Buckets)
{
	check(Tier != EMobileLocalLightTier::Near);

	const bool bFarTier = (Tier == EMobileLocalLightTier::Far);
	const float VolumeScale = ComputeLightVolumeRadiusScale(LightParameters, ViewPreExposure, GMobileScalableLocalLightsMinPerceptibleLuminance);
	if (VolumeScale <= 0.0f)
	{
		return; // imperceptible everywhere - cull
	}

	FMobileInstancedLightBucketSet& Set = bCameraInside ? Buckets.Inside : Buckets.Outside;
	const bool bSpotLight = LightSceneInfo.Proxy->GetLightType() == LightType_Spot;
	TArray<FMobileLocalLightInstanceData, SceneRenderingAllocator>& Bucket = bSpotLight
		? (bFarTier ? Set.FarSpotCone : Set.MediumSpotCone)
		: (bFarTier ? Set.FarPoint : Set.MediumPoint);
	Bucket.Add(MakeLocalLightInstanceData(LightParameters, VolumeScale, FeatureFade));
}

void AddMobileSimpleLightInstance(
	EMobileLocalLightTier Tier,
	const FLightShaderParameters& LightParameters,
	float FeatureFade,
	float ViewPreExposure,
	FMobileInstancedLightBuckets& Buckets)
{
	const bool bFarTier = (Tier == EMobileLocalLightTier::Far);
	float VolumeScale = 1.f;
	// do not apply volume tighening for simple lights in case scalable lights are disabled
	if (IsMobileScalableLocalLightsEnabled())
	{
		// for simple lights use lower luminance value, since those light are usually very small
		float MinMinPerceptibleLuminance = GMobileScalableLocalLightsMinPerceptibleLuminance * 0.2f;
		VolumeScale = ComputeLightVolumeRadiusScale(LightParameters, ViewPreExposure, MinMinPerceptibleLuminance);
		if (VolumeScale <= 0.0f)
		{
			return;
		}
	}

	// always outside of camera
	TArray<FMobileLocalLightInstanceData, SceneRenderingAllocator>& Bucket = bFarTier ? Buckets.Outside.FarPoint : Buckets.Outside.MediumPoint;
	Bucket.Add(MakeLocalLightInstanceData(LightParameters, VolumeScale, FeatureFade));
}

static void DrawInstancedLightBucket(
	FRHICommandList& RHICmdList,
	const FViewInfo& View,
	const FGraphicsPipelineStateInitializer& BasePSOInit,
	const TShaderRef<FMobileInstancedLocalLightVS>& VertexShader,
	const TShaderRef<FMobileInstancedLocalLightPS>& PixelShader,
	void (*DrawMesh)(FRHICommandList&, uint32),
	FRHIBuffer* InstanceBuffer,
	uint32 InstanceByteOffset,
	int32 NumInstances,
	float SphereRadiusScale,
	float ClipMeshMorphScale)
{
	if (NumInstances == 0)
	{
		return;
	}

	FGraphicsPipelineStateInitializer GraphicsPSOInit = BasePSOInit;
	GraphicsPSOInit.BoundShaderState.VertexDeclarationRHI = GMobileLightRenderingResources.InstanceVertexDeclaration;
	GraphicsPSOInit.BoundShaderState.VertexShaderRHI = VertexShader.GetVertexShader();
	GraphicsPSOInit.BoundShaderState.PixelShaderRHI = PixelShader.GetPixelShader();
	// Stencil ref = lit bit, default lighting channel contributes 0 (see RenderInstancedLocalLights).
	SetGraphicsPipelineState(RHICmdList, GraphicsPSOInit, GET_STENCIL_BIT_MASK(MOBILE_DEFAULTLIT, 1));

	FMobileInstancedLocalLightVS::FParameters ParametersVS;
	ParametersVS.View = View.ViewUniformBuffer;
	ParametersVS.InstancedSphereRadiusScale = SphereRadiusScale;
	ParametersVS.ClipMeshMorphScale = ClipMeshMorphScale;
	SetShaderParameters(RHICmdList, VertexShader, VertexShader.GetVertexShader(), ParametersVS);

	FMobileInstancedLocalLightPS::FParameters ParametersPS;
	ParametersPS.View = View.ViewUniformBuffer;
	SetShaderParameters(RHICmdList, PixelShader, PixelShader.GetPixelShader(), ParametersPS);

	RHICmdList.SetStreamSource(1, InstanceBuffer, InstanceByteOffset);
	DrawMesh(RHICmdList, NumInstances);
}

// Byte offset of each bucket inside the concatenated per-view instance buffer (see BuildConcatenatedInstanceBuffer).
struct FMobileInstancedBucketOffsets
{
	uint32 MediumPoint = 0;
	uint32 FarPoint = 0;
	uint32 MediumSpotCone = 0;
	uint32 FarSpotCone = 0;
};

void FMobileInstancedLightBucketSet::PartitionClippedLights()
{
	auto IsUnclipped = [](const FMobileLocalLightInstanceData& Instance)
	{
		return Instance.Data5.X == 0.0f && Instance.Data5.Y == 0.0f;
	};

	NumUnclippedMediumPoint = Algo::Partition(MediumPoint.GetData(), MediumPoint.Num(), IsUnclipped);
	NumUnclippedFarPoint = Algo::Partition(FarPoint.GetData(), FarPoint.Num(), IsUnclipped);
	NumUnclippedMediumSpotCone = Algo::Partition(MediumSpotCone.GetData(), MediumSpotCone.Num(), IsUnclipped);
	NumUnclippedFarSpotCone = Algo::Partition(FarSpotCone.GetData(), FarSpotCone.Num(), IsUnclipped);
}

static FBufferRHIRef BuildConcatenatedInstanceBuffer(
	FRHICommandList& RHICmdList,
	const FMobileInstancedLightBucketSet& Buckets,
	const TCHAR* DebugName,
	FMobileInstancedBucketOffsets& OutOffsets)
{
	TArray<uint8, SceneRenderingAllocator> InstanceBytes;
	InstanceBytes.Reserve(
		(Buckets.MediumPoint.Num() + Buckets.FarPoint.Num()) * (int32)sizeof(FMobileLocalLightInstanceData) +
		(Buckets.MediumSpotCone.Num() + Buckets.FarSpotCone.Num()) * (int32)sizeof(FMobileLocalLightInstanceData)
	);

	auto AppendBucket = [&InstanceBytes](const auto& Bucket) -> uint32
	{
		const uint32 ByteOffset = (uint32)InstanceBytes.Num();
		if (Bucket.Num() > 0)
		{
			InstanceBytes.Append(reinterpret_cast<const uint8*>(Bucket.GetData()), Bucket.Num() * (int32)Bucket.GetTypeSize());
		}
		return ByteOffset;
	};

	OutOffsets.MediumPoint = AppendBucket(Buckets.MediumPoint);
	OutOffsets.FarPoint = AppendBucket(Buckets.FarPoint);
	OutOffsets.MediumSpotCone = AppendBucket(Buckets.MediumSpotCone);
	OutOffsets.FarSpotCone = AppendBucket(Buckets.FarSpotCone);

	return UE::RHIResourceUtils::CreateVertexBufferFromArray(RHICmdList, DebugName, EBufferUsageFlags::Volatile, MakeConstArrayView(InstanceBytes));
}

void RenderInstancedLocalLights(FRHICommandList& RHICmdList, const FViewInfo& View, FMobileInstancedLightBuckets& Buckets)
{
	if (Buckets.IsEmpty())
	{
		return;
	}

	SCOPED_DRAW_EVENT(RHICmdList, InstancedLocalLights);

	Buckets.Outside.PartitionClippedLights();
	Buckets.Inside.PartitionClippedLights();

	auto GetInstancedVS = [&View](bool bSpotLight, bool bClipPlanes)
	{
		FMobileInstancedLocalLightVS::FPermutationDomain Perm;
		Perm.Set<FMobileInstancedLocalLightVS::FRadialLightTypeDim>(bSpotLight ? LIGHT_TYPE_SPOT : LIGHT_TYPE_POINT);
		Perm.Set<FMobileInstancedLocalLightVS::FLightClipPlanesDim>(bClipPlanes);
		return TShaderMapRef<FMobileInstancedLocalLightVS>(View.ShaderMap, Perm);
	};

	auto GetInstancedPS = [&View](bool bFarTier, bool bSpotLight, bool bClipPlanes)
	{
		FMobileInstancedLocalLightPS::FPermutationDomain Perm;
		Perm.Set<FMobileInstancedLocalLightPS::FFarTier>(bFarTier);
		Perm.Set<FMobileInstancedLocalLightPS::FRadialLightTypeDim>(bSpotLight ? LIGHT_TYPE_SPOT : LIGHT_TYPE_POINT);
		Perm.Set<FMobileInstancedLocalLightPS::FLightClipPlanesDim>(bClipPlanes);
		return TShaderMapRef<FMobileInstancedLocalLightPS>(View.ShaderMap, Perm);
	};

	// Scalable local lights are always on the default lighting channel (ClassifyMobileLocalLight keeps channel-using lights Near)
	constexpr uint32 LightingChannel = 0u;

	FGraphicsPipelineStateInitializer BasePSOInit;
	RHICmdList.ApplyCachedRenderTargets(BasePSOInit);
	BasePSOInit.BlendState = TStaticBlendState<CW_RGB, BO_Add, BF_One, BF_One, BO_Add, BF_One, BF_One>::GetRHI();
	BasePSOInit.PrimitiveType = PT_TriangleList;
	BasePSOInit.RasterizerState = View.bReverseCulling ? TStaticRasterizerState<FM_Solid, CM_CCW>::GetRHI() : TStaticRasterizerState<FM_Solid, CM_CW>::GetRHI();
	BasePSOInit.DepthStencilState = TStaticDepthStencilState<
		false, CF_DepthNearOrEqual,
		true, CF_Equal, SO_Keep, SO_Keep, SO_Keep, // Render lit pixels on the default lighting channel
		false, CF_Always, SO_Keep, SO_Keep, SO_Keep,
		GET_STENCIL_BIT_MASK(MOBILE_DEFAULTLIT, 1) | STENCIL_LIGHTING_CHANNELS_MASK(1u << LightingChannel), 0x00>::GetRHI();

	const float SphereRadiusScale = GetInstancedSphereRadiusScale();

	// Draw each bucket as unclipped then clipped ranges.
	auto DrawBucketRanges = [&RHICmdList, &View, &GetInstancedVS, &GetInstancedPS, SphereRadiusScale](
		const FGraphicsPipelineStateInitializer& PSOInit,
		bool bFarTier,
		bool bSpotLight,
		FRHIBuffer* InstanceBufferRHI,
		uint32 BucketByteOffset,
		int32 NumInstances,
		int32 NumUnclipped,
		float ClipMeshMorphScale)
	{
		void (*DrawMesh)(FRHICommandList&, uint32) = bSpotLight ? &DrawInstancedSpotCone : &DrawInstancedPointSphere;

		if (NumUnclipped > 0)
		{
			DrawInstancedLightBucket(RHICmdList, View, PSOInit, GetInstancedVS(bSpotLight, false), GetInstancedPS(bFarTier, bSpotLight, false),
				DrawMesh, InstanceBufferRHI, BucketByteOffset, NumUnclipped, SphereRadiusScale, ClipMeshMorphScale);
		}

		const int32 NumClipped = NumInstances - NumUnclipped;
		if (NumClipped > 0)
		{
			const uint32 ClippedByteOffset = BucketByteOffset + (uint32)NumUnclipped * (uint32)sizeof(FMobileLocalLightInstanceData);
			DrawInstancedLightBucket(RHICmdList, View, PSOInit, GetInstancedVS(bSpotLight, true), GetInstancedPS(bFarTier, bSpotLight, true),
				DrawMesh, InstanceBufferRHI, ClippedByteOffset, NumClipped, SphereRadiusScale, ClipMeshMorphScale);
		}
	};

	if (!Buckets.Outside.IsEmpty())
	{
		FMobileInstancedBucketOffsets Offsets;
		FBufferRHIRef InstanceBuffer = BuildConcatenatedInstanceBuffer(RHICmdList, Buckets.Outside, TEXT("MobileLocalLightInstances"), Offsets);
		FRHIBuffer* InstanceBufferRHI = InstanceBuffer.GetReference();

		const float ClipMeshMorphScale = GetLightClipMeshMorphScale();
		DrawBucketRanges(BasePSOInit, /*bFarTier*/ false, /*bSpotLight*/ false, InstanceBufferRHI, Offsets.MediumPoint, Buckets.Outside.MediumPoint.Num(), Buckets.Outside.NumUnclippedMediumPoint, ClipMeshMorphScale);
		DrawBucketRanges(BasePSOInit, /*bFarTier*/ true, /*bSpotLight*/ false, InstanceBufferRHI, Offsets.FarPoint, Buckets.Outside.FarPoint.Num(), Buckets.Outside.NumUnclippedFarPoint, ClipMeshMorphScale);
		DrawBucketRanges(BasePSOInit, /*bFarTier*/ false, /*bSpotLight*/ true, InstanceBufferRHI, Offsets.MediumSpotCone, Buckets.Outside.MediumSpotCone.Num(), Buckets.Outside.NumUnclippedMediumSpotCone, ClipMeshMorphScale);
		DrawBucketRanges(BasePSOInit, /*bFarTier*/ true, /*bSpotLight*/ true, InstanceBufferRHI, Offsets.FarSpotCone, Buckets.Outside.FarSpotCone.Num(), Buckets.Outside.NumUnclippedFarSpotCone, ClipMeshMorphScale);
	}

	if (!Buckets.Inside.IsEmpty())
	{
		FGraphicsPipelineStateInitializer InsidePSOInit = BasePSOInit;
		InsidePSOInit.RasterizerState = View.bReverseCulling ? TStaticRasterizerState<FM_Solid, CM_CW>::GetRHI() : TStaticRasterizerState<FM_Solid, CM_CCW>::GetRHI();
		InsidePSOInit.DepthStencilState = TStaticDepthStencilState<
			false, CF_Always,
			true, CF_Equal, SO_Keep, SO_Keep, SO_Keep, // Render lit pixels on the default lighting channel
			false, CF_Always, SO_Keep, SO_Keep, SO_Keep,
			GET_STENCIL_BIT_MASK(MOBILE_DEFAULTLIT, 1) | STENCIL_LIGHTING_CHANNELS_MASK(1u << LightingChannel), 0x00>::GetRHI();

		FMobileInstancedBucketOffsets Offsets;
		FBufferRHIRef InstanceBuffer = BuildConcatenatedInstanceBuffer(RHICmdList, Buckets.Inside, TEXT("MobileLocalLightInstancesInside"), Offsets);
		FRHIBuffer* InstanceBufferRHI = InstanceBuffer.GetReference();

		// Backfaces with depth always: the clamped mesh loses coverage the mask cannot put back, so keep the whole volume
		constexpr float ClipMeshMorphScale = 0.0f;
		DrawBucketRanges(InsidePSOInit, /*bFarTier*/ false, /*bSpotLight*/ false, InstanceBufferRHI, Offsets.MediumPoint, Buckets.Inside.MediumPoint.Num(), Buckets.Inside.NumUnclippedMediumPoint, ClipMeshMorphScale);
		DrawBucketRanges(InsidePSOInit, /*bFarTier*/ true, /*bSpotLight*/ false, InstanceBufferRHI, Offsets.FarPoint, Buckets.Inside.FarPoint.Num(), Buckets.Inside.NumUnclippedFarPoint, ClipMeshMorphScale);
		DrawBucketRanges(InsidePSOInit, /*bFarTier*/ false, /*bSpotLight*/ true, InstanceBufferRHI, Offsets.MediumSpotCone, Buckets.Inside.MediumSpotCone.Num(), Buckets.Inside.NumUnclippedMediumSpotCone, ClipMeshMorphScale);
		DrawBucketRanges(InsidePSOInit, /*bFarTier*/ true, /*bSpotLight*/ true, InstanceBufferRHI, Offsets.FarSpotCone, Buckets.Inside.FarSpotCone.Num(), Buckets.Inside.NumUnclippedFarSpotCone, ClipMeshMorphScale);
	}
}

void VisualizeMobileLightShapes(
	FRHICommandList& RHICmdList,
	const FViewInfo& View,
	const FMobileInstancedLightBuckets& Buckets,
	const TArray<const FLightSceneInfo*, SceneRenderingAllocator>& NearLights)
{
	if (IsMobileVisualizeLightShapeEnabled() == false)
	{
		return;
	}

	if (NearLights.Num() == 0 && Buckets.IsEmpty())
	{
		return;
	}

	SCOPED_DRAW_EVENT(RHICmdList, VisualizeLightShapes);

	FGraphicsPipelineStateInitializer BasePSOInit;
	RHICmdList.ApplyCachedRenderTargets(BasePSOInit);
	BasePSOInit.BlendState = TStaticBlendState<CW_RGB, BO_Add, BF_One, BF_One, BO_Add, BF_One, BF_One>::GetRHI();
	BasePSOInit.PrimitiveType = PT_TriangleList;
	BasePSOInit.RasterizerState = TStaticRasterizerState<FM_Wireframe, CM_None>::GetRHI();
	BasePSOInit.DepthStencilState = TStaticDepthStencilState<false, CF_Always>::GetRHI();

	if (NearLights.Num() > 0)
	{
		FDeferredLightVS::FPermutationDomain PermutationVectorVS;
		PermutationVectorVS.Set<FDeferredLightVS::FRadialLight>(true);
		TShaderMapRef<FDeferredLightVS> VertexShader(View.ShaderMap, PermutationVectorVS);

		FMobileVisualizeLightTierPS::FPermutationDomain PSPerm;
		PSPerm.Set<FMobileVisualizeLightTierPS::FInstancedInterpolants>(false);
		TShaderMapRef<FMobileVisualizeLightTierPS> PixelShader(View.ShaderMap, PSPerm);

		FGraphicsPipelineStateInitializer GraphicsPSOInit = BasePSOInit;
		GraphicsPSOInit.BoundShaderState.VertexDeclarationRHI = GetVertexDeclarationFVector4();
		GraphicsPSOInit.BoundShaderState.VertexShaderRHI = VertexShader.GetVertexShader();
		GraphicsPSOInit.BoundShaderState.PixelShaderRHI = PixelShader.GetPixelShader();
		SetGraphicsPipelineState(RHICmdList, GraphicsPSOInit, 0);

		FMobileVisualizeLightTierPS::FParameters ParametersPS;
		ParametersPS.View = View.ViewUniformBuffer;
		ParametersPS.VisualizeTierColor = GMobileLightTierColorNear;
		SetShaderParameters(RHICmdList, PixelShader, PixelShader.GetPixelShader(), ParametersPS);

		for (const FLightSceneInfo* LightSceneInfo : NearLights)
		{
			const uint8 LightType = LightSceneInfo->Proxy->GetLightType();
			if ((LightType != LightType_Point && LightType != LightType_Spot && LightType != LightType_Rect) || !LightSceneInfo->ShouldRenderLight(View))
			{
				continue;
			}

			const FDeferredLightVS::FParameters ParametersVS = FDeferredLightVS::GetParameters(View, LightSceneInfo);
			SetShaderParameters(RHICmdList, VertexShader, VertexShader.GetVertexShader(), ParametersVS);

			if (LightType == LightType_Spot)
			{
				StencilingGeometry::DrawCone(RHICmdList);
			}
			else
			{
				StencilingGeometry::DrawSphere(RHICmdList);
			}
		}
	}

	if (!Buckets.Outside.IsEmpty())
	{
		FMobileInstancedBucketOffsets Offsets;
		FBufferRHIRef InstanceBuffer = BuildConcatenatedInstanceBuffer(RHICmdList, Buckets.Outside, TEXT("MobileLightTierVizInstances"), Offsets);
		FRHIBuffer* InstanceBufferRHI = InstanceBuffer.GetReference();

		FMobileInstancedLocalLightVS::FPermutationDomain SphereVSPerm;
		SphereVSPerm.Set<FMobileInstancedLocalLightVS::FRadialLightTypeDim>(LIGHT_TYPE_POINT);
		SphereVSPerm.Set<FMobileInstancedLocalLightVS::FLightClipPlanesDim>(true);
		TShaderMapRef<FMobileInstancedLocalLightVS> SphereVertexShader(View.ShaderMap, SphereVSPerm);

		FMobileInstancedLocalLightVS::FPermutationDomain ConeVSPerm;
		ConeVSPerm.Set<FMobileInstancedLocalLightVS::FRadialLightTypeDim>(LIGHT_TYPE_SPOT);
		ConeVSPerm.Set<FMobileInstancedLocalLightVS::FLightClipPlanesDim>(true);
		TShaderMapRef<FMobileInstancedLocalLightVS> ConeVertexShader(View.ShaderMap, ConeVSPerm);

		FMobileVisualizeLightTierPS::FPermutationDomain PSPerm;
		PSPerm.Set<FMobileVisualizeLightTierPS::FInstancedInterpolants>(true);
		TShaderMapRef<FMobileVisualizeLightTierPS> PixelShader(View.ShaderMap, PSPerm);

		auto DrawVizBucket = [&](FRHIVertexDeclaration* VertexDecl, const TShaderRef<FMobileInstancedLocalLightVS>& VertexShader, void (*DrawMesh)(FRHICommandList&, uint32), uint32 ByteOffset, int32 NumInstances, float SphereRadiusScale, const FVector3f& TierColor)
		{
			if (NumInstances == 0)
			{
				return;
			}

			FGraphicsPipelineStateInitializer GraphicsPSOInit = BasePSOInit;
			GraphicsPSOInit.BoundShaderState.VertexDeclarationRHI = VertexDecl;
			GraphicsPSOInit.BoundShaderState.VertexShaderRHI = VertexShader.GetVertexShader();
			GraphicsPSOInit.BoundShaderState.PixelShaderRHI = PixelShader.GetPixelShader();
			SetGraphicsPipelineState(RHICmdList, GraphicsPSOInit, 0);

			FMobileInstancedLocalLightVS::FParameters ParametersVS;
			ParametersVS.View = View.ViewUniformBuffer;
			ParametersVS.InstancedSphereRadiusScale = SphereRadiusScale;
			ParametersVS.ClipMeshMorphScale = GetLightClipMeshMorphScale();
			SetShaderParameters(RHICmdList, VertexShader, VertexShader.GetVertexShader(), ParametersVS);

			FMobileVisualizeLightTierPS::FParameters ParametersPS;
			ParametersPS.View = View.ViewUniformBuffer;
			ParametersPS.VisualizeTierColor = TierColor;
			SetShaderParameters(RHICmdList, PixelShader, PixelShader.GetPixelShader(), ParametersPS);

			RHICmdList.SetStreamSource(1, InstanceBufferRHI, ByteOffset);
			DrawMesh(RHICmdList, NumInstances);
		};

		const float SphereRadiusScale = GetInstancedSphereRadiusScale();
		FRHIVertexDeclaration* InstanceDecl = GMobileLightRenderingResources.InstanceVertexDeclaration;

		DrawVizBucket(InstanceDecl, SphereVertexShader, &DrawInstancedPointSphere, Offsets.MediumPoint, Buckets.Outside.MediumPoint.Num(), SphereRadiusScale, GMobileLightTierColorMedium);
		DrawVizBucket(InstanceDecl, SphereVertexShader, &DrawInstancedPointSphere, Offsets.FarPoint, Buckets.Outside.FarPoint.Num(), SphereRadiusScale, GMobileLightTierColorFar);
		DrawVizBucket(InstanceDecl, ConeVertexShader, &DrawInstancedSpotCone, Offsets.MediumSpotCone, Buckets.Outside.MediumSpotCone.Num(), SphereRadiusScale, GMobileLightTierColorMedium);
		DrawVizBucket(InstanceDecl, ConeVertexShader, &DrawInstancedSpotCone, Offsets.FarSpotCone, Buckets.Outside.FarSpotCone.Num(), SphereRadiusScale, GMobileLightTierColorFar);
	}
}

static const TCHAR* MobileInstancedLocalLightGlobalPSOCollectorName = TEXT("MobileInstancedLocalLightGlobalPSOCollector");

void MobileInstancedLocalLightGlobalPSOCollector(const FSceneTexturesConfig& SceneTexturesConfig, int32 GlobalPSOCollectorIndex, TArray<FPSOPrecacheData>& PSOInitializers)
{
	const EShaderPlatform ShaderPlatform = SceneTexturesConfig.ShaderPlatform;
	if (!IsMobilePlatform(ShaderPlatform) || !IsMobileDeferredShadingEnabled(ShaderPlatform))
	{
		return;
	}

	FGlobalShaderMap* GlobalShaderMap = GetGlobalShaderMap(ShaderPlatform);

	// Precache PSOs are never required to be present.
	const bool bRequired = false;

	auto GetInstancedVS = [&](bool bCone, bool bClipPlanes) -> FRHIVertexShader*
	{
		FMobileInstancedLocalLightVS::FPermutationDomain Perm;
		Perm.Set<FMobileInstancedLocalLightVS::FRadialLightTypeDim>(bCone ? LIGHT_TYPE_SPOT : LIGHT_TYPE_POINT);
		Perm.Set<FMobileInstancedLocalLightVS::FLightClipPlanesDim>(bClipPlanes);
		TShaderMapRef<FMobileInstancedLocalLightVS> VertexShader(GlobalShaderMap, Perm);
		return VertexShader.GetVertexShader(bRequired);
	};

	FRHIVertexDeclaration* InstanceDecl = GMobileLightRenderingResources.InstanceVertexDeclaration;

	auto AddPSOInitializer = [&](FRHIVertexShader* RHIVertexShader, FRHIVertexDeclaration* VertexDeclaration, bool bFarTier, bool bSpotLight, bool bReverseCulling, bool bCameraInside, bool bClipPlanes)
	{
		if (RHIVertexShader == nullptr || VertexDeclaration == nullptr)
		{
			return;
		}

		FMobileInstancedLocalLightPS::FPermutationDomain PermutationVectorPS;
		PermutationVectorPS.Set<FMobileInstancedLocalLightPS::FFarTier>(bFarTier);
		PermutationVectorPS.Set<FMobileInstancedLocalLightPS::FRadialLightTypeDim>(bSpotLight ? LIGHT_TYPE_SPOT : LIGHT_TYPE_POINT);
		PermutationVectorPS.Set<FMobileInstancedLocalLightPS::FLightClipPlanesDim>(bClipPlanes);
		TShaderMapRef<FMobileInstancedLocalLightPS> PixelShader(GlobalShaderMap, PermutationVectorPS);

		FRHIPixelShader* RHIPixelShader = PixelShader.GetPixelShader(bRequired);
		if (RHIPixelShader == nullptr)
		{
			return;
		}

		// Must match RenderInstancedLocalLights pipeline state exactly.
		FGraphicsPipelineStateInitializer GraphicsPSOInit;
		GraphicsPSOInit.BlendState = TStaticBlendState<CW_RGB, BO_Add, BF_One, BF_One, BO_Add, BF_One, BF_One>::GetRHI();
		GraphicsPSOInit.RasterizerState = bCameraInside
			? (bReverseCulling ? TStaticRasterizerState<FM_Solid, CM_CW>::GetRHI() : TStaticRasterizerState<FM_Solid, CM_CCW>::GetRHI())
			: (bReverseCulling ? TStaticRasterizerState<FM_Solid, CM_CCW>::GetRHI() : TStaticRasterizerState<FM_Solid, CM_CW>::GetRHI());
		GraphicsPSOInit.DepthStencilState = bCameraInside
			? TStaticDepthStencilState<
				false, CF_Always,
				true, CF_Equal, SO_Keep, SO_Keep, SO_Keep,
				false, CF_Always, SO_Keep, SO_Keep, SO_Keep,
				GET_STENCIL_BIT_MASK(MOBILE_DEFAULTLIT, 1) | STENCIL_LIGHTING_CHANNELS_MASK(1u << 0), 0x00>::GetRHI()
			: TStaticDepthStencilState<
				false, CF_DepthNearOrEqual,
				true, CF_Equal, SO_Keep, SO_Keep, SO_Keep,
				false, CF_Always, SO_Keep, SO_Keep, SO_Keep,
				GET_STENCIL_BIT_MASK(MOBILE_DEFAULTLIT, 1) | STENCIL_LIGHTING_CHANNELS_MASK(1u << 0), 0x00>::GetRHI();
		GraphicsPSOInit.BoundShaderState.VertexDeclarationRHI = VertexDeclaration;
		GraphicsPSOInit.BoundShaderState.VertexShaderRHI = RHIVertexShader;
		GraphicsPSOInit.BoundShaderState.PixelShaderRHI = RHIPixelShader;
		GraphicsPSOInit.PrimitiveType = PT_TriangleList;

		FGraphicsPipelineRenderTargetsInfo RenderTargetsInfo;
		RenderTargetsInfo.NumSamples = 1;
		if (MobileAllowFramebufferFetch(ShaderPlatform))
		{
			SetupGBufferRenderTargetInfo(SceneTexturesConfig, RenderTargetsInfo, false /*bSetupDepthStencil*/);
		}
		else
		{
			AddRenderTargetInfo(SceneTexturesConfig.ColorFormat, SceneTexturesConfig.ColorCreateFlags, RenderTargetsInfo);
		}

		SetupDepthStencilInfo(PF_DepthStencil, SceneTexturesConfig.DepthCreateFlags, ERenderTargetLoadAction::ELoad,
			ERenderTargetLoadAction::ELoad, FExclusiveDepthStencil::DepthRead_StencilWrite, RenderTargetsInfo);

		GraphicsPSOInit.StatePrecachePSOHash = RHIComputeStatePrecachePSOHash(GraphicsPSOInit);
		ApplyTargetsInfo(GraphicsPSOInit, RenderTargetsInfo);

		GraphicsPSOInit.SubpassIndex = 0;
		GraphicsPSOInit.SubpassHint = ESubpassHint::None;
		if (MobileAllowFramebufferFetch(ShaderPlatform))
		{
			GraphicsPSOInit.SubpassIndex = 2;
			GraphicsPSOInit.SubpassHint = ESubpassHint::DeferredShadingSubpass;
		}

		FPSOPrecacheData PSOPrecacheData;
		PSOPrecacheData.bRequired = true;
		PSOPrecacheData.Type = FPSOPrecacheData::EType::Graphics;
		PSOPrecacheData.GraphicsPSOInitializer = GraphicsPSOInit;
#if PSO_PRECACHING_VALIDATE
		PSOPrecacheData.PSOCollectorIndex = GlobalPSOCollectorIndex;
		PSOPrecacheData.VertexFactoryType = nullptr;
#endif // PSO_PRECACHING_VALIDATE

		PSOInitializers.Add(MoveTemp(PSOPrecacheData));
	};

	// Sphere VS + point PS, cone VS + spot PS, x medium/far, x both cull modes (reverse culling in mirrored views),
	// x camera outside/inside, x clipping planes (a per-light opt-in, so both runs of every bucket must be covered).
	for (int32 ClipPlanes = 0; ClipPlanes < 2; ++ClipPlanes)
	{
		const bool bClipPlanes = (ClipPlanes != 0);
		FRHIVertexShader* SphereVS = GetInstancedVS(/*bCone*/ false, bClipPlanes);
		FRHIVertexShader* ConeVS = GetInstancedVS(/*bCone*/ true, bClipPlanes);

		for (int32 CameraInside = 0; CameraInside < 2; ++CameraInside)
		{
			const bool bCameraInside = (CameraInside != 0);
			for (int32 ReverseCulling = 0; ReverseCulling < 2; ++ReverseCulling)
			{
				const bool bReverseCulling = (ReverseCulling != 0);
				AddPSOInitializer(SphereVS, InstanceDecl, /*bFarTier*/ false, /*bSpotLight*/ false, bReverseCulling, bCameraInside, bClipPlanes);
				AddPSOInitializer(SphereVS, InstanceDecl, /*bFarTier*/ true, /*bSpotLight*/ false, bReverseCulling, bCameraInside, bClipPlanes);
				AddPSOInitializer(ConeVS, InstanceDecl, /*bFarTier*/ false, /*bSpotLight*/ true, bReverseCulling, bCameraInside, bClipPlanes);
				AddPSOInitializer(ConeVS, InstanceDecl, /*bFarTier*/ true, /*bSpotLight*/ true, bReverseCulling, bCameraInside, bClipPlanes);
			}
		}
	}
}

FRegisterGlobalPSOCollectorFunction RegisterMobileInstancedLocalLightGlobalPSOCollector(&MobileInstancedLocalLightGlobalPSOCollector, MobileInstancedLocalLightGlobalPSOCollectorName);
