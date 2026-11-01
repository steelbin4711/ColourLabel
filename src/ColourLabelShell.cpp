// ColourLabelShell.cpp
//
// Explorer context-menu extension "Colour Label" for Windows 10/11.
//
//  * One IExplorerCommand with a fly-out (colours, "choose icon...", "reset").
//  * Works in the Windows 11 modern menu (registered through a sparse package,
//    CLSID_Modern) and in the classic menu (registered in HKCU, CLSID_Classic).
//  * No resident process, no threads, no logging, no CRT-heavy dependencies.
//    The DLL is only loaded by Explorer / dllhost while a menu is being built
//    and does its work synchronously inside Invoke().
//  * The icon is applied the way Explorer itself does it: desktop.ini with
//    IconResource= in the folder, plus the READONLY attribute on the folder.

#define WIN32_LEAN_AND_MEAN
#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif
#include <windows.h>
#include <shobjidl.h>
#include <shlobj.h>
#include <shlwapi.h>
#include <strsafe.h>

// ---------------------------------------------------------------------------
// CLSIDs (must match install.ps1 and AppxManifest.xml)
// ---------------------------------------------------------------------------
// {7879DC3C-D63E-45A9-B273-C6B457BD0A66}  classic menu (in-proc, HKCU)
static const CLSID CLSID_ColourLabelClassic =
    {0x7879DC3C, 0xD63E, 0x45A9, {0xB2, 0x73, 0xC6, 0xB4, 0x57, 0xBD, 0x0A, 0x66}};
// {BD6A7CB9-BCE0-48FB-B659-C4FD125CFEC7}  Windows 11 menu (sparse package)
static const CLSID CLSID_ColourLabelModern =
    {0xBD6A7CB9, 0xBCE0, 0x48FB, {0xB6, 0x59, 0xC4, 0xFD, 0x12, 0x5C, 0xFE, 0xC7}};

// ---------------------------------------------------------------------------
// Tiny allocator so we do not pull in the C++ runtime
// ---------------------------------------------------------------------------
void* operator new(size_t n) { return HeapAlloc(GetProcessHeap(), 0, n); }
void operator delete(void* p) { if (p) HeapFree(GetProcessHeap(), 0, p); }
void operator delete(void* p, size_t) { if (p) HeapFree(GetProcessHeap(), 0, p); }

static HINSTANCE g_hInst;
static LONG g_objects;
static LONG g_locks;

// ---------------------------------------------------------------------------
// Strings
// ---------------------------------------------------------------------------
struct Loc { const wchar_t* de; const wchar_t* en; };

static bool IsGerman()
{
    static int cached = -1;
    if (cached < 0)
        cached = (PRIMARYLANGID(GetUserDefaultUILanguage()) == LANG_GERMAN) ? 1 : 0;
    return cached == 1;
}
static const wchar_t* Tr(const Loc& l) { return IsGerman() ? l.de : l.en; }

struct ColorDef { const wchar_t* id; Loc name; };   // id == icons\<id>.ico
static const ColorDef kColors[] = {
    { L"red",    { L"Rot",              L"Red"    } },
    { L"orange", { L"Orange",           L"Orange" } },
    { L"yellow", { L"Gelb",             L"Yellow" } },
    { L"green",  { L"Grün",        L"Green"  } },
    { L"teal",   { L"Türkis",      L"Teal"   } },
    { L"blue",   { L"Blau",             L"Blue"   } },
    { L"purple", { L"Lila",             L"Purple" } },
    { L"pink",   { L"Rosa",             L"Pink"   } },
    { L"brown",  { L"Braun",            L"Brown"  } },
    { L"gray",   { L"Grau",             L"Gray"   } },
};
static const ULONG kColorCount = sizeof(kColors) / sizeof(kColors[0]);

static const Loc kTitleRoot   = { L"Colour Label",                  L"Colour Label" };
static const Loc kTitleChoose = { L"Symbol wählen…",   L"Choose icon…" };
static const Loc kTitleReset  = { L"Zurücksetzen",          L"Reset to default" };
static const Loc kDlgFilter   = { L"Symbole (*.ico)",            L"Icons (*.ico)" };
static const Loc kDlgTitle    = { L"Ordnersymbol wählen",   L"Choose folder icon" };
static const Loc kErrText     = { L"Das Symbol konnte für mindestens einen Ordner nicht gesetzt werden "
                                  L"(fehlende Schreibrechte?).",
                                  L"The icon could not be applied to at least one folder "
                                  L"(missing write permission?)." };

