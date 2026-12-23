// Out-of-tree replacement for DXVK's src/util/sync/sync_recursive.cpp (the D3D9 device lock).
//
// D3DCREATE_MULTITHREADED makes DXVK take this lock in every D3D9 call, about 5,600 times per frame in FF13.
// Upstream identifies the owner with dxvk::this_thread::get_id(), a thread_local that minSdk 28 turns into an
// emulated TLS lookup. The thread pointer register identifies the thread just as well and costs one instruction.

#include "../util/sync/sync_recursive.h"
#include "../util/sync/sync_spinlock.h"

namespace dxvk::sync {

  namespace {
    /* bionic gives every thread its own mapping for the control block, so no two live threads share a page. The low
     * 32 bits of the page number cover 16 TiB, far more than the address range Android maps threads in. */
    inline uint32_t ownerId() {
#if defined(__aarch64__)
      return uint32_t(reinterpret_cast<uintptr_t>(__builtin_thread_pointer()) >> 12);
#else
      return dxvk::this_thread::get_id();
#endif
    }
  }


  void RecursiveSpinlock::lock() {
    if (likely(try_lock()))
      return;
    spin(2000, [this] { return try_lock(); });
  }


  void RecursiveSpinlock::unlock() {
    if (likely(m_counter == 0))
      m_owner.store(0, std::memory_order_release);
    else
      m_counter -= 1;
  }


  bool RecursiveSpinlock::try_lock() {
    const uint32_t threadId = ownerId();
    uint32_t expected = 0;

    if (likely(m_owner.compare_exchange_strong(expected, threadId,
        std::memory_order_acquire, std::memory_order_relaxed)))
      return true;

    if (expected != threadId)
      return false;

    m_counter += 1;
    return true;
  }

}
