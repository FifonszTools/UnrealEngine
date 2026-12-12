// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#if WITH_EDITOR

#include "Containers/StaticArray.h"
#include "Engine/EngineTypes.h"
#include "MIR/MIREmitter.h"
#include "MaterialDomain.h"
#include "Materials/MaterialParameters.h"
#include "MaterialShared.h"
#include "Templates/Function.h"
#include "Materials/MaterialExpressionLocalPosition.h"
#include "Materials/MaterialExpressionTextureObjectFromCollection.h"
#include "Materials/MaterialExpressionTextureSample.h"
#include "Materials/MaterialExpressionViewProperty.h"
#include "Materials/MaterialExpressionWorldPosition.h"
#include "VT/RuntimeVirtualTextureEnum.h"

struct FMaterialGraph;
struct FMaterialModuleParams;
struct FMaterialSubgraphContext;
struct FMaterialSubgraphDeclaration;
class UCurveLinearColorAtlas;
class UFont;
class UMaterialAggregate;
class UMaterialFunctionInterface;
class UMaterialInterface;
class UMaterialParameterCollection;
class UObject;
class URuntimeVirtualTexture;
class UTexture;
class UTextureCollection;
struct FMaterialCacheAttributeDecl;
struct FMaterialCacheTagLayout;
class UMaterialCacheVirtualTextureTag;
enum EDBufferTextureId : int;
enum EMaterialShadingModel : int;
enum ENoiseFunction : int;
enum EPathTracingBufferTextureId : int;
enum ESceneTextureId : int;
enum EVectorNoiseFunction : int;
enum EMaterialUsage : int;

#define UE_API ENGINE_API

// The expression Build checkpoint. Returns when the emitter has an unresolved input dependency
// (the build is deferred and re-run once the dependency resolves), or when any of the given
// values is poison, after forwarding it to every unassigned output. Values are optional; they
// are joined through FEmitter::Check so every carried analysis error is preserved.
#define UE_MIR_CHECK(Emitter, ...) \
	do \
	{ \
		if ((Emitter).IsPending()) \
		{ \
			return; \
		} \
		const MIR::FValueRef ValueToCheck = (Emitter).Check(__VA_ARGS__); \
		if (ValueToCheck.IsPoison()) \
		{ \
			(Emitter).OutputUnset(ValueToCheck); \
			return; \
		} \
	} while (false)

// Reports an error (see FEmitter::Errorf, including the optional leading Source value) and
// returns from the expression Build after forwarding the error value to every unassigned output.
// Shorthand for UE_MIR_CHECK(Emitter, (Emitter).Errorf(...)), which always returns.
#define UE_MIR_ERROR(Emitter, ...) \
	do \
	{ \
		(Emitter).OutputUnset((Emitter).Errorf(__VA_ARGS__)); \
		return; \
	} while (false)

// What a uniform of a material holds.
enum class EMaterialUniformSourceKind : uint8
{
	// The value of a parameter, or the texture or the texture collection bound by default.
	Parameter,

	// The size of a texture, or of one of its texels in UV space.
	TextureSize,
	TexelSize,

	// One of the vectors a runtime virtual texture gives its shaders.
	RuntimeVirtualTextureUniform,

	// The uniform the renderer packs for a virtual texture.
	VirtualTexture,

	// The page table of a virtual texture stack: its textures, or one of the two uniforms the renderer packs for it.
	VirtualTexturePageTable,

	// One of the two uniforms the renderer packs for a sparse volume texture.
	SparseVolumeTexture,

	// One of the uniforms the renderer packs for a virtual texture collection.
	VirtualTextureCollection,

	// A material cache tag: its textures, or the uniform the renderer packs for its page table.
	MaterialCacheTag,

	// One of the uniforms the renderer packs for a material cache field.
	MaterialCacheField,
};

// Whether a material output is computed per-vertex or per-pixel.
enum class EMaterialOutputFrequency
{
	PerVertex,
	PerPixel,
};

// Where a custom output group is evaluated.
enum class EMaterialCustomOutputEvaluation : uint8
{
	// Evaluated with the other material outputs in the stage entry point.
	Shared,

	// Evaluated in the group's own entry point, which only its getters run. For outputs read by specific passes.
	DedicatedEntryPoint,
};

namespace MaterialTranslation
{

// Returns the HLSL name of the material uniform buffer in the given shader stage, for externs reading uniforms.
inline const TCHAR* GetMaterialUBName(MIR::EStage Stage)
{
	return Stage == MIR::Stage_Vertex ? TEXT("__Material_UB_VS__") : TEXT("__Material_UB__");
}

} // namespace MaterialTranslation

// Kinds of frontend objects: assets the code reads members of, which have no value in the generated code.
enum class EMaterialObject : uint8
{
	// e.g. Weather.WindSpeed
	ParameterCollection,

	// e.g. Surface.Sample(UV)
	MaterialCacheTag,

	// e.g. Landscape.Sample(UV)
	RuntimeVirtualTexture,

	// e.g. Gradient.Sample(Time)
	CurveAtlasRow,
};

// A frontend object. Only its members are read; the object itself reaching the generated code is an error.
struct FMaterialObject
{
	EMaterialObject Kind = EMaterialObject::ParameterCollection;

	// A UMaterialParameterCollection, UMaterialCacheVirtualTextureTag (null for the default tag), URuntimeVirtualTexture
	// or UCurveLinearColorAtlas.
	UObject* Asset = nullptr;

	// The material parameter the object comes from, so instances can override it. NAME_None if none.
	FName ParameterName;

	// The row (float) of a curve atlas row, null for other kinds.
	MIR::FValue* Value = nullptr;

	MIR::EPrecisionFlags Precision = MIR::EPrecisionFlags::None;
};

struct FMaterialSubgraphOutputMapping
{
	UMaterialExpression* Expression;
	int32 OutputIndex;
};

// The material frontend emitter. It builds on MIR::FEmitter, which only knows the generic IR, and adds everything
// specific to translating a material expression graph: reading expression inputs, binding expression outputs,
// subgraph scopes (material function calls and layers) and access to the material being translated.
// UMaterialExpression::Build() implementations receive it to lower their expression into MIR.
//
// Inputs, outputs and subgraph scopes resolve against the expression graph being built (see SetGraph()), which also
// tells which expression and variant the current build is for.
class FMaterialEmitter : public MIR::FEmitter
{
public:
	/*------------------------------- Inline extern declarations ----------------------------*/

	// Helper function to create a material domain mask from a static list.
	// Use when initializing `FExternInlineDeclaration::MaterialDomainMask`, example:
	//     MakeDomainMask(MD_Opaque, MD_DeferredDecal);
	template <typename... TMaterialDomains>
	requires (std::same_as<TMaterialDomains, EMaterialDomain> && ...)
	static constexpr uint32 MakeDomainMask(TMaterialDomains... Domains)
	{
	    return (0u | ... | (1u << static_cast<uint32>(Domains)));
	}

	// It wraps all the data necessary to implement an extern definition through static constant data.
	// You must make sure that referenced instances of this struct are alive throughout material translation.
	// It is recommended to locally declare a static const instance of this struct and use it by emitting
	// a FExternFromInlineDecl. Example:
	//
	//    static const FExternInlineDeclaration MySpecialExtern
	//        {
	//            .Type               = MIR::FType::MakeFloatVector(3),
	//            .CodeHLSL           = TEXT("GetMySpecialValue($0)"),
	//            .MaterialDomainMask = FMaterialEmitter::MakeDomainMask(MD_Opaque),
	//        };
	//     return Em.Extern<FExternFromInlineDecl>(&MySpecialExtern);
	//
	struct FExternInlineDeclaration
	{
		// The type this extern value evaluates to.
		MIR::FType Type{};

		// The type this extern value's screen-space partial differential evaluate to, if defined.
		// Note: You can leave this undefined. If you did not specify in `Flags` that this extern
		//       does not admit analytical partial differential, the emitter will reuse the non-differential
		//       `Type` instead.
		MIR::FType DifferentialType{};

		// The set of behavioral flags this extern adheres to.
		MIR::EExternFlags Flags = MIR::EExternFlags::ZeroDifferentials;

