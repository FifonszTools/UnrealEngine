// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Containers/UnrealString.h"
#include "Nodes/VerseCodeModelClass.h"
#include "Nodes/VerseCodeModelField.h"
#include "Nodes/VerseCodeModelValue.h"
#include "Types/VerseCodeModelPath.h"
#include "Types/VerseCodeModelType.h"
#include "VerseCodeModel.h"
#include "VerseCodeModelTestScope.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelTypeStructureTest, "System.VerseCodeModel.DeclaredType.Structure", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelTypeStructureTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;

	const UE::Core::FVersePath ColorPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("some_color"));

	TestFalse(TEXT("A default type is invalid"), FVerseCodeModelType().IsValid());
	TestFalse(TEXT("A Named type with no path is invalid"), FVerseCodeModelType::Named(UE::Core::FVersePath()).IsValid());
	TestFalse(TEXT("An Unsupported type with no text is invalid"), FVerseCodeModelType::Unsupported(FString()).IsValid());
	TestFalse(TEXT("An array of an invalid type is invalid"), FVerseCodeModelType::ArrayOf(FVerseCodeModelType()).IsValid());

	TestEqual(TEXT("int"), FVerseCodeModelType::Int().ToDisplayText(), FString(TEXT("int")));
	TestEqual(TEXT("string"), FVerseCodeModelType::String().ToDisplayText(), FString(TEXT("string")));
	TestEqual(TEXT("A Named type displays its simple name"), FVerseCodeModelType::Named(ColorPath).ToDisplayText(), FString(TEXT("some_color")));
	TestEqual(TEXT("[]color"), FVerseCodeModelType::ArrayOf(FVerseCodeModelType::Named(ColorPath)).ToDisplayText(), FString(TEXT("[]some_color")));
	TestEqual(TEXT("[]?int"), FVerseCodeModelType::ArrayOf(FVerseCodeModelType::OptionOf(FVerseCodeModelType::Int())).ToDisplayText(), FString(TEXT("[]?int")));
	TestEqual(TEXT("Unsupported text"), FVerseCodeModelType::Unsupported(TEXT("weak_map(int, int)")).ToDisplayText(), FString(TEXT("weak_map(int, int)")));
	TestEqual(TEXT("subtype(t)"), FVerseCodeModelType::SubtypeOf(FVerseCodeModelType::Named(ColorPath)).ToDisplayText(), FString(TEXT("subtype(some_color)")));
	TestEqual(TEXT("[]subtype(t)"), FVerseCodeModelType::ArrayOf(FVerseCodeModelType::SubtypeOf(FVerseCodeModelType::Named(ColorPath))).ToDisplayText(), FString(TEXT("[]subtype(some_color)")));
	TestTrue(TEXT("A subtype's kind"), FVerseCodeModelType::SubtypeOf(FVerseCodeModelType::Named(ColorPath)).GetKind() == EVerseCodeModelTypeKind::Subtype);

	const FVerseCodeModelType Nested = FVerseCodeModelType::ArrayOf(FVerseCodeModelType::OptionOf(FVerseCodeModelType::Named(ColorPath)));
	TestTrue(TEXT("Outermost kind"), Nested.GetKind() == EVerseCodeModelTypeKind::Array);
	TestTrue(TEXT("Terminal kind"), Nested.GetTerminalKind() == EVerseCodeModelTypeKind::Named);
	TestEqual(TEXT("Two formers"), Nested.GetFormers().Num(), 2);
	TestTrue(TEXT("Outermost first"), Nested.GetFormers()[0] == EVerseCodeModelTypeFormer::Array && Nested.GetFormers()[1] == EVerseCodeModelTypeFormer::Option);
	TestTrue(TEXT("The path is the terminal's, under any former"), Nested.GetVersePath() == ColorPath);
	TestEqual(TEXT("The terminal spells itself"), Nested.GetTerminalDisplayText(), FString(TEXT("some_color")));
	TestTrue(TEXT("A terminal has no former"), FVerseCodeModelType::Int().GetFormers().IsEmpty());
	TestTrue(TEXT("Structural equality"), Nested == FVerseCodeModelType::ArrayOf(FVerseCodeModelType::OptionOf(FVerseCodeModelType::Named(ColorPath))));
	TestTrue(TEXT("Formers order matters"), Nested != FVerseCodeModelType::OptionOf(FVerseCodeModelType::ArrayOf(FVerseCodeModelType::Named(ColorPath))));
	TestTrue(TEXT("Supported all the way down"), Nested.IsSupported());
	TestFalse(TEXT("An array of an unsupported type is unsupported"), FVerseCodeModelType::ArrayOf(FVerseCodeModelType::Unsupported(TEXT("any"))).IsSupported());

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelDeclaredTypeExtractTest, "System.VerseCodeModel.DeclaredType.Extract", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelDeclaredTypeExtractTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;

	const FVerseCodeModelTestScope Scope(TEXT(R"(
		dt_num<public> := int
		dt_kind<public> := enum{Red, Green}
		dt_base<public> := class {}
		dt_sub<public> := class(dt_base) {}
		dt_subject<public> := class:
		    Word<public>:string = "a"
		    Num<public>:dt_num = 3
		    Kind<public>:dt_kind = dt_kind.Red
		    Maybe<public>:?int = false
		    Anything<public>:?any = false
		    Nested<public>:[]?int = array{}
		    var Counter<public>:int = 1
		    Part<public>:dt_base = dt_sub{}
	)"));

	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Class = Scope.FindSubjectClass(*this, TEXT("dt_subject"));
	if (!Class.IsValid())
	{
		return false;
	}

	// Kind by kind, so a failure says what was extracted rather than that something was.
	const auto Describe = [](const FVerseCodeModelType& Type)
	{
		if (!Type.IsValid())
		{
			return FString(TEXT("<invalid>"));
		}

		FString Text;
		for (const EVerseCodeModelTypeFormer Former : Type.GetFormers())
		{
			Text += Former == EVerseCodeModelTypeFormer::Array ? TEXT("Array(") : TEXT("Option(");
		}

		switch (Type.GetTerminalKind())
		{
		case EVerseCodeModelTypeKind::Named: return Text + TEXT("Named:") + Type.GetVersePath().ToString();
		case EVerseCodeModelTypeKind::Unsupported: return Text + TEXT("Unsupported:") + Type.GetText();
		default: return Text + Type.GetTerminalDisplayText();
		}
	};

	const auto TestType = [this, &Class, &Describe](const TCHAR* FieldName, const FVerseCodeModelType& Expected)
	{
		const TSharedPtr<const FVerseCodeModelField> Field = Class->GetField(FieldName).Pin();
		if (TestNotNull(*FString::Printf(TEXT("%s field"), FieldName), Field.Get()))
		{
			TestEqual(*FString::Printf(TEXT("%s declared type"), FieldName), Describe(Field->GetType()), Describe(Expected));
		}
	};

	TestType(TEXT("Word"), FVerseCodeModelType::String());
	TestType(TEXT("Num"), FVerseCodeModelType::Named(FVerseCodeModelTestScope::MakeTestVersePath(TEXT("dt_num"))));
	TestType(TEXT("Kind"), FVerseCodeModelType::Named(FVerseCodeModelTestScope::MakeTestVersePath(TEXT("dt_kind"))));
	TestType(TEXT("Maybe"), FVerseCodeModelType::OptionOf(FVerseCodeModelType::Int()));
	TestType(TEXT("Nested"), FVerseCodeModelType::ArrayOf(FVerseCodeModelType::OptionOf(FVerseCodeModelType::Int())));
	TestType(TEXT("Counter"), FVerseCodeModelType::Int());
	TestType(TEXT("Part"), FVerseCodeModelType::Named(FVerseCodeModelTestScope::MakeTestVersePath(TEXT("dt_base"))));

	if (const TSharedPtr<const FVerseCodeModelField> Part = Class->GetField(TEXT("Part")).Pin())
	{
		const TSharedPtr<const FVerseCodeModelArchetypeValue> Archetype = CastNode<FVerseCodeModelArchetypeValue>(Part->GetValue().Pin());
		if (TestNotNull(TEXT("Part holds an archetype"), Archetype.Get()))
		{
			TestTrue(TEXT("Of the subtype"), Archetype->GetTypeVersePath() == FVerseCodeModelTestScope::MakeTestVersePath(TEXT("dt_sub")));
		}

		// The declaration names the base, and the writer spells what the model names rather than what the value is.
		const FString Exported = Part->ExportVerseText().Get(FString());
		TestTrue(*FString::Printf(TEXT("Exported as the declared type: %s"), *Exported), StripWhitespace(Exported).Contains(TEXT("Part<public>:dt_base=dt_sub{}")));
	}

	if (const TSharedPtr<const FVerseCodeModelField> Maybe = Class->GetField(TEXT("Maybe")).Pin())
	{
		TestTrue(TEXT("An option of int holds an option value"), Maybe->GetValue().Pin()->IsA<FVerseCodeModelOptionValue>());
	}

	// A value the model cannot spell still knows what it was declared as.
	if (const TSharedPtr<const FVerseCodeModelField> Anything = Class->GetField(TEXT("Anything")).Pin())
	{
		TestTrue(TEXT("An option of any is no option value: the expression it spells"), Anything->GetValue().Pin()->IsA<FVerseCodeModelExpressionValue>());
		TestEqual(TEXT("Which holds its text"), Anything->GetValue().Pin()->ToDisplayString(), FString(TEXT("false")));
		TestEqual(TEXT("But displays its declared type"), Anything->GetValue().Pin()->GetDeclaredType().ToDisplayText(), FString(TEXT("?any")));
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelDeclaredTypeSetTypeTest, "System.VerseCodeModel.DeclaredType.SetType", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelDeclaredTypeSetTypeTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;

	FString UpdatedSourceText;
	{
		const FVerseCodeModelTestScope Scope(TEXT(R"(
			set_type_iface<public> := interface {}
			set_type_subject<public> := class:
			    NoInit<public>:int
			    Maybe<public>:int
			    Shape<public>:int
			    Count<public>:int = 1
		)"));

		if (!Scope.ReportCompiled(*this))
		{
			return false;
		}

		const TSharedPtr<FVerseCodeModelClass> Class = Scope.FindSubjectClass(*this, TEXT("set_type_subject"));
		if (!Class.IsValid())
		{
			return false;
		}

		const TSharedPtr<FVerseCodeModelField> NoInit = Class->GetMutableField(TEXT("NoInit")).Pin();
		const TSharedPtr<FVerseCodeModelField> Maybe = Class->GetMutableField(TEXT("Maybe")).Pin();
		const TSharedPtr<FVerseCodeModelField> Shape = Class->GetMutableField(TEXT("Shape")).Pin();
		const TSharedPtr<FVerseCodeModelField> Count = Class->GetMutableField(TEXT("Count")).Pin();
		if (!TestNotNull(TEXT("NoInit field"), NoInit.Get()) || !TestNotNull(TEXT("Maybe field"), Maybe.Get()) || !TestNotNull(TEXT("Shape field"), Shape.Get()) || !TestNotNull(TEXT("Count field"), Count.Get()))
		{
			return false;
		}

		TestFalse(TEXT("A declaration with an initializer keeps the type its value spells"), Count->SetType(FVerseCodeModelType::Float()));
		TestTrue(TEXT("Count is untouched"), Count->GetType() == FVerseCodeModelType::Int() && !Count->IsModified());

		TestFalse(TEXT("A type the model cannot write is refused"), NoInit->SetType(FVerseCodeModelType::Unsupported(TEXT("weak_map(int, int)"))));
		TestFalse(TEXT("An invalid type is refused"), NoInit->SetType(FVerseCodeModelType()));
		TestTrue(TEXT("The type it already has is accepted"), NoInit->SetType(FVerseCodeModelType::Int()));
		TestFalse(TEXT("And changes nothing"), NoInit->IsModified());

		TestTrue(TEXT("NoInit retyped"), NoInit->SetType(FVerseCodeModelType::Float()));
		TestTrue(TEXT("NoInit is a float now"), NoInit->GetType() == FVerseCodeModelType::Float());
		TestTrue(TEXT("Holding the unauthored value of it"), NoInit->GetValue().Pin()->IsA<FVerseCodeModelFloatValue>());
		TestTrue(TEXT("Still with no initializer"), NoInit->GetInitializer() == EVerseCodeModelFieldInitializer::Missing);
		TestTrue(TEXT("Retyping modifies the field"), NoInit->IsModified());

		TestTrue(TEXT("Maybe retyped to an option"), Maybe->SetType(FVerseCodeModelType::OptionOf(FVerseCodeModelType::Int())));
		const TSharedPtr<const FVerseCodeModelOptionValue> MaybeOption = CastNode<FVerseCodeModelOptionValue>(Maybe->GetValue().Pin());
		TestTrue(TEXT("Maybe holds an unset option"), MaybeOption.IsValid() && !MaybeOption->IsSet());

		// A type the model has no value for can still be declared: nothing is instantiated.
		TestTrue(TEXT("Shape retyped to an interface"), Shape->SetType(FVerseCodeModelType::Named(FVerseCodeModelTestScope::MakeTestVersePath(TEXT("set_type_iface")))));
		TestTrue(TEXT("Shape holds an unsupported value"), Shape->GetValue().Pin()->IsA<FVerseCodeModelUnsupportedValue>());

		if (!Scope.RegenerateSource(*this, TEXT("set_type_subject"), UpdatedSourceText))
		{
			return false;
		}
	}

	const FString Stripped = StripWhitespace(UpdatedSourceText);
	TestTrue(*FString::Printf(TEXT("NoInit is declared as a float: %s"), *UpdatedSourceText), Stripped.Contains(TEXT("NoInit<public>:float")));
	TestFalse(TEXT("With no initializer"), Stripped.Contains(TEXT("NoInit<public>:float=")));
	TestTrue(TEXT("Maybe is declared as an option"), Stripped.Contains(TEXT("Maybe<public>:?int")));
	TestFalse(TEXT("With no initializer either"), Stripped.Contains(TEXT("Maybe<public>:?int=")));
	TestTrue(TEXT("Shape is declared as the interface"), Stripped.Contains(TEXT("Shape<public>:set_type_iface")));
	TestFalse(TEXT("With no initializer"), Stripped.Contains(TEXT("Shape<public>:set_type_iface=")));
	TestTrue(TEXT("Count is as it was"), Stripped.Contains(TEXT("Count<public>:int=1")));

	const FVerseCodeModelTestScope Reparsed(UpdatedSourceText);
	if (!Reparsed.ReportCompiled(*this))
	{
		return false;
	}

	if (const TSharedPtr<FVerseCodeModelClass> Class = Reparsed.FindSubjectClass(*this, TEXT("set_type_subject")))
	{
		const TSharedPtr<const FVerseCodeModelField> NoInit = Class->GetField(TEXT("NoInit")).Pin();
		if (TestNotNull(TEXT("Reparsed NoInit"), NoInit.Get()))
		{
			TestTrue(TEXT("Reparsed as a float"), NoInit->GetType() == FVerseCodeModelType::Float());
			TestTrue(TEXT("Reparsed with no initializer"), NoInit->GetInitializer() == EVerseCodeModelFieldInitializer::Missing);
		}

		const TSharedPtr<const FVerseCodeModelField> Maybe = Class->GetField(TEXT("Maybe")).Pin();
		if (TestNotNull(TEXT("Reparsed Maybe"), Maybe.Get()))
		{
			TestTrue(TEXT("Reparsed as an option"), Maybe->GetType() == FVerseCodeModelType::OptionOf(FVerseCodeModelType::Int()));
		}
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelOverrideTypeOnlyTest, "System.VerseCodeModel.DeclaredType.OverrideTypeOnly", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelOverrideTypeOnlyTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;

	FString UpdatedSourceText;
	{
		// A state machine's shape: the parent is declared by its type alone, and a machine narrows it.
		const FVerseCodeModelTestScope Scope(TEXT(R"(
			ot_base_state<public> := class {}
			ot_some_state<public> := class(ot_base_state) {}
			ot_machine<public> := class:
			    Parent<public>:ot_base_state
			ot_sub_machine<public> := class(ot_machine) {}
		)"));

		if (!Scope.ReportCompiled(*this))
		{
			return false;
		}

		const TSharedPtr<FVerseCodeModelClass> Class = Scope.FindSubjectClass(*this, TEXT("ot_sub_machine"));
		if (!Class.IsValid())
		{
			return false;
		}

		const TSharedPtr<FVerseCodeModelField> Parent = Class->RequestFieldOverride(TEXT("Parent")).Pin();
		if (!TestNotNull(TEXT("Parent override"), Parent.Get()))
		{
			return false;
		}

		TestTrue(TEXT("The override has no initializer, as the declaration it shadows"), Parent->GetInitializer() == EVerseCodeModelFieldInitializer::Missing);
		TestTrue(TEXT("Narrowed"), Parent->SetType(FVerseCodeModelType::Named(FVerseCodeModelTestScope::MakeTestVersePath(TEXT("ot_some_state")))));
		TestTrue(TEXT("Holds an archetype of the narrowed type"), Parent->GetValue().Pin()->IsA<FVerseCodeModelArchetypeValue>());

		if (!Scope.RegenerateSource(*this, TEXT("ot_sub_machine"), UpdatedSourceText))
		{
			return false;
		}
	}

	const FString Stripped = StripWhitespace(UpdatedSourceText);
	TestTrue(*FString::Printf(TEXT("The override is written as its type alone: %s"), *UpdatedSourceText), Stripped.Contains(TEXT("Parent<override>:ot_some_state")));
	TestFalse(TEXT("No initializer"), Stripped.Contains(TEXT("Parent<override>:ot_some_state=")));

	const FVerseCodeModelTestScope Reparsed(UpdatedSourceText);
	if (!Reparsed.ReportCompiled(*this))
	{
		return false;
	}

	if (const TSharedPtr<FVerseCodeModelClass> Class = Reparsed.FindSubjectClass(*this, TEXT("ot_sub_machine")))
	{
		const TSharedPtr<const FVerseCodeModelField> Parent = Class->GetField(TEXT("Parent")).Pin();
		if (TestNotNull(TEXT("Reparsed Parent"), Parent.Get()))
		{
			TestTrue(TEXT("Reparsed as an override"), Parent->GetOrigin() == EVerseCodeModelMemberOrigin::Override);
			TestTrue(TEXT("Of the narrowed type"), Parent->GetType() == FVerseCodeModelType::Named(FVerseCodeModelTestScope::MakeTestVersePath(TEXT("ot_some_state"))));
			TestTrue(TEXT("With no initializer"), Parent->GetInitializer() == EVerseCodeModelFieldInitializer::Missing);
		}
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelDeclaredTypeParseTextTest, "System.VerseCodeModel.DeclaredType.ParseText", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelDeclaredTypeParseTextTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;

	const FVerseCodeModelTestScope Scope(TEXT(R"(
		pt_num<public> := int
		pt_kind<public> := enum{Red, Green}
		pt_base<public> := class {}
		pt_subject<public> := class:
		    Num<public>:int = 3
	)"));

	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const FVerseCodeModel& CodeModel = Scope.GetCodeModel();
	const UE::Core::FVersePath Context = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("pt_subject"));
	const FVerseCodeModelType Base = FVerseCodeModelType::Named(FVerseCodeModelTestScope::MakeTestVersePath(TEXT("pt_base")));
	const FVerseCodeModelType Kind = FVerseCodeModelType::Named(FVerseCodeModelTestScope::MakeTestVersePath(TEXT("pt_kind")));
	const FVerseCodeModelType Num = FVerseCodeModelType::Named(FVerseCodeModelTestScope::MakeTestVersePath(TEXT("pt_num")));

	const auto Parses = [this, &CodeModel, &Context](const TCHAR* Text, const FVerseCodeModelType& Expected)
	{
		const TOptional<FVerseCodeModelType> Type = CodeModel.Text().ParseType(Text, Context);
		TestTrue(FString::Printf(TEXT("'%s' parses as '%s'"), Text, *Expected.ToDisplayText()), Type.IsSet() && *Type == Expected);
	};

	Parses(TEXT("int"), FVerseCodeModelType::Int());
	Parses(TEXT("string"), FVerseCodeModelType::String());
	Parses(TEXT("[]?int"), FVerseCodeModelType::ArrayOf(FVerseCodeModelType::OptionOf(FVerseCodeModelType::Int())));
	Parses(TEXT("pt_base"), Base);
	Parses(TEXT("subtype(pt_base)"), FVerseCodeModelType::SubtypeOf(Base));
	Parses(TEXT("[]subtype(pt_base)"), FVerseCodeModelType::ArrayOf(FVerseCodeModelType::SubtypeOf(Base)));
	Parses(TEXT("pt_kind"), Kind);
	Parses(TEXT("pt_num"), Num);
	Parses(*Base.GetVersePath().ToString(), Base);

	TOptional<FVerseCodeModelType> Type = CodeModel.Text().ParseType(TEXT("no_such_type"), Context);
	TestTrue(TEXT("An unknown name is a type naming nothing"), Type.IsSet() && !Type->IsValid());

	Type = CodeModel.Text().ParseType(TEXT("weak_map(int, int)"), Context);
	TestTrue(TEXT("A weak map is unsupported and keeps its text"), Type.IsSet() && !Type->IsSupported() && StripWhitespace(Type->ToDisplayText()) == TEXT("weak_map(int,int)"));

	TestFalse(TEXT("A declaration is not a type"), CodeModel.Text().ParseType(TEXT("Num:int = 3"), Context).IsSet());
	TestFalse(TEXT("A type spec is not a type"), CodeModel.Text().ParseType(TEXT("Num:int"), Context).IsSet());
	TestFalse(TEXT("Empty text is not a type"), CodeModel.Text().ParseType(TEXT(""), Context).IsSet());
	TestFalse(TEXT("No class, no context to read in"), CodeModel.Text().ParseType(TEXT("int"), FVerseCodeModelTestScope::MakeTestVersePath(TEXT("pt_missing"))).IsSet());

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelDeclaredTypeParseValueTest, "System.VerseCodeModel.DeclaredType.ParseValue", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelDeclaredTypeParseValueTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;

	const FVerseCodeModelTestScope Scope(TEXT(R"(
		pv_color<public> := struct<concrete>:
		    R<public>:float = 0.0
		    G<public>:float = 0.0
		pv_color_alpha<public> := struct<concrete>:
		    Color<public>:pv_color = pv_color{}
		    A<public>:float = 1.0
		pv_subject<public> := class:
		    Num<public>:int = 3
	)"));

	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const FVerseCodeModel& CodeModel = Scope.GetCodeModel();
	const UE::Core::FVersePath Context = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("pv_subject"));
	const FVerseCodeModelType Color = FVerseCodeModelType::Named(FVerseCodeModelTestScope::MakeTestVersePath(TEXT("pv_color")));
	const FVerseCodeModelType ColorAlpha = FVerseCodeModelType::Named(FVerseCodeModelTestScope::MakeTestVersePath(TEXT("pv_color_alpha")));

	const TSharedPtr<FVerseCodeModelValue> Int = CodeModel.Text().ParseValue(TEXT("-7"), FVerseCodeModelType::Int(), Context);
	TestTrue(TEXT("An int"), CastNode<FVerseCodeModelIntValue>(Int.Get()) != nullptr && CastNode<FVerseCodeModelIntValue>(Int.Get())->GetValue() == -7);
	const TSharedPtr<FVerseCodeModelValue> Float = CodeModel.Text().ParseValue(TEXT("2.5"), FVerseCodeModelType::Float(), Context);
	TestTrue(TEXT("A float"), CastNode<FVerseCodeModelFloatValue>(Float.Get()) != nullptr && CastNode<FVerseCodeModelFloatValue>(Float.Get())->GetValue() == 2.5);
	const TSharedPtr<FVerseCodeModelValue> Logic = CodeModel.Text().ParseValue(TEXT("true"), FVerseCodeModelType::Logic(), Context);
	TestTrue(TEXT("A logic"), CastNode<FVerseCodeModelLogicValue>(Logic.Get()) != nullptr && CastNode<FVerseCodeModelLogicValue>(Logic.Get())->GetValue());
	const TSharedPtr<FVerseCodeModelValue> String = CodeModel.Text().ParseValue(TEXT("\"some text\""), FVerseCodeModelType::String(), Context);
	TestTrue(TEXT("A string"), CastNode<FVerseCodeModelStringValue>(String.Get()) != nullptr && CastNode<FVerseCodeModelStringValue>(String.Get())->GetValue() == TEXT("some text"));
	const TSharedPtr<FVerseCodeModelValue> Message = CodeModel.Text().ParseValue(TEXT("\"a message\""), FVerseCodeModelType::Message(), Context);
	TestTrue(TEXT("A message holds its text"), CastNode<FVerseCodeModelStringValue>(Message.Get()) != nullptr && Message->GetDeclaredType() == FVerseCodeModelType::Message());

	const auto IsFloatMember = [](const FVerseCodeModelValue* Value, const FName Name, const double Expected)
	{
		const FVerseCodeModelArchetypeValue* Archetype = CastNode<FVerseCodeModelArchetypeValue>(Value);
		const TSharedPtr<const FVerseCodeModelValue> Member = Archetype != nullptr ? Archetype->GetElementValueByName(Name).Pin() : nullptr;
		const FVerseCodeModelFloatValue* MemberFloat = CastNode<FVerseCodeModelFloatValue>(Member.Get());
		return MemberFloat != nullptr && MemberFloat->GetValue() == Expected;
	};

	const TSharedPtr<FVerseCodeModelValue> Plain = CodeModel.Text().ParseValue(TEXT("pv_color{R := 0.25}"), Color, Context);
	TestTrue(TEXT("An instance of a struct takes the member the text sets"), IsFloatMember(Plain.Get(), FName("R"), 0.25));
	TestTrue(TEXT("And keeps the default of the member the text leaves out"), IsFloatMember(Plain.Get(), FName("G"), 0.0));

	// The spelling asset data stores a default in: the struct qualified by its module, a struct inside it spelled plain.
	const FString ModulePath = GetVersePathParent(ColorAlpha.GetVersePath()).ToString();
	const FString QualifiedTypeText = FString::Printf(TEXT("(%s:)pv_color_alpha"), *ModulePath);
	const TOptional<FVerseCodeModelType> QualifiedType = CodeModel.Text().ParseType(QualifiedTypeText, Context);
	TestTrue(TEXT("A qualified name is a type"), QualifiedType.IsSet() && *QualifiedType == ColorAlpha);

	const TSharedPtr<FVerseCodeModelValue> Qualified = CodeModel.Text().ParseValue(QualifiedTypeText + TEXT("{Color:=pv_color{R:=0.250000, G:=0.500000}, A:=0.125000}"), ColorAlpha, Context);
	const FVerseCodeModelArchetypeValue* QualifiedArchetype = CastNode<FVerseCodeModelArchetypeValue>(Qualified.Get());
	if (TestNotNull(TEXT("A struct called by a qualified name is a value"), QualifiedArchetype))
	{
		TestTrue(TEXT("Of the struct the qualifier names"), QualifiedArchetype->GetTypeVersePath() == ColorAlpha.GetVersePath());
		TestTrue(TEXT("With its own member"), IsFloatMember(Qualified.Get(), FName("A"), 0.125));
		const TSharedPtr<const FVerseCodeModelValue> Inner = QualifiedArchetype->GetElementValueByName(FName("Color")).Pin();
		TestTrue(TEXT("And the members of the struct inside it"), IsFloatMember(Inner.Get(), FName("R"), 0.25) && IsFloatMember(Inner.Get(), FName("G"), 0.5));
	}

	TestNull(TEXT("A word is not an int"), CodeModel.Text().ParseValue(TEXT("seven"), FVerseCodeModelType::Int(), Context).Get());
	TestNull(TEXT("An int is not a float"), CodeModel.Text().ParseValue(TEXT("7"), FVerseCodeModelType::Float(), Context).Get());
	TestNull(TEXT("A member the struct does not have is refused"), CodeModel.Text().ParseValue(TEXT("pv_color{Nope := 1.0}"), Color, Context).Get());
	TestNull(TEXT("Another struct is not a value of the type"), CodeModel.Text().ParseValue(TEXT("pv_color{R := 1.0}"), ColorAlpha, Context).Get());
	TestNull(TEXT("Empty text is not a value"), CodeModel.Text().ParseValue(TEXT(""), FVerseCodeModelType::Int(), Context).Get());
	TestNull(TEXT("No class, no context to read in"), CodeModel.Text().ParseValue(TEXT("3"), FVerseCodeModelType::Int(), FVerseCodeModelTestScope::MakeTestVersePath(TEXT("pv_missing"))).Get());

	return true;
}

#endif // WITH_AUTOMATION_TESTS
