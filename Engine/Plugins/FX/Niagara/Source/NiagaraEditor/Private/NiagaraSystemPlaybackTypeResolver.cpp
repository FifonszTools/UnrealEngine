// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "NiagaraSystemPlaybackTypeResolver.h"

#include "EdGraphSchema_Niagara.h"
#include "NiagaraEmitter.h"
#include "NiagaraDataInterfaceArrayFloat.h"
#include "NiagaraDataInterfaceCurve.h"
#include "NiagaraEmitterHandle.h"
#include "NiagaraGraph.h"
#include "NiagaraNodeConvert.h"
#include "NiagaraNodeCustomHlsl.h"
#include "NiagaraNodeFunctionCall.h"
#include "NiagaraNodeIf.h"
#include "NiagaraNodeInput.h"
#include "NiagaraNodeOp.h"
#include "NiagaraNodeOutput.h"
#include "NiagaraNodeParameterMapGet.h"
#include "NiagaraNodeParameterMapSet.h"
#include "NiagaraNodeReroute.h"
#include "NiagaraNodeSelect.h"
#include "NiagaraNodeStaticSwitch.h"
#include "NiagaraNodeWithDynamicPins.h"
#include "NiagaraParameterMapHistory.h"
#include "NiagaraScript.h"
#include "NiagaraScriptSource.h"
#include "NiagaraScriptVariable.h"
#include "NiagaraSystem.h"
#include "NiagaraSystemEmitterState.h"
#include "Stateless/Modules/NiagaraStatelessModule_InitializeParticle.h"
#include "Stateless/NiagaraStatelessEmitter.h"
#include "Stateless/NiagaraStatelessSpawnInfo.h"
#include "ViewModels/Stack/NiagaraParameterHandle.h"
#include "ViewModels/Stack/NiagaraStackGraphUtilities.h"

namespace NiagaraSystemPlaybackTypeResolverPrivate
{
	const TCHAR* EmitterStateModulePath = TEXT("/Niagara/Modules/Emitter/EmitterState.EmitterState");
	const TCHAR* EmitterLifeCycleModulePath = TEXT("/Niagara/Modules/Emitter/EmitterLifeCycle.EmitterLifeCycle");
	const TCHAR* SystemStateModulePath = TEXT("/Niagara/Modules/System/SystemState.SystemState");
	const TCHAR* SystemLifeCycleModulePath = TEXT("/Niagara/Modules/System/SystemLifeCycle.SystemLifeCycle");
	const TCHAR* CompleteIfUnusedModulePath = TEXT("/Niagara/Modules/System/CompleteIfUnused.CompleteIfUnused");
	const TCHAR* ParticleStateModulePath = TEXT("/Niagara/Modules/Update/Lifetime/ParticleState.ParticleState");
	const TCHAR* SpawnBurstInstantaneousModulePath = TEXT("/Niagara/Modules/Emitter/SpawnBurst_Instantaneous.SpawnBurst_Instantaneous");
	const TCHAR* InitializeParticleModulePath = TEXT("/Niagara/Modules/Spawn/Initialization/V2/InitializeParticle.InitializeParticle");
	const TCHAR* LegacyInitializeParticleModulePath = TEXT("/Niagara/Modules/Spawn/Initialization/InitializeParticle.InitializeParticle");
	const TCHAR* UniformRangedFloatPath = TEXT("/Niagara/DynamicInputs/UniformRange/UniformRangedFloat.UniformRangedFloat");
	const TCHAR* RandomRangeFloatPath = TEXT("/Niagara/DynamicInputs/UniformRange/V2/RandomRangeFloat.RandomRangeFloat");
	const TCHAR* UniformAOrBFloatPath = TEXT("/Niagara/DynamicInputs/UniformRange/UniformAOrBFloat.UniformAOrBFloat");
	const TCHAR* StockModulePathPrefix =TEXT("/Niagara/");

	/** Content uses a huge loop duration or lifetime to mean "never ends", and a duration like that would make the system look freshly started for as long as it exists. */
	const float MaxOneShotDuration = 300.0f;

	const FName NAME_EmitterExecutionState("Emitter.ExecutionState");
	const FName NAME_SystemExecutionState("System.ExecutionState");
	const FName NAME_DataInstanceAlive("DataInstance.Alive");
	const FName NAME_ParticlesDataInstanceAlive("Particles.DataInstance.Alive");
	const FName NAME_ParticlesLifetime("Particles.Lifetime");

	enum class EInputStatus : uint8
	{
		Value,
		NotConstant,
		Unreadable,
	};

	struct FInputValue
	{
		EInputStatus Status = EInputStatus::Unreadable;
		int32 IntValue = 0;
		float FloatValue = 0.0f;
		/** The value is in FloatValue rather than IntValue. */
		bool bIsFloat = false;
		/** Display name of the enum entry when the input is an enum, user defined enums have generated entry names. */
		FString EnumName;
		FString Detail;
		/** The dynamic input the value comes from, when that is why it is not a constant. */
		UNiagaraNodeFunctionCall* DynamicInput = nullptr;
		/** The parameter the value is linked to, when that is why it is not a constant. */
		FName LinkedParameter;
	};

	struct FParameterScope;

	struct FModuleContext
	{
		UNiagaraNodeFunctionCall* Node = nullptr;
		const UNiagaraScript* OwningScript = nullptr;
		FString UniqueEmitterName;
		/** Where the values of parameters the module reads can be looked up, when known. */
		FParameterScope* Scope = nullptr;
	};

	enum class ELifeCycleClass : uint8
	{
		Finite,
		Endless,
		NotApplied,
		Undefined,
	};

	/** When a run of loops ends, in seconds from activation. */
	struct FLoopTiming
	{
		float LastLoopStart = 0.0f;
		float LoopDuration = 0.0f;

		float GetEnd() const
		{
			return LastLoopStart + LoopDuration;
		}
	};

	FLoopTiming MakeLoopTiming(int32 LoopCount, float LoopDuration, float LoopDelay, bool bDelayFirstLoopOnly, float MinLoopDuration = 0.0f)
	{
		LoopCount = FMath::Max(LoopCount, 1);
		const int32 NumDelays = bDelayFirstLoopOnly ? 1 : LoopCount;
		FLoopTiming Timing;
		Timing.LoopDuration = FMath::Max(LoopDuration, MinLoopDuration);
		Timing.LastLoopStart = (LoopCount - 1) * Timing.LoopDuration + NumDelays * FMath::Max(LoopDelay, 0.0f);
		return Timing;
	}

	struct FClassification
	{
		ELifeCycleClass Class = ELifeCycleClass::Undefined;
		/** The emitter's life cycle is computed by the system (Life Cycle Mode System). */
		bool bFollowsSystem = false;
		/** The emitter goes inactive when the system state module ends the system, even though it manages its own loops. */
		bool bEndedBySystem = false;
		bool bInactiveResponseKill = false;
		/** The emitter's Inactive Response keeps it alive until the system completes. */
		bool bWaitsForSystem = false;
		/** The emitter's Inactive Response is the constant Continue. */
		bool bInactiveResponseContinue = false;
		bool bParticlesMayNeverDie = false;
		/** The emitter's particles can never die, so it never completes. */
		bool bParticlesNeverDie = false;
		/** The system has the stock Complete If Unused module, which can only end the system. */
		bool bCompletesWhenUnused = false;
		FString LoopBehavior;
		FString LoopDurationMode;
		FString LifeCycleMode;
		/** When the loops of a finite life cycle end, unset when an input could not be read as a constant. */
		TOptional<FLoopTiming> LoopTiming;
		/** The latest time within a loop that the emitter spawns, unset when it may spawn for the whole loop. */
		TOptional<float> LastSpawnTime;
		/** The longest a particle lives, unset when it could not be read or is not what ends a particle. */
		TOptional<float> MaxLifetime;
		/** The particle lifetime restarts for as long as the emitter is active. */
		bool bLifetimeLoops = false;
		/** The emitter spawns particles from events, which can happen after its loops have ended. */
		bool bSpawnsFromEvents = false;
	};

	bool IsUndefinedCause(ENiagaraPlaybackTypeReasonCode Code)
	{
		switch (Code)
		{
			case ENiagaraPlaybackTypeReasonCode::ParticlesMayNeverDie:
			case ENiagaraPlaybackTypeReasonCode::CustomExecutionStateWriter:
			case ENiagaraPlaybackTypeReasonCode::LegacyLoopCountNotConstant:
			case ENiagaraPlaybackTypeReasonCode::MultipleStateModules:
			case ENiagaraPlaybackTypeReasonCode::NoStateModule:
			case ENiagaraPlaybackTypeReasonCode::InputNotConstant:
			case ENiagaraPlaybackTypeReasonCode::InputUnreadable:
			case ENiagaraPlaybackTypeReasonCode::NoEnabledEmitters:
			case ENiagaraPlaybackTypeReasonCode::MissingGraph:
			case ENiagaraPlaybackTypeReasonCode::EmitterWaitsForSystem:
				return true;
			default:
				return false;
		}
	}

	FString DescribeInput(const FInputValue& Value)
	{
		if (Value.Status == EInputStatus::NotConstant)
		{
			return TEXT("NotConstant");
		}
		if (Value.Status == EInputStatus::Unreadable)
		{
			return TEXT("Unreadable");
		}
		return Value.EnumName.IsEmpty() ? FString::FromInt(Value.IntValue) : Value.EnumName;
	}

	template<typename TEnum>
	FString DescribeEnum(TEnum Value)
	{
		return StaticEnum<TEnum>()->GetNameStringByValue(int64(Value));
	}

	bool IsKillResponse(const FInputValue& InactiveResponse)
	{
		return InactiveResponse.Status == EInputStatus::Value && InactiveResponse.EnumName.StartsWith(TEXT("Kill"));
	}

	void AddReason(FNiagaraPlaybackTypeResult& Result, ENiagaraPlaybackTypeReasonCode Code, FName EmitterName, FString Text)
	{
		FNiagaraPlaybackTypeReason& Reason = Result.Reasons.AddDefaulted_GetRef();
		Reason.Code = Code;
		Reason.EmitterName = EmitterName;
		Reason.Text = MoveTemp(Text);
	}

	void AddDurationIssue(FNiagaraPlaybackTypeResult& Result, FName EmitterName, const FString& Text)
	{
		Result.DurationIssues.Add(EmitterName.IsNone() ? Text : FString::Printf(TEXT("%s: %s"), *EmitterName.ToString(), *Text));
	}

	FString GetModulePath(const UNiagaraNodeFunctionCall& Node)
	{
		return Node.FunctionScript ? Node.FunctionScript->GetPathName() : FString();
	}

	FString GetModuleLabel(const UNiagaraNodeFunctionCall& Node)
	{
		const FString Path = GetModulePath(Node);
		return Path.IsEmpty() ? Node.GetFunctionName() : FString::Printf(TEXT("%s (%s)"), *Node.GetFunctionName(), *Path);
	}

	UNiagaraGraph* GetSourceGraph(const UNiagaraScriptSourceBase* SourceBase)
	{
		const UNiagaraScriptSource* Source = Cast<const UNiagaraScriptSource>(SourceBase);
		return Source ? Source->NodeGraph.Get() : nullptr;
	}

	TArray<UNiagaraNodeFunctionCall*> GetEnabledModules(UNiagaraGraph& Graph, ENiagaraScriptUsage Usage, const FGuid& UsageId = FGuid())
	{
		TArray<UNiagaraNodeFunctionCall*> ModuleNodes;
		if (UNiagaraNodeOutput* OutputNode = Graph.FindEquivalentOutputNode(Usage, UsageId))
		{
			FNiagaraStackGraphUtilities::GetOrderedModuleNodes(*OutputNode, ModuleNodes);
		}
		ModuleNodes.RemoveAll([](const UNiagaraNodeFunctionCall* Node) { return Node == nullptr || !Node->IsNodeEnabled(); });
		return ModuleNodes;
	}

	FString DescribeLink(const UEdGraphPin& Pin)
	{
		const UEdGraphPin* LinkedPin = Pin.LinkedTo.Num() > 0 ? Pin.LinkedTo[0] : nullptr;
		const UEdGraphNode* LinkedNode = LinkedPin ? LinkedPin->GetOwningNode() : nullptr;
		if (const UNiagaraNodeFunctionCall* DynamicInput = Cast<const UNiagaraNodeFunctionCall>(LinkedNode))
		{
			return FString::Printf(TEXT("set by dynamic input %s"), *GetModuleLabel(*DynamicInput));
		}
		if (LinkedPin != nullptr && Cast<const UNiagaraNodeParameterMapGet>(LinkedNode))
		{
			return FString::Printf(TEXT("linked to parameter %s"), *LinkedPin->PinName.ToString());
		}
		if (Cast<const UNiagaraNodeInput>(LinkedNode))
		{
			return TEXT("bound to a data input");
		}
		return TEXT("linked");
	}

	void SetValueFromVariable(const FNiagaraVariable& Variable, FInputValue& OutValue)
	{
		const FNiagaraTypeDefinition& Type = Variable.GetType();
		if (!Variable.IsDataAllocated())
		{
			OutValue.Status = EInputStatus::Unreadable;
			OutValue.Detail = TEXT("has no value");
			return;
		}
		if (Type == FNiagaraTypeDefinition::GetFloatDef())
		{
			OutValue.FloatValue = Variable.GetValue<float>();
			OutValue.bIsFloat = true;
		}
		else if (Type == FNiagaraTypeDefinition::GetBoolDef())
		{
			OutValue.IntValue = Variable.GetValue<FNiagaraBool>().GetValue() ? 1 : 0;
		}
		else if (Type.GetSize() == sizeof(int32))
		{
			OutValue.IntValue = Variable.GetValue<int32>();
		}
		else
		{
			OutValue.Status = EInputStatus::Unreadable;
			OutValue.Detail = FString::Printf(TEXT("has unexpected type %s"), *Type.GetName());
			return;
		}
		if (const UEnum* Enum = Type.GetEnum())
		{
			OutValue.EnumName = Enum->GetDisplayNameTextByValue(OutValue.IntValue).ToString();
		}
		OutValue.Status = EInputStatus::Value;
	}

	bool ReadPinValue(const UEdGraphPin& Pin, FInputValue& OutValue)
	{
		if (Pin.LinkedTo.Num() > 0)
		{
			OutValue.Status = EInputStatus::NotConstant;
			OutValue.Detail = DescribeLink(Pin);
			OutValue.DynamicInput = Cast<UNiagaraNodeFunctionCall>(Pin.LinkedTo[0]->GetOwningNode());
			if (Cast<UNiagaraNodeParameterMapGet>(Pin.LinkedTo[0]->GetOwningNode()))
			{
				OutValue.LinkedParameter = Pin.LinkedTo[0]->PinName;
			}
			return true;
		}
		if (Pin.DefaultValue.IsEmpty())
		{
			return false;
		}
		SetValueFromVariable(UEdGraphSchema_Niagara::PinToNiagaraVariable(&Pin, true), OutValue);
		return true;
	}

