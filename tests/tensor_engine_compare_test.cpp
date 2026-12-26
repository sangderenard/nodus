// The Eigen lane against the built-in math, through the C calls a row makes:
// every operation the built-in one answers, over broadcasts, views, infinities,
// NaNs, subnormals and empty tensors, in F32 and F64; the matrix product; what
// both or only the Eigen lane refuse; Python's own answers where C's differ;
// and which engine the calls that name none run.
//
// An operation with one right answer must give the same bits (any NaN equals
// any NaN). The approximated ones may round differently, by no more than the
// bounds in kLoose, and must agree on what is NaN, infinite or neither.
// --survey prints what was found for every operation.
#include "canonical_ops.h"
#include "common/tensors/abstraction/in_memory_backend.h"
#include "common/tensors/abstraction/tensor_abi.h"
#include "common/tensors/abstraction/tensor_index.h"
#include "common/tensors/abstraction/tensor_math.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <limits>
#include <map>
#include <random>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

namespace {

using Shape = std::vector<uint64_t>;
constexpr int kBuiltIn = NODUS_TENSOR_ENGINE_BUILTIN, kEigen = NODUS_TENSOR_ENGINE_EIGEN;
int failures = 0;
bool survey = false;

void check(bool ok, const std::string& what) {
    if (ok) return;
    ++failures;
    if (failures < 60) std::printf("FAIL %s\n", what.c_str());
}

template <class S> constexpr int32_t kType = sizeof(S) == 4 ? NODUS_DTYPE_F32 : NODUS_DTYPE_F64;
size_t count_of(const Shape& s) { size_t n = 1; for (uint64_t d : s) n *= d; return n; }

template <class S>
uint64_t tensor(const Shape& shape, const std::vector<S>& values) {
    const uint64_t t = nodus_tensor_create(kType<S>, static_cast<uint32_t>(shape.size()), shape.data());
    if (!values.empty()) nodus_tensor_write(t, 0, values.data(), values.size() * sizeof(S));
    return t;
}
template <class S>
std::vector<S> read(uint64_t t, size_t n) {
    std::vector<S> v(n);
    if (n) nodus_tensor_read(t, 0, v.data(), n * sizeof(S));
    return v;
}

// Steps between two finite values of one type; both zeros are one step apart.
template <class S>
double steps(S a, S b) {
    using I = std::conditional_t<sizeof(S) == 4, int32_t, int64_t>;
    I x, y;
    std::memcpy(&x, &a, sizeof x);
    std::memcpy(&y, &b, sizeof y);
    const auto place = [](I v) { return v < 0 ? -1.0 - static_cast<double>(v & std::numeric_limits<I>::max()) : static_cast<double>(v); };
    // Doubles near each other first: their difference is exact as integers.
    if ((x < 0) == (y < 0)) return std::fabs(static_cast<double>(x > y ? x - y : y - x));
    return std::fabs(place(x) - place(y));
}

struct Found {
    uint64_t values = 0, different = 0, kind = 0;
    double most = 0, at_a = 0, at_b = 0, built_in = 0, eigen = 0;
    double kind_a = 0, kind_b = 0, kind_built_in = 0, kind_eigen = 0;
};
std::map<std::string, Found> found;

template <class S>
void compare(Found& f, const std::vector<S>& x, const std::vector<S>& y,
             const std::function<std::pair<S, S>(size_t)>& operands) {
    for (size_t i = 0; i < x.size(); ++i) {
        ++f.values;
        if (std::memcmp(&x[i], &y[i], sizeof(S)) == 0 || (std::isnan(x[i]) && std::isnan(y[i]))) continue;
        ++f.different;
        const auto [a, b] = operands(i);
        if (std::isnan(x[i]) != std::isnan(y[i]) || std::isinf(x[i]) != std::isinf(y[i])) {
            if (!f.kind++) { f.kind_a = a; f.kind_b = b; f.kind_built_in = x[i]; f.kind_eigen = y[i]; }
            continue;
        }
        const double d = steps(x[i], y[i]);
        if (d > f.most) { f.most = d; f.at_a = a; f.at_b = b; f.built_in = x[i]; f.eigen = y[i]; }
    }
}

template <class S>
std::vector<S> specials() {
    using L = std::numeric_limits<S>;
    std::vector<S> v{S(0), S(1), S(2), S(3), S(0.5), S(1.5), S(2.5), S(7), S(0.49999997), S(1e-3), S(1e-30), S(1e30), S(88), S(89), S(104),
                     S(709), S(710), S(8388607.5), S(8388609), S(4503599627370497.0), L::min(), L::denorm_min(), L::max(), L::epsilon(),
                     std::nextafter(S(1), S(0)), std::nextafter(S(0.5), S(0)), L::infinity(), L::quiet_NaN()};
    const size_t n = v.size();
    for (size_t i = 0; i < n; ++i) v.push_back(-v[i]);
    return v;
}
template <class S>
std::vector<S> mixed(size_t n, uint32_t seed) {
    std::mt19937_64 r(seed);
    const std::vector<S> special = specials<S>();
    std::vector<S> v(n);
    for (S& x : v) {
        const uint64_t k = r();
        const double u = static_cast<double>(r() >> 11) / 9007199254740992.0 * 2 - 1;
        x = k % 7 == 0 ? special[(k >> 8) % special.size()] : k % 7 < 4 ? S(u) : k % 7 < 6 ? S(u * 50) : S(std::ldexp(u, int((k >> 8) % 120) - 60));
    }
    return v;
}

using nodus::ops::CanonicalOp;
struct Case { Shape a, b, out; };

template <class S>
void elementwise() {
    const std::string type = sizeof(S) == 4 ? "f32 " : "f64 ";
    const std::vector<Case> cases{
        {{3, 257}, {3, 257}, {3, 257}}, {{3, 257}, {257}, {3, 257}},     {{3, 257}, {3, 1}, {3, 257}},
        {{3, 1}, {1, 257}, {3, 257}},   {{1, 1}, {3, 257}, {3, 257}},    {{2, 3, 31}, {3, 1}, {2, 3, 31}},
        {{5, 1, 7}, {4, 1}, {5, 4, 7}}, {{1}, {1}, {1}},                 {{}, {}, {}},
        {{40, 3}, {40, 3}, {40, 3}},    {{0, 5}, {1, 5}, {0, 5}},        {{4, 0}, {4, 1}, {4, 0}},
        {{17}, {17}, {17}},             {{2, 2, 2, 2, 3}, {2, 1, 2, 3}, {2, 2, 2, 2, 3}}};
    // Every special against every special, then many ordinary values.
    const std::vector<S> special = specials<S>();
    std::vector<S> wide_a, wide_b;
    for (S a : special) for (S b : special) { wide_a.push_back(a); wide_b.push_back(b); }
    const std::vector<S> more_a = mixed<S>(200000, 5), more_b = mixed<S>(200000, 6);
    wide_a.insert(wide_a.end(), more_a.begin(), more_a.end());
    wide_b.insert(wide_b.end(), more_b.begin(), more_b.end());
    // Bit patterns from end to end, for the operations of one operand.
    std::vector<S> patterns;
    if constexpr (sizeof(S) == 4) for (uint64_t bits = 0; bits < (uint64_t(1) << 32); bits += 4093) { const uint32_t b = uint32_t(bits); S v; std::memcpy(&v, &b, 4); patterns.push_back(v); }
    else { std::mt19937_64 r(11); for (int i = 0; i < 400000; ++i) { const uint64_t b = r(); S v; std::memcpy(&v, &b, 8); patterns.push_back(v); } }
    patterns.insert(patterns.end(), wide_a.begin(), wide_a.end());

    for (const auto& op : nodus::ops::kOps) {
        if (op.ct_value < 0 || (op.arity != 1 && op.arity != 2)) continue;
        const std::string name = type + std::string(op.name);
        const auto both = [&](const Shape& sa, const std::vector<S>& a, const Shape& sb, const std::vector<S>& b, const Shape& so, bool one) {
            const uint64_t ta = tensor(sa, a), tb = tensor(sb, b);
            const size_t n = count_of(so);
            const uint64_t x = tensor(so, std::vector<S>(n, S(77))), y = tensor(so, std::vector<S>(n, S(77)));
            const int rx = one ? nodus_tensor_unary_on(kBuiltIn, op.canonical_id, ta, x) : nodus_tensor_binary_on(kBuiltIn, op.canonical_id, ta, tb, x);
            const int ry = one ? nodus_tensor_unary_on(kEigen, op.canonical_id, ta, y) : nodus_tensor_binary_on(kEigen, op.canonical_id, ta, tb, y);
            check(rx == ry, name + ": one engine refuses what the other answers");
            const bool flat = a.size() == n && (one || b.size() == n);
            compare<S>(found[name], read<S>(x, n), read<S>(y, n), [&](size_t i) { return flat ? std::pair<S, S>(a[i], one ? S(0) : b[i]) : std::pair<S, S>(S(NAN), S(NAN)); });
            for (uint64_t t : {ta, tb, x, y}) nodus_tensor_destroy(t);
            return ry == NODUS_OK;
        };
        bool answered = false;
        uint32_t seed = 1;
        for (const Case& c : cases)
            answered = op.arity == 1 ? both(c.out, mixed<S>(count_of(c.out), seed++), {1}, {S(0)}, c.out, true)
                                     : both(c.a, mixed<S>(count_of(c.a), seed), c.b, mixed<S>(count_of(c.b), seed + 99), c.out, false), ++seed;
        if (!answered) { found.erase(name); if (survey) std::printf("%-20s refused by both\n", name.c_str()); continue; }
        if (op.arity == 1) both({patterns.size()}, patterns, {1}, {S(0)}, {patterns.size()}, true);
        else {
            both({wide_a.size()}, wide_a, {wide_b.size()}, wide_b, {wide_a.size()}, false);
            // One number for an operand, on either side of it.
            for (double scalar : {3.0, -0.5, 0.0, std::numeric_limits<double>::infinity(), std::nan("")}) for (int on_left : {0, 1}) {
                const uint64_t ta = tensor<S>({3, 257}, mixed<S>(771, 21)), x = tensor<S>({3, 257}, {}), y = tensor<S>({3, 257}, {});
                check(nodus_tensor_scalar_on(kBuiltIn, op.canonical_id, ta, scalar, on_left, x) == NODUS_OK && nodus_tensor_scalar_on(kEigen, op.canonical_id, ta, scalar, on_left, y) == NODUS_OK, name + " with a number");
                const std::vector<S> a = read<S>(ta, 771);
                compare<S>(found[name], read<S>(x, 771), read<S>(y, 771), [&](size_t i) { return on_left ? std::pair<S, S>(S(scalar), a[i]) : std::pair<S, S>(a[i], S(scalar)); });
                for (uint64_t t : {ta, x, y}) nodus_tensor_destroy(t);
            }
        }
        // The answer for one value does not depend on where it stands, and an
        // output may be the operand itself.
        {
            const std::vector<S> a(83, S(0.7371)), b(83, S(1.319));
            const uint64_t ta = tensor<S>({83}, a), tb = tensor<S>({83}, b);
            check((op.arity == 1 ? nodus_tensor_unary_on(kEigen, op.canonical_id, ta, ta) : nodus_tensor_binary_on(kEigen, op.canonical_id, ta, tb, ta)) == NODUS_OK, name + " in place");
            const std::vector<S> v = read<S>(ta, 83);
            bool same = true;
            for (const S& e : v) same = same && std::memcmp(&e, &v[0], sizeof(S)) == 0;
            check(same, name + ": one value, two answers");
            for (uint64_t t : {ta, tb}) nodus_tensor_destroy(t);
        }
    }
}

// A view of every step-th element of the last dimension.
uint64_t every(uint64_t t, uint32_t rows, uint32_t first, uint32_t last, uint32_t step) {
    using namespace nodus::tensors;
    TensorIndexSpec index;
    index.dims.push_back(TensorSlice{0, rows, 1, false});
    index.dims.push_back(TensorSlice{first, last, step, false});
    AbstractTensorHandle view{};
    TensorDesc desc{};
    in_memory_backend_singleton().get_item(AbstractTensorHandle{t}, index, &view, &desc);
    return view.id;
}

template <class S>
void views() {
    const std::string type = sizeof(S) == 4 ? "f32 " : "f64 ";
    const uint64_t whole = tensor<S>({5, 1400}, mixed<S>(7000, 3));
    const uint64_t a = every(whole, 5, 0, 1400, 2), b = every(whole, 5, 1, 1400, 2);
    NodusTensorDesc d{};
    check(a && b && nodus_tensor_describe(a, &d) == NODUS_OK && d.rank == 2 && d.shape[1] == 700 && d.strides[1] == 2, type + "a view with steps");
    for (const char* name : {"add", "mod", "maximum", "sqrt", "isnan"}) {
        const auto* op = nodus::ops::find_op(name);
        const uint64_t x = tensor<S>({5, 700}, {}), y = tensor<S>({5, 700}, {});
        const auto call = [&](int engine, uint64_t o) { return op->arity == 1 ? nodus_tensor_unary_on(engine, op->canonical_id, a, o) : nodus_tensor_binary_on(engine, op->canonical_id, a, b, o); };
        check(call(kBuiltIn, x) == NODUS_OK && call(kEigen, y) == NODUS_OK, type + name + " of views");
        Found f;
        compare<S>(f, read<S>(x, 3500), read<S>(y, 3500), [](size_t) { return std::pair<S, S>(S(0), S(0)); });
        check(f.different == 0, type + name + " of views differs");
        // Into a view: the elements between are left alone.
        const uint64_t target = tensor<S>({5, 1400}, std::vector<S>(7000, S(5))), into = every(target, 5, 0, 1400, 2);
        check(call(kEigen, into) == NODUS_OK, type + name + " into a view");
        const std::vector<S> whole_target = read<S>(target, 7000), dense = read<S>(y, 3500);
        bool ok = true;
        for (size_t i = 0; i < 3500; ++i) ok = ok && whole_target[2 * i + 1] == S(5) && (std::memcmp(&whole_target[2 * i], &dense[i], sizeof(S)) == 0 || std::isnan(dense[i]));
        check(ok, type + name + " into a view: wrong elements");
        for (uint64_t t : {into, target, x, y}) nodus_tensor_destroy(t);
    }
    for (uint64_t t : {a, b, whole}) nodus_tensor_destroy(t);
}

template <class S>
void products() {
    const std::string type = sizeof(S) == 4 ? "f32 " : "f64 ";
    double worst = 0;
    uint64_t values = 0, different = 0;
    const auto uniform = [](size_t n, uint32_t seed) { std::mt19937 r(seed); std::vector<S> v(n); for (S& x : v) x = S(double(r()) / 4294967296.0 - 0.5); return v; };
    for (const Shape& s : std::vector<Shape>{{1, 1, 1}, {4, 4, 4}, {3, 3, 257}, {1, 3, 257}, {257, 3, 1}, {1, 300, 1}, {7, 5, 1}, {3, 512, 257}, {64, 64, 64}, {33, 65, 129}, {130, 110, 90}, {0, 4, 5}, {3, 0, 4}, {3, 4, 0}}) {
        const uint64_t m = s[0], n = s[1], k = s[2];
        const std::vector<S> av = uniform(m * n, 1), bv = uniform(n * k, 2);
        const uint64_t a = tensor<S>({m, n}, av), b = tensor<S>({n, k}, bv), x = tensor<S>({m, k}, std::vector<S>(m * k, S(9))), y = tensor<S>({m, k}, std::vector<S>(m * k, S(9)));
        const std::string name = type + "product " + std::to_string(m) + "x" + std::to_string(n) + "x" + std::to_string(k);
        const int rx = nodus_tensor_matmul_on(kBuiltIn, a, b, x), ry = nodus_tensor_matmul_on(kEigen, a, b, y);
        check(rx == NODUS_OK && ry == NODUS_OK, name + " refused: " + std::to_string(rx) + " " + std::to_string(ry));
        const std::vector<S> xv = read<S>(x, m * k), yv = read<S>(y, m * k);
        for (uint64_t r = 0; r < m; ++r) for (uint64_t c = 0; c < k; ++c) {
            // Against the sizes of the terms added: what either order may lose.
            double sizes = 0;
            for (uint64_t i = 0; i < n; ++i) sizes += std::fabs(double(av[r * n + i]) * double(bv[i * k + c]));
            const double off = std::fabs(double(xv[r * k + c]) - double(yv[r * k + c]));
            ++values;
            different += std::memcmp(&xv[r * k + c], &yv[r * k + c], sizeof(S)) != 0;
            if (sizes > 0) worst = std::max(worst, off / (sizes * std::numeric_limits<S>::epsilon()));
            check(off <= sizes * std::numeric_limits<S>::epsilon() * (double(n) + 2), name + " is off");
        }
        for (uint64_t t : {a, b, x, y}) nodus_tensor_destroy(t);
    }
    // Infinities and NaNs land in the same places, whichever kernel runs.
    for (const Shape& s : std::vector<Shape>{{4, 4, 4}, {9, 31, 40}, {64, 64, 64}}) {
        std::vector<S> av = uniform(s[0] * s[1], 3), bv = uniform(s[1] * s[2], 4);
        const S inf = std::numeric_limits<S>::infinity();
        av[1] = inf; av[s[1] + 2] = S(NAN); av[2 * s[1]] = S(0); bv[2] = -inf; bv[s[2] + 1] = inf; bv[s[2] + 3] = S(0);
        const uint64_t a = tensor<S>({s[0], s[1]}, av), b = tensor<S>({s[1], s[2]}, bv), x = tensor<S>({s[0], s[2]}, {}), y = tensor<S>({s[0], s[2]}, {});
        nodus_tensor_matmul_on(kBuiltIn, a, b, x);
        nodus_tensor_matmul_on(kEigen, a, b, y);
        const std::vector<S> xv = read<S>(x, s[0] * s[2]), yv = read<S>(y, s[0] * s[2]);
        bool same = true;
        for (size_t i = 0; i < xv.size(); ++i) same = same && std::isnan(xv[i]) == std::isnan(yv[i]) && (!std::isinf(xv[i]) || xv[i] == yv[i]) && std::isinf(xv[i]) == std::isinf(yv[i]);
        check(same, type + "product with infinities and NaNs");
        for (uint64_t t : {a, b, x, y}) nodus_tensor_destroy(t);
    }
    // Operands with steps, an output with steps, and an output that is an operand.
    {
        const uint64_t whole = tensor<S>({24, 48}, uniform(24 * 48, 8)), a = every(whole, 24, 0, 48, 2), out = tensor<S>({24, 24}, {}), dense = tensor<S>({24, 24}, {}), plain = tensor<S>({24, 24}, {});
        const std::vector<S> w = read<S>(whole, 24 * 48);
        std::vector<S> packed(24 * 24);
        for (size_t i = 0; i < packed.size(); ++i) packed[i] = w[2 * i];
        nodus_tensor_write(dense, 0, packed.data(), packed.size() * sizeof(S));
        check(nodus_tensor_matmul_on(kEigen, a, a, out) == NODUS_OK && nodus_tensor_matmul_on(kEigen, dense, dense, plain) == NODUS_OK, type + "product of views");
        const std::vector<S> want = read<S>(plain, 576);
        check(read<S>(out, 576) == want, type + "product of views differs from the same values packed");
        const uint64_t target = tensor<S>({24, 48}, std::vector<S>(24 * 48, S(5))), into = every(target, 24, 0, 48, 2);
        check(nodus_tensor_matmul_on(kEigen, dense, dense, into) == NODUS_OK, type + "product into a view");
        const std::vector<S> t = read<S>(target, 24 * 48);
        bool ok = true;
        for (size_t i = 0; i < 576; ++i) ok = ok && t[2 * i] == want[i] && t[2 * i + 1] == S(5);
        check(ok, type + "product into a view: wrong elements");
        check(nodus_tensor_matmul_on(kEigen, dense, dense, dense) == NODUS_OK && read<S>(dense, 576) == want, type + "product into its own operand");
        for (uint64_t h : {a, into, whole, out, dense, plain, target}) nodus_tensor_destroy(h);
    }
    if (survey) std::printf("%sproduct             %9llu values, %9llu differ, at most %.2f epsilon of the terms' sizes\n", type.c_str(), (unsigned long long)values, (unsigned long long)different, worst);
}

void refusals() {
    const auto make = [](int32_t type, const Shape& s) { return nodus_tensor_create(type, static_cast<uint32_t>(s.size()), s.data()); };
    const int32_t add = static_cast<int32_t>(CanonicalOp::ADD), root = static_cast<int32_t>(CanonicalOp::SQRT), dot = static_cast<int32_t>(CanonicalOp::MATMUL);
    const uint64_t f = make(NODUS_DTYPE_F32, {3, 4}), g = make(NODUS_DTYPE_F32, {3, 4}), odd = make(NODUS_DTYPE_F32, {3, 5}), small = make(NODUS_DTYPE_F32, {3, 1}),
                   flat = make(NODUS_DTYPE_F32, {12}), d = make(NODUS_DTYPE_F64, {3, 4}), i = make(NODUS_DTYPE_I32, {3, 4}), across = make(NODUS_DTYPE_F32, {4, 3}), square = make(NODUS_DTYPE_F32, {3, 3}), integers = make(NODUS_DTYPE_I32, {3, 3}), sideways = make(NODUS_DTYPE_I32, {4, 3});
    for (int engine : {kBuiltIn, kEigen}) {
        const std::string e = engine == kEigen ? "eigen " : "built-in ";
        check(nodus_tensor_binary_on(engine, add, f, odd, g) != NODUS_OK, e + "adds shapes that do not broadcast");
        check(nodus_tensor_binary_on(engine, add, f, g, small) != NODUS_OK, e + "adds into a smaller output");
        check(nodus_tensor_binary_on(engine, add, small, f, small) != NODUS_OK, e + "broadcasts into the smaller operand");
        check(nodus_tensor_binary_on(engine, add, f, d, g) != NODUS_OK, e + "adds two types");
        check(nodus_tensor_binary_on(engine, root, f, g, g) != NODUS_OK, e + "takes a root of two tensors");
        check(nodus_tensor_unary_on(engine, add, f, g) != NODUS_OK, e + "adds one tensor");
        check(nodus_tensor_binary_on(engine, dot, f, g, g) != NODUS_OK, e + "takes a product for an elementwise call");
        check(nodus_tensor_binary_on(engine, add, f, 0, g) != NODUS_OK, e + "adds nothing");
        check(nodus_tensor_matmul_on(engine, f, g, square) == NODUS_ERR_INVALID_ARG, e + "multiplies extents that do not meet");
        check(nodus_tensor_matmul_on(engine, f, flat, square) == NODUS_ERR_INVALID_ARG, e + "multiplies a rank 1 tensor");
        check(nodus_tensor_matmul_on(engine, f, across, f) == NODUS_ERR_INVALID_ARG, e + "multiplies into another shape");
        check(nodus_tensor_matmul_on(engine, i, sideways, integers) == NODUS_ERR_UNSUPPORTED, e + "multiplies integers");
    }
    check(nodus_tensor_binary_on(kEigen, add, i, i, i) == NODUS_ERR_UNSUPPORTED, "eigen adds integers");
    const uint64_t row = make(NODUS_DTYPE_F32, {1, 12});
    for (int engine : {kBuiltIn, kEigen}) {
        const std::string e = engine == kEigen ? "eigen " : "built-in ";
        check(nodus_tensor_unary_on(engine, root, f, small) == NODUS_ERR_UNSUPPORTED, e + "takes roots into a smaller output");
        check(nodus_tensor_unary_on(engine, root, f, flat) == NODUS_ERR_UNSUPPORTED, e + "takes roots into another shape");
        check(nodus_tensor_scalar_on(engine, add, f, 1.0, 0, odd) == NODUS_ERR_UNSUPPORTED, e + "adds a number into another shape");
        check(nodus_tensor_unary_on(engine, root, row, flat) == NODUS_OK, e + "leaves out a leading one");
    }
    const uint64_t whole = make(NODUS_DTYPE_F32, {3, 8}), stepped = every(whole, 3, 0, 8, 2);
    check(nodus_tensor_matmul_on(kBuiltIn, stepped, across, square) == NODUS_ERR_INVALID_ARG, "built-in multiplies a view with steps");
    check(nodus_tensor_matmul(stepped, across, square) == NODUS_OK, "the default does not multiply a view with steps");
    for (uint64_t t : {row, stepped, whole}) nodus_tensor_destroy(t);
    for (int engine : {-1, 2}) check(nodus_tensor_binary_on(engine, add, f, g, g) == NODUS_ERR_INVALID_ARG && nodus_tensor_matmul_on(engine, f, across, square) == NODUS_ERR_INVALID_ARG, "an engine nobody has");
    for (uint64_t t : {f, g, odd, small, flat, d, i, across, square, integers, sideways}) nodus_tensor_destroy(t);
}

// What Python's AbstractTensor answers (its NumPy backend, 2026-12-25), where a
// C library's first choice is another.
template <class S>
void python() {
    const std::string type = sizeof(S) == 4 ? "f32 " : "f64 ";
    const double inf = std::numeric_limits<double>::infinity(), nan = std::nan("");
    struct One { const char* op; double a, b, want; };
    std::vector<One> cases{
        {"round", 0.5, 0, 0}, {"round", 1.5, 0, 2}, {"round", 2.5, 0, 2}, {"round", -0.5, 0, -0.0}, {"round", -1.5, 0, -2}, {"round", -2.5, 0, -2},
        {"maximum", nan, 1, nan}, {"maximum", 1, nan, nan}, {"minimum", nan, 1, nan}, {"minimum", 1, nan, nan},
        {"maximum", 0.0, -0.0, -0.0}, {"maximum", -0.0, 0.0, 0.0}, {"minimum", 0.0, -0.0, -0.0}, {"minimum", -0.0, 0.0, 0.0},
        {"mod", -7, 2, 1}, {"mod", 7, -2, -1}, {"mod", 1, inf, 1}, {"mod", -1, inf, inf}, {"mod", 1, -inf, -inf}, {"mod", -1, -inf, -1},
        {"mod", 5.5, 0, nan}, {"mod", -0.0, 2, 0.0}, {"mod", 4, -2, -0.0}, {"mod", -4, 2, 0.0}, {"mod", inf, 2, nan},
        {"floordiv", -7, 2, -4}, {"floordiv", 7, -2, -4}, {"floordiv", 1, inf, 0}, {"floordiv", -1, inf, -1}, {"floordiv", -1, -inf, 0},
        {"floordiv", 5.5, 0, inf}, {"floordiv", -0.0, 2, -0.0}, {"floordiv", inf, 2, nan}};
    if (sizeof(S) == 8) for (const One& c : {One{"mod", 1, 0.1, 0.09999999999999995}, One{"floordiv", 1, 0.1, 9}, One{"mod", 5.9, 0.1, 2.7755575615628914e-17}, One{"floordiv", 5.9, 0.1, 59}, One{"mod", 1e300, 3, 0}, One{"floordiv", 1e300, 3, 3.3333333333333335e299}}) cases.push_back(c);
    for (const One& c : cases) for (int engine : {kBuiltIn, kEigen}) {
        const auto* op = nodus::ops::find_op(c.op);
        const uint64_t a = tensor<S>({5}, std::vector<S>(5, S(c.a))), b = tensor<S>({5}, std::vector<S>(5, S(c.b))), o = tensor<S>({5}, {});
        const int rc = op->arity == 1 ? nodus_tensor_unary_on(engine, op->canonical_id, a, o) : nodus_tensor_binary_on(engine, op->canonical_id, a, b, o);
        const S want = S(c.want);
        bool same = rc == NODUS_OK;
        for (const S& v : read<S>(o, 5)) same = same && (std::isnan(want) ? std::isnan(v) : std::memcmp(&v, &want, sizeof(S)) == 0);
        check(same, type + (engine == kEigen ? "eigen " : "built-in ") + c.op + " " + std::to_string(c.a) + " " + std::to_string(c.b) + " is not Python's");
        for (uint64_t t : {a, b, o}) nodus_tensor_destroy(t);
    }
}

// A call that names no engine runs Eigen for F32 and F64 and the built-in math
// for the integers.
template <class S>
void defaults() {
    const int32_t e = static_cast<int32_t>(CanonicalOp::EXP), p = static_cast<int32_t>(CanonicalOp::POW);
    const uint64_t a = tensor<S>({40, 40}, mixed<S>(1600, 31)), b = tensor<S>({40, 40}, mixed<S>(1600, 32)), x = tensor<S>({40, 40}, {}), y = tensor<S>({40, 40}, {});
    const auto same = [&](int first, int second, const char* what) {
        const std::vector<S> u = read<S>(x, 1600), v = read<S>(y, 1600);
        check(first == NODUS_OK && second == NODUS_OK && std::memcmp(u.data(), v.data(), 1600 * sizeof(S)) == 0, std::string("the default is not Eigen: ") + what);
    };
    same(nodus_tensor_unary(e, a, x), nodus_tensor_unary_on(kEigen, e, a, y), "exp");
    same(nodus_tensor_binary(p, a, b, x), nodus_tensor_binary_on(kEigen, p, a, b, y), "pow");
    same(nodus_tensor_scalar(p, a, 1.7, 0, x), nodus_tensor_scalar_on(kEigen, p, a, 1.7, 0, y), "pow by a number");
    same(nodus_tensor_matmul(a, b, x), nodus_tensor_matmul_on(kEigen, a, b, y), "matmul");
    for (uint64_t t : {a, b, x, y}) nodus_tensor_destroy(t);
}
void integers() {
    const uint64_t shape[1] = {5};
    const int32_t a[5] = {-7, 7, 5, 0, 2147483647}, b[5] = {2, -2, 0, 3, 1}, want[5] = {1, -1, 0, 0, 0};
    const uint64_t x = nodus_tensor_create(NODUS_DTYPE_I32, 1, shape), y = nodus_tensor_create(NODUS_DTYPE_I32, 1, shape);
    nodus_tensor_write(x, 0, a, sizeof a);
    nodus_tensor_write(y, 0, b, sizeof b);
    int32_t got[5] = {};
    check(nodus_tensor_binary(static_cast<int32_t>(CanonicalOp::MOD), x, y, x) == NODUS_OK, "the default refuses integers");
    nodus_tensor_read(x, 0, got, sizeof got);
    check(std::memcmp(got, want, sizeof want) == 0, "integer mod");
    for (uint64_t t : {x, y}) nodus_tensor_destroy(t);
}

}  // namespace

