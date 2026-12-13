// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "HAL/Platform.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "AudioTest/AudioTestSignalGenerators.h"
#include "Containers/Map.h"
#include "Containers/UnrealString.h"
#include "DSP/AlignedBuffer.h"
#include "HAL/PlatformTime.h"
#include "MetasoundAudioBuffer.h"
#include "MetasoundDataReference.h"
#include "MetasoundDynamicInterfaceNodeConfiguration.h"
#include "MetasoundFrontendDataTypeRegistry.h"
#include "MetasoundFrontendDocument.h"
#include "MetasoundFrontendGraphBuilder.h"
#include "MetasoundFrontendNodeClassRegistry.h"
#include "MetasoundFrontendQuery.h"
#include "MetasoundFrontendRegistryKey.h"
#include "MetasoundFrontendSearchEngine.h"
#include "MetasoundLiteral.h"
#include "MetasoundLog.h"
#include "MetasoundNodeInterface.h"
#include "MetasoundNodeTestHarness.h"
#include "MetasoundOperatorSettings.h"
#include "MetasoundVertex.h"
#include "MetasoundVertexData.h"
#include "Misc/AutomationTest.h"
#include "Misc/Optional.h"
#include "StructUtils/InstancedStruct.h"
#include "Templates/Function.h"
#include "Templates/UniquePtr.h"
#include "UObject/Class.h"
#include "UObject/NameTypes.h"
#include "UObject/UnrealType.h"

// Setup the node DSP tests share: the settings every operator is built at, node creation straight from the registry, input
// binding, and the block calibration the perf tests time against. Split out so the node-agnostic sweep and the per-node
// directed tests can live in separate files without either one owning the other's helpers.
namespace MetasoundNodeTestsPrivate
{
	// How many times per second Execute() runs. Does not affect the per-sample math under test.
	constexpr float TestBlockRateInHz = 100.f;

	// One channel per FAudioBuffer, so tests feed a mono signal.
	constexpr uint16 MonoChannelCount = 1;

	// How many blocks an old-vs-new comparison runs before its outputs are checked. More than one so a node whose state only
	// diverges after the first block is still caught.
	constexpr int32 ComparisonNumBlocks = 4;

	// Warmup settles caches, then the timed iterations give a stable median.
	constexpr int32 PerfNumWarmupIterations = 8;
	constexpr int32 PerfNumIterations = 32;

	// Each iteration runs a batch sized to take about this long. Calibrating to a duration instead of a fixed count keeps
	// timing stable whether a block is cheap (Abs) or expensive (a reverb). The cap guards against runaway on cheap work.
	constexpr double PerfTargetIterationSeconds = 0.04;
	constexpr int32 PerfMaxBlocksPerIteration = 1 << 20; // 2^20

	inline const Metasound::FOperatorSettings& GetTestOperatorSettings()
	{
		// Match the signal generator sample rate so input and operator agree.
		static const Metasound::FOperatorSettings Settings{ static_cast<Metasound::FSampleRate>(AudioTest::SignalDefaults::SampleRate), TestBlockRateInHz };
		return Settings;
	}

	// Names one node to build, either pinned to an exact registration or tracking whatever is registered now. AtVersion and
	// AtHighestVersion are the two ways to make one, so a call site always states which of the two it meant.
	struct FNodeUnderTest
	{
		Metasound::FNodeClassName ClassName;

		// Unset means resolve the highest registered version at run time.
		TOptional<FMetasoundFrontendVersionNumber> Version;

		// Variant name to data type, and sub-interface name to instance count. Empty for a node whose class already names one shape.
		TMap<FName, FName> VariantSelections;
		TMap<FName, uint32> SubInterfaceCounts;

		// Property name to import text, for a custom configuration type.
		TMap<FName, FString> ConfigurationProperties;

		bool IsDynamicallyConfigured() const { return !VariantSelections.IsEmpty() || !SubInterfaceCounts.IsEmpty(); }
		bool IsConfigured() const { return IsDynamicallyConfigured() || !ConfigurationProperties.IsEmpty(); }
	};

	// Set a specific node version so a version bump cannot silently change what is being compared.
	inline FNodeUnderTest AtVersion(const Metasound::FNodeClassName& InClassName, int32 InMajorVersion, int32 InMinorVersion)
	{
		return FNodeUnderTest{ InClassName, FMetasoundFrontendVersionNumber{ InMajorVersion, InMinorVersion } };
	}

	// Tracks whatever version is registered now, for when a replacement node's version is still moving. The trade is that the
	// case no longer records what it verified, which is why CreateNativeNode reports the version it resolved to.
	inline FNodeUnderTest AtHighestVersion(const Metasound::FNodeClassName& InClassName)
	{
		return FNodeUnderTest{ InClassName };
	}

	// Pins a variant to one data type, so a node-config node stands in for one of the per-type registrations it replaces.
	inline FNodeUnderTest WithVariant(FNodeUnderTest InNode, const FName& InVariantName, const FName& InDataTypeName)
	{
		InNode.VariantSelections.Add(InVariantName, InDataTypeName);

		return InNode;
	}

	// Selects a configurable math node's operand pairing: "DataType" for the primary operand and Out, "OperandDataType" for
	// the additional operands. A like-typed pairing names the same type twice, and Audio by Float is Audio then Float. The
	// Operands count is pinned to one, the shape every per-type math registration had, rather than left to the class default.
	inline FNodeUnderTest WithPairing(FNodeUnderTest InNode, const FName& InPrimaryDataTypeName, const FName& InOperandDataTypeName)
	{
		FNodeUnderTest Node = WithVariant(WithVariant(MoveTemp(InNode), "DataType", InPrimaryDataTypeName), "OperandDataType", InOperandDataTypeName);
		Node.SubInterfaceCounts.Add(TEXT("Operands"), 1);
		return Node;
	}

	// Sets one property on a custom configuration type.
	inline FNodeUnderTest WithConfigurationProperty(FNodeUnderTest InNode, const FName& InPropertyName, const FString& InValue)
	{
		InNode.ConfigurationProperties.Add(InPropertyName, InValue);

		return InNode;
	}

	// Maps old indexed vertex names onto sub-interface instance naming. Instance 0 keeps the bare name, the rest are _1 upwards,
	// to remain consistent with TInterfaceConfigurationBuilder::SetNumSubInterfaces().
	inline TMap<FName, FName> MakeIndexedVertexRemap(const TCHAR* InOldNameFormat, const TCHAR* InNewBaseName, int32 InCount)
	{
		TMap<FName, FName> Remap;
		Remap.Reserve(InCount);

		const FName NewBaseName{ InNewBaseName };
		for (int32 Index = 0; Index < InCount; ++Index)
		{
			FName NewName = NewBaseName;
			if (Index > 0)
			{
				NewName.SetNumber(Index + 1);
			}

			Remap.Add(FName{ *FString::Format(InOldNameFormat, { Index }) }, NewName);
		}

		return Remap;
	}

	// How the shared inputs for an equivalence case are produced.
	enum class EEquivalenceInput : uint8
	{
		Fuzz,          // Fuzz every input through the registry (scalars, triggers, buffers, and so on).
		GeneratedSine  // Pin one audio input to a known waveform, then fuzz the rest.
	};

	// An input held at one value for the whole comparison, for a node whose default on that pin is a random seed or otherwise
	// makes two instances diverge, or whose type the fuzzer cannot drive, such as an enum. The literal is turned into a value of
	// the vertex's own data type through the registry, so a row never names a C++ type. Enums take their int32 value.
	struct FPinnedInput
	{
		FName Vertex;
		Metasound::FLiteral Value;
	};

	// One old-vs-new pair, shared by every test that sweeps the node table. Adding coverage is one row.
	struct FNodeEquivalenceCase
	{
		// Names the sub-test, so it must be unique and stable across runs.
		FString Description;

		// FMetasoundNodeMigrationSymmetryTest reads this half and nothing else, and skips a row that uses AtHighestVersion.
		// That lookup drops deprecated classes, so an unpinned old half stops resolving the moment its replacement lands.
		FNodeUnderTest OldNode;

		FNodeUnderTest NewNode;

		// Only float, FTime and FAudioBuffer outputs honor it, and zero compares every type exactly.
		// FMetasoundNodeMigrationSymmetryTest is the one test that ignores it and always compares exactly.
		float Tolerance = 0.f;

		EEquivalenceInput Input = EEquivalenceInput::Fuzz;

