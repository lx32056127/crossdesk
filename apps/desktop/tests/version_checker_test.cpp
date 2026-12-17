#include "version_checker.h"
#include "updater/update_core.h"
#include "updater/update_platform.h"

#include <nlohmann/json.hpp>
#include <iostream>
#include <limits>
#include <string>
#include <vector>

namespace {

bool ExpectEqual(const std::string& name, bool actual, bool expected) {
  if (actual == expected) {
    return true;
  }

  std::cerr << name << " mismatch\n"
            << "  expected: " << expected << "\n"
            << "  actual:   " << actual << "\n";
  return false;
}

bool TestWindowsUpdate() {
  using namespace crossdesk::updater;
  // Fixture from update_version_manifest.py using an ephemeral Ed25519 key.
  const std::string key = "bf6d8657d6a530db51f89fb9c869b0b189f1dd5812e922129a7a7c70dcfe8377";
  const std::string current = "v1.7.8-20261213-g11e519f5";
  const std::string version = "1.7.8-1-20261214-g01234567";
  const std::string file = "crossdesk-win-x64-v" + version + ".exe";
  const std::string url = "https://github.com/lx32056127/crossdesk/releases/download/v" + version + "/" + file;
  const nlohmann::json payload{{"filename", file}, {"platform", "windows-x64"}, {"schema", 1},
      {"sha256", Sha256("installer")}, {"size", 9}, {"url", url}, {"version", version}};
  const nlohmann::json envelope{{"payload", payload.dump()},
      {"signature", "a7b72101ab22898ed7319c8b9f3e506da9655fea16a94e57f9c0fe8a076e3e3c"
                    "d8a5e07909fd5d37b0f1f6d4d8e60255eaafeb9763d34022e593fbe377ccd200"}};
  auto item = payload;
  item["update"] = envelope;
  const std::string manifest = nlohmann::json{{"downloads", {{"windows-x64", item}}}}.dump();
  const auto signed_download = SignedDownload(manifest, "windows-x64");
  const auto artifact = VerifyEnvelope(signed_download, key, "windows-x64", current);
  bool ok = ExpectEqual("GitHub signed Windows patch", artifact.version == version &&
      artifact.url == url && DownloadUrl(manifest, "windows-x64", version) == url, true);
  const auto rejected = [](auto operation) {
    try { operation(); } catch (const std::exception&) { return true; }
    return false;
  };
  auto tampered = envelope;
  tampered["payload"] = payload.dump() + " ";
  ok &= ExpectEqual("only authentic, newer matching updates are accepted",
      rejected([&] { VerifyEnvelope(tampered.dump(), key, "windows-x64", current); }) &&
      rejected([&] { VerifyEnvelope(signed_download, "", "windows-x64", current); }) &&
      rejected([&] { VerifyEnvelope(signed_download, key, "linux-amd64", current); }) &&
      rejected([&] { VerifyEnvelope(signed_download, key, "windows-x64", version); }) &&
      rejected([&] { VerifyEnvelope(signed_download, key, "windows-x64", "1.7.9"); }), true);
  const auto fixture = fs::temp_directory_path() / ("crossdesk-test-" + RandomId());
  WriteText(fixture, "installer");
  std::string order;
  const InstallActions actions{[&] { VerifyPackage(fixture, artifact); order += 'V'; },
      [&] { order += 'W'; }, [&] { order += 'I'; }};
  ExecuteInstall(actions);
  ok &= ExpectEqual("verify before shutdown and install", order == "VWI", true);
  order.clear();
  WriteText(fixture, "tampered!");
  ok &= ExpectEqual("same-size altered package cannot interrupt the app",
                    rejected([&] { ExecuteInstall(actions); }) && order.empty(), true);
  const auto backup = fs::temp_directory_path() / ("crossdesk-test-" + RandomId());
  const std::string runtime(65536, 'x');
  WriteText(fixture, runtime);
  WriteText(backup, runtime);
  ok &= ExpectEqual("unchanged runtime files need no replacement", SameFileContents(backup, fixture), true);
  WriteText(fixture, runtime.substr(0, runtime.size() - 1) + "z");
  ok &= ExpectEqual("same-size partial overwrite requires recovery", SameFileContents(backup, fixture), false);
  WriteText(fixture, runtime.substr(0, 32768));
  ok &= ExpectEqual("truncated runtime requires recovery", SameFileContents(backup, fixture), false);
  fs::remove(fixture);
  ok &= ExpectEqual("missing runtime requires recovery", SameFileContents(backup, fixture), false);
  fs::remove(backup);
  for (const int expected : {kInstallerNotStopped, kRuntimeRestoreFailed, kRuntimeRestored}) {
    order.clear();
    try {
      RecoverFailedInstaller({
          [&] { order += 'S'; return expected != kInstallerNotStopped; },
          [&] {
            order += 'R';
            if (expected == kRuntimeRestoreFailed) throw std::runtime_error("locked file");
          }});
    } catch (const WindowsInstallError& error) {
      ok &= ExpectEqual("runtime recovery requires confirmed installer tree shutdown",
          error.code == expected && order == (expected == kInstallerNotStopped ? "S" : "SR"), true);
    }
  }
  return ok;
}

}  // namespace

