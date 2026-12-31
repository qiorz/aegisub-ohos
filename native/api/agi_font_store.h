// Private font slots. Called only under the subtitle renderer mutex.
// Neither picker filenames nor names embedded in fonts are filesystem paths.
#pragma once

#include <ft2build.h>
#include FT_FREETYPE_H
#include FT_SFNT_NAMES_H
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <string>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

namespace font_store {
constexpr int slots = 16;
constexpr size_t single = 32 * 1024 * 1024;
constexpr size_t quota = 96 * 1024 * 1024;

struct File {
  int fd;
  explicit File(int value) : fd(value) {}
  File(const File &) = delete;
  ~File() { if (fd >= 0) close(fd); }
};

inline bool read_bytes(int fd, size_t limit, std::vector<unsigned char> &bytes) {
  struct stat st {};
  if (fstat(fd, &st) || !S_ISREG(st.st_mode) || st.st_size < 12 ||
      static_cast<uint64_t>(st.st_size) > limit) return false;
  bytes.resize(st.st_size);
  size_t done = 0;
  while (done < bytes.size()) {
    ssize_t got = pread(fd, bytes.data() + done, bytes.size() - done, done);
    if (got < 0 && errno == EINTR) continue;
    if (got <= 0) return false;
    done += got;
  }
  return true;
}

// Use Microsoft family (name ID 1), like libass, not the typographic family
// or a filename. This also preserves names FreeType would convert to ASCII.
inline std::string family_name(FT_Face face) {
  std::string family;
  unsigned found = 0;
  for (unsigned i = 0; i < FT_Get_Sfnt_Name_Count(face) && found < 100; ++i) {
    FT_SfntName name {};
    if (FT_Get_Sfnt_Name(face, i, &name) || name.platform_id != 3 || name.name_id != 1) continue;
    ++found;
    if (name.string_len > 192 || name.string_len % 2) continue;
    std::string text;
    for (unsigned j = 0; j < name.string_len; j += 2) {
      unsigned c = (name.string[j] << 8) | name.string[j + 1];
      if (c < 32 || (c >= 127 && c < 160) || c == 44 || c == 92 || c == 123 || c == 125 ||
          (c >= 0x200b && c <= 0x200f) || (c >= 0x2028 && c <= 0x202e) ||
          (c >= 0x2066 && c <= 0x2069) || (c >= 0xd800 && c <= 0xdfff) || c == 0xfeff) return {};
      if (c < 128) text += static_cast<char>(c);
      else {
        if (c >= 2048) {
          text += static_cast<char>(0xe0 | (c >> 12));
          text += static_cast<char>(0x80 | ((c >> 6) & 63));
        } else text += static_cast<char>(0xc0 | (c >> 6));
        text += static_cast<char>(0x80 | (c & 63));
      }
    }
    if (text.empty() || text.front() == 32 || text.front() == 64 || text.back() == 32) continue;
    if (family.empty() || name.language_id == 0x409) family = text;
    if (name.language_id == 0x409) break;
  }
  if (!found && face->family_name) {
    family = face->family_name;
    for (unsigned char c : family) if (c < 32 || c >= 127 || c == 44 || c == 92 || c == 123 || c == 125) return {};
    if (family.size() > 96 || family.starts_with(" ") || family.starts_with("@") || family.ends_with(" ")) return {};
  }
  return family;
}

inline std::string inspect_face(const std::vector<unsigned char> &bytes) {
  if (bytes.size() < 12 || (memcmp(bytes.data(), "\0\1\0\0", 4) && memcmp(bytes.data(), "OTTO", 4))) return {};
  FT_Library ft = nullptr;
  if (FT_Init_FreeType(&ft)) return {};
  FT_Face face = nullptr;
  std::string name;
  if (!FT_New_Memory_Face(ft, bytes.data(), bytes.size(), 0, &face)) {
    FT_UInt glyph = 0;
    if (FT_IS_SFNT(face) && FT_IS_SCALABLE(face) && face->num_faces == 1 &&
        !FT_Select_Charmap(face, FT_ENCODING_UNICODE)) {
      FT_Get_First_Char(face, &glyph);
      if (glyph && !FT_Load_Glyph(face, glyph, FT_LOAD_NO_SCALE | FT_LOAD_NO_HINTING)) name = family_name(face);
    }
    FT_Done_Face(face);
  }
  FT_Done_FreeType(ft);
  return name;
}

struct Copy { int slot; std::string name; std::string path; size_t size; };

struct Store {
  // Anchor all operations to the opened private directory, including after a
  // path replacement. Only slot numbers generated here are used as leaf names.
  File folder{-1};
  std::string dir;
  std::vector<Copy> copies;

  static std::string leaf(int slot) { return "face-" + std::to_string(slot) + ".sfnt"; }

  bool read_slot(int slot, size_t limit, std::vector<unsigned char> &bytes) const {
    File input(openat(folder.fd, leaf(slot).c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK));
    return read_bytes(input.fd, std::min(single, limit), bytes);
  }

  bool remove(int slot) {
    auto it = std::find_if(copies.begin(), copies.end(), [slot](const auto &copy) { return copy.slot == slot; });
    if (it == copies.end() || (unlinkat(folder.fd, leaf(slot).c_str(), 0) && errno != ENOENT)) return false;
    copies.erase(it);
    return true;
  }

  bool open_dir(const std::string &base) {
    if (base.empty() || base.front() != '/' || base.find("/../") != std::string::npos || !base.ends_with("/files")) return false;
    std::string next = base + "/subtitle-fonts";
    if (!dir.empty()) return dir == next;
    if (mkdir(next.c_str(), 0700) && errno != EEXIST) return false;
    struct stat st {};
    folder.fd = open(next.c_str(), O_RDONLY | O_CLOEXEC | O_DIRECTORY | O_NOFOLLOW);
    if (folder.fd < 0) return false;
    dir = next;
    unlinkat(folder.fd, ".pending", 0);
    size_t remaining = quota;
    std::vector<unsigned char> bytes;
    for (int i = 0; i < slots; ++i) {
      auto file = leaf(i);
      if (fstatat(folder.fd, file.c_str(), &st, AT_SYMLINK_NOFOLLOW) || !S_ISREG(st.st_mode)) continue;
      std::string name;
      if (read_slot(i, remaining, bytes)) name = inspect_face(bytes);
      size_t size = std::min(quota, static_cast<size_t>(st.st_size));
      copies.push_back({i, name, dir + "/" + file, size});
      remaining -= std::min(remaining, size);
    }
    return true;
  }

  bool save(const std::vector<unsigned char> &bytes, const std::string &name) {
    int slot = 0;
    struct stat st {};
    while (slot < slots && !fstatat(folder.fd, leaf(slot).c_str(), &st, AT_SYMLINK_NOFOLLOW)) ++slot;
    if (slot == slots || errno != ENOENT) return false;
    const char *tmp = ".pending";
    File out(openat(folder.fd, tmp, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600));
    if (out.fd < 0) return false;
    size_t done = 0;
    while (done < bytes.size()) {
      ssize_t wrote = write(out.fd, bytes.data() + done, bytes.size() - done);
      if (wrote < 0 && errno == EINTR) continue;
      if (wrote <= 0) break;
      done += wrote;
    }
    auto target = leaf(slot);
    if (done != bytes.size() || fsync(out.fd) || renameat(folder.fd, tmp, folder.fd, target.c_str())) {
      unlinkat(folder.fd, tmp, 0);
      return false;
    }
    copies.push_back({slot, name, dir + "/" + target, bytes.size()});
    return true;
  }
};
} // namespace font_store
