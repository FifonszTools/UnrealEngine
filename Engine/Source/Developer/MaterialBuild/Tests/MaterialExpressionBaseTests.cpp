// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

// The expression base, its input structs, the expression collection and the comment expression, in a process without Engine:
// the inputs' native serialization and default value strings, connecting and tracing inputs, what an expression reports about
// its inputs, outputs and owner, and the collection's add and remove. RenderCooker's tests save and load a material with
// expressions, a comment and material inputs, since saving a material needs the cook host RenderCooker registers.
//
// Not run here:
// - Compile, CompilePreview, Build, CompileWithDefault and the Substrate topology functions need a material compiler or emitter,
//   which the Engine translators provide.
// - The shading model and Substrate inputs register no struct ops, so no package reaches their native serializers.
// - GetConnectedOutput is not exported; GetConnectedOutputIndex, which it returns the output of, is tested.
// - GetEditableName and SetEditableName assert unless a subclass that can be renamed overrides them.
// - PostEditChangeProperty with the expression's Material set recompiles that material, which needs a shader platform.
// - Serialize hands the attribute reorder of older versions to the build host, which only Engine's host implements.

#if WITH_LOW_LEVEL_TESTS && UE_LLT_WITH_OWN_TEST_INITIALIZATION && WITH_EDITOR

#include "MaterialExpressionIO.h"
#include "MaterialShared.h"
#include "Materials/Material.h"
#include "Materials/MaterialExpressionCollection.h"
#include "Materials/MaterialExpressionComment.h"
#include "Materials/MaterialExpressionConstant.h"
#include "Materials/MaterialExpressionConstant3Vector.h"
#include "Materials/MaterialExpressionFunctionInput.h"
#include "Materials/MaterialExpressionMultiply.h"
#include "Materials/MaterialExpressionReroute.h"
#include "Materials/MaterialExpressionScalarParameter.h"
#include "Materials/MaterialFunction.h"
#include "Serialization/ObjectReader.h"
#include "Serialization/ObjectWriter.h"
#include "TestHarness.h"
#include "UObject/Class.h"
#include "UObject/CoreObjectVersion.h"
#include "UObject/FortniteMainBranchObjectVersion.h"
#include "UObject/FrameworkObjectVersion.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"
#include "UObject/UnrealType.h"

