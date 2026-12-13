// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Materials/Translation/MaterialLayerTranslation.h"

#if WITH_EDITOR

#include "DataDrivenShaderPlatformInfo.h"
#include "MaterialDomain.h"
#include "Materials/Material.h"
#include "Materials/MaterialAggregate.h"
#include "Materials/MaterialAttributesAggregate.h"
#include "Materials/MaterialExpressionFunctionOutput.h"
#include "Materials/MaterialExpressionMaterialFunctionCall.h"
#include "Materials/MaterialFunctionInterface.h"
#include "Materials/Translation/ITextureKindTranslator.h"
#include "Materials/Translation/MaterialEmitter.h"
#include "Materials/Translation/MaterialModuleData.h"
#include "Materials/Translation/MaterialTranslator_MIR.h"
#include "Materials/Translation/MaterialUniformTableData.h"
#include "Materials/Translation/MaterialUniforms.h"
#include "Materials/Translation/SubstrateTranslation.h"
#include "Materials/Translation/Utility.h"
#include "MIR/MIRModule.h"
#include "MIR/MIRTypes.h"
#include "MIR/MIRValues.h"
#include "Misc/ScopeExit.h"
#include "Templates/UniquePtr.h"

namespace MaterialTranslation::Private
{

// The name of the int parameter the graph function of a material layer selects its layer with. Reads of the uniforms
// of the layer are printed as dynamic layer accessor calls on it.
static constexpr TCHAR const* MaterialLayerSlotParameterName = TEXT("Slot");

// The table data of a material layer: owns its uniform table and its texture index space, and prints reads as dynamic
// layer accessor calls on the Slot parameter of the enclosing graph function, for instance "DL_Load(Slot, 3)".
// The table of a layer has no half precision regions.
class FMaterialLayerUniformTableData final : public FMaterialUniformTableData
{
public:
	explicit FMaterialLayerUniformTableData(FMaterialModuleData& InModuleData)
		: FMaterialUniformTableData(InModuleData)
	{
		OwnedReferencedTextures.Emplace();
	}

	// "DL_Load(Slot, 3)". The region must be the full one.
	virtual void AppendPreshaderSlotHLSL(FString& OutHLSL, MIR::EStage InStage, EMaterialPreshaderRegion InRegion, uint32 InSlotIndex) const override;

	// "DL_Texture2D(Slot, 0)".
	virtual void AppendTextureHLSL(FString& OutHLSL, MIR::EStage InStage, FStringView InTypeName, int32 InUniformIndex) const override;

	// "DL_Texture2DSampler(Slot, 0)".
	virtual void AppendTextureSamplerHLSL(FString& OutHLSL, MIR::EStage InStage, FStringView InTypeName, int32 InUniformIndex) const override;

	// "DL_TextureCollection(Slot, 0)".
	virtual void AppendTextureCollectionHLSL(FString& OutHLSL, MIR::EStage InStage, int32 InUniformIndex) const override;

