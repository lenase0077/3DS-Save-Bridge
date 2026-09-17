#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <commctrl.h>
#include <shlobj.h>

#include <array>
#include <string>
#include <thread>
#include <vector>

namespace {

constexpr int kStorageEdit = 1001;
constexpr int kBrowseButton = 1002;
constexpr int kToggleButton = 1003;
constexpr int kStatusText = 1004;
constexpr UINT kProgressMessage = WM_APP + 1;

PROCESS_INFORMATION server_process{};
HANDLE server_output = nullptr;
std::thread output_reader;
HWND storage_edit = nullptr;
HWND toggle_button = nullptr;
HWND status_text = nullptr;
HWND direction_text = nullptr;
HWND filename_text = nullptr;
HWND file_progress = nullptr;
HWND file_bytes_text = nullptr;
HWND total_progress = nullptr;
HWND total_text = nullptr;

std::string executable_directory() {
  std::array<char, MAX_PATH> path{};
  GetModuleFileNameA(nullptr, path.data(), static_cast<DWORD>(path.size()));
  std::string result = path.data();
  const size_t separator = result.find_last_of("\\/");
  return separator == std::string::npos ? "." : result.substr(0, separator);
}

std::string settings_path() {
  std::array<char, MAX_PATH> directory{};
  if (FAILED(SHGetFolderPathA(nullptr, CSIDL_LOCAL_APPDATA, nullptr, SHGFP_TYPE_CURRENT, directory.data()))) {
    return executable_directory() + "\\savebridge-gui.ini";
  }
  const std::string savebridge_directory = std::string(directory.data()) + "\\SaveBridge";
  if (!CreateDirectoryA(savebridge_directory.c_str(), nullptr) && GetLastError() != ERROR_ALREADY_EXISTS) {
    return executable_directory() + "\\savebridge-gui.ini";
  }
  return savebridge_directory + "\\settings.ini";
}

std::string saved_storage() {
  std::array<char, MAX_PATH> storage{};
  const std::string path = settings_path();
  GetPrivateProfileStringA("SaveBridge", "storage", "", storage.data(), static_cast<DWORD>(storage.size()), path.c_str());
  return storage[0] == '\0' ? executable_directory() + "\\savebridge-data" : storage.data();
}

void save_storage() {
  std::array<char, MAX_PATH> storage{};
  GetWindowTextA(storage_edit, storage.data(), static_cast<int>(storage.size()));
  if (storage[0] != '\0') WritePrivateProfileStringA("SaveBridge", "storage", storage.data(), settings_path().c_str());
}

std::string local_ipv4() {
  char hostname[256]{};
  if (gethostname(hostname, sizeof(hostname)) != 0) return "Unavailable";
  addrinfo hints{};
  hints.ai_family = AF_INET;
  addrinfo* addresses = nullptr;
  if (getaddrinfo(hostname, nullptr, &hints, &addresses) != 0) return "Unavailable";
  std::string result = "Unavailable";
  for (addrinfo* current = addresses; current != nullptr; current = current->ai_next) {
    const auto* address = reinterpret_cast<sockaddr_in*>(current->ai_addr);
    if (address->sin_addr.s_addr == htonl(INADDR_LOOPBACK)) continue;
    const char* text = inet_ntoa(address->sin_addr);
    if (text != nullptr) {
      result = text;
      break;
    }
  }
  freeaddrinfo(addresses);
  return result;
}

std::string format_size(uint64_t bytes) {
  if (bytes >= 1024 * 1024) return std::to_string(bytes / (1024 * 1024)) + "." + std::to_string(bytes % (1024 * 1024) * 100 / (1024 * 1024)) + " MB";
  return std::to_string(bytes / 1024) + " KB";
}

void set_status(const char* text) {
  SetWindowTextA(status_text, text);
}

bool is_running() {
  return server_process.hProcess != nullptr && WaitForSingleObject(server_process.hProcess, 0) == WAIT_TIMEOUT;
}

std::vector<std::string> split_tabs(const std::string& line) {
  std::vector<std::string> fields;
  size_t start = 0;
  while (start <= line.size()) {
    const size_t end = line.find('\t', start);
    fields.push_back(line.substr(start, end - start));
    if (end == std::string::npos) break;
    start = end + 1;
  }
  return fields;
}

void read_server_output(HWND window) {
  std::array<char, 512> buffer{};
  std::string pending;
  DWORD bytes_read = 0;
  while (ReadFile(server_output, buffer.data(), static_cast<DWORD>(buffer.size()), &bytes_read, nullptr) && bytes_read > 0) {
    pending.append(buffer.data(), bytes_read);
    size_t newline = 0;
    while ((newline = pending.find('\n')) != std::string::npos) {
      auto* line = new std::string(pending.substr(0, newline));
      pending.erase(0, newline + 1);
      PostMessageA(window, kProgressMessage, 0, reinterpret_cast<LPARAM>(line));
    }
  }
}

void reset_progress() {
  SetWindowTextA(direction_text, "Waiting for a 3DS sync");
  SetWindowTextA(filename_text, "");
  SetWindowTextA(file_bytes_text, "");
  SetWindowTextA(total_text, "");
  SendMessageA(file_progress, PBM_SETPOS, 0, 0);
  SendMessageA(total_progress, PBM_SETPOS, 0, 0);
}

void stop_server() {
  if (server_process.hProcess != nullptr) {
    if (is_running()) TerminateProcess(server_process.hProcess, 0);
    WaitForSingleObject(server_process.hProcess, 2000);
  }
  if (output_reader.joinable()) output_reader.join();
  if (server_output != nullptr) CloseHandle(server_output);
  if (server_process.hThread != nullptr) CloseHandle(server_process.hThread);
  if (server_process.hProcess != nullptr) CloseHandle(server_process.hProcess);
  server_output = nullptr;
  server_process = {};
  SetWindowTextA(toggle_button, "Start server");
  set_status("Server stopped");
  reset_progress();
}

void start_server(HWND window) {
  if (server_process.hProcess != nullptr) stop_server();
  std::array<char, MAX_PATH> storage{};
  GetWindowTextA(storage_edit, storage.data(), static_cast<int>(storage.size()));
  if (storage[0] == '\0') {
    MessageBoxA(window, "Choose a folder where the PC mirror will be stored.", "SaveBridge", MB_ICONWARNING);
    return;
  }
  save_storage();
  const std::string server_path = executable_directory() + "\\savebridge-server.exe";
  if (GetFileAttributesA(server_path.c_str()) == INVALID_FILE_ATTRIBUTES) {
    MessageBoxA(window, "savebridge-server.exe must be in the same folder as this application.", "SaveBridge", MB_ICONERROR);
    return;
  }

  SECURITY_ATTRIBUTES attributes{};
  attributes.nLength = sizeof(attributes);
  attributes.bInheritHandle = TRUE;
  HANDLE output_write = nullptr;
  if (!CreatePipe(&server_output, &output_write, &attributes, 0) || !SetHandleInformation(server_output, HANDLE_FLAG_INHERIT, 0)) {
    MessageBoxA(window, "SaveBridge could not create the local progress pipe.", "SaveBridge", MB_ICONERROR);
    if (server_output != nullptr) CloseHandle(server_output);
    if (output_write != nullptr) CloseHandle(output_write);
    server_output = nullptr;
    return;
  }

  std::string command = "\"" + server_path + "\" --storage \"" + storage.data() + "\" --port 38521";
  STARTUPINFOA startup{};
  startup.cb = sizeof(startup);
  startup.dwFlags = STARTF_USESTDHANDLES;
  startup.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
  startup.hStdOutput = output_write;
  startup.hStdError = output_write;
  if (!CreateProcessA(nullptr, command.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, nullptr, &startup, &server_process)) {
    CloseHandle(server_output);
    CloseHandle(output_write);
    server_output = nullptr;
    MessageBoxA(window, "SaveBridge could not start the local server.", "SaveBridge", MB_ICONERROR);
    return;
  }
  CloseHandle(output_write);
  output_reader = std::thread(read_server_output, window);
  SetWindowTextA(toggle_button, "Stop server");
  set_status("Server running. Open SaveBridge on the 3DS and press A to sync.");
  reset_progress();
}

void browse_storage(HWND window) {
  BROWSEINFOA browse{};
  browse.hwndOwner = window;
  browse.lpszTitle = "Choose the folder used for SaveBridge backups";
  browse.ulFlags = BIF_RETURNONLYFSDIRS | BIF_NEWDIALOGSTYLE;
  PIDLIST_ABSOLUTE selected = SHBrowseForFolderA(&browse);
  if (selected == nullptr) return;
  std::array<char, MAX_PATH> path{};
  if (SHGetPathFromIDListA(selected, path.data())) {
    SetWindowTextA(storage_edit, path.data());
    save_storage();
  }
  CoTaskMemFree(selected);
}

void update_progress(const std::string& line) {
  const auto fields = split_tabs(line);
  if (fields.size() != 9 || fields[0] != "PROGRESS") return;
  try {
    const uint64_t file_done = std::stoull(fields[3]);
    const uint64_t file_total = std::stoull(fields[4]);
    const uint64_t total_done = std::stoull(fields[5]);
    const uint64_t total_bytes = std::stoull(fields[6]);
    const int files_done = std::stoi(fields[7]);
    const int files_total = std::stoi(fields[8]);
    const int file_percent = file_total == 0 ? 100 : static_cast<int>(file_done * 100 / file_total);
    const int total_percent = total_bytes == 0 ? 100 : static_cast<int>(total_done * 100 / total_bytes);
    SetWindowTextA(direction_text, fields[1] == "3DS_TO_PC" ? "3DS -> PC" : "PC -> 3DS");
    SetWindowTextA(filename_text, fields[2].c_str());
    SetWindowTextA(file_bytes_text, (format_size(file_done) + " / " + format_size(file_total)).c_str());
    SetWindowTextA(total_text, (format_size(total_done) + " / " + format_size(total_bytes) + " - " + std::to_string(files_done) + " / " + std::to_string(files_total) + " files").c_str());
    SendMessageA(file_progress, PBM_SETPOS, file_percent, 0);
    SendMessageA(total_progress, PBM_SETPOS, total_percent, 0);
  } catch (const std::exception&) {
  }
}

LRESULT CALLBACK window_proc(HWND window, UINT message, WPARAM w_param, LPARAM l_param) {
  switch (message) {
    case WM_CREATE: {
      const std::string default_storage = saved_storage();
      CreateWindowA("STATIC", "SaveBridge", WS_CHILD | WS_VISIBLE, 20, 18, 300, 24, window, nullptr, nullptr, nullptr);
      CreateWindowA("STATIC", "PC mirror folder", WS_CHILD | WS_VISIBLE, 20, 52, 190, 20, window, nullptr, nullptr, nullptr);
      storage_edit = CreateWindowExA(WS_EX_CLIENTEDGE, "EDIT", default_storage.c_str(), WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL, 20, 74, 360, 24, window, reinterpret_cast<HMENU>(kStorageEdit), nullptr, nullptr);
      CreateWindowA("BUTTON", "Choose...", WS_CHILD | WS_VISIBLE, 390, 74, 90, 24, window, reinterpret_cast<HMENU>(kBrowseButton), nullptr, nullptr);
      CreateWindowA("STATIC", "Enter this IP in SaveBridge on the 3DS:", WS_CHILD | WS_VISIBLE, 20, 114, 300, 20, window, nullptr, nullptr, nullptr);
      const std::string ip = local_ipv4();
      CreateWindowA("STATIC", ip.c_str(), WS_CHILD | WS_VISIBLE, 20, 136, 200, 24, window, nullptr, nullptr, nullptr);
      toggle_button = CreateWindowA("BUTTON", "Start server", WS_CHILD | WS_VISIBLE, 20, 174, 150, 32, window, reinterpret_cast<HMENU>(kToggleButton), nullptr, nullptr);
      status_text = CreateWindowA("STATIC", "Choose a mirror folder, then start the server.", WS_CHILD | WS_VISIBLE, 20, 220, 460, 34, window, reinterpret_cast<HMENU>(kStatusText), nullptr, nullptr);
      direction_text = CreateWindowA("STATIC", "Waiting for a 3DS sync", WS_CHILD | WS_VISIBLE, 20, 272, 460, 20, window, nullptr, nullptr, nullptr);
      filename_text = CreateWindowA("STATIC", "", WS_CHILD | WS_VISIBLE, 20, 296, 460, 20, window, nullptr, nullptr, nullptr);
      file_progress = CreateWindowExA(0, PROGRESS_CLASSA, nullptr, WS_CHILD | WS_VISIBLE, 20, 320, 460, 22, window, nullptr, nullptr, nullptr);
      file_bytes_text = CreateWindowA("STATIC", "", WS_CHILD | WS_VISIBLE, 20, 348, 460, 20, window, nullptr, nullptr, nullptr);
      CreateWindowA("STATIC", "Total", WS_CHILD | WS_VISIBLE, 20, 382, 460, 20, window, nullptr, nullptr, nullptr);
      total_progress = CreateWindowExA(0, PROGRESS_CLASSA, nullptr, WS_CHILD | WS_VISIBLE, 20, 404, 460, 22, window, nullptr, nullptr, nullptr);
      total_text = CreateWindowA("STATIC", "", WS_CHILD | WS_VISIBLE, 20, 432, 460, 20, window, nullptr, nullptr, nullptr);
      SendMessageA(file_progress, PBM_SETRANGE32, 0, 100);
      SendMessageA(total_progress, PBM_SETRANGE32, 0, 100);
      return 0;
    }
    case WM_COMMAND:
      if (LOWORD(w_param) == kBrowseButton) browse_storage(window);
      if (LOWORD(w_param) == kToggleButton) {
        if (is_running()) stop_server();
        else start_server(window);
      }
      return 0;
    case kProgressMessage: {
      auto* line = reinterpret_cast<std::string*>(l_param);
      update_progress(*line);
      delete line;
      return 0;
    }
    case WM_DESTROY:
      stop_server();
      WSACleanup();
      PostQuitMessage(0);
      return 0;
    default:
      return DefWindowProcA(window, message, w_param, l_param);
  }
}

}  // namespace

int WINAPI WinMain(HINSTANCE instance, HINSTANCE, LPSTR, int show_command) {
  WSADATA winsock{};
  if (WSAStartup(MAKEWORD(2, 2), &winsock) != 0) return 1;
  INITCOMMONCONTROLSEX controls{sizeof(controls), ICC_PROGRESS_CLASS};
  InitCommonControlsEx(&controls);

  WNDCLASSA window_class{};
  window_class.hInstance = instance;
  window_class.lpszClassName = "SaveBridgeWindow";
  window_class.lpfnWndProc = window_proc;
  window_class.hCursor = LoadCursor(nullptr, IDC_ARROW);
  window_class.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_WINDOW + 1);
  RegisterClassA(&window_class);

  HWND window = CreateWindowA(window_class.lpszClassName, "SaveBridge", WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX, CW_USEDEFAULT, CW_USEDEFAULT, 520, 510, nullptr, nullptr, instance, nullptr);
  if (window == nullptr) return 1;
  ShowWindow(window, show_command);

  MSG message{};
  while (GetMessageA(&message, nullptr, 0, 0) > 0) {
    TranslateMessage(&message);
    DispatchMessageA(&message);
  }
  return 0;
}
