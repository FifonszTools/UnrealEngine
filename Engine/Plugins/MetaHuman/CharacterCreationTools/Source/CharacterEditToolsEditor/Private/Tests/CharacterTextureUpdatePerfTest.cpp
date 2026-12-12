// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Algo/Sort.h"
#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "Engine/Texture2D.h"
#include "Engine/Texture2DDynamic.h"
#include "Engine/TextureRenderTarget2D.h"
#include "DynamicRHI.h"
#include "HAL/Event.h"
#include "HAL/FileManager.h"
#include "HAL/PlatformMemory.h"
#include "HAL/PlatformProcess.h"
#include "HAL/PlatformTime.h"
#include "ImageCore.h"
#include "ImageCoreUtils.h"
#include "MaterialDomain.h"
#include "Materials/Material.h"
#include "Materials/MaterialBuildData.h"
#include "Materials/MaterialExpressionTextureSampleParameter.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "Materials/MaterialRenderProxy.h"
#include "Misc/AutomationTest.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "PooledRenderTarget.h"
#include "RenderGraphBuilder.h"
#include "RenderGraphUtils.h"
#include "RenderingThread.h"
#include "RHICommandList.h"
#include "RHIGlobals.h"
#include "RHIGPUReadback.h"
#include "RHIStats.h"
#include "RenderTimer.h"
#include "ShaderCompiler.h"
#include "TextureResource.h"
#include "TextureSynthesis/CharacterTextureSynthesisState.h"
#include "TextureSynthesisGPUImage.h"
#include "Tests/TextureSynthesisTestHooks.h"
#include "Async/TaskGraphInterfaces.h"
#include "UObject/GarbageCollection.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"
#include "UObject/UObjectIterator.h"

#if WITH_DEV_AUTOMATION_TESTS

/**
 * Benchmark of the ways the texture synthesis tool can show a result: a new transient UTexture2D per result (today), one
 * reused UTexture2D updated in place, a render target, a GPU-resident copy, and a UTexture2DDynamic. Each option runs N
 * updates of a BGRA8 sRGB image at the stylized output sizes on a material instance of the face skin material and
 * reports the game-thread, render-thread and GPU-completion times, memory and GC behaviour. Raw numbers go to
 * Saved/Automation/TextureUpdatePerf.
 */
namespace UE::CharacterTextureUpdatePerf
{
	const TCHAR* const FortFaceMaterialPath = TEXT("/MetaHumanFortClass/MaterialEditToolPack/Skin/Materials/MI_FortSkin_Face_UI.MI_FortSkin_Face_UI");
	const FName TextureParameter(TEXT("Base Color"));
	const FName UseTextureParameter(TEXT("Use Base Color Texture"));
	constexpr int32 NumWarmup = 5;
	constexpr int32 NumUpdates = 60;

	enum class EOption : uint8
	{
		A_NewTexture2D,
		B1_ReuseTexture2D_NoBulk,
		B2_ReuseTexture2D_Bulk,
		C1_RenderTargetUpload,
		C2_RenderTargetGPUCopy,
		D_Texture2DDynamic,
		R_ReadbackReference,
		/** The prototype's path: a TS GPU image copied into the reused UTexture2D (FTextureSynthesisGPUImage::EnqueueCopyTo); its CPU mip stays stale. */
		C2T_ReuseTexture2DGPUCopy,
	};

	const TCHAR* LexToString(EOption InOption)
	{
		switch (InOption)
		{
		case EOption::A_NewTexture2D: return TEXT("A_NewTexture2D");
		case EOption::B1_ReuseTexture2D_NoBulk: return TEXT("B1_ReuseTexture2D_UpdateRegions_NoBulk");
		case EOption::B2_ReuseTexture2D_Bulk: return TEXT("B2_ReuseTexture2D_UpdateRegions_Bulk");
		case EOption::C1_RenderTargetUpload: return TEXT("C1_RenderTarget_Upload");
		case EOption::C2_RenderTargetGPUCopy: return TEXT("C2_RenderTarget_GPUCopy");
		case EOption::D_Texture2DDynamic: return TEXT("D_Texture2DDynamic_Upload");
		case EOption::R_ReadbackReference: return TEXT("R_Readback_8bit_Output");
		case EOption::C2T_ReuseTexture2DGPUCopy: return TEXT("C2T_ReuseTexture2D_GPUImageCopy");
		default: return TEXT("?");
		}
	}

	/** One update. Times in ms. */
	struct FSample
	{
		double GTCreate = 0.0;
		double GTCopy = 0.0;
		double GTResource = 0.0;
		double GTMaterial = 0.0;
		double GTTotal = 0.0;
		double RTWork = 0.0;
		double RTUniform = 0.0;
		double GPUDone = 0.0;
		double ReadbackMap = 0.0;
	};

	struct FMemorySnapshot
	{
		uint64 NonStreamingTextureBytes = 0;
		uint64 StreamingTextureBytes = 0;
		uint64 UsedPhysical = 0;
		int32 LiveTransientTexture2D = 0;
	};

	FMemorySnapshot TakeMemorySnapshot()
	{
		FlushRenderingCommands();
		FMemorySnapshot Snapshot;
		FTextureMemoryStats Stats;
		RHIGetTextureMemoryStats(Stats);
		Snapshot.NonStreamingTextureBytes = Stats.NonStreamingMemorySize;
		Snapshot.StreamingTextureBytes = Stats.StreamingMemorySize;
		Snapshot.UsedPhysical = FPlatformMemory::GetStats().UsedPhysical;
		for (TObjectIterator<UTexture2D> It; It; ++It)
		{
			if (It->GetOuter() == GetTransientPackage() && It->GetName().StartsWith(TEXT("TexUpdatePerf_")))
			{
				++Snapshot.LiveTransientTexture2D;
			}
		}
		return Snapshot;
	}

	double Percentile(TArray<double> InValues, double InP)
	{
		if (InValues.IsEmpty())
		{
			return 0.0;
		}
		Algo::Sort(InValues);
		const int32 Index = FMath::Clamp(FMath::CeilToInt(InP * InValues.Num()) - 1, 0, InValues.Num() - 1);
		return InValues[Index];
	}

	/** Render-thread timing of the commands one update enqueues: a gate holds the render thread until the update is enqueued. */
	struct FRenderTiming
	{
		double Start = 0.0;
		double WorkEnd = 0.0;
		double UniformEnd = 0.0;
		double GPUDone = 0.0;
		bool bGateTimedOut = false;
		bool bGPUTimedOut = false;
	};

	class FGate
	{
	public:
		FGate()
			: Event(FPlatformProcess::GetSynchEventFromPool(true))
			, Timing(MakeShared<FRenderTiming>())
		{
			FEvent* LocalEvent = Event;
			TSharedRef<FRenderTiming> LocalTiming = Timing;
			ENQUEUE_RENDER_COMMAND(TexUpdatePerfGate)([LocalEvent, LocalTiming](FRHICommandListImmediate&)
			{
				LocalTiming->bGateTimedOut = !LocalEvent->Wait(10000);
				LocalTiming->Start = FPlatformTime::Seconds();
			});
		}

