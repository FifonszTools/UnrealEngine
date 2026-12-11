// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "UAFNativeMathLibrary.h"

#include "BindableValue/UAFNativeFunction.h"
#include "Math/UnrealMathUtility.h"

namespace UE::UAF::Private
{
	// The ids the library registered, so it unregisters exactly those.
	static TArray<FName> MathFunctionIds;

	using FNumbers = TNativeOverloadTypes<float, double, int32, int64>;
	using FReals = TNativeOverloadTypes<float, double>;
	using FVectors = TNativeOverloadTypes<FVector>;
	using FRotators = TNativeOverloadTypes<FRotator>;
	using FQuats = TNativeOverloadTypes<FQuat>;
	using FTransforms = TNativeOverloadTypes<FTransform>;

	// Registers functions in one category of the Native section, such as Math|Vector.
	struct FMathCategory
	{
		explicit FMathCategory(const TCHAR* InCategory)
		{
#if WITH_EDITOR
			Shared.Category = FText::FromString(FString(TEXT("Native|")) + InCategory);
#endif
		}

		template<typename... TTypes, typename TMakeFunction>
		void Add(TNativeOverloadTypes<TTypes...> InTypes, FName InGroup, TConstArrayView<FName> InInputNames,
			const TMakeFunction& InMakeFunction) const
		{
			MathFunctionIds.Append(RegisterOverloads(InTypes, InGroup, InInputNames, Shared, InMakeFunction));
		}

		FNativeFunction Shared;
	};

	static void RegisterBasic()
	{
		const FMathCategory Basic(TEXT("Math|Basic"));
		Basic.Add(FNumbers(), TEXT("Min"), { TEXT("A"), TEXT("B") }, []<typename T>() { return [](T A, T B) { return FMath::Min(A, B); }; });
		Basic.Add(FNumbers(), TEXT("Max"), { TEXT("A"), TEXT("B") }, []<typename T>() { return [](T A, T B) { return FMath::Max(A, B); }; });
		Basic.Add(FNumbers(), TEXT("Abs"), { TEXT("Value") }, []<typename T>() { return [](T Value) { return FMath::Abs(Value); }; });
		Basic.Add(FNumbers(), TEXT("Sign"), { TEXT("Value") }, []<typename T>() { return [](T Value) { return FMath::Sign(Value); }; });
		Basic.Add(FNumbers(), TEXT("Clamp"), { TEXT("Value"), TEXT("Min"), TEXT("Max") },
			[]<typename T>() { return [](T Value, T Min, T Max) { return FMath::Clamp(Value, Min, Max); }; });
		Basic.Add(FNumbers(), TEXT("Square"), { TEXT("Value") }, []<typename T>() { return [](T Value) { return FMath::Square(Value); }; });
		Basic.Add(FNumbers(), TEXT("Cube"), { TEXT("Value") }, []<typename T>() { return [](T Value) { return FMath::Cube(Value); }; });
		Basic.Add(FNumbers(), TEXT("Min3"), { TEXT("A"), TEXT("B"), TEXT("C") },
			[]<typename T>() { return [](T A, T B, T C) { return FMath::Min3(A, B, C); }; });
		Basic.Add(FNumbers(), TEXT("Max3"), { TEXT("A"), TEXT("B"), TEXT("C") },
			[]<typename T>() { return [](T A, T B, T C) { return FMath::Max3(A, B, C); }; });
		Basic.Add(FReals(), TEXT("Wrap"), { TEXT("Value"), TEXT("Min"), TEXT("Max") },
			[]<typename T>() { return [](T Value, T Min, T Max) { return FMath::Wrap(Value, Min, Max); }; });
		Basic.Add(FReals(), TEXT("GridSnap"), { TEXT("Value"), TEXT("Grid") },
			[]<typename T>() { return [](T Value, T Grid) { return FMath::GridSnap(Value, Grid); }; });
		Basic.Add(FReals(), TEXT("SafeDivide"), { TEXT("A"), TEXT("B") },
			[]<typename T>() { return [](T A, T B) { return B != T(0) ? A / B : T(0); }; });
	}