	/** Reads a module input as a constant, whether it is a static switch or a regular input set locally, in the stack or by the module default. */
	FInputValue ReadInput(const FModuleContext& Context, FName InputName)
	{
		FInputValue Value;
		UNiagaraNodeFunctionCall& Node = *Context.Node;
		UNiagaraGraph* CalledGraph = Node.GetCalledGraph();
		if (CalledGraph == nullptr)
		{
			Value.Detail = TEXT("module graph is missing");
			return Value;
		}

		for (const FNiagaraVariable& SwitchInput : CalledGraph->FindStaticSwitchInputs())
		{
			if (SwitchInput.GetName() != InputName)
			{
				continue;
			}
			if (const UEdGraphPin* SwitchPin = Node.FindStaticSwitchInputPin(InputName))
			{
				if (ReadPinValue(*SwitchPin, Value))
				{
					return Value;
				}
			}
			if (const UNiagaraScriptVariable* ScriptVariable = CalledGraph->GetScriptVariable(SwitchInput))
			{
				FNiagaraVariable DefaultVariable(SwitchInput.GetType(), InputName);
				DefaultVariable.AllocateData();
				const int32 DefaultValue = ScriptVariable->GetStaticSwitchDefaultValue();
				if (SwitchInput.GetType() == FNiagaraTypeDefinition::GetBoolDef())
				{
					DefaultVariable.SetValue(FNiagaraBool(DefaultValue != 0));
				}
				else
				{
					DefaultVariable.SetData(reinterpret_cast<const uint8*>(&DefaultValue));
				}
				SetValueFromVariable(DefaultVariable, Value);
				return Value;
			}
			Value.Detail = TEXT("static switch has no value");
			return Value;
		}

		const FName ModuleInputName(*(FString(TEXT("Module.")) + InputName.ToString()));
		const UNiagaraScriptVariable* ScriptVariable = CalledGraph->GetScriptVariable(ModuleInputName);
		if (ScriptVariable == nullptr)
		{
			Value.Detail = TEXT("input not found on the module");
			return Value;
		}
		const FNiagaraTypeDefinition InputType = ScriptVariable->Variable.GetType();
		const FNiagaraParameterHandle AliasedHandle = FNiagaraParameterHandle::CreateAliasedModuleParameterHandle(FNiagaraParameterHandle(ModuleInputName), &Node);

		if (const UEdGraphPin* OverridePin = FNiagaraStackGraphUtilities::GetStackFunctionInputOverridePin(Node, AliasedHandle))
		{
			if (ReadPinValue(*OverridePin, Value))
			{
				return Value;
			}
		}

		if (Context.OwningScript && FNiagaraStackGraphUtilities::IsRapidIterationType(InputType))
		{
			const FNiagaraVariable RapidIterationParameter = FNiagaraStackGraphUtilities::CreateRapidIterationParameter(Context.UniqueEmitterName, Context.OwningScript->GetUsage(), AliasedHandle.GetParameterHandleString(), InputType);
			if (const uint8* ParameterData = Context.OwningScript->RapidIterationParameters.GetParameterData(RapidIterationParameter))
			{
				FNiagaraVariable Variable(RapidIterationParameter);
				Variable.SetData(ParameterData);
				SetValueFromVariable(Variable, Value);
				return Value;
			}
		}

		if (const UEdGraphPin* DefaultPin = Node.FindParameterMapDefaultValuePin(ModuleInputName, Context.OwningScript ? Context.OwningScript->GetUsage() : ENiagaraScriptUsage::Module, FCompileConstantResolver()))
		{
			if (ReadPinValue(*DefaultPin, Value))
			{
				if (Value.Status == EInputStatus::NotConstant)
				{
					Value.Detail = FString::Printf(TEXT("module default is %s"), *Value.Detail);
				}
				return Value;
			}
			SetValueFromVariable(UEdGraphSchema_Niagara::PinToNiagaraVariable(DefaultPin, true), Value);
			return Value;
		}

		Value.Detail = TEXT("no value found");
		return Value;
	}

	/** The values a scalar can take. */
	struct FValueRange
	{
		float Min = 0.0f;
		float Max = 0.0f;

		FValueRange() = default;
		FValueRange(float InMin, float InMax) : Min(FMath::Min(InMin, InMax)), Max(FMath::Max(InMin, InMax)) {}
		explicit FValueRange(float Value) : Min(Value), Max(Value) {}

		bool ContainsZero() const
		{
			return Min <= 0.0f && Max >= 0.0f;
		}

		static FValueRange Hull(const FValueRange& A, const FValueRange& B)
		{
			return FValueRange(FMath::Min(A.Min, B.Min), FMath::Max(A.Max, B.Max));
		}

		static FValueRange Hull(std::initializer_list<float> Values)
		{
			FValueRange Result(*Values.begin());
			for (float Value : Values)
			{
				Result = Hull(Result, FValueRange(Value));
			}
			return Result;
		}
	};

	/** The system or emitter a module belongs to, used to look up the values of the parameters it reads. */
	struct FParameterScope
	{
		const UNiagaraSystem* System = nullptr;
		UNiagaraGraph* SystemGraph = nullptr;
		/** Unset for a module of the system itself. */
		UNiagaraGraph* EmitterGraph = nullptr;
		const FVersionedNiagaraEmitterData* EmitterData = nullptr;
		FString UniqueEmitterName;
		/** The parameters looked up so far. One that could not be bounded, or is still being worked out, is held unset so that it is not tried again. */
		TMap<FName, TOptional<FValueRange>> Parameters;
	};

	/** The values a system, emitter or particle parameter can take, from the modules that write it. */
	TOptional<FValueRange> ResolveParameter(FParameterScope& Scope, FName ParameterName);

	/** A script graph being evaluated: a module or dynamic input in the stack, or a function called from inside another script graph. */
	struct FGraphFrame
	{
		/** The function call node whose graph is being evaluated, and the script that holds its rapid iteration parameters. */
		FModuleContext Context;
		/** The graph the call was made from, unset for a module or dynamic input in the stack. */
		const FGraphFrame* Caller = nullptr;
	};

	/**
	 * Works out the range of values a scalar pin can take by walking the script graph behind it.
	 * Anything it cannot bound stops the evaluation, and the first such thing is kept to report.
	 */
	struct FValueRangeEvaluator
	{
		/** What stopped the evaluation, phrased to follow the name of the thing being evaluated. */
		FString Blocker;

		TOptional<FValueRange> EvaluateStackInput(const FModuleContext& Context, FName InputName);
		TOptional<FValueRange> EvaluateInputPin(const UEdGraphPin& InputPin, const FGraphFrame* Frame);
		/** The pins a static switch reads for one of its outputs, or for all of them when no output is given, narrowed to the selected option when the switch value can be read. */
		void GetStaticSwitchInputPins(const UNiagaraNodeStaticSwitch& SwitchNode, const UEdGraphPin* OutputPin, const FGraphFrame& Frame, TArray<UEdGraphPin*>& OutPins);
		/** The pins a static switch, select or if node picks the value of an output from. Returns false for any other node. */
		bool GetChoicePins(const UEdGraphPin& OutputPin, const FGraphFrame& Frame, TArray<UEdGraphPin*>& OutPins);

		TOptional<FValueRange> Block(FString Reason);

	private:
		TOptional<FValueRange> EvaluateOutputPin(const UEdGraphPin& OutputPin, const FGraphFrame& Frame);
		TOptional<FValueRange> EvaluateFunctionOutput(const FGraphFrame& Frame, FName OutputName);
		TOptional<FValueRange> EvaluateOp(const UNiagaraNodeOp& OpNode, const FGraphFrame& Frame);
		TOptional<FValueRange> EvaluateHull(TConstArrayView<UEdGraphPin*> Pins, const FGraphFrame& Frame);
		TOptional<FInputValue> ReadSwitchValue(const FGraphFrame& Frame, FName SwitchName);
		/** Finds the data interface object behind a pin, following it out of the graph to where the stack sets it. */
		const UNiagaraDataInterface* ResolveDataInterface(const UEdGraphPin& InputPin, const FGraphFrame* Frame);

		int32 Depth = 0;
	};

	TOptional<FValueRange> FValueRangeEvaluator::Block(FString Reason)
	{
		if (Blocker.IsEmpty())
		{
			Blocker = MoveTemp(Reason);
		}
		return TOptional<FValueRange>();
	}

	TOptional<FValueRange> FValueRangeEvaluator::EvaluateStackInput(const FModuleContext& Context, FName InputName)
	{
		const FInputValue Value = ReadInput(Context, InputName);
		if (Value.Status == EInputStatus::Value)
		{
			return FValueRange(Value.bIsFloat ? Value.FloatValue : float(Value.IntValue));
		}
		if (!Value.LinkedParameter.IsNone() && Context.Scope != nullptr)
		{
			const TOptional<FValueRange> ParameterRange = ResolveParameter(*Context.Scope, Value.LinkedParameter);
			return ParameterRange.IsSet() ? ParameterRange : Block(Value.Detail);
		}
		if (Value.DynamicInput == nullptr || Value.DynamicInput->FunctionScript == nullptr)
		{
			return Block(Value.Detail);
		}

		FGraphFrame Frame;
		Frame.Context = Context;
		Frame.Context.Node = Value.DynamicInput;
		// Evaluated with its own blocker so that what stopped it can be reported against the dynamic input.
		FValueRangeEvaluator DynamicInputEvaluator;
		DynamicInputEvaluator.Depth = Depth;
		const TOptional<FValueRange> Range = DynamicInputEvaluator.EvaluateFunctionOutput(Frame, NAME_None);
		if (!Range.IsSet())
		{
			// The stock dynamic inputs that pick between two values are known by name in case their graphs cannot be walked.
			const FString DynamicInputPath = GetModulePath(*Value.DynamicInput);
			const bool bRange = DynamicInputPath == UniformRangedFloatPath || DynamicInputPath == RandomRangeFloatPath;
			if (bRange || DynamicInputPath == UniformAOrBFloatPath)
			{
				FValueRangeEvaluator EndEvaluator;
				EndEvaluator.Depth = Depth;
				const TOptional<FValueRange> First = EndEvaluator.EvaluateStackInput(Frame.Context, bRange ? FName("Minimum") : FName("A"));
				const TOptional<FValueRange> Second = EndEvaluator.EvaluateStackInput(Frame.Context, bRange ? FName("Maximum") : FName("B"));
				if (First.IsSet() && Second.IsSet())
				{
					return FValueRange::Hull(First.GetValue(), Second.GetValue());
				}
			}
		}
		return Range.IsSet() ? Range : Block(FString::Printf(TEXT("%s, which %s"), *Value.Detail, *DynamicInputEvaluator.Blocker));
	}

	TOptional<FValueRange> FValueRangeEvaluator::EvaluateInputPin(const UEdGraphPin& InputPin, const FGraphFrame* Frame)
	{
		if (InputPin.LinkedTo.Num() == 0)
		{
			// Pins of functions that work on any numeric type have no concrete type to read the default through.
			if (UEdGraphSchema_Niagara::PinToTypeDefinition(&InputPin) == FNiagaraTypeDefinition::GetGenericNumericDef() && FCString::IsNumeric(*InputPin.DefaultValue))
			{
				return FValueRange(FCString::Atof(*InputPin.DefaultValue));
			}
			FInputValue Value;
			SetValueFromVariable(UEdGraphSchema_Niagara::PinToNiagaraVariable(&InputPin, true), Value);
			if (Value.Status != EInputStatus::Value)
			{
				return Block(FString::Printf(TEXT("has pin '%s' that %s"), *InputPin.PinName.ToString(), *Value.Detail));
			}
			return FValueRange(Value.bIsFloat ? Value.FloatValue : float(Value.IntValue));
		}
		if (Frame == nullptr)
		{
			return Block(FString::Printf(TEXT("has pin '%s' that is %s"), *InputPin.PinName.ToString(), *DescribeLink(InputPin)));
		}

		// Graphs can be nested and, when broken, cyclic.
		const int32 MaxDepth = 256;
		if (Depth >= MaxDepth)
		{
			return Block(TEXT("is too deeply nested to evaluate"));
		}
		++Depth;
		const TOptional<FValueRange> Range = EvaluateOutputPin(*InputPin.LinkedTo[0], *Frame);
		--Depth;
		if (Range.IsSet() && (!FMath::IsFinite(Range->Min) || !FMath::IsFinite(Range->Max)))
		{
			return Block(TEXT("evaluates to a value that is not finite"));
		}
		return Range;
	}

	TOptional<FValueRange> FValueRangeEvaluator::EvaluateHull(TConstArrayView<UEdGraphPin*> Pins, const FGraphFrame& Frame)
	{
		TOptional<FValueRange> Hull;
		for (const UEdGraphPin* Pin : Pins)
		{
			const TOptional<FValueRange> Range = EvaluateInputPin(*Pin, &Frame);
			if (!Range.IsSet())
			{
				return TOptional<FValueRange>();
			}
			Hull = Hull.IsSet() ? FValueRange::Hull(Hull.GetValue(), Range.GetValue()) : Range.GetValue();
		}
		return Hull.IsSet() ? Hull : Block(TEXT("has a node with no inputs to choose from"));
	}

	TOptional<FValueRange> FValueRangeEvaluator::EvaluateFunctionOutput(const FGraphFrame& Frame, FName OutputName)
	{
		const UNiagaraGraph* Graph = Frame.Context.Node->GetCalledGraph();
		if (Graph == nullptr)
		{
			return Block(FString::Printf(TEXT("calls %s whose graph is missing"), *Frame.Context.Node->GetFunctionName()));
		}
		TArray<UNiagaraNodeOutput*> OutputNodes;
		Graph->FindOutputNodes(OutputNodes);
		if (OutputNodes.Num() != 1)
		{
			return Block(FString::Printf(TEXT("calls %s which has %d output nodes"), *Frame.Context.Node->GetFunctionName(), OutputNodes.Num()));
		}

		FPinCollectorArray InputPins;
		OutputNodes[0]->GetInputPins(InputPins);
		InputPins.RemoveAll([](const UEdGraphPin* Pin) { return Pin->bOrphanedPin || UNiagaraNodeWithDynamicPins::IsAddPin(Pin) || UEdGraphSchema_Niagara::PinToTypeDefinition(Pin) == FNiagaraTypeDefinition::GetParameterMapDef(); });
		const UEdGraphPin* ResultPin = nullptr;
		for (const UEdGraphPin* Pin : InputPins)
		{
			if (Pin->PinName == OutputName)
			{
				ResultPin = Pin;
			}
		}
		if (ResultPin == nullptr && InputPins.Num() == 1)
		{
			ResultPin = InputPins[0];
		}
		if (ResultPin == nullptr)
		{
			return Block(FString::Printf(TEXT("calls %s whose output '%s' was not found"), *Frame.Context.Node->GetFunctionName(), *OutputName.ToString()));
		}
		return EvaluateInputPin(*ResultPin, &Frame);
	}

	const UNiagaraDataInterface* FValueRangeEvaluator::ResolveDataInterface(const UEdGraphPin& InputPin, const FGraphFrame* Frame)
	{
		const int32 MaxLinks = 32;
		const UEdGraphPin* Pin = &InputPin;
		for (int32 LinkIndex = 0; LinkIndex < MaxLinks && Pin != nullptr && Pin->LinkedTo.Num() > 0; ++LinkIndex)
		{
			const UEdGraphPin* LinkedPin = Pin->LinkedTo[0]; //-V767 The loop counts the links followed, and an input pin has one link at most.
			const UEdGraphNode* Node = LinkedPin->GetOwningNode();
			Pin = nullptr;
			if (const UNiagaraNodeInput* InputNode = Cast<const UNiagaraNodeInput>(Node))
			{
				// What the caller passes in replaces the default held by the input node.
				const UEdGraphPin* CallerPin = Frame != nullptr && InputNode->Usage == ENiagaraInputNodeUsage::Parameter ? Frame->Context.Node->FindPin(InputNode->Input.GetName(), EGPD_Input) : nullptr;
				if (CallerPin != nullptr && CallerPin->LinkedTo.Num() > 0)
				{
					Pin = CallerPin;
					Frame = Frame->Caller;
				}
				else if (const UNiagaraDataInterface* DataInterface = InputNode->GetDataInterface())
				{
					return DataInterface;
				}
			}
			else if (const UNiagaraNodeReroute* RerouteNode = Cast<const UNiagaraNodeReroute>(Node))
			{
				Pin = RerouteNode->GetInputPin(0);
			}
			else if (Cast<const UNiagaraNodeParameterMapGet>(Node) && Frame != nullptr && Frame->Caller == nullptr)
			{
				// An input of a module or dynamic input is set by the stack, or else falls back to the default in its own graph.
				UNiagaraNodeFunctionCall& StackNode = *Frame->Context.Node;
				const FNiagaraParameterHandle AliasedHandle = FNiagaraParameterHandle::CreateAliasedModuleParameterHandle(FNiagaraParameterHandle(LinkedPin->PinName), &StackNode);
				Pin = FNiagaraStackGraphUtilities::GetStackFunctionInputOverridePin(StackNode, AliasedHandle);
				if (Pin == nullptr)
				{
					Pin = StackNode.FindParameterMapDefaultValuePin(LinkedPin->PinName, Frame->Context.OwningScript ? Frame->Context.OwningScript->GetUsage() : ENiagaraScriptUsage::Module, FCompileConstantResolver());
				}
				Frame = nullptr;
			}
		}
		return nullptr;
	}