namespace UE::MaterialBuild::Tests
{

// The native serializer of the /Script/Engine struct StructName; saved packages reach it through the struct ops, as these
// tests do.
static UScriptStruct::ICppStructOps& FindInputStructOps(const TCHAR* StructName)
{
	UScriptStruct* Struct = FindObject<UScriptStruct>(nullptr, *FString::Printf(TEXT("/Script/Engine.%s"), StructName));
	REQUIRE(Struct);
	UScriptStruct::ICppStructOps* StructOps = Struct->GetCppStructOps();
	REQUIRE(StructOps);
	REQUIRE(StructOps->HasSerializer());
	return *StructOps;
}

// Writes Input with its native serializer, then reads it into a default-constructed copy, both with the versions of this build.
template <typename InputType>
static InputType RoundTripInput(const TCHAR* StructName, InputType& Input)
{
	UScriptStruct::ICppStructOps& StructOps = FindInputStructOps(StructName);
	TArray<uint8> Bytes;
	FObjectWriter Writer(Bytes);
	REQUIRE(StructOps.Serialize(Writer, &Input, nullptr, nullptr));
	CHECK(!Writer.IsError());

	// The color input checks the Fortnite main branch version only when loading, so the writer does not record it; a package
	// of this build carries it.
	InputType Loaded;
	FObjectReader Reader(Bytes);
	Reader.SetCustomVersions(Writer.GetCustomVersions());
	Reader.SetCustomVersion(FFortniteMainBranchObjectVersion::GUID, FFortniteMainBranchObjectVersion::LatestVersion, TEXT("FortniteMain"));
	REQUIRE(StructOps.Serialize(Reader, &Loaded, nullptr, nullptr));
	CHECK(Reader.AtEnd());
	CHECK(!Reader.IsError());
	return Loaded;
}

static void CheckSameConnection(const FExpressionInput& Loaded, const FExpressionInput& Saved)
{
	CHECK(Loaded.Expression == Saved.Expression);
	CHECK(Loaded.OutputIndex == Saved.OutputIndex);
	CHECK(Loaded.InputName == Saved.InputName);
	CHECK(Loaded.Mask == Saved.Mask);
	CHECK(Loaded.MaskR == Saved.MaskR);
	CHECK(Loaded.MaskG == Saved.MaskG);
	CHECK(Loaded.MaskB == Saved.MaskB);
	CHECK(Loaded.MaskA == Saved.MaskA);
}

TEST_CASE("MaterialBuild::MaterialExpressionBase::Input structs round trip through their native serializers", "[MaterialBuild][MaterialExpression]")
{
	TStrongObjectPtr<UMaterial> Material(NewObject<UMaterial>(GetTransientPackage(), NAME_None, RF_Transient));
	UMaterialExpressionConstant3Vector* Vector = NewObject<UMaterialExpressionConstant3Vector>(Material.Get());

	FExpressionInput Plain;
	Plain.InputName = TEXT("Plain");
	Plain.Connect(2, Vector);
	CheckSameConnection(RoundTripInput(TEXT("ExpressionInput"), Plain), Plain);

	FColorMaterialInput Color;
	Color.Connect(0, Vector);
	Color.UseConstant = true;
	Color.Constant = FLinearColor(0.25f, 0.5f, 0.75f, 1.0f);
	const FColorMaterialInput LoadedColor = RoundTripInput(TEXT("ColorMaterialInput"), Color);
	CheckSameConnection(LoadedColor, Color);
	CHECK(LoadedColor.UseConstant);
	CHECK(LoadedColor.Constant == Color.Constant);

	FScalarMaterialInput Scalar;
	Scalar.UseConstant = true;
	Scalar.Constant = 0.125f;
	const FScalarMaterialInput LoadedScalar = RoundTripInput(TEXT("ScalarMaterialInput"), Scalar);
	CHECK(LoadedScalar.UseConstant);
	CHECK(LoadedScalar.Constant == 0.125f);

	FVectorMaterialInput Vector3;
	Vector3.Connect(1, Vector);
	Vector3.UseConstant = true;
	Vector3.Constant = FVector3f(1.0f, 2.0f, 3.0f);
	const FVectorMaterialInput LoadedVector3 = RoundTripInput(TEXT("VectorMaterialInput"), Vector3);
	CheckSameConnection(LoadedVector3, Vector3);
	CHECK(LoadedVector3.UseConstant);
	CHECK(LoadedVector3.Constant == Vector3.Constant);

	FVector2MaterialInput Vector2;
	Vector2.UseConstant = true;
	Vector2.Constant = FVector2f(4.0f, 5.0f);
	const FVector2MaterialInput LoadedVector2 = RoundTripInput(TEXT("Vector2MaterialInput"), Vector2);
	CHECK(LoadedVector2.UseConstant);
	CHECK(LoadedVector2.Constant == Vector2.Constant);

	FMaterialAttributesInput Attributes;
	Attributes.Connect(0, Vector);
	CheckSameConnection(RoundTripInput(TEXT("MaterialAttributesInput"), Attributes), Attributes);
}

TEST_CASE("MaterialBuild::MaterialExpressionBase::Input structs read the data of older versions", "[MaterialBuild][MaterialExpression]")
{
	// Before linear colors, a color input stored an FColor constant; loading divides each channel by 255 without the sRGB
	// conversion an FLinearColor constructed from an FColor applies, so mid-range channels tell the two apart.
	TArray<uint8> Bytes;
	{
		FObjectWriter Writer(Bytes);
		UObject* NoExpression = nullptr;
		int32 OutputIndex = 3;
		FName InputName = TEXT("Legacy");
		int32 Masks[5] = { 1, 0, 1, 0, 1 };
		bool bUseConstant = true;
		FColor Constant(51, 102, 204, 255);
		Writer << NoExpression << OutputIndex << InputName;
		for (int32& MaskValue : Masks)
		{
			Writer << MaskValue;
		}
		Writer << bUseConstant << Constant;
	}

	FColorMaterialInput Loaded;
	FObjectReader Reader(Bytes);
	Reader.SetCustomVersion(FCoreObjectVersion::GUID, FCoreObjectVersion::MaterialInputNativeSerialize, TEXT("Core"));
	Reader.SetCustomVersion(FFrameworkObjectVersion::GUID, FFrameworkObjectVersion::PinsStoreFName, TEXT("Framework"));
	Reader.SetCustomVersion(FFortniteMainBranchObjectVersion::GUID, FFortniteMainBranchObjectVersion::MaterialInputUsesLinearColor - 1, TEXT("FortniteMain"));
	REQUIRE(FindInputStructOps(TEXT("ColorMaterialInput")).Serialize(Reader, &Loaded, nullptr, nullptr));
	CHECK(Loaded.InputName == FName(TEXT("Legacy")));
	CHECK(Loaded.OutputIndex == 3);
	CHECK(Loaded.Mask == 1);
	CHECK(Loaded.MaskR == 0);
	CHECK(Loaded.MaskG == 1);
	CHECK(Loaded.MaskB == 0);
	CHECK(Loaded.MaskA == 1);
	CHECK(Loaded.UseConstant);
	CHECK(Loaded.Constant.Equals(FLinearColor(0.2f, 0.4f, 0.8f, 1.0f), 1e-6f));
	CHECK(!Loaded.Constant.Equals(FLinearColor(FColor(51, 102, 204, 255)), 0.01f));
	CHECK(!Reader.IsError());

	// Before pins stored FNames, the input name was a string.
	TArray<uint8> StringNameBytes;
	{
		FObjectWriter Writer(StringNameBytes);
		UObject* NoExpression = nullptr;
		int32 OutputIndex = 1;
		FString InputName = TEXT("StringName");
		int32 Masks[5] = { 1, 1, 0, 0, 0 };
		bool bUseConstant = true;
		float Constant = 0.375f;
		Writer << NoExpression << OutputIndex << InputName;
		for (int32& MaskValue : Masks)
		{
			Writer << MaskValue;
		}
		Writer << bUseConstant << Constant;
	}
	FScalarMaterialInput StringNamed;
	FObjectReader StringNameReader(StringNameBytes);
	StringNameReader.SetCustomVersion(FCoreObjectVersion::GUID, FCoreObjectVersion::MaterialInputNativeSerialize, TEXT("Core"));
	StringNameReader.SetCustomVersion(FFrameworkObjectVersion::GUID, FFrameworkObjectVersion::PinsStoreFName - 1, TEXT("Framework"));
	REQUIRE(FindInputStructOps(TEXT("ScalarMaterialInput")).Serialize(StringNameReader, &StringNamed, nullptr, nullptr));
	CHECK(StringNamed.InputName == FName(TEXT("StringName")));
	CHECK(StringNamed.OutputIndex == 1);
	CHECK(StringNamed.MaskR == 1);
	CHECK(StringNamed.UseConstant);
	CHECK(StringNamed.Constant == 0.375f);
	CHECK(StringNameReader.AtEnd());
	CHECK(!StringNameReader.IsError());

	// Inputs saved before native serialization are left to tagged property serialization.
	FScalarMaterialInput Tagged;
	FObjectReader TaggedReader(Bytes);
	TaggedReader.SetCustomVersion(FCoreObjectVersion::GUID, FCoreObjectVersion::MaterialInputNativeSerialize - 1, TEXT("Core"));
	CHECK(!FindInputStructOps(TEXT("ScalarMaterialInput")).Serialize(TaggedReader, &Tagged, nullptr, nullptr));
	CHECK(TaggedReader.Tell() == 0);
}

TEST_CASE("MaterialBuild::MaterialExpressionBase::Input default values parse and print their constants", "[MaterialBuild][MaterialExpression]")
{
	FScalarMaterialInput Scalar;
	Scalar.DefaultValueChanged(TEXT("0.5"));
	CHECK(Scalar.UseConstant);
	CHECK(Scalar.Constant == 0.5f);
	CHECK(Scalar.GetDefaultValue() == TEXT("0.5"));

	FColorMaterialInput Color;
	Color.DefaultValueChanged(TEXT("(R=0.25,G=0.5,B=0.75,A=1.0)"));
	CHECK(Color.UseConstant);
	CHECK(Color.Constant == FLinearColor(0.25f, 0.5f, 0.75f, 1.0f));
	CHECK(Color.GetDefaultValue() == TEXT("(R=0.250000,G=0.500000,B=0.750000,A=1.000000)"));

	FVectorMaterialInput Vector3;
	Vector3.DefaultValueChanged(TEXT("1,2.5,-3"));
	CHECK(Vector3.UseConstant);
	CHECK(Vector3.Constant == FVector3f(1.0f, 2.5f, -3.0f));
	CHECK(Vector3.GetDefaultValue() == TEXT("1.0,2.5,-3.0"));

	FVector2MaterialInput Vector2;
	Vector2.DefaultValueChanged(TEXT("(X=0.25,Y=0.75)"));
	CHECK(Vector2.UseConstant);
	CHECK(Vector2.Constant == FVector2f(0.25f, 0.75f));
	CHECK(Vector2.GetDefaultValue() == TEXT("(X=0.25,Y=0.75)"));
}

TEST_CASE("MaterialBuild::MaterialExpressionBase::Inputs connect to outputs and trace through reroutes", "[MaterialBuild][MaterialExpression]")
{
	TStrongObjectPtr<UMaterial> Material(NewObject<UMaterial>(GetTransientPackage(), NAME_None, RF_Transient));
	UMaterialExpressionConstant3Vector* Vector = NewObject<UMaterialExpressionConstant3Vector>(Material.Get());
	UMaterialExpressionMultiply* Multiply = NewObject<UMaterialExpressionMultiply>(Material.Get());
	UMaterialExpressionReroute* Reroute = NewObject<UMaterialExpressionReroute>(Material.Get());
	REQUIRE(Vector->GetOutputs().Num() == 4);

	FExpressionInput Unconnected;
	CHECK(!Unconnected.IsConnected());
	CHECK(Unconnected.GetConnectedOutputIndex() == INDEX_NONE);

	// Connecting copies the output's mask; the connected output is the one connected to.
	Multiply->A.Connect(2, Vector);
	CHECK(Multiply->A.IsConnected());
	CHECK(Vector->IsExpressionConnected(&Multiply->A, 2));
	CHECK(Multiply->A.Mask == 1);
	CHECK(Multiply->A.MaskG == 1);
	CHECK(Multiply->A.MaskR == 0);
	CHECK(Multiply->A.GetConnectedOutputIndex() == 2);

	// An output index past the outputs leaves the input as it was.
	Multiply->B.Connect(4, Vector);
	CHECK(!Multiply->B.IsConnected());

	// Older data connected by mask with output index 0: the output with that mask is the connected one.
	FExpressionInput LegacyMask;
	LegacyMask.Expression = Vector;
	LegacyMask.OutputIndex = 0;
	LegacyMask.SetMask(1, 0, 0, 1, 0);
	CHECK(LegacyMask.GetConnectedOutputIndex() == 3);

	// A mask that matches no output falls back to the stored index.
	FExpressionInput StaleMask;
	StaleMask.Expression = Vector;
	StaleMask.OutputIndex = 2;
	StaleMask.SetMask(1, 1, 1, 1, 1);
	CHECK(StaleMask.GetConnectedOutputIndex() == 2);

	// Tracing an input through a reroute gives the input the reroute is fed by; any other input traces to itself.
	Reroute->Input.Connect(1, Vector);
	FExpressionInput ThroughReroute;
	ThroughReroute.Connect(0, Reroute);
	const FExpressionInput Traced = ThroughReroute.GetTracedInput();
	CHECK(Traced.Expression == Vector);
	CHECK(Traced.OutputIndex == 1);
	CHECK(Multiply->A.GetTracedInput().Expression == Vector);
	CHECK(Multiply->A.GetTracedInput().OutputIndex == 2);
}

TEST_CASE("MaterialBuild::MaterialExpressionBase::An expression describes its inputs, outputs, owner and search names", "[MaterialBuild][MaterialExpression]")
{
	TStrongObjectPtr<UMaterial> Material(NewObject<UMaterial>(GetTransientPackage(), NAME_None, RF_Transient));
	TStrongObjectPtr<UMaterialFunction> Function(NewObject<UMaterialFunction>(GetTransientPackage(), NAME_None, RF_Transient));
	UMaterialExpressionConstant3Vector* Vector = NewObject<UMaterialExpressionConstant3Vector>(Material.Get());
	UMaterialExpressionMultiply* Multiply = NewObject<UMaterialExpressionMultiply>(Material.Get());

	// The inputs are the FExpressionInput properties in declaration order, named after them.
	CHECK(Multiply->CountInputs() == 2);
	CHECK(Multiply->GetInputsView().Num() == 2);
	CHECK(Multiply->GetInput(0) == &Multiply->A);
	CHECK(Multiply->GetInput(1) == &Multiply->B);
	CHECK(Multiply->GetInput(2) == nullptr);
	CHECK(Multiply->GetInputName(0) == FName(TEXT("A")));
	CHECK(Multiply->GetInputName(1) == FName(TEXT("B")));
	CHECK(Multiply->GetInputName(2) == NAME_None);
	CHECK(Vector->CountInputs() == 0);

	// RequiredInput metadata decides whether an input must be connected; without it, inputs are required.
	CHECK(!Multiply->IsInputConnectionRequired(0));
	CHECK(Vector->IsInputConnectionRequired(0));

	// An input's tooltip comes from its ToolTip metadata.
	TArray<FString> ToolTip;
	Multiply->GetConnectorToolTip(0, INDEX_NONE, ToolTip);
	CHECK(FString::Join(ToolTip, TEXT(" ")).Contains(TEXT("ConstA")));

	// A constant that an input overrides can be edited only while that input is unconnected.
	const FProperty* ConstAProperty = FindFProperty<FProperty>(UMaterialExpressionMultiply::StaticClass(), TEXT("ConstA"));
	REQUIRE(ConstAProperty);
	CHECK(Multiply->CanEditChange(ConstAProperty));
	Multiply->A.Connect(0, Vector);
	CHECK(!Multiply->CanEditChange(ConstAProperty));

	// Output types follow the output masks: three channels, one channel, or a float without a mask.
	CHECK(Vector->GetOutputType(0) == MCT_Float3);
	CHECK(Vector->GetOutputType(1) == MCT_Float);
	CHECK(Vector->GetOutputType(4) == MCT_Unknown);
	CHECK(Multiply->GetOutputType(0) == MCT_Float);
	CHECK(Multiply->GetInputType(0) == MCT_Float);

	// The real type of an input is the type of the output it connects to.
	CHECK(UE::Materials::GetRealInputValueType(Multiply->A) == MCT_Float3);
	CHECK(UE::Materials::GetRealInputValueType(Multiply->B) == MCT_Unknown);

	// Material attributes and Substrate data are reported before the output's own type, through reroutes too.
	UMaterialExpressionFunctionInput* FunctionInput = NewObject<UMaterialExpressionFunctionInput>(Function.Get());
	UMaterialExpressionReroute* Reroute = NewObject<UMaterialExpressionReroute>(Function.Get());
	Reroute->Input.Connect(0, FunctionInput);
	FExpressionInput ToReroute;
	ToReroute.Connect(0, Reroute);
	FunctionInput->InputType = FunctionInput_MaterialAttributes;
	CHECK(UE::Materials::GetRealInputValueType(ToReroute) == MCT_MaterialAttributes);
	CHECK(Reroute->GetOutputType(0) == MCT_MaterialAttributes);
	FunctionInput->InputType = FunctionInput_Substrate;
	CHECK(UE::Materials::GetRealInputValueType(ToReroute) == MCT_Substrate);
	CHECK(Reroute->GetOutputType(0) == MCT_Substrate);

	// Outputs are the same only with the same name, case included, and the same mask.
	const TArray<FExpressionOutput>& VectorOutputs = Vector->GetOutputs();
	CHECK(UE::Materials::IsSameExpressionOutput(VectorOutputs[1], VectorOutputs[1]));
	CHECK(!UE::Materials::IsSameExpressionOutput(VectorOutputs[1], VectorOutputs[2]));
	FExpressionOutput RenamedOutput = VectorOutputs[1];
	RenamedOutput.OutputName = *RenamedOutput.OutputName.ToString().ToLower();
	CHECK(!UE::Materials::IsSameExpressionOutput(VectorOutputs[1], RenamedOutput));

	// Numeric types connect to each other, unknown types to anything, a static bool to a bool but not back, and execution pins
	// only to execution pins.
	CHECK(CanConnectMaterialValueTypes(MCT_Float3, MCT_Float));
	CHECK(CanConnectMaterialValueTypes(MCT_Unknown, MCT_Texture2D));
	CHECK(!CanConnectMaterialValueTypes(MCT_Texture2D, MCT_Float3));
	CHECK(CanConnectMaterialValueTypes(MCT_Bool, MCT_StaticBool));
	CHECK(!CanConnectMaterialValueTypes(MCT_StaticBool, MCT_Bool));
	CHECK(!CanConnectMaterialValueTypes(MCT_Execution, MCT_Float));
	// Each type flag has one description; a combination lists them in a fixed order.
	const TPair<EMaterialValueType, const TCHAR*> SingleTypes[] = {
		{ MCT_Float, TEXT("Float") }, { MCT_Float2, TEXT("Float 2") }, { MCT_Float4, TEXT("Float 4") },
		{ MCT_UInt1, TEXT("UInt") }, { MCT_UInt3, TEXT("UInt 3") },
		{ MCT_Texture2D, TEXT("Texture 2D") }, { MCT_TextureCube, TEXT("Texture Cube") }, { MCT_VolumeTexture, TEXT("Volume Texture") },
		{ MCT_StaticBool, TEXT("Bool") }, { MCT_Bool, TEXT("Bool") }, { MCT_ShadingModel, TEXT("Shading Model") },
		{ MCT_Substrate, TEXT("Substrate Material") }, { MCT_Unknown, TEXT("Unknown") },
	};
	for (const TPair<EMaterialValueType, const TCHAR*>& SingleType : SingleTypes)
	{
		TArray<FText> Descriptions;
		GetMaterialValueTypeDescriptions(SingleType.Key, Descriptions);
		REQUIRE(Descriptions.Num() == 1);
		CHECK(Descriptions[0].ToString() == SingleType.Value);
	}
	TArray<FText> TypeDescriptions;
	GetMaterialValueTypeDescriptions(static_cast<EMaterialValueType>(MCT_Float3 | MCT_MaterialAttributes), TypeDescriptions);
	REQUIRE(TypeDescriptions.Num() == 2);
	CHECK(TypeDescriptions[0].ToString() == TEXT("Float 3"));
	CHECK(TypeDescriptions[1].ToString() == TEXT("Material Attributes"));

	// Tooltips wrap at the first space past the line length, keeping the space, and keep empty lines.
	TArray<FString> Wrapped;
	ConvertToMultilineToolTip(TEXT("one two three four"), 5, Wrapped);
	CHECK(Wrapped == TArray<FString>{ TEXT("one two "), TEXT("three "), TEXT("four") });
	ConvertToMultilineToolTip(TEXT("a\n\nb"), 5, Wrapped);
	CHECK(Wrapped == TArray<FString>{ TEXT("a"), TEXT(""), TEXT("b") });

	// Input expressions are gathered recursively; a cycle is reported.
	TArray<UMaterialExpression*> InputExpressions;
	CHECK(!Multiply->GetAllInputExpressions(InputExpressions));
	CHECK(InputExpressions == TArray<UMaterialExpression*>{ Multiply, Vector });
	Multiply->B.Connect(0, Multiply);
	InputExpressions.Reset();
	CHECK(Multiply->GetAllInputExpressions(InputExpressions));
	Multiply->B = FExpressionInput();

	// The description joins the captions; searches match the description text or, with NAME=, the object name.
	CHECK(Multiply->GetDescription() == TEXT("Multiply"));
	Multiply->Desc = TEXT("Tint the base color");
	CHECK(Multiply->MatchesSearchQuery(TEXT("base color")));
	CHECK(!Multiply->MatchesSearchQuery(TEXT("roughness")));
	CHECK(Multiply->MatchesSearchQuery(*(TEXT("NAME=") + Multiply->GetName())));
	bool bEmbeddedViaNode = false;
	CHECK(Multiply->DeepSearchQuery(*Multiply->GetName(), bEmbeddedViaNode));
	CHECK(!bEmbeddedViaNode);
	ToolTip.Reset();
	Multiply->GetExpressionToolTip(ToolTip);
	REQUIRE(!ToolTip.IsEmpty());
	CHECK(ToolTip.Last() == TEXT("Tint the base color"));

	// The base expression has no inner parameters, is no parameter, can't be renamed, has a standard width without gutters and
	// no creation text or warning. Without a material or function it uses the classic HLSL generator.
	CHECK(!Multiply->GetInnerParameter(FGuid::NewGuid(), nullptr, nullptr));
	CHECK(Multiply->GetParameterType() == EMaterialParameterType::None);
	CHECK(!Multiply->CanRenameNode());
	CHECK(Multiply->GetWidth() == ME_STD_THUMBNAIL_SZ + ME_STD_BORDER * 2);
	CHECK(!Multiply->UsesLeftGutter());
	CHECK(!Multiply->UsesRightGutter());
	CHECK(Multiply->GetCreationName().IsEmpty());
	CHECK(Multiply->GetCreationDescription().IsEmpty());
	CHECK(Multiply->GetConfigurationWarning().IsEmpty());
	CHECK(!Multiply->IsUsingNewHLSLGenerator());
	Multiply->ValidateState();

	// The build host permits every expression class in this process.
	CHECK(Multiply->IsAllowedIn(Material.Get()));

	// In the editor, a duplicated expression without a guid gets one and keeps a valid one. An import only regenerates parameter
	// guids, and a multiply is no parameter.
	{
		TGuardValue<bool> EditorGuard(GIsEditor, true);
		Multiply->GetMaterialExpressionId().Invalidate();
		Multiply->PostDuplicate(false);
		const FGuid DuplicatedGuid = Multiply->GetMaterialExpressionId();
		CHECK(DuplicatedGuid.IsValid());
		Multiply->PostDuplicate(false);
		CHECK(Multiply->GetMaterialExpressionId() == DuplicatedGuid);
		Multiply->PostEditImport();
		CHECK(Multiply->GetMaterialExpressionId() == DuplicatedGuid);

		// A parameter gets a new parameter guid on every import, and keeps a valid one when duplicated.
		UMaterialExpressionScalarParameter* Parameter = NewObject<UMaterialExpressionScalarParameter>(Material.Get());
		Parameter->GetParameterExpressionId().Invalidate();
		Parameter->PostEditImport();
		const FGuid ImportedGuid = Parameter->GetParameterExpressionId();
		CHECK(ImportedGuid.IsValid());
		Parameter->PostEditImport();
		CHECK(Parameter->GetParameterExpressionId().IsValid());
		CHECK(Parameter->GetParameterExpressionId() != ImportedGuid);
		const FGuid ReimportedGuid = Parameter->GetParameterExpressionId();
		Parameter->PostDuplicate(false);
		CHECK(Parameter->GetParameterExpressionId() == ReimportedGuid);
	}

	// Expressions of the same class collide by default; parameters narrow that to the same name.
	UMaterialExpressionMultiply* OtherMultiply = NewObject<UMaterialExpressionMultiply>(Material.Get());
	CHECK(Multiply->HasClassAndNameCollision(OtherMultiply));
	CHECK(!Multiply->HasClassAndNameCollision(Vector));

	// The preview shows unless the node is collapsed or hides it.
	Multiply->bCollapsed = false;
	Multiply->bHidePreviewWindow = false;
	CHECK(Multiply->ShouldShowPreview());
	Multiply->bCollapsed = true;
	CHECK(!Multiply->ShouldShowPreview());
	Multiply->bCollapsed = false;
	Multiply->bHidePreviewWindow = true;
	CHECK(!Multiply->ShouldShowPreview());

	// The asset owner is the function when the expression is in one, else the material.
	CHECK(Multiply->GetAssetPathName().IsEmpty());
	Multiply->Material = Material.Get();
	CHECK(Multiply->GetAssetOwner() == Material.Get());
	CHECK(Multiply->GetAssetPathName() == Material->GetPathName());
	CHECK(Multiply->IsUsingNewHLSLGenerator() == Material->IsUsingNewHLSLGenerator());
	Multiply->Function = Function.Get();
	CHECK(Multiply->GetAssetOwner() == Function.Get());
	CHECK(Multiply->GetAssetPathName() == Function->GetPathName());
	Multiply->Material = nullptr;
	CHECK(Multiply->IsUsingNewHLSLGenerator() == Function->IsUsingNewHLSLGenerator());
}

TEST_CASE("MaterialBuild::MaterialExpressionBase::The collection keeps each expression and comment once", "[MaterialBuild][MaterialExpression]")
{
	TStrongObjectPtr<UMaterial> Material(NewObject<UMaterial>(GetTransientPackage(), NAME_None, RF_Transient));
	UMaterialExpressionConstant* Constant = NewObject<UMaterialExpressionConstant>(Material.Get());
	UMaterialExpressionComment* Comment = NewObject<UMaterialExpressionComment>(Material.Get());

	FMaterialExpressionCollection Collection;
	Collection.AddExpression(Constant);
	Collection.AddExpression(Constant);
	Collection.AddComment(Comment);
	Collection.AddComment(Comment);
	CHECK(Collection.Expressions.Num() == 1);
	CHECK(Collection.EditorComments.Num() == 1);

	Collection.RemoveExpression(Constant);
	CHECK(Collection.Expressions.IsEmpty());
	CHECK(Collection.EditorComments.Num() == 1);
	Collection.RemoveComment(Comment);
	CHECK(Collection.EditorComments.IsEmpty());

	Collection.AddExpression(Constant);
	Collection.AddComment(Comment);
	Collection.Empty();
	CHECK(Collection.Expressions.IsEmpty());
	CHECK(Collection.EditorComments.IsEmpty());
}

TEST_CASE("MaterialBuild::MaterialExpressionBase::A comment names itself, matches its text and needs no preview", "[MaterialBuild][MaterialExpression]")
{
	TStrongObjectPtr<UMaterial> Material(NewObject<UMaterial>(GetTransientPackage(), NAME_None, RF_Transient));
	UMaterialExpressionComment* Comment = NewObject<UMaterialExpressionComment>(Material.Get());
	Comment->Text = TEXT("Base color setup");

	TArray<FString> Captions;
	Comment->GetCaption(Captions);
	CHECK(Captions == TArray<FString>{ TEXT("Comment") });
	CHECK(Comment->MatchesSearchQuery(TEXT("color")));
	CHECK(!Comment->MatchesSearchQuery(TEXT("roughness")));
	CHECK(!Comment->IsAllowedIn(Material.Get()));

	// Modifying another expression asks for a preview update; modifying a comment does not.
	UMaterialExpressionConstant* Constant = NewObject<UMaterialExpressionConstant>(Material.Get());
	Constant->bNeedToUpdatePreview = false;
	Constant->Modify();
	CHECK(Constant->bNeedToUpdatePreview);
	Comment->bNeedToUpdatePreview = true;
	Comment->Modify();
	CHECK(!Comment->bNeedToUpdatePreview);

	// Editing a comment's property needs no preview update either, whether or not it is in a function, which then hears of the
	// edit. The comment's Material is unset, so no material recompiles.
	Comment->bNeedToUpdatePreview = true;
	UE::Materials::SendPostEditChangeProperty(Comment, GET_MEMBER_NAME_CHECKED(UMaterialExpressionComment, Text));
	CHECK(!Comment->bNeedToUpdatePreview);
	TStrongObjectPtr<UMaterialFunction> Function(NewObject<UMaterialFunction>(GetTransientPackage(), NAME_None, RF_Transient));
	Comment->Function = Function.Get();
	Comment->bNeedToUpdatePreview = true;
	UE::Materials::SendPostEditChangeProperty(Comment, GET_MEMBER_NAME_CHECKED(UMaterialExpressionComment, Text));
	CHECK(!Comment->bNeedToUpdatePreview);
}

} // namespace UE::MaterialBuild::Tests

#endif // WITH_LOW_LEVEL_TESTS && UE_LLT_WITH_OWN_TEST_INITIALIZATION && WITH_EDITOR
