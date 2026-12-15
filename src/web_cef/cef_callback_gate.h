#ifndef KAJO_WEB_CEF_CALLBACK_GATE_H
#define KAJO_WEB_CEF_CALLBACK_GATE_H

#include <atomic>

namespace kajo_web {

/* Lifetime token for marshaling worker-thread callbacks back to a UI-owned
 * target (such as KajoBrowserWindow) without ever touching the target's
 * refcount off TID_UI.
 *
 * Threading contract:
 *  - Worker threads hold only std::shared_ptr<CallbackGate<T>> and may read
 *    alive (acquire) as a fast-path filter before posting to TID_UI.
 *  - Detach() and GetIfAlive() MUST be called strictly on the target's owning
 *    thread (TID_UI). */
template <typename T>
struct CallbackGate {
  explicit CallbackGate(T* ptr) : target(ptr), alive(ptr != nullptr) {}

  void Detach() {
    alive.store(false, std::memory_order_release);
    target = nullptr;
  }

  T* GetIfAlive() const {
    return alive.load(std::memory_order_acquire) ? target : nullptr;
  }

  T* target = nullptr;
  std::atomic<bool> alive{false};
};

}  // namespace kajo_web

#endif  // KAJO_WEB_CEF_CALLBACK_GATE_H