	TOptional<FInputValue> FValueRangeEvaluator::ReadSwitchValue(const FGraphFrame& Frame, FName SwitchName)
	{
		if (Frame.Caller != nullptr)
		{
			// A function can take a switch value straight from a switch in the graph that calls it.
			for (const FNiagaraPropagatedVariable& Propagated : Frame.Context.Node->PropagatedStaticSwitchParameters)
			{
				if (Propagated.SwitchParameter.GetName() == SwitchName)
				{
					return ReadSwitchValue(*Frame.Caller, Propagated.ToVariable().GetName());
				}
			}
		}
		const FInputValue Value = ReadInput(Frame.Context, SwitchName);
		return Value.Status == EInputStatus::Value ? TOptional<FInputValue>(Value) : TOptional<FInputValue>();
	}

	void FValueRangeEvaluator::GetStaticSwitchInputPins(const UNiagaraNodeStaticSwitch& SwitchNode, const UEdGraphPin* OutputPin, const FGraphFrame& Frame, TArray<UEdGraphPin*>& OutPins)
	{
		FPinCollectorArray InputPins;
		SwitchNode.GetInputPins(InputPins);
		if (SwitchNode.IsSetByPin() && InputPins.Num() > 0)
		{
			InputPins.Pop();
		}
		FPinCollectorArray OutputPins;
		SwitchNode.GetOutputPins(OutputPins);
		OutputPins.RemoveAll([](const UEdGraphPin* Pin) { return UNiagaraNodeWithDynamicPins::IsAddPin(Pin); });

		// The inputs are laid out as one block per option, each holding a pin per output.
		const int32 NumOutputs = OutputPins.Num();
		const int32 NumOptions = NumOutputs > 0 ? InputPins.Num() / NumOutputs : 0;
		const int32 OutputIndex = OutputPin ? OutputPins.IndexOfByKey(OutputPin) : INDEX_NONE;
		if (NumOptions == 0 || NumOptions * NumOutputs != InputPins.Num() || (OutputPin != nullptr && OutputIndex == INDEX_NONE))
		{
			OutPins.Append(InputPins);
			return;
		}

		int32 SelectedOption = INDEX_NONE;
		const TOptional<FInputValue> SwitchValue = SwitchNode.IsSetByCompiler() || SwitchNode.IsSetByPin() ? TOptional<FInputValue>() : ReadSwitchValue(Frame, SwitchNode.InputParameterName);
		if (SwitchValue.IsSet())
		{
			const FStaticSwitchTypeData& TypeData = SwitchNode.SwitchTypeData;
			if (TypeData.SwitchType == ENiagaraStaticSwitchType::Bool && NumOptions == 2)
			{
				SelectedOption = SwitchValue->IntValue != 0 ? 0 : 1;
			}
			else if (TypeData.SwitchType == ENiagaraStaticSwitchType::Integer)
			{
				SelectedOption = FMath::Clamp(SwitchValue->IntValue, 0, NumOptions - 1);
			}
			else if (TypeData.SwitchType == ENiagaraStaticSwitchType::Enum && TypeData.Enum != nullptr && TypeData.Enum->NumEnums() - 1 == NumOptions)
			{
				// Only trusted when every enum entry has an option, as hidden entries shift the options.
				SelectedOption = TypeData.Enum->GetIndexByValue(SwitchValue->IntValue);
			}
		}

		for (int32 OptionIndex = 0; OptionIndex < NumOptions; ++OptionIndex)
		{
			if (SelectedOption != INDEX_NONE && SelectedOption != OptionIndex)
			{
				continue;
			}
			for (int32 Index = 0; Index < NumOutputs; ++Index)
			{
				if (OutputIndex == INDEX_NONE || OutputIndex == Index)
				{
					OutPins.Add(InputPins[OptionIndex * NumOutputs + Index]);
				}
			}
		}
	}

	bool FValueRangeEvaluator::GetChoicePins(const UEdGraphPin& OutputPin, const FGraphFrame& Frame, TArray<UEdGraphPin*>& OutPins)
	{
		const UEdGraphNode* Node = OutputPin.GetOwningNode();
		if (const UNiagaraNodeStaticSwitch* SwitchNode = Cast<const UNiagaraNodeStaticSwitch>(Node))
		{
			GetStaticSwitchInputPins(*SwitchNode, &OutputPin, Frame, OutPins);
			return true;
		}
		if (const UNiagaraNodeSelect* SelectNode = Cast<const UNiagaraNodeSelect>(Node))
		{
			const int32 OutputIndex = SelectNode->OutputVarGuids.Find(OutputPin.PersistentGuid);
			if (OutputIndex != INDEX_NONE)
			{
				OutPins.Append(SelectNode->GetOptionPins(OutputIndex));
			}
			return true;
		}
		if (const UNiagaraNodeIf* IfNode = Cast<const UNiagaraNodeIf>(Node))
		{
			for (const FPinGuidsForPath& PathGuids : IfNode->PathAssociatedPinGuids)
			{
				UEdGraphPin* TruePin = IfNode->GetPinByPersistentGuid(PathGuids.InputTruePinGuid);
				UEdGraphPin* FalsePin = IfNode->GetPinByPersistentGuid(PathGuids.InputFalsePinGuid);
				if (PathGuids.OutputPinGuid == OutputPin.PersistentGuid && TruePin != nullptr && FalsePin != nullptr)
				{
					OutPins.Add(TruePin);
					OutPins.Add(FalsePin);
				}
			}
			return true;
		}
		return false;
	}

	/**
	 * Whether a pin carries an integer, unset when that cannot be told.
	 * The pins of an op that works on any numeric type take their type from what is wired into them.
	 */
	TOptional<bool> IsIntegerPin(const UEdGraphPin& Pin, int32 Depth = 0)
	{
		const FNiagaraTypeDefinition Type = UEdGraphSchema_Niagara::PinToTypeDefinition(&Pin);
		if (Type != FNiagaraTypeDefinition::GetGenericNumericDef())
		{
			return Type == FNiagaraTypeDefinition::GetIntDef();
		}

		const int32 MaxDepth = 16;
		if (Depth >= MaxDepth)
		{
			return TOptional<bool>();
		}
		if (Pin.Direction == EGPD_Input)
		{
			return Pin.LinkedTo.Num() > 0 ? IsIntegerPin(*Pin.LinkedTo[0], Depth + 1) : TOptional<bool>();
		}

		const UNiagaraNodeOp* OpNode = Cast<const UNiagaraNodeOp>(Pin.GetOwningNode());
		if (OpNode == nullptr)
		{
			return TOptional<bool>();
		}
		FPinCollectorArray InputPins;
		OpNode->GetInputPins(InputPins);
		TOptional<bool> bInteger;
		for (const UEdGraphPin* InputPin : InputPins)
		{
			const TOptional<bool> bInputInteger = IsIntegerPin(*InputPin, Depth + 1);
			if (bInputInteger.IsSet() && !bInputInteger.GetValue())
			{
				return false;
			}
			bInteger = bInputInteger.IsSet() ? bInputInteger : bInteger;
		}
		return bInteger;
	}

	TOptional<FValueRange> FValueRangeEvaluator::EvaluateOp(const UNiagaraNodeOp& OpNode, const FGraphFrame& Frame)
	{
		const FString OpName = OpNode.OpName.ToString();
		auto IsOp = [&OpName](const TCHAR* Name) { return OpName == Name; };

		// Ops whose result is bounded whatever goes in.
		if (IsOp(TEXT("Numeric::Step")) || OpName.StartsWith(TEXT("Numeric::Cmp")) || OpName.StartsWith(TEXT("Boolean::Logic")) || IsOp(TEXT("Integer::EnumEq")) || IsOp(TEXT("Integer::EnumNEq")))
		{
			return FValueRange(0.0f, 1.0f);
		}
		if (OpName.StartsWith(TEXT("Numeric::Sine")) || OpName.StartsWith(TEXT("Numeric::Cosine")) || IsOp(TEXT("Numeric::Sign")))
		{
			return FValueRange(-1.0f, 1.0f);
		}

		FPinCollectorArray InputPins;
		OpNode.GetInputPins(InputPins);
		InputPins.RemoveAll([](const UEdGraphPin* Pin) { return Pin->bOrphanedPin || UNiagaraNodeWithDynamicPins::IsAddPin(Pin); });

		if (IsOp(TEXT("Numeric::Frac")))
		{
			// The VM takes the fraction by truncating toward zero, so it is negative for a negative value.
			FValueRangeEvaluator ValueEvaluator;
			ValueEvaluator.Depth = Depth;
			const TOptional<FValueRange> Value = InputPins.Num() == 1 ? ValueEvaluator.EvaluateInputPin(*InputPins[0], &Frame) : TOptional<FValueRange>();
			return FValueRange(Value.IsSet() && Value->Min >= 0.0f ? 0.0f : -1.0f, 1.0f);
		}

		// An op of integers gives an integer, and one with a float among its inputs gives a float.
		bool bAnyIntegerInput = false;
		bool bAnyOtherInput = false;
		for (const UEdGraphPin* Pin : InputPins)
		{
			const TOptional<bool> bInteger = IsIntegerPin(*Pin);
			bAnyIntegerInput |= bInteger.IsSet() && bInteger.GetValue();
			bAnyOtherInput |= bInteger.IsSet() && !bInteger.GetValue();
		}
		const bool bIntegerOp = bAnyIntegerInput && !bAnyOtherInput;

		if (IsOp(TEXT("Integer::BitAnd")))
		{
			// Masking with a value that is not negative keeps the result within it, whatever is being masked.
			TOptional<float> Limit;
			for (const UEdGraphPin* Pin : InputPins)
			{
				FValueRangeEvaluator MaskEvaluator;
				MaskEvaluator.Depth = Depth;
				const TOptional<FValueRange> Mask = MaskEvaluator.EvaluateInputPin(*Pin, &Frame);
				if (Mask.IsSet() && Mask->Min >= 0.0f)
				{
					Limit = FMath::Min(Limit.Get(Mask->Max), Mask->Max);
				}
			}
			return Limit.IsSet() ? TOptional<FValueRange>(FValueRange(0.0f, Limit.GetValue())) : Block(TEXT("uses a bitwise AND with no mask that could be read"));
		}

		const bool bRandom = IsOp(TEXT("Numeric::Rand")) || IsOp(TEXT("Numeric::Rand Float")) || IsOp(TEXT("Numeric::Rand Integer")) || IsOp(TEXT("Numeric::SeededRand")) || IsOp(TEXT("Numeric::SeededRand Float")) || IsOp(TEXT("Numeric::SeededRand Integer"));
		if (bRandom && InputPins.Num() > 0)
		{
			// The seeds that follow the first input do not change the range.
			InputPins.SetNum(1);
		}

		TArray<FValueRange, TInlineAllocator<4>> In;
		for (const UEdGraphPin* Pin : InputPins)
		{
			const TOptional<FValueRange> Range = EvaluateInputPin(*Pin, &Frame);
			if (!Range.IsSet())
			{
				return TOptional<FValueRange>();
			}
			In.Add(Range.GetValue());
		}

		auto Multiply = [](const FValueRange& A, const FValueRange& B) { return FValueRange::Hull({ A.Min * B.Min, A.Min * B.Max, A.Max * B.Min, A.Max * B.Max }); };
		auto Monotonic = [&In](float (*Function)(float)) { return FValueRange(Function(In[0].Min), Function(In[0].Max)); };

		if (bRandom && In.Num() == 1)
		{
			return FValueRange::Hull(FValueRange(0.0f), In[0]);
		}
		if (IsOp(TEXT("Numeric::Add")) && In.Num() >= 1)
		{
			FValueRange Sum = In[0];
			for (int32 Index = 1; Index < In.Num(); ++Index)
			{
				Sum = FValueRange(Sum.Min + In[Index].Min, Sum.Max + In[Index].Max);
			}
			return Sum;
		}
		if (IsOp(TEXT("Numeric::Subtract")) && In.Num() >= 1)
		{
			FValueRange Difference = In[0];
			for (int32 Index = 1; Index < In.Num(); ++Index)
			{
				Difference = FValueRange(Difference.Min - In[Index].Max, Difference.Max - In[Index].Min);
			}
			return Difference;
		}
		if (IsOp(TEXT("Numeric::Mul")) && In.Num() >= 1)
		{
			FValueRange Product = In[0];
			for (int32 Index = 1; Index < In.Num(); ++Index)
			{
				Product = Multiply(Product, In[Index]);
			}
			return Product;
		}
		if (IsOp(TEXT("Numeric::Div")) && In.Num() >= 1)
		{
			FValueRange Quotient = In[0];
			for (int32 Index = 1; Index < In.Num(); ++Index)
			{
				if (In[Index].ContainsZero())
				{
					return Block(TEXT("divides by a value that can be zero"));
				}
				Quotient = Multiply(Quotient, FValueRange(1.0f / In[Index].Min, 1.0f / In[Index].Max));
			}
			// Integers divide by truncating toward zero, which keeps the order of the quotients.
			return bIntegerOp ? FValueRange(FMath::TruncToFloat(Quotient.Min), FMath::TruncToFloat(Quotient.Max)) : Quotient;
		}
		if (IsOp(TEXT("Numeric::Madd")) && In.Num() == 3)
		{
			const FValueRange Product = Multiply(In[0], In[1]);
			return FValueRange(Product.Min + In[2].Min, Product.Max + In[2].Max);
		}
		if (IsOp(TEXT("Numeric::Lerp")) && In.Num() == 3)
		{
			// With the alpha inside 0 to 1 the result stays between the ends, otherwise A + (B - A) * Alpha has to be bounded term by term.
			if (In[2].Min >= 0.0f && In[2].Max <= 1.0f)
			{
				return FValueRange::Hull(In[0], In[1]);
			}
			const FValueRange Offset = Multiply(FValueRange(In[1].Min - In[0].Max, In[1].Max - In[0].Min), In[2]);
			return FValueRange(In[0].Min + Offset.Min, In[0].Max + Offset.Max);
		}
		if ((IsOp(TEXT("Numeric::Min")) || IsOp(TEXT("Numeric::Max"))) && In.Num() >= 1)
		{
			const bool bMax = IsOp(TEXT("Numeric::Max"));
			FValueRange Result = In[0];
			for (int32 Index = 1; Index < In.Num(); ++Index)
			{
				Result = bMax ? FValueRange(FMath::Max(Result.Min, In[Index].Min), FMath::Max(Result.Max, In[Index].Max)) : FValueRange(FMath::Min(Result.Min, In[Index].Min), FMath::Min(Result.Max, In[Index].Max));
			}
			return Result;
		}
		if (IsOp(TEXT("Numeric::Clamp")) && In.Num() == 3)
		{
			return FValueRange(FMath::Max(FMath::Min(In[0].Min, In[2].Min), In[1].Min), FMath::Min(FMath::Max(In[0].Max, In[1].Max), In[2].Max));
		}
		if (IsOp(TEXT("Numeric::Pow")) && In.Num() == 2 && (In[0].Min > 0.0f || (In[0].Min >= 0.0f && In[1].Min >= 0.0f)))
		{
			// With a base that is not negative the power is monotonic in each input, so the extremes are at the corners.
			return FValueRange::Hull({ FMath::Pow(In[0].Min, In[1].Min), FMath::Pow(In[0].Min, In[1].Max), FMath::Pow(In[0].Max, In[1].Min), FMath::Pow(In[0].Max, In[1].Max) });
		}
		if ((IsOp(TEXT("Numeric::FMod")) || IsOp(TEXT("Numeric::FModFast"))) && In.Num() == 2)
		{
			const float Limit = FMath::Max(FMath::Abs(In[1].Min), FMath::Abs(In[1].Max));
			return FValueRange(In[0].Min >= 0.0f ? 0.0f : -Limit, In[0].Max <= 0.0f ? 0.0f : FMath::Min(Limit, In[0].Max));
		}
		if (In.Num() == 1)
		{
			if (IsOp(TEXT("Numeric::OneMinus")))
			{
				return FValueRange(1.0f - In[0].Max, 1.0f - In[0].Min);
			}
			if (IsOp(TEXT("Numeric::Negate")))
			{
				return FValueRange(-In[0].Max, -In[0].Min);
			}
			if (IsOp(TEXT("Numeric::Abs")))
			{
				const float Smallest = In[0].ContainsZero() ? 0.0f : FMath::Min(FMath::Abs(In[0].Min), FMath::Abs(In[0].Max));
				return FValueRange(Smallest, FMath::Max(FMath::Abs(In[0].Min), FMath::Abs(In[0].Max)));
			}
			if ((IsOp(TEXT("Numeric::Rcp")) || IsOp(TEXT("Numeric::RcpFast"))) && !In[0].ContainsZero())
			{
				return FValueRange(1.0f / In[0].Min, 1.0f / In[0].Max);
			}
			if (IsOp(TEXT("Numeric::Sqrt")) && In[0].Min >= 0.0f)
			{
				return Monotonic([](float Value) { return FMath::Sqrt(Value); });
			}
			if (IsOp(TEXT("Numeric::Ceil")))
			{
				return Monotonic([](float Value) { return FMath::CeilToFloat(Value); });
			}
			if (IsOp(TEXT("Numeric::Floor")))
			{
				return Monotonic([](float Value) { return FMath::FloorToFloat(Value); });
			}
			if (IsOp(TEXT("Numeric::Round")))
			{
				return Monotonic([](float Value) { return FMath::RoundToFloat(Value); });
			}
			if (IsOp(TEXT("Numeric::Trunc")))
			{
				return Monotonic([](float Value) { return FMath::TruncToFloat(Value); });
			}
			if (IsOp(TEXT("Numeric::Exp")))
			{
				return Monotonic([](float Value) { return FMath::Exp(Value); });
			}
			if (IsOp(TEXT("Numeric::Exp2")))
			{
				return Monotonic([](float Value) { return FMath::Exp2(Value); });
			}
		}
		return Block(FString::Printf(TEXT("uses the %s operation in a way that cannot be bounded"), *OpName));
	}

