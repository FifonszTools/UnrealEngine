// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "ViewDebug.h"

#include "SkeletalRenderPublic.h"
#include "Kismet/GameplayStatics.h"

#if !UE_BUILD_SHIPPING

#include "ScenePrivate.h"
#include "ScenePrimitiveDataRenderer.h"
#include "SceneInterface.h"
#include "SceneView.h"
#include "Materials/Material.h"
#include "MaterialShared.h"
#include "ProfilingDebugging/DiagnosticTable.h"
#include "Engine/StaticMesh.h"
#include "Engine/SkeletalMesh.h"
#include "Engine/LocalPlayer.h"
#include "Engine/GameViewportClient.h"
#include "Slate/SceneViewport.h"
#include "UnrealClient.h"
#include "Materials/MaterialInterface.h"
#include "Components/PrimitiveComponent.h"
#include "Components/StaticMeshComponent.h"
#include "Components/SkeletalMeshComponent.h"
#include "StaticMeshResources.h"
#include "SceneManagement.h"
#include "CachedSystemScalabilityCVars.h"
#include "RenderCore.h"
#include "Misc/Paths.h"

DEFINE_LOG_CATEGORY_STATIC(LogPrimitiveDump, Log, All);

// Arguments of the next DumpDetailedPrimitives (file name suffix, -log): render thread only, handed over by a render command, cleared once the dump is written
static FString GDumpDetailedPrimitivesSuffix;
static bool GDumpDetailedPrimitivesToLog = false;

static bool bDumpPrimitiveDrawCallsNextFrame = false;
static bool bDumpDetailedPrimitivesNextFrame = false;

static FAutoConsoleCommand CVarDumpPrimitives(
	TEXT("DumpPrimitiveDrawCalls"),
	TEXT("Writes the draw call count of all primitives tracked by the PrimitiveDebugger to a CSV file"),
	FConsoleCommandDelegate::CreateStatic([] { bDumpPrimitiveDrawCallsNextFrame = true; }),
	ECVF_Default);

static FAutoConsoleCommand CVarDrawPrimitiveDebugData(
	TEXT("DumpDetailedPrimitives"),
	TEXT("Writes the detailed information of all primitives tracked by the PrimitiveDebugger to a CSV file. Optional args: <FileNameSuffix> and -log (echo rows to the log)"),
	FConsoleCommandWithArgsDelegate::CreateStatic([](const TArray<FString>& Args)
	{
		FString Suffix;
		bool bToLog = false;
		for (const FString& Arg : Args)
		{
			if (Arg.Equals(TEXT("-log"), ESearchCase::IgnoreCase))
			{
				bToLog = true;
			}
			else if (Suffix.IsEmpty())
			{
				Suffix = FPaths::MakeValidFileName(Arg);		// used as given: callers look the file up by this exact name
				if (Suffix.IsEmpty())
				{
					UE_LOGF(LogPrimitiveDump, Warning, "DumpDetailedPrimitives: suffix '%ls' has no valid file name character, the dump gets a date/time name", *Arg);
				}
			}
		}
		ENQUEUE_RENDER_COMMAND(CmdDumpDetailedPrimitives)(
			[Suffix = MoveTemp(Suffix), bToLog](const FRHICommandListImmediate& RHICmdList)
			{
				GDumpDetailedPrimitivesSuffix = Suffix;
				GDumpDetailedPrimitivesToLog = bToLog;
				bDumpDetailedPrimitivesNextFrame = true;
			});
	}),
	ECVF_Default);

FViewDebugInfo FViewDebugInfo::Instance;

FViewDebugInfo::FViewDebugInfo()
{
	bHasEverUpdated = false;
	bIsOutdated = true;
	bShouldUpdate = false;
	bShouldCaptureSingleFrame = false;
	bShouldClearCapturedData = false;
}

