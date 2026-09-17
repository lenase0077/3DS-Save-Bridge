#include <3ds.h>

#include <arpa/inet.h>
#include <dirent.h>
#include <errno.h>
#include <malloc.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <utime.h>
#include <unistd.h>

#define CONFIG_PATH "sdmc:/3ds/savebridge/savebridge.ini"
#define CONFIG_DIRECTORY "sdmc:/3ds/savebridge"
#define MAX_FOLDERS 8
#define MAX_NAME 64
#define MAX_PATH 256
#define MAX_RELATIVE_PATH 480
#define VISIBLE_DIRECTORY_ENTRIES 20
#define LINE_SIZE 1024
#define SOC_BUFFER_SIZE 0x100000

typedef struct {
  char name[MAX_NAME];
  char path[MAX_PATH];
} SyncFolder;

typedef struct {
  char name[MAX_PATH];
} DirectoryEntry;

typedef struct {
  char host[64];
  int port;
  SyncFolder folders[MAX_FOLDERS];
  int folder_count;
} AppConfig;

typedef struct {
  char direction[16];
  char filename[128];
  unsigned long long file_done;
  unsigned long long file_total;
  unsigned long long total_done;
  unsigned long long total_bytes;
  int completed_files;
  int total_files;
  int last_file_percent;
  int last_total_percent;
  u64 last_render_time;
} SyncProgress;

static char status_text[128] = "Ready";
static PrintConsole app_console;
static PrintConsole progress_console;
static SyncProgress sync_progress;
static bool sync_cancelled;

static void begin_console_frame(PrintConsole* console, gfxScreen_t screen) {
  consoleSelect(console);
  console->frameBuffer = (u16*)gfxGetFramebuffer(screen, GFX_LEFT, NULL, NULL);
}

static void present_main_frame(void) {
  gfxFlushBuffers();
  gfxScreenSwapBuffers(GFX_TOP, false);
  gfxScreenSwapBuffers(GFX_BOTTOM, false);
  gspWaitForVBlank();
}

static void present_progress_frame(void) {
  gfxFlushBuffers();
  gfxScreenSwapBuffers(GFX_BOTTOM, false);
  gspWaitForVBlank();
}

static void present_top_frame(void) {
  gfxFlushBuffers();
  gfxScreenSwapBuffers(GFX_TOP, false);
  gspWaitForVBlank();
}

static void set_status(const char* text) {
  snprintf(status_text, sizeof(status_text), "%s", text);
}

static bool sync_cancel_requested(void) {
  if (sync_cancelled) return true;
  hidScanInput();
  if ((hidKeysDown() & KEY_B) == 0) return false;
  sync_cancelled = true;
  return true;
}

static bool wait_for_socket(int socket_fd, bool write_ready) {
  while (!sync_cancel_requested()) {
    fd_set read_set;
    fd_set write_set;
    struct timeval timeout;
    int result;
    FD_ZERO(&read_set);
    FD_ZERO(&write_set);
    FD_SET(socket_fd, write_ready ? &write_set : &read_set);
    timeout.tv_sec = 0;
    timeout.tv_usec = 100000;
    result = select(socket_fd + 1, write_ready ? NULL : &read_set, write_ready ? &write_set : NULL, NULL, &timeout);
    if (result > 0) return true;
    if (result < 0 && errno != EINTR) return false;
  }
  return false;
}

static void format_size(char* output, size_t output_size, unsigned long long bytes) {
  if (bytes >= 1024ULL * 1024ULL) {
    snprintf(output, output_size, "%llu.%02llu MB", bytes / (1024ULL * 1024ULL), (bytes % (1024ULL * 1024ULL)) * 100ULL / (1024ULL * 1024ULL));
  } else {
    snprintf(output, output_size, "%llu KB", bytes / 1024ULL);
  }
}

static void draw_progress_bar(int percent) {
  const int width = 26;
  const int filled = percent * width / 100;
  int index;
  printf("[");
  for (index = 0; index < width; ++index) putchar(index < filled ? '#' : '-');
  printf("] %3d%%\n", percent);
}