		// The HLSL code snippet this extern evaluates to. This field is used when the printer
		// `Differential` field is `Value` (the original, non-differential value).
		// This string snippet supports various special escape patterns for convenience:
		//    - Arguments: You can use tags like "$2" as placeholders for the extern instruction
		//      argument value with index 2. For example, if this extern instruction was emitted
		//      with a single argument that happens to be a constant of value 42, the snippet
		//      `Foo(Bar, $0)` will be interpolated to `Foo(Bar, 42)`.
		//    - `<PREV>`: This tag will automatically be replaced with `Prev` while emitting code
		//                for the previous frame. This is supported since many functions in Unreal's
		//                shaders use this convention.
		const TCHAR* CodeHLSL{};

		// This works identically to `CodeHLSL`, but is used instead of it when emitting the
		// screen-space partial differential along the X/Y axis.
		// Note: If this is not provided (meaning it is left null), and `Flags` does not state that
		//       this extern does not support partial differential, this instruction will automatically
		//       generate a "zero" expression of the appropriate type.
		const TCHAR* CodeHLSLDDX{};
		const TCHAR* CodeHLSLDDY{};

		// Specifies what shader frequencies this inline extern is supported in. If this instruction
		// happens to be used in an unsupported frequency, a semantic error will be reported (during analysis).
		MIR::EStageMask AllowedStages = MIR::EStageMask::Any;

		// Specifies what material domains this extern is supported in. If this instruction happens to be
		// used in an unsupported domain, a semantic error will be reported (during analysis).
		// Note: Use `FMaterialEmitter::MakeDomainMask()` to conveniently generate a mask from a list of domains.
		uint32 MaterialDomainMask = 0xffffffff;
		static_assert(MD_MAX <= 32);

		// Specifies the minimum EMaterialFeatureLevel required by this inline extern instruction.
		// An error is reported if the translating material has a lower feature level.
		uint32 MinimumFeatureLevel{};

		// Array of this instruction MIR value graph properties.
		MIR::EGraphProperties GraphProperties = MIR::EGraphProperties::None;

		// Precision override for the value.  Supports specifying implicit half precision on externs, which otherwise default to full.
		MIR::EPrecisionFlags PrecisionFlags = MIR::EPrecisionFlags::None;

		// Number of texture samplers CodeHLSL consumes. See FExternInfo::EstimatedTextureSamples.
		int32 EstimatedTextureSamples = 0;
	};

	// Extern definition that relies on the specification given by a FExternFromInlineDecl instance.
	// Important: The declaration is only referenced to keep the Extern instruction size compact. Make sure the
	//            declaration lifetime is equal or longer than the translated MIR Module.
	struct FExternFromInlineDecl
	{
		const FExternInlineDeclaration* Decl;

		FExternFromInlineDecl(const FExternInlineDeclaration* Decl) : Decl{ Decl } {}

		// Implementation of the CExternDefinition concept.
		MIR::FExternInfo GetInfo() const;
		void Analyze(MIR::FExternAnalysisContext& Context);
		void AnalyzeInStage(MIR::FExternAnalysisContext& Context, MIR::EStage Stage);
		void ToHLSL(MIR::FExternPrinterHLSL& Printer) const;
	};

	// Emits into the given empty module, built for Frontend.
	UE_API FMaterialEmitter(MIR::FModule& InModule, MIR::IFrontend& InFrontend);
	UE_API ~FMaterialEmitter();

	/*-------------------------------- Input management --------------------------------*/

	// Retrieves the value from the given input, if present. A null reference otherwise.
	// Note: it does not report an error if the value is missing.
	// If the expression opts into on-demand input resolution (see UMaterialExpression::GetBuildParams)
	// and the dependency hasn't been built yet, sets Pending and returns FInvalid; use UE_MIR_CHECK to defer.
	// It is safe to pass returned value to other Emitter functions as argument even if null.
	// For instance, the following is safe and idiomatic
	//
	//    FValueRef Value = Emitter.CheckIsArithmetic(Emitter.TryInput(&A));
	//    UE_MIR_CHECK(Emitter, Value);
	//    if (Value) { /* handle case when value is provided */ }
	//
	// Keep in mind that a reference can be null or hold FInvalid.
	//
	// The producer is read in the variant the current expression is built for (see GetVariant), so an expression that
	// passes a value through forwards its variant without doing anything.
	[[nodiscard]] UE_API MIR::FValueRef TryInput(const FExpressionInput* Input);

	// TryInput reading variant InVariant of the producer instead of the current one. Only on-demand producers are built
	// per variant, any other producer serves every variant with its default build.
	[[nodiscard]] UE_API MIR::FValueRef TryInput(const FExpressionInput* Input, uint64 InVariant);

	// TryInput for the pin of MaterialAttributes attribute AttributeIndex, reading the default build of the producer.
	// Compatibility mode: like legacy, a MaterialAttributes value flowing in reads as that attribute, and a producer
	// split per attribute is read in that attribute's slice, see FMaterialGraph::RequestInputValue.
	[[nodiscard]] UE_API MIR::FValueRef TryAttributePinInput(const FExpressionInput* Input, int32 AttributeIndex);

	// TryInput for an input the expression forwards unchanged to its output. Compatibility mode: a MaterialAttributes
	// value flowing in stays whole whatever type the input declares, see FMaterialGraph::RequestInputValue.
	[[nodiscard]] UE_API MIR::FValueRef TryWholeInput(const FExpressionInput* Input);

	// Retrieves the value flowing into given input, in the current variant like TryInput.
	// If the value is missing, it returns the error value (see Error). In the compatibility mode only a disconnected
	// input is an error: a connected input with no value gives null, like the legacy translator propagating INDEX_NONE.
	[[nodiscard]] UE_API MIR::FValueRef Input(const FExpressionInput* Input);

	// Input reading variant InVariant of the producer instead of the current one, see TryInput.
	[[nodiscard]] UE_API MIR::FValueRef Input(const FExpressionInput* Input, uint64 InVariant);

	// Returns whether the input leads to an expression, tracing through reroutes.
	[[nodiscard]] UE_API bool IsInputConnected(const FExpressionInput* Input) const;

	// Returns the expression being built, null at the material root scope.
	UE_API const UMaterialExpression* GetCurrentExpression() const;

	// Reports an error located at the expression that emitted Node rather than at the one being built, e.g. from a
	// post-build pass.
	[[nodiscard]] UE_API MIR::FValueRef ErrorAt(MIR::FValueRef Node, FStringView Message);

	// Returns whether Value, read from Input, is missing: in compatibility mode, a connected input with no value, which
	// gives the reading expression no value (legacy INDEX_NONE propagation). A null from a disconnected input isn't
	// missing; it is the default the expression passes on.
	[[nodiscard]] UE_API bool IsValueMissing(const FExpressionInput* Input, MIR::FValueRef Value) const;

	// Returns the variant the current expression is being built for, as chosen by the consumer that requested it (see
	// TryInput). Zero is the default build. The meaning of other values is up to the expressions producing and consuming
	// it, which typically build only the part of their result the variant asks for.
	UE_API uint64 GetVariant() const;

	// Returns the only output the current expression is being built for, or INDEX_NONE when it builds all of them.
	// The builder builds an on-demand expression once per requested output when that breaks an expression loop, see
	// FMaterialModuleParams::bBreakLoopsPerOutput.
	UE_API int32 GetRequestedOutput() const;

	// If the input has no value flowing in (e.g., because the input is disconnected),
	// these DefaultXXX() functions will emit a constant value, bind it to the input, and
	// return it. In the compatibility mode the default is only used if the input is disconnected: a connected input
	// with no value gives null, like legacy "X.Expression ? X.Compile() : Default".
	[[nodiscard]] UE_API MIR::FValueRef InputDefaultBool(const FExpressionInput* Input, bool Default);
	[[nodiscard]] UE_API MIR::FValueRef InputDefaultInt(const FExpressionInput* Input, MIR::TInteger Default);
	[[nodiscard]] UE_API MIR::FValueRef InputDefaultInt2(const FExpressionInput* Input, UE::Math::TIntVector2<MIR::TInteger> Default);
	[[nodiscard]] UE_API MIR::FValueRef InputDefaultInt3(const FExpressionInput* Input, UE::Math::TIntVector3<MIR::TInteger> Default);
	[[nodiscard]] UE_API MIR::FValueRef InputDefaultInt4(const FExpressionInput* Input, UE::Math::TIntVector4<MIR::TInteger> Default);
	[[nodiscard]] UE_API MIR::FValueRef InputDefaultFloat(const FExpressionInput* Input, MIR::TFloat Default);
	[[nodiscard]] UE_API MIR::FValueRef InputDefaultFloat2(const FExpressionInput* Input, UE::Math::TVector2<MIR::TFloat> Default);
	[[nodiscard]] UE_API MIR::FValueRef InputDefaultFloat3(const FExpressionInput* Input, UE::Math::TVector<MIR::TFloat> Default);
	[[nodiscard]] UE_API MIR::FValueRef InputDefaultFloat4(const FExpressionInput* Input, UE::Math::TVector4<MIR::TFloat> Default);

