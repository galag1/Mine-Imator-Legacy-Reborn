#!/usr/bin/env bash
# Packages build-android/android-build into a debug-signed APK.
# Needs: $QT (Qt 5.15 android dir), $NDK, $ANDROID_SDK_ROOT, $JAVA_HOME
set -euo pipefail
ROOT="$(pwd)"
BUILD="$ROOT/build-android"
OUT="$BUILD/android-build"
LIB="$OUT/libs/arm64-v8a/libMine-imator_arm64-v8a.so"
[ -f "$LIB" ] || { echo "Missing $LIB"; exit 1; }

cat > "$BUILD/deploy.json" <<J
{
  "description": "Mine-imator Android",
  "qt": "$QT",
  "sdk": "$ANDROID_SDK_ROOT",
  "sdkBuildToolsRevision": "30.0.3",
  "ndk": "$NDK",
  "toolchain-prefix": "llvm",
  "tool-prefix": "llvm",
  "ndk-host": "linux-x86_64",
  "architectures": {"arm64-v8a": "aarch64-linux-android"},
  "qml-skip-import-scanning": true,
  "stdcpp-path": "$NDK/toolchains/llvm/prebuilt/linux-x86_64/sysroot/usr/lib/",
  "useLLVM": true,
  "application-binary": "Mine-imator"
}
J

echo ">> androiddeployqt (first pass, creates the gradle project)"
"$QT/bin/androiddeployqt" --input "$BUILD/deploy.json" --output "$OUT" \
  --android-platform android-29 --jdk "$JAVA_HOME" --gradle --verbose || echo "first pass returned an error, continuing with patches"

echo ">> patch manifest / gradle"
python3 - "$OUT" <<'P'
import re, sys, os
out = sys.argv[1]
m = os.path.join(out, "AndroidManifest.xml")
s = open(m).read()
s = re.sub(r'package="[^"]*"', 'package="com.kikey.mineimator"', s, count=1)
s = re.sub(r'android:label="[^"]*"', 'android:label="Mine-imator"', s)
s = re.sub(r'android:screenOrientation="[^"]*"', 'android:screenOrientation="sensorLandscape"', s)
s = re.sub(r'android:minSdkVersion="\d+"', 'android:minSdkVersion="24"', s)
s = re.sub(r'android:targetSdkVersion="\d+"', 'android:targetSdkVersion="29"', s)
if "requestLegacyExternalStorage" not in s:
    s = s.replace("<application ", '<application android:requestLegacyExternalStorage="true" ', 1)
perms = ""
for p in ["WRITE_EXTERNAL_STORAGE", "READ_EXTERNAL_STORAGE"]:
    if "android.permission." + p not in s:
        perms += '\n    <uses-permission android:name="android.permission.%s"/>' % p
s = re.sub(r'(<manifest[^>]*>)', lambda mm: mm.group(1) + perms, s, count=1)
open(m, "w").write(s)
print(s)

g = os.path.join(out, "build.gradle")
if os.path.exists(g):
    t = open(g).read()
    if "mavenCentral()" not in t:
        t = t.replace("jcenter()", "mavenCentral()\n        jcenter()")
    open(g, "w").write(t)

gp = os.path.join(out, "gradle.properties")
props = {}
if os.path.exists(gp):
    for line in open(gp):
        if "=" in line and not line.strip().startswith("#"):
            k, v = line.rstrip("\n").split("=", 1)
            props[k.strip()] = v
props.update({
    "androidBuildToolsVersion": "30.0.3",
    "androidCompileSdkVersion": "29",
    "qtMinSdkVersion": "24",
    "qtTargetSdkVersion": "29",
    "org.gradle.jvmargs": "-Xmx3g",
})
open(gp, "w").write("".join("%s=%s\n" % kv for kv in props.items()))
print(open(gp).read())
P

echo ">> bundle datafiles as APK assets"
rm -rf "$OUT/assets/datafiles"
mkdir -p "$OUT/assets/datafiles"
cp -r "$ROOT/GmProject/datafiles/." "$OUT/assets/datafiles/"
du -sh "$OUT/assets/datafiles"

echo ">> gradle assembleDebug"
cd "$OUT"
chmod +x gradlew
./gradlew --no-daemon assembleDebug
mkdir -p "$ROOT/dist"
cp build/outputs/apk/debug/*.apk "$ROOT/dist/Mine-imator-android-arm64.apk"
ls -la "$ROOT/dist"
