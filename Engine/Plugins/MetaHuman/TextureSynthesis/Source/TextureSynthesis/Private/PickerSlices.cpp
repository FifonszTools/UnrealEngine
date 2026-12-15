// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "PickerSlices.h"

#include "Async/ParallelFor.h"

#include <cmath>
#include <limits>

// Floating-point contract. Every operation below follows the order of the numpy expressions of the Stylization App's
// slice generator (generate_wide_picker.py), so that the bytes equal the app's shipped slices. Two numpy rounding rules matter
// (numpy with OpenBLAS on x86-64, as the app's slices were generated):
// - A dot product of two 2-vectors (numpy "a @ b" on 1-D arrays, and np.linalg.norm) is the plain sum
//   a0 * b0 + a1 * b1 without a fused multiply-add. A fused multiply-add here changes skin tone slices by one level.
// - The color product "coordinates @ basis.T" runs in OpenBLAS dgemm, which accumulates the three products with fused
//   multiply-adds in the order u1, u2, u3. The explicit std::fma calls in FSliceEvaluator::Values reproduce it.
//   A plain sum there changes skin tone slices by one level.
// The <cmath> functions std::fma, std::floor, std::sqrt, std::fmod and std::copysign are correctly rounded or exact,
// and the byte equality depends on them; do not replace them with approximations.
// The compiler must not contract or reorder other expressions. The pragmas request precise semantics for this file
// and restore the previous state at its end, so that a unity build of other files is unchanged. MSVC honors them also
// under /fp:fast. Clang does not honor them under fast-math or -ffp-contract=fast, so the module must be built with
// FPSemantics = Precise when it is compiled with clang. clang-cl also defines _MSC_VER, so clang is tested first.
#if defined(__clang__)
#if PLATFORM_COMPILER_HAS_FLOAT_CONTROL_PRAGMA
#pragma float_control(precise, on, push)
#endif
// reciprocal(off) keeps divides exact also on targets without float_control
#pragma clang fp contract(off) reassociate(off) reciprocal(off)
#elif defined(_MSC_VER)
#pragma float_control(precise, on, push)
#pragma fp_contract(off)
#endif

namespace UE::TextureSynthesis
{
namespace PickerSlicesPrivate
{
constexpr double ByteMax = 255.0;
/** _DUPLICATE_TOLERANCE of generate_wide_picker.py. */
constexpr double DuplicateTolerance = 1e-12;

struct FPoint2
{
	double X;
	double Y;
};

/** numpy "a @ b" for two 1-D float64 arrays of length 2, and the dot product inside np.linalg.norm. */
inline double Dot2(const FPoint2& A, const FPoint2& B)
{
	return A.X * B.X + A.Y * B.Y;
}

inline FPoint2 Sub(const FPoint2& A, const FPoint2& B)
{
	return {A.X - B.X, A.Y - B.Y};
}

inline double Norm2(const FPoint2& V)
{
	return std::sqrt(Dot2(V, V));
}

/** std::max(A, B) and std::min(A, B) for doubles, written out so that the comparisons stay fixed, also for -0 and NaN. */
inline double MaxOf(double A, double B)
{
	return (A < B) ? B : A;
}

inline double MinOf(double A, double B)
{
	return (B < A) ? B : A;
}

/** np.mod (np.remainder) for float64: the result has the sign of the divisor. */
double NumpyMod(double A, double B)
{
	double Mod = std::fmod(A, B);
	if (B == 0.0)
	{
		return Mod;
	}
	if (Mod != 0.0)
	{
		if ((B < 0.0) != (Mod < 0.0))
		{
			Mod += B;
		}
	}
	else
	{
		Mod = std::copysign(0.0, B);
	}
	return Mod;
}

/** np.linspace(Start, Stop, Num)[Index] for float64, endpoint included. */
double Linspace(double Start, double Stop, int32 Num, int32 Index)
{
	const int32 Div = Num - 1;
	const double Delta = Stop - Start;
	double Y = static_cast<double>(Index);
	if (Div > 0)
	{
		const double Step = Delta / static_cast<double>(Div);
		if (Step == 0.0)
		{
			Y = (Y / static_cast<double>(Div)) * Delta;
		}
		else
		{
			Y = Y * Step;
		}
	}
	else
	{
		Y = Y * Delta;
	}
	Y = Y + Start;
	if (Num > 1 && Index == Num - 1)
	{
		Y = Stop;
	}
	return Y;
}

/** Python round(Value) for a finite float: halves go to the even integer. */
double RoundHalfEven(double Value)
{
	const double Lower = std::floor(Value);
	const double Fraction = Value - Lower;
	if (Fraction > 0.5)
	{
		return Lower + 1.0;
	}
	if (Fraction < 0.5)
	{
		return Lower;
	}
	return std::fmod(Lower, 2.0) == 0.0 ? Lower : Lower + 1.0;
}

/** _clip_polygon: Sutherland-Hodgman against Normal . p + Offset >= 0. */
void ClipPolygon(const TArray<FPoint2>& Polygon, const FPoint2& Normal, double Offset, TArray<FPoint2>& Result)
{
	Result.Reset();
	const int32 Count = Polygon.Num();
	for (int32 Index = 0; Index < Count; ++Index)
	{
		const FPoint2& Current = Polygon[Index];
		const FPoint2& Previous = Polygon[(Index + Count - 1) % Count];
		const bool bInsideCurrent = Dot2(Normal, Current) + Offset >= 0.0;
		const bool bInsidePrevious = Dot2(Normal, Previous) + Offset >= 0.0;
		if (bInsideCurrent != bInsidePrevious)
		{
			const double Fraction = (Dot2(Normal, Previous) + Offset) / (Dot2(Normal, Previous) - Dot2(Normal, Current));
			Result.Add({Previous.X + Fraction * (Current.X - Previous.X), Previous.Y + Fraction * (Current.Y - Previous.Y)});
		}
		if (bInsideCurrent)
		{
			Result.Add(Current);
		}
	}
}

/** _without_duplicates: drops a vertex within the tolerance of the previous one, then closing duplicates. */
void RemoveDuplicates(const TArray<FPoint2>& Polygon, TArray<FPoint2>& Result)
{
	Result.Reset();
	for (const FPoint2& Point : Polygon)
	{
		if (Result.Num() == 0 || Norm2(Sub(Point, Result.Last())) > DuplicateTolerance)
		{
			Result.Add(Point);
		}
	}
	while (Result.Num() > 1 && Norm2(Sub(Result[0], Result.Last())) <= DuplicateTolerance)
	{
		Result.Pop(EAllowShrinking::No);
	}
}

/** _Boundary: the closed polygon border parametrized by arc length. */
struct FBoundary
{
	TArray<FPoint2> Vertices;
	/** Edge I runs from vertex I to vertex I + 1. */
	TArray<double> Lengths;
	/** Vertices.Num() + 1 values, starting at 0. */
	TArray<double> Cumulative;
	double Perimeter = 0.0;