	// "DL_VTPhysical(Slot, 0)", "DL_VTPhysicalSampler(Slot, 0)", "DL_VTPageTable0(Slot, 0)", "DL_VTPageTable1(Slot, 0)",
	// "DL_VTPageTableIndirection(Slot, 0)", "DL_VTCollection(Slot, 0)", "DL_SVTPageTable(Slot, 0)" and so on, see
	// EMaterialTableResource.
	virtual void AppendResourceHLSL(FString& OutHLSL, MIR::EStage InStage, EMaterialTableResource InResource, int32 InIndex) const override;
};

// Appends "DL_<InName><InSuffix>(Slot, " for the dynamic layer accessor named by InName and InSuffix.
static void AppendLayerAccessorHLSL(FString& OutHLSL, FStringView InName, FStringView InSuffix = FStringView())
{
	OutHLSL += TEXTVIEW("DL_");
	OutHLSL += InName;
	OutHLSL += InSuffix;
	OutHLSL += TEXTVIEW("(");
	OutHLSL += MaterialLayerSlotParameterName;
	OutHLSL += TEXTVIEW(", ");
}

// Appends "DL_<InName>(Slot, <InIndex>)".
static void AppendLayerIndexedAccessorHLSL(FString& OutHLSL, FStringView InName, int32 InIndex)
{
	AppendLayerAccessorHLSL(OutHLSL, InName);
	OutHLSL.AppendInt(InIndex);
	OutHLSL += TEXTVIEW(")");
}

void FMaterialLayerUniformTableData::AppendPreshaderSlotHLSL(FString& OutHLSL, MIR::EStage InStage, EMaterialPreshaderRegion InRegion, uint32 InSlotIndex) const
{
	// A layer table defaults to full precision, so only a value marked up as half lands in a half precision region.
	// Layer buffers have no half precision regions yet.
	ensureMsgf(InRegion == EMaterialPreshaderRegion::Full, TEXT("The table of a material layer has no half precision regions."));
	AppendLayerAccessorHLSL(OutHLSL, TEXTVIEW("Load"));
	OutHLSL.AppendInt(static_cast<int32>(InSlotIndex));
	OutHLSL += TEXTVIEW(")");
}

void FMaterialLayerUniformTableData::AppendTextureHLSL(FString& OutHLSL, MIR::EStage InStage, FStringView InTypeName, int32 InUniformIndex) const
{
	AppendLayerAccessorHLSL(OutHLSL, InTypeName);
	OutHLSL.AppendInt(InUniformIndex);
	OutHLSL += TEXTVIEW(")");
}

void FMaterialLayerUniformTableData::AppendTextureSamplerHLSL(FString& OutHLSL, MIR::EStage InStage, FStringView InTypeName, int32 InUniformIndex) const
{
	AppendLayerAccessorHLSL(OutHLSL, InTypeName, TEXTVIEW("Sampler"));
	OutHLSL.AppendInt(InUniformIndex);
	OutHLSL += TEXTVIEW(")");
}

void FMaterialLayerUniformTableData::AppendTextureCollectionHLSL(FString& OutHLSL, MIR::EStage InStage, int32 InUniformIndex) const
{
	AppendLayerAccessorHLSL(OutHLSL, TEXTVIEW("TextureCollection"));
	OutHLSL.AppendInt(InUniformIndex);
	OutHLSL += TEXTVIEW(")");
}

void FMaterialLayerUniformTableData::AppendResourceHLSL(FString& OutHLSL, MIR::EStage InStage, EMaterialTableResource InResource, int32 InIndex) const
{
	switch (InResource)
	{
	case EMaterialTableResource::VirtualTexturePhysical:
		AppendLayerIndexedAccessorHLSL(OutHLSL, TEXTVIEW("VTPhysical"), InIndex);
		break;
	case EMaterialTableResource::VirtualTexturePhysicalSampler:
		AppendLayerIndexedAccessorHLSL(OutHLSL, TEXTVIEW("VTPhysicalSampler"), InIndex);
		break;
	case EMaterialTableResource::VirtualTexturePageTable0:
		AppendLayerIndexedAccessorHLSL(OutHLSL, TEXTVIEW("VTPageTable0"), InIndex);
		break;
	case EMaterialTableResource::VirtualTexturePageTable1:
		AppendLayerIndexedAccessorHLSL(OutHLSL, TEXTVIEW("VTPageTable1"), InIndex);
		break;
	case EMaterialTableResource::VirtualTexturePageTableIndirection:
		AppendLayerIndexedAccessorHLSL(OutHLSL, TEXTVIEW("VTPageTableIndirection"), InIndex);
		break;
	case EMaterialTableResource::VirtualTextureCollection:
		AppendLayerIndexedAccessorHLSL(OutHLSL, TEXTVIEW("VTCollection"), InIndex);
		break;
	case EMaterialTableResource::VirtualTextureCollectionPageTable:
		AppendLayerIndexedAccessorHLSL(OutHLSL, TEXTVIEW("VTCollectionPageTable"), InIndex);
		break;
	case EMaterialTableResource::VirtualTextureCollectionPhysical:
		AppendLayerIndexedAccessorHLSL(OutHLSL, TEXTVIEW("VTCollectionPhysical"), InIndex);
		break;
	case EMaterialTableResource::VirtualTextureCollectionSampler:
		AppendLayerIndexedAccessorHLSL(OutHLSL, TEXTVIEW("VTCollectionSampler"), InIndex);
		break;
	case EMaterialTableResource::SparseVolumeTexturePageTable:
		AppendLayerIndexedAccessorHLSL(OutHLSL, TEXTVIEW("SVTPageTable"), InIndex);
		break;
	case EMaterialTableResource::SparseVolumeTexturePhysicalA:
		AppendLayerIndexedAccessorHLSL(OutHLSL, TEXTVIEW("SVTPhysicalA"), InIndex);
		break;
	case EMaterialTableResource::SparseVolumeTexturePhysicalB:
		AppendLayerIndexedAccessorHLSL(OutHLSL, TEXTVIEW("SVTPhysicalB"), InIndex);
		break;
	case EMaterialTableResource::SparseVolumeTexturePhysicalSampler:
		AppendLayerIndexedAccessorHLSL(OutHLSL, TEXTVIEW("SVTPhysicalSampler"), InIndex);
		break;
	default:
		checkNoEntry();
		break;
	}
}

} // namespace MaterialTranslation::Private

