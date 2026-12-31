// The platform part of BackgroundWorker: lowering a worker thread's priority.

#include "bidoo/dsp/core/BackgroundWorker.h"

#if defined(_WIN32)
 #ifndef NOMINMAX
  #define NOMINMAX
 #endif
 #ifndef WIN32_LEAN_AND_MEAN
  #define WIN32_LEAN_AND_MEAN
 #endif
 #include <windows.h>
#elif defined(__APPLE__)
 #include <pthread.h>
 #include <sys/qos.h>
#elif defined(__linux__)
 #include <sys/resource.h>
 #include <sys/syscall.h>
 #include <unistd.h>
#endif

namespace bidoo::dsp
{
void lowerCurrentThreadPriority() noexcept
{
#if defined(_WIN32)
    SetThreadPriority (GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
#elif defined(__APPLE__)
    pthread_set_qos_class_self_np (QOS_CLASS_UTILITY, 0);
#elif defined(__linux__)
    setpriority (PRIO_PROCESS, (id_t) syscall (SYS_gettid), 5); // Linux: per thread
#endif
}
} // namespace bidoo::dsp
