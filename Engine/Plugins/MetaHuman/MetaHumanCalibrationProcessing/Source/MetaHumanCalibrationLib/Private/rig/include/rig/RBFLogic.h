// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include <carbon/Common.h>
#include <arrayview/ArrayView.h>
#include <carbon/common/Pimpl.h>
#include <rig/rbfs/RBFSolver.h>
#include <rig/DriverJointControls.h>

#include <Eigen/Geometry>

#include <vector>

namespace dna
{
class Reader;
class Writer;
}

using av::ArrayView;
using av::ConstArrayView;

CARBON_NAMESPACE_BEGIN(TITAN_NAMESPACE)

template<class T>
class DiffData;

template <class T>
class RBFLogic
{
public:
    using SolverPtr = pma::ScopedPtr<rbfs::RBFSolver>;

    RBFLogic();
    ~RBFLogic();

    RBFLogic(RBFLogic&&);
    RBFLogic& operator=(RBFLogic&&);

    RBFLogic(const RBFLogic&);
    RBFLogic& operator=(const RBFLogic&);

    DiffData<T> EvaluatePoseControlsFromRawControls(const DiffData<T>& rawControls) const;
    DiffData<T> EvaluatePoseControlsFromJoints(const DiffData<T>& joints, bool withJointScaling = false) const;
    
    bool Init(const dna::Reader* reader);
    void Write(dna::Writer* writer);

    const SolverPtr& GetSolver(int solverIndex) const;
    const std::vector<SolverPtr>& RBFSolvers() const;
    std::vector<std::uint16_t> SolverRawControlIndices(int solverIndex) const;
    const std::vector<float>& SolverRawTargetValues(int solverIndex) const;

    // Rebase every solver's registered pose-target quaternions to a new
    // neutral pose and write them to `writer`.
    //
    // RBF poses are stored as quaternion orientations of the driving joints
    // measured relative to the rig's neutral. When a posed body is baked as
    // the DNA neutral (StateToDna usePosedJoints=true), the driving joints'
    // neutral local rotations change, so every registered pose quaternion
    // must be re-expressed relative to the new neutral or the solver blends
    // at the wrong orientations.
    //
    // `jointLocalDelta[jointIndex] = q_newNeutralLocal * q_oldNeutralLocal^-1`
    // is the local-frame rotation taking the old (rest) neutral to the new
    // (posed) neutral for each joint. Each stored target quaternion for a
    // driving joint is left-multiplied by that joint's delta. Identity delta
    // (no pose change) leaves targets untouched, so a rest neutral is a
    // no-op. Only `setRBFSolverRawControlValues` is written; the rest of the
    // RBF setup is left to whatever the writer was seeded with.
    void RebaseTargetsToNewNeutral(const std::vector<Eigen::Quaternion<T>>& jointLocalDelta, dna::Writer* writer) const;
    const std::vector<std::string>& SolverNames() const;
    const std::vector<std::uint16_t>& SolverPoseIndices(int solverIndex) const;
    const std::vector<std::uint16_t>& PoseOutputControlIndices(int poseIndex) const;
    const std::string& PoseOutputControlName(int poseOutputControlIndex) const;
    std::uint16_t PoseControlCount() const;
    std::uint16_t PoseControlOffset() const;
    const std::vector<std::string>& PoseNames() const;
    const std::vector<std::string>& PoseControlNames() const;
    bool SolverAutomaticRadius(int solverIndex) const;
    const DriverJointControls& GetDriverJointControls() const;

    void SetSolver(int solverIndex, const std::string& solverName, const std::vector<std::uint16_t>& poseIndices, rbfs::RBFSolverRecipe recipe);

    void RemoveJoints(const std::vector<int>& newToOldJointMapping);

    private:
        struct Private;
        TITAN_NAMESPACE::Pimpl<Private> m;
};

CARBON_NAMESPACE_END(TITAN_NAMESPACE)
