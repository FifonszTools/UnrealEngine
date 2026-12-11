// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "BindableValue/UAFRigVMNativeFunctions.h"

#include "Algo/Find.h"
#include "BindableValue/UAFBindableTypes.h"
#include "BindableValue/UAFNativeFunction.h"
#include "BindableValue/UAFNativeFunctionLibrary.h"
#include "EngineLogs.h"
#include "HAL/PlatformTime.h"
#include "RigVMCore/RigVMExecuteContext.h"
#include "RigVMCore/RigVMFunction.h"
#include "RigVMCore/RigVMMemoryStorage.h"
#include "RigVMCore/RigVMRegistry.h"
#include "RigVMCore/RigVMStruct.h"
#include "RigVMCore/RigVMTemplate.h"
#include "Script/UAFScriptComponent.h"
#include "UObject/StructOnScope.h"
#include "UObject/UnrealType.h"

namespace UE::UAF::RigVMNativeFunctions
{
	namespace Private
	{
		static const FString StructPrefix(TEXT("RigVMFunction_"));

		// The ids gathered from the RigVM registry, so exactly those are unregistered.
		static TArray<FName> RigVMFunctionIds;

		// Units the stateless rule admits that a binding still can't call usefully, named by their struct or a struct they derive from.
		// Struct names rather than categories, since a cooked game has no metadata.
		static const FName ExcludedStructs[] =
		{
			// Debug drawing and visual logging, which are side effects: the Debug and Draw Debug Library categories.
			TEXT("RigVMFunction_DebugBase"),
			TEXT("RigVMFunction_DrawDebugLibraryBase"),
			TEXT("RigUnit_DrawDebugLibraryBase"),

			// Readers of the execute context, which is empty in a binding, so they would give its defaults.
			TEXT("RigVMFunction_GetDeltaTime"),
			TEXT("RigVMFunction_GetAbsoluteTime"),
			TEXT("RigUnit_OwningObject"),
			TEXT("RigVMFunction_IsHostBeingDebugged"),
			TEXT("RigVMFunction_FramesToSeconds"),
			TEXT("RigVMFunction_SecondsToFrames"),
		};

		static bool IsExcluded(const UStruct* InStruct)
		{
			for (const UStruct* Struct = InStruct; Struct != nullptr; Struct = Struct->GetSuperStruct())
			{
				if (Algo::Find(ExcludedStructs, Struct->GetFName()) != nullptr)
				{
					return true;
				}
			}
			return false;
		}

#if WITH_EDITOR
		// Whether the picker offers InFunction: a unit that isn't deprecated, whose every member is a pin, since a member that isn't a pin
		// holds state between calls, and whose arguments are all read and written whole. These checks need metadata, which a cooked game
		// doesn't have, so they only hide a unit: every unit MakeNativeFunction can call is registered, and a binding stored before a unit
		// was deprecated still resolves.
		static bool IsOfferedInEditor(const FRigVMFunction& InFunction)
		{
			if (InFunction.Struct->HasMetaData(FRigVMStruct::DeprecatedMetaName))
			{
				return false;
			}

			for (TFieldIterator<FProperty> It(InFunction.Struct); It; ++It)
			{
				if (FRigVMStruct::GetPinDirectionFromProperty(*It) == ERigVMPinDirection::Hidden)
				{
					return false;
				}
			}

			for (const FRigVMFunctionArgument& Argument : InFunction.GetArguments())
			{
				if (InFunction.IsLazyValue(Argument.Name) || InFunction.IsFixedSizeArray(Argument.Name))
				{
					return false;
				}
			}
			return true;
		}

		// The parts of a unit's category. Units usually inherit it from a base struct, such as Math|Float from the float units' base.
		static TArray<FString> GetUnitCategory(const UStruct* InStruct)
		{
			FString Category;
			InStruct->GetStringMetaDataHierarchical(FRigVMStruct::CategoryMetaName, &Category);
			TArray<FString> Parts;
			Category.ParseIntoArray(Parts, TEXT("|"));
			return Parts;
		}

		// The category the picker lists InFunction in. A template's units differ by type, and so do their categories, mostly by a last part
		// that names the type, such as Math|Float and Math|Int for Min. So a template's units go in the parts of their categories they all
		// share, such as Math, where the template is one function with an overload for each type.
		static FString GetCategory(const FRigVMFunction& InFunction)
		{
			TArray<FString> Category = GetUnitCategory(InFunction.Struct);
			const FRigVMTemplate* Template = InFunction.GetTemplate();
			const int32 NumPermutations = Template != nullptr ? Template->NumPermutations() : 0;
			for (int32 Index = 0; Index < NumPermutations; ++Index)
			{
				const FRigVMFunction* Permutation = Template->GetPermutation(Index);
				if (Permutation == nullptr || Permutation->Struct == nullptr)
				{
					continue;
				}

				const TArray<FString> Other = GetUnitCategory(Permutation->Struct);
				int32 NumShared = 0;
				while (NumShared < Category.Num() && NumShared < Other.Num() && Category[NumShared] == Other[NumShared])
				{
					++NumShared;
				}
				Category.SetNum(NumShared);
			}
			return FString::Join(Category, TEXT("|"));
		}

