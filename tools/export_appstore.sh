#!/usr/bin/env bash
# export_appstore.sh <PocketDeck-appstore.ipa> <folder>: the package that App Store Connect takes, signed for distribution by Xcode. On a Mac. Uploads nothing.
#   TEAM_ID=                                  the developer team
#   ASC_KEY=<file.p8> ASC_KEY_ID= ASC_ISSUER_ID=   a key of App Store Connect, with which Xcode makes the certificate and the profile; or
#   PROFILE=<name>                            a distribution profile that Xcode has, with its certificate in the keychain
# Without either, Xcode uses the account that is signed in to it.
set -eo pipefail
[ $# = 2 ] && [ -f "$1" ] && : "${TEAM_ID:?}" || { sed -n '2,6p' "$0"; exit 1; }
here=$(cd "$(dirname "$0")/.." && pwd)
mkdir -p "$2"; out=$(cd "$2" && pwd)
python3 "$here/tools/check_appstore.py" "$1" | tee "$out/check.txt"
if grep -q "development build" "$out/check.txt"; then echo "Build it without DEVELOPMENT=1"; exit 1; fi

work=$(mktemp -d); trap 'rm -rf "$work"' EXIT
archive=$work/PocketDeck.xcarchive
mkdir -p "$archive/Products/Applications"
unzip -q "$1" -d "$work/ipa"
mv "$work"/ipa/Payload/*.app "$archive/Products/Applications/"
app=$(echo "$archive"/Products/Applications/*.app)
of() { /usr/libexec/PlistBuddy -c "Print :$1" "$app/Info.plist"; }
id=$(of CFBundleIdentifier)
[ -n "$(of DTXcode 2>/dev/null)" ] || { echo "Build it on a Mac with Xcode: the App Store wants its entries and icon"; exit 1; }

# The exporter signs again, but takes the rights from the signature that is there.
for f in "$app"/Frameworks/*.framework; do codesign -f -s - "$f"; done
cp "$here/app/PocketDeck.entitlements" "$work/rights.plist"
/usr/libexec/PlistBuddy -c "Delete :get-task-allow" "$work/rights.plist"  # for development only
codesign -f -s - --entitlements "$work/rights.plist" "$app"

plist() { python3 -c 'import json, plistlib, sys; plistlib.dump(json.loads(sys.argv[2]), open(sys.argv[1], "wb"))' "$@"; }
plist "$archive/Info.plist" '{"ArchiveVersion": 2, "Name": "PocketDeck", "SchemeName": "PocketDeck", "ApplicationProperties": {
  "ApplicationPath": "Applications/'"$(basename "$app")"'", "Architectures": ["arm64"], "CFBundleIdentifier": "'"$id"'",
  "CFBundleShortVersionString": "'"$(of CFBundleShortVersionString)"'", "CFBundleVersion": "'"$(of CFBundleVersion)"'", "SigningIdentity": "", "Team": "'"$TEAM_ID"'"}}'
if [ -n "$PROFILE" ]; then how='"signingStyle": "manual", "signingCertificate": "Apple Distribution", "provisioningProfiles": {"'$id'": "'$PROFILE'"}'
else how='"signingStyle": "automatic"'; fi
plist "$work/options.plist" '{"method": "app-store-connect", "destination": "export", "teamID": "'"$TEAM_ID"'", "uploadSymbols": false, "manageAppVersionAndBuildNumber": false, '"$how"'}'

key=()
[ -z "$ASC_KEY" ] || key=(-authenticationKeyPath "$(cd "$(dirname "$ASC_KEY")" && pwd)/$(basename "$ASC_KEY")" -authenticationKeyID "${ASC_KEY_ID:?}" -authenticationKeyIssuerID "${ASC_ISSUER_ID:?}")
[ -n "$PROFILE" ] || key+=(-allowProvisioningUpdates)
xcodebuild -exportArchive -archivePath "$archive" -exportPath "$out" -exportOptionsPlist "$work/options.plist" ${key[@]+"${key[@]}"}

# What came out
ipa=$(ls "$out"/*.ipa)
python3 "$here/tools/check_appstore.py" "$ipa"
rm -rf "$work/ipa"; unzip -q "$ipa" -d "$work/ipa"
app=$(echo "$work"/ipa/Payload/*.app)
codesign --verify --deep --strict "$app"
rights=$(codesign -d --entitlements - --xml "$app" 2>/dev/null | plutil -convert json -o - -)
echo "$rights"
python3 -c 'import json, sys
r = json.loads(sys.argv[1])
bad = [k for k in ("get-task-allow",) if r.get(k)] + [k for k in ("com.apple.developer.kernel.increased-memory-limit",) if not r.get(k)]
sys.exit("Wrong rights: " + ", ".join(bad) if bad else 0)' "$rights"
echo "Ready for App Store Connect: $ipa"
