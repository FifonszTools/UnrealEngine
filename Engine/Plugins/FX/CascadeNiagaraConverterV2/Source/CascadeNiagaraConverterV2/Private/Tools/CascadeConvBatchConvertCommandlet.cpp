// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Tools/CascadeConvBatchConvertCommandlet.h"
#include "ShowFlags/LightingShowFlags.h"
#include "ShowFlags/PostProcessShowFlags.h"

#include "CascadeNiagaraConverterV2Module.h"
#include "CascadeToNiagaraConverterV2.h"
#include "Tools/CascadeConvConversionReport.h"
#include "Tools/CascadeConvLWEClassifier.h"
#include "Tools/CascadeConvTestSkeletalMesh.h"

#include "Animation/SkeletalMeshActor.h"
#include "AssetCompilingManager.h"
#include "AssetRegistry/AssetRegistryModule.h"
#include "AssetRegistry/ARFilter.h"
#include "CascadeInternalUtils.h"
#include "Framework/Application/SlateApplication.h"
#include "Interfaces/ISlateRHIRendererModule.h"
#include "CanvasTypes.h"
#include "Components/DirectionalLightComponent.h"
#include "Components/SkeletalMeshComponent.h"
#include "Engine/DirectionalLight.h"
#include "Engine/Engine.h"
#include "Engine/SkeletalMesh.h"
#include "Engine/TextureRenderTarget2D.h"
#include "CustomResourcePool.h"
#include "Engine/World.h"
#include "EngineModule.h"
#include "FXSystem.h"
#include "GameFramework/Actor.h"
#include "ImageUtils.h"
#include "HAL/PlatformFileManager.h"
#include "LegacyScreenPercentageDriver.h"
#include "Materials/MaterialInterface.h"
#include "Materials/MaterialShaderJobs.h"
#include "Misc/App.h"
#include "Misc/FileHelper.h"
#include "Misc/Parse.h"
#include "Misc/Paths.h"
#include "PreviewScene.h"
#include "RendererInterface.h"
#include "RenderGraphBuilder.h"
#include "RenderingThread.h"
#include "RenderTargetPool.h"
#include "SceneInterface.h"
#include "SceneView.h"
#include "Serialization/JsonSerializer.h"
#include "Serialization/JsonWriter.h"
#include "TextureResource.h"
#include "UObject/SavePackage.h"

#include "NiagaraComponent.h"
#include "NiagaraMeshRendererProperties.h"
#include "NiagaraScript.h"
#include "NiagaraSimCache.h"
#include "NiagaraSystem.h"
#include "NiagaraSystemImpl.h"
#include "ParticleEmitterInstances.h"
#include "ParticleHelper.h"
#include "Particles/Location/ParticleModuleLocationBoneSocket.h"
#include "Particles/Location/ParticleModuleLocationSkelVertSurface.h"
#include "Particles/ParticleEmitter.h"
#include "Particles/ParticleLODLevel.h"
#include "Particles/ParticleModule.h"
#include "Particles/ParticleModuleRequired.h"
#include "Particles/ParticleSystem.h"
#include "Particles/ParticleSystemComponent.h"
#include "Particles/TypeData/ParticleModuleTypeDataBase.h"
#include "Particles/TypeData/ParticleModuleTypeDataMesh.h"
#include "Particles/TypeData/ParticleModuleTypeDataGpu.h"

namespace CascadeConvBatchConvertCommandletPrivate
{
	// Instance-major: Values[Instance * NumComponents + Component].
	struct FAttributeSamples
	{
		int32 NumComponents = 0;
		TArray<float> Values;
	};

	struct FEmitterSamples
	{
		// Set when Cascade GPU particles could not be read back from the simulation's textures.
		bool bUnreadable = false;
		int32 Count = 0;
		TMap<FString, FAttributeSamples> Attributes;
	};

	using FSystemSamples = TMap<FString, FEmitterSamples>;

	struct FAttributeFrame
	{
		int32 Frame = 0;
		float SimSeconds = 0.0f;
		FSystemSamples Cascade;
		FSystemSamples Niagara;
	};

	void AddValues(FEmitterSamples& Emitter, const TCHAR* Name, std::initializer_list<float> Values)
	{
		FAttributeSamples& Samples = Emitter.Attributes.FindOrAdd(Name);
		Samples.NumComponents = static_cast<int32>(Values.size());
		Samples.Values.Append(Values);
	}

	// Speed is compared on its own, as per-component velocity statistics can't bound how fast particles go.
	void AddSpeeds(FSystemSamples& System)
	{
		for (TPair<FString, FEmitterSamples>& Pair : System)
		{
			const FAttributeSamples* Velocity = Pair.Value.Attributes.Find(TEXT("Velocity"));
			if (Velocity == nullptr || Velocity->NumComponents != 3)
			{
				continue;
			}
			TArray<float> Speeds;
			Speeds.Reserve(Velocity->Values.Num() / 3);
			for (int32 Index = 0; Index + 2 < Velocity->Values.Num(); Index += 3)
			{
				Speeds.Add(FVector3f(Velocity->Values[Index], Velocity->Values[Index + 1], Velocity->Values[Index + 2]).Size());
			}
			FAttributeSamples& Samples = Pair.Value.Attributes.FindOrAdd(TEXT("Speed"));
			Samples.NumComponents = 1;
			Samples.Values = MoveTemp(Speeds);
		}
	}

	FSystemSamples SampleCascade(const UParticleSystemComponent* Component)
	{
		FSystemSamples Result;
		TMap<FName, int32> NameUseCounts;
		// Cascade's renderers multiply every size by the component scale, so report the drawn size.
		const FTransform& ComponentTransform = Component->GetComponentTransform();
		const FVector OwnerScale = ComponentTransform.GetScale3D();
		for (const FParticleEmitterInstance* Instance : Component->EmitterInstances)
		{
			if (Instance == nullptr || Instance->SpriteTemplate == nullptr)
			{
				continue;
			}

			// Duplicate Cascade names become Name001, Name002... to line up with Niagara's unique emitter names.
			const FName BaseName = Instance->SpriteTemplate->GetEmitterName();
			int32& UseCount = NameUseCounts.FindOrAdd(BaseName);
			const FString EmitterName = UseCount == 0 ? BaseName.ToString() : FString::Printf(TEXT("%ls%03d"), *BaseName.ToString(), UseCount);
			++UseCount;

			FEmitterSamples& Emitter = Result.FindOrAdd(EmitterName);
			if (Instance->CurrentLODLevel != nullptr && Cast<UParticleModuleTypeDataGpu>(Instance->CurrentLODLevel->TypeDataModule) != nullptr)
			{
				// GPU particles are read back from the simulation's state textures: position, velocity and relative time only.
				TArray<FVector4> Positions;
				TArray<FVector3f> Velocities;
				if (!FCascadeInternalUtils::ReadbackGPUParticles(*Instance, Positions, Velocities))
				{
					Emitter.bUnreadable = true;
					continue;
				}
				// The GPU simulation runs in LOD 0's space, whichever LOD is current.
				const UParticleLODLevel* Lod0 = Instance->SpriteTemplate->GetLODLevel(0);
				const UParticleModuleRequired* Required = Lod0 != nullptr ? Lod0->RequiredModule.Get() : nullptr;
				const bool bLocalSpace = Required != nullptr && Required->bUseLocalSpace;
				Emitter.Count += Positions.Num();
				for (int32 ParticleIndex = 0; ParticleIndex < Positions.Num(); ++ParticleIndex)
				{
					const FVector Location(Positions[ParticleIndex]);
					const FVector WorldLocation = bLocalSpace ? ComponentTransform.TransformPosition(Location) : Location;
					AddValues(Emitter, TEXT("Position"), { float(WorldLocation.X), float(WorldLocation.Y), float(WorldLocation.Z) });
					AddValues(Emitter, TEXT("Velocity"), { Velocities[ParticleIndex].X, Velocities[ParticleIndex].Y, Velocities[ParticleIndex].Z });
					AddValues(Emitter, TEXT("NormalizedAge"), { float(Positions[ParticleIndex].W) });
				}
				continue;
			}
			if (Instance->ParticleData == nullptr || Instance->ParticleIndices == nullptr)
			{
				continue;
			}

			Emitter.Count += Instance->ActiveParticles;
			const UParticleModuleRequired* Required = Instance->CurrentLODLevel != nullptr ? Instance->CurrentLODLevel->RequiredModule.Get() : nullptr;
			const bool bLocalSpace = Required != nullptr && Required->bUseLocalSpace;
			// Square sprite alignments draw Size.X on both axes (GetParticleSize).
			const EParticleScreenAlignment Alignment = Required != nullptr ? Required->ScreenAlignment.GetValue() : PSA_Square;
			const bool bSquareSprite = Instance->CurrentLODLevel != nullptr && Instance->CurrentLODLevel->TypeDataModule == nullptr && (Alignment == PSA_Square || Alignment == PSA_FacingCameraPosition || Alignment == PSA_FacingCameraDistanceBlend);
			// Lights-only and invisible sprite and mesh emitters draw no size (their renderers only draw ERM_Normal), so it is
			// reported unscaled, as Niagara has no drawn copy for them. Beam and trail renderers ignore the render mode.
			const EEmitterRenderMode RenderMode = Instance->SpriteTemplate->EmitterRenderMode;
			const UParticleModuleTypeDataBase* TypeData = Instance->CurrentLODLevel != nullptr ? Instance->CurrentLODLevel->TypeDataModule.Get() : nullptr;
			const bool bSpriteOrMesh = TypeData == nullptr || TypeData->IsA<UParticleModuleTypeDataMesh>();
			const bool bDrawsSize = !bSpriteOrMesh || (RenderMode != ERM_LightsOnly && RenderMode != ERM_None);
			const FVector SizeScale = bDrawsSize ? OwnerScale : FVector::OneVector;
			for (int32 ParticleIndex = 0; ParticleIndex < Instance->ActiveParticles; ++ParticleIndex)
			{
				const FBaseParticle& Particle = *reinterpret_cast<const FBaseParticle*>(Instance->ParticleData + Instance->ParticleStride * Instance->ParticleIndices[ParticleIndex]);
				const float Lifetime = Particle.OneOverMaxLifetime > 0.0f ? 1.0f / Particle.OneOverMaxLifetime : 0.0f;
				// Niagara positions are read in world space; Cascade draws local space through the scaled component transform.
				const FVector WorldLocation = bLocalSpace ? ComponentTransform.TransformPosition(Particle.Location) : Particle.Location;
				AddValues(Emitter, TEXT("Position"), { float(WorldLocation.X), float(WorldLocation.Y), float(WorldLocation.Z) });
				AddValues(Emitter, TEXT("Velocity"), { Particle.Velocity.X, Particle.Velocity.Y, Particle.Velocity.Z });
				AddValues(Emitter, TEXT("Color"), { Particle.Color.R, Particle.Color.G, Particle.Color.B, Particle.Color.A });
				const double SizeY = bSquareSprite ? Particle.Size.X * SizeScale.X : Particle.Size.Y * SizeScale.Y;
				AddValues(Emitter, TEXT("Size"), { float(Particle.Size.X * SizeScale.X), float(SizeY), float(Particle.Size.Z * SizeScale.Z) });
				AddValues(Emitter, TEXT("RotationDegrees"), { FMath::RadiansToDegrees(Particle.Rotation) });
				AddValues(Emitter, TEXT("NormalizedAge"), { Particle.RelativeTime });
				AddValues(Emitter, TEXT("Age"), { Particle.RelativeTime * Lifetime });
				AddValues(Emitter, TEXT("Lifetime"), { Lifetime });
				if (Instance->DynamicParameterDataOffset > 0)
				{
					const FEmitterDynamicParameterPayload& Payload = *reinterpret_cast<const FEmitterDynamicParameterPayload*>(reinterpret_cast<const uint8*>(&Particle) + Instance->DynamicParameterDataOffset);
					const float* Value = Payload.DynamicParameterValue;
					AddValues(Emitter, TEXT("DynamicMaterialParameter"), { Value[0], Value[1], Value[2], Value[3] });
				}
				if (Instance->CameraPayloadOffset > 0)
				{
					const FCameraOffsetParticlePayload& Payload = *reinterpret_cast<const FCameraOffsetParticlePayload*>(reinterpret_cast<const uint8*>(&Particle) + Instance->CameraPayloadOffset);
					AddValues(Emitter, TEXT("CameraOffset"), { Payload.Offset });
				}
			}
		}
		return Result;
	}

