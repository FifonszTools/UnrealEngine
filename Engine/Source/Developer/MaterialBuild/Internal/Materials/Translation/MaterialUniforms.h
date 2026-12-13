// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#if WITH_EDITOR

#include "Containers/Array.h"
#include "Containers/Map.h"
#include "Engine/TextureDefines.h"
#include "Materials/MaterialParameters.h"
#include "Materials/Translation/MaterialEmitter.h"
#include "MIR/MIRTypes.h"
#include "MIR/MIRUniforms.h"

#define UE_API MATERIALBUILD_API

class FMaterialFrontend;
class UObject;

namespace MIR
{
	class FModule;
	struct FExternAnalysisContext;
	struct FExternPrinterHLSL;
	struct FModuleAnalysisResult;
	struct FValue;
}

// What provides the value of a uniform of a material.
struct FMaterialUniformSource
{
	MIR::FType Type;

	// The parameter the value is read from, with its owner (a material layer or blend, none for global parameters).
	// The name is None for a texture or texture collection no parameter overrides, and for a source that is no parameter.
	FMaterialParameterInfo ParameterInfo;

	// Numeric parameter: its default value, a constant.
	const MIR::FValue* DefaultValue = nullptr;

	// Numeric parameter: the kind of material parameter it is, None for the kind matching Type.
	EMaterialParameterType ParameterType = EMaterialParameterType::None;

	// Texture or texture collection: the object bound by default.
	UObject* DefaultObject = nullptr;

	// A source that is no parameter: the uniform value it is of, or the id of the stack it is of.
	EMaterialUniformSourceKind Kind = EMaterialUniformSourceKind::Parameter;
	const MIR::FValue* Owner = nullptr;
	int32 Id = 0;

	// Which of the vectors of the source the uniform holds, or which of the uniforms declared for DefaultObject it is.
	int32 Element = 0;

	bool operator==(const FMaterialUniformSource& Other) const = default;

	friend uint32 GetTypeHash(const FMaterialUniformSource& Source);
};

// The uniforms a table data declares and what each one reads.
// Uniform ids are only unique within their uniform table, so each table data has its own sources.
struct FMaterialUniformSources
{
	// The uniform table of the module the uniforms are declared on.
	MIR::FUniformTableId Table;

	// Returns the uniform value emitted for Source, null if none was.
	MIR::FValue* FindUniform(const FMaterialUniformSource& Source) const { return Uniforms.FindRef(Source); }

	// Records Uniform as the uniform value emitted for Source. SamplerType is the sampler type a texture is declared with.
	void Add(const FMaterialUniformSource& Source, MIR::FValue* Uniform, EMaterialSamplerType SamplerType = SAMPLERTYPE_MAX);

	// Returns the source of a uniform value, null if it has none.
	const FMaterialUniformSource* FindSource(const MIR::FValue* Uniform) const { return Sources.Find(Uniform); }

	// Returns the source of a uniform value, which must have one.
	const FMaterialUniformSource& GetSource(const MIR::FValue* Uniform) const { return Sources.FindChecked(Uniform); }

	// Returns the sampler type the texture Uniform was first declared with, SAMPLERTYPE_MAX if none.
	EMaterialSamplerType GetSamplerType(const MIR::FValue* Uniform) const;

	// Returns the uniform an extern declared for Source during analysis, invalid if none did.
	MIR::FPrimitiveUniformId FindDeclaredPrimitive(const FMaterialUniformSource& Source) const;
	MIR::FTextureUniformId FindDeclaredTexture(const FMaterialUniformSource& Source) const;

	void AddDeclared(const FMaterialUniformSource& Source, MIR::FPrimitiveUniformId Uniform);
	void AddDeclared(const FMaterialUniformSource& Source, MIR::FTextureUniformId Uniform);

	// Returns the source of a uniform of the uniform table of the module.
	const FMaterialUniformSource& GetSource(const MIR::FPrimitiveUniform& Uniform, MIR::FPrimitiveUniformId Id) const;
	const FMaterialUniformSource& GetSource(const MIR::FTextureUniform& Uniform, MIR::FTextureUniformId Id) const;

	// Returns the index of the row a texture uniform has in the uniform table of the material among the ones of its
	// kind, INDEX_NONE if it has none.
	int32 GetTextureRow(MIR::FTextureUniformId Uniform) const;
	void SetTextureRow(MIR::FTextureUniformId Uniform, int32 Row);

private:
	TMap<FMaterialUniformSource, MIR::FValue*> Uniforms;
	TMap<const MIR::FValue*, FMaterialUniformSource> Sources;
	TMap<const MIR::FValue*, EMaterialSamplerType> SamplerTypes;

	// The index of a declared uniform among the primitive or the texture uniforms, depending on the type of its source.
	TMap<FMaterialUniformSource, int32> DeclaredUniforms;
	TMap<int32, FMaterialUniformSource> DeclaredPrimitiveSources;
	TMap<int32, FMaterialUniformSource> DeclaredTextureSources;

	TArray<int32> TextureRows;
};

namespace MaterialTranslation
{

// Returns the uniform holding what the renderer packs for a source, which the extern being analyzed reads. The first
// extern reading it declares it.
UE_API MIR::FPrimitiveUniformId ReadPackedUniform(MIR::FExternAnalysisContext& Context, EMaterialUniformSourceKind Kind, const MIR::FValue* Owner, int32 Id = 0, int32 Element = 0);

// Returns the uniform an extern declared for what the renderer packs for a source, in the table data of the extern InPrinter prints.
UE_API MIR::FPrimitiveUniformId GetPackedUniform(MIR::FExternPrinterHLSL const& InPrinter, EMaterialUniformSourceKind Kind, const MIR::FValue* Owner, int32 Id = 0, int32 Element = 0);

// Returns the uniform of the textures of the stack with the given id, which the extern being analyzed reads. The first
// extern reading it declares it.
UE_API MIR::FTextureUniformId ReadTextureUniform(MIR::FExternAnalysisContext& Context, MIR::FType Type, EMaterialUniformSourceKind Kind, int32 Id);

// Returns the index of the row the uniform table of the extern InPrinter prints has for the textures of the stack with the given id.
UE_API int32 GetTextureRow(MIR::FExternPrinterHLSL const& InPrinter, MIR::FType Type, EMaterialUniformSourceKind Kind, int32 Id);

// Returns the index of the row the uniform table of a texture uniform value has for its texture.
UE_API int32 GetTextureRow(const MIR::FModule& Module, const MIR::FValue* TextureUniform);

// Records where the uniforms of each uniform table of an analyzed module are in its buffer and what provides the value
// of each in its material uniform table, along with its preshader.
// The root table data fills the uniform table of the compilation output.
// Uniforms the material has no value for are module errors.
void RegisterMaterialUniforms(MIR::FModule& Module, const MIR::FModuleAnalysisResult& Analysis, FMaterialFrontend& Frontend);

// Records the parameter collections the module reads in the uniform table of its compilation output.
void RegisterMaterialParameterCollections(MIR::FModule& Module);

} // namespace MaterialTranslation

#undef UE_API

#endif // WITH_EDITOR
