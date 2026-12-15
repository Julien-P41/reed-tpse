// The telemetry overlay.
//
// The helpers below keep internal linkage: the label vocabulary and the
// host-side availability checks are this command's business alone. They were
// in an anonymous namespace in the old single-file CLI and stay in one here,
// which is what stops the label table becoming a second source of truth
// alongside the firmware's.

#include "cli_common.hpp"
#include "cli_commands.hpp"
#include "reed/wire.hpp"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

#include "reed/adb.hpp"
#include "reed/hud.hpp"
#include "reed/device.hpp"
#include "reed/mapping.hpp"
#include "reed/sysinfo.hpp"

namespace {

// Colours are handled as bare hex -- `00FF00`, no `#`.
//
// `--color #00FF00` is a trap: unquoted, every common shell treats `#` as the
// start of a comment and drops it and everything after, so the flag arrives
// empty and the value is silently lost. Dropping the `#` from the CLI, the
// config file and every printed value removes the trap rather than warning
// about it. A `#` is still accepted on input, and added back when the value
// goes on the wire -- the device wants `#RRGGBB`.
std::string normalise_hex_colour(const std::string& in) {
  return (!in.empty() && in[0] == '#') ? in.substr(1) : in;
}

// Firmware-defined label set, from the one table in reed/hud.hpp. Anything
// outside it is rejected with a clear error so typos do not silently produce a
// dead overlay slot.
//
// The date label is "Date&Time" -- unspaced. The spaced "Date & Time" is the
// vendor app's *UI* string (it sits in the renderer i18n next to the French
// "Date et heure"); the unspaced form is what the vendor's main process puts on
// the wire. Verified on firmware V1.0.11: "Date&Time" renders the clock,
// "Date & Time" is silently dropped while the other metrics in the same request
// still render.
bool is_known_hud_label(const std::string& label) {
  return reed::find_hud_metric(label) != nullptr;
}

// Why a metric is missing, so the warning is actionable rather than a shrug.
std::string metric_hint(const std::string& label) {
  if (label == "CPU Power")
    return "RAPL energy_uj is root-only on kernels >= 5.10; the daemon runs "
           "unprivileged";
  if (label == "CPU Voltage" || label == "Motherboard Temperature")
    return "needs a super-I/O sensor -- try `sudo modprobe nct6775`";
  if (label == "Memory Temperature")
    return "needs a DIMM sensor (jc42/spd5118); most desktop boards have none";
  if (label == "Hard Disk Temperature")
    return "needs an nvme hwmon or `sudo modprobe drivetemp` for SATA";
  if (label == "Memory Frequency")
    return "DIMM speed needs an SPD/DMI read, which requires root";
  return "no data source on this system";
}

// Whether this machine can actually source a label. Date&Time is always fine
// (device clock); everything else must have a real reading behind it, or the
// overlay burns one of three slots rendering a permanent 0.
//
// The table answers this: a metric with no reader at all has no host value to
// miss, and one whose reader returns nullopt has no sensor on this machine.
bool metric_available(const std::string& label, const reed::SystemMetrics& m) {
  const reed::HudMetric* metric = reed::find_hud_metric(label);
  if (!metric || !metric->read) return true;
  return metric->read(m).has_value();
}

std::vector<std::string> split_csv(const std::string& s) {
  std::vector<std::string> out;
  std::string token;
  std::istringstream ss(s);
  while (std::getline(ss, token, ',')) {
    size_t start = token.find_first_not_of(" \t\r\n");
    size_t end = token.find_last_not_of(" \t\r\n");
    if (start != std::string::npos) {
      out.push_back(token.substr(start, end - start + 1));
    }
  }
  return out;
}

// Accept the human-readable spelling people will reasonably type (and that
// downstream GUIs already send) but put the firmware's spelling on the wire.
std::string canonical_hud_label(const std::string& label) {
  if (label == "Date & Time" || label == "Date and Time") return "Date&Time";
  return label;
}

// One zone's settings, so both zones print identically and neither can drift
// from the other the way a second hand-written copy would.
void print_hud_zone(const char* title, const reed::HudConfig& h) {
  std::cout << title << ": " << (h.enabled ? "enabled" : "disabled") << "\n";
  std::cout << "  Metrics:";
  if (h.metrics.empty()) std::cout << " (none)";
  for (const auto& m : h.metrics) std::cout << " [" << m << "]";
  std::cout << "\n";
  std::cout << "  Align: " << h.align << "\n";
  std::cout << "  Color: " << h.color << "\n";
  std::cout << "  Badges:";
  if (h.badges.empty()) std::cout << " (none)";
  for (const auto& b : h.badges) std::cout << " [" << b << "]";
  std::cout << "\n";
  std::cout << "  Push interval: " << h.push_interval_sec << "s\n";
  std::cout << "  Temperature unit: " << h.temperature_unit << "\n";
  std::cout << "  CPU: " << (h.cpu_name.empty() ? "(auto)" : h.cpu_name) << "\n";
  std::cout << "  GPU: " << (h.gpu_name.empty() ? "(auto)" : h.gpu_name) << "\n";
}

}  // namespace

