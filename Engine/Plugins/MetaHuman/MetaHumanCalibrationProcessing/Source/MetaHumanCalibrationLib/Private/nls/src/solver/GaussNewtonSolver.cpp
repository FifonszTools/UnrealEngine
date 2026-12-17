// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include <nls/solver/GaussNewtonSolver.h>
#include <carbon/common/FiniteChecks.h>
#include <nls/Context.h>
#include <nls/Cost.h>
#include <nls/PatternCheck.h>
#include <nls/Variable.h>
#include <geo/PCG.h>
#include <nls/math/ParallelBLAS.h>

CARBON_DISABLE_EIGEN_WARNINGS
#ifdef EIGEN_USE_MKL_ALL
    #include <Eigen/PardisoSupport>
    #include <nls/math/MKLWrapper.h>
#else
    #include <Eigen/IterativeLinearSolvers>
#endif
CARBON_REENABLE_WARNINGS

#include <chrono>

CARBON_NAMESPACE_BEGIN(TITAN_NAMESPACE)

namespace
{

//! Largest JtJ that DenseLowerAAt forms: its dense block holds numRows^2 values (16 MB of floats, 32 MB of doubles at
//! 2048 rows) and is allocated per Gauss-Newton iteration.
constexpr int DenseJtJMaxRows = 2048;

} // namespace

template <> float DiagonalRegularization() { return float(1e-3); }
template <> double DiagonalRegularization() { return double(1e-7); }

template <> float ResidualErrorStoppingCriterion() { return float(1e-8); }
template <> double ResidualErrorStoppingCriterion() { return double(1e-12); }

template <> float PredictionReductionErrorStoppingCriterion() { return float(1e-6); }
template <> double PredictionReductionErrorStoppingCriterion() { return double(1e-8); }


