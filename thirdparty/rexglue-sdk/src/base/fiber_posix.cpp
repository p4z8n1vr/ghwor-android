#if defined(__APPLE__) && !defined(_XOPEN_SOURCE)
// Darwin exposes ucontext only with a feature level set before <ucontext.h>.
#define _XOPEN_SOURCE 700
#endif

#include <rex/platform.h>
#if REX_PLATFORM_LINUX || REX_PLATFORM_MAC

#include <rex/platform/thread.h>

#if defined(__APPLE__)
#pragma clang diagnostic ignored "-Wdeprecated-declarations"  // Darwin deprecates the ucontext API
#endif

#include <cassert>
#include <cstdlib>
#include <memory>

namespace rex::platform {

namespace {
thread_local Fiber* g_current_fiber = nullptr;

#if REX_PLATFORM_ANDROID
#if !defined(__aarch64__)
#error "Android fiber backend requires AArch64"
#endif

// Save the AAPCS64 nonvolatile registers and restore a suspended call.
// Android reserves x18; leave it untouched. Switch only within one thread.
__attribute__((naked, noinline))
void AndroidSwapContext(std::uint64_t*, const std::uint64_t*) {
  asm volatile(
      "stp x19, x20, [x0, #0]\n"
      "stp x21, x22, [x0, #16]\n"
      "stp x23, x24, [x0, #32]\n"
      "stp x25, x26, [x0, #48]\n"
      "stp x27, x28, [x0, #64]\n"
      "stp x29, x30, [x0, #80]\n"
      "mov x9, sp\n"
      "str x9, [x0, #96]\n"
      "mrs x9, fpcr\n"
      "str x9, [x0, #104]\n"
      "mrs x9, fpsr\n"
      "str x9, [x0, #112]\n"
      "stp q8, q9, [x0, #128]\n"
      "stp q10, q11, [x0, #160]\n"
      "stp q12, q13, [x0, #192]\n"
      "stp q14, q15, [x0, #224]\n"
      "ldp q8, q9, [x1, #128]\n"
      "ldp q10, q11, [x1, #160]\n"
      "ldp q12, q13, [x1, #192]\n"
      "ldp q14, q15, [x1, #224]\n"
      "ldr x9, [x1, #104]\n"
      "msr fpcr, x9\n"
      "ldr x9, [x1, #112]\n"
      "msr fpsr, x9\n"
      "ldp x19, x20, [x1, #0]\n"
      "ldp x21, x22, [x1, #16]\n"
      "ldp x23, x24, [x1, #32]\n"
      "ldp x25, x26, [x1, #48]\n"
      "ldp x27, x28, [x1, #64]\n"
      "ldp x29, x30, [x1, #80]\n"
      "ldr x9, [x1, #96]\n"
      "mov sp, x9\n"
      "ret\n");
}
#endif
}  // namespace

Fiber* Fiber::GetCurrent() {
  return g_current_fiber;
}

Fiber* Fiber::ConvertCurrentThread() {
  auto f = std::make_unique<Fiber>();
#if !REX_PLATFORM_ANDROID
  if (getcontext(&f->context_) == -1) {
    return nullptr;
  }
#endif
  f->is_thread_fiber_ = true;
  g_current_fiber = f.get();
  return f.release();
}

Fiber* Fiber::Create(size_t stack_size, void (*entry)(void*), void* arg) {
  auto f = std::make_unique<Fiber>();
  f->entry_ = entry;
  f->arg_ = arg;
  f->stack_.resize(stack_size);

#if REX_PLATFORM_ANDROID
  if (!entry || stack_size < 32) {
    return nullptr;
  }
  const auto top = reinterpret_cast<std::uintptr_t>(f->stack_.data()) + f->stack_.size();
  f->context_[11] = reinterpret_cast<std::uintptr_t>(&Fiber::Trampoline);
  f->context_[12] = top & ~std::uintptr_t{15};
  asm volatile("mrs %0, fpcr" : "=r"(f->context_[13]));
  asm volatile("mrs %0, fpsr" : "=r"(f->context_[14]));
#else
  if (getcontext(&f->context_) == -1) {
    return nullptr;
  }
  f->context_.uc_stack.ss_sp = f->stack_.data();
  f->context_.uc_stack.ss_size = f->stack_.size();
  f->context_.uc_link = nullptr;
  makecontext(&f->context_, &Fiber::Trampoline, 0);
#endif
  return f.release();
}

/*static*/ void Fiber::Trampoline() {
  Fiber* f = g_current_fiber;
  f->entry_(f->arg_);
#if REX_PLATFORM_ANDROID
  // There is no successor when a fiber entry returns unexpectedly.
  std::abort();
#endif
}

void Fiber::SwitchTo(Fiber* target) {
  Fiber* from = g_current_fiber;
  g_current_fiber = target;
#if REX_PLATFORM_ANDROID
  AndroidSwapContext(from->context_, target->context_);
#else
  swapcontext(&from->context_, &target->context_);
#endif
}

void Fiber::Destroy() {
  if (is_thread_fiber_) {
    if (g_current_fiber == this) {
      g_current_fiber = nullptr;
    }
  } else {
    assert(this != g_current_fiber && "Destroy called on the currently running fiber");
  }
  delete this;
}

}  // namespace rex::platform

#endif  // REX_PLATFORM_LINUX || REX_PLATFORM_MAC
