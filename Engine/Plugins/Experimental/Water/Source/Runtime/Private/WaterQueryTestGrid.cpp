// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "WaterQuerySubsystem.h"

#include "DrawDebugHelpers.h"

#if ENABLE_DRAW_DEBUG && !UE_BUILD_SHIPPING

#include "Async/Async.h"
#include "Async/Future.h"
#include "Async/TaskGraphInterfaces.h"
#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Containers/Ticker.h"
#include "CoreGlobals.h"
#include "Engine/Engine.h"
#include "Engine/World.h"
#include "HAL/IConsoleManager.h"
#include "Math/Color.h"
#include "Math/UnrealMathUtility.h"
#include "Math/Vector.h"
#include "Misc/AssertionMacros.h"
#include "Misc/Optional.h"
#include "Templates/UnrealTemplate.h"
#include "UObject/StrongObjectPtrTemplates.h"
#include "UObject/WeakObjectPtrTemplates.h"

namespace WaterQueryTestGrid
{
	static int32 GTestGridEnabled = 0;

	/** Submit the yellow centre probe separately so it can still report a height when the surrounding grid crosses dry land. */
	static void QueryViewer_GameThread(UWaterQuerySubsystem& QuerySubsystem, TWeakObjectPtr<UWorld> WeakWorld, const FVector& ViewPosition)
	{
		check(IsInGameThread());

		const FWaterQueryPoint QueryPoint(ViewPosition.X, ViewPosition.Y, 0.0f);
		QuerySubsystem.QueryWaterHeight(
			FWaterQueryRequest{ .Points = MakeArrayView(&QueryPoint, 1) },
			[WeakWorld, ViewPosition](FWaterQueryResponse Response)
			{
				check(IsInGameThread());
				const TConstArrayView<FWaterQueryResult> Results = Response.GetResults();
				UWorld* World = WeakWorld.Get();
				if (!World || !GTestGridEnabled || Results.Num() != 1)
				{
					return;
				}

				const FVector SurfacePosition(ViewPosition.X, ViewPosition.Y, Results[0]);
				DrawDebugSphere(World, SurfacePosition, 30.0f, 12, FColor::Yellow, false, 0.0f);
			});
	}