		// GeneratedSine cases only: the audio input vertex to bind the signal to (Abs uses "Input", Clamp uses "In").
		const TCHAR* AudioInputVertex = TEXT("Input");

		// Authored here rather than read off the registered node update, so a wrong rename fails the row instead of being followed.
		FNodeVertexRemap VertexRemap;

		// Inputs both nodes read at a fixed value instead of a fuzzed or default one. Honored by every test that sweeps the table,
		// migration symmetry included.
		TArray<FPinnedInput> PinnedInputs;
	};

	// The node pairs to check. A row whose replacement has landed points at it, configured to the shape the old registration
	// covered. The rest are still the same node on both sides. Point the new key at the replacement as each one lands.
	inline const TArray<FNodeEquivalenceCase>& GetEquivalenceCases()
	{
		static const TArray<FNodeEquivalenceCase> Cases = []()
		{
			TArray<FNodeEquivalenceCase> Result =
			{
				// The four Value.Value's registrations collapse onto one configurable node, so each row selects the Type
				// variant its old half is named for. At highest version since the replacement's version is still moving.
				{ TEXT("ValueInt32"), AtVersion({ "Value", "Value", "Int32" }, 1, 0), WithVariant(AtHighestVersion({ "UE", "Value", "" }), "Type", "Int32"), 0.f, EEquivalenceInput::Fuzz },
				{ TEXT("ValueFloat"), AtVersion({ "Value", "Value", "Float" }, 1, 0), WithVariant(AtHighestVersion({ "UE", "Value", "" }), "Type", "Float"), 0.f, EEquivalenceInput::Fuzz },
				{ TEXT("ValueBool"),  AtVersion({ "Value", "Value", "Bool" },  1, 0), WithVariant(AtHighestVersion({ "UE", "Value", "" }), "Type", "Bool"),  0.f, EEquivalenceInput::Fuzz },
				{ TEXT("ValueString"), AtVersion({ "Value", "Value", "String" }, 1, 0), WithVariant(AtHighestVersion({ "UE", "Value", "" }), "Type", "String"), 0.f, EEquivalenceInput::Fuzz },

				// The four AbsoluteValue.Abs registrations collapse onto one configurable node, so each row selects the DataType
				// variant its old half is named for. At highest version since the replacement's version is still moving.
				{ TEXT("AbsInt32"), AtVersion({ "AbsoluteValue", "Abs", "Int32" }, 1, 0), WithVariant(AtHighestVersion({ "UE", "Abs", "" }), "DataType", "Int32"), 0.f, EEquivalenceInput::Fuzz },
				{ TEXT("AbsFloat"), AtVersion({ "AbsoluteValue", "Abs", "Float" }, 1, 0), WithVariant(AtHighestVersion({ "UE", "Abs", "" }), "DataType", "Float"), 0.f, EEquivalenceInput::Fuzz },
				{ TEXT("AbsTime"),  AtVersion({ "AbsoluteValue", "Abs", "Time" },  1, 0), WithVariant(AtHighestVersion({ "UE", "Abs", "" }), "DataType", "Time"),  0.f, EEquivalenceInput::Fuzz },
				{ TEXT("AbsAudio"), AtVersion({ "AbsoluteValue", "Abs", "Audio" }, 1, 0), WithVariant(AtHighestVersion({ "UE", "Abs", "" }), "DataType", "Audio"), 0.f, EEquivalenceInput::GeneratedSine },

				// Trigger Compare shipped under namespace "TriggerCompare" with the operator name "Clamp", so the old halves name that. The
				// replacement's variant is "DataType", since "Type" is already the comparison input.
				{ TEXT("TriggerCompareInt32"), AtVersion({ "TriggerCompare", "Clamp", "Int32" }, 1, 0), WithVariant(AtHighestVersion({ "UE", "Trigger Compare", "" }), "DataType", "Int32"), 0.f, EEquivalenceInput::Fuzz },
				{ TEXT("TriggerCompareFloat"), AtVersion({ "TriggerCompare", "Clamp", "Float" }, 1, 0), WithVariant(AtHighestVersion({ "UE", "Trigger Compare", "" }), "DataType", "Float"), 0.f, EEquivalenceInput::Fuzz },
				{ TEXT("TriggerCompareBool"),  AtVersion({ "TriggerCompare", "Clamp", "Bool" },  1, 0), WithVariant(AtHighestVersion({ "UE", "Trigger Compare", "" }), "DataType", "Bool"),  0.f, EEquivalenceInput::Fuzz },

				// Clamp fuzzes its In/Min/Max inputs. The audio variant pins "In" to the sine and fuzzes Min/Max as noise buffers,
				// which puts the clamp range in an arbitrary order per sample. Both nodes still see the identical range.
				{ TEXT("ClampInt32"), AtVersion({ "Clamp", "Clamp", "Int32" }, 1, 0), WithVariant(AtHighestVersion({ "UE", "Clamp", "" }), "Type", "Int32"), 0.f, EEquivalenceInput::Fuzz },
				{ TEXT("ClampFloat"), AtVersion({ "Clamp", "Clamp", "Float" }, 1, 0), WithVariant(AtHighestVersion({ "UE", "Clamp", "" }), "Type", "Float"), 0.f, EEquivalenceInput::Fuzz },
				{ TEXT("ClampAudio"), AtVersion({ "Clamp", "Clamp", "Audio" }, 1, 0), WithVariant(AtHighestVersion({ "UE", "Clamp", "" }), "Type", "Audio"), 0.f, EEquivalenceInput::GeneratedSine, TEXT("In") },

				// Min and Max take two operands "A" and "B". The audio variants pin "A" to the sine and fuzz "B".
				{ TEXT("MinInt32"), AtVersion({ "Min", "Min", "Int32" }, 1, 0), WithVariant(AtHighestVersion({ "UE", "Min", "" }), "Type", "Int32"), 0.f, EEquivalenceInput::Fuzz },
				{ TEXT("MinFloat"), AtVersion({ "Min", "Min", "Float" }, 1, 0), WithVariant(AtHighestVersion({ "UE", "Min", "" }), "Type", "Float"), 0.f, EEquivalenceInput::Fuzz },
				{ TEXT("MinAudio"), AtVersion({ "Min", "Min", "Audio" }, 1, 0), WithVariant(AtHighestVersion({ "UE", "Min", "" }), "Type", "Audio"), 0.f, EEquivalenceInput::GeneratedSine, TEXT("A") },
				{ TEXT("MaxInt32"), AtVersion({ "Max", "Max", "Int32" }, 1, 0), WithVariant(AtHighestVersion({ "UE", "Max", "" }), "Type", "Int32"), 0.f, EEquivalenceInput::Fuzz },
				{ TEXT("MaxFloat"), AtVersion({ "Max", "Max", "Float" }, 1, 0), WithVariant(AtHighestVersion({ "UE", "Max", "" }), "Type", "Float"), 0.f, EEquivalenceInput::Fuzz },
				{ TEXT("MaxAudio"), AtVersion({ "Max", "Max", "Audio" }, 1, 0), WithVariant(AtHighestVersion({ "UE", "Max", "" }), "Type", "Audio"), 0.f, EEquivalenceInput::GeneratedSine, TEXT("A") },

				// All three Trigger On Value Change nodes use fuzz inputs for different value types to trigger the next pin when the value changes
				{ TEXT("TriggerOnValueChangeInt32"), AtVersion({ "UE", "Trigger On Value Change", "Int32" }, 1, 0), WithVariant(AtHighestVersion({ "UE", "Trigger On Value Change", "" }), "Type", "Int32"), 0.f, EEquivalenceInput::Fuzz },
				{ TEXT("TriggerOnValueChangeFloat"), AtVersion({ "UE", "Trigger On Value Change", "Float" }, 1, 0), WithVariant(AtHighestVersion({ "UE", "Trigger On Value Change", "" }), "Type", "Float"), 0.f, EEquivalenceInput::Fuzz },
				{ TEXT("TriggerOnValueChangeBool"),  AtVersion({ "UE", "Trigger On Value Change", "Bool" },  1, 0), WithVariant(AtHighestVersion({ "UE", "Trigger On Value Change", "" }), "Type", "Bool"),  0.f, EEquivalenceInput::Fuzz },

				// Delay shipped a block-rate FTime registration as {UE, Delay, Audio} and an audio-rate FAudioBuffer one as
				// {Delay, Delay, AudioBufferDelayTime}, both at 1.1, collapsing onto one Type variant on "Delay Time". Both rows pin
				// "In" to the sine and fuzz the rest, the delay time included, so the FTime row eases between delay lengths and the
				// FAudioBuffer row sets a new length every frame.
				{ TEXT("DelayTime"),  AtVersion({ "UE", "Delay", "Audio" }, 1, 1),                   WithVariant(AtHighestVersion({ "UE", "Delay", "" }), "Type", "Time"),  0.f, EEquivalenceInput::GeneratedSine, TEXT("In") },
				{ TEXT("DelayAudio"), AtVersion({ "Delay", "Delay", "AudioBufferDelayTime" }, 1, 1), WithVariant(AtHighestVersion({ "UE", "Delay", "" }), "Type", "Audio"), 0.f, EEquivalenceInput::GeneratedSine, TEXT("In") },

				// For AD and ADSR, only the output may be of type Audio, so fuzzed input always used.
				{ TEXT("ADEnvelopeFloat"), AtVersion({ "AD Envelope", "AD Envelope", "Float" }, 1, 0), WithVariant(AtHighestVersion({ "UE", "AD Envelope", "" }), "Type", "Float"), 0.f, EEquivalenceInput::Fuzz },
				{ TEXT("ADEnvelopeAudio"), AtVersion({ "AD Envelope", "AD Envelope", "Audio" }, 1, 0), WithVariant(AtHighestVersion({ "UE", "AD Envelope", "" }), "Type", "Audio"), 0.f, EEquivalenceInput::Fuzz },

				{ TEXT("ADSREnvelopeFloat"), AtVersion({ "ADSR Envelope", "ADSR Envelope", "Float" }, 1, 0), WithVariant(AtHighestVersion({ "UE", "ADSR Envelope", "" }), "Type", "Float"), 0.f, EEquivalenceInput::Fuzz },
				{ TEXT("ADSREnvelopeAudio"), AtVersion({ "ADSR Envelope", "ADSR Envelope", "Audio" }, 1, 0), WithVariant(AtHighestVersion({ "UE", "ADSR Envelope", "" }), "Type", "Audio"), 0.f, EEquivalenceInput::Fuzz },

				// Math nodes are version 1.1, namespace "UE", primary input "PrimaryOperand", output "Out". The int32 fuzz range
				// is bounded (see TTestTypeFuzzValue<int32>) so these binary ops cannot overflow or divide by zero. Audio variants
				// pin "PrimaryOperand" to the sine and fuzz the additional operand.
				// Add, Subtract, Multiply and Divide collapsed onto nodes whose DataType and OperandDataType variants pick the
				// operand pairing, so each row selects the pair its old class variant named. Add's Audio by Float pins the float as
				// well: a fuzzed float is at least 1e14 in magnitude, which swallows every sample of the sine and leaves a constant
				// output that cannot tell a dropped or inverted primary operand from a correct one.
				{ TEXT("AddFloat"),       AtVersion({ "UE", "Add", "Float" },          1, 1), WithPairing(AtHighestVersion({ "UE", "Add", "" }), "Float", "Float"), 0.f, EEquivalenceInput::Fuzz },
				{ TEXT("AddTime"),        AtVersion({ "UE", "Add", "Time" },           1, 1), WithPairing(AtHighestVersion({ "UE", "Add", "" }), "Time",  "Time"),  0.f, EEquivalenceInput::Fuzz },
				{ TEXT("AddInt32"),       AtVersion({ "UE", "Add", "Int32" },          1, 1), WithPairing(AtHighestVersion({ "UE", "Add", "" }), "Int32", "Int32"), 0.f, EEquivalenceInput::Fuzz },
				{ TEXT("AddAudio"),       AtVersion({ "UE", "Add", "Audio" },          1, 1), WithPairing(AtHighestVersion({ "UE", "Add", "" }), "Audio", "Audio"), 0.f, EEquivalenceInput::GeneratedSine, TEXT("PrimaryOperand") },
				{ TEXT("AddAudioFloat"),  AtVersion({ "UE", "Add", "Audio by Float" }, 1, 1), WithPairing(AtHighestVersion({ "UE", "Add", "" }), "Audio", "Float"), 0.f, EEquivalenceInput::GeneratedSine, TEXT("PrimaryOperand"), {}, { { TEXT("AdditionalOperands"), Metasound::FLiteral{ 0.25f } } } },

				{ TEXT("SubtractFloat"),  AtVersion({ "UE", "Subtract", "Float" }, 1, 1), WithPairing(AtHighestVersion({ "UE", "Subtract", "" }), "Float", "Float"), 0.f, EEquivalenceInput::Fuzz },
				{ TEXT("SubtractTime"),   AtVersion({ "UE", "Subtract", "Time" },  1, 1), WithPairing(AtHighestVersion({ "UE", "Subtract", "" }), "Time",  "Time"),  0.f, EEquivalenceInput::Fuzz },
				{ TEXT("SubtractInt32"),  AtVersion({ "UE", "Subtract", "Int32" }, 1, 1), WithPairing(AtHighestVersion({ "UE", "Subtract", "" }), "Int32", "Int32"), 0.f, EEquivalenceInput::Fuzz },
				{ TEXT("SubtractAudio"),  AtVersion({ "UE", "Subtract", "Audio" }, 1, 1), WithPairing(AtHighestVersion({ "UE", "Subtract", "" }), "Audio", "Audio"), 0.f, EEquivalenceInput::GeneratedSine, TEXT("PrimaryOperand") },

				// Multiply has no like-typed Time pairing, so its Time registration is Time by Float. Audio by Float stays fuzzed:
				// a gain scales the sine rather than swallowing it, so every sample still carries the primary operand.
				{ TEXT("MultiplyFloat"),      AtVersion({ "UE", "Multiply", "Float" },          1, 1), WithPairing(AtHighestVersion({ "UE", "Multiply", "" }), "Float", "Float"), 0.f, EEquivalenceInput::Fuzz },
				{ TEXT("MultiplyInt32"),      AtVersion({ "UE", "Multiply", "Int32" },          1, 1), WithPairing(AtHighestVersion({ "UE", "Multiply", "" }), "Int32", "Int32"), 0.f, EEquivalenceInput::Fuzz },
				{ TEXT("MultiplyAudio"),      AtVersion({ "UE", "Multiply", "Audio" },          1, 1), WithPairing(AtHighestVersion({ "UE", "Multiply", "" }), "Audio", "Audio"), 0.f, EEquivalenceInput::GeneratedSine, TEXT("PrimaryOperand") },
				{ TEXT("MultiplyAudioFloat"), AtVersion({ "UE", "Multiply", "Audio by Float" }, 1, 1), WithPairing(AtHighestVersion({ "UE", "Multiply", "" }), "Audio", "Float"), 0.f, EEquivalenceInput::GeneratedSine, TEXT("PrimaryOperand") },
				{ TEXT("MultiplyTimeFloat"),  AtVersion({ "UE", "Multiply", "Time by Float" },  1, 1), WithPairing(AtHighestVersion({ "UE", "Multiply", "" }), "Time",  "Float"), 0.f, EEquivalenceInput::Fuzz },

				// Divide has no like-typed Time pairing, so its Time registration is Time by Float. The fuzz never produces a zero
				// divisor, so the ByZero rows pin one: both nodes must then pass the dividend through rather than divide.
				{ TEXT("DivideFloat"),           AtVersion({ "UE", "Divide", "Float" },         1, 1), WithPairing(AtHighestVersion({ "UE", "Divide", "" }), "Float", "Float"), 0.f, EEquivalenceInput::Fuzz },
				{ TEXT("DivideInt32"),           AtVersion({ "UE", "Divide", "Int32" },         1, 1), WithPairing(AtHighestVersion({ "UE", "Divide", "" }), "Int32", "Int32"), 0.f, EEquivalenceInput::Fuzz },
				{ TEXT("DivideTimeFloat"),       AtVersion({ "UE", "Divide", "Time by Float" }, 1, 1), WithPairing(AtHighestVersion({ "UE", "Divide", "" }), "Time",  "Float"), 0.f, EEquivalenceInput::Fuzz },
				{ TEXT("DivideFloatByZero"),     AtVersion({ "UE", "Divide", "Float" },         1, 1), WithPairing(AtHighestVersion({ "UE", "Divide", "" }), "Float", "Float"), 0.f, EEquivalenceInput::Fuzz, TEXT("Input"), {}, { { TEXT("AdditionalOperands"), Metasound::FLiteral{ 0.0f } } } },
				{ TEXT("DivideInt32ByZero"),     AtVersion({ "UE", "Divide", "Int32" },         1, 1), WithPairing(AtHighestVersion({ "UE", "Divide", "" }), "Int32", "Int32"), 0.f, EEquivalenceInput::Fuzz, TEXT("Input"), {}, { { TEXT("AdditionalOperands"), Metasound::FLiteral{ 0 } } } },
				{ TEXT("DivideTimeFloatByZero"), AtVersion({ "UE", "Divide", "Time by Float" }, 1, 1), WithPairing(AtHighestVersion({ "UE", "Divide", "" }), "Time",  "Float"), 0.f, EEquivalenceInput::Fuzz, TEXT("Input"), {}, { { TEXT("AdditionalOperands"), Metasound::FLiteral{ 0.0f } } } },

				{ TEXT("ModuloInt32"),    AtVersion({ "UE", "Modulo", "Int32" },    1, 1), AtVersion({ "UE", "Modulo", "Int32" },    1, 1), 0.f, EEquivalenceInput::Fuzz },

				{ TEXT("PowerFloat"),     AtVersion({ "UE", "Power", "Float" },     1, 1), AtVersion({ "UE", "Power", "Float" },     1, 1), 0.f, EEquivalenceInput::Fuzz },

				{ TEXT("LogarithmFloat"), AtVersion({ "UE", "Logarithm", "Float" }, 1, 1), AtVersion({ "UE", "Logarithm", "Float" }, 1, 1), 0.f, EEquivalenceInput::Fuzz },
			};

			// Trigger Any shipped one registration per input count, "Trigger Any (N)" v1, all collapsing onto the configurable
			// node's Inputs sub-interface. Expanded rather than written out per count.
			constexpr int32 MinTriggerAnyInputs = 2;
			constexpr int32 MaxTriggerAnyInputs = 8;

			for (int32 NumInputs = MinTriggerAnyInputs; NumInputs <= MaxTriggerAnyInputs; ++NumInputs)
			{
				FNodeEquivalenceCase& Case = Result.AddDefaulted_GetRef();

				Case.Description = FString::Printf(TEXT("TriggerAny%d"), NumInputs);

				// The input count is in the class Name, so each count is its own old class.
				Case.OldNode = AtVersion({ "TriggerAny", FName{ *FString::Printf(TEXT("Trigger Any (%d)"), NumInputs) }, "" }, 1, 0);

				Case.NewNode = AtHighestVersion({ "UE", "Trigger Any", "" });
				Case.NewNode.SubInterfaceCounts.Add(TEXT("Inputs"), static_cast<uint32>(NumInputs));
				Case.VertexRemap.Inputs = MakeIndexedVertexRemap(TEXT("In {0}"), TEXT("In"), NumInputs);
			}

			// Perlin Noise shipped a float and an audio registration, both under Variant "Audio" with the rate in the Name, collapsing
			// onto one Type variant. Seed defaults to -1, which the operator replaces with a random value at reset and the fuzzer never
			// touches, so every row pins it or no two instances would agree.
			constexpr float PerlinNoiseTestSeed = 0.25f;

			struct FPerlinFloatRow { const TCHAR* Description; float X; };
			constexpr FPerlinFloatRow PerlinFloatRows[] =
			{
				{ TEXT("PerlinNoiseFloat"), 0.5f },           // Small enough that the seed shows. A fuzzed X near 1.8e19 swallows it.
				{ TEXT("PerlinNoiseFloatNegativeX"), -3.f },  // Lifted to FLT_MIN / 2.
				{ TEXT("PerlinNoiseFloatHugeX"), 3.0e38f },   // Clamped to FLT_MAX / 2, then the X plus Seed sum again by octave count.
			};

			for (const FPerlinFloatRow& Row : PerlinFloatRows)
			{
				FNodeEquivalenceCase& Case = Result.AddDefaulted_GetRef();
				Case.Description = Row.Description;
				Case.OldNode = AtVersion({ "UE", "Perlin Noise (float)", "Audio" }, 1, 0);
				Case.NewNode = WithVariant(AtHighestVersion({ "UE", "Perlin Noise", "" }), "Type", "Float");
				Case.PinnedInputs = { { TEXT("X"), Metasound::FLiteral{ Row.X } }, { TEXT("Seed"), Metasound::FLiteral{ PerlinNoiseTestSeed } } };
			}

			{
				FNodeEquivalenceCase& Case = Result.AddDefaulted_GetRef();
				Case.Description = TEXT("PerlinNoiseAudio");
				Case.OldNode = AtVersion({ "UE", "Perlin Noise (audio)", "Audio" }, 1, 0);
				Case.NewNode = WithVariant(AtHighestVersion({ "UE", "Perlin Noise", "" }), "Type", "Audio");
				Case.Input = EEquivalenceInput::GeneratedSine;
				Case.AudioInputVertex = TEXT("X");
				Case.PinnedInputs.Add({ TEXT("Seed"), Metasound::FLiteral{ PerlinNoiseTestSeed } });
			}

			// MIDI To Frequency shipped an int32 and a float registration under UE, Variant <Type>, collapsing onto one Type variant.
			// Fuzzed notes are almost always outside 0 to 127 and clamp to an end, so the pinned rows cover the in-range math too.
			// The int32 rows catch the old registration truncating its frequency to whole hertz (MIDI 61 is 277.18 Hz).
			struct FMIDIToFreqRow { const TCHAR* Description; const TCHAR* DataTypeName; TOptional<Metasound::FLiteral> MidiNote; };
			const FMIDIToFreqRow MIDIToFreqRows[] =
			{
				{ TEXT("MIDIToFreqInt32"),        TEXT("Int32"), {} },
				{ TEXT("MIDIToFreqInt32InRange"), TEXT("Int32"), Metasound::FLiteral{ 61 } },
				{ TEXT("MIDIToFreqFloat"),        TEXT("Float"), {} },
				{ TEXT("MIDIToFreqFloatInRange"), TEXT("Float"), Metasound::FLiteral{ 60.5f } },
			};

			for (const FMIDIToFreqRow& Row : MIDIToFreqRows)
			{
				FNodeEquivalenceCase& Case = Result.AddDefaulted_GetRef();
				Case.Description = Row.Description;
				Case.OldNode = AtVersion({ "UE", "MIDI To Frequency", Row.DataTypeName }, 1, 0);
				Case.NewNode = WithVariant(AtHighestVersion({ "UE", "MIDI To Frequency", "" }), "Type", Row.DataTypeName);
				if (Row.MidiNote.IsSet())
				{
					Case.PinnedInputs.Add({ TEXT("MIDI In"), *Row.MidiNote });
				}
			}

			// Print Log's four registrations collapse onto one Type variant on "Value To Log". It has no outputs, so the harness
			// compares the lines it logs. Trigger is pinned so every row logs, rather than a fuzzed empty trigger logging nothing.
			for (const TCHAR* DataTypeName : { TEXT("Int32"), TEXT("Float"), TEXT("Bool"), TEXT("String") })
			{
				FNodeEquivalenceCase& Case = Result.AddDefaulted_GetRef();
				Case.Description = FString::Printf(TEXT("PrintLog%s"), DataTypeName);
				Case.OldNode = AtVersion({ "Print Log", "Print Log", DataTypeName }, 1, 0);
				Case.NewNode = WithVariant(AtHighestVersion({ "UE", "Print Log", "" }), "Type", DataTypeName);
				Case.PinnedInputs.Add({ TEXT("Trigger"), Metasound::FLiteral{ true } });
			}

			// Trigger Accumulate shipped the same way, "Trigger Accumulate (N)" v1 from one input up, onto the configurable node's
			// Inputs sub-interface. Auto Reset and Out keep their names, so only the indexed inputs are remapped.
			constexpr int32 MinTriggerAccumulateInputs = 1;
			constexpr int32 MaxTriggerAccumulateInputs = 8;

			for (int32 NumInputs = MinTriggerAccumulateInputs; NumInputs <= MaxTriggerAccumulateInputs; ++NumInputs)
			{
				FNodeEquivalenceCase& Case = Result.AddDefaulted_GetRef();

				Case.Description = FString::Printf(TEXT("TriggerAccumulate%d"), NumInputs);

				// The input count is in the class Name, so each count is its own old class.
				Case.OldNode = AtVersion({ "TriggerAccumulator", FName{ *FString::Printf(TEXT("Trigger Accumulate (%d)"), NumInputs) }, "" }, 1, 0);

				Case.NewNode = AtHighestVersion({ "UE", "Trigger Accumulate", "" });
				Case.NewNode.SubInterfaceCounts.Add(TEXT("Inputs"), static_cast<uint32>(NumInputs));
				Case.VertexRemap.Inputs = MakeIndexedVertexRemap(TEXT("In {0}"), TEXT("In"), NumInputs);
			}

			// Trigger Select and Trigger Sequence shipped "<Name> (N)" v1 for two to eight outputs, onto the configurable node's
			// Outputs sub-interface. Only the indexed outputs are renamed.
			constexpr int32 MinTriggerOutputs = 2;
			constexpr int32 MaxTriggerOutputs = 8;

			for (int32 NumOutputs = MinTriggerOutputs; NumOutputs <= MaxTriggerOutputs; ++NumOutputs)
			{
				FNodeEquivalenceCase& Case = Result.AddDefaulted_GetRef();
				Case.Description = FString::Printf(TEXT("TriggerSelect%d"), NumOutputs);
				Case.OldNode = AtVersion({ "UE", FName{ *FString::Printf(TEXT("Trigger Select (%d)"), NumOutputs) }, "" }, 1, 0);
				Case.NewNode = AtHighestVersion({ "UE", "Trigger Select", "" });
				Case.NewNode.SubInterfaceCounts.Add(TEXT("Outputs"), static_cast<uint32>(NumOutputs));
				Case.VertexRemap.Outputs = MakeIndexedVertexRemap(TEXT("Out {0}"), TEXT("Out"), NumOutputs);

				// A fuzzed Index is almost always out of range, which triggers nothing. The last output is the one a wrong
				// count or remap loses first.
				Case.PinnedInputs.Add({ TEXT("Index"), Metasound::FLiteral{ NumOutputs - 1 } });
			}

			for (int32 NumOutputs = MinTriggerOutputs; NumOutputs <= MaxTriggerOutputs; ++NumOutputs)
			{
				FNodeEquivalenceCase& Case = Result.AddDefaulted_GetRef();
				Case.Description = FString::Printf(TEXT("TriggerSequence%d"), NumOutputs);
				Case.OldNode = AtVersion({ "UE", FName{ *FString::Printf(TEXT("Trigger Sequence (%d)"), NumOutputs) }, "" }, 1, 0);
				Case.NewNode = AtHighestVersion({ "UE", "Trigger Sequence", "" });
				Case.NewNode.SubInterfaceCounts.Add(TEXT("Outputs"), static_cast<uint32>(NumOutputs));
				Case.VertexRemap.Outputs = MakeIndexedVertexRemap(TEXT("Out {0}"), TEXT("Out"), NumOutputs);
			}

			// Trigger Route shipped "Trigger Route (<Type>, N)" v1 under Variant <Type>, for five data types and two to eight inputs,
			// onto the configurable node's Type variant and Inputs sub-interface. Each input pairs a Set trigger with the Value it
			// routes, so both indexed families are renamed, and the pairing makes a remap that permutes the instances route the
			// wrong value rather than pass. On Set and Value keep their names. The audio rows pin "Value 0" to the sine.
			constexpr int32 MinTriggerRouteInputs = 2;
			constexpr int32 MaxTriggerRouteInputs = 8;

			struct FTriggerRouteTypeRow { const TCHAR* DataTypeName; EEquivalenceInput Input; };
			constexpr FTriggerRouteTypeRow TriggerRouteTypeRows[] =
			{
				{ TEXT("Int32"), EEquivalenceInput::Fuzz },
				{ TEXT("Float"), EEquivalenceInput::Fuzz },
				{ TEXT("Time"),  EEquivalenceInput::Fuzz },
				{ TEXT("Bool"),  EEquivalenceInput::Fuzz },
				{ TEXT("Audio"), EEquivalenceInput::GeneratedSine },
			};

			for (const FTriggerRouteTypeRow& TypeRow : TriggerRouteTypeRows)
			{
				for (int32 NumInputs = MinTriggerRouteInputs; NumInputs <= MaxTriggerRouteInputs; ++NumInputs)
				{
					FNodeEquivalenceCase& Case = Result.AddDefaulted_GetRef();
					Case.Description = FString::Printf(TEXT("TriggerRoute%s%d"), TypeRow.DataTypeName, NumInputs);

					// Both the type and the count are in the class Name, and the type is the Variant as well.
					Case.OldNode = AtVersion({ "TriggerRoute", FName{ *FString::Printf(TEXT("Trigger Route (%s, %d)"), TypeRow.DataTypeName, NumInputs) }, TypeRow.DataTypeName }, 1, 0);

					Case.NewNode = WithVariant(AtHighestVersion({ "UE", "Trigger Route", "" }), TEXT("Type"), TypeRow.DataTypeName);
					Case.NewNode.SubInterfaceCounts.Add(TEXT("Inputs"), static_cast<uint32>(NumInputs));
					Case.VertexRemap.Inputs = MakeIndexedVertexRemap(TEXT("Set {0}"), TEXT("Set"), NumInputs);
					Case.VertexRemap.Inputs.Append(MakeIndexedVertexRemap(TEXT("Value {0}"), TEXT("Value"), NumInputs));

					Case.Input = TypeRow.Input;
					Case.AudioInputVertex = TEXT("Value 0");
				}
			}

			// Crossfade shipped under namespace "Crossfade" with the operator name "Trigger Route (<Type>, N)" v1, for float and
			// audio and two to eight inputs, onto the configurable node's Type variant and Inputs sub-interface. Crossfade Value and
			// Out keep their names, so only the indexed inputs are remapped.
			constexpr int32 MinCrossfadeInputs = 2;
			constexpr int32 MaxCrossfadeInputs = 8;

			// AudioInputVertex is not owned by the case, so the per-count names have to outlive it.
			static const TCHAR* const CrossfadeInputNames[] = { TEXT("In 0"), TEXT("In 1"), TEXT("In 2"), TEXT("In 3"), TEXT("In 4"), TEXT("In 5"), TEXT("In 6"), TEXT("In 7") };
			static_assert(UE_ARRAY_COUNT(CrossfadeInputNames) == MaxCrossfadeInputs);

			struct FCrossfadeTypeRow { const TCHAR* DataTypeName; EEquivalenceInput Input; };
			constexpr FCrossfadeTypeRow CrossfadeTypeRows[] =
			{
				{ TEXT("Float"), EEquivalenceInput::Fuzz },
				{ TEXT("Audio"), EEquivalenceInput::GeneratedSine },
			};

			for (const FCrossfadeTypeRow& TypeRow : CrossfadeTypeRows)
			{
				for (int32 NumInputs = MinCrossfadeInputs; NumInputs <= MaxCrossfadeInputs; ++NumInputs)
				{
					FNodeEquivalenceCase& Case = Result.AddDefaulted_GetRef();
					Case.Description = FString::Printf(TEXT("Crossfade%s%d"), TypeRow.DataTypeName, NumInputs);

					// Both the type and the count are in the class Name, and the type is the Variant as well.
					Case.OldNode = AtVersion({ "Crossfade", FName{ *FString::Printf(TEXT("Trigger Route (%s, %d)"), TypeRow.DataTypeName, NumInputs) }, TypeRow.DataTypeName }, 1, 0);

					Case.NewNode = WithVariant(AtHighestVersion({ "UE", "Crossfade", "" }), TEXT("Type"), TypeRow.DataTypeName);
					Case.NewNode.SubInterfaceCounts.Add(TEXT("Inputs"), static_cast<uint32>(NumInputs));
					Case.VertexRemap.Inputs = MakeIndexedVertexRemap(TEXT("In {0}"), TEXT("In"), NumInputs);

					// A fuzzed Crossfade Value is almost always clamped to one end, which hears a single input. Halfway between the
					// last two blends the pair a wrong count or remap loses first, and the audio rows put the sine on one of them.
					Case.PinnedInputs.Add({ TEXT("Crossfade Value"), Metasound::FLiteral{ static_cast<float>(NumInputs) - 1.5f } });

					static_assert(MinCrossfadeInputs >= 2);

					Case.Input = TypeRow.Input;
					Case.AudioInputVertex = CrossfadeInputNames[NumInputs - 2];
				}
			}

			// One row per data type and trigger type, since the fuzzer can't drive the Type enum. Audio rows pin Threshold
			// inside the sine's amplitude.
			struct FTriggerTypeRow { const TCHAR* Name; int32 Value; };
			constexpr FTriggerTypeRow TriggerTypeRows[] =
			{
				{ TEXT("RisingEdge"), 0 },   // EBufferTriggerType::RisingEdge
				{ TEXT("FallingEdge"), 1 },  // EBufferTriggerType::FallingEdge
				{ TEXT("AbsThreshold"), 2 }, // EBufferTriggerType::AbsThreshold
			};

			constexpr float TriggerOnThresholdAudioThreshold = AudioTest::SignalDefaults::Amplitude / 2.f;

			for (const TCHAR* DataType : { TEXT("Float"), TEXT("Int32"), TEXT("Audio") })
			{
				const bool bIsAudio = FCString::Strcmp(DataType, TEXT("Audio")) == 0;

				for (const FTriggerTypeRow& Row : TriggerTypeRows)
				{
					FNodeEquivalenceCase& Case = Result.AddDefaulted_GetRef();
					Case.Description = FString::Printf(TEXT("TriggerOnThreshold%s%s"), DataType, Row.Name);
					Case.OldNode = AtVersion({ "UE", "TriggerOnThreshold", DataType }, 1, 0);
					Case.NewNode = WithConfigurationProperty(AtHighestVersion({ "UE", "Trigger On Threshold", "" }), TEXT("DataType"), DataType);
					Case.PinnedInputs.Add({ TEXT("Type"), Metasound::FLiteral{ Row.Value } });

					if (bIsAudio)
					{
						Case.Input = EEquivalenceInput::GeneratedSine;
						Case.AudioInputVertex = TEXT("In");
						Case.PinnedInputs.Add({ TEXT("Threshold"), Metasound::FLiteral{ TriggerOnThresholdAudioThreshold } });
					}
				}
			}

			// Map Range shipped one registration per type as {MapRange, MapRange, <Type>} v1.0, collapsing onto one node whose
			// DataType configuration property picks the type. Every row pins Clamped so both branches are covered whatever the
			// fuzzer draws. The old Audio registration ignored Clamped and always clamped, which the replacement deliberately
			// fixes, so Audio rows pin Clamped on and there is no unclamped Audio row.
			auto AddMapRangeCase = [&Result](const TCHAR* InDescription, const TCHAR* InDataType, bool bInClamped) -> FNodeEquivalenceCase&
			{
				FNodeEquivalenceCase& Case = Result.AddDefaulted_GetRef();
				Case.Description = InDescription;
				Case.OldNode = AtVersion({ "MapRange", "MapRange", InDataType }, 1, 0);
				Case.NewNode = WithConfigurationProperty(AtHighestVersion({ "UE", "MapRange", "" }), TEXT("DataType"), InDataType);
				Case.PinnedInputs.Add({ TEXT("Clamped"), Metasound::FLiteral{ bInClamped } });

				return Case;
			};

			AddMapRangeCase(TEXT("MapRangeInt32Clamped"),   TEXT("Int32"), true);
			AddMapRangeCase(TEXT("MapRangeInt32Unclamped"), TEXT("Int32"), false);
			AddMapRangeCase(TEXT("MapRangeFloatClamped"),   TEXT("Float"), true);
			AddMapRangeCase(TEXT("MapRangeFloatUnclamped"), TEXT("Float"), false);

			{
				FNodeEquivalenceCase& Case = AddMapRangeCase(TEXT("MapRangeAudio"), TEXT("Audio"), true);
				Case.Input = EEquivalenceInput::GeneratedSine;
				Case.AudioInputVertex = TEXT("In");
			}

			// Fuzzed ranges almost always put In far outside them, so these rows pin the ranges and In to cover the interpolation
			// itself. The Int32 rows map 33 from 0..100 onto 0..7, which is 2.31, so a replacement that rounds instead of
			// truncating fails. The unclamped ones put In past In Range B to cover extrapolation.
			{
				FNodeEquivalenceCase& Case = AddMapRangeCase(TEXT("MapRangeInt32InRange"), TEXT("Int32"), true);
				Case.PinnedInputs.Append({
					{ TEXT("In"),          Metasound::FLiteral{ 33 } },
					{ TEXT("In Range A"),  Metasound::FLiteral{ 0 } },
					{ TEXT("In Range B"),  Metasound::FLiteral{ 100 } },
					{ TEXT("Out Range A"), Metasound::FLiteral{ 0 } },
					{ TEXT("Out Range B"), Metasound::FLiteral{ 7 } } });
			}

			{
				FNodeEquivalenceCase& Case = AddMapRangeCase(TEXT("MapRangeInt32OutOfRangeUnclamped"), TEXT("Int32"), false);
				Case.PinnedInputs.Append({
					{ TEXT("In"),          Metasound::FLiteral{ 133 } },
					{ TEXT("In Range A"),  Metasound::FLiteral{ 0 } },
					{ TEXT("In Range B"),  Metasound::FLiteral{ 100 } },
					{ TEXT("Out Range A"), Metasound::FLiteral{ 0 } },
					{ TEXT("Out Range B"), Metasound::FLiteral{ 7 } } });
			}

			{
				FNodeEquivalenceCase& Case = AddMapRangeCase(TEXT("MapRangeFloatInRange"), TEXT("Float"), true);
				Case.PinnedInputs.Append({
					{ TEXT("In"),          Metasound::FLiteral{ 0.25f } },
					{ TEXT("In Range A"),  Metasound::FLiteral{ 0.f } },
					{ TEXT("In Range B"),  Metasound::FLiteral{ 1.f } },
					{ TEXT("Out Range A"), Metasound::FLiteral{ 10.f } },
					{ TEXT("Out Range B"), Metasound::FLiteral{ 20.f } } });
			}

			{
				FNodeEquivalenceCase& Case = AddMapRangeCase(TEXT("MapRangeFloatOutOfRangeUnclamped"), TEXT("Float"), false);
				Case.PinnedInputs.Append({
					{ TEXT("In"),          Metasound::FLiteral{ 1.5f } },
					{ TEXT("In Range A"),  Metasound::FLiteral{ 0.f } },
					{ TEXT("In Range B"),  Metasound::FLiteral{ 1.f } },
					{ TEXT("Out Range A"), Metasound::FLiteral{ 10.f } },
					{ TEXT("Out Range B"), Metasound::FLiteral{ 20.f } } });
			}

			// Narrows In Range to half the sine's amplitude so each block crosses both the clamped and the linear part, and
			// inverts Out Range so a swapped A and B shows.
			{
				constexpr float MapRangeAudioInRange = AudioTest::SignalDefaults::Amplitude / 2.f;

				FNodeEquivalenceCase& Case = AddMapRangeCase(TEXT("MapRangeAudioInRange"), TEXT("Audio"), true);
				Case.Input = EEquivalenceInput::GeneratedSine;
				Case.AudioInputVertex = TEXT("In");
				Case.PinnedInputs.Append({
					{ TEXT("In Range A"),  Metasound::FLiteral{ -MapRangeAudioInRange } },
					{ TEXT("In Range B"),  Metasound::FLiteral{ MapRangeAudioInRange } },
					{ TEXT("Out Range A"), Metasound::FLiteral{ 1.f } },
					{ TEXT("Out Range B"), Metasound::FLiteral{ -1.f } } });
			}

			// Random has one registration per type as {UE, Random<Type>, ""} v1.1, collapsing onto one node whose DataType
			// configuration property picks the type. Seed defaults to -1, which seeds from the CPU cycle counter, so every row
			// pins it or no two instances would agree. Bool has no range, so it gets no Min/Max row.
			struct FRandomTypeRow { const TCHAR* DataTypeName; TOptional<Metasound::FLiteral> Min; TOptional<Metasound::FLiteral> Max; };
			const FRandomTypeRow RandomTypeRows[] =
			{
				{ TEXT("Int32"), Metasound::FLiteral{ -10 },  Metasound::FLiteral{ 10 } },
				{ TEXT("Float"), Metasound::FLiteral{ -2.f }, Metasound::FLiteral{ 3.f } },
				{ TEXT("Bool"),  {},                          {} },
				{ TEXT("Time"),  Metasound::FLiteral{ 0.5f }, Metasound::FLiteral{ 4.f } },
			};

			auto AddRandomCase = [&Result](const FString& InDescription, const TCHAR* InDataType) -> FNodeEquivalenceCase&
			{
				constexpr int32 RandomTestSeed = 1234;

				FNodeEquivalenceCase& Case = Result.AddDefaulted_GetRef();
				Case.Description = InDescription;
				Case.OldNode = AtVersion({ "UE", FName{ *FString::Printf(TEXT("Random%s"), InDataType) }, "" }, 1, 1);
				Case.NewNode = WithConfigurationProperty(AtHighestVersion({ "UE", "Random", "" }), TEXT("DataType"), InDataType);
				Case.PinnedInputs.Add({ TEXT("Seed"), Metasound::FLiteral{ RandomTestSeed } });

				return Case;
			};

			for (const FRandomTypeRow& Row : RandomTypeRows)
			{
				// Fuzzed Next and Reset, so the sequence advances and rewinds on whichever blocks the fuzzer triggers.
				AddRandomCase(FString::Printf(TEXT("Random%s"), Row.DataTypeName), Row.DataTypeName);

				// Next on every block, so every block draws and a stream that advances differently shows on the first one.
				{
					FNodeEquivalenceCase& Case = AddRandomCase(FString::Printf(TEXT("Random%sNextEveryBlock"), Row.DataTypeName), Row.DataTypeName);
					Case.PinnedInputs.Add({ TEXT("Next"), Metasound::FLiteral{ true } });
				}

				// Reset and Next on every block, so each block rewinds and then draws, which covers the reset-before-next
				// ordering within one block.
				{
					FNodeEquivalenceCase& Case = AddRandomCase(FString::Printf(TEXT("Random%sResetEveryBlock"), Row.DataTypeName), Row.DataTypeName);
					Case.PinnedInputs.Append({
						{ TEXT("Next"),  Metasound::FLiteral{ true } },
						{ TEXT("Reset"), Metasound::FLiteral{ true } } });
				}

				// Fuzzed bounds are almost always huge or inverted, so this row pins a small range to cover the draw itself.
				if (Row.Min.IsSet() && Row.Max.IsSet())
				{
					FNodeEquivalenceCase& Case = AddRandomCase(FString::Printf(TEXT("Random%sInRange"), Row.DataTypeName), Row.DataTypeName);
					Case.PinnedInputs.Append({
						{ TEXT("Next"), Metasound::FLiteral{ true } },
						{ TEXT("Min"),  *Row.Min },
						{ TEXT("Max"),  *Row.Max } });
				}
			}

			return Result;
		}();

		return Cases;
	}