		/** Ends the measured span: times the uniform expression update a draw would do, then waits for the GPU. */
		void Close(FMaterialRenderProxy* InProxy)
		{
			TSharedRef<FRenderTiming> LocalTiming = Timing;
			FGPUFenceRHIRef Fence = RHICreateGPUFence(TEXT("TexUpdatePerf"));
			ENQUEUE_RENDER_COMMAND(TexUpdatePerfEnd)([LocalTiming, InProxy, Fence](FRHICommandListImmediate& RHICmdList)
			{
				LocalTiming->WorkEnd = FPlatformTime::Seconds();
				if (InProxy)
				{
					InProxy->UpdateUniformExpressionCacheIfNeeded(RHICmdList, GMaxRHIFeatureLevel);
				}
				LocalTiming->UniformEnd = FPlatformTime::Seconds();
				RHICmdList.WriteGPUFence(Fence);
				RHICmdList.ImmediateFlush(EImmediateFlushType::FlushRHIThread);
				const double Deadline = FPlatformTime::Seconds() + 5.0;
				while (!Fence->Poll() && FPlatformTime::Seconds() < Deadline)
				{
					FPlatformProcess::SleepNoStats(0.00005f);
				}
				LocalTiming->bGPUTimedOut = !Fence->Poll();
				LocalTiming->GPUDone = FPlatformTime::Seconds();
			});
			Event->Trigger();
			FlushRenderingCommands();
			FPlatformProcess::ReturnSynchEventToPool(Event);
			Event = nullptr;
		}

		FEvent* Event;
		TSharedRef<FRenderTiming> Timing;
	};

	/** Like CreateOutputTexture of the tool (CharacterEditTextureSynthesisTool.cpp), with its phases timed. */
	UTexture2D* CreateOutputTexture(const FImage& InImage, FName InName, FSample& OutSample)
	{
		const double T0 = FPlatformTime::Seconds();
		ERawImageFormat::Type MipFormat = InImage.Format;
		const EPixelFormat PixelFormat = FImageCoreUtils::GetPixelFormatForRawImageFormat(InImage.Format, &MipFormat);
		UTexture2D* Texture = UTexture2D::CreateTransient(InImage.SizeX, InImage.SizeY, PixelFormat, InName);
		const double T1 = FPlatformTime::Seconds();
		Texture->bNotOfflineProcessed = true;
		Texture->SRGB = InImage.GammaSpace != EGammaSpace::Linear;
		Texture->CompressionSettings = TC_Default;
		FByteBulkData& BulkData = Texture->GetPlatformData()->Mips[0].BulkData;
		uint8* MipData = static_cast<uint8*>(BulkData.Lock(LOCK_READ_WRITE));
		FImageCore::CopyImage(InImage, FImageView(MipData, InImage.SizeX, InImage.SizeY, 1, MipFormat, InImage.GammaSpace));
		BulkData.Unlock();
		const double T2 = FPlatformTime::Seconds();
		Texture->UpdateResource();
		const double T3 = FPlatformTime::Seconds();
		OutSample.GTCreate += (T1 - T0) * 1000.0;
		OutSample.GTCopy += (T2 - T1) * 1000.0;
		OutSample.GTResource += (T3 - T2) * 1000.0;
		return Texture;
	}

	/** A heap copy of the pixels that the render command frees after the RHI has consumed them. */
	uint8* CopyPixels(const FImage& InImage)
	{
		const int64 NumBytes = InImage.RawData.Num();
		uint8* Copy = static_cast<uint8*>(FMemory::Malloc(NumBytes));
		FMemory::Memcpy(Copy, InImage.RawData.GetData(), NumBytes);
		return Copy;
	}

	void EnqueueUpload(FTextureResource* InResource, uint8* InPixels, int32 InSizeX, int32 InSizeY)
	{
		ENQUEUE_RENDER_COMMAND(TexUpdatePerfUpload)([InResource, InPixels, InSizeX, InSizeY](FRHICommandListImmediate& RHICmdList)
		{
			FRHITexture* Texture = InResource->GetTexture2DRHI();
			if (Texture)
			{
				RHICmdList.UpdateTexture2D(Texture, 0, FUpdateTextureRegion2D(0, 0, 0, 0, InSizeX, InSizeY), InSizeX * 4, InPixels);
			}
			RHICmdList.EnqueueLambda([InPixels](FRHICommandList&) { FMemory::Free(InPixels); });
		});
	}

	struct FOptionResult
	{
		EOption Option = EOption::A_NewTexture2D;
		FIntPoint Size;
		TArray<FSample> Samples;
		FMemorySnapshot Before;
		FMemorySnapshot AfterUpdates;
		FMemorySnapshot AfterGC;
		double GCSeconds = 0.0;
		int32 RenamedTextures = 0;
		bool bContentMatches = false;
		bool bRHISRGB = false;
		bool bCPUDataMatches = false;
		bool bHasCPUData = false;
		bool bAcceptedByParameter = false;
		FString ParameterMessage;
		int32 GateTimeouts = 0;
		int32 GPUTimeouts = 0;
	};

	/** The texture parameter expression of InMaterial named InName, in the material or its functions. */
	UMaterialExpressionTextureSampleParameter* FindTextureParameterExpression(const UMaterialInterface* InMaterial, FName InName)
	{
		const UMaterial* Base = InMaterial ? InMaterial->GetMaterial_Concurrent() : nullptr;
		if (!Base)
		{
			return nullptr;
		}
		TArray<UMaterialExpressionTextureSampleParameter*> Expressions;
		Base->GetPartial<FMaterialBuildEngineData>().GetAllExpressionsInMaterialAndFunctionsOfType(Expressions);
		for (UMaterialExpressionTextureSampleParameter* Expression : Expressions)
		{
			if (Expression && Expression->ParameterName == InName)
			{
				return Expression;
			}
		}
		return nullptr;
	}

	void FillImage(FImage& InOutImage, int32 InIteration)
	{
		FColor* Pixels = reinterpret_cast<FColor*>(InOutImage.RawData.GetData());
		const int64 NumPixels = int64(InOutImage.SizeX) * InOutImage.SizeY;
		const uint8 Seed = static_cast<uint8>(InIteration * 37);
		for (int64 Index = 0; Index < NumPixels; ++Index)
		{
			Pixels[Index] = FColor(static_cast<uint8>(Index + Seed), static_cast<uint8>((Index >> 8) + Seed), static_cast<uint8>((Index >> 16) ^ Seed), 255);
		}
	}

	FOptionResult RunOption(FAutomationTestBase& InTest, EOption InOption, FIntPoint InSize, UMaterialInterface* InParent)
	{
		FOptionResult Result;
		Result.Option = InOption;
		Result.Size = InSize;

		CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS, true);
		FlushRenderingCommands();
		Result.Before = TakeMemorySnapshot();

		TStrongObjectPtr<UMaterialInstanceDynamic> Material(UMaterialInstanceDynamic::Create(InParent, GetTransientPackage()));
		Material->SetScalarParameterValue(UseTextureParameter, 1.0f);
		FMaterialRenderProxy* Proxy = Material->GetRenderProxy();

