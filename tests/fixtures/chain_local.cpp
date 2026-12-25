// A row that builds only where the checkout is. It asks for a header that no source list follows (__has_include is not
// an #include), so the parcel sent to another instance does not carry it, and the build there fails. For the capacity
// case of tests/kit_test.cpp: a kit is laid without a row the other side cannot build, and that row's table stands stopped.
#if !__has_include("chain_local_only.h")
#error chain_local needs chain_local_only.h, which is not here
#endif
#define CHAIN_KIND 2
#define CHAIN_NAME "chain_local"
#include "chain_row.cpp"