	static void RegisterCompare()
	{
		const FMathCategory Compare(TEXT("Math|Compare"));
		Compare.Add(FReals(), TEXT("IsNearlyEqual"), { TEXT("A"), TEXT("B"), TEXT("Tolerance") },
			[]<typename T>() { return [](T A, T B, T Tolerance) { return FMath::IsNearlyEqual(A, B, Tolerance); }; });
		Compare.Add(FReals(), TEXT("IsNearlyZero"), { TEXT("Value"), TEXT("Tolerance") },
			[]<typename T>() { return [](T Value, T Tolerance) { return FMath::IsNearlyZero(Value, Tolerance); }; });
		Compare.Add(FNumbers(), TEXT("IsWithin"), { TEXT("Value"), TEXT("Min"), TEXT("Max") },
			[]<typename T>() { return [](T Value, T Min, T Max) { return FMath::IsWithin(Value, Min, Max); }; });
		Compare.Add(FNumbers(), TEXT("IsWithinInclusive"), { TEXT("Value"), TEXT("Min"), TEXT("Max") },
			[]<typename T>() { return [](T Value, T Min, T Max) { return FMath::IsWithinInclusive(Value, Min, Max); }; });
	}

	static void RegisterInterpolation()
	{
		const FMathCategory Interpolation(TEXT("Math|Interpolation"));
		Interpolation.Add(FReals(), TEXT("Lerp"), { TEXT("A"), TEXT("B"), TEXT("Alpha") },
			[]<typename T>() { return [](T A, T B, T Alpha) { return FMath::Lerp(A, B, Alpha); }; });
		Interpolation.Add(FVectors(), TEXT("Lerp"), { TEXT("A"), TEXT("B"), TEXT("Alpha") },
			[]<typename T>() { return [](const FVector& A, const FVector& B, double Alpha) { return FMath::Lerp(A, B, Alpha); }; });
		Interpolation.Add(FReals(), TEXT("LerpStable"), { TEXT("A"), TEXT("B"), TEXT("Alpha") },
			[]<typename T>() { return [](T A, T B, T Alpha) { return FMath::LerpStable(A, B, Alpha); }; });
		Interpolation.Add(FReals(), TEXT("BiLerp"), { TEXT("P00"), TEXT("P10"), TEXT("P01"), TEXT("P11"), TEXT("FracX"), TEXT("FracY") },
			[]<typename T>()
		{
			return [](T P00, T P10, T P01, T P11, T FracX, T FracY) { return FMath::BiLerp(P00, P10, P01, P11, FracX, FracY); };
		});
		Interpolation.Add(FReals(), TEXT("CubicInterp"), { TEXT("P0"), TEXT("T0"), TEXT("P1"), TEXT("T1"), TEXT("Alpha") },
			[]<typename T>() { return [](T P0, T T0, T P1, T T1, T Alpha) { return FMath::CubicInterp(P0, T0, P1, T1, Alpha); }; });
		Interpolation.Add(FVectors(), TEXT("CubicInterp"), { TEXT("P0"), TEXT("T0"), TEXT("P1"), TEXT("T1"), TEXT("Alpha") }, []<typename T>()
		{
			return [](const FVector& P0, const FVector& T0, const FVector& P1, const FVector& T1, double Alpha)
			{
				return FMath::CubicInterp(P0, T0, P1, T1, Alpha);
			};
		});
	}

	static void RegisterRemap()
	{
		const FMathCategory Remap(TEXT("Math|Remap"));
		Remap.Add(FReals(), TEXT("GetRangePct"), { TEXT("Min"), TEXT("Max"), TEXT("Value") },
			[]<typename T>() { return [](T Min, T Max, T Value) { return FMath::GetRangePct(Min, Max, Value); }; });
		Remap.Add(FReals(), TEXT("MapRangeClamped"), { TEXT("Value"), TEXT("InRangeA"), TEXT("InRangeB"), TEXT("OutRangeA"), TEXT("OutRangeB") },
			[]<typename T>()
		{
			return [](T Value, T InRangeA, T InRangeB, T OutRangeA, T OutRangeB)
			{
				const UE::Math::TVector2<T> InRange(InRangeA, InRangeB);
				return FMath::GetMappedRangeValueClamped(InRange, UE::Math::TVector2<T>(OutRangeA, OutRangeB), Value);
			};
		});
		Remap.Add(FReals(), TEXT("MapRangeUnclamped"), { TEXT("Value"), TEXT("InRangeA"), TEXT("InRangeB"), TEXT("OutRangeA"), TEXT("OutRangeB") },
			[]<typename T>()
		{
			return [](T Value, T InRangeA, T InRangeB, T OutRangeA, T OutRangeB)
			{
				const UE::Math::TVector2<T> InRange(InRangeA, InRangeB);
				return FMath::GetMappedRangeValueUnclamped(InRange, UE::Math::TVector2<T>(OutRangeA, OutRangeB), Value);
			};
		});
		Remap.Add(FReals(), TEXT("NormalizeToRange"), { TEXT("Value"), TEXT("RangeMin"), TEXT("RangeMax") }, []<typename T>()
		{
			return [](T Value, T RangeMin, T RangeMax) { return RangeMax != RangeMin ? (Value - RangeMin) / (RangeMax - RangeMin) : T(0); };
		});
	}