		// The last update writes an image no earlier update wrote, so a stale GPU or CPU copy shows.
		FImage Images[3];
		for (int32 Index = 0; Index < 3; ++Index)
		{
			Images[Index].Init(InSize.X, InSize.Y, ERawImageFormat::BGRA8, EGammaSpace::sRGB);
			FillImage(Images[Index], Index);
		}

		TStrongObjectPtr<UTexture2D> Texture2D;
		TStrongObjectPtr<UTextureRenderTarget2D> RenderTarget;
		TStrongObjectPtr<UTexture2DDynamic> Dynamic;
		FTextureRHIRef GPUSource;
		TRefCountPtr<FRDGPooledBuffer> GPUOutputBuffer;
		TArray<uint8> ReadbackDestination;
		TSharedPtr<const UE::TextureSynthesis::FTextureSynthesisGPUImage> GPUImage;
		int32 NameCounter = 0;
		if (InOption == EOption::C2T_ReuseTexture2DGPUCopy)
		{
			FSample Unused;
			Texture2D.Reset(CreateOutputTexture(Images[0], MakeUniqueObjectName(GetTransientPackage(), UTexture2D::StaticClass(), TEXT("TexUpdatePerf_GPUImage")), Unused));
			Material->SetTextureParameterValue(TextureParameter, Texture2D.Get());
			GPUImage = UE::TextureSynthesis::Tests::MakeGPUImageForTests(Images[1]);
		}

		if (InOption == EOption::C1_RenderTargetUpload || InOption == EOption::C2_RenderTargetGPUCopy)
		{
			RenderTarget.Reset(NewObject<UTextureRenderTarget2D>(GetTransientPackage(), MakeUniqueObjectName(GetTransientPackage(), UTextureRenderTarget2D::StaticClass(), TEXT("TexUpdatePerf_RT")), RF_Transient));
			RenderTarget->ClearColor = FLinearColor::Black;
			RenderTarget->InitCustomFormat(InSize.X, InSize.Y, PF_B8G8R8A8, /*bInForceLinearGamma*/ false);
			RenderTarget->UpdateResourceImmediate(true);
			Material->SetTextureParameterValue(TextureParameter, RenderTarget.Get());
		}
		if (InOption == EOption::D_Texture2DDynamic)
		{
			Dynamic.Reset(UTexture2DDynamic::Create(InSize.X, InSize.Y, FTexture2DDynamicCreateInfo(PF_B8G8R8A8, false, /*InSRGB*/ true)));
			Material->SetTextureParameterValue(TextureParameter, Dynamic.Get());
		}
		if (InOption == EOption::C2_RenderTargetGPUCopy || InOption == EOption::R_ReadbackReference)
		{
			// A result that is already on the GPU, as the 8-bit output of a texture request is: a texture for the copy, a buffer for the readback.
			const FImage* Source = &Images[1];
			ENQUEUE_RENDER_COMMAND(TexUpdatePerfGPUSource)([&GPUSource, &GPUOutputBuffer, Source, InOption](FRHICommandListImmediate& RHICmdList)
			{
				FRDGBuilder GraphBuilder(RHICmdList);
				if (InOption == EOption::C2_RenderTargetGPUCopy)
				{
					const FRHITextureCreateDesc Desc = FRHITextureCreateDesc::Create2D(TEXT("TexUpdatePerf.GPUResult"))
						.SetExtent(Source->SizeX, Source->SizeY)
						.SetFormat(PF_B8G8R8A8)
						.SetFlags(ETextureCreateFlags::ShaderResource | ETextureCreateFlags::UAV)
						.SetInitialState(ERHIAccess::CopyDest);
					GPUSource = RHICmdList.CreateTexture(Desc);
					RHICmdList.UpdateTexture2D(GPUSource, 0, FUpdateTextureRegion2D(0, 0, 0, 0, Source->SizeX, Source->SizeY), Source->SizeX * 4, Source->RawData.GetData());
				}
				else
				{
					const int32 NumTexels = Source->SizeX * Source->SizeY;
					FRDGBufferRef Buffer = CreateStructuredBuffer(GraphBuilder, TEXT("TexUpdatePerf.OutputBGRA"), sizeof(uint32), NumTexels, Source->RawData.GetData(), NumTexels * sizeof(uint32));
					GraphBuilder.QueueBufferExtraction(Buffer, &GPUOutputBuffer);
				}
				GraphBuilder.Execute();
			});
			FlushRenderingCommands();
			ReadbackDestination.SetNumUninitialized(InSize.X * InSize.Y * 4);
		}

		FlushRenderingCommands();
		if (GShaderCompilingManager)
		{
			GShaderCompilingManager->FinishAllCompilation();
		}

