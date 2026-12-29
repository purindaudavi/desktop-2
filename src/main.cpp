// Desktop 2 - a second desktop that opens full screen over the normal one.
// The icons are Windows' own folder view (the same control the real desktop uses),
// hosted over the wallpaper of whichever Win+Tab desktop is active.
#define UNICODE
#define _UNICODE
#define NOMINMAX
#define _WIN32_WINNT 0x0A00
#include <windows.h>
#include <windowsx.h>
#include <shlobj.h>
#include <shellapi.h>
#include <shlwapi.h>
#include <shdispid.h>
#include <exdisp.h>
#include <commctrl.h>
#include <wincodec.h>
#include <dwmapi.h>
#include <propvarutil.h>
#include <wrl/client.h>
#include <string>
#include <vector>
#include <map>
#include <set>
#include <list>
#include <algorithm>
#include <cstdio>
#include "resource.h"
using Microsoft::WRL::ComPtr;
using std::wstring;

#pragma comment(lib, "user32")
#pragma comment(lib, "gdi32")
#pragma comment(lib, "shell32")
#pragma comment(lib, "shlwapi")
#pragma comment(lib, "ole32")
#pragma comment(lib, "oleaut32")
#pragma comment(lib, "uuid")
#pragma comment(lib, "comctl32")
#pragma comment(lib, "advapi32")
#pragma comment(lib, "windowscodecs")
#pragma comment(lib, "propsys")
#pragma comment(lib, "dwmapi")

enum { WM_APP_OPEN = WM_APP + 1, WM_APP_WALL, WM_APP_READY };
enum { TIMER_SAVE = 1, TIMER_FALLBACK, TIMER_WALL, TIMER_MOVED };
static ULONGLONG g_refreshing;                                     // when the view last emptied itself to list the files again

static const wchar_t* BACK_NAME = L"Back to Desktop.lnk";

static HWND g_wnd, g_def, g_lv;
static HANDLE g_mutex; static LONG g_refs; static ComPtr<IUnknown> g_procRef;
static bool g_windowed, g_ready, g_allowRaise;
static wstring g_store, g_layoutFile, g_log;
static ComPtr<IExplorerBrowser> g_eb;
static ComPtr<IShellView> g_view;
static std::map<wstring, POINT> g_saved;

static void Log(const wchar_t* f, ...) {
    if (g_log.empty()) return;
    va_list a; va_start(a, f);
    if (FILE* h = _wfopen(g_log.c_str(), L"a, ccs=UTF-8")) {
        fwprintf(h, L"%llu ", GetTickCount64()); vfwprintf(h, f, a); fputwc(L'\n', h); fclose(h);
    }
    va_end(a);
}

// ---------------------------------------------------------------- real desktop look (read only)
struct Look { int icon = 48; int cx = 0, cy = 0; DWORD lvex = 0; DWORD flags = 0; bool ok = false; } g_look;

static void ReadLook() {
    ComPtr<IShellWindows> sw;
    if (SUCCEEDED(CoCreateInstance(CLSID_ShellWindows, nullptr, CLSCTX_ALL, IID_PPV_ARGS(&sw)))) {
        VARIANT loc, empty; VariantInit(&loc); VariantInit(&empty);
        loc.vt = VT_I4; loc.lVal = CSIDL_DESKTOP;
        long h = 0; ComPtr<IDispatch> disp;
        if (sw->FindWindowSW(&loc, &empty, SWC_DESKTOP, &h, SWFO_NEEDDISPATCH, &disp) == S_OK && disp) {
            ComPtr<IServiceProvider> sp; ComPtr<IShellBrowser> sb; ComPtr<IShellView> sv; ComPtr<IFolderView2> fv;
            if (SUCCEEDED(disp.As(&sp)) && SUCCEEDED(sp->QueryService(SID_STopLevelBrowser, IID_PPV_ARGS(&sb)))
                && SUCCEEDED(sb->QueryActiveShellView(&sv)) && SUCCEEDED(sv.As(&fv))) {
                FOLDERVIEWMODE m; int sz = 0;
                if (SUCCEEDED(fv->GetViewModeAndIconSize(&m, &sz)) && sz > 0) g_look.icon = sz;
                fv->GetCurrentFolderFlags(&g_look.flags);
                HWND def = nullptr;
                if (SUCCEEDED(sv->GetWindow(&def))) {
                    if (HWND lv = FindWindowExW(def, nullptr, L"SysListView32", nullptr)) {
                        DWORD sp2 = (DWORD)SendMessageW(lv, LVM_GETITEMSPACING, FALSE, 0);
                        g_look.cx = LOWORD(sp2); g_look.cy = HIWORD(sp2);
                        g_look.lvex = (DWORD)SendMessageW(lv, LVM_GETEXTENDEDLISTVIEWSTYLE, 0, 0);
                        g_look.ok = true;
                    }
                }
            }
        }
    }
    Log(L"look icon=%d spacing=%dx%d lvex=%08X flags=%08X ok=%d", g_look.icon, g_look.cx, g_look.cy, g_look.lvex, g_look.flags, g_look.ok);
}

// ---------------------------------------------------------------- wallpaper
struct Wall { wstring key; HBITMAP bmp; int w, h; };
static std::list<Wall> g_walls;      // most recent first, small cache so switching back is instant
static HBITMAP g_bmp; static int g_bw, g_bh;

static wstring RegStr(HKEY root, const wchar_t* key, const wchar_t* val) {
    wchar_t b[1024]; DWORD n = sizeof b;
    return RegGetValueW(root, key, val, RRF_RT_REG_SZ | RRF_RT_REG_EXPAND_SZ, nullptr, b, &n) == ERROR_SUCCESS ? b : L"";
}
#ifndef D2_TEST
static const wchar_t* VD_KEY = L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\VirtualDesktops";
#else
static wstring g_id, g_vd = L"Software\\Desktop2Test\\VirtualDesktops"; static const wchar_t* VD_KEY = g_vd.c_str();
#endif

