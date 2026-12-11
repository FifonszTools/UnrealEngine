// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR

#include "Materials/Material.h"
#include "Materials/MaterialBuildData.h"
#include "Materials/MaterialExpressionComment.h"
#include "Materials/MaterialExpressionConstant.h"
#include "Materials/MaterialExpressionGraphData.h"
#include "Materials/MaterialExpressionMaterialFunctionCall.h"
#include "Materials/MaterialFunction.h"
#include "Materials/MaterialFunctionBuildData.h"
#include "Serialization/MemoryReader.h"
#include "Serialization/MemoryWriter.h"
#include "Serialization/ObjectAndNameAsStringProxyArchive.h"
#include "UObject/Package.h"
#include "UObject/UnrealType.h"

namespace UE::Materials::Private::LegacyBuildDataTests
{
// Reads and writes only the named properties, so the round trip leaves the rest of the material alone
class FNamedPropertiesArchive : public FObjectAndNameAsStringProxyArchive
{
public:
	FNamedPropertiesArchive(FArchive& InInnerArchive, const TSet<FName>& InNames)
		: FObjectAndNameAsStringProxyArchive(InInnerArchive, false)
		, Names(InNames)
	{
	}

	virtual bool ShouldSkipProperty(const FProperty* InProperty) const override
	{
		return !Names.Contains(InProperty->GetFName());
	}

private:
	const TSet<FName>& Names;
};

// Saves the named tagged properties of Source and loads them into Target, by name, as loading an older package does. The
// properties are deprecated, which stops them from saving unless the archive asks for them.
static void CopyTaggedProperties(UObject& Source, UObject& Target, const TSet<FName>& Names, bool bFilterEditorOnly)
{
	UClass* Class = Source.GetClass();
	TArray<uint8> Bytes;
	{
		FMemoryWriter Writer(Bytes);
		FNamedPropertiesArchive Archive(Writer, Names);
		Archive.SetFilterEditorOnly(bFilterEditorOnly);
		Archive.SetPortFlags(PPF_UseDeprecatedProperties);
		Class->SerializeTaggedProperties(Archive, reinterpret_cast<uint8*>(&Source), Class, reinterpret_cast<const uint8*>(Class->GetDefaultObject()));
	}
	FMemoryReader Reader(Bytes);
	FNamedPropertiesArchive Archive(Reader, Names);
	Class->SerializeTaggedProperties(Archive, reinterpret_cast<uint8*>(&Target), Class, reinterpret_cast<const uint8*>(Class->GetDefaultObject()));
}

// Each name is an editor-only property of Object's class whose value lives in the given partial of Object. Reflection drops
// the _DEPRECATED suffix of the C++ names.
template<typename PartialType>
static void TestPropertiesInPartial(FAutomationTestBase& Test, UObject& Object, PartialType& Partial, const TSet<FName>& Names)
{
	const uint8* PartialBegin = reinterpret_cast<const uint8*>(&Partial);
	const uint8* PartialEnd = PartialBegin + sizeof(PartialType);
	for (FName Name : Names)
	{
		const FProperty* Property = Object.GetClass()->FindPropertyByName(Name);
		if (!Test.TestNotNull(*FString::Printf(TEXT("%s has %s"), *Object.GetClass()->GetName(), *Name.ToString()), Property))
		{
			continue;
		}
		Test.TestTrue(*FString::Printf(TEXT("%s is editor-only"), *Name.ToString()), Property->HasAnyPropertyFlags(CPF_EditorOnly));
		const uint8* Value = Property->ContainerPtrToValuePtr<uint8>(&Object);
		Test.TestTrue(*FString::Printf(TEXT("%s is stored in its partial"), *Name.ToString()), Value >= PartialBegin && Value < PartialEnd);
	}
}
}

