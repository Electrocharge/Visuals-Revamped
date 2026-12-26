add_rules("mode.debug", "mode.release")

package("preloader")
    set_homepage("https://github.com/LiteLDev/preloader-android")
    set_description("Preloader Android")
    add_urls("https://github.com/LiteLDev/preloader-android.git")
    add_versions("main", "main")
    add_deps("cmake")
    on_install("android", function (package)
        import("package.tools.cmake").install(package)
    end)
package_end()

add_requires("preloader")
add_requires("nlohmann_json v3.11.3")
add_requires("fmt")

target("VisualsRevamped")
    set_kind("shared")
    set_languages("c++20")
    set_strip("all")
    add_files("src/*.cpp")
    add_packages("preloader", "nlohmann_json", "fmt")

    if is_plat("android") then
        add_cxflags("-fPIC", "-O2", "-fexceptions")
        add_cxxflags("-fno-rtti")
        add_shflags("-Wl,--hash-style=gnu", "-Wl,-z,max-page-size=16384")
        add_links("android", "log")
    end

    after_build(function (target)
        if not target:is_plat("android") then return end
        os.vrunv("python3", {path.join(os.projectdir(), "scripts", "package_levipack.py"),
            target:targetfile(), path.join(target:targetdir(), "VisualsRevamped.levipack")})
    end)
