# Visuals Revamped

A LeviLauncher visuals mod for Minecraft Bedrock on Android (arm64).

## v0.1.0: depth test

This build only checks that the mod can read the game's depth buffer on the regular (OpenGL) renderer.
While it is enabled, the whole screen is replaced by a depth view:

- Grey: depth works. Near is dark, far is light.
- Magenta: no depth buffer was captured.
- Red: a depth buffer was found, but copying it failed.

Turn the mod off in the launcher to get the normal picture back.

## Credits

The import table patching approach comes from
[Custom Buffers](https://github.com/fairytail-s/custombuffer) by chr (chromehaert), MIT License.