// ---------------------------------------------------------------------------
// Paths
// ---------------------------------------------------------------------------
static bool ModuleDir(wchar_t* out, DWORD cch)
{
    DWORD n = GetModuleFileNameW(g_hInst, out, cch);
    if (n == 0 || n >= cch) return false;
    return PathRemoveFileSpecW(out) != FALSE;
}

// <module dir>\<sub>\<name><ext>
static bool BuildPath(wchar_t* out, size_t cch, const wchar_t* sub, const wchar_t* name, const wchar_t* ext)
{
    wchar_t dir[MAX_PATH];
    if (!ModuleDir(dir, MAX_PATH)) return false;
    return SUCCEEDED(StringCchPrintfW(out, cch, L"%s\\%s\\%s%s", dir, sub, name, ext));
}

// ---------------------------------------------------------------------------
// Folder icon logic (desktop.ini)
// ---------------------------------------------------------------------------
static const wchar_t kSection[] = L".ShellClassInfo";

static bool JoinIni(wchar_t* ini, size_t cch, const wchar_t* folder)
{
    return SUCCEEDED(StringCchCopyW(ini, cch, folder)) &&
           PathAppendW(ini, L"desktop.ini");
}

static bool WriteUtf16File(const wchar_t* path, const wchar_t* text, DWORD cchText)
{
    HANDLE h = CreateFileW(path, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    const WORD bom = 0xFEFF;
    DWORD w;
    bool ok = WriteFile(h, &bom, sizeof(bom), &w, nullptr) != FALSE;
    if (ok && cchText) ok = WriteFile(h, text, cchText * sizeof(wchar_t), &w, nullptr) != FALSE;
    CloseHandle(h);
    return ok;
}

// WritePrivateProfileString keeps the file's encoding, and creates ANSI files.
// Icon paths may contain non-ANSI characters, so make sure desktop.ini is UTF-16.
static bool EnsureUtf16Ini(const wchar_t* ini)
{
    HANDLE h = CreateFileW(ini, GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE)
        return WriteUtf16File(ini, nullptr, 0);             // does not exist yet

    LARGE_INTEGER sz;
    if (!GetFileSizeEx(h, &sz) || sz.QuadPart > (1 << 20)) { CloseHandle(h); return false; }
    DWORD size = (DWORD)sz.QuadPart, rd = 0;
    BYTE* buf = (BYTE*)HeapAlloc(GetProcessHeap(), 0, size + 4);
    if (!buf) { CloseHandle(h); return false; }
    bool ok = (size == 0) || (ReadFile(h, buf, size, &rd, nullptr) && rd == size);
    CloseHandle(h);

    if (ok) {
        if (size >= 2 && buf[0] == 0xFF && buf[1] == 0xFE) {
            // already UTF-16 LE with BOM
        } else if (size == 0) {
            ok = WriteUtf16File(ini, nullptr, 0);
        } else {
            UINT cp = CP_ACP;
            DWORD skip = 0;
            if (size >= 3 && buf[0] == 0xEF && buf[1] == 0xBB && buf[2] == 0xBF) { cp = CP_UTF8; skip = 3; }
            int need = MultiByteToWideChar(cp, 0, (LPCSTR)buf + skip, (int)(size - skip), nullptr, 0);
            wchar_t* w = (wchar_t*)HeapAlloc(GetProcessHeap(), 0, (need + 1) * sizeof(wchar_t));
            if (!w) ok = false;
            else {
                MultiByteToWideChar(cp, 0, (LPCSTR)buf + skip, (int)(size - skip), w, need);
                ok = WriteUtf16File(ini, w, (DWORD)need);
                HeapFree(GetProcessHeap(), 0, w);
            }
        }
    }
    HeapFree(GetProcessHeap(), 0, buf);
    return ok;
}

static bool SamePath(const wchar_t* a, const wchar_t* b)
{
    wchar_t x[MAX_PATH + 2], y[MAX_PATH + 2];
    if (FAILED(StringCchCopyW(x, ARRAYSIZE(x), a)) || FAILED(StringCchCopyW(y, ARRAYSIZE(y), b))) return false;
    PathRemoveBackslashW(x);
    PathRemoveBackslashW(y);
    return lstrcmpiW(x, y) == 0;
}

static bool IsDesktopFolder(const wchar_t* dir)
{
    bool hit = false;
    PWSTR p = nullptr;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Desktop, 0, nullptr, &p))) { hit = SamePath(dir, p); CoTaskMemFree(p); }
    if (!hit && SUCCEEDED(SHGetKnownFolderPath(FOLDERID_PublicDesktop, 0, nullptr, &p))) { hit = SamePath(dir, p); CoTaskMemFree(p); }
    return hit;
}

