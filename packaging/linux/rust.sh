#!/bin/sh
# rust.sh <parent folder>: puts Rust in <parent>/tools/rust and the crates of remote/ and disk/ in <parent>/cargo-home, for a build in the container
# without a network. The files come from static.rust-lang.org and crates.io (Cargo.lock has the SHA-256 of each crate).
set -e
src=$(cd "$(dirname "$0")/../.." && pwd); top=$(cd "$1" && pwd); v=1.100.1
mkdir -p "$top/downloads" "$top/tools"
while read -r name sum; do
    f=$top/downloads/$name.tar.xz
    [ -f "$f" ] || curl -fsSLo "$f" "https://static.rust-lang.org/dist/$name.tar.xz"
    echo "$sum  $f" | sha256sum -c --quiet
    if [ ! -f "$top/tools/rust/$name" ]; then
        t=$(mktemp -d -p "$top/tools"); tar -xJf "$f" -C "$t"
        sh "$t/$name/install.sh" --prefix="$top/tools/rust" --disable-ldconfig --without=rust-docs > /dev/null 2>&1 || sh "$t/$name/install.sh" --prefix="$top/tools/rust" --disable-ldconfig > /dev/null
        touch "$top/tools/rust/$name"; rm -rf "$t"
    fi
done <<END
rustc-$v-x86_64-unknown-linux-gnu e8e8f0a79da23a7526aea34f2da59e96ea8f51e4ef5e5a3831f71f41e63a495e
cargo-$v-x86_64-unknown-linux-gnu f0a81f7ea2e3238e85fadb3b9f5bc03111ed368697a04dd350567f6ed836d638
rust-std-$v-x86_64-unknown-linux-gnu 27c6ff8ce7d6a968dc98c74e0c214a92a1e7b61d7c2b027189040bc649a4bdc1
rust-std-$v-aarch64-unknown-linux-gnu 0d3133492cb063e54073458f05dc59d7ec05a944f6942f47854b6aef74b6ec26
rust-std-$v-x86_64-unknown-linux-musl 077a34ee391534782ff4b33e7d47f9517f694b92ae7c60e2a8526cce043da8ad
END
PATH=$top/tools/rust/bin:$PATH CARGO_HOME=$top/cargo-home cargo fetch --locked --manifest-path "$src/remote/Cargo.toml"
PATH=$top/tools/rust/bin:$PATH CARGO_HOME=$top/cargo-home cargo fetch --locked --manifest-path "$src/disk/Cargo.toml"
