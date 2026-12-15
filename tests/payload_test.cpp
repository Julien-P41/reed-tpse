// Payload builders against captured vendor traffic.
//
//   cmake .. -DREED_BUILD_TESTS=ON && make && ./reed-payload-test
//
// Every JSON literal below was read off the wire from KANALI 1.2.1 driving a
// Panorama 360 ARGB on firmware V1.0.11. These are the payloads this project
// has actually got wrong -- a `fixedMode` that stopped the fan at 0 RPM, an
// invented `Type` key, a filter value sent as "" instead of null, a split zone
// shipped with empty styling. A diff against the vendor is the only check that
// would have caught any of them.
//
// Comparison is structural: both sides are parsed and re-serialised, so key
// order and float formatting do not matter, only content.
#include "reed/device.hpp"
#include "reed/config.hpp"
#include "reed/hud.hpp"
#include "reed/mapping.hpp"
#include "reed/picojson.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <string>
#include <vector>

static int failures = 0;

static std::string normalise(const std::string& json) {
  picojson::value v;
  const std::string err = picojson::parse(v, json);
  if (!err.empty()) return "<unparseable: " + err + ">";
  return v.serialize();
}

static void same(const std::string& what, const std::string& got,
                 const std::string& vendor) {
  const std::string a = normalise(got), b = normalise(vendor);
  const bool ok = a == b;
  std::printf("  %-46s %s\n", what.c_str(), ok ? "ok" : "FAIL");
  if (!ok) {
    ++failures;
    std::cout << "    ours:   " << a << "\n    vendor: " << b << "\n";
  }
}

// The PcInfo blob carries a wall-clock timestamp, which is the one field a
// golden cannot fix. Everything else must match exactly.
static std::string without_timestamp(const std::string& json) {
  picojson::value v;
  if (!picojson::parse(v, json).empty()) return "<unparseable>";
  if (!v.is<picojson::object>()) return "<not an object>";
  picojson::object o = v.get<picojson::object>();
  o.erase("timestamp");
  return picojson::value(o).serialize();
}

static void check(const std::string& what, bool ok) {
  std::printf("  %-46s %s\n", what.c_str(), ok ? "ok" : "FAIL");
  if (!ok) ++failures;
}

