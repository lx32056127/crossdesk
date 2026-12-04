set_project("crossdesk_android")
set_xmakever("3.1.1")
set_languages("c++17")
add_rules("mode.release", "mode.debug")
set_policy("package.precompiled", false)
add_cxflags("-fPIC")
includes("../../../deps/submodules/minirtc")
add_requires("openssl3 3.3.2", {system = false, configs = {shared = false}})

includes("../../../libs/controller/mobile_direct.lua")
target("android_vterm")
    set_kind("static")
    set_languages("c11")
    add_includedirs("../../../deps/thirdparty/libvterm/include", {public = true})
    add_files("../../../deps/thirdparty/libvterm/src/*.c")
target_end()

target("crossdesk_android")
    set_languages("c++20")
    add_mobile_direct_connection("../../..")
    set_kind("shared")
    add_deps("minirtc", "android_vterm")
    add_packages("nlohmann_json", "libyuv", "openssl3", "asio")
    add_files("../../../deps/thirdparty/qrcodegen/qrcodegen.c")
    add_includedirs("../../../deps/thirdparty/qrcodegen")
    local desktop = "../../../apps/desktop/src"
    add_includedirs(desktop .. "/common", desktop .. "/gui")
    add_files("screen_host.cpp", desktop .. "/common/private_file.cpp", desktop .. "/gui/runtime/device_identity_store.cpp",
              desktop .. "/gui/runtime/device_totp.cpp", desktop .. "/gui/runtime/trusted_devices.cpp")
    add_files(desktop .. "/gui/runtime/desktop_microphone.cpp")
    add_files(desktop .. "/gui/runtime/desktop_power_control.cpp")
    add_files(desktop .. "/gui/runtime/desktop_tcp_forward.cpp")
    add_files(desktop .. "/gui/runtime/desktop_gamepad.cpp")
    add_files(desktop .. "/gui/runtime/desktop_terminal.cpp", desktop .. "/gui/runtime/terminal_screen.cpp")
    add_files("rtc_bridge.cpp", "../../../libs/wire/src/remote_action.cpp", "../../../libs/wire/src/app_version.cpp", "../../../libs/wire/src/file_transfer.cpp", "../../../libs/controller/src/mobile_device_trust.cpp")
    add_files("../../../libs/controller/src/mobile_game_layout.cpp")
    add_files("../../../libs/controller/src/file_browser.cpp", "../../../libs/controller/src/mobile_file_browser.cpp")
    add_includedirs("../../../libs/controller/include")
    add_includedirs("../../../deps/submodules/minirtc/src/api", "../../../libs/wire/include")
    add_syslinks("android", "log")
    add_shflags("-Wl,-z,max-page-size=16384", "-Wl,-z,common-page-size=16384", {force = true})
    set_targetdir("../app/build/native/arm64-v8a")
    after_build(function(target)
        import("core.base.json")
        -- Record the dependency actually linked into this build, avoiding a
        -- stale package from a different configuration in the shared cache.
        local components = json.mark_as_array({})
        local found = false
        if has_config("MINIRTC_ENABLE_QUIC") then
            for _, dependency in ipairs(table.join({target}, target:orderdeps())) do
                for _, package in ipairs(dependency:orderpkgs()) do
                    if package:name() == "picoquic" and not found then
                        found = true
                        local documents = json.mark_as_array({})
                        for _, name in ipairs({"picoquic-LICENSE.txt", "picoquic-source-LICENSE.txt",
                            "picotls-LICENSE.txt", "micro-ecc-LICENSE.txt", "cifra-LICENSE.txt"}) do
                            local file = path.join(package:installdir(), "share/licenses/picoquic", name)
                            table.insert(documents, {title = name, text = assert(io.readfile(file))})
                        end
                        table.insert(components, {id = "picoquic", name = "picoquic / picotls",
                            version = package:get("version"), license = "MIT / ISC / BSD-2-Clause",
                            sourceURL = "https://github.com/private-octopus/picoquic/tree/353b1f611bb884b0055695557407349be87e0457",
                            documents = documents})
                    end
                end
            end
            assert(found, "QUIC was enabled but its runtime notices were not found")
        end
        io.writefile(path.join(os.projectdir(), "../.native/runtime-notices.json"),
            json.encode({quic = has_config("MINIRTC_ENABLE_QUIC") and true or false, components = components}))
    end)

includes("../../../deps/patches")
