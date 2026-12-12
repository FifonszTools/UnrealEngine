// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#if WITH_EDITOR

#include "Containers/ArrayView.h"
#include "Containers/UnrealString.h"
#include "Materials/MaterialProperty.h"
#include "MIR/MIRCommon.h"
#include "RHIDefinitions.h"
#include "RHIFeatureLevel.h"
#include "RHIShaderPlatform.h"
#include "UObject/NameTypes.h"
#include "UObject/ObjectPtr.h"

class FMaterialEmitter;
class UMaterialExpression;
class UMaterialFunctionInterface;
class UObject;
enum class EMaterialExpressionPrecision : uint8;
struct FExpressionInput;
struct FMaterialModuleParams;

namespace MaterialTranslation
{

// Returns the name of the input of Expression, empty if Input is not one of its inputs. Slow, only call when reporting an
// error.
FName SlowFindInputName(UMaterialExpression* Expression, const FExpressionInput* Input);

// Appends the packages that Object's package depends on but that do not exist on disk, e.g. a material function that
// failed to load. Appends nothing if there are none. Slow, only call when reporting an error.
void AppendMissingPackageDependencies(const UObject* Object, FString& InOutMessage);

// Requests the precision Property declares on Value, the value a root output of Property reads.
// The request is OR'd into the precision flags, so Full wins when the value is requested both ways.
// Uniforms are left alone, their precision comes from the EMaterialFloatPrecisionMode of the material.
void RequestMaterialPropertyPrecision(MIR::FValueRef Value, EMaterialProperty Property);

// The precision request the precision setting of an expression stands for.
MIR::EPrecisionFlags GetPrecisionFlags(EMaterialExpressionPrecision Precision);

// The feature level a Feature Level Switch selects on ShaderPlatform: its parent's for a preview platform.
ERHIFeatureLevel::Type GetFeatureLevelToCompile(EShaderPlatform ShaderPlatform, ERHIFeatureLevel::Type FeatureLevel);

// Whether layer InLayerIndex of a layer stack is built: it has a function and is enabled. A layer with no recorded state
// counts as enabled.
bool IsMaterialLayerActive(TConstArrayView<TObjectPtr<UMaterialFunctionInterface>> InLayers, TConstArrayView<bool> InLayerStates, int32 InLayerIndex);

// Brings the function call expressions nested in the layer and blend functions of the material up to date with the
// functions they call, as the layers expression builds those functions without a call expression of its own that would.
// Call it on the game thread, before the expression graph is built.
void UpdateMaterialLayerFunctions(const FMaterialModuleParams& Params);

// Compatibility mode: replaces a primitive that a static switch yielding MaterialAttributes passed through from its active
// branch with the MaterialAttributes value legacy compiles for it, only BaseColor set. For the MaterialAttributes consumers
// that otherwise read a primitive as every attribute. Leaves any other value unchanged.
void ApplyStaticSwitchPrimitive(FMaterialEmitter& Em, MIR::FValueRef& InOutValue);

// Compatibility mode: records Value, the primitive a static switch yielding MaterialAttributes passes through from its
// active branch, for ApplyStaticSwitchPrimitive and MakeStaticSwitchPrimitiveMaterialAttributes to replace.
void RecordStaticSwitchPrimitive(FMaterialEmitter& Em, MIR::FValueRef Value);

// Returns the MaterialAttributes value with only BaseColor set that legacy compiles for a primitive recorded by
// RecordStaticSwitchPrimitive, or an invalid value when Value was not recorded. Unlike ApplyStaticSwitchPrimitive, it
// leaves the value alone, for callers that build another value when nothing was recorded.
// Looks through precision casts, which the switch output and function outputs wrap around the recorded value.
MIR::FValueRef MakeStaticSwitchPrimitiveMaterialAttributes(FMaterialEmitter& Em, MIR::FValueRef Value);

// The shading path a Shading Path Switch selects on ShaderPlatform.
ERHIShadingPath::Type GetShadingPathToCompile(EShaderPlatform ShaderPlatform, ERHIFeatureLevel::Type FeatureLevel);

} // namespace MaterialTranslation

#endif // WITH_EDITOR
