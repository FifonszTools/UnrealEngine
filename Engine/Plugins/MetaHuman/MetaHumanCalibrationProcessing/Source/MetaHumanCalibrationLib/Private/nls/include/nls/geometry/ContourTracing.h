// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

// Border following on a binary image -- a self-contained replacement for cv::findContours.
//
// Implements Suzuki & Abe, "Topological Structural Analysis of Digitized Binary Images by Border
// Following" (CVGIP 1985), which is the algorithm cv::findContours implements. The neighbour
// ordering, the scan order and the border start directions match OpenCV's, so for the modes
// supported here the emitted point sequences are IDENTICAL to cv::findContours, not merely
// equivalent.
//
// FindContours also takes a foreground threshold, which cv::findContours does not. It is an
// extension beyond the mirror rather than a divergence in it -- the default reproduces OpenCV's
// "any non-zero pixel is foreground" exactly. See @p foregroundThreshold below.

#include <carbon/Common.h>
#include <geo/Math.h>

#include <cstdint>
#include <vector>

CARBON_NAMESPACE_BEGIN(TITAN_NAMESPACE)

//! Which borders to return. Mirrors cv::RetrievalModes.
enum class ContourRetrievalMode
{
    //! Outermost borders only, discarding holes and anything nested inside them. cv::RETR_EXTERNAL.
    External
};

//! How much of each border to keep. Mirrors cv::ContourApproximationModes.
enum class ContourApproximation
{
    //! Every border pixel, in traversal order. cv::CHAIN_APPROX_NONE.
    None
};

/**
 * Trace the borders of a binary image.
 *
 * @param image      Row-major 8-bit image, binarized against @p foregroundThreshold. A caller that
 *                   genuinely needs to own a 2D 8-bit buffer (rather than threshold one in place
 *                   through this API) should use the row-major dense Eigen idiom:
 *
 *                       Eigen::Matrix<uint8_t, -1, -1, Eigen::RowMajor> bin(height, width);
 *                       bin(y, x) = ...;
 *                       FindContours(bin.data(), width, height, int(bin.outerStride()), ...);
 *
 *                   outerStride() rather than cols(): the two agree for a plain dense matrix like
 *                   this one, but diverge for a Map, a block expression or padded storage, and it is
 *                   the pitch rather than the column count that this function wants. The RowMajor is
 *                   load-bearing, though. outerStride() is the distance between consecutive OUTER
 *                   entries, which is the row pitch only while rows are the outer dimension: for a
 *                   column-major matrix -- Eigen's default, and what a plain
 *                   Eigen::Matrix<uint8_t, -1, -1> gives you -- it is the column pitch, i.e. the row
 *                   count, and describes an image this function was never handed. Nothing here
 *                   catches that: such a value is normally >= width, so it passes the @p rowStride
 *                   check below and is simply believed.
 *
 *                   Must hold at least S * (height - 1) + width bytes, where S is the effective
 *                   row stride: @p rowStride, or @p width when @p rowStride is 0.
 * @param width      Image width in pixels; must be > 0.
 * @param height     Image height in pixels; must be > 0.
 * @param rowStride  Distance between the start of consecutive rows in bytes -- equivalently in
 *                   pixels, the image being 8-bit. Pass 0 for tightly packed rows, which is
 *                   equivalent to passing @p width. Any other value below @p width, negative ones
 *                   included, would make consecutive rows overlap or run backwards and is rejected
 *                   rather than used.
 * @param mode       Which borders to keep.
 * @param approx     How much of each border to keep.
 * @param outContours Receives one point sequence per retained border, each in traversal order and
 *                    in the caller's image coordinates. Contours come back in REVERSE raster-scan
 *                    discovery order, which is the order cv::findContours produces. Cleared on entry,
 *                    before any argument is validated, so a rejected call leaves it empty rather than
 *                    holding whatever a previous call put there.
 * @param foregroundThreshold  Pixels >= this are foreground. Must be >= 1: a threshold of 0 would
 *                    make the test true for every pixel value, leaving no background at all, and is
 *                    rejected rather than traced. The default of 1 is exactly OpenCV's "any non-zero
 *                    value is foreground".
 *                    Pass a higher value to binarize a non-binary image without staging a thresholded
 *                    copy of it first.
 * @returns false if the arguments are invalid, which means any of: a null @p image; a @p width or
 *          @p height that is not positive; an image too large for the tracer's index space; a
 *          @p rowStride below @p width once 0 has been read as @p width; a @p foregroundThreshold of
 *          0; a @p mode or @p approx the tracer does not implement. Every one of those is decided
 *          before a single pixel is read and before anything is allocated, so an argument that is
 *          rejected is rejected without the image buffer being touched at all. An image with no
 *          foreground is not an error: it yields an empty @p outContours and returns true. Allocation
 *          failure propagates as an exception rather than as false.
 */
bool FindContours(const uint8_t* image,
                  int width,
                  int height,
                  int rowStride,
                  ContourRetrievalMode mode,
                  ContourApproximation approx,
                  std::vector<std::vector<Eigen::Vector2i>>& outContours,
                  uint8_t foregroundThreshold = 1);

CARBON_NAMESPACE_END(TITAN_NAMESPACE)
