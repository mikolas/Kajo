#ifndef KAJO_WEB_CEF_OVERLAY_REAPER_H
#define KAJO_WEB_CEF_OVERLAY_REAPER_H

#include <cstdint>
#include <functional>
#include <memory>
#include <unordered_map>
#include <unordered_set>
#include <utility>

#include "include/cef_browser.h"
#include "include/cef_task.h"
#include "include/views/cef_browser_view.h"
#include "include/views/cef_window.h"
#include "include/views/cef_window_delegate.h"

namespace kajo_web {

/* Idle grace period before a hidden lazy overlay CefBrowserView is detached
 * and destroyed while its pre-attached CefPanel host remains in the window. */
constexpr int64_t kOverlayIdleGraceMs = 50000;

class OverlayReaperTask : public CefTask {
public:
  explicit OverlayReaperTask(std::function<void()> fn) : fn_(std::move(fn)) {}
  void Execute() override {
    if (fn_) fn_();
  }

private:
  std::function<void()> fn_;
  IMPLEMENT_REFCOUNTING(OverlayReaperTask);
};

/* Hidden 1x1 Alloy window used to host a detached CefBrowserView long enough
 * for CloseBrowser(true) -> DoClose(false) -> CloseHostWindow() ->
 * OnWindowDestroyed() -> DestroyBrowser() -> OnBeforeClose() to terminate the
 * Chromium renderer process without closing the main browser/webapp CefWindow. */
class DetachedViewReaperWindowDelegate : public CefWindowDelegate {
public:
  DetachedViewReaperWindowDelegate(CefRefPtr<CefBrowserView> view,
                                   CefRefPtr<CefBrowser> browser)
      : view_(std::move(view)), browser_(std::move(browser)) {}

  cef_runtime_style_t GetWindowRuntimeStyle() override { return CEF_RUNTIME_STYLE_ALLOY; }
  bool IsFrameless(CefRefPtr<CefWindow> /*window*/) override { return true; }
  CefRect GetInitialBounds(CefRefPtr<CefWindow> /*window*/) override { return CefRect(0, 0, 1, 1); }
  bool CanClose(CefRefPtr<CefWindow> /*window*/) override { return true; }

  void OnWindowCreated(CefRefPtr<CefWindow> window) override {
    win_ = window;
    if (view_) {
      window->AddChildView(view_);
    }
    CefRefPtr<CefBrowser> b = browser_;
    if (!b && view_) b = view_->GetBrowser();
    if (b && b->GetHost()) {
      b->GetHost()->CloseBrowser(true);
      CefRefPtr<DetachedViewReaperWindowDelegate> self(this);
      CefPostDelayedTask(TID_UI, new OverlayReaperTask([self]() {
        if (self->win_ && !self->win_->IsClosed()) {
          self->win_->Close();
        }
      }), 1500);
    } else {
      window->Close();
    }
  }

  void OnWindowDestroyed(CefRefPtr<CefWindow> /*window*/) override {
    view_ = nullptr;
    browser_ = nullptr;
    win_ = nullptr;
  }

private:
  CefRefPtr<CefBrowserView> view_;
  CefRefPtr<CefBrowser> browser_;
  CefRefPtr<CefWindow> win_;
  IMPLEMENT_REFCOUNTING(DetachedViewReaperWindowDelegate);
};

/* Safely destroys a CefBrowserView that has already been removed from its
 * parent panel/container, without closing the owning main CefWindow. */
inline void ReapDetachedBrowserView(CefRefPtr<CefBrowserView> view,
                                    CefRefPtr<CefBrowser> browser,
                                    bool window_closing) {
  if (!browser && view) browser = view->GetBrowser();
  if (window_closing) {
    view = nullptr;
    if (browser && browser->GetHost()) {
      browser->GetHost()->CloseBrowser(true);
    }
    return;
  }
  if (view) {
    CefRefPtr<CefBrowser> fallback_browser = browser;
    CefRefPtr<DetachedViewReaperWindowDelegate> reaper(
        new DetachedViewReaperWindowDelegate(std::move(view), std::move(browser)));
    CefRefPtr<CefWindow> rw = CefWindow::CreateTopLevelWindow(reaper);
    if (!rw && fallback_browser && fallback_browser->GetHost()) {
      fallback_browser->GetHost()->CloseBrowser(true);
    }
  } else if (browser && browser->GetHost()) {
    browser->GetHost()->CloseBrowser(true);
  }
}

/* Shared per-window idle grace-period scheduler for lazy overlay slots.
 * Keeps per-slot generation counters so repeated hide/layout calls do not
 * reset an already-running idle timer and re-show/teardown cancels cleanly. */
class IdleOverlayReaper {
public:
  IdleOverlayReaper() : state_(std::make_shared<State>()) {}

  void Schedule(int slot, int64_t delay_ms, std::function<void()> on_reap) {
    if (!state_ || state_->stopped) return;
    if (state_->scheduled.find(slot) != state_->scheduled.end()) return;
    state_->scheduled.insert(slot);
    const uint64_t gen = ++state_->gens[slot];
    std::shared_ptr<State> st = state_;
    CefPostDelayedTask(TID_UI, new OverlayReaperTask([st, slot, gen, cb = std::move(on_reap)]() {
      if (st->stopped) return;
      auto it = st->gens.find(slot);
      if (it == st->gens.end() || it->second != gen) return;
      st->scheduled.erase(slot);
      if (cb) cb();
    }), delay_ms);
  }

  void Cancel(int slot) {
    if (!state_) return;
    ++state_->gens[slot];
    state_->scheduled.erase(slot);
  }

  void CancelAll() {
    if (!state_) return;
    state_->stopped = true;
    state_->scheduled.clear();
    for (auto& kv : state_->gens) {
      ++kv.second;
    }
  }

private:
  struct State {
    bool stopped = false;
    std::unordered_map<int, uint64_t> gens;
    std::unordered_set<int> scheduled;
  };

  std::shared_ptr<State> state_;
};

}  // namespace kajo_web

#endif  // KAJO_WEB_CEF_OVERLAY_REAPER_H