MIR::FFunction* MaterialTranslation::BeginMaterialLayer(FMaterialEmitter& InOutEm, FStringView InName, MIR::FType InReturnType, TConstArrayView<MIR::FFunctionParameter> InParameters)
{
	using namespace MaterialTranslation::Private;

	FMaterialModuleData& ModuleData = FMaterialModuleData::Get(InOutEm.GetModule());
	if (!ModuleData.GetActiveUniformTableData().IsRoot())
	{
		InOutEm.ReportImmediateError(TEXT("Material layers cannot nest, a material layer is already being built."));
		return nullptr;
	}

	// The reads of the uniforms of the layer are printed on its Slot parameter.
	MIR::FFunctionGraphDesc Desc;
	Desc.Name = InName;
	Desc.ReturnType = InReturnType;
	Desc.BodyStage = MIR::Stage_Compute;
	const FName SlotName(MaterialLayerSlotParameterName);
	Desc.PushInputOnlyParameter(SlotName, MIR::FType::MakeIntScalar());
	for (MIR::FFunctionParameter const& Parameter : InParameters)
	{
		// Compared ignoring case, so that no parameter of the layer can be mistaken for its selector.
		if (Parameter.Name == SlotName)
		{
			InOutEm.ReportImmediateError(FString::Printf(TEXT("Material layer '%.*s' cannot have a parameter named '%s', the name is reserved for its slot."), InName.Len(), InName.GetData(), MaterialLayerSlotParameterName));
			return nullptr;
		}
		if (!Desc.PushInputOnlyParameter(Parameter.Name, Parameter.Type))
		{
			InOutEm.ReportImmediateError(FString::Printf(TEXT("Material layer '%.*s' has too many parameters."), InName.Len(), InName.GetData()));
			return nullptr;
		}
	}

	MIR::FFunction* const Layer = InOutEm.BeginFunctionGraph(Desc);
	if (!Layer)
	{
		return nullptr;
	}

	// A layer table is one full precision region with no vertex stage block.
	// Padding is a property of the platform, the same as the root table's.
	MIR::FModule& Module = InOutEm.GetModule();
	const MIR::FUniformTableId RootTable = ModuleData.GetRootUniformTableData().GetTable();
	const bool bPadUniforms = RootTable.IsValid() && Module.GetUniformTable(RootTable).Settings.bPadUniforms;
	const MIR::FUniformTableId Table = Module.AddUniformTable({
		.bDefaultUniformsHalf = false,
		.bVertexStageUniformsFirst = false,
		.bAllowHalfUniforms = false,
		.bPadUniforms = bPadUniforms,
	});

	ModuleData.BeginFunctionUniformTableData(Module, *static_cast<MIR::FFunctionGraph const*>(Layer), MakeUnique<FMaterialLayerUniformTableData>(ModuleData), Table);
	return Layer;
}

