// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/Map.h"
#include "Containers/UnrealString.h"
#include "Containers/VersePath.h"
#include "Templates/SharedPointer.h"

#define UE_API A2UIVERSE_API

class FJsonObject;
class FVerseCodeModel;
class FVerseCodeModelTransactionContext;

namespace UE::A2UI
{

struct FVerseLayoutFile;

/**
 * The refusals a surface shows, by error slot: `<binding>` for a value or for adding a shape row, `<binding>/<index>`
 * and `<binding>/<index>/<field>` for an array element and its sub-binding, `<binding>/rows/<row>` and
 * `<binding>/rows/<row>/<hole>` for a shape row and its cell; `<path>` or `<shape>` for an action named by path.
 */
using FVerseLayoutErrors = TMap<FString, FString>;

/**
 * Layout bindings over the Verse Code Model, and the stock actions that edit through them. Slate-free: the data model
 * a layout reads is plain JSON, and every edit goes through FVerseValueHandle or FVerseShapeEdits, so each action is
 * one edit scope (one undo entry, one announcement of the class) and runs no script.
 *
 * Stock actions, by name, with their context (a layout writes them as `{"event": {"name": ..., "context": ...}}`):
 *   verse.set           {binding | path, [index, field], value}    sets a value
 *   verse.reset         {binding | path, [index, field]}           puts the inherited value back (FVerseValueHandle::ResetToDefault)
 *   verse.insert        {binding | path, [index]}                  a default element at index, or at the end
 *   verse.remove        {binding | path, index}
 *   verse.move          {binding | path, from, to}                 to is counted after the element is taken out
 *   verse.shape.set     {binding | shape, row, hole, value}
 *   verse.shape.add     {binding | shape, [index], [values {hole: text}]}
 *   verse.shape.remove  {binding | shape, row | index}
 *   verse.shape.move    {binding | shape, from, to}
 * A binding name needs the layout; a path or a shape name from the library works on any surface whose key is a class.
 * A shape action on a row may carry rowKey, the row's key as drawn: when the row at that index no longer has it, the
 * action is refused rather than sent to another row.
 */
struct FVerseLayoutBindings
{
	UE_API static const TArray<FString>& GetActionNames();

	/**
	 * The data each binding of Layout reads now on the class, as `/bindings/<name>` of a surface's data model, with the
	 * refusals of Errors in their slots:
	 *   value:  {path, valid, kind, value, display, editable, differsFromDefault, error,
	 *            count, canReorder, elements [{index, path, value, display, editable, canMoveUp, canMoveDown, error, fields {name: {...}}}]}
	 *   shape:  {shape, valid, hasContainer, error, holes [name], choices {hole: [{label, value}]},
	 *            rows [{index, key, opaque, text, canMoveUp, canMoveDown, canRemove, error, cells {hole: {text, items [text], error}}}]}
	 */
	UE_API static TSharedRef<FJsonObject> Build(const TSharedRef<FVerseCodeModelTransactionContext>& Transactions, const UE::Core::FVersePath& ClassVersePath, const FVerseLayoutFile& Layout, const FVerseLayoutErrors& Errors);

	/**
	 * The rows of a library shape on the class, as the `shape` binding of Build gives them, for a surface that builds
	 * its own data model and whose key may not be the class (the state machine editor's). The stock shape actions edit
	 * them given `shape` and `classPath` in their context. A shape nothing defined reads as invalid, with no rows.
	 */
	UE_API static TSharedRef<FJsonObject> BuildShapeBinding(const FVerseCodeModel& CodeModel, const UE::Core::FVersePath& ClassVersePath, FName ShapeName);

	/** What in Layout does not hold on the class now: a value path naming nothing, an unknown shape, a shape container that is not a path. */
	UE_API static TArray<FString> Check(const FVerseCodeModel& CodeModel, const UE::Core::FVersePath& ClassVersePath, const FVerseLayoutFile& Layout);

	/**
	 * Runs a stock action on the class. Every slot of InOutErrors is cleared first; a refusal is put in the action's
	 * slot and also answered as the message. Layout may be null for actions that name a path or a library shape.
	 */
	UE_API static FString RunAction(const TSharedRef<FVerseCodeModelTransactionContext>& Transactions, const UE::Core::FVersePath& ClassVersePath, const FVerseLayoutFile* Layout, const FString& ActionName, const FJsonObject& Context, FVerseLayoutErrors& InOutErrors);
};

} // namespace UE::A2UI

#undef UE_API
