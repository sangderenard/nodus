// The build sets /openmp everywhere, and Eigen would then split every large
// product over a team of its own under each caller. Threads are the caller's
// to give, as for the built-in product.
#define EIGEN_DONT_PARALLELIZE
// Eigen 3.4's fast F32 square root is wrong at the ends: infinity gives NaN and
// a subnormal gives 0. This picks the processor's own. It also takes F32 sin,
// cos and tanh out of Eigen's array forms, so Near calls their kernels, and
// every square root with AVX-512, so Exact calls that.
#define EIGEN_FAST_MATH 0
#include "common/tensors/abstraction/tensor_math_eigen.h"

#include <Eigen/Core>

#include <cmath>
#include <limits>

namespace nodus::tensors::eigen_math {

#if defined(EIGEN_VECTORIZE_AVX512)
const int kBuiltFor = 512;
#elif defined(EIGEN_VECTORIZE_AVX2)
const int kBuiltFor = 256;
#else
const int kBuiltFor = 0;
#endif

namespace {

using Op = nodus::ops::CanonicalOp;

// Whether pmadd rounds once.
#if defined(EIGEN_VECTORIZE_FMA) || defined(__aarch64__)
constexpr bool kFused = true;
#else
constexpr bool kFused = false;
#endif

// Operations whose answer has one right value, written as Eigen packet
// functors because 3.4's own array forms either leave these to a scalar loop
// (comparisons cast to a float, select, trunc) or leave the NaN rule open
// (max, min) or lose the sign of a zero (floor and ceil without SSE4.1, neg
// with AVX). Each matches canonical_*_value to the bit, a NaN's payload aside.
template <Op O, class S>
struct Exact {
    using result_type = S;
    template <class P>
    P packetOp(const P& a) const {
        using namespace Eigen::internal;
        const P one = pset1<P>(S(1));
        const P huge = pset1<P>(std::numeric_limits<S>::infinity());
        if constexpr (O == Op::ISNAN) return pandnot(one, pcmp_eq(a, a));
        else if constexpr (O == Op::ISINF) return pand(one, pcmp_eq(pabs(a), huge));
        else if constexpr (O == Op::ISFINITE) return pand(one, pcmp_lt(pabs(a), huge));
        else if constexpr (O == Op::LOGICAL_NOT) return pand(one, pcmp_eq(a, pzero(a)));
        else if constexpr (O == Op::SQRT) return psqrt(a);
        else {
            // None of the four roundings changes a sign, except that of a zero it should
            // have kept, so the sign is put back: trunc(-0.3) is -0. ROUND sends a
            // half to the even neighbour: above `whole` there are no fractions, and
            // adding it leaves the processor to round them off below.
            const P whole = pset1<P>(sizeof(S) == 4 ? S(8388608) : S(4503599627370496.0));
            const P magnitude = pabs(a);
            const P sign = pand(a, pset1<P>(S(-0.0)));
            if constexpr (O == Op::NEG) return pxor(a, pset1<P>(S(-0.0)));
            else
            if constexpr (O == Op::FLOOR) return por(pfloor(a), sign);
            else if constexpr (O == Op::CEIL) return por(pceil(a), sign);
            else if constexpr (O == Op::TRUNC) return por(pfloor(magnitude), sign);
            else return por(pselect(pcmp_lt(magnitude, whole), psub(padd(magnitude, whole), whole), magnitude), sign);
        }
    }
    template <class P>
    P packetOp(const P& a, const P& b) const {
        using namespace Eigen::internal;
        const P one = pset1<P>(S(1));
        if constexpr (O == Op::LESS) return pand(one, pcmp_lt(a, b));
        else if constexpr (O == Op::LESS_EQUAL) return pand(one, pcmp_le(a, b));
        else if constexpr (O == Op::GREATER) return pand(one, pcmp_lt(b, a));
        else if constexpr (O == Op::GREATER_EQUAL) return pand(one, pcmp_le(b, a));
        else if constexpr (O == Op::EQUAL) return pand(one, pcmp_eq(a, b));
        else if constexpr (O == Op::NOT_EQUAL) return pandnot(one, pcmp_eq(a, b));
        // A NaN on either side is the answer; of two equal zeros, the right one.
        else if constexpr (O == Op::MAXIMUM) return pselect(pcmp_eq(a, a), pselect(pcmp_lt(b, a), a, b), a);
        else return pselect(pcmp_eq(a, a), pselect(pcmp_lt(a, b), a, b), a);
    }
    // Eigen asks for one element's form too; whole blocks never take it.
    S operator()(const S& a) const { return packetOp(a); }
    S operator()(const S& a, const S& b) const { return packetOp(a, b); }
};

// Eigen's own F32 approximations.
template <Op O>
struct Near {
    using result_type = float;
    template <class P>
    P packetOp(const P& a) const {
        using namespace Eigen::internal;
        if constexpr (O == Op::SIN) return psin(a);
        else if constexpr (O == Op::COS) return pcos(a);
        else return ptanh(a);
    }
    float operator()(const float& a) const { return packetOp(a); }
};

}  // namespace
}  // namespace nodus::tensors::eigen_math