	TOptional<FValueRange> FValueRangeEvaluator::EvaluateOutputPin(const UEdGraphPin& OutputPin, const FGraphFrame& Frame)
	{
		const UEdGraphNode* Node = OutputPin.GetOwningNode();
		if (const UNiagaraNodeReroute* RerouteNode = Cast<const UNiagaraNodeReroute>(Node))
		{
			const UEdGraphPin* InputPin = RerouteNode->GetInputPin(0);
			return InputPin ? EvaluateInputPin(*InputPin, &Frame) : Block(TEXT("has a reroute node with no input"));
		}
		if (Cast<const UNiagaraNodeParameterMapGet>(Node))
		{
			const FString ParameterName = OutputPin.PinName.ToString();
			const TCHAR* ModulePrefix = TEXT("Module.");
			if (Frame.Caller == nullptr && ParameterName.StartsWith(ModulePrefix, ESearchCase::CaseSensitive))
			{
				return EvaluateStackInput(Frame.Context, FName(*ParameterName.RightChop(FCString::Strlen(ModulePrefix))));
			}
			const TOptional<FValueRange> ParameterRange = Frame.Context.Scope ? ResolveParameter(*Frame.Context.Scope, OutputPin.PinName) : TOptional<FValueRange>();
			return ParameterRange.IsSet() ? ParameterRange : Block(FString::Printf(TEXT("reads parameter %s"), *ParameterName));
		}
		if (const UNiagaraNodeInput* InputNode = Cast<const UNiagaraNodeInput>(Node))
		{
			const UEdGraphPin* CallPin = InputNode->Usage == ENiagaraInputNodeUsage::Parameter ? Frame.Context.Node->FindPin(InputNode->Input.GetName(), EGPD_Input) : nullptr;
			if (CallPin == nullptr)
			{
				return Block(FString::Printf(TEXT("reads input %s"), *InputNode->Input.GetName().ToString()));
			}
			return EvaluateInputPin(*CallPin, Frame.Caller);
		}
		if (const UNiagaraNodeOp* OpNode = Cast<const UNiagaraNodeOp>(Node))
		{
			return EvaluateOp(*OpNode, Frame);
		}
		TArray<UEdGraphPin*> ChoicePins;
		if (GetChoicePins(OutputPin, Frame, ChoicePins))
		{
			return EvaluateHull(ChoicePins, Frame);
		}
		if (const UNiagaraNodeConvert* ConvertNode = Cast<const UNiagaraNodeConvert>(Node))
		{
			FPinCollectorArray InputPins;
			ConvertNode->GetInputPins(InputPins);
			FPinCollectorArray OutputPins;
			ConvertNode->GetOutputPins(OutputPins);
			InputPins.RemoveAll([](const UEdGraphPin* Pin) { return Pin->bOrphanedPin || UNiagaraNodeWithDynamicPins::IsAddPin(Pin); });
			OutputPins.RemoveAll([](const UEdGraphPin* Pin) { return Pin->bOrphanedPin || UNiagaraNodeWithDynamicPins::IsAddPin(Pin); });
			if (InputPins.Num() == 1 && OutputPins.Num() == 1)
			{
				TOptional<FValueRange> Converted = EvaluateInputPin(*InputPins[0], &Frame);
				if (Converted.IsSet() && UEdGraphSchema_Niagara::PinToTypeDefinition(OutputPins[0]) == FNiagaraTypeDefinition::GetIntDef())
				{
					// Converting to an integer drops the fraction, in either direction depending on the sign.
					Converted = FValueRange(FMath::FloorToFloat(Converted->Min), FMath::CeilToFloat(Converted->Max));
				}
				return Converted;
			}
			return Block(TEXT("converts between types with more than one component"));
		}
		if (const UNiagaraNodeFunctionCall* FunctionNode = Cast<const UNiagaraNodeFunctionCall>(Node))
		{
			if (FunctionNode->FunctionScript == nullptr)
			{
				// A value read out of a curve or an array of floats is one of the values that it holds.
				FPinCollectorArray InputPins;
				FunctionNode->GetInputPins(InputPins);
				const UNiagaraDataInterface* DataInterface = InputPins.Num() > 0 ? ResolveDataInterface(*InputPins[0], &Frame) : nullptr;
				const FName FunctionName = FunctionNode->Signature.Name;
				// Only the lookup table keeps a sample within the keys, the curve itself can extrapolate past them.
				if (const UNiagaraDataInterfaceCurve* CurveInterface = Cast<const UNiagaraDataInterfaceCurve>(DataInterface); CurveInterface && CurveInterface->bUseLUT && FunctionName == FName("SampleCurve") && CurveInterface->Curve.GetNumKeys() > 0)
				{
					FValueRange CurveRange;
					CurveInterface->Curve.GetValueRange(CurveRange.Min, CurveRange.Max);
					return CurveRange;
				}
				if (const UNiagaraDataInterfaceArrayFloat* ArrayInterface = Cast<const UNiagaraDataInterfaceArrayFloat>(DataInterface); ArrayInterface && FunctionName == FName("Get") && ArrayInterface->FloatData.Num() > 0)
				{
					// Reading past the end gives the default value of zero.
					return FValueRange::Hull(FValueRange(0.0f), FValueRange(FMath::Min(ArrayInterface->FloatData), FMath::Max(ArrayInterface->FloatData)));
				}
				return Block(FString::Printf(TEXT("calls the function %s"), *FunctionNode->GetFunctionName()));
			}
			FGraphFrame FunctionFrame;
			FunctionFrame.Context = Frame.Context;
			FunctionFrame.Context.Node = const_cast<UNiagaraNodeFunctionCall*>(FunctionNode);
			FunctionFrame.Caller = &Frame;
			return EvaluateFunctionOutput(FunctionFrame, OutputPin.PinName);
		}
		return Block(FString::Printf(TEXT("uses a %s node"), *Node->GetClass()->GetName()));
	}

	/** Reads a float input as the largest value it can take. */
	TOptional<float> ReadMaxFloat(const FModuleContext& Context, FName InputName, FString& OutDetail)
	{
		FValueRangeEvaluator Evaluator;
		const TOptional<FValueRange> Range = Evaluator.EvaluateStackInput(Context, InputName);
		if (!Range.IsSet())
		{
			OutDetail = Evaluator.Blocker;
			return TOptional<float>();
		}
		return Range->Max;
	}

	/** The largest value a lightweight distribution can take, unset when it is bound to a parameter or an expression. */
	TOptional<float> GetMaxValue(const FNiagaraDistributionRangeFloat& Distribution)
	{
		return Distribution.IsConstant() || Distribution.IsRange() ? TOptional<float>(FMath::Max(Distribution.Min, Distribution.Max)) : TOptional<float>();
	}

	/** Whether the HLSL assigns to the parameter rather than only reading it. */
	bool HlslAssigns(const FString& Hlsl, const FString& ParameterName)
	{
		for (int32 Index = Hlsl.Find(ParameterName, ESearchCase::CaseSensitive); Index != INDEX_NONE; Index = Hlsl.Find(ParameterName, ESearchCase::CaseSensitive, ESearchDir::FromStart, Index + ParameterName.Len()))
		{
			int32 Next = Index + ParameterName.Len();
			while (Next < Hlsl.Len() && FChar::IsWhitespace(Hlsl[Next]))
			{
				++Next;
			}
			const bool bCompound = Next + 1 < Hlsl.Len() && FCString::Strchr(TEXT("+-*/%&|^"), Hlsl[Next]) != nullptr && Hlsl[Next + 1] == TEXT('=');
			const bool bShift = Next + 2 < Hlsl.Len() && (Hlsl[Next] == TEXT('<') || Hlsl[Next] == TEXT('>')) && Hlsl[Next + 1] == Hlsl[Next] && Hlsl[Next + 2] == TEXT('=');
			if (bCompound || bShift || (Next < Hlsl.Len() && Hlsl[Next] == TEXT('=') && (Next + 1 >= Hlsl.Len() || Hlsl[Next + 1] != TEXT('='))))
			{
				return true;
			}
		}
		return false;
	}

	bool GraphWritesParameter(const UNiagaraGraph* Graph, TConstArrayView<FName> ParameterNames, TSet<const UNiagaraGraph*>& VisitedGraphs)
	{
		if (Graph == nullptr || VisitedGraphs.Contains(Graph))
		{
			return false;
		}
		VisitedGraphs.Add(Graph);

		for (const UEdGraphNode* GraphNode : Graph->Nodes)
		{
			if (const UNiagaraNodeParameterMapSet* MapSetNode = Cast<const UNiagaraNodeParameterMapSet>(GraphNode))
			{
				for (const UEdGraphPin* Pin : MapSetNode->Pins)
				{
					if (Pin->Direction == EGPD_Input && ParameterNames.Contains(Pin->PinName))
					{
						return true;
					}
				}
			}
			else if (const UNiagaraNodeCustomHlsl* CustomHlslNode = Cast<const UNiagaraNodeCustomHlsl>(GraphNode))
			{
				for (FName ParameterName : ParameterNames)
				{
					if (HlslAssigns(CustomHlslNode->GetCustomHlsl(), ParameterName.ToString()))
					{
						return true;
					}
				}
			}
			else if (const UNiagaraNodeFunctionCall* FunctionCallNode = Cast<const UNiagaraNodeFunctionCall>(GraphNode))
			{
				if (GraphWritesParameter(FunctionCallNode->GetCalledGraph(), ParameterNames, VisitedGraphs))
				{
					return true;
				}
			}
		}
		return false;
	}

	bool ModuleWritesParameter(const UNiagaraNodeFunctionCall& ModuleNode, TConstArrayView<FName> ParameterNames)
	{
		TSet<const UNiagaraGraph*> VisitedGraphs;
		return GraphWritesParameter(ModuleNode.GetCalledGraph(), ParameterNames, VisitedGraphs);
	}

	bool ReportNotConstant(FNiagaraPlaybackTypeResult& Result, FName EmitterName, const UNiagaraNodeFunctionCall& ModuleNode, FName InputName, const FInputValue& Value)
	{
		if (Value.Status == EInputStatus::Value)
		{
			return false;
		}
		const ENiagaraPlaybackTypeReasonCode Code = Value.Status == EInputStatus::NotConstant ? ENiagaraPlaybackTypeReasonCode::InputNotConstant : ENiagaraPlaybackTypeReasonCode::InputUnreadable;
		AddReason(Result, Code, EmitterName, FString::Printf(TEXT("%s input '%s' %s."), *ModuleNode.GetFunctionName(), *InputName.ToString(), *Value.Detail));
		return true;
	}

	/** Reads when the loops of a stock Emitter State or System State module end. Only meaningful once the module is known to loop a finite number of times. */
	TOptional<FLoopTiming> ReadLoopTiming(FNiagaraPlaybackTypeResult& Result, const FModuleContext& Context, FName EmitterName, bool bMultipleLoops)
	{
		const FString ModuleName = Context.Node->GetFunctionName();
		auto ReportUnread = [&Result, &ModuleName, EmitterName](const TCHAR* InputName, const FString& Detail)
		{
			AddDurationIssue(Result, EmitterName, FString::Printf(TEXT("%s input '%s' %s."), *ModuleName, InputName, *Detail));
		};

		FString Detail;
		const TOptional<float> LoopDuration = ReadMaxFloat(Context, FName("Loop Duration"), Detail);
		if (!LoopDuration.IsSet())
		{
			ReportUnread(TEXT("Loop Duration"), Detail);
			return TOptional<FLoopTiming>();
		}

		int32 LoopCount = 1;
		if (bMultipleLoops)
		{
			const FInputValue LoopCountValue = ReadInput(Context, FName("Loop Count"));
			if (LoopCountValue.Status != EInputStatus::Value)
			{
				ReportUnread(TEXT("Loop Count"), LoopCountValue.Detail);
				return TOptional<FLoopTiming>();
			}
			LoopCount = LoopCountValue.IntValue;
		}

		const FInputValue UseLoopDelay = ReadInput(Context, FName("UseLoopDelay"));
		if (UseLoopDelay.Status != EInputStatus::Value)
		{
			ReportUnread(TEXT("UseLoopDelay"), UseLoopDelay.Detail);
			return TOptional<FLoopTiming>();
		}

		float LoopDelay = 0.0f;
		bool bDelayFirstLoopOnly = false;
		if (UseLoopDelay.IntValue != 0)
		{
			const TOptional<float> LoopDelayValue = ReadMaxFloat(Context, FName("Loop Delay"), Detail);
			if (!LoopDelayValue.IsSet())
			{
				ReportUnread(TEXT("Loop Delay"), Detail);
				return TOptional<FLoopTiming>();
			}
			LoopDelay = LoopDelayValue.GetValue();

			if (bMultipleLoops)
			{
				const FInputValue DelayFirstLoopOnly = ReadInput(Context, FName("Delay First Loop Only"));
				if (DelayFirstLoopOnly.Status != EInputStatus::Value)
				{
					ReportUnread(TEXT("Delay First Loop Only"), DelayFirstLoopOnly.Detail);
					return TOptional<FLoopTiming>();
				}
				bDelayFirstLoopOnly = DelayFirstLoopOnly.IntValue != 0;
			}
		}
		return MakeLoopTiming(LoopCount, LoopDuration.GetValue(), LoopDelay, bDelayFirstLoopOnly);
	}

	/** Reads when the loops of lightweight emitter state or resolved system state end. */
	template<typename TStateData>
	TOptional<FLoopTiming> GetLoopTiming(FNiagaraPlaybackTypeResult& Result, const TStateData& StateData, FName EmitterName, float MinLoopDuration = 0.0f)
	{
		const TOptional<float> LoopDuration = GetMaxValue(StateData.LoopDuration);
		const TOptional<float> LoopDelay = StateData.bLoopDelayEnabled ? GetMaxValue(StateData.LoopDelay) : TOptional<float>(0.0f);
		if (!LoopDuration.IsSet() || !LoopDelay.IsSet())
		{
			AddDurationIssue(Result, EmitterName, TEXT("The loop duration or loop delay is bound to a parameter."));
			return TOptional<FLoopTiming>();
		}
		const bool bMultipleLoops = StateData.LoopBehavior == ENiagaraLoopBehavior::Multiple;
		return MakeLoopTiming(bMultipleLoops ? StateData.LoopCount : 1, LoopDuration.GetValue(), LoopDelay.GetValue(), bMultipleLoops && StateData.bDelayFirstLoopOnly, MinLoopDuration);
	}

