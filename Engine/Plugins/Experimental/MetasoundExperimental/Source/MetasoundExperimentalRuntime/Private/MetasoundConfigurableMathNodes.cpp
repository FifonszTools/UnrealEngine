// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "MetasoundConfigurableMathNodes.h"

#include "Algo/AllOf.h"
#include "Algo/AnyOf.h"
#include "DSP/AlignedBuffer.h"
#include "DSP/FloatArrayMath.h"
#include "HAL/UnrealMemory.h"
#include "Internationalization/Text.h"
#include "Math/NumericLimits.h"
#include "Math/UnrealMathUtility.h"
#include "MetasoundAudioBuffer.h"
#include "MetasoundBasicNode.h"
#include "MetasoundBuilderInterface.h"
#include "MetasoundConfigurableMathNodeOptions.h"
#include "MetasoundConfigurableNodeUpdate.h"
#include "MetasoundDataFactory.h"
#include "MetasoundDataReference.h"
#include "MetasoundDataTypeGetTraits.h"
#include "MetasoundDynamicInterfaceNodeUpdate.h"
#include "MetasoundExecutableOperator.h"
#include "MetasoundExperimentalNodeUpdates.h"
#include "MetasoundLiteral.h"
#include "MetasoundLog.h"
#include "MetasoundNodeRegistrationMacro.h"
#include "MetasoundParamHelper.h"
#include "MetasoundPrimitives.h"
#include "MetasoundStandardNodesCategories.h"
#include "MetasoundTime.h"
#include "MetasoundVertex.h"
#include "MetasoundVertexData.h"

#define LOCTEXT_NAMESPACE "MetasoundExperimental_ConfigurableMathNodes"

namespace Metasound::Experimental
{
	namespace ConfigurableMathNodesPrivate
	{
		// Match the UE.<Operator> registrations, so migrated nodes keep their connections.
		METASOUND_PARAM(PrimaryOperand, "PrimaryOperand", "Initial operand");
		METASOUND_PARAM(AdditionalOperands, "AdditionalOperands", "Additional operand(s)");
		METASOUND_PARAM(OutputValue, "Out", "Math operation result.");

		// The additional operands are a sub-interface holding the AdditionalOperands vertex. Instance 0 keeps the bare vertex
		// name, so a node saved with one operand keeps its connections, and instance N is AdditionalOperands_N.
		const FLazyName OperandsSubInterfaceName{ "Operands" };

		// The operand pairing as two variants, since Audio by Float and Time by Float give the operands different types.
		// The primary operand and Out share DataType.
		const FLazyName PrimaryVariantName{ "DataType" };
		const FLazyName OperandVariantName{ "OperandDataType" };

		// The Operands sub-interface's range and default.
		constexpr uint32 MinAdditionalOperands = 1;
		constexpr uint32 MaxAdditionalOperands = 32;
		constexpr uint32 DefaultAdditionalOperands = 1;

		static_assert(MinAdditionalOperands >= 1);
		static_assert(MaxAdditionalOperands >= MinAdditionalOperands);
		static_assert(MaxAdditionalOperands <= INT32_MAX);

		template<typename InPrimaryType, typename InOperandType>
		struct TPairing
		{
			using PrimaryType = InPrimaryType;
			using OperandType = InOperandType;
		};

		// Carries the data types a variant supports, in chooser order.
		template<typename... Ts>
		struct TTypeList
		{
		};

		struct FPairingTypeNames
		{
			FName Primary;
			FName Operand;
		};

		template<typename PairingType>
		FPairingTypeNames GetPairingTypeNames()
		{
			return { GetMetasoundDataTypeName<typename PairingType::PrimaryType>(), GetMetasoundDataTypeName<typename PairingType::OperandType>() };
		}

		static void SetPairingSelections(const FPairingTypeNames& InPairing, TMap<FName, FName>& InOutSelections)
		{
			InOutSelections.Add(FName(PrimaryVariantName), InPairing.Primary);
			InOutSelections.Add(FName(OperandVariantName), InPairing.Operand);
		}

		struct FPairingTooltips
		{
			FText PrimaryOperand;
			FText AdditionalOperands;
			FText Output;
		};

		template<typename OpType>
		FMetasoundFrontendClassName GetClassName()
		{
			return FMetasoundFrontendClassName{ "UE", OpType::GetOperatorName(), "" };
		}

		// The data type, or "<Primary> by <Operand>" for mixed types, as in the UE.<Operator> class variants.
		template<typename PairingType>
		FName GetPairingName()
		{
			using PrimaryType = typename PairingType::PrimaryType;
			using OperandType = typename PairingType::OperandType;

			if constexpr (std::is_same_v<PrimaryType, OperandType>)
			{
				return GetMetasoundDataTypeName<PrimaryType>();
			}
			else
			{
				return *FString::Printf(TEXT("%s by %s"), *GetMetasoundDataTypeString<PrimaryType>(), *GetMetasoundDataTypeString<OperandType>());
			}
		}

		// InValue as a literal of the operand's type, or no literal for Audio, which cannot take a default. Time takes seconds.
		template<typename DataType>
		FLiteral MakeOperandDefault(int32 InValue)
		{
			if constexpr (std::is_same_v<DataType, FAudioBuffer>)
			{
				return FLiteral();
			}
			else if constexpr (std::is_same_v<DataType, FTime>)
			{
				return FLiteral(static_cast<float>(InValue));
			}
			else
			{
				return FLiteral(static_cast<DataType>(InValue));
			}
		}

		// The additional operands, in the order they are applied to the primary operand.
		template<typename OperandType>
		using TOperands = TConstArrayView<TDataReadReference<OperandType>>;

		// Copies the primary buffer into OutResult, then hands each operand's view and the output view to InCombine, in order.
		// Unwritten inputs read as silence, as the UE.<Operator> (Audio) registrations did, and a block size mismatch zeros the
		// output instead.
		template<typename CombineFuncType>
		void CombineAudioBuffers(const FAudioBuffer& InPrimaryOperand, TOperands<FAudioBuffer> InAdditionalOperands, FAudioBuffer& OutResult, CombineFuncType&& InCombine)
		{
			const TArrayView<const float> PrimaryView = InPrimaryOperand.GetViewOrSilence();
			const TArrayView<float> OutView = OutResult.GetOrCreateView();
			const int32 NumSamples = PrimaryView.Num();
			if (!ensure(NumSamples == OutView.Num()))
			{
				OutResult.Zero();

				return;
			}

			FMemory::Memcpy(OutView.GetData(), PrimaryView.GetData(), sizeof(float) * NumSamples);

			for (const TDataReadReference<FAudioBuffer>& AdditionalOperand : InAdditionalOperands)
			{
				const TArrayView<const float> OperandView = AdditionalOperand->GetViewOrSilence();
				if (!ensure(NumSamples == OperandView.Num()))
				{
					OutResult.Zero();

					return;
				}

				InCombine(OperandView, OutView);
			}
		}

		// Applies each operand to OutResult in order, starting from the primary operand.
		template<typename PrimaryType, typename OperandType, typename ApplyFuncType>
		void FoldOperands(const PrimaryType& InPrimaryOperand, TOperands<OperandType> InAdditionalOperands, PrimaryType& OutResult, ApplyFuncType&& InApply)
		{
			OutResult = InPrimaryOperand;
			for (const TDataReadReference<OperandType>& AdditionalOperand : InAdditionalOperands)
			{
				InApply(OutResult, *AdditionalOperand);
			}
		}

		// Add's pairings, tooltips and arithmetic, as UE.Add registered them.
		struct FAddOp
		{
			static const TCHAR* GetOperatorName()
			{
				return TEXT("Add");
			}

			static FText GetDisplayName()
			{
				return METASOUND_LOCTEXT("AddNodeName", "Add");
			}

			static FText GetDescription()
			{
				return METASOUND_LOCTEXT("AddNodeDescription", "Adds operands. Audio is added sample by sample.");
			}

			static TArray<FText> GetKeywords()
			{
				return { METASOUND_LOCTEXT("AddKeyword", "+") };
			}

			// Calls InFunc for each pairing UE.Add shipped, in chooser order, until it returns true.
			template<typename FuncType>
			static bool ForEachPairing(FuncType&& InFunc)
			{
				return InFunc.template operator()<TPairing<float, float>>()
					|| InFunc.template operator()<TPairing<int32, int32>>()
					|| InFunc.template operator()<TPairing<FTime, FTime>>()
					|| InFunc.template operator()<TPairing<FAudioBuffer, FAudioBuffer>>()
					|| InFunc.template operator()<TPairing<FAudioBuffer, float>>();
			}

			// The data types ForEachPairing gives each variant, in chooser order. CheckTypeListsMatchPairings keeps them in step.
			using FPrimaryTypes = TTypeList<float, int32, FTime, FAudioBuffer>;
			using FOperandTypes = TTypeList<float, int32, FTime, FAudioBuffer>;

