# Eigen operator lane audit — 2026-10-24

**Updated 2026-12-25:** the limits listed under "What is not established" for
types, shapes, strides, broadcasts, empty tensors and the matrix product no
longer hold. The 2026-12-25 sections have what exists now, how it differs from
the built-in math, and what it costs. **Eigen is the default engine for F32 and
F64 since the last of them**, "Eigen by default, built for the processor"; where
an earlier section says otherwise, or gives another time or difference, the last
one holds.

This branch, `claude/eigen-engine`, is the Eigen work without the timing work it
was first written on (`claude/eigen-base-math` on `claude/timing-withdraws`). Not
here: `e2b307c`, which made the built-in loops vector loops and tensor lookups
side by side. The built-in and many-thread times below were taken with it.

## Finding

Nodus does not have a second, Eigen-owned tensor object system parallel to
`AbstractTensor`. The established implementation is better factored: Eigen is
one execution engine behind the existing `AbstractTensorHandle` row currency.
The graph, raw stack frame, tensor arena, ownership rules, and plugin ABI remain
the same as the in-memory engine.

Four similarly named pieces must not be conflated:

1. **Eigen vocabulary tools — real and executable.**
   `vocabulary_actualizer.cpp` emits standalone
   `eigen.abstract_tensor.<op>` plugins. They pop/push
   `VT_ABSTRACT_TENSOR` handles, map their payload through the tensor C ABI,
   and evaluate an Eigen array expression.
2. **`VT_EIGEN_TENSOR` / `eigen_tensor_view` — only a registered type.**
   No producer, consumer, stack helper, serializer, or test uses it. It is not
   an established alternative object representation.
3. **The `kernel_eigen` runner — a separate CPU reference path.**
   Despite its historical name, its own source states that it is a scalar
   KernelIR interpreter, deliberately not an Eigen-expression engine.
4. **`GenericObject` — a real schema/dispatch shell, but not automatically
   wired to Eigen.** Its test demonstrates that one class schema can be bound
   to two manually supplied callables called “inmemory” and “eigen.” It does
   not resolve a schema method's `body_reference` into the generated Eigen
   tool registry or execute an Eigen operator.

## What is established

The generated Eigen vocabulary currently covers 40 F32 unary/binary
elementwise operations:

```text
add sub mul truediv pow mod floordiv
sqrt exp log neg abs round trunc floor ceil
isfinite isnan isinf logical_not
less less_equal greater greater_equal equal not_equal maximum minimum
sin cos tan asin acos atan sinh cosh tanh asinh acosh atanh
```

The catalog gate admits 50 in-memory unary/binary operations. The ten admitted
operations without an Eigen expression are:

```text
sign invert bitand bitor bitxor shl shr logical_and logical_or sigmoid
```

`vocab_tool_dll_test` proves the lane end to end on Windows: it actualizes and
builds every generated plugin DLL, loads its plugin factory, executes it on
real tensor handles, checks an independent `<cmath>` reference, compares each
Eigen result with the in-memory engine, and proves the comparator rejects an
intentional add-versus-subtract mismatch. The measured manifest contains 50
in-memory and 40 Eigen tools; 80 per-engine/op substitution certificates are
retained for the 40 operations covered by the independent reference battery.

The focused measured gate was:

```text
vocab_tool_dll_test  passed
eigen_kernel_test    passed
generic_object_test  passed
```

## What is not established

The Eigen vocabulary implementation is deliberately narrow:

- F32 only;
- non-empty tensors only;
- unary and binary flat elementwise evaluation only;
- storage is obtained through the default Nodus tensor ABI and treated as a
  contiguous `Eigen::ArrayXf`;
- binary admission checks equal element count, not the full
  `AbstractTensor` rank/shape/stride/broadcast plan;
- no scalar broadcasting, general broadcasting, non-contiguous view
  semantics, reductions, contractions/matmul, remaps, generators, ordering,
  linalg, FFT, autograd, or the composed roughly-300-operation Tier-2 surface;
- no automatic graph-definition/backend-selection policy; callers must name
  the qualified Eigen plugin tool explicitly; and
- no automatic `GenericObject` binder from method `body_reference` to a
  selected backend group's registered tool.

Accordingly, Eigen is an admitted substitute for the tested F32 elementwise
slice. It is not yet a complete alternative implementation of AbstractTensor
semantics, and `eigen_tensor_view` should not be presented as if it were one.

## Priorities if this lane resumes

1. Preserve the one-currency design: extend Eigen behind
   `AbstractTensorHandle`; do not create Eigen-owned graph values.
2. Before adding operations, make the engine boundary enforce the same
   shape/stride/broadcast contract as the in-memory semantic anchor and add
   refusal/differential tests for mismatched shapes, broadcast inputs, views,
   empty tensors, and non-F32 dtypes.
3. If object dispatch is needed, implement the missing binder from a
   `GenericObject` method's `body_reference` plus backend choice to an actual
   registered tool. The shell itself is already adequate.
4. Widen dtype and operator coverage only from measured needs, keeping an
   independent reference and cross-engine certificate for every admitted op.
5. Resolve misleading names separately: either give `VT_EIGEN_TENSOR` a real
   contract and users or retire it; treat `kernel_eigen` as the scalar
   KernelIR reference it currently is rather than evidence of Eigen tensor
   execution.

## 2026-12-25: the lane carries the base math, measured

### What exists

Eigen is now an engine a call names, over the same handles:
`nodus_tensor_unary_on`, `_binary_on`, `_scalar_on` and `_matmul_on` take a
`NodusTensorEngine` (`tensor_abi.h`). The calls without `_on` are the built-in
engine, as before, and answer with the same bits as before the change (212
results over F32, F64, I32 and I64 compared with the core built from the parent
commit). **The default was not changed** (it was later that day: last section).

