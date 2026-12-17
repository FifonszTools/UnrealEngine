// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#if WITH_DEV_AUTOMATION_TESTS

#include "Conformers/SnapConformerRigid.h"
#include "Math/Quat.h"
#include "Misc/AutomationTest.h"

// The snap conformer's rigid card motion (FSnapRigidBinding) on a synthetic lid: a curved grid stands for the face around an
// eye, and lash cards are strips whose root edge coincides with grid vertices on the lid margin (as the Fort lash cards' roots
// coincide with the face archetype). Only the shared helper is used, so this file builds wherever the helper does.

namespace UE::CharacterMeshConformer::Private::SnapRigidTests
{
	constexpr float PositionTolerance = 1.0e-3f;
	constexpr float ShearTolerance = 1.0e-4f;

	/** Grid columns and rows of the synthetic lid, and its spacing (cm). */
	constexpr int32 GridColumns = 21;
	constexpr int32 GridRows = 11;
	constexpr float GridSpacing = 0.2f;

	/** The grid row of the lid margin, where the card roots sit. */
	constexpr int32 MarginRow = 5;

	struct FMesh
	{
		TArray<FVector3f> Positions;
		TArray<FIntVector3> Triangles;
	};

	struct FLashScene
	{
		FMesh Face;
		FMesh Lashes;
		/** Per lash vertex: the coincident face vertex, or INDEX_NONE. */
		TArray<int32> ReferenceIndexByVertex;
		/** Per card: its vertices (the first ones are its roots when it has any) and its tip. */
		TArray<TArray<int32>> Cards;
		TArray<int32> Tips;
	};

	/** X across the eye, Y forward (out of the face), Z up; the grid bulges forward like a lid. */
	static FVector3f GridPosition(int32 InColumn, int32 InRow)
	{
		const float X = (InColumn - GridColumns / 2) * GridSpacing;
		const float Z = (InRow - MarginRow) * GridSpacing;
		const float Y = 0.4f * FMath::Cos(X * 0.6f) * FMath::Cos(Z * 0.8f);
		return FVector3f(X, Y, Z);
	}

	static int32 GridIndex(int32 InColumn, int32 InRow)
	{
		return InRow * GridColumns + InColumn;
	}

	static FMesh MakeFace()
	{
		FMesh Face;
		for (int32 Row = 0; Row < GridRows; ++Row)
		{
			for (int32 Column = 0; Column < GridColumns; ++Column)
			{
				Face.Positions.Add(GridPosition(Column, Row));
			}
		}

		for (int32 Row = 0; Row + 1 < GridRows; ++Row)
		{
			for (int32 Column = 0; Column + 1 < GridColumns; ++Column)
			{
				const int32 A = GridIndex(Column, Row);
				const int32 B = GridIndex(Column + 1, Row);
				const int32 C = GridIndex(Column + 1, Row + 1);
				const int32 D = GridIndex(Column, Row + 1);
				Face.Triangles.Add(FIntVector3(A, B, C));
				Face.Triangles.Add(FIntVector3(A, C, D));
			}
		}
		return Face;
	}

	/** Offsets of a card's rows from its root edge: out of the lid and curling up, as a lash does. */
	static const FVector3f CardRowOffsets[] = { FVector3f(0.0f, 0.25f, 0.05f), FVector3f(0.0f, 0.5f, 0.2f), FVector3f(0.0f, 0.65f, 0.45f) };

	/** A strip card whose root edge is the margin between columns InColumn and InColumn + 1, optionally lifted off the face. */
	static void AddCard(FLashScene& InOutScene, int32 InColumn, const FVector3f& InRootOffset, bool bInSplitAtSecondRow)
	{
		FMesh& Lashes = InOutScene.Lashes;
		TArray<int32>& Card = InOutScene.Cards.AddDefaulted_GetRef();

		TArray<int32> Previous = { Lashes.Positions.Num(), Lashes.Positions.Num() + 1 };
		Lashes.Positions.Add(GridPosition(InColumn, MarginRow) + InRootOffset);
		Lashes.Positions.Add(GridPosition(InColumn + 1, MarginRow) + InRootOffset);
		Card.Append(Previous);

		for (int32 Row = 0; Row < UE_ARRAY_COUNT(CardRowOffsets); ++Row)
		{
			const TArray<int32> Current = { Lashes.Positions.Num(), Lashes.Positions.Num() + 1 };
			Lashes.Positions.Add(Lashes.Positions[Previous[0]] + CardRowOffsets[Row] - (Row > 0 ? CardRowOffsets[Row - 1] : FVector3f::ZeroVector));
			Lashes.Positions.Add(Lashes.Positions[Previous[1]] + CardRowOffsets[Row] - (Row > 0 ? CardRowOffsets[Row - 1] : FVector3f::ZeroVector));
			Card.Append(Current);

			Lashes.Triangles.Add(FIntVector3(Previous[0], Previous[1], Current[1]));
			Lashes.Triangles.Add(FIntVector3(Previous[0], Current[1], Current[0]));

			// Render data splits vertices at seams: the next quad starts from copies at the same positions
			if (bInSplitAtSecondRow && Row == 1)
			{
				const TArray<int32> Copies = { Lashes.Positions.Num(), Lashes.Positions.Num() + 1 };
				const FVector3f Seam0 = Lashes.Positions[Current[0]];
				const FVector3f Seam1 = Lashes.Positions[Current[1]];
				Lashes.Positions.Add(Seam0);
				Lashes.Positions.Add(Seam1);
				Card.Append(Copies);
				Previous = Copies;
			}
			else
			{
				Previous = Current;
			}
		}

		InOutScene.Tips.Add(Previous[0]);
	}

