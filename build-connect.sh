#!/bin/sh
# Builds build/sleeve-connect, the Spotify Connect receiver (Rust, librespot),
# for kindlehf. Zig is the C compiler and linker, so no ARM toolchain is needed.
# Needs: rustup target add armv7-unknown-linux-gnueabihf
set -e
cd "$(dirname "$0")"
T=armv7-unknown-linux-gnueabihf
W=$PWD/build/connect-tools
mkdir -p "$W"
# Rust and its cc crate pass their own --target, which zig doesn't know: drop it.
cat > "$W/cc" <<'SH'
#!/bin/bash
a=()
for x in "$@"; do
  case "$x" in
    --target=*|-march=*|-mfpu=*|-mfloat-abi=*) ;;
    *) a+=("$x") ;;
  esac
done
exec zig cc -target arm-linux-gnueabihf.2.35 -mcpu=cortex_a7 "${a[@]}"
SH
printf '#!/bin/sh\nexec zig ar "$@"\n' > "$W/ar"
chmod +x "$W/cc" "$W/ar"
export CC_armv7_unknown_linux_gnueabihf="$W/cc" AR_armv7_unknown_linux_gnueabihf="$W/ar"
export CARGO_TARGET_ARMV7_UNKNOWN_LINUX_GNUEABIHF_LINKER="$W/cc"
export CARGO_TARGET_ARMV7_UNKNOWN_LINUX_GNUEABIHF_RUSTFLAGS="-C target-cpu=cortex-a7 --remap-path-prefix=$PWD=. --remap-path-prefix=${CARGO_HOME:-$HOME/.cargo}=cargo --remap-path-prefix=$(rustc --print sysroot)=rust"
(cd connect && cargo build --release --locked --target $T)
cp connect/target/$T/release/sleeve-connect build/sleeve-connect
ls -la build/sleeve-connect
