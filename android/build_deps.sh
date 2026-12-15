#!/usr/bin/env bash
# Builds static arm64 Android libraries for Mine-imator into $1 (prefix).
# Needs: $NDK (Android NDK r21), cmake, ninja, curl, make.
set -euo pipefail
PREFIX="$1"
ABI=arm64-v8a
API=24
TC="$NDK/toolchains/llvm/prebuilt/linux-x86_64"
WORK="${RUNNER_TEMP:-/tmp}/deps-src"
JOBS=$(nproc)

if [ -f "$PREFIX/.done" ]; then
  echo "Deps already built (cache hit)"
  exit 0
fi
rm -rf "$PREFIX" "$WORK"
mkdir -p "$PREFIX" "$WORK"
cd "$WORK"

fetch() { # url dir
  echo ">> download $1"
  curl -fsSL --retry 5 --retry-delay 5 -o src.tgz "$1"
  mkdir -p "$2" && tar -xzf src.tgz -C "$2" --strip-components=1 && rm src.tgz
}

CM=(-G Ninja
  -DCMAKE_TOOLCHAIN_FILE="$NDK/build/cmake/android.toolchain.cmake"
  -DANDROID_ABI=$ABI -DANDROID_PLATFORM=android-$API -DANDROID_STL=c++_shared
  -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX="$PREFIX"
  -DCMAKE_INSTALL_LIBDIR=lib
  -DBUILD_SHARED_LIBS=OFF -DCMAKE_POSITION_INDEPENDENT_CODE=ON)

# ---- FreeType ----
fetch https://github.com/freetype/freetype/archive/refs/tags/VER-2-13-2.tar.gz freetype
cmake -S freetype -B freetype/b "${CM[@]}" \
  -DFT_DISABLE_ZLIB=ON -DFT_DISABLE_BZIP2=ON -DFT_DISABLE_PNG=ON \
  -DFT_DISABLE_HARFBUZZ=ON -DFT_DISABLE_BROTLI=ON
cmake --build freetype/b -j$JOBS && cmake --install freetype/b

# ---- libzip ----
fetch https://github.com/nih-at/libzip/archive/refs/tags/v1.10.1.tar.gz libzip
cmake -S libzip -B libzip/b "${CM[@]}" \
  -DENABLE_COMMONCRYPTO=OFF -DENABLE_GNUTLS=OFF -DENABLE_MBEDTLS=OFF -DENABLE_OPENSSL=OFF \
  -DENABLE_WINDOWS_CRYPTO=OFF -DENABLE_BZIP2=OFF -DENABLE_LZMA=OFF -DENABLE_ZSTD=OFF \
  -DBUILD_TOOLS=OFF -DBUILD_REGRESS=OFF -DBUILD_OSSFUZZ=OFF -DBUILD_EXAMPLES=OFF -DBUILD_DOC=OFF
cmake --build libzip/b -j$JOBS && cmake --install libzip/b

# ---- OpenAL Soft ----
fetch https://github.com/kcat/openal-soft/archive/refs/tags/1.23.1.tar.gz openal
cmake -S openal -B openal/b "${CM[@]}" \
  -DLIBTYPE=STATIC -DALSOFT_UTILS=OFF -DALSOFT_EXAMPLES=OFF -DALSOFT_TESTS=OFF \
  -DALSOFT_INSTALL_CONFIG=OFF -DALSOFT_INSTALL_HRTF_DATA=OFF -DALSOFT_INSTALL_AMBDEC_PRESETS=OFF \
  -DALSOFT_INSTALL_EXAMPLES=OFF -DALSOFT_INSTALL_UTILS=OFF -DALSOFT_EMBED_HRTF_DATA=ON \
  -DALSOFT_BACKEND_OBOE=OFF -DALSOFT_REQUIRE_OPENSL=ON
cmake --build openal/b -j$JOBS && cmake --install openal/b

# ---- FFmpeg ----
fetch https://github.com/FFmpeg/FFmpeg/archive/refs/tags/n6.1.2.tar.gz ffmpeg
cd ffmpeg
./configure --prefix="$PREFIX" \
  --target-os=android --arch=aarch64 --cpu=armv8-a --enable-cross-compile \
  --cc="$TC/bin/aarch64-linux-android$API-clang" --cxx="$TC/bin/aarch64-linux-android$API-clang++" \
  --nm="$TC/bin/llvm-nm" --ar="$TC/bin/llvm-ar" --ranlib="$TC/bin/llvm-ranlib" --strip="$TC/bin/llvm-strip" \
  --sysroot="$TC/sysroot" --enable-pic --enable-static --disable-shared \
  --disable-programs --disable-doc --disable-debug --disable-avdevice --disable-avfilter --disable-postproc \
  --disable-network --disable-jni --disable-mediacodec --disable-vulkan --disable-iconv \
  --disable-xlib --disable-sdl2 --disable-zlib --disable-bzlib --disable-lzma
make -j$JOBS
make install
cd ..

touch "$PREFIX/.done"
echo "Deps done:"; ls "$PREFIX/lib"
