// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "PredictsTransformProbe.h"

#include "Bounded.h"
#include "Cadence/CadenceSubsystem.h"
#include "Engine/World.h"
#include "Entity.h"
#include "Math/UnrealMathUtility.h"
#include "MeshEntityComponent.h"
#include "TransformEntityComponent.h"
#include "WorldTickDriver.h"

#include "Tests.predicts_transform_probe.gen.ipp"

namespace UE::CadenceSceneGraphTests::Private
{
	const TCHAR* TargetName(EPredictedTransformTarget Target)
	{
		switch (Target)
		{
		case EPredictedTransformTarget::Read: return TEXT("Read");
		case EPredictedTransformTarget::Write: return TEXT("Write");
		case EPredictedTransformTarget::UnreplicatedWrite: return TEXT("UnreplicatedWrite");
		case EPredictedTransformTarget::DescendantRead: return TEXT("DescendantRead");
		case EPredictedTransformTarget::LateRead: return TEXT("LateRead");
		case EPredictedTransformTarget::OriginRead: return TEXT("OriginRead");
		case EPredictedTransformTarget::OneShotWrite: return TEXT("OneShotWrite");
		case EPredictedTransformTarget::NoTransformWrite: return TEXT("NoTransformWrite");
		case EPredictedTransformTarget::NativeWrite: return TEXT("NativeWrite");
		case EPredictedTransformTarget::OriginWrite: return TEXT("OriginWrite");
		case EPredictedTransformTarget::OriginNativeRead: return TEXT("OriginNativeRead");
		case EPredictedTransformTarget::ScaleWrite: return TEXT("ScaleWrite");
		case EPredictedTransformTarget::Collect: return TEXT("Collect");
		case EPredictedTransformTarget::SoundPlay: return TEXT("SoundPlay");
		case EPredictedTransformTarget::BoundsQuery: return TEXT("BoundsQuery");
		default: return TEXT("SelfWrite");
		}
	}
}