			// Add keeps nothing between blocks.
			template<typename PrimaryType, typename OperandType>
			struct TState
			{
			};

			// Zero for every operand, as UE.Add registered them.
			template<typename DataType>
			static FLiteral GetOperandDefault()
			{
				return MakeOperandDefault<DataType>(0);
			}

			template<typename PairingType>
			static FPairingTooltips GetTooltips()
			{
				using PrimaryType = typename PairingType::PrimaryType;
				using OperandType = typename PairingType::OperandType;

				if constexpr (std::is_same_v<PrimaryType, FAudioBuffer> && std::is_same_v<OperandType, float>)
				{
					return
					{
						METASOUND_LOCTEXT("AddAudioByFloatPrimaryTooltip", "Audio Buffer to add offset(s) to."),
						METASOUND_LOCTEXT("AddAudioByFloatAdditionalTooltip", "Float addends of which to offset buffer samples."),
						METASOUND_LOCTEXT("AddAudioByFloatOutTooltip", "Resulting buffer.")
					};
				}
				else if constexpr (std::is_same_v<PrimaryType, FAudioBuffer>)
				{
					return
					{
						METASOUND_LOCTEXT("AddAudioPrimaryTooltip", "First addend."),
						METASOUND_LOCTEXT("AddAudioAdditionalTooltip", "Additional addends."),
						METASOUND_LOCTEXT("AddAudioOutTooltip", "Resulting buffer.")
					};
				}
				else if constexpr (std::is_same_v<PrimaryType, FTime>)
				{
					return
					{
						METASOUND_LOCTEXT("AddTimePrimaryTooltip", "First addend."),
						METASOUND_LOCTEXT("AddTimeAdditionalTooltip", "Additional addends."),
						METASOUND_LOCTEXT("AddTimeOutTooltip", "Math operation result")
					};
				}
				else
				{
					return
					{
						METASOUND_LOCTEXT("AddPrimaryTooltip", "Initial addend."),
						METASOUND_LOCTEXT("AddAdditionalTooltip", "Additional addend(s)."),
						METASOUND_LOCTEXT("AddOutTooltip", "Math operation result")
					};
				}
			}

			// A reset is a recompute, since there is no state to clear. UE.Add did the same.
			template<typename PrimaryType, typename OperandType>
			static void Reset(TState<PrimaryType, OperandType>& InOutState, const PrimaryType& InPrimaryOperand, TOperands<OperandType> InAdditionalOperands, PrimaryType& OutResult)
			{
				Calculate(InOutState, InPrimaryOperand, InAdditionalOperands, OutResult);
			}

			// Writes the sum of the operands to OutResult. Audio is summed sample by sample.
			template<typename PrimaryType, typename OperandType>
			static void Calculate(TState<PrimaryType, OperandType>& /* InOutState */, const PrimaryType& InPrimaryOperand, TOperands<OperandType> InAdditionalOperands, PrimaryType& OutResult)
			{
				if constexpr (std::is_same_v<PrimaryType, FAudioBuffer> && std::is_same_v<OperandType, FAudioBuffer>)
				{
					// With every operand absent, the result is too.
					if (InPrimaryOperand.IsAbsent() && Algo::AllOf(InAdditionalOperands, [](const TDataReadReference<FAudioBuffer>& InOperand) { return InOperand->IsAbsent(); }))
					{
						OutResult.Zero();
						return;
					}

					CombineAudioBuffers(InPrimaryOperand, InAdditionalOperands, OutResult, [](TArrayView<const float> InOperandView, TArrayView<float> InOutView)
					{
						// UE.Add (Audio) took the ramped mix whenever the block fills whole vector registers, so this keeps its bits.
						if (InOutView.Num() % AUDIO_NUM_FLOATS_PER_VECTOR_REGISTER)
						{
							Audio::ArrayMixIn(InOperandView, InOutView);
						}
						else
						{
							constexpr float StartGain = 1.0f;
							constexpr float EndGain = 1.0f;
							Audio::ArrayMixIn(InOperandView, InOutView, StartGain, EndGain);
						}
					});
				}
				else if constexpr (std::is_same_v<PrimaryType, FAudioBuffer> && std::is_same_v<OperandType, float>)
				{
					// The offsets add to one offset, so the block is written once whatever the operand count.
					float Offset = 0.0f;
					for (const TDataReadReference<float>& AdditionalOperand : InAdditionalOperands)
					{
						Offset += *AdditionalOperand;
					}

					const TArrayView<const float> PrimaryView = InPrimaryOperand.GetView();
					const TArrayView<float> OutView = OutResult.GetOrCreateView();

					// Silence plus an offset is the offset on every sample, so an absent input still fills the block.
					if (PrimaryView.IsEmpty())
					{
						Audio::ArraySetToConstantInplace(OutView, Offset);

						return;
					}

					if (!ensure(PrimaryView.Num() == OutView.Num()))
					{
						OutResult.Zero();

						return;
					}

					FMemory::Memcpy(OutView.GetData(), PrimaryView.GetData(), sizeof(float) * OutView.Num());
					Audio::ArrayAddConstantInplace(OutView, Offset);
				}
				else
				{
					static_assert(std::is_same_v<PrimaryType, OperandType>, "Pairing is listed in ForEachPairing but not implemented.");

					FoldOperands(InPrimaryOperand, InAdditionalOperands, OutResult, [](PrimaryType& InOutResult, const OperandType& InOperand)
					{
						InOutResult += InOperand;
					});
				}
			}
		};

		// Subtract's pairings, tooltips and arithmetic, as UE.Subtract registered them.
		struct FSubtractOp
		{
			static const TCHAR* GetOperatorName()
			{
				return TEXT("Subtract");
			}

			static FText GetDisplayName()
			{
				return METASOUND_LOCTEXT("SubtractNodeName", "Subtract");
			}

			static FText GetDescription()
			{
				return METASOUND_LOCTEXT("SubtractNodeDescription", "Subtracts each additional operand from the initial operand. Audio is subtracted sample by sample.");
			}

			static TArray<FText> GetKeywords()
			{
				return { METASOUND_LOCTEXT("SubtractKeyword", "-") };
			}

			// Calls InFunc for each pairing UE.Subtract shipped, in chooser order, until it returns true.
			template<typename FuncType>
			static bool ForEachPairing(FuncType&& InFunc)
			{
				return InFunc.template operator()<TPairing<float, float>>()
					|| InFunc.template operator()<TPairing<int32, int32>>()
					|| InFunc.template operator()<TPairing<FTime, FTime>>()
					|| InFunc.template operator()<TPairing<FAudioBuffer, FAudioBuffer>>();
			}

			// The data types ForEachPairing gives each variant, in chooser order. CheckTypeListsMatchPairings keeps them in step.
			using FPrimaryTypes = TTypeList<float, int32, FTime, FAudioBuffer>;
			using FOperandTypes = TTypeList<float, int32, FTime, FAudioBuffer>;

			// Subtract keeps nothing between blocks.
			template<typename PrimaryType, typename OperandType>
			struct TState
			{
			};

			// Zero for every operand, as UE.Subtract registered them.
			template<typename DataType>
			static FLiteral GetOperandDefault()
			{
				return MakeOperandDefault<DataType>(0);
			}

			template<typename PairingType>
			static FPairingTooltips GetTooltips()
			{
				using PrimaryType = typename PairingType::PrimaryType;

				if constexpr (std::is_same_v<PrimaryType, FAudioBuffer>)
				{
					return
					{
						METASOUND_LOCTEXT("SubtractAudioPrimaryTooltip", "Initial buffer to act as minuend."),
						METASOUND_LOCTEXT("SubtractAudioAdditionalTooltip", "Additional buffers to act as subtrahend(s)."),
						METASOUND_LOCTEXT("SubtractAudioOutTooltip", "Resulting buffer.")
					};
				}
				else if constexpr (std::is_same_v<PrimaryType, FTime>)
				{
					return
					{
						METASOUND_LOCTEXT("SubtractTimePrimaryTooltip", "Time minuend."),
						METASOUND_LOCTEXT("SubtractTimeAdditionalTooltip", "Time subtrahends."),
						METASOUND_LOCTEXT("SubtractTimeOutTooltip", "Resulting time value")
					};
				}
				else
				{
					return
					{
						METASOUND_LOCTEXT("SubtractPrimaryTooltip", "Minuend."),
						METASOUND_LOCTEXT("SubtractAdditionalTooltip", "Subtrahend(s)."),
						METASOUND_LOCTEXT("SubtractOutTooltip", "Subtraction result")
					};
				}
			}

			// A reset is a recompute, since there is no state to clear. UE.Subtract did the same.
			template<typename PrimaryType, typename OperandType>
			static void Reset(TState<PrimaryType, OperandType>& InOutState, const PrimaryType& InPrimaryOperand, TOperands<OperandType> InAdditionalOperands, PrimaryType& OutResult)
			{
				Calculate(InOutState, InPrimaryOperand, InAdditionalOperands, OutResult);
			}

