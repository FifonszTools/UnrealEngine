// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "dna3/views/RBFSolvers.h"

#include "dna3/Schema.h"
#include "dna3/TypeDefs.h"
#include "dna3/Types.h"
#include "dna3/ViewAccess.h"

#include <n2io/Buffer.h>
#include <n2io/Image.h>
#include <n2io/ImageImpl.h>
#include <n2io/Schema.h>

#include <cstddef>
#include <cstdint>

namespace dna3 {

template<class TAccess>
RBFSolvers<TAccess>::RBFSolvers(n2io::ResidentImage* image, std::uint32_t unitId) :
    image_{image},
    unitId_{unitId} {
}

template<class TAccess>
n2io::Buffer<AccessAs<n2io::PersistentId, TAccess>> RBFSolvers<TAccess>::ids() const {
    return impl::bufferOf<n2io::PersistentId, n2io::TableIdsOf<format::RBFSolverIdTableUnit>>(TAccess{},
                                                                                              image_,
                                                                                              unitId_,
                                                                                              objects::RBFSolver);
}

template<class TAccess>
n2io::Buffer<n2io::Buffer<AccessAs<char, TAccess>>> RBFSolvers<TAccess>::names() const {
    return impl::bufferOf<n2io::Buffer<char>,
                          n2io::TableColumnOf<format::RBFSolverIdTableUnit, offsetof(format::RBFSolverIdTableUnit, names)>>(
        TAccess{},
        image_,
        unitId_,
        objects::RBFSolver);
}

template<class TAccess>
n2io::Buffer<AccessAs<RBFSolverType, TAccess>> RBFSolvers<TAccess>::solverTypes() const {
    return impl::bufferOf<RBFSolverType,
                          n2io::TableColumnOf<format::RBFSolverIdTableUnit, offsetof(format::RBFSolverIdTableUnit, solverTypes)>>(
        TAccess{},
        image_,
        unitId_,
        objects::RBFSolver);
}
template<class TAccess>
n2io::Buffer<AccessAs<RBFDistanceMethod, TAccess>> RBFSolvers<TAccess>::distanceMethods() const {
    return impl::bufferOf<
        RBFDistanceMethod,
        n2io::TableColumnOf<format::RBFSolverIdTableUnit, offsetof(format::RBFSolverIdTableUnit, distanceMethods)>>(
        TAccess{},
        image_,
        unitId_,
        objects::RBFSolver);
}
template<class TAccess>
n2io::Buffer<AccessAs<RBFFunctionType, TAccess>> RBFSolvers<TAccess>::functionTypes() const {
    return impl::bufferOf<
        RBFFunctionType,
        n2io::TableColumnOf<format::RBFSolverIdTableUnit, offsetof(format::RBFSolverIdTableUnit, functionTypes)>>(
        TAccess{},
        image_,
        unitId_,
        objects::RBFSolver);
}
template<class TAccess>
n2io::Buffer<AccessAs<RBFNormalizeMethod, TAccess>> RBFSolvers<TAccess>::normalizeMethods() const {
    return impl::bufferOf<
        RBFNormalizeMethod,
        n2io::TableColumnOf<format::RBFSolverIdTableUnit, offsetof(format::RBFSolverIdTableUnit, normalizeMethods)>>(
        TAccess{},
        image_,
        unitId_,
        objects::RBFSolver);
}
template<class TAccess>
n2io::Buffer<AccessAs<AutomaticRadiusMode, TAccess>> RBFSolvers<TAccess>::automaticRadiusModes() const {
    return impl::bufferOf<
        AutomaticRadiusMode,
        n2io::TableColumnOf<format::RBFSolverIdTableUnit, offsetof(format::RBFSolverIdTableUnit, automaticRadiusModes)>>(
        TAccess{},
        image_,
        unitId_,
        objects::RBFSolver);
}
template<class TAccess>
n2io::Buffer<AccessAs<TwistAxis, TAccess>> RBFSolvers<TAccess>::axes() const {
    return impl::bufferOf<TwistAxis,
                          n2io::TableColumnOf<format::RBFSolverIdTableUnit, offsetof(format::RBFSolverIdTableUnit, axes)>>(
        TAccess{},
        image_,
        unitId_,
        objects::RBFSolver);
}
template<class TAccess>
n2io::Buffer<AccessAs<float, TAccess>> RBFSolvers<TAccess>::radii() const {
    return impl::bufferOf<float,
                          n2io::TableColumnOf<format::RBFSolverIdTableUnit, offsetof(format::RBFSolverIdTableUnit, radii)>>(
        TAccess{},
        image_,
        unitId_,
        objects::RBFSolver);
}
template<class TAccess>
n2io::Buffer<AccessAs<float, TAccess>> RBFSolvers<TAccess>::weightThresholds() const {
    return impl::bufferOf<
        float,
        n2io::TableColumnOf<format::RBFSolverIdTableUnit, offsetof(format::RBFSolverIdTableUnit, weightThresholds)>>(
        TAccess{},
        image_,
        unitId_,
        objects::RBFSolver);
}

template<class TAccess>
n2io::Buffer<n2io::Buffer<AccessAs<n2io::PersistentId, TAccess>>> RBFSolvers<TAccess>::jointIds() const {
    return impl::bufferOf<n2io::Buffer<n2io::PersistentId>,
                          n2io::TableColumnOf<format::RBFSolverIdTableUnit, offsetof(format::RBFSolverIdTableUnit, jointIds)>>(
        TAccess{},
        image_,
        unitId_,
        objects::RBFSolver);
}
template<class TAccess>
n2io::Buffer<n2io::Buffer<AccessAs<JointAttribute, TAccess>>> RBFSolvers<TAccess>::attributes() const {
    return impl::bufferOf<n2io::Buffer<JointAttribute>,
                          n2io::TableColumnOf<format::RBFSolverIdTableUnit, offsetof(format::RBFSolverIdTableUnit, attributes)>>(
        TAccess{},
        image_,
        unitId_,
        objects::RBFSolver);
}
template<class TAccess>
n2io::Buffer<n2io::Buffer<AccessAs<n2io::PersistentId, TAccess>>> RBFSolvers<TAccess>::rbfPoseIds() const {
    return impl::bufferOf<n2io::Buffer<n2io::PersistentId>,
                          n2io::TableColumnOf<format::RBFSolverIdTableUnit, offsetof(format::RBFSolverIdTableUnit, rbfPoseIds)>>(
        TAccess{},
        image_,
        unitId_,
        objects::RBFSolver);
}
template<class TAccess>
n2io::Buffer<n2io::Buffer<AccessAs<float, TAccess>>> RBFSolvers<TAccess>::deltas() const {
    return impl::bufferOf<n2io::Buffer<float>,
                          n2io::TableColumnOf<format::RBFSolverIdTableUnit, offsetof(format::RBFSolverIdTableUnit, deltas)>>(
        TAccess{},
        image_,
        unitId_,
        objects::RBFSolver);
}

template class DNA3API_TEMPLATE_CLASS_DEFN RBFSolvers<ReadWrite>;
template class DNA3API_TEMPLATE_CLASS_DEFN RBFSolvers<ReadOnly>;

}  // namespace dna3