	/** Brute-force coincident search, the snap conformer's mapping. */
	static TArray<int32> MapCoincident(TConstArrayView<FVector3f> InConformer, TConstArrayView<FVector3f> InReference)
	{
		TArray<int32> Result;
		Result.Init(INDEX_NONE, InConformer.Num());
		for (int32 VertexIndex = 0; VertexIndex < InConformer.Num(); ++VertexIndex)
		{
			for (int32 ReferenceIndex = 0; ReferenceIndex < InReference.Num(); ++ReferenceIndex)
			{
				if (FVector3f::DistSquared(InConformer[VertexIndex], InReference[ReferenceIndex]) < FMath::Square(UE_KINDA_SMALL_NUMBER))
				{
					Result[VertexIndex] = ReferenceIndex;
					break;
				}
			}
		}
		return Result;
	}

	/** Six rooted cards along the margin (one split as render data splits it) and one card floating off the face. */
	static FLashScene MakeScene()
	{
		FLashScene Scene;
		Scene.Face = MakeFace();
		for (int32 Column = 4; Column <= 14; Column += 2)
		{
			AddCard(Scene, Column, FVector3f::ZeroVector, Column == 8);
		}
		AddCard(Scene, 16, FVector3f(0.0f, 0.05f, 0.02f), false);
		Scene.ReferenceIndexByVertex = MapCoincident(Scene.Lashes.Positions, Scene.Face.Positions);
		return Scene;
	}

	static TArray<FVector3f> Transform(TConstArrayView<FVector3f> InPositions, const FQuat4f& InRotation, const FVector3f& InPivot, const FVector3f& InTranslation)
	{
		TArray<FVector3f> Result;
		Result.Reserve(InPositions.Num());
		for (const FVector3f& Position : InPositions)
		{
			Result.Add(InRotation.RotateVector(Position - InPivot) + InPivot + InTranslation);
		}
		return Result;
	}

	/** The lid sculpt: the face above InPivotZ turns about the X axis through it, rigidly, below it the face stays. */
	static TArray<FVector3f> RotateLid(TConstArrayView<FVector3f> InFace, float InDegrees, float InPivotZ)
	{
		const FQuat4f Rotation(FVector3f::XAxisVector, FMath::DegreesToRadians(InDegrees));
		const FVector3f Pivot(0.0f, 0.0f, InPivotZ);
		TArray<FVector3f> Result(InFace);
		for (FVector3f& Position : Result)
		{
			if (Position.Z >= InPivotZ - UE_KINDA_SMALL_NUMBER)
			{
				Position = Rotation.RotateVector(Position - Pivot) + Pivot;
			}
		}
		return Result;
	}

	/** A non-rigid edit: the lid bends (rotation growing across the eye) and stretches upward. */
	static TArray<FVector3f> BendLid(TConstArrayView<FVector3f> InFace)
	{
		TArray<FVector3f> Result(InFace);
		for (FVector3f& Position : Result)
		{
			const float Degrees = 12.0f * Position.X;
			const FQuat4f Rotation(FVector3f::XAxisVector, FMath::DegreesToRadians(Degrees));
			Position = Rotation.RotateVector(Position) + FVector3f(0.0f, 0.0f, 0.15f * Position.Z * Position.Z);
		}
		return Result;
	}

	/** Largest change of the distance between two vertices of one card, over the card's vertices not snapped. */
	static float MaxShear(const FLashScene& InScene, TConstArrayView<FVector3f> InRest, TConstArrayView<FVector3f> InDeformed)
	{
		float Result = 0.0f;
		for (const TArray<int32>& Card : InScene.Cards)
		{
			for (const int32 A : Card)
			{
				for (const int32 B : Card)
				{
					if (InScene.ReferenceIndexByVertex[A] == INDEX_NONE && InScene.ReferenceIndexByVertex[B] == INDEX_NONE)
					{
						Result = FMath::Max(Result, FMath::Abs(FVector3f::Distance(InDeformed[A], InDeformed[B]) - FVector3f::Distance(InRest[A], InRest[B])));
					}
				}
			}
		}
		return Result;
	}