	// Per emitter, what its renderers multiply SpriteSize and Scale by when drawing.
	struct FDrawnScale
	{
		FVector SpriteSize = FVector::OneVector;
		FVector Scale = FVector::OneVector;
	};

	TMap<FString, FDrawnScale> GetNiagaraDrawnScales(const UNiagaraSystem* NiagaraSystem, const FVector& OwnerScale)
	{
		TMap<FString, FDrawnScale> Result;
		for (const FNiagaraEmitterHandle& Handle : NiagaraSystem->GetEmitterHandles())
		{
			const FVersionedNiagaraEmitterData* EmitterData = Handle.GetEmitterData();
			if (EmitterData == nullptr)
			{
				continue;
			}
			FDrawnScale& Drawn = Result.FindOrAdd(Handle.GetName().ToString());
			for (const UNiagaraRendererProperties* Renderer : EmitterData->GetRenderers())
			{
				// Local-space meshes draw through the owner transform, scale included.
				if (Cast<UNiagaraMeshRendererProperties>(Renderer) != nullptr && EmitterData->bLocalSpace)
				{
					Drawn.Scale = OwnerScale.GetAbs();
				}
			}
		}
		return Result;
	}

	FSystemSamples SampleNiagara(const UNiagaraSimCache* SimCache, int32 CacheFrame, const TMap<FString, FDrawnScale>& DrawnScales)
	{
		static const FName AttributeNames[] = { FName("Velocity"), FName("Color"), FName("SpriteSize"), FName("Scale"), FName("RibbonWidth"), FName("ScaledRibbonWidth"), FName("SpriteRotation"), FName("NormalizedAge"), FName("Age"), FName("Lifetime"), FName("DynamicMaterialParameter"), FName("CameraOffset") };

		FSystemSamples Result;
		const TArray<FName> EmitterNames = SimCache->GetEmitterNames();
		for (int32 EmitterIndex = 0; EmitterIndex < EmitterNames.Num(); ++EmitterIndex)
		{
			const FName EmitterName = EmitterNames[EmitterIndex];
			FEmitterSamples& Emitter = Result.FindOrAdd(EmitterName.ToString());
			Emitter.Count = SimCache->GetEmitterNumInstances(EmitterIndex, CacheFrame);
			if (Emitter.Count <= 0)
			{
				continue;
			}

			TArray<FVector> Positions;
			SimCache->ReadPositionAttribute(Positions, FName("Position"), EmitterName, true, CacheFrame);
			if (Positions.Num() == Emitter.Count)
			{
				FAttributeSamples& Samples = Emitter.Attributes.FindOrAdd(TEXT("Position"));
				Samples.NumComponents = 3;
				for (const FVector& Position : Positions)
				{
					Samples.Values.Append({ float(Position.X), float(Position.Y), float(Position.Z) });
				}
			}

			for (const FName AttributeName : AttributeNames)
			{
				TArray<float> Floats;
				TArray<FFloat16> Halfs;
				TArray<int32> Ints;
				// A converted renderer draws Particles.CascadeDrawn<Name> in place of <Name> when emulating Cascade's owner scale.
				SimCache->ReadAttribute(Floats, Halfs, Ints, FName(TEXT("CascadeDrawn") + AttributeName.ToString()), EmitterName, CacheFrame);
				const bool bReadDrawn = Floats.Num() + Halfs.Num() > 0;
				if (!bReadDrawn)
				{
					SimCache->ReadAttribute(Floats, Halfs, Ints, AttributeName, EmitterName, CacheFrame);
				}
				const int32 NumComponents = (Floats.Num() + Halfs.Num()) / Emitter.Count;
				if (NumComponents == 0)
				{
					continue;
				}

				// ReadAttribute is component-major: floats first, then halfs.
				FAttributeSamples& Samples = Emitter.Attributes.FindOrAdd(AttributeName.ToString());
				Samples.NumComponents = NumComponents;
				Samples.Values.SetNumUninitialized(NumComponents * Emitter.Count);
				const int32 NumFloatComponents = Floats.Num() / Emitter.Count;
				const FDrawnScale* Drawn = bReadDrawn ? nullptr : DrawnScales.Find(EmitterName.ToString());
				const FVector* DrawnScale = nullptr;
				if (Drawn != nullptr && AttributeName == FName("SpriteSize"))
				{
					DrawnScale = &Drawn->SpriteSize;
				}
				else if (Drawn != nullptr && AttributeName == FName("Scale"))
				{
					DrawnScale = &Drawn->Scale;
				}
				for (int32 Component = 0; Component < NumComponents; ++Component)
				{
					const float ComponentScale = DrawnScale != nullptr && Component < 3 ? float((*DrawnScale)[Component]) : 1.0f;
					for (int32 Instance = 0; Instance < Emitter.Count; ++Instance)
					{
						const float Value = Component < NumFloatComponents ? Floats[Component * Emitter.Count + Instance] : float(Halfs[(Component - NumFloatComponents) * Emitter.Count + Instance]);
						Samples.Values[Instance * NumComponents + Component] = Value * ComponentScale;
					}
				}
			}
		}
		return Result;
	}

	void WriteAttributeStats(TJsonWriter<>& Writer, const FString& Name, const FAttributeSamples& Samples)
	{
		const int32 Count = Samples.NumComponents > 0 ? Samples.Values.Num() / Samples.NumComponents : 0;
		TArray<float> Min, P10, Mean, P90, Max;
		int32 NonFinite = 0;
		TArray<float> Sorted;
		for (int32 Component = 0; Component < Samples.NumComponents; ++Component)
		{
			Sorted.Reset(Count);
			double Sum = 0.0;
			for (int32 Instance = 0; Instance < Count; ++Instance)
			{
				const float Value = Samples.Values[Instance * Samples.NumComponents + Component];
				if (FMath::IsFinite(Value))
				{
					Sorted.Add(Value);
					Sum += Value;
				}
				else
				{
					++NonFinite;
				}
			}
			Sorted.Sort();
			const int32 Last = Sorted.Num() - 1;
			Min.Add(Last >= 0 ? Sorted[0] : 0.0f);
			P10.Add(Last >= 0 ? Sorted[FMath::RoundToInt(0.1f * Last)] : 0.0f);
			Mean.Add(Last >= 0 ? float(Sum / Sorted.Num()) : 0.0f);
			P90.Add(Last >= 0 ? Sorted[FMath::RoundToInt(0.9f * Last)] : 0.0f);
			Max.Add(Last >= 0 ? Sorted[Last] : 0.0f);
		}
		Writer.WriteObjectStart(Name);
		const TPair<const TCHAR*, const TArray<float>*> Rows[] = { { TEXT("min"), &Min }, { TEXT("p10"), &P10 }, { TEXT("mean"), &Mean }, { TEXT("p90"), &P90 }, { TEXT("max"), &Max } };
		for (const TPair<const TCHAR*, const TArray<float>*>& Row : Rows)
		{
			Writer.WriteArrayStart(Row.Key);
			for (float Value : *Row.Value) { Writer.WriteValue(Value); }
			Writer.WriteArrayEnd();
		}
		if (NonFinite > 0)
		{
			Writer.WriteValue(TEXT("nonFinite"), NonFinite);
		}
		Writer.WriteObjectEnd();
	}

	void WriteSystemSamples(TJsonWriter<>& Writer, const TCHAR* Name, const FSystemSamples& System)
	{
		Writer.WriteObjectStart(Name);
		for (const TPair<FString, FEmitterSamples>& EmitterPair : System)
		{
			Writer.WriteObjectStart(EmitterPair.Key);
			Writer.WriteValue(TEXT("count"), EmitterPair.Value.Count);
			if (EmitterPair.Value.bUnreadable)
			{
				Writer.WriteValue(TEXT("unreadable"), true);
			}
			for (const TPair<FString, FAttributeSamples>& AttributePair : EmitterPair.Value.Attributes)
			{
				WriteAttributeStats(Writer, AttributePair.Key, AttributePair.Value);
			}
			Writer.WriteObjectEnd();
		}
		Writer.WriteObjectEnd();
	}