static void render_sync_progress(bool force) {
  char file_done[24];
  char file_total[24];
  char total_done[24];
  char total_bytes[24];
  const int file_percent = sync_progress.file_total == 0 ? 100 : (int)(sync_progress.file_done * 100ULL / sync_progress.file_total);
  const int total_percent = sync_progress.total_bytes == 0 ? 100 : (int)(sync_progress.total_done * 100ULL / sync_progress.total_bytes);
  const u64 now = osGetTime();
  if (!force && file_percent == sync_progress.last_file_percent && total_percent == sync_progress.last_total_percent && now - sync_progress.last_render_time < 100) return;
  sync_progress.last_file_percent = file_percent;
  sync_progress.last_total_percent = total_percent;
  sync_progress.last_render_time = now;
  format_size(file_done, sizeof(file_done), sync_progress.file_done);
  format_size(file_total, sizeof(file_total), sync_progress.file_total);
  format_size(total_done, sizeof(total_done), sync_progress.total_done);
  format_size(total_bytes, sizeof(total_bytes), sync_progress.total_bytes);

  begin_console_frame(&progress_console, GFX_BOTTOM);
  consoleClear();
  printf("SaveBridge - Sync\n\n");
  printf("%.15s\n%.39s\n\n", sync_progress.direction, sync_progress.filename);
  draw_progress_bar(file_percent);
  printf("%s / %s\n\n", file_done, file_total);
  printf("Total\n");
  draw_progress_bar(total_percent);
  printf("%d / %d files\n", sync_progress.completed_files, sync_progress.total_files);
  printf("B Cancel\n");
  present_progress_frame();
}

static void render_sync_message(const char* message) {
  begin_console_frame(&progress_console, GFX_BOTTOM);
  consoleClear();
  printf("SaveBridge - Sync\n\n%s\n\nB Cancel\n", message);
  present_progress_frame();
}

static void begin_sync_plan(int total_files, unsigned long long total_bytes) {
  memset(&sync_progress, 0, sizeof(sync_progress));
  sync_progress.total_files = total_files;
  sync_progress.total_bytes = total_bytes;
  sync_progress.last_file_percent = -1;
  sync_progress.last_total_percent = -1;
  snprintf(sync_progress.direction, sizeof(sync_progress.direction), "Preparing");
  render_sync_progress(true);
}

static void begin_sync_file(const char* direction, const char* filename, unsigned long long file_total) {
  size_t filename_length;
  snprintf(sync_progress.direction, sizeof(sync_progress.direction), "%s", direction);
  filename_length = strlen(filename);
  if (filename_length >= sizeof(sync_progress.filename)) filename_length = sizeof(sync_progress.filename) - 1;
  memcpy(sync_progress.filename, filename, filename_length);
  sync_progress.filename[filename_length] = '\0';
  sync_progress.file_done = 0;
  sync_progress.file_total = file_total;
  render_sync_progress(true);
}

static void update_sync_file(unsigned long long bytes) {
  sync_progress.file_done += bytes;
  render_sync_progress(false);
}

static void finish_sync_file(void) {
  sync_progress.file_done = sync_progress.file_total;
  sync_progress.total_done += sync_progress.file_total;
  ++sync_progress.completed_files;
  render_sync_progress(true);
}

static void trim(char* value) {
  char* start = value;
  char* end;
  while (*start == ' ' || *start == '\t') ++start;
  if (start != value) memmove(value, start, strlen(start) + 1);
  end = value + strlen(value);
  while (end > value && (end[-1] == ' ' || end[-1] == '\t' || end[-1] == '\r' || end[-1] == '\n')) *--end = '\0';
}

static void default_config(AppConfig* config) {
  memset(config, 0, sizeof(*config));
  config->host[0] = '\0';
  config->port = 38521;
  snprintf(config->folders[0].name, sizeof(config->folders[0].name), "nds-saves");
  snprintf(config->folders[0].path, sizeof(config->folders[0].path), "/roms/nds/saves");
  config->folder_count = 1;
}

