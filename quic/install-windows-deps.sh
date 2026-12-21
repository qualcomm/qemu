#!/usr/bin/env sh

# Copyright(c) 2026 Qualcomm Innovation Center, Inc. All Rights Reserved.
# SPDX-License-Identifier: GPL-2.0-or-later

set -ex

export DEBIAN_FRONTEND=noninteractive

error()
{
    printf 'Error: %s\n' "${@}" >&2
    exit 1
}

if [ "${#}" -lt 2 ]; then
    error "Usage: ${0} PACKAGE_DB TARGET..." \
        "TARGET is x86_64 or aarch64"
fi

readonly PACKAGE_DB="${1}"
shift
if [ ! -f "${PACKAGE_DB}" ]; then
    error "Package database not found: ${PACKAGE_DB}"
fi

for TARGET in "${@}"; do
    case "${TARGET}" in
        x86_64|aarch64)
            ;;
        *)
            error "Unsupported target: ${TARGET}"
            ;;
    esac
done

if { [ -e /etc/os-release ] && OS_RELEASE="/etc/os-release"; } || \
   { [ -e /usr/lib/os-release ] && OS_RELEASE="/usr/lib/os-release"; }; then
    # shellcheck source=/dev/null
    . "${OS_RELEASE}"

    if [ "${ID}" = "ubuntu" ]; then
        apt-get --yes update
        apt-get --yes install --no-install-recommends \
            curl jq xz-utils wget zstd
    else
        error "Unsupported operating system"
    fi
else
    error "Unsupported operating system"
fi

# Download, verify, and install pinned llvm-mingw. It supports all targets.
LLVM_MINGW_TAG=20260616
LLVM_MINGW_TARBALL="llvm-mingw-${LLVM_MINGW_TAG}"
LLVM_MINGW_TARBALL="${LLVM_MINGW_TARBALL}-ucrt-ubuntu-22.04-x86_64.tar.xz"
LLVM_MINGW_SHA256=\
534b92e067b22a6b4441f48ae9240a3341b17825d04d577eab0cf85c44b4deda
LLVM_MINGW_URL="https://github.com/mstorsjo/llvm-mingw/releases/download"
LLVM_MINGW_URL="${LLVM_MINGW_URL}/${LLVM_MINGW_TAG}/${LLVM_MINGW_TARBALL}"

curl --fail --silent --show-error --location \
    --output "/tmp/${LLVM_MINGW_TARBALL}" \
    "${LLVM_MINGW_URL}"

printf '%s  /tmp/%s\n' "${LLVM_MINGW_SHA256}" "${LLVM_MINGW_TARBALL}" \
    | sha256sum --check

tar --directory="/opt" --extract --file "/tmp/${LLVM_MINGW_TARBALL}"
mv "/opt/llvm-mingw-${LLVM_MINGW_TAG}-ucrt-ubuntu-22.04-x86_64" /opt/llvm-mingw
rm --force "/tmp/${LLVM_MINGW_TARBALL}"

for TARGET in "${@}"; do
    case "${TARGET}" in
        x86_64)
            MSYS2_ENV="clang64"
            ;;
        aarch64)
            MSYS2_ENV="clangarm64"
            ;;
    esac

    # Extract the MSYS2 packages of the target from mingw_packages.json
    MIRROR="$(jq -r '.["windows-'"${TARGET}"'"].mirror' "${PACKAGE_DB}")"
    PREFIX="$(jq -r '.["windows-'"${TARGET}"'"].prefix' "${PACKAGE_DB}")"
    MSYS2_PACKAGE_URLS="$(
        jq -r '.["windows-'"${TARGET}"'"].packages[] |
        "'"${MIRROR}"'/'"${PREFIX}"'/" + .package' "${PACKAGE_DB}"
    )"

    for url in ${MSYS2_PACKAGE_URLS}; do
        ARCHIVE="$(basename "${url}")"
        wget "${url}"
        tar --directory="/" --extract --file "${ARCHIVE}" --verbose
        rm --force "${ARCHIVE}"
    done

    # Create pkg-config wrapper for cross-builds. Meson looks for
    # <target-triple>-pkg-config when cross-compiling.
    cat > "/usr/local/bin/${TARGET}-w64-mingw32-pkg-config" <<EOF
#!/usr/bin/env sh
PKG_CONFIG_PATH=\${PKG_CONFIG_PATH:-/${MSYS2_ENV}/lib/pkgconfig}
PKG_CONFIG_LIBDIR=\${PKG_CONFIG_LIBDIR:-/${MSYS2_ENV}/lib/pkgconfig}
export PKG_CONFIG_PATH PKG_CONFIG_LIBDIR
exec pkg-config "\$@"
EOF
    chmod +x "/usr/local/bin/${TARGET}-w64-mingw32-pkg-config"
done

git config --system --add safe.directory '*'
