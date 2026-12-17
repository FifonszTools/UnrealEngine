// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "CoreTypes.h"
#include "Delegates/IDelegateInstance.h"
#include "IDetailCustomization.h"
#include "Templates/SharedPointer.h"
#include "UObject/WeakFieldPtr.h"
#include "UObject/WeakObjectPtrTemplates.h"

class FOptionalProperty;
class IDetailsView;
class IPropertyHandle;
struct FPropertyChangedEvent;

class FEntityComponentCustomization : public IDetailCustomization
{
public:
	static TSharedRef<IDetailCustomization> MakeInstance();
	virtual ~FEntityComponentCustomization() override;

	//~ Begin IDetailCustomization Interface
	virtual void PendingDelete() override;
	virtual void CustomizeDetails(IDetailLayoutBuilder& Detail) override;
	//~ End IDetailCustomization Interface

private:
	enum class EOptionalSelectionState : uint8
	{
		Unset,
		Set,
		Mixed,
	};

	struct FTrackedOptionalProperty
	{
		TWeakFieldPtr<const FOptionalProperty> Property;
		// IPropertyHandle wraps weak references to FPropertyNode and IPropertyUtilities; retain the wrapper itself.
		TSharedPtr<IPropertyHandle> Handle;
		EOptionalSelectionState State = EOptionalSelectionState::Unset;
	};

	static EOptionalSelectionState GetOptionalSelectionState(
		const FOptionalProperty& OptionalProperty,
		const IPropertyHandle& PropertyHandle);

	void UnbindPropertyChangeListener();
	bool IsCustomizedObject(const UObject& Object) const;
	void OnObjectPropertyChanged(UObject* Object, FPropertyChangedEvent& Event);

	TArray<TWeakObjectPtr<UObject>> CustomizedObjects;
	TArray<FTrackedOptionalProperty> TrackedOptionals;
	TWeakPtr<IDetailsView> CachedDetailsView;
	FDelegateHandle PropertyChangedHandle;
};