static void save_config(const AppConfig* config) {
  FILE* file;
  int index;
  mkdir("sdmc:/3ds", 0777);
  mkdir(CONFIG_DIRECTORY, 0777);
  file = fopen(CONFIG_PATH, "w");
  if (file == NULL) return;
  fprintf(file, "host=%s\nport=%d\n", config->host, config->port);
  for (index = 0; index < config->folder_count; ++index) {
    fprintf(file, "folder=%s|%s\n", config->folders[index].name, config->folders[index].path);
  }
  fclose(file);
}

static void load_config(AppConfig* config) {
  FILE* file;
  char line[LINE_SIZE];
  default_config(config);
  file = fopen(CONFIG_PATH, "r");
  if (file == NULL) {
    save_config(config);
    return;
  }
  config->folder_count = 0;
  while (fgets(line, sizeof(line), file) != NULL) {
    char* equals = strchr(line, '=');
    if (equals == NULL) continue;
    *equals = '\0';
    trim(line);
    trim(equals + 1);
    if (strcmp(line, "host") == 0) snprintf(config->host, sizeof(config->host), "%s", equals + 1);
    else if (strcmp(line, "port") == 0) config->port = atoi(equals + 1);
    else if (strcmp(line, "folder") == 0 && config->folder_count < MAX_FOLDERS) {
      char* separator = strchr(equals + 1, '|');
      if (separator == NULL) continue;
      *separator = '\0';
      if (strlen(equals + 1) == 0 || strlen(separator + 1) == 0) continue;
      snprintf(config->folders[config->folder_count].name, MAX_NAME, "%s", equals + 1);
      snprintf(config->folders[config->folder_count].path, MAX_PATH, "%s", separator + 1);
      ++config->folder_count;
    }
  }
  fclose(file);
}

static bool send_all(int socket_fd, const void* data, size_t length) {
  const char* bytes = (const char*)data;
  while (length > 0) {
    if (!wait_for_socket(socket_fd, true)) return false;
    int sent = send(socket_fd, bytes, length > 16384 ? 16384 : (int)length, 0);
    if (sent <= 0) return false;
    bytes += sent;
    length -= (size_t)sent;
  }
  return true;
}

static bool send_line(int socket_fd, const char* line) {
  return send_all(socket_fd, line, strlen(line)) && send_all(socket_fd, "\n", 1);
}

static bool receive_line(int socket_fd, char* line, size_t line_size) {
  size_t length = 0;
  while (length + 1 < line_size) {
    char character;
    if (!wait_for_socket(socket_fd, false)) return false;
    int received = recv(socket_fd, &character, 1, 0);
    if (received <= 0) return false;
    if (character == '\n') {
      line[length] = '\0';
      return true;
    }
    if (character != '\r') line[length++] = character;
  }
  return false;
}

static bool receive_exact(int socket_fd, FILE* output, unsigned long long length) {
  char buffer[16384];
  while (length > 0) {
    size_t chunk = length > sizeof(buffer) ? sizeof(buffer) : (size_t)length;
    if (!wait_for_socket(socket_fd, false)) return false;
    int received = recv(socket_fd, buffer, (int)chunk, 0);
    if (received <= 0 || fwrite(buffer, 1, received, output) != (size_t)received) return false;
    length -= (unsigned long long)received;
    update_sync_file((unsigned long long)received);
  }
  return true;
}

static bool send_file(int socket_fd, const char* path) {
  char buffer[16384];
  size_t read;
  FILE* input = fopen(path, "rb");
  if (input == NULL) return false;
  while ((read = fread(buffer, 1, sizeof(buffer), input)) > 0) {
    if (sync_cancel_requested()) {
      fclose(input);
      return false;
    }
    if (!send_all(socket_fd, buffer, read)) {
      fclose(input);
      return false;
    }
    update_sync_file((unsigned long long)read);
  }
  fclose(input);
  return true;
}

static bool safe_relative(const char* path) {
  return path[0] != '\0' && strlen(path) < MAX_RELATIVE_PATH && path[0] != '/' && strstr(path, "..") == NULL && strchr(path, '\\') == NULL && strchr(path, '\t') == NULL;
}