	/** Classifies a stock Emitter State or System State module from its loop inputs. Both share the stateful loop enum (Infinite, Once, Multiple). */
	FClassification ClassifyStateModule(FNiagaraPlaybackTypeResult& Result, const FModuleContext& Context, FName EmitterName, bool bIsEmitter)
	{
		FClassification Classification;
		const UNiagaraNodeFunctionCall& Node = *Context.Node;

		const FName NAME_InactiveResponse("Inactive Response");
		const FInputValue InactiveResponse = ReadInput(Context, NAME_InactiveResponse);
		Classification.bInactiveResponseKill = IsKillResponse(InactiveResponse);
		// Continue leaves an inactive emitter waiting on the system. An input that cannot be read is taken as the module default, Complete, as older versions of the module do not have it.
		Classification.bInactiveResponseContinue = bIsEmitter && InactiveResponse.Status == EInputStatus::Value && InactiveResponse.EnumName.StartsWith(TEXT("Continue"));
		Classification.bWaitsForSystem = bIsEmitter && (InactiveResponse.Status == EInputStatus::NotConstant || Classification.bInactiveResponseContinue);

		if (bIsEmitter)
		{
			const FName NAME_LifeCycleMode("Life Cycle Mode");
			const FInputValue LifeCycleModeInput = ReadInput(Context, NAME_LifeCycleMode);
			Classification.LifeCycleMode = DescribeInput(LifeCycleModeInput);
			if (ReportNotConstant(Result, EmitterName, Node, NAME_LifeCycleMode, LifeCycleModeInput))
			{
				return Classification;
			}
			if (LifeCycleModeInput.EnumName == TEXT("System"))
			{
				Classification.bFollowsSystem = true;
				// The emitter takes the system's execution state as it is, so its own Inactive Response does not apply and its particles live on after the system's loops end.
				Classification.bInactiveResponseKill = false;
				return Classification;
			}
			if (LifeCycleModeInput.EnumName != TEXT("Self"))
			{
				AddReason(Result, ENiagaraPlaybackTypeReasonCode::InputUnreadable, EmitterName, FString::Printf(TEXT("%s has unknown Life Cycle Mode %d."), *Node.GetFunctionName(), LifeCycleModeInput.IntValue));
				return Classification;
			}

			// In Self mode the module only copies an internally driven system state change onto the emitter when Scalability Mode is Self, otherwise it only follows owner and scalability changes.
			const FInputValue ScalabilityMode = ReadInput(Context, FName("Scalability Mode"));
			Classification.bEndedBySystem = ScalabilityMode.Status == EInputStatus::Value && ScalabilityMode.EnumName == TEXT("Self");
		}

		const FName NAME_LoopBehavior("Loop Behavior");
		const FInputValue LoopBehaviorInput = ReadInput(Context, NAME_LoopBehavior);
		Classification.LoopBehavior = DescribeInput(LoopBehaviorInput);
		if (ReportNotConstant(Result, EmitterName, Node, NAME_LoopBehavior, LoopBehaviorInput))
		{
			return Classification;
		}

		const ENiagaraPlaybackTypeReasonCode FiniteCode = bIsEmitter ? ENiagaraPlaybackTypeReasonCode::EmitterFinite : ENiagaraPlaybackTypeReasonCode::SystemStateFinite;
		const ENiagaraPlaybackTypeReasonCode InfiniteCode = bIsEmitter ? ENiagaraPlaybackTypeReasonCode::EmitterInfiniteLoop : ENiagaraPlaybackTypeReasonCode::SystemStateInfinite;
		if (LoopBehaviorInput.EnumName == TEXT("Infinite"))
		{
			Classification.Class = ELifeCycleClass::Endless;
			AddReason(Result, InfiniteCode, EmitterName, FString::Printf(TEXT("%s loops forever."), *Node.GetFunctionName()));
		}
		else if (LoopBehaviorInput.EnumName == TEXT("Multiple"))
		{
			Classification.Class = ELifeCycleClass::Finite;
			AddReason(Result, FiniteCode, EmitterName, FString::Printf(TEXT("%s loops multiple times."), *Node.GetFunctionName()));
		}
		else if (LoopBehaviorInput.EnumName == TEXT("Once"))
		{
			const FName NAME_LoopDurationMode("Loop Duration Mode");
			const FInputValue LoopDurationMode = ReadInput(Context, NAME_LoopDurationMode);
			Classification.LoopDurationMode = DescribeInput(LoopDurationMode);
			if (LoopDurationMode.Status == EInputStatus::Unreadable && !bIsEmitter)
			{
				Classification.Class = ELifeCycleClass::Finite;
				AddReason(Result, FiniteCode, EmitterName, FString::Printf(TEXT("%s loops once."), *Node.GetFunctionName()));
			}
			else if (ReportNotConstant(Result, EmitterName, Node, NAME_LoopDurationMode, LoopDurationMode))
			{
				return Classification;
			}
			else if (LoopDurationMode.EnumName == TEXT("Infinite"))
			{
				Classification.Class = ELifeCycleClass::Endless;
				AddReason(Result, bIsEmitter ? ENiagaraPlaybackTypeReasonCode::EmitterInfiniteDuration : ENiagaraPlaybackTypeReasonCode::SystemStateInfinite, EmitterName, FString::Printf(TEXT("%s loops once with an infinite duration."), *Node.GetFunctionName()));
			}
			else if (LoopDurationMode.EnumName == TEXT("Fixed"))
			{
				Classification.Class = ELifeCycleClass::Finite;
				AddReason(Result, FiniteCode, EmitterName, FString::Printf(TEXT("%s loops once with a fixed duration."), *Node.GetFunctionName()));
			}
			else
			{
				AddReason(Result, ENiagaraPlaybackTypeReasonCode::InputUnreadable, EmitterName, FString::Printf(TEXT("%s has unknown Loop Duration Mode %d."), *Node.GetFunctionName(), LoopDurationMode.IntValue));
			}
		}
		else
		{
			AddReason(Result, ENiagaraPlaybackTypeReasonCode::InputUnreadable, EmitterName, FString::Printf(TEXT("%s has unknown Loop Behavior %d."), *Node.GetFunctionName(), LoopBehaviorInput.IntValue));
		}
		if (Classification.Class == ELifeCycleClass::Finite)
		{
			Classification.LoopTiming = ReadLoopTiming(Result, Context, EmitterName, LoopBehaviorInput.EnumName == TEXT("Multiple"));
		}
		return Classification;
	}

	FClassification ClassifyLegacyEmitterLifeCycle(FNiagaraPlaybackTypeResult& Result, const FModuleContext& Context, FName EmitterName)
	{
		FClassification Classification;
		const FName NAME_MaxLoopCount("MaxLoopCount");
		const FInputValue MaxLoopCount = ReadInput(Context, NAME_MaxLoopCount);
		Classification.LifeCycleMode = TEXT("LegacyEmitterLifeCycle");
		Classification.LoopBehavior = MaxLoopCount.Status == EInputStatus::Value ? FString::Printf(TEXT("MaxLoopCount=%d"), MaxLoopCount.IntValue) : DescribeInput(MaxLoopCount);
		if (MaxLoopCount.Status != EInputStatus::Value)
		{
			AddReason(Result, ENiagaraPlaybackTypeReasonCode::LegacyLoopCountNotConstant, EmitterName, FString::Printf(TEXT("%s input 'MaxLoopCount' %s."), *Context.Node->GetFunctionName(), *MaxLoopCount.Detail));
			return Classification;
		}
		if (MaxLoopCount.IntValue <= 0)
		{
			Classification.Class = ELifeCycleClass::Endless;
			AddReason(Result, ENiagaraPlaybackTypeReasonCode::EmitterInfiniteLoop, EmitterName, FString::Printf(TEXT("%s has MaxLoopCount %d which loops forever."), *Context.Node->GetFunctionName(), MaxLoopCount.IntValue));
		}
		else
		{
			Classification.Class = ELifeCycleClass::Finite;
			AddReason(Result, ENiagaraPlaybackTypeReasonCode::EmitterFinite, EmitterName, FString::Printf(TEXT("%s has MaxLoopCount %d."), *Context.Node->GetFunctionName(), MaxLoopCount.IntValue));
			AddDurationIssue(Result, EmitterName, FString::Printf(TEXT("The loop timing of the legacy %s module is not read."), *Context.Node->GetFunctionName()));
		}
		// The legacy module copies any system state change that is not driven by scalability onto the emitter.
		Classification.bEndedBySystem = true;
		return Classification;
	}

	FClassification ClassifySystemState(FNiagaraPlaybackTypeResult& Result, const UNiagaraSystem& System, bool bAllEmittersLightweight)
	{
		FClassification Classification;
		const FNiagaraSystemStateData& SystemStateData = System.GetSystemStateData();
		if (bAllEmittersLightweight && !SystemStateData.bRunUpdateScript)
		{
			if (SystemStateData.bIgnoreSystemState)
			{
				Classification.Class = ELifeCycleClass::NotApplied;
				AddReason(Result, ENiagaraPlaybackTypeReasonCode::SystemStateNotApplied, NAME_None, TEXT("The system update script does not run and the resolved system state is ignored at runtime, so only the emitters can end the system."));
			}
			else if (SystemStateData.LoopBehavior == ENiagaraLoopBehavior::Infinite)
			{
				Classification.Class = ELifeCycleClass::Endless;
				AddReason(Result, ENiagaraPlaybackTypeReasonCode::SystemStateInfinite, NAME_None, TEXT("The resolved system state loops forever."));
			}
			else
			{
				Classification.Class = ELifeCycleClass::Finite;
				Classification.bInactiveResponseKill = SystemStateData.InactiveResponse == ENiagaraSystemInactiveResponse::Kill;
				Classification.LoopTiming = GetLoopTiming(Result, SystemStateData, NAME_None);
				AddReason(Result, ENiagaraPlaybackTypeReasonCode::SystemStateFinite, NAME_None, TEXT("The resolved system state ends the system."));
			}
			return Classification;
		}

		UNiagaraGraph* SystemGraph = System.GetSystemSpawnScript() ? GetSourceGraph(System.GetSystemSpawnScript()->GetLatestSource()) : nullptr;
		if (SystemGraph == nullptr)
		{
			AddReason(Result, ENiagaraPlaybackTypeReasonCode::MissingGraph, NAME_None, TEXT("The system has no script graph."));
			return Classification;
		}

		const FName WrittenParameters[] = { NAME_SystemExecutionState };
		TArray<UNiagaraNodeFunctionCall*> StateModules;
		bool bHasCustomWriter = false;
		bool bCompletesWhenUnused = false;
		for (ENiagaraScriptUsage Usage : { ENiagaraScriptUsage::SystemSpawnScript, ENiagaraScriptUsage::SystemUpdateScript })
		{
			for (UNiagaraNodeFunctionCall* ModuleNode : GetEnabledModules(*SystemGraph, Usage))
			{
				const FString ModulePath = GetModulePath(*ModuleNode);
				if (ModulePath == SystemStateModulePath || ModulePath == SystemLifeCycleModulePath)
				{
					StateModules.Add(ModuleNode);
				}
				else if (ModulePath == CompleteIfUnusedModulePath)
				{
					bCompletesWhenUnused = true;
					AddReason(Result, ENiagaraPlaybackTypeReasonCode::SystemCompletesWhenUnused, NAME_None, FString::Printf(TEXT("System module %s completes the system once it has had no particles for a while."), *GetModuleLabel(*ModuleNode)));
				}
				else if (ModuleWritesParameter(*ModuleNode, WrittenParameters))
				{
					bHasCustomWriter = true;
					AddReason(Result, ENiagaraPlaybackTypeReasonCode::CustomExecutionStateWriter, NAME_None, FString::Printf(TEXT("System module %s writes System.ExecutionState."), *GetModuleLabel(*ModuleNode)));
				}
			}
		}
		Classification.bCompletesWhenUnused = bCompletesWhenUnused;
		if (bHasCustomWriter)
		{
			return Classification;
		}
		if (StateModules.Num() > 1)
		{
			AddReason(Result, ENiagaraPlaybackTypeReasonCode::MultipleStateModules, NAME_None, FString::Printf(TEXT("The system has %d life cycle modules."), StateModules.Num()));
			return Classification;
		}
		if (StateModules.Num() == 0)
		{
			Classification.Class = ELifeCycleClass::Endless;
			AddReason(Result, ENiagaraPlaybackTypeReasonCode::SystemStateMissing, NAME_None, TEXT("The system has no life cycle module so it never ends by itself."));
			return Classification;
		}

		FParameterScope Scope;
		Scope.System = &System;
		Scope.SystemGraph = SystemGraph;

		FModuleContext Context;
		Context.Node = StateModules[0];
		Context.OwningScript = System.GetSystemUpdateScript();
		Context.Scope = &Scope;
		if (GetModulePath(*Context.Node) == SystemLifeCycleModulePath)
		{
			AddReason(Result, ENiagaraPlaybackTypeReasonCode::NoStateModule, NAME_None, TEXT("The legacy System Life Cycle module is not supported."));
			return Classification;
		}
		Classification = ClassifyStateModule(Result, Context, NAME_None, false);
		Classification.bCompletesWhenUnused = bCompletesWhenUnused;
		if (Classification.Class == ELifeCycleClass::Finite && Classification.bInactiveResponseKill)
		{
			AddReason(Result, ENiagaraPlaybackTypeReasonCode::SystemStateFinite, NAME_None, TEXT("The system state uses Inactive Response Kill so the system completes when its loops end."));
		}
		return Classification;
	}

	enum class EParticleDeath : uint8
	{
		Proven,
		Never,
		Unknown,
	};

	/**
	 * The stock Particle State module proves that particles die when it kills them once their lifetime has elapsed, looping or not (a looping lifetime only restarts while the emitter is active), or lets infinitely lived particles die once the emitter deactivates.
	 * When it kills nothing and no other module writes the alive attribute, particles never die.
	 * Without that module, any other module that writes the alive attribute is taken as proof, except the stock modules which only kill on a condition.
	 * An infinite or very long lifetime value is not detected.
	 */
	EParticleDeath GetParticleDeath(UNiagaraGraph& EmitterGraph)
	{
		const FName NAME_KillOnLifetime("Kill Particles When Lifetime Has Elapsed");
		const FName NAME_DieWhenEmitterDeactivates("Let Infinitely Lived Particles Die When Emitter Deactivates");
		const FName AliveParameters[] = { NAME_DataInstanceAlive, NAME_ParticlesDataInstanceAlive };
		auto IsConstant = [](const FInputValue& Value, bool bExpected) { return Value.Status == EInputStatus::Value && (Value.IntValue != 0) == bExpected; };
		int32 NumParticleStateModules = 0;
		bool bParticleStateKillsNothing = true;
		bool bOtherModuleKills = false;
		bool bAnyOtherAliveWriter = false;
		for (UNiagaraNodeFunctionCall* ModuleNode : FNiagaraStackGraphUtilities::GetAllModuleNodes(&EmitterGraph))
		{
			if (ModuleNode == nullptr || !ModuleNode->IsNodeEnabled())
			{
				continue;
			}
			const FString ModulePath = GetModulePath(*ModuleNode);
			if (ModulePath != ParticleStateModulePath)
			{
				if (ModuleWritesParameter(*ModuleNode, AliveParameters))
				{
					bAnyOtherAliveWriter = true;
					bOtherModuleKills |= !ModulePath.StartsWith(StockModulePathPrefix);
				}
				continue;
			}
			++NumParticleStateModules;
			FModuleContext Context;
			Context.Node = ModuleNode;
			const FInputValue DieWhenEmitterDeactivates = ReadInput(Context, NAME_DieWhenEmitterDeactivates);
			const FInputValue KillOnLifetime = ReadInput(Context, NAME_KillOnLifetime);
			if (IsConstant(DieWhenEmitterDeactivates, true) || IsConstant(KillOnLifetime, true))
			{
				return EParticleDeath::Proven;
			}
			// Older versions of the module have no deactivation input, which reads as unreadable and means it does not kill.
			bParticleStateKillsNothing &= IsConstant(KillOnLifetime, false) && (IsConstant(DieWhenEmitterDeactivates, false) || DieWhenEmitterDeactivates.Status == EInputStatus::Unreadable);
		}
		if (NumParticleStateModules == 0)
		{
			return bOtherModuleKills ? EParticleDeath::Proven : EParticleDeath::Unknown;
		}
		return NumParticleStateModules == 1 && bParticleStateKillsNothing && !bAnyOtherAliveWriter ? EParticleDeath::Never : EParticleDeath::Unknown;
	}