		TArray<TWeakObjectPtr<UTexture2D>> Created;
		for (int32 Iteration = 0; Iteration < NumWarmup + NumUpdates; ++Iteration)
		{
			const FImage& Image = Iteration == NumWarmup + NumUpdates - 1 ? Images[2] : Images[Iteration % 2];
			FSample Sample;
			FGate Gate;
			const double Start = FPlatformTime::Seconds();
			switch (InOption)
			{
			case EOption::A_NewTexture2D:
			{
				const FName Name = MakeUniqueObjectName(GetTransientPackage(), UTexture2D::StaticClass(), *FString::Printf(TEXT("TexUpdatePerf_%d"), NameCounter++));
				UTexture2D* NewTexture = CreateOutputTexture(Image, Name, Sample);
				const double M0 = FPlatformTime::Seconds();
				Material->SetTextureParameterValue(TextureParameter, NewTexture);
				Sample.GTMaterial = (FPlatformTime::Seconds() - M0) * 1000.0;
				Texture2D.Reset(NewTexture);
				Created.Add(NewTexture);
				break;
			}
			case EOption::B1_ReuseTexture2D_NoBulk:
			case EOption::B2_ReuseTexture2D_Bulk:
			{
				if (!Texture2D.IsValid())
				{
					const FName Name = MakeUniqueObjectName(GetTransientPackage(), UTexture2D::StaticClass(), *FString::Printf(TEXT("TexUpdatePerf_%d"), NameCounter++));
					Texture2D.Reset(CreateOutputTexture(Image, Name, Sample));
					const double M0 = FPlatformTime::Seconds();
					Material->SetTextureParameterValue(TextureParameter, Texture2D.Get());
					Sample.GTMaterial = (FPlatformTime::Seconds() - M0) * 1000.0;
					break;
				}
				const double C0 = FPlatformTime::Seconds();
				if (InOption == EOption::B2_ReuseTexture2D_Bulk)
				{
					FByteBulkData& BulkData = Texture2D->GetPlatformData()->Mips[0].BulkData;
					uint8* MipData = static_cast<uint8*>(BulkData.Lock(LOCK_READ_WRITE));
					FMemory::Memcpy(MipData, Image.RawData.GetData(), Image.RawData.Num());
					BulkData.Unlock();
				}
				uint8* Pixels = CopyPixels(Image);
				const double C1 = FPlatformTime::Seconds();
				FUpdateTextureRegion2D* Region = new FUpdateTextureRegion2D(0, 0, 0, 0, Image.SizeX, Image.SizeY);
				Texture2D->UpdateTextureRegions(0, 1, Region, Image.SizeX * 4, 4, Pixels,
					[](uint8* InData, const FUpdateTextureRegion2D* InRegions)
					{
						FMemory::Free(InData);
						delete InRegions;
					});
				const double C2 = FPlatformTime::Seconds();
				Sample.GTCopy = (C1 - C0) * 1000.0;
				Sample.GTResource = (C2 - C1) * 1000.0;
				break;
			}
			case EOption::C1_RenderTargetUpload:
			case EOption::D_Texture2DDynamic:
			{
				const double C0 = FPlatformTime::Seconds();
				uint8* Pixels = CopyPixels(Image);
				const double C1 = FPlatformTime::Seconds();
				FTextureResource* Resource = InOption == EOption::C1_RenderTargetUpload ? RenderTarget->GetResource() : Dynamic->GetResource();
				EnqueueUpload(Resource, Pixels, Image.SizeX, Image.SizeY);
				Sample.GTCopy = (C1 - C0) * 1000.0;
				Sample.GTResource = (FPlatformTime::Seconds() - C1) * 1000.0;
				break;
			}
			case EOption::C2_RenderTargetGPUCopy:
			{
				FTextureResource* Resource = RenderTarget->GetResource();
				FRHITexture* Source = GPUSource.GetReference();
				ENQUEUE_RENDER_COMMAND(TexUpdatePerfGPUCopy)([Resource, Source](FRHICommandListImmediate& RHICmdList)
				{
					FRDGBuilder GraphBuilder(RHICmdList);
					const FRDGTextureRef From = GraphBuilder.RegisterExternalTexture(CreateRenderTarget(Source, TEXT("TexUpdatePerf.GPUResult")));
					const FRDGTextureRef To = GraphBuilder.RegisterExternalTexture(CreateRenderTarget(Resource->GetTexture2DRHI(), TEXT("TexUpdatePerf.RT")));
					AddCopyTexturePass(GraphBuilder, From, To, FRHICopyTextureInfo());
					GraphBuilder.SetTextureAccessFinal(To, ERHIAccess::SRVMask);
					GraphBuilder.Execute();
				});
				Sample.GTResource = (FPlatformTime::Seconds() - Start) * 1000.0;
				break;
			}
			case EOption::C2T_ReuseTexture2DGPUCopy:
			{
				if (GPUImage.IsValid())
				{
					GPUImage->EnqueueCopyTo(Texture2D.Get());
				}
				Sample.GTResource = (FPlatformTime::Seconds() - Start) * 1000.0;
				break;
			}
			case EOption::R_ReadbackReference:
			{
				// What a preview of C2 skips: the GPU-to-CPU copy of the 8-bit output, as RunBlockingGraph does it.
				TRefCountPtr<FRDGPooledBuffer> Buffer = GPUOutputBuffer;
				uint8* Destination = ReadbackDestination.GetData();
				const uint32 NumBytes = ReadbackDestination.Num();
				double* MapMs = &Sample.ReadbackMap;
				ENQUEUE_RENDER_COMMAND(TexUpdatePerfReadback)([Buffer, Destination, NumBytes, MapMs](FRHICommandListImmediate& RHICmdList)
				{
					FRHIGPUBufferReadback Readback(TEXT("TexUpdatePerf.Readback"));
					{
						FRDGBuilder GraphBuilder(RHICmdList);
						AddEnqueueCopyPass(GraphBuilder, &Readback, GraphBuilder.RegisterExternalBuffer(Buffer), NumBytes);
						GraphBuilder.Execute();
					}
					RHICmdList.ImmediateFlush(EImmediateFlushType::FlushRHIThread);
					const double Deadline = FPlatformTime::Seconds() + 5.0;
					while (!Readback.IsReady() && FPlatformTime::Seconds() < Deadline)
					{
						FPlatformProcess::SleepNoStats(0.00005f);
					}
					const double M0 = FPlatformTime::Seconds();
					if (const void* Data = Readback.Lock(NumBytes))
					{
						FMemory::Memcpy(Destination, Data, NumBytes);
						Readback.Unlock();
					}
					*MapMs = (FPlatformTime::Seconds() - M0) * 1000.0;
				});
				break;
			}
			}
			Sample.GTTotal = (FPlatformTime::Seconds() - Start) * 1000.0;
			Gate.Close(Proxy);
			const FRenderTiming& Timing = *Gate.Timing;
			Sample.RTWork = (Timing.WorkEnd - Timing.Start) * 1000.0;
			Sample.RTUniform = (Timing.UniformEnd - Timing.WorkEnd) * 1000.0;
			Sample.GPUDone = (Timing.GPUDone - Timing.Start) * 1000.0;
			Result.GateTimeouts += Timing.bGateTimedOut ? 1 : 0;
			Result.GPUTimeouts += Timing.bGPUTimedOut ? 1 : 0;
			if (Iteration >= NumWarmup)
			{
				Result.Samples.Add(Sample);
			}
		}

		Result.AfterUpdates = TakeMemorySnapshot();
		Result.RenamedTextures = Material->RenamedTextures.Num();

		// Correctness: the GPU texture holds the last image, is sampled as sRGB, the parameter accepts the object, and the CPU copy (if any) matches.
		const FImage& Last = Images[2];
		UTexture* Shown = nullptr;
		Material->GetTextureParameterValue(TextureParameter, Shown);
		if (InOption != EOption::R_ReadbackReference && Shown && Shown->GetResource())
		{
			FTextureResource* Resource = Shown->GetResource();
			TArray<FColor> Pixels;
			bool bSRGB = false;
			ENQUEUE_RENDER_COMMAND(TexUpdatePerfVerify)([Resource, &Pixels, &bSRGB](FRHICommandListImmediate& RHICmdList)
			{
				FRHITexture* Texture = Resource->GetTexture2DRHI();
				if (Texture)
				{
					bSRGB = EnumHasAnyFlags(Texture->GetDesc().Flags, ETextureCreateFlags::SRGB);
					RHICmdList.ReadSurfaceData(Texture, FIntRect(0, 0, Texture->GetSizeX(), Texture->GetSizeY()), Pixels, FReadSurfaceDataFlags());
				}
			});
			FlushRenderingCommands();
			const FImage& Expected = InOption == EOption::C2_RenderTargetGPUCopy || InOption == EOption::C2T_ReuseTexture2DGPUCopy ? Images[1] : Last;
			Result.bRHISRGB = bSRGB;
			Result.bContentMatches = Pixels.Num() * 4 == Expected.RawData.Num() && FMemory::Memcmp(Pixels.GetData(), Expected.RawData.GetData(), Expected.RawData.Num()) == 0;
			if (UTexture2D* AsTexture2D = Cast<UTexture2D>(Shown))
			{
				FByteBulkData& BulkData = AsTexture2D->GetPlatformData()->Mips[0].BulkData;
				Result.bHasCPUData = BulkData.IsBulkDataLoaded();
				if (const void* Data = BulkData.LockReadOnly())
				{
					Result.bCPUDataMatches = BulkData.GetBulkDataSize() == Last.RawData.Num() && FMemory::Memcmp(Data, Last.RawData.GetData(), Last.RawData.Num()) == 0;
				}
				BulkData.Unlock();
			}
		}
		if (UMaterialExpressionTextureSampleParameter* Expression = FindTextureParameterExpression(InParent, TextureParameter))
		{
			Result.bAcceptedByParameter = Shown && Expression->TextureIsValid(Shown, Result.ParameterMessage);
			Result.ParameterMessage = FString::Printf(TEXT("%s sampler %d: %s"), *Expression->GetClass()->GetName(), static_cast<int32>(Expression->SamplerType), *Result.ParameterMessage);
		}
		else
		{
			Result.ParameterMessage = TEXT("parameter expression not found");
		}

