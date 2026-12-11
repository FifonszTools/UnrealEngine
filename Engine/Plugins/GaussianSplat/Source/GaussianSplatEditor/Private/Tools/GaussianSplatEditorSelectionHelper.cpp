// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Tools/GaussianSplatEditorSelectionHelper.h"

#include "Algo/Reverse.h"
#include "EditorViewportClient.h"
#include "GeomTools.h"
#include "SceneView.h"
#include "UnrealClient.h"

namespace GaussianSplatEditorSelectionHelperPrivate
{
	bool IsPolygonConvex(const TArray<FVector2D>& Points)
	{
		const int32 PointCount = Points.Num();
		double Sign = 0.0;
		for (int32 PointIndex = 0; PointIndex < PointCount; ++PointIndex)
		{
			const FVector2D& A = Points[PointIndex];
			const FVector2D& B = Points[(PointIndex + 1) % PointCount];
			const FVector2D& C = Points[(PointIndex + 2) % PointCount];
			const double Det = (B.X - A.X) * (C.Y - B.Y) - (B.Y - A.Y) * (C.X - B.X);
			const double DetSign = FMath::Sign(Det);
			if (DetSign != 0.0)
			{
				if (Sign == 0.0)
				{
					Sign = DetSign;
				}
				else if (Sign != DetSign)
				{
					return false;
				}
			}
		}
		return true;
	}

	/** Builds the volume seen through the convex screen polygon Points: one plane per edge plus near and far planes. */
	FConvexVolume BuildConvexVolumeForPoints(const TArray<FVector2D>& Points, FEditorViewportClient& ViewportClient)
	{
		FConvexVolume ConvexVolume;
		if (Points.Num() < 3 || ViewportClient.Viewport == nullptr)
		{
			return ConvexVolume;
		}

		FSceneViewFamilyContext ViewFamily(FSceneViewFamily::ConstructionValues(
			ViewportClient.Viewport,
			ViewportClient.GetScene(),
			ViewportClient.EngineShowFlags).SetRealtimeUpdate(ViewportClient.IsRealtime()));
		const FSceneView* View = ViewportClient.CalcSceneView(&ViewFamily);
		const FMatrix InvViewProjectionMatrix = View->ViewMatrices.GetClipToWorld();
		const FIntRect ViewRect(FIntPoint(0, 0), ViewportClient.Viewport->GetSizeXY());

		const int32 NumPoints = Points.Num();
		TArray<FVector> Origins;
		Origins.SetNumUninitialized(NumPoints + 2);
		TArray<FVector> Normals;
		Normals.SetNumUninitialized(NumPoints + 2);
		TArray<FVector> Directions;
		Directions.SetNumUninitialized(NumPoints);
		FVector MeanCenter = FVector::ZeroVector;

		for (int32 Index = 0; Index < NumPoints; ++Index)
		{
			FSceneView::DeprojectScreenToWorld(Points[Index], ViewRect, InvViewProjectionMatrix, Origins[Index], Directions[Index]);
			MeanCenter += Origins[Index];
		}
		MeanCenter /= NumPoints;

		const FVector ViewDirection = View->GetViewDirection();

		// Far and near planes
		Normals.Last(1) = ViewDirection;
		Normals.Last() = -ViewDirection;
		Origins.Last(1) = Origins[0] + ViewDirection * 99999999.0;

		for (int32 Index = 0; Index < NumPoints; ++Index)
		{
			Normals[Index] = ((Origins[(Index + 1) % NumPoints] - Origins[Index]).GetSafeNormal() ^ Directions[Index]).GetSafeNormal();
		}

		// Edge planes must face away from the polygon, whatever its winding
		if (FVector::DotProduct(Normals[0], MeanCenter - Origins[0]) > 0.0)
		{
			for (int32 Index = 0; Index < NumPoints; ++Index)
			{
				Normals[Index] = -Normals[Index];
			}
		}

		// Orthographic views also select splats behind the view origin, so their near plane is placed far behind it
		Origins.Last() = View->IsPerspectiveProjection() ? Origins[0] : -Origins.Last(1);

		for (int32 Index = 0; Index < Origins.Num(); ++Index)
		{
			ConvexVolume.Planes.Emplace(Origins[Index], Normals[Index]);
		}
		ConvexVolume.Init();

		return ConvexVolume;
	}
}

