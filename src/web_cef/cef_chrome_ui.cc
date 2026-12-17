#include "web_cef/cef_chrome_ui.h"
#include "web_cef/cef_chrome_ui_internal.h"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <sstream>

#include "include/wrapper/cef_helpers.h"
#include "web_cef/cef_site_util.h"

namespace kajo_web {

std::vector<ChromeContextMenuItem> SnapshotCefMenuModel(CefRefPtr<CefMenuModel> model,
                                                        int depth) {
  std::vector<ChromeContextMenuItem> out;
  if (!model || depth >= 4) return out;
  const size_t count = model->GetCount();
  for (size_t i = 0; i < count; ++i) {
    if (!model->IsVisibleAt(i)) continue;
    const cef_menu_item_type_t mtype = model->GetTypeAt(i);
    if (mtype == MENUITEMTYPE_NONE) continue;
    if (mtype == MENUITEMTYPE_SEPARATOR) {
      if (out.empty() || out.back().type == "separator") continue;
      ChromeContextMenuItem sep;
      sep.type = "separator";
      out.push_back(std::move(sep));
      continue;
    }

    ChromeContextMenuItem item;
    item.command_id = model->GetCommandIdAt(i);
    item.label = StripMenuMnemonic(model->GetLabelAt(i).ToString());
    item.enabled = model->IsEnabledAt(i);
    if (model->HasAcceleratorAt(i)) {
      int key_code = 0;
      bool shift = false;
      bool ctrl = false;
      bool alt = false;
      if (model->GetAcceleratorAt(i, key_code, shift, ctrl, alt)) {
        item.accel = FormatMenuAccelerator(key_code, shift, ctrl, alt);
      }
    }

    switch (mtype) {
      case MENUITEMTYPE_COMMAND:
        item.type = "command";
        break;
      case MENUITEMTYPE_CHECK:
        item.type = "check";
        item.checked = model->IsCheckedAt(i);
        break;
      case MENUITEMTYPE_RADIO:
        item.type = "radio";
        item.checked = model->IsCheckedAt(i);
        break;
      case MENUITEMTYPE_SUBMENU:
        item.type = "submenu";
        item.children = SnapshotCefMenuModel(model->GetSubMenuAt(i), depth + 1);
        if (item.children.empty()) continue;
        break;
      default:
        continue;
    }
    out.push_back(std::move(item));
  }
  while (!out.empty() && out.back().type == "separator") {
    out.pop_back();
  }
  return out;
}

ContextMenuSize EstimateContextMenuSize(const std::vector<ChromeContextMenuItem>& items,
                                          int sub_size_px,
                                          bool has_back_header) {
  size_t item_count = 0;
  size_t sep_count = 0;
  size_t max_chars = has_back_header ? 14 : 0;
  for (const auto& it : items) {
    if (it.type == "separator") {
      ++sep_count;
    } else {
      ++item_count;
      size_t chars = it.label.size();
      if (!it.accel.empty()) chars += it.accel.size() + 3;
      if (it.type == "submenu") chars += 3;
      max_chars = std::max(max_chars, chars);
    }
  }
  const ContextMenuDimensions d =
      EstimateContextMenuDimensions(item_count, sep_count, max_chars, sub_size_px, has_back_header);
  return {d.width, d.height};
}

static void AppendContextMenuItemsJson(std::ostringstream& o,
                                       const std::vector<ChromeContextMenuItem>& items) {
  o << "[";
  for (size_t i = 0; i < items.size(); ++i) {
    const auto& it = items[i];
    if (i) o << ",";
    o << "{\"type\":\"" << JsonEscape(it.type) << "\""
      << ",\"id\":" << it.command_id
      << ",\"label\":\"" << JsonEscape(it.label) << "\""
      << ",\"accel\":\"" << JsonEscape(it.accel) << "\""
      << ",\"enabled\":" << (it.enabled ? "true" : "false")
      << ",\"checked\":" << (it.checked ? "true" : "false")
      << ",\"children\":";
    AppendContextMenuItemsJson(o, it.children);
    o << "}";
  }
  o << "]";
}

std::string SerializeContextMenuPayloadJson(
    uint64_t seq,
    const std::vector<ChromeContextMenuItem>& items,
    const std::string& accent,
    const std::string& font_family,
    int font_size_px,
    int sub_size_px,
    int badge_size_px) {
  std::ostringstream o;
  o << "{\"seq\":" << seq
    << ",\"accent\":\"" << JsonEscape(SanitizeHexColor(accent, "#0078d4")) << "\""
    << ",\"font\":\"" << JsonEscape(font_family.empty() ? "Fira Code" : font_family) << "\""
    << ",\"font_size\":" << std::clamp(font_size_px, 11, 20)
    << ",\"sub_size\":" << std::clamp(sub_size_px, 10, 18)
    << ",\"badge_size\":" << std::clamp(badge_size_px, 9, 16)
    << ",\"items\":";
  AppendContextMenuItemsJson(o, items);
  o << "}";
  return o.str();
}

bool ChromeStateStore::RenderChromeAsset(const std::string& url,
                                         std::string* out_body,
                                         std::string* out_mime) const {
  std::string path, query;
  ExtractPathAndQuery(url, &path, &query);
  if (path == "ui/theme.css") {
    *out_mime = "text/css";
    *out_body = RenderThemeCss();
    return true;
  }
  if (path == "ui/topbar.html") {
    *out_mime = "text/html";
    *out_body = kTopbarHtml;
    return true;
  }
  if (path == "ui/rail.html") {
    *out_mime = "text/html";
    *out_body = kRailHtml;
    return true;
  }
  if (path == "ui/perm.html") {
    *out_mime = "text/html";
    *out_body = kPermHtml;
    return true;
  }
  if (path == "ui/ac.html") {
    *out_mime = "text/html";
    *out_body = kAcHtml;
    return true;
  }
  if (path == "ui/overlay.html") {
    *out_mime = "text/html";
    *out_body = kOverlayHtml;
    return true;
  }
  if (path == "ui/ctxmenu.html") {
    *out_mime = "text/html";
    *out_body = kCtxMenuHtml;
    return true;
  }
  if (path == "ui/state.json") {
    *out_mime = "application/json";
    *out_body = SnapshotJson();
    return true;
  }
  return false;
}

class MemoryResourceHandler : public CefResourceHandler {
public:
  MemoryResourceHandler(std::shared_ptr<ChromeStateStore> store, bool is_chrome_ui)
      : store_(std::move(store)), is_chrome_ui_(is_chrome_ui) {}

