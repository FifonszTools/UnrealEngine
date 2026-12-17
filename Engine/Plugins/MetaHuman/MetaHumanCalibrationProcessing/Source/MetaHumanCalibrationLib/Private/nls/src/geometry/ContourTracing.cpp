// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include <nls/geometry/ContourTracing.h>

#include <algorithm>
#include <cstdlib>

CARBON_NAMESPACE_BEGIN(TITAN_NAMESPACE)

namespace
{

/**
 * Suzuki-Abe working state over a zero-padded label image.
 *
 * The label image holds 0 for background, 1 for an unvisited foreground pixel, and +/-borderID for a
 * pixel already assigned to that border (negative meaning "the pixel to the east is background").
 * The one-pixel border of zeros makes the image frame the outermost border and removes every bounds
 * check from the inner traversal -- the same trick OpenCV plays with copyMakeBorder.
 *
 * It costs 4 * (width + 2) * (height + 2) bytes, so ~35 MB for a 4096x2160 mask. int32_t is not
 * over-wide: one label is consumed per border found, and a large salt-and-pepper image has millions
 * of them, so a 16-bit label would wrap and corrupt the parent bookkeeping below.
 */
class BorderFollower
{
public:
    BorderFollower(const uint8_t* image, int width, int height, int rowStride, uint8_t foregroundThreshold)
        : m_width(width)
        , m_height(height)
        , m_paddedWidth(width + 2)
    {
        m_labels.assign(static_cast<size_t>(m_paddedWidth) * (static_cast<size_t>(height) + 2), 0);
        for (int y = 0; y < height; ++y)
        {
            const uint8_t* src = image + static_cast<ptrdiff_t>(y) * static_cast<ptrdiff_t>(rowStride);
            int32_t* dst = &m_labels[(static_cast<size_t>(y) + 1) * static_cast<size_t>(m_paddedWidth) + 1];
            for (int x = 0; x < width; ++x)
            {
                // This pass has to visit every pixel, so applying the caller's threshold here
                // costs nothing and spares a full-size thresholded copy of the image. A
                // threshold of 1 is exactly the "!= 0" test OpenCV applies.
                dst[x] = (src[x] >= foregroundThreshold) ? 1 : 0;
            }
        }

        // Neighbour offsets, index 0 = east and increasing counterclockwise. Matches OpenCV's
        // CV_INIT_3X3_DELTAS ordering exactly.
        m_deltas[0] = 1;
        m_deltas[1] = -m_paddedWidth + 1;
        m_deltas[2] = -m_paddedWidth;
        m_deltas[3] = -m_paddedWidth - 1;
        m_deltas[4] = -1;
        m_deltas[5] = m_paddedWidth - 1;
        m_deltas[6] = m_paddedWidth;
        m_deltas[7] = m_paddedWidth + 1;

        // Border 1 is the image frame, which Suzuki-Abe treats as a hole border and its own parent.
        m_isHole.assign(2, true);
        m_parent.assign(2, 1);
    }