bool MaterialTranslation::EndMaterialLayer(FMaterialEmitter& InOutEm, MIR::FFunction* InLayer, MIR::FValueRef InReturnValue)
{
	FMaterialModuleData& ModuleData = FMaterialModuleData::Get(InOutEm.GetModule());
	if (!InLayer || ModuleData.GetActiveUniformTableData().IsRoot())
	{
		InOutEm.ReportImmediateError(TEXT("EndMaterialLayer was called with no material layer being built."));
		return false;
	}
	MIR::FFunctionGraph const& Layer = *static_cast<MIR::FFunctionGraph const*>(InLayer);

	bool bReturned = InReturnValue && !InReturnValue.IsPoison() && InOutEm.EndFunctionGraph(InLayer, InReturnValue);

	// The reads of the uniforms of the layer select it with the Slot parameter of the layer, which a graph function
	// declared inside the layer does not have. Graph functions are added to the module in the order they are begun.
	MIR::FModule& Module = InOutEm.GetModule();
	if (Module.GetFunctionGraphs().Last() != &Layer)
	{
		InOutEm.ReportImmediateError(TEXT("A material layer cannot declare graph functions."));
		bReturned = false;
	}

	ModuleData.EndFunctionUniformTableData(Module, Layer);
	return bReturned;
}