	void WriteAttributeFrames(const TArray<FAttributeFrame>& Frames, const FString& FilePath)
	{
		FString Out;
		TSharedRef<TJsonWriter<>> Writer = TJsonWriterFactory<>::Create(&Out);
		Writer->WriteArrayStart();
		for (const FAttributeFrame& Frame : Frames)
		{
			Writer->WriteObjectStart();
			Writer->WriteValue(TEXT("frame"), Frame.Frame);
			Writer->WriteValue(TEXT("t"), Frame.SimSeconds);
			WriteSystemSamples(*Writer, TEXT("cascade"), Frame.Cascade);
			WriteSystemSamples(*Writer, TEXT("niagara"), Frame.Niagara);
			Writer->WriteObjectEnd();
		}
		Writer->WriteArrayEnd();
		Writer->Close();
		if (!FFileHelper::SaveStringToFile(Out, *FilePath))
		{
			UE_LOGF(LogFXConverterV2, Error, "Could not write \"%ls\".", *FilePath);
		}
	}
}

namespace
{
	// LWE eligibility classification lives in Tools/CascadeConvLWEClassifier.h (shared with the converter's routing).

	struct FBatchArgs
	{
		TArray<FString> AssetPaths;
		FString AssetDir;
		bool bSave = false;
		bool bCapture = false;
		int32 CaptureInterval = 5;
		int32 CaptureSize = 512; // -CaptureSize=N: width and height of each side's screenshot
		int32 CaptureFrames = 120;
		bool bAttributes = false;
		int32 AttributeInterval = 2;
		bool bNoImages = false;
		int32 WarmupFrames = 10;
		float FrameRate = 30.0f;
		FString OutDir;
		FString SoloEmitter; // -SoloEmitter=<substr>: isolate emitters whose name contains this (both Cascade + Niagara sides)
		bool bLWEOnly = false; // -LWEOnly: classify each emitter's lightweight (stateless) eligibility; skip conversion/rendering
		bool bLWE = false;     // -LWE: during conversion, emit Lightweight (stateless) emitters where eligible
		bool bLWEWorldSpace = false; // -LWEWorldSpace: also convert world-space emitters to Lightweight (motion may differ)
		ECascadeConvMaterialUsagePolicy MaterialUsagePolicy = ECascadeConvMaterialUsagePolicy::UpdateExisting;
		bool bValidMaterialUsagePolicy = true;
		bool bMaterialsOnly = false; // -MaterialsOnly: save only the materials whose usage the conversions update, not the systems
		ECascadeConvRandomParameterMode RandomParameterMode = ECascadeConvRandomParameterMode::LowWithMarkerValue;
		bool bValidRandomParameterMode = true;
		FString SkelMeshPath; // -SkelMesh=<path>: bind this skeletal mesh to the systems' bone/socket and vert/surface sources
		bool bGpuAsCpu = false; // -GpuAsCpu: simulate the Cascade side's GPU emitters on the CPU so their attributes can be read
		FVector OwnerScale = FVector::OneVector; // -OwnerScale=S or X,Y,Z: scale both components
		bool bIgnoreOwnerScale = false; // -IgnoreOwnerScale: convert with the Ignore owner scale mode
		FVector OwnerLocation = FVector::ZeroVector; // -OwnerLocation=X,Y,Z: place both components
		FRotator OwnerRotation = FRotator::ZeroRotator; // -OwnerRotation=Pitch,Yaw,Roll: rotate both components
		bool bValidOwnerTransform = true;
		bool bOwnerPlacementSet = false; // -OwnerLocation or -OwnerRotation given
		bool bAtOrigin = false; // -AtOrigin: place both components at the origin instead of a per-asset location and yaw

		// Off the origin by default, so owner-transform bugs show; seeded by the asset so reruns compare alike.
		FTransform GetOwnerTransform(const UObject* Asset) const
		{
			if (bAtOrigin || bOwnerPlacementSet)
			{
				return FTransform(OwnerRotation, OwnerLocation, OwnerScale);
			}
			FRandomStream Stream(GetTypeHash(Asset->GetPathName()));
			const FVector Location(Stream.FRandRange(-5000.0f, 5000.0f), Stream.FRandRange(-5000.0f, 5000.0f), Stream.FRandRange(-500.0f, 500.0f));
			return FTransform(FRotator(0.0, Stream.FRandRange(0.0f, 360.0f), 0.0), Location, OwnerScale);
		}
	};

	// A skeletal mesh actor in the preview scene, handed to Cascade's actor parameters and Niagara's user parameters.
	struct FBoundSkelMesh
	{
		AActor* Actor = nullptr;
		USkeletalMeshComponent* Component = nullptr;
		TArray<FName> ParameterNames;
	};

	// The actor parameters a system's mesh-driven modules read, and the bone and socket names they list.
	struct FSkelMeshUse
	{
		TArray<FName> ParameterNames;
		TArray<FName> BoneNames;
		TArray<FName> SocketNames;
	};

	FSkelMeshUse GatherSkelMeshUse(const UParticleSystem* CascadeSystem)
	{
		FSkelMeshUse Use;
		TArray<FName>& Names = Use.ParameterNames;
		for (const UParticleEmitter* Emitter : CascadeSystem->Emitters)
		{
			if (Emitter == nullptr)
			{
				continue;
			}
			for (const UParticleLODLevel* Lod : Emitter->LODLevels)
			{
				if (Lod == nullptr)
				{
					continue;
				}
				for (const UParticleModule* Module : Lod->Modules)
				{
					if (const UParticleModuleLocationBoneSocket* BoneSocket = Cast<UParticleModuleLocationBoneSocket>(Module))
					{
						Names.AddUnique(BoneSocket->SkelMeshActorParamName);
						TArray<FName>& ListedNames = BoneSocket->SourceType == BONESOCKETSOURCE_Bones ? Use.BoneNames : Use.SocketNames;
						for (const FLocationBoneSocketInfo& SourceLocation : BoneSocket->SourceLocations)
						{
							ListedNames.AddUnique(SourceLocation.BoneSocketName);
						}
						// An empty socket list samples every socket on the mesh, so give the generated mesh some.
						if (BoneSocket->SourceType == BONESOCKETSOURCE_Sockets && BoneSocket->SourceLocations.Num() == 0)
						{
							for (int32 SocketIndex = 0; SocketIndex < 3; ++SocketIndex)
							{
								Use.SocketNames.AddUnique(FName(*FString::Printf(TEXT("CascadeConvTestSocket%d"), SocketIndex)));
							}
						}
					}
					else if (const UParticleModuleLocationSkelVertSurface* VertSurface = Cast<UParticleModuleLocationSkelVertSurface>(Module))
					{
						Names.AddUnique(VertSurface->SkelMeshActorParamName);
					}
				}
			}
		}
		Names.Remove(NAME_None);
		return Use;
	}

	FBoundSkelMesh SpawnBoundSkelMesh(FPreviewScene& PreviewScene, const UParticleSystem* CascadeSystem, const FBatchArgs& Args, const FTransform& OwnerTransform)
	{
		FBoundSkelMesh Bound;
		if (Args.SkelMeshPath.IsEmpty())
		{
			return Bound;
		}
		FSkelMeshUse Use = GatherSkelMeshUse(CascadeSystem);
		if (Use.ParameterNames.Num() == 0)
		{
			return Bound;
		}
		// "Generate" builds a mesh carrying every bone and socket the system lists, so placement can be compared on a valid mesh.
		USkeletalMesh* Mesh = Args.SkelMeshPath.Equals(TEXT("Generate"), ESearchCase::IgnoreCase) ? CascadeConvTestSkeletalMesh::Create(Use.BoneNames, Use.SocketNames) : LoadObject<USkeletalMesh>(nullptr, *Args.SkelMeshPath);
		if (Mesh == nullptr)
		{
			UE_LOGF(LogFXConverterV2, Error, "-SkelMesh: could not load or generate \"%ls\".", *Args.SkelMeshPath);
			return Bound;
		}
		Bound.ParameterNames = MoveTemp(Use.ParameterNames);
		// Placed on the owner, so the systems sample the mesh where they would around the origin.
		ASkeletalMeshActor* MeshActor = PreviewScene.GetWorld()->SpawnActor<ASkeletalMeshActor>(OwnerTransform.GetLocation(), OwnerTransform.Rotator());
		MeshActor->GetSkeletalMeshComponent()->SetSkeletalMeshAsset(Mesh);
		Bound.Actor = MeshActor;
		Bound.Component = MeshActor->GetSkeletalMeshComponent();
		return Bound;
	}

	// Parses Name=X,Y,Z (or a single number when bAllowSingle) into OutValue; false only when the flag is present but malformed.
	bool ParseVectorArg(const FString& Params, const TCHAR* Name, bool bAllowSingle, FVector& OutValue)
	{
		FString Text;
		if (!FParse::Value(*Params, Name, Text, false))
		{
			return true;
		}
		TArray<FString> Parts;
		Text.ParseIntoArray(Parts, TEXT(","), false);
		TArray<double> Values;
		for (const FString& Part : Parts)
		{
			double Value = 0.0;
			if (!LexTryParseString(Value, *Part))
			{
				return false;
			}
			Values.Add(Value);
		}
		if (Values.Num() == 3)
		{
			OutValue = FVector(Values[0], Values[1], Values[2]);
			return true;
		}
		if (bAllowSingle && Values.Num() == 1)
		{
			OutValue = FVector(Values[0]);
			return true;
		}
		return false;
	}

