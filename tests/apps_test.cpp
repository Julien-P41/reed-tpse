// Application rules: which clip a set of running processes selects, and the
// payload that clip turns into. No hardware, no device.
//
//   cmake .. -DREED_BUILD_TESTS=ON && make && ./reed-apps-test
//
// The scan is exercised once against the live /proc, for the two properties a
// fixture cannot show: it finds a process that exists, and never reports the
// scanning process itself. Everything else runs on fixtures.
#include "reed/apps.hpp"
#include "reed/config.hpp"
#include "reed/mapping.hpp"
#include "reed/wire.hpp"

#include <unistd.h>

#include <cstdio>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

using reed::AppRule;

static int failures = 0;

static void check(const std::string& what, bool ok) {
  std::printf("  %-58s %s\n", what.c_str(), ok ? "ok" : "FAIL");
  if (!ok) ++failures;
}

int main() {
  // Program strings, as scan_programs() produces them. What a Proton game
  // looks like: Wine rewrites argv so argv[0] is the Windows path of the .exe,
  // and /proc/<pid>/comm would hold only "Cyberpunk2077.e".
  const std::string game =
      "Z:\\steamapps\\common\\Cyberpunk 2077\\bin\\x64\\Cyberpunk2077.exe";
  const std::vector<std::string> running = {
      "/usr/lib/systemd/systemd", game, "/usr/bin/gnome-shell",
  };

  std::puts("what counts as the program:");
  {
    check("argv[0] alone for an ordinary process",
          reed::apps::program_of({"/usr/bin/grep", "Cyberpunk2077.exe"}) == "/usr/bin/grep");
    check("wine launcher: argv[1] is included",
          reed::apps::program_of({"/opt/proton/bin/wine64", "Z:\\g\\Cyberpunk2077.exe"})
                  .find("Cyberpunk2077.exe") != std::string::npos);
    check("empty argv gives an empty program", reed::apps::program_of({}).empty());

    // The bug the first version had. Each of these mentions the game as an
    // argument and none of them is the game; under whole-command-line matching
    // every one switched the panel.
    const std::vector<AppRule> rules = {{"Cyberpunk2077.exe", "night.mp4"}};
    const std::vector<std::vector<std::string>> bystanders = {
        {"/usr/bin/grep", "-r", "Cyberpunk2077.exe"},
        {"/usr/bin/bash", "-c", "pgrep -f Cyberpunk2077.exe"},
        {"/usr/local/bin/reed-tpse", "app-rules", "add", "Cyberpunk2077.exe", "x.mp4"},
        {"/home/u/.steam/ubuntu12_32/reaper", "SteamLaunch", "AppId=1091500", "--",
         "Z:\\g\\Cyberpunk2077.exe"},
    };
    bool any = false;
    for (const auto& b : bystanders) {
      if (reed::apps::match(rules, {reed::apps::program_of(b)})) any = true;
    }
    check("a process that only MENTIONS the game does not match", !any);
  }

  std::puts("matching:");
  {
    const std::vector<AppRule> rules = {{"Cyberpunk2077.exe", "night.mp4"}};
    auto m = reed::apps::match(rules, running);
    check("a rule matches the game's own process", m && *m == "night.mp4");

    const std::vector<AppRule> shouty = {{"CYBERPUNK2077.EXE", "night.mp4"}};
    check("case does not matter", reed::apps::match(shouty, running).has_value());

    const std::vector<AppRule> absent = {{"blender", "b.mp4"}};
    check("nothing running that matches gives no override",
          !reed::apps::match(absent, running));

    check("no rules gives no override", !reed::apps::match({}, running));
    check("no processes gives no override", !reed::apps::match(rules, {}));
  }

  std::puts("order and malformed rules:");
  {
    // First match wins, even when a later rule would also match. Putting the
    // general rule first is the user's mistake to make, but the behaviour must
    // be the documented one.
    const std::vector<AppRule> rules = {{"gnome-shell", "desk.mp4"},
                                        {"Cyberpunk2077.exe", "night.mp4"}};
    auto m = reed::apps::match(rules, running);
    check("the first matching rule wins", m && *m == "desk.mp4");
    auto i = reed::apps::matching_rule(rules, running);
    check("matching_rule reports that rule's index", i && *i == 0);

    // An empty pattern is a substring of every command line, so a rule with
    // one would fire permanently and pin the panel. It must be skipped, and
    // must not shadow the real rule after it.
    const std::vector<AppRule> holed = {{"", "always.mp4"},
                                        {"Cyberpunk2077.exe", "night.mp4"}};
    auto h = reed::apps::match(holed, running);
    check("an empty match is skipped, not matched everywhere",
          h && *h == "night.mp4");
    const std::vector<AppRule> nomedia = {{"Cyberpunk2077.exe", ""}};
    check("a rule with no media is skipped",
          !reed::apps::match(nomedia, running));
  }

  std::puts("media names:");
  {
    // Same rule as every other command: the device stores basenames, and a
    // .gif as the .mp4 `upload` made of it.
    const std::vector<AppRule> path = {{"Cyberpunk2077.exe", "/home/u/v/night.mp4"}};
    auto p = reed::apps::match(path, running);
    check("a path is reduced to the name the device holds",
          p && *p == "night.mp4");
    const std::vector<AppRule> gif = {{"Cyberpunk2077.exe", "loop.gif"}};
    auto g = reed::apps::match(gif, running);
    check("a .gif is asked for as its uploaded .mp4", g && *g == "loop.mp4");
  }

  std::puts("payload:");
  {
    // The override has to produce one full-screen clip whatever the saved
    // state was. From a split screen or a preset, keeping either would leave
    // the other zone -- or the preset's own clip -- showing beside the game's.
    reed::DisplayState st;
    st.media = {"left.mp4", "right.mp4"};
    st.screen_mode = reed::wire::kScreenSplitting;
    st.hud.enabled = true;
    st.hud.metrics = {"GPU Temperature"};
    const auto base = reed::screen_config_from(st);
    check("fixture really is a split screen", base.split);

    const auto cfg = reed::with_app_media(base, "night.mp4");
    check("exactly the rule's clip", cfg.media == std::vector<std::string>{"night.mp4"});
    check("no longer split", !cfg.split);
    check("full screen", cfg.screen_mode == reed::wire::kFullScreen);
    check("right zone metrics dropped", cfg.split_sysinfo_right.empty());
    check("the HUD is kept on top of the clip",
          cfg.sysinfo_display == std::vector<std::string>{"GPU Temperature"});

    reed::DisplayState pst;
    pst.preset = "1: Something";
    const auto pcfg = reed::with_app_media(reed::screen_config_from(pst), "night.mp4");
    check("a preset is cleared, so the custom-media form is sent",
          pcfg.preset_id.empty());
  }

  std::puts("live /proc:");
  {
    const auto progs = reed::apps::scan_programs();
    check("the scan finds processes", progs.size() > 1);

    auto program_of_pid = [](const std::string& pid) {
      std::ifstream f("/proc/" + pid + "/cmdline", std::ios::binary);
      std::string raw((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
      std::vector<std::string> argv;
      size_t start = 0;
      while (start < raw.size()) {
        size_t nul = raw.find('\0', start);
        if (nul == std::string::npos) nul = raw.size();
        argv.push_back(raw.substr(start, nul - start));
        start = nul + 1;
      }
      return reed::apps::program_of(argv);
    };
    // This test binary's own program must be absent: otherwise a daemon whose
    // path contained a rule's pattern would match itself forever. Its path is
    // unique enough that no other process shares it.
    const std::string me = program_of_pid(std::to_string(getpid()));
    bool self_seen = false;
    for (const auto& p : progs) if (p == me) self_seen = true;
    check("the scanning process is not in its own scan", !self_seen);

    const std::string parent = program_of_pid(std::to_string(getppid()));
    bool parent_seen = false;
    for (const auto& p : progs) if (p == parent) parent_seen = true;
    check("the process that launched us is in the scan", parent_seen);
  }

  std::printf("%s\n", failures ? "FAILURES" : "all checks passed");
  return failures != 0;
}
