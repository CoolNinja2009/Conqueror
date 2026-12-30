#!/bin/sh
# package.sh <work folder> <output folder> [formats]: makes the packages from <work>/stage. Formats: tar appimage deb rpm.
# Run it in the build container. ARCH is x86_64 (default) or aarch64, LIBC is empty or -musl. The AppImage tool comes from
# <parent>/downloads (see the function appimage).
set -e
here=$(cd "$(dirname "$0")" && pwd); src=$(cd "$here/../.." && pwd); top=$(dirname "$src")
work=$1; out=$2; formats=${3:-tar appimage deb rpm}; arch=${ARCH:-x86_64}
version=$(sed -n 's/^project(Conqueror VERSION \([0-9.]*\).*/\1/p' "$src/CMakeLists.txt")
date=$(date -u -r "$src/CMakeLists.txt" +%Y-%m-%d)
mkdir -p "$out"
export SOURCE_DATE_EPOCH="${SOURCE_DATE_EPOCH:-$(date -u -d "$date" +%s 2>/dev/null || date +%s)}"

# the files of a system package below $1
tree() {
    mkdir -p "$1/usr/lib/conqueror" "$1/usr/bin" "$1/usr/share/applications" "$1/usr/share/metainfo" "$1/usr/share/doc/conqueror" \
        "$1/usr/share/polkit-1/actions" "$1/usr/share/icons/hicolor/256x256/apps" "$1/usr/share/icons/hicolor/scalable/apps"
    cp -a "$work/stage/." "$1/usr/lib/conqueror/"
    mv "$1/usr/lib/conqueror/licenses" "$1/usr/lib/conqueror/LICENSE.txt" "$1/usr/share/doc/conqueror/"
    ln -s ../lib/conqueror/Conqueror "$1/usr/bin/conqueror"
    install -m 644 "$here/conqueror.desktop" "$here/conqueror-player.desktop" "$1/usr/share/applications/"
    install -m 644 "$here/conqueror.policy" "$1/usr/share/polkit-1/actions/"
    install -m 644 "$src/res/icon/graphite.png" "$1/usr/share/icons/hicolor/256x256/apps/conqueror.png"
    install -m 644 "$src/res/icon/graphite.svg" "$1/usr/share/icons/hicolor/scalable/apps/conqueror.svg"
    sed "s/@VERSION@/$version/; s/@DATE@/$date/" "$here/conqueror.metainfo.xml.in" > "$1/usr/share/metainfo/conqueror.metainfo.xml"
    find "$1" -type d -exec chmod 755 {} +
}
needs() { for f in "$work"/stage/*; do [ -f "$f" ] && ${OBJDUMP:-objdump} -T "$f" 2>/dev/null; done | grep -o 'GLIBC_[0-9.]*' | sort -Vu | tail -1 | cut -d_ -f2; }

tar_() {
    d=$work/tar/conqueror-$version; rm -rf "$work/tar"; mkdir -p "$d/share"
    cp -a "$work/stage/." "$d/"
    cp "$here/install.sh" "$d/"; chmod 755 "$d/install.sh"
    cp "$here/conqueror.desktop" "$here/conqueror-player.desktop" "$src/res/icon/graphite.png" "$src/res/icon/graphite.svg" "$d/share/"
    tar --owner=0 --group=0 --numeric-owner --sort=name -C "$work/tar" -czf "$out/conqueror-$version-linux-$arch$LIBC.tar.gz" "conqueror-$version"
}
deb() {
    r=$work/deb; rm -rf "$r"; tree "$r"; mkdir -p "$r/DEBIAN"
    case $arch in x86_64) a=amd64 ;; aarch64) a=arm64 ;; esac
    cat > "$r/DEBIAN/control" <<END
Package: conqueror
Version: $version
Architecture: $a
Section: utils
Priority: optional
Maintainer: Conqueror <conqueror@localhost>
Installed-Size: $(du -sk "$r/usr" | cut -f1)
Depends: libc6 (>= $(needs)), libstdc++6, libgcc-s1, libvulkan1
Recommends: mesa-vulkan-drivers | vulkan-icd, libfontconfig1, libdbus-1-3, libcurl4 | libcurl4t64, shared-mime-info, xdg-utils, libmpv2 | mpv, ffmpeg, fuse3
Suggests: git, policykit-1 | pkexec, udisks2, partclone, libchromaprint-tools
Description: File manager with tabs, search and archives
 Conqueror has tabs, split panes, a command palette, name and content search,
 archives as folders, folder sizes, tags, a code editor and a Git timeline.
END
    dpkg-deb --root-owner-group -Zxz --build "$r" "$out/conqueror_${version}_$a.deb" > /dev/null
}
rpm_() {
    r=$work/rpm; rm -rf "$r"; mkdir -p "$r"; tree "$r/tree"
    cat > "$r/conqueror.spec" <<END
%global debug_package %{nil}
%global __os_install_post %{nil}
%global _build_id_links none
%global __provides_exclude_from ^/usr/lib/conqueror/.*$
%global __requires_exclude ^lib(7z|pdfium|mpv).*$
Name: conqueror
Version: $version
Release: 1
Summary: File manager with tabs, search and archives
License: AGPL-3.0-or-later
%if "%{_target_cpu}" == "x86_64" || "%{_target_cpu}" == "aarch64"
Requires: libvulkan.so.1()(64bit)
%endif
Recommends: mesa-vulkan-drivers
Recommends: libvulkan_lvp
Recommends: shared-mime-info
Recommends: xdg-utils
Recommends: libdbus-1.so.3()(64bit)
Recommends: (mpv-libs or libmpv2 or mpv)
Recommends: /usr/bin/ffmpeg
Recommends: fuse3
%description
Conqueror has tabs, split panes, a command palette, name and content search,
archives as folders, folder sizes, tags, a code editor and a Git timeline.
%install
cp -a $r/tree/. %{buildroot}/
%files
/usr/bin/conqueror
/usr/lib/conqueror
/usr/share/applications/conqueror.desktop
/usr/share/applications/conqueror-player.desktop
/usr/share/metainfo/conqueror.metainfo.xml
/usr/share/polkit-1/actions/conqueror.policy
/usr/share/icons/hicolor/256x256/apps/conqueror.png
/usr/share/icons/hicolor/scalable/apps/conqueror.svg
%doc /usr/share/doc/conqueror
END
    rpmbuild -bb --target "$arch-linux" --define "_topdir $r/top" --define "_rpmdir $r/out" --define "_binary_payload w19.zstdio" "$r/conqueror.spec" > "$r/log" 2>&1 || { tail -20 "$r/log"; exit 1; }
    cp "$r"/out/*/*.rpm "$out/"
}
appimage() {
    r=$work/AppDir; rm -rf "$r"; tree "$r"
    rm -rf "$r/usr/share/polkit-1" "$r/usr/share/applications/conqueror-player.desktop"
    cp "$here/conqueror.desktop" "$r/"; cp "$src/res/icon/graphite.png" "$r/conqueror.png"; ln -s conqueror.png "$r/.DirIcon"
    ln -s usr/lib/conqueror/Conqueror "$r/AppRun"
    [ -d "$work/appimagetool" ] || (mkdir -p "$work/appimagetool"; cd "$work/appimagetool"; cp "$top/downloads/appimagetool-x86_64.AppImage" t; chmod 755 t; ./t --appimage-extract > /dev/null)
    ARCH=$arch "$work/appimagetool/squashfs-root/AppRun" --no-appstream --runtime-file "$top/downloads/runtime-$arch" "$r" "$out/Conqueror-$version-$arch.AppImage" > "$work/appimage.log" 2>&1 || { tail -20 "$work/appimage.log"; exit 1; }
}
for f in $formats; do case $f in tar) tar_ ;; deb) deb ;; rpm) rpm_ ;; appimage) appimage ;; esac; echo "$f done"; done
ls -la "$out"