	// Resolves a node under test to the registry key to build from. Returns an invalid key when nothing matches, which for
	// AtHighestVersion also covers every registered version being flagged deprecated, since the search engine filters those
	// out. That is the expected miss for the old half of a migration pair once the migration lands.
	inline Metasound::Frontend::FNodeClassRegistryKey ResolveNodeKey(const FNodeUnderTest& InNode)
	{
		using namespace Metasound::Frontend;

		const FMetasoundFrontendClassName ClassName{ InNode.ClassName };

		if (InNode.Version.IsSet())
		{
			return FNodeClassRegistryKey{ EMetasoundFrontendClassType::External, ClassName, *InNode.Version };
		}

#if WITH_EDITORONLY_DATA
		FMetaSoundClassInfo ClassInfo;
		if (ISearchEngine::Get().FindClassWithHighestVersion(ClassName, ClassInfo))
		{
			return ClassInfo.ToRegistryKey();
		}
#else // WITH_EDITORONLY_DATA
		// FindClassWithHighestVersion is editor only, so a non-editor build can only honor an explicit version.
		UE_LOGF(LogMetaSound, Error, "Resolving the highest registered version of '%ls' needs editor-only data. Pin a version with AtVersion instead.", *ClassName.ToString());
#endif // WITH_EDITORONLY_DATA

		return FNodeClassRegistryKey::GetInvalid();
	}

