#include "reed/apps.hpp"

#include <dirent.h>
#include <unistd.h>

#include <algorithm>
#include <cctype>
#include <fstream>
#include <iterator>
#include <string>

#include "reed/media.hpp"

namespace reed::apps {

namespace {

std::string lower(std::string s) {
  std::transform(s.begin(), s.end(), s.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return s;
}

bool all_digits(const char* s) {
  if (!*s) return false;
  for (; *s; ++s) {
    if (!std::isdigit(static_cast<unsigned char>(*s))) return false;
  }
  return true;
}

}  // namespace

std::string program_of(const std::vector<std::string>& argv) {
  if (argv.empty()) return {};
  const std::string& a0 = argv[0];
  const size_t slash = a0.find_last_of('/');
  const std::string base = lower(slash == std::string::npos ? a0 : a0.substr(slash + 1));
  if (base.rfind("wine", 0) == 0 && argv.size() > 1) return a0 + " " + argv[1];
  return a0;
}

std::vector<std::string> scan_programs() {
  std::vector<std::string> out;
  DIR* proc = opendir("/proc");
  if (!proc) return out;
  const std::string self = std::to_string(getpid());
  while (const dirent* e = readdir(proc)) {
    if (!all_digits(e->d_name) || self == e->d_name) continue;
    std::ifstream f(std::string("/proc/") + e->d_name + "/cmdline",
                    std::ios::binary);
    if (!f) continue;
    std::string raw((std::istreambuf_iterator<char>(f)),
                    std::istreambuf_iterator<char>());
    // Arguments are NUL-separated, with a trailing NUL. Only the first two
    // are ever needed.
    std::vector<std::string> argv;
    size_t start = 0;
    while (start < raw.size() && argv.size() < 2) {
      const size_t nul = raw.find('\0', start);
      const size_t end = nul == std::string::npos ? raw.size() : nul;
      argv.push_back(raw.substr(start, end - start));
      start = end + 1;
    }
    std::string prog = program_of(argv);
    if (prog.empty()) continue;  // kernel thread, or a zombie
    out.push_back(std::move(prog));
  }
  closedir(proc);
  return out;
}

std::optional<size_t> matching_rule(const std::vector<AppRule>& rules,
                                    const std::vector<std::string>& programs) {
  std::vector<std::string> lowered;
  lowered.reserve(programs.size());
  for (const auto& c : programs) lowered.push_back(lower(c));
  for (size_t i = 0; i < rules.size(); ++i) {
    // An empty pattern is a substring of everything. The loader already drops
    // such rules; refusing here too keeps the function safe on its own.
    if (rules[i].match.empty() || rules[i].media.empty()) continue;
    const std::string needle = lower(rules[i].match);
    for (const auto& c : lowered) {
      if (c.find(needle) != std::string::npos) return i;
    }
  }
  return std::nullopt;
}

std::optional<std::string> match(const std::vector<AppRule>& rules,
                                 const std::vector<std::string>& programs) {
  if (auto i = matching_rule(rules, programs)) {
    return Media::device_name(rules[*i].media);
  }
  return std::nullopt;
}

}  // namespace reed::apps