			// Writes the primary operand less each additional operand to OutResult. Audio is subtracted sample by sample.
			template<typename PrimaryType, typename OperandType>
			static void Calculate(TState<PrimaryType, OperandType>& /* InOutState */, const PrimaryType& InPrimaryOperand, TOperands<OperandType> InAdditionalOperands, PrimaryType& OutResult)
			{
				static_assert(std::is_same_v<PrimaryType, OperandType>, "Pairing is listed in ForEachPairing but not implemented.");

				if constexpr (std::is_same_v<PrimaryType, FAudioBuffer>)
				{
					// With every operand absent, the result is too.
					if (InPrimaryOperand.IsAbsent() && Algo::AllOf(InAdditionalOperands, [](const TDataReadReference<FAudioBuffer>& InOperand) { return InOperand->IsAbsent(); }))
					{
						OutResult.Zero();
						return;
					}

					CombineAudioBuffers(InPrimaryOperand, InAdditionalOperands, OutResult, [](TArrayView<const float> InOperandView, TArrayView<float> InOutView)
					{
						Audio::ArraySubtractInPlace2(InOutView, InOperandView);
					});
				}
				else
				{
					FoldOperands(InPrimaryOperand, InAdditionalOperands, OutResult, [](PrimaryType& InOutResult, const OperandType& InOperand)
					{
						InOutResult -= InOperand;
					});
				}
			}
		};

		// Multiply's per-pairing state. Audio by Float ramps from the previous block's gain, so it remembers it. The other
		// pairings keep nothing.
		template<typename PrimaryType, typename OperandType>
		struct TMultiplyState
		{
		};

		template<>
		struct TMultiplyState<FAudioBuffer, float>
		{
			bool bInit = false;
			float LastGain = 0.0f;
		};

		// Multiply's pairings, tooltips and arithmetic, as UE.Multiply registered them.
		struct FMultiplyOp
		{
			static const TCHAR* GetOperatorName()
			{
				return TEXT("Multiply");
			}

			static FText GetDisplayName()
			{
				return METASOUND_LOCTEXT("MultiplyNodeName", "Multiply");
			}

			static FText GetDescription()
			{
				return METASOUND_LOCTEXT("MultiplyNodeDescription", "Multiplies the initial operand by each additional operand. Audio is multiplied sample by sample, and float gains on audio multiply to one gain that ramps to its new value across the block.");
			}

			// UE.Multiply (Audio by Float) also answered to the synth and DAW names for a gain stage, and one node now covers it.
			static TArray<FText> GetKeywords()
			{
				return
				{
					METASOUND_LOCTEXT("MultiplyKeyword", "*"),
					METASOUND_LOCTEXT("MultiplyGainKeyword", "gain"),
					METASOUND_LOCTEXT("MultiplyVCAKeyword", "vca")
				};
			}

			// Calls InFunc for each pairing UE.Multiply shipped, in chooser order, until it returns true. Time has no like-typed
			// pairing, so a Time input lands on Time by Float.
			template<typename FuncType>
			static bool ForEachPairing(FuncType&& InFunc)
			{
				return InFunc.template operator()<TPairing<float, float>>()
					|| InFunc.template operator()<TPairing<int32, int32>>()
					|| InFunc.template operator()<TPairing<FAudioBuffer, FAudioBuffer>>()
					|| InFunc.template operator()<TPairing<FAudioBuffer, float>>()
					|| InFunc.template operator()<TPairing<FTime, float>>();
			}

			// The data types ForEachPairing gives each variant, in chooser order. CheckTypeListsMatchPairings keeps them in step.
			using FPrimaryTypes = TTypeList<float, int32, FAudioBuffer, FTime>;
			using FOperandTypes = TTypeList<float, int32, FAudioBuffer>;

			template<typename PrimaryType, typename OperandType>
			using TState = TMultiplyState<PrimaryType, OperandType>;

			// One for every operand, as UE.Multiply registered them.
			template<typename DataType>
			static FLiteral GetOperandDefault()
			{
				return MakeOperandDefault<DataType>(1);
			}

			template<typename PairingType>
			static FPairingTooltips GetTooltips()
			{
				using PrimaryType = typename PairingType::PrimaryType;
				using OperandType = typename PairingType::OperandType;

				if constexpr (std::is_same_v<PrimaryType, FAudioBuffer> && std::is_same_v<OperandType, float>)
				{
					return
					{
						METASOUND_LOCTEXT("MultiplyAudioByFloatPrimaryTooltip", "Audio multiplicand."),
						METASOUND_LOCTEXT("MultiplyAudioByFloatAdditionalTooltip", "Float multiplicand to apply sample-by-sample to audio. Interpolates over buffer size on value change."),
						METASOUND_LOCTEXT("MultiplyAudioByFloatOutTooltip", "Resulting buffer.")
					};
				}
				else if constexpr (std::is_same_v<PrimaryType, FAudioBuffer>)
				{
					return
					{
						METASOUND_LOCTEXT("MultiplyAudioPrimaryTooltip", "Initial audio to multiply."),
						METASOUND_LOCTEXT("MultiplyAudioAdditionalTooltip", "Additional audio to multiply sample-by-sample."),
						METASOUND_LOCTEXT("MultiplyAudioOutTooltip", "Resulting buffer.")
					};
				}
				else if constexpr (std::is_same_v<PrimaryType, FTime>)
				{
					return
					{
						METASOUND_LOCTEXT("MultiplyTimeByFloatPrimaryTooltip", "Time multiplicand."),
						METASOUND_LOCTEXT("MultiplyTimeByFloatAdditionalTooltip", "Float multiplicand(s)."),
						METASOUND_LOCTEXT("MultiplyTimeByFloatOutTooltip", "Time float multiplication output")
					};
				}
				else
				{
					return
					{
						METASOUND_LOCTEXT("MultiplyPrimaryTooltip", "Initial multiplicand."),
						METASOUND_LOCTEXT("MultiplyAdditionalTooltip", "Additional multiplicand(s)."),
						METASOUND_LOCTEXT("MultiplyOutTooltip", "Multiplication result")
					};
				}
			}

			// Audio by Float forgets its last gain and silences the output without computing, as UE.Multiply (Audio by Float) did,
			// so the next block starts its ramp from the gain it then sees. Every other pairing recomputes.
			template<typename PrimaryType, typename OperandType>
			static void Reset(TState<PrimaryType, OperandType>& InOutState, const PrimaryType& InPrimaryOperand, TOperands<OperandType> InAdditionalOperands, PrimaryType& OutResult)
			{
				if constexpr (std::is_same_v<PrimaryType, FAudioBuffer> && std::is_same_v<OperandType, float>)
				{
					InOutState.bInit = false;
					OutResult.Zero();
				}
				else
				{
					Calculate(InOutState, InPrimaryOperand, InAdditionalOperands, OutResult);
				}
			}

			// Writes the product of the operands to OutResult. Audio is multiplied sample by sample, and float gains on audio
			// multiply to one gain, which ramps from the previous block's gain to the current one across the block.
			template<typename PrimaryType, typename OperandType>
			static void Calculate(TState<PrimaryType, OperandType>& InOutState, const PrimaryType& InPrimaryOperand, TOperands<OperandType> InAdditionalOperands, PrimaryType& OutResult)
			{
				if constexpr (std::is_same_v<PrimaryType, FAudioBuffer> && std::is_same_v<OperandType, FAudioBuffer>)
				{
					// A product with silence is silence.
					const bool bAnyOperandAbsent = InPrimaryOperand.IsAbsent() || Algo::AnyOf(InAdditionalOperands, [](const TDataReadReference<FAudioBuffer>& InOperand) { return InOperand->IsAbsent(); });
					if (bAnyOperandAbsent)
					{
						OutResult.Zero();
						return;
					}

					MultiplyAudioBuffers(InPrimaryOperand, InAdditionalOperands, OutResult);
				}
				else if constexpr (std::is_same_v<PrimaryType, FAudioBuffer> && std::is_same_v<OperandType, float>)
				{
					float Gain = 1.0f;
					for (const TDataReadReference<float>& AdditionalOperand : InAdditionalOperands)
					{
						Gain *= *AdditionalOperand;
					}

					MultiplyAudioByFloat(InOutState, InPrimaryOperand, Gain, OutResult);
				}
				else
				{
					static_assert(std::is_same_v<PrimaryType, OperandType> || (std::is_same_v<PrimaryType, FTime> && std::is_same_v<OperandType, float>),
						"Pairing is listed in ForEachPairing but not implemented.");

					FoldOperands(InPrimaryOperand, InAdditionalOperands, OutResult, [](PrimaryType& InOutResult, const OperandType& InOperand)
					{
						InOutResult *= InOperand;
					});
				}
			}