	FBatchArgs ParseArgs(const FString& Params)
	{
		FBatchArgs Args;

		FString AssetsValue;
		if (FParse::Value(*Params, TEXT("Assets="), AssetsValue, false))
		{
			AssetsValue.ParseIntoArray(Args.AssetPaths, TEXT(","), true);
			if (Args.AssetPaths.Num() <= 1)
			{
				Args.AssetPaths.Reset();
				AssetsValue.ParseIntoArray(Args.AssetPaths, TEXT("+"), true);
			}
		}

		// One object path per line; for lists too long for the command line.
		FString AssetsFile;
		if (FParse::Value(*Params, TEXT("AssetsFile="), AssetsFile))
		{
			TArray<FString> FileLines;
			if (!FFileHelper::LoadFileToStringArray(FileLines, *AssetsFile))
			{
				UE_LOGF(LogFXConverterV2, Error, "Could not read -AssetsFile \"%ls\".", *AssetsFile);
			}
			for (const FString& Line : FileLines)
			{
				const FString Trimmed = Line.TrimStartAndEnd();
				if (!Trimmed.IsEmpty())
				{
					Args.AssetPaths.Add(Trimmed);
				}
			}
		}

		FParse::Value(*Params, TEXT("AssetDir="), Args.AssetDir);
		Args.bSave = FParse::Param(*Params, TEXT("Save"));
		Args.bMaterialsOnly = FParse::Param(*Params, TEXT("MaterialsOnly"));
		Args.bCapture = FParse::Param(*Params, TEXT("Capture"));
		FParse::Value(*Params, TEXT("CaptureInterval="), Args.CaptureInterval);
		FParse::Value(*Params, TEXT("CaptureSize="), Args.CaptureSize);
		Args.bAttributes = FParse::Param(*Params, TEXT("Attributes"));
		FParse::Value(*Params, TEXT("AttributeInterval="), Args.AttributeInterval);
		Args.bNoImages = FParse::Param(*Params, TEXT("NoImages"));
		FParse::Value(*Params, TEXT("FrameRate="), Args.FrameRate);

		float CaptureSeconds = 0.0f;
		if (FParse::Value(*Params, TEXT("CaptureSeconds="), CaptureSeconds) && Args.FrameRate > 0.0f)
		{
			Args.CaptureFrames = FMath::Max(1, FMath::RoundToInt(CaptureSeconds * Args.FrameRate));
		}
		else
		{
			FParse::Value(*Params, TEXT("CaptureFrames="), Args.CaptureFrames);
		}

		if (!FParse::Value(*Params, TEXT("OutDir="), Args.OutDir))
		{
			Args.OutDir = FPaths::Combine(FPaths::ProjectSavedDir(), TEXT("CascadeConvReports"));
		}

		FParse::Value(*Params, TEXT("SoloEmitter="), Args.SoloEmitter);
		Args.bLWEOnly = FParse::Param(*Params, TEXT("LWEOnly"));
		Args.bLWE = FParse::Param(*Params, TEXT("LWE"));
		Args.bLWEWorldSpace = FParse::Param(*Params, TEXT("LWEWorldSpace"));
		FParse::Value(*Params, TEXT("SkelMesh="), Args.SkelMeshPath);
		Args.bGpuAsCpu = FParse::Param(*Params, TEXT("GpuAsCpu"));
		FVector OwnerRotation = FVector::ZeroVector;
		Args.bValidOwnerTransform = ParseVectorArg(Params, TEXT("OwnerScale="), true, Args.OwnerScale)
			&& ParseVectorArg(Params, TEXT("OwnerLocation="), false, Args.OwnerLocation)
			&& ParseVectorArg(Params, TEXT("OwnerRotation="), false, OwnerRotation);
		Args.OwnerRotation = FRotator(OwnerRotation.X, OwnerRotation.Y, OwnerRotation.Z);
		Args.bOwnerPlacementSet = Params.Contains(TEXT("OwnerLocation=")) || Params.Contains(TEXT("OwnerRotation="));
		Args.bAtOrigin = FParse::Param(*Params, TEXT("AtOrigin"));
		Args.bIgnoreOwnerScale = FParse::Param(*Params, TEXT("IgnoreOwnerScale"));
		FString MaterialUsagePolicy;
		if (FParse::Value(*Params, TEXT("MaterialUsagePolicy="), MaterialUsagePolicy))
		{
			if (MaterialUsagePolicy.Equals(TEXT("CreateCopies"), ESearchCase::IgnoreCase))
			{
				Args.MaterialUsagePolicy = ECascadeConvMaterialUsagePolicy::CreateCopies;
			}
			else if (MaterialUsagePolicy.Equals(TEXT("UpdateExisting"), ESearchCase::IgnoreCase))
			{
				Args.MaterialUsagePolicy = ECascadeConvMaterialUsagePolicy::UpdateExisting;
			}
			else if (MaterialUsagePolicy.Equals(TEXT("Preserve"), ESearchCase::IgnoreCase))
			{
				Args.MaterialUsagePolicy = ECascadeConvMaterialUsagePolicy::Preserve;
			}
			else
			{
				Args.bValidMaterialUsagePolicy = false;
			}
		}
		FString RandomParameterMode;
		if (FParse::Value(*Params, TEXT("RandomParameterMode="), RandomParameterMode))
		{
			if (RandomParameterMode.Equals(TEXT("IgnoreAndWarn"), ESearchCase::IgnoreCase))
			{
				Args.RandomParameterMode = ECascadeConvRandomParameterMode::IgnoreAndWarn;
			}
			else if (RandomParameterMode.Equals(TEXT("LowWithMarkerValue"), ESearchCase::IgnoreCase))
			{
				Args.RandomParameterMode = ECascadeConvRandomParameterMode::LowWithMarkerValue;
			}
			else if (RandomParameterMode.Equals(TEXT("LowWithBoolGate"), ESearchCase::IgnoreCase))
			{
				Args.RandomParameterMode = ECascadeConvRandomParameterMode::LowWithBoolGate;
			}
			else
			{
				Args.bValidRandomParameterMode = false;
			}
		}
		FParse::Value(*Params, TEXT("WarmupFrames="), Args.WarmupFrames);
		Args.WarmupFrames = FMath::Max(0, Args.WarmupFrames);

		Args.CaptureInterval = FMath::Max(1, Args.CaptureInterval);
		Args.CaptureSize = FMath::Clamp(Args.CaptureSize, 64, 4096);
		Args.AttributeInterval = FMath::Max(1, Args.AttributeInterval);
		Args.CaptureFrames = FMath::Max(1, Args.CaptureFrames);
		return Args;
	}

	// Resolve the list of UParticleSystem package paths to convert (explicit list or an asset-registry directory scan).
	TArray<FString> ResolveAssetPaths(const FBatchArgs& Args)
	{
		TArray<FString> Paths = Args.AssetPaths;

		if (!Args.AssetDir.IsEmpty())
		{
			FAssetRegistryModule& AssetRegistryModule = FModuleManager::LoadModuleChecked<FAssetRegistryModule>(TEXT("AssetRegistry"));
			AssetRegistryModule.Get().SearchAllAssets(true);

			FARFilter Filter;
			Filter.ClassPaths.Add(UParticleSystem::StaticClass()->GetClassPathName());
			Filter.PackagePaths.Add(FName(*Args.AssetDir));
			Filter.bRecursivePaths = true;

			TArray<FAssetData> Assets;
			AssetRegistryModule.Get().GetAssets(Filter, Assets);
			for (const FAssetData& Asset : Assets)
			{
				Paths.Add(Asset.GetSoftObjectPath().ToString());
			}
		}

		return Paths;
	}

	const TCHAR* SeverityToString(ENiagaraMessageSeverity Severity)
	{
		if (const UEnum* EnumPtr = StaticEnum<ENiagaraMessageSeverity>())
		{
			static FString Name;
			Name = EnumPtr->GetNameStringByValue(static_cast<int64>(Severity));
			if (!Name.IsEmpty())
			{
				return *Name;
			}
		}
		return TEXT("Message");
	}

	void WriteJsonReport(const TArray<FCascadeConvConversionReport>& Reports, const FString& FilePath)
	{
		FString Out;
		TSharedRef<TJsonWriter<>> Writer = TJsonWriterFactory<>::Create(&Out);
		Writer->WriteArrayStart();
		for (const FCascadeConvConversionReport& Report : Reports)
		{
			Writer->WriteObjectStart();
			Writer->WriteValue(TEXT("source"), Report.SourceAssetPath);
			Writer->WriteValue(TEXT("converted"), Report.ConvertedAssetPath);
			Writer->WriteValue(TEXT("success"), Report.bSuccess);
			Writer->WriteValue(TEXT("skipReason"), Report.SkipReason);
			Writer->WriteArrayStart(TEXT("modifiedMaterialPackages"));
			for (const FString& PackageName : Report.ModifiedMaterialPackages)
			{
				Writer->WriteValue(PackageName);
			}
			Writer->WriteArrayEnd();
			Writer->WriteArrayStart(TEXT("materialChanges"));
			for (const CascadeConvMaterials::FMaterialChange& Change : Report.MaterialChanges)
			{
				Writer->WriteObjectStart();
				Writer->WriteValue(TEXT("material"), Change.MaterialPath);
				Writer->WriteValue(TEXT("created"), Change.bCreated);
				Writer->WriteArrayStart(TEXT("addedUsages"));
				for (const FString& Usage : Change.AddedUsages)
				{
					Writer->WriteValue(Usage);
				}
				Writer->WriteArrayEnd();
				Writer->WriteObjectEnd();
			}
			Writer->WriteArrayEnd();
			Writer->WriteArrayStart(TEXT("saveErrors"));
			for (const FString& SaveError : Report.SaveErrors)
			{
				Writer->WriteValue(SaveError);
			}
			Writer->WriteArrayEnd();
			Writer->WriteArrayStart(TEXT("compileErrors"));
			for (const FString& CompileError : Report.CompileErrors)
			{
				Writer->WriteValue(CompileError);
			}
			Writer->WriteArrayEnd();
			Writer->WriteArrayStart(TEXT("emitters"));
			for (const FCascadeConvEmitterReport& Emitter : Report.Emitters)
			{
				Writer->WriteObjectStart();
				Writer->WriteValue(TEXT("name"), Emitter.EmitterName);
				Writer->WriteValue(TEXT("cascadeLocalSpace"), Emitter.bCascadeLocalSpace);
				Writer->WriteValue(TEXT("niagaraLocalSpace"), Emitter.bNiagaraLocalSpace);
				Writer->WriteArrayStart(TEXT("messages"));
				for (const FCascadeConvMessage& Message : Emitter.Messages)
				{
					Writer->WriteObjectStart();
					Writer->WriteValue(TEXT("severity"), SeverityToString(Message.MessageSeverity));
					Writer->WriteValue(TEXT("verbose"), Message.bIsVerbose);
					Writer->WriteValue(TEXT("text"), Message.Message);
					Writer->WriteObjectEnd();
				}
				Writer->WriteArrayEnd();
				Writer->WriteObjectEnd();
			}
			Writer->WriteArrayEnd();
			Writer->WriteObjectEnd();
		}
		Writer->WriteArrayEnd();
		Writer->Close();

		FFileHelper::SaveStringToFile(Out, *FilePath, FFileHelper::EEncodingOptions::ForceUTF8);
	}