	// Whether InNode's class is registered at the version it resolves to.
	inline bool IsNodeClassRegistered(const FNodeUnderTest& InNode)
	{
		using namespace Metasound;
		using namespace Metasound::Frontend;

		const FNodeClassRegistryKey Key = ResolveNodeKey(InNode);
		if (!Key.IsValid())
		{
			return false;
		}

		// A registered class always exposes a default vertex interface.
		FVertexInterface VertexInterface;

		return INodeClassRegistry::GetChecked().FindDefaultVertexInterface(Key, VertexInterface);
	}

	// Whether a class needs a configuration to name one instantiation, and whether the case could supply one.
	enum class ENodeConfigurationResult : uint8
	{
		Unconfigured, // The class registers no configuration, so its default instantiation is the only shape it has.
		Configured,   // The class registers one, carrying whatever shape the case named.
		Failed        // The case named a shape the class cannot carry. Already reported as a test error.
	};

	// Builds the configuration that resolves InNode to one shape. Sourced from the registry so its script struct always matches
	// the class, then filled with the case's variant selections and sub-interface counts.
	inline ENodeConfigurationResult MakeNodeConfiguration(FAutomationTestBase& InTest, const Metasound::Frontend::FNodeClassRegistryKey& InKey,
		const FNodeUnderTest& InNode, TInstancedStruct<FMetaSoundFrontendNodeConfiguration>& OutConfiguration)
	{
		using namespace Metasound::Frontend;

		OutConfiguration = INodeClassRegistry::GetChecked().CreateFrontendNodeConfiguration(InKey);
		if (!OutConfiguration.IsValid())
		{
			if (InNode.IsConfigured())
			{
				InTest.AddError(FString::Printf(TEXT("%s registers no node configuration, so the configuration this case names cannot be applied"), *InKey.ToString()));

				return ENodeConfigurationResult::Failed;
			}

			return ENodeConfigurationResult::Unconfigured;
		}

		// Only a dynamic interface configuration carries selections.
		if (InNode.IsDynamicallyConfigured())
		{
			FMetaSoundDynamicInterfaceNodeConfiguration* DynamicConfiguration = OutConfiguration.GetMutablePtr<FMetaSoundDynamicInterfaceNodeConfiguration>();
			if (!DynamicConfiguration)
			{
				InTest.AddError(FString::Printf(TEXT("%s does not register a dynamic interface node configuration, so its variants and sub-interfaces cannot be selected"), *InKey.ToString()));

				return ENodeConfigurationResult::Failed;
			}

			DynamicConfiguration->VariantSelections = InNode.VariantSelections;
			DynamicConfiguration->SubInterfaceCounts = InNode.SubInterfaceCounts;
		}

		const UScriptStruct* ConfigurationStruct = OutConfiguration.GetScriptStruct();
		for (const TPair<FName, FString>& Property : InNode.ConfigurationProperties)
		{
			const FProperty* ConfigurationProperty = ConfigurationStruct->FindPropertyByName(Property.Key);
			if (!ConfigurationProperty
				|| !ConfigurationProperty->ImportText_InContainer(*Property.Value, OutConfiguration.GetMutableMemory(), nullptr, PPF_None))
			{
				InTest.AddError(FString::Printf(TEXT("%s's configuration %s cannot set property '%s' to '%s'"),
					*InKey.ToString(), *ConfigurationStruct->GetName(), *Property.Key.ToString(), *Property.Value));

				return ENodeConfigurationResult::Failed;
			}
		}

		return ENodeConfigurationResult::Configured;
	}

