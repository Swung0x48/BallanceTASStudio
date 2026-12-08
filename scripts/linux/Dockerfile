# The Linux build image of Ballance TAS Studio (docs/packaging.md "Linux").
#
# Ubuntu 22.04 gives the package its glibc floor (2.35). GCC 13 comes from the ubuntu-toolchain-r PPA: the engine needs
# it (GCC 11 refuses BallanceMMO's -fexcess-precision=standard for C++), and the programs use the same compiler.
# CMake comes from PyPI because 22.04 ships 3.22 and the tree needs 3.24.
#
#   docker build -t bts-linux-build scripts/linux
#   docker run --rm -v <checkout>:/src:ro -v <output folder>:/out bts-linux-build bash /src/scripts/linux/build.sh
FROM ubuntu:22.04

ENV DEBIAN_FRONTEND=noninteractive
RUN apt-get update \
 && apt-get install -y --no-install-recommends software-properties-common gpg-agent \
 && add-apt-repository -y ppa:ubuntu-toolchain-r/test \
 && apt-get update \
 && apt-get install -y --no-install-recommends \
      gcc-13 g++-13 make ninja-build git python3 python3-venv pkg-config ca-certificates file binutils \
      libx11-dev libxext-dev libxrandr-dev libxcursor-dev libxfixes-dev libxi-dev libxss-dev libxtst-dev \
      libxkbcommon-dev libwayland-dev wayland-protocols libdecor-0-dev \
      libegl-dev libgl-dev libgles-dev libdrm-dev libgbm-dev libvulkan-dev libdbus-1-dev libudev-dev \
 && rm -rf /var/lib/apt/lists/*

RUN python3 -m venv /opt/cmake \
 && /opt/cmake/bin/pip install --no-cache-dir 'cmake>=3.24,<4'

ENV PATH=/opt/cmake/bin:$PATH \
    CC=gcc-13 \
    CXX=g++-13 \
    GIT_OPTIONAL_LOCKS=0 \
    GIT_CONFIG_COUNT=1 \
    GIT_CONFIG_KEY_0=safe.directory \
    GIT_CONFIG_VALUE_0=*