int32 FViewDebugInfo::FPrimitiveInfo::ComputeCurrentLODIndex(int32 PlayerIndex, int32 ViewIndex) const
{
	check(IsInGameThread());
	if (!IsPrimitiveValid() || !ComponentInterface->GetSceneProxy()) return INDEX_NONE;
	if (const USkinnedMeshComponent* SkinnedMesh = ComponentInterface->GetUObject<USkinnedMeshComponent>())
	{
		if (SkinnedMesh->MeshObject)
		{
			// Skinned meshes do not implement the GetLOD function for proxies, instead grab it from the mesh object
			return SkinnedMesh->MeshObject->GetLOD();
		}
	}
	APlayerController* PlayerController = UGameplayStatics::GetPlayerController(Owner.Get(), PlayerIndex);
	if (!IsValid(PlayerController))
	{
		return INDEX_NONE;
	}
	ULocalPlayer* LocalPlayer = Cast<ULocalPlayer>(PlayerController->Player);
	if (IsValid(LocalPlayer) && IsValid(LocalPlayer->ViewportClient))
	{
		// see: AHUD::GetCoordinateOffset() and UGameViewportClient::Draw(const FViewportDrawContext& DrawContext)
		
		// Create a view family for the game viewport
		FSceneViewFamilyContext ViewFamily(FSceneViewFamily::ConstructionValues(
			LocalPlayer->ViewportClient->Viewport,
			Owner->GetWorld()->Scene,
			LocalPlayer->ViewportClient->EngineShowFlags)
			.SetRealtimeUpdate(false));

		// Calculate a view where the player is
		FVector ViewLocation;
		FRotator ViewRotation;
		const FSceneView* SceneView = LocalPlayer->CalcSceneView(&ViewFamily, /*out*/ ViewLocation, /*out*/ ViewRotation, LocalPlayer->ViewportClient->Viewport, nullptr, ViewIndex);

		const int32 LOD = SceneView ? ComponentInterface->GetSceneProxy()->GetLOD(SceneView) : INDEX_NONE;

		if (IsLODIndexValid(LOD))
		{
			return LOD;
		}
	}
	return INDEX_NONE;
}