	// Try read the value flowing into given Input, and if not present use Default instead.
	[[nodiscard]] UE_API MIR::FValueRef InputDefault(const FExpressionInput* Input, MIR::FValueRef Default);

	// InputDefault with a default only built when used, for defaults that read other inputs or may report errors.
	template <typename TMakeDefault>
	[[nodiscard]] MIR::FValueRef InputDefault(const FExpressionInput* Input, TMakeDefault&& MakeDefault)
		requires std::is_invocable_r_v<MIR::FValueRef, TMakeDefault&>
	{
		MIR::FValueRef Value = TryInput(Input);
		if (Value || (IsCompatibilityMode() && IsInputConnected(Input)))
		{
			return Value;
		}
		return MakeDefault();
	}

	/*-------------------------------- Output management -------------------------------*/

	// Flows given `Value` out of the expression output with given `OutputIndex`.
	UE_API FMaterialEmitter& Output(int32 OutputIndex, MIR::FValueRef Value);

	// Flows given `Value` out of given expression `ExpressionOutput`.
	UE_API FMaterialEmitter& Output(const FExpressionOutput* ExpressionOutput, MIR::FValueRef Value);

	// Flows Value out of every unassigned output, preserving outputs already assigned.
	// Leaves outputs unchanged while the emitter has a pending dependency.
	UE_API FMaterialEmitter& OutputUnset(MIR::FValueRef Value);

	// Flows given `Value` out of all outputs in the current expression.
	UE_API FMaterialEmitter& OutputsWithComponentMask(MIR::FValueRef Value);

	// Registers the source for the current expression's outputs before any component masking.
	// Callers should call this before binding per-output masked views.
	// Only intended for use by core expressions to honor the legacy connection-mask form under the Compatibility
	// profile. New expressions should not rely on this mechanism.
	UE_DEPRECATED(5.9, "Only for use by core expressions in initial implementation.")
	UE_API FMaterialEmitter& SetPreMaskOutputValue(MIR::FValueRef Value);

	/*------------------------------- Subgraph management ------------------------------*/

	// Registers the current expression as a subgraph.
	// - Name is the user-friendly label for the scope (e.g. the called function asset's name). It
	//   shows up in error callstacks. Pass NAME_None to fall back to the expression's own name.
	// - NumInputs is the number of input pins on this expression, used for connection insight deduplication.
	// - Outputs[i] is the inner expression that produces output i. When something later connects to
	//   this expression's output, resolution redirects to the mapped inner expression in the subgraph scope.
	UE_API void Subgraph(FName Name, int32 NumInputs, TArrayView<FMaterialSubgraphOutputMapping> Outputs);

	// Subgraph overload that also sets the layer/blend parameter owner scope for disambiguating
	// material parameters inside the subgraph (e.g. from a layer or blend function call).
	UE_API void Subgraph(FName Name, int32 NumInputs, TArrayView<FMaterialSubgraphOutputMapping> Outputs, FMaterialParameterInfo const& ParameterOwner);

	// Subgraph overload for the expressions of a material function, such as a function call.
	// The parameter overrides of Function apply to the parameters built in the subgraph and in the subgraphs nested in it.
	UE_API void Subgraph(FName Name, int32 NumInputs, TArrayView<FMaterialSubgraphOutputMapping> Outputs, FMaterialParameterInfo const& ParameterOwner, UMaterialFunctionInterface* Function);

	// Registers the current expression as the subgraph Declaration describes, with the scopes nested in it. Unlike the
	// overloads above, the inputs of the scopes are the ones Declaration lists, not the input pins of the expression.
	// For the expressions of this module: the declaration is not a public type.
	void Subgraph(const FMaterialSubgraphDeclaration& Declaration);

	// Returns the parameter info based on the nearest enclosing subgraph that has
	// a non-global association, or a default GlobalParameter info if none is active.
	UE_DEPRECATED(5.9, "Only use this for initial Material Layer implementation.")
	UE_API FMaterialParameterInfo MakeParameterInfo(FName ParameterName) const;

	// Applies any parameter override from the nearest enclosing subgraph.
	UE_DEPRECATED(5.9, "Only use this for initial Material Layer implementation.")
	UE_API void ApplySubgraphParameterOverride(FName ParameterName, FMaterialParameterMetadata& InOutMeta) const;

	// Retrieves the value from the subgraph expression's input pin at the given index, if present.
	// A null reference otherwise. Does not report an error if the value is missing.
	// If the expression opts into on-demand input resolution (see UMaterialExpression::GetBuildParams)
	// and the dependency hasn't been built yet, sets Pending and returns FInvalid; use UE_MIR_CHECK to defer.
	// The producer is read in the current variant, see TryInput.
	[[nodiscard]] UE_API MIR::FValueRef TrySubgraphInput(int32 InputIndex);

	// TrySubgraphInput reading variant InVariant of the producer instead of the current one, see TryInput.
	[[nodiscard]] UE_API MIR::FValueRef TrySubgraphInput(int32 InputIndex, uint64 InVariant);

	// Retrieves the value from the subgraph expression's input pin at the given index.
	// If the value is missing, it returns the error value (see Error).
	// If the expression opts into on-demand input resolution (see UMaterialExpression::GetBuildParams)
	// and the dependency hasn't been built yet, sets Pending and returns FInvalid; use UE_MIR_CHECK to defer.
	[[nodiscard]] UE_API MIR::FValueRef SubgraphInput(int32 InputIndex);

	// Returns the index of the input of the current subgraph scope that Reader reads (see FMaterialSubgraphInput::Reader),
	// INDEX_NONE if there is none.
	int32 FindSubgraphInput(const UMaterialExpression* Reader) const;

	// Whether the input of the current subgraph scope at the given index has something connected: a connection that
	// leads to an expression, or a nested scope.
	bool IsSubgraphInputConnected(int32 InputIndex) const;

	// Returns the material function the current subgraph scope was declared for, null at root level and in a scope
	// declared without one.
	const UMaterialFunctionInterface* GetSubgraphFunction() const;

	// Returns the precision requested for the values the function outputs of the current subgraph scope produce. For a
	// material function call this is the precision set on the call.
	MIR::EPrecisionFlags GetSubgraphOutputPrecision() const;

	// Returns the expression that declared the current subgraph scope, or null if at root level.
	UE_API UMaterialExpression* GetSubgraphExpression() const;

	// Returns the subgraph scope the current expression is being built in. An expression is built once per scope it is
	// instantiated in (e.g. once per material function call), so state an expression shares with others across builds
	// should be keyed by it.
	UE_API const FMaterialSubgraphContext* GetSubgraphContext() const;

	// State an expression keeps across builds, shared with the expressions referencing it (e.g. a loop and its loop
	// iterations). It is per subgraph context, as an expression is built once per context it is instantiated in, but shared
	// by the builds of an expression for different variants or requested outputs.
	template <typename T>
	using TExpressionStates = TMap<TPair<const UMaterialExpression*, const FMaterialSubgraphContext*>, T>;

	// Returns the state of Owner in the current subgraph context, default constructing it on first access. The reference is
	// invalidated by the next access to a state of the same type.
	template <typename T>
	T& GetExpressionState(const UMaterialExpression* Owner)
	{
		TExpressionStates<T>& States = BuildUserData().template GetOrSetNew<TExpressionStates<T>>(FName(TEXT("MaterialEmitter.ExpressionStates")));
		const typename TExpressionStates<T>::KeyType Key(Owner, GetSubgraphContext());
		return States.FindOrAdd(Key);
	}

	// Returns the state of Owner in the current subgraph context, or null if it was never accessed.
	template <typename T>
	T* FindExpressionState(const UMaterialExpression* Owner)
	{
		TExpressionStates<T>* States = BuildUserData().template Get<TExpressionStates<T>>(FName(TEXT("MaterialEmitter.ExpressionStates")));
		const typename TExpressionStates<T>::KeyType Key(Owner, GetSubgraphContext());
		return States ? States->Find(Key) : nullptr;
	}

	/*---------------------------------- Material checks -------------------------------*/