	static void RegisterEasing()
	{
		const FMathCategory Easing(TEXT("Math|Easing"));
		Easing.Add(FReals(), TEXT("SmoothStep"), { TEXT("A"), TEXT("B"), TEXT("X") },
			[]<typename T>() { return [](T A, T B, T X) { return FMath::SmoothStep(A, B, X); }; });
		Easing.Add(FReals(), TEXT("EaseIn"), { TEXT("A"), TEXT("B"), TEXT("Alpha"), TEXT("Exponent") },
			[]<typename T>() { return [](T A, T B, T Alpha, T Exponent) { return FMath::InterpEaseIn(A, B, Alpha, Exponent); }; });
		Easing.Add(FReals(), TEXT("EaseOut"), { TEXT("A"), TEXT("B"), TEXT("Alpha"), TEXT("Exponent") },
			[]<typename T>() { return [](T A, T B, T Alpha, T Exponent) { return FMath::InterpEaseOut(A, B, Alpha, Exponent); }; });
		Easing.Add(FReals(), TEXT("EaseInOut"), { TEXT("A"), TEXT("B"), TEXT("Alpha"), TEXT("Exponent") },
			[]<typename T>() { return [](T A, T B, T Alpha, T Exponent) { return FMath::InterpEaseInOut(A, B, Alpha, Exponent); }; });
		Easing.Add(FReals(), TEXT("Step"), { TEXT("A"), TEXT("B"), TEXT("Alpha"), TEXT("Steps") },
			[]<typename T>() { return [](T A, T B, T Alpha, int32 Steps) { return FMath::InterpStep(A, B, Alpha, Steps); }; });
		Easing.Add(FReals(), TEXT("SinIn"), { TEXT("A"), TEXT("B"), TEXT("Alpha") },
			[]<typename T>() { return [](T A, T B, T Alpha) { return FMath::InterpSinIn(A, B, Alpha); }; });
		Easing.Add(FReals(), TEXT("SinOut"), { TEXT("A"), TEXT("B"), TEXT("Alpha") },
			[]<typename T>() { return [](T A, T B, T Alpha) { return FMath::InterpSinOut(A, B, Alpha); }; });
		Easing.Add(FReals(), TEXT("SinInOut"), { TEXT("A"), TEXT("B"), TEXT("Alpha") },
			[]<typename T>() { return [](T A, T B, T Alpha) { return FMath::InterpSinInOut(A, B, Alpha); }; });
		Easing.Add(FReals(), TEXT("ExpoIn"), { TEXT("A"), TEXT("B"), TEXT("Alpha") },
			[]<typename T>() { return [](T A, T B, T Alpha) { return FMath::InterpExpoIn(A, B, Alpha); }; });
		Easing.Add(FReals(), TEXT("ExpoOut"), { TEXT("A"), TEXT("B"), TEXT("Alpha") },
			[]<typename T>() { return [](T A, T B, T Alpha) { return FMath::InterpExpoOut(A, B, Alpha); }; });
		Easing.Add(FReals(), TEXT("ExpoInOut"), { TEXT("A"), TEXT("B"), TEXT("Alpha") },
			[]<typename T>() { return [](T A, T B, T Alpha) { return FMath::InterpExpoInOut(A, B, Alpha); }; });
		Easing.Add(FReals(), TEXT("CircularIn"), { TEXT("A"), TEXT("B"), TEXT("Alpha") },
			[]<typename T>() { return [](T A, T B, T Alpha) { return FMath::InterpCircularIn(A, B, Alpha); }; });
		Easing.Add(FReals(), TEXT("CircularOut"), { TEXT("A"), TEXT("B"), TEXT("Alpha") },
			[]<typename T>() { return [](T A, T B, T Alpha) { return FMath::InterpCircularOut(A, B, Alpha); }; });
		Easing.Add(FReals(), TEXT("CircularInOut"), { TEXT("A"), TEXT("B"), TEXT("Alpha") },
			[]<typename T>() { return [](T A, T B, T Alpha) { return FMath::InterpCircularInOut(A, B, Alpha); }; });
	}