	void WriteMarkdownReport(const TArray<FCascadeConvConversionReport>& Reports, const FString& FilePath)
	{
		FString Out;
		Out += TEXT("# Cascade -> Niagara conversion report\n\n");
		for (const FCascadeConvConversionReport& Report : Reports)
		{
			Out += FString::Printf(TEXT("## %s\n"), *Report.SourceAssetPath);
			Out += FString::Printf(TEXT("- Converted: `%s`\n- Success: %s\n"), *Report.ConvertedAssetPath, Report.bSuccess ? TEXT("yes") : TEXT("no"));
			if (!Report.SkipReason.IsEmpty())
			{
				Out += FString::Printf(TEXT("- Skipped: %s\n"), *Report.SkipReason);
			}
			for (const FString& PackageName : Report.ModifiedMaterialPackages)
			{
				Out += FString::Printf(TEXT("- Material package: `%s`\n"), *PackageName);
			}
			for (const CascadeConvMaterials::FMaterialChange& Change : Report.MaterialChanges)
			{
				Out += FString::Printf(TEXT("- %s material: `%s`; enabled usages: %s\n"),
					Change.bCreated ? TEXT("Created") : TEXT("Updated"), *Change.MaterialPath, *FString::Join(Change.AddedUsages, TEXT(", ")));
			}
			for (const FString& SaveError : Report.SaveErrors)
			{
				Out += FString::Printf(TEXT("- **Save error:** %s\n"), *SaveError);
			}
			if (Report.CompileErrors.Num() > 0)
			{
				Out += FString::Printf(TEXT("- **Compile errors (%d):**\n"), Report.CompileErrors.Num());
				for (const FString& CompileError : Report.CompileErrors)
				{
					Out += FString::Printf(TEXT("    - ❌ %s\n"), *CompileError);
				}
			}
			for (const FCascadeConvEmitterReport& Emitter : Report.Emitters)
			{
				Out += FString::Printf(TEXT("- **%s** — local space: Cascade=%s, Niagara=%s%s\n"),
					*Emitter.EmitterName,
					Emitter.bCascadeLocalSpace ? TEXT("local") : TEXT("world"),
					Emitter.bNiagaraLocalSpace ? TEXT("local") : TEXT("world"),
					(Emitter.bCascadeLocalSpace != Emitter.bNiagaraLocalSpace) ? TEXT("  ⚠ MISMATCH") : TEXT(""));
				for (const FCascadeConvMessage& Message : Emitter.Messages)
				{
					Out += FString::Printf(TEXT("    - [%s] %s\n"), SeverityToString(Message.MessageSeverity), *Message.Message);
				}
			}
			Out += TEXT("\n");
		}

		FFileHelper::SaveStringToFile(Out, *FilePath, FFileHelper::EEncodingOptions::ForceUTF8);
	}

	// Collect Niagara compile errors from the converted system (call after WaitForCompilationComplete).
	void CollectCompileErrors(UNiagaraSystem* NiagaraSystem, FCascadeConvConversionReport& Report)
	{
		if (NiagaraSystem == nullptr)
		{
			return;
		}

		NiagaraSystem->ForEachScriptWithOwningContext(
			[&Report](const UNiagaraSystem* /*OwningSystem*/, const FNiagaraEmitterHandle* EmitterHandle, UNiagaraScript* Script)
			{
				if (Script == nullptr)
				{
					return;
				}
				const FNiagaraVMExecutableData& ExeData = Script->GetVMExecutableData();
				if (ExeData.LastCompileStatus != ENiagaraScriptCompileStatus::NCS_Error)
				{
					return;
				}
				const FString Owner = EmitterHandle ? EmitterHandle->GetName().ToString() : TEXT("System");
				for (const FNiagaraCompileEvent& Event : ExeData.LastCompileEvents)
				{
					if (Event.Severity == ENiagaraCompileEventSeverity::Error)
					{
						Report.CompileErrors.Add(FString::Printf(TEXT("%s [%s]: %s"), *Owner, *Script->GetName(), *Event.Message));
					}
				}
			});
	}

	// Saves the materials a conversion changed and leaves the converted system unsaved.
	bool SaveMaterialPackages(FCascadeConvConversionReport& Report)
	{
		bool bSaved = true;
		for (const FString& PackageName : Report.ModifiedMaterialPackages)
		{
			UPackage* Package = FindPackage(nullptr, *PackageName);
			const FString FileName = FPackageName::LongPackageNameToFilename(PackageName, FPackageName::GetAssetPackageExtension());
			FSavePackageArgs SaveArgs;
			SaveArgs.TopLevelFlags = RF_Public | RF_Standalone;
			if (Package == nullptr || !UPackage::SavePackage(Package, nullptr, *FileName, SaveArgs))
			{
				FString Error = FString::Printf(TEXT("Failed to save material package \"%s\"."), *PackageName);
				UE_LOGF(LogFXConverterV2, Error, "%ls", *Error);
				Report.SaveErrors.Add(MoveTemp(Error));
				bSaved = false;
				continue;
			}
			UE_LOGF(LogFXConverterV2, Display, "Saved material package \"%ls\".", *PackageName);
		}
		return bSaved;
	}

	bool SaveConvertedAssets(UNiagaraSystem* NiagaraSystem, FCascadeConvConversionReport& Report,
		TFunctionRef<bool(UPackage*, UObject*, const FString&)> WritePackage)
	{
		struct FPackageBackup
		{
			FString PackageName;
			FString FileName;
			FString BackupFileName;
			bool bExisted = false;
			bool bWasReadOnly = false;
		};

		auto LogSaveError = [&Report](FString Error)
		{
			UE_LOGF(LogFXConverterV2, Error, "%ls", *Error);
			Report.SaveErrors.Add(MoveTemp(Error));
		};
		IFileManager& FileManager = IFileManager::Get();
		const FString BackupDir = FPaths::ProjectSavedDir() / TEXT("CascadeConvMaterialBackups") / FGuid::NewGuid().ToString(EGuidFormats::Digits);
		TArray<FPackageBackup> Backups;
		TArray<FString> PackageNames = Report.ModifiedMaterialPackages;
		PackageNames.Add(NiagaraSystem->GetOutermost()->GetName());
		if (!FileManager.MakeDirectory(*BackupDir, true))
		{
			LogSaveError(FString::Printf(TEXT("Could not create material save backup directory %s."), *BackupDir));
			return false;
		}
		for (int32 Index = 0; Index < PackageNames.Num(); ++Index)
		{
			FPackageBackup& Backup = Backups.AddDefaulted_GetRef();
			Backup.PackageName = PackageNames[Index];
			Backup.FileName = FPackageName::LongPackageNameToFilename(Backup.PackageName, FPackageName::GetAssetPackageExtension());
			Backup.BackupFileName = BackupDir / FString::Printf(TEXT("%d.uasset"), Index);
			Backup.bExisted = FileManager.FileExists(*Backup.FileName);
			Backup.bWasReadOnly = Backup.bExisted && FileManager.IsReadOnly(*Backup.FileName);
			if (Backup.bExisted && FileManager.Copy(*Backup.BackupFileName, *Backup.FileName) != COPY_OK)
			{
				LogSaveError(FString::Printf(TEXT("Could not back up package %s before saving; no packages were saved."), *Backup.PackageName));
				FileManager.DeleteDirectory(*BackupDir, false, true);
				return false;
			}
		}

		TSet<FString> AttemptedPackages;
		auto SavePackage = [&LogSaveError, &WritePackage, &AttemptedPackages](UPackage* Package, UObject* Asset, const FString& PackageName)
		{
			if (Package != nullptr)
			{
				const FString FileName = FPackageName::LongPackageNameToFilename(PackageName, FPackageName::GetAssetPackageExtension());
				// A failed write may still have changed the file.
				AttemptedPackages.Add(PackageName);
				if (WritePackage(Package, Asset, FileName))
				{
					return true;
				}
			}
			LogSaveError(FString::Printf(TEXT("Failed to save converted asset package \"%s\"."), *PackageName));
			return false;
		};

		// Save changed dependencies before publishing their references; restore attempted writes if any save fails.
		bool bSaved = true;
		for (const FString& PackageName : Report.ModifiedMaterialPackages)
		{
			if (!SavePackage(FindPackage(nullptr, *PackageName), nullptr, PackageName))
			{
				bSaved = false;
				break;
			}
		}
		if (bSaved)
		{
			bSaved = SavePackage(NiagaraSystem->GetOutermost(), NiagaraSystem, NiagaraSystem->GetOutermost()->GetName());
		}
		if (!bSaved)
		{
			bool bRestored = true;
			for (const FPackageBackup& Backup : Backups)
			{
				if (!AttemptedPackages.Contains(Backup.PackageName))
				{
					continue;
				}
				const bool bPackageRestored = Backup.bExisted
					? FileManager.Copy(*Backup.FileName, *Backup.BackupFileName, true, true) == COPY_OK
					: !FileManager.FileExists(*Backup.FileName) || FileManager.Delete(*Backup.FileName, false, true);
				if (!bPackageRestored)
				{
					bRestored = false;
					if (Backup.bExisted)
					{
						LogSaveError(FString::Printf(TEXT("Failed to restore package %s; backup retained at %s."), *Backup.PackageName, *Backup.BackupFileName));
					}
					else
					{
						LogSaveError(FString::Printf(TEXT("Failed to delete newly written package %s at %s; no previous file existed to back up."), *Backup.PackageName, *Backup.FileName));
					}
				}
				else if (UPackage* Package = FindPackage(nullptr, *Backup.PackageName))
				{
					// The in-memory asset still has this conversion's changes, while disk has the pre-save version.
					Package->SetDirtyFlag(true);
				}
				// Copy clears read-only before writing, even if the restore subsequently fails.
				if (Backup.bExisted && FileManager.FileExists(*Backup.FileName) &&
					FileManager.IsReadOnly(*Backup.FileName) != Backup.bWasReadOnly &&
					!FPlatformFileManager::Get().GetPlatformFile().SetReadOnly(*Backup.FileName, Backup.bWasReadOnly))
				{
					bRestored = false;
					LogSaveError(FString::Printf(TEXT("Failed to restore read-only state for package %s at %s; backup retained at %s."),
						*Backup.PackageName, *Backup.FileName, *Backup.BackupFileName));
				}
			}
			if (!bRestored)
			{
				return false;
			}
		}
		FileManager.DeleteDirectory(*BackupDir, false, true);
		return bSaved;
	}

	UTextureRenderTarget2D* CreateRenderTarget(int32 Size)
	{
		UTextureRenderTarget2D* RenderTarget = NewObject<UTextureRenderTarget2D>();
		RenderTarget->RenderTargetFormat = RTF_RGBA8_SRGB;
		RenderTarget->ClearColor = FLinearColor(0.04f, 0.04f, 0.05f, 1.0f);
		RenderTarget->InitAutoFormat(Size, Size);
		RenderTarget->UpdateResourceImmediate(true);
		return RenderTarget;
	}