	// Checks that the material feature level is equal or greater than the one specified.
	// Returns null on success, otherwise the error value for the caller to flow (see UE_MIR_CHECK).
	[[nodiscard]] UE_API MIR::FValueRef CheckFeatureLevelIsAtLeast(ERHIFeatureLevel::Type FeatureLevel);

	// Checks that the base material domain is any of the ones specified. Like the legacy expression validation, it ignores
	// the domain derived translations override (see GetMaterialDomain).
	// Returns null on success, otherwise the error value for the caller to flow (see UE_MIR_CHECK).
	[[nodiscard]] UE_API MIR::FValueRef CheckMaterialDomainIsAnyOf(TConstArrayView<EMaterialDomain> Domains);

	// Checks that the material has the specified usage flag.
	// Returns null on success, otherwise the error value for the caller to flow (see UE_MIR_CHECK).
	[[nodiscard]] UE_API MIR::FValueRef CheckMaterialHasUsageFlag(EMaterialUsage UsageFlag);

	/*-------------------------------- Material parameters -----------------------------*/

	// Extra inputs Parameter() needs for some parameter types.
	struct FParameterParams
	{
		// For texture parameters.
		EMaterialSamplerType SamplerType = SAMPLERTYPE_Color;

		// The expression reading the custom primitive data, if any.
		const UMaterialExpression* SourceExpression = nullptr;
	};

	// Emits the value of parameter Name, of default Metadata, with the overrides of the material being translated:
	// - Scalar, vector or double vector: custom primitive data when Metadata.PrimitiveDataIndex is set, else a uniform.
	// - Static switch (bool): a constant, unless a dynamic branch.
	// - Static component mask (bool4): a constant.
	// - Texture, font page, sparse volume texture or texture collection: its uniform.
	// - Parameter collection, runtime virtual texture: an object, read only through its members.
	// - Toon profile: the profile ID, set at runtime.
	// - Material cache field: the field.
	// Reports an error for a parameter without its asset.
	[[nodiscard]] UE_API MIR::FValueRef Parameter(FName Name, const FMaterialParameterMetadata& Metadata, const FParameterParams& Params);
	[[nodiscard]] UE_API MIR::FValueRef Parameter(FName Name, const FMaterialParameterMetadata& Metadata);

	// Returns true if the static bool parameter named Name is emitted as a dynamic branch: it is one (bDynamicBranch), or
	// the static parameter set holds it and it is forced dynamic. Forced means absent from the shader map id's static
	// switches when translating for an id, otherwise forced by the static switch branch override registry on the shader
	// platform of the translation.
	UE_API bool IsStaticSwitchBranchDynamic(FName Name, bool bDynamicBranch) const;

	// Applies the overrides of the material being translated to the metadata of parameter Name: those of the enclosing
	// function or layer, and the static parameter set's static switch and component mask values. An override without an
	// asset keeps the default asset, and fonts take no function or layer override (legacy parity). Idempotent.
	UE_API void ApplyParameterOverrides(FName Name, FMaterialParameterMetadata& InOutMetadata) const;

	// Reads parameter ParameterId of Collection (float or float4). Material bakes have no scene, so they read the default.
	[[nodiscard]] UE_API MIR::FValueRef ParameterCollectionMember(UMaterialParameterCollection* Collection, const FGuid& ParameterId);

	// Emits a frontend object, e.g. a material cache tag. Only its members are read; reaching the generated code is an error.
	[[nodiscard]] UE_API MIR::FValueRef Object(const FMaterialObject& Object);

	/*------------------------------------- Uniforms -----------------------------------*/

	// Uniforms are named Name, or None for a texture that isn't a parameter.
	// Parameters belong to the parameter owner (e.g. a material layer) of the current subgraph.

	// Emits a uniform reading the numeric parameter with the given name, DefaultConstant being its default value. The
	// parameter is of the kind matching the type of the value (scalar, vector, double vector or static switch), unless
	// ParameterType names another kind holding a value of that type.
	[[nodiscard]] UE_API MIR::FValueRef NamedPrimitiveUniform(FName Name, MIR::FValueRef DefaultConstant, EMaterialParameterType ParameterType = EMaterialParameterType::None);

	// Emits the texture representation selected for the supplied texture object.
	[[nodiscard]] UE_API MIR::FValueRef TextureUniform(FName Name, UTexture* Texture, EMaterialSamplerType SamplerType);

	// Emits a texture uniform of the given texture type, which binds Texture unless the texture parameter with the
	// given name is set. NAME_None when no parameter can override the texture.
	[[nodiscard]] UE_API MIR::FValueRef TextureUniform(FName Name, UTexture* Texture, MIR::FType Type, EMaterialSamplerType SamplerType);

	// Overload for sparse volume textures.
	[[nodiscard]] UE_API MIR::FValueRef TextureUniform(FName Name, USparseVolumeTexture* SparseVolumeTexture, EMaterialSamplerType SamplerType);

	// Emits the texture of page Page of Font. Reports an error for a missing or runtime cached font, a missing page, or a
	// sampler type that doesn't suit the texture.
	[[nodiscard]] UE_API MIR::FValueRef FontTextureUniform(FName Name, UFont* Font, int32 Page);

	// Emits the representation selected for the supplied texture collection.
	[[nodiscard]] UE_API MIR::FValueRef TextureCollectionUniform(FName Name, UTextureCollection* TextureCollection);

	// Emits a texture-like uniform with a caller-defined user type. Element tells apart the uniforms declared for one
	// object, such as the layers of a runtime virtual texture.
	[[nodiscard]] UE_API MIR::FValueRef UserTypeTextureUniform(FName Name, UObject* TextureObject, MIR::FType Type, EMaterialSamplerType SamplerType, int32 Element = 0);

	// Emits a texture collection uniform with a caller-defined user type.
	[[nodiscard]] UE_API MIR::FValueRef UserTypeTextureCollectionUniform(FName Name, UTextureCollection* Texture, MIR::FType Type);

	// Emits a uniform holding a value read from the texture of a texture uniform, such as its size. Element selects
	// the vector of a value made of several.
	[[nodiscard]] UE_API MIR::FValueRef TextureValueUniform(MIR::FType Type, EMaterialUniformSourceKind Kind, MIR::FValueRef TextureUniform, int32 Element = 0);

	// Emits the vector with the given index of a material parameter collection.
	[[nodiscard]] UE_API MIR::FValueRef ParameterCollectionVector(UMaterialParameterCollection* Collection, int32 VectorIndex);

	/*-------------------------------- Material accessors ------------------------------*/

	// Returns the shader platform the source material is translating for.
	UE_API EShaderPlatform GetShaderPlatform() const;

	// Returns the target platform the source material is translating for.
	UE_API const ITargetPlatform* GetTargetPlatform() const;

	// Returns the target feature level the source material is translating for.
	UE_API ERHIFeatureLevel::Type GetFeatureLevel() const;

	// Returns the target quality level the source material is translating for.
	UE_API EMaterialQualityLevel::Type GetQualityLevel() const;

	// The feature level the material logic compiles for: the parent platform's for a preview platform.
	UE_API ERHIFeatureLevel::Type GetFeatureLevelToCompile() const;

	UE_API ERHIShadingPath::Type GetShadingPathToCompile() const;

	// Returns the domain the source material is translating for, which derived translations such as material baking
	// override. Like the legacy translator, translation decisions use it, while expression validation uses the base
	// material's domain (see CheckMaterialDomainIsAnyOf).
	UE_API EMaterialDomain GetMaterialDomain() const;

	// Emits the default SubsurfaceColor. This will be a constant unless shading model is unknown.
	[[nodiscard]] UE_API MIR::FValueRef SubsurfaceColorDefault();

	// Returns whether the FMaterial is a preview material
	UE_API bool IsPreviewMaterial() const;

	// Whether this translation is a validation pass that should type check all quality branches.
	UE_API bool IsValidating() const;

	// Whether the material is translated for a Lightmass export (see EMaterialShaderMapUsage::IsLightmassExport). It replaces
	// the inputs Lightmass cannot provide, like FLightmassMaterialCompiler does with the legacy translator.
	UE_API bool IsLightmassExport() const;

	// Whether the material is translated for a material bake (see EMaterialShaderMapUsage::IsMaterialExport). It replaces
	// the inputs a bake cannot provide, like FExportMaterialCompiler does with the legacy translator.
	UE_API bool IsMaterialExport() const;

