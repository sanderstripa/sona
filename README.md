<p align="center">
  <img src="ui/sonect-icon.png" width="150" alt="Sonect">
</p>

<h1 align="center">Sonect</h1>

<p align="center">
  A Windows browser powered by CEF and Chromium, with its own interface, built-in VPN,
  and a focus on compactness, privacy, and user control.
</p>

---

## Sonect

Sonect is an experimental browser for Windows built on Chromium and CEF.

The project grew from the idea of creating a browser where the interface does not take up half of the screen, settings are located where you expect to find them, and VPN is part of the browser itself without interfering with the Windows system proxy.

The primary branch is [`cef-chromium-import`](https://github.com/sanderstripa/sona/tree/cef-chromium-import). It tracks the Windows CEF edition.

The Gecko edition is archived in [`gecko-archive`](https://github.com/sanderstripa/sona/tree/gecko-archive). Its original branches and releases are preserved.

## What already works

### Custom interface

Sonect uses a compact top bar where tabs, the address bar, and the main actions are combined into a single space.

Two interface modes are available:

**Main** — the expanding toolbar: the tab row appears with the second tab.

**Compact** — the single-row toolbar.

Light and dark themes are supported.

### Chromium + CEF

The browser uses Chromium through Chromium Embedded Framework (CEF), while the native Sonect shell handles the window, interface, and Windows integration.

Sonect uses CEF 156.0.30 / Chromium 156.0.8078.96.
See [CEF_UPGRADE.md](CEF_UPGRADE.md) for dependency provenance, runtime checks
and the mandatory release gates.

### Profiles

Sonect supports separate profiles with independent:

- cookies;
- cache;
- web sessions;
- local site data.

An incognito mode is also available.

### Start page

You can keep the new tab page blank or specify your own URL that Sonect will open on startup.

### VPN

Sonect includes its own built-in VPN layer.

Xray and Sudoku configurations are supported.

The VPN works inside Sonect and does not change the Windows system proxy settings.

### Address bar

The address bar combines URL input and search, and uses suggestions from history, bookmarks, open tabs, and the search engine.

### History and browsing data

Use **History** in the top-toolbar context menu or **Ctrl+H** to search and filter
profile history, open visits and delete entries. **Ctrl+Shift+Delete** opens the
clearing dialog. History supports six time ranges; cookies/site data and cache
are explicitly cleared for all time. Private visits are never recorded.
See [HISTORY.md](HISTORY.md) for backend details and limitations.

### Native menus and local translation

Browser menus share Sonect's native Onest menu surface, including web-page,
link, image, media, editing, tab, bookmark and toolbar menus. It follows the
browser theme, supports nested menus and keyboard navigation, and exposes
labels and states to Windows accessibility services.

Choose **Translate to Russian** in a page menu or use the translation button
on a foreign-language page. Sonect Translate processes visible page text locally
in a Bergamot WASM worker. The first use downloads the required Mozilla model;
verified models are cached for offline use after a browser restart. Supported
routes are English → Russian, Russian → English and German → English, with
German → Russian through English. Unsupported routes are reported explicitly.

**Show original** restores text without reloading. Form values, editable text
and code are excluded. Always/never rules are saved per profile; private-tab
rules are discarded when that private tab closes. Only model files are fetched
from Mozilla's public model bucket; page text is not sent to a translation API.
See [MENU_TRANSLATE.md](MENU_TRANSLATE.md) for architecture, provenance,
limitations and verification commands.

## Download

Download the Windows x64 installer from [Latest](https://github.com/sanderstripa/sona/releases/latest).

---

Sonect is under active development.

Some Preview features may change as the project evolves.

## Release versions

[`cef/sonect/VERSION`](cef/sonect/VERSION) defines the Sonect version as
`MAJOR.MINOR.PATCH`. Increment PATCH for fixes, MINOR for feature releases and
MAJOR for a new generation. Windows executable properties append a fourth
component, `.0`. The Preview installer and GitHub release use the same Sonect
version. CEF, Chromium, Xray and Sudoku each have their own versions.
