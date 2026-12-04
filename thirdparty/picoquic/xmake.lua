package("picoquic")
    set_homepage("https://github.com/private-octopus/picoquic")
    set_description("QUIC over the selected MiniRTC ICE path")
    set_license("MIT")
    add_urls("https://api.github.com/repos/private-octopus/picoquic/tarball/353b1f611bb884b0055695557407349be87e0457",
        {filename = "picoquic-$(version).tar.gz"})
    add_versions("2026.12.02", "3a99392aaf2718727ec3668465a3b815b8047bc4da235cafdc7344afe2530a8b")
    add_resources("2026.12.02", "picotls",
        "https://api.github.com/repos/h2o/picotls/tarball/e446233b4100ebcdec60901c05bfb7f4cd369c5d",
        "6918d6750a70adb24ba877290a8fde93755784c4a09a3686ba976c392514dfb5")
    add_resources("2026.12.02", "picotest",
        "https://api.github.com/repos/h2o/picotest/tarball/a99858e0c33b97b24cd09ceae729f2be33ec01e1",
        "29a4e9993f100885f7da0952cc66070c19303ce9f44cb4f3998dfa2e774a367a")
    add_patches("2026.12.02", path.join(os.scriptdir(), "patches/memory_private_key.patch"),
        "f1ac77134466e1df4534d537ce93b092c880cede86b626c5f7af008395e7d7e6")
    add_configs("shared", {default = false, type = "boolean", readonly = true})
    add_configs("notices_revision", {default = "2", type = "string", readonly = true})
    add_deps("cmake", {kind = "binary"})
    -- picotls requires FindPkgConfig even with Brotli disabled. Hosted Windows
    -- runners do not provide pkg-config on PATH; declare the host build tool.
    add_deps("pkgconf", {kind = "binary"})
    add_deps("openssl3 3.3.2", {configs = {shared = false}})
    add_links("picoquic-core", "picotls-openssl", "picotls-minicrypto", "picotls-core")
    if is_plat("windows") then
        add_defines("_WINDOWS")
        add_syslinks("ws2_32", "bcrypt", "crypt32", "iphlpapi")
    elseif is_plat("linux", "harmony") then
        add_syslinks("pthread", "dl")
    elseif is_plat("android") then
        add_syslinks("dl")
    end

    on_install(function(package)
        import("utils.archive")
        local function extract_resource(name)
            -- GitHub API tarball URLs have no extension. Keep the downloaded,
            -- SHA-256-verified archive and give the extractor its real format.
            local file = path.absolute(name .. ".tar.gz")
            os.cp(package:resourcefile(name), file)
            local destination = path.absolute("crossdesk-" .. name)
            os.mkdir(destination)
            archive.extract(file, destination)
            local roots = os.dirs(path.join(destination, "*"))
            assert(#roots == 1, "Unexpected " .. name .. " archive layout")
            return roots[1]
        end
        local tls = extract_resource("picotls")
        local test = extract_resource("picotest")
        os.cp(path.join(test, "*"), path.join(tls, "deps/picotest"))
        if package:is_plat("windows") then
            -- Upstream's Visual Studio project supplies these files, but its
            -- CMake targets omit them. Keep the public header beside picotls.h
            -- so both the library and downstream consumers find the same port.
            os.cp(path.join(tls, "picotlsvs/picotls/wincompat.h"), path.join(tls, "include"))
            local cmake = path.join(tls, "CMakeLists.txt")
            io.writefile(cmake, assert(io.readfile(cmake)) .. [[

if(WIN32)
    target_sources(picotls-core PRIVATE picotlsvs/picotls/wintimeofday.c)
    # Upstream declares Unix-only CLI/test programs unconditionally. The
    # runtime package needs the libraries; leave these programs out of ALL.
    get_directory_property(_crossdesk_ptls_targets BUILDSYSTEM_TARGETS)
    foreach(_target IN LISTS _crossdesk_ptls_targets)
        get_target_property(_type ${_target} TYPE)
        if(_type STREQUAL "EXECUTABLE")
            set_target_properties(${_target} PROPERTIES EXCLUDE_FROM_ALL TRUE)
        endif()
    endforeach()
endif()
]])
        end
        local configs = {
            "-DBUILD_SHARED_LIBS=OFF", "-DCMAKE_POSITION_INDEPENDENT_CODE=ON",
            "-DPICOQUIC_FETCH_PTLS=ON", "-DFETCHCONTENT_SOURCE_DIR_PICOTLS=" .. tls,
            "-Dpicoquic_BUILD_TESTS=OFF", "-DBUILD_TESTING=OFF",
            "-DBUILD_PICO_SIM=OFF", "-DBUILD_DEMO=OFF", "-DBUILD_HTTP=OFF",
            "-DBUILD_PQBENCH=OFF", "-DBUILD_LOGLIB=OFF", "-DBUILD_LOGREADER=OFF",
            "-DWITH_BROTLI=OFF", "-DWITH_FUSION=OFF",
            "-DOPENSSL_ROOT_DIR=" .. package:dep("openssl3"):installdir(),
            "-DOPENSSL_USE_STATIC_LIBS=TRUE",
            "-DCMAKE_BUILD_TYPE=" .. (package:debug() and "Debug" or "Release")
        }
        import("package.tools.cmake").install(package, configs)
        os.cp(path.join(tls, "include/picotls.h"), package:installdir("include"))
        os.cp(path.join(tls, "include/picotls"), package:installdir("include"))
        if package:is_plat("windows") then
            os.cp(path.join(tls, "include/wincompat.h"), package:installdir("include"))
        end
        local notices = package:installdir("share/licenses/picoquic")
        os.mkdir(notices)
        os.cp("LICENSE", path.join(notices, "picoquic-LICENSE.txt"))
        io.writefile(path.join(notices, "picoquic-source-LICENSE.txt"),
            assert(io.readfile("picoquic/picoquic.h"):match("^/%*.-%*/")))
        io.writefile(path.join(notices, "picotls-LICENSE.txt"),
            assert(io.readfile(path.join(tls, "include/picotls.h")):match("^/%*.-%*/")) .. "\n\n" ..
            assert(io.readfile(path.join(tls, "picotlsvs/picotls/wintimeofday.c")):match("^/%*.-%*/")))
        os.cp(path.join(tls, "deps/micro-ecc/LICENSE.txt"), path.join(notices, "micro-ecc-LICENSE.txt"))
        os.cp(path.join(tls, "deps/cifra/COPYING"), path.join(notices, "cifra-LICENSE.txt"))
    end)
    on_test(function(package)
        assert(package:has_cfuncs("picoquic_set_tls_key", {includes = "picoquic.h"}))
    end)
package_end()
