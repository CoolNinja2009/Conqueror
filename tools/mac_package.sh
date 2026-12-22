#!/bin/sh
# Without credentials the result is a local, ad hoc build.
set -eu
build=$1
stage=$(mktemp -d "$build/package.XXXXXX")
trap 'rm -rf "$stage"' EXIT
app=$stage/Conqueror.app
dmg=$build/Conqueror.dmg
identity=${DEVELOPER_ID_APPLICATION:--}
if [ -n "${NOTARY_PROFILE:-}" ] && [ "$identity" = - ]; then
    echo "Set DEVELOPER_ID_APPLICATION before notarization." >&2
    exit 1
fi
ditto "$build/Conqueror.app" "$app"
sign() {
    if [ "$identity" = - ]; then
        codesign --force --sign - "$1"
    else
        codesign --force --timestamp --options runtime --sign "$identity" "$1"
    fi
}
for name in Conqueror ConquerorVLC rg 7zz; do
    exe=$app/Contents/MacOS/$name
    lipo "$exe" -verify_arch x86_64 arm64
    if [ "$name" != Conqueror ]; then sign "$exe"; fi
done
sign "$app"
codesign --verify --strict --deep "$app"
ln -s /Applications "$stage/Applications"
hdiutil create -ov -format UDZO -volname Conqueror -srcfolder "$stage" "$dmg"
if [ "$identity" != - ]; then codesign --force --timestamp --sign "$identity" "$dmg"; fi
if [ -n "${NOTARY_PROFILE:-}" ]; then
    xcrun notarytool submit "$dmg" --keychain-profile "$NOTARY_PROFILE" --wait
    xcrun stapler staple "$dmg"
    xcrun stapler validate "$dmg"
fi
hdiutil verify "$dmg"