	static void RegisterTrig()
	{
		const FMathCategory Trig(TEXT("Math|Trig"));
		Trig.Add(FReals(), TEXT("Sin"), { TEXT("Value") }, []<typename T>() { return [](T Value) { return FMath::Sin(Value); }; });
		Trig.Add(FReals(), TEXT("Cos"), { TEXT("Value") }, []<typename T>() { return [](T Value) { return FMath::Cos(Value); }; });
		Trig.Add(FReals(), TEXT("Tan"), { TEXT("Value") }, []<typename T>() { return [](T Value) { return FMath::Tan(Value); }; });
		Trig.Add(FReals(), TEXT("Asin"), { TEXT("Value") }, []<typename T>() { return [](T Value) { return FMath::Asin(Value); }; });
		Trig.Add(FReals(), TEXT("Acos"), { TEXT("Value") }, []<typename T>() { return [](T Value) { return FMath::Acos(Value); }; });
		Trig.Add(FReals(), TEXT("Atan"), { TEXT("Value") }, []<typename T>() { return [](T Value) { return FMath::Atan(Value); }; });
		Trig.Add(FReals(), TEXT("Atan2"), { TEXT("Y"), TEXT("X") }, []<typename T>() { return [](T Y, T X) { return FMath::Atan2(Y, X); }; });
		Trig.Add(FReals(), TEXT("Sqrt"), { TEXT("Value") }, []<typename T>() { return [](T Value) { return FMath::Sqrt(Value); }; });
		Trig.Add(FReals(), TEXT("InvSqrt"), { TEXT("Value") }, []<typename T>() { return [](T Value) { return FMath::InvSqrt(Value); }; });
		Trig.Add(FReals(), TEXT("Pow"), { TEXT("Base"), TEXT("Exponent") },
			[]<typename T>() { return [](T Base, T Exponent) { return FMath::Pow(Base, Exponent); }; });
		Trig.Add(FReals(), TEXT("Exp"), { TEXT("Value") }, []<typename T>() { return [](T Value) { return FMath::Exp(Value); }; });
		Trig.Add(FReals(), TEXT("Exp2"), { TEXT("Value") }, []<typename T>() { return [](T Value) { return FMath::Exp2(Value); }; });
		Trig.Add(FReals(), TEXT("Loge"), { TEXT("Value") }, []<typename T>() { return [](T Value) { return FMath::Loge(Value); }; });
		Trig.Add(FReals(), TEXT("Log2"), { TEXT("Value") }, []<typename T>() { return [](T Value) { return FMath::Log2(Value); }; });
		Trig.Add(FReals(), TEXT("Fmod"), { TEXT("A"), TEXT("B") },
			[]<typename T>() { return [](T A, T B) { return B != T(0) ? FMath::Fmod(A, B) : T(0); }; });
		Trig.Add(FReals(), TEXT("Frac"), { TEXT("Value") }, []<typename T>() { return [](T Value) { return FMath::Frac(Value); }; });
	}

	static void RegisterRounding()
	{
		const FMathCategory Rounding(TEXT("Math|Rounding"));
		Rounding.Add(FReals(), TEXT("Floor"), { TEXT("Value") }, []<typename T>() { return [](T Value) { return FMath::FloorToFloat(Value); }; });
		Rounding.Add(FReals(), TEXT("Ceil"), { TEXT("Value") }, []<typename T>() { return [](T Value) { return FMath::CeilToFloat(Value); }; });
		Rounding.Add(FReals(), TEXT("Round"), { TEXT("Value") }, []<typename T>() { return [](T Value) { return FMath::RoundToFloat(Value); }; });
		Rounding.Add(FReals(), TEXT("Trunc"), { TEXT("Value") }, []<typename T>() { return [](T Value) { return FMath::TruncToFloat(Value); }; });
		Rounding.Add(FReals(), TEXT("FloorToInt"), { TEXT("Value") }, []<typename T>() { return [](T Value) { return FMath::FloorToInt(Value); }; });
		Rounding.Add(FReals(), TEXT("CeilToInt"), { TEXT("Value") }, []<typename T>() { return [](T Value) { return FMath::CeilToInt(Value); }; });
		Rounding.Add(FReals(), TEXT("RoundToInt"), { TEXT("Value") }, []<typename T>() { return [](T Value) { return FMath::RoundToInt(Value); }; });
		Rounding.Add(FReals(), TEXT("TruncToInt"), { TEXT("Value") }, []<typename T>() { return [](T Value) { return FMath::TruncToInt(Value); }; });
		Rounding.Add(FReals(), TEXT("RoundHalfFromZero"), { TEXT("Value") },
			[]<typename T>() { return [](T Value) { return FMath::RoundHalfFromZero(Value); }; });
	}