	// Returns the value a material bake or Lightmass export reads in place of the zero-argument material declaration with
	// the given name, or null when the declaration is read as usual.
	UE_API MIR::FValueRef TryEmitBakeReplacement(FName Name);

	// Returns the source material interface.
	const UMaterialInterface* GetMaterialInterface() const { return MaterialInterface; }

	// Returns the base material of the material interface, which differs from it for material instances.
	const UMaterial* GetBaseMaterial() const { return BaseMaterial; }

	// Returns the static parameter assignments used by this translation.
	UE_API const FStaticParameterSet* GetStaticParameterSet() const;

	// Returns the shader map id this translation is cached under, or null when translating without one.
	UE_API const FMaterialShaderMapId* GetShaderMapId() const;

	/*----------------------------- Material emission helpers ----------------------------*/


	// Maps a material value type to MIR, including feature-owned user types and the MaterialAttributes aggregate.
	UE_API MIR::FType TypeFromMaterialValue(EMaterialValueType Type);

	// Returns the MIR aggregate equivalent to the given material aggregate, declaring it in the module the first time it
	// is requested along with the aggregates nested in it. Its attributes default to the values the asset gives them. If
	// the material aggregate references a missing or cyclic nested aggregate, reports the error, sets OutError to the error
	// value and returns null. Callers must forward OutError (e.g. through UE_MIR_CHECK), since the compatibility mode
	// only reports errors that reach an output.
	UE_API const MIR::FAggregate* DeclareMaterialAggregate(const UMaterialAggregate* Aggregate, MIR::FValueRef& OutError);

	// Returns the MaterialAttributes aggregate declared by DeclareMaterialAttributesAggregate().
	UE_API const MIR::FAggregate* GetMaterialAttributesAggregate();

	// Returns the MIR type of the MaterialAttributes aggregate.
	UE_API MIR::FType GetMaterialAttributesType();

	// Returns whether Type is the MaterialAttributes aggregate type.
	UE_API bool IsMaterialAttributes(MIR::FType Type);

	// Emits a MaterialAttributes value with every attribute set to its default.
	UE_API MIR::FValueRef DefaultMaterialAttributes();

	// Returns the uniform texture reference while preserving side effects.
	UE_API MIR::FValueRef EmitTextureUniformValue(MIR::FValueRef Value);

	// Returns the sampler type the texture behind a texture value was first declared with, SAMPLERTYPE_MAX if none.
	UE_API EMaterialSamplerType GetTextureSamplerType(MIR::FValueRef Texture) const;

	// The view mip bias of the texture samples with an automatic view mip bias: the material texture mip bias of the view.
	[[nodiscard]] UE_API MIR::FTextureViewMipBias ViewMipBias();

	// Raw texture reads of the material texture implementation selected by Texture's type: gather, automatic mip, explicit
	// mip, mip bias and explicit gradients.
	[[nodiscard]] UE_API MIR::FValueRef TextureGather(MIR::FValueRef Texture, MIR::FValueRef TexCoord, MIR::ETextureReadMode GatherMode, const MIR::FTextureSampleAttributes& Attributes, bool bEnableFeedback = true);
	[[nodiscard]] UE_API MIR::FValueRef TextureSample(MIR::FValueRef Texture, MIR::FValueRef TexCoord, bool bAutomaticViewMipBias, const MIR::FTextureSampleAttributes& Attributes, bool bEnableFeedback = true);
	[[nodiscard]] UE_API MIR::FValueRef TextureSampleLevel(MIR::FValueRef Texture, MIR::FValueRef TexCoord, MIR::FValueRef MipLevel, bool bAutomaticViewMipBias, const MIR::FTextureSampleAttributes& Attributes, bool bEnableFeedback = true);
	[[nodiscard]] UE_API MIR::FValueRef TextureSampleBias(MIR::FValueRef Texture, MIR::FValueRef TexCoord, MIR::FValueRef MipBias, bool bAutomaticViewMipBias, const MIR::FTextureSampleAttributes& Attributes, bool bEnableFeedback = true);
	[[nodiscard]] UE_API MIR::FValueRef TextureSampleGrad(MIR::FValueRef Texture, MIR::FValueRef TexCoord, MIR::FValueRef TexCoordDdx, MIR::FValueRef TexCoordDdy, bool bAutomaticViewMipBias, const MIR::FTextureSampleAttributes& Attributes, bool bEnableFeedback = true);

	// Adapts a texture value to the resource ABI used by custom HLSL.
	UE_API MIR::FValueRef CustomHLSLTextureInput(MIR::FValueRef Value);

	// Selects a typed texture from a texture collection.
	UE_API MIR::FValueRef TextureFromCollection(MIR::FValueRef Collection, MIR::FValueRef Index, MIR::FType MemberType);

	// Returns the runtime element count of a texture collection.
	UE_API MIR::FValueRef TextureCollectionCount(MIR::FValueRef Collection);

	// The size of Texture in texels: float2 for 2D, float3 for an array (with the slice count) or a volume. Textures of a
	// virtual texture collection have none.
	UE_API MIR::FValueRef TextureSize(MIR::FValueRef Texture);

	// The size of a texel of Texture in UV space.
	UE_API MIR::FValueRef TextureTexelSize(MIR::FValueRef Texture);

	// The size of the resident mips of Texture, which streaming may lower. Only Texture2D, Texture2DArray and Texture3D
	// have one.
	UE_API MIR::FValueRef TextureResidentSize(MIR::FValueRef Texture);

	// How a sample picks its mip.
	struct FTextureSampleMip
	{
		ETextureMipValueMode Mode = TMVM_None;

		// The mip level of TMVM_MipLevel, or the mip bias of TMVM_MipBias.
		MIR::FValueRef Value;

		// The derivatives of the coordinates, for TMVM_Derivative.
		MIR::FValueRef Ddx;
		MIR::FValueRef Ddy;
	};

	struct FTextureSampleParams
	{
		FTextureSampleMip Mip;

		// The channel of the 2x2 footprint read instead of a sample, unless TGM_None. A gather picks no mip.
		ETextureGatherMode GatherMode = TGM_None;

		// A texture with no asset, e.g. an extern, falls back from the asset sampler to a shared one.
		ESamplerSourceMode SamplerSourceMode = SSM_FromTextureAsset;

		// SAMPLERTYPE_MAX for the one the texture was declared with.
		EMaterialSamplerType SamplerType = SAMPLERTYPE_MAX;

		// Whether the view's mip bias applies, where it can: on 2D textures in surface and decal materials, from SM5.
		bool bAutomaticViewMipBias = false;

		MIR::EPrecisionFlags Precision = MIR::EPrecisionFlags::None;
	};

	// Samples Texture at TexCoords, with the texture streaming markup and, in compatibility mode, the sampler type check.
	// Null if Texture, TexCoords or a derivative of Params.Mip is.
	[[nodiscard]] UE_API MIR::FValueRef SampleTexture(MIR::FValueRef Texture, MIR::FValueRef TexCoords, const FTextureSampleParams& Params);

	// Emits the markup telling the texture streaming build that Texture is sampled at TexCoords (float2). Returns a void
	// value the caller must keep live, e.g. with SideEffect().
	[[nodiscard]] UE_API MIR::FValueRef TextureStreamingCoordinates(MIR::FValueRef Texture, MIR::FValueRef TexCoords);

	// Samples the curve in row Row (float) of Atlas at Time, where [0, 1] spans the curve, returning its color (float4).
	[[nodiscard]] UE_API MIR::FValueRef SampleCurveAtlas(UCurveLinearColorAtlas* Atlas, MIR::FValueRef Row, MIR::FValueRef Time, MIR::EPrecisionFlags Precision);

	struct FRuntimeVirtualTextureSampleParams
	{
		// Name of the texture parameter, or None for a texture that isn't a parameter.
		FName Name;

		// The texture sampled, with the content and page table packing it was made with.
		URuntimeVirtualTexture* Texture = nullptr;
		ERuntimeVirtualTextureMaterialType MaterialType = ERuntimeVirtualTextureMaterialType::BaseColor;
		bool bSinglePhysicalSpace = true;

		// The UV sampled at, or the absolute world position (double3) when bWorldPosition is set.
		MIR::FValueRef Coordinates;
		bool bWorldPosition = false;

		FTextureSampleMip Mip;

		// Whether the derivatives of Mip are those of the world position rather than of the UV.
		bool bWorldDerivatives = false;

		ESamplerSourceMode SamplerSourceMode = SSM_Clamp_WorldGroupSettings;
		bool bEnableFeedback = true;
	};