	void Build(const TArray<FPoint2>& InVertices)
	{
		Vertices = InVertices;
		const int32 Count = Vertices.Num();
		Lengths.SetNumUninitialized(Count);
		Cumulative.SetNumUninitialized(Count + 1);
		Cumulative[0] = 0.0;
		double Sum = 0.0;
		for (int32 I = 0; I < Count; ++I)
		{
			const FPoint2 Edge = Sub(Vertices[(I + 1) % Count], Vertices[I]);
			// np.linalg.norm(..., axis=1): sqrt of x * x + y * y, products rounded separately.
			const double SquareX = Edge.X * Edge.X;
			const double SquareY = Edge.Y * Edge.Y;
			Lengths[I] = std::sqrt(SquareX + SquareY);
			Sum = (I == 0) ? Lengths[0] : Sum + Lengths[I];   // np.cumsum
			Cumulative[I + 1] = Sum;
		}
		Perimeter = Cumulative[Count];
	}

	/** _Boundary.nearest_position: arc-length position of the nearest border point, first minimum. */
	double NearestPosition(const FPoint2& Point) const
	{
		double BestDistance = std::numeric_limits<double>::infinity();
		double BestPosition = 0.0;
		const int32 Count = Vertices.Num();
		for (int32 I = 0; I < Count; ++I)
		{
			const FPoint2& Start = Vertices[I];
			const FPoint2 Edge = Sub(Vertices[(I + 1) % Count], Start);
			double U = Dot2(Sub(Point, Start), Edge) / Dot2(Edge, Edge);
			U = MinOf(MaxOf(U, 0.0), 1.0);
			const FPoint2 OnEdge = {Start.X + U * Edge.X, Start.Y + U * Edge.Y};
			const double Distance = Norm2(Sub(OnEdge, Point));
			if (Distance < BestDistance)
			{
				BestDistance = Distance;
				BestPosition = Cumulative[I] + U * Lengths[I];
			}
		}
		return BestPosition;
	}

