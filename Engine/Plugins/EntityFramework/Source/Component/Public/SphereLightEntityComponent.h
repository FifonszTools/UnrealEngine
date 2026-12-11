// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Bounded.h"
#include "LightEntityComponent.h"

#include "SceneGraph.sphere_light_component.gen.h"

#define UE_API COMPONENT_API

namespace verse {

class sphere_light_component : public light_component
{
	SPHERE_LIGHT_COMPONENT_DEF();

public:

	//~Begin light_component interface
	virtual void PushValuesToLightComponent() override;
	virtual ESceneGraphLightType GetLightType() const override
	{
		return ESceneGraphLightType::Sphere;
	}
	//~End light_component interface

	UE_API virtual void FillLightFragments(FMassLightFragment& OutLight,
		FMassLightRadianceFragment& OutRadiance,
		FMassLightInfluenceFragment& OutInfluence,
		FMassLightAssetsFragment& OutAssets) const override;

	UE_API double GetIntensity(Eaccessor);
	UE_API void SetIntensity(Eaccessor, double InIntensity);

	UE_API TOptional<double> GetAttenuationRadius(Eaccessor);
	UE_API void SetAttenuationRadius(Eaccessor, TOptional<double> const& InAttenuationRadius);

	UE_API double GetSourceRadius(Eaccessor);
	UE_API void SetSourceRadius(Eaccessor, double InSourceRadius);

	UE_API void GetBoundedGlobalBox(FBoundedBox& OutBoundedBox) const;
	UE_API void GetBoundedLocalBox(FBoundedBox& OutBoundedBox) const;

	/////////////////////////////////////////////////////////////////////////////////
	// FN1 Internal Extensions BEGIN

#if WITH_EDITOR
	bool GetUseInverseSquaredFalloff() const { return UseInverseSquaredFalloff.Get(); }
	double GetLightFalloffExponent() const { return LightFalloffExponent.Get(); }
	UE_API void SetUseInverseSquaredFalloff(bool bUseInverseSquaredFalloff);
	UE_API void SetLightFalloffExponent(double InLightFalloffExponent);
#endif // WITH_EDITOR

	// FN1 Internal Extensions END
	/////////////////////////////////////////////////////////////////////////////////

private:

	UE_API void OnRep__Intensity();
	UE_API void OnRep__AttenuationRadius();
	UE_API void OnRep__SourceRadius();

	/** Push property modifications to the presentation */
	void UpdateIntensity();
	void UpdateAttenuationRadius();
	void UpdateSourceRadius();
	void UpdateFalloff();

	verse::TPtr<double> _Intensity;
	verse::TPtr<TOptional<double>> _AttenuationRadius;
	verse::TPtr<double> _SourceRadius;

	/////////////////////////////////////////////////////////////////////////////////
	// FN1 Internal Extensions BEGIN

	TVal<bool> UseInverseSquaredFalloff;
	TVal<double> LightFalloffExponent;

	// FN1 Internal Extensions END
	/////////////////////////////////////////////////////////////////////////////////
};

}

#undef UE_API