	static constexpr int32 NumRuntimeVirtualTextureSampleValues = 8;

	struct FMaterialCacheSampleParams
	{
		// The cache's tag layout, and the tag attributes to read.
		const FMaterialCacheTagLayout* TagLayout = nullptr;
		TConstArrayView<FMaterialCacheAttributeDecl> Attributes;

		// Where the cache is: Source, a field or a tag offset (int); otherwise the cache of primitive ID Primitive (int), or
		// of the shaded primitive when both are null.
		MIR::FValueRef Source;
		MIR::FValueRef Primitive;

		// Whether the field is the one of the scene's global field grid covering the position, ignoring Source.
		bool bGlobalField = false;

		// The UV sampled at, or when bPosition is set, the absolute world position the field maps to a UV. Null for the
		// first texture coordinate, or the world position of the pixel.
		MIR::FValueRef Coordinates;
		bool bPosition = false;

		// Whether a position sample computes the address in the field in the shader rather than with the texture unit.
		bool bAnalyticField = false;

		// The surface distance where the field has no data.
		float SurfaceDistanceFallback = 1024.0f;

		// The derivatives of Mip are those of the UV.
		FTextureSampleMip Mip;

		// Whether to also read the geometric normal stored next to a world space normal.
		bool bGeometricNormal = false;
	};

	// The sources of a material cache sample other than a field and the shaded primitive.
	enum class EMaterialCacheSource : uint8
	{
		Primitive,

		TagOffset,

		// The global field grid's field covering the sampled position.
		GlobalField,
	};

	// The maximum number of arguments ExternFromMaterialDecl() can pass to an extern.
	static constexpr int32 MaxExternFromMaterialDeclArguments = 4;

	// Emits the extern implementing the FMaterialExternalCodeDeclaration with given name, as defined in the file
	// BaseMaterialExpressions.ini, passing it at most MaxExternFromMaterialDeclArguments arguments; more are reported as an
	// error. A name that does not map to any declaration is reported as an error when the extern is analyzed.
	UE_API MIR::FValueRef ExternFromMaterialDecl(FName Name, TConstArrayView<MIR::FValueRef> Arguments = {});

	enum class EPathTracingRayType : uint8
	{
		Main,
		Shadow,
		IndirectDiffuse,
		IndirectSpecular,
		IndirectVolume,
	};

	// Whether the code computes the previous frame (bool): true in the previous frame's world position offset, for motion
	// vectors. Resolved when the HLSL is printed.
	UE_API MIR::FValueRef IsPreviousFrame();

	// Whether the shader runs for ray tracing (bool): false on platforms without ray tracing, else known at run time.
	UE_API MIR::FValueRef IsRayTracingQuality();

	// Whether the shader runs for the path tracer (bool). Known at run time.
	UE_API MIR::FValueRef IsPathTracingQuality();

	// Whether the path tracer traces a ray of Type (bool). Main means no other type. Known at run time.
	UE_API MIR::FValueRef IsPathTracingRayType(EPathTracingRayType Type);

	// A constant of the scalar or vector Type made of the first components of Components.
	UE_API MIR::FValueRef ConstantPrimitive(MIR::FType Type, const FVector4f& Components);

	// Emits VertexValue in the vertex stage and PixelValue in the pixel and compute stages, cast to their common type. A
	// null value is an error reported only if its stage uses it; null if both are.
	using MIR::FEmitter::StageSwitch;
	[[nodiscard]] UE_API MIR::FValueRef StageSwitch(MIR::FValueRef VertexValue, MIR::FValueRef PixelValue);

	// Interpolates VertexValue from the vertex stage to the pixel and compute stages. Lightmass evaluates it in the pixel
	// stage directly, for legacy parity.
	[[nodiscard]] UE_API MIR::FValueRef VertexInterpolator(MIR::FValueRef VertexValue);

	// Verifies that Input is connected to a real expression, tracing through any reroute nodes iteratively.
	// Returns null on success, otherwise the error value for the caller to flow (see UE_MIR_CHECK).
	[[nodiscard]] UE_API MIR::FValueRef CheckInputIsConnected(FExpressionInput& Input, const TCHAR* InputName);

	// Read the input like the legacy CompileWithDefaultFloat1/Bool: Default is used whenever the input has no value,
	// even if connected (unlike InputDefaultXXX, which only use it for a disconnected input in the
	// compatibility mode).
	[[nodiscard]] UE_API MIR::FValueRef CompileWithDefaultFloat(const FExpressionInput* Input, float Default);
	[[nodiscard]] UE_API MIR::FValueRef CompileWithDefaultBool(const FExpressionInput* Input, bool Default);

	// Emits the viewport UV (float2), normalized to [0,1] across the current view rect.
	UE_API MIR::FValueRef ViewportUV();

	// Emits the unit vector from the surface toward the camera (float3, world space).
	UE_API MIR::FValueRef CameraVector();

	// Emits the camera vector reflected about the pixel normal (float3, world space).
	UE_API MIR::FValueRef ReflectionVector();

	// Emits the depth of the current pixel from the camera (float).
	UE_API MIR::FValueRef PixelDepth();

	// Emits the minimum corner of the object's local-space bounding box (float3).
	UE_API MIR::FValueRef ObjectLocalBoundsMin();

	// Emits the maximum corner of the object's local-space bounding box (float3).
	UE_API MIR::FValueRef ObjectLocalBoundsMax();

	// Emits the position of the pixel in the object's local-space bounding box, from 0 at its minimum corner to 1 at its
	// maximum (float3).
	UE_API MIR::FValueRef ObjectLocalBoundsUVW();

	// Emits half the size (extent) of the pre-skinned local-space bounding box (float3).
	UE_API MIR::FValueRef PreSkinnedLocalBoundsHalf();

	// Emits the full size of the pre-skinned local-space bounding box (float3).
	UE_API MIR::FValueRef PreSkinnedLocalBoundsFull();

	// Emits the minimum corner of the pre-skinned local-space bounding box (float3).
	UE_API MIR::FValueRef PreSkinnedLocalBoundsMin();

	// Emits the maximum corner of the pre-skinned local-space bounding box (float3).
	UE_API MIR::FValueRef PreSkinnedLocalBoundsMax();

	// Emits the first sub-UV frame texture coordinates for sprite particles (float2).
	UE_API MIR::FValueRef ParticleSubUVCoords0();

	// As EmitParticleSubUVCoords0, with a dependency operand to sequence it after another value.
	UE_API MIR::FValueRef ParticleSubUVCoords0(MIR::FValueRef Dependency);

	// Emits the second (blend-target) sub-UV frame texture coordinates for sprite particles (float2).
	UE_API MIR::FValueRef ParticleSubUVCoords1();

	// Emits the blend factor between the two sub-UV frames for sprite particles (float).
	UE_API MIR::FValueRef ParticleSubUVLerp();

	// Emits the tangent-to-world rotation matrix for the current pixel (float3x3).
	UE_API MIR::FValueRef TangentToWorld();

	// Emits the pre-view translation that converts absolute to camera-relative (translated) world space (float3).
	UE_API MIR::FValueRef GetPreViewTranslation();

	// Emits the object local-to-world transform as a double-float (LWC) matrix.
	UE_API MIR::FValueRef GetLocalToWorldDF();

	// Emits the world-to-object-local transform as a double-float (LWC) matrix.
	UE_API MIR::FValueRef GetWorldToLocalDF();

	// Emits the world-to-object-local transform (float4x4).
	UE_API MIR::FValueRef GetWorldToLocal();

	// Emits the translated-world to camera-view transform (float4x4).
	UE_API MIR::FValueRef TranslatedWorldToCameraView();

	// Emits the translated-world to view transform (float4x4).
	UE_API MIR::FValueRef TranslatedWorldToView();

	// Emits the camera-view to translated-world transform (float4x4).
	UE_API MIR::FValueRef CameraViewToTranslatedWorld();

	// Emits the view to translated-world transform (float4x4).
	UE_API MIR::FValueRef ViewToTranslatedWorld();

	// Emits the world-to-particle-local space transform (float4x4).
	UE_API MIR::FValueRef WorldToParticle();

	// Emits the world-to-particle-local space transform via its function accessor (float4x4).
	UE_API MIR::FValueRef GetWorldToParticle();

	// Emits the particle-local-to-world space transform (float4x4).
	UE_API MIR::FValueRef ParticleToWorld();

