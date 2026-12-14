# Test toolchain matching CI: Ubuntu 24.04, requirements-ubuntu.txt, pinned
# CMake, Node.js, Chrome for Testing and Terraform. x86-64 only. Holds tools,
# not sources: scripts/docker_test.sh mounts the checkout at /src.
FROM ubuntu:24.04@sha256:168a88cc61bdd95c8f871e3903d4e0a525e340c2b28a70dadd6d1503ecc7c391

ARG DEBIAN_FRONTEND=noninteractive
ARG CHROME_VERSION=159.0.8154.59
ARG CHROME_SHA256=90a50ae501264dcba9ebacf3986475a8ca4fc42c455d06e431da85bea4cca423
ARG TERRAFORM_VERSION=1.12.2
ARG TERRAFORM_SHA256=1eaed12ca41fcfe094da3d76a7e9aa0639ad3409c43be0103ee9f5a1ff4b7437

COPY requirements-ubuntu.txt /opt/hft/requirements-ubuntu.txt
RUN apt-get update \
    && xargs -r -a /opt/hft/requirements-ubuntu.txt apt-get install -y --no-install-recommends \
    && apt-get install -y --no-install-recommends nodejs unzip iproute2 \
    && rm -rf /var/lib/apt/lists/*

# Same CMake bootstrap as CI (official archive, SHA-256 checked by the script).
# The script installs into .tools/ beside its scripts/ directory.
COPY scripts/local_cmake.sh /opt/hft/scripts/local_cmake.sh
RUN bash /opt/hft/scripts/local_cmake.sh \
    && ln -s /opt/hft/.tools/cmake-3.31.6-linux-x86_64/bin/* /usr/local/bin/ \
    && cmake --version

# Chrome for Testing, pinned by version and SHA-256. Its system libraries come
# from the deb.deps list shipped in the same archive: version constraints are
# dropped and each line installs its first alternative that exists on Ubuntu
# 24.04, tried as named and with Ubuntu's t64 suffix (libasound2 -> libasound2t64).
RUN curl -fsSL -o /tmp/chrome.zip \
      "https://storage.googleapis.com/chrome-for-testing-public/${CHROME_VERSION}/linux64/chrome-linux64.zip" \
    && echo "${CHROME_SHA256}  /tmp/chrome.zip" | sha256sum -c - \
    && unzip -q /tmp/chrome.zip -d /opt && rm /tmp/chrome.zip \
    && apt-get update \
    && sed -E 's/ \([^)]*\)//g; s/ \| / /g' /opt/chrome-linux64/deb.deps | while read -r alternatives; do \
         pick=; for a in $alternatives; do for p in "$a" "${a}t64"; do \
           if [ -z "$pick" ] && apt-cache show "$p" 2>/dev/null | grep -q "^Package:"; then pick=$p; fi; \
         done; done; \
         [ -n "$pick" ] || { echo "no package for: $alternatives" >&2; exit 1; }; echo "$pick"; \
       done > /tmp/chrome-deps.txt \
    && xargs -a /tmp/chrome-deps.txt apt-get install -y --no-install-recommends \
    && rm -rf /var/lib/apt/lists/*
# Chrome's own sandbox needs namespaces that Docker's default seccomp profile
# blocks; the container is the isolation boundary here. CMake finds this name.
RUN printf '#!/bin/sh\nexec /opt/chrome-linux64/chrome --no-sandbox "$@"\n' > /usr/local/bin/chromium \
    && chmod 755 /usr/local/bin/chromium

# Terraform, pinned by version and SHA-256 (from the official SHA256SUMS).
RUN curl -fsSL -o /tmp/terraform.zip \
      "https://releases.hashicorp.com/terraform/${TERRAFORM_VERSION}/terraform_${TERRAFORM_VERSION}_linux_amd64.zip" \
    && echo "${TERRAFORM_SHA256}  /tmp/terraform.zip" | sha256sum -c - \
    && unzip -q /tmp/terraform.zip terraform -d /usr/local/bin && rm /tmp/terraform.zip

ENV HOME=/tmp
WORKDIR /src
