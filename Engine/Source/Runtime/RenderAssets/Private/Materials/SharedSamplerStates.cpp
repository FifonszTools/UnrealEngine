// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Materials/SharedSamplerStates.h"

#include "Engine/Texture2D.h"
#include "Engine/TextureLODSettings.h"
#include "Misc/App.h"
#include "Misc/DelayedAutoRegister.h"
#include "RenderingThread.h"
#include "RHIStaticStates.h"

FSharedSamplerStateSettings FSharedSamplerStateSettings::Read(const UTextureLODSettings* TextureLODSettings)
{
	check(IsInGameThread());
	const FTextureLODGroup DefaultGroup;
	const FTextureLODGroup& Group = TextureLODSettings ? TextureLODSettings->GetTextureLODGroup(TEXTUREGROUP_World) : DefaultGroup;

	FSharedSamplerStateSettings Settings;
	Settings.Filter = (ESamplerFilter)Group.Filter;
	Settings.MaxAnisotropy = Group.MaxAniso;
	Settings.MipBias = UTexture2D::GetGlobalMipMapLODBias();
	return Settings;
}

void FSharedSamplerState::InitRHI(FRHICommandListBase&)
{
	const ESamplerAddressMode AddressMode = bWrap ? AM_Wrap : AM_Clamp;
	const FSamplerStateInitializerRHI SamplerStateInitializer(Settings.Filter, AddressMode, AddressMode, AddressMode, Settings.MipBias, Settings.MaxAnisotropy);
	SamplerStateRHI = RHICreateSamplerState(SamplerStateInitializer);
}

FSharedSamplerState* Wrap_WorldGroupSettings = NULL;
FSharedSamplerState* Clamp_WorldGroupSettings = NULL;

void InitializeSharedSamplerStates()
{
	if (!Wrap_WorldGroupSettings && FApp::CanEverRender())
	{
		const FSharedSamplerStateSettings Settings = FSharedSamplerStateSettings::Read(UTextureLODSettings::GetActive());
		Wrap_WorldGroupSettings = new FSharedSamplerState(true, Settings);
		Clamp_WorldGroupSettings = new FSharedSamplerState(false, Settings);
		BeginInitResource(Wrap_WorldGroupSettings);
		BeginInitResource(Clamp_WorldGroupSettings);
	}
}

static FDelayedAutoRegisterHelper GInitializeSharedSamplerStates(EDelayedRegisterRunPhase::DeviceProfileManagerReady, [] { InitializeSharedSamplerStates(); });

void RefreshSharedSamplerStates()
{
	FSharedSamplerState* WrapState = Wrap_WorldGroupSettings;
	FSharedSamplerState* ClampState = Clamp_WorldGroupSettings;
	if (!WrapState && !ClampState)
	{
		return;
	}

	// Before the RHI is up the states only take the settings, which their InitRHI uses once it is
	const FSharedSamplerStateSettings Settings = FSharedSamplerStateSettings::Read(UTextureLODSettings::GetActive());
	ENQUEUE_RENDER_COMMAND(RefreshSharedSamplerStatesCommand)(
		[WrapState, ClampState, Settings](FRHICommandListImmediate& RHICmdList)
	{
		for (FSharedSamplerState* State : { WrapState, ClampState })
		{
			if (State)
			{
				State->Settings = Settings;
				if (GDynamicRHI)
				{
					State->ReleaseRHI();
					State->InitRHI(RHICmdList);
				}
			}
		}
	});
}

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