int main() {
  bool ok = TestWindowsUpdate();

  const std::string custom = "v1.7.8-1001-20261214-g01234567";
  ok &= ExpectEqual("custom revision upgrades upstream and its first hotfix",
                    crossdesk::IsNewerVersion("v1.7.8-20261213-g11e519f5", custom) &&
                    crossdesk::IsNewerVersion("v1.7.8-1-20261201", custom), true);
  ok &= ExpectEqual("revision, not build date or git hash, controls updates",
                    crossdesk::IsNewerVersion(custom, "1.7.8-1002-20261213") &&
                    !crossdesk::IsNewerVersion(custom, "1.7.8-1001-20261215-gabcdef12") &&
                    !crossdesk::IsNewerVersion(custom, "1.7.8-1-20261215"), true);
  ok &= ExpectEqual("new patch-before-date is newer",
                    crossdesk::IsNewerVersionWithMetadata(
                        "v1.3.5-20260529", "v1.3.5-1-20260529", "", -1),
                    true);
  ok &= ExpectEqual("larger patch wins regardless of date",
                    crossdesk::IsNewerVersionWithMetadata(
                        "v1.3.5-2-20260530", "v1.3.5-3-20260529", "", -1),
                    true);
  ok &= ExpectEqual("smaller patch loses regardless of date",
                    crossdesk::IsNewerVersionWithMetadata(
                        "v1.3.5-3-20260529", "v1.3.5-2-20260530", "", -1),
                    false);
  ok &= ExpectEqual("old date-before-patch remains supported",
                    crossdesk::IsNewerVersionWithMetadata(
                        "v1.3.5-20260529-1", "v1.3.5-20260529-2", "", -1),
                    true);
  ok &= ExpectEqual("metadata patch overrides date",
                    crossdesk::IsNewerVersionWithMetadata(
                        "v1.3.5-9-20260530", "v1.3.5", "2026-05-31", 10),
                    true);
  ok &= ExpectEqual("date alone does not update same version",
                    crossdesk::IsNewerVersionWithMetadata(
                        "v1.3.5-20260529", "v1.3.5-20260530", "", -1),
                    false);
  ok &= ExpectEqual("numeric version still wins",
                    crossdesk::IsNewerVersionWithMetadata(
                        "v1.3.5-9-20260529", "v1.3.6-1-20260529", "", -1),
                    true);

  const auto info =
      crossdesk::ParseVersionInfo({{"latest_version", "v1.3.5-20260529"},
                                   {"patch", "10"},
                                   {"releaseName", "Release"},
                                   {"releaseNotes", "Changes"},
                                   {"releaseDate", "2026-05-29"}});
  ok &= ExpectEqual("valid metadata is normalized and retained",
                    info && info->version == "1.3.5-20260529" &&
                        info->patch == 10 && info->release_name == "Release" &&
                        info->release_notes == "Changes" &&
                        info->release_date == "2026-05-29",
                    true);
  const auto legacy = crossdesk::ParseVersionInfo({{"version", "1.3.6"}});
  ok &= ExpectEqual("legacy version field is supported",
                    legacy && legacy->version == "1.3.6" && legacy->patch == -1,
                    true);
  for (const auto& json :
       std::vector<nlohmann::json>{nullptr,
                                   nlohmann::json::array(),
                                   nlohmann::json::object(),
                                   {{"version", false}},
                                   {{"version", ""}},
                                   {{"version", "unknown"}},
                                   {{"version", "1..2"}},
                                   {{"version", ".1.2"}},
                                   {{"version", "1.2."}},
                                   {{"version", "1.2-"}},
                                   {{"version", "999999999999999999999.2"}}}) {
    ok &= ExpectEqual("invalid response is a failed check: " + json.dump(),
                      crossdesk::ParseVersionInfo(json).has_value(), false);
  }
  const auto malformed_optional = crossdesk::ParseVersionInfo(
      {{"version", "1.3.5"},
       {"patch", std::numeric_limits<uint64_t>::max()},
       {"releaseName", nullptr},
       {"releaseNotes", 123}});
  ok &= ExpectEqual("bad optional metadata does not leak into later checks",
                    malformed_optional && malformed_optional->patch == -1 &&
                        malformed_optional->release_name.empty() &&
                        malformed_optional->release_notes.empty(),
                    true);
  ok &= ExpectEqual("plain comparison has no hidden metadata from prior checks",
                    crossdesk::IsNewerVersion("1.3.5", "1.3.5"), false);

  const auto release = crossdesk::ParseVersionInfoJSON(
      R"({"latest_version":"v1.5.3-20260928","patch":2})");
  ok &= ExpectEqual("shared release JSON parser",
                    release.has_value(), true);
  if (release) {
    for (const auto& version : {"1.5.3-2-20260927", "1.5.3-3-20260928", "1.6.0"}) {
      ok &= ExpectEqual(std::string("no remote update for ") + version,
                        crossdesk::AvailableAppUpdate(version, *release).has_value(),
                        false);
    }
    for (const auto& version : {"", " ", "unknown", "ios-native", "1..5", "1.5-"}) {
      ok &= ExpectEqual(std::string("unavailable peer version is legacy: ") + version,
                        !crossdesk::IsValidAppVersion(version) &&
                            crossdesk::AvailableAppUpdate(version, *release) == "1.5.3-2",
                        true);
    }
    for (const auto& version : {"1.5.2", "v1.5.3-20260928", "1.5.3-1-20260929",
                               "1.5.3-20260928-1"}) {
      ok &= ExpectEqual(std::string("remote update includes metadata patch for ") + version,
                        crossdesk::AvailableAppUpdate(version, *release) == "1.5.3-2",
                        true);
    }
  }
  ok &= ExpectEqual("legacy peer cannot supply a missing latest release label",
                    crossdesk::AvailableAppUpdate("", crossdesk::VersionInfo{}).has_value(),
                    false);
  for (const auto& response : {"", "not JSON", "{}", "[]",
                               R"({"version":null})", R"({"version":"unknown"})"}) {
    ok &= ExpectEqual("invalid release response gives no update",
                      crossdesk::ParseVersionInfoJSON(response).has_value(), false);
  }

  const auto mobile_manifest = R"({"latest_version":"99.0.0","patch":99,
    "downloads":{"ios-arm64":{"version":"0.0.2-20261002"},
                 "android-arm64":{"version":"1.6.0-2-20261002"}}})";
  ok &= ExpectEqual("iOS uses its own release", crossdesk::CheckPlatformAppUpdate(
      "0.0.1", mobile_manifest, "ios-arm64") == "0.0.2", true);
  ok &= ExpectEqual("Android uses its own release and inline patch",
      crossdesk::CheckPlatformAppUpdate("1.6.0", mobile_manifest, "android-arm64") == "1.6.0-2", true);
  for (const auto& version : {"1.6.0-2", "1.6.0-3", "1.7.0"}) {
    ok &= ExpectEqual("desktop patch cannot affect mobile comparison",
        crossdesk::CheckPlatformAppUpdate(version, mobile_manifest, "android-arm64") == "", true);
  }
  ok &= ExpectEqual("mobile build date does not count as update",
      crossdesk::CheckPlatformAppUpdate("0.0.2-20261001", mobile_manifest, "ios-arm64") == "", true);
  ok &= ExpectEqual("invalid installed version is a failed local check",
      crossdesk::CheckPlatformAppUpdate("", mobile_manifest, "ios-arm64").has_value(), false);
  for (const auto& response : {"not JSON", "[]", R"({"version":"99.0.0"})",
      R"({"downloads":[]})", R"({"downloads":{"ios-arm64":null}})",
      R"({"downloads":{"android-arm64":{"version":"99.0.0"}}})",
      R"({"downloads":{"ios-arm64":{"url":"https://example.com/app.zip"}}})",
      R"({"downloads":{"ios-arm64":{"version":"invalid"}}})"}) {
    ok &= ExpectEqual("missing mobile metadata never falls back to desktop",
        crossdesk::CheckPlatformAppUpdate("0.0.1", response, "ios-arm64").has_value(), false);
  }
  ok &= ExpectEqual("platform patch metadata follows desktop rules",
      crossdesk::CheckPlatformAppUpdate("1.6.0-2",
          R"({"downloads":{"android-arm64":{"version":"1.6.0","patch":3}}})",
          "android-arm64") == "1.6.0-3", true);

  return ok ? 0 : 1;
}
