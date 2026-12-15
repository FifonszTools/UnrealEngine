// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

/*===================================================================================
	Scalability.h: Manager class for handling scalability settings
=====================================================================================*/

#pragma once

#include "CoreMinimal.h"

#define UE_API ENGINECORE_API

enum EShaderPlatform : uint16;

namespace Scalability
{ 
	enum class EQualityLevelBehavior
	{
		EAbsolute,
		ERelativeToMax,
	};

	inline const int32 DefaultQualityLevel = 3;

	/**
	 * Structure for holding the state of the engine scalability groups
	 * Actual engine state you can get though GetQualityLevels().
	**/
	struct FQualityLevels
	{
		float ResolutionQuality;
		int32 ViewDistanceQuality;
		int32 AntiAliasingQuality;
		int32 ShadowQuality;
		int32 GlobalIlluminationQuality;
		int32 ReflectionQuality;
		int32 PostProcessQuality;
		int32 TextureQuality;
		int32 EffectsQuality;
		int32 FoliageQuality;
		int32 ShadingQuality;
		int32 LandscapeQuality;

		float CPUBenchmarkResults;
		float GPUBenchmarkResults;
		TArray<float> CPUBenchmarkSteps;
		TArray<float> GPUBenchmarkSteps;

		// Allows us to avoid SetDefaults for static init variables, as SetDefaults is not defined to call during static int
		FQualityLevels(bool bSetDefaults = true)
			: CPUBenchmarkResults(-1.0f)
			, GPUBenchmarkResults(-1.0f)
		{
			if (bSetDefaults)
			{
				SetDefaults();
			}
		}
		
		bool operator==(const FQualityLevels& Other ) const
		{
			return ResolutionQuality == Other.ResolutionQuality &&
				ViewDistanceQuality == Other.ViewDistanceQuality &&
				AntiAliasingQuality == Other.AntiAliasingQuality &&
				ShadowQuality == Other.ShadowQuality &&
				GlobalIlluminationQuality == Other.GlobalIlluminationQuality &&
				ReflectionQuality == Other.ReflectionQuality &&
				PostProcessQuality == Other.PostProcessQuality &&
				TextureQuality == Other.TextureQuality &&
				EffectsQuality == Other.EffectsQuality &&
				FoliageQuality == Other.FoliageQuality &&
				ShadingQuality == Other.ShadingQuality &&
				LandscapeQuality == Other.LandscapeQuality;
		}

		bool operator!=(const FQualityLevels& Other ) const
		{
			return !(*this == Other);
		}

		/** used for DisplayInternals to quickly identify why a screenshot looks different */
		uint32 GetHash() const
		{
			return FCrc::TypeCrc32<float>(ResolutionQuality) ^
				FCrc::TypeCrc32<int32>(ViewDistanceQuality) ^
				FCrc::TypeCrc32<int32>(AntiAliasingQuality) ^
				FCrc::TypeCrc32<int32>(ShadowQuality) ^
				FCrc::TypeCrc32<int32>(GlobalIlluminationQuality) ^
				FCrc::TypeCrc32<int32>(ReflectionQuality) ^
				FCrc::TypeCrc32<int32>(PostProcessQuality) ^
				FCrc::TypeCrc32<int32>(TextureQuality) ^
				FCrc::TypeCrc32<int32>(EffectsQuality) ^
				FCrc::TypeCrc32<int32>(FoliageQuality) ^
				FCrc::TypeCrc32<int32>(ShadingQuality) ^
				FCrc::TypeCrc32<int32>(LandscapeQuality);
		}

		// Sets all other settings based on an overall value
		// @param Value 0:low, 1:medium, 2:high, 3:epic, 4:cinematic (gets clamped if needed)
		UE_API void SetFromSingleQualityLevel(int32 Value);

		// Sets all other settings based on an overall value, but relative to the maximum.
		// @param Value 0: maximum level, 1: maximumlevel -1, etc
		UE_API void SetFromSingleQualityLevelRelativeToMax(int32 Value);