template <class T>
bool GaussNewtonSolver<T>::Solve(const std::function<DiffData<T>(Context<T>*)>& evaluationFunction, Context<T>& context, const Settings& settings) const
{
    // stops when the residual error goes below this point
    const T residualErrorStoppingCriterion = ResidualErrorStoppingCriterion<T>();

    // stops when predicted reduction goes below this point
    const T predictionReductionStoppingCriterion = PredictionReductionErrorStoppingCriterion<T>();

    // held for the whole solve, so the evaluations, the kernels below and the conjugate gradients share one pool
    const std::shared_ptr<TaskThreadPool> threadPool = TaskThreadPool::GlobalInstance(true);
    TaskThreadPool* taskThreadPool = threadPool.get();

    #ifdef EIGEN_USE_MKL_ALL
    Eigen::PardisoLDLT<Eigen::SparseMatrix<T, Eigen::RowMajor>> solver;
    #else
    // Eigen::ConjugateGradient<Eigen::SparseMatrix<T, Eigen::RowMajor>, Eigen::Lower|Eigen::Upper> solver;
    PCG<Eigen::SparseMatrix<T, Eigen::RowMajor>> solver(0, threadPool);
    // TODO: check if we want to switch to LeastSquaresConjugateGradient
    // Eigen::LeastSquaresConjugateGradient<Eigen::SparseMatrix<T, Eigen::RowMajor>> solver;
    #endif

    PatternCheck<T> jtjPatternChecker;

    for (int iter = 0; iter < settings.iterations; ++iter)
    {
        DiffData<T> diffData = evaluationFunction(&context);
        if (!diffData.HasJacobian())
        {
            CARBON_CRITICAL("data is missing the jacobian");
        }
        const Vector<T> fx = diffData.Value();
        const T residualError = diffData.Value().squaredNorm();

        const Vector<T> currX = context.Value();

        // LOG_VERBOSE("{}: energy: {}", iter, residualError);

        if (residualError < residualErrorStoppingCriterion)
        {
            return true;
        }

        // || fx + Jdx || = 0
        // JtJ dx = - Jt fx
        const int numTotalVariables = context.UpdateSize();
        const SparseMatrixConstPtr<T> J = diffData.Jacobian().AsSparseMatrix();

        // The kernels below give the same JtJ and gradient as Eigen's serial products, bitwise.
        Eigen::VectorXi mapping;
        SparseMatrix<T> Jt;
        Vector<T> Jtb;
        Eigen::SparseMatrix<T, Eigen::RowMajor> JtJ;
        Eigen::Matrix<T, -1, -1> JtJDenseFull;

        // The dense JtJ kernel reads J's rows directly, so it needs them compressed and sorted. When J has few
        // enough columns it also forms the gradient, and Jt is not needed at all.
        [[maybe_unused]] bool bDenseJtJ = false;
        bool bWithoutTranspose = false;
        #ifndef EIGEN_USE_MKL_ALL
        bDenseJtJ = !settings.optimizeForRectangularDenseJacobian && IsCompressedWithSortedRows<T>(*J, taskThreadPool);
        bWithoutTranspose = bDenseJtJ && (J->cols() <= DenseJtJMaxRows);
        #endif

        if (bWithoutTranspose)
        {
            // the mapping DiscardEmptyInnerDimensions gives below
            const int numUsedColumns = UsedColumnMapping<T>(*J, mapping, taskThreadPool);
            DenseLowerAAt<T>(*J, mapping, numUsedColumns, JtJ, taskThreadPool, &fx, &Jtb);
        }
        else
        {
            ParallelSparseTranspose<T>(*J, Jt, taskThreadPool);

            // Remove empty columns of J (so empty rows of Jt). Empty columns are variables that are constant or the
            // solution is not depending on these variables.
            // Note that not removing the variables would mean that the regularization further below gets very slow as it will
            // add new diagonal coefficients into the sparse matrix
            DiscardEmptyInnerDimensions(Jt, mapping);

            if (settings.optimizeForRectangularDenseJacobian)
            {
                // From the pruned Jt so JtJ has the same (non-empty) variables as Jtb below.
                Eigen::Matrix<T, -1, -1, Eigen::RowMajor> denseJ(Jt.transpose());
                Eigen::Matrix<T, -1, -1> JtJDense = Eigen::Matrix<T, -1, -1>::Zero(denseJ.cols(), denseJ.cols());

                ParallelAtALowerAdd<T>(JtJDense, denseJ, taskThreadPool);

                // For a rectangular dense Jacobian JtJ is fully dense: keep it dense and solve it
                // directly below. Converting it back to a sparse matrix (element-wise insert) and running
                // a sparse solver on a matrix with no zeros is pure overhead and dominates the runtime.
                JtJDenseFull = JtJDense.template selfadjointView<Eigen::Lower>();
            }
            else
            {
                #ifdef EIGEN_USE_MKL_ALL
                mkl::ComputeAAt(Jt, JtJ);
                #else
                if (bDenseJtJ && (Jt.rows() <= DenseJtJMaxRows))
                {
                    DenseLowerAAt<T>(*J, mapping, int(Jt.rows()), JtJ, taskThreadPool);
                }
                else
                {
                    ParallelSparseAAt<T>(Jt, *J, mapping, JtJ, taskThreadPool);
                }
                #endif
            }

            ParallelSparseNegatedProduct<T>(Jtb, Jt, fx, taskThreadPool);
        }

        if (settings.reg > 0)
        {
            if (settings.optimizeForRectangularDenseJacobian)
            {
                JtJDenseFull.diagonal().array() += settings.reg;
            }
            else
            {
                for (int i = 0; i < JtJ.cols(); i++)
                {
                    // only fast if the entry already exists, which is the case whenever the variable is used in the Jacobian (see DiscardEmptyInnerDimensions
                    // above)
                    JtJ.coeffRef(i, i) += settings.reg;
                }
            }
        }

        Vector<T> dx;
        if (settings.optimizeForRectangularDenseJacobian)
        {
            // Dense direct solve of the dense normal equations. JtJDenseFull is symmetric positive
            // (semi-)definite; LDLT handles the semi-definite case robustly.
            // A rank-deficient JtJ (reg == 0) can report NumericalIssue and still give a usable step, so only
            // a non-finite step is fatal (checked below for both solves).
            dx = JtJDenseFull.ldlt().solve(Jtb);
        }
        else
        {
            #ifdef EIGEN_USE_MKL_ALL
            if (jtjPatternChecker.checkAndUpdatePattern(JtJ))
            {
                solver.analyzePattern(JtJ);
            }

            solver.factorize(JtJ);

            if (solver.info() != Eigen::Success)
            {
                CARBON_CRITICAL("Gauss Newton: failed to analyze matrix - singularity?");
            }

            dx = solver.solve(Jtb);
            #else
            dx = solver.Solve(settings.cgIterations, JtJ, Jtb, Eigen::VectorX<T>());
            #endif
        }
        // bit-based: under fast math the stopping and line search comparisons below do not catch a NaN step,
        // which would otherwise reach context.Update unnoticed
        if (!AllFinite(dx))
        {
            CARBON_CRITICAL("Gauss Newton: the JtJ solve gave a non-finite step - singularity?");
        }
        const T normStep = dx.norm();
        const T stepRegCost = normStep * normStep * settings.reg;
        const T predictedReduction = Jtb.dot(dx) - stepRegCost;

        // a way to look at the angle between the update and the gradient descent direction
        // const T angle = acos(Jtb.normalized().dot(dx.normalized())) / T(CARBON_PI) * T(180.0);
        // LOG_VERBOSE("angle: {} ({})", angle, Jtb.normalized().dot(dx.normalized()));

        // LOG_VERBOSE("{}: predicted reduction: {}", iter, predictedReduction);

        if (predictedReduction / residualError < predictionReductionStoppingCriterion)
        {
            // almost no further change in residual possible, so stop the optimization
            return true;
        }

        Vector<T> finalDx;
        if (numTotalVariables > int(dx.size()))
        {
            // remapping - some variables are constant and not optimized
            finalDx = Vector<T>::Zero(numTotalVariables);
            for (int i = 0; i < int(mapping.size()); i++)
            {
                if (mapping[i] >= 0)
                {
                    finalDx[i] = dx[mapping[i]];
                }
            }
        }
        else
        {
            finalDx = dx;
        }
        context.Update(finalDx);

        // based on description in http://sites.science.oregonstate.edu/~gibsonn/optpart2.pdf
        T newResidualError = evaluationFunction(nullptr).Value().squaredNorm() + stepRegCost;
        // LOG_VERBOSE("new residual: {}", newResidualError);
        T actualReduction = residualError - newResidualError;
        // LOG_VERBOSE("{}: actual reduction: {}", iter, actualReduction);

        const T alpha = T(0.25);
        T currStep = T(1.0);
        int lineSearchIter = 0;
        // T armijo = 1.0;

        while (actualReduction < alpha * currStep * predictedReduction && lineSearchIter < settings.maxLineSearchIterations)
        {
            // error has increased or not decreased signficantly
            lineSearchIter++;

            // Options to reduce the error:
            // 1) Armijo rules to reduce the error
            // armijo *= 0.5;
            // const T nextStep = armijo - accumulatedStep;

            // 2) Quadratric interpolation on the residuals to calculate the optimal step
            const T quadraticStep = -(-predictedReduction) / (2 * (newResidualError - residualError - (-predictedReduction)));
            if ((quadraticStep <= 0) || (quadraticStep >= 1.0))
            {
                CARBON_CRITICAL("Gauss Newton: quadratic interpolation has failed.");
            }
            // use quadratic interpolation only if interpoalted value is meaningful and not reducing the steps size too much
            const T nextStep = (quadraticStep > T(0.05)) ? quadraticStep * currStep : T(0.25) * currStep;

            // set and update to always start from the original position or otherwise there may be an accumulation of error
            context.Set(currX);
            context.Update(nextStep * finalDx);

            newResidualError = evaluationFunction(nullptr).Value().squaredNorm() + nextStep * nextStep * stepRegCost;
            T newActualReduction = residualError - newResidualError;
            // LOG_VERBOSE("{}:     new actual reduction: {} (step {}) ({} {} - {})", iter, newActualReduction, nextStep);

            if (newActualReduction < actualReduction)
            {
                // results get worse, so we need to invert the last step and stop
                context.Set(currX);
                context.Update(currStep * finalDx);
                break;
            }
            else
            {
                actualReduction = newActualReduction;
                currStep = nextStep;
            }
        }

        if (actualReduction <= 0)
        {
            if (predictedReduction / residualError > T(10) * predictionReductionStoppingCriterion)
            {
                LOG_VERBOSE("Gauss Newton - last info: {} {} {}", normStep, predictedReduction / residualError, predictionReductionStoppingCriterion);
                LOG_INFO("Gauss Newton, iteration {}: failed to further reduce the error, despite no stopping criterion was hit.", iter);
            }
            return true;
        }
    }

    return true;
}