namespace MaterialTranslation::Private
{

// Returns the settings the module of a layer root is generated with: the translation target of InParams, and the
// settings of the default surface material for what expressions read from the material being translated. A layer is
// translated the same way whatever material it ends up in, so no material of the caller takes part.
static FMaterialModuleParams MakeLayerModuleParams(FTranslateMaterialLayerParams const& InParams)
{
	UMaterial* const SettingsMaterial = UMaterial::GetDefaultMaterial(MD_Surface);
	const bool bCompatibilityMode = SettingsMaterial->GetTranslatorProfile() == EMaterialTranslatorProfile::Compatibility;

	return {
		.MaterialInterface = SettingsMaterial,
		.ShaderPlatform = InParams.ShaderPlatform,
		.TargetPlatform = InParams.TargetPlatform,
		.FeatureLevel = GetMaxSupportedFeatureLevel(InParams.ShaderPlatform),
		.QualityLevel = InParams.QualityLevel,
		.BlendMode = SettingsMaterial->GetBlendMode(),
		.MaterialDomain = SettingsMaterial->MaterialDomain,
		.ShadingModels = SettingsMaterial->GetShadingModels(),
		.bIsShadingModelFromMaterialExpression = SettingsMaterial->IsShadingModelFromMaterialExpression(),
		.bCompatibilityMode = bCompatibilityMode,
		.bBreakLoopsPerOutput = bCompatibilityMode,
	};
}

// Crawls the expression graph of the layer root from its output, calling Build() on each expression, and returns the
// MaterialAttributes value it produces. A poison value is returned as is, it carries its own deferred error.
// Returns null after reporting an error.
static MIR::FValue* BuildLayerAttributes(FTranslation& InOutT, UMaterialFunctionInterface& InLayerRoot, FExpressionInput& OutLayerRootInput)
{
	TArray<FFunctionExpressionInput> FunctionInputs;
	TArray<FFunctionExpressionOutput> FunctionOutputs;
	InLayerRoot.GetInputsAndOutputs(FunctionInputs, FunctionOutputs);
	if (FunctionOutputs.Num() != 1)
	{
		InOutT.Frontend.AddError(nullptr, FString::Printf(TEXT("Layer root '%s' must have exactly one output (it has %d)."), *InLayerRoot.GetName(), FunctionOutputs.Num()));
		return nullptr;
	}

	// A function output expression has a single bypass output.
	OutLayerRootInput.Connect(0, FunctionOutputs[0].ExpressionOutput.Get());

	// Like the material outputs, the root output is requested again after each drain of the build stack, as subgraphs
	// declared meanwhile change how it resolves.
	InOutT.Graph->ResetToRootScope();
	TOptional<MIR::FValue*> RootValue = InOutT.Graph->RequestInputValue(&OutLayerRootInput);
	do
	{
		BuildExpressionStack(InOutT);
		InOutT.Graph->ResetToRootScope();
		RootValue = InOutT.Graph->RequestInputValue(&OutLayerRootInput);
	}
	while (!InOutT.Frontend.HasErrors() && !InOutT.Graph->ExpressionStack.IsEmpty());

	if (InOutT.Frontend.HasErrors())
	{
		return nullptr;
	}

	// The Material Cache tag and field stacks, and the outputs its write nodes defer, belong to the material being
	// rendered, a palette has no way to merge them across layers yet.
	if (MaterialTranslation::GetTextureKindTranslator().UsesMaterialCache(*InOutT.Module))
	{
		InOutT.Frontend.AddError(nullptr, FString::Printf(TEXT("Layer root '%s' uses the Material Cache, which layers do not support."), *InLayerRoot.GetName()));
		return nullptr;
	}

	MIR::FValue* const MaterialAttributesValue = RootValue.Get(nullptr);
	if (!MaterialAttributesValue)
	{
		InOutT.Frontend.AddError(nullptr, FString::Printf(TEXT("Layer root '%s' has no value connected to its output."), *InLayerRoot.GetName()));
		return nullptr;
	}

	if (!MaterialAttributesValue->Type.IsPoison() && !InOutT.Emitter.IsMaterialAttributes(MaterialAttributesValue->Type))
	{
		InOutT.Frontend.AddError(nullptr, FString::Printf(TEXT("The output of layer root '%s' is not a MaterialAttributes value (it is a '%s' instead)."), *InLayerRoot.GetName(), *MaterialAttributesValue->Type.GetSpelling()));
		return nullptr;
	}

	return MaterialAttributesValue;
}

// Returns whether the palette of one outputs the attribute of a material property. The front material is built from the
// Substrate tree of a material, which a layer does not have. The customized UVs belong to the base material: a layer
// reads texture coordinates, it does not define them.
static bool IsLayerOutputProperty(const EMaterialProperty InProperty)
{
	return InProperty != MP_FrontMaterial && !IsMaterialPropertyCustomizedUV(InProperty);
}

// Returns the value the MaterialLayer graph function returns: InAttributes with the precision of each output attribute
// requested, and its customized UVs set to zero, as their default value would make every layer read every texture
// coordinate.
static MIR::FValueRef MakeLayerReturnValue(FMaterialEmitter& InOutEm, MIR::FValueRef InAttributes)
{
	MIR::FAggregate const* const Aggregate = InOutEm.GetMaterialAttributesAggregate();
	TArray<MIR::FAttributeAssignment, TInlineAllocator<8>> ZeroedAttributes;
	for (const EMaterialProperty Property : MaterialAttributesAggregate::GetMaterialProperties())
	{
		const int32 AttributeIndex = MaterialAttributesAggregate::MaterialPropertyToAttributeIndex(Property);
		if (IsMaterialPropertyCustomizedUV(Property))
		{
			MIR::FAggregateAttribute const& Attribute = Aggregate->Attributes[AttributeIndex];
			ZeroedAttributes.Add({ .Name = Attribute.Name, .Value = InOutEm.ConstantZero(Attribute.Type) });
			continue;
		}

		if (IsLayerOutputProperty(Property))
		{
			MaterialTranslation::RequestMaterialPropertyPrecision(InOutEm.Subscript(InAttributes, AttributeIndex), Property);
		}
	}

	return InOutEm.Aggregate(Aggregate, InAttributes, ZeroedAttributes);
}

// Builds the IR graph implementing a layer as a palette of one. The layer root is built as the body of the compute
// stage graph function "MaterialLayer(int Slot)", returning the MaterialAttributes value it produces.
// The root calls it with Slot 0 and outputs each attribute of the result from the compute stage. Unlike a
// material, a layer has no property pins, no Substrate tree and no custom outputs, and nothing the host material would
// add to its outputs. OutLayerTableData is the layer table data. OutLayerBody is the body of the layer function, or null
// when the layer attributes are a poison value and no body was completed. Returns whether the module is still valid.
static bool BuildLayerModule(FTranslation& T, UMaterialFunctionInterface& InLayerRoot, FExpressionInput& OutLayerRootInput, FMaterialUniformTableData*& OutLayerTableData, MIR::FFunctionGraph const*& OutLayerBody)
{
	OutLayerBody = nullptr;

	if (!CanInitializeEmitter(T))
	{
		return false;
	}

	T.Emitter.Initialize(T.Params, T.BuildUserData);

	FMemMark MemMark { FMemStack::Get() };
	T.Graph.Emplace(T.Emitter, T.Frontend, T.Params.bBreakLoopsPerOutput, /*bInUsesMaterialAttributes*/ true, &InLayerRoot);
	T.Emitter.SetGraph(&T.Graph.GetValue());
	ON_SCOPE_EXIT
	{
		T.Frontend.SetCurrentSource(nullptr);
		T.Emitter.SetGraph(nullptr);
	};

	InitializeBuild(T);
	MaterialTranslation::GetSubstrateTranslator().Initialize(T.Emitter, T.Params);

	// Every expression of the layer graph is built while the layer is being built, and the root builds none, so no
	// expression output the graph caches is shared between the body and the root.
	MIR::FFunction* const LayerFunction = BeginMaterialLayer(T.Emitter, TEXTVIEW("MaterialLayer"), T.Emitter.GetMaterialAttributesType());
	if (!LayerFunction)
	{
		return false;
	}
	OutLayerTableData = &T.ModuleData.GetActiveUniformTableData();

	const MIR::FValueRef LayerAttributes = BuildLayerAttributes(T, InLayerRoot, OutLayerRootInput);
	const bool bLayerAttributesValid = LayerAttributes && !LayerAttributes.IsPoison();
	const bool bReturned = EndMaterialLayer(T.Emitter, LayerFunction, bLayerAttributesValid ? MakeLayerReturnValue(T.Emitter, LayerAttributes) : MIR::FValueRef{});

	if (bReturned)
	{
		OutLayerBody = static_cast<MIR::FFunctionGraph const*>(LayerFunction);
	}

	if (!LayerAttributes || (!LayerAttributes.IsPoison() && !bReturned) || T.Frontend.HasErrors())
	{
		return false;
	}

	// A poison value carries its own deferred error, which reports when the root outputs are analyzed, so the root
	// outputs it in place of the call.
	const MIR::FValueRef LayerValue = bReturned ? T.Emitter.Call(LayerFunction, { T.Emitter.ConstantInt(0) }) : LayerAttributes;

	// A body is only called from the stage it is built for, so the attributes are output from the compute stage only.
	const int32 ComputeStageEntryPoint = T.ModuleData.EntryPoints.GetStageEntryPoint(MIR::Stage_Compute);
	for (const EMaterialProperty Property : MaterialAttributesAggregate::GetMaterialProperties())
	{
		if (!IsLayerOutputProperty(Property))
		{
			continue;
		}

		const MIR::FValueRef AttributeValue = T.Emitter.Subscript(LayerValue, MaterialAttributesAggregate::MaterialPropertyToAttributeIndex(Property));
		MaterialTranslation::RequestMaterialPropertyPrecision(AttributeValue, Property);
		T.Emitter.RootOutput(ComputeStageEntryPoint, MaterialAttributesAggregate::GetAttribute(Property)->Name.ToString(), AttributeValue);
	}

	return !T.Frontend.HasErrors();
}

// Reports every read reachable from the return of the layer body InBody that a layer cannot make: a value that declares
// MIR::EGraphProperties::DisabledInLayers, an HLSL function, such as the one of a Custom expression,
// a vertex interpolator, as the layer has no vertex stage to write it from, and the pixel normal (PixelNormalWS), as the
// layer body is one function the material applies the Normal of only after it returns. Graph functions the body calls
// are walked too. The walk follows the uses each value has in the stage of the entry point it is reached from.
static void CheckLayerBodyReads(FTranslation& InOutT, MIR::FFunctionGraph const& InBody)
{
	TSet<MIR::FValue const*> Visited;
	TSet<MIR::FFunction const*> VisitedBodies;
	TArray<TPair<MIR::FValue const*, MIR::EStage>, TInlineAllocator<64>> Stack;

	const auto PushBodyOutputs = [&InOutT, &VisitedBodies, &Stack](MIR::FFunctionGraph const& InFunction)
	{
		bool bAlreadyVisited = false;
		VisitedBodies.Add(&InFunction, &bAlreadyVisited);
		if (bAlreadyVisited)
		{
			return;
		}

		MIR::FModule::FEntryPoint const& EntryPoint = InOutT.Module->GetEntryPoint(InFunction.EntryPointIndex);
		for (MIR::FInstruction const* const Output : EntryPoint.Outputs)
		{
			if (Output)
			{
				Stack.Emplace(static_cast<MIR::FValue const*>(Output), EntryPoint.Stage);
			}
		}
	};

	PushBodyOutputs(InBody);

	while (!Stack.IsEmpty())
	{
		const TPair<MIR::FValue const*, MIR::EStage> Item = Stack.Pop(EAllowShrinking::No);
		MIR::FValue const* const Value = Item.Key;
		const MIR::EStage Stage = Item.Value;

		bool bAlreadyVisited = false;
		Visited.Add(Value, &bAlreadyVisited);
		if (bAlreadyVisited)
		{
			continue;
		}

		if (Value->HasGraphProperties(MIR::EGraphProperties::ReadsPixelNormal))
		{
			InOutT.Frontend.AddError(InOutT.Frontend.FindSource(Value), TEXT("A layer cannot read the pixel normal, such as with PixelNormalWS, the material applies the Normal of the layer only after the layer runs. Read it in the base material and pass it to the layer instead."));
		}

		if (Value->HasGraphProperties(MIR::EGraphProperties::DisabledInLayers))
		{
			InOutT.Frontend.AddError(InOutT.Frontend.FindSource(Value), TEXT("A layer cannot use this expression, a palette stacking several layers cannot compose it. Read it in the base material and pass it to the layer instead."));
		}

		if (MIR::FCall const* const Call = Value->As<MIR::FCall>())
		{
			// MIR cannot see what user code reads, so a palette stacking several layers cannot compose it.
			if (Call->Function->Kind == MIR::FFunctionKind::HLSL)
			{
				InOutT.Frontend.AddError(InOutT.Frontend.FindSource(Value), TEXT("A layer cannot run custom HLSL code, such as a Custom expression."));
			}
			else
			{
				PushBodyOutputs(*static_cast<MIR::FFunctionGraph const*>(Call->Function));
			}
		}
		else if (Value->IsA(MIR::VK_GetVertexInterpolator))
		{
			InOutT.Frontend.AddError(InOutT.Frontend.FindSource(Value), TEXT("A layer cannot use vertex interpolators, it is only evaluated in the compute stage."));
		}

		for (MIR::FValue const* const Use : Value->GetUsesInStage(Stage))
		{
			if (Use)
			{
				Stack.Emplace(Use, Stage);
			}
		}
	}
}

// Analyzes the IR graph built for the layer with the MIR module analyzer, checks what the layer body InLayerBody reads
// (when the body was completed), and collects what the analysis found in the layer table data InOutLayerTableData into
// OutTranslation: the uniforms and the textures they refer to, which the layer owns, and its virtual texture feedback
// count. Returns whether the module is still valid.
static bool AnalyzeLayerModule(FTranslation& T, FMaterialUniformTableData& InOutLayerTableData, MIR::FFunctionGraph const* InLayerBody, FMaterialLayerTranslation& OutTranslation)
{
	checkf(!InOutLayerTableData.IsRoot(), TEXT("A layer is analyzed once its layer table data is built."));

	FMemMark MemMark { FMemStack::Get() };

	const MIR::FModuleAnalysisParams AnalysisParams = MakeModuleAnalysisParams(T);

	MIR::FModuleAnalysisResult Result;
	const bool bAnalyzed = MIR::AnalyzeModule(AnalysisParams, Result);

	// Checked whether the analysis succeeded or not, so a read the layer cannot make is what gets reported.
	if (InLayerBody)
	{
		CheckLayerBodyReads(T, *InLayerBody);
	}

	if (!bAnalyzed || T.Frontend.HasErrors())
	{
		return false;
	}

	MaterialTranslation::RegisterMaterialUniforms(*T.Module, Result, T.Frontend);
	if (T.Frontend.HasErrors())
	{
		return false;
	}

	// Record virtual texture feedback counts from the analyzed graph, per table data.
	MaterialTranslation::GetTextureKindTranslator().PostAnalyze(*T.Module);

	// The layer table data owns its uniform table and its texture index space, the textures of its uniforms were appended
	// as they resolved.
	FMaterialLayerUniformLayout& Layout = OutTranslation.UniformLayout;
	Layout.UniformTable = MoveTemp(InOutLayerTableData.GetUniformTable());
	Layout.ReferencedTextures = MoveTemp(InOutLayerTableData.OwnedReferencedTextures.GetValue());
	Layout.NumVirtualTextureFeedbackRequests = InOutLayerTableData.NumVirtualTextureFeedbackRequests;
	return true;
}

} // namespace MaterialTranslation::Private

