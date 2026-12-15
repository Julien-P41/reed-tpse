#pragma once

// Everything that crosses a CLI translation-unit boundary.
//
// Deliberately small and deliberately the only such header: keeping the whole
// shared surface in one place is what makes it auditable at a glance. An
// earlier attempt at this split moved the daemon out first and missed helpers
// it depended on, which is the failure this file exists to prevent.
//
// Command prototypes live in cli_commands.hpp instead -- that is main()'s
// view of the world, and it has no business here.

#include <atomic>
#include <optional>
#include <string>
#include <vector>

#include "reed/config.hpp"
#include "reed/device.hpp"
#include "reed/sysinfo.hpp"

// Cleared by SIGINT/SIGTERM. DECLARATION only -- the single definition lives
// in cli_common.cpp. Spelling this `static` in a header would give every
// translation unit its own object: it would compile, link and run, and the
// daemon would simply never notice the signal that stops it.
extern std::atomic<bool> g_running;
void signal_handler(int sig);

// Load the state a command is about to modify and save back. Returns nullopt
// after printing a diagnostic when the file exists but cannot be parsed --
// saving over it would persist defaults across everything it held.
std::optional<reed::DisplayState> load_state_for_update();

// The same guard for config.json. That one is the file people edit by hand, so
// a stray comma is likelier there and what it holds is harder to recreate.
std::optional<reed::Config> load_config_for_update();

// Strict integer parse: the whole string, or nothing.
//
// std::atoi returns 0 for "abc" and 0 for "0", with no way to tell them apart,
// and every numeric flag in this CLI went through it. `brightness abc` passed
// the 0-100 range check and turned the panel off.
bool parse_int(const std::string& in, int* out);

// Save it, or say why not. Returns false when the caller should give up.
//
// Most callers used to discard save_state()'s result and print success
// regardless -- and several then went on to say "the daemon will apply it
// within a second", which is a promise about a file that may never have been
// written. The disk being full or the state directory being unwritable is
// exactly when a user needs to be told.
bool save_state_or_report(const reed::DisplayState& state);

// Is the port held by a running daemon, as opposed to something else that
// merely has it open? Only a daemon will apply a saved state, so only a daemon
// justifies telling the user their change will be applied.
bool daemon_holds_port(const std::string& port);

// The daemon holds the port exclusively and re-applies whenever the state file
// changes, so a command whose effect is stored in that file can simply save and
// let the daemon push it. Failing instead -- which is what every one of these
// used to do -- refuses a change the daemon is about to make anyway.
//
// Transient commands are the exception: they have nothing to save and still
// need the port for themselves. `power` and `rotate` are events, `raw` is
// arbitrary, `status` and `info` are reads.
int defer_to_daemon(const std::string& what);

// A named LCD-fan tier: the vendor pairs a fixed duty with a specific curve,
// so a tier is the pair rather than just a percentage. Shared because the
// daemon re-applies the saved tier on every connect, and looks it up by the
// wire name stored in the state file.
struct FanTier {
  const char* alias;
  const char* wire;
  int duty;
  reed::FanCurve curve;
};
const FanTier* lookup_fan_tier(const std::string& in);
