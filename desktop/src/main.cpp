#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <map>
#include <optional>
#include <string>
#include <vector>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
using Socket = SOCKET;
constexpr Socket kInvalidSocket = INVALID_SOCKET;
#else
#include <arpa/inet.h>
#include <dirent.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>
using Socket = int;
constexpr Socket kInvalidSocket = -1;
#endif

namespace {

struct Config {
  std::string storage_root;
  uint16_t port = 38521;
};

struct FileInfo {
  uint64_t size;
  int64_t modified;
};

enum class TransferDirection {
  From3ds,
  To3ds,
};

struct Transfer {
  TransferDirection direction;
  std::string path;
  FileInfo info;
};

struct ProgressReporter {
  const Transfer& transfer;
  uint64_t completed_before;
  uint64_t total_bytes;
  size_t completed_files;
  size_t total_files;
  uint64_t file_completed = 0;
  int last_percent = -1;
  std::chrono::steady_clock::time_point last_update{};

  void update(uint64_t increment, bool force = false) {
    file_completed += increment;
    const int percent = transfer.info.size == 0 ? 100 : static_cast<int>(file_completed * 100 / transfer.info.size);
    const auto now = std::chrono::steady_clock::now();
    if (!force && percent == last_percent && now - last_update < std::chrono::milliseconds(100)) return;
    last_percent = percent;
    last_update = now;
    std::cout << "PROGRESS\t"
              << (transfer.direction == TransferDirection::From3ds ? "3DS_TO_PC" : "PC_TO_3DS") << "\t"
              << transfer.path << "\t" << file_completed << "\t" << transfer.info.size << "\t"
              << completed_before + file_completed << "\t" << total_bytes << "\t"
              << completed_files << "\t" << total_files << std::endl;
  }