static wstring CurrentWallpaperPath() {
    wstring p; GUID g; DWORD n = sizeof g;
    if (RegGetValueW(HKEY_CURRENT_USER, VD_KEY, L"CurrentVirtualDesktop", RRF_RT_REG_BINARY, nullptr, &g, &n) == ERROR_SUCCESS && n == sizeof g) {
        wchar_t s[64]; StringFromGUID2(g, s, 64);
        p = RegStr(HKEY_CURRENT_USER, (wstring(VD_KEY) + L"\\Desktops\\" + s).c_str(), L"Wallpaper");
    }
    if (p.empty()) { wchar_t b[MAX_PATH * 2] = L""; SystemParametersInfoW(SPI_GETDESKWALLPAPER, MAX_PATH * 2, b, 0); p = b; }
    if (!p.empty() && !PathFileExistsW(p.c_str())) {
        // The picture was moved or deleted: use the copy Windows keeps of what is on screen now.
        wchar_t b[MAX_PATH]; ExpandEnvironmentStringsW(L"%APPDATA%\\Microsoft\\Windows\\Themes\\TranscodedWallpaper", b, MAX_PATH);
        p = PathFileExistsW(b) ? b : L"";
    }
    return p;
}

static HBITMAP NewDib(int w, int h, void** bits) {
    BITMAPINFO bi = { { sizeof(BITMAPINFOHEADER), w, -h, 1, 32, BI_RGB } };
    return CreateDIBSection(nullptr, &bi, DIB_RGB_COLORS, bits, nullptr, 0);
}

static HBITMAP RenderWall(const wstring& path, int style, bool tile, int W, int H) {
    void* bits; HBITMAP out = NewDib(W, H, &bits); if (!out) return nullptr;
    HDC dc = CreateCompatibleDC(nullptr); HGDIOBJ old = SelectObject(dc, out);
    RECT all = { 0, 0, W, H }; FillRect(dc, &all, GetSysColorBrush(COLOR_BACKGROUND));
    ComPtr<IWICImagingFactory> f; ComPtr<IWICBitmapDecoder> d; ComPtr<IWICBitmapFrameDecode> fr;
    if (!path.empty() && SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&f)))
        && SUCCEEDED(f->CreateDecoderFromFilename(path.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnDemand, &d))
        && SUCCEEDED(d->GetFrame(0, &fr))) {
        ComPtr<IWICBitmapSource> src = fr;
        ComPtr<IWICMetadataQueryReader> mq;                       // phone photos carry a rotation flag
        if (SUCCEEDED(fr->GetMetadataQueryReader(&mq))) {
            PROPVARIANT v; PropVariantInit(&v);
            if (SUCCEEDED(mq->GetMetadataByName(L"/app1/ifd/{ushort=274}", &v)) && v.vt == VT_UI2) {
                WICBitmapTransformOptions t = v.uiVal == 3 ? WICBitmapTransformRotate180 : v.uiVal == 6 ? WICBitmapTransformRotate90
                    : v.uiVal == 8 ? WICBitmapTransformRotate270 : WICBitmapTransformRotate0;
                ComPtr<IWICBitmapFlipRotator> r; ComPtr<IWICBitmap> mem;
                if (t != WICBitmapTransformRotate0 && SUCCEEDED(f->CreateBitmapFromSource(src.Get(), WICBitmapCacheOnLoad, &mem))
                    && SUCCEEDED(f->CreateBitmapFlipRotator(&r)) && SUCCEEDED(r->Initialize(mem.Get(), t))) src = r;
            }
            PropVariantClear(&v);
        }
        UINT iw = 0, ih = 0; src->GetSize(&iw, &ih);
        double sx = (double)W / iw, sy = (double)H / ih; int tw = iw, th = ih;
        if (style == 2) { tw = W; th = H; }
        else if (style == 6) { double s = std::min(sx, sy); tw = (int)(iw * s + .5); th = (int)(ih * s + .5); }
        else if (style == 10 || style == 22) { double s = std::max(sx, sy); tw = (int)(iw * s + .5); th = (int)(ih * s + .5); }
        ComPtr<IWICBitmapScaler> sc; ComPtr<IWICFormatConverter> cv;
        if (iw && ih && SUCCEEDED(f->CreateBitmapScaler(&sc))
            && SUCCEEDED(sc->Initialize(src.Get(), tw, th, WICBitmapInterpolationModeHighQualityCubic))
            && SUCCEEDED(f->CreateFormatConverter(&cv))
            && SUCCEEDED(cv->Initialize(sc.Get(), GUID_WICPixelFormat32bppBGR, WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom))) {
            // Only the visible part is decoded into memory.
            int x = tile ? 0 : (W - tw) / 2, y = tile ? 0 : (H - th) / 2;
            WICRect rc = { std::max(0, -x), std::max(0, -y), std::min(tw, W), std::min(th, H) };
            void* b2; HBITMAP part = NewDib(rc.Width, rc.Height, &b2);
            if (part && SUCCEEDED(cv->CopyPixels(&rc, rc.Width * 4, rc.Width * 4 * rc.Height, (BYTE*)b2))) {
                HDC s = CreateCompatibleDC(nullptr); HGDIOBJ o2 = SelectObject(s, part);
                if (tile) { for (int ty = 0; ty < H; ty += rc.Height) for (int tx = 0; tx < W; tx += rc.Width) BitBlt(dc, tx, ty, rc.Width, rc.Height, s, 0, 0, SRCCOPY); }
                else BitBlt(dc, std::max(0, x), std::max(0, y), rc.Width, rc.Height, s, 0, 0, SRCCOPY);
                SelectObject(s, o2); DeleteDC(s);
            }
            if (part) DeleteObject(part);
        }
    }
    GdiFlush(); SelectObject(dc, old); DeleteDC(dc);
    return out;
}

static void LoadWall() {
    RECT r; GetClientRect(g_wnd, &r); if (r.right <= 0 || r.bottom <= 0) return;
    wstring path = CurrentWallpaperPath();
    int style = _wtoi(RegStr(HKEY_CURRENT_USER, L"Control Panel\\Desktop", L"WallpaperStyle").c_str());
    bool tile = RegStr(HKEY_CURRENT_USER, L"Control Panel\\Desktop", L"TileWallpaper") == L"1";
    WIN32_FILE_ATTRIBUTE_DATA fa = {}; if (!path.empty()) GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &fa);
    wchar_t k[1400]; swprintf_s(k, L"%s|%d|%d|%ld|%ld|%u|%u|%u|%u", path.c_str(), style, tile, r.right, r.bottom,
        fa.ftLastWriteTime.dwHighDateTime, fa.ftLastWriteTime.dwLowDateTime, fa.nFileSizeLow, (unsigned)GetSysColor(COLOR_BACKGROUND));
    if (!g_walls.empty() && g_walls.front().key == k) return;
    auto it = std::find_if(g_walls.begin(), g_walls.end(), [&](const Wall& w) { return w.key == k; });
    ULONGLONG t = GetTickCount64();
    if (it != g_walls.end()) g_walls.splice(g_walls.begin(), g_walls, it);
    else {
        HBITMAP b = RenderWall(path, style, tile, r.right, r.bottom); if (!b) return;
        g_walls.push_front({ k, b, (int)r.right, (int)r.bottom });
        while (g_walls.size() > 4) { DeleteObject(g_walls.back().bmp); g_walls.pop_back(); }
    }
    g_bmp = g_walls.front().bmp; g_bw = r.right; g_bh = r.bottom;
    Log(L"wallpaper %s (%llu ms)", path.c_str(), GetTickCount64() - t);
    RedrawWindow(g_wnd, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN);
}