    void Run(ContourRetrievalMode mode, std::vector<std::vector<Eigen::Vector2i>>& outContours)
    {
        // Suzuki-Abe calls these NBD and LNBD, if you are reading the paper alongside this.
        int32_t borderID = 1;            // the frame is border 1; every border found takes the next id

        for (int ii = 1; ii <= m_height; ++ii)
        {
            // The last border id the scan MET on this row -- not borderID - 1, and not carried over
            // from the previous row. It restarts at the frame's id because every row begins adjacent
            // to the frame, and the parent rule below reads it as the border the new one sits inside.
            int32_t lastBorderID = 1;
            int32_t previousValue = 0;   // the zero pad column west of the first pixel

            for (int jj = 1; jj <= m_width; ++jj)
            {
                const int index = ii * m_paddedWidth + jj;
                const int32_t value = m_labels[index];

                bool isHole = false;
                int startDirection = 0;
                bool isBorderStart = false;

                if ((value == 1) && (previousValue == 0))
                {
                    // Outer border start: search clockwise from the west neighbour.
                    isBorderStart = true;
                    startDirection = 4;
                }
                else if ((value >= 1) && (m_labels[index + 1] == 0))
                {
                    // Hole border start: search clockwise from the east neighbour.
                    isBorderStart = true;
                    isHole = true;
                    startDirection = 0;
                    if (value > 1)
                    {
                        // Feeds the parent lookup just below, for this very border, so this cannot
                        // be folded into the lastBorderID update at the end of the loop body.
                        lastBorderID = value;
                    }
                }

                if (isBorderStart)
                {
                    ++borderID;

                    // Suzuki-Abe's parent table, against the last border encountered on this row.
                    const bool prevWasHole = m_isHole[static_cast<size_t>(lastBorderID)];
                    const int32_t prevParent = m_parent[static_cast<size_t>(lastBorderID)];
                    const int32_t parent = (isHole == prevWasHole) ? prevParent : lastBorderID;

                    m_isHole.push_back(isHole);
                    m_parent.push_back(parent);

                    // RETR_EXTERNAL keeps outer borders whose parent is the frame, which excludes
                    // both holes and any component nested inside one. The test is decidable before
                    // the border is followed, so a border that will be discarded is followed for its
                    // labelling side effect alone and never materializes its points.
                    const bool keep = (mode == ContourRetrievalMode::External) && !isHole && (parent == 1);
                    Trace(index, startDirection, borderID, keep ? &outContours.emplace_back() : nullptr);
                }

                // Advance lastBorderID, mirroring OpenCV's `prev & -2`: remember any label that is
                // neither background nor an unvisited pixel. Re-read rather than reusing `value`,
                // because Trace may just have relabelled this pixel.
                const int32_t labelled = m_labels[index];
                if ((labelled != 0) && (labelled != 1))
                {
                    lastBorderID = std::abs(labelled);
                }
                previousValue = labelled;
            }
        }

        // OpenCV prepends each new contour to its parent's child list (cvInsertNodeIntoTree), so
        // the sequence it hands back runs opposite to raster-scan discovery. Match it, so this is a
        // drop-in for cv::findContours rather than merely an equivalent set of borders.
        //
        // A flat reverse is enough only because every border External retains has the frame as its
        // parent, which makes them all siblings in a single child list. A mode that also returned
        // holes or nested components would have to walk the tree instead.
        std::reverse(outContours.begin(), outContours.end());
    }

private:
    Eigen::Vector2i ToImage(int index) const
    {
        // Undo the one-pixel pad so coordinates land in the caller's image space, as OpenCV does
        // with its Point(-1, -1) offset.
        return Eigen::Vector2i(index % m_paddedWidth - 1, index / m_paddedWidth - 1);
    }

