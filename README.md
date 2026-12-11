# EnfusionExt

EnfusionExt is a Windows x64 native plugin loader for Arma Reforger Dedicated Server and Enfusion Workbench. It loads C++ DLLs at startup and exposes a small plugin SDK. The included plugins bridge native code into Enforce Script and provide RPC logging and filtering.

> **Server/Workbench only** Do not install or use EnfusionExt with the normal Arma Reforger game client. Running it in a BattlEye-enabled client could put your account at risk of a ban. Use it with the Dedicated Server for gameplay or with Enfusion Workbench for development. [BattlEye FAQ](https://www.battleye.com/support/faq/)

EnfusionExt is an independent project and is not affiliated with or endorsed by Bohemia Interactive. While crash dumps generate expect no help from Bohemia Interactive while EnfusionExt and associated plugins are loaded. It's recommended to turn off crash reporting for production servers and use test-servers to reproduce a crash with EnfusionExt not loaded.

## Projects

| Project | What it does |
| --- | --- |
| [EnfusionExt](EnfusionExt/) | Builds `dbgcore.dll`, forwards the system crash-dump exports, and loads per-process shadow copies from `plugins/loaded_plugins`. This keeps the original plugin DLLs replaceable while the host is running. |
| [ScriptLoader](plugins/ScriptLoader/) | Binds native C++ functions to classes declared in Enforce Script. |
| [RpcLogger](plugins/RpcLogger/) | Records incoming RPCs as JSON Lines and supports configurable ignore, block, and disconnect rules. |
| [ScriptLoaderExample](examples/ScriptLoaderExample/ScriptLoaderExample.cpp) | Demonstrates plugin initialization and calling native C++ functions from Enforce Script. |

ScriptLoader is based on InterceptAR’s C++ bindings for Enforce Script and adapts them to the EnfusionExt plugin SDK. Both projects use `dbgcore.dll` to sideload on Windows. In this setup, EnfusionExt fills that loader role and initializes `ScriptLoader.dll` through its `HostApi`. [InterceptAR](https://github.com/intercept/interceptAR) · [License for the adapted headers](SharedDependencies/intercept/LICENSE.md)

**Choose one host per installation.** On Windows, EnfusionExt and the InterceptAR host both need the same `dbgcore.dll` path next to the executable. They cannot be installed side by side in the same Dedicated Server or Workbench directory.

## Build

Use Visual Studio 2022 with **Desktop development with C++**, the MSVC v143 toolset, a Windows SDK, and vcpkg integrated with MSBuild. If you haven't enabled [vcpkg integration](https://learn.microsoft.com/en-us/vcpkg/users/buildsystems/msbuild-integration), run this once from your vcpkg installation directory.

~~~powershell
.\vcpkg.exe integrate install
~~~

Open [EnfusionExt.sln](EnfusionExt.sln), select **Release | x64**, and build the solution. This configuration automatically restores Detours, Microsoft GSL, simdjson, and WIL from [vcpkg.json](vcpkg.json) using the `x64-windows-static` triplet.

| Output | File |
| --- | --- |
| Loader | `Bin\dbgcore.dll` |
| Plugins | `Bin\plugins\ScriptLoader.dll`, `Bin\plugins\RpcLogger.dll`, `Bin\plugins\ScriptLoaderExample.dll` |

## Install and run

1. Copy `Bin\dbgcore.dll` next to the Arma Reforger Dedicated Server executable, or next to the Enfusion Workbench executable for development.
2. Create a `plugins` folder next to that executable and copy in the plugin DLLs you want to load. The example requires ScriptLoader.
3. Start or restart the host to load the selected plugins.

At startup, the loader copies each plugin to `plugins/loaded_plugins/<plugin>_<pid>.dll` and loads that shadow copy. It attempts to remove copies left by earlier runs while preserving copies belonging to other running instances. You can replace the original DLLs while the host is running. Restart the host to load the replacements.

## Try the ScriptLoader example

Copy the Enforce declaration from the comment at the top of [ScriptLoaderExample.cpp](examples/ScriptLoaderExample/ScriptLoaderExample.cpp) into an `EnfusionExtExample.c` file in your addon's `Scripts/Game` folder. Call `EnfusionExtExample.RunExample()` from the Game script module. The example checks `IsLoaded()`, then prints `4` and `Hello from C++`.

## Port an InterceptAR plugin

Port and rebuild the plugin from source as a Windows x64 DLL.

1. Add `SharedDependencies` to the C++ include path. Replace the upstream InterceptAR module imports with `#include <intercept/InterceptCommon.h>` and use the [EnfusionExt SDK](SharedDependencies/pluginsdk.h).
2. Replace the `InterceptEntryPoint` export with `GPluginInfo`. Set its `init` callback to a function with the signature `void __cdecl Initialize(Version version, const HostApi& host)`.
3. Call `Intercept::Init(host)` from that callback before using the ScriptLoader interface. Handle a `false` return as a missing or incompatible ScriptLoader. If your code looks up other plugins by DLL name, use `host.GetPluginModule` so it can find EnfusionExt's renamed copies.
4. Keep the native bindings in `DoSetup` and keep their class and method names in sync with the Enforce declarations. Build in **Release | x64** and put the rebuilt DLL beside `ScriptLoader.dll` in EnfusionExt's `plugins` directory.

The [ScriptLoader example](examples/ScriptLoaderExample/ScriptLoaderExample.cpp) shows the entry point, native bindings, and matching Enforce declarations.

## Configure RpcLogger

RpcLogger writes `rpcIncomingMessages.jsonl` and `vulnerableRpcs.jsonl` in the session log directory. It reads its rules from `plugins\RpcLogger.json` next to the host executable. Copy the [example RpcLogger.json](plugins/RpcLogger/RpcLogger.json) into that folder to use the supplied rules. The configuration accepts `ignoreFunctionNames` and `vulnerableFunctions`. See [RpcConfig.h](plugins/RpcLogger/RpcConfig.h) for the supported fields.

## Write a plugin

Include [pluginsdk.h](SharedDependencies/pluginsdk.h) and export a `GPluginInfo` with your initialization callback. The current SDK is **1.1**. The loader loads all compatible plugins before calling their initializers in descending priority order.

The initializer receives a `HostApi` with plugin lookup and an engine logging callback when available. Use `HostApi::GetPluginModule` to look up a plugin by its original filename. For script bindings, call `Intercept::Init(host)` and register your C++ methods in `DoSetup`, as shown in the example.

ScriptLoader and RpcLogger resolve engine functions at runtime. An engine update can change those functions, so check the session log for signature or registration warnings if a feature stops working.

## InterceptAR licensing

The InterceptAR-derived bindings and adaptations are shared under the **Arma Public License Share Alike (APL-SA)**. It requires attribution, limits use and sharing to noncommercial, Arma-only purposes, and requires share-alike terms for distributed adaptations. See the [InterceptAR attribution and change notice](SharedDependencies/intercept/NOTICE.md) and the [full license](SharedDependencies/intercept/LICENSE.md).

When distributing `ScriptLoader.dll` or `ScriptLoaderExample.dll`, include the corresponding `licenses/ScriptLoader/` or `licenses/ScriptLoaderExample/` folder from `Bin/plugins/`. Each build places the attribution and full license there. This notice covers the InterceptAR-derived material.