	enum class ELifetimeDeath : uint8
	{
		/** A particle dies once it has lived for its lifetime. */
		AtLifetime,
		/** The lifetime restarts while the emitter is active, and the particle dies at the end of the one in progress when the emitter goes inactive. */
		AfterLoops,
		/** Something other than the lifetime decides when a particle dies. */
		NotProven,
	};

	/**
	 * Whether the particle lifetime says when a particle dies, which only the stock Particle State module killing on lifetime guarantees.
	 * A module that drives the particle age itself is not detected, and its particles can outlive the lifetime. OutIssue says why when the result is NotProven.
	 */
	ELifetimeDeath GetLifetimeDeath(UNiagaraGraph& EmitterGraph, FString& OutIssue)
	{
		const FName NAME_KillOnLifetime("Kill Particles When Lifetime Has Elapsed");
		const FName NAME_LoopLifetime("Loop Particles Lifetime");
		const FName AliveParameters[] = { NAME_DataInstanceAlive, NAME_ParticlesDataInstanceAlive };
		bool bKillsOnLifetime = false;
		bool bLoops = false;
		for (UNiagaraNodeFunctionCall* ModuleNode : FNiagaraStackGraphUtilities::GetAllModuleNodes(&EmitterGraph))
		{
			if (ModuleNode == nullptr || !ModuleNode->IsNodeEnabled())
			{
				continue;
			}
			const FString ModulePath = GetModulePath(*ModuleNode);
			if (ModulePath != ParticleStateModulePath)
			{
				// A module of the project's own that kills particles is taken to do so on their lifetime, as the stock module does.
				// That holds for most content but not all of it, a module that keeps particles for as long as something else lasts is not told apart.
				bKillsOnLifetime |= !ModulePath.StartsWith(StockModulePathPrefix) && ModuleWritesParameter(*ModuleNode, AliveParameters);
				continue;
			}
			FModuleContext Context;
			Context.Node = ModuleNode;
			const FInputValue KillOnLifetime = ReadInput(Context, NAME_KillOnLifetime);
			bKillsOnLifetime |= KillOnLifetime.Status == EInputStatus::Value && KillOnLifetime.IntValue != 0;
			// Older versions of the module have no loop input, which reads as unreadable.
			const FInputValue LoopLifetime = ReadInput(Context, NAME_LoopLifetime);
			bLoops |= LoopLifetime.Status == EInputStatus::NotConstant || (LoopLifetime.Status == EInputStatus::Value && LoopLifetime.IntValue != 0);
		}
		if (!bKillsOnLifetime)
		{
			OutIssue = TEXT("No module kills the particles when their lifetime has elapsed, so the lifetime does not say when they die.");
			return ELifetimeDeath::NotProven;
		}
		return bLoops ? ELifetimeDeath::AfterLoops : ELifetimeDeath::AtLifetime;
	}

	/** The latest time within a loop that the emitter spawns. Only known when everything the emitter runs each frame besides its state module is a stock instantaneous burst. */
	TOptional<float> GetLastSpawnTime(UNiagaraGraph& EmitterGraph, const UNiagaraNodeFunctionCall& StateModule, const UNiagaraScript* EmitterUpdateScript, FParameterScope& Scope)
	{
		float LastSpawnTime = 0.0f;
		for (UNiagaraNodeFunctionCall* ModuleNode : GetEnabledModules(EmitterGraph, ENiagaraScriptUsage::EmitterUpdateScript))
		{
			if (ModuleNode == &StateModule)
			{
				continue;
			}
			if (GetModulePath(*ModuleNode) != SpawnBurstInstantaneousModulePath)
			{
				return TOptional<float>();
			}
			FModuleContext Context;
			Context.Node = ModuleNode;
			Context.OwningScript = EmitterUpdateScript;
			Context.UniqueEmitterName = Scope.UniqueEmitterName;
			Context.Scope = &Scope;
			FString Detail;
			const TOptional<float> SpawnTime = ReadMaxFloat(Context, FName("Spawn Time"), Detail);
			if (!SpawnTime.IsSet())
			{
				return TOptional<float>();
			}
			LastSpawnTime = FMath::Max(LastSpawnTime, SpawnTime.GetValue());
		}
		return LastSpawnTime;
	}

	/** Makes the loop values that the stock state modules write known, as their graphs are too involved to walk. */
	void AddLoopParameters(FParameterScope& Scope, const TCHAR* Namespace, const TOptional<FLoopTiming>& Timing)
	{
		Scope.Parameters.Add(FName(*FString::Printf(TEXT("%s.NormalizedLoopAge"), Namespace)), FValueRange(0.0f, 1.0f));
		if (Timing.IsSet())
		{
			Scope.Parameters.Add(FName(*FString::Printf(TEXT("%s.CurrentLoopDuration"), Namespace)), FValueRange(0.0f, Timing->LoopDuration));
			Scope.Parameters.Add(FName(*FString::Printf(TEXT("%s.LoopedAge"), Namespace)), FValueRange(0.0f, Timing->LoopDuration));
		}
	}

	/**
	 * Splits the value written to a parameter into the values it is picked from, leaving out the ones that are the parameter itself.
	 * Writing a parameter back unchanged on some paths adds nothing to the values the other paths give it.
	 */
	void GetWrittenSourcePins(const UEdGraphPin& InputPin, FName ParameterName, const FGraphFrame& Frame, FValueRangeEvaluator& Evaluator, TArray<const UEdGraphPin*>& OutPins, int32 Depth = 0)
	{
		const int32 MaxDepth = 64;
		const UEdGraphPin* LinkedPin = InputPin.LinkedTo.Num() > 0 && Depth < MaxDepth ? InputPin.LinkedTo[0] : nullptr;
		const UEdGraphNode* LinkedNode = LinkedPin ? LinkedPin->GetOwningNode() : nullptr;
		if (LinkedPin != nullptr && LinkedPin->PinName == ParameterName && Cast<const UNiagaraNodeParameterMapGet>(LinkedNode))
		{
			return;
		}
		TArray<UEdGraphPin*> ChoicePins;
		if (const UNiagaraNodeReroute* RerouteNode = Cast<const UNiagaraNodeReroute>(LinkedNode))
		{
			ChoicePins.Add(RerouteNode->GetInputPin(0));
		}
		else if (LinkedPin != nullptr)
		{
			Evaluator.GetChoicePins(*LinkedPin, Frame, ChoicePins);
		}
		ChoicePins.Remove(nullptr);
		if (ChoicePins.Num() == 0)
		{
			OutPins.Add(&InputPin);
			return;
		}
		for (const UEdGraphPin* ChoicePin : ChoicePins)
		{
			GetWrittenSourcePins(*ChoicePin, ParameterName, Frame, Evaluator, OutPins, Depth + 1);
		}
	}

	/**
	 * Finds the values a script graph writes to a parameter on the paths its static switches leave active, and widens the range to cover them.
	 * Returns false when a write could not be bounded, with the reason left in the evaluator.
	 */
	bool GetWrittenValue(const FGraphFrame& Frame, FValueRangeEvaluator& Evaluator, FName ParameterName, TOptional<FValueRange>& InOutRange, int32 Depth = 0)
	{
		const FName WrittenParameters[] = { ParameterName };
		const UNiagaraGraph* Graph = Frame.Context.Node->GetCalledGraph();
		if (Graph == nullptr)
		{
			return true;
		}

		TArray<UNiagaraNodeOutput*> OutputNodes;
		Graph->FindOutputNodes(OutputNodes);
		TArray<const UEdGraphNode*> PendingNodes(OutputNodes);
		TSet<const UEdGraphNode*> VisitedNodes;
		while (PendingNodes.Num() > 0)
		{
			const UEdGraphNode* Node = PendingNodes.Pop();
			bool bAlreadyVisited = false;
			VisitedNodes.Add(Node, &bAlreadyVisited);
			if (bAlreadyVisited)
			{
				continue;
			}

			TArray<UEdGraphPin*> InputPins;
			if (const UNiagaraNodeStaticSwitch* SwitchNode = Cast<const UNiagaraNodeStaticSwitch>(Node))
			{
				Evaluator.GetStaticSwitchInputPins(*SwitchNode, nullptr, Frame, InputPins);
			}
			else
			{
				InputPins = Node->Pins.FilterByPredicate([](const UEdGraphPin* Pin) { return Pin->Direction == EGPD_Input; });
			}

			if (Cast<const UNiagaraNodeParameterMapSet>(Node))
			{
				for (const UEdGraphPin* Pin : InputPins)
				{
					if (Pin->PinName != ParameterName)
					{
						continue;
					}
					TArray<const UEdGraphPin*> SourcePins;
					GetWrittenSourcePins(*Pin, ParameterName, Frame, Evaluator, SourcePins);
					for (const UEdGraphPin* SourcePin : SourcePins)
					{
						const TOptional<FValueRange> Written = Evaluator.EvaluateInputPin(*SourcePin, &Frame);
						if (!Written.IsSet())
						{
							return false;
						}
						InOutRange = InOutRange.IsSet() ? FValueRange::Hull(InOutRange.GetValue(), Written.GetValue()) : Written.GetValue();
					}
				}
			}
			else if (const UNiagaraNodeCustomHlsl* CustomHlslNode = Cast<const UNiagaraNodeCustomHlsl>(Node))
			{
				if (HlslAssigns(CustomHlslNode->GetCustomHlsl(), ParameterName.ToString()))
				{
					Evaluator.Block(TEXT("is written by custom HLSL"));
					return false;
				}
			}
			else if (const UNiagaraNodeFunctionCall* FunctionNode = Cast<const UNiagaraNodeFunctionCall>(Node))
			{
				TSet<const UNiagaraGraph*> VisitedGraphs;
				if (GraphWritesParameter(FunctionNode->GetCalledGraph(), WrittenParameters, VisitedGraphs))
				{
					const int32 MaxDepth = 32;
					if (Depth >= MaxDepth)
					{
						Evaluator.Block(TEXT("is written by functions too deeply nested to evaluate"));
						return false;
					}
					FGraphFrame FunctionFrame;
					FunctionFrame.Context = Frame.Context;
					FunctionFrame.Context.Node = const_cast<UNiagaraNodeFunctionCall*>(FunctionNode);
					FunctionFrame.Caller = &Frame;
					if (!GetWrittenValue(FunctionFrame, Evaluator, ParameterName, InOutRange, Depth + 1))
					{
						return false;
					}
				}
			}

			for (const UEdGraphPin* Pin : InputPins)
			{
				for (const UEdGraphPin* LinkedPin : Pin->LinkedTo)
				{
					PendingNodes.Add(LinkedPin->GetOwningNode());
				}
			}
		}
		return true;
	}

	TOptional<FValueRange> ResolveParameter(FParameterScope& Scope, FName ParameterName)
	{
		if (const TOptional<FValueRange>* Known = Scope.Parameters.Find(ParameterName))
		{
			return *Known;
		}
		// Held unset while it is worked out, so that a parameter written from its own value is left unbounded.
		Scope.Parameters.Add(ParameterName, TOptional<FValueRange>());

		// The modules that can write the parameter, with the script that holds their rapid iteration parameters.
		TArray<TPair<UNiagaraNodeFunctionCall*, const UNiagaraScript*>> Modules;
		const FString ParameterString = ParameterName.ToString();
		if (ParameterString.StartsWith(TEXT("System."), ESearchCase::CaseSensitive) && Scope.System != nullptr && Scope.SystemGraph != nullptr)
		{
			for (UNiagaraNodeFunctionCall* ModuleNode : GetEnabledModules(*Scope.SystemGraph, ENiagaraScriptUsage::SystemSpawnScript))
			{
				Modules.Emplace(ModuleNode, Scope.System->GetSystemSpawnScript());
			}
			for (UNiagaraNodeFunctionCall* ModuleNode : GetEnabledModules(*Scope.SystemGraph, ENiagaraScriptUsage::SystemUpdateScript))
			{
				Modules.Emplace(ModuleNode, Scope.System->GetSystemUpdateScript());
			}
		}
		else if (Scope.EmitterGraph != nullptr && Scope.EmitterData != nullptr && (ParameterString.StartsWith(TEXT("Emitter."), ESearchCase::CaseSensitive) || ParameterString.StartsWith(TEXT("Particles."), ESearchCase::CaseSensitive)))
		{
			for (UNiagaraNodeFunctionCall* ModuleNode : FNiagaraStackGraphUtilities::GetAllModuleNodes(Scope.EmitterGraph))
			{
				const UNiagaraNodeOutput* OutputNode = ModuleNode && ModuleNode->IsNodeEnabled() ? FNiagaraStackGraphUtilities::GetEmitterOutputNodeForStackNode(*ModuleNode) : nullptr;
				if (OutputNode != nullptr)
				{
					Modules.Emplace(ModuleNode, Scope.EmitterData->GetScript(OutputNode->GetUsage(), OutputNode->GetUsageId()));
				}
			}
		}

		const FName WrittenParameters[] = { ParameterName };
		const bool bEmitterScope = !ParameterString.StartsWith(TEXT("System."), ESearchCase::CaseSensitive);
		TOptional<FValueRange> Range;
		for (const TPair<UNiagaraNodeFunctionCall*, const UNiagaraScript*>& Module : Modules)
		{
			if (!ModuleWritesParameter(*Module.Key, WrittenParameters))
			{
				continue;
			}
			FGraphFrame Frame;
			Frame.Context.Node = Module.Key;
			Frame.Context.OwningScript = Module.Value;
			Frame.Context.UniqueEmitterName = bEmitterScope ? Scope.UniqueEmitterName : FString();
			Frame.Context.Scope = &Scope;
			FValueRangeEvaluator Evaluator;
			if (!GetWrittenValue(Frame, Evaluator, ParameterName, Range))
			{
				return TOptional<FValueRange>();
			}
		}
		if (Range.IsSet())
		{
			Scope.Parameters.Add(ParameterName, Range);
		}
		return Range;
	}

	/** Reads the lifetime the stock Initialize Particle module sets. */
	TOptional<FValueRange> ReadInitializeParticleLifetime(const FModuleContext& Context, FValueRangeEvaluator& Evaluator)
	{
		// The legacy module has no Lifetime Mode and only a single Lifetime input.
		const FInputValue LifetimeMode = ReadInput(Context, FName("Lifetime Mode"));
		if (LifetimeMode.Status == EInputStatus::Value && LifetimeMode.EnumName == TEXT("Random"))
		{
			const TOptional<FValueRange> LifetimeMin = Evaluator.EvaluateStackInput(Context, FName("Lifetime Min"));
			const TOptional<FValueRange> LifetimeMax = Evaluator.EvaluateStackInput(Context, FName("Lifetime Max"));
			return LifetimeMin.IsSet() && LifetimeMax.IsSet() ? TOptional<FValueRange>(FValueRange::Hull(LifetimeMin.GetValue(), LifetimeMax.GetValue())) : TOptional<FValueRange>();
		}
		if (LifetimeMode.Status == EInputStatus::Unreadable || (LifetimeMode.Status == EInputStatus::Value && LifetimeMode.EnumName == TEXT("Direct Set")))
		{
			return Evaluator.EvaluateStackInput(Context, FName("Lifetime"));
		}
		return Evaluator.Block(FString::Printf(TEXT("has Lifetime Mode %s"), *DescribeInput(LifetimeMode)));
	}

