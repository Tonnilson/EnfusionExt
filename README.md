# EnfusionExt

EnfusionExt is a native plugin loader for Arma Reforger Dedicated Server and Enfusion Workbench on Windows x64, and for the Dedicated Server on x86-64 Linux (experimental). It loads C++ plugins at startup and exposes a small plugin SDK. The included plugins bridge native code into Enforce Script and provide RPC logging and filtering.

> **Server/Workbench only** Do not install or use EnfusionExt with the normal Arma Reforger game client. Running it in a BattlEye-enabled client could put your account at risk of a ban. Use it only with the Dedicated Server or Enfusion Workbench. [BattlEye FAQ](https://www.battleye.com/support/faq/)

## Disclaimer
EnfusionExt is an independent project and is not affiliated with or endorsed by Bohemia Interactive. While crash dumps can generate expect no help from Bohemia Interactive while EnfusionExt and associated plugins are loaded. It's recommended to turn off crash reporting for production servers and use test-servers to reproduce a crash with EnfusionExt not loaded.

## Projects

| Project | What it does |
| --- | --- |
| [EnfusionExt](EnfusionExt/) | Builds `dbgcore.dll` on Windows, which forwards the system crash-dump exports, and `EnfusionExt.so` on Linux, which is loaded with `LD_PRELOAD`. Loads per-process shadow copies of the plugins from `plugins/loaded_plugins`, which keeps the original plugin files replaceable while the host is running. |
| [ScriptLoader](plugins/ScriptLoader/) | Binds native C++ functions to classes declared in Enforce Script. |
| [RpcLogger](plugins/RpcLogger/) | Records incoming RPCs as JSON Lines and supports configurable ignore, block, and disconnect rules. |
| [ScriptLoaderExample](examples/ScriptLoaderExample/ScriptLoaderExample.cpp) | Demonstrates plugin initialization and calling native C++ functions from Enforce Script. |

ScriptLoader is based on InterceptAR’s C++ bindings for Enforce Script and adapts them to the EnfusionExt plugin SDK. Both projects use `dbgcore.dll` to sideload on Windows. In this setup, EnfusionExt fills that loader role and initializes `ScriptLoader.dll` through its `HostApi`. [InterceptAR](https://github.com/intercept/interceptAR) · [License for the adapted headers](SharedDependencies/intercept/LICENSE.md)

**Choose one host per installation.** On Windows, EnfusionExt and the InterceptAR host both need the same `dbgcore.dll` path next to the executable. They cannot be installed side by side in the same Dedicated Server or Workbench directory.

## Build

Both platforms build with CMake 3.25+ and [vcpkg](https://learn.microsoft.com/en-us/vcpkg/get_started/overview), using the presets in [CMakePresets.json](CMakePresets.json). Set `VCPKG_ROOT` to your vcpkg installation. The first configure restores the dependencies from [vcpkg.json](vcpkg.json): Microsoft GSL and simdjson, plus Detours and WIL on Windows or safetyhook on Linux. Build files go to `build/<preset>`, and the outputs to `Bin`.

### Windows

Use Visual Studio 2022 with **Desktop development with C++**, which includes the MSVC v143 toolset, a Windows SDK and CMake. From a terminal:

~~~powershell
cmake --preset windows-release
cmake --build --preset windows-release
~~~

Or open the folder in Visual Studio and select the **Windows x64 Release** preset. Dependencies use the `x64-windows-static` triplet and the modules link the C runtime statically.

| Output | File |
| --- | --- |
| Loader | `Bin\dbgcore.dll` |
| Plugins | `Bin\plugins\ScriptLoader.dll`, `Bin\plugins\RpcLogger.dll`, `Bin\plugins\ScriptLoaderExample.dll` |

[EnfusionExt.sln](EnfusionExt.sln) still builds the same files with MSBuild (**Release | x64**, with [vcpkg integration](https://learn.microsoft.com/en-us/vcpkg/users/buildsystems/msbuild-integration) enabled), but the CMake build is the one kept up to date.

### Linux (experimental)

The loader and plugins also build for the x86-64 Linux Dedicated Server with GCC 13+ or Clang 17+ (C++23) and Ninja. On Linux, safetyhook replaces Detours, and the loader is `EnfusionExt.so`, loaded with `LD_PRELOAD`. vcpkg needs `pkg-config` to build simdjson.

~~~sh
cmake --preset linux-release
cmake --build --preset linux-release
~~~

| Output | File |
| --- | --- |
| Loader | `Bin/EnfusionExt.so` |
| Plugins | `Bin/plugins/ScriptLoader.so`, `Bin/plugins/RpcLogger.so`, `Bin/plugins/ScriptLoaderExample.so` |

The libraries have no `lib` prefix and link the C++ runtime statically, so they only depend on the system C and math libraries.

## Install and run

### Windows

1. Copy `Bin\dbgcore.dll` next to the Arma Reforger Dedicated Server executable, or next to the Enfusion Workbench executable for development.
2. Create a `plugins` folder next to that executable and copy in the plugin DLLs you want to load. The example requires ScriptLoader.
3. Start or restart the host to load the selected plugins.

### Linux

1. Copy `Bin/EnfusionExt.so` into the server directory, for example next to `ArmaReforgerServer`.
2. Create a `plugins` folder next to the server executable and copy in the `.so` plugins you want to load. The loader does nothing if this folder doesn't exist.
3. Start the server with the loader preloaded:

   ~~~sh
   LD_PRELOAD=/path/to/EnfusionExt.so ./ArmaReforgerServer <your usual arguments>
   ~~~

The loader removes itself from `LD_PRELOAD` once it has loaded, so processes the server starts, such as the crash reporter, run without it.

**AMP (CubeCoders):** add `LD_PRELOAD` to the instance's environment variables. For a Generic module instance, that is `App.EnvironmentVariables` in the instance's `GenericModule.kvp`. Keep the entries that are already there, for example:

~~~
App.EnvironmentVariables={"LD_LIBRARY_PATH":"{{$FullBaseDir}}linux64:%LD_LIBRARY_PATH%","SteamAppId":"{{ReleaseVersion}}","LD_PRELOAD":"{{$FullBaseDir}}EnfusionExt.so"}
~~~

Restart the instance after changing it.

**Tested with:** the Linux Dedicated Server 1.9.0.42 on Ubuntu 24.04 LTS. On that build, the engine logger, ScriptLoader (registering classes, integer and string arguments and results) and RpcLogger (logging, blocking, kicking and `#rpc-reloadconfig`) work. Engine functions are found at runtime, so other builds may work too. Check the log for "outdated signature" or "couldn't find" warnings after a server update. Until the engine logger is found, the loader logs to stderr.

### Both platforms

At startup, the loader copies each plugin to `plugins/loaded_plugins/<plugin>_<pid>.dll` (`.so` on Linux) and loads that shadow copy. It attempts to remove copies left by earlier runs while preserving copies belonging to other running instances. You can replace the original plugins while the host is running. Restart the host to load the replacements.

## Try the ScriptLoader example

Copy the Enforce declaration from the comment at the top of [ScriptLoaderExample.cpp](examples/ScriptLoaderExample/ScriptLoaderExample.cpp) into an `EnfusionExtExample.c` file in your addon's `Scripts/Game` folder. Call `EnfusionExtExample.RunExample()` from the Game script module. The example checks `IsLoaded()`, then prints `4` and `Hello from C++`.

## Port an InterceptAR plugin

Port and rebuild the plugin from source as a Windows x64 DLL, or as a Linux `.so` with the CMake build.

1. Add `SharedDependencies` to the C++ include path. Replace the upstream InterceptAR module imports with `#include <intercept/InterceptCommon.h>` and use the [EnfusionExt SDK](SharedDependencies/pluginsdk.h).
2. Replace the `InterceptEntryPoint` export with `GPluginInfo`. Set its `init` callback to a function with the signature `void __cdecl Initialize(Version version, const HostApi& host)`.
3. Call `Intercept::Init(host)` from that callback before using the ScriptLoader interface. Handle a `false` return as a missing or incompatible ScriptLoader. If your code looks up other plugins by DLL name, use `host.GetPluginModule` so it can find EnfusionExt's renamed copies.
4. Keep the native bindings in `DoSetup` and keep their class and method names in sync with the Enforce declarations. Build in **Release | x64** and put the rebuilt DLL beside `ScriptLoader.dll` in EnfusionExt's `plugins` directory. On Linux, put the `.so` beside `ScriptLoader.so`.

The [ScriptLoader example](examples/ScriptLoaderExample/ScriptLoaderExample.cpp) shows the entry point, native bindings, and matching Enforce declarations.

## Configure RpcLogger

RpcLogger writes `rpcIncomingMessages.jsonl` and `vulnerableRpcs.jsonl` in the session log directory. It reads its rules from `plugins/RpcLogger.json` next to the host executable. Copy the [example RpcLogger.json](plugins/RpcLogger/RpcLogger.json) into that folder to use the supplied rules. The configuration accepts `ignoreFunctionNames` and `vulnerableFunctions`. See [RpcConfig.h](plugins/RpcLogger/RpcConfig.h) for the supported fields.

One thing of note: Rpc_RequestSpawnItem and Rpc_RequestDeleteItem are set to only log not block/kick, in my environment (custom non-conflict scenario) these were never called by legitimate actors so for your setup log for a few days, if you don't have logs generated for those then I recommend turning on both blocking and kicking for them. These are NATIVE rpc's that are not callable via script in normal circumstances.

The config can be reloaded on the fly by issuing the command #rpc-reloadconfig through RCON, in-game command might work but not tested.

## Write a plugin

Include [pluginsdk.h](SharedDependencies/pluginsdk.h) and export a `GPluginInfo` with your initialization callback. The current SDK is **1.1**. The loader loads all compatible plugins before calling their initializers in descending priority order.

The initializer receives a `HostApi` with plugin lookup and an engine logging callback when available. Use `HostApi::GetPluginModule` to look up a plugin by its original filename. For script bindings, call `Intercept::Init(host)` and register your C++ methods in `DoSetup`, as shown in the example.

ScriptLoader and RpcLogger resolve engine functions at runtime. An engine update can change those functions, so check the session log for signature or registration warnings if a feature stops working.

## InterceptAR licensing

The InterceptAR-derived bindings and adaptations are shared under the **Arma Public License Share Alike (APL-SA)**. It requires attribution, limits use and sharing to noncommercial, Arma-only purposes, and requires share-alike terms for distributed adaptations. See the [InterceptAR attribution and change notice](SharedDependencies/intercept/NOTICE.md) and the [full license](SharedDependencies/intercept/LICENSE.md).

When distributing `ScriptLoader` or `ScriptLoaderExample` (`.dll` or `.so`), include the corresponding `licenses/ScriptLoader/` or `licenses/ScriptLoaderExample/` folder from `Bin/plugins/`. Each build places the attribution and full license there. This notice covers the InterceptAR-derived material.