/**
 * The legacy inputs and expression arrays of materials and material functions, the dependent function calls of material
 * functions, and the expression graph node are in WITH_EDITOR partials. They keep their names and stay editor-only, so data
 * saved before the split loads into them by name, and cooking doesn't save them.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FMaterialLegacyBuildDataTest,
	"System.Engine.Materials.LegacyBuildData",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FMaterialLegacyBuildDataTest::RunTest(const FString& Parameters)
{
	using namespace UE::Materials::Private::LegacyBuildDataTests;

	// Material
	{
		const TSet<FName> Names = {
			TEXT("EditorComments"), TEXT("Expressions"), TEXT("DiffuseColor"), TEXT("SpecularColor"),
			TEXT("BaseColor"), TEXT("Metallic"), TEXT("Specular"), TEXT("Roughness"),
			TEXT("Anisotropy"), TEXT("Normal"), TEXT("Tangent"), TEXT("EmissiveColor"),
			TEXT("Opacity"), TEXT("OpacityMask"), TEXT("WorldPositionOffset"), TEXT("SubsurfaceColor"),
			TEXT("ClearCoat"), TEXT("ClearCoatRoughness"), TEXT("AmbientOcclusion"), TEXT("Refraction"),
			TEXT("CustomizedUVs"), TEXT("MaterialAttributes"), TEXT("PixelDepthOffset"),
			TEXT("ShadingModelFromMaterialExpression"), TEXT("FrontMaterial") };

		UMaterial* Source = NewObject<UMaterial>(GetTransientPackage());
		FMaterialLegacyBuildData& SourceData = Source->GetPartial<FMaterialLegacyBuildData>();
		TestPropertiesInPartial(*this, *Source, SourceData, Names);
		TestEqual(TEXT("Diffuse keeps its default constant"), SourceData.DiffuseColor_DEPRECATED.Constant, FColor(128, 128, 128));

		UMaterialExpressionConstant* Expression = NewObject<UMaterialExpressionConstant>(Source);
		UMaterialExpressionComment* Comment = NewObject<UMaterialExpressionComment>(Source);
		SourceData.Expressions_DEPRECATED.Add(Expression);
		SourceData.EditorComments_DEPRECATED.Add(Comment);
		SourceData.BaseColor_DEPRECATED.Expression = Expression;
		SourceData.BaseColor_DEPRECATED.UseConstant = true;
		SourceData.BaseColor_DEPRECATED.Constant = FColor(10, 20, 30);
		SourceData.Metallic_DEPRECATED.Constant = 0.25f;
		SourceData.CustomizedUVs_DEPRECATED[3].Constant = FVector2f(1.5f, 2.5f);

		UMaterial* Loaded = NewObject<UMaterial>(GetTransientPackage());
		CopyTaggedProperties(*Source, *Loaded, Names, false);
		const FMaterialLegacyBuildData& LoadedData = Loaded->GetPartial<FMaterialLegacyBuildData>();
		TestTrue(TEXT("Expressions load by name"), LoadedData.Expressions_DEPRECATED.Num() == 1 && LoadedData.Expressions_DEPRECATED[0] == Expression);
		TestTrue(TEXT("Comments load by name"), LoadedData.EditorComments_DEPRECATED.Num() == 1 && LoadedData.EditorComments_DEPRECATED[0] == Comment);
		TestTrue(TEXT("Input connection loads by name"), LoadedData.BaseColor_DEPRECATED.Expression == Expression);
		TestEqual(TEXT("Input constant loads by name"), LoadedData.BaseColor_DEPRECATED.Constant, FColor(10, 20, 30));
		TestEqual(TEXT("Scalar input loads by name"), LoadedData.Metallic_DEPRECATED.Constant, 0.25f);
		TestEqual(TEXT("Array element loads by name"), LoadedData.CustomizedUVs_DEPRECATED[3].Constant, FVector2f(1.5f, 2.5f));

		UMaterial* Cooked = NewObject<UMaterial>(GetTransientPackage());
		CopyTaggedProperties(*Source, *Cooked, Names, true);
		const FMaterialLegacyBuildData& CookedData = Cooked->GetPartial<FMaterialLegacyBuildData>();
		TestTrue(TEXT("Cooking saves no legacy expressions"), CookedData.Expressions_DEPRECATED.IsEmpty() && CookedData.EditorComments_DEPRECATED.IsEmpty());
		TestTrue(TEXT("Cooking saves no legacy inputs"), CookedData.BaseColor_DEPRECATED.Expression == nullptr && CookedData.Metallic_DEPRECATED.Constant == 0.0f);
	}

	// Material function
	{
		const TSet<FName> Names = { TEXT("FunctionExpressions"), TEXT("FunctionEditorComments") };

		UMaterialFunction* Source = NewObject<UMaterialFunction>(GetTransientPackage());
		FMaterialFunctionLegacyBuildData& SourceData = Source->GetPartial<FMaterialFunctionLegacyBuildData>();
		TestPropertiesInPartial(*this, *Source, SourceData, Names);

		UMaterialExpressionConstant* Expression = NewObject<UMaterialExpressionConstant>(Source);
		UMaterialExpressionComment* Comment = NewObject<UMaterialExpressionComment>(Source);
		SourceData.FunctionExpressions_DEPRECATED.Add(Expression);
		SourceData.FunctionEditorComments_DEPRECATED.Add(Comment);

		UMaterialFunction* Loaded = NewObject<UMaterialFunction>(GetTransientPackage());
		CopyTaggedProperties(*Source, *Loaded, Names, false);
		const FMaterialFunctionLegacyBuildData& LoadedData = Loaded->GetPartial<FMaterialFunctionLegacyBuildData>();
		TestTrue(TEXT("Function expressions load by name"), LoadedData.FunctionExpressions_DEPRECATED.Num() == 1 && LoadedData.FunctionExpressions_DEPRECATED[0] == Expression);
		TestTrue(TEXT("Function comments load by name"), LoadedData.FunctionEditorComments_DEPRECATED.Num() == 1 && LoadedData.FunctionEditorComments_DEPRECATED[0] == Comment);

		UMaterialFunction* Cooked = NewObject<UMaterialFunction>(GetTransientPackage());
		CopyTaggedProperties(*Source, *Cooked, Names, true);
		const FMaterialFunctionLegacyBuildData& CookedData = Cooked->GetPartial<FMaterialFunctionLegacyBuildData>();
		TestTrue(TEXT("Cooking saves no legacy function data"), CookedData.FunctionExpressions_DEPRECATED.IsEmpty() && CookedData.FunctionEditorComments_DEPRECATED.IsEmpty());
	}

	// Dependent function calls of a material function
	{
		const TSet<FName> Names = { TEXT("DependentFunctionExpressionCandidates") };

		UMaterialFunction* Source = NewObject<UMaterialFunction>(GetTransientPackage());
		FMaterialFunctionDependentsBuildData& SourceData = Source->GetPartial<FMaterialFunctionDependentsBuildData>();
		TestPropertiesInPartial(*this, *Source, SourceData, Names);

		UMaterialExpressionMaterialFunctionCall* FunctionCall = NewObject<UMaterialExpressionMaterialFunctionCall>(Source);
		SourceData.DependentFunctionExpressionCandidates.Add(FunctionCall);

		UMaterialFunction* Loaded = NewObject<UMaterialFunction>(GetTransientPackage());
		CopyTaggedProperties(*Source, *Loaded, Names, false);
		const TArray<TObjectPtr<UMaterialExpressionMaterialFunctionCall>>& LoadedCalls = Loaded->GetPartial<FMaterialFunctionDependentsBuildData>().DependentFunctionExpressionCandidates;
		TestTrue(TEXT("Dependent function calls load by name"), LoadedCalls.Num() == 1 && LoadedCalls[0] == FunctionCall);

		UMaterialFunction* Cooked = NewObject<UMaterialFunction>(GetTransientPackage());
		CopyTaggedProperties(*Source, *Cooked, Names, true);
		TestTrue(TEXT("Cooking saves no dependent function calls"), Cooked->GetPartial<FMaterialFunctionDependentsBuildData>().DependentFunctionExpressionCandidates.IsEmpty());
	}

	// The graph node partial is also WITH_EDITOR, and its node stays editor-only
	{
		UMaterialExpressionConstant* Expression = NewObject<UMaterialExpressionConstant>(GetTransientPackage());
		TestPropertiesInPartial(*this, *Expression, Expression->GetPartial<FMaterialExpressionGraphData>(), { TEXT("GraphNode") });
	}

	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR
