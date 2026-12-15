// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "dna3/Types.h"

namespace dna3 {

const char* statusName(Status status) {
    switch (status) {
    case Status::Ok:
        return "Ok";
    case Status::InvalidHeader:
        return "InvalidHeader";
    case Status::CorruptManifest:
        return "CorruptManifest";
    case Status::LoadFailed:
        return "LoadFailed";
    case Status::Collision:
        return "Collision";
    case Status::NullArgument:
        return "NullArgument";
    case Status::UnitNotFound:
        return "UnitNotFound";
    case Status::ConversionFailed:
        return "ConversionFailed";
    case Status::SaveFailed:
        return "SaveFailed";
    case Status::UnitNotResident:
        return "UnitNotResident";
    case Status::NotSinglePartition:
        return "NotSinglePartition";
    case Status::InvalidSavePolicy:
        return "InvalidSavePolicy";
    case Status::IncompatibleDatabase:
        return "IncompatibleDatabase";
    case Status::ImmutableBacking:
        return "ImmutableBacking";
    case Status::RemapFailed:
        return "RemapFailed";
    case Status::UnknownUnit:
        return "UnknownUnit";
    case Status::CorruptUnit:
        return "CorruptUnit";
    case Status::Cancelled:
        return "Cancelled";
    case Status::OrdinalCounterBehind:
        return "OrdinalCounterBehind";
    case Status::Unaddressable:
        return "Unaddressable";
    case Status::PaddingNotZero:
        return "PaddingNotZero";
    case Status::NewerFileVersion:
        return "NewerFileVersion";
    case Status::MixedFileVersions:
        return "MixedFileVersions";
    case Status::OlderFileVersion:
        return "OlderFileVersion";
    case Status::ConvertRequired:
        return "ConvertRequired";
    case Status::Count:
        break;
    }
    return "Unknown";
}

}  // namespace dna3