    /**
     * Steps (3.1) - (3.5) of the algorithm, following one border and labelling it with @p borderID.
     *
     * @param points  Receives the border's pixels in traversal order, or null to label the border
     *                without emitting it -- which is what every border the retrieval mode discards
     *                wants, and what keeps their coordinates from being built and thrown away.
     */
    void Trace(int startIndex, int startDirection, int32_t borderID, std::vector<Eigen::Vector2i>* points)
    {
        // (3.1) Sweep clockwise from the start direction for the first foreground neighbour.
        int direction = startDirection;
        int firstIndex = -1;
        for (int step = 0; step < 8; ++step)
        {
            direction = (direction + 7) & 7;
            const int candidate = startIndex + m_deltas[direction];
            if (m_labels[candidate] != 0)
            {
                firstIndex = candidate;
                break;
            }
        }

        if (firstIndex < 0)
        {
            // Isolated pixel: it is its own border and its east neighbour is background. Only ever
            // reached with a label of 1, since a pixel labelled by an earlier border necessarily has
            // a foreground neighbour, so this cannot clobber another border's label.
            m_labels[startIndex] = -borderID;
            if (points != nullptr)
            {
                points->push_back(ToImage(startIndex));
            }
            return;
        }

        int currentIndex = startIndex;
        Eigen::Vector2i current = ToImage(startIndex);

        // Unbounded, but it cannot spin: the walk's state is (pixel, direction back to the previous
        // pixel), the state space is finite, and the step is injective -- "rotate counterclockwise to
        // the first foreground neighbour" inverts to "rotate clockwise" -- so every orbit is a pure
        // cycle rather than a rho, and the walk must come back to the state it started in. (3.5)
        // below detects that one step early.
        //
        // A rho is the letter's shape: a tail running into a loop that does not contain the start.
        // It has to be excluded because (3.5) only ever tests for the start state, so a walk that
        // settled into some later loop would circle it forever. Injectivity is what excludes it --
        // where a tail joins a loop, one state would have two predecessors.
        //
        // Two properties this depends on, which an edit here must preserve: the one-pixel zero pad
        // keeps the walk inside the image, because a candidate outside it always reads 0; and no
        // label is ever written as 0 (borderID >= 2), so the foreground set the sweep tests cannot
        // change part way through a trace.
        for (;;)
        {
            // (3.3) Sweep counterclockwise from just past the previous pixel.
            bool eastExaminedAndBackground = false;
            int found = direction;
            int nextIndex = -1;
            for (int step = 0; step < 8; ++step)
            {
                found = (found + 1) & 7;
                const int candidate = currentIndex + m_deltas[found];
                if (m_labels[candidate] != 0)
                {
                    nextIndex = candidate;
                    break;
                }
                if (found == 0)
                {
                    eastExaminedAndBackground = true;
                }
            }

            // We only ever arrive at a pixel from a foreground neighbour, so the sweep always finds
            // one. Asserted because the alternative is an out-of-bounds read on the next iteration.
            CARBON_ASSERT(nextIndex >= 0, "border following must always find a foreground neighbour");

            // (3.4) Label the pixel, marking it negative when the border closes to its east.
            if (eastExaminedAndBackground)
            {
                m_labels[currentIndex] = -borderID;
            }
            else if (m_labels[currentIndex] == 1)
            {
                m_labels[currentIndex] = borderID;
            }

            if (points != nullptr)
            {
                points->push_back(current);
            }

            // (3.5) Stop once the traversal returns to the first edge it walked.
            if ((nextIndex == startIndex) && (currentIndex == firstIndex))
            {
                return;
            }

            // The new current pixel is the one just found; the direction back to where we came from
            // is the opposite of the one we arrived on. Stepping the coordinate alongside the index
            // keeps ToImage's two divisions out of the per-point path.
            currentIndex = nextIndex;
            current += Eigen::Vector2i(kDeltaX[found], kDeltaY[found]);
            direction = (found + 4) & 7;
        }
    }

    //! Column and row components of m_deltas, in the same neighbour order.
    static constexpr int kDeltaX[8] = { 1, 1, 0, -1, -1, -1, 0, 1 };
    static constexpr int kDeltaY[8] = { 0, -1, -1, -1, 0, 1, 1, 1 };

    int m_width = 0;
    int m_height = 0;
    int m_paddedWidth = 0;
    std::vector<int32_t> m_labels;
    int m_deltas[8] = {};
    std::vector<bool> m_isHole;
    std::vector<int32_t> m_parent;
};

} // namespace

bool FindContours(const uint8_t* image,
                  int width,
                  int height,
                  int rowStride,
                  ContourRetrievalMode mode,
                  ContourApproximation approx,
                  std::vector<std::vector<Eigen::Vector2i>>& outContours,
                  uint8_t foregroundThreshold)
{
    outContours.clear();

    if ((image == nullptr) || (width <= 0) || (height <= 0))
    {
        return false;
    }
    // Every index inside BorderFollower is an int, so the padded label image has to fit that space.
    if ((static_cast<int64_t>(width) + 2) * (static_cast<int64_t>(height) + 2) > INT32_MAX)
    {
        return false;
    }
    if (rowStride == 0)
    {
        rowStride = width;
    }
    if (rowStride < width)
    {
        return false;
    }
    if (foregroundThreshold == 0)
    {
        return false;
    }
    // Only one value of each is defined today; the parameters exist so callers read as
    // cv::findContours calls do and so additional modes can be added without a signature change.
    // Both are checked, so a mode added to the enum but not to Run fails loudly rather than
    // silently returning no contours.
    if ((mode != ContourRetrievalMode::External) || (approx != ContourApproximation::None))
    {
        return false;
    }

    BorderFollower follower(image, width, height, rowStride, foregroundThreshold);
    follower.Run(mode, outContours);
    return true;
}

CARBON_NAMESPACE_END(TITAN_NAMESPACE)