	static void RegisterAngle()
	{
		const FMathCategory Angle(TEXT("Math|Angle"));
		// FMath unwinds in a loop, which a huge angle takes long over, so these wrap once, as FRotator::NormalizeAxis does.
		Angle.Add(FReals(), TEXT("UnwindDegrees"), { TEXT("Angle") }, []<typename T>()
		{
			return [](T Angle) { return FMath::IsFinite(Angle) ? UE::Math::TRotator<T>::NormalizeAxis(Angle) : Angle; };
		});
		Angle.Add(FReals(), TEXT("UnwindRadians"), { TEXT("Angle") }, []<typename T>()
		{
			return [](T Angle)
			{
				if (!FMath::IsFinite(Angle))
				{
					return Angle;
				}
				T Wrapped = FMath::Fmod(Angle, T(UE_DOUBLE_TWO_PI));
				Wrapped += Wrapped < T(0) ? T(UE_DOUBLE_TWO_PI) : T(0);
				return Wrapped > T(UE_DOUBLE_PI) ? Wrapped - T(UE_DOUBLE_TWO_PI) : Wrapped;
			};
		});
		Angle.Add(FReals(), TEXT("FindDeltaAngleDegrees"), { TEXT("A"), TEXT("B") },
			[]<typename T>() { return [](T A, T B) { return FMath::FindDeltaAngleDegrees(A, B); }; });
		Angle.Add(FReals(), TEXT("FindDeltaAngleRadians"), { TEXT("A"), TEXT("B") },
			[]<typename T>() { return [](T A, T B) { return FMath::FindDeltaAngleRadians(A, B); }; });
		Angle.Add(FReals(), TEXT("ClampAngle"), { TEXT("Angle"), TEXT("Min"), TEXT("Max") },
			[]<typename T>() { return [](T Angle, T Min, T Max) { return FMath::ClampAngle(Angle, Min, Max); }; });
		Angle.Add(FReals(), TEXT("DegToRad"), { TEXT("Degrees") },
			[]<typename T>() { return [](T Degrees) { return FMath::DegreesToRadians(Degrees); }; });
		Angle.Add(FReals(), TEXT("RadToDeg"), { TEXT("Radians") },
			[]<typename T>() { return [](T Radians) { return FMath::RadiansToDegrees(Radians); }; });
		Angle.Add(FReals(), TEXT("NormalizeAxis"), { TEXT("Angle") },
			[]<typename T>() { return [](T Angle) { return UE::Math::TRotator<T>::NormalizeAxis(Angle); }; });
		Angle.Add(FReals(), TEXT("ClampAxis"), { TEXT("Angle") },
			[]<typename T>() { return [](T Angle) { return UE::Math::TRotator<T>::ClampAxis(Angle); }; });
	}