// Refresh strategies, selectable at run time (HKCU\Software\ColourLabel, DWORD "Refresh", bit mask).
// Explorer keeps icons per item name inside open views and a plain UPDATEITEM does not drop that
// memory, while a real rename does. These variants try to reach the same effect without touching
// the folder on disk. See README ("Diagnose").
//   1  announce a "rename" of the folder onto itself (shell notification only, nothing is renamed)
//   2  announce rename to a temporary name and back (notification only)
//   4  announce a change of the folder's desktop.ini file
//  16  always flush the icon cache / refresh all views (SHCNE_ASSOCCHANGED), not only on the Desktop
static DWORD RefreshMode()
{
    DWORD v = 0, cb = sizeof(v);
    if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\ColourLabel", L"Refresh", RRF_RT_REG_DWORD,
                     nullptr, &v, &cb) == ERROR_SUCCESS)
        return v;
    return 0;                                       // default: off (no measurable benefit, see README)
}

// Explorer caches icons per item and refreshes lazily, and views (above all the
// Desktop, which merges two folders) match notifications by item ID list rather than
// by path. So notify with the real PIDL of the item as well as with the plain path.
// FLUSHNOWAIT: never block the shell on the notification.
static void NotifyFolder(const wchar_t* folder, IShellItem* item)
{
    const LONG flags = SHCNF_FLUSHNOWAIT;
    const DWORD mode = RefreshMode();

    SHChangeNotify(SHCNE_ATTRIBUTES, SHCNF_PATHW | flags, folder, nullptr);
    SHChangeNotify(SHCNE_UPDATEITEM, SHCNF_PATHW | flags, folder, nullptr);
    SHChangeNotify(SHCNE_UPDATEDIR, SHCNF_PATHW | flags, folder, nullptr);

    wchar_t parent[MAX_PATH + 16];
    bool haveParent = SUCCEEDED(StringCchCopyW(parent, ARRAYSIZE(parent), folder)) &&
                      PathRemoveFileSpecW(parent) && parent[0] != L'\0';
    if (haveParent)
        SHChangeNotify(SHCNE_UPDATEDIR, SHCNF_PATHW | flags, parent, nullptr);

    if (item) {
        PIDLIST_ABSOLUTE pidl = nullptr;
        if (SUCCEEDED(SHGetIDListFromObject(item, &pidl)) && pidl) {
            SHChangeNotify(SHCNE_ATTRIBUTES, SHCNF_IDLIST | flags, pidl, nullptr);
            SHChangeNotify(SHCNE_UPDATEITEM, SHCNF_IDLIST | flags, pidl, nullptr);
            if (mode & 1)
                SHChangeNotify(SHCNE_RENAMEFOLDER, SHCNF_IDLIST | flags, pidl, pidl);
            CoTaskMemFree(pidl);
        }
        IShellItem* up = nullptr;
        if (SUCCEEDED(item->GetParent(&up))) {
            if (SUCCEEDED(SHGetIDListFromObject(up, &pidl)) && pidl) {
                SHChangeNotify(SHCNE_UPDATEDIR, SHCNF_IDLIST | flags, pidl, nullptr);
                CoTaskMemFree(pidl);
            }
            up->Release();
        }
    }

    if (mode & 1)
        SHChangeNotify(SHCNE_RENAMEFOLDER, SHCNF_PATHW | flags, folder, folder);

    if (mode & 2) {
        wchar_t tmp[MAX_PATH + 16];
        if (SUCCEEDED(StringCchPrintfW(tmp, ARRAYSIZE(tmp), L"%s~cl", folder))) {
            SHChangeNotify(SHCNE_RENAMEFOLDER, SHCNF_PATHW | flags, folder, tmp);
            SHChangeNotify(SHCNE_RENAMEFOLDER, SHCNF_PATHW | flags, tmp, folder);
        }
    }

    if (mode & 4) {
        wchar_t ini[MAX_PATH + 16];
        if (JoinIni(ini, ARRAYSIZE(ini), folder)) {
            SHChangeNotify(SHCNE_UPDATEITEM, SHCNF_PATHW | flags, ini, nullptr);
            SHChangeNotify(SHCNE_ATTRIBUTES, SHCNF_PATHW | flags, ini, nullptr);
        }
    }

    // The Desktop does not reliably pick up a single item change: flush the icon cache
    // and refresh the views. (Heavier, so only used when the folder lies on the Desktop.)
    if ((mode & 16) || (haveParent && IsDesktopFolder(parent)))
        SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST | flags, nullptr, nullptr);
}

