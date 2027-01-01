# Steam without a JIT unlock

> **Highly experimental, and for developers.** The unlock is how PocketDeck is meant to be used: it runs more games, and faster. The releases have only that.

A personal build can start Steam, Proton's Wine and 32-bit Windows games with no debugger, no pairing and no VPN. It adds a link, **Start without JIT (highly experimental)**, under the regular start, which stays as it is.

iOS runs code that is part of a signed app. So everything native is signed when the app is built or pushed, and a game's x86 code becomes WebAssembly, which WebKit compiles in its own process. [fexwasm](../fexwasm/README.md) describes that part.

| | With the unlock | Without it |
| --- | --- | --- |
| Steam | Valve's current client | The version that the build was signed for |
| 32-bit Windows games | Yes | Some, most of them slower |
| Large games, such as many made with Unity | Yes | iOS often ends them for the memory they take |
| 64-bit Windows games | Yes | Not yet |
| Direct3D 12 and Vulkan | Yes | Not yet |

## What runs

![Twelve pictures of Windows games on an iPhone without a JIT unlock](without-jit.webp)

Frames a second on an iPhone 15 Plus with iOS 27.3.1, with Steam, Wine and the game all running without the unlock:

| Game | Where | Without the unlock |
| --- | --- | --- |
| Sonic Mania | intro, Green Hill Zone | 47 to 60, 60 |
| Max Payne | menu | 60 |
| System Shock 2 | menu | 60 |
| Syberia | menu | 60 |
| Super Meat Boy | intro | 52 |
| Deus Ex | intro | 40 to 45 |
| Geometry Wars | menu | 27 to 42 |
| LIMBO | title, after more than a minute of loading | 29 |
| Peggle Deluxe | title | 24 |
| The Expendabros | menu | 9 to 12 |
| 8-Bit Bayonetta | title, in the game | 12, 3 to 7 |
| Clustertruck | still loading after five minutes | |

With the unlock, Sonic Mania, Max Payne and Clustertruck show 60 in the same places.

## Build for one device

Valve's libraries become part of the package, so it is for your own phone and must not be shared. Set up [development](../README.md#building) first, with the iPhone in `.phone`, and sign with the account of the installed app.

1. Run `bash dev.sh install`, open the app and let it download Steam.
2. Run this from the repository's root. The first command restarts PocketDeck, so end any game before.

```bash
stage=$(./venv/Scripts/python.exe tools/prepare_steam.py)
LOCAL_SIGNED_STEAM="$stage" bash build.sh
bash dev.sh install build/PocketDeck-local.ipa
```

3. Build the Windows part and put it on the phone, see [fexwasm](../fexwasm/README.md#in-the-app).
4. Open the app from its icon and choose **Start without JIT (highly experimental)**. `dev.sh run` attaches the debugger, and this start refuses one.

`prepare_steam.py` has the installed app write copies of Valve's libraries with the load commands that iOS wants. Valve's own files stay as they were downloaded. It also writes `steam-packages.json`, the names and hashes of the packages that belong to these libraries. With it the app downloads exactly that version from Valve when it is missing. Once Valve has moved on, prepare a new build.
