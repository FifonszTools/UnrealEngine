// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

// n2io::EnumOf descriptions of the dna3 / tdm wire enums - the single source of
// every wire enum's labels (introspection's onFieldEnum, diagnostics, dumps,
// bindings). One hand-spelled specialization per enum; TestSchemaConformance
// fails on any wire enum without one. Values are spelled through the
// enumerators, never literals, so a renumbering keeps the descriptors true.
// The walks detect a description by SFINAE, so every header that
// instantiates a walk over the wire enums includes this one: without it an
// enum walks as an opaque leaf, with no onFieldEnum, another instantiation
// of one template and another fingerprint.

#ifndef DNA3_EXTENSION_AUTHOR
    #error "<dna3/EnumReflect.h> is for extension AUTHORS only. Link the DNA3::extension_api CMake target to opt in."
#endif

#include "dna3/DNA.h"
#include "dna3/Introspect.h"
#include "dna3/Types.h"

#include <tdm/Types.h>

#include <cstddef>
#include <cstdint>
#include <type_traits>

namespace n2io {

template<>
struct EnumOf<dna3::TranslationMeasure> {
    static constexpr const char* name() {
        return "TranslationMeasure";
    }
    static const EnumEntry* entries(std::uint32_t& length) {
        static const EnumEntry list[] = {
            {"Invalid", reflect::enumValue(dna3::TranslationMeasure::Invalid)},
            {"CM", reflect::enumValue(dna3::TranslationMeasure::CM)},
            {"M", reflect::enumValue(dna3::TranslationMeasure::M)},
        };
        length = static_cast<std::uint32_t>(sizeof(list) / sizeof(list[0]));
        return list;
    }
};

template<>
struct EnumOf<dna3::RotationMeasure> {
    static constexpr const char* name() {
        return "RotationMeasure";
    }
    static const EnumEntry* entries(std::uint32_t& length) {
        static const EnumEntry list[] = {
            {"Invalid", reflect::enumValue(dna3::RotationMeasure::Invalid)},
            {"Degree", reflect::enumValue(dna3::RotationMeasure::Degree)},
            {"Radian", reflect::enumValue(dna3::RotationMeasure::Radian)},
        };
        length = static_cast<std::uint32_t>(sizeof(list) / sizeof(list[0]));
        return list;
    }
};

template<>
struct EnumOf<dna3::FaceWinding> {
    static constexpr const char* name() {
        return "FaceWinding";
    }
    static const EnumEntry* entries(std::uint32_t& length) {
        static const EnumEntry list[] = {
            {"Invalid", reflect::enumValue(dna3::FaceWinding::Invalid)},
            {"CCW", reflect::enumValue(dna3::FaceWinding::CCW)},
            {"CW", reflect::enumValue(dna3::FaceWinding::CW)},
        };
        length = static_cast<std::uint32_t>(sizeof(list) / sizeof(list[0]));
        return list;
    }
};

template<>
struct EnumOf<dna3::JointAttribute> {
    static constexpr const char* name() {
        return "JointAttribute";
    }
    static const EnumEntry* entries(std::uint32_t& length) {
        static const EnumEntry list[] = {
            {"Invalid", reflect::enumValue(dna3::JointAttribute::Invalid)},
            {"TranslationX", reflect::enumValue(dna3::JointAttribute::TranslationX)},
            {"TranslationY", reflect::enumValue(dna3::JointAttribute::TranslationY)},
            {"TranslationZ", reflect::enumValue(dna3::JointAttribute::TranslationZ)},
            {"EulerX", reflect::enumValue(dna3::JointAttribute::EulerX)},
            {"EulerY", reflect::enumValue(dna3::JointAttribute::EulerY)},
            {"EulerZ", reflect::enumValue(dna3::JointAttribute::EulerZ)},
            {"QuaternionX", reflect::enumValue(dna3::JointAttribute::QuaternionX)},
            {"QuaternionY", reflect::enumValue(dna3::JointAttribute::QuaternionY)},
            {"QuaternionZ", reflect::enumValue(dna3::JointAttribute::QuaternionZ)},
            {"QuaternionW", reflect::enumValue(dna3::JointAttribute::QuaternionW)},
            {"ScaleX", reflect::enumValue(dna3::JointAttribute::ScaleX)},
            {"ScaleY", reflect::enumValue(dna3::JointAttribute::ScaleY)},
            {"ScaleZ", reflect::enumValue(dna3::JointAttribute::ScaleZ)},
        };
        length = static_cast<std::uint32_t>(sizeof(list) / sizeof(list[0]));
        return list;
    }
};

template<>
struct EnumOf<dna3::ExpressionType> {
    static constexpr const char* name() {
        return "ExpressionType";
    }
    static const EnumEntry* entries(std::uint32_t& length) {
        static const EnumEntry list[] = {
            {"Invalid", reflect::enumValue(dna3::ExpressionType::Invalid)},
            {"Authored", reflect::enumValue(dna3::ExpressionType::Authored)},
            {"Computed", reflect::enumValue(dna3::ExpressionType::Computed)},
        };
        length = static_cast<std::uint32_t>(sizeof(list) / sizeof(list[0]));
        return list;
    }
};

template<>
struct EnumOf<dna3::ExpressionFunctionType> {
    static constexpr const char* name() {
        return "ExpressionFunctionType";
    }
    static const EnumEntry* entries(std::uint32_t& length) {
        static const EnumEntry list[] = {
            {"Invalid", reflect::enumValue(dna3::ExpressionFunctionType::Invalid)},
            {"Combine", reflect::enumValue(dna3::ExpressionFunctionType::Combine)},
            {"Split", reflect::enumValue(dna3::ExpressionFunctionType::Split)},
        };
        length = static_cast<std::uint32_t>(sizeof(list) / sizeof(list[0]));
        return list;
    }
};

template<>
struct EnumOf<dna3::DeformationType> {
    static constexpr const char* name() {
        return "DeformationType";
    }
    static const EnumEntry* entries(std::uint32_t& length) {
        static const EnumEntry list[] = {
            {"Invalid", reflect::enumValue(dna3::DeformationType::Invalid)},
            {"JointsOnly", reflect::enumValue(dna3::DeformationType::JointsOnly)},
            {"BlendShapesOnly", reflect::enumValue(dna3::DeformationType::BlendShapesOnly)},
            {"JointsAndBlendShapes", reflect::enumValue(dna3::DeformationType::JointsAndBlendShapes)},
        };
        length = static_cast<std::uint32_t>(sizeof(list) / sizeof(list[0]));
        return list;
    }
};

template<>
struct EnumOf<dna3::SymmetrySide> {
    static constexpr const char* name() {
        return "SymmetrySide";
    }
    static const EnumEntry* entries(std::uint32_t& length) {
        static const EnumEntry list[] = {
            {"Invalid", reflect::enumValue(dna3::SymmetrySide::Invalid)},
            {"NoSymmetry", reflect::enumValue(dna3::SymmetrySide::NoSymmetry)},
            {"Left", reflect::enumValue(dna3::SymmetrySide::Left)},
            {"Right", reflect::enumValue(dna3::SymmetrySide::Right)},
            {"Center", reflect::enumValue(dna3::SymmetrySide::Center)},
        };
        length = static_cast<std::uint32_t>(sizeof(list) / sizeof(list[0]));
        return list;
    }
};

template<>
struct EnumOf<dna3::ShaderType> {
    static constexpr const char* name() {
        return "ShaderType";
    }
    static const EnumEntry* entries(std::uint32_t& length) {
        static const EnumEntry list[] = {
            {"Invalid", reflect::enumValue(dna3::ShaderType::Invalid)},
            {"Blinn", reflect::enumValue(dna3::ShaderType::Blinn)},
            {"DX11", reflect::enumValue(dna3::ShaderType::DX11)},
        };
        length = static_cast<std::uint32_t>(sizeof(list) / sizeof(list[0]));
        return list;
    }
};

template<>
struct EnumOf<dna3::TwistAxis> {
    static constexpr const char* name() {
        return "TwistAxis";
    }
    static const EnumEntry* entries(std::uint32_t& length) {
        static const EnumEntry list[] = {
            {"Invalid", reflect::enumValue(dna3::TwistAxis::Invalid)},
            {"X", reflect::enumValue(dna3::TwistAxis::X)},
            {"Y", reflect::enumValue(dna3::TwistAxis::Y)},
            {"Z", reflect::enumValue(dna3::TwistAxis::Z)},
        };
        length = static_cast<std::uint32_t>(sizeof(list) / sizeof(list[0]));
        return list;
    }
};

template<>
struct EnumOf<dna3::BlendType> {
    static constexpr const char* name() {
        return "BlendType";
    }
    static const EnumEntry* entries(std::uint32_t& length) {
        static const EnumEntry list[] = {
            {"Invalid", reflect::enumValue(dna3::BlendType::Invalid)},
            {"CounterRotation", reflect::enumValue(dna3::BlendType::CounterRotation)},
            {"Direct", reflect::enumValue(dna3::BlendType::Direct)},
        };
        length = static_cast<std::uint32_t>(sizeof(list) / sizeof(list[0]));
        return list;
    }
};

template<>
struct EnumOf<dna3::RBFSolverType> {
    static constexpr const char* name() {
        return "RBFSolverType";
    }
    static const EnumEntry* entries(std::uint32_t& length) {
        static const EnumEntry list[] = {
            {"Invalid", reflect::enumValue(dna3::RBFSolverType::Invalid)},
            {"Additive", reflect::enumValue(dna3::RBFSolverType::Additive)},
            {"Interpolative", reflect::enumValue(dna3::RBFSolverType::Interpolative)},
        };
        length = static_cast<std::uint32_t>(sizeof(list) / sizeof(list[0]));
        return list;
    }
};

template<>
struct EnumOf<dna3::RBFDistanceMethod> {
    static constexpr const char* name() {
        return "RBFDistanceMethod";
    }
    static const EnumEntry* entries(std::uint32_t& length) {
        static const EnumEntry list[] = {
            {"Invalid", reflect::enumValue(dna3::RBFDistanceMethod::Invalid)},
            {"Euclidean", reflect::enumValue(dna3::RBFDistanceMethod::Euclidean)},
            {"Quaternion", reflect::enumValue(dna3::RBFDistanceMethod::Quaternion)},
            {"SwingAngle", reflect::enumValue(dna3::RBFDistanceMethod::SwingAngle)},
            {"TwistAngle", reflect::enumValue(dna3::RBFDistanceMethod::TwistAngle)},
        };
        length = static_cast<std::uint32_t>(sizeof(list) / sizeof(list[0]));
        return list;
    }
};

template<>
struct EnumOf<dna3::RBFFunctionType> {
    static constexpr const char* name() {
        return "RBFFunctionType";
    }
    static const EnumEntry* entries(std::uint32_t& length) {
        static const EnumEntry list[] = {
            {"Invalid", reflect::enumValue(dna3::RBFFunctionType::Invalid)},
            {"Gaussian", reflect::enumValue(dna3::RBFFunctionType::Gaussian)},
            {"Exponential", reflect::enumValue(dna3::RBFFunctionType::Exponential)},
            {"Linear", reflect::enumValue(dna3::RBFFunctionType::Linear)},
            {"Cubic", reflect::enumValue(dna3::RBFFunctionType::Cubic)},
            {"Quintic", reflect::enumValue(dna3::RBFFunctionType::Quintic)},
        };
        length = static_cast<std::uint32_t>(sizeof(list) / sizeof(list[0]));
        return list;
    }
};

template<>
struct EnumOf<dna3::RBFNormalizeMethod> {
    static constexpr const char* name() {
        return "RBFNormalizeMethod";
    }
    static const EnumEntry* entries(std::uint32_t& length) {
        static const EnumEntry list[] = {
            {"Invalid", reflect::enumValue(dna3::RBFNormalizeMethod::Invalid)},
            {"OnlyNormalizeAboveOne", reflect::enumValue(dna3::RBFNormalizeMethod::OnlyNormalizeAboveOne)},
            {"AlwaysNormalize", reflect::enumValue(dna3::RBFNormalizeMethod::AlwaysNormalize)},
        };
        length = static_cast<std::uint32_t>(sizeof(list) / sizeof(list[0]));
        return list;
    }
};

template<>
struct EnumOf<dna3::AutomaticRadiusMode> {
    static constexpr const char* name() {
        return "AutomaticRadiusMode";
    }
    static const EnumEntry* entries(std::uint32_t& length) {
        static const EnumEntry list[] = {
            {"Invalid", reflect::enumValue(dna3::AutomaticRadiusMode::Invalid)},
            {"On", reflect::enumValue(dna3::AutomaticRadiusMode::On)},
            {"Off", reflect::enumValue(dna3::AutomaticRadiusMode::Off)},
        };
        length = static_cast<std::uint32_t>(sizeof(list) / sizeof(list[0]));
        return list;
    }
};

template<>
struct EnumOf<dna3::MLActivationFunctionType> {
    static constexpr const char* name() {
        return "MLActivationFunctionType";
    }
    static const EnumEntry* entries(std::uint32_t& length) {
        static const EnumEntry list[] = {
            {"Invalid", reflect::enumValue(dna3::MLActivationFunctionType::Invalid)},
            {"Linear", reflect::enumValue(dna3::MLActivationFunctionType::Linear)},
            {"ReLU", reflect::enumValue(dna3::MLActivationFunctionType::ReLU)},
            {"LeakyReLU", reflect::enumValue(dna3::MLActivationFunctionType::LeakyReLU)},
            {"Tanh", reflect::enumValue(dna3::MLActivationFunctionType::Tanh)},
            {"Sigmoid", reflect::enumValue(dna3::MLActivationFunctionType::Sigmoid)},
        };
        length = static_cast<std::uint32_t>(sizeof(list) / sizeof(list[0]));
        return list;
    }
};

template<>
struct EnumOf<dna3::MLOperationType> {
    static constexpr const char* name() {
        return "MLOperationType";
    }
    static const EnumEntry* entries(std::uint32_t& length) {
        static const EnumEntry list[] = {
            {"Invalid", reflect::enumValue(dna3::MLOperationType::Invalid)},
            {"Network", reflect::enumValue(dna3::MLOperationType::Network)},
            {"Gather", reflect::enumValue(dna3::MLOperationType::Gather)},
            {"WeightedSum", reflect::enumValue(dna3::MLOperationType::WeightedSum)},
            {"ControlScatter", reflect::enumValue(dna3::MLOperationType::ControlScatter)},
            {"TransformScatter", reflect::enumValue(dna3::MLOperationType::TransformScatter)},
        };
        length = static_cast<std::uint32_t>(sizeof(list) / sizeof(list[0]));
        return list;
    }
};

template<>
struct EnumOf<dna3::CorrespondenceMode> {
    static constexpr const char* name() {
        return "CorrespondenceMode";
    }
    static const EnumEntry* entries(std::uint32_t& length) {
        static const EnumEntry list[] = {
            {"Invalid", reflect::enumValue(dna3::CorrespondenceMode::Invalid)},
            {"Positional", reflect::enumValue(dna3::CorrespondenceMode::Positional)},
            {"Role", reflect::enumValue(dna3::CorrespondenceMode::Role)},
        };
        length = static_cast<std::uint32_t>(sizeof(list) / sizeof(list[0]));
        return list;
    }
};

template<>
struct EnumOf<dna3::PartTypeRequirement> {
    static constexpr const char* name() {
        return "PartTypeRequirement";
    }
    static const EnumEntry* entries(std::uint32_t& length) {
        static const EnumEntry list[] = {
            {"Invalid", reflect::enumValue(dna3::PartTypeRequirement::Invalid)},
            {"Optional", reflect::enumValue(dna3::PartTypeRequirement::Optional)},
            {"Required", reflect::enumValue(dna3::PartTypeRequirement::Required)},
        };
        length = static_cast<std::uint32_t>(sizeof(list) / sizeof(list[0]));
        return list;
    }
};

template<>
struct EnumOf<dna3::PartRoleType> {
    static constexpr const char* name() {
        return "PartRoleType";
    }
    static const EnumEntry* entries(std::uint32_t& length) {
        static const EnumEntry list[] = {
            {"Invalid", reflect::enumValue(dna3::PartRoleType::Invalid)},
            {"Plain", reflect::enumValue(dna3::PartRoleType::Plain)},
            {"ChainStart", reflect::enumValue(dna3::PartRoleType::ChainStart)},
            {"ChainEnd", reflect::enumValue(dna3::PartRoleType::ChainEnd)},
        };
        length = static_cast<std::uint32_t>(sizeof(list) / sizeof(list[0]));
        return list;
    }
};

template<>
struct EnumOf<dna3::OffsetSource> {
    static constexpr const char* name() {
        return "OffsetSource";
    }
    static const EnumEntry* entries(std::uint32_t& length) {
        static const EnumEntry list[] = {
            {"Invalid", reflect::enumValue(dna3::OffsetSource::Invalid)},
            {"Stored", reflect::enumValue(dna3::OffsetSource::Stored)},
            {"BindPoseTargetOffsets", reflect::enumValue(dna3::OffsetSource::BindPoseTargetOffsets)},
            {"BindPoseOffset", reflect::enumValue(dna3::OffsetSource::BindPoseOffset)},
        };
        length = static_cast<std::uint32_t>(sizeof(list) / sizeof(list[0]));
        return list;
    }
};

template<>
struct EnumOf<dna3::InterpolationMode> {
    static constexpr const char* name() {
        return "InterpolationMode";
    }
    static const EnumEntry* entries(std::uint32_t& length) {
        static const EnumEntry list[] = {
            {"Invalid", reflect::enumValue(dna3::InterpolationMode::Invalid)},
            {"Shortest", reflect::enumValue(dna3::InterpolationMode::Shortest)},
            {"Average", reflect::enumValue(dna3::InterpolationMode::Average)},
            {"Longest", reflect::enumValue(dna3::InterpolationMode::Longest)},
        };
        length = static_cast<std::uint32_t>(sizeof(list) / sizeof(list[0]));
        return list;
    }
};

template<>
struct EnumOf<dna3::WorldUpMode> {
    static constexpr const char* name() {
        return "WorldUpMode";
    }
    static const EnumEntry* entries(std::uint32_t& length) {
        static const EnumEntry list[] = {
            {"Invalid", reflect::enumValue(dna3::WorldUpMode::Invalid)},
            {"Object", reflect::enumValue(dna3::WorldUpMode::Object)},
            {"ObjectRotation", reflect::enumValue(dna3::WorldUpMode::ObjectRotation)},
            {"NoUp", reflect::enumValue(dna3::WorldUpMode::NoUp)},
        };
        length = static_cast<std::uint32_t>(sizeof(list) / sizeof(list[0]));
        return list;
    }
};

// tdm wire enums (DescriptorUnit's rotation/coordinate conventions).
template<>
struct EnumOf<tdm::rot_seq> {
    static constexpr const char* name() {
        return "rot_seq";
    }
    static const EnumEntry* entries(std::uint32_t& length) {
        static const EnumEntry list[] = {
            {"xyz", reflect::enumValue(tdm::rot_seq::xyz)},
            {"xzy", reflect::enumValue(tdm::rot_seq::xzy)},
            {"yxz", reflect::enumValue(tdm::rot_seq::yxz)},
            {"yzx", reflect::enumValue(tdm::rot_seq::yzx)},
            {"zxy", reflect::enumValue(tdm::rot_seq::zxy)},
            {"zyx", reflect::enumValue(tdm::rot_seq::zyx)},
        };
        length = static_cast<std::uint32_t>(sizeof(list) / sizeof(list[0]));
        return list;
    }
};

// none is the unauthored sign a zero-initialised record carries, never a
// third authored convention.
template<>
struct EnumOf<tdm::rot_dir> {
    static constexpr const char* name() {
        return "rot_dir";
    }
    static const EnumEntry* entries(std::uint32_t& length) {
        static const EnumEntry list[] = {
            {"negative", reflect::enumValue(tdm::rot_dir::negative)},
            {"none", reflect::enumValue(tdm::rot_dir::none)},
            {"positive", reflect::enumValue(tdm::rot_dir::positive)},
        };
        length = static_cast<std::uint32_t>(sizeof(list) / sizeof(list[0]));
        return list;
    }
};

template<>
struct EnumOf<tdm::axis_dir> {
    static constexpr const char* name() {
        return "axis_dir";
    }
    static const EnumEntry* entries(std::uint32_t& length) {
        static const EnumEntry list[] = {
            {"left", reflect::enumValue(tdm::axis_dir::left)},
            {"right", reflect::enumValue(tdm::axis_dir::right)},
            {"up", reflect::enumValue(tdm::axis_dir::up)},
            {"down", reflect::enumValue(tdm::axis_dir::down)},
            {"front", reflect::enumValue(tdm::axis_dir::front)},
            {"back", reflect::enumValue(tdm::axis_dir::back)},
        };
        length = static_cast<std::uint32_t>(sizeof(list) / sizeof(list[0]));
        return list;
    }
};

}  // namespace n2io