static void PaintWall(HWND h, HDC dc) {
    if (!g_bmp) return;
    POINT o = { 0, 0 }; MapWindowPoints(h, g_wnd, &o, 1);
    RECT c; if (GetClipBox(dc, &c) == ERROR || IsRectEmpty(&c)) GetClientRect(h, &c);
    HDC s = CreateCompatibleDC(dc); HGDIOBJ old = SelectObject(s, g_bmp);
    BitBlt(dc, c.left, c.top, c.right - c.left, c.bottom - c.top, s, c.left + o.x, c.top + o.y, SRCCOPY);
    SelectObject(s, old); DeleteDC(s);
}

// Wakes the window when the active Win+Tab desktop, or its picture, changes.
static DWORD WINAPI WatchThread(void*) {
    HKEY k; if (RegOpenKeyExW(HKEY_CURRENT_USER, VD_KEY, 0, KEY_NOTIFY | KEY_READ, &k)) return 0;
    while (RegNotifyChangeKeyValue(k, TRUE, REG_NOTIFY_CHANGE_LAST_SET | REG_NOTIFY_CHANGE_NAME, nullptr, FALSE) == ERROR_SUCCESS)
        PostMessageW(g_wnd, WM_APP_WALL, 0, 0);
    RegCloseKey(k); return 0;
}

// ---------------------------------------------------------------- icon positions
static void LoadLayout() {
    if (FILE* h = _wfopen(g_layoutFile.c_str(), L"r, ccs=UTF-8")) {
        wchar_t line[1200];
        while (fgetws(line, 1200, h)) {
            int x, y, n = 0;
            if (swscanf_s(line, L"%d\t%d\t%n", &x, &y, &n) >= 2 && n) {
                wstring name = line + n; while (!name.empty() && (name.back() == L'\n' || name.back() == L'\r')) name.pop_back();
                if (!name.empty()) g_saved[name] = { x, y };
            }
        }
        fclose(h);
    }
    Log(L"layout loaded: %zu", g_saved.size());
}

struct Item { PITEMID_CHILD pidl; wstring name; POINT pt; };
static std::vector<Item> ReadItems() {
    std::vector<Item> v; ComPtr<IFolderView> fv; ComPtr<IShellFolder> sf;
    if (!g_view || FAILED(g_view.As(&fv)) || FAILED(fv->GetFolder(IID_PPV_ARGS(&sf)))) return v;
    int n = 0; fv->ItemCount(SVGIO_ALLVIEW, &n);
    for (int i = 0; i < n; i++) {
        Item it = {}; if (FAILED(fv->Item(i, &it.pidl))) continue;
        STRRET s; wchar_t b[MAX_PATH * 2] = L"";
        if (SUCCEEDED(sf->GetDisplayNameOf(it.pidl, SHGDN_FORPARSING | SHGDN_INFOLDER, &s))) StrRetToBufW(&s, it.pidl, b, MAX_PATH * 2);
        it.name = b; fv->GetItemPosition(it.pidl, &it.pt); v.push_back(it);
    }
    return v;
}
static void FreeItems(std::vector<Item>& v) { for (auto& i : v) CoTaskMemFree(i.pidl); v.clear(); }

static void SaveLayout() {
    if (!g_ready) return;
    if (g_refreshing && GetTickCount64() - g_refreshing < 5000) return;   // half listed, positions are not real yet
    g_refreshing = 0;
    auto v = ReadItems(); std::map<wstring, POINT> now;
    for (auto& i : v) now[i.name] = i.pt;
    FreeItems(v);
    bool same = now.size() == g_saved.size() && std::equal(now.begin(), now.end(), g_saved.begin(),
        [](auto& a, auto& b) { return a.first == b.first && a.second.x == b.second.x && a.second.y == b.second.y; });
    if (same) return;
    for (auto& i : g_saved) if (!now.count(i.first) && !(GetFileAttributesW((g_store + L"\\" + i.first).c_str()) & (FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM))) return;   // still listing (a missing file has every bit set)
    wstring tmp = g_layoutFile + L".tmp";
    if (FILE* h = _wfopen(tmp.c_str(), L"w, ccs=UTF-8")) {
        for (auto& i : now) fwprintf(h, L"%d\t%d\t%s\n", i.second.x, i.second.y, i.first.c_str());
        bool good = !ferror(h); if (fclose(h)) good = false;
        if (good && MoveFileExW(tmp.c_str(), g_layoutFile.c_str(), MOVEFILE_REPLACE_EXISTING)) { g_saved = now; Log(L"layout saved: %zu", now.size()); }
    }
}