		// The textures the updates left behind are released by the next GC, as the tool's old textures are.
		Material.Reset();
		Texture2D.Reset();
		RenderTarget.Reset();
		Dynamic.Reset();
		GPUImage.Reset();
		ENQUEUE_RENDER_COMMAND(TexUpdatePerfRelease)([GPUSource = MoveTemp(GPUSource), GPUOutputBuffer = MoveTemp(GPUOutputBuffer)](FRHICommandListImmediate&) mutable
		{
			GPUSource.SafeRelease();
			GPUOutputBuffer.SafeRelease();
		});
		const double GCStart = FPlatformTime::Seconds();
		CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS, true);
		Result.GCSeconds = FPlatformTime::Seconds() - GCStart;
		FlushRenderingCommands();
		Result.AfterGC = TakeMemorySnapshot();
		return Result;
	}

	FString ToCSVRow(const FOptionResult& InResult, int32 InIndex, const FSample& InSample)
	{
		return FString::Printf(TEXT("%s,%dx%d,%d,%.4f,%.4f,%.4f,%.4f,%.4f,%.4f,%.4f,%.4f,%.4f"), LexToString(InResult.Option), InResult.Size.X, InResult.Size.Y, InIndex,
			InSample.GTCreate, InSample.GTCopy, InSample.GTResource, InSample.GTMaterial, InSample.GTTotal, InSample.RTWork, InSample.RTUniform, InSample.GPUDone, InSample.ReadbackMap);
	}

	FString Summarize(const FOptionResult& InResult)
	{
		const auto Stat = [&InResult](double FSample::* InField)
		{
			TArray<double> Values;
			for (const FSample& Sample : InResult.Samples)
			{
				Values.Add(Sample.*InField);
			}
			return FString::Printf(TEXT("%.3f/%.3f"), Percentile(Values, 0.5), Percentile(Values, 0.95));
		};
		const double MB = 1024.0 * 1024.0;
		return FString::Printf(TEXT("%s,%dx%d,N=%d,GTTotal=%s,GTCreate=%s,GTCopy=%s,GTResource=%s,GTMaterial=%s,RTWork=%s,RTUniform=%s,GPUDone=%s,ReadbackMap=%s,")
			TEXT("LiveTex2DBeforeGC=%d,LiveTex2DAfterGC=%d,TexMemBeforeMB=%.1f,TexMemAfterUpdatesMB=%.1f,TexMemAfterGCMB=%.1f,PhysBeforeMB=%.1f,PhysAfterUpdatesMB=%.1f,PhysAfterGCMB=%.1f,GCms=%.1f,")
			TEXT("RenamedTextures=%d,ContentMatches=%d,RHISRGB=%d,HasCPUData=%d,CPUDataMatches=%d,AcceptedByParameter=%d,GateTimeouts=%d,GPUTimeouts=%d,Parameter=%s"),
			LexToString(InResult.Option), InResult.Size.X, InResult.Size.Y, InResult.Samples.Num(), *Stat(&FSample::GTTotal), *Stat(&FSample::GTCreate), *Stat(&FSample::GTCopy),
			*Stat(&FSample::GTResource), *Stat(&FSample::GTMaterial), *Stat(&FSample::RTWork), *Stat(&FSample::RTUniform), *Stat(&FSample::GPUDone), *Stat(&FSample::ReadbackMap),
			InResult.AfterUpdates.LiveTransientTexture2D, InResult.AfterGC.LiveTransientTexture2D,
			(InResult.Before.NonStreamingTextureBytes + InResult.Before.StreamingTextureBytes) / MB, (InResult.AfterUpdates.NonStreamingTextureBytes + InResult.AfterUpdates.StreamingTextureBytes) / MB,
			(InResult.AfterGC.NonStreamingTextureBytes + InResult.AfterGC.StreamingTextureBytes) / MB,
			InResult.Before.UsedPhysical / MB, InResult.AfterUpdates.UsedPhysical / MB, InResult.AfterGC.UsedPhysical / MB, InResult.GCSeconds * 1000.0,
			InResult.RenamedTextures, InResult.bContentMatches, InResult.bRHISRGB, InResult.bHasCPUData, InResult.bCPUDataMatches, InResult.bAcceptedByParameter,
			InResult.GateTimeouts, InResult.GPUTimeouts, *InResult.ParameterMessage);
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCharacterTextureUpdatePerfTest, "CharacterCreationTools.TextureSynthesis.Perf.TextureUpdate",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::PerfFilter | EAutomationTestFlags::NonNullRHI)

