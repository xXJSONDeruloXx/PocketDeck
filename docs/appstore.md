# The App Store build

`build/PocketDeck-appstore.ipa` runs Steam and Windows games with no unlock: no debugger, no VPN app, no pairing, no computer. It is the same source as
the usual app, built with `STANDALONE` (which defines `PUBLIC_ONLY`), and none of the unlock's code is in it.

| | `PocketDeck.ipa` | `PocketDeck-appstore.ipa` |
|---|---|---|
| Needs an unlock at every start | yes | no |
| Runs code that is not signed with the app | yes, once approved | never |
| Steam | Valve's libraries, loaded | the same files, read as data and run from signed pieces |
| Steam's pages | Valve's Chromium | WebKit |
| Windows games | FEX compiles them while they run | FEX picks signed pieces |
| Wine's ARM code | downloaded | signed in the app, which brings the files around it too |
| Steam's store | open | closed, by Steam's own state for a session that may sell nothing |
| Steam client | kept current | one version, whose packages `steam-packages.json` names |

## How code runs without an unlock

iOS runs only pages that were signed with the app. So the app brings a library of short pieces, each one machine instruction or a few, made by
`pieces/gen.py` from the instructions that Steam and FEX use. Code that must not run stays data. For each of its words a table says which piece does it,
and the pieces jump from one to the next. An instruction without a piece of its own is put together from others. Nothing in it is made for one iPhone or one Apple ID.

## Building

```sh
python tools/stage_standalone.py <stage> ...                          # what goes into the app
python tools/pack_standalone.py <stage>/windows <folder>              # the Windows files, windows-signed-<hash>.zip, and their windows-pack.json
PIECES=<library.S> STANDALONE=<stage>/app STEAM_PACKAGES=<steam-packages.json> WINDOWS_PACK=<folder>/windows-pack.json bash build.sh
```

`fexwasm/wine/make.sh` builds Wine for it, `tools/pin_steam.py` makes `steam-packages.json`. The two parts have to come from the same stage.

| Setting | |
|---|---|
| `APP_NAME` | the name on the Home Screen, in the app's texts and of the file |
| `BUNDLE_ID` | the app's id, `io.github.xxjsonderuloxx.pocketdeck` if not set |
| `VERSION`, `BUILD_NUMBER` | as in App Store Connect |
| `DEVELOPMENT=1` | keeps the ways in for tests; never for a release |

With Xcode the package also gets its icon as an asset catalog and the entries that say which SDK built it.

Every build ends with `tools/check_appstore.py`, which reads the finished package and fails if it finds anything of the unlock: its files and texts,
functions that Apple does not publish, or a request to a debugger. Something new that belongs to the unlock needs `#ifndef PUBLIC_ONLY`, and a word in that list.