	/** Exercise worker submission with one batch of red crosses. A single point without water collision fails the whole CPU batch. */
	static void QueryGridAsync(
		TWeakObjectPtr<UWaterQuerySubsystem> WeakQuerySubsystem,
		TWeakObjectPtr<UWorld> WeakWorld,
		const FVector& ViewPosition)
	{
		AsyncTask(ENamedThreads::AnyBackgroundThreadNormalTask, [WeakWorld, WeakQuerySubsystem, ViewPosition]()
		{
			TStrongObjectPtr<UWaterQuerySubsystem> QuerySubsystem = WeakQuerySubsystem.Pin();
			if (!QuerySubsystem.IsValid())
			{
				return;
			}

			constexpr int32 GridSize = 9;
			constexpr float GridSpacing = 600.0f;
			constexpr float GridHalfExtent = GridSpacing * (GridSize - 1) * 0.5f;
			TArray<FWaterQueryPoint> QueryPoints;
			QueryPoints.Reserve(GridSize * GridSize - 1);
			for (int32 YIndex = 0; YIndex < GridSize; ++YIndex)
			{
				for (int32 XIndex = 0; XIndex < GridSize; ++XIndex)
				{
					// The centre point is covered by the GT callback example.
					if (XIndex == GridSize / 2 && YIndex == GridSize / 2)
					{
						continue;
					}

					QueryPoints.Emplace(
						ViewPosition.X - GridHalfExtent + XIndex * GridSpacing,
						ViewPosition.Y - GridHalfExtent + YIndex * GridSpacing,
						0.0f);
				}
			}

			TFuture<FWaterQueryResponse> Future = QuerySubsystem->QueryWaterHeight_AnyThread(FWaterQueryRequest{ .Points = QueryPoints });
			Future.Then([WeakWorld, QueryPoints = MoveTemp(QueryPoints), ViewPosition](TFuture<FWaterQueryResponse> CompletedFuture) mutable
			{
				FWaterQueryResponse Response = CompletedFuture.Consume();
				if (Response.Status != EWaterQueryStatus::Success || Response.GetResults().Num() != QueryPoints.Num())
				{
					return;
				}

				// Future continuations may run on RT; debug drawing must wait for GT.
				ExecuteOnGameThread(TEXT("WaterQueryTestGrid_Draw"), [WeakWorld, QueryPoints = MoveTemp(QueryPoints), Response = MoveTemp(Response), ViewPosition]()
				{
					check(IsInGameThread());
					UWorld* World = WeakWorld.Get();
					if (!World || !GTestGridEnabled)
					{
						return;
					}

					constexpr float CrossLifetime = 0.0f;
					auto DrawCross = [World, &ViewPosition](const FVector& Position)
					{
						const float ArmLength = FMath::Max(6.0f, static_cast<float>(FVector::Dist(ViewPosition, Position)) * 0.025f);
						DrawDebugLine(World, Position - FVector::ForwardVector * ArmLength, Position + FVector::ForwardVector * ArmLength, FColor::Red, false, CrossLifetime);
						DrawDebugLine(World, Position - FVector::UpVector      * ArmLength, Position + FVector::UpVector      * ArmLength, FColor::Red, false, CrossLifetime);
						DrawDebugLine(World, Position - FVector::RightVector   * ArmLength, Position + FVector::RightVector   * ArmLength, FColor::Red, false, CrossLifetime);
					};

					const TConstArrayView<FWaterQueryResult> Results = Response.GetResults();
					for (int32 ResultIndex = 0; ResultIndex < Results.Num(); ++ResultIndex)
					{
						FVector Position(QueryPoints[ResultIndex]);
						Position.Z = Results[ResultIndex];
						DrawCross(Position);
					}
				});
			});
		});
	}

	/** Exists only while the grid is enabled. The base class unregisters the ticker when the optional below is reset or destroyed. */
	class FTestGridTicker final : public FTSTickerObjectBase
	{
	public:
		/** Centre each world's probes on its first view from the last rendered frame. */
		virtual bool Tick(float DeltaTime) override;
	};

	bool FTestGridTicker::Tick(float /*DeltaTime*/)
	{
		if (!GEngine)
		{
			return true;
		}

		for (const FWorldContext& WorldContext : GEngine->GetWorldContexts())
		{
			UWorld* World = WorldContext.World();
			if (!World)
			{
				continue;
			}

			UWaterQuerySubsystem* QuerySubsystem = World->GetSubsystem<UWaterQuerySubsystem>();
			if (!QuerySubsystem || World->ViewLocationsRenderedLastFrame.IsEmpty())
			{
				continue;
			}

			const FVector ViewPosition = World->ViewLocationsRenderedLastFrame[0];
			QueryViewer_GameThread(*QuerySubsystem, World, ViewPosition);
			QueryGridAsync(QuerySubsystem, World, ViewPosition);
		}

		return true;
	}

	static void OnTestGridCVarChanged(IConsoleVariable*)
	{
		static TOptional<FTestGridTicker> Ticker;

		if (!GTestGridEnabled)
		{
			Ticker.Reset();
		}
		else if (!Ticker)
		{
			Ticker.Emplace();
		}
	}

	static FAutoConsoleVariableRef CVarWaterQueryTestGrid(
		TEXT("r.Water.Query.TestGrid"),
		GTestGridEnabled,
		TEXT("Enable water query examples: a yellow GT callback probe below the viewer and red worker/future grid probes."),
		FConsoleVariableDelegate::CreateStatic(&OnTestGridCVarChanged));
}

#endif