// Put every known icon back where it was; new ones take the next free cells, top to bottom like the real desktop.
static void ApplyLayout() {
    auto v = ReadItems(); if (v.empty()) return;
    ComPtr<IFolderView> fv; g_view.As(&fv);
    RECT r; GetClientRect(g_lv, &r);
    POINT sp = {}; fv->GetSpacing(&sp); if (sp.x < 20) sp.x = 115; if (sp.y < 20) sp.y = 154;
    int cols = std::max(1L, r.right / sp.x), rows = std::max(1L, r.bottom / sp.y);
    POINT org = v[0].pt; for (auto& i : v) { org.x = std::min(org.x, i.pt.x); org.y = std::min(org.y, i.pt.y); }
    org.x = ((org.x % sp.x) + sp.x) % sp.x; org.y = ((org.y % sp.y) + sp.y) % sp.y;
    std::set<std::pair<int, int>> used; std::vector<Item*> fresh;
    std::vector<PCUITEMID_CHILD> ids; std::vector<POINT> pts;
    auto cell = [&](POINT p) { return std::make_pair((int)((p.x - org.x + sp.x / 2) / sp.x), (int)((p.y - org.y + sp.y / 2) / sp.y)); };
    for (auto& i : v) {
        auto s = g_saved.find(i.name);
        if (s != g_saved.end() && s->second.x >= 0 && s->second.y >= 0 && s->second.x < r.right - 20 && s->second.y < r.bottom - 20) {
            used.insert(cell(s->second)); ids.push_back(i.pidl); pts.push_back(s->second);
        } else if (_wcsicmp(i.name.c_str(), BACK_NAME) == 0) fresh.insert(fresh.begin(), &i);
        else fresh.push_back(&i);
    }
    int c = 0, w = 0;
    for (auto* i : fresh) {
        while (used.count({ c, w })) if (++w >= rows) { w = 0; c++; }
        used.insert({ c, w }); ids.push_back(i->pidl); pts.push_back({ org.x + c * sp.x, org.y + w * sp.y });
    }
    HRESULT hr = fv->SelectAndPositionItems((UINT)ids.size(), ids.data(), pts.data(), SVSI_POSITIONITEM | SVSI_NOTAKEFOCUS);
    Log(L"layout applied %zu items (%zu new) grid %dx%d spacing %ldx%ld org %ld,%ld hr=%08X", ids.size(), fresh.size(), cols, rows, sp.x, sp.y, org.x, org.y, hr);
    FreeItems(v);
}

// ---------------------------------------------------------------- moving files dropped on the icon
static bool SamePath(const wstring& a, const wstring& b) { return CompareStringOrdinal(a.c_str(), -1, b.c_str(), -1, TRUE) == CSTR_EQUAL; }
static wstring Full(const wstring& p) { wchar_t b[32768]; DWORD n = GetFullPathNameW(p.c_str(), 32768, b, nullptr); wstring s = (n && n < 32768) ? b : p; while (s.size() > 3 && s.back() == L'\\') s.pop_back(); return s; }

static int MoveInto(const std::vector<wstring>& files, const wstring& dest) {
    ComPtr<IFileOperation> op; ComPtr<IShellItem> to;
    if (FAILED(CoCreateInstance(CLSID_FileOperation, nullptr, CLSCTX_ALL, IID_PPV_ARGS(&op)))
        || FAILED(SHCreateItemFromParsingName(dest.c_str(), nullptr, IID_PPV_ARGS(&to)))) return 1;
    op->SetOperationFlags(FOF_ALLOWUNDO | FOF_NOCONFIRMMKDIR | FOFX_ADDUNDORECORD | FOFX_SHOWELEVATIONPROMPT);
    int n = 0; wstring d = Full(dest);
    for (auto& f0 : files) {
        if (!PathFileExistsW(f0.c_str())) continue;               // This PC, Recycle Bin and the like
        wstring f = Full(f0), parent = f.substr(0, f.find_last_of(L'\\')), leaf = PathFindFileNameW(f.c_str());
        if (SamePath(parent, d) || SamePath(f, d) || SamePath(f, g_store) || SamePath(leaf, BACK_NAME) || SamePath(leaf, L"Desktop 2.lnk")) continue;
        wstring head = f + L"\\"; if (d.size() > head.size() && SamePath(d.substr(0, head.size()), head)) continue;
        ComPtr<IShellItem> it; if (SUCCEEDED(SHCreateItemFromParsingName(f.c_str(), nullptr, IID_PPV_ARGS(&it))) && SUCCEEDED(op->MoveItem(it.Get(), to.Get(), nullptr, nullptr))) n++;
    }
    HRESULT hr = n ? op->PerformOperations() : S_OK;
    Log(L"move %d of %zu into %s hr=%08X", n, files.size(), dest.c_str(), hr);
    return FAILED(hr) ? 1 : 0;
}

// ---------------------------------------------------------------- drops inside Desktop 2: move by default, from any drive
struct DropWrap : IDropTarget {
    LONG ref = 1; ComPtr<IDropTarget> in; DWORD allowed = 0;
    explicit DropWrap(IDropTarget* t) : in(t) {}
    STDMETHODIMP QueryInterface(REFIID r, void** p) override { if (r == IID_IUnknown || r == IID_IDropTarget) { *p = this; AddRef(); return S_OK; } return in->QueryInterface(r, p); }
    STDMETHODIMP_(ULONG) AddRef() override { return InterlockedIncrement(&ref); }
    STDMETHODIMP_(ULONG) Release() override { LONG n = InterlockedDecrement(&ref); if (!n) delete this; return n; }
    static bool Force(DWORD k, DWORD fx) { return (fx & DROPEFFECT_MOVE) && !(k & (MK_CONTROL | MK_SHIFT | MK_ALT | MK_RBUTTON)); }
    template <class F> HRESULT Go(DWORD k, DWORD* e, F call) {
        DWORD ask = *e;
        if (Force(k, ask)) { HRESULT hr = call(k | MK_SHIFT, e); if (FAILED(hr) || *e != DROPEFFECT_NONE) return hr; *e = ask; }
        return call(k, e);
    }
    STDMETHODIMP DragEnter(IDataObject* d, DWORD k, POINTL p, DWORD* e) override {
        allowed = *e; if (Force(k, *e)) k |= MK_SHIFT;
        return in->DragEnter(d, k, p, e);
    }
    STDMETHODIMP DragOver(DWORD k, POINTL p, DWORD* e) override { return Go(k, e, [&](DWORD kk, DWORD* ee) { return in->DragOver(kk, p, ee); }); }
    STDMETHODIMP DragLeave() override { return in->DragLeave(); }
    STDMETHODIMP Drop(IDataObject* d, DWORD k, POINTL p, DWORD* e) override {
        DWORD ask = *e;
        if (Force(k, ask)) {                                      // same choice the last DragOver showed
            DWORD t = ask; in->DragOver(k | MK_SHIFT, p, &t);
            if (t != DROPEFFECT_NONE) k |= MK_SHIFT; else { t = ask; in->DragOver(k, p, &t); }
        }
        HRESULT hr = in->Drop(d, k, p, e);
        Log(L"drop effect=%u hr=%08X", *e, hr); SetTimer(g_wnd, TIMER_MOVED, 400, nullptr); return hr;
    }
};
static DropWrap* g_drop;
static void WrapDrop() {                                          // the folder view is its own drop target; ours sits in front of it
    ComPtr<IDropTarget> t; if (!g_view || FAILED(g_view.As(&t))) { Log(L"view has no drop target"); return; }
    if (!g_drop) g_drop = new DropWrap(t.Get());
    for (HWND h : { g_lv, g_def }) if (h) {
        HRESULT was = RevokeDragDrop(h), hr = RegisterDragDrop(h, g_drop);
        Log(L"drop target on %p: had one=%d hr=%08X", h, was == S_OK, hr);
    }
}

