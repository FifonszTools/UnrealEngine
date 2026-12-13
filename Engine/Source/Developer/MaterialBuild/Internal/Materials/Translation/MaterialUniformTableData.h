// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#if WITH_EDITOR

#include "Containers/StringView.h"
#include "CoreTypes.h"
#include "Materials/Translation/MaterialReferencedTextures.h"
#include "Materials/Translation/MaterialUniforms.h"
#include "Misc/Optional.h"
#include "MIR/MIRCommon.h"
#include "MIR/MIRUniforms.h"
#include "Templates/UniquePtr.h"

#define UE_API MATERIALBUILD_API

class FMaterialUniformTable;
class UObject;
class UTextureCollection;
struct FMaterialModuleData;

namespace MIR
{
	struct FExternAnalysisContext;
	struct FExternPrinterHLSL;
}

struct FMaterialTableResourceRead;

// The part of the preshader buffer a float4 slot is in. A slot index is relative to its region.
enum class EMaterialPreshaderRegion : uint8
{
	Full,
	HalfHead,
	HalfTail,
};

// The resources VT, virtual collections and sparse volume textures print.
// The index is the row of the virtual texture, stack, collection or sparse volume texture in the uniform table.
// The uniforms the renderer packs for them are primitive uniforms of the table, printed like any other.
enum class EMaterialTableResource : uint8
{
	VirtualTexturePhysical, VirtualTexturePhysicalSampler,
	VirtualTexturePageTable0, VirtualTexturePageTable1, VirtualTexturePageTableIndirection,
	VirtualTextureCollection, VirtualTextureCollectionPageTable, VirtualTextureCollectionPhysical,
	VirtualTextureCollectionSampler,
	SparseVolumeTexturePageTable, SparseVolumeTexturePhysicalA, SparseVolumeTexturePhysicalB,
	SparseVolumeTexturePhysicalSampler,
};

// A group of uniforms laid out together: what each uniform reads, the MIR uniform table they are declared on, the material
// uniform table they register into, the texture index space their textures are bound through, and how reads of them are printed
// The base implementation prints reads of the material uniform buffer.
class FMaterialUniformTableData
{
public:
	// InUniformTable is the table the uniforms register into. It must outlive the table data.
	FMaterialUniformTableData(FMaterialModuleData& InModuleData, FMaterialUniformTable& InUniformTable);

	// The uniforms register into a table the table data owns.
	// Exported, with the destructor, only for Engine's uniform table data tests, which build table data on their own.
	UE_API explicit FMaterialUniformTableData(FMaterialModuleData& InModuleData);

	UE_API virtual ~FMaterialUniformTableData();
	UE_NONCOPYABLE(FMaterialUniformTableData);

	// The index of the table data in its module data, see FMaterialModuleData::GetAllUniformTableData(). INDEX_NONE until
	// the module data holds it.
	int32 GetIndex() const
	{
		return Index;
	}

	bool IsRoot() const
	{
		return Index == 0;
	}

	// The MIR uniform table the uniforms are declared on.
	MIR::FUniformTableId GetTable() const
	{
		return Sources.Table;
	}

	// What provides the value of each uniform declared on the table, and the rows its texture uniforms got in it.
	// Sources.Table is the MIR uniform table, whose uniform ids name it.
	FMaterialUniformSources Sources;

	FMaterialUniformTable& GetUniformTable()
	{
		return UniformTable;
	}

	FMaterialUniformTable const& GetUniformTable() const
	{
		return UniformTable;
	}

	// The texture index space of a table data that owns it. Unset for a material translation, whose indices point into the
	// referenced textures of the material.
	TOptional<FMaterialReferencedTextures> OwnedReferencedTextures;

	// Returns the index of a texture in the texture index space, INDEX_NONE if it is not in it.
	UE_API int32 FindTextureIndex(UObject* InTexture) const;

	// Returns the index of a texture collection in the texture index space, INDEX_NONE if it is not in it.
	int32 FindTextureCollectionIndex(UTextureCollection* InTextureCollection) const;

	// Returns the index a texture uniform binds its texture with. Same as FindTextureIndex, except that with
	// OwnedReferencedTextures set a texture it does not hold yet is appended. Called when the uniforms are registered.
	UE_API int32 ResolveTextureIndex(UObject* InTexture);