- One plan. `TensorOpPlan` decides shapes, strides, broadcasts and refusals for
  both engines; only the innermost run differs (`tensor_math_eigen.cpp`). The
  Eigen engine also joins dimensions every operand steps across evenly, so a
  dense 257 x 3 tensor is one run and not 257.
- F32 and F64, the 40 elementwise operations above, tensor and scalar operands,
  views, empty tensors, and the matrix product at any strides. Integers are
  refused. A unary or scalar output of another shape than its input is refused.
- The generated `eigen.abstract_tensor.*` rows no longer carry operator math.
  They are the in-memory rows with the engine named, and there is now a
  `matmul` row for both. The old Eigen `mod` row used the truncated remainder;
  it is the floored one now, like the built-in.
- The kernels are a static library of their own (`nodus_tensor_eigen`), because
  the core exports every symbol it compiles.
- The ten operations neither engine evaluates are still refused by both: sign,
  invert, bitand, bitor, bitxor, shl, shr, logical_and, logical_or, sigmoid.

### Where the answers differ

`tensor_engine_compare_test` runs every operation in both types over 14 shape,
broadcast and empty cases, every pair of special values (zeros of both signs,
infinities, NaN, subnormals, the largest and smallest numbers), a sweep of bit
patterns, scalars on both sides, in-place outputs, views and refusals.
`vocab_tool_dll_test` builds and runs the rows: 82 passed, 0 failed, 10 without
a reference skipped.