void FViewDebugInfo::ProcessPrimitive(FPrimitiveSceneInfo* PrimitiveSceneInfo, const FViewInfo& View, FScene* Scene, IPrimitiveComponent* DebugComponentInterface)
{
	if (!DebugComponentInterface || !DebugComponentInterface->IsRegistered() || !PrimitiveSceneInfo || !PrimitiveSceneInfo->Proxy)
	{
		return;
	}
	UObject* Owner = DebugComponentInterface->GetOwner();
	if (!IsValid(Owner)) return;
	FString FullName = DebugComponentInterface->GetName();
	
	FPrimitiveStats Stats;
	DebugComponentInterface->GetPrimitiveStats(Stats);
	
	TArray<TWeakObjectPtr<UMaterialInterface>> Materials;
	UMaterialInterface* OverlayMaterial = nullptr;
	int32 CurrentLOD = PrimitiveSceneInfo->Proxy->GetLOD(&View);
	
	if (const UPrimitiveComponent* DebugComponent = DebugComponentInterface->GetUObject<UPrimitiveComponent>())
	{
		const int32 NumMaterials = DebugComponent->GetNumMaterials();
		Materials.Reserve(NumMaterials);
		for (int32 Idx = 0; Idx < NumMaterials; Idx++)
		{
			if (UMaterialInterface* MaterialInterface = DebugComponent->GetMaterial(Idx))
			{
				Materials.Add(MaterialInterface);
			}
		}

		if (const UMeshComponent* MeshComponent = Cast<UMeshComponent>(DebugComponent))
		{
			OverlayMaterial = MeshComponent->GetOverlayMaterial();
			if (const USkinnedMeshComponent* SkinnedMeshComponent = Cast<USkinnedMeshComponent>(MeshComponent))
			{
				//CurrentLOD = SkinnedMeshComponent->GetPredictedLODLevel();
				if (SkinnedMeshComponent->MeshObject)		// released on the game thread before the proxy leaves the scene
				{
					CurrentLOD = SkinnedMeshComponent->MeshObject->GetLOD();
				}
			}
		}
	}

	FPrimitiveInfo PrimitiveInfo = {
		Owner,
		PrimitiveSceneInfo->PrimitiveComponentId,
		DebugComponentInterface,
		DebugComponentInterface->GetUObject(),
		PrimitiveSceneInfo,
		MoveTemp(FullName),
		MoveTemp(Stats),
		MoveTemp(Materials),
		OverlayMaterial,
		CurrentLOD
	};

	// Inputs of the static mesh LOD selection (ComputeStaticMeshLOD), from the view it uses: projected bounds diameter, threshold scale, and below the asset thresholds
	const FSceneView& LODView = GetLODView(View);
	const FBoxSphereBounds& Bounds = PrimitiveSceneInfo->Proxy->GetBounds();
	PrimitiveInfo.BoundsRadius = Bounds.SphereRadius;
	PrimitiveInfo.ViewDistance = FVector::Distance(Bounds.Origin, LODView.ViewMatrices.GetViewOrigin());
	PrimitiveInfo.ScreenSizeAtLastCapture = ComputeBoundsScreenSize(FVector4(Bounds.Origin, 1.0), Bounds.SphereRadius, LODView);
	PrimitiveInfo.LODScaleAtLastCapture = GetCachedScalabilityCVars().StaticMeshLODDistanceScale * PrimitiveSceneInfo->Proxy->GetLodScreenSizeScale() * LODView.LODDistanceFactor;
	PrimitiveInfo.ViewHeightAtLastCapture = View.ViewRect.Height();
	PrimitiveInfo.ResourceName = PrimitiveSceneInfo->Proxy->GetResourceName();
	// Proxy instance data covers every instanced proxy type (ISM, instanced skinned, Nanite)
	PrimitiveInfo.NumInstances = FMath::Max(1, PrimitiveSceneInfo->Proxy->GetInstanceDataHeader().NumInstances);
	if (const UStaticMeshComponent* StaticMeshComponent = DebugComponentInterface->GetUObject<UStaticMeshComponent>())
	{
		if (const UStaticMesh* StaticMesh = StaticMeshComponent->GetStaticMesh())
		{
			// Forced LOD as FStaticMeshSceneProxy::GetLOD applies it, 1-based like ForcedLodModel (0 = none): r.ForceLOD first, then the component
			const int32 CVarForcedLOD = GetCVarForceLOD_AnyThread();
			PrimitiveInfo.ForcedLOD = CVarForcedLOD >= 0 ? CVarForcedLOD + 1 : StaticMeshComponent->ForcedLodModel;
			if (const FStaticMeshRenderData* RenderData = StaticMesh->GetRenderData())
			{
				// The clamp the proxy applies (ClampedMinLOD): component override or asset MinLOD, not below the first LOD that has vertices
				int32 FirstAvailableLOD = 0;
				while (FirstAvailableLOD < RenderData->LODResources.Num() - 1 && RenderData->LODResources[FirstAvailableLOD].GetNumVertices() == 0)
				{
					FirstAvailableLOD++;
				}
				const int32 EffectiveMinLOD = StaticMeshComponent->bOverrideMinLOD ? StaticMeshComponent->MinLOD : StaticMesh->GetMinLODIdx();
				PrimitiveInfo.MinLOD = FMath::Clamp(EffectiveMinLOD, FirstAvailableLOD, RenderData->LODResources.Num() - 1);
				PrimitiveInfo.LODScreenSizes.Reserve(RenderData->LODResources.Num());
				for (int32 LODIndex = 0; LODIndex < RenderData->LODResources.Num(); LODIndex++)
				{
					PrimitiveInfo.LODScreenSizes.Add(RenderData->ScreenSize[LODIndex].GetValue());
				}
			}
		}
	}

	Primitives.Add(PrimitiveSceneInfo->PrimitiveComponentId, MoveTemp(PrimitiveInfo));
}

void FViewDebugInfo::DumpToCSV() const
{
	DumpToCSV(FString(), false);
}