	// Returns the index a texture collection uniform binds its collection with, see ResolveTextureIndex.
	int32 ResolveTextureCollectionIndex(UTextureCollection* InTextureCollection);

	// Appends the float4 slot InSlotIndex of a region, without swizzle. Root: "__Material_UB__.PreshaderBuffer[3]",
	// "__Material_UB_VS__.PreshaderBuffer[3]" in the vertex stage, same prefixes for the methods below.
	virtual void AppendPreshaderSlotHLSL(FString& OutHLSL, MIR::EStage InStage, EMaterialPreshaderRegion InRegion, uint32 InSlotIndex) const;

	// Appends the texture bound at InUniformIndex among the ones of its type. Root: "__Material_UB__.Texture2D_0".
	virtual void AppendTextureHLSL(FString& OutHLSL, MIR::EStage InStage, FStringView InTypeName, int32 InUniformIndex) const;

	// Appends the sampler that goes with that texture. Root: "__Material_UB__.Texture2D_0Sampler".
	virtual void AppendTextureSamplerHLSL(FString& OutHLSL, MIR::EStage InStage, FStringView InTypeName, int32 InUniformIndex) const;

	// Appends the texture collection bound at InUniformIndex. Root: "__Material_UB__.TextureCollection_0".
	virtual void AppendTextureCollectionHLSL(FString& OutHLSL, MIR::EStage InStage, int32 InUniformIndex) const;

	// Appends a VT or virtual collection member. Root: "__Material_UB__.VirtualTexturePhysical_0",
	// "__Material_UB__.VirtualTexturePhysical_0Sampler", "__Material_UB__.VirtualTexturePageTable0_0",
	// "__Material_UB__.VirtualTexturePageTable1_0", "__Material_UB__.VirtualTexturePageTableIndirection_0",
	// "__Material_UB__.TextureCollection_0", "__Material_UB__.TextureCollectionPageTable_0",
	// "__Material_UB__.TextureCollectionPhysical_0" and "__Material_UB__.TextureCollectionSampler_0".
	virtual void AppendResourceHLSL(FString& OutHLSL, MIR::EStage InStage, EMaterialTableResource InResource, int32 InIndex) const;

	// Returns the virtual path of the shader file declaring what the reads of the table print as, null when the material
	// template declares it, as it does for the root.
	virtual TCHAR const* GetShaderIncludePath() const { return nullptr; }

	// Returns the read of a resource AppendResourceHLSL prints, to stream into an extern printer, which gives the stage.
	UE_API FMaterialTableResourceRead Resource(const EMaterialTableResource InResource, const int32 InIndex) const;

	// The number of virtual texture feedback requests the code reading the table makes. Set by the virtual texture post analysis.
	int32 NumVirtualTextureFeedbackRequests = 0;

private:
	friend struct FMaterialModuleData;

	int32 Index = INDEX_NONE;
	FMaterialModuleData& ModuleData;

	// Set when the table data owns the table, declared before UniformTable so that it is constructed first.
	TUniquePtr<FMaterialUniformTable> OwnedUniformTable;
	FMaterialUniformTable& UniformTable;
};

// The table data of the extern being analyzed or printed: the one of the uniform table of the entry point analyzing or
// printing it, which it declares its uniforms in and whose resources it prints.
UE_API FMaterialUniformTableData& GetMaterialUniformTableData(MIR::FExternAnalysisContext& InContext);
UE_API FMaterialUniformTableData const& GetMaterialUniformTableData(MIR::FExternPrinterHLSL const& InPrinter);

// A resource of a uniform table, see FMaterialUniformTableData::Resource(). It refers to the table data, so it is
// streamed in the statement that makes it.
struct FMaterialTableResourceRead
{
	FMaterialUniformTableData const& TableData;
	EMaterialTableResource Resource;
	int32 Index;
};

// Prints the resource InRead reads, the way its table data spells it in the stage of the printer.
UE_API MIR::FExternPrinterHLSL& operator<<(MIR::FExternPrinterHLSL& Printer, FMaterialTableResourceRead const& InRead);

#undef UE_API

#endif // WITH_EDITOR