	static void RegisterVector()
	{
		const FMathCategory Vector(TEXT("Math|Vector"));
		Vector.Add(FVectors(), TEXT("Dot"), { TEXT("A"), TEXT("B") },
			[]<typename T>() { return [](const FVector& A, const FVector& B) { return FVector::DotProduct(A, B); }; });
		Vector.Add(FVectors(), TEXT("Cross"), { TEXT("A"), TEXT("B") },
			[]<typename T>() { return [](const FVector& A, const FVector& B) { return FVector::CrossProduct(A, B); }; });
		Vector.Add(FVectors(), TEXT("Dist"), { TEXT("A"), TEXT("B") },
			[]<typename T>() { return [](const FVector& A, const FVector& B) { return FVector::Dist(A, B); }; });
		Vector.Add(FVectors(), TEXT("DistSquared"), { TEXT("A"), TEXT("B") },
			[]<typename T>() { return [](const FVector& A, const FVector& B) { return FVector::DistSquared(A, B); }; });
		Vector.Add(FVectors(), TEXT("Dist2D"), { TEXT("A"), TEXT("B") },
			[]<typename T>() { return [](const FVector& A, const FVector& B) { return FVector::Dist2D(A, B); }; });
		Vector.Add(FVectors(), TEXT("Size"), { TEXT("Vector") }, []<typename T>() { return [](const FVector& Vector) { return Vector.Size(); }; });
		Vector.Add(FVectors(), TEXT("SizeSquared"), { TEXT("Vector") },
			[]<typename T>() { return [](const FVector& Vector) { return Vector.SizeSquared(); }; });
		Vector.Add(FVectors(), TEXT("GetSafeNormal"), { TEXT("Vector") },
			[]<typename T>() { return [](const FVector& Vector) { return Vector.GetSafeNormal(); }; });
		Vector.Add(FVectors(), TEXT("ClampedToSize"), { TEXT("Vector"), TEXT("Min"), TEXT("Max") },
			[]<typename T>() { return [](const FVector& Vector, double Min, double Max) { return Vector.GetClampedToSize(Min, Max); }; });
		Vector.Add(FVectors(), TEXT("ProjectOnTo"), { TEXT("Vector"), TEXT("Target") }, []<typename T>()
		{
			// A target too short to give a direction projects onto nothing, as Kismet's ProjectVectorOnToVector does.
			return [](const FVector& Vector, const FVector& Target)
			{
				return Target.SizeSquared() > UE_SMALL_NUMBER ? Vector.ProjectOnTo(Target) : FVector::ZeroVector;
			};
		});
		Vector.Add(FVectors(), TEXT("VectorPlaneProject"), { TEXT("Vector"), TEXT("PlaneNormal") }, []<typename T>()
		{
			return [](const FVector& Vector, const FVector& PlaneNormal) { return FVector::VectorPlaneProject(Vector, PlaneNormal); };
		});
		Vector.Add(FVectors(), TEXT("PointPlaneProject"), { TEXT("Point"), TEXT("PlaneBase"), TEXT("PlaneNormal") }, []<typename T>()
		{
			return [](const FVector& Point, const FVector& PlaneBase, const FVector& PlaneNormal)
			{
				return FVector::PointPlaneProject(Point, PlaneBase, PlaneNormal);
			};
		});
		Vector.Add(FVectors(), TEXT("ClosestPointOnSegment"), { TEXT("Point"), TEXT("Start"), TEXT("End") }, []<typename T>()
		{
			return [](const FVector& Point, const FVector& Start, const FVector& End) { return FMath::ClosestPointOnSegment(Point, Start, End); };
		});
		Vector.Add(FVectors(), TEXT("Reflect"), { TEXT("Vector"), TEXT("Normal") },
			[]<typename T>() { return [](const FVector& Vector, const FVector& Normal) { return Vector.MirrorByVector(Normal); }; });
		Vector.Add(FVectors(), TEXT("RotateAngleAxis"), { TEXT("Vector"), TEXT("AngleDegrees"), TEXT("Axis") }, []<typename T>()
		{
			// RotateAngleAxis expects a unit axis, so the axis is normalized first, as Kismet does.
			return [](const FVector& Vector, double AngleDegrees, const FVector& Axis)
			{
				return Vector.RotateAngleAxis(AngleDegrees, Axis.GetSafeNormal());
			};
		});
		Vector.Add(FVectors(), TEXT("ComponentMin"), { TEXT("A"), TEXT("B") },
			[]<typename T>() { return [](const FVector& A, const FVector& B) { return A.ComponentMin(B); }; });
		Vector.Add(FVectors(), TEXT("ComponentMax"), { TEXT("A"), TEXT("B") },
			[]<typename T>() { return [](const FVector& A, const FVector& B) { return A.ComponentMax(B); }; });
		Vector.Add(FVectors(), TEXT("HeadingAngle"), { TEXT("Vector") },
			[]<typename T>() { return [](const FVector& Vector) { return Vector.HeadingAngle(); }; });
	}

	static void RegisterRotator()
	{
		const FMathCategory Rotator(TEXT("Math|Rotator"));
		Rotator.Add(FRotators(), TEXT("ToQuat"), { TEXT("Rotator") },
			[]<typename T>() { return [](const FRotator& Rotator) { return Rotator.Quaternion(); }; });
		Rotator.Add(FRotators(), TEXT("Euler"), { TEXT("Rotator") },
			[]<typename T>() { return [](const FRotator& Rotator) { return Rotator.Euler(); }; });
		Rotator.Add(FRotators(), TEXT("MakeFromEuler"), { TEXT("Euler") },
			[]<typename T>() { return [](const FVector& Euler) { return FRotator::MakeFromEuler(Euler); }; });
		Rotator.Add(FRotators(), TEXT("RotateVector"), { TEXT("Rotator"), TEXT("Vector") },
			[]<typename T>() { return [](const FRotator& Rotator, const FVector& Vector) { return Rotator.RotateVector(Vector); }; });
		Rotator.Add(FRotators(), TEXT("UnrotateVector"), { TEXT("Rotator"), TEXT("Vector") },
			[]<typename T>() { return [](const FRotator& Rotator, const FVector& Vector) { return Rotator.UnrotateVector(Vector); }; });
		Rotator.Add(FRotators(), TEXT("Inverse"), { TEXT("Rotator") },
			[]<typename T>() { return [](const FRotator& Rotator) { return Rotator.GetInverse(); }; });
		Rotator.Add(FRotators(), TEXT("Normalized"), { TEXT("Rotator") },
			[]<typename T>() { return [](const FRotator& Rotator) { return Rotator.GetNormalized(); }; });
		Rotator.Add(FRotators(), TEXT("Equals"), { TEXT("A"), TEXT("B"), TEXT("Tolerance") },
			[]<typename T>() { return [](const FRotator& A, const FRotator& B, double Tolerance) { return A.Equals(B, Tolerance); }; });
	}

