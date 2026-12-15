#include "cli_common.hpp"

#include "reed/hud.hpp"

#include <algorithm>
#include <cerrno>
#include <climits>
#include <cstdio>
#include <cstdlib>
#include <csignal>
#include <fstream>
#include <iostream>
#include <iterator>

// The one definition of g_running. See the note in cli_common.hpp: a second
// one would be silent.
std::atomic<bool> g_running{true};

void signal_handler(int sig) {
  if (sig == SIGTERM || sig == SIGINT) {
    g_running = false;
  }
}

static void refuse_to_overwrite(const std::string& path, reed::LoadStatus why) {
  std::cerr << "Refusing to continue: " << path
            << (why == reed::LoadStatus::Malformed
                    ? " exists but does not parse.\n"
                    : " exists but could not be read.\n")
            << "  Saving now would overwrite it with defaults. Fix or delete "
               "the file first.\n";
}

std::optional<reed::DisplayState> load_state_for_update() {
  reed::LoadStatus status = reed::LoadStatus::Ok;
  auto state = reed::ConfigManager::load_state(&status);
  if (state) return state;
  if (status == reed::LoadStatus::Missing) return reed::DisplayState{};
  refuse_to_overwrite(reed::ConfigManager::get_state_path(), status);
  return std::nullopt;
}

std::optional<reed::Config> load_config_for_update() {
  reed::LoadStatus status = reed::LoadStatus::Ok;
  auto config = reed::ConfigManager::load_config(&status);
  if (config) return config;
  if (status == reed::LoadStatus::Missing) return reed::Config{};
  refuse_to_overwrite(reed::ConfigManager::get_config_path(), status);
  return std::nullopt;
}

bool parse_int(const std::string& in, int* out) {
  if (in.empty()) return false;
  errno = 0;
  char* end = nullptr;
  const long v = std::strtol(in.c_str(), &end, 10);
  // Reject trailing junk ("50abc"), leading junk ("abc" -> end == start),
  // overflow, and anything outside int.
  if (end == in.c_str() || *end != '\0') return false;
  if (errno == ERANGE || v < INT_MIN || v > INT_MAX) return false;
  *out = static_cast<int>(v);
  return true;
}

bool save_state_or_report(const reed::DisplayState& state) {
  if (reed::ConfigManager::save_state(state)) return true;
  std::cerr << "Failed to write " << reed::ConfigManager::get_state_path()
            << "\n"
               "  The setting was NOT saved, so nothing will re-apply it.\n";
  return false;
}

bool daemon_holds_port(const std::string& port) {
  // Every holder, not the first one found. adb's fork-server keeps the CDC
  // device open alongside the daemon, and /proc is walked in whatever order
  // readdir gives -- so asking for a single holder made this answer depend on
  // directory order, and a command would defer or fail arbitrarily between
  // runs on an unchanged system.
  for (const auto& holder :
       reed::find_port_holders(port.empty() ? "/dev/ttyACM0" : port)) {
    if (holder.comm.find("reed-tpse") == std::string::npos) continue;

    // The name alone is not enough: any reed-tpse invocation could be holding
    // the port, and only a daemon will apply a saved state. Telling the user
    // "the daemon will do it" otherwise is a lie that looks like success.
    std::ifstream cmdline("/proc/" + std::to_string(holder.pid) + "/cmdline",
                          std::ios::binary);
    if (!cmdline) continue;
    std::string argv((std::istreambuf_iterator<char>(cmdline)),
                     std::istreambuf_iterator<char>());
    std::replace(argv.begin(), argv.end(), '\0', ' ');
    if (argv.find(" daemon ") != std::string::npos) return true;
  }
  return false;
}

int defer_to_daemon(const std::string& what) {
  std::cout << what << " saved. The daemon holds the port and applies it "
                       "within a second.\n";
  return 0;
}
