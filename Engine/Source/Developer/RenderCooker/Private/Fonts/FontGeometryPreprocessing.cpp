// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Fonts/FontGeometryPreprocessing.h"

#if WITH_FREETYPE
#include "AutoRTFM.h"
#include "Fonts/FontMemoryTags.h"
#include "HAL/CriticalSection.h"
#include "Misc/ScopeLock.h"
#endif

#if WITH_EDITOR && WITH_FREETYPE

#include "Fonts/FontCache.h"

#if PLATFORM_MAC
#include <TargetConditionals.h>
#endif

// FontCore compiles MSDFgen for its glyph rasterizer without exporting it, so the preprocessing compiles its own copy, with
// the Skia-based geometry resolution that only the preprocessing uses. Both libraries go in anonymous namespaces so that
// this copy never clashes with FontCore's (namespace SlateMsdfgen) or SVGDistanceField's in a monolithic link.
THIRD_PARTY_INCLUDES_START
#define MSDFGEN_USE_SKIA
// Include Windows.h before Skia so that its unnecessary defines are cleaned up and Skia's include will be ignored
#if PLATFORM_WINDOWS
#include "Windows/WindowsHWrapper.h"
#endif
#define SKIA_SIMPLIFY_NAMESPACE
#include "ThirdParty/skia/skia-simplify.h"
#include "ThirdParty/skia/skia-simplify.cpp"

#define MSDFGEN_PARENT_NAMESPACE
// MSDFgen has an enumerator named ERROR, which the Windows headers define as a macro.
#pragma push_macro("ERROR")
#undef ERROR
#include "ThirdParty/msdfgen/msdfgen.cpp"
#pragma pop_macro("ERROR")
THIRD_PARTY_INCLUDES_END

#endif // WITH_EDITOR && WITH_FREETYPE

#if WITH_FREETYPE

namespace UE::FontBuild
{

namespace Private
{

/** Held by every user of GetLibrary's FreeType library, which is not thread safe */
static FCriticalSection GLibraryLock;

static void* FreeTypeAlloc(FT_Memory, long Size)
{
	LLM_SCOPE_BYTAG(UI_Text);
	return FMemory::Malloc(Size);
}

static void* FreeTypeRealloc(FT_Memory, long, long NewSize, void* Block)
{
	LLM_SCOPE_BYTAG(UI_Text);
	return FMemory::Realloc(Block, NewSize);
}

static void FreeTypeFree(FT_Memory, void* Block)
{
	FMemory::Free(Block);
}

/**
 * The FreeType library the build opens fonts with, made on first use, or null if FreeType failed to start. FreeType is not
 * instrumented by AutoRTFM, so it is only used in the open. It is the build's own rather than FontCore's: FontCore sets its
 * hinting interpreter, and the build loads unscaled outlines, which are never hinted. It allocates through FMemory under the
 * UI_Text LLM tag, like FontCore's, but its memory is not counted in FontCore's FreeType memory stat.
 */
static FT_Library GetLibrary()
{
	static struct FLibrary
	{
		FT_MemoryRec_ Memory{ nullptr, &FreeTypeAlloc, &FreeTypeFree, &FreeTypeRealloc };
		FT_Library Library = nullptr;

		FLibrary()
		{
			if (FT_New_Library(&Memory, &Library) == 0)
			{
				FT_Add_Default_Modules(Library);
			}
			else
			{
				Library = nullptr;
			}
		}

		~FLibrary()
		{
			if (Library)
			{
				FT_Done_Library(Library);
			}
		}
	} Library;
	return Library.Library;
}

/** Opens one sub-face of the font face data, or returns null. Callers hold GLibraryLock and call FT_Done_Face on the result. */
static FT_Face OpenFace(FFontFaceDataConstRef FontFaceData, const int32 FaceIndex)
{
	const FT_Library Library = GetLibrary();
	if (!Library)
	{
		return nullptr;
	}
	FT_Face Face = nullptr;
	if (FT_New_Memory_Face(Library, FontFaceData->GetData().GetData(), static_cast<FT_Long>(FontFaceData->GetData().Num()), FaceIndex, &Face) != 0)
	{
		return nullptr;
	}
	return Face;
}

/** GetAvailableSubFaces for callers in the open that hold GLibraryLock. */
static TArray<FString> GetAvailableSubFacesInOpen(FFontFaceDataConstRef FontFaceData)
{
	TArray<FString> Result;

	// Face index -1 opens no face but reports the face count
	if (FT_Face CountFace = OpenFace(FontFaceData, -1))
	{
		const int32 NumFaces = CountFace->num_faces;
		FT_Done_Face(CountFace);

		Result.Reserve(NumFaces);
		for (int32 FaceIndex = 0; FaceIndex < NumFaces; ++FaceIndex)
		{
			if (FT_Face Face = OpenFace(FontFaceData, FaceIndex))
			{
				Result.Add(FString::Printf(TEXT("%s (%s)"), UTF8_TO_TCHAR(Face->family_name), UTF8_TO_TCHAR(Face->style_name)));
				FT_Done_Face(Face);
			}
		}
	}

	return Result;
}

} // namespace Private

TArray<FString> GetAvailableSubFaces(FFontFaceDataConstRef FontFaceData)
{
	// FreeType runs in the open, and AutoRTFM::Open hands the names to the closed as a closed copy
	return AutoRTFM::Open([&FontFaceData]()
	{
		FScopeLock Lock(&Private::GLibraryLock);
		return Private::GetAvailableSubFacesInOpen(FontFaceData);
	});
}

} // namespace UE::FontBuild