		// Returns the overall value if all settings are set to the same thing
		// @param Value -1:custom, 0:low, 1:medium, 2:high, 3:epic, 4:cinematic
		UE_API int32 GetSingleQualityLevel() const;

		// Returns the minimum set quality level from all settings
		// @param Value -1:custom, 0:low, 1:medium, 2:high, 3:epic, 4:cinematic
		UE_API int32 GetMinQualityLevel() const;

		// Sets view distance quality
		// @param Value 0:low, 1:medium, 2:high, 3:epic, 4:cinematic (gets clamped if needed)
		UE_API void SetViewDistanceQuality(int32 Value);

		// Sets anti-aliasing quality
		// @param Value 0:low, 1:medium, 2:high, 3:epic, 4:cinematic (gets clamped if needed)
		UE_API void SetAntiAliasingQuality(int32 Value);

		// Sets shadow quality
		// @param Value 0:low, 1:medium, 2:high, 3:epic, 4:cinematic (gets clamped if needed)
		UE_API void SetShadowQuality(int32 Value);

		// Sets shadow quality
		// @param Value 0:low, 1:medium, 2:high, 3:epic, 4:cinematic (gets clamped if needed)
		UE_API void SetGlobalIlluminationQuality(int32 Value);

		// Sets shadow quality
		// @param Value 0:low, 1:medium, 2:high, 3:epic, 4:cinematic (gets clamped if needed)
		UE_API void SetReflectionQuality(int32 Value);

		// Sets the post-processing quality
		// @param Value 0:low, 1:medium, 2:high, 3:epic, 4:cinematic (gets clamped if needed)
		UE_API void SetPostProcessQuality(int32 Value);

		// Sets the texture quality
		// @param Value 0:low, 1:medium, 2:high, 3:epic, 4:cinematic (gets clamped if needed)
		UE_API void SetTextureQuality(int32 Value);

		// Sets the visual effects quality
		// @param Value 0:low, 1:medium, 2:high, 3:epic, 4:cinematic (gets clamped if needed)
		UE_API void SetEffectsQuality(int32 Value);

		// Sets the foliage quality
		// @param Value 0:low, 1:medium, 2:high, 3:epic, 4:cinematic (gets clamped if needed)
		UE_API void SetFoliageQuality(int32 Value);

		// Sets the shading quality
		// @param Value 0:low, 1:medium, 2:high, 3:epic, 4:cinematic (gets clamped if needed)
		UE_API void SetShadingQuality(int32 Value);

		// Sets the landscape quality
		// @param Value 0:low, 1:medium, 2:high, 3:epic, 4:cinematic (gets clamped if needed)
		UE_API void SetLandscapeQuality(int32 Value);

		UE_API void SetBenchmarkFallback();

		UE_API void SetDefaults();
	};

	DECLARE_MULTICAST_DELEGATE_OneParam(FOnScalabilitySettingsChanged, const Scalability::FQualityLevels&);
	UE_API extern FOnScalabilitySettingsChanged OnScalabilitySettingsChanged;

	/** Structure holding the details of a preset. */
	struct FResolutionPreset
	{
		FString Name;
		int32 Id = 0;
		float ResolutionQuality = 100.0f;
	};

	UE_API TArray<FResolutionPreset> GetResolutionPresets();

	/** This is the only suggested way to set the current state - don't set CVars directly **/
	UE_API void SetQualityLevels(const FQualityLevels& QualityLevels, bool bForce = false);

#if WITH_EDITOR
	UE_API void ApplyCachedQualityLevels();
	/** Gets the default quality level from the Device Profile or system defaults */
	UE_API FQualityLevels GetDefaultQualityLevels();
	/** Resets the Quality Levels to the Device Profile or system defaults */
	UE_API void ResetQualityLevelsToDefault();
#endif

	/** This is the only suggested way to get the current state - don't get CVars directly */
	UE_API FQualityLevels GetQualityLevels();

	/** Applies quality levels for temporary status which will NOT be saved to user settings e.g. mobile device low-power mode.
		Originally active settings are backed-up or restored on toggle. */
	UE_API void ToggleTemporaryQualityLevels(bool bEnable, const FQualityLevels& QualityLevelsOverride = FQualityLevels());