  void finish() {
    ++completed_files;
    update(0, true);
  }
};

void close_socket(Socket socket) {
#ifdef _WIN32
  closesocket(socket);
#else
  close(socket);
#endif
}

char native_separator() {
#ifdef _WIN32
  return '\\';
#else
  return '/';
#endif
}

std::string join_path(const std::string& left, const std::string& right) {
  if (left.empty()) return right;
  if (right.empty()) return left;
  return left + native_separator() + right;
}

std::string local_path(const std::string& path) {
  std::string result = path;
#ifdef _WIN32
  std::replace(result.begin(), result.end(), '/', '\\');
#endif
  return result;
}

std::string parent_path(const std::string& path) {
  const size_t separator = path.find_last_of("/\\");
  return separator == std::string::npos ? "" : path.substr(0, separator);
}

bool create_directories(const std::string& path) {
  const std::string local = local_path(path);
  std::string current;
  for (size_t index = 0; index < local.size(); ++index) {
    current.push_back(local[index]);
    if (local[index] != native_separator() && index + 1 != local.size()) continue;
    if (current.empty() || current == std::string(1, native_separator())) continue;
#ifdef _WIN32
    if (current.size() == 3 && current[1] == ':') continue;
    if (!CreateDirectoryA(current.c_str(), nullptr) && GetLastError() != ERROR_ALREADY_EXISTS) return false;
#else
    if (mkdir(current.c_str(), 0755) != 0 && errno != EEXIST) return false;
#endif
  }
  return true;
}

bool replace_file(const std::string& temporary, const std::string& target) {
#ifdef _WIN32
  return MoveFileExA(temporary.c_str(), target.c_str(), MOVEFILE_REPLACE_EXISTING) != 0;
#else
  return rename(temporary.c_str(), target.c_str()) == 0;
#endif
}

bool send_all(Socket socket, const char* data, size_t length) {
  while (length > 0) {
    const int sent = send(socket, data, static_cast<int>(std::min<size_t>(length, 1 << 20)), 0);
    if (sent <= 0) return false;
    data += sent;
    length -= static_cast<size_t>(sent);
  }
  return true;
}

bool send_line(Socket socket, const std::string& line) {
  return send_all(socket, line.data(), line.size()) && send_all(socket, "\n", 1);
}

std::optional<std::string> receive_line(Socket socket) {
  std::string line;
  char character = 0;
  while (line.size() < 8192) {
    const int received = recv(socket, &character, 1, 0);
    if (received <= 0) return std::nullopt;
    if (character == '\n') return line;
    if (character != '\r') line.push_back(character);
  }
  return std::nullopt;
}

bool receive_exact(Socket socket, std::ostream& output, uint64_t length, ProgressReporter* progress = nullptr) {
  std::array<char, 64 * 1024> buffer{};
  while (length > 0) {
    const int received = recv(socket, buffer.data(), static_cast<int>(std::min<uint64_t>(length, buffer.size())), 0);
    if (received <= 0) return false;
    output.write(buffer.data(), received);
    if (!output) return false;
    length -= static_cast<uint64_t>(received);
    if (progress) progress->update(static_cast<uint64_t>(received));
  }
  return true;
}

bool send_file(Socket socket, const std::string& path, ProgressReporter* progress = nullptr) {
  std::ifstream input(path, std::ios::binary);
  if (!input) return false;
  std::array<char, 64 * 1024> buffer{};
  while (input) {
    input.read(buffer.data(), buffer.size());
    const auto count = input.gcount();
    if (count > 0) {
      if (!send_all(socket, buffer.data(), static_cast<size_t>(count))) return false;
      if (progress) progress->update(static_cast<uint64_t>(count));
    }
  }
  return input.eof();
}

bool is_safe_name(const std::string& name) {
  return !name.empty() && name.size() <= 96 && name.find_first_of("\\/\t\r\n") == std::string::npos;
}

std::optional<std::string> safe_relative_path(const std::string& raw_path) {
  if (raw_path.empty() || raw_path.size() > 512 || raw_path.find_first_of("\\\t\r\n") != std::string::npos) return std::nullopt;
  size_t start = 0;
  while (start < raw_path.size()) {
    const size_t end = raw_path.find('/', start);
    const std::string part = raw_path.substr(start, end - start);
    if (part.empty() || part == "." || part == "..") return std::nullopt;
    if (end == std::string::npos) break;
    start = end + 1;
  }
  return raw_path;
}

#ifdef _WIN32
int64_t unix_seconds_from_filetime(FILETIME file_time) {
  ULARGE_INTEGER value{};
  value.LowPart = file_time.dwLowDateTime;
  value.HighPart = file_time.dwHighDateTime;
  return static_cast<int64_t>(value.QuadPart / 10000000ULL - 11644473600ULL);
}
#endif

bool set_modified_time(const std::string& path, int64_t modified) {
#ifdef _WIN32
  HANDLE file = CreateFileA(path.c_str(), FILE_WRITE_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
  if (file == INVALID_HANDLE_VALUE) return false;
  ULARGE_INTEGER value{};
  value.QuadPart = static_cast<uint64_t>(modified + 11644473600LL) * 10000000ULL;
  FILETIME time{value.LowPart, value.HighPart};
  const bool success = SetFileTime(file, nullptr, nullptr, &time) != 0;
  CloseHandle(file);
  return success;
#else
  struct timespec times[2] = {{modified, 0}, {modified, 0}};
  return utimensat(AT_FDCWD, path.c_str(), times, 0) == 0;
#endif
}

bool scan_files(const std::string& root, const std::string& relative, std::map<std::string, FileInfo>* files) {
  const std::string directory_path = relative.empty() ? root : join_path(root, local_path(relative));
#ifdef _WIN32
  WIN32_FIND_DATAA entry{};
  HANDLE handle = FindFirstFileA(join_path(directory_path, "*").c_str(), &entry);
  if (handle == INVALID_HANDLE_VALUE) return GetLastError() == ERROR_FILE_NOT_FOUND || GetLastError() == ERROR_PATH_NOT_FOUND;
  do {
    const std::string name = entry.cFileName;
    if (name == "." || name == "..") continue;
    const std::string child_relative = relative.empty() ? name : relative + "/" + name;
    if (entry.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
      if (!scan_files(root, child_relative, files)) {
        FindClose(handle);
        return false;
      }
    } else {
      ULARGE_INTEGER size{};
      size.LowPart = entry.nFileSizeLow;
      size.HighPart = entry.nFileSizeHigh;
      (*files)[child_relative] = FileInfo{size.QuadPart, unix_seconds_from_filetime(entry.ftLastWriteTime)};
    }
  } while (FindNextFileA(handle, &entry));
  FindClose(handle);
  return GetLastError() == ERROR_NO_MORE_FILES;
#else
  DIR* directory = opendir(directory_path.c_str());
  if (directory == nullptr) return errno == ENOENT;
  while (dirent* entry = readdir(directory)) {
    const std::string name = entry->d_name;
    if (name == "." || name == "..") continue;
    const std::string child_relative = relative.empty() ? name : relative + "/" + name;
    const std::string child_path = join_path(root, local_path(child_relative));
    struct stat info{};
    if (stat(child_path.c_str(), &info) != 0) continue;
    if (S_ISDIR(info.st_mode)) {
      if (!scan_files(root, child_relative, files)) {
        closedir(directory);
        return false;
      }
    } else if (S_ISREG(info.st_mode)) {
      (*files)[child_relative] = FileInfo{static_cast<uint64_t>(info.st_size), static_cast<int64_t>(info.st_mtime)};
    }
  }
  closedir(directory);
  return true;
#endif
}

std::optional<FileInfo> parse_manifest_entry(const std::string& line, std::string* path) {
  if (line.rfind("F ", 0) != 0) return std::nullopt;
  const size_t first_tab = line.find('\t', 2);
  const size_t second_tab = first_tab == std::string::npos ? std::string::npos : line.find('\t', first_tab + 1);
  if (second_tab == std::string::npos || line.find('\t', second_tab + 1) != std::string::npos) return std::nullopt;
  const std::string raw_path = line.substr(2, first_tab - 2);
  if (!safe_relative_path(raw_path)) return std::nullopt;
  try {
    size_t used = 0;
    const uint64_t size = std::stoull(line.substr(first_tab + 1, second_tab - first_tab - 1), &used);
    if (used != second_tab - first_tab - 1) return std::nullopt;
    const int64_t modified = std::stoll(line.substr(second_tab + 1), &used);
    if (used != line.size() - second_tab - 1) return std::nullopt;
    *path = raw_path;
    return FileInfo{size, modified};
  } catch (const std::exception&) {
    return std::nullopt;
  }
}

bool receive_client_file(Socket socket, const std::string& root, const std::string& expected_path, ProgressReporter* progress) {
  const auto header = receive_line(socket);
  if (!header) return false;
  if (*header == "SKIP") return true;
  if (header->rfind("DATA ", 0) != 0) return false;
  const size_t first_tab = header->find('\t', 5);
  const size_t second_tab = first_tab == std::string::npos ? std::string::npos : header->find('\t', first_tab + 1);
  if (second_tab == std::string::npos) return false;
  const std::string raw_path = header->substr(5, first_tab - 5);
  if (!safe_relative_path(raw_path) || raw_path != expected_path) return false;
  uint64_t size = 0;
  int64_t modified = 0;
  try {
    size_t used = 0;
    size = std::stoull(header->substr(first_tab + 1, second_tab - first_tab - 1), &used);
    if (used != second_tab - first_tab - 1) return false;
    modified = std::stoll(header->substr(second_tab + 1), &used);
    if (used != header->size() - second_tab - 1) return false;
  } catch (const std::exception&) {
    return false;
  }
  const std::string target = join_path(root, local_path(raw_path));
  if (!create_directories(parent_path(target))) return false;
  const std::string temporary = target + ".savebridge-tmp";
  std::ofstream output(temporary, std::ios::binary | std::ios::trunc);
  if (!output || !receive_exact(socket, output, size, progress)) return false;
  output.close();
  if (!replace_file(temporary, target)) return false;
  return set_modified_time(target, modified);
}

bool send_server_file(Socket socket, const std::string& root, const std::string& relative, const FileInfo& info, ProgressReporter* progress) {
  if (!send_line(socket, "PUT " + relative + "\t" + std::to_string(info.size) + "\t" + std::to_string(info.modified))) return false;
  return send_file(socket, join_path(root, local_path(relative)), progress);
}

void handle_client(Socket socket, const Config& config) {
  const auto hello = receive_line(socket);
  if (!hello || hello->rfind("SYNC ", 0) != 0) return;
  const std::string folder_name = hello->substr(5);
  if (!is_safe_name(folder_name)) {
    send_line(socket, "ERROR invalid-folder");
    return;
  }
  if (!send_line(socket, "OK")) return;
  const auto manifest_header = receive_line(socket);
  if (!manifest_header || *manifest_header != "MANIFEST") return;

  std::map<std::string, FileInfo> client_files;
  while (true) {
    const auto line = receive_line(socket);
    if (!line) return;
    if (*line == "END") break;
    std::string path;
    const auto info = parse_manifest_entry(*line, &path);
    if (!info) {
      send_line(socket, "ERROR invalid-manifest");
      return;
    }
    client_files[path] = *info;
  }

  const std::string root = join_path(config.storage_root, folder_name);
  if (!create_directories(root)) return;
  std::map<std::string, FileInfo> server_files;
  if (!scan_files(root, "", &server_files)) return;
  std::map<std::string, FileInfo> all_files = server_files;
  all_files.insert(client_files.begin(), client_files.end());
  std::vector<Transfer> transfers;
  uint64_t total_bytes = 0;
  for (const auto& entry : all_files) {
    const auto client = client_files.find(entry.first);
    const auto server = server_files.find(entry.first);
    if (server == server_files.end() || (client != client_files.end() && client->second.modified > server->second.modified)) {
      transfers.push_back(Transfer{TransferDirection::From3ds, entry.first, client->second});
    } else if (client == client_files.end() || server->second.modified > client->second.modified) {
      transfers.push_back(Transfer{TransferDirection::To3ds, entry.first, server->second});
    }
  }
  for (const auto& transfer : transfers) {
    if (UINT64_MAX - total_bytes < transfer.info.size) return;
    total_bytes += transfer.info.size;
  }
  if (!send_line(socket, "PLAN " + std::to_string(transfers.size()) + "\t" + std::to_string(total_bytes))) return;

  uint64_t completed_bytes = 0;
  size_t completed_files = 0;
  for (const auto& transfer : transfers) {
    ProgressReporter progress{transfer, completed_bytes, total_bytes, completed_files, transfers.size()};
    progress.update(0, true);
    if (transfer.direction == TransferDirection::From3ds) {
      if (!send_line(socket, "GET " + transfer.path) || !receive_client_file(socket, root, transfer.path, &progress)) return;
    } else if (!send_server_file(socket, root, transfer.path, transfer.info, &progress)) {
      return;
    }
    completed_bytes += transfer.info.size;
    ++completed_files;
    progress.finish();
  }
  send_line(socket, "DONE " + std::to_string(completed_files));
}

std::optional<Config> parse_args(int argc, char** argv) {
  Config config;
  for (int index = 1; index < argc; ++index) {
    const std::string argument = argv[index];
    if (argument == "--storage" && index + 1 < argc) config.storage_root = argv[++index];
    else if (argument == "--port" && index + 1 < argc) {
      const long port = std::strtol(argv[++index], nullptr, 10);
      if (port < 1 || port > 65535) return std::nullopt;
      config.port = static_cast<uint16_t>(port);
    } else if (argument == "--help") {
      std::cout << "Usage: savebridge-server --storage PATH [--port 38521]\n";
      std::exit(0);
    } else return std::nullopt;
  }
  if (config.storage_root.empty()) return std::nullopt;
  return config;
}

}  // namespace

int main(int argc, char** argv) {
  const auto config = parse_args(argc, argv);
  if (!config) {
    std::cerr << "Usage: savebridge-server --storage PATH [--port 38521]\n";
    return 2;
  }
#ifdef _WIN32
  WSADATA winsock_data{};
  if (WSAStartup(MAKEWORD(2, 2), &winsock_data) != 0) {
    std::cerr << "Could not initialize Winsock.\n";
    return 1;
  }
#endif
  if (!create_directories(config->storage_root)) {
    std::cerr << "Could not create storage directory.\n";
    return 1;
  }
  Socket listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  if (listener == kInvalidSocket) {
    std::cerr << "Could not create listening socket.\n";
    return 1;
  }
  int reuse_address = 1;
  setsockopt(listener, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&reuse_address), sizeof(reuse_address));
  sockaddr_in address{};
  address.sin_family = AF_INET;
  address.sin_addr.s_addr = htonl(INADDR_ANY);
  address.sin_port = htons(config->port);
  if (bind(listener, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) != 0 || listen(listener, 4) != 0) {
    std::cerr << "Could not listen on port " << config->port << ".\n";
    close_socket(listener);
    return 1;
  }
  std::cout << "SaveBridge listening on TCP port " << config->port << ". Press Ctrl+C to stop.\n";
  while (true) {
    sockaddr_in client_address{};
#ifdef _WIN32
    int client_length = sizeof(client_address);
#else
    socklen_t client_length = sizeof(client_address);
#endif
    Socket client = accept(listener, reinterpret_cast<sockaddr*>(&client_address), &client_length);
    if (client == kInvalidSocket) continue;
    handle_client(client, *config);
    close_socket(client);
  }
}