| operation | largest difference seen |
|---|---|
| F32 exp, log | 1 step of the last bit |
| F32 sin, cos | 2 steps |
| F32 tanh | 5 steps |
| matrix product, F32 / F64 | 1.02 / 1.61 epsilon of the size of the terms summed |
| everything else, and all F64 elementwise | none (a NaN's payload aside) |

An answer does not depend on where in the tensor its operand stands.
Eigen 3.4's own forms were wrong in places and are worked around: F32
sqrt(infinity) was NaN and sqrt of a subnormal 0; exp never reached 0; log of a
subnormal stopped at the smallest normal; floor and ceil lost the sign of zero.

### How much of a call is math

F32 add of 3 x 257, one thread, before this work: 2460 ns. About 1180 ns of it
is the fixed cost of any call (a 1 x 1 add): three describes about 180, three
maps about 40, and most of the rest copying descriptions and allocating the
small vectors of the wrappers and the plan. The other 1280 ns is the loop, of
which the additions need about 50. So 2 percent was math, 48 percent fixed
overhead, and half was the loop itself.

That loop is not a vector loop. `canonical_binary_value` is meant to be inlined
into it, but MSVC calls it once an element (1.75 ns each, seen in the
disassembly). Marking `canonical_unary_value` and `canonical_binary_value`
`__forceinline` gives the same bits and most of the gain for add, sub, mul,
truediv, maximum and minimum. The branch now does this (see "The built-in loop,
inlined" at the end); the tables below are from before it.

With many threads the store's locks decide, not the math: a row that creates
and destroys its output takes about 3.4 us alone and 160 to 170 us with 23
threads, on either engine.

### Times

Ryzen 9 7900X, MSVC release build without `/arch`, the machine about 40 percent
busy with other work. Best of four interleaved runs. "Built-in inlined" and
"Eigen AVX2" are scratch builds, for scale. A 1 x 1 call takes about 1150 ns on
every engine.

#### F32 elementwise, one thread, ns a call: built-in / Eigen (gain)

| operation | 3 x 257 | 257 x 3 | 128 x 512 | 1024 x 1024 | built-in inlined, 3 x 257 and 128 x 512 | Eigen AVX2, 128 x 512 |
|---|---|---|---|---|---|---|
| add | 2450 / 1228 (2.0x) | 3191 / 1230 (2.6x) | 114.2k / 5928 (19.3x) | 1.81M / 103.7k (17.5x) | 1320, 16.1k | 6141 |
| sub | 2464 / 1234 (2.0x) | 3225 / 1222 (2.6x) | 114.2k / 5944 (19.2x) | 1.82M / 103.5k (17.5x) | 1319, 16.0k | 6091 |
| mul | 2486 / 1225 (2.0x) | 3266 / 1232 (2.7x) | 114.2k / 5975 (19.1x) | 1.83M / 90.9k (20.1x) | 1318, 16.1k | 6059 |
| truediv | 2452 / 1277 (1.9x) | 3269 / 1278 (2.6x) | 113.0k / 10.5k (10.7x) | 1.82M / 153.6k (11.9x) | 1573, 38.8k | 5991 |
| pow | 5500 / 4778 (1.2x) | 6831 / 4769 (1.4x) | 374.4k / 310.1k (1.2x) | 6.32M / 5.19M (1.2x) | 5144, 343.9k | 311.5k |
| mod | 3509 / 1488 (2.4x) | 4294 / 1520 (2.8x) | 201.3k / 27.8k (7.3x) | 3.29M / 432.8k (7.6x) | 2912, 151.2k | 6631 |
| floordiv | 2980 / 1436 (2.1x) | 3972 / 1447 (2.7x) | 152.0k / 23.1k (6.6x) | 2.46M / 356.0k (6.9x) | 2808, 140.7k | 6275 |
| sqrt | 1880 / 1004 (1.9x) | 2809 / 1005 (2.8x) | 90.1k / 16.6k (5.4x) | 1.44M / 253.8k (5.7x) | 1561, 63.1k | 8638 |
| exp | 2602 / 2702 (1.0x) | 3762 / 2638 (1.4x) | 153.7k / 153.7k (1.0x) | 2.46M / 2.50M (1.0x) | 2281, 126.9k | 77.2k |
| log | 2909 / 2912 (1.0x) | 4103 / 2927 (1.4x) | 182.3k / 177.1k (1.0x) | 3.00M / 2.97M (1.0x) | 2750, 170.5k | 96.7k |
| neg | 1875 / 861 (2.2x) | 2900 / 866 (3.3x) | 90.2k / 3994 (22.6x) | 1.46M / 60.4k (24.3x) | 1410, 52.1k | 4116 |
| abs | 1855 / 870 (2.1x) | 2875 / 862 (3.3x) | 89.2k / 3972 (22.4x) | 1.43M / 59.8k (24.0x) | 1432, 51.9k | 4125 |
| round | 2545 / 1056 (2.4x) | 3531 / 1058 (3.3x) | 274.0k / 20.8k (13.2x) | 4.73M / 325.7k (14.5x) | 2389, 274.3k | 4025 |
| trunc | 2447 / 1043 (2.3x) | 3412 / 1038 (3.3x) | 139.3k / 18.7k (7.4x) | 2.23M / 289.1k (7.7x) | 1997, 101.0k | 4034 |
| floor | 2286 / 1030 (2.2x) | 3294 / 1020 (3.2x) | 127.5k / 17.2k (7.4x) | 2.04M / 265.0k (7.7x) | 1994, 101.6k | 4016 |
| ceil | 2303 / 1027 (2.2x) | 3312 / 1022 (3.2x) | 126.9k / 17.2k (7.4x) | 2.02M / 260.7k (7.8x) | 2127, 113.4k | 4034 |
| isfinite | 2602 / 863 (3.0x) | 3456 / 887 (3.9x) | 152.7k / 4641 (32.9x) | 2.43M / 62.9k (38.7x) | 2133, 113.9k | 4066 |
| isnan | 2725 / 860 (3.2x) | 3547 / 860 (4.1x) | 164.2k / 3991 (41.1x) | 2.66M / 60.2k (44.1x) | 2006, 102.5k | 4212 |
| isinf | 2573 / 866 (3.0x) | 3444 / 876 (3.9x) | 151.3k / 4609 (32.8x) | 2.44M / 62.7k (38.8x) | 2144, 112.9k | 4053 |
| logical_not | 1866 / 876 (2.1x) | 3006 / 875 (3.4x) | 89.3k / 4125 (21.7x) | 1.42M / 59.8k (23.7x) | 1554, 63.9k | 4153 |
| less | 2789 / 1227 (2.3x) | 3847 / 1233 (3.1x) | 140.0k / 5906 (23.7x) | 2.25M / 103.6k (21.7x) | 2191, 88.8k | 6091 |
| less_equal | 2612 / 1226 (2.1x) | 3847 / 1216 (3.2x) | 127.1k / 5994 (21.2x) | 2.03M / 91.2k (22.2x) | 2188, 90.0k | 6056 |
| greater | 2638 / 1222 (2.2x) | 3853 / 1216 (3.2x) | 127.8k / 5988 (21.3x) | 2.03M / 90.8k (22.4x) | 2181, 90.0k | 6075 |
| greater_equal | 2633 / 1218 (2.2x) | 3822 / 1227 (3.1x) | 127.6k / 5903 (21.6x) | 2.08M / 97.5k (21.3x) | 2198, 89.1k | 6125 |
| equal | 2777 / 1224 (2.3x) | 3809 / 1232 (3.1x) | 138.5k / 5991 (23.1x) | 2.29M / 106.2k (21.5x) | 2325, 103.5k | 6194 |
| not_equal | 2755 / 1205 (2.3x) | 3822 / 1208 (3.2x) | 139.3k / 5934 (23.5x) | 2.23M / 95.5k (23.4x) | 2334, 101.6k | 6091 |
| maximum | 2442 / 1247 (2.0x) | 3269 / 1259 (2.6x) | 112.7k / 7438 (15.2x) | 1.81M / 110.9k (16.3x) | 1323, 16.5k | 6025 |
| minimum | 2439 / 1256 (1.9x) | 3225 / 1251 (2.6x) | 112.9k / 7531 (15.0x) | 1.81M / 102.7k (17.6x) | 1317, 16.0k | 6147 |
| sin | 2761 / 1625 (1.7x) | 3894 / 1623 (2.4x) | 209.2k / 67.8k (3.1x) | 3.57M / 1.12M (3.2x) | 2658, 210.8k | 30.9k |
| cos | 2953 / 1608 (1.8x) | 3894 / 1622 (2.4x) | 231.1k / 67.0k (3.4x) | 3.86M / 1.06M (3.6x) | 2527, 206.1k | 31.4k |
| tan | 2753 / 2223 (1.2x) | 4009 / 2223 (1.8x) | 206.7k / 158.0k (1.3x) | 3.58M / 3.10M (1.2x) | 2591, 199.5k | 161.7k |
| asin | 3356 / 2909 (1.2x) | 4612 / 2912 (1.6x) | 388.4k / 362.2k (1.1x) | 6.62M / 6.49M (1.0x) | 3275, 379.1k | 363.0k |
| acos | 3238 / 2758 (1.2x) | 4409 / 2752 (1.6x) | 371.3k / 356.4k (1.0x) | 6.17M / 6.33M (1.0x) | 3103, 366.0k | 351.5k |
| atan | 2958 / 2511 (1.2x) | 4041 / 2508 (1.6x) | 419.6k / 431.7k (1.0x) | 7.06M / 7.25M (1.0x) | 2725, 409.2k | 413.6k |
| sinh | 3731 / 3238 (1.2x) | 5003 / 3231 (1.5x) | 248.2k / 204.8k (1.2x) | 4.04M / 3.34M (1.2x) | 3628, 237.8k | 202.1k |
| cosh | 3616 / 3092 (1.2x) | 4875 / 3105 (1.6x) | 238.9k / 193.8k (1.2x) | 3.86M / 3.11M (1.2x) | 3453, 225.4k | 193.4k |
| tanh | 3453 / 1442 (2.4x) | 4888 / 1409 (3.5x) | 268.7k / 50.1k (5.4x) | 4.43M / 807.4k (5.5x) | 3278, 257.8k | 14.3k |
| asinh | 6412 / 5894 (1.1x) | 7769 / 5925 (1.3x) | 483.2k / 442.3k (1.1x) | 7.92M / 7.48M (1.1x) | 6306, 475.0k | 444.7k |
| acosh | 5553 / 5125 (1.1x) | 6819 / 5125 (1.3x) | 406.2k / 367.1k (1.1x) | 6.56M / 6.06M (1.1x) | 5550, 401.4k | 375.7k |
| atanh | 5056 / 4553 (1.1x) | 6288 / 4544 (1.4x) | 361.6k / 319.5k (1.1x) | 5.92M / 5.26M (1.1x) | 4938, 351.4k | 325.0k |

#### F64 elementwise, one thread, ns a call: built-in / Eigen (gain)

| operation | 3 x 257 | 257 x 3 | 128 x 512 | 1024 x 1024 | built-in inlined, 3 x 257 and 128 x 512 | Eigen AVX2, 128 x 512 |
|---|---|---|---|---|---|---|
| add | 2464 / 1266 (1.9x) | 3212 / 1276 (2.5x) | 114.9k / 12.9k (8.9x) | 1.81M / 191.4k (9.5x) | 1319, 18.1k | 13.2k |
| sub | 2475 / 1270 (1.9x) | 3241 / 1263 (2.6x) | 114.2k / 13.1k (8.7x) | 1.82M / 308.3k (5.9x) | 1341, 18.2k | 13.0k |
| mul | 2531 / 1266 (2.0x) | 3247 / 1257 (2.6x) | 115.8k / 14.4k (8.1x) | 1.83M / 235.2k (7.8x) | 1332, 18.2k | 13.2k |
| truediv | 2466 / 1538 (1.6x) | 3303 / 1544 (2.1x) | 114.7k / 31.1k (3.7x) | 1.83M / 520.6k (3.5x) | 1853, 59.5k | 16.2k |
| pow | 8725 / 7806 (1.1x) | 10.5k / 7800 (1.3x) | 648.9k / 566.4k (1.1x) | 10.66M / 9.71M (1.1x) | 8319, 611.1k | 570.9k |
| mod | 3803 / 1870 (2.0x) | 4603 / 1884 (2.4x) | 216.2k / 59.2k (3.6x) | 3.50M / 956.5k (3.7x) | 2781, 140.0k | 16.9k |
| floordiv | 3216 / 1919 (1.7x) | 4172 / 1917 (2.2x) | 164.8k / 63.2k (2.6x) | 2.62M / 1.04M (2.5x) | 2777, 141.1k | 17.0k |
| sqrt | 2100 / 1481 (1.4x) | 2772 / 1452 (1.9x) | 111.9k / 53.8k (2.1x) | 1.79M / 845.4k (2.1x) | 2019, 107.3k | 27.4k |
| exp | 3034 / 2627 (1.2x) | 4253 / 2605 (1.6x) | 189.1k / 153.9k (1.2x) | 3.08M / 2.51M (1.2x) | 3016, 190.8k | 153.2k |
| log | 3225 / 2909 (1.1x) | 4406 / 2933 (1.5x) | 209.2k / 184.8k (1.1x) | 3.45M / 3.00M (1.1x) | 3216, 209.5k | 183.1k |
| neg | 1741 / 904 (1.9x) | 2986 / 895 (3.3x) | 79.2k / 8600 (9.2x) | 1.26M / 120.5k (10.5x) | 1548, 63.9k | 8375 |
| abs | 1747 / 895 (2.0x) | 2989 / 901 (3.3x) | 79.4k / 8662 (9.2x) | 1.24M / 119.3k (10.4x) | 1553, 63.9k | 8594 |
| round | 2525 / 1380 (1.8x) | 3588 / 1374 (2.6x) | 283.4k / 47.2k (6.0x) | 4.75M / 749.1k (6.3x) | 2608, 285.5k | 8569 |
| trunc | 2034 / 1256 (1.6x) | 3262 / 1297 (2.5x) | 103.6k / 36.8k (2.8x) | 1.64M / 577.0k (2.8x) | 1994, 101.7k | 8556 |
| floor | 2194 / 1298 (1.7x) | 3400 / 1285 (2.6x) | 116.8k / 39.5k (3.0x) | 1.85M / 623.0k (3.0x) | 2153, 116.1k | 8512 |
| ceil | 2314 / 1216 (1.9x) | 3381 / 1230 (2.7x) | 129.3k / 34.0k (3.8x) | 2.05M / 525.2k (3.9x) | 2141, 114.5k | 8481 |
| isfinite | 2616 / 898 (2.9x) | 3534 / 916 (3.9x) | 152.5k / 9069 (16.8x) | 2.45M / 137.3k (17.8x) | 2139, 113.8k | 8456 |
| isnan | 2616 / 899 (2.9x) | 3516 / 901 (3.9x) | 153.3k / 8762 (17.5x) | 2.46M / 136.4k (18.0x) | 2264, 125.9k | 8519 |
| isinf | 2755 / 904 (3.0x) | 3681 / 906 (4.1x) | 165.9k / 9100 (18.2x) | 2.68M / 123.4k (21.8x) | 2131, 113.7k | 8394 |
| logical_not | 1886 / 901 (2.1x) | 3083 / 911 (3.4x) | 91.1k / 8631 (10.6x) | 1.44M / 142.0k (10.1x) | 1697, 76.5k | 8631 |
| less | 2834 / 1261 (2.2x) | 3944 / 1266 (3.1x) | 142.5k / 14.5k (9.8x) | 2.52M / 267.5k (9.4x) | 2180, 90.2k | 13.2k |
| less_equal | 2794 / 1288 (2.2x) | 3878 / 1262 (3.1x) | 130.9k / 13.3k (9.8x) | 2.26M / 345.6k (6.5x) | 2338, 102.5k | 13.1k |
| greater | 2822 / 1285 (2.2x) | 3944 / 1284 (3.1x) | 143.0k / 13.5k (10.6x) | 2.34M / 264.3k (8.9x) | 2417, 102.1k | 13.0k |
| greater_equal | 3100 / 1272 (2.4x) | 3881 / 1272 (3.1x) | 129.3k / 13.6k (9.5x) | 2.16M / 459.5k (4.7x) | 2261, 91.5k | 13.0k |
| equal | 2878 / 1273 (2.3x) | 3938 / 1259 (3.1x) | 141.4k / 13.4k (10.5x) | 2.32M / 247.2k (9.4x) | 2234, 92.3k | 12.9k |
| not_equal | 2819 / 1306 (2.2x) | 3938 / 1273 (3.1x) | 141.3k / 13.7k (10.3x) | 3.20M / 296.6k (10.8x) | 2450, 103.9k | 13.2k |
| maximum | 2509 / 1317 (1.9x) | 3297 / 1312 (2.5x) | 114.5k / 13.6k (8.4x) | 2.04M / 211.1k (9.7x) | 1338, 18.4k | 13.0k |
| minimum | 2494 / 1324 (1.9x) | 3328 / 1331 (2.5x) | 114.8k / 13.5k (8.5x) | 1.84M / 202.7k (9.1x) | 1338, 18.6k | 13.2k |
| sin | 2772 / 2402 (1.2x) | 3944 / 2403 (1.6x) | 224.7k / 191.5k (1.2x) | 3.89M / 3.26M (1.2x) | 2891, 233.4k | 200.4k |
| cos | 2903 / 2578 (1.1x) | 4112 / 2589 (1.6x) | 239.7k / 202.6k (1.2x) | 4.30M / 3.43M (1.3x) | 3094, 244.9k | 201.3k |
| tan | 5006 / 3369 (1.5x) | 5944 / 3369 (1.8x) | 368.1k / 325.9k (1.1x) | 6.64M / 5.67M (1.2x) | 4091, 365.4k | 324.8k |
| asin | 4106 / 3494 (1.2x) | 5338 / 3481 (1.5x) | 428.3k / 400.9k (1.1x) | 7.43M / 7.58M (1.0x) | 3969, 424.0k | 398.1k |
| acos | 3697 / 3200 (1.2x) | 4928 / 3159 (1.6x) | 408.5k / 397.9k (1.0x) | 7.21M / 7.20M (1.0x) | 3600, 400.8k | 384.5k |
| atan | 3322 / 2864 (1.2x) | 4600 / 3478 (1.3x) | 407.2k / 412.8k (1.0x) | 7.16M / 6.72M (1.1x) | 3381, 400.6k | 391.5k |
| sinh | 4659 / 4072 (1.1x) | 6038 / 4000 (1.5x) | 333.1k / 272.0k (1.2x) | 5.91M / 6.04M (1.0x) | 4531, 322.0k | 271.0k |
| cosh | 4597 / 3900 (1.2x) | 5900 / 3931 (1.5x) | 320.2k / 268.1k (1.2x) | 5.23M / 5.62M (0.9x) | 4462, 313.8k | 263.9k |
| tanh | 3522 / 2919 (1.2x) | 7819 / 2909 (2.7x) | 244.0k / 193.8k (1.3x) | 4.33M / 3.92M (1.1x) | 3534, 242.5k | 207.4k |
| asinh | 8044 / 7850 (1.0x) | 9500 / 7919 (1.2x) | 625.9k / 614.1k (1.0x) | 12.31M / 12.37M (1.0x) | 8138, 620.1k | 607.7k |
| acosh | 6888 / 6662 (1.0x) | 8050 / 6788 (1.2x) | 517.2k / 505.0k (1.0x) | 9.07M / 9.47M (1.0x) | 7069, 527.0k | 508.2k |
| atanh | 6175 / 5881 (1.0x) | 7581 / 5781 (1.3x) | 459.6k / 422.3k (1.1x) | 8.47M / 8.75M (1.0x) | 5991, 442.4k | 424.4k |

#### Matrix product, ns a call

| product | type | built-in | Eigen | gain | Eigen AVX2 |
|---|---|---|---|---|---|
| 1 x 1 x 1 | F32 | 2238 | 1500 | 1.5x | 977 |
| 1 x 1 x 1 | F64 | 2209 | 1319 | 1.7x | 991 |
| 4 x 4 x 4 | F32 | 2372 | 1064 | 2.2x | 1057 |
| 4 x 4 x 4 | F64 | 2350 | 1068 | 2.2x | 1079 |
| 3 x 3 x 257 | F32 | 2597 | 1541 | 1.7x | 1812 |
| 3 x 3 x 257 | F64 | 4653 | 1381 | 3.4x | 1239 |
| 16 x 16 x 16 | F32 | 3397 | 1287 | 2.6x | 1175 |
| 16 x 16 x 16 | F64 | 4822 | 1495 | 3.2x | 1316 |
| 64 x 64 x 64 | F32 | 20.5k | 14.1k | 1.5x | 6712 |
| 64 x 64 x 64 | F64 | 38.3k | 27.9k | 1.4x | 12.1k |
| 3 x 512 x 257 | F32 | 30.1k | 18.4k | 1.6x | 13.8k |
| 3 x 512 x 257 | F64 | 53.6k | 45.0k | 1.2x | 28.7k |
| 200 x 150 x 90 | F32 | 236.9k | 103.9k | 2.3x | 58.7k |
| 200 x 150 x 90 | F64 | 335.6k | 207.4k | 1.6x | 110.5k |
| 256 x 256 x 256 | F32 | 973.2k | 658.8k | 1.5x | 324.9k |
| 256 x 256 x 256 | F64 | 1.98M | 1.31M | 1.5x | 653.5k |
| 512 x 512 x 512 | F32 | 8.97M | 5.83M | 1.5x | 2.74M |
| 512 x 512 x 512 | F64 | 19.81M | 13.23M | 1.5x | 5.56M |
| 1024 x 1024 x 1024 | F32 | 73.88M | 55.23M | 1.3x | 30.42M |
| 1024 x 1024 x 1024 | F64 | 161.83M | 114.66M | 1.4x | 63.54M |

#### Many threads at once, each on its own tensors, mean ns a call

| call | threads | built-in | built-in inlined | Eigen |
|---|---|---|---|---|
| add call | 1 | 3148 | 2239 | 2126 |
| add row | 1 | 5596 | 3431 | 3392 |
| matmul 3x512x257 | 1 | 43.1k | 45.2k | 29.7k |
| add call | 4 | 4007 | 3410 | 3079 |
| add row | 4 | 14.9k | 10.8k | 17.3k |
| matmul 3x512x257 | 4 | 52.1k | 51.2k | 37.3k |
| add call | 12 | 11.5k | 12.1k | 11.9k |
| add row | 12 | 82.0k | 92.3k | 88.4k |
| matmul 3x512x257 | 12 | 98.5k | 106.0k | 44.9k |
| add call | 23 | 24.5k | 24.2k | 23.7k |
| add row | 23 | 169.6k | 169.3k | 159.2k |
| matmul 3x512x257 | 23 | 173.2k | 167.5k | 57.7k |

### Where the swap pays

- **Matrix product: yes**, at every size measured (1.2 to 3.4 times), and most
  with many threads (3 x 512 x 257 with 23 threads: 173 against 58 us).
- **Roundings, comparisons, is-tests, sqrt, neg, abs, mod, floordiv: yes.**
  1.4 to 3 times at 3 x 257 and 2 to 40 times on large tensors, same bits.
- **F32 sin, cos, tanh: yes where the last bits may move**, 3 to 5 times large.
- **add, sub, mul, maximum, minimum on small tensors: inline the built-in loop
  first.** It gives 1320 ns against Eigen's 1230, same bits, one small change.
  On large tensors Eigen is still about 1.4 to 2.7 times faster than that.
- **exp and log, F64 transcendentals, tan, the inverse and hyperbolic ones,
  pow: no.** Both engines call the C library or cost the same.
- After either, the fixed 1.15 us is the largest part of a small call, and the
  store's lock the largest part of a threaded one. That is where the next gain
  for 3 x 257 tables is.

An AVX2 build of the same kernels would about halve the matrix product, exp,
log and sin and take tanh, the roundings, mod and F32 division 2 to 5 times
further. It needs a choice at run time by processor, which does not exist.

### Found and left alone

- `nodus_tensor_matmul` (built-in) on a strided view goes on with a pointer its
  refused mapping never filled.
- Built-in unary and scalar calls do not check the output's shape against the
  input's; a smaller output is written past its end.
- An elementwise row makes its output in the left operand's shape, so a left
  operand that would have to be broadcast up is refused.
- `src/kernels/kernel_onnx.cpp` is a 15 line placeholder and
  `include/translation_matrix.h` an empty stub.

### The built-in loop, inlined (2026-12-25)

`canonical_unary_value` and `canonical_binary_value` are now marked
`NODUS_FORCEINLINE`. Nothing else changed, and the built-in engine is still the
default. The 212 results over F32, F64, I32 and I64 have the same bits as before
the change and as the core built from the parent commit;
`tensor_engine_compare_test` 80 operations and types, 0 failures;
`tensor_calculator_bridge_test` and `test_eigen_kernel` pass.

ns a call, built-in before / built-in now / Eigen. Best of three interleaved
passes on the machine above, less busy than for the tables before this one, so
compare within a row only.

| operation | 3 x 257 | 128 x 512 | 1024 x 1024 |
|---|---|---|---|
| F32 add | 2409 / 1348 / 1221 | 110.7k / 16.0k / 6.0k | 1.78M / 234k / 103k |
| F32 truediv | 2494 / 1575 / 1279 | 112.5k / 38.6k / 10.6k | 1.79M / 601k / 150k |
| F32 maximum | 2434 / 1312 / 1274 | 113.5k / 16.0k / 7.4k | 1.78M / 239k / 100k |
| F32 less | 2756 / 2197 / 1259 | 137.4k / 88.9k / 6.0k | 2.21M / 1.41M / 107k |
| F32 neg | 1844 / 1417 / 870 | 87.9k / 52.2k / 4.0k | 1.43M / 807k / 60k |
| F32 exp | 2553 / 2267 / 2595 | 150.1k / 126.1k / 151.3k | 2.42M / 2.02M / 2.41M |
| F64 add | 2461 / 1337 / 1283 | 114.3k / 18.1k / 13.4k | 1.80M / 460k / 271k |
| F64 round | 2458 / 2633 / 1378 | 273.8k / 292.1k / 46.1k | 4.55M / 4.89M / 729k |
| F64 sin | 2722 / 2858 / 2367 | 216.3k / 235.1k / 188.0k | 3.73M / 3.87M / 3.20M |

- add, sub, mul, maximum, minimum: 1.8 times faster at 3 x 257 and 4 to 7.7
  times at 1024 x 1024. truediv: 1.3 to 1.6 and 1.8 to 3 times.
- A few operations that call the C library came out slower, most of them within 5
  percent; the largest are F64 round (7), F64 sin (9), F64 cos (6 at 3 x 257) and
  F32 acosh (8 at 1024 x 1024).
- A row that makes, fills and destroys its output, alone: 4288 to 2022 ns. With
  12 or 23 threads the store's locks still decide and nothing is gained.
- The matrix product is not touched by this.

## 2026-12-25: Eigen by default, built for the processor

### Which engine runs

- A call that names no engine runs Eigen for F32 and F64 and the built-in math
  for integers (`tensor_math_default_engine`). `_on` calls still name one.
- `NODUS_TENSOR_CPU` picks the processor the kernels are built for: `native`
  (the one doing the build, the default), `AVX512`, `AVX2` or `baseline`. CMake
  prints the answer. Until now they were built for SSE2, 128 bits, everywhere.
- On a processor with less than the kernels were built for, the core notices and
  runs the built-in math. **A package for other machines should name a level they
  all have**, or it loses Eigen on the older ones. A cross build uses `baseline`.
- GCC and Clang get `-march=native`, ARM `-mcpu=native`. GCC 13 was checked at
  all three widths; ARM was not.

### The answers follow Python's AbstractTensor

Where the engines and Python disagreed, Python's NumPy backend decides, and both
engines now do the same:

- `round` takes a tie to the even neighbour (it went away from zero).
- `maximum` and `minimum` pass a NaN on, from either side.
- `mod` and `floordiv` are NumPy's, exact: `1.0 % 0.1` is 0.09999999999999995
  and `1.0 // 0.1` is 9; `-1 % inf` is inf.

Unary and scalar calls into an output of another shape, and a built-in matrix
product on a stepped view, are now refused by both engines; they wrote past the
end or used an unfilled pointer.

Largest differences between the engines now, in steps of the last bit: F32 exp
and log 1, sin and cos 2, tanh 5; F64 exp 2, log 1. The rest have the same bits,
except the matrix product (1.6 epsilon of the terms summed). The bits also depend
on the width built for.

### Times

ns a call, one thread, Ryzen 9 7900X, best of two passes. The built-in column has
the new rules in it, which makes its round, maximum and mod slower than before.

| operation | built-in | Eigen AVX2 | Eigen AVX-512 | gain |
|---|---|---|---|---|
| F32 add, 3 x 257 | 1317 | 1213 | 1209 | 1.1x |
| F32 add, 128 x 512 | 16.3k | 6.2k | 6.2k | 2.6x |
| F32 add, 1024 x 1024 | 229k | 102k | 96k | 2.4x |
| F32 less, 1024 x 1024 | 1.83M | 93k | 96k | 19x |
| F32 round, 1024 x 1024 | 1.85M | 61k | 70k | 26x |
| F32 mod, 1024 x 1024 | 13.1M | 314k | 356k | 37x |
| F32 sqrt, 1024 x 1024 | 1.01M | 129k | 126k | 8x |
| F32 exp, 1024 x 1024 | 2.61M | 806k | 450k | 5.8x |
| F32 log, 1024 x 1024 | 2.94M | 702k | 782k | 3.8x |
| F32 sin, 1024 x 1024 | 3.95M | 492k | 384k | 10x |
| F32 tanh, 1024 x 1024 | 5.04M | 222k | 200k | 25x |
| F32 pow, 1024 x 1024 | 6.00M | 5.23M | 4.99M | 1.2x |
| F32 asin, 1024 x 1024 | 7.26M | 6.37M | 6.48M | 1.1x |
| F64 add, 1024 x 1024 | 561k | 218k | 262k | 2.1x |
| F64 exp, 1024 x 1024 | 3.08M | 1.58M | 1.23M | 2.5x |
| F64 log, 1024 x 1024 | 3.77M | 1.99M | 1.81M | 2.1x |
| F32 product, 3 x 512 x 257 | 29.9k | 15.9k | 17.8k | 1.7x |
| F32 product, 1024 cubed | 70.2M | 28.4M | 20.6M | 3.4x |
| F64 product, 1024 cubed | 142M | 56M | 40M | 3.6x |

- Eigen was slower only on tensors of one element, by about 35 ns (4 percent).
- pow, tan and the inverse and hyperbolic functions still call the C library.
  Eigen's vector pow was slower in F32 and up to 122 steps off in F64.
- A large matrix product uses one thread unless `NODUS_TENSOR_OP_THREADS` is 2 or
  more, as before.

### Tests

`tensor_engine_compare_test` built for SSE2, AVX2 and AVX-512: 80 operations and
types, 0 failures. Also passing: `tensor_calculator_bridge_test`,
`test_eigen_kernel`, `test_kpath_pipeline`, `test_kpath_api_fill_token`,
`test_kpath_functional_intersection`, `test_tensor_backend_smoke`,
`test_tensor_ops_lowering`, `test_tensor_compare`, `test_tensor_registry`,
`test_tensor_handle_dup`, `test_abstract_tensor_pool_torture`,
`test_generic_object`, and `test_vocab_tool_dll` (82 passed, 0 failed, 10 without
a reference skipped).

### Eigen's FFT against the fftfree row

Measured only; nothing uses it. Eigen 3.4's own FFT is a bundled kissfft in its
"unsupported" folder. F32, one thread, microseconds, built for AVX2 / AVX-512,
fftfree at the fastest lane count for each size.

The row's call: real frames in; real, imaginary and magnitude out.

| size x frames | fftfree | Eigen |
|---|---|---|
| 256 x 1 | 3.0 / 2.9 | 0.8 / 0.8 |
| 4096 x 1 | 37.0 / 35.5 | 15.4 / 15.1 |
| 4096 x 8 | 146 / 115 | 124 / 128 |
| 4096 x 64 | 1398 / 1198 | 998 / 968 |
| 65536 x 1 | 709 / 672 | 319 / 310 |
| 65536 x 8 | 3365 / 2876 | 2578 / 2926 |

The transform itself, complex in and out:

| size x frames | fftfree | Eigen |
|---|---|---|
| 256 x 1 | 2.7 / 3.5 | 1.3 / 1.1 |
| 4096 x 1 | 36.4 / 33.3 | 24.1 / 23.3 |
| 4096 x 8 | 107 / 90 | 195 / 189 |
| 4096 x 64 | 949 / 729 | 1639 / 1590 |
| 65536 x 1 | 759 / 712 | 575 / 553 |
| 65536 x 8 | 2254 / 1744 | 6580 / 6528 |

- fftfree's transform is 1.3 to 3.7 times faster from 8 frames up. It works on 8
  frames side by side; for a single frame Eigen's is faster.
- Eigen wins most of the row's own calls because it puts a real frame through a
  complex transform of half the length. fftfree uses the full length.
- Both are right: 0.9 to 1.7e-7 from a double-precision transform.

### Left alone

- KernelIR's own math (`kernel_eigen.cpp`, `kernel_spirv.cpp`) still has the old
  round, maximum and mod, so a kernel can answer differently from a tensor row.
- Turing's C kernels compute mod and floordiv as `a - floor(a / b) * b`, which is
  not what its Python side answers.
- Whole-tensor sum and mean do not go through Eigen.
- The ten operations neither engine evaluates, the ONNX placeholder and
  `translation_matrix.h` are as they were.

## 2026-12-25, evening: against the merged line's own math

The sections above compare with a built-in engine that already had improvements.
These compare this branch with the math of `57d1c18` as it is, one program run
against both libraries, 4 alternating passes, best of each, ns a call, one thread,
AVX-512 kernels.

| operation | 3 x 257 | 128 x 512 | 1024 x 1024 |
|---|---|---|---|
| F32 add | 2547 / 1241 (2.1x) | 115.9k / 6088 (19x) | 1.81M / 97.7k (19x) |
| F32 exp | 2911 / 1184 (2.5x) | 166.3k / 28.8k (5.8x) | 2.63M / 457k (5.7x) |
| F32 round | 2666 / 891 (3.0x) | 279.5k / 5234 (53x) | 4.74M / 70.4k (67x) |
| F64 exp | 3081 / 1759 (1.8x) | 189.2k / 78.3k (2.4x) | 3.04M / 1.24M (2.5x) |

| matrix product | old | new |
|---|---|---|
| F32, 3 x 512 x 257 | 221k | 14.1k (16x) |
| F32, 1024 cubed | 2.42 s | 18.7 ms (129x) |
| F64, 1024 cubed | 2.55 s | 35.0 ms (73x) |

Of the 80 operations and types, none is slower from 3 x 257 up. One-element
tensors are up to 6 percent (50 ns) slower.

**Many threads making small calls at once are slower with this branch alone**,
because each returns sooner to a lock all of them share. `e2b307c`'s change to
`in_memory_backend.cpp` (that file is otherwise the same on both lines) removes
that. Median ns a call:

| call | threads | old | this branch | with that file |
|---|---|---|---|---|
| add, 3 x 257 | 4 | 6356 | 6547 | 3264 |
| add, 3 x 257 | 12 | 56.2k | 72.4k | 9.0k |
| add, 3 x 257 | 23 | 111k | 124k | 17.7k |
| add with its output made and destroyed | 23 | 227k | 246k | 145k |
| product, 3 x 512 x 257 | 23 | 388k | 131k | 38.7k |

Against NumPy, 5 shapes with infinities, NaNs and zeros of both signs, tensor
and scalar operands, about 200,000 values an operation: round, maximum, minimum,
mod and floordiv now equal NumPy in every value (the old math did not); so do
add, sub, mul, truediv, neg, abs, sqrt, trunc, floor and ceil, as before. exp and
log differ by up to 2 steps of the last bit, sin and cos by 1, F32 tanh by 4.

The running house uses none of this: no row of its canvas is a basic tensor
operation and none of its package's 102 libraries calls the tensor math.

`tools/linux/check_tensor_math.sh <build folder>` builds the core for the Linux
machine it runs on and runs 13 tensor tests, for ARM in particular. All pass on
x64 (GCC 13.3, AVX-512), and the comparison also with the core built with fused
multiply-add, which GCC uses unasked on ARM. **Not yet run on ARM.** It leaves
out `test_vocab_tool_dll`, which skips itself on Linux.

**Taken in, 2026-12-25 (the owner's word):** `e2b307c`'s `in_memory_backend.cpp`.
Looking a tensor up, mapping and unmapping it share the store's lock; making,
destroying, moving or changing one still holds it alone. Merged line before and
after, median of 3 alternating passes, ns a call:

| call | threads | before | after |
|---|---|---|---|
| add, 3 x 257 | 1 | 1292 | 1296 |
| add, 3 x 257 | 4 | 4221 | 2909 |
| add, 3 x 257 | 12 | 66.5k | 11.6k |
| add, 3 x 257 | 23 | 151k | 24.4k |
| add with its output made and destroyed | 12 | 183k | 98.8k |
| add with its output made and destroyed | 23 | 329k | 189k |
| product, 3 x 512 x 257 | 23 | 150k | 36.1k |

The answers are the same to the bit. 22 threads reading, adding, replacing and
destroying the same tensors for 7 s, also in a store so small that it had to grow:
nothing read wrong and nothing left over.
