// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "MassNavMeshNavigationProcessors.h"
#include "AI/MassEngineNavigationUtils.h"
#include "MassCommonFragments.h"
#include "Avoidance/MassAvoidanceFragments.h"
#include "MassCommonTypes.h"
#include "MassLODFragments.h"
#include "Mass/Debugger.h"
#include "Mass/ExecutionContext.h"
#include "MassNavMeshNavigationFragments.h"
#include "MassNavMeshNavigationTypes.h"
#include "MassNavMeshNavigationUtils.h"
#include "MassNavigationFragments.h"
#include "MassSignalSubsystem.h"
#include "MassSimulationLOD.h"
#include "Engine/World.h"
#include "Translators/MassTransformHeightAboveFeetFragment.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(MassNavMeshNavigationProcessors)

UMassNavMeshPathFollowProcessor::UMassNavMeshPathFollowProcessor()
	: EntityQuery_Conditional(*this)
{
	ExecutionFlags = (int32)EProcessorExecutionFlags::AllNetModes;
	ExecutionOrder.ExecuteInGroup = UE::Mass::ProcessorGroupNames::Tasks;
	ExecutionOrder.ExecuteBefore.Add(UE::Mass::ProcessorGroupNames::Avoidance);
}

EProcessorExecutionFlags UMassNavMeshPathFollowProcessor::GetExecutionFlagsInternal(const TNotNull<const UObject*> Owner) const
{
	return UE::Mass::Navigation::PruneClientExecutionFlagIfNeeded(Owner, Super::GetExecutionFlagsInternal(Owner));
}

void UMassNavMeshPathFollowProcessor::InitializeInternal(UObject& Owner, const TSharedRef<FMassEntityManager>& EntityManager)
{
	Super::InitializeInternal(Owner, EntityManager);
	SignalSubsystem = UWorld::GetSubsystem<UMassSignalSubsystem>(Owner.GetWorld());
}

void UMassNavMeshPathFollowProcessor::ConfigureQueries(const TSharedRef<FMassEntityManager>& EntityManager)
{
	EntityQuery_Conditional.AddRequirement<FMassNavMeshShortPathFragment>(EMassFragmentAccess::ReadWrite);
	EntityQuery_Conditional.AddRequirement<FMassMoveTargetFragment>(EMassFragmentAccess::ReadWrite);
	EntityQuery_Conditional.AddRequirement<FTransformFragment>(EMassFragmentAccess::ReadOnly);
	EntityQuery_Conditional.AddRequirement<FMassTransformHeightAboveFeetFragment>(EMassFragmentAccess::ReadOnly, EMassFragmentPresence::Optional);

	// @todo: validate LOD and variable ticking
	EntityQuery_Conditional.AddRequirement<FMassSimulationVariableTickFragment>(EMassFragmentAccess::ReadOnly, EMassFragmentPresence::Optional);
}

void UMassNavMeshPathFollowProcessor::CheckEndOfPathReached(FMassNavMeshShortPathFragment& ShortPath,
	const FVector& EntityLocation, const uint8 EndPointIndex, const FMassEntityHandle& Entity, bool bDisplayDebug)
{
	ensure(!ShortPath.bPartialResult);

	if (UE::MassNavigation::HasReachedEndOfPath(ShortPath, EntityLocation, EndPointIndex))
	{
		UE_CVLOG_UELOGF(bDisplayDebug, this, LogMassNavMeshNavigation, Log,
			"Entity [%ls]   Finished path follow on short path, end of path. Segment %i-%i", *Entity.DebugGetDescription(), EndPointIndex-1, EndPointIndex);
		ShortPath.bDone = true;
	}
}

