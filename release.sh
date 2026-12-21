#!/bin/sh
# Builds a release and puts it where installed copies look for it:
#   update/PlugControlSetup-<version>.exe  the setup the app downloads (older ones are removed)
#   update/latest.json                     version, file, size and SHA-256 the app checks
#   installer/PlugControlSetup-<version>.zip  for downloading by hand
# Change the version in src/pc_version.h first, then run this and commit + push.
set -e
cd "$(dirname "$0")"
VER=$(sed -n 's/^#define PC_VERSION "\(.*\)"$/\1/p' src/pc_version.h)
[ -n "$VER" ] || { echo "no version in src/pc_version.h"; exit 1; }
./build.sh
mkdir -p update installer
rm -f update/PlugControlSetup-*.exe
cp build/PlugControlSetup.exe "update/PlugControlSetup-$VER.exe"
SHA=$(sha256sum "update/PlugControlSetup-$VER.exe" | cut -d' ' -f1)
SIZE=$(stat -c %s "update/PlugControlSetup-$VER.exe")
printf '{"version":"%s","file":"update/PlugControlSetup-%s.exe","sha256":"%s","size":%s}\n' "$VER" "$VER" "$SHA" "$SIZE" > update/latest.json
rm -f "installer/PlugControlSetup-$VER.zip"
python3 -c "import zipfile,sys;z=zipfile.ZipFile(sys.argv[1],'w',zipfile.ZIP_DEFLATED);z.write('build/PlugControlSetup.exe','PlugControlSetup.exe');z.close()" "installer/PlugControlSetup-$VER.zip"
cat update/latest.json
ls -l update installer
