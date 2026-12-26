#pragma once
// The Eigen lane's kernels: what an elementwise plan's inner run and a matrix
// product's rows do on TensorMathEngine::Eigen, the default. They see only
// pointers and extents. Handles, shapes, strides, broadcasts and refusals stay
// in tensor_math.cpp, one copy for both engines. F32 and F64 only.

#include "canonical_ops.h"

#include <cmath>
#include <cstdint>

namespace nodus::tensors {

// AbstractTensor's floor division and remainder, which are NumPy's: the
// remainder is exact and has the divisor's sign (1.0 mod 0.1 is
// 0.09999999999999995, 1 mod infinity is 1), and the quotient goes with it.
// static: the kernels' file is built for a newer processor than its neighbour,
// so neither may be given the other's copy.
template <class S>
static S python_floordiv(S a, S b, S* remainder) {
    S r = std::fmod(a, b);
    if (b == S(0)) { *remainder = r; return a / b; }
    S q = (a - r) / b;
    if (r != S(0)) {
        if ((b < S(0)) != (r < S(0))) { r += b; q -= S(1); }
    } else {
        r = std::copysign(S(0), b);
    }
    *remainder = r;
    if (q == S(0)) return std::copysign(S(0), a / b);
    const S whole = std::floor(q);
    return q - whole > S(0.5) ? whole + S(1) : whole;
}

}  // namespace nodus::tensors

namespace nodus::tensors::eigen_math {

// The vector bits these kernels were built for, as cpu_vector_level() counts
// them. Read it before calling any: a processor with less cannot run them.
extern const int kBuiltFor;

// out[i] = op(left[i], right[i]) for n elements; an operand that is not "many"
// is one value repeated. A unary operation reads left. False: not an operation
// this lane has.
bool elementwise_run(nodus::ops::CanonicalOp op, float* out,
                     const float* left, bool left_many,
                     const float* right, bool right_many, uint64_t n);
bool elementwise_run(nodus::ops::CanonicalOp op, double* out,
                     const double* left, bool left_many,
                     const double* right, bool right_many, uint64_t n);

// Whether elementwise_run has the operation.
bool has(nodus::ops::CanonicalOp op);

// A row-major matrix by its element strides.
template <class Scalar>
struct MatrixAt {
    Scalar* data = nullptr;
    int64_t row_step = 0;
    int64_t column_step = 0;
};

// Rows [begin, end) of C = A B, A having n columns and C having k. C must not
// overlap A or B.
void matmul_rows(MatrixAt<const float> a, MatrixAt<const float> b, MatrixAt<float> c,
                 int64_t begin, int64_t end, int64_t n, int64_t k);
void matmul_rows(MatrixAt<const double> a, MatrixAt<const double> b, MatrixAt<double> c,
                 int64_t begin, int64_t end, int64_t n, int64_t k);

}  // namespace nodus::tensors::eigen_math
