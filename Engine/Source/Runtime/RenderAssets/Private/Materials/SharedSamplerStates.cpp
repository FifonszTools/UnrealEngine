// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Materials/SharedSamplerStates.h"

#include "Engine/Texture2D.h"
#include "Engine/TextureLODSettings.h"
#include "Misc/App.h"
#include "Misc/DelayedAutoRegister.h"
#include "RenderingThread.h"
#include "RHIStaticStates.h"

void FSharedSamplerState::InitRHI(FRHICommandListBase&)
{
	const float MipMapBias = UTexture2D::GetGlobalMipMapLODBias();

	const UTextureLODSettings* TextureLODSettings = UTextureLODSettings::GetActive();
	FSamplerStateInitializerRHI SamplerStateInitializer
	(
	(ESamplerFilter)TextureLODSettings->GetSamplerFilter(TEXTUREGROUP_World),
		bWrap ? AM_Wrap : AM_Clamp,
		bWrap ? AM_Wrap : AM_Clamp,
		bWrap ? AM_Wrap : AM_Clamp,
		MipMapBias,
		TextureLODSettings->GetTextureLODGroup(TEXTUREGROUP_World).MaxAniso
	);
	SamplerStateRHI = RHICreateSamplerState(SamplerStateInitializer);
}

FSharedSamplerState* Wrap_WorldGroupSettings = NULL;
FSharedSamplerState* Clamp_WorldGroupSettings = NULL;

void InitializeSharedSamplerStates()
{
	if (!Wrap_WorldGroupSettings && FApp::CanEverRender())
	{
		Wrap_WorldGroupSettings = new FSharedSamplerState(true);
		Clamp_WorldGroupSettings = new FSharedSamplerState(false);
		BeginInitResource(Wrap_WorldGroupSettings);
		BeginInitResource(Clamp_WorldGroupSettings);
	}
}

static FDelayedAutoRegisterHelper GInitializeSharedSamplerStates(EDelayedRegisterRunPhase::DeviceProfileManagerReady, [] { InitializeSharedSamplerStates(); });

void GetWorldGroupSamplerStates(FRHISamplerState*& OutWrap, FRHISamplerState*& OutClamp)
{
	OutWrap = Wrap_WorldGroupSettings ? Wrap_WorldGroupSettings->SamplerStateRHI.GetReference() : nullptr;
	OutClamp = Clamp_WorldGroupSettings ? Clamp_WorldGroupSettings->SamplerStateRHI.GetReference() : nullptr;
	if (GIsRHIInitialized)
	{
		if (!OutWrap)
		{
			OutWrap = TStaticSamplerState<SF_Trilinear, AM_Wrap, AM_Wrap, AM_Wrap>::GetRHI();
		}
		if (!OutClamp)
		{
			OutClamp = TStaticSamplerState<SF_Trilinear, AM_Clamp, AM_Clamp, AM_Clamp>::GetRHI();
		}
	}
}