		private:
			// Gains beyond this are clamped, as UE.Multiply (Audio by Float) did, so a ramp between two gains cannot overflow.
			static constexpr float MaxGain = TNumericLimits<float>::Max() / 1024.f;
			static constexpr float MinGain = -MaxGain;

			// A silent operand makes a silent product, so any unwritten input zeros the output without reading the other buffers or
			// creating a row for them, and a block size mismatch zeros it too.
			static void MultiplyAudioBuffers(const FAudioBuffer& InPrimaryOperand, TOperands<FAudioBuffer> InAdditionalOperands, FAudioBuffer& OutResult)
			{
				const TArrayView<const float> PrimaryView = InPrimaryOperand.GetView();
				if (PrimaryView.IsEmpty() || InAdditionalOperands.IsEmpty())
				{
					OutResult.Zero();

					return;
				}

				for (const TDataReadReference<FAudioBuffer>& AdditionalOperand : InAdditionalOperands)
				{
					if (AdditionalOperand->GetView().IsEmpty())
					{
						OutResult.Zero();

						return;
					}
				}

				const TArrayView<float> OutView = OutResult.GetOrCreateView();
				const int32 NumSamples = PrimaryView.Num();
				if (!ensure(NumSamples == OutView.Num()))
				{
					OutResult.Zero();

					return;
				}

				for (int32 OperandIndex = 0; OperandIndex < InAdditionalOperands.Num(); ++OperandIndex)
				{
					const TArrayView<const float> OperandView = InAdditionalOperands[OperandIndex]->GetView();
					if (!ensure(NumSamples == OperandView.Num()))
					{
						OutResult.Zero();

						return;
					}

					// The first operand reads the primary, so the primary is never copied. Later ones scale the running product.
					if (OperandIndex == 0)
					{
						Audio::ArrayMultiply(PrimaryView, OperandView, OutView);
					}
					else
					{
						Audio::ArrayMultiplyInPlace(OperandView, OutView);
					}
				}
			}

			// InUnclampedGain is the product of every float operand. Clamping the product, not each factor, keeps the ramp bounded.
			static void MultiplyAudioByFloat(TMultiplyState<FAudioBuffer, float>& InOutState, const FAudioBuffer& InPrimaryOperand, float InUnclampedGain, FAudioBuffer& OutResult)
			{
				const float Gain = FMath::Clamp(InUnclampedGain, MinGain, MaxGain);

				// The first block after a reset starts its ramp at the gain it already has, so a fresh node does not fade in.
				if (!InOutState.bInit)
				{
					InOutState.bInit = true;
					InOutState.LastGain = Gain;
				}

				if (OutResult.IsTableBacked())
				{
					MultiplyAudioByFloatWithBufferLifetimes(InOutState, InPrimaryOperand, Gain, OutResult);

					return;
				}

				ApplyGain(InOutState, Gain, CopyPrimary(InPrimaryOperand, OutResult));
			}

			// The table-backed path forwards or claims the primary row instead of copying it whenever the gain allows.
			static void MultiplyAudioByFloatWithBufferLifetimes(TMultiplyState<FAudioBuffer, float>& InOutState, const FAudioBuffer& InPrimaryOperand, float InGain, FAudioBuffer& OutResult)
			{
				// Nothing in, or silent now and last block, and no fade is owed. Released rather than left, because a row
				// kept past the block would repeat the last one.
				if (InPrimaryOperand.IsAbsent() || (InGain == 0.0f && InOutState.LastGain == 0.0f))
				{
					OutResult.Zero();
					InOutState.LastGain = InGain;
					return;
				}

				// Unity now and last block, so the primary row passes through untouched.
				if (InGain == 1.0f && InOutState.LastGain == 1.0f)
				{
					FAudioBuffer::Forward(InPrimaryOperand, OutResult);
					InOutState.LastGain = InGain;

					return;
				}

				// Sole holder with its last read to come, so the row can move here instead of being copied.
				// Only claims when both buffers are on the same live table and the source has no other readers,
				// otherwise it copies(or gives silence for an absent input), and returns the writable view either way.
				TArrayView<float> OutView;
				OutView = FAudioBuffer::ClaimOrCopy(InPrimaryOperand, OutResult);
				ApplyGain(InOutState, InGain, OutView);
			}

			// Copies the primary buffer into OutResult, trimmed to the primary's length, and returns the written view.
			static TArrayView<float> CopyPrimary(const FAudioBuffer& InPrimaryOperand, FAudioBuffer& OutResult)
			{
				const TArrayView<const float> PrimaryView = InPrimaryOperand.GetView();
				const TArrayView<float> OutView = OutResult.GetOrCreateView();

				// Silence output if primary buffer empty or buffer lengths don't match.
				if (PrimaryView.IsEmpty() || !ensure(PrimaryView.Num() == OutView.Num()))
				{
					FMemory::Memzero(OutView.GetData(), sizeof(float) * OutView.Num());
					return OutView;
				}

				FMemory::Memcpy(OutView.GetData(), PrimaryView.GetData(), sizeof(float) * OutView.Num());
				return OutView;
			}

			// Ramps InOutView from the previous block's gain to InGain, then remembers InGain for the next block.
			static void ApplyGain(TMultiplyState<FAudioBuffer, float>& InOutState, float InGain, TArrayView<float> InOutView)
			{
				Audio::ArrayFade(InOutView, InOutState.LastGain, InGain);
				InOutState.LastGain = InGain;
			}
		};

		// Divide's pairings, tooltips and arithmetic, as UE.Divide registered them.
		struct FDivideOp
		{
			static const TCHAR* GetOperatorName()
			{
				return TEXT("Divide");
			}

			static FText GetDisplayName()
			{
				return METASOUND_LOCTEXT("DivideNodeName", "Divide");
			}

			static FText GetDescription()
			{
				return METASOUND_LOCTEXT("DivideNodeDescription", "Divides the initial operand by each additional operand in order. A divisor of zero is skipped.");
			}

			static TArray<FText> GetKeywords()
			{
				return { METASOUND_LOCTEXT("DivideKeyword", "/") };
			}

			// Calls InFunc for each pairing UE.Divide shipped, in chooser order, until it returns true. Time has no like-typed
			// pairing, so a Time input lands on Time by Float.
			template<typename FuncType>
			static bool ForEachPairing(FuncType&& InFunc)
			{
				return InFunc.template operator()<TPairing<float, float>>()
					|| InFunc.template operator()<TPairing<int32, int32>>()
					|| InFunc.template operator()<TPairing<FTime, float>>();
			}

			// The data types ForEachPairing gives each variant, in chooser order. CheckTypeListsMatchPairings keeps them in step.
			using FPrimaryTypes = TTypeList<float, int32, FTime>;
			using FOperandTypes = TTypeList<float, int32>;

			// Divide keeps nothing between blocks.
			template<typename PrimaryType, typename OperandType>
			struct TState
			{
			};

			// One for every operand, as UE.Divide registered them.
			template<typename DataType>
			static FLiteral GetOperandDefault()
			{
				return MakeOperandDefault<DataType>(1);
			}

			template<typename PairingType>
			static FPairingTooltips GetTooltips()
			{
				using PrimaryType = typename PairingType::PrimaryType;

				if constexpr (std::is_same_v<PrimaryType, FTime>)
				{
					return
					{
						METASOUND_LOCTEXT("DivideTimeByFloatPrimaryTooltip", "Time dividend."),
						METASOUND_LOCTEXT("DivideTimeByFloatAdditionalTooltip", "Float divisor(s)."),
						METASOUND_LOCTEXT("DivideTimeByFloatOutTooltip", "Time divide-by-float output")
					};
				}
				else
				{
					return
					{
						METASOUND_LOCTEXT("DividePrimaryTooltip", "Dividend."),
						METASOUND_LOCTEXT("DivideAdditionalTooltip", "Divisor(s)."),
						METASOUND_LOCTEXT("DivideOutTooltip", "Division result")
					};
				}
			}

			// A reset is a recompute, since there is no state to clear. UE.Divide did the same.
			template<typename PrimaryType, typename OperandType>
			static void Reset(TState<PrimaryType, OperandType>& InOutState, const PrimaryType& InPrimaryOperand, TOperands<OperandType> InAdditionalOperands, PrimaryType& OutResult)
			{
				Calculate(InOutState, InPrimaryOperand, InAdditionalOperands, OutResult);
			}

			// Writes the dividend divided by each divisor in turn to OutResult. A divisor of zero is skipped, leaving the running
			// quotient unchanged, as UE.Divide left the dividend unchanged.
			template<typename PrimaryType, typename OperandType>
			static void Calculate(TState<PrimaryType, OperandType>& /* InOutState */, const PrimaryType& InPrimaryOperand, TOperands<OperandType> InAdditionalOperands, PrimaryType& OutResult)
			{
				static_assert(std::is_same_v<PrimaryType, OperandType> || (std::is_same_v<PrimaryType, FTime> && std::is_same_v<OperandType, float>),
					"Pairing is listed in ForEachPairing but not implemented.");

				FoldOperands(InPrimaryOperand, InAdditionalOperands, OutResult, [](PrimaryType& InOutResult, const OperandType& InOperand)
				{
					if (InOperand != static_cast<OperandType>(0))
					{
						InOutResult /= InOperand;
					}
				});
			}
		};