	// The swing and twist of InQuat about InTwistAxis, as FQuat::ToSwingTwist gives them.
	static TPair<FQuat, FQuat> GetSwingTwist(const FQuat& InQuat, const FVector& InTwistAxis)
	{
		TPair<FQuat, FQuat> SwingTwist;
		InQuat.ToSwingTwist(InTwistAxis, SwingTwist.Key, SwingTwist.Value);
		return SwingTwist;
	}

	static void RegisterQuat()
	{
		const FMathCategory Quat(TEXT("Math|Quat"));
		Quat.Add(FQuats(), TEXT("Slerp"), { TEXT("A"), TEXT("B"), TEXT("Alpha") },
			[]<typename T>() { return [](const FQuat& A, const FQuat& B, double Alpha) { return FQuat::Slerp(A, B, Alpha); }; });
		Quat.Add(FQuats(), TEXT("FastLerp"), { TEXT("A"), TEXT("B"), TEXT("Alpha") },
			[]<typename T>() { return [](const FQuat& A, const FQuat& B, double Alpha) { return FQuat::FastLerp(A, B, Alpha); }; });
		Quat.Add(FQuats(), TEXT("Squad"), { TEXT("Quat1"), TEXT("Tangent1"), TEXT("Quat2"), TEXT("Tangent2"), TEXT("Alpha") }, []<typename T>()
		{
			return [](const FQuat& Quat1, const FQuat& Tangent1, const FQuat& Quat2, const FQuat& Tangent2, double Alpha)
			{
				return FQuat::Squad(Quat1, Tangent1, Quat2, Tangent2, Alpha);
			};
		});
		Quat.Add(FQuats(), TEXT("FindBetweenNormals"), { TEXT("A"), TEXT("B") },
			[]<typename T>() { return [](const FVector& A, const FVector& B) { return FQuat::FindBetweenNormals(A, B); }; });
		Quat.Add(FQuats(), TEXT("FindBetweenVectors"), { TEXT("A"), TEXT("B") },
			[]<typename T>() { return [](const FVector& A, const FVector& B) { return FQuat::FindBetweenVectors(A, B); }; });
		Quat.Add(FQuats(), TEXT("Inverse"), { TEXT("Quat") }, []<typename T>() { return [](const FQuat& Quat) { return Quat.Inverse(); }; });
		Quat.Add(FQuats(), TEXT("Normalized"), { TEXT("Quat") }, []<typename T>() { return [](const FQuat& Quat) { return Quat.GetNormalized(); }; });
		Quat.Add(FQuats(), TEXT("AngularDistance"), { TEXT("A"), TEXT("B") },
			[]<typename T>() { return [](const FQuat& A, const FQuat& B) { return A.AngularDistance(B); }; });
		Quat.Add(FQuats(), TEXT("GetTwistAngle"), { TEXT("Quat"), TEXT("TwistAxis") },
			[]<typename T>() { return [](const FQuat& Quat, const FVector& TwistAxis) { return Quat.GetTwistAngle(TwistAxis); }; });
		Quat.Add(FQuats(), TEXT("GetSwing"), { TEXT("Quat"), TEXT("TwistAxis") },
			[]<typename T>() { return [](const FQuat& Quat, const FVector& TwistAxis) { return GetSwingTwist(Quat, TwistAxis).Key; }; });
		Quat.Add(FQuats(), TEXT("GetTwist"), { TEXT("Quat"), TEXT("TwistAxis") },
			[]<typename T>() { return [](const FQuat& Quat, const FVector& TwistAxis) { return GetSwingTwist(Quat, TwistAxis).Value; }; });
		Quat.Add(FQuats(), TEXT("AxisX"), { TEXT("Quat") }, []<typename T>() { return [](const FQuat& Quat) { return Quat.GetAxisX(); }; });
		Quat.Add(FQuats(), TEXT("AxisY"), { TEXT("Quat") }, []<typename T>() { return [](const FQuat& Quat) { return Quat.GetAxisY(); }; });
		Quat.Add(FQuats(), TEXT("AxisZ"), { TEXT("Quat") }, []<typename T>() { return [](const FQuat& Quat) { return Quat.GetAxisZ(); }; });
		Quat.Add(FQuats(), TEXT("ToRotationVector"), { TEXT("Quat") },
			[]<typename T>() { return [](const FQuat& Quat) { return Quat.ToRotationVector(); }; });
		Quat.Add(FQuats(), TEXT("MakeFromRotationVector"), { TEXT("RotationVector") },
			[]<typename T>() { return [](const FVector& RotationVector) { return FQuat::MakeFromRotationVector(RotationVector); }; });
	}

