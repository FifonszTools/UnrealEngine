// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "AssetOperations/NiagaraStackHandle.h"
#include "Misc/Guid.h"
#include "NiagaraTypes.h"
#include "StructUtils/InstancedStruct.h"
#include "UObject/NameTypes.h"
#include "UObject/ObjectMacros.h"
#include "UObject/ObjectPtr.h"

#include "NiagaraScriptCallHandles.generated.h"

class UNiagaraDataInterface;

namespace UE::Niagara::AssetOperations::Private
{
	struct FHandleAccess;
}

/** What a script call is in the system or emitter that holds it. */
UENUM(meta = (PythonType))
enum class ENiagaraScriptCallKind : uint8
{
	/** A module in one of the scripts of a system or emitter, a Set Parameters module included. */
	Module,

	/** A dynamic input supplying the value of an input of another script call. */
	DynamicInput,
};

/** How an input of a script call holds its value, as a script default or as what the stack sets in its place. */
UENUM(meta = (PythonType))
enum class ENiagaraScriptCallInputValueMode : uint8
{
	/** No value: the called script gives the input no default. */
	None,

	/** A constant of the input's type. */
	Local,

	/** Reads a parameter. */
	Linked,

	/** A data interface of the input's class. */
	DataInterface,

	/** An object asset, or none. */
	Object,

	/** A custom HLSL expression. */
	Expression,

	/** A dynamic input: another script call supplies the value, which the value's DynamicInput names. */
	Dynamic,

	/**
	 * A value in none of the forms above: a default the called script computes in its graph, or an override such as one left behind when its
	 * input changed type. Such an override can be reset; such a default has nothing to reset to.
	 */
	Unsupported,
};

/**
 * Identifies one call of a script placed in a stack: a module, or a dynamic input on an input of another call in that stack.
 *
 * The asset operations issue it, so a caller cannot assemble one for a call that is not there. It names its stack and the call's id and holds
 * nothing of either, so it stays good when a merge or an undo replaces the objects behind the call. Like its stack handle it names no system:
 * the asset operations that take one look the call up in the system they are given, and refuse a handle whose call that system's stack does
 * not have, as after the call is removed or moved to another stack. FNiagaraScriptCallInputHandle names one input of the call.
 *
 * The operations issue it as an FNiagaraModuleHandle or an FNiagaraDynamicInputHandle, which add nothing to it, and take this type where both
 * kinds apply alike, as the input operations do. Where a call can be of either kind, as an input handle's call, it is this type.
 */
USTRUCT(meta = (PythonType, ScriptName = "NiagaraScriptCallHandle"))
struct FNiagaraScriptCallHandle
{
	GENERATED_BODY()

	FNiagaraScriptCallHandle() = default;

	/** False for a default-constructed handle, which names no call. Whether the call is still placed is for the system that has it to say. */
	bool IsValid() const
	{
		return Stack.IsValid() && NodeId.IsValid();
	}

	/** The stack the call is placed in; for a dynamic input, the stack of the module it supplies. */
	const FNiagaraStackHandle& GetStack() const
	{
		return Stack;
	}

	bool operator==(const FNiagaraScriptCallHandle& Other) const
	{
		return Stack == Other.Stack && NodeId == Other.NodeId;
	}

protected:
	FNiagaraScriptCallHandle(const FNiagaraStackHandle& InStack, const FGuid& InNodeId)
		: Stack(InStack)
		, NodeId(InNodeId)
	{
	}

private:
	friend struct UE::Niagara::AssetOperations::Private::FHandleAccess;

	UPROPERTY()
	FNiagaraStackHandle Stack;

	/** The id of the node that makes the call. Emitters made from the same emitter share node ids, so it names a call only within its stack. */
	UPROPERTY()
	FGuid NodeId;
};

template<>
struct TStructOpsTypeTraits<FNiagaraScriptCallHandle> : public TStructOpsTypeTraitsBase2<FNiagaraScriptCallHandle>
{
	enum
	{
		WithIdenticalViaEquality = true,
	};
};

/**
 * Identifies one module placed in a stack: a call that has a place in its stack's order and that the module operations add, remove, enable
 * and disable. The asset operations issue it from a stack's modules and from the module operations that add one.
 */
USTRUCT(meta = (PythonType, ScriptName = "NiagaraModuleHandle"))
struct FNiagaraModuleHandle : public FNiagaraScriptCallHandle
{
	GENERATED_BODY()

	FNiagaraModuleHandle() = default;

private:
	friend struct UE::Niagara::AssetOperations::Private::FHandleAccess;