void FViewDebugInfo::DumpToCSV(const FString& InFileTag, bool bLogRows) const
{
	const FString FileTag = InFileTag.IsEmpty() ? FDateTime::Now().ToString() : InFileTag;
	const FString OutputPath = FPaths::ProfilingDir() / TEXT("Primitives") / FString::Printf(TEXT("PrimitivesDetailed-%s.csv"), *FileTag);
	const bool bSuppressViewer = true;
	FDiagnosticTableViewer DrawViewer(*OutputPath, bSuppressViewer);
	// Static mesh LOD selection: LODScreenSizes x LODScale against ScreenSize, clamped to MinLOD, overridden by ForcedLOD
	const TCHAR* Columns[] = { TEXT("Name"), TEXT("Asset"), TEXT("ActorClass"), TEXT("Actor"), TEXT("Location"), TEXT("NumMaterials"), TEXT("Materials"), TEXT("NumDraws"), TEXT("LOD"), TEXT("Triangles"),
		TEXT("ScreenSize"), TEXT("LODScale"), TEXT("BoundsRadius"), TEXT("Distance"), TEXT("Instances"), TEXT("ViewHeight"), TEXT("MinLOD"), TEXT("ForcedLOD"), TEXT("NumLODs"), TEXT("LODTriangles"), TEXT("LODScreenSizes") };
	FString Header;
	for (const TCHAR* Column : Columns)
	{
		DrawViewer.AddColumn(TEXT("%s"), Column);
		Header += FString::Printf(TEXT("%s%s"), Header.IsEmpty() ? TEXT("") : TEXT(" | "), Column);
	}
	DrawViewer.CycleRow();
	if (bLogRows)
	{
		UE_LOGF(LogPrimitiveDump, Display, "PrimDumpBegin %ls | %ls", *FileTag, *Header);
	}

	FRWScopeLock ScopeLock(Lock, SLT_ReadOnly);
	const FPrimitiveSceneInfo* LastPrimitiveSceneInfo = nullptr;
	int32 NumRows = 0;
	for (const TTuple<FPrimitiveComponentId, FPrimitiveInfo>& Entry : Primitives)
	{
		const FPrimitiveInfo& Primitive = Entry.Value;
		if (Primitive.PrimitiveSceneInfo != LastPrimitiveSceneInfo)
		{
			// The debugger UI dumps from the game thread, scene renders from the render thread, which can't compute the LOD from game thread state.
			const FPrimitiveLODStats* Stats = IsInGameThread() ? Primitive.GetCurrentLOD() : Primitive.GetLOD(Primitive.LODAtLastCapture);
			TArray<FString> Cells;
			Cells.Add(Primitive.Name);
			Cells.Add(Primitive.ResourceName.ToString());
			Cells.Add(Primitive.Owner.IsValid() ? Primitive.Owner->GetClass()->GetName() : FString());
			Cells.Add(Primitive.Owner.IsValid() ? Primitive.Owner->GetFullName() : FString());
			Cells.Add(Primitive.IsPrimitiveValid() ? FString::Printf(TEXT("{%s}"), *Primitive.GetPrimitiveLocation().ToString()) : FString());
			Cells.Add(FString::Printf(TEXT("%d"), Primitive.Materials.Num()));
			FString Materials = "[";
			for (int i = 0; i < Primitive.Materials.Num(); i++)
			{
				if (Primitive.Materials[i].IsValid() && Primitive.Materials[i]->GetMaterial())
				{
					Materials += Primitive.Materials[i]->GetMaterial()->GetName();
				}
				else
				{
					Materials += "Null";
				}

				if (i < Primitive.Materials.Num() - 1)
				{
					Materials += ", ";
				}
			}
			Materials += "]";
			Cells.Add(Materials);
			Cells.Add(FString::Printf(TEXT("%d"), Stats ? Stats->GetDrawCount() : 0));
			Cells.Add(FString::Printf(TEXT("%d"), Stats ? Stats->LODIndex : -1));
			Cells.Add(FString::Printf(TEXT("%u"), Stats ? Stats->Triangles : 0));
			Cells.Add(FString::Printf(TEXT("%.5f"), Primitive.ScreenSizeAtLastCapture));
			Cells.Add(FString::Printf(TEXT("%.3f"), Primitive.LODScaleAtLastCapture));
			Cells.Add(FString::Printf(TEXT("%.1f"), Primitive.BoundsRadius));
			Cells.Add(FString::Printf(TEXT("%.1f"), Primitive.ViewDistance));
			Cells.Add(FString::Printf(TEXT("%d"), Primitive.NumInstances));
			Cells.Add(FString::Printf(TEXT("%d"), Primitive.ViewHeightAtLastCapture));
			Cells.Add(FString::Printf(TEXT("%d"), Primitive.MinLOD));
			Cells.Add(FString::Printf(TEXT("%d"), Primitive.ForcedLOD));
			Cells.Add(FString::Printf(TEXT("%d"), Primitive.GetNumLODs()));

			FString LODTriangles;
			for (int32 LODIndex = 0; LODIndex < Primitive.GetNumLODs(); LODIndex++)
			{
				LODTriangles += FString::Printf(TEXT("%s%u"), LODIndex ? TEXT(";") : TEXT(""), Primitive.Stats.LODStats[LODIndex].Triangles);
			}
			Cells.Add(LODTriangles);
			FString LODScreenSizes;
			for (int32 LODIndex = 0; LODIndex < Primitive.LODScreenSizes.Num(); LODIndex++)
			{
				LODScreenSizes += FString::Printf(TEXT("%s%.4f"), LODIndex ? TEXT(";") : TEXT(""), Primitive.LODScreenSizes[LODIndex]);
			}
			Cells.Add(LODScreenSizes);

			check(Cells.Num() == UE_ARRAY_COUNT(Columns));
			for (const FString& Cell : Cells)
			{
				DrawViewer.AddColumn(TEXT("%s"), *Cell);		// AddColumn is printf-style
			}
			DrawViewer.CycleRow();
			if (bLogRows)
			{
				UE_LOGF(LogPrimitiveDump, Display, "PrimDump %ls | %ls", *FileTag, *FString::Join(Cells, TEXT(" | ")));
			}
			NumRows++;

			LastPrimitiveSceneInfo = Primitive.PrimitiveSceneInfo;
		}
	}
	if (bLogRows)
	{
		UE_LOGF(LogPrimitiveDump, Display, "PrimDumpEnd %ls | %d primitives | %ls", *FileTag, NumRows, *OutputPath);
	}
}

