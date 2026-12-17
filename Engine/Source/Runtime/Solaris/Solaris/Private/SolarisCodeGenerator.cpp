// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#if WITH_VERSE_COMPILER && WITH_VERSE_BPVM

#include "SolarisCodeGenerator.h"

#include "Algo/Reverse.h"
#include "AutoRTFM/Defines.h"
#include "Misc/CoreMisc.h"
#include "Misc/StructBuilder.h"
#include "HAL/IConsoleManager.h"
#include "UObject/Script.h"
#include "SolarisArrayLibrary.h"
#include "SolarisClassGenerator.h"
#include "SolarisCoroutineLibrary.h"
#include "SolarisMapLibrary.h"
#include "SolarisMathLibrary.h"
#include "VerseStmLibrary.h"
#include "SolarisUtilLibrary.h"
#include "uLang/Common/Text/FilePathUtils.h"
#include "uLang/Diagnostics/Glitch.h"
#include "uLang/Semantics/Expression.h"
#include "uLang/Semantics/SemanticClass.h"
#include "uLang/Semantics/SemanticEnumeration.h"
#include "uLang/Semantics/SemanticFunction.h"
#include "uLang/Semantics/SemanticTypes.h"
#include "uLang/Semantics/Signature.h"
#include "uLang/Semantics/TypeAlias.h"
#include "uLang/Semantics/TypeVariable.h"
#include "ULangUEUtils.h"
#include "VerseVM/LegacyFunctionProperty.h"
#include "VerseVM/VVMNames.h"
#include "VerseVM/VVMVerseClass.h"
#include "VerseVM/VVMVerseFunction.h"
#include "VerseVM/VVMVerseStruct.h"
#include "VerseDynamicallyTypedValueLibrary.h"
#include "VerseNameStorage.h"
#include "VerseTask.h"
#include "VerseProfilingLibrary.h"
#include "VersePropertyGenerator.h"
#include "BPVerseInteropBindingRules.h"
#include "BPVerseInteropConversions.h"
#include "BPVerseInteropPlans.h"
#include "VerseScriptReflection.h"
#include "VerseUObjectGenerator.h"
#include "VVMULangNames.h"
#include "VVMULangUtils.h"

#if WITH_SOL_DISASSEMBLY
#include "ScriptDisassembler.h"
#endif

#include <type_traits>

//====================================================================================
// Debugging
//====================================================================================

#if WITH_SOL_DISASSEMBLY

static TAutoConsoleVariable<int32> CVarEnablePrintDisassembly(
	TEXT("sol.EnablePrintDisassembly"),
	static_cast<int32>(EPrintDisassemblyBehaviour::NoDisassembly),
	TEXT("When set to `1`, tests disassembling functions, but doesn't print anything.\nWhen set to `2`, debug prints disassembly per-generated function to the log.\nWhen set to `3`, also prints to `stdout`."),
	ECVF_Default);
#endif

// The maximum byte code length we allow per method.
// The name is deliberately nondescript to prevent "leaking", as the config property it replaces was.
static int32 CVar_MaxAllowedSize = 16 * 1024 * 1024;
static FAutoConsoleVariableRef CVarMaxAllowedSize(
	TEXT("sol.MaxAllowedSize"),
	CVar_MaxAllowedSize,
	TEXT("The maximum byte code length allowed per method."),
	ECVF_ReadOnly);

const FName FCodeGenerator::VarNameArchetypeResult(       "$ArchetypeResult");
const FName FCodeGenerator::VarNameArchetypeFieldValue(   "$ArchetypeFieldValue");
const FName FCodeGenerator::VarNameInstancingGraph(       "$InstancingGraph");
const FName FCodeGenerator::VarNameArgsTuple(             "$ArgsTuple");
const FName FCodeGenerator::VarNameAsyncBeginCount(       "$AsyncBeginCount");
const FName FCodeGenerator::VarNameAsyncEndCount(         "$AsyncEndCount");
const FName FCodeGenerator::VarNameAsyncResult(           "$AsyncResult");
const FName FCodeGenerator::VarNameAsyncTask(             "$AsyncTask");
const FName FCodeGenerator::VarNameCallee(                "$Callee");
const FName FCodeGenerator::VarNameLeftHandSide(          "$LeftHandSide");
const FName FCodeGenerator::VarNameRightHandSide(         "$RightHandSide");
const FName FCodeGenerator::VarNameKey(                   "$Key");
const FName FCodeGenerator::VarNameValueReference(        "$ValueReference");
const FName FCodeGenerator::VarNameExprResult(            "$ExprResult");
const FName FCodeGenerator::VarNameExprResultDummy(       "$ExprResultDummy");
const FName FCodeGenerator::VarNameExprResultStack(       "$ExprResultStack");
const FName FCodeGenerator::VarNameFallibleType(          "$FallibleType");
const FName FCodeGenerator::VarNameForLength(             "$ForLength");
const FName FCodeGenerator::VarNameForIndex(              "$ForIndex");
const FName FCodeGenerator::VarNameForIterable(           "$ForIterable");
const FName FCodeGenerator::VarNameForResult(             "$ForResult");
const FName FCodeGenerator::VarNameInvokeResultDummy(     "InvokeResultDummy");
const FName FCodeGenerator::VarNameInvokeSureResultDummy( "$InvokeSureResultDummy");
const FName FCodeGenerator::VarNameReflectedTemp(         "$ReflectedTemp");
const FName FCodeGenerator::VarNameOverrideArgument(      "$OverrideArgument");
const FName FCodeGenerator::VarNameOverrideResult(        "$OverrideResult");
const FName FCodeGenerator::VarNameRushResult(            "$RushResult");
const FName FCodeGenerator::VarNameTEMP(                  "$TEMP");

struct SCheckedResult final
{
	FCodeGenerator::EEmitResult Result;

	SCheckedResult(FCodeGenerator::EEmitResult InResult)
		: Result(InResult)
	{
	}

	operator FCodeGenerator::EEmitResult() const
	{
		return Result;
	}

	explicit operator bool() const
	{
		return FCodeGenerator::EEmitResult::HasError == Result;
	}
};

[[nodiscard]] static SCheckedResult Checked(FCodeGenerator::EEmitResult Result)
{
	return SCheckedResult{Result};
}

/// `LValue` without the conversions between a location and a reference to it that may wrap it.
AUTORTFM_DISABLE static const uLang::CExpressionBase& RemoveReferenceConversions(const uLang::CExpressionBase& LValue)
{
	using namespace uLang;
	if (const CExprPointerToReference* PointerToReference = AsNullable<CExprPointerToReference>(&LValue))
	{
		return RemoveReferenceConversions(*PointerToReference->Operand());
	}
	if (const CExprReferenceToValue* ReferenceToValue = AsNullable<CExprReferenceToValue>(&LValue))
	{
		return RemoveReferenceConversions(*ReferenceToValue->Operand());
	}
	return LValue;
}

/// Whether `DataDefinition` is a field of a class or an interface, which objects hold, rather than of a struct or a module.
AUTORTFM_DISABLE static bool IsClassField(const uLang::CDataDefinition& DataDefinition)
{
	using namespace uLang;
	const CScope& Scope = DataDefinition._EnclosingScope.GetLogicalScope();
	return Scope.GetKind() == CScope::EKind::Class && Scope.AsClass()->GetClassKind() == Cases<EClassKind::Class, EClassKind::Interface>;
}


/// Fill in `ParamProperties` the list of `FProperty*`s that should be used to
/// access each data definition contained in `Expression`.
/// @note This must be kept in sync with `GenParamNode`.
template <typename TParamDefinitionIterator>
AUTORTFM_DISABLE static TParamDefinitionIterator FillParamProperties(
	const uLang::CExpressionBase& Expression,
	TMap<const uLang::CDataDefinition*, TArray<FProperty*>>& ParamProperties,
	TParamDefinitionIterator I,
	TArray<FProperty*>& Properties,
	FProperty* Property)
{
	using namespace uLang;
	if (Expression.GetNodeType() == EAstNodeType::Invoke_MakeTuple)
	{
		Properties.Push(Property);
		const CExprMakeTuple& MakeTuple = static_cast<const CExprMakeTuple&>(Expression);
		UStruct* Struct = CastField<FStructProperty>(Property)->Struct;
		FProperty* ChildProperty = CastField<FProperty>(Struct->ChildProperties);
		for (const TSRef<CExpressionBase>& SubExpr : MakeTuple.GetSubExprs())
		{
			I = FillParamProperties(*SubExpr, ParamProperties, I, Properties, ChildProperty);
			ChildProperty = CastField<FProperty>(ChildProperty->Next);
		}
		Properties.Pop();
	}
	else if (Expression.GetNodeType() == EAstNodeType::Definition_Where)
	{
		const CExprWhere& Where = static_cast<const CExprWhere&>(Expression);
		I = FillParamProperties(*Where.Lhs(), ParamProperties, I, Properties, Property);
	}
	else if (Expression.GetNodeType() == EAstNodeType::Definition)
	{
		Properties.Push(Property);
		ParamProperties.Emplace(*I, Properties);
		++I;
		Properties.Pop();
	}
	else
	{
		ULANG_ERRORF("Unexpected parameter expression: %s", Expression.GetErrorDesc().AsCString());
	}
	return I;
}

FStructHelper::FStructHelper(UStruct* InStruct) : Struct(InStruct), ListBuilder(&Struct->ChildProperties)
{
	ListBuilder.MoveToEnd();
}

FFunctionHelper::FFunctionHelper(UFunction* InFunction, TSet<UObject*>* InIndirectDependencies) : Function(InFunction), ListBuilder(&Function->ChildProperties), IndirectDependencies(InIndirectDependencies)
{
	ListBuilder.MoveToEnd();
}

void FOutputDeviceStdout::Serialize(const TCHAR* V, ELogVerbosity::Type Verbosity, const class FName& Category)
{
	ULANG_LOGF(Display, FULangConversionUtils::TCharToULangStr(V).AsCString());
}

FCodeGenerator::FCodeGenerator(
		const uLang::CAstPackage&                    InPackage,
		UFunction*                                   InTargetFunction,
		UStruct*                                     InTargetContext,
		FProperty*                                   InTargetParmProperty,
		FProperty*                                   InInstancingGraphParmProperty,
		FProperty*                                   InCurrentlyInstantiatedObjectParmProperty,
		const uLang::CTypeBase*                      InSemReturnType,
		const uLang::SEffectSet                      InEffects,
		const uLang::CDefinition*                    InDefinition,
		const uLang::TSRef<uLang::CSemanticProgram>& InProgram,
		const SolarisIntrinsicMappings::FSemanticFunctionMap& InIntrinsicSemanticToUnrealFunctionMap,
		FSolClassGenerator&                          InClassDatabase,
		const uLang::SBuildContext&                  InBuildContext,
		FDebugMap*                                   OutDebugMap,
		FSolarisScopeBindingDataSimple*              InLinkTimeEvaluationBindingData)
	: SemReturnType(InSemReturnType)
#if WITH_SOL_DISASSEMBLY
	, StdoutOutputDevice(MakeShared<FOutputDeviceStdout>())
	, NullOutputDevice(MakeShared<FOutputDeviceNull>())
#endif
	, Effects(InEffects)
	, Package(&InPackage)
	, Definition(InDefinition)
	, ErrorContextExpr(InDefinition ? InDefinition->GetIrNode() : nullptr)
	, TargetFunction(InTargetFunction, InClassDatabase.GetLinkDependencyOnFunction(Definition))
	, TargetContext(InTargetContext)
	, TargetParmProperty(InTargetParmProperty)
	, TargetSelfProperty(FindUnlinkedPropertyByNameCheck(TargetContext.Struct, TCHAR_TO_ANSI(*FSolClassGenerator::ContextSelfName.ToString())))
	, bConstructor(static_cast<bool>(InInstancingGraphParmProperty))
	, ArchetypeInstancingGraphProperty(InInstancingGraphParmProperty)
	, ArchetypeObjectProperty(InCurrentlyInstantiatedObjectParmProperty)
	, bInsideLoop(false)
	, NextTransactionId(1000) // constant here has no special meaning other than to stick out when reading bytecode disassembly
	, ForLoopCurrentIteratorTransactionId(0)
	, FirstDoneEndLabels()
	, bSkipNextCodeBlockScope(false)
	, ScopeIdLast(0)
	, ScopeCurrent(nullptr)
	, CurrentTempVarId(0)
	, CurrentTaskBlock(nullptr)
	, ScriptWriter(InClassDatabase, OutDebugMap)
	, Program(InProgram)
	, ClassDatabase(InClassDatabase)
	, BuildContext(InBuildContext)
	, LinkTimeEvaluationBindingData(InLinkTimeEvaluationBindingData)
	, IntrinsicSemanticToUnrealFunctionMap(InIntrinsicSemanticToUnrealFunctionMap)
{
	ULANG_ASSERTF(InTargetFunction->Script.Num() == 0 || EnumHasAnyFlags(InTargetFunction->GetOuterUClass()->ClassFlags, CLASS_Native), "The script container of the target function must be empty prior to new code generation.");

	bool bCanRunOnClient{false};
	if (InDefinition)
	{
		if (InDefinition->_EnclosingScope.CanAccessEpicInternal())
		{
			bCanRunOnClient = true;
		}
		else if (auto* Func = InDefinition->AsNullable<uLang::CFunction>())
		{
			bCanRunOnClient = Func->CanBeCalledFromPredicts();
		}
		else if (const uLang::CClass* DefinitionClass = InDefinition->AsNullable<uLang::CClass>())
		{
			bCanRunOnClient = !DefinitionClass->_ConstructorEffects[uLang::EEffect::dictates];
		}
	}

	// Recorded even when the AutoRTFM guard below is not emitted, so client cooks other than Windows and Linux can strip the bytecode.
	if (UVerseFunction* TargetVerseFunction = Cast<UVerseFunction>(InTargetFunction))
	{
		if (bCanRunOnClient)
		{
			EnumRemoveFlags(TargetVerseFunction->VerseFunctionFlags, EVerseFunctionFlags::CannotRunOnClient);
		}
		else
		{
			EnumAddFlags(TargetVerseFunction->VerseFunctionFlags, EVerseFunctionFlags::CannotRunOnClient);
		}
	}

	// Need to be first in function, without the FScopedScriptLayer other instructions may, and will, be inserted before.
	{
		FScopedScriptLayer TempLayer(ScriptWriter);

		// As the assembler's ShouldGenerateAutoRTFMBytecode decides: a function with no AutoRTFM body has nothing to jump to.
		if (BuildContext._Params._bGenerateAutoRTFMBytecode && (BuildContext._Params._bGenerateAutoRTFMBytecodeForBPVerse || !Package || Package->_Dialect != uLang::EVerseDialect::BPVerse))
		{
			ScriptWriter << EX_JumpIfNot;
			AutoRTFMStartLabel = ScriptWriter.EmitJumpTarget();

			UFunction* StmEnabled = UVerseStmLibrary::StaticClass()->FindFunctionByName(GET_FUNCTION_NAME_CHECKED(UVerseStmLibrary, StmEnabled));
			ScriptWriter << EX_CallMath;
			ScriptWriter << StmEnabled;
			ScriptWriter << (bCanRunOnClient ? EX_True : EX_False);
			ScriptWriter << EX_EndFunctionParms;
		}

		EmitIrStmEnterFrame();
	}

	if (InDefinition && InDefinition->IsA<uLang::CFunction>())
	{
		const uLang::CFunction& Function = InDefinition->AsChecked<uLang::CFunction>();

		ParamDefinitions = &Function._Signature.GetParams();

		if (Function.IsCoercion())
		{
			// Coercion functions do not have a valid `IrNode`.  However, they
			// also always have only one parameter.
			ULANG_ASSERT(ParamDefinitions->Num() == 1);
			LocalProperties.Emplace((*ParamDefinitions)[0], TArray{TargetParmProperty});
		}
		else if (TargetParmProperty != nullptr)
		{
			const uLang::CExprFunctionDefinition* FunctionDefinition = Function.GetIrNode();
			ULANG_ASSERT(FunctionDefinition->Element()->GetNodeType() == uLang::EAstNodeType::Invoke_Invocation);
			const uLang::CExprInvocation& Element = static_cast<const uLang::CExprInvocation&>(*FunctionDefinition->Element());
			TArray<FProperty*> Properties;
			FillParamProperties(*Element.GetArgument(), LocalProperties, ParamDefinitions->begin(), Properties, TargetParmProperty);
		}
	}

	if (!FindClassVarAccessExpressions(InDefinition, Program, ClassDatabase, &ClassVarAccessExpressions))
	{
		AppendGlitch(InDefinition ? InDefinition->GetIrNode() : nullptr,
								 uLang::EDiagnostic::ErrToolchain_Internal,
								 uLang::CUTF8String("Error while searching for class var access expressions."));
	}

	ScopeStack.Reserve(32);
	TaskBlockStack.Reserve(32);
}

FCodeGenerator::~FCodeGenerator()
{
	if (WorkingEmitResult != EEmitResult::HasError)
	{
		// Close the script
		ScriptWriter << EX_EndOfScript;

		ScopePop();

		// And finalize the script (bake jump offsets, and copy resulting byte code to host function)
		ScriptWriter.Finalize(TargetFunction.Function->Script);

		if (!TargetFunction.AreAllCachedChildLocalPropertyNamesUnique())
		{
			// make sure the target function has no local properties that have the same name,
			// otherwise the wrong property reference might be generated when our code gets
			// deserialized (since the deserializer looks properties up by name)

			AppendGlitch(
				ErrorContextExpr,
				uLang::EDiagnostic::ErrAssembler_Internal,
				"Generated function bytecode local property names are not unique."
			);
		}

		// Check total byte code size against limit
		if (TargetFunction.Function->Script.Num() > CVar_MaxAllowedSize)
		{
			AppendGlitch(
				ErrorContextExpr,
				uLang::EDiagnostic::ErrAssembler_Internal,
				uLang::CUTF8String(
					"Byte code size (%d) exceeds maximum allowed size (%d) for VM function %s.",
					TargetFunction.Function->Script.Num(),
					CVar_MaxAllowedSize,
					FULangConversionUtils::FStringToULangStr(TargetFunction.Function->GetPathName()).AsCString())
				);

			TargetFunction.Function->Script.Empty();
			if (ScriptWriter.GetDebugMap())
			{
				ScriptWriter.GetDebugMap()->Tracepoints.Empty();
			}
		}

		// Local properties are zero initialized regardless of whether they are CPF_ZeroConstructor unless the function
		// has the FUNC_HasDefaults flag.
		// Look for locals that don't have CPF_ZeroConstructor, and set the FUNC_HasDefaults flag if any are found.
		UEProperty_Private::FPropertyListBuilderPostConstructLink ConstructLink(&TargetFunction.Function->FirstPropertyToInit);
		for (TFieldIterator<FProperty> PropIt(TargetFunction.Function, EFieldIteratorFlags::ExcludeSuper); PropIt; ++PropIt)
		{
			FProperty* Property = *PropIt;
			if (!Property->HasAnyPropertyFlags(CPF_Parm) && !Property->HasAnyPropertyFlags(CPF_ZeroConstructor))
			{
				ConstructLink.AppendTerminated(*Property);
				TargetFunction.Function->FunctionFlags |= FUNC_HasDefaults;
			}
		}
	}

#if WITH_SOL_DISASSEMBLY
	const EPrintDisassemblyBehaviour ShouldPrintDisassembly = static_cast<EPrintDisassemblyBehaviour>(CVarEnablePrintDisassembly.GetValueOnGameThread());
	FOutputDevice* OutputDevice = GLog;
	switch (ShouldPrintDisassembly)
	{
	case EPrintDisassemblyBehaviour::NoDisassembly:
		return;
	case EPrintDisassemblyBehaviour::Stdout:
		OutputDevice = &StdoutOutputDevice.Get();
		break;
	case EPrintDisassemblyBehaviour::TestOnly:
		OutputDevice = &NullOutputDevice.Get();
		break;
	case EPrintDisassemblyBehaviour::DebugPrintOnly:
		[[fallthrough]];
	default:
		break;
	}
	OutputDevice->Logf(TEXT("****** %s.%s @ %p ******"), *TargetFunction.Function->GetOuter()->GetName(), *TargetFunction.Function->GetName(), TargetFunction.Function);
	FKismetBytecodeDisassembler Disasm(*OutputDevice);
	Disasm.DisassembleStructure(TargetFunction.Function);
#endif
}

void FCodeGenerator::CodegenPrefix()
{
	// Always push one task block since coroutines can be invoked/spawned from methods
	TaskBlockPush();

	// For coroutines, in the beginning emit check for zero state, and potential jump to next state
	if (IsTargetCoroutine())
	{
		// Special handling for state 0 - jump to code after this preamble
		ScriptWriter << EX_JumpIfNot;
		FScriptWriter::LabelId ZeroStatePatchLabel = ScriptWriter.EmitJumpTarget();
		UFunction* NotEqualFunction = USolarisMathLibrary_Int::StaticClass()->FindFunctionByName(GET_FUNCTION_NAME_CHECKED(USolarisMathLibrary_Int, PredicateNotEqual));
		ULANG_ASSERT(NotEqualFunction);
		ScriptWriter << EX_CallMath;
		ScriptWriter << NotEqualFunction;
		UFunction* GetStateFunction = USolarisCoroutineLibrary::StaticClass()->FindFunctionByName(GET_FUNCTION_NAME_CHECKED(USolarisCoroutineLibrary, TaskGetState));
		ULANG_ASSERT(GetStateFunction);
		ScriptWriter << EX_CallMath;
		ScriptWriter << GetStateFunction;
		ScriptWriter << EX_Self;
		ScriptWriter << EX_EndFunctionParms;
		EmitInt64Constant (0);
		ScriptWriter << EX_EndFunctionParms;

		// Generic state handling - state is address to jump to
		static_assert(sizeof(CodeSkipSizeType) == sizeof(int32), "Offset size must be the same as int32 for this trick to work.");
		ScriptWriter << EX_ComputedJump;
		EmitConvertI32I64Begin();
		ScriptWriter << EX_CallMath;
		ScriptWriter << GetStateFunction;
		ScriptWriter << EX_Self;
		ScriptWriter << EX_EndFunctionParms;
		EmitConvertI32I64End();

		// Jump here when state is 0
		ScriptWriter.CommitJump(ZeroStatePatchLabel);
	}
	else if (ParamDefinitions)
	{
		// Set up default values for parameters for non-`suspends` functions.
		// This includes plain non-`suspends` functions, as well as the
		// initialization of a `suspends` function's related `task` class.
		for (const uLang::CDataDefinition* Param : *ParamDefinitions)
		{
			if (!Param->_bNamed)
			{
				continue;
			}
			const uLang::CExprDefinition* ParamNode = Param->GetIrNode();
			const uLang::TSPtr<uLang::CExpressionBase>& ParamValue = ParamNode->Value();
			if (!ParamValue)
			{
				continue;
			}
			// Generate code similar to
			// @code
			// if (!`Param):
			//     goto `LacksValue
			// goto `Done
			// `LacksValue:
			// `Param = option{`ParamValue}
			// `Done:
			// @endcode
			// to set a parameter to its default value if no explicit value is
			// provided.
			ScriptWriter << EX_JumpIfNot;
			FScriptWriter::LabelId LacksValueLabel = ScriptWriter.EmitJumpTarget();
			FField* ParamProperty = FindLastProperty(*Param, ParamNode);
			EmitIsOptionSet([&]
			{
				return EmitLocal(*Param, ParamNode);
			});
			ScriptWriter << EX_Jump;
			FScriptWriter::LabelId DoneLabel = ScriptWriter.EmitJumpTarget();
			ScriptWriter.CommitJump(LacksValueLabel);
			ScriptWriter.MarkInsertLocation();
			WorkingEmitResult = EmitLetLocal(*Param, ParamNode);
			if (WorkingEmitResult == EEmitResult::HasError)
			{
				return;
			}
			WorkingEmitResult = EmitMakeOptionFromValue(ParamProperty, [&]
			{
				return EmitExpression_Internal(ParamValue.Get(), (FProperty*)EResultDestination::Stack);
			});
			if (WorkingEmitResult == EEmitResult::HasError)
			{
				return;
			}
			ScriptWriter.CommitJump(DoneLabel);
			ScriptWriter.MarkInsertLocation();
		}
	}
}

bool FCodeGenerator::CodegenSuffix()
{
	// If there was an error, clear script and bail
	if (WorkingEmitResult != EEmitResult::HasError)
	{
		EmitIrStmEnd();

		// Append return statement if none provided
		if (WorkingEmitResult != EEmitResult::HasReturn)
		{
			const bool bSemReturnTypeIsVoid = SemReturnType->GetNormalType().IsA<uLang::CVoidType>();
			if (IsTargetCoroutine())
			{
				EmitSetCoroutineResult(ECoroutineResult::Complete);
			}
			else if (!bSemReturnTypeIsVoid)
			{
				// Produce an error if the method is expected to return a value, but does not return on all paths.
				AppendGlitch(
					ErrorContextExpr,
					uLang::EDiagnostic::ErrAssembler_Internal,
					uLang::CUTF8String(
						"Function `%s.%s` returns a value, but does not contain `return` statements on all paths.",
						TCHAR_TO_ANSI(*TargetFunction.Function->GetOuter()->GetName()),
						TCHAR_TO_ANSI(*TargetFunction.Function->GetName())));
			}

			// If the method returns void and can fail, we need to initialize the return value to a set
			// option void instead of leaving it unset, which will be interpreted as failure.
			const bool bEmittedReturnTypeIsVoid =
				bSemReturnTypeIsVoid ||
				bConstructor;
			if (bEmittedReturnTypeIsVoid && CanFail())
			{
				FProperty* ReturnProperty = ((UFunction*)TargetContext.Struct)->GetReturnProperty();
				ULANG_ASSERT(ReturnProperty);
				EmitLetLocal(ReturnProperty);
				EmitMakeOptionFromValue(ReturnProperty, [this]()
				{
					ScriptWriter << EX_ByteConst;
					ScriptWriter << uint8(EVerseTrue::Value);
				});
			}

			EmitIrStmLeaveFrame();
			ScriptWriter << EX_Return;
			ScriptWriter << EX_Nothing;
		}

		// For coroutines, emit code to suspend at the end which is called by top level suspend points when the subtask suspended
		if (IsTargetCoroutine() && CurrentTaskBlock->SuspendPoints.Num() > 0)
		{
			for (const FSuspendPoint& SuspendPoint : CurrentTaskBlock->SuspendPoints)
			{
				ScriptWriter.CommitJump(SuspendPoint.SuspendJumpPatchLabel);
			}
			EmitSetCoroutineResult(ECoroutineResult::Suspend);
			EmitIrStmLeaveFrame();
			ScriptWriter << EX_Return;
			ScriptWriter << EX_Nothing;
		}
	}
	return WorkingEmitResult != EEmitResult::HasError;
}

void FCodeGenerator::CodegenBeginVerseSTM()
{
	// Implicitly start a code block for function body.
	ScopePush();

	CodegenPrefix();

	if (CanFail())
	{
		ScriptWriter.BeginFailureContext();
	}

	FScriptWriter::LabelId Lbl = ScriptWriter.CreateLabel();
	ScriptWriter.PushLayer(Lbl);
}

bool FCodeGenerator::CodegenEndVerseSTM()
{
	ScriptWriter.PopLayer();

	FScriptWriter::FailureLabelArrayType FailureSkipLabels;

	if (CanFail())
	{
		ScriptWriter.EndFailureContext(FailureSkipLabels);
	}

	CodegenSuffix();

	TaskBlockPop();

	if (WorkingEmitResult != EEmitResult::HasError)
	{
		// If the method can fail, emit code at the end that failure will branch to, and return failure as an unset option at the end.
		if (FailureSkipLabels.Num())
		{
			ScriptWriter.CommitJumps(FailureSkipLabels);
			EmitIrStmEnd();
			FProperty* ReturnProperty = ((UFunction*)TargetContext.Struct)->GetReturnProperty();
			if (ReturnProperty)
			{
				EmitLetLocal(ReturnProperty);
				EmitOptionUnset(ReturnProperty);
			}

			if (IsTargetCoroutine())
			{
				EmitSetCoroutineResult(ECoroutineResult::Complete);
			}

			EmitIrStmLeaveFrame();
			ScriptWriter << EX_Return;
			ScriptWriter << EX_Nothing;
		}
	}

	return WorkingEmitResult != EEmitResult::HasError;
}

void FCodeGenerator::CodegenBeginAutoRTFM()
{
	ScriptWriter.CommitJump(AutoRTFMStartLabel);
	
	bCodegenUsingAutoRTFM = true;

	FScriptWriter::LabelId Lbl = ScriptWriter.CreateLabel();
	ScriptWriter.PushLayer(Lbl);

	CodegenPrefix();
}

bool FCodeGenerator::CodegenEndAutoRTFM()
{
	ScriptWriter.PopLayer();

	return CodegenSuffix();
}

bool FCodeGenerator::EmitExpression(const uLang::CExpressionBase* Expression, FProperty* ResultDestination)
{
	if (WorkingEmitResult != EEmitResult::HasError)
	{
		WorkingEmitResult = EmitExpression_Internal(Expression, ResultDestination ? ResultDestination : (FProperty*)EResultDestination::None);
	}
	return (WorkingEmitResult != EEmitResult::HasError);
}

void FCodeGenerator::EmitBeginNativeInitializer(FProperty* DataMemberProperty)
{
	ScriptWriter << EX_CallMath;
	ScriptWriter << USolarisUtilLibrary::StaticClass()->FindFunctionByName(GET_FUNCTION_NAME_CHECKED(USolarisUtilLibrary, CheckNativeInitializerConflict));

	ScriptWriter << EX_PropertyConst;
	ScriptWriter << DataMemberProperty;

	ScriptWriter.MarkInsertLocation();
}

void FCodeGenerator::EmitEndNativeInitializer()
{
	ScriptWriter << EX_EndFunctionParms;
}

bool FCodeGenerator::EmitDataMemberAssignment(FProperty* DataMemberProperty, const uLang::CExpressionBase* ValueExpression)
{
	FContextEmitter Context(*this);
	if (IsTargetCoroutine())
	{
		Context.StartContext([this]() {
			EmitSelf();
		});
	}

	// Need to mark insert locations, since order of execution matters for these...
	// otherwise, the CodeGenerator will insert supplementary expressions at the top of the function
	ScriptWriter.MarkInsertLocation();

	EmitLetInstanceVar(DataMemberProperty);
	auto EmitValue = [this, ValueExpression]() { return EmitExpression_Internal(ValueExpression, (FProperty*)FCodeGenerator::EResultDestination::Stack); };
	const EEmitResult Result = IsConvertedReflectedField(DataMemberProperty) ? EmitConvertVerseToUE(DataMemberProperty, EmitValue) : EmitValue();

	return Result != EEmitResult::HasError;
}

template <typename EmitValueThunk>
auto FCodeGenerator::EmitDataMemberDefaulInitOverrideAssignment(FProperty* DataMemberProperty, FProperty* InitOverrideMapProperty, EmitValueThunk EmitValue) -> decltype(::Invoke(EmitValue))
{
	FScriptWriter::LabelId SkipInitializationPoint = FScriptWriter::LabelId::Unspecified;
	FScriptWriter::LabelId DoInitializationPoint = FScriptWriter::LabelId::Unspecified;

	UFunction* MakeRuntimeStringFunction = UVerseDynamicallyTypedValueLibrary::StaticClass()->FindFunctionByName(GET_FUNCTION_NAME_CHECKED(UVerseDynamicallyTypedValueLibrary, MakeRuntimeTypeString));
	UFunction* MapLookupFunction = USolarisWeakMapLibrary::StaticClass()->FindFunctionByName(GET_FUNCTION_NAME_CHECKED(USolarisWeakMapLibrary, Call));

	// the following code is effectively doing this awkward dance because we can only JumpIfNot
	// if (map["propertyName"]?):
	//     do nothing
	// else:
	//     do default initialization

	// 1. Put the current property name in a local string property
	FProperty* InitPropertyNameTemp = CreateLocalTemp(VarNameExprResultStack, Program->_stringAlias->GetType());
	EmitString(TCHAR_TO_ANSI(*DataMemberProperty->GetName()), InitPropertyNameTemp);

	// 2. Look up the name in the ExclusionMap property. Get back a TOptional<int64>
	FProperty* OptionalMapFindResultTemp = CreateLocalTemp(VarNameExprResult, &Program->GetOrCreateOptionType(Program->_logicAlias->GetType()));
	EmitLetLocal(OptionalMapFindResultTemp);
	ScriptWriter << EX_CallMath;
	ScriptWriter << MapLookupFunction;
	EmitLocal(InitOverrideMapProperty);
	EmitLocal(InitPropertyNameTemp);
	ScriptWriter << EX_EndFunctionParms;

	// 3. JumpIfNot TOptionalIsSet
	// Jump to the default initialization assignment if the map doesn't contain something for us. 
	ScriptWriter << EX_JumpIfNot;

	// Target where defer calling section occurs
	DoInitializationPoint = ScriptWriter.EmitJumpTarget();
	EmitIsOptionLocalSet(OptionalMapFindResultTemp);

	// 4. If we didn't jump to initialization (ie. the property was NOT named in the overrides map), then we'll jump just past it
	ScriptWriter << EX_Jump;
	SkipInitializationPoint = ScriptWriter.EmitJumpTarget();

	// 5. Emit the default field initialization via lambda
	ScriptWriter.CommitJump(DoInitializationPoint);
	bool Result = ::Invoke(EmitValue);

	// 6. Jump-target just after the default-init happens for when the property is overridden
	ScriptWriter.CommitJump(SkipInitializationPoint);

	return Result;
}

bool FCodeGenerator::EmitStructDataMemberInitAssignment(FProperty* DataMemberProperty, FProperty* LocalStructProperty, const uLang::CExpressionBase* ValueExpression, FProperty* InitOverrideMapProperty)
{
	return EmitDataMemberDefaulInitOverrideAssignment(DataMemberProperty, InitOverrideMapProperty, [this, DataMemberProperty, LocalStructProperty, ValueExpression] {
		return EmitStructDataMemberAssignment(DataMemberProperty, LocalStructProperty, ValueExpression);
	});
}

bool FCodeGenerator::EmitStructDataMemberAssignment(FProperty* DataMemberProperty, FProperty* LocalStructProperty, const uLang::CExpressionBase* ValueExpression)
{
	// Need to mark insert locations, since order of execution matters for these...
	// otherwise, the CodeGenerator will insert supplementary expressions at the top of the function
	ScriptWriter.MarkInsertLocation();

	EmitLetLocalStructMember(DataMemberProperty, LocalStructProperty);
	return EEmitResult::HasError != EmitExpression_Internal(ValueExpression, (FProperty*)FCodeGenerator::EResultDestination::Stack);
}

void FCodeGenerator::EmitTaskInitFunction(UClass* TaskClass, bool bIsInstanceMethod)
{
	// Find the FProperties for the function's parameters.
	TFieldIterator<FProperty> FunctionParameterIt(TargetFunction.Function);
	FProperty* CallingTaskParameter = *FunctionParameterIt;
	++FunctionParameterIt;
	FProperty* CallerResumeStateParameter = *FunctionParameterIt;
	++FunctionParameterIt;
	FProperty* CallerCancelStateParameter = *FunctionParameterIt;
	++FunctionParameterIt;

	static FName CallingTaskName = Verse::Names::VersePropToUEFName("CallingTask");
	static FName CallerResumeStateName = Verse::Names::VersePropToUEFName("CallerResumeState");
	static FName CallerCancelStateName = Verse::Names::VersePropToUEFName("CallerCancelState");

	ULANG_ASSERT(CallingTaskParameter->GetFName() == CallingTaskName);
	ULANG_ASSERT(CallerResumeStateParameter->GetFName() == CallerResumeStateName);
	ULANG_ASSERT(CallerCancelStateParameter->GetFName() == CallerCancelStateName);

	// Allocate a new task (coroutine context) and store it in a temp variable
	FProperty* TaskProperty = TargetFunction.Function->GetReturnProperty();
	EmitLetLocal(TaskProperty);
	UFunction* TaskMakeFunction = USolarisCoroutineLibrary::StaticClass()->FindFunctionByName(GET_FUNCTION_NAME_CHECKED(USolarisCoroutineLibrary, TaskMake));
	ULANG_ASSERT(TaskMakeFunction);
	ScriptWriter << EX_CallMath;
	ScriptWriter << TaskMakeFunction;
	ScriptWriter << EX_ObjectConst;
	ScriptWriter << TaskClass;
	EmitLocal(CallingTaskParameter);
	EmitLocal(CallerResumeStateParameter);
	EmitLocal(CallerCancelStateParameter);
	ScriptWriter << EX_EndFunctionParms;

	// Copy the arguments into the task instance.
	for (TFieldIterator<FProperty> TaskMemberIt(TaskClass); TaskMemberIt; ++TaskMemberIt)
	{
		FProperty* TaskMemberProperty = *TaskMemberIt;
		if ((TaskMemberProperty->GetPropertyFlags() & (CPF_ReturnParm | CPF_Parm)) == CPF_Parm)
		{
			EmitLetInstanceVar(*TaskMemberIt, TaskProperty);
			if (TaskMemberIt->GetFName() == FSolClassGenerator::ContextSelfName)
			{
				EmitSelf();
			}
			else
			{
				ULANG_ASSERT(FunctionParameterIt);
				EmitLocal(*FunctionParameterIt);
				++FunctionParameterIt;
			}
		}
	}

	// Emit a return.
	EmitIrStmLeaveFrame();
	ScriptWriter << EX_Return;
	ScriptWriter << EX_Nothing;
	WorkingEmitResult = EEmitResult::HasReturn;
}

void FCodeGenerator::EmitReflectedOverride(UFunction* VerseFunction)
{
	const uLang::CFunction& Function = Definition->AsChecked<uLang::CFunction>();
	// This function is the override UFunction, made with the parent's shape (FSolClassGenerator::CreateFunctionWithParentShape).
	UFunction* OverrideFunction = TargetFunction.Function;
	const Verse::BPVerseInterop::FReflectedOverridePlan Plan = Verse::BPVerseInterop::FReflectedOverridePlan::Make(*OverrideFunction->GetSuperFunction(), OverrideFunction);
	if (Function._Signature.GetEffects()[uLang::EEffect::suspends])
	{
		// `spawn{ Body(Argument) }`: the engine's parameters become the task's argument; nothing receives a result
		// (IsSuspendingOverrideOfHostProvidedFunction admits only `void` parents, FReflectedOverridePlan::CanBeSuspendsOverride).
		if (FProperty* Argument = EmitReflectedOverrideArgument(Plan))
		{
			EmitSpawnTrampoline(VerseFunction, Argument);
		}
	}
	else
	{
		EmitReflectedOverrideCall(Plan, VerseFunction);
	}
}

FProperty* FCodeGenerator::EmitReflectedOverrideArgument(const Verse::BPVerseInterop::FReflectedOverridePlan& Plan)
{
	// EmitReflectedInvocationImpl in reverse. The engine filled this function's parameters, which have the parent's
	// layout; the plan's arguments among them become the Verse function's argument: nothing, the one parameter's value,
	// or the tuple of them, as FillParamProperties reads it. Hidden parameters are not passed.
	const uLang::CFunction& Function = Definition->AsChecked<uLang::CFunction>();
	const uLang::CExpressionBase* Locus = Function.GetIrNode();
	UFunction* OverrideFunction = TargetFunction.Function;
	const TArray<const Verse::BPVerseInterop::FReflectedParameter*, TInlineAllocator<8>> Inputs = Plan.GetArguments();

	const uLang::CTypeBase* ParamsType = Function._Signature.GetParamsType();
	FProperty* Argument = CreateLocalTemp(VarNameOverrideArgument, ParamsType, Locus);
	auto EmitInput = [this](const Verse::BPVerseInterop::FReflectedParameter* Input)
	{
		return EmitConvertUEToVerse(Input->Property, Input->Conversion, [this, Input]() { EmitLocal(Input->Property); return EEmitResult::HasNoReturn; });
	};
	if (const uLang::CTupleType* ParamsTuple = Inputs.Num() > 0 ? ParamsType->GetNormalType().AsNullable<uLang::CTupleType>() : nullptr)
	{
		ULANG_ASSERTF(ParamsTuple->GetElements().Num() == Inputs.Num(), "The override of `%s` declares %d parameters for %d UE inputs.", Function.AsNameCString(), ParamsTuple->GetElements().Num(), Inputs.Num());
		const FSolarisScopeBindingDataSimple* TupleBinding = ClassDatabase.FindBindingDataForTuple(OverrideFunction->GetOutermost(), ParamsTuple);
		ULANG_ASSERTF(TupleBinding && TupleBinding->UEObject, "Missing tuple struct for the parameters of the override of `%s`.", Function.AsNameCString());
		FField* ElementField = TupleBinding->UEObject->ChildProperties;
		for (const Verse::BPVerseInterop::FReflectedParameter* Input : Inputs)
		{
			ULANG_ASSERTF(ElementField, "Fewer tuple elements than parameters for the override of `%s`.", Function.AsNameCString());
			EmitLetLocalStructMember(ElementField, Argument);
			if (EmitInput(Input) == EEmitResult::HasError)
			{
				return nullptr;
			}
			ElementField = ElementField->Next;
		}
	}
	else if (Inputs.Num() > 0)
	{
		ULANG_ASSERTF(Inputs.Num() == 1, "The override of `%s` declares one parameter for %d UE inputs.", Function.AsNameCString(), Inputs.Num());
		EmitLetLocal(Argument);
		if (EmitInput(Inputs[0]) == EEmitResult::HasError)
		{
			return nullptr;
		}
	}
	return Argument;
}

void FCodeGenerator::EmitReflectedOverrideCall(const Verse::BPVerseInterop::FReflectedOverridePlan& Plan, UFunction* VerseFunction)
{
	// The parameters become the Verse function's argument (EmitReflectedOverrideArgument), the Verse function runs on the
	// same object, and its result becomes the plan's results, paired as the binding declares them (CreateFunction): the
	// return value comes first, then the outputs in declaration order.
	const uLang::CFunction& Function = Definition->AsChecked<uLang::CFunction>();
	const uLang::CExpressionBase* Locus = Function.GetIrNode();
	UFunction* OverrideFunction = TargetFunction.Function;
	if (Function._Signature.GetEffects()[uLang::EEffect::decides])
	{
		AppendGlitch(Locus, uLang::EDiagnostic::ErrAssembler_Unsupported,
			uLang::CUTF8String("Overriding the reflected function `%s` with a `<decides>` function is not supported yet.", Function.AsNameCString()));
		return;
	}
	const TArray<const Verse::BPVerseInterop::FReflectedParameter*, TInlineAllocator<4>> Results = Plan.GetResults();

	FProperty* Argument = EmitReflectedOverrideArgument(Plan);
	if (!Argument)
	{
		return;
	}

	// The call, on the same object, its result into a local of the Verse return type (void: a dummy, as in EmitInvocationFunctionSure).
	const uLang::CTypeBase* ReturnType = Function._Signature.GetReturnType();
	const bool bVoid = ReturnType->GetNormalType().IsA<uLang::CVoidType>();
	FProperty* Result = CreateLocalTemp(bVoid ? VarNameInvokeSureResultDummy : VarNameOverrideResult, ReturnType, Locus);
	EmitLetLocal(Result);
	ScriptWriter << EX_FinalFunction;
	ScriptWriter << VerseFunction;
	EmitLocal(Argument);
	ScriptWriter << EX_EndFunctionParms;

	// The results: the return value, the one output, or the elements of the tuple in order.
	auto EmitResultInto = [this](const Verse::BPVerseInterop::FReflectedParameter* Destination, TFunctionRef<void()> EmitVerseValue)
	{
		EmitLetLocal(Destination->Property);
		return EmitConvertVerseToUE(Destination->Property, Destination->Conversion, [&EmitVerseValue]() { EmitVerseValue(); return EEmitResult::HasNoReturn; });
	};
	if (Results.Num() == 1)
	{
		if (EmitResultInto(Results[0], [this, Result]() { EmitLocal(Result); }) == EEmitResult::HasError)
		{
			return;
		}
	}
	else if (Results.Num() > 1)
	{
		const uLang::CTupleType& ResultTuple = ReturnType->GetNormalType().AsChecked<uLang::CTupleType>();
		const FSolarisScopeBindingDataSimple* TupleBinding = ClassDatabase.FindBindingDataForTuple(OverrideFunction->GetOutermost(), &ResultTuple);
		ULANG_ASSERTF(TupleBinding && TupleBinding->UEObject, "Missing tuple struct for the results of the override of `%s`.", Function.AsNameCString());
		FField* ElementField = TupleBinding->UEObject->ChildProperties;
		for (const Verse::BPVerseInterop::FReflectedParameter* Destination : Results)
		{
			ULANG_ASSERTF(ElementField, "Fewer tuple elements than results for the override of `%s`.", Function.AsNameCString());
			if (EmitResultInto(Destination, [this, ElementField, Result]() { EmitLocalStructMember(ElementField, Result); }) == EEmitResult::HasError)
			{
				return;
			}
			ElementField = ElementField->Next;
		}
	}

	EmitIrStmLeaveFrame();
	ScriptWriter << EX_Return;
	ScriptWriter << EX_Nothing;
	WorkingEmitResult = EEmitResult::HasReturn;
}

void FCodeGenerator::EmitRpcEntryStub(UFunction* TaskInitFunction)
{
	// The stub has the plain calling convention (FSolClassGenerator::FindOrCreateRpcEntryStub): its one parameter is the
	// Verse argument, handed to the task as is.
	FProperty* ArgumentProperty = nullptr;
	for (TFieldIterator<FProperty> ParamIt(TargetFunction.Function, EFieldIterationFlags::None); ParamIt && ParamIt->HasAnyPropertyFlags(CPF_Parm); ++ParamIt)
	{
		ArgumentProperty = *ParamIt;
	}
	// The property generator decorates the Verse name (`__verse_0x..._Argument`), so match the suffix.
	ULANG_ASSERTF(ArgumentProperty && ArgumentProperty->GetName().EndsWith(TEXT("Argument")), "The RPC entry stub `%s` must have exactly its `Argument` parameter.", TCHAR_TO_UTF8(*TargetFunction.Function->GetName()));
	EmitSpawnTrampoline(TaskInitFunction, ArgumentProperty);
}

void FCodeGenerator::EmitSpawnTrampoline(UFunction* TaskInitFunction, FProperty* ArgumentProperty)
{
	// This is the `bInsideSpawn` shape of EmitInvocationCoroutine with no result wanted, emitted without an invocation
	// expression: the caller (the engine through ProcessEvent for an override, any caller of an RPC's stub) calls this
	// UFunction synchronously, the task runs to its first suspension here and, if it suspended, continues on its own on
	// later frames. No suspend point is registered because this function is not itself a coroutine, and no caller task
	// is handed over because nothing awaits the result.
	const uLang::CFunction& Function = Definition->AsChecked<uLang::CFunction>();
	const uLang::CExpressionBase* Locus = Function.GetIrNode();

	// Create the task by calling the init function on Self with no caller, then the argument.
	FProperty* TaskProperty = GetCoroutineTaskProperty();
	EmitLetLocal(TaskProperty);
	ScriptWriter << EX_FinalFunction;
	ScriptWriter << TaskInitFunction;
	ScriptWriter << EX_NoObject;                               // CallingTask: no caller task, as in `spawn`
	EmitInt64Constant(int64(verse::task::EState::None));       // CallerResumeState: no `task` result wanted
	EmitInt64Constant(0);                                      // CallerCancelState: nothing to run on cancel
	EmitLocal(ArgumentProperty);                               // Argument: the Verse parameters, already in Verse shape
	ScriptWriter << EX_EndFunctionParms;

	// Invoke Update() on the task.
	FProperty* CoroutineResultProperty = GetCoroutineResultProperty(Locus);
	EmitLetLocal(CoroutineResultProperty);
	{
		FContextEmitter Context(*this);
		Context.StartContext([this, TaskProperty]() {
			EmitLocal(TaskProperty);
		});
		static FName UpdateName("Update");
		ScriptWriter << EX_VirtualFunction;
		ScriptWriter << UpdateName;
		ScriptWriter << EX_EndFunctionParms;
	}

	// If it completed without suspending, clean up its subtasks and deallocate it; otherwise leave it running.
	ScriptWriter << EX_JumpIfNot;
	FScriptWriter::LabelId IncompleteJumpPatchLabel = ScriptWriter.EmitJumpTarget();
	ScriptWriter << EX_CallMath;
	ScriptWriter << GetFunctionIntEqual();
	EmitLocal(CoroutineResultProperty);
	EmitInt64Constant((int64)ECoroutineResult::Complete);
	ScriptWriter << EX_EndFunctionParms;

	UFunction* TaskCompleteFunction = USolarisCoroutineLibrary::StaticClass()->FindFunctionByName(GET_FUNCTION_NAME_CHECKED(USolarisCoroutineLibrary, TaskComplete));
	ULANG_ASSERT(TaskCompleteFunction);
	ScriptWriter << EX_CallMath;
	ScriptWriter << TaskCompleteFunction;
	EmitLocal(TaskProperty);
	ScriptWriter << EX_EndFunctionParms;

	ScriptWriter.CommitJump(IncompleteJumpPatchLabel);

	// Drop the local reference so the task can be collected once it is done.
	EmitLetLocal(TaskProperty);
	ScriptWriter << EX_NoObject;

	// Emit a return.
	EmitIrStmLeaveFrame();
	ScriptWriter << EX_Return;
	ScriptWriter << EX_Nothing;
	WorkingEmitResult = EEmitResult::HasReturn;
}

void FCodeGenerator::EmitBlockFunction(const FSolarisScopeBindingData* ClassBindingData, const uLang::CClass* SemanticClass)
{
	// Evaluate each of the class's 'block' clauses in the order they occurred in the class body.
	for (const uLang::CExprCodeBlock* BlockClause : SemanticClass->_IrBlockClauses)
	{
		WorkingEmitResult = EmitExpression_Internal(BlockClause, nullptr);
		if (WorkingEmitResult == EEmitResult::HasError)
		{
			return;
		}
	}

	// Emit a return.
	EmitIrStmLeaveFrame();
	ScriptWriter << EX_Return;
	ScriptWriter << EX_Nothing;
	WorkingEmitResult = EEmitResult::HasReturn;
}

void FCodeGenerator::EmitInitInstanceFunction(const FSolarisScopeBindingData* ClassBindingData, const uLang::CClass* SemanticClass)
{
	// First, delegate to the super class's init instance function.
	if (!SemanticClass->IsStruct()
		&& ClassBindingData->SuperClassBindingData
		&& ClassBindingData->SuperClassBindingData->InitInstanceFunction)
	{
		ScriptWriter << EX_FinalFunction;
		ScriptWriter << ClassBindingData->SuperClassBindingData->InitInstanceFunction;
		ScriptWriter << EX_EndFunctionParms;
	}

	if (UFunction* BlockFunction = ClassBindingData->BlockFunction)
	{
		ScriptWriter << EX_FinalFunction;
		ScriptWriter << BlockFunction;
		ScriptWriter << EX_EndFunctionParms;
	}

	// Emit a return.
	EmitIrStmLeaveFrame();
	ScriptWriter << EX_Return;
	ScriptWriter << EX_Nothing;
	WorkingEmitResult = EEmitResult::HasReturn;
}

void FCodeGenerator::EmitFunctionBody(const uLang::CFunction* Function)
{
	const bool bIsEpicAPI = Function->_EnclosingScope.IsAuthoredByEpic();
	if (bIsEpicAPI && !Function->CanBeCalledFromPredicts())
	{	
		UFunction* DebugReportFunction = USolarisUtilLibrary::StaticClass()->FindFunctionByName(GET_FUNCTION_NAME_CHECKED(USolarisUtilLibrary, DebugReportFunction));
		UFunction* CheckFunctionReportCVarFunction = USolarisUtilLibrary::StaticClass()->FindFunctionByName(GET_FUNCTION_NAME_CHECKED(USolarisUtilLibrary, CheckFunctionReportCVar));
		const FName FunctionName = FName(FULangConversionUtils::ULangStrToFString(Function->GetDecoratedName(static_cast<uint16_t>(uLang::EFunctionStringFlag::Simple))));

		if (ULANG_ENSUREF(DebugReportFunction, "Unable to find DebugReportFunction in SolarisUtilLibrary, skipping function reporting.")
		&&  ULANG_ENSUREF(CheckFunctionReportCVarFunction, "Unable to find CheckFunctionReportCVarFunction in SolarisUtilLibrary, skipping function reporting")
		&&  ULANG_ENSUREF(FunctionName.GetStringLength() > 0, "Function does not have a name, skipping function reporting."))
		{
			ScriptWriter << EX_JumpIfNot;
			FScriptWriter::LabelId CvarNotSetLabel = ScriptWriter.EmitJumpTarget();

			ScriptWriter << EX_CallMath;
			ScriptWriter << CheckFunctionReportCVarFunction;
			ScriptWriter << EX_EndFunctionParms;

			ScriptWriter << EX_CallMath;
			ScriptWriter << DebugReportFunction;
			ScriptWriter << EX_NameConst;
			ScriptWriter << FunctionName;
			ScriptWriter << EX_NameConst;
			ScriptWriter << FName(FULangConversionUtils::ULangStrToFString(Function->GetQualifier()));
			ScriptWriter << EX_EndFunctionParms;

			ScriptWriter.CommitJump(CvarNotSetLabel);
		}
	}

	WorkingEmitResult = EmitImplicitOrExplicitReturn(Function->GetBodyIr());
}

bool FCodeGenerator::TryGetScratchBufferLayout(const uLang::CTypeBase* Type, FScratchBufferLayout& OutLayout) const
{
	using namespace uLang;

	static constexpr int32 MaxScratchAlignment = 16;
	static_assert(sizeof(EVerseFalse) <= MAX_SIMPLE_RETURN_VALUE_SIZE && alignof(EVerseFalse) <= MaxScratchAlignment);
	static_assert(sizeof(EVerseTrue) <= MAX_SIMPLE_RETURN_VALUE_SIZE && alignof(EVerseTrue) <= MaxScratchAlignment);
	static_assert(sizeof(int64) <= MAX_SIMPLE_RETURN_VALUE_SIZE && alignof(int64) <= MaxScratchAlignment);
	static_assert(sizeof(double) <= MAX_SIMPLE_RETURN_VALUE_SIZE && alignof(double) <= MaxScratchAlignment);
	static_assert(sizeof(FVerseRational) <= MAX_SIMPLE_RETURN_VALUE_SIZE && alignof(FVerseRational) <= MaxScratchAlignment);
	static_assert(sizeof(FVerseIntRange) <= MAX_SIMPLE_RETURN_VALUE_SIZE && alignof(FVerseIntRange) <= MaxScratchAlignment);
	static_assert(sizeof(TObjectPtr<UObject>) <= MAX_SIMPLE_RETURN_VALUE_SIZE && alignof(TObjectPtr<UObject>) <= MaxScratchAlignment);

	const CNormalType& NormalType = Type->GetNormalType();

	switch (NormalType.GetKind())
	{
	case ETypeKind::False:
		OutLayout = { static_cast<int32>(sizeof(EVerseFalse)), static_cast<int32>(alignof(EVerseFalse)) };
		return true;
	case ETypeKind::True:
	case ETypeKind::Void:
		OutLayout = { static_cast<int32>(sizeof(EVerseTrue)), static_cast<int32>(alignof(EVerseTrue)) };
		return true;
	case ETypeKind::Logic:
		OutLayout = { static_cast<int32>(sizeof(bool)), static_cast<int32>(alignof(bool)) };
		return true;
	case ETypeKind::Char8:
		OutLayout = { static_cast<int32>(sizeof(UTF8CHAR)), static_cast<int32>(alignof(UTF8CHAR)) };
		return true;
	case ETypeKind::Char32:
		OutLayout = { static_cast<int32>(sizeof(UTF32CHAR)), static_cast<int32>(alignof(UTF32CHAR)) };
		return true;
	case ETypeKind::Int:
		OutLayout = { static_cast<int32>(sizeof(int64)), static_cast<int32>(alignof(int64)) };
		return true;
	case ETypeKind::Float:
		OutLayout = { static_cast<int32>(sizeof(double)), static_cast<int32>(alignof(double)) };
		return true;
	case ETypeKind::Rational:
		OutLayout = { static_cast<int32>(sizeof(FVerseRational)), static_cast<int32>(alignof(FVerseRational)) };
		return true;
	case ETypeKind::Range:
		OutLayout = { static_cast<int32>(sizeof(FVerseIntRange)), static_cast<int32>(alignof(FVerseIntRange)) };
		return true;
	case ETypeKind::Enumeration:
		OutLayout = { static_cast<int32>(sizeof(uint8)), static_cast<int32>(alignof(uint8)) };
		return true;
	case ETypeKind::Type:
	case ETypeKind::Object:
		OutLayout = { static_cast<int32>(sizeof(TObjectPtr<UObject>)), static_cast<int32>(alignof(TObjectPtr<UObject>)) };
		return true;
	case ETypeKind::Option:
	{
		FScratchBufferLayout InnerLayout;
		if (!TryGetScratchBufferLayout(NormalType.AsChecked<COptionType>().GetValueType(), InnerLayout))
		{
			return false;
		}

		// Conservative size matches non-intrusive FOptionalPropertyLayout::CalcSize(); intrusive optionals are smaller.
		const int32 OptionSize = Align(InnerLayout.Size + 1, InnerLayout.Alignment);
		if (OptionSize > MAX_SIMPLE_RETURN_VALUE_SIZE || InnerLayout.Alignment > MaxScratchAlignment)
		{
			return false;
		}
		OutLayout = { OptionSize, InnerLayout.Alignment };
		return true;
	}
	case ETypeKind::Class:
	{
		const CClass& Class = NormalType.AsChecked<CClass>();
		if (!Class.IsStruct())
		{
			OutLayout = { static_cast<int32>(sizeof(TObjectPtr<UObject>)), static_cast<int32>(alignof(TObjectPtr<UObject>)) };
			return true;
		}

		const CClass& GeneralizedClass = *Class._Generalized;
		if (GeneralizedClass.IsNative())
		{
			const FSolarisScopeBindingData* BindingData = ClassDatabase.FindBindingDataForScope(&GeneralizedClass);
			const UScriptStruct* ScriptStruct = BindingData ? Cast<UScriptStruct>(BindingData->UEObject) : nullptr;
			if (!ScriptStruct || ScriptStruct->PropertiesSize <= 0)
			{
				return false;
			}
			const EStructFlags RequiredFlags = static_cast<EStructFlags>(STRUCT_IsPlainOldData | STRUCT_NoDestructor);
			if ((ScriptStruct->StructFlags & RequiredFlags) != RequiredFlags)
			{
				return false;
			}
			const int32 StructSize = ScriptStruct->GetStructureSize();
			const int32 StructAlignment = ScriptStruct->GetMinAlignment();
			if (StructSize <= 0 || StructSize > MAX_SIMPLE_RETURN_VALUE_SIZE || StructAlignment <= 0 || StructAlignment > MaxScratchAlignment)
			{
				return false;
			}
			OutLayout = { StructSize, StructAlignment };
			return true;
		}

		// Newly generated Verse structs are not StaticLinked until after codegen, so compute their layout directly.
		FStructBuilder StructBuilder;
		bool bHasMembers = false;
		for (const CDataDefinition* DataMember : GeneralizedClass.GetDefinitionsOfKind<CDataDefinition>())
		{
			FScratchBufferLayout MemberLayout;
			if (!TryGetScratchBufferLayout(&SemanticTypeUtils::Canonicalize(*DataMember->GetType()), MemberLayout))
			{
				return false;
			}
			StructBuilder.AddMember(MemberLayout.Size, MemberLayout.Alignment);
			bHasMembers = true;
			if (StructBuilder.GetSize() > MAX_SIMPLE_RETURN_VALUE_SIZE || StructBuilder.GetAlignment() > MaxScratchAlignment)
			{
				return false;
			}
		}

		if (!bHasMembers)
		{
			OutLayout = { 1, 1 };
			return true;
		}
		OutLayout = { StructBuilder.GetSize(), StructBuilder.GetAlignment() };
		return true;
	}
	case ETypeKind::Tuple:
	{
		const CTupleType& TupleType = NormalType.AsChecked<CTupleType>();
		if (TupleType.Num() == 0)
		{
			OutLayout = { 1, 1 };
			return true;
		}

		// Newly generated tuple structs are not StaticLinked until after codegen, so compute their layout directly.
		FStructBuilder StructBuilder;
		for (const CTypeBase* ElementType : TupleType.GetElements())
		{
			FScratchBufferLayout ElementLayout;
			if (!TryGetScratchBufferLayout(ElementType, ElementLayout))
			{
				return false;
			}
			StructBuilder.AddMember(ElementLayout.Size, ElementLayout.Alignment);
			if (StructBuilder.GetSize() > MAX_SIMPLE_RETURN_VALUE_SIZE || StructBuilder.GetAlignment() > MaxScratchAlignment)
			{
				return false;
			}
		}

		OutLayout = { StructBuilder.GetSize(), StructBuilder.GetAlignment() };
		return true;
	}
	case ETypeKind::Pointer:
		return TryGetScratchBufferLayout(NormalType.AsChecked<CPointerType>().PositiveValueType(), OutLayout);
	case ETypeKind::Array:
	case ETypeKind::Generator:
	case ETypeKind::Map:
	case ETypeKind::Any:
	case ETypeKind::Comparable:
	case ETypeKind::Persistable:
	case ETypeKind::Variable:
	case ETypeKind::Reference:
	case ETypeKind::Function:
	case ETypeKind::Named:
	case ETypeKind::Union:
		return false;
	case ETypeKind::Unknown:
	case ETypeKind::Path:
	case ETypeKind::Module:
	default:
		ULANG_UNREACHABLE();
	}
}

FCodeGenerator::EDestinationRequirement FCodeGenerator::DestinationRequirementForType(const uLang::CTypeBase* Type) const
{
	if (Type->GetNormalType().GetKind() == uLang::ETypeKind::Reference)
	{
		// Top-level references are never materialized as an FReferencePropertyValue into the statement scratch buffer:
		// discarded EmitIrDataOfDynamic emits only its operand, and fallible reference calls allocate a local.
		return EDestinationRequirement::Uninitialized;
	}

	FScratchBufferLayout Layout;
	return TryGetScratchBufferLayout(&uLang::SemanticTypeUtils::Canonicalize(*Type), Layout)
		? EDestinationRequirement::Uninitialized
		: EDestinationRequirement::InitializedLocal;
}

FCodeGenerator::EEmitResult FCodeGenerator::EmitExpression_Internal(
	const uLang::CExpressionBase* Expr,
	FProperty* ResultDestination)
{
	ULANG_ASSERT(Expr);

	// If no result is desired, we can later insert more statements at this point
	// This is used to compute values and store them in temporary variables ahead of the evaluation of an expression, which can then later be used in expressions
	if (ResultDestination != (FProperty*)EResultDestination::Stack)
	{
		ScriptWriter.MarkInsertLocation(Expr);
	}

	const uLang::EAstNodeType ExprType = Expr->GetNodeType();
	switch (ExprType)
	{
	case uLang::EAstNodeType::Literal_Logic:               return EmitExpressionToStack(&FCodeGenerator::EmitLogic, Expr, ResultDestination);
	case uLang::EAstNodeType::Literal_Number:
	{
		const auto& AstNum = static_cast<const uLang::CExprNumber&>(*Expr);
		if (AstNum.IsFloat())
		{
			return EmitExpressionToStack(&FCodeGenerator::EmitFloat, Expr, ResultDestination);
		}
		else
		{
			return EmitExpressionToStack(&FCodeGenerator::EmitInteger, Expr, ResultDestination);
		}
	}
	case uLang::EAstNodeType::Literal_Char:                  return EmitExpressionToStack(&FCodeGenerator::EmitChar, Expr, ResultDestination);
	case uLang::EAstNodeType::Literal_String:                return EmitExpressionToLocal(&FCodeGenerator::EmitString, Expr, ResultDestination);
	case uLang::EAstNodeType::Literal_Enum:                  return EmitExpressionToStack(&FCodeGenerator::EmitEnumerator, Expr, ResultDestination);
	case uLang::EAstNodeType::Definition_Data:               return EmitDataDefinition(static_cast<const uLang::CExprDataDefinition*>(Expr), ResultDestination);
	case uLang::EAstNodeType::Identifier_Class:              return EmitExpressionToStack(&FCodeGenerator::EmitIdentifierClass, Expr, ResultDestination);
	case uLang::EAstNodeType::Identifier_Data:               return EmitIdentifierData(static_cast<const uLang::CExprIdentifierData*>(Expr), ResultDestination);
	case uLang::EAstNodeType::Identifier_Function:           return EmitExpressionToStack(&FCodeGenerator::EmitIdentifierFunction, Expr, ResultDestination);
	case uLang::EAstNodeType::Identifier_TypeAlias:          return EmitExpressionToStack(&FCodeGenerator::EmitIdentifierTypeAlias, Expr, ResultDestination);
	case uLang::EAstNodeType::Identifier_TypeVariable:       return EmitExpressionToStack(&FCodeGenerator::EmitIdentifierTypeVariable, Expr, ResultDestination);
	case uLang::EAstNodeType::Identifier_Self:               return EmitExpressionToStack(&FCodeGenerator::EmitSelf, Expr, ResultDestination);
	case uLang::EAstNodeType::Invoke_Invocation:
	case uLang::EAstNodeType::Invoke_UnaryArithmetic:
	case uLang::EAstNodeType::Invoke_BinaryArithmetic:
	case uLang::EAstNodeType::Invoke_Comparison:
	case uLang::EAstNodeType::Invoke_QueryValue:             return EmitInvocation(static_cast<const uLang::CExprInvocation*>(Expr), ResultDestination);
	case uLang::EAstNodeType::Assignment:                    return EmitExpressionToLocal(&FCodeGenerator::EmitAssignment, Expr, ResultDestination);
	case uLang::EAstNodeType::Invoke_ShortCircuitAnd:        return EmitExpressionToLocal(&FCodeGenerator::EmitShortCircuitAnd, Expr, ResultDestination);
	case uLang::EAstNodeType::Invoke_ShortCircuitOr:         return EmitExpressionToLocal(&FCodeGenerator::EmitShortCircuitOr, Expr, ResultDestination);
	case uLang::EAstNodeType::Invoke_LogicalNot:             return EmitExpressionToLocal(&FCodeGenerator::EmitLogicalNot, Expr, ResultDestination);
	case uLang::EAstNodeType::Invoke_MakeOption:             return EmitExpressionToLocal(&FCodeGenerator::EmitMakeOption, Expr, ResultDestination);
	case uLang::EAstNodeType::Invoke_MakeArray:              return EmitExpressionToLocal(&FCodeGenerator::EmitMakeArray, Expr, ResultDestination);
	case uLang::EAstNodeType::Invoke_MakeMap:                return EmitExpressionToLocal(&FCodeGenerator::EmitMakeMap, Expr, ResultDestination);
	case uLang::EAstNodeType::Invoke_MakeTuple:              return EmitExpressionToLocal(&FCodeGenerator::EmitMakeTuple, Expr, ResultDestination);
	case uLang::EAstNodeType::Invoke_TupleElement:           return EmitExpressionToStack(&FCodeGenerator::EmitTupleElement, Expr, ResultDestination);
	case uLang::EAstNodeType::Invoke_MakeRange:              return EmitExpressionToLocal(&FCodeGenerator::EmitMakeRange, Expr, ResultDestination);
	case uLang::EAstNodeType::Invoke_Type:                   return EmitInvokeType(static_cast<const uLang::CExprInvokeType*>(Expr), ResultDestination);
	case uLang::EAstNodeType::Invoke_PointerToReference:     return EmitPointerToReference(static_cast<const uLang::CExprPointerToReference*>(Expr), ResultDestination);
	case uLang::EAstNodeType::Invoke_Set:                    return EmitSet(static_cast<const uLang::CExprSet*>(Expr), ResultDestination);
	case uLang::EAstNodeType::Invoke_NewPointer:             return EmitNewPointer(static_cast<const uLang::CExprNewPointer*>(Expr), ResultDestination);
	case uLang::EAstNodeType::Invoke_ReferenceToValue:       return EmitReferenceToValue(static_cast<const uLang::CExprReferenceToValue*>(Expr), ResultDestination);
	case uLang::EAstNodeType::Invoke_ArchetypeInstantiation: return EmitExpressionToLocal(&FCodeGenerator::EmitArchetypeInstantiation, Expr, ResultDestination);
	case uLang::EAstNodeType::Invoke_MakeNamed:              return EmitExpressionToLocal(&FCodeGenerator::EmitMakeNamed, Expr, ResultDestination);
	case uLang::EAstNodeType::Flow_CodeBlock:                return EmitExpressionToLocal(&FCodeGenerator::EmitCodeBlock, Expr, ResultDestination);
	case uLang::EAstNodeType::Flow_Let:                      return EmitLet(*static_cast<const uLang::CExprLet*>(Expr), ResultDestination);
	case uLang::EAstNodeType::Flow_Return:                   return EmitExpressionToLocal(&FCodeGenerator::EmitReturn, Expr, ResultDestination);
	case uLang::EAstNodeType::Flow_If:                       return EmitExpressionToLocal(&FCodeGenerator::EmitIf, Expr, ResultDestination);
	case uLang::EAstNodeType::Flow_Loop:                     return EmitExpressionToLocal(&FCodeGenerator::EmitLoop, Expr, ResultDestination);
	case uLang::EAstNodeType::Flow_Break:                    return EmitExpressionToLocal(&FCodeGenerator::EmitBreak, Expr, ResultDestination);
	case uLang::EAstNodeType::Flow_ProfileBlock:		     return EmitExpressionToLocal(&FCodeGenerator::EmitBeginProfileBlock, Expr, ResultDestination);
	case uLang::EAstNodeType::Concurrent_Sync:               return EmitExpressionToLocal(&FCodeGenerator::EmitSync, Expr, ResultDestination);
	case uLang::EAstNodeType::Concurrent_Rush:               return EmitExpressionToLocal(&FCodeGenerator::EmitRush, Expr, ResultDestination);
	case uLang::EAstNodeType::Concurrent_Race:               return EmitExpressionToLocal(&FCodeGenerator::EmitRace, Expr, ResultDestination);
	case uLang::EAstNodeType::Concurrent_Branch:             return EmitExpressionToLocal(&FCodeGenerator::EmitBranch, Expr, ResultDestination);
	case uLang::EAstNodeType::Concurrent_Spawn:              return EmitExpressionToLocal(&FCodeGenerator::EmitSpawn, Expr, ResultDestination);
	case uLang::EAstNodeType::Flow_Defer:                    return NoteDefer(static_cast<const uLang::CExprDefer*>(Expr));

	case uLang::EAstNodeType::Ir_AllOne:                     return EmitExpressionToLocal(&FCodeGenerator::EmitIrAllOne, Expr, ResultDestination);
	case uLang::EAstNodeType::Ir_For:                        return EmitExpressionToLocal(&FCodeGenerator::EmitIrFor, Expr, ResultDestination);
	case uLang::EAstNodeType::Ir_IteratedBody:               return EmitExpressionToLocal(&FCodeGenerator::EmitIrIteratedBody, Expr, ResultDestination);
	case uLang::EAstNodeType::Ir_ArrayAdd:                   return EmitExpressionToLocal(&FCodeGenerator::EmitIrArrayAdd, Expr, ResultDestination);
	case uLang::EAstNodeType::Ir_MapAdd:                     return EmitExpressionToLocal(&FCodeGenerator::EmitIrMapAdd, Expr, ResultDestination);
	case uLang::EAstNodeType::Ir_ArrayUnsafeCall:            return EmitExpressionToLocal(&FCodeGenerator::EmitIrArrayUnsafeCall, Expr, ResultDestination);
	case uLang::EAstNodeType::Ir_ConvertToDynamic:           return EmitExpressionToLocal(&FCodeGenerator::EmitIrConvertToDynamic, Expr, ResultDestination);
	case uLang::EAstNodeType::Ir_ConvertFromDynamic:         return EmitExpressionToLocal(&FCodeGenerator::EmitIrConvertFromDynamic, Expr, ResultDestination);
	case uLang::EAstNodeType::Ir_DataOfDynamic:              return EmitExpressionToStack(&FCodeGenerator::EmitIrDataOfDynamic, Expr, ResultDestination);

	case uLang::EAstNodeType::Literal_Type:
	case uLang::EAstNodeType::Identifier_Enum:
	case uLang::EAstNodeType::Invoke_TypeTypeFormer:
	case uLang::EAstNodeType::Invoke_ArrayFormer:
	case uLang::EAstNodeType::Invoke_GeneratorFormer:
	case uLang::EAstNodeType::Invoke_MapFormer:
	case uLang::EAstNodeType::Invoke_OptionFormer:
	case uLang::EAstNodeType::Invoke_Subtype:
	case uLang::EAstNodeType::Invoke_TupleType:
	case uLang::EAstNodeType::Invoke_Arrow:					 return EmitExpressionToStack(&FCodeGenerator::EmitNonClassLiteral, Expr, ResultDestination);

	case uLang::EAstNodeType::Definition_Class:              return EmitExpressionToStack(&FCodeGenerator::EmitClassDefinition, Expr, ResultDestination);

	case uLang::EAstNodeType::Definition_Using:
		if (ResultDestination)
		{
			if (ResultDestination != (FProperty*)EResultDestination::Stack)
			{
				EmitLetLocal(ResultDestination);
			}
			ScriptWriter << EX_False;
		}
		return EEmitResult::HasNoReturn;

	case uLang::EAstNodeType::External:
		// `= external{}` is the only proper way to "default-initialize"
		// class var's that have the getter/setter attribute; it doesn't
		// actually affect codegen.
		return EEmitResult::HasNoReturn;

	case uLang::EAstNodeType::MacroCall:
	case uLang::EAstNodeType::Error_:
	case uLang::EAstNodeType::Placeholder_:
	case uLang::EAstNodeType::PathPlusSymbol:
	case uLang::EAstNodeType::Literal_Function:
	case uLang::EAstNodeType::Definition:
	case uLang::EAstNodeType::Identifier_OverloadedFunction:
	case uLang::EAstNodeType::Identifier_Local:
	case uLang::EAstNodeType::Identifier_BuiltInMacro:
	case uLang::EAstNodeType::Definition_Enum:
	case uLang::EAstNodeType::Definition_IterationPair:
	case uLang::EAstNodeType::Definition_Function:
	case uLang::EAstNodeType::Definition_TypeAlias:
	case uLang::EAstNodeType::Definition_Import:
	case uLang::EAstNodeType::Definition_Where:
	case uLang::EAstNodeType::Definition_Var:
	case uLang::EAstNodeType::Flow_Iteration:
	case uLang::EAstNodeType::Literal_Path:
	case uLang::EAstNodeType::Identifier_Unresolved:
	case uLang::EAstNodeType::Identifier_Module:
	case uLang::EAstNodeType::Identifier_ModuleAlias:
	case uLang::EAstNodeType::Concurrent_SyncIterated:
	case uLang::EAstNodeType::Concurrent_RushIterated:
	case uLang::EAstNodeType::Concurrent_RaceIterated:
	case uLang::EAstNodeType::Definition_Module:
	case uLang::EAstNodeType::Definition_ScopedAccessLevel:
	case uLang::EAstNodeType::Context_Project:
	case uLang::EAstNodeType::Context_CompilationUnit:
	case uLang::EAstNodeType::Context_Package:
	case uLang::EAstNodeType::Context_Snippet:
	default:
	{
		// We got here because the backend doesn't understand something generated by an earlier pass.
		// Failure at this point is not optimal, sometimes it crashes UEFN.
		AppendGlitch(Expr, uLang::EDiagnostic::ErrAssembler_Unsupported, uLang::CUTF8String("Encountered expression '%s' which is not yet represented by VM byte code!", Expr->GetErrorDesc().AsCString()));
		return EEmitResult::HasError;
	}
	}
}

FCodeGenerator::EEmitResult FCodeGenerator::EmitLogic(const uLang::CExprLogic* Expr, EResultDestination)
{
	ScriptWriter << (Expr->_Value ? EX_True : EX_False);
	return EEmitResult::HasNoReturn;
}

FCodeGenerator::EEmitResult FCodeGenerator::EmitInteger(const uLang::CExprNumber* Expr, EResultDestination)
{
	EmitInt64Constant(Expr->GetIntValue());
	return EEmitResult::HasNoReturn;
}

FCodeGenerator::EEmitResult FCodeGenerator::EmitFloat(const uLang::CExprNumber* Expr, EResultDestination)
{
	double FloatVal = Expr->GetFloatValue();
	ScriptWriter << EX_DoubleConst;
	ScriptWriter << FloatVal;
	return EEmitResult::HasNoReturn;
}

FCodeGenerator::EEmitResult FCodeGenerator::EmitChar(const uLang::CExprChar* Expr, EResultDestination)
{
	if (Expr->_Type == uLang::CExprChar::EType::UTF8CodeUnit)
	{
		uint8 ByteVal = uint8(Expr->_CodePoint);
		ScriptWriter << EX_ByteConst;
		ScriptWriter << ByteVal;
	}
	else
	{
		EmitInt32Constant(Expr->_CodePoint);
	}
	return EEmitResult::HasNoReturn;
}

FCodeGenerator::EEmitResult FCodeGenerator::EmitString(const uLang::CExprString* Expr, FProperty* ResultDestination)
{
	ULANG_ASSERT(Expr != nullptr);
	return EmitString(Expr->_String, ResultDestination);
}

void FCodeGenerator::EmitStringConst(const uLang::CUTF8String& String)
{
	ScriptWriter << EX_StringConst;
	for (int32 CharIndex = 0, CharCount = String.ByteLen(); CharIndex < CharCount; ++CharIndex)
	{
		ULANG_ASSERTF(String[CharIndex] != 0, "Unexpected non-terminating zero in generated EX_StringConst.");
		ScriptWriter << String[CharIndex];
	}
	ScriptWriter << static_cast<uint8>('\0');
}

FCodeGenerator::EEmitResult FCodeGenerator::EmitString(const uLang::CUTF8String& String, FProperty* ResultDestination)
{
	AssertResultDestinationIsNotStack(ResultDestination);

	if (ResultDestination != (FProperty*)EResultDestination::None)
	{
		UFunction* MakeLiteralFunction = USolarisMathLibrary_String::StaticClass()->FindFunctionByName(GET_FUNCTION_NAME_CHECKED(USolarisMathLibrary_String, MakeLiteral));
		ULANG_ASSERT(MakeLiteralFunction);
		ScriptWriter << EX_CallMath;
		ScriptWriter << MakeLiteralFunction;
		EmitLocal(ResultDestination);

		ScriptWriter << EX_StringConst;
		for (int32 CharIndex = 0, CharCount = String.ByteLen(); CharIndex < CharCount; ++CharIndex)
		{
			ScriptWriter << String[CharIndex];
			if (String[CharIndex] == 0)
			{
				// Encode embedded zeroes in the string as a sequence of multiple EX_StringConst that are joined by zero characters.
				ScriptWriter << EX_StringConst;
			}
		}
		ScriptWriter << static_cast<uint8>('\0');

		ScriptWriter << EX_EndFunctionParms;
	}

	return EEmitResult::HasNoReturn;
}

FCodeGenerator::EEmitResult FCodeGenerator::EmitEnumerator(const uLang::CExprEnumLiteral* Expr, EResultDestination)
{
	const uLang::CEnumerator* Enumerator = Expr->_Enumerator;
	ULANG_ASSERTF(Enumerator->_IntValue >= MIN_uint8 && Enumerator->_IntValue <= MAX_uint8,
		"Enumerator value %d is out of byte range.", Enumerator->_IntValue);
	const uint8 ByteValue = uint8(Enumerator->_IntValue);
	ScriptWriter << EX_ByteConst; // HACK - for now assume enums are always bytes
	ScriptWriter << ByteValue;
	return EEmitResult::HasNoReturn;
}

namespace
{
// Whether a value of `Type` can own heap storage that `MoveSingleProperty` in `VerseStmLibrary.cpp`
// moves into `StmList` (an array, generator, map, string, or dynamic box, a native struct, or a
// struct, tuple, or option containing one).
AUTORTFM_DISABLE bool OwnsMovedStmStorage(const uLang::CTypeBase* Type)
{
	using namespace uLang;
	const CNormalType& NormalType = Type->GetNormalType();
	switch (NormalType.GetKind())
	{
	case ETypeKind::False:
	case ETypeKind::True:
	case ETypeKind::Void:
	case ETypeKind::Logic:
	case ETypeKind::Int:
	case ETypeKind::Rational:
	case ETypeKind::Float:
	case ETypeKind::Char8:
	case ETypeKind::Char32:
	case ETypeKind::Range:
	case ETypeKind::Type:
	case ETypeKind::Enumeration:
	case ETypeKind::Pointer:
	case ETypeKind::Reference:
	case ETypeKind::Function:
	case ETypeKind::Object:
		return false;
	case ETypeKind::Array:
	case ETypeKind::Generator:
	case ETypeKind::Map:
	case ETypeKind::Any:
	case ETypeKind::Comparable:
	case ETypeKind::Persistable:
	case ETypeKind::Variable:
		return true;
	case ETypeKind::Option:
		return OwnsMovedStmStorage(NormalType.AsChecked<COptionType>().GetValueType());
	case ETypeKind::Named:
		return OwnsMovedStmStorage(NormalType.AsChecked<CNamedType>().GetValueType());
	case ETypeKind::Class:
	{
		const CClass& Class = NormalType.AsChecked<CClass>();
		if (!Class.IsStruct())
		{
			return false;
		}
		if (Class.IsNative())
		{
			return true;
		}
		// Walk the generalized struct so parametric fields represented as `FVerseDynamicProperty`
		// are recognized even when instantiated with a concrete non-container type.
		for (const CDataDefinition* DataMember : Class._Generalized->GetDefinitionsOfKind<CDataDefinition>())
		{
			if (OwnsMovedStmStorage(DataMember->GetType()))
			{
				return true;
			}
		}
		return false;
	}
	case ETypeKind::Tuple:
	{
		const CTupleType& TupleType = NormalType.AsChecked<CTupleType>();
		for (const CTypeBase* ElementType : TupleType.GetElements())
		{
			if (OwnsMovedStmStorage(ElementType))
			{
				return true;
			}
		}
		return false;
	}
	case ETypeKind::Unknown:
	case ETypeKind::Path:
	case ETypeKind::Module:
	default:
		ULANG_UNREACHABLE();
	}
}
}

FCodeGenerator::EEmitResult FCodeGenerator::EmitDataDefinition(const uLang::CExprDataDefinition* Expr, FProperty* ResultDestination)
{
	// A local must be within a code block, semantic analysis must enforce this
	if (GetCurrentScopeId() == 0)
	{
		AppendGlitch(Expr, uLang::EDiagnostic::ErrAssembler_Internal, "Cannot create locals outside of code blocks.");
		return EEmitResult::HasError;
	}

	// Create this variable
	FProperty* Property = CreateLocal(Expr->_DataMember.Get(), Expr);

	// When allocating a variable, raise a runtime error if this code is running in module instantiation.
	if (Expr->_DataMember->IsVar())
	{
		FScopedScriptLayer TempLayer(ScriptWriter);
		ScriptWriter << EX_CallMath;
		ScriptWriter << USolarisUtilLibrary::StaticClass()->FindFunctionByName(GET_FUNCTION_NAME_CHECKED(USolarisUtilLibrary, CheckAllocateVar));
		ScriptWriter << EX_NameConst;
		ScriptWriter << Property->GetFName();
		ScriptWriter << EX_EndFunctionParms;
	}

	// Assign value if given
	if (Expr->Value())
	{
		const uLang::CTypeBase* VarValueType = Expr->_DataMember->IsVar()
			? Expr->_DataMember->GetType()->GetNormalType().AsChecked<uLang::CPointerType>().PositiveValueType()
			: nullptr;
		const bool bSaveLoopVarStorage = !bCodegenUsingAutoRTFM
			&& VarValueType
			&& bInsideLoop
			&& OwnsMovedStmStorage(VarValueType);

		if (bSaveLoopVarStorage)
		{
			// Re-entering a loop body reuses one local slot, so move the previous iteration's buffers
			// into StmList via Set before overwriting the slot.
			FScopedScriptLayer StatementLayer;
			if (ResultDestination == (FProperty*)EResultDestination::Stack)
			{
				EmitLocal(Property);
				StatementLayer = FScopedScriptLayer(ScriptWriter);
			}

			FProperty* SourceProperty = CreateLocalTemp(VarNameRightHandSide, VarValueType, Expr->Value());
			EEmitResult Result = EmitExpression_Internal(Expr->Value(), SourceProperty);
			if (Result == EEmitResult::HasError)
			{
				return EEmitResult::HasError;
			}
			if (ResultDestination > (FProperty*)EResultDestination::Stack)
			{
				EmitLetLocal(ResultDestination);
				EmitLocal(SourceProperty);
			}
			EmitSetCall(Property, SourceProperty);
			return Result;
		}

		if (ResultDestination == (FProperty*)EResultDestination::Stack)
		{
			EmitLocal(Property);

			FScopedScriptLayer StatementLayer(ScriptWriter);
			return EmitExpression_Internal(Expr->Value(), Property);
		}
		else
		{
			EEmitResult Result = EmitExpression_Internal(Expr->Value(), Property);
			if (Result == EEmitResult::HasError)
			{
				return EEmitResult::HasError;
			}
			if (ResultDestination)
			{
				EmitLetLocal(ResultDestination);
				EmitLocal(Property);
			}
		}
	}

	return EEmitResult::HasNoReturn;
}

FCodeGenerator::EEmitResult FCodeGenerator::EmitIdentifierClass(const uLang::CExprIdentifierClass* Expr, EResultDestination ResultDestination)
{
	const uLang::CClass* Class = Expr->GetClass(*Program);
	switch (ResultDestination)
	{
	case EResultDestination::None:
		break;
	case EResultDestination::Stack:
		//@todo: Assumption that any identifier that comes in is an object
		EmitClassLiteral(*Class, Expr);
		break;
	default:
		ULANG_UNREACHABLE();
	}
	return EEmitResult::HasNoReturn;
}

FProperty* FCodeGenerator::MaybeFindPropertyForDataDef(const uLang::CDataDefinition& DataDefinition) const
{
	if (DataDefinition._EnclosingScope.IsControlScope()
		|| DataDefinition.HasAttributeClass(Program->_intrinsicClass, *Program))
	{
		return nullptr;
	}
	return ClassDatabase.FindPropertyForDataDef(DataDefinition);
}

bool FCodeGenerator::IsReflectedDataMember(const FSolClassGenerator& InClassDatabase, const uLang::CDataDefinition& DataDefinition)
{
	// Data members of reflected UE types are plain FProperties owned by the UE class: no Verse accessor can ever
	// exist for them, so they are always read and written in place.
	const uLang::CDefinition& BaseDefinition = DataDefinition.GetBaseOverriddenDefinition();
	return FSolClassGenerator::IsReflectedBinding(InClassDatabase.FindBindingDataForScope(&BaseDefinition._EnclosingScope));
}

FProperty* FCodeGenerator::FindPropertyForDataDef(const uLang::CDataDefinition& DataDefinition, const uLang::CExpressionBase* Locus)
{
	FProperty* Property = MaybeFindPropertyForDataDef(DataDefinition);
	if (!Property)
	{
		AppendGlitch(
			Locus,
			uLang::EDiagnostic::ErrAssembler_Internal,
			uLang::CUTF8String("Data member `%s.%s` not found in reflected type.", DataDefinition.GetScopePath().AsCString(), DataDefinition.AsNameCString()));
		return nullptr;
	}
	return Property;
}

void FCodeGenerator::EmitModuleData(const uLang::CDataDefinition& DataDefinition, FProperty* Property)
{
	FContextEmitter Context(*this);
	Context.StartContext(Property->GetOwnerClass());
	ScriptWriter << EX_InstanceVariable;
	ScriptWriter << Property;

	if (LinkTimeEvaluationBindingData != nullptr)
	{
		// If this class/module variable will be evaluated at link time, ensure that the
		// class/module assembly task that initializes the variable runs before the access.
		const FSolarisScopeBindingData* BindingData = ClassDatabase.FindBindingDataForScope(&DataDefinition._EnclosingScope);
		ULANG_ASSERTF(BindingData, "Missing binding data for class or module variable scope");
		EnsureAssembleBeforeLinkTimeEvaluation(BindingData);
	}
}

FCodeGenerator::EEmitResult FCodeGenerator::EmitIdentifierData(const uLang::CExprIdentifierData* Expr, FProperty* ResultDestination)
{
	// Is this a control-scope data-definition?
	if (Expr->_DataDefinition._EnclosingScope.IsControlScope())
	{
		if (!ResultDestination)
		{
			return EEmitResult::HasNoReturn;
		}
		if (ResultDestination != (FProperty*)EResultDestination::Stack)
		{
			EmitLetLocal(ResultDestination);
		}
		// Look up the variable
		return EmitLocalData(Expr->_DataDefinition, Expr);
	}

	if (Expr->_DataDefinition.HasAttributeClass(Program->_intrinsicClass, *Program))
	{
		// all our intrinsics are currently floats.
		const uLang::CFloatType& FloatType = Expr->_DataDefinition.GetType()->GetNormalType().AsChecked<uLang::CFloatType>();
		// The intrinsic should be a single value.
		ULANG_ASSERT(FloatType.MinRanking() == FloatType.MaxRanking());
		if (!ResultDestination)
		{
			return EEmitResult::HasNoReturn;
		}
		if (ResultDestination != (FProperty*)EResultDestination::Stack)
		{
			EmitLetLocal(ResultDestination);
		}
		ScriptWriter << EX_DoubleConst;
		// It doesn't matter if we use the min or the max here but we just happen to use the min.
		ScriptWriter << FloatType.GetMin();
		return EEmitResult::HasNoReturn;
	}

	// A reflected value asset lives in a reflection package, which is BPVerse whatever the build's default; the package's
	// dialect (CAstPackage::_Dialect) is the test, as everywhere the dialect is read.
	const uLang::CAstPackage* DefinitionPackage = Expr->_DataDefinition._EnclosingScope.GetPackage();
	if (DefinitionPackage && DefinitionPackage->_Dialect == uLang::EVerseDialect::BPVerse)
	{
		// A value asset named in a content directory (`Cube` under `using { /Engine/BasicShapes }`) is the asset itself, a
		// constant reference the saved bytecode imports. Its type `?t` is one object pointer, so the reference is the option.
		if (UObject* Asset = Verse::ScriptReflection::FindReflectedObject(Expr->_DataDefinition))
		{
			if (!ResultDestination)
			{
				return EEmitResult::HasNoReturn;
			}
			if (ResultDestination != (FProperty*)EResultDestination::Stack)
			{
				EmitLetLocal(ResultDestination);
			}
			ScriptWriter << EX_ObjectConst;
			ScriptWriter << Asset;
			return EEmitResult::HasNoReturn;
		}
	}

	if (Expr->_DataDefinition._EnclosingScope.GetLogicalScope().GetKind() == uLang::CScope::EKind::Module)
	{
		if (!ResultDestination)
		{
			return EEmitResult::HasNoReturn;
		}
		FProperty* Property = FindPropertyForDataDef(Expr->_DataDefinition, Expr);
		if (!Property)
		{
			return EEmitResult::HasError;
		}

		if (ResultDestination != (FProperty*)EResultDestination::Stack)
		{
			EmitLetLocal(ResultDestination);
		}
		EmitModuleData(Expr->_DataDefinition, Property);
		return EEmitResult::HasNoReturn;
	}

	// nb: Property can be null for proxy vars, otherwise not null
	FProperty* Property = MaybeFindPropertyForDataDef(Expr->_DataDefinition);
	if (IsClassField(Expr->_DataDefinition))
	{
		// Blueprint reads a BlueprintGetter property through the getter (UK2Node_VariableGet::ExpandNode).
		if (Property && Property->GetOwner<UClass>() && IsReflectedDataMember(ClassDatabase, Expr->_DataDefinition))
		{
			const Verse::BPVerseInterop::FReflectedPropertyPlan PropertyPlan = Verse::BPVerseInterop::FReflectedPropertyPlan::Make(*Property);
			if (PropertyPlan.Getter)
			{
				return EmitReflectedGetterRead(Expr, PropertyPlan, ResultDestination);
			}
		}
		if (!ResultDestination)
		{
			if (const uLang::TSPtr<uLang::CExpressionBase>& Context = Expr->Context())
			{
				return EmitExpression_Internal(Context.Get(), nullptr);
			}
			return EEmitResult::HasNoReturn;
		}
		if (ResultDestination != (FProperty*)EResultDestination::Stack)
		{
			EmitLetLocal(ResultDestination);
		}

		// (maybe a) proxy var:
		if (FClassVarAccessExpressions::FAccess* ClassVarProxyInfo = ClassVarAccessExpressions.MakeProxy.Find(Expr))
		{
			// When this node is also the call node, the proxy would be created, invoked, and destroyed within this one
			// expression. Outside a failure context no success check follows either, so the whole read is one call.
			FClassVarAccessExpressions::FAccess* CallInfo = ClassVarAccessExpressions.CallProxy.Find(Expr);
			if (CallInfo && !CallInfo->bIsWrite && !ClassVarProxyInfo->bIsWrite && !ScriptWriter.IsInFailureContext())
			{
				return EmitClassVarRead(Expr, Property, ResultDestination);
			}

			// Property could be null here, if the data definition is statically known to have associated accessors
			return EmitClassVarDynamicAccess(Expr, ResultDestination, [this, Expr, Property, ResultDestination, ClassVarProxyInfo]() {
				return EmitClassVarProxyCreate(Expr, Property, ResultDestination, ClassVarProxyInfo->bIsWrite);
			});
		}
		else
		{
			// non-proxy vars must have a valid Property
			ULANG_ASSERT(Property);
		}

		if (IsConvertedReflectedField(Property))
		{
			// Validate only checks non-nullable object references; a converted field is never one.
			return EmitConvertUEToVerse(Property, [this, Expr, Property]()
			{
				if (!Expr->Context())
				{
					EmitInstanceVar(Property, TargetSelfProperty, /*bIsLValue*/ true);
					return EEmitResult::HasNoReturn;
				}
				FContextEmitter Context(*this);
				const EEmitResult Result = Context.StartContext(Expr->Context(), *Program);
				if (Result == EEmitResult::HasError)
				{
					return EEmitResult::HasError;
				}
				ScriptWriter << EX_InstanceVariable;
				ScriptWriter << Property;
				return Result;
			});
		}

		// Object: Emit reference to the class instance data member
		if (Expr->Context())
		{
			EEmitResult Result;
			const bool bValidate = EmitValidateBegin(Property, false);
			{
				FContextEmitter Context(*this);
				Result = Context.StartContext(Expr->Context(), *Program);
				if (Result == EEmitResult::HasError)
				{
					return EEmitResult::HasError;
				}
				ScriptWriter << EX_InstanceVariable;
				ScriptWriter << Property;
			}
			EmitValidateEnd(bValidate);

			return Result;
		}
		else
		{
			// TargetSelfProperty is set for coroutines, null for immediate methods
			EmitInstanceVar(Property, TargetSelfProperty);
			return EEmitResult::HasNoReturn;
		}
	}
	else
	{
		// Struct: Emit reference to the struct instance data member
		if (!ResultDestination)
		{
			if (const uLang::TSPtr<uLang::CExpressionBase>& Context = Expr->Context())
			{
				return EmitExpression_Internal(Context.Get(), nullptr);
			}
			return EEmitResult::HasNoReturn;
		}
		if (ResultDestination != (FProperty*)EResultDestination::Stack)
		{
			EmitLetLocal(ResultDestination);
		}

		const bool bIsConvertedField = IsConvertedReflectedField(Property);
		if (bIsConvertedField && ClassVarAccessExpressions.StructMember.Contains(Expr))
		{
			AppendGlitch(Expr, uLang::EDiagnostic::ErrAssembler_Unsupported,
				uLang::CUTF8String("The field `%s` of a reflected struct cannot be accessed through a class `var` yet; copy the struct into a local first.", Expr->_DataDefinition.AsNameCString()));
			return EEmitResult::HasError;
		}

		if (ClassVarAccessExpressions.StructMember.Contains(Expr))
		{
			return EmitClassVarDynamicAccess(Expr, ResultDestination, [this, Expr, Property]() -> EEmitResult {
				UFunction* const Func = USolarisUtilLibrary::StaticClass()->FindFunctionByName(
					GET_FUNCTION_NAME_CHECKED(USolarisUtilLibrary, AccessStructMemberViaClassVarProxy)
				);
				ULANG_ASSERT(Func);
				ScriptWriter << EX_CallMath;
				ScriptWriter << Func;

				if (auto Err = Checked(EmitExpression_Internal(Expr->Context(), (FProperty*)EResultDestination::Stack)))
				{
					return Err;
				}

				ScriptWriter << EX_NameConst;
				ScriptWriter << FName{Expr->_DataDefinition.GetName().AsCString()};
				ScriptWriter << EX_PropertyConst;
				ScriptWriter << Property;
				ScriptWriter << EX_EndFunctionParms;

				return EEmitResult::HasNoReturn;
			});
		}

		auto EmitMemberAccess = [this, Expr, Property]()
		{
			ScriptWriter << EX_StructMemberContext;
			ScriptWriter << Property;
			if (const uLang::TSPtr<uLang::CExpressionBase>& Context = Expr->Context())
			{
				return EmitExpression_Internal(Context, (FProperty*)EResultDestination::Stack);
			}
			// This should only be hit in struct init functions, which have a _Self parameter
			// that should be referenced by TargetSelfProperty.
			ULANG_ASSERT(TargetSelfProperty);
			EmitLocal(TargetSelfProperty);
			return EEmitResult::HasNoReturn;
		};
		return bIsConvertedField ? EmitConvertUEToVerse(Property, EmitMemberAccess) : EmitMemberAccess();
	}
}

FCodeGenerator::EEmitResult FCodeGenerator::EmitClassVarDynamicAccess(
	const uLang::CExprIdentifierData* Expr,
	FProperty* ResultDestination,
	TFunction<EEmitResult()> Emit)
{
	const bool bIsStack = ResultDestination == (FProperty*)EResultDestination::Stack;

	FClassVarAccessExpressions::FAccess* CallInfo = ClassVarAccessExpressions.CallProxy.Find(Expr);
	const bool bEmitProxyCall = CallInfo && !CallInfo->bIsWrite;

	FScopedScriptLayer TempLayer;
	if (bEmitProxyCall)
	{
		if (bIsStack)
		{
			const uLang::CTypeBase* Type = Expr->GetResultType(*Program);
			ResultDestination = CreateLocalTemp(VarNameExprResultStack, Type, Expr);
			EmitLocal(ResultDestination);
			TempLayer = FScopedScriptLayer(ScriptWriter);
			EmitLetLocal(ResultDestination);
		}

		EmitClassVarProxyCallBegin(EClassVarProxyCall::Getter);
	}

	if (auto Err = Checked(Emit()))
	{
		return Err;
	}

	if (bEmitProxyCall)
	{
		EmitClassVarProxyCallEnd();
		EmitClassVarProxyConditionalFail(Expr, ResultDestination);
		EmitClassVarProxyDestroy(EClassVarProxyDestroy::IgnoreResult, [this, ResultDestination]{
			EmitLocal(ResultDestination);
		});
	}

	return EEmitResult::HasNoReturn;
}

FCodeGenerator::EEmitResult FCodeGenerator::EmitTupleElement(const uLang::CExprTupleElement* Expr, EResultDestination)
{
	const uLang::CNormalType& TupleNormalType = Expr->_TupleExpr->GetResultType(*Program)->GetNormalType();
	const uLang::CTupleType& TupleType = TupleNormalType.AsChecked<uLang::CTupleType>();
	const FSolarisScopeBindingDataSimple* BindingData = ClassDatabase.FindBindingDataForTuple(TargetFunction.Function->GetOutermost(), &TupleType);
	ULANG_ASSERTF(BindingData, "Missing expected tuple data!");
	ULANG_ASSERTF(BindingData->UEObject, "Corresponding tuple UStruct should have been mapped during reflection!");

	// Get desired tuple element by index: Elem0, Elem1, ... ElemN
	//
	// Note, the `ChildProperties` must be used, rather than `PropertyLink`. The
	// tuple cannot be linked yet as it may contain `import_as` or `native`
	// `struct`s.
	FField* ElemField = BindingData->UEObject->ChildProperties;
	uLang::Integer ElemIdx = 0;
	
	while (ElemIdx < Expr->_ElemIdx)
	{
		ElemField = ElemField->Next;
		ElemIdx++;
	}

	// Emit tuple struct element
	ScriptWriter << EX_StructMemberContext;
	ScriptWriter << ElemField;

	if (EmitExpression_Internal(Expr->_TupleExpr, (FProperty*)EResultDestination::Stack) == EEmitResult::HasError)
	{
		return EEmitResult::HasError;
	}

	return EEmitResult::HasNoReturn;
}

void FCodeGenerator::AddLinkDependencyOnFunction(const uLang::CDefinition* Function, UObject* Object)
{
	ClassDatabase.AddLinkDependencyOnFunction(Function, Object);
}

void FCodeGenerator::SetupFunctionCallLinkDependency(const uLang::CFunction& Callee, const uLang::CExpressionBase* Locus)
{
	// Interface-field-initializer defuns track link dependencies so that everything their body
	// needs is linked before the InitCDO that calls them runs.
	if (Callee.GetTrackLinkDependecies())
	{
		if (LinkTimeEvaluationBindingData && LinkTimeEvaluationBindingData->UEObject)
		{
			AddLinkDependencyOnFunction(&Callee, LinkTimeEvaluationBindingData->UEObject);
		}
		else
		{
			AppendGlitch(Locus,
				uLang::EDiagnostic::ErrToolchain_Internal,
				uLang::CUTF8String("Calling default function %s without link time evaluation binding data.", Callee.AsNameCString()));
		}
	}
}

FCodeGenerator::EEmitResult FCodeGenerator::EmitIdentifierFunction(const uLang::CExprIdentifierFunction* Expr, EResultDestination ResultDestination)
{
	ULANG_ASSERTF(!Expr->_bSuperQualified, "No identifiers with (super:) accepted here");

	if (const FSolarisFunctionBindingData* Binding = ClassDatabase.FindBindingDataForFunction(&Expr->_Function, &Expr->_Function._EnclosingScope);
		Binding && Binding->bIsReflected)
	{
		AppendGlitch(
			Expr,
			uLang::EDiagnostic::ErrAssembler_Unsupported,
			uLang::CUTF8String("The reflected function `%s` cannot be used as a value yet; call it directly.", Expr->_Function.AsNameCString()));
		return EEmitResult::HasError;
	}

	bool bEmittingToStack = (ResultDestination == EResultDestination::Stack);
	bool bIsContextTrivial = (Expr->Context() == nullptr) || (Expr->Context()->GetNodeType() == uLang::EAstNodeType::Identifier_Self);

	FProperty* Temp = nullptr;
	if (bEmittingToStack && !bIsContextTrivial)
	{
		// this is an optimization to cut down on the number of temporaries we create to
		// hold functions since doing so create a dummy function on $SolarisSignatureFunctionOuter
		//
		// there is still occasionally a need to emit this to a temporary where the Context
		// contains side-effects. cutting down on this further is an exercise for the future,
		// or may be eliminated with the new verse VM
		Temp = CreateLocalTemp(VarNameCallee, Expr->GetResultType(*Program), Expr);
		ScriptWriter.PushLayer();

		EmitLetLocal(Temp);
	}

	const FSolarisFunctionBindingData* BindingData = ClassDatabase.FindBindingDataForFunction(&Expr->_Function, &Expr->_Function._EnclosingScope);
	// A `<suspends>` RPC is called through its entry stub (plain calling convention; the analyzer typed the call synchronous).
	UFunction* CallTarget = BindingData->GetCallTargetChecked();

	UFunction* InstanceFunction = USolarisUtilLibrary::StaticClass()->FindFunctionByName(GET_FUNCTION_NAME_CHECKED(USolarisUtilLibrary, InstanceFunction));
	ULANG_ASSERT(InstanceFunction);
	ScriptWriter << EX_CallMath;
	ScriptWriter << InstanceFunction;

	FContextEmitter ContextEmitter(*this);
	EEmitResult Result = EmitFunctionContext(ContextEmitter, Expr->Context().Get(), &Expr->_Function, CallTarget);
	ScriptWriter << EX_Self;
	ContextEmitter.CloseContext();

	SetupFunctionCallLinkDependency(Expr->_Function, Expr);

	ScriptWriter << EX_NameConst;
	ScriptWriter << CallTarget->GetFName();
	ScriptWriter << EX_EndFunctionParms;

	if (bEmittingToStack && !bIsContextTrivial)
	{
		ScriptWriter.PopLayer();
		EmitLocal(Temp);
	}

	return Result;
}

FCodeGenerator::EEmitResult FCodeGenerator::EmitIdentifierTypeAlias(const uLang::CExprIdentifierTypeAlias* Expr, EResultDestination ResultDestination)
{
	EmitTypeLiteral(*Expr->_TypeAlias.GetType(), ResultDestination, Expr);
	return EEmitResult::HasNoReturn;
}

FCodeGenerator::EEmitResult FCodeGenerator::EmitIdentifierTypeVariable(const uLang::CExprIdentifierTypeVariable* Expr, EResultDestination ResultDestination)
{
	switch (ResultDestination)
	{
	case EResultDestination::None:
		return EEmitResult::HasNoReturn;
	case EResultDestination::Stack:
		if (const uLang::CDataDefinition* ExplicitParam = Expr->_TypeVariable._ExplicitParam)
		{
			EmitLocalOrNull(*ExplicitParam, Expr);
		}
		else
		{
			AppendGlitch(
				Expr,
				uLang::EDiagnostic::ErrAssembler_Unsupported,
				"Type variables introduced by `where` cannot yet be used as values.");
			EmitNonClassLiteral();
		}
		return EEmitResult::HasNoReturn;
	default:
		ULANG_UNREACHABLE();
	}
}

FCodeGenerator::EEmitResult FCodeGenerator::EmitSelf(const uLang::CExprSelf*, EResultDestination)
{
	if (TargetSelfProperty)
	{
		// EmitLocal will handle emitting this as either an instance variable or local variable as appropriate.
		EmitLocal(TargetSelfProperty);
	}
	else
	{
		// Function: Self is simply the current VM context
		ScriptWriter << EX_Self;
	}
	return EEmitResult::HasNoReturn;
}

void FCodeGenerator::EmitWorldContext()
{
	// For a hidden WorldContext pin Blueprint passes its own self. Verse passes the active content scope's world context,
	// the object its tasks and diagnostics already resolve the world from, so a module function has one too.
	UFunction* GetWorldContextFunction = USolarisUtilLibrary::StaticClass()->FindFunctionByName(GET_FUNCTION_NAME_CHECKED(USolarisUtilLibrary, GetWorldContext));
	ULANG_ASSERT(GetWorldContextFunction);
	ScriptWriter << EX_CallMath;
	ScriptWriter << GetWorldContextFunction;
	ScriptWriter << EX_EndFunctionParms;
}

FCodeGenerator::EEmitResult FCodeGenerator::EmitInvocation(
	const uLang::CExprInvocation* Expr,
	FProperty* ResultDestination)
{
	if (Expr->GetResolvedCalleeType()->GetEffects()[uLang::EEffect::suspends])
	{
		return EmitExpressionToLocal(&FCodeGenerator::EmitInvocationCoroutine, Expr, ResultDestination);
	}

	if (Expr->GetResolvedCalleeType()->GetEffects()[uLang::EEffect::decides])
	{
		bool bHandledAsBranch = false;
		const EEmitResult BranchResult = TryEmitFallibleAsBranch(Expr, ResultDestination, bHandledAsBranch);
		if (bHandledAsBranch)
		{
			return BranchResult;
		}
	}

	const uLang::CTypeBase* ResultType = Expr->GetResultType(*Program);

	if (!IsConstructorInvocation(*Expr) &&
	    (ResultDestination <= (FProperty*)EResultDestination::Stack) &&
		(DestinationRequirementForType(ResultType) == EDestinationRequirement::InitializedLocal))
	{
		// we're emitting to stack or ignoring the result, but the result type 
		// requires being assigned to a local, so set up a temp result local here
		FProperty* TempLocal = CreateLocalTemp((ResultDestination == (FProperty*)EResultDestination::Stack) ? VarNameExprResultStack : VarNameInvokeResultDummy, ResultType, Expr);
		EEmitResult Result;
		{
			FScopedScriptLayer TempLayer(ScriptWriter);
			Result = EmitInvocationFunction(Expr, TempLocal);
		}

		if (ResultDestination == (FProperty*)EResultDestination::Stack)
		{
			EmitLocal(TempLocal);
		}
		return Result;
	}

	return EmitInvocationFunction(Expr, ResultDestination);
}

namespace {
	/*
	 * Return the callee as a function if it is either a (super:) call, or is explicitly scoped to Self
	 * (like a synthesized interface-data-field-initializer call), otherwise nullptr
	 */
	AUTORTFM_DISABLE const uLang::CFunction* GetExplicitSelfFunction(const uLang::TSPtr<uLang::CExpressionBase>& Callee)
	{
		if (Callee->GetNodeType() == uLang::EAstNodeType::Identifier_Function)
		{
			const uLang::CExprIdentifierFunction* CalleeFunctionAst = Callee.As<uLang::CExprIdentifierFunction>();
			return (CalleeFunctionAst->_bSuperQualified || CalleeFunctionAst->_bSyntheticSelfScope) ? &CalleeFunctionAst->_Function : nullptr;
		}
		return nullptr;
	}
}

/*
 * Emits the function part of an invocation.
 */
FCodeGenerator::EEmitResult FCodeGenerator::EmitFunctionPartOfInvocation(const uLang::CExprInvocation* Expr, bool bAsync)
{
	if (const uLang::CFunction* ExplicitSelfFunction = GetExplicitSelfFunction(Expr->GetCallee()))
	{
		// If the function is at module scope (e.g. an interface-field-initializer defun), ensure the module
		//    is assembled before it is evaluated by InitCDO
		uLang::CScope* Scope = ExplicitSelfFunction->GetParentScope();
		if (Scope->GetLogicalScope().GetKind() == uLang::CScope::EKind::Module)
		{
			const FSolarisScopeBindingData* ModuleBindingData = ClassDatabase.FindBindingDataForScope(Scope);
			ULANG_ASSERTF(ModuleBindingData, "Attempted to emit function call without associated binding data.");
			EnsureAssembleBeforeLinkTimeEvaluation(ModuleBindingData);
		}

		SetupFunctionCallLinkDependency(*ExplicitSelfFunction, Expr);

		ScriptWriter << EX_CallMath;

		// Call the specific function on Self, bypassing dynamic dispatch.
		UFunction* const CallFinalFunctionWithContextFunction = USolarisUtilLibrary::StaticClass()->FindFunctionByName(GET_FUNCTION_NAME_CHECKED(USolarisUtilLibrary, CallFinalFunctionWithContext));
		ULANG_ASSERT(CallFinalFunctionWithContextFunction);
		ScriptWriter << CallFinalFunctionWithContextFunction;

		EmitSelf();

		ScriptWriter << EX_ObjectConst;
		const FSolarisFunctionBindingData* CalledFunctionBindingData = ClassDatabase.FindBindingDataForFunction(ExplicitSelfFunction, &ExplicitSelfFunction->_EnclosingScope);
		ULANG_ASSERT(CalledFunctionBindingData);
		ScriptWriter << CalledFunctionBindingData->GetCallTargetChecked();

		return EEmitResult::HasNoReturn; // Important part is /= HasError
	}
	else if (!bAsync && Expr->GetCallee()->GetNodeType() == uLang::EAstNodeType::Identifier_Function)
	{
		const uLang::CExprIdentifierFunction& Identifier = static_cast<const uLang::CExprIdentifierFunction&>(*Expr->GetCallee());
		const FSolarisFunctionBindingData* BindingData = ClassDatabase.FindBindingDataForFunction(&Identifier._Function, &Identifier._Function._EnclosingScope);
		ULANG_ASSERT(BindingData);
		UFunction* CallTarget = BindingData->GetCallTargetChecked();
		UFunction* CallFunctionByName = USolarisUtilLibrary::StaticClass()->FindFunctionByName(GET_FUNCTION_NAME_CHECKED(USolarisUtilLibrary, CallFunctionByName));
		ULANG_ASSERT(CallFunctionByName);

		auto&& EmitReceiver = [this, &Identifier, CallTarget]()
		{
			FContextEmitter ContextEmitter(*this);
			EEmitResult Result = EmitFunctionContext(ContextEmitter, Identifier.Context().Get(), &Identifier._Function, CallTarget);
			ScriptWriter << EX_Self;
			ContextEmitter.CloseContext();
			return Result;
		};

		FObjectProperty* ReceiverLocal = nullptr;
		EEmitResult Result = EEmitResult::HasNoReturn;
		if (Identifier.Context() && Identifier.Context()->GetNodeType() != uLang::EAstNodeType::Identifier_Self)
		{
			// Arguments can change the receiver.
			ReceiverLocal = new FObjectProperty(TargetContext.Struct, GenerateNumberedVarName(VarNameExprResultStack));
			ReceiverLocal->SetPropertyClass(UObject::StaticClass());
			AppendLocalProperty(ReceiverLocal);
			FScopedScriptLayer ReceiverLayer(ScriptWriter);
			EmitLetLocal(ReceiverLocal);
			Result = EmitReceiver();
		}

		ScriptWriter << EX_CallMath;
		ScriptWriter << CallFunctionByName;
		if (ReceiverLocal)
		{
			EmitLocal(ReceiverLocal);
		}
		else
		{
			Result = EmitReceiver();
		}
		SetupFunctionCallLinkDependency(Identifier._Function, Expr);
		ScriptWriter << EX_NameConst;
		ScriptWriter << CallTarget->GetFName();
		return Result;
	}
	else
	{
		UFunction* const CallFunctionFunction = USolarisUtilLibrary::StaticClass()->FindFunctionByName(GET_FUNCTION_NAME_CHECKED(USolarisUtilLibrary, CallFunction));
		ScriptWriter << EX_CallMath;
		ScriptWriter << CallFunctionFunction;

		uLang::CExpressionBase* Callee = Expr->GetCallee();
		EEmitResult Result = EmitExpression_Internal(Callee, (FProperty*)EResultDestination::Stack);
		return Result;
	}
}

namespace
{
	/** The Verse arguments of a call, one per input parameter, in parameter order. */
	AUTORTFM_DISABLE void FlattenArguments(const uLang::CExpressionBase* Argument, TArray<const uLang::CExpressionBase*, TInlineAllocator<8>>& OutArguments)
	{
		if (Argument == nullptr)
		{
			return;
		}
		if (const uLang::CExprMakeTuple* Tuple = uLang::AsNullable<uLang::CExprMakeTuple>(Argument))
		{
			for (const uLang::TSRef<uLang::CExpressionBase>& SubExpr : Tuple->GetSubExprs())
			{
				OutArguments.Add(SubExpr.Get());
			}
		}
		else
		{
			OutArguments.Add(Argument);
		}
	}
}

FCodeGenerator::FCoroutineCallSite FCodeGenerator::BeginCoroutineCallSite(FProperty* ResultDestination)
{
	FCoroutineCallSite CallSite;
	// Get task object and pass as first argument
	CallSite.bStoreTaskInResult = bInsideSpawn && (ResultDestination != (FProperty*)EResultDestination::None);
	CallSite.TaskProperty = CallSite.bStoreTaskInResult ? ResultDestination : GetCoroutineTaskProperty();
	return CallSite;
}

void FCodeGenerator::EmitCoroutineCallerArguments(FCoroutineCallSite& CallSite)
{
	if (bInsideSpawn)
	{
		// No caller task when spawning
		ScriptWriter << EX_NoObject;

		// Indicate called by `spawn` and `task` result expected - or - no special caller resume state
		int64 SpawnResumeState = int64(CallSite.bStoreTaskInResult ? verse::task::EState::MakeOnHeapKeepValues : verse::task::EState::None);
		EmitInt64Constant(SpawnResumeState);

		// No CallerCancelState to run either
		EmitInt64Constant(0);
	}
	else
	{
		// Regular coroutine call - the caller task is P_THIS
		ScriptWriter << EX_Self;

		// Set CallerResumeState
		ScriptWriter << EX_Int64Const;
		CallSite.ResumeJumpPatchLabel = ScriptWriter.EmitJumpTarget64();

		// Call defer blocks on cancel?
		CallSite.bDeferOnCancel = IsDeferWithinScope(CurrentTaskBlock->ScopeId);

		// Set CallerCancelState
		// Write out cancel jump target if defers present

		if (CallSite.bDeferOnCancel)
		{
			// Defers to call when cancelled
			ScriptWriter << EX_Int64Const;
			CallSite.CancelJumpPatchLabel = ScriptWriter.EmitJumpTarget64();
		}
		else
		{
			// No defers to call when canceled
			EmitInt64Constant(0);  // No CallerCancelState to run
		}
	}
}

FCodeGenerator::EEmitResult FCodeGenerator::EmitAwaitCoroutineTask(const uLang::CExpressionBase* Locus, const FCoroutineCallSite& CallSite, TFunctionRef<EEmitResult()> EmitCopyResult)
{
	FProperty* TaskProperty = CallSite.TaskProperty;

	//~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~
	// Invoke Update() on the task
	// Where we will store the ECoroutineResult value from invoking Update()
	FProperty* CoroutineResultProperty = GetCoroutineResultProperty(Locus);
	EmitLetLocal(CoroutineResultProperty);
	{
		FContextEmitter Context(*this);
		Context.StartContext([this, TaskProperty]() {
			EmitLocal(TaskProperty);
		});
		static FName UpdateName("Update");
		ScriptWriter << EX_VirtualFunction;
		ScriptWriter << UpdateName;
		ScriptWriter << EX_EndFunctionParms;
	}

	//~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~
	// Handle result
	// Did it complete immediately?
	ScriptWriter << EX_JumpIfNot;
	FScriptWriter::LabelId IncompleteJumpPatchLabel = ScriptWriter.EmitJumpTarget();

	if (!bInsideSpawn)
	{
		CurrentTaskBlock->SuspendPoints.Emplace(IncompleteJumpPatchLabel);
	}

	ScriptWriter << EX_CallMath;
	ScriptWriter << GetFunctionIntEqual();
	EmitLocal(CoroutineResultProperty);
	EmitInt64Constant((int64)ECoroutineResult::Complete);
	ScriptWriter << EX_EndFunctionParms;

	//~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~
	// Yes, it completed immediately:
	if (!bInsideSpawn)
	{
		ScriptWriter.CommitJump(CallSite.ResumeJumpPatchLabel); // This is also where we want to come back to when the invoked coroutine completes later
		// Copy result if applicable
		if (EmitCopyResult() == EEmitResult::HasError)
		{
			return EEmitResult::HasError;
		}
	}

	//~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~
	// Cancel section
	// - Could be placed anywhere since this section is either skipped or jumped inside and returns
	if (CallSite.bDeferOnCancel)
	{
		// Skip cancel section unless cancel specifically jumps into it.
		ScriptWriter << EX_Jump;
		FScriptWriter::LabelId AfterDeferCalls = ScriptWriter.EmitJumpTarget();

		// Jumps here during a cancel
		ScriptWriter.CommitJump(CallSite.CancelJumpPatchLabel);

		// Call any defers that with scope of current task
		EmitDeferExitCallsUntilScope(CurrentTaskBlock->ScopeId);

		// Exit defer cancel section
		EmitIrStmLeaveFrame();
		ScriptWriter << EX_Return;
		ScriptWriter << EX_Nothing;

		// After cancel section - skips to here if not during a cancel
		ScriptWriter.CommitJump(AfterDeferCalls);
	}

	//~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~
	// Clean up any remaining subtasks and deallocate the task
	UFunction* TaskCompleteFunction = USolarisCoroutineLibrary::StaticClass()->FindFunctionByName(GET_FUNCTION_NAME_CHECKED(USolarisCoroutineLibrary, TaskComplete));
	ULANG_ASSERT(TaskCompleteFunction);
	ScriptWriter << EX_CallMath;
	ScriptWriter << TaskCompleteFunction;
	EmitLocal(TaskProperty);
	ScriptWriter << EX_EndFunctionParms;

	//~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~
	if (bInsideSpawn)
	{
		// When spawning, skip here if coroutine didn't complete immediately
		ScriptWriter.CommitJump(IncompleteJumpPatchLabel);
	}

	//~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~
	if (!CallSite.bStoreTaskInResult)
	{
		// Set the task property to null so it can be GC'ed if needed
		EmitLetLocal(TaskProperty);
		ScriptWriter << EX_NoObject;
	}

	return EEmitResult::HasNoReturn;
}

FCodeGenerator::EEmitResult FCodeGenerator::EmitInvocationCoroutine(const uLang::CExprInvocation* Expr, FProperty* ResultDestination)
{
	AssertResultDestinationIsNotStack(ResultDestination);

	// A reflected Blueprint latent UFunction is awaited through a task of its own class rather than a Verse task-init function.
	if (Expr->GetCallee()->GetNodeType() == uLang::EAstNodeType::Identifier_Function)
	{
		const uLang::CExprIdentifierFunction& CalleeIdentifierFunction = static_cast<const uLang::CExprIdentifierFunction&>(*Expr->GetCallee());
		const uLang::CFunction& CalleeFunction = CalleeIdentifierFunction._Function;
		if (Program->IsRpcCoroutine(CalleeFunction))
		{
			// The semantic analyzer types a call of a `<suspends>` RPC synchronous (it goes to the entry stub through
			// EmitInvocationFunctionSure), so one should never reach the coroutine call path.
			AppendGlitch(Expr, uLang::EDiagnostic::ErrAssembler_Internal,
				uLang::CUTF8String("The `<suspends>` RPC `%s` was invoked as a coroutine; its calls must be typed synchronous.", CalleeFunction.AsNameCString()));
			return EEmitResult::HasError;
		}
		if (const FSolarisFunctionBindingData* CalleeBinding = ClassDatabase.FindBindingDataForFunction(&CalleeFunction, &CalleeFunction._EnclosingScope);
			CalleeBinding && CalleeBinding->bIsReflected && CalleeBinding->GetUEFunctionNullable()
			&& Verse::BPVerseInterop::IsLatentFunction(*CalleeBinding->GetUEFunctionNullable()))
		{
			return EmitLatentReflectedInvocation(Expr, CalleeIdentifierFunction, *CalleeBinding, ResultDestination);
		}
	}

	//~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~
	// Call coroutine with its arguments
	FCoroutineCallSite CallSite = BeginCoroutineCallSite(ResultDestination);
	FProperty* TaskProperty = CallSite.TaskProperty;

	// Call the task init function to create a task object.
	EmitLetLocal(TaskProperty);

	if (EEmitResult::HasError == EmitFunctionPartOfInvocation(Expr, true))
	{
		return EEmitResult::HasError;
	}

	// Emit the caller resume state arguments.
	EmitCoroutineCallerArguments(CallSite);

	// Emit the user arguments
	if (EmitInvocationArguments(Expr) == EEmitResult::HasError)
	{
		return EEmitResult::HasError;
	}

	ScriptWriter << EX_EndFunctionParms;

	return EmitAwaitCoroutineTask(Expr, CallSite, [this, Expr, ResultDestination, TaskProperty]()
	{
		if (ResultDestination != (FProperty*)EResultDestination::None
			&& !Expr->GetResolvedCalleeType()->GetReturnType().GetNormalType().IsA<uLang::CVoidType>())
		{
			EmitLetLocal(ResultDestination);
			ScriptWriter << EX_CallMath;
			ScriptWriter << USolarisCoroutineLibrary::StaticClass()->FindFunctionByName(GET_FUNCTION_NAME_CHECKED(USolarisCoroutineLibrary, TaskGetReturnProperty));
			EmitLocal(TaskProperty);
			ScriptWriter << EX_EndFunctionParms;
		}
		return EEmitResult::HasNoReturn;
	});
}

FCodeGenerator::EEmitResult FCodeGenerator::EmitLatentReflectedInvocation(
	const uLang::CExprInvocation* Expr,
	const uLang::CExprIdentifierFunction& CalleeIdentifier,
	const FSolarisFunctionBindingData& CalleeBinding,
	FProperty* ResultDestination)
{
	AssertResultDestinationIsNotStack(ResultDestination);
	// A `<suspends>` call is in a coroutine body, or directly in a `spawn` (which a plain function may contain too).
	ULANG_ASSERTF(CurrentTaskBlock && (IsTargetCoroutine() || bInsideSpawn), "A `<suspends>` call outside a coroutine body or `spawn`.");

	UFunction* UEFunction = CalleeBinding.GetUEFunctionChecked();
	const Verse::BPVerseInterop::FReflectedCallPlan Plan = Verse::BPVerseInterop::FReflectedCallPlan::Make(*UEFunction);
	if (!Plan.bLatent)
	{
		AppendGlitch(Expr, uLang::EDiagnostic::ErrAssembler_Internal,
			uLang::CUTF8String("`%s` is not a latent function.", TCHAR_TO_UTF8(*UEFunction->GetName())));
		return EEmitResult::HasError;
	}
	if (Expr->GetResolvedCalleeType()->GetEffects()[uLang::EEffect::decides])
	{
		AppendGlitch(Expr, uLang::EDiagnostic::ErrAssembler_Unsupported,
			uLang::CUTF8String("The latent function `%s` cannot be `<decides>`.", TCHAR_TO_UTF8(*UEFunction->GetName())));
		return EEmitResult::HasError;
	}

	// Pair the plan's arguments with the flattened Verse arguments as EmitReflectedInvocationImpl does. The task supplies
	// the world context and the latent info when it calls the function. The task (SolarisLatentTask.h) keeps the call's
	// parameters in a buffer laid out by the UFunction, and the bytecode reaches them by parameter name through the
	// library only.
	using Verse::BPVerseInterop::EHiddenParameter;
	using Verse::BPVerseInterop::FReflectedParameter;
	struct FInput
	{
		const FReflectedParameter* Parameter = nullptr;
		const uLang::CExpressionBase* Argument = nullptr;
	};
	TArray<const uLang::CExpressionBase*, TInlineAllocator<8>> Arguments;
	FlattenArguments(Expr->GetArgument().Get(), Arguments);
	TArray<FInput, TInlineAllocator<8>> Inputs;
	FLatentCall Call;
	Call.Function = UEFunction;
	// A latent function is never `<decides>` (CreateFunction refuses a pure latent function, and IsDecidesFunction
	// requires BlueprintPure), so the results include any return value.
	Call.Results = Plan.GetResults();
	// The world context parameter is known only here: `WorldContext` is metadata, which cooked builds strip. Its name
	// goes into the bytecode (TaskMakeLatent) so the task can fill it at run time in any build.
	if (const FReflectedParameter* WorldContext = Plan.FindWorldContextParameter())
	{
		Call.WorldContextParameterName = WorldContext->Property->GetFName();
	}
	int32 ArgumentIndex = 0;
	for (const FReflectedParameter& Parameter : Plan.Parameters)
	{
		// A parameter hidden with a default is left out of the declaration too, but nothing tells the task about it at run
		// time yet, so a latent function with one is not callable.
		if (Parameter.Hidden == EHiddenParameter::Default)
		{
			AppendGlitch(Expr, uLang::EDiagnostic::ErrAssembler_Internal,
				uLang::CUTF8String("The latent function `%s` hides its parameter `%s`, which a latent call cannot supply yet.", TCHAR_TO_UTF8(*UEFunction->GetName()), TCHAR_TO_UTF8(*Parameter.Property->GetName())));
			return EEmitResult::HasError;
		}
		if (Parameter.IsArgument())
		{
			if (ArgumentIndex >= Arguments.Num())
			{
				AppendGlitch(Expr, uLang::EDiagnostic::ErrAssembler_Internal,
					uLang::CUTF8String("Too few arguments for the reflected function `%s`.", TCHAR_TO_UTF8(*UEFunction->GetName())));
				return EEmitResult::HasError;
			}
			Inputs.Add({&Parameter, Arguments[ArgumentIndex++]});
		}
	}
	if (ArgumentIndex != Arguments.Num())
	{
		AppendGlitch(Expr, uLang::EDiagnostic::ErrAssembler_Internal,
			uLang::CUTF8String("Too many arguments for the reflected function `%s`.", TCHAR_TO_UTF8(*UEFunction->GetName())));
		return EEmitResult::HasError;
	}

	//~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~
	// Evaluate the receiver, then the arguments in declaration order, into locals before the task exists, converted as
	// a synchronous reflected call converts them. An argument may suspend (a coroutine call is hoisted ahead of the
	// statement that uses it); were the task already made, it would sit in the caller's subtasks, unreachable by a
	// `race` cancelling this arm and running the caller's cancel section a second time when the caller is cancelled.
	const uLang::CExpressionBase* Receiver = CalleeIdentifier.Context().Get();
	if (!Plan.bStatic && Receiver && Receiver->GetNodeType() != uLang::EAstNodeType::Identifier_Self)
	{
		Call.ReceiverProperty = CreateLocalTemp(VarNameExprResultStack, Receiver->GetResultType(*Program), Expr);
		EmitLetLocal(Call.ReceiverProperty);
		if (EmitExpression_Internal(Receiver, (FProperty*)EResultDestination::Stack) == EEmitResult::HasError)
		{
			return EEmitResult::HasError;
		}
	}
	for (const FInput& Input : Inputs)
	{
		FProperty* Temp = CreateReflectedTemp(Input.Parameter->Property);
		Call.InputProperties.Add(Temp);
		if (Input.Parameter->IsDelegate())
		{
			if (EmitBindDelegate(Input.Argument, Temp) == EEmitResult::HasError)
			{
				return EEmitResult::HasError;
			}
			continue;
		}
		EmitLetLocal(Temp);
		if (EmitConvertVerseToUE(Input.Parameter->Property, Input.Parameter->Conversion, [this, &Input]() { return EmitExpression_Internal(Input.Argument, (FProperty*)EResultDestination::Stack); }) == EEmitResult::HasError)
		{
			return EEmitResult::HasError;
		}
	}

	// A `spawn` that wants the task of a call with results gets a wrapper coroutine's task, whose `_RetVal` holds the
	// converted results for `Await` (FSolarisLatentSpawnWrapper). The latent call task itself has no result property,
	// so a void call, or a `spawn` used as a statement, runs the call directly.
	if (bInsideSpawn && ResultDestination != (FProperty*)EResultDestination::None && !Call.Results.IsEmpty())
	{
		return EmitLatentSpawnThroughWrapper(Expr, CalleeIdentifier._Function, Call, ResultDestination);
	}
	return EmitLatentTaskCall(Expr, Call, ResultDestination, Expr->GetResultType(*Program));
}

FCodeGenerator::EEmitResult FCodeGenerator::EmitLatentTaskCall(const uLang::CExpressionBase* Locus, const FLatentCall& Call, FProperty* ResultDestination, const uLang::CTypeBase* ResultType)
{
	//~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~
	// Make the task with its inputs, in the shape of EmitInvocationCoroutine's task-init call:
	// TaskMakeLatent(Function, WorldContextParameter, CallingTask, CallerResumeState, CallerCancelState, [Receiver,]
	// Inputs...). The UFunction is a native, cook-safe constant, and the world context parameter's name (None if there is
	// none) is a cook-safe key into its parameters; the thunk makes a task of the one latent task class and writes the
	// inputs into the task's parameter buffer. Nothing runs between this and Update, so the task goes straight into the
	// task block's shared task local, where `race` finds it to cancel a losing arm.
	FCoroutineCallSite CallSite = BeginCoroutineCallSite(ResultDestination);
	FProperty* TaskProperty = CallSite.TaskProperty;
	UFunction* TaskMakeLatentFunction = USolarisCoroutineLibrary::StaticClass()->FindFunctionByName(GET_FUNCTION_NAME_CHECKED(USolarisCoroutineLibrary, TaskMakeLatent));
	ULANG_ASSERT(TaskMakeLatentFunction);
	EmitLetLocal(TaskProperty);
	ScriptWriter << EX_CallMath;
	ScriptWriter << TaskMakeLatentFunction;
	ScriptWriter << EX_ObjectConst;
	ScriptWriter << Call.Function;
	ScriptWriter << EX_NameConst;
	ScriptWriter << Call.WorldContextParameterName;
	EmitCoroutineCallerArguments(CallSite);
	if (!Call.Function->HasAnyFunctionFlags(FUNC_Static))
	{
		if (Call.ReceiverProperty)
		{
			EmitLocal(Call.ReceiverProperty);
		}
		else
		{
			EmitSelf();
		}
	}
	for (FProperty* Input : Call.InputProperties)
	{
		EmitLocal(Input);
	}
	ScriptWriter << EX_EndFunctionParms;

	//~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~
	// Run it; on completion (immediate or resumed) read the results from the task by name.
	return EmitAwaitCoroutineTask(Locus, CallSite, [this, &Call, ResultDestination, TaskProperty, ResultType]()
	{
		if (ResultDestination == (FProperty*)EResultDestination::None || Call.Results.IsEmpty())
		{
			return EEmitResult::HasNoReturn;
		}
		return EmitLatentResults(Call.Function, Call.Results, TaskProperty, ResultDestination, ResultType);
	});
}

FCodeGenerator::EEmitResult FCodeGenerator::EmitLatentResults(UFunction* Function, TArrayView<FProperty* const> Results, FProperty* TaskProperty, FProperty* ResultDestination, const uLang::CTypeBase* ResultType)
{
	// One result is the Verse result itself; several are the elements of its tuple, as EmitReflectedInvocationImpl packs them.
	UFunction* TaskGetLatentResultFunction = USolarisCoroutineLibrary::StaticClass()->FindFunctionByName(GET_FUNCTION_NAME_CHECKED(USolarisCoroutineLibrary, TaskGetLatentResult));
	ULANG_ASSERT(TaskGetLatentResultFunction);
	auto EmitResult = [this, TaskProperty, TaskGetLatentResultFunction](FProperty* Parameter)
	{
		// TaskGetLatentResult leaves the task's property addressable, as the float32 conversion requires.
		return EmitConvertUEToVerse(Parameter, [this, TaskProperty, TaskGetLatentResultFunction, Parameter]()
		{
			ScriptWriter << EX_CallMath;
			ScriptWriter << TaskGetLatentResultFunction;
			EmitLocal(TaskProperty);
			ScriptWriter << EX_NameConst;
			ScriptWriter << Parameter->GetFName();
			ScriptWriter << EX_EndFunctionParms;
			return EEmitResult::HasNoReturn;
		});
	};
	if (Results.Num() == 1)
	{
		EmitLetLocal(ResultDestination);
		return EmitResult(Results[0]);
	}

	// Several results: fill the tuple struct's elements Elem0, Elem1, ... in order (see EmitReflectedInvocationImpl).
	const uLang::CTupleType& TupleType = ResultType->GetNormalType().AsChecked<uLang::CTupleType>();
	const FSolarisScopeBindingDataSimple* TupleBinding = ClassDatabase.FindBindingDataForTuple(TargetFunction.Function->GetOutermost(), &TupleType);
	ULANG_ASSERTF(TupleBinding && TupleBinding->UEObject, "Missing tuple struct for the results of the reflected function `%s`.", TCHAR_TO_UTF8(*Function->GetName()));
	FField* ElementField = TupleBinding->UEObject->ChildProperties;
	for (FProperty* Result : Results)
	{
		ULANG_ASSERTF(ElementField, "Fewer tuple elements than results for a reflected function.");
		EmitLetLocalStructMember(ElementField, ResultDestination);
		ElementField = ElementField->Next;
		if (EmitResult(Result) == EEmitResult::HasError)
		{
			return EEmitResult::HasError;
		}
	}
	return EEmitResult::HasNoReturn;
}

FCodeGenerator::EEmitResult FCodeGenerator::EmitLatentSpawnThroughWrapper(const uLang::CExprInvocation* Expr, const uLang::CFunction& SemanticFunction, const FLatentCall& Call, FProperty* ResultDestination)
{
	UVerseClass* SpawningClass = Cast<UVerseClass>(TargetFunction.Function->GetOuterUClass());
	if (SpawningClass == nullptr)
	{
		AppendGlitch(Expr, uLang::EDiagnostic::ErrAssembler_Internal,
			uLang::CUTF8String("`spawn` of the latent function `%s` outside a Verse class.", TCHAR_TO_UTF8(*Call.Function->GetName())));
		return EEmitResult::HasError;
	}
	FSolarisLatentSpawnWrapper* Wrapper = ClassDatabase.FindOrCreateLatentSpawnWrapper(
		SpawningClass, Call.Function, &SemanticFunction, Expr->GetResultType(*Program), Call.WorldContextParameterName, Package, Expr);
	if (Wrapper == nullptr)
	{
		return EEmitResult::HasError;
	}
	ULANG_ASSERTF(Wrapper->InputProperties.Num() == Call.InputProperties.Num() + (Wrapper->ReceiverProperty ? 1 : 0),
		"The spawn wrapper of `%s` takes %d input(s) but the call has %d.", TCHAR_TO_UTF8(*Call.Function->GetName()), Wrapper->InputProperties.Num(), Call.InputProperties.Num());

	//~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~
	// The wrapper's task-init call, in the shape of EmitInvocationCoroutine's: Init(CallingTask, CallerResumeState,
	// CallerCancelState, [Receiver,] Inputs...). It is static on the spawning class, so it is called on the class, its
	// CDO the context, as a module-level function is (EmitFunctionContext).
	FCoroutineCallSite CallSite = BeginCoroutineCallSite(ResultDestination);
	EmitLetLocal(CallSite.TaskProperty);
	{
		FContextEmitter Context(*this);
		Context.StartContext(static_cast<UClass*>(SpawningClass));
		ScriptWriter << EX_FinalFunction;
		ScriptWriter << Wrapper->InitFunction;
		EmitCoroutineCallerArguments(CallSite);
		if (Wrapper->ReceiverProperty)
		{
			if (Call.ReceiverProperty)
			{
				EmitLocal(Call.ReceiverProperty);
			}
			else
			{
				EmitSelf();
			}
		}
		for (FProperty* Input : Call.InputProperties)
		{
			EmitLocal(Input);
		}
		ScriptWriter << EX_EndFunctionParms;
	}

	// Run it to its first suspension. Nothing to copy: the task is the result, and `Await` reads its `_RetVal`.
	return EmitAwaitCoroutineTask(Expr, CallSite, []() { return EEmitResult::HasNoReturn; });
}

void FCodeGenerator::EmitLatentSpawnWrapperUpdate(const FSolarisLatentSpawnWrapper& Wrapper)
{
	ULANG_ASSERTF(IsTargetCoroutine() && CurrentTaskBlock, "A spawn wrapper's `Update` is a coroutine body.");

	// The call's receiver and inputs are the task's own input properties, filled by the task-init function.
	FLatentCall Call;
	Call.Function = Wrapper.LatentFunction;
	Call.WorldContextParameterName = Wrapper.WorldContextParameterName;
	Call.ReceiverProperty = Wrapper.ReceiverProperty;
	for (FProperty* Input : Wrapper.InputProperties)
	{
		if (Input != Wrapper.ReceiverProperty)
		{
			Call.InputProperties.Add(Input);
		}
	}
	// Never `<decides>`, as in EmitLatentReflectedInvocation, so the results include any return value.
	Call.Results = Verse::BPVerseInterop::FReflectedCallPlan::Make(*Call.Function).GetResults();

	// The results go to the task's `_RetVal`, where a Verse coroutine body stores its result (EmitImplicitOrExplicitReturn);
	// `Await` reads it from there. CodegenSuffix then completes the task and returns, and emits the suspend tail for
	// the suspend point the call registered.
	FProperty* RetVal = ((UFunction*)TargetContext.Struct)->GetReturnProperty();
	ULANG_ASSERTF(RetVal, "The spawn wrapper's task class for `%s` has no `_RetVal`.", TCHAR_TO_UTF8(*Call.Function->GetName()));
	WorkingEmitResult = EmitLatentTaskCall(nullptr, Call, RetVal, Wrapper.ResultType);
}

FCodeGenerator::EEmitResult FCodeGenerator::EmitInvocationFunction(
	const uLang::CExprInvocation* Expr,
	FProperty* ResultDestination)
{
	bool bHasReturn = false;

	const uLang::CFunctionType* FunctionType = Expr->GetResolvedCalleeType();
	ULANG_ASSERT(FunctionType && !FunctionType->GetEffects()[uLang::EEffect::suspends]);

	// Calls to reflected (`/Script/`-imported) UFunctions bypass the Verse function-value dispatch entirely. A reflected
	// `<decides>` function fails on its own bool return value, so it takes no part in the option handling below either.
	if (Expr->GetCallee()->GetNodeType() == uLang::EAstNodeType::Identifier_Function)
	{
		const uLang::CExprIdentifierFunction& CalleeIdentifierFunction = static_cast<const uLang::CExprIdentifierFunction&>(*Expr->GetCallee());
		const uLang::CFunction& CalleeFunction = CalleeIdentifierFunction._Function;
		if (const FSolarisFunctionBindingData* CalleeBinding = ClassDatabase.FindBindingDataForFunction(&CalleeFunction, &CalleeFunction._EnclosingScope);
			CalleeBinding && CalleeBinding->bIsReflected)
		{
			// A reflected delegate type's extension method is bound with no UFunction; the provider that declared it says which operation it is.
			if (TOptional<Verse::BPVerseInterop::EDelegateOperation> DelegateOperation = Verse::ScriptReflection::FindDelegateOperation(CalleeFunction))
			{
				return EmitDelegateOperation(Expr, *DelegateOperation, ResultDestination);
			}
			return EmitReflectedInvocation(Expr, CalleeIdentifierFunction, *CalleeBinding, ResultDestination);
		}
	}

	if (!FunctionType->GetEffects()[uLang::EEffect::decides])
	{
		// Emit regular sure function call.
		return EmitInvocationFunctionSure(Expr, ResultDestination);
	}

	const uLang::CTypeBase* ResultType = IsConstructorInvocation(*Expr)? &Program->_voidType : Expr->GetResultType(*Program);

	// references themselves can be null, so we don't bother emitting an extra 'option reference'
	// and returning a null reference is the same as failure
	bool bReturnsReference = ResultType->GetNormalType().IsA<uLang::CReferenceType>();

	// Create a local variable that will contain the value as an option or reference
	const uLang::CTypeBase* IntermediateResultType = bReturnsReference ? ResultType : &Program->GetOrCreateOptionType(ResultType);
	// Note, `EmitInvocationConstructorFallible`, called by
	// `EmitInvocationFunctionSure`, requires `IntermediateDestination` to be a
	// valid `FProperty`.
	FProperty* IntermediateDestination = CreateLocalTemp(VarNameExprResultStack, IntermediateResultType, Expr);

	// only need to emit getting the value if there is something reading the result
	FScopedScriptLayer TempLayer;
	if (ResultDestination != (FProperty*)EResultDestination::None)
	{
		if (ResultDestination != (FProperty*)EResultDestination::Stack)
		{
			EmitLetLocal(ResultDestination);
		}
		if (bReturnsReference)
		{
			EmitDereference(IntermediateDestination);
		}
		else
		{
			EmitGetOptionLocalValue(IntermediateDestination);
		}
		TempLayer = FScopedScriptLayer(ScriptWriter);
	}

	// Regular call - insert generic byte code for it
	switch (EmitInvocationFunctionSure(Expr, IntermediateDestination))
	{
	case EEmitResult::HasError: return EEmitResult::HasError;
	case EEmitResult::HasReturn: bHasReturn = true; break;
	case EEmitResult::HasNoReturn: break;
	}

	//~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~
	// Emits jump to end of failure context if test doesn't succeed and calls defer blocks as needed
	EEmitResult FailResult = EmitConditionalFail(Expr, [this, bReturnsReference, IntermediateDestination]
	{
		if (bReturnsReference)
		{
			EmitIsReferenceValid(IntermediateDestination);
		}
		else
		{
			EmitIsOptionLocalSet(IntermediateDestination);
		}
	});
	switch (FailResult)
	{
	case EEmitResult::HasError: return EEmitResult::HasError;
	case EEmitResult::HasReturn: bHasReturn = true; break;
	case EEmitResult::HasNoReturn: break;
	}

	return bHasReturn? EEmitResult::HasReturn : EEmitResult::HasNoReturn;
}

UFunction* FCodeGenerator::FindComparisonPredicateFunction(
	const uLang::CExprInvocation& Expr,
	const uLang::CFunction& FunctionToInvoke,
	const uLang::CExpressionBase*& OutLeft,
	const uLang::CExpressionBase*& OutRight,
	bool& bOutTypedEquality)
{
	using namespace uLang;
	OutLeft = nullptr;
	OutRight = nullptr;
	bOutTypedEquality = false;

	const TSPtr<CExpressionBase>& Argument = Expr.GetArgument();
	if (Argument->GetNodeType() != EAstNodeType::Invoke_MakeTuple)
	{
		return nullptr;
	}
	const CExprMakeTuple& Arguments = static_cast<const CExprMakeTuple&>(*Argument);
	if (Arguments.SubExprNum() != 2)
	{
		return nullptr;
	}

	auto&& FindMathFunction = [](const UClass* OwnerClass, FName FunctionName) -> UFunction*
	{
		UFunction* Function = OwnerClass->FindFunctionByName(FunctionName);
		ULANG_ASSERT(Function);
		return Function;
	};

	const CExpressionBase* FirstArg = Arguments.GetSubExprs()[0].Get();
	const CExpressionBase* SecondArg = Arguments.GetSubExprs()[1].Get();
	UFunction* OrderingFunction = nullptr;
	if (&FunctionToInvoke == Program->_IntGreaterOp)
	{
		OrderingFunction = FindMathFunction(USolarisMathLibrary_Int::StaticClass(), GET_FUNCTION_NAME_CHECKED(USolarisMathLibrary_Int, PredicateGreater));
	}
	else if (&FunctionToInvoke == Program->_IntGreaterEqualOp)
	{
		OrderingFunction = FindMathFunction(USolarisMathLibrary_Int::StaticClass(), GET_FUNCTION_NAME_CHECKED(USolarisMathLibrary_Int, PredicateGreaterEqual));
	}
	else if (&FunctionToInvoke == Program->_IntLessOp)
	{
		OrderingFunction = GetFunctionIntLess();
	}
	else if (&FunctionToInvoke == Program->_IntLessEqualOp)
	{
		OrderingFunction = GetFunctionIntLessOrEqual();
	}
	else if (&FunctionToInvoke == Program->_FloatGreaterOp)
	{
		OrderingFunction = FindMathFunction(USolarisMathLibrary_Float::StaticClass(), GET_FUNCTION_NAME_CHECKED(USolarisMathLibrary_Float, PredicateGreater));
	}
	else if (&FunctionToInvoke == Program->_FloatGreaterEqualOp)
	{
		OrderingFunction = FindMathFunction(USolarisMathLibrary_Float::StaticClass(), GET_FUNCTION_NAME_CHECKED(USolarisMathLibrary_Float, PredicateGreaterEqual));
	}
	else if (&FunctionToInvoke == Program->_FloatLessOp)
	{
		OrderingFunction = FindMathFunction(USolarisMathLibrary_Float::StaticClass(), GET_FUNCTION_NAME_CHECKED(USolarisMathLibrary_Float, PredicateLess));
	}
	else if (&FunctionToInvoke == Program->_FloatLessEqualOp)
	{
		OrderingFunction = FindMathFunction(USolarisMathLibrary_Float::StaticClass(), GET_FUNCTION_NAME_CHECKED(USolarisMathLibrary_Float, PredicateLessEqual));
	}
	if (OrderingFunction)
	{
		OutLeft = FirstArg;
		OutRight = SecondArg;
		return OrderingFunction;
	}

	const bool bEqual = &FunctionToInvoke == Program->_ComparableEqualOp;
	if (!bEqual && &FunctionToInvoke != Program->_ComparableNotEqualOp)
	{
		return nullptr;
	}

	if (FirstArg->GetNodeType() != EAstNodeType::Ir_ConvertToDynamic || SecondArg->GetNodeType() != EAstNodeType::Ir_ConvertToDynamic)
	{
		return nullptr;
	}

	const CExpressionBase* Left = static_cast<const CIrConvertToDynamic&>(*FirstArg).Operand().Get();
	const CExpressionBase* Right = static_cast<const CIrConvertToDynamic&>(*SecondArg).Operand().Get();
	const CNormalType& LeftType = SemanticTypeUtils::Canonicalize(*Left->GetResultType(*Program)).GetNormalType();
	const CNormalType& RightType = SemanticTypeUtils::Canonicalize(*Right->GetResultType(*Program)).GetNormalType();
	const ETypeKind Kind = LeftType.GetKind();
	if (Kind != RightType.GetKind())
	{
		return nullptr;
	}

	OutLeft = Left;
	OutRight = Right;
	bOutTypedEquality = true;

	switch (Kind)
	{
	case ETypeKind::Int:
		return bEqual
			? GetFunctionIntEqual()
			: FindMathFunction(USolarisMathLibrary_Int::StaticClass(), GET_FUNCTION_NAME_CHECKED(USolarisMathLibrary_Int, PredicateNotEqual));
	case ETypeKind::Float:
		return FindMathFunction(
			USolarisMathLibrary_Float::StaticClass(),
			bEqual ? GET_FUNCTION_NAME_CHECKED(USolarisMathLibrary_Float, PredicateEqual) : GET_FUNCTION_NAME_CHECKED(USolarisMathLibrary_Float, PredicateNotEqual));
	case ETypeKind::Enumeration:
		if (&LeftType != &RightType)
		{
			return nullptr;
		}
		[[fallthrough]];
	case ETypeKind::Char8:
		return FindMathFunction(
			USolarisMathLibrary_Enum::StaticClass(),
			bEqual ? GET_FUNCTION_NAME_CHECKED(USolarisMathLibrary_Enum, PredicateEqual) : GET_FUNCTION_NAME_CHECKED(USolarisMathLibrary_Enum, PredicateNotEqual));
	case ETypeKind::Logic:
		return FindMathFunction(
			USolarisMathLibrary_Bool::StaticClass(),
			bEqual ? GET_FUNCTION_NAME_CHECKED(USolarisMathLibrary_Bool, PredicateEqual) : GET_FUNCTION_NAME_CHECKED(USolarisMathLibrary_Bool, PredicateNotEqual));
	case ETypeKind::Char32:
		return FindMathFunction(
			USolarisMathLibrary_Enum::StaticClass(),
			bEqual ? GET_FUNCTION_NAME_CHECKED(USolarisMathLibrary_Enum, PredicateEqualChar32) : GET_FUNCTION_NAME_CHECKED(USolarisMathLibrary_Enum, PredicateNotEqualChar32));
	default:
		return nullptr;
	}
}

bool FCodeGenerator::ResolveNonProxyOptionOperand(const uLang::CExpressionBase& Expr, FNonProxyOptionOperand& OutOperand) const
{
	using namespace uLang;
	const CExpressionBase& Location = RemoveReferenceConversions(Expr);
	if (ClassVarAccessExpressions.MakeProxy.Contains(&Location)
		|| ClassVarAccessExpressions.CallProxy.Contains(&Location)
		|| ClassVarAccessExpressions.StructMember.Contains(&Location))
	{
		return false;
	}

	if (const CExprTupleElement* Element = AsNullable<CExprTupleElement>(&Location))
	{
		const CTupleType& TupleType = Element->_TupleExpr->GetResultType(*Program)->GetNormalType().AsChecked<CTupleType>();
		const FSolarisScopeBindingDataSimple* BindingData = ClassDatabase.FindBindingDataForTuple(TargetFunction.Function->GetOutermost(), &TupleType);
		ULANG_ASSERT(BindingData && BindingData->UEObject);
		FField* Field = BindingData->UEObject->ChildProperties;
		for (Integer ElementIndex = 0; ElementIndex < Element->_ElemIdx; ++ElementIndex)
		{
			Field = Field->Next;
		}
		OutOperand.Properties.Add(CastFieldChecked<FProperty>(Field));
		return ResolveNonProxyOptionOperand(*Element->_TupleExpr, OutOperand);
	}

	const CExprIdentifierData* Data = AsNullable<CExprIdentifierData>(&Location);
	if (!Data)
	{
		return false;
	}
	const CDataDefinition& DataDefinition = Data->_DataDefinition;
	if (DataDefinition._EnclosingScope.IsControlScope())
	{
		const ::TArray<FProperty*>* LocalPath = LocalProperties.Find(&DataDefinition);
		if (DataDefinition._bNamed || !LocalPath || LocalPath->IsEmpty())
		{
			return false;
		}

		// Parameter properties are stored from the argument tuple to the individual parameter.
		for (int32 Index = LocalPath->Num(); Index > 0; --Index)
		{
			OutOperand.Properties.Add((*LocalPath)[Index - 1]);
		}
		return true;
	}

	// A reflected value asset is read as a constant reference (EmitIdentifierData), not as a property to step to.
	if (Verse::ScriptReflection::FindReflectedObject(DataDefinition))
	{
		return false;
	}
	// A reflected member is not always an FOptionalProperty (a nullable UE object reference is an FObjectProperty),
	// and may be read through a BlueprintGetter or a conversion, so it takes the ordinary read.
	if (IsReflectedDataMember(ClassDatabase, DataDefinition))
	{
		return false;
	}

	FProperty* Property = MaybeFindPropertyForDataDef(DataDefinition);
	if (!Property || Property->HasGetter())
	{
		return false;
	}

	const bool bHasMemberAccess = !OutOperand.Properties.IsEmpty();
	OutOperand.Properties.Add(Property);
	if (DataDefinition._EnclosingScope.GetLogicalScope().GetKind() == CScope::EKind::Module)
	{
		OutOperand.ModuleData = &DataDefinition;
		return true;
	}
	if (IsClassField(DataDefinition))
	{
		const bool bNeedsValidate = USolarisUtilLibrary::IsCheckedByValidate(Property);
		// The thunk can validate the option, not a class field containing it.
		if (bHasMemberAccess && bNeedsValidate)
		{
			return false;
		}
		OutOperand.bNeedsValidate = bNeedsValidate;
		OutOperand.bInstance = true;
		OutOperand.Receiver = Data->Context().Get();
		return true;
	}
	if (Data->Context())
	{
		return ResolveNonProxyOptionOperand(*Data->Context(), OutOperand);
	}

	ULANG_ASSERT(TargetSelfProperty);
	OutOperand.Properties.Add(TargetSelfProperty);
	return true;
}

FCodeGenerator::EEmitResult FCodeGenerator::EmitNonProxyOptionOperand(const FNonProxyOptionOperand& Operand)
{
	for (int32 Index = 0; Index < Operand.Properties.Num() - 1; ++Index)
	{
		ScriptWriter << EX_StructMemberContext;
		ScriptWriter << Operand.Properties[Index];
	}

	FProperty* BaseProperty = Operand.Properties.Last();
	if (Operand.ModuleData)
	{
		EmitModuleData(*Operand.ModuleData, BaseProperty);
	}
	else if (Operand.Receiver)
	{
		FContextEmitter ContextEmitter(*this);
		const EEmitResult Result = ContextEmitter.StartContext(Operand.Receiver, *Program);
		if (Result != EEmitResult::HasError)
		{
			ScriptWriter << EX_InstanceVariable;
			ScriptWriter << BaseProperty;
		}
		return Result;
	}
	else if (Operand.bInstance)
	{
		EmitInstanceVar(BaseProperty, TargetSelfProperty, /*bIsLValue*/ true);
	}
	else
	{
		EmitLocal(BaseProperty);
	}
	return EEmitResult::HasNoReturn;
}

FCodeGenerator::EEmitResult FCodeGenerator::TryEmitFallibleAsBranch(
	const uLang::CExprInvocation* Expr,
	FProperty* ResultDestination,
	bool& bOutHandled)
{
	using namespace uLang;
	bOutHandled = false;

	if (ClassVarAccessExpressions.CallProxy.Contains(Expr))
	{
		return EEmitResult::HasNoReturn;
	}

	const CExpressionBase& Callee = *Expr->GetCallee();
	if (Callee.GetNodeType() != EAstNodeType::Identifier_Function)
	{
		return EEmitResult::HasNoReturn;
	}
	const CExprIdentifierFunction& CalleeIdentifierFunction = static_cast<const CExprIdentifierFunction&>(Callee);
	if (CalleeIdentifierFunction.Context().IsValid())
	{
		return EEmitResult::HasNoReturn;
	}
	const CFunction& CalleeFunction = CalleeIdentifierFunction._Function;
	if (!CalleeFunction.HasAttributeClass(Program->_intrinsicClass, *Program))
	{
		return EEmitResult::HasNoReturn;
	}

	if (&CalleeFunction == Program->_LogicQueryOp && ResultDestination == (FProperty*)EResultDestination::None)
	{
		bOutHandled = true;
		// Mark the statement boundary before `EX_JumpIfNot` so statements hoisted out of the operand run ahead of the branch.
		ScriptWriter.MarkInsertLocation(Expr);
		EEmitResult OperandResult = EEmitResult::HasNoReturn;
		const EEmitResult FailResult = EmitConditionalFail(Expr, [this, Expr, &OperandResult]
		{
			OperandResult = EmitExpression_Internal(Expr->GetArgument().Get(), (FProperty*)EResultDestination::Stack);
		});
		if (OperandResult == EEmitResult::HasError || FailResult == EEmitResult::HasError)
		{
			return EEmitResult::HasError;
		}
		return (OperandResult == EEmitResult::HasReturn || FailResult == EEmitResult::HasReturn)
			? EEmitResult::HasReturn
			: EEmitResult::HasNoReturn;
	}

	if (&CalleeFunction == Program->_OptionQueryOp)
	{
		bOutHandled = true;
		const CExpressionBase* Argument = Expr->GetArgument().Get();
		FNonProxyOptionOperand Operand;
		const bool bCanStepOptionDirectly = ResolveNonProxyOptionOperand(*Argument, Operand)
			&& Operand.Properties[0]->IsA<FOptionalProperty>();

		FScopedScriptLayer StatementLayer;
		FProperty* UnwrappedDestination = ResultDestination;
		if (ResultDestination == (FProperty*)EResultDestination::Stack)
		{
			UnwrappedDestination = CreateLocalTemp(VarNameExprResultStack, Expr->GetResultType(*Program), Expr);
			EmitLocal(UnwrappedDestination);
			StatementLayer = FScopedScriptLayer(ScriptWriter);
		}

		FProperty* OptionTemp = nullptr;
		if (!bCanStepOptionDirectly)
		{
			OptionTemp = CreateLocalTemp(VarNameExprResultStack, Argument->GetResultType(*Program), Expr);
			if (EmitExpression_Internal(Argument, OptionTemp) == EEmitResult::HasError)
			{
				return EEmitResult::HasError;
			}
		}

		ScriptWriter.MarkInsertLocation(Expr);
		UFunction* OptionQueryFunction = USolarisUtilLibrary::StaticClass()->FindFunctionByName(
			UnwrappedDestination
				? GET_FUNCTION_NAME_CHECKED(USolarisUtilLibrary, TryGetOptionValue)
				: GET_FUNCTION_NAME_CHECKED(USolarisUtilLibrary, IsNonProxyOptionSet));
		ULANG_ASSERT(OptionQueryFunction);
		EEmitResult ArgResult = EEmitResult::HasNoReturn;
		const EEmitResult FailResult = EmitConditionalFail(Expr, [this, OptionQueryFunction, UnwrappedDestination, OptionTemp, &Operand, &ArgResult]
		{
			ScriptWriter << EX_CallMath;
			ScriptWriter << OptionQueryFunction;
			ScriptWriter << EX_IntConst;
			ScriptWriter << int32{!OptionTemp && Operand.bNeedsValidate};
			if (UnwrappedDestination)
			{
				EmitLocal(UnwrappedDestination);
			}
			if (OptionTemp)
			{
				EmitLocal(OptionTemp);
			}
			else
			{
				ArgResult = EmitNonProxyOptionOperand(Operand);
			}
			ScriptWriter << EX_EndFunctionParms;
		});
		if (ArgResult == EEmitResult::HasError || FailResult == EEmitResult::HasError)
		{
			return EEmitResult::HasError;
		}
		return EEmitResult::HasNoReturn;
	}

	if (ResultDestination != (FProperty*)EResultDestination::None)
	{
		return EEmitResult::HasNoReturn;
	}

	const CExpressionBase* Left = nullptr;
	const CExpressionBase* Right = nullptr;
	bool bTypedEquality = false;
	UFunction* PredicateFunction = FindComparisonPredicateFunction(*Expr, CalleeFunction, Left, Right, bTypedEquality);
	if (!PredicateFunction)
	{
		return EEmitResult::HasNoReturn;
	}

	bOutHandled = true;
	FProperty* SavedLeftLocal = nullptr;
	if (bTypedEquality)
	{
		SavedLeftLocal = CreateLocalTemp(VarNameExprResult, Left->GetResultType(*Program), Left);
		if (EmitExpression_Internal(Left, SavedLeftLocal) == EEmitResult::HasError)
		{
			return EEmitResult::HasError;
		}
	}

	// Mark the statement boundary immediately before `EX_JumpIfNot` so statements hoisted out of `Left` or `Right`
	// run ahead of the branch (and after `SavedLeftLocal` for typed `=` / `<>`), never inside `EX_CallMath` parameters.
	ScriptWriter.MarkInsertLocation(Expr);
	EEmitResult LeftResult = EEmitResult::HasNoReturn;
	EEmitResult RightResult = EEmitResult::HasNoReturn;
	const EEmitResult FailResult = EmitConditionalFail(Expr, [this, PredicateFunction, SavedLeftLocal, Left, Right, &LeftResult, &RightResult]
	{
		ScriptWriter << EX_CallMath;
		ScriptWriter << PredicateFunction;
		if (SavedLeftLocal)
		{
			EmitLocal(SavedLeftLocal);
		}
		else
		{
			LeftResult = EmitExpression_Internal(Left, (FProperty*)EResultDestination::Stack);
		}
		if (LeftResult != EEmitResult::HasError)
		{
			RightResult = EmitExpression_Internal(Right, (FProperty*)EResultDestination::Stack);
		}
		ScriptWriter << EX_EndFunctionParms;
	});
	if (LeftResult == EEmitResult::HasError || RightResult == EEmitResult::HasError || FailResult == EEmitResult::HasError)
	{
		return EEmitResult::HasError;
	}
	return EEmitResult::HasNoReturn;
}

AUTORTFM_DISABLE static UFunction* FindTypedEqualityFunction(
	const uLang::CSemanticProgram& Program,
	const uLang::CExprInvocation& Expr,
	const uLang::CFunction& FunctionToInvoke,
	const uLang::CEnumeration*& OutEnumeration)
{
	using namespace uLang;
	OutEnumeration = nullptr;
	const bool bEqual = &FunctionToInvoke == Program._ComparableEqualOp;
	if (!bEqual && &FunctionToInvoke != Program._ComparableNotEqualOp)
	{
		return nullptr;
	}

	const TSPtr<CExpressionBase>& Argument = Expr.GetArgument();
	if (Argument->GetNodeType() != EAstNodeType::Invoke_MakeTuple)
	{
		return nullptr;
	}
	const CExprMakeTuple& Arguments = static_cast<const CExprMakeTuple&>(*Argument);
	if (Arguments.SubExprNum() != 2)
	{
		return nullptr;
	}
	const CExpressionBase& Left = *Arguments.GetSubExprs()[0];
	const CExpressionBase& Right = *Arguments.GetSubExprs()[1];
	if (Left.GetNodeType() != EAstNodeType::Ir_ConvertToDynamic || Right.GetNodeType() != EAstNodeType::Ir_ConvertToDynamic)
	{
		return nullptr;
	}

	auto&& GetUnwrappedType = [&Program](const CExpressionBase& Operand) -> const CNormalType&
	{
		const CTypeBase* Type = static_cast<const CIrConvertToDynamic&>(Operand).Operand()->GetResultType(Program);
		return SemanticTypeUtils::Canonicalize(*Type).GetNormalType();
	};
	const CNormalType& LeftType = GetUnwrappedType(Left);
	const CNormalType& RightType = GetUnwrappedType(Right);
	const ETypeKind Kind = LeftType.GetKind();
	if (Kind != RightType.GetKind())
	{
		return nullptr;
	}

	if (Kind == ETypeKind::Float)
	{
		return USolarisMathLibrary_Float::StaticClass()->FindFunctionByName(bEqual ? GET_FUNCTION_NAME_CHECKED(USolarisMathLibrary_Float, Equal) : GET_FUNCTION_NAME_CHECKED(USolarisMathLibrary_Float, NotEqual));
	}
	if (Kind == ETypeKind::Int)
	{
		return USolarisMathLibrary_Int::StaticClass()->FindFunctionByName(bEqual ? GET_FUNCTION_NAME_CHECKED(USolarisMathLibrary_Int, Equal) : GET_FUNCTION_NAME_CHECKED(USolarisMathLibrary_Int, NotEqual));
	}
	if (Kind == ETypeKind::Enumeration && &LeftType == &RightType)
	{
		OutEnumeration = &LeftType.AsChecked<CEnumeration>();
		return USolarisMathLibrary_Enum::StaticClass()->FindFunctionByName(bEqual ? GET_FUNCTION_NAME_CHECKED(USolarisMathLibrary_Enum, Equal) : GET_FUNCTION_NAME_CHECKED(USolarisMathLibrary_Enum, NotEqual));
	}
	return nullptr;
}

UFunction* FCodeGenerator::FindIntrinsicUnrealFunction(
	const uLang::CExprInvocation* Expr,
	const uLang::CExpressionBase* ContextExpr,
	const uLang::CFunction* FunctionToInvoke)
{
	const uLang::CTypeBase* FirstArgumentType = nullptr;

	if(ContextExpr)
	{
		FirstArgumentType = ContextExpr->GetResultType(*Program);
	}
	else
	{
		const uLang::TSPtr<uLang::CExpressionBase>& Argument = Expr->GetArgument();
		const uLang::CTypeBase* ArgumentType = Argument->GetResultType(*Program);
		if (const uLang::CTupleType* ArgumentTupleType = ArgumentType->GetNormalType().AsNullable<uLang::CTupleType>())
		{
			if(ArgumentTupleType->Num() > 0)
			{
				FirstArgumentType = (*ArgumentTupleType)[0];
			}
		}
		else
		{
			FirstArgumentType = ArgumentType;
		}
	}
	if (FirstArgumentType)
	{
		FirstArgumentType = &uLang::SemanticTypeUtils::Canonicalize(*FirstArgumentType);
	}

	if (IsPersistentVarWeakMapCall(FunctionToInvoke, Expr))
	{
		UFunction* FunctionToCall = USolarisWeakMapLibrary::StaticClass()->FindFunctionByName(GET_FUNCTION_NAME_CHECKED(USolarisWeakMapLibrary, PersistentVarCall));
		check(FunctionToCall);
		return FunctionToCall;
	}
	UFunction* FunctionToCall = IntrinsicSemanticToUnrealFunctionMap.LookupSemanticUnrealFunction(
		FunctionToInvoke,
		FirstArgumentType);
	if (!FunctionToCall)
	{
		AppendGlitch(Expr,
			uLang::EDiagnostic::ErrAssembler_Internal,
			uLang::CUTF8String("Intrinsic implementation missing for `%s`.", FunctionToInvoke->GetScopePath().AsCString()));
	}
	return FunctionToCall;
}

AUTORTFM_DISABLE static int32 CountIntrinsicInputParameters(const UFunction* Function)
{
	int32 NumInputs = 0;
	for (TFieldIterator<FProperty> It(Function); It; ++It)
	{
		if (It->HasAnyPropertyFlags(CPF_Parm) && !It->HasAnyPropertyFlags(CPF_ReturnParm))
		{
			++NumInputs;
		}
	}
	return NumInputs;
}

FCodeGenerator::EEmitResult FCodeGenerator::EmitInvocationIntrinsic(
	const uLang::CExprInvocation* Expr,
	const uLang::CExpressionBase* ContextExpr,
	const uLang::CFunction* FunctionToInvoke,
	UFunction* KnownFunction)
{
	const uLang::CEnumeration* EqualityEnumeration = nullptr;
	UFunction* TypedEqualityFunction = KnownFunction ? nullptr : FindTypedEqualityFunction(*Program, *Expr, *FunctionToInvoke, EqualityEnumeration);
	UFunction* FunctionToCall = KnownFunction ? KnownFunction : (TypedEqualityFunction ? TypedEqualityFunction : FindIntrinsicUnrealFunction(Expr, ContextExpr, FunctionToInvoke));
	if (!FunctionToCall)
	{
		return EEmitResult::HasError;
	}
	const bool bMathCall = FunctionToCall->HasAllFunctionFlags(FUNC_Static | FUNC_Final | FUNC_Native)
		&& !FunctionToCall->HasAnyFunctionFlags(FUNC_BlueprintAuthorityOnly | FUNC_BlueprintCosmetic | FUNC_NetFuncFlags);
	if (!ULANG_ENSURE(bMathCall))
	{
		AppendGlitch(Expr,
			uLang::EDiagnostic::ErrAssembler_Internal,
			uLang::CUTF8String("Intrinsic call (`%s`) is an unsupported call type.", FunctionToInvoke->GetScopePath().AsCString()));
		return EEmitResult::HasError;
	}

	bool bEmitClassVarProxyCall{};
	{
		FClassVarAccessExpressions::FAccess* AccessInfo = ClassVarAccessExpressions.CallProxy.Find(Expr);
		bEmitClassVarProxyCall = AccessInfo && !AccessInfo->bIsWrite;
	}

	if (bEmitClassVarProxyCall)
	{
		EmitClassVarProxyDestroyBegin(EClassVarProxyDestroy::ForwardResultToCaller);
		EmitClassVarProxyCallBegin(EClassVarProxyCall::Getter);
	}

	// Set when the removal goes through a var's remover
	FProperty* RemoverReferenceProperty = nullptr;
	{
		ScriptWriter << EX_CallMath;
		ScriptWriter << FunctionToCall;
	
		// For intrinsic functions called with <ContextExpr>.method(), emit ContextExpr as the implicit first argument.
		if (ContextExpr)
		{
			if (EmitExpression_Internal(ContextExpr, (FProperty*)EResultDestination::Stack) == EEmitResult::HasError)
			{
				return EEmitResult::HasError;
			}
		}

		// Emit the user-provided arguments.
		if (FunctionToInvoke == Program->_FitsInPlayerMap)
		{
			// Emit argument to a local so `FitsInPlayerMap` intrinsic can inspect `FProperty*`.
			FProperty* ArgumentProperty = CreateLocalTemp(VarNameExprResult, Expr->GetResultType(*Program), Expr);
			EmitLocal(ArgumentProperty);

			FScopedScriptLayer TempLayer(ScriptWriter);
			if (EmitExpression_Internal(Expr->GetArgument(), ArgumentProperty) == EEmitResult::HasError)
			{
				return EEmitResult::HasError;
			}
		}
		else if (FunctionToInvoke == Program->_InitializerSelf)
		{
			// Self, like the VerseVM's InitializerSelf op. The analyzer already checked the type argument against it.
			EmitSelf();
		}
		else if (TypedEqualityFunction)
		{
			if (EqualityEnumeration)
			{
				const FSolarisEnumerationBindingData* BindingData = ClassDatabase.FindBindingDataForEnum(EqualityEnumeration);
				ULANG_ASSERT(BindingData);
				ScriptWriter << EX_ObjectConst;
				ScriptWriter << BindingData->UEObject;
			}

			const uLang::CExprMakeTuple& Arguments = static_cast<const uLang::CExprMakeTuple&>(*Expr->GetArgument());
			const uLang::CExpressionBase* Left = static_cast<const uLang::CIrConvertToDynamic&>(*Arguments.GetSubExprs()[0]).Operand();
			const uLang::CExpressionBase* Right = static_cast<const uLang::CIrConvertToDynamic&>(*Arguments.GetSubExprs()[1]).Operand();

			// The left operand is read into a local first: statements hoisted out of the right operand run ahead of
			// this call, and would otherwise run before the left operand is read.
			if (EmitExpressionToLocal(&FCodeGenerator::EmitExpression_Internal, Left, (FProperty*)EResultDestination::Stack) == EEmitResult::HasError)
			{
				return EEmitResult::HasError;
			}
			if (EmitExpression_Internal(Right, (FProperty*)EResultDestination::Stack) == EEmitResult::HasError)
			{
				return EEmitResult::HasError;
			}
		}
		else if (EmitInvocationIntrinsicArguments(Expr, CountIntrinsicInputParameters(FunctionToCall) - (ContextExpr ? 1 : 0), &RemoverReferenceProperty) == EEmitResult::HasError)
		{
			return EEmitResult::HasError;
		}

		ScriptWriter << EX_EndFunctionParms;
	}
	if (bEmitClassVarProxyCall)
	{
		EmitClassVarProxyCallEnd();
		EmitClassVarProxyDestroyEnd();
	}
	if (RemoverReferenceProperty)
	{
		// The remover already ran (USolarisMapLibrary::Remove): fail if a <decides> remover failed, then destroy its proxy
		EmitClassVarProxyConditionalFail(Expr, RemoverReferenceProperty);
		EmitClassVarProxyDestroy(EClassVarProxyDestroy::IgnoreResult, [this, RemoverReferenceProperty] {
			EmitLocal(RemoverReferenceProperty);
		});
	}

	// Tell caller if there must be an initialized destination property
	return EEmitResult::HasNoReturn;
}

AUTORTFM_DISABLE static bool IsPersistentVarIdentifierData(const uLang::CExprIdentifierData& IdentifierData)
{
	using namespace uLang;
	if (!IdentifierData._DataDefinition.IsModuleScopedVar())
	{
		return false;
	}
	const CPointerType& PointerType = IdentifierData._DataDefinition.GetType()->GetNormalType().AsChecked<CPointerType>();
	const CMapType& MapType = PointerType.PositiveValueType()->GetNormalType().AsChecked<CMapType>();
	ULANG_ASSERT(MapType.IsWeak());
	const CClass& KeyClassType = MapType.GetKeyType()->GetNormalType().AsChecked<CClass>();
	if (!KeyClassType.IsPersistent())
	{
		return false;
	}
	return true;
}

AUTORTFM_DISABLE static const uLang::CExprIdentifierData* GetPersistentVarRefIdentifierData(const uLang::CExpressionBase& Expression)
{
	using namespace uLang;
	if (Expression.GetNodeType() != EAstNodeType::Invoke_PointerToReference)
	{
		return nullptr;
	}
	auto& PointerToReference = static_cast<const CExprPointerToReference&>(Expression);
	if (PointerToReference.Operand()->GetNodeType() != EAstNodeType::Identifier_Data)
	{
		return nullptr;
	}
	auto& IdentifierData = static_cast<const CExprIdentifierData&>(*PointerToReference.Operand());
	if (!IsPersistentVarIdentifierData(IdentifierData))
	{
		return nullptr;
	}
	return &IdentifierData;
}

bool FCodeGenerator::IsPersistentVarWeakMapCall(const uLang::CFunction* Function, const uLang::CExprInvocation* Invocation) const
{
	using namespace uLang;
	if (Function != Program->_WeakMapCallOp)
	{
		return false;
	}
	const TSPtr<CExpressionBase>& Argument = Invocation->GetArgument();
	ULANG_ASSERT(Argument->GetNodeType() == EAstNodeType::Invoke_MakeTuple);
	auto& MakeTuple = static_cast<const CExprMakeTuple&>(*Argument);
	ULANG_ASSERT(MakeTuple.SubExprNum() == 2);
	const TSPtr<CExpressionBase>& SubExpr = MakeTuple.GetSubExprs()[0];
	if (SubExpr->GetNodeType() != EAstNodeType::Invoke_ReferenceToValue)
	{
		return false;
	}
	auto& ReferenceToValue = static_cast<const CExprReferenceToValue&>(*SubExpr);
	return static_cast<bool>(GetPersistentVarRefIdentifierData(*ReferenceToValue.Operand()));
}

bool FCodeGenerator::IsMapRefCall(const uLang::CExpressionBase& Expression) const
{
	using namespace uLang;
	if (Expression.GetNodeType() != EAstNodeType::Invoke_Invocation)
	{
		return false;
	}
	auto& Invocation = static_cast<const CExprInvocation&>(Expression);
	if (Invocation.GetCallee()->GetNodeType() != EAstNodeType::Identifier_Function)
	{
		return false;
	}
	auto& CalleeIdentifierFunction = static_cast<const CExprIdentifierFunction&>(*Invocation.GetCallee());
	const CFunction& CalleeFunction = CalleeIdentifierFunction._Function;
	if (&CalleeFunction == Program->_WeakMapRefCallOp0)
	{
		return true;
	}
	if (&CalleeFunction == Program->_MapRefCallOp)
	{
		return true;
	}
	return false;
}

const uLang::CExpressionBase* FCodeGenerator::GetLValueStruct(const uLang::CExprIdentifierData& Member)
{
	using namespace uLang;
	const CExpressionBase* Context = Member.Context().Get();
	if (!Context || !MaybeFindPropertyForDataDef(Member._DataDefinition))
	{
		return nullptr;
	}
	const CNormalType& ContextType = Context->GetResultType(*Program)->GetNormalType().GetReferenceValueType()->GetNormalType();
	const CClass* ContextClass = ContextType.AsNullable<CClass>();
	return ContextClass && ContextClass->IsStruct() ? Context : nullptr;
}

bool FCodeGenerator::IsLValueInContainer(const uLang::CExpressionBase& LValue)
{
	using namespace uLang;
	const CExpressionBase& Location = RemoveReferenceConversions(LValue);
	if (AsNullable<CIrDataOfDynamic>(&Location))
	{
		return true;
	}
	const CExprInvocation* Subscript = AsSubscriptCall(&Location, *Program);
	if (Subscript && Subscript->GetResultType(*Program)->GetNormalType().IsA<CReferenceType>())
	{
		return true;
	}
	const CExprIdentifierData* Member = AsNullable<CExprIdentifierData>(&Location);
	const CExpressionBase* Struct = Member ? GetLValueStruct(*Member) : nullptr;
	return Struct && IsLValueInContainer(*Struct);
}

// A step's container or struct is referred to by a local of its own, which the step's reference points back at
// (FReferencePropertyValue::Parent).
FProperty* FCodeGenerator::CreateReferenceTemp(const uLang::CExpressionBase* LValue)
{
	const uLang::CTypeBase* ValueType = LValue->GetResultType(*Program)->GetNormalType().GetReferenceValueType();
	return CreateLocalTemp(VarNameLeftHandSide, &Program->GetOrCreateReferenceType(ValueType, ValueType), LValue);
}

FCodeGenerator::EEmitResult FCodeGenerator::EmitLValueReference(const uLang::CExpressionBase* LValue, bool bDeferAccessors, FProperty*& OutReferenceProperty)
{
	using namespace uLang;
	OutReferenceProperty = nullptr;

	if (const CExprPointerToReference* PointerToReference = AsNullable<CExprPointerToReference>(LValue))
	{
		return EmitLValueReference(PointerToReference->Operand().Get(), bDeferAccessors, OutReferenceProperty);
	}
	if (const CExprReferenceToValue* ReferenceToValue = AsNullable<CExprReferenceToValue>(LValue))
	{
		return EmitLValueReference(ReferenceToValue->Operand().Get(), bDeferAccessors, OutReferenceProperty);
	}
	if (const CIrDataOfDynamic* DataOfDynamic = AsNullable<CIrDataOfDynamic>(LValue))
	{
		// The data of a boxed value is in the box's storage: a step from the box's reference.
		FProperty* BoxReferenceProperty;
		if (EmitLValueReference(DataOfDynamic->Operand().Get(), /*bDeferAccessors*/ false, BoxReferenceProperty) == EEmitResult::HasError)
		{
			return EEmitResult::HasError;
		}
		OutReferenceProperty = CreateReferenceTemp(LValue);
		return EmitDataOfDynamicLValueReference(OutReferenceProperty, *DataOfDynamic, BoxReferenceProperty);
	}
	const CExprIdentifierData* Member = AsNullable<CExprIdentifierData>(LValue);
	if (const CExpressionBase* Struct = Member ? GetLValueStruct(*Member) : nullptr)
	{
		// A member of a struct is in the struct's storage: a step from the struct's reference, which only names the
		// member to a proxy that is not made yet.
		FProperty* StructReferenceProperty;
		if (EmitLValueReference(Struct, bDeferAccessors, StructReferenceProperty) == EEmitResult::HasError)
		{
			return EEmitResult::HasError;
		}
		OutReferenceProperty = CreateReferenceTemp(LValue);
		return EmitStructFieldLValueReference(OutReferenceProperty, *Member, StructReferenceProperty);
	}
	// A subscript yielding a reference is a step from the container, after the container's own steps; one yielding a
	// value copies the element out.
	const CExprInvocation* Subscript = AsSubscriptCall(LValue, *Program);
	if (Subscript && Subscript->GetResultType(*Program)->GetNormalType().IsA<CReferenceType>())
	{
		const CExpressionBase* Container = static_cast<const CExprMakeTuple&>(*Subscript->GetArgument()).GetSubExprs()[0].Get();
		FProperty* ContainerReferenceProperty;
		if (EmitLValueReference(Container, /*bDeferAccessors*/ false, ContainerReferenceProperty) == EEmitResult::HasError)
		{
			return EEmitResult::HasError;
		}
		OutReferenceProperty = CreateReferenceTemp(LValue);
		return EmitSubscriptLValueReference(OutReferenceProperty, *Subscript, ContainerReferenceProperty);
	}

	// The root: a var. A field of an object (of `Self` without a context) is a reference into the object, which keeps
	// the object alive while the right side is suspended. Any other var, a local or a module var, is referred to by
	// its location.
	OutReferenceProperty = CreateReferenceTemp(LValue);
	if (Member && IsClassField(Member->_DataDefinition))
	{
		return EmitClassFieldLValueReference(OutReferenceProperty, *Member, bDeferAccessors);
	}
	UFunction* AddressofFunction = USolarisUtilLibrary::StaticClass()->FindFunctionByName(GET_FUNCTION_NAME_CHECKED(USolarisUtilLibrary, Addressof));
	ULANG_ASSERT(AddressofFunction);
	ScriptWriter.MarkInsertLocation();
	EmitLetLocal(OutReferenceProperty);
	ScriptWriter << EX_CallMath;
	ScriptWriter << AddressofFunction;
	if (EmitExpression_Internal(LValue, (FProperty*)EResultDestination::Stack) == EEmitResult::HasError)
	{
		return EEmitResult::HasError;
	}
	ScriptWriter << EX_EndFunctionParms;
	return EEmitResult::HasNoReturn;
}

FCodeGenerator::EEmitResult FCodeGenerator::EmitSubscriptLValueReference(FProperty* ReferenceProperty, const uLang::CExprInvocation& Subscript, FProperty* ContainerReferenceProperty, FProperty* InsertKeyProperty)
{
	using namespace uLang;
	const CExprIdentifierFunction& Callee = static_cast<const CExprIdentifierFunction&>(*Subscript.GetCallee());
	const CExprMakeTuple& Arguments = static_cast<const CExprMakeTuple&>(*Subscript.GetArgument());

	// Evaluate `ReferenceProperty := Subscript(Container, Key)`, where the container is its reference, which the
	// intrinsic extends. Given the key's local, the subscript is a map's and inserts a missing entry. A persistent var's
	// weak map is subscripted by its own intrinsics, which take the var's paths first.
	const CExprIdentifierData* PersistentVarData = GetPersistentVarRefIdentifierData(*Arguments.GetSubExprs()[0]);
	UFunction* Function;
	if (InsertKeyProperty)
	{
		Function = PersistentVarData
			? USolarisWeakMapLibrary::StaticClass()->FindFunctionByName(GET_FUNCTION_NAME_CHECKED(USolarisWeakMapLibrary, CompletelyAssignedPersistentVarRefCall))
			: USolarisWeakMapLibrary::StaticClass()->FindFunctionByName(GET_FUNCTION_NAME_CHECKED(USolarisWeakMapLibrary, CompletelyAssignedRefCall));
	}
	else
	{
		Function = PersistentVarData
			? USolarisWeakMapLibrary::StaticClass()->FindFunctionByName(GET_FUNCTION_NAME_CHECKED(USolarisWeakMapLibrary, PersistentVarRefCall))
			: FindIntrinsicUnrealFunction(&Subscript, Callee.Context().Get(), &Callee._Function);
	}
	if (!Function)
	{
		return EEmitResult::HasError;
	}
	ScriptWriter.MarkInsertLocation();
	EmitLetLocal(ReferenceProperty);
	ScriptWriter << EX_CallMath;
	ScriptWriter << Function;
	if (PersistentVarData)
	{
		EmitStringConst(PersistentVarData->_DataDefinition.GetScopePath('/', CScope::EPathMode::Default));
		EmitStringConst(PersistentVarData->_DataDefinition.GetScopePath('/', CScope::EPathMode::PackageRelative));
	}
	EmitLocal(ContainerReferenceProperty);
	if (InsertKeyProperty)
	{
		EmitLocal(InsertKeyProperty);
	}
	else if (EmitExpression_Internal(Arguments.GetSubExprs()[1].Get(), (FProperty*)EResultDestination::Stack) == EEmitResult::HasError)
	{
		return EEmitResult::HasError;
	}
	ScriptWriter << EX_EndFunctionParms;

	if (InsertKeyProperty || !Subscript.CanFail(Package))
	{
		return EEmitResult::HasNoReturn;
	}
	// An absent element fails, as when the subscript is emitted on its own.
	const EEmitResult FailResult = EmitConditionalFail(&Subscript, [this, ReferenceProperty]
	{
		EmitIsReferenceValid(ReferenceProperty);
	});
	return FailResult == EEmitResult::HasError ? EEmitResult::HasError : EEmitResult::HasNoReturn;
}

FCodeGenerator::EEmitResult FCodeGenerator::EmitClassFieldLValueReference(FProperty* ReferenceProperty, const uLang::CExprIdentifierData& Field, bool bDeferAccessors, FProperty* ObjectProperty)
{
	UFunction* RefClassFieldFunction = USolarisUtilLibrary::StaticClass()->FindFunctionByName(GET_FUNCTION_NAME_CHECKED(USolarisUtilLibrary, RefClassField));
	// A field of a type that can have accessors, or of an interface, which an implementing class may give accessors, is
	// looked up by name in the object's class, and has no property when it is known to have accessors, so the property
	// of its type stands in. Any other field has no name to look up.
	FProperty* FieldProperty = MaybeFindPropertyForDataDef(Field._DataDefinition);
	const FClassVarAccessExpressions::FAccess* ProxyInfo = ClassVarAccessExpressions.MakeProxy.Find(&Field);
	ULANG_ASSERT(RefClassFieldFunction && (ProxyInfo || FieldProperty));
	const FName Name = ProxyInfo
		? Verse::Names::VersePropToUEFName(Field._DataDefinition.AsNameStringView(), uLang::GetCrcNameString(Field._DataDefinition))
		: FName();

	EClassVarAccessorKind AccessorKind = EClassVarAccessorKind::Getter;
	if (ProxyInfo && ProxyInfo->bIsWrite)
	{
		AccessorKind = ProxyInfo->bIsRemove ? EClassVarAccessorKind::Remover : EClassVarAccessorKind::Setter;
	}

	// Evaluate `ReferenceProperty := RefClassField(Object, Name, Field, AccessorKind, bDeferAccessors, bPredictsVar)`.
	ScriptWriter.MarkInsertLocation();
	EmitLetLocal(ReferenceProperty);
	ScriptWriter << EX_CallMath;
	ScriptWriter << RefClassFieldFunction;
	if (ObjectProperty)
	{
		EmitLocal(ObjectProperty);
	}
	else if (!Field.Context())
	{
		EmitSelf();
	}
	else if (EmitExpression_Internal(Field.Context().Get(), (FProperty*)EResultDestination::Stack) == EEmitResult::HasError)
	{
		return EEmitResult::HasError;
	}
	ScriptWriter << EX_NameConst;
	ScriptWriter << Name;
	ScriptWriter << EX_PropertyConst;
	if (FieldProperty)
	{
		ScriptWriter << FieldProperty;
	}
	else
	{
		ScriptWriter << FindOrAddFPropertyForRuntimeType(Field.GetResultType(*Program), &Field);
	}
	ScriptWriter << EX_IntConst;
	ScriptWriter << static_cast<int32>(AccessorKind);
	ScriptWriter << EX_IntConst;
	ScriptWriter << int32{bDeferAccessors};
	ScriptWriter << EX_IntConst;
	ScriptWriter << int32{Field._DataDefinition.HasPredictsAttribute()};
	ScriptWriter << EX_EndFunctionParms;
	return EEmitResult::HasNoReturn;
}

FCodeGenerator::EEmitResult FCodeGenerator::EmitStructFieldLValueReference(FProperty* ReferenceProperty, const uLang::CExprIdentifierData& Member, FProperty* ContainerReferenceProperty)
{
	FProperty* MemberProperty = MaybeFindPropertyForDataDef(Member._DataDefinition);
	ULANG_ASSERT(MemberProperty);
	UFunction* RefStructFieldFunction = USolarisUtilLibrary::StaticClass()->FindFunctionByName(GET_FUNCTION_NAME_CHECKED(USolarisUtilLibrary, RefStructField));
	ULANG_ASSERT(RefStructFieldFunction);

	// Evaluate `ReferenceProperty := RefStructField(ContainerReferenceProperty, Member)`.
	ULANG_ASSERT(ContainerReferenceProperty);
	ScriptWriter.MarkInsertLocation();
	EmitLetLocal(ReferenceProperty);
	ScriptWriter << EX_CallMath;
	ScriptWriter << RefStructFieldFunction;
	EmitLocal(ContainerReferenceProperty);
	ScriptWriter << EX_NameConst;
	ScriptWriter << FName{Member._DataDefinition.GetName().AsCString()};
	ScriptWriter << EX_PropertyConst;
	ScriptWriter << MemberProperty;
	ScriptWriter << EX_EndFunctionParms;
	return EEmitResult::HasNoReturn;
}

FCodeGenerator::EEmitResult FCodeGenerator::EmitDataOfDynamicLValueReference(FProperty* ReferenceProperty, const uLang::CIrDataOfDynamic& DataOfDynamic, FProperty* BoxReferenceProperty)
{
	UFunction* Function = UVerseDynamicallyTypedValueLibrary::StaticClass()->FindFunctionByName(GET_FUNCTION_NAME_CHECKED(UVerseDynamicallyTypedValueLibrary, RefDataOfDynamicallyTypedValue));
	ULANG_ASSERT(Function);
	const uLang::CTypeBase* PositiveValueType = DataOfDynamic.IrGetResultType()->GetNormalType().AsChecked<uLang::CReferenceType>().PositiveValueType();

	// Evaluate `ReferenceProperty := RefDataOfDynamicallyTypedValue(RuntimeType, BoxReferenceProperty, Property)`.
	ULANG_ASSERT(BoxReferenceProperty);
	ScriptWriter.MarkInsertLocation();
	EmitLetLocal(ReferenceProperty);
	ScriptWriter << EX_CallMath;
	ScriptWriter << Function;
	EmitRuntimeType(PositiveValueType, &DataOfDynamic);
	EmitLocal(BoxReferenceProperty);
	ScriptWriter << EX_PropertyConst;
	ScriptWriter << FindOrAddFPropertyForRuntimeType(PositiveValueType, &DataOfDynamic);
	ScriptWriter << EX_EndFunctionParms;
	return EEmitResult::HasNoReturn;
}

void FCodeGenerator::EmitClassVarProxyCallBegin(EClassVarProxyCall Flags)
{
	UFunction* const GetterFunc = USolarisUtilLibrary::StaticClass()->FindFunctionByName(
		GET_FUNCTION_NAME_CHECKED(USolarisUtilLibrary, CallClassVarProxyGetter)
	);
	UFunction* const SetterFunc = USolarisUtilLibrary::StaticClass()->FindFunctionByName(
		GET_FUNCTION_NAME_CHECKED(USolarisUtilLibrary, CallClassVarProxySetter)
	);
	ULANG_ASSERT(GetterFunc && SetterFunc);
	ScriptWriter << EX_CallMath;
	switch (Flags)
	{
	case EClassVarProxyCall::Getter:
		ScriptWriter << GetterFunc;
		break;
	case EClassVarProxyCall::Setter:
		ScriptWriter << SetterFunc;
		break;
	}
}

void FCodeGenerator::EmitClassVarProxyCallEnd()
{
	ScriptWriter << EX_EndFunctionParms;
}

void FCodeGenerator::EmitClassVarProxyDestroyBegin(EClassVarProxyDestroy Flags)
{
	UFunction* const Func = USolarisUtilLibrary::StaticClass()->FindFunctionByName(
		GET_FUNCTION_NAME_CHECKED(USolarisUtilLibrary, DestroyClassVarProxy)
	);
	ULANG_ASSERT(Func);
	ScriptWriter << EX_CallMath;
	ScriptWriter << Func;
	ScriptWriter << EX_IntConst;
	ScriptWriter << int{Flags == EClassVarProxyDestroy::ForwardResultToCaller};
}

void FCodeGenerator::EmitClassVarProxyDestroyEnd()
{
	ScriptWriter << EX_EndFunctionParms;
}

void FCodeGenerator::EmitClassVarProxyConditionalFail(const uLang::CExpressionBase* Expr, FProperty* ResultDestination)
{
	if (!ScriptWriter.IsInFailureContext())
	{
		return;
	}

	EmitConditionalFail(Expr, [this, ResultDestination]{
		UFunction* const Func = USolarisUtilLibrary::StaticClass()->FindFunctionByName(
			GET_FUNCTION_NAME_CHECKED(USolarisUtilLibrary, DidClassVarProxyCallSucceed)
		);
		ULANG_ASSERT(Func);
		ScriptWriter << EX_CallMath;
		ScriptWriter << Func;
		EmitLocal(ResultDestination);
		ScriptWriter << EX_EndFunctionParms;
	});
}

void FCodeGenerator::EmitClassVarProxyDestroy(EClassVarProxyDestroy Flags, TFunction<void()> Emit)
{
	EmitClassVarProxyDestroyBegin(Flags);
	Emit();
	EmitClassVarProxyDestroyEnd();
}

FProperty* FCodeGenerator::FindOrAddFPropertyForRuntimeType(const uLang::CTypeBase* Type, const uLang::CAstNode* Locus)
{
	Type = &uLang::SemanticTypeUtils::Canonicalize(*Type);
	const uLang::CUTF8String& PropName = Verse::Private::GenerateQualifiedFNameStringFromType(Type);
	if (FProperty** FoundType = SharedRuntimeTypeProperties.Find(PropName))
	{
		return *FoundType;
	}
	FProperty* AddedType = SharedRuntimeTypeProperties.Add(
		PropName,
		ClassDatabase.GeneratePropertyFromType(PropName, PropName, Type, CPF_None, TargetContext.Struct, Locus)
	);
	AppendProperty(TargetContext, AddedType);
	return AddedType;
}

FCodeGenerator::EEmitResult FCodeGenerator::EmitClassVarProxyCreate(
	const uLang::CExprIdentifierData* Expr,
	FProperty* VarProp,
	FProperty* ResultDestination,
	const bool bIsWrite)
{
	{
		UFunction* const MakeProxy = USolarisUtilLibrary::StaticClass()->FindFunctionByName(
			GET_FUNCTION_NAME_CHECKED(USolarisUtilLibrary, MakeClassVarProxy)
		);
		ULANG_ASSERT(MakeProxy);
		ScriptWriter << EX_CallMath;
		ScriptWriter << MakeProxy;
		ScriptWriter << EX_IntConst;
		ScriptWriter << int{bIsWrite};
	}

	if (auto Err = Checked(EmitClassVarOperands(Expr, VarProp)))
	{
		return Err;
	}
	ScriptWriter << EX_EndFunctionParms;
	return EEmitResult::HasNoReturn;
}

FCodeGenerator::EEmitResult FCodeGenerator::EmitClassVarOperands(const uLang::CExprIdentifierData* Expr, FProperty* VarProp)
{
	if (Expr->Context())
	{
		if (auto Err = Checked(EmitExpression_Internal(Expr->Context(), (FProperty*)EResultDestination::Stack)))
		{
			return Err;
		}
	}
	else
	{
		EmitSelf();
	}

	ScriptWriter << EX_NameConst;
	ScriptWriter << Verse::Names::VersePropToUEFName(Expr->_DataDefinition.AsNameStringView(), uLang::GetCrcNameString(Expr->_DataDefinition));

	ScriptWriter << EX_PropertyConst;
	if (VarProp)
	{
		ScriptWriter << VarProp;
	}
	else
	{
		ScriptWriter << FindOrAddFPropertyForRuntimeType(Expr->GetResultType(*Program), Expr);
	}

	return EEmitResult::HasNoReturn;
}

FCodeGenerator::EEmitResult FCodeGenerator::EmitClassVarRead(const uLang::CExprIdentifierData* Expr, FProperty* VarProp, FProperty* ResultDestination)
{
	// A stack result goes through a temp local, as the proxy sequence does, so consumers see the same operand shape.
	FScopedScriptLayer TempLayer;
	if (ResultDestination == (FProperty*)EResultDestination::Stack)
	{
		ResultDestination = CreateLocalTemp(VarNameExprResultStack, Expr->GetResultType(*Program), Expr);
		EmitLocal(ResultDestination);
		TempLayer = FScopedScriptLayer(ScriptWriter);
		EmitLetLocal(ResultDestination);
	}

	UFunction* const ReadClassVar = USolarisUtilLibrary::StaticClass()->FindFunctionByName(
		GET_FUNCTION_NAME_CHECKED(USolarisUtilLibrary, ReadClassVar)
	);
	ULANG_ASSERT(ReadClassVar);
	ScriptWriter << EX_CallMath;
	ScriptWriter << ReadClassVar;

	if (auto Err = Checked(EmitClassVarOperands(Expr, VarProp)))
	{
		return Err;
	}
	ScriptWriter << EX_EndFunctionParms;
	return EEmitResult::HasNoReturn;
}

const uLang::CExprIdentifierData* FCodeGenerator::FindFusedClassVarSetTarget(const uLang::CExprSet& SetExpr)
{
	using namespace uLang;

	const CExpressionBase* Operand = SetExpr.Operand();
	if (const CExprPointerToReference* PointerToReference = AsNullable<CExprPointerToReference>(Operand))
	{
		Operand = PointerToReference->Operand();
	}
	const CExprIdentifierData* Field = AsNullable<CExprIdentifierData>(Operand);
	if (!Field)
	{
		return nullptr;
	}

	// The field itself is both the proxy node and the call node, so the proxy would be created, invoked, and destroyed
	// within this assignment. Outside a failure context no success check follows either.
	FClassVarAccessExpressions::FAccess* MakeInfo = ClassVarAccessExpressions.MakeProxy.Find(Field);
	FClassVarAccessExpressions::FAccess* CallInfo = ClassVarAccessExpressions.CallProxy.Find(SetExpr.Operand());
	if (!MakeInfo || !MakeInfo->bIsWrite || !CallInfo || !CallInfo->bIsWrite || ScriptWriter.IsInFailureContext())
	{
		return nullptr;
	}

	// The value is evaluated before the context, so the context has to be free of effects: Self or a local.
	if (const CExpressionBase* Context = Field->Context())
	{
		const CExprIdentifierData* ContextData = AsNullable<CExprIdentifierData>(Context);
		if (!ContextData || !ContextData->_DataDefinition._EnclosingScope.IsControlScope())
		{
			return nullptr;
		}
	}
	return Field;
}

FCodeGenerator::EEmitResult FCodeGenerator::EmitClassVarSet(const uLang::CExprAssignment* Expr, const uLang::CExprIdentifierData* Field, FProperty* ResultDestination)
{
	FProperty* VarProp = MaybeFindPropertyForDataDef(Field->_DataDefinition);

	if (ResultDestination)
	{
		if (auto Err = Checked(EmitExpression_Internal(Expr->Rhs().Get(), ResultDestination)))
		{
			return Err;
		}
	}

	UFunction* const SetClassVar = USolarisUtilLibrary::StaticClass()->FindFunctionByName(
		GET_FUNCTION_NAME_CHECKED(USolarisUtilLibrary, SetClassVar)
	);
	ULANG_ASSERT(SetClassVar);
	ScriptWriter << EX_CallMath;
	ScriptWriter << SetClassVar;
	if (auto Err = Checked(EmitClassVarOperands(Field, VarProp)))
	{
		return Err;
	}
	ScriptWriter << EX_PropertyConst;
	ScriptWriter << FindOrAddFPropertyForRuntimeType(Expr->Rhs()->GetResultType(*Program), Expr->Rhs());

	if (ResultDestination)
	{
		EmitLocal(ResultDestination);
	}
	else if (auto Err = Checked(EmitExpression_Internal(Expr->Rhs().Get(), (FProperty*)EResultDestination::Stack)))
	{
		return Err;
	}
	ScriptWriter << EX_EndFunctionParms;

	return EEmitResult::HasNoReturn;
}

FCodeGenerator::EEmitResult FCodeGenerator::EmitClassVarDynamicWrite(const SClassVarAssignment& Assignment, FProperty* ResultDestination)
{
	using namespace uLang;

	if (ResultDestination == nullptr && Assignment.ValueProp)
	{
		ResultDestination = Assignment.ValueProp;
	}
	else
	{
		if (ResultDestination <= (FProperty*)EResultDestination::Stack)
		{
			ScriptWriter.MarkInsertLocation(Assignment.ValueExpr);
			ResultDestination = CreateLocalTemp(
				(ResultDestination == (FProperty*)EResultDestination::Stack) ? VarNameExprResultStack : VarNameInvokeResultDummy,
				Assignment.ValueExpr->GetResultType(*Program),
				Assignment.ValueExpr
			);
		}

		if (Assignment.ValueProp)
		{
			EmitLetLocal(ResultDestination);
			EmitLocal(Assignment.ValueProp);
		}
		else if (auto Err = Checked(EmitExpression_Internal(Assignment.ValueExpr, ResultDestination)))
		{
			return Err;
		}
	}

	UFunction* const WriteClassVarFunc = USolarisUtilLibrary::StaticClass()->FindFunctionByName(
		GET_FUNCTION_NAME_CHECKED(USolarisUtilLibrary, WriteClassVar)
	);
	ULANG_ASSERT(WriteClassVarFunc);
	ScriptWriter << EX_CallMath;
	ScriptWriter << WriteClassVarFunc;

	if (auto Prop = Assignment.Object.TryGet<TNonNullPtr<FProperty>>())
	{
		EmitLocal(*Prop);
	}
	else if (auto Expr = Assignment.Object.TryGet<uLang::CExpressionBase*>(); Expr && *Expr)
	{
		if (auto Err = Checked(EmitExpression_Internal(*Expr, (FProperty*)EResultDestination::Stack)))
		{
			return Err;
		}
	}
	else
	{
		EmitSelf();
	}

	ScriptWriter << EX_NameConst;
	ScriptWriter << Verse::Names::VersePropToUEFName(Assignment.VarDefinition->AsNameStringView(), uLang::GetCrcNameString(*Assignment.VarDefinition));

	ScriptWriter << EX_PropertyConst;
	if (Assignment.VarProp)
	{
		ScriptWriter << Assignment.VarProp;
	}
	else
	{
		ScriptWriter << FindOrAddFPropertyForRuntimeType(Assignment.VarDefinition->GetType(), Assignment.ValueExpr);
	}

	EmitLocal(ResultDestination);

	ScriptWriter << EX_EndFunctionParms;

	return EEmitResult::HasNoReturn;
}

FCodeGenerator::EEmitResult FCodeGenerator::EmitAssignment(const uLang::CExprAssignment* Expr, FProperty* ResultDestination)
{
	using namespace uLang;
	ULANG_ASSERT(Expr->Op() == CExprAssignment::EOp::assign);

	if (!ULANG_ENSURE(Expr->Lhs().IsValid() && Expr->Rhs().IsValid()))
	{
		return EEmitResult::HasError;
	}

	const CExprSet* Set = AsNullable<CExprSet>(Expr->Lhs().Get());
	ULANG_ASSERT(Set);
	const CExpressionBase* Location = Set->Operand().Get();

	// A reflected class member is written as Blueprint's Set node writes it: a BlueprintSetter, or a direct write with the
	// replication steps around it (EmitReflectedMemberAssignment), which reads the member back as the expression's value.
	if (const CExprIdentifierData* TargetField = AsNullable<CExprIdentifierData>(&RemoveReferenceConversions(*Location)))
	{
		if (IsReflectedDataMember(ClassDatabase, TargetField->_DataDefinition))
		{
			FProperty* TargetProperty = MaybeFindPropertyForDataDef(TargetField->_DataDefinition);
			if (TargetProperty && TargetProperty->GetOwner<UClass>())
			{
				return EmitReflectedMemberAssignment(Expr, *TargetField, TargetProperty, ResultDestination);
			}
		}
	}

	// A converted reflected field, or an element of one, holds the UE layout, so the value is narrowed to its UE
	// property (EmitAssignmentSource), as is the key of a map's entry. For `set Field[I] = V` the field itself, not a
	// converted copy of it, is the container the reference is derived through.
	const FConvertedWriteTarget Target = FindConvertedWriteTarget(Location);
	const FMapProperty* ConvertedMap = CastField<FMapProperty>(Target.Property);
	FProperty* ConvertedValueProperty = ConvertedMap ? ConvertedMap->ValueProp : Target.Property;

	const FClassVarAccessExpressions::FAccess* CallInfo = ClassVarAccessExpressions.CallProxy.Find(Location);
	const bool bEmitClassVarProxyCall = CallInfo && CallInfo->bIsWrite;

	// A converted field reached through a class `var` of a reflected struct (`set S.Field = V`, `set S.Field[I] = V`) would
	// go through the var's setter proxy, which takes the Verse value by its Verse type, while the value is narrowed to the UE
	// type.
	if (Target.Field && bEmitClassVarProxyCall)
	{
		AppendGlitch(Expr, uLang::EDiagnostic::ErrAssembler_Unsupported,
			uLang::CUTF8String("The field `%s` of a reflected struct cannot be assigned through a class `var` yet; copy the struct into a local, modify it, and assign it back.", Target.Field->_DataDefinition.AsNameCString()));
		return EEmitResult::HasError;
	}

	// A set field is a Verse map of its elements to the empty tuple, but the map ref call thunks take an FMapProperty
	// operand and the field is an FSetProperty, so only the whole set can be written.
	if (Target.Field && Target.Property->IsA<FSetProperty>() && IsMapRefCall(*Location))
	{
		AppendGlitch(Expr, uLang::EDiagnostic::ErrAssembler_Unsupported,
			uLang::CUTF8String("An element of the reflected set field `%s` cannot be set in place; assign the whole set.", Target.Field->_DataDefinition.AsNameCString()));
		return EEmitResult::HasError;
	}

	// A right side that may suspend takes the reference path below, as a write through any other location does: the
	// fused write keeps nothing across the suspension, so a task saved and loaded during it would write where the
	// reference path raises ErrRuntime_InvalidRef. The fused write saves little next to a suspension.
	const CExprIdentifierData* FusedTarget = Expr->Rhs()->DetermineInvokeTime(*Program) == EInvokeTime::Async ? nullptr : FindFusedClassVarSetTarget(*Set);
	if (FusedTarget)
	{
		return EmitClassVarSet(Expr, FusedTarget, ResultDestination);
	}

	// The left side's reference is derived first (EmitLValueReference), then the right side is evaluated into a
	// temporary, which the store moves into the location (USolarisUtilLibrary::Set) after checking the containers
	// the reference goes through. A map entry is looked up, or inserted, only after the right side, which must not
	// observe it uninitialized; its key is evaluated into a local beforehand.
	const CExprInvocation* MapEntry = IsMapRefCall(*Location) ? static_cast<const CExprInvocation*>(Location) : nullptr;
	FProperty* ReferenceProperty;
	FProperty* KeyProperty = nullptr;
	if (MapEntry)
	{
		// The map's steps are the location's: its root is not the whole location.
		const uLang::TArray<TSRef<CExpressionBase>>& Operands = static_cast<const CExprMakeTuple&>(*MapEntry->GetArgument()).GetSubExprs();
		ULANG_ASSERT(Operands.Num() == 2);
		if (EmitLValueReference(Operands[0].Get(), /*bDeferAccessors*/ false, ReferenceProperty) == EEmitResult::HasError)
		{
			return EEmitResult::HasError;
		}
		if (ConvertedMap)
		{
			KeyProperty = CreateReflectedTemp(ConvertedMap->KeyProp);
			EmitLetLocal(KeyProperty);
			if (EmitConvertVerseToUE(ConvertedMap->KeyProp, [this, &Operands] { return EmitExpression_Internal(Operands[1].Get(), (FProperty*)EResultDestination::Stack); }) == EEmitResult::HasError)
			{
				return EEmitResult::HasError;
			}
		}
		else
		{
			KeyProperty = CreateLocalTemp(VarNameKey, Operands[1]->GetResultType(*Program), Operands[1].Get());
			if (EmitExpression_Internal(Operands[1].Get(), KeyProperty) == EEmitResult::HasError)
			{
				return EEmitResult::HasError;
			}
		}
	}
	else if (FProperty* LocalProperty = FindLocalProperty(RemoveReferenceConversions(*Location)))
	{
		// A local is its own reference: the store steps it as its location.
		ReferenceProperty = LocalProperty;
	}
	else if (EmitLValueReference(Location, /*bDeferAccessors*/ true, ReferenceProperty) == EEmitResult::HasError)
	{
		return EEmitResult::HasError;
	}

	FProperty* SourceProperty = EmitAssignmentSource(Expr, ConvertedValueProperty, ResultDestination);
	if (!SourceProperty)
	{
		return EEmitResult::HasError;
	}

	if (MapEntry)
	{
		FProperty* EntryReferenceProperty = CreateLocalTemp(VarNameValueReference, MapEntry->GetResultType(*Program), MapEntry);
		if (EmitSubscriptLValueReference(EntryReferenceProperty, *MapEntry, ReferenceProperty, KeyProperty) == EEmitResult::HasError)
		{
			return EEmitResult::HasError;
		}
		ReferenceProperty = EntryReferenceProperty;
	}

	ScriptWriter.MarkInsertLocation();
	if (!bEmitClassVarProxyCall)
	{
		EmitSetCall(ReferenceProperty, SourceProperty);
		return EEmitResult::HasNoReturn;
	}

	// Evaluate `set Location = Source` through the var's setter, moving the value.
	FProperty* IntermediateResult = CreateLocalTemp(VarNameExprResultStack, Expr->GetResultType(*Program), Expr);
	EmitLetLocal(IntermediateResult);
	EmitClassVarProxyCallBegin(EClassVarProxyCall::Setter);
	// Pass the reference directly: the setter saves its actual writes when a proxy exists, and
	// CallClassVarProxySetter shares StoreToLocation with Set when there is no proxy.
	EmitLocal(ReferenceProperty);
	ScriptWriter << EX_PropertyConst;
	ScriptWriter << FindOrAddFPropertyForRuntimeType(Expr->Rhs()->GetResultType(*Program), Expr->Rhs());
	EmitLocal(SourceProperty);
	EmitClassVarProxyCallEnd();
	EmitClassVarProxyConditionalFail(Expr, IntermediateResult);
	EmitClassVarProxyDestroy(EClassVarProxyDestroy::IgnoreResult, [this, IntermediateResult] {
		EmitLocal(IntermediateResult);
	});
	return EEmitResult::HasNoReturn;
}

FProperty* FCodeGenerator::EmitAssignmentSource(const uLang::CExprAssignment* Expr, FProperty* ConvertedProperty, FProperty* ResultDestination)
{
	// The store moves out of its source, so a used result is copied from it first.
	if (!ConvertedProperty)
	{
		FProperty* SourceProperty = CreateLocalTemp(VarNameRightHandSide, Expr->GetResultType(*Program), Expr->Rhs().Get());
		if (EmitExpression_Internal(Expr->Rhs().Get(), SourceProperty) == EEmitResult::HasError)
		{
			return nullptr;
		}
		if (ResultDestination)
		{
			EmitLetLocal(ResultDestination);
			EmitLocal(SourceProperty);
		}
		return SourceProperty;
	}

	// The Verse value is the result; what is stored is the value narrowed to the UE property.
	if (ResultDestination && EmitExpression_Internal(Expr->Rhs().Get(), ResultDestination) == EEmitResult::HasError)
	{
		return nullptr;
	}
	FProperty* SourceProperty = CreateReflectedTemp(ConvertedProperty);
	EmitLetLocal(SourceProperty);
	auto EmitValue = [this, Expr, ResultDestination]
	{
		if (ResultDestination)
		{
			EmitLocal(ResultDestination);
			return EEmitResult::HasNoReturn;
		}
		return EmitExpression_Internal(Expr->Rhs().Get(), (FProperty*)EResultDestination::Stack);
	};
	return EmitConvertVerseToUE(ConvertedProperty, EmitValue) == EEmitResult::HasError ? nullptr : SourceProperty;
}

void FCodeGenerator::EmitSetCall(FProperty* ReferenceProperty, FProperty* SourceProperty)
{
	// Evaluate `Set(Reference, Source)`, moving the value.
	UFunction* SetFunction = USolarisUtilLibrary::StaticClass()->FindFunctionByName(GET_FUNCTION_NAME_CHECKED(USolarisUtilLibrary, Set));
	ULANG_ASSERT(SetFunction);
	ScriptWriter << EX_CallMath;
	ScriptWriter << SetFunction;
	EmitLocal(ReferenceProperty);
	EmitLocal(SourceProperty);
	ScriptWriter << EX_EndFunctionParms;
}

FCodeGenerator::EEmitResult FCodeGenerator::EmitInvocationArguments(const uLang::CExprInvocation* Expr)
{
	const uLang::CExpressionBase* Argument = Expr->GetArgument().Get();
	if (Argument->GetNodeType() != uLang::EAstNodeType::Invoke_MakeTuple)
	{
		return EmitExpression_Internal(Argument, (FProperty*)EResultDestination::Stack);
	}

	const uLang::CExprMakeTuple& ArgumentTuple = static_cast<const uLang::CExprMakeTuple&>(*Argument);
	if (ArgumentTuple.SubExprNum() == 1)
	{
		return EmitExpression_Internal(Argument, (FProperty*)EResultDestination::Stack);
	}

	const uLang::CTupleType& TupleType = ArgumentTuple.GetResultType(*Program)->GetNormalType().AsChecked<uLang::CTupleType>();
	const FSolarisScopeBindingDataSimple* TupleBinding = ClassDatabase.FindBindingDataForTuple(TargetFunction.Function->GetOutermost(), &TupleType);
	ULANG_ASSERTF(TupleBinding && TupleBinding->UEObject, "Corresponding tuple UStruct should have been mapped during reflection!");
	UScriptStruct* ArgumentStruct = CastChecked<UScriptStruct>(TupleBinding->UEObject);

	ScriptWriter << EX_StructConst;
	ScriptWriter << static_cast<UObject*>(ArgumentStruct);
	ScriptWriter << ArgumentStruct->GetStructureSize();
	if (ArgumentTuple.SubExprNum() == 0)
	{
		// The empty tuple's reflected struct includes a padding byte.
		ULANG_ASSERTF(ArgumentStruct->ChildProperties && ArgumentStruct->ChildProperties->IsA<FByteProperty>() && !ArgumentStruct->ChildProperties->Next,
			"Empty tuple struct must contain only the padding byte.");
		ScriptWriter << EX_ByteConst;
		ScriptWriter << uint8(0);
	}
	for (uLang::CExpressionBase* ElementExpr : ArgumentTuple.GetSubExprs())
	{
		if (EmitExpression_Internal(ElementExpr, (FProperty*)EResultDestination::Stack) == EEmitResult::HasError)
		{
			return EEmitResult::HasError;
		}
	}
	ScriptWriter << EX_EndStructConst;

	return EEmitResult::HasNoReturn;
}

FCodeGenerator::EEmitResult FCodeGenerator::EmitInvocationFunctionSure(
	const uLang::CExprInvocation* Expr,
	FProperty* ResultDestination)
{
	bool bEmitMessageLiteral = false;
	const uLang::CFunction* ExtraIntrinsic = nullptr;
	UFunction* ExtraIntrinsicFunction = nullptr;

	// Check for an intrinsic call first.
	const uLang::CExpressionBase& Callee = *Expr->GetCallee();
	if (Callee.GetNodeType() == uLang::EAstNodeType::Identifier_Function)
	{
		const uLang::CExprIdentifierFunction& CalleeIdentifierFunction = static_cast<const uLang::CExprIdentifierFunction&>(Callee);
		const uLang::CFunction& CalleeFunction = CalleeIdentifierFunction._Function;
		const uLang::CExpressionBase* ContextExpr = CalleeIdentifierFunction.Context().Get();

		if (CalleeFunction.HasAttributeClass(Program->_intrinsicClass, *Program))
		{
			// Statements after a removal finish its remover (EmitInvocationIntrinsic), so emit it as its own statement
			FScopedScriptLayer TempLayer;
			if (&CalleeFunction == Program->_MapRemoveKey && ResultDestination == (FProperty*)EResultDestination::Stack)
			{
				ResultDestination = CreateLocalTemp(VarNameExprResultStack, Expr->GetResultType(*Program), Expr);
				EmitLocal(ResultDestination);
				TempLayer = FScopedScriptLayer(ScriptWriter);
			}
			if (!ResultDestination && &CalleeFunction == Program->_UnsafeCast)
			{
				ResultDestination = CreateLocalTemp(VarNameInvokeResultDummy, &Program->_anyType, Expr);
			}
			if (ResultDestination > (FProperty*)EResultDestination::Stack)
			{
				EmitLetLocal(ResultDestination);
			}
			return EmitInvocationIntrinsic(Expr, ContextExpr, &CalleeFunction);
		}
		if (!ContextExpr)
		{
			if (const IVerseNativeModule::FExtraIntrinsic* FoundExtra = IntrinsicSemanticToUnrealFunctionMap.ExtraFunctionMap.Find(&CalleeFunction))
			{
				ExtraIntrinsic = &CalleeFunction;
				ExtraIntrinsicFunction = FoundExtra->Function;
			}
		}
		if (CalleeFunction.HasAttributeClass(Program->_constructorClass, *Program))
		{
			if (CalleeIdentifierFunction._ConstructorNegativeReturnType)
			{
				return EmitConstructorInvocationConstructor(
					Expr,
					ResultDestination);
			}

			if (Expr->CanFail(Package))
			{
				return EmitInvocationConstructorFallible(
					Expr,
					ResultDestination);
			}
			return EmitInvocationConstructorSure(
				Expr,
				ResultDestination);
		}

		if (&CalleeFunction == Program->_MakeMessageInternalFunction.Get() ||
			&CalleeFunction == Program->_MakeMessageLiteralFunction.Get() ||
			&CalleeFunction == Program->_MakeAssetFunction.Get() ||
			&CalleeFunction == Program->_MakeCollisionProfileFunction.Get())
		{
			const uLang::CTypeBase* ReturnType = Expr->GetResultType(*Program);
			uLang::CClass* Class = ReturnType->GetNormalType().AsChecked<uLang::CClass>()._Generalized;
			const FSolarisScopeBindingData* ReturnClassBindingData = ClassDatabase.FindBindingDataForScope(Class);
			if (ReturnClassBindingData)
			{
				EnsureAssembleBeforeLinkTimeEvaluation(ReturnClassBindingData);
			}

			if (&CalleeFunction == Program->_MakeCollisionProfileFunction.Get())
			{
				const uLang::TSRef<uLang::CExpressionBase>& Argument = Expr->GetArgument();
				ULANG_ASSERT(Argument->GetNodeType() == uLang::EAstNodeType::Invoke_MakeTuple);
				const uLang::TSRef<uLang::CExprMakeTuple>& MakeTuple = Argument.As<uLang::CExprMakeTuple>();
				ULANG_ASSERT(MakeTuple->SubExprNum() == 2);
				const uLang::TSRef<uLang::CExpressionBase>& Type = MakeTuple->GetSubExprs()[0];
				const uLang::CTypeBase* ArgumentType = Type->GetResultType(*Program);
				const uLang::CTypeBase* TypeArgument = ArgumentType->GetNormalType().AsChecked<uLang::CTypeType>().PositiveType();
				uLang::CClass* ClassArgument = TypeArgument->GetNormalType().AsChecked<uLang::CClass>()._Generalized;
				if (const FSolarisScopeBindingData* BindingData = ClassDatabase.FindBindingDataForScope(ClassArgument))
				{
					EnsureAssembleBeforeLinkTimeEvaluation(BindingData);
				}
			}

			bEmitMessageLiteral =
				&CalleeFunction == Program->_MakeMessageLiteralFunction.Get() &&
				CanEmitMessageLiteral(Expr);
		}
	}

	FScopedScriptLayer TempLayer;
	if (ExtraIntrinsic && !ExtraIntrinsicFunction->GetReturnProperty())
	{
		// A void UFunction leaves any destination untouched, so emit the call ahead of EVerseTrue::Value when its result is used.
		if (ResultDestination == (FProperty*)EResultDestination::Stack)
		{
			ScriptWriter << EX_ByteConst;
			ScriptWriter << static_cast<uint8>(EVerseTrue::Value);
			TempLayer = FScopedScriptLayer(ScriptWriter);
		}
		else if (ResultDestination > (FProperty*)EResultDestination::Stack)
		{
			EmitLetLocal(ResultDestination);
			ScriptWriter << EX_ByteConst;
			ScriptWriter << static_cast<uint8>(EVerseTrue::Value);
			TempLayer = FScopedScriptLayer(ScriptWriter);
		}
		return EmitInvocationIntrinsic(Expr, nullptr, ExtraIntrinsic, ExtraIntrinsicFunction);
	}

	if (!ResultDestination)
	{
		ResultDestination = CreateLocalTemp(VarNameInvokeSureResultDummy, Expr->GetResultType(*Program), Expr);
	}
	else if (ResultDestination == (FProperty*)EResultDestination::Stack)
	{
		ResultDestination = CreateLocalTemp(VarNameExprResultStack, Expr->GetResultType(*Program), Expr);
		EmitLocal(ResultDestination);
		TempLayer = FScopedScriptLayer(ScriptWriter);
	}
	EmitLetLocal(ResultDestination);

	if (bEmitMessageLiteral)
	{
		EmitMessageLiteral(Expr);
		return EEmitResult::HasNoReturn;
	}

	// An extra intrinsic replaces a Verse function, so its result goes to a local as that function's would:
	// the call then runs before any statement that a later operand of the enclosing expression hoists.
	if (ExtraIntrinsic)
	{
		return EmitInvocationIntrinsic(Expr, nullptr, ExtraIntrinsic, ExtraIntrinsicFunction);
	}

	// Emit the callee.
	EEmitResult FunctionResult = EmitFunctionPartOfInvocation(Expr);
	if (FunctionResult == EEmitResult::HasError)
	{
		return EEmitResult::HasError;
	}

	// Emit the argument.
	EEmitResult ArgumentResult = EmitInvocationArguments(Expr);
	if (ArgumentResult == EEmitResult::HasError)
	{
		return EEmitResult::HasError;
	}

	ScriptWriter << EX_EndFunctionParms;
	
	if (FunctionResult == EEmitResult::HasReturn || ArgumentResult == EEmitResult::HasReturn)
	{
		return EEmitResult::HasReturn;
	}
	return EEmitResult::HasNoReturn;
}

FCodeGenerator::EEmitResult FCodeGenerator::EmitTypeConversion(UFunction* Converter, TFunctionRef<EEmitResult()> EmitValue)
{
	ULANG_ASSERT(Converter);
	ScriptWriter << EX_CallMath;
	ScriptWriter << Converter;
	if (EmitValue() == EEmitResult::HasError)
	{
		return EEmitResult::HasError;
	}
	ScriptWriter << EX_EndFunctionParms;
	return EEmitResult::HasNoReturn;
}

FProperty* FCodeGenerator::CreateReflectedTemp(FProperty* UEProperty)
{
	// A local with the exact UE type of a parameter or return value. The callee reads and writes it in place; the
	// Verse-typed value is converted into or out of it around the call.
	FName Name = GenerateNumberedVarName(VarNameReflectedTemp);
	while (!TargetFunction.IsUniqueChildLocalPropertyName(Name))
	{
		Name.SetNumber(Name.GetNumber() + 1);
	}
	FProperty* Temp = CastFieldChecked<FProperty>(FField::Duplicate(UEProperty, TargetContext.Struct, Name));
	Temp->PropertyFlags &= ~CPF_ParmFlags;
	AppendLocalProperty(Temp);
	return Temp;
}

FCodeGenerator::EEmitResult FCodeGenerator::EmitConvertVerseToUE(FProperty* UEProperty, TFunctionRef<EEmitResult()> EmitVerseValue)
{
	return EmitConvertVerseToUE(UEProperty, Verse::BPVerseInterop::FindTypeConversion(UEProperty), EmitVerseValue);
}

FCodeGenerator::EEmitResult FCodeGenerator::EmitConvertUEToVerse(FProperty* UEProperty, TFunctionRef<EEmitResult()> EmitUEValue)
{
	return EmitConvertUEToVerse(UEProperty, Verse::BPVerseInterop::FindTypeConversion(UEProperty), EmitUEValue);
}

FCodeGenerator::EEmitResult FCodeGenerator::EmitConvertVerseToUE(FProperty* UEProperty, const Verse::BPVerseInterop::FTypeConversion* Entry, TFunctionRef<EEmitResult()> EmitVerseValue)
{
	if (Entry == nullptr)
	{
		return EmitVerseValue();
	}
	if (Entry->Kind == Verse::BPVerseInterop::ETypeConversionKind::Interface)
	{
		// A TScriptInterface from the object, by the VM's own cast: it fills in the interface pointer, or nulls the
		// interface when the object does not implement it (execObjectToInterface).
		ScriptWriter << EX_ObjToInterfaceCast;
		ScriptWriter << CastFieldChecked<FInterfaceProperty>(UEProperty)->InterfaceClass.Get();
		return EmitVerseValue();
	}
	if (Entry->IsContainer())
	{
		const uLang::CTypeBase* VerseType = Verse::ScriptReflection::GetVerseType(*UEProperty);
		ULANG_ASSERTF(VerseType, "A converted container was declared without a Verse type.");
		return EmitConvertReflectedContainer(FindOrAddFPropertyForRuntimeType(VerseType, nullptr), CreateReflectedTemp(UEProperty), EmitVerseValue);
	}
	return EmitTypeConversion(USolarisUtilLibrary::FindConversionFunction(*Entry, /*bToVerse*/ false), EmitVerseValue);
}

FCodeGenerator::EEmitResult FCodeGenerator::EmitConvertUEToVerse(FProperty* UEProperty, const Verse::BPVerseInterop::FTypeConversion* Entry, TFunctionRef<EEmitResult()> EmitUEValue)
{
	if (Entry == nullptr)
	{
		return EmitUEValue();
	}
	if (Entry->Kind == Verse::BPVerseInterop::ETypeConversionKind::Interface)
	{
		// The object out of a TScriptInterface (execInterfaceToObject); a null interface is a null object, as any object may be.
		ScriptWriter << EX_InterfaceToObjCast;
		ScriptWriter << UObject::StaticClass();
		return EmitUEValue();
	}
	if (Entry->IsContainer())
	{
		const uLang::CTypeBase* VerseType = Verse::ScriptReflection::GetVerseType(*UEProperty);
		ULANG_ASSERTF(VerseType, "A converted container was declared without a Verse type.");
		return EmitConvertReflectedContainer(UEProperty, CreateLocalTemp(VarNameReflectedTemp, VerseType), EmitUEValue);
	}
	return EmitTypeConversion(USolarisUtilLibrary::FindConversionFunction(*Entry, /*bToVerse*/ true), EmitUEValue);
}

FCodeGenerator::EEmitResult FCodeGenerator::EmitConvertReflectedContainer(FProperty* SourceProperty, FProperty* DestinationLocal, TFunctionRef<EEmitResult()> EmitSource)
{
	UFunction* ConvertFunction = USolarisUtilLibrary::StaticClass()->FindFunctionByName(GET_FUNCTION_NAME_CHECKED(USolarisUtilLibrary, ConvertReflectedContainer));
	ULANG_ASSERT(ConvertFunction);
	ScriptWriter << EX_CallMath;
	ScriptWriter << ConvertFunction;
	ScriptWriter << EX_PropertyConst;
	ScriptWriter << SourceProperty;
	EmitLocal(DestinationLocal);
	if (EmitSource() == EEmitResult::HasError)
	{
		return EEmitResult::HasError;
	}
	ScriptWriter << EX_EndFunctionParms;
	return EEmitResult::HasNoReturn;
}

FCodeGenerator::FConvertedWriteTarget FCodeGenerator::FindConvertedWriteTarget(const uLang::CExpressionBase* SetOperand)
{
	using namespace uLang;
	// The operand is `Field`, `Field[I]` or `Field[K]`. UHT declares no nested containers, so one subscript is the most a
	// reflected field carries. The analyzer wraps a `var` identifier in a pointer-to-reference (AnalyzeIdentifier), which
	// codegen emits as its operand; the identifier under it carries the data definition.
	const CExpressionBase* Operand = SetOperand;
	const CExprInvocation* Subscript = AsSubscriptCall(Operand, *Program);
	if (Subscript)
	{
		const CExprMakeTuple* Arguments = AsNullable<CExprMakeTuple>(Subscript->GetArgument());
		ULANG_ASSERT(Arguments && !Arguments->IsEmpty());
		Operand = Arguments->GetSubExprs()[0].Get();
	}
	if (const CExprPointerToReference* PointerToReference = AsNullable<CExprPointerToReference>(Operand))
	{
		Operand = PointerToReference->Operand().Get();
	}
	const CExprIdentifierData* Field = AsNullable<CExprIdentifierData>(Operand);
	if (Field == nullptr || !IsReflectedDataMember(ClassDatabase, Field->_DataDefinition))
	{
		return {};
	}
	FProperty* Property = MaybeFindPropertyForDataDef(Field->_DataDefinition);
	if (!IsConvertedReflectedField(Property))
	{
		return {};
	}
	if (const FArrayProperty* ArrayProperty = Subscript ? CastField<FArrayProperty>(Property) : nullptr)
	{
		Property = ArrayProperty->Inner;
	}
	return {Field, Property};
}

bool FCodeGenerator::IsConvertedReflectedField(FProperty* Property)
{
	return Property != nullptr && Verse::BPVerseInterop::FindPropertyConversion(*Property) != nullptr;
}

FCodeGenerator::EEmitResult FCodeGenerator::EmitReflectedInvocation(
	const uLang::CExprInvocation* Expr,
	const uLang::CExprIdentifierFunction& CalleeIdentifier,
	const FSolarisFunctionBindingData& CalleeBinding,
	FProperty* ResultDestination)
{
	UFunction* UEFunction = CalleeBinding.GetUEFunctionChecked();
	Verse::BPVerseInterop::FReflectedCallPlan Plan = Verse::BPVerseInterop::FReflectedCallPlan::Make(*UEFunction);
	// The declared effect wins over IsDecidesFunction: BindReflectedFunctions accepts a declaration whose `<decides>`
	// disagrees with it as long as a `<decides>` one returns bool (`F()<decides>:void` for a non-pure `bool F()`, a pure
	// `bool F(int32& Out)` declared without `<decides>`).
	Plan.bDecides = Expr->GetResolvedCalleeType()->GetEffects()[uLang::EEffect::decides];
	TArray<const uLang::CExpressionBase*, TInlineAllocator<8>> Arguments;
	FlattenArguments(Expr->GetArgument().Get(), Arguments);

	// A super call names the nearest ancestor's implementation (FindSuperCallTarget); the declaration still describes the parameters.
	const bool bSuperCall = CalleeIdentifier._bSuperQualified;
	UFunction* CallTarget = bSuperCall ? FindSuperCallTarget(UEFunction) : UEFunction;
	auto EmitCall = [this, &CalleeIdentifier, UEFunction, CallTarget, bSuperCall](FProperty* ContextTemp, TFunctionRef<EEmitResult()> EmitArguments) -> EEmitResult
	{
		return EmitReflectedCall(CallTarget, ContextTemp, [this, &CalleeIdentifier, UEFunction](FContextEmitter& ContextEmitter)
		{
			return EmitFunctionContext(ContextEmitter, CalleeIdentifier.Context().Get(), &CalleeIdentifier._Function, UEFunction);
		}, EmitArguments, bSuperCall);
	};
	return EmitReflectedInvocationImpl(Expr, Expr->GetResultType(*Program), Plan, Arguments, CalleeIdentifier.Context().Get(), EmitCall, ResultDestination);
}

FCodeGenerator::EEmitResult FCodeGenerator::EmitDelegateInvocation(
	const uLang::CExprInvocation* Expr,
	const uLang::CExprIdentifierData& DelegateField,
	FMulticastDelegateProperty* DelegateProperty,
	const uLang::CExpressionBase* Argument,
	FProperty* ResultDestination)
{
	UFunction* Signature = DelegateProperty->SignatureFunction;
	TArray<const uLang::CExpressionBase*, TInlineAllocator<8>> Arguments;
	FlattenArguments(Argument, Arguments);

	auto EmitCall = [this, Signature, &DelegateField, DelegateProperty](FProperty* ContextTemp, TFunctionRef<EEmitResult()> EmitArguments) -> EEmitResult
	{
		ScriptWriter << EX_CallMulticastDelegate;
		ScriptWriter << static_cast<UObject*>(Signature);
		if (EmitReflectedPropertyLValue(DelegateField.Context().Get(), ContextTemp, DelegateProperty) == EEmitResult::HasError)
		{
			return EEmitResult::HasError;
		}
		if (EmitArguments() == EEmitResult::HasError)
		{
			return EEmitResult::HasError;
		}
		ScriptWriter << EX_EndFunctionParms;
		return EEmitResult::HasNoReturn;
	};
	// As for a function, the declared effect wins (EmitReflectedInvocation).
	Verse::BPVerseInterop::FReflectedCallPlan Plan = Verse::BPVerseInterop::FReflectedCallPlan::Make(*Signature);
	Plan.bDecides = Expr->GetResolvedCalleeType()->GetEffects()[uLang::EEffect::decides];
	return EmitReflectedInvocationImpl(Expr, Expr->GetResultType(*Program), Plan, Arguments, DelegateField.Context().Get(), EmitCall, ResultDestination);
}

FCodeGenerator::EEmitResult FCodeGenerator::EmitReflectedInvocationImpl(
	const uLang::CExpressionBase* Locus,
	const uLang::CTypeBase* ResultType,
	const Verse::BPVerseInterop::FReflectedCallPlan& Plan,
	TArrayView<const uLang::CExpressionBase* const> Arguments,
	const uLang::CExpressionBase* ReceiverContext,
	FEmitCall EmitCall,
	FProperty* ResultDestination)
{
	using Verse::BPVerseInterop::EHiddenParameter;
	using Verse::BPVerseInterop::FReflectedParameter;
	using Verse::BPVerseInterop::FTypeConversion;
	ULANG_ASSERTF(!Plan.bLatent, "A latent function is called through EmitLatentReflectedInvocation.");

	// Result handling mirrors EmitInvocationFunctionSure: everything below is EX_Let statements into locals, emitted
	// where the result is consumed.
	FScopedScriptLayer TempLayer;
	if (!ResultDestination)
	{
		ResultDestination = CreateLocalTemp(VarNameInvokeSureResultDummy, ResultType, Locus);
	}
	else if (ResultDestination == (FProperty*)EResultDestination::Stack)
	{
		ResultDestination = CreateLocalTemp(VarNameExprResultStack, ResultType, Locus);
		EmitLocal(ResultDestination);
		TempLayer = FScopedScriptLayer(ScriptWriter);
	}

	// A stripped DevelopmentOnly call (Plan.bStripped) is not made, as a Blueprint node compiled out is not: the receiver
	// and the arguments are not evaluated, and the results are the locals the call would have written, which the frame
	// initializes to the types' zeros.

	// Pair the plan's parameters with their arguments. Every by-reference parameter, const or not, is passed as an
	// addressable local, as Blueprint does: a native callee writes its outputs through it, and a script callee reads its
	// inputs through it (ProcessScriptFunction steps a by-reference argument with no result buffer). So that the
	// arguments are still evaluated left to right, every input before the last by-reference input is evaluated into a
	// local ahead of the call too; the remaining inputs are evaluated inline as the callee steps them. A delegate
	// parameter is bound into its local with EX_BindDelegate (EmitBindDelegate). A hidden parameter has no argument: the
	// call supplies the world context (EmitWorldContext) or a local it never writes, which the frame initializes to the
	// type's zero.
	if (Arguments.Num() != Plan.NumArguments)
	{
		AppendGlitch(Locus, uLang::EDiagnostic::ErrAssembler_Internal,
			uLang::CUTF8String("Too %s arguments for the reflected function `%s`.", Arguments.Num() < Plan.NumArguments ? "few" : "many", TCHAR_TO_UTF8(*Plan.Function->GetName())));
		return EEmitResult::HasError;
	}
	struct FParameter
	{
		const FReflectedParameter* Reflected = nullptr;
		const uLang::CExpressionBase* Argument = nullptr; // Set for inputs the caller passes.
		FProperty* Temp = nullptr;                        // Set when the parameter is passed as a local.
		bool IsEvaluatedInput() const { return Argument != nullptr || Reflected->Hidden == EHiddenParameter::WorldContext; }
	};
	TArray<FParameter, TInlineAllocator<8>> Parameters;
	int32 LastSpilledInput = INDEX_NONE;
	int32 ArgumentIndex = 0;
	for (const FReflectedParameter& PlanParameter : Plan.Parameters)
	{
		FParameter& Parameter = Parameters.Add_GetRef({&PlanParameter});
		if (PlanParameter.IsArgument())
		{
			Parameter.Argument = Arguments[ArgumentIndex++];
			if (PlanParameter.IsByReference() || PlanParameter.IsDelegate())
			{
				LastSpilledInput = Parameters.Num() - 1;
			}
		}
	}
	for (int32 Index = 0; Index < Parameters.Num(); ++Index)
	{
		FParameter& Parameter = Parameters[Index];
		if (Index <= LastSpilledInput || Parameter.Reflected->IsByReference() || Parameter.Reflected->Hidden == EHiddenParameter::Default)
		{
			Parameter.Temp = CreateReflectedTemp(Parameter.Reflected->Property);
		}
	}
	auto EmitArgument = [this](const FParameter& Parameter)
	{
		if (Parameter.Reflected->Hidden == EHiddenParameter::WorldContext)
		{
			EmitWorldContext();
			return EEmitResult::HasNoReturn;
		}
		return EmitConvertVerseToUE(Parameter.Reflected->Property, Parameter.Reflected->Conversion, [this, &Parameter]() { return EmitExpression_Internal(Parameter.Argument, (FProperty*)EResultDestination::Stack); });
	};

	// The receiver is evaluated before the arguments, so when some of those are evaluated ahead of the call, so is it.
	FProperty* ContextTemp = nullptr;
	if (!Plan.bStripped && ReceiverContext && LastSpilledInput != INDEX_NONE && !Plan.bStatic
		&& ReceiverContext->GetNodeType() != uLang::EAstNodeType::Identifier_Self)
	{
		ContextTemp = CreateLocalTemp(VarNameExprResultStack, ReceiverContext->GetResultType(*Program), Locus);
		EmitLetLocal(ContextTemp);
		if (EmitExpression_Internal(ReceiverContext, (FProperty*)EResultDestination::Stack) == EEmitResult::HasError)
		{
			return EEmitResult::HasError;
		}
	}
	for (const FParameter& Parameter : Parameters)
	{
		if (Plan.bStripped || !Parameter.Temp || !Parameter.IsEvaluatedInput())
		{
			continue;
		}
		if (Parameter.Reflected->IsDelegate())
		{
			if (EmitBindDelegate(Parameter.Argument, Parameter.Temp) == EEmitResult::HasError)
			{
				return EEmitResult::HasError;
			}
			continue;
		}
		EmitLetLocal(Parameter.Temp);
		if (EmitArgument(Parameter) == EEmitResult::HasError)
		{
			return EEmitResult::HasError;
		}
	}

	// The results are the plan's: the return value followed by the outputs, one result as the Verse result itself and
	// several as the elements of its tuple, which is how AppendFunction (VerseScriptReflection.cpp) declares them. For a
	// `<decides>` call the bool return value is the success flag instead: false fails the call.
	FProperty* ReturnResult = Plan.GetReturnResult();
	const int32 NumResults = Plan.GetNumResults();

	// The exec thunk writes the return value straight into the EX_Let destination, so that destination has the UE return
	// type: the Verse destination itself when the return value is the whole result and needs no conversion, otherwise a
	// UE-typed local that is tested or packed after the call. A call without a return value still needs a (void) destination.
	FProperty* CallDestination = ResultDestination;
	if (Plan.ReturnProperty && (Plan.bStripped || Plan.bDecides || NumResults > 1 || Plan.ReturnConversion != nullptr))
	{
		CallDestination = CreateReflectedTemp(Plan.ReturnProperty);
	}
	else if (!Plan.ReturnProperty && NumResults > 0)
	{
		CallDestination = CreateLocalTemp(VarNameInvokeSureResultDummy, &Program->_voidType, Locus);
	}
	if (!Plan.bStripped)
	{
		EmitLetLocal(CallDestination);
		auto EmitArguments = [this, &Parameters, &EmitArgument]() -> EEmitResult
		{
			for (const FParameter& Parameter : Parameters)
			{
				if (Parameter.Temp)
				{
					EmitLocal(Parameter.Temp);
				}
				else if (EmitArgument(Parameter) == EEmitResult::HasError)
				{
					return EEmitResult::HasError;
				}
			}
			return EEmitResult::HasNoReturn;
		};
		if (EmitCall(ContextTemp, EmitArguments) == EEmitResult::HasError)
		{
			return EEmitResult::HasError;
		}
	}

	if (Plan.bDecides && EmitConditionalFail(Locus, [this, CallDestination]() { EmitLocal(CallDestination); }) == EEmitResult::HasError)
	{
		return EEmitResult::HasError;
	}
	if (CallDestination == ResultDestination || NumResults == 0)
	{
		return EEmitResult::HasNoReturn; // Void, or the return value was the whole result.
	}

	auto EmitResult = [this](FProperty* UEProperty, const FTypeConversion* Conversion, FProperty* Temp)
	{
		return EmitConvertUEToVerse(UEProperty, Conversion, [this, Temp]() { EmitLocal(Temp); return EEmitResult::HasNoReturn; });
	};
	if (NumResults == 1)
	{
		EmitLetLocal(ResultDestination);
		if (ReturnResult)
		{
			return EmitResult(ReturnResult, Plan.ReturnConversion, CallDestination);
		}
		const FParameter* Output = Parameters.FindByPredicate([](const FParameter& Parameter) { return Parameter.Reflected->bIsOutput; });
		return EmitResult(Output->Reflected->Property, Output->Reflected->Conversion, Output->Temp);
	}

	// Several results: fill the tuple struct's elements Elem0, Elem1, ... in order. ChildProperties rather than
	// PropertyLink because the tuple struct may not be linked yet (as in EmitMakeTuple).
	const uLang::CTupleType& TupleType = ResultType->GetNormalType().AsChecked<uLang::CTupleType>();
	const FSolarisScopeBindingDataSimple* TupleBinding = ClassDatabase.FindBindingDataForTuple(TargetFunction.Function->GetOutermost(), &TupleType);
	ULANG_ASSERTF(TupleBinding && TupleBinding->UEObject, "Missing tuple struct for the results of the reflected function `%s`.", TCHAR_TO_UTF8(*Plan.Function->GetName()));
	FField* ElementField = TupleBinding->UEObject->ChildProperties;
	auto EmitElement = [this, &ElementField, ResultDestination, &EmitResult](FProperty* UEProperty, const FTypeConversion* Conversion, FProperty* Temp)
	{
		ULANG_ASSERTF(ElementField, "Fewer tuple elements than results for a reflected function.");
		EmitLetLocalStructMember(ElementField, ResultDestination);
		ElementField = ElementField->Next;
		return EmitResult(UEProperty, Conversion, Temp);
	};
	if (ReturnResult && EmitElement(ReturnResult, Plan.ReturnConversion, CallDestination) == EEmitResult::HasError)
	{
		return EEmitResult::HasError;
	}
	for (const FParameter& Parameter : Parameters)
	{
		if (Parameter.Reflected->bIsOutput && EmitElement(Parameter.Reflected->Property, Parameter.Reflected->Conversion, Parameter.Temp) == EEmitResult::HasError)
		{
			return EEmitResult::HasError;
		}
	}
	return EEmitResult::HasNoReturn;
}

const uLang::CExprIdentifierData* FCodeGenerator::FindDelegateField(const uLang::CExpressionBase* Receiver, Verse::BPVerseInterop::EDelegateOperation Operation, FMulticastDelegateProperty*& OutProperty)
{
	using Verse::BPVerseInterop::EDelegateOperation;
	// The opcodes act on the owner's storage through its address, so the receiver must be the field itself: a copy in a
	// local would be bound and nothing would ever fire. Which operations Blueprint offers on the property is a binding
	// rule (IsDelegateOperationAllowed).
	const uLang::CExprIdentifierData* Field = uLang::AsNullable<uLang::CExprIdentifierData>(Receiver);
	FMulticastDelegateProperty* Property = Field && IsReflectedDataMember(ClassDatabase, Field->_DataDefinition) ? CastField<FMulticastDelegateProperty>(MaybeFindPropertyForDataDef(Field->_DataDefinition)) : nullptr;
	if (Property == nullptr)
	{
		AppendGlitch(Receiver, uLang::EDiagnostic::ErrAssembler_Unsupported,
			"A delegate operation applies to a delegate field of an object (`Actor.OnHit.Bind(...)`), not to a copy of the delegate.");
		return nullptr;
	}

	if (!Verse::BPVerseInterop::IsDelegateOperationAllowed(*Property, Operation))
	{
		AppendGlitch(Receiver, uLang::EDiagnostic::ErrAssembler_Unsupported, Operation == EDelegateOperation::Call
			? uLang::CUTF8String("The delegate `%s` is not BlueprintCallable, so it cannot be called from Verse.", TCHAR_TO_UTF8(*Property->GetName()))
			: uLang::CUTF8String("The delegate `%s` is not BlueprintAssignable, so it cannot be bound to from Verse.", TCHAR_TO_UTF8(*Property->GetName())));
		return nullptr;
	}
	OutProperty = Property;
	return Field;
}

FCodeGenerator::EEmitResult FCodeGenerator::EmitDelegateOperation(
	const uLang::CExprInvocation* Expr,
	Verse::BPVerseInterop::EDelegateOperation Operation,
	FProperty* ResultDestination)
{
	using Verse::BPVerseInterop::EDelegateOperation;

	// The analyzer packs an extension method call as (receiver, arguments): here the delegate field, then the callback,
	// the call's arguments or, for UnbindAll, an empty tuple.
	const uLang::CExprMakeTuple* Arguments = uLang::AsNullable<uLang::CExprMakeTuple>(Expr->GetArgument().Get());
	ULANG_ASSERTF(Arguments && Arguments->SubExprNum() == 2, "A delegate operation takes the receiver and its arguments.");
	FMulticastDelegateProperty* DelegateProperty = nullptr;
	const uLang::CExprIdentifierData* DelegateField = FindDelegateField(Arguments->GetSubExprs()[0].Get(), Operation, DelegateProperty);
	if (DelegateField == nullptr)
	{
		return EEmitResult::HasError;
	}
	if (Operation == EDelegateOperation::Call)
	{
		return EmitDelegateInvocation(Expr, *DelegateField, DelegateProperty, Arguments->GetSubExprs()[1].Get(), ResultDestination);
	}

	// The others are void; the destination is handled as for a void reflected call.
	FScopedScriptLayer TempLayer;
	if (!ResultDestination)
	{
		ResultDestination = CreateLocalTemp(VarNameInvokeSureResultDummy, &Program->_voidType, Expr);
	}
	else if (ResultDestination == (FProperty*)EResultDestination::Stack)
	{
		ResultDestination = CreateLocalTemp(VarNameExprResultStack, &Program->_voidType, Expr);
		EmitLocal(ResultDestination);
		TempLayer = FScopedScriptLayer(ScriptWriter);
	}

	// The delegate to add or remove is built first, into a local, as Blueprint's Create Event does.
	FProperty* DelegateTemp = nullptr;
	if (Operation != EDelegateOperation::UnbindAll)
	{
		DelegateTemp = CreateDelegateTemp(DelegateProperty->SignatureFunction);
		if (EmitBindDelegate(Arguments->GetSubExprs()[1].Get(), DelegateTemp) == EEmitResult::HasError)
		{
			return EEmitResult::HasError;
		}
	}
	EmitLetLocal(ResultDestination);

	switch (Operation)
	{
	case EDelegateOperation::Bind:
		ScriptWriter << EX_AddMulticastDelegate;
		break;
	case EDelegateOperation::Unbind:
		ScriptWriter << EX_RemoveMulticastDelegate;
		break;
	case EDelegateOperation::UnbindAll:
		ScriptWriter << EX_ClearMulticastDelegate;
		break;
	default:
		ULANG_UNREACHABLE();
	}
	if (EmitReflectedPropertyLValue(DelegateField->Context().Get(), nullptr, DelegateProperty) == EEmitResult::HasError)
	{
		return EEmitResult::HasError;
	}
	if (DelegateTemp)
	{
		EmitLocal(DelegateTemp);
	}
	return EEmitResult::HasNoReturn;
}

FProperty* FCodeGenerator::CreateDelegateTemp(UFunction* Signature)
{
	FName Name = GenerateNumberedVarName(VarNameReflectedTemp);
	while (!TargetFunction.IsUniqueChildLocalPropertyName(Name))
	{
		Name.SetNumber(Name.GetNumber() + 1);
	}
	FDelegateProperty* Temp = new FDelegateProperty(TargetContext.Struct, Name);
	Temp->SignatureFunction = Signature;
	AppendLocalProperty(Temp);
	return Temp;
}

FCodeGenerator::EEmitResult FCodeGenerator::EmitBindDelegate(const uLang::CExpressionBase* Callback, FProperty* DelegateTemp)
{
	// Blueprint's own bytecode for Create Event: EX_BindDelegate names the method and takes the object it is bound on. So
	// the callback must be a named Verse method, as a Blueprint event is; a function value held in a variable has no
	// statically known name and Blueprint cannot bind one either.
	const uLang::CExprIdentifierFunction* Identifier = uLang::AsNullable<uLang::CExprIdentifierFunction>(Callback);
	const FSolarisFunctionBindingData* Binding = Identifier && !Identifier->_bSuperQualified ? ClassDatabase.FindBindingDataForFunction(&Identifier->_Function, &Identifier->_Function._EnclosingScope) : nullptr;
	if (!Binding || Binding->bIsReflected || !Binding->GetUEFunctionNullable() || !Identifier->_Function.IsInstanceMember())
	{
		AppendGlitch(Callback, uLang::EDiagnostic::ErrAssembler_Unsupported,
			"A UE delegate binds a named method, as a Blueprint event does: pass the method itself (`OnHit`, or `Other.OnHit`), not a function value or a module function.");
		return EEmitResult::HasError;
	}
	SetupFunctionCallLinkDependency(Identifier->_Function, Identifier);

	ScriptWriter << EX_BindDelegate;
	ScriptWriter << Binding->GetCallTargetChecked()->GetFName();
	EmitLocal(DelegateTemp);
	if (const uLang::CExpressionBase* Context = Identifier->Context().Get())
	{
		return EmitExpression_Internal(Context, (FProperty*)EResultDestination::Stack);
	}
	if (TargetSelfProperty)
	{
		EmitLocal(TargetSelfProperty);
	}
	else
	{
		ScriptWriter << EX_Self;
	}
	return EEmitResult::HasNoReturn;
}

FCodeGenerator::EEmitResult FCodeGenerator::EmitReflectedPropertyLValue(const uLang::CExpressionBase* ContextExpr, FProperty* ContextTemp, FProperty* Property)
{
	// A bare EX_InstanceVariable on the member's object: the Validate wrapper of an r-value read would hide the address.
	FContextEmitter Context(*this);
	if (StartMemberContext(Context, ContextExpr, ContextTemp) == EEmitResult::HasError)
	{
		return EEmitResult::HasError;
	}
	ScriptWriter << EX_InstanceVariable;
	ScriptWriter << Property;
	return EEmitResult::HasNoReturn;
}

UFunction* FCodeGenerator::FindSuperCallTarget(UFunction* DeclaredFunction)
{
	// The nearest ancestor's implementation, found by name from the generated class's super class, as
	// UEdGraphSchema_K2::GetCallableParentFunction does. The declaration's own UFunction belongs to the class that
	// introduced the name (IsInheritedMemberName) and would skip a Blueprint ancestor's override.
	const FSolarisScopeBindingData* ClassBinding = Definition ? ClassDatabase.FindBindingDataForScope(&Definition->_EnclosingScope) : nullptr;
	const UClass* GeneratedClass = ClassBinding ? Cast<UClass>(ClassBinding->UEObject) : nullptr;
	const UClass* SuperClass = GeneratedClass ? GeneratedClass->GetSuperClass() : nullptr;
	UFunction* Target = SuperClass ? SuperClass->FindFunctionByName(DeclaredFunction->GetFName()) : nullptr;
	return Target ? Target : DeclaredFunction;
}

void FCodeGenerator::EmitFunctionOpcode(UFunction* Function, bool bSuperCall)
{
	// Blueprint's rule: anything not final dispatches by name. Events, so that Verse or Blueprint overrides in subclasses
	// are honored; Blueprint-defined functions, so that a recompiled class is found by name rather than through a pointer
	// into the class it replaced. A static UFunction (function library) is called on its class default object.
	// A super call is the exception (Blueprint's bIsParentContext): by name, Self's own override would be found again, so
	// the ancestor's UFunction is named itself.
	if (Function->HasAnyFunctionFlags(FUNC_Static))
	{
		ScriptWriter << EX_CallMath;
		ScriptWriter << Function;
	}
	else if (!bSuperCall && !Function->HasAnyFunctionFlags(FUNC_Final))
	{
		ScriptWriter << EX_VirtualFunction;
		ScriptWriter << Function->GetFName();
	}
	else
	{
		ScriptWriter << EX_FinalFunction;
		ScriptWriter << Function;
	}
}

FCodeGenerator::EEmitResult FCodeGenerator::EmitReflectedCall(UFunction* Function, FProperty* ContextTemp, TFunctionRef<EEmitResult(FContextEmitter&)> StartContext, TFunctionRef<EEmitResult()> EmitArguments, bool bSuperCall)
{
	// The call itself, for EmitReflectedInvocationImpl: the object (none for a static function), the opcode, the arguments.
	FContextEmitter ContextEmitter(*this);
	if (!Function->HasAnyFunctionFlags(FUNC_Static))
	{
		if (ContextTemp)
		{
			ContextEmitter.StartContext([this, ContextTemp]() { EmitLocal(ContextTemp); });
		}
		else if (StartContext(ContextEmitter) == EEmitResult::HasError)
		{
			return EEmitResult::HasError;
		}
	}
	EmitFunctionOpcode(Function, bSuperCall);
	if (EmitArguments() == EEmitResult::HasError)
	{
		return EEmitResult::HasError;
	}
	ScriptWriter << EX_EndFunctionParms;
	return EEmitResult::HasNoReturn;
}

FCodeGenerator::EEmitResult FCodeGenerator::StartMemberContext(FContextEmitter& ContextEmitter, const uLang::CExpressionBase* ContextExpr, FProperty* ContextTemp)
{
	// The object of a member access: a context already evaluated into a local, the context expression, or Self, which is a
	// local in a coroutine and otherwise the current object, needing no EX_Context at all.
	if (ContextTemp)
	{
		ContextEmitter.StartContext([this, ContextTemp]() { EmitLocal(ContextTemp); });
	}
	else if (ContextExpr)
	{
		return ContextEmitter.StartContext(ContextExpr, *Program);
	}
	else if (TargetSelfProperty)
	{
		ContextEmitter.StartContext([this]() { EmitLocal(TargetSelfProperty); });
	}
	return EEmitResult::HasNoReturn;
}

FCodeGenerator::EEmitResult FCodeGenerator::EmitReflectedMemberCall(UFunction* Function, const uLang::CExpressionBase* ContextExpr, FProperty* ContextTemp, TFunctionRef<EEmitResult()> EmitArguments)
{
	return EmitReflectedCall(Function, ContextTemp, [this, ContextExpr](FContextEmitter& ContextEmitter) { return StartMemberContext(ContextEmitter, ContextExpr, nullptr); }, EmitArguments, /*bSuperCall*/ false);
}

FCodeGenerator::EEmitResult FCodeGenerator::EmitReflectedGetterRead(const uLang::CExprIdentifierData* Expr, const Verse::BPVerseInterop::FReflectedPropertyPlan& Plan, FProperty* ResultDestination)
{
	// Blueprint reads a BlueprintGetter property through the getter, never directly (UK2Node_VariableGet::ExpandNode): the
	// read is a reflected call with no arguments, whose return value is the field's value.
	UFunction* Getter = Plan.Getter;
	if (!Plan.IsGetterUsable())
	{
		AppendGlitch(Expr, uLang::EDiagnostic::ErrAssembler_Unsupported,
			uLang::CUTF8String("The getter `%s` of `%s` does not return the property's type and nothing else.", TCHAR_TO_UTF8(*Getter->GetName()), TCHAR_TO_UTF8(*Plan.Property->GetName())));
		return EEmitResult::HasError;
	}
	const uLang::CExpressionBase* ContextExpr = Expr->Context().Get();
	auto EmitCall = [this, Getter, ContextExpr](FProperty* ContextTemp, TFunctionRef<EEmitResult()> EmitArguments)
	{
		return EmitReflectedMemberCall(Getter, ContextExpr, ContextTemp, EmitArguments);
	};
	return EmitReflectedInvocationImpl(Expr, Expr->GetResultType(*Program), Verse::BPVerseInterop::FReflectedCallPlan::Make(*Getter), {}, ContextExpr, EmitCall, ResultDestination);
}

FCodeGenerator::EEmitResult FCodeGenerator::EmitReflectedMemberAssignment(const uLang::CExprAssignment* Expr, const uLang::CExprIdentifierData& Target, FProperty* Property, FProperty* ResultDestination)
{
	// Blueprint's Set node on a reflected class member, as the property plan describes it (FReflectedPropertyPlan): a
	// BlueprintSetter property is written by calling the setter, and nothing else happens; any other write is direct, with
	// the plan's replication steps around it. The value of the assignment, when it is used, is a read of the member
	// afterwards, which is what the Set node's output pin is.
	const Verse::BPVerseInterop::FReflectedPropertyPlan Plan = Verse::BPVerseInterop::FReflectedPropertyPlan::Make(*Property);
	const uLang::CExpressionBase* ContextExpr = Target.Context().Get();
	if (UFunction* Setter = Plan.Setter)
	{
		if (!Plan.IsSetterUsable())
		{
			AppendGlitch(Expr, uLang::EDiagnostic::ErrAssembler_Unsupported,
				uLang::CUTF8String("The setter `%s` of `%s` does not take the property's type and nothing else.", TCHAR_TO_UTF8(*Setter->GetName()), TCHAR_TO_UTF8(*Property->GetName())));
			return EEmitResult::HasError;
		}
		const uLang::CExpressionBase* const Argument = Expr->Rhs().Get();
		auto EmitCall = [this, Setter, ContextExpr](FProperty* ContextTemp, TFunctionRef<EEmitResult()> EmitArguments)
		{
			return EmitReflectedMemberCall(Setter, ContextExpr, ContextTemp, EmitArguments);
		};
		if (EmitReflectedInvocationImpl(Expr, &Program->_voidType, Verse::BPVerseInterop::FReflectedCallPlan::Make(*Setter), MakeArrayView(&Argument, 1), ContextExpr, EmitCall, nullptr) == EEmitResult::HasError)
		{
			return EEmitResult::HasError;
		}
	}
	else
	{
		// The object once: with replication steps, a context other than Self is evaluated into a local they share with the write.
		FProperty* ContextTemp = nullptr;
		if (ContextExpr && Plan.HasWriteReplication() && ContextExpr->GetNodeType() != uLang::EAstNodeType::Identifier_Self)
		{
			ContextTemp = CreateLocalTemp(VarNameExprResultStack, ContextExpr->GetResultType(*Program), Expr);
			EmitLetLocal(ContextTemp);
			if (EmitExpression_Internal(ContextExpr, (FProperty*)EResultDestination::Stack) == EEmitResult::HasError)
			{
				return EEmitResult::HasError;
			}
		}
		auto EmitHook = [this, Expr, ContextExpr, ContextTemp](UFunction* Function, TFunctionRef<EEmitResult()> EmitArguments)
		{
			EmitLetLocal(CreateLocalTemp(VarNameInvokeSureResultDummy, &Program->_voidType, Expr));
			return EmitReflectedMemberCall(Function, ContextExpr, ContextTemp, EmitArguments);
		};
		auto NoArguments = []() { return EEmitResult::HasNoReturn; };
		if (Plan.FlushNetDormancy && EmitHook(Plan.FlushNetDormancy, NoArguments) == EEmitResult::HasError)
		{
			return EEmitResult::HasError;
		}

		// The write goes through a reference to the member, as any assignment's does (EmitLValueReference): the object,
		// the hooks' local when they evaluated it, stays alive while the right operand runs, and the store saves the member
		// for the transaction and moves the value in (EmitSetCall), narrowed to the member's UE type when it converts.
		FProperty* ReferenceProperty = CreateReferenceTemp(&Target);
		if (EmitClassFieldLValueReference(ReferenceProperty, Target, /*bDeferAccessors*/ true, ContextTemp) == EEmitResult::HasError)
		{
			return EEmitResult::HasError;
		}
		FProperty* SourceProperty = EmitAssignmentSource(Expr, Plan.Conversion ? Property : nullptr, nullptr);
		if (!SourceProperty)
		{
			return EEmitResult::HasError;
		}
		EmitSetCall(ReferenceProperty, SourceProperty);

		if (Plan.MarkPropertyDirty && EmitHook(Plan.MarkPropertyDirty, [this, ContextTemp, Property]()
			{
				if (ContextTemp)
				{
					EmitLocal(ContextTemp);
				}
				else
				{
					EmitSelf();
				}
				ScriptWriter << EX_NameConst;
				ScriptWriter << Property->GetFName();
				return EEmitResult::HasNoReturn;
			}) == EEmitResult::HasError)
		{
			return EEmitResult::HasError;
		}
		if (Plan.RepNotify && EmitHook(Plan.RepNotify, NoArguments) == EEmitResult::HasError)
		{
			return EEmitResult::HasError;
		}
	}
	if (ResultDestination)
	{
		return EmitExpression_Internal(&Target, ResultDestination);
	}
	return EEmitResult::HasNoReturn;
}

bool FCodeGenerator::CanEmitMessageLiteral(const uLang::CExprInvocation* Expr)
{
	const uLang::CExpressionBase* Argument = Expr->GetArgument().Get();
	if (!Argument || Argument->GetNodeType() != uLang::EAstNodeType::Invoke_MakeTuple)
	{
		return false;
	}
	const uLang::CExprMakeTuple& ArgTuple = static_cast<const uLang::CExprMakeTuple&>(*Argument);
	if (ArgTuple.SubExprNum() != 2)
	{
		return false;
	}
	for (const uLang::TSRef<uLang::CExpressionBase>& SubExpr : ArgTuple.GetSubExprs())
	{
		if (SubExpr->GetNodeType() != uLang::EAstNodeType::Literal_String)
		{
			return false;
		}
		// EmitStringConst cannot encode embedded zeroes
		const uLang::CUTF8String& String = static_cast<const uLang::CExprString&>(*SubExpr)._String;
		if (memchr(String.AsCString(), 0, String.ByteLen()))
		{
			return false;
		}
	}

	const uLang::CFunction& CalleeFunction = Expr->GetCallee().As<uLang::CExprIdentifierFunction>()->_Function;
	const FSolarisFunctionBindingData* FunctionBindingData = ClassDatabase.FindBindingDataForFunction(&CalleeFunction, &CalleeFunction._EnclosingScope);
	return FunctionBindingData && FunctionBindingData->GetUEFunctionNullable();
}

void FCodeGenerator::EmitMessageLiteral(const uLang::CExprInvocation* Expr)
{
	// Emitting the call as a direct EX_FinalFunction with the argument tuple constructed in place
	// from inline string constants avoids the temporaries and serialized field references of the
	// generic invocation path which impacted UEFN level load times for projects with many
	// <localizes> definitions
	const uLang::CExprMakeTuple& ArgTuple = static_cast<const uLang::CExprMakeTuple&>(*Expr->GetArgument());
	const uLang::CUTF8String& Key = static_cast<const uLang::CExprString&>(*ArgTuple.GetSubExprs()[0])._String;
	const uLang::CUTF8String& Text = static_cast<const uLang::CExprString&>(*ArgTuple.GetSubExprs()[1])._String;

	const uLang::CFunction& CalleeFunction = Expr->GetCallee().As<uLang::CExprIdentifierFunction>()->_Function;
	UFunction* MakeMessageLiteralFunction = ClassDatabase.FindBindingDataForFunction(&CalleeFunction, &CalleeFunction._EnclosingScope)->GetUEFunctionChecked();

	// The native function takes its whole params tuple as a single struct parameter
	const FStructProperty* ArgumentProperty = CastField<FStructProperty>(MakeMessageLiteralFunction->ChildProperties);
	ULANG_ASSERT(ArgumentProperty && ArgumentProperty->HasAllPropertyFlags(CPF_Parm) && !ArgumentProperty->HasAnyPropertyFlags(CPF_ReturnParm));
	UScriptStruct* ArgumentStruct = ArgumentProperty->Struct;
	int32 FieldCount = 0;
	for (FField* Field = ArgumentStruct->ChildProperties; Field; Field = Field->Next, ++FieldCount)
	{
		const FVerseStringProperty* StringField = ExactCastField<FVerseStringProperty>(Field);
		ULANG_ASSERT(StringField && StringField->ArrayDim == 1 && !StringField->HasAnyPropertyFlags(CPF_Transient | CPF_EditorOnly));
	}
	ULANG_ASSERT(FieldCount == 2);

	UFunction* MakeLiteralFunction = USolarisMathLibrary_String::StaticClass()->FindFunctionByName(GET_FUNCTION_NAME_CHECKED(USolarisMathLibrary_String, MakeLiteral));
	ULANG_ASSERT(MakeLiteralFunction);

	FContextEmitter ContextEmitter(*this);
	EmitFunctionContext(ContextEmitter, nullptr, &CalleeFunction, MakeMessageLiteralFunction);

	ScriptWriter << EX_FinalFunction;
	ScriptWriter << MakeMessageLiteralFunction;

	ScriptWriter << EX_StructConst;
	ScriptWriter << static_cast<UObject*>(ArgumentStruct);
	ScriptWriter << ArgumentStruct->GetStructureSize();
	for (const uLang::CUTF8String* Literal : {&Key, &Text})
	{
		ScriptWriter << EX_CallMath;
		ScriptWriter << MakeLiteralFunction;
		EmitStringConst(*Literal);
		ScriptWriter << EX_EndFunctionParms;
	}
	ScriptWriter << EX_EndStructConst;

	ScriptWriter << EX_EndFunctionParms;
	ContextEmitter.CloseContext();
}

AUTORTFM_DISABLE static bool IsEmptyTupleType(const uLang::CTypeBase* Type)
{
	const uLang::CTupleType* TupleType = Type->GetNormalType().AsNullable<uLang::CTupleType>();
	return TupleType && TupleType->Num() == 0;
}

FCodeGenerator::EEmitResult FCodeGenerator::EmitInvocationIntrinsicArguments(const uLang::CExprInvocation* Expr, int32 NumInputParameters, FProperty** OutRemoverReferenceProperty)
{
	using namespace uLang;
	const CExprIdentifierFunction* CalleeIdentifier = AsNullable<CExprIdentifierFunction>(Expr->GetCallee());
	const bool bIsMapRemoveKey = CalleeIdentifier && (&CalleeIdentifier->_Function == Program->_MapRemoveKey || &CalleeIdentifier->_Function == Program->_WeakMapRemoveKey);
	const TSPtr<CExpressionBase>& Argument = Expr->GetArgument();
	if (Argument->GetNodeType() == EAstNodeType::Invoke_MakeTuple)
	{
		const CExprMakeTuple& Arguments = static_cast<const CExprMakeTuple&>(*Argument);
		// The operands after an `op=`'s `set` operand (or `_MapRemoveKey`'s map operand) are evaluated beforehand when
		// the target goes through a container: the intrinsic checks the containers when it steps the target, and
		// nothing may run between the check and the write. Without a container, nothing the operands do can move the
		// location.
		bool bAfterSet = false;
		const int32 NumSubExprs = Arguments.SubExprNum();
		for (int32 ArgIndex = 0; ArgIndex < NumSubExprs; ++ArgIndex)
		{
			uLang::CExpressionBase* ArgumentExpr = Arguments.GetSubExprs()[ArgIndex];
			// A zero-argument extension method lowers `Receiver.Method()` to `MakeTuple(Receiver, MakeTuple())`.
			// Drop trailing empty-tuple arguments omitted by the UFunction, still evaluating any subexpressions in order ahead of the call.
			if (ArgIndex >= NumInputParameters && IsEmptyTupleType(ArgumentExpr->GetResultType(*Program)))
			{
				FScopedScriptLayer TempLayer(ScriptWriter);
				if (EmitExpression_Internal(ArgumentExpr, (FProperty*)EResultDestination::None) == EEmitResult::HasError)
				{
					return EEmitResult::HasError;
				}
				continue;
			}

			EEmitResult Result;
			if (bAfterSet)
			{
				FProperty* OperandProperty = CreateLocalTemp(VarNameRightHandSide, ArgumentExpr->GetResultType(*Program), ArgumentExpr);
				EmitLocal(OperandProperty);
				FScopedScriptLayer TempLayer(ScriptWriter);
				Result = EmitExpression_Internal(ArgumentExpr, OperandProperty);
			}
			else if (bIsMapRemoveKey && ArgIndex == 0)
			{
				FProperty* MapReferenceProperty = nullptr;
				Result = EmitSetOperand(ArgumentExpr, /*bDeferAccessors*/ false, (FProperty*)EResultDestination::Stack, &MapReferenceProperty);
				const FClassVarAccessExpressions::FAccess* CallInfo = ClassVarAccessExpressions.CallProxy.Find(ArgumentExpr);
				if (OutRemoverReferenceProperty && MapReferenceProperty && CallInfo && CallInfo->bIsWrite)
				{
					*OutRemoverReferenceProperty = MapReferenceProperty;
				}
				bAfterSet = IsLValueInContainer(*ArgumentExpr);
			}
			else
			{
				Result = EmitExpression_Internal(ArgumentExpr, (FProperty*)EResultDestination::Stack);
				bAfterSet = ArgumentExpr->GetNodeType() == EAstNodeType::Invoke_Set
					&& IsLValueInContainer(*static_cast<const CExprSet&>(*ArgumentExpr).Operand());
			}
			if (Result == EEmitResult::HasError)
			{
				return EEmitResult::HasError;
			}
		}
		return EEmitResult::HasNoReturn;
	}
	if (const CTupleType* ArgumentType = Argument->GetResultType(*Program)->GetNormalType().AsNullable<CTupleType>())
	{
		if (ArgumentType->Num() == 0 && NumInputParameters == 0)
		{
			FScopedScriptLayer TempLayer(ScriptWriter);
			return EmitExpression_Internal(Argument, (FProperty*)EResultDestination::None);
		}
		return EmitInvocationIntrinsicSingleArgumentTuple(Argument, ArgumentType, NumInputParameters);
	}
	EEmitResult Result = EmitExpression_Internal(Argument, (FProperty*)EResultDestination::Stack);
	if (Result == EEmitResult::HasError)
	{
		return EEmitResult::HasError;
	}
	return EEmitResult::HasNoReturn;
}

FCodeGenerator::EEmitResult FCodeGenerator::EmitInvocationIntrinsicSingleArgumentTuple(
	const uLang::CExpressionBase* Argument,
	const uLang::CTupleType* ArgumentType,
	int32 NumInputParameters)
{
	FProperty* Temp = CreateLocalTemp(VarNameArgsTuple, ArgumentType, Argument);
	{
		FScopedScriptLayer TempLayer(ScriptWriter);
		EEmitResult Result = EmitExpression_Internal(Argument, Temp);
		if (Result == EEmitResult::HasError)
		{
			return EEmitResult::HasError;
		}
	}
	const FSolarisScopeBindingDataSimple* ArgumentBindingData = ClassDatabase.FindBindingDataForTuple(TargetFunction.Function->GetOutermost(), ArgumentType);
	ULANG_ASSERT(ArgumentBindingData);
	UStruct* ArgumentStruct = ArgumentBindingData->UEObject;
	ULANG_ASSERT(ArgumentStruct);
	int32 ElementIndex = 0;
	for (FField* Field = ArgumentStruct->ChildProperties; Field; Field = Field->Next, ++ElementIndex)
	{
		if (ElementIndex >= NumInputParameters && ElementIndex < ArgumentType->Num() && IsEmptyTupleType((*ArgumentType)[ElementIndex]))
		{
			continue;
		}
		EmitLocalStructMember(Field, Temp);
	}
	return EEmitResult::HasNoReturn;
}

FCodeGenerator::EEmitResult FCodeGenerator::EmitFunctionContext(FContextEmitter& ContextEmitter, const uLang::CExpressionBase* ContextExpr, const uLang::CFunction* Function, UFunction* UEFunction)
{
	if (ContextExpr)
	{
		return ContextEmitter.StartContext(ContextExpr, *Program);
	}
	// For module level functions, we use the CDO for our context (it acts as a singleton)
	else if (Function->GetParentScope()->GetLogicalScope().GetKind() == uLang::CScope::EKind::Module)
	{
		const FSolarisScopeBindingData* BindingData = ClassDatabase.FindBindingDataForScope(Function->GetParentScope());
		ULANG_ASSERTF(BindingData, "Attempt to emit function context without associated binding data.");

		EnsureAssembleBeforeLinkTimeEvaluation(BindingData);

		ContextEmitter.StartContext(UEFunction->GetOuterUClass());
	}
	else if (TargetSelfProperty)
	{
		ContextEmitter.StartContext([this]() { EmitLocal(TargetSelfProperty); });
	}
	else if (IsTargetCoroutine())
	{
		ContextEmitter.StartContext(UEFunction->GetOwnerClass());
	}
	return EEmitResult::HasNoReturn;
}

FCodeGenerator::EEmitResult FCodeGenerator::EmitShortCircuitAnd(const uLang::CExprBinaryOp* Expr, FProperty* ResultDestination)
{
	AssertResultDestinationIsNotStack(ResultDestination);

	EEmitResult Result;

	// Evaluate Lhs without storing the result; we're just interested in whether it fails.
	// If it does fail, we just let it jump to the outer failure context.
	Result = EmitExpression_Internal(Expr->Lhs().Get(), nullptr);
	if (Result == EEmitResult::HasError)
	{
		return EEmitResult::HasError;
	}

	// Evaluate Rhs into the result destination - that's the result.
	Result = EmitExpression_Internal(Expr->Rhs().Get(), ResultDestination);
	if (Result == EEmitResult::HasError)
	{
		return EEmitResult::HasError;
	}

	return Result;
}

bool FCodeGenerator::MayWriteStmState(const uLang::CExpressionBase* Expr)
{
	using namespace uLang;
	if (!Expr)
	{
		return false;
	}
	if (ClassVarAccessExpressions.MakeProxy.Contains(Expr)
		|| ClassVarAccessExpressions.CallProxy.Contains(Expr)
		|| ClassVarAccessExpressions.StructMember.Contains(Expr))
	{
		return true;
	}

	switch (Expr->GetNodeType())
	{
	case EAstNodeType::Literal_Logic:
	case EAstNodeType::Literal_Number:
	case EAstNodeType::Literal_Char:
	case EAstNodeType::Literal_String:
	case EAstNodeType::Literal_Enum:
	case EAstNodeType::Literal_Type:
	case EAstNodeType::Identifier_Class:
	case EAstNodeType::Identifier_Enum:
	case EAstNodeType::Identifier_Function:
	case EAstNodeType::Identifier_TypeAlias:
	case EAstNodeType::Identifier_TypeVariable:
	case EAstNodeType::Identifier_Self:
	case EAstNodeType::Invoke_TypeTypeFormer:
	case EAstNodeType::Invoke_ArrayFormer:
	case EAstNodeType::Invoke_GeneratorFormer:
	case EAstNodeType::Invoke_MapFormer:
	case EAstNodeType::Invoke_OptionFormer:
	case EAstNodeType::Invoke_Subtype:
	case EAstNodeType::Invoke_TupleType:
	case EAstNodeType::Invoke_Arrow:
	case EAstNodeType::Definition_Class:
	case EAstNodeType::Definition_Using:
	case EAstNodeType::External:
		return false;

	case EAstNodeType::Invoke_PointerToReference:
		return MayWriteStmState(static_cast<const CExprPointerToReference*>(Expr)->Operand().Get());
	case EAstNodeType::Invoke_ReferenceToValue:
		return MayWriteStmState(static_cast<const CExprReferenceToValue*>(Expr)->Operand().Get());
	case EAstNodeType::Ir_ConvertToDynamic:
		return MayWriteStmState(static_cast<const CIrConvertToDynamic*>(Expr)->Operand().Get());
	case EAstNodeType::Ir_ConvertFromDynamic:
		return MayWriteStmState(static_cast<const CIrConvertFromDynamic*>(Expr)->Operand().Get());

	case EAstNodeType::Identifier_Data:
	{
		const CExprIdentifierData& Data = static_cast<const CExprIdentifierData&>(*Expr);
		if (Data.Context().IsValid() && MayWriteStmState(Data.Context().Get()))
		{
			return true;
		}
		const FProperty* Property = MaybeFindPropertyForDataDef(Data._DataDefinition);
		if (!Property)
		{
			return false;
		}
		if (Property->HasGetter())
		{
			return true;
		}
		return IsClassField(Data._DataDefinition)
			&& Property->GetOwner<UClass>()
			&& IsReflectedDataMember(ClassDatabase, Data._DataDefinition)
			&& Verse::BPVerseInterop::FindBlueprintAccessor(*Property, /*bSetter*/ false) != nullptr;
	}

	case EAstNodeType::Definition_Data:
	{
		const CExprDataDefinition& DataDef = static_cast<const CExprDataDefinition&>(*Expr);
		if (DataDef._DataMember->IsVar())
		{
			return true;
		}
		return DataDef.Value().IsValid() && MayWriteStmState(DataDef.Value().Get());
	}

	case EAstNodeType::Invoke_TupleElement:
		return MayWriteStmState(static_cast<const CExprTupleElement*>(Expr)->_TupleExpr.Get());

	case EAstNodeType::Invoke_MakeNamed:
	{
		const CExprMakeNamed& MakeNamed = static_cast<const CExprMakeNamed&>(*Expr);
		return MakeNamed.GetValue().IsValid() && MayWriteStmState(MakeNamed.GetValue().Get());
	}

	case EAstNodeType::Invoke_MakeTuple:
	{
		const CExprMakeTuple& MakeTuple = static_cast<const CExprMakeTuple&>(*Expr);
		for (const CExpressionBase* SubExpr : MakeTuple.GetSubExprs())
		{
			if (MayWriteStmState(SubExpr))
			{
				return true;
			}
		}
		return false;
	}

	case EAstNodeType::Invoke_MakeArray:
	{
		const CExprMakeArray& MakeArray = static_cast<const CExprMakeArray&>(*Expr);
		for (const CExpressionBase* SubExpr : MakeArray.GetSubExprs())
		{
			if (MayWriteStmState(SubExpr))
			{
				return true;
			}
		}
		return false;
	}

	case EAstNodeType::Invoke_MakeMap:
	{
		const CExprMakeMap& MakeMap = static_cast<const CExprMakeMap&>(*Expr);
		for (const CExpressionBase* PairExpr : MakeMap.GetSubExprs())
		{
			if (PairExpr->GetNodeType() != EAstNodeType::Literal_Function)
			{
				return true;
			}
			const CExprFunctionLiteral& Pair = static_cast<const CExprFunctionLiteral&>(*PairExpr);
			if (MayWriteStmState(Pair.Domain().Get()) || MayWriteStmState(Pair.Range().Get()))
			{
				return true;
			}
		}
		return false;
	}

	case EAstNodeType::Invoke_MakeRange:
	{
		const CExprMakeRange& MakeRange = static_cast<const CExprMakeRange&>(*Expr);
		return MayWriteStmState(MakeRange._Lhs.Get()) || MayWriteStmState(MakeRange._Rhs.Get());
	}

	case EAstNodeType::Invoke_MakeOption:
	{
		const CExprMakeOption& MakeOption = static_cast<const CExprMakeOption&>(*Expr);
		return MakeOption.Operand().IsValid() && MayWriteStmState(MakeOption.Operand().Get());
	}

	case EAstNodeType::Flow_CodeBlock:
	{
		const CExprCodeBlock& Block = static_cast<const CExprCodeBlock&>(*Expr);
		for (const TSRef<CExpressionBase>& SubExpr : Block.GetSubExprs())
		{
			if (MayWriteStmState(SubExpr.Get()))
			{
				return true;
			}
		}
		return false;
	}

	case EAstNodeType::Flow_Let:
	{
		const CExprLet& Let = static_cast<const CExprLet&>(*Expr);
		for (const TSRef<CExpressionBase>& SubExpr : Let.GetSubExprs())
		{
			if (MayWriteStmState(SubExpr.Get()))
			{
				return true;
			}
		}
		return false;
	}

	case EAstNodeType::Invoke_ShortCircuitAnd:
	{
		const CExprBinaryOp& And = static_cast<const CExprBinaryOp&>(*Expr);
		return MayWriteStmState(And.Lhs().Get()) || MayWriteStmState(And.Rhs().Get());
	}

	case EAstNodeType::Invoke_ShortCircuitOr:
	{
		const CExprShortCircuitOr& Or = static_cast<const CExprShortCircuitOr&>(*Expr);
		return MayWriteStmState(Or.Lhs().Get()) || MayWriteStmState(Or.Rhs().Get());
	}

	case EAstNodeType::Invoke_LogicalNot:
		return MayWriteStmState(static_cast<const CExprLogicalNot*>(Expr)->Operand().Get());

	case EAstNodeType::Flow_If:
	{
		const CExprIf& If = static_cast<const CExprIf&>(*Expr);
		if (If._bIsFilter || MayWriteStmState(If.GetCondition()))
		{
			return true;
		}
		if (If.GetThenClause() && MayWriteStmState(If.GetThenClause()))
		{
			return true;
		}
		if (If.GetElseClause() && MayWriteStmState(If.GetElseClause()))
		{
			return true;
		}
		return false;
	}

	case EAstNodeType::Invoke_Type:
	{
		const CExprInvokeType& InvokeType = static_cast<const CExprInvokeType&>(*Expr);
		if (InvokeType._TypeAst.IsValid() && MayWriteStmState(InvokeType._TypeAst.Get()))
		{
			return true;
		}
		return MayWriteStmState(InvokeType._Argument.Get());
	}

	case EAstNodeType::Invoke_Invocation:
	case EAstNodeType::Invoke_UnaryArithmetic:
	case EAstNodeType::Invoke_BinaryArithmetic:
	case EAstNodeType::Invoke_Comparison:
	case EAstNodeType::Invoke_QueryValue:
	{
		const CExprInvocation& Invocation = static_cast<const CExprInvocation&>(*Expr);
		const CFunctionType* FunctionType = Invocation.GetResolvedCalleeType();
		if (!FunctionType || FunctionType->GetEffects()[EEffect::suspends])
		{
			return true;
		}
		if (Invocation.GetResultType(*Program)->GetNormalType().IsA<CReferenceType>())
		{
			return true;
		}
		const CExpressionBase& Callee = *Invocation.GetCallee();
		if (Callee.GetNodeType() != EAstNodeType::Identifier_Function)
		{
			return true;
		}
		const CExprIdentifierFunction& CalleeId = static_cast<const CExprIdentifierFunction&>(Callee);
		const CFunction& Function = CalleeId._Function;
		if (CalleeId.Context().IsValid() && MayWriteStmState(CalleeId.Context().Get()))
		{
			return true;
		}
		if (MayWriteStmState(Invocation.GetArgument().Get()))
		{
			return true;
		}

		if (Function.HasAttributeClass(Program->_intrinsicClass, *Program))
		{
			return FunctionType->GetEffects()[EEffect::writes];
		}

		if (!CalleeId.Context().IsValid())
		{
			if (const IVerseNativeModule::FExtraIntrinsic* ExtraIntrinsic = IntrinsicSemanticToUnrealFunctionMap.ExtraFunctionMap.Find(&Function))
			{
				return !ExtraIntrinsic->Function || ExtraIntrinsic->bMayWriteState;
			}
		}

		return true;
	}

	default:
		return true;
	}
}

FCodeGenerator::EEmitResult FCodeGenerator::EmitShortCircuitOr(const uLang::CExprShortCircuitOr* Expr, FProperty* ResultDestination)
{
	AssertResultDestinationIsNotStack(ResultDestination);

	EEmitResult Result;

	if(!bCodegenUsingAutoRTFM)
	{
		const bool bNeedsStm = ResultDestination != (FProperty*)EResultDestination::None || MayWriteStmState(Expr->Lhs().Get());

		// Evaluate the Lhs to the result destination inside a failure context.
		ScriptWriter.BeginFailureContext();
		if (bNeedsStm)
		{
			FScopedScriptLayer TempLayer(ScriptWriter);
			EmitIrStmBegin();
		}

		Result = EmitExpression_Internal(Expr->Lhs().Get(), ResultDestination);
		FScriptWriter::FailureLabelArrayType FailureSkipLabels;
		ScriptWriter.EndFailureContext(FailureSkipLabels);
		if (Result == EEmitResult::HasError)
		{
			return EEmitResult::HasError;
		}

		// If the Lhs didn't fail, jump past evaluating the Rhs.
		if (bNeedsStm)
		{
			EmitIrStmCommit();
		}
		ScriptWriter << EX_Jump;
		FScriptWriter::LabelId EndJumpPatchLabel = ScriptWriter.EmitJumpTarget();

		// Emit the jump target for Lhs failure.
		ScriptWriter.CommitJumps(FailureSkipLabels);
		if (bNeedsStm)
		{
			EmitIrStmRollback();
		}

		// Compute Rhs into the result destination - that's the result
		Result = EmitExpression_Internal(Expr->Rhs().Get(), ResultDestination);
		if (Result == EEmitResult::HasError)
		{
			return EEmitResult::HasError;
		}

		// Emit the jump target used to skip the Rhs evaluation.
		ScriptWriter.CommitJump(EndJumpPatchLabel);
	}
	else
	{
		int32 LhsTransactionId = NextTransactionId++;
		ScriptWriter << EX_AutoRtfmTransact;
		ScriptWriter << LhsTransactionId;
		FScriptWriter::LabelId AbortLabel = ScriptWriter.EmitJumpTarget();

		Result = EmitExpression_Internal(Expr->Lhs().Get(), ResultDestination);
		if (Result == EEmitResult::HasError)
		{
			return EEmitResult::HasError;
		}

		ScriptWriter << EX_AutoRtfmStopTransact;
		ScriptWriter << LhsTransactionId;
		ScriptWriter << EAutoRtfmStopTransactMode::GracefulExit;

		// if we get here then LHS succeeded, so jump over the RHS
		ScriptWriter << EX_Jump;
		FScriptWriter::LabelId EndLabel = ScriptWriter.EmitJumpTarget();

		// we jump here if the LHS aborts
		ScriptWriter.CommitJump(AbortLabel);

		// Compute Rhs into the result destination - that's the result
		Result = EmitExpression_Internal(Expr->Rhs().Get(), ResultDestination);
		if (Result == EEmitResult::HasError)
		{
			return EEmitResult::HasError;
		}

		// Emit the jump target used to skip the Rhs evaluation.
		ScriptWriter.CommitJump(EndLabel);
	}

	return Result;
}

FCodeGenerator::EEmitResult FCodeGenerator::EmitLogicalNot(const uLang::CExprLogicalNot* Expr, FProperty* ResultDestination)
{
	AssertResultDestinationIsNotStack(ResultDestination);

	EEmitResult Result = EEmitResult::HasError;

	if(!bCodegenUsingAutoRTFM)
	{
		const bool bNeedsStm = MayWriteStmState(Expr->Operand().Get());

		// Emit the value expression in a failure context.
		ScriptWriter.BeginFailureContext();
		if (bNeedsStm)
		{
			FScopedScriptLayer TempLayer(ScriptWriter);
			EmitIrStmBegin();
		}

		Result = EmitExpression_Internal(Expr->Operand(), (FProperty*)EResultDestination::None);
		FScriptWriter::FailureLabelArrayType FailureSkipLabels;
		ScriptWriter.EndFailureContext(FailureSkipLabels);
		if (Result == EEmitResult::HasError)
		{
			return EEmitResult::HasError;
		}

		// Not sub-expression did not fail

		//~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~
		// Change it to fail and jump to end of enclosing failure context
		if (bNeedsStm)
		{
			EmitIrStmRollback(false); // There will be a later rollback that does the decrement
		}

		ScriptWriter << EX_Jump;
		if (!ScriptWriter.EmitFailureContextJumpTarget())
		{
			AppendGlitch(Expr, uLang::EDiagnostic::ErrAssembler_Internal, "Failed to emit jump target.");
			return EEmitResult::HasError;
		}

		//~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~
		// Jump target if not sub-expression fails - catch it and change it to non-fail
		ScriptWriter.CommitJumps(FailureSkipLabels);
		if (bNeedsStm)
		{
			EmitIrStmRollback(); // Need Rollback since sub expression failed and should be rolled back.
		}
	}
	else
	{
		int32 TransactionId = NextTransactionId++;
		ScriptWriter << EX_AutoRtfmTransact;
		ScriptWriter << TransactionId;
		FScriptWriter::LabelId FailLabel = ScriptWriter.EmitJumpTarget();

		Result = EmitExpression_Internal(Expr->Operand(), (FProperty*)EResultDestination::None);
		if (Result == EEmitResult::HasError)
		{
			return EEmitResult::HasError;
		}

		// we get here on success, so abort the transaction and then propagate the abort to the outer transaction
		ScriptWriter << EX_AutoRtfmStopTransact;
		ScriptWriter << TransactionId;
		ScriptWriter << EAutoRtfmStopTransactMode::AbortingExitAndAbortParent;

		// go here on abort
		ScriptWriter.CommitJump(FailLabel);
	}

	if (ResultDestination)
	{
		// If the subexpression failed, yield false.
		EmitLetLocal(ResultDestination);
		ScriptWriter << EX_False;
	}

	return Result;
}

FCodeGenerator::EEmitResult FCodeGenerator::EmitMakeOption(const uLang::CExprMakeOption* Expr, FProperty* ResultDestination)
{
	AssertResultDestinationIsNotStack(ResultDestination);

	if (Expr->Operand().IsValid())
	{
		EEmitResult Result = EEmitResult::HasError;

		int32 TransactionId = -1;
		FScriptWriter::LabelId JumpToAbortLabel = FScriptWriter::LabelId::Unspecified;

		if(!bCodegenUsingAutoRTFM)
		{
			ScriptWriter.BeginFailureContext();
			{
				FScopedScriptLayer TempLayer(ScriptWriter);
				EmitIrStmBegin();
			}
		}
		else
		{
			TransactionId = NextTransactionId++;
			
			{
				FScopedScriptLayer TempLayer(ScriptWriter);
				ScriptWriter << EX_AutoRtfmTransact;
				ScriptWriter << TransactionId;
				JumpToAbortLabel = ScriptWriter.EmitJumpTarget();
			}
		}

		if (ResultDestination)
		{
			EmitLetLocal(ResultDestination);
			Result = EmitMakeOptionFromValue(ResultDestination, [this, Expr]()
			{
				return EmitExpression_Internal(Expr->Operand(), (FProperty*)EResultDestination::Stack);
			});
		}
		else
		{
			Result = EmitExpression_Internal(Expr->Operand(), (FProperty*)EResultDestination::None);
		}
		EmitIrStmCommit();

		FScriptWriter::FailureLabelArrayType FailureSkipLabels;
		FScriptWriter::LabelId JumpToEndLabel = FScriptWriter::LabelId::Unspecified;
		if(!bCodegenUsingAutoRTFM)
		{
			ScriptWriter.EndFailureContext(FailureSkipLabels);
		}
		else
		{
			ScriptWriter << EX_AutoRtfmStopTransact;
			ScriptWriter << TransactionId;
			ScriptWriter << EAutoRtfmStopTransactMode::GracefulExit;

			// if we get here then the transaction succeeded, jump over the abort handler
			ScriptWriter << EX_Jump;
			JumpToEndLabel = ScriptWriter.EmitJumpTarget();
		}

		if (Result == EEmitResult::HasError)
		{
			return EEmitResult::HasError;
		}

		if(!bCodegenUsingAutoRTFM)
		{
			// Handle failure if any can occur
			if (FailureSkipLabels.Num())
			{
				ScriptWriter << EX_Jump;
				FScriptWriter::LabelId EndLabel = ScriptWriter.EmitJumpTarget();
				ScriptWriter.CommitJumps(FailureSkipLabels);
				EmitIrStmRollback(false);
				if (ResultDestination)
				{
					// Handle failure by yielding an unset value.
					EmitLetLocal(ResultDestination);
					EmitOptionUnset(ResultDestination);
				}
				ScriptWriter.CommitJump(EndLabel);
			}
			--_StmDepth;
		}
		else
		{
			// we jump to here if the transaction aborts
			ScriptWriter.CommitJump(JumpToAbortLabel);
			if (ResultDestination)
			{
				// Handle failure by yielding an unset value.
				EmitLetLocal(ResultDestination);
				EmitOptionUnset(ResultDestination);
			}
			ScriptWriter.CommitJump(JumpToEndLabel);
		}

		return Result;
	}
	else if (ResultDestination)
	{
		// If there is no value expression, just yield an unset value.
		EmitLetLocal(ResultDestination);
		EmitOptionUnset(ResultDestination);
	}

	return EEmitResult::HasNoReturn;
}

FCodeGenerator::EEmitResult FCodeGenerator::EmitMakeArray(const uLang::CExprMakeArray* Expr, FProperty* ResultDestination)
{
	AssertResultDestinationIsNotStack(ResultDestination);
	auto EmitSubExpressions = [&](EResultDestination Destination)
	{
		for (const uLang::CExpressionBase* ElementExpr : Expr->GetSubExprs())
		{
			if (EmitExpression_Internal(ElementExpr, (FProperty*)Destination) == EEmitResult::HasError)
			{
				return EEmitResult::HasError;
			}
		}
		return EEmitResult::HasNoReturn;
	};

	if (!ResultDestination)
	{
		if (EmitSubExpressions(EResultDestination::None) == EEmitResult::HasError)
		{
			return EEmitResult::HasError;
		}
	}
	else if (FVerseStringProperty* StringResultDestination = ExactCastField<FVerseStringProperty>(ResultDestination))
	{
		UFunction* MakeFunction = USolarisMathLibrary_String::StaticClass()->FindFunctionByName(GET_FUNCTION_NAME_CHECKED(USolarisMathLibrary_String, Make));
		ULANG_ASSERT(MakeFunction);
		ScriptWriter << EX_CallMath;
		ScriptWriter << MakeFunction;
		EmitLocal(StringResultDestination);
		if (EmitSubExpressions(EResultDestination::Stack) == EEmitResult::HasError)
		{
			return EEmitResult::HasError;
		}
		ScriptWriter << EX_EndFunctionParms;
	}
	else
	{
		ScriptWriter << EX_SetArray;
		EmitLocal(ResultDestination);
		if (EmitSubExpressions(EResultDestination::Stack) == EEmitResult::HasError)
		{
			return EEmitResult::HasError;
		}
		ScriptWriter << EX_EndArray;
	}
	return EEmitResult::HasNoReturn;
}

FCodeGenerator::EEmitResult FCodeGenerator::EmitMakeMap(const uLang::CExprMakeMap* Expr, FProperty* ResultDestination)
{
	AssertResultDestinationIsNotStack(ResultDestination);

	FProperty* SubexpressionDestination = (FProperty*)EResultDestination::None;
	if (ResultDestination)
	{
		SubexpressionDestination = (FProperty*)EResultDestination::Stack;

		// Use USolarisMapLibrary::InitMap to initialize the destination map. This function is very
		// similar to EX_SetMap, but preserves the order of the resulting map in the presence of
		// duplicate keys.
		UFunction* InitMapFunction = USolarisMapLibrary::StaticClass()->FindFunctionByName(GET_FUNCTION_NAME_CHECKED(USolarisMapLibrary, InitMap));
		ULANG_ASSERT(InitMapFunction);
		ScriptWriter << EX_CallMath;
		ScriptWriter << InitMapFunction;
		EmitLocal(ResultDestination);

		const int64_t NumPairs = Expr->GetSubExprs().Num();
		EmitInt64Constant(NumPairs);
	}

	// Even if there's no property to emit to, the key and value expressions may still have side-effects.
	for (const uLang::CExpressionBase* PairAst : Expr->GetSubExprs())
	{
		ULANG_ASSERT(PairAst->GetNodeType() == uLang::EAstNodeType::Literal_Function);
		const uLang::CExprFunctionLiteral& PairLiteralAst = static_cast<const uLang::CExprFunctionLiteral&>(*PairAst);

		EEmitResult Result = EmitExpression_Internal(PairLiteralAst.Domain().Get(), SubexpressionDestination);
		if (Result == EEmitResult::HasError)
		{
			return EEmitResult::HasError;
		}

		Result = EmitExpression_Internal(PairLiteralAst.Range().Get(), SubexpressionDestination);
		if (Result == EEmitResult::HasError)
		{
			return EEmitResult::HasError;
		}
	}

	if (ResultDestination)
	{
		ScriptWriter << EX_EndFunctionParms;
	}
	
	return EEmitResult::HasNoReturn;
}

FCodeGenerator::EEmitResult FCodeGenerator::EmitMakeTuple(const uLang::CExprMakeTuple* Expr, FProperty* ResultDestination)
{
	AssertResultDestinationIsNotStack(ResultDestination);

	if (ResultDestination)
	{
		//~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~
		// The result is desired
		const uLang::CTupleType* TupleType = &Expr->GetResultType(*Program)->GetNormalType().AsChecked<uLang::CTupleType>();
		const FSolarisScopeBindingDataSimple* BindingData = ClassDatabase.FindBindingDataForTuple(TargetFunction.Function->GetOutermost(), TupleType);
		ULANG_ASSERTF(BindingData, "Missing expected tuple data!");
		ULANG_ASSERTF(BindingData->UEObject, "Corresponding tuple UStruct should have been mapped during reflection!");
		
		// Populate a struct representing the tuple with element members - Elem0, Elem1, ... ElemN
		//
		// Note, the `ChildProperties` must be used, rather than `PropertyLink`.
		// The tuple cannot be linked yet as it may contain `import_as` or
		// `native` `struct`s.
		FField* ElemField = BindingData->UEObject->ChildProperties;

		for (uLang::CExpressionBase* ElementExpr : Expr->GetSubExprs())
		{
			ULANG_ASSERTF(ElemField, "Too many tuple elements supplied while creating tuple value!");
			EmitLetLocalStructMember(ElemField, ResultDestination);
			if (EmitExpression_Internal(ElementExpr, (FProperty*)EResultDestination::Stack) == EEmitResult::HasError)
			{
				return EEmitResult::HasError;
			}
			ElemField = ElemField->Next;
		}
	}
	else
	{
		//~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~
		// Result isn't needed - evaluate the elements just for their effects.
		for (uLang::CExpressionBase* ElementExpr : Expr->GetSubExprs())
		{
			if (EmitExpression_Internal(ElementExpr, (FProperty*)EResultDestination::None) == EEmitResult::HasError)
			{
				return EEmitResult::HasError;
			}
		}
	}

	return EEmitResult::HasNoReturn;
}

FCodeGenerator::EEmitResult FCodeGenerator::EmitMakeRange(const uLang::CExprMakeRange* Expr, FProperty* ResultDestination)
{
	AssertResultDestinationIsNotStack(ResultDestination);

	FProperty* LhsResultProperty = (FProperty*)EResultDestination::None;
	FProperty* RhsResultProperty = (FProperty*)EResultDestination::None;
	if (ResultDestination)
	{
		// If the result is used, produce a FVerseIntRange struct.
		LhsResultProperty = FVerseIntRange::StaticStruct()->FindPropertyByName(GET_MEMBER_NAME_CHECKED(FVerseIntRange, Left));
		RhsResultProperty = FVerseIntRange::StaticStruct()->FindPropertyByName(GET_MEMBER_NAME_CHECKED(FVerseIntRange, Right));

		// Emit the LHS of the range.
		EmitLetLocalStructMember(LhsResultProperty, ResultDestination);
		if (EmitExpression_Internal(Expr->_Lhs, (FProperty*)EResultDestination::Stack) == EEmitResult::HasError)
		{
			return EEmitResult::HasError;
		}
		
		// Emit the RHS of the range.
		EmitLetLocalStructMember(RhsResultProperty, ResultDestination);
		if (EmitExpression_Internal(Expr->_Rhs, (FProperty*)EResultDestination::Stack) == EEmitResult::HasError)
		{
			return EEmitResult::HasError;
		}
	}
	else
	{
		// If the result isn't needed, evaluate the range bounds for their effects.
		if (EmitExpression_Internal(Expr->_Lhs, nullptr) == EEmitResult::HasError)
		{
			return EEmitResult::HasError;
		}
		
		if (EmitExpression_Internal(Expr->_Rhs, nullptr) == EEmitResult::HasError)
		{
			return EEmitResult::HasError;
		}
	}

	return EEmitResult::HasNoReturn;
}

FCodeGenerator::EEmitResult FCodeGenerator::EmitConstrainedNumericInvokeType_Internal(const uLang::CExprInvokeType* Expr, FProperty* ResultDestination, int64_t Min, int64_t Max, UFunction* CheckConstrainedType)
{
	ULANG_ASSERT(ResultDestination);
	EmitLetLocal(ResultDestination);
	if (EmitExpression_Internal(Expr->_Argument, (FProperty*)EResultDestination::Stack) == EEmitResult::HasError)
	{
		return EEmitResult::HasError;
	}

	// OptionResultDestination should be an FInt64Property
	FProperty* OptionalResultDestination = CreateLocalTemp(VarNameFallibleType, &Program->GetOrCreateOptionType(Expr->GetResultType(*Program)), Expr);
	EmitLetLocal(OptionalResultDestination);

	ScriptWriter << EX_CallMath;
	ScriptWriter << CheckConstrainedType;
	EmitInt64Constant(Min);
	EmitInt64Constant(Max);
	EmitLocal(ResultDestination);
	ScriptWriter << EX_EndFunctionParms;

	//~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~
	// Emits jump to end of failure context if test doesn't succeed and calls defer blocks as needed
	EmitConditionalFail(Expr, [this, OptionalResultDestination]
		{
			// fail if the optional result is unset
			EmitIsOptionLocalSet(OptionalResultDestination);
		});

	// try to copy the result into the actual destination (if it's set)
	EmitLetLocal(ResultDestination);
	EmitGetOptionLocalValue(OptionalResultDestination);

	return EEmitResult::HasNoReturn;
}

FCodeGenerator::EEmitResult FCodeGenerator::EmitFallibleInvokeType(const uLang::CExprInvokeType* Expr, FProperty* ResultDestination)
{
	if (!ResultDestination)
	{
		ResultDestination = CreateLocalTemp(VarNameFallibleType, Expr->GetResultType(*Program), Expr);
	}
	ULANG_ASSERTF(ResultDestination != (FProperty*)EResultDestination::Stack, "This function expects to be called with a local. Wrap your call with EmitExpressionToLocal.");

	const uLang::CNormalType& NormalType = Expr->_NegativeType->GetNormalType();

	if (NormalType.AsNullable<uLang::CClass>())
	{
		// This happens when we're dynamic casting to the type contained in a variable

		// Execute the expression to get the type we're targeting
		FProperty* LocalTargetType = CreateLocalTemp(VarNameTEMP, Expr->GetResultType(*Program), Expr);
		EmitLetLocal(LocalTargetType);
		if (EmitExpression_Internal(Expr->_TypeAst, (FProperty*)EResultDestination::Stack) == EEmitResult::HasError)
		{
			return EEmitResult::HasError;
		}

		// Evaluate the source expression to the destination variable.
		EmitLetLocal(ResultDestination);
		if (EmitExpression_Internal(Expr->_Argument, (FProperty*)EResultDestination::Stack) == EEmitResult::HasError)
		{
			return EEmitResult::HasError;
		}

		// object result properties are non-nullable so we need to 
		// create a local optional value for the dynamic cast to 
		// write into, and then test whether the optional is set or not
		FProperty* OptionalResultDestination = CreateLocalTemp(VarNameFallibleType, &Program->GetOrCreateOptionType(Expr->GetResultType(*Program)), Expr);
		EmitLetLocal(OptionalResultDestination);
		UFunction* DynamicCastClassOrInterfaceType = USolarisUtilLibrary::StaticClass()->FindFunctionByName(GET_FUNCTION_NAME_CHECKED(USolarisUtilLibrary, DynamicCastClassOrInterfaceType));
		ULANG_ASSERT(DynamicCastClassOrInterfaceType);

		ScriptWriter << EX_CallMath;
		ScriptWriter << DynamicCastClassOrInterfaceType;
		EmitLocal(ResultDestination);
		EmitLocal(LocalTargetType);
		ScriptWriter << EX_EndFunctionParms;

		//~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~
		// Emits jump to end of failure context if test doesn't succeed and calls defer blocks as needed
		EmitConditionalFail(Expr, [this, OptionalResultDestination] {
			// fail if the optional result is unset
			EmitIsOptionLocalSet(OptionalResultDestination);
		});

		// try to copy the result into the actual destination (if it's set)
		EmitLetLocal(ResultDestination);
		EmitGetOptionLocalValue(OptionalResultDestination);

		return EEmitResult::HasNoReturn;
	}
	else if (const uLang::CIntType* ConstrainedInt = NormalType.AsNullable<uLang::CIntType>())
	{
		UFunction* CheckConstrainedInt = USolarisMathLibrary_Int::StaticClass()->FindFunctionByName(GET_FUNCTION_NAME_CHECKED(USolarisMathLibrary_Int, CheckConstrainedInt));
		ULANG_ASSERT(CheckConstrainedInt);
		// Since the range check is inclusive, and we know the value will be an int64 in the BPVM, we can just convert infinities to the int64 min/max here.
		int64 MinInt64 = ConstrainedInt->GetMin().IsInfinity() ? INT64_MIN : ConstrainedInt->GetMin().GetFiniteInt();
		int64 MaxInt64 = ConstrainedInt->GetMax().IsInfinity() ? INT64_MAX : ConstrainedInt->GetMax().GetFiniteInt();
		return EmitConstrainedNumericInvokeType_Internal(Expr, ResultDestination, MinInt64, MaxInt64, CheckConstrainedInt);
	}
	else if (const uLang::CFloatType* ConstrainedFloat = NormalType.AsNullable<uLang::CFloatType>())
	{
		UFunction* CheckConstrainedFloat = USolarisMathLibrary_Float::StaticClass()->FindFunctionByName(GET_FUNCTION_NAME_CHECKED(USolarisMathLibrary_Float, CheckConstrainedFloat));
		ULANG_ASSERT(CheckConstrainedFloat);

		// Since it's not possible to encode nans into a user CFloatType and float is encoded as {-inf, nan}, we can use the float rank of the value to easily check if the fleat is in range.
		return EmitConstrainedNumericInvokeType_Internal(Expr, ResultDestination, ConstrainedFloat->MinRanking(), ConstrainedFloat->MaxRanking(), CheckConstrainedFloat);
	}
	else
	{
		// It should not be possible for CExprInvokeType to be created with a non-class non-interface type.
		ULANG_UNREACHABLE();
	}

}

FCodeGenerator::EEmitResult FCodeGenerator::EmitInvokeType(const uLang::CExprInvokeType* Expr, FProperty* ResultDestination)
{
	if (Expr->_bIsFallible)
	{
		return EmitExpressionToLocal(&FCodeGenerator::EmitFallibleInvokeType, Expr, ResultDestination);
	}
	else
	{
		// Infallible type invocations are otherwise no-ops; just pass through the argument.
		return EmitExpression_Internal(Expr->_Argument, ResultDestination);
	}
}

FCodeGenerator::EEmitResult FCodeGenerator::EmitPointerToReference(const uLang::CExprPointerToReference* Expr, FProperty* ResultDestination)
{
	// The pointer subexpression will return the reference
	return EmitExpression_Internal(Expr->Operand(), ResultDestination);
}

FCodeGenerator::EEmitResult FCodeGenerator::EmitSetOperand(const uLang::CExpressionBase* Location, bool bDeferAccessors, FProperty* ResultDestination, FProperty** OutReferenceProperty)
{
	// What the location needs before the intrinsic's other operands (EmitLValueReference) is evaluated in statements
	// preceding the intrinsic's own, where code hoisted out of the other operands follows it. A local needs nothing: it
	// is its own location.
	FProperty* LocalProperty = FindLocalProperty(RemoveReferenceConversions(*Location));
	FProperty* ReferenceProperty = nullptr;
	if (!LocalProperty)
	{
		FScopedScriptLayer TempLayer(ScriptWriter);
		if (EmitLValueReference(Location, bDeferAccessors, ReferenceProperty) == EEmitResult::HasError)
		{
			return EEmitResult::HasError;
		}
	}
	if (OutReferenceProperty)
	{
		*OutReferenceProperty = ReferenceProperty;
	}
	if (!ResultDestination)
	{
		return EEmitResult::HasNoReturn;
	}
	if (ResultDestination != (FProperty*)EResultDestination::Stack)
	{
		EmitLetLocal(ResultDestination);
	}
	if (LocalProperty)
	{
		EmitLocal(LocalProperty);
	}
	else
	{
		EmitDereference(ReferenceProperty);
	}
	return EEmitResult::HasNoReturn;
}

FCodeGenerator::EEmitResult FCodeGenerator::EmitSet(const uLang::CExprSet* Expr, FProperty* ResultDestination)
{
	return EmitSetOperand(Expr->Operand().Get(), /*bDeferAccessors*/ true, ResultDestination);
}

FCodeGenerator::EEmitResult FCodeGenerator::EmitNewPointer(const uLang::CExprNewPointer* Expr, FProperty* ResultDestination)
{
	// The VM doesn't distinguish Verse pointers and values, so just emit the value.
	return EmitExpression_Internal(Expr->_Value, ResultDestination);
}

FCodeGenerator::EEmitResult FCodeGenerator::EmitReferenceToValue(const uLang::CExprReferenceToValue* Expr, FProperty* ResultDestination)
{
	// The VM emits values as references, so we can just generate the code for the operand
	return EmitExpression_Internal(Expr->Operand(), ResultDestination);
}

const uLang::CClass& FCodeGenerator::GetGeneralizedClass(const uLang::CTypeBase* Type)
{
	return *Type->GetNormalType().AsChecked<uLang::CClass>()._Generalized;
}

const FSolarisScopeBindingData* FCodeGenerator::FindBindingDataForClass(const uLang::CTypeBase* Type)
{
	const uLang::CClass& Class = GetGeneralizedClass(Type);
	const FSolarisScopeBindingData* Result = ClassDatabase.FindBindingDataForScope(&Class);
	ULANG_ASSERT(Result);
	return Result;
}

void FCodeGenerator::EnsureAssembleBeforeLinkTimeEvaluation(const FSolarisScopeBindingData* BindingData)
{
	if (FSolClassGenerator::IsReflectedBinding(BindingData))
	{
		// Reflected UE types are not assembled by Verse; there is nothing to wait for.
		return;
	}

	// If this archetype instantiation will be evaluated at link time, ensure that the class's
	// assembly task that initializes the CDO runs before the archetype instantiation.
	if (LinkTimeEvaluationBindingData != nullptr && LinkTimeEvaluationBindingData != BindingData)
	{
		ClassDatabase.GetUObjectGenerator().AddAdditionalInitCDODependency(LinkTimeEvaluationBindingData->UEObject, BindingData->UEObject, BindingData->DelayedImportAsIndex);
	}

	// Interface fields with default values creates a function that calculates the default value.
	// Need to add any dependencies from that function.
	if (TargetFunction.IndirectDependencies) {
		for (UObject* Object : *TargetFunction.IndirectDependencies)
		{
			ClassDatabase.GetUObjectGenerator().AddAdditionalInitCDODependency(Object, BindingData->UEObject, BindingData->DelayedImportAsIndex);
		}
	}
}

FProperty* FCodeGenerator::CreateInstancingGraphLocal()
{
	FProperty* InstancingGraphProperty = new FUInt64Property(
		TargetFunction.Function,
		GenerateNumberedVarName(VarNameInstancingGraph));
	AppendProperty(TargetFunction, InstancingGraphProperty);
	return InstancingGraphProperty;
}

void FCodeGenerator::EmitInstancingGraphLocal(FProperty* InstancingGraphProperty)
{
	ScriptWriter << EX_LocalVariable;
	ScriptWriter << InstancingGraphProperty;
}

void FCodeGenerator::EmitAddPropertyToSubobjectExclusionList(FProperty* InstancingGraphProperty, FProperty* Property)
{
	UFunction* AddPropertyToSubobjectExclusionListFunction = USolarisUtilLibrary::StaticClass()->FindFunctionByName(GET_FUNCTION_NAME_CHECKED(USolarisUtilLibrary, AddPropertyToSubobjectExclusionList));
	ScriptWriter << EX_CallMath;
	ScriptWriter << AddPropertyToSubobjectExclusionListFunction;
	EmitInstancingGraphLocal(InstancingGraphProperty);
	ScriptWriter << EX_PropertyConst;
	ScriptWriter << Property;
	ScriptWriter << EX_EndFunctionParms;
}

void FCodeGenerator::EmitObjectHasNoFlags(FProperty* ObjectProperty, EObjectFlags Flags)
{
	UFunction* ObjectHasNoFlagsFunction = USolarisUtilLibrary::StaticClass()->FindFunctionByName(GET_FUNCTION_NAME_CHECKED(USolarisUtilLibrary, ObjectHasNoFlags));
	ScriptWriter << EX_CallMath;
	ScriptWriter << ObjectHasNoFlagsFunction;
	EmitLocal(ObjectProperty);
	ScriptWriter << EX_IntConst;
	ScriptWriter << static_cast<int>(Flags);
	ScriptWriter << EX_EndFunctionParms;
}

void FCodeGenerator::EmitGetCurrentlyInstantiatedObject()
{
	UFunction* GetCurrentlyInstantiatedObjectFunction = USolarisUtilLibrary::StaticClass()->FindFunctionByName(GET_FUNCTION_NAME_CHECKED(USolarisUtilLibrary, GetCurrentlyInstantiatedObject));
	ScriptWriter << EX_CallMath;
	ScriptWriter << GetCurrentlyInstantiatedObjectFunction;
	ScriptWriter << EX_EndFunctionParms;
}

void FCodeGenerator::EmitBeginInstantiateObjectSure(
	const FSolarisScopeBindingData* BindingData,
	FProperty* InstancingGraphProperty,
	FProperty* ObjectProperty,
	const uLang::CAstNode* Expr)
{
	UFunction* InstantiateObjectFunction = USolarisUtilLibrary::StaticClass()->FindFunctionByName(GET_FUNCTION_NAME_CHECKED(USolarisUtilLibrary, InstantiateObject));
	ScriptWriter << EX_CallMath;
	ScriptWriter << InstantiateObjectFunction;

	ScriptWriter << EX_ObjectConst;
	EmitBindingData(BindingData, Expr);

	// Pass the address of the instancing graph as argument.
	// `InstantiateObject` will write to this, allowing it to be used in code
	// emitted in the body of the call to `InstantiateObject`.
	EmitInstancingGraphLocal(InstancingGraphProperty);

	EmitLetLocal(ObjectProperty);
	EmitGetCurrentlyInstantiatedObject();

	// Ensure any temporaries are inserted inside the `InstantiateObject` body.
	ScriptWriter.MarkInsertLocation(Expr);
}

void FCodeGenerator::EmitBeginInstantiateObjectSureDynamic(
	FProperty* TargetTypeProperty,
	FProperty* InstancingGraphProperty,
	FProperty* ObjectProperty,
	const uLang::CAstNode* Expr)
{
	UFunction* InstantiateObjectFunction = USolarisUtilLibrary::StaticClass()->FindFunctionByName(GET_FUNCTION_NAME_CHECKED(USolarisUtilLibrary, InstantiateObject));
	ScriptWriter << EX_CallMath;
	ScriptWriter << InstantiateObjectFunction;

	EmitLocal(TargetTypeProperty);

	// Pass the address of the instancing graph as argument.
	// `InstantiateObject` will write to this, allowing it to be used in code
	// emitted in the body of the call to `InstantiateObject`.
	EmitInstancingGraphLocal(InstancingGraphProperty);

	EmitLetLocal(ObjectProperty);
	EmitGetCurrentlyInstantiatedObject();

	// Ensure any temporaries are inserted inside the `InstantiateObject` body.
	ScriptWriter.MarkInsertLocation(Expr);
}

void FCodeGenerator::EmitEndInstantiateObjectSure()
{
	ScriptWriter << EX_EndFunctionParms;
}

void FCodeGenerator::EmitBeginInstantiateObjectFallible(const FSolarisScopeBindingData* BindingData, FProperty* InstancingGraphProperty, FProperty* ObjectProperty, const uLang::CAstNode* Expr)
{
	UFunction* InstantiateObjectFunction = USolarisUtilLibrary::StaticClass()->FindFunctionByName(GET_FUNCTION_NAME_CHECKED(USolarisUtilLibrary, InstantiateObject));
	ScriptWriter << EX_CallMath;
	ScriptWriter << InstantiateObjectFunction;
	ScriptWriter << EX_ObjectConst;
	EmitBindingData(BindingData, Expr);

	// Pass the address of the instancing graph as argument.
	// `InstantiateObject` will write to this, allowing it to be used in code
	// emitted in the body of the call to `InstantiateObject`.
	EmitInstancingGraphLocal(InstancingGraphProperty);

	if(!bCodegenUsingAutoRTFM)
	{
		// Begin a failure context in the body of the `InstantiateObject` call,
		// ensuring the body is not jumped out of due to failure.  `return` and
		// `break` are disallowed by the semantic analyzer.
		ScriptWriter.BeginFailureContext();
	}

	EmitLetLocal(ObjectProperty);
	EmitGetCurrentlyInstantiatedObject();

	// Ensure any temporaries are inserted inside the `InstantiateObject` body.
	ScriptWriter.MarkInsertLocation(Expr);
}

FCodeGenerator::EEmitResult FCodeGenerator::EmitConstructorInvocationConstructor(const uLang::CExprInvocation* Expr, FProperty* ResultDestination)
{
	bool bHasReturn = false;

	if (ResultDestination > (FProperty*)EResultDestination::Stack)
	{
		EmitLetLocal(ResultDestination);
	}

	// Emit the callee.
	switch (EmitFunctionPartOfInvocation(Expr))
	{
	case EEmitResult::HasError: return EEmitResult::HasError;
	case EEmitResult::HasReturn: bHasReturn = true; break;
	case EEmitResult::HasNoReturn: break;
	}

	// Emit the argument.
	switch (EmitInvocationArguments(Expr))
	{
	case EEmitResult::HasError: return EEmitResult::HasError;
	case EEmitResult::HasReturn: bHasReturn = true; break;
	case EEmitResult::HasNoReturn: break;
	}

	// Emit the current context's instancing graph.
	EmitInstancingGraphLocal(ConstructorInstancingGraphProperty);

	// Emit the current context's currently instantiating object.
	EmitLocal(ConstructorObjectProperty);

	ScriptWriter << EX_EndFunctionParms;

	EmitConstructorBlockInvocation(Expr, ConstructorObjectProperty);

	return bHasReturn? EEmitResult::HasReturn : EEmitResult::HasNoReturn;
}

FCodeGenerator::EEmitResult FCodeGenerator::EmitInvocationConstructorSure(const uLang::CExprInvocation* Expr, FProperty* ResultDestination)
{
	bool bHasReturn = false;

	const uLang::CTypeBase* ResultType = Expr->GetResultType(*Program);

	const FSolarisScopeBindingData* BindingData = FindBindingDataForClass(ResultType);
	
	EnsureAssembleBeforeLinkTimeEvaluation(BindingData);

	UStruct* ResultUEObject = BindingData->UEObject;
	ULANG_ASSERT(ResultUEObject);

	FProperty* InstancingGraphProperty = CreateInstancingGraphLocal();

	FScopedScriptLayer TempLayer;

	if (!ResultDestination)
	{
		ResultDestination = CreateLocalTemp(VarNameExprResultStack, ResultType, Expr);
	}
	else if (ResultDestination == (FProperty*)EResultDestination::Stack)
	{
		ResultDestination = CreateLocalTemp(VarNameExprResultStack, ResultType, Expr);
		EmitLocal(ResultDestination);
		TempLayer = FScopedScriptLayer(ScriptWriter);
	}

	FProperty*  ObjectProperty = ResultDestination;

	EmitBeginInstantiateObjectSure(BindingData, InstancingGraphProperty, ObjectProperty, Expr);

	// Emit the callee.
	switch (EmitFunctionPartOfInvocation(Expr))
	{
	case EEmitResult::HasError: return EEmitResult::HasError;
	case EEmitResult::HasReturn: bHasReturn = true; break;
	case EEmitResult::HasNoReturn: break;
	}

	// Emit the argument.
	switch (EmitInvocationArguments(Expr))
	{
	case EEmitResult::HasError: return EEmitResult::HasError;
	case EEmitResult::HasReturn: bHasReturn = true; break;
	case EEmitResult::HasNoReturn: break;
	}

	// Emit the instancing graph.
	EmitInstancingGraphLocal(InstancingGraphProperty);

	// Emit the currently instantiating object.
	EmitLocal(ObjectProperty);

	// End the constructor function invocation.
	ScriptWriter << EX_EndFunctionParms;

	EmitEndInstantiateObjectSure();

	EmitConstructorBlockInvocation(Expr, ObjectProperty);

	return bHasReturn? EEmitResult::HasReturn : EEmitResult::HasNoReturn;
}

FCodeGenerator::EEmitResult FCodeGenerator::EmitInvocationConstructorFallible(const uLang::CExprInvocation* Expr, FProperty* ResultDestination)
{
	const bool bDecidesFunction = Expr->GetResolvedCalleeType()->GetEffects()[uLang::EEffect::decides];

	bool bHasReturn = false;

	const uLang::CTypeBase* ResultType = Expr->GetResultType(*Program);

	const FSolarisScopeBindingData* BindingData = FindBindingDataForClass(ResultType);

	EnsureAssembleBeforeLinkTimeEvaluation(BindingData);

	UStruct* ResultUEObject = BindingData->UEObject;
	ULANG_ASSERT(ResultUEObject);

	FProperty* InstancingGraphProperty = CreateInstancingGraphLocal();

	FProperty* ObjectProperty = CreateLocalTemp(VarNameExprResultStack, ResultType, Expr);

	FProperty* InvocationResultProperty = CreateLocalTemp(
		VarNameInvokeResultDummy,
		&Program->GetOrCreateOptionType(&Program->_voidType),
		Expr);

	if (bDecidesFunction)
	{
		// `ResultDestination` is always passed as a valid `FProperty` from
		// `EmitInvocationFunction` when `bDecidesFunction`.
		ULANG_ASSERT(ResultDestination > (FProperty*)EResultDestination::Stack);
		EmitLetLocal(ResultDestination);
		EmitReplaceOptionValue(ResultDestination, InvocationResultProperty, ObjectProperty);
	}
	else if (ResultDestination)
	{
		if (ResultDestination != (FProperty*)EResultDestination::Stack)
		{
			EmitLetLocal(ResultDestination);
		}
		EmitLocal(ObjectProperty);
	}

	FScopedScriptLayer ResultDestinationLayer(ScriptWriter);

	// Begin the `InstantiateObject` invocation.  Before the corresponding
	// `EX_EndFunctionParms`, argument evaluation and constructor invocation
	// occur.  Note that this block cannot be jumped out of (by `break,
	// `return`, for failure).  Jumping out by `break` or `return` is errored
	// upon in the semantic analyzer.  Jumping out by failure is handled by
	// producing a `TOptional` and propagating the jump.
	EmitBeginInstantiateObjectFallible(BindingData, InstancingGraphProperty, ObjectProperty, Expr);

	{
		FScopedScriptLayer InvocationResultLayer;
		if (bDecidesFunction)
		{
			EmitLetLocal(InvocationResultProperty);
		}
		else
		{
			EmitLetLocal(InvocationResultProperty);
			EmitMakeOptionFromValue(InvocationResultProperty, [this]
			{
				ScriptWriter << EX_ByteConst;
				ScriptWriter << static_cast<uint8>(EVerseTrue::Value);
			});
			InvocationResultLayer = FScopedScriptLayer(ScriptWriter);
		}

		// Emit the callee.
		switch (EmitFunctionPartOfInvocation(Expr))
		{
		case EEmitResult::HasError: return EEmitResult::HasError;
		case EEmitResult::HasReturn: bHasReturn = true; break;
		case EEmitResult::HasNoReturn: break;
		}

		// Emit the argument.
		switch (EmitInvocationArguments(Expr))
		{
		case EEmitResult::HasError: return EEmitResult::HasError;
		case EEmitResult::HasReturn: bHasReturn = true; break;
		case EEmitResult::HasNoReturn: break;
		}

		// Emit the instancing graph.
		EmitInstancingGraphLocal(InstancingGraphProperty);

		// Emit the currently instantiating object.
		EmitLocal(ObjectProperty);

		// End the constructor function invocation.
		ScriptWriter << EX_EndFunctionParms;
	}

	if(!bCodegenUsingAutoRTFM)
	{
		FScriptWriter::FailureLabelArrayType FailureSkipLabels;
		ScriptWriter.EndFailureContext(FailureSkipLabels);
		if (!FailureSkipLabels.IsEmpty())
		{
			ScriptWriter << EX_Jump;
			FScriptWriter::LabelId DoneLabel = ScriptWriter.EmitJumpTarget();
			// Upon failure of the constructor invocation, make
			// `InvocationResultProperty` unset.  This value is used to propagate
			// failure out of the `InstantiateObject` block.
			ScriptWriter.CommitJumps(FailureSkipLabels);
			EmitLetLocal(InvocationResultProperty);
			EmitOptionUnset(InvocationResultProperty);
			ScriptWriter.CommitJump(DoneLabel);
		}
	}

	// End the `InstantiateObject` invocation.
	ScriptWriter << EX_EndFunctionParms;

	if (!bDecidesFunction)
	{
		// If the invocation is fallible, but the function is not `decides`,
		// failure should be handled at the invocation site (here), rather than
		// producing a `TOptional` (as is the case with `decides` invocations).
		EEmitResult FailResult = EmitConditionalFail(Expr, [this, InvocationResultProperty]
		{
			EmitIsOptionLocalSet(InvocationResultProperty);
		});
		switch (FailResult)
		{
		case EEmitResult::HasError: return EEmitResult::HasError;
		case EEmitResult::HasReturn: bHasReturn = true; break;
		case EEmitResult::HasNoReturn: break;
		}
	}

	return bHasReturn? EEmitResult::HasReturn : EEmitResult::HasNoReturn;
}

// Starting with ObjectProperty, get the runtime class. 
// Loop to find all parent classes back to AncestorClass
// Call them in parent-to-child order
void FCodeGenerator::EmitBlockFunctionInvocations(
	const uLang::CExpressionBase* Expr,
	const uLang::CClass* AncestorClass,
	FProperty* ObjectProperty)
{
	UFunction* CallBlockFunctions = USolarisUtilLibrary::StaticClass()->FindFunctionByName(GET_FUNCTION_NAME_CHECKED(USolarisUtilLibrary, CallBlockFunctions));

	ScriptWriter << EX_CallMath;
	ScriptWriter << CallBlockFunctions;
	EmitLocal(ObjectProperty);

	if (AncestorClass)
	{
		EmitClassLiteral(*AncestorClass, Expr);
	}
	else
	{
		// nullptr
		ScriptWriter << EX_NoObject;
	}
	ScriptWriter << EX_EndFunctionParms;
}


FCodeGenerator::EEmitResult FCodeGenerator::EmitClassArchetypeInstantiationArguments(
	const uLang::CExprArchetypeInstantiation* Expr,
	const FSolarisScopeBindingData* BindingData,
	FProperty* InstancingGraphProperty,
	FProperty* ObjectProperty)
{
	// Ensure nested constructor function invocations use the constructor function parameters.
	TGuardValue ConstructorObjectPropertyGuard(ConstructorObjectProperty, ObjectProperty);
	TGuardValue ConstructorInstancingGraphPropertyGuard(ConstructorInstancingGraphProperty, InstancingGraphProperty);
	// Ensure nested archetype instantiations do not use constructor function parameters.
	TGuardValue<FProperty*> ArchetypeObjectPropertyGuard(ArchetypeObjectProperty, nullptr);
	TGuardValue<FProperty*> ArchetypeInstancingGraphPropertyGuard(ArchetypeInstancingGraphProperty, nullptr);

	const uLang::CClass* ConstructorClass = nullptr;
	for (const uLang::TSRef<uLang::CExpressionBase>& Argument : Expr->Arguments())
	{
		if (Argument->GetNodeType() == uLang::EAstNodeType::Invoke_Invocation)
		{
			const uLang::CExprInvocation& ArgumentInvocation = static_cast<const uLang::CExprInvocation&>(*Argument);
			const uLang::CTypeBase* ArgumentResultType = ArgumentInvocation.GetResultType(*Program);
			ConstructorClass = &GetGeneralizedClass(ArgumentResultType);
		}
	}

	struct SMemberWrite
	{
		bool bCanHaveCustomAccessors;
		SClassVarAssignment Op;
	};
	TArray<SMemberWrite> DeferredMemberWrites;

	for (const uLang::TSRef<uLang::CExpressionBase>& Argument : Expr->Arguments())
	{
		ScriptWriter.MarkInsertLocation(Argument);

		if (Argument->GetNodeType() == uLang::EAstNodeType::Definition)
		{
			const uLang::CExprDefinition& ArgumentDefinition = static_cast<const uLang::CExprDefinition&>(*Argument);
			const uLang::CExprIdentifierData& ArgumentElement = static_cast<const uLang::CExprIdentifierData&>(*ArgumentDefinition.Element());
			const uLang::TSPtr<uLang::CExpressionBase>& ArgumentValue = ArgumentDefinition.Value();

			const uLang::CDataDefinition& ArgumentDataDefinition = ArgumentElement._DataDefinition.GetBaseOverriddenDefinition();
			const uLang::CClass& ArgumentEnclosingClass = *ArgumentDataDefinition._EnclosingScope.AsClass();
			uLang::CUTF8String PropertyName = ArgumentElement._DataDefinition.AsNameCString();
			const uLang::CDataDefinition& BaseDataDef = *ArgumentElement._DataDefinition.GetBaseOverriddenDefinition().GetPrototypeDefinition();
			uLang::CUTF8String CrcPropertyName = uLang::GetCrcNameString(BaseDataDef);

			const char* Name = PropertyName.AsCString();
			const char* CrcName = CrcPropertyName.AsCString();
			FProperty* MemberProperty = FindUnlinkedPropertyByName(&ArgumentElement, BindingData->UEObject, Name, CrcName);
			if (!MemberProperty && !ArgumentDataDefinition.CanHaveCustomAccessors())
			{
				AppendGlitch(
					Expr,
					uLang::EDiagnostic::ErrAssembler_Internal,
					uLang::CUTF8String("Failed to find property for member `%s`.", Name));
				return EEmitResult::HasError;
			}
			if (MemberProperty)
			{
				EmitAddPropertyToSubobjectExclusionList(InstancingGraphProperty, MemberProperty);
			}

			ScriptWriter.MarkInsertLocation(Expr); // member writes might emit their own temporaries

			SMemberWrite MemberWrite{
				ArgumentDataDefinition.CanHaveCustomAccessors() && !IsReflectedDataMember(ClassDatabase, ArgumentDataDefinition),
				SClassVarAssignment{
					&ArgumentDataDefinition,
					MemberProperty,
					TVariant<uLang::CExpressionBase*, TNonNullPtr<FProperty>>{TInPlaceType<TNonNullPtr<FProperty>>{}, ObjectProperty},
					ArgumentValue.Get(),
					nullptr
				}
			};

			// Evaluate each initializer into a temporary of the field's value type (matching
			// `IRGenerator::GenArchetypeInstantiation`), then apply the member writes at the end.
			const uLang::CTypeBase* MemberValueType = BaseDataDef.IsVar()
				? BaseDataDef.GetType()->GetNormalType().AsChecked<uLang::CPointerType>().PositiveValueType()
				: BaseDataDef.GetType();
			FProperty* LocalProperty = CreateLocalTemp(VarNameArchetypeFieldValue, MemberValueType, &ArgumentDefinition);
			EmitLetLocal(LocalProperty);
			if (auto Err = Checked(EmitExpression_Internal(MemberWrite.Op.ValueExpr, (FProperty*)EResultDestination::Stack)))
			{
				return Err;
			}
			MemberWrite.Op.ValueProp = LocalProperty;
			DeferredMemberWrites.Add(MemberWrite);
		}
		else if (Argument->GetNodeType() == uLang::EAstNodeType::Flow_CodeBlock)
		{
			EEmitResult Result = EmitExpression_Internal(Argument.Get(), nullptr);
			if (Result == EEmitResult::HasError)
			{
				return EEmitResult::HasError;
			}
		}
		else if (Argument->GetNodeType() == uLang::EAstNodeType::Flow_Let)
		{
			EEmitResult Result = EmitExpression_Internal(Argument.Get(), nullptr);
			if (Result == EEmitResult::HasError)
			{
				return EEmitResult::HasError;
			}
		}
		else if (Argument->GetNodeType() == uLang::EAstNodeType::Invoke_Invocation)
		{
			EEmitResult Result = EmitExpression_Internal(Argument.Get(), nullptr);
			if (Result == EEmitResult::HasError)
			{
				return EEmitResult::HasError;
			}
		}
		else
		{
			ULANG_ERRORF("Unexpected node type");
		}
	}

	for (auto& [bCanHaveCustomAccessors, Op] : DeferredMemberWrites)
	{
		if (bCanHaveCustomAccessors)
		{
			if (auto Err = Checked(EmitClassVarDynamicWrite(Op, nullptr)))
			{
				return Err;
			}
		}
		else
		{
			TNonNullPtr<FProperty>* ObjectProp = Op.Object.TryGet<TNonNullPtr<FProperty>>();
			ULANG_ASSERT(Op.VarProp);
			ULANG_ASSERT(ObjectProp);
			FProperty* ValueProp = Op.ValueProp;
			auto&& EmitValue = [this, ValueProp]()
			{
				EmitLocal(ValueProp);
				return EEmitResult::HasNoReturn;
			};
			if (Op.VarDefinition->IsVar())
			{
				// An earlier archetype `block:` or delegated `<constructor>` may already have mutated
				// this `var` in the active transaction, so move the value in through `Set`, narrowed
				// to the UE property first when the field converts.
				FProperty* SourceProp = ValueProp;
				if (IsConvertedReflectedField(Op.VarProp))
				{
					SourceProp = CreateReflectedTemp(Op.VarProp);
					ScriptWriter.MarkInsertLocation();
					EmitLetLocal(SourceProp);
					if (auto Err = Checked(EmitConvertVerseToUE(Op.VarProp, EmitValue)))
					{
						return Err;
					}
				}

				UFunction* SetFunction = USolarisUtilLibrary::StaticClass()->FindFunctionByName(GET_FUNCTION_NAME_CHECKED(USolarisUtilLibrary, Set));
				ULANG_ASSERT(SetFunction);
				ScriptWriter.MarkInsertLocation();
				ScriptWriter << EX_CallMath;
				ScriptWriter << SetFunction;
				EmitInstanceVar(Op.VarProp, *ObjectProp, /*bIsLValue*/ true);
				EmitLocal(SourceProp);
				ScriptWriter << EX_EndFunctionParms;
			}
			else
			{
				EmitLetInstanceVar(Op.VarProp, *ObjectProp);
				if (auto Err = Checked(IsConvertedReflectedField(Op.VarProp) ? EmitConvertVerseToUE(Op.VarProp, EmitValue) : EmitValue()))
				{
					return Err;
				}
			}
		}
	}

	return EEmitResult::HasNoReturn;
}

FCodeGenerator::EEmitResult FCodeGenerator::EmitClassArchetypeBlockInvocation(
	const uLang::CExprArchetypeInstantiation* Expr,
	FProperty* ObjectProperty)
{
	const uLang::CClass* ConstructorClass = nullptr;
	for (const uLang::TSRef<uLang::CExpressionBase>& Argument : Expr->Arguments())
	{
		if (Argument->GetNodeType() == uLang::EAstNodeType::Invoke_Invocation)
		{
			const uLang::CExprInvocation& ArgumentInvocation = static_cast<const uLang::CExprInvocation&>(*Argument);
			const uLang::CTypeBase* ArgumentResultType = ArgumentInvocation.GetResultType(*Program);
			ConstructorClass = &GetGeneralizedClass(ArgumentResultType);
		}
	}

	EmitBlockInvocation(Expr, ConstructorClass, ObjectProperty);

	return EEmitResult::HasNoReturn;
}

FCodeGenerator::EEmitResult  FCodeGenerator::EmitConstructorBlockInvocation(const uLang::CExpressionBase* Expr, FProperty* ObjectProperty)
{
	// Don't generate if the call is inside another constructor
	if (!bConstructor)
	{
		EmitBlockInvocation(Expr, nullptr, ObjectProperty);
	}
	return EEmitResult::HasNoReturn;
}


void FCodeGenerator::EmitBlockInvocation(
	const uLang::CExpressionBase* Expr,
	const uLang::CClass* ConstructorClass,
	FProperty* ObjectProperty)
{
	ScriptWriter << EX_JumpIfNot;
	FScriptWriter::LabelId DoneLabel = ScriptWriter.EmitJumpTarget();
	EmitObjectHasNoFlags(ObjectProperty, RF_ClassDefaultObject | RF_ArchetypeObject);
	EmitBlockFunctionInvocations(
		Expr,
		ConstructorClass,
		ObjectProperty);
	ScriptWriter.CommitJump(DoneLabel);
}

FCodeGenerator::EEmitResult FCodeGenerator::EmitStructArchetypeInstantiationArguments(
	const uLang::CExprArchetypeInstantiation* Expr,
	const FSolarisScopeBindingData* BindingData,
	FProperty* StructProperty)
{
	for (const uLang::TSRef<uLang::CExpressionBase>& Argument : Expr->Arguments())
	{
		if (Argument->GetNodeType() == uLang::EAstNodeType::Definition)
		{
			const uLang::CExprDefinition& ArgumentDefinition = static_cast<const uLang::CExprDefinition&>(*Argument);
			const uLang::CExprIdentifierData& ArgumentElement = static_cast<const uLang::CExprIdentifierData&>(*ArgumentDefinition.Element());
			const uLang::TSPtr<uLang::CExpressionBase>& ArgumentValue = ArgumentDefinition.Value();

			const char* Name = ArgumentElement._DataDefinition.AsNameCString();
			FProperty* MemberProperty = FindUnlinkedPropertyByName(&ArgumentElement, BindingData->UEObject, Name);
			if (!MemberProperty)
			{
				AppendGlitch(
					Expr,
					uLang::EDiagnostic::ErrAssembler_Internal,
					uLang::CUTF8String("Failed to find property for member `%s`.", Name));
				return EEmitResult::HasError;
			}

			EmitLetLocalStructMember(MemberProperty, StructProperty);

			auto EmitValue = [this, &ArgumentValue]() { return EmitExpression_Internal(ArgumentValue.Get(), (FProperty*)EResultDestination::Stack); };
			if ((IsConvertedReflectedField(MemberProperty) ? EmitConvertVerseToUE(MemberProperty, EmitValue) : EmitValue()) == EEmitResult::HasError)
			{
				return EEmitResult::HasError;
			}
		}
		else if (Argument->GetNodeType() == uLang::EAstNodeType::Flow_CodeBlock)
		{
			EEmitResult Result = EmitExpression_Internal(Argument.Get(), nullptr);
			if (Result == EEmitResult::HasError)
			{
				return EEmitResult::HasError;
			}
		}
		else if (Argument->GetNodeType() == uLang::EAstNodeType::Flow_Let)
		{
			EEmitResult Result = EmitExpression_Internal(Argument.Get(), nullptr);
			if (Result == EEmitResult::HasError)
			{
				return EEmitResult::HasError;
			}
		}
		else
		{
			ULANG_ERRORF("Unexpected node type");
		}
	}

	return EEmitResult::HasNoReturn;
}

FCodeGenerator::EEmitResult FCodeGenerator::EmitClassConstructorArchetypeInstantiation(
	const uLang::CExprArchetypeInstantiation* Expr,
	const FSolarisScopeBindingData* BindingData)
{
	return EmitClassArchetypeInstantiationArguments(
		Expr,
		BindingData,
		ArchetypeInstancingGraphProperty,
		ArchetypeObjectProperty);
}

FCodeGenerator::EEmitResult FCodeGenerator::EmitClassArchetypeInstantiationSure(
	const uLang::CExprArchetypeInstantiation* Expr,
	const uLang::CTypeBase& ReturnType,
	const FSolarisScopeBindingData* BindingData,
	FProperty* ResultDestination)
{
	if (Expr->_ClassAst->GetNodeType() == uLang::EAstNodeType::Invoke_Invocation)
	{
		const uLang::CTypeBase* ClassResult = Expr->_ClassAst->GetResultType(*Program);
	}

	EnsureAssembleBeforeLinkTimeEvaluation(BindingData);

	AssertResultDestinationIsNotStack(ResultDestination);
	if (!ResultDestination)
	{
		ResultDestination = CreateLocalTemp(VarNameArchetypeResult, &ReturnType, Expr);
	}

	FProperty* InstancingGraphProperty = nullptr;

	FProperty* LocalTargetType = nullptr;
	if (Expr->_bIsDynamicConcreteType)
	{
		if (LinkTimeEvaluationBindingData)
		{
			bLinkTimeDynamicInstantiation = true;
			for (const FSolarisScopeBindingData* ClassLiteralBindingData : LinkTimeClassLiteralBindings)
			{
				EnsureAssembleBeforeLinkTimeEvaluation(ClassLiteralBindingData);
			}
			LinkTimeClassLiteralBindings.Empty();
		}

		// Create a local that holds the resolved Class type we want to create
		LocalTargetType = CreateLocalTemp(VarNameTEMP, Expr->GetResultType(*Program), Expr);
		EmitLetLocal(LocalTargetType);
		if (EmitExpression_Internal(Expr->_ClassAst, (FProperty*)EResultDestination::Stack) == EEmitResult::HasError)
		{
			return EEmitResult::HasError;
		}
		InstancingGraphProperty = CreateInstancingGraphLocal();
		EmitBeginInstantiateObjectSureDynamic(LocalTargetType, InstancingGraphProperty, ResultDestination, Expr);
	}
	else
	{
		InstancingGraphProperty = CreateInstancingGraphLocal();
		EmitBeginInstantiateObjectSure(BindingData, InstancingGraphProperty, ResultDestination, Expr);
	}
	
	if (EmitClassArchetypeInstantiationArguments(Expr, BindingData, InstancingGraphProperty, ResultDestination) == EEmitResult::HasError)
	{
		return EEmitResult::HasError;
	}

	EmitEndInstantiateObjectSure();

	EmitClassArchetypeBlockInvocation(Expr, ResultDestination);

	return EEmitResult::HasNoReturn;
}

FCodeGenerator::EEmitResult FCodeGenerator::EmitClassArchetypeInstantiationFallible(
	const uLang::CExprArchetypeInstantiation* Expr,
	const uLang::CTypeBase& ReturnType,
	const FSolarisScopeBindingData* BindingData,
	FProperty* ResultDestination)
{
	EnsureAssembleBeforeLinkTimeEvaluation(BindingData);

	AssertResultDestinationIsNotStack(ResultDestination);
	if (!ResultDestination)
	{
		ResultDestination = CreateLocalTemp(VarNameArchetypeResult, &ReturnType, Expr);
	}

	FProperty* InstancingGraphProperty = CreateInstancingGraphLocal();

	FProperty* IntermediateDestination = CreateLocalTemp(VarNameExprResultStack, &Program->_logicType, Expr);

	EmitBeginInstantiateObjectFallible(BindingData, InstancingGraphProperty, ResultDestination, Expr);

	if (EmitClassArchetypeInstantiationArguments(Expr, BindingData, InstancingGraphProperty, ResultDestination) == EEmitResult::HasError)
	{
		return EEmitResult::HasError;
	}

	if(!bCodegenUsingAutoRTFM)
	{
		FScriptWriter::FailureLabelArrayType FailureSkipLabels;
		ScriptWriter.EndFailureContext(FailureSkipLabels);
		if (!FailureSkipLabels.IsEmpty())
		{
			// Write the failure state to `IntermediateDestination`.
			EmitLetLocal(IntermediateDestination);
			ScriptWriter << EX_True;
			ScriptWriter << EX_Jump;
			FScriptWriter::LabelId DoneLabel = ScriptWriter.EmitJumpTarget();
			ScriptWriter.CommitJumps(FailureSkipLabels);
			EmitLetLocal(IntermediateDestination);
			ScriptWriter << EX_False;
			ScriptWriter.CommitJump(DoneLabel);
		}
	}

	ScriptWriter << EX_EndFunctionParms;

	EmitClassArchetypeBlockInvocation(Expr, ResultDestination);

	if(!bCodegenUsingAutoRTFM)
	{
		// If the body of `InstantiateObject` failed, fail after the call.
		EmitConditionalFail(Expr, [this, IntermediateDestination]
		{
			EmitLocal(IntermediateDestination);
		});
	}

	return EEmitResult::HasNoReturn;
}

FCodeGenerator::EEmitResult FCodeGenerator::EmitStructArchetypeInstantiation(
	const uLang::CExprArchetypeInstantiation* Expr,
	const uLang::CTypeBase& ResultClass,
	const FSolarisScopeBindingData* BindingData,
	FProperty* ResultDestination)
{
	EnsureAssembleBeforeLinkTimeEvaluation(BindingData);

	AssertResultDestinationIsNotStack(ResultDestination);
	if (!ResultDestination)
	{
		ResultDestination = CreateLocalTemp(VarNameArchetypeResult, &ResultClass, Expr);
	}

	int32 DefinitionArgumentCount = 0;
	uLang::TArray<uLang::CSymbol> OverriddenMemberNames;
	for (const uLang::TSRef<uLang::CExpressionBase>& Argument : Expr->Arguments())
	{
		if (Argument->GetNodeType() == uLang::EAstNodeType::Definition)
		{
			DefinitionArgumentCount++;
			const uLang::CExprDefinition& ArgumentDefinition = static_cast<const uLang::CExprDefinition&>(*Argument);
			const uLang::CExprIdentifierData& ArgumentElement = static_cast<const uLang::CExprIdentifierData&>(*ArgumentDefinition.Element());
			OverriddenMemberNames.Add(ArgumentElement._DataDefinition.GetName());
		}
	}

	// When every data member is overridden, the override factory's guarded default initializations all skip, and the
	// member assignments below write every field, so the factory call adds nothing. Membership is taken from the
	// semantic struct, by name, so it holds for structs from other compilation units and for parametric structs.
	//
	// TODO (SOL-10458): this is not safe for independent-cook because structs could retroactively
	// gain defaulted fields, in which case we'd have to transitively recook (recompile) this verse
	// code whenever its dependencies change. at the time of this writing, the assumption is that
	// bpvm-verse will stop being relevant before independent-cook is. (this is also not the only
	// known independent-cook issue.)
	bool bAllMembersOverridden = true;
	for (const uLang::CDataDefinition* DataMember : ResultClass.GetNormalType().AsChecked<uLang::CClass>().GetDefinitionsOfKind<uLang::CDataDefinition>())
	{
		if (!OverriddenMemberNames.Contains(DataMember->GetName()))
		{
			bAllMembersOverridden = false;
			break;
		}
	}

	// for import_as structs, we won't have an init or factory function
	if (DefinitionArgumentCount == 0 && BindingData->InitCDOOrStructFactoryFunction)
	{
		// Emit call to the simpler $Factory function with no overrides
		EmitLetLocal(ResultDestination);

		// Invoke factory function which returns a default-initialized struct
		// The factory function is static so the context it runs on doesn't matter
		ULANG_ASSERT(BindingData->InitCDOOrStructFactoryFunction);
		ScriptWriter << EX_FinalFunction;
		ScriptWriter << BindingData->InitCDOOrStructFactoryFunction;
		ScriptWriter << EX_EndFunctionParms;

	}
	else if (BindingData->StructOverrideFactoryFunction && !bAllMembersOverridden)
	{
		// Emit call to the $OverrideFactory function with a list of overridden property names
		UFunction* InitMapFunction = USolarisMapLibrary::StaticClass()->FindFunctionByName(GET_FUNCTION_NAME_CHECKED(USolarisMapLibrary, InitMap));
		FProperty* InitOverrideMapProperty = CreateLocalTemp(VarNameExprResultStack, &Program->GetOrCreateMapType(Program->_stringAlias->GetType(), Program->_logicAlias->GetType()));

		ScriptWriter << EX_CallMath;
		ScriptWriter << InitMapFunction;
		EmitLocal(InitOverrideMapProperty);

		EmitInt64Constant(DefinitionArgumentCount);

		for (const uLang::TSRef<uLang::CExpressionBase>& Argument : Expr->Arguments())
		{
			if (Argument->GetNodeType() == uLang::EAstNodeType::Definition)
			{
				const uLang::CExprDefinition& ArgumentDefinition = static_cast<const uLang::CExprDefinition&>(*Argument);
				const uLang::CExprIdentifierData& ArgumentElement = static_cast<const uLang::CExprIdentifierData&>(*ArgumentDefinition.Element());

				const char* Name = ArgumentElement._DataDefinition.AsNameCString();
				FProperty* MemberProperty = FindUnlinkedPropertyByName(&ArgumentElement, BindingData->UEObject, Name);
								
				uLang::CExprString NameExpr(TCHAR_TO_UTF8(*MemberProperty->GetName()));

				FProperty* MapKeyDestination = CreateLocalTemp(VarNameExprResult, Program->_stringAlias->GetType(), &NameExpr);
				EmitLocal(MapKeyDestination);
				ScriptWriter << EX_False; // unused map-value

				// And insert the actual code as a statement beforehand
				FScopedScriptLayer TempLayer(ScriptWriter);
				EmitString(&NameExpr, MapKeyDestination);
			}
		}
		ScriptWriter << EX_EndFunctionParms;

		EmitLetLocal(ResultDestination);

		// Invoke override-factory function which returns a default-initialized struct with specific callsite overrides
		// The factory function is static so the context it runs on doesn't matter
		check(BindingData->StructOverrideFactoryFunction);
		ScriptWriter << EX_FinalFunction;
		ScriptWriter << BindingData->StructOverrideFactoryFunction;
		EmitLocal(InitOverrideMapProperty);
		ScriptWriter << EX_EndFunctionParms;
	}
	else if (BindingData->bIsReflected)
	{
		// A reflected struct has no factory. Its fields all have initializers, so the archetype may leave some out, and those
		// must hold what the UE initializer gives them (the default instance of a struct asset, a C++ constructor). The frame
		// initializes a struct local once per call, not once per evaluation, so reinitialize the destination in place first.
		UFunction* ResetFunction = USolarisUtilLibrary::StaticClass()->FindFunctionByName(GET_FUNCTION_NAME_CHECKED(USolarisUtilLibrary, ResetStruct));
		ScriptWriter << EX_CallMath;
		ScriptWriter << ResetFunction;
		EmitLocal(ResultDestination);
		ScriptWriter << EX_EndFunctionParms;
	}

	if (EmitStructArchetypeInstantiationArguments(Expr, /*ResultClass, */ BindingData, ResultDestination) == EEmitResult::HasError)
	{
		return EEmitResult::HasError;
	}

	if (BindingData->InitInstanceFunction && (!TargetFunction.Function || TargetFunction.Function->GetFName() != UVerseClass::InitCDOFunctionName))
	{
		// A struct init instance function is a static method in the module's class.
		ScriptWriter << EX_FinalFunction;
		ScriptWriter << BindingData->InitInstanceFunction;
		EmitLocal(ResultDestination);
		ScriptWriter << EX_EndFunctionParms;
	}

	return EEmitResult::HasNoReturn;
}

FCodeGenerator::EEmitResult FCodeGenerator::EmitArchetypeInstantiation(const uLang::CExprArchetypeInstantiation* Expr, FProperty* ResultDestination)
{
	// The result type of a dynamic instantiation may be a type parameter, bounded above by the class.
	const uLang::CNormalType& ResultType = uLang::SemanticTypeUtils::StripTypeVariables(Expr->GetResultType(*Program)->GetNormalType());
	bool bIsStruct = false;
	const uLang::CTypeBase* GeneralizedResultType = nullptr;
	const uLang::CScope* GeneralizedResultTypeScope = nullptr;
	if (ResultType.IsA<uLang::CClass>())
	{
		const uLang::CClass* GeneralizedResultClass = &GetGeneralizedClass(&ResultType);
		bIsStruct = GeneralizedResultClass->IsStruct();
		GeneralizedResultType = GeneralizedResultClass;
		GeneralizedResultTypeScope = GeneralizedResultClass;
	}

	ULANG_ASSERT(GeneralizedResultType);

	const FSolarisScopeBindingData* BindingData = ClassDatabase.FindBindingDataForScope(GeneralizedResultTypeScope);
	ULANG_ASSERT(BindingData);

	if (bIsStruct)
	{
		return EmitStructArchetypeInstantiation(Expr, *GeneralizedResultType, BindingData, ResultDestination);
	}

	if (ArchetypeObjectProperty)
	{
		return EmitClassConstructorArchetypeInstantiation(Expr, BindingData);
	}

	if (Expr->CanFail(Package))
	{
		return EmitClassArchetypeInstantiationFallible(Expr, *GeneralizedResultType, BindingData, ResultDestination);
	}

	return EmitClassArchetypeInstantiationSure(Expr, *GeneralizedResultType, BindingData, ResultDestination);
}

FCodeGenerator::EEmitResult FCodeGenerator::EmitMakeNamed(const uLang::CExprMakeNamed* Expr, FProperty* ResultDestination)
{
	if (const uLang::TSPtr<uLang::CExpressionBase>& Argument = Expr->GetValue())
	{
		if (!ResultDestination)
		{
			return EmitExpression_Internal(Argument.Get(), nullptr);
		}
		EmitLetLocal(ResultDestination);
		return EmitMakeOptionFromValue(ResultDestination, [&]
		{
			return EmitExpression_Internal(Argument.Get(), (FProperty*)EResultDestination::Stack);
		});
	}
	else if (!ResultDestination)
	{
		return EEmitResult::HasNoReturn;
	}
	EmitLetLocal(ResultDestination);
	EmitOptionUnset(ResultDestination);
	return EEmitResult::HasNoReturn;
}

FCodeGenerator::EEmitResult FCodeGenerator::EmitCodeBlock(const uLang::CExprCodeBlock* Expr, FProperty* ResultDestination)
{
	AssertResultDestinationIsNotStack(ResultDestination);

	// Set Result to the result of the last statement
	EEmitResult Result = EEmitResult::HasNoReturn;
	bool bNestScope = !bSkipNextCodeBlockScope;

	bSkipNextCodeBlockScope = false;  // Reset flag
	if (bNestScope)
	{
		ScopePush();
	}

	for (const uLang::CExpressionBase* Statement : Expr->GetSubExprs())
	{
		FProperty* StatementResultDestination =
			Statement == Expr->GetSubExprs().Last()
			? ResultDestination
			: (FProperty*)EResultDestination::None;
		Result = EmitExpression_Internal(Statement, StatementResultDestination);
		if (Result == EEmitResult::HasError)
		{
			return EEmitResult::HasError;
		}
	}

	if (bNestScope)
	{
		ScopePop();
	}

	return Result;
}

FCodeGenerator::EEmitResult FCodeGenerator::EmitLet(const uLang::CExprLet& Expr, FProperty* ResultDestination)
{
	bool bHasReturn = false;
	const uLang::TArray<uLang::TSRef<uLang::CExpressionBase>>& SubExprs = Expr.GetSubExprs();
	auto First = SubExprs.begin();
	auto Last = SubExprs.end();
	if (First == Last)
	{
		return EEmitResult::HasNoReturn;
	}
	--Last;
	for (; First != Last; ++First)
	{
		switch (EmitExpression_Internal(*First, nullptr))
		{
		case EEmitResult::HasError: return EEmitResult::HasError;
		case EEmitResult::HasReturn: bHasReturn = true; break;
		case EEmitResult::HasNoReturn: break;
		}
	}
	switch (EmitExpression_Internal(*Last, ResultDestination))
	{
	case EEmitResult::HasError: return EEmitResult::HasError;
	case EEmitResult::HasReturn: bHasReturn = true; break;
	case EEmitResult::HasNoReturn: break;
	}
	return bHasReturn? EEmitResult::HasReturn : EEmitResult::HasNoReturn;
}

FCodeGenerator::EEmitResult FCodeGenerator::NoteDefer(const uLang::CExprDefer* Expr)
{
	// Ignore defer if it is empty
	if (!Expr->Expr()
		|| ((Expr->Expr()->GetNodeType() == uLang::EAstNodeType::Flow_CodeBlock) && static_cast<const uLang::CExprCodeBlock*>(Expr->Expr().Get())->IsEmpty()))
	{
		return EEmitResult::HasNoReturn;
	}

	// Add this most recently encountered defer to the end of the defer list
	ScopeCurrent->Defers.Add(uLang::TSPtr<FDeferBlockExpression>::New(Expr));

	return EEmitResult::HasNoReturn;
}

void FCodeGenerator::EmitDeferExitCalls(FScope& Scope)
{
	uLang::TSPtr<FDeferNote> DeferJump = Scope.GetRecent();

	if (DeferJump)
	{
		// Note that there was at least one early exit in this scope
		Scope.bEarlyExit = true;

		// - Push resume point after jump onto execution flow stack
		ScriptWriter << EX_PushExecutionFlow;
		FScriptWriter::LabelId ResumePoint = ScriptWriter.EmitJumpTarget();

		// - Jump to defer block in scope
		ScriptWriter << EX_Jump;

		// Store jump label relative to this location
		DeferJump->JumpLabels.Emplace(ScriptWriter.EmitJumpTarget());

		// Will then execute all previously encountered `defer` blocks within this scope and then jump back

		// Create resume point to jump back to
		ScriptWriter.CommitJump(ResumePoint);
	}
}

void FCodeGenerator::ScopePush()
{
	// Always incrementing to ensure it is unique to a given context.
	ScopeIdLast++;
	ScopeCurrent = &ScopeStack.EmplaceAt_GetRef(0, ScopeIdLast, ScriptWriter.GetBreakContextDepth(), ScriptWriter.GetFailureContextDepth());
}

bool FCodeGenerator::IsDeferWithinScope(uint32 ScopeId) const
{
	for (const FScope& Scope : ScopeStack)
	{
		if (Scope.ScopeId <= ScopeId)
		{
			// Only go as far as targeted nesting scope id
			return false;
		}

		if (Scope.Defers.Num())
		{
			return true;
		}
	}

	return false;
}

void FCodeGenerator::EmitDeferExitCallsUntilScope(uint32 ScopeId)
{
	// Iterate through each nesting scope from most recent to least recent and call any most recently
	// encountered `defer` in that scope
	for (FScope& Scope : ScopeStack)
	{
		if (Scope.ScopeId <= ScopeId)
		{
			// Only go as far as targeted nesting scope id
			return;
		}

		EmitDeferExitCalls(Scope);
	}
}

bool FCodeGenerator::ScopePop()
{
	//~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~
	// Check for ScopePop()/ScopePush() mismatch and if found, try to stop gracefully
	ULANG_ENSUREF(ScopeCurrent, "VM Code generation - mismatched `ScopePop()` missing / too few corresponding `ScopePush()`.");

	if (!ScopeCurrent)
	{
		return true;
	}

	//~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~
	// Decrease scope stack depth

	// Make copy of scope info
	FScope ScopeCurrentCopy(*ScopeCurrent);

	// Decrease scope - this must be done before generating any defer blocks
	ScopeStack.RemoveAt(0);
	ScopeCurrent = ScopeStack.Num() ? &ScopeStack[0] : nullptr;

	//~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~
	// Generate defer blocks and jump points
	FScriptWriter::LabelId ContinuePoint = FScriptWriter::LabelId::Unspecified;

	if (ScopeCurrentCopy.bEarlyExit)
	{
		// Push continue address when this point is reached via non-early exit
		ScriptWriter << EX_PushExecutionFlow;
		ContinuePoint = ScriptWriter.EmitJumpTarget();
	}

	// Iterate through any defer blocks backwards (last-in, first-out)
	for (int index = ScopeCurrentCopy.Defers.Num() - 1; index >= 0; index--)
	{
		const uLang::TSPtr<FDeferNote>& DeferJump = ScopeCurrentCopy.Defers[index];

		// If defer is jump target commit its jump points
		ScriptWriter.CommitJumps(DeferJump->JumpLabels);

		// Note that the scope stack depth could be increased when emitting defer blocks,
		// though it should return back to the current depth by the time it returns here.
		EEmitResult DeferResult = DeferJump->Process(this);
		if (DeferResult == EEmitResult::HasError)
		{
			return false;
		}
	}

	if (ScopeCurrentCopy.bEarlyExit)
	{
		// Resume at popped caller address for early exit - or continue below for non-early exit
		ScriptWriter << EX_PopExecutionFlow;

		// Continue point for non-early exits
		ScriptWriter.CommitJump(ContinuePoint);
	}


	return true;
}

FCodeGenerator::EEmitResult FCodeGenerator::EmitReturn(const uLang::CExprReturn* Expr, FProperty* /*ResultDestination*/)
{
	return EmitImplicitOrExplicitReturn(Expr->Result().Get());
}

FCodeGenerator::EEmitResult FCodeGenerator::EmitImplicitOrExplicitReturn(const uLang::CExpressionBase* Value)
{
	//~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~
	// Store result
	FProperty* ReturnProperty = ((UFunction*)TargetContext.Struct)->GetReturnProperty();

	if (CanFail())
	{
		ULANG_ASSERT(ReturnProperty);

		// If the current method can fail, and doesn't return an object, make a set option from the return value.
		EmitLetLocal(ReturnProperty);
		EEmitResult Result = EmitMakeOptionFromValue(ReturnProperty, [this, Value]()
		{
			if (bConstructor)
			{
				ScriptWriter << EX_ByteConst;
				ScriptWriter << static_cast<uint8>(EVerseTrue::Value);
				FScopedScriptLayer TempLayer(ScriptWriter);
				return EmitExpression_Internal(Value, nullptr);
			}
			else if (Value)
			{
				return EmitExpression_Internal(Value, (FProperty*)EResultDestination::Stack);
			}
			else
			{
				// If returning void, emit EVerseTrue::Value
				ScriptWriter << EX_ByteConst;
				ScriptWriter << static_cast<uint8>(EVerseTrue::Value);
				return EEmitResult::HasNoReturn;
			}
		});

		if (Result == EEmitResult::HasError)
		{
			return EEmitResult::HasError;
		}
	}
	else if (bConstructor)
	{
		EEmitResult Result = EmitExpression_Internal(Value, nullptr);
		if (Result == EEmitResult::HasError)
		{
			return EEmitResult::HasError;
		}
	}
	else if (Value)
	{
		EEmitResult Result = EmitExpression_Internal(Value, ReturnProperty);
		if (Result == EEmitResult::HasError)
		{
			return EEmitResult::HasError;
		}
	}

	// For coroutines, also set the return property of the function itself
	if (IsTargetCoroutine())
	{
		EmitSetCoroutineResult(ECoroutineResult::Complete);
	}

	//~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~
	// Execute any encountered `defer` blocks
	// - ensure this is done *after* evaluating any returned result

	// Iterate through all nesting scopes from most recent to least recent and call any most recently encountered `defer` in that scope
	for (FScope& Scope : ScopeStack)
	{
		EmitDeferExitCalls(Scope);
	}

	//~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~
	// Clean up any active STM
	EmitIrStmEnd();

	//~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~
	// Emit return

	// Counterintuitively, EX_Return is always followed by EX_Nothing, because return values are always just EX_Let expressions on a return FProperty
	EmitIrStmLeaveFrame();
	ScriptWriter << EX_Return;
	ScriptWriter << EX_Nothing;

	return EEmitResult::HasReturn;
}

FCodeGenerator::EEmitResult FCodeGenerator::EmitIrAllOne(const uLang::CIrAllOne* Expr, FProperty* ResultDestination)
{
	FProperty* PrevResultDestination = nullptr;
	const uLang::CNormalType& ResultType = Expr->GetResultType(*Program)->GetNormalType();

	TArray<FScriptWriter::LabelId, TInlineAllocator<1>> NewFirstDoneEndLabels;
	TGuardValue<TArray<FScriptWriter::LabelId, TInlineAllocator<1>>> GuardFirstDoneEndLabels(FirstDoneEndLabels, NewFirstDoneEndLabels);

	TArray<FScriptWriter::FailureLabelArrayType*> SavedForFailureContexts;
	if (!bCodegenUsingAutoRTFM)
	{
		SavedForFailureContexts = ::MoveTemp(ForFailureContexts);
		ForFailureContexts.Empty();
	}

	{
		// Wrap in additional scope when result is desired.
		FScopeGuard NewScope(this);

		// Create temporary variable to receive the result if necessary
		if (Expr->_bAll && ResultDestination)
		{
			PrevResultDestination = ResultDestination;
			ResultDestination = CreateLocalTemp(VarNameForResult, &ResultType, Expr);
		}

		// Protect against failure in iterator setup 
		FScriptWriter::FailureLabelArrayType SetupFailureLabels;
		int32 SetupTransactionId = -1;
		FScriptWriter::LabelId SetupAbortJumpOffset = FScriptWriter::LabelId::Unspecified;
		TArray<int32> SavedForLoopOpenTransactionIds;
		if (!bCodegenUsingAutoRTFM)
		{
			ScriptWriter.BeginFailureContext();
			ForFailureContexts.Add(&SetupFailureLabels);
			{
				FScopedScriptLayer TempLayer(ScriptWriter); // Force emit of StmCommit before evaluating set up of iterators
				EmitIrStmBegin();
			}
		}
		else
		{
			SavedForLoopOpenTransactionIds = ::MoveTemp(ForLoopOpenTransactionIds);
			ForLoopOpenTransactionIds.Empty();

			SetupTransactionId = NextTransactionId++;
			ForLoopOpenTransactionIds.Add(SetupTransactionId);

			ScriptWriter << EX_AutoRtfmTransact;
			ScriptWriter << SetupTransactionId;
			SetupAbortJumpOffset = ScriptWriter.EmitJumpTarget();
		}

		TGuardValue<int32> ForLoopCurrentIteratorTransactionIdGuard(ForLoopCurrentIteratorTransactionId, bCodegenUsingAutoRTFM ? (NextTransactionId++) : 0);

		TGuardValue<bool> LoopBodyGuard(bInsideLoop, true);

		if (EmitExpression_Internal(Expr->_Iteration, ResultDestination) == EEmitResult::HasError)
		{
			if (!bCodegenUsingAutoRTFM)
			{
				ForFailureContexts = SavedForFailureContexts;
			}
			else 
			{
				ForLoopOpenTransactionIds = SavedForLoopOpenTransactionIds;
			}
			return EEmitResult::HasError;
		}

		if (!bCodegenUsingAutoRTFM)
		{
			// Need to know if we passed the body at least once even in the case of all
			if (!Expr->_bAll)
			{
				ScriptWriter << EX_Jump;
				SetupFailureLabels.Add(ScriptWriter.EmitJumpTarget());
			}

			EmitIrStmCommit(true);
		}
		else
		{
			// if we got here to the end of the iteration AND we're still inside the setup transaction, it needs to be aborted
			ScriptWriter << EX_AutoRtfmStopTransact;
			ScriptWriter << SetupTransactionId;
			ScriptWriter << EAutoRtfmStopTransactMode::AbortingExit;
		}

		if (!bCodegenUsingAutoRTFM)
		{
			// If failure context is used, then add rollback here
			if (SetupFailureLabels.Num() > 0)
			{
				// This landing pad rolls back the setup transaction when a domain expression
				// fails. It is reached by fall-through, so the success path must jump over it.
				ScriptWriter << EX_Jump;
				FScriptWriter::LabelId SkipSetupRollbackLabel = ScriptWriter.EmitJumpTarget();

				ScriptWriter.CommitJumps(SetupFailureLabels);
				EmitIrStmRollback(false);

				ScriptWriter.CommitJump(SkipSetupRollbackLabel);
			}
			ForFailureContexts = SavedForFailureContexts;
		}
		else
		{
			ScriptWriter.CommitJump(SetupAbortJumpOffset);

			ForLoopOpenTransactionIds = SavedForLoopOpenTransactionIds;
		}

		if (!Expr->_bAll)
		{
			if (!bCodegenUsingAutoRTFM)
			{
				ScriptWriter << EX_Jump;
				if (!ScriptWriter.EmitFailureContextJumpTarget())
				{
					AppendGlitch(Expr, uLang::EDiagnostic::ErrAssembler_Internal, "Failed to emit fail jump target in 'first'.");
					return EEmitResult::HasError;
				}
			}
			else
			{
				ScriptWriter << EX_AutoRtfmAbort;
			}
		}

		// This is where we ends up after first gets its value, or for has iterated over all values.
		ScriptWriter.CommitJumps(FirstDoneEndLabels);

		// Moves the result to destination, only for all and if there is a result
		if (Expr->_bAll && ResultDestination)
		{
			// This also clears Source so it can be re-used in case this code runs multiple times in a row
			UFunction* MoveFunction;
			if (ResultDestination->IsA<FArrayProperty>())
			{
				MoveFunction = USolarisArrayLibrary::StaticClass()->FindFunctionByName(GET_FUNCTION_NAME_CHECKED(USolarisArrayLibrary, Move));
				ULANG_ASSERT(PrevResultDestination->IsA<FArrayProperty>());
			}
			else if (ResultDestination->IsA<FVerseStringProperty>())
			{
				MoveFunction = USolarisMathLibrary_String::StaticClass()->FindFunctionByName(GET_FUNCTION_NAME_CHECKED(USolarisMathLibrary_String, Move));
				ULANG_ASSERT(PrevResultDestination->IsA<FVerseStringProperty>());
			}
			else if (ResultDestination->IsA<FMapProperty>())
			{
				MoveFunction = USolarisMapLibrary::StaticClass()->FindFunctionByName(GET_FUNCTION_NAME_CHECKED(USolarisMapLibrary, Move));
				ULANG_ASSERT(PrevResultDestination->IsA<FMapProperty>());
			}
			else
			{
				ULANG_ERRORF("Only CArrayType, CMapType, and CGeneratorType are supported as result type of CIrFor");
				MoveFunction = nullptr;
			}
			ULANG_ASSERT(MoveFunction);
			ScriptWriter << EX_CallMath;
			ScriptWriter << MoveFunction;
			EmitLocal(PrevResultDestination);
			EmitLocal(ResultDestination);
			ScriptWriter << EX_EndFunctionParms;
		}
	}
	return EEmitResult::HasNoReturn;
}

FCodeGenerator::EEmitResult FCodeGenerator::EmitIf(const uLang::CExprIf* Expr, FProperty* ResultDestination)
{
	AssertResultDestinationIsNotStack(ResultDestination);

	FScriptWriter::FailureLabelArrayType FailureSkipLabels;
	const bool bNeedsStm = !bCodegenUsingAutoRTFM && MayWriteStmState(Expr->GetCondition());

	if(!bCodegenUsingAutoRTFM)
	{
		// Emit the condition subexpression in a failure context.
		ScriptWriter.BeginFailureContext();
		if (bNeedsStm)
		{
			FScopedScriptLayer TempLayer(ScriptWriter);
			EmitIrStmBegin();
		}
	}

	// Wrap if in its own scope to group test+then blocks.
	// This also ensures scoping of local variables that follow in the surrounding block
	// that may otherwise use/redefine the same identifier
	// Note that the failure context and this scope are interleaved
	ScopePush();

	bSkipNextCodeBlockScope = true;

	int32 ConditionTransactionId = -1;
	FScriptWriter::LabelId JumpToElseLabel = FScriptWriter::LabelId::Unspecified;
	if(bCodegenUsingAutoRTFM)
	{
		ConditionTransactionId = NextTransactionId++;
		ScriptWriter << EX_AutoRtfmTransact;
		ScriptWriter << ConditionTransactionId;
		JumpToElseLabel = ScriptWriter.EmitJumpTarget();
	}

	const EEmitResult ConditionResult = EmitExpression_Internal(Expr->GetCondition(), (FProperty*)EResultDestination::None);

	if(!bCodegenUsingAutoRTFM)
	{
		bSkipNextCodeBlockScope = false;  // Normally will already be false, though this ensures it in the case of an error, etc.
		ScriptWriter.EndFailureContext(FailureSkipLabels); // Stash away the failure indices which we will apply after processing the clause body
	}

	if (ConditionResult == EEmitResult::HasError)
	{
		return EEmitResult::HasError;
	}

	if(bCodegenUsingAutoRTFM)
	{
		ScriptWriter << EX_AutoRtfmStopTransact;
		ScriptWriter << ConditionTransactionId;
		ScriptWriter << EAutoRtfmStopTransactMode::GracefulExit;
		bSkipNextCodeBlockScope = false;  // Normally will already be false, though this ensures it in the case of an error, etc.
	}

	const bool bConditionHasReturn = ConditionResult == EEmitResult::HasReturn;

	if (bNeedsStm)
	{
		EmitIrStmCommit(true);
	}

	// Emit the then clause subexpression.
	bool bThenHasReturn = false;
	if (Expr->GetThenClause())
	{
		bSkipNextCodeBlockScope = true;
		const EEmitResult ThenResult = EmitExpression_Internal(Expr->GetThenClause(), (Expr->_bIsFilter || Expr->GetElseClause()) ? ResultDestination : nullptr);
		bSkipNextCodeBlockScope = false;  // Normally will already be false, though this ensures it in the case of an error, etc.
		if (ThenResult == EEmitResult::HasError)
		{
			return EEmitResult::HasError;
		}
		bThenHasReturn = ThenResult == EEmitResult::HasReturn;
	}

	// End if test+then scope
	ScopePop();
	
	FScriptWriter::LabelId JumpToEndLabel = FScriptWriter::LabelId::Unspecified;
	if(bCodegenUsingAutoRTFM)
	{
		ScriptWriter << EX_Jump;
		JumpToEndLabel = ScriptWriter.EmitJumpTarget();
	}

	TArray<FScriptWriter::LabelId, TInlineAllocator<1>> PatchEndLabels;

	if(!bCodegenUsingAutoRTFM)
	{
		// Unless then contained a return, jump over the rollback/else when needed.
		if (!bThenHasReturn && (bNeedsStm || Expr->GetElseClause()))
		{
			ScriptWriter << EX_Jump;
			PatchEndLabels.Add(ScriptWriter.EmitJumpTarget());
		}
	
		// Patch the condition failure jumps to the start of the else clause.
		if (FailureSkipLabels.Num() > 0)
		{
			ScriptWriter.CommitJumps(FailureSkipLabels);
		}
		if (bNeedsStm)
		{
			EmitIrStmRollback(false); // Already decremented after StmCommit
		}
	}
	else
	{
		// Else Label
		ScriptWriter.CommitJump(JumpToElseLabel);
	}

	// Emit the else clause subexpression.
	bool bElseHasReturn = false;
	if (Expr->GetElseClause())
	{
		const EEmitResult ElseResult = EmitExpression_Internal(Expr->GetElseClause(), ResultDestination);
		if (ElseResult == EEmitResult::HasError)
		{
			return EEmitResult::HasError;
		}
		bElseHasReturn = ElseResult == EEmitResult::HasReturn;
	}
	
	if(!bCodegenUsingAutoRTFM)
	{
		// Patch the jump at the end of the then clause to the end of the if.
		ScriptWriter.CommitJumps(PatchEndLabels);
	}
	else
	{
		// End Label
		ScriptWriter.CommitJump(JumpToEndLabel);
	}

	const bool bHasReturn = bConditionHasReturn || (bThenHasReturn && bElseHasReturn);
	return bHasReturn ? EEmitResult::HasReturn : EEmitResult::HasNoReturn;
}

FCodeGenerator::EEmitResult FCodeGenerator::EmitIrArrayAdd(const uLang::CIrArrayAdd* Expr, FProperty* ResultDestination)
{
	if (ResultDestination == (FProperty*)EResultDestination::Stack)
	{
		ULANG_ERRORF("Need code for stack");
		return EEmitResult::HasError;
	}
	else if (ResultDestination)
	{
		UFunction* ArrayAddFunction;
		if (ResultDestination->IsA<FArrayProperty>())
		{
			ArrayAddFunction = USolarisArrayLibrary::StaticClass()->FindFunctionByName(GET_FUNCTION_NAME_CHECKED(USolarisArrayLibrary, Add));
		}
		else if (ResultDestination->IsA<FVerseStringProperty>())
		{
			ArrayAddFunction = USolarisMathLibrary_String::StaticClass()->FindFunctionByName(GET_FUNCTION_NAME_CHECKED(USolarisMathLibrary_String, Add));
		}
		else
		{
			ULANG_ERRORF("Only CArrayType and CMapType are supported as result type of CIrArrayAdd");
			ArrayAddFunction = nullptr;
		}
		ULANG_ASSERT(ArrayAddFunction);
		ScriptWriter << EX_CallMath;
		ScriptWriter << ArrayAddFunction;
		EmitLocal(ResultDestination);
		EEmitResult Result = EmitExpression_Internal(Expr->_Source, (FProperty*)EResultDestination::Stack);
		ScriptWriter << EX_EndFunctionParms;
		return Result;
	}
	else
	{
		return EmitExpression_Internal(Expr->_Source, nullptr);
	}
}

FCodeGenerator::EEmitResult FCodeGenerator::EmitIrMapAdd(const uLang::CIrMapAdd* Expr, FProperty* ResultDestination)
{
	bool bHasReturn = false;
	if(ResultDestination)
	{
		AssertResultDestinationIsNotStack(ResultDestination);
		UFunction* MapAddFunction = USolarisMapLibrary::StaticClass()->FindFunctionByName(GET_FUNCTION_NAME_CHECKED(USolarisMapLibrary, Add));
		ULANG_ASSERT(MapAddFunction);
		ScriptWriter << EX_CallMath;
		ScriptWriter << MapAddFunction;

		EmitLocal(ResultDestination);
		
		switch (EmitExpression_Internal(Expr->_Key, (FProperty*)EResultDestination::Stack))
		{
		case EEmitResult::HasError: return EEmitResult::HasError;
		case EEmitResult::HasReturn: bHasReturn = true; break;
		case EEmitResult::HasNoReturn: break;
		};

		switch (EmitExpression_Internal(Expr->_Value, (FProperty*)EResultDestination::Stack))
		{
		case EEmitResult::HasError: return EEmitResult::HasError;
		case EEmitResult::HasReturn: bHasReturn = true; break;
		case EEmitResult::HasNoReturn: break;
		};

		ScriptWriter << EX_EndFunctionParms;
	}
	else
	{
		switch (EmitExpression_Internal(Expr->_Key, nullptr))
		{
		case EEmitResult::HasError: return EEmitResult::HasError;
		case EEmitResult::HasReturn: bHasReturn = true; break;
		case EEmitResult::HasNoReturn: break;
		};

		switch (EmitExpression_Internal(Expr->_Value, nullptr))
		{
		case EEmitResult::HasError: return EEmitResult::HasError;
		case EEmitResult::HasReturn: bHasReturn = true; break;
		case EEmitResult::HasNoReturn: break;
		};
	}

	return bHasReturn ? EEmitResult::HasReturn : EEmitResult::HasNoReturn;
}

FCodeGenerator::EEmitResult FCodeGenerator::EmitIrArrayUnsafeCall(const uLang::CIrArrayUnsafeCall* Expr, FProperty* ResultDestination)
{
	if (ResultDestination == (FProperty*)EResultDestination::None)
	{
		if (EmitExpression_Internal(Expr->_Callee, ResultDestination) == EEmitResult::HasError)
		{
			return EEmitResult::HasError;
		}
		if (EmitExpression_Internal(Expr->_Argument, ResultDestination) == EEmitResult::HasError)
		{
			return EEmitResult::HasError;
		}
		return EEmitResult::HasNoReturn;
	}
	if (ResultDestination != (FProperty*)EResultDestination::Stack)
	{
		EmitLetLocal(ResultDestination);
	}
	UFunction* UnsafeCallFunction = USolarisArrayLibrary::StaticClass()->FindFunctionByName(GET_FUNCTION_NAME_CHECKED(USolarisArrayLibrary, UnsafeCall));
	ULANG_ASSERT(UnsafeCallFunction);
	ScriptWriter << EX_CallMath;
	ScriptWriter << UnsafeCallFunction;
	if (EmitExpression_Internal(Expr->_Callee, (FProperty*)EResultDestination::Stack) == EEmitResult::HasError)
	{
		return EEmitResult::HasError;
	}
	if (EmitExpression_Internal(Expr->_Argument, (FProperty*)EResultDestination::Stack) == EEmitResult::HasError)
	{
		return EEmitResult::HasError;
	}
	ScriptWriter << EX_EndFunctionParms;
	return EEmitResult::HasNoReturn;
}

FCodeGenerator::EEmitResult FCodeGenerator::EmitIrConvertToDynamic(const uLang::CIrConvertToDynamic* Expr, FProperty* ResultDestination)
{
	if (!ResultDestination)
	{
		return EmitExpression_Internal(Expr->Operand().Get(), ResultDestination);
	}
	else
	{
		EmitLetLocal(ResultDestination);
		UFunction* ConvertFunction = UVerseDynamicallyTypedValueLibrary::StaticClass()->FindFunctionByName(GET_FUNCTION_NAME_CHECKED(UVerseDynamicallyTypedValueLibrary, ConvertToDynamicallyTypedValue));
		ULANG_ASSERT(ConvertFunction);
		ScriptWriter << EX_CallMath;
		ScriptWriter << ConvertFunction;
		EmitRuntimeType(Expr->Operand()->GetResultType(*Program), Expr);
		EEmitResult ValueResult = EmitExpression_Internal(Expr->Operand(), (FProperty*)EResultDestination::Stack);
		ScriptWriter << EX_EndFunctionParms;
		return ValueResult;
	}
}

FCodeGenerator::EEmitResult FCodeGenerator::EmitIrConvertFromDynamic(const uLang::CIrConvertFromDynamic* Expr, FProperty* ResultDestination)
{
	if (!ResultDestination)
	{
		// If the result isn't used, just evaluate the subexpression for side effects.
		return EmitExpression_Internal(Expr->Operand().Get(), ResultDestination);
	}
	else
	{
		EmitLetLocal(ResultDestination);
		UFunction* ConvertFunction = UVerseDynamicallyTypedValueLibrary::StaticClass()->FindFunctionByName(GET_FUNCTION_NAME_CHECKED(UVerseDynamicallyTypedValueLibrary, ConvertFromDynamicallyTypedValue));
		ULANG_ASSERT(ConvertFunction);
		ScriptWriter << EX_CallMath;
		ScriptWriter << ConvertFunction;
		EmitRuntimeType(Expr->IrGetResultType(), Expr);
		EEmitResult ValueResult = EmitExpression_Internal(Expr->Operand(), (FProperty*)EResultDestination::Stack);
		ScriptWriter << EX_EndFunctionParms;
		return ValueResult;
	}
}

FCodeGenerator::EEmitResult FCodeGenerator::EmitIrDataOfDynamic(const uLang::CIrDataOfDynamic* Expr, EResultDestination ResultDestination)
{
	if (ResultDestination == EResultDestination::None)
	{
		return EmitExpression_Internal(Expr->Operand(), nullptr);
	}
	UFunction* Function = UVerseDynamicallyTypedValueLibrary::StaticClass()->FindFunctionByName(GET_FUNCTION_NAME_CHECKED(UVerseDynamicallyTypedValueLibrary, DataOfDynamicallyTypedValue));
	ULANG_ASSERT(Function);
	const uLang::CTypeBase* PositiveValueType = Expr->IrGetResultType()->GetNormalType().AsChecked<uLang::CReferenceType>().PositiveValueType();
	FProperty* ScratchProperty = CreateLocalTemp(VarNameExprResultStack, PositiveValueType, Expr);
	ScriptWriter << EX_CallMath;
	ScriptWriter << Function;
	EmitRuntimeType(PositiveValueType, Expr);
	EEmitResult OperandResult = EmitExpression_Internal(Expr->Operand(), (FProperty*)EResultDestination::Stack);
	ScriptWriter << EX_PropertyConst;
	ScriptWriter << FindOrAddFPropertyForRuntimeType(PositiveValueType, Expr);
	EmitLocal(ScratchProperty);
	ScriptWriter << EX_EndFunctionParms;
	return OperandResult;
}

FCodeGenerator::EEmitResult FCodeGenerator::EmitIrFor(const uLang::CIrFor* Expr, FProperty* ResultDestination)
{
	FProperty* PrevResultDestination = nullptr;
	const uLang::CNormalType& ResultType = Expr->GetResultType(*Program)->GetNormalType();

	TArray<FScriptWriter::FailureLabelArrayType*> SavedForFailureContexts;
	
	// Protect against failure in iterator setup 
	FScriptWriter::FailureLabelArrayType SetupFailureLabels;
	int32 SetupTransactionId = -1;
	FScriptWriter::LabelId SetupAbortJumpOffset = FScriptWriter::LabelId::Unspecified;
	TArray<int32> SavedForLoopOpenTransactionIds;
	if(!bCodegenUsingAutoRTFM)
	{
		ScriptWriter.BeginFailureContext();
		ForFailureContexts.Add(&SetupFailureLabels);
		{
			FScopedScriptLayer TempLayer(ScriptWriter); // Force emit of StmCommit before evaluating set up of iterators
			EmitIrStmBegin();
		}
	}
	else
	{
		// if we are the outermost for loop expression, then set up a failure
		// context to wrap the iterator setup
		//
		// if we are not the outermost, then a failure context is already set up from
		// the parent for loop expression - maybe we can merge this into that but for
		// now just close that one and start a new one
		{
			// close the parent iterator failure context
			ScriptWriter << EX_AutoRtfmStopTransact;
			ScriptWriter << ForLoopCurrentIteratorTransactionId;
			ScriptWriter << EAutoRtfmStopTransactMode::GracefulExit;
		}

		SetupTransactionId = NextTransactionId++;
		ForLoopOpenTransactionIds.Add(SetupTransactionId);

		ScriptWriter << EX_AutoRtfmTransact;
		ScriptWriter << SetupTransactionId;
		SetupAbortJumpOffset = ScriptWriter.EmitJumpTarget();
	}

	// Set up some handy shortcuts
	const uLang::CExpressionBase* Iterable = !Expr->_Definition->Value() ? Expr->_Definition->ValueDomain() : Expr->_Definition->Value();
	const uLang::CNormalType& IterableType = Iterable->GetResultType(*Program)->GetNormalType();

	// Determine container to iterate over
	FProperty* IterableProperty = FindLocalProperty(*Iterable);
	if (!IterableProperty)
	{
		// Copy the iterable into a temp variable, then use that
		IterableProperty = CreateLocalTemp(VarNameForIterable, &IterableType, Expr);
		EEmitResult Result = EmitExpression_Internal(Iterable, IterableProperty);
		if (Result == EEmitResult::HasError)
		{
			return EEmitResult::HasError;
		}
	}

	// Iteration body scope	begin
	ScopePush();

	uLang::CDataDefinition* KeyDefinition = Expr->_KeyMember.Get();
	uLang::CDataDefinition* ValueDefinition = Expr->_DataMember.Get();

	// Need to declare these outside if-else-statement since they will be used afterwards.
	FProperty* IndexProperty;
	FScriptWriter::LabelId LoopBeginLabel;
	FScriptWriter::LabelId PatchLoopEndLabel;

	if (IterableType.IsA<uLang::CArrayType>())
	{
		// It's an array, loop over its elements

		// Set array index to zero
		IndexProperty = KeyDefinition
			? CreateLocal(KeyDefinition, Expr)
			: CreateLocalTemp(VarNameForIndex, Program->_intType, Expr);
		EmitLetLocal(IndexProperty);
		EmitInt64Constant(0);

		// Get and store the array count
		FProperty* ArrayLengthProperty = CreateLocalTemp(VarNameForLength, Program->_intType, Expr);
		UFunction* ArrayLengthFunction = IntrinsicSemanticToUnrealFunctionMap.LookupSemanticUnrealFunction(Program->_ArrayLength, &IterableType);
		ULANG_ASSERT(ArrayLengthFunction);
		EmitLetLocal(ArrayLengthProperty);
		ScriptWriter << EX_CallMath;
		ScriptWriter << ArrayLengthFunction;
		EmitLocal(IterableProperty);
		ScriptWriter << EX_EndFunctionParms;

		// Create local variable for the iterable item
		FProperty* ArrayItemProperty = CreateLocal(ValueDefinition, Expr);

		EmitIrStmBegin();
		// Loop until index reaches the array count
		LoopBeginLabel = ScriptWriter.CreateLabel();

		// Compare index with array count, and if greater or equal (not less), exit the loop
		ScriptWriter << EX_JumpIfNot;
		PatchLoopEndLabel = ScriptWriter.EmitJumpTarget();
		ScriptWriter << EX_CallMath;
		ScriptWriter << GetFunctionIntLess();
		EmitLocal(IndexProperty);
		EmitLocal(ArrayLengthProperty);
		ScriptWriter << EX_EndFunctionParms;

		// Access the array element designated by the index and copy into the iterable item variable
		EmitLetLocal(ArrayItemProperty);

		if (IterableProperty->IsA<FVerseStringProperty>())
		{
			ScriptWriter << EX_CallMath;
			UFunction* UncheckedCallFunction = USolarisMathLibrary_String::StaticClass()->FindFunctionByName(GET_FUNCTION_NAME_CHECKED(USolarisMathLibrary_String, UncheckedCall));
			ULANG_ASSERT(UncheckedCallFunction);
			ScriptWriter << UncheckedCallFunction;
			EmitLocal(IterableProperty);
			EmitLocal(IndexProperty);
			ScriptWriter << EX_EndFunctionParms;
		}
		else
		{
			ScriptWriter << EX_ArrayGetByRef;
			EmitLocal(IterableProperty);
			// convert the i64 index to i32 for EX_ArrayGetByRef
			EmitConvertLocalI32I64(IndexProperty);
		}
	}
	else if (IterableType.IsA<uLang::CGeneratorType>())
	{
		// It's a generator
		// TODO: But this is actually implemented on top of an array. 
		// TODO: the key difference is that the Index domain needs to mirror the Value range, but we still need to drive this with a secret integer index

		// The secret index is always a temp for generators
		IndexProperty = CreateLocalTemp(VarNameForIndex, Program->_intType, Expr);
		EmitLetLocal(IndexProperty);
		EmitInt64Constant(0);

		// Set generator index to zero
		FProperty* DomainProperty = KeyDefinition ? CreateLocal(KeyDefinition, Expr) : nullptr;

		// Get and store the array count
		FProperty* ArrayLengthProperty = CreateLocalTemp(VarNameForLength, Program->_intType, Expr);
		UFunction* ArrayLengthFunction = IntrinsicSemanticToUnrealFunctionMap.LookupSemanticUnrealFunction(Program->_ArrayLength, &IterableType);
		ULANG_ASSERT(ArrayLengthFunction);
		EmitLetLocal(ArrayLengthProperty);
		ScriptWriter << EX_CallMath;
		ScriptWriter << ArrayLengthFunction;
		EmitLocal(IterableProperty);
		ScriptWriter << EX_EndFunctionParms;

		// Create local variable for the iterable item
		FProperty* ArrayItemProperty = CreateLocal(ValueDefinition, Expr);

		EmitIrStmBegin();
		// Loop until index reaches the array count
		LoopBeginLabel = ScriptWriter.CreateLabel();

		// Compare index with array count, and if greater or equal (not less), exit the loop
		ScriptWriter << EX_JumpIfNot;
		PatchLoopEndLabel = ScriptWriter.EmitJumpTarget();
		ScriptWriter << EX_CallMath;
		ScriptWriter << GetFunctionIntLess();
		EmitLocal(IndexProperty);
		EmitLocal(ArrayLengthProperty);
		ScriptWriter << EX_EndFunctionParms;

		// Access the array element designated by the index and copy into the iterable item variable
		EmitLetLocal(ArrayItemProperty);

		ScriptWriter << EX_ArrayGetByRef;
		EmitLocal(IterableProperty);
		// convert the i64 index to i32 for EX_ArrayGetByRef
		EmitConvertLocalI32I64(IndexProperty);

		if (DomainProperty)
		{
			// Copy the Item property to the domain
			EmitLetLocal(DomainProperty);
			EmitLocal(ArrayItemProperty);
		}
	}
	else if (IterableType.IsA<uLang::CMapType>())
	{
		// It's a map, loop over its elements

		// Start with a map index of 0
		IndexProperty = CreateLocalTemp(VarNameForIndex, Program->_intType, Expr);
		EmitLetLocal(IndexProperty);
		EmitInt64Constant(0);

		// Create local variable for the iterable key and value.
		FProperty* KeyProperty = nullptr;
		if (KeyDefinition)
		{
			KeyProperty = CreateLocal(KeyDefinition, Expr);
		}
		FProperty* ValueProperty = CreateLocal(ValueDefinition, Expr);

		EmitIrStmBegin();
		// Create a label for the beginning of the loop.
		LoopBeginLabel = ScriptWriter.CreateLabel();

		// Get the next valid index.
		UFunction* GetNextValidIndexFunction = USolarisMapLibrary::StaticClass()->FindFunctionByName(GET_FUNCTION_NAME_CHECKED(USolarisMapLibrary, GetNextValidIndex));
		EmitLetLocal(IndexProperty);
		ScriptWriter << EX_CallMath;
		ScriptWriter << GetNextValidIndexFunction;
		EmitLocal(IterableProperty);
		EmitLocal(IndexProperty);
		ScriptWriter << EX_EndFunctionParms;

		// If the next valid index was -1, we've reached the end of the map, so exit the loop.
		UFunction* IntNotEqualFunction = USolarisMathLibrary_Int::StaticClass()->FindFunctionByName(GET_FUNCTION_NAME_CHECKED(USolarisMathLibrary_Int, PredicateNotEqual));
		ScriptWriter << EX_JumpIfNot;
		PatchLoopEndLabel = ScriptWriter.EmitJumpTarget();
		ScriptWriter << EX_CallMath;
		ScriptWriter << IntNotEqualFunction;
		EmitLocal(IndexProperty);
		EmitInt64Constant(-1);
		ScriptWriter << EX_EndFunctionParms;

		// Access the value designated by the map index and copy into the iterable key variable
		if (KeyProperty)
		{
			UFunction* GetKeyByIndexFunction = USolarisMapLibrary::StaticClass()->FindFunctionByName(GET_FUNCTION_NAME_CHECKED(USolarisMapLibrary, GetKeyByIndex));
			EmitLetLocal(KeyProperty);
			ScriptWriter << EX_CallMath;
			ScriptWriter << GetKeyByIndexFunction;
			EmitLocal(IterableProperty);
			EmitLocal(IndexProperty);
			ScriptWriter << EX_EndFunctionParms;
		}

		// Access the value designated by the map index and copy into the iterable value variable
		UFunction* GetValueByIndexFunction = USolarisMapLibrary::StaticClass()->FindFunctionByName(GET_FUNCTION_NAME_CHECKED(USolarisMapLibrary, GetValueByIndex));
		EmitLetLocal(ValueProperty);
		ScriptWriter << EX_CallMath;
		ScriptWriter << GetValueByIndexFunction;
		EmitLocal(IterableProperty);
		EmitLocal(IndexProperty);
		ScriptWriter << EX_EndFunctionParms;
	}
	else if (IterableType.IsA<uLang::CRangeType>())
	{
		// It's an integer range: loop over the integers >= range.left and < range.right.
		FProperty* RangeLeftProperty = FVerseIntRange::StaticStruct()->FindPropertyByName(GET_MEMBER_NAME_CHECKED(FVerseIntRange, Left));
		FProperty* RangeRightProperty = FVerseIntRange::StaticStruct()->FindPropertyByName(GET_MEMBER_NAME_CHECKED(FVerseIntRange, Right));

		// Start with the iteration index set to the left hand side of the range.
		IndexProperty = CreateLocal(Expr->_DataMember, Expr);

		if (!ULANG_ENSUREF(IndexProperty, "Missing expected index definition in iteration."))
		{
			return EEmitResult::HasError;
		}
		EmitLetLocal(IndexProperty);
		EmitLocalStructMember(RangeLeftProperty, IterableProperty);

		EmitIrStmBegin();
		// Loop until the iteration index is >= the right hand side of the range.
		LoopBeginLabel = ScriptWriter.CreateLabel();

		// Compare index with the right hand side of the range, and if greater or equal (not less), exit the loop
		ScriptWriter << EX_JumpIfNot;
		PatchLoopEndLabel = ScriptWriter.EmitJumpTarget();
		ScriptWriter << EX_CallMath;
		ScriptWriter << GetFunctionIntLessOrEqual();
		EmitLocal(IndexProperty);
		EmitLocalStructMember(RangeRightProperty, IterableProperty);
		ScriptWriter << EX_EndFunctionParms;
	}
	else
	{
		AppendGlitch(Expr, uLang::EDiagnostic::ErrAssembler_Internal, "Unknown iterable type.");

		return EEmitResult::HasError;
	}

	FScriptWriter::LabelId IterateAbortJumpOffset = FScriptWriter::LabelId::Unspecified;
	FScriptWriter::FailureLabelArrayType LoopFailureContext;
	TGuardValue<int32> ForLoopCurrentIteratorTransactionIdGuard(ForLoopCurrentIteratorTransactionId, bCodegenUsingAutoRTFM ? (NextTransactionId++) : 0);

	if(!bCodegenUsingAutoRTFM)
	{
		// Failures after setup is treated as continue
		ForFailureContexts.Add(&LoopFailureContext);
		ScriptWriter.BeginFailureContext();
	}
	else
	{
		// start a failure context for the 'iteration body' which is not the
		// ultimate body of the loop (which itself is not a failure context)
		// this wraps any subsequent filter expressions that are part of this
		// iteration
		ScriptWriter << EX_AutoRtfmTransact;
		ScriptWriter << ForLoopCurrentIteratorTransactionId;
		IterateAbortJumpOffset = ScriptWriter.EmitJumpTarget();
	}

	TGuardValue<bool> LoopBodyGuard(bInsideLoop, true);

	// The emits the body of the loop
	if (EmitExpression_Internal(Expr->_Body, ResultDestination) == EEmitResult::HasError)
	{
		return EEmitResult::HasError;
	}

	if(!bCodegenUsingAutoRTFM)
	{
		ForFailureContexts.Pop(); // Done with Failure in iteration
		ForFailureContexts.Pop(); // Done with Failure in setup
	}
	else
	{
		// this is where we want to go when we 'continue' this loop
		ScriptWriter.CommitJump(IterateAbortJumpOffset);
	}

	// Increment index and loop again
	FScriptWriter::LabelId IncrementLabel = ScriptWriter.CreateLabel();


	EmitIncrementLocalInteger(IndexProperty);
	ScriptWriter << EX_Jump;
	ScriptWriter.EmitBackwardsJumpTarget(LoopBeginLabel);

	if(!bCodegenUsingAutoRTFM)
	{
		// If failure context is used, then add rollback here
		if (LoopFailureContext.Num() > 0)
		{
			// A failure is continue with undo.
			ScriptWriter.CommitJumps(LoopFailureContext);
			EmitIrStmRollback();
			EmitIrStmBegin();
			ScriptWriter << EX_Jump;
			ScriptWriter.EmitBackwardsJumpTarget(IncrementLabel);
		}
	}

	// This iteration did not pass body, this rollback doesn't do anything in most cases. 
	ScriptWriter.CommitJump(PatchLoopEndLabel);

	if(!bCodegenUsingAutoRTFM)
	{
		EmitIrStmRollback();
		if (SetupFailureLabels.Num() > 0)
		{
			ScriptWriter.CommitJumps(SetupFailureLabels);
		}
		EmitIrStmRollback();
	}
	else
	{
		// if we got here to the end of the iteration AND we're still inside the setup transaction, it needs to be aborted
		ScriptWriter << EX_AutoRtfmStopTransact; 
		ScriptWriter << SetupTransactionId;
		ScriptWriter << EAutoRtfmStopTransactMode::AbortingExit;

		// this is where we want to go when this loop is totally done
		ScriptWriter.CommitJump(SetupAbortJumpOffset);
	}

	// Iteration body scope end
	ScopePop();
	return EEmitResult::HasNoReturn;
}

FCodeGenerator::EEmitResult FCodeGenerator::EmitIrIteratedBody(const uLang::CIrIteratedBody* Expr, FProperty* ResultDestination)
{
	if(!bCodegenUsingAutoRTFM)
	{
		// Used in for and first.
		// Need to close all failure contextes and software transactions created by enclosing for (created by the generators)
		for (FScriptWriter::FailureLabelArrayType::SizeType Ix = 0, EndIx = ForFailureContexts.Num(); Ix < EndIx; ++Ix)
		{
			FScriptWriter::FailureLabelArrayType* FailureContext = ForFailureContexts[EndIx - Ix - 1];
			ScriptWriter.EndFailureContext(*FailureContext);
			FScopedScriptLayer TempLayer(ScriptWriter); // Force emit of StmCommit before evaluating expression inside ArrayAdd
			EmitIrStmCommit(true);
		}
	}
	else
	{
		// we're entering the body, so we need to terminate the failure context started by the innermost loop
		ScriptWriter << EX_AutoRtfmStopTransact;
		ScriptWriter << ForLoopCurrentIteratorTransactionId;
		ScriptWriter << EAutoRtfmStopTransactMode::GracefulExit;
	
		// since we've hit the body, we also need to gracefully terminate any setup iterator expressions that
		// are still pending and waiting for us to hit the body
		for (int32 DepthIndex = 0; DepthIndex < ForLoopOpenTransactionIds.Num(); DepthIndex++)
		{
			// gracefully end any setup transactions that are active
			ScriptWriter << EX_AutoRtfmStopTransact;
			ScriptWriter << ForLoopOpenTransactionIds[ForLoopOpenTransactionIds.Num() - DepthIndex - 1];
			ScriptWriter << EAutoRtfmStopTransactMode::GracefulExit;
		}
	}

	EEmitResult Result = Expr->_Body ? EmitExpression_Internal(Expr->_Body.Get(), ResultDestination) : EEmitResult::HasNoReturn;
	if (Expr->_bIsFor)
	{
		if (!bCodegenUsingAutoRTFM)
		{
			// Create new software transactions for the next iteration of enclosing for.
			for (FScriptWriter::FailureLabelArrayType::SizeType Ix = 0, EndIx = ForFailureContexts.Num(); Ix < EndIx; ++Ix)
			{
				EmitIrStmBegin();
			}
		}
	}
	else
	{
		// Jump out of first
		ScriptWriter << EX_Jump;
		FirstDoneEndLabels.Add(ScriptWriter.EmitJumpTarget());
	}

	return Result;
}

void FCodeGenerator::EmitTypeLiteral(const uLang::CTypeBase& Type, EResultDestination ResultDestination, const uLang::CAstNode* Locus)
{
	switch (ResultDestination)
	{
	case EResultDestination::None:
		break;
	case EResultDestination::Stack:
		if (const uLang::CClass* Class = Type.GetNormalType().AsNullable<uLang::CClass>())
		{
			EmitClassLiteral(*Class, Locus);
		}
		else
		{
			EmitNonClassLiteral();
		}
		break;
	default:
		ULANG_UNREACHABLE();
	}
}

void FCodeGenerator::EmitClassLiteral(const uLang::CClass& Class, const uLang::CAstNode* Locus)
{
	ScriptWriter << EX_ObjectConst;
	EmitClassValue(Class, Locus);
	if (LinkTimeEvaluationBindingData)
	{
		if (const FSolarisScopeBindingData* BindingData = ClassDatabase.FindBindingDataForScope(Class._Generalized))
		{
			if (bLinkTimeDynamicInstantiation)
			{
				EnsureAssembleBeforeLinkTimeEvaluation(BindingData);
			}
			else
			{
				LinkTimeClassLiteralBindings.AddUnique(BindingData);
			}
		}
	}
}

void FCodeGenerator::EmitNonClassLiteral()
{
	// Emit non-`class` types as `nullptr`.  This should not be user-observable
	// - only `native` functions should be able to observe a `nullptr` `UStruct*`
	// argument.
	ScriptWriter << EX_ObjectConst;
	ScriptWriter << static_cast<UStruct*>(nullptr);
}

FCodeGenerator::EEmitResult FCodeGenerator::EmitClassDefinition(const uLang::CExprClassDefinition* Expr, EResultDestination ResultDestination)
{
	switch (ResultDestination)
	{
	case EResultDestination::None:
		break;
	case EResultDestination::Stack:
		EmitClassLiteral(Expr->_Class, Expr);
		break;
	default:
		ULANG_UNREACHABLE();
	}
	return EEmitResult::HasNoReturn;
}

FCodeGenerator::EEmitResult FCodeGenerator::EmitNonClassLiteral(const uLang::CExpressionBase*, EResultDestination ResultDestination)
{
	switch (ResultDestination)
	{
	case EResultDestination::None:
		break;
	case EResultDestination::Stack:
		EmitNonClassLiteral();
		break;
	default:
		ULANG_UNREACHABLE();
	}
	return EEmitResult::HasNoReturn;
}

FCodeGenerator::EEmitResult FCodeGenerator::EmitBeginProfileBlock(const uLang::CExprProfileBlock* Expr, FProperty* ResultDestination)
{
	const uLang::CTypeBase* StringType = Program->_stringAlias->GetType();

	ULANG_ASSERT(Expr->_ProfileDataType);
	ULANG_ASSERT(Expr->_ProfileLocusType);

	// Emit code to calculate the user-tag. This may just be a string-ref, but we should emit it before the Start-Profile code
	FProperty* UserTagProperty = CreateLocalTemp(VarNameTEMP, Program->_stringAlias->GetType(), Expr);

	if (Expr->_UserTag.IsValid())
	{
		EmitExpression(Expr->_UserTag.Get(), UserTagProperty);
	}
	else
	{
		// No user tag, so just use empty string
		EmitString(uLang::CUTF8String(), UserTagProperty);
	}

	uint64_t BeginRow = 0;
	uint64_t BeginColumn = 0;
	uint64_t EndRow = 0;
	uint64_t EndColumn = 0;
	Verse::CUTF8String SnippetPath;

	if (const Verse::Vst::Node* VstProfileNode = Expr->GetMappedVstNode())
	{
		// Add 1 everywhere for human consumption
		const uLang::STextRange VstProfileWhence = VstProfileNode->Whence();
		const uLang::STextPosition& Begin = VstProfileWhence.GetBegin();
		BeginRow = Begin._Row+1;
		BeginColumn = Begin._Column+1;

		const uLang::STextPosition& End = VstProfileWhence.GetEnd();
		EndRow = End._Row+1;
		EndColumn = End._Column+1;

		SnippetPath = uLang::FilePathUtils::NormalizePath(VstProfileNode->GetSnippetPath());

		if (const Verse::Vst::Package* VstPackage = VstProfileNode->GetParentOfType<Verse::Vst::Package>())
		{
			uLang::CUTF8String RelativeSnippetPath = uLang::FilePathUtils::ConvertFullPathToRelative(SnippetPath, VstPackage->GetDirPath());
			if (RelativeSnippetPath.IsFilled())
			{
				SnippetPath = RelativeSnippetPath;
			}
		}
	}

	if (SnippetPath.IsEmpty())
	{
		SnippetPath = "/Unknown";
	}

	// Enforce the leading slash so this won't get culled later
	if (SnippetPath.IsFilled() && SnippetPath[0] != '/')
	{
		SnippetPath = uLang::CUTF8String("/") + SnippetPath;
	}

	// ---------------------------------
	//Emit Start-Profile
	UFunction* BeginProfileBlock = USolarisProfilingLibrary::StaticClass()->FindFunctionByName(GET_FUNCTION_NAME_CHECKED(USolarisProfilingLibrary, BeginProfileBlock));
	ULANG_ASSERT(BeginProfileBlock);

	const FSolarisScopeBindingDataSimple* LocusBindingData = ClassDatabase.FindBindingDataForTuple(TargetFunction.Function->GetOutermost(), Expr->_ProfileLocusType);
	check(LocusBindingData);

	FProperty* LocusProperty = CreateLocalTemp(VarNameTEMP, Expr->_ProfileLocusType, Expr);

	// Locus.BeginRow
	FField* ElemField = LocusBindingData->UEObject->ChildProperties;
	EmitSetLocalStructMember(ElemField, LocusProperty, BeginRow);
	
	// Locus.BeginColumn
	ElemField = ElemField->Next;
	EmitSetLocalStructMember(ElemField, LocusProperty, BeginColumn);
	
	// Locus.EndRow
	ElemField = ElemField->Next;
	EmitSetLocalStructMember(ElemField, LocusProperty, EndRow);
	
	// Locus.EndColumn
	ElemField = ElemField->Next;
	EmitSetLocalStructMember(ElemField, LocusProperty, EndColumn);

	// Locus.SnippetPath
	ElemField = ElemField->Next;
	check(ElemField);
	FProperty* StringProperty = CreateLocalTemp(VarNameTEMP, StringType, Expr);
	EmitString(SnippetPath, StringProperty);

	EmitLetLocalStructMember(ElemField, LocusProperty);
	EmitLocal(StringProperty);
	
	FProperty* ProfileDataProperty = CreateLocalTemp(VarNameTEMP, Expr->_ProfileDataType, Expr);
	EmitLetLocal(ProfileDataProperty);

	ScriptWriter << EX_CallMath;
	ScriptWriter << BeginProfileBlock;
	EmitLocal(LocusProperty);
	ScriptWriter << EX_EndFunctionParms;

	// Push the scope here so we can add in our special defer block before the regular code block happens
	ScopePush();
	bSkipNextCodeBlockScope = true;

	// Add this most recently encountered defer to the end of the defer list (defers are executed in last in first out order)
	ScopeCurrent->Defers.Add(uLang::TSPtr<FDeferEndProfileBlock>::New(UserTagProperty, ProfileDataProperty));

	// ---------------------------------
	// Emit the code block to be profiled
	FCodeGenerator::EEmitResult CodeBlockResult = EmitExpressionToLocal(&FCodeGenerator::EmitCodeBlock, Expr->Expr().Get(), ResultDestination);

	bSkipNextCodeBlockScope = false;

	ScopePop();

	return CodeBlockResult;
}

FCodeGenerator::EEmitResult FCodeGenerator::EmitEndProfileBlock(FProperty* UserTagProperty, FProperty* ProfileDataProperty)
{
	//Emit End-Profile
	UFunction* EndProfileBlock = USolarisProfilingLibrary::StaticClass()->FindFunctionByName(GET_FUNCTION_NAME_CHECKED(USolarisProfilingLibrary, EndProfileBlock));
	ULANG_ASSERT(EndProfileBlock);

	ScriptWriter << EX_CallMath;
	ScriptWriter << EndProfileBlock;
	EmitLocal(ProfileDataProperty);
	EmitLocal(UserTagProperty);
	ScriptWriter << EX_EndFunctionParms;

	return EEmitResult::HasNoReturn;
}

///////////////////////////////////////////////////////////////////////
/// Implementation of Software Transactional Memory

/// Creates a new transaction
void FCodeGenerator::EmitIrStmBegin()
{
	if(!bCodegenUsingAutoRTFM)
	{
		UFunction* StmBegin = UVerseStmLibrary::StaticClass()->FindFunctionByName(GET_FUNCTION_NAME_CHECKED(UVerseStmLibrary, StmBegin));
		ScriptWriter << EX_CallMath;
		ScriptWriter << StmBegin;
		ScriptWriter << EX_EndFunctionParms;
		++_StmDepth;
	}
}

// End the current transaction and rollback any changes
// By default updates StmDepth 
void FCodeGenerator::EmitIrStmRollback(bool bDecrementDepth)
{
	if(!bCodegenUsingAutoRTFM)
	{
		UFunction* StmRollback = UVerseStmLibrary::StaticClass()->FindFunctionByName(GET_FUNCTION_NAME_CHECKED(UVerseStmLibrary, StmRollback));
		ScriptWriter << EX_CallMath;
		ScriptWriter << StmRollback;
		ScriptWriter << EX_EndFunctionParms;
		if (bDecrementDepth) {
			--_StmDepth;
		}
	}
}

// End the current transaction, keeping the current state of memory
// By default does not updates StmDepth, assumes StmRollback does. 
void FCodeGenerator::EmitIrStmCommit(bool bDecrementDepth)
{
	if(!bCodegenUsingAutoRTFM)
	{
		UFunction* StmCommit = UVerseStmLibrary::StaticClass()->FindFunctionByName(GET_FUNCTION_NAME_CHECKED(UVerseStmLibrary, StmCommit));
		ScriptWriter << EX_CallMath;
		ScriptWriter << StmCommit;
		ScriptWriter << EX_EndFunctionParms;
		if (bDecrementDepth) {
			--_StmDepth;
		}
	}
}

// End all active transactions, keeping the current state of memory
void FCodeGenerator::EmitIrStmEnd()
{
	if(!bCodegenUsingAutoRTFM)
	{
		while (_StmDepth > 0)
		{
			EmitIrStmCommit(true);
		}
	}
}

// Stm needs to know about stack frames
void FCodeGenerator::EmitIrStmEnterFrame()
{
	if(!bCodegenUsingAutoRTFM)
	{
		UFunction* StmEnterFrame = UVerseStmLibrary::StaticClass()->FindFunctionByName(GET_FUNCTION_NAME_CHECKED(UVerseStmLibrary, StmEnterFrame));
		ScriptWriter << EX_CallMath;
		ScriptWriter << StmEnterFrame;
		ScriptWriter << EX_EndFunctionParms;
	}
}

void FCodeGenerator::EmitIrStmLeaveFrame()
{
	if(!bCodegenUsingAutoRTFM)
	{
		UFunction* StmLeaveFrame = UVerseStmLibrary::StaticClass()->FindFunctionByName(GET_FUNCTION_NAME_CHECKED(UVerseStmLibrary, StmLeaveFrame));
		ScriptWriter << EX_CallMath;
		ScriptWriter << StmLeaveFrame;
		ScriptWriter << EX_EndFunctionParms;
	}
}

void FCodeGenerator::EmitEnforceClientPredictsBudget()
{
	if (!bCodegenUsingAutoRTFM)
	{
		UFunction* EnforceClientPredictsBudget = UVerseStmLibrary::StaticClass()->FindFunctionByName(GET_FUNCTION_NAME_CHECKED(UVerseStmLibrary, EnforceClientPredictsBudget));
		ScriptWriter << EX_CallMath;
		ScriptWriter << EnforceClientPredictsBudget;
		ScriptWriter << EX_EndFunctionParms;
	}
}

FCodeGenerator::EEmitResult FCodeGenerator::EmitLoop(const uLang::CExprLoop* Expr, FProperty* ResultDestination)
{
	AssertResultDestinationIsNotStack(ResultDestination);

	ScriptWriter.BeginBreakContext();

	TGuardValue<bool> LoopBodyGuard(bInsideLoop, true);

	FScriptWriter::LabelId LoopHeadLabel = ScriptWriter.CreateLabel();

	if (EmitExpression_Internal(Expr->Expr(), (FProperty*)EResultDestination::None) == EEmitResult::HasError)
	{
		return EEmitResult::HasError;
	}

	// <predicts> removes dictates from Effects.
	if (!Effects[uLang::EEffect::dictates])
	{
		EmitEnforceClientPredictsBudget();
	}

	ScriptWriter << EX_Jump;
	ScriptWriter.EmitBackwardsJumpTarget(LoopHeadLabel);

	//~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~
	// End break context and emit break targets
	FScriptWriter::BreakContextLabelArrayType BreakContextLabels;
	ScriptWriter.EndBreakContext(BreakContextLabels);
	bool bHasEarlyExit = BreakContextLabels.Num() > 0;
	ScriptWriter.CommitJumps(BreakContextLabels);

	// Result type is based on whether loop can have an early exit without using `return`
	return bHasEarlyExit ? EEmitResult::HasNoReturn : EEmitResult::HasReturn;
}

FCodeGenerator::EEmitResult FCodeGenerator::EmitBreak(const uLang::CExprBreak* Expr, FProperty* /*ResultDestination*/)
{
	//~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~
	// Execute any encountered `defer` blocks
	// Iterate through each nesting scope within the current break context from most recent to least recent and call any most recently encountered `defer` in that scope
	int32 CurrentDepth = ScriptWriter.GetBreakContextDepth();

	for (FScope& Scope : ScopeStack)
	{
		if (Scope.BreakContextDepth != CurrentDepth)
		{
			// Only go as far as targeted nesting break context
			break;
		}

		EmitDeferExitCalls(Scope);
	}

	//~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~
	// Emit break jump
	ScriptWriter << EX_Jump;
	if (!ScriptWriter.EmitBreakContextJumpTarget())
	{
		AppendGlitch(Expr, uLang::EDiagnostic::ErrAssembler_Internal, "Failed to emit control flow jump target for `break`.");
		return EEmitResult::HasError;
	}

	return EEmitResult::HasNoReturn;
}

FCodeGenerator::EEmitResult FCodeGenerator::EmitSync(const uLang::CExprSync* Expr, FProperty* ResultDestination)
{
	int32 TopLevelExprNum = Expr->SubExprNum();
	AssertResultDestinationIsNotStack(ResultDestination);
	ULANG_ASSERTF(TopLevelExprNum > 0, "Nothing to sync.");

	// Remember code location where this concurrency primitive starts.
	FScriptWriter::LabelId BeginLabel = ScriptWriter.CreateLabel();

	// If a result is desired, create temporary variable for result array.
	bool bGenerateTuple = false;
	FField* ElemField = nullptr;
	if (ResultDestination)
	{
		const uLang::CTupleType* TupleType = &Expr->GetResultType(*Program)->GetNormalType().AsChecked<uLang::CTupleType>();
		const FSolarisScopeBindingDataSimple* BindingData = ClassDatabase.FindBindingDataForTuple(TargetFunction.Function->GetOutermost(), TupleType);
		ULANG_ASSERTF(BindingData, "Missing expected tuple data!");
		ULANG_ASSERTF(BindingData->UEObject, "Corresponding tuple UStruct should have been mapped during reflection!");

		// Populate a struct representing the tuple with element members - Elem0, Elem1, ... ElemN
		//
		// Note, the `ChildProperties` must be used, rather than `PropertyLink`.
		// The tuple cannot be linked yet as it may contain `import_as` or
		// `native` `struct`s.
		ElemField = BindingData->UEObject->ChildProperties;
		bGenerateTuple = true;
	}

	int32 ParentBlockIndex = TaskBlockStack.Num() - 1;

	// Track if the continuation after `sync` has executed - indicated by
	// `EndCountProperty`, representing the number of completed
	// subexpressions/subtasks, equaling the total number of
	// subexpressions/subtasks.
	FProperty* EndCountProperty = CreateAsyncEndCountProperty(Expr);
	EmitLetLocal(EndCountProperty);
	EmitInt64Constant(0);

	TArray<FScriptWriter::LabelId, TInlineAllocator<8>> DoneLabels;

	uint32 ReturnCount = 0;

	for (const uLang::CExpressionBase* SubExpr : Expr->GetSubExprs())
	{
		// Create a task block for each top-level async expression.
		TaskBlockPush();

		// Track if the continuation after `SubExpr` has executed.
		FProperty* SubExprNeverContinuedProperty = CreateLocalTemp(VarNameAsyncBeginCount, &Program->_logicType, Expr);
		EmitLetLocal(SubExprNeverContinuedProperty);
		ScriptWriter << EX_True;

		// Note location to insert this top-level concurrent expression.
		ScriptWriter.MarkInsertLocation(SubExpr);

		// If a result is desired, update the correct field.
		FProperty* SubExprResultDestination;
		if (bGenerateTuple)
		{
			ULANG_ASSERTF(ElemField, "Too many subexpressions in sync while creating tuple value!");
			EmitLetLocalStructMember(ElemField, ResultDestination);
			ElemField = ElemField->Next;
			SubExprResultDestination = (FProperty*)EResultDestination::Stack;
		}
		else
		{
			SubExprResultDestination = (FProperty*)EResultDestination::None;
		}

		// Emit the expression.
		EEmitResult Result = EmitExpression_Internal(SubExpr, SubExprResultDestination);

		if (Result == EEmitResult::HasError)
		{
			return EEmitResult::HasError;
		}

		ReturnCount += static_cast<uint32>(Result == EEmitResult::HasReturn);

		// If we get there (either immediately or resumed), this task completed,
		// so increment completion counter.
		EmitIncrementLocalInteger(EndCountProperty);

		// If `SubExpr` completed after resuming, the continuation has already
		// been executed.
		DoneLabels.Add(EmitJumpIfResumed(BeginLabel));

		// If `SubExpr` immediately completed, the continuation must still be
		// executed.
		ScriptWriter << EX_Jump;
		FScriptWriter::LabelId ImmediatelyCompletedLabel = ScriptWriter.EmitJumpTarget();

		// If `SubExpr` suspended, execute the continuation, but only once.
		FScriptWriter::LabelId SuspendedLabel = ScriptWriter.CreateLabel();

		// @code
		// if (not SubExprNeverContinued?)
		//     goto suspend
		// set SubExprNeverContinued = false
		// continuation()
		// @endcode
		ScriptWriter << EX_JumpIfNot;
		FScriptWriter::LabelId SubExprRepeatedlyContinuedLabel = ScriptWriter.EmitJumpTarget();
		
		// If the continuation of `SubExpr` has already executed, suspend.
		TaskBlockStack[ParentBlockIndex].SuspendPoints.Emplace(SubExprRepeatedlyContinuedLabel);
		EmitLocal(SubExprNeverContinuedProperty);

		// Otherwise, mark the continuation as having executed, then execute it.
		EmitLetLocal(SubExprNeverContinuedProperty);
		ScriptWriter << EX_False;

		for (const FSuspendPoint& SuspendPoint : CurrentTaskBlock->SuspendPoints)
		{
			ScriptWriter.CommitJump(
				SuspendPoint.SuspendJumpPatchLabel,
				SuspendedLabel);
		}

		ScriptWriter.CommitJump(ImmediatelyCompletedLabel);
	}

	ScriptWriter.CommitJumps(DoneLabels);

	// Afterwards, check for completion (i.e. all tasks completed).
	// @code
	// if (not (EndCount >= TopLevelExprNum):
	//     goto suspend
	// @endcode
	UFunction* GreaterOrEqualFunction = USolarisMathLibrary_Int::StaticClass()->FindFunctionByName(GET_FUNCTION_NAME_CHECKED(USolarisMathLibrary_Int, PredicateGreaterEqual));
	ULANG_ASSERT(GreaterOrEqualFunction);

	ScriptWriter << EX_JumpIfNot;
	FScriptWriter::LabelId SyncNotDoneLabel = ScriptWriter.EmitJumpTarget();
	TaskBlockStack[ParentBlockIndex].SuspendPoints.Emplace(SyncNotDoneLabel);
	ScriptWriter << EX_CallMath;
	ScriptWriter << GreaterOrEqualFunction;
	EmitLocal(EndCountProperty);
	EmitInt64Constant(TopLevelExprNum);
	ScriptWriter << EX_EndFunctionParms;

	// Discard the blocks after they have been processed.
	TaskBlockPop(TopLevelExprNum);

	// Has return if any path ends with a return statement.
	return (ReturnCount > 0 ? EEmitResult::HasReturn : EEmitResult::HasNoReturn);
}

FCodeGenerator::EEmitResult FCodeGenerator::EmitRush(const uLang::CExprRush* Expr, FProperty* ResultDestination)
{
	AssertResultDestinationIsNotStack(ResultDestination);
	ULANG_ASSERTF(Expr->SubExprNum() > 0, "Nothing to rush.");

	// A rush inside a loop does currently not work, as it may continue executing past the current loop iteration
	// which would then potentially overwrite an active context property with a new pointer value
	// Fix: JIRA SOL-1118
	if (bInsideLoop)
	{
		AppendGlitch(
			Expr,
			uLang::EDiagnostic::ErrAssembler_Internal,
			uLang::CUTF8String("A rush primitive inside a loop is currently unsupported."));
		return EEmitResult::HasError;
	}

	// Create local variable that stores the result temporarily.
	FProperty* TempResultProperty = ResultDestination ? CreateLocalTemp(VarNameRushResult, Expr->GetResultType(*Program), Expr) : nullptr;

	// Remember code location where this concurrency primitive starts.
	FScriptWriter::LabelId BeginLabel = ScriptWriter.CreateLabel();

	int32 ParentBlockIndex = TaskBlockStack.Num() - 1;

	// Track if the continuation after `rush` has executed.
	FProperty* RushNeverContinuedProperty = CreateLocalTemp(VarNameAsyncBeginCount, &Program->_logicType, Expr);
	EmitLetLocal(RushNeverContinuedProperty);
	ScriptWriter << EX_True;

	// Track if the result of the `rush` has been assigned.
	FProperty* RushResultNotAssigned = CreateLocalTemp(VarNameAsyncBeginCount, &Program->_logicType, Expr);
	EmitLetLocal(RushResultNotAssigned);
	ScriptWriter << EX_True;

	TArray<FScriptWriter::LabelId, TInlineAllocator<8>> DoneLabels;

	uint32 ReturnCount = 0;

	for (const uLang::CExpressionBase* SubExpr : Expr->GetSubExprs())
	{
		TaskBlockPush();

		// Track if the continuation after `SubExpr` has executed.
		FProperty* SubExprNeverContinuedProperty = CreateLocalTemp(VarNameAsyncBeginCount, &Program->_logicType, Expr);
		EmitLetLocal(SubExprNeverContinuedProperty);
		ScriptWriter << EX_True;

		// Emit the expression.
		EEmitResult Result = EmitExpression_Internal(SubExpr, TempResultProperty);
		if (Result == EEmitResult::HasError)
		{
			return EEmitResult::HasError;
		}
		ReturnCount += static_cast<uint32>(Result == EEmitResult::HasReturn);

		// Assign the output if this is the first completion.
		// @code
		// if (not RushResultNotAssigned?)
		//     goto suspend
		// set RushResultNotAssigned = false
		// set Result = TempResult
		// @endcode
		ScriptWriter << EX_JumpIfNot;
		FScriptWriter::LabelId RushResultAssignedLabel = ScriptWriter.EmitJumpTarget();
		EmitLocal(RushResultNotAssigned);

		EmitLetLocal(RushResultNotAssigned);
		ScriptWriter << EX_False;

		if (ResultDestination)
		{
			// Move temp result to actual result.
			EmitLetLocal(ResultDestination);
			EmitLocal(TempResultProperty);
		}

		ScriptWriter.CommitJump(RushResultAssignedLabel);

		// If `SubExpr` completed after resuming, the continuation has already
		// been executed.
		DoneLabels.Add(EmitJumpIfResumed(BeginLabel));

		// If `SubExpr` immediately completed, the continuation must still be
		// executed.
		ScriptWriter << EX_Jump;
		FScriptWriter::LabelId ImmediatelyCompletedLabel = ScriptWriter.EmitJumpTarget();

		// If `SubExpr` suspended, continue to any following expression, but
		// only once.
		FScriptWriter::LabelId SuspendedLabel = ScriptWriter.CreateLabel();

		// @code
		// if (not SubExprNeverContinued?)
		//     goto suspend
		// set SubExprNeverContinued = false
		// continuation()
		// @endcode
		ScriptWriter << EX_JumpIfNot;
		FScriptWriter::LabelId SubExprRepeatedlyContinuedLabel = ScriptWriter.EmitJumpTarget();

		// If the continuation of `SubExpr` has already executed, suspend.
		TaskBlockStack[ParentBlockIndex].SuspendPoints.Emplace(SubExprRepeatedlyContinuedLabel);
		EmitLocal(SubExprNeverContinuedProperty);

		// Otherwise, mark the continuation as having executed, then execute it.
		EmitLetLocal(SubExprNeverContinuedProperty);
		ScriptWriter << EX_False;

		for (const FSuspendPoint& SuspendPoint : CurrentTaskBlock->SuspendPoints)
		{
			ScriptWriter.CommitJump(
				SuspendPoint.SuspendJumpPatchLabel,
				SuspendedLabel);
		}

		ScriptWriter.CommitJump(ImmediatelyCompletedLabel);
	}

	// Control will always reach here initially - either due to suspension or
	// immediate completion.  If the output has been assigned, complete the
	// `rush`.
	ScriptWriter << EX_JumpIfNot;
	DoneLabels.Add(ScriptWriter.EmitJumpTarget());
	EmitLocal(RushResultNotAssigned);

	// Otherwise, suspend the `rush`.
	ScriptWriter << EX_Jump;
	FScriptWriter::LabelId LastExprSuspendedLabel = ScriptWriter.EmitJumpTarget();
	TaskBlockStack[ParentBlockIndex].SuspendPoints.Emplace(LastExprSuspendedLabel);

	// Control reaches here either from above or whenever an expression resumes
	// and then completes.
	ScriptWriter.CommitJumps(DoneLabels);

	// Execute the continuation after the `rush` completes, but only once.
	// @code
	// if (not RushNeverContinued?)
	//     goto suspend
	// set RushNeverContinued = false
	// continuation()
	// @endcode
	ScriptWriter << EX_JumpIfNot;
	FScriptWriter::LabelId RushRepeatedlyContinuedLabel = ScriptWriter.EmitJumpTarget();
	TaskBlockStack[ParentBlockIndex].SuspendPoints.Emplace(RushRepeatedlyContinuedLabel);
	EmitLocal(RushNeverContinuedProperty);

	EmitLetLocal(RushNeverContinuedProperty);
	ScriptWriter << EX_False;

	// Discard the blocks after they have been processed.
	TaskBlockPop(Expr->SubExprNum());

	return (ReturnCount == Expr->SubExprNum() ? EEmitResult::HasReturn : EEmitResult::HasNoReturn);
}

FCodeGenerator::EEmitResult FCodeGenerator::EmitRace(const uLang::CExprRace* Expr, FProperty* ResultDestination)
{
	// `EmitCancelArmTasks` generates code that cancels all arm tasks.
	// A completed arm nulls its task local; canceling a null Task is a no-op, as is canceling an already
	// canceled one, such as a nested `race`'s losing arm.
	UFunction* TaskCancelFunction = USolarisCoroutineLibrary::StaticClass()->FindFunctionByName(GET_FUNCTION_NAME_CHECKED(USolarisCoroutineLibrary, TaskCancel));
	ULANG_ASSERT(TaskCancelFunction);

	auto EmitCancelTask = [this, TaskCancelFunction](FObjectProperty* TaskProperty)
	{
		// @code@ TaskCancel(Task)  # no-op when Task is null
		ScriptWriter << EX_CallMath;
		ScriptWriter << TaskCancelFunction;
		EmitLocal(TaskProperty);
		ScriptWriter << EX_EndFunctionParms;
	};

	auto EmitCancelArmTasks = [&EmitCancelTask](FTaskBlock* Blocks, int32 NumBlocks)
	{
		for (const FTaskBlock& Block : MakeArrayView(Blocks, NumBlocks))
		{
			if (Block.CoroutineTaskProperty)
			{
				EmitCancelTask(Block.CoroutineTaskProperty);
			}

			// Newest first, like `task::CancelSubtasks`.
			for (int32 Index = Block.NestedCoroutineTaskProperties.Num() - 1; Index >= 0; --Index)
			{
				EmitCancelTask(Block.NestedCoroutineTaskProperties[Index]);
			}
		}
	};
	
	int32 NumRaceBlocks = Expr->SubExprNum();
	AssertResultDestinationIsNotStack(ResultDestination);
	ULANG_ASSERTF(NumRaceBlocks > 0, "Nothing to race.");

	// Remember code location where this concurrency primitive starts.
	FScriptWriter::LabelId BeginLabel = ScriptWriter.CreateLabel();

	int32 ParentBlockIndex = TaskBlockStack.Num() - 1;

	// Track whether the `race` is still unresolved - i.e. no arm has completed yet.
	FProperty* RaceUnresolvedProperty = CreateLocalTemp(VarNameAsyncBeginCount, &Program->_logicType, Expr);
	EmitLetLocal(RaceUnresolvedProperty);
	ScriptWriter << EX_True;

	TArray<FScriptWriter::LabelId, TInlineAllocator<8>> DoneLabels;
	TArray<FScriptWriter::LabelId, TInlineAllocator<8>> ArmSuspendedLabels;
	TArray<FScriptWriter::LabelId, TInlineAllocator<8>> CancelLeftoverArmsLabels;

	uint32 ReturnCount = 0;

	for (int32 SubExprIndex = 0; SubExprIndex < NumRaceBlocks; ++SubExprIndex)
	{
		uLang::CExpressionBase* SubExpr = Expr->GetSubExprs()[SubExprIndex];
		TaskBlockPush();

		// Once the `race` has resolved, no further arms may start.  
		// That only matters here when a preceding arm resolves the `race` re-entrantly while the 
		// spawn pass is still running; skip past the remaining arms to the leftover-arm cleanup.
		// @code@ if (not RaceUnresolved?): goto CancelLeftoverArms
		if (SubExprIndex > 0)
		{
			ScriptWriter << EX_JumpIfNot;
			CancelLeftoverArmsLabels.Add(ScriptWriter.EmitJumpTarget());
			EmitLocal(RaceUnresolvedProperty);
		}

		// Track if the continuation after `SubExpr` has executed.
		// @code@ set SubExprNeverContinued = true
		FProperty* SubExprNeverContinuedProperty = CreateLocalTemp(VarNameAsyncBeginCount, &Program->_logicType, Expr);
		EmitLetLocal(SubExprNeverContinuedProperty);
		ScriptWriter << EX_True;

		// Emit the expression
		// @code@ set Result = SubExpr()
		EEmitResult Result = EmitExpression_Internal(SubExpr, ResultDestination);
		if (Result == EEmitResult::HasError)
		{
			return EEmitResult::HasError;
		}
		ReturnCount += static_cast<uint32>(Result == EEmitResult::HasReturn);

		// `SubExpr` completed immediately or completed after resuming.  Either way, the `race` completes.
		// @code@ goto Done
		ScriptWriter << EX_Jump;
		DoneLabels.Add(ScriptWriter.EmitJumpTarget());

		// If `SubExpr` suspended, continue to any following expression, but only once.
		FScriptWriter::LabelId SuspendedLabel = ScriptWriter.CreateLabel();

		// @code
		// if (not SubExprNeverContinued?)
		//     goto ArmSuspended
		// set SubExprNeverContinued = false
		// continuation()
		// @endcode
		ScriptWriter << EX_JumpIfNot;
		ArmSuspendedLabels.Add(ScriptWriter.EmitJumpTarget());
		EmitLocal(SubExprNeverContinuedProperty);

		EmitLetLocal(SubExprNeverContinuedProperty);
		ScriptWriter << EX_False;

		for (const FSuspendPoint& SuspendPoint : CurrentTaskBlock->SuspendPoints)
		{
			ScriptWriter.CommitJump(
				SuspendPoint.SuspendJumpPatchLabel,
				SuspendedLabel);
		}
	}

	// `ArmSuspended`: control reaches here whenever an arm of the `race` suspends - by falling
	// through from above when the last arm suspends for the first time, and via the
	// `goto ArmSuspended` in every arm's re-suspension gate.
	//
	// A `race` resolves when any of its arms completes: the `Done` path (down below, past here)
	// runs once: clearing `RaceUnresolved`, canceling the losing arms, and proceeds to the code after
	// the `race`.
	//
	// If the `race` has already resolved here, the suspending arm is a leftover that the `Done`
	// cancel pass could not see: it was already running when another arm's Signal resolved the
	// race re-entrantly (during the spawn pass or during a later resume), and it has only now
	// reached its next suspension point.  Left alone, its freshly-registered awaiter outlives
	// the `race` and later resumes a continuation whose frame locals have been reused
	// (FORT-1126351).
	//
	// Here we cancel the leftover arms before suspending.
	// @code
	// ArmSuspended:
	// if (not RaceUnresolved?):
	//     goto CancelLeftoverArms
	// goto suspend
	// CancelLeftoverArms:  # also the target of every arm's skip check and of `Done` re-entry
	// TaskCancel(...)      # each arm task; no-op on null
	// goto suspend
	// @endcode
	FTaskBlock* Blocks = &TaskBlockStack[ParentBlockIndex + 1];

	FScriptWriter::LabelId ArmSuspendedLabel = ScriptWriter.CreateLabel();
	ScriptWriter << EX_JumpIfNot;
	CancelLeftoverArmsLabels.Add(ScriptWriter.EmitJumpTarget());
	EmitLocal(RaceUnresolvedProperty);

	// Suspend the `race`.
	ScriptWriter << EX_Jump;
	FScriptWriter::LabelId LastExprSuspendedLabel = ScriptWriter.EmitJumpTarget();
	TaskBlockStack[ParentBlockIndex].SuspendPoints.Emplace(LastExprSuspendedLabel);

	FScriptWriter::LabelId CancelLeftoverArmsLabel = ScriptWriter.CreateLabel();
	EmitCancelArmTasks(Blocks, NumRaceBlocks);

	ScriptWriter << EX_Jump;
	FScriptWriter::LabelId LeftoverArmsCanceledLabel = ScriptWriter.EmitJumpTarget();
	TaskBlockStack[ParentBlockIndex].SuspendPoints.Emplace(LeftoverArmsCanceledLabel);

	ScriptWriter.CommitJumps(DoneLabels);

	// Control _only_ reaches here when an arm completes - via the `goto Done` at the end of
	// every arm.
	//
	// Resolve the `race`: execute the code following it, but only once.  An arm can still get
	// here after the `race` has already resolved - an already-running arm whose Signal resolved
	// the race re-entrantly may run off the end of its body instead of reaching a suspension
	// point.  Such an arm cancels any leftover pending arms and suspends from there.
	// @code
	// Done:
	// if (not RaceUnresolved?)
	//     goto CancelLeftoverArms
	// set RaceUnresolved = false
	// continuation()
	// @endcode
	ScriptWriter << EX_JumpIfNot;
	CancelLeftoverArmsLabels.Add(ScriptWriter.EmitJumpTarget());
	EmitLocal(RaceUnresolvedProperty);

	EmitLetLocal(RaceUnresolvedProperty);
	ScriptWriter << EX_False;

	// Cancel the loser arms.
	EmitCancelArmTasks(Blocks, NumRaceBlocks);

	// Link every `goto ArmSuspended` and `goto CancelLeftoverArms` to their blocks.
	for (FScriptWriter::LabelId Label : ArmSuspendedLabels)
	{
		ScriptWriter.CommitJump(Label, ArmSuspendedLabel);
	}
	for (FScriptWriter::LabelId Label : CancelLeftoverArmsLabels)
	{
		ScriptWriter.CommitJump(Label, CancelLeftoverArmsLabel);
	}

	// Discard the blocks after they have been processed.
	TaskBlockPop(NumRaceBlocks);

	//~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~
	// Has return only if all paths end with a return statement.
	return (ReturnCount == NumRaceBlocks ? EEmitResult::HasReturn : EEmitResult::HasNoReturn);
}

FCodeGenerator::EEmitResult FCodeGenerator::EmitBranch(const uLang::CExprBranch* Expr, FProperty* ResultDestination)
{
	AssertResultDestinationIsNotStack(ResultDestination);

	if (ResultDestination)
	{
		EmitLetLocal(ResultDestination);
		UFunction* ConvertFunction = UVerseDynamicallyTypedValueLibrary::StaticClass()->FindFunctionByName(GET_FUNCTION_NAME_CHECKED(UVerseDynamicallyTypedValueLibrary, ConvertToDynamicallyTypedValue));
		ULANG_ASSERT(ConvertFunction);
		ScriptWriter << EX_CallMath;
		ScriptWriter << ConvertFunction;
		EmitRuntimeType(&Program->_trueType, Expr);
		ScriptWriter << EX_False;
		ScriptWriter << EX_EndFunctionParms;
	}

	// A branch inside a loop does currently not work, as it may continue executing past the current loop iteration
	// which would then potentially overwrite an active context property with a new pointer value
	// Fix: JIRA SOL-1118
	if (bInsideLoop)
	{
		AppendGlitch(
			Expr,
			uLang::EDiagnostic::ErrAssembler_Internal,
			uLang::CUTF8String("A branch primitive inside a loop is currently unsupported."));
		return EEmitResult::HasError;
	}

	// Remember code location where this concurrency block starts.
	FScriptWriter::LabelId BeginLabel = ScriptWriter.CreateLabel();

	int32 ParentBlockIndex = TaskBlockStack.Num() - 1;

	// Create a task block for the branched expression. 
	TaskBlockPush();

	// Track if the continuation after `branch` has executed.
	FProperty* NeverContinuedProperty = CreateLocalTemp(VarNameAsyncBeginCount, &Program->_logicType, Expr);
	EmitLetLocal(NeverContinuedProperty);
	ScriptWriter << EX_True;

	//~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~
	// Emit the expression.
	EEmitResult Result = EmitExpression_Internal(Expr->Expr(), nullptr);
	if (Result == EEmitResult::HasError)
	{
		return EEmitResult::HasError;
	}

	FScriptWriter::LabelId ResumedLabel = EmitJumpIfResumed(BeginLabel);

	// `Expr` completed after resuming.  The continuation following `branch` has
	// already been executed.  Let the parent block handle suspension.
	TaskBlockStack[ParentBlockIndex].SuspendPoints.Emplace(ResumedLabel);

	// `Expr` immediately completed.  Execute the continuation following the
	// `branch`.  Because `Expr` completed without suspending (and will not
	// potentially repeatedly resume), there is no need to track if the
	// continuation has already executed.
	ScriptWriter << EX_Jump;
	FScriptWriter::LabelId DoneLabel = ScriptWriter.EmitJumpTarget();

	// `Expr` suspended.  Execute the continuation following the `branch`, but
	// only once.  Note, `Expr` may suspend repeatedly either if it contains
	// multiple suspension points or a suspension point exists in a loop.
	FScriptWriter::LabelId SuspendedLabel = ScriptWriter.CreateLabel();

	// @code
	// if (not NeverContinued?):
	//     goto suspend
	// set NeverContinued = false
	// continuation()
	// @endcode
	ScriptWriter << EX_JumpIfNot;
	FScriptWriter::LabelId RepeatedlyContinuedLabel = ScriptWriter.EmitJumpTarget();
	TaskBlockStack[ParentBlockIndex].SuspendPoints.Emplace(RepeatedlyContinuedLabel);
	EmitLocal(NeverContinuedProperty);

	EmitLetLocal(NeverContinuedProperty);
	ScriptWriter << EX_False;

	for (const FSuspendPoint& SuspendPoint : CurrentTaskBlock->SuspendPoints)
	{
		// Note, all suspension points must jump to `SuspendedLabel` (even the
		// first) to ensure `NeverContinuedProperty` is set appropriately.  The
		// first suspension point may be evaluated repeatedly (e.g, if it exists
		// in a loop), so the first suspension point cannot elide checking
		// `NeverContinuedProperty`.
		ScriptWriter.CommitJump(
			SuspendPoint.SuspendJumpPatchLabel,
			SuspendedLabel);
	}

	ScriptWriter.CommitJump(DoneLabel);

	// Discard the block after it has been processed.
	TaskBlockPop();

	// Has return only if all paths end with a return statement.
	return Result;
}

FCodeGenerator::EEmitResult FCodeGenerator::EmitSpawn(const uLang::CExprSpawn* Expr, FProperty* ResultDestination)
{
	AssertResultDestinationIsNotStack(ResultDestination);
	// Treat all coroutine invocations inside this `spawn` specially.
	TGuardValue InsideSpawnGuard(bInsideSpawn, true);
	return EmitExpression_Internal(Expr->Expr().Get(), ResultDestination);
}

void FCodeGenerator::EmitBindingData(const FSolarisScopeBindingData* BindingData, const uLang::CAstNode* Locus)
{
	ULANG_ASSERT(BindingData);
	if (BindingData->DelayedImportAsIndex != INDEX_NONE)
	{
		ScriptWriter.EmitUStructImportPatchPoint(TargetFunction.Function, BindingData->DelayedImportAsIndex, BindingData->UEObject);
	}
	else
	{
		ScriptWriter << BindingData->UEObject;
	}
}

void FCodeGenerator::EmitClassValue(const uLang::CClass& Class, const uLang::CAstNode* Locus)
{
	const FSolarisScopeBindingData* BindingData = ClassDatabase.FindBindingDataForScope(Class._Generalized);
	ULANG_ASSERT(BindingData);
	if (BindingData->DelayedImportAsIndex == INDEX_NONE)
	{
		EmitBindingData(BindingData, Locus);
		return;
	}

	// Pending import_as (e.g. a Prefab). Link-time code (class defaults) stores the value before the import
	// resolves, so emit the import's placeholder and record the classes whose objects ImportAs must scan.
	Verse::FUObjectGenerator& Generator = ClassDatabase.GetUObjectGenerator();
	if (LinkTimeEvaluationBindingData != nullptr && LinkTimeEvaluationBindingData->UEObject != nullptr)
	{
		Generator.AddDelayedImportFixupRoot(BindingData->DelayedImportAsIndex, LinkTimeEvaluationBindingData->UEObject);
	}
	if (TargetFunction.IndirectDependencies)
	{
		for (UObject* Object : *TargetFunction.IndirectDependencies)
		{
			Generator.AddDelayedImportFixupRoot(BindingData->DelayedImportAsIndex, Object);
		}
	}
	UClass* Placeholder = Generator.GetDelayedImportPlaceholder(BindingData->DelayedImportAsIndex);
	ULANG_ASSERT(Placeholder);
	ScriptWriter.EmitUStructImportPatchPoint(TargetFunction.Function, BindingData->DelayedImportAsIndex, Placeholder);
}

void FCodeGenerator::EmitInt64Constant(int64 Value)
{
	ScriptWriter << EX_Int64Const;
	ScriptWriter << Value;
}

void FCodeGenerator::EmitInt32Constant(int32 Value)
{
	if (Value == 0)
	{
		ScriptWriter << EX_IntZero;
	}
	else if (Value == 1)
	{
		ScriptWriter << EX_IntOne;
	}
	else if (Value >= MIN_uint8 && Value <= MAX_uint8)
	{
		uint8 ByteVal = uint8(Value);
		ScriptWriter << EX_IntConstByte;
		ScriptWriter << ByteVal;
	}
	else
	{
		ScriptWriter << EX_IntConst;
		ScriptWriter << Value;
	}
}

void FCodeGenerator::EmitIncrementLocalInteger(FProperty* CounterProperty)
{
	UFunction* AddFunction = USolarisMathLibrary_Int::StaticClass()->FindFunctionByName(GET_FUNCTION_NAME_CHECKED(USolarisMathLibrary_Int, Add));
	ULANG_ASSERT(AddFunction);
	EmitLetLocal(CounterProperty);
	ScriptWriter << EX_CallMath;
	ScriptWriter << AddFunction;
	EmitLocal(CounterProperty);
	EmitInt64Constant(1);
	ScriptWriter << EX_EndFunctionParms;
}

FName FCodeGenerator::GenerateNumberedVarName(const FName& NameRoot)
{
	return FName(NameRoot, ++CurrentTempVarId);
}

FProperty* FCodeGenerator::CreateLocal(const uLang::CDataDefinition* DataDefinition, const uLang::CExpressionBase* LocusExpr)
{
	FProperty* Property = CreateLocal(DataDefinition->GetName(), DataDefinition->GetType(), LocusExpr);
	LocalProperties.Add(DataDefinition, {Property});
	return Property;
}

FProperty* FCodeGenerator::CreateLocal(uLang::CSymbol Name, const uLang::CTypeBase* Type, const uLang::CExpressionBase* LocusExpr)
{
	FName PropertyName(Verse::Names::VersePropToUEFName(BuildContext._Diagnostics, LocusExpr, Name.AsStringView()));
	PropertyName.SetNumber(GetCurrentScopeId()); // Give name unique id based on the code block it's declared in
	return CreateLocal(PropertyName, Type, LocusExpr);
}

FProperty* FCodeGenerator::CreateLocal(FName PropertyName, const uLang::CTypeBase* Type, const uLang::CExpressionBase* LocusExpr)
{
	ULANG_ASSERT(TargetFunction.Function);
	while (!TargetFunction.IsUniqueChildLocalPropertyName(PropertyName))
	{
		PropertyName.SetNumber(PropertyName.GetNumber() + 1);
	}

	// Generate and append the property - note, `PropertyName` will not be mangled
	FProperty* Property = ClassDatabase.GeneratePropertyFromType(
		PropertyName,
		&uLang::SemanticTypeUtils::Canonicalize(*Type),
		CPF_None,
		TargetContext.Struct,
		LocusExpr);
	AppendLocalProperty(Property);
	return Property;
}

FProperty* FCodeGenerator::CreateLocalTemp(const FName& NameRoot, const uLang::CTypeBase* Type, const uLang::CExpressionBase* LocusExpr)
{
	return CreateLocal(GenerateNumberedVarName(NameRoot), Type, LocusExpr);
}

void FCodeGenerator::AppendLocalProperty(FProperty* Property)
{
	AppendProperty(TargetContext, Property);
}

void FCodeGenerator::AppendProperty(FStructHelper& Struct, FProperty* Property)
{
	Struct.ListBuilder.AppendNoTerminate(*Property);

	// Because the cached target context/function could be the same, we need to check if that is the case
	// and if so, update both targets's cached end pointers.
	if (Struct.Struct == TargetContext.Struct && TargetContext.Struct == TargetFunction.Function)
	{
		// Assuming we have a valid `EndPtr` to begin with, we've added a single item to
		// the struct above and so we should only ever have a single item to move to.
		if (!TargetFunction.ListBuilder.MoveToNext())
		{
			TargetFunction.ListBuilder.MoveToEnd();
		}

		TargetFunction.AddCachedChildLocalPropertyName(Property->GetFName());
	}
}

void FCodeGenerator::AppendProperty(FFunctionHelper& Function, FProperty* Property)
{
	Function.ListBuilder.AppendNoTerminate(*Property);

	// Because the cached target context/function could be the same, we need to check if that is the case
	// and if so, update both targets's cached end pointers.
	if (Function.Function == TargetFunction.Function && TargetFunction.Function == TargetContext.Struct)
	{
		// Assuming we have a valid `EndPtr` to begin with, we've added a single item to
		// the function above and so we should only ever have a single item to move to.
		if (!TargetContext.ListBuilder.MoveToNext())
		{
			TargetContext.ListBuilder.MoveToEnd();
		}

		TargetFunction.AddCachedChildLocalPropertyName(Property->GetFName());
	}
}

void FCodeGenerator::EmitLocal(FProperty* Property)
{
	if (IsTargetCoroutine())
	{
		// Coroutine: It's an instance variable on P_THIS
		ScriptWriter << EX_InstanceVariable;
		ScriptWriter << Property;
	}
	else
	{
		// Function: It's a true local variable
		ScriptWriter << (Property->HasAnyPropertyFlags(CPF_OutParm) ? EX_LocalOutVariable : EX_LocalVariable);
		ScriptWriter << Property;
	}
}

void FCodeGenerator::EmitLocal(const TArray<FProperty*>& Properties)
{
	ULANG_ASSERT(!Properties.IsEmpty());
	auto I = Properties.end();
	--I;
	for (auto First = Properties.begin(); I != First; --I)
	{
		ScriptWriter << EX_StructMemberContext;
		ScriptWriter << *I;
	}
	EmitLocal(*I);
}

void FCodeGenerator::EmitInstanceVar(FProperty* InstanceProperty, FProperty* ContextProperty, bool bIsLValue)
{
	const bool bValidate = EmitValidateBegin(InstanceProperty, bIsLValue);
	{
		FContextEmitter Context(*this);
		if (ContextProperty)
		{
			Context.StartContext([this, ContextProperty]() {
				EmitLocal(ContextProperty);
				});
		}

		ScriptWriter << EX_InstanceVariable;
		ScriptWriter << InstanceProperty;
	}
	EmitValidateEnd(bValidate);
}

bool FCodeGenerator::EmitValidateBegin(FProperty* InstanceProperty, bool bIsLValue)
{
	if (bIsLValue || !USolarisUtilLibrary::IsCheckedByValidate(InstanceProperty))
	{
		return false;
	}

	UFunction* ValidateFunction = USolarisUtilLibrary::StaticClass()->FindFunctionByName(GET_FUNCTION_NAME_CHECKED(USolarisUtilLibrary, Validate));
	ULANG_ASSERT(ValidateFunction);
	ScriptWriter << EX_CallMath;
	ScriptWriter << ValidateFunction;
	ScriptWriter << EX_PropertyConst;
	ScriptWriter << InstanceProperty;
	return true;
}

void FCodeGenerator::EmitValidateEnd(bool bValidate)
{
	if (bValidate)
	{
		ScriptWriter << EX_EndFunctionParms;
	}
}

void FCodeGenerator::EmitLocalStructMember(FField* DataMemberField, FProperty* LocalStructProperty)
{
	ScriptWriter << EX_StructMemberContext;
	ScriptWriter << DataMemberField;
	EmitLocal(LocalStructProperty);
}

void FCodeGenerator::EmitLet(FField* Field)
{
	if (Field->IsA<FObjectProperty>())
	{
		ScriptWriter << EX_LetObj;
	}
	else if (Field->IsA<FBoolProperty>())
	{
		ScriptWriter << EX_LetBool;
	}
	else
	{
		ScriptWriter << EX_Let;
		ScriptWriter << Field;
	}
}

void FCodeGenerator::EmitLetLocal(FProperty* LocalProperty)
{
	EmitLet(LocalProperty);
	EmitLocal(LocalProperty);
}

void FCodeGenerator::EmitLetLocal(const TArray<FProperty*>& Properties)
{
	ULANG_ASSERT(!Properties.IsEmpty());
	EmitLet(Properties.Last());
	EmitLocal(Properties);
}

void FCodeGenerator::EmitLetInstanceVar(FProperty* InstanceProperty, FProperty* ContextProperty)
{
	EmitLet(InstanceProperty);
	EmitInstanceVar(InstanceProperty, ContextProperty, true);
}

void FCodeGenerator::EmitLetLocalStructMember(FField* DataMemberField, FProperty* LocalStructProperty)
{
	EmitLet(DataMemberField);
	EmitLocalStructMember(DataMemberField, LocalStructProperty);
}

void FCodeGenerator::EmitSetLocalStructMember(FField* DataMemberField, FProperty* LocalStructProperty, int64 Value)
{
	check(DataMemberField);
	check(LocalStructProperty);
	EmitLetLocalStructMember(DataMemberField, LocalStructProperty);
	EmitInt64Constant(Value);
}

void FCodeGenerator::EmitConvertI32I64Begin()
{
	UFunction* ConvertI32I64Function = USolarisMathLibrary_Int::StaticClass()->FindFunctionByName(GET_FUNCTION_NAME_CHECKED(USolarisMathLibrary_Int, UncheckedConvertI32I64));
	ULANG_ASSERT(ConvertI32I64Function);
	ScriptWriter << EX_CallMath;
	ScriptWriter << ConvertI32I64Function;
}

void FCodeGenerator::EmitConvertI32I64End()
{
	ScriptWriter << EX_EndFunctionParms;
}

void FCodeGenerator::EmitConvertLocalI32I64(FProperty* LocalI64Property)
{
	ULANG_ASSERTF(LocalI64Property->IsA<FInt64Property>(), "EmitConvertLocalI32I64 requires an FInt64Property input");

	EmitConvertI32I64Begin();
	EmitLocal(LocalI64Property);
	EmitConvertI32I64End();
}

void FCodeGenerator::EmitRuntimeType(const uLang::CTypeBase* Type, const uLang::CAstNode* Locus)
{
	if (const uLang::CFlowType* FlowType = Type->AsFlowType())
	{
		EmitRuntimeType(FlowType->GetChild(), Locus);
		return;
	}

	const auto EmitMakeRuntimeTypePrefix = [this](FName MakeRuntimeTypeFunctionName)
	{
		UFunction* MakeRuntimeTypeFunction = UVerseDynamicallyTypedValueLibrary::StaticClass()->FindFunctionByName(MakeRuntimeTypeFunctionName);
		ULANG_ASSERT(MakeRuntimeTypeFunction);
		ScriptWriter << EX_CallMath;
		ScriptWriter << MakeRuntimeTypeFunction;
	};

	const uLang::CNormalType& NormalType = Type->GetNormalType();
	switch (NormalType.GetKind())
	{
	case uLang::ETypeKind::Any:
	case uLang::ETypeKind::Comparable:
	case uLang::ETypeKind::Persistable:
		EmitMakeRuntimeTypePrefix(GET_FUNCTION_NAME_CHECKED(UVerseDynamicallyTypedValueLibrary, MakeRuntimeTypeDynamic));
		break;
	case uLang::ETypeKind::Variable:
	{
		const uLang::CTypeVariable& TypeVariable = NormalType.AsChecked<uLang::CTypeVariable>();
		const uLang::CTypeType* TypeType = TypeVariable.GetPositiveType()->GetNormalType().AsNullable<uLang::CTypeType>();
		if (!TypeType)
		{
			TypeType = Program->_typeType;
		}
		return EmitRuntimeType(TypeType->PositiveType(), Locus);
	}
	case uLang::ETypeKind::Float:
		EmitMakeRuntimeTypePrefix(GET_FUNCTION_NAME_CHECKED(UVerseDynamicallyTypedValueLibrary, MakeRuntimeTypeFloat));
		break;
	case uLang::ETypeKind::Function:
		EmitMakeRuntimeTypePrefix(GET_FUNCTION_NAME_CHECKED(UVerseDynamicallyTypedValueLibrary, MakeRuntimeTypeFunction));
		break;
	case uLang::ETypeKind::False:
	case uLang::ETypeKind::True:
	case uLang::ETypeKind::Void:
	case uLang::ETypeKind::Logic:
		EmitMakeRuntimeTypePrefix(GET_FUNCTION_NAME_CHECKED(UVerseDynamicallyTypedValueLibrary, MakeRuntimeTypeLogic));
		break;
	case uLang::ETypeKind::Type:
		EmitMakeRuntimeTypePrefix(GET_FUNCTION_NAME_CHECKED(UVerseDynamicallyTypedValueLibrary, MakeRuntimeTypeClass));
		break;
	case uLang::ETypeKind::Enumeration:
	{
		const uLang::CEnumeration& Enumeration = NormalType.AsChecked<uLang::CEnumeration>();
		const FSolarisEnumerationBindingData* BindingData = ClassDatabase.FindBindingDataForEnum(&Enumeration);
		ULANG_ASSERT(BindingData);
		EmitMakeRuntimeTypePrefix(GET_FUNCTION_NAME_CHECKED(UVerseDynamicallyTypedValueLibrary, MakeRuntimeTypeEnum));
		ScriptWriter << EX_ObjectConst;
		ScriptWriter << BindingData->UEObject;
		break;
	}
	case uLang::ETypeKind::Char8:
		EmitMakeRuntimeTypePrefix(GET_FUNCTION_NAME_CHECKED(UVerseDynamicallyTypedValueLibrary, MakeRuntimeTypeChar8));
		break;
	case uLang::ETypeKind::Char32:
		EmitMakeRuntimeTypePrefix(GET_FUNCTION_NAME_CHECKED(UVerseDynamicallyTypedValueLibrary, MakeRuntimeTypeChar32));
		break;
	case uLang::ETypeKind::Int:
		EmitMakeRuntimeTypePrefix(GET_FUNCTION_NAME_CHECKED(UVerseDynamicallyTypedValueLibrary, MakeRuntimeTypeInt64));
		break;
	case uLang::ETypeKind::Rational:
		EmitMakeRuntimeTypePrefix(GET_FUNCTION_NAME_CHECKED(UVerseDynamicallyTypedValueLibrary, MakeRuntimeTypeRational));
		break;
	case uLang::ETypeKind::Object:
		EmitMakeRuntimeTypePrefix(GET_FUNCTION_NAME_CHECKED(UVerseDynamicallyTypedValueLibrary, MakeRuntimeTypeObject));
		break;
	case uLang::ETypeKind::Class:
	{
		const uLang::CClass* Class = NormalType.AsChecked<uLang::CClass>()._Generalized;
		if (!Class->IsStruct())
		{
			EmitMakeRuntimeTypePrefix(GET_FUNCTION_NAME_CHECKED(UVerseDynamicallyTypedValueLibrary, MakeRuntimeTypeObject));
		}
		else
		{
			const FSolarisScopeBindingData* BindingData = ClassDatabase.FindBindingDataForScope(Class);
			ULANG_ASSERT(BindingData);
			ULANG_ASSERT(BindingData->UEObject);

			if (Program->_Dialect == uLang::EVerseDialect::BPVerse && BindingData->UEObject == FVerseNameStorage::StaticStruct())
			{
				EmitMakeRuntimeTypePrefix(GET_FUNCTION_NAME_CHECKED(UVerseDynamicallyTypedValueLibrary, MakeRuntimeTypeName));
				break;
			}

			EmitMakeRuntimeTypePrefix(GET_FUNCTION_NAME_CHECKED(UVerseDynamicallyTypedValueLibrary, MakeRuntimeTypeStruct));
			ScriptWriter << EX_ObjectConst;
			EmitBindingData(BindingData, Locus);
		}
		break;
	}
	case uLang::ETypeKind::Array:
	{
		const uLang::CArrayType& ArrayType = NormalType.AsChecked<uLang::CArrayType>();
		if (ArrayType.IsStringType())
		{
			EmitMakeRuntimeTypePrefix(GET_FUNCTION_NAME_CHECKED(UVerseDynamicallyTypedValueLibrary, MakeRuntimeTypeString));
		}
		else
		{
			EmitMakeRuntimeTypePrefix(GET_FUNCTION_NAME_CHECKED(UVerseDynamicallyTypedValueLibrary, MakeRuntimeTypeArray));
			EmitRuntimeType(ArrayType.GetElementType(), Locus);
		}
		break;
	}
	case uLang::ETypeKind::Generator:
	{
		// TODO: Generators are implemented on arrays for now
		const uLang::CGeneratorType& GeneratorType = NormalType.AsChecked<uLang::CGeneratorType>();
		EmitMakeRuntimeTypePrefix(GET_FUNCTION_NAME_CHECKED(UVerseDynamicallyTypedValueLibrary, MakeRuntimeTypeArray));
		EmitRuntimeType(GeneratorType.GetElementType(), Locus);
		break;
	}
	case uLang::ETypeKind::Map:
	{
		const uLang::CMapType& MapType = NormalType.AsChecked<uLang::CMapType>();
		EmitMakeRuntimeTypePrefix(GET_FUNCTION_NAME_CHECKED(UVerseDynamicallyTypedValueLibrary, MakeRuntimeTypeMap));
		EmitRuntimeType(MapType.GetKeyType(), Locus);
		EmitRuntimeType(MapType.GetValueType(), Locus);
		break;
	}
	case uLang::ETypeKind::Option:
	{
		EmitMakeRuntimeTypePrefix(GET_FUNCTION_NAME_CHECKED(UVerseDynamicallyTypedValueLibrary, MakeRuntimeTypeOption));
		EmitRuntimeType(NormalType.AsChecked<uLang::COptionType>().GetValueType(), Locus);
		break;
	}
	case uLang::ETypeKind::Reference:
	{
		EmitMakeRuntimeTypePrefix(GET_FUNCTION_NAME_CHECKED(UVerseDynamicallyTypedValueLibrary, MakeRuntimeTypeReference));
		EmitRuntimeType(NormalType.AsChecked<uLang::CReferenceType>().GetReferenceValueType(), Locus);
		break;
	}
	case uLang::ETypeKind::Named:
	{
		EmitMakeRuntimeTypePrefix(GET_FUNCTION_NAME_CHECKED(UVerseDynamicallyTypedValueLibrary, MakeRuntimeTypeOption));
		EmitRuntimeType(NormalType.AsChecked<uLang::CNamedType>().GetValueType(), Locus);
		break;
	}
	case uLang::ETypeKind::Tuple:
	{
		EmitMakeRuntimeTypePrefix(GET_FUNCTION_NAME_CHECKED(UVerseDynamicallyTypedValueLibrary, MakeRuntimeTypeTuple));
		for (const uLang::CTypeBase* ElementType : NormalType.AsChecked<uLang::CTupleType>().GetElements())
		{
			EmitRuntimeType(ElementType, Locus);
		}
		break;
	}

	case uLang::ETypeKind::Unknown:
	case uLang::ETypeKind::Range:
	case uLang::ETypeKind::Module:
	case uLang::ETypeKind::Pointer:
	case uLang::ETypeKind::Path:
	default:
		{
			const uLang::CUTF8String ErrorMessage{"Failed to emit a runtime type for unhandled type %s %s",
																						TypeKindAsCString(NormalType.GetKind()),
																						NormalType.AsCode().AsCString()};
			AppendGlitch(
				Locus->AsExpression(),
				uLang::EDiagnostic::ErrSemantic_Unimplemented,
				uLang::CUTF8String{ErrorMessage});

			ULANG_ENSUREF(false, "%s", ErrorMessage.AsCString());
		}
		break;
	};

	ScriptWriter << EX_EndFunctionParms;
}

void FCodeGenerator::EmitOptionUnset(FProperty* OptionProperty)
{
	// Optimization - emit efficient byte code for special case
	if (OptionProperty->IsA<FObjectProperty>())
	{
		// Special case for option objects
		ScriptWriter << EX_NoObject;
	}
	else
	{
		// Otherwise, generate an unset option by calling a helper function
		UFunction* MakeUnsetOptionFunction = USolarisUtilLibrary::StaticClass()->FindFunctionByName(GET_FUNCTION_NAME_CHECKED(USolarisUtilLibrary, MakeUnsetOption));
		ULANG_ASSERT(MakeUnsetOptionFunction);
		ScriptWriter << EX_CallMath;
		ScriptWriter << MakeUnsetOptionFunction;
		ScriptWriter << EX_PropertyConst;
		ScriptWriter << OptionProperty;
		ScriptWriter << EX_EndFunctionParms;
	}
}

template<typename EmitValueThunk>
auto FCodeGenerator::EmitMakeOptionFromValue(FField* OptionProperty, EmitValueThunk EmitValue) -> decltype(::Invoke(EmitValue))
{
	UFunction* MakeOptionFromValueFunction = USolarisUtilLibrary::StaticClass()->FindFunctionByName(GET_FUNCTION_NAME_CHECKED(USolarisUtilLibrary, MakeOptionFromValue));
	ULANG_ASSERT(MakeOptionFromValueFunction);
	ScriptWriter << EX_CallMath;
	ScriptWriter << MakeOptionFromValueFunction;
	ScriptWriter << EX_PropertyConst;
	ScriptWriter << OptionProperty;
	if constexpr (std::is_void_v<decltype(::Invoke(EmitValue))>)
	{
		::Invoke(EmitValue);
		ScriptWriter << EX_EndFunctionParms;
	}
	else
	{
		auto&& Result = ::Invoke(EmitValue);
		ScriptWriter << EX_EndFunctionParms;
		return ::Forward<decltype(Result)>(Result);
	}
}

void FCodeGenerator::EmitIsOptionLocalSet(FProperty* OptionProperty)
{
	EmitIsOptionSet([this, OptionProperty]
	{
		EmitLocal(OptionProperty);
	});
}

template <typename EmitValueThunk>
auto FCodeGenerator::EmitIsOptionSet(EmitValueThunk EmitValue) -> decltype(::Invoke(EmitValue))
{
	UFunction* IsOptionSetFunction = USolarisUtilLibrary::StaticClass()->FindFunctionByName(GET_FUNCTION_NAME_CHECKED(USolarisUtilLibrary, IsOptionSet));
	ULANG_ASSERT(IsOptionSetFunction);
	ScriptWriter << EX_CallMath;
	ScriptWriter << IsOptionSetFunction;
	if constexpr (std::is_void_v<decltype(::Invoke(EmitValue))>)
	{
		::Invoke(EmitValue);
		ScriptWriter << EX_EndFunctionParms;
	}
	else
	{
		auto&& Result = ::Invoke(EmitValue);
		ScriptWriter << EX_EndFunctionParms;
		return ::Forward<decltype(Result)>(Result);
	}
}

void FCodeGenerator::EmitGetOptionLocalValue(FProperty* OptionProperty)
{
	EmitGetOptionValue([this, OptionProperty]
	{
		EmitLocal(OptionProperty);
	});
}

template <typename EmitValueThunk>
void FCodeGenerator::EmitGetOptionValue(EmitValueThunk EmitValue)
{
	UFunction* GetOptionValueFunction = USolarisUtilLibrary::StaticClass()->FindFunctionByName(GET_FUNCTION_NAME_CHECKED(USolarisUtilLibrary, GetOptionValue));
	ULANG_ASSERT(GetOptionValueFunction);
	ScriptWriter << EX_CallMath;
	ScriptWriter << GetOptionValueFunction;
	::Invoke(EmitValue);
	ScriptWriter << EX_EndFunctionParms;
}

void FCodeGenerator::EmitReplaceOptionValue(FProperty* ResultProperty, FProperty* OptionProperty, FProperty* ValueProperty)
{
	UFunction* ReplaceOptionValueFunction = USolarisUtilLibrary::StaticClass()->FindFunctionByName(GET_FUNCTION_NAME_CHECKED(USolarisUtilLibrary, ReplaceOptionValue));
	ULANG_ASSERT(ReplaceOptionValueFunction);
	ScriptWriter << EX_CallMath;
	ScriptWriter << ReplaceOptionValueFunction;
	ScriptWriter << EX_PropertyConst;
	ScriptWriter << ResultProperty;
	EmitLocal(OptionProperty);
	EmitLocal(ValueProperty);
	ScriptWriter << EX_EndFunctionParms;
}

void FCodeGenerator::EmitIsReferenceValid(FProperty* ReferenceProperty)
{
	UFunction* ReferenceIsValidFunction = USolarisUtilLibrary::StaticClass()->FindFunctionByName(GET_FUNCTION_NAME_CHECKED(USolarisUtilLibrary, ReferenceIsValid));
	ULANG_ASSERT(ReferenceIsValidFunction);
	ScriptWriter << EX_CallMath;
	ScriptWriter << ReferenceIsValidFunction;
	EmitLocal(ReferenceProperty);
	ScriptWriter << EX_EndFunctionParms;
}

void FCodeGenerator::EmitDereference(FProperty* ReferenceProperty)
{
	UFunction* DereferenceFunction = USolarisUtilLibrary::StaticClass()->FindFunctionByName(GET_FUNCTION_NAME_CHECKED(USolarisUtilLibrary, Dereference));
	ULANG_ASSERT(DereferenceFunction);
	ScriptWriter << EX_CallMath;
	ScriptWriter << DereferenceFunction;
	EmitLocal(ReferenceProperty);
	ScriptWriter << EX_EndFunctionParms;
}

FProperty* FCodeGenerator::FindLocalProperty(const uLang::CExpressionBase& Expression)
{
	if (Expression.GetNodeType() != uLang::EAstNodeType::Identifier_Data)
	{
		return nullptr;
	}
	const uLang::CExprIdentifierData& IdentifierData = static_cast<const uLang::CExprIdentifierData&>(Expression);
	const TArray<FProperty*>* Properties = LocalProperties.Find(&IdentifierData._DataDefinition);
	if (!Properties)
	{
		return nullptr;
	}
	if (Properties->Num() != 1)
	{
		return nullptr;
	}
	return Properties->Last();
}

FCodeGenerator::EEmitResult FCodeGenerator::EmitLocalData(const uLang::CDataDefinition& DataDefinition, const uLang::CExpressionBase* LocusExpr)
{
	if (!DataDefinition._bNamed)
	{
		return EmitLocal(DataDefinition, LocusExpr);
	}
	if (const TArray<FProperty*>* Properties = LocalProperties.Find(&DataDefinition))
	{
		EmitGetOptionValue([this, Properties]
		{
			EmitLocal(*Properties);
		});
		return EEmitResult::HasNoReturn;
	}
	AppendGlitch(
		LocusExpr,
		uLang::EDiagnostic::ErrAssembler_Internal,
		uLang::CUTF8String("Local variable `%s` not found internally in VM.", DataDefinition.AsNameCString()));
	return EEmitResult::HasError;
}

FCodeGenerator::EEmitResult FCodeGenerator::EmitLocal(const uLang::CDataDefinition& DataDefinition, const uLang::CExpressionBase* LocusExpr)
{
	if (const TArray<FProperty*>* Properties = LocalProperties.Find(&DataDefinition))
	{
		EmitLocal(*Properties);
		return EEmitResult::HasNoReturn;
	}
	AppendGlitch(
		LocusExpr,
		uLang::EDiagnostic::ErrAssembler_Internal,
		uLang::CUTF8String("Local variable `%s` not found internally in VM.", DataDefinition.AsNameCString()));
	return EEmitResult::HasError;
}

FCodeGenerator::EEmitResult FCodeGenerator::EmitLocalOrNull(const uLang::CDataDefinition& DataDefinition, const uLang::CExpressionBase* LocusExpr)
{
	if (const TArray<FProperty*>* Properties = LocalProperties.Find(&DataDefinition))
	{
		EmitLocal(*Properties);
		return EEmitResult::HasNoReturn;
	}

	ScriptWriter << EX_NoObject;
	return EEmitResult::HasNoReturn;
}

FCodeGenerator::EEmitResult FCodeGenerator::EmitLetLocal(const uLang::CDataDefinition& DataDefinition, const uLang::CExpressionBase* LocusExpr)
{
	if (const TArray<FProperty*>* Properties = LocalProperties.Find(&DataDefinition))
	{
		EmitLetLocal(*Properties);
		return EEmitResult::HasNoReturn;
	}
	AppendGlitch(
		LocusExpr,
		uLang::EDiagnostic::ErrAssembler_Internal,
		uLang::CUTF8String("Local variable `%s` not found internally in VM.", DataDefinition.AsNameCString()));
	return EEmitResult::HasError;
}

FField* FCodeGenerator::FindLastProperty(const uLang::CDataDefinition& DataDefinition, const uLang::CExpressionBase* LocusExpr)
{
	if (const TArray<FProperty*>* Properties = LocalProperties.Find(&DataDefinition))
	{
		return Properties->Last();
	}
	AppendGlitch(
		LocusExpr,
		uLang::EDiagnostic::ErrAssembler_Internal,
		uLang::CUTF8String("Local variable `%s` not found internally in VM.", DataDefinition.AsNameCString()));
	return nullptr;
}

UFunction* FCodeGenerator::GetFunctionIntEqual()
{
	if (!CachedFunctionIntEqual)
	{
		CachedFunctionIntEqual = USolarisMathLibrary_Int::StaticClass()->FindFunctionByName(GET_FUNCTION_NAME_CHECKED(USolarisMathLibrary_Int, PredicateEqual));
		ULANG_ASSERT(CachedFunctionIntEqual);
	}

	return CachedFunctionIntEqual;
}

UFunction* FCodeGenerator::GetFunctionIntLess()
{
	if (!CachedFunctionIntLess)
	{
		CachedFunctionIntLess = USolarisMathLibrary_Int::StaticClass()->FindFunctionByName(GET_FUNCTION_NAME_CHECKED(USolarisMathLibrary_Int, PredicateLess));
		ULANG_ASSERT(CachedFunctionIntLess);
	}

	return CachedFunctionIntLess;
}

UFunction* FCodeGenerator::GetFunctionIntLessOrEqual()
{
	if (!CachedFunctionIntLessOrEqual)
	{
		CachedFunctionIntLessOrEqual = USolarisMathLibrary_Int::StaticClass()->FindFunctionByName(GET_FUNCTION_NAME_CHECKED(USolarisMathLibrary_Int, PredicateLessEqual));
		ULANG_ASSERT(CachedFunctionIntLessOrEqual);
	}

	return CachedFunctionIntLessOrEqual;
}

void FCodeGenerator::TaskBlockPush()
{
	TaskBlockStack.Emplace(GetCurrentScopeId(), ScriptWriter.CreateLabel());
	CurrentTaskBlock = &TaskBlockStack.Last();
}

void FCodeGenerator::TaskBlockPop(int32 NumBlocksToPop)
{
	// An enclosing `race` cancels these when the arm containing them loses; see `NestedCoroutineTaskProperties`.
	const int32 FirstPoppedIndex = TaskBlockStack.Num() - NumBlocksToPop;
	if (FirstPoppedIndex > 0)
	{
		FTaskBlock& ParentBlock = TaskBlockStack[FirstPoppedIndex - 1];
		for (int32 Index = FirstPoppedIndex; Index < TaskBlockStack.Num(); ++Index)
		{
			const FTaskBlock& Block = TaskBlockStack[Index];
			if (Block.CoroutineTaskProperty)
			{
				ParentBlock.NestedCoroutineTaskProperties.Add(Block.CoroutineTaskProperty);
			}
			ParentBlock.NestedCoroutineTaskProperties.Append(Block.NestedCoroutineTaskProperties);
		}
	}

	TaskBlockStack.RemoveAt(FirstPoppedIndex, NumBlocksToPop, EAllowShrinking::No);
	CurrentTaskBlock = TaskBlockStack.Num() > 0 ? &TaskBlockStack.Last() : nullptr;
}

FProperty* FCodeGenerator::GetCoroutineTaskProperty()
{
	// Reuse the property of the same class within the same task block if possible
	if (!CurrentTaskBlock->CoroutineTaskProperty)
	{
		const uLang::CClass* TaskClass = Program->GetTaskClass();
		ULANG_ASSERT(TaskClass);
		CurrentTaskBlock->CoroutineTaskProperty = new FObjectProperty(TargetContext.Struct, GenerateNumberedVarName(VarNameAsyncTask));
		CurrentTaskBlock->CoroutineTaskProperty->SetPropertyClass(CastChecked<UClass>(ClassDatabase.FindBindingDataForScope(TaskClass)->UEObject));
		AppendLocalProperty(CurrentTaskBlock->CoroutineTaskProperty);
	}

	return CurrentTaskBlock->CoroutineTaskProperty;
}

FProperty* FCodeGenerator::GetCoroutineResultProperty(const uLang::CExpressionBase* LocusExpr)
{
	// Reuse the property within the same task block if possible
	FProperty* ResultProperty = CurrentTaskBlock->CoroutineResultProperty;
	if (!ResultProperty)
	{
		ResultProperty = CreateLocalTemp(VarNameAsyncResult, Program->_intType, LocusExpr);
		CurrentTaskBlock->CoroutineResultProperty = ResultProperty;
	}

	return ResultProperty;
}

FProperty* FCodeGenerator::CreateAsyncEndCountProperty(const uLang::CExpressionBase* LocusExpr)
{
	return CreateLocalTemp(VarNameAsyncEndCount, Program->_intType, LocusExpr);
}

FCodeGenerator::FScriptWriter::LabelId FCodeGenerator::EmitJumpIfResumed(FScriptWriter::LabelId BeginLabel)
{
	// Test the current state (= code location where we last resumed) against the begin label
	// If it is less, it means that we got here without any suspension
	// If it is greater, it means we were suspended and resumed at some point after this concurrency primitive was first executed
	ScriptWriter << EX_JumpIfNot;
	FScriptWriter::LabelId JumpPatchLabel = ScriptWriter.EmitJumpTarget();
	ScriptWriter << EX_CallMath;
	ScriptWriter << GetFunctionIntLess();
	UFunction* GetStateFunction = USolarisCoroutineLibrary::StaticClass()->FindFunctionByName(GET_FUNCTION_NAME_CHECKED(USolarisCoroutineLibrary, TaskGetState));
	ULANG_ASSERT(GetStateFunction);
	ScriptWriter << EX_CallMath;
	ScriptWriter << GetStateFunction;
	ScriptWriter << EX_Self;
	ScriptWriter << EX_EndFunctionParms;
	ScriptWriter << EX_Int64Const;
	ScriptWriter.EmitBackwardsJumpTarget64(BeginLabel);
	ScriptWriter << EX_EndFunctionParms;

	return JumpPatchLabel;
}

void FCodeGenerator::EmitSetCoroutineResult(ECoroutineResult Result)
{
	FProperty* ResultProperty = TargetFunction.Function->GetReturnProperty();
	ULANG_ASSERT(ResultProperty);
	EmitLet(ResultProperty);
	ScriptWriter << EX_LocalOutVariable;
	ScriptWriter << ResultProperty;
	EmitInt64Constant((int64)Result);
}

bool FCodeGenerator::FindClassVarAccessExpressions(
	const uLang::CDefinition* Def,
	const uLang::CSemanticProgram* Program,
	const FSolClassGenerator& InClassDatabase,
	FClassVarAccessExpressions* Out)
{
	auto&& RemoveReference = [&](const uLang::CExpressionBase* Expr) -> const uLang::CExpressionBase*
	{
		using namespace uLang;

		if (!Expr)
		{
			return {};
		}

		const CExprPointerToReference* PtrToRef{};
		if (auto RefToVal = AsNullable<CExprReferenceToValue>(Expr))
		{
			PtrToRef = AsNullable<CExprPointerToReference>(RefToVal->Operand());
		}
		else
		{
			PtrToRef = AsNullable<CExprPointerToReference>(Expr);
		}

		return PtrToRef ? PtrToRef->Operand() : Expr;
	};
	auto&& AsFieldAccess = [&](const uLang::CExpressionBase* Expr) -> const uLang::CExprIdentifierData*
	{
		using namespace uLang;
		return AsNullable<CExprIdentifierData>(RemoveReference(Expr));
	};
	auto&& RemovePointerAndSubscripts = [&](const uLang::CTypeBase* Type) -> const uLang::CTypeBase*
	{
		using namespace uLang;
		if (auto PointerType = Type->GetNormalType().AsNullable<CPointerType>())
		{
			Type = PointerType->NegativeValueType();
		}
		while (true)
		{
			if (auto ArrayType = Type->GetNormalType().AsNullable<CArrayType>())
			{
				Type = ArrayType->GetElementType();
			}
			else if (auto MapType = Type->GetNormalType().AsNullable<CMapType>())
			{
				Type = MapType->GetValueType();
			}
			else
			{
				break;
			}
		}
		return Type;
	};
	auto&& AsClass = [&](const uLang::CTypeBase* Type) -> const uLang::CClass*
	{
		using namespace uLang;
		Type = RemovePointerAndSubscripts(Type);
		return Type->GetNormalType().AsNullable<CClass>();
	};
	auto&& CanHaveCustomAccessors = [&](const uLang::CExpressionBase* Expr) -> bool
	{
		using namespace uLang;
		const CExprIdentifierData* Field = AsFieldAccess(Expr);
		return Field && Field->_DataDefinition.CanHaveCustomAccessors() && !IsReflectedDataMember(InClassDatabase, Field->_DataDefinition);
	};
	auto&& IsStruct = [&](const uLang::CExpressionBase* Expr) -> bool
	{
		using namespace uLang;
		if (!Expr) { return {}; }
		const CTypeBase* Type = Expr->GetResultType(*Program);
		Type = SemanticTypeUtils::RemoveReference(Type, ETypePolarity::Positive);
		const CClass* MaybeClass = AsClass(Type);
		return MaybeClass && MaybeClass->IsStruct();
	};
	auto&& IsObject = [&](const uLang::CExpressionBase* Expr) -> bool
	{
		using namespace uLang;
		if (!Expr) { return {}; }
		const CClass* MaybeClass = AsClass(Expr->GetResultType(*Program));
		return MaybeClass && !MaybeClass->IsStruct();
	};
	auto&& HasImplicitSelf = [&](const uLang::CExprIdentifierData* Expr) -> bool
	{
		return !Expr->Context() && IsClassField(Expr->_DataDefinition);
	};

	const uLang::CAstNode* RootNode = Def->GetIrNode();
	if (!RootNode)
	{
		return true;
	}

	TSet<const uLang::CExpressionBase*> CoveredNodes;
	TSet<const uLang::CExpressionBase*> ExprSetOperands;
	// The ExprSetOperands written by a removal
	TSet<const uLang::CExpressionBase*> ExprRemoveOperands;

	RootNode->VisitChildrenLambda([&](uLang::SAstVisitor& Visitor, const uLang::CAstNode& Node)
	{
		using namespace uLang;

		const CExpressionBase* Expr = Node.AsExpression();

		if (auto ExprSet = AsNullable<CExprSet>(Expr))
		{
			const CExpressionBase* Outer = ExprSet->Operand();
			if (const CExprIdentifierData* Field = AsFieldAccess(RemoveSubscripts(Outer, *Program)))
			{
				ExprSetOperands.Add(Field);
			}
		}
		else if (auto Invocation = AsNullable<CExprInvocation>(Expr))
		{
			// `set Map[Key] : false` lowers to a plain RemoveKey invocation, not a CExprSet,
			// but still mutates its map argument in place. Only fields in ExprSetOperands are
			// reached as writes rather than copies, so without marking the map here the
			// removal would mutate a copy that is then discarded
			if (auto Callee = AsNullable<CExprIdentifierFunction>(Invocation->GetCallee()))
			{
				if ((&Callee->_Function == Program->_MapRemoveKey || &Callee->_Function == Program->_WeakMapRemoveKey)
					&& Invocation->GetArgument()->GetNodeType() == EAstNodeType::Invoke_MakeTuple)
				{
					auto& MakeTupleExpr = static_cast<const CExprMakeTuple&>(*Invocation->GetArgument());
					const uLang::TArray<TSRef<CExpressionBase>>& SubExprs = MakeTupleExpr.GetSubExprs();
					if (SubExprs.Num() == 2)
					{
						const CExpressionBase* MapExpr = SubExprs[0];
						if (const CExprIdentifierData* Field = AsFieldAccess(RemoveSubscripts(MapExpr, *Program)))
						{
							ExprSetOperands.Add(Field);
							ExprRemoveOperands.Add(Field);
						}
					}
				}
			}
		}

		// given `A.B.C....Context.Field`, walk Field's Contexts all the
		// way back to `A` and mark relevant nodes
		const CExpressionBase* FieldOuter = Expr;

		FClassVarAccessExpressions ExprAccesses;
		uLang::TArray<const CExpressionBase*> UnbalancedCalls;
		while (FieldOuter)
		{
			const CExprIdentifierData* Field = AsFieldAccess(RemoveSubscripts(FieldOuter, *Program));
			if (!Field || CoveredNodes.Contains(Field))
			{
				break;
			}
			CoveredNodes.Add(Field);

			const CExpressionBase* ContextOuter = Field->Context();
			const CExpressionBase* Context = RemoveReference(RemoveSubscripts(ContextOuter, *Program));
			const bool bIsWrite = ExprSetOperands.Contains(Field);
			const bool bIsRemove = ExprRemoveOperands.Contains(Field);

			bool bMadeProxy{};
			if (IsStruct(Context))
			{
				ExprAccesses.StructMember.Add(Field);
				if (bIsWrite)
				{
					// propagate write to Context, in case the whole thing is a CExprSet operand
					ExprSetOperands.Add(Context);
				}
				if (bIsRemove)
				{
					ExprRemoveOperands.Add(Context);
				}
			}
			// An interface's field may have accessors in the implementing class, unless it is a predicts var. A write to
			// one goes through a reference into the object, which marks the var dirty.
			else if ((IsObject(Context) || HasImplicitSelf(Field))
				&& !(bIsWrite && Field->_DataDefinition.HasPredictsAttribute())
				&& (CanHaveCustomAccessors(Field) || Field->_DataDefinition._EnclosingScope.AsClass(uLang::EClassKind::Interface)))
			{
				ExprAccesses.MakeProxy.Add(Field, {bIsWrite, bIsRemove});
				bMadeProxy = true;
			}

			const CExpressionBase* ProxyCall{};
			if (((Context || HasImplicitSelf(Field)) && IsObject(Field)) || (FieldOuter == Expr))
			{
				// we call the proxy of object fields regardless of mutability, because any object
				// can potentially have custom accessors for its own properties. any unbalanced
				// (ie. no preceing make-proxy call) ones will be removed outside this loop.
				const CExpressionBase* Target = bIsWrite ? FieldOuter : RemoveReference(FieldOuter);
				ExprAccesses.CallProxy.Add(Target, {bIsWrite});
				ProxyCall = Target;
			}

			if (bMadeProxy && !ProxyCall && !UnbalancedCalls.IsEmpty())
			{
				UnbalancedCalls.Pop();
			}
			else if (ProxyCall && !bMadeProxy)
			{
				UnbalancedCalls.Push(ProxyCall);
			}

			FieldOuter = ContextOuter;
		}

		if (!ExprAccesses.MakeProxy.IsEmpty())
		{
			for (const CExpressionBase* Call : UnbalancedCalls)
			{
				ExprAccesses.CallProxy.Remove(Call);
			}
			Out->StructMember.Append(ExprAccesses.StructMember);
			Out->MakeProxy.Append(ExprAccesses.MakeProxy);
			Out->CallProxy.Append(ExprAccesses.CallProxy);
		}

		Node.VisitChildren(Visitor);
	});

	return Out->MakeProxy.Num() == Out->CallProxy.Num();
}

FProperty* FindUnlinkedPropertyByMangledName(UStruct* Struct, FName MangledName)
{
	do
	{
		for (FField* Field = Struct->ChildProperties; Field; Field = Field->Next)
		{
			FProperty* Property = CastField<FProperty>(Field);
			if (Property && Property->GetFName() == MangledName)
			{
				return Property;
			}
		}
		Struct = Struct->GetSuperStruct();
	} while (Struct);
	return nullptr;
}

FProperty* FCodeGenerator::FindUnlinkedPropertyByNameCheck(UStruct* Struct, const char* VerseName)
{
	FName UEName = Verse::Names::VersePropToUEFName(VerseName);
	return FindUnlinkedPropertyByMangledName(Struct, UEName);
}

FProperty* FCodeGenerator::FindUnlinkedPropertyByName(const uLang::CExpressionBase* LocusExpr, UStruct* Struct, const char* Name, const char* CrcName)
{
	if (Cast<UVerseClass>(Struct) == nullptr && Cast<UVerseStruct>(Struct) == nullptr)
	{
		// Reflected (non-Verse) UE types are already linked, and a reflected member's Verse name is its authored name, which for a
		// struct asset differs from the property's name.
		const FString VerseName(UTF8_TO_TCHAR(Name));
		return Verse::BPVerseInterop::FindReflectedProperty(*Struct, *VerseName);
	}

	FName UEName = Verse::Names::VersePropToUEFName(BuildContext._Diagnostics, LocusExpr, Name, CrcName);
	return FindUnlinkedPropertyByMangledName(Struct, UEName);
}

void FCodeGenerator::FScriptWriter::Finalize(TArray<uint8>& OutScriptBuffer)
{
	ULANG_ASSERT(LayerStack.Num() == 1
		&& FailureSkipLabelsStack.Num() == 0
		&& BreakContextEndingLabelsStack.Num() == 0);

	if (!Labels.Num())
	{
		return;
	}

	// At the very end, bake the jumps into the code
	for (const FJump& Jump : Jumps)
	{
		//@TODO: Any endian issues?
		CodeSkipSizeType OriginOffset = Labels[int32(Jump.Origin)].Offset;
		CodeSkipSizeType TargetOffset = Labels[int32(Jump.Target)].Offset;
		CodeSkipSizeType PatchValue = Jump.RelativeSkip ? TargetOffset - OriginOffset - Jump.RelativeSkip : TargetOffset;
		uint8* ScriptPtr = ScriptBuffer->GetData() + OriginOffset;
#if SCRIPT_LIMIT_BYTECODE_TO_64KB
		static_assert(sizeof(CodeSkipSizeType) == 2, "Update this code as size changed.");
		ScriptPtr[0] = PatchValue & 0xFF;
		ScriptPtr[1] = (PatchValue >> 8) & 0xFF;
#else
		static_assert(sizeof(CodeSkipSizeType) == 4, "Update this code as size changed.");
		ScriptPtr[0] = PatchValue & 0xFF;
		ScriptPtr[1] = (PatchValue >> 8) & 0xFF;
		ScriptPtr[2] = (PatchValue >> 16) & 0xFF;
		ScriptPtr[3] = (PatchValue >> 24) & 0xFF;
#endif
	}

	// Bake patch points for runtime/dynamic linking UObject refs
	for (const FObjPatchPoint& DeferredLink : ObjPatchPoints)
	{
		const CodeSkipSizeType PatchOffset = Labels[int32(DeferredLink.PatchPoint)].Offset;
		ClassDatabase.GetUObjectGenerator().AddFunctionPatch(DeferredLink.DelayedImportAsIndex, DeferredLink.PatchFunction, PatchOffset);
	}

	// Resolve debug mapping from labels to actual byte code offsets. Nested expressions that start at the same
	// point resolve to the same offset when the inner one hoisted no code. The code at that offset belongs to
	// the last location recorded, so earlier ones are dropped.
	if (DebugMap)
	{
		TArray<FTracepoint>& Tracepoints = DebugMap->Tracepoints;
		for (FTracepoint& Tracepoint : Tracepoints)
		{
			Tracepoint.ByteCodeOffset = Labels[Tracepoint.ByteCodeOffset].Offset;
		}

		TSet<CodeSkipSizeType> LaterOffsets;
		TArray<FTracepoint> KeptTracepoints;
		KeptTracepoints.Reserve(Tracepoints.Num());
		for (int32 TracepointIndex = Tracepoints.Num() - 1; TracepointIndex >= 0; --TracepointIndex)
		{
			bool bAlreadyPresent = false;
			LaterOffsets.Add(Tracepoints[TracepointIndex].ByteCodeOffset, &bAlreadyPresent);
			if (!bAlreadyPresent)
			{
				KeptTracepoints.Add(Tracepoints[TracepointIndex]);
			}
		}
		Algo::Reverse(KeptTracepoints);
		Tracepoints = MoveTemp(KeptTracepoints);
	}

	// Move buffer and reset state
	OutScriptBuffer = MoveTemp(*ScriptBuffer);
	Labels.Reset();
	Jumps.Reset();
	ObjPatchPoints.Reset();
	MarkedInsertOffset = 0;
}

#endif // WITH_VERSE_COMPILER && WITH_VERSE_BPVM
