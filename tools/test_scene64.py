# SPDX-License-Identifier: GPL-3.0-only
"""Static regression check for a reviewed build targeting the new UIKit lifecycle."""
from pathlib import Path
import plistlib,sys,subprocess,zipfile
if not sys.argv[1:]: raise SystemExit("pass build directories")
for name in sys.argv[1:]:
    path=Path(name)
    with zipfile.ZipFile(path/'PocketDeck.ipa') as archive:
        app='Payload/PocketDeck.app/'
        info=plistlib.loads(archive.read(app+'Info.plist'))
        scene=info['UIApplicationSceneManifest']
        assert scene['UIApplicationSupportsMultipleScenes'] is False
        entry,=scene['UISceneConfigurations']['UIWindowSceneSessionRoleApplication']
        assert entry['UISceneDelegateClassName']=='SetupScene'
        exe=path/info['CFBundleExecutable']
        assert exe.read_bytes()==archive.read(app+exe.name)
        symbols=subprocess.check_output(['xcrun','nm',str(exe)],text=True)
        assert '_OBJC_CLASS_$_SetupScene' in symbols
        print(path.parent.name,'single scene and packaged class OK')