	static float MaxDistance(TConstArrayView<FVector3f> InA, TConstArrayView<FVector3f> InB)
	{
		float Result = InA.Num() == InB.Num() ? 0.0f : TNumericLimits<float>::Max();
		for (int32 Index = 0; Index < FMath::Min(InA.Num(), InB.Num()); ++Index)
		{
			const float Distance = FVector3f::Distance(InA[Index], InB[Index]);
			if (!FMath::IsFinite(Distance))
			{
				return TNumericLimits<float>::Max();
			}
			Result = FMath::Max(Result, Distance);
		}
		return Result;
	}

	/** Largest distance of a snapped vertex from its driver vertex. */
	static float MaxRootError(const FLashScene& InScene, TConstArrayView<FVector3f> InDriver, TConstArrayView<FVector3f> InDeformed)
	{
		float Result = 0.0f;
		for (int32 VertexIndex = 0; VertexIndex < InDeformed.Num(); ++VertexIndex)
		{
			if (const int32 ReferenceIndex = InScene.ReferenceIndexByVertex[VertexIndex]; ReferenceIndex != INDEX_NONE)
			{
				Result = FMath::Max(Result, FVector3f::Distance(InDeformed[VertexIndex], InDriver[ReferenceIndex]));
			}
		}
		return Result;
	}

	/** Tip error against the expected positions and the largest angle between the expected and actual root-to-tip directions. */
	static void MeasureTips(const FLashScene& InScene, TConstArrayView<FVector3f> InExpected, TConstArrayView<FVector3f> InDeformed, float& OutTipError, float& OutAngleDegrees)
	{
		OutTipError = 0.0f;
		OutAngleDegrees = 0.0f;
		for (int32 CardIndex = 0; CardIndex < InScene.Cards.Num(); ++CardIndex)
		{
			const int32 Root = InScene.Cards[CardIndex][0];
			const int32 Tip = InScene.Tips[CardIndex];
			OutTipError = FMath::Max(OutTipError, FVector3f::Distance(InExpected[Tip], InDeformed[Tip]));
			const FVector3f Expected = (InExpected[Tip] - InExpected[Root]).GetSafeNormal();
			const FVector3f Actual = (InDeformed[Tip] - InDeformed[Root]).GetSafeNormal();
			OutAngleDegrees = FMath::Max(OutAngleDegrees, FMath::RadiansToDegrees(FMath::Acos(FMath::Clamp(Expected | Actual, -1.0f, 1.0f))));
		}
	}

	/** Lash columns of the synthetic strip and the margin column of the first. */
	constexpr int32 StripColumns = 15;
	constexpr int32 StripFirstColumn = 3;

	/**
	 * A lash strip as the Fort lashes are built: one connected ribbon along the lid margin, each column a lash whose root vertex
	 * coincides with a margin vertex of the face. Each column is a "card" of the scene, its root first and its tip last.
	 */
	static FLashScene MakeStripScene()
	{
		FLashScene Scene;
		Scene.Face = MakeFace();
		constexpr int32 RowsPerColumn = UE_ARRAY_COUNT(CardRowOffsets) + 1;
		for (int32 Column = 0; Column < StripColumns; ++Column)
		{
			TArray<int32>& Card = Scene.Cards.AddDefaulted_GetRef();
			const FVector3f Root = GridPosition(StripFirstColumn + Column, MarginRow);
			for (int32 Row = 0; Row < RowsPerColumn; ++Row)
			{
				Card.Add(Scene.Lashes.Positions.Add(Row == 0 ? Root : Root + CardRowOffsets[Row - 1]));
			}
			Scene.Tips.Add(Card.Last());

			if (Column > 0)
			{
				const int32 Left = (Column - 1) * RowsPerColumn;
				const int32 Right = Column * RowsPerColumn;
				for (int32 Row = 0; Row + 1 < RowsPerColumn; ++Row)
				{
					Scene.Lashes.Triangles.Add(FIntVector3(Left + Row, Right + Row, Right + Row + 1));
					Scene.Lashes.Triangles.Add(FIntVector3(Left + Row, Right + Row + 1, Left + Row + 1));
				}
			}
		}
		Scene.ReferenceIndexByVertex = MapCoincident(Scene.Lashes.Positions, Scene.Face.Positions);
		return Scene;
	}

	/** The frame whose rest origin is a vertex's bind-time position (the frame of a strip root), INDEX_NONE if none. */
	static int32 FindFrameAt(const FSnapRigidBinding& InBinding, const FVector3f& InPosition)
	{
		for (int32 FrameIndex = 0; FrameIndex < InBinding.GetNumFrames(); ++FrameIndex)
		{
			UE::Geometry::FFrame3f Frame;
			if (InBinding.GetRestFrame(FrameIndex, Frame) && FVector3f::Distance(Frame.Origin, InPosition) <= 1.0e-4f)
			{
				return FrameIndex;
			}
		}
		return INDEX_NONE;
	}