int main(int argc, char** argv) {
    survey = argc > 1 && std::string(argv[1]) == "--survey";
    if (nodus::tensors::tensor_math_default_engine(nodus::tensors::TensorDType::F32) != nodus::tensors::TensorMathEngine::Eigen) {
        std::printf("tensor engine compare: Eigen's kernels were built for a newer processor than this one; the built-in math stands in\n");
        return 0;
    }
    python<float>();
    python<double>();
    defaults<float>();
    defaults<double>();
    integers();
    elementwise<float>();
    elementwise<double>();
    views<float>();
    views<double>();
    products<float>();
    products<double>();
    refusals();

    // Operation -> the most steps the two may be apart; any other must be the
    // same to the bit. Found on x64 (2026-12-25), built for AVX-512, AVX2 and
    // neither: F32 sin and cos 2, exp and log 1, tanh 5; F64 exp 2, log 1.
    // One more allows for another C library.
    const std::map<std::string, double> kLoose{
        {"f32 sin", 3}, {"f32 cos", 3}, {"f32 exp", 2}, {"f32 log", 2}, {"f32 tanh", 6}, {"f64 exp", 3}, {"f64 log", 2}};
    for (const auto& [name, f] : found) {
        if (survey) std::printf("%-20s %9llu values, %9llu differ, at most %.4g steps (%.9g, %.9g: %.9g, eigen %.9g); %llu of another kind (%.9g, %.9g: %.9g, eigen %.9g)\n",
                                name.c_str(), (unsigned long long)f.values, (unsigned long long)f.different, f.most, f.at_a, f.at_b, f.built_in, f.eigen,
                                (unsigned long long)f.kind, f.kind_a, f.kind_b, f.kind_built_in, f.kind_eigen);
        const auto loose = kLoose.find(name);
        check(f.kind == 0, name + ": NaN or infinite in one engine only");
        check(f.different == 0 || (loose != kLoose.end() && f.most <= loose->second), name + ": " + std::to_string(f.most) + " steps apart");
    }
    std::printf("tensor engine compare: %zu operations and types, %d failures\n", found.size(), failures);
    return failures ? 1 : 0;
}