bool MaterialTranslation::TranslateMaterialLayer(FTranslateMaterialLayerParams const& InParams, FMaterialLayerTranslation& OutTranslation)
{
	using namespace MaterialTranslation::Private;

	check(IsInGameThread());
	check(InParams.LayerRoot);

	if (InParams.OutCompileErrors)
	{
		InParams.OutCompileErrors->Empty();
	}
	if (InParams.OutErrorExpressions)
	{
		InParams.OutErrorExpressions->Empty();
	}
	OutTranslation = {};

	// Built aside and moved into OutTranslation at the end, so that an owner reporting OutTranslation to the garbage
	// collector never sees it half built.
	FMaterialLayerTranslation Translation;

	MIR::FModule Module;
	FTranslation T{ MakeLayerModuleParams(InParams), Module };

	// Plays the part the property pins of a material play, the graph refers to it until the translation ends.
	FExpressionInput LayerRootInput;
	FMaterialUniformTableData* LayerTableData = nullptr;
	MIR::FFunctionGraph const* LayerBody = nullptr;
	const bool bTranslated = BuildLayerModule(T, *InParams.LayerRoot, LayerRootInput, LayerTableData, LayerBody)
		&& AnalyzeLayerModule(T, *LayerTableData, LayerBody, Translation);
	if (bTranslated)
	{
		OutTranslation = MoveTemp(Translation);
	}
	else
	{
		T.Feedback.Errors = FormatModuleErrors(T.Frontend);
	}

	PublishTranslationFeedback(MoveTemp(T.Feedback), T.Params, InParams.OutCompileErrors, InParams.OutErrorExpressions);
	return bTranslated;
}

#endif // WITH_EDITOR