	/** _Boundary.side: Count points from position Start to position Stop at equal arc-length steps. */
	void Side(double Start, double Stop, int32 Count, TArray<double>& OutXY) const
	{
		OutXY.SetNumUninitialized(Count * 2);
		const double Span = NumpyMod(Stop - Start, Perimeter);
		const int32 LastVertex = Vertices.Num() - 1;
		const int32 NumCumulative = Cumulative.Num();
		for (int32 I = 0; I < Count; ++I)
		{
			const double Position = NumpyMod(Start + Linspace(0.0, Span, Count, I), Perimeter);
			// np.searchsorted(Cumulative, Position, side='right') - 1: the first index whose value is greater than
			// Position, minus one, clipped to the vertex range.
			int32 Low = 0;
			int32 High = NumCumulative;
			while (Low < High)
			{
				const int32 Middle = Low + (High - Low) / 2;
				if (Position < Cumulative[Middle])
				{
					High = Middle;
				}
				else
				{
					Low = Middle + 1;
				}
			}
			const int32 Index = FMath::Clamp(Low - 1, 0, LastVertex);
			const double U = (Position - Cumulative[Index]) / Lengths[Index];
			const FPoint2& Begin = Vertices[Index];
			const FPoint2& End = Vertices[(Index + 1) % Vertices.Num()];
			OutXY[2 * I] = Begin.X + U * (End.X - Begin.X);
			OutXY[2 * I + 1] = Begin.Y + U * (End.Y - Begin.Y);
		}
	}

	/** _corners: positions nearest to the square corners 00, 10, 11, 01. */
	void Corners(double (&OutCorners)[4]) const
	{
		OutCorners[0] = NearestPosition({0.0, 0.0});
		OutCorners[1] = NearestPosition({1.0, 0.0});
		OutCorners[2] = NearestPosition({1.0, 1.0});
		OutCorners[3] = NearestPosition({0.0, 1.0});
	}
};

bool IsValidSize(int32 Size)
{
	return Size >= PickerMinSliceSize && Size <= PickerMaxSliceSize;
}

bool IsValidIndex(const FPickerSpace& Space, int32 SliceIndex)
{
	return SliceIndex >= 0 && SliceIndex < Space.NumSlices;
}

/** Per-slice values that the per-pixel evaluation needs. */
struct FSliceEvaluator
{
	FPickerSliceGeometry Geometry;
	/** linspace(0, 1, Size), columns. */
	TArray<double> S;
	TArray<double> OneMinusS;
	double Mu[3] = {0.0, 0.0, 0.0};
	double Basis[9] = {0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0};
	double A0 = 0.0;
	double A1 = 0.0;
	double B0 = 0.0;
	double B1 = 0.0;
	/** u3 / 255. */
	double Coordinate3 = 0.0;

	bool Prepare(const FPickerSpace& Space, int32 SliceIndex, int32 Size, FString& OutError)
	{
		if (!ComputePickerSliceGeometry(Space, SliceIndex, Size, Geometry, OutError))
		{
			return false;
		}
		S.SetNumUninitialized(Size);
		OneMinusS.SetNumUninitialized(Size);
		for (int32 I = 0; I < Size; ++I)
		{
			S[I] = Linspace(0.0, 1.0, Size, I);
			OneMinusS[I] = 1.0 - S[I];
		}
		for (int32 K = 0; K < 3; ++K)
		{
			Mu[K] = Space.MeanLevels[K] / ByteMax;
		}
		for (int32 K = 0; K < 9; ++K)
		{
			Basis[K] = Space.Basis[K];
		}
		A0 = Space.U1Min;
		A1 = Space.U1Max;
		B0 = Space.U2Min;
		B1 = Space.U2Max;
		Coordinate3 = Geometry.U3Levels / ByteMax;
		return true;
	}

