// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "NessTypes.h"
#include "Containers/Array.h"
#include "Containers/ArrayView.h"

class FProperty;
class UClass;
class UEnum;
class UField;
class UStruct;

namespace Ness::UE
{

class FPreparedDefault;

////////////////////////////////////////////////////////////////////////////////////////////////
// Struct binding and removal

struct FIndexedStruct
{
	FBindId			Id;
	const UStruct*	Struct;
	friend bool operator==(FIndexedStruct, FIndexedStruct) = default;
	friend uint32 GetTypeHash(FIndexedStruct In) { return GetTypeHash(In.Id); }
};

FType			IndexType(const UField* Field);
FBindId			BindStruct(const UStruct* Struct);
int32			BindStructs(TConstArrayView<const UStruct*> Structs);
// Binds the schemas of NewStructs and of the data-defined types they reach, first dropping any other type holding their name's id
// @pre All input structs must have the same IsNative() value.
// @param OutBoundStructs appends only the structs it bound, leaving their defaults to the caller
void			BindStructSchemas(TConstArrayView<const UStruct*> NewStructs, TArray<FIndexedStruct>& OutBoundStructs);
FPreparedDefault PrepareStructDefault(const UStruct* Struct);
void			CommitStructDefault(FBindId Id, FPreparedDefault&& Default);
void			BindStructDefaults(TConstArrayView<FIndexedStruct> Structs);
// Drops what Struct is bound as, looked up by pointer rather than by its current name. No-op if it isn't bound
void			DropStruct(const UStruct* Struct);
void			DropTypes(TConstArrayView<const UStruct*> Structs, TConstArrayView<const UEnum*> Enums);

////////////////////////////////////////////////////////////////////////////////////////////////
// Flush operations

void			SchemaBindPendingDataDefinedTypes();
bool			HasPendingDataDefinedTypes();
uint32			GetSchemaBindGeneration();
void			NoteSchemaBound();
void			QueueDefaultBinds(TConstArrayView<FIndexedStruct> Bound);
void			DispatchDefaultBinds();
bool			HasPendingDefaultBinds();

////////////////////////////////////////////////////////////////////////////////////////////////
// Policy queries and configuration

bool			ShouldBind(const FProperty* Property);
// Nearest class in InClass's super chain (self included) with bindable content, or null when the whole chain is empty
const UClass*	FindEffectiveClass(const UClass* InClass);
bool			HasSerializer(const UClass* Class);
bool			HasNessCompatibleSerializer(const UClass* Class);

} // namespace Ness::UE