// BH-RULE: EntityLocation is the agent's feet: the transform's height above them, from its sync each frame, is taken off it, see
// BH-RULE: UE::MassNavigation::GetTransformHeightAboveFeet.
// BH-RULE: A capsule center copied back to the actor (Mass to actor) is moved to path height by UMassNavigationSmoothHeightProcessor,
// BH-RULE: independently of this file, so agents that navigate are expected to sync their feet (UMassAgentFeetLocationSyncTrait).
// BH-RULE: bHasSteering mirrors the steering and movement processors, which skip FMassOffLODTag; without steering the move target advances
// BH-RULE: and waits at the update point.
// BH-RULE: A desired speed of zero means no movement was asked for, so nav link block detection doesn't apply to it.
void UMassNavMeshPathFollowProcessor::Execute(FMassEntityManager& EntityManager, FMassExecutionContext& Context)
{
	if (!SignalSubsystem)
	{
		return;
	}
	
	TArray<FMassEntityHandle> EntitiesToSignalPathDone;

	EntityQuery_Conditional.ForEachEntityChunk(Context, [this, &EntitiesToSignalPathDone](FMassExecutionContext& Context)
	{
		const TArrayView<FMassNavMeshShortPathFragment> ShortPathList = Context.GetMutableFragmentView<FMassNavMeshShortPathFragment>();
		const TArrayView<FMassMoveTargetFragment> MoveTargetList = Context.GetMutableFragmentView<FMassMoveTargetFragment>();
		const TConstArrayView<FTransformFragment> TransformList = Context.GetFragmentView<FTransformFragment>();
		const TConstArrayView<FMassTransformHeightAboveFeetFragment> HeightAboveFeetList = Context.GetFragmentView<FMassTransformHeightAboveFeetFragment>();

		// @todo: validate LOD and variable ticking
		// The steering and movement processors skip entities with this tag, which UMassOffLODNavigationProcessor snaps onto their move
		// target instead, whatever their LOD.
		const bool bSnapsToMoveTarget = Context.DoesArchetypeHaveTag<FMassOffLODTag>();

		const TConstArrayView<FMassSimulationVariableTickFragment> SimVariableTickList = Context.GetFragmentView<FMassSimulationVariableTickFragment>();
		const float WorldDeltaTime = Context.GetDeltaTimeSeconds();

		for (FMassExecutionContext::FEntityIterator EntityIt = Context.CreateEntityIterator(); EntityIt; ++EntityIt)
		{
			FMassNavMeshShortPathFragment& ShortPath = ShortPathList[EntityIt];
			FMassMoveTargetFragment& MoveTarget = MoveTargetList[EntityIt];
			const FMassEntityHandle Entity = Context.GetEntity(EntityIt);

			bool bDisplayDebug = false;
#if WITH_MASSGAMEPLAY_DEBUG // this will result in bDisplayDebug == false and disabling of all the vlogs below
			bDisplayDebug = UE::Mass::Debug::IsDebuggingEntity(Entity);
#endif // WITH_MASSGAMEPLAY_DEBUG

			// Must have at least two points to interpolate.
			if (MoveTarget.GetCurrentAction() == EMassMovementAction::Move && ShortPath.NumPoints >= 2)
			{
				UE_CVLOG_UELOGF(bDisplayDebug, this, LogMassNavMeshNavigation, Verbose,
					"Entity [%ls] Updating navmesh path following", *Entity.DebugGetDescription());
				
				const bool bWasDone = ShortPath.IsDone();

				// In sync with the steering and movement processors, which skip entities by the tag rather than by their LOD, e.g. where LOD
				// tags are turned off.
				const bool bHasSteering = !bSnapsToMoveTarget;

				const float PreviousMoveTargetProgressDistance = ShortPath.MoveTargetProgressDistance;
				if (!bHasSteering || !MoveTarget.bSteeringFallingBehind)
				{
					// Update progress
					ShortPath.MoveTargetProgressDistance += MoveTarget.DesiredSpeed.Get() * WorldDeltaTime;
				}
				
				if (!bWasDone)
				{
					const FTransformFragment& TransformFragment = TransformList[EntityIt];
					// At the agent's feet, like the path, whatever point of the agent its transform is at. One that snaps to the move target is
					// put at its height, which is the path's.
					const float TransformHeightAboveFeet = bSnapsToMoveTarget ? 0.f : UE::MassNavigation::GetTransformHeightAboveFeet(
						HeightAboveFeetList.Num() > 0 ? &HeightAboveFeetList[EntityIt] : nullptr);
					const FVector EntityLocation = TransformFragment.GetTransform().GetLocation() - FVector(0., 0., TransformHeightAboveFeet);
					
					const uint8 LastIndex = ShortPath.NumPoints - 1;

					// Point index on the short path where we should update the path.
					const uint8 UpdatePointIndex = ShortPath.bPartialResult ? ShortPath.UpdatePointIndex : LastIndex;

					// RequestShortPath places the update point of a partial short path after its first point, so the check below must be valid.
					check(UpdatePointIndex >= 1);

					// Before the update point, steering stops the move target while the agent falls behind it.
					const bool bMoveTargetHeldBeforeUpdatePoint = bHasSteering && MoveTarget.bSteeringFallingBehind
						&& ShortPath.MoveTargetProgressDistance < ShortPath.Points[UpdatePointIndex].Distance.Get();
					bool bWaitingForAgentAtUpdatePoint = false;

					// Where the path comes back close to itself, e.g. around a thin wall, a later segment the agent hasn't reached can be
					// closer than the one it is on. So only segments up to the last one the agent has reached count: the one its progress
					// so far is on, and each next one whose start it has passed, see UE::MassNavigation::HasAgentPassedPoint. A segment stays
					// reached, so that an agent turning back short of the point at a sharp turn stays on the segment after it.
					// An agent that snaps to the move target is placed on the
					// path where the move target was, but only when its chunk ticks, so it has reached what the move target had when it was
					// last updated, if the agent is still where that left it.
					const bool bAtPreviousMoveTarget = bSnapsToMoveTarget && FVector::DistSquared(EntityLocation, MoveTarget.Center) <= 1.;
					uint8 LastReachedSegmentIndex = FMath::Min<uint8>(ShortPath.EntityReachedSegmentIndex, UpdatePointIndex - 1);
					while (LastReachedSegmentIndex + 1 < UpdatePointIndex)
					{
						const float NextPointDistance = ShortPath.Points[LastReachedSegmentIndex + 1].Distance.Get();
						const bool bReachedNextPoint = bSnapsToMoveTarget
							? bAtPreviousMoveTarget && NextPointDistance <= PreviousMoveTargetProgressDistance + 1.f
							: UE::MassNavigation::HasAgentPassedPoint(ShortPath, LastReachedSegmentIndex + 1, EntityLocation,
								ShortPath.MoveTargetProgressDistance - NextPointDistance);
						if (!bReachedNextPoint)
						{
							break;
						}
						LastReachedSegmentIndex++;
					}
					ShortPath.EntityReachedSegmentIndex = LastReachedSegmentIndex;

					// Update entity progress on path (EntityDistanceToGoal)
					uint8 ClosestSegmentIndex = 0;
					float ClosestDistanceSquare = FLT_MAX;
					const float SegmentTieDistance = FMath::Max(1.f,
						FMath::Max(ShortPath.EndReachedDistance, FMassNavMeshShortPathFragment::UpdatePointBlockDistance));
					for (uint8 PointIndex = 0; PointIndex <= LastReachedSegmentIndex && PointIndex+1 <= LastIndex; PointIndex++)
					{
						// Project on closest segment
						const float DistanceSquared = FMath::PointDistToSegmentSquared(EntityLocation, ShortPath.Points[PointIndex].Position, ShortPath.Points[PointIndex+1].Position);
						// A path can go back over the same ground, e.g. after a nav link that turns back, or close to it, around a thin wall.
						// Of segments that tie, i.e. are about as close, within the end of path distance, the agent is on the latest one, as
						// all of them are ones it has reached, so that being nudged toward an earlier pass doesn't take it back there, while
						// being pushed well back onto it does. Past the gate into a segment, see HasAgentPassedPoint, the agent is closer to it
						// than to the one before. Ties are measured against the closest distance of the segments before, so that a chain of
						// them can't drift away from it.
						const bool bTiesWithLaterSegment = ClosestDistanceSquare < FLT_MAX
							&& FMath::Sqrt(DistanceSquared) <= FMath::Sqrt(ClosestDistanceSquare) + SegmentTieDistance;
						if (DistanceSquared < ClosestDistanceSquare || bTiesWithLaterSegment)
						{
							ClosestSegmentIndex = PointIndex;
						}
						ClosestDistanceSquare = FMath::Min(ClosestDistanceSquare, DistanceSquared);
					}

					const FMassNavMeshPathPoint& PointA = ShortPath.Points[ClosestSegmentIndex];
					const FMassNavMeshPathPoint& PointB = ShortPath.Points[ClosestSegmentIndex+1];
					// Past the end of the segment, progress stays at its end. The agent only gets onto the next segment once it has reached it,
					// see above, as the way past the end of this one needn't be where the path goes on, e.g. up a vertical link.
					const float DistanceOnClosestSegment = FMath::Clamp(
						(EntityLocation - PointA.Position).Dot((PointB.Position - PointA.Position).GetSafeNormal()), 0.f,
						FMath::Max(0.f, PointB.Distance.Get() - PointA.Distance.Get()));
					const float EntityProgress = ShortPath.Points[ClosestSegmentIndex].Distance.Get() + DistanceOnClosestSegment;
					ShortPath.EntityProgressDistance = EntityProgress;
					MoveTarget.EntityDistanceToGoal = FMath::Max(0.f, ShortPath.Points[UpdatePointIndex].Distance.Get() - EntityProgress);
					
#if WITH_MASSGAMEPLAY_DEBUG
					UE_CVLOG_UELOGF(bDisplayDebug, this, LogMassNavMeshNavigation, Verbose, "Entity [%ls]   ProgressDistance: %.2f, UpdatePointIndex: %i, EntityDistanceToGoal: %.2f, bPartialResult: %i",
						*Entity.DebugGetDescription(), ShortPath.MoveTargetProgressDistance, UpdatePointIndex, MoveTarget.EntityDistanceToGoal, ShortPath.bPartialResult);

					if (bDisplayDebug)
					{
						// Display update point
						const FVector ZOffset(0,0,20);
						UE_VLOG_CIRCLE(this, LogMassNavMeshNavigation, Display, ShortPath.Points[UpdatePointIndex].Position + ZOffset,
							FVector(0,0,1), /*Radius*/10.f, FColor::Green, TEXT("%i"), UpdatePointIndex);

						// Display entity progress
						const float DistanceAB = FMath::Max(PointB.Distance.Get() - PointA.Distance.Get(), KINDA_SMALL_NUMBER);
						const float T = (EntityProgress - ShortPath.Points[ClosestSegmentIndex].Distance.Get()) / DistanceAB;
						const FVector ProjectedEntityPosition = FMath::Lerp(PointA.Position, PointB.Position, T);
						UE_VLOG_SEGMENT(this, LogMassNavMeshNavigation, Display, EntityLocation + ZOffset, ProjectedEntityPosition + ZOffset, FColor::Silver, TEXT(""));
						UE_VLOG_CIRCLE(this, LogMassNavMeshNavigation, Display, ProjectedEntityPosition + ZOffset,
							FVector(0,0,1), /*Radius*/10.f, FColor::Silver, TEXT(""));
					}
#endif // WITH_MASSGAMEPLAY_DEBUG

					// Steering aims ahead of the move target, so the agent itself can get to an update point it must reach first, e.g. a link
					// start, and it is the agent that takes the link, like UPathFollowingComponent's acceptance radius around its own location.
					if (ShortPath.bAgentMustReachUpdatePoint
						&& ShortPath.MoveTargetProgressDistance < ShortPath.Points[UpdatePointIndex].Distance.Get()
						&& UE::MassNavigation::GetUpdatePointReach(ShortPath, EntityLocation, UpdatePointIndex, ClosestSegmentIndex,
							ClosestDistanceSquare).bReached)
					{
						ShortPath.MoveTargetProgressDistance = ShortPath.Points[UpdatePointIndex].Distance.Get();
					}

					if (ShortPath.MoveTargetProgressDistance <= 0.0f)
					{
						// Before the start of the path
						MoveTarget.Center = ShortPath.Points[0].Position;
						MoveTarget.Forward = ShortPath.Points[0].Tangent.GetVector();
						MoveTarget.DistanceToGoal = ShortPath.Points[UpdatePointIndex].Distance.Get();

						UE_CVLOG_UELOGF(bDisplayDebug, this, LogMassNavMeshNavigation, Log,
							"Entity [%ls]   before start of path. EntityDistanceToGoal: %.1f, DistanceToGoal: %.1f.",
							*Entity.DebugGetDescription(),
							MoveTarget.EntityDistanceToGoal,
							MoveTarget.DistanceToGoal);
					}
					else if (ShortPath.MoveTargetProgressDistance < ShortPath.Points[UpdatePointIndex].Distance.Get())
					{
						// Along the path, interpolate. At the update point itself, e.g. held there while the agent catches up, it is reached.
						uint8 PointIndex = 0;
						while (PointIndex < (ShortPath.NumPoints - 2))
						{
							const FMassNavMeshPathPoint& NextPoint = ShortPath.Points[PointIndex + 1];
							if (ShortPath.MoveTargetProgressDistance <= NextPoint.Distance.Get())
							{
								break;
							}
							PointIndex++;
						}
						const FMassNavMeshPathPoint& CurrPoint = ShortPath.Points[PointIndex];
						const FMassNavMeshPathPoint& NextPoint = ShortPath.Points[PointIndex + 1];

						const float SegmentDistanceDelta = FMath::Max(NextPoint.Distance.Get() - CurrPoint.Distance.Get(), KINDA_SMALL_NUMBER);
						const float T = (ShortPath.MoveTargetProgressDistance - CurrPoint.Distance.Get()) / SegmentDistanceDelta;

						// Set move target location using the new progress distance.
						MoveTarget.Center = FMath::Lerp(CurrPoint.Position, NextPoint.Position, T);
						MoveTarget.Forward = FMath::Lerp(CurrPoint.Tangent.GetVector(), NextPoint.Tangent.GetVector(), T).GetSafeNormal();
						MoveTarget.DistanceToGoal = ShortPath.Points[UpdatePointIndex].Distance.Get() - FMath::Lerp(CurrPoint.Distance.Get(), NextPoint.Distance.Get(), T);

						UE_CVLOG_UELOGF(bDisplayDebug, this, LogMassNavMeshNavigation, Verbose, "Entity [%ls]   Distance to goal on short path: %.1f.",
							*Entity.DebugGetDescription(), MoveTarget.DistanceToGoal);

						if (!ShortPath.bPartialResult && !ShortPath.bAgentMustReachUpdatePoint)
						{
							// Last section of the path, wait for the steering to complete the movement.
							UE_CVLOG_UELOGF(bDisplayDebug, this, LogMassNavMeshNavigation, Log,
								"Entity [%ls]   Waiting to reach the end of path.", *Entity.DebugGetDescription());

							CheckEndOfPathReached(ShortPath, EntityLocation, UpdatePointIndex, Entity, bDisplayDebug);
						}
					}
					else
					{
						// Update point reached.
						MoveTarget.Center = ShortPath.Points[UpdatePointIndex].Position;
						MoveTarget.Forward = ShortPath.Points[UpdatePointIndex].Tangent.GetVector();
						MoveTarget.DistanceToGoal = 0.f;

						// Like UPathFollowingComponent before it takes a nav link, wait for the agent itself to reach the update point when required.
						const UE::MassNavigation::FMassNavMeshUpdatePointReach UpdatePointReach = UE::MassNavigation::GetUpdatePointReach(
							ShortPath, EntityLocation, UpdatePointIndex, ClosestSegmentIndex, ClosestDistanceSquare);
						const bool bAgentReachedUpdatePoint = UpdatePointReach.bReached;
						const FVector& LastSegmentDirection2D = UpdatePointReach.LastSegmentDirection2D;
						const FVector::FReal VerticalLinkHeight = UpdatePointReach.VerticalLinkHeight;

						if (!bAgentReachedUpdatePoint)
						{
							// Steering aims ahead of the move target along its forward. At the start of a link that turns back, the tangent
							// there points back the way the agent came, which would steer it away, so face along the way in instead. After a
							// vertical link, the way in found in 2D is the walk before the link, which would steer the agent off its end.
							if (!LastSegmentDirection2D.IsZero() && VerticalLinkHeight <= 1.)
							{
								MoveTarget.Forward = LastSegmentDirection2D;
							}
							// At the end of a vertical link, or of any other one the agent has got to in 2D, it waits for its height, so it
							// stops there, rather than carry on along the way out, as steering aims a full look ahead past a move target it
							// moves to. The next short path sets the intent again.
							if (VerticalLinkHeight > 1. || UpdatePointReach.bAgentAtUpdatePoint2D)
							{
								MoveTarget.IntentAtGoal = EMassMovementAction::Stand;
							}
							UE_CVLOG_UELOGF(bDisplayDebug, this, LogMassNavMeshNavigation, Verbose,
								"Entity [%ls]   Waiting for the agent to reach the update point. EntityDistanceToGoal: %.1f.",
								*Entity.DebugGetDescription(), MoveTarget.EntityDistanceToGoal);

							bWaitingForAgentAtUpdatePoint = true;
						}
						else if (ShortPath.bPartialResult || ShortPath.bAgentMustReachUpdatePoint)
						{
							UE_CVLOG_UELOGF(bDisplayDebug, this, LogMassNavMeshNavigation, Log,
								"Entity [%ls]   Finished path follow on short path.", *Entity.DebugGetDescription());

							ShortPath.bDone = true;
						}
						else
						{
							// Last section of the path, wait for the steering to complete the movement.
							UE_CVLOG_UELOGF(bDisplayDebug, this, LogMassNavMeshNavigation, Log,
								"Entity [%ls]   Waiting to reach the end of path.", *Entity.DebugGetDescription());
							
							CheckEndOfPathReached(ShortPath, EntityLocation, UpdatePointIndex, Entity, bDisplayDebug);
						}
					}

					// The task is only ticked once the short path is done, so an agent held back for good on its way to a nav link, e.g. by
					// avoidance in a crowd at the link start, would leave it waiting with no signal. That is either while the move target
					// waits at the update point or while steering holds it back before. Progress is measured along the path, so that a path
					// curving away from the update point counts, plus the agent's 3D distance from the path, so that moving back to it from the
					// side, or the height catching up at the end of a vertical link, counts too. An agent that snaps to the move target
					// has no avoidance to hold it back, and only moves when its chunk ticks, which can be less often than the timeout, so
					// only time spent steered counts. Nor does time with no speed asked for, when steering's look ahead shrinks to nothing and
					// the move target counts as held back as soon as the agent is behind it at all.
					if (ShortPath.bAgentMustReachUpdatePoint && !ShortPath.bDone && !bSnapsToMoveTarget && MoveTarget.DesiredSpeed.Get() > 0.f
						&& ShortPath.UpdatePointBlockTimeout > 0.f && (bWaitingForAgentAtUpdatePoint || bMoveTargetHeldBeforeUpdatePoint))
					{
						// Getting closer straight counts too, e.g. on a detour around others, which can move the agent away from the path as
						// fast as along it.
						const float DistanceToUpdatePoint = MoveTarget.EntityDistanceToGoal + FMath::Sqrt(ClosestDistanceSquare);
						const float DirectDistanceToUpdatePoint = FloatCastChecked<float>(
							FVector::Dist(EntityLocation, ShortPath.Points[UpdatePointIndex].Position), UE::LWC::DefaultFloatPrecision);
						constexpr float BlockDistance = FMassNavMeshShortPathFragment::UpdatePointBlockDistance;
						if (DistanceToUpdatePoint < ShortPath.UpdatePointClosestDistance - BlockDistance
							|| DirectDistanceToUpdatePoint < ShortPath.UpdatePointClosestDirectDistance - BlockDistance)
						{
							ShortPath.UpdatePointClosestDistance = FMath::Min(ShortPath.UpdatePointClosestDistance, DistanceToUpdatePoint);
							ShortPath.UpdatePointClosestDirectDistance = FMath::Min(ShortPath.UpdatePointClosestDirectDistance,
								DirectDistanceToUpdatePoint);
							ShortPath.UpdatePointNoProgressTime = 0.f;
						}
						else
						{
							ShortPath.UpdatePointNoProgressTime += WorldDeltaTime;
							if (ShortPath.UpdatePointNoProgressTime >= ShortPath.UpdatePointBlockTimeout)
							{
								UE_CVLOG_UELOGF(bDisplayDebug, this, LogMassNavMeshNavigation, Log,
									"Entity [%ls]   Blocked %.1f away from the update point for %.1fs.",
									*Entity.DebugGetDescription(), DistanceToUpdatePoint, ShortPath.UpdatePointNoProgressTime);

								ShortPath.bBlocked = true;
								ShortPath.bDone = true;
							}
						}
					}
					else
					{
						ShortPath.UpdatePointClosestDistance = FLT_MAX;
						ShortPath.UpdatePointClosestDirectDistance = FLT_MAX;
						ShortPath.UpdatePointNoProgressTime = 0.f;
					}
				}

				const bool bIsDone = ShortPath.IsDone();

				// Signal path done.
				if (!bWasDone && bIsDone)
				{
					UE_CVLOG_UELOGF(bDisplayDebug, this, LogMassNavMeshNavigation, Log, "Entity [%ls]   Signaling 'path done'.", *Entity.DebugGetDescription());
					EntitiesToSignalPathDone.Add(Entity);
				}

#if WITH_MASSGAMEPLAY_DEBUG
				if (bDisplayDebug)
				{
					const FColor EntityColor = UE::Mass::Debug::GetEntityDebugColor(Entity);

					const FVector ZOffset(0,0,10);
					FLinearColor MixColor(EntityColor);
					MixColor += FColor::White;
					MixColor /= 2;
					const FColor LightEntityColor = MixColor.ToFColorSRGB();

					FLinearColor BorderMixColor(EntityColor);
					BorderMixColor += FColor::Black;
					BorderMixColor /= 2;
					const FColor DarkEntityColor = BorderMixColor.ToFColorSRGB();

					// Draw path
					for (uint8 PointIndex = 0; PointIndex < ShortPath.NumPoints - 1; PointIndex++)
					{
						const FMassNavMeshPathPoint& CurrPoint = ShortPath.Points[PointIndex];
						const FMassNavMeshPathPoint& NextPoint = ShortPath.Points[PointIndex + 1];
						UE_VLOG_SEGMENT_THICK(this, LogMassNavMeshNavigation, Display, CurrPoint.Position + ZOffset, NextPoint.Position + ZOffset, EntityColor, /*Thickness*/3, TEXT(""));
						UE_VLOG_SEGMENT_THICK(this, LogMassNavMeshNavigation, Display, CurrPoint.Left + ZOffset, NextPoint.Left + ZOffset, DarkEntityColor, /*Thickness*/2, TEXT(""));
						UE_VLOG_SEGMENT_THICK(this, LogMassNavMeshNavigation, Display, CurrPoint.Right + ZOffset, NextPoint.Right + ZOffset, DarkEntityColor, /*Thickness*/2, TEXT(""));
					}

					// Draw point indices
					for (uint8 PointIndex = 0; PointIndex < ShortPath.NumPoints; PointIndex++)
					{
						const FMassNavMeshPathPoint& CurrPoint = ShortPath.Points[PointIndex];
						UE_VLOG_CIRCLE(this, LogMassNavMeshNavigation, Display, CurrPoint.Position + ZOffset, FVector(0,0,1), /*Radius*/4.f, EntityColor, TEXT("%i"), PointIndex);
					}

					// Draw tangents
					for (uint8 PointIndex = 0; PointIndex < ShortPath.NumPoints; PointIndex++)
					{
						const FMassNavMeshPathPoint& CurrPoint = ShortPath.Points[PointIndex];
						const FVector CurrBase = CurrPoint.Position + ZOffset + FVector(0,0,1);
						UE_VLOG_SEGMENT_THICK(this, LogMassNavMeshNavigation, Verbose, CurrBase, CurrBase + CurrPoint.Tangent.GetVector() * 100.0f, LightEntityColor, /*Thickness*/1, TEXT(""));
					}

					// Draw MoveTarget
					constexpr float Radius = 20.f;
					UE_VLOG_CIRCLE(this, LogMassNavMeshNavigation, Display, MoveTarget.Center + ZOffset, FVector(0,0,1), Radius, LightEntityColor,
						TEXT("IntentAtGoal: %s"), *UEnum::GetDisplayValueAsText(MoveTarget.IntentAtGoal).ToString());

					// Draw tolerance distance at end (shown as a circle instead of an infinite perpendicular line)
					if (!ShortPath.bPartialResult)
					{
						const float EndRadius = ShortPath.EndReachedDistance;
						UE_VLOG_WIRECIRCLE(this, LogMassNavMeshNavigation, Display, ShortPath.Points[ShortPath.NumPoints-1].Position + ZOffset,
							FVector(0,0,1), EndRadius, FColor::Black, TEXT("End"));
					}
				}
#endif // WITH_MASSGAMEPLAY_DEBUG
			}
		}
	});

	if (EntitiesToSignalPathDone.Num())
	{
		SignalSubsystem->SignalEntities(UE::Mass::Signals::FollowPointPathDone, EntitiesToSignalPathDone);
	}
}