bool FCharacterTextureUpdatePerfTest::RunTest(const FString& Parameters)
{
	using namespace UE::CharacterTextureUpdatePerf;

	UMaterialInterface* Parent = LoadObject<UMaterialInterface>(nullptr, FortFaceMaterialPath);
	if (!Parent)
	{
		AddWarning(FString::Printf(TEXT("%s is not there; using the default surface material"), FortFaceMaterialPath));
		Parent = UMaterial::GetDefaultMaterial(MD_Surface);
	}
	if (GShaderCompilingManager)
	{
		GShaderCompilingManager->FinishAllCompilation();
	}
	AddInfo(FString::Printf(TEXT("TextureUpdatePerf: material %s, RHI %s, adapter %s"), *Parent->GetPathName(), GDynamicRHI ? GDynamicRHI->GetName() : TEXT("none"), *GRHIGlobals.GpuInfo.AdapterName));

	const TArray<FIntPoint> Sizes = { FIntPoint(1024, 1024), FIntPoint(2048, 1024) };
	const TArray<EOption> Options = { EOption::A_NewTexture2D, EOption::B1_ReuseTexture2D_NoBulk, EOption::B2_ReuseTexture2D_Bulk, EOption::C1_RenderTargetUpload,
		EOption::C2_RenderTargetGPUCopy, EOption::D_Texture2DDynamic, EOption::R_ReadbackReference, EOption::C2T_ReuseTexture2DGPUCopy };

	TArray<FString> Raw = { TEXT("option,size,index,gt_create_ms,gt_copy_ms,gt_resource_ms,gt_material_ms,gt_total_ms,rt_work_ms,rt_uniform_ms,gpu_done_ms,readback_map_ms") };
	TArray<FString> Summary;
	for (const FIntPoint& Size : Sizes)
	{
		for (const EOption Option : Options)
		{
			const FOptionResult Result = RunOption(*this, Option, Size, Parent);
			for (int32 Index = 0; Index < Result.Samples.Num(); ++Index)
			{
				Raw.Add(ToCSVRow(Result, Index, Result.Samples[Index]));
			}
			const FString Line = Summarize(Result);
			Summary.Add(Line);
			AddInfo(FString::Printf(TEXT("TextureUpdatePerf: %s"), *Line));
			TestEqual(FString::Printf(TEXT("%s %dx%d: no render-thread gate timed out"), LexToString(Option), Size.X, Size.Y), Result.GateTimeouts, 0);
			if (Option != EOption::R_ReadbackReference)
			{
				TestTrue(FString::Printf(TEXT("%s %dx%d: the GPU texture holds the last image"), LexToString(Option), Size.X, Size.Y), Result.bContentMatches);
			}
		}
	}

	// What C2 moves to a commit: the lazy readback of a GPU image (FTextureSynthesisGPUImage::ReadBackAsync, a task that
	// waits for the GPU, the game thread pumping its tasks as frames do) and the PNG store of the read back pixels.
	TArray<FString> ReadBackRaw = { TEXT("size,index,call_gt_ms,readback_latency_ms,png_store_gt_ms,pixels_match") };
	for (const FIntPoint& Size : Sizes)
	{
		FImage Image(Size.X, Size.Y, ERawImageFormat::BGRA8, EGammaSpace::sRGB);
		FillImage(Image, 1);
		TArray<double> Calls;
		TArray<double> Latencies;
		TArray<double> Stores;
		int32 NumMatching = 0;
		constexpr int32 NumReadBacks = 20;
		for (int32 Index = 0; Index < NumReadBacks + 2; ++Index)
		{
			const TSharedPtr<const UE::TextureSynthesis::FTextureSynthesisGPUImage> Source = UE::TextureSynthesis::Tests::MakeGPUImageForTests(Image);
			if (!Source.IsValid())
			{
				break;
			}
			bool bDone = false;
			double DoneTime = 0.0;
			FImage ReadBack;
			const double Start = FPlatformTime::Seconds();
			Source->ReadBackAsync([&bDone, &DoneTime, &ReadBack](const FImage& InImage)
			{
				DoneTime = FPlatformTime::Seconds();
				ReadBack = InImage;
				bDone = true;
			});
			const double CallMs = (FPlatformTime::Seconds() - Start) * 1000.0;
			while (!bDone && FPlatformTime::Seconds() - Start < 10.0)
			{
				FTaskGraphInterface::Get().ProcessThreadUntilIdle(ENamedThreads::GameThread);
				FPlatformProcess::SleepNoStats(0.0f);
			}
			const double StoreStart = FPlatformTime::Seconds();
			FCharacterTextureSynthesisState State;
			State.Store(FSoftObjectPath(TEXT("/TextureSynthesis/DA_StylizedTextureSynthesisConfig.DA_StylizedTextureSynthesisConfig")), TEXT("Albedo"), ECharacterTextureOrigin::Synthesized,
				ReadBack, TEXT("key"), TEXT("version"));
			const double StoreMs = (FPlatformTime::Seconds() - StoreStart) * 1000.0;
			const bool bMatches = bDone && ReadBack.RawData == Image.RawData;
			if (Index >= 2)
			{
				Calls.Add(CallMs);
				Latencies.Add((DoneTime - Start) * 1000.0);
				Stores.Add(StoreMs);
				NumMatching += bMatches ? 1 : 0;
				ReadBackRaw.Add(FString::Printf(TEXT("%dx%d,%d,%.4f,%.4f,%.4f,%d"), Size.X, Size.Y, Index - 2, CallMs, (DoneTime - Start) * 1000.0, StoreMs, bMatches ? 1 : 0));
			}
		}
		const FString Line = FString::Printf(TEXT("R2_GPUImage_ReadBackAsync_and_PNG,%dx%d,N=%d,CallGT=%.3f/%.3f,ReadBackLatency=%.3f/%.3f,PNGStoreGT=%.3f/%.3f,PixelsMatch=%d"),
			Size.X, Size.Y, Latencies.Num(), Percentile(Calls, 0.5), Percentile(Calls, 0.95), Percentile(Latencies, 0.5), Percentile(Latencies, 0.95), Percentile(Stores, 0.5),
			Percentile(Stores, 0.95), NumMatching);
		Summary.Add(Line);
		AddInfo(FString::Printf(TEXT("TextureUpdatePerf: %s"), *Line));
		TestEqual(FString::Printf(TEXT("R2 %dx%d: every readback gives the image"), Size.X, Size.Y), NumMatching, Latencies.Num());
	}

	const FString Directory = FPaths::ProjectSavedDir() / TEXT("Automation") / TEXT("TextureUpdatePerf");
	IFileManager::Get().MakeDirectory(*Directory, true);
	FFileHelper::SaveStringArrayToFile(ReadBackRaw, *(Directory / TEXT("readback_raw.csv")));
	FFileHelper::SaveStringArrayToFile(Raw, *(Directory / TEXT("raw.csv")));
	FFileHelper::SaveStringArrayToFile(Summary, *(Directory / TEXT("summary.txt")));
	return true;
}

namespace UE::CharacterTextureUpdatePerf
{
	/**
	 * A picker drag as the tool sees it: one result every FramesPerResult editor frames (a warm 2048x1024 request takes
	 * 27-45 ms, two to three frames), written the way an option writes it, with no flush between frames. Records the frame
	 * stats of every frame and the game-thread time of every update, then the textures left for the garbage collector.
	 */
	class FFramedDragCommand : public IAutomationLatentCommand
	{
	public:
		FFramedDragCommand(FAutomationTestBase& InTest, UMaterialInterface* InParent)
			: Test(InTest)
			, Parent(InParent)
		{
			Options = { EOption::A_NewTexture2D, EOption::B2_ReuseTexture2D_Bulk, EOption::C1_RenderTargetUpload, EOption::D_Texture2DDynamic, EOption::C2_RenderTargetGPUCopy,
				EOption::C2T_ReuseTexture2DGPUCopy };
			Raw.Add(TEXT("option,frame,frame_ms,gt_frame_ms,rt_frame_ms,gpu_frame_ms,updated,update_gt_ms"));
		}