// SHGetSetFolderCustomSettingsW is the shell's own way to give a folder an icon (it is what the
// "Customize" tab uses). It is not in every header set, so declare it and resolve it dynamically.
struct CL_FOLDERCUSTOMSETTINGS
{
    DWORD dwSize;
    DWORD dwMask;
    GUID* pvid;
    LPWSTR pszWebViewTemplate;
    DWORD cchWebViewTemplate;
    LPWSTR pszWebViewTemplateVersion;
    LPWSTR pszInfoTip;
    DWORD cchInfoTip;
    CLSID* pclsid;
    DWORD dwFlags;
    LPWSTR pszIconFile;
    DWORD cchIconFile;
    int iIconIndex;
    LPWSTR pszLogo;
    DWORD cchLogo;
};
typedef HRESULT (WINAPI *PFN_SHGetSetFolderCustomSettingsW)(CL_FOLDERCUSTOMSETTINGS*, PCWSTR, DWORD);

static void ShellSetFolderIcon(const wchar_t* folder, const wchar_t* icoPath)
{
    static PFN_SHGetSetFolderCustomSettingsW fn = nullptr;
    static bool resolved = false;
    if (!resolved) {
        HMODULE m = GetModuleHandleW(L"shell32.dll");
        if (m) fn = (PFN_SHGetSetFolderCustomSettingsW)GetProcAddress(m, "SHGetSetFolderCustomSettingsW");
        resolved = true;
    }
    if (!fn) return;

    CL_FOLDERCUSTOMSETTINGS fcs = {};
    fcs.dwSize = sizeof(fcs);
    fcs.dwMask = 0x00000010;                 // FCSM_ICONFILE
    fcs.pszIconFile = (LPWSTR)icoPath;
    fcs.iIconIndex = 0;
    fn(&fcs, folder, 0x00000002);            // FCS_FORCEWRITE
}

static bool SetFolderIcon(const wchar_t* folder, const wchar_t* icoPath, IShellItem* item)
{
    DWORD fa = GetFileAttributesW(folder);
    if (fa == INVALID_FILE_ATTRIBUTES || !(fa & FILE_ATTRIBUTE_DIRECTORY)) return false;

    // 1) Explorer only honours desktop.ini while the folder carries the READONLY marker, and it
    //    re-reads it when it sees that state change (this is why "Reset" shows up instantly).
    //    A plain content change - e.g. green -> purple - changes no state, so first drop the
    //    marker and announce it, then set it again after the new icon is in place.
    if (fa & FILE_ATTRIBUTE_READONLY) {
        SetFileAttributesW(folder, fa & ~FILE_ATTRIBUTE_READONLY);
        NotifyFolder(folder, item);
        Sleep(60);                                   // let Explorer process the "customisation gone" state
        fa = GetFileAttributesW(folder);
        if (fa == INVALID_FILE_ATTRIBUTES) return false;
    }

    // 2) desktop.ini: UTF-16, IconResource (modern) + IconFile/IconIndex (what the shell API writes)
    wchar_t ini[MAX_PATH + 16];
    if (!JoinIni(ini, ARRAYSIZE(ini), folder)) return false;

    if (GetFileAttributesW(ini) != INVALID_FILE_ATTRIBUTES)
        SetFileAttributesW(ini, FILE_ATTRIBUTE_NORMAL);      // allow writing hidden/system file
    if (!EnsureUtf16Ini(ini)) return false;

    wchar_t value[MAX_PATH + 8];
    StringCchPrintfW(value, ARRAYSIZE(value), L"%s,0", icoPath);

    bool ok = WritePrivateProfileStringW(kSection, L"IconResource", value, ini) != FALSE;
    WritePrivateProfileStringW(kSection, L"IconFile", icoPath, ini);
    WritePrivateProfileStringW(kSection, L"IconIndex", L"0", ini);
    SetFileAttributesW(ini, FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM);

    // 3) set the marker again -> Explorer sees "customised" and reads the new desktop.ini
    if (ok)
        SetFileAttributesW(folder, fa | FILE_ATTRIBUTE_READONLY);

    // 4) the shell's own API last (it invalidates the shell's folder-settings cache), then notify
    if (ok)
        ShellSetFolderIcon(folder, icoPath);
    DWORD ia = GetFileAttributesW(ini);
    if (ia != INVALID_FILE_ATTRIBUTES && (ia & (FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM)) !=
                                          (FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM))
        SetFileAttributesW(ini, FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM);

    NotifyFolder(folder, item);
    return ok;
}