int main() {
  const reed::FanCurve low = {{0, 10},  {10, 20}, {30, 30},  {50, 40},
                              {65, 55}, {80, 70}, {90, 100}, {100, 100}};
  const reed::FanCurve mid = {{0, 10},  {10, 20}, {30, 35},  {50, 50},
                              {65, 75}, {80, 80}, {90, 100}, {100, 100}};

  // The one payload here that deliberately differs from the capture. The
  // vendor's curves end [90,100],[100,100] and V1.0.11 stops the fan from the
  // second-to-last point up, so as captured they stop it at 90 degC. These
  // goldens were captured frames until that was known; the shape still is.
  std::puts("fanLCDSet:");
  same("low tier, Fixed Mode", reed::payload::fan("Fixed Mode", low, 40),
       R"({"mode":"Fixed Mode","smartMode":[[0,10],[30,30],[50,40],[65,55],)"
       R"([80,70],[90,100],[130,100],[140,100]],"fixedMode":40})");
  same("mid tier, Smart Mode", reed::payload::fan("Smart Mode", mid, 60),
       R"({"mode":"Smart Mode","smartMode":[[0,10],[30,35],[50,50],[65,75],)"
       R"([80,80],[90,100],[130,100],[140,100]],"fixedMode":60})");
  // The shape that stopped the fan: an array where a number belongs. Building
  // it is impossible through this API -- fixed_duty is an int -- which is the
  // point of the check.
  same("default curve is the vendor's low tier",
       reed::payload::fan("Smart Mode", reed::payload::kDefaultCurve, 40),
       reed::payload::fan("Smart Mode", low, 40));

  std::puts("fan curve -- the top stays in reach:");
  {
    using reed::payload::stops_fan_when_hot;
    using reed::payload::with_reachable_top;

    // What V1.0.11 does with a curve, per koconnorgit's measurements: linear
    // between points, 0% from the second-to-last point up. Written out here so
    // the checks below ask "does the fan run", not "is the array as expected".
    auto firmware_duty = [](const reed::FanCurve& c, double t) -> double {
      if (c.size() < 2 || t >= c[c.size() - 2].first) return 0.0;
      for (size_t i = 0; i + 2 < c.size(); ++i) {
        if (t < c[i].first || t >= c[i + 1].first) continue;
        const double f = (t - c[i].first) / (c[i + 1].first - c[i].first);
        return c[i].second + f * (c[i + 1].second - c[i].second);
      }
      return 0.0;
    };
    check("the model reproduces the fault: vendor curve, 89 runs, 90 stops",
          firmware_duty(low, 89) > 90 && firmware_duty(low, 90) == 0);

    const reed::FanCurve high = {{0, 10},  {10, 20}, {30, 50}, {40, 70},
                                 {55, 85}, {70, 90}, {90, 100}, {100, 100}};
    const reed::FanCurve full = {{0, 10},   {10, 20},  {30, 70},  {40, 100},
                                 {65, 100}, {80, 100}, {90, 100}, {100, 100}};
    const reed::FanCurve* tiers[] = {&low, &mid, &high, &full};
    bool runs = true, same_duty = true, eight = true;
    for (const reed::FanCurve* tier : tiers) {
      const reed::FanCurve sent = with_reachable_top(*tier);
      eight = eight && sent.size() == 8;
      for (int t = 0; t <= 125; ++t) runs = runs && firmware_duty(sent, t) > 0;
      for (int t = 90; t <= 125; ++t) runs = runs && firmware_duty(sent, t) == 100;
      for (int t = 30; t < 90; ++t) {
        same_duty = same_duty && firmware_duty(sent, t) == firmware_duty(*tier, t);
      }
    }
    check("every tier runs from 0 to 125 degC, at 100% from 90", runs);
    check("no tier changes between 30 and 89 degC", same_duty);
    check("still eight points, as the vendor always sends", eight);
    check("applying it twice changes nothing",
          with_reachable_top(with_reachable_top(low)) == with_reachable_top(low));
    check("an empty curve becomes the default, never an empty array",
          with_reachable_top({}) == with_reachable_top(low));

    int at = 0;
    check("a vendor-shaped --profile is caught, with the temperature",
          stops_fan_when_hot(low, &at) && at == 90);
    check("the curve we send is not", !stops_fan_when_hot(with_reachable_top(low)));
  }

  std::puts("waterBlockScreenId -- custom media:");
  {
    reed::ScreenConfig c;
    c.media = {"a.mp4", "b.mp4"};
    c.play_mode = "Shuffle";
    c.ratio = "2:1";
    c.settings.color = "dcdcdc";  // stored bare; `#` added on the wire
    c.settings.align = "Left";
    c.settings.filter_opacity = 25;
    same("full screen", reed::payload::screen_config(c),
         R"({"id":"Customization","screenMode":"Full Screen",)"
         R"("playMode":"Shuffle","ratio":"2:1","media":["a.mp4","b.mp4"],)"
         R"("settings":{"color":"#dcdcdc","align":"Left",)"
         R"("filter":{"value":null,"opacity":25},"badges":[]},)"
         R"("sysinfoDisplay":[]})");
  }

  std::puts("waterBlockScreenId -- screen splitting:");
  {
    reed::ScreenConfig c;
    c.media = {"left.png", "right.png"};
    c.screen_mode = "Screen Splitting";
    c.split = true;
    c.settings.color = "000000";
    c.settings.align = "Left";
    c.split_settings_right = c.settings;
    // Two zones as parallel arrays, and no `ratio` -- the split layout fixes
    // its own geometry.
    same("two zones", reed::payload::screen_config(c),
         R"({"id":"Customization","screenMode":"Screen Splitting",)"
         R"("playMode":"Single","media":["left.png","right.png"],)"
         R"("settings":[{"color":"#000000","align":"Left",)"
         R"("filter":{"value":null,"opacity":100},"badges":[]},)"
         R"({"color":"#000000","align":"Left",)"
         R"("filter":{"value":null,"opacity":100},"badges":[]}],)"
         R"("sysinfoDisplay":[[],[]]})");
  }

  std::puts("waterBlockScreenId -- preset:");
  {
    reed::DisplaySettings s;
    s.color = "000000";
    s.align = "Left";
    s.filter = "Rain";
    s.filter_opacity = 50;
    same("id carries settings and metrics",
         reed::payload::preset("Pre-set 12: Cyber Bunker", s, {}),
         R"({"id":"Pre-set 12: Cyber Bunker",)"
         R"("settings":{"color":"#000000","align":"Left",)"
         R"("filter":{"value":"Rain","opacity":50},"badges":[]},)"
         R"("sysinfoDisplay":[]})");
  }

  std::puts("preset -- the overlay command:");
  {
    reed::DisplaySettings s;
    s.color = "dcdcdc";
    s.align = "Left";
    s.filter_opacity = 50;
    s.badges = {"CPU Badge", "GPU Badge"};
    same("styling and metrics together",
         reed::payload::overlay(
             s, {"CPU Temperature", "GPU Temperature", "Memory Frequency"}),
         R"({"settings":{"color":"#dcdcdc","align":"Left",)"
         R"("filter":{"value":null,"opacity":50},)"
         R"("badges":["CPU Badge","GPU Badge"]},)"
         R"("sysinfoDisplay":["CPU Temperature","GPU Temperature",)"
         R"("Memory Frequency"]})");
  }

  std::puts("config -- the post-connect frame:");
  {
    reed::ScreenConfig screen;
    screen.media = {"a.mp4"};
    screen.play_mode = "Shuffle";
    screen.settings.color = "dcdcdc";
    screen.settings.align = "Left";
    screen.settings.filter_opacity = 25;

    reed::FullConfig full;
    full.brightness = 100;
    full.fan_curve = low;
    full.fan_fixed = 40;
    // (the golden below assigns the curve explicitly; the default is checked
    //  separately, further down)
    full.cpu_name = "CPU";
    full.gpu_name = "GPU";
    same("no rotate when unset", reed::payload::full_config(full, screen),
         R"({"temperature":"Celsius","waterBlockScreen":{"enable":true,)"
         R"("displayInSleep":false,"brightness":100,)"
         R"("id":{"id":"Customization","screenMode":"Full Screen",)"
         R"("playMode":"Shuffle","ratio":"2:1","media":["a.mp4"],)"
         R"("settings":{"color":"#dcdcdc","align":"Left",)"
         R"("filter":{"value":null,"opacity":25},"badges":[]},)"
         R"("sysinfoDisplay":[]},)"
         R"("fanLCD":{"mode":"Smart Mode","smartMode":[[0,10],[30,30],[50,40],)"
         R"([65,55],[80,70],[90,100],[130,100],[140,100]],"fixedMode":40}},)"
         R"("spec":{"cpu":"CPU","gpu":"GPU"}})");

    // Rotation is applied at the device's next start and cannot be read back,
    // so an unset value must never appear in the frame.
    full.rotate = 270;
    const std::string with_rotate = reed::payload::full_config(full, screen);
    const bool present = with_rotate.find("\"rotate\":270") != std::string::npos;
    std::printf("  %-46s %s\n", "rotate appears only when set",
                present ? "ok" : "FAIL");
    if (!present) ++failures;
  }

  // An untouched install never sets a fan curve -- the daemon fills it only
  // when a tier has been configured -- so the default is what most `config`
  // frames actually carry. It must be the vendor's, not an empty array: no
  // captured vendor frame has ever carried an empty smartMode, and this is
  // the field that stopped the fan dead once already.
  std::puts("config -- an unconfigured fan still gets the vendor curve:");
  {
    reed::ScreenConfig screen;
    screen.media = {"a.mp4"};
    reed::FullConfig untouched;  // nothing assigned
    const std::string frame = reed::payload::full_config(untouched, screen);
    check("smartMode is not empty",
          frame.find("\"smartMode\":[]") == std::string::npos);
    check("smartMode is the vendor's curve with its top out of reach",
          frame.find("[[0,10],[30,30],[50,40],[65,55],[80,70],[90,100],"
                     "[130,100],[140,100]]") != std::string::npos);
  }

  // The mapping from saved state to a payload. This is where the bugs that
  // reached the panel actually came from -- the serialisers above were never
  // the problem. Covered end to end: state in, wire bytes out.
  std::puts("saved state -> payload:");
  {
    reed::DisplayState st;
    st.media = {"clip.mp4"};
    st.brightness = 40;
    st.filter = "Smoke";
    st.filter_opacity = 60;
    st.hud.enabled = true;
    st.hud.metrics = {"CPU Temperature"};
    st.hud.align = "Right";
    st.hud.color = "00FF00";
    same("full screen with a HUD and a filter",
         reed::payload::screen_config(reed::screen_config_from(st)),
         R"({"id":"Customization","screenMode":"Full Screen",)"
         R"("playMode":"Single","ratio":"2:1","media":["clip.mp4"],)"
         R"("settings":{"color":"#00FF00","align":"Right",)"
         R"("filter":{"value":"Smoke","opacity":60},"badges":[]},)"
         R"("sysinfoDisplay":["CPU Temperature"]})");

    // The filter belongs to the media, so it survives the HUD being off --
    // while the metrics do not.
    st.hud.enabled = false;
    const reed::ScreenConfig no_hud = reed::screen_config_from(st);
    check("filter survives a disabled HUD", no_hud.settings.filter == "Smoke");
    check("metrics dropped with the HUD", no_hud.sysinfo_display.empty());
  }

  std::puts("saved state -> split payload:");
  {
    reed::DisplayState st;
    st.media = {"left.png", "right.png"};
    st.screen_mode = "Screen Splitting";
    st.hud.enabled = true;
    st.hud.metrics = {"CPU Temperature"};
    st.hud.color = "00FF00";
    st.hud.align = "Left";

    // No right-zone config: the right zone mirrors the left.
    reed::ScreenConfig mirrored = reed::screen_config_from(st);
    check("split detected from the saved mode", mirrored.split);
    check("right zone mirrors the left",
          mirrored.split_settings_right.color == "00FF00" &&
              mirrored.split_settings_right.align == "Left");

    // With one, the zones diverge. This is the case that shipped a blank zone
    // when the mapping existed as copies: one copy assigned the right zone
    // before its source was populated.
    reed::HudConfig right;
    right.enabled = true;
    right.metrics = {"GPU Temperature"};
    right.color = "FF0000";
    right.align = "Right";
    st.hud_right = right;
    const reed::ScreenConfig split = reed::screen_config_from(st);
    check("right zone takes its own colour",
          split.split_settings_right.color == "FF0000");
    check("right zone takes its own metrics",
          split.split_sysinfo_right == std::vector<std::string>{"GPU Temperature"});
    check("left zone unaffected", split.settings.color == "00FF00");
  }

  // The same hud_right, with the screen NOT split. src/mapping.cpp reads
  // hud_right only under Screen Splitting, so this must not reach the payload
  // at all -- and nothing asserted that, which is how a Full-Screen state with
  // hud_right enabled sat on this machine rendering nothing while `hud status`
  // reported no HUD. Asserting the mapping's silence is the point: the CLI now
  // warns about this case, and the warning is only correct if the mapping
  // really does ignore it.
  std::puts("right-zone HUD outside a split screen:");
  {
    reed::DisplayState st;
    st.media = {"clip.mp4"};
    st.screen_mode = "Full Screen";
    st.hud.enabled = false;
    reed::HudConfig right;
    right.enabled = true;
    right.metrics = {"GPU Temperature"};
    right.color = "FF0000";
    st.hud_right = right;

    const reed::ScreenConfig cfg = reed::screen_config_from(st);
    check("not a split payload", !cfg.split);
    check("right zone contributes no metrics", cfg.split_sysinfo_right.empty());
    check("left zone still has none", cfg.sysinfo_display.empty());

    // And the colour must not leak either -- the bug would be just as real if
    // the right zone's styling reached the single-zone settings.
    check("right zone colour does not leak into settings",
          cfg.settings.color != "FF0000");

    // Byte level, because an empty vector in the struct could still serialise
    // a key the firmware acts on.
    const std::string frame = reed::payload::screen_config(cfg);
    check("no GPU Temperature anywhere in the frame",
          frame.find("GPU Temperature") == std::string::npos);
  }

  // The seam between the two files above: everything else here builds a
  // DisplayState in memory, and config_test round-trips a DisplayState without
  // ever turning one into a payload. Between them, a field could be dropped
  // from persistence entirely and both suites would stay green -- which is
  // exactly the "panel is wrong but the logs look right" failure this project
  // keeps hitting. Save, load, map, serialise, and compare the bytes.
  std::puts("state file -> payload, through the real save/load:");
  {
    const std::filesystem::path tmp =
        std::filesystem::temp_directory_path() / "reed-payload-seam";
    std::filesystem::remove_all(tmp);
    std::filesystem::create_directories(tmp);
    ::setenv("XDG_STATE_HOME", tmp.c_str(), 1);

    reed::DisplayState st;
    st.media = {"left.png", "right.png"};
    st.screen_mode = "Screen Splitting";
    st.filter = "Rain";
    st.filter_opacity = 45;
    st.screen_on = false;
    st.hud.enabled = true;
    st.hud.metrics = {"CPU Temperature"};
    st.hud.color = "00FF00";
    st.hud.align = "Left";
    reed::HudConfig right;
    right.enabled = true;
    right.metrics = {"GPU Temperature"};
    right.color = "FF0000";
    right.align = "Right";
    st.hud_right = right;

    check("save_state succeeds", reed::ConfigManager::save_state(st));
    auto loaded = reed::ConfigManager::load_state();
    check("load_state returns a value", loaded.has_value());
    if (loaded) {
      // Everything below travels: media, the split mode, both overlays and
      // the filter. A field lost in save_state or load_state shows up here as
      // the user-visible symptom -- the right zone reverting to a copy of the
      // left, or the filter coming back null.
      same("payload survives the round trip",
           reed::payload::screen_config(reed::screen_config_from(*loaded)),
           R"({"id":"Customization","screenMode":"Screen Splitting",)"
           R"("playMode":"Single","media":["left.png","right.png"],)"
           R"("settings":[{"color":"#00FF00","align":"Left",)"
           R"("filter":{"value":"Rain","opacity":45},"badges":[]},)"
           R"({"color":"#FF0000","align":"Right",)"
           R"("filter":{"value":"Rain","opacity":45},"badges":[]}],)"
           R"("sysinfoDisplay":[["CPU Temperature"],["GPU Temperature"]]})");
      check("screen_on survives",
            loaded->screen_on.has_value() && *loaded->screen_on == false);
    }
    std::filesystem::remove_all(tmp);
  }

  // What `hud clear` must produce. It used to hand-assemble this, and the copy
  // had drifted twice over: it dropped the media filter, and it set the split
  // screen_mode without the flag screen_object branches on -- yielding a
  // payload labelled "Screen Splitting" in the single-zone body.
  std::puts("hud clear -> payload:");
  {
    reed::DisplayState st;
    st.media = {"left.png", "right.png"};
    st.screen_mode = "Screen Splitting";
    st.filter = "Rain";
    st.filter_opacity = 45;
    st.hud.enabled = true;
    st.hud.metrics = {"CPU Temperature"};
    reed::HudConfig right;
    right.enabled = true;
    right.metrics = {"GPU Temperature"};
    st.hud_right = right;

    // Exactly what the command does to the state before deriving the payload.
    st.hud = reed::HudConfig{};
    st.hud_right.reset();

    const reed::ScreenConfig cfg = reed::screen_config_from(st);
    check("filter survives the clear", cfg.settings.filter == "Rain");
    check("still a split payload", cfg.split);
    check("left zone has no metrics", cfg.sysinfo_display.empty());
    check("right zone has no metrics", cfg.split_sysinfo_right.empty());

    const std::string frame = reed::payload::screen_config(cfg);
    check("two settings blocks, not one",
          frame.find("\"settings\":[{") != std::string::npos);
    check("both metric lists empty",
          frame.find("\"sysinfoDisplay\":[[],[]]") != std::string::npos);
  }

  // A saved preset must produce the vendor's preset frame, not "Customization"
  // with the media blanked. Selecting a preset clears the saved media, so the
  // custom form would tell the device to show media that is not there.
  std::puts("saved preset -> payload:");
  {
    reed::DisplayState st;
    st.preset = "Cyber Bunker";
    st.media.clear();
    st.hud.enabled = true;
    st.hud.metrics = {"CPU Temperature"};
    st.hud.color = "000000";
    st.hud.align = "Left";

    const std::string frame =
        reed::payload::screen_config(reed::screen_config_from(st));
    same("preset frame, vendor shape", frame,
         R"({"id":"Pre-set 1: Cyber Bunker",)"
         R"("settings":{"color":"#000000","align":"Left",)"
         R"("filter":{"value":null,"opacity":100},"badges":[]},)"
         R"("sysinfoDisplay":["CPU Temperature"]})");
    check("no empty media list", frame.find("\"media\"") == std::string::npos);
    check("no screenMode", frame.find("screenMode") == std::string::npos);
  }


  // ---- PcInfo: the telemetry blob, pushed every few seconds ----
  //
  // Untested until now, which mattered because the label-to-field mapping was
  // rewritten from a hand-written if/else chain into a table. A refactor of the
  // one payload nothing checked.
  //
  // The expected JSON below was captured from the implementation as it stood
  // BEFORE that rewrite, and is written out here rather than derived from
  // reed/hud.hpp. That independence is the whole point: a golden built from the
  // same table as the code would agree with a corrupted table, exactly as
  // wire.hpp says of the string constants. Regenerating this from the current
  // code to make a failing test pass would destroy its value.
  //
  // Edited by hand since, in two places. The loads 12.3 and 47.9 are now whole:
  // the old capture had recorded a bug, the firmware parses them as ints and
  // drops the whole blob over a fraction. And CPU Power, GPU Power and Memory
  // Temperature now contribute nothing: the cooler has no such labels, so they
  // left the table. They stay in the samples as three more unknown ones.
  {
    reed::Device dev("/dev/null", false);  // the constructor opens nothing

    struct Sample {
      const char* label;
      const char* value;
    };
    // Every label the firmware knows, plus Date&Time (drawn from the device's
    // own clock, so it contributes nothing) and one label that does not exist.
    const Sample samples[] = {
        {"CPU Temperature", "61"},        {"CPU Frequency", "4212"},
        {"CPU Usage", "12.3"},            {"CPU Voltage", "1.234"},
        {"CPU Power", "45.7"},            {"GPU Temperature", "53"},
        {"GPU Frequency", "2100"},        {"GPU Usage", "33"},
        {"GPU Voltage", "0.988"},         {"GPU Power", "210.4"},
        {"Motherboard Temperature", "36"},{"Memory Frequency", "6000"},
        {"Memory Utilization", "47.9"},   {"Memory Temperature", "41"},
        {"Hard Disk Temperature", "40"},  {"Date&Time", "0"},
        {"Not A Real Label", "999"},
    };
    std::vector<reed::SysinfoData> data;
    for (const auto& sample : samples) {
      reed::SysinfoData d;
      d.label = sample.label;
      d.value = sample.value;
      d.unit = "x";
      data.push_back(d);
    }

    reed::NetworkMetrics net;
    net.download_kbps = 902.61;  // rounded at the wire; the vendor sends ints
    net.upload_kbps = 37.4;

    const std::string body = dev.sysinfo_body(data, net);

    same("PcInfo blob matches the pre-refactor capture",
         without_timestamp(body),
         R"({"cpu":{"fanAverage":0,"load":12,"power":0,"speedAverage")"
         R"(:4212,"temperature":61,"voltage":1.234},)"
         R"("disk":{"activity":0,"load":0,"readSpeed":0,"temperature":40,")"
         R"(total":0,"used":0,"writeSpeed":0},)"
         R"("fans":[],"gpu":{"fan":0,"load":33,"power":0,"speed":2100,)"
         R"("temperature":"53","voltage":0.988},)"
         R"("memory":{"load":48,"speed":6000,"temperature":0,"total":0,)"
         R"("used":0},)"
         R"("motherboard":{"temperature":36},)"
         R"("network":{"download":903,"upload":37}})");

    // An empty push must still carry the full skeleton -- the firmware reads
    // fields it was not given, and a missing object is not the same as zero.
    same("empty push still sends every field",
         without_timestamp(dev.sysinfo_body({}, {})),
         R"({"cpu":{"fanAverage":0,"load":0,"power":0,"speedAverage":0,"te)"
         R"(mperature":0,"voltage":0},)"
         R"("disk":{"activity":0,"load":0,"readSpeed":0,"temperature":0,"t)"
         R"(otal":0,"used":0,"writeSpeed":0},)"
         R"("fans":[],"gpu":{"fan":0,"load":0,"power":0,"speed":0,"tempera)"
         R"(ture":"0","voltage":0},)"
         R"("memory":{"load":0,"speed":0,"temperature":0,"total":0,"used":)"
         R"(0},)"
         R"("motherboard":{"temperature":0},)"
         R"("network":{"download":0,"upload":0}})");

    // Called out separately because the golden above would still pass if these
    // were wrong in a compensating way, and because each has been a real bug
    // or is one field away from becoming one.
    picojson::value parsed;
    const bool parses = picojson::parse(parsed, body).empty() &&
                        parsed.is<picojson::object>();
    check("blob parses as an object", parses);
    if (parses) {
      const picojson::object& o = parsed.get<picojson::object>();

      const picojson::value& gpu = o.at("gpu");
      check("GPU temperature is a STRING, unlike every other temperature",
            gpu.get<picojson::object>().at("temperature").is<std::string>());
      check("CPU temperature is a number",
            o.at("cpu").get<picojson::object>().at("temperature").is<double>());

      // Two labels that route to different objects under similar names --
      // CPU Frequency is cpu.speedAverage, GPU Frequency is gpu.speed.
      check("CPU Frequency lands in cpu.speedAverage",
            o.at("cpu").get<picojson::object>().at("speedAverage").get<double>()
                == 4212);
      check("GPU Frequency lands in gpu.speed",
            gpu.get<picojson::object>().at("speed").get<double>() == 2100);

      check("network figures are rounded to integers",
            o.at("network").get<picojson::object>().at("download").get<double>()
                == 903);
      check("fans is present and empty",
            o.at("fans").is<picojson::array>() &&
                o.at("fans").get<picojson::array>().empty());

      // Date&Time and unknown labels must not invent a field anywhere.
      check("Date&Time adds no field to the blob",
            o.size() == 8);  // cpu gpu memory motherboard disk network fans timestamp

      const double ts = o.at("timestamp").get<double>();
      check("timestamp is a plausible epoch in milliseconds",
            ts > 1.6e12 && ts < 4.0e12);
    }
  }

  // What the daemon actually pushes, from a sample of the machine through to
  // the bytes. The blob above is fed labels by hand, so it could not show that
  // the callers left one out.
  std::puts("a telemetry push, from sample to wire:");
  {
    reed::SystemMetrics m;
    m.cpu.temperature_c = 71.6;
    m.cpu.usage_percent = 2.6;  // the value in the reported parse error
    m.gpu.usage_percent = 33.5;
    m.gpu.temperature_c = 53;
    m.memory.usage_percent = 47.9;
    reed::Device dev("/dev/null", false);

    auto blob = [&](const std::vector<std::string>& labels) {
      picojson::value v;
      picojson::parse(v, dev.sysinfo_body(reed::build_sysinfo(labels, m), {}));
      return v.get<picojson::object>();
    };
    auto field = [](const picojson::object& o, const char* obj, const char* f) {
      return o.at(obj).get<picojson::object>().at(f).get<double>();
    };

    check("a GPU-only HUD still sends the CPU temperature",
          field(blob({"GPU Temperature"}), "cpu", "temperature") == 72);
    check("so does Smart Mode with no HUD at all",
          field(blob({}), "cpu", "temperature") == 72);
    check("asking for it does not send it twice",
          reed::build_sysinfo({"CPU Temperature"}, m).size() == 1);
    check("a metric that was not asked for stays 0",
          field(blob({"GPU Temperature"}), "cpu", "load") == 0);

    // Every metric at once, all with fractional readings. Only the voltages
    // may keep theirs: they are the only fractional fields in 420 captured
    // vendor frames, and the cooler drops the whole blob over any other.
    // Text, not parsed numbers -- the firmware's complaint is about characters.
    m.cpu.frequency_mhz = 4212.4;
    m.cpu.voltage_v = 1.482;
    m.cpu.power_w = 45.7;
    m.gpu.frequency_mhz = 2100.5;
    m.gpu.voltage_v = 0.875;
    m.gpu.power_w = 210.4;
    m.memory.frequency_mhz = 6000.3;
    m.memory.temperature_c = 41.2;
    m.motherboard.temperature_c = 36.6;
    m.disk.temperature_c = 40.9;
    // The labels in HomeUI.apk, pulled from the cooler. One more here is a
    // slot that renders nothing; one fewer is a metric nobody can choose.
    std::vector<std::string> known;
    for (const auto& metric : reed::hud_metrics()) known.push_back(metric.label);
    std::sort(known.begin(), known.end());
    check("the metric table is exactly the panel app's 13 labels",
          known == std::vector<std::string>{
                       "CPU Frequency", "CPU Temperature", "CPU Usage",
                       "CPU Voltage", "Date&Time", "GPU Frequency",
                       "GPU Temperature", "GPU Usage", "GPU Voltage",
                       "Hard Disk Temperature", "Memory Frequency",
                       "Memory Utilization", "Motherboard Temperature"});

    std::vector<std::string> every;
    for (const auto& metric : reed::hud_metrics()) every.push_back(metric.label);
    reed::NetworkMetrics net;
    net.upload_kbps = 1.5;
    net.download_kbps = 902.61;
    const std::string body = dev.sysinfo_body(reed::build_sysinfo(every, m), net);
    std::vector<std::string> fractional;
    for (size_t dot = body.find('.'); dot != std::string::npos;
         dot = body.find('.', dot + 1)) {
      const size_t colon = body.rfind("\":", dot);
      const size_t open = body.rfind('"', colon - 1);
      fractional.push_back(body.substr(open + 1, colon - open - 1));
    }
    check("only the two voltages carry a fraction",
          fractional == std::vector<std::string>{"voltage", "voltage"});

    reed::SystemMetrics blind;  // no sensor: 0 degC
    check("no CPU sensor, Smart Mode: do not push",
          !reed::telemetry_safe_for_fan(blind, false));
    check("no CPU sensor, fixed duty: push, the overlay needs it",
          reed::telemetry_safe_for_fan(blind, true));
    check("a readable sensor is pushed in either mode",
          reed::telemetry_safe_for_fan(m, false) &&
              reed::telemetry_safe_for_fan(m, true));
  }

  std::printf("%s\n", failures ? "FAILURES" : "all checks passed");
  return failures != 0;
}