		virtual bool Update() override
		{
			const double Now = FPlatformTime::Seconds();
			if (!bStarted)
			{
				bStarted = true;
				LastFrame = Now;
				return StartOption() ? false : Finish();
			}

			const double FrameMs = (Now - LastFrame) * 1000.0;
			LastFrame = Now;
			const double GTFrameMs = FPlatformTime::ToMilliseconds(GGameThreadTime);
			const double RTFrameMs = FPlatformTime::ToMilliseconds(GRenderThreadTime);
			const double GPUFrameMs = FPlatformTime::ToMilliseconds(RHIGetGPUFrameCycles(0));

			double UpdateMs = 0.0;
			const bool bUpdate = Frame >= IdleFrames && (Frame - IdleFrames) % FramesPerResult == 0 && NumUpdatesDone < NumDragUpdates;
			if (bUpdate)
			{
				const double Start = FPlatformTime::Seconds();
				WriteResult(NumUpdatesDone % 2);
				UpdateMs = (FPlatformTime::Seconds() - Start) * 1000.0;
				++NumUpdatesDone;
				UpdateTimes.Add(UpdateMs);
			}
			if (Frame >= IdleFrames)
			{
				DragFrames.Add(FrameMs);
				DragRTFrames.Add(RTFrameMs);
				DragGPUFrames.Add(GPUFrameMs);
			}
			else if (Frame > 2)
			{
				IdleFrameTimes.Add(FrameMs);
			}
			Raw.Add(FString::Printf(TEXT("%s,%d,%.3f,%.3f,%.3f,%.3f,%d,%.4f"), LexToString(Options[OptionIndex]), Frame, FrameMs, GTFrameMs, RTFrameMs, GPUFrameMs, bUpdate ? 1 : 0, UpdateMs));
			++Frame;

			if (NumUpdatesDone < NumDragUpdates || Frame < IdleFrames + NumDragUpdates * FramesPerResult + TailFrames)
			{
				return false;
			}
			EndOption();
			++OptionIndex;
			return StartOption() ? false : Finish();
		}

	private:
		static constexpr int32 IdleFrames = 30;
		static constexpr int32 FramesPerResult = 2;
		static constexpr int32 NumDragUpdates = 150;
		static constexpr int32 TailFrames = 10;

		bool StartOption()
		{
			if (!Options.IsValidIndex(OptionIndex))
			{
				return false;
			}
			CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS, true);
			Before = TakeMemorySnapshot();
			Material.Reset(UMaterialInstanceDynamic::Create(Parent, GetTransientPackage()));
			Material->SetScalarParameterValue(UseTextureParameter, 1.0f);
			for (int32 Index = 0; Index < 2; ++Index)
			{
				Images[Index].Init(Size.X, Size.Y, ERawImageFormat::BGRA8, EGammaSpace::sRGB);
				FillImage(Images[Index], Index);
			}
			const EOption Option = Options[OptionIndex];
			if (Option == EOption::C1_RenderTargetUpload || Option == EOption::C2_RenderTargetGPUCopy)
			{
				RenderTarget.Reset(NewObject<UTextureRenderTarget2D>(GetTransientPackage(), NAME_None, RF_Transient));
				RenderTarget->InitCustomFormat(Size.X, Size.Y, PF_B8G8R8A8, /*bInForceLinearGamma*/ false);
				RenderTarget->UpdateResourceImmediate(true);
				Material->SetTextureParameterValue(TextureParameter, RenderTarget.Get());
			}
			if (Option == EOption::D_Texture2DDynamic)
			{
				Dynamic.Reset(UTexture2DDynamic::Create(Size.X, Size.Y, FTexture2DDynamicCreateInfo(PF_B8G8R8A8, false, /*InSRGB*/ true)));
				Material->SetTextureParameterValue(TextureParameter, Dynamic.Get());
			}
			if (Option == EOption::C2T_ReuseTexture2DGPUCopy)
			{
				FSample Unused;
				Texture2D.Reset(CreateOutputTexture(Images[0], MakeUniqueObjectName(GetTransientPackage(), UTexture2D::StaticClass(), TEXT("TexUpdatePerf_Drag")), Unused));
				Material->SetTextureParameterValue(TextureParameter, Texture2D.Get());
				GPUImages[0] = UE::TextureSynthesis::Tests::MakeGPUImageForTests(Images[0]);
				GPUImages[1] = UE::TextureSynthesis::Tests::MakeGPUImageForTests(Images[1]);
			}
			if (Option == EOption::C2_RenderTargetGPUCopy)
			{
				const FImage* Source = &Images[1];
				FTextureRHIRef* Target = &GPUSource;
				ENQUEUE_RENDER_COMMAND(TexUpdatePerfFramedSource)([Target, Source](FRHICommandListImmediate& RHICmdList)
				{
					const FRHITextureCreateDesc Desc = FRHITextureCreateDesc::Create2D(TEXT("TexUpdatePerf.GPUResult"))
						.SetExtent(Source->SizeX, Source->SizeY)
						.SetFormat(PF_B8G8R8A8)
						.SetFlags(ETextureCreateFlags::ShaderResource | ETextureCreateFlags::UAV)
						.SetInitialState(ERHIAccess::CopyDest);
					*Target = RHICmdList.CreateTexture(Desc);
					RHICmdList.UpdateTexture2D(*Target, 0, FUpdateTextureRegion2D(0, 0, 0, 0, Source->SizeX, Source->SizeY), Source->SizeX * 4, Source->RawData.GetData());
				});
				FlushRenderingCommands();
			}
			Frame = 0;
			NumUpdatesDone = 0;
			UpdateTimes.Reset();
			DragFrames.Reset();
			DragRTFrames.Reset();
			DragGPUFrames.Reset();
			IdleFrameTimes.Reset();
			return true;
		}