FConvexVolume FGaussianSplatEditorSelectionHelper::BuildConvexVolumeFromCoordinates(const FVector2D& Start, const FVector2D& End, FEditorViewportClient& ViewportClient)
{
	const FVector2D Min(FMath::Min(Start.X, End.X), FMath::Min(Start.Y, End.Y));
	const FVector2D Max(FMath::Max(Start.X, End.X), FMath::Max(Start.Y, End.Y));

	return GaussianSplatEditorSelectionHelperPrivate::BuildConvexVolumeForPoints(
		{ FVector2D(Min.X, Min.Y), FVector2D(Min.X, Max.Y), FVector2D(Max.X, Max.Y), FVector2D(Max.X, Min.Y) },
		ViewportClient);
}

TArray<FConvexVolume> FGaussianSplatEditorSelectionHelper::BuildConvexVolumesFromPoints(TArray<FVector2D> Points, FEditorViewportClient& ViewportClient)
{
	using namespace GaussianSplatEditorSelectionHelperPrivate;

	TArray<FConvexVolume> ConvexVolumes;
	if (Points.Num() < 3)
	{
		return ConvexVolumes;
	}

	if (IsPolygonConvex(Points))
	{
		ConvexVolumes.Add(BuildConvexVolumeForPoints(Points, ViewportClient));
	}
	else if (!IsPolygonSelfIntersecting(Points, true))
	{
		// Splitting into convex pieces needs counter-clockwise winding
		if (!FGeomTools2D::IsPolygonWindingCCW(Points))
		{
			Algo::Reverse(Points);
		}

		TArray<FVector2D> Triangles;
		FGeomTools2D::TriangulatePoly(Triangles, Points, false);

		TArray<TArray<FVector2D>> ConvexShapes;
		FGeomTools2D::GenerateConvexPolygonsFromTriangles(ConvexShapes, Triangles);

		for (const TArray<FVector2D>& ConvexShape : ConvexShapes)
		{
			ConvexVolumes.Add(BuildConvexVolumeForPoints(ConvexShape, ViewportClient));
		}
	}

	return ConvexVolumes;
}

bool FGaussianSplatEditorSelectionHelper::IsPolygonSelfIntersecting(const TArray<FVector2D>& Points, bool bAllowLooping)
{
	const int32 NumPoints = Points.Num();
	const int32 NumEdges = bAllowLooping ? NumPoints : NumPoints - 1;

	// O(n^2), which is acceptable for hand-drawn shapes
	for (int32 EdgeA = 0; EdgeA < NumEdges; ++EdgeA)
	{
		const int32 EdgeAEnd = (EdgeA + 1) % NumPoints;
		const FVector2D StartA = Points[EdgeA];
		const FVector2D VectorA = Points[EdgeAEnd] - StartA;

		for (int32 EdgeB = 0; EdgeB < NumEdges; ++EdgeB)
		{
			const int32 EdgeBEnd = (EdgeB + 1) % NumPoints;
			if (EdgeBEnd == EdgeA || EdgeB == EdgeA || EdgeB == EdgeAEnd)
			{
				continue;
			}

			const FVector2D StartB = Points[EdgeB];
			const FVector2D VectorB = Points[EdgeBEnd] - StartB;
			const double Denominator = -VectorB.X * VectorA.Y + VectorA.X * VectorB.Y;

			const double S = (-VectorA.Y * (StartA.X - StartB.X) + VectorA.X * (StartA.Y - StartB.Y)) / Denominator;
			if (S >= 0.0 && S <= 1.0)
			{
				const double T = (VectorB.X * (StartA.Y - StartB.Y) - VectorB.Y * (StartA.X - StartB.X)) / Denominator;
				if (T >= 0.0 && T <= 1.0)
				{
					return true;
				}
			}
		}
	}

	return false;
}