static bool ResetFolderIcon(const wchar_t* folder, IShellItem* item)
{
    DWORD fa = GetFileAttributesW(folder);
    if (fa == INVALID_FILE_ATTRIBUTES || !(fa & FILE_ATTRIBUTE_DIRECTORY)) return false;

    wchar_t ini[MAX_PATH + 16];
    if (!JoinIni(ini, ARRAYSIZE(ini), folder)) return false;
    if (GetFileAttributesW(ini) == INVALID_FILE_ATTRIBUTES) { NotifyFolder(folder, item); return true; }

    SetFileAttributesW(ini, FILE_ATTRIBUTE_NORMAL);
    WritePrivateProfileStringW(kSection, L"IconResource", nullptr, ini);
    WritePrivateProfileStringW(kSection, L"IconFile", nullptr, ini);
    WritePrivateProfileStringW(kSection, L"IconIndex", nullptr, ini);

    // If nothing else is left in desktop.ini, remove it and the folder marker again.
    wchar_t sec[1024], names[1024];
    DWORD nSec = GetPrivateProfileSectionW(kSection, sec, ARRAYSIZE(sec), ini);
    DWORD nNames = GetPrivateProfileSectionNamesW(names, ARRAYSIZE(names), ini);
    bool onlyOurSection = (nNames == 0) ||
        (lstrcmpiW(names, kSection) == 0 && names[lstrlenW(names) + 1] == L'\0');

    if (nSec == 0 && onlyOurSection) {
        DeleteFileW(ini);
        if (fa & FILE_ATTRIBUTE_READONLY)
            SetFileAttributesW(folder, fa & ~FILE_ATTRIBUTE_READONLY);
    } else {
        SetFileAttributesW(ini, FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM);
    }
    NotifyFolder(folder, item);
    return true;
}

