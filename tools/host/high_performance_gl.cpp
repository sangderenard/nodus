// On a Windows PC with more than one graphics card, OpenGL goes to the primary monitor's card unless the program's own
// file asks for the fastest one: the NVIDIA and AMD drivers look for these two names among the program's exports, so
// they cannot be a run-time setting. Compiled into a program by nodus_fast_gl() (CMake option NODUS_FAST_GL).
#ifdef _WIN32
extern "C" {
__declspec(dllexport) unsigned long NvOptimusEnablement = 1;
__declspec(dllexport) int AmdPowerXpressRequestHighPerformance = 1;
}
#endif
