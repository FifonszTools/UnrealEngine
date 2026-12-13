// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

// Tests for MaterialBuild's shader value code generation: a value turned into HLSL source or into a short description for
// display, and the struct type registry, which makes struct types and their derivative types and writes their HLSL
// declarations.

#if WITH_LOW_LEVEL_TESTS && UE_LLT_WITH_OWN_TEST_INITIALIZATION && WITH_EDITOR

#include "Misc/MemStack.h"
#include "Misc/StringBuilder.h"
#include "Shader/ShaderValueCodegen.h"
#include "TestHarness.h"

namespace UE::MaterialBuild::Tests::ShaderValueCodegen
{

using namespace UE::Shader;

static FString ToHLSL(const FValue& Value)
{
	TStringBuilder<256> String;
	return ValueToString(Value, EValueStringFormat::HLSL, String);
}

static FString ToDescription(const FValue& Value)
{
	TStringBuilder<256> String;
	return ValueToString(Value, EValueStringFormat::Description, String);
}

TEST_CASE("MaterialBuild::ShaderValueCodegen::Values and struct types are written as HLSL and descriptions", "[MaterialBuild][ShaderValueCodegen]")
{
	SECTION("A value is written in HLSL with its type's constructor; a double has none")
	{
		CHECK(ToHLSL(FValue(1.5f)) == TEXT("float(1.50000000)"));
		CHECK(ToHLSL(FValue(1.0f, 0.25f, -2.0f)) == TEXT("float3(1.00000000, 0.25000000, -2.00000000)"));
		CHECK(ToHLSL(FValue(7)) == TEXT("int(7)"));
		FValue Int3(EValueComponentType::Int, 3);
		Int3.Component[0] = 1;
		Int3.Component[1] = -2;
		Int3.Component[2] = 3;
		CHECK(ToHLSL(Int3) == TEXT("int3(1, -2, 3)"));
		CHECK(ToHLSL(FValue(true)) == TEXT("bool(true)"));
		CHECK(ToHLSL(FValue(true, false, false, true)) == TEXT("bool4(true, false, false, true)"));
		CHECK(ToHLSL(FValue(2.5)) == TEXT("2.50000000"));
		CHECK(ToHLSL(FValue(1.0, 2.0)) == TEXT("1.00000000, 2.00000000"));

		// The text is appended to the builder, and the returned pointer is the builder's text.
		TStringBuilder<64> String;
		String << TEXT("x = ");
		CHECK(FStringView(ValueToString(FValue(3), EValueStringFormat::HLSL, String)) == TEXTVIEW("x = int(3)"));
	}

	SECTION("A description has no constructor: four significant digits for one component, three for two or three, two for more")
	{
		CHECK(ToDescription(FValue(0.123456f)) == TEXT("0.1235"));
		CHECK(ToDescription(FValue(0.123456f, 1.0f)) == TEXT("0.123, 1"));
		CHECK(ToDescription(FValue(0.123456f, 1.0f, 2.0f)) == TEXT("0.123, 1, 2"));
		CHECK(ToDescription(FValue(0.123456f, 1.0f, 2.0f, 3.0f)) == TEXT("0.12, 1, 2, 3"));
		CHECK(ToDescription(FValue(0.123456)) == TEXT("0.1235"));
		CHECK(ToDescription(FValue(0.123456, 2.0)) == TEXT("0.123, 2"));
		CHECK(ToDescription(FValue(-4)) == TEXT("-4"));
		CHECK(ToDescription(FValue(false)) == TEXT("false"));
		CHECK(ToDescription(FValue(true, false, true, false)) == TEXT("true, false, true, false"));
	}

	SECTION("A single component is written by its type")
	{
		TStringBuilder<64> String;
		CHECK(FStringView(ValueComponentToString(FValueComponent(12), EValueComponentType::Int, String)) == TEXTVIEW("12"));
		String.Reset();
		CHECK(FStringView(ValueComponentToString(FValueComponent(true), EValueComponentType::Bool, String)) == TEXTVIEW("true"));
		String.Reset();
		CHECK(FStringView(ValueComponentToString(FValueComponent(false), EValueComponentType::Bool, String)) == TEXTVIEW("false"));
		String.Reset();
		CHECK(FStringView(ValueComponentToString(FValueComponent(2.0f), EValueComponentType::Float, String)) == TEXTVIEW("2.00000000f"));
	}

	SECTION("The registry makes a struct type once, with its flat components, a derivative type and declarations")
	{
		FMemStackBase Allocator;
		FStructTypeRegistry Registry(Allocator);

		const FStructFieldInitializer Fields[] = { { TEXTVIEW("Position"), EValueType::Float3 }, { TEXTVIEW("Count"), EValueType::Int1 } };
		FStructTypeInitializer Initializer;
		Initializer.Name = TEXTVIEW("FTestStruct");
		Initializer.Fields = Fields;
		const FStructType* Struct = Registry.NewType(Initializer);
		REQUIRE(Struct);
		CHECK(FStringView(Struct->Name) == TEXTVIEW("FTestStruct"));
		CHECK_FALSE(Struct->IsExternal());
		REQUIRE(Struct->Fields.Num() == 2);
		CHECK(FStringView(Struct->Fields[1].Name) == TEXTVIEW("Count"));
		CHECK(Struct->Fields[1].ComponentIndex == 3);
		CHECK(Struct->Fields[1].FlatFieldIndex == 1);
		REQUIRE(Struct->GetNumComponents() == 4);
		CHECK(Struct->ComponentTypes[0] == EValueComponentType::Float);
		CHECK(Struct->ComponentTypes[3] == EValueComponentType::Int);
		CHECK(TArray<EValueType>(Struct->FlatFieldTypes) == TArray<EValueType>{ EValueType::Float3, EValueType::Int1 });
		CHECK(Registry.FindType(Struct->Hash) == Struct);
		CHECK(Registry.FindType(Struct->Hash + 1) == nullptr);

		// The same name and fields give the same type; another name, or another field type, gives another.
		CHECK(Registry.NewType(Initializer) == Struct);
		FStructTypeInitializer Renamed = Initializer;
		Renamed.Name = TEXTVIEW("FTestRenamed");
		const FStructType* RenamedStruct = Registry.NewType(Renamed);
		CHECK(RenamedStruct != Struct);
		CHECK(RenamedStruct->Hash != Struct->Hash);
		// A separate registry, so the declarations below hold one type of each name.
		{
			FStructTypeRegistry OtherRegistry(Allocator);
			const FStructType* Same = OtherRegistry.NewType(Initializer);
			CHECK(Same->Hash == Struct->Hash);
			const FStructFieldInitializer RetypedFields[] = { { TEXTVIEW("Position"), EValueType::Float4 }, { TEXTVIEW("Count"), EValueType::Int1 } };
			FStructTypeInitializer Retyped = Initializer;
			Retyped.Fields = RetypedFields;
			const FStructType* RetypedStruct = OtherRegistry.NewType(Retyped);
			CHECK(RetypedStruct != Same);
			CHECK(RetypedStruct->Hash != Struct->Hash);
		}

		// An external type is known by name only. It has no derivative type, so neither does a struct whose only field has
		// that type.
		const FStructType* External = Registry.NewExternalType(TEXTVIEW("FExternalType"));
		REQUIRE(External);
		CHECK(External->IsExternal());
		CHECK(External->DerivativeType == nullptr);
		CHECK(Registry.FindType(External->Hash) == External);
		const FStructFieldInitializer HolderFields[] = { { TEXTVIEW("Opaque"), FType(External) } };
		FStructTypeInitializer HolderInitializer;
		HolderInitializer.Name = TEXTVIEW("FTestHolder");
		HolderInitializer.Fields = HolderFields;
		const FStructType* Holder = Registry.NewType(HolderInitializer);
		REQUIRE(Holder);
		CHECK(Holder->DerivativeType == nullptr);

		// The derivative type has a field of the derivative type for each field that has one, under the same name.
		const FStructType* Derivative = Struct->DerivativeType;
		REQUIRE(Derivative);
		CHECK(FStringView(Derivative->Name) == TEXTVIEW("FTestStruct_Deriv"));
		REQUIRE(Derivative->Fields.Num() == 2);
		CHECK(FStringView(Derivative->Fields[0].Name) == TEXTVIEW("Position"));
		CHECK(Derivative->Fields[0].Type == EValueType::Float3);
		CHECK(FStringView(Derivative->Fields[1].Name) == TEXTVIEW("Count"));
		CHECK(Derivative->Fields[1].Type == EValueType::Float1);
		CHECK(Derivative->DerivativeType == nullptr);
		CHECK(Registry.FindType(Derivative->Hash) == Derivative);

		// A struct field is flattened into the outer type's components.
		const FStructFieldInitializer OuterFields[] = { { TEXTVIEW("Inner"), FType(Struct) }, { TEXTVIEW("Weight"), EValueType::Float1 }, { TEXTVIEW("Flag"), EValueType::Bool1 }, { TEXTVIEW("Holder"), FType(Holder) } };
		FStructTypeInitializer OuterInitializer;
		OuterInitializer.Name = TEXTVIEW("FTestOuter");
		OuterInitializer.Fields = OuterFields;
		const FStructType* Outer = Registry.NewType(OuterInitializer);
		REQUIRE(Outer);
		REQUIRE(Outer->GetNumComponents() == 6);
		CHECK(TArray<EValueType>(Outer->FlatFieldTypes) == TArray<EValueType>{ EValueType::Float3, EValueType::Int1, EValueType::Float1, EValueType::Bool1 });
		CHECK(Outer->ComponentTypes[3] == EValueComponentType::Int);
		CHECK(Outer->ComponentTypes[4] == EValueComponentType::Float);
		CHECK(Outer->ComponentTypes[5] == EValueComponentType::Bool);
		REQUIRE(Outer->Fields.Num() == 4);
		CHECK(Outer->Fields[1].ComponentIndex == 4);
		CHECK(Outer->Fields[1].FlatFieldIndex == 2);
		CHECK(Outer->Fields[2].ComponentIndex == 5);
		CHECK(Outer->Fields[3].ComponentIndex == 6);

		// The outer derivative type has the inner struct's derivative type, and nothing for the field without one.
		const FStructType* OuterDerivative = Outer->DerivativeType;
		REQUIRE(OuterDerivative);
		CHECK(FStringView(OuterDerivative->Name) == TEXTVIEW("FTestOuter_Deriv"));
		REQUIRE(OuterDerivative->Fields.Num() == 3);
		CHECK(FStringView(OuterDerivative->Fields[0].Name) == TEXTVIEW("Inner"));
		CHECK(OuterDerivative->Fields[0].Type == FType(Derivative));
		CHECK(FStringView(OuterDerivative->Fields[1].Name) == TEXTVIEW("Weight"));
		CHECK(FStringView(OuterDerivative->Fields[2].Name) == TEXTVIEW("Flag"));
		CHECK(OuterDerivative->Fields[2].Type == EValueType::Float1);

		// A struct value is written in HLSL as a braced list, and in a description without braces.
		FValue StructValue{ FType(Struct) };
		StructValue.Component[0] = 1.0f;
		StructValue.Component[1] = 0.5f;
		StructValue.Component[2] = 0.0f;
		StructValue.Component[3] = 5;
		CHECK(ToHLSL(StructValue) == TEXT("{ 1.00000000, 0.50000000, 0.00000000, 5 }"));
		CHECK(ToDescription(StructValue) == TEXT("1, 0.5, 0, 5"));

		TStringBuilder<2048> Code;
		Registry.EmitDeclarationsCode(Code);
		const FStringView Declarations = Code.ToView();
		CHECK(Declarations.Contains(TEXTVIEW("struct FTestStruct\n{\n\tfloat3 Position;\n\tint Count;\n};\n")));
		CHECK(Declarations.Contains(TEXTVIEW("FTestStruct FTestStruct_SetPosition(FTestStruct Self, float3 Value) { Self.Position = Value; return Self; }\n")));
		CHECK(Declarations.Contains(TEXTVIEW("FTestStruct FTestStruct_SetCount(FTestStruct Self, int Value) { Self.Count = Value; return Self; }\n")));
		CHECK(Declarations.Contains(TEXTVIEW("struct FTestStruct_Deriv\n{\n\tfloat3 Position;\n\tfloat Count;\n};\n")));
		CHECK(Declarations.Contains(TEXTVIEW("struct FTestOuter\n{\n\tFTestStruct Inner;\n\tfloat Weight;\n\tbool Flag;\n\tFTestHolder Holder;\n};\n")));
		CHECK(Declarations.Contains(TEXTVIEW("FTestOuter FTestOuter_SetInner(FTestOuter Self, FTestStruct Value) { Self.Inner = Value; return Self; }\n")));
		CHECK(Declarations.Contains(TEXTVIEW("struct FTestOuter_Deriv\n{\n\tFTestStruct_Deriv Inner;\n\tfloat Weight;\n\tfloat Flag;\n};\n")));
		CHECK(Declarations.Contains(TEXTVIEW("struct FTestHolder\n{\n\tFExternalType Opaque;\n};\n")));
		CHECK_FALSE(Declarations.Contains(TEXTVIEW("struct FExternalType")));
		// Types are declared in the order they were made, so a type comes before the types made from it.
		CHECK(Declarations.Find(TEXTVIEW("struct FTestStruct\n")) < Declarations.Find(TEXTVIEW("struct FTestOuter\n")));
		CHECK(Declarations.Find(TEXTVIEW("struct FTestHolder\n")) < Declarations.Find(TEXTVIEW("struct FTestOuter\n")));
	}
}

} // namespace UE::MaterialBuild::Tests::ShaderValueCodegen

#endif // WITH_LOW_LEVEL_TESTS && UE_LLT_WITH_OWN_TEST_INITIALIZATION && WITH_EDITOR