#endif // WITH_FREETYPE

#if WITH_EDITOR && WITH_FREETYPE

DEFINE_LOG_CATEGORY_STATIC(LogFontBuild, Log, All);

namespace UE::FontBuild
{

using FontCore::FPreprocessedFontGeometry;
using FontCore::FPreprocessedGlyphGeometryView;

namespace Private
{

// Corners with an angle greater than 3 radians (~171 degrees) won't be treated as corners.
static constexpr double SdfCornerAngleThreshold = 3.0;

static int16 CompressCoordinate(double Value)
{
	return (int16) FMath::Clamp(FMath::RoundToInt(Value), -0x8000, 0x7fff);
}

/** Preprocessed geometry data for a single glyph, which FPreprocessedFontGeometryWriter::AddGlyph copies into a font geometry. */
class FPreprocessedGlyphGeometry
{
public:

	/**
	 * Captures the windings of the contours of a glyph so that it can be later determined which ones have been reversed.
	 */
	class FWindingFingerprint
	{

	public:
		friend FPreprocessedGlyphGeometry;

		explicit FWindingFingerprint(const msdfgen::Shape& MsdfgenShape);

		bool operator==(const FWindingFingerprint& Other) const;
		bool operator!=(const FWindingFingerprint& Other) const;

		/** Compares two fingerprints, outputs the different contours in OutDiffVector, and sets OutAllDiff to whether all are different. Returns false if the fingerprints are incompatible. */
		static bool Diff(bool& OutAllDiff, TArray<uint8>& OutDiffVector, const FWindingFingerprint &A, const FWindingFingerprint &B);

	private:
		struct FContourFingerprint
		{
			const msdfgen::EdgeSegment* FirstSegment;
			msdfgen::Point2 FirstPoint;
		};

		/** The fingerprints of individual contours. */
		TArray<FContourFingerprint> Contours;

	};

	/**
	 * Captures the geometry of a glyph so that it can be determined if contours were split or merged by simplification.
	 */
	class FGeometryFingerprint
	{

	public:
		explicit FGeometryFingerprint(const msdfgen::Shape& MsdfgenShape);

		bool operator==(const FGeometryFingerprint& Other) const;
		bool operator!=(const FGeometryFingerprint& Other) const;

	private:
		typedef TSet<TPair<int32, int32> > FContourVertices;

		/** Checks that B matches A but not if A matches B. */
		static bool OneWayMatch(const FGeometryFingerprint& A, const FGeometryFingerprint& B);

		/** The vertices of individual contours. */
		TArray<FContourVertices> Contours;

	};