template <class T>
bool GaussNewtonSolver<T>::Solve(const std::function<Cost<T>(Context<T>*)>& evaluationFunction, Context<T>& context, const Settings& settings) const
{
    const T residualErrorStoppingCriterion = ResidualErrorStoppingCriterion<T>();
    const T predictionReductionStoppingCriterion = PredictionReductionErrorStoppingCriterion<T>();

    #ifdef EIGEN_USE_MKL_ALL
    Eigen::PardisoLDLT<Eigen::SparseMatrix<T, Eigen::RowMajor>> solver;
    #else
    PCG<Eigen::SparseMatrix<T, Eigen::RowMajor>> solver;
    #endif

    PatternCheck<T> jtjPatternChecker;

    for (int iter = 0; iter < settings.iterations; ++iter)
    {
        Cost<T> cost = evaluationFunction(&context);
        if (!cost.HasJacobian())
        {
            CARBON_CRITICAL("cost terms do not contain a Jacobian");
        }
        const Vector<T> fx = cost.Value();
        const T residualError = fx.squaredNorm();

        const Vector<T> currX = context.Value();

        if (residualError < residualErrorStoppingCriterion)
        {
            return true;
        }

        const int numTotalVariables = context.UpdateSize();
        const int numCols = cost.Cols();

        // Jtb = -J^T * f(x) via per-term accumulation
        Vector<T> Jtb = Vector<T>::Zero(numCols);
        cost.AddJtx(Jtb, fx, T(-1));

        Eigen::SparseMatrix<T, Eigen::RowMajor> JtJ;
        if (settings.useDenseJtJAccumulation)
        {
            Eigen::Matrix<T, -1, -1> JtJDense = Eigen::Matrix<T, -1, -1>::Zero(numCols, numCols);
            cost.AddDenseJtJLower(JtJDense, T(1), TaskThreadPool::GlobalInstance(true).get());
            Eigen::Matrix<T, -1, -1, Eigen::RowMajor> JtJFull = JtJDense.template selfadjointView<Eigen::Lower>();
            JtJ = JtJFull.sparseView();
        }
        else
        {
            // Sparse JtJ for large systems (e.g. vertex refinement with thousands of variables)
            std::vector<Eigen::Triplet<T>> triplets;
            cost.AddSparseJtJLower(triplets, T(1));
            SparseMatrix<T> JtJLower(numCols, numCols);
            JtJLower.setFromTriplets(triplets.begin(), triplets.end());
            JtJ = SparseMatrix<T>(JtJLower.template selfadjointView<Eigen::Lower>());
        }

        if (settings.reg > 0)
        {
            for (int i = 0; i < JtJ.cols(); i++)
            {
                JtJ.coeffRef(i, i) += settings.reg;
            }
        }

        #ifdef EIGEN_USE_MKL_ALL
        if (jtjPatternChecker.checkAndUpdatePattern(JtJ))
        {
            solver.analyzePattern(JtJ);
        }

        solver.factorize(JtJ);

        if (solver.info() != Eigen::Success)
        {
            CARBON_CRITICAL("Gauss Newton: failed to analyze matrix - singularity?");
        }

        const Vector<T> dx = solver.solve(Jtb);
        #else
        const Vector<T> dx = solver.Solve(settings.cgIterations, JtJ, Jtb, Eigen::VectorX<T>());
        #endif
        // bit-based: under fast math the stopping and line search comparisons below do not catch a NaN step,
        // which would otherwise reach context.Update unnoticed
        if (!AllFinite(dx))
        {
            CARBON_CRITICAL("Gauss Newton: the JtJ solve gave a non-finite step - singularity?");
        }
        const T normStep = dx.norm();
        const T stepRegCost = normStep * normStep * settings.reg;
        const T predictedReduction = Jtb.dot(dx) - stepRegCost;

        if (predictedReduction / residualError < predictionReductionStoppingCriterion)
        {
            return true;
        }

        Vector<T> finalDx;
        if (numCols < numTotalVariables)
        {
            finalDx = Vector<T>::Zero(numTotalVariables);
            finalDx.head(numCols) = dx;
        }
        else
        {
            finalDx = dx;
        }
        context.Update(finalDx);

        T newResidualError = evaluationFunction(nullptr).Value().squaredNorm() + stepRegCost;
        T actualReduction = residualError - newResidualError;

        const T alpha = T(0.25);
        T currStep = T(1.0);
        int lineSearchIter = 0;

        while (actualReduction < alpha * currStep * predictedReduction && lineSearchIter < settings.maxLineSearchIterations)
        {
            lineSearchIter++;

            const T quadraticStep = -(-predictedReduction) / (2 * (newResidualError - residualError - (-predictedReduction)));
            if ((quadraticStep <= 0) || (quadraticStep >= 1.0))
            {
                CARBON_CRITICAL("Gauss Newton: quadratic interpolation has failed.");
            }
            const T nextStep = (quadraticStep > T(0.05)) ? quadraticStep * currStep : T(0.25) * currStep;

            context.Set(currX);
            context.Update(nextStep * finalDx);

            newResidualError = evaluationFunction(nullptr).Value().squaredNorm() + nextStep * nextStep * stepRegCost;
            T newActualReduction = residualError - newResidualError;

            if (newActualReduction < actualReduction)
            {
                context.Set(currX);
                context.Update(currStep * finalDx);
                break;
            }
            else
            {
                actualReduction = newActualReduction;
                currStep = nextStep;
            }
        }

        if (actualReduction <= 0)
        {
            if (predictedReduction / residualError > T(10) * predictionReductionStoppingCriterion)
            {
                LOG_VERBOSE("Gauss Newton - last info: {} {} {}", normStep, predictedReduction / residualError, predictionReductionStoppingCriterion);
                LOG_INFO("Gauss Newton, iteration {}: failed to further reduce the error, despite no stopping criterion was hit.", iter);
            }
            return true;
        }
    }

    return true;
}

template class GaussNewtonSolver<float>;
template class GaussNewtonSolver<double>;

CARBON_NAMESPACE_END(TITAN_NAMESPACE)