namespace verse
{

int32 predicts_transform_probe::CountAccesses(EPredictedTransformTarget Target, bool bResimulating) const
{
	int32 Total = 0;
	for (const FPredictedTransformAccess& Access : Accesses)
	{
		if (Access.Target == Target && Access.bResimulating == bResimulating)
		{
			++Total;
		}
	}
	return Total;
}

FString predicts_transform_probe::Dump(int32 LastAccesses) const
{
	FString Out;
	const int32 First = FMath::Max(0, Accesses.Num() - LastAccesses);
	if (First > 0)
	{
		Out += FString::Printf(TEXT("... %d earlier\n"), First);
	}
	for (int32 Index = First; Index < Accesses.Num(); ++Index)
	{
		const FPredictedTransformAccess& Access = Accesses[Index];
		Out += FString::Printf(TEXT("%llu %s %s %.4f dt=%.4f\n"), (unsigned long long)Access.Frame,
			UE::CadenceSceneGraphTests::Private::TargetName(Access.Target),
			Access.bResimulating ? TEXT("resim") : TEXT("forward"), Access.X, Access.DeltaTime);
	}
	return Out;
}

entity* predicts_transform_probe::FindChildAtY(const entity* Parent, double Y)
{
	if (Parent == nullptr)
	{
		return nullptr;
	}
	for (TNonNullPtr<entity> Child : Parent->GetEntities())
	{
		// The direct read: finding a target must not heal or signal anything the specs observe.
		const transform_component* Transform = Child->GetComponentByType<transform_component>();
		if (Transform != nullptr && FMath::IsNearlyEqual(Transform->GetLocalFTransformDirect().GetLocation().Y, Y))
		{
			return Child.Get();
		}
	}
	return nullptr;
}

TOptional<TNonNullPtr<entity>> predicts_transform_probe::AsTarget(entity* Entity)
{
	return Entity != nullptr ? TOptional<TNonNullPtr<entity>>(TNonNullPtr<entity>(Entity)) : TOptional<TNonNullPtr<entity>>();
}

TOptional<TNonNullPtr<entity>> predicts_transform_probe::ReadTarget()
{
	return AsTarget(FindChildAtY(GetEntity(), UE::CadenceSceneGraphTests::PredictedTransformTargets::ReadY));
}

TOptional<TNonNullPtr<entity>> predicts_transform_probe::WriteTarget()
{
	return AsTarget(FindChildAtY(GetEntity(), UE::CadenceSceneGraphTests::PredictedTransformTargets::WriteY));
}

TOptional<TNonNullPtr<entity>> predicts_transform_probe::UnreplicatedWriteTarget()
{
	return AsTarget(FindChildAtY(GetEntity(), UE::CadenceSceneGraphTests::PredictedTransformTargets::UnreplicatedWriteY));
}

TOptional<TNonNullPtr<entity>> predicts_transform_probe::DescendantReadTarget()
{
	const entity* Parent = FindChildAtY(GetEntity(), UE::CadenceSceneGraphTests::PredictedTransformTargets::DescendantParentY);
	const TArray<TNonNullPtr<entity>> Children = Parent != nullptr ? Parent->GetEntities() : TArray<TNonNullPtr<entity>>();
	return AsTarget(Children.IsEmpty() ? nullptr : Children[0].Get());
}

TOptional<TNonNullPtr<entity>> predicts_transform_probe::LateReadTarget()
{
	uint64 Frame = 0;
	bool bResimulating = false;
	FrameAndResimulating(Frame, bResimulating);
	const bool bExposed = bResimulating ? bLateReadTargetInResims : bLateReadTargetInForwardRuns;
	return bExposed ? AsTarget(FindChildAtY(GetEntity(), UE::CadenceSceneGraphTests::PredictedTransformTargets::LateReadY)) : TOptional<TNonNullPtr<entity>>();
}

TOptional<TNonNullPtr<entity>> predicts_transform_probe::OriginReadTarget()
{
	return bOriginReadTargetExposed ? AsTarget(FindChildAtY(GetEntity(), UE::CadenceSceneGraphTests::PredictedTransformTargets::OriginReadY)) : TOptional<TNonNullPtr<entity>>();
}

TOptional<TNonNullPtr<entity>> predicts_transform_probe::OneShotWriteTarget()
{
	return AsTarget(FindChildAtY(GetEntity(), UE::CadenceSceneGraphTests::PredictedTransformTargets::OneShotWriteY));
}

TOptional<TNonNullPtr<entity>> predicts_transform_probe::NoTransformTarget()
{
	// The move target instead while a test has the handler move the child.
	if (!bNoTransformTargetExposed || NoTransformTargetMovedFromFrame.IsSet())
	{
		return TOptional<TNonNullPtr<entity>>();
	}
	if (NoTransformTargetInResimsFromFrame.IsSet())
	{
		uint64 Frame = 0;
		bool bResimulating = false;
		FrameAndResimulating(Frame, bResimulating);
		if (!bResimulating || Frame < NoTransformTargetInResimsFromFrame.GetValue())
		{
			return TOptional<TNonNullPtr<entity>>();
		}
	}
	return AsTarget(KeptNoTransformEntity());
}

TOptional<TNonNullPtr<entity>> predicts_transform_probe::NoTransformMoveTarget()
{
	if (!bNoTransformTargetExposed || !NoTransformTargetMovedFromFrame.IsSet())
	{
		return TOptional<TNonNullPtr<entity>>();
	}
	uint64 Frame = 0;
	bool bResimulating = false;
	FrameAndResimulating(Frame, bResimulating);
	entity* Child = KeptNoTransformEntity();
	// A forward run moves the child only once a replayed run's write gave it its transform component.
	const bool bAdded = Child != nullptr && Child->GetComponentByType<transform_component>() != nullptr;
	if (Frame < NoTransformTargetMovedFromFrame.GetValue() || (!bResimulating && !bAdded))
	{
		return TOptional<TNonNullPtr<entity>>();
	}
	return AsTarget(Child);
}

entity* predicts_transform_probe::KeptNoTransformEntity()
{
	// Kept once found: the write gives the child a transform component,
	// and it is handed out all the same in every later run, as a handler that writes an entity each run finds it.
	const entity* Owner = GetEntity();
	if (!NoTransformEntity.IsValid() && Owner != nullptr)
	{
		for (TNonNullPtr<entity> Child : Owner->GetEntities())
		{
			if (Child->GetComponentByType<transform_component>() == nullptr)
			{
				NoTransformEntity = Child.Get();
				break;
			}
		}
	}
	return NoTransformEntity.Get();
}

TOptional<TNonNullPtr<entity>> predicts_transform_probe::OriginWriteTarget()
{
	return AsTarget(OriginWriteEntity.Get());
}

TOptional<TNonNullPtr<entity>> predicts_transform_probe::OriginNativeReadTarget()
{
	return bOriginNativeReadExposed ? AsTarget(FindChildAtY(GetEntity(), UE::CadenceSceneGraphTests::PredictedTransformTargets::OriginReadY)) : TOptional<TNonNullPtr<entity>>();
}

TOptional<TNonNullPtr<entity>> predicts_transform_probe::UnitTarget()
{
	// A sibling, not a child: the pickup and its unit stand side by side under the test's container, as independent entities do.
	const entity* Owner = GetEntity();
	return AsTarget(FindChildAtY(Owner != nullptr ? Owner->GetParentNative() : nullptr, UE::CadenceSceneGraphTests::PredictedTransformTargets::UnitY));
}

TOptional<TNonNullPtr<entity>> predicts_transform_probe::ScaleWriteTarget()
{
	return AsTarget(FindChildAtY(GetEntity(), UE::CadenceSceneGraphTests::PredictedTransformTargets::ScaleWriteY));
}

TOptional<TNonNullPtr<entity>> predicts_transform_probe::SoundTarget()
{
	return AsTarget(SoundEntity.Get());
}

TOptional<TNonNullPtr<entity>> predicts_transform_probe::BoundsTarget()
{
	return AsTarget(BoundsEntity.Get());
}

void predicts_transform_probe::FrameAndResimulating(uint64& OutFrame, bool& bOutResimulating) const
{
	const UWorld* World = GetWorld();
	const UCadenceSubsystem* Cadence = UCadenceSubsystem::GetActiveFor(World);
	bOutResimulating = UE::WorldTickDriver::IsResimulatingFrame(World);
	OutFrame = Cadence ? Cadence->GetCadenceFrameNumber() : UE::WorldTickDriver::GetSimulationFrame(World);
}

void predicts_transform_probe::BeginRun(double DeltaTime)
{
	if (OnRunBegin)
	{
		uint64 Frame = 0;
		bool bResimulating = false;
		FrameAndResimulating(Frame, bResimulating);
		OnRunBegin(Frame, bResimulating);
	}
}

void predicts_transform_probe::EndRun(double DeltaTime)
{
	if (OnRunEnd)
	{
		uint64 Frame = 0;
		bool bResimulating = false;
		FrameAndResimulating(Frame, bResimulating);
		OnRunEnd(Frame, bResimulating);
	}
}

double predicts_transform_probe::MoveNatively(TNonNullPtr<entity> Target, double DeltaTime)
{
	FTransform Moved = UE::SceneGraphAPI::GetGlobalFTransform(Target.Get());
	Moved.AddToTranslation(FVector(UE::CadenceSceneGraphTests::PredictedTransformTargets::WriteSpeedX * DeltaTime, 0.0, 0.0));
	UE::SceneGraphAPI::SetGlobalFTransform(Target.Get(), Moved);
	return Moved.GetLocation().X;
}

double predicts_transform_probe::ReadGlobalX(TNonNullPtr<entity> Target)
{
	return UE::SceneGraphAPI::GetGlobalFTransform(Target.Get()).GetLocation().X;
}

double predicts_transform_probe::ReadGlobalBoundsX(TNonNullPtr<entity> Target)
{
	FBoundedBox Box;
	if (const mesh_component* Mesh = Target->GetComponentByType<mesh_component>())
	{
		Mesh->GetBoundedGlobalBox(Box);
	}
	return Box.bValid ? FBoundedBox::ToFBox(Box).Max.X : 0.0;
}

void predicts_transform_probe::RecordAccess(int64 Target, double X, double DeltaTime)
{
	if (Target < 0 || Target > static_cast<int64>(EPredictedTransformTarget::BoundsQuery))
	{
		return;
	}
	FPredictedTransformAccess& Access = Accesses.AddDefaulted_GetRef();
	Access.Target = static_cast<EPredictedTransformTarget>(Target);
	FrameAndResimulating(Access.Frame, Access.bResimulating);
	Access.X = X;
	Access.DeltaTime = DeltaTime;
}

} // namespace verse
