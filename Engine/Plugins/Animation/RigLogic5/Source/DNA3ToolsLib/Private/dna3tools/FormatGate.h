// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include <dna3/Fragment.h>
#include <dna3/views/Descriptor.h>

#include <arrayview/ArrayView.h>

#include <pma/MemoryResource.h>

namespace dna3tools {

// Whether the conversion's units the fragment holds pass the UnitLayout
// gate, judged on the bytes with no dispatcher attached, and hold every
// Required column at its anchor's length, read by offset: the fragment's
// own gate cannot see a unit its schema does not declare, so every entry
// point over a caller's fragment runs this ahead of attaching or reading a
// unit. A unit is the conversion's by its exact (type, version): one of a
// conversion type at another version is no view's to read and its bytes
// are not judged, so it neither hides the unit beside it nor is read as
// it; not resident beside a conversion unit (a streaming backing's cold
// slot) it refuses the gate, as a conversion unit not resident does. The
// walks read through the header and the index table, and a load's gate
// covers them only until the bytes change (a zero-copy load views the
// caller's), so on the bytes as they are the index length is asked ahead
// of the walk that finds the units - false where it does not hold - and
// the header's and the index table's gates ahead of the layout walk; the
// index table's also holds the image to one file version
// (MixedFileVersions).
bool formatUnitsGated(const dna3::Fragment& fragment);

// The same of an image in this host's byte order whose bytes are aligned
// for its header, per partition: each fragment a load of the image opens
// is judged as above, and a conversion unit whose index entry names a
// partition that load opens no fragment for - one without an identity
// record, any of an image the load refuses - is refused, no fragment being
// there to judge it through. True, with no load, for an image holding no
// conversion unit, and for one the header or the index-table gate refuses,
// which has no unit to judge.
bool formatUnitsGated(av::ConstArrayView<char> image, pma::MemoryResource* memRes);

// The gate every entry over a caller's fragment that reads a LOD runs ahead
// of every read but its own: false, reported on stderr under `caller` as
// the refusal of its `verb`, where dna3algo::lodsOf refuses the fragment's
// activity (a descriptor held and not loaded) or where formatUnitsGated
// refuses. The converters evict no descriptor, so past it every activity
// walk of the call reads the descriptor the gate read.
bool conversionGated(const dna3::Fragment& fragment, const char* caller, const char* verb);

}  // namespace dna3tools