	// Emits the particle-local-to-world space transform via its function accessor (float4x4).
	UE_API MIR::FValueRef GetParticleToWorld();

	// Emits the world-to-instance-local transform (float4x4).
	UE_API MIR::FValueRef GetWorldToInstance();

	// Emits the world-to-instance-local transform as a double-float (LWC) matrix.
	UE_API MIR::FValueRef GetWorldToInstanceDF();

	// Emits the instance-local-to-world transform as a double-float (LWC) matrix.
	UE_API MIR::FValueRef GetInstanceToWorldDF();

	// Emits the instance-local-to-world transform (float4x4).
	UE_API MIR::FValueRef GetInstanceToWorld();

	// Emits elapsed game time in seconds (float); affected by game pause.
	UE_API MIR::FValueRef GameTime();

	// The distance cull fade of the primitive, 0 to 1. 1 when baking a material export or Lightmass, which render the
	// material fully faded in.
	UE_API MIR::FValueRef DistanceCullFade();

	// The particle system's dynamic parameter at Index (0 to 3) (float4), Default where none is set.
	UE_API MIR::FValueRef DynamicParameter(int32 Index, const FVector4f& Default);

	struct FNoiseParams
	{
		// The noise function, NOISEFUNCTION_SimplexTex by default.
		ENoiseFunction Function = ENoiseFunction(0);
		int32 Quality = 1;

		// The number of octaves, clamped to 1 to 10, each LevelScale times smaller than the previous one.
		int32 Levels = 6;
		float LevelScale = 2.0f;

		// Whether each octave adds the absolute value of its noise, for sharp ridges.
		bool bTurbulence = true;
		float Scale = 1.0f;
		float OutputMin = -1.0f;
		float OutputMax = 1.0f;

		bool bTiling = false;
		float RepeatSize = 512.0f;
	};

	// Color (float3 or float4) converted from sRGB to the engine's working color space, keeping its alpha.
	UE_API MIR::FValueRef SRGBColorToWorkingColorSpace(MIR::FValueRef Color);

	// The attributes of the hair strand being shaded (FHairAttributes), its tangent in tangent space if bTangentSpace.
	UE_API MIR::FValueRef HairAttributes(bool bTangentSpace);

	// The color of hair of melanin (float), redness (float) and dye color (float3) (float3).
	UE_API MIR::FValueRef HairColor(MIR::FValueRef Melanin, MIR::FValueRef Redness, MIR::FValueRef DyeColor);

	// Whether the post process volumes set the user flag at bit BitIndex (int) (float, 0 or 1). Reports a constant
	// negative index.
	UE_API MIR::FValueRef PostVolumeUserFlagTest(MIR::FValueRef BitIndex);

	// UV (float2) mapped to the UV of the AR passthrough camera (float2).
	UE_API MIR::FValueRef MapARPassthroughCameraUV(MIR::FValueRef UV);

	// The offset of a SpeedTree vertex (float3), in the vertex stage: Geometry, Wind and LOD (int) are an
	// ESpeedTreeGeometryType, an ESpeedTreeWindType and an ESpeedTreeLODType; ExtraBend (float3, world space) bends it
	// more if bUseExtraBend, zero if null.
	UE_API MIR::FValueRef SpeedTree(MIR::FValueRef Geometry, MIR::FValueRef Wind, MIR::FValueRef LOD, float BillboardThreshold, bool bUseExtraBend, MIR::FValueRef ExtraBend, bool bAccurateWindVelocities);

	// The shading model Model (int), for the ShadingModel material attribute; the default lit one where the platform masks
	// it out.
	UE_API MIR::FValueRef ShadingModel(EMaterialShadingModel Model);

	// Emits elapsed real time in seconds (float); unaffected by game pause.
	UE_API MIR::FValueRef RealTime();

	// Emits +1 for front-facing (non-mirrored) fragments and -1 for mirrored ones (float).
	UE_API MIR::FValueRef UnMirrored();

	// Emits the current frame index modulo 8 (int), for temporal/dither effects.
	UE_API MIR::FValueRef StateFrameIndexMod8();

	// Emits whether the material is currently being rendered into a global illumination pass (bool).
	UE_API MIR::FValueRef GIReplaceState();

	// Emits the illuminance (color) of the scene's main directional light (float3).
	UE_API MIR::FValueRef MainDirectionalLightIlluminance();

	// Emits the world-space direction toward the scene's main directional light (float3).
	UE_API MIR::FValueRef MainDirectionalLightDirection();

	// Emits the screen-space ddx of the decal's texture coordinates (float2).
	UE_API MIR::FValueRef DecalDDX();

	// Emits the screen-space ddy of the decal's texture coordinates (float2).
	UE_API MIR::FValueRef DecalDDY();

	// Emits the black-body radiation color for the given temperature in Kelvin (float3).
	UE_API MIR::FValueRef BlackBody(MIR::FValueRef Temperature);

	// Emits the Fresnel term (float); a null Normal defaults to the world-space pixel normal.
	UE_API MIR::FValueRef Fresnel(MIR::FValueRef Normal, MIR::FValueRef Exponent, MIR::FValueRef BaseReflectFraction);

	// Emits and returns the Texture Coordinates value with given index (i.e. TexCoord0, TexCoord1, etc).
	// Note: returned type is a float2
	UE_API MIR::FValueRef TexCoord(int32 Index);

	// Wraps a UV value with a pass-through marker extern whose Analyze callback sets the PotentiallyManipulateTexCoords flag.
	UE_API MIR::FValueRef PotentiallyManipulatedTexCoord(MIR::FValueRef SourceUV);

	// Emits and returns the local space position (float3) for the requested origin and offset mode.
	UE_API MIR::FValueRef LocalPosition(ELocalPositionOrigin LocalOrigin, EPositionIncludedOffsets IncludedOffsets);

	// Emits and returns the world space position for the requested offset mode. 
	// Returned type is a float3 (camera-relative variants) or double3 (absolute variants).
	UE_API MIR::FValueRef WorldPosition(EWorldPositionIncludedOffsets WorldPositionShaderOffset);

	// Sanitizes to correct float/double type and returns InWorldPosition if it is valid.
	// Otherwise emits and returns the world position with appropriate camera relative or absolute origin.
	UE_API MIR::FValueRef WorldPositionOrDefault(MIR::FValueRef InWorldPosition, EPositionOrigin PositionOrigin);

	enum class EActorOrObjectPosition
	{
		Actor, Object,
	};

	// Emits and returns the actor's or object's world space position. Returned type is float3
	// (CameraRelative) or double3 (Absolute). The HLSL composes
	// Get[Previous]<Actor|Object>[Translated]WorldPosition(Parameters) based on emission context
	// (previous frame, differential). Object has no previous-frame variant.
	UE_API MIR::FValueRef ActorOrObjectPosition(EActorOrObjectPosition Mode, EPositionOrigin Origin);

	// Emits and returns the world space pixel normal value (float3).
	UE_API MIR::FValueRef PixelNormalWS();

	// Emits an exposed view property (camera position, view size, field of view, …); bInvProperty returns its inverse.
	UE_API MIR::FValueRef ViewProperty(EMaterialExposedViewProperty Property, bool bInvProperty = false);

	// Emits and returns the vertex normal value (float3).
	UE_API MIR::FValueRef VertexNormal();

	// Emits and returns the vertex tangent value (float3).
	UE_API MIR::FValueRef VertexTangent();

	// Emits and returns the custom primitive data value with given index (float).
	// SourceExpression is the expression requesting the data, if any. In the compatibility mode it is used to
	// match the legacy UI domain check, which only tests the expression's own material.
	UE_API MIR::FValueRef CustomPrimitiveDataFloat1(int32 Index, const UMaterialExpression* SourceExpression = nullptr);

	// Emits and returns the custom primitive data value starting from given index (float4).
	// This is equivalent to `Vector4(CustomPrimitiveDataFloat1(10), ..., CustomPrimitiveDataFloat1(13))`.
	UE_API MIR::FValueRef CustomPrimitiveDataFloat4(int32 Index, const UMaterialExpression* SourceExpression = nullptr);

	/*---------------------------------- Material outputs ------------------------------*/

	// Material output a root output implements.
	struct FOutputInfo
	{
		// The material property set, MP_CustomOutput for custom outputs.
		EMaterialProperty Property;

		// Whether the output is evaluated per-vertex or per-pixel.
		EMaterialOutputFrequency Frequency;
	};

