// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "Templates/Function.h"
#include "Templates/SharedPointer.h"
#include "Templates/Tuple.h"

class FJsonObject;
class FJsonValue;

namespace UE::A2UI
{

/** A data-model function a host registers by name: called with its arguments resolved, answers a value or null. */
using FA2UIHostFunction = TFunction<TSharedPtr<FJsonValue>(const FJsonObject& Arguments)>;

/**
 * The JSON an A2UI surface binds to. Paths are absolute ("/fields/0/name") or relative to a scope; an array segment is
 * an index or "#field=value", which names an item by one of its fields so a row keeps its identity when items move.
 * A property of a component is a literal, a binding {"path": ...} or a function call {"call": ..., "args": {...}}.
 */
class A2UISLATE_API FA2UIDataModel
{
public:
	/** Adds a function every model can call by name, such as python or typeCatalog; the last registration wins. */
	static void RegisterFunction(const FString& Name, FA2UIHostFunction Function);

	static void UnregisterFunction(const FString& Name);

	explicit FA2UIDataModel(const TSharedRef<FJsonObject>& InRoot);

	void SetRoot(const TSharedRef<FJsonObject>& InRoot);

	const TSharedRef<FJsonObject>& GetRoot() const;

	/** An absolute Path stays as is; a relative one is appended to ScopePath. */
	static FString JoinPath(const FString& ScopePath, const FString& Path);

	/** True for an object with exactly one key, "path"; OutPath receives it. */
	static bool IsBinding(const TSharedPtr<FJsonValue>& Property, FString& OutPath);

	/** True for a binding or a function call: a property that must be re-read as the model changes. */
	static bool IsDynamic(const TSharedPtr<FJsonValue>& Property);

	/** The value at an absolute path, or null when any segment is missing. */
	TSharedPtr<FJsonValue> Resolve(const FString& AbsolutePath) const;

	/**
	 * A property's value in a scope: a literal as is, a binding resolved, a call evaluated. OutReads, when given,
	 * collects every absolute path read with the value it had, which is what a renderer compares to find stale rows.
	 */
	TSharedPtr<FJsonValue> ResolveProperty(const TSharedPtr<FJsonValue>& Property, const FString& ScopePath, TArray<TPair<FString, TSharedPtr<FJsonValue>>>* OutReads = nullptr) const;

	/** Writes a value at an absolute path, creating missing object keys on the way; false when a segment indexes an array that lacks it. */
	bool Set(const FString& AbsolutePath, const TSharedPtr<FJsonValue>& Value);

	/** The length of the array at a path, INDEX_NONE when there is none. */
	int32 CountArray(const FString& AbsolutePath) const;

	/** One scope per item of the array: "<array>/#<KeyField>=<value>" for items with a unique key, "<array>/<index>" otherwise. */
	void GetItemScopes(const FString& ArrayPath, const FString& KeyField, TArray<FString>& OutScopes) const;

private:
	TSharedPtr<FJsonValue> CallFunction(const FJsonObject& Call, const FString& ScopePath, TArray<TPair<FString, TSharedPtr<FJsonValue>>>* OutReads) const;

	TSharedRef<FJsonObject> Root;
};

} // namespace UE::A2UI