// ---------------------------------------------------------------------------
// "Choose icon..." -> pick a .ico and keep a private copy next to the DLL, so
// the folder keeps its icon even if the original file is moved or deleted.
// ---------------------------------------------------------------------------
static bool PickIcon(HWND owner, wchar_t* out /* MAX_PATH */)
{
    IFileOpenDialog* dlg = nullptr;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER,
                                IID_IFileOpenDialog, (void**)&dlg)))
        return false;

    bool ok = false;
    COMDLG_FILTERSPEC fs[1] = { { Tr(kDlgFilter), L"*.ico" } };
    dlg->SetFileTypes(1, fs);
    dlg->SetDefaultExtension(L"ico");
    dlg->SetTitle(Tr(kDlgTitle));
    DWORD opt = 0;
    dlg->GetOptions(&opt);
    dlg->SetOptions(opt | FOS_FORCEFILESYSTEM | FOS_FILEMUSTEXIST | FOS_PATHMUSTEXIST | FOS_DONTADDTORECENT);

    if (SUCCEEDED(dlg->Show(owner))) {
        IShellItem* it = nullptr;
        if (SUCCEEDED(dlg->GetResult(&it))) {
            PWSTR src = nullptr;
            if (SUCCEEDED(it->GetDisplayName(SIGDN_FILESYSPATH, &src))) {
                ok = SUCCEEDED(StringCchCopyW(out, MAX_PATH, src));

                // FNV-1a over the lower-cased source path -> stable, collision-safe file name
                UINT32 hash = 2166136261u;
                for (const wchar_t* p = src; *p; ++p) {
                    wchar_t c = (*p >= L'A' && *p <= L'Z') ? (wchar_t)(*p + 32) : *p;
                    hash = (hash ^ (UINT32)c) * 16777619u;
                }
                wchar_t name[96], dest[MAX_PATH], dir[MAX_PATH];
                const wchar_t* base = PathFindFileNameW(src);
                wchar_t stem[40];
                StringCchCopyNW(stem, ARRAYSIZE(stem), base, ARRAYSIZE(stem) - 1);
                PathRemoveExtensionW(stem);
                StringCchPrintfW(name, ARRAYSIZE(name), L"%s_%08x", stem, hash);

                if (BuildPath(dest, ARRAYSIZE(dest), L"custom", name, L".ico") && ModuleDir(dir, MAX_PATH)) {
                    wchar_t customDir[MAX_PATH];
                    StringCchPrintfW(customDir, ARRAYSIZE(customDir), L"%s\\custom", dir);
                    CreateDirectoryW(customDir, nullptr);
                    if (CopyFileW(src, dest, FALSE))
                        StringCchCopyW(out, MAX_PATH, dest);   // else: keep reference to the original
                }
                CoTaskMemFree(src);
            }
            it->Release();
        }
    }
    dlg->Release();
    return ok;
}

// ---------------------------------------------------------------------------
// COM: command objects
// ---------------------------------------------------------------------------
enum Kind { K_ROOT, K_COLOR, K_SEP, K_CHOOSE, K_RESET };

class CCommand : public IExplorerCommand, public IObjectWithSite
{
public:
    CCommand(Kind k, ULONG idx = 0, IUnknown* site = nullptr)
        : m_ref(1), m_kind(k), m_idx(idx), m_site(site)
    {
        if (m_site) m_site->AddRef();
        InterlockedIncrement(&g_objects);
    }
    virtual ~CCommand()
    {
        if (m_site) m_site->Release();
        InterlockedDecrement(&g_objects);
    }

    // IUnknown
    STDMETHODIMP QueryInterface(REFIID riid, void** ppv) override
    {
        if (!ppv) return E_POINTER;
        *ppv = nullptr;
        if (riid == IID_IUnknown || riid == IID_IExplorerCommand)
            *ppv = static_cast<IExplorerCommand*>(this);
        else if (riid == IID_IObjectWithSite)
            *ppv = static_cast<IObjectWithSite*>(this);
        else
            return E_NOINTERFACE;
        AddRef();
        return S_OK;
    }
    STDMETHODIMP_(ULONG) AddRef() override { return InterlockedIncrement(&m_ref); }
    STDMETHODIMP_(ULONG) Release() override
    {
        LONG r = InterlockedDecrement(&m_ref);
        if (r == 0) delete this;
        return r;
    }

    // IObjectWithSite
    STDMETHODIMP SetSite(IUnknown* site) override
    {
        if (site) site->AddRef();
        if (m_site) m_site->Release();
        m_site = site;
        return S_OK;
    }
    STDMETHODIMP GetSite(REFIID riid, void** ppv) override
    {
        if (!m_site) { if (ppv) *ppv = nullptr; return E_FAIL; }
        return m_site->QueryInterface(riid, ppv);
    }

    // IExplorerCommand
    STDMETHODIMP GetTitle(IShellItemArray*, LPWSTR* name) override
    {
        const wchar_t* s = L"";
        switch (m_kind) {
        case K_ROOT:   s = Tr(kTitleRoot);   break;
        case K_COLOR:  s = Tr(kColors[m_idx].name); break;
        case K_CHOOSE: s = Tr(kTitleChoose); break;
        case K_RESET:  s = Tr(kTitleReset);  break;
        default: break;
        }
        return SHStrDupW(s, name);
    }