	/**
	 * slice_coordinates (Coons patch) and render_slice (color before the clip) for one pixel. T and OneMinusT belong to
	 * the row. The Coons patch is (1 - t) top(s) + t bottom(s) + (1 - s) left(t) + s right(t) minus the bilinear blend
	 * of the four corner points, summed in the order of the numpy expression.
	 */
	inline void Values(int32 Column, int32 Row, double T, double OneMinusT, double& OutU1, double& OutU2, double (&OutColor)[3]) const
	{
		const int32 Last = Geometry.Size - 1;
		const double* Top = Geometry.Top.GetData();
		const double* Bottom = Geometry.Bottom.GetData();
		const double* Left = Geometry.Left.GetData();
		const double* Right = Geometry.Right.GetData();
		const double Sc = S[Column];
		const double OneMinusSc = OneMinusS[Column];
		const int32 C2 = Column * 2;
		const int32 R2 = Row * 2;
		const double W00 = OneMinusSc * OneMinusT;
		const double W10 = Sc * OneMinusT;
		const double W01 = OneMinusSc * T;
		const double W11 = Sc * T;
		double Patch[2];
		for (int32 D = 0; D < 2; ++D)
		{
			double Sum = OneMinusT * Top[C2 + D] + T * Bottom[C2 + D];
			Sum = Sum + OneMinusSc * Left[R2 + D];
			Sum = Sum + Sc * Right[R2 + D];
			double Corner = W00 * Top[D] + W10 * Top[2 * Last + D];
			Corner = Corner + W01 * Bottom[D];
			Corner = Corner + W11 * Bottom[2 * Last + D];
			Patch[D] = Sum - Corner;
		}
		OutU1 = A0 + Patch[0] * (A1 - A0);
		OutU2 = B0 + Patch[1] * (B1 - B0);
		const double Coordinate1 = OutU1 / ByteMax;
		const double Coordinate2 = OutU2 / ByteMax;
		for (int32 K = 0; K < 3; ++K)
		{
			// coordinates @ basis.T as OpenBLAS dgemm computes it: fused multiply-adds in the order u1, u2, u3.
			// The byte equality with the app depends on these two std::fma calls.
			const double Product = std::fma(Coordinate3, Basis[3 * K + 2], std::fma(Coordinate2, Basis[3 * K + 1], Coordinate1 * Basis[3 * K]));
			OutColor[K] = Mu[K] + Product;
		}
	}

	/** render_slice byte rule: floor(255 * clip(color, 0, 1)). */
	static inline uint8 Byte(double Color)
	{
		const double Clipped = MinOf(MaxOf(Color, 0.0), 1.0);
		return static_cast<uint8>(std::floor(Clipped * ByteMax));
	}