namespace Eigen::internal {
template <nodus::ops::CanonicalOp O>
struct functor_traits<nodus::tensors::eigen_math::Near<O>> {
    enum { Cost = 10 * NumTraits<float>::MulCost, PacketAccess = packet_traits<float>::Vectorizable };
};
template <nodus::ops::CanonicalOp O, class S>
struct functor_traits<nodus::tensors::eigen_math::Exact<O, S>> {
    enum { Cost = 2 * NumTraits<S>::AddCost, PacketAccess = packet_traits<S>::HasCmp };
};
}  // namespace Eigen::internal

namespace nodus::tensors::eigen_math {
namespace {

// Whole blocks of one fixed size, the last one filled up from its own first
// element, so every element goes through the same vector code: exp(x) does not
// depend on where in the tensor x stands. Eigen's own loop over a run of any
// length does the ends one at a time with the C library, which rounds
// differently.
constexpr int kBlock = 16;

template <class S, class F>
void blocks(S* out, const S* left, bool left_many, const S* right, bool right_many,
            uint64_t n, F f) {
    using Block = Eigen::Array<S, kBlock, 1>;
    using In = Eigen::Map<const Block>;
    if (!n) return;
    Block one_left, one_right;
    if (!left_many) one_left.setConstant(*left);
    if (!right_many) one_right.setConstant(*right);
    uint64_t i = 0;
    for (; i + kBlock <= n; i += kBlock)
        Eigen::Map<Block>(out + i) = f(In(left_many ? left + i : one_left.data()),
                                       In(right_many ? right + i : one_right.data()));
    if (const int rest = static_cast<int>(n - i)) {
        if (left_many) for (int e = 0; e < kBlock; ++e) one_left[e] = left[i + (e < rest ? e : 0)];
        if (right_many) for (int e = 0; e < kBlock; ++e) one_right[e] = right[i + (e < rest ? e : 0)];
        const Block last = f(In(one_left.data()), In(one_right.data()));
        for (int e = 0; e < rest; ++e) out[i + e] = last[e];
    }
}

// Eigen's exp and log a vector at a time, and the C library's answer for the
// elements 3.4 gets wrong: its exp stops at the smallest normal answer and may
// reach infinity early, its log stops at the smallest normal operand. The F32
// exp is the one it uses at every width but AVX-512, where its own is up to 4
// steps off and this one 1.
template <Op O, class S, class A>
Eigen::Array<S, kBlock, 1> mended(const A& a) {
    using namespace Eigen::internal;
    using P = typename packet_traits<S>::type;
    constexpr int size = unpacket_traits<P>::size;
    constexpr S edge = sizeof(S) == 4 ? S(87) : S(708);
    Eigen::Array<S, kBlock, 1> out;
    for (int e = 0; e < kBlock; e += size) {
        const P x = ploadu<P>(a.data() + e);
        P good;
        if constexpr (O == Op::EXP) {
            if constexpr (sizeof(S) == 4) pstoreu(out.data() + e, pexp_float(x));
            else pstoreu(out.data() + e, pexp(x));
            good = pcmp_lt(pabs(x), pset1<P>(edge));
        } else {
            pstoreu(out.data() + e, plog(x));
            good = pcmp_le(pset1<P>(std::numeric_limits<S>::min()), x);
        }
        if (predux_any(pandnot(pcmp_eq(pzero(x), pzero(x)), good)))
            for (int k = e; k < e + size; ++k) {
                const S v = a[k];
                if (O == Op::EXP ? !(std::abs(v) < edge) : !(std::numeric_limits<S>::min() <= v))
                    out[k] = O == Op::EXP ? std::exp(v) : std::log(v);
            }
    }
    return out;
}

// python_floordiv, a vector at a time where that is exact. floor(a / b) is the
// quotient or, when a / b rounded up to it, one more; a - q b then comes out
// exact from one fused operation, and its sign tells which. That needs a
// quotient with bits to spare and a finite divisor; the rest, and processors
// that round twice, take the C library's fmod.
template <bool Remainder, class S, class A, class B>
Eigen::Array<S, kBlock, 1> divided(const A& a, const B& b) {
    using namespace Eigen::internal;
    using P = typename packet_traits<S>::type;
    Eigen::Array<S, kBlock, 1> out;
    const auto one_by_one = [&](int from, int to) {
        for (int e = from; e < to; ++e) {
            S r;
            const S q = python_floordiv<S>(a[e], b[e], &r);
            out[e] = Remainder ? r : q;
        }
    };
    if constexpr (!kFused) {
        one_by_one(0, kBlock);
    } else {
        constexpr int size = unpacket_traits<P>::size;
        const P most = pset1<P>(sizeof(S) == 4 ? S(4194304) : S(2251799813685248.0));
        const P huge = pset1<P>(std::numeric_limits<S>::infinity());
        const P sign = pset1<P>(S(-0.0));
        for (int e = 0; e < kBlock; e += size) {
            const P x = ploadu<P>(a.data() + e), y = ploadu<P>(b.data() + e), zero = pzero(x);
            const P ratio = pdiv(x, y);
            P q = pfloor(ratio);
            P r = pmadd(pxor(q, sign), y, x);
            const P over = por(pand(pcmp_lt(r, zero), pcmp_lt(zero, y)), pand(pcmp_lt(zero, r), pcmp_lt(y, zero)));
            r = pselect(over, padd(r, y), r);
            q = pselect(over, psub(q, pset1<P>(S(1))), q);
            if constexpr (Remainder) pstoreu(out.data() + e, pselect(pcmp_eq(r, zero), pand(y, sign), r));
            else pstoreu(out.data() + e, pselect(pcmp_eq(q, zero), pand(ratio, sign), q));
            const P spare = pand(pcmp_lt(pabs(ratio), most), pcmp_lt(pabs(y), huge));
            if (predux_any(pandnot(pcmp_eq(zero, zero), spare))) one_by_one(e, e + size);
        }
    }
    return out;
}

// What Eigen 3.4 has no vector form of: the C library, one element at a time,
// as the built-in loop calls it.
template <class S, class F>
void each(S* out, const S* left, bool left_many, const S* right, bool right_many,
          uint64_t n, F f) {
    for (uint64_t i = 0; i < n; ++i) out[i] = f(left[left_many ? i : 0], right[right_many ? i : 0]);
}

template <class S>
bool run(Op op, S* out, const S* left, bool lm, const S* right, bool rm, uint64_t n) {
    constexpr bool f32 = sizeof(S) == 4;
    // Eigen's F64 exp and log take longer than the C library's at two values a
    // vector (3.2 and 3.8 ns an element against 2.9 and 3.2), and less at more.
    constexpr bool wide = f32 || Eigen::internal::packet_traits<S>::size >= 4;
    if (!right) { right = left; rm = lm; }
#define BLOCKS(expr) blocks(out, left, lm, right, rm, n, [](const auto& a, const auto& b) { (void)b; return expr; }); return true
#define EACH(expr) each(out, left, lm, right, rm, n, [](S a, S b) { (void)b; return static_cast<S>(expr); }); return true
    switch (op) {
        case Op::ADD: BLOCKS(a + b);
        case Op::SUB: BLOCKS(a - b);
        case Op::MUL: BLOCKS(a * b);
        case Op::TRUEDIV: BLOCKS(a / b);
        case Op::MOD: BLOCKS((divided<true, S>(a, b)));
        case Op::FLOORDIV: BLOCKS((divided<false, S>(a, b)));
        case Op::LESS: BLOCKS(a.binaryExpr(b, Exact<Op::LESS, S>{}));
        case Op::LESS_EQUAL: BLOCKS(a.binaryExpr(b, Exact<Op::LESS_EQUAL, S>{}));
        case Op::GREATER: BLOCKS(a.binaryExpr(b, Exact<Op::GREATER, S>{}));
        case Op::GREATER_EQUAL: BLOCKS(a.binaryExpr(b, Exact<Op::GREATER_EQUAL, S>{}));
        case Op::EQUAL: BLOCKS(a.binaryExpr(b, Exact<Op::EQUAL, S>{}));
        case Op::NOT_EQUAL: BLOCKS(a.binaryExpr(b, Exact<Op::NOT_EQUAL, S>{}));
        case Op::MAXIMUM: BLOCKS(a.binaryExpr(b, Exact<Op::MAXIMUM, S>{}));
        case Op::MINIMUM: BLOCKS(a.binaryExpr(b, Exact<Op::MINIMUM, S>{}));
        case Op::SQRT: BLOCKS(a.unaryExpr(Exact<Op::SQRT, S>{}));
        case Op::NEG: BLOCKS(a.unaryExpr(Exact<Op::NEG, S>{}));
        case Op::ABS: BLOCKS(a.abs());
        case Op::FLOOR: BLOCKS(a.unaryExpr(Exact<Op::FLOOR, S>{}));
        case Op::CEIL: BLOCKS(a.unaryExpr(Exact<Op::CEIL, S>{}));
        case Op::ROUND: BLOCKS(a.unaryExpr(Exact<Op::ROUND, S>{}));
        case Op::TRUNC: BLOCKS(a.unaryExpr(Exact<Op::TRUNC, S>{}));
        case Op::ISFINITE: BLOCKS(a.unaryExpr(Exact<Op::ISFINITE, S>{}));
        case Op::ISNAN: BLOCKS(a.unaryExpr(Exact<Op::ISNAN, S>{}));
        case Op::ISINF: BLOCKS(a.unaryExpr(Exact<Op::ISINF, S>{}));
        case Op::LOGICAL_NOT: BLOCKS(a.unaryExpr(Exact<Op::LOGICAL_NOT, S>{}));
        // Approximations of Eigen's own, which round differently from the C library.
        case Op::EXP: if constexpr (wide) { BLOCKS((mended<Op::EXP, S>(a))); } else { EACH(std::exp(a)); }
        case Op::LOG: if constexpr (wide) { BLOCKS((mended<Op::LOG, S>(a))); } else { EACH(std::log(a)); }
        case Op::SIN: if constexpr (f32) { BLOCKS(a.unaryExpr(Near<Op::SIN>{})); } else { EACH(std::sin(a)); }
        case Op::COS: if constexpr (f32) { BLOCKS(a.unaryExpr(Near<Op::COS>{})); } else { EACH(std::cos(a)); }
        case Op::TANH: if constexpr (f32) { BLOCKS(a.unaryExpr(Near<Op::TANH>{})); } else { EACH(std::tanh(a)); }
        // Eigen 3.4's vector pow takes longer than the C library's (6.5 ns an
        // element in F32 against 4.8), and in F64 is up to 122 steps off.
        case Op::POW: EACH(std::pow(a, b));
        case Op::TAN: EACH(std::tan(a));
        case Op::ASIN: EACH(std::asin(a));
        case Op::ACOS: EACH(std::acos(a));
        case Op::ATAN: EACH(std::atan(a));
        case Op::SINH: EACH(std::sinh(a));
        case Op::COSH: EACH(std::cosh(a));
        case Op::ASINH: EACH(std::asinh(a));
        case Op::ACOSH: EACH(std::acosh(a));
        case Op::ATANH: EACH(std::atanh(a));
        default: return false;
    }
#undef BLOCKS
#undef EACH
}

template <class S>
void product(MatrixAt<const S> a, MatrixAt<const S> b, MatrixAt<S> c,
             int64_t begin, int64_t end, int64_t n, int64_t k) {
    using Matrix = Eigen::Matrix<S, Eigen::Dynamic, Eigen::Dynamic, Eigen::RowMajor>;
    using Step = Eigen::Stride<Eigen::Dynamic, Eigen::Dynamic>;
    const int64_t rows = end - begin;
    if (rows <= 0 || k <= 0) return;
    // Eigen's product wants neighbouring columns; a view that has none is
    // copied to a matrix that does.
    const auto packed = [](const S* data, int64_t r, int64_t s, int64_t row_step, int64_t column_step, Matrix& own) {
        if (column_step != 1 && s > 1) {
            own = Eigen::Map<const Matrix, 0, Step>(data, r, s, Step(row_step, column_step));
            return Eigen::Map<const Matrix, 0, Eigen::OuterStride<>>(own.data(), r, s, Eigen::OuterStride<>(s));
        }
        return Eigen::Map<const Matrix, 0, Eigen::OuterStride<>>(data, r, s, Eigen::OuterStride<>(row_step));
    };
    Matrix own_a, own_b;
    const auto left = packed(a.data + begin * a.row_step, rows, n, a.row_step, a.column_step, own_a);
    const auto right = packed(b.data, n, k, b.row_step, b.column_step, own_b);
    S* const to = c.data + begin * c.row_step;
    if (c.column_step == 1 || k == 1) {
        Eigen::Map<Matrix, 0, Eigen::OuterStride<>> out(to, rows, k, Eigen::OuterStride<>(c.row_step));
        // Eigen's blocked product first copies all of B into blocks on the
        // heap. A few rows do not earn that back: 3 rows by 512x257 took 41 us,
        // one row at a time 17; they meet at about 12 rows.
        if (rows <= 8) for (int64_t r = 0; r < rows; ++r) out.row(r).noalias() = left.row(r) * right;
        else out.noalias() = left * right;
    } else
        Eigen::Map<Matrix, 0, Step>(to, rows, k, Step(c.row_step, c.column_step)) = Matrix(left * right);
}

}  // namespace

bool elementwise_run(Op op, float* out, const float* left, bool left_many,
                     const float* right, bool right_many, uint64_t n) {
    return run(op, out, left, left_many, right, right_many, n);
}
bool elementwise_run(Op op, double* out, const double* left, bool left_many,
                     const double* right, bool right_many, uint64_t n) {
    return run(op, out, left, left_many, right, right_many, n);
}
bool has(Op op) {
    return run<float>(op, nullptr, nullptr, true, nullptr, true, 0);
}
void matmul_rows(MatrixAt<const float> a, MatrixAt<const float> b, MatrixAt<float> c,
                 int64_t begin, int64_t end, int64_t n, int64_t k) {
    product(a, b, c, begin, end, n, k);
}
void matmul_rows(MatrixAt<const double> a, MatrixAt<const double> b, MatrixAt<double> c,
                 int64_t begin, int64_t end, int64_t n, int64_t k) {
    product(a, b, c, begin, end, n, k);
}

}  // namespace nodus::tensors::eigen_math