	/** The longest a particle lives: the largest lifetime that any module of the emitter can write. */
	TOptional<float> GetMaxLifetime(FNiagaraPlaybackTypeResult& Result, FParameterScope& Scope, FName EmitterName)
	{
		struct FLifetimeWriter
		{
			FGraphFrame Frame;
			bool bInitializeParticle = false;
			bool bSpawnScript = false;
			FString Blocker;
		};

		const FName LifetimeParameters[] = { NAME_ParticlesLifetime };
		TArray<FLifetimeWriter> Writers;
		for (UNiagaraNodeFunctionCall* ModuleNode : FNiagaraStackGraphUtilities::GetAllModuleNodes(Scope.EmitterGraph))
		{
			if (ModuleNode == nullptr || !ModuleNode->IsNodeEnabled())
			{
				continue;
			}
			const FString ModulePath = GetModulePath(*ModuleNode);
			const bool bInitializeParticle = ModulePath == InitializeParticleModulePath || ModulePath == LegacyInitializeParticleModulePath;
			if (!bInitializeParticle && !ModuleWritesParameter(*ModuleNode, LifetimeParameters))
			{
				continue;
			}

			FLifetimeWriter& Writer = Writers.AddDefaulted_GetRef();
			Writer.bInitializeParticle = bInitializeParticle;
			Writer.Frame.Context.Node = ModuleNode;
			Writer.Frame.Context.UniqueEmitterName = Scope.UniqueEmitterName;
			Writer.Frame.Context.Scope = &Scope;
			if (const UNiagaraNodeOutput* OutputNode = FNiagaraStackGraphUtilities::GetEmitterOutputNodeForStackNode(*ModuleNode))
			{
				Writer.Frame.Context.OwningScript = Scope.EmitterData->GetScript(OutputNode->GetUsage(), OutputNode->GetUsageId());
				Writer.bSpawnScript = UNiagaraScript::IsParticleSpawnScript(OutputNode->GetUsage());
			}
		}

		// The first pass leaves the lifetime unknown to the modules, and bounds the ones that set it outright.
		// The second pass gives that bound to the spawn modules that work from the lifetime already set, as they only run once per particle.
		TOptional<FValueRange> Lifetime;
		const int32 NumPasses = 2;
		for (int32 PassIndex = 0; PassIndex < NumPasses; ++PassIndex)
		{
			Scope.Parameters.Add(NAME_ParticlesLifetime, PassIndex == 0 ? TOptional<FValueRange>() : Lifetime);
			for (FLifetimeWriter& Writer : Writers)
			{
				if (PassIndex > 0 && (Writer.Blocker.IsEmpty() || !Writer.bSpawnScript || !Lifetime.IsSet()))
				{
					continue;
				}
				FValueRangeEvaluator Evaluator;
				TOptional<FValueRange> Written;
				const bool bBounded = Writer.bInitializeParticle ? (Written = ReadInitializeParticleLifetime(Writer.Frame.Context, Evaluator)).IsSet() : GetWrittenValue(Writer.Frame, Evaluator, NAME_ParticlesLifetime, Written);
				Writer.Blocker = bBounded ? FString() : Evaluator.Blocker;
				if (bBounded && Written.IsSet())
				{
					Lifetime = Lifetime.IsSet() ? FValueRange::Hull(Lifetime.GetValue(), Written.GetValue()) : Written.GetValue();
					Scope.Parameters.Add(NAME_ParticlesLifetime, PassIndex == 0 ? TOptional<FValueRange>() : Lifetime);
				}
			}
		}
		Scope.Parameters.Remove(NAME_ParticlesLifetime);

		bool bAllBounded = true;
		for (const FLifetimeWriter& Writer : Writers)
		{
			if (!Writer.Blocker.IsEmpty())
			{
				bAllBounded = false;
				AddDurationIssue(Result, EmitterName, FString::Printf(TEXT("Module %s particle lifetime %s."), *GetModuleLabel(*Writer.Frame.Context.Node), *Writer.Blocker));
			}
		}
		if (bAllBounded && !Lifetime.IsSet())
		{
			AddDurationIssue(Result, EmitterName, TEXT("No module of the emitter sets the particle lifetime."));
		}
		return bAllBounded && Lifetime.IsSet() ? TOptional<float>(Lifetime->Max) : TOptional<float>();
	}

	FClassification ClassifyStatefulEmitter(FNiagaraPlaybackTypeResult& Result, const UNiagaraSystem& System, const FClassification& SystemState, const FNiagaraEmitterHandle& Handle, FName EmitterName)
	{
		FClassification Classification;
		FVersionedNiagaraEmitterData* EmitterData = Handle.GetEmitterData();
		UNiagaraGraph* EmitterGraph = EmitterData ? GetSourceGraph(EmitterData->GraphSource) : nullptr;
		if (EmitterGraph == nullptr)
		{
			AddReason(Result, ENiagaraPlaybackTypeReasonCode::MissingGraph, EmitterName, TEXT("The emitter has no script graph."));
			return Classification;
		}

		const FName WrittenParameters[] = { NAME_EmitterExecutionState };
		TArray<TPair<UNiagaraNodeFunctionCall*, const UNiagaraScript*>> StateModules;
		bool bHasCustomWriter = false;
		for (ENiagaraScriptUsage Usage : { ENiagaraScriptUsage::EmitterSpawnScript, ENiagaraScriptUsage::EmitterUpdateScript })
		{
			const UNiagaraScript* OwningScript = Usage == ENiagaraScriptUsage::EmitterSpawnScript ? EmitterData->EmitterSpawnScriptProps.Script : EmitterData->EmitterUpdateScriptProps.Script;
			for (UNiagaraNodeFunctionCall* ModuleNode : GetEnabledModules(*EmitterGraph, Usage))
			{
				const FString ModulePath = GetModulePath(*ModuleNode);
				if (ModulePath == EmitterStateModulePath || ModulePath == EmitterLifeCycleModulePath)
				{
					StateModules.Emplace(ModuleNode, OwningScript);
				}
				else if (ModuleWritesParameter(*ModuleNode, WrittenParameters))
				{
					bHasCustomWriter = true;
					AddReason(Result, ENiagaraPlaybackTypeReasonCode::CustomExecutionStateWriter, EmitterName, FString::Printf(TEXT("Emitter module %s writes Emitter.ExecutionState."), *GetModuleLabel(*ModuleNode)));
				}
			}
		}
		if (bHasCustomWriter)
		{
			return Classification;
		}
		if (StateModules.Num() > 1)
		{
			AddReason(Result, ENiagaraPlaybackTypeReasonCode::MultipleStateModules, EmitterName, FString::Printf(TEXT("The emitter has %d life cycle modules."), StateModules.Num()));
			return Classification;
		}
		if (StateModules.Num() == 0)
		{
			AddReason(Result, ENiagaraPlaybackTypeReasonCode::NoStateModule, EmitterName, TEXT("The emitter has no Emitter State module."));
			return Classification;
		}

		FModuleContext Context;
		Context.Node = StateModules[0].Key;
		Context.OwningScript = StateModules[0].Value;
		FParameterScope Scope;
		Scope.System = &System;
		Scope.SystemGraph = System.GetSystemSpawnScript() ? GetSourceGraph(System.GetSystemSpawnScript()->GetLatestSource()) : nullptr;
		Scope.EmitterGraph = EmitterGraph;
		Scope.EmitterData = EmitterData;
		Scope.UniqueEmitterName = Handle.GetUniqueInstanceName();
		AddLoopParameters(Scope, TEXT("System"), SystemState.LoopTiming);
		Scope.Parameters.Add(FName("Particles.NormalizedAge"), FValueRange(0.0f, 1.0f));

		Context.UniqueEmitterName = Handle.GetUniqueInstanceName();
		Context.Scope = &Scope;
		if (GetModulePath(*Context.Node) == EmitterLifeCycleModulePath)
		{
			Classification = ClassifyLegacyEmitterLifeCycle(Result, Context, EmitterName);
		}
		else
		{
			Classification = ClassifyStateModule(Result, Context, EmitterName, true);
		}

		AddLoopParameters(Scope, TEXT("Emitter"), Classification.bFollowsSystem ? SystemState.LoopTiming : Classification.LoopTiming);
		if (!Classification.bInactiveResponseKill)
		{
			const EParticleDeath ParticleDeath = GetParticleDeath(*EmitterGraph);
			Classification.bParticlesMayNeverDie = ParticleDeath == EParticleDeath::Unknown;
			Classification.bParticlesNeverDie = ParticleDeath == EParticleDeath::Never;

			FString LifetimeIssue;
			const ELifetimeDeath LifetimeDeath = GetLifetimeDeath(*EmitterGraph, LifetimeIssue);
			if (LifetimeDeath == ELifetimeDeath::NotProven)
			{
				AddDurationIssue(Result, EmitterName, LifetimeIssue);
			}
			else
			{
				Classification.MaxLifetime = GetMaxLifetime(Result, Scope, EmitterName);
				Classification.bLifetimeLoops = LifetimeDeath == ELifetimeDeath::AfterLoops;
			}
		}
		Classification.LastSpawnTime = GetLastSpawnTime(*EmitterGraph, *Context.Node, EmitterData->EmitterUpdateScriptProps.Script, Scope);
		Classification.bSpawnsFromEvents = EmitterData->GetEventHandlers().ContainsByPredicate([](const FNiagaraEventScriptProperties& EventHandler) { return EventHandler.SpawnNumber > 0; });
		return Classification;
	}

	FClassification ClassifyLightweightEmitter(FNiagaraPlaybackTypeResult& Result, const FNiagaraEmitterHandle& Handle, FName EmitterName)
	{
		FClassification Classification;
		const UNiagaraStatelessEmitter* StatelessEmitter = Handle.GetStatelessEmitter();
		if (StatelessEmitter == nullptr)
		{
			AddReason(Result, ENiagaraPlaybackTypeReasonCode::MissingGraph, EmitterName, TEXT("The lightweight emitter is missing."));
			return Classification;
		}

		const FNiagaraEmitterStateData& EmitterState = StatelessEmitter->GetEmitterState();
		Classification.bEndedBySystem = true;
		Classification.bInactiveResponseKill = EmitterState.InactiveResponse == ENiagaraEmitterInactiveResponse::Kill;
		Classification.LoopBehavior = DescribeEnum(EmitterState.LoopBehavior);
		Classification.LoopDurationMode = DescribeEnum(EmitterState.LoopDurationMode);
		Classification.LifeCycleMode = TEXT("Self");
		switch (EmitterState.LoopBehavior)
		{
			case ENiagaraLoopBehavior::Infinite:
				Classification.Class = ELifeCycleClass::Endless;
				AddReason(Result, ENiagaraPlaybackTypeReasonCode::EmitterInfiniteLoop, EmitterName, TEXT("Lightweight emitter loops forever."));
				break;
			case ENiagaraLoopBehavior::Multiple:
				Classification.Class = ELifeCycleClass::Finite;
				AddReason(Result, ENiagaraPlaybackTypeReasonCode::EmitterFinite, EmitterName, FString::Printf(TEXT("Lightweight emitter loops %d times."), EmitterState.LoopCount));
				break;
			case ENiagaraLoopBehavior::Once:
				if (EmitterState.LoopDurationMode == ENiagaraLoopDurationMode::Infinite)
				{
					Classification.Class = ELifeCycleClass::Endless;
					AddReason(Result, ENiagaraPlaybackTypeReasonCode::EmitterInfiniteDuration, EmitterName, TEXT("Lightweight emitter loops once with an infinite duration."));
				}
				else
				{
					Classification.Class = ELifeCycleClass::Finite;
					AddReason(Result, ENiagaraPlaybackTypeReasonCode::EmitterFinite, EmitterName, TEXT("Lightweight emitter loops once with a fixed duration."));
				}
				break;
			default:
				AddReason(Result, ENiagaraPlaybackTypeReasonCode::InputUnreadable, EmitterName, FString::Printf(TEXT("Lightweight emitter has unknown loop behavior %d."), int32(EmitterState.LoopBehavior)));
				break;
		}
		if (Classification.Class != ELifeCycleClass::Finite)
		{
			return Classification;
		}

		// A lightweight emitter never runs a loop shorter than this, whatever duration it was given.
		const float LightweightMinLoopDuration = 0.001f;
		Classification.LoopTiming = GetLoopTiming(Result, EmitterState, EmitterName, LightweightMinLoopDuration);

		if (const UNiagaraStatelessModule_InitializeParticle* InitializeParticleModule = StatelessEmitter->GetModule<UNiagaraStatelessModule_InitializeParticle>())
		{
			Classification.MaxLifetime = GetMaxValue(InitializeParticleModule->LifetimeDistribution);
		}
		if (!Classification.MaxLifetime.IsSet())
		{
			AddDurationIssue(Result, EmitterName, TEXT("The particle lifetime could not be read as a constant or a range."));
		}

		// The spawn infos are only reachable through a non const accessor.
		UNiagaraStatelessEmitter* MutableStatelessEmitter = const_cast<UNiagaraStatelessEmitter*>(StatelessEmitter);
		Classification.LastSpawnTime = 0.0f;
		for (int32 SpawnInfoIndex = 0; SpawnInfoIndex < StatelessEmitter->GetNumSpawnInfos() && Classification.LastSpawnTime.IsSet(); ++SpawnInfoIndex)
		{
			const FNiagaraStatelessSpawnInfo* SpawnInfo = MutableStatelessEmitter->GetSpawnInfoByIndex(SpawnInfoIndex);
			if (SpawnInfo == nullptr || !SpawnInfo->bEnabled)
			{
				continue;
			}
			const TOptional<float> SpawnTime = SpawnInfo->Type == ENiagaraStatelessSpawnInfoType::Burst ? GetMaxValue(SpawnInfo->SpawnTime) : TOptional<float>();
			Classification.LastSpawnTime = SpawnTime.IsSet() ? TOptional<float>(FMath::Max(Classification.LastSpawnTime.GetValue(), SpawnTime.GetValue())) : TOptional<float>();
		}
		return Classification;
	}
}

