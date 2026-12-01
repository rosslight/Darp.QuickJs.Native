#!/usr/bin/env bash
# Proves the packed package as an app uses it, on this machine: restores it from artifacts/packages, then builds,
# publishes and runs the consumer without a runtime identifier, with one, as a single file and as NativeAOT.
# Usage: tests/prove.sh <rid>
set -euo pipefail

rid=$1
repo=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
feed=$repo/artifacts/packages
# Git Bash on Windows: NuGet reads /d/a/... as C:\d\a\..., so it gets the Windows form of the feed.
command -v cygpath > /dev/null && feed=$(cygpath -m "$feed")
version=$(sed -n 's:.*<Version>\(.*\)</Version>.*:\1:p' "$repo/Directory.Build.props")
extension=""
[[ $rid == win-* ]] && extension=.exe
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT

cp -R "$repo/tests/Consumer/." "$work/"
cp "$repo/global.json" "$work/"
cat > "$work/nuget.config" <<EOF
<?xml version="1.0" encoding="utf-8"?>
<configuration>
  <packageSources>
    <clear />
    <add key="nuget.org" value="https://api.nuget.org/v3/index.json" />
    <add key="packed" value="$feed" />
  </packageSources>
  <packageSourceMapping>
    <packageSource key="nuget.org"><package pattern="*" /></packageSource>
    <packageSource key="packed"><package pattern="Darp.QuickJs.Native" /></packageSource>
  </packageSourceMapping>
</configuration>
EOF
# NuGet keeps a version's content for good: a package packed again with the same version replaces it.
packages=$(dotnet nuget locals global-packages --list | tr -d '\r' | sed 's/^global-packages: //')
command -v cygpath > /dev/null && packages=$(cygpath -u "$packages")
rm -rf "$packages/darp.quickjs.native/${version%%+*}"

cd "$work"
export DarpQuickJsNativeVersion=$version

# Two of the folders have a $ in their names, which no shell may expand when the build sets the execute bit.
echo "=== Build without a runtime identifier"
dotnet build -c Release -o 'out/build$review'
dotnet 'out/build$review/Consumer.dll' portable

echo "=== Publish without a runtime identifier"
dotnet publish -c Release -o out/portable
dotnet out/portable/Consumer.dll portable

echo "=== Publish for $rid"
dotnet publish -c Release -r "$rid" --self-contained false -o 'out/rid$review'
"out/rid\$review/Consumer$extension" rid

# The folder keeps the hosts of the other runtimes, as without a runtime identifier, and this runtime's has one place.
echo "=== Publish for $rid into the folder of the publish without a runtime identifier"
dotnet publish -c Release -r "$rid" --self-contained false -o out/portable
"out/portable/Consumer$extension" portable

echo "=== Publish for $rid as a single file"
dotnet publish -c Release -r "$rid" --self-contained true -p:PublishSingleFile=true -o out/single
[[ ! -e out/single/Consumer.dll ]] || { echo "The single-file app has its assembly beside it." >&2; exit 1; }
"out/single/Consumer$extension" rid

echo "=== Publish for $rid as NativeAOT"
dotnet publish -c Release -r "$rid" -p:PublishAot=true -o out/aot
"out/aot/Consumer$extension" rid

echo "All passed."
