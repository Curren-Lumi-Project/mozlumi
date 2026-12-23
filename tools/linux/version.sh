# Sourced from the checkout or the verification container.
version_file=$(dirname "$BASH_SOURCE")/../../src/version.bzl
field() { awk -v key="$1" '$1 == key && $2 == "=" {print $3}' "$version_file"; }
version="$(field MOZKEY_RELEASE_VERSION_MAJOR).$(field MOZKEY_RELEASE_VERSION_MINOR).$(field MOZKEY_RELEASE_VERSION_PATCH)"
build=$(field MOZLUMI_BUILD)
[[ $version =~ ^[0-9]+\.[0-9]+\.[0-9]+$ && $build =~ ^[0-9]+$ ]]
deb="Mozlumi_v${version}_build${build}_linux_amd64.deb"
