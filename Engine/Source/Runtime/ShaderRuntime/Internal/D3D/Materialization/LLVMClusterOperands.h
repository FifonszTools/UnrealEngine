// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

// GPU Reshape and the D3D runtime headers are only on the include path for Desktop platforms
#if WITH_SHADER_RUNTIME_D3D

#include "CoreMinimal.h"
#include "LLVMClusterCommon.h"
#include "D3D/Materialization/LLVMTableHandler.h"
#include "GPUReshape/LLVM/LLVMHeader.h"
#include "GPUReshape/LLVM/LLVMRecord.h"

enum class EClusterOperandClass : uint8
{
	Literal,
	Type,
	RelativeValue,
	AbsoluteValue
};

template<typename A>
inline void ClusterWriteVarUInt(TArray<uint8, A>& Out, uint64 Value)
{
	constexpr uint32 MaxVarUIntBytes = 9;

	uint8 Bytes[MaxVarUIntBytes];
	const uint32 ByteCount = WriteVarUInt(Value, Bytes);
	Out.Append(Bytes, ByteCount);
}

inline uint64 ClusterPackOperand(EClusterOperandKind Kind, uint64 Value)
{
	return (Value << GClusterOperandKindBits) | static_cast<uint64>(Kind);
}

inline bool FitsOperand(uint64 Value)
{
	return (Value >> (64 - GClusterOperandKindBits)) == 0;
}

inline bool IsTerminatorRecord(uint32 Id)
{
	switch (static_cast<LLVMFunctionRecord>(Id))
	{
		case LLVMFunctionRecord::InstRet:
		case LLVMFunctionRecord::InstBr:
		case LLVMFunctionRecord::InstSwitch:
		case LLVMFunctionRecord::InstUnreachable:
			return true;
		default:
			return false;
	}
}

inline bool IsBlockIdOperand(LLVMFunctionRecord Kind, uint32 OpIndex)
{
	switch (Kind)
	{
		case LLVMFunctionRecord::InstBr:
			return OpIndex < 2;
		case LLVMFunctionRecord::InstPhi:
		case LLVMFunctionRecord::InstSwitch:
			return OpIndex >= 2 && (OpIndex % 2) == 0;
		default:
			return false;
	}
}

inline bool IsCallRecord(LLVMFunctionRecord Kind)
{
	switch (Kind)
	{
		case LLVMFunctionRecord::InstCall:
		case LLVMFunctionRecord::InstCall2:
			return true;
		default:
			return false;
	}
}

struct FClusterClassifyType
{
	void operator()(uint32& Offset) const
	{
		if (Offset < static_cast<uint32>(Classes->Num()))
		{
			(*Classes)[Offset] = EClusterOperandClass::Type;
		}

		Offset++;
	}

	/** Operand classes being filled */
	TArray<EClusterOperandClass, TInlineAllocator<24>>* Classes = nullptr;
};

struct FClusterClassifyRelative
{
	void operator()(uint32& Offset, bool bWithForwardType) const
	{
		if (Offset >= static_cast<uint32>(Classes->Num()))
		{
			Offset++;
			return;
		}

		(*Classes)[Offset] = EClusterOperandClass::RelativeValue;
		const uint32 Ref = Record->Op32(Offset);
		Offset++;

		// Forward references carry their type
		if (bWithForwardType && Ref >= GClusterForwardReferenceThreshold && Offset < static_cast<uint32>(Classes->Num()))
		{
			(*Classes)[Offset] = EClusterOperandClass::Type;
			Offset++;
		}
	}

	/** Operand classes being filled */
	TArray<EClusterOperandClass, TInlineAllocator<24>>* Classes = nullptr;

	/** Record being classified */
	const LLVMRecord* Record = nullptr;
};

struct FClusterClassifyAbsolute
{
	void operator()(uint32& Offset) const
	{
		if (Offset < static_cast<uint32>(Classes->Num()))
		{
			(*Classes)[Offset] = EClusterOperandClass::AbsoluteValue;
		}

		Offset++;
	}

	/** Operand classes being filled */
	TArray<EClusterOperandClass, TInlineAllocator<24>>* Classes = nullptr;
};

inline void ClassifyOperands(const LLVMRecord& Record, TArray<EClusterOperandClass, TInlineAllocator<24>>& Classes)
{
	Classes.Init(EClusterOperandClass::Literal, Record.opCount);

	// The handler wants a mutable record, nothing is written
	LLVMRecord Mutable = Record;

	Table::FunctionRecord(
		static_cast<LLVMFunctionRecord>(Record.id),
		Mutable,
		FClusterClassifyType{ &Classes },
		FClusterClassifyRelative{ &Classes, &Record },
		FClusterClassifyAbsolute{ &Classes }
	);
}

#endif // WITH_SHADER_RUNTIME_D3D
