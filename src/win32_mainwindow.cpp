#include "win32_mainwindow.hpp"
#include "platform.hpp"
#include "game.hpp"
#include "image.hpp"
#include "win32_business.hpp"

#include "win32_control_table.inc"

#include <commctrl.h>
#include <commdlg.h>
#include <shlobj.h>
#include <windowsx.h>
#include <algorithm>
#include <cstdlib>
#include <json.hpp>
#include <optional>
#include <sstream>
#include <stdexcept>

namespace banshou {
namespace {

constexpr UINT kSessionStateMessage = WM_APP + 1;
constexpr UINT_PTR kSmokeTimer = 0xB001;
constexpr UINT_PTR kDiagnosticTimer = 0xB002;
static_assert(kSmokeTimer != 3 && kSmokeTimer != 4,
              "smoke timer must not collide with the periodic timers");
constexpr int kClientWidth = 700;
constexpr int kClientHeight = 530;
constexpr int kFrameX = 9;
constexpr int kFrameY = 77;
constexpr int kFrameWidth = 681;
constexpr int kFrameHeight = 389;
constexpr int kCentralPage = 255;
constexpr int kHiddenPage = 8;
constexpr int kFrameId = 1500;
constexpr UINT_PTR kFrameSubclass = 1;
constexpr UINT_PTR kPanelSubclass = 2;
constexpr UINT_PTR kCellSubclass = 3;
constexpr UINT_PTR kControlSubclass = 4;
constexpr COLORREF kTransparent = 0xFFFFFFFFu;
constexpr int kToolPadding = 8;
constexpr int kToolGap = 2;

const char *const kPatchKeys[] = {
    "control_friendly", "control_all_factions", "control_no_ai",
    "control_move_after_wait", "control_move_255", "control_pass_through",
    "control_auto_return"};

struct WinStyleDesc {
  const wchar_t *name;
  COLORREF text;
  COLORREF back;
  bool sunken;
  const wchar_t *face;
  int pointSize;
  bool centre;
  int imageId;
};

const WinStyleDesc kStyles[] = {
    {L"label_title", RGB(0, 0, 0), kTransparent, false, nullptr, 0, true, 0},
    {L"label_pivot", RGB(0, 0, 0), RGB(255, 255, 255), true, nullptr, 0, false,
     105},
    {L"label_window1", RGB(0, 255, 0), RGB(5, 5, 5), true, nullptr, 0, false, 0},
    {L"label_window2", RGB(0, 255, 0), RGB(5, 5, 5), true, nullptr, 0, false, 0},
    {L"label_help", RGB(255, 0, 4), kTransparent, false, L"黑体", 9, false, 0},
    {L"label", RGB(0, 0, 0), RGB(253, 255, 244), false, nullptr, 0, false, 0},
};

struct WinTableDesc {
  const wchar_t *name;
  int columns;
  const wchar_t *titles[6];
  int widths[6];
};

const WinTableDesc kTables[] = {
    {L"listview_var_1",
     3,
     {L"布尔", L"值", L"地址", nullptr, nullptr, nullptr},
     {60, 55, 95, 0, 0, 0}},
    {L"listview_var_2",
     3,
     {L"整型", L"值", L"地址", nullptr, nullptr, nullptr},
     {45, 75, 90, 0, 0, 0}},
    {L"listview_var_3",
     3,
     {L"指针", L"值", L"地址", nullptr, nullptr, nullptr},
     {45, 75, 90, 0, 0, 0}},
    {L"listview_diy",
     6,
     {L"变量名", L"值", L"值解释", L"地址", L"字节数", L"注释"},
     {100, 80, 90, 70, 45, 230}},
};

const WinStyleDesc *styleOf(const wchar_t *name) {
  for (const auto &style : kStyles)
    if (wcscmp(style.name, name) == 0)
      return &style;
  return nullptr;
}

constexpr wchar_t kDragPreviewClass[] = L"BanshouDragPreview";

LRESULT CALLBACK dragPreviewProc(HWND hwnd, UINT message, WPARAM wparam,
                                 LPARAM lparam) {
  switch (message) {
  case WM_ERASEBKGND:
    return 1;
  case WM_NCHITTEST:
    return HTTRANSPARENT;
  case WM_PAINT: {
    PAINTSTRUCT paint{};
    HDC dc = BeginPaint(hwnd, &paint);
    RECT client{};
    GetClientRect(hwnd, &client);
    FillRect(dc, &client, reinterpret_cast<HBRUSH>(GetStockObject(WHITE_BRUSH)));
    auto bitmap = reinterpret_cast<HBITMAP>(
        GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (bitmap) {
      BITMAP info{};
      if (GetObjectW(bitmap, sizeof(info), &info) && info.bmWidth > 0 &&
          info.bmHeight > 0) {
        HDC memory = CreateCompatibleDC(dc);
        HGDIOBJ previous = SelectObject(memory, bitmap);
        SetStretchBltMode(dc, HALFTONE);
        StretchBlt(dc, 0, 0, client.right, client.bottom, memory, 0, 0,
                   info.bmWidth, info.bmHeight, SRCCOPY);
        SelectObject(memory, previous);
        DeleteDC(memory);
      }
    }
    DrawEdge(dc, &client, EDGE_SUNKEN, BF_RECT);
    EndPaint(hwnd, &paint);
    return 0;
  }
  default:
    break;
  }
  return DefWindowProcW(hwnd, message, wparam, lparam);
}

const WinTableDesc *tableOf(const wchar_t *name) {
  for (const auto &table : kTables)
    if (wcscmp(table.name, name) == 0)
      return &table;
  return nullptr;
}

HFONT makeFont(HDC dc, int pointSize, const wchar_t *face = nullptr) {
  LOGFONTW font{};
  font.lfHeight = -MulDiv(pointSize, GetDeviceCaps(dc, LOGPIXELSY), 72);
  font.lfCharSet = GB2312_CHARSET;
  font.lfQuality = CLEARTYPE_QUALITY;
  wcscpy_s(font.lfFaceName, face ? face : L"微软雅黑");
  return CreateFontIndirectW(&font);
}

const wchar_t *windowClass() { return L"BanshouNativeWindow"; }

struct StartupOptions {
  std::optional<uint32_t> attachPid;
  std::wstring smokePath;
  std::wstring diagnosticPath;
  bool smokeExit = false;
  bool diagnosticExit = false;
};

bool parseOptions(int argc, wchar_t **argv, StartupOptions &options) {
  for (int i = 1; i < argc; ++i) {
    const std::wstring option = argv[i];
    const auto next = [&](std::wstring &value) {
      if (i + 1 >= argc)
        return false;
      value = argv[++i];
      return true;
    };
    if (option == L"--attach-pid") {
      std::wstring value;
      if (!next(value))
        return false;
      try {
        const auto parsed = std::stoul(value);
        if (!parsed || parsed > 0xFFFFFFFFull)
          return false;
        options.attachPid = uint32_t(parsed);
      } catch (...) {
        return false;
      }
    } else if (option == L"--startup-smoke-output") {
      if (!next(options.smokePath))
        return false;
    } else if (option == L"--startup-smoke-exit") {
      options.smokeExit = true;
    } else if (option == L"--diagnostic-output") {
      if (!next(options.diagnosticPath))
        return false;
    } else if (option == L"--diagnostic-exit") {
      options.diagnosticExit = true;
    }
  }
  if (!options.diagnosticPath.empty() && !options.attachPid)
    return false;
  if (options.diagnosticExit && options.diagnosticPath.empty())
    return false;
  if (options.smokeExit && options.smokePath.empty())
    return false;
  if (!options.smokePath.empty() && options.attachPid)
    return false;
  return true;
}

bool isClass(HWND hwnd, const wchar_t *name) {
  if (!hwnd)
    return false;
  wchar_t buffer[64] = {};
  GetClassNameW(hwnd, buffer, 63);
  return wcscmp(buffer, name) == 0;
}

// ---------------------------------------------------------------------------
// Control patch probing.  Patch recipes contain the bytes the feature
// replaces, so an already-patched runtime cannot be matched by the original
// signature.  Wildcarding only the replaced bytes keeps every surrounding
// instruction byte exact while allowing the probe to observe both states.
// ---------------------------------------------------------------------------
struct RawPatchObservation {
  // 0=unavailable, 1=original, 2=patched, 3=mixed/foreign
  int state = 0;
  std::string reason;
  std::vector<ResolvedPatch> sites;
};

MaskedSignature wildcardSignature(const MaskedSignature &signature, int offset,
                                  size_t length) {
  auto masked = signature;
  for (size_t i = 0; i < length; ++i) {
    const int index = offset + int(i);
    if (index < 0 || size_t(index) >= masked.mask.size())
      continue;
    masked.mask[size_t(index)] = 0;
  }
  return masked;
}

uint32_t relativeCallTarget(const PEImage &image, uint32_t address) {
  const auto bytes = image.readVA(address, 5);
  if (bytes.size() != 5 || bytes[0] != 0xE8)
    throw Error("调用点不是 CALL rel32");
  const auto relative = int32_t(number(bytes, 1, 4));
  return uint32_t(int64_t(address) + 5 + relative);
}

RawPatchObservation observeLocatorList(const PEImage &image,
                                       const Json &locators) {
  RawPatchObservation out;
  if (!locators.is_array() || locators.empty()) {
    out.reason = "缺少补丁签名配方";
    return out;
  }
  bool allOriginal = true, allPatched = true;
  for (const auto &item : locators) {
    if (!item.is_array() || item.size() < 4) {
      out.reason = "补丁签名配方格式无效";
      return out;
    }
    const auto pattern = item.at(0).get<std::string>();
    const auto offset = item.at(1).get<int>();
    auto original = unhex(item.at(2).at("hex").get<std::string>());
    auto replacement = unhex(item.at(3).at("hex").get<std::string>());
    if (!original.size() || original.size() != replacement.size()) {
      out.reason = "补丁替换长度不一致";
      return out;
    }
    MaskedSignature signature;
    try {
      signature = MaskedSignature::parse(pattern);
    } catch (const std::exception &error) {
      out.reason = std::string("补丁签名无效: ") + error.what();
      return out;
    }
    auto hits = image.findSignature(
        wildcardSignature(signature, offset, original.size()), true);
    if (hits.size() != 1) {
      out.reason = "补丁签名匹配数为" + std::to_string(hits.size());
      return out;
    }
    const auto address = checkedAddress(hits.front(), uint64_t(offset));
    const auto current = image.readVA(address, original.size());
    if (current == original) {
      allPatched = false;
    } else if (current == replacement) {
      allOriginal = false;
    } else {
      allOriginal = false;
      allPatched = false;
    }
    out.sites.push_back({address, std::move(original),
                         std::move(replacement)});
  }
  if (allOriginal)
    out.state = 1;
  else if (allPatched)
    out.state = 2;
  else {
    out.state = 3;
    out.reason = "补丁站点状态不一致，拒绝接管";
  }
  return out;
}

bool uniqueWildcardHit(const PEImage &image, const std::string &pattern,
                       int offset, size_t length, uint32_t &hit,
                       std::string &reason) {
  try {
    auto hits = image.findSignature(
        wildcardSignature(MaskedSignature::parse(pattern), offset, length),
        true);
    if (hits.size() != 1) {
      reason = "自动回归签名匹配数为" + std::to_string(hits.size());
      return false;
    }
    hit = hits.front();
    return true;
  } catch (const std::exception &error) {
    reason = std::string("自动回归签名无效: ") + error.what();
    return false;
  }
}


}  // namespace

Win32MainWindow::Win32MainWindow(HINSTANCE instance, bool diagnostic)
    : instance_(instance), diagnostic_(diagnostic) {}

Win32MainWindow::~Win32MainWindow() {
  session_.detach();
  if (hwnd_ && IsWindow(hwnd_)) {
    endCellEdit(true);
    if (business_)
      releaseControlPatches();
    KillTimer(hwnd_, 3);
    KillTimer(hwnd_, 4);
    KillTimer(hwnd_, 5);
  }
  hideDragPreview();
  if (dragPreview_) {
    DestroyWindow(dragPreview_);
    dragPreview_ = nullptr;
  }
  if (dragBitmap_) {
    DeleteObject(dragBitmap_);
    dragBitmap_ = nullptr;
  }
  if (dragCursor_) {
    DestroyIcon(reinterpret_cast<HICON>(dragCursor_));
    dragCursor_ = nullptr;
  }
  commandHandler_ = nullptr;
  notifyHandler_ = nullptr;
  timerHandler_ = nullptr;
  contextMenuHandler_ = nullptr;
  business_.reset();
  if (hwnd_ && IsWindow(hwnd_))
    DestroyWindow(hwnd_);
  for (HFONT font : fonts_)
    DeleteObject(font);
  for (auto &entry : brushes_)
    DeleteObject(entry.second);
  if (faceBrush_)
    DeleteObject(faceBrush_);
}

HWND Win32MainWindow::control(const wchar_t *name) const {
  const auto found = byName_.find(name);
  return found == byName_.end() ? nullptr : found->second;
}

HWND Win32MainWindow::pagePanel(int page) const {
  if (page < 0 || page > 8)
    return nullptr;
  return pages_[page];
}

HWND Win32MainWindow::toolButton(int index) const {
  return index >= 0 && index < 8 ? toolButtons_[index] : nullptr;
}

int Win32MainWindow::idOf(const wchar_t *name) const {
  for (const auto &entry : kControls)
    if (wcscmp(entry.name, name) == 0)
      return entry.id;
  return 0;
}

int Win32MainWindow::controlKindOf(int id) const {
  const auto found = byId_.find(id);
  return found == byId_.end() ? -1 : found->second->kind;
}

void Win32MainWindow::setStatus(const std::wstring &text) {
  statusText_ = text;
  if (HWND label = control(L"label_window2"))
    SetWindowTextW(label, text.c_str());
}

void Win32MainWindow::showPage(int page) {
  if (page < 0 || page >= 8)
    return;
  endCellEdit(true);
  currentPage_ = page;
  for (int i = 0; i < 9; ++i) {
    if (pages_[i])
      ShowWindow(pages_[i], i == page ? SW_SHOW : SW_HIDE);
  }
  for (int i = 0; i < 8; ++i) {
    if (toolButtons_[i])
      InvalidateRect(toolButtons_[i], nullptr, TRUE);
  }
  if (business_ && memory_) {
    try {
      business_->refreshCurrentPage(page);
    } catch (const std::exception &error) {
      setStatus(wide(error.what()));
    }
  }
}

void Win32MainWindow::applyInitialState() {
  if (HWND title = control(L"label_title")) {
    SetWindowTextW(title, L"");
    ShowWindow(title, SW_HIDE);
  }
  setText(L"label_window1", L"");
  setStatus(L"未附加");
  setChecked(L"version_1", true);
  setChecked(L"war_kind_1", true);
  for (int i = 1; i <= 3; ++i) {
    const std::wstring name = L"var_input_" + std::to_wstring(i);
    setText(name.c_str(), L"0");
  }
  setText(L"war_input_47", L"0");
  setText(L"war_input_48", L"0");
  setText(L"war_input_49", L"255");
  setText(L"war_input_50", L"255");
  for (int i = 0; i < 8; ++i)
    if (toolButtons_[i])
      EnableWindow(toolButtons_[i], FALSE);
  if (pages_[0])
    EnableWindow(pages_[0], FALSE);
}

bool Win32MainWindow::create() {
  try {
    return createImpl();
  } catch (const std::exception &error) {
    startupError_ = wide(error.what());
    log(std::string("create failed: ") + error.what());
    return false;
  } catch (...) {
    startupError_ = L"未知异常";
    log("create failed: unknown exception");
    return false;
  }
}

bool Win32MainWindow::createImpl() {
  faceBrush_ = CreateSolidBrush(GetSysColor(COLOR_BTNFACE));

  WNDCLASSEXW wc{};
  wc.cbSize = sizeof(wc);
  wc.style = CS_HREDRAW | CS_VREDRAW;
  wc.lpfnWndProc = proc;
  wc.hInstance = instance_;
  wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
  wc.hIcon = LoadIconW(instance_, MAKEINTRESOURCEW(101));
  wc.lpszClassName = windowClass();
  wc.hbrBackground = faceBrush_;
  if (!RegisterClassExW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
    startupError_ = L"窗口类注册失败";
    return false;
  }

  const DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
  RECT outer{0, 0, kClientWidth, kClientHeight};
  AdjustWindowRectEx(&outer, style, FALSE, 0);
  hwnd_ = CreateWindowExW(0, windowClass(), L"曹操传通用调试器 by Puluo", style,
                          CW_USEDEFAULT, CW_USEDEFAULT,
                          outer.right - outer.left, outer.bottom - outer.top,
                          nullptr, nullptr, instance_, this);
  if (!hwnd_)
    return false;

  WNDCLASSEXW previewClass{};
  previewClass.cbSize = sizeof(previewClass);
  previewClass.lpfnWndProc = dragPreviewProc;
  previewClass.hInstance = instance_;
  previewClass.hCursor = LoadCursorW(nullptr, IDC_ARROW);
  previewClass.hbrBackground =
      reinterpret_cast<HBRUSH>(GetStockObject(WHITE_BRUSH));
  previewClass.lpszClassName = kDragPreviewClass;
  RegisterClassExW(&previewClass);

  // Session notices are posted from the attach worker.  Capture only the
  // window handle, never `this`, so a late notice cannot touch a destroyed
  // window object.
  session_.onState = [window = hwnd_](SessionState state, uint64_t generation,
                                      const std::string &error) {
    if (!IsWindow(window))
      return;
    auto *notice = new Win32MainWindow::SessionNotice{state, generation, error};
    if (!PostMessageW(window, kSessionStateMessage, 0,
                      reinterpret_cast<LPARAM>(notice)))
      delete notice;
  };

  HDC dc = GetDC(hwnd_);
  defaultFont_ = makeFont(dc, 9);
  fonts_.push_back(defaultFont_);
  for (int size : {8, 10}) {
    HFONT font = makeFont(dc, size);
    fonts_.push_back(font);
    fontBySize_[size] = font;
  }
  TEXTMETRICW metrics{};
  SelectObject(dc, defaultFont_);
  GetTextMetricsW(dc, &metrics);
  ReleaseDC(hwnd_, dc);

  const int buttonHeight = metrics.tmHeight + 8;
  toolbarHeight_ = buttonHeight + 6;
  comboDropHeight_ = std::max(120, int(metrics.tmHeight) * 12 + 8);

  createFrame();
  createControls();
  createTools();

  business_ = std::make_unique<Win32Business>(*this);
  wireBusiness();
  business_->populateCatalogs();
  // Establish the legacy 3+1 talent layout before the first paint; the
  // extended 4+2 layout is applied after a 6.6 profile is attached.
  business_->updateEffectLayout();
  applyInitialState();

  showPage(0);
  return true;
}

void Win32MainWindow::initializeDiy() {
  // Python prefers the user data directory, then the legacy executable
  // directory, then the resource/current directory.  The first run copies
  // DIY.csv from the executable next to the user copy.
  const auto executable = exePath();
  const auto appDiy = executable.substr(0, executable.find_last_of(L"\\/")) +
                      L"\\DIY.csv";
  wchar_t localPath[MAX_PATH] = {};
  std::wstring userDiy;
  std::wstring legacyUserDiy;
  if (SUCCEEDED(SHGetFolderPathW(nullptr, CSIDL_LOCAL_APPDATA, nullptr, 0,
                                 localPath))) {
    userDiy = std::wstring(localPath) + L"\\CaoCaoZhuan\\Banshou\\DIY.csv";
    legacyUserDiy =
        std::wstring(localPath) + L"\\CaoCaoToolbox\\扳手\\DIY.csv";
  }
  std::wstring chosen;
  for (const auto &candidate : {userDiy, legacyUserDiy, appDiy,
                                std::wstring(L"DIY.csv")}) {
    if (!candidate.empty() &&
        GetFileAttributesW(candidate.c_str()) != INVALID_FILE_ATTRIBUTES) {
      chosen = candidate;
      break;
    }
  }
  if (chosen.empty()) {
    diyPath_.clear();
    if (business_) {
      try {
        business_->loadDiy();
      } catch (...) {
      }
    }
    return;
  }
  if (!userDiy.empty() && chosen != userDiy &&
      GetFileAttributesW(userDiy.c_str()) == INVALID_FILE_ATTRIBUTES) {
    const std::wstring directory =
        userDiy.substr(0, userDiy.find_last_of(L"\\"));
    SHCreateDirectoryExW(nullptr, directory.c_str(), nullptr);
    CopyFileW(chosen.c_str(), userDiy.c_str(), FALSE);
  }
  const bool userCopy =
      !userDiy.empty() &&
      GetFileAttributesW(userDiy.c_str()) != INVALID_FILE_ATTRIBUTES;
  diyPath_ = userCopy ? userDiy : chosen;
  if (business_) {
    try {
      business_->loadDiy();
    } catch (const std::exception &error) {
      setStatus(L"DIY.csv 加载失败：" + wide(error.what()));
    }
  }
}

void Win32MainWindow::createFrame() {
  frame_ = CreateWindowExW(0, L"STATIC", L"",
                           WS_CHILD | WS_CLIPSIBLINGS | WS_VISIBLE,
                           kFrameX, kFrameY + toolbarHeight_, kFrameWidth,
                           kFrameHeight, hwnd_,
                           reinterpret_cast<HMENU>(static_cast<intptr_t>(kFrameId)),
                           instance_, nullptr);
  byName_[L"frame"] = frame_;
  SetWindowSubclass(frame_, containerProc, kFrameSubclass,
                    reinterpret_cast<DWORD_PTR>(this));
}

void Win32MainWindow::createControls() {
  for (const auto &entry : kControls) {
    if (entry.kind != CTL_PAGE)
      continue;
    const HWND parent = frame_ ? frame_ : hwnd_;
    HWND panel = CreateWindowExW(0, L"STATIC", L"",
                                 WS_CHILD | WS_CLIPSIBLINGS, entry.x, entry.y,
                                 entry.w, entry.h, parent,
                                 reinterpret_cast<HMENU>(static_cast<intptr_t>(entry.id)),
                                 instance_, nullptr);
    if (!panel)
      continue;
    controls_.push_back(panel);
    byName_[entry.name] = panel;
    byId_[entry.id] = &entry;
    if (entry.page >= 0 && entry.page <= kHiddenPage)
      pages_[entry.page] = panel;
    SetWindowSubclass(panel, containerProc, kPanelSubclass,
                      reinterpret_cast<DWORD_PTR>(this));
  }

  for (const auto &entry : kControls) {
    if (entry.kind == CTL_PAGE)
      continue;
    const WinStyleDesc *style = styleOf(entry.name);
    const wchar_t *className = nullptr;
    DWORD styleBits = WS_CHILD | WS_VISIBLE;
    switch (entry.kind) {
    case CTL_LABEL:
      className = L"STATIC";
      styleBits |= SS_LEFT;
      if (entry.align == 1) styleBits = (styleBits & ~SS_LEFT) | SS_RIGHT;
      if (entry.align == 2) styleBits = (styleBits & ~SS_LEFT) | SS_CENTER;
      break;
    case CTL_EDIT:
      className = L"EDIT";
      styleBits |= WS_BORDER | ES_AUTOHSCROLL;
      break;
    case CTL_COMBO:
      className = L"COMBOBOX";
      styleBits |= CBS_DROPDOWNLIST | WS_VSCROLL;
      break;
    case CTL_BUTTON:
      className = L"BUTTON";
      styleBits |= BS_PUSHBUTTON;
      break;
    case CTL_CHECK:
      className = L"BUTTON";
      styleBits |= BS_AUTOCHECKBOX;
      break;
    case CTL_RADIO:
      className = L"BUTTON";
      styleBits |= BS_AUTORADIOBUTTON;
      break;
    case CTL_LIST:
      className = L"LISTBOX";
      styleBits |= LBS_NOTIFY | WS_BORDER | WS_VSCROLL | LBS_HASSTRINGS;
      break;
    case CTL_TABLE:
      className = WC_LISTVIEW;
      styleBits |= LVS_REPORT | LVS_SINGLESEL | WS_BORDER;
      break;
    default:
      className = L"STATIC";
      break;
    }
    if (style) {
      if (style->sunken)
        styleBits |= SS_SUNKEN;
      if (style->centre)
        styleBits = (styleBits & ~SS_LEFT) | SS_CENTER;
      if (style->imageId)
        styleBits |= SS_BITMAP | SS_CENTERIMAGE;
    }

    HWND parent = hwnd_;
    int x = entry.x;
    int y = entry.y;
    if (entry.page >= 0 && entry.page <= kHiddenPage && pages_[entry.page])
      parent = pages_[entry.page];
    else
      y += toolbarHeight_;

    const int createHeight = entry.kind == CTL_COMBO
                                 ? std::max(entry.h, comboDropHeight_)
                                 : entry.h;
    HWND child = CreateWindowExW(
        0, className, entry.text, styleBits, x, y, entry.w, createHeight,
        parent, reinterpret_cast<HMENU>(static_cast<intptr_t>(entry.id)),
        instance_, nullptr);
    if (!child)
      continue;
    const int pointSize =
        style && style->pointSize ? style->pointSize : entry.pointSize;
    HFONT font = pointSize == 9 ? defaultFont_ : nullptr;
    if (!font) {
      const auto found = fontBySize_.find(pointSize);
      font = found == fontBySize_.end() ? defaultFont_ : found->second;
    }
    if (style && style->face) {
      HDC dc = GetDC(child);
      font = makeFont(dc, pointSize, style->face);
      ReleaseDC(child, dc);
      fonts_.push_back(font);
    }
    SendMessageW(child, WM_SETFONT, reinterpret_cast<WPARAM>(font), TRUE);
    if (entry.kind == CTL_COMBO) {
      for (size_t i = 0; i < kWinComboItemCount; ++i) {
        if (wcscmp(kWinComboItems[i].control, entry.name) != 0)
          continue;
        const LRESULT index = SendMessageW(
            child, CB_ADDSTRING, 0,
            reinterpret_cast<LPARAM>(kWinComboItems[i].text));
        if (index != CB_ERR)
          SendMessageW(child, CB_SETITEMDATA, WPARAM(index), LPARAM(index));
      }
    }
    if (style && style->imageId) {
      HBITMAP bitmap = static_cast<HBITMAP>(LoadImageW(
          instance_, MAKEINTRESOURCEW(style->imageId), IMAGE_BITMAP, 0, 0,
          LR_DEFAULTCOLOR));
      if (bitmap)
        SendMessageW(child, STM_SETIMAGE, IMAGE_BITMAP,
                     reinterpret_cast<LPARAM>(bitmap));
    }
    if (entry.kind == CTL_TABLE) {
      ListView_SetExtendedListViewStyle(
          child, LVS_EX_FULLROWSELECT | LVS_EX_GRIDLINES);
      if (const WinTableDesc *table = tableOf(entry.name)) {
        for (int column = 0; column < table->columns; ++column) {
          LVCOLUMNW info{};
          info.mask = LVCF_TEXT | LVCF_WIDTH | LVCF_FMT;
          info.fmt = LVCFMT_LEFT;
          info.cx = table->widths[column];
          info.pszText = const_cast<wchar_t *>(table->titles[column]);
          SendMessageW(child, LVM_INSERTCOLUMNW, WPARAM(column),
                       reinterpret_cast<LPARAM>(&info));
        }
      }
    }
    controls_.push_back(child);
    byName_[entry.name] = child;
    byId_[entry.id] = &entry;
    if (entry.kind == CTL_TABLE ||
        (entry.kind == CTL_LABEL &&
         wcscmp(entry.name, L"label_pivot") == 0)) {
      SetWindowSubclass(child, controlProc, kControlSubclass,
                        reinterpret_cast<DWORD_PTR>(this));
    }
    if (!entry.visible)
      ShowWindow(child, SW_HIDE);
  }
}

void Win32MainWindow::createTools() {
  HDC dc = GetDC(hwnd_);
  HGDIOBJ previous = SelectObject(dc, defaultFont_);
  int x = kFrameX;
  const int height = toolbarHeight_ - 6;
  const int y = 3;
  for (size_t i = 0; i < kWinToolCount; ++i) {
    SIZE extent{};
    GetTextExtentPoint32W(dc, kWinTools[i].text,
                          int(wcslen(kWinTools[i].text)), &extent);
    const int width = extent.cx + kToolPadding * 2;
    toolButtons_[i] = CreateWindowExW(
        0, L"BUTTON", kWinTools[i].text,
        WS_CHILD | WS_VISIBLE | BS_OWNERDRAW, x, y, width, height, hwnd_,
        reinterpret_cast<HMENU>(static_cast<intptr_t>(kWinTools[i].id)),
        instance_, nullptr);
    SendMessageW(toolButtons_[i], WM_SETFONT,
                 reinterpret_cast<WPARAM>(defaultFont_), TRUE);
    x += width + kToolGap;
  }
  SelectObject(dc, previous);
  ReleaseDC(hwnd_, dc);
}

void Win32MainWindow::paintTool(DRAWITEMSTRUCT *item) {
  if (!item || item->CtlID < 9000 || item->CtlID >= 9000 + int(kWinToolCount))
    return;
  FillRect(item->hDC, &item->rcItem, faceBrush_);
  const bool active = currentPage_ == int(item->CtlID - 9000);
  if (active || (item->itemState & ODS_SELECTED))
    DrawEdge(item->hDC, &item->rcItem, BDR_SUNKENOUTER, BF_RECT | BF_FLAT);
  SetBkMode(item->hDC, TRANSPARENT);
  SetTextColor(item->hDC, (item->itemState & ODS_DISABLED)
                              ? GetSysColor(COLOR_GRAYTEXT)
                              : RGB(0, 0, 0));
  HGDIOBJ previous = SelectObject(item->hDC, defaultFont_);
  RECT text = item->rcItem;
  DrawTextW(item->hDC, kWinTools[item->CtlID - 9000].text, -1, &text,
            DT_CENTER | DT_VCENTER | DT_SINGLELINE);
  SelectObject(item->hDC, previous);
}

void Win32MainWindow::wireBusiness() {
  auto *business = business_.get();
  commandHandler_ = [business, this](int id, HWND, WORD notification) {
    const int kind = controlKindOf(id);
    const auto fire = [&](const wchar_t *name, auto &&action) {
      if (id != idOf(name))
        return;
      try {
        action();
      } catch (const std::exception &error) {
        setStatus(wide(error.what()));
      }
    };
    const auto load = [&](const wchar_t *list, auto &&action) {
      if (id != idOf(list))
        return;
      try {
        action();
      } catch (const std::exception &error) {
        setStatus(wide(error.what()));
      }
    };

    // CBN_SELCHANGE and LBN_SELCHANGE are both 1.  Dispatch on the generated
    // control kind, so a list notification can never swallow combo handling
    // (or the reverse).
    if (notification == CBN_SELCHANGE) {
      if (kind != CTL_COMBO)
        return;
      if (id == idOf(L"war_input_11")) {
        business->refreshBattleStrategy();
        return;
      }
      if (id == idOf(L"diy_input_4")) {
        diySection_ = size_t(std::max(0, comboIndex(L"diy_input_4")));
        diyOffset_ = 0;
        try {
          business->refreshDiy();
        } catch (const std::exception &error) {
          setStatus(wide(error.what()));
        }
        return;
      }
      return;
    }
    if (notification == LBN_SELCHANGE) {
      if (kind != CTL_LIST)
        return;
      load(L"listview_data", [&] { business->loadPerson(); });
      load(L"listview_war", [&] { business->loadBattle(); });
      load(L"listview_item", [&] { business->refreshWarehouseDetails(); });
      load(L"listview_item_2", [&] { business->refreshWarehouseDetails(); });
      load(L"listview_item_3", [&] { business->loadEffect(); });
      load(L"listview_mk", [&] { business->loadFatal(); });
      return;
    }
    if (notification != BN_CLICKED)
      return;
    if (kind != CTL_BUTTON && kind != CTL_CHECK && kind != CTL_RADIO)
      return;
    fire(L"data_save", [&] { business->savePerson(); });
    fire(L"data_recal", [&] { business->recalculatePerson(); });
    fire(L"war_save", [&] { business->saveBattle(); });
    fire(L"war_life", [&] { business->reviveBattleUnit(); });
    fire(L"war_kill", [&] { business->killBattleArea(); });
    fire(L"war_connect", [&] { business->connectBattlePerson(); });
    fire(L"war_lockadd", [&] { business->addBattleLock(); });
    fire(L"war_locksub", [&] { business->removeBattleLock(); });
    fire(L"item_save", [&] { business->saveWarehouse(); });
    fire(L"item_all_1", [&] { business->warehouseBulk(1); });
    fire(L"item_all_2", [&] { business->warehouseBulk(2); });
    fire(L"item_all_3", [&] { business->warehouseBulk(3); });
    fire(L"item_save_2", [&] { business->saveEffect(); });
    fire(L"var_input_4", [&] { business->refreshVariables(0); });
    fire(L"var_input_5", [&] { business->refreshVariables(1); });
    fire(L"var_input_6", [&] { business->refreshVariables(2); });
    fire(L"var_save_1", [&] { business->saveVariable(0); });
    fire(L"var_save_2", [&] { business->saveVariable(1); });
    fire(L"var_save_3", [&] { business->saveVariable(2); });
    fire(L"diy_input_2", [&] { business->saveDiyValue(); });
    fire(L"item_save_4", [&] { business->saveFatal(); });
    fire(L"war_kind_1", [&] { business->refreshBattle(true); });
    fire(L"war_kind_2", [&] { business->refreshBattle(true); });
    fire(L"war_kind_3", [&] { business->refreshBattle(true); });

    if (id == idOf(L"checkBox_9")) {
      if (checked(L"checkBox_9"))
        SetTimer(hwnd_, 4, 1000, nullptr);
      else
        KillTimer(hwnd_, 4);
      setStatus(checked(L"checkBox_9") ? L"我军自动复活已开启"
                                       : L"我军自动复活已关闭");
      return;
    }
    if (id >= idOf(L"checkBox_1") && id <= idOf(L"checkBox_7")) {
      try {
        toggleControl(int(id - idOf(L"checkBox_1")));
      } catch (const std::exception &error) {
        setStatus(wide(error.what()));
      }
      return;
    }
    if (id == idOf(L"checkBox_8")) {
      const bool on = checked(L"checkBox_8");
      try {
        if (!memory_)
          throw Error("尚未附加游戏");
        setManagedAI(on);
        setStatus(on ? L"托管已开启" : L"托管已关闭，已恢复原 AI");
      } catch (const std::exception &error) {
        setChecked(L"checkBox_8", !on);
        setStatus(wide(error.what()));
      }
      return;
    }
  };
  notifyHandler_ = [](NMHDR *) {};
  timerHandler_ = [business, this](UINT_PTR timer) {
    if (timer == 3) {
      if (memory_ && !memory_->alive()) {
        handleAttachedProcessExit();
        return;
      }
      probeControlPatches();
      try {
        business->runBattleLocks();
      } catch (const std::exception &) {
      }
    } else if (timer == 4) {
      if (!checked(L"checkBox_9"))
        return;
      try {
        business->runAutoRevive();
      } catch (const std::exception &error) {
        KillTimer(hwnd_, timer);
        setChecked(L"checkBox_9", false);
        setStatus(L"自动复活已暂停，可重新勾选：" + wide(error.what()));
      }
    } else if (timer == 5) {
      KillTimer(hwnd_, 5);
      try {
        business->verifyBattleAfterSave();
      } catch (const std::exception &error) {
        setStatus(wide(error.what()));
      }
    }
  };
  contextMenuHandler_ = [business, this](HWND source, POINT point) {
    const int id = GetDlgCtrlID(source);
    try {
      if (id == idOf(L"listview_var_1") || id == idOf(L"var_save_1"))
        business->showBooleanMenu(source, point);
    } catch (const std::exception &error) {
      setStatus(wide(error.what()));
    }
  };
}

std::wstring Win32MainWindow::text(const wchar_t *name) const {
  const HWND handle = control(name);
  if (!handle)
    return {};
  const int length = GetWindowTextLengthW(handle);
  if (length <= 0)
    return {};
  std::wstring value(size_t(length) + 1, L'\0');
  GetWindowTextW(handle, value.data(), length + 1);
  value.resize(size_t(length));
  return value;
}

void Win32MainWindow::setText(const wchar_t *name, const std::wstring &value) {
  if (HWND handle = control(name))
    SetWindowTextW(handle, value.c_str());
}

void Win32MainWindow::setText(const wchar_t *name, uint64_t value) {
  setText(name, std::to_wstring(value));
}

namespace {
std::wstring trimmed(const std::wstring &value) {
  const auto begin = value.find_first_not_of(L" \t\r\n");
  if (begin == std::wstring::npos)
    return {};
  const auto end = value.find_last_not_of(L" \t\r\n");
  return value.substr(begin, end - begin + 1);
}
}  // namespace

uint64_t Win32MainWindow::number(const wchar_t *name, uint64_t maximum,
                                 const char *label) const {
  const std::wstring value = trimmed(text(name));
  const std::string field = label && *label ? label : "数值";
  if (value.empty())
    throw Error(field + "不能为空");
  size_t used = 0;
  try {
    const auto parsed = std::stoull(value, &used, 0);
    if (used != value.size())
      throw Error(field + "数值无效");
    if (parsed > maximum)
      throw Error(field + "数值越界");
    return parsed;
  } catch (const Error &) {
    throw;
  } catch (...) {
    throw Error(field + "数值无效");
  }
}

int32_t Win32MainWindow::signedNumber(const wchar_t *name,
                                      const char *label) const {
  const std::wstring value = trimmed(text(name));
  const std::string field = label && *label ? label : "数值";
  if (value.empty())
    throw Error(field + "不能为空");
  size_t used = 0;
  try {
    const auto parsed = std::stoll(value, &used, 0);
    if (used != value.size())
      throw Error(field + "数值无效");
    if (parsed < INT32_MIN || parsed > INT32_MAX)
      throw Error(field + "数值越界");
    return int32_t(parsed);
  } catch (const Error &) {
    throw;
  } catch (...) {
    throw Error(field + "数值无效");
  }
}

bool Win32MainWindow::checked(const wchar_t *name) const {
  const HWND handle = control(name);
  return handle && SendMessageW(handle, BM_GETCHECK, 0, 0) == BST_CHECKED;
}

void Win32MainWindow::setChecked(const wchar_t *name, bool value) {
  if (HWND handle = control(name)) {
    suppressNotifications_ = true;
    SendMessageW(handle, BM_SETCHECK, value ? BST_CHECKED : BST_UNCHECKED, 0);
    suppressNotifications_ = false;
  }
}

bool Win32MainWindow::enabled(const wchar_t *name) const {
  const HWND handle = control(name);
  return handle && IsWindowEnabled(handle);
}

int Win32MainWindow::comboIndex(const wchar_t *name) const {
  const HWND handle = control(name);
  return handle ? int(SendMessageW(handle, CB_GETCURSEL, 0, 0)) : -1;
}

void Win32MainWindow::setComboIndex(const wchar_t *name, int index) {
  if (HWND handle = control(name)) {
    suppressNotifications_ = true;
    SendMessageW(handle, CB_SETCURSEL, WPARAM(index), 0);
    suppressNotifications_ = false;
  }
}

uint64_t Win32MainWindow::comboData(const wchar_t *name,
                                    uint64_t fallback) const {
  const int index = comboIndex(name);
  if (index < 0)
    return fallback;
  const HWND handle = control(name);
  const LPARAM value = SendMessageW(handle, CB_GETITEMDATA, WPARAM(index), 0);
  return value == CB_ERR ? fallback : uint64_t(value);
}

bool Win32MainWindow::selectComboData(const wchar_t *name, uint64_t value) {
  const HWND handle = control(name);
  if (!handle)
    return false;
  const int count = int(SendMessageW(handle, CB_GETCOUNT, 0, 0));
  for (int index = 0; index < count; ++index) {
    const LPARAM item = SendMessageW(handle, CB_GETITEMDATA, WPARAM(index), 0);
    if (item != CB_ERR && uint64_t(item) == value) {
      setComboIndex(name, index);
      return true;
    }
  }
  setComboIndex(name, -1);
  return false;
}

int Win32MainWindow::addCombo(const wchar_t *name, const std::wstring &label,
                              uint64_t data) {
  const HWND handle = control(name);
  if (!handle)
    return -1;
  const int index = int(SendMessageW(handle, CB_ADDSTRING, 0,
                                     reinterpret_cast<LPARAM>(label.c_str())));
  SendMessageW(handle, CB_SETITEMDATA, WPARAM(index), LPARAM(data));
  return index;
}

void Win32MainWindow::clearControl(const wchar_t *name) {
  const HWND handle = control(name);
  if (!handle)
    return;
  if (editList_ == handle)
    endCellEdit(true);
  if (isClass(handle, WC_LISTVIEW))
    SendMessageW(handle, LVM_DELETEALLITEMS, 0, 0);
  else if (isClass(handle, L"ListBox"))
    SendMessageW(handle, LB_RESETCONTENT, 0, 0);
  else if (isClass(handle, L"ComboBox"))
    SendMessageW(handle, CB_RESETCONTENT, 0, 0);
  else
    SetWindowTextW(handle, L"");
}

int Win32MainWindow::listCount(const wchar_t *name) const {
  const HWND handle = control(name);
  if (!handle)
    return 0;
  return isClass(handle, WC_LISTVIEW)
             ? int(SendMessageW(handle, LVM_GETITEMCOUNT, 0, 0))
             : int(SendMessageW(handle, LB_GETCOUNT, 0, 0));
}

int Win32MainWindow::listSelection(const wchar_t *name) const {
  const HWND handle = control(name);
  if (!handle)
    return -1;
  if (isClass(handle, WC_LISTVIEW))
    return int(SendMessageW(handle, LVM_GETNEXTITEM, WPARAM(-1),
                            LVNI_SELECTED));
  return int(SendMessageW(handle, LB_GETCURSEL, 0, 0));
}

uint64_t Win32MainWindow::listData(const wchar_t *name, int row) const {
  const HWND handle = control(name);
  if (!handle || row < 0)
    return 0;
  if (isClass(handle, WC_LISTVIEW)) {
    LVITEMW item{};
    item.mask = LVIF_PARAM;
    item.iItem = row;
    if (!SendMessageW(handle, LVM_GETITEMW, 0,
                      reinterpret_cast<LPARAM>(&item)))
      return 0;
    return uint64_t(item.lParam);
  }
  const LPARAM value = SendMessageW(handle, LB_GETITEMDATA, WPARAM(row), 0);
  return value == LB_ERR ? 0 : uint64_t(value);
}

void Win32MainWindow::setListData(const wchar_t *name, int row, uint64_t data) {
  const HWND handle = control(name);
  if (!handle || row < 0)
    return;
  if (isClass(handle, WC_LISTVIEW)) {
    LVITEMW item{};
    item.mask = LVIF_PARAM;
    item.iItem = row;
    item.lParam = LPARAM(data);
    SendMessageW(handle, LVM_SETITEMW, 0, reinterpret_cast<LPARAM>(&item));
    return;
  }
  SendMessageW(handle, LB_SETITEMDATA, WPARAM(row), LPARAM(data));
}

int Win32MainWindow::addList(const wchar_t *name, const std::wstring &label,
                             uint64_t data) {
  const HWND handle = control(name);
  if (!handle)
    return -1;
  if (isClass(handle, WC_LISTVIEW)) {
    LVITEMW item{};
    item.mask = LVIF_TEXT | LVIF_PARAM;
    item.iItem = int(SendMessageW(handle, LVM_GETITEMCOUNT, 0, 0));
    item.pszText = const_cast<wchar_t *>(label.c_str());
    item.lParam = LPARAM(data);
    const int row = int(SendMessageW(handle, LVM_INSERTITEMW, 0,
                                     reinterpret_cast<LPARAM>(&item)));
    return row;
  }
  suppressNotifications_ = true;
  const int row = int(SendMessageW(handle, LB_ADDSTRING, 0,
                                   reinterpret_cast<LPARAM>(label.c_str())));
  SendMessageW(handle, LB_SETITEMDATA, WPARAM(row), LPARAM(data));
  suppressNotifications_ = false;
  return row;
}

int Win32MainWindow::addRow(const wchar_t *name,
                            const std::vector<std::wstring> &cells,
                            uint64_t data) {
  const HWND handle = control(name);
  if (!handle || cells.empty())
    return -1;
  if (!isClass(handle, WC_LISTVIEW)) {
    std::wstring joined;
    for (size_t i = 0; i < cells.size(); ++i) {
      if (i)
        joined += L"  ";
      joined += cells[i];
    }
    return addList(name, joined, data);
  }

  LVITEMW item{};
  item.mask = LVIF_TEXT | LVIF_PARAM;
  item.iItem = int(SendMessageW(handle, LVM_GETITEMCOUNT, 0, 0));
  item.pszText = const_cast<wchar_t *>(cells[0].c_str());
  item.lParam = LPARAM(data);
  const int row = int(SendMessageW(handle, LVM_INSERTITEMW, 0,
                                   reinterpret_cast<LPARAM>(&item)));
  if (row < 0)
    return -1;
  for (size_t column = 1; column < cells.size(); ++column) {
    LVITEMW cell{};
    cell.iSubItem = int(column);
    cell.pszText = const_cast<wchar_t *>(cells[column].c_str());
    SendMessageW(handle, LVM_SETITEMTEXTW, WPARAM(row),
                 reinterpret_cast<LPARAM>(&cell));
  }
  return row;
}

std::wstring Win32MainWindow::tableCellText(const wchar_t *name, int row,
                                            int column) const {
  const HWND handle = control(name);
  if (!handle || row < 0 || column < 0)
    return {};
  if (!isClass(handle, WC_LISTVIEW)) {
    if (column != 0)
      return {};
    wchar_t buffer[512] = {};
    SendMessageW(handle, LB_GETTEXT, WPARAM(row),
                 reinterpret_cast<LPARAM>(buffer));
    return buffer;
  }
  wchar_t buffer[512] = {};
  LVITEMW item{};
  item.iSubItem = column;
  item.pszText = buffer;
  item.cchTextMax = 511;
  SendMessageW(handle, LVM_GETITEMTEXTW, WPARAM(row),
               reinterpret_cast<LPARAM>(&item));
  return buffer;
}

int Win32MainWindow::tableColumnCount(const wchar_t *name) const {
  const HWND handle = control(name);
  if (!handle || !isClass(handle, WC_LISTVIEW))
    return 0;
  const HWND header = reinterpret_cast<HWND>(
      SendMessageW(handle, LVM_GETHEADER, 0, 0));
  return header ? int(SendMessageW(header, HDM_GETITEMCOUNT, 0, 0)) : 0;
}

bool Win32MainWindow::isListView(const wchar_t *name) const {
  return isClass(control(name), WC_LISTVIEW);
}

void Win32MainWindow::setEnabled(const wchar_t *name, bool enabled) {
  if (HWND handle = control(name))
    EnableWindow(handle, enabled ? TRUE : FALSE);
}

void Win32MainWindow::setVisible(const wchar_t *name, bool visible) {
  if (HWND handle = control(name))
    ShowWindow(handle, visible ? SW_SHOW : SW_HIDE);
}

void Win32MainWindow::setRect(const wchar_t *name, int x, int y, int width,
                              int height) {
  if (HWND handle = control(name))
    SetWindowPos(handle, nullptr, x, y, width, height, SWP_NOZORDER);
}

HBRUSH Win32MainWindow::onCtlColor(UINT message, HDC dc, HWND child) {
  const auto found = byId_.find(GetDlgCtrlID(child));
  const WinStyleDesc *style =
      found == byId_.end() ? nullptr : styleOf(found->second->name);
  if (message == WM_CTLCOLOREDIT || message == WM_CTLCOLORLISTBOX) {
    SetBkColor(dc, RGB(255, 255, 255));
    SetTextColor(dc, RGB(0, 0, 0));
    return GetSysColorBrush(COLOR_WINDOW);
  }
  if (style && style->back != kTransparent) {
    SetBkMode(dc, OPAQUE);
    SetBkColor(dc, style->back);
    SetTextColor(dc, style->text);
    const auto brush = brushes_.find(style->back);
    if (brush != brushes_.end())
      return brush->second;
    const HBRUSH created = CreateSolidBrush(style->back);
    brushes_[style->back] = created;
    return created;
  }
  SetBkMode(dc, TRANSPARENT);
  SetTextColor(dc, GetSysColor(COLOR_WINDOWTEXT));
  return faceBrush_;
}

Win32MainWindow::ControlPatchObservation
Win32MainWindow::observeCachedPatch(int index) const {
  ControlPatchObservation out;
  bool allOriginal = true, allPatched = true;
  for (const auto &site : patchSites_[index]) {
    try {
      const auto current = memory_->readActual(
          memory_->actual(site.address), site.original.size());
      if (current == site.original)
        allPatched = false;
      else if (current == site.replacement)
        allOriginal = false;
      else {
        allOriginal = false;
        allPatched = false;
      }
    } catch (const std::exception &error) {
      out.reason = wide(error.what());
      return out;
    }
  }
  if (allOriginal)
    out.state = ControlPatchObservation::State::Original;
  else if (allPatched)
    out.state = ControlPatchObservation::State::Patched;
  else {
    out.state = ControlPatchObservation::State::Mixed;
    out.reason = L"补丁站点状态不一致，拒绝接管";
  }
  return out;
}

Win32MainWindow::ControlPatchObservation
Win32MainWindow::observeControlPatch(int index) {
  ControlPatchObservation out;
  if (index < 0 || index >= 7 || !memory_) {
    out.reason = L"尚未附加游戏";
    return out;
  }
  if (patchSitesReady_[index])
    return observeCachedPatch(index);
  try {
    if (index == 6) {
      if (profile_.is66()) {
        RuntimeModuleImage runtime(memory_->imagePath, memory_);
        out = observeNativeAutoReturn(runtime);
      } else {
        out = observeLegacyAutoReturn(PEImage(memory_->imagePath));
      }
    } else {
      std::unique_ptr<PEImage> image;
      try {
        image = std::make_unique<RuntimeModuleImage>(memory_->imagePath, memory_);
      } catch (...) {
        image = std::make_unique<PEImage>(memory_->imagePath);
      }
      const auto registry = ProfileRegistry();
      const auto &catalog = registry.catalog();
      if (!catalog.contains("patchLocators") ||
          !catalog["patchLocators"].contains(kPatchKeys[index])) {
        out.reason = L"当前基底没有该控制项的签名配方";
        return out;
      }
      auto locators = catalog["patchLocators"][kPatchKeys[index]];
      auto raw = observeLocatorList(*image, locators);
      // Older engines keep the same feature but use different branches,
      // stack locals and function prologues. Require unique context per site.
      if (!raw.state && (profile_.version == EngineVersion::V64 ||
                         profile_.version == EngineVersion::V65)) {
        const bool v64 = profile_.version == EngineVersion::V64;
        if (index == 0 && !v64) {
          locators[5][0] = "E4 E9 ?? ?? ?? ?? 3C 07 74 18 33 C0 A0 30 42 4B 00";
        } else if (index == 1) {
          locators[0][0] = "E8 ?? ?? ?? ?? 3B 45 F0 74 DD 8B 4D F4 FF 31 8B 49 08";
          locators[0][2]["hex"] = "74dd";
          if (v64)
            locators[1][0] = "8B 55 F4 3B 55 F0 74 34 8B 4D EC E8 ?? ?? ?? ??";
          locators[2][0] = "45 E0 0F 94 C1 39 4D DC 75 27 8A 45 0C 8A 4D 08";
          locators[2][1] = 8;
        } else if (index == 5) {
          if (v64)
            locators[0][0] = "E8 ?? ?? ?? ?? 39 45 F8 74 11 83 7D F0 01 74 06";
          locators[1][0] = v64
              ? "EB D9 EB C0 8B E5 5D C3 55 8B EC 83 EC 10 56 89 4D F0"
              : "45 F8 EB C2 8B E5 5D C3 55 8B EC 51 52 50 6A 00 6A 00";
        }
        raw = observeLocatorList(*image, locators);
      }
      out.sites = std::move(raw.sites);
      if (raw.state == 1) {
        out.state = ControlPatchObservation::State::Original;
      } else if (raw.state == 2) {
        out.state = ControlPatchObservation::State::Patched;
      } else if (raw.state == 3) {
        out.state = ControlPatchObservation::State::Mixed;
        out.reason = wide(raw.reason);
      } else {
        out.reason = wide(raw.reason);
      }
    }
    if (out.state != ControlPatchObservation::State::Unavailable &&
        !out.sites.empty()) {
      patchSites_[index] = out.sites;
      patchSitesReady_[index] = true;
      return observeCachedPatch(index);
    }
    return out;
  } catch (const std::exception &error) {
    out.reason = wide(error.what());
    return out;
  }
}

Win32MainWindow::ControlPatchObservation
Win32MainWindow::observeNativeAutoReturn(const PEImage &image) const {
  ControlPatchObservation out;
  try {
    const auto catalog = ProfileRegistry().catalog();
    if (!catalog.contains("patterns")) {
      out.reason = L"缺少自动回归签名";
      return out;
    }
    const auto &patterns = catalog["patterns"];
    const auto pattern = [&](const char *key) {
      if (!patterns.contains(key))
        throw Error(std::string("缺少自动回归签名: ") + key);
      return patterns[key].get<std::string>();
    };
    uint32_t gate = 0, state = 0, effect = 0;
    std::string reason;
    if (!uniqueWildcardHit(image, pattern("AUTO_RETURN_GATE_PATTERN_66"), 0x0B,
                           2, gate, reason)) {
      out.reason = wide(reason);
      return out;
    }
    auto signature = MaskedSignature::parse(pattern("AUTO_RETURN_STATE_PATTERN_66"));
    signature = wildcardSignature(wildcardSignature(signature, 7, 2), 0x1E, 2);
    const auto stateHits = image.findSignature(signature, true);
    if (stateHits.size() != 1) {
      out.reason = L"自动回归状态签名不唯一";
      return out;
    }
    state = stateHits.front();
    auto effectHits = image.findSignature(
        MaskedSignature::parse(pattern("AUTO_RETURN_EFFECT_PATTERN_66")), true);
    if (effectHits.size() != 1) {
      out.reason = L"自动回归效果签名匹配数不为 1";
      return out;
    }
    effect = effectHits.front();
    if (relativeCallTarget(image, gate + 4) != effect ||
        relativeCallTarget(image, state) != effect) {
      out.reason = L"自动回归调用点未共同指向原生二次行动函数";
      return out;
    }
    const struct {
      uint32_t address;
      Bytes original, replacement;
    } definitions[] = {
        {gate + 0x0B, {0x74, 0x13}, {0x90, 0x90}},
        {state + 0x07, {0x74, 0x02}, {0x90, 0x90}},
        {state + 0x1E, {0x74, 0x02}, {0x90, 0x90}},
    };
    bool allOriginal = true, allPatched = true;
    for (const auto &definition : definitions) {
      const auto current =
          image.readVA(definition.address, definition.original.size());
      if (current == definition.original)
        allPatched = false;
      else if (current == definition.replacement)
        allOriginal = false;
      else {
        allOriginal = false;
        allPatched = false;
      }
      out.sites.push_back({definition.address, definition.original,
                           definition.replacement});
    }
    if (allOriginal) {
      out.state = ControlPatchObservation::State::Original;
    } else if (allPatched) {
      out.state = ControlPatchObservation::State::Patched;
    } else {
      out.state = ControlPatchObservation::State::Mixed;
      out.reason = L"自动回归补丁站点状态不一致，拒绝接管";
    }
    return out;
  } catch (const std::exception &error) {
    out.reason = wide(error.what());
    return out;
  }
}

Win32MainWindow::ControlPatchObservation
Win32MainWindow::observeLegacyAutoReturn(const PEImage &image) const {
  ControlPatchObservation out;
  try {
    const auto expanded = profile_.version == EngineVersion::V64 ||
                          profile_.version == EngineVersion::V65;
    uint32_t first = 0;
    for (uint32_t candidate : {0x44E570u, 0x44E575u}) {
      try {
        if (image.readVA(candidate, 1) == Bytes{0xE8}) {
          first = candidate;
          break;
        }
      } catch (...) {
      }
    }
    const uint32_t second = 0x44EA73;
    if (!first) {
      out.reason = L"旧自动回归两个 CALL 站点未识别";
      return out;
    }
    const auto target = relativeCallTarget(image, first);
    if (relativeCallTarget(image, second) != target) {
      out.reason = L"旧自动回归两个站点未调用同一原函数";
      return out;
    }
    if (image.readVA(target, 3) != Bytes{0x55, 0x8B, 0xEC}) {
      out.reason = L"旧自动回归原函数入口未就绪";
      return out;
    }
    if (image.readVA(0x43E6AA, 3) != Bytes{0x55, 0x8B, 0xEC}) {
      out.reason = L"旧自动回归动作刷新函数未就绪";
      return out;
    }
    if (!expanded &&
        image.readVA(0x43E4D6, 3) != Bytes{0x55, 0x8B, 0xEC}) {
      out.reason = L"旧自动回归人物转换函数未就绪";
      return out;
    }
    const std::array<uint32_t, 2> sites = {first, second};
    // Reattach after an interrupted session. Only recognize two CALLs
    // to the same fully verified stub. Never free another session's memory.
    if (!dynamicAutoReturn_.active) {
      const auto a = memory_->read(first, 5), b = memory_->read(second, 5);
      if (a[0] == 0xE8 && b[0] == 0xE8 && a != image.readVA(first, 5)) {
        const auto dest = memory_->actual(first) + 5 + uint32_t(banshou::number(a, 1, 4));
        if (dest == memory_->actual(second) + 5 + uint32_t(banshou::number(b, 1, 4)) &&
            memory_->readActual(dest, 0x49) == legacyReturnStub(dest, target)) {
          out.sites = {{first, image.readVA(first, 5), a},
                       {second, image.readVA(second, 5), b}};
          out.state = ControlPatchObservation::State::Patched;
          return out;
        }
      }
    }
    bool allOriginal = true, allPatched = dynamicAutoReturn_.active;
    for (size_t i = 0; i < sites.size(); ++i) {
      const auto address = memory_->actual(sites[i]);
      const auto current = memory_->readActual(address, 5);
      const auto original = image.readVA(sites[i], 5);
      if (current == original)
        allPatched = false;
      else if (dynamicAutoReturn_.active && current == dynamicAutoReturn_.branches[i])
        allOriginal = false;
      else {
        allOriginal = false;
        allPatched = false;
      }
      out.sites.push_back({sites[i], original,
                           dynamicAutoReturn_.active
                               ? dynamicAutoReturn_.branches[i]
                               : original});
    }
    if (allOriginal) {
      out.state = ControlPatchObservation::State::Original;
    } else if (allPatched) {
      out.state = ControlPatchObservation::State::Patched;
    } else {
      out.state = ControlPatchObservation::State::Mixed;
      out.reason = dynamicAutoReturn_.active
                       ? L"自动回归调用点已被外部修改，拒绝恢复"
                       : L"检测到外部自动回归补丁，拒绝接管";
    }
    return out;
  } catch (const std::exception &error) {
    out.reason = wide(error.what());
    return out;
  }
}

void Win32MainWindow::probeControlPatches(bool force) {
  if (!memory_)
    return;
  const DWORD now = GetTickCount();
  if (!force && now - lastPatchProbe_ < 1500)
    return;
  lastPatchProbe_ = now;
  for (int index = 0; index < 7; ++index) {
    const std::wstring name = L"checkBox_" + std::to_wstring(index + 1);
    const auto observation = observeControlPatch(index);
    const std::wstring previous = patchReasons_[index];
    switch (observation.state) {
    case ControlPatchObservation::State::Original:
      patchOwned_[index] = false;
      patchReasons_[index].clear();
      setChecked(name.c_str(), false);
      break;
    case ControlPatchObservation::State::Patched:
      patchReasons_[index] =
          patchOwned_[index] ? L"已由本工具启用" : L"已启用，可取消勾选恢复";
      setChecked(name.c_str(), true);
      break;
    case ControlPatchObservation::State::Mixed:
      patchReasons_[index] = observation.reason;
      break;
    default:
      patchReasons_[index] = observation.reason;
      break;
    }
    if (observation.state == ControlPatchObservation::State::Mixed ||
        (observation.state == ControlPatchObservation::State::Patched &&
         !patchOwned_[index])) {
      if (patchReasons_[index] != previous)
        setStatus(patchReasons_[index]);
    }
  }
}

Bytes Win32MainWindow::legacyReturnStub(uint32_t allocation, uint32_t target) const {
  const bool expanded = profile_.version == EngineVersion::V64 ||
                        profile_.version == EngineVersion::V65;
  // x86 rel32 is relative to the next instruction, modulo 2^32.
  const auto rel32 = [](uint32_t next, uint32_t destination) {
    return destination - next;
  };
  auto stub = unhex(
      "558BEC83EC04FF7508E8000000008B4D0881E1FF000000"
      "6BC90081C100000000894DFCB806000000F7D020410D"
      "68880000006A068B4DFCFF71049090E8000000008BE55DFE4DFCC300");
  if (stub.size() != 0x49)
    throw Error("自动回归 stub 长度无效");
  stub[0x19] = uint8_t(profile_.limit("battle_stride", 0x30));
  if (!expanded) {
    const Bytes legacy = unhex("FF31E80000000068880000006A0650");
    std::copy(legacy.begin(), legacy.end(), stub.begin() + 0x2D);
  }
  putNumber(stub, 0x0A, 4,
            rel32(allocation + 0x0A + 4, memory_->actual(target)));
  putNumber(stub, 0x1C, 4,
            memory_->actual(profile_.address("battle_units", 0x004A7B20)));
  putNumber(stub, 0x3D, 4, rel32(allocation + 0x3D + 4,
                                 memory_->actual(0x0043E6AA)));
  if (!expanded)
    putNumber(stub, 0x30, 4, rel32(allocation + 0x30 + 4,
                                   memory_->actual(0x0043E4D6)));
  return stub;
}

bool Win32MainWindow::enableLegacyAutoReturn() {
  if (!memory_)
    throw Error("尚未附加游戏");
  if (profile_.is66())
    throw Error("6.6 自动回归使用原生补丁配方");
  PEImage image(memory_->imagePath);
  const auto expanded = profile_.version == EngineVersion::V64 ||
                        profile_.version == EngineVersion::V65;
  uint32_t first = 0;
  for (uint32_t candidate : {0x44E570u, 0x44E575u}) {
    try {
      if (image.readVA(candidate, 1) == Bytes{0xE8}) {
        first = candidate;
        break;
      }
    } catch (...) {
    }
  }
  const uint32_t second = 0x44EA73;
  if (!first)
    throw Error("旧自动回归两个 CALL 站点未识别");
  const auto target = relativeCallTarget(image, first);
  if (relativeCallTarget(image, second) != target)
    throw Error("旧自动回归两个站点未调用同一原函数");
  if (image.readVA(target, 3) != Bytes{0x55, 0x8B, 0xEC})
    throw Error("旧自动回归原函数入口未就绪");
  if (image.readVA(0x43E6AA, 3) != Bytes{0x55, 0x8B, 0xEC})
    throw Error("旧自动回归动作刷新函数未就绪");
  if (!expanded && image.readVA(0x43E4D6, 3) != Bytes{0x55, 0x8B, 0xEC})
    throw Error("旧自动回归人物转换函数未就绪");

  const auto allocation = memory_->backend->allocate(0x49);
  try {
    const auto stub = legacyReturnStub(allocation, target);
    memory_->backend->write(allocation, stub);
    if (memory_->backend->read(allocation, stub.size()) != stub)
      throw Error("自动回归 stub 写后复读失败");
    memory_->backend->protect(allocation, stub.size(), PAGE_EXECUTE_READ);
    memory_->backend->flush(allocation, stub.size());
    std::array<Bytes, 2> branches;
    const std::array<uint32_t, 2> sites = {first, second};
    for (size_t i = 0; i < sites.size(); ++i) {
      Bytes branch{0xE8};
      const auto displacement =
          allocation - (memory_->actual(sites[i]) + 5);
      Bytes encoded(4);
      putNumber(encoded, 0, 4, displacement);
      branch.insert(branch.end(), encoded.begin(), encoded.end());
      branches[i] = branch;
    }
    std::vector<CompareWriteEntry> entries;
    for (size_t i = 0; i < sites.size(); ++i)
      entries.push_back({sites[i], image.readVA(sites[i], 5), branches[i],
                         false, true});
    memory_->compareExchangeTransaction(entries);
    dynamicAutoReturn_.active = true;
    dynamicAutoReturn_.allocation = allocation;
    dynamicAutoReturn_.first = first;
    dynamicAutoReturn_.second = second;
    dynamicAutoReturn_.originals = {image.readVA(first, 5),
                                    image.readVA(second, 5)};
    dynamicAutoReturn_.branches = branches;
    patchSites_[6] = {{first, dynamicAutoReturn_.originals[0], branches[0]},
                      {second, dynamicAutoReturn_.originals[1], branches[1]}};
    patchSitesReady_[6] = true;
    return true;
  } catch (...) {
    try {
      memory_->backend->free(allocation);
    } catch (...) {
      log("自动回归 stub 释放失败，保留到进程退出");
    }
    throw;
  }
}

void Win32MainWindow::disableLegacyAutoReturn() {
  if (!dynamicAutoReturn_.active || !memory_)
    return;
  const std::array<uint32_t, 2> sites = {dynamicAutoReturn_.first,
                                         dynamicAutoReturn_.second};
  std::vector<CompareWriteEntry> entries;
  for (size_t i = 0; i < sites.size(); ++i)
    entries.push_back({sites[i], dynamicAutoReturn_.branches[i],
                       dynamicAutoReturn_.originals[i], false, true});
  memory_->compareExchangeTransaction(entries);
  try {
    memory_->backend->free(dynamicAutoReturn_.allocation);
  } catch (const std::exception &error) {
    log(std::string("自动回归 stub 释放失败：") + error.what());
  }
  dynamicAutoReturn_ = DynamicAutoReturn{};
  patchSites_[6].clear();
  patchSitesReady_[6] = false;
}

void Win32MainWindow::releaseDynamicAutoReturn() {
  dynamicAutoReturn_ = DynamicAutoReturn{};
  for (auto &sites : patchSites_)
    sites.clear();
  patchSitesReady_.fill(false);
}

void Win32MainWindow::handleAttachedProcessExit() {
  if (!memory_ || memory_->alive())
    return;
  KillTimer(hwnd_, 3);
  KillTimer(hwnd_, 4);
  KillTimer(hwnd_, 5);
  releaseDynamicAutoReturn();
  memory_.reset();
  profile_ = EngineProfile{};
  attachedWindow_ = nullptr;
  attachedTitle_.clear();
  resetSessionState();
  setText(L"label_window1", L"");
  if (pages_[0])
    EnableWindow(pages_[0], FALSE);
  for (int i = 0; i < 8; ++i)
    if (toolButtons_[i])
      EnableWindow(toolButtons_[i], FALSE);
  setStatus(L"游戏进程已退出");
  session_.detach();
}

void Win32MainWindow::setManagedAI(bool on) {
  std::vector<CompareWriteEntry> entries;
  std::vector<ManagedUnit> units;
  if (on) {
    const auto count = profile_.limit("battle_ours", 20) +
                       profile_.limit("battle_friends", 40);
    const auto base = profile_.address("battle_units", 0x004A7B20);
    const auto stride = profile_.limit("battle_stride", profile_.is66() ? 0x30 : 0x24);
    for (uint32_t slot = 0; slot < count; ++slot) {
      const auto at = checkedAddress(base, uint64_t(slot) * stride, stride);
      const auto id = uint32_t(memory_->u(at, 2));
      if (id == 0xffff)
        continue;
      const auto ai = uint8_t(memory_->u(at + 0x0e, 1));
      if (ai != 1) {
        units.push_back({at, id, ai});
        entries.push_back({at + 0x0e, {ai}, {1}, false, false});
      }
    }
  } else {
    for (const auto &unit : managedUnits_) {
      // A slot can be reused or receive a new order while the timer runs.
      if (memory_->u(unit.address, 2) == unit.id &&
          memory_->u(unit.address + 0x0e, 1) == 1)
        entries.push_back({unit.address + 0x0e, {1}, {unit.ai}, false, false});
    }
  }
  if (!entries.empty())
    memory_->guardedCompareExchangeTransaction(entries);
  managedUnits_ = std::move(units);
}

void Win32MainWindow::setControlPatch(int index, bool on) {
  const auto observation = observeControlPatch(index);
  using State = ControlPatchObservation::State;
  if (observation.state != State::Original && observation.state != State::Patched)
    throw Error(utf8(observation.reason.empty() ? L"无法确定控制项状态" : observation.reason));
  if (on == (observation.state == State::Patched))
    return;
  if (index == 6 && !profile_.is66() && (on || dynamicAutoReturn_.active)) {
    if (on)
      enableLegacyAutoReturn();
    else
      disableLegacyAutoReturn();
  } else {
    std::vector<CompareWriteEntry> entries;
    for (const auto &site : patchSites_[index])
      entries.push_back({site.address, on ? site.original : site.replacement,
                         on ? site.replacement : site.original, false, true});
    memory_->compareExchangeTransaction(entries);
    if (index == 6 && !profile_.is66())
      patchSitesReady_[index] = false;
  }
  patchOwned_[index] = on;
}

void Win32MainWindow::toggleControl(int index) {
  if (!memory_ || index < 0 || index >= 7)
    return;
  const auto name = L"checkBox_" + std::to_wstring(index + 1);
  const bool on = checked(name.c_str());
  try {
    setControlPatch(index, on);
    setStatus(on ? L"控制项已开启" : L"控制项已关闭");
  } catch (...) {
    const auto observed = observeControlPatch(index);
    setChecked(name.c_str(), observed.state == ControlPatchObservation::State::Patched ||
               (observed.state == ControlPatchObservation::State::Unavailable && !on));
    throw;
  }
}

bool Win32MainWindow::attachPid(uint32_t pid, bool readOnly) {
  // Python --attach-pid works even while the engine is still loading and has
  // no visible main window.  Resolve the process directly, then use the
  // top-level window only for the title/redraw hint.
  const auto info = locateProcessByPid(pid);
  attachedWindow_ = info.window;
  attachedTitle_.clear();
  if (info.window)
    attachedTitle_ = windowDisplayName(info.window);
  if (attachedTitle_.empty() && !info.path.empty()) {
    const auto slash = info.path.find_last_of(L"\\/");
    attachedTitle_ =
        slash == std::wstring::npos ? info.path : info.path.substr(slash + 1);
  }
  if (session_.state() == SessionState::Attached && memory_ &&
      session_.process().pid == pid && memory_->readOnly == readOnly) {
    setText(L"label_window1", attachedTitle_);
    setStatus(L"已附加");
    return true;
  }
  releaseControlPatches();
  resetSessionState();
  memory_.reset();
  profile_ = EngineProfile{};
  setText(L"label_window1", L"");
  if (pages_[0])
    EnableWindow(pages_[0], FALSE);
  for (int i = 0; i < 8; ++i)
    if (toolButtons_[i])
      EnableWindow(toolButtons_[i], FALSE);
  setStatus(L"附加中…");
  session_.attachPid(pid, selectedVersionHint(), readOnly);
  return true;
}

bool Win32MainWindow::attachWindow(HWND target, bool readOnly) {
  if (!target || !IsWindow(target))
    throw Error("目标窗口已关闭或无效");
  attachedWindow_ = target;
  attachedTitle_ = windowDisplayName(target);
  if (session_.state() == SessionState::Attached && memory_ &&
      session_.process().window == target &&
      memory_->readOnly == readOnly) {
    setText(L"label_window1", attachedTitle_);
    setStatus(L"已附加");
    return true;
  }
  releaseControlPatches();
  resetSessionState();
  memory_.reset();
  profile_ = EngineProfile{};
  setText(L"label_window1", L"");
  if (pages_[0])
    EnableWindow(pages_[0], FALSE);
  for (int i = 0; i < 8; ++i)
    if (toolButtons_[i])
      EnableWindow(toolButtons_[i], FALSE);
  setStatus(L"附加中…");
  session_.attach(target, selectedVersionHint(), readOnly);
  return true;
}

bool Win32MainWindow::waitForAttach(DWORD timeoutMs) {
  return session_.waitFor(SessionState::Attached, timeoutMs);
}

void Win32MainWindow::refreshAttachedWindow() {
  // 尽力请求游戏按当前内存重绘；使用异步失效，避免 RDW_UPDATENOW
  // 在游戏繁忙/挂起时阻塞工具线程。独占 DirectDraw 全屏可能忽略该请求。
  if (attachedWindow_ && IsWindow(attachedWindow_))
    RedrawWindow(attachedWindow_, nullptr, nullptr,
                 RDW_INVALIDATE | RDW_ALLCHILDREN);
}

int Win32MainWindow::selectedVersionHint() const {
  if (checked(L"version_1"))
    return -1;
  if (checked(L"version_5"))
    return int(EngineVersion::V66);
  if (checked(L"version_6"))
    return int(EngineVersion::V65);
  if (checked(L"version_0"))
    return int(EngineVersion::V64);
  if (checked(L"version_2"))
    return int(EngineVersion::V63);
  if (checked(L"version_3"))
    return int(EngineVersion::V62);
  return int(EngineVersion::V61);
}

void Win32MainWindow::onSessionState(WPARAM, LPARAM lparam) {
  auto *notice = reinterpret_cast<SessionNotice *>(lparam);
  if (!notice)
    return;
  if (notice->generation < sessionGeneration_) {
    delete notice;
    return;
  }
  sessionGeneration_ = notice->generation;
  switch (notice->state) {
  case SessionState::Attached:
    memory_ = session_.session();
    profile_ = session_.profile();
    if (memory_) {
      setText(L"label_window1", attachedTitle_.empty()
                                    ? windowDisplayName(attachedWindow_)
                                    : attachedTitle_);
      setStatus(L"已附加游戏进程 " + std::to_wstring(memory_->pid));
      try {
        resetSessionState();
        if (business_) {
          business_->populateCatalogs();
          initializeDiy();
          business_->refreshCurrentPage(currentPage_);
        }
        probeControlPatches(true);
        SetTimer(hwnd_, 3, 1000, nullptr);
      } catch (const std::exception &error) {
        setStatus(L"初始化失败：" + wide(error.what()));
      } catch (...) {
        setStatus(L"初始化失败：未知异常");
      }
      if (pages_[0])
        EnableWindow(pages_[0], TRUE);
      for (int i = 0; i < 8; ++i)
        if (toolButtons_[i])
          EnableWindow(toolButtons_[i], TRUE);
    } else {
      setStatus(L"附加失败：会话为空");
    }
    break;
  case SessionState::Error:
    releaseControlPatches();
    memory_.reset();
    profile_ = EngineProfile{};
    attachedWindow_ = nullptr;
    attachedTitle_.clear();
    setText(L"label_window1", L"");
    resetSessionState();
    if (pages_[0])
      EnableWindow(pages_[0], FALSE);
    for (int i = 0; i < 8; ++i)
      if (toolButtons_[i])
        EnableWindow(toolButtons_[i], FALSE);
    setStatus(L"附加失败：" + wide(notice->error));
    break;
  case SessionState::Attaching:
    setStatus(L"附加中…");
    break;
  case SessionState::Detaching:
    setStatus(L"解绑中…");
    break;
  default:
    releaseControlPatches();
    memory_.reset();
    profile_ = EngineProfile{};
    attachedWindow_ = nullptr;
    attachedTitle_.clear();
    setText(L"label_window1", L"");
    resetSessionState();
    if (pages_[0])
      EnableWindow(pages_[0], FALSE);
    for (int i = 0; i < 8; ++i)
      if (toolButtons_[i])
        EnableWindow(toolButtons_[i], FALSE);
    setStatus(L"未附加");
    break;
  }
  delete notice;
}

void Win32MainWindow::releaseControlPatches() {
  if (!memory_)
    return;
  if (!managedUnits_.empty()) {
    try {
      setManagedAI(false);
    } catch (const std::exception &error) {
      log(std::string("恢复托管 AI 失败：") + error.what());
    }
  }
  for (int index = 0; index < 7; ++index) {
    if (!patchOwned_[index])
      continue;
    try {
      setControlPatch(index, false);
    } catch (const std::exception &error) {
      log(std::string("恢复控制补丁失败：") + error.what());
    }
  }
  for (auto &reason : patchReasons_)
    reason.clear();
}

void Win32MainWindow::resetSessionState() {
  endCellEdit(true);
  if (hwnd_) {
    KillTimer(hwnd_, 3);
    KillTimer(hwnd_, 4);
    KillTimer(hwnd_, 5);
  }
  managedUnits_.clear();
  dynamicAutoReturn_ = DynamicAutoReturn{};
  patchOwned_.fill(false);
  for (auto &reason : patchReasons_)
    reason.clear();
  for (auto &sites : patchSites_)
    sites.clear();
  patchSitesReady_.fill(false);
  lastPatchProbe_ = 0;
  if (business_)
    business_->resetRuntimeState();
  for (int index = 1; index <= 9; ++index) {
    const std::wstring name =
        L"checkBox_" + std::to_wstring(index);
    setChecked(name.c_str(), false);
  }
  for (const wchar_t *name :
       {L"listview_data", L"listview_war", L"listview_war_2",
        L"listview_item", L"listview_item_2", L"listview_item_3",
        L"listview_mk", L"listview_var_1", L"listview_var_2",
        L"listview_var_3", L"listview_diy"})
    clearControl(name);
}

void Win32MainWindow::showDragPreview() {
  if (!dragBitmap_)
    dragBitmap_ = LoadBitmapW(instance_, MAKEINTRESOURCEW(105));
  if (!dragBitmap_)
    return;
  if (!dragCursor_) {
    BITMAP info{};
    if (GetObjectW(dragBitmap_, sizeof(info), &info) && info.bmWidth > 0 &&
        info.bmHeight > 0) {
      BITMAPINFO bitmapInfo{};
      bitmapInfo.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
      bitmapInfo.bmiHeader.biWidth = info.bmWidth;
      bitmapInfo.bmiHeader.biHeight = info.bmHeight;
      bitmapInfo.bmiHeader.biPlanes = 1;
      bitmapInfo.bmiHeader.biBitCount = 32;
      bitmapInfo.bmiHeader.biCompression = BI_RGB;
      std::vector<uint32_t> pixels(size_t(info.bmWidth) * info.bmHeight);
      HDC screen = GetDC(nullptr);
      const int rows =
          GetDIBits(screen, dragBitmap_, 0, UINT(info.bmHeight),
                    pixels.data(), &bitmapInfo, DIB_RGB_COLORS);
      ReleaseDC(nullptr, screen);
      if (rows == info.bmHeight) {
        const int maskStride = ((info.bmWidth + 15) / 16) * 2;
        std::vector<uint8_t> mask(size_t(maskStride) * info.bmHeight, 0);
        for (int y = 0; y < info.bmHeight; ++y) {
          for (int x = 0; x < info.bmWidth; ++x) {
            const uint32_t pixel = pixels[size_t(y) * info.bmWidth + x];
            const auto red = int(pixel & 0xff);
            const auto green = int((pixel >> 8) & 0xff);
            const auto blue = int((pixel >> 16) & 0xff);
            if (red > 235 && green > 235 && blue > 235) {
              const size_t index =
                  size_t(y) * maskStride + size_t(x) / 8;
              mask[index] |= uint8_t(0x80u >> (x % 8));
            }
          }
        }
        HBITMAP maskBitmap =
            CreateBitmap(info.bmWidth, info.bmHeight, 1, 1, mask.data());
        if (maskBitmap) {
          HBITMAP colorBitmap = static_cast<HBITMAP>(
              CopyImage(dragBitmap_, IMAGE_BITMAP, 0, 0,
                        LR_CREATEDIBSECTION));
          if (!colorBitmap)
            colorBitmap = dragBitmap_;
          ICONINFO icon{};
          icon.fIcon = FALSE;
          icon.xHotspot = info.bmWidth / 2;
          icon.yHotspot = info.bmHeight / 2;
          icon.hbmColor = colorBitmap;
          icon.hbmMask = maskBitmap;
          dragCursor_ =
              reinterpret_cast<HCURSOR>(CreateIconIndirect(&icon));
          if (colorBitmap != dragBitmap_)
            DeleteObject(colorBitmap);
          DeleteObject(maskBitmap);
        }
      }
    }
  }
  if (dragCursor_) {
    if (dragPreview_)
      ShowWindow(dragPreview_, SW_HIDE);
    SetCursor(dragCursor_);
    return;
  }
  if (!dragPreview_) {
    dragPreview_ = CreateWindowExW(
        WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_TOPMOST,
        kDragPreviewClass, L"", WS_POPUP, 0, 0, 52, 50, hwnd_, nullptr,
        instance_, nullptr);
    if (!dragPreview_)
      return;
    SetWindowLongPtrW(dragPreview_, GWLP_USERDATA,
                      reinterpret_cast<LONG_PTR>(dragBitmap_));
  }
  moveDragPreview();
  ShowWindow(dragPreview_, SW_SHOWNOACTIVATE);
  InvalidateRect(dragPreview_, nullptr, TRUE);
  UpdateWindow(dragPreview_);
}

void Win32MainWindow::moveDragPreview() {
  if (dragCursor_ || !dragPreview_)
    return;
  POINT point{};
  GetCursorPos(&point);
  SetWindowPos(dragPreview_, HWND_TOPMOST, point.x - 26, point.y - 25, 0, 0,
               SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
}

void Win32MainWindow::hideDragPreview() {
  if (dragPreview_)
    ShowWindow(dragPreview_, SW_HIDE);
}

std::wstring Win32MainWindow::windowDisplayName(HWND target) const {
  wchar_t title[512] = {};
  if (target && IsWindow(target))
    GetWindowTextW(target, title, 511);
  if (title[0])
    return title;
  try {
    const auto info = locateProcess(target);
    if (!info.path.empty()) {
      const auto slash = info.path.find_last_of(L"\\/");
      const std::wstring name =
          slash == std::wstring::npos ? info.path : info.path.substr(slash + 1);
      if (!name.empty())
        return name;
    }
  } catch (...) {
  }
  return L"外部游戏窗口";
}

void Win32MainWindow::beginWindowSelection() {
  if (selecting_)
    return;
  selecting_ = true;
  hoverWindow_ = nullptr;
  setText(L"label_window1", L"");
  setStatus(L"请将准星拖至游戏窗口，右键或 Esc 取消");
  SetFocus(hwnd_);
  SetCapture(hwnd_);
  SetCursor(LoadCursorW(instance_, MAKEINTRESOURCEW(102)));
  showDragPreview();
}

void Win32MainWindow::hoverWindowSelection() {
  if (dragCursor_) {
    SetCursor(dragCursor_);
  } else {
    moveDragPreview();
    SetCursor(LoadCursorW(instance_, MAKEINTRESOURCEW(102)));
  }
  POINT point{};
  GetCursorPos(&point);
  if (!dragCursor_ && dragPreview_) {
    SetWindowPos(dragPreview_, nullptr, -10000, -10000, 0, 0,
                 SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOZORDER);
  }
  HWND target = WindowFromPoint(point);
  if (!dragCursor_ && dragPreview_) {
    moveDragPreview();
    InvalidateRect(dragPreview_, nullptr, TRUE);
    UpdateWindow(dragPreview_);
  }
  if (target)
    target = GetAncestor(target, GA_ROOT);
  if (target == hwnd_ || target == dragPreview_)
    target = nullptr;
  if (target == hoverWindow_)
    return;
  hoverWindow_ = target;
  if (target) {
    wchar_t title[256] = {};
    GetWindowTextW(target, title, 256);
    setText(L"label_window1", title);
    wchar_t className[128] = {};
    GetClassNameW(target, className, 127);
    setStatus(className);
  } else {
    setText(L"label_window1", L"");
    setStatus(L"请将准星拖至游戏窗口，右键或 Esc 取消");
  }
}

void Win32MainWindow::finishWindowSelection(bool attach) {
  if (attach) {
    hoverWindow_ = nullptr;
    hoverWindowSelection();
  }
  const HWND target = hoverWindow_;
  selecting_ = false;
  ReleaseCapture();
  hideDragPreview();
  SetCursor(LoadCursorW(nullptr, IDC_ARROW));
  if (!attach || !target) {
    setText(L"label_window1", L"");
    setStatus(memory_ ? L"已附加" : L"未附加");
    return;
  }
  try {
    attachWindow(target, false);
  } catch (const std::exception &error) {
    setStatus(wide(error.what()));
  }
}

void Win32MainWindow::beginCellEdit(const wchar_t *name, HWND list, int row,
                                    int column) {
  if (!list || row < 0 || column != 1)
    return;
  if (editCell_)
    endCellEdit(true);
  RECT cell{};
  cell.top = column;
  if (!SendMessageW(list, LVM_GETSUBITEMRECT, WPARAM(row),
                    reinterpret_cast<LPARAM>(&cell)))
    return;
  HWND parent = GetParent(list);
  POINT points[2] = {{cell.left, cell.top}, {cell.right, cell.bottom}};
  MapWindowPoints(list, parent, points, 2);
  const int left = points[0].x;
  const int top = points[0].y;
  const int width = std::max(1, int(points[1].x - points[0].x));
  const int height = std::max(1, int(points[1].y - points[0].y));
  const std::wstring value = tableCellText(name, row, column);
  HWND edit = CreateWindowExW(
      0, L"EDIT", value.c_str(), WS_CHILD | WS_VISIBLE | WS_BORDER |
                                    ES_AUTOHSCROLL,
      left, top, width, height, parent,
      reinterpret_cast<HMENU>(static_cast<intptr_t>(2000)), instance_,
      nullptr);
  if (!edit)
    return;
  HFONT font = reinterpret_cast<HFONT>(SendMessageW(list, WM_GETFONT, 0, 0));
  if (!font)
    font = defaultFont_;
  SendMessageW(edit, WM_SETFONT, reinterpret_cast<WPARAM>(font), TRUE);
  SetWindowSubclass(edit, cellProc, kCellSubclass,
                    reinterpret_cast<DWORD_PTR>(this));
  SendMessageW(edit, EM_SETSEL, 0, -1);
  editCell_ = edit;
  editList_ = list;
  editRow_ = row;
  editColumn_ = column;
  SetFocus(edit);
}

void Win32MainWindow::endCellEdit(bool commit) {
  if (!editCell_ || endingCellEdit_)
    return;
  endingCellEdit_ = true;
  wchar_t buffer[512] = {};
  GetWindowTextW(editCell_, buffer, 511);
  if (commit && editList_ && editRow_ >= 0) {
    LVITEMW item{};
    item.iSubItem = editColumn_;
    item.pszText = buffer;
    SendMessageW(editList_, LVM_SETITEMTEXTW, WPARAM(editRow_),
                 reinterpret_cast<LPARAM>(&item));
  }
  HWND edit = editCell_;
  editCell_ = nullptr;
  editList_ = nullptr;
  editRow_ = -1;
  editColumn_ = -1;
  DestroyWindow(edit);
  endingCellEdit_ = false;
}

void Win32MainWindow::onContextMenu(HWND source, POINT screenPoint) {
  if (contextMenuHandler_)
    contextMenuHandler_(source, screenPoint);
}

void Win32MainWindow::onDiyScroll(bool upward) {
  if (diyPaging_ || !business_ || diyVisible_.size() < 1000)
    return;
  HWND list = control(L"listview_diy");
  if (!list)
    return;
  const int count = listCount(L"listview_diy");
  const int top = int(SendMessageW(list, LVM_GETTOPINDEX, 0, 0));
  const int perPage = int(SendMessageW(list, LVM_GETCOUNTPERPAGE, 0, 0));
  if (perPage <= 0)
    return;
  if (!upward && top + perPage >= count) {
    diyPaging_ = true;
    business_->advanceDiyWindow();
    diyPaging_ = false;
  } else if (upward && top == 0 && diyOffset_ >= 1000) {
    diyPaging_ = true;
    diyOffset_ -= 1000;
    business_->refreshDiy();
    diyPaging_ = false;
  }
}

LRESULT CALLBACK Win32MainWindow::controlProc(HWND hwnd, UINT message,
                                              WPARAM wparam, LPARAM lparam,
                                              UINT_PTR, DWORD_PTR ref) {
  auto *self = reinterpret_cast<Win32MainWindow *>(ref);
  if (!self)
    return DefSubclassProc(hwnd, message, wparam, lparam);
  if (hwnd == self->control(L"label_pivot")) {
    if (message == WM_NCHITTEST)
      return HTCLIENT;
    if (message == WM_LBUTTONDOWN) {
      self->beginWindowSelection();
      return 0;
    }
    return DefSubclassProc(hwnd, message, wparam, lparam);
  }
  if (message == WM_VSCROLL || message == WM_MOUSEWHEEL) {
    if (self->editCell_ && self->editList_ == hwnd)
      self->endCellEdit(true);
    if (hwnd == self->control(L"listview_diy")) {
      const bool upward =
          message == WM_VSCROLL
              ? (LOWORD(wparam) == SB_LINEUP || LOWORD(wparam) == SB_PAGEUP ||
                 LOWORD(wparam) == SB_TOP)
              : GET_WHEEL_DELTA_WPARAM(wparam) > 0;
      const LRESULT result = DefSubclassProc(hwnd, message, wparam, lparam);
      self->onDiyScroll(upward);
      return result;
    }
  }
  return DefSubclassProc(hwnd, message, wparam, lparam);
}

LRESULT CALLBACK Win32MainWindow::cellProc(HWND hwnd, UINT message,
                                           WPARAM wparam, LPARAM lparam,
                                           UINT_PTR, DWORD_PTR ref) {
  auto *self = reinterpret_cast<Win32MainWindow *>(ref);
  if (!self)
    return DefSubclassProc(hwnd, message, wparam, lparam);
  switch (message) {
  case WM_KEYDOWN:
    if (wparam == VK_RETURN) {
      self->endCellEdit(true);
      return 0;
    }
    if (wparam == VK_ESCAPE) {
      self->endCellEdit(false);
      return 0;
    }
    break;
  case WM_CHAR:
    if (wparam == VK_RETURN || wparam == VK_ESCAPE)
      return 0;
    break;
  case WM_KILLFOCUS:
    self->endCellEdit(true);
    break;
  case WM_NCDESTROY:
    RemoveWindowSubclass(hwnd, cellProc, kCellSubclass);
    break;
  default:
    break;
  }
  return DefSubclassProc(hwnd, message, wparam, lparam);
}

void Win32MainWindow::onCommand(int id, HWND source, WORD notification) {
  if (suppressNotifications_)
    return;
  if (id >= 9000 && id < 9008) {
    showPage(id - 9000);
    return;
  }
  if (commandHandler_)
    commandHandler_(id, source, notification);
}

void Win32MainWindow::onNotify(NMHDR *header) {
  if (!header)
    return;
  const wchar_t *tableName = nullptr;
  if (header->hwndFrom == control(L"listview_var_1"))
    tableName = L"listview_var_1";
  else if (header->hwndFrom == control(L"listview_var_2"))
    tableName = L"listview_var_2";
  else if (header->hwndFrom == control(L"listview_var_3"))
    tableName = L"listview_var_3";
  else if (header->hwndFrom == control(L"listview_diy"))
    tableName = L"listview_diy";
  if (header->code == NM_DBLCLK) {
    auto *activate = reinterpret_cast<NMITEMACTIVATE *>(header);
    if (tableName && activate->iItem >= 0 && activate->iSubItem == 1)
      beginCellEdit(tableName, header->hwndFrom, activate->iItem,
                    activate->iSubItem);
    return;
  }
  if (header->code == NM_RCLICK) {
    auto *activate = reinterpret_cast<NMITEMACTIVATE *>(header);
    if (header->hwndFrom == control(L"listview_var_1")) {
      if (activate->iItem >= 0) {
        ListView_SetItemState(header->hwndFrom, -1, 0,
                              LVIS_SELECTED | LVIS_FOCUSED);
        ListView_SetItemState(header->hwndFrom, activate->iItem,
                              LVIS_SELECTED | LVIS_FOCUSED,
                              LVIS_SELECTED | LVIS_FOCUSED);
      }
      POINT point{};
      GetCursorPos(&point);
      if (contextMenuHandler_)
        contextMenuHandler_(header->hwndFrom, point);
      return;
    }
  }
  if (notifyHandler_)
    notifyHandler_(header);
}

void Win32MainWindow::onTimer(UINT_PTR timer) {
  if (timerHandler_)
    timerHandler_(timer);
}

std::string Win32MainWindow::diagnosticSnapshot() const {
  const auto effectiveSession = memory_ ? memory_ : session_.session();
  const auto effectiveProfile = memory_ ? profile_ : session_.profile();
  Json report;
  report["schema"] = "banshou-read-only-diagnostic-v1";
  report["operation"] = "attach-eight-pages";
  report["gameMemoryWrites"] = false;
  report["remoteCalls"] = false;
  bool success = effectiveSession != nullptr;
  report["success"] = success;
  if (!effectiveSession)
    report["error"] = "尚未附加引擎";
  report["readOnlyEnforced"] = diagnostic_;
  report["sessionGeneration"] = sessionGeneration_;
  if (effectiveSession) {
    Json profile;
    profile["version"] = int(effectiveProfile.version);
    profile["displayVersion"] = effectiveProfile.displayVersion;
    profile["variant"] = effectiveProfile.variantName;
    profile["addresses"] = Json::object();
    for (const auto &entry : effectiveProfile.addresses)
      profile["addresses"][entry.first] = entry.second;
    profile["limits"] = Json::object();
    for (const auto &entry : effectiveProfile.limits)
      profile["limits"][entry.first] = entry.second;
    report["profile"] = profile;
    Json samples;
    const auto jobs = readJobNames(effectiveSession, effectiveProfile);
    Json jobSample = Json::array();
    for (size_t i = 0; i < jobs.size() && i < 12; ++i)
      jobSample.push_back(utf8(jobs[i]));
    samples["jobNames"] = jobSample;
    Json people = Json::array();
    PersonService peopleService(effectiveSession, effectiveProfile);
    for (uint16_t id = 0; id < 10; ++id) {
      try {
        const auto record = peopleService.read(id);
        Json person;
        person["id"] = id;
        person["job"] = record.job;
        person["jobName"] =
            record.job < jobs.size() ? utf8(jobs[record.job]) : std::string();
        people.push_back(person);
      } catch (...) {
      }
    }
    samples["persons"] = people;
    report["samples"] = samples;
  }
  report["pages"] = Json::array();
  if (business_ && effectiveSession) {
    for (int page = 0; page < 8; ++page) {
      Json item;
      item["page"] = page;
      item["success"] = true;
      try {
        business_->refreshCurrentPage(page);
      } catch (const std::exception &error) {
        item["success"] = false;
        item["error"] = error.what();
        success = false;
      }
      report["pages"].push_back(item);
    }
  } else {
    for (int page = 0; page < 8; ++page) {
      Json item;
      item["page"] = page;
      item["success"] = false;
      report["pages"].push_back(item);
    }
  }
  const int personRows = listCount(L"listview_data");
  const int battleRows = listCount(L"listview_war");
  const int warehouseRows = listCount(L"listview_item");
  const int effectRows = listCount(L"listview_item_3");
  const int fatalRows = listCount(L"listview_mk");
  Json counts;
  counts["person"] = personRows;
  counts["deployedBattleUnits"] = battleRows;
  counts["warehouse"] = warehouseRows;
  counts["consumables"] = listCount(L"listview_item_2");
  counts["effects"] = effectRows;
  counts["fatal"] = fatalRows;
  counts["diy"] = listCount(L"listview_diy");
  report["recordCounts"] = counts;
  report["status"] = utf8(statusText_);
  if (effectiveSession) {
    if (personRows == 0 || warehouseRows == 0 || effectRows == 0 ||
        fatalRows == 0) {
      success = false;
      if (!report.contains("error"))
        report["error"] = "八页读取结果不完整";
    } else if (battleRows == 0) {
      report["note"] = "当前没有部署单位；已读取战场列表";
    }
  }
  report["success"] = success;
  return report.dump(2);
}

LRESULT CALLBACK Win32MainWindow::containerProc(HWND hwnd, UINT message,
                                                WPARAM wparam, LPARAM lparam,
                                                UINT_PTR, DWORD_PTR ref) {
  auto *self = reinterpret_cast<Win32MainWindow *>(ref);
  if (!self)
    return DefSubclassProc(hwnd, message, wparam, lparam);
  if (hwnd == self->frame_) {
    if (message == WM_ERASEBKGND)
      return 1;
    if (message == WM_PAINT) {
      PAINTSTRUCT paint{};
      HDC dc = BeginPaint(hwnd, &paint);
      RECT client{};
      GetClientRect(hwnd, &client);
      FillRect(dc, &client, self->faceBrush_);
      DrawEdge(dc, &client, EDGE_RAISED, BF_RECT);
      EndPaint(hwnd, &paint);
      return 0;
    }
  }
  switch (message) {
  case WM_COMMAND:
  case WM_NOTIFY:
  case WM_CONTEXTMENU:
  case WM_CTLCOLORSTATIC:
  case WM_CTLCOLOREDIT:
  case WM_CTLCOLORBTN:
  case WM_CTLCOLORLISTBOX:
  case WM_DRAWITEM:
    if (self->hwnd_)
      return SendMessageW(self->hwnd_, message, wparam, lparam);
    break;
  default:
    break;
  }
  return DefSubclassProc(hwnd, message, wparam, lparam);
}

LRESULT CALLBACK Win32MainWindow::proc(HWND hwnd, UINT message, WPARAM wparam,
                                       LPARAM lparam) {
  Win32MainWindow *self = nullptr;
  if (message == WM_NCCREATE) {
    auto *create = reinterpret_cast<CREATESTRUCTW *>(lparam);
    self = static_cast<Win32MainWindow *>(create->lpCreateParams);
    SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
  } else {
    self = reinterpret_cast<Win32MainWindow *>(
        GetWindowLongPtrW(hwnd, GWLP_USERDATA));
  }
  if (self) {
    switch (message) {
    case WM_GETMINMAXINFO: {
      auto *info = reinterpret_cast<MINMAXINFO *>(lparam);
      RECT outer{0, 0, kClientWidth, kClientHeight};
      AdjustWindowRectEx(&outer,
                         WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX,
                         FALSE, 0);
      info->ptMinTrackSize = {outer.right - outer.left, outer.bottom - outer.top};
      info->ptMaxTrackSize = info->ptMinTrackSize;
      return 0;
    }
    case WM_COMMAND:
      self->onCommand(LOWORD(wparam), reinterpret_cast<HWND>(lparam),
                      HIWORD(wparam));
      return 0;
    case WM_NOTIFY:
      self->onNotify(reinterpret_cast<NMHDR *>(lparam));
      return 0;
    case WM_CTLCOLORSTATIC:
    case WM_CTLCOLOREDIT:
    case WM_CTLCOLORBTN:
    case WM_CTLCOLORLISTBOX:
      return reinterpret_cast<LRESULT>(
          self->onCtlColor(message, reinterpret_cast<HDC>(wparam),
                           reinterpret_cast<HWND>(lparam)));
    case WM_DRAWITEM:
      if (wparam >= 9000 && wparam < 9000 + kWinToolCount) {
        self->paintTool(reinterpret_cast<DRAWITEMSTRUCT *>(lparam));
        return TRUE;
      }
      break;
    case WM_CONTEXTMENU: {
      HWND source = reinterpret_cast<HWND>(wparam);
      POINT point{GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)};
      if (lparam == -1)
        GetCursorPos(&point);
      self->onContextMenu(source, point);
      return 0;
    }
    case WM_SETCURSOR:
      if (self->selecting_ && LOWORD(lparam) == HTCLIENT) {
        SetCursor(self->dragCursor_
                      ? self->dragCursor_
                      : LoadCursorW(self->instance_, MAKEINTRESOURCEW(102)));
        return TRUE;
      }
      break;
    case WM_CAPTURECHANGED:
      if (self->selecting_)
        self->finishWindowSelection(false);
      return 0;
    case WM_ACTIVATE:
      if (LOWORD(wparam) != WA_INACTIVE && self->memory_ && self->business_) {
        try {
          self->business_->refreshCurrentPage(self->currentPage_);
        } catch (const std::exception &error) {
          self->setStatus(wide(error.what()));
        }
      }
      break;
    case WM_MOUSEMOVE:
      if (self->selecting_) {
        self->hoverWindowSelection();
        return 0;
      }
      break;
    case WM_LBUTTONUP:
      if (self->selecting_) {
        self->finishWindowSelection(true);
        return 0;
      }
      break;
    case WM_RBUTTONDOWN:
      if (self->selecting_) {
        self->finishWindowSelection(false);
        return 0;
      }
      break;
    case WM_KEYDOWN:
      if (self->selecting_ && wparam == VK_ESCAPE) {
        self->finishWindowSelection(false);
        return 0;
      }
      break;
    case WM_TIMER:
      self->onTimer(static_cast<UINT_PTR>(wparam));
      return 0;
    case kSessionStateMessage:
      self->onSessionState(wparam, lparam);
      return 0;
    case WM_CLOSE:
      self->endCellEdit(true);
      self->releaseControlPatches();
      KillTimer(hwnd, 3);
      KillTimer(hwnd, 4);
      KillTimer(hwnd, 5);
      self->hideDragPreview();
      self->session_.detach();
      DestroyWindow(hwnd);
      return 0;
    case WM_ENDSESSION:
      if (wparam) {
        self->endCellEdit(true);
        self->releaseControlPatches();
        KillTimer(hwnd, 3);
        KillTimer(hwnd, 4);
        KillTimer(hwnd, 5);
        self->hideDragPreview();
      }
      break;
    case WM_DESTROY:
      PostQuitMessage(0);
      return 0;
    case WM_NCDESTROY:
      SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
      self->hwnd_ = nullptr;
      self->frame_ = nullptr;
      for (auto &page : self->pages_)
        page = nullptr;
      break;
    default:
      break;
    }
  }
  return DefWindowProcW(hwnd, message, wparam, lparam);
}

namespace {

int runWindowImpl(int argc, wchar_t **argv, bool &headless) {
  StartupOptions options;
  if (!parseOptions(argc, argv, options))
    return 2;
  const bool smokeArmed = !options.smokePath.empty();
  const bool diagnosticArmed = !options.diagnosticPath.empty();
  headless = smokeArmed || diagnosticArmed;

  INITCOMMONCONTROLSEX commonControls{};
  commonControls.dwSize = sizeof(commonControls);
  commonControls.dwICC = ICC_STANDARD_CLASSES | ICC_LISTVIEW_CLASSES;
  InitCommonControlsEx(&commonControls);

  Win32MainWindow window(GetModuleHandleW(nullptr), diagnosticArmed);
  if (!window.create()) {
    const std::wstring reason = window.startupError();
    log("create failed: " + utf8(reason));
    if (!headless)
      MessageBoxW(nullptr,
                 (L"窗口创建失败：" + reason +
                  L"\n\n日志：%LOCALAPPDATA%\\CaoCaoToolbox\\logs\\native.log")
                     .c_str(),
                 L"扳手启动失败", MB_OK | MB_ICONERROR);
    return 5;
  }
  ShowWindow(window.handle(), SW_SHOW);
  UpdateWindow(window.handle());

  if (smokeArmed) {
    SetTimer(window.handle(), kSmokeTimer, 250, nullptr);
  } else if (options.attachPid) {
    try {
      window.attachPid(*options.attachPid, diagnosticArmed);
    } catch (const std::exception &error) {
      window.setStatus(wide(error.what()));
    }
    if (diagnosticArmed) {
      window.waitForAttach(30000);
      SetTimer(window.handle(), kDiagnosticTimer, 3000, nullptr);
    }
  }

  bool loggedStrayTimer = false;
  MSG message{};
  while (true) {
    const BOOL got = GetMessageW(&message, nullptr, 0, 0);
    if (got == 0)
      break;
    if (got == -1) {
      log("GetMessageW failed");
      return 3;
    }
    // A stray WM_TIMER used to be mistaken for the smoke timer and killed the
    // window.  Keep one diagnostic line in native.log in case it reappears.
    if (!headless && !loggedStrayTimer && message.message == WM_TIMER) {
      log("stray WM_TIMER id=" + std::to_string(message.wParam));
      loggedStrayTimer = true;
    }
    if (smokeArmed && message.hwnd == window.handle() &&
        message.message == WM_TIMER && message.wParam == kSmokeTimer) {
      KillTimer(window.handle(), kSmokeTimer);
      const bool ok =
          IsWindow(window.handle()) && IsWindowVisible(window.handle());
      Json report;
      report["schema"] = "banshou-startup-smoke-v1";
      report["success"] = ok;
      report["gameMemoryWrites"] = false;
      report["remoteCalls"] = false;
      report["windowCreated"] = ok;
      report["qtPlatform"] = "windows";
      report["pages"] = Json::array();
      for (int page = 1; page <= 8; ++page)
        report["pages"].push_back("widget_" + std::to_string(page));
      bool written = true;
      try {
        writeText(options.smokePath, report.dump(2) + "\n");
      } catch (const std::exception &error) {
        written = false;
        log(std::string("smoke report failed: ") + error.what());
      }
      if (options.smokeExit)
        PostQuitMessage(ok && written ? 0 : 5);
      continue;
    }
    if (diagnosticArmed && message.hwnd == window.handle() &&
        message.message == WM_TIMER && message.wParam == kDiagnosticTimer) {
      KillTimer(window.handle(), kDiagnosticTimer);
      std::string body;
      int code = 2;
      try {
        const Json report = Json::parse(window.diagnosticSnapshot());
        code = report.value("success", false) ? 0 : 2;
        body = report.dump(2) + "\n";
      } catch (const std::exception &error) {
        log(std::string("diagnostic snapshot failed: ") + error.what());
      }
      bool written = true;
      try {
        if (!body.empty())
          writeText(options.diagnosticPath, body);
      } catch (const std::exception &error) {
        written = false;
        log(std::string("diagnostic report failed: ") + error.what());
      }
      if (options.diagnosticExit)
        PostQuitMessage(written ? code : 5);
      continue;
    }
    TranslateMessage(&message);
    DispatchMessageW(&message);
  }
  return static_cast<int>(message.wParam);
}

}  // namespace

int runWindow(int argc, wchar_t **argv) {
  bool headless = false;
  try {
    return runWindowImpl(argc, argv, headless);
  } catch (const std::exception &error) {
    log(std::string("fatal: ") + error.what());
    if (!headless)
      MessageBoxW(nullptr,
                  (L"启动失败：" + wide(error.what()) +
                   L"\n\n日志：%LOCALAPPDATA%\\CaoCaoToolbox\\logs\\native.log")
                      .c_str(),
                  L"扳手启动失败", MB_OK | MB_ICONERROR);
    return 10;
  } catch (...) {
    log("fatal: unknown exception");
    if (!headless)
      MessageBoxW(nullptr, L"启动失败：未知异常", L"扳手启动失败",
                  MB_OK | MB_ICONERROR);
    return 11;
  }
}

}  // namespace banshou
