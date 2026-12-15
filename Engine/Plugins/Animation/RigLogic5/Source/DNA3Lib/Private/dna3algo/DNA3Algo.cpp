// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "dna3algo/DNA3Algo.h"
#include "dna3algo/Selection.h"
#include "dna3algo/Types.h"

#include "dna3/version/Version.h"

namespace dna3algo {

// dna3algo ships from the DNA3 repo and versions with it.
const char* versionString() {
    return DNA3_VERSION_STRING;
}

const char* statusName(Status status) {
    switch (status) {
    case Status::Ok:
        return "Ok";
    case Status::NullArgument:
        return "NullArgument";
    case Status::Cancelled:
        return "Cancelled";
    case Status::Incomplete:
        return "Incomplete";
    case Status::ImmutableBacking:
        return "ImmutableBacking";
    case Status::InvalidTarget:
        return "InvalidTarget";
    case Status::InvalidRotationSequence:
        return "InvalidRotationSequence";
    case Status::EmptySelection:
        return "EmptySelection";
    case Status::InvalidSource:
        return "InvalidSource";
    case Status::InvalidDeltaRow:
        return "InvalidDeltaRow";
    case Status::ValidationFailed:
        return "ValidationFailed";
    case Status::PipelineRefused:
        return "PipelineRefused";
    case Status::SwapFailed:
        return "SwapFailed";
    case Status::InvalidConfig:
        return "InvalidConfig";
    case Status::CommitFailed:
        return "CommitFailed";
    case Status::ResizeFailed:
        return "ResizeFailed";
    case Status::PredicateRefused:
        return "PredicateRefused";
    case Status::UnknownUnit:
        return "UnknownUnit";
    case Status::DependencyOperationRefused:
        return "DependencyOperationRefused";
    case Status::GUIToRawRunRefused:
        return "GUIToRawRunRefused";
    case Status::EndpointUndecided:
        return "EndpointUndecided";
    case Status::FollowerCorrespondence:
        return "FollowerCorrespondence";
    case Status::DoubleTransform:
        return "DoubleTransform";
    case Status::FollowerCycle:
        return "FollowerCycle";
    case Status::MemberNotHeld:
        return "MemberNotHeld";
    case Status::InactiveAtLOD:
        return "InactiveAtLOD";
    case Status::CorrectiveChainBroken:
        return "CorrectiveChainBroken";
    case Status::Unrepresentable:
        return "Unrepresentable";
    case Status::Count:
        break;
    }
    return "InvalidStatus";
}

}  // namespace dna3algo