// ---------------------------------------------------------------- host for the folder view
static LRESULT CALLBACK ViewSub(HWND h, UINT m, WPARAM w, LPARAM l, UINT_PTR, DWORD_PTR) {
    switch (m) {
    case WM_ERASEBKGND: PaintWall(h, (HDC)w); return 1;
    case LVM_SETITEMCOUNT: case LVM_DELETEALLITEMS: if (h == g_lv && (m == LVM_DELETEALLITEMS || w == 0) && g_ready) g_refreshing = GetTickCount64(); break;
    case WM_CONTEXTMENU: SaveLayout(); break;                     // its Refresh must find the latest positions
    case WM_PRINTCLIENT: if (h == g_def) { PaintWall(h, (HDC)w); return 0; } break;
    case WM_NCDESTROY: RemoveWindowSubclass(h, ViewSub, 1); break;
    }
    return DefSubclassProc(h, m, w, l);
}

static void SetupView() {
    g_eb->GetCurrentView(IID_PPV_ARGS(&g_view)); if (!g_view) { Log(L"no view"); return; }
    g_view->GetWindow(&g_def);
    if (HWND host = GetParent(g_def)) if (host != g_wnd) {        // the hosting control draws a 1 px border; remove it
        SetWindowLongPtrW(host, GWL_STYLE, GetWindowLongPtrW(host, GWL_STYLE) & ~WS_BORDER);
        SetWindowPos(host, nullptr, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
        RECT r; GetClientRect(g_wnd, &r); g_eb->SetRect(nullptr, r);
    }
    g_lv = FindWindowExW(g_def, nullptr, L"SysListView32", nullptr);
    Log(L"view def=%p lv=%p directui=%p", g_def, g_lv, FindWindowExW(g_def, nullptr, L"DirectUIHWND", nullptr));
    ComPtr<IFolderView2> fv;
    if (SUCCEEDED(g_view.As(&fv))) {
        DWORD on = FWF_SNAPTOGRID | FWF_NOCLIENTEDGE | FWF_NOSCROLL | FWF_ALIGNLEFT | FWF_DESKTOP;
        if (g_look.ok) on = (on & ~FWF_SNAPTOGRID) | (g_look.flags & (FWF_SNAPTOGRID | FWF_AUTOARRANGE));
        fv->SetCurrentFolderFlags(on | FWF_AUTOARRANGE | FWF_SNAPTOGRID | FWF_NOGROUPING, on | FWF_NOGROUPING);
        fv->SetViewModeAndIconSize(FVM_ICON, g_look.icon);
    }
    if (g_lv) {
        SetWindowSubclass(g_def, ViewSub, 1, 0); SetWindowSubclass(g_lv, ViewSub, 1, 0);
        ListView_SetBkColor(g_lv, CLR_NONE); ListView_SetTextBkColor(g_lv, CLR_NONE); ListView_SetTextColor(g_lv, RGB(255, 255, 255));
        DWORD ex = LVS_EX_TRANSPARENTBKGND | LVS_EX_TRANSPARENTSHADOWTEXT | LVS_EX_DOUBLEBUFFER;
        SendMessageW(g_lv, LVM_SETEXTENDEDLISTVIEWSTYLE, ex, ex);
        if (g_look.cx) SendMessageW(g_lv, LVM_SETICONSPACING, 0, MAKELPARAM(g_look.cx, g_look.cy));
    }
}

struct Host : IServiceProvider, IExplorerBrowserEvents, ICommDlgBrowser2, IDispatch {
    STDMETHODIMP QueryInterface(REFIID r, void** p) override {
        if (r == IID_IUnknown || r == IID_IServiceProvider) *p = static_cast<IServiceProvider*>(this);
        else if (r == IID_IExplorerBrowserEvents) *p = static_cast<IExplorerBrowserEvents*>(this);
        else if (r == IID_ICommDlgBrowser || r == IID_ICommDlgBrowser2) *p = static_cast<ICommDlgBrowser2*>(this);
        else if (r == IID_IDispatch || r == DIID_DShellFolderViewEvents) *p = static_cast<IDispatch*>(this);
        else { *p = nullptr; return E_NOINTERFACE; }
        return S_OK;
    }
    STDMETHODIMP_(ULONG) AddRef() override { return 2; }          // lives as long as the program
    STDMETHODIMP_(ULONG) Release() override { return 1; }
    STDMETHODIMP QueryService(REFGUID s, REFIID r, void** p) override { *p = nullptr; return s == SID_SExplorerBrowserFrame ? QueryInterface(r, p) : E_NOINTERFACE; }
    // browser events
    STDMETHODIMP OnNavigationPending(PCIDLIST_ABSOLUTE) override { return g_ready ? E_ABORT : S_OK; }
    STDMETHODIMP OnViewCreated(IShellView* v) override {
        ComPtr<IDispatch> d; ComPtr<IConnectionPointContainer> c; ComPtr<IConnectionPoint> cp; DWORD ck;
        if (SUCCEEDED(v->GetItemObject(SVGIO_BACKGROUND, IID_PPV_ARGS(&d))) && SUCCEEDED(d.As(&c)) && SUCCEEDED(c->FindConnectionPoint(DIID_DShellFolderViewEvents, &cp)))
            Log(L"view events hr=%08X", cp->Advise(static_cast<IDispatch*>(this), &ck));
        return S_OK;
    }
    STDMETHODIMP OnNavigationComplete(PCIDLIST_ABSOLUTE) override { Log(L"navigated"); SetupView(); return S_OK; }
    STDMETHODIMP OnNavigationFailed(PCIDLIST_ABSOLUTE) override { Log(L"navigation failed"); return S_OK; }
    // opening things: folders open in their own Explorer window, like on the desktop
    STDMETHODIMP OnDefaultCommand(IShellView* v) override {
        ComPtr<IFolderView2> fv; ComPtr<IShellItemArray> a; DWORD n = 0;
        if (FAILED(v->QueryInterface(IID_PPV_ARGS(&fv))) || FAILED(fv->GetSelection(FALSE, &a)) || !a || FAILED(a->GetCount(&n))) return S_FALSE;
        bool folder = false;
        for (DWORD i = 0; i < n; i++) { ComPtr<IShellItem> it; SFGAOF f = 0; if (SUCCEEDED(a->GetItemAt(i, &it)) && SUCCEEDED(it->GetAttributes(SFGAO_FOLDER | SFGAO_STREAM, &f)) && (f & SFGAO_FOLDER) && !(f & SFGAO_STREAM)) folder = true; }
        if (!folder) return S_FALSE;
        for (DWORD i = 0; i < n; i++) {
            ComPtr<IShellItem> it; PIDLIST_ABSOLUTE id = nullptr;
            if (FAILED(a->GetItemAt(i, &it)) || FAILED(SHGetIDListFromObject(it.Get(), &id))) continue;
            SHELLEXECUTEINFOW x = { sizeof x }; x.fMask = SEE_MASK_IDLIST | SEE_MASK_ASYNCOK; x.lpIDList = id; x.nShow = SW_SHOWNORMAL; x.hwnd = g_wnd;
            ShellExecuteExW(&x); CoTaskMemFree(id);
        }
        return S_OK;
    }
    STDMETHODIMP OnStateChange(IShellView*, ULONG) override { return S_OK; }
    STDMETHODIMP IncludeObject(IShellView*, PCUITEMID_CHILD) override { return S_OK; }
    STDMETHODIMP Notify(IShellView*, DWORD) override { return S_OK; }
    STDMETHODIMP GetDefaultMenuText(IShellView*, LPWSTR, int) override { return S_FALSE; }
    STDMETHODIMP GetViewFlags(DWORD* f) override { *f = 0; return S_OK; }
    // view events
    STDMETHODIMP GetTypeInfoCount(UINT* n) override { *n = 0; return S_OK; }
    STDMETHODIMP GetTypeInfo(UINT, LCID, ITypeInfo**) override { return E_NOTIMPL; }
    STDMETHODIMP GetIDsOfNames(REFIID, LPOLESTR*, UINT, LCID, DISPID*) override { return E_NOTIMPL; }
    STDMETHODIMP Invoke(DISPID id, REFIID, LCID, WORD, DISPPARAMS*, VARIANT*, EXCEPINFO*, UINT*) override {
        if (id == DISPID_FILELISTENUMDONE) { Log(L"files listed"); PostMessageW(g_wnd, WM_APP_READY, 0, 0); }
        return S_OK;
    }
} g_host;

static void FocusView() { if (g_view) g_view->UIActivate(SVUIA_ACTIVATE_FOCUS); }

static void ShowOnTop() {
    g_allowRaise = true;
    if (g_windowed) { SetWindowPos(g_wnd, HWND_BOTTOM, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW); if (g_view) g_view->UIActivate(SVUIA_ACTIVATE_NOFOCUS); }
    else { SetWindowPos(g_wnd, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW); SetForegroundWindow(g_wnd); FocusView(); }
    g_allowRaise = false;
    if (g_lv) SendMessageW(g_lv, WM_CHANGEUISTATE, MAKEWPARAM(UIS_SET, UISF_HIDEFOCUS), 0);   // no dotted box until the keyboard is used
    WrapDrop();                                                   // after activation, which is when the view registers its own
}

static LRESULT CALLBACK WndProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    switch (m) {
    case WM_ERASEBKGND: PaintWall(h, (HDC)w); return 1;
    case WM_SIZE: if (g_eb) { RECT r; GetClientRect(h, &r); g_eb->SetRect(nullptr, r); LoadWall(); } return 0;
    case WM_SETFOCUS: FocusView(); return 0;
    case WM_WINDOWPOSCHANGING:                                    // clicking it never covers open apps, just like a desktop
        if (!g_allowRaise) ((WINDOWPOS*)l)->flags |= SWP_NOZORDER;
        return 0;
    case WM_DISPLAYCHANGE: case WM_DPICHANGED:
        if (!g_windowed) {
            MONITORINFO mi = { sizeof mi }; GetMonitorInfoW(MonitorFromWindow(h, MONITOR_DEFAULTTOPRIMARY), &mi);
            SetWindowPos(h, nullptr, mi.rcMonitor.left, mi.rcMonitor.top, mi.rcMonitor.right - mi.rcMonitor.left, mi.rcMonitor.bottom - mi.rcMonitor.top, SWP_NOZORDER | SWP_NOACTIVATE);
        }
        return 0;
    case WM_SETTINGCHANGE: case WM_APP_WALL: SetTimer(h, TIMER_WALL, m == WM_APP_WALL ? 15 : 200, nullptr); return 0;
    case WM_APP_OPEN: ShowOnTop(); return 0;
#ifdef D2_TEST
    case WM_COPYDATA: {                                           // "x y keys path|path": pretend those files were dragged in
        wstring s = (const wchar_t*)((COPYDATASTRUCT*)l)->lpData; int x, y, k, n = 0; swscanf_s(s.c_str(), L"%d %d %d %n", &x, &y, &k, &n); s = s.substr(n);
        std::vector<PIDLIST_ABSOLUTE> ids; size_t at = 0; while (at < s.size()) { size_t e = s.find(L'|', at); if (e == wstring::npos) e = s.size(); ids.push_back(ILCreateFromPathW(s.substr(at, e - at).c_str())); at = e + 1; }
        ComPtr<IShellItemArray> arr; ComPtr<IDataObject> d; SHCreateShellItemArrayFromIDLists((UINT)ids.size(), (LPCITEMIDLIST*)ids.data(), &arr);
        if (arr && SUCCEEDED(arr->BindToHandler(nullptr, BHID_DataObject, IID_PPV_ARGS(&d)))) {
            IDropTarget* t = g_drop; if (!t) { Log(L"test: no drop target"); return FALSE; }
            POINT p = { x, y }; ClientToScreen(g_lv, &p); POINTL pl = { p.x, p.y }; DWORD all = DROPEFFECT_COPY | DROPEFFECT_MOVE | DROPEFFECT_LINK, fx = all;
            t->DragEnter(d.Get(), k | MK_LBUTTON, pl, &fx); fx = all; t->DragOver(k | MK_LBUTTON, pl, &fx); Log(L"test hover effect=%u", fx); fx = all; t->Drop(d.Get(), k, pl, &fx); Log(L"test drop effect=%u", fx);
        }
        for (auto i : ids) ILFree(i); return TRUE; }
#endif
    case WM_APP_READY:
        if (!g_ready) { KillTimer(h, TIMER_FALLBACK); ApplyLayout(); g_ready = true; ShowOnTop(); SetTimer(h, TIMER_SAVE, 3000, nullptr); }
        else { ApplyLayout(); g_refreshing = 0; }                 // F5 and Refresh: icons go back to where they were
        return 0;
    case WM_TIMER:
        if (w == TIMER_SAVE) { if (!(GetAsyncKeyState(VK_LBUTTON) & 0x8000)) SaveLayout(); }
        else if (w == TIMER_MOVED) { KillTimer(h, TIMER_MOVED); SaveLayout(); }
        else if (w == TIMER_WALL) { KillTimer(h, TIMER_WALL); LoadWall(); }
        else if (w == TIMER_FALLBACK) PostMessageW(h, WM_APP_READY, 0, 0);
        return 0;
    case WM_ENDSESSION: if (w) SaveLayout(); return 0;
    case WM_CLOSE: SaveLayout(); g_ready = false; DestroyWindow(h); return 0;
    case WM_DESTROY:
        RemovePropW(h, L"NonRudeHWND");
        if (g_mutex) { CloseHandle(g_mutex); g_mutex = nullptr; }  // Desktop 2 can be opened again right away
        if (g_eb) { g_view.Reset(); Log(L"closing view"); g_eb->Destroy(); }
        Log(L"window closed"); PostQuitMessage(0); return 0;
    }
    return DefWindowProcW(h, m, w, l);
}

