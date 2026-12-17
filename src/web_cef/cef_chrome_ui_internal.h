#ifndef KAJO_WEB_CEF_CHROME_UI_INTERNAL_H
#define KAJO_WEB_CEF_CHROME_UI_INTERNAL_H

#include <string>

namespace kajo_web {

extern const char* const kTopbarHtml;
extern const char* const kRailHtml;
extern const char* const kPermHtml;
extern const char* const kAcHtml;
extern const char* const kOverlayHtml;
extern const char* const kCtxMenuHtml;

void ExtractPathAndQuery(const std::string& url,
                         std::string* out_host_or_path,
                         std::string* out_query);

}  // namespace kajo_web

#endif  // KAJO_WEB_CEF_CHROME_UI_INTERNAL_H