void FViewDebugInfo::CaptureNextFrame()
{
	ENQUEUE_RENDER_COMMAND(CmdShouldCaptureNextFrame)(
		[this](const FRHICommandListImmediate& RHICmdList)
		{
			bShouldCaptureSingleFrame = true;
			bShouldUpdate = true;
		});
}

void FViewDebugInfo::EnableLiveCapture()
{
	ENQUEUE_RENDER_COMMAND(CmdEnableLiveDebugCapture)(
    	[this](const FRHICommandListImmediate& RHICmdList)
    	{
    		bShouldCaptureSingleFrame = false;
    		bShouldUpdate = true;
    	});
}

void FViewDebugInfo::DisableLiveCapture()
{
	ENQUEUE_RENDER_COMMAND(CmdDisableLiveDebugCapture)(
    	[this](const FRHICommandListImmediate& RHICmdList)
    	{
    		bShouldCaptureSingleFrame = false;
    		bShouldUpdate = false;
    	});
}

void FViewDebugInfo::ClearCaptureData()
{
	ENQUEUE_RENDER_COMMAND(CmdShouldCaptureNextFrame)(
		[this](const FRHICommandListImmediate& RHICmdList)
		{
			bShouldClearCapturedData = true;
		});
}

bool FViewDebugInfo::HasEverUpdated() const
{
	FRWScopeLock ScopeLock(Lock, SLT_ReadOnly);
	return bHasEverUpdated;
}

