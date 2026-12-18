// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "MassRenderStateBindings.h"

#include "Decal/MassDecalRenderStateBinding.h"
#include "Light/MassLightRenderStateBinding.h"
#include "Mesh/MassStaticMeshRenderStateBinding.h"

namespace UE::MassEngine::RenderState
{
	TConstArrayView<FMassRenderStateBinding> GetBindings()
	{
		static const FMassRenderStateBinding Bindings[] =
		{
			GetStaticMeshBinding(),
			GetLightBinding(),
			GetDecalBinding(),
		};
		return Bindings;
	}
}
