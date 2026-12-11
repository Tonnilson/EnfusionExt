# InterceptAR attribution

ScriptLoader incorporates C++ bindings from InterceptAR, created and maintained by the InterceptAR contributors. The original sources are available in the [upstream repository at revision b28a1e4310d6d066673af8e608578bce3e7b33f1](https://github.com/intercept/interceptAR/tree/b28a1e4310d6d066673af8e608578bce3e7b33f1).

EnfusionExt adapted the C++ modules into headers, replaced the upstream plugin entry point with initialization through EnfusionExt's `HostApi`, and adapted class registration, script result handling, and logging for ScriptLoader. See the provenance and change notes in the individual headers.

The InterceptAR material and EnfusionExt's adaptations of it are shared under the Arma Public License Share Alike (APL-SA). That license limits use and sharing to noncommercial, Arma-only purposes and requires share-alike terms for shared adaptations. Its warranty disclaimer and limitation of liability are in Section 5. The [full license text](LICENSE.md) accompanies this notice.

ScriptLoader and ScriptLoaderExample builds include these notices because their DLLs incorporate InterceptAR-derived code. Include this notice and the accompanying license when redistributing either DLL. EnfusionExt is an independent project.