		// Out takes the primary operand's variant, as it took the primary operand's type on every UE.<Operator> registration.
		// Vertex metadata is per vertex rather than per data type, so every pairing shows the like-typed tooltips. The operator
		// supplies each type's default, since Add and Subtract take zero and Multiply and Divide take one.
		template<typename OpType, typename... PrimaryTypes, typename... OperandTypes>
		FClassInterface CreateMathClassInterface(TTypeList<PrimaryTypes...>, TTypeList<OperandTypes...>)
		{
			const FPairingTooltips Tooltips = OpType::template GetTooltips<TPairing<float, float>>();

			return CreateClassInterface(
				TInputVariantVertex<PrimaryTypes...>
				{
					METASOUND_GET_PARAM_NAME(PrimaryOperand),
					PrimaryVariantName,
					FDataVertexMetadata{ Tooltips.PrimaryOperand, METASOUND_GET_PARAM_DISPLAYNAME(PrimaryOperand) },
					OpType::template GetOperandDefault<PrimaryTypes>()...
				},

				FSubInterfaceDescription
				{
					OperandsSubInterfaceName,
					MinAdditionalOperands,
					MaxAdditionalOperands,
					DefaultAdditionalOperands
				},

				FSubInterface
				{
					OperandsSubInterfaceName,
					TInputVariantVertex<OperandTypes...>
					{
						METASOUND_GET_PARAM_NAME(AdditionalOperands),
						OperandVariantName,
						FDataVertexMetadata{ Tooltips.AdditionalOperands, METASOUND_GET_PARAM_DISPLAYNAME(AdditionalOperands) },
						OpType::template GetOperandDefault<OperandTypes>()...
					}
				},

				TOutputVariantVertex<PrimaryTypes...>
				{
					METASOUND_GET_PARAM_NAME(OutputValue),
					PrimaryVariantName,
					FDataVertexMetadata{ Tooltips.Output, METASOUND_GET_PARAM_DISPLAYNAME(OutputValue) }
				}
			);
		}

		template<typename OpType>
		const FClassInterface& GetMathClassInterface()
		{
			static const FClassInterface ClassInterface = CreateMathClassInterface<OpType>(typename OpType::FPrimaryTypes{}, typename OpType::FOperandTypes{});
			return ClassInterface;
		}

#if DO_CHECK
		// Each variant lists exactly the types ForEachPairing uses, so every type a variant offers lands on some pairing.
		template<typename OpType>
		void CheckTypeListsMatchPairings()
		{
			const FClassInterface& ClassInterface = GetMathClassInterface<OpType>();
			const FVariantDescription* PrimaryVariant = ClassInterface.FindVariantDescriptionForInput(METASOUND_GET_PARAM_NAME(PrimaryOperand));
			const FVariantDescription* OperandVariant = ClassInterface.FindVariantDescriptionForInput(METASOUND_GET_PARAM_NAME(AdditionalOperands));
			if (!ensure(PrimaryVariant && OperandVariant))
			{
				return;
			}

			TSet<FName> PairedPrimaryTypes;
			TSet<FName> PairedOperandTypes;
			OpType::ForEachPairing([&PairedPrimaryTypes, &PairedOperandTypes]<typename PairingType>()
			{
				const FPairingTypeNames Pairing = GetPairingTypeNames<PairingType>();
				PairedPrimaryTypes.Add(Pairing.Primary);
				PairedOperandTypes.Add(Pairing.Operand);

				return false;
			});

			auto Matches = [](const TSet<FName>& InPairedTypes, const FVariantDescription& InVariant)
			{
				return InPairedTypes.Num() == InVariant.DataTypes.Num()
					&& Algo::AllOf(InVariant.DataTypes, [&InPairedTypes](FName InDataType) { return InPairedTypes.Contains(InDataType); });
			};

			ensureMsgf(Matches(PairedPrimaryTypes, *PrimaryVariant), TEXT("%s: FPrimaryTypes does not match the primary types in ForEachPairing."), OpType::GetOperatorName());
			ensureMsgf(Matches(PairedOperandTypes, *OperandVariant), TEXT("%s: FOperandTypes does not match the operand types in ForEachPairing."), OpType::GetOperatorName());
		}
#endif // DO_CHECK

		// The pairing that setting InVariantName to InDataType lands on. The other variant keeps its type where a pairing
		// allows it, and otherwise takes the type from the first pairing, in chooser order, that has InDataType.
		template<typename OpType>
		TOptional<FPairingTypeNames> SelectPairing(const TMap<FName, FName>& InSelections, FName InVariantName, FName InDataType)
		{
			const bool bIsPrimary = InVariantName == FName(PrimaryVariantName);
			const FName* OtherSelection = InSelections.Find(bIsPrimary ? FName(OperandVariantName) : FName(PrimaryVariantName));

			TOptional<FPairingTypeNames> FirstMatch;
			TOptional<FPairingTypeNames> KeptMatch;
			OpType::ForEachPairing([&]<typename PairingType>()
			{
				const FPairingTypeNames Pairing = GetPairingTypeNames<PairingType>();
				if ((bIsPrimary ? Pairing.Primary : Pairing.Operand) != InDataType)
				{
					return false;
				}

				if (!FirstMatch.IsSet())
				{
					FirstMatch = Pairing;
				}

				if (OtherSelection && *OtherSelection == (bIsPrimary ? Pairing.Operand : Pairing.Primary))
				{
					KeptMatch = Pairing;
					return true;
				}

				return false;
			});

			return KeptMatch.IsSet() ? KeptMatch : FirstMatch;
		}

		// The selections after setting InVariantName to InDataType. NAME_None unsets only that variant. Unset if no pairing
		// takes the type.
		template<typename OpType>
		TOptional<TMap<FName, FName>> MakeSelections(const TMap<FName, FName>& InSelections, FName InVariantName, FName InDataType)
		{
			TMap<FName, FName> Selections = InSelections;
			if (InDataType.IsNone())
			{
				Selections.Remove(InVariantName);
				return Selections;
			}

			const TOptional<FPairingTypeNames> Pairing = SelectPairing<OpType>(InSelections, InVariantName, InDataType);
			if (!Pairing.IsSet())
			{
				return {};
			}

			SetPairingSelections(*Pairing, Selections);
			return Selections;
		}

PRAGMA_DISABLE_EXPERIMENTAL_WARNINGS
		// The class interface the node takes once the vertex is set to InDataType, with OutDataType the type the vertex then
		// holds. Unset if the vertex has no variant, is outside the configured operand count, or no pairing takes the type.
		template<typename OpType>
		TOptional<FMetasoundFrontendClassInterface> ResolveMathVertexDataType(const FMetaSoundDynamicInterfaceNodeConfiguration& InConfiguration,
			FName InVertexName, EVertexDirection InDirection, FName InDataType, FName& OutDataType)
		{
			const FClassInterface& ClassInterface = GetMathClassInterface<OpType>();
			const FVariantDescription* Variant = ClassInterface.FindVariantDescription(InVertexName, InDirection);
			if (!Variant || !FMetaSoundFrontendSettableDataTypes::MakeListed(Variant->DataTypes, true).Resolve(InDataType, InDirection, OutDataType))
			{
				return {};
			}

			const TOptional<TMap<FName, FName>> Selections = MakeSelections<OpType>(InConfiguration.VariantSelections, Variant->VariantName, OutDataType);
			if (!Selections.IsSet())
			{
				return {};
			}

			const FVertexInterface VertexInterface = ClassInterface.CreateVertexInterface(InConfiguration.SubInterfaceCounts, *Selections);
			const bool bContainsVertex = (InDirection == EVertexDirection::Input)
				? VertexInterface.ContainsInputVertex(InVertexName)
				: VertexInterface.ContainsOutputVertex(InVertexName);
			if (!bContainsVertex)
			{
				return {};
			}

			return FMetasoundFrontendClassInterface::GenerateClassInterface(VertexInterface);
		}
PRAGMA_ENABLE_EXPERIMENTAL_WARNINGS

		// Makes the same choice as ResolveMathVertexDataType and writes it to InOutSelections.
		template<typename OpType>
		bool ApplyMathVertexDataType(TMap<FName, FName>& InOutSelections, FName InVertexName, EVertexDirection InDirection, FName InDataType)
		{
			const FVariantDescription* Variant = GetMathClassInterface<OpType>().FindVariantDescription(InVertexName, InDirection);
			if (!Variant)
			{
				return false;
			}

			TOptional<TMap<FName, FName>> Selections = MakeSelections<OpType>(InOutSelections, Variant->VariantName, InDataType);
			if (!Selections.IsSet())
			{
				return false;
			}

			InOutSelections = MoveTemp(*Selections);
			return true;
		}