static bool build_full_path(char* destination, size_t destination_size, const char* root, const char* relative) {
  size_t root_length = strlen(root);
  size_t relative_length = strlen(relative);
  size_t output_length = root_length + relative_length + 6;
  if (output_length + 1 > destination_size) return false;
  memcpy(destination, "sdmc:", 5);
  memcpy(destination + 5, root, root_length);
  destination[5 + root_length] = '/';
  memcpy(destination + 6 + root_length, relative, relative_length);
  destination[output_length] = '\0';
  return true;
}

static bool send_manifest_directory(int socket_fd, const char* root, const char* relative) {
  char directory_path[768];
  DIR* directory;
  struct dirent* entry;
  if (!build_full_path(directory_path, sizeof(directory_path), root, relative)) return false;
  directory = opendir(directory_path);
  if (directory == NULL) return errno == ENOENT;
  while ((entry = readdir(directory)) != NULL) {
    char child_relative[512];
    char full_path[768];
    struct stat info;
    char line[LINE_SIZE];
    if (sync_cancel_requested()) {
      closedir(directory);
      return false;
    }
    if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0) continue;
    if (relative[0] == '\0') {
      if (snprintf(child_relative, sizeof(child_relative), "%s", entry->d_name) >= (int)sizeof(child_relative)) continue;
    } else if (snprintf(child_relative, sizeof(child_relative), "%s/%s", relative, entry->d_name) >= (int)sizeof(child_relative)) {
      continue;
    }
    if (!safe_relative(child_relative)) continue;
    if (!build_full_path(full_path, sizeof(full_path), root, child_relative)) continue;
    if (stat(full_path, &info) != 0) continue;
    if (S_ISDIR(info.st_mode)) {
      if (!send_manifest_directory(socket_fd, root, child_relative)) {
        closedir(directory);
        return false;
      }
    } else if (S_ISREG(info.st_mode)) {
      snprintf(line, sizeof(line), "F %s\t%llu\t%lld", child_relative, (unsigned long long)info.st_size, (long long)info.st_mtime);
      if (!send_line(socket_fd, line)) {
        closedir(directory);
        return false;
      }
    }
  }
  closedir(directory);
  return true;
}

static bool create_parent_directories(const char* path) {
  char copy[768];
  char* cursor;
  snprintf(copy, sizeof(copy), "%s", path);
  for (cursor = copy + strlen("sdmc:"); *cursor != '\0'; ++cursor) {
    if (*cursor == '/') {
      *cursor = '\0';
      mkdir(copy, 0777);
      *cursor = '/';
    }
  }
  return true;
}

static bool send_requested_file(int socket_fd, const char* root, const char* relative) {
  char full_path[768];
  struct stat info;
  char header[LINE_SIZE];
  int header_length;
  if (!safe_relative(relative)) return false;
  if (!build_full_path(full_path, sizeof(full_path), root, relative)) return false;
  if (stat(full_path, &info) != 0 || !S_ISREG(info.st_mode)) return send_line(socket_fd, "SKIP");
  begin_sync_file("3DS -> PC", relative, (unsigned long long)info.st_size);
  header_length = snprintf(header, sizeof(header), "DATA %s\t%llu\t%lld", relative, (unsigned long long)info.st_size, (long long)info.st_mtime);
  if (header_length < 0 || header_length >= (int)sizeof(header)) return false;
  if (!send_line(socket_fd, header) || !send_file(socket_fd, full_path)) return false;
  finish_sync_file();
  return true;
}