bool FViewDebugInfo::IsOutOfDate() const
{
	FRWScopeLock ScopeLock(Lock, SLT_ReadOnly);
	return bIsOutdated;
}

void FViewDebugInfo::ProcessPrimitives(FScene* Scene, const FViewInfo& View, const FViewCommands& ViewCommands)
{
	// Game views only: a scene or reflection capture rendered the same frame would consume the one-shot dumps and describe its own view
	if (View.bIsSceneCapture || View.bIsReflectionCapture || View.bIsPlanarReflection)
	{
		return;
	}

	if (bDumpPrimitiveDrawCallsNextFrame)
	{
		bDumpPrimitiveDrawCallsNextFrame = false;
		DumpDrawCallsToCSV();
	}

	{
		FRWScopeLock ScopeLock(Lock, SLT_Write);
		bIsOutdated = true;

		if (bShouldClearCapturedData)
		{
			Primitives.Empty();
			bShouldClearCapturedData = false;
		}
		
		if (!bShouldUpdate && !bDumpDetailedPrimitivesNextFrame)
		{
			return;
		}

		if (bShouldCaptureSingleFrame)
		{
			bShouldCaptureSingleFrame = false;
			bShouldUpdate = false;
		}
		
		Primitives.Empty();

		const auto SceneInfos = Scene->PrimitiveData.SceneInfos.GetReadView();
		for (FSceneRendererPrimitiveBitArray::FIterator BitIt(View.PrimitiveVisibilityMap); BitIt; ++BitIt)
		{
			FPrimitiveSceneInfo* PrimitiveSceneInfo = SceneInfos[BitIt.GetIndex()];
			ProcessPrimitive(PrimitiveSceneInfo, View, Scene, PrimitiveSceneInfo->GetComponentInterfaceForDebugOnly());
		}

		bHasEverUpdated = true;
		bIsOutdated = false;
	}
	AsyncTask(ENamedThreads::GameThread, [this]()
	{
		OnUpdate.Broadcast();
	});

	if (bDumpDetailedPrimitivesNextFrame)
	{
		DumpToCSV(GDumpDetailedPrimitivesSuffix, GDumpDetailedPrimitivesToLog);
		// one-shot arguments
		GDumpDetailedPrimitivesSuffix.Reset();
		GDumpDetailedPrimitivesToLog = false;
		bDumpDetailedPrimitivesNextFrame = false;
	}
}

void FViewDebugInfo::DumpDrawCallsToCSV()
{
	const FString OutputPath = FPaths::ProfilingDir() / TEXT("Primitives") / FString::Printf(TEXT("Primitives-%s.csv"), *FDateTime::Now().ToString());
	const bool bSuppressViewer = true;
	FDiagnosticTableViewer DrawViewer(*OutputPath, bSuppressViewer);
	DrawViewer.AddColumn(TEXT("Name"));
	DrawViewer.AddColumn(TEXT("NumDraws"));
	DrawViewer.CycleRow();

	FRWScopeLock ScopeLock(Lock, SLT_ReadOnly);
	const FPrimitiveSceneInfo* LastPrimitiveSceneInfo = nullptr;
	for (const TTuple<FPrimitiveComponentId, FPrimitiveInfo>& Entry : Primitives)
	{
		const FPrimitiveInfo& Primitive = Entry.Value;
		if (Primitive.PrimitiveSceneInfo != LastPrimitiveSceneInfo)
		{
			const FPrimitiveLODStats* Stats = Primitive.GetLOD(Primitive.LODAtLastCapture);
			DrawViewer.AddColumn(TEXT("%s"), *Primitive.Name);
			DrawViewer.AddColumn(*FString::Printf(TEXT("%d"), Stats ? Stats->GetDrawCount() : 0));
			DrawViewer.CycleRow();

			LastPrimitiveSceneInfo = Primitive.PrimitiveSceneInfo;
		}
	}
}
#endif