		// Fills in what the editor shows for InFunction: its name, its category, its tooltip and its inputs' defaults, and whether the picker
		// offers it. The units of a RigVM template, such as Min for float and for int, are one overload group.
		static void Describe(const FRigVMFunction& InFunction, FNativeFunction& InOutFunction)
		{
			const FString Category = GetCategory(InFunction);
			InOutFunction.Category = FText::FromString(Category.IsEmpty() ? FString(TEXT("RigVM")) : TEXT("RigVM|") + Category);
			InOutFunction.bHiddenFromPicker = !IsOfferedInEditor(InFunction);
			InOutFunction.DisplayName = InFunction.Struct->GetDisplayNameText();
			InOutFunction.Tooltip = InFunction.Struct->GetToolTipText();

			const FRigVMTemplate* Template = InFunction.GetTemplate();
			if (Template != nullptr && Template->NumPermutations() > 1)
			{
				InOutFunction.OverloadGroup = FName(*(TEXT("RigVM_") + Template->GetName().ToString()));
			}

			const FStructOnScope Defaults(InFunction.Struct);
			for (FNativeFunctionInput& Input : InOutFunction.Inputs)
			{
				if (const FProperty* Property = InFunction.Struct->FindPropertyByName(Input.Name))
				{
					Input.Tooltip = Property->GetToolTipText();
					Property->ExportTextItem_InContainer(Input.DefaultValue, Defaults.GetStructMemory(), nullptr, nullptr, PPF_None);
				}
			}
		}
#endif

		// An argument of a RigVM function, in the order its memory handles take.
		struct FRigVMArgument
		{
			FName Name;
			const FProperty* Property = nullptr;

			// The enum of a byte-sized enum argument, which an enum input passes its value to.
			const UEnum* Enum = nullptr;

			bool bResult = false;
		};

		// Whether an input holds a value of the argument's type, so its memory can be handed to the unit as it is.
		static bool HoldsArgumentType(const FFunctionArg& InInput, const FProperty* InArgument)
		{
			if (InInput.Property != nullptr)
			{
				return InInput.Property->SameType(InArgument);
			}
			const FStructProperty* StructArgument = CastField<FStructProperty>(InArgument);
			return StructArgument != nullptr && InInput.Struct != nullptr && InInput.Struct->IsChildOf(StructArgument->Struct);
		}

		static bool CallRigVMFunction(FRigVMFunctionPtr InFunctionPtr, TConstArrayView<FRigVMArgument> InArguments, FNativeFunctionContext& InContext)
		{
			// Units only read the context's public data, which no call changes, so each thread reuses one.
			static thread_local FRigVMExtendedExecuteContext ExecuteContext;

			// An enum input holds an int32, while a unit's enum argument is a byte, so its value is passed in one of these.
			uint8 EnumValues[8];
			int32 NumEnumValues = 0;

			TArray<FRigVMMemoryHandle, TInlineAllocator<8>> Handles;
			for (const FRigVMArgument& Argument : InArguments)
			{
				void* Memory = nullptr;
				if (Argument.bResult)
				{
					Memory = InContext.EmplaceResult(Argument.Property);
				}
				else
				{
					const FFunctionArg* Input = InContext.FindInput(Argument.Name);
					if (Input == nullptr)
					{
						return false;
					}

					if (Input->Enum != nullptr)
					{
						if (Input->Enum != Argument.Enum || NumEnumValues == UE_ARRAY_COUNT(EnumValues))
						{
							return false;
						}
						EnumValues[NumEnumValues] = static_cast<uint8>(*static_cast<const int32*>(Input->Memory));
						Memory = &EnumValues[NumEnumValues++];
					}
					else if (HoldsArgumentType(*Input, Argument.Property))
					{
						Memory = Input->Memory;
					}
					else
					{
						return false;
					}
				}
				Handles.Emplace(static_cast<uint8*>(Memory), Argument.Property, nullptr);
			}

			InFunctionPtr(ExecuteContext, Handles, FRigVMPredicateBranchArray());
			return true;
		}
	}

	FName GetFunctionId(const FRigVMFunction& InFunction)
	{
		FString StructName = InFunction.Struct != nullptr ? InFunction.Struct->GetName() : FString();
		StructName.RemoveFromStart(Private::StructPrefix);
		return FName(*(TEXT("RigVM_") + StructName));
	}