	// Resolves InNode, records the key it resolved to so the test report says which version actually ran, then pulls that node
	// straight from the registry with no Builder or document, so a test can drive one operator in isolation. Adds a test error
	// naming which step failed, so a caller only has to check the result for null.
	inline TUniquePtr<Metasound::INode> CreateNativeNode(FAutomationTestBase& InTest, const FNodeUnderTest& InNode)
	{
		using namespace Metasound;
		using namespace Metasound::Frontend;

		const FNodeClassRegistryKey Key = ResolveNodeKey(InNode);
		if (!Key.IsValid())
		{
			InTest.AddError(FString::Printf(TEXT("No node class registered for '%s' at %s"), *InNode.ClassName.ToString(),
				InNode.Version.IsSet() ? TEXT("the requested version") : TEXT("any non-deprecated version")));

			return TUniquePtr<INode>();
		}

		InTest.AddInfo(FString::Printf(TEXT("Resolved '%s' to %s"), *InNode.ClassName.ToString(), *Key.ToString()));

		TInstancedStruct<FMetaSoundFrontendNodeConfiguration> Configuration;
		const ENodeConfigurationResult ConfigurationResult = MakeNodeConfiguration(InTest, Key, InNode, Configuration);
		if (ConfigurationResult == ENodeConfigurationResult::Failed)
		{
			// MakeNodeConfiguration already logged what the case asked for that the class could not carry.
			return TUniquePtr<INode>();
		}

		// A class with no configuration has one default instantiation and is built straight from it. NodeTest::CreateConfiguredNode
		// ensures on an empty configuration, so those classes must not go through it.
		if (ConfigurationResult == ENodeConfigurationResult::Unconfigured)
		{
			INodeClassRegistry& Registry = INodeClassRegistry::GetChecked();

			FVertexInterface VertexInterface;
			if (!Registry.FindDefaultVertexInterface(Key, VertexInterface))
			{
				InTest.AddError(FString::Printf(TEXT("%s is registered but exposes no default vertex interface"), *Key.ToString()));

				return TUniquePtr<INode>();
			}

			TUniquePtr<INode> Node = Registry.CreateNode(Key, FNodeData{ "TestNode", FGuid(), MoveTemp(VertexInterface) });
			if (!Node.IsValid())
			{
				InTest.AddError(FString::Printf(TEXT("The registry declined to create a node for %s"), *Key.ToString()));
			}

			return Node;
		}

		// Name the shape rather than count its entries: "1 sub-interface count(s)" reads the same for Trigger Any at two inputs
		// and at eight, which is exactly the distinction the count-varying cases turn on.
		check(Configuration.IsValid());
		FString ConfigurationText;
		Configuration.GetScriptStruct()->ExportText(ConfigurationText, Configuration.GetMemory(), nullptr, nullptr, PPF_None, nullptr);
		InTest.AddInfo(FString::Printf(TEXT("Configuring %s with %s"), *Key.ToString(), *ConfigurationText));

		// Resolves the vertex interface for the named shape and carries the configuration's operator data onto the node. A
		// misspelled variant or sub-interface name is ignored rather than rejected and an out-of-range count is clamped to the
		// declared range, so a mis-authored shape surfaces downstream as a vertex mismatch rather than here.
		TUniquePtr<INode> Node = NodeTest::CreateConfiguredNode(Key, Configuration, "TestNode", FGuid());
		if (!Node.IsValid())
		{
			InTest.AddError(FString::Printf(TEXT("The registry declined to create a node for %s in the requested shape"), *Key.ToString()));
		}

		return Node;
	}