static bool receive_requested_file(int socket_fd, const char* root, const char* operation) {
  char copy[LINE_SIZE];
  char* first_tab;
  char* second_tab;
  char* relative;
  unsigned long long size;
  long long modified;
  char full_path[768];
  char temporary_path[800];
  FILE* output;
  snprintf(copy, sizeof(copy), "%s", operation + 4);
  first_tab = strchr(copy, '\t');
  if (first_tab == NULL) return false;
  *first_tab++ = '\0';
  second_tab = strchr(first_tab, '\t');
  if (second_tab == NULL) return false;
  *second_tab++ = '\0';
  relative = copy;
  if (!safe_relative(relative)) return false;
  size = strtoull(first_tab, NULL, 10);
  modified = strtoll(second_tab, NULL, 10);
  if (!build_full_path(full_path, sizeof(full_path), root, relative)) return false;
  create_parent_directories(full_path);
  snprintf(temporary_path, sizeof(temporary_path), "%s.savebridge-tmp", full_path);
  output = fopen(temporary_path, "wb");
  if (output == NULL) return false;
  begin_sync_file("PC -> 3DS", relative, size);
  if (!receive_exact(socket_fd, output, size)) {
    fclose(output);
    remove(temporary_path);
    return false;
  }
  fclose(output);
  remove(full_path);
  if (rename(temporary_path, full_path) != 0) return false;
  {
    struct utimbuf timestamps;
    timestamps.actime = (time_t)modified;
    timestamps.modtime = (time_t)modified;
    utime(full_path, &timestamps);
  }
  finish_sync_file();
  return true;
}

static bool parse_sync_plan(const char* line, int* total_files, unsigned long long* total_bytes) {
  return sscanf(line, "PLAN %d\t%llu", total_files, total_bytes) == 2 && *total_files >= 0;
}

static bool sync_folder(const AppConfig* config, const SyncFolder* folder) {
  int socket_fd;
  struct sockaddr_in address;
  char line[LINE_SIZE];
  char hello[LINE_SIZE];
  if (config->host[0] == '\0') return false;
  if (sync_cancel_requested()) return false;
  socket_fd = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  if (socket_fd < 0) return false;
  memset(&address, 0, sizeof(address));
  address.sin_family = AF_INET;
  address.sin_port = htons((unsigned short)config->port);
  if (inet_aton(config->host, &address.sin_addr) == 0 || connect(socket_fd, (struct sockaddr*)&address, sizeof(address)) != 0) {
    closesocket(socket_fd);
    return false;
  }
  snprintf(hello, sizeof(hello), "SYNC %s", folder->name);
  if (!send_line(socket_fd, hello) || !receive_line(socket_fd, line, sizeof(line)) || strcmp(line, "OK") != 0 || !send_line(socket_fd, "MANIFEST") || !send_manifest_directory(socket_fd, folder->path, "") || !send_line(socket_fd, "END")) {
    closesocket(socket_fd);
    return false;
  }
  if (!receive_line(socket_fd, line, sizeof(line)) || !parse_sync_plan(line, &sync_progress.total_files, &sync_progress.total_bytes)) {
    closesocket(socket_fd);
    return false;
  }
  begin_sync_plan(sync_progress.total_files, sync_progress.total_bytes);
  while (receive_line(socket_fd, line, sizeof(line))) {
    if (strncmp(line, "GET ", 4) == 0) {
      if (!send_requested_file(socket_fd, folder->path, line + 4)) break;
    } else if (strncmp(line, "PUT ", 4) == 0) {
      if (!receive_requested_file(socket_fd, folder->path, line)) break;
    } else if (strncmp(line, "DONE ", 5) == 0) {
      closesocket(socket_fd);
      return true;
    } else break;
  }
  closesocket(socket_fd);
  return false;
}

static bool keyboard_input(const char* hint, char* value, size_t value_size) {
  SwkbdState keyboard;
  swkbdInit(&keyboard, SWKBD_TYPE_NORMAL, 2, (int)value_size - 1);
  swkbdSetHintText(&keyboard, hint);
  return swkbdInputText(&keyboard, value, value_size) == SWKBD_BUTTON_LEFT;
}

