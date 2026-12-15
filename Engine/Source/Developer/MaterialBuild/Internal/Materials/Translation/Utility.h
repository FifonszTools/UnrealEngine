// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#if WITH_EDITOR

#include "Containers/ArrayView.h"
#include "Containers/UnrealString.h"
#include "Materials/MaterialProperty.h"
#include "Materials/Translation/MaterialEmitter.h"
#include "MIR/MIRCommon.h"
#include "RHIDefinitions.h"
#include "RHIFeatureLevel.h"
#include "RHIShaderPlatform.h"
#include "UObject/NameTypes.h"
#include "UObject/ObjectPtr.h"

class FMaterialEmitter;
class UMaterialExpression;
class UMaterialExpressionTextureSample;
class UMaterialFunctionInterface;
class UObject;
enum class EMaterialExpressionPrecision : uint8;
enum EMaterialSamplerType : int;
struct FExpressionInput;
struct FMaterialModuleParams;
struct FMaterialParameterMetadata;

#define UE_API MATERIALBUILD_API

namespace MaterialTranslation
{

// Returns the name of the input of Expression, empty if Input is not one of its inputs. Slow, only call when reporting an
// error.
FName SlowFindInputName(UMaterialExpression* Expression, const FExpressionInput* Input);

// Appends the packages that Object's package depends on but that do not exist on disk, e.g. a material function that
// failed to load. Appends nothing if there are none. Slow, only call when reporting an error.
UE_API void AppendMissingPackageDependencies(const UObject* Object, FString& InOutMessage);

// Requests the precision Property declares on Value, the value a root output of Property reads.
// The request is OR'd into the precision flags, so Full wins when the value is requested both ways.
// Uniforms are left alone, their precision comes from the EMaterialFloatPrecisionMode of the material.
void RequestMaterialPropertyPrecision(MIR::FValueRef Value, EMaterialProperty Property);

// The precision request the precision setting of an expression stands for.
UE_API MIR::EPrecisionFlags GetPrecisionFlags(EMaterialExpressionPrecision Precision);

// The feature level a Feature Level Switch selects on ShaderPlatform: its parent's for a preview platform.
UE_API ERHIFeatureLevel::Type GetFeatureLevelToCompile(EShaderPlatform ShaderPlatform, ERHIFeatureLevel::Type FeatureLevel);

// Whether layer InLayerIndex of a layer stack is built: it has a function and is enabled. A layer with no recorded state
// counts as enabled.
UE_API bool IsMaterialLayerActive(TConstArrayView<TObjectPtr<UMaterialFunctionInterface>> InLayers, TConstArrayView<bool> InLayerStates, int32 InLayerIndex);

// Brings the function call expressions nested in the layer and blend functions of the material up to date with the
// functions they call, as the layers expression builds those functions without a call expression of its own that would.
// Call it on the game thread, before the expression graph is built.
void UpdateMaterialLayerFunctions(const FMaterialModuleParams& Params);

// Compatibility mode: replaces a primitive that a static switch yielding MaterialAttributes passed through from its active
// branch with the MaterialAttributes value legacy compiles for it, only BaseColor set. For the MaterialAttributes consumers
// that otherwise read a primitive as every attribute. Leaves any other value unchanged.
UE_API void ApplyStaticSwitchPrimitive(FMaterialEmitter& Em, MIR::FValueRef& InOutValue);

// Compatibility mode: records Value, the primitive a static switch yielding MaterialAttributes passes through from its
// active branch, for ApplyStaticSwitchPrimitive and MakeStaticSwitchPrimitiveMaterialAttributes to replace.
UE_API void RecordStaticSwitchPrimitive(FMaterialEmitter& Em, MIR::FValueRef Value);

// Returns the MaterialAttributes value with only BaseColor set that legacy compiles for a primitive recorded by
// RecordStaticSwitchPrimitive, or an invalid value when Value was not recorded. Unlike ApplyStaticSwitchPrimitive, it
// leaves the value alone, for callers that build another value when nothing was recorded.
// Looks through precision casts, which the switch output and function outputs wrap around the recorded value.
UE_API MIR::FValueRef MakeStaticSwitchPrimitiveMaterialAttributes(FMaterialEmitter& Em, MIR::FValueRef Value);

// The shading path a Shading Path Switch selects on ShaderPlatform.
UE_API ERHIShadingPath::Type GetShadingPathToCompile(EShaderPlatform ShaderPlatform, ERHIFeatureLevel::Type FeatureLevel);

// Emits the value of the material parameter Expr is, with the metadata of the parameter and Options. Reports an error
// and returns it when Expr has no parameter value.
UE_API MIR::FValueRef BuildParameterValue(FMaterialEmitter& Em, UMaterialExpression* Expr, const FMaterialEmitter::FParameterParams& Options = {});

// Gets the metadata of the material parameter Expr is into OutMetadata, with the overrides of the parameter applied.
// Reports an error and returns it when Expr has no parameter value, otherwise returns an invalid value.
UE_API MIR::FValueRef GetMaterialExpressionParameterMetadata(FMaterialEmitter& Em, UMaterialExpression* Expr, FMaterialParameterMetadata& OutMetadata);

// Outputs the particle SubUV sample of TextureValue for Expr: a sample at the first sub-image's coordinates, blended
// with a sample at the second's when bBlend. DummyDependency, when valid, is a value the first coordinates depend on.
UE_API void BuildParticleSubUV(FMaterialEmitter& Em, UMaterialExpressionTextureSample* Expr, MIR::FValueRef TextureValue, EMaterialSamplerType SamplerType, bool bBlend, MIR::FValueRef DummyDependency);

// Outputs Op applied to the values of the inputs A and B, whose constants ConstA and ConstB stand in for an input that is not connected.
UE_API void BuildBinaryOperatorWithDefaults(FMaterialEmitter& Em, MIR::EOperator Op, const FExpressionInput* A, float ConstA, const FExpressionInput* B, float ConstB);

// Outputs the ternary Op applied to the values of the inputs A, B and C, with ConstA, ConstB and ConstC standing in for an input that is not connected.
UE_API void BuildTernaryOperatorWithDefaults(FMaterialEmitter& Em, MIR::EOperator Op, const FExpressionInput* A, float ConstA, const FExpressionInput* B, float ConstB, const FExpressionInput* C, float ConstC);

// Gets the value of Input, checked to be arithmetic, for a trigonometric function with the given Period: the value scaled by
// 2 * Pi / Period, or unscaled when Period is not positive.
UE_API MIR::FValueRef GetTrigonometricInputWithPeriod(FMaterialEmitter& Em, const FExpressionInput* Input, float Period);

} // namespace MaterialTranslation

#undef UE_API

#endif // WITH_EDITOR