	// Copies InSignal into the node's audio input vertex so the operator reads exactly this signal. The vertex name varies
	// per node (Abs uses "Input", Clamp uses "In"). Returns false when that name is not an input on the node.
	// The harness turns a false return into a test failure.
	// Must run before CreateDefaultsIfNotBound, because BindReadVertex adopts an already-set reference instead of binding ours.
	inline bool BindAudioSignal(const Audio::FAlignedFloatBuffer& InSignal, Metasound::FInputVertexInterfaceData& InInputData, const Metasound::FOperatorSettings& InSettings, const TCHAR* InInputVertex = TEXT("Input"))
	{
		using namespace Metasound;

		TDataWriteReference<FAudioBuffer> InputBuffer = TDataWriteReference<FAudioBuffer>::CreateNew(InSettings);
		const TArrayView<float> InputView = InputBuffer->GetOrCreateView();
		checkf(InSignal.Num() <= InputView.Num(), TEXT("Test signal of %d samples does not fit a block of %d samples"), InSignal.Num(), InputView.Num());
		FMemory::Memcpy(InputView.GetData(), InSignal.GetData(), InSignal.Num() * sizeof(float));
		InInputData.BindReadVertex(InInputVertex, InputBuffer);

		if (!InInputData.IsVertexBound(InInputVertex))
		{
			UE_LOGF(LogMetaSound, Error, "Could not bind the test signal to input vertex '%ls': the node has no input with that name.", InInputVertex);

			return false;
		}

		return true;
	}