		// NAME_None while the vertex's variant has no data type.
		static FName GetBoundInputTypeName(const FVertexInterface& InVertexInterface, const FVertexName& InVertexName)
		{
			const FInputDataVertex* Vertex = InVertexInterface.GetInputInterface().Find(InVertexName);
			return (Vertex && Vertex->DataTypeName != GVariantDataTypeName) ? Vertex->DataTypeName : FName();
		}

		// Fills only the unbound type names, from the first pairing that agrees with the bound one.
		template<typename OpType>
		void FillUnboundPairingTypes(FName& InOutPrimaryTypeName, FName& InOutOperandTypeName)
		{
			OpType::ForEachPairing([&InOutPrimaryTypeName, &InOutOperandTypeName]<typename PairingType>()
			{
				const FPairingTypeNames Pairing = GetPairingTypeNames<PairingType>();
				if ((!InOutPrimaryTypeName.IsNone() && InOutPrimaryTypeName != Pairing.Primary)
					|| (!InOutOperandTypeName.IsNone() && InOutOperandTypeName != Pairing.Operand))
				{
					return false;
				}

				InOutPrimaryTypeName = Pairing.Primary;
				InOutOperandTypeName = Pairing.Operand;

				return true;
			});
		}

#if WITH_EDITOR
		// One spec per UE.<Operator> registration, each selecting the pairing that registration had. The replacement keeps
		// every vertex name, so no remap is needed.
		template<typename OpType>
		TArray<DynamicInterface::FNodeUpdateSpec> MakeNodeUpdateSpecs()
		{
			TArray<DynamicInterface::FNodeUpdateSpec> Specs;
			OpType::ForEachPairing([&Specs]<typename PairingType>()
			{
				DynamicInterface::FNodeUpdateSpec& Spec = Specs.AddDefaulted_GetRef();
				Spec.OldClassName = FMetasoundFrontendClassName{ "UE", OpType::GetOperatorName(), GetPairingName<PairingType>() };
				Spec.OldMajorVersion = 1;
				Spec.NewClassName = GetClassName<OpType>();
				Spec.NewMajorVersion = 1;
				SetPairingSelections(GetPairingTypeNames<PairingType>(), Spec.VariantSelections);
				Spec.SubInterfaceCounts.Add(FName(OperandsSubInterfaceName), MinAdditionalOperands);

				return false;
			});

			return Specs;
		}
#endif // WITH_EDITOR

#if WITH_DEV_AUTOMATION_TESTS
		// Every pairing at one operand and at several, so the tests cover both a single operand and the fold over many.
		template<typename OpType, typename ConfigurationType>
		TArray<TInstancedStruct<FMetaSoundFrontendNodeConfiguration>> CreateTestConfigurations()
		{
			constexpr uint32 MultipleAdditionalOperands = 3;
			static_assert(MultipleAdditionalOperands <= MaxAdditionalOperands);

			TArray<TInstancedStruct<FMetaSoundFrontendNodeConfiguration>> Configurations;
			for (const uint32 NumAdditionalOperands : { MinAdditionalOperands, MultipleAdditionalOperands })
			{
				OpType::ForEachPairing([&Configurations, NumAdditionalOperands]<typename PairingType>()
				{
					TInstancedStruct<FMetaSoundFrontendNodeConfiguration> Configuration = TInstancedStruct<FMetaSoundFrontendNodeConfiguration>::Make<ConfigurationType>();
					ConfigurationType& Value = Configuration.template GetMutable<ConfigurationType>();
					Value.SubInterfaceCounts.Add(FName(OperandsSubInterfaceName), NumAdditionalOperands);
					SetPairingSelections(GetPairingTypeNames<PairingType>(), Value.VariantSelections);
					Configurations.Add(MoveTemp(Configuration));

					return false;
				});
			}

			return Configurations;
		}
#endif // WITH_DEV_AUTOMATION_TESTS
	}

	// Runs the operator's arithmetic every block, holding whatever state the operator keeps between blocks, and resets through
	// the operator on construction as well as on reset, as the UE.<Operator> operators did.
	template<typename OpType, typename PrimaryType, typename OperandType>
	class TConfigurableMathOperator : public TExecutableOperator<TConfigurableMathOperator<OpType, PrimaryType, OperandType>>
	{
		using FState = typename OpType::template TState<PrimaryType, OperandType>;

	public:
		static TUniquePtr<IOperator> CreateOperator(const FBuildOperatorParams& InParams, FBuildResults& OutResults)
		{
			using namespace ConfigurableMathNodesPrivate;

			const FInputVertexInterfaceData& InputData = InParams.InputData;
			const FOperatorSettings& Settings = InParams.OperatorSettings;

PRAGMA_DISABLE_EXPERIMENTAL_WARNINGS
			return MakeUnique<TConfigurableMathOperator>(
				Settings,
				InputData.GetOrCreateDefaultDataReadReference<PrimaryType>(METASOUND_GET_PARAM_NAME(PrimaryOperand), Settings),
				InputData.GetOrCreateDefaultSubInterfaceDataReadReferences<OperandType>(OperandsSubInterfaceName, METASOUND_GET_PARAM_NAME(AdditionalOperands), Settings));
PRAGMA_ENABLE_EXPERIMENTAL_WARNINGS
		}

		TConfigurableMathOperator(const FOperatorSettings& InSettings, const TDataReadReference<PrimaryType>& InPrimaryOperand,
			TArray<TDataReadReference<OperandType>>&& InAdditionalOperands)
			: PrimaryOperand(InPrimaryOperand)
			, AdditionalOperands(MoveTemp(InAdditionalOperands))
			, OutputValue(TDataWriteReferenceFactory<PrimaryType>::CreateAny(InSettings))
		{
			ResetFromOperands();
		}

		virtual void BindInputs(FInputVertexInterfaceData& InOutVertexData) override
		{
			using namespace ConfigurableMathNodesPrivate;
			InOutVertexData.BindReadVertex(METASOUND_GET_PARAM_NAME(PrimaryOperand), PrimaryOperand);
PRAGMA_DISABLE_EXPERIMENTAL_WARNINGS
			InOutVertexData.BindSubInterfaceVertices(OperandsSubInterfaceName, METASOUND_GET_PARAM_NAME(AdditionalOperands), AdditionalOperands);
PRAGMA_ENABLE_EXPERIMENTAL_WARNINGS
		}

		virtual void BindOutputs(FOutputVertexInterfaceData& InOutVertexData) override
		{
			using namespace ConfigurableMathNodesPrivate;
			InOutVertexData.BindReadVertex(METASOUND_GET_PARAM_NAME(OutputValue), OutputValue);
		}

		void Execute()
		{
			OpType::template Calculate<PrimaryType, OperandType>(State, *PrimaryOperand, AdditionalOperands, *OutputValue);
		}

		void Reset(const IOperator::FResetParams& InParams)
		{
			ResetFromOperands();
		}

	private:
		void ResetFromOperands()
		{
			OpType::template Reset<PrimaryType, OperandType>(State, *PrimaryOperand, AdditionalOperands, *OutputValue);
		}

		TDataReadReference<PrimaryType> PrimaryOperand;

		// One per AdditionalOperands instance, in sub-interface order.
		TArray<TDataReadReference<OperandType>> AdditionalOperands;

		TDataWriteReference<PrimaryType> OutputValue;

		// Empty for a stateless operator, so it takes no space.
		UE_NO_UNIQUE_ADDRESS FState State;
	};

	// Picks the operator from the configured types of both operands.
	template<typename OpType>
	class TConfigurableMathNode : public FBasicNode
	{
		class FFactory : public IOperatorFactory
		{
		public:
			virtual TUniquePtr<IOperator> CreateOperator(const FBuildOperatorParams& InParams, FBuildResults& OutResults) override
			{
				using namespace ConfigurableMathNodesPrivate;

				// A new node starts with both variants unset, so a node no connection or edit has typed yet falls back to a pairing.
				const FVertexInterface& VertexInterface = InParams.Node.GetVertexInterface();
				FName PrimaryTypeName = GetBoundInputTypeName(VertexInterface, METASOUND_GET_PARAM_NAME(PrimaryOperand));
				FName OperandTypeName = GetBoundInputTypeName(VertexInterface, METASOUND_GET_PARAM_NAME(AdditionalOperands));
				if (PrimaryTypeName.IsNone() || OperandTypeName.IsNone())
				{
					FillUnboundPairingTypes<OpType>(PrimaryTypeName, OperandTypeName);
					UE_LOGF(LogMetaSound, Verbose, "%ls node '%ls' has an unset operand type, so it falls back to '%ls' and '%ls'.",
						OpType::GetOperatorName(), *InParams.Node.GetInstanceName().ToString(), *PrimaryTypeName.ToString(), *OperandTypeName.ToString());
				}

				TUniquePtr<IOperator> Operator;
				OpType::ForEachPairing([&]<typename PairingType>()
				{
					using PrimaryType = typename PairingType::PrimaryType;
					using OperandType = typename PairingType::OperandType;

					if (GetMetasoundDataTypeName<PrimaryType>() != PrimaryTypeName || GetMetasoundDataTypeName<OperandType>() != OperandTypeName)
					{
						return false;
					}

					Operator = TConfigurableMathOperator<OpType, PrimaryType, OperandType>::CreateOperator(InParams, OutResults);

					return true;
				});

				if (!Operator)
				{
					UE_LOGF(LogMetaSound, Error, "%ls node '%ls' has no operator for PrimaryOperand type '%ls' and AdditionalOperands type '%ls'.",
						OpType::GetOperatorName(), *InParams.Node.GetInstanceName().ToString(), *PrimaryTypeName.ToString(), *OperandTypeName.ToString());
				}

				return Operator;
			}
		};