	static void RegisterTransform()
	{
		const FMathCategory Transform(TEXT("Math|Transform"));
		Transform.Add(FTransforms(), TEXT("TransformPosition"), { TEXT("Transform"), TEXT("Position") },
			[]<typename T>() { return [](const FTransform& Transform, const FVector& Position) { return Transform.TransformPosition(Position); }; });
		Transform.Add(FTransforms(), TEXT("TransformVector"), { TEXT("Transform"), TEXT("Vector") },
			[]<typename T>() { return [](const FTransform& Transform, const FVector& Vector) { return Transform.TransformVector(Vector); }; });
		Transform.Add(FTransforms(), TEXT("InverseTransformPosition"), { TEXT("Transform"), TEXT("Position") }, []<typename T>()
		{
			return [](const FTransform& Transform, const FVector& Position) { return Transform.InverseTransformPosition(Position); };
		});
		Transform.Add(FTransforms(), TEXT("InverseTransformVector"), { TEXT("Transform"), TEXT("Vector") },
			[]<typename T>() { return [](const FTransform& Transform, const FVector& Vector) { return Transform.InverseTransformVector(Vector); }; });
		Transform.Add(FTransforms(), TEXT("Inverse"), { TEXT("Transform") },
			[]<typename T>() { return [](const FTransform& Transform) { return Transform.Inverse(); }; });
		Transform.Add(FTransforms(), TEXT("Relative"), { TEXT("Transform"), TEXT("Other") },
			[]<typename T>() { return [](const FTransform& Transform, const FTransform& Other) { return Transform.GetRelativeTransform(Other); }; });
		Transform.Add(FTransforms(), TEXT("Multiply"), { TEXT("A"), TEXT("B") },
			[]<typename T>() { return [](const FTransform& A, const FTransform& B) { return A * B; }; });
		Transform.Add(FTransforms(), TEXT("Blend"), { TEXT("A"), TEXT("B"), TEXT("Alpha") }, []<typename T>()
		{
			return [](const FTransform& A, const FTransform& B, float Alpha)
			{
				FTransform Blended;
				Blended.Blend(A, B, Alpha);
				return Blended;
			};
		});
	}

	static void RegisterNoise()
	{
		const FMathCategory Noise(TEXT("Math|Noise"));
		Noise.Add(TNativeOverloadTypes<float>(), TEXT("Perlin1D"), { TEXT("Value") },
			[]<typename T>() { return [](float Value) { return FMath::PerlinNoise1D(Value); }; });
		Noise.Add(TNativeOverloadTypes<FVector2D>(), TEXT("Perlin2D"), { TEXT("Location") },
			[]<typename T>() { return [](const FVector2D& Location) { return FMath::PerlinNoise2D(Location); }; });
		Noise.Add(FVectors(), TEXT("Perlin3D"), { TEXT("Location") },
			[]<typename T>() { return [](const FVector& Location) { return FMath::PerlinNoise3D(Location); }; });
	}

	void RegisterNativeMathLibrary()
	{
		RegisterBasic();
		RegisterCompare();
		RegisterInterpolation();
		RegisterRemap();
		RegisterEasing();
		RegisterTrig();
		RegisterRounding();
		RegisterAngle();
		RegisterVector();
		RegisterRotator();
		RegisterQuat();
		RegisterTransform();
		RegisterNoise();
	}

	void UnregisterNativeMathLibrary()
	{
		for (const FName Id : MathFunctionIds)
		{
			FNativeFunctionRegistry::Unregister(Id);
		}
		MathFunctionIds.Reset();
	}
}