	// Models a group of custom outputs.
	// Custom outputs are user-created and supplement the base outputs in the material (Normal, BaseColor, etc)
	struct FCustomOutputGroup
	{
		// Name of the custom output group, e.g. "TangentOutput".
		FStringView Name;

		// The number of declared output slots in this group, including any that were skipped by the caller.
		int32 NumOutputs;

		// The number of slots actually emitted for this group.
		// May be less than NumOutputs when callers passed empty FValueRefs into SetCustomOutputs to skip slots.
		int32 NumEmittedOutputs;

		// The index in GetCustomOutputs() of the first output in this group.
		// E.g. the index of "TangentOutput0"
		int32 CustomOutputInstructionsBegin;

		// The group's own entry point, or INDEX_NONE when evaluated in the stage entry point.
		int32 EntryPointIndex = INDEX_NONE;
	};

	// Description of a single custom output.
	struct FCustomOutput
	{
		// Name of the individual custom output, e.g. "TangentOutput0".
		FStringView Name;

		// Type of the custom output value.
		MIR::FType Type;

		// Whether this output is evaluated per-vertex or per-pixel.
		EMaterialOutputFrequency Frequency;

		// The output's own entry point evaluated by its getter, or INDEX_NONE when evaluated in the stage entry point.
		int32 EntryPointIndex = INDEX_NONE;
	};

	// Emits the root outputs setting the material attribute with given property to given argument.
	// Returns a representative output Arg after StageSwitch peeling was applied (pixel or vertex specific output).
	// This is the value that actually gets analyzed/lowered in the entry point output graph, so callers recording
	// connection insights should use it rather than the original StageSwitch.
	UE_API MIR::FValue* SetMaterialOutput(EMaterialProperty Property, MIR::FValueRef Arg);

	// Emits a group of custom outputs.
	// This function emits a new custom output group made of a number of custom outputs. The function emits root outputs
	// for each argument in Args, giving each the specified group name appended by the output index (e.g.
	// "TangentOutput0" for a group named "TangentOutput").
	// The type of each custom output is inferred by the type of the argument value it is set to, therefore make sure
	// you cast each output argument to the desired type before calling this function.
	UE_API void SetCustomOutputs(FStringView Name, TConstArrayView<MIR::FValueRef> Args, EMaterialOutputFrequency Frequency);
	UE_API void SetCustomOutputs(FStringView Name, TConstArrayView<MIR::FValueRef> Args, EMaterialOutputFrequency Frequency, TConstArrayView<bool> DedicatedEntryPointFlags);
	UE_API void SetCustomOutputs(FStringView Name, TConstArrayView<MIR::FValueRef> Args, EMaterialOutputFrequency Frequency, EMaterialCustomOutputEvaluation Evaluation);

	/*---------------------------------- Initialization --------------------------------*/

	// Sets what the emitter emits for and declares the material entry points and the MaterialAttributes aggregate in the
	// module, before any expression is built. Params must outlive the emitter. UserData is the sidecar data written by
	// expression Build() implementations, read back by the module analysis.
	UE_API void Initialize(const FMaterialModuleParams& Params, MIR::FUserData& UserData);

	// Sets the expression graph inputs, outputs and subgraph scopes resolve against, null when none is being built.
	UE_API void SetGraph(FMaterialGraph* InGraph);

	/*---------------------------------- Error handling --------------------------------*/

	// Reports an error now in every profile and puts the emitter in the error state. For structural errors of a caller
	// that has no value to carry the error, which Error() defers into in compatibility mode.
	UE_API void ReportImmediateError(FStringView InMessage);

private:
	// The expression graph being built, see SetGraph().
	FMaterialGraph* Graph{};

	// What the module is generated for, see Initialize().
	const FMaterialModuleParams* ModuleParams{};

	UMaterialInterface* MaterialInterface{};

	// The base material of the interface being translated.
	UMaterial* BaseMaterial{};

	// Returns the parameter with the given name of the parameter owner of the current subgraph.
	FMaterialParameterInfo GetUniformParameterInfo(FName Name) const;

	MIR::FValueRef EmitTextureUniform(FName Name, UObject* TextureObject, MIR::FType Type, EMaterialSamplerType SamplerType, int32 Element = 0);
	MIR::FValueRef EmitTextureCollectionUniform(FName Name, UTextureCollection* TextureCollection, MIR::FType Type);

	// Declares the MaterialAttributes aggregate, the MIR equivalent of MaterialAttributesAggregate::Get().
	const MIR::FAggregate* DeclareMaterialAttributesAggregate();

	// Turns a requested input value into a value reference and emitter state. bPassthrough marks a resolved value as
	// passed through from its producer, see FValueRef::bPassthrough.
	MIR::FValueRef ResolveRequestedInput(const FExpressionInput* Input, TOptional<MIR::FValue*> Result, bool bPassthrough);

	// Shared implementation of the SetCustomOutputs overloads.
	void EmitCustomOutputs(FStringView Name, TConstArrayView<MIR::FValueRef> Args, EMaterialOutputFrequency Frequency, TConstArrayView<bool> DedicatedEntryPointFlags, EMaterialCustomOutputEvaluation Evaluation);
};

// Queries of the material translation, which emit nothing.
namespace MaterialTranslation
{
	// Returns the texture object represented by a texture value, when one exists.
	UE_API UObject* GetTextureObject(MIR::FValueRef Value);

	// Returns the uniform texture reference represented by a texture value.
	UE_API MIR::FValueRef GetTextureUniformValue(MIR::FValueRef Value);

	// Returns the index of the texture a texture value binds among the textures the material references, INDEX_NONE
	// when it has none.
	UE_API int32 GetTextureReferenceIndex(const MIR::FModule& Module, const MIR::FValue* Value);

	// Returns the material value type represented by a texture object.
	UE_API EMaterialValueType GetTextureMaterialValueType(const UObject* TextureObject);

	// Inverse of FMaterialEmitter::TypeFromMaterialValue. Returns the EMaterialValueType that best matches the given MIR
	// type, or MCT_Unknown when no exact mapping exists. Useful when an MIR value has no backing UObject (e.g. textures
	// produced by an FExtern) and the legacy material API still needs an EMaterialValueType.
	UE_API EMaterialValueType MaterialValueTypeFromMIRType(MIR::FType Type);

	// Returns the MaterialAttributes aggregate declared in Module.
	UE_API const MIR::FAggregate* GetMaterialAttributesAggregate(const MIR::FModule& Module);

	// Returns the material output the given root output of Module implements, or null if it implements none.
	UE_API const FMaterialEmitter::FOutputInfo* FindOutputInfo(const MIR::FModule& Module, const MIR::FInstruction* Output);

	// Returns the custom output groups emitted into Module.
	UE_API TConstArrayView<FMaterialEmitter::FCustomOutputGroup> GetCustomOutputGroups(const MIR::FModule& Module);

	// Returns the custom outputs emitted into Module, see FCustomOutputGroup::CustomOutputInstructionsBegin.
	UE_API TConstArrayView<FMaterialEmitter::FCustomOutput> GetCustomOutputs(const MIR::FModule& Module);

	// The type of the objects of Kind, e.g. FMaterialCacheTag.
	UE_API MIR::FType GetObjectType(EMaterialObject Kind);

	// The type of the scene textures, FSceneTexture, an object whose HLSL is its id.
	UE_API MIR::FType GetSceneTextureType();

	// An external code declaration of BaseMaterialExpressions.ini, which FMaterialEmitter::ExternFromMaterialDecl emits: its
	// name, its number of arguments and the type of the value it returns.
	struct FExternalCodeDeclarationInfo
	{
		FName Name;
		int32 NumArguments = 0;
		EMaterialValueType ReturnType = MCT_Unknown;
	};

	// The external code declarations a material can call, in the order BaseMaterialExpressions.ini lists them.
	UE_API TArray<FExternalCodeDeclarationInfo> GetExternalCodeDeclarations();

	// The object of Kind Value is, null if it is none.
	UE_API const FMaterialObject* GetObject(MIR::FValueRef Value, EMaterialObject Kind);

	// FHairAttributes, the struct of the attributes of a hair strand. Shared by every module.
	UE_API const MIR::FAggregate* GetHairAttributesAggregate();

	// FNoiseOptions: the members of FMaterialEmitter::FNoiseParams in order, without their b prefix, the function an int,
	// with the same defaults. Shared by every module.
	UE_API const MIR::FAggregate* GetNoiseOptionsAggregate();
}


#undef UE_API

#endif // WITH_EDITOR