	public:
		static FNodeClassMetadata CreateNodeClassMetadata()
		{
			using namespace ConfigurableMathNodesPrivate;

#if DO_CHECK
			CheckTypeListsMatchPairings<OpType>();
#endif // DO_CHECK

			FNodeDisplayStyle DisplayStyle;
			DisplayStyle.ImageName = *FString::Printf(TEXT("MetasoundEditor.Graph.Node.Math.%s"), OpType::GetOperatorName());
			DisplayStyle.bShowName = true; // The title bar holds the variant type chips, allowing the user to pick a type without a connection.
			DisplayStyle.bShowInputNames = false;
			DisplayStyle.bShowOutputNames = false;

			return FNodeClassMetadata
			{
				GetClassName<OpType>().ToNodeClassName(),
				1, // Major version
				0, // Minor version
				OpType::GetDisplayName(),
				OpType::GetDescription(),
				TEXT("UE"),
				METASOUND_LOCTEXT("ConfigurableMathPromptIfMissing", "Enable the MetaSoundExperimental Plugin"),
				// The sub-interface and variants put the node on FMetaSoundDynamicInterfaceNodeConfiguration's interface path.
				FClassInterface(GetMathClassInterface<OpType>()),
				{ NodeCategories::Math },
				OpType::GetKeywords(),
				DisplayStyle
			};
		}

		TConfigurableMathNode(const FNodeData& InNodeData, const TSharedRef<const FNodeClassMetadata>& InClassMetadata)
			: FBasicNode(InNodeData, InClassMetadata)
			, Factory(MakeShared<FFactory, ESPMode::ThreadSafe>())
		{
		}

		virtual FOperatorFactorySharedRef GetDefaultOperatorFactory() const override
		{
			return Factory;
		}

	private:
		FOperatorFactorySharedRef Factory;
	};

	using FConfigurableAddNode = TConfigurableMathNode<ConfigurableMathNodesPrivate::FAddOp>;
	using FConfigurableSubtractNode = TConfigurableMathNode<ConfigurableMathNodesPrivate::FSubtractOp>;
	using FConfigurableMultiplyNode = TConfigurableMathNode<ConfigurableMathNodesPrivate::FMultiplyOp>;
	using FConfigurableDivideNode = TConfigurableMathNode<ConfigurableMathNodesPrivate::FDivideOp>;

	METASOUND_REGISTER_NODE_AND_CONFIGURATION(FConfigurableAddNode, FMetaSoundAddNodeConfiguration);
	METASOUND_REGISTER_NODE_AND_CONFIGURATION(FConfigurableSubtractNode, FMetaSoundSubtractNodeConfiguration);
	METASOUND_REGISTER_NODE_AND_CONFIGURATION(FConfigurableMultiplyNode, FMetaSoundMultiplyNodeConfiguration);
	METASOUND_REGISTER_NODE_AND_CONFIGURATION(FConfigurableDivideNode, FMetaSoundDivideNodeConfiguration);

#if WITH_EDITOR
	namespace ConfigurableMathNodesPrivate
	{
		// Built once per operator. Each instantiation has its own static.
		template<typename OpType>
		const TArray<DynamicInterface::FNodeUpdateSpec>& GetNodeUpdateSpecs()
		{
			static const TArray<DynamicInterface::FNodeUpdateSpec> Specs = MakeNodeUpdateSpecs<OpType>();

			return Specs;
		}
	}

	// Registered from FMetasoundExperimentalRuntimeModule::StartupModule, see MetasoundExperimentalNodeUpdates.h. Qualified,
	// since the unqualified name finds the enclosing function.
	namespace ConfigurableAddNode
	{
		const TArray<DynamicInterface::FNodeUpdateSpec>& GetNodeUpdateSpecs()
		{
			return ConfigurableMathNodesPrivate::GetNodeUpdateSpecs<ConfigurableMathNodesPrivate::FAddOp>();
		}
	}

	namespace ConfigurableSubtractNode
	{
		const TArray<DynamicInterface::FNodeUpdateSpec>& GetNodeUpdateSpecs()
		{
			return ConfigurableMathNodesPrivate::GetNodeUpdateSpecs<ConfigurableMathNodesPrivate::FSubtractOp>();
		}
	}

	namespace ConfigurableMultiplyNode
	{
		const TArray<DynamicInterface::FNodeUpdateSpec>& GetNodeUpdateSpecs()
		{
			return ConfigurableMathNodesPrivate::GetNodeUpdateSpecs<ConfigurableMathNodesPrivate::FMultiplyOp>();
		}
	}

	namespace ConfigurableDivideNode
	{
		const TArray<DynamicInterface::FNodeUpdateSpec>& GetNodeUpdateSpecs()
		{
			return ConfigurableMathNodesPrivate::GetNodeUpdateSpecs<ConfigurableMathNodesPrivate::FDivideOp>();
		}
	}

	namespace ConfigurableMathNodeOptions
	{
		namespace OptionsPrivate
		{
			template<typename OpType>
			TArray<FPairing> MakePairings()
			{
				using namespace ConfigurableMathNodesPrivate;

				TArray<FPairing> Pairings;
				OpType::ForEachPairing([&Pairings]<typename PairingType>()
				{
					const FPairingTypeNames Names = GetPairingTypeNames<PairingType>();
					Pairings.Add({ GetPairingName<PairingType>(), Names.Primary, Names.Operand });

					return false;
				});

				return Pairings;
			}
		}

		FName GetOperandsSubInterfaceName()
		{
			return ConfigurableMathNodesPrivate::OperandsSubInterfaceName;
		}

		FName GetPrimaryVariantName()
		{
			return ConfigurableMathNodesPrivate::PrimaryVariantName;
		}

		FName GetOperandVariantName()
		{
			return ConfigurableMathNodesPrivate::OperandVariantName;
		}

		TArray<const UScriptStruct*> GetConfigurationStructs()
		{
			return
			{
				FMetaSoundAddNodeConfiguration::StaticStruct(),
				FMetaSoundSubtractNodeConfiguration::StaticStruct(),
				FMetaSoundMultiplyNodeConfiguration::StaticStruct(),
				FMetaSoundDivideNodeConfiguration::StaticStruct()
			};
		}

		TArray<FPairing> GetPairings(const UScriptStruct& InConfigurationStruct)
		{
			using namespace ConfigurableMathNodesPrivate;

			if (&InConfigurationStruct == FMetaSoundAddNodeConfiguration::StaticStruct())
			{
				return OptionsPrivate::MakePairings<FAddOp>();
			}
			if (&InConfigurationStruct == FMetaSoundSubtractNodeConfiguration::StaticStruct())
			{
				return OptionsPrivate::MakePairings<FSubtractOp>();
			}
			if (&InConfigurationStruct == FMetaSoundMultiplyNodeConfiguration::StaticStruct())
			{
				return OptionsPrivate::MakePairings<FMultiplyOp>();
			}
			if (&InConfigurationStruct == FMetaSoundDivideNodeConfiguration::StaticStruct())
			{
				return OptionsPrivate::MakePairings<FDivideOp>();
			}

			ensureMsgf(false, TEXT("Invalid UScriptStruct.  Must be Add, Substract, Multiply, or Divide."));
			return { };
		}
	} // namespace ConfigurableMathNodeOptions
#endif // WITH_EDITOR
}

