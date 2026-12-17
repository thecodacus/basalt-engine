# The Linux CI container image (Docs/design/13-Testing.md section 13.8.1).
# Built and pushed to ghcr.io/<owner>/engine-ci:<tag> by .github/workflows/ci-image.yml,
# where <tag> is the contents of Tools/ci/IMAGE_VERSION.
#
# Goldens are bound to this image tag (Tests/Goldens/manifest.json "CiImage");
# a PR that changes IMAGE_VERSION regenerates the goldens in the same PR.

FROM ubuntu:24.04

ARG DEBIAN_FRONTEND=noninteractive

# Toolchains, formatting tools, build tools, and the X11/Wayland development
# packages GLFW needs (02-RepoAndBuild.md section 2.4.4).
#
# libclang-rt-18-dev is the compiler-rt of the clang this image builds the
# sanitiser jobs with: without it the ci-linux-clang link fails with
# "cannot find -lclang_rt.asan-x86_64", because clang-18 alone ships no
# sanitiser runtimes. llvm-18 is there for llvm-symbolizer, which the
# sanitiser needs to turn an address into a source line; without it a leak
# report is a stack of hex offsets (see the symlink below).
RUN apt-get update && apt-get install -y --no-install-recommends \
        build-essential gcc-13 g++-13 clang-18 clang-format-18 clang-tidy-18 \
        lld-18 ninja-build python3 python3-pip git curl ca-certificates \
        xz-utils pkg-config \
        libx11-dev libxrandr-dev libxinerama-dev libxcursor-dev libxi-dev \
        libxext-dev libxkbcommon-dev libdbus-1-dev \
        libwayland-dev wayland-protocols extra-cmake-modules \
        libasound2-dev libpulse-dev \
        libclang-rt-18-dev llvm-18 \
        mesa-vulkan-drivers vulkan-tools xvfb \
    && rm -rf /var/lib/apt/lists/*

# CMake at the pinned version (versions.env).
RUN pip install --break-system-packages cmake==3.31.6

# The LunarG Vulkan SDK at the pinned version, unpacked to /opt/vulkansdk.
# The SHA-256 is verified against Tools/ci/vulkan-sdk.sha256. The tarball
# unpacks a version directory holding the platform directory x86_64 with
# bin, lib and share; --strip-components=1 removes the version directory,
# so the platform directory ends up at /opt/vulkansdk/x86_64.
ARG VULKAN_SDK_VERSION=1.4.363.1
COPY Tools/ci/vulkan-sdk.sha256 /tmp/vulkan-sdk.sha256
RUN curl -sSL -o /tmp/vulkansdk.tar.xz \
        "https://sdk.lunarg.com/sdk/download/${VULKAN_SDK_VERSION}/linux/vulkansdk-linux-x86_64-${VULKAN_SDK_VERSION}.tar.xz" \
    && grep " linux " /tmp/vulkan-sdk.sha256 | awk '{print $1"  /tmp/vulkansdk.tar.xz"}' | sha256sum -c - \
    && mkdir -p /opt/vulkansdk \
    && tar -xf /tmp/vulkansdk.tar.xz -C /opt/vulkansdk --strip-components=1 \
    && rm /tmp/vulkansdk.tar.xz /tmp/vulkan-sdk.sha256

# VULKAN_SDK points at the platform-specific directory, the layout the SDK's
# own setup-env.sh and the LunarG docs use; the tools (dxc and friends) live
# in its bin directory.
ENV VULKAN_SDK=/opt/vulkansdk/x86_64
ENV PATH=/opt/vulkansdk/x86_64/bin:${PATH}
# The three paths the SDK's own setup-env.sh exports. CI needs all three:
# since SDK 1.3.28x the loader is not in $VULKAN_SDK/lib but in
# $VULKAN_SDK/lib/VulkanLoader/lib, and CMake's FindVulkan searches $VULKAN_SDK
# and CMAKE_PREFIX_PATH for the file names it knows, so with only VULKAN_SDK set
# it reads the header version and then fails with "Could NOT find Vulkan
# (missing: Vulkan_LIBRARY)". LD_LIBRARY_PATH is what the test binaries need at
# run time, and PKG_CONFIG_PATH what the dependencies use.
ENV CMAKE_PREFIX_PATH=/opt/vulkansdk/x86_64:/opt/vulkansdk/x86_64/lib/VulkanLoader
ENV LD_LIBRARY_PATH=/opt/vulkansdk/x86_64/lib/VulkanLoader/lib:${LD_LIBRARY_PATH}
ENV PKG_CONFIG_PATH=/opt/vulkansdk/x86_64/lib/VulkanLoader/lib/pkgconfig:/opt/vulkansdk/x86_64/share/pkgconfig:/opt/vulkansdk/x86_64/lib/pkgconfig

# The sanitiser looks for llvm-symbolizer on PATH, and the package installs
# it versioned, so it is linked to the unversioned name.
RUN ln -s /usr/bin/llvm-symbolizer-18 /usr/local/bin/llvm-symbolizer

# Fail the image build rather than every job if the SDK's layout moves again, or
# if its tools do not run: the same check a developer's first configure makes.
RUN test -f /opt/vulkansdk/x86_64/lib/VulkanLoader/lib/libvulkan.so \
    && test -f /opt/vulkansdk/x86_64/include/vulkan/vulkan.hpp \
    && /usr/local/bin/llvm-symbolizer --version > /dev/null \
    && /opt/vulkansdk/x86_64/bin/dxc --version > /dev/null

# Lavapipe is the CI Vulkan device (13 section 13.8.1), and the loader finds it
# in its own system directory: the ICD name is deliberately *not* pinned. Mesa
# renamed its manifests (lvp_icd.x86_64.json up to 24.x, lvp_icd.json from
# 25.x), and an image that names one file makes every Gpu test fail with "No
# Vulkan physical device was found" the first time Mesa is upgraded. The loader
# skips the manifests whose hardware is absent, so on a runner with no GPU it
# still lands on lavapipe.
# VK_ADD_LAYER_PATH points the loader at the SDK's validation layer manifests:
# it does not search $VULKAN_SDK by itself, and Gpu tests always run with
# validation enabled (13 section 13.2).
ENV VK_ADD_LAYER_PATH=/opt/vulkansdk/x86_64/share/vulkan/explicit_layer.d

# The Gpu tests need a Vulkan device, so the image proves the loader can see
# one: this is the enumeration the tests perform, and an image with no usable
# ICD fails here rather than in a dozen tests. VK_LOADER_DEBUG=all: when the
# check fails it says *why* - which manifest the loader could not open, or the
# error vkCreateInstance returned - and not only that the process exited 1.
RUN ls -l /usr/share/vulkan/icd.d/ \
    && VK_LOADER_DEBUG=all vulkaninfo --summary

# The Mesa version is part of the golden-image binding. A Dockerfile LABEL
# cannot run a command, so it goes to a file the jobs read instead of a label
# that would carry the literal text of the command.
RUN dpkg-query -W mesa-vulkan-drivers | cut -f2 > /etc/engine-mesa-version
