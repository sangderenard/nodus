// Run while configuring: what the tensor kernels can be built for here.
#include "common/tensors/abstraction/cpu_vector_level.h"
#include <cstdio>
int main() { std::printf("%d", nodus::tensors::cpu_vector_level()); return 0; }