	FNiagaraModuleHandle(const FNiagaraStackHandle& InStack, const FGuid& InNodeId)
		: FNiagaraScriptCallHandle(InStack, InNodeId)
	{
	}
};

template<>
struct TStructOpsTypeTraits<FNiagaraModuleHandle> : public TStructOpsTypeTraitsBase2<FNiagaraModuleHandle>
{
	enum
	{
		WithIdenticalViaEquality = true,
	};
};

/**
 * Identifies one dynamic input: a call that supplies the value of one input of another call, a module or a dynamic input, and has no place
 * in its stack's order. The asset operations issue it from the input it supplies, and name that input back from it.
 */
USTRUCT(meta = (PythonType, ScriptName = "NiagaraDynamicInputHandle"))
struct FNiagaraDynamicInputHandle : public FNiagaraScriptCallHandle
{
	GENERATED_BODY()

	FNiagaraDynamicInputHandle() = default;

private:
	friend struct UE::Niagara::AssetOperations::Private::FHandleAccess;

	FNiagaraDynamicInputHandle(const FNiagaraStackHandle& InStack, const FGuid& InNodeId)
		: FNiagaraScriptCallHandle(InStack, InNodeId)
	{
	}
};

template<>
struct TStructOpsTypeTraits<FNiagaraDynamicInputHandle> : public TStructOpsTypeTraitsBase2<FNiagaraDynamicInputHandle>
{
	enum
	{
		WithIdenticalViaEquality = true,
	};
};

/** A value as an input of a script call holds it, read by the asset operations. Only the member its mode names is set. */
USTRUCT(meta = (PythonType, ScriptName = "NiagaraScriptCallInputValue"))
struct FNiagaraScriptCallInputValue
{
	GENERATED_BODY()

	UPROPERTY(meta = (PythonReadOnly))
	ENiagaraScriptCallInputValueMode Mode = ENiagaraScriptCallInputValueMode::None;

	/** The constant, as a struct of the input's type. */
	UPROPERTY(meta = (PythonReadOnly))
	FInstancedStruct LocalValue;

	/** The parameter the input reads. */
	UPROPERTY()
	FNiagaraVariableBase LinkedParameter;

	/** The one in the input's graph, or its class default when the graph has none, so it can be the called script's own object. The Edit API gives Python a copy. */
	UPROPERTY(meta = (PythonReadOnly))
	TObjectPtr<const UNiagaraDataInterface> DataInterface;

	UPROPERTY(meta = (PythonReadOnly))
	TObjectPtr<UObject> Object;

	/** The HLSL a custom expression computes the value with. */
	UPROPERTY(meta = (PythonReadOnly))
	FString Expression;

	/** The dynamic input call that supplies the value. */
	UPROPERTY(meta = (PythonReadOnly))
	FNiagaraDynamicInputHandle DynamicInput;
};

/**
 * Identifies one input of a script call, as the called script declares it. An input a static switch currently culls keeps its handle and its value.
 *
 * The asset operations issue it, from the inputs they list for a call. An operation refuses it when the system it is given does not have its
 * call, as FNiagaraScriptCallHandle describes, and when the called script no longer declares the input.
 */
USTRUCT(meta = (PythonType, ScriptName = "NiagaraScriptCallInputHandle"))
struct FNiagaraScriptCallInputHandle
{
	GENERATED_BODY()

	FNiagaraScriptCallInputHandle() = default;

	/** False for a default-constructed handle, which names no input. Whether its call is still placed is for the system that has it to say. */
	bool IsValid() const
	{
		return ScriptCall.IsValid();
	}

	const FNiagaraScriptCallHandle& GetScriptCall() const
	{
		return ScriptCall;
	}

	/** In its Module namespace, such as Module.SpawnRate. */
	FName GetName() const
	{
		return Variable.GetName();
	}

	const FNiagaraTypeDefinition& GetType() const
	{
		return Variable.GetType();
	}

	const FNiagaraVariableBase& GetVariable() const
	{
		return Variable;
	}

	bool operator==(const FNiagaraScriptCallInputHandle& Other) const
	{
		return ScriptCall == Other.ScriptCall && Variable == Other.Variable;
	}

private:
	friend struct UE::Niagara::AssetOperations::Private::FHandleAccess;

	UPROPERTY()
	FNiagaraScriptCallHandle ScriptCall;

	UPROPERTY()
	FNiagaraVariableBase Variable;
};

template<>
struct TStructOpsTypeTraits<FNiagaraScriptCallInputHandle> : public TStructOpsTypeTraitsBase2<FNiagaraScriptCallInputHandle>
{
	enum
	{
		WithIdenticalViaEquality = true,
	};
};