static int list_directories(const char* current, int offset, DirectoryEntry* entries, int max_entries, int* total) {
  char path[512];
  DIR* directory;
  struct dirent* entry;
  int count = 0;
  int visible_count = 0;
  snprintf(path, sizeof(path), "sdmc:%s", current);
  directory = opendir(path);
  if (directory == NULL) {
    *total = 0;
    return 0;
  }
  while ((entry = readdir(directory)) != NULL) {
    char child_path[768];
    struct stat info;
    if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0) continue;
    if (snprintf(child_path, sizeof(child_path), "sdmc:%s%s%s", current, strcmp(current, "/") == 0 ? "" : "/", entry->d_name) >= (int)sizeof(child_path)) continue;
    if (stat(child_path, &info) != 0 || !S_ISDIR(info.st_mode)) continue;
    if (count >= offset && visible_count < max_entries) {
      snprintf(entries[visible_count].name, sizeof(entries[visible_count].name), "%s", entry->d_name);
      ++visible_count;
    }
    ++count;
  }
  closedir(directory);
  *total = count;
  return visible_count;
}

static bool choose_folder(char* selected_path, size_t selected_path_size) {
  char current[MAX_PATH] = "/";
  DirectoryEntry entries[VISIBLE_DIRECTORY_ENTRIES];
  int directory_count = 0;
  int total_directories = 0;
  int page_offset = 0;
  int selected = 0;
  bool reload_listing = true;
  while (aptMainLoop()) {
    int index;
    bool has_parent = strcmp(current, "/") != 0;
    if (reload_listing) {
      if (selected < 0) page_offset = 0;
      else page_offset = selected / VISIBLE_DIRECTORY_ENTRIES * VISIBLE_DIRECTORY_ENTRIES;
      directory_count = list_directories(current, page_offset, entries, VISIBLE_DIRECTORY_ENTRIES, &total_directories);
      if (total_directories == 0) selected = has_parent ? -1 : 0;
      else if (selected >= total_directories) selected = total_directories - 1;
      reload_listing = false;
    }
    hidScanInput();
    const u32 keys = hidKeysDown();
    const u32 navigation = hidKeysDownRepeat();
    const int previous_page_offset = page_offset;
    if (keys & KEY_B) return false;
    if ((navigation & KEY_DUP) && selected > (has_parent ? -1 : 0)) --selected;
    if ((navigation & KEY_DDOWN) && selected + 1 < total_directories) ++selected;
    if (selected < 0) page_offset = 0;
    else page_offset = selected / VISIBLE_DIRECTORY_ENTRIES * VISIBLE_DIRECTORY_ENTRIES;
    if (page_offset != previous_page_offset) {
      reload_listing = true;
      continue;
    }
    if (keys & KEY_X) {
      if (strcmp(current, "/") == 0) continue;
      snprintf(selected_path, selected_path_size, "%s", current);
      return true;
    }
    if ((keys & KEY_A) && ((selected >= 0 && selected < total_directories) || (selected < 0 && has_parent))) {
      if (selected < 0) {
        char* separator = strrchr(current, '/');
        if (separator == current) current[1] = '\0';
        else if (separator != NULL) *separator = '\0';
      } else {
        const char* name = entries[selected - page_offset].name;
        char next[MAX_PATH];
        const int written = strcmp(current, "/") == 0 ? snprintf(next, sizeof(next), "/%s", name) : snprintf(next, sizeof(next), "%s/%s", current, name);
        if (written < 0 || written >= (int)sizeof(next)) continue;
        snprintf(current, sizeof(current), "%s", next);
      }
      page_offset = 0;
      selected = strcmp(current, "/") == 0 ? 0 : -1;
      reload_listing = true;
      continue;
    }

    begin_console_frame(&app_console, GFX_TOP);
    consoleClear();
    printf("Choose save folder\n%.49s\n\n", current);
    if (has_parent) printf("%c ..\n", selected < 0 ? '>' : ' ');
    for (index = 0; index < directory_count; ++index) {
      const int item_index = page_offset + index;
      printf("%c %.45s/\n", selected == item_index ? '>' : ' ', entries[index].name);
    }
    printf("\n%d-%d of %d\n", total_directories == 0 ? 0 : page_offset + 1, page_offset + directory_count, total_directories);
    printf("A Open X Select B Cancel\n");
    present_top_frame();
  }
  return false;
}

