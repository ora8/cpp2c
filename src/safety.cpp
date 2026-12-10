#include "safety.hpp"

#include <pthread.h>

#include <exception>

namespace cpp2c {

namespace {

thread_local const char* stack_top = nullptr;  // address near the start of the big stack
thread_local size_t stack_usable = 0;          // bytes check_stack allows

struct Job {
    const std::function<void()>* f;
    std::exception_ptr error;
};

void* run_job(void* arg) {
    auto* job = static_cast<Job*>(arg);
    // the frame address, not that of a local: with AddressSanitizer locals may live elsewhere
    stack_top = static_cast<const char*>(__builtin_frame_address(0));
    stack_usable = kStackBytes - kStackReserve;
    try {
        (*job->f)();
    } catch (...) {
        job->error = std::current_exception();
    }
    return nullptr;
}

}  // namespace

void run_on_big_stack(const std::function<void()>& f) {
    if (stack_top) {  // already on the big stack
        f();
        return;
    }
    Job job{&f, nullptr};
    pthread_attr_t attr;
    pthread_t thread;
    bool started = pthread_attr_init(&attr) == 0 && pthread_attr_setstacksize(&attr, kStackBytes) == 0 &&
                   pthread_create(&thread, &attr, run_job, &job) == 0;
    pthread_attr_destroy(&attr);
    if (!started) {  // no thread (resources exhausted): on this stack, without check_stack
        f();
        return;
    }
    pthread_join(thread, nullptr);
    if (job.error) std::rethrow_exception(job.error);
}

void check_stack(Span span) {
    if (!stack_top) return;
    const char* here = static_cast<const char*>(__builtin_frame_address(0));
    // the stack grows downward
    if (here<stack_top&& static_cast<size_t>(stack_top - here)> stack_usable) {
        fail("the program is nested too deeply (the compiler's stack is used up)", span);
    }
}

}  // namespace cpp2c
