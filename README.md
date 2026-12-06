<img src="tools/logo/logo_large.png" alt="gyar logo" width="160">

# gyar — get your aim right

gyar is an open source aim trainer focused on fast, honest practice and self improvement.

gyar is a hard fork of [FpsAimForge](https://github.com/mjohns/FpsAimForge) by mjohns and is developed independently from it. See [Credits](#credits).

Since the fork, gyar adds among other things:
* A rebuilt UI: app shell, home dashboard, create and customize pages, new themes, crosshairs and fonts.
* Import of KovaaK's and Voltaic benchmark scenarios (from your own KovaaK's install), with bot movement, weapon rules and rank thresholds.
* A sample-accurate audio engine with WAV support and per-sound volume.
* Frame pacing, present timing and time-based motion blur.
* Run analysis, insights and benchmark screens.

Coming from FpsAimForge? The first time gyar runs it copies your FpsAimForge user folder (settings, stats, scenarios) into a new gyar folder and leaves the old one untouched. FpsAimForge crosshair codes (`FAF1-...`) still import.

Major goals:
* Creating and editing scenarios is actually simple.
* Easy to play scenarios at varying difficulty levels and sensitivities while tracking/comparing progress. (progressive overload)
* Amazing performance due to custom "engine" and local first (offline) design.
* Small app download while still including playlists annd scenarios. You can download the full exe and a large selection of scenarios in just a 5mb download. No additional runtime downloads required.

# Features
* Settings like sensitivity, theme, and crosshair are saved per scenario (optional)
* Quickly change settings and sensitivity. Hold "s" to bring up the quick settings screen and release "s" to save. Use the scroll wheel while holding "s" to change senstivity. [video](https://www.youtube.com/watch?v=PHVEZ-ijGzM)
* Adjust crosshair size by holding "c" and using the scroll wheel.
* View replays of your last run from the stats screen.
* Simplified and consistent scoring. Tracking scenarios are score directly on hit percent which is calculated at the microsecond level and with granularity based on update/second.
* Every scenario automatically has x%Smaller, x%Faster type versions available. Version selector dialog helps construct these dynamically generated scenarios.

# Interesting scenario types
* Proximity tracking. Tracking variation where score is based on how close to the center you are.
* Option to remove closest target on miss.
* Switching scenarios where the target radius shrinks as health is taken away.
* Switching scenarios not as focused on health timing allowing you to respond to the kill sound to move to the next target. (Sound played when x% health left, target removed once you move off after sound, You get score based on percent of health taken from target).

# Overview
Scenarios and playlists are distributed in "bundles" which are namespaced collections. So the AF bundle contains scenarios and playlists that all start with AF, like "AF Clicking", "AF Reflex Click", etc.
This allows sharing these bundles without naming collisions. The files are placed within the bundles folder in the user folder which can be opened from the settings page.

# Technical Overview
gyar is a c++ app built on top of SDL3 (and the GPU api) and ImGui. Stats and settings are tracked using sqlite3 and scenarios and other config files are represented using json serialized protobufs. The app uses a simple custom "engine" that can efficiently render scenarios. It is currently fairly well optimized and can run at 5000 fps or capped at 1200 fps with 500k state updates per second (event polling, hit detection, etc). The code is also simple and focused enough that further optimizations should be straightforward to implement (compared to using something like Unreal). Effort was also put into making sure the worst frame is still good and can be easily viewed after a run in the perf tab. Typically the worst frame has a latency which projects 1300 fps.

# Building
The project is built with CMake and Ninja.
To build on windows you can install Visual Studio (not Visual Studio Code) and select "Desktop development in c++" during
installation. This will automatically install versions for CMake and Ninja. You can open the folder in Visual Studio and build the gyar.exe target.

On Unix like systems you will need to make sure CMake and [Ninja](https://ninja-build.org/) are installed (and a c++ compiler).
Then run the following commands:
```bash
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=MinSizeRel
cmake --build build --target gyar && ./build/bin/gyar
```
MinSizeRel (-Os) makes an 18% smaller binary than Release (-O3) and runs as fast: the frame time is
the GPU's, and the CPU's part of a frame and the startup time measured the same in both.

To build protoc run:
```bash
cmake --build build --target protoc
ls build/bin/protoc
```

Use test.sh to run tests. It optionally takes a filter. Or run the following commands:
```bash
cmake --build build --target gyarTests
cd build
ctest
```

On macOS, package the build as an app with:
```bash
packaging/macos/make_app.sh
open build/gyar.app
```
The logo is drawn by `tools/logo/make_logo.py`.

# Credits
gyar is built on [FpsAimForge](https://github.com/mjohns/FpsAimForge), created by mjohns. The original project is on [Steam](https://store.steampowered.com/app/5165380/FpsAimForge/), [Reddit](https://www.reddit.com/r/FpsAimForge/), [Discord](https://discord.gg/R8Bsf8y8T) and [YouTube](https://www.youtube.com/@FpsAimForge). Those channels belong to FpsAimForge, not gyar.

KovaaK's scenario files are not included. gyar reads them from your own KovaaK's install.

# License
gyar is licensed under the GNU General Public License v3.0, like FpsAimForge. See [LICENSE](LICENSE).
