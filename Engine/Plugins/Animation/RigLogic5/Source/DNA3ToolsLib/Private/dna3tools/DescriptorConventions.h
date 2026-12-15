// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include <dna3/DNA.h>

#include <tdm/BasisMap.h>
#include <tdm/CoordSys.h>
#include <tdm/Types.h>

namespace dna3tools {

// The six conventions a legacy descriptor states, in the types the
// fragment's descriptor stores them as.
struct DescriptorConventions {
    dna3::TranslationMeasure translationMeasure;
    dna3::RotationMeasure rotationMeasure;
    tdm::coord_sys coordinateSystem;
    tdm::rot_seq rotationSequence;
    tdm::rot_sign rotationSigns;
    dna3::FaceWinding faceWinding;
};

// Named enumerator by enumerator, never bounded by value or by the Invalid
// sentinel alone, so an appended enumerator cannot slip through.
inline bool translationMeasureKnown(dna3::TranslationMeasure unit) {
    switch (unit) {
    case dna3::TranslationMeasure::CM:
    case dna3::TranslationMeasure::M:
        return true;
    case dna3::TranslationMeasure::Invalid:
        return false;
    }
    return false;
}

inline bool rotationMeasureKnown(dna3::RotationMeasure unit) {
    switch (unit) {
    case dna3::RotationMeasure::Degree:
    case dna3::RotationMeasure::Radian:
        return true;
    case dna3::RotationMeasure::Invalid:
        return false;
    }
    return false;
}

inline bool faceWindingKnown(dna3::FaceWinding winding) {
    switch (winding) {
    case dna3::FaceWinding::CCW:
    case dna3::FaceWinding::CW:
        return true;
    case dna3::FaceWinding::Invalid:
        return false;
    }
    return false;
}

inline bool rotationSignKnown(tdm::rot_dir sign) {
    return sign == tdm::rot_dir::positive || sign == tdm::rot_dir::negative;
}

// The convention a Euler record is read under: tdm scales each angle by its
// sign and the angle helpers read any unit but Degree or Radian as degrees,
// so a pass over rotation records judges all three before any math.
inline bool rotationConventionKnown(dna3::RotationMeasure unit, tdm::rot_seq sequence, const tdm::rot_sign& signs) {
    return rotationMeasureKnown(unit) && tdm::rot_seq_valid(sequence) && rotationSignKnown(signs.x) &&
           rotationSignKnown(signs.y) && rotationSignKnown(signs.z);
}

// A legacy reader hands its stored descriptor values back unchecked, and a
// fragment's descriptor may leave a convention unauthored. A translation or
// rotation unit, rotation sequence, rotation sign or face winding outside
// its enumeration, or axes that span no basis (a repeated axis, a direction
// outside the enumeration), is a convention the data does not use: an
// import refuses it before anything is authored, an export before anything
// is written. The first such field, named as the descriptor spells it;
// nullptr when every field names a value.
inline const char* descriptorConventionUnknown(const DescriptorConventions& conventions) {
    if (!translationMeasureKnown(conventions.translationMeasure)) {
        return "translationMeasure";
    }
    if (!rotationMeasureKnown(conventions.rotationMeasure)) {
        return "rotationMeasure";
    }
    if (!conventions.coordinateSystem.valid<float>()) {
        return "coordinateSystem";
    }
    if (!tdm::rot_seq_valid(conventions.rotationSequence)) {
        return "rotationSequence";
    }
    if (!rotationSignKnown(conventions.rotationSigns.x) || !rotationSignKnown(conventions.rotationSigns.y) ||
        !rotationSignKnown(conventions.rotationSigns.z)) {
        return "rotationSigns";
    }
    if (!faceWindingKnown(conventions.faceWinding)) {
        return "faceWindingOrder";
    }
    return nullptr;
}

}  // namespace dna3tools