	// Renders a main view, not a scene capture: scene captures fail AllowGPUParticleUpdate, so Cascade GPU emitters would never simulate.
	void RenderComponent(FPreviewScene& PreviewScene, UPrimitiveComponent* Component, UTextureRenderTarget2D* RenderTarget, const FVector& FocusOrigin, float FramingRadius, double TimeSeconds, float DeltaSeconds, const FString& OutFilePath)
	{
		const float Radius = FMath::Max(FramingRadius, 25.0f);
		const float FOV = 50.0f;
		const float Distance = Radius / FMath::Tan(FMath::DegreesToRadians(FOV * 0.5f)) * 1.6f;
		const FVector CameraLocation = FocusOrigin + FVector(-Distance, 0.0, Radius * 0.35);
		const FRotator CameraRotation = (FocusOrigin - CameraLocation).Rotation();

		FSceneInterface* Scene = PreviewScene.GetScene();
		FTextureRenderTargetResource* RenderTargetResource = RenderTarget->GameThread_GetRenderTargetResource();
		const FGameTime Time = FGameTime::CreateUndilated(TimeSeconds, DeltaSeconds);
		FCanvas Canvas(RenderTargetResource, nullptr, Time, Scene->GetShaderPlatform());
		Canvas.Clear(RenderTarget->ClearColor);

		FSceneViewFamilyContext ViewFamily(FSceneViewFamily::ConstructionValues(RenderTargetResource, Scene, FEngineShowFlags(ESFIM_Game)).SetTime(Time).SetRealtimeUpdate(true));
		ViewFamily.EngineShowFlags.DisableAdvancedFeatures();
		ViewFamily.EngineShowFlags.AsMutable<FPostProcessShowFlags>().SetMotionBlur(false);
		// Unlit: the preview sky light captures an empty scene, so lit surfaces would be near-black.
		ViewFamily.EngineShowFlags.AsMutable<FLightingShowFlags>().SetLighting(false);
		ViewFamily.EngineShowFlags.AsMutable<FPostProcessShowFlags>().SetScreenPercentage(false);
		ViewFamily.SetScreenPercentageInterface(new FLegacyScreenPercentageDriver(ViewFamily, 1.0f));

		FSceneViewInitOptions ViewInitOptions;
		ViewInitOptions.ViewFamily = &ViewFamily;
		ViewInitOptions.SetViewRectangle(FIntRect(0, 0, RenderTarget->SizeX, RenderTarget->SizeY));
		ViewInitOptions.ViewOrigin = CameraLocation;
		ViewInitOptions.ViewRotationMatrix = FInverseRotationMatrix(CameraRotation) * FMatrix(FPlane(0, 0, 1, 0), FPlane(1, 0, 0, 0), FPlane(0, 1, 0, 0), FPlane(0, 0, 0, 1));
		ViewInitOptions.ProjectionMatrix = FReversedZPerspectiveMatrix(FMath::DegreesToRadians(FOV * 0.5f), 1.0f, 1.0f, GNearClippingPlane);
		ViewInitOptions.BackgroundColor = RenderTarget->ClearColor;
		ViewInitOptions.ShowOnlyPrimitives.Emplace();
		ViewInitOptions.ShowOnlyPrimitives->Add(Component->GetPrimitiveSceneId());

		FSceneView* View = new FSceneView(ViewInitOptions);
		ViewFamily.Views.Add(View);
		View->StartFinalPostprocessSettings(CameraLocation);
		View->EndFinalPostprocessSettings(ViewInitOptions);

		GetRendererModule().BeginRenderingViewFamily(&Canvas, &ViewFamily);
		Canvas.Flush_GameThread();
		FlushRenderingCommands();

		if (OutFilePath.IsEmpty())
		{
			return;
		}

		FImage Image;
		if (FImageUtils::GetRenderTargetImage(RenderTarget, Image))
		{
			FImageUtils::SaveImageByExtension(*OutFilePath, Image);
		}
	}

	// Nothing ticks the engine in a commandlet, so end the RHI frame and age the render pools here; otherwise released GPU memory is never reclaimed.
	void ReleaseRenderMemory()
	{
		ENQUEUE_RENDER_COMMAND(CascadeConvBatch_ReleaseRenderMemory)([](FRHICommandListImmediate& RHICmdList)
		{
			const uint32 NumTicks = 1u + FMath::Max<uint32>(FRenderTargetPool::kUnusedFrameThreshold, FRDGBuilder::kPoolFramesUntilRelease);
			for (uint32 Index = 0; Index < NumTicks; ++Index)
			{
				GRenderTargetPool.TickPoolElements();
				FRDGBuilder::TickPoolElements();
			}
			ICustomResourcePool::TickPoolElements(RHICmdList);
			RHICmdList.EndFrame();
		});
		FlushRenderingCommands();
	}

	// A transient copy of the system with its GPU emitters moved to the CPU. GPU-only behavior (the GPU size clamp, ignored
	// modules) is lost, so differences on those emitters need checking against the GPU path.
	UParticleSystem* MakeCpuCopy(UParticleSystem* CascadeSystem)
	{
		UParticleSystem* Copy = DuplicateObject<UParticleSystem>(CascadeSystem, GetTransientPackage());
		for (UParticleEmitter* Emitter : Copy->Emitters)
		{
			if (Emitter == nullptr)
			{
				continue;
			}
			for (UParticleLODLevel* Lod : Emitter->LODLevels)
			{
				if (Lod != nullptr && Lod->TypeDataModule != nullptr && Lod->TypeDataModule->IsA<UParticleModuleTypeDataGpu>())
				{
					Lod->TypeDataModule = nullptr;
				}
			}
		}
		Copy->UpdateAllModuleLists();
		return Copy;
	}

	// Both systems sit at the origin; each capture restricts itself to its own component (ShowOnlyComponent).
	UParticleSystemComponent* CreateCascadeComponent(FPreviewScene& PreviewScene, UParticleSystem* CascadeSystem, const FBatchArgs& Args, const FTransform& OwnerTransform, const FBoundSkelMesh& BoundMesh)
	{
		UParticleSystemComponent* CascadeComp = NewObject<UParticleSystemComponent>();
		CascadeComp->SetTemplate(Args.bGpuAsCpu ? MakeCpuCopy(CascadeSystem) : CascadeSystem);
		for (const FName& ParameterName : BoundMesh.ParameterNames)
		{
			if (BoundMesh.Actor != nullptr)
			{
				CascadeComp->SetActorParameter(ParameterName, BoundMesh.Actor);
			}
		}
		PreviewScene.AddComponent(CascadeComp, OwnerTransform);
		CascadeComp->ActivateSystem(true);
		CascadeComp->ResetBurstLists(); // fire bursts deterministically from t=0
		CascadeComp->SetComponentTickEnabled(false); // preview-world ticks don't dispatch components; driven manually

		// -SoloEmitter isolates one emitter on the Cascade side too (the Niagara side is filtered at conversion).
		if (!Args.SoloEmitter.IsEmpty())
		{
			for (UParticleEmitter* Em : CascadeSystem->Emitters)
			{
				if (Em != nullptr)
				{
					CascadeComp->SetEmitterEnable(Em->GetEmitterName(), Em->GetEmitterName().ToString().Contains(Args.SoloEmitter));
				}
			}
		}
		return CascadeComp;
	}

	// Mirror the sim-cache preview setup so AdvanceSimulation has a valid instance controller in a headless world.
	UNiagaraComponent* CreateNiagaraComponent(FPreviewScene& PreviewScene, UNiagaraSystem* NiagaraSystem, const FTransform& OwnerTransform, const FBoundSkelMesh& BoundMesh)
	{
		UNiagaraComponent* NiagaraComp = NewObject<UNiagaraComponent>();
		NiagaraComp->SetAllowScalability(false);
		NiagaraComp->SetAsset(NiagaraSystem);
		NiagaraComp->SetForceSolo(true);
		for (const FName& ParameterName : BoundMesh.ParameterNames)
		{
			if (BoundMesh.Component != nullptr)
			{
				NiagaraComp->SetVariableObject(ParameterName, BoundMesh.Component);
			}
		}
		PreviewScene.AddComponent(NiagaraComp, OwnerTransform);
		NiagaraComp->Activate(true);
		NiagaraComp->SetComponentTickEnabled(false); // driven manually via AdvanceSimulation
		return NiagaraComp;
	}