	/** Are active scalability settings a temporary override. */
	UE_API bool IsTemporaryQualityLevelActive();

	/** Gets the levels the active temporary override holds. Negative values mark groups left to the regular levels. Only meaningful while IsTemporaryQualityLevelActive(). */
	ENGINE_API FQualityLevels GetTemporaryQualityLevelsOverride();

	/** Gets the effects quality directly for the passed thread.
	*
	* @param bGameThread	If true, the game thread value for the CVar is returned, otherwise the render thread value is returned. Useful when accessing the CVar from a game task.
	*/
	UE_API int32 GetEffectsQualityDirect(bool bGameThread);

	/**  */
	UE_API void InitScalabilitySystem();

	/** @param IniName e.g. GEditorPerProjectIni or GGameUserSettingsIni */
	UE_API void LoadState(const FString& IniName);

	/**
	 * @param IniName e.g. GEditorPerProjectIni or GGameUserSettingsIni
	 * @param Section the section to load from
	 */
	UE_API void LoadState(const FString& IniName, const TCHAR* Section);
	
	/** @param IniName e.g. GEditorPerProjectIni or GGameUserSettingsIni */
	UE_API void SaveState(const FString& IniName);
	
	/** 
	 * @param IniName e.g. GEditorPerProjectIni or GGameUserSettingsIni 
	 * @param Section the section to save into
	 */
	UE_API void SaveState(const FString& IniName, const TCHAR* Section);

	/** Compute scalability quality levels from existing CPU and GPU perf indices **/
	UE_API FQualityLevels ComputeQualityLevelsFromPerfIndex(float CPUPerfIndex, float GPUPerfIndex);
	
	// BenchmarkQualityLevels runs the synthetic benchmark, so it is in EngineRuntime: EngineRuntimeScalability.h

	/** Process a console command line; "auto" is EngineRuntime's (UE::EngineRuntime::ProcessScalabilityCommand) **/
	UE_API void ProcessCommand(const TCHAR* Cmd, FOutputDevice& Ar);

	/** Logs every group's current quality level, then the benchmark values that are not negative **/
	UE_API void LogCurrentSettings(float CPUBenchmarkValue = -1.0f, float GPUBenchmarkValue = -1.0f);

	/** Returns the number of steps for each quality level */
	UE_API FQualityLevels GetQualityLevelCounts();

	/** Minimum single axis scale for render resolution */
	inline constexpr float MinResolutionScale = 0.0f;

	/** Maximum single axis scale for render resolution */
	inline constexpr float MaxResolutionScale = 100.0f;

	UE_DEPRECATED(5.3, "Uses FLegacyScreenPercentageDriver::GetCVarResolutionFraction() instead")
	UE_API float GetResolutionScreenPercentage();

	/** Returns a human readable name for a scalability quality level */
	UE_API FText GetScalabilityNameFromQualityLevel(int32 QualityLevel);

#if WITH_EDITOR
	/** Set an Editor preview scalability platform */
	UE_API void ChangeScalabilityPreviewPlatform(FName NewPlatformScalabilityName, const EShaderPlatform& ShaderPlatform);

	/**
	 * Set once the RHI is initialized (EngineRuntime does it): the shader platform the preview quality level caches are
	 * keyed by until a preview platform is set. Until then those caches are skipped.
	 */
	UE_API void SetDefaultShaderPlatform(EShaderPlatform ShaderPlatform);

	/** The shader platform the preview quality level caches are keyed by; SP_NumPlatforms while there is none */
	UE_API EShaderPlatform GetScalabilityShaderPlatform();

	/** Set by the editor: whether a preview platform is active */
	UE_API extern bool (*IsPreviewPlatformActive)();
#endif

	UE_API FText GetQualityLevelText(int32 Value, int32 NumLevels);

	UE_API FString GetScalabilitySectionString(const TCHAR* InGroupName, int32 InQualityLevel, int32 InNumLevels);
}

#undef UE_API
