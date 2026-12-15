#pragma once

// The HUD metric vocabulary: one table, four consumers.
//
// These labels are protocol, not presentation. The firmware matches them
// exactly, renders the ones it recognises and silently drops the rest, so a
// typo produces an overlay slot that stays blank with no error anywhere.
//
// The same fifteen-odd strings were written out four times: the CLI's accept
// list, the CLI's label-to-host-value mapping, the library's label-to-PcInfo
// mapping, and the --help text. They agreed, but only by hand, and the file
// holding the accept list claimed in its own header comment that keeping it
// internal "stops the label table becoming a second source of truth" -- with
// three others live in the tree. Adding a metric meant four edits, and missing
// one of them fails silently in the direction this project has been burned by
// most: a command that returns 200 and does nothing.
//
// Everything about a metric now lives on one row: what the firmware calls it,
// where its value goes in the PcInfo blob, how to read it from this host, and
// how to format it.

#include <optional>
#include <string>
#include <vector>

#include "reed/device.hpp"
#include "reed/sysinfo.hpp"

namespace reed {

// How the value is written into PcInfo.
//
// Integer is the default choice, and getting it wrong is expensive: V1.0.11
// parses these fields as ints and rejects the WHOLE blob over one fraction
// ("Expected an int but was 2.6000000000000001 at path $.cpu.load"), which
// freezes the overlay and the CPU temperature the LCD fan runs on. koconnorgit
// found it for the three `load` fields (koconnorgit/reed-tpse 8cb19dd);
// measured here, power is rejected the same way.
//
// Number is for the two voltages alone. In 420 captured KANALI 1.2.1 frames
// they are the only fields that ever carry a fraction.
//
// String is GPU temperature, and is ours rather than the vendor's: those same
// frames carry it as a plain number, despite this comment long saying
// otherwise. The firmware accepts the string, so it has been left alone.
enum class PcInfoType { Number, Integer, String };

struct HudMetric {
  const char* label;  // exact firmware string

  // Where the value lands in the PcInfo blob. `pc_object` is null for a metric
  // the host does not supply -- Date&Time is drawn from the device's own clock.
  const char* pc_object;
  const char* pc_field;
  PcInfoType pc_type;

  // Host-side presentation.
  const char* unit;
  int precision;

  // Read it from this machine. Null for a metric with no host value at all;
  // nullopt for one this particular machine cannot source, which is the
  // difference between "no sensor here" and "genuinely zero" that the CLI
  // warns about rather than sending a silent 0.
  std::optional<double> (*read)(const SystemMetrics&);
};

// Every metric the firmware knows, in the order --help lists them.
//
// Thirteen, checked against the string table of HomeUI.apk as pulled from the
// cooler. CPU Power, GPU Power and Memory Temperature were accepted here from
// August to December 2026; the app contains no such labels, so choosing one
// spent an overlay slot on nothing. The telemetry has fields for all three,
// which is what made them look real.
const std::vector<HudMetric>& hud_metrics();

// Null when the label is not one the firmware knows.
const HudMetric* find_hud_metric(const std::string& label);

// The telemetry for one push: a value for each of `labels`, and ALWAYS the CPU
// temperature, asked for or not.
//
// That one is not only an overlay value. In Smart Mode it is what the cooler's
// LCD fan follows, and a push without it carries 0 -- so a HUD showing only the
// GPU, or Smart Mode with no HUD at all, held the fan at the bottom of its
// curve however hot the CPU was. The overlay is unaffected: it draws the
// metrics it was configured with, not whatever the blob contains.
std::vector<SysinfoData> build_sysinfo(const std::vector<std::string>& labels,
                                       const SystemMetrics& m);

// Whether pushing this sample is safe for the fan.
//
// A machine with no readable CPU temperature reports 0, and in Smart Mode that
// is an instruction to slow down. Better to send nothing, which leaves the
// device on the last value it was given. With a fixed duty the temperature
// steers nothing, so the overlay can still be fed.
bool telemetry_safe_for_fan(const SystemMetrics& m, bool fan_is_fixed);

}  // namespace reed