	static bool BindRigid(const FLashScene& InScene, FSnapRigidBinding& OutBinding)
	{
		const FSnapRigidBinding::FBindParams Params
		{
			.ConformerPositions = InScene.Lashes.Positions,
			.ConformerTriangles = InScene.Lashes.Triangles,
			.ReferencePositions = InScene.Face.Positions,
			.ReferenceTriangles = InScene.Face.Triangles,
			.ReferenceIndexByVertex = InScene.ReferenceIndexByVertex,
		};
		return OutBinding.Bind(Params);
	}

	/** The original rule, bound without triangles. */
	static bool BindLegacy(const FLashScene& InScene, FSnapRigidBinding& OutBinding)
	{
		const FSnapRigidBinding::FBindParams Params
		{
			.ConformerPositions = InScene.Lashes.Positions,
			.ReferencePositions = InScene.Face.Positions,
			.ReferenceIndexByVertex = InScene.ReferenceIndexByVertex,
		};
		return OutBinding.Bind(Params);
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSnapConformerRigidIslandsTest, "CharacterCreationTools.CharacterMeshConformer.SnapConformer.Rigid.Islands",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FSnapConformerRigidIslandsTest::RunTest(const FString& Parameters)
{
	using namespace UE::CharacterMeshConformer::Private;
	using namespace UE::CharacterMeshConformer::Private::SnapRigidTests;

	const FLashScene Scene = MakeScene();
	FSnapRigidBinding Binding;
	if (!TestTrue(TEXT("the synthetic lashes bind"), BindRigid(Scene, Binding)))
	{
		return false;
	}

	TestEqual(TEXT("one island per card, a card split at a seam included"), Binding.GetNumIslands(), Scene.Cards.Num());
	TestEqual(TEXT("every card has a root frame"), Binding.GetNumRigidIslands(), Scene.Cards.Num());
	TestEqual(TEXT("cards are not strips"), Binding.GetNumStripIslands(), 0);
	TestEqual(TEXT("one frame per card"), Binding.GetNumFrames(), Scene.Cards.Num());
	for (int32 CardIndex = 0; CardIndex < Scene.Cards.Num(); ++CardIndex)
	{
		const int32 Island = Binding.GetIslandOfVertex(Scene.Cards[CardIndex][0]);
		bool bOneIsland = true;
		for (const int32 Vertex : Scene.Cards[CardIndex])
		{
			bOneIsland &= Binding.GetIslandOfVertex(Vertex) == Island;
		}
		TestTrue(FString::Printf(TEXT("card %d is one island"), CardIndex), bOneIsland);
	}

	TArray<FVector3f> Result;
	TestTrue(TEXT("the driver must cover the root triangles"), Binding.GetMaxReferenceIndex() < Scene.Face.Positions.Num());
	TestFalse(TEXT("a driver too small is refused"), Binding.Evaluate(TConstArrayView<FVector3f>(Scene.Face.Positions).Left(Binding.GetMaxReferenceIndex()), Result));

	FSnapRigidBinding Empty;
	TArray<int32> NoneMapped;
	NoneMapped.Init(INDEX_NONE, Scene.Lashes.Positions.Num());
	const FSnapRigidBinding::FBindParams EmptyParams
	{
		.ConformerPositions = Scene.Lashes.Positions,
		.ConformerTriangles = Scene.Lashes.Triangles,
		.ReferencePositions = Scene.Face.Positions,
		.ReferenceTriangles = Scene.Face.Triangles,
		.ReferenceIndexByVertex = NoneMapped,
	};
	TestFalse(TEXT("nothing mapped: no binding"), Empty.Bind(EmptyParams));
	TestFalse(TEXT("an unbound binding does not evaluate"), Empty.Evaluate(Scene.Face.Positions, Result));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSnapConformerRigidNoOpTest, "CharacterCreationTools.CharacterMeshConformer.SnapConformer.Rigid.UnsculptedNoOp",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FSnapConformerRigidNoOpTest::RunTest(const FString& Parameters)
{
	using namespace UE::CharacterMeshConformer::Private;
	using namespace UE::CharacterMeshConformer::Private::SnapRigidTests;

	const FLashScene Scene = MakeScene();
	FSnapRigidBinding Binding;
	if (!TestTrue(TEXT("binds"), BindRigid(Scene, Binding)))
	{
		return false;
	}

	TArray<FVector3f> Result;
	if (!TestTrue(TEXT("evaluates the unsculpted face"), Binding.Evaluate(Scene.Face.Positions, Result)))
	{
		return false;
	}
	const float NoOpError = MaxDistance(Result, Scene.Lashes.Positions);
	TestTrue(FString::Printf(TEXT("an unsculpted face leaves the lashes in place (max error %g cm)"), NoOpError), NoOpError <= 1.0e-5f);

	const FVector3f Translation(1.5f, -2.0f, 3.0f);
	TestTrue(TEXT("evaluates the translated face"), Binding.Evaluate(Transform(Scene.Face.Positions, FQuat4f::Identity, FVector3f::ZeroVector, Translation), Result));
	const float TranslationError = MaxDistance(Result, Transform(Scene.Lashes.Positions, FQuat4f::Identity, FVector3f::ZeroVector, Translation));
	TestTrue(FString::Printf(TEXT("a translated face translates the lashes (max error %g cm)"), TranslationError), TranslationError <= PositionTolerance);

	// The whole head turned: every card, the floating one included, turns with it
	const FQuat4f Rotation(FVector3f(0.3f, 1.0f, 0.2f).GetSafeNormal(), FMath::DegreesToRadians(35.0f));
	const FVector3f Pivot(0.5f, -1.0f, 2.0f);
	TestTrue(TEXT("evaluates the turned face"), Binding.Evaluate(Transform(Scene.Face.Positions, Rotation, Pivot, Translation), Result));
	const float RotationError = MaxDistance(Result, Transform(Scene.Lashes.Positions, Rotation, Pivot, Translation));
	TestTrue(FString::Printf(TEXT("a rigidly turned face turns the lashes with it (max error %g cm)"), RotationError), RotationError <= PositionTolerance);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSnapConformerRigidLidRotationTest, "CharacterCreationTools.CharacterMeshConformer.SnapConformer.Rigid.LidRotation",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FSnapConformerRigidLidRotationTest::RunTest(const FString& Parameters)
{
	using namespace UE::CharacterMeshConformer::Private;
	using namespace UE::CharacterMeshConformer::Private::SnapRigidTests;

	const FLashScene Scene = MakeScene();
	FSnapRigidBinding Rigid;
	FSnapRigidBinding Legacy;
	if (!TestTrue(TEXT("binds"), BindRigid(Scene, Rigid) && BindLegacy(Scene, Legacy)))
	{
		return false;
	}

	// The lid above Z = -0.6 turns by 25 degrees about the X axis: the roots move with it, and the cards should turn with it too
	constexpr float Degrees = 25.0f;
	constexpr float PivotZ = -0.6f;
	const TArray<FVector3f> Driver = RotateLid(Scene.Face.Positions, Degrees, PivotZ);
	const TArray<FVector3f> Expected = Transform(Scene.Lashes.Positions, FQuat4f(FVector3f::XAxisVector, FMath::DegreesToRadians(Degrees)), FVector3f(0.0f, 0.0f, PivotZ), FVector3f::ZeroVector);

	TArray<FVector3f> RigidResult;
	TArray<FVector3f> LegacyResult;
	if (!TestTrue(TEXT("rigid evaluates"), Rigid.Evaluate(Driver, RigidResult)) || !TestTrue(TEXT("legacy evaluates"), Legacy.Evaluate(Driver, LegacyResult)))
	{
		return false;
	}

	float RigidTipError = 0.0f;
	float RigidAngle = 0.0f;
	float LegacyTipError = 0.0f;
	float LegacyAngle = 0.0f;
	MeasureTips(Scene, Expected, RigidResult, RigidTipError, RigidAngle);
	MeasureTips(Scene, Expected, LegacyResult, LegacyTipError, LegacyAngle);
	const float RigidRootError = MaxRootError(Scene, Driver, RigidResult);
	const float RigidShear = MaxShear(Scene, Scene.Lashes.Positions, RigidResult);
	const float LegacyShear = MaxShear(Scene, Scene.Lashes.Positions, LegacyResult);

	AddInfo(FString::Printf(TEXT("SnapRigid lid rotation %.0f deg: old rule tip error %.4f cm, direction %.2f deg, shear %.5f cm; rigid cards tip error %.5f cm, direction %.3f deg, shear %.6f cm, roots %.6f cm"),
		Degrees, LegacyTipError, LegacyAngle, LegacyShear, RigidTipError, RigidAngle, RigidShear, RigidRootError));

	TestTrue(FString::Printf(TEXT("roots snap exactly (max %g cm)"), RigidRootError), RigidRootError <= 1.0e-6f);
	TestTrue(FString::Printf(TEXT("the card tips turn with the lid (max error %g cm)"), RigidTipError), RigidTipError <= PositionTolerance);
	TestTrue(FString::Printf(TEXT("the cards point where the lid turned them (max %g deg)"), RigidAngle), RigidAngle <= 0.1f);
	TestTrue(FString::Printf(TEXT("the cards stay rigid (max shear %g cm)"), RigidShear), RigidShear <= ShearTolerance);
	TestTrue(FString::Printf(TEXT("the old rule leaves the tips behind (%g deg): the case is meaningful"), LegacyAngle), LegacyAngle >= 0.5f * Degrees);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSnapConformerRigidTipFrameTest, "CharacterCreationTools.CharacterMeshConformer.SnapConformer.Rigid.TipFollowsRootFrame",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FSnapConformerRigidTipFrameTest::RunTest(const FString& Parameters)
{
	using namespace UE::CharacterMeshConformer::Private;
	using namespace UE::CharacterMeshConformer::Private::SnapRigidTests;

	const FLashScene Scene = MakeScene();
	FSnapRigidBinding Binding;
	if (!TestTrue(TEXT("binds"), BindRigid(Scene, Binding)))
	{
		return false;
	}

	// A non-rigid edit: the lid bends across the eye and stretches. Each card must keep its shape and turn exactly as its root frame.
	const TArray<FVector3f> Driver = BendLid(Scene.Face.Positions);
	TArray<FVector3f> Result;
	if (!TestTrue(TEXT("evaluates the bent lid"), Binding.Evaluate(Driver, Result)))
	{
		return false;
	}

	float MaxFrameAngle = 0.0f;
	float MaxFrameTurn = 0.0f;
	for (int32 CardIndex = 0; CardIndex < Scene.Cards.Num(); ++CardIndex)
	{
		const int32 Frame = Binding.GetFrameOfIsland(Binding.GetIslandOfVertex(Scene.Cards[CardIndex][0]));
		UE::Geometry::FFrame3f Rest;
		UE::Geometry::FFrame3f Driven;
		if (!TestTrue(FString::Printf(TEXT("card %d has its frames"), CardIndex), Binding.GetRestFrame(Frame, Rest) && Binding.ComputeDrivenFrame(Frame, Driver, Driven)))
		{
			continue;
		}

		// The direction from the card's last unsnapped row to its tip, rotated by the root frame, is the direction after the edit
		const TArray<int32>& Card = Scene.Cards[CardIndex];
		const int32 Tip = Scene.Tips[CardIndex];
		const int32 BeforeTip = Card[Card.Num() - 4];
		const FVector3f RestDirection = Scene.Lashes.Positions[Tip] - Scene.Lashes.Positions[BeforeTip];
		const FVector3f ExpectedDirection = Driven.FromFrameVector(Rest.ToFrameVector(RestDirection)).GetSafeNormal();
		const FVector3f ActualDirection = (Result[Tip] - Result[BeforeTip]).GetSafeNormal();
		MaxFrameAngle = FMath::Max(MaxFrameAngle, FMath::RadiansToDegrees(FMath::Acos(FMath::Clamp(ExpectedDirection | ActualDirection, -1.0f, 1.0f))));
		MaxFrameTurn = FMath::Max(MaxFrameTurn, FMath::RadiansToDegrees(FMath::Acos(FMath::Clamp(Rest.Z() | Driven.Z(), -1.0f, 1.0f))));
	}

	const float Shear = MaxShear(Scene, Scene.Lashes.Positions, Result);
	const float RootError = MaxRootError(Scene, Driver, Result);
	AddInfo(FString::Printf(TEXT("SnapRigid bent lid: root normals turn up to %.2f deg; tip direction off the root frame by %.4f deg; shear %.6f cm; roots %.6f cm"),
		MaxFrameTurn, MaxFrameAngle, Shear, RootError));
	TestTrue(FString::Printf(TEXT("the bend turns the root frames (%g deg): the case is meaningful"), MaxFrameTurn), MaxFrameTurn >= 5.0f);
	TestTrue(FString::Printf(TEXT("each tip direction is its root frame's rotation of the bind-time direction (max %g deg)"), MaxFrameAngle), MaxFrameAngle <= 0.05f);
	TestTrue(FString::Printf(TEXT("no card shears under a non-rigid edit (max %g cm)"), Shear), Shear <= ShearTolerance);
	TestTrue(FString::Printf(TEXT("roots snap exactly (max %g cm)"), RootError), RootError <= 1.0e-6f);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSnapConformerRigidLegacyTest, "CharacterCreationTools.CharacterMeshConformer.SnapConformer.Rigid.LegacyRule",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FSnapConformerRigidLegacyTest::RunTest(const FString& Parameters)
{
	using namespace UE::CharacterMeshConformer::Private;
	using namespace UE::CharacterMeshConformer::Private::SnapRigidTests;

	// Bound without triangles the helper is the snap conformer's original rule: each unmapped vertex takes the translation of
	// its nearest mapped vertex. Checked against that rule written out.
	const FLashScene Scene = MakeScene();
	FSnapRigidBinding Legacy;
	if (!TestTrue(TEXT("binds"), BindLegacy(Scene, Legacy)))
	{
		return false;
	}

	const TArray<FVector3f> Driver = BendLid(Scene.Face.Positions);
	TArray<FVector3f> Result;
	if (!TestTrue(TEXT("evaluates"), Legacy.Evaluate(Driver, Result)))
	{
		return false;
	}

	TArray<FVector3f> Expected(Scene.Lashes.Positions);
	for (int32 VertexIndex = 0; VertexIndex < Expected.Num(); ++VertexIndex)
	{
		if (Scene.ReferenceIndexByVertex[VertexIndex] != INDEX_NONE)
		{
			Expected[VertexIndex] = Driver[Scene.ReferenceIndexByVertex[VertexIndex]];
			continue;
		}

		int32 Nearest = INDEX_NONE;
		float NearestDistance = TNumericLimits<float>::Max();
		for (int32 Mapped = 0; Mapped < Expected.Num(); ++Mapped)
		{
			const float Distance = FVector3f::DistSquared(Scene.Lashes.Positions[VertexIndex], Scene.Lashes.Positions[Mapped]);
			if (Scene.ReferenceIndexByVertex[Mapped] != INDEX_NONE && Distance < NearestDistance)
			{
				Nearest = Mapped;
				NearestDistance = Distance;
			}
		}
		Expected[VertexIndex] += Driver[Scene.ReferenceIndexByVertex[Nearest]] - Scene.Lashes.Positions[Nearest];
	}

	const float Error = MaxDistance(Result, Expected);
	TestTrue(FString::Printf(TEXT("without triangles the original rule is kept (max error %g cm)"), Error), Error <= 1.0e-5f);
	TestEqual(TEXT("without triangles no island rotates"), Legacy.GetNumRigidIslands(), 0);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSnapConformerRigidStripTest, "CharacterCreationTools.CharacterMeshConformer.SnapConformer.Rigid.Strip",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FSnapConformerRigidStripTest::RunTest(const FString& Parameters)
{
	using namespace UE::CharacterMeshConformer::Private;
	using namespace UE::CharacterMeshConformer::Private::SnapRigidTests;

	// A connected lash strip with a root per column: one island, but each lash must turn with its own root, not the strip's
	const FLashScene Scene = MakeStripScene();
	FSnapRigidBinding Binding;
	FSnapRigidBinding Legacy;
	if (!TestTrue(TEXT("binds"), BindRigid(Scene, Binding) && BindLegacy(Scene, Legacy)))
	{
		return false;
	}

	TestEqual(TEXT("the strip is one island"), Binding.GetNumIslands(), 1);
	TestEqual(TEXT("the island is bound as a strip"), Binding.GetNumStripIslands(), 1);
	TestEqual(TEXT("one frame per root"), Binding.GetNumFrames(), StripColumns);
	TestEqual(TEXT("a strip has no single frame"), Binding.GetFrameOfIsland(0), static_cast<int32>(INDEX_NONE));

	TArray<FVector3f> Result;
	if (!TestTrue(TEXT("evaluates the unsculpted face"), Binding.Evaluate(Scene.Face.Positions, Result)))
	{
		return false;
	}
	const float NoOpError = MaxDistance(Result, Scene.Lashes.Positions);
	TestTrue(FString::Printf(TEXT("an unsculpted face leaves the strip in place (max error %g cm)"), NoOpError), NoOpError <= 1.0e-5f);

	const FQuat4f HeadRotation(FVector3f(0.3f, 1.0f, 0.2f).GetSafeNormal(), FMath::DegreesToRadians(35.0f));
	const FVector3f Pivot(0.5f, -1.0f, 2.0f);
	const FVector3f Translation(1.5f, -2.0f, 3.0f);
	TestTrue(TEXT("evaluates the turned face"), Binding.Evaluate(Transform(Scene.Face.Positions, HeadRotation, Pivot, Translation), Result));
	const float HeadError = MaxDistance(Result, Transform(Scene.Lashes.Positions, HeadRotation, Pivot, Translation));
	TestTrue(FString::Printf(TEXT("a rigidly turned face turns the strip with it (max error %g cm)"), HeadError), HeadError <= PositionTolerance);

	// The lid turns rigidly: every root frame turns alike, so the strip turns with the lid exactly
	constexpr float Degrees = 25.0f;
	constexpr float PivotZ = -0.6f;
	const TArray<FVector3f> LidDriver = RotateLid(Scene.Face.Positions, Degrees, PivotZ);
	const TArray<FVector3f> LidExpected = Transform(Scene.Lashes.Positions, FQuat4f(FVector3f::XAxisVector, FMath::DegreesToRadians(Degrees)), FVector3f(0.0f, 0.0f, PivotZ), FVector3f::ZeroVector);
	TArray<FVector3f> LegacyResult;
	if (!TestTrue(TEXT("evaluates the turned lid"), Binding.Evaluate(LidDriver, Result) && Legacy.Evaluate(LidDriver, LegacyResult)))
	{
		return false;
	}
	float LidTipError = 0.0f;
	float LidAngle = 0.0f;
	float LegacyTipError = 0.0f;
	float LegacyAngle = 0.0f;
	MeasureTips(Scene, LidExpected, Result, LidTipError, LidAngle);
	MeasureTips(Scene, LidExpected, LegacyResult, LegacyTipError, LegacyAngle);
	TestTrue(FString::Printf(TEXT("the strip's lashes turn with the lid (tip error %g cm, %g deg)"), LidTipError, LidAngle), LidTipError <= PositionTolerance && LidAngle <= 0.1f);
	TestTrue(FString::Printf(TEXT("the old rule leaves the strip's tips behind (%g deg)"), LegacyAngle), LegacyAngle >= 0.5f * Degrees);

	// The lid bends: each lash follows the frame of its own root, MetaHuman's rule for a card hanging from that root
	const TArray<FVector3f> Driver = BendLid(Scene.Face.Positions);
	if (!TestTrue(TEXT("evaluates the bent lid"), Binding.Evaluate(Driver, Result) && Legacy.Evaluate(Driver, LegacyResult)))
	{
		return false;
	}
	float MaxTipError = 0.0f;
	float MaxAngle = 0.0f;
	float MaxLegacyAngle = 0.0f;
	float MaxLengthChange = 0.0f;
	for (int32 Column = 0; Column < Scene.Cards.Num(); ++Column)
	{
		const int32 RootVertex = Scene.Cards[Column][0];
		const int32 Tip = Scene.Tips[Column];
		const int32 Frame = FindFrameAt(Binding, Scene.Lashes.Positions[RootVertex]);
		UE::Geometry::FFrame3f Rest;
		UE::Geometry::FFrame3f Driven;
		if (!TestTrue(FString::Printf(TEXT("column %d has its root frame"), Column), Binding.GetRestFrame(Frame, Rest) && Binding.ComputeDrivenFrame(Frame, Driver, Driven)))
		{
			continue;
		}

		const FVector3f ExpectedTip = Driven.FromFramePoint(Rest.ToFramePoint(Scene.Lashes.Positions[Tip]));
		const FVector3f ExpectedDirection = (ExpectedTip - Driver[Scene.ReferenceIndexByVertex[RootVertex]]).GetSafeNormal();
		const FVector3f Actual = Result[Tip] - Result[RootVertex];
		const FVector3f LegacyDirection = (LegacyResult[Tip] - LegacyResult[RootVertex]).GetSafeNormal();
		MaxTipError = FMath::Max(MaxTipError, FVector3f::Distance(ExpectedTip, Result[Tip]));
		MaxAngle = FMath::Max(MaxAngle, FMath::RadiansToDegrees(FMath::Acos(FMath::Clamp(ExpectedDirection | Actual.GetSafeNormal(), -1.0f, 1.0f))));
		MaxLegacyAngle = FMath::Max(MaxLegacyAngle, FMath::RadiansToDegrees(FMath::Acos(FMath::Clamp(ExpectedDirection | LegacyDirection, -1.0f, 1.0f))));
		const float RestLength = FVector3f::Distance(Scene.Lashes.Positions[Tip], Scene.Lashes.Positions[RootVertex]);
		MaxLengthChange = FMath::Max(MaxLengthChange, FMath::Abs(Actual.Size() - RestLength) / RestLength);
	}

	const float RootError = MaxRootError(Scene, Driver, Result);
	AddInfo(FString::Printf(TEXT("SnapRigid strip, bent lid: old rule direction off the root frame by %.2f deg; strip tip error %.4f cm, direction %.3f deg, length change %.3f%%, roots %.6f cm"),
		MaxLegacyAngle, MaxTipError, MaxAngle, 100.0f * MaxLengthChange, RootError));
	TestTrue(FString::Printf(TEXT("roots snap exactly (max %g cm)"), RootError), RootError <= 1.0e-6f);
	TestTrue(FString::Printf(TEXT("each lash points as its root frame turned it (max %g deg)"), MaxAngle), MaxAngle <= 1.0f);
	TestTrue(FString::Printf(TEXT("each lash tip follows its root frame (max %g cm)"), MaxTipError), MaxTipError <= 0.02f);
	TestTrue(FString::Printf(TEXT("lashes keep their length (max %g)"), MaxLengthChange), MaxLengthChange <= 0.01f);
	TestTrue(FString::Printf(TEXT("the old rule is off by more (%g deg)"), MaxLegacyAngle), MaxLegacyAngle > 2.0f * MaxAngle);
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