	// Add the Cascade + Niagara systems to the lit preview scene, simulate, and capture screenshot pairs.
	void CaptureComparison(FPreviewScene& PreviewScene, UParticleSystem* CascadeSystem, UNiagaraSystem* NiagaraSystem, const FBatchArgs& Args, const FString& AssetOutDir)
	{
		// (The system was already compiled via WaitForCompilationComplete before this call.)
		// A commandlet world has no FX system (UWorld::CreateFXSystem bails under IsRunningCommandlet), so GPU
		// emitters — Cascade GPU sprites and Niagara compute sims — never dispatch. Create one on the scene and
		// tick it manually, mirroring FParticleSystemThumbnailScene.
		FSceneInterface* Scene = PreviewScene.GetScene();
		TSharedPtr<FFXSystemInterface> FXSystem = FFXSystemInterface::Create(Scene->GetFeatureLevel(), Scene);
		Scene->SetFXSystem(FXSystem.Get());

		const FTransform OwnerTransform = Args.GetOwnerTransform(CascadeSystem);
		UE_LOGF(LogFXConverterV2, Display, "Owner transform for %ls: %ls", *CascadeSystem->GetName(), *OwnerTransform.ToString());
		const FBoundSkelMesh BoundMesh = SpawnBoundSkelMesh(PreviewScene, CascadeSystem, Args, OwnerTransform);
		UParticleSystemComponent* CascadeComp = CreateCascadeComponent(PreviewScene, CascadeSystem, Args, OwnerTransform, BoundMesh);
		UNiagaraComponent* NiagaraComp = CreateNiagaraComponent(PreviewScene, NiagaraSystem, OwnerTransform, BoundMesh);

		UTextureRenderTarget2D* CascadeRT = CreateRenderTarget(Args.CaptureSize);
		UTextureRenderTarget2D* NiagaraRT = CreateRenderTarget(Args.CaptureSize);

		UWorld* World = PreviewScene.GetWorld();
		const float DeltaSeconds = (Args.FrameRate > 0.0f) ? (1.0f / Args.FrameRate) : (1.0f / 30.0f);

		// Particle components gate ticking on being rendered, which never happens in a headless preview. Advance
		// the sims manually each frame (Niagara via AdvanceSimulation, Cascade via direct TickComponent), then
		// flush deferred render-state updates so the scene captures see the latest particle data.
		auto AdvanceOneFrame = [&]()
		{
			World->Tick(LEVELTICK_All, DeltaSeconds);      // advance world time (preview world won't dispatch component ticks)
			CascadeComp->TickComponent(DeltaSeconds, LEVELTICK_All, nullptr); // drive Cascade sim explicitly
			NiagaraComp->AdvanceSimulation(1, DeltaSeconds); // Niagara is tick-disabled; advance it explicitly
			FXSystem->Tick(World, DeltaSeconds);           // dispatch GPU sims queued by the ticks above
			World->SendAllEndOfFrameUpdates();
		};

		// Shared camera framed to the tighter system's bounds (a fixed-bounds emitter otherwise zooms out to specks). The
		// radius only grows, and the centre moves only when it does, so the view holds steady; warmup seeds it.
		FVector LockedOrigin = OwnerTransform.GetLocation();
		float LockedRadius = 0.0f;
		auto ComputeSharedFraming = [&](FVector& OutOrigin, float& OutRadius)
		{
			const FBoxSphereBounds& TightBounds = (CascadeComp->Bounds.SphereRadius <= NiagaraComp->Bounds.SphereRadius) ? CascadeComp->Bounds : NiagaraComp->Bounds;
			if (TightBounds.SphereRadius > LockedRadius)
			{
				LockedOrigin = FVector(TightBounds.Origin);
				LockedRadius = static_cast<float>(TightBounds.SphereRadius);
			}
			OutOrigin = LockedOrigin;
			OutRadius = LockedRadius;
		};

		// Cascade GPU emitters only simulate when the scene renders, so every frame renders both views; Cascade consumes
		// its GPU delta per simulate, so the second view does not simulate again.
		for (int32 WarmupFrame = 0; WarmupFrame < Args.WarmupFrames; ++WarmupFrame)
		{
			AdvanceOneFrame();

			FVector FocusOrigin;
			float FramingRadius;
			ComputeSharedFraming(FocusOrigin, FramingRadius);
			RenderComponent(PreviewScene, CascadeComp, CascadeRT, FocusOrigin, FramingRadius, World->GetTimeSeconds(), DeltaSeconds, FString());
			RenderComponent(PreviewScene, NiagaraComp, NiagaraRT, FocusOrigin, FramingRadius, World->GetTimeSeconds(), DeltaSeconds, FString());
		}

		// Materials render as the default checker until their shadermaps exist, and Niagara mesh materials only request
		// the mesh-particle shader variant the first time they are rendered. Prime a render to trip those usage flags,
		// submit pending jobs, and block until compilation finishes — mirroring the automation-screenshot path. Pass 1
		// sets the flags; pass 2's wait covers the variants those flags newly requested.
		for (int32 PrimePass = 0; PrimePass < 2; ++PrimePass)
		{
			FVector FocusOrigin;
			float FramingRadius;
			ComputeSharedFraming(FocusOrigin, FramingRadius);
			RenderComponent(PreviewScene, CascadeComp, CascadeRT, FocusOrigin, FramingRadius, World->GetTimeSeconds(), DeltaSeconds, FString());
			RenderComponent(PreviewScene, NiagaraComp, NiagaraRT, FocusOrigin, FramingRadius, World->GetTimeSeconds(), DeltaSeconds, FString());

			UE::Materials::SubmitRemainingShaderJobsForWorld(World);
			FAssetCompilingManager::Get().FinishAllCompilation();
			FlushRenderingCommands();
		}

		// Fresh components so captures begin at t=0; one-shot bursts would otherwise finish during warmup, and a Niagara
		// reset keeps warmup particles alive. Shader priming lives on the materials, so it carries over.
		PreviewScene.RemoveComponent(CascadeComp);
		PreviewScene.RemoveComponent(NiagaraComp);
		CascadeComp = CreateCascadeComponent(PreviewScene, CascadeSystem, Args, OwnerTransform, BoundMesh);
		NiagaraComp = CreateNiagaraComponent(PreviewScene, NiagaraSystem, OwnerTransform, BoundMesh);

		using namespace CascadeConvBatchConvertCommandletPrivate;
		UNiagaraSimCache* SimCache = nullptr;
		TArray<FAttributeFrame> AttributeFrames;
		const TMap<FString, FDrawnScale> DrawnScales = GetNiagaraDrawnScales(NiagaraSystem, Args.OwnerScale);
		if (Args.bAttributes)
		{
			FNiagaraSimCacheCreateParameters CreateParameters;
			CreateParameters.bAllowDataInterfaceCaching = false;
			SimCache = NewObject<UNiagaraSimCache>(GetTransientPackage());
			if (!SimCache->BeginWrite(CreateParameters, NiagaraComp))
			{
				UE_LOGF(LogFXConverterV2, Warning, "Attribute capture: sim cache BeginWrite failed for \"%ls\"; Niagara attributes will be empty.", *NiagaraSystem->GetName());
				SimCache = nullptr;
			}
		}

		for (int32 Frame = 0; Frame < Args.CaptureFrames; ++Frame)
		{
			AdvanceOneFrame();

			const bool bSaveFrame = !Args.bNoImages && (Frame % Args.CaptureInterval) == 0;
			if (bSaveFrame)
			{
				UE_LOGF(LogFXConverterV2, Display, "Capture frame %d (t=%.2fs): Cascade active=%d emitters=%d particles=%d bounds r=%.1f | Niagara active=%d bounds r=%.1f.",
					Frame, World->GetTimeSeconds(), CascadeComp->IsActive(), CascadeComp->EmitterInstances.Num(), CascadeComp->GetNumActiveParticles(),
					CascadeComp->Bounds.SphereRadius, NiagaraComp->IsActive(), NiagaraComp->Bounds.SphereRadius);
			}

			FVector FocusOrigin;
			float FramingRadius;
			ComputeSharedFraming(FocusOrigin, FramingRadius);

			const FString Suffix = FString::Printf(TEXT("%04d.png"), Frame);
			RenderComponent(PreviewScene, CascadeComp, CascadeRT, FocusOrigin, FramingRadius, World->GetTimeSeconds(), DeltaSeconds, bSaveFrame ? FPaths::Combine(AssetOutDir, TEXT("cascade_") + Suffix) : FString());
			RenderComponent(PreviewScene, NiagaraComp, NiagaraRT, FocusOrigin, FramingRadius, World->GetTimeSeconds(), DeltaSeconds, bSaveFrame ? FPaths::Combine(AssetOutDir, TEXT("niagara_") + Suffix) : FString());

			// Sampled after the renders, which dispatch the GPU sims.
			if (Args.bAttributes && (Frame % Args.AttributeInterval) == 0)
			{
				FAttributeFrame& AttributeFrame = AttributeFrames.AddDefaulted_GetRef();
				AttributeFrame.Frame = Frame;
				AttributeFrame.SimSeconds = (Frame + 1) * DeltaSeconds;
				AttributeFrame.Cascade = SampleCascade(CascadeComp);
				if (SimCache != nullptr && !NiagaraComp->IsComplete() && SimCache->WriteFrame(NiagaraComp))
				{
					AttributeFrame.Niagara = SampleNiagara(SimCache, SimCache->GetNumFrames() - 1, DrawnScales);
				}
				else
				{
					// A completed system has no particles left; record its emitters as empty.
					for (const FNiagaraEmitterHandle& Handle : NiagaraSystem->GetEmitterHandles())
					{
						AttributeFrame.Niagara.FindOrAdd(Handle.GetUniqueInstanceName());
					}
				}
				AddSpeeds(AttributeFrame.Cascade);
				AddSpeeds(AttributeFrame.Niagara);
			}
		}

		if (Args.bAttributes)
		{
			if (SimCache != nullptr)
			{
				SimCache->EndWrite();
			}
			WriteAttributeFrames(AttributeFrames, FPaths::Combine(AssetOutDir, TEXT("attributes.json")));
		}

		PreviewScene.RemoveComponent(CascadeComp);
		PreviewScene.RemoveComponent(NiagaraComp);
		if (BoundMesh.Actor != nullptr)
		{
			BoundMesh.Actor->Destroy();
		}

		Scene->SetFXSystem(nullptr);
		FFXSystemInterface::MarkPendingKill(FXSystem.Get());
	}
}

#if WITH_DEV_AUTOMATION_TESTS
bool UCascadeConvBatchConvertCommandlet::SaveConvertedAssetsForTest(UNiagaraSystem* NiagaraSystem, FCascadeConvConversionReport& Report,
	TFunctionRef<bool(UPackage*, UObject*, const FString&)> WritePackage)
{
	return SaveConvertedAssets(NiagaraSystem, Report, WritePackage);
}
#endif