  bool Open(CefRefPtr<CefRequest> request,
            bool& handle_request,
            CefRefPtr<CefCallback> callback) override {
    handle_request = true;
    const std::string url = request->GetURL().ToString();
    if (!store_) {
      status_code_ = 503;
      mime_ = "text/plain";
      data_ = "Unavailable";
      offset_ = 0;
      return true;
    }
    bool ok = is_chrome_ui_
                  ? store_->RenderChromeAsset(url, &data_, &mime_)
                  : store_->RenderKajoPage(url, &data_, &mime_);
    if (!ok) {
      status_code_ = 404;
      mime_ = "text/plain";
      data_ = "Not found: " + url;
    } else {
      status_code_ = 200;
    }
    offset_ = 0;
    return true;
  }

  void GetResponseHeaders(CefRefPtr<CefResponse> response,
                          int64_t& response_length,
                          CefString& redirectUrl) override {
    response->SetStatus(status_code_);
    response->SetMimeType(mime_);
    response->SetCharset("utf-8");
    CefResponse::HeaderMap hdrs;
    hdrs.emplace("Cache-Control", "no-store");
    hdrs.emplace("X-Content-Type-Options", "nosniff");
    if (is_chrome_ui_) {
      hdrs.emplace("Content-Security-Policy",
                   "default-src 'self' 'unsafe-inline'; "
                   "img-src * data: blob:; "
                   "style-src 'self' 'unsafe-inline'; "
                   "script-src 'self' 'unsafe-inline';");
    } else {
      hdrs.emplace("Content-Security-Policy",
                   "default-src 'none'; "
                   "style-src 'unsafe-inline'; "
                   "script-src 'unsafe-inline'; "
                   "img-src data:; "
                   "form-action kajo:;");
    }
    response->SetHeaderMap(hdrs);
    response_length = static_cast<int64_t>(data_.size());
  }

  bool Read(void* data_out,
            int bytes_to_read,
            int& bytes_read,
            CefRefPtr<CefResourceReadCallback> callback) override {
    if (offset_ >= data_.size()) {
      bytes_read = 0;
      return false;
    }
    size_t avail = data_.size() - offset_;
    size_t take = std::min(avail, static_cast<size_t>(bytes_to_read));
    memcpy(data_out, data_.data() + offset_, take);
    offset_ += take;
    bytes_read = static_cast<int>(take);
    return true;
  }

  void Cancel() override {}

private:
  std::shared_ptr<ChromeStateStore> store_;
  bool is_chrome_ui_;
  std::string data_;
  std::string mime_ = "text/html";
  int status_code_ = 200;
  size_t offset_ = 0;

  IMPLEMENT_REFCOUNTING(MemoryResourceHandler);
};

class KajoSchemeHandlerFactory : public CefSchemeHandlerFactory {
public:
  KajoSchemeHandlerFactory(std::shared_ptr<ChromeStateStore> store, bool is_chrome_ui)
      : store_(std::move(store)), is_chrome_ui_(is_chrome_ui) {}

  CefRefPtr<CefResourceHandler> Create(CefRefPtr<CefBrowser> browser,
                                       CefRefPtr<CefFrame> frame,
                                       const CefString& scheme_name,
                                       CefRefPtr<CefRequest> request) override {
    return new MemoryResourceHandler(store_, is_chrome_ui_);
  }

private:
  std::shared_ptr<ChromeStateStore> store_;
  bool is_chrome_ui_;

  IMPLEMENT_REFCOUNTING(KajoSchemeHandlerFactory);
};

void RegisterKajoSchemeHandlers(CefRefPtr<CefRequestContext> ctx,
                                std::shared_ptr<ChromeStateStore> store) {
  if (!ctx || !store) return;
  ctx->RegisterSchemeHandlerFactory("kajo-chrome", "", new KajoSchemeHandlerFactory(store, true));
  ctx->RegisterSchemeHandlerFactory("kajo", "", new KajoSchemeHandlerFactory(store, false));
}

void RegisterKajoCustomSchemes(CefRawPtr<CefSchemeRegistrar> registrar) {
  registrar->AddCustomScheme(
      "kajo-chrome",
      CEF_SCHEME_OPTION_STANDARD |
      CEF_SCHEME_OPTION_SECURE |
      CEF_SCHEME_OPTION_CORS_ENABLED |
      CEF_SCHEME_OPTION_FETCH_ENABLED |
      CEF_SCHEME_OPTION_DISPLAY_ISOLATED);
  registrar->AddCustomScheme(
      "kajo",
      CEF_SCHEME_OPTION_STANDARD |
      CEF_SCHEME_OPTION_SECURE |
      CEF_SCHEME_OPTION_DISPLAY_ISOLATED);
}

}  // namespace kajo_web