static bool folder_name_exists(const AppConfig* config, const char* name) {
  int index;
  for (index = 0; index < config->folder_count; ++index) {
    if (strcmp(config->folders[index].name, name) == 0) return true;
  }
  return false;
}

static void add_folder(AppConfig* config) {
  SyncFolder* folder;
  int identifier = 1;
  if (config->folder_count >= MAX_FOLDERS) {
    set_status("Folder limit reached");
    return;
  }
  folder = &config->folders[config->folder_count];
  memset(folder, 0, sizeof(*folder));
  if (!choose_folder(folder->path, sizeof(folder->path))) {
    set_status("Folder selection cancelled");
    return;
  }
  do {
    snprintf(folder->name, sizeof(folder->name), "folder-%d", identifier++);
  } while (folder_name_exists(config, folder->name));
  ++config->folder_count;
  save_config(config);
  set_status("Folder added");
}

static void edit_server_ip(AppConfig* config) {
  struct in_addr address;
  if (!keyboard_input("PC IPv4 address", config->host, sizeof(config->host))) return;
  if (inet_aton(config->host, &address) == 0) {
    set_status("Invalid IPv4 address");
    return;
  }
  save_config(config);
  set_status("PC IP saved");
}

int main(int argc, char* argv[]) {
  AppConfig config;
  int selected = 0;
  u32* soc_buffer = (u32*)memalign(0x1000, SOC_BUFFER_SIZE);
  (void)argc;
  (void)argv;
  gfxInitDefault();
  gfxSet3D(false);
  consoleInit(GFX_TOP, &app_console);
  consoleInit(GFX_BOTTOM, &progress_console);
  gfxSetDoubleBuffering(GFX_TOP, true);
  gfxSetDoubleBuffering(GFX_BOTTOM, true);
  hidSetRepeatParameters(25, 5);
  load_config(&config);
  if (soc_buffer == NULL || socInit(soc_buffer, SOC_BUFFER_SIZE) != 0) set_status("Network initialization failed");

  while (aptMainLoop()) {
    int index;
    hidScanInput();
    const u32 keys = hidKeysDown();
    const u32 navigation = hidKeysDownRepeat();
    if (keys & KEY_START) break;
    if ((navigation & KEY_DUP) && selected > 0) --selected;
    if ((navigation & KEY_DDOWN) && selected + 1 < config.folder_count) ++selected;
    if (keys & KEY_L) edit_server_ip(&config);
    if (keys & KEY_X) add_folder(&config);
    if ((keys & KEY_Y) && config.folder_count > 0) {
      memmove(&config.folders[selected], &config.folders[selected + 1], sizeof(SyncFolder) * (MAX_FOLDERS - selected - 1));
      --config.folder_count;
      if (selected >= config.folder_count && selected > 0) --selected;
      save_config(&config);
      set_status("Folder removed");
    }
    if (keys & KEY_A) {
      bool success = true;
      sync_cancelled = false;
      set_status("Synchronizing...");
      render_sync_message("Preparing sync...");
      for (index = 0; index < config.folder_count; ++index) {
        if (!sync_folder(&config, &config.folders[index])) success = false;
        if (sync_cancelled) break;
      }
      if (sync_cancelled) set_status("Sync cancelled");
      else set_status(success ? "Sync complete" : "Sync failed - check PC and IP");
    }

    begin_console_frame(&app_console, GFX_TOP);
    consoleClear();
    printf("SaveBridge\n\nPC: %.38s:%d\nFolders:\n", config.host, config.port);
    for (index = 0; index < config.folder_count; ++index) {
      printf("%c %.46s\n", index == selected ? '>' : ' ', config.folders[index].name);
      printf("  %.47s\n", config.folders[index].path);
    }
    printf("\nA Sync L Set PC IP X Add folder Y Remove\n");
    printf("START Exit\n\n%.49s\n", status_text);
    begin_console_frame(&progress_console, GFX_BOTTOM);
    consoleClear();
    printf("SaveBridge\n\n%.39s\n\n", status_text);
    printf("Press A to sync\n");
    present_main_frame();
  }
  socExit();
  free(soc_buffer);
  gfxExit();
  return 0;
}