int32 UCascadeConvBatchConvertCommandlet::Main(const FString& Params)
{
	const FBatchArgs Args = ParseArgs(Params);
	if (!Args.bValidMaterialUsagePolicy)
	{
		UE_LOGF(LogFXConverterV2, Error, "Invalid -MaterialUsagePolicy. Expected CreateCopies, UpdateExisting, or Preserve.");
		return 1;
	}
	if (Args.bMaterialsOnly && (Args.MaterialUsagePolicy != ECascadeConvMaterialUsagePolicy::UpdateExisting || Args.bSave || Args.bCapture || Args.bAttributes || Args.bLWEOnly))
	{
		UE_LOGF(LogFXConverterV2, Error, "-MaterialsOnly updates shared materials in place, so it needs -MaterialUsagePolicy=UpdateExisting and can't be combined with -Save, -Capture, -Attributes or -LWEOnly.");
		return 1;
	}
	if (!Args.bValidRandomParameterMode)
	{
		UE_LOGF(LogFXConverterV2, Error, "Invalid -RandomParameterMode. Expected IgnoreAndWarn, LowWithMarkerValue, or LowWithBoolGate.");
		return 1;
	}
	if (!Args.bValidOwnerTransform)
	{
		UE_LOGF(LogFXConverterV2, Error, "Invalid -OwnerScale, -OwnerLocation or -OwnerRotation. Expected X,Y,Z (or one number for -OwnerScale).");
		return 1;
	}

	// -LWEOnly: classify each emitter's lightweight (stateless) eligibility and exit. This only loads + inspects the
	// Cascade module set, so it needs neither rendering nor a Slate application (skip both).
	if (Args.bLWEOnly)
	{
		const TArray<FString> LWEPaths = ResolveAssetPaths(Args);
		if (LWEPaths.Num() == 0)
		{
			UE_LOGF(LogFXConverterV2, Error, "No assets to classify. Pass -Assets=<paths> or -AssetDir=<path>.");
			return 1;
		}

		IFileManager::Get().MakeDirectory(*Args.OutDir, true);
		FString Report = TEXT("# Lightweight (stateless) emitter eligibility\n");
		int32 TotalEmitters = 0;
		int32 Counts[4] = { 0, 0, 0, 0 };

		for (const FString& AssetPath : LWEPaths)
		{
			const FString TrimmedPath = AssetPath.TrimStartAndEnd();
			UParticleSystem* CascadeSystem = LoadObject<UParticleSystem>(nullptr, *TrimmedPath);
			if (CascadeSystem == nullptr)
			{
				UE_LOGF(LogFXConverterV2, Error, "Failed to load Cascade particle system \"%ls\".", *TrimmedPath);
				Report += FString::Printf(TEXT("\n## %ls\n  (failed to load)\n"), *TrimmedPath);
				continue;
			}

			Report += FString::Printf(TEXT("\n## %ls\n"), *CascadeSystem->GetName());
			for (UParticleEmitter* Emitter : CascadeSystem->Emitters)
			{
				if (Emitter == nullptr) { continue; }
				const CascadeConvLWE::FEmitterResult R = CascadeConvLWE::ClassifyEmitter(Emitter);
				++TotalEmitters;
				Counts[static_cast<uint8>(R.Verdict)]++;

				UE_LOGF(LogFXConverterV2, Display, "[LWE] %ls :: %ls [%ls] -> %ls", *CascadeSystem->GetName(), *R.EmitterName, *R.TypeData, CascadeConvLWE::VerdictToString(R.Verdict));
				Report += FString::Printf(TEXT("- **%ls** (%ls): `%ls`\n"), *R.EmitterName, *R.TypeData, CascadeConvLWE::VerdictToString(R.Verdict));
				for (const CascadeConvLWE::FModuleResult& M : R.Modules)
				{
					if (M.Verdict == CascadeConvLWE::EVerdict::Eligible) { continue; } // only surface the modules that gate eligibility
					const FString Suffix = M.Reason.IsEmpty() ? FString() : FString::Printf(TEXT(" - %ls"), *M.Reason);
					Report += FString::Printf(TEXT("    - %ls: `%ls`%ls\n"), *M.ModuleName, CascadeConvLWE::VerdictToString(M.Verdict), *Suffix);
				}
			}
		}

		Report += FString::Printf(TEXT("\n---\nSummary: %d emitters - Eligible %d, Partial %d, NeedsReview %d, Blocked %d\n"),
			TotalEmitters, Counts[0], Counts[1], Counts[2], Counts[3]);
		const FString ReportPath = FPaths::Combine(Args.OutDir, TEXT("lwe_report.md"));
		FFileHelper::SaveStringToFile(Report, *ReportPath);
		UE_LOGF(LogFXConverterV2, Display, "LWE classification: %d emitters (Eligible %d, Partial %d, NeedsReview %d, Blocked %d). Report: \"%ls\".",
			TotalEmitters, Counts[0], Counts[1], Counts[2], Counts[3], *ReportPath);
		return 0;
	}

	// The conversion drives Niagara's editor stack, which builds Slate property widgets, so a Slate application
	// must exist. That requires a real renderer (no -nullrhi). Run with -AllowCommandletRendering.
	if (!FApp::CanEverRender())
	{
		UE_LOGF(LogFXConverterV2, Error, "CascadeConvBatchConvert requires rendering (the conversion uses Niagara's editor UI). Re-run with -AllowCommandletRendering and without -nullrhi.");
		return 1;
	}
	if (!FSlateApplication::IsInitialized())
	{
		// Use the engine's RHI-backed Slate renderer (the same one the editor uses) rather than StandaloneRenderer's
		// standalone D3D/OpenGL renderer. StandaloneRenderer pulls platform GL/D3D symbols into the plugin, which
		// duplicate-link in game targets and block enabling the plugin in a game .uproject.
		ISlateRHIRendererModule& SlateRHIRendererModule = FModuleManager::LoadModuleChecked<ISlateRHIRendererModule>("SlateRHIRenderer");
		FSlateApplication::InitializeAsStandaloneApplication(SlateRHIRendererModule.CreateSlateRHIRenderer());
	}

	const TArray<FString> AssetPaths = ResolveAssetPaths(Args);
	if (AssetPaths.Num() == 0)
	{
		UE_LOGF(LogFXConverterV2, Error, "No assets to convert. Pass -Assets=<paths> or -AssetDir=<path>.");
		return 1;
	}

	const bool bCanCapture = Args.bCapture || Args.bAttributes;

	IFileManager::Get().MakeDirectory(*Args.OutDir, true);

	// A preview scene gives us the same lit world (directional + sky light) the editor's preview viewports use.
	TUniquePtr<FPreviewScene> PreviewScene;
	if (bCanCapture)
	{
		PreviewScene = MakeUnique<FPreviewScene>(FPreviewScene::ConstructionValues().SetCreateDefaultLighting(true).ForceUseMovementComponentInNonGameWorld(true));
	}

	TArray<FCascadeConvConversionReport> Reports;
	for (int32 AssetIndex = 0; AssetIndex < AssetPaths.Num(); ++AssetIndex)
	{
		const FString TrimmedPath = AssetPaths[AssetIndex].TrimStartAndEnd();
		UParticleSystem* CascadeSystem = LoadObject<UParticleSystem>(nullptr, *TrimmedPath);
		if (CascadeSystem == nullptr)
		{
			UE_LOGF(LogFXConverterV2, Error, "Failed to load Cascade particle system \"%ls\".", *TrimmedPath);
			FCascadeConvConversionReport& FailedReport = Reports.AddDefaulted_GetRef();
			FailedReport.SourceAssetPath = TrimmedPath;
			continue;
		}

		FCascadeConvConversionReport& Report = Reports.AddDefaulted_GetRef();
		FCascadeConvOptions ConvOptions;
		ConvOptions.bConvertToLightweightEmitters = Args.bLWE;
		ConvOptions.bConvertWorldSpaceToLightweight = Args.bLWEWorldSpace;
		ConvOptions.MaterialUsagePolicy = Args.MaterialUsagePolicy;
		ConvOptions.RandomParameterMode = Args.RandomParameterMode;
		ConvOptions.OwnerScaleMode = Args.bIgnoreOwnerScale ? ECascadeConvOwnerScaleMode::Ignore : ECascadeConvOwnerScaleMode::EmulateCascade;
		UNiagaraSystem* NiagaraSystem = FCascadeToNiagaraConverterV2::ConvertSystem(CascadeSystem, TEXT("_ConvertedV2"), &Report, ConvOptions);

		bool bMaterialsSaved = true;
		if (NiagaraSystem != nullptr && Args.bMaterialsOnly)
		{
			bMaterialsSaved = SaveMaterialPackages(Report);
			Report.bSuccess &= bMaterialsSaved;
		}
		else if (NiagaraSystem != nullptr)
		{
			// Block on compilation, then record any compile errors (the key "didn't compile" diagnostic).
			NiagaraSystem->WaitForCompilationComplete(false, false);
			CollectCompileErrors(NiagaraSystem, Report);
			Report.bSuccess &= Report.CompileErrors.IsEmpty();
		}

		if (NiagaraSystem != nullptr && Args.bSave && Report.bSuccess)
		{
			Report.bSuccess = SaveConvertedAssets(NiagaraSystem, Report,
				[](UPackage* Package, UObject* Asset, const FString& FileName)
				{
					FSavePackageArgs SaveArgs;
					SaveArgs.TopLevelFlags = RF_Public | RF_Standalone;
					return UPackage::SavePackage(Package, Asset, *FileName, SaveArgs);
				});
		}

		if (PreviewScene.IsValid() && NiagaraSystem != nullptr && Report.bSuccess)
		{
			const FString AssetOutDir = FPaths::Combine(Args.OutDir, CascadeSystem->GetName());
			IFileManager::Get().MakeDirectory(*AssetOutDir, true);
			CaptureComparison(*PreviewScene, CascadeSystem, NiagaraSystem, Args, AssetOutDir);
		}

		// A materials-only pass saves materials even when the system has other errors, so only a failed material save leaves one unsaved.
		const bool bLeftSharedMaterialUnsaved = Args.bMaterialsOnly ? !bMaterialsSaved : (Args.bSave && !Report.bSuccess && !Report.ModifiedMaterialPackages.IsEmpty());
		if (Args.MaterialUsagePolicy == ECascadeConvMaterialUsagePolicy::UpdateExisting && bLeftSharedMaterialUnsaved)
		{
			// A later conversion could reuse a shared material changed in memory but not successfully saved.
			for (int32 SkippedIndex = AssetIndex + 1; SkippedIndex < AssetPaths.Num(); ++SkippedIndex)
			{
				FCascadeConvConversionReport& SkippedReport = Reports.AddDefaulted_GetRef();
				SkippedReport.SourceAssetPath = AssetPaths[SkippedIndex].TrimStartAndEnd();
				SkippedReport.SkipReason = TEXT("A previous UpdateExisting conversion changed a shared material but did not complete successfully.");
			}
			break;
		}

		// Unsaved conversions are standalone, so purge them too; long batches otherwise grow until memory runs out.
		if (!Args.bSave)
		{
			CollectGarbage(RF_NoFlags);
		}
		if (PreviewScene.IsValid())
		{
			ReleaseRenderMemory();
		}
	}

	PreviewScene.Reset();

	WriteJsonReport(Reports, FPaths::Combine(Args.OutDir, TEXT("report.json")));
	WriteMarkdownReport(Reports, FPaths::Combine(Args.OutDir, TEXT("report.md")));

	UE_LOGF(LogFXConverterV2, Display, "Reported %d asset(s); report written to \"%ls\".", Reports.Num(), *Args.OutDir);
	return Reports.ContainsByPredicate([](const FCascadeConvConversionReport& Report) { return !Report.bSuccess; }) ? 1 : 0;
}