namespace FNiagaraSystemPlaybackTypeResolver
{
	FNiagaraPlaybackTypeResult Resolve(const UNiagaraSystem& System)
	{
		using namespace NiagaraSystemPlaybackTypeResolverPrivate;

		FNiagaraPlaybackTypeResult Result;

		TArray<const FNiagaraEmitterHandle*> EnabledHandles;
		bool bAllEmittersLightweight = true;
		for (const FNiagaraEmitterHandle& Handle : System.GetEmitterHandles())
		{
			if (Handle.GetIsEnabled())
			{
				EnabledHandles.Add(&Handle);
				bAllEmittersLightweight &= Handle.GetEmitterMode() == ENiagaraEmitterMode::Stateless;
			}
		}
		if (EnabledHandles.Num() == 0)
		{
			AddReason(Result, ENiagaraPlaybackTypeReasonCode::NoEnabledEmitters, NAME_None, TEXT("The system has no enabled emitters."));
			Result.PrimaryCode = ENiagaraPlaybackTypeReasonCode::NoEnabledEmitters;
			return Result;
		}

		const int32 NumSystemReasons = Result.Reasons.Num();
		const FClassification SystemState = ClassifySystemState(Result, System, bAllEmittersLightweight);
		const bool bSystemKills = SystemState.Class == ELifeCycleClass::Finite && SystemState.bInactiveResponseKill;
		const TOptional<float> SystemEnd = SystemState.Class == ELifeCycleClass::Finite && SystemState.LoopTiming.IsSet() ? TOptional<float>(SystemState.LoopTiming->GetEnd()) : TOptional<float>();
		TOptional<ENiagaraPlaybackTypeReasonCode> SystemUndefinedCode;
		for (int32 ReasonIndex = NumSystemReasons; ReasonIndex < Result.Reasons.Num(); ++ReasonIndex)
		{
			if (IsUndefinedCause(Result.Reasons[ReasonIndex].Code))
			{
				SystemUndefinedCode = Result.Reasons[ReasonIndex].Code;
				break;
			}
		}

		int32 NumFinite = 0;
		int32 NumEndless = 0;
		for (const FNiagaraEmitterHandle* Handle : EnabledHandles)
		{
			const FName EmitterName(*Handle->GetUniqueInstanceName());
			const int32 FirstEmitterReason = Result.Reasons.Num();
			FClassification Emitter = Handle->GetEmitterMode() == ENiagaraEmitterMode::Stateless ? ClassifyLightweightEmitter(Result, *Handle, EmitterName) : ClassifyStatefulEmitter(Result, System, SystemState, *Handle, EmitterName);
			const bool bEndsByItself = Emitter.Class == ELifeCycleClass::Finite;
			TOptional<ENiagaraPlaybackTypeReasonCode> DecidingCode;
			if (bSystemKills && Emitter.Class != ELifeCycleClass::Finite)
			{
				// The system sets itself complete when its loops end, whatever the emitter does.
				Emitter.Class = ELifeCycleClass::Finite;
				DecidingCode = ENiagaraPlaybackTypeReasonCode::SystemStateFinite;
			}
			else if (Emitter.bFollowsSystem)
			{
				Emitter.Class = SystemState.Class == ELifeCycleClass::NotApplied ? ELifeCycleClass::Endless : SystemState.Class;
				if (Emitter.Class == ELifeCycleClass::Endless)
				{
					AddReason(Result, ENiagaraPlaybackTypeReasonCode::EmitterFollowsEndlessSystem, EmitterName, TEXT("The emitter follows the system life cycle which never ends."));
				}
				else if (Emitter.Class == ELifeCycleClass::Finite)
				{
					DecidingCode = ENiagaraPlaybackTypeReasonCode::SystemStateFinite;
				}
				else
				{
					DecidingCode = SystemUndefinedCode;
				}
			}
			else if (SystemState.Class == ELifeCycleClass::Finite && Emitter.Class != ELifeCycleClass::Finite)
			{
				if (Emitter.bEndedBySystem)
				{
					Emitter.Class = ELifeCycleClass::Finite;
					AddReason(Result, ENiagaraPlaybackTypeReasonCode::EmitterEndedBySystem, EmitterName, TEXT("The emitter manages its own loops but goes inactive when the system state ends the system."));
				}
				else if (Emitter.Class == ELifeCycleClass::Endless)
				{
					DecidingCode = ENiagaraPlaybackTypeReasonCode::EmitterOutlivesSystem;
					AddReason(Result, ENiagaraPlaybackTypeReasonCode::EmitterOutlivesSystem, EmitterName, TEXT("The system state ends but the emitter manages its own life cycle with Scalability Mode System and does not end by itself, so the system never completes."));
				}
			}
			// A finite emitter only completes once it is told to and its particles are gone, unless the system completes itself regardless.
			if (Emitter.Class == ELifeCycleClass::Finite && !bSystemKills)
			{
				if (Emitter.bInactiveResponseContinue && !Emitter.bFollowsSystem)
				{
					// The system only completes once every emitter has, so an emitter that waits for the system never completes.
					Emitter.Class = ELifeCycleClass::Endless;
					DecidingCode = ENiagaraPlaybackTypeReasonCode::EmitterWaitsForSystem;
					AddReason(Result, ENiagaraPlaybackTypeReasonCode::EmitterWaitsForSystem, EmitterName, TEXT("The emitter's Inactive Response is Continue, so it only completes when the system does, which waits for the emitter: the system never completes."));
				}
				else if (Emitter.bWaitsForSystem && !Emitter.bInactiveResponseContinue)
				{
					Emitter.Class = ELifeCycleClass::Undefined;
					DecidingCode = ENiagaraPlaybackTypeReasonCode::EmitterWaitsForSystem;
					AddReason(Result, ENiagaraPlaybackTypeReasonCode::EmitterWaitsForSystem, EmitterName, TEXT("The emitter's Inactive Response is not a constant, so it may only complete when the system does."));
				}
				else if (Emitter.bParticlesNeverDie)
				{
					Emitter.Class = ELifeCycleClass::Endless;
					DecidingCode = ENiagaraPlaybackTypeReasonCode::ParticlesNeverDie;
					AddReason(Result, ENiagaraPlaybackTypeReasonCode::ParticlesNeverDie, EmitterName, TEXT("The Particle State module neither kills particles when their lifetime has elapsed nor lets them die when the emitter deactivates, and no other module kills them, so the emitter never completes."));
				}
				else if (Emitter.bParticlesMayNeverDie)
				{
					Emitter.Class = ELifeCycleClass::Undefined;
					DecidingCode = ENiagaraPlaybackTypeReasonCode::ParticlesMayNeverDie;
					AddReason(Result, ENiagaraPlaybackTypeReasonCode::ParticlesMayNeverDie, EmitterName, TEXT("The emitter's particles are not proven to die: the Particle State module does not kill them when their lifetime has elapsed or let them die when the emitter deactivates, and no other module kills them. With Inactive Response Complete the emitter may never complete."));
				}
			}
			for (int32 ReasonIndex = Result.Reasons.Num() - 1; !DecidingCode.IsSet() && ReasonIndex >= FirstEmitterReason; --ReasonIndex)
			{
				DecidingCode = Result.Reasons[ReasonIndex].Code;
			}

			FNiagaraPlaybackTypeEmitterResult& EmitterResult = Result.Emitters.AddDefaulted_GetRef();
			EmitterResult.EmitterName = EmitterName;
			EmitterResult.Class = Emitter.Class == ELifeCycleClass::Finite ? ENiagaraPlaybackTypeEmitterClass::Finite : Emitter.Class == ELifeCycleClass::Endless ? ENiagaraPlaybackTypeEmitterClass::Endless : ENiagaraPlaybackTypeEmitterClass::Unclassified;
			EmitterResult.Code = DecidingCode.Get(ENiagaraPlaybackTypeReasonCode::InputUnreadable);
			EmitterResult.LoopBehavior = MoveTemp(Emitter.LoopBehavior);
			EmitterResult.LoopDurationMode = MoveTemp(Emitter.LoopDurationMode);
			EmitterResult.LifeCycleMode = MoveTemp(Emitter.LifeCycleMode);
			EmitterResult.MaxParticleLifetime = Emitter.MaxLifetime;
			EmitterResult.bKillsParticlesWhenInactive = bSystemKills || Emitter.bInactiveResponseKill;
			if (Emitter.Class == ELifeCycleClass::Finite && Emitter.bSpawnsFromEvents)
			{
				AddDurationIssue(Result, EmitterName, TEXT("The emitter spawns particles from events, which can happen after its loops have ended."));
			}
			else if (Emitter.Class == ELifeCycleClass::Finite)
			{
				// An emitter that only ends because the system ends it runs on the system's loops, and so does one that follows the system life cycle.
				const bool bUsesSystemTiming = Emitter.bFollowsSystem || !bEndsByItself;
				const TOptional<FLoopTiming>& Timing = bUsesSystemTiming ? SystemState.LoopTiming : Emitter.LoopTiming;
				if (Timing.IsSet())
				{
					float ActiveEnd = Timing->GetEnd();
					// Only an emitter running a known set of loops has a last spawn within the last of them, otherwise it may spawn right up to the end.
					const bool bHasLastSpawn = Emitter.LastSpawnTime.IsSet() && (bEndsByItself || Emitter.bFollowsSystem);
					float SpawnEnd = bHasLastSpawn ? Timing->LastLoopStart + FMath::Min(Emitter.LastSpawnTime.GetValue(), Timing->LoopDuration) : ActiveEnd;
					if (!bUsesSystemTiming && SystemEnd.IsSet() && (bSystemKills || Emitter.bEndedBySystem))
					{
						ActiveEnd = FMath::Min(ActiveEnd, SystemEnd.GetValue());
						SpawnEnd = FMath::Min(SpawnEnd, SystemEnd.GetValue());
					}

					EmitterResult.SpawnEnd = SpawnEnd;
					if (bSystemKills || Emitter.bInactiveResponseKill)
					{
						EmitterResult.End = ActiveEnd;
					}
					else if (Emitter.MaxLifetime.IsSet())
					{
						// A looping lifetime can restart right up to the emitter going inactive, and then runs out once more.
						EmitterResult.End = Emitter.bLifetimeLoops ? ActiveEnd + Emitter.MaxLifetime.GetValue() : FMath::Max(ActiveEnd, SpawnEnd + Emitter.MaxLifetime.GetValue());
					}
				}
			}
			NumFinite += Emitter.Class == ELifeCycleClass::Finite ? 1 : 0;
			NumEndless += Emitter.Class == ELifeCycleClass::Endless ? 1 : 0;
		}

		if (NumFinite == EnabledHandles.Num())
		{
			Result.PlaybackType = ENiagaraSystemPlaybackType::OneShot;
			Result.PrimaryCode = SystemState.Class == ELifeCycleClass::Finite ? ENiagaraPlaybackTypeReasonCode::SystemStateFinite : ENiagaraPlaybackTypeReasonCode::EmitterFinite;

			Result.SpawnDuration = 0.0f;
			Result.TotalDuration = 0.0f;
			for (const FNiagaraPlaybackTypeEmitterResult& EmitterResult : Result.Emitters)
			{
				Result.SpawnDuration = Result.SpawnDuration.IsSet() && EmitterResult.SpawnEnd.IsSet() ? TOptional<float>(FMath::Max(Result.SpawnDuration.GetValue(), EmitterResult.SpawnEnd.GetValue())) : TOptional<float>();
				Result.TotalDuration = Result.TotalDuration.IsSet() && EmitterResult.End.IsSet() ? TOptional<float>(FMath::Max(Result.TotalDuration.GetValue(), EmitterResult.End.GetValue())) : TOptional<float>();
			}
			if (bSystemKills && SystemEnd.IsSet())
			{
				// The system completes when its loops end, whatever the emitters and their particles are doing.
				Result.TotalDuration = SystemEnd;
				Result.SpawnDuration = FMath::Min(Result.SpawnDuration.Get(SystemEnd.GetValue()), SystemEnd.GetValue());
			}
			else if (bSystemKills)
			{
				// The system ends everything when its own loops end, and those could not be read.
				Result.TotalDuration.Reset();
			}
			if ((!Result.SpawnDuration.IsSet() || !Result.TotalDuration.IsSet()) && Result.DurationIssues.IsEmpty())
			{
				AddDurationIssue(Result, NAME_None, TEXT("The loop timing of the system or one of its emitters could not be read."));
			}
		}
		else if (NumEndless > 0 && SystemState.Class != ELifeCycleClass::Undefined && SystemState.bCompletesWhenUnused)
		{
			// Endless emitters may still stop producing particles, for example when they only burst, and then the module ends the system.
			Result.PrimaryCode = ENiagaraPlaybackTypeReasonCode::SystemCompletesWhenUnused;
		}
		else if (NumEndless > 0 && SystemState.Class != ELifeCycleClass::Undefined)
		{
			Result.PlaybackType = ENiagaraSystemPlaybackType::Continuous;
			const ENiagaraPlaybackTypeReasonCode ContinuousCodes[] = { ENiagaraPlaybackTypeReasonCode::EmitterFollowsEndlessSystem, ENiagaraPlaybackTypeReasonCode::EmitterInfiniteLoop, ENiagaraPlaybackTypeReasonCode::EmitterInfiniteDuration, ENiagaraPlaybackTypeReasonCode::EmitterOutlivesSystem, ENiagaraPlaybackTypeReasonCode::EmitterWaitsForSystem, ENiagaraPlaybackTypeReasonCode::ParticlesNeverDie };
			for (ENiagaraPlaybackTypeReasonCode Code : ContinuousCodes)
			{
				if (Result.Emitters.ContainsByPredicate([Code](const FNiagaraPlaybackTypeEmitterResult& EmitterResult) { return EmitterResult.Class == ENiagaraPlaybackTypeEmitterClass::Endless && EmitterResult.Code == Code; }))
				{
					Result.PrimaryCode = Code;
					break;
				}
			}
		}
		else if (SystemUndefinedCode.IsSet())
		{
			Result.PrimaryCode = SystemUndefinedCode.GetValue();
		}
		else if (const FNiagaraPlaybackTypeEmitterResult* Unclassified = Result.Emitters.FindByPredicate([](const FNiagaraPlaybackTypeEmitterResult& EmitterResult) { return EmitterResult.Class == ENiagaraPlaybackTypeEmitterClass::Unclassified; }))
		{
			Result.PrimaryCode = Unclassified->Code;
		}
		if (Result.PlaybackType != ENiagaraSystemPlaybackType::OneShot)
		{
			Result.DurationIssues.Reset();
		}
		else if (Result.SpawnDuration.IsSet() && Result.TotalDuration.IsSet())
		{
			// Issues for inputs that turned out not to matter, such as the lifetime of particles the system kills.
			Result.DurationIssues.Reset();

			if (Result.TotalDuration.GetValue() > MaxOneShotDuration)
			{
				AddDurationIssue(Result, NAME_None, FString::Printf(TEXT("The system can run for %.0f seconds, and a one shot duration is only resolved up to %.0f seconds."), Result.TotalDuration.GetValue(), MaxOneShotDuration));
				Result.TotalDuration.Reset();
				if (Result.SpawnDuration.GetValue() > MaxOneShotDuration)
				{
					Result.SpawnDuration.Reset();
				}
			}
		}
		return Result;
	}
}

const TCHAR* LexToString(ENiagaraPlaybackTypeReasonCode Code)
{
	switch (Code)
	{
		case ENiagaraPlaybackTypeReasonCode::SystemStateFinite:				return TEXT("SystemStateFinite");
		case ENiagaraPlaybackTypeReasonCode::SystemStateInfinite:			return TEXT("SystemStateInfinite");
		case ENiagaraPlaybackTypeReasonCode::SystemStateMissing:			return TEXT("SystemStateMissing");
		case ENiagaraPlaybackTypeReasonCode::SystemStateNotApplied:			return TEXT("SystemStateNotApplied");
		case ENiagaraPlaybackTypeReasonCode::EmitterFinite:					return TEXT("EmitterFinite");
		case ENiagaraPlaybackTypeReasonCode::EmitterInfiniteLoop:			return TEXT("EmitterInfiniteLoop");
		case ENiagaraPlaybackTypeReasonCode::EmitterInfiniteDuration:		return TEXT("EmitterInfiniteDuration");
		case ENiagaraPlaybackTypeReasonCode::EmitterFollowsEndlessSystem:	return TEXT("EmitterFollowsEndlessSystem");
		case ENiagaraPlaybackTypeReasonCode::EmitterEndedBySystem:			return TEXT("EmitterEndedBySystem");
		case ENiagaraPlaybackTypeReasonCode::EmitterOutlivesSystem:			return TEXT("EmitterOutlivesSystem");
		case ENiagaraPlaybackTypeReasonCode::ParticlesMayNeverDie:			return TEXT("ParticlesMayNeverDie");
		case ENiagaraPlaybackTypeReasonCode::CustomExecutionStateWriter:	return TEXT("CustomExecutionStateWriter");
		case ENiagaraPlaybackTypeReasonCode::LegacyLoopCountNotConstant:	return TEXT("LegacyLoopCountNotConstant");
		case ENiagaraPlaybackTypeReasonCode::MultipleStateModules:			return TEXT("MultipleStateModules");
		case ENiagaraPlaybackTypeReasonCode::NoStateModule:					return TEXT("NoStateModule");
		case ENiagaraPlaybackTypeReasonCode::InputNotConstant:				return TEXT("InputNotConstant");
		case ENiagaraPlaybackTypeReasonCode::InputUnreadable:				return TEXT("InputUnreadable");
		case ENiagaraPlaybackTypeReasonCode::NoEnabledEmitters:				return TEXT("NoEnabledEmitters");
		case ENiagaraPlaybackTypeReasonCode::MissingGraph:					return TEXT("MissingGraph");
		case ENiagaraPlaybackTypeReasonCode::SystemCompletesWhenUnused:	return TEXT("SystemCompletesWhenUnused");
		case ENiagaraPlaybackTypeReasonCode::EmitterWaitsForSystem:		return TEXT("EmitterWaitsForSystem");
		case ENiagaraPlaybackTypeReasonCode::ParticlesNeverDie:			return TEXT("ParticlesNeverDie");
	}
	return TEXT("Unknown");
}

const TCHAR* LexToString(ENiagaraPlaybackTypeEmitterClass Class)
{
	switch (Class)
	{
		case ENiagaraPlaybackTypeEmitterClass::Finite:			return TEXT("Finite");
		case ENiagaraPlaybackTypeEmitterClass::Endless:			return TEXT("Endless");
		case ENiagaraPlaybackTypeEmitterClass::Unclassified:	return TEXT("Unclassified");
	}
	return TEXT("Unknown");
}