	FPreprocessedGlyphGeometry();
	FPreprocessedGlyphGeometry(const FWindingFingerprint& WindingFingerprintA, const FWindingFingerprint& WindingFingerprintB);
	explicit FPreprocessedGlyphGeometry(const msdfgen::Shape& MsdfgenShape);

	/** Returns a FPreprocessedGlyphGeometryView object corresponding to this object. */
	FPreprocessedGlyphGeometryView View() const;

	/** Returns true if all contours have reversed windings. */
	bool HasAllContoursReversedWindings() const
	{
		return (Flags&FPreprocessedGlyphGeometryView::FLAG_REVERSE_WINDINGS) != 0;
	}

	/**
	 * Reverses the contours of InOutMsdfgenShape that this object's winding data marks, and returns false if it holds no winding
	 * data for a shape with that many contours. Matches FPreprocessedGlyphGeometryView::UpdateWindings, which works on FontCore's
	 * own MSDFgen types and so can't take this file's copy.
	 */
	bool UpdateWindings(msdfgen::Shape& InOutMsdfgenShape) const;

private:
	/** A bitfield of glyph flags (see the FLAG_ constants in FPreprocessedGlyphGeometryView) */
	uint8 Flags;
	/** The number of contours the glyph has. May be zero if preprocessed data is not present. */
	int32 ContourCount;

	/** The glyph's contour data, in the format FPreprocessedGlyphGeometryView::ContourDataPtr describes */
	TArray<uint8> ContourData;

