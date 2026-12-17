// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#if defined(TITAN_WITH_AUTORIGGING) && TITAN_WITH_AUTORIGGING
/**
 * @file ZipperClosureSolverStabilityOptions.cpp
 *
 * @brief The closure solve with the stability options of ZipperClosureParams (interpolateTargetLine, penetrationRamp,
 *        tangentWeight), in a translation unit of its own
 *
 * ZipperClosureSolver.cpp compiles the solve without the options. Instantiating the solve with them in the same
 * translation unit changed, under /fp:fast, the floating point code generated for the functions both share (more call
 * sites, other inlining), and moved the results of configurations that do not use the options by up to 0.8 mm. Here
 * the same definitions are compiled again and only the WithStabilityOptions = true members are instantiated;
 * ZipperClosureSolver.cpp declares them extern.
 *
 * In a unity build both files may share a translation unit, in either order; ZipperClosureSolver.cpp then compiles
 * each of its parts once (see the note at its top), and these instantiations reuse the definitions already there.
 */

#define TITAN_ZIPPER_CLOSURE_STABILITY_OPTIONS_TU
#include "ZipperClosureSolver.cpp"
#undef TITAN_ZIPPER_CLOSURE_STABILITY_OPTIONS_TU

CARBON_NAMESPACE_BEGIN(TITAN_NAMESPACE)

template Eigen::Matrix<float, 3, -1> ZipperClosureSolver<float>::EstimateGeometryReduced<true>(const ZipperClosureParams &params);
template Eigen::Matrix<float, 3, -1> ZipperClosureSolver<float>::EstimateGeometryGeneral<true>(const ZipperClosureParams &params);

CARBON_NAMESPACE_END(TITAN_NAMESPACE)

#define TITAN_ZIPPER_CLOSURE_STABLE_INSTANTIATED

#endif // TITAN_WITH_AUTORIGGING