	// Binds each pinned input as a Value reference of its vertex's own data type, built through the registry the way the engine
	// builds defaults, and returns false after logging for a vertex the node lacks or a literal its type does not accept, which
	// the harness turns into a test failure. Must run before CreateDefaultsIfNotBound, which leaves an already bound vertex alone.
	inline bool BindPinnedInputs(const TArray<FPinnedInput>& InPinnedInputs, Metasound::FInputVertexInterfaceData& InInputData, const Metasound::FOperatorSettings& InSettings)
	{
		using namespace Metasound;
		using namespace Metasound::Frontend;

		for (const FPinnedInput& PinnedInput : InPinnedInputs)
		{
			if (!InInputData.Contains(PinnedInput.Vertex))
			{
				UE_LOGF(LogMetaSound, Error, "Could not pin input vertex '%ls': the node has no input with that name.", *PinnedInput.Vertex.ToString());

				return false;
			}

			const FName DataTypeName = InInputData.GetVertex(PinnedInput.Vertex).DataTypeName;
			const IDataTypeRegistry& Registry = IDataTypeRegistry::Get();
			if (!Registry.IsRegistered(DataTypeName))
			{
				UE_LOGF(LogMetaSound, Error, "Could not pin input vertex '%ls': its data type '%ls' is not registered.",
					*PinnedInput.Vertex.ToString(), *DataTypeName.ToString());

				return false;
			}

			if (!Registry.IsLiteralTypeSupported(DataTypeName, PinnedInput.Value.GetType()))
			{
				UE_LOGF(LogMetaSound, Error, "Could not pin input vertex '%ls': its data type '%ls' cannot be built from the literal %ls.",
					*PinnedInput.Vertex.ToString(), *DataTypeName.ToString(), *LexToString(PinnedInput.Value));

				return false;
			}

			const TOptional<FAnyDataReference> PinnedValue = Registry.CreateDataReference(DataTypeName, EDataReferenceAccessType::Value, PinnedInput.Value, InSettings);
			if (!PinnedValue.IsSet())
			{
				UE_LOGF(LogMetaSound, Error, "Could not pin input vertex '%ls': the registry did not build a '%ls' from the literal %ls.",
					*PinnedInput.Vertex.ToString(), *DataTypeName.ToString(), *LexToString(PinnedInput.Value));

				return false;
			}

			InInputData.SetVertex(PinnedInput.Vertex, *PinnedValue);
			if (!InInputData.IsVertexBound(PinnedInput.Vertex))
			{
				UE_LOGF(LogMetaSound, Error, "Could not pin input vertex '%ls'.", *PinnedInput.Vertex.ToString());

				return false;
			}
		}

		return true;
	}

