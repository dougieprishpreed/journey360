Headers the ps3recomp runtime includes that a platform lacks (xsdk has no `sys/syscall.h`, `ucontext.h`, `dlfcn.h`).
Each is the smallest stand-in that lets the runtime build; behaviour that matters lives in console/platform.