PRAGMA_DISABLE_EXPERIMENTAL_WARNINGS
bool FMetaSoundAddNodeConfiguration::ResolveVertexDataType(const FMetasoundFrontendClass& InClass,
	const FMetasoundFrontendNode& InNode, FName InVertexName, Metasound::EVertexDirection InDirection, FName InDataType,
	FMetaSoundFrontendVertexDataTypeResolution& OutResolution) const
{
	using namespace Metasound::Experimental::ConfigurableMathNodesPrivate;

	const TOptional<FMetasoundFrontendClassInterface> NewInterface = ResolveMathVertexDataType<FAddOp>(*this, InVertexName, InDirection, InDataType, OutResolution.DataType);
	if (!NewInterface.IsSet())
	{
		return false;
	}

	// The diff reports the requested vertex, and both variants when the pairing moves.
	OutResolution.Changes.Reset();
	AddInterfaceChanges(InClass.GetInterfaceForNode(InNode), *NewInterface, InVertexName, InDirection, OutResolution.Changes);
	return true;
}

bool FMetaSoundAddNodeConfiguration::ApplyVertexDataType(const FMetasoundFrontendClass& /*InClass*/,
	const FMetasoundFrontendNode& /*InNode*/, FName InVertexName, Metasound::EVertexDirection InDirection,
	const FMetaSoundFrontendVertexDataTypeResolution& InResolution)
{
	using namespace Metasound::Experimental::ConfigurableMathNodesPrivate;

	return ApplyMathVertexDataType<FAddOp>(VariantSelections, InVertexName, InDirection, InResolution.DataType);
}
PRAGMA_ENABLE_EXPERIMENTAL_WARNINGS

#if WITH_DEV_AUTOMATION_TESTS
TArray<TInstancedStruct<FMetaSoundFrontendNodeConfiguration>> FMetaSoundAddNodeConfiguration::CreateTestConfigurations(const FMetasoundFrontendClass& /*InNodeClass*/) const
{
	using namespace Metasound::Experimental::ConfigurableMathNodesPrivate;

	// Qualified, since the unqualified name finds this member function.
	return Metasound::Experimental::ConfigurableMathNodesPrivate::CreateTestConfigurations<FAddOp, FMetaSoundAddNodeConfiguration>();
}
#endif // WITH_DEV_AUTOMATION_TESTS

PRAGMA_DISABLE_EXPERIMENTAL_WARNINGS
bool FMetaSoundSubtractNodeConfiguration::ResolveVertexDataType(const FMetasoundFrontendClass& InClass,
	const FMetasoundFrontendNode& InNode, FName InVertexName, Metasound::EVertexDirection InDirection, FName InDataType,
	FMetaSoundFrontendVertexDataTypeResolution& OutResolution) const
{
	using namespace Metasound::Experimental::ConfigurableMathNodesPrivate;

	const TOptional<FMetasoundFrontendClassInterface> NewInterface = ResolveMathVertexDataType<FSubtractOp>(*this, InVertexName, InDirection, InDataType, OutResolution.DataType);
	if (!NewInterface.IsSet())
	{
		return false;
	}

	// The diff reports the requested vertex, and both variants when the pairing moves.
	OutResolution.Changes.Reset();
	AddInterfaceChanges(InClass.GetInterfaceForNode(InNode), *NewInterface, InVertexName, InDirection, OutResolution.Changes);
	return true;
}

bool FMetaSoundSubtractNodeConfiguration::ApplyVertexDataType(const FMetasoundFrontendClass& /*InClass*/,
	const FMetasoundFrontendNode& /*InNode*/, FName InVertexName, Metasound::EVertexDirection InDirection,
	const FMetaSoundFrontendVertexDataTypeResolution& InResolution)
{
	using namespace Metasound::Experimental::ConfigurableMathNodesPrivate;

	return ApplyMathVertexDataType<FSubtractOp>(VariantSelections, InVertexName, InDirection, InResolution.DataType);
}
PRAGMA_ENABLE_EXPERIMENTAL_WARNINGS

#if WITH_DEV_AUTOMATION_TESTS
TArray<TInstancedStruct<FMetaSoundFrontendNodeConfiguration>> FMetaSoundSubtractNodeConfiguration::CreateTestConfigurations(const FMetasoundFrontendClass& /*InNodeClass*/) const
{
	using namespace Metasound::Experimental::ConfigurableMathNodesPrivate;

	// Qualified, since the unqualified name finds this member function.
	return Metasound::Experimental::ConfigurableMathNodesPrivate::CreateTestConfigurations<FSubtractOp, FMetaSoundSubtractNodeConfiguration>();
}
#endif // WITH_DEV_AUTOMATION_TESTS

PRAGMA_DISABLE_EXPERIMENTAL_WARNINGS
bool FMetaSoundMultiplyNodeConfiguration::ResolveVertexDataType(const FMetasoundFrontendClass& InClass,
	const FMetasoundFrontendNode& InNode, FName InVertexName, Metasound::EVertexDirection InDirection, FName InDataType,
	FMetaSoundFrontendVertexDataTypeResolution& OutResolution) const
{
	using namespace Metasound::Experimental::ConfigurableMathNodesPrivate;

	const TOptional<FMetasoundFrontendClassInterface> NewInterface = ResolveMathVertexDataType<FMultiplyOp>(*this, InVertexName, InDirection, InDataType, OutResolution.DataType);
	if (!NewInterface.IsSet())
	{
		return false;
	}

	// The diff reports the requested vertex, and both variants when the pairing moves.
	OutResolution.Changes.Reset();
	AddInterfaceChanges(InClass.GetInterfaceForNode(InNode), *NewInterface, InVertexName, InDirection, OutResolution.Changes);
	return true;
}

bool FMetaSoundMultiplyNodeConfiguration::ApplyVertexDataType(const FMetasoundFrontendClass& /*InClass*/,
	const FMetasoundFrontendNode& /*InNode*/, FName InVertexName, Metasound::EVertexDirection InDirection,
	const FMetaSoundFrontendVertexDataTypeResolution& InResolution)
{
	using namespace Metasound::Experimental::ConfigurableMathNodesPrivate;

	return ApplyMathVertexDataType<FMultiplyOp>(VariantSelections, InVertexName, InDirection, InResolution.DataType);
}
PRAGMA_ENABLE_EXPERIMENTAL_WARNINGS

#if WITH_DEV_AUTOMATION_TESTS
TArray<TInstancedStruct<FMetaSoundFrontendNodeConfiguration>> FMetaSoundMultiplyNodeConfiguration::CreateTestConfigurations(const FMetasoundFrontendClass& /*InNodeClass*/) const
{
	using namespace Metasound::Experimental::ConfigurableMathNodesPrivate;

	// Qualified, since the unqualified name finds this member function.
	return Metasound::Experimental::ConfigurableMathNodesPrivate::CreateTestConfigurations<FMultiplyOp, FMetaSoundMultiplyNodeConfiguration>();
}
#endif // WITH_DEV_AUTOMATION_TESTS

PRAGMA_DISABLE_EXPERIMENTAL_WARNINGS
bool FMetaSoundDivideNodeConfiguration::ResolveVertexDataType(const FMetasoundFrontendClass& InClass,
	const FMetasoundFrontendNode& InNode, FName InVertexName, Metasound::EVertexDirection InDirection, FName InDataType,
	FMetaSoundFrontendVertexDataTypeResolution& OutResolution) const
{
	using namespace Metasound::Experimental::ConfigurableMathNodesPrivate;

	const TOptional<FMetasoundFrontendClassInterface> NewInterface = ResolveMathVertexDataType<FDivideOp>(*this, InVertexName, InDirection, InDataType, OutResolution.DataType);
	if (!NewInterface.IsSet())
	{
		return false;
	}

	// The diff reports the requested vertex, and both variants when the pairing moves.
	OutResolution.Changes.Reset();
	AddInterfaceChanges(InClass.GetInterfaceForNode(InNode), *NewInterface, InVertexName, InDirection, OutResolution.Changes);
	return true;
}

bool FMetaSoundDivideNodeConfiguration::ApplyVertexDataType(const FMetasoundFrontendClass& /*InClass*/,
	const FMetasoundFrontendNode& /*InNode*/, FName InVertexName, Metasound::EVertexDirection InDirection,
	const FMetaSoundFrontendVertexDataTypeResolution& InResolution)
{
	using namespace Metasound::Experimental::ConfigurableMathNodesPrivate;

	return ApplyMathVertexDataType<FDivideOp>(VariantSelections, InVertexName, InDirection, InResolution.DataType);
}
PRAGMA_ENABLE_EXPERIMENTAL_WARNINGS

#if WITH_DEV_AUTOMATION_TESTS
TArray<TInstancedStruct<FMetaSoundFrontendNodeConfiguration>> FMetaSoundDivideNodeConfiguration::CreateTestConfigurations(const FMetasoundFrontendClass& /*InNodeClass*/) const
{
	using namespace Metasound::Experimental::ConfigurableMathNodesPrivate;

	// Qualified, since the unqualified name finds this member function.
	return Metasound::Experimental::ConfigurableMathNodesPrivate::CreateTestConfigurations<FDivideOp, FMetaSoundDivideNodeConfiguration>();
}
#endif // WITH_DEV_AUTOMATION_TESTS

#undef LOCTEXT_NAMESPACE // MetasoundExperimental_ConfigurableMathNodes
