// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/Map.h"
#include "Internationalization/Text.h"
#include "Param/ParamType.h"
#include "Templates/Function.h"
#include "Templates/SharedPointer.h"
#include "UObject/NameTypes.h"
#include "UObject/WeakObjectPtrTemplates.h"

class IDetailChildrenBuilder;
class IPropertyHandle;
class UObject;
struct FUAFPropertyBinding;

namespace UE::UAF
{
	struct FNativeFunction;
}

namespace UE::UAF::Editor
{
	/**
	 * What a native binding customization gets to show and edit the call a bindable is bound to.
	 * A customization can keep it: its callbacks hold the bindable's customization weakly.
	 */
	struct FNativeBindingCustomizationContext
	{
		/** The bound function, or null when it isn't registered. */
		const FNativeFunction* Function = nullptr;

		/** The type of the bound property. Invalid when it takes any type. */
		FAnimNextParamType TargetType;

		/** The Arguments array of the bound call. */
		TSharedPtr<IPropertyHandle> ArgumentsHandle;

		/** The objects the details panel edits, so a customization can differ between editors. */
		TArray<TWeakObjectPtr<UObject>> EditedObjects;

		/**
		 * Whether the arguments match the function's inputs.
		 * When they don't, Update Arguments fixes them before they can be edited.
		 */
		bool bArgumentsEditable = true;

		/**
		 * The binding of the first selected bindable.
		 * Rows are only built when every selected bindable has the same binding.
		 */
		TFunction<const FUAFPropertyBinding*()> GetBinding;

		/** Edits the binding of every selected bindable in one transaction. InEdit returns whether it changed the binding. */
		TFunction<void(const FText& InTransactionName, TFunctionRef<bool(FUAFPropertyBinding&)> InEdit)> EditBinding;

		/** The handle of the argument called InName, or null when the call has none. */
		UAFEDITOR_API TSharedPtr<IPropertyHandle> FindArgumentHandle(FName InName) const;

		/**
		 * Adds the row an argument gets without a customization: its bindable, named after it, with its input's tooltip.
		 * An argument the registered function has no input for is marked as removed.
		 */
		UAFEDITOR_API void AddArgumentRow(FName InName, IDetailChildrenBuilder& InChildBuilder) const;
	};

	/** Shows the arguments of a call to a native function in a details panel, in place of a row for each argument. */
	class INativeBindingCustomization
	{
	public:
		virtual ~INativeBindingCustomization() = default;

		/**
		 * Adds the rows for the call.
		 * Called each time the details panel rebuilds the bindable's rows, on a customization made for that rebuild.
		 * Widgets that outlive the rebuild must hold the customization weakly.
		 */
		virtual void CustomizeArguments(const FNativeBindingCustomizationContext& InContext, IDetailChildrenBuilder& InChildBuilder) = 0;

		/**
		 * Called after CustomizeArguments when the call can have changed without a rebuild, such as from an argument's row or an undo.
		 * Typing a call reads its bound arguments' sources, so a customization types it here rather than in widgets read every frame.
		 */
		virtual void Refresh()
		{
		}
	};

	/** Makes the customization for a bound call, or returns null for the rows the call gets without one. */
	using FOnMakeNativeBindingCustomization = TFunction<TSharedPtr<INativeBindingCustomization>(const FNativeBindingCustomizationContext&)>;

	/**
	 * The customizations native functions show their calls with.
	 * Registered from editor module startup and unregistered from shutdown, on the game thread.
	 */
	struct FNativeBindingCustomizationRegistry
	{
		/**
		 * Registers InMakeCustomization for the function registered as InName, or for every overload in the group called InName.
		 * Replaces one already registered under InName.
		 */
		static UAFEDITOR_API void Register(FName InName, FOnMakeNativeBindingCustomization&& InMakeCustomization);

		/** Unregisters the customization registered under InName. Does nothing when there is none. */
		static UAFEDITOR_API void Unregister(FName InName);

		/**
		 * The customization for a call of InFunction, from the one registered for its id, otherwise for its overload group.
		 * Null when there is none, or when the one registered returns null.
		 */
		[[nodiscard]] static UAFEDITOR_API TSharedPtr<INativeBindingCustomization> MakeCustomization(const FNativeFunction& InFunction,
			const FNativeBindingCustomizationContext& InContext);

	private:
		// The customizations by name. Function-local, so a registration from another file's static initialization finds it constructed.
		static TMap<FName, FOnMakeNativeBindingCustomization>& GetCustomizations();
	};

	/**
	 * Makes the customization of a call that reads a field of an object, such as Data Asset Property.
	 * It shows the object's row, a class row when the object is bound, and a picker of the class's properties.
	 * InObjectInput names the input that holds the object, and InFieldInput the input that holds its FUAFObjectFieldReference.
	 */
	UAFEDITOR_API TSharedRef<INativeBindingCustomization> MakeObjectFieldCustomization(FName InObjectInput, FName InFieldInput);

	// Registers and unregisters the customizations of the native functions UAF provides.
	void RegisterNativeBindingCustomizations();
	void UnregisterNativeBindingCustomizations();
}
