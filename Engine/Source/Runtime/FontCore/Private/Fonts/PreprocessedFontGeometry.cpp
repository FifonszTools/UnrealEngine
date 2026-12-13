// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Fonts/PreprocessedFontGeometry.h"

#if PLATFORM_MAC
#include "TargetConditionals.h"
#endif

#define MSDFGEN_PARENT_NAMESPACE SlateMsdfgen
#if !WITH_FREETYPE
#define MSDFGEN_NO_FREETYPE
#endif
#include "ThirdParty/msdfgen/msdfgen.h"

namespace UE
{
namespace FontCore
{

using namespace SlateMsdfgen;

static double DecompressCoordinate(int16 CompressedValue)
{
	return (double) CompressedValue;
}

static msdfgen::Point2 DecompressPoint(const int16* Coordinates)
{
	return msdfgen::Point2(DecompressCoordinate(Coordinates[0]), DecompressCoordinate(Coordinates[1]));
}

bool FPreprocessedGlyphGeometryView::UpdateGeometry(msdfgen::Shape& OutMsdfgenShape) const
{
	const bool bIsFullGeometry = (Flags & FLAG_FULL_GEOMETRY);
	if (!bIsFullGeometry)
	{
		return false;
	}

	check(!(Flags&(FLAG_REVERSE_WINDINGS|FLAG_CONTOUR_WINDINGS)));
	OutMsdfgenShape.inverseYAxis = (Flags&FLAG_INVERSE_Y_AXIS) != 0;
	OutMsdfgenShape.contours.clear();
	OutMsdfgenShape.contours.resize(ContourCount);
	const uint8* CurEdgePtr = ContourDataPtr;
	const int16* CurCoordinatePtr = CoordinateDataPtr;
	const uint8* const EdgeEndPtr = ContourDataPtr+ContourDataLength;
	const int16* const CoordinateEndPtr = CoordinateDataPtr+CoordinateDataLength;
	for (int32 ContourIndex = 0; ContourIndex < ContourCount; ++ContourIndex)
	{
		const int16* const InitialContourCoordinate = CurCoordinatePtr;
		msdfgen::Contour& OutContour = OutMsdfgenShape.contours[ContourIndex];
		msdfgen::Point2 DummyLastPoint;
		msdfgen::Point2* LastPointPtr = &DummyLastPoint;
		OutContour.edges.clear();
		bool ContourEnd = false;
		while (!ContourEnd)
		{
			checkSlow(CurEdgePtr < EdgeEndPtr);
			// Extract bits 4 through 6 as edge color (see the contour data format at ContourDataPtr)
			msdfgen::EdgeColor edgeColor = msdfgen::EdgeColor(*CurEdgePtr>>4&0x07u);
			// The two least significant bits represent the number of control points in edge segment
			switch (*CurEdgePtr&0x03u) {
				case 1u:
					{
						checkSlow(CurCoordinatePtr+2 <= CoordinateEndPtr);
						// New msdfgen::LinearSegment will be freed by msdfgen::EdgeHolder which is implicitly constructed in the following statement
						msdfgen::LinearSegment* edgeSegment = new msdfgen::LinearSegment(
							*LastPointPtr = DecompressPoint(CurCoordinatePtr),
							msdfgen::Point2(),
							edgeColor
						);
						OutContour.addEdge(edgeSegment);
						LastPointPtr = &edgeSegment->p[1];
						CurCoordinatePtr += 2;
						break;
					}
				case 2u:
					{
						checkSlow(CurCoordinatePtr+4 <= CoordinateEndPtr);
						// New msdfgen::QuadraticSegment will be freed by msdfgen::EdgeHolder which is implicitly constructed in the following statement
						msdfgen::QuadraticSegment* edgeSegment = new msdfgen::QuadraticSegment(
							*LastPointPtr = DecompressPoint(CurCoordinatePtr),
							DecompressPoint(CurCoordinatePtr + 2),
							msdfgen::Point2(),
							edgeColor
						);
						OutContour.addEdge(edgeSegment);
						LastPointPtr = &edgeSegment->p[2];
						CurCoordinatePtr += 4;
						break;
					}
				case 3u:
					{
						checkSlow(CurCoordinatePtr+6 <= CoordinateEndPtr);
						// New msdfgen::CubicSegment will be freed by msdfgen::EdgeHolder which is implicitly constructed in the following statement
						msdfgen::CubicSegment* edgeSegment = new msdfgen::CubicSegment(
							*LastPointPtr = DecompressPoint(CurCoordinatePtr),
							DecompressPoint(CurCoordinatePtr + 2),
							DecompressPoint(CurCoordinatePtr + 4),
							msdfgen::Point2(),
							edgeColor
						);
						OutContour.addEdge(edgeSegment);
						LastPointPtr = &edgeSegment->p[3];
						CurCoordinatePtr += 6;
						break;
					}
			}
			ContourEnd = (*CurEdgePtr&FLAG_CONTOUR_END) != 0;
			++CurEdgePtr;
		}
		if (InitialContourCoordinate < CurCoordinatePtr)
		{
			*LastPointPtr = DecompressPoint(InitialContourCoordinate);
		}
	}
	return CurEdgePtr == EdgeEndPtr && CurCoordinatePtr == CoordinateEndPtr;
}

bool FPreprocessedGlyphGeometryView::UpdateWindings(msdfgen::Shape& InOutMsdfgenShape) const
{
	if (Flags&FLAG_REVERSE_WINDINGS)
	{
		check(!(Flags&(FLAG_CONTOUR_WINDINGS|FLAG_FULL_GEOMETRY)));
		for (msdfgen::Contour& Contour : InOutMsdfgenShape.contours)
		{
			Contour.reverse();
		}
		return true;
	}
	if (!((Flags&FLAG_CONTOUR_WINDINGS) && InOutMsdfgenShape.contours.size() == ContourCount))
	{
		return false;
	}
	check(!(Flags&(FLAG_REVERSE_WINDINGS|FLAG_FULL_GEOMETRY)));
	check(ContourDataLength == (ContourCount+7)/8);
	int32 ContourIndex = 0;
	const uint8* CurContourBits = ContourDataPtr;
	const uint8* const ContourBitsEnd = ContourDataPtr+ContourDataLength;
	while (ContourIndex < ContourCount && CurContourBits < ContourBitsEnd)
	{
		for (int32 Bit = 0; Bit < 8 && ContourIndex < ContourCount; ++Bit, ++ContourIndex)
		{
			if (*CurContourBits&1u<<Bit)
			{
				InOutMsdfgenShape.contours[ContourIndex].reverse();
			}
		}
		++CurContourBits;
	}
	check(CurContourBits == ContourBitsEnd);
	return ContourIndex == ContourCount;
}

FPreprocessedGlyphGeometryView FPreprocessedFontGeometry::ViewGlyph(const int32 GlyphIndex) const
{
	if (const FGlyphHeader* GlyphHeader = Glyphs.Find(GlyphIndex))
	{
		uint8 GlyphFlags = GlyphHeader->Flags;
		if (GlobalWindingReversal && !(GlyphFlags&~FPreprocessedGlyphGeometryView::FLAG_REVERSE_WINDINGS&0xffu))
		{
			GlyphFlags ^= FPreprocessedGlyphGeometryView::FLAG_REVERSE_WINDINGS;
		}
		return FPreprocessedGlyphGeometryView(
			GlyphFlags,
			GlyphHeader->ContourCount,
			ContourData.GetData()+GlyphHeader->ContourDataStart,
			CoordinateData.GetData()+GlyphHeader->CoordinateDataStart,
			GlyphHeader->ContourDataLength,
			GlyphHeader->CoordinateDataLength
		);
	}
	return FPreprocessedGlyphGeometryView(
		GlobalWindingReversal ? FPreprocessedGlyphGeometryView::FLAG_REVERSE_WINDINGS : 0,
		0,
		nullptr,
		nullptr,
		0,
		0
	);
}

SIZE_T FPreprocessedFontGeometry::GetAllocatedSize() const
{
	return Glyphs.GetAllocatedSize() + ContourData.GetAllocatedSize() + CoordinateData.GetAllocatedSize();
}

FArchive &operator<<(FArchive &Ar, FPreprocessedFontGeometry &FontGeometry)
{
	return Ar
		<< FontGeometry.GlobalWindingReversal
		<< FontGeometry.Glyphs
		<< FontGeometry.ContourData
		<< FontGeometry.CoordinateData;
}

} // namespace FontCore
} // namespace UE