static bool MakeBackLink(const wstring& exe) {
    wstring p = g_store + L"\\" + BACK_NAME; if (PathFileExistsW(p.c_str())) return true;
    ComPtr<IShellLinkW> s; ComPtr<IPersistFile> f;
    if (FAILED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_ALL, IID_PPV_ARGS(&s)))) return false;
    s->SetPath(exe.c_str()); s->SetArguments(L"--back"); s->SetIconLocation(exe.c_str(), 1);
    s->SetDescription(L"Close Desktop 2. Drop files here to send them to your normal desktop.");
    return SUCCEEDED(s.As(&f)) && SUCCEEDED(f->Save(p.c_str(), TRUE));
}

#ifdef D2_TEST
// Drops files on a shortcut the way Explorer does: through the shortcut's own drop handler.
static int ShellDrop(const wstring& link, const std::vector<wstring>& files) {
    std::vector<PIDLIST_ABSOLUTE> ids; for (auto& f : files) ids.push_back(ILCreateFromPathW(f.c_str()));
    ComPtr<IShellItemArray> arr; ComPtr<IDataObject> d; ComPtr<IShellItem> li; ComPtr<IDropTarget> t;
    SHCreateShellItemArrayFromIDLists((UINT)ids.size(), (LPCITEMIDLIST*)ids.data(), &arr); arr->BindToHandler(nullptr, BHID_DataObject, IID_PPV_ARGS(&d));
    SHCreateItemFromParsingName(link.c_str(), nullptr, IID_PPV_ARGS(&li)); HRESULT hr = li->BindToHandler(nullptr, BHID_SFUIObject, IID_PPV_ARGS(&t));
    if (FAILED(hr)) { Log(L"shelldrop: no target %08X", hr); return 1; }
    POINTL p = {}; DWORD all = DROPEFFECT_COPY | DROPEFFECT_MOVE | DROPEFFECT_LINK, fx = all;
    t->DragEnter(d.Get(), MK_LBUTTON, p, &fx); fx = all; t->DragOver(MK_LBUTTON, p, &fx); Log(L"shelldrop hover effect=%u", fx); fx = all; hr = t->Drop(d.Get(), 0, p, &fx); Log(L"shelldrop effect=%u hr=%08X", fx, hr);
    MSG m; for (ULONGLONG e = GetTickCount64() + 3000; GetTickCount64() < e; Sleep(10)) while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) { TranslateMessage(&m); DispatchMessageW(&m); }
    return 0;
}
#endif

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR, int) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    if (FAILED(OleInitialize(nullptr))) return 1;
    wchar_t exe[MAX_PATH]; GetModuleFileNameW(nullptr, exe, MAX_PATH); wstring dir = exe; dir.resize(dir.find_last_of(L'\\'));
    PWSTR prof = nullptr; SHGetKnownFolderPath(FOLDERID_Profile, 0, nullptr, &prof); g_store = wstring(prof) + L"\\Desktop 2"; CoTaskMemFree(prof);
    wstring dest; bool back = false; std::vector<wstring> files; g_layoutFile = dir + L"\\layout.txt";
    int argc; LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    for (int i = 1; i < argc; i++) {
        wstring a = argv[i];
        if (a == L"--back") back = true;
        else if (a == L"--windowed") g_windowed = true;
        else if (a == L"--store" && i + 1 < argc) { g_store = Full(argv[++i]); g_layoutFile = g_store + L".layout.txt"; }
        else if (a == L"--desktop" && i + 1 < argc) dest = Full(argv[++i]);
        else if (a == L"--log" && i + 1 < argc) g_log = argv[++i];
#ifdef D2_TEST
        else if (a == L"--shelldrop" && i + 1 < argc) { wstring link = argv[++i]; std::vector<wstring> fs(argv + i + 1, argv + argc); return ShellDrop(link, fs); }
        else if (a == L"--id" && i + 1 < argc) { g_id = argv[++i]; g_vd += g_id; VD_KEY = g_vd.c_str(); }
#endif
        else files.push_back(a);
    }
    LocalFree(argv);
    SHCreateDirectoryExW(nullptr, g_store.c_str(), nullptr);

    for (auto& x : files) Log(L"got: %s", x.c_str());
    if (!files.empty()) {
        if (!back) dest = g_store;
        else if (dest.empty()) { PWSTR d = nullptr; SHGetKnownFolderPath(FOLDERID_Desktop, 0, nullptr, &d); dest = d; CoTaskMemFree(d); }
        int r = MoveInto(files, dest); OleUninitialize(); return r;
    }

    wstring name = g_windowed ? L"Desktop2TestWindow" : L"Desktop2Window";
