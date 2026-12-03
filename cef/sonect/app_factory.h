#pragma once

#include "include/cef_app.h"

namespace sonect {
CefRefPtr<CefApp> CreateBrowserApp();
CefRefPtr<CefApp> CreateRendererApp();
CefRefPtr<CefApp> CreateOtherApp();
}