	bool MakeNativeFunction(const FRigVMFunction& InFunction, FNativeFunction& OutFunction)
	{
		using namespace Private;

		// A dispatch has wildcard arguments, a unit for another context, such as Control Rig's, needs that context, and a mutable unit
		// runs on its execute pin.
		if (InFunction.Struct == nullptr || InFunction.Factory != nullptr || InFunction.FunctionPtr == nullptr
			|| InFunction.GetExecuteContextStruct() != FRigVMExecuteContext::StaticStruct()
			|| InFunction.Struct->IsChildOf(FRigVMStructMutable::StaticStruct()) || IsExcluded(InFunction.Struct))
		{
			return false;
		}

		TArray<FRigVMArgument> Arguments;
		int32 NumResults = 0;
		for (const FRigVMFunctionArgument& FunctionArgument : InFunction.GetArguments())
		{
			FRigVMArgument& Argument = Arguments.AddDefaulted_GetRef();
			Argument.Name = FunctionArgument.Name;
			Argument.Property = InFunction.Struct->FindPropertyByName(Argument.Name);
			if (Argument.Property != nullptr && Argument.Property->GetElementSize() == 1)
			{
				const FEnumProperty* EnumProperty = CastField<FEnumProperty>(Argument.Property);
				const FByteProperty* ByteProperty = CastField<FByteProperty>(Argument.Property);
				Argument.Enum = EnumProperty != nullptr ? EnumProperty->GetEnum() : (ByteProperty != nullptr ? ByteProperty->Enum.Get() : nullptr);
			}

			// A unit's state is an argument it writes, so a unit that writes more than its result keeps state.
			Argument.bResult = FunctionArgument.bIsWritten || FunctionArgument.Direction == ERigVMFunctionArgumentDirection::Output;
			NumResults += Argument.bResult ? 1 : 0;
			if (Argument.Property == nullptr || FunctionArgument.bIsSliced || !FAnimNextParamType::FromProperty(Argument.Property).IsValid())
			{
				return false;
			}
#if WITH_EDITORONLY_DATA
			if (FBindableValueBase::GetBindableStructForType(FAnimNextParamType::FromProperty(Argument.Property)) == nullptr)
			{
				return false;
			}
#endif
		}
		if (NumResults != 1)
		{
			return false;
		}

		OutFunction.Id = GetFunctionId(InFunction);
		OutFunction.Invoke = [FunctionPtr = InFunction.FunctionPtr, Arguments](FNativeFunctionContext& InContext)
		{
			return CallRigVMFunction(FunctionPtr, Arguments, InContext);
		};
#if WITH_EDITOR
		for (const FRigVMArgument& Argument : Arguments)
		{
			if (Argument.bResult)
			{
				OutFunction.ReturnType = FAnimNextParamType::FromProperty(Argument.Property);
			}
			else
			{
				FNativeFunctionInput& Input = OutFunction.Inputs.AddDefaulted_GetRef();
				Input.Name = Argument.Name;
				Input.Type = FAnimNextParamType::FromProperty(Argument.Property);
			}
		}
		Describe(InFunction, OutFunction);
#endif
		return true;
	}
}

namespace UE::UAF::Private
{
	void RegisterRigVMNativeFunctions()
	{
		// Gathered once, on the game thread, as the registry is read unsynchronized while bindings resolve, and every id a binding
		// stores must be registered before it first resolves.
		const double StartSeconds = FPlatformTime::Seconds();
		int32 NumRejected = 0;
		for (const FRigVMFunction& RigVMFunction : FRigVMRegistry::Get().GetFunctions())
		{
			FNativeFunction Function;
			if (!RigVMNativeFunctions::MakeNativeFunction(RigVMFunction, Function))
			{
				++NumRejected;
				continue;
			}
			// A struct with more than one RigVM function is registered for its first.
			if (FNativeFunctionRegistry::Find(Function.Id) != nullptr)
			{
				++NumRejected;
				continue;
			}
			RigVMNativeFunctions::Private::RigVMFunctionIds.Add(Function.Id);
			FNativeFunctionRegistry::Register(MoveTemp(Function));
		}

		UE_LOGF(LogAnimation, Log, "Registered %d RigVM functions as native functions, and rejected %d, in %.1f ms.",
			RigVMNativeFunctions::Private::RigVMFunctionIds.Num(), NumRejected, (FPlatformTime::Seconds() - StartSeconds) * 1000.0);
	}

	void UnregisterRigVMNativeFunctions()
	{
		for (const FName Id : RigVMNativeFunctions::Private::RigVMFunctionIds)
		{
			FNativeFunctionRegistry::Unregister(Id);
		}
		RigVMNativeFunctions::Private::RigVMFunctionIds.Reset();
	}
}
