// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Bounded.h"
#include "LightEntityComponent.h"

#include "SceneGraph.spot_light_component.gen.h"

#define UE_API COMPONENT_API

namespace verse {

class spot_light_component : public light_component
{
	SPOT_LIGHT_COMPONENT_DEF();

public:

	/** Override PostEditChangeProperty so that we can make sure the inner cone/outer cone constraints are met on editor changes (inner cone <= outer cone) */
#if WITH_EDITOR
	UE_API virtual void PostEditChangeProperty(FPropertyChangedEvent& PropertyChangedEvent) override;
#endif
	//~Begin component interface
	//~End component interface

	//~Begin light_component interface
	virtual void PushValuesToLightComponent() override;
	virtual ESceneGraphLightType GetLightType() const override
	{
		return ESceneGraphLightType::Spot;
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

	UE_API double GetInnerConeAngleDegrees(Eaccessor);
	UE_API void SetInnerConeAngleDegrees(Eaccessor, double InInnerConeAngleDegrees);

	UE_API double GetOuterConeAngleDegrees(Eaccessor);
	UE_API void SetOuterConeAngleDegrees(Eaccessor, double InOuterConeAngleDegrees);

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
	UE_API void OnRep__InnerConeAngleDegrees();
	UE_API void OnRep__OuterConeAngleDegrees();

	/** Push property modifications to the presentation */
	void UpdateIntensity();
	void UpdateAttenuationRadius();
	void UpdateSourceRadius();
	void UpdateInnerConeAngleDegrees();
	void UpdateOuterConeAngleDegrees();
	void UpdateFalloff();

	verse::TPtr<double> _Intensity;
	verse::TPtr<TOptional<double>> _AttenuationRadius;
	verse::TPtr<double> _SourceRadius;
	verse::TPtr<double> _InnerConeAngleDegrees;
	verse::TPtr<double> _OuterConeAngleDegrees;

	/////////////////////////////////////////////////////////////////////////////////
	// FN1 Internal Extensions BEGIN

	TVal<bool> UseInverseSquaredFalloff;
	TVal<double> LightFalloffExponent;

	// FN1 Internal Extensions END
	/////////////////////////////////////////////////////////////////////////////////
};

}

#undef UE_API
