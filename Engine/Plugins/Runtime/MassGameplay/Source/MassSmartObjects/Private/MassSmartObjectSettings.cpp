// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "MassSmartObjectSettings.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(MassSmartObjectSettings)

#if WITH_EDITOR
void UMassSmartObjectSettings::PostEditChangeChainProperty(FPropertyChangedChainEvent& PropertyChangedEvent)
{
	Super::PostEditChangeChainProperty(PropertyChangedEvent);

	FProperty* Property = PropertyChangedEvent.Property;
	FProperty* MemberProperty = nullptr;
	if (PropertyChangedEvent.PropertyChain.GetActiveMemberNode())
	{
		MemberProperty = PropertyChangedEvent.PropertyChain.GetActiveMemberNode()->GetValue();
	}

	if (MemberProperty != nullptr && Property != nullptr)
	{
		const FName MemberPropertyName = MemberProperty->GetFName();
		if (MemberPropertyName == GET_MEMBER_NAME_CHECKED(UMassSmartObjectSettings, SmartObjectTag)
			|| MemberPropertyName == GET_MEMBER_NAME_CHECKED(UMassSmartObjectSettings, SearchExtents))
		{
			OnAnnotationSettingsChanged.Broadcast();
		}
	}
}

void UMassSmartObjectSettings::PostEditUndo()
{
	Super::PostEditUndo();

	OnAnnotationSettingsChanged.Broadcast();
}
#endif // WITH_EDITOR