int cmd_hud(const std::string& port, const std::vector<std::string>& args,
                   bool verbose) {
  if (args.empty()) {
    std::cerr << "Usage: reed-tpse hud <configure|clear|status> [options]\n";
    return 1;
  }
  const std::string& action = args[0];

  if (action == "status") {
    auto state = reed::ConfigManager::load_state();
    if (!state) {
      std::cout << "No saved display state.\n";
      return 0;
    }
    // Both zones. Reporting only the left one denied that a HUD existed while
    // the state held an enabled right zone -- `hud status` said "disabled" and
    // "(none)" with hud_right carrying GPU Temperature. A status command that
    // can answer "no HUD" while one is configured is worse than no status
    // command.
    const bool split = state->screen_mode == reed::wire::kScreenSplitting;
    print_hud_zone("HUD", state->hud);
    if (state->hud_right) {
      std::cout << "\n";
      print_hud_zone("HUD (right zone)", *state->hud_right);
      if (!split) {
        // src/mapping.cpp reads hud_right only in Screen Splitting, so in any
        // other mode this block is saved state that cannot reach the panel.
        std::cout << "  ⚠ Not shown: screen mode is \"" << state->screen_mode
                  << "\", and the right zone only renders in \""
                  << reed::wire::kScreenSplitting << "\".\n"
                     "    `reed-tpse hud clear` removes it; `display --split "
                     "<l> <r>` makes it visible.\n";
      }
    }
    return 0;
  }

  // Load existing state so we preserve media/brightness/ratio. Guarded: this
  // function writes the whole state back, so a bad read must not silently
  // become a reset.
  auto loaded = load_state_for_update();
  if (!loaded) return 1;
  reed::DisplayState state = *loaded;

  if (action == "clear") {
    // Both zones. A split screen has two overlays, and clearing only the left
    // one left the right still rendering with no way to remove it -- nothing
    // anywhere reset hud_right.
    state.hud = reed::HudConfig{};
    state.hud_right.reset();
    if (!save_state_or_report(state)) return 1;

    if (daemon_holds_port(port)) return defer_to_daemon("HUD cleared");

    // Derived from the saved state, not hand-assembled. Building a
    // ScreenConfig here by hand is what src/mapping.cpp exists to prevent, and
    // this copy had already drifted: it dropped the media filter, and it
    // copied screen_mode without the `split` flag that screen_object actually
    // branches on -- so a split screen got a payload labelled "Screen
    // Splitting" wrapped in the single-zone body.
    //
    // The metrics are cleared above, so the derived config carries none.
    // A preset counts as something on screen. This checked media only, and
    // selecting a preset clears media -- so with a preset showing and no daemon
    // holding the port, the state was saved and the panel kept rendering the
    // metrics until something else reconnected. cmd_filter has the right shape.
    if (!port.empty() && (!state.media.empty() || state.preset)) {
      reed::Device device(port, verbose);
      if (device.connect()) {
        device.handshake();
        device.set_screen_config(reed::screen_config_from(state));
      }
    }
    std::cout << "HUD disabled.\n";
    return 0;
  }

  if (action != "config" && action != "configure") {
    std::cerr << "Unknown hud action: " << action << "\n";
    return 1;
  }

  // Parse hud configure flags from args[1..].
  // --zone is parsed below, so start from the left zone and switch to the
  // right one once we know. Editing the right zone starts from whatever it
  // already had, or from the left zone the first time.
  bool zone_right = false;
  for (size_t probe = 0; probe + 1 < args.size(); ++probe) {
    if (args[probe] == "--zone" && args[probe + 1] == "right") zone_right = true;
  }
  reed::HudConfig h = (zone_right && state.hud_right) ? *state.hud_right
                                                      : state.hud;
  h.enabled = true;
  bool metrics_provided = false;
  // Set by next() when a flag's value is missing; checked at the end of each
  // iteration so the branch finishes without acting on a value it never got.
  bool missing_value = false;

  for (size_t i = 1; i < args.size(); ++i) {
    const std::string& a = args[i];
    // Sets a flag rather than calling std::exit, so this returns 1 like every
    // other error path in the function.
    auto next = [&](const char* flag) -> std::string {
      if (++i >= args.size()) {
        std::cerr << "Missing value for " << flag << "\n";
        if (flag == std::string("--color")) {
          // Overwhelmingly the cause: `--color #00FF00` unquoted, where the
          // shell treats # as a comment and drops the rest of the line.
          std::cerr << "  If you wrote `--color #RRGGBB`, the # started a "
                       "shell comment and\n"
                       "  the value never arrived. Drop the # or quote it: "
                       "--color 00FF00\n";
        }
        missing_value = true;
        return {};
      }
      return args[i];
    };
    if (a == "--zone") {
      const std::string z = next("--zone");
      if (z == "right") {
        zone_right = true;
      } else if (z != "left") {
        std::cerr << "Invalid --zone: " << z << "  (left | right)\n";
        return 1;
      }
    } else if (a == "--metrics") {
      h.metrics = split_csv(next("--metrics"));
      for (auto& m : h.metrics) m = canonical_hud_label(m);
      metrics_provided = true;
    } else if (a == "--align") {
      h.align = next("--align");
    } else if (a == "--color") {
      h.color = normalise_hex_colour(next("--color"));
    } else if (a == "--badges") {
      h.badges.clear();
      for (const auto& tok : split_csv(next("--badges"))) {
        if (tok == "cpu" || tok == "CPU" || tok == "CPU Badge") {
          h.badges.push_back("CPU Badge");
        } else if (tok == "gpu" || tok == "GPU" || tok == "GPU Badge") {
          h.badges.push_back("GPU Badge");
        } else if (tok == "none") {
          h.badges.clear();
          break;
        } else {
          std::cerr << "Unknown badge: " << tok
                    << " (expected cpu, gpu, or none)\n";
          return 1;
        }
      }
    } else if (a == "--interval") {
      const std::string raw = next("--interval");
      if (!parse_int(raw, &h.push_interval_sec) || h.push_interval_sec < 1 ||
          h.push_interval_sec > 3600) {
        // Bounded at both ends here, matching the daemon's own clamp. It only
        // guarded the low end, so `--interval abc` silently became 1 and
        // `--interval 999999` was stored and then quietly corrected at start.
        std::cerr << "--interval must be a whole number of seconds, 1-3600 "
                     "(got \"" << raw << "\")\n";
        return 1;
      }
    } else if (a == "--unit") {
      h.temperature_unit = next("--unit");
    } else if (a == "--cpu-name") {
      h.cpu_name = next("--cpu-name");
    } else if (a == "--gpu-name") {
      h.gpu_name = next("--gpu-name");
    } else {
      std::cerr << "Unknown hud option: " << a << "\n";
      return 1;
    }

    if (missing_value) return 1;
  }

  if (!metrics_provided && h.metrics.empty()) {
    std::cerr << "Specify at least one metric via --metrics\n";
    return 1;
  }

  // Validate labels.
  for (const auto& m : h.metrics) {
    if (!is_known_hud_label(m)) {
      std::cerr << "Unknown metric label: \"" << m << "\"\n";
      std::cerr << "Run `reed-tpse hud configure --help` (or see `reed-tpse -h`) "
                   "for the known label list.\n";
      return 1;
    }
  }
  // Warn about anything this machine cannot source. The firmware allows only
  // three metrics, so a slot that can only ever render 0 is worth flagging
  // loudly rather than letting it look like a device fault later.
  {
    reed::SystemMonitor probe;
    probe.sample();  // primes the CPU-usage and RAPL deltas
    const reed::SystemMetrics sample = probe.sample();
    for (const auto& m : h.metrics) {
      if (metric_available(m, sample)) continue;
      std::cerr << "Warning: \"" << m
                << "\" has no data source on this system -- it will render 0.\n"
                << "         " << metric_hint(m) << "\n";
    }
  }

  if (h.metrics.size() > 3) {
    std::cerr << "Firmware supports at most 3 HUD metrics; got "
              << h.metrics.size() << ".\n";
    return 1;
  }

  // Validate enums.
  auto one_of = [](const std::string& v,
                   std::initializer_list<const char*> opts) {
    for (const char* o : opts)
      if (v == o) return true;
    return false;
  };
  if (h.color.size() != 6 ||
      h.color.find_first_not_of("0123456789abcdefABCDEF") !=
          std::string::npos) {
    std::cerr << "Invalid --color: " << h.color
              << "  (want 6 hex digits, e.g. 00FF00)\n";
    return 1;
  }
  if (!one_of(h.align, {"Left", "Center", "Right"})) {
    std::cerr << "Invalid --align: " << h.align << "\n";
    return 1;
  }
  if (!one_of(h.temperature_unit, {"Celsius", "Fahrenheit"})) {
    std::cerr << "Invalid --unit: " << h.temperature_unit << "\n";
    return 1;
  }

  // Auto-detect CPU/GPU names if not already set.
  if (h.cpu_name.empty()) h.cpu_name = reed::SystemMonitor::detect_cpu_name();
  if (h.gpu_name.empty()) h.gpu_name = reed::SystemMonitor::detect_gpu_name();

  if (zone_right) {
    state.hud_right = h;
  } else {
    state.hud = h;
  }
  if (!save_state_or_report(state)) return 1;

  // The right zone only exists on a split screen: src/mapping.cpp reads
  // hud_right under `screen_mode == "Screen Splitting"` and nowhere else. This
  // used to save it and report "applies within a second" regardless, so a
  // right-zone HUD configured in Full Screen was accepted, never rendered, and
  // then denied by `hud status`. Saving it is still right -- configure now,
  // switch to split later -- but saying it applied is not.
  const bool split = state.screen_mode == reed::wire::kScreenSplitting;
  const bool inert = zone_right && !split;
  if (inert) {
    std::cout << "Right-zone HUD saved, but NOT shown: screen mode is \""
              << state.screen_mode << "\".\n"
                 "The right zone renders only in \""
              << reed::wire::kScreenSplitting
              << "\" -- use `display --split <left> <right>`.\n";
    return 0;
  }

  // Apply live if we have a device. Non-fatal if not connected — state is
  // saved and the daemon will apply it on next start.
  if (daemon_holds_port(port)) {
    std::cout << "HUD saved. The daemon holds the port and applies it within "
                 "a second.\n";
    return 0;
  }

  // set_overlay carries ONE zone's styling and metrics. Handing it the right
  // zone's config pushed those values as the single overlay, i.e. onto the
  // left. There is no overlay-only frame that addresses one half of a split --
  // only the whole screen config does, and that reloads the video, which the
  // comment below exists to avoid. So the right zone is left to the daemon,
  // which applies it through mapping.cpp correctly.
  if (zone_right) {
    std::cout << "Right-zone HUD saved. It applies when the daemon next "
                 "applies state;\n"
                 "there is no overlay-only frame that addresses one half of a "
                 "split screen.\n";
    return 0;
  }

  if (!port.empty()) {
    reed::Device device(port, verbose);
    if (device.connect() && device.handshake()) {
      device.send_spec(h.cpu_name, h.gpu_name);
      device.set_temperature_unit(h.temperature_unit);

      // `POST preset` carries styling and metrics together and leaves the
      // media alone -- the vendor's own overlay path. Re-sending a whole
      // screen config here used to reload the video on every HUD tweak.
      const reed::DisplaySettings settings =
          settings_from(h, state.filter, state.filter_opacity);
      device.set_overlay(settings, h.enabled ? h.metrics
                                             : std::vector<std::string>{});

      // Prime the overlay with a first sample so the user sees values
      // immediately instead of waiting for the daemon to tick.
      reed::SystemMonitor mon;
      mon.sample();  // first sample primes CPU usage delta
      auto metrics = mon.sample();
      if (reed::telemetry_safe_for_fan(metrics, state.fan_duty.has_value())) {
        device.send_sysinfo(reed::build_sysinfo(h.metrics, metrics));
      } else {
        std::cerr << "Warning: no readable CPU temperature. Nothing is pushed "
                     "while the LCD fan is in\n"
                     "  Smart Mode, so the overlay will not update. "
                     "`reed-tpse fan <tier>` lifts this.\n";
      }
    } else {
      std::cerr << "Warning: could not apply HUD live (device not reachable). "
                   "State saved; daemon will apply on next start.\n";
    }
  }

  std::cout << "HUD configured. Daemon will push updates every "
            << h.push_interval_sec << "s.\n";
  // No "restart the daemon" any more: it watches the state file's mtime and
  // reloads and re-applies within a second of this write. That advice was true
  // once and has not been since.
  std::cout << "  A running daemon picks this up within a second; there is "
               "nothing to restart.\n";
  return 0;
}