#ifdef D2_TEST
    name += g_id;
#endif
    const wchar_t* cls = name.c_str();
    g_mutex = CreateMutexW(nullptr, FALSE, (name + L"Running").c_str()); bool second = GetLastError() == ERROR_ALREADY_EXISTS;
    if (back || second) {
        HWND o = FindWindowW(cls, nullptr);
        if (o) { DWORD pid; GetWindowThreadProcessId(o, &pid); AllowSetForegroundWindow(pid); PostMessageW(o, back ? WM_CLOSE : WM_APP_OPEN, 0, 0); }
        OleUninitialize(); return 0;
    }

    // Copies and moves started from Desktop 2 hold this reference, so closing it never cuts one off half way.
    SHCreateThreadRef(&g_refs, &g_procRef); SHSetInstanceExplorer(g_procRef.Get());
    INITCOMMONCONTROLSEX ic = { sizeof ic, ICC_LISTVIEW_CLASSES }; InitCommonControlsEx(&ic);
    ReadLook(); LoadLayout(); MakeBackLink(exe);
    WNDCLASSW wc = {}; wc.lpfnWndProc = WndProc; wc.hInstance = inst; wc.lpszClassName = cls; wc.hCursor = LoadCursorW(nullptr, IDC_ARROW); wc.hIcon = LoadIconW(inst, MAKEINTRESOURCEW(IDI_MAIN));
    RegisterClassW(&wc);
    POINT cur; GetCursorPos(&cur); MONITORINFO mi = { sizeof mi }; GetMonitorInfoW(MonitorFromPoint(cur, MONITOR_DEFAULTTOPRIMARY), &mi); RECT r = mi.rcMonitor;
    // A tool window has no taskbar button and shows on every Win+Tab desktop, like the real desktop.
    g_allowRaise = true;
    g_wnd = CreateWindowExW(WS_EX_TOOLWINDOW | (g_windowed ? WS_EX_NOACTIVATE : 0), cls, L"Desktop 2", WS_POPUP | WS_CLIPCHILDREN, r.left, r.top, r.right - r.left, r.bottom - r.top, nullptr, nullptr, inst, nullptr);
    g_allowRaise = false;
    { COLORREF none = DWMWA_COLOR_NONE; DWM_WINDOW_CORNER_PREFERENCE sq = DWMWCP_DONOTROUND;      // no Windows 11 outline or round corners
      DwmSetWindowAttribute(g_wnd, DWMWA_BORDER_COLOR, &none, sizeof none); DwmSetWindowAttribute(g_wnd, DWMWA_WINDOW_CORNER_PREFERENCE, &sq, sizeof sq); }
    SetPropW(g_wnd, L"NonRudeHWND", (HANDLE)TRUE);               // keeps the taskbar usable over a full-screen window
    LoadWall();

    FOLDERSETTINGS fs = { FVM_ICON, FWF_SNAPTOGRID | FWF_NOCLIENTEDGE | FWF_NOSCROLL | FWF_ALIGNLEFT | FWF_DESKTOP | FWF_NOGROUPING | FWF_TRANSPARENT };
    RECT c; GetClientRect(g_wnd, &c); DWORD ck = 0; ComPtr<IShellItem> folder;
    HRESULT hr = CoCreateInstance(CLSID_ExplorerBrowser, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&g_eb));
    ComPtr<IObjectWithSite> site; if (SUCCEEDED(hr) && SUCCEEDED(g_eb.As(&site))) site->SetSite(static_cast<IServiceProvider*>(&g_host));
    if (SUCCEEDED(hr)) hr = g_eb->Initialize(g_wnd, &c, &fs);
    if (SUCCEEDED(hr)) {
        g_eb->SetOptions(EBO_NOBORDER | EBO_NOTRAVELLOG | EBO_NOPERSISTVIEWSTATE);
        ComPtr<IFolderViewOptions> vo;
        if (SUCCEEDED(g_eb.As(&vo))) Log(L"classic view hr=%08X", vo->SetFolderViewOptions((FOLDERVIEWOPTIONS)(FVO_VISTALAYOUT | FVO_CUSTOMPOSITION), (FOLDERVIEWOPTIONS)(FVO_VISTALAYOUT | FVO_CUSTOMPOSITION)));
        g_eb->Advise(&g_host, &ck);
        hr = SHCreateItemFromParsingName(g_store.c_str(), nullptr, IID_PPV_ARGS(&folder));
        SetTimer(g_wnd, TIMER_FALLBACK, 2500, nullptr);
        if (SUCCEEDED(hr)) hr = g_eb->BrowseToObject(folder.Get(), SBSP_ABSOLUTE);
    }
    Log(L"browse hr=%08X", hr);
    if (FAILED(hr)) { MessageBoxW(nullptr, L"Desktop 2 could not open its folder.", L"Desktop 2", MB_ICONERROR); return 1; }
    CloseHandle(CreateThread(nullptr, 0, WatchThread, nullptr, 0, nullptr));

    ComPtr<IInputObject> io; g_eb.As(&io);
    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (msg.message >= WM_KEYFIRST && msg.message <= WM_KEYLAST && (msg.hwnd == g_wnd || IsChild(g_wnd, msg.hwnd))) {
            bool list = msg.hwnd == g_lv || msg.hwnd == g_wnd || msg.hwnd == g_def;   // not while renaming
            if (msg.message == WM_KEYDOWN && msg.wParam == VK_ESCAPE && list) { PostMessageW(g_wnd, WM_CLOSE, 0, 0); continue; }
            if (msg.message == WM_KEYDOWN && msg.wParam == VK_F5) SaveLayout();
            if (io && io->TranslateAcceleratorIO(&msg) == S_OK) continue;
        }
        TranslateMessage(&msg); DispatchMessageW(&msg);
    }
    OleFlushClipboard();                                          // files cut or copied here can still be pasted
    io.Reset(); site.Reset(); folder.Reset(); g_eb.Reset();
    Log(L"loop ended, refs=%ld", g_refs);
    for (int idle = 0; idle < 4; ) {                              // let running copies finish, then leave
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) { TranslateMessage(&msg); DispatchMessageW(&msg); }
        idle = g_refs > 1 ? 0 : idle + 1;
        MsgWaitForMultipleObjects(0, nullptr, FALSE, 50, QS_ALLINPUT);
    }
    Log(L"exit"); ExitProcess(0);
}