    STDMETHODIMP GetIcon(IShellItemArray*, LPWSTR* icon) override
    {
        const wchar_t* id = nullptr;
        switch (m_kind) {
        case K_ROOT:  id = L"root";               break;
        case K_COLOR: id = kColors[m_idx].id;     break;
        case K_RESET: id = L"default";            break;
        default: break;
        }
        *icon = nullptr;
        if (!id) return E_NOTIMPL;
        wchar_t path[MAX_PATH];
        if (!BuildPath(path, ARRAYSIZE(path), L"icons", id, L".ico")) return E_FAIL;
        return SHStrDupW(path, icon);
    }

    STDMETHODIMP GetToolTip(IShellItemArray*, LPWSTR* tip) override { *tip = nullptr; return E_NOTIMPL; }
    STDMETHODIMP GetCanonicalName(GUID* g) override { *g = GUID_NULL; return E_NOTIMPL; }

    STDMETHODIMP GetState(IShellItemArray*, BOOL, EXPCMDSTATE* state) override
    {
        *state = ECS_ENABLED;       // deliberately no I/O here: this runs on the menu-building path
        return S_OK;
    }

    STDMETHODIMP GetFlags(EXPCMDFLAGS* flags) override
    {
        switch (m_kind) {
        case K_ROOT: *flags = ECF_HASSUBCOMMANDS; break;
        case K_SEP:  *flags = ECF_ISSEPARATOR;    break;
        default:     *flags = ECF_DEFAULT;        break;
        }
        return S_OK;
    }

    STDMETHODIMP EnumSubCommands(IEnumExplorerCommand** e) override;

    STDMETHODIMP Invoke(IShellItemArray* items, IBindCtx*) override
    {
        if (!items || m_kind == K_ROOT || m_kind == K_SEP) return S_OK;

        wchar_t icon[MAX_PATH];
        const wchar_t* iconPath = nullptr;                  // nullptr == reset
        if (m_kind == K_COLOR) {
            if (!BuildPath(icon, ARRAYSIZE(icon), L"icons", kColors[m_idx].id, L".ico")) return E_FAIL;
            iconPath = icon;
        } else if (m_kind == K_CHOOSE) {
            if (!PickIcon(OwnerWindow(), icon)) return S_OK;    // cancelled
            iconPath = icon;
        }

        DWORD count = 0;
        if (FAILED(items->GetCount(&count))) return E_FAIL;
        bool allOk = true;
        for (DWORD i = 0; i < count; ++i) {
            IShellItem* it = nullptr;
            if (FAILED(items->GetItemAt(i, &it))) { allOk = false; continue; }
            PWSTR path = nullptr;
            if (SUCCEEDED(it->GetDisplayName(SIGDN_FILESYSPATH, &path))) {
                bool ok = iconPath ? SetFolderIcon(path, iconPath, it) : ResetFolderIcon(path, it);
                allOk = allOk && ok;
                CoTaskMemFree(path);
            }
            it->Release();
        }
        if (!allOk)
            MessageBoxW(OwnerWindow(), Tr(kErrText), Tr(kTitleRoot), MB_OK | MB_ICONWARNING);
        return S_OK;
    }

private:
    HWND OwnerWindow()
    {
        HWND h = nullptr;
        IOleWindow* w = nullptr;
        if (m_site && SUCCEEDED(m_site->QueryInterface(IID_IOleWindow, (void**)&w))) {
            w->GetWindow(&h);
            w->Release();
        }
        return h;
    }

    LONG m_ref;
    Kind m_kind;
    ULONG m_idx;
    IUnknown* m_site;
};

// Sub-command list: colours, separator, choose, reset
class CEnum : public IEnumExplorerCommand
{
public:
    explicit CEnum(IUnknown* site, ULONG pos = 0) : m_ref(1), m_pos(pos), m_site(site)
    {
        if (m_site) m_site->AddRef();
        InterlockedIncrement(&g_objects);
    }
    virtual ~CEnum()
    {
        if (m_site) m_site->Release();
        InterlockedDecrement(&g_objects);
    }