	inline void Pixel(int32 Column, int32 Row, double T, double OneMinusT, uint8* OutRGB) const
	{
		double U1 = 0.0;
		double U2 = 0.0;
		double Color[3];
		Values(Column, Row, T, OneMinusT, U1, U2, Color);
		for (int32 K = 0; K < 3; ++K)
		{
			OutRGB[K] = Byte(Color[K]);
		}
	}
};

/** One candidate of FindPickerPosition with its order key. */
struct FPositionCandidate
{
	int32 SquaredByteDistance = std::numeric_limits<int32>::max();
	double SquaredLevelDistance = std::numeric_limits<double>::infinity();
	int32 SliceIndex = 0;
	int32 Row = 0;
	int32 Column = 0;
	uint8 RGB[3] = {0, 0, 0};
};

/** The order of FindPickerPosition: squared byte distance, squared level distance, slice, row, column, all ascending. */
bool IsBefore(const FPositionCandidate& A, const FPositionCandidate& B)
{
	if (A.SquaredByteDistance != B.SquaredByteDistance)
	{
		return A.SquaredByteDistance < B.SquaredByteDistance;
	}
	if (A.SquaredLevelDistance != B.SquaredLevelDistance)
	{
		return A.SquaredLevelDistance < B.SquaredLevelDistance;
	}
	if (A.SliceIndex != B.SliceIndex)
	{
		return A.SliceIndex < B.SliceIndex;
	}
	if (A.Row != B.Row)
	{
		return A.Row < B.Row;
	}
	return A.Column < B.Column;
}
}  // namespace PickerSlicesPrivate

bool IsValidPickerSpace(const FPickerSpace& Space)
{
	const double Values[6] = {Space.U1Min, Space.U1Max, Space.U2Min, Space.U2Max, Space.U3Min, Space.U3Max};
	for (const double Value : Values)
	{
		if (!std::isfinite(Value))
		{
			return false;
		}
	}
	for (const double Value : Space.MeanLevels)
	{
		if (!std::isfinite(Value))
		{
			return false;
		}
	}
	for (const double Value : Space.Basis)
	{
		if (!std::isfinite(Value))
		{
			return false;
		}
	}
	return Space.U1Min < Space.U1Max && Space.U2Min < Space.U2Max && Space.U3Min <= Space.U3Max && Space.NumSlices >= 2;
}

double GetPickerSliceLevel(const FPickerSpace& Space, int32 SliceIndex)
{
	if (!PickerSlicesPrivate::IsValidIndex(Space, SliceIndex))
	{
		return 0.0;
	}
	return PickerSlicesPrivate::Linspace(Space.U3Min, Space.U3Max, Space.NumSlices, SliceIndex);
}

double GetPickerSliceTint(const FPickerSpace& Space, int32 SliceIndex)
{
	if (!PickerSlicesPrivate::IsValidIndex(Space, SliceIndex) || Space.NumSlices < 2)
	{
		return 0.0;
	}
	const double Step = (Space.U3Max - Space.U3Min) / static_cast<double>(Space.NumSlices - 1);
	const double Value = Space.U3Min + Step * static_cast<double>(SliceIndex);
	// round(Value, 6). Python rounds the exact binary value to six decimals; scaling by 1e6 gives the same result unless
	// Value * 1e6 lies within rounding error of a half, which the slice values (multiples of the step) do not.
	return PickerSlicesPrivate::RoundHalfEven(Value * 1e6) / 1e6;
}

int32 GetPickerSliceForTint(const FPickerSpace& Space, double TintLevels)
{
	if (Space.NumSlices < 2 || !std::isfinite(TintLevels))
	{
		return -1;
	}
	const double Step = (Space.U3Max - Space.U3Min) / static_cast<double>(Space.NumSlices - 1);
	if (!(Step > 0.0))
	{
		return 0;
	}
	const double Quotient = (TintLevels - Space.U3Min) / Step;
	const int32 LastIndex = Space.NumSlices - 1;
	if (!(Quotient > 0.0))
	{
		return 0;
	}
	if (Quotient >= static_cast<double>(LastIndex))
	{
		return LastIndex;
	}
	return FMath::Clamp(static_cast<int32>(PickerSlicesPrivate::RoundHalfEven(Quotient)), 0, LastIndex);
}

bool GetPickerPixel(int32 Size, double X, double Y, int32& OutColumn, int32& OutRow)
{
	if (!PickerSlicesPrivate::IsValidSize(Size) || !std::isfinite(X) || !std::isfinite(Y) || X < 0.0 || X > 1.0 || Y < 0.0 || Y > 1.0)
	{
		return false;
	}
	OutColumn = FMath::Min(Size - 1, static_cast<int32>(X * static_cast<double>(Size)));
	OutRow = static_cast<int32>(PickerSlicesPrivate::RoundHalfEven((1.0 - Y) * static_cast<double>(Size - 1)));
	return true;
}

bool GetPickerPixelPosition(int32 Size, int32 Column, int32 Row, double& OutX, double& OutY)
{
	if (!PickerSlicesPrivate::IsValidSize(Size) || Column < 0 || Column >= Size || Row < 0 || Row >= Size)
	{
		return false;
	}
	OutX = (static_cast<double>(Column) + 0.5) / static_cast<double>(Size);
	OutY = 1.0 - static_cast<double>(Row) / static_cast<double>(Size - 1);
	return true;
}

bool ComputePickerSliceGeometry(const FPickerSpace& Space, int32 SliceIndex, int32 Size, FPickerSliceGeometry& Out, FString& OutError)
{
	using namespace PickerSlicesPrivate;
	if (!IsValidPickerSpace(Space))
	{
		OutError = TEXT("The picker space is invalid.");
		return false;
	}
	if (!IsValidIndex(Space, SliceIndex))
	{
		OutError = FString::Printf(TEXT("The picker slice index %d is outside 0 to %d."), SliceIndex, Space.NumSlices - 1);
		return false;
	}
	if (!IsValidSize(Size))
	{
		OutError = FString::Printf(TEXT("The picker slice size %d is outside %d to %d."), Size, PickerMinSliceSize, PickerMaxSliceSize);
		return false;
	}
	const double U3 = GetPickerSliceLevel(Space, SliceIndex);
	const double A0 = Space.U1Min;
	const double A1 = Space.U1Max;
	const double B0 = Space.U2Min;
	const double B1 = Space.U2Max;

	// slice_coordinates: clip the unit square against 0 <= colour_k <= 1 for the three channels. The color of channel k
	// at (p, q) is Base + Gradient . (p, q).
	TArray<FPoint2> Polygon = {{0.0, 0.0}, {1.0, 0.0}, {1.0, 1.0}, {0.0, 1.0}};
	TArray<FPoint2> Clipped;
	for (int32 K = 0; K < 3; ++K)
	{
		const double* BasisRow = Space.Basis + 3 * K;
		const double Mu = Space.MeanLevels[K] / ByteMax;
		const double Base = Mu + (A0 * BasisRow[0] + B0 * BasisRow[1] + U3 * BasisRow[2]) / ByteMax;
		const FPoint2 Gradient = {((A1 - A0) * BasisRow[0]) / ByteMax, ((B1 - B0) * BasisRow[1]) / ByteMax};
		ClipPolygon(Polygon, Gradient, Base, Clipped);
		Swap(Polygon, Clipped);
		ClipPolygon(Polygon, {-Gradient.X, -Gradient.Y}, 1.0 - Base, Clipped);
		Swap(Polygon, Clipped);
	}
	TArray<FPoint2> Cleaned;
	RemoveDuplicates(Polygon, Cleaned);
	if (Cleaned.Num() < 3)
	{
		OutError = FString::Printf(TEXT("The picker slice %d has no in-gamut region."), SliceIndex);
		return false;
	}

	Out.U3Levels = U3;
	Out.Size = Size;
	Out.Polygon.SetNumUninitialized(Cleaned.Num() * 2);
	for (int32 I = 0; I < Cleaned.Num(); ++I)
	{
		Out.Polygon[2 * I] = Cleaned[I].X;
		Out.Polygon[2 * I + 1] = Cleaned[I].Y;
	}

	// Orientation rule: the corners 10, 11, 01 must follow corner 00 in increasing order along the border; otherwise
	// the polygon is reversed.
	FBoundary Boundary;
	Boundary.Build(Cleaned);
	double Corners[4];
	Boundary.Corners(Corners);
	const double Step10 = NumpyMod(Corners[1] - Corners[0], Boundary.Perimeter);
	const double Step11 = NumpyMod(Corners[2] - Corners[0], Boundary.Perimeter);
	const double Step01 = NumpyMod(Corners[3] - Corners[0], Boundary.Perimeter);
	Out.bReversed = !(Step10 < Step11 && Step11 < Step01);
	if (Out.bReversed)
	{
		TArray<FPoint2> ReversedPolygon;
		ReversedPolygon.Reserve(Cleaned.Num());
		for (int32 I = Cleaned.Num() - 1; I >= 0; --I)
		{
			ReversedPolygon.Add(Cleaned[I]);
		}
		Boundary.Build(ReversedPolygon);
		Boundary.Corners(Corners);
	}
	Out.Perimeter = Boundary.Perimeter;
	for (int32 K = 0; K < 4; ++K)
	{
		Out.Corners[K] = Corners[K];
	}

	// The four sides. Bottom and Left are sampled from corner 11 to 01 and from 01 to 00, then reversed, as the
	// generator does; sampling them in the other direction gives other points.
	Boundary.Side(Corners[0], Corners[1], Size, Out.Top);
	Boundary.Side(Corners[1], Corners[2], Size, Out.Right);
	TArray<double> Sampled;
	Boundary.Side(Corners[2], Corners[3], Size, Sampled);
	Out.Bottom.SetNumUninitialized(Sampled.Num());
	for (int32 I = 0; I < Size; ++I)
	{
		Out.Bottom[2 * I] = Sampled[2 * (Size - 1 - I)];
		Out.Bottom[2 * I + 1] = Sampled[2 * (Size - 1 - I) + 1];
	}
	Boundary.Side(Corners[3], Corners[0], Size, Sampled);
	Out.Left.SetNumUninitialized(Sampled.Num());
	for (int32 I = 0; I < Size; ++I)
	{
		Out.Left[2 * I] = Sampled[2 * (Size - 1 - I)];
		Out.Left[2 * I + 1] = Sampled[2 * (Size - 1 - I) + 1];
	}
	return true;
}

bool RenderPickerSliceInto(const FPickerSpace& Space, int32 SliceIndex, int32 Size, TArrayView<uint8> OutRGB8, FString& OutError)
{
	using namespace PickerSlicesPrivate;
	if (!IsValidSize(Size))
	{
		OutError = FString::Printf(TEXT("The picker slice size %d is outside %d to %d."), Size, PickerMinSliceSize, PickerMaxSliceSize);
		return false;
	}
	const int64 NeededBytes = static_cast<int64>(Size) * Size * 3;
	if (static_cast<int64>(OutRGB8.Num()) < NeededBytes)
	{
		OutError = FString::Printf(TEXT("The picker slice buffer holds %d bytes; %lld are needed."), OutRGB8.Num(), NeededBytes);
		return false;
	}
	FSliceEvaluator Evaluator;
	if (!Evaluator.Prepare(Space, SliceIndex, Size, OutError))
	{
		return false;
	}
	uint8* Data = OutRGB8.GetData();
	for (int32 Row = 0; Row < Size; ++Row)
	{
		const double T = Linspace(0.0, 1.0, Size, Row);
		const double OneMinusT = 1.0 - T;
		uint8* Line = Data + static_cast<int64>(Row) * Size * 3;
		for (int32 Column = 0; Column < Size; ++Column)
		{
			Evaluator.Pixel(Column, Row, T, OneMinusT, Line + static_cast<int64>(Column) * 3);
		}
	}
	return true;
}

bool RenderPickerSlice(const FPickerSpace& Space, int32 SliceIndex, int32 Size, TArray<uint8>& OutRGB8, FString& OutError)
{
	if (!PickerSlicesPrivate::IsValidSize(Size))
	{
		OutError = FString::Printf(TEXT("The picker slice size %d is outside %d to %d."), Size, PickerMinSliceSize, PickerMaxSliceSize);
		return false;
	}
	OutRGB8.SetNumUninitialized(Size * Size * 3);
	return RenderPickerSliceInto(Space, SliceIndex, Size, TArrayView<uint8>(OutRGB8), OutError);
}

bool GetPickerPixelColor(const FPickerSpace& Space, int32 SliceIndex, int32 Size, int32 Column, int32 Row, uint8 (&OutRGB)[3], FString& OutError)
{
	using namespace PickerSlicesPrivate;
	if (!IsValidSize(Size) || Column < 0 || Column >= Size || Row < 0 || Row >= Size)
	{
		OutError = FString::Printf(TEXT("The picker pixel (%d, %d) is outside a slice of size %d."), Column, Row, Size);
		return false;
	}
	FSliceEvaluator Evaluator;
	if (!Evaluator.Prepare(Space, SliceIndex, Size, OutError))
	{
		return false;
	}
	const double T = Linspace(0.0, 1.0, Size, Row);
	Evaluator.Pixel(Column, Row, T, 1.0 - T, OutRGB);
	return true;
}

bool GetPickerPixelValues(const FPickerSpace& Space, int32 SliceIndex, int32 Size, int32 Column, int32 Row, double& OutU1Levels,
						  double& OutU2Levels, double (&OutColor)[3], FString& OutError)
{
	using namespace PickerSlicesPrivate;
	if (!IsValidSize(Size) || Column < 0 || Column >= Size || Row < 0 || Row >= Size)
	{
		OutError = FString::Printf(TEXT("The picker pixel (%d, %d) is outside a slice of size %d."), Column, Row, Size);
		return false;
	}
	FSliceEvaluator Evaluator;
	if (!Evaluator.Prepare(Space, SliceIndex, Size, OutError))
	{
		return false;
	}
	const double T = Linspace(0.0, 1.0, Size, Row);
	Evaluator.Values(Column, Row, T, 1.0 - T, OutU1Levels, OutU2Levels, OutColor);
	return true;
}

bool GetPickerColor(const FPickerSpace& Space, int32 SliceIndex, int32 Size, double X, double Y, uint8 (&OutRGB)[3], FString& OutError)
{
	int32 Column = 0;
	int32 Row = 0;
	if (!GetPickerPixel(Size, X, Y, Column, Row))
	{
		OutError = TEXT("The picker position must be finite and in 0 to 1, and the size valid.");
		return false;
	}
	return GetPickerPixelColor(Space, SliceIndex, Size, Column, Row, OutRGB, OutError);
}

bool FindPickerPosition(const FPickerSpace& Space, int32 Size, const uint8 (&RGB)[3], FPickerPositionMatch& Out, FString& OutError)
{
	using namespace PickerSlicesPrivate;
	if (!IsValidPickerSpace(Space))
	{
		OutError = TEXT("The picker space is invalid.");
		return false;
	}
	if (!IsValidSize(Size))
	{
		OutError = FString::Printf(TEXT("The picker slice size %d is outside %d to %d."), Size, PickerMinSliceSize, PickerMaxSliceSize);
		return false;
	}

	// The target in levels: the center of the byte bin.
	double Target[3];
	for (int32 K = 0; K < 3; ++K)
	{
		Target[K] = static_cast<double>(RGB[K]) + 0.5;
	}

	// The window of slices around the slice of the target's Tint.
	const int32 LastSlice = Space.NumSlices - 1;
	int32 FirstSearched = 0;
	int32 LastSearched = LastSlice;
	const double Step = (Space.U3Max - Space.U3Min) / static_cast<double>(LastSlice);
	if (Step > 0.0)
	{
		double U3 = 0.0;
		for (int32 K = 0; K < 3; ++K)
		{
			U3 = U3 + Space.Basis[3 * K + 2] * (Target[K] - Space.MeanLevels[K]);
		}
		const double Center = MinOf(MaxOf(RoundHalfEven((U3 - Space.U3Min) / Step), 0.0), static_cast<double>(LastSlice));
		const double Reach = 0.5 * (std::abs(Space.Basis[2]) + std::abs(Space.Basis[5]) + std::abs(Space.Basis[8])) / Step;
		const double Window = std::floor(Reach + 0.5) + 1.0;
		if (Window < static_cast<double>(Space.NumSlices))
		{
			const int32 CenterSlice = static_cast<int32>(Center);
			const int32 WindowSlices = static_cast<int32>(Window);
			FirstSearched = FMath::Max(0, CenterSlice - WindowSlices);
			LastSearched = FMath::Min(LastSlice, CenterSlice + WindowSlices);
		}
	}

	TArray<FSliceEvaluator> Evaluators;
	TArray<int32> SliceIndices;
	Evaluators.Reserve(LastSearched - FirstSearched + 1);
	for (int32 SliceIndex = FirstSearched; SliceIndex <= LastSearched; ++SliceIndex)
	{
		FString SliceError;
		FSliceEvaluator& Evaluator = Evaluators.AddDefaulted_GetRef();
		if (Evaluator.Prepare(Space, SliceIndex, Size, SliceError))
		{
			SliceIndices.Add(SliceIndex);
		}
		else
		{
			Evaluators.Pop(EAllowShrinking::No);
		}
	}
	if (Evaluators.Num() == 0)
	{
		OutError = FString::Printf(TEXT("No picker slice from %d to %d has an in-gamut region."), FirstSearched, LastSearched);
		return false;
	}

	// One task per row of each slice; each keeps the first pixel of its row with the smallest key.
	const int32 NumRows = Evaluators.Num() * Size;
	TArray<FPositionCandidate> RowBest;
	RowBest.SetNum(NumRows);
	ParallelFor(NumRows, [&Evaluators, &SliceIndices, &RowBest, &Target, &RGB, Size](int32 Task)
	{
		const int32 EvaluatorIndex = Task / Size;
		const int32 Row = Task % Size;
		const FSliceEvaluator& Evaluator = Evaluators[EvaluatorIndex];
		const double T = Linspace(0.0, 1.0, Size, Row);
		const double OneMinusT = 1.0 - T;
		FPositionCandidate Best;
		Best.SliceIndex = SliceIndices[EvaluatorIndex];
		Best.Row = Row;
		for (int32 Column = 0; Column < Size; ++Column)
		{
			double U1 = 0.0;
			double U2 = 0.0;
			double Color[3];
			Evaluator.Values(Column, Row, T, OneMinusT, U1, U2, Color);
			uint8 Bytes[3];
			int32 SquaredByteDistance = 0;
			for (int32 K = 0; K < 3; ++K)
			{
				Bytes[K] = FSliceEvaluator::Byte(Color[K]);
				const int32 Difference = static_cast<int32>(Bytes[K]) - static_cast<int32>(RGB[K]);
				SquaredByteDistance += Difference * Difference;
			}
			if (SquaredByteDistance > Best.SquaredByteDistance)
			{
				continue;
			}
			double SquaredLevelDistance = 0.0;
			for (int32 K = 0; K < 3; ++K)
			{
				const double Difference = ByteMax * Color[K] - Target[K];
				SquaredLevelDistance = SquaredLevelDistance + Difference * Difference;
			}
			if (SquaredByteDistance < Best.SquaredByteDistance || SquaredLevelDistance < Best.SquaredLevelDistance)
			{
				Best.SquaredByteDistance = SquaredByteDistance;
				Best.SquaredLevelDistance = SquaredLevelDistance;
				Best.Column = Column;
				for (int32 K = 0; K < 3; ++K)
				{
					Best.RGB[K] = Bytes[K];
				}
			}
		}
		RowBest[Task] = Best;
	});

	const FPositionCandidate* Winner = &RowBest[0];
	for (int32 Task = 1; Task < NumRows; ++Task)
	{
		if (IsBefore(RowBest[Task], *Winner))
		{
			Winner = &RowBest[Task];
		}
	}
	Out.SliceIndex = Winner->SliceIndex;
	Out.Column = Winner->Column;
	Out.Row = Winner->Row;
	GetPickerPixelPosition(Size, Winner->Column, Winner->Row, Out.X, Out.Y);
	for (int32 K = 0; K < 3; ++K)
	{
		Out.RGB[K] = Winner->RGB[K];
	}
	Out.SquaredByteDistance = Winner->SquaredByteDistance;
	Out.SquaredLevelDistance = Winner->SquaredLevelDistance;
	return true;
}
}  // namespace UE::TextureSynthesis

#if (defined(__clang__) && PLATFORM_COMPILER_HAS_FLOAT_CONTROL_PRAGMA) || defined(_MSC_VER)
#pragma float_control(pop)
#endif