	/** The glyph's coordinate data, in the format FPreprocessedGlyphGeometryView::CoordinateDataPtr describes */
	TArray<int16> CoordinateData;

};

FPreprocessedGlyphGeometry::FWindingFingerprint::FWindingFingerprint(const msdfgen::Shape& MsdfgenShape)
{
	Contours.Reserve(MsdfgenShape.contours.size());
	for (const msdfgen::Contour& MsdfgenContour : MsdfgenShape.contours)
	{
		if (MsdfgenContour.edges.empty())
		{
			Contours.Add(FContourFingerprint());
		}
		else
		{
			Contours.Add(FContourFingerprint
				{
					(const msdfgen::EdgeSegment*) MsdfgenContour.edges.front(),
					MsdfgenContour.edges.front()->controlPoints()[1]
				}
			);
		}
	}
}

bool FPreprocessedGlyphGeometry::FWindingFingerprint::operator==(const FWindingFingerprint& Other) const
{
	if (Contours.Num() != Other.Contours.Num())
	{
		return false;
	}
	for (int32 Index = 0; Index < Contours.Num(); ++Index)
	{
		if (!(Contours[Index].FirstSegment == Other.Contours[Index].FirstSegment && Contours[Index].FirstPoint == Other.Contours[Index].FirstPoint))
		{
			return false;
		}
	}
	return true;
}

bool FPreprocessedGlyphGeometry::FWindingFingerprint::operator!=(const FWindingFingerprint& Other) const
{
	return !operator==(Other);
}

bool FPreprocessedGlyphGeometry::FWindingFingerprint::Diff(bool& OutAllDiff, TArray<uint8>& OutDiffVector, const FWindingFingerprint &A, const FWindingFingerprint &B)
{
	if (A.Contours.Num() != B.Contours.Num())
	{
		return false;
	}
	OutAllDiff = true;
	OutDiffVector.SetNumZeroed((A.Contours.Num()+7)/8);
	for (int32 Index = 0; Index < A.Contours.Num(); ++Index)
	{
		if (!(A.Contours[Index].FirstSegment == B.Contours[Index].FirstSegment && A.Contours[Index].FirstPoint == B.Contours[Index].FirstPoint))
		{
			OutDiffVector[Index/8] |= 1u<<(Index%8);
		}
		else
		{
			OutAllDiff = false;
		}
	}
	return true;
}

FPreprocessedGlyphGeometry::FGeometryFingerprint::FGeometryFingerprint(const msdfgen::Shape& MsdfgenShape)
{
	Contours.SetNum(MsdfgenShape.contours.size());
	for (size_t ContourIndex = 0; ContourIndex < MsdfgenShape.contours.size(); ++ContourIndex)
	{
		for (const msdfgen::EdgeHolder& MsdfgenEdge : MsdfgenShape.contours[ContourIndex].edges)
		{
			const msdfgen::Point2 MsdfgenPoint = MsdfgenEdge->point(0);
			const TPair<int32, int32> RoundedPoint(
				FMath::RoundToInt32(MsdfgenPoint.x),
				FMath::RoundToInt32(MsdfgenPoint.y)
			);
			bool MultiContourPoint = false;
			for (size_t OtherContourIndex = 0; OtherContourIndex < ContourIndex; ++OtherContourIndex)
			{
				if (Contours[OtherContourIndex].Contains(RoundedPoint))
				{
					Contours[OtherContourIndex].Remove(RoundedPoint);
					MultiContourPoint = true;
					break;
				}
			}
			if (!MultiContourPoint)
			{
				Contours[ContourIndex].Add(RoundedPoint);
			}
		}
	}
}

bool FPreprocessedGlyphGeometry::FGeometryFingerprint::operator==(const FGeometryFingerprint& Other) const
{
	return OneWayMatch(*this, Other) && OneWayMatch(Other, *this);
}

bool FPreprocessedGlyphGeometry::FGeometryFingerprint::operator!=(const FGeometryFingerprint& Other) const
{
	return !operator==(Other);
}

bool FPreprocessedGlyphGeometry::FGeometryFingerprint::OneWayMatch(const FGeometryFingerprint& A, const FGeometryFingerprint& B)
{
	if (A.Contours.Num() != B.Contours.Num())
	{
		return false;
	}
	TArray<bool, TInlineAllocator<64> > UsedBContours;
	UsedBContours.SetNumZeroed(A.Contours.Num());
	for (const FContourVertices& AContour : A.Contours)
	{
		int32 MatchedBContourIndex = -1;
		for (const TPair<int32, int32>& AVertex : AContour)
		{
			bool bVertexMatched = false;
			for (int32 BContourIndex = 0; BContourIndex < B.Contours.Num(); ++BContourIndex)
			{
				if (B.Contours[BContourIndex].Contains(AVertex))
				{
					bVertexMatched = true;
					if (BContourIndex != MatchedBContourIndex)
					{
						if (MatchedBContourIndex < 0)
						{
							if (UsedBContours[BContourIndex])
							{
								return false;
							}
							UsedBContours[BContourIndex] = true;
							MatchedBContourIndex = BContourIndex;
						}
						else
						{
							return false;
						}
					}
				}
			}
			if (!bVertexMatched)
			{
				return false;
			}
		}
	}
	return true;
}

FPreprocessedGlyphGeometry::FPreprocessedGlyphGeometry()
	: Flags(0u)
	, ContourCount(0)
{ }

FPreprocessedGlyphGeometry::FPreprocessedGlyphGeometry(const FWindingFingerprint& WindingFingerprintA, const FWindingFingerprint& WindingFingerprintB)
	: Flags(0u)
	, ContourCount(0)
{
	bool bAllDiff = false;
	if (FWindingFingerprint::Diff(bAllDiff, ContourData, WindingFingerprintA, WindingFingerprintB))
	{
		if (bAllDiff)
		{
			Flags = FPreprocessedGlyphGeometryView::FLAG_REVERSE_WINDINGS;
			ContourData.Reset();
		}
		else
		{
			Flags = FPreprocessedGlyphGeometryView::FLAG_CONTOUR_WINDINGS;
			ContourCount = WindingFingerprintA.Contours.Num();
		}
	}
}

FPreprocessedGlyphGeometry::FPreprocessedGlyphGeometry(const msdfgen::Shape& MsdfgenShape)
{
	Flags = FPreprocessedGlyphGeometryView::FLAG_FULL_GEOMETRY;
	if (MsdfgenShape.inverseYAxis)
	{
		Flags |= FPreprocessedGlyphGeometryView::FLAG_INVERSE_Y_AXIS;
	}
	ContourCount = (int32) MsdfgenShape.contours.size();
	for (int32 ContourIndex = 0; ContourIndex < ContourCount; ++ContourIndex)
	{
		const msdfgen::Contour& MsdfgenContour = MsdfgenShape.contours[ContourIndex];
		if (!MsdfgenContour.edges.empty())
		{
			for (const msdfgen::EdgeHolder& srcEdge : MsdfgenContour.edges)
			{
				const msdfgen::Point2* const MsdfgenPoints = srcEdge->controlPoints();
				uint8 EdgeFlags = (uint8) ((unsigned) srcEdge->color<<4);
				int16 Coordinates[6];
				switch (srcEdge->type())
				{
					case (int) msdfgen::LinearSegment::EDGE_TYPE:
						Coordinates[0] = CompressCoordinate(MsdfgenPoints[0].x);
						Coordinates[1] = CompressCoordinate(MsdfgenPoints[0].y);
						CoordinateData.Append(Coordinates, 2);
						EdgeFlags |= 1u;
						break;
					case (int) msdfgen::QuadraticSegment::EDGE_TYPE:
						Coordinates[0] = CompressCoordinate(MsdfgenPoints[0].x);
						Coordinates[1] = CompressCoordinate(MsdfgenPoints[0].y);
						Coordinates[2] = CompressCoordinate(MsdfgenPoints[1].x);
						Coordinates[3] = CompressCoordinate(MsdfgenPoints[1].y);
						CoordinateData.Append(Coordinates, 4);
						EdgeFlags |= 2u;
						break;
					case (int) msdfgen::CubicSegment::EDGE_TYPE:
						Coordinates[0] = CompressCoordinate(MsdfgenPoints[0].x);
						Coordinates[1] = CompressCoordinate(MsdfgenPoints[0].y);
						Coordinates[2] = CompressCoordinate(MsdfgenPoints[1].x);
						Coordinates[3] = CompressCoordinate(MsdfgenPoints[1].y);
						Coordinates[4] = CompressCoordinate(MsdfgenPoints[2].x);
						Coordinates[5] = CompressCoordinate(MsdfgenPoints[2].y);
						CoordinateData.Append(Coordinates, 6);
						EdgeFlags |= 3u;
						break;
				}
				ContourData.Add(EdgeFlags);
			}
			ContourData.Last() |= FPreprocessedGlyphGeometryView::FLAG_CONTOUR_END;
		}
	}
}

FPreprocessedGlyphGeometryView FPreprocessedGlyphGeometry::View() const
{
	return FPreprocessedGlyphGeometryView(
		Flags,
		ContourCount,
		ContourData.GetData(),
		CoordinateData.GetData(),
		ContourData.Num(),
		CoordinateData.Num()
	);
}

bool FPreprocessedGlyphGeometry::UpdateWindings(msdfgen::Shape& InOutMsdfgenShape) const
{
	if (Flags&FPreprocessedGlyphGeometryView::FLAG_REVERSE_WINDINGS)
	{
		for (msdfgen::Contour& Contour : InOutMsdfgenShape.contours)
		{
			Contour.reverse();
		}
		return true;
	}
	if (!((Flags&FPreprocessedGlyphGeometryView::FLAG_CONTOUR_WINDINGS) && InOutMsdfgenShape.contours.size() == ContourCount))
	{
		return false;
	}
	check(ContourData.Num() == (ContourCount+7)/8);
	for (int32 ContourIndex = 0; ContourIndex < ContourCount; ++ContourIndex)
	{
		if (ContourData[ContourIndex/8]&1u<<(ContourIndex%8))
		{
			InOutMsdfgenShape.contours[ContourIndex].reverse();
		}
	}
	return true;
}

static void ScanlineShape(const msdfgen::Shape& Shape, double Y, TArray<msdfgen::Scanline::Intersection>& OutIntersections)
{
	double X[3];
	int DY[3];
	OutIntersections.Reset();
	for (const msdfgen::Contour& Contour : Shape.contours)
	{
		for (const msdfgen::EdgeHolder& Edge : Contour.edges)
		{
			int N = Edge->scanlineIntersections(X, DY, Y);
			for (int I = 0; I < N; ++I) {
				msdfgen::Scanline::Intersection Intersection = { X[I], DY[I] };
				OutIntersections.Add(Intersection);
			}
		}
	}
	OutIntersections.Sort([](const msdfgen::Scanline::Intersection& A, const msdfgen::Scanline::Intersection& B) { return A.x < B.x; });
}

static bool ScanlineEquivalence(const msdfgen::Shape& A, const msdfgen::Shape& B)
{
	constexpr double VertexYEpsilon = .0001;
	TSet<double> VertY;
	for (const msdfgen::Contour& Contour : A.contours)
	{
		for (const msdfgen::EdgeHolder& Edge : Contour.edges)
		{
			VertY.Add(Edge->controlPoints()[0].y);
		}
	}
	for (const msdfgen::Contour& Contour : B.contours)
	{
		for (const msdfgen::EdgeHolder& Edge : Contour.edges)
		{
			VertY.Add(Edge->controlPoints()[0].y);
		}
	}
	TArray<msdfgen::Scanline::Intersection> AIntersections, BIntersections;
	for (double BaseY : VertY)
	{
		for (int Sign = -1; Sign <= 1; Sign += 2)
		{
			// Test scanline slightly above and below vertex Y.
			const double Y = BaseY+Sign*VertexYEpsilon;
			ScanlineShape(A, Y, AIntersections);
			ScanlineShape(B, Y, BIntersections);
			if (AIntersections.Num() != BIntersections.Num())
			{
				return false;
			}
			for (SIZE_T I = 0; I < AIntersections.Num(); ++I)
			{
				if (AIntersections[I].direction != BIntersections[I].direction)
				{
					return false;
				}
			}
		}
	}
	return true;
}

/** The preprocessed geometries of a font face, as the open FreeType code hands them to the closed */
struct FPreprocessedFontGeometries
{
	TArray<FPreprocessedFontGeometry> Geometries;

#if UE_AUTORTFM
	/** Copied into the closed, so that an abort frees the copy that the closed code stores */
	static constexpr AutoRTFM::EReturnFromOpenMode AutoRTFMReturnFromOpenMode = AutoRTFM::EReturnFromOpenMode::CopyConstructInClosed;
#endif
};

} // namespace Private

void FPreprocessedFontGeometryWriter::AddGlyph(FPreprocessedFontGeometry& FontGeometry, const int32 GlyphIndex, const FPreprocessedGlyphGeometryView& GlyphView)
{
	check(GlyphView.ContourCount >= 0 && GlyphView.ContourDataLength >= 0 && GlyphView.CoordinateDataLength >= 0);
	FPreprocessedFontGeometry::FGlyphHeader GlyphHeader = { };
	GlyphHeader.Flags = GlyphView.Flags;
	GlyphHeader.ContourCount = GlyphView.ContourCount;
	GlyphHeader.ContourDataStart = FontGeometry.ContourData.Num();
	GlyphHeader.ContourDataLength = GlyphView.ContourDataLength;
	GlyphHeader.CoordinateDataStart = FontGeometry.CoordinateData.Num();
	GlyphHeader.CoordinateDataLength = GlyphView.CoordinateDataLength;
	FontGeometry.ContourData.Append(GlyphView.ContourDataPtr, GlyphView.ContourDataLength);
	FontGeometry.CoordinateData.Append(GlyphView.CoordinateDataPtr, GlyphView.CoordinateDataLength);
	FontGeometry.Glyphs.Add(GlyphIndex, GlyphHeader);
}

void FPreprocessedFontGeometryWriter::SetGlobalWindingReversal(FPreprocessedFontGeometry& FontGeometry, bool bGlobalWindingReversal)
{
	FontGeometry.GlobalWindingReversal = bGlobalWindingReversal;
}

SIZE_T FPreprocessedFontGeometryWriter::GetDataSize(const FPreprocessedFontGeometry& FontGeometry)
{
	return sizeof(bool) + (sizeof(int32)+sizeof(FPreprocessedFontGeometry::FGlyphHeader)) * FontGeometry.Glyphs.Num() + FontGeometry.ContourData.NumBytes() + FontGeometry.CoordinateData.NumBytes();
}

bool PreprocessFontGeometry(FPreprocessedFontGeometry& OutPreprocessedFontGeometry, FT_Face InFreeTypeFace)
{
	using Private::FPreprocessedGlyphGeometry;

	// The face is null if FreeType failed to open it (eg, a broken sub-face of a font collection)
	if (!InFreeTypeFace)
	{
		return false;
	}

	int StatNumFullGeometry = 0;
	int StatNumWindings = 0;
	int NumCorrectWindings = 0;
	int NumReverseWindings = 0;
	/** Maps winding directions of each glyph in font:
	 *      +1 = correct winding (and no preprocessing required)
	 *      -1 = reversed winding
	 *       0 = inconsistend winding or unnormalized geometry (individual glyph preprocessing data will be stored) or empty shape
	 */
	TArray<int8> GlyphWindingDirections;
	GlyphWindingDirections.SetNumZeroed(InFreeTypeFace->num_glyphs);
	for (FT_Long GlyphIndex = 0; GlyphIndex < InFreeTypeFace->num_glyphs; ++GlyphIndex)
	{
		// Load glyph into an MSDFgen Shape object
		if (FT_Load_Glyph(InFreeTypeFace, GlyphIndex, FT_LOAD_NO_SCALE))
		{
			continue;
		}
		msdfgen::Shape MsdfgenShape;
		if (msdfgen::readFreetypeOutline(MsdfgenShape, &InFreeTypeFace->glyph->outline, 1))
		{
			continue;
		}
		if (MsdfgenShape.contours.empty())
		{
			continue;
		}

		// Detect reversed or inconsistent contour windings
		bool bPreprocessed = false;
		bool bReversedWindings = false;
		FPreprocessedGlyphGeometry PreprocessedGlyphGeometry;
		FPreprocessedGlyphGeometry::FWindingFingerprint OriginalGlyphWinding(MsdfgenShape);
		MsdfgenShape.orientContours();
		FPreprocessedGlyphGeometry::FWindingFingerprint ResolvedGlyphWinding(MsdfgenShape);
		if (ResolvedGlyphWinding != OriginalGlyphWinding)
		{
			PreprocessedGlyphGeometry = FPreprocessedGlyphGeometry(OriginalGlyphWinding, ResolvedGlyphWinding);
			// Restore MsdfgenShape to its initial state by re-applying contour reversals
			PreprocessedGlyphGeometry.UpdateWindings(MsdfgenShape);
			// If contour windings are fully reversed, do not store individual glyph preprocessing data yet in case this is true for the majority of glyphs
			if (PreprocessedGlyphGeometry.HasAllContoursReversedWindings())
			{
				bReversedWindings = true;
			}
			else // Inconsistent windings case - list of contours to reverse must be stored either way
			{
				bPreprocessed = true;
				++StatNumWindings;
			}
		}

		// Detect self-intersecting geometry and store full geometry of the resolved shape
		FPreprocessedGlyphGeometry::FGeometryFingerprint OriginalGeometry(MsdfgenShape);
		msdfgen::resolveShapeGeometry(MsdfgenShape);
		FPreprocessedGlyphGeometry::FGeometryFingerprint ResolvedGeometry(MsdfgenShape);
		if (ResolvedGeometry != OriginalGeometry)
		{
			/* In many cases, the resolved geometry is slightly different but not in a consequential way.
			 * To save memory, we will do a secondary check by inspecting scanlines near vertices and compare them between resolved and unresolved shape.
			 * If these scanlines are equivalent, it can be assumed the rasterization output will be the same.
			 */
			// Reconstruct unresolved shape
			msdfgen::Shape UnresolvedMsdfgenShape;
			msdfgen::readFreetypeOutline(UnresolvedMsdfgenShape, &InFreeTypeFace->glyph->outline, 1);
			// Apply potential contour winding reversals from previous step
			PreprocessedGlyphGeometry.UpdateWindings(UnresolvedMsdfgenShape);

			if (!Private::ScanlineEquivalence(MsdfgenShape, UnresolvedMsdfgenShape))
			{
				msdfgen::edgeColoringInkTrap(MsdfgenShape, Private::SdfCornerAngleThreshold);
				PreprocessedGlyphGeometry = FPreprocessedGlyphGeometry(MsdfgenShape);
				bPreprocessed = true;
				++StatNumFullGeometry;
			}
		}

		if (bPreprocessed)
		{
			FPreprocessedFontGeometryWriter::AddGlyph(OutPreprocessedFontGeometry, (int32) GlyphIndex, PreprocessedGlyphGeometry.View());
		}
		else
		{
			if (bReversedWindings)
			{
				++NumReverseWindings;
				GlyphWindingDirections[GlyphIndex] = -1;
			}
			else
			{
				++NumCorrectWindings;
				GlyphWindingDirections[GlyphIndex] = 1;
			}
		}
	}

	int8 AtypicalWinding = -1;
	// If at least 2/3 of (non-preprocessed) glyphs have reversed windings, make that the default and mark correctly oriented glyphs as "reversed" to negate this.
	if (NumReverseWindings > 2*NumCorrectWindings)
	{
		FPreprocessedFontGeometryWriter::SetGlobalWindingReversal(OutPreprocessedFontGeometry, true);
		AtypicalWinding = 1;
	}
	// Mark the winding direction deemed as "atypical" with the reversal flag
	const FPreprocessedGlyphGeometryView GlyphWindingReversalView(FPreprocessedGlyphGeometryView::FLAG_REVERSE_WINDINGS, 0, nullptr, nullptr, 0, 0);
	for (int32 GlyphIndex = 0; GlyphIndex < GlyphWindingDirections.Num(); ++GlyphIndex)
	{
		if (GlyphWindingDirections[GlyphIndex] == AtypicalWinding)
		{
			FPreprocessedFontGeometryWriter::AddGlyph(OutPreprocessedFontGeometry, GlyphIndex, GlyphWindingReversalView);
			++StatNumWindings;
		}
	}

	UE_LOGF(LogFontBuild, Log, "Preprocessed geometry for font %s is %d bytes, containing %d paths and %d windings out of %d total glyphs.", InFreeTypeFace->family_name ? InFreeTypeFace->family_name : "<unnamed>", int(FPreprocessedFontGeometryWriter::GetDataSize(OutPreprocessedFontGeometry)), StatNumFullGeometry, StatNumWindings, int(InFreeTypeFace->num_glyphs));

	return true;
}

bool EnsurePreprocessedFontGeometry(FFontFaceDataRef FontFaceData)
{
	if (!IsSdfTextFeatureEnabled() || !FontFaceData->GetPreprocessedFontGeometries().IsEmpty() || !FontFaceData->HasData())
	{
		return false;
	}
	using Private::FPreprocessedFontGeometries;
	FPreprocessedFontGeometries Result = AutoRTFM::Open([&FontFaceData]()
	{
		FScopeLock Lock(&Private::GLibraryLock);
		const TArray<FString> SubFaces = Private::GetAvailableSubFacesInOpen(FontFaceData);
		// The geometries are looked up by FreeType face index, but GetAvailableSubFaces skips sub-faces that fail to open,
		// so take the face count from FreeType itself: a broken sub-face then keeps an empty entry instead of shifting the later ones.
		int32 NumFaces = SubFaces.Num();
		FPreprocessedFontGeometries OpenResult;
		TArray<FPreprocessedFontGeometry>& PreprocessedFontGeometries = OpenResult.Geometries;
		PreprocessedFontGeometries.SetNum(NumFaces);
		for (int32 SubFaceIndex = 0; SubFaceIndex < NumFaces; ++SubFaceIndex)
		{
			const FT_Face Face = Private::OpenFace(FontFaceData, SubFaceIndex);
			if (Face && Face->num_faces > NumFaces)
			{
				NumFaces = int32(Face->num_faces);
				PreprocessedFontGeometries.SetNum(NumFaces);
			}
			PreprocessFontGeometry(PreprocessedFontGeometries[SubFaceIndex], Face);
			if (Face)
			{
				FT_Done_Face(Face);
			}
		}
		return OpenResult;
	});
	FontFaceData->SetPreprocessedFontGeometries(MoveTemp(Result.Geometries));
	return true;
}

} // namespace UE::FontBuild

#endif // WITH_EDITOR && WITH_FREETYPE