    STDMETHODIMP QueryInterface(REFIID riid, void** ppv) override
    {
        if (!ppv) return E_POINTER;
        if (riid == IID_IUnknown || riid == IID_IEnumExplorerCommand) {
            *ppv = static_cast<IEnumExplorerCommand*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    STDMETHODIMP_(ULONG) AddRef() override { return InterlockedIncrement(&m_ref); }
    STDMETHODIMP_(ULONG) Release() override
    {
        LONG r = InterlockedDecrement(&m_ref);
        if (r == 0) delete this;
        return r;
    }

    STDMETHODIMP Next(ULONG celt, IExplorerCommand** out, ULONG* fetched) override
    {
        ULONG got = 0;
        while (got < celt && m_pos < kTotal) {
            Kind k; ULONG idx = 0;
            if (m_pos < kColorCount)            { k = K_COLOR; idx = m_pos; }
            else if (m_pos == kColorCount)      k = K_SEP;
            else if (m_pos == kColorCount + 1)  k = K_CHOOSE;
            else                                k = K_RESET;
            CCommand* c = new CCommand(k, idx, m_site);
            if (!c) break;
            out[got++] = c;                     // ref count 1 is handed to the caller
            ++m_pos;
        }
        if (fetched) *fetched = got;
        return got == celt ? S_OK : S_FALSE;
    }
    STDMETHODIMP Skip(ULONG n) override { m_pos = (m_pos + n > kTotal) ? kTotal : m_pos + n; return S_OK; }
    STDMETHODIMP Reset() override { m_pos = 0; return S_OK; }
    STDMETHODIMP Clone(IEnumExplorerCommand** e) override
    {
        *e = new CEnum(m_site, m_pos);
        return *e ? S_OK : E_OUTOFMEMORY;
    }

private:
    static const ULONG kTotal = kColorCount + 3;
    LONG m_ref;
    ULONG m_pos;
    IUnknown* m_site;
};

STDMETHODIMP CCommand::EnumSubCommands(IEnumExplorerCommand** e)
{
    *e = nullptr;
    if (m_kind != K_ROOT) return E_NOTIMPL;
    *e = new CEnum(m_site);
    return *e ? S_OK : E_OUTOFMEMORY;
}

// ---------------------------------------------------------------------------
// Class factory + DLL exports
// ---------------------------------------------------------------------------
class CFactory : public IClassFactory
{
public:
    CFactory() : m_ref(1) { InterlockedIncrement(&g_objects); }
    virtual ~CFactory() { InterlockedDecrement(&g_objects); }

    STDMETHODIMP QueryInterface(REFIID riid, void** ppv) override
    {
        if (!ppv) return E_POINTER;
        if (riid == IID_IUnknown || riid == IID_IClassFactory) {
            *ppv = static_cast<IClassFactory*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    STDMETHODIMP_(ULONG) AddRef() override { return InterlockedIncrement(&m_ref); }
    STDMETHODIMP_(ULONG) Release() override
    {
        LONG r = InterlockedDecrement(&m_ref);
        if (r == 0) delete this;
        return r;
    }
    STDMETHODIMP CreateInstance(IUnknown* outer, REFIID riid, void** ppv) override
    {
        if (!ppv) return E_POINTER;
        *ppv = nullptr;
        if (outer) return CLASS_E_NOAGGREGATION;
        CCommand* c = new CCommand(K_ROOT);
        if (!c) return E_OUTOFMEMORY;
        HRESULT hr = c->QueryInterface(riid, ppv);
        c->Release();
        return hr;
    }
    STDMETHODIMP LockServer(BOOL lock) override
    {
        if (lock) InterlockedIncrement(&g_locks); else InterlockedDecrement(&g_locks);
        return S_OK;
    }
private:
    LONG m_ref;
};

BOOL WINAPI DllMain(HINSTANCE h, DWORD reason, LPVOID)
{
    if (reason == DLL_PROCESS_ATTACH) {
        g_hInst = h;
        DisableThreadLibraryCalls(h);
    }
    return TRUE;
}

// exported through ColourLabelShell.def
STDAPI DllGetClassObject(REFCLSID clsid, REFIID riid, LPVOID* ppv)
{
    if (!ppv) return E_POINTER;
    *ppv = nullptr;
    if (!IsEqualCLSID(clsid, CLSID_ColourLabelClassic) && !IsEqualCLSID(clsid, CLSID_ColourLabelModern))
        return CLASS_E_CLASSNOTAVAILABLE;
    CFactory* f = new CFactory();
    if (!f) return E_OUTOFMEMORY;
    HRESULT hr = f->QueryInterface(riid, ppv);
    f->Release();
    return hr;
}

STDAPI DllCanUnloadNow()
{
    return (g_objects == 0 && g_locks == 0) ? S_OK : S_FALSE;
}