		void WriteResult(int32 InImageIndex)
		{
			const FImage& InImage = Images[InImageIndex];
			FSample Unused;
			switch (Options[OptionIndex])
			{
			case EOption::C2T_ReuseTexture2DGPUCopy:
				if (GPUImages[InImageIndex].IsValid())
				{
					GPUImages[InImageIndex]->EnqueueCopyTo(Texture2D.Get());
				}
				break;
			case EOption::A_NewTexture2D:
			{
				UTexture2D* NewTexture = CreateOutputTexture(InImage, MakeUniqueObjectName(GetTransientPackage(), UTexture2D::StaticClass(), TEXT("TexUpdatePerf_Drag")), Unused);
				Material->SetTextureParameterValue(TextureParameter, NewTexture);
				Texture2D.Reset(NewTexture);
				break;
			}
			case EOption::B2_ReuseTexture2D_Bulk:
			{
				if (!Texture2D.IsValid())
				{
					Texture2D.Reset(CreateOutputTexture(InImage, MakeUniqueObjectName(GetTransientPackage(), UTexture2D::StaticClass(), TEXT("TexUpdatePerf_Drag")), Unused));
					Material->SetTextureParameterValue(TextureParameter, Texture2D.Get());
					break;
				}
				FByteBulkData& BulkData = Texture2D->GetPlatformData()->Mips[0].BulkData;
				uint8* MipData = static_cast<uint8*>(BulkData.Lock(LOCK_READ_WRITE));
				FMemory::Memcpy(MipData, InImage.RawData.GetData(), InImage.RawData.Num());
				uint8* Pixels = static_cast<uint8*>(FMemory::Malloc(InImage.RawData.Num()));
				FMemory::Memcpy(Pixels, MipData, InImage.RawData.Num());
				BulkData.Unlock();
				Texture2D->UpdateTextureRegions(0, 1, new FUpdateTextureRegion2D(0, 0, 0, 0, InImage.SizeX, InImage.SizeY), InImage.SizeX * 4, 4, Pixels,
					[](uint8* InData, const FUpdateTextureRegion2D* InRegions)
					{
						FMemory::Free(InData);
						delete InRegions;
					});
				break;
			}
			case EOption::C1_RenderTargetUpload:
				EnqueueUpload(RenderTarget->GetResource(), CopyPixels(InImage), InImage.SizeX, InImage.SizeY);
				break;
			case EOption::D_Texture2DDynamic:
				EnqueueUpload(Dynamic->GetResource(), CopyPixels(InImage), InImage.SizeX, InImage.SizeY);
				break;
			case EOption::C2_RenderTargetGPUCopy:
			{
				FTextureResource* Resource = RenderTarget->GetResource();
				FRHITexture* Source = GPUSource.GetReference();
				ENQUEUE_RENDER_COMMAND(TexUpdatePerfFramedCopy)([Resource, Source](FRHICommandListImmediate& RHICmdList)
				{
					FRDGBuilder GraphBuilder(RHICmdList);
					const FRDGTextureRef From = GraphBuilder.RegisterExternalTexture(CreateRenderTarget(Source, TEXT("TexUpdatePerf.GPUResult")));
					const FRDGTextureRef To = GraphBuilder.RegisterExternalTexture(CreateRenderTarget(Resource->GetTexture2DRHI(), TEXT("TexUpdatePerf.RT")));
					AddCopyTexturePass(GraphBuilder, From, To, FRHICopyTextureInfo());
					GraphBuilder.SetTextureAccessFinal(To, ERHIAccess::SRVMask);
					GraphBuilder.Execute();
				});
				break;
			}
			default:
				break;
			}
		}

		void EndOption()
		{
			const FMemorySnapshot AfterDrag = TakeMemorySnapshot();
			const int32 Renamed = Material->RenamedTextures.Num();
			Material.Reset();
			Texture2D.Reset();
			RenderTarget.Reset();
			Dynamic.Reset();
			GPUImages[0].Reset();
			GPUImages[1].Reset();
			ENQUEUE_RENDER_COMMAND(TexUpdatePerfFramedRelease)([Source = MoveTemp(GPUSource)](FRHICommandListImmediate&) mutable { Source.SafeRelease(); });
			const double GCStart = FPlatformTime::Seconds();
			CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS, true);
			const double GCMs = (FPlatformTime::Seconds() - GCStart) * 1000.0;
			const FMemorySnapshot AfterGC = TakeMemorySnapshot();
			const double MB = 1024.0 * 1024.0;
			const FString Line = FString::Printf(TEXT("%s,%dx%d,updates=%d every %d frames,UpdateGT=%.3f/%.3f,IdleFrame=%.2f/%.2f,DragFrame=%.2f/%.2f/max %.2f,DragRTFrame=%.2f/%.2f,DragGPUFrame=%.2f/%.2f,")
				TEXT("LiveTex2DAfterDrag=%d,TexMemBeforeMB=%.1f,TexMemAfterDragMB=%.1f,TexMemAfterGCMB=%.1f,PhysAfterDragMinusBeforeMB=%.1f,GCms=%.1f,RenamedTextures=%d"),
				LexToString(Options[OptionIndex]), Size.X, Size.Y, NumUpdatesDone, FramesPerResult, Percentile(UpdateTimes, 0.5), Percentile(UpdateTimes, 0.95),
				Percentile(IdleFrameTimes, 0.5), Percentile(IdleFrameTimes, 0.95), Percentile(DragFrames, 0.5), Percentile(DragFrames, 0.95), Percentile(DragFrames, 1.0),
				Percentile(DragRTFrames, 0.5), Percentile(DragRTFrames, 0.95), Percentile(DragGPUFrames, 0.5), Percentile(DragGPUFrames, 0.95),
				AfterDrag.LiveTransientTexture2D, (Before.NonStreamingTextureBytes + Before.StreamingTextureBytes) / MB,
				(AfterDrag.NonStreamingTextureBytes + AfterDrag.StreamingTextureBytes) / MB, (AfterGC.NonStreamingTextureBytes + AfterGC.StreamingTextureBytes) / MB,
				(double(AfterDrag.UsedPhysical) - double(Before.UsedPhysical)) / MB, GCMs, Renamed);
			Summary.Add(Line);
			Test.AddInfo(FString::Printf(TEXT("TextureUpdatePerf framed: %s"), *Line));
		}

		bool Finish()
		{
			const FString Directory = FPaths::ProjectSavedDir() / TEXT("Automation") / TEXT("TextureUpdatePerf");
			IFileManager::Get().MakeDirectory(*Directory, true);
			FFileHelper::SaveStringArrayToFile(Raw, *(Directory / TEXT("framed_raw.csv")));
			FFileHelper::SaveStringArrayToFile(Summary, *(Directory / TEXT("framed_summary.txt")));
			return true;
		}

		FAutomationTestBase& Test;
		UMaterialInterface* Parent = nullptr;
		const FIntPoint Size = FIntPoint(2048, 1024);
		TArray<EOption> Options;
		int32 OptionIndex = 0;
		bool bStarted = false;
		double LastFrame = 0.0;
		int32 Frame = 0;
		int32 NumUpdatesDone = 0;
		FImage Images[2];
		TSharedPtr<const UE::TextureSynthesis::FTextureSynthesisGPUImage> GPUImages[2];
		TStrongObjectPtr<UMaterialInstanceDynamic> Material;
		TStrongObjectPtr<UTexture2D> Texture2D;
		TStrongObjectPtr<UTextureRenderTarget2D> RenderTarget;
		TStrongObjectPtr<UTexture2DDynamic> Dynamic;
		FTextureRHIRef GPUSource;
		FMemorySnapshot Before;
		TArray<double> UpdateTimes;
		TArray<double> DragFrames;
		TArray<double> DragRTFrames;
		TArray<double> DragGPUFrames;
		TArray<double> IdleFrameTimes;
		TArray<FString> Raw;
		TArray<FString> Summary;
	};
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCharacterTextureUpdateDragPerfTest, "CharacterCreationTools.TextureSynthesis.Perf.DragTextureUpdate",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::PerfFilter | EAutomationTestFlags::NonNullRHI)

bool FCharacterTextureUpdateDragPerfTest::RunTest(const FString& Parameters)
{
	using namespace UE::CharacterTextureUpdatePerf;

	UMaterialInterface* Parent = LoadObject<UMaterialInterface>(nullptr, FortFaceMaterialPath);
	if (!Parent)
	{
		AddWarning(FString::Printf(TEXT("%s is not there; using the default surface material"), FortFaceMaterialPath));
		Parent = UMaterial::GetDefaultMaterial(MD_Surface);
	}
	ADD_LATENT_AUTOMATION_COMMAND(FFramedDragCommand(*this, Parent));
	return true;
}

#endif