	// The initializer for a case's pinned inputs alone, which is all migration symmetry binds. 
	inline FInputInitializer MakePinnedInputInitializer(const FNodeEquivalenceCase& InCase)
	{
		// Copied so the initializer does not depend on the case outliving it.
		return [PinnedInputs = InCase.PinnedInputs](Metasound::FInputVertexInterfaceData& InInputData, const Metasound::FOperatorSettings& InBindSettings)
		{
			return BindPinnedInputs(PinnedInputs, InInputData, InBindSettings);
		};
	}

	// The initializer for the equivalence sweep: the case's pinned inputs first, then for a GeneratedSine case one block of
	// sine on its audio input vertex. 
	inline FInputInitializer MakeCaseInputInitializer(const FNodeEquivalenceCase& InCase, const Metasound::FOperatorSettings& InSettings)
	{
		if (InCase.Input == EEquivalenceInput::Fuzz)
		{
			return MakePinnedInputInitializer(InCase);
		}

		Audio::FAlignedFloatBuffer Signal;
		AudioTest::GenerateSineWave(Signal, InSettings.GetNumFramesPerBlock(), MonoChannelCount);

		return [PinnedInputs = InCase.PinnedInputs, Signal = MoveTemp(Signal), AudioInputVertex = InCase.AudioInputVertex](Metasound::FInputVertexInterfaceData& InInputData, const Metasound::FOperatorSettings& InBindSettings)
		{
			return BindPinnedInputs(PinnedInputs, InInputData, InBindSettings) && BindAudioSignal(Signal, InInputData, InBindSettings, AudioInputVertex);
		};
	}

	// Doubles the batch until one takes at least PerfTargetIterationSeconds (or hits the cap), then returns that count.
	inline int32 CalibrateBlockCount(TFunctionRef<void()> InRunOneBlock)
	{
		int32 BlocksPerIteration = 1;
		while (BlocksPerIteration < PerfMaxBlocksPerIteration)
		{
			const double StartSeconds = FPlatformTime::Seconds();
			for (int32 Block = 0; Block < BlocksPerIteration; ++Block)
			{
				InRunOneBlock();
			}

			if (FPlatformTime::Seconds() - StartSeconds >= PerfTargetIterationSeconds)
			{
				break;
			}

			BlocksPerIteration *= 2;
		}

		return BlocksPerIteration;
	}
}

#endif // WITH_DEV_AUTOMATION_TESTS
